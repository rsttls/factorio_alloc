// Pool exhaustion. Run with a tiny pool (FA_TEST_POOL_MB=64 and FA_FORCE_INIT=1)
// so allocations spill into the OS fallback. Checks fallback blocks, growth of
// the fallback table past its initial 16384 entries, tombstone reuse, and
// realloc between pool and fallback blocks.
#include "model.h"

static BlockSet live;
static uint64_t rng = 7;

static void alloc_one(size_t n) {
    void *p = malloc(n);
    REQUIRE(p, "malloc(%zu) with the pool exhausted", n);
    model_add(&live, p, n, malloc_align_for(n), ORIGIN_MALLOC, rng_next(&rng));
}

static void free_random(void) {
    uint32_t id = bs_random(&live, &rng);
    if (!id) return;
    Block b = *bs_get(&live, id);
    block_verify(&b, "free");
    bs_remove(&live, id);
    free((void *)b.addr);
}

static void free_all(void) {
    while (live.len) free_random();
}

int main(void) {
    test_allow_8b = env_int("FA_ALLOW_8B", 0) == 1;
    bs_init(&live, 1U << 20);
    FaTestInfo info = test_info();
    if (has_test_hooks()) {
        printf("pool_exhaustion: pool %lu MiB\n", (unsigned long)(info.pool_size >> 20));
        if (info.pool_size > ((size_t)256 << 20)) {
            CHECK(env_int("FA_TEST_POOL_MB", 0) <= 0, "FA_TEST_POOL_MB did not limit the pool");
            printf("pool_exhaustion: pool is not limited, set FA_TEST_POOL_MB and FA_FORCE_INIT=1, skipping\n");
            return test_finish("pool_exhaustion");
        }
    }

    // Fill the pool with a mix, then keep going into the fallback
    size_t pool = has_test_hooks() ? info.pool_size : ((size_t)64 << 20);
    while (live.live_bytes < pool + pool / 2) {
        uint64_t r = rng_below(&rng, 100);
        alloc_one(r < 80 ? 16 + rng_below(&rng, 2000) : 32833 + rng_below(&rng, 500000));
    }
    info = test_info();
    if (has_test_hooks()) CHECK(info.os_count > 0, "expected blocks in the OS fallback after exhausting the pool");

    // Push the fallback table past 16384 live entries
    for (int i = 0; i < 40000; i++) alloc_one(64);
    info = test_info();
    if (has_test_hooks()) {
        printf("pool_exhaustion: %lu live fallback blocks\n", (unsigned long)info.os_count);
        CHECK(info.os_count > 16384, "fallback table did not grow, os_count %lu", (unsigned long)info.os_count);
    }
    bs_verify_all(&live, "exhausted");
    heap_check("exhausted");

    // Churn to create tombstones, then allocate again
    for (int round = 0; round < 5; round++) {
        for (int i = 0; i < 20000; i++) free_random();
        for (int i = 0; i < 20000; i++) alloc_one(1 + rng_below(&rng, 3000));
        heap_check("tombstone churn");
    }

    // realloc across pool and fallback blocks in both directions
    for (int i = 0; i < 2000; i++) {
        uint32_t id = bs_random(&live, &rng);
        Block b = *bs_get(&live, id);
        block_verify(&b, "realloc source");
        bs_remove(&live, id);
        size_t ns = rng_below(&rng, 2) ? b.size * 3 + 1 : 1 + b.size / 3;
        void *q = realloc((void *)b.addr, ns);
        REQUIRE(q, "realloc(%zu -> %zu)", b.size, ns);
        size_t keep = b.size < ns ? b.size : ns;
        CHECK(check_pattern(q, keep, b.seed) == SIZE_MAX, "realloc(%zu -> %zu) lost data", b.size, ns);
        model_add(&live, q, ns, malloc_align_for(ns), ORIGIN_REALLOC, rng_next(&rng));
    }
    bs_verify_all(&live, "after realloc churn");

    // These alignments use an arena until it runs out of pool pages.
    for (size_t al = 8192; al <= 32768; al *= 2) {
        int reached_fallback = 0;
        for (size_t i = 0; i <= pool / al; i++) {
            void *p = NULL;
            REQUIRE(posix_memalign(&p, al, 1000) == 0, "posix_memalign(%zu)", al);
            model_add(&live, p, 1000, al, ORIGIN_POSIX_MEMALIGN, rng_next(&rng));
            if (!has_test_hooks() || (uintptr_t)p - info.pool_base >= info.pool_size) {
                reached_fallback = 1;
                break;
            }
        }
        CHECK(reached_fallback, "did not exhaust the %zu-byte aligned arena", al);
    }

    // Large alignments always use the fallback
    for (int i = 0; i < 100; i++) {
        void *p = NULL;
        size_t al = (size_t)1 << (17 + rng_below(&rng, 4));
        REQUIRE(posix_memalign(&p, al, 1000) == 0, "posix_memalign(%zu)", al);
        model_add(&live, p, 1000, al, ORIGIN_POSIX_MEMALIGN, rng_next(&rng));
    }
    free_all();
    info = test_info();
    if (has_test_hooks()) CHECK(info.os_count == 0, "%lu fallback blocks still registered", (unsigned long)info.os_count);
    heap_check("all freed");
    return test_finish("pool_exhaustion");
}
