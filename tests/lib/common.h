// Shared test helpers
// fa_test_* hooks exist only in fa_testing.c, so they are weak and their
// checks are skipped against a release build
#ifndef FA_TESTS_COMMON_H
#define FA_TESTS_COMMON_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <malloc.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define FA_TEST_HOOK __attribute__((weak))
#include "fa_test_api.h"

// Worker threads fail checks concurrently, so it is only touched atomically
static int test_failures;

#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            if (__atomic_add_fetch(&test_failures, 1, __ATOMIC_RELAXED) <= 30) { \
                fprintf(stderr, "FAIL %s:%d: %s | ", __FILE__, __LINE__, #cond); \
                fprintf(stderr, __VA_ARGS__);                                   \
                fputc('\n', stderr);                                            \
            }                                                                   \
        }                                                                       \
    } while (0)

// Evaluates cond exactly once, so it may contain the allocation itself
#define REQUIRE(cond, ...)                                                      \
    do {                                                                        \
        if (!(cond)) {                                                          \
            __atomic_add_fetch(&test_failures, 1, __ATOMIC_RELAXED);            \
            fprintf(stderr, "FAIL %s:%d: %s | ", __FILE__, __LINE__, #cond);     \
            fprintf(stderr, __VA_ARGS__);                                       \
            fprintf(stderr, "\naborting test after fatal check\n");             \
            fflush(stdout);                                                     \
            _exit(1);                                                           \
        }                                                                       \
    } while (0)

// FA_ALLOW_8B=1 puts requests up to 8 B into 8 B slots, larger ones stay 16 B aligned
static int test_allow_8b;

static inline size_t malloc_align_for(size_t size) {
    return size <= 8 && test_allow_8b ? 8 : 16;
}

static inline int has_test_hooks(void) {
    return fa_test_check_heap != NULL;
}

static inline void heap_check(const char *where) {
    if (!fa_test_check_heap) return;
    int errs = fa_test_check_heap();
    CHECK(errs == 0, "heap invariants broken at %s (%d errors)", where, errs);
}

static inline FaTestInfo test_info(void) {
    FaTestInfo info;
    memset(&info, 0, sizeof(info));
    if (fa_test_info) fa_test_info(&info);
    return info;
}

// Fails when more than the allowed number of blocks is left since the first value
static inline void leak_check(uint64_t before, long allowed) {
    long leaked = (long)(test_info().live_blocks - before);
    CHECK(leaked <= allowed, "%ld blocks leaked", leaked);
}

// Path of the preloaded allocator, NULL when malloc comes from libc
static inline const char *malloc_library(void) {
    Dl_info info;
    if (!dladdr((void *)(uintptr_t)&malloc, &info) || !info.dli_fname) return NULL;
    return strstr(info.dli_fname, "libc.so") ? NULL : info.dli_fname;
}

static inline int env_int(const char *name, int def) {
    const char *v = getenv(name);
    return (v && *v) ? atoi(v) : def;
}

static inline long env_long(const char *name, long def) {
    const char *v = getenv(name);
    return (v && *v) ? atol(v) : def;
}

// splitmix64
static inline uint64_t rng_next(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static inline uint64_t rng_below(uint64_t *s, uint64_t n) {
    return n ? rng_next(s) % n : 0;
}

static inline uint64_t pattern_word(uint64_t seed, size_t word_index) {
    return (seed ^ ((uint64_t)word_index * 0x9E3779B97F4A7C15ULL)) | 1ULL;
}

static inline void fill_pattern(void *p, size_t n, uint64_t seed) {
    unsigned char *b = (unsigned char *)p;
    size_t words = n / 8;
    for (size_t i = 0; i < words; i++) {
        uint64_t v = pattern_word(seed, i);
        memcpy(b + i * 8, &v, 8);
    }
    uint64_t tail = pattern_word(seed, words);
    memcpy(b + words * 8, &tail, n - words * 8);
}

// Returns the offset of the first wrong byte, or SIZE_MAX when the block is intact
static inline size_t check_pattern(const void *p, size_t n, uint64_t seed) {
    const unsigned char *b = (const unsigned char *)p;
    size_t words = n / 8;
    for (size_t i = 0; i < words; i++) {
        uint64_t v;
        memcpy(&v, b + i * 8, 8);
        if (v != pattern_word(seed, i)) {
            uint64_t want = pattern_word(seed, i);
            for (size_t k = 0; k < 8; k++) {
                if (((const unsigned char *)&v)[k] != ((const unsigned char *)&want)[k]) return i * 8 + k;
            }
        }
    }
    uint64_t tail = pattern_word(seed, words);
    for (size_t k = 0; k < n - words * 8; k++) {
        if (b[words * 8 + k] != ((const unsigned char *)&tail)[k]) return words * 8 + k;
    }
    return SIZE_MAX;
}

static inline int cmp_uintptr(const void *a, const void *b) {
    uintptr_t x = *(const uintptr_t *)a, y = *(const uintptr_t *)b;
    return x < y ? -1 : x > y;
}

static inline int is_zero(const void *p, size_t n) {
    const unsigned char *b = (const unsigned char *)p;
    for (size_t i = 0; i < n; i++) {
        if (b[i]) return 0;
    }
    return 1;
}

// Test bookkeeping lives in mmap memory so allocator bugs cannot corrupt it
static inline void *test_mmap(size_t bytes) {
    void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
        perror("test mmap");
        exit(2);
    }
    return p;
}

#ifndef MADV_COLLAPSE
#define MADV_COLLAPSE 25
#endif

// True when the kernel gives anonymous memory a 2 MiB page on request
static inline int thp_collapse_works(void) {
    const uintptr_t huge = (uintptr_t)2 << 20;
    void *map = test_mmap(2 * huge);
    void *p = (void *)(((uintptr_t)map + huge - 1) & ~(huge - 1));
    memset(p, 1, huge);
    int ok = madvise(p, huge, MADV_COLLAPSE) == 0;
    munmap(map, 2 * huge);
    return ok;
}

// The kernel can be short of free 2 MiB pages for a moment
static inline size_t remap_with_retry(uintptr_t start, uintptr_t end, int prot) {
    size_t n = 0;
    for (int i = 0; i < 20 && n == 0; i++) n = fa_test_remap_2m(start, end, prot);
    return n;
}

// Address space or resident memory of this process
static inline long statm_kb(int resident) {
    char buf[256];
    int fd = open("/proc/self/statm", O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    long pages[2];
    if (sscanf(buf, "%ld %ld", &pages[0], &pages[1]) != 2) return -1;
    return pages[resident] * (sysconf(_SC_PAGESIZE) / 1024);
}

static inline long rss_kb(void) {
    return statm_kb(1);
}

static inline double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

enum { CHILD_EXITED_OK, CHILD_EXITED_FAIL, CHILD_ABORTED, CHILD_OTHER_SIGNAL, CHILD_TIMEOUT };

// Runs fn in a forked child without core dumps and reports how it ended
static inline int run_in_child(void (*fn)(void), int timeout_sec) {
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        exit(2);
    }
    if (pid == 0) {
        prctl(PR_SET_DUMPABLE, 0);
        alarm((unsigned)timeout_sec);
        test_failures = 0;
        fn();
        _exit(test_failures ? 1 : 0);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(st)) return WEXITSTATUS(st) == 0 ? CHILD_EXITED_OK : CHILD_EXITED_FAIL;
    if (WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT) return CHILD_ABORTED;
    if (WIFSIGNALED(st) && WTERMSIG(st) == SIGALRM) return CHILD_TIMEOUT;
    return CHILD_OTHER_SIGNAL;
}

static inline const char *child_result_name(int r) {
    switch (r) {
    case CHILD_EXITED_OK:    return "exited normally";
    case CHILD_EXITED_FAIL:  return "exited with failure";
    case CHILD_ABORTED:      return "aborted";
    case CHILD_OTHER_SIGNAL: return "killed by another signal";
    case CHILD_TIMEOUT:      return "timed out";
    }
    return "unknown";
}

static inline int test_finish(const char *name) {
    if (!has_test_hooks()) fprintf(stderr, "%s: note, allocator built without FA_TESTING, invariant checks skipped\n", name);
    if (test_failures) {
        fprintf(stderr, "%s: %d check(s) failed\n", name, test_failures);
        return 1;
    }
    printf("%s: ok\n", name);
    return 0;
}

#endif
