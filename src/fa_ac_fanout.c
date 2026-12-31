// Linux 2.1.28 CreateAsteroidChunkEffectItem::applyInternal. One effect
// can spawn several chunks. Its offset loop only samples the RNG, gets
// the source asteroid, appends/relocates chunks and offers them to the
// platform's ordered collector set. It never updates the entities themselves.
enum { ACF_MAX = 2048 };
typedef struct {
    void *collector;
    uint64_t tick;
} AcfOffer;
typedef struct {
    void *collectors[ACF_MAX];
    double x[ACF_MAX], y[ACF_MAX], radius2[ACF_MAX];
    size_t count;
} AcfGeometry;

static int cfg_ac_fanout, acf_active;
static ac_add_chunk_fn acf_add;
static uint8_t *(*acf_next)(uint8_t *);
static uint8_t ***acf_quality_table;
static struct {
    unsigned long builds, reused, bypass, pairs, offers, checks, mismatch;
} acf_stats;
#define ACF_ADD(field, n) __atomic_fetch_add(&acf_stats.field, (n), __ATOMIC_RELAXED)

// One bounded scratch area. Only the thread holding it can read the snapshot.
// An effect nested in any of the original calls always takes the native path.
static unsigned char acf_busy;
static __thread const uint8_t *acf_frame;
static struct {
    AcfGeometry geometry;
    uint8_t *first, *chunk;
    int invalid;
    size_t predicted, observed;
    AcfOffer offers[ACF_MAX];
} acf;

static inline uint8_t *acf_ptr(const uint8_t *p) {
    uint8_t *value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static inline double acf_double(const uint8_t *p) {
    double value;
    memcpy(&value, p, sizeof(value));
    return value;
}

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#else
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif

// Only read the current tree. A new effect always starts at begin(), even
// if platform, tick, count, root and allocator addresses are all unchanged.
static int acf_snapshot(uint8_t *platform, int verify) {
    AcfGeometry *g = &acf.geometry;
    uint8_t *end = platform + 0xd0, *node = acf_ptr(platform + 0xe0);
    uint8_t **qualities = *acf_quality_table;
    if (!qualities) return 0;
    for (size_t i = 0; i < g->count; ++i) {
        if (!node || node == end) return 0;
        uint8_t *c = acf_ptr(node + 0x20);
        uint8_t *proto = acf_ptr(c + 0x48);
        double radius = acf_double(acf_ptr(proto + 0x520) + 0xa8);
        radius += acf_double(qualities[c[0x91]] + 0x400);
        radius *= fa_ac_sqrt2();
        double x = acf_double(c + 0x1b8), y = acf_double(c + 0x1c0), r2 = radius * radius;
        if (verify) {
            if (g->collectors[i] != c || memcmp(&x, &g->x[i], 8) ||
                memcmp(&y, &g->y[i], 8) || memcmp(&r2, &g->radius2[i], 8)) return 0;
        } else {
            g->collectors[i] = c;
            g->x[i] = x;
            g->y[i] = y;
            g->radius2[i] = r2;
        }
        node = acf_next(node);
    }
    return node == end;
}

typedef struct { double x, y, vx, vy; } AcfMotion;

// The scalar tail and the four-lane loop both reject only ordered greater
// distances. At zero speed the projected time may be NaN (arrival tick 0).
__attribute__((target("avx2")))
static size_t acf_project(const AcfGeometry *g, AcfMotion m, uint8_t *chunk,
                          ac_add_chunk_fn offer) {
    double speed2 = m.vy * m.vy + m.vx * m.vx;
    __m256d x = _mm256_set1_pd(m.x), y = _mm256_set1_pd(m.y);
    __m256d vx = _mm256_set1_pd(m.vx), vy = _mm256_set1_pd(m.vy);
    __m256d v2 = _mm256_set1_pd(speed2);
    size_t i = 0, hits = 0;
    for (; i + 4 <= g->count; i += 4) {
        __m256d cx = _mm256_loadu_pd(g->x + i), cy = _mm256_loadu_pd(g->y + i);
        __m256d r2 = _mm256_loadu_pd(g->radius2 + i);
        __m256d dx = cx - x, dy = cy - y;
        __m256d dot = vy * dy + vx * dx;
        __m256d away = _mm256_cmp_pd(dot, _mm256_setzero_pd(), _CMP_LE_OQ);
        __m256d outside = _mm256_cmp_pd(dy * dy + dx * dx, r2, _CMP_GT_OQ);
        unsigned mask = 15U ^ (unsigned)_mm256_movemask_pd(_mm256_and_pd(away, outside));
        if (!mask) continue;
        __m256d t = _mm256_div_pd(dot, v2);
        __m256d ex = (x + t * vx) - cx, ey = (y + t * vy) - cy;
        mask &= ~(unsigned)_mm256_movemask_pd(_mm256_cmp_pd(ey * ey + ex * ex, r2, _CMP_GT_OQ));
        while (mask) {
            unsigned lane = (unsigned)__builtin_ctz(mask);
            double arrival = t[lane] - fa_ac_sqrtsd(g->radius2[i+lane] / speed2);
            hits += fa_ac_handle_hit(g->collectors[i+lane], chunk, arrival, offer);
            mask &= mask - 1;
        }
    }
    for (; i < g->count; ++i) {
        double dx = g->x[i] - m.x, dy = g->y[i] - m.y;
        double dot = m.vy * dy + m.vx * dx, r2 = g->radius2[i];
        if (dot <= 0 && dy * dy + dx * dx > r2) continue;
        double t = dot / speed2;
        double ex = (m.x + t * m.vx) - g->x[i], ey = (m.y + t * m.vy) - g->y[i];
        if (ey * ey + ex * ex > r2) continue;
        hits += fa_ac_handle_hit(g->collectors[i], chunk, t - fa_ac_sqrtsd(r2 / speed2), offer);
    }
    return hits;
}

#ifdef __clang__
#pragma STDC FP_CONTRACT DEFAULT
#else
#pragma GCC pop_options
#endif

static void acf_predict(void *collector, void *chunk, uint64_t tick) {
    (void)chunk;
    acf.offers[acf.predicted++] = (AcfOffer){collector, tick};
}

static void acf_release(void) {
    acf_frame = NULL;
    __atomic_clear(&acf_busy, __ATOMIC_RELEASE);
}

// r14 walks the effect's offset vector. Both chunk append paths converge
// here with the new chunk in r12, including after vector reallocation.
static int acf_spawn(uint8_t *platform, uint8_t *chunk, const uint8_t *frame, uint8_t *offset) {
    size_t count;
    memcpy(&count, platform + 0xf0, sizeof(count));
    int shadow = cfg_ac_fanout == 2;
    if (acf_frame && acf_frame != frame) {
        acf.invalid = 1;
        goto bypass;
    }
    if (offset == acf_ptr(acf_ptr(frame - 0x30) + 0x30)) {
        if (acf_frame) acf_release();
        if (count < 4 || count > ACF_MAX ||
            __atomic_test_and_set(&acf_busy, __ATOMIC_ACQUIRE)) goto bypass;
        acf_frame = frame;
        acf.invalid = 0;
        acf.first = acf_ptr(platform + 0xe0);
        acf.geometry.count = count;
        if (!acf_snapshot(platform, 0)) goto abandon;
        if (cfg_stats >= 2) ACF_ADD(builds, 1);
    } else {
        if (!acf_frame) goto bypass;
        if (acf.invalid || acf.first != acf_ptr(platform + 0xe0) ||
            count != acf.geometry.count || (shadow && !acf_snapshot(platform, 1))) {
            if (shadow) ACF_ADD(mismatch, 1);
            goto abandon;
        }
        if (cfg_stats >= 2) ACF_ADD(reused, 1);
    }

    // All bailout decisions precede the first mutation. The original offer
    // owns filtering, duplicate checks, targeter links and reservations.
    AcfMotion motion;
    memcpy(&motion, chunk + 0x20, sizeof(motion));
    motion.vx += 0.0;
    motion.vy += acf_double(platform + 0x2e0);
    acf.chunk = chunk;
    acf.observed = acf.predicted = 0;
    size_t hits = acf_project(&acf.geometry, motion, chunk, shadow ? acf_predict : acf_add);
    if (cfg_stats >= 2) {
        ACF_ADD(pairs, count);
        ACF_ADD(offers, hits);
    }
    return !shadow;
abandon:
    acf_release();
bypass:
    if (cfg_stats >= 2) ACF_ADD(bypass, 1);
    return 0;
}

// Shadow interposes the original call only to compare the ordered stream.
// Always forward the game's own arguments exactly once.
static void acf_observe(void *collector, void *chunk, uint64_t tick, const uint8_t *frame) {
    if (acf_frame == frame) {
        size_t i = acf.observed++;
        if (i >= acf.predicted || acf.offers[i].collector != collector ||
            acf.chunk != chunk || acf.offers[i].tick != tick) ACF_ADD(mismatch, 1);
    }
    acf_add(collector, chunk, tick);
}

static void acf_finish(const uint8_t *frame, uint8_t *offset) {
    if (acf_frame != frame) return;
    if (cfg_ac_fanout == 2) {
        ACF_ADD(checks, 1);
        if (acf.predicted != acf.observed) ACF_ADD(mismatch, 1);
    }
    if (offset + 16 == acf_ptr(frame - 0x90)) acf_release();
}
#undef ACF_ADD

static void acf_report(void) {
    char buf[320];
#define ACF_GET(field) __atomic_load_n(&acf_stats.field, __ATOMIC_RELAXED)
    snprintf(buf, sizeof(buf),
        "[FA AC_FANOUT] mode=%d on=%d builds=%lu reused=%lu bypass=%lu pairs=%lu offers=%lu checks=%lu mism=%lu\n",
        cfg_ac_fanout, acf_active, ACF_GET(builds), ACF_GET(reused), ACF_GET(bypass),
        ACF_GET(pairs), ACF_GET(offers), ACF_GET(checks), ACF_GET(mismatch));
#undef ACF_GET
    fa_write_stderr(buf, strlen(buf));
}

static int acf_install(void) {
#ifdef __FAST_MATH__
    return 0;
#endif
    FaBuild2128 build = fa_build_id_2128(exe_build_id, exe_build_id_valid);
    if (!sym_table || !build ||
        !__builtin_cpu_supports("avx2")) return 0;
    uintptr_t apply = fa_symbol_at_size("_ZNK29CreateAsteroidChunkEffectItem13applyInternalERK14TriggerContext", 0x683);
    uintptr_t add = fa_symbol_at_size("_ZN17AsteroidCollector19addProspectiveChunkER13AsteroidChunk7MapTick", 0x3b7);
    uintptr_t next = fa_symbol_at_size("_ZSt18_Rb_tree_incrementPSt18_Rb_tree_node_base", 0x49);
    if (!apply || !add || !next ||
        !fa_code_matches_2128(build, (const uint8_t *)apply, 0x683,
                              UINT64_C(0x2d423a5296c6ec88), UINT64_C(0x6b1f48956579aabe), UINT64_C(0x45382d667a5665eb)) ||
        !fa_code_matches_2128(build, (const uint8_t *)add, 0x3b7,
                              UINT64_C(0x70e1ba3cb36709e8), UINT64_C(0xfb2f6bd6553e24cd), UINT64_C(0x80cd7b755b5300ee)) ||
        !fa_call_matches((const uint8_t *)apply + 0x4a7, add) ||
        !fa_call_matches((const uint8_t *)apply + 0x4c3, next)) return 0;

    uint8_t *page = fa_rscan_alloc_near(apply);
    if (!page) return 0;
    int32_t disp;
    memcpy(&disp, (const void *)(apply + 0x499), 4);
    acf_quality_table = (uint8_t ***)(apply + 0x49d + (intptr_t)disp);
    acf_add = (ac_add_chunk_fn)add;
    acf_next = (uint8_t *(*)(uint8_t *))next;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patches[3];
    uintptr_t start = apply + 0x47f, done = apply + 0x90;
    patches[0] = (FaRsPatch){start, rs_pc(&e), 7};
    // SysV, already call aligned. r15=platform, r12=chunk, rbp=frame, r14=offset.
    rs_bytes(&e, "\x4c\x89\xff\x4c\x89\xe6\x48\x89\xea\x4c\x89\xf1", 12);
    rs_call_fn(&e, (uintptr_t)acf_spawn);
    rs_bytes(&e, "\x85\xc0\x74\x05", 4); // fallback replays mov rax,[r15+0xe0]
    rs_jmp_abs(&e, done);
    rs_bytes(&e, (const void *)start, 7);
    rs_jmp_abs(&e, start + 7);

    patches[1] = (FaRsPatch){done, rs_pc(&e), 11};
    rs_bytes(&e, "\x48\x89\xef\x4c\x89\xf6", 6); // rbp, r14
    rs_call_fn(&e, (uintptr_t)acf_finish);
    rs_bytes(&e, (const void *)done, 11); // add r14,16 / cmp r14,[rbp-0x90]
    rs_jmp_abs(&e, done + 11);
    if (cfg_ac_fanout == 2) {
        patches[2] = (FaRsPatch){apply + 0x4a7, rs_pc(&e), 5};
        rs_bytes(&e, "\x48\x89\xe9", 3); // fourth argument = rbp
        rs_call_fn(&e, (uintptr_t)acf_observe);
        rs_jmp_abs(&e, apply + 0x4ac);
    }
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) ||
        !fa_rscan_patch_all(patches, cfg_ac_fanout == 2 ? 3 : 2)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
