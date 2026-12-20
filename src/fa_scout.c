// ============================================================================
// Dedicated Self-Calibrating Scout / Helper Prefetch Thread (FA_SCOUT)
// Replaces FA_EOL_OPT. Kept alongside FA_CB_OPT.
// Universal across Factorio 1.1, 2.0, 2.1+ and arbitrary Linux x86-64 CPUs.
// ============================================================================

typedef struct __attribute__((aligned(64))) {
    void     *arr;
    void    **iter_ptr;
    uint64_t  epoch;
    int       state;      // 0=IDLE, 1=PREPARING, 2=ACTIVE
    int       futex_word;
    int       shutdown;
    int       repin_cpu;
} ScoutShared;

typedef struct {
    uintptr_t node;
    uint32_t  seq;
    uint32_t  epoch;
} ScoutHtEntry;

#define SCOUT_MAX_SURFACES 64

typedef struct {
    void    *arr;
    uint8_t  skip_cnt;
    uint8_t  is_tiny;
} ScoutSurfaceHint;

typedef void (*eol_update_3arg_fn)(void *, int, void *);
typedef void (*eol_update_2arg_fn)(void *, void *);

static ScoutShared          scout_shared;
static ScoutHtEntry        *scout_ht;
static uint32_t             scout_ht_sets;
static uint32_t             scout_ht_mask;
static ScoutSurfaceHint     scout_surfaces[SCOUT_MAX_SURFACES];
static uint32_t             scout_surface_evict;
static FaListPlan           scout_plans[FA_MAX_EOL_LISTS];
static pthread_t            scout_thread;
static int                  scout_started;
static int                  scout_shutting_down;
static int                  scout_start_failed;
static int                  scout_topology_ok;
static int                  scout_pinned_cpu = -1;
static cpu_set_t            scout_main_l3_mask;
static cpu_set_t            scout_core_siblings;
static uint32_t             scout_mig_check_cnt;
static size_t               scout_l2_bytes;
static size_t               scout_l3_bytes;
static uint32_t             scout_lead_lines;
static uint32_t             scout_lead_low;
static uint64_t             scout_grace_tsc = 100000ULL;
static void                *orig_scout_eol_raw;

// Telemetry counters (printed in FA_STATS=1/2)
static unsigned long long   scout_stat_runs;
static unsigned long long   scout_stat_ents;
static unsigned long long   scout_stat_waits;
static unsigned long long   scout_stat_resyncs;
static unsigned long long   scout_stat_repins;

static int scout_read_file(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    return (int)n;
}

static size_t scout_parse_cache_size(const char *s) {
    size_t val = 0;
    while (*s >= '0' && *s <= '9') {
        val = val * 10ULL + (size_t)(*s - '0');
        s++;
    }
    if (*s == 'K' || *s == 'k') val <<= 10;
    else if (*s == 'M' || *s == 'm') val <<= 20;
    else if (*s == 'G' || *s == 'g') val <<= 30;
    return val;
}

static void scout_parse_cpulist(const char *s, cpu_set_t *out) {
    CPU_ZERO(out);
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == ',') s++;
        if (*s < '0' || *s > '9') break;
        int a = 0;
        while (*s >= '0' && *s <= '9') { a = a * 10 + (*s - '0'); s++; }
        int b = a;
        if (*s == '-') {
            s++;
            b = 0;
            while (*s >= '0' && *s <= '9') { b = b * 10 + (*s - '0'); s++; }
        }
        if (a < 0) a = 0;
        if (b >= CPU_SETSIZE) b = CPU_SETSIZE - 1;
        for (int c = a; c <= b; c++) CPU_SET(c, out);
    }
}

static void scout_read_cache_info(int cpu, size_t *out_l2, size_t *out_l3,
                                  cpu_set_t *out_l3_mask, const cpu_set_t *allowed) {
    char path[128], buf[128];
    *out_l2 = 512ULL << 10;
    *out_l3 = 16ULL << 20;
    *out_l3_mask = *allowed;

    int found_l3 = 0;
    for (int idx = 0; idx < 8; idx++) {
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cache/index%d/level", cpu, idx);
        if (scout_read_file(path, buf, sizeof(buf)) <= 0) continue;
        int lvl = atoi(buf);
        if (lvl == 2) {
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cache/index%d/size", cpu, idx);
            if (scout_read_file(path, buf, sizeof(buf)) > 0) {
                size_t sz = scout_parse_cache_size(buf);
                if (sz >= (64ULL << 10)) *out_l2 = sz;
            }
        } else if (lvl == 3) {
            found_l3 = 1;
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cache/index%d/size", cpu, idx);
            if (scout_read_file(path, buf, sizeof(buf)) > 0) {
                size_t sz = scout_parse_cache_size(buf);
                if (sz >= (1ULL << 20)) *out_l3 = sz;
            }
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cache/index%d/shared_cpu_list", cpu, idx);
            if (scout_read_file(path, buf, sizeof(buf)) > 0) {
                scout_parse_cpulist(buf, out_l3_mask);
            }
        }
    }
    if (!found_l3) {
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/core_siblings_list", cpu);
        if (scout_read_file(path, buf, sizeof(buf)) > 0) {
            scout_parse_cpulist(buf, out_l3_mask);
        }
    }
}

static void scout_read_siblings(int cpu, cpu_set_t *out) {
    char path[128], buf[128];
    CPU_ZERO(out);
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", cpu);
    if (scout_read_file(path, buf, sizeof(buf)) > 0) {
        scout_parse_cpulist(buf, out);
    } else {
        CPU_SET(cpu, out);
    }
}

static int scout_read_max_freq(int cpu) {
    char path[128], buf[64];
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", cpu);
    if (scout_read_file(path, buf, sizeof(buf)) > 0) {
        return atoi(buf);
    }
    return 0;
}

static int scout_pick_cpu(int main_cpu, cpu_set_t *out_l3_mask, cpu_set_t *out_scout_sibs) {
    if (main_cpu < 0) main_cpu = 0;

    cpu_set_t allowed, shared_l3, main_sibs;
    CPU_ZERO(&allowed);
    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0) return -1;

    scout_read_cache_info(main_cpu, &scout_l2_bytes, &scout_l3_bytes, &shared_l3, &allowed);
    scout_read_siblings(main_cpu, &main_sibs);

    size_t lead_bytes = (cfg_scout_lead_kb > 0)
                            ? ((size_t)cfg_scout_lead_kb << 10)
                            : (scout_l3_bytes >> 4); // L3/16 = 1 MiB on 16 MiB L3
    if (lead_bytes < (256ULL << 10)) lead_bytes = 256ULL << 10;
    if (lead_bytes > (4096ULL << 10)) lead_bytes = 4096ULL << 10;
    __atomic_store_n(&scout_lead_lines, (uint32_t)(lead_bytes >> 6), __ATOMIC_RELEASE);
    __atomic_store_n(&scout_lead_low, (uint32_t)(((lead_bytes >> 6) * 3U) >> 2), __ATOMIC_RELEASE);

    if (out_l3_mask) *out_l3_mask = shared_l3;

    if (cfg_scout_cpu >= 0 && cfg_scout_cpu < CPU_SETSIZE) {
        if (out_scout_sibs) scout_read_siblings(cfg_scout_cpu, out_scout_sibs);
        return cfg_scout_cpu;
    }

    // Strict L3-peer & non-sibling selection; prefer highest max_freq (P-cores),
    // primary SMT thread, and higher core index (avoiding cpu0 when possible).
    int best = -1;
    int best_freq = -1;
    int best_primary = -1;
    for (int c = CPU_SETSIZE - 1; c >= 0; c--) {
        if (!CPU_ISSET(c, &allowed)) continue;
        if (!CPU_ISSET(c, &shared_l3)) continue;
        if (CPU_ISSET(c, &main_sibs)) continue;

        cpu_set_t csib;
        scout_read_siblings(c, &csib);
        int first = c;
        for (int j = 0; j < c; j++) {
            if (CPU_ISSET(j, &csib)) { first = j; break; }
        }
        int is_primary = (first == c) ? 1 : 0;
        int freq = scout_read_max_freq(c);
        if (best < 0 ||
            freq > best_freq ||
            (freq == best_freq && is_primary > best_primary)) {
            best = c;
            best_freq = freq;
            best_primary = is_primary;
        }
    }

    if (best >= 0 && out_scout_sibs) {
        scout_read_siblings(best, out_scout_sibs);
    } else if (out_scout_sibs) {
        CPU_ZERO(out_scout_sibs);
    }
    return best;
}

static uint64_t scout_calibrate_grace_tsc(void) {
    struct timespec t0, t1;
    uint64_t c0 = __builtin_ia32_rdtsc();
    clock_gettime(CLOCK_MONOTONIC, &t0);
    // Busy-wait ~200 us to measure TSC ticks per microsecond
    for (;;) {
        for (int i = 0; i < 64; i++) __builtin_ia32_pause();
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long long dns = (long long)(t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec);
        if (dns >= 200000LL) {
            uint64_t c1 = __builtin_ia32_rdtsc();
            uint64_t dcyc = c1 - c0;
            uint64_t target = (dcyc * 30000ULL) / (uint64_t)dns; // ~30 us
            if (target < 30000ULL) target = 30000ULL;
            if (target > 300000ULL) target = 300000ULL;
            return target;
        }
    }
}

static inline int scout_safe_ptr(const void *p, size_t need_bytes, uintptr_t pbase, size_t hw_bytes) {
    if (!p) return 0;
    uintptr_t off = (uintptr_t)p - pbase;
    if (off >= hw_bytes || need_bytes > hw_bytes - off) return 0;
    uint32_t p0 = (uint32_t)(off >> PAGE_SHIFT);
    uint8_t k0 = __atomic_load_n(&page_metas[p0].kind, __ATOMIC_RELAXED);
    if (k0 != KIND_SLAB_HEAD && k0 != KIND_SLAB_TAIL) return 0;
    if (need_bytes > 1ULL) {
        uint32_t p1 = (uint32_t)((off + need_bytes - 1ULL) >> PAGE_SHIFT);
        if (p1 != p0) {
            uint8_t k1 = __atomic_load_n(&page_metas[p1].kind, __ATOMIC_RELAXED);
            if (k1 != KIND_SLAB_HEAD && k1 != KIND_SLAB_TAIL) return 0;
        }
    }
    return 1;
}

static inline uint16_t scout_arena_of(const void *p, uintptr_t pbase, size_t hw_bytes) {
    if (!p) return 0xFFFFU;
    uintptr_t off = (uintptr_t)p - pbase;
    if (off >= hw_bytes) return 0xFFFFU;
    uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
    uint8_t kind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_RELAXED);
    if (kind != KIND_SLAB_HEAD && kind != KIND_SLAB_TAIL) return 0xFFFFU;
    uint32_t head = __atomic_load_n(&page_metas[pidx].head_page, __ATOMIC_RELAXED);
    if (head >= pool_total_pages) return 0xFFFFU;
    return __atomic_load_n(&page_metas[head].arena_id, __ATOMIC_RELAXED);
}

static inline void scout_touch(const void *addr, int mode, uintptr_t pbase, size_t hw_bytes, uint64_t *sink) {
    if (mode == 3) {
        if (scout_safe_ptr(addr, 8ULL, pbase, hw_bytes)) {
            *sink ^= *(const uint64_t *)addr;
        }
    } else if (mode == 2) {
        __builtin_prefetch(addr, 0, 1);
    } else {
        __builtin_prefetch(addr, 0, 3);
    }
}

static inline void scout_touch_child(const void *ptr, size_t lines, int mode,
                                     uintptr_t pbase, size_t hw_bytes,
                                     uint32_t *out_lines, uint64_t *sink) {
    if (!scout_safe_ptr(ptr, lines << 6, pbase, hw_bytes)) return;
    const uint8_t *b = (const uint8_t *)ptr;
    for (size_t i = 0; i < lines; i++) {
        scout_touch(b + (i << 6), mode, pbase, hw_bytes, sink);
    }
    *out_lines += (uint32_t)lines;
}

static inline uint32_t scout_prefetch_plan(const FaListPlan *plan, const void *node,
                                           int mode, int do_ch,
                                           uintptr_t pbase, size_t hw_bytes, uint64_t *sink) {
    uint32_t lines = 0;
    if (plan && plan->uniform) {
        const uint8_t *e = (const uint8_t *)node - (size_t)plan->node_off;
        size_t bbytes = (size_t)plan->body_bytes;
        if (scout_safe_ptr(e, bbytes, pbase, hw_bytes)) {
            uint32_t skip_line = (uint32_t)plan->node_off & ~63U;
            for (uint32_t o = 0; o < (uint32_t)bbytes; o += 64U) {
                if (o == skip_line) continue;
                scout_touch(e + o, mode, pbase, hw_bytes, sink);
                lines++;
            }
            if (do_ch) {
                for (uint8_t c = 0; c < plan->n_children; c++) {
                    const FaChildSpec *cs = &plan->ch[c];
                    const void *cp = *(const void *const *)(e + cs->off);
                    if (!cp) continue;
                    if (cs->has_sub) {
                        size_t need = (size_t)cs->lines << 6;
                        if (scout_safe_ptr(cp, need, pbase, hw_bytes)) {
                            const uint8_t *cb = (const uint8_t *)cp;
                            for (size_t i = 0; i < cs->lines; i++) {
                                scout_touch(cb + (i << 6), mode, pbase, hw_bytes, sink);
                            }
                            lines += cs->lines;
                            if (cs->tail_line) {
                                const void *tp = cb + ((size_t)cs->tail_line << 6);
                                if (scout_safe_ptr(tp, 64ULL, pbase, hw_bytes)) {
                                    scout_touch(tp, mode, pbase, hw_bytes, sink);
                                    lines++;
                                }
                            }
                            if ((size_t)cs->sub_off + 8ULL <= need) {
                                const void *sub = *(const void *const *)(cb + cs->sub_off);
                                scout_touch_child(sub, cs->sub_lines, mode, pbase, hw_bytes, &lines, sink);
                            }
                        }
                    } else {
                        scout_touch_child(cp, cs->lines, mode, pbase, hw_bytes, &lines, sink);
                        if (cs->tail_line) {
                            const void *tp = (const uint8_t *)cp + ((size_t)cs->tail_line << 6);
                            if (scout_safe_ptr(tp, 64ULL, pbase, hw_bytes)) {
                                scout_touch(tp, mode, pbase, hw_bytes, sink);
                                lines++;
                            }
                        }
                    }
                }
            }
            return lines;
        }
    }

    // Generic fallback for heterogeneous lists or uncalibrated nodes
    uint16_t aid = 0;
    uint8_t *obj = NULL;
    uint32_t ssz = 0, inner = 0;
    if (!fa_resolve_live_slot_info(node, pbase, hw_bytes, UINT32_MAX, &aid, &obj, &ssz, &inner)) {
        return 0U;
    }
    uint32_t touch_bytes = (ssz > 1024U) ? 1024U : ssz;
    if (!fa_safe_mem(obj, touch_bytes, pbase, hw_bytes)) return 0U;
    for (uint32_t o = 0; o < touch_bytes; o += 64U) {
        scout_touch(obj + o, mode, pbase, hw_bytes, sink);
        lines++;
    }
    return lines;
}

static inline int scout_ht_lookup(uintptr_t node, uint32_t epoch, uint32_t *out_seq) {
    uint32_t base = (uint32_t)(hash64((uint64_t)node) & scout_ht_mask) << 1;
    if (scout_ht[base].epoch == epoch && scout_ht[base].node == node) {
        *out_seq = scout_ht[base].seq;
        return 1;
    }
    if (scout_ht[base + 1U].epoch == epoch && scout_ht[base + 1U].node == node) {
        *out_seq = scout_ht[base + 1U].seq;
        return 1;
    }
    return 0;
}

static inline int scout_ht_insert(uintptr_t node, uint32_t seq, uint32_t epoch) {
    uint32_t base = (uint32_t)(hash64((uint64_t)node) & scout_ht_mask) << 1;
    if ((scout_ht[base].epoch == epoch && scout_ht[base].node == node) ||
        (scout_ht[base + 1U].epoch == epoch && scout_ht[base + 1U].node == node)) {
        return 0; // cycle detected
    }
    uint32_t slot = (scout_ht[base].epoch != epoch) ? base :
                    (scout_ht[base + 1U].epoch != epoch) ? (base + 1U) :
                    ((scout_ht[base].seq <= scout_ht[base + 1U].seq) ? base : (base + 1U));
    scout_ht[slot].node  = node;
    scout_ht[slot].seq   = seq;
    scout_ht[slot].epoch = epoch;
    return 1;
}

static void scout_walk_eol(void *arr_ptr, void **iter_ptr, uint64_t my_epoch) {
    const uint32_t epoch    = (uint32_t)(my_epoch & 0xFFFFFFFFU);
    const size_t list_count = (size_t)fa_eol.list_count;
    const size_t stride     = (size_t)fa_eol.entry_stride;
    uint8_t *arr = (uint8_t *)arr_ptr;
    const uintptr_t arr_begin = (uintptr_t)arr;
    const uintptr_t arr_end   = arr_begin + list_count * stride;
    const uintptr_t pbase = (uintptr_t)pool_base;
    const int mode  = cfg_scout;
    const int do_ch = cfg_scout_children;
    const uint32_t lead_hi = __atomic_load_n(&scout_lead_lines, __ATOMIC_ACQUIRE);
    const uint32_t lead_lo = __atomic_load_n(&scout_lead_low, __ATOMIC_ACQUIRE);

    uint32_t scout_lines = 0;
    uint32_t main_lines  = 0;
    uint32_t ents = 0;
    uint64_t sink = 0;
    unsigned long long waits = 0, resyncs = 0;

    for (size_t k = 0; k < list_count; k++) {
        if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
            __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) break;
        size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
        size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
        if (hw_bytes > psz) hw_bytes = psz;

        uint8_t *sent = arr + k * stride;
        void *node = *(void *const *)sent;
        if (!node || node == sent) continue;
        if (!fa_safe_mem(node, 8ULL, pbase, hw_bytes)) continue;

        FaListPlan *plan = &scout_plans[k];
        if (plan->state == 0U || (plan->state == 1U && plan->runs_seen >= 16U)) {
            uint8_t next_st = (plan->state == 0U) ? 1U : 2U;
            FaListPlan tmp;
            if (fa_calibrate_list_plan(node, sent, 0, pbase, hw_bytes, &tmp)) {
                tmp.state = next_st;
                *plan = tmp;
            }
        } else if (plan->state == 1U) {
            plan->runs_seen++;
        }

        uint16_t cur_list_aid = scout_arena_of(node, pbase, hw_bytes);
        size_t steps = 0;
        while (node && node != sent && steps < 4000000ULL) {
            if (!fa_safe_mem(node, 8ULL, pbase, hw_bytes)) break;
            if (!scout_ht_insert((uintptr_t)node, scout_lines, epoch)) break;

            scout_lines += scout_prefetch_plan(plan, node, mode, do_ch, pbase, hw_bytes, &sink);
            void *next = *(void *const *)node;
            ents++;
            steps++;

            if ((steps & 63U) == 0U || (scout_lines - main_lines) >= lead_hi) {
                for (;;) {
                    if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
                        __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) {
                        goto done_walk;
                    }
                    void *m = __atomic_load_n(iter_ptr, __ATOMIC_RELAXED);
                    if (m) {
                        uintptr_t mu = (uintptr_t)m;
                        if (mu >= arr_begin && mu < arr_end) {
                            size_t j = (size_t)((mu - arr_begin) / stride);
                            if (j > k) {
                                k = j - 1U;
                                goto next_list;
                            }
                        } else {
                            uint32_t mseq = 0;
                            if (scout_ht_lookup(mu, epoch, &mseq)) {
                                main_lines = mseq;
                            } else if (scout_safe_ptr(m, 8ULL, pbase, hw_bytes)) {
                                uint16_t maid = scout_arena_of(m, pbase, hw_bytes);
                                if (maid == cur_list_aid && maid != 0xFFFFU) {
                                    resyncs++;
                                    void *warp = m;
                                    for (int w = 0; w < 32; w++) {
                                        if (!warp || warp == sent || !scout_safe_ptr(warp, 8ULL, pbase, hw_bytes)) break;
                                        warp = *(void *const *)warp;
                                    }
                                    if (warp && warp != sent && scout_safe_ptr(warp, 8ULL, pbase, hw_bytes)) {
                                        next = warp;
                                        main_lines = scout_lines;
                                    }
                                    break;
                                } else if (maid != 0xFFFFU) {
                                    for (size_t j = k + 1U; j < list_count; j++) {
                                        uint8_t *js = arr + j * stride;
                                        void *jh = *(void *const *)js;
                                        if (jh && jh != js && scout_safe_ptr(jh, 8ULL, pbase, hw_bytes) &&
                                            scout_arena_of(jh, pbase, hw_bytes) == maid) {
                                            resyncs++;
                                            k = j - 1U;
                                            goto next_list;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    if ((scout_lines - main_lines) < lead_hi) break;
                    waits++;
                    int miss_waits = 0;
                    while ((scout_lines - main_lines) > lead_lo) {
                        for (int p = 0; p < 64; p++) __builtin_ia32_pause();
                        if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
                            __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) {
                            goto done_walk;
                        }
                        void *m2 = __atomic_load_n(iter_ptr, __ATOMIC_RELAXED);
                        if (m2) {
                            uintptr_t m2u = (uintptr_t)m2;
                            uint32_t mseq2 = 0;
                            if (scout_ht_lookup(m2u, epoch, &mseq2)) {
                                main_lines = mseq2;
                                miss_waits = 0;
                            } else if (m2u >= arr_begin && m2u < arr_end) {
                                size_t j = (size_t)((m2u - arr_begin) / stride);
                                if (j > k) {
                                    k = j - 1U;
                                    goto next_list;
                                }
                                if (++miss_waits >= 32) {
                                    main_lines = (scout_lines > lead_lo) ? (scout_lines - lead_lo) : 0U;
                                    break;
                                }
                            } else if (scout_safe_ptr(m2, 8ULL, pbase, hw_bytes)) {
                                uint16_t maid2 = scout_arena_of(m2, pbase, hw_bytes);
                                if (maid2 == cur_list_aid && maid2 != 0xFFFFU) {
                                    break;
                                }
                                if (++miss_waits >= 32) {
                                    main_lines = (scout_lines > lead_lo) ? (scout_lines - lead_lo) : 0U;
                                    break;
                                }
                            } else {
                                if (++miss_waits >= 32) {
                                    main_lines = (scout_lines > lead_lo) ? (scout_lines - lead_lo) : 0U;
                                    break;
                                }
                            }
                        } else if (++miss_waits >= 32) {
                            main_lines = (scout_lines > lead_lo) ? (scout_lines - lead_lo) : 0U;
                            break;
                        }
                    }
                    break;
                }
            }
            node = next;
        }
next_list:;
    }

done_walk:;
    (void)sink;
    __atomic_fetch_add(&scout_stat_runs, 1ULL, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_ents, ents, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_waits, waits, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_resyncs, resyncs, __ATOMIC_RELAXED);
}

static void scout_apply_affinity(int cpu) {
    if (cpu >= 0 && cpu < CPU_SETSIZE) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(cpu, &set);
        (void)pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    }
}

static void *scout_thread_fn(void *arg) {
    (void)arg;
    scout_apply_affinity(scout_pinned_cpu);
    scout_grace_tsc = scout_calibrate_grace_tsc();

    uint64_t seen_epoch = 0;
    for (;;) {
        if (__atomic_load_n(&scout_shared.shutdown, __ATOMIC_SEQ_CST)) break;

        int repin = __atomic_exchange_n(&scout_shared.repin_cpu, -1, __ATOMIC_ACQ_REL);
        if (repin >= 0 && repin < CPU_SETSIZE) {
            scout_apply_affinity(repin);
            __atomic_store_n(&scout_pinned_cpu, repin, __ATOMIC_RELEASE);
            __atomic_fetch_add(&scout_stat_repins, 1ULL, __ATOMIC_RELAXED);
        }

        uint64_t ep = __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE);
        if (ep != seen_epoch) {
            int st = __atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE);
            if (st == 1) {
                __builtin_ia32_pause();
                continue;
            }
            seen_epoch = ep;
            if (st == 2) {
                void *arr = __atomic_load_n(&scout_shared.arr, __ATOMIC_RELAXED);
                void **iter = __atomic_load_n(&scout_shared.iter_ptr, __ATOMIC_RELAXED);
                __atomic_thread_fence(__ATOMIC_ACQUIRE);
                if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) == 2 &&
                    __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) == ep &&
                    arr && iter) {
                    scout_walk_eol(arr, iter, ep);
                }
            }
            continue;
        }

        // Calibrated ~30 us grace spin to catch consecutive surfaces without futex latency
        uint64_t t0 = __builtin_ia32_rdtsc();
        int woke = 0;
        for (int i = 0; i < 4096; i++) {
            __builtin_ia32_pause();
            if (__atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != seen_epoch ||
                __atomic_load_n(&scout_shared.shutdown, __ATOMIC_ACQUIRE)) {
                woke = 1;
                break;
            }
            if ((__builtin_ia32_rdtsc() - t0) > scout_grace_tsc) break;
        }
        if (woke) continue;

        (void)__atomic_exchange_n(&scout_shared.futex_word, 0, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&scout_shared.epoch, __ATOMIC_SEQ_CST) != seen_epoch ||
            __atomic_load_n(&scout_shared.shutdown, __ATOMIC_SEQ_CST)) {
            __atomic_store_n(&scout_shared.futex_word, 1, __ATOMIC_SEQ_CST);
            continue;
        }
        syscall(SYS_futex, &scout_shared.futex_word, FUTEX_WAIT_PRIVATE, 0, NULL, NULL, 0);
    }
    return NULL;
}

static void scout_ensure_started(void) {
    if (__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) return;
    if (__atomic_load_n(&scout_start_failed, __ATOMIC_ACQUIRE)) return;
    if (__atomic_load_n(&scout_shutting_down, __ATOMIC_ACQUIRE)) return;

    futex_lock(&scout_init_lock);
    if (__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&scout_start_failed, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&scout_shutting_down, __ATOMIC_ACQUIRE)) {
        futex_unlock(&scout_init_lock);
        return;
    }

    int main_cpu = sched_getcpu();
    int pinned = scout_pick_cpu(main_cpu, &scout_main_l3_mask, &scout_core_siblings);
    __atomic_store_n(&scout_pinned_cpu, pinned, __ATOMIC_RELEASE);
    if (pinned < 0) {
        // No distinct non-sibling physical core sharing L3 (e.g. 1-core VM / taskset)
        __atomic_store_n(&scout_topology_ok, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&scout_start_failed, 1, __ATOMIC_RELEASE);
        futex_unlock(&scout_init_lock);
        return;
    }
    __atomic_store_n(&scout_topology_ok, 1, __ATOMIC_RELEASE);

    // Size scout_ht dynamically to fit <= L2 / 2 while covering lead window
    size_t l2_cap_sets = (scout_l2_bytes >> 1) / (2ULL * sizeof(ScoutHtEntry));
    uint32_t target_sets = 2048U;
    while (target_sets < 32768U && (target_sets << 1) <= l2_cap_sets) {
        target_sets <<= 1;
    }
    // Don't exceed what the lead window needs (lead_lines * 2 is plenty)
    uint32_t lead_lines = __atomic_load_n(&scout_lead_lines, __ATOMIC_ACQUIRE);
    uint32_t lead_sets = 2048U;
    while (lead_sets < target_sets && lead_sets < (lead_lines >> 1)) {
        lead_sets <<= 1;
    }
    // Minimum 8192 sets when L2 allows (>= 512 KiB L2)
    if (target_sets >= 8192U && lead_sets < 8192U) lead_sets = 8192U;
    scout_ht_sets = lead_sets;
    scout_ht_mask = scout_ht_sets - 1U;

    size_t ht_bytes = (size_t)scout_ht_sets * 2ULL * sizeof(ScoutHtEntry);
    void *hm = mmap(NULL, ht_bytes, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (hm == MAP_FAILED) {
        __atomic_store_n(&scout_topology_ok, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&scout_start_failed, 1, __ATOMIC_RELEASE);
        futex_unlock(&scout_init_lock);
        return;
    }
    scout_ht = (ScoutHtEntry *)hm;

    __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.futex_word, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&scout_shared.shutdown, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&scout_shared.repin_cpu, -1, __ATOMIC_RELEASE);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256ULL << 10);

    sigset_t all_sigs, old_sigs;
    sigfillset(&all_sigs);
    (void)pthread_sigmask(SIG_SETMASK, &all_sigs, &old_sigs);
    int rc = pthread_create(&scout_thread, &attr, scout_thread_fn, NULL);
    (void)pthread_sigmask(SIG_SETMASK, &old_sigs, NULL);
    pthread_attr_destroy(&attr);

    if (rc != 0) {
        munmap(scout_ht, ht_bytes);
        scout_ht = NULL;
        scout_ht_sets = 0;
        scout_ht_mask = 0;
        __atomic_store_n(&scout_topology_ok, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&scout_start_failed, 1, __ATOMIC_RELEASE);
        futex_unlock(&scout_init_lock);
        return;
    }
    __atomic_store_n(&scout_started, 1, __ATOMIC_RELEASE);
    futex_unlock(&scout_init_lock);
}

static ScoutSurfaceHint *scout_surface_hint(void *arr) {
    int empty = -1;
    for (int i = 0; i < SCOUT_MAX_SURFACES; i++) {
        if (scout_surfaces[i].arr == arr) return &scout_surfaces[i];
        if (empty < 0 && scout_surfaces[i].arr == NULL) empty = i;
    }
    if (empty < 0) {
        empty = (int)(scout_surface_evict++ % SCOUT_MAX_SURFACES);
    }
    scout_surfaces[empty].arr = arr;
    scout_surfaces[empty].skip_cnt = 0;
    scout_surfaces[empty].is_tiny = 0;
    return &scout_surfaces[empty];
}

static inline void scout_check_migration(void) {
    if (cfg_scout_cpu >= 0) return;
    if ((++scout_mig_check_cnt & 63U) != 0U) return;
    int cur_cpu = sched_getcpu();
    if (cur_cpu < 0 || cur_cpu >= CPU_SETSIZE) return;
    if (!CPU_ISSET(cur_cpu, &scout_main_l3_mask) ||
        CPU_ISSET(cur_cpu, &scout_core_siblings)) {
        cpu_set_t new_l3, new_sibs;
        int ncpu = scout_pick_cpu(cur_cpu, &new_l3, &new_sibs);
        if (ncpu >= 0) {
            scout_main_l3_mask = new_l3;
            scout_core_siblings = new_sibs;
            __atomic_store_n(&scout_topology_ok, 1, __ATOMIC_RELEASE);
            __atomic_store_n(&scout_shared.repin_cpu, ncpu, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&scout_topology_ok, 0, __ATOMIC_RELEASE);
        }
    }
}

static inline void scout_call_enter(void *arr, void *iter, ScoutSurfaceHint **out_sh, int *out_skip,
                                    uint64_t *out_epoch) {
    if (__builtin_expect(!__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE), 0)) {
        scout_ensure_started();
    } else if (__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) {
        scout_check_migration();
    }
    ScoutSurfaceHint *sh = scout_surface_hint(arr);
    int skip = !__atomic_load_n(&scout_topology_ok, __ATOMIC_ACQUIRE);
    if (!skip && sh && sh->is_tiny) {
        if (++sh->skip_cnt < 64U) {
            skip = 1;
        } else {
            sh->skip_cnt = 0;
        }
    }
    if (!skip) {
        size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
        size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
        if (hw_bytes > psz) hw_bytes = psz;
        size_t arr_bytes = (size_t)fa_eol.list_count * (size_t)fa_eol.entry_stride;
        if (!fa_safe_mem(arr, arr_bytes, (uintptr_t)pool_base, hw_bytes)) skip = 1;
    }
    uint64_t ep = 0;
    if (!skip && __atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) {
        int expected = 0;
        if (__atomic_compare_exchange_n(&scout_shared.state, &expected, 1, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            scout_shared.arr      = arr;
            scout_shared.iter_ptr = (void **)iter;
            ep = __atomic_add_fetch(&scout_shared.epoch, 1ULL, __ATOMIC_RELEASE);
            __atomic_store_n(&scout_shared.state, 2, __ATOMIC_RELEASE);
            if (__atomic_load_n(&scout_shared.futex_word, __ATOMIC_SEQ_CST) == 0) {
                __atomic_store_n(&scout_shared.futex_word, 1, __ATOMIC_SEQ_CST);
                syscall(SYS_futex, &scout_shared.futex_word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
            }
        } else {
            skip = 1;
        }
    }
    *out_sh = sh;
    *out_skip = skip;
    *out_epoch = ep;
}

static inline void scout_call_exit(void *arr, ScoutSurfaceHint *sh, int skip, uint64_t my_epoch) {
    if (!skip) {
        if (__atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) == my_epoch) {
            __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
        }
        if (sh) {
            uint32_t tot = 0;
            const uint8_t *base = (const uint8_t *)arr;
            const size_t lc = (size_t)fa_eol.list_count;
            const size_t st = (size_t)fa_eol.entry_stride;
            const size_t co = (size_t)fa_eol.count_off;
            for (size_t k = 0; k < lc; k++) {
                tot += *(const uint32_t *)(base + k * st + co);
            }
            sh->is_tiny = (tot < 128U) ? 1U : 0U;
        }
    }
}

static void hook_eol_scout_3arg(void *arr, int flag, void *iter) {
    ScoutSurfaceHint *sh = NULL;
    int skip = 1;
    uint64_t ep = 0;
    scout_call_enter(arr, iter, &sh, &skip, &ep);
    ((eol_update_3arg_fn)orig_scout_eol_raw)(arr, flag, iter);
    scout_call_exit(arr, sh, skip, ep);
}

static void hook_eol_scout_2arg(void *arr, void *iter) {
    ScoutSurfaceHint *sh = NULL;
    int skip = 1;
    uint64_t ep = 0;
    scout_call_enter(arr, iter, &sh, &skip, &ep);
    ((eol_update_2arg_fn)orig_scout_eol_raw)(arr, iter);
    scout_call_exit(arr, sh, skip, ep);
}

static void install_scout_hook(void) {
    if (pgsp_rec_active || !cfg_target_proc || cfg_scout <= 0) return;
    if (!fa_eol.valid) return;
    void *hook = fa_eol.has_flag ? (void *)&hook_eol_scout_3arg : (void *)&hook_eol_scout_2arg;
    if (install_trampoline_auto(fa_eol.addr, fa_eol.func_len, hook, &orig_scout_eol_raw)) {
        scout_detour_active = 1;
    }
}

static void scout_atfork_child(void) {
    if (scout_ht && scout_ht_sets > 0) {
        size_t ht_bytes = (size_t)scout_ht_sets * 2ULL * sizeof(ScoutHtEntry);
        munmap(scout_ht, ht_bytes);
    }
    scout_ht = NULL;
    scout_ht_sets = 0;
    scout_ht_mask = 0;
    __atomic_store_n(&scout_started, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shutting_down, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_start_failed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_topology_ok, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_pinned_cpu, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.epoch, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.futex_word, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.shutdown, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.repin_cpu, -1, __ATOMIC_RELEASE);
}

static void scout_shutdown(void) {
    __atomic_store_n(&scout_shutting_down, 1, __ATOMIC_RELEASE);
    futex_lock(&scout_init_lock);
    if (__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&scout_shared.shutdown, 1, __ATOMIC_SEQ_CST);
        __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
        (void)__atomic_exchange_n(&scout_shared.futex_word, 1, __ATOMIC_SEQ_CST);
        syscall(SYS_futex, &scout_shared.futex_word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
        (void)pthread_join(scout_thread, NULL);
        __atomic_store_n(&scout_started, 0, __ATOMIC_RELEASE);
    }
    futex_unlock(&scout_init_lock);
}

static void scout_format_stats(char *buf, size_t cap) {
    if (!scout_detour_active) {
        if (cap > 0) buf[0] = '\0';
        return;
    }
    uint32_t cal_cnt = 0;
    for (uint32_t k = 0; k < fa_eol.list_count && k < FA_MAX_EOL_LISTS; k++) {
        if (scout_plans[k].state > 0) cal_cnt++;
    }
    int pos = snprintf(buf, cap,
             "[FA SCOUT] mode=%d cpu=%d l2=%.0fK l3=%.0fM ht=%uK lead=%uK ch=%d cal=%u runs=%llu ents=%llu waits=%llu resyncs=%llu repins=%llu\n",
             cfg_scout, __atomic_load_n(&scout_pinned_cpu, __ATOMIC_RELAXED),
             (double)scout_l2_bytes / 1024.0,
             (double)scout_l3_bytes / (1024.0 * 1024.0),
             (uint32_t)((scout_ht_sets * 2U * sizeof(ScoutHtEntry)) >> 10),
             (__atomic_load_n(&scout_lead_lines, __ATOMIC_RELAXED) << 6) >> 10, cfg_scout_children, cal_cnt,
             __atomic_load_n(&scout_stat_runs, __ATOMIC_RELAXED),
             __atomic_load_n(&scout_stat_ents, __ATOMIC_RELAXED),
             __atomic_load_n(&scout_stat_waits, __ATOMIC_RELAXED),
             __atomic_load_n(&scout_stat_resyncs, __ATOMIC_RELAXED),
             __atomic_load_n(&scout_stat_repins, __ATOMIC_RELAXED));
    if (cfg_stats >= 2 && pos > 0 && (size_t)pos < cap) {
        char line[192];
        for (uint32_t k = 0; k < fa_eol.list_count && k < FA_MAX_EOL_LISTS; k++) {
            const FaListPlan *pl = &scout_plans[k];
            if (pl->state == 0U) continue;
            int ln = snprintf(line, sizeof(line),
                              "  [scout k=%2u] u=%u node=+0x%x body=%u ch=%u:",
                              k, pl->uniform, pl->node_off, pl->body_bytes, pl->n_children);
            for (uint8_t c = 0; c < pl->n_children && ln > 0 && (size_t)ln < sizeof(line); c++) {
                ln += snprintf(line + ln, sizeof(line) - (size_t)ln, " 0x%x(%u%s)",
                               pl->ch[c].off, pl->ch[c].lines,
                               pl->ch[c].has_sub ? "+2" : "");
            }
            if (ln > 0 && (size_t)ln < sizeof(line) - 1) {
                line[ln++] = '\n';
                line[ln] = '\0';
                fa_write_stderr(line, (size_t)ln);
            }
        }
    }
}
