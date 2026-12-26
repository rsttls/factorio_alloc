// ============================================================================
// LogisticNetwork::isInNetworkArea Transpose-Free AVX2 Detour (FA_LN_OPT)
// 100% exact 32-bit integer bounding-box check.
// ============================================================================

#if defined(__x86_64__)
#include <immintrin.h>

typedef uint8_t (*ln_is_in_area_fn)(const uint8_t *, uint64_t);
static ln_is_in_area_fn orig_ln_is_in_area;

__attribute__((target("avx2")))
static uint8_t fa_ln_is_in_area_avx2(const uint8_t *ln, uint64_t pos_packed) {
    const uint8_t *const *cb = *(const uint8_t *const *const *)(ln + 0x58);
    const uint8_t *const *ce = *(const uint8_t *const *const *)(ln + 0x60);
    if ((ce - cb) == 1 && (cb[0][0xc0] & 2U) != 0U) {
        return orig_ln_is_in_area(ln, pos_packed);
    }

    const int32_t *p   = *(const int32_t *const *)(ln + 0xa0);
    const int32_t *end = *(const int32_t *const *)(ln + 0xa8);
    int32_t px = (int32_t)(uint32_t)pos_packed;
    int32_t py = (int32_t)(uint32_t)(pos_packed >> 32);
    __m256i vpos = _mm256_setr_epi32(px, py, px, py, px, py, px, py);

    while (p + 8 <= end) {
        __m256i vb  = _mm256_loadu_si256((const __m256i *)p);
        __m256i gt  = _mm256_cmpgt_epi32(vb, vpos);   // lanes 0,1,4,5: x0>px || y0>py
        __m256i lt  = _mm256_cmpgt_epi32(vpos, vb);   // lanes 2,3,6,7: px>x1 || py>y1
        __m256i out = _mm256_blend_epi32(gt, lt, 0xcc);
        int m = _mm256_movemask_ps(_mm256_castsi256_ps(out));
        if ((m & 0x0f) == 0 && (((p[0] ^ p[2]) | (p[1] ^ p[3])) != 0)) return 1;
        if ((m & 0xf0) == 0 && (((p[4] ^ p[6]) | (p[5] ^ p[7])) != 0)) return 1;
        p += 8;
    }
    while (p + 4 <= end) {
        int32_t x0 = p[0], y0 = p[1], x1 = p[2], y1 = p[3];
        if (x0 <= px && y0 <= py && x1 >= px && y1 >= py &&
            (((x0 ^ x1) | (y0 ^ y1)) != 0)) {
            return 1;
        }
        p += 4;
    }
    return 0;
}

static void install_ln_detour(void) {
    if (!cfg_target_proc || cfg_ln_opt <= 0 || !fa_ln.valid || !fa_has_avx2()) return;
    orig_ln_is_in_area = (ln_is_in_area_fn)fa_build_trampoline(fa_ln.area_addr, fa_ln.area_len);
    if (!orig_ln_is_in_area) return;
    if (fa_patch_entry_jmp(fa_ln.area_addr, (void *)&fa_ln_is_in_area_avx2)) {
        ln_opt_active = 1;
    }
}

#ifdef FA_TESTING
uint8_t fa_test_ln_is_in_area(const uint8_t *ln, uint64_t pos_packed) {
    return fa_ln_is_in_area_avx2(ln, pos_packed);
}
#endif
#else
static void install_ln_detour(void) {}
#endif
