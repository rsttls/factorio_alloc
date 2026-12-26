// ============================================================================
// ElectricSourceGroup AVX2 Bit-Identical Detours (FA_EN_OPT)
// Auto-discovered via .symtab & machine-code decode.
// No FMA or FP reordering: every lane op and reduction order matches native.
// ============================================================================

#if defined(__x86_64__)
#include <immintrin.h>

typedef double (*en_getdemand_fn)(void *);
typedef void   (*en_usedemand_fn)(void *, double, void *);
typedef float *(*en_flatmap_sub_fn)(void *, const void *);

static en_getdemand_fn en_orig_getdemand;
static en_usedemand_fn en_orig_usedemand;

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
            __m256d vt2 = _mm256_max_pd(vt1, vzero);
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
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_set_sd(t1), _mm_setzero_pd()));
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
            __m256d vt2 = _mm256_max_pd(vt1, vzero);
            __m256d vt3 = _mm256_sub_pd(vbsz, vt2);
            __m256d vd  = _mm256_min_pd(vlimit, vt3);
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
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_set_sd(t1), _mm_setzero_pd()));
            double t3 = s - t2;
            double d  = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(limit), _mm_set_sd(t3)));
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
    if (!(factor > 1e-9)) return;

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
                __m256d vt2 = _mm256_max_pd(vt1, vzero);
                __m256d vt3 = _mm256_add_pd(vt2, vlimit);
                __m256d vnew = _mm256_min_pd(vt3, vbsz);
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vnew);
                p += 192;
            }
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                double s = *(const double *)(p + buf_off + 8);
                double t1 = b - drain;
                double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_set_sd(t1), _mm_setzero_pd()));
                double t3 = t2 + limit;
                double nb = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(t3), _mm_set_sd(s)));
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
                __m256d vt2 = _mm256_max_pd(vt1, vzero);
                __m256d vt3 = _mm256_sub_pd(vbsz, vt2);
                __m256d vt4 = _mm256_mul_pd(vt3, vfactor);
                __m256d vt5 = _mm256_add_pd(vt4, vt2);
                __m256d vnew = _mm256_min_pd(vt5, vbsz);
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vnew);
                p += 192;
            }
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                double s = *(const double *)(p + buf_off + 8);
                double t1 = b - drain;
                double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_set_sd(t1), _mm_setzero_pd()));
                double t3 = s - t2;
                double t4 = t3 * factor;
                double t5 = t4 + t2;
                double nb = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(t5), _mm_set_sd(s)));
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
                __m256d vt2 = _mm256_max_pd(vt1, vzero);
                __m256d vt3 = _mm256_sub_pd(vbsz, vt2);
                __m256d vt4 = _mm256_min_pd(vt3, vlimit);
                __m256d vt5 = _mm256_mul_pd(vt4, vfactor);
                __m256d vt6 = _mm256_add_pd(vt5, vt2);
                __m256d vnew = _mm256_min_pd(vt6, vbsz);
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vnew);
                p += 192;
            }
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                double s = *(const double *)(p + buf_off + 8);
                double t1 = b - drain;
                double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_set_sd(t1), _mm_setzero_pd()));
                double t3 = s - t2;
                double t4 = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(t3), _mm_set_sd(limit)));
                double t5 = t4 * factor;
                double t6 = t5 + t2;
                double nb = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(t6), _mm_set_sd(s)));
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

__attribute__((target("avx2"))) static double fa_esg_gd_zskip(void *g)      { return fa_esg_getdemand_impl(g, 1, 0); }
__attribute__((target("avx2"))) static double fa_esg_gd_zskip_pf(void *g)   { return fa_esg_getdemand_impl(g, 1, 1); }
__attribute__((target("avx2"))) static double fa_esg_gd_branchless(void *g) { return fa_esg_getdemand_impl(g, 0, 0); }
__attribute__((target("avx2"))) static void   fa_esg_ud_nopf(void *g, double f, void *s) { fa_esg_usedemand_impl(g, f, s, 0); }
__attribute__((target("avx2"))) static void   fa_esg_ud_pf(void *g, double f, void *s)   { fa_esg_usedemand_impl(g, f, s, 1); }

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

static int fa_patch_entry_jmp(uintptr_t addr, void *target) {
    uintptr_t page = addr & ~4095ULL;
    size_t plen = (((addr + 14U) + 4095ULL) & ~4095ULL) - page;
    if (mprotect((void *)page, plen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    uint8_t *dst = (uint8_t *)addr;
    dst[0] = 0xff;
    dst[1] = 0x25;
    dst[2] = 0;
    dst[3] = 0;
    dst[4] = 0;
    dst[5] = 0;
    uint64_t taddr = (uint64_t)(uintptr_t)target;
    memcpy(dst + 6, &taddr, 8);
    if (mprotect((void *)page, plen, PROT_READ | PROT_EXEC) != 0) return 0;
    __builtin___clear_cache((char *)addr, (char *)(addr + 14U));
    return 1;
}

static void install_en_detours(void) {
    if (!cfg_target_proc || cfg_en_opt <= 0) return;
    if (!fa_en.gd_valid || !fa_en.ud_valid || !fa_has_avx2()) return;
    en_orig_getdemand = (en_getdemand_fn)fa_build_trampoline(fa_en.gd_addr, fa_en.gd_len);
    en_orig_usedemand = (en_usedemand_fn)fa_build_trampoline(fa_en.ud_addr, fa_en.ud_len);
    if (!en_orig_getdemand || !en_orig_usedemand) return;

    en_getdemand_fn gd_fn = (cfg_en_opt == 3) ? fa_esg_gd_branchless
                          : ((cfg_en_opt == 2) ? fa_esg_gd_zskip_pf : fa_esg_gd_zskip);
    en_usedemand_fn ud_fn = (cfg_en_opt == 2) ? fa_esg_ud_pf : fa_esg_ud_nopf;

    if (fa_patch_entry_jmp(fa_en.gd_addr, (void *)gd_fn) &&
        fa_patch_entry_jmp(fa_en.ud_addr, (void *)ud_fn)) {
        en_detour_active = 1;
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
#endif
#else
static uint64_t en_stat_gd_blocks;
static uint64_t en_stat_gd_zero_blocks;
static uint64_t en_stat_ud_blocks;
static uint64_t en_stat_ud_skip_blocks;
static void install_en_detours(void) {}
#endif
