// The kernel refuses new mappings, for example at vm.max_map_count. A free has to work
// without them and a failed malloc must not lose memory of the pool.
#include "common.h"

#include <sys/syscall.h>

#define SLABS 100
#define SLAB 65536

static size_t refuse = SIZE_MAX; // the smallest mapping that fails

// The allocator calls this function too. Its metadata pool is refused from the start,
// so every piece of metadata needs a mapping of its own.
void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    if (len >= refuse || len == (size_t)130 << 20) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return (void *)syscall(SYS_mmap, addr, len, prot, flags, fd, off);
}

// Blocks with this alignment get an arena of their own, two of them fill a slab
static void *half_slab(void) {
    return aligned_alloc(SLAB / 2, SLAB / 2);
}

// Every slab of an arena gets its first free slot while the kernel refuses mappings
static void test_free(void) {
    static void *p[2 * SLABS];
    for (int i = 0; i < 2 * SLABS; i++) REQUIRE((p[i] = half_slab()), "aligned_alloc %d", i);
    unsigned long used = (unsigned long)test_info().pool_high_water;
    refuse = 1;
    for (int i = 0; i < 2 * SLABS; i += 2) free(p[i]);
    heap_check("free without new mappings");
    for (int i = 0; i < 2 * SLABS; i += 2) REQUIRE((p[i] = half_slab()), "a free slot is lost");
    refuse = SIZE_MAX;
    CHECK(test_info().pool_high_water == used, "free slots were not reused");
    for (int i = 0; i < 2 * SLABS; i++) free(p[i]);
    heap_check("all blocks freed");
}

// The first test left enough bitmaps for the slabs of another arena, only the list of
// the arena has to grow.
static int test_malloc(void) {
    static void *p[4 * SLABS];
    int n = 0, before;
    REQUIRE((p[n++] = aligned_alloc(SLAB / 4, SLAB / 4)), "aligned_alloc");
    refuse = 1;
    errno = 0;
    while (n < 4 * SLABS && (p[n] = aligned_alloc(SLAB / 4, SLAB / 4))) n++;
    CHECK(n == 4 * SLABS || errno == ENOMEM, "errno is %d without memory", errno);
    refuse = SIZE_MAX;
    heap_check("malloc without new mappings");
    for (before = n; n < 4 * SLABS; n++) REQUIRE((p[n] = aligned_alloc(SLAB / 4, SLAB / 4)), "malloc still fails");
    for (int i = 0; i < n; i++) free(p[i]);
    heap_check("all blocks freed again");
    return before;
}

// One call site, so that all blocks of a size share an arena
static __attribute__((noinline)) void *small(size_t size) {
    void *volatile p = malloc(size);
    return p;
}

// Small blocks need a new list or a new bitmap at different times
static void test_small(size_t size) {
    enum { COUNT = 200000 };
    static void *p[COUNT];
    int n = 0;
    unsigned long live = (unsigned long)test_info().pool_live_pages;
    REQUIRE((p[n++] = small(size)), "malloc");
    refuse = 1;
    while (n < COUNT && (p[n] = small(size))) n++;
    unsigned long used = (unsigned long)test_info().pool_live_pages;
    for (int i = 0; i < 100; i++) CHECK(!small(size), "malloc works again without memory");
    CHECK(test_info().pool_live_pages == used, "failed malloc of %zu bytes lost pages", size);
    heap_check("small blocks without new mappings");
    for (int i = 0; i < n; i++) free(p[i]);
    refuse = SIZE_MAX;
    heap_check("small blocks freed");
    // The common arena and the one of the call site keep an empty slab each
    CHECK(test_info().pool_live_pages <= live + 64, "pages of small blocks are lost");
    printf("map_failure: %d blocks of %zu bytes\n", n, size);
}

// The table of the blocks outside of the pool cannot grow for a while
static void test_table(void) {
    enum { COUNT = 20000, ALIGN = 128 << 10 };
    static void *p[COUNT];
    int n = 0;
    refuse = 256 << 10;
    CHECK(!aligned_alloc(ALIGN, 1) && errno == ENOMEM, "a block without a table");
    refuse = 1 << 20;
    errno = 0;
    while (n < COUNT && (p[n] = aligned_alloc(ALIGN, 1))) n++;
    CHECK(n < COUNT && errno == ENOMEM, "%d blocks, errno %d", n, errno);
    if (has_test_hooks()) CHECK((uint64_t)n == test_info().os_cap, "only %d blocks fit into the table", n);
    heap_check("full table");
    refuse = SIZE_MAX;
    for (; n < COUNT; n++) REQUIRE((p[n] = aligned_alloc(ALIGN, 1)), "the table does not grow later");
    for (int i = 0; i < n; i++) free(p[i]);
    heap_check("blocks outside of the pool freed");
}

int main(void) {
    if (!malloc_library()) {
        printf("map_failure: needs the allocator, skipping\n");
        return test_finish("map_failure");
    }
    free(half_slab());
    free(aligned_alloc(SLAB / 4, SLAB / 4));
    FaTestInfo before = test_info();
    CHECK(before.meta_bump == 0, "the metadata pool was not refused");
    test_free();
    int blocks = test_malloc();
    test_table();
    long left = (long)(test_info().pool_live_pages - before.pool_live_pages);
    CHECK(left <= 0, "%ld pages of empty slabs did not go back to the pool", left);
    test_small(16);
    test_small(6000);
    test_small(7000);
    printf("map_failure: %d blocks before the kernel refused\n", blocks);
    return test_finish("map_failure");
}
