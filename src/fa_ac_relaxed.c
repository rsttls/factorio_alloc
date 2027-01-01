// ============================================================================
// AsteroidCollector Target Selection AVX2 Engine & Discovery (FA_AC_RELAXED)
//
// Modes:
//   0 = off (no patch, no overhead)
//   1 = live exact 4-wide AVX2, unchanged-winner prefix only
//   2 = shadow verifier (AVX2 vs scalar oracle vs live native execution)
//   3 = Phase 1 read-only discovery & counter probe
//   4 = live exact 4-wide AVX2, same-ID winner widening
//
// Strictly no -lm dependency, no FMA in exact modes, no FP contraction.
// ============================================================================

#if defined(__x86_64__)
#include <immintrin.h>
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#else
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif

enum {
    FA_ACR_ACT_OUT_APPROACH = 0, // harmless: outside box, approaching
    FA_ACR_ACT_OUT_ERASE    = 1, // mutating: outside box, receding/zero dot
    FA_ACR_ACT_IN_NOIMP     = 2, // harmless: inside box, score >= best_score
    FA_ACR_ACT_IN_SAME_ID   = 3, // winner replace without harvest call
    FA_ACR_ACT_IN_HARVEST   = 4, // native canHarvestAsteroidChunk call(s)
    FA_ACR_ACT_UNSUP_FP     = 5  // non-finite / bad speed / unsupported MXCSR
};

enum {
    FA_ACR_REJ_NONE           = 0,
    FA_ACR_REJ_RANGE          = 1,
    FA_ACR_REJ_NULL           = 2,
    FA_ACR_REJ_OWNER          = 3,
    FA_ACR_REJ_PLAT           = 4,
    FA_ACR_REJ_RESERVED       = 5,
    FA_ACR_REJ_FILTER_MISS    = 6,
    FA_ACR_REJ_FILTER_LONG    = 7,
    FA_ACR_REJ_CB_WIRED_EMPTY = 8,
    FA_ACR_REJ_FP             = 9,
    FA_ACR_REJ_COUNT          = 10
};

// Length buckets: 0=1, 1=2, 2=3, 3=4..7, 4=8..15, 5=16..31, 6=32+
static inline int fa_acr_len_bucket(uint64_t n) {
    if (n <= 1ULL) return 0;
    if (n == 2ULL) return 1;
    if (n == 3ULL) return 2;
    if (n <= 7ULL) return 3;
    if (n <= 15ULL) return 4;
    if (n <= 31ULL) return 5;
    return 6;
}

// Blend segment buckets: 0=0, 1=1..3, 2=4..7, 3=8..15, 4=16..31, 5=32+
static inline int fa_acr_seg_bucket(uint64_t n) {
    if (n == 0ULL) return 0;
    if (n <= 3ULL) return 1;
    if (n <= 7ULL) return 2;
    if (n <= 15ULL) return 3;
    if (n <= 31ULL) return 4;
    return 5;
}

static inline uint64_t fa_acr_rdtsc(void) {
    unsigned lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static inline int fa_acr_is_finite(double x) {
    uint64_t u = 0;
    memcpy(&u, &x, 8);
    return ((u >> 52) & 0x7ffULL) != 0x7ffULL;
}

static inline uint64_t fa_acr_f64_bits(double x) {
    uint64_t u = 0;
    memcpy(&u, &x, 8);
    return u;
}

static inline double fa_acr_sqrtsd(double x) {
    __m128d v = _mm_set_sd(x);
    v = _mm_sqrt_sd(v, v);
    return _mm_cvtsd_f64(v);
}

// Require FTZ=0, RC=00 (round-to-nearest-even), all 6 FP exceptions masked (0x1f80), DAZ=0
static inline int fa_acr_mxcsr_ok(void) {
    uint32_t m = _mm_getcsr();
    return (m & 0xffc0U) == 0x1f80U;
}

// ============================================================================
// Baseline-safe Runtime AVX2 + OS XSAVE/XCR0 Gating
// ============================================================================

static int fa_acr_isa_bits_ok(uint32_t max_leaf, uint32_t leaf1_ecx,
                              uint64_t xcr0, uint32_t leaf7_ebx, int need_fma) {
    if (max_leaf < 7U) return 0;
    const uint32_t req1 = (1U << 27) | (1U << 28); // OSXSAVE | AVX
    if ((leaf1_ecx & req1) != req1) return 0;
    if (need_fma && !(leaf1_ecx & (1U << 12))) return 0; // FMA
    if ((xcr0 & 0x6ULL) != 0x6ULL) return 0;             // XMM + YMM OS state
    if (!(leaf7_ebx & (1U << 5))) return 0;              // AVX2
    return 1;
}

static int fa_acr_has_avx2_os(int need_fma) {
    unsigned max_leaf = __get_cpuid_max(0, NULL);
    if (max_leaf < 7U) return 0;
    unsigned a1 = 0, b1 = 0, c1 = 0, d1 = 0;
    __cpuid(1, a1, b1, c1, d1);
    const unsigned req1 = (1U << 27) | (1U << 28); // OSXSAVE | AVX
    if ((c1 & req1) != req1) return 0;
    uint32_t xlo = 0, xhi = 0;
    __asm__ volatile ("xgetbv" : "=a"(xlo), "=d"(xhi) : "c"(0));
    uint64_t xcr0 = ((uint64_t)xhi << 32) | xlo;
    unsigned a7 = 0, b7 = 0, c7 = 0, d7 = 0;
    __cpuid_count(7, 0, a7, b7, c7, d7);
    return fa_acr_isa_bits_ok(max_leaf, c1, xcr0, b7, need_fma);
}

// ============================================================================
// Data Structures & Scalar Reference Oracle
// ============================================================================

typedef struct {
    double   hx, hy;
    double   px, py;
    double   ux, uy;
    double   plat_speed;
    double   min_dist;
    double   speed;
    double   lo_x, lo_y;
    double   hi_x, hi_y;
    double   cx, cy;
    double   best_score;
    int      has_best;
    uint16_t best_proto;
    uint16_t chunk_proto;
} FaAcRelGeomIn;

typedef struct {
    const uint8_t *col;
    uintptr_t      pbeg, pend, pcap;
    uintptr_t      plat_beg, plat_end;
    uint64_t       idx;
    uint64_t       count;
    const uint8_t *best_chunk;
    FaAcRelGeomIn  base_geom;
} FaAcRelSnap;

typedef struct {
    const uint8_t *chunk;
    uint64_t       idx;
    double         score;
    double         qx;
    double         qy;
    int            updated;
} FaAcRelWinOut;

static int fa_acr_classify_one(const FaAcRelGeomIn *g, double *out_score,
                               double *out_qx, double *out_qy) {
    if (out_score) *out_score = 0.0;
    if (out_qx) *out_qx = 0.0;
    if (out_qy) *out_qy = 0.0;
    if (!fa_acr_mxcsr_ok()) return FA_ACR_ACT_UNSUP_FP;
    if (!fa_acr_is_finite(g->hx) || !fa_acr_is_finite(g->hy) ||
        !fa_acr_is_finite(g->px) || !fa_acr_is_finite(g->py) ||
        !fa_acr_is_finite(g->ux) || !fa_acr_is_finite(g->uy) ||
        !fa_acr_is_finite(g->plat_speed) || !fa_acr_is_finite(g->min_dist) ||
        !fa_acr_is_finite(g->speed) || !fa_acr_is_finite(g->lo_x) ||
        !fa_acr_is_finite(g->lo_y) || !fa_acr_is_finite(g->hi_x) ||
        !fa_acr_is_finite(g->hi_y) || !fa_acr_is_finite(g->cx) ||
        !fa_acr_is_finite(g->cy) || !fa_acr_is_finite(g->best_score)) {
        return FA_ACR_ACT_UNSUP_FP;
    }
    if (g->lo_x > g->hi_x || g->lo_y > g->hi_y ||
        g->min_dist < 0.0 || !(g->speed > 0.0) || g->best_score < 0.0) {
        return FA_ACR_ACT_UNSUP_FP;
    }

    double dx = g->hx - g->px;
    double dy = g->hy - g->py;
    double dist = fa_acr_sqrtsd(dy * dy + dx * dx);
    double clamped = (dist > g->min_dist) ? dist : g->min_dist;
    double t = clamped / g->speed;
    double vx = 0.0 + g->ux;
    double vy = g->plat_speed + g->uy;
    double qx = t * vx + g->px;
    double qy = t * vy + g->py;

    if (!fa_acr_is_finite(t) || !fa_acr_is_finite(vx) || !fa_acr_is_finite(vy) ||
        !fa_acr_is_finite(qx) || !fa_acr_is_finite(qy)) {
        return FA_ACR_ACT_UNSUP_FP;
    }
    if (out_qx) *out_qx = qx;
    if (out_qy) *out_qy = qy;

    if (qx < g->lo_x || qx > g->hi_x || qy < g->lo_y || qy > g->hi_y) {
        double approach = vy * (g->cy - qy) + vx * (g->cx - qx);
        if (!fa_acr_is_finite(approach)) return FA_ACR_ACT_UNSUP_FP;
        return (approach <= 0.0) ? FA_ACR_ACT_OUT_ERASE : FA_ACR_ACT_OUT_APPROACH;
    }

    double ex = qx - g->hx;
    double ey = qy - g->hy;
    double score = ey * ey + ex * ex;
    if (!fa_acr_is_finite(score)) return FA_ACR_ACT_UNSUP_FP;
    if (score >= g->best_score) return FA_ACR_ACT_IN_NOIMP;
    if (out_score) *out_score = score;
    if (g->has_best && g->best_proto == g->chunk_proto) return FA_ACR_ACT_IN_SAME_ID;
    return FA_ACR_ACT_IN_HARVEST;
}

static int fa_acr_would_keep(const FaAcRelaxedInfo *info,
                             const uint8_t *col,
                             const uint8_t *slot,
                             uintptr_t plat_beg,
                             uintptr_t plat_end,
                             const uint8_t **out_chunk,
                             int *out_rej) {
    if (out_chunk) *out_chunk = NULL;
    if (out_rej) *out_rej = FA_ACR_REJ_NONE;

    if (!slot || !col || plat_end < plat_beg || ((plat_end - plat_beg) & 63ULL) != 0ULL) {
        if (out_rej) *out_rej = FA_ACR_REJ_RANGE;
        return 0;
    }
    const uint8_t *tgt = NULL;
    const void *owner = NULL;
    memcpy(&tgt, slot + info->prosp_target_off, 8);
    memcpy(&owner, slot + info->prosp_owner_off, 8);
    if (!tgt) {
        if (out_rej) *out_rej = FA_ACR_REJ_NULL;
        return 0;
    }
    if (owner != col) {
        if (out_rej) *out_rej = FA_ACR_REJ_OWNER;
        return 0;
    }
    uintptr_t ta = (uintptr_t)tgt;
    if (ta < plat_beg || (ta - plat_beg) >= (plat_end - plat_beg) || ((ta - plat_beg) & 63ULL) != 0ULL) {
        if (out_rej) *out_rej = FA_ACR_REJ_PLAT;
        return 0;
    }
    uint8_t flags = tgt[info->chunk_reserved_off];
    if (flags & 1U) {
        if (out_rej) *out_rej = FA_ACR_REJ_RESERVED;
        return 0;
    }

    uintptr_t fbeg = 0, fend = 0;
    memcpy(&fbeg, col + info->filters_beg_off, 8);
    memcpy(&fend, col + info->filters_end_off, 8);
    if (fbeg != fend) {
        if (fend < fbeg || ((fend - fbeg) & 1ULL) != 0ULL) {
            if (out_rej) *out_rej = FA_ACR_REJ_RANGE;
            return 0;
        }
        size_t fcnt = (fend - fbeg) >> 1;
        if (fcnt > 8U) {
            if (out_rej) *out_rej = FA_ACR_REJ_FILTER_LONG;
            return 0;
        }
        uint16_t pid = 0;
        memcpy(&pid, tgt + info->chunk_proto_off, 2);
        const uint16_t *fl = (const uint16_t *)fbeg;
        int matched = 0;
        for (size_t i = 0; i < fcnt; i++) {
            if (fl[i] == pid) { matched = 1; break; }
        }
        if (!matched) {
            if (out_rej) *out_rej = FA_ACR_REJ_FILTER_MISS;
            return 0;
        }
    } else {
        const uint8_t *cb = NULL;
        memcpy(&cb, col + info->cb_off, 8);
        if (cb && cb[info->cb_set_filters_off] == 1U) {
            uintptr_t c1a = 0, c1b = 0, c2a = 0, c2b = 0;
            memcpy(&c1a, cb + info->conn1_a, 8);
            memcpy(&c1b, cb + info->conn1_b, 8);
            memcpy(&c2a, cb + info->conn2_a, 8);
            memcpy(&c2b, cb + info->conn2_b, 8);
            if (c1a != c1b || c2a != c2b) {
                if (out_rej) *out_rej = FA_ACR_REJ_CB_WIRED_EMPTY;
                return 0;
            }
        }
    }

    if (out_chunk) *out_chunk = tgt;
    return 1;
}

static uint64_t fa_acr_sim_prefix(const FaAcRelaxedInfo *info,
                                  const FaAcRelSnap *sn,
                                  int allow_same_id,
                                  int *out_first_rej,
                                  FaAcRelWinOut *out_win) {
    if (out_first_rej) *out_first_rej = FA_ACR_REJ_NONE;
    if (out_win) {
        memset(out_win, 0, sizeof(*out_win));
        if (sn) out_win->chunk = sn->best_chunk;
    }
    if (!sn || !sn->col || sn->pend < sn->pbeg ||
        (sn->pcap != 0 && sn->pend > sn->pcap) ||
        sn->plat_end < sn->plat_beg || ((sn->plat_end - sn->plat_beg) & 63ULL) != 0ULL) {
        if (out_first_rej) *out_first_rej = FA_ACR_REJ_RANGE;
        return 0;
    }
    uintptr_t used = sn->pend - sn->pbeg;
    if ((used % info->prosp_slot_stride) != 0ULL ||
        (used / info->prosp_slot_stride) != sn->count ||
        sn->idx >= sn->count) {
        if (out_first_rej) *out_first_rej = FA_ACR_REJ_RANGE;
        return 0;
    }
    if (!fa_acr_mxcsr_ok()) {
        if (out_first_rej) *out_first_rej = FA_ACR_REJ_FP;
        return 0;
    }

    uint64_t k = 0;
    double best_score = sn->base_geom.best_score;
    int has_best = sn->base_geom.has_best;
    uint16_t best_proto = sn->base_geom.best_proto;
    const uint8_t *best_chunk = sn->best_chunk;
    uint64_t best_idx = 0;
    double best_qx = 0.0, best_qy = 0.0;
    int win_updated = 0;

    while ((sn->count - sn->idx - k) >= 4ULL) {
        const uint8_t *chunks[4];
        int rej = FA_ACR_REJ_NONE;
        int ok = 1;
        for (int lane = 0; lane < 4; lane++) {
            const uint8_t *slot = (const uint8_t *)(sn->pbeg + (sn->idx + k + (uint64_t)lane) * info->prosp_slot_stride);
            if (!fa_acr_would_keep(info, sn->col, slot, sn->plat_beg, sn->plat_end, &chunks[lane], &rej)) {
                ok = 0;
                break;
            }
        }
        if (!ok) {
            if (out_first_rej && *out_first_rej == FA_ACR_REJ_NONE) *out_first_rej = rej;
            break;
        }

        int stop_lane = -1;
        for (int lane = 0; lane < 4; lane++) {
            FaAcRelGeomIn g = sn->base_geom;
            g.best_score = best_score;
            g.has_best   = has_best;
            g.best_proto = best_proto;
            memcpy(&g.px, chunks[lane] + info->chunk_pos_off, 8);
            memcpy(&g.py, chunks[lane] + info->chunk_pos_off + 8U, 8);
            memcpy(&g.ux, chunks[lane] + info->chunk_spd_off, 8);
            memcpy(&g.uy, chunks[lane] + info->chunk_spd_off + 8U, 8);
            memcpy(&g.chunk_proto, chunks[lane] + info->chunk_proto_off, 2);

            double score = 0.0, qx = 0.0, qy = 0.0;
            int act = fa_acr_classify_one(&g, &score, &qx, &qy);
            if (act == FA_ACR_ACT_UNSUP_FP) {
                if (out_first_rej && *out_first_rej == FA_ACR_REJ_NONE) *out_first_rej = FA_ACR_REJ_FP;
                stop_lane = 0;
                break;
            }
            if (act == FA_ACR_ACT_OUT_APPROACH || act == FA_ACR_ACT_IN_NOIMP) {
                continue;
            }
            if (allow_same_id && act == FA_ACR_ACT_IN_SAME_ID) {
                best_score = score;
                has_best = 1;
                best_proto = g.chunk_proto;
                best_chunk = chunks[lane];
                best_idx = sn->idx + k + (uint64_t)lane;
                best_qx = qx;
                best_qy = qy;
                win_updated = 1;
                continue;
            }
            stop_lane = lane;
            break;
        }
        if (stop_lane >= 0) {
            k += (uint64_t)stop_lane;
            break;
        }
        k += 4ULL;
    }

    if (out_win && k > 0ULL && win_updated) {
        out_win->chunk   = best_chunk;
        out_win->idx     = best_idx;
        out_win->score   = best_score;
        out_win->qx      = best_qx;
        out_win->qy      = best_qy;
        out_win->updated = 1;
    }
    return k;
}

// ============================================================================
// Exact 4-Wide AVX2 No-FMA Candidate-Selection Kernel
// ============================================================================

__attribute__((target("avx2"), noinline))
static uint64_t fa_acr_avx2_prefix(const FaAcRelaxedInfo *info,
                                   const FaAcRelSnap *sn,
                                   int allow_same_id,
                                   int *out_first_rej,
                                   FaAcRelWinOut *out_win) {
    if (out_first_rej) *out_first_rej = FA_ACR_REJ_NONE;
    if (out_win) {
        memset(out_win, 0, sizeof(*out_win));
        if (sn) out_win->chunk = sn->best_chunk;
    }

    uint32_t saved_mxcsr = _mm_getcsr();
    uint64_t k = 0;
    const uint8_t *best_chunk = sn ? sn->best_chunk : NULL;
    uint64_t best_idx = 0;
    double best_score = 0.0, best_qx = 0.0, best_qy = 0.0;
    int win_updated = 0;

    if (!sn || !sn->col || sn->pend < sn->pbeg ||
        (sn->pcap != 0 && sn->pend > sn->pcap) ||
        sn->plat_end < sn->plat_beg || ((sn->plat_end - sn->plat_beg) & 63ULL) != 0ULL) {
        if (out_first_rej) *out_first_rej = FA_ACR_REJ_RANGE;
        goto done;
    }
    uintptr_t used = sn->pend - sn->pbeg;
    if (info->prosp_slot_stride == 40U) {
        if (sn->count > (UINT64_MAX / 40ULL) || used != sn->count * 40ULL) {
            if (out_first_rej) *out_first_rej = FA_ACR_REJ_RANGE;
            goto done;
        }
    } else if (info->prosp_slot_stride == 0U || (used % info->prosp_slot_stride) != 0ULL ||
               (used / info->prosp_slot_stride) != sn->count) {
        if (out_first_rej) *out_first_rej = FA_ACR_REJ_RANGE;
        goto done;
    }
    if (sn->idx >= sn->count) {
        if (out_first_rej) *out_first_rej = FA_ACR_REJ_RANGE;
        goto done;
    }
    if ((sn->count - sn->idx) < 4ULL) goto done;

    if ((saved_mxcsr & 0xffc0U) != 0x1f80U) {
        if (out_first_rej) *out_first_rej = FA_ACR_REJ_FP;
        goto done;
    }

    const FaAcRelGeomIn *bg = &sn->base_geom;
    if (!fa_acr_is_finite(bg->hx) || !fa_acr_is_finite(bg->hy) ||
        !fa_acr_is_finite(bg->plat_speed) || !fa_acr_is_finite(bg->min_dist) ||
        !fa_acr_is_finite(bg->speed) || !fa_acr_is_finite(bg->lo_x) ||
        !fa_acr_is_finite(bg->lo_y) || !fa_acr_is_finite(bg->hi_x) ||
        !fa_acr_is_finite(bg->hi_y) || !fa_acr_is_finite(bg->cx) ||
        !fa_acr_is_finite(bg->cy) || !fa_acr_is_finite(bg->best_score) ||
        bg->lo_x > bg->hi_x || bg->lo_y > bg->hi_y ||
        bg->min_dist < 0.0 || !(bg->speed > 0.0) || bg->best_score < 0.0) {
        if (out_first_rej) *out_first_rej = FA_ACR_REJ_FP;
        goto done;
    }

    // Hoist collector filter / CB check once per call
    uint16_t filt[8];
    size_t fcnt = 0;
    {
        uintptr_t fbeg = 0, fend = 0;
        memcpy(&fbeg, sn->col + info->filters_beg_off, 8);
        memcpy(&fend, sn->col + info->filters_end_off, 8);
        if (fbeg != fend) {
            if (fend < fbeg || ((fend - fbeg) & 1ULL) != 0ULL) {
                if (out_first_rej) *out_first_rej = FA_ACR_REJ_RANGE;
                goto done;
            }
            fcnt = (fend - fbeg) >> 1;
            if (fcnt > 8U) {
                if (out_first_rej) *out_first_rej = FA_ACR_REJ_FILTER_LONG;
                goto done;
            }
            memcpy(filt, (const void *)fbeg, fcnt * 2U);
        } else {
            const uint8_t *cb = NULL;
            memcpy(&cb, sn->col + info->cb_off, 8);
            if (cb && cb[info->cb_set_filters_off] == 1U) {
                uintptr_t c1a = 0, c1b = 0, c2a = 0, c2b = 0;
                memcpy(&c1a, cb + info->conn1_a, 8);
                memcpy(&c1b, cb + info->conn1_b, 8);
                memcpy(&c2a, cb + info->conn2_a, 8);
                memcpy(&c2b, cb + info->conn2_b, 8);
                if (c1a != c1b || c2a != c2b) {
                    if (out_first_rej) *out_first_rej = FA_ACR_REJ_CB_WIRED_EMPTY;
                    goto done;
                }
            }
        }
    }

    const uintptr_t plat_beg  = sn->plat_beg;
    const uintptr_t plat_span = sn->plat_end - sn->plat_beg;
    const uintptr_t stride    = info->prosp_slot_stride;
    const uint32_t  pos_off   = info->chunk_pos_off;
    const uint32_t  res_off   = info->chunk_reserved_off;
    const uint32_t  pro_off   = info->chunk_proto_off;
    const uint32_t  tgt_off   = info->prosp_target_off;
    const uint32_t  own_off   = info->prosp_owner_off;

    best_score = bg->best_score;
    const int has_best = bg->has_best;
    const uint16_t best_proto = bg->best_proto;

    const __m256d v_hx   = _mm256_set1_pd(bg->hx);
    const __m256d v_hy   = _mm256_set1_pd(bg->hy);
    const __m256d v_L    = _mm256_set1_pd(bg->min_dist);
    const __m256d v_S    = _mm256_set1_pd(bg->speed);
    const __m256d v_pspd = _mm256_set1_pd(bg->plat_speed);
    const __m256d v_lox  = _mm256_set1_pd(bg->lo_x);
    const __m256d v_loy  = _mm256_set1_pd(bg->lo_y);
    const __m256d v_hix  = _mm256_set1_pd(bg->hi_x);
    const __m256d v_hiy  = _mm256_set1_pd(bg->hi_y);
    const __m256d v_cx   = _mm256_set1_pd(bg->cx);
    const __m256d v_cy   = _mm256_set1_pd(bg->cy);
    const __m256d v_zero = _mm256_setzero_pd();
    const __m256i exp_mask = _mm256_set1_epi64x(0x7ff0000000000000LL);
    __m256d v_best = _mm256_set1_pd(best_score);

    while ((sn->count - sn->idx - k) >= 4ULL) {
        const uint8_t *chunks[4];
        const uint8_t *slot = (const uint8_t *)(sn->pbeg + (sn->idx + k) * stride);
        int rej = FA_ACR_REJ_NONE;

        for (int lane = 0; lane < 4; lane++, slot += stride) {
            const uint8_t *tgt = NULL;
            const void *owner = NULL;
            memcpy(&tgt, slot + tgt_off, 8);
            memcpy(&owner, slot + own_off, 8);
            if (!tgt) { rej = FA_ACR_REJ_NULL; break; }
            if (owner != sn->col) { rej = FA_ACR_REJ_OWNER; break; }
            uintptr_t ta = (uintptr_t)tgt;
            if (ta < plat_beg || (ta - plat_beg) >= plat_span || ((ta - plat_beg) & 63ULL) != 0ULL) {
                rej = FA_ACR_REJ_PLAT;
                break;
            }
            if (tgt[res_off] & 1U) { rej = FA_ACR_REJ_RESERVED; break; }
            if (fcnt > 0U) {
                uint16_t pid = 0;
                memcpy(&pid, tgt + pro_off, 2);
                int matched = 0;
                for (size_t i = 0; i < fcnt; i++) {
                    if (filt[i] == pid) { matched = 1; break; }
                }
                if (!matched) { rej = FA_ACR_REJ_FILTER_MISS; break; }
            }
            chunks[lane] = tgt;
        }
        if (rej != FA_ACR_REJ_NONE) {
            if (out_first_rej) *out_first_rej = rej;
            break;
        }

        // 4x4 transpose load: each row is [px, py, ux, uy]
        __m256d r0 = _mm256_loadu_pd((const double *)(chunks[0] + pos_off));
        __m256d r1 = _mm256_loadu_pd((const double *)(chunks[1] + pos_off));
        __m256d r2 = _mm256_loadu_pd((const double *)(chunks[2] + pos_off));
        __m256d r3 = _mm256_loadu_pd((const double *)(chunks[3] + pos_off));
        __m256d t0 = _mm256_unpacklo_pd(r0, r1);
        __m256d t1 = _mm256_unpackhi_pd(r0, r1);
        __m256d t2 = _mm256_unpacklo_pd(r2, r3);
        __m256d t3 = _mm256_unpackhi_pd(r2, r3);
        __m256d px = _mm256_permute2f128_pd(t0, t2, 0x20);
        __m256d py = _mm256_permute2f128_pd(t1, t3, 0x20);
        __m256d ux = _mm256_permute2f128_pd(t0, t2, 0x31);
        __m256d uy = _mm256_permute2f128_pd(t1, t3, 0x31);

        // Input finiteness check
        {
            __m256i nf0 = _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_castpd_si256(px), exp_mask), exp_mask);
            __m256i nf1 = _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_castpd_si256(py), exp_mask), exp_mask);
            __m256i nf2 = _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_castpd_si256(ux), exp_mask), exp_mask);
            __m256i nf3 = _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_castpd_si256(uy), exp_mask), exp_mask);
            __m256i nf  = _mm256_or_si256(_mm256_or_si256(nf0, nf1), _mm256_or_si256(nf2, nf3));
            if (!_mm256_testz_si256(nf, nf)) {
                if (out_first_rej) *out_first_rej = FA_ACR_REJ_FP;
                break;
            }
        }

        // Exact binary64 non-contracting geometry (matching scalar order)
        __m256d dx   = _mm256_sub_pd(v_hx, px);
        __m256d dy   = _mm256_sub_pd(v_hy, py);
        __m256d d2   = _mm256_add_pd(_mm256_mul_pd(dy, dy), _mm256_mul_pd(dx, dx));
        __m256d dist = _mm256_sqrt_pd(d2);
        __m256d t    = _mm256_div_pd(_mm256_max_pd(dist, v_L), v_S);
        __m256d vx   = _mm256_add_pd(v_zero, ux);
        __m256d vy   = _mm256_add_pd(v_pspd, uy);
        __m256d qx   = _mm256_add_pd(_mm256_mul_pd(t, vx), px);
        __m256d qy   = _mm256_add_pd(_mm256_mul_pd(t, vy), py);

        // Intermediate finiteness check
        {
            __m256i nf0 = _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_castpd_si256(t),  exp_mask), exp_mask);
            __m256i nf1 = _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_castpd_si256(vx), exp_mask), exp_mask);
            __m256i nf2 = _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_castpd_si256(vy), exp_mask), exp_mask);
            __m256i nf3 = _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_castpd_si256(qx), exp_mask), exp_mask);
            __m256i nf4 = _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_castpd_si256(qy), exp_mask), exp_mask);
            __m256i nf  = _mm256_or_si256(_mm256_or_si256(nf0, _mm256_or_si256(nf1, nf2)), _mm256_or_si256(nf3, nf4));
            if (!_mm256_testz_si256(nf, nf)) {
                if (out_first_rej) *out_first_rej = FA_ACR_REJ_FP;
                break;
            }
        }

        // Inclusive square box test
        __m256d v_in_x   = _mm256_and_pd(_mm256_cmp_pd(qx, v_lox, _CMP_GE_OQ),
                                         _mm256_cmp_pd(qx, v_hix, _CMP_LE_OQ));
        __m256d v_in_y   = _mm256_and_pd(_mm256_cmp_pd(qy, v_loy, _CMP_GE_OQ),
                                         _mm256_cmp_pd(qy, v_hiy, _CMP_LE_OQ));
        __m256d v_inside = _mm256_and_pd(v_in_x, v_in_y);
        int in_mask = _mm256_movemask_pd(v_inside) & 0xf;

        int out_erase_mask = 0;
        if (in_mask != 0xf) {
            __m256d app = _mm256_add_pd(_mm256_mul_pd(vy, _mm256_sub_pd(v_cy, qy)),
                                        _mm256_mul_pd(vx, _mm256_sub_pd(v_cx, qx)));
            __m256i nfa = _mm256_andnot_si256(
                _mm256_castpd_si256(v_inside),
                _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_castpd_si256(app), exp_mask), exp_mask));
            if (!_mm256_testz_si256(nfa, nfa)) {
                if (out_first_rej) *out_first_rej = FA_ACR_REJ_FP;
                break;
            }
            out_erase_mask = (_mm256_movemask_pd(_mm256_cmp_pd(app, v_zero, _CMP_LE_OQ)) & ~in_mask) & 0xf;
        }

        int in_imp_mask = 0;
        __m256d score = v_zero;
        if (in_mask != 0) {
            __m256d ex = _mm256_sub_pd(qx, v_hx);
            __m256d ey = _mm256_sub_pd(qy, v_hy);
            score = _mm256_add_pd(_mm256_mul_pd(ey, ey), _mm256_mul_pd(ex, ex));
            __m256i nfs = _mm256_and_si256(
                _mm256_castpd_si256(v_inside),
                _mm256_cmpeq_epi64(_mm256_and_si256(_mm256_castpd_si256(score), exp_mask), exp_mask));
            if (!_mm256_testz_si256(nfs, nfs)) {
                if (out_first_rej) *out_first_rej = FA_ACR_REJ_FP;
                break;
            }
            in_imp_mask = (_mm256_movemask_pd(_mm256_cmp_pd(score, v_best, _CMP_LT_OQ)) & in_mask) & 0xf;
        }

        int act_mask = out_erase_mask | in_imp_mask;
        if (act_mask == 0) {
            k += 4ULL;
            continue;
        }
        if (!allow_same_id || !has_best ||
            (out_erase_mask != 0 &&
             (in_imp_mask == 0 || __builtin_ctz((unsigned)out_erase_mask) < __builtin_ctz((unsigned)in_imp_mask)))) {
            k += (uint64_t)__builtin_ctz((unsigned)act_mask);
            break;
        }

        // Mode 4: walk improving lanes in order, rechecking strict improvement vs updated best_score
        double sc_arr[4], qx_arr[4], qy_arr[4];
        _mm256_storeu_pd(sc_arr, score);
        _mm256_storeu_pd(qx_arr, qx);
        _mm256_storeu_pd(qy_arr, qy);
        int stop_lane = -1;
        for (int lane = 0; lane < 4; lane++) {
            if (out_erase_mask & (1 << lane)) { stop_lane = lane; break; }
            if (!(in_imp_mask & (1 << lane))) continue;
            if (!(sc_arr[lane] < best_score)) continue;
            uint16_t pid = 0;
            memcpy(&pid, chunks[lane] + pro_off, 2);
            if (pid != best_proto) { stop_lane = lane; break; }
            best_score  = sc_arr[lane];
            best_chunk  = chunks[lane];
            best_idx    = sn->idx + k + (uint64_t)lane;
            best_qx     = qx_arr[lane];
            best_qy     = qy_arr[lane];
            win_updated = 1;
        }
        if (stop_lane >= 0) {
            k += (uint64_t)stop_lane;
            break;
        }
        v_best = _mm256_set1_pd(best_score);
        k += 4ULL;
    }

done:
    if (out_win && k > 0ULL && win_updated) {
        out_win->chunk   = best_chunk;
        out_win->idx     = best_idx;
        out_win->score   = best_score;
        out_win->qx      = best_qx;
        out_win->qy      = best_qy;
        out_win->updated = 1;
    }
    _mm256_zeroupper();
    if (__builtin_expect(_mm_getcsr() != saved_mxcsr, 0)) _mm_setcsr(saved_mxcsr);
    return k;
}

// ============================================================================
// Live Single-Site Helpers (Modes 1 & 4 — ZERO Counters / ZERO RDTSC)
// ============================================================================

static inline void fa_acr_fill_snap(const FaAcRelaxedInfo *info,
                                    const uint8_t *rbp,
                                    const uint8_t *col,
                                    const uint8_t *plat,
                                    const uint8_t *best_chunk,
                                    uint64_t idx,
                                    const uint64_t *regs,
                                    FaAcRelSnap *sn) {
    sn->col        = col;
    sn->pbeg       = (uintptr_t)regs[1];
    sn->pend       = (uintptr_t)regs[0];
    memcpy(&sn->pcap, col + info->prosp_cap_off, 8);
    sn->idx        = idx;
    sn->count      = regs[2];
    sn->best_chunk = best_chunk;
    memcpy(&sn->plat_beg, plat + info->plat_chunks_beg_off, 8);
    memcpy(&sn->plat_end, plat + info->plat_chunks_end_off, 8);

    memcpy(&sn->base_geom.hx, rbp + info->slot_head, 8);
    memcpy(&sn->base_geom.hy, rbp + info->slot_head + 8, 8);
    memcpy(&sn->base_geom.min_dist, rbp + info->slot_min_dist, 8);
    memcpy(&sn->base_geom.speed, rbp + info->slot_speed, 8);
    memcpy(&sn->base_geom.lo_x, rbp + info->slot_lo, 8);
    memcpy(&sn->base_geom.lo_y, rbp + info->slot_lo + 8, 8);
    memcpy(&sn->base_geom.hi_x, rbp + info->slot_hi, 8);
    memcpy(&sn->base_geom.hi_y, rbp + info->slot_hi + 8, 8);
    memcpy(&sn->base_geom.best_score, rbp + info->slot_best_score, 8);
    memcpy(&sn->base_geom.plat_speed, plat + info->plat_speed_off, 8);
    memcpy(&sn->base_geom.cx, col + info->center_off, 8);
    memcpy(&sn->base_geom.cy, col + info->center_off + 8U, 8);
    sn->base_geom.has_best = (best_chunk != NULL);
    sn->base_geom.best_proto = 0;
    if (best_chunk) memcpy(&sn->base_geom.best_proto, best_chunk + info->chunk_proto_off, 2);
}

static uint64_t fa_acr_live_m1(const uint8_t *rbp, const uint8_t *plat,
                               const uint8_t *best_chunk, uint64_t idx,
                               const uint64_t *regs) {
    const FaAcRelaxedInfo *info = &fa_ac_relaxed;
    const uint8_t *col = NULL;
    memcpy(&col, rbp + info->slot_col, 8);
    if (!col || col != (const uint8_t *)regs[3] || !plat) return 0ULL;
    uintptr_t cbeg = 0, cend = 0;
    memcpy(&cbeg, col + info->prosp_beg_off, 8);
    memcpy(&cend, col + info->prosp_end_off, 8);
    if (cbeg != (uintptr_t)regs[1] || cend != (uintptr_t)regs[0]) return 0ULL;

    FaAcRelSnap sn;
    fa_acr_fill_snap(info, rbp, col, plat, best_chunk, idx, regs, &sn);
    return fa_acr_avx2_prefix(info, &sn, 0, NULL, NULL);
}

static uint64_t fa_acr_live_m4(uint8_t *rbp, const uint8_t *plat,
                               const uint8_t *best_chunk, uint64_t idx,
                               const uint64_t *regs, FaAcRelWinOut *out_win) {
    out_win->chunk = best_chunk;
    const FaAcRelaxedInfo *info = &fa_ac_relaxed;
    const uint8_t *col = NULL;
    memcpy(&col, rbp + info->slot_col, 8);
    if (!col || col != (const uint8_t *)regs[3] || !plat) return 0ULL;
    uintptr_t cbeg = 0, cend = 0;
    memcpy(&cbeg, col + info->prosp_beg_off, 8);
    memcpy(&cend, col + info->prosp_end_off, 8);
    if (cbeg != (uintptr_t)regs[1] || cend != (uintptr_t)regs[0]) return 0ULL;

    FaAcRelSnap sn;
    fa_acr_fill_snap(info, rbp, col, plat, best_chunk, idx, regs, &sn);
    FaAcRelWinOut win;
    uint64_t k = fa_acr_avx2_prefix(info, &sn, 1, NULL, &win);
    if (k > 0ULL && win.updated) {
        memcpy(rbp + info->slot_best_score, &win.score, 8);
        memcpy(rbp + info->slot_best_idx,   &win.idx,   8);
        memcpy(rbp + info->slot_best_xy,    &win.qx,    8);
        memcpy(rbp + info->slot_best_xy + 8,&win.qy,    8);
        out_win->chunk = win.chunk;
    }
    return k;
}

// ============================================================================
// Mode 2 Shadow & Mode 3 Counter Probe State
// ============================================================================

typedef struct {
    uint64_t upd_calls;
    uint64_t upd_cyc;
    uint64_t arms_sum;
    uint64_t prosp_sum;
    uint64_t scan_starts;
    uint64_t scan_cyc;
    uint64_t scan_won;
    uint64_t scan_none;
    uint64_t visits;
    uint64_t visit_len_hist[7];
    uint64_t init_len_hist[7];
    uint64_t act_cnt[6];
    uint64_t sim1_calls;
    uint64_t sim1_k0;
    uint64_t sim1_consumed;
    uint64_t sim1_mtv_skip;
    uint64_t sim1_rej[FA_ACR_REJ_COUNT];
    uint64_t sim1_unexp_act;
    uint64_t sim1_early_exit;
    uint64_t sim1_bad_idx;
    uint64_t sim1_unexp_mtv_erase;
    uint64_t sim1_unexp_harv;
    uint64_t sim1_avx_diff;
    uint64_t sim1_bad_state;
    uint64_t sim1_verified;
    uint64_t sim4_calls;
    uint64_t sim4_k0;
    uint64_t sim4_consumed;
    uint64_t sim4_mtv_skip;
    uint64_t sim4_rej[FA_ACR_REJ_COUNT];
    uint64_t sim4_avx_diff;
    uint64_t sim4_unexp_mtv_erase;
    uint64_t sim4_unexp_harv;
    uint64_t sim4_early_exit;
    uint64_t sim4_bad_idx;
    uint64_t sim4_bad_win;
    uint64_t sim4_verified;
    uint64_t mtv_calls[4]; // 0=init, 1=loop, 2=clean, 3=other
    uint64_t mtv_erase[4];
    uint64_t mtv_cyc[4];
    uint64_t harv_calls[3]; // 0=c1, 1=c2, 2=other
    uint64_t harv_true[3];
    uint64_t harv_cyc[3];
    uint64_t settgt_calls[3]; // 0=sel, 1=retgt, 2=other
    uint64_t settgt_ok[3];
    uint64_t settgt_cyc[3];
    uint64_t blend_calls[5]; // 0=search, 1=pass2, 2=focus, 3=setup, 4=other
    uint64_t blend_segs[5];
    uint64_t blend_cyc[5];
    uint64_t blend_seg_hist[6];
    uint64_t rej_reent;
    uint64_t other_tid;
} FaAcRelStats;

typedef struct {
    int      in_upd;
    int      scan_active;
    uint64_t scan_t0;
    uint64_t sim1_skip_rem;
    uint64_t sim1_expect_idx;
    uint64_t sim1_expect_n;
    int      sim1_watch_harv;
    const uint8_t *sim1_win_chunk;
    uint64_t sim1_win_idx;
    uint64_t sim1_win_score_bits;
    uint64_t sim1_win_qx_bits;
    uint64_t sim1_win_qy_bits;

    uint64_t sim4_skip_rem;
    uint64_t sim4_expect_idx;
    uint64_t sim4_expect_n;
    int      sim4_watch_harv;
    int      sim4_expect_end_check;
    const uint8_t *sim4_win_chunk;
    uint64_t sim4_win_idx;
    uint64_t sim4_win_score_bits;
    uint64_t sim4_win_qx_bits;
    uint64_t sim4_win_qy_bits;
} FaAcRelTls;

static FaAcRelStats acr_stats;
static uint64_t acr_main_tid = 0;
static __thread __attribute__((tls_model("initial-exec"))) FaAcRelTls tls_acr;

static uint8_t *acr_stub_page = NULL;
static void *acr_orig_upd = NULL;
static void *acr_orig_mtv = NULL;
static void *acr_orig_harv = NULL;
static void *acr_orig_settgt = NULL;
static void *acr_orig_blend = NULL;

static inline int fa_acr_is_main_tid(void) {
    uint64_t tid = (uint64_t)(uintptr_t)&tls_acr;
    uint64_t m = __atomic_load_n(&acr_main_tid, __ATOMIC_RELAXED);
    if (__builtin_expect(m == 0ULL, 0)) {
        uint64_t zero = 0ULL;
        if (__atomic_compare_exchange_n(&acr_main_tid, &zero, tid, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            return 1;
        m = zero;
    }
    return tid == m;
}

static void fa_ac_relaxed_atfork_child(void) {
    memset(&tls_acr, 0, sizeof(tls_acr));
}

// ============================================================================
// Entry Wrappers (Modes 2 & 3)
// ============================================================================

typedef void (*acr_upd_fn)(void *);
typedef void (*acr_mtv_fn)(void *, uint64_t);
typedef uint8_t (*acr_harv_fn)(const void *, const void *);
typedef uint8_t (*acr_settgt_fn)(void *, void *, uint64_t, uint64_t, uint64_t);
typedef void (*acr_blend_fn)(const void *, void *);

static void fa_acr_wrap_upd(void *col) {
    if (!fa_acr_is_main_tid()) {
        __atomic_fetch_add(&acr_stats.other_tid, 1ULL, __ATOMIC_RELAXED);
        ((acr_upd_fn)acr_orig_upd)(col);
        return;
    }
    if (tls_acr.in_upd > 0) {
        acr_stats.rej_reent++;
        ((acr_upd_fn)acr_orig_upd)(col);
        return;
    }
    tls_acr.in_upd++;
    const uint8_t *c = (const uint8_t *)col;
    uintptr_t ab = 0, ae = 0, pb = 0, pe = 0;
    memcpy(&ab, c + fa_ac_relaxed.arms_beg_off, 8);
    memcpy(&ae, c + fa_ac_relaxed.arms_end_off, 8);
    memcpy(&pb, c + fa_ac_relaxed.prosp_beg_off, 8);
    memcpy(&pe, c + fa_ac_relaxed.prosp_end_off, 8);
    if (ae >= ab && fa_ac_relaxed.arm_stride) acr_stats.arms_sum += (ae - ab) / fa_ac_relaxed.arm_stride;
    if (pe >= pb && fa_ac_relaxed.prosp_slot_stride) acr_stats.prosp_sum += (pe - pb) / fa_ac_relaxed.prosp_slot_stride;
    uint64_t t0 = (cfg_ac_relaxed == 3) ? fa_acr_rdtsc() : 0ULL;
    ((acr_upd_fn)acr_orig_upd)(col);
    if (cfg_ac_relaxed == 3) acr_stats.upd_cyc += fa_acr_rdtsc() - t0;
    acr_stats.upd_calls++;
    tls_acr.in_upd--;
}

static void fa_acr_wrap_mtv(void *col, uint64_t idx) {
    if (!fa_acr_is_main_tid()) {
        __atomic_fetch_add(&acr_stats.other_tid, 1ULL, __ATOMIC_RELAXED);
        ((acr_mtv_fn)acr_orig_mtv)(col, idx);
        return;
    }
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    int site = 3;
    if (ra == fa_ac_relaxed.mtv_ret_init) site = 0;
    else if (ra == fa_ac_relaxed.mtv_ret_loop) site = 1;
    else if (ra == fa_ac_relaxed.mtv_ret_early0 || ra == fa_ac_relaxed.mtv_ret_earlyN ||
             ra == fa_ac_relaxed.mtv_ret_clean0 || ra == fa_ac_relaxed.mtv_ret_cleanN) site = 2;

    if (site == 1 && tls_acr.scan_active) {
        if (tls_acr.sim1_watch_harv && tls_acr.sim1_skip_rem == 0ULL) tls_acr.sim1_watch_harv = 0;
        if (tls_acr.sim4_watch_harv && tls_acr.sim4_skip_rem == 0ULL) tls_acr.sim4_watch_harv = 0;
    }

    const uint8_t *c = (const uint8_t *)col;
    uintptr_t b0 = 0, e0 = 0, b1 = 0, e1 = 0;
    memcpy(&b0, c + fa_ac_relaxed.prosp_beg_off, 8);
    memcpy(&e0, c + fa_ac_relaxed.prosp_end_off, 8);
    uint64_t n0 = (e0 >= b0) ? (e0 - b0) / fa_ac_relaxed.prosp_slot_stride : 0ULL;
    uint64_t t0 = (cfg_ac_relaxed == 3) ? fa_acr_rdtsc() : 0ULL;
    ((acr_mtv_fn)acr_orig_mtv)(col, idx);
    uint64_t dt = (cfg_ac_relaxed == 3) ? (fa_acr_rdtsc() - t0) : 0ULL;
    memcpy(&b1, c + fa_ac_relaxed.prosp_beg_off, 8);
    memcpy(&e1, c + fa_ac_relaxed.prosp_end_off, 8);
    uint64_t n1 = (e1 >= b1) ? (e1 - b1) / fa_ac_relaxed.prosp_slot_stride : 0ULL;

    acr_stats.mtv_calls[site]++;
    acr_stats.mtv_cyc[site] += dt;
    if (n0 > n1) {
        uint64_t er = n0 - n1;
        acr_stats.mtv_erase[site] += er;
        if (site == 1 && tls_acr.scan_active) {
            if (tls_acr.sim1_skip_rem > 0ULL) acr_stats.sim1_unexp_mtv_erase += er;
            if (tls_acr.sim4_skip_rem > 0ULL) acr_stats.sim4_unexp_mtv_erase += er;
        }
    }
}

static uint8_t fa_acr_wrap_harv(const void *arm, const void *proto) {
    if (!fa_acr_is_main_tid()) {
        __atomic_fetch_add(&acr_stats.other_tid, 1ULL, __ATOMIC_RELAXED);
        return ((acr_harv_fn)acr_orig_harv)(arm, proto);
    }
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    int site = 2;
    if (ra == fa_ac_relaxed.harv_ret1) site = 0;
    else if (ra == fa_ac_relaxed.harv_ret2) site = 1;
    if (tls_acr.scan_active && (site == 0 || site == 1)) {
        if (tls_acr.sim1_watch_harv) acr_stats.sim1_unexp_harv++;
        if (tls_acr.sim4_watch_harv) acr_stats.sim4_unexp_harv++;
    }
    uint64_t t0 = (cfg_ac_relaxed == 3) ? fa_acr_rdtsc() : 0ULL;
    uint8_t r = ((acr_harv_fn)acr_orig_harv)(arm, proto);
    uint64_t dt = (cfg_ac_relaxed == 3) ? (fa_acr_rdtsc() - t0) : 0ULL;
    acr_stats.harv_calls[site]++;
    acr_stats.harv_cyc[site] += dt;
    if (r) acr_stats.harv_true[site]++;
    return r;
}

static uint8_t fa_acr_wrap_settgt(void *arm, void *chunk, uint64_t pos, uint64_t lt, uint64_t rb) {
    if (!fa_acr_is_main_tid()) {
        __atomic_fetch_add(&acr_stats.other_tid, 1ULL, __ATOMIC_RELAXED);
        return ((acr_settgt_fn)acr_orig_settgt)(arm, chunk, pos, lt, rb);
    }
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    int site = 2;
    if (ra == fa_ac_relaxed.set_tgt_ret_sel) site = 0;
    else if (ra == fa_ac_relaxed.set_tgt_ret_retgt) site = 1;
    uint64_t t0 = fa_acr_rdtsc();
    uint8_t r = ((acr_settgt_fn)acr_orig_settgt)(arm, chunk, pos, lt, rb);
    uint64_t dt = fa_acr_rdtsc() - t0;
    acr_stats.settgt_calls[site]++;
    acr_stats.settgt_cyc[site] += dt;
    if (r) acr_stats.settgt_ok[site]++;
    return r;
}

static void fa_acr_wrap_blend(const void *blend, void *line) {
    if (!fa_acr_is_main_tid()) {
        __atomic_fetch_add(&acr_stats.other_tid, 1ULL, __ATOMIC_RELAXED);
        ((acr_blend_fn)acr_orig_blend)(blend, line);
        return;
    }
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    int site = 4;
    if (ra == fa_ac_relaxed.blend_ret_search) site = 0;
    else if (ra == fa_ac_relaxed.blend_ret_pass2) site = 1;
    else if (fa_ac_relaxed.blend_ret_focus && ra == fa_ac_relaxed.blend_ret_focus) site = 2;
    else if (fa_ac_relaxed.blend_ret_setup && ra == fa_ac_relaxed.blend_ret_setup) site = 3;

    const uint8_t *b = (const uint8_t *)blend;
    uintptr_t tb = 0, te = 0, fb = 0, fe = 0;
    memcpy(&tb, b + fa_ac_relaxed.blend_to_beg_off, 8);
    memcpy(&te, b + fa_ac_relaxed.blend_to_end_off, 8);
    memcpy(&fb, b + fa_ac_relaxed.blend_from_beg_off, 8);
    memcpy(&fe, b + fa_ac_relaxed.blend_from_end_off, 8);
    uint64_t nt = (te >= tb) ? (te - tb) >> 2 : 0ULL;
    uint64_t nf = (fe >= fb) ? (fe - fb) >> 2 : 0ULL;
    uint64_t n = (nt > nf) ? nt : nf;

    uint64_t t0 = fa_acr_rdtsc();
    ((acr_blend_fn)acr_orig_blend)(blend, line);
    uint64_t dt = fa_acr_rdtsc() - t0;

    acr_stats.blend_calls[site]++;
    acr_stats.blend_segs[site] += n;
    acr_stats.blend_cyc[site] += dt;
    acr_stats.blend_seg_hist[fa_acr_seg_bucket(n)]++;
}

// ============================================================================
// Mid-function Callbacks (Modes 2 & 3)
// ============================================================================

static int fa_acr_win_matches_frame(const FaAcRelaxedInfo *info,
                                    const uint8_t *rbp,
                                    const uint8_t *r13_chunk,
                                    const uint8_t *exp_chunk,
                                    uint64_t exp_idx,
                                    uint64_t exp_score_bits,
                                    uint64_t exp_qx_bits,
                                    uint64_t exp_qy_bits) {
    uint64_t f_idx = 0, f_sc = 0, f_qx = 0, f_qy = 0;
    memcpy(&f_idx, rbp + info->slot_best_idx, 8);
    memcpy(&f_sc,  rbp + info->slot_best_score, 8);
    memcpy(&f_qx,  rbp + info->slot_best_xy, 8);
    memcpy(&f_qy,  rbp + info->slot_best_xy + 8, 8);
    return r13_chunk == exp_chunk &&
           f_idx == exp_idx &&
           f_sc  == exp_score_bits &&
           f_qx  == exp_qx_bits &&
           f_qy  == exp_qy_bits;
}

static void fa_acr_on_scan_start(uint64_t n) {
    if (!fa_acr_is_main_tid()) return;
    tls_acr.scan_active = 1;
    tls_acr.scan_t0 = (cfg_ac_relaxed == 3) ? fa_acr_rdtsc() : 0ULL;
    tls_acr.sim1_skip_rem = 0;
    tls_acr.sim1_watch_harv = 0;
    tls_acr.sim4_skip_rem = 0;
    tls_acr.sim4_watch_harv = 0;
    tls_acr.sim4_expect_end_check = 0;
    acr_stats.scan_starts++;
    acr_stats.init_len_hist[fa_acr_len_bucket(n)]++;
}

static void fa_acr_on_scan_exit(uint64_t won, uint64_t rbp_val) {
    if (!fa_acr_is_main_tid() || !tls_acr.scan_active) return;
    if (cfg_ac_relaxed == 3) acr_stats.scan_cyc += fa_acr_rdtsc() - tls_acr.scan_t0;
    if (won) acr_stats.scan_won++;
    else acr_stats.scan_none++;
    if (tls_acr.sim1_skip_rem > 0ULL) acr_stats.sim1_early_exit++;
    if (tls_acr.sim4_skip_rem > 0ULL) acr_stats.sim4_early_exit++;
    if (cfg_ac_relaxed == 2 && tls_acr.sim4_expect_end_check) {
        const uint8_t *rbp = (const uint8_t *)rbp_val;
        if (fa_acr_win_matches_frame(&fa_ac_relaxed, rbp, (const uint8_t *)won,
                                     tls_acr.sim4_win_chunk, tls_acr.sim4_win_idx,
                                     tls_acr.sim4_win_score_bits, tls_acr.sim4_win_qx_bits,
                                     tls_acr.sim4_win_qy_bits)) {
            acr_stats.sim4_verified++;
        } else {
            acr_stats.sim4_bad_win++;
        }
    }
    tls_acr.scan_active = 0;
    tls_acr.sim1_skip_rem = 0;
    tls_acr.sim1_watch_harv = 0;
    tls_acr.sim4_skip_rem = 0;
    tls_acr.sim4_watch_harv = 0;
    tls_acr.sim4_expect_end_check = 0;
}

static void fa_acr_on_visit(uint64_t rbp_val, uint64_t r12_plat,
                            uint64_t r13_best, uint64_t r15_idx,
                            uint64_t rcx_beg, uint64_t rax_end,
                            uint64_t rdx_cnt) {
    if (!fa_acr_is_main_tid() || !tls_acr.scan_active) return;
    uint32_t saved_mxcsr = _mm_getcsr();

    const FaAcRelaxedInfo *info = &fa_ac_relaxed;
    const uint8_t *rbp = (const uint8_t *)rbp_val;
    const uint8_t *col = NULL;
    memcpy(&col, rbp + info->slot_col, 8);
    if (!col || !r12_plat || rax_end < rcx_beg) {
        _mm_setcsr(saved_mxcsr);
        return;
    }

    uint64_t rem = (rdx_cnt >= r15_idx) ? (rdx_cnt - r15_idx) : 0ULL;
    acr_stats.visits++;
    acr_stats.visit_len_hist[fa_acr_len_bucket(rem)]++;

    FaAcRelSnap sn;
    uint64_t regs[4] = { rax_end, rcx_beg, rdx_cnt, (uint64_t)(uintptr_t)col };
    fa_acr_fill_snap(info, rbp, col, (const uint8_t *)r12_plat, (const uint8_t *)r13_best, r15_idx, regs, &sn);

    // Classify current native candidate
    const uint8_t *cur_slot = (const uint8_t *)(sn.pbeg + r15_idx * info->prosp_slot_stride);
    const uint8_t *cur_ck = NULL;
    memcpy(&cur_ck, cur_slot + info->prosp_target_off, 8);
    int cur_act = FA_ACR_ACT_UNSUP_FP;
    if (cur_ck) {
        FaAcRelGeomIn g = sn.base_geom;
        memcpy(&g.px, cur_ck + info->chunk_pos_off, 8);
        memcpy(&g.py, cur_ck + info->chunk_pos_off + 8U, 8);
        memcpy(&g.ux, cur_ck + info->chunk_spd_off, 8);
        memcpy(&g.uy, cur_ck + info->chunk_spd_off + 8U, 8);
        memcpy(&g.chunk_proto, cur_ck + info->chunk_proto_off, 2);
        cur_act = fa_acr_classify_one(&g, NULL, NULL, NULL);
    }
    acr_stats.act_cnt[cur_act]++;

    const int is_shadow = (cfg_ac_relaxed == 2);

    // Mode 1 verification / advance
    if (tls_acr.sim1_skip_rem > 0ULL) {
        if (r15_idx != tls_acr.sim1_expect_idx || rdx_cnt != tls_acr.sim1_expect_n) {
            acr_stats.sim1_bad_idx++;
            tls_acr.sim1_skip_rem = 0ULL;
            tls_acr.sim1_watch_harv = 0;
        } else {
            if (cur_act != FA_ACR_ACT_OUT_APPROACH && cur_act != FA_ACR_ACT_IN_NOIMP) {
                acr_stats.sim1_unexp_act++;
            }
            if (is_shadow && !fa_acr_win_matches_frame(info, rbp, (const uint8_t *)r13_best,
                                                       tls_acr.sim1_win_chunk, tls_acr.sim1_win_idx,
                                                       tls_acr.sim1_win_score_bits, tls_acr.sim1_win_qx_bits,
                                                       tls_acr.sim1_win_qy_bits)) {
                acr_stats.sim1_bad_state++;
            }
            tls_acr.sim1_skip_rem--;
            tls_acr.sim1_expect_idx++;
            if (tls_acr.sim1_skip_rem == 0ULL) {
                acr_stats.sim1_verified++;
            }
        }
    } else if (rem >= 4ULL) {
        int rej = FA_ACR_REJ_NONE;
        uint64_t k = is_shadow ? fa_acr_avx2_prefix(info, &sn, 0, &rej, NULL)
                               : fa_acr_sim_prefix(info, &sn, 0, &rej, NULL);
        if (is_shadow) {
            int srej = FA_ACR_REJ_NONE;
            uint64_t sk = fa_acr_sim_prefix(info, &sn, 0, &srej, NULL);
            if (k != sk || rej != srej) acr_stats.sim1_avx_diff++;
        }
        acr_stats.sim1_calls++;
        if (rej != FA_ACR_REJ_NONE) acr_stats.sim1_rej[rej]++;
        if (k == 0ULL) {
            acr_stats.sim1_k0++;
        } else {
            acr_stats.sim1_consumed += k;
            if (k > 1ULL) acr_stats.sim1_mtv_skip += (k - 1ULL);
            tls_acr.sim1_skip_rem = k - 1ULL;
            tls_acr.sim1_expect_idx = r15_idx + 1ULL;
            tls_acr.sim1_expect_n = rdx_cnt;
            tls_acr.sim1_watch_harv = is_shadow;
            tls_acr.sim1_win_chunk = (const uint8_t *)r13_best;
            memcpy(&tls_acr.sim1_win_idx, rbp + info->slot_best_idx, 8);
            memcpy(&tls_acr.sim1_win_score_bits, rbp + info->slot_best_score, 8);
            memcpy(&tls_acr.sim1_win_qx_bits, rbp + info->slot_best_xy, 8);
            memcpy(&tls_acr.sim1_win_qy_bits, rbp + info->slot_best_xy + 8, 8);
            if (k == 1ULL) acr_stats.sim1_verified++;
        }
    }

    // Mode 4 verification / advance
    if (is_shadow && tls_acr.sim4_expect_end_check && tls_acr.sim4_skip_rem == 0ULL) {
        if (fa_acr_win_matches_frame(info, rbp, (const uint8_t *)r13_best,
                                     tls_acr.sim4_win_chunk, tls_acr.sim4_win_idx,
                                     tls_acr.sim4_win_score_bits, tls_acr.sim4_win_qx_bits,
                                     tls_acr.sim4_win_qy_bits)) {
            acr_stats.sim4_verified++;
        } else {
            acr_stats.sim4_bad_win++;
        }
        tls_acr.sim4_expect_end_check = 0;
    }

    if (tls_acr.sim4_skip_rem > 0ULL) {
        if (r15_idx != tls_acr.sim4_expect_idx || rdx_cnt != tls_acr.sim4_expect_n) {
            acr_stats.sim4_bad_idx++;
            tls_acr.sim4_skip_rem = 0ULL;
            tls_acr.sim4_watch_harv = 0;
            tls_acr.sim4_expect_end_check = 0;
        } else {
            tls_acr.sim4_skip_rem--;
            tls_acr.sim4_expect_idx++;
        }
    } else if (rem >= 4ULL) {
        int rej = FA_ACR_REJ_NONE;
        FaAcRelWinOut awin;
        uint64_t k = is_shadow ? fa_acr_avx2_prefix(info, &sn, 1, &rej, &awin)
                               : fa_acr_sim_prefix(info, &sn, 1, &rej, &awin);
        if (is_shadow) {
            int srej = FA_ACR_REJ_NONE;
            FaAcRelWinOut swin;
            uint64_t sk = fa_acr_sim_prefix(info, &sn, 1, &srej, &swin);
            if (k != sk || rej != srej || awin.updated != swin.updated ||
                (awin.updated && (awin.chunk != swin.chunk || awin.idx != swin.idx ||
                                  fa_acr_f64_bits(awin.score) != fa_acr_f64_bits(swin.score) ||
                                  fa_acr_f64_bits(awin.qx) != fa_acr_f64_bits(swin.qx) ||
                                  fa_acr_f64_bits(awin.qy) != fa_acr_f64_bits(swin.qy)))) {
                acr_stats.sim4_avx_diff++;
            }
        }
        acr_stats.sim4_calls++;
        if (rej != FA_ACR_REJ_NONE) acr_stats.sim4_rej[rej]++;
        if (k == 0ULL) {
            acr_stats.sim4_k0++;
        } else {
            acr_stats.sim4_consumed += k;
            if (k > 1ULL) acr_stats.sim4_mtv_skip += (k - 1ULL);
            tls_acr.sim4_skip_rem = k - 1ULL;
            tls_acr.sim4_expect_idx = r15_idx + 1ULL;
            tls_acr.sim4_expect_n = rdx_cnt;
            tls_acr.sim4_watch_harv = is_shadow;
            if (is_shadow) {
                tls_acr.sim4_expect_end_check = 1;
                if (awin.updated) {
                    tls_acr.sim4_win_chunk      = awin.chunk;
                    tls_acr.sim4_win_idx        = awin.idx;
                    tls_acr.sim4_win_score_bits = fa_acr_f64_bits(awin.score);
                    tls_acr.sim4_win_qx_bits    = fa_acr_f64_bits(awin.qx);
                    tls_acr.sim4_win_qy_bits    = fa_acr_f64_bits(awin.qy);
                } else {
                    tls_acr.sim4_win_chunk = (const uint8_t *)r13_best;
                    memcpy(&tls_acr.sim4_win_idx, rbp + info->slot_best_idx, 8);
                    memcpy(&tls_acr.sim4_win_score_bits, rbp + info->slot_best_score, 8);
                    memcpy(&tls_acr.sim4_win_qx_bits, rbp + info->slot_best_xy, 8);
                    memcpy(&tls_acr.sim4_win_qy_bits, rbp + info->slot_best_xy + 8, 8);
                }
            }
        }
    }

    _mm_setcsr(saved_mxcsr);
}

// ============================================================================
// Near-mmap RX stub emitter & installer (with full rollback)
// ============================================================================

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   pos;
    int      oom;
} FaAcEmit;

static inline void acr_u8(FaAcEmit *e, uint8_t b) {
    if (e->pos + 1U > e->cap) { e->oom = 1; return; }
    e->buf[e->pos++] = b;
}
static inline void acr_u32(FaAcEmit *e, uint32_t v) {
    if (e->pos + 4U > e->cap) { e->oom = 1; return; }
    memcpy(e->buf + e->pos, &v, 4);
    e->pos += 4U;
}
static inline void acr_u64(FaAcEmit *e, uint64_t v) {
    if (e->pos + 8U > e->cap) { e->oom = 1; return; }
    memcpy(e->buf + e->pos, &v, 8);
    e->pos += 8U;
}
static inline void acr_bytes(FaAcEmit *e, const void *src, size_t n) {
    if (e->pos + n > e->cap) { e->oom = 1; return; }
    memcpy(e->buf + e->pos, src, n);
    e->pos += n;
}
static inline uintptr_t acr_pc(const FaAcEmit *e) { return (uintptr_t)(e->buf + e->pos); }
static inline void acr_align16(FaAcEmit *e) { while (e->pos & 15U) acr_u8(e, 0x90); }
static inline void acr_jmp_abs(FaAcEmit *e, uintptr_t target) {
    int64_t rel = (int64_t)target - (int64_t)(acr_pc(e) + 5U);
    if (rel >= INT32_MIN && rel <= INT32_MAX) {
        acr_u8(e, 0xe9);
        acr_u32(e, (uint32_t)(int32_t)rel);
    } else {
        acr_bytes(e, "\xff\x25\x00\x00\x00\x00", 6);
        acr_u64(e, (uint64_t)target);
    }
}
static inline void acr_call_fn(FaAcEmit *e, uintptr_t target) {
    acr_bytes(e, "\x48\xb8", 2);
    acr_u64(e, (uint64_t)target);
    acr_bytes(e, "\xff\xd0", 2);
}

static void acr_emit_save_ctx(FaAcEmit *e) {
    acr_u8(e, 0x9c);                               // pushfq
    acr_u8(e, 0x53);                               // push rbx
    acr_bytes(e, "\x48\x89\xe3", 3);               // mov rbx, rsp
    acr_bytes(e, "\x48\x83\xe4\xf0", 4);           // and rsp, -16
    acr_bytes(e, "\x48\x81\xec\x00\x01\x00\x00", 7); // sub rsp, 0x100
    for (int i = 0; i < 8; i++) {
        acr_bytes(e, "\x0f\x29", 2);
        acr_u8(e, (uint8_t)(0x44U | ((uint8_t)i << 3)));
        acr_u8(e, 0x24);
        acr_u8(e, (uint8_t)(i * 16));
    }
    acr_bytes(e, "\x48\x89\x84\x24\x80\x00\x00\x00", 8);
    acr_bytes(e, "\x48\x89\x8c\x24\x88\x00\x00\x00", 8);
    acr_bytes(e, "\x48\x89\x94\x24\x90\x00\x00\x00", 8);
    acr_bytes(e, "\x48\x89\xb4\x24\x98\x00\x00\x00", 8);
    acr_bytes(e, "\x48\x89\xbc\x24\xa0\x00\x00\x00", 8);
    acr_bytes(e, "\x4c\x89\x84\x24\xa8\x00\x00\x00", 8);
    acr_bytes(e, "\x4c\x89\x8c\x24\xb0\x00\x00\x00", 8);
    acr_bytes(e, "\x4c\x89\x94\x24\xb8\x00\x00\x00", 8);
    acr_bytes(e, "\x4c\x89\x9c\x24\xc0\x00\x00\x00", 8);
}

static void acr_emit_restore_ctx(FaAcEmit *e) {
    acr_bytes(e, "\x48\x8b\x84\x24\x80\x00\x00\x00", 8);
    acr_bytes(e, "\x48\x8b\x8c\x24\x88\x00\x00\x00", 8);
    acr_bytes(e, "\x48\x8b\x94\x24\x90\x00\x00\x00", 8);
    acr_bytes(e, "\x48\x8b\xb4\x24\x98\x00\x00\x00", 8);
    acr_bytes(e, "\x48\x8b\xbc\x24\xa0\x00\x00\x00", 8);
    acr_bytes(e, "\x4c\x8b\x84\x24\xa8\x00\x00\x00", 8);
    acr_bytes(e, "\x4c\x8b\x8c\x24\xb0\x00\x00\x00", 8);
    acr_bytes(e, "\x4c\x8b\x94\x24\xb8\x00\x00\x00", 8);
    acr_bytes(e, "\x4c\x8b\x9c\x24\xc0\x00\x00\x00", 8);
    for (int i = 0; i < 8; i++) {
        acr_bytes(e, "\x0f\x28", 2);
        acr_u8(e, (uint8_t)(0x44U | ((uint8_t)i << 3)));
        acr_u8(e, 0x24);
        acr_u8(e, (uint8_t)(i * 16));
    }
    acr_bytes(e, "\x48\x89\xdc", 3);               // mov rsp, rbx
    acr_u8(e, 0x5b);                               // pop rbx
    acr_u8(e, 0x9d);                               // popfq
}

// Lean live bridge for Modes 1 & 4 (single site: visit_addr).
static uintptr_t acr_emit_live_stub(FaAcEmit *e,
                                    const uint8_t *visit_orig, size_t visit_len,
                                    uintptr_t visit_resume, uintptr_t loop_inc_addr,
                                    int is_mode4, uintptr_t helper_fn) {
    acr_align16(e);
    uintptr_t stub = acr_pc(e);

    // Fast inline remaining-count guard before saving anything (r11/flags dead at visit_addr)
    acr_bytes(e, "\x4c\x39\xfa", 3);               // cmp rdx, r15
    acr_bytes(e, "\x0f\x86", 2);                   // jbe .replay (rel32)
    size_t j_replay1 = e->pos;
    acr_u32(e, 0);
    acr_bytes(e, "\x49\x89\xd3", 3);               // mov r11, rdx
    acr_bytes(e, "\x4d\x29\xfb", 3);               // sub r11, r15
    acr_bytes(e, "\x49\x83\xfb\x04", 4);           // cmp r11, 4
    acr_bytes(e, "\x0f\x82", 2);                   // jb .replay (rel32)
    size_t j_replay2 = e->pos;
    acr_u32(e, 0);

    // Save minimal live caller-saved state: rbx (saved rsp), rax, rcx, rdx, r10, xmm4
    acr_u8(e, 0x53);                               // push rbx
    acr_bytes(e, "\x48\x89\xe3", 3);               // mov rbx, rsp
    acr_bytes(e, "\x48\x83\xe4\xf0", 4);           // and rsp, -16
    acr_bytes(e, "\x48\x83\xec\x60", 4);           // sub rsp, 0x60
    acr_bytes(e, "\x48\x89\x04\x24", 4);           // mov [rsp+0x00], rax (prosp_end)
    acr_bytes(e, "\x48\x89\x4c\x24\x08", 5);       // mov [rsp+0x08], rcx (prosp_beg)
    acr_bytes(e, "\x48\x89\x54\x24\x10", 5);       // mov [rsp+0x10], rdx (count)
    acr_bytes(e, "\x4c\x89\x54\x24\x18", 5);       // mov [rsp+0x18], r10 (col)
    acr_bytes(e, "\x0f\x29\x64\x24\x20", 5);       // movaps [rsp+0x20], xmm4 (head)

    // Args: rdi=rbp, rsi=r12, rdx=r13, rcx=r15, r8=rsp (regs), [r9=rsp+0x30 (out_win)]
    acr_bytes(e, "\x48\x89\xef", 3);               // mov rdi, rbp
    acr_bytes(e, "\x4c\x89\xe6", 3);               // mov rsi, r12
    acr_bytes(e, "\x4c\x89\xea", 3);               // mov rdx, r13
    acr_bytes(e, "\x4c\x89\xf9", 3);               // mov rcx, r15
    acr_bytes(e, "\x49\x89\xe0", 3);               // mov r8, rsp
    if (is_mode4) {
        acr_bytes(e, "\x4c\x8d\x4c\x24\x30", 5);   // lea r9, [rsp+0x30]
    }
    acr_call_fn(e, helper_fn);

    acr_bytes(e, "\x48\x85\xc0", 3);               // test rax, rax
    acr_bytes(e, "\x0f\x84", 2);                   // jz .restore_replay (rel32)
    size_t j_zero = e->pos;
    acr_u32(e, 0);

    // Progress path: k > 0 -> r15 = r15 + k - 1; [r13 = out_win.chunk]; restore r10; jmp loop_inc_addr
    acr_bytes(e, "\x4d\x8d\x7c\x07\xff", 5);       // lea r15, [r15+rax-1]
    if (is_mode4) {
        acr_bytes(e, "\x4c\x8b\x6c\x24\x30", 5);   // mov r13, [rsp+0x30]
    }
    acr_bytes(e, "\x4c\x8b\x54\x24\x18", 5);       // mov r10, [rsp+0x18]
    acr_bytes(e, "\x48\x89\xdc", 3);               // mov rsp, rbx
    acr_u8(e, 0x5b);                               // pop rbx
    acr_jmp_abs(e, loop_inc_addr);

    // .restore_replay:
    size_t lbl_restore = e->pos;
    {
        int32_t d_zero = (int32_t)(lbl_restore - (j_zero + 4U));
        memcpy(e->buf + j_zero, &d_zero, 4);
    }
    acr_bytes(e, "\x48\x8b\x04\x24", 4);           // mov rax, [rsp+0x00]
    acr_bytes(e, "\x48\x8b\x4c\x24\x08", 5);       // mov rcx, [rsp+0x08]
    acr_bytes(e, "\x48\x8b\x54\x24\x10", 5);       // mov rdx, [rsp+0x10]
    acr_bytes(e, "\x4c\x8b\x54\x24\x18", 5);       // mov r10, [rsp+0x18]
    acr_bytes(e, "\x0f\x28\x64\x24\x20", 5);       // movaps xmm4, [rsp+0x20]
    acr_bytes(e, "\x48\x89\xdc", 3);               // mov rsp, rbx
    acr_u8(e, 0x5b);                               // pop rbx

    // .replay:
    size_t lbl_replay = e->pos;
    {
        int32_t d1 = (int32_t)(lbl_replay - (j_replay1 + 4U));
        int32_t d2 = (int32_t)(lbl_replay - (j_replay2 + 4U));
        memcpy(e->buf + j_replay1, &d1, 4);
        memcpy(e->buf + j_replay2, &d2, 4);
    }
    acr_bytes(e, visit_orig, visit_len);
    acr_jmp_abs(e, visit_resume);

    return stub;
}

static uint8_t *fa_acr_alloc_near(uintptr_t anchor) {
    const uintptr_t step = 16ULL << 20;
    const uintptr_t max_off = 1792ULL << 20;
    for (uintptr_t off = step; off <= max_off; off += step) {
        uintptr_t cand[2] = { anchor + off, (anchor > off) ? (anchor - off) : 0ULL };
        for (int i = 0; i < 2; i++) {
            if (cand[i] < 0x10000ULL) continue;
            void *p = mmap((void *)(cand[i] & ~4095ULL), 4096U,
                           PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (p != MAP_FAILED) return (uint8_t *)p;
        }
    }
    return NULL;
}

static int fa_acr_patch_bytes(uintptr_t addr, const uint8_t *bytes, size_t len) {
    uintptr_t pg = addr & ~4095ULL;
    size_t plen = (((addr + len) + 4095ULL) & ~4095ULL) - pg;
    fa_hook_expect(addr, len, FA_HOOK_PATCH);
    if (!fa_hook_unprotect(addr, (void *)pg, plen, PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
    memcpy((void *)addr, bytes, len);
    (void)mprotect((void *)pg, plen, PROT_READ | PROT_EXEC);
    __builtin___clear_cache((char *)addr, (char *)(addr + len));
    return 1;
}

static int fa_acr_patch_rel32_jmp(uintptr_t addr, size_t site_len, uintptr_t target) {
    if (site_len < 5U || site_len > 16U) return 0;
    int64_t rel = (int64_t)target - (int64_t)(addr + 5U);
    if (rel < INT32_MIN || rel > INT32_MAX) return 0;
    uint8_t patch[16];
    patch[0] = 0xe9;
    int32_t r32 = (int32_t)rel;
    memcpy(patch + 1, &r32, 4);
    for (size_t i = 5U; i < site_len; i++) patch[i] = 0x90;
    return fa_acr_patch_bytes(addr, patch, site_len);
}

static void install_ac_relaxed_detour(void) {
    const FaAcRelaxedInfo *info = &fa_ac_relaxed;
    if (!cfg_target_proc || cfg_ac_relaxed < 1 || cfg_ac_relaxed > 4 || !info->valid) {
        ac_relaxed_inactive_reason = 2U;
        return;
    }

    // Modes 1, 2, 4 require CPUID AVX2 + OSXSAVE + XCR0 XMM/YMM
    if (cfg_ac_relaxed != 3 && !fa_acr_has_avx2_os(0)) {
        ac_relaxed_inactive_reason = 4U;
        return;
    }

    // Live Modes 1 & 4: patch ONLY visit_addr (zero entry wrappers, zero counters)
    if (cfg_ac_relaxed == 1 || cfg_ac_relaxed == 4) {
        if (memcmp((const void *)info->visit_addr, info->visit_orig, info->visit_len) != 0) {
            ac_relaxed_inactive_reason = 3U;
            return;
        }
        uint8_t *page = fa_acr_alloc_near(info->visit_addr);
        if (!page) {
            ac_relaxed_inactive_reason = 3U;
            return;
        }
        memset(page, 0xcc, 4096U);
        FaAcEmit e = { page, 4096U, 0, 0 };
        uintptr_t fn = (cfg_ac_relaxed == 4) ? (uintptr_t)&fa_acr_live_m4 : (uintptr_t)&fa_acr_live_m1;
        uintptr_t stub = acr_emit_live_stub(&e, info->visit_orig, info->visit_len,
                                            info->visit_resume, info->loop_inc_addr,
                                            cfg_ac_relaxed == 4, fn);
        if (e.oom || mprotect(page, 4096U, PROT_READ | PROT_EXEC) != 0) {
            munmap(page, 4096U);
            ac_relaxed_inactive_reason = 3U;
            return;
        }
        __builtin___clear_cache((char *)page, (char *)(page + e.pos));
        if (!fa_acr_patch_rel32_jmp(info->visit_addr, info->visit_len, stub)) {
            munmap(page, 4096U);
            ac_relaxed_inactive_reason = 3U;
            return;
        }
        acr_stub_page = page;
        ac_relaxed_active = 1;
        return;
    }

    // Modes 2 (shadow) & 3 (discovery counters)
    if (memcmp((const void *)info->start_addr, info->start_orig, info->start_len) != 0 ||
        memcmp((const void *)info->visit_addr, info->visit_orig, info->visit_len) != 0 ||
        memcmp((const void *)info->exit_addr,  info->exit_orig,  info->exit_len)  != 0) {
        ac_relaxed_inactive_reason = 3U;
        return;
    }

    uint8_t *page = fa_acr_alloc_near(info->visit_addr);
    if (!page) {
        ac_relaxed_inactive_reason = 3U;
        return;
    }
    memset(page, 0xcc, 4096U);
    FaAcEmit e = { page, 4096U, 0, 0 };

    // Stub 1: start_addr -> fa_acr_on_scan_start(rdx)
    uintptr_t start_stub = acr_pc(&e);
    acr_emit_save_ctx(&e);
    acr_bytes(&e, "\x48\x89\xd7", 3); // mov rdi, rdx
    acr_call_fn(&e, (uintptr_t)&fa_acr_on_scan_start);
    acr_emit_restore_ctx(&e);
    acr_bytes(&e, info->start_orig, info->start_len);
    acr_jmp_abs(&e, info->start_resume);

    // Stub 2: visit_addr -> fa_acr_on_visit(rbp, r12, r13, r15, rcx, rax, rdx)
    acr_align16(&e);
    uintptr_t visit_stub = acr_pc(&e);
    acr_emit_save_ctx(&e);
    acr_bytes(&e, "\x48\x89\xef", 3); // mov rdi, rbp
    acr_bytes(&e, "\x4c\x89\xe6", 3); // mov rsi, r12
    acr_bytes(&e, "\x4c\x89\xea", 3); // mov rdx, r13
    acr_bytes(&e, "\x4c\x89\xf9", 3); // mov rcx, r15
    acr_bytes(&e, "\x4c\x8b\x84\x24\x88\x00\x00\x00", 8); // mov r8, [rsp+0x88] (saved rcx)
    acr_bytes(&e, "\x4c\x8b\x8c\x24\x80\x00\x00\x00", 8); // mov r9, [rsp+0x80] (saved rax)
    acr_bytes(&e, "\x48\x83\xec\x10", 4);                 // sub rsp, 16 (keep 16B aligned)
    acr_bytes(&e, "\x4c\x8b\x94\x24\xa0\x00\x00\x00", 8); // mov r10, [rsp+0x90+0x10] (saved rdx)
    acr_bytes(&e, "\x4c\x89\x14\x24", 4);                 // mov [rsp], r10
    acr_call_fn(&e, (uintptr_t)&fa_acr_on_visit);
    acr_bytes(&e, "\x48\x83\xc4\x10", 4);                 // add rsp, 16
    acr_emit_restore_ctx(&e);
    acr_bytes(&e, info->visit_orig, info->visit_len);
    acr_jmp_abs(&e, info->visit_resume);

    // Stub 3: exit_addr -> fa_acr_on_scan_exit(r13, rbp)
    acr_align16(&e);
    uintptr_t exit_stub = acr_pc(&e);
    acr_emit_save_ctx(&e);
    acr_bytes(&e, "\x4c\x89\xef", 3); // mov rdi, r13
    acr_bytes(&e, "\x48\x89\xee", 3); // mov rsi, rbp
    acr_call_fn(&e, (uintptr_t)&fa_acr_on_scan_exit);
    acr_emit_restore_ctx(&e);
    acr_bytes(&e, "\x4d\x85\xed", 3); // test r13, r13
    acr_bytes(&e, "\x0f\x84", 2);
    size_t j_zero = e.pos;
    acr_u32(&e, 0);
    acr_jmp_abs(&e, info->exit_nonzero);
    size_t lbl_zero = e.pos;
    int32_t d_zero = (int32_t)(lbl_zero - (j_zero + 4U));
    memcpy(e.buf + j_zero, &d_zero, 4);
    acr_jmp_abs(&e, info->exit_zero);

    if (e.oom || mprotect(page, 4096U, PROT_READ | PROT_EXEC) != 0) {
        munmap(page, 4096U);
        ac_relaxed_inactive_reason = 3U;
        return;
    }
    __builtin___clear_cache((char *)page, (char *)(page + e.pos));

    uint8_t orig_upd[14], orig_mtv[14], orig_harv[14], orig_settgt[14], orig_blend[14];
    memcpy(orig_upd,  (const void *)info->upd_addr,  14);
    memcpy(orig_mtv,  (const void *)info->mtv_addr,  14);
    memcpy(orig_harv, (const void *)info->harv_addr, 14);
    const int do_extra = (cfg_ac_relaxed == 3);
    if (do_extra) {
        memcpy(orig_settgt, (const void *)info->set_tgt_addr, 14);
        if (info->blend_valid) memcpy(orig_blend, (const void *)info->blend_addr, 14);
    }

    acr_orig_upd  = fa_build_trampoline(info->upd_addr,  info->upd_len);
    acr_orig_mtv  = fa_build_trampoline(info->mtv_addr,  info->mtv_len);
    acr_orig_harv = fa_build_trampoline(info->harv_addr, info->harv_len);
    if (do_extra) {
        acr_orig_settgt = fa_build_trampoline(info->set_tgt_addr, info->set_tgt_len);
        if (info->blend_valid) {
            acr_orig_blend = fa_build_trampoline(info->blend_addr, info->blend_len);
        }
    }

    int tr_ok = acr_orig_upd && acr_orig_mtv && acr_orig_harv &&
                (!do_extra || (acr_orig_settgt && (!info->blend_valid || acr_orig_blend)));
    if (!tr_ok) {
        munmap(page, 4096U);
        ac_relaxed_inactive_reason = 3U;
        return;
    }

    memset(&acr_stats, 0, sizeof(acr_stats));
    acr_main_tid = 0;

    int p_upd = 0, p_mtv = 0, p_harv = 0, p_settgt = 0, p_blend = 0;
    int p_start = 0, p_visit = 0, p_exit = 0;
    if ((p_upd    = fa_patch_entry_jmp(info->upd_addr,     (void *)&fa_acr_wrap_upd)) &&
        (p_mtv    = fa_patch_entry_jmp(info->mtv_addr,     (void *)&fa_acr_wrap_mtv)) &&
        (p_harv   = fa_patch_entry_jmp(info->harv_addr,    (void *)&fa_acr_wrap_harv)) &&
        (!do_extra || (p_settgt = fa_patch_entry_jmp(info->set_tgt_addr, (void *)&fa_acr_wrap_settgt))) &&
        (!do_extra || !info->blend_valid || (p_blend = fa_patch_entry_jmp(info->blend_addr, (void *)&fa_acr_wrap_blend))) &&
        (p_start  = fa_acr_patch_rel32_jmp(info->start_addr, info->start_len, start_stub)) &&
        (p_visit  = fa_acr_patch_rel32_jmp(info->visit_addr, info->visit_len, visit_stub)) &&
        (p_exit   = fa_acr_patch_rel32_jmp(info->exit_addr,  info->exit_len,  exit_stub))) {
        acr_stub_page = page;
        ac_relaxed_active = 1;
        return;
    }

    if (p_exit)   fa_acr_patch_bytes(info->exit_addr,  info->exit_orig,  info->exit_len);
    if (p_visit)  fa_acr_patch_bytes(info->visit_addr, info->visit_orig, info->visit_len);
    if (p_start)  fa_acr_patch_bytes(info->start_addr, info->start_orig, info->start_len);
    if (p_blend)  fa_acr_patch_bytes(info->blend_addr, orig_blend, 14);
    if (p_settgt) fa_acr_patch_bytes(info->set_tgt_addr, orig_settgt, 14);
    if (p_harv)   fa_acr_patch_bytes(info->harv_addr,  orig_harv,  14);
    if (p_mtv)    fa_acr_patch_bytes(info->mtv_addr,   orig_mtv,   14);
    if (p_upd)    fa_acr_patch_bytes(info->upd_addr,    orig_upd,   14);
    munmap(page, 4096U);
    ac_relaxed_inactive_reason = 3U;
}

static void fa_ac_relaxed_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    if (!ac_relaxed_active) {
        snprintf(buf, cap, "[FA AC_RELAXED] inactive req=%d reason=%u valid=%d err=%u bv=%d berr=%u\n",
                 cfg_ac_relaxed, (unsigned)ac_relaxed_inactive_reason,
                 (int)fa_ac_relaxed.valid, (unsigned)fa_ac_relaxed.fail_step,
                 (int)fa_ac_relaxed.blend_valid, (unsigned)fa_ac_relaxed.blend_fail_step);
        return;
    }
    if (cfg_ac_relaxed == 1 || cfg_ac_relaxed == 4) {
        snprintf(buf, cap, "[FA AC_LIVE] active mode=%d site=0x%lx loop_inc=0x%lx\n",
                 cfg_ac_relaxed,
                 (unsigned long)fa_ac_relaxed.visit_addr,
                 (unsigned long)fa_ac_relaxed.loop_inc_addr);
        return;
    }
    const FaAcRelStats *s = &acr_stats;
    if (cfg_ac_relaxed == 2) {
        int n = snprintf(buf, cap,
            "[FA AC_SHADOW] upd=%lu scans=%lu visits=%lu reent=%lu other_tid=%lu\n"
            "[FA AC_SHADOW] m1: calls=%lu k0=%lu cons=%lu(%.1f%%) mtv_skip=%lu verified=%lu avx_diff=%lu bad_state=%lu unexp_act=%lu unexp_harv=%lu unexp_er=%lu early_exit=%lu bad_idx=%lu\n"
            "[FA AC_SHADOW] m4: calls=%lu k0=%lu cons=%lu(%.1f%%) mtv_skip=%lu verified=%lu avx_diff=%lu bad_win=%lu unexp_harv=%lu unexp_er=%lu early_exit=%lu bad_idx=%lu\n",
            (unsigned long)s->upd_calls, (unsigned long)s->scan_starts, (unsigned long)s->visits,
            (unsigned long)s->rej_reent, (unsigned long)s->other_tid,
            (unsigned long)s->sim1_calls, (unsigned long)s->sim1_k0, (unsigned long)s->sim1_consumed,
            s->visits ? (100.0 * (double)s->sim1_consumed / (double)s->visits) : 0.0,
            (unsigned long)s->sim1_mtv_skip, (unsigned long)s->sim1_verified,
            (unsigned long)s->sim1_avx_diff, (unsigned long)s->sim1_bad_state,
            (unsigned long)s->sim1_unexp_act, (unsigned long)s->sim1_unexp_harv,
            (unsigned long)s->sim1_unexp_mtv_erase, (unsigned long)s->sim1_early_exit,
            (unsigned long)s->sim1_bad_idx,
            (unsigned long)s->sim4_calls, (unsigned long)s->sim4_k0, (unsigned long)s->sim4_consumed,
            s->visits ? (100.0 * (double)s->sim4_consumed / (double)s->visits) : 0.0,
            (unsigned long)s->sim4_mtv_skip, (unsigned long)s->sim4_verified,
            (unsigned long)s->sim4_avx_diff, (unsigned long)s->sim4_bad_win,
            (unsigned long)s->sim4_unexp_harv, (unsigned long)s->sim4_unexp_mtv_erase,
            (unsigned long)s->sim4_early_exit, (unsigned long)s->sim4_bad_idx);
        if (n > 0 && (size_t)n >= cap) buf[cap - 1U] = '\0';
        return;
    }

    uint64_t harv_tot_c = s->harv_cyc[0] + s->harv_cyc[1] + s->harv_cyc[2];
    uint64_t st_tot_c = s->settgt_cyc[0] + s->settgt_cyc[1] + s->settgt_cyc[2];
    uint64_t bl_tot_c = s->blend_cyc[0] + s->blend_cyc[1] + s->blend_cyc[2] + s->blend_cyc[3] + s->blend_cyc[4];
    int n = snprintf(buf, cap,
        "[FA AC_SCAN] upd=%lu cyc=%lu arms=%lu prosp=%lu scans=%lu(won=%lu,none=%lu,cyc=%lu) visits=%lu reent=%lu other_tid=%lu\n"
        "[FA AC_SCAN] cyc_pct: scan=%.1f%% mtv_init=%.1f%% mtv_loop=%.1f%% mtv_clean=%.1f%% harv=%.1f%% settgt=%.1f%% blend=%.1f%%\n"
        "[FA AC_SCAN] init_len: 1=%lu 2=%lu 3=%lu 4-7=%lu 8-15=%lu 16-31=%lu 32+=%lu\n"
        "[FA AC_SCAN] visit_len: 1=%lu 2=%lu 3=%lu 4-7=%lu 8-15=%lu 16-31=%lu 32+=%lu\n"
        "[FA AC_SCAN] act: out_app=%lu out_er=%lu in_no=%lu in_same=%lu in_harv=%lu unsup_fp=%lu\n"
        "[FA AC_SCAN] sim1: calls=%lu k0=%lu cons=%lu(%.1f%%) mtv_skip=%lu unexp_act=%lu early_exit=%lu bad_idx=%lu unexp_er=%lu\n"
        "[FA AC_SCAN] sim1_rej: rng=%lu nul=%lu own=%lu plt=%lu res=%lu fmiss=%lu flong=%lu cbwe=%lu fp=%lu\n"
        "[FA AC_SCAN] sim4: calls=%lu k0=%lu cons=%lu(%.1f%%) mtv_skip=%lu\n"
        "[FA AC_SCAN] mtv: init=%lu(er=%lu) loop=%lu(er=%lu) clean=%lu(er=%lu) other=%lu\n"
        "[FA AC_SCAN] harv: c1=%lu(t=%lu) c2=%lu(t=%lu) settgt: sel=%lu(ok=%lu) retgt=%lu(ok=%lu)\n"
        "[FA AC_SCAN] blend: srch=%lu(s=%lu) p2=%lu(s=%lu) foc=%lu(s=%lu) set=%lu(s=%lu) oth=%lu(s=%lu) seg_h: 0=%lu 1-3=%lu 4-7=%lu 8-15=%lu 16-31=%lu 32+=%lu\n",
        (unsigned long)s->upd_calls, (unsigned long)s->upd_cyc,
        (unsigned long)s->arms_sum, (unsigned long)s->prosp_sum,
        (unsigned long)s->scan_starts, (unsigned long)s->scan_won,
        (unsigned long)s->scan_none, (unsigned long)s->scan_cyc,
        (unsigned long)s->visits, (unsigned long)s->rej_reent, (unsigned long)s->other_tid,
        s->upd_cyc ? (100.0 * (double)s->scan_cyc / (double)s->upd_cyc) : 0.0,
        s->upd_cyc ? (100.0 * (double)s->mtv_cyc[0] / (double)s->upd_cyc) : 0.0,
        s->upd_cyc ? (100.0 * (double)s->mtv_cyc[1] / (double)s->upd_cyc) : 0.0,
        s->upd_cyc ? (100.0 * (double)s->mtv_cyc[2] / (double)s->upd_cyc) : 0.0,
        s->upd_cyc ? (100.0 * (double)harv_tot_c / (double)s->upd_cyc) : 0.0,
        s->upd_cyc ? (100.0 * (double)st_tot_c / (double)s->upd_cyc) : 0.0,
        s->upd_cyc ? (100.0 * (double)bl_tot_c / (double)s->upd_cyc) : 0.0,
        (unsigned long)s->init_len_hist[0], (unsigned long)s->init_len_hist[1],
        (unsigned long)s->init_len_hist[2], (unsigned long)s->init_len_hist[3],
        (unsigned long)s->init_len_hist[4], (unsigned long)s->init_len_hist[5],
        (unsigned long)s->init_len_hist[6],
        (unsigned long)s->visit_len_hist[0], (unsigned long)s->visit_len_hist[1],
        (unsigned long)s->visit_len_hist[2], (unsigned long)s->visit_len_hist[3],
        (unsigned long)s->visit_len_hist[4], (unsigned long)s->visit_len_hist[5],
        (unsigned long)s->visit_len_hist[6],
        (unsigned long)s->act_cnt[0], (unsigned long)s->act_cnt[1],
        (unsigned long)s->act_cnt[2], (unsigned long)s->act_cnt[3],
        (unsigned long)s->act_cnt[4], (unsigned long)s->act_cnt[5],
        (unsigned long)s->sim1_calls, (unsigned long)s->sim1_k0,
        (unsigned long)s->sim1_consumed,
        s->visits ? (100.0 * (double)s->sim1_consumed / (double)s->visits) : 0.0,
        (unsigned long)s->sim1_mtv_skip,
        (unsigned long)s->sim1_unexp_act, (unsigned long)s->sim1_early_exit,
        (unsigned long)s->sim1_bad_idx, (unsigned long)s->sim1_unexp_mtv_erase,
        (unsigned long)s->sim1_rej[1], (unsigned long)s->sim1_rej[2],
        (unsigned long)s->sim1_rej[3], (unsigned long)s->sim1_rej[4],
        (unsigned long)s->sim1_rej[5], (unsigned long)s->sim1_rej[6],
        (unsigned long)s->sim1_rej[7], (unsigned long)s->sim1_rej[8],
        (unsigned long)s->sim1_rej[9],
        (unsigned long)s->sim4_calls, (unsigned long)s->sim4_k0,
        (unsigned long)s->sim4_consumed,
        s->visits ? (100.0 * (double)s->sim4_consumed / (double)s->visits) : 0.0,
        (unsigned long)s->sim4_mtv_skip,
        (unsigned long)s->mtv_calls[0], (unsigned long)s->mtv_erase[0],
        (unsigned long)s->mtv_calls[1], (unsigned long)s->mtv_erase[1],
        (unsigned long)s->mtv_calls[2], (unsigned long)s->mtv_erase[2],
        (unsigned long)s->mtv_calls[3],
        (unsigned long)s->harv_calls[0], (unsigned long)s->harv_true[0],
        (unsigned long)s->harv_calls[1], (unsigned long)s->harv_true[1],
        (unsigned long)s->settgt_calls[0], (unsigned long)s->settgt_ok[0],
        (unsigned long)s->settgt_calls[1], (unsigned long)s->settgt_ok[1],
        (unsigned long)s->blend_calls[0], (unsigned long)s->blend_segs[0],
        (unsigned long)s->blend_calls[1], (unsigned long)s->blend_segs[1],
        (unsigned long)s->blend_calls[2], (unsigned long)s->blend_segs[2],
        (unsigned long)s->blend_calls[3], (unsigned long)s->blend_segs[3],
        (unsigned long)s->blend_calls[4], (unsigned long)s->blend_segs[4],
        (unsigned long)s->blend_seg_hist[0], (unsigned long)s->blend_seg_hist[1],
        (unsigned long)s->blend_seg_hist[2], (unsigned long)s->blend_seg_hist[3],
        (unsigned long)s->blend_seg_hist[4], (unsigned long)s->blend_seg_hist[5]);
    if (n > 0 && (size_t)n >= cap) buf[cap - 1U] = '\0';
}

#ifdef FA_TESTING
int fa_test_ac_rel_isa_bits_ok(uint32_t max_leaf, uint32_t leaf1_ecx,
                               uint64_t xcr0, uint32_t leaf7_ebx, int need_fma) {
    return fa_acr_isa_bits_ok(max_leaf, leaf1_ecx, xcr0, leaf7_ebx, need_fma);
}

int fa_test_ac_rel_has_avx2_os(int need_fma) {
    return fa_acr_has_avx2_os(need_fma);
}

__attribute__((target("avx2"), noinline))
void fa_test_ac_rel_transpose4(const double *c0, const double *c1,
                               const double *c2, const double *c3,
                               double *out_px, double *out_py,
                               double *out_ux, double *out_uy) {
    __m256d r0 = _mm256_loadu_pd(c0);
    __m256d r1 = _mm256_loadu_pd(c1);
    __m256d r2 = _mm256_loadu_pd(c2);
    __m256d r3 = _mm256_loadu_pd(c3);
    __m256d t0 = _mm256_unpacklo_pd(r0, r1);
    __m256d t1 = _mm256_unpackhi_pd(r0, r1);
    __m256d t2 = _mm256_unpacklo_pd(r2, r3);
    __m256d t3 = _mm256_unpackhi_pd(r2, r3);
    _mm256_storeu_pd(out_px, _mm256_permute2f128_pd(t0, t2, 0x20));
    _mm256_storeu_pd(out_py, _mm256_permute2f128_pd(t1, t3, 0x20));
    _mm256_storeu_pd(out_ux, _mm256_permute2f128_pd(t0, t2, 0x31));
    _mm256_storeu_pd(out_uy, _mm256_permute2f128_pd(t1, t3, 0x31));
    _mm256_zeroupper();
}

int fa_test_ac_rel_classify_one(const FaAcRelGeomIn *g, double *out_score) {
    return fa_acr_classify_one(g, out_score, NULL, NULL);
}

uint64_t fa_test_ac_rel_sim_prefix(const FaAcRelaxedInfo *info,
                                   const FaAcRelSnap *sn,
                                   int allow_same_id,
                                   int *out_first_rej) {
    return fa_acr_sim_prefix(info, sn, allow_same_id, out_first_rej, NULL);
}

uint64_t fa_test_ac_rel_sim_prefix_ex(const FaAcRelaxedInfo *info,
                                      const FaAcRelSnap *sn,
                                      int allow_same_id,
                                      int *out_first_rej,
                                      FaAcRelWinOut *out_win) {
    return fa_acr_sim_prefix(info, sn, allow_same_id, out_first_rej, out_win);
}

uint64_t fa_test_ac_rel_avx2_prefix(const FaAcRelaxedInfo *info,
                                    const FaAcRelSnap *sn,
                                    int allow_same_id,
                                    int *out_first_rej,
                                    FaAcRelWinOut *out_win) {
    return fa_acr_avx2_prefix(info, sn, allow_same_id, out_first_rej, out_win);
}

uintptr_t fa_test_ac_rel_emit_live_bridge(uint8_t *buf, size_t cap,
                                          const uint8_t *visit_orig, size_t visit_len,
                                          uintptr_t visit_resume, uintptr_t loop_inc_addr,
                                          int is_mode4, uintptr_t helper_fn) {
    FaAcEmit e = { buf, cap, 0, 0 };
    uintptr_t stub = acr_emit_live_stub(&e, visit_orig, visit_len, visit_resume, loop_inc_addr, is_mode4, helper_fn);
    return e.oom ? 0ULL : stub;
}
#endif

#ifdef __clang__
#pragma STDC FP_CONTRACT DEFAULT
#else
#pragma GCC pop_options
#endif

#else
static void fa_ac_relaxed_atfork_child(void) {}
static void install_ac_relaxed_detour(void) {}
static void fa_ac_relaxed_format_stats(char *buf, size_t cap) {
    if (buf && cap) buf[0] = '\0';
}
#endif
