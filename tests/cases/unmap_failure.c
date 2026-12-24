// munmap fails when a process is at vm.max_map_count. The memory of a freed block
// must still go back to the kernel and free must not change errno.
#include "common.h"
#include "fail_syscall.h"

#define BLOCK_SIZE ((size_t)64 << 20)

// Alignments above 64 KiB get their own mapping
static unsigned char *os_block(void) {
    void *p = NULL;
    REQUIRE(posix_memalign(&p, (size_t)128 << 10, BLOCK_SIZE) == 0, "posix_memalign");
    fill_pattern(p, BLOCK_SIZE, 9);
    return (unsigned char *)p;
}

static void check_released(const char *what, long before, size_t bytes) {
    long got = before - rss_kb();
    printf("unmap_failure: %s released %ld KiB\n", what, got);
    if (malloc_library()) CHECK(got > (long)(bytes >> 10) * 9 / 10, "%s released only %ld KiB", what, got);
}

int main(void) {
    unsigned char *freed = os_block(), *shrunk = os_block();
    if (!fail_syscall(__NR_munmap, -1)) {
        printf("unmap_failure: seccomp is not available, skipping\n");
        return test_finish("unmap_failure");
    }
    void *page = test_mmap(4096);
    REQUIRE(munmap(page, 4096) == -1 && errno == ENOMEM, "the filter does not work");

    long rss = rss_kb();
    errno = 5;
    free(freed);
    CHECK(errno == 5, "free changed errno to %d", errno);
    check_released("free", rss, BLOCK_SIZE);
    heap_check("after free");

    size_t keep = BLOCK_SIZE / 4;
    rss = rss_kb();
    errno = 5;
    unsigned char *q = (unsigned char *)realloc(shrunk, keep);
    REQUIRE(q, "realloc");
    CHECK(errno == 5, "realloc changed errno to %d", errno);
    check_released("realloc", rss, BLOCK_SIZE - keep);
    CHECK(check_pattern(q, keep, 9) == SIZE_MAX, "realloc lost data");
    memset(q, 1, malloc_usable_size(q));
    heap_check("after realloc");
    free(q);
    CHECK(errno == 5, "free changed errno to %d", errno);
    heap_check("end");
    return test_finish("unmap_failure");
}
