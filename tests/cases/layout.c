// Caller unwrapper, huge text, and environment inheritance tests.
#include "common.h"

static void test_unwrap(void) {
    uintptr_t xs = 0, xe = 0;
    int xcnt = fa_test_exe_segments(&xs, &xe);
    CHECK(xcnt >= 1 && xs < xe, "exe executable segment discovered");
    int local_var = 0;

    // Unwrap readable window bounds
    CHECK(fa_test_unwrap_check(0) == 0, "pc 0 unreadable");
    CHECK(fa_test_unwrap_check((uintptr_t)&local_var) == 0, "stack pc unreadable");
    CHECK(fa_test_unwrap_check(xs + 2) == 0, "too close to segment start");
    CHECK(fa_test_unwrap_check(xe - 10) == 0, "too close to segment end");
    if (xe - xs > 128) {
        CHECK(fa_test_unwrap_check(xs + 16) == 1, "interior exe_x pc readable");
    }

    // Pattern A call rel32 + test rax rax + je rel8 + add 8 rsp + ret gives delta 2
    uint8_t pat_a[96];
    memset(pat_a, 0x90, sizeof(pat_a));
    size_t pc_off = 16;
    pat_a[pc_off - 5] = 0xe8;
    const uint8_t a_seq[] = { 0x48, 0x85, 0xc0, 0x74, 0x10, 0x48, 0x83, 0xc4, 0x08, 0xc3 };
    memcpy(pat_a + pc_off, a_seq, sizeof(a_seq));
    CHECK(fa_test_unwrap_decode_buf(pat_a, sizeof(pat_a), pc_off) == 2, "unwrap pattern A je rel8");

    // Pattern B indirect call ff 15 + add 24 rsp + ret gives delta 4
    uint8_t pat_b[96];
    memset(pat_b, 0x90, sizeof(pat_b));
    pat_b[pc_off - 6] = 0xff;
    pat_b[pc_off - 5] = 0x15;
    const uint8_t b_seq[] = { 0x48, 0x83, 0xc4, 0x18, 0xc3 };
    memcpy(pat_b + pc_off, b_seq, sizeof(b_seq));
    CHECK(fa_test_unwrap_decode_buf(pat_b, sizeof(pat_b), pc_off) == 4, "unwrap pattern B add 24 rsp");

    // Pattern C call rel32 + pop rbx + ret gives delta 2
    uint8_t pat_c[96];
    memset(pat_c, 0x90, sizeof(pat_c));
    pat_c[pc_off - 5] = 0xe8;
    const uint8_t c_seq[] = { 0x5b, 0xc3 };
    memcpy(pat_c + pc_off, c_seq, sizeof(c_seq));
    CHECK(fa_test_unwrap_decode_buf(pat_c, sizeof(pat_c), pc_off) == 2, "unwrap pattern C pop rbx");

    // Reject pop rax (0x58) and pop rsp (0x5c) and missing call before pc
    pat_c[pc_off] = 0x58;
    CHECK(fa_test_unwrap_decode_buf(pat_c, sizeof(pat_c), pc_off) == 0, "reject pop rax");
    pat_c[pc_off] = 0x5c;
    CHECK(fa_test_unwrap_decode_buf(pat_c, sizeof(pat_c), pc_off) == 0, "reject pop rsp");
    pat_c[pc_off] = 0x5b;
    pat_c[pc_off - 5] = 0x90;
    CHECK(fa_test_unwrap_decode_buf(pat_c, sizeof(pat_c), pc_off) == 0, "reject missing call before pc");

    // Reject odd qword count (not 16B aligned frame)
    uint8_t pat_odd[96];
    memset(pat_odd, 0x90, sizeof(pat_odd));
    pat_odd[pc_off - 5] = 0xe8;
    const uint8_t odd_seq[] = { 0x5b, 0x5d, 0xc3 };
    memcpy(pat_odd + pc_off, odd_seq, sizeof(odd_seq));
    CHECK(fa_test_unwrap_decode_buf(pat_odd, sizeof(pat_odd), pc_off) == 0, "reject odd qword delta");
}

static void test_remap_edge_cases(void) {
    CHECK(fa_test_remap_2m(0x200000, 0x200000, PROT_READ) == 0, "empty remap range");
    CHECK(fa_test_remap_2m(0x1000, 0x100000, PROT_READ) == 0, "sub 2 MiB remap range");
    // Self overlap guard rejects range containing remap_range_2m inside libfa_test.so
    uintptr_t lib_fn = (uintptr_t)&fa_test_remap_2m;
    uintptr_t a0 = lib_fn & ~((uintptr_t)(2UL << 20) - 1UL);
    CHECK(fa_test_remap_2m(a0, a0 + (4UL << 20), PROT_READ | PROT_EXEC) == 0,
          "remap self overlap rejected");
    // Unaligned 4 MiB anonymous mapping preserves full bytes if remapped or kept
    size_t map_sz = 4UL << 20;
    uint8_t *buf = (uint8_t *)mmap(NULL, map_sz, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(buf != MAP_FAILED, "mmap 4 MiB");
    for (size_t i = 0; i < map_sz; i += 4096) buf[i] = (uint8_t)((i >> 12) ^ 0x5a);
    size_t remapped = fa_test_remap_2m((uintptr_t)buf, (uintptr_t)buf + map_sz,
                                       PROT_READ | PROT_WRITE);
    CHECK(remapped == 0 || remapped == (2UL << 20) || remapped == (4UL << 20),
          "remap returned %zu", remapped);
    int intact = 1;
    for (size_t i = 0; i < map_sz; i += 4096) {
        if (buf[i] != (uint8_t)((i >> 12) ^ 0x5a)) { intact = 0; break; }
    }
    CHECK(intact, "remap preserved all pages");
    munmap(buf, map_sz);
}

static void run_inherit_case(const char *self, const char *lib_path, int inherit, int inherit_stats) {
    int pfd[2] = {-1, -1};
    REQUIRE(pipe(pfd) == 0, "pipe");
    pid_t pid = fork();
    REQUIRE(pid >= 0, "fork");
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], 2);
        close(pfd[1]);
        setenv("LD_PRELOAD", lib_path, 1);
        setenv("FA_FORCE_INIT", "1", 1);
        setenv("FA_POOL_GB", "-1", 1);
        setenv("FA_INHERIT", inherit ? "1" : "0", 1);
        setenv("FA_INHERIT_STATS", inherit_stats ? "1" : "0", 1);
        setenv("FA_STATS", "2", 1);
        char exp_arg[32];
        snprintf(exp_arg, sizeof(exp_arg), "--check-env=%d,%d", inherit, inherit_stats);
        char *argv[] = { (char *)self, exp_arg, NULL };
        execv(self, argv);
        _exit(127);
    }
    close(pfd[1]);
    char errbuf[4096];
    size_t got = 0;
    while (got + 1 < sizeof(errbuf)) {
        ssize_t n = read(pfd[0], errbuf + got, sizeof(errbuf) - 1 - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    // Drain any remainder so child never blocks on pipe
    char sink[256];
    while (read(pfd[0], sink, sizeof(sink)) > 0) {}
    close(pfd[0]);
    errbuf[got] = '\0';

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "inherit=%d inherit_stats=%d child exit %d", inherit, inherit_stats, WEXITSTATUS(st));
    CHECK(strstr(errbuf, "[FA]") != NULL,
          "FA_STATS=2 printed report for inherit=%d inherit_stats=%d", inherit, inherit_stats);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strncmp(argv[1], "--check-env=", 12) == 0) {
        int exp_inh = 0, exp_st = 0;
        if (sscanf(argv[1] + 12, "%d,%d", &exp_inh, &exp_st) != 2) return 2;
        void *p = malloc(64);
        if (!p) return 3;
        free(p);
        const char *lp = getenv("LD_PRELOAD");
        const char *fs = getenv("FA_STATS");
        int has_lp = (lp && lp[0] != '\0');
        int has_fs = (fs && fs[0] != '\0');
        return (has_lp == exp_inh && has_fs == exp_st) ? 0 : 4;
    }

    if (!has_test_hooks()) {
        printf("layout: needs an FA_TESTING build, skipping\n");
        return test_finish("layout");
    }

    test_unwrap();
    test_remap_edge_cases();

    // Verify FA_INHERIT and FA_INHERIT_STATS stripping and FA_STATS=2 exit path
    char derived_lib[512];
    const char *lib_path = getenv("FA_TEST_LIB_PATH");
    if (!lib_path || !lib_path[0]) {
        const char *slash = strrchr(argv[0], '/');
        if (slash && (size_t)(slash - argv[0]) + 20 < sizeof(derived_lib)) {
            size_t dlen = (size_t)(slash - argv[0]);
            memcpy(derived_lib, argv[0], dlen);
            snprintf(derived_lib + dlen, sizeof(derived_lib) - dlen, "/libfa_test.so");
            lib_path = derived_lib;
        } else {
            lib_path = "build/libfa_test.so";
        }
    }
    REQUIRE(access(lib_path, R_OK) == 0, "libfa_test.so readable at %s", lib_path);
    run_inherit_case(argv[0], lib_path, 0, 0);
    run_inherit_case(argv[0], lib_path, 1, 0);
    run_inherit_case(argv[0], lib_path, 0, 1);
    run_inherit_case(argv[0], lib_path, 1, 1);

    heap_check("end");
    return test_finish("layout");
}
