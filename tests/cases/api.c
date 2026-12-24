// API conformance of every exported allocation function
#include "model.h"

#include <dlfcn.h>

// Exported for old programs, newer headers do not declare it
extern void cfree(void *p) __attribute__((weak));

static BlockSet live;
static uint64_t seed_counter = 1;
static uint32_t classes[256];
static int nclasses;

static uint64_t next_seed(void) {
    return rng_next(&seed_counter);
}

static void load_classes(void) {
    if (fa_test_class_slots) {
        nclasses = fa_test_class_slots(classes, 256);
        return;
    }
    static const uint32_t fallback[] = {
        16, 32, 48, 64, 80, 96, 112, 128, 144, 160, 176, 192, 208, 224, 256, 320, 384, 448, 512,
        576, 640, 704, 768, 1024, 1088, 2048, 2112, 4096, 4160, 8192, 8256, 16384, 16448, 32768, 32832,
    };
    nclasses = (int)(sizeof(fallback) / sizeof(fallback[0]));
    memcpy(classes, fallback, sizeof(fallback));
}

static void free_all(void) {
    model_free_all(&live, "free_all");
}

// True when malloc comes from glibc itself, as in the baseline run
static int malloc_from_libc(void) {
    Dl_info info;
    return dladdr((void *)&malloc, &info) && info.dli_fname && strstr(info.dli_fname, "libc.so");
}

static void add_or_leak(void *p, size_t size, size_t align, uint32_t origin) {
    REQUIRE(p != NULL, "%s(%zu, align %zu) returned NULL", origin_names[origin], size, align);
    model_add(&live, p, size, align, origin, next_seed());
}

static void test_basics(void) {
    free(NULL);
    CHECK(malloc_usable_size(NULL) == 0, "usable size of NULL");
    void *a = malloc(0), *b = malloc(0);
    CHECK(a && b && a != b, "malloc(0) must give distinct non-NULL pointers: %p %p", a, b);
    add_or_leak(a, 0, malloc_align_for(0), ORIGIN_MALLOC);
    add_or_leak(b, 0, malloc_align_for(0), ORIGIN_MALLOC);
    void *c = calloc(0, 16), *d = calloc(16, 0);
    CHECK(c && d, "calloc with a zero count");
    add_or_leak(c, 0, malloc_align_for(0), ORIGIN_CALLOC);
    add_or_leak(d, 0, malloc_align_for(0), ORIGIN_CALLOC);
    free_all();
    for (int i = 0; i < 20 && cfree; i++) cfree(malloc(100));
    (void)malloc_trim(0);
    (void)mallopt(M_TRIM_THRESHOLD, 1 << 20);
}

// Every size up to 4 KiB, every class boundary, and a sweep up to the large span limit
static void test_size_sweep(void) {
    for (size_t n = 1; n <= 4096; n++) add_or_leak(malloc(n), n, malloc_align_for(n), ORIGIN_MALLOC);
    for (int c = 0; c < nclasses; c++) {
        for (long d = -2; d <= 2; d++) {
            long n = (long)classes[c] + d;
            if (n <= 0) continue;
            add_or_leak(malloc((size_t)n), (size_t)n, malloc_align_for((size_t)n), ORIGIN_MALLOC);
        }
    }
    bs_verify_all(&live, "size sweep small");
    heap_check("size sweep small");
    free_all();
    for (size_t n = 4097; n <= 33000; n += 37) add_or_leak(malloc(n), n, malloc_align_for(n), ORIGIN_MALLOC);
    static const size_t large[] = {
        32832, 32833, 32896, 65535, 65536, 65537, 65536 * 2 - 64, 65536 * 2, 100000, 131072,
        262144 + 1, 1 << 20, (1 << 20) + 1, 3 << 20, 10 << 20, 33 << 20,
    };
    for (size_t i = 0; i < sizeof(large) / sizeof(large[0]); i++) {
        add_or_leak(malloc(large[i]), large[i], malloc_align_for(large[i]), ORIGIN_MALLOC);
    }
    bs_verify_all(&live, "size sweep large");
    heap_check("size sweep large");
    free_all();
    heap_check("size sweep freed");
}

static void test_calloc_zeroing(void) {
    static const size_t sizes[] = {
        1, 8, 16, 24, 48, 100, 256, 1000, 4096, 8256, 20000, 32832, 32833, 65536, 200000, 1 << 20, 5 << 20,
    };
    for (int round = 0; round < 3; round++) {
        for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
            size_t n = sizes[i];
            // Dirty a slot of the same size first so calloc has to clear reused memory
            for (int k = 0; k < 4; k++) {
                unsigned char *p = (unsigned char *)malloc(n);
                REQUIRE(p, "malloc(%zu)", n);
                memset(p, 0xA5, malloc_usable_size(p));
                free(p);
                unsigned char *q = (unsigned char *)calloc(1, n);
                REQUIRE(q, "calloc(1, %zu)", n);
                CHECK(is_zero(q, n), "calloc(1, %zu) returned dirty memory (round %d)", n, round);
                unsigned char *r = (unsigned char *)calloc(n, 1);
                REQUIRE(r, "calloc(%zu, 1)", n);
                CHECK(is_zero(r, n), "calloc(%zu, 1) returned dirty memory", n);
                free(q);
                free(r);
            }
        }
    }
    errno = 0;
    CHECK(calloc(SIZE_MAX / 2, 3) == NULL && errno == ENOMEM, "calloc overflow must fail with ENOMEM");
    errno = 0;
    CHECK(calloc((size_t)1 << 33, (size_t)1 << 33) == NULL && errno == ENOMEM, "calloc 2^66 must fail");
    heap_check("calloc");
}

static const size_t realloc_sizes[] = {
    1, 7, 8, 15, 16, 17, 31, 48, 64, 100, 255, 256, 257, 500, 1023, 1024, 1025, 2000, 4096, 8256,
    8257, 16000, 32832, 32833, 40000, 65536, 65537, 200000, 1 << 20, 3 << 20,
};

static void test_realloc(void) {
    size_t ns = sizeof(realloc_sizes) / sizeof(realloc_sizes[0]);
    for (size_t i = 0; i < ns; i++) {
        for (size_t j = 0; j < ns; j++) {
            size_t a = realloc_sizes[i], b = realloc_sizes[j];
            uint64_t s = next_seed();
            void *p = malloc(a);
            REQUIRE(p, "malloc(%zu)", a);
            fill_pattern(p, a, s);
            size_t cap = malloc_usable_size(p);
            void *q = realloc(p, b);
            REQUIRE(q, "realloc(%zu -> %zu)", a, b);
            size_t keep = a < b ? a : b;
            CHECK(check_pattern(q, keep, s) == SIZE_MAX, "realloc(%zu -> %zu) lost data", a, b);
            CHECK(malloc_usable_size(q) >= b, "realloc(%zu -> %zu) usable %zu", a, b, malloc_usable_size(q));
            CHECK(((uintptr_t)q & (malloc_align_for(b) - 1)) == 0, "realloc result %p misaligned", q);
            if (b <= cap && b >= cap / 2) CHECK(q == p, "realloc(%zu -> %zu) within capacity %zu moved the block", a, b, cap);
            // With less than half in use the rest has to go back, glibc cannot split small blocks
            if (b < cap / 2 && cap >= 256) CHECK(malloc_usable_size(q) < cap, "realloc(%zu -> %zu) kept all %zu bytes", a, b, cap);
            add_or_leak(q, b, malloc_align_for(b), ORIGIN_REALLOC);
        }
        free_all();
    }

    void *p = realloc(NULL, 100);
    CHECK(p != NULL, "realloc(NULL, 100)");
    add_or_leak(p, 100, malloc_align_for(100), ORIGIN_REALLOC);
    free_all();

    p = malloc(100);
    CHECK(realloc(p, 0) == NULL, "realloc(p, 0) must free and return NULL");

    uint64_t s = next_seed();
    p = malloc(1000);
    fill_pattern(p, 1000, s);
    errno = 0;
    void *q = realloc(p, (size_t)1 << 50);
    CHECK(q == NULL && errno == ENOMEM, "realloc to 2^50 must fail with ENOMEM");
    CHECK(check_pattern(p, 1000, s) == SIZE_MAX, "failed realloc must keep the old block");
    errno = 0;
    q = reallocarray(p, SIZE_MAX / 2, 3);
    CHECK(q == NULL && errno == ENOMEM, "reallocarray overflow must fail with ENOMEM");
    CHECK(check_pattern(p, 1000, s) == SIZE_MAX, "failed reallocarray must keep the old block");
    q = reallocarray(p, 300, 7);
    REQUIRE(q, "reallocarray(300, 7)");
    CHECK(check_pattern(q, 1000, s) == SIZE_MAX, "reallocarray lost data");
    add_or_leak(q, 2100, malloc_align_for(2100), ORIGIN_REALLOCARRAY);
    q = reallocarray(NULL, 10, 10);
    add_or_leak(q, 100, malloc_align_for(100), ORIGIN_REALLOCARRAY);
    free_all();

    // Grow one block step by step through every class and into large spans
    s = next_seed();
    size_t cur = 1;
    p = malloc(cur);
    fill_pattern(p, cur, s);
    while (cur < (8U << 20)) {
        size_t next = cur + cur / 3 + 1;
        q = realloc(p, next);
        REQUIRE(q, "realloc grow to %zu", next);
        CHECK(check_pattern(q, cur, s) == SIZE_MAX, "grow to %zu lost data", next);
        fill_pattern(q, next, s);
        p = q;
        cur = next;
    }
    while (cur > 1) {
        size_t next = cur / 2;
        q = realloc(p, next);
        REQUIRE(q, "realloc shrink to %zu", next);
        CHECK(check_pattern(q, next, s) == SIZE_MAX, "shrink to %zu lost data", next);
        p = q;
        cur = next;
    }
    free(p);
    heap_check("realloc");
}

// Blocks that shrink a lot must not keep their memory for the rest of their life
static void test_realloc_shrink(void) {
    enum { N = 200, BIG = 1 << 20 };
    static unsigned char *v[N];
    static uint64_t seeds[N];
    FaTestInfo before = test_info();
    for (int i = 0; i < N; i++) {
        seeds[i] = next_seed();
        v[i] = (unsigned char *)malloc(BIG);
        REQUIRE(v[i], "malloc(%d)", BIG);
        fill_pattern(v[i], BIG, seeds[i]);
        // Every other block stays above the largest slab class and is cut in place
        size_t n = i & 1 ? 200000 : 104;
        unsigned char *q = (unsigned char *)realloc(v[i], n);
        REQUIRE(q, "shrink to %zu", n);
        if (i & 1) CHECK(q == v[i], "shrink to %zu moved the block", n);
        CHECK(check_pattern(q, n & ~(size_t)7, seeds[i]) == SIZE_MAX, "shrink to %zu lost data", n);
        v[i] = q;
    }
    FaTestInfo after = test_info();
    if (has_test_hooks()) {
        uint64_t pages = after.pool_live_pages - before.pool_live_pages;
        CHECK(pages <= N / 2 * 4 + 16, "%d shrunk blocks still hold %lu pages", N, (unsigned long)pages);
    }
    heap_check("shrunk");
    // The tails are free again, so new blocks land there and must not overlap
    for (int i = 0; i < N; i++) {
        add_or_leak(malloc(300000), 300000, malloc_align_for(300000), ORIGIN_MALLOC);
    }
    for (int i = 0; i < N; i++) {
        size_t n = i & 1 ? 200000 : 104;
        CHECK(check_pattern(v[i], n & ~(size_t)7, seeds[i]) == SIZE_MAX, "shrunk block %d was overwritten", i);
        free(v[i]);
    }
    free_all();

    // Aligned slots stay where they are
    for (size_t al = 128; al <= 32768; al *= 2) {
        void *p = NULL;
        REQUIRE(posix_memalign(&p, al, al) == 0, "posix_memalign(%zu)", al);
        void *q = realloc(p, 1);
        CHECK(q == p || malloc_from_libc(), "shrink of a %zu aligned block moved it", al);
        free(q);
    }

    // An OS mapping gives its tail back and keeps the address
    void *p = NULL;
    REQUIRE(posix_memalign(&p, 1 << 20, 8 << 20) == 0, "posix_memalign 1 MiB alignment");
    uint64_t s = next_seed();
    fill_pattern(p, 8 << 20, s);
    void *q = realloc(p, 1000000);
    REQUIRE(q, "shrink of an aligned mapping");
    CHECK(check_pattern(q, 1000000, s) == SIZE_MAX, "shrink of an aligned mapping lost data");
    if (!malloc_from_libc()) {
        CHECK(q == p, "shrink of an aligned mapping moved it");
        CHECK(malloc_usable_size(q) < 1000000 + 4096, "%zu bytes usable after the shrink", malloc_usable_size(q));
        CHECK(msync((char *)q + (4 << 20), 4096, MS_ASYNC) != 0 && errno == ENOMEM, "the tail is still mapped");
        fill_pattern(q, malloc_usable_size(q), s);
    }
    free(q);
    heap_check("realloc shrink");
}

static void test_alignment(void) {
    static const size_t aligns[] = {
        8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536, 131072, 1 << 20, 2 << 20,
    };
    static const size_t sizes[] = {
        0, 1, 8, 16, 17, 63, 64, 65, 100, 127, 128, 129, 1000, 4095, 4096, 4097, 32768, 32769, 65536, 200000,
    };
    for (size_t i = 0; i < sizeof(aligns) / sizeof(aligns[0]); i++) {
        for (size_t j = 0; j < sizeof(sizes) / sizeof(sizes[0]); j++) {
            size_t al = aligns[i], n = sizes[j];
            void *p = (void *)0x1;
            int saved = errno = 1234;
            int rc = posix_memalign(&p, al, n);
            CHECK(rc == 0, "posix_memalign(%zu, %zu) = %d", al, n, rc);
            CHECK(errno == saved, "posix_memalign changed errno");
            if (rc == 0) add_or_leak(p, n, al, ORIGIN_POSIX_MEMALIGN);
            add_or_leak(aligned_alloc(al, n), n, al, ORIGIN_ALIGNED_ALLOC);
            add_or_leak(memalign(al, n), n, al, ORIGIN_MEMALIGN);
        }
        bs_verify_all(&live, "alignment");
        free_all();
    }
    // memalign accepts any alignment and rounds it up to a power of two
    static const size_t odd_aligns[] = { 0, 1, 2, 3, 24, 48, 100, 1000, 3000, 5000 };
    for (size_t i = 0; i < sizeof(odd_aligns) / sizeof(odd_aligns[0]); i++) {
        size_t al = odd_aligns[i], want = 1;
        while (want < al) want <<= 1;
        add_or_leak(memalign(al, 100), 100, want, ORIGIN_MEMALIGN);
    }
    free_all();

    void *p = (void *)0x1;
    int rc;
    static const size_t bad_aligns[] = { 0, 1, 2, 4, 3, 24, 48, 100 };
    for (size_t i = 0; i < sizeof(bad_aligns) / sizeof(bad_aligns[0]); i++) {
        size_t al = bad_aligns[i];
        if (al >= sizeof(void *) && (al & (al - 1)) == 0) continue;
        errno = 77;
        rc = posix_memalign(&p, al, 16);
        CHECK(rc == EINVAL && p == (void *)0x1 && errno == 77, "posix_memalign(%zu) must be EINVAL and leave memptr", al);
    }
    // factorio_alloc rejects alignments above 1 GiB, glibc serves them or runs out of memory
    rc = posix_memalign(&p, (size_t)1 << 31, 16);
    CHECK(rc == EINVAL || rc == ENOMEM || rc == 0, "posix_memalign 2 GiB alignment = %d", rc);
    if (rc == 0) free(p);
    errno = 0;
    p = memalign(((size_t)1 << 30) + 1, 16);
    CHECK(p ? malloc_from_libc() : errno == ENOMEM, "memalign with 2 GiB alignment must fail with ENOMEM");
    free(p);
    errno = 0;
    // Pass invalid alignments at runtime to exercise the allocator's checks.
    volatile size_t invalid_align = 3;
    void *odd = aligned_alloc(invalid_align, 16);
    int odd_err = errno;
    // glibc before 2.38 accepts an alignment that is not a power of two
    CHECK(odd ? malloc_from_libc() : odd_err == EINVAL, "aligned_alloc(3) must fail with EINVAL");
    free(odd);
    errno = 0;
    invalid_align = 0;
    odd = aligned_alloc(invalid_align, 16);
    odd_err = errno;
    CHECK(odd ? malloc_from_libc() : odd_err == EINVAL, "aligned_alloc(0) must fail with EINVAL");
    free(odd);

    // 1 GiB alignment goes to the OS fallback, its usable size may be close to 1 GiB
    // so only the requested bytes are written
    rc = posix_memalign(&p, (size_t)1 << 30, 4096);
    CHECK(rc == 0, "posix_memalign 1 GiB alignment = %d", rc);
    if (rc == 0) {
        CHECK(((uintptr_t)p & (((size_t)1 << 30) - 1)) == 0, "1 GiB aligned block %p", p);
        CHECK(malloc_usable_size(p) >= 4096, "1 GiB aligned usable size");
        memset(p, 0x5A, 4096);
        free(p);
    }

    for (size_t n = 0; n < 20000; n += 997) {
        add_or_leak(valloc(n), n, 4096, ORIGIN_VALLOC);
        void *pv = pvalloc(n);
        size_t rounded = (n + 4095) & ~(size_t)4095;
        add_or_leak(pv, rounded, 4096, ORIGIN_PVALLOC);
    }
    free_all();
    errno = 0;
    CHECK(pvalloc(SIZE_MAX - 100) == NULL && errno == ENOMEM, "pvalloc overflow must fail with ENOMEM");
    heap_check("alignment");
}

static void test_huge_requests(void) {
    static const size_t huge[] = {
        SIZE_MAX, SIZE_MAX - 4096, (size_t)1 << 63, (size_t)1 << 47, ((size_t)1 << 46) + 1,
    };
    for (size_t i = 0; i < sizeof(huge) / sizeof(huge[0]); i++) {
        size_t n = huge[i];
        // Below 128 TiB a request may succeed when overcommit is unlimited
        int may_fit = n < ((size_t)1 << 47);
        errno = 0;
        void *p = malloc(n);
        CHECK(p ? may_fit : errno == ENOMEM, "malloc(%#zx) must fail with ENOMEM", n);
        free(p);
        errno = 0;
        p = calloc(1, n);
        CHECK(p ? may_fit : errno == ENOMEM, "calloc(1, %#zx) must fail with ENOMEM", n);
        free(p);
        p = NULL;
        errno = 77;
        int rc = posix_memalign(&p, 64, n);
        CHECK(rc == 0 ? may_fit : rc == ENOMEM, "posix_memalign(%#zx) must be ENOMEM, got %d", n, rc);
        CHECK(errno == 77 || malloc_from_libc(), "posix_memalign(%#zx) changed errno", n);
        if (rc == 0) free(p);
        p = aligned_alloc(4096, n);
        CHECK(!p || may_fit, "aligned_alloc(%#zx) must fail", n);
        free(p);
    }
}

// A million small objects, checked for overlap in one sorted pass, then freed in random order
static void test_bulk(void) {
    enum { N = 1000000 };
    uintptr_t *ptrs = (uintptr_t *)test_mmap(N * sizeof(uintptr_t));
    uintptr_t *sorted = (uintptr_t *)test_mmap(N * sizeof(uintptr_t));
    uint32_t *sizes = (uint32_t *)test_mmap(N * sizeof(uint32_t));
    uint64_t rng = 42;
    for (int i = 0; i < N; i++) {
        sizes[i] = 1 + (uint32_t)rng_below(&rng, 96);
        void *p = malloc(sizes[i]);
        REQUIRE(p, "bulk malloc %d", i);
        memset(p, (int)(i & 0xFF), sizes[i]);
        ptrs[i] = (uintptr_t)p;
    }
    memcpy(sorted, ptrs, N * sizeof(uintptr_t));
    qsort(sorted, N, sizeof(uintptr_t), cmp_uintptr);
    int overlaps = 0;
    for (int i = 1; i < N; i++) {
        if (sorted[i] < sorted[i - 1] + malloc_usable_size((void *)sorted[i - 1])) overlaps++;
    }
    CHECK(overlaps == 0, "%d overlapping blocks among %d small allocations", overlaps, N);
    int corrupt = 0;
    for (int i = 0; i < N; i++) {
        const unsigned char *b = (const unsigned char *)ptrs[i];
        for (uint32_t k = 0; k < sizes[i]; k++) {
            if (b[k] != (unsigned char)(i & 0xFF)) {
                corrupt++;
                break;
            }
        }
    }
    CHECK(corrupt == 0, "%d of %d small blocks corrupted", corrupt, N);
    heap_check("bulk allocated");
    for (int i = N - 1; i > 0; i--) {
        int j = (int)rng_below(&rng, (uint64_t)i + 1);
        uintptr_t t = ptrs[i];
        ptrs[i] = ptrs[j];
        ptrs[j] = t;
    }
    for (int i = 0; i < N; i++) free((void *)ptrs[i]);
    heap_check("bulk freed");
    munmap(ptrs, N * sizeof(uintptr_t));
    munmap(sorted, N * sizeof(uintptr_t));
    munmap(sizes, N * sizeof(uint32_t));
}

// Freed memory must be reusable, and usable size must stay consistent
static void test_reuse(void) {
    for (int round = 0; round < 50; round++) {
        for (int c = 0; c < nclasses; c++) {
            size_t n = classes[c];
            void *p = malloc(n);
            REQUIRE(p, "malloc(%zu)", n);
            CHECK(malloc_usable_size(p) >= n, "usable %zu below class %zu", malloc_usable_size(p), n);
            add_or_leak(p, n, malloc_align_for(n), ORIGIN_MALLOC);
        }
        if (round % 2) free_all();
    }
    free_all();
    FaTestInfo before = test_info();
    for (int i = 0; i < 2000; i++) {
        void *p = malloc(1 << 20);
        REQUIRE(p, "malloc(1 MiB)");
        memset(p, 1, 1 << 20);
        free(p);
    }
    FaTestInfo after = test_info();
    if (has_test_hooks()) {
        CHECK(after.pool_high_water <= before.pool_high_water + 64,
              "repeated 1 MiB malloc/free grew the pool from %lu to %lu pages",
              (unsigned long)before.pool_high_water, (unsigned long)after.pool_high_water);
    }
    heap_check("reuse");
}

int main(void) {
    test_allow_8b = env_int("FA_ALLOW_8B", 0) == 1;
    bs_init(&live, 1U << 20);
    load_classes();
    uint64_t blocks = test_info().live_blocks;
    test_basics();
    test_size_sweep();
    test_calloc_zeroing();
    test_realloc();
    test_realloc_shrink();
    test_alignment();
    test_huge_requests();
    test_bulk();
    test_reuse();
    free_all();
    heap_check("end");
    leak_check(blocks, 4); // output buffers
    return test_finish("api");
}
