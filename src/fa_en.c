// ============================================================================
// ElectricSourceGroup AVX2 Bit-Identical Detours (FA_EN_OPT)
// Auto-discovered via .symtab & machine-code decode.
// No FMA or FP reordering: every lane op and reduction order matches native.
// ============================================================================

#if defined(__x86_64__)
#include <immintrin.h>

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

static void fa_enm_update_wrap(void *mgr, uint32_t tick) {
    EnSparseCtx *ctx = en_sp_get_ctx();
    if (!ctx) {
        en_orig_enm_upd(mgr, tick);
        return;
    }
    ctx->depth++;
    if (ctx->depth == 1) en_sp_reset_table(ctx);
    en_orig_enm_upd(mgr, tick);
    if (ctx->depth == 1) {
        if (__builtin_expect(cfg_stats >= 2, 0) && ctx->pending_live > 0U) {
            __atomic_fetch_add(&en_sp_stat_unconsumed, (uint64_t)ctx->pending_live, __ATOMIC_RELAXED);
        }
        en_sp_reset_table(ctx);
    }
    ctx->depth--;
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
            __m256d vd  = _mm256_min_pd(vlimit, vt3);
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
            double d  = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(limit), _mm_set_sd(t3)));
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

    if (!(factor > 1e-9)) {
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

__attribute__((target("avx2"))) static double fa_esg_gd_sparse(void *g)      { return fa_esg_gd_sparse_impl(g, cfg_en_opt != 3, 0, 0); }
__attribute__((target("avx2"))) static double fa_esg_gd_sparse_diag(void *g) { return fa_esg_gd_sparse_impl(g, 1, 0, 1); }
__attribute__((target("avx2"))) static void   fa_esg_ud_sparse_pf(void *g, double f, void *s)   { fa_esg_ud_sparse_impl(g, f, s, 1, 0); }
__attribute__((target("avx2"))) static void   fa_esg_ud_sparse_nopf(void *g, double f, void *s) { fa_esg_ud_sparse_impl(g, f, s, 0, 0); }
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
    if (!cfg_target_proc || (cfg_en_opt <= 0 && cfg_en_sparse <= 0)) return;
    if (!fa_en.gd_valid || !fa_en.ud_valid || !fa_has_avx2()) return;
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
                if (cfg_en_opt == 4 && fa_en.up_valid) {
                    if (fa_patch_entry_jmp(fa_en.up_addr, (void *)&fa_esg_useprod_avx2)) {
                        en_prod_active = 1;
                    }
                }
                return;
            }
        }
        if (cfg_en_opt <= 0) {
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
double fa_test_en_sparse_gd(void *g, int diag) { return fa_esg_gd_sparse_impl(g, 1, 0, diag); }
void   fa_test_en_sparse_ud(void *g, double f, void *s, int do_pf, int diag) { fa_esg_ud_sparse_impl(g, f, s, do_pf, diag); }
double fa_test_en_dense_gd(void *g) { return fa_esg_getdemand_impl(g, 1, 0); }
void   fa_test_en_dense_ud(void *g, double f, void *s) { fa_esg_usedemand_impl(g, f, s, 0); }
uint64_t fa_test_en_sparse_mismatches(void) { return en_sp_stat_verify_mismatch; }
#endif
#else
static uint64_t en_stat_gd_blocks;
static uint64_t en_stat_gd_zero_blocks;
static uint64_t en_stat_ud_blocks;
static uint64_t en_stat_ud_skip_blocks;
static void fa_en_sparse_format_stats(char *buf, size_t cap) { if (buf && cap) buf[0] = '\0'; }
static void install_en_detours(void) {}
#endif
