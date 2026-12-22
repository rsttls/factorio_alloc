// Tests for fa_sym.c, fa_unwrap.c, tiering, huge text, FA_INHERIT, and FA_STATS
#include "common.h"
#include <elf.h>

__attribute__((noinline))
static int sym_probe_func(int x) {
    return x + 7;
}

static void test_sym_classify_all(void) {
    CHECK(fa_test_sym_classify(NULL, 320) == 0, "NULL mangled returns CAT_NONE");
    CHECK(fa_test_sym_classify("_ZN3Foo3barEv", 320) == 0, "unknown returns CAT_NONE");
    CHECK(fa_test_sym_classify("_ZN25TransportLineDeserialiser4loadEv", 64) == 15, "deserialiser tmp");
    CHECK(fa_test_sym_classify("_ZN24TransportBeltConnectableC2Ev", 320) == 1, "transport line at 320");
    CHECK(fa_test_sym_classify("_ZN24TransportBeltConnectableC2Ev", 256) == 0, "transport line wrong size");
    CHECK(fa_test_sym_classify("_Z14registerLoaderI13TransportBeltEvv", 320) == 2, "transport belt");
    CHECK(fa_test_sym_classify("_Z14registerLoaderI15UndergroundBeltEvv", 384) == 3, "underground belt");
    CHECK(fa_test_sym_classify("_Z14registerLoaderI15UndergroundBeltEvv", 256) == 0, "underground belt too small");
    CHECK(fa_test_sym_classify("_Z14registerLoaderI8SplitterEvv", 704) == 4, "splitter");
    CHECK(fa_test_sym_classify("_Z14registerLoaderI6LoaderEvv", 576) == 5, "loader");
    CHECK(fa_test_sym_classify("_Z14registerLoaderI10LinkedBeltEvv", 320) == 6, "linked belt");
    CHECK(fa_test_sym_classify("_Z14registerLoaderI12LaneSplitterEvv", 448) == 7, "lane splitter");
    CHECK(fa_test_sym_classify("_ZN12CompactDequeI19ItemOnTransportLineE4pushEv", 64) == 8, "belt items");
    CHECK(fa_test_sym_classify("_Z14registerLoaderI8InserterEvv", 576) == 9, "inserter");
    CHECK(fa_test_sym_classify("_Z14registerLoaderI17AssemblingMachineEvv", 576) == 10, "assembler");
    CHECK(fa_test_sym_classify("_Z14registerLoaderI12ElectricPoleEvv", 320) == 11, "electric pole");
    CHECK(fa_test_sym_classify("_Z14registerLoaderI4PipeEvv", 320) == 12, "pipe");
    CHECK(fa_test_sym_classify("_ZN8FluidBox4initEv", 128) == 13, "fluid box");
    CHECK(fa_test_sym_classify("_ZN5ChunkC2Ev", 4096) == 14, "chunk at 4096");
    CHECK(fa_test_sym_classify("_ZN5ChunkC2Ev", 512) == 0, "chunk too small");
    CHECK(fa_test_sym_classify("luaM_realloc_", 64) == 16, "lua");
    CHECK(fa_test_sym_classify("_ZN6Sprite4loadEv", 64) == 17, "sprite cold");
    CHECK(fa_test_sym_classify("_ZN12PropertyTreeC1Ev", 64) == 18, "proptree cold");
}

static void test_sym_tier_all(void) {
    CHECK(fa_test_sym_tier_classify(NULL, 3, 1) == 0, "NULL stays hot");
    CHECK(fa_test_sym_tier_classify("_ZN14MapSetupHelper3runEv", 0, 1) == 0, "tier 0 stays hot");
    CHECK(fa_test_sym_tier_classify("_ZN14MapSetupHelper3runEv", 1, 0) == 0, "non target stays hot");
    CHECK(fa_test_sym_tier_classify("_ZN14MapSetupHelper3runEv", 1, 1) == 1, "tier 1 load tmp cold");
    CHECK(fa_test_sym_tier_classify("_ZN12PropertyTree4readEv", 1, 1) == 1, "tier 1 proptree cold");
    CHECK(fa_test_sym_tier_classify("_ZN15PrototypeLoader4loadEv", 1, 1) == 0, "tier 1 keeps tier 2 hot");
    CHECK(fa_test_sym_tier_classify("_ZN15PrototypeLoader4loadEv", 2, 1) == 1, "tier 2 prototype loader cold");
    CHECK(fa_test_sym_tier_classify("_Z14registerLoaderI14ResourceEntityJEvv", 2, 1) == 1, "tier 2 resource cold");
    CHECK(fa_test_sym_tier_classify("_ZN9ForceDataC2Ev", 2, 1) == 0, "tier 2 keeps force chart hot");
    CHECK(fa_test_sym_tier_classify("_ZN9ForceDataC2Ev", 3, 1) == 1, "tier 3 force chart cold");
    CHECK(fa_test_sym_tier_classify("_ZN8Inserter6updateEv", 3, 1) == 0, "hot entity stays hot");
}

static void test_sym_format_and_build_id(void) {
    char out[64];
    fa_test_sym_format("_ZN8Inserter6updateEv", out, sizeof(out));
    CHECK(strcmp(out, "Inserter::update") == 0, "format nested got %s", out);

    fa_test_sym_format("_ZN8InserterC2Ev", out, sizeof(out));
    CHECK(strcmp(out, "Inserter::ct") == 0, "format ctor got %s", out);

    fa_test_sym_format("_ZN8InserterD1Ev", out, sizeof(out));
    CHECK(strcmp(out, "Inserter::~ct") == 0, "format dtor got %s", out);

    fa_test_sym_format("_ZN3Foo3BarIiEEv", out, sizeof(out));
    CHECK(strcmp(out, "Foo::Bar") == 0, "format template stop got %s", out);

    fa_test_sym_format("plain_c_func", out, sizeof(out));
    CHECK(strcmp(out, "plain_c_func") == 0, "format plain got %s", out);

    fa_test_sym_format("_ZN999short", out, sizeof(out));
    CHECK(strcmp(out, "_ZN999short") == 0, "format truncated falls back got %s", out);

    fa_test_sym_format(NULL, out, sizeof(out));
    CHECK(out[0] == '\0', "format NULL empty");

    char tiny[3] = {'x', 'y', 'z'};
    fa_test_sym_format("_ZN8Inserter6updateEv", tiny, sizeof(tiny));
    CHECK(tiny[0] == '\0', "format tiny cap empty");

    // Valid GNU BuildID note
    struct {
        Elf64_Nhdr nh;
        char name[4];
        uint8_t desc[8];
    } good_note;
    memset(&good_note, 0, sizeof(good_note));
    good_note.nh.n_namesz = 4;
    good_note.nh.n_descsz = 8;
    good_note.nh.n_type = 3;
    memcpy(good_note.name, "GNU", 4);
    for (int i = 0; i < 8; i++) good_note.desc[i] = (uint8_t)(0xa0 + i);
    char bid[80];
    fa_test_sym_parse_build_id((const uint8_t *)&good_note, sizeof(good_note), bid, sizeof(bid));
    CHECK(strcmp(bid, "a0a1a2a3a4a5a6a7") == 0, "valid GNU build id got %s", bid);

    // Wrong note type must be ignored
    good_note.nh.n_type = 99;
    fa_test_sym_parse_build_id((const uint8_t *)&good_note, sizeof(good_note), bid, sizeof(bid));
    CHECK(bid[0] == '\0', "wrong note type rejected");

    // Truncated note must be rejected safely
    good_note.nh.n_type = 3;
    fa_test_sym_parse_build_id((const uint8_t *)&good_note, sizeof(Elf64_Nhdr) + 4, bid, sizeof(bid));
    CHECK(bid[0] == '\0', "truncated note rejected");

    // Oversized 40 byte desc clamps to 32 bytes (64 hex chars)
    uint8_t big_note[sizeof(Elf64_Nhdr) + 4 + 40];
    memset(big_note, 0x5a, sizeof(big_note));
    Elf64_Nhdr bnh = { 4, 40, 3 };
    memcpy(big_note, &bnh, sizeof(bnh));
    memcpy(big_note + sizeof(bnh), "GNU", 4);
    fa_test_sym_parse_build_id(big_note, sizeof(big_note), bid, sizeof(bid));
    CHECK(strlen(bid) == 64, "oversized build id clamped to 64 hex chars got %zu", strlen(bid));
}

static void test_sym_lookup_and_unwrap(void) {
    uint32_t sc = 0;
    char bid[80] = {0};
    uintptr_t xs = 0, xe = 0;
    int xcnt = fa_test_sym_info(&sc, bid, sizeof(bid), &xs, &xe);
    CHECK(xcnt >= 1 && xs < xe, "exe executable segment discovered");
    CHECK(sc > 0, "symtab loaded for debug test binary");
    CHECK(bid[0] != '\0', "exe build id present");

    uint64_t st = 0, en = 0;
    char nm[128] = {0};
    uintptr_t fn_pc = (uintptr_t)&sym_probe_func;
    CHECK(fa_test_sym_lookup(fn_pc, &st, &en, nm, sizeof(nm)) == 1, "sym_lookup finds sym_probe_func");
    CHECK(strstr(nm, "sym_probe_func") != NULL && en > st, "sym name matches got %s", nm);
    CHECK(fa_test_sym_lookup(0, &st, &en, nm, sizeof(nm)) == 0, "sym_lookup rejects 0");
    int local_var = 0;
    CHECK(fa_test_sym_lookup((uintptr_t)&local_var, &st, &en, nm, sizeof(nm)) == 0, "sym_lookup rejects stack");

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
        printf("sym_tier_layout: needs an FA_TESTING build, skipping\n");
        return test_finish("sym_tier_layout");
    }

    test_sym_classify_all();
    test_sym_tier_all();
    test_sym_format_and_build_id();
    test_sym_lookup_and_unwrap();
    CHECK(fa_test_func_arena_ops() == 0, "func_arena_find and insert");
    CHECK(fa_test_tier_alloc_check() == 0, "tier cold_start_page and eff_cold");
    CHECK(fa_test_surf_shard() == 0, "FA_SURF_SHARD per-surface sharding and PGSP preservation");
    CHECK(fa_test_surf_shard_fork_check() == 0, "tls_surf_shard cleared in fork child");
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
    return test_finish("sym_tier_layout");
}
