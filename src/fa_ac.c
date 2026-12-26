// ============================================================================
// SpacePlatform::prospectChunksToCollector Bit-Identical AVX2 Detour (FA_AC_OPT)
// Auto-discovered via .symtab & machine-code decode.
// Strictly no FMA and exact SSE2 reduction/comparison semantics for 100%
// lockstep determinism.
// ============================================================================

#if defined(__x86_64__)
#include <immintrin.h>
#include <x86intrin.h>
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#else
#pragma GCC optimize("fp-contract=off")
#endif

typedef void (*ac_add_chunk_fn)(void *, void *, uint64_t);

static uint64_t ac_stat_calls;
static uint64_t ac_stat_chunks;
static uint64_t ac_stat_rej1_blocks;
static uint64_t ac_stat_rej2_blocks;
static uint64_t ac_stat_hits;
static uint64_t ac_stat_cycles;

static inline double fa_ac_sqrt2(void) {
    return 1.4142135623730951; // 0x3ff6a09e667f3bcd
}

static inline double fa_ac_sqrtsd(double x) {
    double out;
    __asm__ ("sqrtsd %1, %0" : "=x"(out) : "x"(x));
    return out;
}

static inline __attribute__((always_inline))
int fa_ac_handle_hit(void *col, uint8_t *chunk, double t_enter, ac_add_chunk_fn add_fn) {
    if (t_enter != t_enter) {
        add_fn(col, chunk, 0ULL);
        return 1;
    }
    if (t_enter >= 18446744073709551616.0) {
        return 0;
    }
    if (t_enter <= 0.0) {
        add_fn(col, chunk, 0ULL);
        return 1;
    }
    uint64_t tk = (uint64_t)t_enter;
    if (tk == UINT64_MAX) return 0;
    add_fn(col, chunk, tk);
    return 1;
}

static inline __attribute__((always_inline))
int fa_ac_prologue(uint8_t *plat, uint8_t *col, uint8_t **out_beg, size_t *out_count,
                   double *out_cx, double *out_cy, double *out_r2, double *out_pspd) {
    if ((*(col + fa_ac.flags_off) & fa_ac.flags_mask) != 0) return 0;

    uint8_t *cb = *(uint8_t **)(col + fa_ac.cb_off);
    if (cb && *(cb + fa_ac.cb_set_filters_off) == 1) {
        int has_wire = (*(void **)(cb + fa_ac.conn1_a) != *(void **)(cb + fa_ac.conn1_b)) ||
                       (*(void **)(cb + fa_ac.conn2_a) != *(void **)(cb + fa_ac.conn2_b));
        if (has_wire && *(void **)(col + fa_ac.filters_beg_off) == *(void **)(col + fa_ac.filters_end_off)) {
            return 0;
        }
    }

    *(col + fa_ac.needs_prospect_off) = 0;
    uint8_t *map = *(uint8_t **)(plat + fa_ac.plat_map_off);
    uint64_t next_tick = *(const uint64_t *)(map + fa_ac.map_tick_off) + (uint64_t)fa_ac.prospect_interval;
    *(uint64_t *)(col + fa_ac.next_tick_off) = next_tick;

    uint8_t *beg = *(uint8_t **)(plat + fa_ac.chunks_beg_off);
    uint8_t *end = *(uint8_t **)(plat + fa_ac.chunks_end_off);
    intptr_t diff = (intptr_t)(end - beg);
    if (diff == 0) return 0;
    size_t count = (size_t)(diff >> 6);

    uint8_t *proto = *(uint8_t **)(col + fa_ac.ent_proto_off);
    uint8_t *psub  = *(uint8_t **)(proto + fa_ac.proto_sub_off);
    double r = *(const double *)(psub + fa_ac.proto_radius_off);

    uint8_t qual_idx = *(col + fa_ac.ent_qual_off);
    uint8_t *const *qtbl = *(uint8_t *const *const *)fa_ac.qual_table_addr;
    uint8_t *qproto = qtbl[qual_idx];
    r += *(const double *)(qproto + fa_ac.qual_radius_off);
    r *= fa_ac_sqrt2();
    *out_r2 = r * r;

    *out_cx = *(const double *)(col + fa_ac.center_off);
    *out_cy = *(const double *)(col + fa_ac.center_off + 8U);
    *out_pspd = *(const double *)(plat + fa_ac.plat_speed_off);
    *out_beg = beg;
    *out_count = count;
    return 1;
}

static inline __attribute__((always_inline))
void fa_ac_scalar_one(uint8_t *plat, uint8_t *col, uint8_t *beg, size_t idx,
                      double cx, double cy, double r2, double *pspd_io,
                      ac_add_chunk_fn add_fn, uint64_t *hits_io, uint8_t **beg_io) {
    uint8_t *ck = beg + (idx << 6);
    double px = *(const double *)(ck + fa_ac.chunk_pos_off);
    double py = *(const double *)(ck + fa_ac.chunk_pos_off + 8U);
    double vx = 0.0 + *(const double *)(ck + fa_ac.chunk_spd_off);
    double vy = *pspd_io + *(const double *)(ck + fa_ac.chunk_spd_off + 8U);

    double dx = cx - px;
    double dy = cy - py;
    double dot = vy * dy + vx * dx;
    if (!(dot > 0.0)) {
        double dist2 = dy * dy + dx * dx;
        if (dist2 > r2) return;
    }

    double v2 = vy * vy + vx * vx;
    double tc = dot / v2;
    double pxc = tc * vx + px;
    double pyc = tc * vy + py;
    double ex = pxc - cx;
    double ey = pyc - cy;
    double perp2 = ey * ey + ex * ex;
    if (perp2 > r2) return;

    double dt = fa_ac_sqrtsd(r2 / v2);
    double t_enter = tc - dt;
    if (fa_ac_handle_hit(col, ck, t_enter, add_fn)) {
        (*hits_io)++;
        *beg_io = *(uint8_t **)(plat + fa_ac.chunks_beg_off);
        *pspd_io = *(const double *)(plat + fa_ac.plat_speed_off);
    }
}

static void fa_ac_prospect_scalar(void *plat_ptr, void *col_ptr) {
    uint64_t t0 = 0;
    const int do_stats = __builtin_expect(cfg_stats >= 2, 0);
    if (do_stats) t0 = __rdtsc();

    uint8_t *plat = (uint8_t *)plat_ptr;
    uint8_t *col  = (uint8_t *)col_ptr;
    uint8_t *beg = NULL;
    size_t count = 0;
    double cx = 0.0, cy = 0.0, r2 = 0.0, pspd = 0.0;
    if (!fa_ac_prologue(plat, col, &beg, &count, &cx, &cy, &r2, &pspd)) return;

    ac_add_chunk_fn add_fn = (ac_add_chunk_fn)fa_ac.add_fn;
    uint64_t hits = 0;
    for (size_t i = 0; i < count; i++) {
        fa_ac_scalar_one(plat, col, beg, i, cx, cy, r2, &pspd, add_fn, &hits, &beg);
    }

    if (do_stats) {
        __atomic_fetch_add(&ac_stat_calls, 1ULL, __ATOMIC_RELAXED);
        __atomic_fetch_add(&ac_stat_chunks, count, __ATOMIC_RELAXED);
        __atomic_fetch_add(&ac_stat_hits, hits, __ATOMIC_RELAXED);
        __atomic_fetch_add(&ac_stat_cycles, __rdtsc() - t0, __ATOMIC_RELAXED);
    }
}

__attribute__((target("avx2")))
static void fa_ac_prospect_avx2(void *plat_ptr, void *col_ptr) {
    uint64_t t0 = 0;
    const int do_stats = __builtin_expect(cfg_stats >= 2, 0);
    if (do_stats) t0 = __rdtsc();

    uint8_t *plat = (uint8_t *)plat_ptr;
    uint8_t *col  = (uint8_t *)col_ptr;
    uint8_t *beg = NULL;
    size_t count = 0;
    double cx = 0.0, cy = 0.0, r2 = 0.0, pspd = 0.0;
    if (!fa_ac_prologue(plat, col, &beg, &count, &cx, &cy, &r2, &pspd)) return;

    ac_add_chunk_fn add_fn = (ac_add_chunk_fn)fa_ac.add_fn;
    const uint32_t pos_off = fa_ac.chunk_pos_off;
    const uint32_t spd_off = fa_ac.chunk_spd_off;

    const __m256d vzero   = _mm256_setzero_pd();
    const __m256d vcx     = _mm256_set1_pd(cx);
    const __m256d vcy     = _mm256_set1_pd(cy);
    const __m256d vr2     = _mm256_set1_pd(r2);
    __m256d vpspd         = _mm256_set1_pd(pspd);

    uint64_t hits = 0, rej1 = 0, rej2 = 0;
    size_t i = 0;
    for (; i + 4U <= count; i += 4U) {
        const uint8_t *c0 = beg + (i << 6);
        const uint8_t *c1 = c0 + 64U;
        const uint8_t *c2 = c0 + 128U;
        const uint8_t *c3 = c0 + 192U;

        __m128d p0 = _mm_loadu_pd((const double *)(c0 + pos_off));
        __m128d p1 = _mm_loadu_pd((const double *)(c1 + pos_off));
        __m128d p2 = _mm_loadu_pd((const double *)(c2 + pos_off));
        __m128d p3 = _mm_loadu_pd((const double *)(c3 + pos_off));
        __m256d pa02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
        __m256d pa13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
        __m256d vpx  = _mm256_unpacklo_pd(pa02, pa13);
        __m256d vpy  = _mm256_unpackhi_pd(pa02, pa13);

        __m128d s0 = _mm_loadu_pd((const double *)(c0 + spd_off));
        __m128d s1 = _mm_loadu_pd((const double *)(c1 + spd_off));
        __m128d s2 = _mm_loadu_pd((const double *)(c2 + spd_off));
        __m128d s3 = _mm_loadu_pd((const double *)(c3 + spd_off));
        __m256d sa02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(s0), s2, 1);
        __m256d sa13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(s1), s3, 1);
        __m256d vvx0 = _mm256_unpacklo_pd(sa02, sa13);
        __m256d vvy0 = _mm256_unpackhi_pd(sa02, sa13);

        __m256d vvx = _mm256_add_pd(vzero, vvx0);
        __m256d vvy = _mm256_add_pd(vpspd, vvy0);
        __m256d vdx = _mm256_sub_pd(vcx, vpx);
        __m256d vdy = _mm256_sub_pd(vcy, vpy);
        __m256d vdot = _mm256_add_pd(_mm256_mul_pd(vvy, vdy), _mm256_mul_pd(vvx, vdx));

        __m256d vle0 = _mm256_cmp_pd(vdot, vzero, _CMP_LE_OQ);
        int le0_mask = _mm256_movemask_pd(vle0);
        __m256d vrej1 = vzero;
        if (le0_mask != 0) {
            __m256d vdist2 = _mm256_add_pd(_mm256_mul_pd(vdy, vdy), _mm256_mul_pd(vdx, vdx));
            vrej1 = _mm256_and_pd(vle0, _mm256_cmp_pd(vdist2, vr2, _CMP_GT_OQ));
            if (_mm256_movemask_pd(vrej1) == 0xF) {
                rej1++;
                continue;
            }
        }

        __m256d vv2 = _mm256_add_pd(_mm256_mul_pd(vvy, vvy), _mm256_mul_pd(vvx, vvx));
        __m256d vtc = _mm256_div_pd(vdot, vv2);
        __m256d vpxc = _mm256_add_pd(_mm256_mul_pd(vtc, vvx), vpx);
        __m256d vpyc = _mm256_add_pd(_mm256_mul_pd(vtc, vvy), vpy);
        __m256d vex = _mm256_sub_pd(vpxc, vcx);
        __m256d vey = _mm256_sub_pd(vpyc, vcy);
        __m256d vperp2 = _mm256_add_pd(_mm256_mul_pd(vey, vey), _mm256_mul_pd(vex, vex));
        __m256d vrej2 = _mm256_cmp_pd(vperp2, vr2, _CMP_GT_OQ);
        int hit_mask = (~_mm256_movemask_pd(_mm256_or_pd(vrej1, vrej2))) & 0xF;
        if (hit_mask == 0) {
            rej2++;
            continue;
        }

        double v2a[4], tca[4];
        _mm256_storeu_pd(v2a, vv2);
        _mm256_storeu_pd(tca, vtc);
        int called = 0;
        for (int k = 0; k < 4; k++) {
            if (!(hit_mask & (1 << k))) continue;
            double dt = fa_ac_sqrtsd(r2 / v2a[k]);
            double t_enter = tca[k] - dt;
            if (fa_ac_handle_hit(col, beg + ((i + (size_t)k) << 6), t_enter, add_fn)) {
                hits++;
                called = 1;
            }
        }
        if (called) {
            beg = *(uint8_t **)(plat + fa_ac.chunks_beg_off);
            pspd = *(const double *)(plat + fa_ac.plat_speed_off);
            vpspd = _mm256_set1_pd(pspd);
        }
    }

    for (; i < count; i++) {
        fa_ac_scalar_one(plat, col, beg, i, cx, cy, r2, &pspd, add_fn, &hits, &beg);
    }

    if (do_stats) {
        __atomic_fetch_add(&ac_stat_calls, 1ULL, __ATOMIC_RELAXED);
        __atomic_fetch_add(&ac_stat_chunks, count, __ATOMIC_RELAXED);
        __atomic_fetch_add(&ac_stat_rej1_blocks, rej1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&ac_stat_rej2_blocks, rej2, __ATOMIC_RELAXED);
        __atomic_fetch_add(&ac_stat_hits, hits, __ATOMIC_RELAXED);
        __atomic_fetch_add(&ac_stat_cycles, __rdtsc() - t0, __ATOMIC_RELAXED);
    }
}

static void fa_ac_format_stats(char *buf, size_t cap) {
    if (cap == 0) return;
    uint64_t calls  = __atomic_load_n(&ac_stat_calls, __ATOMIC_RELAXED);
    uint64_t chunks = __atomic_load_n(&ac_stat_chunks, __ATOMIC_RELAXED);
    uint64_t r1     = __atomic_load_n(&ac_stat_rej1_blocks, __ATOMIC_RELAXED);
    uint64_t r2     = __atomic_load_n(&ac_stat_rej2_blocks, __ATOMIC_RELAXED);
    uint64_t hits   = __atomic_load_n(&ac_stat_hits, __ATOMIC_RELAXED);
    uint64_t cyc    = __atomic_load_n(&ac_stat_cycles, __ATOMIC_RELAXED);
    snprintf(buf, cap,
             "[FA AC] mode=%d on=%d calls=%llu chunks=%llu rej1_blk=%llu rej2_blk=%llu hits=%llu cycles=%llu (%.1f cyc/chunk)\n",
             cfg_ac_opt, ac_detour_active,
             (unsigned long long)calls, (unsigned long long)chunks,
             (unsigned long long)r1, (unsigned long long)r2,
             (unsigned long long)hits, (unsigned long long)cyc,
             chunks ? (double)cyc / (double)chunks : 0.0);
}

static void install_ac_detours(void) {
    if (!cfg_target_proc || cfg_ac_opt <= 0 || !fa_ac.valid) return;
    void *target = NULL;
    if (cfg_ac_opt == 1) {
        if (!fa_has_avx2()) return;
        target = (void *)fa_ac_prospect_avx2;
    } else if (cfg_ac_opt == 2) {
        target = (void *)fa_ac_prospect_scalar;
    } else {
        return;
    }
    if (fa_patch_entry_jmp(fa_ac.addr, target)) {
        ac_detour_active = 1;
    }
}
#else
static void fa_ac_format_stats(char *buf, size_t cap) { if (cap) buf[0] = '\0'; }
static void install_ac_detours(void) {}
#endif
