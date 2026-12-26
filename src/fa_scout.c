// ============================================================================
// PDB-Guided Surgical Entity Prefetcher (FA_SCOUT) + Shared EOL Trampoline
// Modes:
//   1 = Surgical L3 PREFETCHT2 (hot body lines + 1-hop children)
//   2 = Children-only PREFETCHT2 (zero body redundancy)
//   3 = Full surgical PREFETCHT0 (hot body + 1-hop + 2-hop children)
//   4 = Hot-entity-list-filtered PREFETCHT2 (top entityUpdate classes only)
// ============================================================================

#include <sched.h>
#include <time.h>

#define SCOUT_MAX_CHILDREN 12U
#define SCOUT_HT_SETS      4096U
#define SCOUT_HT_MASK      (SCOUT_HT_SETS - 1U)

typedef struct {
    uint16_t off;
    uint8_t  lines;
    uint8_t  has_sub;
    uint16_t sub_off;
    uint8_t  sub_lines;
    uint8_t  pad;
} ScoutChildSpec;

typedef struct {
    uint16_t       node_off;
    uint16_t       body_bytes;
    uint16_t       primary_aid;
    uint8_t        n_children;
    uint8_t        state; // 0=uncalibrated, 1=calibrated
    ScoutChildSpec ch[SCOUT_MAX_CHILDREN];
} ScoutListPlan;

typedef struct {
    uintptr_t node;
    uint32_t  seq;
    uint32_t  epoch;
} ScoutHtEntry;

typedef struct __attribute__((aligned(64))) {
    void     *arr;
    void    **iter_ptr;
    uint64_t  epoch;
    int       state; // 0=IDLE, 1=ACTIVE
    int       futex_word;
    int       shutdown;
} ScoutShared;

typedef void (*eol_update_3arg_fn)(void *, int, void *);
typedef void (*eol_update_2arg_fn)(void *, void *);

static ScoutShared     scout_shared;
static ScoutHtEntry   *scout_ht;
static ScoutListPlan   scout_plans_buf[2][FA_MAX_EOL_LISTS];
static uint8_t         scout_plans_idx[FA_MAX_EOL_LISTS];
static pthread_t       scout_thread;
static int             scout_init_lock;
static int             scout_started;
static int             scout_shutting_down;
static int             scout_topology_ok;
static int             scout_pinned_cpu = -1;
static uint32_t        scout_lead_lines = 8192U; // 512 KiB default
static uint32_t        scout_lead_low   = 4096U;
static uint64_t        scout_stat_walks;
static uint64_t        scout_stat_ents;
static uint64_t        scout_stat_resyncs;

static eol_update_3arg_fn eol_orig_3arg;
static eol_update_2arg_fn eol_orig_2arg;

static inline const ScoutListPlan *scout_plan_get(size_t k) {
    uint8_t idx = __atomic_load_n(&scout_plans_idx[k], __ATOMIC_ACQUIRE) & 1U;
    return &scout_plans_buf[idx][k];
}

static inline void scout_plan_put(size_t k, const ScoutListPlan *pl) {
    uint8_t next = (__atomic_load_n(&scout_plans_idx[k], __ATOMIC_RELAXED) ^ 1U) & 1U;
    scout_plans_buf[next][k] = *pl;
    __atomic_store_n(&scout_plans_idx[k], next, __ATOMIC_RELEASE);
}

static int scout_parse_cpu_list(const char *path, cpu_set_t *out) {
    CPU_ZERO(out);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[256];
    ssize_t n = read(fd, buf, sizeof(buf) - 1U);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    const char *p = buf;
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == '\n' || *p == '\t') p++;
        if (*p < '0' || *p > '9') break;
        int a = 0;
        while (*p >= '0' && *p <= '9') { a = a * 10 + (*p - '0'); p++; }
        int b = a;
        if (*p == '-') {
            p++;
            b = 0;
            while (*p >= '0' && *p <= '9') { b = b * 10 + (*p - '0'); p++; }
        }
        if (a >= 0 && b >= a && b < CPU_SETSIZE) {
            for (int c = a; c <= b; c++) CPU_SET(c, out);
        }
    }
    return 0;
}

static int scout_pick_cpu(int main_cpu) {
    if (cfg_scout_cpu >= 0 && cfg_scout_cpu < CPU_SETSIZE) return cfg_scout_cpu;
    if (main_cpu < 0) return -1;

    cpu_set_t allowed, shared_l3, sibs;
    CPU_ZERO(&allowed);
    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0) return -1;

    char path[128];
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cache/index3/shared_cpu_list", main_cpu);
    if (scout_parse_cpu_list(path, &shared_l3) != 0) return -1;
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", main_cpu);
    if (scout_parse_cpu_list(path, &sibs) != 0) CPU_ZERO(&sibs);

    for (int c = CPU_SETSIZE - 1; c >= 0; c--) {
        if (CPU_ISSET(c, &allowed) && CPU_ISSET(c, &shared_l3) && !CPU_ISSET(c, &sibs)) {
            return c;
        }
    }
    return -1;
}

static inline int scout_ht_insert(uintptr_t node, uint32_t seq, uint32_t epoch) {
    uint32_t base = (uint32_t)(hash64((uint64_t)node) & SCOUT_HT_MASK) << 1;
    if ((scout_ht[base].epoch == epoch && scout_ht[base].node == node) ||
        (scout_ht[base + 1U].epoch == epoch && scout_ht[base + 1U].node == node)) {
        return 0;
    }
    uint32_t slot = (scout_ht[base].epoch != epoch) ? base :
                    (scout_ht[base + 1U].epoch != epoch) ? (base + 1U) :
                    ((scout_ht[base].seq <= scout_ht[base + 1U].seq) ? base : (base + 1U));
    scout_ht[slot].node  = node;
    scout_ht[slot].seq   = seq;
    scout_ht[slot].epoch = epoch;
    return 1;
}

static inline int scout_ht_lookup(uintptr_t node, uint32_t epoch, uint32_t *out_seq) {
    uint32_t base = (uint32_t)(hash64((uint64_t)node) & SCOUT_HT_MASK) << 1;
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

static size_t scout_read_l3_bytes(int cpu) {
    if (cpu < 0) return 16ULL << 20;
    char path[128];
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cache/index3/size", cpu);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 16ULL << 20;
    char buf[64];
    ssize_t n = read(fd, buf, sizeof(buf) - 1U);
    close(fd);
    if (n <= 0) return 16ULL << 20;
    buf[n] = '\0';
    size_t val = 0;
    const char *p = buf;
    while (*p >= '0' && *p <= '9') { val = val * 10U + (size_t)(*p - '0'); p++; }
    if (val == 0U) return 16ULL << 20;
    if (*p == 'K' || *p == 'k') return val << 10;
    if (*p == 'M' || *p == 'm') return val << 20;
    return val;
}

static inline void scout_prefetch(const void *p, int mode) {
    if (mode == 3 || mode == 5) __builtin_prefetch(p, 0, 3); // PREFETCHT0
    else                        __builtin_prefetch(p, 0, 1); // PREFETCHT2
}

static void scout_calibrate_list(void *node, void *sent, uintptr_t pbase,
                                 size_t hw_bytes, ScoutListPlan *out) {
    memset(out, 0, sizeof(*out));
    uint8_t *objs[32];
    uint16_t aids[32];
    uint32_t sszs[32], inners[32];
    int n = 0;
    void *cur = node;
    while (cur && cur != sent && n < 32) {
        if (!fa_safe_mem(cur, 8ULL, pbase, hw_bytes)) break;
        if (!fa_resolve_live_slot_info(cur, pbase, hw_bytes, 512U,
                                       &aids[n], &objs[n], &sszs[n], &inners[n])) {
            break;
        }
        n++;
        cur = *(void *const *)cur;
    }
    if (n < 8) return;

    uint32_t mode_in = inners[0], mode_sz = sszs[0];
    int best = 0;
    for (int i = 0; i < n; i++) {
        int c = 0;
        for (int j = 0; j < n; j++) {
            if (inners[j] == inners[i] && sszs[j] == sszs[i]) c++;
        }
        if (c > best) { best = c; mode_in = inners[i]; mode_sz = sszs[i]; }
    }
    if (best * 10 < n * 8 || mode_sz < 64U) return;

    uint16_t mode_aid = aids[0];
    uint32_t body_bytes = (mode_sz > 1536U) ? 1536U : mode_sz;
    out->node_off    = (uint16_t)mode_in;
    out->body_bytes  = (uint16_t)body_bytes;
    out->primary_aid = mode_aid;
    out->state       = 1U;

    uint32_t nch = 0;
    uint32_t scan_lim = body_bytes & ~7U;

    // 1. Priority: inline Inventory::data pointers detected via fa_inv.vtables[]
    if (fa_inv.valid && fa_inv.nvtable > 0U) {
        for (uint32_t off = 0; off + 24U <= scan_lim && nch < SCOUT_MAX_CHILDREN; off += 8U) {
            int hits = 0;
            for (int i = 0; i < n; i++) {
                if (off + 8U <= sszs[i] && fa_is_inv_vptr(*(const uintptr_t *)(objs[i] + off))) {
                    hits++;
                }
            }
            if (hits * 2 >= n) {
                uint32_t doff = off + fa_inv.data_off;
                if (doff + 8U <= scan_lim) {
                    out->ch[nch].off   = (uint16_t)doff;
                    out->ch[nch].lines = (cfg_scout == 3 || cfg_scout == 5) ? 2U : 1U;
                    nch++;
                }
            }
        }
    }

    // 2. General non-constant 1-hop live slab pointers (excluding intrusive node prev/next)
    for (uint32_t off = 0; off + 8U <= scan_lim && nch < SCOUT_MAX_CHILDREN; off += 8U) {
        if (off == mode_in || off == mode_in + 8U) continue;
        int dup = 0;
        for (uint32_t c = 0; c < nch; c++) {
            if (out->ch[c].off == off) { dup = 1; break; }
        }
        if (dup) continue;

        int valid = 0, distinct = 0;
        uintptr_t first_p = 0;
        uint8_t *sample_child = NULL;
        uint32_t sample_cssz = 0;
        for (int i = 0; i < n; i++) {
            if (off + 8U > sszs[i]) continue;
            const void *p = *(const void *const *)(objs[i] + off);
            if (!p) continue;
            uint16_t caid; uint8_t *cbase; uint32_t cssz, cinn;
            if (!fa_resolve_live_slot_info(p, pbase, hw_bytes, 0U, &caid, &cbase, &cssz, &cinn)) {
                continue;
            }
            if (cinn != 0U) continue;
            valid++;
            if (!first_p) {
                first_p = (uintptr_t)p;
                sample_child = cbase;
                sample_cssz = cssz;
            } else if ((uintptr_t)p != first_p) {
                distinct = 1;
            }
        }
        // Require >= 40% live hits and non-constant (excludes shared Prototype*/ForceData* hubs)
        if (valid * 5 >= n * 2 && distinct) {
            ScoutChildSpec *cs = &out->ch[nch++];
            cs->off   = (uint16_t)off;
            cs->lines = ((cfg_scout == 3 || cfg_scout == 5) && sample_cssz > 64U) ? 2U : 1U;
            if ((cfg_scout == 3 || cfg_scout == 5) && sample_child && sample_cssz >= 64U && sample_cssz <= 1024U) {
                for (uint32_t soff = 8U; soff + 8U <= sample_cssz && soff < 512U; soff += 8U) {
                    const void *sp = *(const void *const *)(sample_child + soff);
                    if (sp && fa_safe_mem(sp, 64ULL, pbase, hw_bytes)) {
                        cs->has_sub   = 1U;
                        cs->sub_off   = (uint16_t)soff;
                        cs->sub_lines = 1U;
                        break;
                    }
                }
            }
        }
    }
    out->n_children = (uint8_t)nch;
}

static inline int scout_is_hot_list(size_t k) {
    if (k < 64U) return (int)((fa_eol.hot_list_mask >> k) & 1ULL);
    if (k < 128U) return (int)((fa_eol.hot_list_mask_hi >> (k - 64U)) & 1ULL);
    return 0;
}

static void scout_walk_eol(void *arr_ptr, void **iter_ptr, uint64_t my_epoch) {
    const uint32_t epoch = (uint32_t)(my_epoch & 0xFFFFFFFFU);
    const size_t list_count = (size_t)fa_eol.list_count;
    const size_t stride = (size_t)fa_eol.entry_stride;
    const uintptr_t pbase = (uintptr_t)pool_base;
    const int mode = cfg_scout;
    uint8_t *arr = (uint8_t *)arr_ptr;

    __atomic_fetch_add(&scout_stat_walks, 1ULL, __ATOMIC_RELAXED);

    for (size_t k = 0; k < list_count; k++) {
        if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 1 ||
            __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) {
            return;
        }
        if (mode == 4 && !scout_is_hot_list(k)) continue;

        size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
        size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
        if (hw_bytes > psz) hw_bytes = psz;

        uint8_t *sent = arr + k * stride;
        void *node = *(void *const *)sent;
        if (!node || node == sent || !fa_safe_mem(node, 8ULL, pbase, hw_bytes)) continue;

        const ScoutListPlan *plan = scout_plan_get(k);
        if (plan->state == 0U) {
            ScoutListPlan tmp;
            scout_calibrate_list(node, sent, pbase, hw_bytes, &tmp);
            if (tmp.state == 1U) {
                scout_plan_put(k, &tmp);
                plan = scout_plan_get(k);
            } else {
                continue;
            }
        }

        uint32_t scout_lines = 0;
        uint32_t main_lines = 0;
        size_t steps = 0;
        while (node && node != sent && steps < 2000000ULL) {
            if (!fa_safe_mem(node, 8ULL, pbase, hw_bytes)) break;
            if (!scout_ht_insert((uintptr_t)node, scout_lines, epoch)) break;

            const uint8_t *obj = (const uint8_t *)((uintptr_t)node - plan->node_off);
            if (fa_safe_mem(obj, plan->body_bytes, pbase, hw_bytes)) {
                // Body hints: skipped in mode 2 (children-only)
                if (mode == 5) {
                    uintptr_t node_line = ((uintptr_t)obj + plan->node_off) >> 6;
                    for (uint32_t lo = 0; lo < plan->body_bytes; lo += 64U) {
                        uintptr_t l = (uintptr_t)(obj + lo) >> 6;
                        if (l != node_line) {
                            scout_prefetch(obj + lo, mode);
                            scout_lines++;
                        }
                    }
                } else if (mode != 2) {
                    uintptr_t node_line = ((uintptr_t)obj + plan->node_off) >> 6;
                    uintptr_t prev_line = 0;
                    uintptr_t l0 = (uintptr_t)obj >> 6;
                    if (l0 != node_line) {
                        scout_prefetch(obj, mode);
                        prev_line = l0;
                        scout_lines++;
                    }
                    if (mode == 3) {
                        for (uint32_t lo = 64U; lo < 256U && lo < plan->body_bytes; lo += 64U) {
                            uintptr_t l = (uintptr_t)(obj + lo) >> 6;
                            if (l != node_line && l != prev_line) {
                                scout_prefetch(obj + lo, mode);
                                prev_line = l;
                                scout_lines++;
                            }
                        }
                    }
                    for (uint8_t c = 0; c < plan->n_children; c++) {
                        uint32_t off = plan->ch[c].off;
                        if (off + 8U > plan->body_bytes) continue;
                        uintptr_t l = (uintptr_t)(obj + off) >> 6;
                        if (l == prev_line || l == node_line) continue;
                        scout_prefetch(obj + off, mode);
                        prev_line = l;
                        scout_lines++;
                    }
                }
                // 1-hop (and mode-3 2-hop) child hints
                for (uint8_t c = 0; c < plan->n_children; c++) {
                    const ScoutChildSpec *cs = &plan->ch[c];
                    if (cs->off + 8U > plan->body_bytes) continue;
                    const uint8_t *cp = *(const uint8_t *const *)(obj + cs->off);
                    if (!cp || !fa_safe_mem(cp, (size_t)cs->lines << 6, pbase, hw_bytes)) continue;
                    for (uint8_t li = 0; li < cs->lines; li++) {
                        scout_prefetch(cp + ((size_t)li << 6), mode);
                        scout_lines++;
                    }
                    if (cs->has_sub && fa_safe_mem(cp, (size_t)cs->sub_off + 8ULL, pbase, hw_bytes)) {
                        const void *sp = *(const void *const *)(cp + cs->sub_off);
                        if (sp && fa_safe_mem(sp, 64ULL, pbase, hw_bytes)) {
                            scout_prefetch(sp, mode);
                            scout_lines++;
                        }
                    }
                }
            }

            // Pace against main thread's live iterator pointer
            if ((steps & 7U) == 7U && iter_ptr) {
                if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 1 ||
                    __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) {
                    return;
                }
                void *mn = __atomic_load_n(iter_ptr, __ATOMIC_RELAXED);
                if (mn && mn != sent) {
                    uint32_t mseq = 0;
                    if (scout_ht_lookup((uintptr_t)mn, epoch, &mseq)) {
                        main_lines = mseq;
                    } else if (fa_safe_mem(mn, 8ULL, pbase, hw_bytes)) {
                        // Main jumped ahead of us; resync cleanly
                        node = mn;
                        __atomic_fetch_add(&scout_stat_resyncs, 1ULL, __ATOMIC_RELAXED);
                        steps++;
                        continue;
                    }
                }
                while (scout_lines - main_lines >= scout_lead_lines) {
                    if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 1 ||
                        __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) {
                        return;
                    }
                    for (int p = 0; p < 16; p++) __builtin_ia32_pause();
                    mn = __atomic_load_n(iter_ptr, __ATOMIC_RELAXED);
                    if (mn && mn != sent) {
                        uint32_t mseq = 0;
                        if (scout_ht_lookup((uintptr_t)mn, epoch, &mseq)) {
                            main_lines = mseq;
                        } else {
                            break;
                        }
                    } else {
                        break;
                    }
                    if (scout_lines - main_lines <= scout_lead_low) break;
                }
            }

            node = *(void *const *)node;
            steps++;
        }
        __atomic_fetch_add(&scout_stat_ents, steps, __ATOMIC_RELAXED);
    }
}

static void *scout_thread_main(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "fa-scout");
    if (scout_pinned_cpu >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(scout_pinned_cpu, &set);
        (void)pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    }

    uint64_t seen_epoch = 0;
    for (;;) {
        if (__atomic_load_n(&scout_shared.shutdown, __ATOMIC_ACQUIRE)) break;
        uint64_t ep = __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE);
        if (ep != seen_epoch && __atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) == 1) {
            seen_epoch = ep;
            void *arr = __atomic_load_n(&scout_shared.arr, __ATOMIC_ACQUIRE);
            void **it = __atomic_load_n(&scout_shared.iter_ptr, __ATOMIC_ACQUIRE);
            if (arr && it) {
                scout_walk_eol(arr, it, ep);
            }
            continue;
        }
        __atomic_store_n(&scout_shared.futex_word, 0, __ATOMIC_RELEASE);
        if (__atomic_load_n(&scout_shared.shutdown, __ATOMIC_ACQUIRE)) break;
        if (__atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != seen_epoch) continue;
        syscall(SYS_futex, &scout_shared.futex_word, FUTEX_WAIT_PRIVATE, 0, NULL, NULL, 0);
    }
    return NULL;
}

static void scout_ensure_started(void) {
    if (__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) return;
    if (__atomic_load_n(&scout_shutting_down, __ATOMIC_ACQUIRE)) return;

    futex_lock(&scout_init_lock);
    if (scout_started || scout_shutting_down) {
        futex_unlock(&scout_init_lock);
        return;
    }
    int main_cpu = sched_getcpu();
    scout_pinned_cpu = scout_pick_cpu(main_cpu);
    if (scout_pinned_cpu < 0) {
        scout_topology_ok = 0;
        scout_shutting_down = 1;
        futex_unlock(&scout_init_lock);
        return;
    }
    scout_topology_ok = 1;

    uint32_t kb;
    if (cfg_scout_lead_kb > 0) {
        kb = (uint32_t)cfg_scout_lead_kb;
    } else if (cfg_scout == 5) {
        size_t l3 = scout_read_l3_bytes(main_cpu);
        kb = (uint32_t)((l3 >> 4) >> 10);
        if (kb < 256U) kb = 256U;
    } else {
        kb = 512U;
    }
    if (kb < 64U) kb = 64U;
    if (kb > 4096U) kb = 4096U;
    scout_lead_lines = kb << 4;
    scout_lead_low   = (cfg_scout == 5) ? ((scout_lead_lines * 3U) >> 2) : (scout_lead_lines >> 1);

    if (!scout_ht) {
        size_t hsz = (size_t)SCOUT_HT_SETS * 2U * sizeof(ScoutHtEntry);
        void *m = mmap(NULL, hsz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) {
            scout_shutting_down = 1;
            futex_unlock(&scout_init_lock);
            return;
        }
        scout_ht = (ScoutHtEntry *)m;
    }

    if (pthread_create(&scout_thread, NULL, scout_thread_main, NULL) == 0) {
        __atomic_store_n(&scout_started, 1, __ATOMIC_RELEASE);
        scout_active = 1;
    } else {
        scout_shutting_down = 1;
    }
    futex_unlock(&scout_init_lock);
}

static void fa_scout_begin_eol(void *arr, void *iter) {
    if (cfg_scout <= 0 || !fa_eol.valid) return;
    scout_ensure_started();
    if (!__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) return;

    __atomic_store_n(&scout_shared.arr, arr, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.iter_ptr, (void **)iter, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.state, 1, __ATOMIC_RELEASE);
    __atomic_fetch_add(&scout_shared.epoch, 1ULL, __ATOMIC_ACQ_REL);
    if (__atomic_exchange_n(&scout_shared.futex_word, 1, __ATOMIC_ACQ_REL) == 0) {
        syscall(SYS_futex, &scout_shared.futex_word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
    }
}

static void fa_scout_end_eol(void) {
    if (!__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
}

static void fa_scout_shutdown(void) {
    __atomic_store_n(&scout_shutting_down, 1, __ATOMIC_RELEASE);
    if (!__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.shutdown, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.futex_word, 1, __ATOMIC_RELEASE);
    syscall(SYS_futex, &scout_shared.futex_word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
    pthread_join(scout_thread, NULL);
    __atomic_store_n(&scout_started, 0, __ATOMIC_RELEASE);
    if (scout_ht) {
        size_t hsz = (size_t)SCOUT_HT_SETS * 2U * sizeof(ScoutHtEntry);
        munmap(scout_ht, hsz);
        scout_ht = NULL;
    }
}

static void fa_eol_wrapper_3arg(void *arr, int flag, void *iter) {
    if (cfg_repack > 0) fa_repack_on_eol(arr);
    if (cfg_scout > 0)  fa_scout_begin_eol(arr, iter);
    eol_orig_3arg(arr, flag, iter);
    if (cfg_scout > 0)  fa_scout_end_eol();
}

static void fa_eol_wrapper_2arg(void *arr, void *iter) {
    if (cfg_repack > 0) fa_repack_on_eol(arr);
    if (cfg_scout > 0)  fa_scout_begin_eol(arr, iter);
    eol_orig_2arg(arr, iter);
    if (cfg_scout > 0)  fa_scout_end_eol();
}

static void install_eol_detour(void) {
    if (!cfg_target_proc || (cfg_repack <= 0 && cfg_scout <= 0)) return;
    if (!fa_eol.valid) return;

    void *tr = fa_build_trampoline(fa_eol.addr, fa_eol.func_len);
    if (!tr) return;
    if (fa_eol.has_flag) {
        eol_orig_3arg = (eol_update_3arg_fn)tr;
        if (!fa_patch_entry_jmp(fa_eol.addr, (void *)fa_eol_wrapper_3arg)) return;
    } else {
        eol_orig_2arg = (eol_update_2arg_fn)tr;
        if (!fa_patch_entry_jmp(fa_eol.addr, (void *)fa_eol_wrapper_2arg)) return;
    }
    eol_detour_active = 1;
    if (cfg_repack > 0 && fa_inv.valid && fa_inv.nvtable > 0U) repack_active = 1;
}
