// ============================================================================
// Inserter Motion Fast Path (FA_INS_MOTION) — SSE2 exact scalar kernel
// Modes:
//   0 = off
//   1 = live both verified legs (falls back to drop-only if pickup fails validation)
//   2 = shadow only (always calls native Inserter::update() once and compares)
//   3 = live drop only
//   4 = live pickup only
// ============================================================================

#include <emmintrin.h>

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif

enum {
    INSM_POL_OFF    = 0,
    INSM_POL_BOTH   = 1,
    INSM_POL_SHADOW = 2,
    INSM_POL_DROP   = 3,
    INSM_POL_PICKUP = 4
};

enum {
    INSM_MISS       = 0,
    INSM_DROP_HIT   = 1,
    INSM_PICKUP_HIT = 2
};

enum {
    INSM_REJ_NONE           = 0,
    INSM_REJ_LEG_DISABLED   = 1,
    INSM_REJ_ENTRY_FLAGS    = 2,
    INSM_REJ_NO_DROP        = 3,
    INSM_REJ_NO_PICKUP      = 4,
    INSM_REJ_CB_SPECIAL     = 5,
    INSM_REJ_SCAN_MODE      = 6,
    INSM_REJ_UNSUP_GEOM     = 7,
    INSM_REJ_NEAR_SQUARE    = 8,
    INSM_REJ_SOURCE         = 9,
    INSM_REJ_LOW_POWER      = 10,
    INSM_REJ_FINAL_APPROACH = 11,
    INSM_REJ_INVALID_INPUT  = 12,
    INSM_REJ_INSUFF_ENERGY  = 13,
    INSM_REJ_FP_ENV         = 14,
    INSM_REJ_COUNT          = 15
};

#define INSM_ENTITY_SNAP_BYTES 704U

typedef struct {
    uint8_t  leg;           // 0 = drop, 1 = pickup
    uint8_t  rej;           // INSM_REJ_*
    uint8_t  widened_cand;  // 1 if pickup sep in [7/32, 1/4)
    uint8_t  pad;
    uint16_t flags_mid;     // drop masked flags (unchanged for pickup)
    uint16_t flags1;        // final flags with CW bit updated
    uint32_t ori1;
    float    height1;
    double   dist1;
    double   energy1;
    uint8_t *es;
} FaInsMotionPred;

typedef struct {
    uint8_t  valid;
    uint8_t  leg;
    uint8_t  unverified_code; // 0=mismatch, 1=iter_chg, 2=prev_chg, 3=vptr_chg, 4=es_chg
    uint8_t  pad;
    uint32_t first_diff_off;
    uint64_t orig_u64;
    uint64_t exp_u64;
    uint64_t obs_u64;
    uint16_t flags;
    uint16_t pad2;
    uint32_t cur_ori;
    uint32_t tgt_ori;
    uint32_t rot_spd;
    uint64_t energy_bits;
    uint64_t dist_bits;
    uint64_t tgt_dist_bits;
    uint64_t pvx_bits;
    uint64_t pvy_bits;
} FaInsMotionMismatch;

static struct {
    uint64_t visits;
    uint64_t native_calls;
    uint64_t route_sel[2];
    uint64_t hits[2];
    uint64_t misses[2];
    uint64_t verified[2];
    uint64_t unverified[2];
    uint64_t mismatches[2];
    uint64_t pickup_sign_hits;
    uint64_t pickup_widen_7_32_cands;
    uint64_t rej[2][INSM_REJ_COUNT];
    FaInsMotionMismatch first_bad;
} insm_stats;

static inline uint8_t insm_ld_u8(const uint8_t *p) {
    return *p;
}
static inline uint16_t insm_ld_u16(const uint8_t *p) {
    uint16_t v; memcpy(&v, p, 2); return v;
}
static inline uint32_t insm_ld_u32(const uint8_t *p) {
    uint32_t v; memcpy(&v, p, 4); return v;
}
static inline int32_t insm_ld_i32(const uint8_t *p) {
    int32_t v; memcpy(&v, p, 4); return v;
}
static inline uint64_t insm_ld_u64(const uint8_t *p) {
    uint64_t v; memcpy(&v, p, 8); return v;
}
static inline uintptr_t insm_ld_ptr(const uint8_t *p) {
    uintptr_t v; memcpy(&v, p, sizeof(v)); return v;
}
static inline float insm_ld_f32(const uint8_t *p) {
    float v; memcpy(&v, p, 4); return v;
}
static inline double insm_ld_f64(const uint8_t *p) {
    double v; memcpy(&v, p, 8); return v;
}

static inline void insm_st_u8(uint8_t *p, uint8_t v)   { *p = v; }
static inline void insm_st_u16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static inline void insm_st_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void insm_st_u64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static inline void insm_st_f32(uint8_t *p, float v)    { memcpy(p, &v, 4); }
static inline void insm_st_f64(uint8_t *p, double v)   { memcpy(p, &v, 8); }

static inline int insm_f64_finite(double x) {
    uint64_t b;
    memcpy(&b, &x, 8);
    return (b & 0x7ff0000000000000ULL) != 0x7ff0000000000000ULL;
}

static inline int insm_f32_finite(float x) {
    uint32_t b;
    memcpy(&b, &x, 4);
    return (b & 0x7f800000U) != 0x7f800000U;
}

static inline uint32_t insm_circ_gap(uint32_t a, uint32_t b) {
    uint32_t q = b - a;
    uint32_t r = 0U - q;
    return (q <= r) ? q : r;
}

static inline int insm_f64_is_pos_int_1_or_2(double x) {
    return x == 1.0 || x == 2.0;
}

static inline int insm_f64_is_neg_int_1_or_2(double x) {
    return x == -1.0 || x == -2.0;
}

#ifdef FA_TESTING
// Independent scalar reproduction of native 0x1c5ba6d-0x1c5bc18 pickup outside-square check.
// Returns 1 if strictly outside (guaranteed moveHandTo path), 0 if inside.
static int insm_pickup_outside_oracle(int32_t pos_x, int32_t pos_y,
                                      uint32_t cur_ori, double hand_dist,
                                      double pvx, double pvy) {
    static const double k_256 = 256.0;
    static const float  k_inv2p32f = 0x1p-32f;
    static const double k_m025 = -0.25;
    static const double k_025 = 0.25;
    static const double k_A = -76.56887678023256;
    static const double k_B =  81.60201529595571;
    static const double k_C = -41.34167506665737;
    static const double k_D =   6.283185269630412;
    static const double k_E =  39.65735524898863;

    // u = f64(f32(u32_to_f32(cur_ori) * 2^-32f))
    __m128 uf = _mm_mul_ss(_mm_cvtsi64_ss(_mm_setzero_ps(), (int64_t)(uint64_t)cur_ori),
                           _mm_set_ss(k_inv2p32f));
    double u = _mm_cvtsd_f64(_mm_cvtss_sd(_mm_setzero_pd(), uf));

    __m128d lane = _mm_set_pd(u, _mm_cvtsd_f64(_mm_add_sd(_mm_set_sd(k_m025), _mm_set_sd(u))));
    __m128i ni   = _mm_cvtpd_epi32(lane);
    __m128d nd   = _mm_cvtepi32_pd(ni);
    __m128d absd = _mm_castsi128_pd(_mm_set1_epi64x((int64_t)0x7fffffffffffffffULL));
    __m128d z    = _mm_sub_pd(_mm_set1_pd(k_025), _mm_and_pd(_mm_sub_pd(lane, nd), absd));
    __m128d s    = _mm_mul_pd(z, z);
    __m128d s2   = _mm_mul_pd(s, s);
    __m128d t1   = _mm_add_pd(_mm_mul_pd(_mm_set1_pd(k_A), s), _mm_set1_pd(k_B));
    __m128d t2   = _mm_add_pd(_mm_mul_pd(_mm_set1_pd(k_C), s), _mm_set1_pd(k_D));
    __m128d p    = _mm_add_pd(_mm_mul_pd(t1, s2), t2);
    __m128d s4   = _mm_mul_pd(s2, s2);
    __m128d res  = _mm_mul_pd(_mm_add_pd(_mm_mul_pd(s4, _mm_set1_pd(k_E)), p), z);

    double px_poly = _mm_cvtsd_f64(res);
    double py_poly = -_mm_cvtsd_f64(_mm_unpackhi_pd(res, res));

    int32_t tx_off = _mm_cvttsd_si32(_mm_mul_sd(_mm_set_sd(pvx), _mm_set_sd(k_256)));
    int32_t hx_off = _mm_cvttsd_si32(_mm_mul_sd(_mm_mul_sd(_mm_set_sd(hand_dist), _mm_set_sd(px_poly)), _mm_set_sd(k_256)));
    int32_t hx = pos_x + hx_off;
    int32_t xlo = pos_x + tx_off - 0x99;
    int32_t xhi = pos_x + tx_off + 0x99;
    if (hx < xlo || hx > xhi) return 1;

    int32_t ty_off = _mm_cvttsd_si32(_mm_mul_sd(_mm_set_sd(pvy), _mm_set_sd(k_256)));
    int32_t hy_off = _mm_cvttsd_si32(_mm_mul_sd(_mm_mul_sd(_mm_set_sd(hand_dist), _mm_set_sd(py_poly)), _mm_set_sd(k_256)));
    int32_t hy = pos_y + hy_off;
    int32_t ylo = pos_y + ty_off - 0x99;
    int32_t yhi = pos_y + ty_off + 0x99;
    if (hy < ylo || hy > yhi) return 1;

    return 0;
}
#endif

static inline __attribute__((always_inline)) int fa_ins_motion_predict(
    const uint8_t *e, int policy, FaInsMotionPred *out) {
    out->rej = INSM_REJ_NONE;
    out->widened_cand = 0U;

    const uint16_t flags = insm_ld_u16(e + 0x1c4U);
    if ((flags & 0x40U) != 0U) {
        out->leg = 0U;
        out->rej = INSM_REJ_ENTRY_FLAGS;
        return INSM_MISS;
    }

    const uint32_t held_cnt = insm_ld_u32(e + 0x150U);
    const uint8_t  live_sz  = insm_ld_u8(e + 0x21aU);
    const int is_pickup = ((flags & 0x04U) != 0U) && (held_cnt < (uint32_t)live_sz);
    out->leg = (uint8_t)(is_pickup ? 1U : 0U);

    if (policy == INSM_POL_DROP && is_pickup) {
        out->rej = INSM_REJ_LEG_DISABLED;
        return INSM_MISS;
    }
    if (policy == INSM_POL_PICKUP && !is_pickup) {
        out->rej = INSM_REJ_LEG_DISABLED;
        return INSM_MISS;
    }
    if (policy == INSM_POL_SHADOW) {
        if (!is_pickup && !fa_ins_motion.valid_drop) {
            out->rej = INSM_REJ_LEG_DISABLED;
            return INSM_MISS;
        }
        if (is_pickup && !fa_ins_motion.valid_pickup) {
            out->rej = INSM_REJ_LEG_DISABLED;
            return INSM_MISS;
        }
    }

    const uintptr_t drop_ent = insm_ld_ptr(e + 0x1d0U);
    if (!drop_ent) {
        out->rej = INSM_REJ_NO_DROP;
        return INSM_MISS;
    }

    if (is_pickup) {
        if ((flags & 0x80U) != 0U) {
            out->rej = INSM_REJ_SCAN_MODE;
            return INSM_MISS;
        }
        const uintptr_t pickup_ent = insm_ld_ptr(e + 0x198U);
        if (!pickup_ent) {
            out->rej = INSM_REJ_NO_PICKUP;
            return INSM_MISS;
        }
        const uintptr_t cb = insm_ld_ptr(e + 0x260U);
        if (cb != 0U && insm_ld_u8((const uint8_t *)cb + 0x1f9U) == 1U) {
            out->rej = INSM_REJ_CB_SPECIAL;
            return INSM_MISS;
        }
    }

    const uint32_t cur_ori = insm_ld_u32(e + 0x248U);
    const uint32_t rot_spd = insm_ld_u32(e + 0x240U);
    const uint32_t hand_off = is_pickup ? 0x2b0U : 0x2a0U;
    const uint32_t tgt_ori = insm_ld_u32(e + hand_off + 8U);
    const uint32_t q   = tgt_ori - cur_ori;
    const uint32_t gap = (q <= (0U - q)) ? q : (0U - q);
    if (rot_spd == 0U || rot_spd > 0x40000000U || (uint64_t)gap < 2ULL * (uint64_t)rot_spd) {
        out->rej = INSM_REJ_FINAL_APPROACH;
        return INSM_MISS;
    }

    if (is_pickup) {
        const int32_t pos_x = insm_ld_i32(e + 0x50U);
        const int32_t pos_y = insm_ld_i32(e + 0x54U);
        if (pos_x < (INT32_MIN + 4096) || pos_x > (INT32_MAX - 4096) ||
            pos_y < (INT32_MIN + 4096) || pos_y > (INT32_MAX - 4096)) {
            out->rej = INSM_REJ_UNSUP_GEOM;
            return INSM_MISS;
        }
        const double hdist = insm_ld_f64(e + 0x250U);
        if (!insm_f64_finite(hdist) || !(hdist >= 0.0 && hdist <= 2.0)) {
            out->rej = INSM_REJ_UNSUP_GEOM;
            return INSM_MISS;
        }
        const double pvx = insm_ld_f64(e + 0x290U);
        const double pvy = insm_ld_f64(e + 0x298U);
        uint32_t facing = 0U;
        if (pvx == 0.0 && insm_f64_is_neg_int_1_or_2(pvy))      facing = 0x00000000U;
        else if (pvy == 0.0 && insm_f64_is_pos_int_1_or_2(pvx)) facing = 0x40000000U;
        else if (pvx == 0.0 && insm_f64_is_pos_int_1_or_2(pvy)) facing = 0x80000000U;
        else if (pvy == 0.0 && insm_f64_is_neg_int_1_or_2(pvx)) facing = 0xc0000000U;
        else {
            out->rej = INSM_REJ_UNSUP_GEOM;
            return INSM_MISS;
        }
        const uint32_t sep = insm_circ_gap(cur_ori, facing);
        if (sep < 0x40000000U) {
            if (sep >= 0x38000000U) out->widened_cand = 1U;
            out->rej = INSM_REJ_NEAR_SQUARE;
            return INSM_MISS;
        }
    }

    if ((_mm_getcsr() & 0xffc0U) != 0x1f80U) {
        out->rej = INSM_REJ_FP_ENV;
        return INSM_MISS;
    }

    uint8_t *const es = (uint8_t *)insm_ld_ptr(e + 0x258U);
    if (!es || insm_ld_u64(es) != (uint64_t)fa_ins_motion.elec_es_vtable ||
        insm_ld_u8(es + 0x10U) != 1U) {
        out->rej = INSM_REJ_SOURCE;
        return INSM_MISS;
    }

    const double energy = insm_ld_f64(es + 0x20U);
    if (!insm_f64_finite(energy) || !(energy >= 1e-5)) {
        out->rej = INSM_REJ_LOW_POWER;
        return INSM_MISS;
    }

    const double dist     = insm_ld_f64(e + 0x250U);
    const double tgt_dist = insm_ld_f64(e + hand_off);
    const double ext_spd  = insm_ld_f64(e + 0x238U);
    const double e_move   = insm_ld_f64(e + 0x228U);
    const double e_rot    = insm_ld_f64(e + 0x230U);
    const float  height   = insm_ld_f32(e + 0x24cU);
    if (!insm_f64_finite(dist) || !insm_f64_finite(tgt_dist) ||
        !insm_f64_finite(ext_spd) || !insm_f64_finite(e_move) ||
        !insm_f64_finite(e_rot) || !insm_f32_finite(height) ||
        !(dist >= 0.0) || !(tgt_dist >= 0.0) || !(ext_spd > 0.0) ||
        !(e_move >= 0.0) || !(e_rot >= 0.0)) {
        out->rej = INSM_REJ_INVALID_INPUT;
        return INSM_MISS;
    }

    const int cw = (q < 0x80000000U) || (q == 0x80000000U && (flags & 0x0400U) != 0U);
    const uint32_t step = cw ? rot_spd : (uint32_t)(0U - rot_spd);
    const uint32_t ori1 = cur_ori + step;
    const uint16_t flags_mid = is_pickup ? flags : (uint16_t)(flags & 0xff73U);
    const uint16_t flags1 = cw ? (uint16_t)(flags_mid | 0x0400U)
                               : (uint16_t)(flags_mid & (uint16_t)~0x0400U);

    // Exact SSE2 arithmetic matching 0x1c604b1-0x1c60692
    const __m128d v_sign_d = _mm_castsi128_pd(_mm_set_epi64x(0, (int64_t)0x8000000000000000ULL));
    const __m128d v_abs_d  = _mm_castsi128_pd(_mm_set_epi64x(0, (int64_t)0x7fffffffffffffffULL));
    const __m128d v_zero_d = _mm_setzero_pd();
    const __m128d v_dist   = _mm_set_sd(dist);
    const __m128d v_tdist  = _mm_set_sd(tgt_dist);
    const __m128d v_ext    = _mm_set_sd(ext_spd);
    const __m128d v_negext = _mm_xor_pd(v_ext, v_sign_d);
    const __m128d v_dx     = _mm_min_sd(_mm_max_sd(_mm_sub_sd(v_tdist, v_dist), v_negext), v_ext);

    const __m128d v_rturns = _mm_mul_sd(_mm_cvtsi64_sd(v_zero_d, (int64_t)(uint64_t)rot_spd),
                                        _mm_set_sd(0x1p-32));
    const __m128d v_rcost  = _mm_mul_sd(_mm_set_sd(e_rot), v_rturns);
    const __m128d v_ecost  = _mm_mul_sd(_mm_set_sd(e_move), _mm_and_pd(v_dx, v_abs_d));
    const __m128d v_need   = _mm_add_sd(v_rcost, v_ecost);
    const __m128d v_energy = _mm_set_sd(energy);
    const __m128d v_remain = _mm_sub_sd(v_energy, v_need);

    const double dx_val     = _mm_cvtsd_f64(v_dx);
    const double need_val   = _mm_cvtsd_f64(v_need);
    const double remain_val = _mm_cvtsd_f64(v_remain);
    if (!insm_f64_finite(dx_val) || !insm_f64_finite(need_val) || !(need_val >= 0.0) ||
        !insm_f64_finite(remain_val) || !(remain_val >= 0.0)) {
        out->rej = INSM_REJ_INSUFF_ENERGY;
        return INSM_MISS;
    }

    const double energy1 = _mm_cvtsd_f64(_mm_max_sd(v_zero_d, v_remain));
    const double dist1   = _mm_cvtsd_f64(_mm_add_sd(v_dist, v_dx));

    const __m128 v_zero_f = _mm_setzero_ps();
    const __m128 v_inv32f = _mm_set_ss(0x1p-32f);
    const __m128 v_abs_f  = _mm_castsi128_ps(_mm_set_epi32(0, 0, 0, 0x7fffffff));
    const __m128 v_scale  = _mm_mul_ss(_mm_mul_ss(_mm_cvtsi64_ss(v_zero_f, (int64_t)(uint64_t)rot_spd), v_inv32f),
                                       _mm_set_ss(20.0f));
    const __m128 v_tf     = _mm_mul_ss(_mm_cvtsi64_ss(v_zero_f, (int64_t)(uint64_t)tgt_ori), v_inv32f);
    const __m128 v_af     = _mm_mul_ss(_mm_cvtsi64_ss(v_zero_f, (int64_t)(uint64_t)ori1), v_inv32f);
    const __m128 v_hgap   = _mm_and_ps(_mm_sub_ss(v_tf, v_af), v_abs_f);
    const __m128 v_arc    = _mm_min_ss(v_hgap, _mm_sub_ss(_mm_set_ss(1.0f), v_hgap));
    const __m128 v_dh     = _mm_mul_ss(_mm_add_ss(v_arc, _mm_set_ss(-0.25f)), v_scale);
    const float  height1  = _mm_cvtss_f32(_mm_min_ss(_mm_max_ss(_mm_add_ss(v_dh, _mm_set_ss(height)), v_zero_f),
                                                     _mm_set_ss(0.75f)));

    if (!insm_f64_finite(dist1) || !insm_f32_finite(height1)) {
        out->rej = INSM_REJ_INVALID_INPUT;
        return INSM_MISS;
    }

    out->flags_mid = flags_mid;
    out->flags1    = flags1;
    out->ori1      = ori1;
    out->height1   = height1;
    out->dist1     = dist1;
    out->energy1   = energy1;
    out->es        = es;
    return is_pickup ? INSM_PICKUP_HIT : INSM_DROP_HIT;
}

static inline __attribute__((always_inline)) void fa_ins_motion_commit(
    uint8_t *e, uint8_t *es_ptr, const FaInsMotionPred *m) {
    if (m->leg == 0U) {
        insm_st_u16(e + 0x1c4U, m->flags_mid);
        insm_st_u8(e + 0x1b9U, 0U);
        insm_st_u64(e + 0x1bcU, UINT64_C(0x00000000ffffffff));
    }
    insm_st_u16(e + 0x1c4U, m->flags1);
    insm_st_f64(es_ptr + 0x20U, m->energy1);
    insm_st_f64(e + 0x250U, m->dist1);
    insm_st_u32(e + 0x248U, m->ori1);
    insm_st_f32(e + 0x24cU, m->height1);
}

static void insm_record_bad(uint8_t leg, uint8_t unverified_code, uint32_t off,
                            uint64_t orig_u64, uint64_t exp_u64, uint64_t obs_u64,
                            const uint8_t *orig_ent, uint64_t orig_es_bits) {
    if (insm_stats.first_bad.valid) return;
    FaInsMotionMismatch *b = &insm_stats.first_bad;
    b->valid = 1U;
    b->leg = leg;
    b->unverified_code = unverified_code;
    b->first_diff_off = off;
    b->orig_u64 = orig_u64;
    b->exp_u64 = exp_u64;
    b->obs_u64 = obs_u64;
    b->flags = insm_ld_u16(orig_ent + 0x1c4U);
    b->cur_ori = insm_ld_u32(orig_ent + 0x248U);
    uint32_t hand_off = leg ? 0x2b0U : 0x2a0U;
    b->tgt_ori = insm_ld_u32(orig_ent + hand_off + 8U);
    b->rot_spd = insm_ld_u32(orig_ent + 0x240U);
    b->energy_bits = orig_es_bits;
    b->dist_bits = insm_ld_u64(orig_ent + 0x250U);
    b->tgt_dist_bits = insm_ld_u64(orig_ent + hand_off);
    b->pvx_bits = insm_ld_u64(orig_ent + 0x290U);
    b->pvy_bits = insm_ld_u64(orig_ent + 0x298U);
}

static void fa_ins_motion_shadow_once(void *cur, void **iter_ptr, eol_ent_upd_fn upd,
                                      int verdict, const FaInsMotionPred *m) {
    uint8_t *e = (uint8_t *)cur - 0xb8;
    insm_stats.visits++;
    insm_stats.route_sel[m->leg]++;
    if (verdict == INSM_MISS) {
        insm_stats.misses[m->leg]++;
        if (m->rej < INSM_REJ_COUNT) insm_stats.rej[m->leg][m->rej]++;
        if (m->widened_cand) insm_stats.pickup_widen_7_32_cands++;
        insm_stats.native_calls++;
        upd(e);
        return;
    }

    insm_stats.hits[m->leg]++;
    if (m->leg == 1U) insm_stats.pickup_sign_hits++;

    uint8_t orig_ent[INSM_ENTITY_SNAP_BYTES];
    uint8_t exp_ent[INSM_ENTITY_SNAP_BYTES];
    uint8_t fake_es[0x28];
    memcpy(orig_ent, e, INSM_ENTITY_SNAP_BYTES);
    memcpy(exp_ent, e, INSM_ENTITY_SNAP_BYTES);
    memset(fake_es, 0, sizeof(fake_es));

    uint8_t *orig_es = m->es;
    uint64_t orig_es_vt = insm_ld_u64(orig_es);
    uint8_t  orig_es_type = insm_ld_u8(orig_es + 0x10U);
    uint64_t orig_es_bits = insm_ld_u64(orig_es + 0x20U);
    void *orig_next = *iter_ptr;
    void *orig_prev = *((void *const *)cur + 1);

    fa_ins_motion_commit(exp_ent, fake_es, m);
    uint64_t exp_es_bits = insm_ld_u64(fake_es + 0x20U);

    insm_stats.native_calls++;
    upd(e);

    if (*iter_ptr != orig_next) {
        insm_stats.unverified[m->leg]++;
        insm_record_bad(m->leg, 1U, 0xFFFFU, (uintptr_t)orig_next, (uintptr_t)orig_next,
                        (uintptr_t)*iter_ptr, orig_ent, orig_es_bits);
        return;
    }
    if (!orig_prev || *(void *const *)orig_prev != cur) {
        insm_stats.unverified[m->leg]++;
        insm_record_bad(m->leg, 2U, 0xFFFFU, (uintptr_t)cur, (uintptr_t)cur,
                        orig_prev ? (uintptr_t)*(void *const *)orig_prev : 0U, orig_ent, orig_es_bits);
        return;
    }
    if (insm_ld_u64(e) != insm_ld_u64(orig_ent)) {
        insm_stats.unverified[m->leg]++;
        insm_record_bad(m->leg, 3U, 0U, insm_ld_u64(orig_ent), insm_ld_u64(orig_ent),
                        insm_ld_u64(e), orig_ent, orig_es_bits);
        return;
    }
    if ((uint8_t *)insm_ld_ptr(e + 0x258U) != orig_es) {
        insm_stats.unverified[m->leg]++;
        insm_record_bad(m->leg, 4U, 0x258U, (uintptr_t)orig_es, (uintptr_t)orig_es,
                        insm_ld_ptr(e + 0x258U), orig_ent, orig_es_bits);
        return;
    }

    if (memcmp(e, exp_ent, INSM_ENTITY_SNAP_BYTES) != 0) {
        insm_stats.mismatches[m->leg]++;
        uint32_t off = 0U;
        for (; off < INSM_ENTITY_SNAP_BYTES; off++) {
            if (e[off] != exp_ent[off]) break;
        }
        uint32_t align_off = (off + 8U <= INSM_ENTITY_SNAP_BYTES) ? off : (INSM_ENTITY_SNAP_BYTES - 8U);
        insm_record_bad(m->leg, 0U, off,
                        insm_ld_u64(orig_ent + align_off),
                        insm_ld_u64(exp_ent + align_off),
                        insm_ld_u64(e + align_off),
                        orig_ent, orig_es_bits);
        return;
    }
    uint64_t obs_es_vt = insm_ld_u64(orig_es);
    uint8_t  obs_es_type = insm_ld_u8(orig_es + 0x10U);
    uint64_t obs_es_bits = insm_ld_u64(orig_es + 0x20U);
    if (obs_es_vt != orig_es_vt || obs_es_type != orig_es_type || obs_es_bits != exp_es_bits) {
        insm_stats.mismatches[m->leg]++;
        insm_record_bad(m->leg, 0U, 0x10020U, orig_es_bits, exp_es_bits, obs_es_bits,
                        orig_ent, orig_es_bits);
        return;
    }
    insm_stats.verified[m->leg]++;
}

static void fa_ins_motion_atfork_child(void) {
    memset(&insm_stats, 0, sizeof(insm_stats));
}

static void fa_ins_motion_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    int n = snprintf(buf, cap,
        "[FA INS_MOTION] req=%d on=%d reason=%u bid=%u vc=%u vd=%u vp=%u err=%u perr=%u "
        "visits=%llu native=%llu "
        "drop(sel=%llu,hit=%llu,miss=%llu,ver=%llu,unv=%llu,mm=%llu) "
        "pick(sel=%llu,hit=%llu,miss=%llu,ver=%llu,unv=%llu,mm=%llu,sign=%llu,w7_32=%llu) "
        "drop_rej(dis=%llu,flg=%llu,nd=%llu,src=%llu,low=%llu,fa=%llu,inv=%llu,ie=%llu,fp=%llu) "
        "pick_rej(dis=%llu,flg=%llu,nd=%llu,np=%llu,cb=%llu,scn=%llu,geo=%llu,sq=%llu,src=%llu,low=%llu,fa=%llu,inv=%llu,ie=%llu,fp=%llu)\n",
        cfg_ins_motion, ins_motion_active, (unsigned)ins_motion_inactive_reason,
        (unsigned)fa_ins_motion.build_id_ok, (unsigned)fa_ins_motion.valid_common,
        (unsigned)fa_ins_motion.valid_drop, (unsigned)fa_ins_motion.valid_pickup,
        (unsigned)fa_ins_motion.fail_step, (unsigned)fa_ins_motion.pickup_fail_step,
        (unsigned long long)insm_stats.visits,
        (unsigned long long)insm_stats.native_calls,
        (unsigned long long)insm_stats.route_sel[0], (unsigned long long)insm_stats.hits[0],
        (unsigned long long)insm_stats.misses[0], (unsigned long long)insm_stats.verified[0],
        (unsigned long long)insm_stats.unverified[0], (unsigned long long)insm_stats.mismatches[0],
        (unsigned long long)insm_stats.route_sel[1], (unsigned long long)insm_stats.hits[1],
        (unsigned long long)insm_stats.misses[1], (unsigned long long)insm_stats.verified[1],
        (unsigned long long)insm_stats.unverified[1], (unsigned long long)insm_stats.mismatches[1],
        (unsigned long long)insm_stats.pickup_sign_hits,
        (unsigned long long)insm_stats.pickup_widen_7_32_cands,
        (unsigned long long)insm_stats.rej[0][INSM_REJ_LEG_DISABLED],
        (unsigned long long)insm_stats.rej[0][INSM_REJ_ENTRY_FLAGS],
        (unsigned long long)insm_stats.rej[0][INSM_REJ_NO_DROP],
        (unsigned long long)insm_stats.rej[0][INSM_REJ_SOURCE],
        (unsigned long long)insm_stats.rej[0][INSM_REJ_LOW_POWER],
        (unsigned long long)insm_stats.rej[0][INSM_REJ_FINAL_APPROACH],
        (unsigned long long)insm_stats.rej[0][INSM_REJ_INVALID_INPUT],
        (unsigned long long)insm_stats.rej[0][INSM_REJ_INSUFF_ENERGY],
        (unsigned long long)insm_stats.rej[0][INSM_REJ_FP_ENV],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_LEG_DISABLED],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_ENTRY_FLAGS],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_NO_DROP],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_NO_PICKUP],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_CB_SPECIAL],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_SCAN_MODE],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_UNSUP_GEOM],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_NEAR_SQUARE],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_SOURCE],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_LOW_POWER],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_FINAL_APPROACH],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_INVALID_INPUT],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_INSUFF_ENERGY],
        (unsigned long long)insm_stats.rej[1][INSM_REJ_FP_ENV]);
    if (insm_stats.first_bad.valid && n > 0 && (size_t)n < cap) {
        const FaInsMotionMismatch *b = &insm_stats.first_bad;
        snprintf(buf + n, cap - (size_t)n,
            "[FA INS_MOTION BAD] leg=%u unv=%u off=0x%x orig=0x%016llx exp=0x%016llx obs=0x%016llx "
            "flg=0x%x ori=0x%x tgt=0x%x rspd=0x%x e=0x%016llx d=0x%016llx td=0x%016llx pvx=0x%016llx pvy=0x%016llx\n",
            (unsigned)b->leg, (unsigned)b->unverified_code, b->first_diff_off,
            (unsigned long long)b->orig_u64, (unsigned long long)b->exp_u64, (unsigned long long)b->obs_u64,
            (unsigned)b->flags, b->cur_ori, b->tgt_ori, b->rot_spd,
            (unsigned long long)b->energy_bits, (unsigned long long)b->dist_bits,
            (unsigned long long)b->tgt_dist_bits, (unsigned long long)b->pvx_bits,
            (unsigned long long)b->pvy_bits);
    }
}

#if defined(__clang__)
#pragma STDC FP_CONTRACT DEFAULT
#elif defined(__GNUC__)
#pragma GCC pop_options
#endif
