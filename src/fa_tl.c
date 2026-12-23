// ============================================================================
// Universal TransportLineManager::update AMAC Prefetch Detour (FA_TL_OPT)
// Auto-discovered via .symtab & machine-code decode (Factorio 2.0 & 2.1+).
// Preserves live-iterator mutation invariant (*iter_ptr updated before call).
// ============================================================================

typedef enum { TL_T0, TL_NTA, TL_WRITE } TlHint;
static int tl_write_active;

typedef void (*tl_worker_fn)(void *, uint32_t);
typedef void (*fa_tl_upd_fn)(void *, uint64_t, uint32_t);
typedef void (*fa_tl_fin_fn)(void *, size_t);

typedef struct {
    uintptr_t vtable;
    uint8_t  *mt_out;
} FaTlThreadContext;

static FaListPlan tl_plan;
enum { TL_PENDING, TL_SAMPLING, TL_READY, TL_EXHAUSTED };
static int tl_plan_cal_state;
static unsigned tl_attempts;

typedef struct {
    uint32_t first, second;
} TlChildren;

static inline TlChildren tl_children(const FaListPlan *plan, unsigned count) {
    // Offset zero is excluded by the sampler.
    return (TlChildren){
        count && plan->n_children ? plan->ch[0].off : 0,
        count >= 2 && plan->n_children >= 2 ? plan->ch[1].off : 0
    };
}

typedef struct {
    uint64_t groups, empty_groups, lines, resyncs;
} TlStats;

static TlStats tl_totals;

// Merge once per worker invocation. No shared counter writes in the line loop.
static __attribute__((noinline)) void tl_merge_stats(const TlStats *s) {
    if (!s->groups) return;
    __atomic_fetch_add(&tl_totals.groups, s->groups, __ATOMIC_RELAXED);
    __atomic_fetch_add(&tl_totals.empty_groups, s->empty_groups, __ATOMIC_RELAXED);
    __atomic_fetch_add(&tl_totals.lines, s->lines, __ATOMIC_RELAXED);
    __atomic_fetch_add(&tl_totals.resyncs, s->resyncs, __ATOMIC_RELAXED);
}

static void tl_format_stats(char *buf, size_t cap) {
    unsigned long long groups = __atomic_load_n(&tl_totals.groups, __ATOMIC_RELAXED);
    unsigned long long empty = __atomic_load_n(&tl_totals.empty_groups, __ATOMIC_RELAXED);
    unsigned long long lines = __atomic_load_n(&tl_totals.lines, __ATOMIC_RELAXED);
    unsigned long long resyncs = __atomic_load_n(&tl_totals.resyncs, __ATOMIC_RELAXED);
    int state = __atomic_load_n(&tl_plan_cal_state, __ATOMIC_ACQUIRE);
    int stable = state == TL_READY || state == TL_EXHAUSTED;
    unsigned n = stable ? tl_plan.n_children : 0;
    unsigned used = state == TL_READY ? n : 0;
    if (used > (unsigned)cfg_tl_children) used = (unsigned)cfg_tl_children;
    char offsets[FA_MAX_CHILDREN * 8 + 1] = {0};
    size_t pos = 0;
    for (unsigned i = 0; i < n; ++i)
        pos += (size_t)snprintf(offsets + pos, sizeof(offsets) - pos, "%s0x%x",
                                i ? "," : "", tl_plan.ch[i].off);
    snprintf(buf, cap, "[FA TL] groups=%llu empty_groups=%llu lines=%llu avg_len=%.3f "
             "body_bytes=%u node_off=0x%x decoded_off=0x%x n_ch=%u ch=[%s] resyncs=%llu write=%d "
             "attempts=%u used_ch=%u\n",
             groups, empty, lines, groups ? (double)lines / groups : 0.0,
             stable ? tl_plan.body_bytes : 0, stable ? tl_plan.node_off : 0,
             0U - (uint32_t)fa_tlm.node_delta, n, offsets, resyncs, tl_write_active,
             __atomic_load_n(&tl_attempts, __ATOMIC_RELAXED), used);
}

static void tl_print_stats(void) {
    char buf[512];
    tl_format_stats(buf, sizeof(buf));
    fa_write_stderr(buf, strlen(buf));
}

// Only the winning worker samples the list. Other workers use body hints
// until a later group sees the published plan. Short lists can fail sampling.
static __attribute__((noinline)) int tl_try_calibrate(const void *cur, const void *sent,
                                                      uintptr_t pbase, size_t hw_bytes) {
    int expected = TL_PENDING;
    if (!__atomic_compare_exchange_n(&tl_plan_cal_state, &expected, TL_SAMPLING, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return expected;

    unsigned attempt = __atomic_add_fetch(&tl_attempts, 1, __ATOMIC_RELAXED);
    FaListPlan tmp;
    int sampled = fa_calibrate_list_with_hubs(cur, sent, 0, pbase, hw_bytes, &tmp, NULL, 1);
    // Keep the last sample for diagnostics, even if its layout was unusable.
    // Workers may only read it after a terminal state has been published.
    if (sampled) tl_plan = tmp;
    int usable = sampled && tmp.uniform && tmp.n_children &&
                 tmp.node_off == 0U - (uint32_t)fa_tlm.node_delta;
    int state = usable ? TL_READY : attempt >= 16 ? TL_EXHAUSTED : TL_PENDING;
    __atomic_store_n(&tl_plan_cal_state, state, __ATOMIC_RELEASE);
    return state;
}

// A stale estimate can only change the size of the next exclusive claim.
static inline size_t tl_claim_size(size_t batch, size_t count, size_t estimate) {
    size_t left = estimate < count ? count - estimate : 0;
    if (left <= 16) return 1;
    return left <= 64 && batch > 4 ? 4 : batch;
}

static inline __attribute__((always_inline))
void tl_prefetch_pair(const uint8_t *base, TlHint hint) {
    if (hint == TL_WRITE) {
        fa_prefetch_write(base);
        fa_prefetch_write(base + 64);
    } else if (hint == TL_NTA) {
        __builtin_prefetch(base, 0, 0);
        __builtin_prefetch(base + 64, 0, 0);
    } else {
        __builtin_prefetch(base, 0, 3);
        __builtin_prefetch(base + 64, 0, 3);
    }
}

static inline __attribute__((always_inline))
void tl_prefetch_lines(const uint8_t *base, uint32_t lines, TlHint hint) {
    if (hint == TL_WRITE) {
        tl_prefetch_pair(base, hint);
        return;
    }
    // Keep the calibrated bounds visible to the compiler when it unrolls the loop.
    if (lines < 2U) lines = 2U;
    if (lines > 8U) lines = 8U;
    for (uint32_t i = 0; i < lines; i++) {
        const uint8_t *line = base + ((size_t)i << 6);
        if (hint == TL_NTA) __builtin_prefetch(line, 0, 0);
        else __builtin_prefetch(line, 0, 3);
    }
}

// The pool snapshot ends at a page boundary. An aligned pointer-sized
// load cannot straddle two allocator pages.
static inline int tl_word_live(uintptr_t addr, uintptr_t pbase, size_t hw_bytes) {
    uintptr_t off = addr - pbase;
    if ((addr & (sizeof(void *) - 1U)) || off >= hw_bytes) return 0;
    size_t page = off >> PAGE_SHIFT;
    return (__atomic_load_n(&page_live_bm[page >> 6], __ATOMIC_ACQUIRE) >> (page & 63U)) & 1U;
}

static inline uintptr_t tl_child_target(uintptr_t child, uintptr_t obj,
                                        uintptr_t pbase, size_t hw_bytes) {
    // Only the hint uses this address. Redirect null and out-of-pool targets
    // to the owned object without a data-dependent branch.
    __asm__("cmp %[size], %[off]\n\tcmovae %[obj], %[child]"
            : [child] "+r"(child)
            : [off] "r"(child - pbase), [size] "r"(hw_bytes), [obj] "r"(obj)
            : "cc");
    return child;
}

static inline __attribute__((always_inline))
void tl_prefetch_child(uintptr_t obj, uint32_t field, uintptr_t pbase, size_t hw_bytes, TlHint hint) {
    uintptr_t addr = obj + field;
    // The sample describes a majority layout. Check the actual source word
    // before loading, even when the object itself is known to be live.
    if (!tl_word_live(addr, pbase, hw_bytes)) return;
    uintptr_t child = *(const uintptr_t *)addr;
    const void *target = (const void *)tl_child_target(child, obj, pbase, hw_bytes);
    if (hint == TL_WRITE) fa_prefetch_write(target);
    else __builtin_prefetch(target, 0, 3);
}

static inline __attribute__((always_inline))
void fa_tlm_update_impl(void *tlm_ptr, uint32_t worker_idx, int mode, TlHint hint, int stats) {
    TlStats counts = {0};
    uint8_t *tlm = (uint8_t *)tlm_ptr;
    uint8_t *mt_beg = *(uint8_t **)(tlm + fa_tlm.mt_begin_off);
    uint8_t *mt_end = *(uint8_t **)(tlm + fa_tlm.mt_end_off);
    const size_t mt_stride = (size_t)fa_tlm.mt_stride;
    size_t mt_cnt = (size_t)(mt_end - mt_beg) / mt_stride;
    if (__builtin_expect((size_t)worker_idx >= mt_cnt, 0)) return;

    uint8_t *map_ptr = *(uint8_t **)(tlm + fa_tlm.map_ptr_off);
    uint64_t map_tick = *(uint64_t *)(map_ptr + fa_tlm.tick_in_map_off);
    uint8_t *mt_out = mt_beg + (size_t)worker_idx * mt_stride;
    FaTlThreadContext ctx = { fa_tlm.ctx_vtable_addr, mt_out };

    size_t *atomic_idx = (size_t *)(tlm + fa_tlm.atomic_off);
    void *const *groups_beg = *(void *const *const *)(tlm + fa_tlm.groups_begin_off);
    void *const *groups_end = *(void *const *const *)(tlm + fa_tlm.groups_end_off);
    size_t gcount = (size_t)(groups_end - groups_beg);

    fa_tl_upd_fn tl_upd = (fa_tl_upd_fn)fa_tlm.tl_update_addr;
    fa_tl_fin_fn fin_fn = (fa_tl_fin_fn)fa_tlm.finish_addr;

    const size_t ctx_off  = (size_t)fa_tlm.grp_ctx_off;
    const size_t id_off   = (size_t)fa_tlm.grp_id_off;
    const size_t sent_off = (size_t)fa_tlm.grp_sent_off;
    const size_t iter_off = (size_t)fa_tlm.grp_iter_off;
    const intptr_t ndelta = (intptr_t)fa_tlm.node_delta;

    const size_t batch = (size_t)cfg_tl_batch;

    int plan_ready = 0;
    TlChildren children = {0};
    const unsigned child_count = (unsigned)cfg_tl_children;
    uint32_t body_lines = 5U;
    uintptr_t pbase = 0;
    size_t hw_bytes = 0;
    if (mode <= 2) {
        pbase = (uintptr_t)pool_base;
        hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
        size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
        if (hw_bytes > psz) hw_bytes = psz;
    }

    for (;;) {
        size_t step = batch;
        if (batch > 1)
            step = tl_claim_size(batch, gcount, __atomic_load_n(atomic_idx, __ATOMIC_RELAXED));
        size_t start = __atomic_fetch_add(atomic_idx, step, __ATOMIC_RELAXED);
        if (start >= gcount) break;
        size_t stop = step < gcount - start ? start + step : gcount;

        for (size_t g = start; g < stop; g++) {
            uint8_t *grp = (uint8_t *)groups_beg[g];
            // Only inspect groups in our own claim. Prime the next head and
            // the following group's header without carrying either across a call.
            if (mode != 4 && g + 1U < stop) {
                if (g + 2U < stop) {
                    const uint8_t *later = groups_beg[g + 2U];
                    __builtin_prefetch(later + sent_off, 0, 3);
                    __builtin_prefetch(later + ctx_off, 0, 3);
                }
                const uint8_t *next_sent = (const uint8_t *)groups_beg[g + 1U] + sent_off;
                const uint8_t *head = *(const uint8_t *const *)next_sent;
                if (head != next_sent) tl_prefetch_pair(head + ndelta, hint);
            }

            uint8_t *sent = grp + sent_off;
            void *cur = *(void *const *)sent;
            if (stats) {
                counts.groups++;
                counts.empty_groups += cur == sent;
            }
            if (cur == sent) {
                fin_fn(mt_out, *(const uint32_t *)(grp + id_off));
                continue;
            }

            void **saved_ctx_slot = (void **)(grp + ctx_off);
            void *saved_ctx = *saved_ctx_slot;
            void **iter_ptr = (void **)(grp + iter_off);
            *saved_ctx_slot = &ctx;
            *iter_ptr = cur;

            if (mode <= 2) {
                // A published plan is immutable. Reuse its settings across all batches.
                if (!plan_ready) {
                    int state = __atomic_load_n(&tl_plan_cal_state, __ATOMIC_ACQUIRE);
                    if (state == TL_PENDING) state = tl_try_calibrate(cur, sent, pbase, hw_bytes);
                    plan_ready = state == TL_READY || state == TL_EXHAUSTED;
                    if (state == TL_READY) {
                        children = tl_children(&tl_plan, child_count);
                        body_lines = (tl_plan.body_bytes + 63U) >> 6;
                    }
                }

                // Seed the second line. The two-ahead step covers the rest,
                // including the tail, without repeating its body at the sentinel.
                void *second = *(void *const *)cur;
                if (second != sent)
                    tl_prefetch_lines((const uint8_t *)second + ndelta, body_lines, hint);
            }

            while (cur != sent) {
                void *n1 = *(void *const *)cur;
                *iter_ptr = n1;
                if (mode != 4 && n1 != sent) {
                    if (mode == 3) {
                        tl_prefetch_pair((const uint8_t *)n1 + ndelta, hint);
                    } else {
                        void *n2 = *(void *const *)n1;
                        if (n2 != sent)
                            tl_prefetch_lines((const uint8_t *)n2 + ndelta, body_lines, hint);
                        if (children.first) {
                            uintptr_t obj = (uintptr_t)n1 + ndelta;
                            tl_prefetch_child(obj, children.first, pbase, hw_bytes, hint);
                            if (children.second)
                                tl_prefetch_child(obj, children.second, pbase, hw_bytes, hint);
                        }
                    }
                }
                // The update may unlink n1 or insert another line. Only the
                // live iterator decides which line is visited next.
                tl_upd((uint8_t *)cur + ndelta, map_tick, 0U);
                cur = *iter_ptr;
                if (stats) {
                    counts.lines++;
                    counts.resyncs += cur != n1;
                }
            }

            *iter_ptr = NULL;
            *saved_ctx_slot = saved_ctx;
            uint32_t gid = *(const uint32_t *)(grp + id_off);
            fin_fn(mt_out, (size_t)gid);
        }
    }
    if (stats) tl_merge_stats(&counts);
}

// Resolve the hint policy once, before the first group is claimed.
static void fa_tlm_update_t0(void *tlm, uint32_t worker) {
    fa_tlm_update_impl(tlm, worker, 1, TL_T0, cfg_stats);
}

static void fa_tlm_update_nta(void *tlm, uint32_t worker) {
    fa_tlm_update_impl(tlm, worker, 2, TL_NTA, cfg_stats);
}

static void fa_tlm_update_one_ahead(void *tlm, uint32_t worker) {
    fa_tlm_update_impl(tlm, worker, 3, TL_T0, cfg_stats);
}

static void fa_tlm_update_batch(void *tlm, uint32_t worker) {
    fa_tlm_update_impl(tlm, worker, 4, TL_T0, 0);
}

static void fa_tlm_update_batch_stats(void *tlm, uint32_t worker) {
    fa_tlm_update_impl(tlm, worker, 4, TL_T0, 1);
}

static void fa_tlm_update_write(void *tlm, uint32_t worker) {
    fa_tlm_update_impl(tlm, worker, 1, TL_WRITE, cfg_stats);
}

static void fa_tlm_update_one_write(void *tlm, uint32_t worker) {
    fa_tlm_update_impl(tlm, worker, 3, TL_WRITE, cfg_stats);
}

static tl_worker_fn tl_select_update(void) {
    if (cfg_tl_opt == 4) return cfg_stats ? fa_tlm_update_batch_stats : fa_tlm_update_batch;
    if (cfg_tl_prefetchw && fa_has_prefetchw())
        return cfg_tl_opt == 3 ? fa_tlm_update_one_write : fa_tlm_update_write;
    if (cfg_tl_opt == 3) return fa_tlm_update_one_ahead;
    if (cfg_tl_opt == 2) return fa_tlm_update_nta;
    return fa_tlm_update_t0;
}

static void install_tl_detour(void) {
    if (!cfg_target_proc || cfg_tl_opt <= 0) return;
    if (!fa_tlm.valid || fa_tlm.is_v11 || !fa_tlm.detour_valid) return;
    tl_worker_fn update = tl_select_update();
    if (install_detour_replace(fa_tlm.addr, fa_tlm.func_len, (void *)update)) {
        tl_write_active = update == fa_tlm_update_write || update == fa_tlm_update_one_write;
        tl_detour_active = 1;
    } else if (cfg_stats) {
        static const char msg[] = "[FA] warn: tlm_update prologue rejected, detour skipped\n";
        fa_write_stderr(msg, sizeof(msg) - 1);
    }
}
