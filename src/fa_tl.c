// ============================================================================
// Universal TransportLineManager::update AMAC Prefetch Detour (FA_TL_OPT)
// Auto-discovered via .symtab & machine-code decode (Factorio 2.0 & 2.1+).
// Preserves live-iterator mutation invariant (*iter_ptr updated before call).
// ============================================================================

typedef void (*tl_worker_fn)(void *, uint32_t);
typedef void (*fa_tl_upd_fn)(void *, uint64_t, uint32_t);
typedef void (*fa_tl_fin_fn)(void *, size_t);

typedef struct {
    uintptr_t vtable;
    uint8_t  *mt_out;
} FaTlThreadContext;

static FaListPlan tl_plan;
static int        tl_plan_cal_state; // 0=uncalibrated, 1=calibrating, 2=ready

// Only the winning worker samples the list. Other workers use body hints
// until a later group sees the published plan. Short lists can fail sampling.
static __attribute__((noinline)) int tl_try_calibrate(const void *cur, const void *sent,
                                                      uintptr_t pbase, size_t hw_bytes) {
    int expected = 0;
    if (!__atomic_compare_exchange_n(&tl_plan_cal_state, &expected, 1, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return expected == 2;

    FaListPlan tmp;
    int ok = fa_calibrate_list_plan(cur, sent, 1, pbase, hw_bytes, &tmp);
    if (ok) tl_plan = tmp;
    __atomic_store_n(&tl_plan_cal_state, ok ? 2 : 0, __ATOMIC_RELEASE);
    return ok;
}

static inline __attribute__((always_inline))
void tl_prefetch_lines(const uint8_t *base, uint32_t lines, int is_nta) {
    // Keep the calibrated bounds visible to the compiler when it unrolls the loop.
    if (lines < 2U) lines = 2U;
    if (lines > 8U) lines = 8U;
    for (uint32_t i = 0; i < lines; i++) {
        const uint8_t *line = base + ((size_t)i << 6);
        if (is_nta) __builtin_prefetch(line, 0, 0);
        else __builtin_prefetch(line, 0, 3);
    }
}

static inline void tl_prefetch_children(const FaListPlan *pl, const uint8_t *obj,
                                        uintptr_t pbase, size_t hw_bytes) {
    if (!fa_safe_mem(obj, pl->body_bytes, pbase, hw_bytes)) return;
    for (uint8_t c = 0; c < pl->n_children; c++) {
        const void *cp = *(const void *const *)(obj + pl->ch[c].off);
        size_t need = (pl->ch[c].lines >= 2U) ? 128ULL : 64ULL;
        if (fa_safe_prefetch(cp, need, pbase, hw_bytes)) {
            __builtin_prefetch(cp, 0, 3);
            if (pl->ch[c].lines >= 2U) {
                __builtin_prefetch((const uint8_t *)cp + 64, 0, 3);
            }
        }
    }
}

static inline __attribute__((always_inline))
void fa_tlm_update_impl(void *tlm_ptr, uint32_t worker_idx, int mode) {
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

    const int is_nta   = (mode == 2);
    const size_t batch = (size_t)cfg_tl_batch;

    int plan_ready = 0;
    const FaListPlan *children = NULL;
    uint32_t body_lines = 5U;
    uintptr_t pbase = 0;
    size_t hw_bytes = 0;
    if (mode != 3) {
        pbase = (uintptr_t)pool_base;
        hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
        size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
        if (hw_bytes > psz) hw_bytes = psz;
    }

    for (;;) {
        size_t start = __atomic_fetch_add(atomic_idx, batch, __ATOMIC_RELAXED);
        if (start >= gcount) return;
        size_t stop = start + batch;
        if (stop > gcount) stop = gcount;

        for (size_t g = start; g < stop; g++) {
            uint8_t *grp = (uint8_t *)groups_beg[g];
            if (g + 1U < stop) {
                const uint8_t *nxt_grp = (const uint8_t *)groups_beg[g + 1U];
                __builtin_prefetch(nxt_grp + sent_off, 0, 3);
                __builtin_prefetch(nxt_grp + ctx_off, 0, 3);
            }

            void **saved_ctx_slot = (void **)(grp + ctx_off);
            void *saved_ctx = *saved_ctx_slot;
            uint8_t *sent = grp + sent_off;
            void **iter_ptr = (void **)(grp + iter_off);
            void *cur = *(void *const *)sent;
            *saved_ctx_slot = &ctx;
            *iter_ptr = cur;

            if (mode == 3) {
                // Mode 3: group batching + native 1-ahead body prefetch only
                while (cur != sent) {
                    void *n1 = *(void *const *)cur;
                    *iter_ptr = n1;
                    if (n1 != sent) {
                        const uint8_t *l1 = (const uint8_t *)n1 + ndelta;
                        tl_prefetch_lines(l1, 5U, 0);
                    }
                    tl_upd((uint8_t *)cur + ndelta, map_tick, 0U);
                    cur = *iter_ptr;
                }
            } else {
                // Modes 1 & 2: 2-ahead body + 1-ahead auto-calibrated children (zero n3 stall)
                if (cur != sent) {
                    // A published plan is immutable. Reuse its settings across all batches.
                    if (!plan_ready) {
                        int state = __atomic_load_n(&tl_plan_cal_state, __ATOMIC_ACQUIRE);
                        plan_ready = state == 2 || (state == 0 && tl_try_calibrate(cur, sent, pbase, hw_bytes));
                        if (plan_ready && tl_plan.uniform && tl_plan.n_children) {
                            children = &tl_plan;
                            body_lines = (children->body_bytes + 63U) >> 6;
                        }
                    }
                    void *f1 = *(void *const *)cur;
                    if (f1 != sent) {
                        tl_prefetch_lines((const uint8_t *)f1 + ndelta, body_lines, is_nta);
                    }
                }
                while (cur != sent) {
                    void *n1 = *(void *const *)cur;
                    *iter_ptr = n1;
                    if (n1 != sent) {
                        const uint8_t *l1 = (const uint8_t *)n1 + ndelta;
                        void *n2 = *(void *const *)n1;
                        if (n2 != sent) {
                            const uint8_t *l2 = (const uint8_t *)n2 + ndelta;
                            tl_prefetch_lines(l2, body_lines, is_nta);
                        } else {
                            tl_prefetch_lines(l1, body_lines, is_nta);
                        }
                        if (children) {
                            const uint8_t *obj1 = (const uint8_t *)n1 - children->node_off;
                            tl_prefetch_children(children, obj1, pbase, hw_bytes);
                        }
                    }
                    tl_upd((uint8_t *)cur + ndelta, map_tick, 0U);
                    cur = *iter_ptr;
                }
            }

            *iter_ptr = NULL;
            *saved_ctx_slot = saved_ctx;
            uint32_t gid = *(const uint32_t *)(grp + id_off);
            fin_fn(mt_out, (size_t)gid);
        }
    }
}

// Resolve the hint policy once, before the first group is claimed.
static void fa_tlm_update_t0(void *tlm, uint32_t worker) {
    fa_tlm_update_impl(tlm, worker, 1);
}

static void fa_tlm_update_nta(void *tlm, uint32_t worker) {
    fa_tlm_update_impl(tlm, worker, 2);
}

static void fa_tlm_update_one_ahead(void *tlm, uint32_t worker) {
    fa_tlm_update_impl(tlm, worker, 3);
}

static tl_worker_fn tl_select_update(void) {
    if (cfg_tl_opt == 3) return fa_tlm_update_one_ahead;
    if (cfg_tl_opt == 2) return fa_tlm_update_nta;
    return fa_tlm_update_t0;
}

static void install_tl_detour(void) {
    if (!cfg_target_proc || cfg_tl_opt <= 0) return;
    if (!fa_tlm.valid || fa_tlm.is_v11 || !fa_tlm.detour_valid) return;
    if (install_detour_replace(fa_tlm.addr, fa_tlm.func_len, (void *)tl_select_update())) {
        tl_detour_active = 1;
    } else if (cfg_stats) {
        static const char msg[] = "[FA] warn: tlm_update prologue rejected, detour skipped\n";
        fa_write_stderr(msg, sizeof(msg) - 1);
    }
}
