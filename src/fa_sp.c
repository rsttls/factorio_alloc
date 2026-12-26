// ============================================================================
// SpacePlatform::update() AsteroidChunk 2-wide AVX2 Bridge (FA_SP_OPT)
// Bit-identical IEEE-754 double math (no FMA, exact op ordering).
// ============================================================================

#if defined(__x86_64__)
#include <immintrin.h>

__attribute__((target("avx2")))
static uint8_t *fa_sp_chunk_avx2(uint8_t *cur, uint8_t *end, uint32_t *idx_io,
                                 const double *xmm5_6, uint8_t *out_regs) {
    uint32_t idx = *idx_io;
    const __m128d r5 = _mm_loadu_pd(xmm5_6);
    const __m128d r6 = _mm_loadu_pd(xmm5_6 + 2);
    const __m256d vrel   = _mm256_insertf128_pd(_mm256_castpd128_pd256(r5), r5, 1);
    const __m256d vscale = _mm256_insertf128_pd(_mm256_castpd128_pd256(r6), r6, 1);

    while (cur + 0x80U <= end) {
        __builtin_prefetch(cur + 0x100U, 0, 3);
        __builtin_prefetch(cur + 0x140U, 0, 3);
        __m128d old0 = _mm_loadu_pd((const double *)(cur + 0x20U));
        __m128d vel0 = _mm_loadu_pd((const double *)(cur + 0x30U));
        __m128d old1 = _mm_loadu_pd((const double *)(cur + 0x60U));
        __m128d vel1 = _mm_loadu_pd((const double *)(cur + 0x70U));

        __m256d vold = _mm256_insertf128_pd(_mm256_castpd128_pd256(old0), old1, 1);
        __m256d vvel = _mm256_insertf128_pd(_mm256_castpd128_pd256(vel0), vel1, 1);

        // Exact order matching native: (vel + rel) + old
        __m256d vdv  = _mm256_add_pd(vvel, vrel);
        __m256d vnew = _mm256_add_pd(vdv, vold);

        __m128i vold_fp = _mm256_cvttpd_epi32(_mm256_mul_pd(vold, vscale));
        __m128i vnew_fp = _mm256_cvttpd_epi32(_mm256_mul_pd(vnew, vscale));
        __m128i vnew_t  = _mm_srai_epi32(vnew_fp, 8);
        __m128i vold_t  = _mm_srai_epi32(vold_fp, 8);
        int mask = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(vnew_t, vold_t)));

        if (__builtin_expect(mask == 0xf, 1)) {
            _mm_storeu_pd((double *)(cur + 0x20U), _mm256_castpd256_pd128(vnew));
            _mm_storeu_pd((double *)(cur + 0x60U), _mm256_extractf128_pd(vnew, 1));
            cur += 0x80U;
            idx += 2U;
            continue;
        }
        if ((mask & 0x3) != 0x3) {
            _mm_storeu_pd((double *)(cur + 0x20U), _mm256_castpd256_pd128(vnew));
            _mm_storeu_pd((double *)(out_regs + 0x00U), _mm256_castpd256_pd128(vnew));
            _mm_storeu_si128((__m128i *)(out_regs + 0x10U), _mm_move_epi64(vnew_fp));
            _mm_storeu_si128((__m128i *)(out_regs + 0x20U), _mm_move_epi64(vnew_t));
            _mm_storeu_si128((__m128i *)(out_regs + 0x30U), _mm_move_epi64(vold_fp));
            *idx_io = idx;
            return cur;
        }
        _mm_storeu_pd((double *)(cur + 0x20U), _mm256_castpd256_pd128(vnew));
        _mm_storeu_pd((double *)(cur + 0x60U), _mm256_extractf128_pd(vnew, 1));
        _mm_storeu_pd((double *)(out_regs + 0x00U), _mm256_extractf128_pd(vnew, 1));
        _mm_storeu_si128((__m128i *)(out_regs + 0x10U), _mm_srli_si128(vnew_fp, 8));
        _mm_storeu_si128((__m128i *)(out_regs + 0x20U), _mm_srli_si128(vnew_t, 8));
        _mm_storeu_si128((__m128i *)(out_regs + 0x30U), _mm_srli_si128(vold_fp, 8));
        *idx_io = idx + 1U;
        return cur + 0x40U;
    }

    while (cur < end) {
        __m128d old0 = _mm_loadu_pd((const double *)(cur + 0x20U));
        __m128d vel0 = _mm_loadu_pd((const double *)(cur + 0x30U));
        __m128d new0 = _mm_add_pd(_mm_add_pd(vel0, r5), old0);
        __m128i old_fp = _mm_cvttpd_epi32(_mm_mul_pd(old0, r6));
        __m128i new_fp = _mm_cvttpd_epi32(_mm_mul_pd(new0, r6));
        __m128i new_t  = _mm_srai_epi32(new_fp, 8);
        __m128i old_t  = _mm_srai_epi32(old_fp, 8);
        __m128i eq     = _mm_cmpeq_epi32(new_t, old_t);
        int mask = _mm_movemask_ps(_mm_castsi128_ps(eq));
        _mm_storeu_pd((double *)(cur + 0x20U), new0);
        if ((mask & 0x3) == 0x3) {
            cur += 0x40U;
            idx += 1U;
            continue;
        }
        _mm_storeu_pd((double *)(out_regs + 0x00U), new0);
        _mm_storeu_si128((__m128i *)(out_regs + 0x10U), new_fp);
        _mm_storeu_si128((__m128i *)(out_regs + 0x20U), new_t);
        _mm_storeu_si128((__m128i *)(out_regs + 0x30U), old_fp);
        *idx_io = idx;
        return cur;
    }

    *idx_io = idx;
    return end;
}

static void install_sp_detour(void) {
    if (!cfg_target_proc || cfg_sp_opt <= 0 || !fa_sp.valid || !fa_has_avx2()) return;

    uint8_t *br = (uint8_t *)mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (br == MAP_FAILED) return;

    size_t o = 0;
    // push %rbx; mov %rsp,%rbx; and $-16,%rsp; sub $0x70,%rsp
    static const uint8_t prolog[] = {
        0x53, 0x48, 0x89, 0xe3, 0x48, 0x83, 0xe4, 0xf0, 0x48, 0x83, 0xec, 0x70
    };
    memcpy(br + o, prolog, sizeof(prolog)); o += sizeof(prolog);

    // movaps %xmm5, 0x00(%rsp); movaps %xmm6, 0x10(%rsp); mov %r15d, 0x60(%rsp)
    static const uint8_t save_regs[] = {
        0x0f, 0x29, 0x2c, 0x24,
        0x0f, 0x29, 0x74, 0x24, 0x10,
        0x44, 0x89, 0x7c, 0x24, 0x60
    };
    memcpy(br + o, save_regs, sizeof(save_regs)); o += sizeof(save_regs);

    // mov %r12,%rdi; mov %r14,%rsi; lea 0x60(%rsp),%rdx; mov %rsp,%rcx; lea 0x20(%rsp),%r8
    static const uint8_t set_args[] = {
        0x4c, 0x89, 0xe7,
        0x4c, 0x89, 0xf6,
        0x48, 0x8d, 0x54, 0x24, 0x60,
        0x48, 0x89, 0xe1,
        0x4c, 0x8d, 0x44, 0x24, 0x20
    };
    memcpy(br + o, set_args, sizeof(set_args)); o += sizeof(set_args);

    // movabs $fa_sp_chunk_avx2, %rax; call *%rax
    br[o++] = 0x48; br[o++] = 0xb8;
    uintptr_t fn = (uintptr_t)&fa_sp_chunk_avx2;
    memcpy(br + o, &fn, 8); o += 8;
    br[o++] = 0xff; br[o++] = 0xd0;

    // mov %rax,%r12; mov 0x60(%rsp),%r15d
    static const uint8_t rest_gpr[] = {
        0x49, 0x89, 0xc4,
        0x44, 0x8b, 0x7c, 0x24, 0x60
    };
    memcpy(br + o, rest_gpr, sizeof(rest_gpr)); o += sizeof(rest_gpr);

    // restore xmm5, xmm6, xmm0, xmm2, xmm3, xmm4
    static const uint8_t rest_xmm[] = {
        0x0f, 0x28, 0x2c, 0x24,
        0x0f, 0x28, 0x74, 0x24, 0x10,
        0x0f, 0x28, 0x44, 0x24, 0x20,
        0x0f, 0x28, 0x54, 0x24, 0x30,
        0x0f, 0x28, 0x5c, 0x24, 0x40,
        0x0f, 0x28, 0x64, 0x24, 0x50
    };
    memcpy(br + o, rest_xmm, sizeof(rest_xmm)); o += sizeof(rest_xmm);

    // mov %rbx,%rsp; pop %rbx
    br[o++] = 0x48; br[o++] = 0x89; br[o++] = 0xdc;
    br[o++] = 0x5b;

    // cmp %r14, %r12; je +14 (skip jmp slow_addr)
    br[o++] = 0x4d; br[o++] = 0x39; br[o++] = 0xf4;
    br[o++] = 0x74; br[o++] = 14;

    uint8_t j_slow[14] = { 0xff, 0x25, 0, 0, 0, 0 };
    memcpy(j_slow + 6, &fa_sp.slow_addr, 8);
    memcpy(br + o, j_slow, 14); o += 14;

    uint8_t j_exit[14] = { 0xff, 0x25, 0, 0, 0, 0 };
    memcpy(j_exit + 6, &fa_sp.exit_addr, 8);
    memcpy(br + o, j_exit, 14); o += 14;

    __builtin___clear_cache((char *)br, (char *)(br + o));

    if (fa_patch_entry_jmp(fa_sp.entry_addr, (void *)br)) {
        sp_opt_active = 1;
    }
}

#ifdef FA_TESTING
int fa_test_sp_find(const uint8_t *code, size_t len, uintptr_t base,
                    uintptr_t *out_entry, uintptr_t *out_slow, uintptr_t *out_exit) {
    FaSpInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_sp_chunk_loop(code, len, base, &info)) return 0;
    if (out_entry) *out_entry = info.entry_addr;
    if (out_slow)  *out_slow  = info.slow_addr;
    if (out_exit)  *out_exit  = info.exit_addr;
    return 1;
}

uint8_t *fa_test_sp_chunk_avx2(uint8_t *cur, uint8_t *end, uint32_t *idx_io,
                               const double *xmm5_6, uint8_t *out_regs) {
    return fa_sp_chunk_avx2(cur, end, idx_io, xmm5_6, out_regs);
}
#endif
#else
static void install_sp_detour(void) {}
#endif
