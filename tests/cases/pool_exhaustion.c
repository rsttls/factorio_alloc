// Pool exhaustion. Run with a tiny pool (FA_TEST_POOL_MB=64 and FA_FORCE_INIT=1)
// so allocations spill into the OS fallback. Checks fallback blocks, growth of
// the fallback table past its initial 16384 entries, tombstone reuse, and
// realloc between pool and fallback blocks.
#include "model.h"

#include <sys/resource.h>

static BlockSet live;
static uint64_t rng = 7;
static volatile uintptr_t resize_sink;

#define POOL_BLOCK 20000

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

// One call site for every request. The store keeps it from looking like a malloc wrapper.
__attribute__((noinline))
static void *resize(void *p, size_t n) {
    void *q = realloc(p, n);
    resize_sink = (uintptr_t)q;
    return q;
}

// RLIMIT_AS also stops the stack from growing, so its pages are touched before
__attribute__((noinline))
static void grow_stack(void) {
    volatile char pages[128 << 10];
    for (size_t i = 0; i < sizeof(pages); i += 1024) pages[i] = 1;
}

// With no memory left a shrink has to keep the old block, callers do not expect it to fail
static void test_shrink_without_memory(unsigned char *old) {
    enum { SMALL = 16 };
    fill_pattern(old, POOL_BLOCK, 77);
    grow_stack();
    struct rlimit saved, none;
    REQUIRE(getrlimit(RLIMIT_AS, &saved) == 0, "getrlimit");
    none = saved;
    none.rlim_cur = 1 << 20;
    REQUIRE(setrlimit(RLIMIT_AS, &none) == 0, "setrlimit");
    void **list = NULL, **p;
    while ((p = (void **)resize(NULL, SMALL))) {
        *p = (void *)list;
        list = p;
    }
    CHECK(errno == ENOMEM, "malloc without memory left errno %d", errno);
    errno = 5;
    unsigned char *q = (unsigned char *)resize(old, SMALL);
    int err = errno;
    setrlimit(RLIMIT_AS, &saved);
    CHECK(q == old && err == 5, "shrink without memory returned %p for %p, errno %d", (void *)q, (void *)old, err);
    CHECK(check_pattern(old, POOL_BLOCK, 77) == SIZE_MAX, "failed shrink changed the block");
    free(q ? q : old);
    while (list) {
        void **next = (void **)*list;
        free(list);
        list = next;
    }
    heap_check("shrink without memory");
}

// Blocks that come and go leave tombstones until the fallback table is rebuilt.
// Alignments above 64 KiB always use the fallback, the memory stays untouched.
static void test_table_rebuild(void) {
    enum { SLOTS = 4000, OPS = 60000, MAX_OPS = 1000000 };
    static void *p[SLOTS];
    REQUIRE(posix_memalign(&p[0], (size_t)128 << 10, 1) == 0, "posix_memalign failed");
    long mapped = statm_kb(0);
    FaTestInfo first = test_info(), last = first;
    int rebuilds = 0;
    for (int i = 0; i < OPS || (has_test_hooks() && rebuilds < 3 && i < MAX_OPS); i++) {
        uint64_t k = rng_below(&rng, SLOTS);
        if (p[k]) {
            free(p[k]);
            p[k] = NULL;
        } else {
            int rc = posix_memalign(&p[k], (size_t)128 << 10, 1 + rng_below(&rng, 4 << 20));
            REQUIRE(rc == 0, "posix_memalign returned %d", rc);
        }
        if (i % 1000 == 0) heap_check("fallback blocks come and go");
        FaTestInfo now = test_info();
        rebuilds += now.os_used < last.os_used;
        last = now;
    }
    for (int k = 0; k < SLOTS; k++) free(p[k]);
    heap_check("fallback blocks freed");
    mapped = statm_kb(0) - mapped;
    CHECK(mapped < 256 || !malloc_library(), "the fallback table grew by %ld KiB", mapped);
    if (has_test_hooks()) {
        CHECK(rebuilds >= 3 && last.os_cap == first.os_cap, "%d rebuilds, %lu entries", rebuilds, (unsigned long)last.os_cap);
        CHECK(test_info().os_count == 0, "%lu fallback blocks left", (unsigned long)test_info().os_count);
    }
}

// With only single pages left the slabs of a busy call site have to become that small
static void test_fragmented_pool(const FaTestInfo *info) {
    enum { PAGE = 65536 };
    size_t pages = info->pool_size / PAGE, n = 0;
    void **span = (void **)test_mmap((pages + 1) * sizeof(void *));
    for (; n <= pages; n++) {
        span[n] = malloc(PAGE - 64);
        REQUIRE(span[n], "malloc(%d)", PAGE - 64);
        if ((uintptr_t)span[n] - info->pool_base >= info->pool_size) break;
    }
    for (size_t i = 0; i <= n; i += 2) free(span[i]);
    uint64_t os_count = test_info().os_count;
    size_t count = n / 4 * 100;
    void **small = (void **)test_mmap(count * sizeof(void *));
    for (size_t i = 0; i < count; i++) {
        small[i] = malloc(500);
        REQUIRE(small[i], "malloc(500)");
    }
    CHECK(test_info().os_count == os_count, "small blocks came from the OS while the pool had room");
    for (size_t i = 0; i < count; i++) free(small[i]);
    for (size_t i = 1; i <= n; i += 2) free(span[i]);
    munmap(small, count * sizeof(void *));
    munmap(span, (pages + 1) * sizeof(void *));
    heap_check("fragmented pool");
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

    test_table_rebuild();
    if (has_test_hooks()) test_fragmented_pool(&info);
    unsigned char *pool_block = (unsigned char *)malloc(POOL_BLOCK);
    REQUIRE(pool_block, "malloc(%d)", POOL_BLOCK);

    // Fill the pool with a mix, then keep going into the fallback
    size_t pool = has_test_hooks() ? info.pool_size : ((size_t)64 << 20);
    while (live.live_bytes < pool + pool / 2) {
        uint64_t r = rng_below(&rng, 100);
        alloc_one(r < 80 ? 16 + rng_below(&rng, 2000) : 32833 + rng_below(&rng, 500000));
    }
    info = test_info();
    if (has_test_hooks()) {
        CHECK(info.os_count > 0, "expected blocks in the OS fallback after exhausting the pool");
        CHECK((size_t)info.pool_live_pages << 16 > pool / 10 * 9, "only %lu pages of the pool are used", (unsigned long)info.pool_live_pages);
    }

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

    if (has_test_hooks()) test_shrink_without_memory(pool_block);
    else free(pool_block);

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
