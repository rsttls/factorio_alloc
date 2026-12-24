// The pool reserves up to 128 GiB of addresses. Only the part in use may be writable,
// a core dump contains all writable memory and strict overcommit charges for it.
#include "common.h"

#include <sys/resource.h>

#define MIB ((size_t)1 << 20)
#define BLOCKS 10
#define BLOCK_MIB 300

// Private writable memory of this process
static long writable_mib(void) {
    char buf[4096];
    int fd = open("/proc/self/status", O_RDONLY);
    REQUIRE(fd >= 0, "cannot read /proc/self/status");
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    buf[n > 0 ? n : 0] = '\0';
    const char *p = strstr(buf, "VmData:");
    REQUIRE(p != NULL, "no VmData line");
    return atol(p + 7) >> 10;
}

// Touches one page every 32 MiB and the last byte
static void mark(char *p, size_t size, int id) {
    for (size_t off = 0; off < size; off += 32 * MIB) p[off] = (char)(id + (int)(off >> 25));
    p[size - 1] = (char)~id;
}

static int marked(const char *p, size_t size, int id) {
    for (size_t off = 0; off < size; off += 32 * MIB) {
        if (p[off] != (char)(id + (int)(off >> 25))) return 0;
    }
    return p[size - 1] == (char)~id;
}

// The kernel refuses more writable memory for a while
static void refused_memory(void) {
    struct rlimit old, tight;
    getrlimit(RLIMIT_DATA, &old);
    tight = old;
    tight.rlim_cur = (rlim_t)(writable_mib() + 1) * MIB; // the kernel ignores a limit of 0
    static char *got[200];
    int n = 0;
    REQUIRE(setrlimit(RLIMIT_DATA, &tight) == 0, "setrlimit failed");
    while (n < 200) {
        errno = 0;
        got[n] = (char *)malloc(64 * MIB);
        if (!got[n]) break;
        mark(got[n], 64 * MIB, n);
        n++;
    }
    int err = errno;
    CHECK(n < 200, "malloc went past RLIMIT_DATA");
    CHECK(err == ENOMEM, "errno is %d without memory", err);
    REQUIRE(setrlimit(RLIMIT_DATA, &old) == 0, "setrlimit failed");
    for (int i = n; i < n + 40 && i < 200; i++) {
        got[i] = (char *)malloc(64 * MIB);
        REQUIRE(got[i] != NULL, "malloc still fails after the limit is gone");
        mark(got[i], 64 * MIB, i);
    }
    for (int i = 0; i < 200 && got[i]; i++) {
        CHECK(marked(got[i], 64 * MIB, i), "block %d corrupted", i);
        free(got[i]);
    }
    printf("reserve: %d blocks of 64 MiB before the kernel refused\n", n);
}

int main(void) {
    char *p[BLOCKS];
    long start = writable_mib();
    CHECK(start < 2500, "%ld MiB are writable at startup", start);
    // Blocks lie across the 1 GiB slices
    for (int i = 0; i < BLOCKS; i++) {
        p[i] = (char *)(i & 1 ? malloc(BLOCK_MIB * MIB) : calloc(BLOCK_MIB, MIB));
        REQUIRE(p[i] != NULL, "block %d of %d MiB failed", i, BLOCK_MIB);
        if (!(i & 1)) {
            for (size_t off = 0; off < BLOCK_MIB * MIB; off += 32 * MIB) CHECK(p[i][off] == 0, "calloc is not zeroed");
        }
        mark(p[i], BLOCK_MIB * MIB, i);
    }
    long full = writable_mib();
    CHECK(full - start < BLOCKS * BLOCK_MIB + 1100, "%ld MiB are writable for %d MiB of blocks", full - start, BLOCKS * BLOCK_MIB);
    for (int i = 0; i < BLOCKS; i++) {
        CHECK(marked(p[i], BLOCK_MIB * MIB, i), "block %d corrupted", i);
        free(p[i]);
    }
    printf("reserve: %ld MiB writable at startup, %ld MiB with %d MiB of blocks\n", start, full, BLOCKS * BLOCK_MIB);
    refused_memory();
    heap_check("reserve end");
    return test_finish("reserve");
}
