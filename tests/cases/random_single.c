// Randomized single thread test against the shadow model.
// Run as random_single [seed] [ops]. FA_TEST_LIVE_MB caps the live bytes.
// Any failure prints the seed, rerun with the same seed to reproduce it.
#include "model.h"
#include "sites.h"

FA_D10(FA_SITE_MALLOC_DEF, 1) FA_D10(FA_SITE_MALLOC_DEF, 2) FA_D10(FA_SITE_MALLOC_DEF, 3)
FA_D10(FA_SITE_MALLOC_DEF, 4) FA_D10(FA_SITE_MALLOC_DEF, 5) FA_D10(FA_SITE_MALLOC_DEF, 6)
FA_D10(FA_SITE_CALLOC_DEF, 1) FA_D10(FA_SITE_CALLOC_DEF, 2)

static site_fn const malloc_sites[] = {
    FA_D10(FA_SITE_MALLOC_PTR, 1) FA_D10(FA_SITE_MALLOC_PTR, 2) FA_D10(FA_SITE_MALLOC_PTR, 3)
    FA_D10(FA_SITE_MALLOC_PTR, 4) FA_D10(FA_SITE_MALLOC_PTR, 5) FA_D10(FA_SITE_MALLOC_PTR, 6)
};
static site_fn const calloc_sites[] = {
    FA_D10(FA_SITE_CALLOC_PTR, 1) FA_D10(FA_SITE_CALLOC_PTR, 2)
};
#define NMALLOC_SITES (sizeof(malloc_sites) / sizeof(malloc_sites[0]))
#define NCALLOC_SITES (sizeof(calloc_sites) / sizeof(calloc_sites[0]))

static BlockSet live;
static uint64_t rng;
static uint32_t classes[256];
static int nclasses;
static size_t live_cap;
static unsigned long stat_ops[8];

static size_t pick_size(void) {
    uint64_t r = rng_below(&rng, 1000);
    if (r < 380) return 1 + rng_below(&rng, 256);
    if (r < 600 && nclasses) {
        size_t c = classes[rng_below(&rng, (uint64_t)nclasses)];
        long n = (long)c + (long)rng_below(&rng, 5) - 2;
        return n > 0 ? (size_t)n : 1;
    }
    if (r < 800) return 257 + rng_below(&rng, 32832 - 256);
    if (r < 850) return 0;
    if (r < 900) {
        size_t base = (size_t)1 << rng_below(&rng, 18);
        long n = (long)base + (long)rng_below(&rng, 3) - 1;
        return n > 0 ? (size_t)n : 1;
    }
    if (r < 995) return 32833 + rng_below(&rng, 600000);
    return 600000 + rng_below(&rng, 6U << 20);
}

static size_t pick_align(void) {
    uint64_t r = rng_below(&rng, 100);
    if (r < 85) return (size_t)8 << rng_below(&rng, 13);  // 8 B .. 32 KiB
    if (r < 97) return (size_t)65536 << rng_below(&rng, 2);
    return (size_t)1 << 20;
}

static void do_alloc(void) {
    size_t size = pick_size();
    size_t align = malloc_align_for(size);
    uint32_t origin;
    void *p = NULL;
    int zeroed = 0;
    uint64_t r = rng_below(&rng, 100);
    if (r < 35) {
        origin = ORIGIN_SITE_MALLOC;
        p = malloc_sites[rng_below(&rng, NMALLOC_SITES)](size);
    } else if (r < 47) {
        origin = ORIGIN_SITE_CALLOC;
        p = calloc_sites[rng_below(&rng, NCALLOC_SITES)](size);
        zeroed = 1;
    } else if (r < 57) {
        origin = ORIGIN_MALLOC;
        p = malloc(size);
    } else if (r < 62) {
        origin = ORIGIN_CALLOC;
        size_t n = 1 + rng_below(&rng, 16);
        size = (size / n + 1) * n;
        align = malloc_align_for(size);
        p = calloc(n, size / n);
        zeroed = 1;
    } else if (r < 72) {
        origin = ORIGIN_POSIX_MEMALIGN;
        align = pick_align();
        if (posix_memalign(&p, align, size) != 0) p = NULL;
    } else if (r < 78) {
        origin = ORIGIN_ALIGNED_ALLOC;
        align = pick_align();
        p = aligned_alloc(align, size);
    } else if (r < 83) {
        origin = ORIGIN_MEMALIGN;
        align = pick_align();
        p = memalign(align, size);
    } else if (r < 85) {
        origin = ORIGIN_VALLOC;
        align = 4096;
        p = valloc(size);
    } else if (r < 87) {
        origin = ORIGIN_PVALLOC;
        align = 4096;
        p = pvalloc(size);
        size = (size + 4095) & ~(size_t)4095;
    } else if (r < 93) {
        origin = ORIGIN_REALLOC;
        p = realloc(NULL, size);
    } else {
        origin = ORIGIN_REALLOCARRAY;
        size_t n = 1 + rng_below(&rng, 8);
        size = (size / n + 1) * n;
        align = malloc_align_for(size);
        p = reallocarray(NULL, n, size / n);
    }
    REQUIRE(p != NULL, "%s(%zu, align %zu) returned NULL", origin_names[origin], size, align);
    if (zeroed) CHECK(is_zero(p, size), "%s(%zu) returned dirty memory", origin_names[origin], size);
    model_add(&live, p, size, align, origin, rng_next(&rng));
    stat_ops[0]++;
}

static void do_free(void) {
    uint32_t id = bs_random(&live, &rng);
    if (!id) return;
    Block b = *bs_get(&live, id);
    block_verify(&b, "free");
    bs_remove(&live, id);
    free((void *)b.addr);
    stat_ops[1]++;
}

static void do_realloc(void) {
    uint32_t id = bs_random(&live, &rng);
    if (!id) return;
    Block b = *bs_get(&live, id);
    size_t ns;
    switch (rng_below(&rng, 6)) {
    case 0:  ns = b.size + 1; break;
    case 1:  ns = b.size / 2; break;
    case 2:  ns = b.size * 2 + 1; break;
    case 3:  ns = b.extent; break;
    default: ns = pick_size(); break;
    }
    if (ns > (64U << 20)) ns = 64U << 20;
    block_verify(&b, "realloc source");
    bs_remove(&live, id);
    if (ns == 0 && rng_below(&rng, 4) == 0) {
        void *q = realloc((void *)b.addr, 0);
        CHECK(q == NULL, "realloc(p, 0) returned %p", q);
        stat_ops[2]++;
        return;
    }
    if (ns == 0) ns = 1;
    void *q = rng_below(&rng, 3) ? realloc((void *)b.addr, ns) : reallocarray((void *)b.addr, 1, ns);
    REQUIRE(q != NULL, "realloc(%zu -> %zu) returned NULL", b.size, ns);
    size_t keep = b.size < ns ? b.size : ns;
    size_t bad = check_pattern(q, keep, b.seed);
    CHECK(bad == SIZE_MAX, "realloc(%zu -> %zu) of %s block lost data at %zu", b.size, ns, origin_names[b.origin], bad);
    model_add(&live, q, ns, malloc_align_for(ns), ORIGIN_REALLOC, rng_next(&rng));
    stat_ops[2]++;
}

static void do_failed_ops(void) {
    uint32_t id = bs_random(&live, &rng);
    if (!id) return;
    Block *b = bs_get(&live, id);
    errno = 0;
    void *q = realloc((void *)b->addr, (size_t)1 << 50);
    CHECK(q == NULL && errno == ENOMEM, "huge realloc must fail with ENOMEM");
    block_verify(b, "after failed realloc");
    CHECK(malloc(SIZE_MAX / 2) == NULL, "malloc(SIZE_MAX / 2) must fail");
    stat_ops[3]++;
}

int main(int argc, char **argv) {
    uint64_t seed = argc > 1 ? strtoull(argv[1], NULL, 0) : 1;
    long ops = argc > 2 ? atol(argv[2]) : env_long("FA_TEST_OPS", 200000);
    live_cap = (size_t)env_long("FA_TEST_LIVE_MB", 256) << 20;
    test_allow_8b = env_int("FA_ALLOW_8B", 0) == 1;
    rng = seed;
    bs_init(&live, 1U << 21);
    if (fa_test_class_slots) nclasses = fa_test_class_slots(classes, 256);
    long check_every = env_long("FA_TEST_CHECK_EVERY", 20000);

    uint64_t blocks = test_info().live_blocks;
    double t0 = now_sec();
    for (long i = 0; i < ops && !test_failures; i++) {
        uint64_t r = rng_below(&rng, 1000);
        // Phases make the live set grow and shrink like a save load and unload
        long phase = (i / 50000) % 4;
        int grow_bias = phase == 0 ? 120 : phase == 2 ? -120 : 0;
        if (live.live_bytes > live_cap) grow_bias = -400;
        if (r < (uint64_t)(450 + grow_bias)) do_alloc();
        else if (r < 850) do_free();
        else if (r < 995) do_realloc();
        else if (r < 997) do_failed_ops();
        else {
            uint32_t id = bs_random(&live, &rng);
            if (id) block_verify(bs_get(&live, id), "spot check");
        }
        if (check_every > 0 && (i + 1) % check_every == 0) {
            bs_verify_all(&live, "periodic verify");
            heap_check("periodic");
        }
    }
    bs_verify_all(&live, "final verify");
    heap_check("before final free");
    model_free_all(&live, "final free");
    heap_check("after final free");
    leak_check(blocks, 0);
    printf("random_single seed=%" PRIu64 " ops=%ld allocs=%lu frees=%lu reallocs=%lu time=%.1fs\n",
           seed, ops, stat_ops[0], stat_ops[1], stat_ops[2], now_sec() - t0);
    if (test_failures) fprintf(stderr, "reproduce with: random_single %" PRIu64 " %ld\n", seed, ops);
    return test_finish("random_single");
}
