// Core feature tests using weak typed hooks from common.h
#include "common.h"

// True when the mapping of p asks the kernel for huge pages
static int wants_huge_pages(const void *p) {
    char line[512];
    int inside = 0, wants = 0;
    FILE *f = fopen("/proc/self/smaps", "r");
    REQUIRE(f, "cannot read /proc/self/smaps");
    while (fgets(line, sizeof(line), f)) {
        uintptr_t lo, hi;
        if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR " ", &lo, &hi) == 2) inside = (uintptr_t)p >= lo && (uintptr_t)p < hi;
        if (inside && strncmp(line, "VmFlags:", 8) == 0) wants = strstr(line, " hg") != NULL;
    }
    fclose(f);
    return wants;
}

// Slabs of a busy call site grow up to 2 MiB
static void test_slab_growth(size_t size, int smallest) {
    enum { COUNT = 20000 };
    static void *p[COUNT];
    unsigned long live = (unsigned long)test_info().pool_live_pages;
    int largest = 0, first = 0;
    for (int i = 0; i < COUNT; i++) {
        p[i] = malloc(size);
        REQUIRE(p[i], "malloc %d", i);
        int pages = fa_test_slab_pages(p[i]);
        if (i == 0) first = pages;
        if (pages > largest) largest = pages;
    }
    CHECK(first == smallest && largest == 32, "slabs for %zu bytes have %d to %d pages", size, first, largest);
    for (int i = 0; i < COUNT; i++) free(p[i]);
    // Only the first slab stays, it belongs to the arena that all call sites share
    unsigned long left = (unsigned long)test_info().pool_live_pages - live;
    CHECK(left <= (unsigned long)smallest, "%lu pages stay after all blocks were freed", left);
}

// The list of slabs with free slots grows past 64 KiB here and then comes from mmap.
// It has to move once more after 32768 slabs.
static void test_many_slabs(void) {
    enum { COUNT = 70000, SIZE = 32768 };
    static void *p[COUNT];
    unsigned long live = (unsigned long)test_info().pool_live_pages;
    for (int i = 0; i < COUNT; i++) {
        p[i] = aligned_alloc(SIZE, SIZE);
        REQUIRE(p[i], "aligned_alloc %d", i);
    }
    unsigned long used = (unsigned long)test_info().pool_high_water;
    for (int i = 0; i < COUNT; i += 2) free(p[i]);
    heap_check("half of the blocks freed");
    for (int i = 0; i < COUNT; i += 2) {
        p[i] = aligned_alloc(SIZE, SIZE);
        REQUIRE(p[i], "aligned_alloc %d", i);
    }
    CHECK(test_info().pool_high_water == used, "free slots were not reused");
    for (int i = 0; i < COUNT; i++) free(p[i]);
    // One empty slab stays with the arena
    unsigned long left = (unsigned long)test_info().pool_live_pages - live;
    CHECK(left <= 1, "%lu pages of empty slabs did not go back to the pool", left);
}

// Every round the first free page is the next one, so new slabs start on pages that never
// held one. The metadata may only grow with the number of slabs that exist together.
static void test_moving_slabs(void) {
    enum { ROUNDS = 2000, COUNT = 5000 };
    static void *span[ROUNDS], *p[COUNT];
    unsigned long meta = 0;
    for (int r = 0; r < ROUNDS; r++) {
        span[r] = malloc(65000);
        REQUIRE(span[r], "malloc %d", r);
        for (int i = 0; i < COUNT; i++) p[i] = malloc(16);
        for (int i = 0; i < COUNT; i++) free(p[i]);
        if (r == 100) meta = (unsigned long)test_info().meta_bump;
    }
    meta = (unsigned long)test_info().meta_bump - meta;
    CHECK(meta < 65536, "the metadata grew by %lu KiB", meta >> 10);
    for (int r = 0; r < ROUNDS; r++) free(span[r]);
}

// Requests with a small alignment use the normal slabs
static void test_small_alignments(void) {
    for (size_t align = 32; align <= 64; align *= 2) {
        for (size_t size = 1; size <= 32768; size = size * 3 + 1) {
            void *p = aligned_alloc(align, size);
            CHECK(fa_test_arena_of(p) >= 0, "aligned_alloc(%zu, %zu) is not in an arena", align, size);
            free(p);
        }
    }
}

int main(void) {
    if (!has_test_hooks()) {
        printf("features: needs an FA_TESTING build, skipping\n");
        return test_finish("features");
    }

    // Thunk delta hardening checks
    CHECK(fa_test_cb_decode_thunk(NULL) == 0, "NULL thunk returns 0");
    const uint8_t th_ok[] = { 0x48, 0x81, 0xef, 0x00, 0x02, 0x00, 0x00, 0xe9, 0x00, 0x00, 0x00, 0x00 };
    CHECK(fa_test_cb_decode_thunk(th_ok) == -512, "sub rdi 512 + jmp");
    const uint8_t th_endbr[] = { 0xf3, 0x0f, 0x1e, 0xfa, 0x48, 0x83, 0xef, 0x10, 0xe9, 0x00, 0x00, 0x00, 0x00 };
    CHECK(fa_test_cb_decode_thunk(th_endbr) == -16, "endbr64 + sub rdi 16 + jmp");
    const uint8_t th_nojmp[] = { 0x48, 0x83, 0xef, 0x10, 0xc3 };
    CHECK(fa_test_cb_decode_thunk(th_nojmp) == 0, "non jmp thunk rejected");
    const uint8_t th_intmin[] = { 0x48, 0x81, 0xef, 0x00, 0x00, 0x00, 0x80, 0xe9, 0x00, 0x00, 0x00, 0x00 };
    CHECK(fa_test_cb_decode_thunk(th_intmin) == 0, "INT32_MIN thunk rejected");

    // Multi worker cb_vt_cache collision stress
    CHECK(fa_test_cb_vt_stress() == 0, "cb_vt_cache multi worker stress");

    // Anonymous 2 MiB remap preserves all bytes, only a kernel without huge pages refuses it
    void *mem = mmap(NULL, 4UL << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(mem != MAP_FAILED, "mmap 4 MiB");
    uintptr_t s = ((uintptr_t)mem + (2UL << 20) - 1UL) & ~((2UL << 20) - 1UL);
    memset((void *)s, 0x42, 2UL << 20);
    size_t remapped = remap_with_retry(s, s + (2UL << 20), PROT_READ | PROT_WRITE);
    CHECK(remapped == (2UL << 20) || (remapped == 0 && !thp_collapse_works()), "remap_range_2m return %zu", remapped);
    int intact = 1;
    const uint8_t *bp = (const uint8_t *)s;
    for (size_t off = 0; off < (2UL << 20); off += 4096) {
        if (bp[off] != 0x42 || bp[off + 4095] != 0x42) {
            intact = 0;
            break;
        }
    }
    CHECK(intact, "remap_range_2m preserves full 2 MiB");
    munmap(mem, 4UL << 20);

    void *block = malloc(100);
    CHECK(wants_huge_pages(block) || !thp_collapse_works(), "the pool does not ask for huge pages");
    free(block);
    test_slab_growth(500, 1);
    test_slab_growth(2000, 4);
    test_many_slabs();
    test_moving_slabs();
    test_small_alignments();
    heap_check("end");
    return test_finish("features");
}
