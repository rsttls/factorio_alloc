// ============================================================================
// Single-lookup 8-precision FlowStatistics fanout (FA_FLOW_FANOUT), Linux 2.1.28
//
// ForceData::update (items, fluids), FlowStatistics::onNextTick (kills/builds),
// ElectricNetworkManager::update (electricity), and Map::updateEntities
// (pollution) each invoke Precision::onNextTick eight times in a row for the
// same currentPositiveSamples / currentNegativeSamples deltas.
//
// Here we look up each nonzero delta once in precision 0, validate bounds, key
// equality, and intrusive link state across all 8 tables before writing, then
// apply the native float-rounded double delta to all 8 accumulators. New keys,
// unlinked rows, and mismatches fall back cleanly to the native emplace helper
// and intrusive push_back. Interval rollovers run in native order via the
// original Precision::onNextTick with empty sample maps.
//
// Modes: 0 = off, 1 = live, 2 = shadow (predict + compare against native)
// ============================================================================

enum {
    FF_SITE_ITEMS  = 0,
    FF_SITE_FLUIDS = 1,
    FF_SITE_ENTITY = 2,
    FF_SITE_ELEC   = 3,
    FF_SITE_POLL   = 4,
    FF_SITE_COUNT  = 5,

    FF_NPREC       = 8,
    FF_PREC_STRIDE = 0x80,
    FF_ROW_SIZE    = 0x40,
    FF_ROW_SHIFT   = 6,

    FF_SAMPLE_POS  = 0x400,
    FF_SAMPLE_NEG  = 0x418,
    FF_PREC_IN_MAP = 0x08,
    FF_PREC_OUT_MAP= 0x20,
    FF_PREC_IN_LST = 0x50,
    FF_PREC_OUT_LST= 0x60,
    FF_PREC_STG_LST= 0x70,

    FF_ROW_HOOK    = 0x08,
    FF_ROW_CB_DATA = 0x18,
    FF_ROW_CB_CAP  = 0x20,
    FF_ROW_CB_HEAD = 0x24,
    FF_ROW_CB_SIZE = 0x28,
    FF_ROW_CUR     = 0x30,

    FF_SKIP_LEN    = 0xe0,
    FF_SHADOW_MAX  = 1024
};

typedef void     (*FaFlowPrecFn)(uint8_t *prec, uint64_t tick, const uint8_t *pos_beg,
                                 const uint8_t *pos_end, const void *neg_map);
typedef uint8_t *(*FaFlowEmplace3Fn)(uint8_t *map, uint8_t *hint, const uint8_t *key,
                                     uint32_t interval);
typedef uint8_t *(*FaFlowEmplace2Fn)(uint8_t *map, uint8_t *hint, uint32_t key_u16,
                                     uint32_t interval);

typedef struct {
    FaFlowPrecFn     prec_native;
    void            *emplace_native;
    uint8_t          is_key3;
} FaFlowSite;

typedef struct {
    unsigned long fast;
    unsigned long fb;
    unsigned long roll;
    unsigned long checks;
    unsigned long mism;
} FaFlowStats;

typedef struct {
    uint8_t *row;
    uint64_t expect_bits;
    uint32_t expect_f32;
    uint8_t  prec;
    uint8_t  is_roll;
} FaFlowPred;

static int         cfg_flow_fanout, flow_fanout_active;
static FaFlowSite  ff_sites[FF_SITE_COUNT];
static FaFlowStats ff_stats[FF_SITE_COUNT];

static inline uint16_t ff_ld_u16(const uint8_t *p) {
    uint16_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint32_t ff_ld_u32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint64_t ff_ld_u64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline double ff_ld_f64(const uint8_t *p) {
    double v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline void ff_st_f64(uint8_t *p, double v) {
    memcpy(p, &v, sizeof(v));
}

static inline uintptr_t ff_ld_ptr(const uint8_t *p) {
    uintptr_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline void ff_st_ptr(uint8_t *p, uintptr_t v) {
    memcpy(p, &v, sizeof(v));
}

// Native IDWithQuality comparator orders by 16-bit base ID first, then 8-bit quality.
static inline uint32_t ff_key3_ord(const uint8_t *p) {
    return ((uint32_t)ff_ld_u16(p) << 8) | (uint32_t)p[2];
}

static inline uint32_t ff_key3_raw(const uint8_t *p) {
    return ff_ld_u32(p) & 0x00ffffffU;
}

static inline int ff_is_linked(const uint8_t *row) {
    uintptr_t hook = (uintptr_t)(row + FF_ROW_HOOK);
    return ff_ld_ptr(row + FF_ROW_HOOK) != hook;
}

static inline void ff_link_back(uint8_t *list_head, uint8_t *row) {
    uintptr_t hook = (uintptr_t)(row + FF_ROW_HOOK);
    uintptr_t head = (uintptr_t)list_head;
    uintptr_t prev = ff_ld_ptr(list_head + 8);
    ff_st_ptr(row + FF_ROW_HOOK, head);
    ff_st_ptr(row + FF_ROW_HOOK + 8, prev);
    ff_st_ptr((uint8_t *)prev, hook);
    ff_st_ptr(list_head + 8, hook);
}

static inline int ff_is_rollover_tick(uint32_t interval, uint64_t tick) {
    if (interval <= 1U) return 1;
    if ((tick >> 32) == 0ULL) return ((uint32_t)tick % interval) == 0U;
    return (tick % (uint64_t)interval) == 0ULL;
}

static inline int ff_list_nonempty(const uint8_t *list_head) {
    return ff_ld_ptr(list_head) != (uintptr_t)list_head;
}

static inline double ff_round_delta(double delta) {
    float f = (float)delta;
    return (double)f;
}

static inline size_t ff_find_idx_k3(const uint8_t *base, size_t len, size_t hint,
                                    size_t cur_i, uint32_t k_raw, uint32_t k_ord, int *found) {
    if (hint < len && ff_key3_raw(base + (hint << FF_ROW_SHIFT)) == k_raw) {
        *found = 1;
        return hint;
    }
    if (hint + 1U < len && ff_key3_raw(base + ((hint + 1U) << FF_ROW_SHIFT)) == k_raw) {
        *found = 1;
        return hint + 1U;
    }
    if (cur_i < len && ff_key3_raw(base + (cur_i << FF_ROW_SHIFT)) == k_raw) {
        *found = 1;
        return cur_i;
    }
    size_t lo = (hint < len && ff_key3_ord(base + (hint << FF_ROW_SHIFT)) < k_ord) ? hint + 1U : 0U;
    size_t hi = len;
    while (lo < hi) {
        size_t mid = lo + ((hi - lo) >> 1);
        uint32_t m_ord = ff_key3_ord(base + (mid << FF_ROW_SHIFT));
        if (m_ord < k_ord) lo = mid + 1U;
        else if (m_ord > k_ord) hi = mid;
        else { *found = 1; return mid; }
    }
    *found = 0;
    return lo;
}

static inline size_t ff_find_idx_k2(const uint8_t *base, size_t len, size_t hint,
                                    size_t cur_i, uint16_t k, int *found) {
    if (hint < len && ff_ld_u16(base + (hint << FF_ROW_SHIFT)) == k) {
        *found = 1;
        return hint;
    }
    if (hint + 1U < len && ff_ld_u16(base + ((hint + 1U) << FF_ROW_SHIFT)) == k) {
        *found = 1;
        return hint + 1U;
    }
    if (cur_i < len && ff_ld_u16(base + (cur_i << FF_ROW_SHIFT)) == k) {
        *found = 1;
        return cur_i;
    }
    size_t lo = (hint < len && ff_ld_u16(base + (hint << FF_ROW_SHIFT)) < k) ? hint + 1U : 0U;
    size_t hi = len;
    while (lo < hi) {
        size_t mid = lo + ((hi - lo) >> 1);
        uint16_t m = ff_ld_u16(base + (mid << FF_ROW_SHIFT));
        if (m < k) lo = mid + 1U;
        else if (m > k) hi = mid;
        else { *found = 1; return mid; }
    }
    *found = 0;
    return lo;
}

static void ff_apply_side(const FaFlowSite *site, FaFlowStats *st, uint8_t *fs,
                          const uint8_t *beg, const uint8_t *end,
                          size_t map_off, size_t list_off, int stats) {
    if (beg == end) return;
    uint8_t *bases[FF_NPREC];
    size_t   lens[FF_NPREC];
    size_t   min_len = SIZE_MAX;
    for (int p = 0; p < FF_NPREC; p++) {
        uint8_t *map = fs + (size_t)p * FF_PREC_STRIDE + map_off;
        uint8_t *b = (uint8_t *)ff_ld_ptr(map);
        uint8_t *e = (uint8_t *)ff_ld_ptr(map + 8);
        bases[p] = b;
        lens[p]  = (size_t)(e - b) >> FF_ROW_SHIFT;
        if (lens[p] < min_len) min_len = lens[p];
    }

    size_t idx = 0;
    const int is_k3 = site->is_key3;
    for (const uint8_t *cur = beg; cur < end; cur += 16U) {
        double delta = ff_ld_f64(cur + 8);
        if (!(delta != 0.0)) continue; // skips +0.0 and -0.0; keeps NaN like ucomisd jne/jnp

        int found = 0;
        size_t cur_i = (size_t)(cur - beg) >> 4;
        uint32_t k_raw = 0, k_ord = 0;
        uint16_t k2 = 0;
        if (is_k3) {
            k_raw = ff_key3_raw(cur);
            k_ord = ff_key3_ord(cur);
            idx = ff_find_idx_k3(bases[0], lens[0], idx, cur_i, k_raw, k_ord, &found);
        } else {
            k2 = ff_ld_u16(cur);
            idx = ff_find_idx_k2(bases[0], lens[0], idx, cur_i, k2, &found);
        }

        if (found && idx < min_len) {
            size_t row_off = idx << FF_ROW_SHIFT;
            uint8_t *r0 = bases[0] + row_off;
            uint8_t *r1 = bases[1] + row_off;
            uint8_t *r2 = bases[2] + row_off;
            uint8_t *r3 = bases[3] + row_off;
            uint8_t *r4 = bases[4] + row_off;
            uint8_t *r5 = bases[5] + row_off;
            uint8_t *r6 = bases[6] + row_off;
            uint8_t *r7 = bases[7] + row_off;
            uint32_t kmism = 0;
            if (is_k3) {
                kmism = (ff_key3_raw(r1) ^ k_raw) | (ff_key3_raw(r2) ^ k_raw) |
                        (ff_key3_raw(r3) ^ k_raw) | (ff_key3_raw(r4) ^ k_raw) |
                        (ff_key3_raw(r5) ^ k_raw) | (ff_key3_raw(r6) ^ k_raw) |
                        (ff_key3_raw(r7) ^ k_raw);
            } else {
                kmism = (uint32_t)((ff_ld_u16(r1) ^ k2) | (ff_ld_u16(r2) ^ k2) |
                                   (ff_ld_u16(r3) ^ k2) | (ff_ld_u16(r4) ^ k2) |
                                   (ff_ld_u16(r5) ^ k2) | (ff_ld_u16(r6) ^ k2) |
                                   (ff_ld_u16(r7) ^ k2));
            }
            int linked = ff_is_linked(r0) & ff_is_linked(r1) & ff_is_linked(r2) & ff_is_linked(r3) &
                         ff_is_linked(r4) & ff_is_linked(r5) & ff_is_linked(r6) & ff_is_linked(r7);
            if (!kmism && linked) {
                double d = ff_round_delta(delta);
                ff_st_f64(r0 + FF_ROW_CUR, ff_ld_f64(r0 + FF_ROW_CUR) + d);
                ff_st_f64(r1 + FF_ROW_CUR, ff_ld_f64(r1 + FF_ROW_CUR) + d);
                ff_st_f64(r2 + FF_ROW_CUR, ff_ld_f64(r2 + FF_ROW_CUR) + d);
                ff_st_f64(r3 + FF_ROW_CUR, ff_ld_f64(r3 + FF_ROW_CUR) + d);
                ff_st_f64(r4 + FF_ROW_CUR, ff_ld_f64(r4 + FF_ROW_CUR) + d);
                ff_st_f64(r5 + FF_ROW_CUR, ff_ld_f64(r5 + FF_ROW_CUR) + d);
                ff_st_f64(r6 + FF_ROW_CUR, ff_ld_f64(r6 + FF_ROW_CUR) + d);
                ff_st_f64(r7 + FF_ROW_CUR, ff_ld_f64(r7 + FF_ROW_CUR) + d);
                idx++;
                if (stats) __atomic_fetch_add(&st->fast, 1UL, __ATOMIC_RELAXED);
                continue;
            }
        }

        // Fallback: native emplace + add + link across all 8 precisions.
        double d = ff_round_delta(delta);
        size_t next_idx = 0;
        min_len = SIZE_MAX;
        for (int p = 0; p < FF_NPREC; p++) {
            uint8_t *prec = fs + (size_t)p * FF_PREC_STRIDE;
            uint8_t *map  = prec + map_off;
            uint32_t interval = ff_ld_u32(prec);
            uint8_t *hint_ptr = bases[p] + (idx < lens[p] ? (idx << FF_ROW_SHIFT) : 0U);
            uint8_t *row;
            if (is_k3) {
                row = ((FaFlowEmplace3Fn)site->emplace_native)(map, hint_ptr, cur, interval);
            } else {
                row = ((FaFlowEmplace2Fn)site->emplace_native)(map, hint_ptr, (uint32_t)k2, interval);
            }
            ff_st_f64(row + FF_ROW_CUR, ff_ld_f64(row + FF_ROW_CUR) + d);
            if (!ff_is_linked(row)) ff_link_back(prec + list_off, row);
            uint8_t *b = (uint8_t *)ff_ld_ptr(map);
            uint8_t *e = (uint8_t *)ff_ld_ptr(map + 8);
            bases[p] = b;
            lens[p]  = (size_t)(e - b) >> FF_ROW_SHIFT;
            if (lens[p] < min_len) min_len = lens[p];
            if (p == 0) next_idx = ((size_t)(row - b) >> FF_ROW_SHIFT) + 1U;
        }
        idx = next_idx;
        if (stats) __atomic_fetch_add(&st->fb, 1UL, __ATOMIC_RELAXED);
    }
}

static void ff_run_live(int sid, uint8_t *fs, uint64_t tick, int stats) {
    const FaFlowSite *site = &ff_sites[sid];
    FaFlowStats *st = &ff_stats[sid];
    ff_apply_side(site, st, fs,
                  (const uint8_t *)ff_ld_ptr(fs + FF_SAMPLE_POS),
                  (const uint8_t *)ff_ld_ptr(fs + FF_SAMPLE_POS + 8),
                  FF_PREC_IN_MAP, FF_PREC_IN_LST, stats);
    ff_apply_side(site, st, fs,
                  (const uint8_t *)ff_ld_ptr(fs + FF_SAMPLE_NEG),
                  (const uint8_t *)ff_ld_ptr(fs + FF_SAMPLE_NEG + 8),
                  FF_PREC_OUT_MAP, FF_PREC_OUT_LST, stats);

    static const uintptr_t empty_map[3] = { 0, 0, 0 };
    for (int p = 0; p < FF_NPREC; p++) {
        uint8_t *prec = fs + (size_t)p * FF_PREC_STRIDE;
        uint32_t interval = ff_ld_u32(prec);
        if (!ff_is_rollover_tick(interval, tick)) continue;
        if (interval == 0U ||
            ff_list_nonempty(prec + FF_PREC_IN_LST) ||
            ff_list_nonempty(prec + FF_PREC_OUT_LST) ||
            ff_list_nonempty(prec + FF_PREC_STG_LST)) {
            site->prec_native(prec, tick, NULL, NULL, empty_map);
            if (stats) __atomic_fetch_add(&st->roll, 1UL, __ATOMIC_RELAXED);
        }
    }
}

static void ff_predict_side(const FaFlowSite *site, FaFlowStats *st, uint8_t *fs,
                            const uint8_t *beg, const uint8_t *end,
                            size_t map_off, uint64_t tick,
                            FaFlowPred *preds, size_t *npreds,
                            uint8_t *old_bases[FF_NPREC], size_t old_lens[FF_NPREC],
                            const int roll_due[FF_NPREC]) {
    size_t min_len = SIZE_MAX;
    for (int p = 0; p < FF_NPREC; p++) {
        uint8_t *map = fs + (size_t)p * FF_PREC_STRIDE + map_off;
        uint8_t *b = (uint8_t *)ff_ld_ptr(map);
        uint8_t *e = (uint8_t *)ff_ld_ptr(map + 8);
        old_bases[p] = b;
        old_lens[p]  = (size_t)(e - b) >> FF_ROW_SHIFT;
        if (old_lens[p] < min_len) min_len = old_lens[p];
    }
    (void)tick;
    if (beg == end) return;

    size_t idx = 0;
    const int is_k3 = site->is_key3;
    for (const uint8_t *cur = beg; cur < end; cur += 16U) {
        double delta = ff_ld_f64(cur + 8);
        if (!(delta != 0.0)) continue;
        int found = 0;
        size_t cur_i = (size_t)(cur - beg) >> 4;
        uint32_t k_raw = 0, k_ord = 0;
        uint16_t k2 = 0;
        if (is_k3) {
            k_raw = ff_key3_raw(cur);
            k_ord = ff_key3_ord(cur);
            idx = ff_find_idx_k3(old_bases[0], old_lens[0], idx, cur_i, k_raw, k_ord, &found);
        } else {
            k2 = ff_ld_u16(cur);
            idx = ff_find_idx_k2(old_bases[0], old_lens[0], idx, cur_i, k2, &found);
        }
        if (found && idx < min_len) {
            int ok = 1;
            for (int p = 0; p < FF_NPREC; p++) {
                uint8_t *row = old_bases[p] + (idx << FF_ROW_SHIFT);
                if (!ff_is_linked(row)) { ok = 0; break; }
                if (p > 0) {
                    int eq = is_k3 ? (ff_key3_raw(row) == k_raw) : (ff_ld_u16(row) == k2);
                    if (!eq) { ok = 0; break; }
                }
            }
            if (ok) {
                double d = ff_round_delta(delta);
                if (*npreds + FF_NPREC <= FF_SHADOW_MAX) {
                    for (int p = 0; p < FF_NPREC; p++) {
                        uint8_t *row = old_bases[p] + (idx << FF_ROW_SHIFT);
                        double next_d = ff_ld_f64(row + FF_ROW_CUR) + d;
                        uint64_t bits;
                        memcpy(&bits, &next_d, sizeof(bits));
                        float f32 = (float)next_d;
                        uint32_t fbits;
                        memcpy(&fbits, &f32, sizeof(fbits));
                        preds[(*npreds)++] = (FaFlowPred){ row, bits, fbits, (uint8_t)p, (uint8_t)roll_due[p] };
                    }
                }
                idx++;
                __atomic_fetch_add(&st->fast, 1UL, __ATOMIC_RELAXED);
                continue;
            }
        }
        __atomic_fetch_add(&st->fb, 1UL, __ATOMIC_RELAXED);
    }
}

static void ff_verify_preds(FaFlowStats *st, uint8_t *fs, size_t map_off,
                            const FaFlowPred *preds, size_t npreds,
                            uint8_t *old_bases[FF_NPREC], const size_t old_lens[FF_NPREC]) {
    for (size_t i = 0; i < npreds; i++) {
        const FaFlowPred *pr = &preds[i];
        uint8_t *map = fs + (size_t)pr->prec * FF_PREC_STRIDE + map_off;
        uint8_t *nb = (uint8_t *)ff_ld_ptr(map);
        uint8_t *ne = (uint8_t *)ff_ld_ptr(map + 8);
        size_t nlen = (size_t)(ne - nb) >> FF_ROW_SHIFT;
        if (nb != old_bases[pr->prec] || nlen != old_lens[pr->prec]) continue;
        __atomic_fetch_add(&st->checks, 1UL, __ATOMIC_RELAXED);
        if (!pr->is_roll) {
            uint64_t got = ff_ld_u64(pr->row + FF_ROW_CUR);
            if (got != pr->expect_bits || !ff_is_linked(pr->row)) {
                __atomic_fetch_add(&st->mism, 1UL, __ATOMIC_RELAXED);
            }
        } else {
            uint64_t got = ff_ld_u64(pr->row + FF_ROW_CUR);
            uint32_t cap  = ff_ld_u32(pr->row + FF_ROW_CB_CAP);
            uint32_t head = ff_ld_u32(pr->row + FF_ROW_CB_HEAD);
            uint32_t size = ff_ld_u32(pr->row + FF_ROW_CB_SIZE);
            const uint8_t *data = (const uint8_t *)ff_ld_ptr(pr->row + FF_ROW_CB_DATA);
            int bad = (got != 0ULL) || !data || cap == 0U || size == 0U;
            if (!bad) {
                uint32_t last_idx = (head + size - 1U) % cap;
                uint32_t got_f = ff_ld_u32(data + (size_t)last_idx * 4U);
                if (got_f != pr->expect_f32) bad = 1;
            }
            if (bad) __atomic_fetch_add(&st->mism, 1UL, __ATOMIC_RELAXED);
        }
    }
}

static void ff_run_shadow(int sid, uint8_t *fs, uint64_t tick) {
    const FaFlowSite *site = &ff_sites[sid];
    FaFlowStats *st = &ff_stats[sid];
    int roll_due[FF_NPREC];
    for (int p = 0; p < FF_NPREC; p++) {
        uint32_t interval = ff_ld_u32(fs + (size_t)p * FF_PREC_STRIDE);
        roll_due[p] = ff_is_rollover_tick(interval, tick);
    }
    FaFlowPred preds_in[FF_SHADOW_MAX], preds_out[FF_SHADOW_MAX];
    size_t np_in = 0, np_out = 0;
    uint8_t *in_bases[FF_NPREC], *out_bases[FF_NPREC];
    size_t   in_lens[FF_NPREC],   out_lens[FF_NPREC];
    const uint8_t *pos_beg = (const uint8_t *)ff_ld_ptr(fs + FF_SAMPLE_POS);
    const uint8_t *pos_end = (const uint8_t *)ff_ld_ptr(fs + FF_SAMPLE_POS + 8);
    const uint8_t *neg_map = fs + FF_SAMPLE_NEG;

    ff_predict_side(site, st, fs, pos_beg, pos_end, FF_PREC_IN_MAP, tick,
                    preds_in, &np_in, in_bases, in_lens, roll_due);
    ff_predict_side(site, st, fs,
                    (const uint8_t *)ff_ld_ptr(neg_map),
                    (const uint8_t *)ff_ld_ptr(neg_map + 8),
                    FF_PREC_OUT_MAP, tick,
                    preds_out, &np_out, out_bases, out_lens, roll_due);

    for (int p = 0; p < FF_NPREC; p++) {
        site->prec_native(fs + (size_t)p * FF_PREC_STRIDE, tick, pos_beg, pos_end, neg_map);
    }

    ff_verify_preds(st, fs, FF_PREC_IN_MAP, preds_in, np_in, in_bases, in_lens);
    ff_verify_preds(st, fs, FF_PREC_OUT_MAP, preds_out, np_out, out_bases, out_lens);
}

#define FF_DEF_WRAPPERS(idx, name)                                      \
    static void ff_##name##_live(uint8_t *fs, uint64_t tick) {          \
        ff_run_live(idx, fs, tick, 0);                                  \
    }                                                                   \
    static void ff_##name##_count(uint8_t *fs, uint64_t tick) {         \
        ff_run_live(idx, fs, tick, 1);                                  \
    }                                                                   \
    static void ff_##name##_shadow(uint8_t *fs, uint64_t tick) {        \
        ff_run_shadow(idx, fs, tick);                                   \
    }

FF_DEF_WRAPPERS(FF_SITE_ITEMS,  items)
FF_DEF_WRAPPERS(FF_SITE_FLUIDS, fluids)
FF_DEF_WRAPPERS(FF_SITE_ENTITY, entity)
FF_DEF_WRAPPERS(FF_SITE_ELEC,   elec)
FF_DEF_WRAPPERS(FF_SITE_POLL,   poll)
#undef FF_DEF_WRAPPERS

typedef struct {
    const char *caller_sym;
    size_t      caller_sz[3];
    size_t      slice_off[3];
    size_t      slice_len;
    uint64_t    slice_fp[3];
    size_t      call1_off[3];
    const char *prec_sym;
    uint64_t    prec_fp[3];
    const char *emp_sym;
    size_t      emp_sz;
    uint64_t    emp_fp[3];
    uint8_t     is_key3;
    uint8_t     lea7[7];
    void      (*fn_live)(uint8_t *, uint64_t);
    void      (*fn_count)(uint8_t *, uint64_t);
    void      (*fn_shadow)(uint8_t *, uint64_t);
} FaFlowSpec;

static const FaFlowSpec ff_specs[FF_SITE_COUNT] = {
    {
        "_ZN9ForceData6updateE7MapTick",
        { 0x84a2, 0x84a2, 0x84a2 },
        { 0x6cbb, 0x6cbb, 0x6cbb }, 0x10a,
        { UINT64_C(0xf99e5fe78da835ba), UINT64_C(0xf99e5fe78da835ba), UINT64_C(0x73b9aeaff979dbc7) },
        { 0x6ce0, 0x6ce0, 0x6ce0 },
        "_ZN14FlowStatisticsI13IDWithQualityI2IDI13ItemPrototypetEEmvE9Precision10onNextTickE7MapTickRK7FlatMapIS4_dSt4lessIvEESD_",
        { UINT64_C(0x4ed1989c45ce1cab), UINT64_C(0x127b7bfb2d16f407), UINT64_C(0xd1ddbd66ae3a29e8) },
        "_ZN7FlatMapI13IDWithQualityI2IDI13ItemPrototypetEEN14FlowStatisticsIS4_mvE9Precision22ElementUsageStatisticsESt4lessIvEE25private_emplace_hint_implIRKS4_JRjEEESt4pairIN9__gnu_cxx17__normal_iteratorIP4PairIS4_S8_ESt6vectorISK_SaISK_EEEEbESP_OT_DpOT0_",
        0x5d7,
        { UINT64_C(0xd7873e3ed92c1530), UINT64_C(0x42de89459e8dd8a2), UINT64_C(0xc28268e58bf80a59) },
        1, { 0x48, 0x8d, 0xbb, 0x80, 0x00, 0x00, 0x00 },
        ff_items_live, ff_items_count, ff_items_shadow
    },
    {
        "_ZN9ForceData6updateE7MapTick",
        { 0x84a2, 0x84a2, 0x84a2 },
        { 0x6ede, 0x6ede, 0x6ede }, 0x10a,
        { UINT64_C(0x986b97c3c1fe4056), UINT64_C(0x986b97c3c1fe4056), UINT64_C(0xc0f8787d3bd83326) },
        { 0x6f03, 0x6f03, 0x6f03 },
        "_ZN14FlowStatisticsI2IDI14FluidPrototypetEdvE9Precision10onNextTickE7MapTickRK7FlatMapIS2_dSt4lessIvEESB_",
        { UINT64_C(0x25e20cbb753875d6), UINT64_C(0x93d850709645a900), UINT64_C(0x979f9accfb1aa393) },
        "_ZN7FlatMapI2IDI14FluidPrototypetEN14FlowStatisticsIS2_dvE9Precision22ElementUsageStatisticsESt4lessIvEE25private_emplace_hint_implIRKS2_JRjEEESt4pairIN9__gnu_cxx17__normal_iteratorIP4PairIS2_S6_ESt6vectorISI_SaISI_EEEEbESN_OT_DpOT0_",
        0x32d,
        { UINT64_C(0x70c06fecc123dd16), UINT64_C(0x817e462d621b8a9d), UINT64_C(0xd0be8e336cd12b4f) },
        0, { 0x48, 0x8d, 0xbb, 0x80, 0x00, 0x00, 0x00 },
        ff_fluids_live, ff_fluids_count, ff_fluids_shadow
    },
    {
        "_ZN14FlowStatisticsI13IDWithQualityI2IDI15EntityPrototypetEEmvE10onNextTickE7MapTick",
        { 0x215, 0x215, 0x215 },
        { 0x0, 0x0, 0x0 }, 0x215,
        { UINT64_C(0x4e62c1c687b6f90a), UINT64_C(0x754b6cba1dc0b201), UINT64_C(0x5ed33007350ecdd9) },
        { 0x29, 0x29, 0x29 },
        "_ZN14FlowStatisticsI13IDWithQualityI2IDI15EntityPrototypetEEmvE9Precision10onNextTickE7MapTickRK7FlatMapIS4_dSt4lessIvEESD_",
        { UINT64_C(0x4fef1e008beda4b5), UINT64_C(0x2fd9b0a3e062d404), UINT64_C(0x0ea44830b61916c4) },
        "_ZN7FlatMapI13IDWithQualityI2IDI15EntityPrototypetEEN14FlowStatisticsIS4_mvE9Precision22ElementUsageStatisticsESt4lessIvEE25private_emplace_hint_implIRKS4_JRjEEESt4pairIN9__gnu_cxx17__normal_iteratorIP4PairIS4_S8_ESt6vectorISK_SaISK_EEEEbESP_OT_DpOT0_",
        0x5d7,
        { UINT64_C(0xe8c2c3712347ae3f), UINT64_C(0xd701c64a109d318c), UINT64_C(0x445694dc1d55b8f8) },
        1, { 0x48, 0x8d, 0xbb, 0x80, 0x00, 0x00, 0x00 },
        ff_entity_live, ff_entity_count, ff_entity_shadow
    },
    {
        "_ZN22ElectricNetworkManager6updateEj",
        { 0x195b, 0x195b, 0x195b },
        { 0xd20, 0xd20, 0xd20 }, 0x103,
        { UINT64_C(0xa640c8675f9cf10a), UINT64_C(0xa640c8675f9cf10a), UINT64_C(0xa640c8675f9cf10a) },
        { 0xd3e, 0xd3e, 0xd3e },
        "_ZN14FlowStatisticsI13IDWithQualityI2IDI15EntityPrototypetEEd14ElectricityTagE9Precision10onNextTickE7MapTickRK7FlatMapIS4_dSt4lessIvEESE_",
        { UINT64_C(0x79ead402baa9b1a2), UINT64_C(0xc81dc6e1d649453a), UINT64_C(0xc81dc6e1d649453a) },
        "_ZN7FlatMapI13IDWithQualityI2IDI15EntityPrototypetEEN14FlowStatisticsIS4_d14ElectricityTagE9Precision22ElementUsageStatisticsESt4lessIvEE25private_emplace_hint_implIRKS4_JRjEEESt4pairIN9__gnu_cxx17__normal_iteratorIP4PairIS4_S9_ESt6vectorISL_SaISL_EEEEbESQ_OT_DpOT0_",
        0x5c7,
        { UINT64_C(0x04b41386f20c02ee), UINT64_C(0xaf16270483d71f9f), UINT64_C(0x2ab6228ef702ca17) },
        1, { 0x49, 0x8d, 0xbe, 0x80, 0x00, 0x00, 0x00 },
        ff_elec_live, ff_elec_count, ff_elec_shadow
    },
    {
        "_ZN3Map14updateEntitiesEb",
        { 0x5283, 0x52f3, 0x5283 },
        { 0x3c4d, 0x3cbd, 0x3c4d }, 0x103,
        { UINT64_C(0x522546205b0a1c1b), UINT64_C(0x522546205b0a1c1b), UINT64_C(0x522546205b0a1c1b) },
        { 0x3c6b, 0x3cdb, 0x3c6b },
        "_ZN14FlowStatisticsI2IDI15EntityPrototypetEdvE9Precision10onNextTickE7MapTickRK7FlatMapIS2_dSt4lessIvEESB_",
        { UINT64_C(0xc193f9b0e0c6b980), UINT64_C(0x56a50dcc7953839a), UINT64_C(0x6ef8d37a8abf0891) },
        "_ZN7FlatMapI2IDI15EntityPrototypetEN14FlowStatisticsIS2_dvE9Precision22ElementUsageStatisticsESt4lessIvEE25private_emplace_hint_implIRKS2_JRjEEESt4pairIN9__gnu_cxx17__normal_iteratorIP4PairIS2_S6_ESt6vectorISI_SaISI_EEEEbESN_OT_DpOT0_",
        0x32d,
        { UINT64_C(0x400d12780ce09ca2), UINT64_C(0xbe58d31742fc12e9), UINT64_C(0xdbf2d46d8a338b0b) },
        0, { 0x48, 0x8d, 0xbb, 0x80, 0x00, 0x00, 0x00 },
        ff_poll_live, ff_poll_count, ff_poll_shadow
    }
};

static int fa_flow_fanout_install(void) {
    FaBuild2128 build = fa_build_id_2128(exe_build_id, exe_build_id_valid);
    if (!sym_table || !build) return 0;
    int bi = build == FA_BUILD_HEADLESS ? 0 : build == FA_BUILD_STEAM ? 1 : 2;

    uintptr_t call1[FF_SITE_COUNT];
    for (int i = 0; i < FF_SITE_COUNT; i++) {
        const FaFlowSpec *sp = &ff_specs[i];
        uintptr_t caller = fa_symbol_at_size(sp->caller_sym, sp->caller_sz[bi]);
        uintptr_t prec   = fa_symbol_at_size(sp->prec_sym, 0x366);
        uintptr_t emp    = fa_symbol_at_size(sp->emp_sym, sp->emp_sz);
        if (!caller || !prec || !emp) return 0;
        if (!fa_code_matches_2128(build, (const uint8_t *)(caller + sp->slice_off[bi]), sp->slice_len,
                                  sp->slice_fp[0], sp->slice_fp[1], sp->slice_fp[2])) return 0;
        if (!fa_code_matches_2128(build, (const uint8_t *)prec, 0x366,
                                  sp->prec_fp[0], sp->prec_fp[1], sp->prec_fp[2])) return 0;
        if (!fa_code_matches_2128(build, (const uint8_t *)emp, sp->emp_sz,
                                  sp->emp_fp[0], sp->emp_fp[1], sp->emp_fp[2])) return 0;
        call1[i] = caller + sp->call1_off[bi];
        for (int k = 0; k < FF_NPREC; k++) {
            if (!fa_call_matches((const uint8_t *)(call1[i] + (size_t)k * 0x20U), prec)) return 0;
        }
        if (memcmp((const void *)(call1[i] + 5U), sp->lea7, 7U) != 0) return 0;
        ff_sites[i].prec_native    = (FaFlowPrecFn)prec;
        ff_sites[i].emplace_native = (void *)emp;
        ff_sites[i].is_key3        = sp->is_key3;
    }

    uint8_t *page = fa_rscan_alloc_near(call1[0]);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patches[FF_SITE_COUNT * 2];
    for (int i = 0; i < FF_SITE_COUNT; i++) {
        const FaFlowSpec *sp = &ff_specs[i];
        uintptr_t target = cfg_flow_fanout == 2 ? (uintptr_t)sp->fn_shadow
                         : cfg_stats >= 2       ? (uintptr_t)sp->fn_count
                                                : (uintptr_t)sp->fn_live;
        patches[i] = (FaRsPatch){ call1[i], rs_pc(&e), 5 };
        rs_jmp_abs(&e, target);
        patches[FF_SITE_COUNT + i] = (FaRsPatch){ call1[i] + 5U, call1[i] + 5U + FF_SKIP_LEN, 7 };
    }
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) ||
        !fa_patch_branches(patches, FF_SITE_COUNT * 2, FF_SITE_COUNT)) {
        munmap(page, 4096);
        return 0;
    }
    for (int i = 0; i < FF_SITE_COUNT; i++) {
        fa_hook_skips(patches[FF_SITE_COUNT + i].site, FF_SKIP_LEN);
    }
    return 1;
}

static void fa_flow_fanout_report(void) {
    unsigned long fast = 0, fb = 0, roll = 0, checks = 0, mism = 0;
    for (int i = 0; i < FF_SITE_COUNT; i++) {
        fast   += __atomic_load_n(&ff_stats[i].fast,   __ATOMIC_RELAXED);
        fb     += __atomic_load_n(&ff_stats[i].fb,     __ATOMIC_RELAXED);
        roll   += __atomic_load_n(&ff_stats[i].roll,   __ATOMIC_RELAXED);
        checks += __atomic_load_n(&ff_stats[i].checks, __ATOMIC_RELAXED);
        mism   += __atomic_load_n(&ff_stats[i].mism,   __ATOMIC_RELAXED);
    }
    char buf[512];
    int n = snprintf(buf, sizeof(buf),
        "[FA FLOW_FANOUT] mode=%d on=%d fast=%lu fb=%lu roll=%lu checks=%lu mism=%lu "
        "(items=%lu/%lu fluids=%lu/%lu entity=%lu/%lu elec=%lu/%lu poll=%lu/%lu)\n",
        cfg_flow_fanout, flow_fanout_active, fast, fb, roll, checks, mism,
        __atomic_load_n(&ff_stats[0].fast, __ATOMIC_RELAXED), __atomic_load_n(&ff_stats[0].fb, __ATOMIC_RELAXED),
        __atomic_load_n(&ff_stats[1].fast, __ATOMIC_RELAXED), __atomic_load_n(&ff_stats[1].fb, __ATOMIC_RELAXED),
        __atomic_load_n(&ff_stats[2].fast, __ATOMIC_RELAXED), __atomic_load_n(&ff_stats[2].fb, __ATOMIC_RELAXED),
        __atomic_load_n(&ff_stats[3].fast, __ATOMIC_RELAXED), __atomic_load_n(&ff_stats[3].fb, __ATOMIC_RELAXED),
        __atomic_load_n(&ff_stats[4].fast, __ATOMIC_RELAXED), __atomic_load_n(&ff_stats[4].fb, __ATOMIC_RELAXED));
    fa_write_stderr_sn(buf, sizeof(buf), n);
}
