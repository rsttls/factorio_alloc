// 1 GiB HugeTLB backing. Run as hugepage with one of these modes
//   real        FA_POOL_GB=1, the pool front must be a real 1 GiB page and
//               allocations must spill past it into THP memory
//   lazy0       FA_POOL_GB=1 FA_LAZY=0, the page is mapped at startup
//   fork        FA_POOL_GB=1, a child sees the whole page or ends at once
//   fail        FA_POOL_GB=2 FA_TEST_FAIL_HUGE=1, simulated HugeTLB failure
//   quarantine  FA_POOL_GB=2 FA_TEST_FAIL_HUGE=2, simulated failure of the
//               THP restore, slice 0 must be fenced off
//   quarantine_span  same, but the first block covers slices 0 and 1
// Uses at most one 1 GiB page, children never write to it.
#include "model.h"

static BlockSet live;
static uint64_t rng = 3;

// Number of 1 GiB pages that back this process right now.
// The kernel can list a private page as shared.
static int smaps_1g_pages(void) {
    FILE *f = fopen("/proc/self/smaps", "r");
    if (!f) return 0;
    char line[512];
    int is_1g = 0;
    long kb = 0, total_kb = 0;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "KernelPageSize: %ld kB", &kb) == 1) is_1g = kb == 1L << 20;
        if (is_1g && (sscanf(line, "Private_Hugetlb: %ld kB", &kb) == 1 ||
                      sscanf(line, "Shared_Hugetlb: %ld kB", &kb) == 1)) {
            total_kb += kb;
        }
    }
    fclose(f);
    return (int)(total_kb >> 20);
}

static void workload(size_t target_bytes) {
    while (live.live_bytes < target_bytes) {
        uint64_t r = rng_below(&rng, 100);
        size_t n = r < 60 ? 16 + rng_below(&rng, 4000) : r < 90 ? 32833 + rng_below(&rng, 300000) : (1U << 20) + rng_below(&rng, 4U << 20);
        void *p = malloc(n);
        REQUIRE(p, "malloc(%zu)", n);
        model_add(&live, p, n, 16, ORIGIN_MALLOC, rng_next(&rng));
    }
    bs_verify_all(&live, "workload");
    heap_check("workload");
}

static void free_all(void) {
    model_free_all(&live, "free");
}

// malloc_trim must leave live blocks, the 1 GiB page and a quarantined slice alone
static void trim_most(void) {
    while (live.len > 200) {
        Block b = *bs_get(&live, bs_random(&live, &rng));
        bs_remove(&live, bs_find(&live, b.addr));
        free((void *)b.addr);
    }
    int pages = smaps_1g_pages();
    malloc_trim(0);
    CHECK(smaps_1g_pages() == pages, "malloc_trim left %d of %d huge pages", smaps_1g_pages(), pages);
    bs_verify_all(&live, "after malloc_trim");
    heap_check("after malloc_trim");
    workload((size_t)300 << 20);
}

// Linux 6.17 to 7.3.4 can lose the page in the child because of a value that freed
// file pages leave behind in new page tables. The child must not work with zeros.
static void fork_children(void) {
    int ended = 0;
    workload((size_t)50 << 20);
    for (int i = 0; i < 100; i++) {
        static char buf[1 << 20];
        FILE *f = tmpfile();
        REQUIRE(f, "tmpfile: %s", strerror(errno));
        for (int k = 0; k < 16; k++) REQUIRE(fwrite(buf, sizeof(buf), 1, f) == 1, "fwrite: %s", strerror(errno));
        fclose(f);
        pid_t pid = fork();
        if (pid == 0) {
            test_failures = 0;
            bs_verify_all(&live, "child");
            _exit(test_failures ? 2 : 0);
        }
        int st = 0;
        while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        CHECK(pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) != 2, "fork %d, status 0x%x", i, st);
        ended += st != 0;
    }
    printf("hugepage: the kernel lost the page in %d of 100 children\n", ended);
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "real";
    bs_init(&live, 1U << 20);
    if (!has_test_hooks()) {
        printf("hugepage: needs an FA_TESTING build, skipping\n");
        return test_finish("hugepage");
    }
    // Read before the first allocation, so lazy0 proves the page was mapped at startup
    FaTestInfo early = test_info();
    int big_span = !strcmp(mode, "quarantine_span");
    size_t first_size = big_span ? (size_t)1536 << 20 : 100;
    void *first = malloc(first_size);
    REQUIRE(first, "malloc(%zu)", first_size);
    FaTestInfo info = test_info();
    uintptr_t base = (uintptr_t)info.pool_base;

    if (!strcmp(mode, "real") || !strcmp(mode, "lazy0")) {
        CHECK(info.pool_is_1gb == 1, "pool is not backed by a 1 GiB page");
        CHECK(info.pool_huge_bytes == ((uint64_t)1 << 30), "huge bytes %lu", (unsigned long)info.pool_huge_bytes);
        CHECK(smaps_1g_pages() == 1, "%d huge pages in /proc/self/smaps", smaps_1g_pages());
        CHECK((uintptr_t)first - base < ((uintptr_t)1 << 30), "first block outside the 1 GiB slice");
        if (!strcmp(mode, "lazy0")) {
            CHECK(early.pool_huge_bytes == ((uint64_t)1 << 30), "FA_LAZY=0 mapped %lu huge bytes before the first malloc",
                  (unsigned long)early.pool_huge_bytes);
        } else {
            CHECK(early.pool_huge_bytes == 0, "FA_LAZY=1 mapped %lu huge bytes before the first malloc",
                  (unsigned long)early.pool_huge_bytes);
        }
        // About 1.1 GiB live spills past the huge page into THP memory
        workload((size_t)1100 << 20);
        info = test_info();
        CHECK(info.pool_high_water > (1U << 14), "pool never grew past the 1 GiB slice (high water %lu pages)",
              (unsigned long)info.pool_high_water);
        CHECK(info.pool_huge_bytes == ((uint64_t)1 << 30), "more than one huge page was mapped");
    } else if (!strcmp(mode, "fork")) {
        CHECK(info.pool_is_1gb == 1, "pool is not backed by a 1 GiB page");
        fork_children();
    } else if (!strcmp(mode, "fail")) {
        CHECK(info.pool_is_1gb == 0, "simulated failure still reports a 1 GiB pool");
        CHECK(info.quarantined_slices == 0, "nothing should be quarantined");
        workload((size_t)300 << 20);
        info = test_info();
        CHECK(info.pool_live_pages > 0, "workload never used the pool");
    } else if (!strcmp(mode, "quarantine") || big_span) {
        CHECK(info.pool_is_1gb == 0, "simulated failure still reports a 1 GiB pool");
        CHECK(info.quarantined_slices == 1, "expected slice 0 quarantined, got %lu", (unsigned long)info.quarantined_slices);
        CHECK((uintptr_t)first - base >= ((uintptr_t)1 << 30), "block %p placed in the quarantined slice", first);
        if (big_span) {
            // The failed span has to return the pages of slice 1, so the next one starts there
            heap_check("after the failed span");
            free(first);
            first = malloc(first_size);
            CHECK(((uintptr_t)first - base) >> 30 == 1, "block %p does not start in slice 1 of pool %#lx",
                  first, (unsigned long)base);
        }
        workload((size_t)300 << 20);
        for (uint32_t i = 0; i < live.len; i++) {
            uintptr_t a = bs_get(&live, live.dense[i])->addr;
            if (a - base < ((uintptr_t)1 << 30)) {
                CHECK(0, "block %#lx placed in the quarantined slice", (unsigned long)a);
                break;
            }
        }
        // Slice 0 ends at page 16384, so the pool must have served the workload above it
        info = test_info();
        CHECK(info.pool_live_pages > 0 && info.pool_high_water > (1U << 14),
              "workload never used the pool past slice 0 (live %lu pages, high water %lu)",
              (unsigned long)info.pool_live_pages, (unsigned long)info.pool_high_water);
    } else {
        fprintf(stderr, "unknown mode %s\n", mode);
        return 2;
    }
    trim_most();
    free(first);
    free_all();
    heap_check("end");
    return test_finish("hugepage");
}
