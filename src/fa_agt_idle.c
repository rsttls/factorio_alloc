// ============================================================================
// Agricultural tower idle searches (FA_AGT_IDLE)
//
// Modes:
//   0 = off (default, never enabled by FA_ALL_OPT or FA_RELAXED)
//   1 = live proof (preheader patch only, consumes proven blocked prefix)
//   2 = shadow (predict prefix once, verify against native calls & outcomes)
//   3 = census (measure update/search/predicate costs, prefixes, stop reasons)
//   4 = identity control (same preheader stub returning k=0, no census hooks)
//
// Scalar x86-64 portable. Zero heap allocations or logging on hot paths.
// ============================================================================

#if defined(__x86_64__)
#include <stddef.h>

#define FA_AGT_MAX_N          256U
#define FA_AGT_MAX_CELLS      9U
#define FA_AGT_MAX_CONNS      4U
#define FA_AGT_HIST_BUCKETS   7U
#define FA_AGT_UNK_VPTR_CAP   8U
#define FA_AGT_TICK_CAP       2048U
#define FA_AGT_TOP_TICKS      16U

enum {
    FA_AGT_STOP_NONE          = 0,
    FA_AGT_STOP_BAD_INPUT     = 1,
    FA_AGT_STOP_TILES_ONLY    = 2,
    FA_AGT_STOP_BAD_RADIUS    = 3,
    FA_AGT_STOP_ARITH_OVF     = 4,
    FA_AGT_STOP_MISSING_CHUNK = 5,
    FA_AGT_STOP_CELL_CAP      = 6,
    FA_AGT_STOP_CONN_CAP      = 7,
    FA_AGT_STOP_UNKNOWN_VPTR  = 8,
    FA_AGT_STOP_ROT_OR_DEGEN  = 9,
    FA_AGT_STOP_BAD_CMASK     = 10,
    FA_AGT_STOP_CLEAR_BOX     = 11,
    FA_AGT_STOP_FULL_PREFIX   = 12,
    FA_AGT_STOP_COUNT         = 13
};

static const char *const fa_agt_stop_names[FA_AGT_STOP_COUNT] = {
    "none", "bad_input", "tiles_only", "bad_radius", "arith_ovf",
    "missing_chunk", "cell_cap", "conn_cap", "unknown_vptr",
    "rot_or_degen", "bad_cmask", "clear_box", "full_prefix"
};

typedef struct {
    uint64_t k;
    uint64_t last_center;
} FaAgtProbeRet;

typedef struct {
    uint64_t cells_checked;
    uint64_t conns_checked;
    uint8_t  stop_reason;
    uintptr_t stop_vptr;
    uintptr_t blockers[FA_AGT_MAX_N];
    uint64_t  centers[FA_AGT_MAX_N];
} FaAgtProbeDiag;

// ============================================================================
// Pure helpers (shared by live, shadow, census, and unit tests)
// ============================================================================

static inline uint64_t fa_agt_rdtsc(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static inline int32_t fa_agt_floor_div_pow2(int32_t v, int shift) {
    // Arithmetic right shift of signed int32 is floor division for powers of 2.
    return (int32_t)(v >> shift);
}

static inline int fa_agt_decode_radius_i32(uint64_t bits, int32_t *out_r) {
    if (!out_r) return 0;
    if ((bits >> 63) != 0ULL) return 0; // reject negative and -0.0
    uint32_t exp = (uint32_t)((bits >> 52) & 0x7ffULL);
    if (exp == 0U || exp == 0x7ffU) return 0; // reject zero, subnormal, Inf, NaN
    int e_scaled = ((int)exp - 1023) + 8; // multiply by 256.0
    if (e_scaled < 0 || e_scaled > 30) return 0; // result must be in [1, 2^31-1]
    uint64_t sig = (1ULL << 52) | (bits & ((1ULL << 52) - 1ULL));
    uint64_t val = sig >> (52 - e_scaled);
    if (val == 0ULL || val > 0x7fffffffULL) return 0;
    *out_r = (int32_t)val;
    return 1;
}

static inline int fa_agt_mask_matches(const uint8_t *xm, const uint8_t *ym) {
    uint8_t xf = xm[0x20], yf = ym[0x20];
    if (((xf | yf) & 0xf0U) != 0U) return -1; // unknown flag bits -> fail closed
    uint64_t x0, x1, x2, x3, y0, y1, y2, y3;
    memcpy(&x0, xm + 0x00, 8); memcpy(&y0, ym + 0x00, 8);
    memcpy(&x1, xm + 0x08, 8); memcpy(&y1, ym + 0x08, 8);
    memcpy(&x2, xm + 0x10, 8); memcpy(&y2, ym + 0x10, 8);
    memcpy(&x3, xm + 0x18, 8); memcpy(&y3, ym + 0x18, 8);
    uint64_t shared = (x0 & y0) | (x1 & y1) | (x2 & y2) | (x3 & y3);
    if (shared == 0ULL) return 0;
    int same = (x0 == y0) && (x1 == y1) && (x2 == y2) && (x3 == y3);
    if (same && (((xf | yf) & 1U) == 0U)) return 0;
    if ((xf & 4U) != 0U && (yf & 8U) == 0U) return 0;
    if ((yf & 4U) != 0U && (xf & 8U) == 0U) return 0;
    return 1;
}

static FaAgtProbeRet fa_agt_probe_pure(
    const uint8_t *E,
    const uint8_t *T,
    uint64_t N64,
    uint32_t start32,
    const FaAgtIdleInfo *info,
    FaAgtProbeDiag *diag)
{
    FaAgtProbeRet ret = { 0ULL, 0ULL };
    if (diag) {
        diag->cells_checked = 0ULL;
        diag->conns_checked = 0ULL;
        diag->stop_reason   = FA_AGT_STOP_BAD_INPUT;
        diag->stop_vptr     = 0U;
    }
    if (!E || !T || !info) return ret;
    if (T[0] != 0U) return ret; // Plant == 0
    if (N64 == 0ULL || N64 > FA_AGT_MAX_N || start32 >= (uint32_t)N64) return ret;

    const uint8_t *P = NULL, *S = NULL;
    memcpy(&P, E + 0x48, 8);
    memcpy(&S, E + 0x70, 8);
    if (!P || !S) return ret;

    uintptr_t off_beg = 0, off_end = 0;
    memcpy(&off_beg, P + 0xe50, 8);
    memcpy(&off_end, P + 0xe58, 8);
    if (!off_beg || off_end <= off_beg || (off_end - off_beg) != N64 * 8ULL) return ret;
    const uint8_t *offsets = (const uint8_t *)off_beg;

    uint64_t rad_bits = 0;
    int32_t r = 0;
    memcpy(&rad_bits, P + 0xe48, 8);
    if (!fa_agt_decode_radius_i32(rad_bits, &r)) {
        if (diag) diag->stop_reason = FA_AGT_STOP_BAD_RADIUS;
        return ret;
    }

    // Read PrototypeList<EntityPrototype>::indexToPrototype
    uintptr_t pv_beg = 0, pv_end = 0;
    memcpy(&pv_beg, (const void *)info->ent_proto_vec, 8);
    memcpy(&pv_end, (const void *)(info->ent_proto_vec + 8U), 8);
    if (!pv_beg || pv_end <= pv_beg || ((pv_end - pv_beg) & 7U) != 0U) return ret;
    uint16_t seed_id = 0;
    memcpy(&seed_id, T + 0x58, 2);
    size_t pcount = (size_t)((pv_end - pv_beg) >> 3);
    if ((size_t)seed_id >= pcount) return ret;
    const uint8_t *Q = NULL;
    memcpy(&Q, (const void *)(pv_beg + (size_t)seed_id * 8U), 8);
    if (!Q) return ret;
    const uint8_t *qmask = Q + 0x2f0;
    if ((qmask[0x20] & 4U) != 0U) {
        if (diag) diag->stop_reason = FA_AGT_STOP_TILES_ONLY;
        return ret;
    }
    if ((qmask[0x20] & 0xf0U) != 0U) {
        if (diag) diag->stop_reason = FA_AGT_STOP_BAD_CMASK;
        return ret;
    }

    // Read CollisionMaskIndex::indexToCollisionMask (40B stride)
    uintptr_t cv_beg = 0, cv_end = 0;
    memcpy(&cv_beg, (const void *)info->cmask_vec, 8);
    memcpy(&cv_end, (const void *)(info->cmask_vec + 8U), 8);
    if (!cv_beg || cv_end <= cv_beg || ((cv_end - cv_beg) % 40U) != 0U) {
        if (diag) diag->stop_reason = FA_AGT_STOP_BAD_CMASK;
        return ret;
    }
    size_t ccount = (size_t)((cv_end - cv_beg) / 40U);

    // Surface InfiniteRectangle<Chunk *> bounds
    uintptr_t s_base = 0;
    int32_t s_xmin = 0, s_xmax = 0;
    memcpy(&s_base, S + 0x18, 8);
    memcpy(&s_xmin, S + 0x20, 4);
    memcpy(&s_xmax, S + 0x24, 4);
    if (!s_base || s_xmin >= s_xmax) {
        if (diag) diag->stop_reason = FA_AGT_STOP_MISSING_CHUNK;
        return ret;
    }

    int32_t ex = 0, ey = 0;
    memcpy(&ex, E + 0x50, 4);
    memcpy(&ey, E + 0x54, 4);

    int32_t last_cx = 0, last_cy = 0;
    const uint8_t *last_chunk = NULL;
    int has_last_chunk = 0;
    uint32_t N = (uint32_t)N64;
    uint64_t k = 0ULL;
    uint64_t last_center = 0ULL;
    uint8_t stop_reason = FA_AGT_STOP_FULL_PREFIX;

    while (k < N64) {
        uint32_t j = start32 + (uint32_t)k;
        if (j >= N) j -= N;
        int32_t ox = 0, oy = 0;
        memcpy(&ox, offsets + (size_t)j * 8U, 4);
        memcpy(&oy, offsets + (size_t)j * 8U + 4U, 4);

        int64_t cx64 = (int64_t)ex + (int64_t)ox;
        int64_t cy64 = (int64_t)ey + (int64_t)oy;
        int64_t l64 = cx64 - (int64_t)r;
        int64_t t64 = cy64 - (int64_t)r;
        int64_t r64 = cx64 + (int64_t)r;
        int64_t b64 = cy64 + (int64_t)r;
        if (cx64 < INT32_MIN || cx64 > INT32_MAX || cy64 < INT32_MIN || cy64 > INT32_MAX ||
            l64 < INT32_MIN || r64 > INT32_MAX || t64 < INT32_MIN || b64 > INT32_MAX) {
            stop_reason = FA_AGT_STOP_ARITH_OVF;
            break;
        }
        int32_t bl = (int32_t)l64, bt = (int32_t)t64, br = (int32_t)r64, bb = (int32_t)b64;
        int32_t u0 = fa_agt_floor_div_pow2(bl, 9);
        int32_t u1 = fa_agt_floor_div_pow2(br, 9);
        int32_t v0 = fa_agt_floor_div_pow2(bt, 9);
        int32_t v1 = fa_agt_floor_div_pow2(bb, 9);

        uint32_t cells = 0U, conns = 0U;
        uintptr_t found_blocker = 0U;
        uint8_t cand_stop = FA_AGT_STOP_CLEAR_BOX;

        for (int32_t u = u0; u <= u1 && !found_blocker && cand_stop == FA_AGT_STOP_CLEAR_BOX; u++) {
            int32_t cx = fa_agt_floor_div_pow2(u, 4);
            for (int32_t v = v0; v <= v1 && !found_blocker && cand_stop == FA_AGT_STOP_CLEAR_BOX; v++) {
                if (cells >= FA_AGT_MAX_CELLS) { cand_stop = FA_AGT_STOP_CELL_CAP; break; }
                cells++;
                int32_t cy = fa_agt_floor_div_pow2(v, 4);
                const uint8_t *chunk = NULL;
                if (has_last_chunk && cx == last_cx && cy == last_cy) {
                    chunk = last_chunk;
                } else {
                    if (cx < s_xmin || cx >= s_xmax) { cand_stop = FA_AGT_STOP_MISSING_CHUNK; break; }
                    uintptr_t row_addr = s_base + (uintptr_t)((int64_t)cx - (int64_t)s_xmin) * 16U;
                    int32_t ymin = 0, ymax = 0;
                    uintptr_t row_data = 0;
                    memcpy(&row_data, (const void *)row_addr, 8);
                    memcpy(&ymin, (const void *)(row_addr + 8U), 4);
                    memcpy(&ymax, (const void *)(row_addr + 12U), 4);
                    if (!row_data || cy < ymin || cy >= ymax) { cand_stop = FA_AGT_STOP_MISSING_CHUNK; break; }
                    memcpy(&chunk, (const void *)(row_data + (uintptr_t)((int64_t)cy - (int64_t)ymin) * 8U), 8);
                    if (!chunk) { cand_stop = FA_AGT_STOP_MISSING_CHUNK; break; }
                    last_cx = cx; last_cy = cy; last_chunk = chunk; has_last_chunk = 1;
                }

                uint32_t lu = (uint32_t)(u & 15);
                uint32_t lv = (uint32_t)(v & 15);
                const uint8_t *conn = NULL;
                memcpy(&conn, chunk + 0xc20U + (size_t)lu * 128U + (size_t)lv * 8U, 8);
                while (conn) {
                    if (conns >= FA_AGT_MAX_CONNS) { cand_stop = FA_AGT_STOP_CONN_CAP; break; }
                    conns++;
                    const uint8_t *A = NULL;
                    memcpy(&A, conn + 0x20U, 8);
                    if (!A) { cand_stop = FA_AGT_STOP_UNKNOWN_VPTR; break; }
                    uintptr_t vptr = 0;
                    memcpy(&vptr, A, 8);
                    if (vptr != info->vptr_plant && vptr != info->vptr_tree) {
                        cand_stop = FA_AGT_STOP_UNKNOWN_VPTR;
                        if (diag) diag->stop_vptr = vptr;
                        break;
                    }
                    uint16_t ori = 0, cidx = 0;
                    memcpy(&ori,  A + 0x68U, 2);
                    memcpy(&cidx, A + 0x6cU, 2);
                    int32_t al = 0, at = 0, ar = 0, ab = 0;
                    memcpy(&al, A + 0x58U, 4);
                    memcpy(&at, A + 0x5cU, 4);
                    memcpy(&ar, A + 0x60U, 4);
                    memcpy(&ab, A + 0x64U, 4);
                    if (ori != 0U || al >= ar || at >= ab) {
                        cand_stop = FA_AGT_STOP_ROT_OR_DEGEN;
                        break;
                    }
                    if ((size_t)cidx >= ccount) {
                        cand_stop = FA_AGT_STOP_BAD_CMASK;
                        break;
                    }
                    const uint8_t *amask = (const uint8_t *)(cv_beg + (size_t)cidx * 40U);
                    int mm = fa_agt_mask_matches(amask, qmask);
                    if (mm < 0) {
                        cand_stop = FA_AGT_STOP_BAD_CMASK;
                        break;
                    }
                    if (mm > 0 && al <= br && ar >= bl && at <= bb && ab >= bt) {
                        found_blocker = (uintptr_t)A;
                        break;
                    }
                    memcpy(&conn, conn + 0x08U, 8); // nextOnTile
                }
            }
        }
        if (diag) {
            diag->cells_checked += (uint64_t)cells;
            diag->conns_checked += (uint64_t)conns;
        }
        if (!found_blocker) {
            stop_reason = cand_stop;
            break;
        }
        last_center = (uint64_t)(uint32_t)(int32_t)cx64 | ((uint64_t)(uint32_t)(int32_t)cy64 << 32);
        if (diag && k < FA_AGT_MAX_N) {
            diag->blockers[k] = found_blocker;
            diag->centers[k]  = last_center;
        }
        k++;
    }

    if (diag) diag->stop_reason = stop_reason;
    ret.k = k;
    ret.last_center = last_center;
    return ret;
}

// ============================================================================
// Live & Identity Helpers
// ============================================================================

static FaAgtProbeRet fa_agt_live_helper(const uint8_t *E, const uint8_t *T, uint64_t N64, uint32_t start32) {
    return fa_agt_probe_pure(E, T, N64, start32, &fa_agt_idle, NULL);
}

static FaAgtProbeRet fa_agt_identity_helper(const uint8_t *E, const uint8_t *T, uint64_t N64, uint32_t start32) {
    (void)E; (void)T; (void)N64; (void)start32;
    FaAgtProbeRet r = { 0ULL, 0ULL };
    return r;
}

// ============================================================================
// Diagnostics state (modes 2 & 3 only)
// ============================================================================

typedef struct {
    uint64_t map_tick;
    uint64_t visits;
    uint64_t searches;
    uint64_t cand_calls;
    uint64_t cycles;
} FaAgtTickRow;

typedef struct {
    uint64_t visits;
    uint64_t upd_cycles;
    uint64_t phase_misses;
    uint64_t existing_task[3];
    uint64_t phase_calls;
    uint64_t phase_cycles;
    uint64_t done_calls;
    uint64_t done_cycles;
    uint64_t seeds_entered;
    uint64_t sum_N;
    uint64_t sum_k;
    uint64_t full_prefix;
    uint64_t hist[FA_AGT_HIST_BUCKETS];
    uint64_t stop_counts[FA_AGT_STOP_COUNT];
    uintptr_t unk_vptr[FA_AGT_UNK_VPTR_CAP];
    uint64_t  unk_cnt[FA_AGT_UNK_VPTR_CAP];
    uint64_t cells_checked;
    uint64_t conns_checked;
    uint64_t probe_cycles;
    uint64_t cand_calls;
    uint64_t cand_cycles;
    uint64_t first_coll_calls;
    uint64_t first_coll_hits;
    uint64_t first_coll_cycles;
    uint64_t later_stage_fails;
    uint64_t plant_successes;
    uint64_t seed_exhausts;
    // Per-tick attribution (relative to first observed tick)
    uint8_t  have_base_tick;
    uint64_t base_tick;
    uint64_t last_tick;
    FaAgtTickRow ticks[FA_AGT_TICK_CAP];
    // Shadow verification
    uint64_t shadow_seeds;
    uint64_t shadow_pred_visits;
    uint64_t shadow_verified_rej;
    uint64_t shadow_verified_cont;
    uint64_t shadow_verified_exh;
    uint64_t shadow_mismatches;
    uint32_t shadow_first_err_code;
    uint64_t shadow_first_err_idx;
    uint64_t shadow_first_err_k;
    uint64_t shadow_first_err_got;
    uint64_t shadow_first_err_exp;
} FaAgtStats;

static FaAgtStats fa_agt_stats;

static _Thread_local int       agt_tls_in_try = 0;
static _Thread_local int       agt_tls_in_cand = 0;
static _Thread_local uint64_t  agt_tls_cur_tick = 0ULL;
static _Thread_local uintptr_t agt_tls_last_coll_ret = 0U;
static _Thread_local int       agt_tls_sh_active = 0;
static _Thread_local const uint8_t *agt_tls_sh_E = NULL;
static _Thread_local const uint8_t *agt_tls_sh_T = NULL;
static _Thread_local uint32_t  agt_tls_sh_N = 0U;
static _Thread_local uint32_t  agt_tls_sh_start = 0U;
static _Thread_local uint32_t  agt_tls_sh_k = 0U;
static _Thread_local uint32_t  agt_tls_sh_idx = 0U;
static _Thread_local uint16_t  agt_tls_sh_seed_id = 0U;
static _Thread_local uint64_t  agt_tls_sh_last_center = 0ULL;
static _Thread_local uint32_t  agt_tls_sh_rng0 = 0U, agt_tls_sh_rng1 = 0U, agt_tls_sh_rng2 = 0U;
static _Thread_local uint64_t  agt_tls_sh_t48 = 0ULL, agt_tls_sh_t50 = 0ULL;
static _Thread_local FaAgtProbeDiag agt_tls_sh_diag;

static inline void agt_hist_add(uint64_t k) {
    size_t b = 0;
    if (k == 0ULL) b = 0;
    else if (k == 1ULL) b = 1;
    else if (k <= 3ULL) b = 2;
    else if (k <= 7ULL) b = 3;
    else if (k <= 15ULL) b = 4;
    else if (k <= 31ULL) b = 5;
    else b = 6;
    fa_agt_stats.hist[b]++;
}

static inline void agt_unk_add(uintptr_t vptr) {
    if (!vptr) return;
    for (size_t i = 0; i < FA_AGT_UNK_VPTR_CAP; i++) {
        if (fa_agt_stats.unk_vptr[i] == vptr) { fa_agt_stats.unk_cnt[i]++; return; }
        if (fa_agt_stats.unk_vptr[i] == 0U) {
            fa_agt_stats.unk_vptr[i] = vptr;
            fa_agt_stats.unk_cnt[i] = 1ULL;
            return;
        }
    }
}

static inline void agt_shadow_err(uint32_t code, uint64_t idx, uint64_t k, uint64_t got, uint64_t exp) {
    fa_agt_stats.shadow_mismatches++;
    if (!fa_agt_stats.shadow_first_err_code) {
        fa_agt_stats.shadow_first_err_code = code;
        fa_agt_stats.shadow_first_err_idx  = idx;
        fa_agt_stats.shadow_first_err_k    = k;
        fa_agt_stats.shadow_first_err_got  = got;
        fa_agt_stats.shadow_first_err_exp  = exp;
    }
    agt_tls_sh_active = 0;
}

static FaAgtProbeRet fa_agt_census_helper(const uint8_t *E, const uint8_t *T, uint64_t N64, uint32_t start32) {
    FaAgtProbeRet z = { 0ULL, 0ULL };
    if (!E || !T) return z;
    FaAgtProbeDiag d;
    uint64_t t0 = fa_agt_rdtsc();
    FaAgtProbeRet r = fa_agt_probe_pure(E, T, N64, start32, &fa_agt_idle, &d);
    uint64_t t1 = fa_agt_rdtsc();
    fa_agt_stats.seeds_entered++;
    fa_agt_stats.sum_N += N64;
    fa_agt_stats.sum_k += r.k;
    if (r.k == N64 && N64 > 0ULL) fa_agt_stats.full_prefix++;
    agt_hist_add(r.k);
    if (d.stop_reason < FA_AGT_STOP_COUNT) fa_agt_stats.stop_counts[d.stop_reason]++;
    if (d.stop_reason == FA_AGT_STOP_UNKNOWN_VPTR) agt_unk_add(d.stop_vptr);
    fa_agt_stats.cells_checked += d.cells_checked;
    fa_agt_stats.conns_checked += d.conns_checked;
    fa_agt_stats.probe_cycles  += (t1 - t0);
    return z; // never skip in census
}

static FaAgtProbeRet fa_agt_shadow_helper(const uint8_t *E, const uint8_t *T, uint64_t N64, uint32_t start32) {
    FaAgtProbeRet z = { 0ULL, 0ULL };
    if (!E || !T) return z;
    FaAgtProbeRet r = fa_agt_probe_pure(E, T, N64, start32, &fa_agt_idle, &agt_tls_sh_diag);
    fa_agt_stats.shadow_seeds++;
    fa_agt_stats.seeds_entered++;
    fa_agt_stats.sum_N += N64;
    fa_agt_stats.sum_k += r.k;
    if (r.k == N64 && N64 > 0ULL) fa_agt_stats.full_prefix++;
    agt_hist_add(r.k);
    if (agt_tls_sh_diag.stop_reason < FA_AGT_STOP_COUNT)
        fa_agt_stats.stop_counts[agt_tls_sh_diag.stop_reason]++;
    if (agt_tls_sh_diag.stop_reason == FA_AGT_STOP_UNKNOWN_VPTR)
        agt_unk_add(agt_tls_sh_diag.stop_vptr);
    if (r.k > 0ULL) {
        agt_tls_sh_active = 1;
        agt_tls_sh_E = E;
        agt_tls_sh_T = T;
        agt_tls_sh_N = (uint32_t)N64;
        agt_tls_sh_start = start32;
        agt_tls_sh_k = (uint32_t)r.k;
        agt_tls_sh_idx = 0U;
        agt_tls_sh_last_center = r.last_center;
        memcpy(&agt_tls_sh_seed_id, T + 0x58, 2);
        agt_tls_sh_t48 = 0ULL;
        agt_tls_sh_t50 = 0ULL;
    } else {
        agt_tls_sh_active = 0;
    }
    return z; // never skip in shadow
}

typedef void (*FaAgtUpdFn)(void *);
typedef void (*FaAgtTryFn)(void *);
typedef uint8_t (*FaAgtCanFn)(const void *, const void *);
typedef void *(*FaAgtSurfCollFn)(const void *, const void *, const void *, const void *, const void *);
typedef void (*FaAgtDtorFn)(void *);

static FaAgtUpdFn      agt_orig_upd = NULL;
static FaAgtTryFn      agt_orig_try = NULL;
static FaAgtCanFn      agt_orig_can = NULL;
static FaAgtSurfCollFn agt_orig_surf_coll = NULL;
static FaAgtDtorFn     agt_orig_dtor = NULL;

static void fa_agt_upd_wrap(void *self) {
    const uint8_t *E = (const uint8_t *)self;
    const uint8_t *map = NULL;
    memcpy(&map, E + 0x78, 8);
    uint64_t tick = 0ULL;
    if (map) memcpy(&tick, map + 0x190, 8);
    if (!fa_agt_stats.have_base_tick && map) {
        fa_agt_stats.have_base_tick = 1U;
        fa_agt_stats.base_tick = tick;
    }
    agt_tls_cur_tick = tick;
    fa_agt_stats.last_tick = tick;
    fa_agt_stats.visits++;
    if (E[0x338] != 0U) {
        uint8_t tk = E[0x2b8];
        if (tk < 3U) fa_agt_stats.existing_task[tk]++;
    } else if (map) {
        uint32_t un = 0;
        memcpy(&un, E + 0xa0, 4);
        if ((((uint32_t)tick ^ un) & 0x3fU) != 0U) fa_agt_stats.phase_misses++;
    }
    uint64_t t0 = fa_agt_rdtsc();
    agt_orig_upd(self);
    uint64_t dt = fa_agt_rdtsc() - t0;
    fa_agt_stats.upd_cycles += dt;
    if (fa_agt_stats.have_base_tick && tick >= fa_agt_stats.base_tick) {
        uint64_t rel = tick - fa_agt_stats.base_tick;
        if (rel < FA_AGT_TICK_CAP) {
            fa_agt_stats.ticks[rel].map_tick = tick;
            fa_agt_stats.ticks[rel].visits++;
            fa_agt_stats.ticks[rel].cycles += dt;
        }
    }
}

static void fa_agt_phase_try_wrap(void *self) {
    agt_tls_in_try++;
    fa_agt_stats.phase_calls++;
    uint64_t t0 = fa_agt_rdtsc();
    agt_orig_try(self);
    fa_agt_stats.phase_cycles += (fa_agt_rdtsc() - t0);
    if (fa_agt_stats.have_base_tick && agt_tls_cur_tick >= fa_agt_stats.base_tick) {
        uint64_t rel = agt_tls_cur_tick - fa_agt_stats.base_tick;
        if (rel < FA_AGT_TICK_CAP) fa_agt_stats.ticks[rel].searches++;
    }
    agt_tls_in_try--;
}

static void fa_agt_done_try_wrap(void *self) {
    agt_tls_in_try++;
    fa_agt_stats.done_calls++;
    uint64_t t0 = fa_agt_rdtsc();
    agt_orig_try(self);
    fa_agt_stats.done_cycles += (fa_agt_rdtsc() - t0);
    if (fa_agt_stats.have_base_tick && agt_tls_cur_tick >= fa_agt_stats.base_tick) {
        uint64_t rel = agt_tls_cur_tick - fa_agt_stats.base_tick;
        if (rel < FA_AGT_TICK_CAP) fa_agt_stats.ticks[rel].searches++;
    }
    agt_tls_in_try--;
}

static uint8_t fa_agt_census_can_wrap(const void *E, const void *T) {
    if (!agt_tls_in_try) return agt_orig_can(E, T);
    agt_tls_in_cand++;
    agt_tls_last_coll_ret = 0U;
    fa_agt_stats.cand_calls++;
    if (fa_agt_stats.have_base_tick && agt_tls_cur_tick >= fa_agt_stats.base_tick) {
        uint64_t rel = agt_tls_cur_tick - fa_agt_stats.base_tick;
        if (rel < FA_AGT_TICK_CAP) fa_agt_stats.ticks[rel].cand_calls++;
    }
    uint64_t t0 = fa_agt_rdtsc();
    uint8_t res = agt_orig_can(E, T);
    fa_agt_stats.cand_cycles += (fa_agt_rdtsc() - t0);
    if (res) fa_agt_stats.plant_successes++;
    else if (agt_tls_last_coll_ret) fa_agt_stats.first_coll_hits++;
    else fa_agt_stats.later_stage_fails++;
    agt_tls_in_cand--;
    return res;
}

static void *fa_agt_surf_coll_wrap(const void *S, const void *B, const void *M, const void *P1, const void *P2) {
    if (!agt_tls_in_cand) return agt_orig_surf_coll(S, B, M, P1, P2);
    fa_agt_stats.first_coll_calls++;
    uint64_t t0 = fa_agt_rdtsc();
    void *hit = agt_orig_surf_coll(S, B, M, P1, P2);
    fa_agt_stats.first_coll_cycles += (fa_agt_rdtsc() - t0);
    agt_tls_last_coll_ret = (uintptr_t)hit;
    return hit;
}

static uint8_t fa_agt_shadow_can_wrap(const void *E, const void *T, uint32_t raw_r15, uint32_t rem_r13) {
    if (!agt_tls_sh_active) return agt_orig_can(E, T);
    const uint8_t *t = (const uint8_t *)T;
    uint16_t sid = 0;
    uint64_t pos48 = 0, pos50 = 0;
    memcpy(&sid, t + 0x58, 2);
    memcpy(&pos48, t + 0x48, 8);
    memcpy(&pos50, t + 0x50, 8);
    if (E != agt_tls_sh_E || T != agt_tls_sh_T || sid != agt_tls_sh_seed_id) {
        agt_shadow_err(1U, agt_tls_sh_idx, agt_tls_sh_k, (uint64_t)sid, (uint64_t)agt_tls_sh_seed_id);
        return agt_orig_can(E, T);
    }
    uint32_t exp_raw = agt_tls_sh_start + agt_tls_sh_idx;
    uint32_t exp_rem = agt_tls_sh_N - agt_tls_sh_idx;
    if (raw_r15 != exp_raw || rem_r13 != exp_rem) {
        agt_shadow_err(2U, agt_tls_sh_idx, agt_tls_sh_k, ((uint64_t)raw_r15 << 32) | rem_r13, ((uint64_t)exp_raw << 32) | exp_rem);
        return agt_orig_can(E, T);
    }
    if (agt_tls_sh_idx < agt_tls_sh_k) {
        uint64_t exp_c = agt_tls_sh_diag.centers[agt_tls_sh_idx];
        uintptr_t exp_b = agt_tls_sh_diag.blockers[agt_tls_sh_idx];
        if (pos50 != exp_c) {
            agt_shadow_err(3U, agt_tls_sh_idx, agt_tls_sh_k, pos50, exp_c);
            return agt_orig_can(E, T);
        }
        const uint8_t *map = NULL;
        memcpy(&map, (const uint8_t *)E + 0x78, 8);
        if (map) {
            memcpy(&agt_tls_sh_rng0, map + 0x42c, 4);
            memcpy(&agt_tls_sh_rng1, map + 0x430, 4);
            memcpy(&agt_tls_sh_rng2, map + 0x434, 4);
        }
        agt_tls_in_cand++;
        agt_tls_last_coll_ret = 0U;
        fa_agt_stats.shadow_pred_visits++;
        uint8_t res = agt_orig_can(E, T);
        agt_tls_in_cand--;
        if (res != 0U) {
            agt_shadow_err(4U, agt_tls_sh_idx, agt_tls_sh_k, res, 0U);
            return res;
        }
        if (agt_tls_last_coll_ret != exp_b) {
            agt_shadow_err(5U, agt_tls_sh_idx, agt_tls_sh_k, agt_tls_last_coll_ret, exp_b);
            return res;
        }
        if (map) {
            uint32_t r0 = 0, r1 = 0, r2 = 0;
            memcpy(&r0, map + 0x42c, 4);
            memcpy(&r1, map + 0x430, 4);
            memcpy(&r2, map + 0x434, 4);
            if (r0 != agt_tls_sh_rng0 || r1 != agt_tls_sh_rng1 || r2 != agt_tls_sh_rng2) {
                agt_shadow_err(6U, agt_tls_sh_idx, agt_tls_sh_k, r0, agt_tls_sh_rng0);
                return res;
            }
        }
        agt_tls_sh_t48 = pos48;
        agt_tls_sh_t50 = pos50;
        agt_tls_sh_idx++;
        fa_agt_stats.shadow_verified_rej++;
        return res;
    }
    // Continuation at idx == k
    if (agt_tls_sh_idx == agt_tls_sh_k) {
        if (agt_tls_sh_t50 != agt_tls_sh_last_center) {
            agt_shadow_err(7U, agt_tls_sh_idx, agt_tls_sh_k, agt_tls_sh_t50, agt_tls_sh_last_center);
        } else {
            fa_agt_stats.shadow_verified_cont++;
        }
        agt_tls_sh_active = 0;
    }
    return agt_orig_can(E, T);
}

static void fa_agt_shadow_dtor_wrap(void *T) {
    if (agt_tls_sh_active) {
        if (agt_tls_sh_k == agt_tls_sh_N && agt_tls_sh_idx == agt_tls_sh_k &&
            agt_tls_sh_t50 == agt_tls_sh_last_center) {
            fa_agt_stats.shadow_verified_exh++;
        } else {
            agt_shadow_err(8U, agt_tls_sh_idx, agt_tls_sh_k, agt_tls_sh_t50, agt_tls_sh_last_center);
        }
        agt_tls_sh_active = 0;
    }
    agt_orig_dtor(T);
}

// ============================================================================
// x86-64 Code Emitters
// ============================================================================

static inline void agt_emit_u8(uint8_t **p, uint8_t v) { *(*p)++ = v; }
static inline void agt_emit_u32(uint8_t **p, uint32_t v) { memcpy(*p, &v, 4); *p += 4; }
static inline void agt_emit_u64(uint8_t **p, uint64_t v) { memcpy(*p, &v, 8); *p += 8; }

static int agt_emit_rel_jmp(uint8_t **p, uintptr_t target) {
    uintptr_t cur = (uintptr_t)*p;
    int64_t disp = (int64_t)target - (int64_t)(cur + 5U);
    if (disp < INT32_MIN || disp > INT32_MAX) return 0;
    agt_emit_u8(p, 0xe9);
    agt_emit_u32(p, (uint32_t)(int32_t)disp);
    return 1;
}

// Preheader stub at 0x296a5c5 (7 bytes replaced: mov -0x38(%rbp),%rax; mov %eax,%r13d)
static uintptr_t fa_agt_emit_preheader_stub(
    uint8_t *buf, size_t cap,
    uintptr_t helper_fn,
    uintptr_t loop_head,
    uintptr_t exhaust_addr)
{
    if (!buf || cap < 160U || !helper_fn || !loop_head || !exhaust_addr) return 0U;
    uint8_t *p = buf;
    uintptr_t entry = (uintptr_t)p;

    // mov %rdi, %r14
    agt_emit_u8(&p, 0x49); agt_emit_u8(&p, 0x89); agt_emit_u8(&p, 0xfe);
    // mov -0x38(%rbp), %rdx
    agt_emit_u8(&p, 0x48); agt_emit_u8(&p, 0x8b); agt_emit_u8(&p, 0x55); agt_emit_u8(&p, 0xc8);
    // mov %edx, %r13d
    agt_emit_u8(&p, 0x41); agt_emit_u8(&p, 0x89); agt_emit_u8(&p, 0xd5);
    // mov -0x70(%rbp), %rdi
    agt_emit_u8(&p, 0x48); agt_emit_u8(&p, 0x8b); agt_emit_u8(&p, 0x7d); agt_emit_u8(&p, 0x90);
    // lea -0xf8(%rbp), %rsi
    agt_emit_u8(&p, 0x48); agt_emit_u8(&p, 0x8d); agt_emit_u8(&p, 0xb5); agt_emit_u32(&p, 0xffffff08U);
    // mov %r15d, %ecx
    agt_emit_u8(&p, 0x44); agt_emit_u8(&p, 0x89); agt_emit_u8(&p, 0xf9);
    // movabs helper_fn, %rax; call *%rax (safe regardless of distance to .so)
    agt_emit_u8(&p, 0x48); agt_emit_u8(&p, 0xb8); agt_emit_u64(&p, (uint64_t)helper_fn);
    agt_emit_u8(&p, 0xff); agt_emit_u8(&p, 0xd0);

    // test %rax, %rax; jz .resume_loop
    agt_emit_u8(&p, 0x48); agt_emit_u8(&p, 0x85); agt_emit_u8(&p, 0xc0);
    agt_emit_u8(&p, 0x74); uint8_t *jz_zero = p++;
    // mov %r13d, %ecx; cmp %rcx, %rax; ja .resume_loop
    agt_emit_u8(&p, 0x44); agt_emit_u8(&p, 0x89); agt_emit_u8(&p, 0xe9);
    agt_emit_u8(&p, 0x48); agt_emit_u8(&p, 0x39); agt_emit_u8(&p, 0xc8);
    agt_emit_u8(&p, 0x77); uint8_t *ja_oob = p++;

    // Reconstruct T+0x48 with independent 32-bit adds (no X->Y carry)
    // mov %edx, %ecx
    agt_emit_u8(&p, 0x89); agt_emit_u8(&p, 0xd1);
    // mov %rdx, %rsi
    agt_emit_u8(&p, 0x48); agt_emit_u8(&p, 0x89); agt_emit_u8(&p, 0xd6);
    // shr $32, %rsi
    agt_emit_u8(&p, 0x48); agt_emit_u8(&p, 0xc1); agt_emit_u8(&p, 0xee); agt_emit_u8(&p, 0x20);
    // add %ebx, %ecx
    agt_emit_u8(&p, 0x01); agt_emit_u8(&p, 0xd9);
    // add %r12d, %esi
    agt_emit_u8(&p, 0x44); agt_emit_u8(&p, 0x01); agt_emit_u8(&p, 0xe6);
    // shl $32, %rsi
    agt_emit_u8(&p, 0x48); agt_emit_u8(&p, 0xc1); agt_emit_u8(&p, 0xe6); agt_emit_u8(&p, 0x20);
    // or %rsi, %rcx
    agt_emit_u8(&p, 0x48); agt_emit_u8(&p, 0x09); agt_emit_u8(&p, 0xf1);
    // mov %rcx, -0xb0(%rbp)  (T+0x48 first)
    agt_emit_u8(&p, 0x48); agt_emit_u8(&p, 0x89); agt_emit_u8(&p, 0x8d); agt_emit_u32(&p, 0xffffff50U);
    // mov %rdx, -0xa8(%rbp)  (T+0x50 second)
    agt_emit_u8(&p, 0x48); agt_emit_u8(&p, 0x89); agt_emit_u8(&p, 0x95); agt_emit_u32(&p, 0xffffff58U);

    // add %eax, %r15d
    agt_emit_u8(&p, 0x41); agt_emit_u8(&p, 0x01); agt_emit_u8(&p, 0xc7);
    // sub %eax, %r13d
    agt_emit_u8(&p, 0x41); agt_emit_u8(&p, 0x29); agt_emit_u8(&p, 0xc5);
    // mov %r14, %rdi
    agt_emit_u8(&p, 0x4c); agt_emit_u8(&p, 0x89); agt_emit_u8(&p, 0xf7);
    // jnz .to_loop_head
    agt_emit_u8(&p, 0x75); uint8_t *jnz_loop = p++;
    // jmp exhaust_addr
    if (!agt_emit_rel_jmp(&p, exhaust_addr)) return 0U;

    // .resume_loop:
    uint8_t *resume = p;
    *jz_zero = (uint8_t)(resume - (jz_zero + 1));
    *ja_oob  = (uint8_t)(resume - (ja_oob + 1));
    // mov %r14, %rdi
    agt_emit_u8(&p, 0x4c); agt_emit_u8(&p, 0x89); agt_emit_u8(&p, 0xf7);

    // .to_loop_head:
    uint8_t *to_loop = p;
    *jnz_loop = (uint8_t)(to_loop - (jnz_loop + 1));
    if (!agt_emit_rel_jmp(&p, loop_head)) return 0U;
    return entry;
}

static uintptr_t fa_agt_emit_abs_jmp_thunk(uint8_t **pp, uintptr_t target) {
    uintptr_t entry = (uintptr_t)*pp;
    uint8_t *p = *pp;
    agt_emit_u8(&p, 0xff); agt_emit_u8(&p, 0x25); agt_emit_u32(&p, 0U);
    agt_emit_u64(&p, (uint64_t)target);
    *pp = p;
    return entry;
}

static uintptr_t fa_agt_emit_shadow_can_veneer(uint8_t **pp, uintptr_t fn) {
    uintptr_t entry = (uintptr_t)*pp;
    uint8_t *p = *pp;
    // mov %r15d, %edx; mov %r13d, %ecx; jmp *fn
    agt_emit_u8(&p, 0x44); agt_emit_u8(&p, 0x89); agt_emit_u8(&p, 0xfa);
    agt_emit_u8(&p, 0x44); agt_emit_u8(&p, 0x89); agt_emit_u8(&p, 0xe9);
    agt_emit_u8(&p, 0xff); agt_emit_u8(&p, 0x25); agt_emit_u32(&p, 0U);
    agt_emit_u64(&p, (uint64_t)fn);
    *pp = p;
    return entry;
}

static uintptr_t fa_agt_emit_upd_tramp(uint8_t **pp, uintptr_t upd_addr, const uint8_t *orig, size_t steal) {
    uintptr_t entry = (uintptr_t)*pp;
    uint8_t *p = *pp;
    memcpy(p, orig, steal);
    p += steal;
    if (!agt_emit_rel_jmp(&p, upd_addr + steal)) return 0U;
    *pp = p;
    return entry;
}

// ============================================================================
// Patcher with rollback
// ============================================================================

typedef struct {
    uintptr_t addr;
    uint8_t   orig[8];
    uint8_t   len;
} FaAgtPatchRec;

static int fa_agt_apply_patch(FaAgtPatchRec *rec, uintptr_t addr, const uint8_t *bytes, uint8_t len) {
    uintptr_t pg_s = addr & ~(uintptr_t)4095ULL;
    uintptr_t pg_e = (addr + len + 4095ULL) & ~(uintptr_t)4095ULL;
    fa_hook_expect(addr, len, FA_HOOK_PATCH);
    if (!fa_hook_unprotect(addr, (void *)pg_s, pg_e - pg_s, PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
    rec->addr = addr;
    rec->len  = len;
    memcpy(rec->orig, (const void *)addr, len);
    memcpy((void *)addr, bytes, len);
    __builtin___clear_cache((char *)addr, (char *)(addr + len));
    (void)mprotect((void *)pg_s, pg_e - pg_s, PROT_READ | PROT_EXEC);
    return 1;
}

static void fa_agt_rollback_patches(FaAgtPatchRec *recs, size_t n) {
    while (n > 0) {
        n--;
        uintptr_t addr = recs[n].addr;
        uint8_t len = recs[n].len;
        uintptr_t pg_s = addr & ~(uintptr_t)4095ULL;
        uintptr_t pg_e = (addr + len + 4095ULL) & ~(uintptr_t)4095ULL;
        if (mprotect((void *)pg_s, pg_e - pg_s, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
            memcpy((void *)addr, recs[n].orig, len);
            __builtin___clear_cache((char *)addr, (char *)(addr + len));
            (void)mprotect((void *)pg_s, pg_e - pg_s, PROT_READ | PROT_EXEC);
        }
    }
}

static void install_agt_idle_detour(void) {
    if (cfg_agt_idle <= 0) return;
    if (cfg_agt_idle < 1 || cfg_agt_idle > 4) {
        agt_idle_inactive_reason = 1U;
        return;
    }
    if (!fa_agt_idle.valid) {
        agt_idle_inactive_reason = 2U;
        return;
    }
    uint8_t *page = (uint8_t *)fa_tl_alloc_near(fa_agt_idle.pre_addr);
    if (!page) {
        agt_idle_inactive_reason = 3U;
        return;
    }
    uint8_t *p = page;
    uintptr_t helper = 0U;
    if (cfg_agt_idle == 1) helper = (uintptr_t)fa_agt_live_helper;
    else if (cfg_agt_idle == 4) helper = (uintptr_t)fa_agt_identity_helper;
    else if (cfg_agt_idle == 3) helper = (uintptr_t)fa_agt_census_helper;
    else if (cfg_agt_idle == 2) helper = (uintptr_t)fa_agt_shadow_helper;

    uintptr_t pre_stub = fa_agt_emit_preheader_stub(p, 256U, helper,
                                                    fa_agt_idle.loop_head_addr,
                                                    fa_agt_idle.exhaust_addr);
    if (!pre_stub) { agt_idle_inactive_reason = 3U; return; }
    p += 256U;

    FaAgtPatchRec recs[8];
    size_t nrec = 0U;
    uint8_t buf7[7] = { 0xe9, 0, 0, 0, 0, 0x90, 0x90 };
    int64_t pd = (int64_t)pre_stub - (int64_t)(fa_agt_idle.pre_addr + 5U);
    if (pd < INT32_MIN || pd > INT32_MAX) { agt_idle_inactive_reason = 3U; return; }
    int32_t pd32 = (int32_t)pd;
    memcpy(buf7 + 1, &pd32, 4);

    if (cfg_agt_idle == 3) {
        agt_orig_try = (FaAgtTryFn)fa_agt_idle.try_addr;
        agt_orig_can = (FaAgtCanFn)fa_agt_idle.can_addr;
        agt_orig_surf_coll = (FaAgtSurfCollFn)fa_agt_idle.surf_coll_addr;
        uintptr_t upd_tramp = fa_agt_emit_upd_tramp(&p, fa_agt_idle.upd_addr,
                                                    (const uint8_t *)fa_agt_idle.upd_addr,
                                                    fa_agt_idle.upd_steal);
        if (!upd_tramp) { agt_idle_inactive_reason = 3U; return; }
        agt_orig_upd = (FaAgtUpdFn)upd_tramp;
        uintptr_t th_upd  = fa_agt_emit_abs_jmp_thunk(&p, (uintptr_t)fa_agt_upd_wrap);
        uintptr_t th_ptry = fa_agt_emit_abs_jmp_thunk(&p, (uintptr_t)fa_agt_phase_try_wrap);
        uintptr_t th_dtry = fa_agt_emit_abs_jmp_thunk(&p, (uintptr_t)fa_agt_done_try_wrap);
        uintptr_t th_can  = fa_agt_emit_abs_jmp_thunk(&p, (uintptr_t)fa_agt_census_can_wrap);
        uintptr_t th_scol = fa_agt_emit_abs_jmp_thunk(&p, (uintptr_t)fa_agt_surf_coll_wrap);
        if (mprotect(page, 4096U, PROT_READ | PROT_EXEC) != 0) { agt_idle_inactive_reason = 3U; return; }

        uint8_t j6[6] = { 0xe9, 0, 0, 0, 0, 0x90 };
        uint8_t c5[5] = { 0xe8, 0, 0, 0, 0 };
        int32_t d;
        d = (int32_t)((int64_t)th_upd - (int64_t)(fa_agt_idle.upd_addr + 5U));
        memcpy(j6 + 1, &d, 4);
        if (!fa_agt_apply_patch(&recs[nrec++], fa_agt_idle.upd_addr, j6, 6U)) goto fail;
        d = (int32_t)((int64_t)th_ptry - (int64_t)(fa_agt_idle.upd_phase_call_addr + 5U));
        memcpy(c5 + 1, &d, 4);
        if (!fa_agt_apply_patch(&recs[nrec++], fa_agt_idle.upd_phase_call_addr, c5, 5U)) goto fail;
        d = (int32_t)((int64_t)th_dtry - (int64_t)(fa_agt_idle.upd_done_call_addr + 5U));
        memcpy(c5 + 1, &d, 4);
        if (!fa_agt_apply_patch(&recs[nrec++], fa_agt_idle.upd_done_call_addr, c5, 5U)) goto fail;
        d = (int32_t)((int64_t)th_can - (int64_t)(fa_agt_idle.cand_call_addr + 5U));
        memcpy(c5 + 1, &d, 4);
        if (!fa_agt_apply_patch(&recs[nrec++], fa_agt_idle.cand_call_addr, c5, 5U)) goto fail;
        d = (int32_t)((int64_t)th_scol - (int64_t)(fa_agt_idle.first_coll_call_addr + 5U));
        memcpy(c5 + 1, &d, 4);
        if (!fa_agt_apply_patch(&recs[nrec++], fa_agt_idle.first_coll_call_addr, c5, 5U)) goto fail;
    } else if (cfg_agt_idle == 2) {
        agt_orig_can = (FaAgtCanFn)fa_agt_idle.can_addr;
        agt_orig_surf_coll = (FaAgtSurfCollFn)fa_agt_idle.surf_coll_addr;
        agt_orig_dtor = (FaAgtDtorFn)fa_agt_idle.task_dtor_addr;
        uintptr_t th_can  = fa_agt_emit_shadow_can_veneer(&p, (uintptr_t)fa_agt_shadow_can_wrap);
        uintptr_t th_scol = fa_agt_emit_abs_jmp_thunk(&p, (uintptr_t)fa_agt_surf_coll_wrap);
        uintptr_t th_dtor = fa_agt_emit_abs_jmp_thunk(&p, (uintptr_t)fa_agt_shadow_dtor_wrap);
        if (mprotect(page, 4096U, PROT_READ | PROT_EXEC) != 0) { agt_idle_inactive_reason = 3U; return; }

        uint8_t c5[5] = { 0xe8, 0, 0, 0, 0 };
        int32_t d;
        d = (int32_t)((int64_t)th_can - (int64_t)(fa_agt_idle.cand_call_addr + 5U));
        memcpy(c5 + 1, &d, 4);
        if (!fa_agt_apply_patch(&recs[nrec++], fa_agt_idle.cand_call_addr, c5, 5U)) goto fail;
        d = (int32_t)((int64_t)th_scol - (int64_t)(fa_agt_idle.first_coll_call_addr + 5U));
        memcpy(c5 + 1, &d, 4);
        if (!fa_agt_apply_patch(&recs[nrec++], fa_agt_idle.first_coll_call_addr, c5, 5U)) goto fail;
        d = (int32_t)((int64_t)th_dtor - (int64_t)(fa_agt_idle.task_dtor_call_addr + 5U));
        memcpy(c5 + 1, &d, 4);
        if (!fa_agt_apply_patch(&recs[nrec++], fa_agt_idle.task_dtor_call_addr, c5, 5U)) goto fail;
    } else {
        if (mprotect(page, 4096U, PROT_READ | PROT_EXEC) != 0) { agt_idle_inactive_reason = 3U; return; }
    }

    if (!fa_agt_apply_patch(&recs[nrec++], fa_agt_idle.pre_addr, buf7, 7U)) goto fail;
    agt_idle_active = 1;
    return;

fail:
    fa_agt_rollback_patches(recs, nrec);
    agt_idle_inactive_reason = 3U;
}

static void fa_agt_idle_atfork_child(void) {
    agt_tls_in_try = 0;
    agt_tls_in_cand = 0;
    agt_tls_sh_active = 0;
    agt_tls_last_coll_ret = 0U;
}

static void fa_agt_idle_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0U) return;
    buf[0] = '\0';
    int n = snprintf(buf, cap,
        "[FA AGT_IDLE] mode=%d on=%d reason=%u | visits=%lu upd_cyc=%lu phase_miss=%lu task0/1/2=%lu/%lu/%lu "
        "| phase_try=%lu(cyc=%lu) done_try=%lu(cyc=%lu) "
        "| seeds=%lu sum_N=%lu sum_k=%lu full=%lu cand=%lu(cyc=%lu) first_coll=%lu(hit=%lu,cyc=%lu) later_fail=%lu plant_ok=%lu "
        "| probe_cyc=%lu cells=%lu conns=%lu "
        "| hist[0,1,2-3,4-7,8-15,16-31,32+]=%lu,%lu,%lu,%lu,%lu,%lu,%lu\n",
        cfg_agt_idle, agt_idle_active, (unsigned)agt_idle_inactive_reason,
        (unsigned long)fa_agt_stats.visits, (unsigned long)fa_agt_stats.upd_cycles,
        (unsigned long)fa_agt_stats.phase_misses,
        (unsigned long)fa_agt_stats.existing_task[0],
        (unsigned long)fa_agt_stats.existing_task[1],
        (unsigned long)fa_agt_stats.existing_task[2],
        (unsigned long)fa_agt_stats.phase_calls, (unsigned long)fa_agt_stats.phase_cycles,
        (unsigned long)fa_agt_stats.done_calls, (unsigned long)fa_agt_stats.done_cycles,
        (unsigned long)fa_agt_stats.seeds_entered, (unsigned long)fa_agt_stats.sum_N,
        (unsigned long)fa_agt_stats.sum_k, (unsigned long)fa_agt_stats.full_prefix,
        (unsigned long)fa_agt_stats.cand_calls, (unsigned long)fa_agt_stats.cand_cycles,
        (unsigned long)fa_agt_stats.first_coll_calls, (unsigned long)fa_agt_stats.first_coll_hits,
        (unsigned long)fa_agt_stats.first_coll_cycles, (unsigned long)fa_agt_stats.later_stage_fails,
        (unsigned long)fa_agt_stats.plant_successes,
        (unsigned long)fa_agt_stats.probe_cycles,
        (unsigned long)fa_agt_stats.cells_checked, (unsigned long)fa_agt_stats.conns_checked,
        (unsigned long)fa_agt_stats.hist[0], (unsigned long)fa_agt_stats.hist[1],
        (unsigned long)fa_agt_stats.hist[2], (unsigned long)fa_agt_stats.hist[3],
        (unsigned long)fa_agt_stats.hist[4], (unsigned long)fa_agt_stats.hist[5],
        (unsigned long)fa_agt_stats.hist[6]);
    if (n < 0 || (size_t)n >= cap) return;

    n += snprintf(buf + n, cap - (size_t)n, "[FA AGT_IDLE] stops:");
    for (int i = 0; i < FA_AGT_STOP_COUNT && (size_t)n < cap; i++) {
        if (fa_agt_stats.stop_counts[i]) {
            n += snprintf(buf + n, cap - (size_t)n, " %s=%lu",
                          fa_agt_stop_names[i], (unsigned long)fa_agt_stats.stop_counts[i]);
        }
    }
    if ((size_t)n < cap) n += snprintf(buf + n, cap - (size_t)n, "\n");
    if ((size_t)n >= cap) return;

    if (fa_agt_stats.unk_vptr[0]) {
        n += snprintf(buf + n, cap - (size_t)n, "[FA AGT_IDLE] unk_vptr:");
        for (size_t i = 0; i < FA_AGT_UNK_VPTR_CAP && fa_agt_stats.unk_vptr[i] && (size_t)n < cap; i++) {
            n += snprintf(buf + n, cap - (size_t)n, " 0x%lx=%lu",
                          (unsigned long)(fa_agt_stats.unk_vptr[i] - exe_load_bias),
                          (unsigned long)fa_agt_stats.unk_cnt[i]);
        }
        if ((size_t)n < cap) n += snprintf(buf + n, cap - (size_t)n, "\n");
    }
    if (cfg_agt_idle == 2 && (size_t)n < cap) {
        n += snprintf(buf + n, cap - (size_t)n,
            "[FA AGT_IDLE] shadow: seeds=%lu pred_vis=%lu ver_rej=%lu ver_cont=%lu ver_exh=%lu mismatch=%lu "
            "first_err=(code=%u,idx=%lu,k=%lu,got=0x%lx,exp=0x%lx)\n",
            (unsigned long)fa_agt_stats.shadow_seeds,
            (unsigned long)fa_agt_stats.shadow_pred_visits,
            (unsigned long)fa_agt_stats.shadow_verified_rej,
            (unsigned long)fa_agt_stats.shadow_verified_cont,
            (unsigned long)fa_agt_stats.shadow_verified_exh,
            (unsigned long)fa_agt_stats.shadow_mismatches,
            (unsigned)fa_agt_stats.shadow_first_err_code,
            (unsigned long)fa_agt_stats.shadow_first_err_idx,
            (unsigned long)fa_agt_stats.shadow_first_err_k,
            (unsigned long)fa_agt_stats.shadow_first_err_got,
            (unsigned long)fa_agt_stats.shadow_first_err_exp);
    }
}

#else
static void fa_agt_idle_atfork_child(void) {}
static void install_agt_idle_detour(void) {}
static void fa_agt_idle_format_stats(char *buf, size_t cap) { if (buf && cap) buf[0] = '\0'; }
#endif
