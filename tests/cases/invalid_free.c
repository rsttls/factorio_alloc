// Invalid frees must abort instead of corrupting the heap.
// Each case runs in a forked child. Cases marked as known gaps document
// misuse the allocator does not detect today, they are reported but do not fail.
#include "common.h"

static void *volatile keep;

static void double_free_small(void) {
    void *p = malloc(100);
    free(p);
    free(p);
}

static void double_free_after_fill(void) {
    void *v[64];
    for (int i = 0; i < 64; i++) v[i] = malloc(48);
    free(v[10]);
    free(v[20]);
    free(v[10]);
}

static void double_free_large(void) {
    void *p = malloc(1 << 20);
    free(p);
    free(p);
}

static void double_free_aligned(void) {
    void *p = NULL;
    if (posix_memalign(&p, 4096, 100) != 0) _exit(3);
    free(p);
    free(p);
}

static void double_free_after_realloc(void) {
    void *p = malloc(64);
    void *q = realloc(p, 100000);
    keep = q;
    free(p);
}

static void free_interior_small(void) {
    char *p = (char *)malloc(256);
    free(p + 16);
}

static void free_interior_large(void) {
    char *p = (char *)malloc(1 << 20);
    free(p + 4096);
}

static void free_unallocated_pool_page(void) {
    char *p = (char *)malloc(64);
    keep = p;
    free(p + ((size_t)512 << 20));
}

static void realloc_after_free(void) {
    void *p = malloc(64);
    free(p);
    keep = realloc(p, 128);
}

// Both sizes fit into the block, so realloc could keep it without a look at the pointer
static void realloc_interior_small(void) {
    char *p = (char *)malloc(256);
    keep = realloc(p + 16, 200);
}

static void realloc_interior_large(void) {
    char *p = (char *)malloc(1 << 20);
    keep = realloc(p + 4096, 1000000);
}

// Alignments above 64 KiB come from the OS fallback
static void *os_block(void) {
    void *p = NULL;
    if (posix_memalign(&p, (size_t)128 << 10, 100) != 0) _exit(2);
    return p;
}

// A second live block keeps the table lookup going past the tombstone
static void double_free_os(void) {
    void *p = os_block();
    keep = os_block();
    free(p);
    free(p);
}

static void realloc_after_free_os(void) {
    void *p = os_block();
    free(p);
    keep = realloc(p, 128);
}

static void realloc_interior_os(void) {
    char *p = (char *)os_block();
    keep = realloc(p + 64, 128);
}

static void realloc_foreign_stack(void) {
    char buf[64];
    keep = realloc(buf, 128);
}

// The flush at thread exit would notice as well, but by then the block has two owners
static void *worker_double_free(void *arg) {
    (void)arg;
    void *p = malloc(100);
    free(p);
    free(p);
    _exit(9);
}

static void double_free_on_worker(void) {
    pthread_t t;
    if (pthread_create(&t, NULL, worker_double_free, NULL) != 0) _exit(2);
    pthread_join(t, NULL);
}

static void *worker_free_once(void *arg) {
    free(arg);
    return NULL;
}

static void double_free_two_workers(void) {
    void *p = malloc(100);
    pthread_t t;
    if (pthread_create(&t, NULL, worker_free_once, p) != 0) _exit(2);
    pthread_join(t, NULL);
    if (pthread_create(&t, NULL, worker_free_once, p) != 0) _exit(2);
    pthread_join(t, NULL);
}

static void *worker_free_and_exit(void *arg) {
    free(arg);
    _exit(9);
}

static void double_free_main_then_worker(void) {
    void *p = malloc(100);
    free(p);
    pthread_t t;
    if (pthread_create(&t, NULL, worker_free_and_exit, p) != 0) _exit(2);
    pthread_join(t, NULL);
}

static void free_interior_on_worker(void) {
    char *p = (char *)malloc(256);
    pthread_t t;
    if (pthread_create(&t, NULL, worker_free_and_exit, p + 16) != 0) _exit(2);
    pthread_join(t, NULL);
}

static void *cached_p;
static int stage;

static void *worker_cache_then_alloc(void *arg) {
    (void)arg;
    free(cached_p);
    __atomic_store_n(&stage, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&stage, __ATOMIC_ACQUIRE) != 2) usleep(100);
    keep = malloc(100);
    __atomic_store_n(&stage, 3, __ATOMIC_RELEASE);
    return NULL;
}

// Worker caches p in its WTLS magazine, main frees p again, both get p back
static void double_free_worker_then_main(void) {
    cached_p = malloc(100);
    pthread_t t;
    if (pthread_create(&t, NULL, worker_cache_then_alloc, NULL) != 0) _exit(2);
    while (__atomic_load_n(&stage, __ATOMIC_ACQUIRE) != 1) usleep(100);
    free(cached_p);
    void *m = malloc(100);
    __atomic_store_n(&stage, 2, __ATOMIC_RELEASE);
    pthread_join(t, NULL);
    if (m == keep) _exit(9);
}

// Must not block the next free of a fallback block
static void free_foreign_stack(void) {
    char buf[64];
    void *p = os_block();
    free(buf + 8);
    free(p);
}

typedef struct {
    const char *name;
    void (*fn)(void);
    int known_gap;
} Case;

static const Case cases[] = {
    { "double free of a small block",                 double_free_small,           0 },
    { "double free among live neighbours",            double_free_after_fill,      0 },
    { "double free of a large span",                  double_free_large,           0 },
    { "double free of an aligned block",              double_free_aligned,         0 },
    { "free of the old pointer after realloc",        double_free_after_realloc,   0 },
    { "free of an interior pointer in a slab",        free_interior_small,         0 },
    { "free of an interior pointer in a large span",  free_interior_large,         0 },
    { "free of a pool page never allocated",          free_unallocated_pool_page,  0 },
    { "realloc after free",                           realloc_after_free,          0 },
    { "realloc of an interior pointer in a slab",     realloc_interior_small,      0 },
    { "realloc of an interior pointer in a span",     realloc_interior_large,      0 },
    { "realloc of a stack pointer",                   realloc_foreign_stack,       0 },
    { "double free on one worker thread",             double_free_on_worker,       0 },
    { "double free from two worker threads",          double_free_two_workers,     0 },
    { "double free, main thread then worker",         double_free_main_then_worker, 0 },
    { "free of an interior pointer on a worker",      free_interior_on_worker,     0 },
    { "double free, worker cache then main thread",   double_free_worker_then_main, 1 },
    { "free of a stack pointer",                      free_foreign_stack,          1 },
    { "double free of an OS fallback block",          double_free_os,              1 },
    { "realloc after free of an OS fallback block",   realloc_after_free_os,       0 },
    { "realloc of an interior OS fallback pointer",   realloc_interior_os,         0 },
};

int main(void) {
    int gaps = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int r = run_in_child(cases[i].fn, 20);
        if (cases[i].known_gap) {
            CHECK(r != CHILD_TIMEOUT && r != CHILD_OTHER_SIGNAL, "%s: child %s", cases[i].name, child_result_name(r));
            if (r == CHILD_ABORTED) {
                printf("  detected now:   %s\n", cases[i].name);
            } else {
                printf("  known gap:      %s (child %s)\n", cases[i].name, child_result_name(r));
                gaps++;
            }
            continue;
        }
        CHECK(r == CHILD_ABORTED, "%s: expected abort, child %s", cases[i].name, child_result_name(r));
        if (r == CHILD_ABORTED) printf("  aborted as expected: %s\n", cases[i].name);
    }
    if (gaps) printf("  %d known gap(s) reported above\n", gaps);
    return test_finish("invalid_free");
}
