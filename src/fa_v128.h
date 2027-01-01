// 256 bit operations of the electric network code done as two 128 bit halves.
// Built in with -DFA_EN_V128=1. 256 bit floating point appears to lower the clock
// of some Intel CPUs (i7-12700KF) for everything else that runs. Every operation
// works on single elements or 128 bit lanes, so results are the same bit for bit.
typedef struct { __m128d l, h; } FaV4d;
typedef struct { __m128i l, h; } FaV4i;
#define FA_V static inline __attribute__((always_inline, target("avx2")))
FA_V FaV4i fv_castd(FaV4d a) { return (FaV4i){ _mm_castpd_si128(a.l), _mm_castpd_si128(a.h) }; }
FA_V FaV4d fv_casti(FaV4i a) { return (FaV4d){ _mm_castsi128_pd(a.l), _mm_castsi128_pd(a.h) }; }
FA_V FaV4d fv_join(FaV4d a, __m128d b) { return (FaV4d){ a.l, b }; }
FA_V FaV4d fv_low(__m128d a) { return (FaV4d){ a, a }; }
#define FV2(name, op) FA_V FaV4d name(FaV4d a, FaV4d b) { return (FaV4d){ op(a.l, b.l), op(a.h, b.h) }; }
FV2(fv_sub, _mm_sub_pd) FV2(fv_add, _mm_add_pd) FV2(fv_mul, _mm_mul_pd) FV2(fv_min, _mm_min_pd) FV2(fv_max, _mm_max_pd)
FV2(fv_ulo, _mm_unpacklo_pd) FV2(fv_uhi, _mm_unpackhi_pd)
FA_V FaV4d fv_set1(double v) { __m128d x = _mm_set1_pd(v); return (FaV4d){ x, x }; }
FA_V FaV4d fv_zero(void) { return (FaV4d){ _mm_setzero_pd(), _mm_setzero_pd() }; }
FA_V FaV4d fv_setr(double a, double b, double c, double d) { return (FaV4d){ _mm_setr_pd(a, b), _mm_setr_pd(c, d) }; }
FA_V void fv_storeu(double *p, FaV4d a) { _mm_storeu_pd(p, a.l); _mm_storeu_pd(p + 2, a.h); }
FA_V int fv_mask(FaV4d a) { return _mm_movemask_pd(a.l) | _mm_movemask_pd(a.h) << 2; }
FA_V FaV4i fv_eq64(FaV4i a, FaV4i b) { return (FaV4i){ _mm_cmpeq_epi64(a.l, b.l), _mm_cmpeq_epi64(a.h, b.h) }; }
FA_V int fv_testz(FaV4i a, FaV4i b) { __m128i x = _mm_or_si128(_mm_and_si128(a.l, b.l), _mm_and_si128(a.h, b.h)); return _mm_testz_si128(x, x); }
// Some compilers have macros of these names, factorio_alloc.c restores them
#pragma push_macro("__m256d")
#undef __m256d
#define __m256d FaV4d
#pragma push_macro("__m256i")
#undef __m256i
#define __m256i FaV4i
#pragma push_macro("_mm256_castpd_si256")
#undef _mm256_castpd_si256
#define _mm256_castpd_si256 fv_castd
#pragma push_macro("_mm256_castsi256_pd")
#undef _mm256_castsi256_pd
#define _mm256_castsi256_pd fv_casti
#pragma push_macro("_mm256_insertf128_pd")
#undef _mm256_insertf128_pd
#define _mm256_insertf128_pd(a, b, n) fv_join(a, b)
#pragma push_macro("_mm256_castpd128_pd256")
#undef _mm256_castpd128_pd256
#define _mm256_castpd128_pd256 fv_low
#pragma push_macro("_mm256_sub_pd")
#undef _mm256_sub_pd
#define _mm256_sub_pd fv_sub
#pragma push_macro("_mm256_add_pd")
#undef _mm256_add_pd
#define _mm256_add_pd fv_add
#pragma push_macro("_mm256_mul_pd")
#undef _mm256_mul_pd
#define _mm256_mul_pd fv_mul
#pragma push_macro("_mm256_min_pd")
#undef _mm256_min_pd
#define _mm256_min_pd fv_min
#pragma push_macro("_mm256_max_pd")
#undef _mm256_max_pd
#define _mm256_max_pd fv_max
#pragma push_macro("_mm256_unpacklo_pd")
#undef _mm256_unpacklo_pd
#define _mm256_unpacklo_pd fv_ulo
#pragma push_macro("_mm256_unpackhi_pd")
#undef _mm256_unpackhi_pd
#define _mm256_unpackhi_pd fv_uhi
#pragma push_macro("_mm256_set1_pd")
#undef _mm256_set1_pd
#define _mm256_set1_pd fv_set1
#pragma push_macro("_mm256_setzero_pd")
#undef _mm256_setzero_pd
#define _mm256_setzero_pd fv_zero
#pragma push_macro("_mm256_setr_pd")
#undef _mm256_setr_pd
#define _mm256_setr_pd fv_setr
#pragma push_macro("_mm256_storeu_pd")
#undef _mm256_storeu_pd
#define _mm256_storeu_pd fv_storeu
#pragma push_macro("_mm256_movemask_pd")
#undef _mm256_movemask_pd
#define _mm256_movemask_pd fv_mask
#pragma push_macro("_mm256_cmpeq_epi64")
#undef _mm256_cmpeq_epi64
#define _mm256_cmpeq_epi64 fv_eq64
#pragma push_macro("_mm256_testz_si256")
#undef _mm256_testz_si256
#define _mm256_testz_si256 fv_testz
