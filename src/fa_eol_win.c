// ============================================================================
// Sliding-Window Inline Pipeline + State-Gated 2-Hop EOL Prefetcher (FA_EOL_WIN)
// Zero side table, zero extra thread, 100% live *iter_ptr authority.
// Modes:
//   0 = off (standard FA_EOL_OPT=2)
//   1 = Inserter K=4 pure sliding window (exact d2 lines)
//   2 = Inserter K=6 pure sliding window (exact d2 lines)
//   3 = Inserter K=4 + state-gated 1-hop + missing hot lines (+0x0c0, +0x200)
//   4 = Inserter K=4 + state-gated 3-stage inline 2-hop pipeline
//   5 = All-8 hot EOL lists K=4 sliding window + Inserter mode 4
//   6 = All-8 hot EOL lists K=4 sliding window (exact d2 lines, no 2-hop)
//   7 = Diagnostic (Inserter mode 4 + telemetry counters in FA_STATS=2)
// ============================================================================

static uint64_t win_stat_visits;
static uint64_t win_stat_reprime;
static uint64_t win_stat_pickup;
static uint64_t win_stat_drop;
static uint64_t win_stat_belt2;
static uint64_t win_stat_cont2;
static uint64_t win_stat_craft2;
static uint64_t win_stat_other2;

// The update of an entity may destroy any other one. Its memory is free then, or used by something
// else, so nothing remembered from before the update may be followed. Walk along the live links
// until they differ from what is remembered. The lines were read an entity ago
static inline __attribute__((always_inline)) int eol_win_same(const void *sent, const void *a, const void *b) {
    return a == sent || *(const void *const *)a == b;
}
#define EOL_WIN_MOVED4 (n1 != w1 || !eol_win_same(sent, w1, w2) || !eol_win_same(sent, w2, w3) || !eol_win_same(sent, w3, w4))
#define EOL_WIN_MOVED6 (EOL_WIN_MOVED4 || !eol_win_same(sent, w4, w5) || !eol_win_same(sent, w5, w6))

static inline __attribute__((always_inline)) void eol_win_pf_ins_body(const uint8_t *e, int ext_lines) {
    __builtin_prefetch(e + 0x040, 0, 3);
    if (ext_lines) __builtin_prefetch(e + 0x0c0, 0, 3);
    __builtin_prefetch(e + 0x140, 0, 3);
    __builtin_prefetch(e + 0x180, 0, 3);
    __builtin_prefetch(e + 0x1c0, 0, 3);
    if (ext_lines) __builtin_prefetch(e + 0x200, 0, 3);
    __builtin_prefetch(e + 0x240, 0, 3);
    __builtin_prefetch(e + 0x280, 0, 3);
}

static inline __attribute__((always_inline)) void eol_win_pf_ins_1hop_std(const uint8_t *e) {
    eol_pf_es(*(const uint8_t *const *)(e + 0x258));
    eol_pf_cb(*(const uint8_t *const *)(e + 0x260));
    __builtin_prefetch(*(const void *const *)(e + 0x1d0), 0, 3);
    __builtin_prefetch(*(const void *const *)(e + 0x198), 0, 3);
    __builtin_prefetch(*(const void *const *)(e + 0x1f8), 0, 3);
}

static inline __attribute__((always_inline)) void eol_win_pf_ins_1hop_state(const uint8_t *e) {
    const uint16_t flg = *(const uint16_t *)(e + fa_ins_st.flags_off);
    const uint32_t cnt = *(const uint32_t *)(e + fa_ins_st.held_cnt_off);
    const uint8_t  lsz = *(const uint8_t  *)(e + fa_ins_st.live_sz_off);
    eol_pf_es(*(const uint8_t *const *)(e + fa_ins_st.es_off));
    if (((flg & 0x04U) != 0U) && (cnt < (uint32_t)lsz)) {
        eol_pf_cb(*(const uint8_t *const *)(e + fa_ins_st.cb_off));
        const uint8_t *tgt = *(const uint8_t *const *)(e + fa_ins_st.pickup_off);
        if (tgt) {
            __builtin_prefetch(tgt + 0x000, 0, 3);
            __builtin_prefetch(tgt + 0x0c0, 0, 3);
            if (flg & 0x10U) __builtin_prefetch(tgt + 0x100, 0, 3);
            else             __builtin_prefetch(tgt + 0x140, 0, 3);
        }
    } else {
        const uint8_t *tgt = *(const uint8_t *const *)(e + fa_ins_st.drop_off);
        if (tgt) {
            __builtin_prefetch(tgt + 0x000, 0, 3);
            __builtin_prefetch(tgt + 0x0c0, 0, 3);
            __builtin_prefetch(tgt + 0x100, 0, 3);
            __builtin_prefetch(tgt + 0x140, 0, 3);
        }
    }
}

static inline __attribute__((always_inline)) void eol_win_pf_ins_2hop(
    const uint8_t *e, uintptr_t pbase, size_t hw_bytes, int diag) {
    const uint16_t flg = *(const uint16_t *)(e + fa_ins_st.flags_off);
    const uint32_t cnt = *(const uint32_t *)(e + fa_ins_st.held_cnt_off);
    const uint8_t  lsz = *(const uint8_t  *)(e + fa_ins_st.live_sz_off);
    const int is_pickup = ((flg & 0x04U) != 0U) && (cnt < (uint32_t)lsz);
    if (diag) {
        if (is_pickup) win_stat_pickup++;
        else           win_stat_drop++;
    }
    const uint8_t *tgt = *(const uint8_t *const *)(
        e + (is_pickup ? fa_ins_st.pickup_off : fa_ins_st.drop_off));
    if (!tgt || !fa_dyn.valid) return;

    const uintptr_t vt = *(const uintptr_t *)tgt;
    if (fa_dyn.vt_tline &&
        (vt == fa_dyn.vt_tbelt || vt == fa_dyn.vt_ubelt || vt == fa_dyn.vt_splitter)) {
        if (diag) win_stat_belt2++;
        if (__builtin_expect(!__atomic_load_n(&fa_dyn.belt_tl_discovered, __ATOMIC_ACQUIRE), 0)) {
            eol_dyn_maybe_discover_belt_tl(tgt, pbase, hw_bytes);
        }
        if (__builtin_expect(__atomic_load_n(&fa_dyn.belt_tl_discovered, __ATOMIC_ACQUIRE), 1)) {
            const uint32_t tloff = fa_dyn.belt_tl_off;
            const uint8_t *tl0 = *(const uint8_t *const *)(tgt + fa_dyn.belt_left_off + tloff);
            const uint8_t *tl1 = *(const uint8_t *const *)(tgt + fa_dyn.belt_right_off + tloff);
            if (tl0) __builtin_prefetch(tl0 + 0x40, 0, 3);
            if (tl1 && tl1 != tl0) __builtin_prefetch(tl1 + 0x40, 0, 3);
        }
    } else if (vt == fa_dyn.vt_container || vt == fa_dyn.vt_logi_container) {
        if (diag) win_stat_cont2++;
        const uint8_t *inv = *(const uint8_t *const *)(tgt + fa_dyn.cont_inv_off);
        if (inv) __builtin_prefetch(inv, 0, 3);
    } else if (vt == fa_dyn.vt_asm || vt == fa_dyn.vt_fur ||
               (fa_dyn.vt_silo && vt == fa_dyn.vt_silo)) {
        if (diag) win_stat_craft2++;
        const uint32_t ioff = is_pickup ? fa_dyn.craft_res_inv_off : fa_dyn.craft_src_inv_off;
        const void *data = *(const void *const *)(tgt + ioff + 8U);
        if (data) __builtin_prefetch(data, 0, 3);
    } else if (diag) {
        win_stat_other2++;
    }
}

// ----------------------------------------------------------------------------
// 1. Inserter K=4 sliding window (modes 1, 3, 4, 5, 6, 7)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_win_inserter_k4_impl(
    void *sent, void **iter_ptr, int state_gate, int do_2hop, int diag, int ins_policy, int ins_stats) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.inserter_upd;
    const uintptr_t pbase = do_2hop ? (uintptr_t)pool_base : 0U;
    const size_t hw_bytes = do_2hop
        ? ((size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT)
        : 0U;

    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_INSERTER, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;

    void *w1 = (cur && cur != sent) ? *(void *const *)cur : sent;
    void *w2 = (w1  && w1  != sent) ? *(void *const *)w1  : sent;
    void *w3 = (w2  && w2  != sent) ? *(void *const *)w2  : sent;
    void *w4 = (w3  && w3  != sent) ? *(void *const *)w3  : sent;

    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (__builtin_expect(EOL_WIN_MOVED4, 0)) {
            if (diag) win_stat_reprime++;
            w1 = n1;
            w2 = (w1 && w1 != sent) ? *(void *const *)w1 : sent;
            w3 = (w2 && w2 != sent) ? *(void *const *)w2 : sent;
            w4 = (w3 && w3 != sent) ? *(void *const *)w3 : sent;
        }
        void *w_new = (w4 && w4 != sent) ? *(void *const *)w4 : sent;
        if (w_new && w_new != sent) __builtin_prefetch(w_new, 0, 3);

        if (w3 && w3 != sent) {
            eol_win_pf_ins_body((const uint8_t *)w3 - 0xb8, state_gate);
        }
        if (do_2hop) {
            if (w2 && w2 != sent) {
                eol_win_pf_ins_1hop_state((const uint8_t *)w2 - 0xb8);
            }
            if (w1 && w1 != sent) {
                eol_win_pf_ins_2hop((const uint8_t *)w1 - 0xb8, pbase, hw_bytes, diag);
            }
        } else if (state_gate) {
            if (w1 && w1 != sent) {
                eol_win_pf_ins_1hop_state((const uint8_t *)w1 - 0xb8);
            }
        } else {
            if (w1 && w1 != sent) {
                eol_win_pf_ins_1hop_std((const uint8_t *)w1 - 0xb8);
            }
        }

        if (diag) win_stat_visits++;
        if (ins_policy == EOL_INS_LAB) {
            fa_ins_lab_update((uint8_t *)cur - 0xb8, iter_ptr, upd);
        } else if (ins_policy == INSM_POL_OFF) {
            upd((uint8_t *)cur - 0xb8);
        } else {
            uint8_t *e = (uint8_t *)cur - 0xb8;
            FaInsMotionPred mp;
            int verdict = fa_ins_motion_predict(e, ins_policy, &mp);
            if (ins_policy == INSM_POL_SHADOW) {
                fa_ins_motion_shadow_once(cur, iter_ptr, upd, verdict, &mp);
            } else if (verdict == INSM_DROP_HIT || verdict == INSM_PICKUP_HIT) {
                if (ins_stats) {
                    insm_stats.visits++;
                    insm_stats.route_sel[mp.leg]++;
                    insm_stats.hits[mp.leg]++;
                    if (mp.leg == 1U) insm_stats.pickup_sign_hits++;
                }
                fa_ins_motion_commit(e, mp.es, &mp);
            } else {
                if (ins_stats) {
                    insm_stats.visits++;
                    insm_stats.route_sel[mp.leg]++;
                    insm_stats.misses[mp.leg]++;
                    if (mp.rej < INSM_REJ_COUNT) insm_stats.rej[mp.leg][mp.rej]++;
                    if (mp.widened_cand) insm_stats.pickup_widen_7_32_cands++;
                    insm_stats.native_calls++;
                }
                upd(e);
            }
        }
        cur = *iter_ptr;
        count++;

        w1 = w2;
        w2 = w3;
        w3 = w4;
        w4 = w_new;
    }
    return count;
}

static uint32_t fa_eol_inserter_win_lab(void *s, void **it) {
    return eol_win_inserter_k4_impl(s, it, 1, 1, 0, EOL_INS_LAB, 0);
}

static uint32_t fa_eol_inserter_win_k4(void *s, void **it)    { return eol_win_inserter_k4_impl(s, it, 0, 0, 0, INSM_POL_OFF, 0); }
static uint32_t fa_eol_inserter_win_state(void *s, void **it) { return eol_win_inserter_k4_impl(s, it, 1, 0, 0, INSM_POL_OFF, 0); }
static uint32_t fa_eol_inserter_win_2hop(void *s, void **it)  { return eol_win_inserter_k4_impl(s, it, 1, 1, 0, INSM_POL_OFF, 0); }
static uint32_t fa_eol_inserter_win_diag(void *s, void **it)  { return eol_win_inserter_k4_impl(s, it, 1, 1, 1, INSM_POL_OFF, 0); }

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif
static uint32_t fa_eol_inserter_win_2hop_insm_both(void *s, void **it)      { return eol_win_inserter_k4_impl(s, it, 1, 1, 0, INSM_POL_BOTH, 0); }
static uint32_t fa_eol_inserter_win_2hop_insm_drop(void *s, void **it)      { return eol_win_inserter_k4_impl(s, it, 1, 1, 0, INSM_POL_DROP, 0); }
static uint32_t fa_eol_inserter_win_2hop_insm_pickup(void *s, void **it)    { return eol_win_inserter_k4_impl(s, it, 1, 1, 0, INSM_POL_PICKUP, 0); }
static uint32_t fa_eol_inserter_win_2hop_insm_both_st(void *s, void **it)   { return eol_win_inserter_k4_impl(s, it, 1, 1, 0, INSM_POL_BOTH, 1); }
static uint32_t fa_eol_inserter_win_2hop_insm_drop_st(void *s, void **it)   { return eol_win_inserter_k4_impl(s, it, 1, 1, 0, INSM_POL_DROP, 1); }
static uint32_t fa_eol_inserter_win_2hop_insm_pickup_st(void *s, void **it) { return eol_win_inserter_k4_impl(s, it, 1, 1, 0, INSM_POL_PICKUP, 1); }
static uint32_t fa_eol_inserter_win_2hop_insm_shadow(void *s, void **it)    { return eol_win_inserter_k4_impl(s, it, 1, 1, 0, INSM_POL_SHADOW, 1); }
#if defined(__clang__)
#pragma STDC FP_CONTRACT DEFAULT
#elif defined(__GNUC__)
#pragma GCC pop_options
#endif

static void *eol_win_pick_ins_motion_fn(void) {
    if (cfg_ins_motion <= 0) return NULL;
    if (cfg_eol_opt != 2 || (cfg_eol_win != 4 && cfg_eol_win != 5) || !fa_ins_st.valid) {
        ins_motion_inactive_reason = 3U;
        return NULL;
    }
    if (!fa_ins_motion.valid_common) {
        ins_motion_inactive_reason = 1U;
        return NULL;
    }
    const int st = (cfg_stats >= 2);
    switch (cfg_ins_motion) {
        case INSM_POL_BOTH:
            if (fa_ins_motion.valid_drop && fa_ins_motion.valid_pickup)
                return st ? (void *)&fa_eol_inserter_win_2hop_insm_both_st
                          : (void *)&fa_eol_inserter_win_2hop_insm_both;
            if (fa_ins_motion.valid_drop)
                return st ? (void *)&fa_eol_inserter_win_2hop_insm_drop_st
                          : (void *)&fa_eol_inserter_win_2hop_insm_drop;
            ins_motion_inactive_reason = 5U;
            return NULL;
        case INSM_POL_SHADOW:
            if (fa_ins_motion.valid_drop || fa_ins_motion.valid_pickup)
                return (void *)&fa_eol_inserter_win_2hop_insm_shadow;
            ins_motion_inactive_reason = 5U;
            return NULL;
        case INSM_POL_DROP:
            if (fa_ins_motion.valid_drop)
                return st ? (void *)&fa_eol_inserter_win_2hop_insm_drop_st
                          : (void *)&fa_eol_inserter_win_2hop_insm_drop;
            ins_motion_inactive_reason = 5U;
            return NULL;
        case INSM_POL_PICKUP:
            if (fa_ins_motion.valid_pickup)
                return st ? (void *)&fa_eol_inserter_win_2hop_insm_pickup_st
                          : (void *)&fa_eol_inserter_win_2hop_insm_pickup;
            ins_motion_inactive_reason = 5U;
            return NULL;
        default:
            return NULL;
    }
}

// ----------------------------------------------------------------------------
// 2. Inserter K=6 sliding window (mode 2)
// ----------------------------------------------------------------------------
static uint32_t fa_eol_inserter_win_k6(void *sent, void **iter_ptr) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.inserter_upd;
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_INSERTER, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;

    void *w1 = (cur && cur != sent) ? *(void *const *)cur : sent;
    void *w2 = (w1  && w1  != sent) ? *(void *const *)w1  : sent;
    void *w3 = (w2  && w2  != sent) ? *(void *const *)w2  : sent;
    void *w4 = (w3  && w3  != sent) ? *(void *const *)w3  : sent;
    void *w5 = (w4  && w4  != sent) ? *(void *const *)w4  : sent;
    void *w6 = (w5  && w5  != sent) ? *(void *const *)w5  : sent;

    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (__builtin_expect(EOL_WIN_MOVED6, 0)) {
            w1 = n1;
            w2 = (w1 && w1 != sent) ? *(void *const *)w1 : sent;
            w3 = (w2 && w2 != sent) ? *(void *const *)w2 : sent;
            w4 = (w3 && w3 != sent) ? *(void *const *)w3 : sent;
            w5 = (w4 && w4 != sent) ? *(void *const *)w4 : sent;
            w6 = (w5 && w5 != sent) ? *(void *const *)w5 : sent;
        }
        void *w_new = (w6 && w6 != sent) ? *(void *const *)w6 : sent;
        if (w_new && w_new != sent) __builtin_prefetch(w_new, 0, 3);

        if (w4 && w4 != sent) eol_win_pf_ins_body((const uint8_t *)w4 - 0xb8, 0);
        if (w2 && w2 != sent) eol_win_pf_ins_1hop_std((const uint8_t *)w2 - 0xb8);

        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;

        w1 = w2; w2 = w3; w3 = w4; w4 = w5; w5 = w6; w6 = w_new;
    }
    return count;
}

// ----------------------------------------------------------------------------
// 3. Remaining 7 hot EOL lists with K=4 sliding window (modes 5 & 6)
// ----------------------------------------------------------------------------
static uint32_t fa_eol_assembler_win_k4(void *sent, void **iter_ptr) {
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_ASSEMBLER, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    void *w1 = (cur && cur != sent) ? *(void *const *)cur : sent;
    void *w2 = (w1  && w1  != sent) ? *(void *const *)w1  : sent;
    void *w3 = (w2  && w2  != sent) ? *(void *const *)w2  : sent;
    void *w4 = (w3  && w3  != sent) ? *(void *const *)w3  : sent;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (__builtin_expect(EOL_WIN_MOVED4, 0)) {
            w1 = n1;
            w2 = (w1 && w1 != sent) ? *(void *const *)w1 : sent;
            w3 = (w2 && w2 != sent) ? *(void *const *)w2 : sent;
            w4 = (w3 && w3 != sent) ? *(void *const *)w3 : sent;
        }
        void *w_new = (w4 && w4 != sent) ? *(void *const *)w4 : sent;
        if (w_new && w_new != sent) __builtin_prefetch(w_new, 0, 3);
        if (w3 && w3 != sent) {
            const uint8_t *e3 = (const uint8_t *)w3 - 0xb8;
            __builtin_prefetch(e3 + 0x000, 0, 3);
            __builtin_prefetch(e3 + 0x040, 0, 3);
            __builtin_prefetch(e3 + 0x0c0, 0, 3);
            __builtin_prefetch(e3 + 0x140, 0, 3);
            __builtin_prefetch(e3 + 0x1c0, 0, 3);
            __builtin_prefetch(e3 + 0x200, 0, 3);
            __builtin_prefetch(e3 + 0x240, 0, 3);
            __builtin_prefetch(e3 + 0x280, 0, 3);
            __builtin_prefetch(e3 + 0x2c0, 0, 3);
        }
        if (w1 && w1 != sent) {
            const uint8_t *e1 = (const uint8_t *)w1 - 0xb8;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x1f0));
            __builtin_prefetch(*(const void *const *)(e1 + 0x150), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x178), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x2f0), 0, 3);
        }
        uint8_t *ent = (uint8_t *)cur - 0xb8;
        const uintptr_t *vt = *(const uintptr_t *const *)ent;
        ((eol_ent_upd_fn)vt[0x12d8 / 8])(ent);
        cur = *iter_ptr;
        count++;
        w1 = w2; w2 = w3; w3 = w4; w4 = w_new;
    }
    return count;
}

static uint32_t fa_eol_furnace_win_k4(void *sent, void **iter_ptr) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.crafting_upd;
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_FURNACE, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    void *w1 = (cur && cur != sent) ? *(void *const *)cur : sent;
    void *w2 = (w1  && w1  != sent) ? *(void *const *)w1  : sent;
    void *w3 = (w2  && w2  != sent) ? *(void *const *)w2  : sent;
    void *w4 = (w3  && w3  != sent) ? *(void *const *)w3  : sent;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (__builtin_expect(EOL_WIN_MOVED4, 0)) {
            w1 = n1;
            w2 = (w1 && w1 != sent) ? *(void *const *)w1 : sent;
            w3 = (w2 && w2 != sent) ? *(void *const *)w2 : sent;
            w4 = (w3 && w3 != sent) ? *(void *const *)w3 : sent;
        }
        void *w_new = (w4 && w4 != sent) ? *(void *const *)w4 : sent;
        if (w_new && w_new != sent) __builtin_prefetch(w_new, 0, 3);
        if (w3 && w3 != sent) {
            const uint8_t *e3 = (const uint8_t *)w3 - 0xb8;
            __builtin_prefetch(e3 + 0x000, 0, 3);
            __builtin_prefetch(e3 + 0x040, 0, 3);
            __builtin_prefetch(e3 + 0x0c0, 0, 3);
            __builtin_prefetch(e3 + 0x140, 0, 3);
            __builtin_prefetch(e3 + 0x1c0, 0, 3);
            __builtin_prefetch(e3 + 0x200, 0, 3);
            __builtin_prefetch(e3 + 0x240, 0, 3);
            __builtin_prefetch(e3 + 0x280, 0, 3);
            __builtin_prefetch(e3 + 0x2c0, 0, 3);
        }
        if (w1 && w1 != sent) {
            const uint8_t *e1 = (const uint8_t *)w1 - 0xb8;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x1f0));
            __builtin_prefetch(*(const void *const *)(e1 + 0x150), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x178), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x2f0), 0, 3);
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
        w1 = w2; w2 = w3; w3 = w4; w4 = w_new;
    }
    return count;
}

static uint32_t fa_eol_lab_win_k4(void *sent, void **iter_ptr) {
    eol_lab_perf_fn  perf  = (eol_lab_perf_fn)fa_eol_syms.lab_perf;
    eol_ent_deact_fn deact = (eol_ent_deact_fn)fa_eol_syms.ent_deact;
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_LAB, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    void *w1 = (cur && cur != sent) ? *(void *const *)cur : sent;
    void *w2 = (w1  && w1  != sent) ? *(void *const *)w1  : sent;
    void *w3 = (w2  && w2  != sent) ? *(void *const *)w2  : sent;
    void *w4 = (w3  && w3  != sent) ? *(void *const *)w3  : sent;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (__builtin_expect(EOL_WIN_MOVED4, 0)) {
            w1 = n1;
            w2 = (w1 && w1 != sent) ? *(void *const *)w1 : sent;
            w3 = (w2 && w2 != sent) ? *(void *const *)w2 : sent;
            w4 = (w3 && w3 != sent) ? *(void *const *)w3 : sent;
        }
        void *w_new = (w4 && w4 != sent) ? *(void *const *)w4 : sent;
        if (w_new && w_new != sent) __builtin_prefetch(w_new, 0, 3);
        if (w3 && w3 != sent) {
            const uint8_t *e3 = (const uint8_t *)w3 - 0xb8;
            __builtin_prefetch(e3 + 0x0c0, 0, 3);
            __builtin_prefetch(e3 + 0x100, 0, 3);
            __builtin_prefetch(e3 + 0x140, 0, 3);
            __builtin_prefetch(e3 + 0x180, 0, 3);
            __builtin_prefetch(e3 + 0x1c0, 0, 3);
        }
        if (w1 && w1 != sent) {
            const uint8_t *e1 = (const uint8_t *)w1 - 0xb8;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x1a0));
            __builtin_prefetch(*(const void *const *)(e1 + 0x108), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x128), 0, 3);
        }
        uint8_t *ent = (uint8_t *)cur - 0xb8;
        uint8_t st = perf(ent);
        ((uint8_t *)cur)[0x4c] = st;
        if (st >= 2U) deact((uint8_t *)cur - 8, ent);
        uint8_t *es = *(uint8_t *const *)((uint8_t *)cur + 0xe8);
        if ((es[0x10] & 0xfbU) == 0U) {
            void *surf = *(void *const *)((uint8_t *)cur - 0x40);
            const uintptr_t *vt = *(const uintptr_t *const *)es;
            ((eol_es_upd_fn)vt[0x78 / 8])(es, surf, ent, 1, 0);
        }
        cur = *iter_ptr;
        count++;
        w1 = w2; w2 = w3; w3 = w4; w4 = w_new;
    }
    return count;
}

static uint32_t fa_eol_asteroid_win_k4(void *sent, void **iter_ptr) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.asteroid_upd;
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_ASTEROID, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    void *w1 = (cur && cur != sent) ? *(void *const *)cur : sent;
    void *w2 = (w1  && w1  != sent) ? *(void *const *)w1  : sent;
    void *w3 = (w2  && w2  != sent) ? *(void *const *)w2  : sent;
    void *w4 = (w3  && w3  != sent) ? *(void *const *)w3  : sent;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (__builtin_expect(EOL_WIN_MOVED4, 0)) {
            w1 = n1;
            w2 = (w1 && w1 != sent) ? *(void *const *)w1 : sent;
            w3 = (w2 && w2 != sent) ? *(void *const *)w2 : sent;
            w4 = (w3 && w3 != sent) ? *(void *const *)w3 : sent;
        }
        void *w_new = (w4 && w4 != sent) ? *(void *const *)w4 : sent;
        if (w_new && w_new != sent) __builtin_prefetch(w_new, 0, 3);
        if (w3 && w3 != sent) {
            const uint8_t *e3 = (const uint8_t *)w3 - 0xb8;
            __builtin_prefetch(e3 + 0x040, 0, 3);
            __builtin_prefetch(e3 + 0x080, 0, 3);
            __builtin_prefetch(e3 + 0x0c0, 0, 3);
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
        w1 = w2; w2 = w3; w3 = w4; w4 = w_new;
    }
    return count;
}

static uint32_t fa_eol_projectile_win_k4(void *sent, void **iter_ptr) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.projectile_upd;
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_PROJECTILE, 0x88U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    void *w1 = (cur && cur != sent) ? *(void *const *)cur : sent;
    void *w2 = (w1  && w1  != sent) ? *(void *const *)w1  : sent;
    void *w3 = (w2  && w2  != sent) ? *(void *const *)w2  : sent;
    void *w4 = (w3  && w3  != sent) ? *(void *const *)w3  : sent;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (__builtin_expect(EOL_WIN_MOVED4, 0)) {
            w1 = n1;
            w2 = (w1 && w1 != sent) ? *(void *const *)w1 : sent;
            w3 = (w2 && w2 != sent) ? *(void *const *)w2 : sent;
            w4 = (w3 && w3 != sent) ? *(void *const *)w3 : sent;
        }
        void *w_new = (w4 && w4 != sent) ? *(void *const *)w4 : sent;
        if (w_new && w_new != sent) __builtin_prefetch(w_new, 0, 3);
        if (w3 && w3 != sent) {
            const uint8_t *e3 = (const uint8_t *)w3 - 0x88;
            __builtin_prefetch(e3 + 0x040, 0, 3);
            __builtin_prefetch(e3 + 0x140, 0, 3);
            __builtin_prefetch(e3 + 0x1c0, 0, 3);
            __builtin_prefetch(e3 + 0x200, 0, 3);
        }
        upd((uint8_t *)cur - 0x88);
        cur = *iter_ptr;
        count++;
        w1 = w2; w2 = w3; w3 = w4; w4 = w_new;
    }
    return count;
}

static uint32_t fa_eol_acoll_win_k4(void *sent, void **iter_ptr) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.acoll_upd;
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_ACOLL, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    void *w1 = (cur && cur != sent) ? *(void *const *)cur : sent;
    void *w2 = (w1  && w1  != sent) ? *(void *const *)w1  : sent;
    void *w3 = (w2  && w2  != sent) ? *(void *const *)w2  : sent;
    void *w4 = (w3  && w3  != sent) ? *(void *const *)w3  : sent;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (__builtin_expect(EOL_WIN_MOVED4, 0)) {
            w1 = n1;
            w2 = (w1 && w1 != sent) ? *(void *const *)w1 : sent;
            w3 = (w2 && w2 != sent) ? *(void *const *)w2 : sent;
            w4 = (w3 && w3 != sent) ? *(void *const *)w3 : sent;
        }
        void *w_new = (w4 && w4 != sent) ? *(void *const *)w4 : sent;
        if (w_new && w_new != sent) __builtin_prefetch(w_new, 0, 3);
        if (w3 && w3 != sent) {
            const uint8_t *e3 = (const uint8_t *)w3 - 0xb8;
            __builtin_prefetch(e3 + 0x040, 0, 3);
            __builtin_prefetch(e3 + 0x080, 0, 3);
            __builtin_prefetch(e3 + 0x0c0, 0, 3);
            __builtin_prefetch(e3 + 0x100, 0, 3);
            __builtin_prefetch(e3 + 0x140, 0, 3);
            __builtin_prefetch(e3 + 0x180, 0, 3);
            __builtin_prefetch(e3 + 0x1c0, 0, 3);
        }
        if (w1 && w1 != sent) {
            const uint8_t *e1 = (const uint8_t *)w1 - 0xb8;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x140));
            __builtin_prefetch(*(const void *const *)(e1 + 0x128), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x148), 0, 3);
            eol_pf_cb(*(const uint8_t *const *)(e1 + 0x160));
            __builtin_prefetch(*(const void *const *)(e1 + 0x168), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x198), 0, 3);
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
        w1 = w2; w2 = w3; w3 = w4; w4 = w_new;
    }
    return count;
}

static uint32_t fa_eol_radar_win_k4(void *sent, void **iter_ptr) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.radar_upd;
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_RADAR, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    void *w1 = (cur && cur != sent) ? *(void *const *)cur : sent;
    void *w2 = (w1  && w1  != sent) ? *(void *const *)w1  : sent;
    void *w3 = (w2  && w2  != sent) ? *(void *const *)w2  : sent;
    void *w4 = (w3  && w3  != sent) ? *(void *const *)w3  : sent;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (__builtin_expect(EOL_WIN_MOVED4, 0)) {
            w1 = n1;
            w2 = (w1 && w1 != sent) ? *(void *const *)w1 : sent;
            w3 = (w2 && w2 != sent) ? *(void *const *)w2 : sent;
            w4 = (w3 && w3 != sent) ? *(void *const *)w3 : sent;
        }
        void *w_new = (w4 && w4 != sent) ? *(void *const *)w4 : sent;
        if (w_new && w_new != sent) __builtin_prefetch(w_new, 0, 3);
        if (w3 && w3 != sent) {
            const uint8_t *e3 = (const uint8_t *)w3 - 0xb8;
            __builtin_prefetch(e3 + 0x040, 0, 3);
            __builtin_prefetch(e3 + 0x0c0, 0, 3);
            __builtin_prefetch(e3 + 0x100, 0, 3);
            __builtin_prefetch(e3 + 0x140, 0, 3);
        }
        if (w1 && w1 != sent) {
            const uint8_t *e1 = (const uint8_t *)w1 - 0xb8;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0xd8));
            eol_pf_cb(*(const uint8_t *const *)(e1 + 0x150));
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
        w1 = w2; w2 = w3; w3 = w4; w4 = w_new;
    }
    return count;
}

static void *eol_win_pick_fn(int idx) {
    int m = cfg_eol_win;
    if (m <= 0) return NULL;
    if (idx == EOL_IDX_INSERTER) {
        if (m == 1 || m == 6) return (void *)&fa_eol_inserter_win_k4;
        if (m == 2)           return (void *)&fa_eol_inserter_win_k6;
        if (m == 3)           return fa_ins_st.valid ? (void *)&fa_eol_inserter_win_state : (void *)&fa_eol_inserter_win_k4;
        if (m == 4 || m == 5) return fa_ins_st.valid ? (void *)&fa_eol_inserter_win_2hop  : (void *)&fa_eol_inserter_win_k4;
        if (m == 7)           return fa_ins_st.valid ? (void *)&fa_eol_inserter_win_diag  : NULL;
        return NULL;
    }
    if (m == 5 || m == 6) {
        switch (idx) {
            case EOL_IDX_ASSEMBLER:  return (void *)&fa_eol_assembler_win_k4;
            case EOL_IDX_FURNACE:    return (void *)&fa_eol_furnace_win_k4;
            case EOL_IDX_LAB:        return (void *)&fa_eol_lab_win_k4;
            case EOL_IDX_ASTEROID:   return (void *)&fa_eol_asteroid_win_k4;
            case EOL_IDX_PROJECTILE: return (void *)&fa_eol_projectile_win_k4;
            case EOL_IDX_ACOLL:      return (void *)&fa_eol_acoll_win_k4;
            case EOL_IDX_RADAR:      return (void *)&fa_eol_radar_win_k4;
            default:                 return NULL;
        }
    }
    return NULL;
}

static void eol_win_format_stats(char *buf, size_t cap, int *n) {
    if (!buf || !n || (size_t)*n >= cap) return;
    if (*n > 0) *n += snprintf(buf + *n, cap - (size_t)*n, " ");
    else        *n += snprintf(buf + *n, cap - (size_t)*n, "[FA DISCOVER] ");
    *n += snprintf(buf + *n, cap - (size_t)*n,
                   "win:v=%u(on=%d,m=%d,err=%u,flg=0x%x,cnt=0x%x,lsz=0x%x,dv=%u,bl=0x%x/0x%x,tl=0x%x)",
                   (unsigned)fa_ins_st.valid, eol_win_active, cfg_eol_win,
                   (unsigned)fa_ins_st.fail_step, fa_ins_st.flags_off,
                   fa_ins_st.held_cnt_off, fa_ins_st.live_sz_off,
                   (unsigned)fa_dyn.valid, fa_dyn.belt_left_off, fa_dyn.belt_right_off,
                   fa_dyn.belt_tl_off);
    if (cfg_eol_win == 7 && (size_t)*n < cap) {
        *n += snprintf(buf + *n, cap - (size_t)*n,
                       " win_diag:v=%llu,rp=%llu,pu=%llu,dr=%llu,b2=%llu,c2=%llu,m2=%llu,o2=%llu",
                       (unsigned long long)win_stat_visits,
                       (unsigned long long)win_stat_reprime,
                       (unsigned long long)win_stat_pickup,
                       (unsigned long long)win_stat_drop,
                       (unsigned long long)win_stat_belt2,
                       (unsigned long long)win_stat_cont2,
                       (unsigned long long)win_stat_craft2,
                       (unsigned long long)win_stat_other2);
    }
}
