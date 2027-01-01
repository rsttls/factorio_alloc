// ============================================================================
// Collector search for new asteroid chunks (FA_AC_SPAWN), Linux 2.1.28
//
// When an asteroid dies, CreateAsteroidChunkEffectItem::applyInternal offers each
// new chunk to all collectors of the platform it will drift past. It walks the
// collector set and reads prototype, quality and position of each collector for
// that, a few hundred per chunk on large platforms, and nearly all are too far
// away. Keep position and squared range of the collectors in set order and test
// four at a time. Collectors in reach get the same calls in the same order.
// The arithmetic is the native one, operation by operation.
//
// The copy belongs to one platform. Everything that changes a collector set or
// the position of a collector advances spn_epoch first, which drops the copy.
//
// Modes: 0 = off, 1 = live, 2 = shadow, native calls are compared
// ============================================================================
enum {
    SPN_LOOP = 0x47f, SPN_CALL = 0x4a7, SPN_NEXT = 0x90, // applyInternal: search, its call, after the search
    SPN_QUALITIES = 0x499, SPN_RANGE_K = 0x506, SPN_LIMIT = 0x5d5, // rip displacements of its operands
    SPN_PL_SET = 0xd0, SPN_PL_SPEED = 0x2e0,             // SpacePlatform: collector set, speed
    SPN_MAX = 4096
};
typedef struct SpnNode { uint64_t color; struct SpnNode *parent, *left, *right; const uint8_t *value; } SpnNode;
typedef struct {
    const uint8_t *platform;
    const SpnNode *first;
    uint64_t epoch, size;
    double   x[SPN_MAX], y[SPN_MAX], r2[SPN_MAX];
    const uint8_t *col[SPN_MAX];
} FaSpnCopy;
typedef void (*FaSpnOffer)(const uint8_t *collector, uint8_t *chunk, uint64_t ticks);

static int cfg_ac_spawn, ac_spawn_active;
static uint64_t spn_epoch = 1;
static FaSpnCopy spn_copy;
static FaSpnOffer spn_offer;
static const SpnNode *(*spn_increment)(const SpnNode *);
static const double *spn_range_k, *spn_limit;
static const uint8_t *const *const *spn_qualities;
static struct { unsigned long chunks, tests, copies, offers, checks, mism; } spn_stats;
static struct { const uint8_t *col; uint64_t ticks; } spn_expect[SPN_MAX];
static size_t spn_expect_n, spn_expect_k;

// No fused multiply-add for a product
#define SPN_PRODUCT(v) __asm__("" : "+x"(v))

static inline __attribute__((always_inline)) double spn_range2(const uint8_t *col) {
    const uint8_t *ranges = *(const uint8_t *const *)(*(const uint8_t *const *)(col + 0x48) + 0x520);
    const uint8_t *quality = (*spn_qualities)[col[0x91]];
    double r = (*(const double *)(ranges + 0xa8) + *(const double *)(quality + 0x400)) * *spn_range_k;
    return r * r;
}

static int spn_refresh(FaSpnCopy *c, const uint8_t *platform) {
    const SpnNode *head = (const SpnNode *)(platform + SPN_PL_SET);
    uint64_t size = *(const uint64_t *)(platform + SPN_PL_SET + 0x20);
    uint64_t epoch = __atomic_load_n(&spn_epoch, __ATOMIC_ACQUIRE);
    if (__builtin_expect(c->platform == platform && c->epoch == epoch && c->size == size && c->first == head->left, 1)) return 1;
    c->platform = NULL;
    if (size > SPN_MAX) return 0;
    size_t n = 0;
    for (const SpnNode *i = head->left; i != head; i = spn_increment(i), n++) {
        if (n == size) return 0;
        c->x[n] = *(const double *)(i->value + 0x1b8);
        c->y[n] = *(const double *)(i->value + 0x1c0);
        c->r2[n] = spn_range2(i->value);
        c->col[n] = i->value;
    }
    c->platform = platform;
    c->first = head->left;
    c->epoch = epoch;
    c->size = size;
    spn_stats.copies++;
    return 1;
}

// Ticks until the chunk enters the range, 0 if it is there already, all ones if never
static inline __attribute__((always_inline)) uint64_t spn_ticks(double t, double r2, double vv) {
    __m128d root = _mm_set_sd(r2 / vv);
    t -= _mm_cvtsd_f64(_mm_sqrt_sd(root, root));
    if (t != t) return 0U;
    if (t >= *spn_limit) return UINT64_MAX;
    return (0.0 >= t) ? 0U : (uint64_t)t;
}

__attribute__((target("avx2")))
static void spn_search(const uint8_t *platform, uint8_t *chunk, int dry) {
    const FaSpnCopy *c = &spn_copy;
    const double px = *(const double *)(chunk + 0x20), py = *(const double *)(chunk + 0x28);
    const double vx = *(const double *)(chunk + 0x30) + 0.0;
    const double vy = *(const double *)(platform + SPN_PL_SPEED) + *(const double *)(chunk + 0x38);
    double vxx = vx * vx, vyy = vy * vy;
    SPN_PRODUCT(vxx);
    SPN_PRODUCT(vyy);
    const double vv = vyy + vxx;
    const __m256d Px = _mm256_set1_pd(px), Py = _mm256_set1_pd(py), Vx = _mm256_set1_pd(vx), Vy = _mm256_set1_pd(vy);
    const __m256d VV = _mm256_set1_pd(vv), zero = _mm256_setzero_pd();
    const size_t n = c->size;
    spn_stats.chunks++;
    spn_stats.tests += n;
    for (size_t i = 0; i < n; i += 4) {
        __m256d cx = _mm256_loadu_pd(&c->x[i]), cy = _mm256_loadu_pd(&c->y[i]), r2 = _mm256_loadu_pd(&c->r2[i]);
        __m256d dx = _mm256_sub_pd(cx, Px), dy = _mm256_sub_pd(cy, Py);
        __m256d a = _mm256_mul_pd(Vx, dx), b = _mm256_mul_pd(Vy, dy);
        SPN_PRODUCT(a);
        SPN_PRODUCT(b);
        __m256d s = _mm256_add_pd(b, a); // > 0 when the chunk moves towards the collector
        __m256d e = _mm256_mul_pd(dx, dx), f = _mm256_mul_pd(dy, dy);
        SPN_PRODUCT(e);
        SPN_PRODUCT(f);
        __m256d away = _mm256_and_pd(_mm256_cmp_pd(zero, s, _CMP_GE_OQ),
                                     _mm256_cmp_pd(_mm256_add_pd(f, e), r2, _CMP_GT_OQ));
        unsigned near = ~(unsigned)_mm256_movemask_pd(away) & 15U;
        if (n - i < 4) near &= (1U << (n - i)) - 1U;
        if (!near) continue;
        // Closest distance on the way
        __m256d t = _mm256_div_pd(s, VV);
        __m256d qx = _mm256_mul_pd(t, Vx), qy = _mm256_mul_pd(t, Vy);
        SPN_PRODUCT(qx);
        SPN_PRODUCT(qy);
        qx = _mm256_sub_pd(_mm256_add_pd(Px, qx), cx);
        qy = _mm256_sub_pd(_mm256_add_pd(Py, qy), cy);
        qx = _mm256_mul_pd(qx, qx);
        qy = _mm256_mul_pd(qy, qy);
        SPN_PRODUCT(qx);
        SPN_PRODUCT(qy);
        near &= ~(unsigned)_mm256_movemask_pd(_mm256_cmp_pd(_mm256_add_pd(qy, qx), r2, _CMP_GT_OQ));
        if (!near) continue;
        double ts[4];
        _mm256_storeu_pd(ts, t);
        for (; near; near &= near - 1U) {
            unsigned k = (unsigned)__builtin_ctz(near);
            uint64_t ticks = spn_ticks(ts[k], c->r2[i + k], vv);
            if (ticks == UINT64_MAX) continue;
            spn_stats.offers++;
            if (dry) {
                spn_expect[spn_expect_n].col = c->col[i + k];
                spn_expect[spn_expect_n++].ticks = ticks;
            } else {
                spn_offer(c->col[i + k], chunk, ticks);
            }
        }
    }
}

// 0 when the native search has to run
static int spn_run(const uint8_t *platform, uint8_t *chunk) {
    if (!spn_refresh(&spn_copy, platform)) return 0;
    spn_search(platform, chunk, 0);
    return 1;
}

static void spn_shadow_enter(const uint8_t *platform, uint8_t *chunk) {
    spn_stats.mism += spn_expect_k != spn_expect_n; // calls the native search did not make
    spn_expect_k = spn_expect_n = 0;
    if (spn_refresh(&spn_copy, platform)) spn_search(platform, chunk, 1);
    else spn_expect_k = spn_expect_n = SIZE_MAX;
}

static void spn_shadow_offer(const uint8_t *collector, uint8_t *chunk, uint64_t ticks) {
    if (spn_expect_n != SIZE_MAX) {
        spn_stats.checks++;
        if (spn_expect_k >= spn_expect_n || spn_expect[spn_expect_k].col != collector ||
            spn_expect[spn_expect_k].ticks != ticks) spn_stats.mism++;
        else spn_expect_k++;
    }
    spn_offer(collector, chunk, ticks);
}

static void ac_spawn_report(void) {
    char buf[224];
    snprintf(buf, sizeof(buf), "[FA AC_SPAWN] mode=%d on=%d chunks=%lu tests=%lu copies=%lu offers=%lu checks=%lu mism=%lu\n",
             cfg_ac_spawn, ac_spawn_active, spn_stats.chunks, spn_stats.tests, spn_stats.copies, spn_stats.offers,
             spn_stats.checks, spn_stats.mism);
    fa_write_stderr(buf, strlen(buf));
}

typedef struct { const char *name; size_t size, moved; uint64_t print[3]; } FaSpnWriter;
static const FaSpnWriter spn_writers[] = {
    { "_ZN17AsteroidCollector5setupERK9SetupData", 0x7fc, 6,
      { UINT64_C(0x6c5d02c10127450d), UINT64_C(0xe104cc8ae9b1ebb6), UINT64_C(0x20ec84c5f0c50a71) } },
    { "_ZN17AsteroidCollector9onDestroyEv", 0x34e, 6,
      { UINT64_C(0x5da87e26a4ec6140), UINT64_C(0x3e1caae2ddb4df95), UINT64_C(0xd36b1d376f6b2ce4) } },
    { "_ZN17AsteroidCollector16setupBoundingBoxEv", 0x8d, 5,
      { UINT64_C(0x2b63591824677527), UINT64_C(0x9a57e8109f61f739), UINT64_C(0x2f120f7b5e7599ce) } },
    { "_ZN17AsteroidCollector18unsetupBoundingBoxEv", 0x26, 7,
      { UINT64_C(0xa86f2ced7cc2d411), UINT64_C(0xa86f2ced7cc2d411), UINT64_C(0xa86f2ced7cc2d411) } },
    { "_ZN17AsteroidCollectorD2Ev", 0x29c, 6,
      { UINT64_C(0xd4ffb5b909d0cc68), UINT64_C(0x08b011b6e4bc38a4), UINT64_C(0xb75429998828d932) } },
};
#define SPN_WRITERS (sizeof(spn_writers) / sizeof(spn_writers[0]))

static int ac_spawn_install(void) {
    FaBuild2128 build = fa_build_id_2128(exe_build_id, exe_build_id_valid);
    if (!sym_table || !build || !__builtin_cpu_supports("avx2")) return 0;
    uintptr_t fn = fa_symbol_at_size("_ZNK29CreateAsteroidChunkEffectItem13applyInternalERK14TriggerContext", 0x683);
    uintptr_t offer = fa_symbol_at_size("_ZN17AsteroidCollector19addProspectiveChunkER13AsteroidChunk7MapTick", 0x3b7);
    if (!fn || !offer || !fa_code_matches_2128(build, (const uint8_t *)fn, 0x683, UINT64_C(0x2d423a5296c6ec88),
                                               UINT64_C(0x6b1f48956579aabe), UINT64_C(0x45382d667a5665eb))) return 0;
    const uint8_t *code = (const uint8_t *)fn;
    if (fa_ins_rel32_target(code, fn, SPN_CALL + 1, SPN_CALL + 5) != offer) return 0;
    spn_offer     = (FaSpnOffer)offer;
    spn_increment = (const SpnNode *(*)(const SpnNode *))fa_ins_rel32_target(code, fn, SPN_LOOP + 0x45, SPN_LOOP + 0x49);
    spn_qualities = (const uint8_t *const *const *)fa_ins_rel32_target(code, fn, SPN_QUALITIES, SPN_QUALITIES + 4);
    spn_range_k   = (const double *)fa_ins_rel32_target(code, fn, SPN_RANGE_K, SPN_RANGE_K + 4);
    spn_limit     = (const double *)fa_ins_rel32_target(code, fn, SPN_LIMIT, SPN_LIMIT + 4);

    uint8_t *page = fa_rscan_alloc_near(fn);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patch[SPN_WRITERS + 2];
    size_t n = 0;
    for (; n < SPN_WRITERS; n++) {
        const FaSpnWriter *w = &spn_writers[n];
        uintptr_t at = fa_symbol_at_size(w->name, w->size);
        if (!at || !fa_code_matches_2128(build, (const uint8_t *)at, w->size, w->print[0], w->print[1], w->print[2])) {
            munmap(page, 4096);
            return 0;
        }
        patch[n] = (FaRsPatch){ at, rs_pc(&e), w->moved };
        rs_bytes(&e, "\x48\xb8", 2);                 // mov $spn_epoch, rax
        rs_u64(&e, (uint64_t)(uintptr_t)&spn_epoch);
        rs_bytes(&e, "\xf0\x48\xff\x00", 4);         // lock incq (rax)
        rs_bytes(&e, (const void *)at, w->moved);
        rs_jmp_abs(&e, at + w->moved);
    }
    // r15 is the platform, r12 the new chunk. The search leaves nothing behind in registers
    patch[n++] = (FaRsPatch){ fn + SPN_LOOP, rs_pc(&e), 7 };
    rs_bytes(&e, "\x4c\x89\xff\x4c\x89\xe6", 6);     // mov r15, rdi; mov r12, rsi
    if (cfg_ac_spawn == 2) {
        rs_call_fn(&e, (uintptr_t)&spn_shadow_enter);
        rs_bytes(&e, (const void *)(fn + SPN_LOOP), 7);
        rs_jmp_abs(&e, fn + SPN_LOOP + 7);
        patch[n++] = (FaRsPatch){ fn + SPN_CALL, rs_pc(&e), 5 };
        rs_call_fn(&e, (uintptr_t)&spn_shadow_offer);
        rs_jmp_abs(&e, fn + SPN_CALL + 5);
    } else {
        rs_call_fn(&e, (uintptr_t)&spn_run);
        rs_bytes(&e, "\x85\xc0\x74\x00", 4);         // test eax, eax; je native
        size_t at = e.pos;
        rs_jmp_abs(&e, fn + SPN_NEXT);
        if (!e.oom) page[at - 1] = (uint8_t)(e.pos - at);
        rs_bytes(&e, (const void *)(fn + SPN_LOOP), 7); // mov 0xe0(r15), rax
        rs_jmp_abs(&e, fn + SPN_LOOP + 7);
    }
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) || !fa_rscan_patch_all(patch, n)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
