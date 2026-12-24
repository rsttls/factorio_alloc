// The 1 GiB page for the pool is missing or does not work. The mmap below plays the
// kernel, no real page is used. Run with FA_POOL_GB=2 and one of these in HUGE_SLICE
//   unset  Every huge page is refused. A refused MAP_FIXED call leaves a hole in the
//          pool and another thread can map into it, so the allocator has to ask first.
//   lost   The first question is answered with yes, but the huge page and the old
//          mapping are refused after that. Fallback blocks then land in the hole.
//   empty  The huge page is mapped, but every access raises SIGBUS. A cgroup with a
//          limit of zero 1 GiB pages does that.
//   fork   The huge page works, but a child reads zeros there. Linux 6.17 can do that.
//   works  The huge page works, also in a child.
// With FA_POOL_GB=-1 the allocator must not ask for a huge page at all.
#include "model.h"

#include <sys/syscall.h>

static int asked, holes, empty;
static char *hole;
static void *answer; // the mapping that the question for a huge page left behind

static int slice_is(const char *name) {
    const char *v = getenv("HUGE_SLICE");
    return v ? !strcmp(v, name) : !*name;
}

static void *map(void *addr, size_t len, int prot, int flags, int fd) {
    return (void *)syscall(SYS_mmap, addr, len, prot, flags, fd, 0);
}

static void *map_huge(void *addr, size_t len, int prot, int flags) {
    if (!(flags & MAP_FIXED)) {
        asked++;
        if (!slice_is("")) return answer = map(addr, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1);
    } else if (slice_is("empty")) {
        int file = (int)syscall(SYS_memfd_create, "empty", 0);
        void *p = map(addr, len, prot, MAP_PRIVATE | MAP_FIXED, file);
        close(file);
        empty++;
        return p;
    } else if (slice_is("fork") || slice_is("works")) {
        char *p = (char *)map(addr, len, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1);
        if (p != MAP_FAILED) *(volatile char *)p = 0;
        if (p != MAP_FAILED && slice_is("fork")) madvise(p, len, MADV_WIPEONFORK);
        return p;
    } else {
        holes++;
        syscall(SYS_munmap, addr, len);
        if (slice_is("lost")) hole = (char *)addr;
    }
    errno = ENOMEM;
    return MAP_FAILED;
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    if (flags & MAP_HUGETLB) return map_huge(addr, len, prot, flags);
    if (hole && addr == hole) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    // Every free range of addresses is fine for the kernel, the hole as well
    if (hole && !addr && len >= (size_t)64 << 20) addr = hole;
    return (void *)syscall(SYS_mmap, addr, len, prot, flags, fd, off);
}

int munmap(void *addr, size_t len) {
    if (addr == answer) answer = NULL;
    return (int)syscall(SYS_munmap, addr, len);
}

static void large_blocks(void) {
    const size_t size = (size_t)700 << 20;
    char *p[3];
    if (slice_is("works") && malloc_library()) {
        CHECK(asked == (env_int("FA_LAZY", 1) ? 1 : 2), "asked for %d huge pages before they were needed", asked);
    }
    // The second block lies in both slices that want a huge page and must not touch the first
    for (int i = 0; i < 3; i++) {
        p[i] = (char *)malloc(size);
        REQUIRE(p[i] != NULL, "block %d failed", i);
        for (size_t off = 0; off < size; off += (size_t)50 << 20) p[i][off] = (char)(i + 1);
    }
    if (malloc_library()) {
        int want = env_int("FA_POOL_GB", 0) <= 0 ? 0 : slice_is("works") ? 2 : 1;
        CHECK(asked == want, "asked for a huge page %d times", asked);
        CHECK(answer == NULL, "the huge page of the question stays mapped");
        CHECK(holes == 0, "%d refused calls left a hole in the pool", holes);
        CHECK(empty == slice_is("empty"), "%d empty slices were mapped", empty);
    }
    for (int i = 0; i < 3; i++) {
        for (size_t off = 0; off < size; off += (size_t)50 << 20) CHECK(p[i][off] == (char)(i + 1), "block %d corrupted", i);
        free(p[i]);
    }
    CHECK(test_info().quarantined_slices == 0, "a slice was lost");
}

static void lost(void) {
    const size_t size = (size_t)300 << 20;
    void *first = malloc(100);
    REQUIRE(first != NULL, "malloc failed");
    // Alignments above 64 KiB get their own mapping
    char *p = (char *)aligned_alloc((size_t)1 << 17, size);
    REQUIRE(p != NULL, "aligned_alloc failed");
    if (malloc_library()) {
        CHECK(holes == 1 && (size_t)(p - hole) < (size_t)1 << 30, "block %p is not in the hole at %p", (void *)p, (void *)hole);
    }
    CHECK(malloc_usable_size(p) >= size, "usable size %zu", malloc_usable_size(p));
    p[0] = 1;
    p[size / 4 - 1] = 2;
    p = (char *)realloc(p, size / 4);
    REQUIRE(p && p[0] == 1 && p[size / 4 - 1] == 2, "contents lost by the shrink");
    p = (char *)realloc(p, size);
    REQUIRE(p && p[0] == 1 && p[size / 4 - 1] == 2, "contents lost by the growth");
    free(p);
    free(first);
    if (has_test_hooks()) CHECK(test_info().quarantined_slices == 1, "the slice is still in use");
}

static void *wait_for_stop(void *stop) {
    while (!__atomic_load_n((int *)stop, __ATOMIC_ACQUIRE)) usleep(1000);
    return NULL;
}

// The child has to end before it works with zeros, a save would be broken then
static void fork_with_slice(void) {
    static int stop;
    pthread_t th;
    char *p = (char *)malloc(100);
    REQUIRE(p != NULL, "malloc failed");
    strcpy(p, "kept");
    for (int threads = 1; threads <= 2; threads++) {
        if (threads == 2) REQUIRE(pthread_create(&th, NULL, wait_for_stop, &stop) == 0, "pthread_create");
        int st = 0;
        pid_t pid = fork();
        if (pid == 0) _exit(strcmp(p, "kept") ? 2 : 0);
        while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        CHECK(pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == (malloc_library() && slice_is("fork")),
              "child of %d threads ended with status 0x%x", threads, st);
    }
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    pthread_join(th, NULL);
    CHECK(strcmp(p, "kept") == 0, "the parent lost its memory");
    free(p);
}

int main(void) {
    if (slice_is("fork") || slice_is("works")) fork_with_slice();
    if (slice_is("lost")) lost();
    else if (!slice_is("fork")) large_blocks();
    heap_check("huge_refused end");
    return test_finish("huge_refused");
}
