// ============================================================================
// Universal TransportLineManager::update AMAC Prefetch Detour (FA_TL_OPT)
// Auto-discovered via .symtab & machine-code decode (Factorio 2.0 & 2.1+).
// Preserves live-iterator mutation invariant (*iter_ptr updated before call).
// ============================================================================

typedef void (*fa_tl_upd_fn)(void *, uint64_t, uint32_t);
typedef void (*fa_tl_fin_fn)(void *, size_t);

typedef struct {
    uintptr_t vtable;
    uint8_t  *mt_out;
} FaTlThreadContext;

static FaListPlan tl_plan;
static int        tl_plan_cal_state; // 0=uncalibrated, 1=calibrating, 2=ready

static inline void tl_prefetch_lines(const uint8_t *base, uint32_t lines, int is_nta) {
    if (is_nta) {
        for (uint32_t i = 0; i < lines; i++) {
            __builtin_prefetch(base + ((size_t)i << 6), 0, 0);
        }
    } else {
        for (uint32_t i = 0; i < lines; i++) {
            __builtin_prefetch(base + ((size_t)i << 6), 0, 3);
        }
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

static void fa_tlm_update(void *tlm_ptr, uint32_t worker_idx) {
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

    const int mode     = cfg_tl_opt;
    const int is_nta   = (mode == 2);
    const size_t batch = (size_t)cfg_tl_batch;

    const uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    if (hw_bytes > psz) hw_bytes = psz;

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

            // One-time lock-free auto-calibration on first non-empty group
            if (__builtin_expect(cur != sent &&
                __atomic_load_n(&tl_plan_cal_state, __ATOMIC_ACQUIRE) == 0, 0)) {
                int expected = 0;
                if (__atomic_compare_exchange_n(&tl_plan_cal_state, &expected, 1, 0,
                                                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                    FaListPlan tmp;
                    if (fa_calibrate_list_plan(cur, sent, 1, pbase, hw_bytes, &tmp)) {
                        tl_plan = tmp;
                        __atomic_store_n(&tl_plan_cal_state, 2, __ATOMIC_RELEASE);
                    } else {
                        __atomic_store_n(&tl_plan_cal_state, 0, __ATOMIC_RELEASE);
                    }
                }
            }

            const int have_plan = (__atomic_load_n(&tl_plan_cal_state, __ATOMIC_ACQUIRE) == 2 &&
                                   tl_plan.uniform && tl_plan.n_children > 0U);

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
                uint32_t body_lines = have_plan
                    ? ((tl_plan.body_bytes + 63U) >> 6)
                    : 5U;
                if (body_lines < 2U) body_lines = 2U;
                if (body_lines > 8U) body_lines = 8U;
                if (cur != sent) {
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
                        if (have_plan) {
                            const uint8_t *obj1 = (const uint8_t *)n1 - (size_t)tl_plan.node_off;
                            tl_prefetch_children(&tl_plan, obj1, pbase, hw_bytes);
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

static void install_tl_detour(void) {
    if (!cfg_target_proc || cfg_tl_opt <= 0) return;
    if (!fa_tlm.valid || fa_tlm.is_v11 || !fa_tlm.detour_valid) return;
    if (install_detour_replace(fa_tlm.addr, fa_tlm.func_len, (void *)&fa_tlm_update)) {
        tl_detour_active = 1;
    } else if (cfg_stats) {
        static const char msg[] = "[FA] warn: tlm_update prologue rejected, detour skipped\n";
        fa_write_stderr(msg, sizeof(msg) - 1);
    }
}
