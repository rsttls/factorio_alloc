// Caller unwrapper, huge text, and environment inheritance tests.
#include "common.h"
#include "sites.h"

#include <sys/resource.h>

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

    // Code behind the call and the distance to the return address of the wrapper in 8 byte
    // units. 0 means that the code is no wrapper.
    static const struct { const char *name; int delta; uint8_t code[40]; } cases[] = {
        { "add 8",              2, { 0x48, 0x83, 0xc4, 0x08, 0xc3 } },
        { "add 24",             4, { 0x48, 0x83, 0xc4, 0x18, 0xc3 } },
        { "add 64 and pop",    10, { 0x48, 0x83, 0xc4, 0x40, 0x5b, 0xc3 } },
        { "pop rcx",            2, { 0x59, 0xc3 } },
        { "pop rdi",            2, { 0x5f, 0xc3 } },
        { "pop r8",             2, { 0x41, 0x58, 0xc3 } },
        { "pop r15",            2, { 0x41, 0x5f, 0xc3 } },
        { "five pops",          6, { 0x5b, 0x5d, 0x41, 0x5c, 0x41, 0x5d, 0x41, 0x5e, 0xc3 } },
        { "je rel8",            2, { 0x48, 0x85, 0xc0, 0x74, 0x10, 0x48, 0x83, 0xc4, 0x08, 0xc3 } },
        { "je rel32",           2, { 0x48, 0x85, 0xc0, 0x0f, 0x84, 0, 1, 0, 0, 0x5b, 0xc3 } },
        { "jne 0",              2, { 0x48, 0x85, 0xc0, 0x75, 0, 0x5b, 0xc3 } },
        { "jne over a call",    2, { 0x48, 0x85, 0xc0, 0x75, 5, 0xe8, 0, 0, 0, 0, 0x48, 0x83, 0xc4, 0x08, 0xc3 } },
        { "jne 32",             2, { 0x48, 0x85, 0xc0, 0x75, 32, [37] = 0x5b, 0xc3 } },
        { "jne 33",             0, { 0x48, 0x85, 0xc0, 0x75, 33, [38] = 0x5b, 0xc3 } },
        { "jne backwards",      0, { 0x48, 0x85, 0xc0, 0x75, 0xfb } },
        { "js",                 0, { 0x48, 0x85, 0xc0, 0x78, 0, 0x5b, 0xc3 } },
        { "test of rbx",        0, { 0x48, 0x85, 0xdb, 0x74, 0x10, 0x5b, 0xc3 } },
        { "pop rax",            0, { 0x58, 0xc3 } },
        { "pop rsp",            0, { 0x5c, 0xc3 } },
        { "pop rbx, rax",       0, { 0x5b, 0x58, 0xc3 } },
        { "misaligned frame",   0, { 0x5b, 0x5d, 0xc3 } },
        { "large frame",        0, { 0x48, 0x83, 0xc4, 0x40, 0x5b, 0x5d, 0x5e, 0xc3 } },
        { "add 0",              0, { 0x48, 0x83, 0xc4, 0, 0x5b, 0xc3 } },
        { "add 12",             0, { 0x48, 0x83, 0xc4, 0x0c, 0xc3 } },
        { "add 72",             0, { 0x48, 0x83, 0xc4, 0x48, 0xc3 } },
        { "sub 8",              0, { 0x48, 0x83, 0xec, 0x08, 0xc3 } },
        { "seven pops",         0, { 0x5b, 0x5d, 0x5e, 0x5f, 0x59, 0x5a, 0x5b, 0xc3 } },
        { "no ret",             0, { 0x5b, 0x90 } },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint8_t code[96];
        const size_t pc = 16;
        memset(code, 0x90, sizeof(code));
        memcpy(code + pc, cases[i].code, sizeof(cases[i].code));
        CHECK(fa_test_unwrap_decode_buf(code, sizeof(code), pc) == 0, "%s without a call", cases[i].name);
        code[pc - 5] = 0x15; // call *mem(%rip)
        CHECK(fa_test_unwrap_decode_buf(code, sizeof(code), pc) == 0, "%s without a call", cases[i].name);
        code[pc - 6] = 0xff;
        int delta = fa_test_unwrap_decode_buf(code, sizeof(code), pc);
        CHECK(delta == cases[i].delta, "%s after an indirect call gives %d", cases[i].name, delta);
        code[pc - 5] = 0xe8;
        delta = fa_test_unwrap_decode_buf(code, sizeof(code), pc);
        CHECK(delta == cases[i].delta, "%s after a call gives %d", cases[i].name, delta);
    }
}

static void test_remap_edge_cases(void) {
    CHECK(fa_test_remap_2m(0x200000, 0x200000, PROT_READ) == 0, "empty remap range");
    CHECK(fa_test_remap_2m(0x1000, 0x100000, PROT_READ) == 0, "sub 2 MiB remap range");
    // Self overlap guard rejects range containing remap_range_2m inside the library.
    // A 2 MiB boundary can lie between it and the hook, so take one more range on each side.
    uintptr_t lib_fn = (uintptr_t)&fa_test_remap_2m;
    uintptr_t a0 = (lib_fn & ~((uintptr_t)(2UL << 20) - 1UL)) - (2UL << 20);
    CHECK(fa_test_remap_2m(a0, a0 + (6UL << 20), PROT_READ | PROT_EXEC) == 0,
          "remap self overlap rejected");
    // Unaligned 4 MiB anonymous mapping preserves full bytes if remapped or kept
    size_t map_sz = 4UL << 20;
    uint8_t *buf = (uint8_t *)mmap(NULL, map_sz, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(buf != MAP_FAILED, "mmap 4 MiB");
    for (size_t i = 0; i < map_sz; i += 4096) buf[i] = (uint8_t)((i >> 12) ^ 0x5a);
    size_t want = ((uintptr_t)buf & ((2UL << 20) - 1UL)) ? 2UL << 20 : 4UL << 20;
    size_t remapped = remap_with_retry((uintptr_t)buf, (uintptr_t)buf + map_sz, PROT_READ | PROT_WRITE);
    CHECK(remapped == want || (remapped == 0 && !thp_collapse_works()), "remap returned %zu", remapped);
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
        setenv("FA_PROMOTE", "2", 1);
        setenv("FA_RECYCLE_HYST", "1", 1);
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
    const char *line = strstr(errbuf, "[FA ARENAS]");
    unsigned slabs, kib, busy;
    CHECK(line && sscanf(line, "[FA ARENAS] refused=0 empty_slabs=%u empty_KiB=%u busy=%u",
                         &slabs, &kib, &busy) == 3 && slabs >= 2 && kib >= 320 && busy == 0,
          "missing or incorrect exit statistics for retained slabs");
}

// Keep the nursery allocations alive while emptying two new dedicated
// arenas. Their initial slabs occupy one and four 64 KiB pages.
FA_SITE_MALLOC_DEF(1)
static int check_empty_slabs(void) {
    void *small[2], *medium[2];
    for (int i = 0; i < 2; i++) {
        small[i] = site_malloc_1(64);
        medium[i] = site_malloc_1(2048);
        if (!small[i] || !medium[i]) return 0;
    }
    FaTestInfo live = test_info();
    free(small[1]);
    free(medium[1]);
    FaTestInfo empty = test_info();
    free(small[0]);
    free(medium[0]);
    return empty.empty_slabs == live.empty_slabs + 2 && empty.empty_pages == live.empty_pages + 5;
}

// The game is recognised by its name. Other programs get a small pool and keep their
// environment, so programs that they start use the allocator as well.
static void test_program_name(const char *self, const char *lib_path) {
    static const struct { const char *name; int target; } cases[] = {
        { "/opt/factorio/bin/x64/factorio", 1 }, { "factorio_v1", 1 }, { "factori", 0 }, { "/factorio/sh", 0 },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        pid_t pid = fork();
        REQUIRE(pid >= 0, "fork");
        if (pid == 0) {
            setenv("LD_PRELOAD", lib_path, 1);
            unsetenv("FA_FORCE_INIT");
            unsetenv("FA_INHERIT");
            execl(self, cases[i].name, "--is-game", (char *)NULL);
            _exit(127);
        }
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == cases[i].target, "%s has exit status %#x", cases[i].name, st);
    }
}

// The pool shrinks when ulimit -v leaves no room for it. Without a pool every block comes
// from the OS, below 130 MiB there is no room for the metadata pool either.
static void test_address_limit(const char *self, const char *lib_path) {
    static const struct { int limit; const char *pool; } cases[] = { // MiB
        { 64, "0" }, { 128, "64" }, { 1024, "256" }, { 2048, "1024" },
    };
    for (int i = 0; i < 8; i++) {
        pid_t pid = fork();
        REQUIRE(pid >= 0, "fork");
        if (pid == 0) {
            rlim_t bytes = (rlim_t)cases[i / 2].limit << 20;
            struct rlimit limit = { bytes, bytes };
            setenv("LD_PRELOAD", lib_path, 1);
            setenv("FA_FORCE_INIT", i % 2 ? "1" : "0", 1);
            alarm(60);
            if (setrlimit(RLIMIT_AS, &limit) == 0) execl(self, self, "--pool-mb", cases[i / 2].pool, (char *)NULL);
            _exit(127);
        }
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "limit of %d MiB, exit status %#x", cases[i / 2].limit, st);
    }
}

static void *limited_work(void *arg) {
    enum { SLOTS = 100, OPS = 5000 };
    uint64_t rng = (uintptr_t)arg;
    void *p[SLOTS] = { NULL };
    size_t n[SLOTS] = { 0 };
    for (int i = 0; i < OPS; i++) {
        size_t k = rng_below(&rng, SLOTS);
        if (p[k]) CHECK(check_pattern(p[k], n[k], k) == SIZE_MAX, "block of %zu bytes corrupted", n[k]);
        free(p[k]);
        n[k] = 1 + rng_below(&rng, i % 8 ? 1000 : 40000);
        p[k] = malloc(n[k]);
        REQUIRE(p[k], "malloc(%zu)", n[k]);
        fill_pattern(p[k], n[k], k);
    }
    for (int k = 0; k < SLOTS; k++) free(p[k]);
    return NULL;
}

static int limited_address_space(uint64_t pool_mb) {
    FaTestInfo info = test_info();
    void *p = malloc(100);
    REQUIRE(p, "malloc failed");
    CHECK(info.pool_size >> 20 == pool_mb, "the pool has %lu MiB", (unsigned long)(info.pool_size >> 20));
    CHECK(((uintptr_t)p - info.pool_base < info.pool_size) == (pool_mb > 0), "block %p is in the wrong place", p);
    free(p);
    pthread_attr_t small_stack;
    pthread_attr_init(&small_stack);
    pthread_attr_setstacksize(&small_stack, 256 << 10);
    pthread_t th;
    REQUIRE(pthread_create(&th, &small_stack, limited_work, (void *)1) == 0, "pthread_create failed");
    limited_work((void *)2);
    pthread_join(th, NULL);
    heap_check("limited address space");
    return test_finish("limited address space");
}

int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "--pool-mb") == 0) return limited_address_space((uint64_t)atoi(argv[2]));
    if (argc >= 2 && strcmp(argv[1], "--is-game") == 0) {
        int large_pool = test_info().pool_size > (size_t)4 << 30;
        return large_pool == !getenv("LD_PRELOAD") ? large_pool : 2;
    }
    if (argc >= 2 && strncmp(argv[1], "--check-env=", 12) == 0) {
        int exp_inh = 0, exp_st = 0;
        if (sscanf(argv[1] + 12, "%d,%d", &exp_inh, &exp_st) != 2) return 2;
        if (!check_empty_slabs()) return 3;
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
    const char *lib_path = malloc_library();
    REQUIRE(lib_path, "cannot find the allocator library");
    run_inherit_case(argv[0], lib_path, 0, 0);
    run_inherit_case(argv[0], lib_path, 1, 0);
    run_inherit_case(argv[0], lib_path, 0, 1);
    run_inherit_case(argv[0], lib_path, 1, 1);
    test_program_name(argv[0], lib_path);
    test_address_limit(argv[0], lib_path);

    heap_check("end");
    return test_finish("layout");
}
