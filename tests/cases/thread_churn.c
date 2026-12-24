// Thread churn. Many short lived threads must not leak allocator metadata,
// frees from TLS destructors after the WTLS flush must work, and blocks freed
// by threads that exit must return to their slabs.
#include "common.h"

#define HANDOFF 4096

static uintptr_t handoff[HANDOFF];
static pthread_key_t late_key;

static void *short_worker(void *arg) {
    uint64_t rng = (uint64_t)(uintptr_t)arg;
    int n = 1 + (int)rng_below(&rng, 40);
    void *v[40];
    for (int i = 0; i < n; i++) {
        size_t size = 1 + rng_below(&rng, 4000);
        v[i] = malloc(size);
        REQUIRE(v[i], "malloc(%zu) on a short lived thread", size);
        memset(v[i], 0x11, size < 8 ? size : 8);
    }
    for (int i = 0; i < n; i++) {
        // Keep some blocks for another thread, free the rest here
        if (rng_below(&rng, 4) == 0) {
            uintptr_t old = __atomic_exchange_n(&handoff[rng_below(&rng, HANDOFF)], (uintptr_t)v[i], __ATOMIC_ACQ_REL);
            free((void *)old);
        } else {
            free(v[i]);
        }
    }
    return NULL;
}

static pthread_barrier_t together;

static void *parallel_worker(void *arg) {
    short_worker(arg);
    pthread_barrier_wait(&together);
    return NULL;
}

static void late_destructor(void *p) {
    // Runs after the allocator's own key destructor flushed this thread's cache
    free(p);
    void *q = malloc(200);
    free(q);
}

static void *worker_with_late_free(void *arg) {
    (void)arg;
    void *a = malloc(64);
    free(malloc(64));
    pthread_setspecific(late_key, a);
    return NULL;
}

// A worker thread gets the block back that it freed last, once its call site has an arena.
// The compiler could split the loop into two call sites, volatile prevents that.
static void *reuse_worker(void *arg) {
    (void)arg;
    void *last = NULL, *kept = NULL;
    for (volatile int i = 0; i < 200; i++) {
        void *p = malloc(100);
        CHECK(p == last || i < 100 || i == 101, "malloc returned %p after free of %p", p, last);
        if (i == 100) kept = p; // an empty slab would start with the same slot again
        else free(p);
        last = p;
    }
    free(kept);
    return NULL;
}

static int thread_count(void) {
    char buf[4096];
    int fd = open("/proc/self/status", O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    const char *t = strstr(buf, "\nThreads:");
    return t ? atoi(t + 9) : -1;
}

static void *detached_worker(void *arg) {
    int *done = (int *)arg;
    for (int i = 0; i < 100; i++) free(malloc(32 + (size_t)i));
    __atomic_add_fetch(done, 1, __ATOMIC_RELEASE);
    return NULL;
}

int main(int argc, char **argv) {
    int threads = argc > 1 ? atoi(argv[1]) : env_int("FA_TEST_CHURN", 20000);

    // A joined worker can still appear in /proc briefly after pthread_join.
    // Take the baseline before creating any workers.
    int threads_before = thread_count();
    REQUIRE(threads_before > 0, "cannot read the thread count from /proc/self/status");

    pthread_t reuse;
    REQUIRE(pthread_create(&reuse, NULL, reuse_worker, NULL) == 0, "pthread_create");
    pthread_join(reuse, NULL);

    // Warm up, then measure growth over many sequential threads
    for (int i = 0; i < 200; i++) {
        pthread_t t;
        REQUIRE(pthread_create(&t, NULL, short_worker, (void *)(uintptr_t)(i + 1)) == 0, "pthread_create");
        pthread_join(t, NULL);
    }
    long rss_before = rss_kb();
    FaTestInfo before = test_info();
    double t0 = now_sec();
    for (int i = 0; i < threads; i++) {
        pthread_t t;
        REQUIRE(pthread_create(&t, NULL, short_worker, (void *)(uintptr_t)(i + 1000)) == 0, "pthread_create");
        pthread_join(t, NULL);
    }
    long rss_after = rss_kb();
    FaTestInfo after = test_info();
    REQUIRE(rss_before >= 0 && rss_after >= 0, "cannot read RSS from /proc/self/statm");
    printf("thread_churn %d sequential threads: rss %+ld KiB, meta %+ld KiB, %.1fs\n", threads,
           rss_after - rss_before, (long)(after.meta_bump - before.meta_bump) / 1024, now_sec() - t0);
    CHECK(rss_after - rss_before < 64 * 1024, "RSS grew by %ld KiB over %d threads", rss_after - rss_before, threads);
    if (has_test_hooks()) {
        CHECK(after.meta_bump - before.meta_bump < (4U << 20), "allocator metadata grew by %lu bytes over %d threads",
              (unsigned long)(after.meta_bump - before.meta_bump), threads);
    }

    // Threads that ran at the same time all give their cache back
    pthread_barrier_init(&together, NULL, 64);
    for (int round = 0; round < 50; round++) {
        pthread_t th[64];
        for (int t = 0; t < 64; t++) {
            REQUIRE(pthread_create(&th[t], NULL, parallel_worker, (void *)(uintptr_t)(round * 64 + t + 7)) == 0,
                    "pthread_create");
        }
        for (int t = 0; t < 64; t++) pthread_join(th[t], NULL);
        if (round == 0) before = test_info();
    }
    after = test_info();
    if (has_test_hooks()) {
        CHECK(after.meta_bump - before.meta_bump < (1U << 20), "allocator metadata grew by %lu bytes over parallel threads",
              (unsigned long)(after.meta_bump - before.meta_bump));
    }

    // Created after the allocator is warm, so a lazily created allocator key still runs first
    REQUIRE(pthread_key_create(&late_key, late_destructor) == 0, "pthread_key_create");
    FaTestInfo late_before = test_info();
    for (int i = 0; i < 500; i++) {
        pthread_t t;
        REQUIRE(pthread_create(&t, NULL, worker_with_late_free, NULL) == 0, "pthread_create");
        pthread_join(t, NULL);
    }
    FaTestInfo late_after = test_info();
    printf("thread_churn 500 threads freeing in a TLS destructor: meta %+ld KiB\n",
           (long)(late_after.meta_bump - late_before.meta_bump) / 1024);
    if (has_test_hooks()) {
        CHECK(late_after.meta_bump - late_before.meta_bump < (1U << 20),
              "allocator metadata grew by %lu bytes over 500 threads freeing in a TLS destructor",
              (unsigned long)(late_after.meta_bump - late_before.meta_bump));
    }

    int done = 0;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    for (int i = 0; i < 500; i++) {
        pthread_t t;
        int tries = 0;
        while (pthread_create(&t, &attr, detached_worker, &done) != 0) {
            REQUIRE(++tries < 5000, "pthread_create of a detached worker kept failing");
            usleep(1000);
        }
    }
    pthread_attr_destroy(&attr);
    for (int ms = 0; ms < 20000 && __atomic_load_n(&done, __ATOMIC_ACQUIRE) < 500; ms++) usleep(1000);
    CHECK(__atomic_load_n(&done, __ATOMIC_ACQUIRE) == 500, "detached workers did not finish");
    // A finished worker still flushes its cache in TLS destructors, so wait until the threads are gone
    int remaining = thread_count();
    for (int ms = 0; ms < 20000 && remaining > threads_before; ms++) {
        usleep(1000);
        remaining = thread_count();
    }
    REQUIRE(remaining > 0, "cannot read the final thread count from /proc/self/status");
    CHECK(remaining == threads_before, "thread count after detached workers was %d, expected %d",
          remaining, threads_before);

    for (int i = 0; i < HANDOFF; i++) free((void *)handoff[i]);
    heap_check("after churn");
    return test_finish("thread_churn");
}
