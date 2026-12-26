// ============================================================================
// CircuitNetwork::nextTick + SignalMapping::operator+= Integer AVX2 (FA_CN_OPT)
// 100% exact 32-bit wrapping integer arithmetic (zero FP, deterministic).
// ============================================================================

#if defined(__x86_64__)
#include <immintrin.h>

typedef struct {
    uint32_t key;
    int32_t  val;
} FaSigPair;

typedef struct {
    FaSigPair *beg;
    FaSigPair *end;
    FaSigPair *cap;
} FaSigMap;

typedef void (*cn_sm_add_fn)(FaSigMap *, const FaSigMap *);
static cn_sm_add_fn orig_sm_add_assign;

__attribute__((target("avx2")))
static inline FaSigPair *fa_sm_remove_zeros_avx2(FaSigPair *beg, FaSigPair *end) {
    FaSigPair *p = beg;
    const __m256i vzero = _mm256_setzero_si256();
    FaSigPair *dst = NULL;

    while (p + 4 <= end) {
        __m256i v = _mm256_loadu_si256((const __m256i *)p);
        __m256i eq = _mm256_cmpeq_epi32(v, vzero);
        int m = _mm256_movemask_ps(_mm256_castsi256_ps(eq)) & 0xaa;
        if (__builtin_expect(m != 0, 0)) {
            if (m & 0x02)      dst = p;
            else if (m & 0x08) dst = p + 1;
            else if (m & 0x20) dst = p + 2;
            else               dst = p + 3;
            p = dst + 1;
            break;
        }
        p += 4;
    }
    if (!dst) {
        while (p < end) {
            if (p->val == 0) {
                dst = p;
                p++;
                break;
            }
            p++;
        }
    }
    if (!dst) return end;

    while (p < end) {
        if (p->val != 0) {
            *dst++ = *p;
        }
        p++;
    }
    return dst;
}

__attribute__((target("avx2")))
static inline int fa_sm_equal_avx2(const FaSigMap *a, const FaSigMap *b) {
    size_t na = (size_t)(a->end - a->beg);
    size_t nb = (size_t)(b->end - b->beg);
    if (na != nb) return 0;
    if (na == 0) return 1;

    const uint8_t *pa = (const uint8_t *)a->beg;
    const uint8_t *pb = (const uint8_t *)b->beg;
    size_t bytes = na * sizeof(FaSigPair);
    size_t off = 0;
    while (off + 32 <= bytes) {
        __m256i va = _mm256_loadu_si256((const __m256i *)(pa + off));
        __m256i vb = _mm256_loadu_si256((const __m256i *)(pb + off));
        __m256i eq = _mm256_cmpeq_epi8(va, vb);
        if (_mm256_movemask_epi8(eq) != -1) return 0;
        off += 32;
    }
    while (off + 8 <= bytes) {
        uint64_t xa, xb;
        memcpy(&xa, pa + off, 8);
        memcpy(&xb, pb + off, 8);
        if (xa != xb) return 0;
        off += 8;
    }
    return 1;
}

__attribute__((target("avx2")))
static void fa_sm_add_assign_avx2(FaSigMap *dst, const FaSigMap *src) {
    const FaSigPair *sb = src->beg;
    const FaSigPair *se = src->end;
    if (sb == se) return;

    FaSigPair *db = dst->beg;
    FaSigPair *de = dst->end;
    if (db == de) {
        if (dst == src) return;
        size_t n = (size_t)(se - sb);
        if ((size_t)(dst->cap - db) >= n) {
            memcpy(db, sb, n * sizeof(FaSigPair));
            dst->end = db + n;
            return;
        }
        orig_sm_add_assign(dst, src);
        return;
    }

    size_t sn = (size_t)(se - sb);
    size_t dn = (size_t)(de - db);
    if (sn == 1) {
        uint32_t key = sb[0].key;
        FaSigPair *p = db;
        if (dn > 32) {
            size_t len = dn;
            while (len > 16) {
                size_t half = len >> 1;
                if (p[half].key < key) {
                    p += half + 1;
                    len -= half + 1;
                } else {
                    len = half;
                }
            }
            dn = (size_t)(de - p);
        }
        __m256i vkey = _mm256_set1_epi32((int32_t)key);
        while (p + 4 <= de) {
            __m256i v = _mm256_loadu_si256((const __m256i *)p);
            int m = _mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(v, vkey))) & 0x55;
            if (m != 0) {
                int idx = __builtin_ctz((unsigned)m) >> 1;
                p[idx].val = (int32_t)((uint32_t)p[idx].val + (uint32_t)sb[0].val);
                return;
            }
            if (p[3].key > key) break;
            p += 4;
        }
        while (p < de && p->key < key) p++;
        if (p < de && p->key == key) {
            p->val = (int32_t)((uint32_t)p->val + (uint32_t)sb[0].val);
            return;
        }
        orig_sm_add_assign(dst, src);
        return;
    }

    FaSigPair *dp = db;
    const FaSigPair *sp = sb;
    const __m256i mask_odd = _mm256_setr_epi32(0, -1, 0, -1, 0, -1, 0, -1);
    while (dp + 4 <= de && sp + 4 <= se) {
        __m256i vd = _mm256_loadu_si256((const __m256i *)dp);
        __m256i vs = _mm256_loadu_si256((const __m256i *)sp);
        int km = _mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(vd, vs))) & 0x55;
        if (km != 0x55) break;
        __m256i vadd = _mm256_add_epi32(vd, _mm256_and_si256(vs, mask_odd));
        _mm256_storeu_si256((__m256i *)dp, vadd);
        dp += 4;
        sp += 4;
    }

    while (sp < se) {
        if (sp->val == 0) {
            sp++;
            continue;
        }
        uint32_t key = sp->key;
        while (dp < de && dp->key < key) dp++;
        if (dp < de && dp->key == key) {
            dp->val = (int32_t)((uint32_t)dp->val + (uint32_t)sp->val);
            dp++;
            sp++;
            continue;
        }
        FaSigMap rem = { (FaSigPair *)sp, (FaSigPair *)se, (FaSigPair *)se };
        orig_sm_add_assign(dst, &rem);
        return;
    }
}

__attribute__((target("avx2")))
static void fa_cn_next_tick_avx2(uint8_t *cn, uint64_t tick) {
    cn[0x28] >>= 1;
    FaSigMap *vals   = (FaSigMap *)(cn + 0x10);
    FaSigMap *deltas = (FaSigMap *)(cn + 0x58);

    if (__atomic_load_n(cn + 0x50, __ATOMIC_RELAXED) != 0) {
        deltas->end = fa_sm_remove_zeros_avx2(deltas->beg, deltas->end);
        if (deltas->beg == deltas->end) return;
        fa_sm_add_assign_avx2(vals, deltas);
        vals->end = fa_sm_remove_zeros_avx2(vals->beg, vals->end);
        cn[0x28] |= 1U;
        *(uint64_t *)(cn + 0x30) = tick;
        deltas->end = deltas->beg;
        return;
    }

    deltas->end = deltas->beg;
    const FaSigMap *const *sb = *(const FaSigMap *const *const *)(cn + 0x38);
    const FaSigMap *const *se = *(const FaSigMap *const *const *)(cn + 0x40);
    for (const FaSigMap *const *it = sb; it < se; it++) {
        if (it + 1 < se) {
            const FaSigMap *nx = it[1];
            __builtin_prefetch(nx, 0, 3);
            __builtin_prefetch(nx->beg, 0, 3);
        }
        fa_sm_add_assign_avx2(deltas, *it);
    }
    deltas->end = fa_sm_remove_zeros_avx2(deltas->beg, deltas->end);
    if (!fa_sm_equal_avx2(vals, deltas)) {
        FaSigMap tmp = *vals;
        *vals = *deltas;
        *deltas = tmp;
        cn[0x28] |= 1U;
        *(uint64_t *)(cn + 0x30) = tick;
    }
    deltas->end = deltas->beg;
    (void)__atomic_exchange_n(cn + 0x50, (uint8_t)1, __ATOMIC_SEQ_CST);
}

static void install_cn_detours(void) {
    if (!cfg_target_proc || cfg_cn_opt <= 0 || !fa_cn.valid || !fa_has_avx2()) return;
    orig_sm_add_assign = (cn_sm_add_fn)fa_build_trampoline(fa_cn.sm_addr, fa_cn.sm_len);
    if (!orig_sm_add_assign) return;
    if (fa_patch_entry_jmp(fa_cn.sm_addr, (void *)&fa_sm_add_assign_avx2) &&
        fa_patch_entry_jmp(fa_cn.nt_addr, (void *)&fa_cn_next_tick_avx2)) {
        cn_opt_active = 1;
    }
}

#ifdef FA_TESTING
void fa_test_cn_set_orig(cn_sm_add_fn fn) { orig_sm_add_assign = fn; }
void fa_test_sm_add_assign(void *dst, const void *src) {
    fa_sm_add_assign_avx2((FaSigMap *)dst, (const FaSigMap *)src);
}
void fa_test_cn_next_tick(uint8_t *cn, uint64_t tick) {
    fa_cn_next_tick_avx2(cn, tick);
}
void *fa_test_sm_remove_zeros(void *beg, void *end) {
    return (void *)fa_sm_remove_zeros_avx2((FaSigPair *)beg, (FaSigPair *)end);
}
int fa_test_sm_equal(const void *a, const void *b) {
    return fa_sm_equal_avx2((const FaSigMap *)a, (const FaSigMap *)b);
}
#endif
#else
static void install_cn_detours(void) {}
#endif
