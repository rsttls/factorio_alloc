// malloc_trim returns the free part of the pool to the kernel. Live blocks next to
// it, blocks allocated later and threads that allocate meanwhile must not notice.
#include "model.h"

#define WORKERS 4

static BlockSet live;
static int stop_workers;

static size_t mixed_size(uint64_t *rng) {
    uint64_t r = rng_below(rng, 100);
    if (r < 60) return 1 + rng_below(rng, 4096);
    if (r < 80) return 4096 + rng_below(rng, 60000);
    return 65536 + rng_below(rng, 6 << 20);
}

static void add(size_t n, uint64_t *rng) {
    void *p = malloc(n);
    REQUIRE(p, "malloc(%zu)", n);
    model_add(&live, p, n, malloc_align_for(n), ORIGIN_MALLOC, rng_next(rng));
}

static void test_rss(void) {
    enum { N = 64, SIZE = 4 << 20 };
    static void *v[N];
    long start = rss_kb();
    for (int i = 0; i < N; i++) {
        v[i] = malloc(SIZE);
        REQUIRE(v[i], "malloc(%d)", SIZE);
        memset(v[i], 1, SIZE);
    }
    long full = rss_kb();
    for (int i = 0; i < N; i++) free(v[i]);
    errno = 5;
    int rc = malloc_trim(0);
    CHECK(errno == 5, "malloc_trim changed errno to %d", errno);
    long after = rss_kb();
    printf("trim: rss %ld KiB before, %ld with 256 MiB in use, %ld after malloc_trim\n", start, full, after);
    if (malloc_library()) {
        CHECK(rc == 1, "malloc_trim returned %d", rc);
        CHECK(full - after > 200 << 10, "malloc_trim released only %ld KiB", full - after);
    }
}

static void test_neighbours(void) {
    uint64_t rng = 11;
    for (int round = 0; round < 6; round++) {
        for (int i = 0; i < 400; i++) add(mixed_size(&rng), &rng);
        for (int i = 0; i < 300; i++) {
            uint32_t id = bs_random(&live, &rng);
            Block b = *bs_get(&live, id);
            block_verify(&b, "free");
            bs_remove(&live, id);
            free((void *)b.addr);
        }
        malloc_trim(0);
        bs_verify_all(&live, "after malloc_trim");
        heap_check("after malloc_trim");
        for (int i = 0; i < 100; i++) {
            size_t n = mixed_size(&rng);
            unsigned char *p = (unsigned char *)calloc(1, n);
            REQUIRE(p, "calloc(%zu)", n);
            CHECK(is_zero(p, n), "calloc(%zu) after malloc_trim is not zero", n);
            free(p);
        }
    }
    model_free_all(&live, "end");
}

static void *worker(void *arg) {
    uint64_t rng = (uint64_t)(uintptr_t)arg * 1000;
    enum { SLOTS = 48 };
    struct { unsigned char *p; size_t n; uint64_t seed; } s[SLOTS];
    memset(s, 0, sizeof(s));
    while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
        int i = (int)rng_below(&rng, SLOTS);
        if (s[i].p) {
            CHECK(check_pattern(s[i].p, s[i].n, s[i].seed) == SIZE_MAX, "block of %zu bytes lost data", s[i].n);
            free(s[i].p);
            s[i].p = NULL;
            continue;
        }
        s[i].n = mixed_size(&rng);
        s[i].seed = rng_next(&rng);
        s[i].p = (unsigned char *)malloc(s[i].n);
        REQUIRE(s[i].p, "malloc(%zu)", s[i].n);
        fill_pattern(s[i].p, s[i].n, s[i].seed);
    }
    for (int i = 0; i < SLOTS; i++) free(s[i].p);
    return NULL;
}

static void test_threads(double seconds) {
    pthread_t th[WORKERS];
    for (int t = 0; t < WORKERS; t++) {
        REQUIRE(pthread_create(&th[t], NULL, worker, (void *)(uintptr_t)(t + 1)) == 0, "pthread_create");
    }
    int trims = 0;
    for (double t0 = now_sec(); now_sec() - t0 < seconds; trims++) malloc_trim(0);
    __atomic_store_n(&stop_workers, 1, __ATOMIC_RELEASE);
    for (int t = 0; t < WORKERS; t++) pthread_join(th[t], NULL);
    printf("trim: %d trims next to %d threads\n", trims, WORKERS);
    heap_check("after threads");
}

int main(int argc, char **argv) {
    bs_init(&live, 1U << 16);
    test_rss();
    test_neighbours();
    test_threads(argc > 1 ? atof(argv[1]) : 2.0);
    malloc_trim(0);
    heap_check("end");
    return test_finish("trim");
}
