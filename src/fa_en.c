// ============================================================================
// ElectricSourceGroup AVX2 Bit-Identical Detours (FA_EN_OPT)
// Auto-discovered via .symtab & machine-code decode.
// No FMA or FP reordering: every lane op and reduction order matches native.
// ============================================================================

#if defined(__x86_64__)
#include <immintrin.h>

// 2.1.28 useDemand rounds the product before adding the drained buffer.
// Separate intrinsics alone still contract under GCC -O3 -march=native.
// Cover the inlined dense fallback in every sparse and window wrapper too.
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#else
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif

typedef double (*en_getdemand_fn)(void *);
typedef void   (*en_usedemand_fn)(void *, double, void *);
typedef void   (*en_enm_upd_fn)(void *, uint32_t);
typedef float *(*en_flatmap_sub_fn)(void *, const void *);

static en_getdemand_fn en_orig_getdemand;
static en_usedemand_fn en_orig_usedemand;
static en_enm_upd_fn   en_orig_enm_upd;

static uint64_t en_stat_gd_blocks;
static uint64_t en_stat_gd_zero_blocks;
static uint64_t en_stat_ud_blocks;
static uint64_t en_stat_ud_skip_blocks;

__attribute__((target("avx2")))
static inline __attribute__((always_inline))
double fa_esg_getdemand_impl(void *g_ptr, int zero_skip, int do_pf) {
    uint8_t *g = (uint8_t *)g_ptr;
    const uint32_t da_off = fa_en.drain_applied_off;
    const uint32_t dr_off = fa_en.drain_off;
    const uint32_t vb_off = fa_en.var_buf_off;
    const uint32_t lim_off = fa_en.limit_off;
    const uint32_t sb_off = fa_en.sources_beg_off;
    const uint32_t se_off = fa_en.sources_end_off;
    const uint32_t dt_off = fa_en.demand_total_off;
    const uint32_t buf_off = fa_en.src_buf_off;

    double drain = (*(g + da_off) != 0) ? 0.0 : *(const double *)(g + dr_off);
    if (__builtin_expect(*(g + vb_off) == 1, 0)) {
        return en_orig_getdemand(g_ptr);
    }

    double limit = *(const double *)(g + lim_off);
    uint8_t *p   = *(uint8_t **)(g + sb_off);
    uint8_t *end = *(uint8_t **)(g + se_off);
    double sum   = 0.0;

    const __m256d vdrain = _mm256_set1_pd(drain);
    const __m256d vzero  = _mm256_setzero_pd();
    const __m256d vlimit = _mm256_set1_pd(limit);
    const int is_dbl_max = (limit == DBL_MAX);

    // MIN/MAX select their second operand on ties and unordered inputs.
    // Native getDemand clamps as max(0, buffer - drain), then min(delta, limit).
    if (is_dbl_max) {
        while (p + 192 <= end) {
            if (do_pf) {
                __builtin_prefetch(p + 768, 0, 3);
                __builtin_prefetch(p + 896, 0, 3);
            }
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1 = _mm256_sub_pd(vbuf, vdrain);
            __m256d vt2 = _mm256_max_pd(vzero, vt1);
            __m256d vd  = _mm256_sub_pd(vbsz, vt2);
            if (zero_skip) {
                if (_mm256_testz_si256(_mm256_castpd_si256(vd), _mm256_castpd_si256(vd))) {
                    if (__builtin_expect(cfg_stats >= 2, 0)) {
                        __atomic_fetch_add(&en_stat_gd_blocks, 1ULL, __ATOMIC_RELAXED);
                        __atomic_fetch_add(&en_stat_gd_zero_blocks, 1ULL, __ATOMIC_RELAXED);
                    }
                } else {
                    if (__builtin_expect(cfg_stats >= 2, 0)) {
                        __atomic_fetch_add(&en_stat_gd_blocks, 1ULL, __ATOMIC_RELAXED);
                    }
                    double d[4];
                    _mm256_storeu_pd(d, vd);
                    sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
                }
            } else {
                double d[4];
                _mm256_storeu_pd(d, vd);
                sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
            }
            p += 192;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            sum += (s - t2);
            p += 48;
        }
    } else {
        while (p + 192 <= end) {
            if (do_pf) {
                __builtin_prefetch(p + 768, 0, 3);
                __builtin_prefetch(p + 896, 0, 3);
            }
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1 = _mm256_sub_pd(vbuf, vdrain);
            __m256d vt2 = _mm256_max_pd(vzero, vt1);
            __m256d vt3 = _mm256_sub_pd(vbsz, vt2);
            __m256d vd  = _mm256_min_pd(vt3, vlimit);
            if (zero_skip) {
                if (_mm256_testz_si256(_mm256_castpd_si256(vd), _mm256_castpd_si256(vd))) {
                    if (__builtin_expect(cfg_stats >= 2, 0)) {
                        __atomic_fetch_add(&en_stat_gd_blocks, 1ULL, __ATOMIC_RELAXED);
                        __atomic_fetch_add(&en_stat_gd_zero_blocks, 1ULL, __ATOMIC_RELAXED);
                    }
                } else {
                    if (__builtin_expect(cfg_stats >= 2, 0)) {
                        __atomic_fetch_add(&en_stat_gd_blocks, 1ULL, __ATOMIC_RELAXED);
                    }
                    double d[4];
                    _mm256_storeu_pd(d, vd);
                    sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
                }
            } else {
                double d[4];
                _mm256_storeu_pd(d, vd);
                sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
            }
            p += 192;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            double t3 = s - t2;
            double d  = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(t3), _mm_set_sd(limit)));
            sum += d;
            p += 48;
        }
    }

    *(double *)(g + dt_off) = sum;
    return sum;
}

__attribute__((target("avx2")))
static inline __attribute__((always_inline))
void fa_esg_ud_condstore_4(uint8_t *p, uint32_t buf_off, __m256d vbuf, __m256d vnew) {
    __m256i eq = _mm256_cmpeq_epi64(_mm256_castpd_si256(vnew), _mm256_castpd_si256(vbuf));
    int eq_mask = _mm256_movemask_pd(_mm256_castsi256_pd(eq));
    if (eq_mask != 0xF) {
        if (__builtin_expect(cfg_stats >= 2, 0)) {
            __atomic_fetch_add(&en_stat_ud_blocks, 1ULL, __ATOMIC_RELAXED);
        }
        double nb[4];
        _mm256_storeu_pd(nb, vnew);
        if (!(eq_mask & 1)) *(double *)(p + buf_off)       = nb[0];
        if (!(eq_mask & 2)) *(double *)(p + 48 + buf_off)  = nb[1];
        if (!(eq_mask & 4)) *(double *)(p + 96 + buf_off)  = nb[2];
        if (!(eq_mask & 8)) *(double *)(p + 144 + buf_off) = nb[3];
    } else if (__builtin_expect(cfg_stats >= 2, 0)) {
        __atomic_fetch_add(&en_stat_ud_blocks, 1ULL, __ATOMIC_RELAXED);
        __atomic_fetch_add(&en_stat_ud_skip_blocks, 1ULL, __ATOMIC_RELAXED);
    }
}

__attribute__((target("avx2")))
static inline __attribute__((always_inline))
void fa_esg_ud_store_if_changed(uint8_t *p, uint32_t buf_off, double old_b, double new_b) {
    uint64_t uold, unew;
    memcpy(&uold, &old_b, 8);
    memcpy(&unew, &new_b, 8);
    if (uold != unew) *(double *)(p + buf_off) = new_b;
}

__attribute__((target("avx2")))
static inline __attribute__((always_inline))
void fa_esg_usedemand_impl(void *g_ptr, double factor, void *stats, int do_pf) {
    // Native ucomisd/jae skips ordered factors <= 1e-9, including equality.
    if (factor <= 1e-9) return;

    uint8_t *g = (uint8_t *)g_ptr;
    const uint32_t da_off = fa_en.drain_applied_off;
    const uint32_t dr_off = fa_en.drain_off;
    const uint32_t vb_off = fa_en.var_buf_off;
    const uint32_t lim_off = fa_en.limit_off;
    const uint32_t sb_off = fa_en.sources_beg_off;
    const uint32_t se_off = fa_en.sources_end_off;
    const uint32_t dt_off = fa_en.demand_total_off;
    const uint32_t buf_off = fa_en.src_buf_off;

    double drain = (*(g + da_off) != 0) ? 0.0 : *(const double *)(g + dr_off);
    if (__builtin_expect(*(g + vb_off) == 1, 0)) {
        en_orig_usedemand(g_ptr, factor, stats);
        return;
    }

    double limit = *(const double *)(g + lim_off);
    const int is_dbl_max = (limit == DBL_MAX);
    const int is_fac_one = (factor == 1.0);

    // Unlike getDemand, useDemand selects min(limit, delta) before scaling
    // and min(capacity, new_buffer) afterwards. Preserve operand order.
    // Case B: limit != DBL_MAX && limit == 0.0 -> skip loop & drainApplied write
    if (!is_dbl_max && limit == 0.0) {
        goto epilogue_only;
    }

    {
        uint8_t *p   = *(uint8_t **)(g + sb_off);
        uint8_t *end = *(uint8_t **)(g + se_off);
        const __m256d vdrain  = _mm256_set1_pd(drain);
        const __m256d vzero   = _mm256_setzero_pd();
        const __m256d vlimit  = _mm256_set1_pd(limit);
        const __m256d vfactor = _mm256_set1_pd(factor);

        if (is_dbl_max && is_fac_one) {
            // Case A: new_buf = bsz
            while (p + 192 <= end) {
                if (do_pf) {
                    __builtin_prefetch(p + 768, 0, 3);
                    __builtin_prefetch(p + 896, 0, 3);
                }
                __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
                __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
                __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
                __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
                __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
                __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
                __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
                __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vbsz);
                p += 192;
            }
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                double s = *(const double *)(p + buf_off + 8);
                fa_esg_ud_store_if_changed(p, buf_off, b, s);
                p += 48;
            }
        } else if (!is_dbl_max && is_fac_one) {
            // Case C: min(max(b - drain, 0) + limit, bsz)
            while (p + 192 <= end) {
                if (do_pf) {
                    __builtin_prefetch(p + 768, 0, 3);
                    __builtin_prefetch(p + 896, 0, 3);
                }
                __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
                __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
                __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
                __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
                __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
                __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
                __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
                __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
                __m256d vt1 = _mm256_sub_pd(vbuf, vdrain);
                __m256d vt2 = _mm256_max_pd(vzero, vt1);
                __m256d vt3 = _mm256_add_pd(vt2, vlimit);
                __m256d vnew = _mm256_min_pd(vbsz, vt3);
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vnew);
                p += 192;
            }
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                double s = *(const double *)(p + buf_off + 8);
                double t1 = b - drain;
                double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
                double t3 = t2 + limit;
                double nb = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(s), _mm_set_sd(t3)));
                fa_esg_ud_store_if_changed(p, buf_off, b, nb);
                p += 48;
            }
        } else if (is_dbl_max) {
            // Case D: min((bsz - t2) * factor + t2, bsz)
            while (p + 192 <= end) {
                if (do_pf) {
                    __builtin_prefetch(p + 768, 0, 3);
                    __builtin_prefetch(p + 896, 0, 3);
                }
                __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
                __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
                __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
                __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
                __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
                __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
                __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
                __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
                __m256d vt1 = _mm256_sub_pd(vbuf, vdrain);
                __m256d vt2 = _mm256_max_pd(vzero, vt1);
                __m256d vt3 = _mm256_sub_pd(vbsz, vt2);
                __m256d vt4 = _mm256_mul_pd(vt3, vfactor);
                __m256d vt5 = _mm256_add_pd(vt4, vt2);
                __m256d vnew = _mm256_min_pd(vbsz, vt5);
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vnew);
                p += 192;
            }
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                double s = *(const double *)(p + buf_off + 8);
                double t1 = b - drain;
                double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
                double t3 = s - t2;
                double t4 = t3 * factor;
                double t5 = t4 + t2;
                double nb = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(s), _mm_set_sd(t5)));
                fa_esg_ud_store_if_changed(p, buf_off, b, nb);
                p += 48;
            }
        } else {
            // Case E: min(min(bsz - t2, limit) * factor + t2, bsz)
            while (p + 192 <= end) {
                if (do_pf) {
                    __builtin_prefetch(p + 768, 0, 3);
                    __builtin_prefetch(p + 896, 0, 3);
                }
                __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
                __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
                __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
                __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
                __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
                __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
                __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
                __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
                __m256d vt1 = _mm256_sub_pd(vbuf, vdrain);
                __m256d vt2 = _mm256_max_pd(vzero, vt1);
                __m256d vt3 = _mm256_sub_pd(vbsz, vt2);
                __m256d vt4 = _mm256_min_pd(vlimit, vt3);
                __m256d vt5 = _mm256_mul_pd(vt4, vfactor);
                __m256d vt6 = _mm256_add_pd(vt5, vt2);
                __m256d vnew = _mm256_min_pd(vbsz, vt6);
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vnew);
                p += 192;
            }
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                double s = *(const double *)(p + buf_off + 8);
                double t1 = b - drain;
                double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
                double t3 = s - t2;
                double t4 = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(limit), _mm_set_sd(t3)));
                double t5 = t4 * factor;
                double t6 = t5 + t2;
                double nb = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(s), _mm_set_sd(t6)));
                fa_esg_ud_store_if_changed(p, buf_off, b, nb);
                p += 48;
            }
        }
        *(g + da_off) = 1;
    }

epilogue_only:
    {
        float total_f = (float)(*(const double *)(g + dt_off) * factor);
        float *slot = ((en_flatmap_sub_fn)fa_en.flatmap_sub_fn)(stats, g + fa_en.entity_id_off);
        *slot += total_f;
        *(double *)(g + dt_off) = -1.0;
    }
}

static int fa_esg_gd_window_try_cur(void *g_ptr, int zero_skip, double *out_sum);

__attribute__((target("avx2"))) static double fa_esg_gd_zskip(void *g) {
    if (__builtin_expect(en_lazy_active, 0)) {
        double lsum = 0.0;
        if (fa_en_lazy_gd(g, &lsum)) return lsum;
    }
    if (__builtin_expect(en_window_par_active, 0)) {
        double wsum = 0.0;
        if (fa_esg_gd_window_try_cur(g, 1, &wsum)) return wsum;
    }
    return fa_esg_getdemand_impl(g, 1, 0);
}
__attribute__((target("avx2"))) static double fa_esg_gd_zskip_pf(void *g) {
    if (__builtin_expect(en_lazy_active, 0)) {
        double lsum = 0.0;
        if (fa_en_lazy_gd(g, &lsum)) return lsum;
    }
    if (__builtin_expect(en_window_par_active, 0)) {
        double wsum = 0.0;
        if (fa_esg_gd_window_try_cur(g, 1, &wsum)) return wsum;
    }
    return fa_esg_getdemand_impl(g, 1, 1);
}
__attribute__((target("avx2"))) static double fa_esg_gd_branchless(void *g) {
    if (__builtin_expect(en_lazy_active, 0)) {
        double lsum = 0.0;
        if (fa_en_lazy_gd(g, &lsum)) return lsum;
    }
    if (__builtin_expect(en_window_par_active, 0)) {
        double wsum = 0.0;
        if (fa_esg_gd_window_try_cur(g, 0, &wsum)) return wsum;
    }
    return fa_esg_getdemand_impl(g, 0, 0);
}
__attribute__((target("avx2"))) static void   fa_esg_ud_nopf(void *g, double f, void *s) {
    if (__builtin_expect(en_lazy_active, 0) && fa_en_lazy_ud(g, f, s)) return;
    fa_esg_usedemand_impl(g, f, s, 0);
}
__attribute__((target("avx2"))) static void   fa_esg_ud_pf(void *g, double f, void *s) {
    if (__builtin_expect(en_lazy_active, 0) && fa_en_lazy_ud(g, f, s)) return;
    fa_esg_usedemand_impl(g, f, s, 1);
}

__attribute__((target("avx2")))
static void fa_esg_useprod_avx2(void *g_ptr, double factor, void *stats_ptr) {
    if (!(factor > 0.0)) return;
    uint8_t *g = (uint8_t *)g_ptr;
    const uint32_t sb_off  = fa_en.sources_beg_off;
    const uint32_t se_off  = fa_en.sources_end_off;
    const uint32_t buf_off = fa_en.src_buf_off;
    const uint32_t ol_off  = fa_en.out_limit_off;
    const uint32_t pt_off  = fa_en.prod_total_off;
    const uint32_t sp_off  = fa_en.stats_prod_off;

    double limit = *(const double *)(g + ol_off);
    if (limit == 0.0) goto prod_epilogue;

    uint8_t *p   = *(uint8_t **)(g + sb_off);
    uint8_t *end = *(uint8_t **)(g + se_off);
    const __m256d vzero   = _mm256_setzero_pd();
    const __m256d vfactor = _mm256_set1_pd(factor);
    const __m256d vlimit  = _mm256_set1_pd(limit);

    if (limit == DBL_MAX) {
        if (factor == 1.0) {
            while (p + 192 <= end) {
                __m256d vbuf = _mm256_setr_pd(
                    *(const double *)(p + buf_off),
                    *(const double *)(p + 48 + buf_off),
                    *(const double *)(p + 96 + buf_off),
                    *(const double *)(p + 144 + buf_off));
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vzero);
                p += 192;
            }
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                fa_esg_ud_store_if_changed(p, buf_off, b, 0.0);
                p += 48;
            }
        } else {
            while (p + 192 <= end) {
                __m256d vbuf = _mm256_setr_pd(
                    *(const double *)(p + buf_off),
                    *(const double *)(p + 48 + buf_off),
                    *(const double *)(p + 96 + buf_off),
                    *(const double *)(p + 144 + buf_off));
                __m256d vnew = _mm256_sub_pd(vbuf, _mm256_mul_pd(vbuf, vfactor));
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vnew);
                p += 192;
            }
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                double nb = b - (b * factor);
                fa_esg_ud_store_if_changed(p, buf_off, b, nb);
                p += 48;
            }
        }
    } else {
        if (factor == 1.0) {
            while (p + 192 <= end) {
                __m256d vbuf = _mm256_setr_pd(
                    *(const double *)(p + buf_off),
                    *(const double *)(p + 48 + buf_off),
                    *(const double *)(p + 96 + buf_off),
                    *(const double *)(p + 144 + buf_off));
                __m256d vnew = _mm256_max_pd(_mm256_sub_pd(vbuf, vlimit), vzero);
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vnew);
                p += 192;
            }
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                double nb = _mm_cvtsd_f64(_mm_max_sd(_mm_set_sd(b - limit), _mm_setzero_pd()));
                fa_esg_ud_store_if_changed(p, buf_off, b, nb);
                p += 48;
            }
        } else {
            while (p + 192 <= end) {
                __m256d vbuf = _mm256_setr_pd(
                    *(const double *)(p + buf_off),
                    *(const double *)(p + 48 + buf_off),
                    *(const double *)(p + 96 + buf_off),
                    *(const double *)(p + 144 + buf_off));
                __m256d vnew = _mm256_sub_pd(vbuf, _mm256_mul_pd(_mm256_min_pd(vbuf, vlimit), vfactor));
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vnew);
                p += 192;
            }
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                double t = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(b), _mm_set_sd(limit)));
                double nb = b - (t * factor);
                fa_esg_ud_store_if_changed(p, buf_off, b, nb);
                p += 48;
            }
        }
    }

prod_epilogue:
    {
        float total_f = (float)(*(const double *)(g + pt_off) * factor);
        float *slot = ((en_flatmap_sub_fn)fa_en.flatmap_sub_fn)((uint8_t *)stats_ptr + sp_off,
                                                                 g + fa_en.entity_id_off);
        *slot += total_f;
        *(double *)(g + pt_off) = -1.0;
    }
}

// ============================================================================
// Sparse Full-Power Energy Updates (FA_EN_SPARSE)
// ============================================================================

#define EN_SP_TABLE_SIZE    4096U
#define EN_SP_TABLE_MASK    (EN_SP_TABLE_SIZE - 1U)
#define EN_SP_TABLE_MAX_USE 2048U
#define EN_SP_INIT_LOG_CAP  (1U << 20)
#define EN_SP_MAX_LOG_CAP   (1U << 22)
#define EN_SP_TOMBSTONE     ((void *)1)

typedef struct {
    void     *group;
    uint8_t  *beg;
    uint8_t  *end;
    double    limit;
    double    drain;
    uint32_t  log_off;
    uint32_t  nchanged;
    uint32_t  nblocks;
    uint32_t  gen;
    uint8_t   is_dbl_max;
    uint8_t   too_dense;
    uint8_t   pad[6];
} EnSparseSlot;

typedef struct {
    EnSparseSlot slots[EN_SP_TABLE_SIZE];
    uint32_t    *log_buf;
    uint32_t     log_cap;
    uint32_t     log_used;
    uint32_t     gen;
    uint32_t     pending_live;
    uint32_t     pending_used;
    int          depth;
    void        *win_cur_mgr;
    int          win_walked;
    const uint8_t *win_next_net;
    const uint8_t *win_cur_net;
    const uint8_t *win_cur_sub;
    void *const *win_cur_gp;
    uint32_t     win_active_cnt;
    uint32_t     win_active_pos;
    uint32_t     win_skip_cnt;
    uint32_t     win_skip_pos;
    void        *win_skip_groups[256];
} EnSparseCtx;

static __thread EnSparseCtx *tls_en_sp_ctx;

// Diagnostic counters (updated only when cfg_stats >= 2)
static uint64_t en_sp_stat_replay_groups;
static uint64_t en_sp_stat_replay_blocks;
static uint64_t en_sp_stat_replay_ch_blocks;
static uint64_t en_sp_stat_diag_groups;
static uint64_t en_sp_stat_diag_blocks;
static uint64_t en_sp_stat_diag_ch_blocks;
static uint64_t en_sp_stat_diag_ch_lanes;
static uint64_t en_sp_stat_diag_dblmax_groups;
static uint64_t en_sp_stat_diag_lim_groups;
static uint64_t en_sp_stat_diag_hist[6]; // 0%, (0,5%], (5,15%], (15,25%], (25,50%], (50,100%]
static uint64_t en_sp_stat_verify_mismatch;
static uint64_t en_sp_stat_too_dense;
static uint64_t en_sp_stat_too_dense_blocks;
static uint64_t en_sp_stat_dup_gd;
static uint64_t en_sp_stat_gd_varbuf;
static uint64_t en_sp_stat_ud_tiny_factor;
static uint64_t en_sp_stat_unconsumed;
static uint64_t en_sp_stat_fb_not_found;
static uint64_t en_sp_stat_fb_factor_lt1;
static uint64_t en_sp_stat_fb_varbuf;
static uint64_t en_sp_stat_fb_param;

static inline uint32_t en_sp_hash(const void *g) {
    uintptr_t v = (uintptr_t)g;
    return (uint32_t)((v >> 6) ^ (v >> 18)) & EN_SP_TABLE_MASK;
}

static void en_sp_reset_table(EnSparseCtx *ctx) {
    ctx->log_used = 0U;
    ctx->pending_live = 0U;
    ctx->pending_used = 0U;
    ctx->gen++;
    if (ctx->gen == 0U) {
        memset(ctx->slots, 0, sizeof(ctx->slots));
        ctx->gen = 1U;
    }
}

static EnSparseCtx *en_sp_get_ctx(void) {
    EnSparseCtx *ctx = tls_en_sp_ctx;
    if (__builtin_expect(ctx != NULL, 1)) return ctx;
    void *mem = mmap(NULL, sizeof(EnSparseCtx), PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return NULL;
    ctx = (EnSparseCtx *)mem;
    void *lbuf = mmap(NULL, (size_t)EN_SP_INIT_LOG_CAP * sizeof(uint32_t),
                      PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (lbuf == MAP_FAILED) {
        munmap(mem, sizeof(EnSparseCtx));
        return NULL;
    }
    ctx->log_buf = (uint32_t *)lbuf;
    ctx->log_cap = EN_SP_INIT_LOG_CAP;
    ctx->gen = 1U;
    tls_en_sp_ctx = ctx;
    return ctx;
}

static int en_sp_ensure_log(EnSparseCtx *ctx, uint32_t need) {
    if (!ctx || !ctx->log_buf) return 0;
    if (ctx->log_used <= ctx->log_cap && need <= ctx->log_cap - ctx->log_used) return 1;
    uint32_t new_cap = ctx->log_cap;
    while (new_cap < EN_SP_MAX_LOG_CAP &&
           (ctx->log_used > new_cap || need > new_cap - ctx->log_used)) {
        new_cap <<= 1;
    }
    if (new_cap > EN_SP_MAX_LOG_CAP) new_cap = EN_SP_MAX_LOG_CAP;
    if (ctx->log_used > new_cap || need > new_cap - ctx->log_used) return 0;
    void *nbuf = mmap(NULL, (size_t)new_cap * sizeof(uint32_t),
                      PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (nbuf == MAP_FAILED) return 0;
    if (ctx->log_used > 0U) {
        memcpy(nbuf, ctx->log_buf, (size_t)ctx->log_used * sizeof(uint32_t));
    }
    munmap(ctx->log_buf, (size_t)ctx->log_cap * sizeof(uint32_t));
    ctx->log_buf = (uint32_t *)nbuf;
    ctx->log_cap = new_cap;
    return 1;
}

static void en_sp_insert(EnSparseCtx *ctx, const EnSparseSlot *ent) {
    uint32_t h = en_sp_hash(ent->group);
    uint32_t first_free = EN_SP_TABLE_SIZE;
    for (uint32_t i = 0; i < EN_SP_TABLE_SIZE; i++) {
        uint32_t idx = (h + i) & EN_SP_TABLE_MASK;
        EnSparseSlot *s = &ctx->slots[idx];
        if (s->gen != ctx->gen) {
            if (first_free == EN_SP_TABLE_SIZE) first_free = idx;
            break;
        }
        if (s->group == ent->group) {
            if (__builtin_expect(cfg_stats >= 2, 0)) {
                __atomic_fetch_add(&en_sp_stat_dup_gd, 1ULL, __ATOMIC_RELAXED);
            }
            *s = *ent;
            s->gen = ctx->gen;
            return;
        }
        if (s->group == EN_SP_TOMBSTONE && first_free == EN_SP_TABLE_SIZE) {
            first_free = idx;
        }
    }
    if (first_free < EN_SP_TABLE_SIZE && ctx->pending_used < EN_SP_TABLE_MAX_USE) {
        EnSparseSlot *s = &ctx->slots[first_free];
        int was_empty = (s->gen != ctx->gen);
        *s = *ent;
        s->gen = ctx->gen;
        ctx->pending_live++;
        if (was_empty) ctx->pending_used++;
    }
}

static int en_sp_take(EnSparseCtx *ctx, const void *g, EnSparseSlot *out) {
    uint32_t h = en_sp_hash(g);
    for (uint32_t i = 0; i < EN_SP_TABLE_SIZE; i++) {
        uint32_t idx = (h + i) & EN_SP_TABLE_MASK;
        EnSparseSlot *s = &ctx->slots[idx];
        if (s->gen != ctx->gen) return 0;
        if (s->group == g) {
            *out = *s;
            s->group = EN_SP_TOMBSTONE;
            ctx->pending_live--;
            return 1;
        }
    }
    return 0;
}

static void en_sp_invalidate(EnSparseCtx *ctx, const void *g) {
    if (!ctx || ctx->pending_live == 0U) return;
    uint32_t h = en_sp_hash(g);
    for (uint32_t i = 0; i < EN_SP_TABLE_SIZE; i++) {
        uint32_t idx = (h + i) & EN_SP_TABLE_MASK;
        EnSparseSlot *s = &ctx->slots[idx];
        if (s->gen != ctx->gen) return;
        if (s->group == g) {
            s->group = EN_SP_TOMBSTONE;
            ctx->pending_live--;
            return;
        }
    }
}

// ============================================================================
// Electric Demand Window Diagnostic Probe (FA_EN_WINDOW=2)
// Read-only traversal in ElectricNetworkManager::update order.
// ============================================================================

#define EN_WIN_MAX_SCRATCH 4096U
#define EN_WIN_MAX_PRED    65536U

typedef struct {
    void     *g[EN_WIN_MAX_SCRATCH];
    uintptr_t beg[EN_WIN_MAX_SCRATCH];
    uintptr_t end[EN_WIN_MAX_SCRATCH];
    uint32_t  nsrc[EN_WIN_MAX_SCRATCH];
    uint32_t  count;
} EnWinBuf;

typedef struct {
    uint64_t wins_total;
    uint64_t wins_ge2;
    uint64_t grps_total;
    uint64_t srcs_total;
    uint64_t srcs_ge2;
    uint64_t srcs_ge1024;
    uint64_t gcnt_wins[6];  // 1, 2..3, 4..7, 8..15, 16..63, 64+
    uint64_t gcnt_srcs[6];
    uint64_t scnt_wins[6];  // <256, 256..1023, 1024..4095, 4096..16383, 16384..65535, 65536+
    uint64_t scnt_srcs[6];
    uint64_t sum_prefix2_max;
    uint64_t sum_lpt2_max;
    uint64_t sum_lpt4_max;
    uint64_t sum_S_1k;
    uint64_t sum_prefix2_1k;
    uint64_t sum_lpt2_1k;
    uint64_t sum_lpt4_1k;
    uint64_t wins_ge2_1k;
    uint64_t grps_in_1k_ge2;
    uint64_t worst_imbal_lpt2_bp;
    uint64_t max_win_grps;
    uint64_t max_win_srcs;
} EnWinModeStats;

typedef struct {
    void          **pred_groups;
    uint32_t        pred_count;
    uint32_t        pred_idx;
    EnWinBuf        win_a;
    EnWinBuf        win_b;
    uint32_t        sort_tmp[EN_WIN_MAX_SCRATCH];
    EnWinModeStats  mode[2];
    uint64_t        ticks;
    uint64_t        nets;
    uint64_t        nets_with_1k;
    uint64_t        subs;
    uint64_t        grp_refs;
    uint64_t        grp_dedup_skip;
    uint64_t        grp_visited;
    uint64_t        walk_abort;
    uint64_t        prio_cnt[10];
    uint64_t        prio_srcs[10];
    uint64_t        brk_sub;
    uint64_t        brk_prio_nc;
    uint64_t        brk_prio_call;
    uint64_t        brk_prio_oob;
    uint64_t        rej_vb;
    uint64_t        rej_lim0;
    uint64_t        rej_small;
    uint64_t        rej_dup_a;
    uint64_t        rej_overlap_a;
    uint64_t        rej_dup_b;
    uint64_t        rej_overlap_b;
    uint64_t        top_grp_srcs[8];
    uint64_t        seq_match;
    uint64_t        seq_mismatch;
    uint64_t        seq_len_mismatch;
    uint64_t        da_nonzero_at_gd;
    uint64_t        enm_cyc;
    uint64_t        last_walk_cyc;
    uint64_t        gd_cyc;
    uint64_t        ud_cyc;
    uint64_t        gd_calls_bkt[5]; // <64, 64..255, 256..1023, 1024..4095, >=4096
    uint64_t        gd_cyc_bkt[5];
} EnWinDiagCtx;

static EnWinDiagCtx *en_win_diag;

static inline uint64_t en_rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static EnWinDiagCtx *en_win_get_diag(void) {
    EnWinDiagCtx *d = en_win_diag;
    if (__builtin_expect(d != NULL, 1)) return d;
    void *mem = mmap(NULL, sizeof(EnWinDiagCtx), PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return NULL;
    d = (EnWinDiagCtx *)mem;
    void *pred = mmap(NULL, (size_t)EN_WIN_MAX_PRED * sizeof(void *),
                      PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (pred == MAP_FAILED) {
        munmap(mem, sizeof(EnWinDiagCtx));
        return NULL;
    }
    d->pred_groups = (void **)pred;
    en_win_diag = d;
    return d;
}

static void en_win_sort_desc(uint32_t *a, uint32_t n) {
    if (n < 2U) return;
    // Min-heap then reverse -> descending O(n log n), zero libc calls
    for (uint32_t start = n >> 1; start > 0U; ) {
        start--;
        uint32_t root = start;
        for (;;) {
            uint32_t ch = (root << 1) + 1U;
            if (ch >= n) break;
            if (ch + 1U < n && a[ch + 1U] < a[ch]) ch++;
            if (a[root] <= a[ch]) break;
            uint32_t t = a[root]; a[root] = a[ch]; a[ch] = t;
            root = ch;
        }
    }
    for (uint32_t end = n; end > 1U; ) {
        end--;
        uint32_t t = a[0]; a[0] = a[end]; a[end] = t;
        uint32_t root = 0U;
        for (;;) {
            uint32_t ch = (root << 1) + 1U;
            if (ch >= end) break;
            if (ch + 1U < end && a[ch + 1U] < a[ch]) ch++;
            if (a[root] <= a[ch]) break;
            uint32_t t2 = a[root]; a[root] = a[ch]; a[ch] = t2;
            root = ch;
        }
    }
}

static int en_win_gcnt_bkt(uint32_t k) {
    if (k <= 1U) return 0;
    if (k <= 3U) return 1;
    if (k <= 7U) return 2;
    if (k <= 15U) return 3;
    if (k <= 63U) return 4;
    return 5;
}

static int en_win_scnt_bkt(uint64_t s) {
    if (s < 256ULL) return 0;
    if (s < 1024ULL) return 1;
    if (s < 4096ULL) return 2;
    if (s < 16384ULL) return 3;
    if (s < 65536ULL) return 4;
    return 5;
}

static int en_win_gd_bkt(uint64_t s) {
    if (s < 64ULL) return 0;
    if (s < 256ULL) return 1;
    if (s < 1024ULL) return 2;
    if (s < 4096ULL) return 3;
    return 4;
}

static void en_win_flush(EnWinDiagCtx *d, EnWinBuf *w, EnWinModeStats *st) {
    uint32_t k = w->count;
    if (k == 0U) return;
    uint64_t total = 0ULL;
    for (uint32_t i = 0U; i < k; i++) total += w->nsrc[i];

    st->wins_total++;
    st->grps_total += k;
    st->srcs_total += total;
    if (k > st->max_win_grps) st->max_win_grps = k;
    if (total > st->max_win_srcs) st->max_win_srcs = total;

    int gb = en_win_gcnt_bkt(k);
    int sb = en_win_scnt_bkt(total);
    st->gcnt_wins[gb]++;
    st->gcnt_srcs[gb] += total;
    st->scnt_wins[sb]++;
    st->scnt_srcs[sb] += total;

    if (k >= 2U) {
        st->wins_ge2++;
        st->srcs_ge2 += total;
    }
    if (total >= 1024ULL) st->srcs_ge1024 += total;

    if (k == 1U) {
        st->sum_prefix2_max += total;
        st->sum_lpt2_max    += total;
        st->sum_lpt4_max    += total;
    } else {
        // Optimal prefix/suffix 2-way split preserving order
        uint64_t pref = 0ULL;
        uint64_t best_pref = total;
        for (uint32_t i = 0U; i < k - 1U; i++) {
            pref += w->nsrc[i];
            uint64_t rem = total - pref;
            uint64_t mx = (pref > rem) ? pref : rem;
            if (mx < best_pref) best_pref = mx;
        }

        // Greedy LPT 2-way and 4-way
        memcpy(d->sort_tmp, w->nsrc, (size_t)k * sizeof(uint32_t));
        en_win_sort_desc(d->sort_tmp, k);
        uint64_t b2[2] = {0ULL, 0ULL};
        uint64_t b4[4] = {0ULL, 0ULL, 0ULL, 0ULL};
        for (uint32_t i = 0U; i < k; i++) {
            uint32_t v = d->sort_tmp[i];
            int i2 = (b2[1] < b2[0]) ? 1 : 0;
            b2[i2] += v;
            int i4 = 0;
            if (b4[1] < b4[i4]) i4 = 1;
            if (b4[2] < b4[i4]) i4 = 2;
            if (b4[3] < b4[i4]) i4 = 3;
            b4[i4] += v;
        }
        uint64_t mx2 = (b2[0] > b2[1]) ? b2[0] : b2[1];
        uint64_t mx4 = b4[0];
        if (b4[1] > mx4) mx4 = b4[1];
        if (b4[2] > mx4) mx4 = b4[2];
        if (b4[3] > mx4) mx4 = b4[3];

        st->sum_prefix2_max += best_pref;
        st->sum_lpt2_max    += mx2;
        st->sum_lpt4_max    += mx4;

        if (total >= 1024ULL) {
            st->wins_ge2_1k++;
            st->grps_in_1k_ge2 += k;
            st->sum_S_1k       += total;
            st->sum_prefix2_1k += best_pref;
            st->sum_lpt2_1k    += mx2;
            st->sum_lpt4_1k    += mx4;
            uint64_t bp = (mx2 * 10000ULL) / total;
            if (bp > st->worst_imbal_lpt2_bp) st->worst_imbal_lpt2_bp = bp;
        }
    }
    w->count = 0U;
}

static void en_win_push(EnWinDiagCtx *d, EnWinBuf *w, EnWinModeStats *st,
                        void *g, uintptr_t beg, uintptr_t end, uint32_t nsrc,
                        uint64_t *rej_dup, uint64_t *rej_ov) {
    if (w->count >= EN_WIN_MAX_SCRATCH) {
        en_win_flush(d, w, st);
    }
    for (uint32_t i = 0U; i < w->count; i++) {
        if (w->g[i] == g) {
            (*rej_dup)++;
            en_win_flush(d, w, st);
            break;
        }
        if (beg < w->end[i] && w->beg[i] < end) {
            (*rej_ov)++;
            en_win_flush(d, w, st);
            break;
        }
    }
    uint32_t idx = w->count++;
    w->g[idx]    = g;
    w->beg[idx]  = beg;
    w->end[idx]  = end;
    w->nsrc[idx] = nsrc;
}

static void en_win_record_top_grp(EnWinDiagCtx *d, uint64_t nsrc) {
    for (int i = 0; i < 8; i++) {
        if (nsrc > d->top_grp_srcs[i]) {
            for (int j = 7; j > i; j--) d->top_grp_srcs[j] = d->top_grp_srcs[j - 1];
            d->top_grp_srcs[i] = nsrc;
            return;
        }
        if (nsrc == d->top_grp_srcs[i]) return;
    }
}

static void en_win_diag_walk(EnWinDiagCtx *d, void *mgr_ptr) {
    d->pred_count = 0U;
    d->pred_idx   = 0U;
    d->win_a.count = 0U;
    d->win_b.count = 0U;
    d->ticks++;

    if (!mgr_ptr || !fa_en.win_valid) {
        d->walk_abort++;
        return;
    }
    const uint8_t *mgr = (const uint8_t *)mgr_ptr;
    const uint8_t *nets_sent = mgr + fa_en.mgr_nets_off;
    const uint8_t *net_node = *(const uint8_t *const *)nets_sent;

    uint32_t net_guard = 0U;
    while (net_node != nets_sent) {
        if (!net_node || ++net_guard > 65536U) {
            d->walk_abort++;
            break;
        }
        d->nets++;
        uint64_t net_b_before = d->mode[1].srcs_total;
        const uint8_t *subs_sent = net_node + fa_en.net_subs_off;
        const uint8_t *sub_node = *(const uint8_t *const *)subs_sent;

        uint32_t sub_guard = 0U;
        while (sub_node != subs_sent) {
            if (!sub_node || ++sub_guard > 65536U) {
                d->walk_abort++;
                break;
            }
            d->subs++;
            const uint8_t *sub_obj = sub_node + fa_en.sub_node_delta;
            const void *node_parent = *(const void *const *)(sub_node + fa_en.node_parent_off);
            void *const *gbeg = *(void *const *const *)(sub_node + fa_en.sub_grps_beg_off);
            void *const *gend = *(void *const *const *)(sub_node + fa_en.sub_grps_end_off);

            for (void *const *gp = gbeg; gp < gend; gp++) {
                d->grp_refs++;
                void *g_ptr = *gp;
                if (!g_ptr) { d->walk_abort++; continue; }
                const uint8_t *g = (const uint8_t *)g_ptr;
                const uint8_t *const *sbeg = *(const uint8_t *const *const *)(g + fa_en.grp_subs_beg_off);
                const uint8_t *const *send = *(const uint8_t *const *const *)(g + fa_en.grp_subs_end_off);

                int visit = 0;
                for (const uint8_t *const *sp = sbeg; sp < send; sp++) {
                    const uint8_t *sn = *sp;
                    if (sn == sub_obj) {
                        visit = 1;
                        break;
                    }
                    if (!sn) { d->walk_abort++; break; }
                    const void *sparent = *(const void *const *)(sn + fa_en.sub_parent_off);
                    if (sparent == node_parent) {
                        visit = 0;
                        break;
                    }
                }
                if (!visit) {
                    d->grp_dedup_skip++;
                    continue;
                }
                d->grp_visited++;

                uint8_t prio = *(const uint8_t *)(g + fa_en.grp_prio_off);
                const uint8_t *sb = *(const uint8_t *const *)(g + fa_en.sources_beg_off);
                const uint8_t *se = *(const uint8_t *const *)(g + fa_en.sources_end_off);
                uint64_t nsrc = (se >= sb && (((size_t)(se - sb) % 48U) == 0U))
                              ? (uint64_t)((size_t)(se - sb) / 48U) : 0ULL;

                uint32_t pb = (prio <= 8U) ? (uint32_t)prio : 9U;
                d->prio_cnt[pb]++;
                d->prio_srcs[pb] += nsrc;

                if (prio > fa_en.prio_max) {
                    d->brk_prio_oob++;
                    en_win_flush(d, &d->win_a, &d->mode[0]);
                    en_win_flush(d, &d->win_b, &d->mode[1]);
                    continue;
                }
                uint32_t pbit = 1U << prio;
                if (fa_en.prio_gd_mask & pbit) {
                    if (d->pred_count < EN_WIN_MAX_PRED) {
                        d->pred_groups[d->pred_count++] = g_ptr;
                    }
                    en_win_record_top_grp(d, nsrc);

                    uint8_t vb = *(const uint8_t *)(g + fa_en.var_buf_off);
                    double lim = *(const double *)(g + fa_en.limit_off);
                    size_t span = (se >= sb) ? (size_t)(se - sb) : 0U;
                    uint32_t nblocks = (span % 48U == 0U) ? (uint32_t)(span / 192U) : 0U;

                    if (vb == 1) {
                        d->rej_vb++;
                        en_win_flush(d, &d->win_a, &d->mode[0]);
                    } else if (lim != DBL_MAX && lim == 0.0) {
                        d->rej_lim0++;
                        en_win_flush(d, &d->win_a, &d->mode[0]);
                    } else if (nblocks == 0U) {
                        d->rej_small++;
                        en_win_flush(d, &d->win_a, &d->mode[0]);
                    } else {
                        uintptr_t beg_a = (uintptr_t)sb;
                        uintptr_t end_a = (uintptr_t)se;
                        en_win_push(d, &d->win_a, &d->mode[0], g_ptr, beg_a, end_a, (uint32_t)nsrc,
                                    &d->rej_dup_a, &d->rej_overlap_a);
                        en_win_push(d, &d->win_b, &d->mode[1], g_ptr, beg_a, end_a, (uint32_t)nsrc,
                                    &d->rej_dup_b, &d->rej_overlap_b);
                    }
                } else if (fa_en.prio_nocall_mask & pbit) {
                    d->brk_prio_nc++;
                    en_win_flush(d, &d->win_a, &d->mode[0]);
                } else {
                    d->brk_prio_call++;
                    en_win_flush(d, &d->win_a, &d->mode[0]);
                    en_win_flush(d, &d->win_b, &d->mode[1]);
                }
            }
            d->brk_sub++;
            en_win_flush(d, &d->win_a, &d->mode[0]);
            sub_node = *(const uint8_t *const *)sub_node;
        }
        en_win_flush(d, &d->win_a, &d->mode[0]);
        en_win_flush(d, &d->win_b, &d->mode[1]);
        if (d->mode[1].srcs_total - net_b_before >= 1024ULL) d->nets_with_1k++;
        net_node = *(const uint8_t *const *)net_node;
    }
}

static void en_win_format_mode(char *buf, size_t cap, int *pos, const char *tag,
                               const EnWinModeStats *s, double ticks) {
    if ((size_t)*pos >= cap) return;
    double S = (s->srcs_total > 0ULL) ? (double)s->srcs_total : 1.0;
    double S1k = (s->sum_S_1k > 0ULL) ? (double)s->sum_S_1k : 1.0;
    double r_p2 = (s->srcs_total > 0ULL) ? 100.0 * (1.0 - (double)s->sum_prefix2_max / S) : 0.0;
    double r_l2 = (s->srcs_total > 0ULL) ? 100.0 * (1.0 - (double)s->sum_lpt2_max / S) : 0.0;
    double r_l4 = (s->srcs_total > 0ULL) ? 100.0 * (1.0 - (double)s->sum_lpt4_max / S) : 0.0;
    double r1k_p2 = (s->sum_S_1k > 0ULL) ? 100.0 * (1.0 - (double)s->sum_prefix2_1k / S1k) : 0.0;
    double r1k_l2 = (s->sum_S_1k > 0ULL) ? 100.0 * (1.0 - (double)s->sum_lpt2_1k / S1k) : 0.0;
    *pos += snprintf(buf + *pos, cap - (size_t)*pos,
        "[FA EN WIN %s] wins/t=%.1f ge2/t=%.1f ge2_1k/t=%.1f S/t=%.0f S_ge2=%.1f%% S_1k=%.1f%% "
        "ghistS=[%.0f,%.0f,%.0f,%.0f,%.0f,%.0f] shistS=[%.0f,%.0f,%.0f,%.0f,%.0f,%.0f] "
        "sim_red=[pref2=%.1f%%,lpt2=%.1f%%,lpt4=%.1f%%,1k_pref2=%.1f%%,1k_lpt2=%.1f%%] wimb=%.1f%% max=[g=%lu,S=%lu]\n",
        tag,
        (double)s->wins_total / ticks,
        (double)s->wins_ge2 / ticks,
        (double)s->wins_ge2_1k / ticks,
        (double)s->srcs_total / ticks,
        100.0 * (double)s->srcs_ge2 / S,
        100.0 * (double)s->srcs_ge1024 / S,
        100.0 * (double)s->gcnt_srcs[0] / S, 100.0 * (double)s->gcnt_srcs[1] / S,
        100.0 * (double)s->gcnt_srcs[2] / S, 100.0 * (double)s->gcnt_srcs[3] / S,
        100.0 * (double)s->gcnt_srcs[4] / S, 100.0 * (double)s->gcnt_srcs[5] / S,
        100.0 * (double)s->scnt_srcs[0] / S, 100.0 * (double)s->scnt_srcs[1] / S,
        100.0 * (double)s->scnt_srcs[2] / S, 100.0 * (double)s->scnt_srcs[3] / S,
        100.0 * (double)s->scnt_srcs[4] / S, 100.0 * (double)s->scnt_srcs[5] / S,
        r_p2, r_l2, r_l4, r1k_p2, r1k_l2,
        (double)s->worst_imbal_lpt2_bp / 100.0,
        (unsigned long)s->max_win_grps,
        (unsigned long)s->max_win_srcs);
}

static void fa_en_window_shutdown(void);
static void fa_en_window_atfork_child(void);

// ============================================================================
// Mode B Parallel LPT Electric Demand Window Bridge (FA_EN_WINDOW=1/3/4/5)
// ============================================================================

static void *en_upd_running; // the manager in fa_enm_update_wrap

#define EN_WIN_MAX_ITEMS   256U
#define EN_WIN_MAX_HELPERS 3U
#define EN_WIN_LOG_CAP     524288U // 2 MiB per worker

typedef struct {
    void     *group;
    uint8_t  *beg;
    uint8_t  *end;
    double    limit;
    double    drain;
    uint32_t  nblocks;
    uint32_t  nsrc;
    uint8_t   is_dbl_max;
    uint8_t   pad[7];
} EnWinDesc;

typedef struct {
    double   sum;
    uint32_t log_off;
    uint32_t nchanged;
    uint8_t  too_dense;
    uint8_t  valid;
    uint8_t  worker_id;
    uint8_t  pad[5];
} EnWinRes;

typedef struct __attribute__((aligned(64))) {
    uint32_t  cmd_seq;
    uint32_t  sleeping;
    uint32_t  done_seq __attribute__((aligned(64)));
    uint32_t  owner_seq;
    uint32_t  n_assign;
    uint32_t  assign_idx[EN_WIN_MAX_ITEMS];
    uint32_t *log_buf;
    uint32_t  log_cap;
    pthread_t tid;
    int       started;
} EnWinHelper;

typedef struct {
    EnWinDesc   descs[EN_WIN_MAX_ITEMS];
    EnWinRes    results[EN_WIN_MAX_ITEMS];
    uint32_t    owner_assign[EN_WIN_MAX_ITEMS];
    uint32_t    owner_n;
    uint32_t   *owner_log_buf;
    uint32_t   *shadow_log_buf;
    uint32_t    job_mxcsr;
    int         job_zero_skip;
    int         job_want_log;
    int         phase_active;
    int         shutdown;
    int         n_helpers;
    int         init_failed;
    int         disabled;
    EnWinHelper helpers[EN_WIN_MAX_HELPERS];
} EnWinPool;

typedef struct {
    EnWinPool *pool;
    uint32_t   hid;
} EnWinHelperArg;

static EnWinPool     *en_win_pool;
static EnWinHelperArg en_win_helper_args[EN_WIN_MAX_HELPERS];

static uint64_t par_stat_dispatches;
static uint64_t par_stat_grps;
static uint64_t par_stat_srcs;
static uint64_t par_stat_small_skip;
static uint64_t par_stat_unbal;
static uint64_t par_stat_desync;
static uint64_t par_stat_miss;
static uint64_t par_stat_shadow_checked;
static uint64_t par_stat_shadow_mismatch;

__attribute__((target("avx2")))
static void fa_esg_gd_scan_pure(const EnWinDesc *d, uint32_t *log_dst,
                                int zero_skip, int want_log, EnWinRes *out) {
    const uint32_t buf_off = fa_en.src_buf_off;
    uint8_t *p = d->beg;
    uint8_t *end = d->end;
    const double drain = d->drain;
    const double limit = d->limit;
    double sum = 0.0;
    uint32_t nchanged = 0U, blk = 0U;

    const __m256d vdrain = _mm256_set1_pd(drain);
    const __m256d vzero  = _mm256_setzero_pd();
    const __m256d vlimit = _mm256_set1_pd(limit);

    if (d->is_dbl_max) {
        while (p + 192 <= end) {
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1 = _mm256_sub_pd(vbuf, vdrain);
            __m256d vt2 = _mm256_max_pd(vzero, vt1);
            __m256d vd  = _mm256_sub_pd(vbsz, vt2);
            if (want_log) {
                __m256i eq  = _mm256_cmpeq_epi64(_mm256_castpd_si256(vbsz), _mm256_castpd_si256(vbuf));
                uint32_t ch = ((uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(eq))) ^ 0xFU;
                log_dst[nchanged] = (blk << 4) | ch;
                nchanged += (ch != 0U);
                blk++;
            }
            if (zero_skip) {
                if (!_mm256_testz_si256(_mm256_castpd_si256(vd), _mm256_castpd_si256(vd))) {
                    double dv[4];
                    _mm256_storeu_pd(dv, vd);
                    sum = (((sum + dv[0]) + dv[1]) + dv[2]) + dv[3];
                }
            } else {
                double dv[4];
                _mm256_storeu_pd(dv, vd);
                sum = (((sum + dv[0]) + dv[1]) + dv[2]) + dv[3];
            }
            p += 192;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            sum += (s - t2);
            p += 48;
        }
    } else {
        while (p + 192 <= end) {
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1 = _mm256_sub_pd(vbuf, vdrain);
            __m256d vt2 = _mm256_max_pd(vzero, vt1);
            __m256d vt3 = _mm256_sub_pd(vbsz, vt2);
            __m256d vd  = _mm256_min_pd(vt3, vlimit);
            if (want_log) {
                __m256d vexp = _mm256_min_pd(vbsz, _mm256_add_pd(vt2, vlimit));
                __m256i eq   = _mm256_cmpeq_epi64(_mm256_castpd_si256(vexp), _mm256_castpd_si256(vbuf));
                uint32_t ch  = ((uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(eq))) ^ 0xFU;
                log_dst[nchanged] = (blk << 4) | ch;
                nchanged += (ch != 0U);
                blk++;
            }
            if (zero_skip) {
                if (!_mm256_testz_si256(_mm256_castpd_si256(vd), _mm256_castpd_si256(vd))) {
                    double dv[4];
                    _mm256_storeu_pd(dv, vd);
                    sum = (((sum + dv[0]) + dv[1]) + dv[2]) + dv[3];
                }
            } else {
                double dv[4];
                _mm256_storeu_pd(dv, vd);
                sum = (((sum + dv[0]) + dv[1]) + dv[2]) + dv[3];
            }
            p += 192;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            double t3 = s - t2;
            double dv = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(t3), _mm_set_sd(limit)));
            sum += dv;
            p += 48;
        }
    }

    out->sum = sum;
    out->log_off = 0U;
    out->nchanged = want_log ? nchanged : 0U;
    out->too_dense = want_log
        ? (uint8_t)((uint64_t)nchanged * 100ULL > (uint64_t)d->nblocks * (uint64_t)cfg_en_sparse_thresh)
        : 1U;
    out->valid = 1U;
    out->worker_id = 0U;
}

__attribute__((target("avx2")))
static void *en_win_helper_main(void *arg) {
    EnWinHelperArg *ha = (EnWinHelperArg *)arg;
    EnWinPool *p = ha->pool;
    uint32_t hid = ha->hid;
    EnWinHelper *h = &p->helpers[hid];

    uint32_t last_seq = 0U, spins = 0U;
    uint32_t my_mxcsr = _mm_getcsr();
    for (;;) {
        uint32_t seq;
        while ((seq = __atomic_load_n(&h->cmd_seq, __ATOMIC_ACQUIRE)) == last_seq) {
            if (__atomic_load_n(&p->shutdown, __ATOMIC_ACQUIRE)) return NULL;
            if (__atomic_load_n(&p->phase_active, __ATOMIC_ACQUIRE) == 0 || spins >= 8192U) {
                __atomic_store_n(&h->sleeping, 1U, __ATOMIC_SEQ_CST);
                if (__atomic_load_n(&h->cmd_seq, __ATOMIC_SEQ_CST) == last_seq &&
                    !__atomic_load_n(&p->shutdown, __ATOMIC_ACQUIRE)) {
                    syscall(SYS_futex, &h->cmd_seq, FUTEX_WAIT_PRIVATE, (int)last_seq, NULL, NULL, 0);
                }
                __atomic_store_n(&h->sleeping, 0U, __ATOMIC_RELAXED);
                spins = 0U;
            } else {
                __builtin_ia32_pause();
                spins++;
            }
        }
        if (__atomic_load_n(&p->shutdown, __ATOMIC_ACQUIRE)) return NULL;
        uint32_t jmx = p->job_mxcsr;
        if (jmx != my_mxcsr) { _mm_setcsr(jmx); my_mxcsr = jmx; }
        uint32_t log_used = 0U;
        for (uint32_t a = 0U; a < h->n_assign; a++) {
            uint32_t idx = h->assign_idx[a];
            const EnWinDesc *desc = &p->descs[idx];
            int can_l = p->job_want_log && (desc->nblocks + 1U <= h->log_cap - log_used);
            EnWinRes r;
            fa_esg_gd_scan_pure(desc, can_l ? (h->log_buf + log_used) : NULL,
                                p->job_zero_skip, can_l, &r);
            r.log_off = log_used;
            r.worker_id = (uint8_t)(hid + 1U);
            if (can_l && !r.too_dense) log_used += r.nchanged;
            p->results[idx] = r;
        }
        last_seq = seq;
        __atomic_store_n(&h->done_seq, last_seq, __ATOMIC_RELEASE);
    }
}

static int en_win_mode_helpers(int mode) {
    if (mode == 4) return 2;
    if (mode == 5) return 3;
    return 1;
}

static EnWinPool *en_win_ensure_pool(int n_helpers) {
    EnWinPool *p = en_win_pool;
    if (__builtin_expect(p != NULL, 1)) {
        return (p->init_failed || p->disabled) ? NULL : p;
    }
    if (n_helpers < 1) n_helpers = 1;
    if (n_helpers > (int)EN_WIN_MAX_HELPERS) n_helpers = (int)EN_WIN_MAX_HELPERS;

    void *mem = mmap(NULL, sizeof(EnWinPool), PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return NULL;
    p = (EnWinPool *)mem;
    p->owner_log_buf = (uint32_t *)mmap(NULL, (size_t)EN_WIN_LOG_CAP * sizeof(uint32_t),
                                        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p->owner_log_buf == MAP_FAILED) {
        munmap(mem, sizeof(EnWinPool));
        return NULL;
    }
    p->shadow_log_buf = (uint32_t *)mmap(NULL, (size_t)EN_WIN_LOG_CAP * sizeof(uint32_t),
                                         PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p->shadow_log_buf == MAP_FAILED) {
        munmap(p->owner_log_buf, (size_t)EN_WIN_LOG_CAP * sizeof(uint32_t));
        munmap(mem, sizeof(EnWinPool));
        return NULL;
    }
    p->n_helpers = n_helpers;
    for (int i = 0; i < n_helpers; i++) {
        EnWinHelper *h = &p->helpers[i];
        void *lb = mmap(NULL, (size_t)EN_WIN_LOG_CAP * sizeof(uint32_t),
                        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (lb == MAP_FAILED) { p->init_failed = 1; break; }
        h->log_buf = (uint32_t *)lb;
        h->log_cap = EN_WIN_LOG_CAP;
        en_win_helper_args[i].pool = p;
        en_win_helper_args[i].hid  = (uint32_t)i;
        if (pthread_create(&h->tid, NULL, en_win_helper_main, &en_win_helper_args[i]) != 0) {
            p->init_failed = 1;
            break;
        }
        h->started = 1;
    }
    en_win_pool = p;
    if (p->init_failed) {
        fa_en_window_shutdown();
        p->init_failed = 1;
        return NULL;
    }
    return p;
}

static void fa_en_window_shutdown(void) {
    EnWinPool *p = en_win_pool;
    if (!p) return;
    __atomic_store_n(&p->shutdown, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&p->phase_active, 0, __ATOMIC_RELEASE);
    for (int i = 0; i < p->n_helpers; i++) {
        EnWinHelper *h = &p->helpers[i];
        if (!h->started) continue;
        // A helper which has just checked shutdown must not fall asleep on the old value
        __atomic_fetch_add(&h->cmd_seq, 1U, __ATOMIC_SEQ_CST);
        syscall(SYS_futex, &h->cmd_seq, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
        pthread_join(h->tid, NULL);
        h->started = 0;
    }
}

static void fa_en_window_atfork_child(void) {
    en_upd_running = NULL;
    EnWinPool *p = en_win_pool;
    if (!p) return;
    for (int i = 0; i < (int)EN_WIN_MAX_HELPERS; i++) {
        p->helpers[i].started = 0;
        p->helpers[i].cmd_seq = 0U;
        p->helpers[i].done_seq = 0U;
        p->helpers[i].owner_seq = 0U;
        p->helpers[i].sleeping = 0U;
    }
    p->n_helpers = 0;
    en_win_pool = NULL;
    en_window_par_active = 0;
    en_window_diag_active = 0;
}

static int en_win_fill_desc(void *g_ptr, EnWinDesc *out) {
    if (__builtin_expect(en_lazy_active, 0) && fa_en_lazy_is_handled_for_window(g_ptr)) return 0;
    const uint8_t *g = (const uint8_t *)g_ptr;
    uint8_t vb = *(const uint8_t *)(g + fa_en.var_buf_off);
    if (vb == 1) return 0;
    double limit = *(const double *)(g + fa_en.limit_off);
    int is_dbl_max = (limit == DBL_MAX);
    if (!is_dbl_max && limit == 0.0) return 0;
    uint8_t *beg = *(uint8_t *const *)(g + fa_en.sources_beg_off);
    uint8_t *end = *(uint8_t *const *)(g + fa_en.sources_end_off);
    size_t span = (end >= beg) ? (size_t)(end - beg) : 0U;
    uint32_t nblocks = (span % 48U == 0U) ? (uint32_t)(span / 192U) : 0U;
    if (nblocks == 0U) return 0;
    double drain = (*(const uint8_t *)(g + fa_en.drain_applied_off) != 0)
                 ? 0.0 : *(const double *)(g + fa_en.drain_off);
    out->group      = g_ptr;
    out->beg        = beg;
    out->end        = end;
    out->limit      = limit;
    out->drain      = drain;
    out->nblocks    = nblocks;
    out->nsrc       = (uint32_t)(span / 48U);
    out->is_dbl_max = (uint8_t)is_dbl_max;
    return 1;
}

static int en_win_sub_should_visit(const uint8_t *g, const uint8_t *sub_obj, const void *node_parent) {
    const uint8_t *const *sbeg = *(const uint8_t *const *const *)(g + fa_en.grp_subs_beg_off);
    const uint8_t *const *send = *(const uint8_t *const *const *)(g + fa_en.grp_subs_end_off);
    for (const uint8_t *const *sp = sbeg; sp < send; sp++) {
        const uint8_t *sn = *sp;
        if (sn == sub_obj) return 1;
        if (!sn) return 0;
        const void *sparent = *(const void *const *)(sn + fa_en.sub_parent_off);
        if (sparent == node_parent) return 0;
    }
    return 0;
}

static int en_win_commit_item(EnSparseCtx *ctx, EnWinPool *p, uint32_t idx, double *out_sum) {
    const EnWinDesc *d = &p->descs[idx];
    const EnWinRes  *r = &p->results[idx];
    uint8_t *g = (uint8_t *)d->group;
    double drain = (*(g + fa_en.drain_applied_off) != 0) ? 0.0 : *(const double *)(g + fa_en.drain_off);
    double limit = *(const double *)(g + fa_en.limit_off);
    uint8_t *beg = *(uint8_t **)(g + fa_en.sources_beg_off);
    uint8_t *end = *(uint8_t **)(g + fa_en.sources_end_off);
    if (__builtin_expect(*(g + fa_en.var_buf_off) == 1 || beg != d->beg || end != d->end ||
                         memcmp(&limit, &d->limit, 8) != 0 || memcmp(&drain, &d->drain, 8) != 0, 0)) {
        return 0;
    }
    *(double *)(g + fa_en.demand_total_off) = r->sum;
    if (en_sparse_active && ctx) {
        if (!r->too_dense && ctx->pending_used < EN_SP_TABLE_MAX_USE &&
            en_sp_ensure_log(ctx, r->nchanged)) {
            const uint32_t *src_log = (r->worker_id == 0U)
                ? p->owner_log_buf
                : p->helpers[r->worker_id - 1U].log_buf;
            if (r->nchanged > 0U) {
                memcpy(ctx->log_buf + ctx->log_used, src_log + r->log_off,
                       (size_t)r->nchanged * sizeof(uint32_t));
            }
            EnSparseSlot ent;
            ent.group      = d->group;
            ent.beg        = d->beg;
            ent.end        = d->end;
            ent.limit      = d->limit;
            ent.drain      = d->drain;
            ent.log_off    = ctx->log_used;
            ent.nchanged   = r->nchanged;
            ent.nblocks    = d->nblocks;
            ent.gen        = ctx->gen;
            ent.is_dbl_max = d->is_dbl_max;
            ent.too_dense  = 0U;
            ctx->log_used += r->nchanged;
            en_sp_insert(ctx, &ent);
        } else {
            en_sp_invalidate(ctx, d->group);
            if (__builtin_expect(cfg_stats >= 2 && r->too_dense, 0)) {
                __atomic_fetch_add(&en_sp_stat_too_dense, 1ULL, __ATOMIC_RELAXED);
                __atomic_fetch_add(&en_sp_stat_too_dense_blocks, (uint64_t)d->nblocks, __ATOMIC_RELAXED);
            }
        }
    }
    *out_sum = r->sum;
    return 1;
}

__attribute__((target("avx2")))
static int fa_esg_gd_window_try(EnSparseCtx *ctx, void *g_ptr, int zero_skip, double *out_sum) {
    if (!ctx || ctx->depth != 1 || !ctx->win_cur_mgr || !fa_en.win_valid) return 0;
    EnWinPool *p = en_win_pool;

    // 1. Active precomputed window hit check
    if (ctx->win_active_pos < ctx->win_active_cnt && p) {
        if (p->descs[ctx->win_active_pos].group == g_ptr) {
            if (en_win_commit_item(ctx, p, ctx->win_active_pos, out_sum)) {
                ctx->win_active_pos++;
                return 1;
            }
            ctx->win_active_pos = ctx->win_active_cnt;
            par_stat_desync++;
            return 0;
        }
        EnWinDesc tmp;
        if (!en_win_fill_desc(g_ptr, &tmp)) return 0;
        ctx->win_active_pos = ctx->win_active_cnt;
        par_stat_desync++;
        return 0;
    }

    // 2. Skip-window fast path
    if (ctx->win_skip_pos < ctx->win_skip_cnt) {
        if (ctx->win_skip_groups[ctx->win_skip_pos] == g_ptr) {
            ctx->win_skip_pos++;
            return 0;
        }
        EnWinDesc tmp;
        if (!en_win_fill_desc(g_ptr, &tmp)) return 0;
        ctx->win_skip_pos = ctx->win_skip_cnt;
    }

    // 3. Start new Mode B window at g_ptr
    EnWinDesc first;
    if (!en_win_fill_desc(g_ptr, &first)) return 0;
    if (p && (p->init_failed || p->disabled)) return 0;

    const uint8_t *mgr = (const uint8_t *)ctx->win_cur_mgr;
    const uint8_t *nets_sent = mgr + fa_en.mgr_nets_off;
    const uint8_t *net_node = ctx->win_next_net;
    const uint8_t *sub_node = ctx->win_cur_sub;
    void *const *gp = ctx->win_cur_gp;
    if (!net_node) {
        net_node = *(const uint8_t *const *)nets_sent;
        sub_node = NULL;
        gp = NULL;
    }

    // Advance cursor to g_ptr
    uint32_t guard = 0U;
    int found = 0;
    while (net_node != nets_sent && !found) {
        if (!net_node) return 0;
        const uint8_t *subs_sent = net_node + fa_en.net_subs_off;
        if (!sub_node) {
            sub_node = *(const uint8_t *const *)subs_sent;
            gp = NULL;
        }
        while (sub_node != subs_sent && !found) {
            const uint8_t *sub_obj = sub_node + fa_en.sub_node_delta;
            const void *node_parent = *(const void *const *)(sub_node + fa_en.node_parent_off);
            void *const *gend = *(void *const *const *)(sub_node + fa_en.sub_grps_end_off);
            if (!gp) gp = *(void *const *const *)(sub_node + fa_en.sub_grps_beg_off);
            while (gp < gend) {
                if (++guard > 65536U) { par_stat_miss++; return 0; }
                void *cand = *gp++;
                if (!cand) continue;
                if (!en_win_sub_should_visit((const uint8_t *)cand, sub_obj, node_parent)) continue;
                uint8_t pr = *(const uint8_t *)((const uint8_t *)cand + fa_en.grp_prio_off);
                if (pr > fa_en.prio_max || !(fa_en.prio_gd_mask & (1U << pr))) continue;
                if (cand == g_ptr) { found = 1; break; }
            }
            if (!found) {
                sub_node = *(const uint8_t *const *)sub_node;
                gp = NULL;
            }
        }
        if (!found) {
            net_node = *(const uint8_t *const *)net_node;
            sub_node = NULL;
            gp = NULL;
        }
    }
    if (!found) { par_stat_miss++; return 0; }

    int n_helpers = en_win_mode_helpers(cfg_en_window);
    p = en_win_ensure_pool(n_helpers);
    if (!p) return 0;

    // Collect Mode B window within net_node starting with first (g_ptr)
    p->descs[0] = first;
    uint32_t k = 1U;
    uint64_t total_srcs = first.nsrc;
    const uint8_t *subs_sent = net_node + fa_en.net_subs_off;
    int stop_win = 0;

    while (sub_node != subs_sent && !stop_win) {
        const uint8_t *sub_obj = sub_node + fa_en.sub_node_delta;
        const void *node_parent = *(const void *const *)(sub_node + fa_en.node_parent_off);
        void *const *gend = *(void *const *const *)(sub_node + fa_en.sub_grps_end_off);
        if (!gp) gp = *(void *const *const *)(sub_node + fa_en.sub_grps_beg_off);
        while (gp < gend) {
            void *cand = *gp;
            if (!cand) { stop_win = 1; break; }
            if (!en_win_sub_should_visit((const uint8_t *)cand, sub_obj, node_parent)) {
                gp++;
                continue;
            }
            uint8_t pr = *(const uint8_t *)((const uint8_t *)cand + fa_en.grp_prio_off);
            if (pr > fa_en.prio_max) { stop_win = 1; break; }
            uint32_t pbit = 1U << pr;
            if (fa_en.prio_nocall_mask & pbit) { gp++; continue; }
            if (!(fa_en.prio_gd_mask & pbit)) { stop_win = 1; break; }

            EnWinDesc d;
            if (!en_win_fill_desc(cand, &d)) { gp++; continue; }
            if (k >= EN_WIN_MAX_ITEMS) { stop_win = 1; break; }
            int dup_or_ov = 0;
            for (uint32_t i = 0U; i < k; i++) {
                if (p->descs[i].group == d.group ||
                    ((uintptr_t)d.beg < (uintptr_t)p->descs[i].end &&
                     (uintptr_t)p->descs[i].beg < (uintptr_t)d.end)) {
                    dup_or_ov = 1;
                    break;
                }
            }
            if (dup_or_ov) { stop_win = 1; break; }
            p->descs[k++] = d;
            total_srcs += d.nsrc;
            gp++;
        }
        if (!stop_win) {
            sub_node = *(const uint8_t *const *)sub_node;
            gp = NULL;
        }
    }

    // Save cursor right after this window
    ctx->win_next_net = (sub_node == subs_sent) ? *(const uint8_t *const *)net_node : net_node;
    ctx->win_cur_sub  = (sub_node == subs_sent) ? NULL : sub_node;
    ctx->win_cur_gp   = (sub_node == subs_sent) ? NULL : gp;

    if (k < 2U || total_srcs < (uint64_t)cfg_en_window_min) {
        par_stat_small_skip++;
        for (uint32_t i = 1U; i < k; i++) ctx->win_skip_groups[i - 1U] = p->descs[i].group;
        ctx->win_skip_cnt = k - 1U;
        ctx->win_skip_pos = 0U;
        return 0;
    }

    // LPT assignment across (1 + n_helpers) workers
    uint32_t order[EN_WIN_MAX_ITEMS];
    for (uint32_t i = 0U; i < k; i++) order[i] = i;
    for (uint32_t i = 1U; i < k; i++) {
        uint32_t key = order[i];
        uint32_t kv = p->descs[key].nsrc;
        uint32_t j = i;
        while (j > 0U && p->descs[order[j - 1U]].nsrc < kv) {
            order[j] = order[j - 1U];
            j--;
        }
        order[j] = key;
    }

    int nw = 1 + p->n_helpers;
    uint64_t load[4] = {0ULL, 0ULL, 0ULL, 0ULL};
    p->owner_n = 0U;
    for (int w = 0; w < p->n_helpers; w++) p->helpers[w].n_assign = 0U;
    for (uint32_t i = 0U; i < k; i++) {
        uint32_t idx = order[i];
        int best = 0;
        for (int w = 1; w < nw; w++) {
            if (load[w] < load[best]) best = w;
        }
        load[best] += p->descs[idx].nsrc;
        if (best == 0) p->owner_assign[p->owner_n++] = idx;
        else {
            EnWinHelper *h = &p->helpers[best - 1];
            h->assign_idx[h->n_assign++] = idx;
        }
    }
    uint64_t max_load = load[0];
    int any_helper = 0;
    for (int w = 1; w < nw; w++) {
        if (load[w] > max_load) max_load = load[w];
        if (p->helpers[w - 1].n_assign > 0U) any_helper = 1;
    }
    if (!any_helper || max_load * 100ULL > total_srcs * 85ULL) {
        par_stat_unbal++;
        for (uint32_t i = 1U; i < k; i++) ctx->win_skip_groups[i - 1U] = p->descs[i].group;
        ctx->win_skip_cnt = k - 1U;
        ctx->win_skip_pos = 0U;
        return 0;
    }

    // Dispatch helpers
    __atomic_store_n(&p->phase_active, 1, __ATOMIC_RELEASE);
    p->job_mxcsr     = _mm_getcsr();
    p->job_zero_skip = zero_skip;
    p->job_want_log  = en_sparse_active;

    for (int w = 0; w < p->n_helpers; w++) {
        EnWinHelper *h = &p->helpers[w];
        if (h->n_assign == 0U) continue;
        uint32_t next = ++h->owner_seq;
        __atomic_store_n(&h->cmd_seq, next, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&h->sleeping, __ATOMIC_SEQ_CST) != 0U) {
            syscall(SYS_futex, &h->cmd_seq, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
        }
    }

    // Owner executes its own slice
    uint32_t o_log_used = 0U;
    for (uint32_t a = 0U; a < p->owner_n; a++) {
        uint32_t idx = p->owner_assign[a];
        const EnWinDesc *desc = &p->descs[idx];
        int can_l = p->job_want_log && (desc->nblocks + 1U <= EN_WIN_LOG_CAP - o_log_used);
        EnWinRes r;
        fa_esg_gd_scan_pure(desc, can_l ? (p->owner_log_buf + o_log_used) : NULL,
                            p->job_zero_skip, can_l, &r);
        r.log_off = o_log_used;
        r.worker_id = 0U;
        if (can_l && !r.too_dense) o_log_used += r.nchanged;
        p->results[idx] = r;
    }

    // Join all dispatched helpers BEFORE any write to game state
    for (int w = 0; w < p->n_helpers; w++) {
        EnWinHelper *h = &p->helpers[w];
        if (h->n_assign == 0U) continue;
        while (__atomic_load_n(&h->done_seq, __ATOMIC_ACQUIRE) != h->owner_seq) {
            __builtin_ia32_pause();
        }
    }

    par_stat_dispatches++;
    par_stat_grps += k;
    par_stat_srcs += total_srcs;

    // Optional bitwise shadow verifier (mode 3)
    if (cfg_en_window == 3) {
        int mm = 0;
        for (uint32_t i = 0U; i < k; i++) {
            const EnWinDesc *desc = &p->descs[i];
            const EnWinRes  *res  = &p->results[i];
            EnWinRes ref;
            int can_l = p->job_want_log && (desc->nblocks + 1U <= EN_WIN_LOG_CAP);
            fa_esg_gd_scan_pure(desc, can_l ? p->shadow_log_buf : NULL,
                                p->job_zero_skip, can_l, &ref);
            if (memcmp(&res->sum, &ref.sum, 8) != 0 ||
                res->nchanged != ref.nchanged ||
                res->too_dense != ref.too_dense) {
                mm = 1;
            } else if (can_l && !res->too_dense && res->nchanged > 0U) {
                const uint32_t *plog = (res->worker_id == 0U)
                    ? p->owner_log_buf
                    : p->helpers[res->worker_id - 1U].log_buf;
                if (memcmp(plog + res->log_off, p->shadow_log_buf,
                           (size_t)res->nchanged * sizeof(uint32_t)) != 0) {
                    mm = 1;
                }
            }
            par_stat_shadow_checked++;
            if (mm) {
                par_stat_shadow_mismatch++;
                p->disabled = 1;
                break;
            }
        }
    }

    ctx->win_active_cnt = k;
    ctx->win_active_pos = 0U;
    if (en_win_commit_item(ctx, p, 0U, out_sum)) {
        ctx->win_active_pos = 1U;
        return 1;
    }
    ctx->win_active_pos = ctx->win_active_cnt;
    par_stat_desync++;
    return 0;
}

__attribute__((target("avx2")))
static int fa_esg_gd_window_try_cur(void *g_ptr, int zero_skip, double *out_sum) {
    return fa_esg_gd_window_try(tls_en_sp_ctx, g_ptr, zero_skip, out_sum);
}

static void fa_en_window_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    buf[0] = '\0';
    if (cfg_en_window == 1 || cfg_en_window == 3 || cfg_en_window == 4 || cfg_en_window == 5) {
        EnWinPool *p = en_win_pool;
        snprintf(buf, cap,
            "[FA EN WIN PAR] mode=%d helpers=%d min=%d active=%d dis=%d "
            "dispatches=%lu grps=%lu srcs=%lu small_skip=%lu unbal=%lu desync=%lu miss=%lu "
            "shadow=[chk=%lu,mm=%lu]\n",
            cfg_en_window, en_win_mode_helpers(cfg_en_window), cfg_en_window_min,
            en_window_par_active, p ? p->disabled : 0,
            (unsigned long)par_stat_dispatches,
            (unsigned long)par_stat_grps,
            (unsigned long)par_stat_srcs,
            (unsigned long)par_stat_small_skip,
            (unsigned long)par_stat_unbal,
            (unsigned long)par_stat_desync,
            (unsigned long)par_stat_miss,
            (unsigned long)par_stat_shadow_checked,
            (unsigned long)par_stat_shadow_mismatch);
        return;
    }
    EnWinDiagCtx *d = en_win_diag;
    if (!d || d->ticks == 0ULL) return;
    double ticks = (double)d->ticks;
    double enm = (d->enm_cyc > 0ULL) ? (double)d->enm_cyc : 1.0;
    double gdc = (d->gd_cyc > 0ULL) ? (double)d->gd_cyc : 1.0;
    int pos = 0;

    pos += snprintf(buf + pos, cap - (size_t)pos,
        "[FA EN WIN] ticks=%lu nets/t=%.1f nets1k/t=%.1f subs/t=%.1f g_vis/t=%.1f g_dedup/t=%.1f "
        "seq=[ok=%lu,mm=%lu,lenmm=%lu] da_nz=%lu abort=%lu "
        "cyc/t=[enm=%.0f,gd=%.0f(%.1f%%),ud=%.0f(%.1f%%)]\n",
        (unsigned long)d->ticks,
        (double)d->nets / ticks, (double)d->nets_with_1k / ticks, (double)d->subs / ticks,
        (double)d->grp_visited / ticks, (double)d->grp_dedup_skip / ticks,
        (unsigned long)d->seq_match, (unsigned long)d->seq_mismatch,
        (unsigned long)d->seq_len_mismatch, (unsigned long)d->da_nonzero_at_gd,
        (unsigned long)d->walk_abort,
        (double)d->enm_cyc / ticks,
        (double)d->gd_cyc / ticks, 100.0 * (double)d->gd_cyc / enm,
        (double)d->ud_cyc / ticks, 100.0 * (double)d->ud_cyc / enm);

    if ((size_t)pos < cap) {
        pos += snprintf(buf + pos, cap - (size_t)pos,
            "[FA EN WIN PRIO] cnt=[%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu] "
            "rej=[vb=%lu,lim0=%lu,sm=%lu,dupa=%lu,ova=%lu,dupb=%lu,ovb=%lu] "
            "brk=[sub=%lu,nc=%lu,call=%lu,oob=%lu] top_g=[%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu]\n",
            (unsigned long)d->prio_cnt[0], (unsigned long)d->prio_cnt[1],
            (unsigned long)d->prio_cnt[2], (unsigned long)d->prio_cnt[3],
            (unsigned long)d->prio_cnt[4], (unsigned long)d->prio_cnt[5],
            (unsigned long)d->prio_cnt[6], (unsigned long)d->prio_cnt[7],
            (unsigned long)d->prio_cnt[8],
            (unsigned long)d->rej_vb, (unsigned long)d->rej_lim0, (unsigned long)d->rej_small,
            (unsigned long)d->rej_dup_a, (unsigned long)d->rej_overlap_a,
            (unsigned long)d->rej_dup_b, (unsigned long)d->rej_overlap_b,
            (unsigned long)d->brk_sub, (unsigned long)d->brk_prio_nc,
            (unsigned long)d->brk_prio_call, (unsigned long)d->brk_prio_oob,
            (unsigned long)d->top_grp_srcs[0], (unsigned long)d->top_grp_srcs[1],
            (unsigned long)d->top_grp_srcs[2], (unsigned long)d->top_grp_srcs[3],
            (unsigned long)d->top_grp_srcs[4], (unsigned long)d->top_grp_srcs[5],
            (unsigned long)d->top_grp_srcs[6], (unsigned long)d->top_grp_srcs[7]);
    }
    en_win_format_mode(buf, cap, &pos, "A", &d->mode[0], ticks);
    en_win_format_mode(buf, cap, &pos, "B", &d->mode[1], ticks);
    if ((size_t)pos < cap) {
        pos += snprintf(buf + pos, cap - (size_t)pos,
            "[FA EN WIN GD] bkt=[<64:%lu(%.1f%%),64:%lu(%.1f%%),256:%lu(%.1f%%),1k:%lu(%.1f%%),4k+:%lu(%.1f%%)]\n",
            (unsigned long)d->gd_calls_bkt[0], 100.0 * (double)d->gd_cyc_bkt[0] / gdc,
            (unsigned long)d->gd_calls_bkt[1], 100.0 * (double)d->gd_cyc_bkt[1] / gdc,
            (unsigned long)d->gd_calls_bkt[2], 100.0 * (double)d->gd_cyc_bkt[2] / gdc,
            (unsigned long)d->gd_calls_bkt[3], 100.0 * (double)d->gd_cyc_bkt[3] / gdc,
            (unsigned long)d->gd_calls_bkt[4], 100.0 * (double)d->gd_cyc_bkt[4] / gdc);
    }
}

// Each worker calls this in every tick and the game lets the first one in. The others must
// not touch the state of the one which runs, and the game's own flag is only set inside the
// update. So the same decision is made here first, the game's flag then ends later calls.

static void fa_enm_update_wrap(void *mgr, uint32_t tick) {
    void *running = NULL;
    if (!__atomic_compare_exchange_n(&en_upd_running, &running, mgr, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        if (running != mgr) en_orig_enm_upd(mgr, tick);
        return;
    }
    EnSparseCtx *ctx = en_sp_get_ctx();
    if (!ctx || (fa_en.win_valid &&
                 __atomic_load_n((const uint8_t *)mgr + fa_en.mgr_busy_off, __ATOMIC_RELAXED) != 0)) {
        en_orig_enm_upd(mgr, tick);
        __atomic_store_n(&en_upd_running, NULL, __ATOMIC_RELEASE);
        return;
    }
    ctx->depth++;
    if (ctx->depth == 1) {
        en_sp_reset_table(ctx);
        if (__builtin_expect(en_lazy_active, 0)) fa_en_lazy_begin_enm(mgr);
        ctx->win_cur_mgr    = mgr;
        ctx->win_walked     = 0;
        ctx->win_next_net   = NULL;
        ctx->win_cur_net    = NULL;
        ctx->win_cur_sub    = NULL;
        ctx->win_cur_gp     = NULL;
        ctx->win_active_cnt = 0U;
        ctx->win_active_pos = 0U;
        ctx->win_skip_cnt   = 0U;
        ctx->win_skip_pos   = 0U;
    }
    uint64_t t0 = 0ULL;
    if (__builtin_expect(en_window_diag_active && ctx->depth == 1, 0)) {
        t0 = en_rdtsc();
    }
    en_orig_enm_upd(mgr, tick);
    if (__builtin_expect(en_window_diag_active && ctx->depth == 1, 0)) {
        if (ctx->win_walked && en_win_diag) {
            uint64_t dt = en_rdtsc() - t0;
            if (dt > en_win_diag->last_walk_cyc) dt -= en_win_diag->last_walk_cyc;
            else dt = 0ULL;
            en_win_diag->enm_cyc += dt;
            if (en_win_diag->pred_idx != en_win_diag->pred_count) {
                en_win_diag->seq_len_mismatch++;
            }
        }
    }
    if (ctx->depth == 1) {
        if (__builtin_expect(en_lazy_active, 0)) fa_en_lazy_end_enm(mgr);
        if (__builtin_expect(en_window_par_active && en_win_pool != NULL, 0)) {
            if (__atomic_load_n(&en_win_pool->phase_active, __ATOMIC_RELAXED) != 0) {
                __atomic_store_n(&en_win_pool->phase_active, 0, __ATOMIC_RELEASE);
            }
        }
        ctx->win_cur_mgr    = NULL;
        ctx->win_walked     = 0;
        ctx->win_active_cnt = 0U;
        ctx->win_skip_cnt   = 0U;
        if (__builtin_expect(cfg_stats >= 2, 0) && ctx->pending_live > 0U) {
            __atomic_fetch_add(&en_sp_stat_unconsumed, (uint64_t)ctx->pending_live, __ATOMIC_RELAXED);
        }
        en_sp_reset_table(ctx);
    }
    ctx->depth--;
    __atomic_store_n(&en_upd_running, NULL, __ATOMIC_RELEASE);
}

__attribute__((target("avx2")))
static inline __attribute__((always_inline))
double fa_esg_gd_sparse_impl(void *g_ptr, int zero_skip, int do_pf, int diag_mode) {
    EnSparseCtx *ctx = tls_en_sp_ctx;
    uint8_t *g = (uint8_t *)g_ptr;
    const uint32_t da_off  = fa_en.drain_applied_off;
    const uint32_t dr_off  = fa_en.drain_off;
    const uint32_t vb_off  = fa_en.var_buf_off;
    const uint32_t lim_off = fa_en.limit_off;
    const uint32_t sb_off  = fa_en.sources_beg_off;
    const uint32_t se_off  = fa_en.sources_end_off;
    const uint32_t dt_off  = fa_en.demand_total_off;
    const uint32_t buf_off = fa_en.src_buf_off;

    if (__builtin_expect(*(g + vb_off) == 1, 0)) {
        if (ctx && ctx->depth == 1) en_sp_invalidate(ctx, g_ptr);
        if (__builtin_expect(cfg_stats >= 2, 0)) {
            __atomic_fetch_add(&en_sp_stat_gd_varbuf, 1ULL, __ATOMIC_RELAXED);
        }
        return en_orig_getdemand(g_ptr);
    }

    double drain = (*(g + da_off) != 0) ? 0.0 : *(const double *)(g + dr_off);
    double limit = *(const double *)(g + lim_off);
    uint8_t *beg = *(uint8_t **)(g + sb_off);
    uint8_t *end = *(uint8_t **)(g + se_off);
    const int is_dbl_max = (limit == DBL_MAX);

    size_t span = (end >= beg) ? (size_t)(end - beg) : 0U;
    uint32_t nblocks = (span % 48U == 0U) ? (uint32_t)(span / 192U) : 0U;
    int can_log = (ctx != NULL && ctx->depth == 1 && ctx->log_buf != NULL &&
                   (is_dbl_max || limit != 0.0) &&
                   nblocks > 0U && nblocks < (1U << 28) &&
                   ctx->pending_used < EN_SP_TABLE_MAX_USE &&
                   en_sp_ensure_log(ctx, nblocks + 1U));

    if (!can_log) {
        if (ctx && ctx->depth == 1) en_sp_invalidate(ctx, g_ptr);
        return fa_esg_getdemand_impl(g_ptr, zero_skip, do_pf);
    }

    uint32_t *log_dst = ctx->log_buf + ctx->log_used;
    uint32_t nchanged = 0U, blk = 0U;
    uint8_t *p = beg;
    double sum = 0.0;

    const __m256d vdrain = _mm256_set1_pd(drain);
    const __m256d vzero  = _mm256_setzero_pd();
    const __m256d vlimit = _mm256_set1_pd(limit);

    if (is_dbl_max) {
        while (p + 192 <= end) {
            if (do_pf) {
                __builtin_prefetch(p + 768, 0, 3);
                __builtin_prefetch(p + 896, 0, 3);
            }
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1 = _mm256_sub_pd(vbuf, vdrain);
            __m256d vt2 = _mm256_max_pd(vzero, vt1);
            __m256d vd  = _mm256_sub_pd(vbsz, vt2);
            __m256i eq  = _mm256_cmpeq_epi64(_mm256_castpd_si256(vbsz), _mm256_castpd_si256(vbuf));
            uint32_t ch = ((uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(eq))) ^ 0xFU;
            log_dst[nchanged] = (blk << 4) | ch;
            nchanged += (ch != 0U);
            blk++;
            if (zero_skip) {
                if (!_mm256_testz_si256(_mm256_castpd_si256(vd), _mm256_castpd_si256(vd))) {
                    double d[4];
                    _mm256_storeu_pd(d, vd);
                    sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
                }
            } else {
                double d[4];
                _mm256_storeu_pd(d, vd);
                sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
            }
            p += 192;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            sum += (s - t2);
            p += 48;
        }
    } else {
        while (p + 192 <= end) {
            if (do_pf) {
                __builtin_prefetch(p + 768, 0, 3);
                __builtin_prefetch(p + 896, 0, 3);
            }
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1 = _mm256_sub_pd(vbuf, vdrain);
            __m256d vt2 = _mm256_max_pd(vzero, vt1);
            __m256d vt3 = _mm256_sub_pd(vbsz, vt2);
            __m256d vd  = _mm256_min_pd(vt3, vlimit);
            __m256d vexp = _mm256_min_pd(vbsz, _mm256_add_pd(vt2, vlimit));
            __m256i eq   = _mm256_cmpeq_epi64(_mm256_castpd_si256(vexp), _mm256_castpd_si256(vbuf));
            uint32_t ch  = ((uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(eq))) ^ 0xFU;
            log_dst[nchanged] = (blk << 4) | ch;
            nchanged += (ch != 0U);
            blk++;
            if (zero_skip) {
                if (!_mm256_testz_si256(_mm256_castpd_si256(vd), _mm256_castpd_si256(vd))) {
                    double d[4];
                    _mm256_storeu_pd(d, vd);
                    sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
                }
            } else {
                double d[4];
                _mm256_storeu_pd(d, vd);
                sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
            }
            p += 192;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            double t3 = s - t2;
            double d  = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(t3), _mm_set_sd(limit)));
            sum += d;
            p += 48;
        }
    }

    *(double *)(g + dt_off) = sum;

    int too_dense = ((uint64_t)nchanged * 100ULL > (uint64_t)nblocks * (uint64_t)cfg_en_sparse_thresh);
    if (!too_dense || diag_mode) {
        EnSparseSlot ent;
        ent.group      = g_ptr;
        ent.beg        = beg;
        ent.end        = end;
        ent.limit      = limit;
        ent.drain      = drain;
        ent.log_off    = ctx->log_used;
        ent.nchanged   = nchanged;
        ent.nblocks    = nblocks;
        ent.gen        = ctx->gen;
        ent.is_dbl_max = (uint8_t)is_dbl_max;
        ent.too_dense  = (uint8_t)too_dense;
        ctx->log_used += nchanged;
        en_sp_insert(ctx, &ent);
    } else {
        en_sp_invalidate(ctx, g_ptr);
        if (__builtin_expect(cfg_stats >= 2, 0)) {
            __atomic_fetch_add(&en_sp_stat_too_dense, 1ULL, __ATOMIC_RELAXED);
            __atomic_fetch_add(&en_sp_stat_too_dense_blocks, (uint64_t)nblocks, __ATOMIC_RELAXED);
        }
    }
    return sum;
}

__attribute__((target("avx2")))
static inline __attribute__((always_inline))
void fa_esg_ud_sparse_impl(void *g_ptr, double factor, void *stats, int do_pf, int diag_mode) {
    EnSparseCtx *ctx = tls_en_sp_ctx;
    EnSparseSlot ent;
    int found = 0;
    if (ctx && ctx->depth == 1 && ctx->pending_live > 0U) {
        found = en_sp_take(ctx, g_ptr, &ent);
    }

    if (factor <= 1e-9) {
        if (found) {
            if (__builtin_expect(cfg_stats >= 2, 0)) {
                __atomic_fetch_add(&en_sp_stat_ud_tiny_factor, 1ULL, __ATOMIC_RELAXED);
            }
            if (ctx->pending_live == 0U) en_sp_reset_table(ctx);
        }
        return;
    }

    uint8_t *g = (uint8_t *)g_ptr;
    const uint32_t da_off  = fa_en.drain_applied_off;
    const uint32_t dr_off  = fa_en.drain_off;
    const uint32_t vb_off  = fa_en.var_buf_off;
    const uint32_t lim_off = fa_en.limit_off;
    const uint32_t sb_off  = fa_en.sources_beg_off;
    const uint32_t se_off  = fa_en.sources_end_off;
    const uint32_t dt_off  = fa_en.demand_total_off;
    const uint32_t buf_off = fa_en.src_buf_off;

    double drain = (*(g + da_off) != 0) ? 0.0 : *(const double *)(g + dr_off);
    uint8_t vb   = *(g + vb_off);
    double limit = *(const double *)(g + lim_off);
    uint8_t *beg = *(uint8_t **)(g + sb_off);
    uint8_t *end = *(uint8_t **)(g + se_off);

    int eligible = found && (vb != 1) && (factor == 1.0) &&
                   (beg == ent.beg) && (end == ent.end) &&
                   (memcmp(&limit, &ent.limit, 8) == 0) &&
                   (memcmp(&drain, &ent.drain, 8) == 0) &&
                   (ent.is_dbl_max || limit != 0.0);

    if (diag_mode) {
        if (eligible) {
            const uint32_t *log = ctx->log_buf + ent.log_off;
            uint32_t li = 0U;
            uint64_t ch_lanes = 0ULL;
            int mismatch = 0;
            const __m256d vdrain = _mm256_set1_pd(drain);
            const __m256d vzero  = _mm256_setzero_pd();
            const __m256d vlimit = _mm256_set1_pd(limit);
            for (uint32_t b = 0U; b < ent.nblocks; b++) {
                const uint8_t *bp = beg + (size_t)b * 192U;
                __m128d p0 = _mm_loadu_pd((const double *)(bp + buf_off));
                __m128d p1 = _mm_loadu_pd((const double *)(bp + 48 + buf_off));
                __m128d p2 = _mm_loadu_pd((const double *)(bp + 96 + buf_off));
                __m128d p3 = _mm_loadu_pd((const double *)(bp + 144 + buf_off));
                __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
                __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
                __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
                __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
                __m256d vexp = ent.is_dbl_max ? vbsz
                    : _mm256_min_pd(vbsz, _mm256_add_pd(_mm256_max_pd(vzero, _mm256_sub_pd(vbuf, vdrain)), vlimit));
                __m256i eq   = _mm256_cmpeq_epi64(_mm256_castpd_si256(vexp), _mm256_castpd_si256(vbuf));
                uint32_t ch  = ((uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(eq))) ^ 0xFU;
                if (ch != 0U) {
                    ch_lanes += (uint64_t)__builtin_popcount(ch);
                    if (li >= ent.nchanged || log[li] != ((b << 4) | ch)) {
                        mismatch = 1;
                    }
                    li++;
                }
            }
            if (li != ent.nchanged) mismatch = 1;
            if (__builtin_expect(cfg_stats >= 2, 0)) {
                if (mismatch) __atomic_fetch_add(&en_sp_stat_verify_mismatch, 1ULL, __ATOMIC_RELAXED);
                __atomic_fetch_add(&en_sp_stat_diag_groups, 1ULL, __ATOMIC_RELAXED);
                __atomic_fetch_add(&en_sp_stat_diag_blocks, (uint64_t)ent.nblocks, __ATOMIC_RELAXED);
                __atomic_fetch_add(&en_sp_stat_diag_ch_blocks, (uint64_t)ent.nchanged, __ATOMIC_RELAXED);
                __atomic_fetch_add(&en_sp_stat_diag_ch_lanes, ch_lanes, __ATOMIC_RELAXED);
                if (ent.is_dbl_max) __atomic_fetch_add(&en_sp_stat_diag_dblmax_groups, 1ULL, __ATOMIC_RELAXED);
                else __atomic_fetch_add(&en_sp_stat_diag_lim_groups, 1ULL, __ATOMIC_RELAXED);
                uint64_t pct = (ent.nblocks > 0U) ? ((uint64_t)ent.nchanged * 100ULL + ent.nblocks - 1U) / ent.nblocks : 0ULL;
                int hb = (ent.nchanged == 0U) ? 0 : (pct <= 5ULL) ? 1 : (pct <= 15ULL) ? 2 : (pct <= 25ULL) ? 3 : (pct <= 50ULL) ? 4 : 5;
                __atomic_fetch_add(&en_sp_stat_diag_hist[hb], (uint64_t)ent.nblocks, __ATOMIC_RELAXED);
            }
        } else if (__builtin_expect(cfg_stats >= 2, 0)) {
            if (!found) __atomic_fetch_add(&en_sp_stat_fb_not_found, 1ULL, __ATOMIC_RELAXED);
            else if (vb == 1) __atomic_fetch_add(&en_sp_stat_fb_varbuf, 1ULL, __ATOMIC_RELAXED);
            else if (factor != 1.0) __atomic_fetch_add(&en_sp_stat_fb_factor_lt1, 1ULL, __ATOMIC_RELAXED);
            else __atomic_fetch_add(&en_sp_stat_fb_param, 1ULL, __ATOMIC_RELAXED);
        }
        if (found && ctx->pending_live == 0U) en_sp_reset_table(ctx);
        fa_esg_usedemand_impl(g_ptr, factor, stats, 0);
        return;
    }

    if (eligible && !ent.too_dense) {
        const uint32_t *log = ctx->log_buf + ent.log_off;
        const uint32_t nch = ent.nchanged;
        if (ent.is_dbl_max) {
            for (uint32_t j = 0U; j < nch; j++) {
                if (do_pf && j + 20U < nch) {
                    __builtin_prefetch(beg + (size_t)(log[j + 20U] >> 4) * 192U + buf_off, 0, 3);
                }
                uint32_t rec = log[j];
                uint8_t *bp = beg + (size_t)(rec >> 4) * 192U;
                uint32_t mask = rec & 0xFU;
                while (mask) {
                    uint32_t lane = (uint32_t)__builtin_ctz(mask);
                    uint8_t *sp = bp + (size_t)lane * 48U;
                    *(double *)(sp + buf_off) = *(const double *)(sp + buf_off + 8U);
                    mask &= mask - 1U;
                }
            }
            uint8_t *p = beg + (size_t)ent.nblocks * 192U;
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                double s = *(const double *)(p + buf_off + 8U);
                fa_esg_ud_store_if_changed(p, buf_off, b, s);
                p += 48;
            }
        } else {
            const __m128d vz = _mm_setzero_pd();
            const __m128d vd = _mm_set_sd(drain);
            const __m128d vl = _mm_set_sd(limit);
            for (uint32_t j = 0U; j < nch; j++) {
                if (do_pf && j + 20U < nch) {
                    __builtin_prefetch(beg + (size_t)(log[j + 20U] >> 4) * 192U + buf_off, 0, 3);
                }
                uint32_t rec = log[j];
                uint8_t *bp = beg + (size_t)(rec >> 4) * 192U;
                uint32_t mask = rec & 0xFU;
                while (mask) {
                    uint32_t lane = (uint32_t)__builtin_ctz(mask);
                    uint8_t *sp = bp + (size_t)lane * 48U;
                    double b = *(const double *)(sp + buf_off);
                    double s = *(const double *)(sp + buf_off + 8U);
                    __m128d t2 = _mm_max_sd(vz, _mm_sub_sd(_mm_set_sd(b), vd));
                    __m128d t3 = _mm_add_sd(t2, vl);
                    *(double *)(sp + buf_off) = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(s), t3));
                    mask &= mask - 1U;
                }
            }
            uint8_t *p = beg + (size_t)ent.nblocks * 192U;
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                double s = *(const double *)(p + buf_off + 8U);
                __m128d t2 = _mm_max_sd(vz, _mm_sub_sd(_mm_set_sd(b), vd));
                __m128d t3 = _mm_add_sd(t2, vl);
                double nb  = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(s), t3));
                fa_esg_ud_store_if_changed(p, buf_off, b, nb);
                p += 48;
            }
        }
        *(g + da_off) = 1;
        float total_f = (float)(*(const double *)(g + dt_off) * factor);
        float *slot = ((en_flatmap_sub_fn)fa_en.flatmap_sub_fn)(stats, g + fa_en.entity_id_off);
        *slot += total_f;
        *(double *)(g + dt_off) = -1.0;

        if (__builtin_expect(cfg_stats >= 2, 0)) {
            __atomic_fetch_add(&en_sp_stat_replay_groups, 1ULL, __ATOMIC_RELAXED);
            __atomic_fetch_add(&en_sp_stat_replay_blocks, (uint64_t)ent.nblocks, __ATOMIC_RELAXED);
            __atomic_fetch_add(&en_sp_stat_replay_ch_blocks, (uint64_t)nch, __ATOMIC_RELAXED);
        }
        if (ctx->pending_live == 0U) en_sp_reset_table(ctx);
        return;
    }

    if (__builtin_expect(cfg_stats >= 2, 0)) {
        if (!found) __atomic_fetch_add(&en_sp_stat_fb_not_found, 1ULL, __ATOMIC_RELAXED);
        else if (vb == 1) __atomic_fetch_add(&en_sp_stat_fb_varbuf, 1ULL, __ATOMIC_RELAXED);
        else if (factor != 1.0) __atomic_fetch_add(&en_sp_stat_fb_factor_lt1, 1ULL, __ATOMIC_RELAXED);
        else __atomic_fetch_add(&en_sp_stat_fb_param, 1ULL, __ATOMIC_RELAXED);
    }
    if (found && ctx->pending_live == 0U) en_sp_reset_table(ctx);
    fa_esg_usedemand_impl(g_ptr, factor, stats, cfg_en_opt == 2);
}

__attribute__((target("avx2"))) static double fa_esg_gd_sparse(void *g) {
    if (__builtin_expect(en_lazy_active, 0)) {
        double lsum = 0.0;
        if (fa_en_lazy_gd(g, &lsum)) return lsum;
    }
    if (__builtin_expect(en_window_par_active, 0)) {
        double wsum = 0.0;
        if (fa_esg_gd_window_try(tls_en_sp_ctx, g, cfg_en_opt != 3, &wsum)) {
            return wsum;
        }
    }
    if (__builtin_expect(en_window_diag_active, 0)) {
        EnSparseCtx *ctx = tls_en_sp_ctx;
        if (ctx && ctx->depth == 1 && ctx->win_cur_mgr != NULL) {
            EnWinDiagCtx *wd = en_win_diag;
            if (!ctx->win_walked) {
                ctx->win_walked = 1;
                wd = en_win_get_diag();
                if (wd) {
                    uint64_t tw0 = en_rdtsc();
                    en_win_diag_walk(wd, ctx->win_cur_mgr);
                    wd->last_walk_cyc = en_rdtsc() - tw0;
                }
            }
            if (wd) {
                if (wd->pred_idx < wd->pred_count && wd->pred_groups[wd->pred_idx] == g) wd->seq_match++;
                else wd->seq_mismatch++;
                wd->pred_idx++;
                const uint8_t *gb = (const uint8_t *)g;
                if (*(gb + fa_en.drain_applied_off) != 0) wd->da_nonzero_at_gd++;
                const uint8_t *sb = *(const uint8_t *const *)(gb + fa_en.sources_beg_off);
                const uint8_t *se = *(const uint8_t *const *)(gb + fa_en.sources_end_off);
                uint64_t ns = (se >= sb) ? (uint64_t)((size_t)(se - sb) / 48U) : 0ULL;
                int b = en_win_gd_bkt(ns);
                uint64_t t0 = en_rdtsc();
                double r = fa_esg_gd_sparse_impl(g, cfg_en_opt != 3, 0, 0);
                uint64_t dt = en_rdtsc() - t0;
                wd->gd_cyc += dt;
                wd->gd_calls_bkt[b]++;
                wd->gd_cyc_bkt[b] += dt;
                return r;
            }
        }
    }
    return fa_esg_gd_sparse_impl(g, cfg_en_opt != 3, 0, 0);
}
__attribute__((target("avx2"))) static double fa_esg_gd_sparse_diag(void *g) { return fa_esg_gd_sparse_impl(g, 1, 0, 1); }
__attribute__((target("avx2"))) static void   fa_esg_ud_sparse_pf(void *g, double f, void *s) {
    if (__builtin_expect(en_lazy_active, 0)) {
        if (fa_en_lazy_ud(g, f, s)) {
            if (tls_en_sp_ctx && tls_en_sp_ctx->depth == 1) en_sp_invalidate(tls_en_sp_ctx, g);
            return;
        }
    }
    if (__builtin_expect(en_window_diag_active, 0)) {
        EnWinDiagCtx *wd = en_win_diag;
        if (wd) {
            uint64_t t0 = en_rdtsc();
            fa_esg_ud_sparse_impl(g, f, s, 1, 0);
            wd->ud_cyc += (en_rdtsc() - t0);
            return;
        }
    }
    fa_esg_ud_sparse_impl(g, f, s, 1, 0);
}
__attribute__((target("avx2"))) static void   fa_esg_ud_sparse_nopf(void *g, double f, void *s) {
    if (__builtin_expect(en_lazy_active, 0) && fa_en_lazy_ud(g, f, s)) {
        if (tls_en_sp_ctx && tls_en_sp_ctx->depth == 1) en_sp_invalidate(tls_en_sp_ctx, g);
        return;
    }
    fa_esg_ud_sparse_impl(g, f, s, 0, 0);
}
__attribute__((target("avx2"))) static void   fa_esg_ud_sparse_diag(void *g, double f, void *s) { fa_esg_ud_sparse_impl(g, f, s, 0, 1); }

static void fa_en_sparse_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    if (cfg_en_sparse == 2) {
        snprintf(buf, cap,
            "[FA EN SPARSE] mode=%d diag_g=%lu(dmax=%lu,lim=%lu) blk=%lu ch_blk=%lu ch_lanes=%lu "
            "hist=[%lu,%lu,%lu,%lu,%lu,%lu] mismatch=%lu dense=%lu(%lu) dup=%lu vb=%lu tiny=%lu unc=%lu fb=[nf=%lu,f=%lu,vb=%lu,p=%lu]\n",
            cfg_en_sparse,
            (unsigned long)en_sp_stat_diag_groups,
            (unsigned long)en_sp_stat_diag_dblmax_groups,
            (unsigned long)en_sp_stat_diag_lim_groups,
            (unsigned long)en_sp_stat_diag_blocks,
            (unsigned long)en_sp_stat_diag_ch_blocks,
            (unsigned long)en_sp_stat_diag_ch_lanes,
            (unsigned long)en_sp_stat_diag_hist[0],
            (unsigned long)en_sp_stat_diag_hist[1],
            (unsigned long)en_sp_stat_diag_hist[2],
            (unsigned long)en_sp_stat_diag_hist[3],
            (unsigned long)en_sp_stat_diag_hist[4],
            (unsigned long)en_sp_stat_diag_hist[5],
            (unsigned long)en_sp_stat_verify_mismatch,
            (unsigned long)en_sp_stat_too_dense,
            (unsigned long)en_sp_stat_too_dense_blocks,
            (unsigned long)en_sp_stat_dup_gd,
            (unsigned long)en_sp_stat_gd_varbuf,
            (unsigned long)en_sp_stat_ud_tiny_factor,
            (unsigned long)en_sp_stat_unconsumed,
            (unsigned long)en_sp_stat_fb_not_found,
            (unsigned long)en_sp_stat_fb_factor_lt1,
            (unsigned long)en_sp_stat_fb_varbuf,
            (unsigned long)en_sp_stat_fb_param);
    } else {
        snprintf(buf, cap,
            "[FA EN SPARSE] mode=%d th=%d replay_g=%lu blk=%lu ch_blk=%lu dense=%lu(%lu) "
            "dup=%lu vb=%lu tiny=%lu unc=%lu fb=[nf=%lu,f=%lu,vb=%lu,p=%lu]\n",
            cfg_en_sparse, cfg_en_sparse_thresh,
            (unsigned long)en_sp_stat_replay_groups,
            (unsigned long)en_sp_stat_replay_blocks,
            (unsigned long)en_sp_stat_replay_ch_blocks,
            (unsigned long)en_sp_stat_too_dense,
            (unsigned long)en_sp_stat_too_dense_blocks,
            (unsigned long)en_sp_stat_dup_gd,
            (unsigned long)en_sp_stat_gd_varbuf,
            (unsigned long)en_sp_stat_ud_tiny_factor,
            (unsigned long)en_sp_stat_unconsumed,
            (unsigned long)en_sp_stat_fb_not_found,
            (unsigned long)en_sp_stat_fb_factor_lt1,
            (unsigned long)en_sp_stat_fb_varbuf,
            (unsigned long)en_sp_stat_fb_param);
    }
}

static void install_en_detours(void) {
    if (!cfg_target_proc || (cfg_en_opt <= 0 && cfg_en_sparse <= 0 && cfg_en_window <= 0 && cfg_en_lazy <= 0)) return;
    if (!fa_en.gd_valid || !fa_en.ud_valid || !fa_has_avx2()) return;
    if (cfg_en_lazy > 0) FA_INSTALL("EN_LAZY", &en_lazy_active, fa_en_lazy_install_hooks());
    en_orig_getdemand = (en_getdemand_fn)fa_build_trampoline(fa_en.gd_addr, fa_en.gd_len);
    en_orig_usedemand = (en_usedemand_fn)fa_build_trampoline(fa_en.ud_addr, fa_en.ud_len);
    if (!en_orig_getdemand || !en_orig_usedemand) return;

    if (cfg_en_sparse > 0 && fa_en.enm_upd_valid) {
        en_orig_enm_upd = (en_enm_upd_fn)fa_build_trampoline(fa_en.enm_upd_addr, fa_en.enm_upd_len);
        if (en_orig_enm_upd) {
            en_getdemand_fn gd_fn = (cfg_en_sparse == 2) ? fa_esg_gd_sparse_diag : fa_esg_gd_sparse;
            en_usedemand_fn ud_fn = (cfg_en_sparse == 2) ? fa_esg_ud_sparse_diag
                                  : ((cfg_en_sparse == 3) ? fa_esg_ud_sparse_nopf : fa_esg_ud_sparse_pf);
            if (fa_patch_entry_jmp(fa_en.gd_addr, (void *)gd_fn) &&
                fa_patch_entry_jmp(fa_en.ud_addr, (void *)ud_fn) &&
                fa_patch_entry_jmp(fa_en.enm_upd_addr, (void *)fa_enm_update_wrap)) {
                en_detour_active = 1;
                en_sparse_active = 1;
                if (cfg_en_window == 2 && fa_en.win_valid) {
                    en_window_active = 1;
                    en_window_diag_active = 1;
                } else if ((cfg_en_window == 1 || cfg_en_window == 3 || cfg_en_window == 4 || cfg_en_window == 5) &&
                           fa_en.win_valid) {
                    en_window_active = 1;
                    en_window_par_active = 1;
                }
                if (cfg_en_opt == 4 && fa_en.up_valid) {
                    if (fa_patch_entry_jmp(fa_en.up_addr, (void *)&fa_esg_useprod_avx2)) {
                        en_prod_active = 1;
                    }
                }
                return;
            }
        }
        if (cfg_en_opt > 0) {
            fa_hook_independent();
            fa_hook_absent("FA_EN_SPARSE, only FA_EN_OPT is used", "one of its hooks was refused");
        } else {
            if (cfg_stats) {
                static const char msg[] = "[FA] warn: en_sparse detour failed, skipped\n";
                fa_write_stderr(msg, sizeof(msg) - 1);
            }
            return;
        }
    }

    en_getdemand_fn gd_fn = (cfg_en_opt == 3) ? fa_esg_gd_branchless
                          : ((cfg_en_opt == 2) ? fa_esg_gd_zskip_pf : fa_esg_gd_zskip);
    en_usedemand_fn ud_fn = (cfg_en_opt == 2) ? fa_esg_ud_pf : fa_esg_ud_nopf;

    if (fa_patch_entry_jmp(fa_en.gd_addr, (void *)gd_fn) &&
        fa_patch_entry_jmp(fa_en.ud_addr, (void *)ud_fn)) {
        en_detour_active = 1;
        if (fa_en.enm_upd_valid && fa_en.win_valid) {
            if (cfg_en_window == 2) {
                en_orig_enm_upd = (en_enm_upd_fn)fa_build_trampoline(fa_en.enm_upd_addr, fa_en.enm_upd_len);
                if (en_orig_enm_upd && fa_patch_entry_jmp(fa_en.enm_upd_addr, (void *)fa_enm_update_wrap)) {
                    en_window_active = 1;
                    en_window_diag_active = 1;
                }
            } else if (cfg_en_window == 1 || cfg_en_window == 3 || cfg_en_window == 4 || cfg_en_window == 5) {
                en_orig_enm_upd = (en_enm_upd_fn)fa_build_trampoline(fa_en.enm_upd_addr, fa_en.enm_upd_len);
                if (en_orig_enm_upd && fa_patch_entry_jmp(fa_en.enm_upd_addr, (void *)fa_enm_update_wrap)) {
                    en_window_active = 1;
                    en_window_par_active = 1;
                }
            }
        }
        if (cfg_en_opt == 4 && fa_en.up_valid) {
            if (fa_patch_entry_jmp(fa_en.up_addr, (void *)&fa_esg_useprod_avx2)) {
                en_prod_active = 1;
            }
        }
    } else if (cfg_stats) {
        static const char msg[] = "[FA] warn: en detour mprotect failed, skipped\n";
        fa_write_stderr(msg, sizeof(msg) - 1);
    }
}

#ifdef FA_TESTING
void fa_test_en_setup_prod(uintptr_t flatmap_fn) {
    fa_en.sources_beg_off = 0x28U;
    fa_en.sources_end_off = 0x30U;
    fa_en.src_buf_off     = 0x20U;
    fa_en.out_limit_off   = 0x50U;
    fa_en.prod_total_off  = 0x80U;
    fa_en.stats_prod_off  = 0x18U;
    fa_en.entity_id_off   = 0x08U;
    fa_en.flatmap_sub_fn  = flatmap_fn;
}
void fa_test_esg_useprod(void *g, double factor, void *stats) {
    fa_esg_useprod_avx2(g, factor, stats);
}
void fa_test_en_sparse_setup(uintptr_t flatmap_fn, int thresh) {
    fa_en.drain_applied_off = 0x90U;
    fa_en.drain_off         = 0x58U;
    fa_en.var_buf_off       = 0x61U;
    fa_en.limit_off         = 0x48U;
    fa_en.sources_beg_off   = 0x28U;
    fa_en.sources_end_off   = 0x30U;
    fa_en.demand_total_off  = 0x88U;
    fa_en.src_buf_off       = 0x20U;
    fa_en.entity_id_off     = 0x08U;
    fa_en.flatmap_sub_fn    = flatmap_fn;
    cfg_en_sparse_thresh    = thresh;
    cfg_stats               = 2;
    en_sp_stat_verify_mismatch = 0ULL;
}
void fa_test_en_sparse_begin_upd(void) {
    EnSparseCtx *ctx = en_sp_get_ctx();
    if (!ctx) return;
    ctx->depth++;
    if (ctx->depth == 1) en_sp_reset_table(ctx);
}
void fa_test_en_sparse_end_upd(void) {
    EnSparseCtx *ctx = tls_en_sp_ctx;
    if (!ctx) return;
    if (ctx->depth == 1) en_sp_reset_table(ctx);
    ctx->depth--;
}
__attribute__((target("avx2"))) double fa_test_en_sparse_gd(void *g, int diag) { return fa_esg_gd_sparse_impl(g, 1, 0, diag); }
__attribute__((target("avx2"))) void   fa_test_en_sparse_ud(void *g, double f, void *s, int do_pf, int diag) { fa_esg_ud_sparse_impl(g, f, s, do_pf, diag); }
__attribute__((target("avx2"))) double fa_test_en_dense_gd(void *g) { return fa_esg_getdemand_impl(g, 1, 0); }
__attribute__((target("avx2"))) void   fa_test_en_dense_ud(void *g, double f, void *s) { fa_esg_usedemand_impl(g, f, s, 0); }
uint64_t fa_test_en_sparse_mismatches(void) { return en_sp_stat_verify_mismatch; }

int fa_test_decode_enm_window(const uint8_t *code, size_t len, uintptr_t base_addr,
                              uintptr_t gd_addr, uint32_t out_fields[14]) {
    FaEnInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_enm_window(code, len, base_addr, gd_addr, &info)) return 0;
    if (out_fields) {
        out_fields[0]  = info.mgr_busy_off;
        out_fields[1]  = info.mgr_nets_off;
        out_fields[2]  = info.net_subs_off;
        out_fields[3]  = (uint32_t)info.sub_node_delta;
        out_fields[4]  = info.sub_grps_beg_off;
        out_fields[5]  = info.sub_grps_end_off;
        out_fields[6]  = info.sub_parent_off;
        out_fields[7]  = info.node_parent_off;
        out_fields[8]  = info.grp_subs_beg_off;
        out_fields[9]  = info.grp_subs_end_off;
        out_fields[10] = info.grp_prio_off;
        out_fields[11] = info.prio_max;
        out_fields[12] = info.prio_gd_mask;
        out_fields[13] = info.prio_nocall_mask;
    }
    return 1;
}

// The installed path with sparse logs, the window and lazy beacons, see tests/cases/en_parallel.c
void fa_test_enm_setup(void (*upd)(void *, uint32_t), int window, int window_min, int lazy) {
    fa_en.mgr_busy_off     = 0x90U;
    fa_en.mgr_nets_off     = 0x28U;
    fa_en.net_subs_off     = 0x10U;
    fa_en.sub_node_delta   = -24;
    fa_en.sub_grps_beg_off = 0x38U;
    fa_en.sub_grps_end_off = 0x40U;
    fa_en.sub_parent_off   = 0x38U;
    fa_en.node_parent_off  = 0x20U;
    fa_en.grp_subs_beg_off = 0x10U;
    fa_en.grp_subs_end_off = 0x18U;
    fa_en.grp_prio_off     = 0x60U;
    fa_en.prio_max         = 8U;
    fa_en.prio_gd_mask     = 0x03U;
    fa_en.prio_nocall_mask = 0xfcU;
    fa_en.win_valid        = 1;
    en_orig_enm_upd      = upd;
    cfg_en_sparse        = 1;
    en_sparse_active     = 1;
    cfg_en_window        = window;
    cfg_en_window_min    = window_min;
    en_window_par_active = window > 0;
    en_lazy_active       = lazy;
}
void   fa_test_enm_update(void *mgr, uint32_t tick) { fa_enm_update_wrap(mgr, tick); }
double fa_test_enm_gd(void *g)                      { return fa_esg_gd_sparse(g); }
void   fa_test_enm_ud(void *g, double f, void *s)   { fa_esg_ud_sparse_pf(g, f, s); }
uint64_t fa_test_enm_windows(void)                  { return par_stat_dispatches; }

// Starts the helpers and stops them again, as at the end of the process
int fa_test_en_window_start_stop(int n_helpers) {
    EnWinPool *p = en_win_ensure_pool(n_helpers);
    if (!p) return 0;
    fa_en_window_shutdown();
    for (int i = 0; i < p->n_helpers; i++) {
        munmap(p->helpers[i].log_buf, (size_t)EN_WIN_LOG_CAP * sizeof(uint32_t));
    }
    munmap(p->owner_log_buf, (size_t)EN_WIN_LOG_CAP * sizeof(uint32_t));
    munmap(p->shadow_log_buf, (size_t)EN_WIN_LOG_CAP * sizeof(uint32_t));
    munmap(p, sizeof(EnWinPool));
    en_win_pool = NULL;
    return 1;
}

int fa_test_en_window_diag_run(void *mgr, void **pred_out, uint32_t pred_cap,
                               uint32_t *pred_n, uint64_t out_summary[24]) {
    fa_en.mgr_busy_off     = 0x90U;
    fa_en.mgr_nets_off     = 0x28U;
    fa_en.net_subs_off     = 0x10U;
    fa_en.sub_node_delta   = -24;
    fa_en.sub_grps_beg_off = 0x38U;
    fa_en.sub_grps_end_off = 0x40U;
    fa_en.sub_parent_off   = 0x38U;
    fa_en.node_parent_off  = 0x20U;
    fa_en.grp_subs_beg_off = 0x10U;
    fa_en.grp_subs_end_off = 0x18U;
    fa_en.grp_prio_off     = 0x60U;
    fa_en.prio_max         = 8U;
    fa_en.prio_gd_mask     = 0x03U;
    fa_en.prio_nocall_mask = 0xfcU;
    fa_en.sources_beg_off  = 0x28U;
    fa_en.sources_end_off  = 0x30U;
    fa_en.limit_off        = 0x48U;
    fa_en.var_buf_off      = 0x61U;
    fa_en.win_valid        = 1;

    EnWinDiagCtx *d = en_win_get_diag();
    if (!d) return 0;
    void **saved_pred = d->pred_groups;
    memset(d, 0, sizeof(*d));
    d->pred_groups = saved_pred;

    en_win_diag_walk(d, mgr);

    if (pred_n) *pred_n = d->pred_count;
    if (pred_out && pred_cap > 0U) {
        uint32_t cp = (d->pred_count < pred_cap) ? d->pred_count : pred_cap;
        memcpy(pred_out, d->pred_groups, (size_t)cp * sizeof(void *));
    }
    if (out_summary) {
        out_summary[0]  = d->nets;
        out_summary[1]  = d->subs;
        out_summary[2]  = d->grp_refs;
        out_summary[3]  = d->grp_dedup_skip;
        out_summary[4]  = d->grp_visited;
        out_summary[5]  = d->rej_vb;
        out_summary[6]  = d->rej_lim0;
        out_summary[7]  = d->rej_small;
        out_summary[8]  = d->rej_dup_a;
        out_summary[9]  = d->rej_overlap_a;
        out_summary[10] = d->rej_dup_b;
        out_summary[11] = d->rej_overlap_b;
        out_summary[12] = d->mode[0].wins_total;
        out_summary[13] = d->mode[0].srcs_total;
        out_summary[14] = d->mode[0].sum_prefix2_max;
        out_summary[15] = d->mode[0].sum_lpt2_max;
        out_summary[16] = d->mode[0].sum_lpt4_max;
        out_summary[17] = d->mode[1].wins_total;
        out_summary[18] = d->mode[1].srcs_total;
        out_summary[19] = d->mode[1].sum_prefix2_max;
        out_summary[20] = d->mode[1].sum_lpt2_max;
        out_summary[21] = d->mode[1].sum_lpt4_max;
        out_summary[22] = d->brk_prio_nc;
        out_summary[23] = d->brk_prio_call;
    }
    return 1;
}
#endif

#ifdef __clang__
#pragma STDC FP_CONTRACT DEFAULT
#else
#pragma GCC pop_options
#endif
#else
static uint64_t en_stat_gd_blocks;
static uint64_t en_stat_gd_zero_blocks;
static uint64_t en_stat_ud_blocks;
static uint64_t en_stat_ud_skip_blocks;
static void fa_en_sparse_format_stats(char *buf, size_t cap) { if (buf && cap) buf[0] = '\0'; }
static void fa_en_window_format_stats(char *buf, size_t cap) { if (buf && cap) buf[0] = '\0'; }
static void fa_en_window_shutdown(void) {}
static void fa_en_window_atfork_child(void) {}
static void install_en_detours(void) {}
#endif
