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

static inline unsigned tl_body_lines(const FaListPlan *plan, unsigned requested, intptr_t delta) {
    if (!plan->uniform || plan->node_off != (uintptr_t)-delta) return 2;
    if (requested >= 4 && plan->body_bytes > 192) return 4;
    if (requested >= 3 && plan->body_bytes > 128) return 3;
    return 2;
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
    unsigned lines_hinted = cfg_tl_opt == 4 ? 0 : 2;
    if (cfg_tl_opt <= 2 && stable)
        lines_hinted = tl_body_lines(&tl_plan, cfg_tl_lines, fa_tlm.node_delta);
    char offsets[FA_MAX_CHILDREN * 8 + 1] = {0};
    size_t pos = 0;
    for (unsigned i = 0; i < n; ++i)
        pos += (size_t)snprintf(offsets + pos, sizeof(offsets) - pos, "%s0x%x",
                                i ? "," : "", tl_plan.ch[i].off);
    snprintf(buf, cap, "[FA TL] groups=%llu empty_groups=%llu lines=%llu avg_len=%.3f "
             "body_bytes=%u node_off=0x%x decoded_off=0x%x n_ch=%u ch=[%s] resyncs=%llu write=%d "
             "attempts=%u used_ch=%u d1=%d d2=%d body_lines=%u\n",
             groups, empty, lines, groups ? (double)lines / groups : 0.0,
             stable ? tl_plan.body_bytes : 0, stable ? tl_plan.node_off : 0,
             0U - (uint32_t)fa_tlm.node_delta, n, offsets, resyncs, tl_write_active,
             __atomic_load_n(&tl_attempts, __ATOMIC_RELAXED), used,
             cfg_tl_opt <= 2 ? cfg_tl_d1 : cfg_tl_opt == 3, used ? cfg_tl_d2 : 0, lines_hinted);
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

// The burst covers consecutive cache lines starting with the line containing
// base. An unaligned base can put the node beyond the burst even at +0x78.
static inline int tl_node_needs_hint(uintptr_t base, uintptr_t node, unsigned lines) {
    return node - (base & ~(uintptr_t)63) >= (uintptr_t)lines * 64;
}

static inline __attribute__((always_inline))
void tl_prefetch_body(const void *node, intptr_t delta, TlHint hint, unsigned lines) {
    const uint8_t *base = (const uint8_t *)node + delta;
    tl_prefetch_pair(base, hint);
    if (lines >= 3) __builtin_prefetch(base + 128, 0, 0);
    if (lines >= 4) __builtin_prefetch(base + 192, 0, 0);
    if (__builtin_expect(tl_node_needs_hint((uintptr_t)base, (uintptr_t)node, lines), 0))
        __builtin_prefetch(node, 0, 3);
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
void tl_prefetch_child(uintptr_t node, uintptr_t obj, uint32_t field,
                       uintptr_t pbase, size_t hw_bytes, TlHint hint) {
    uintptr_t addr = obj + field;
    // An aligned field on the owned node's page needs no bitmap load.
    // The sampled layout alone cannot authorize a load from another page.
    if ((addr - pbase) >= hw_bytes || (addr & (sizeof(void *) - 1U))) return;
    if (__builtin_expect((addr ^ node) >= PAGE_SIZE, 0) && !tl_word_live(addr, pbase, hw_bytes)) return;
    uintptr_t child;
    memcpy(&child, (const void *)addr, sizeof(child));
    const void *target = (const void *)tl_child_target(child, obj, pbase, hw_bytes);
    if (hint == TL_WRITE) fa_prefetch_write(target);
    else __builtin_prefetch(target, 0, 3);
}

typedef struct {
    uintptr_t pool;
    size_t bytes;
    intptr_t delta;
    fa_tl_upd_fn update;
    uint64_t tick;
    unsigned d1, d2;
    TlChildren children;
} TlWalk;

// An update can unlink a *later* node without changing the live iterator.
// Compare cached links in list order before dereferencing a saved successor.
// For D1=2 only the actual next pointer is needed. The extra checks at 3/4
// use addresses already in the ring, without chasing another dependent chain.
static inline int tl_window_matches(void *const *ring, size_t k, unsigned d,
                                    void *next, const void *sent) {
    if (ring[(k + 1) & 7] != next) return 0;
    if (d == 2) return 1;
    void *second = ring[(k + 2) & 7];
    if (*(void *const *)next != second) return 0;
    return d == 3 || second == sent || *(void *const *)second == ring[(k + 3) & 7];
}

static inline __attribute__((always_inline))
void tl_roll(const TlWalk *walk, void *cur, void *sent, void **iter, TlStats *counts,
             TlHint hint, unsigned lines) {
    const TlWalk w = *walk;
    const unsigned d = w.d1;
    void *ring[8];
    size_t k = 0, resyncs = 0;
    int seed = 1;
    while (cur != sent) {
        void *next = *(void *const *)cur;
        *iter = next;
        if (next != sent) {
            if (!seed && __builtin_expect(!tl_window_matches(ring, k, d, next, sent), 0)) {
                ++resyncs;
                seed = 1;
            }
            if (__builtin_expect(seed, 0)) {
                // Populate through D1-1. Sentinel padding drains short groups.
                void *p = next;
                for (unsigned j = 1; j < d; ++j) {
                    ring[(k + j) & 7] = p;
                    if (p == sent) continue;
                    tl_prefetch_body(p, w.delta, hint, lines);
                    if (j + 1 < d) p = *(void *const *)p;
                }
            }

            // Seeding or tl_window_matches established a live path to pf
            // in this owned group, even for nodes outside the allocator pool.
            void *pf = ring[(k + d - 1) & 7];
            if (pf != sent) {
                pf = *(void *const *)pf;
                if (pf != sent) tl_prefetch_body(pf, w.delta, hint, lines);
            }
            // Fill the last slot before the child stage, including D2 == D1.
            ring[(k + d) & 7] = pf;

            if (w.children.first) {
                void *node = ring[(k + w.d2) & 7];
                if (node != sent) {
                    uintptr_t obj = (uintptr_t)node + w.delta;
                    tl_prefetch_child((uintptr_t)node, obj, w.children.first, w.pool, w.bytes, hint);
                    if (w.children.second)
                        tl_prefetch_child((uintptr_t)node, obj, w.children.second, w.pool, w.bytes, hint);
                }
            }
        }
        w.update((uint8_t *)cur + w.delta, w.tick, 0U);
        cur = *iter;
        seed = cur != next;
        resyncs += seed;
        ++k;
    }
    counts->lines += k;
    counts->resyncs += resyncs;
}

// Keep the optional wider bursts out of the default two-line worker.
#define TL_WIDE(name, hint, lines) \
    static __attribute__((noinline)) void tl_ ## name ## _ ## lines( \
        const TlWalk *w, void *cur, void *sent, void **iter, TlStats *counts) { \
        tl_roll(w, cur, sent, iter, counts, hint, lines); \
    }
TL_WIDE(t0, TL_T0, 3)
TL_WIDE(t0, TL_T0, 4)
TL_WIDE(nta, TL_NTA, 3)
TL_WIDE(nta, TL_NTA, 4)
TL_WIDE(write, TL_WRITE, 3)
TL_WIDE(write, TL_WRITE, 4)
#undef TL_WIDE

typedef void (*tl_wide_fn)(const TlWalk *, void *, void *, void **, TlStats *);

static inline tl_wide_fn tl_select_wide(TlHint hint, unsigned lines) {
    if (lines == 2) return NULL;
    if (hint == TL_WRITE) return lines == 3 ? tl_write_3 : tl_write_4;
    if (hint == TL_NTA) return lines == 3 ? tl_nta_3 : tl_nta_4;
    return lines == 3 ? tl_t0_3 : tl_t0_4;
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
    TlWalk walk = { .delta = ndelta, .tick = map_tick, .update = tl_upd,
                    .d1 = (unsigned)cfg_tl_d1, .d2 = (unsigned)cfg_tl_d2 };
    const unsigned child_count = (unsigned)cfg_tl_children;
    const unsigned requested = (unsigned)cfg_tl_lines;
    tl_wide_fn wide = NULL;
    if (mode <= 2) {
        walk.pool = (uintptr_t)pool_base;
        walk.bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
        size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
        if (walk.bytes > psz) walk.bytes = psz;
        plan_ready = !stats && !child_count && requested == 2;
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
                if (head != next_sent) tl_prefetch_body(head, ndelta, hint, 2);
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
                if (!plan_ready) {
                    int state = __atomic_load_n(&tl_plan_cal_state, __ATOMIC_ACQUIRE);
                    if (state == TL_PENDING) state = tl_try_calibrate(cur, sent, walk.pool, walk.bytes);
                    plan_ready = state == TL_READY || state == TL_EXHAUSTED;
                    if (state == TL_READY) walk.children = tl_children(&tl_plan, child_count);
                    if (plan_ready)
                        wide = tl_select_wide(hint, tl_body_lines(&tl_plan, requested, ndelta));
                }
                if (wide) wide(&walk, cur, sent, iter_ptr, &counts);
                else tl_roll(&walk, cur, sent, iter_ptr, &counts, hint, 2);
            } else {
                size_t lines = 0, resyncs = 0;
                while (cur != sent) {
                    void *next = *(void *const *)cur;
                    *iter_ptr = next;
                    if (mode == 3 && next != sent)
                        tl_prefetch_body(next, ndelta, hint, 2);
                    tl_upd((uint8_t *)cur + ndelta, map_tick, 0U);
                    cur = *iter_ptr;
                    ++lines;
                    resyncs += cur != next;
                }
                if (stats) {
                    counts.lines += lines;
                    counts.resyncs += resyncs;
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
    fa_tlm_update_impl(tlm, worker, 3, TL_T0, 0);
}

static void fa_tlm_update_one_ahead_stats(void *tlm, uint32_t worker) {
    fa_tlm_update_impl(tlm, worker, 3, TL_T0, 1);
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
    fa_tlm_update_impl(tlm, worker, 3, TL_WRITE, 0);
}

static void fa_tlm_update_one_write_stats(void *tlm, uint32_t worker) {
    fa_tlm_update_impl(tlm, worker, 3, TL_WRITE, 1);
}

static tl_worker_fn tl_select_update(void) {
    if (cfg_tl_opt == 4) return cfg_stats ? fa_tlm_update_batch_stats : fa_tlm_update_batch;
    if (cfg_tl_opt == 2) return fa_tlm_update_nta;
    int write = cfg_tl_prefetchw && fa_has_prefetchw();
    if (cfg_tl_opt == 3) {
        if (write) return cfg_stats ? fa_tlm_update_one_write_stats : fa_tlm_update_one_write;
        return cfg_stats ? fa_tlm_update_one_ahead_stats : fa_tlm_update_one_ahead;
    }
    return write ? fa_tlm_update_write : fa_tlm_update_t0;
}

static void install_tl_detour(void) {
    if (!cfg_target_proc || cfg_tl_opt <= 0) return;
    if (!fa_tlm.valid || fa_tlm.is_v11 || !fa_tlm.detour_valid) return;
    tl_worker_fn update = tl_select_update();
    if (install_detour_replace(fa_tlm.addr, fa_tlm.func_len, (void *)update)) {
        tl_write_active = update == fa_tlm_update_write || update == fa_tlm_update_one_write ||
                          update == fa_tlm_update_one_write_stats;
        tl_detour_active = 1;
    } else if (cfg_stats) {
        static const char msg[] = "[FA] warn: tlm_update prologue rejected, detour skipped\n";
        fa_write_stderr(msg, sizeof(msg) - 1);
    }
}
