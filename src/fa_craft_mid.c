// ============================================================================
// Mid-Recipe Whole-Update Specialization for AssemblingMachine & Furnace
// (FA_CRAFT_MID) — SSE2 exact scalar kernel, native energy/pollution/anim
//
// Modes:
//   0 = off
//   1 = live (replace proven mid-recipe nonfinishing electric updates)
//   2 = shadow (always run original update once and compare full state)
//   3 = counters only (classify read-only, always run original update once)
//   4 = wrapper-only control (always run original update once, no inspection)
//   5 = classify-and-discard control (inspect, discard, run original once)
// ============================================================================

#include <emmintrin.h>

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif

enum {
    CMID_POL_OFF     = 0,
    CMID_POL_LIVE    = 1,
    CMID_POL_SHADOW  = 2,
    CMID_POL_COUNT   = 3,
    CMID_POL_WRAP    = 4,
    CMID_POL_DISCARD = 5
};

enum {
    CMID_CLS_ASM = 0,
    CMID_CLS_FUR = 1
};

enum {
    CMID_REJ_NONE           = 0,
    CMID_REJ_VPTR           = 1,
    CMID_REJ_EJECTION       = 2,
    CMID_REJ_RECIPE_SETUP   = 3,
    CMID_REJ_PARAMETER      = 4,
    CMID_REJ_START          = 5,
    CMID_REJ_ORD_DUE        = 6,
    CMID_REJ_NEG_BONUS      = 7,
    CMID_REJ_BONUS_DUE      = 8,
    CMID_REJ_HEALTH         = 9,
    CMID_REJ_OLD_OVERLOAD   = 10,
    CMID_REJ_MIXED_FLUID    = 11,
    CMID_REJ_SOURCE_OWNER   = 12,
    CMID_REJ_QUALITY_BOUNDS = 13,
    CMID_REJ_INVALID_MATH   = 14,
    CMID_REJ_PARTIAL_POWER  = 15,
    CMID_REJ_FINISHING      = 16,
    CMID_REJ_COUNT          = 17
};

enum {
    CMID_MIS_NONE      = 0,
    CMID_MIS_UNLINKED  = 1,
    CMID_MIS_VPTR      = 2,
    CMID_MIS_ES_PTR    = 3,
    CMID_MIS_DELETED   = 4,
    CMID_MIS_ENERGY    = 5,
    CMID_MIS_POLL      = 6,
    CMID_MIS_PROG      = 7,
    CMID_MIS_BONUS     = 8,
    CMID_MIS_ENT_WORD  = 9,
    CMID_MIS_CM_FLAGS  = 10,
    CMID_MIS_ANIM_TICK = 11,
    CMID_MIS_RECIPE    = 12,
    CMID_MIS_DROP_TGT  = 13,
    CMID_MIS_GIVE_PRM  = 14,
    CMID_MIS_SLEEP     = 15,
    CMID_MIS_PRODS     = 16
};

typedef struct {
    uint8_t   accepted;
    uint8_t   rej;
    uint8_t   poll_active;
    uint8_t   poll_known;
    uint8_t   poll_zero_sel;
    uint8_t   poll_nz_sel_em0;
    uint8_t   entry_mid_prog;
    uint8_t   would_be_eq_fin;
    uint8_t   accepted_new_bonus_due;
    uint8_t   drop_suppressed_cand;
    uint16_t  entity_id;
    uint16_t  surf_poll;
    uint16_t  recipe_id;
    uint8_t  *es;
    uint8_t  *chunk;
    double    cost;
    double    speed;
    double    step;
    double    newP;
    double    newB;
    double    poll_mul;
    double    expected_energy;
    double    expected_poll_amt;
    float     es_emiss;
} FaCraftMidDecision;

typedef struct {
    uint8_t  valid;
    uint8_t  cls;
    uint8_t  reason;
    uint8_t  pad;
    uint64_t visit_ord;
    uint64_t unit_num;
    uint64_t exp_u64;
    uint64_t obs_u64;
    uint16_t recipe_id;
    uint16_t surf_poll;
    uint32_t ent_word;
} FaCraftMidMismatch;

typedef struct {
    uint64_t visits;
    uint64_t original;
    uint64_t accepted;
    uint64_t committed;
    uint64_t verified;
    uint64_t unverified;
    uint64_t mismatches;
    uint64_t other_tid;
    uint64_t reentry;
    uint64_t unexpected_ret;
    uint64_t poll_tab[2][2]; // [quiet=0/active=1][rej=0/acc=1]
    uint64_t poll_unknown;
    uint64_t entry_mid_prog;
    uint64_t poll_zero_sel;
    uint64_t poll_nz_sel_em0;
    uint64_t would_be_eq_fin;
    uint64_t accepted_new_bonus_due;
    uint64_t drop_suppressed_cand;
    uint64_t rej[CMID_REJ_COUNT];
    FaCraftMidMismatch first_bad;
} FaCraftMidClassStats;

static FaCraftMidClassStats cmid_stats[2];
static uint64_t cmid_tid;
static __thread int tls_cmid_in_visit;

typedef double (*fa_cmid_es_extract_fn)(void *es, double cost, void *chunk,
                                        uint32_t entity_id, double poll_mul,
                                        uint32_t allow_poll);
typedef void   (*fa_cmid_anim_fn)(void *m, double speed);
typedef void   (*fa_cmid_orig_upd_fn)(void *m);

static inline uint8_t cmid_ld_u8(const uint8_t *p)   { return *p; }
static inline uint16_t cmid_ld_u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline uint32_t cmid_ld_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline int32_t cmid_ld_i32(const uint8_t *p)  { int32_t v;  memcpy(&v, p, 4); return v; }
static inline uint64_t cmid_ld_u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline uintptr_t cmid_ld_ptr(const uint8_t *p){ uintptr_t v; memcpy(&v, p, sizeof(v)); return v; }
static inline float cmid_ld_f32(const uint8_t *p)    { float v;    memcpy(&v, p, 4); return v; }
static inline double cmid_ld_f64(const uint8_t *p)   { double v;   memcpy(&v, p, 8); return v; }

static inline void cmid_st_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void cmid_st_f64(uint8_t *p, double v)   { memcpy(p, &v, 8); }

static inline uint32_t cmid_f32_bits(float v)  { uint32_t b; memcpy(&b, &v, 4); return b; }
static inline uint64_t cmid_f64_bits(double v) { uint64_t b; memcpy(&b, &v, 8); return b; }

static inline int cmid_f64_finite(double x) {
    return (cmid_f64_bits(x) & 0x7ff0000000000000ULL) != 0x7ff0000000000000ULL;
}

static inline int cmid_f32_finite(float x) {
    return (cmid_f32_bits(x) & 0x7f800000U) != 0x7f800000U;
}

static inline int cmid_f32_is_zero(float x) {
    return (cmid_f32_bits(x) & 0x7fffffffU) == 0U;
}

static inline int cmid_vec_read_double(const uint8_t *vec, uint8_t idx, double *out) {
    uintptr_t beg = cmid_ld_ptr(vec + 0U);
    uintptr_t end = cmid_ld_ptr(vec + 8U);
    if (!beg || end < beg || (beg & 7U) != 0U || ((end - beg) & 7U) != 0U) return 0;
    size_t count = (size_t)(end - beg) >> 3;
    if ((size_t)idx >= count) return 0;
    memcpy(out, (const void *)(beg + ((size_t)idx << 3)), 8);
    return 1;
}

static inline __attribute__((always_inline)) void fa_craft_mid_inspect(
    const FaCraftMidInfo *info, const uint8_t *m, int cls, FaCraftMidDecision *d) {
    memset(d, 0, sizeof(*d));

    // 1. Identity & live entity
    const uintptr_t want_vptr = (cls == CMID_CLS_ASM) ? info->vptr_asm : info->vptr_fur;
    if (cmid_ld_ptr(m) != want_vptr || (m[info->entity_deleted_off] & info->entity_deleted_mask) != 0U) {
        d->rej = CMID_REJ_VPTR;
        return;
    }

    // 2. Ejection prefix
    if (cmid_ld_ptr(m + info->drop_target_off) != 0U) {
        if ((m[info->cm_flags_off] & 0x40U) != 0U) d->drop_suppressed_cand = 1U;
        d->rej = CMID_REJ_EJECTION;
        return;
    }

    // 3. Recipe lookup (re-read begin/end live on every visit)
    const uint16_t rid = cmid_ld_u16(m + info->recipe_id_off);
    d->recipe_id = rid;
    if (rid == 0U) {
        d->rej = CMID_REJ_RECIPE_SETUP;
        return;
    }
    const uint8_t *rvec = (const uint8_t *)info->recipe_vec_addr;
    const uintptr_t rbeg = cmid_ld_ptr(rvec + 0U);
    const uintptr_t rend = cmid_ld_ptr(rvec + 8U);
    if (!rbeg || rend < rbeg || (rbeg & 7U) != 0U || ((rend - rbeg) & 7U) != 0U) {
        d->rej = CMID_REJ_RECIPE_SETUP;
        return;
    }
    const size_t rcount = (size_t)(rend - rbeg) >> 3;
    if ((size_t)rid >= rcount) {
        d->rej = CMID_REJ_RECIPE_SETUP;
        return;
    }
    const uint8_t *rec = (const uint8_t *)cmid_ld_ptr((const uint8_t *)(rbeg + ((size_t)rid << 3)));
    if (!rec || cmid_ld_u16(rec + info->recipe_id_field_off) != rid) {
        d->rej = CMID_REJ_RECIPE_SETUP;
        return;
    }

    // 4. Non-parameter recipe
    if (rec[info->recipe_is_param_off] != 0U) {
        d->rej = CMID_REJ_PARAMETER;
        return;
    }

    // 5. Existing mid-recipe progress
    const double P = cmid_ld_f64(m + info->prog_off);
    const double R = cmid_ld_f64(rec + info->recipe_energy_off);
    if (P == 0.0) {
        d->rej = CMID_REJ_START;
        return;
    }
    if (!cmid_f64_finite(P) || !cmid_f64_finite(R) || !(R > 0.0) || P < 0.0) {
        d->rej = CMID_REJ_INVALID_MATH;
        return;
    }
    d->entry_mid_prog = 1U;
    if (!(P < R)) {
        d->rej = CMID_REJ_ORD_DUE;
        return;
    }

    // 6. Pending bonus production
    const double B = cmid_ld_f64(m + info->bonus_off);
    if (!cmid_f64_finite(B)) {
        d->rej = CMID_REJ_INVALID_MATH;
        return;
    }
    if (B < 0.0) {
        d->rej = CMID_REJ_NEG_BONUS;
        return;
    }
    if (!((B + info->bonus_eps) < R)) {
        d->rej = CMID_REJ_BONUS_DUE;
        return;
    }

    // 7. Safe success tail: health, old overload flag, mixed fluid
    const uint8_t *proto = (const uint8_t *)cmid_ld_ptr(m + info->proto_off);
    if (!proto || !cmid_f32_is_zero(cmid_ld_f32(proto + info->proto_health_prod_off))) {
        d->rej = CMID_REJ_HEALTH;
        return;
    }
    if ((m[info->cm_flags_off] & 0x01U) != 0U) {
        d->rej = CMID_REJ_OLD_OVERLOAD;
        return;
    }
    if (cmid_ld_u16(rec + info->recipe_item_ing_off) != 0U &&
        cmid_ld_u32(rec + info->recipe_fluid_prod_off) != 0U) {
        d->rej = CMID_REJ_MIXED_FLUID;
        return;
    }

    // 8. Source, owner, map, chunk, surface
    uint8_t *es = (uint8_t *)cmid_ld_ptr(m + info->es_off);
    uint8_t *chunk = (uint8_t *)cmid_ld_ptr(m + info->chunk_off);
    uint8_t *map = (uint8_t *)cmid_ld_ptr(m + info->map_off);
    if (!es || !chunk || !map ||
        cmid_ld_ptr(es) != info->elec_es_vtable ||
        es[info->es_type_off] != 1U ||
        es[info->es_owner_off] != 1U ||
        cmid_ld_ptr(es + info->es_owner_ptr_off) != (uintptr_t)m) {
        d->rej = CMID_REJ_SOURCE_OWNER;
        return;
    }
    const uint8_t *surf = (const uint8_t *)cmid_ld_ptr(chunk + info->chunk_surf_off);
    if (!surf) {
        d->rej = CMID_REJ_SOURCE_OWNER;
        return;
    }
    const uint16_t surf_poll = cmid_ld_u16(surf + info->surf_poll_off);
    const float es_emiss = cmid_ld_f32(es + info->es_emiss_off);
    d->poll_known = 1U;
    d->surf_poll = surf_poll;
    d->es_emiss = es_emiss;
    if (surf_poll == 0U) {
        d->poll_zero_sel = 1U;
        d->poll_active = 0U;
    } else if (cmid_f32_is_zero(es_emiss)) {
        d->poll_nz_sel_em0 = 1U;
        d->poll_active = 0U;
    } else {
        d->poll_active = 1U;
    }

    // 9. Quality multiplier vectors (machine quality at m+0x91)
    const uint8_t q = m[info->qual_off];
    const uint8_t eq_flag = proto[info->proto_eq_flag_off];
    if (eq_flag > 1U) {
        d->rej = CMID_REJ_QUALITY_BOUNDS;
        return;
    }
    double speed_mul = 1.0;
    if (!cmid_vec_read_double(proto + info->proto_sq_vec_off, q, &speed_mul)) {
        d->rej = CMID_REJ_QUALITY_BOUNDS;
        return;
    }
    double energy_mul = 1.0;
    if (eq_flag == 1U) {
        if (!cmid_vec_read_double(proto + info->proto_eq_vec_off, q, &energy_mul)) {
            d->rej = CMID_REJ_QUALITY_BOUNDS;
            return;
        }
    }

    // 10. FP environment & exact scalar binary64 arithmetic
    if ((_mm_getcsr() & 0xffc0U) != 0x1f80U) {
        d->rej = CMID_REJ_INVALID_MATH;
        return;
    }

    const int32_t eff_cons = cmid_ld_i32(m + info->eff_cons_off);
    const int32_t eff_spd  = cmid_ld_i32(m + info->eff_spd_off);
    const int32_t eff_prod = cmid_ld_i32(m + info->eff_prod_off);
    const int32_t eff_poll = cmid_ld_i32(m + info->eff_poll_off);
    const int32_t c_prod   = cmid_ld_i32(m + info->cached_prod_off);
    const int32_t r_cap    = cmid_ld_i32(rec + info->recipe_prod_cap_off);

    double baseE = cmid_ld_f64(proto + info->proto_energy_off);
    if (eq_flag == 1U) baseE = baseE * energy_mul;
    const double cost = ((double)eff_cons / 10000.0 + 1.0) * baseE;
    const double buf  = cmid_ld_f64(es + info->es_energy_off);
    const double left = buf - cost;

    const double baseS = cmid_ld_f64(proto + info->proto_speed_off) * speed_mul;
    const double speed = ((double)eff_spd / 10000.0 + 1.0) * baseS;
    const double step  = speed / 60.0;

    if (!cmid_f64_finite(baseE) || !cmid_f64_finite(cost) || !(cost > 0.0) ||
        !cmid_f64_finite(buf) || buf < 0.0 || !cmid_f64_finite(left) ||
        !cmid_f64_finite(baseS) || !cmid_f64_finite(speed) || !(speed > 0.0) ||
        !cmid_f64_finite(step) || !(step > 0.0) || r_cap < 0) {
        d->rej = CMID_REJ_INVALID_MATH;
        return;
    }

    if (!(left >= 0.0)) {
        d->rej = CMID_REJ_PARTIAL_POWER;
        return;
    }

    const double rem = R - P;
    if (!cmid_f64_finite(rem)) {
        d->rej = CMID_REJ_INVALID_MATH;
        return;
    }
    if (!(rem > step)) {
        if (rem == step) d->would_be_eq_fin = 1U;
        d->rej = CMID_REJ_FINISHING;
        return;
    }

    // Signed saturating add then clamp [0, r_cap]
    int64_t sum64 = (int64_t)eff_prod + (int64_t)c_prod;
    if (sum64 > (int64_t)INT32_MAX) sum64 = (int64_t)INT32_MAX;
    if (sum64 < (int64_t)INT32_MIN) sum64 = (int64_t)INT32_MIN;
    int32_t points = (int32_t)sum64;
    if (points < 0) points = 0;
    if (points > r_cap) points = r_cap;

    const double rate = (double)points / 10000.0;
    const double newP = P + step;
    const double newB = (rate * step) + B;
    if (!cmid_f64_finite(newP) || !cmid_f64_finite(newB)) {
        d->rej = CMID_REJ_INVALID_MATH;
        return;
    }

    double poll_mul = 0.0;
    double poll_amt = 0.0;
    if (d->poll_active) {
        const double r_em = cmid_ld_f64(rec + info->recipe_emiss_mul_off);
        const double em_d = (double)es_emiss;
        poll_mul = ((double)eff_poll / 10000.0 + 1.0) * r_em;
        poll_amt = (em_d * cost) * poll_mul;
        if (!cmid_f32_finite(es_emiss) || !cmid_f64_finite(r_em) ||
            !cmid_f64_finite(poll_mul) || !cmid_f64_finite(poll_amt)) {
            d->rej = CMID_REJ_INVALID_MATH;
            return;
        }
    }

    if ((newB + info->bonus_eps) >= R) d->accepted_new_bonus_due = 1U;

    d->accepted          = 1U;
    d->rej               = CMID_REJ_NONE;
    d->entity_id         = cmid_ld_u16(proto + info->proto_entity_id_off);
    d->es                = es;
    d->chunk             = chunk;
    d->cost              = cost;
    d->speed             = speed;
    d->step              = step;
    d->newP              = newP;
    d->newB              = newB;
    d->poll_mul          = poll_mul;
    d->expected_energy   = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(left)));
    d->expected_poll_amt = poll_amt;
}

static inline __attribute__((always_inline)) void fa_craft_mid_commit(
    const FaCraftMidInfo *info, uint8_t *m, const FaCraftMidDecision *d, int cls, int do_stats) {
    // 1. Native electric extraction + pollution (first irreversible action)
    double extracted = ((fa_cmid_es_extract_fn)info->es_extract_addr)(
        d->es, d->cost, d->chunk, (uint32_t)d->entity_id, d->poll_mul, 1U);
    if (do_stats && cmid_f64_bits(extracted) != cmid_f64_bits(d->cost)) {
        cmid_stats[cls].unexpected_ret++;
    }

    // 2. Native animation update
    ((fa_cmid_anim_fn)info->anim_addr)(m, d->speed);

    // 3. Store newP then newB
    cmid_st_f64(m + info->prog_off, d->newP);
    cmid_st_f64(m + info->bonus_off, d->newB);

    // 4. Mirror bit 0 of m+0xd0 into bit 2 of entity word m+0x14
    uint32_t w = cmid_ld_u32(m + info->entity_word_off);
    w = (w & ~4U) | (((uint32_t)m[info->entity_mirror_src_off] & 1U) << 2);
    cmid_st_u32(m + info->entity_word_off, w);
}

static inline void cmid_record_stats_base(FaCraftMidClassStats *st, const FaCraftMidDecision *d) {
    st->visits++;
    if (d->entry_mid_prog) st->entry_mid_prog++;
    if (d->poll_zero_sel) st->poll_zero_sel++;
    if (d->poll_nz_sel_em0) st->poll_nz_sel_em0++;
    if (d->would_be_eq_fin) st->would_be_eq_fin++;
    if (d->accepted_new_bonus_due) st->accepted_new_bonus_due++;
    if (d->drop_suppressed_cand) st->drop_suppressed_cand++;
    if (d->poll_known) {
        st->poll_tab[d->poll_active ? 1 : 0][d->accepted ? 1 : 0]++;
    } else {
        st->poll_unknown++;
    }
    if (d->accepted) {
        st->accepted++;
    } else {
        if (d->rej < CMID_REJ_COUNT) st->rej[d->rej]++;
    }
}

static inline void cmid_record_mismatch(FaCraftMidClassStats *st, int cls, uint8_t reason,
                                        uint64_t unit_num, uint16_t rid, uint16_t spoll,
                                        uint32_t eword, uint64_t exp_u64, uint64_t obs_u64) {
    st->mismatches++;
    if (!st->first_bad.valid) {
        st->first_bad.valid     = 1U;
        st->first_bad.cls       = (uint8_t)cls;
        st->first_bad.reason    = reason;
        st->first_bad.visit_ord = st->visits;
        st->first_bad.unit_num  = unit_num;
        st->first_bad.recipe_id = rid;
        st->first_bad.surf_poll = spoll;
        st->first_bad.ent_word  = eword;
        st->first_bad.exp_u64   = exp_u64;
        st->first_bad.obs_u64   = obs_u64;
    }
}

static void fa_craft_mid_shadow_once(
    const FaCraftMidInfo *info, void *cur, void **iter_ptr, uint8_t *m,
    int cls, fa_cmid_orig_upd_fn orig_upd, const FaCraftMidDecision *d) {
    FaCraftMidClassStats *st = &cmid_stats[cls];
    uint64_t tid = (uint64_t)(uintptr_t)pthread_self();
    if (st->visits == 0 && cmid_tid == 0) cmid_tid = tid;
    else if (cmid_tid != 0 && tid != cmid_tid) st->other_tid++;

    if (tls_cmid_in_visit) {
        st->reentry++;
        st->unverified++;
        st->original++;
        orig_upd(m);
        return;
    }

    cmid_record_stats_base(st, d);
    st->original++;

    if (!d->accepted) {
        tls_cmid_in_visit = 1;
        orig_upd(m);
        tls_cmid_in_visit = 0;
        return;
    }

    // Snapshot pre-state for accepted prediction
    void *saved_next = *iter_ptr;
    void *saved_prev = *(void *const *)((const uint8_t *)cur + 8U);
    uintptr_t saved_vptr = cmid_ld_ptr(m);
    uint32_t saved_eword = cmid_ld_u32(m + info->entity_word_off);
    uint8_t  saved_mirror = m[info->entity_mirror_src_off] & 1U;
    uint8_t  saved_cmf = m[info->cm_flags_off];
    uint8_t  saved_sleep = m[info->sleep_reason_off];
    uint16_t saved_rid = cmid_ld_u16(m + info->recipe_id_off);
    uint8_t  saved_rq = m[info->recipe_qual_off];
    uint32_t saved_pfin = cmid_ld_u32(m + info->products_fin_off);
    uintptr_t saved_drop = cmid_ld_ptr(m + info->drop_target_off);
    uint8_t  saved_give[32];
    memcpy(saved_give, m + 0x250U, 32);
    uint64_t unit_num = cmid_ld_u64(m + info->unit_num_off);
    double saved_chunk_poll = cmid_ld_f64(d->chunk + info->chunk_poll_off);
    const uint8_t *map = (const uint8_t *)cmid_ld_ptr(m + info->map_off);
    uint64_t map_tick = cmid_ld_u64(map + info->map_tick_off);

    tls_cmid_in_visit = 1;
    orig_upd(m);
    tls_cmid_in_visit = 0;

    // Verify node stayed linked before dereferencing m
    if (*iter_ptr != saved_next || *(void *const *)((const uint8_t *)cur + 8U) != saved_prev) {
        cmid_record_mismatch(st, cls, CMID_MIS_UNLINKED, unit_num, d->recipe_id, d->surf_poll,
                             saved_eword, (uint64_t)(uintptr_t)saved_next, (uint64_t)(uintptr_t)*iter_ptr);
        return;
    }

    uintptr_t obs_vptr = cmid_ld_ptr(m);
    if (obs_vptr != saved_vptr) {
        cmid_record_mismatch(st, cls, CMID_MIS_VPTR, unit_num, d->recipe_id, d->surf_poll,
                             saved_eword, (uint64_t)saved_vptr, (uint64_t)obs_vptr);
        return;
    }
    if ((m[info->entity_deleted_off] & info->entity_deleted_mask) != 0U) {
        cmid_record_mismatch(st, cls, CMID_MIS_DELETED, unit_num, d->recipe_id, d->surf_poll,
                             saved_eword, 0ULL, (uint64_t)m[info->entity_deleted_off]);
        return;
    }
    if (cmid_ld_ptr(m + info->es_off) != (uintptr_t)d->es) {
        cmid_record_mismatch(st, cls, CMID_MIS_ES_PTR, unit_num, d->recipe_id, d->surf_poll,
                             saved_eword, (uint64_t)(uintptr_t)d->es, (uint64_t)cmid_ld_ptr(m + info->es_off));
        return;
    }

    double obs_energy = cmid_ld_f64(d->es + info->es_energy_off);
    if (cmid_f64_bits(obs_energy) != cmid_f64_bits(d->expected_energy)) {
        cmid_record_mismatch(st, cls, CMID_MIS_ENERGY, unit_num, d->recipe_id, d->surf_poll,
                             saved_eword, cmid_f64_bits(d->expected_energy), cmid_f64_bits(obs_energy));
        return;
    }

    double exp_poll = saved_chunk_poll;
    if (d->poll_active && d->expected_poll_amt != 0.0) {
        exp_poll = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(saved_chunk_poll + d->expected_poll_amt)));
    }
    double obs_poll = cmid_ld_f64(d->chunk + info->chunk_poll_off);
    if (cmid_f64_bits(obs_poll) != cmid_f64_bits(exp_poll)) {
        cmid_record_mismatch(st, cls, CMID_MIS_POLL, unit_num, d->recipe_id, d->surf_poll,
                             saved_eword, cmid_f64_bits(exp_poll), cmid_f64_bits(obs_poll));
        return;
    }

    double obs_P = cmid_ld_f64(m + info->prog_off);
    if (cmid_f64_bits(obs_P) != cmid_f64_bits(d->newP)) {
        cmid_record_mismatch(st, cls, CMID_MIS_PROG, unit_num, d->recipe_id, d->surf_poll,
                             saved_eword, cmid_f64_bits(d->newP), cmid_f64_bits(obs_P));
        return;
    }
    double obs_B = cmid_ld_f64(m + info->bonus_off);
    if (cmid_f64_bits(obs_B) != cmid_f64_bits(d->newB)) {
        cmid_record_mismatch(st, cls, CMID_MIS_BONUS, unit_num, d->recipe_id, d->surf_poll,
                             saved_eword, cmid_f64_bits(d->newB), cmid_f64_bits(obs_B));
        return;
    }

    uint32_t exp_eword = (saved_eword & ~4U) | ((uint32_t)saved_mirror << 2);
    uint32_t obs_eword = cmid_ld_u32(m + info->entity_word_off);
    if (obs_eword != exp_eword) {
        cmid_record_mismatch(st, cls, CMID_MIS_ENT_WORD, unit_num, d->recipe_id, d->surf_poll,
                             obs_eword, (uint64_t)exp_eword, (uint64_t)obs_eword);
        return;
    }

    uint8_t exp_cmf = (uint8_t)(saved_cmf | 0x08U);
    uint8_t obs_cmf = m[info->cm_flags_off];
    if (obs_cmf != exp_cmf) {
        cmid_record_mismatch(st, cls, CMID_MIS_CM_FLAGS, unit_num, d->recipe_id, d->surf_poll,
                             obs_eword, (uint64_t)exp_cmf, (uint64_t)obs_cmf);
        return;
    }

    uint64_t obs_atick = cmid_ld_u64(m + info->anim_tick_off);
    if (obs_atick != map_tick) {
        cmid_record_mismatch(st, cls, CMID_MIS_ANIM_TICK, unit_num, d->recipe_id, d->surf_poll,
                             obs_eword, map_tick, obs_atick);
        return;
    }

    if (cmid_ld_u16(m + info->recipe_id_off) != saved_rid || m[info->recipe_qual_off] != saved_rq) {
        cmid_record_mismatch(st, cls, CMID_MIS_RECIPE, unit_num, d->recipe_id, d->surf_poll,
                             obs_eword, (uint64_t)saved_rid, (uint64_t)cmid_ld_u16(m + info->recipe_id_off));
        return;
    }
    if (cmid_ld_ptr(m + info->drop_target_off) != saved_drop) {
        cmid_record_mismatch(st, cls, CMID_MIS_DROP_TGT, unit_num, d->recipe_id, d->surf_poll,
                             obs_eword, (uint64_t)saved_drop, (uint64_t)cmid_ld_ptr(m + info->drop_target_off));
        return;
    }
    if (memcmp(m + 0x250U, saved_give, 32) != 0) {
        cmid_record_mismatch(st, cls, CMID_MIS_GIVE_PRM, unit_num, d->recipe_id, d->surf_poll,
                             obs_eword, 0ULL, 1ULL);
        return;
    }
    if (m[info->sleep_reason_off] != saved_sleep) {
        cmid_record_mismatch(st, cls, CMID_MIS_SLEEP, unit_num, d->recipe_id, d->surf_poll,
                             obs_eword, (uint64_t)saved_sleep, (uint64_t)m[info->sleep_reason_off]);
        return;
    }
    if (cmid_ld_u32(m + info->products_fin_off) != saved_pfin) {
        cmid_record_mismatch(st, cls, CMID_MIS_PRODS, unit_num, d->recipe_id, d->surf_poll,
                             obs_eword, (uint64_t)saved_pfin, (uint64_t)cmid_ld_u32(m + info->products_fin_off));
        return;
    }

    st->verified++;
}

static void fa_craft_mid_atfork_child(void) {
    memset(cmid_stats, 0, sizeof(cmid_stats));
    cmid_tid = 0;
    tls_cmid_in_visit = 0;
}

static void fa_craft_mid_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    int n = 0;
    static const char *const names[2] = { "asm", "fur" };
    for (int c = 0; c < 2; c++) {
        const FaCraftMidClassStats *s = &cmid_stats[c];
        if ((size_t)n >= cap) break;
        n += snprintf(buf + n, cap - (size_t)n,
            "[FA CRAFT MID] cls=%s v=%lu orig=%lu acc=%lu com=%lu ver=%lu unv=%lu mis=%lu "
            "tid=%lu re=%lu uret=%lu "
            "ptab=%lu/%lu/%lu/%lu punk=%lu mid=%lu p0=%lu pem0=%lu eqf=%lu nb=%lu dsup=%lu "
            "rej=%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu\n",
            names[c],
            (unsigned long)s->visits, (unsigned long)s->original,
            (unsigned long)s->accepted, (unsigned long)s->committed,
            (unsigned long)s->verified, (unsigned long)s->unverified,
            (unsigned long)s->mismatches, (unsigned long)s->other_tid,
            (unsigned long)s->reentry, (unsigned long)s->unexpected_ret,
            (unsigned long)s->poll_tab[0][0], (unsigned long)s->poll_tab[0][1],
            (unsigned long)s->poll_tab[1][0], (unsigned long)s->poll_tab[1][1],
            (unsigned long)s->poll_unknown,
            (unsigned long)s->entry_mid_prog, (unsigned long)s->poll_zero_sel,
            (unsigned long)s->poll_nz_sel_em0, (unsigned long)s->would_be_eq_fin,
            (unsigned long)s->accepted_new_bonus_due, (unsigned long)s->drop_suppressed_cand,
            (unsigned long)s->rej[1], (unsigned long)s->rej[2],
            (unsigned long)s->rej[3], (unsigned long)s->rej[4],
            (unsigned long)s->rej[5], (unsigned long)s->rej[6],
            (unsigned long)s->rej[7], (unsigned long)s->rej[8],
            (unsigned long)s->rej[9], (unsigned long)s->rej[10],
            (unsigned long)s->rej[11], (unsigned long)s->rej[12],
            (unsigned long)s->rej[13], (unsigned long)s->rej[14],
            (unsigned long)s->rej[15], (unsigned long)s->rej[16]);
        if (s->first_bad.valid && (size_t)n < cap) {
            n += snprintf(buf + n, cap - (size_t)n,
                "[FA CRAFT MID] first_bad cls=%s reason=%u ord=%lu unit=%lu rid=%u spoll=%u ew=0x%x exp=0x%llx obs=0x%llx\n",
                names[c], (unsigned)s->first_bad.reason,
                (unsigned long)s->first_bad.visit_ord, (unsigned long)s->first_bad.unit_num,
                (unsigned)s->first_bad.recipe_id, (unsigned)s->first_bad.surf_poll,
                s->first_bad.ent_word,
                (unsigned long long)s->first_bad.exp_u64,
                (unsigned long long)s->first_bad.obs_u64);
        }
    }
}

#if defined(__clang__)
#pragma STDC FP_CONTRACT DEFAULT
#elif defined(__GNUC__)
#pragma GCC pop_options
#endif
