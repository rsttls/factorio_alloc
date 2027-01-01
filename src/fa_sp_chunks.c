// ============================================================================
// Asteroid chunk loop of SpacePlatform::update (FA_SP_CHUNKS), Linux 2.1.28
//
// Every tick a platform moves all its asteroid chunks, several thousand on fast
// platforms. A chunk which entered a new tile is checked against the tile below
// and against the platform bounds. Those checks are unpredictable branches and
// the tile reads miss the cache, one chunk at a time.
//
// The replacement moves a block of chunks first, collects the ones to check
// without branching and prefetches their tiles. Then it checks them in the native
// order. A chunk over a real tile is handed to the native code, as is a full
// removal list. Checks depend on the chunk itself and on state which the loop
// does not change, so moving later chunks early has no effect on the result.
// The arithmetic is the native one, operation by operation.
//
// Modes: 0 = off, 1 = live, 2 = shadow, native results are compared
// ============================================================================
enum {
    SPC_HEAD = 0x29c2, SPC_EXIT = 0x2e36,    // loop head, first instruction after the loop
    SPC_CHECK = 0x2a17, SPC_REMOVE = 0x2990, // native check of a chunk in a new tile, its removal
    SPC_EMPTY_DISP = 0x2b73,                 // rip displacement of the empty tile id
    SPC_REGION = 0x285c, SPC_REGION_LEN = 0x4b4,

    SPC_SIZE = 0x40, SPC_FLAGS = 0x1c, SPC_POS = 0x20, SPC_MOVE = 0x30, // asteroid chunk
    SPC_LIST_BEGIN = 0x98, SPC_LIST_END = 0xa0, SPC_LIST_CAP = 0xa8,    // platform, u32 indices
    SPC_SURFACE = 0x30, SPC_COLUMNS = 0x18,                            // platform, surface
    SPC_CH_STATUS = 0x1424, SPC_CH_TILES = 0x14ee, SPC_CH_TILE0 = 0x20, // map chunk

    SPC_BLOCK = 64
};
typedef struct { const uint8_t *const *chunks; int32_t lo, hi; } FaSpcColumn;
typedef struct { const FaSpcColumn *col; int32_t x0, x1; } FaSpcMap;
typedef struct {
    __m128d pos;         // out: xmm0
    __m128i now, tile, was; // out: xmm2, xmm3, xmm4, 1/256 tile, tile, 1/256 tile before
    uint8_t *cur;
    uint64_t idx;
} FaSpcOut;
typedef struct {
    uint8_t *done; // chunks before this one have been moved
    uint32_t n, k;
    uint32_t idx[SPC_BLOCK];
    uint64_t was[SPC_BLOCK], now[SPC_BLOCK];
} FaSpcState;
enum { SPC_DONE = 0, SPC_TO_CHECK = 1, SPC_TO_REMOVE = 2 };
enum { SPC_KEEP = 0, SPC_DROP = 1, SPC_NATIVE = 2 };

static int cfg_sp_chunks, sp_chunks_active;
static const uint16_t *spc_empty_tile;
static __thread FaSpcState spc_state;
static struct { unsigned long loops, chunks, checked, native, checks, mism; } spc_stats;

static inline __attribute__((always_inline)) const uint8_t *spc_map_chunk(const FaSpcMap *m, uint64_t now) {
    int32_t cx = (int32_t)now >> 13, cy = (int32_t)(now >> 32) >> 13;
    if (!m->col || cx < m->x0 || cx >= m->x1) return NULL;
    const FaSpcColumn *c = &m->col[(int64_t)cx - m->x0];
    if (cy < c->lo || cy >= c->hi || !c->chunks) return NULL;
    return c->chunks[(int64_t)cy - c->lo];
}

static inline __attribute__((always_inline)) const uint8_t *spc_tile(const uint8_t *chunk, uint64_t now) {
    uint32_t tx = ((uint32_t)now >> 8) & 31U, ty = ((uint32_t)(now >> 32) >> 8) & 31U;
    return chunk + SPC_CH_TILE0 + tx * 96U + ty * 3U;
}

// The chunk stayed on a map chunk which was already looked at
static inline __attribute__((always_inline)) int spc_known(const uint8_t *c, uint64_t was, uint64_t now) {
    uint64_t d = was ^ now;
    return (uint32_t)d < 0x2000U && (uint32_t)(d >> 32) < 0x2000U && (c[SPC_FLAGS] & 6U) == 2U;
}

// Moves up to SPC_BLOCK chunks and collects those in a new tile
static inline __attribute__((always_inline)) void spc_move(
    FaSpcState *s, const uint8_t *src, uint8_t *dst, uint32_t first, uint32_t cnt, __m128d drift, const FaSpcMap *m) {
    const __m128d scale = _mm_set1_pd(256.0);
    uint32_t n = 0;
    for (uint32_t i = 0; i < cnt; i++, src += SPC_SIZE, dst += SPC_SIZE) {
        __builtin_prefetch(src + 2048, 1, 3); // the arrays are larger than L2
        __m128d old = _mm_loadu_pd((const double *)(src + SPC_POS));
        __m128d pos = _mm_add_pd(_mm_add_pd(_mm_loadu_pd((const double *)(src + SPC_MOVE)), drift), old);
        __m128i was = _mm_cvttpd_epi32(_mm_mul_pd(old, scale));
        __m128i now = _mm_cvttpd_epi32(_mm_mul_pd(pos, scale));
        _mm_storeu_pd((double *)(dst + SPC_POS), pos);
        s->idx[n] = first + i;
        _mm_storel_epi64((__m128i *)&s->was[n], was);
        _mm_storel_epi64((__m128i *)&s->now[n], now);
        __m128i same = _mm_cmpeq_epi32(_mm_srai_epi32(was, 8), _mm_srai_epi32(now, 8));
        n += (uint32_t)((_mm_movemask_ps(_mm_castsi128_ps(same)) & 3) != 3);
    }
    s->n = n;
    s->k = 0;
    const uint8_t *base = src - (size_t)(first + cnt) * SPC_SIZE;
    for (uint32_t i = 0; i < n; i++) {
        if (spc_known(base + (size_t)s->idx[i] * SPC_SIZE, s->was[i], s->now[i])) continue;
        const uint8_t *chunk = spc_map_chunk(m, s->now[i]);
        if (chunk) __builtin_prefetch(spc_tile(chunk, s->now[i]), 0, 3);
    }
}

// frame: rbp of SpacePlatform::update, holds the platform bounds and its center
static inline __attribute__((always_inline)) int spc_check(
    uint8_t *c, uint64_t was, uint64_t now, const FaSpcMap *m, const uint8_t *frame) {
    if (!spc_known(c, was, now)) {
        const uint8_t *chunk = spc_map_chunk(m, now);
        if (!chunk || chunk[SPC_CH_STATUS] < 0x32) return SPC_DROP;
        uint16_t tile;
        memcpy(&tile, spc_tile(chunk, now), 2);
        if (tile != *spc_empty_tile) return SPC_NATIVE;
        uint16_t tiles;
        memcpy(&tiles, chunk + SPC_CH_TILES, 2);
        c[SPC_FLAGS] = (uint8_t)(((c[SPC_FLAGS] | 2U) & 0xfbU) | (tiles ? 4U : 0U));
    }
    const double x = *(const double *)(c + SPC_POS), y = *(const double *)(c + SPC_POS + 8);
    if (*(const double *)(frame - 0xe0) <= x && (frame[-0x80] & 1) && !(*(const double *)(frame - 0xc0) > y) &&
        !(x > *(const double *)(frame - 0xd0)) && !(y > *(const double *)(frame - 0x78))) return SPC_KEEP;
    // Outside. Remove it unless it moves towards the center
    double a = (*(const double *)(frame - 0x90) - x) * *(const double *)(c + SPC_MOVE);
    double b = (*(const double *)(frame - 0x88) - y) * *(const double *)(c + SPC_MOVE + 8);
    __asm__("" : "+x"(a), "+x"(b)); // no fused multiply-add
    return (0.0 >= b + a) ? SPC_DROP : SPC_KEEP;
}

static inline __attribute__((always_inline)) FaSpcMap spc_map(const uint8_t *platform) {
    const uint8_t *s = *(const uint8_t *const *)(platform + SPC_SURFACE) + SPC_COLUMNS;
    return (FaSpcMap){ *(const FaSpcColumn *const *)s, *(const int32_t *)(s + 8), *(const int32_t *)(s + 12) };
}

// Called at the loop head, also each time the native code finished a chunk
static int spc_run(uint8_t *cur, uint8_t *end, uint64_t idx, const uint8_t *frame, uint8_t *platform, FaSpcOut *out) {
    FaSpcState *s = &spc_state;
    idx = (uint32_t)idx;
    uint8_t *const base = cur - idx * SPC_SIZE;
    const FaSpcMap m = spc_map(platform);
    const __m128d drift = _mm_loadu_pd((const double *)(frame - 0xa0));
    if (!idx) {
        s->n = s->k = 0;
        s->done = cur;
        if (cfg_stats >= 2) {
            spc_stats.loops++;
            spc_stats.chunks += (unsigned long)(end - cur) / SPC_SIZE;
        }
    }
    for (;;) {
        while (s->k < s->n) {
            const uint32_t k = s->k++, i = s->idx[k];
            uint8_t *c = base + (size_t)i * SPC_SIZE;
            int r = spc_check(c, s->was[k], s->now[k], &m, frame);
            if (r == SPC_KEEP) continue;
            if (r == SPC_DROP) {
                uint32_t *e = *(uint32_t **)(platform + SPC_LIST_END);
                if (e != *(uint32_t **)(platform + SPC_LIST_CAP)) {
                    *e = i;
                    *(uint32_t **)(platform + SPC_LIST_END) = e + 1;
                    continue;
                }
            }
            if (cfg_stats >= 2) spc_stats.native++;
            out->cur = c;
            out->idx = i;
            out->pos = _mm_loadu_pd((const double *)(c + SPC_POS));
            out->was = _mm_cvtsi64_si128((long long)s->was[k]);
            out->now = _mm_cvtsi64_si128((long long)s->now[k]);
            out->tile = _mm_srai_epi32(out->now, 8);
            return r == SPC_DROP ? SPC_TO_REMOVE : SPC_TO_CHECK;
        }
        if (s->done == end) break;
        size_t left = (size_t)(end - s->done) / SPC_SIZE;
        uint32_t cnt = left < SPC_BLOCK ? (uint32_t)left : SPC_BLOCK;
        spc_move(s, s->done, s->done, (uint32_t)((size_t)(s->done - base) / SPC_SIZE), cnt, drift, &m);
        s->done += (size_t)cnt * SPC_SIZE;
        if (cfg_stats >= 2) spc_stats.checked += s->n;
    }
    out->cur = end;
    out->idx = (uint64_t)(end - base) / SPC_SIZE;
    return SPC_DONE;
}

// ----------------------------------------------------------------------------
// Shadow: the replacement works on a copy before the native loop starts, the
// results are compared when the native loop is done
// ----------------------------------------------------------------------------
static uint8_t *spc_copy, *spc_first, *spc_verdict;
static size_t spc_copy_n, spc_copy_cap, spc_list_n;
static int spc_shadow_open;

static void spc_shadow_enter(uint8_t *cur, uint8_t *end, uint64_t idx, const uint8_t *frame, uint8_t *platform) {
    if ((uint32_t)idx) return;
    size_t n = (size_t)(end - cur) / SPC_SIZE;
    if (n > spc_copy_cap) {
        size_t cap = n * 2U;
        void *p = mmap(NULL, cap * (SPC_SIZE + 1U), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) return;
        if (spc_copy) munmap(spc_copy, spc_copy_cap * (SPC_SIZE + 1U));
        spc_copy = p;
        spc_copy_cap = cap;
    }
    spc_verdict = spc_copy + spc_copy_cap * SPC_SIZE;
    memcpy(spc_copy, cur, n * SPC_SIZE);
    memset(spc_verdict, SPC_KEEP, n);
    spc_first = cur;
    spc_copy_n = n;
    spc_list_n = (size_t)(*(uint32_t **)(platform + SPC_LIST_END) - *(uint32_t **)(platform + SPC_LIST_BEGIN));
    const FaSpcMap m = spc_map(platform);
    const __m128d drift = _mm_loadu_pd((const double *)(frame - 0xa0));
    FaSpcState *s = &spc_state;
    for (size_t i = 0; i < n; i += SPC_BLOCK) {
        uint32_t cnt = n - i < SPC_BLOCK ? (uint32_t)(n - i) : SPC_BLOCK;
        spc_move(s, spc_copy + i * SPC_SIZE, spc_copy + i * SPC_SIZE, (uint32_t)i, cnt, drift, &m);
        for (uint32_t k = 0; k < s->n; k++)
            spc_verdict[s->idx[k]] = (uint8_t)spc_check(spc_copy + (size_t)s->idx[k] * SPC_SIZE, s->was[k], s->now[k], &m, frame);
    }
    spc_stats.loops++;
    spc_stats.chunks += n;
    spc_shadow_open = 1;
}

static void spc_shadow_leave(const uint8_t *platform) {
    if (!spc_shadow_open) return;
    spc_shadow_open = 0;
    const uint32_t *e = *(const uint32_t *const *)(platform + SPC_LIST_END);
    const uint32_t *l = *(const uint32_t *const *)(platform + SPC_LIST_BEGIN) + spc_list_n;
    for (size_t i = 0; i < spc_copy_n; i++) {
        const uint8_t *nat = spc_first + i * SPC_SIZE, *own = spc_copy + i * SPC_SIZE;
        int removed = (l < e && *l == i);
        if (removed) l++;
        spc_stats.checks++;
        if (spc_verdict[i] == SPC_NATIVE) { // decided by the native code, only the position is ours
            spc_stats.native++;
            spc_stats.mism += memcmp(nat + SPC_POS, own + SPC_POS, 16) != 0;
        } else {
            spc_stats.mism += memcmp(nat, own, SPC_SIZE) != 0 || removed != (spc_verdict[i] == SPC_DROP);
        }
    }
    spc_stats.mism += l != e;
}

static void sp_chunks_report(void) {
    char buf[224];
    snprintf(buf, sizeof(buf),
             "[FA SP_CHUNKS] mode=%d on=%d loops=%lu chunks=%lu checked=%lu native=%lu checks=%lu mism=%lu\n",
             cfg_sp_chunks, sp_chunks_active, spc_stats.loops, spc_stats.chunks, spc_stats.checked,
             spc_stats.native, spc_stats.checks, spc_stats.mism);
    fa_write_stderr(buf, strlen(buf));
}

static int sp_chunks_install(void) {
    FaBuild2128 build = fa_build_id_2128(exe_build_id, exe_build_id_valid);
    if (!sym_table || !build || cfg_sp_opt > 0) return 0;
    static const uint8_t exit_insn[7] = { 0x49, 0x8b, 0x85, 0x98, 0, 0, 0 }; // mov 0x98(r13), rax
    uintptr_t fn = fa_symbol_at_size("_ZN13SpacePlatform6updateEv", build == FA_BUILD_HEADLESS ? 0x4b83 : 0x4b56);
    if (!fn || memcmp((const void *)(fn + SPC_EXIT), exit_insn, 7) ||
        !fa_code_matches_2128(build, (const uint8_t *)fn + SPC_REGION, SPC_REGION_LEN,
                              UINT64_C(0x6b7f1a5d7a3e6318), UINT64_C(0xd694e2a307823025),
                              UINT64_C(0xd2e69456656f55d0))) return 0;
    spc_empty_tile = (const uint16_t *)fa_ins_rel32_target((const uint8_t *)fn, fn, SPC_EMPTY_DISP, SPC_EMPTY_DISP + 4);
    uint8_t *page = fa_rscan_alloc_near(fn);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patch[2] = { { fn + SPC_HEAD, (uintptr_t)page, 7 }, { 0, 0, 0 } };
    size_t patches = 1;
    // Live at the loop head: r12 (chunk), r13 (platform), r14 (end), r15 (index), rbp, xmm5, xmm6
    rs_bytes(&e, "\x48\x81\xec\x80\x00\x00\x00", 7);      // sub $0x80, rsp
    rs_bytes(&e, "\x0f\x29\x6c\x24\x50", 5);              // movaps xmm5, 0x50(rsp)
    rs_bytes(&e, "\x0f\x29\x74\x24\x60", 5);              // movaps xmm6, 0x60(rsp)
    rs_bytes(&e, "\x4c\x89\xe7\x4c\x89\xf6\x4c\x89\xfa", 9); // mov r12, rdi; mov r14, rsi; mov r15, rdx
    rs_bytes(&e, "\x48\x89\xe9\x4d\x89\xe8\x49\x89\xe1", 9); // mov rbp, rcx; mov r13, r8; mov rsp, r9
    if (cfg_sp_chunks == 2) {
        rs_call_fn(&e, (uintptr_t)&spc_shadow_enter);
        rs_bytes(&e, "\x0f\x28\x6c\x24\x50\x0f\x28\x74\x24\x60", 10);
        rs_bytes(&e, "\x48\x81\xc4\x80\x00\x00\x00", 7);
        rs_bytes(&e, (const void *)(fn + SPC_HEAD), 7);   // movupd 0x20(r12), xmm1
        rs_jmp_abs(&e, fn + SPC_HEAD + 7);
        patch[1] = (FaRsPatch){ fn + SPC_EXIT, rs_pc(&e), 7 };
        patches = 2;
        rs_bytes(&e, "\x4c\x89\xef", 3);                  // mov r13, rdi
        rs_call_fn(&e, (uintptr_t)&spc_shadow_leave);
        rs_bytes(&e, exit_insn, 7);
        rs_jmp_abs(&e, fn + SPC_EXIT + 7);
    } else {
        rs_call_fn(&e, (uintptr_t)&spc_run);
        rs_bytes(&e, "\x0f\x28\x04\x24", 4);              // movaps (rsp), xmm0
        rs_bytes(&e, "\x0f\x28\x54\x24\x10\x0f\x28\x5c\x24\x20", 10); // xmm2, xmm3
        rs_bytes(&e, "\x0f\x28\x64\x24\x30", 5);          // xmm4
        rs_bytes(&e, "\x4c\x8b\x64\x24\x40\x4c\x8b\x7c\x24\x48", 10); // r12, r15
        rs_bytes(&e, "\x0f\x28\x6c\x24\x50\x0f\x28\x74\x24\x60", 10); // xmm5, xmm6
        rs_bytes(&e, "\x48\x81\xc4\x80\x00\x00\x00", 7);  // add $0x80, rsp
        rs_bytes(&e, "\x83\xf8\x01", 3);                  // cmp $1, eax
        size_t at = e.pos;
        rs_bytes(&e, "\x74\x00\x77\x00", 4);              // je check; ja remove
        rs_jmp_abs(&e, fn + SPC_EXIT);
        if (!e.oom) page[at + 1] = (uint8_t)(e.pos - (at + 2));
        rs_jmp_abs(&e, fn + SPC_CHECK);
        if (!e.oom) page[at + 3] = (uint8_t)(e.pos - (at + 4));
        rs_jmp_abs(&e, fn + SPC_REMOVE);
    }
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) || !fa_rscan_patch_all(patch, patches)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
