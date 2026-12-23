// Tests for PGSP record, BFS, replay, WTLS bypass, cold tier, and profile validation
#include "common.h"

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t num_entries;
    uint32_t reserved;
    char     build_id[64];
} TestPgspHdr;

typedef struct {
    uint64_t sym_start;
    uint32_t slot_size;
    uint32_t total_ord;
    uint32_t hot_cnt;
    uint32_t ranked_cnt;
    uint32_t data_off;
} TestPgspEnt;

static int write_buf_file(const char *path, const void *buf, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    ssize_t w = write(fd, buf, len);
    close(fd);
    return (w == (ssize_t)len) ? 0 : -1;
}

static int run_loader_child(const char *self, const char *lib_path, const char *profile_path) {
    pid_t pid = fork();
    REQUIRE(pid >= 0, "fork");
    if (pid == 0) {
        setenv("LD_PRELOAD", lib_path, 1);
        setenv("FA_FORCE_INIT", "1", 1);
        setenv("FA_POOL_GB", "-1", 1);
        setenv("FA_PGSP_REPLAY", profile_path, 1);
        char *argv[] = { (char *)self, (char *)"--query-loaded", NULL };
        execv(self, argv);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(st)) return -1;
    return WEXITSTATUS(st);
}

static void test_pgsp_loader_validation(const char *self, const char *lib_path) {
    size_t hsz = 0, esz = 0;
    uint32_t magic = 0, ver = 0;
    fa_test_pgsp_header_sizes(&hsz, &esz, &magic, &ver);
    REQUIRE(hsz == sizeof(TestPgspHdr) && esz == sizeof(TestPgspEnt), "pgsp header layout match");

    char bid[80] = {0};
    fa_test_sym_info(NULL, bid, sizeof(bid), NULL, NULL);
    REQUIRE(bid[0] != '\0', "exe build id available");

    char path[128];
    snprintf(path, sizeof(path), "/tmp/fa_pgsp_val_%d.bin", (int)getpid());

    struct {
        TestPgspHdr hdr;
        TestPgspEnt ent;
        uint32_t    slots[4];
    } good;
    memset(&good, 0, sizeof(good));
    good.hdr.magic = magic;
    good.hdr.version = ver;
    good.hdr.num_entries = 1;
    snprintf(good.hdr.build_id, sizeof(good.hdr.build_id), "%s", bid);
    good.ent.sym_start = 0x10000;
    good.ent.slot_size = 64;
    good.ent.total_ord = 4;
    good.ent.hot_cnt = 4;
    good.ent.ranked_cnt = 4;
    good.ent.data_off = (uint32_t)(sizeof(TestPgspHdr) + sizeof(TestPgspEnt));
    for (uint32_t i = 0; i < 4; i++) good.slots[i] = i;

    // 1. Valid profile loads 1 entry
    REQUIRE(write_buf_file(path, &good, sizeof(good)) == 0, "write good");
    CHECK(run_loader_child(self, lib_path, path) == 1, "valid profile loads 1 entry");

    // 2. Bad magic rejected
    good.hdr.magic = 0xDEADBEEFU;
    REQUIRE(write_buf_file(path, &good, sizeof(good)) == 0, "write bad magic");
    CHECK(run_loader_child(self, lib_path, path) == 0, "bad magic rejected");
    good.hdr.magic = magic;

    // 3. Bad version rejected
    good.hdr.version = ver + 1U;
    REQUIRE(write_buf_file(path, &good, sizeof(good)) == 0, "write bad ver");
    CHECK(run_loader_child(self, lib_path, path) == 0, "bad version rejected");
    good.hdr.version = ver;

    // 4. Zero entries rejected
    good.hdr.num_entries = 0;
    REQUIRE(write_buf_file(path, &good, sizeof(good)) == 0, "write 0 entries");
    CHECK(run_loader_child(self, lib_path, path) == 0, "zero entries rejected");
    good.hdr.num_entries = 1;

    // 5. Truncated header rejected
    REQUIRE(write_buf_file(path, &good, sizeof(TestPgspHdr) - 8) == 0, "write trunc hdr");
    CHECK(run_loader_child(self, lib_path, path) == 0, "truncated header rejected");

    // 6. Truncated entry table rejected
    good.hdr.num_entries = 10;
    REQUIRE(write_buf_file(path, &good, sizeof(TestPgspHdr) + sizeof(TestPgspEnt)) == 0, "write trunc ents");
    CHECK(run_loader_child(self, lib_path, path) == 0, "truncated entries rejected");
    good.hdr.num_entries = 1;

    // 7. BuildID mismatch rejected
    memset(good.hdr.build_id, 'f', 63);
    good.hdr.build_id[63] = '\0';
    REQUIRE(write_buf_file(path, &good, sizeof(good)) == 0, "write bad bid");
    CHECK(run_loader_child(self, lib_path, path) == 0, "build id mismatch rejected");

    unlink(path);
}

// A discoverable load boundary for the record/replay subprocess test.
void test_load(void *, void *, const void *, void *) __asm__("_ZN3Map8loadDataER15MapDeserialiser");
__attribute__((noinline))
void test_load(void *map, void *deser, const void *settings, void *observer) {
    __asm__ volatile(".rept 40\n nop\n .endr");
    if (map == deser && map == settings && map == observer) ++*(unsigned *)map;
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--pipeline") == 0) {
        return has_test_hooks() ? fa_test_pgsp_pipeline(atoi(argv[2])) : 200;
    }
    if (argc >= 2 && strcmp(argv[1], "--query-loaded") == 0) {
        if (!has_test_hooks()) return 200;
        int n = fa_test_pgsp_loaded_entries();
        return (n < 0 || n > 100) ? 100 : n;
    }
    if (argc >= 2 && strcmp(argv[1], "--query-zones") == 0) {
        if (!has_test_hooks()) return 200;
        uint32_t z1 = 0, z2 = 0;
        fa_test_pgsp_zones(&z1, &z2);
        if (z1 == 0U) return 1;
        if (z2 == z1) return 2;
        if (z2 > z1) return 3;
        return 4;
    }

    if (!has_test_hooks()) {
        printf("pgsp: needs an FA_TESTING build, skipping\n");
        return test_finish("pgsp");
    }

    CHECK(fa_test_pgsp_setup_bad_entries() == 0, "pgsp_setup_replay_arena rejects 11 malformed entries");
    CHECK(fa_test_pgsp_tight() == 0, "tight replay preserves ordinals, alignment and mixed-size safety");
    CHECK(fa_test_pgsp_clock() == 0, "single step, CBM or multi-surface EOL recording clock");
    CHECK(fa_test_pgsp_sampling() == 0, "fixed and rotating tick windows, phases and sample IDs");
    CHECK(fa_test_pgsp_hardening() == 0, "pgsp sid wraparound and stderr snprintf clamp");
    CHECK(fa_test_pgsp_chunk_morton() == 0, "pgsp chunk morton 2D packing, 1-ring, bijection");
    CHECK(fa_test_pgsp_priority_and_zones() == 0, "pgsp priority override and 3-zone placement");
    CHECK(fa_test_auto_pgsp() == 0, "auto_pgsp sanitize, path, dir, opt-in default, and cycle");
    CHECK(fa_test_auto_pgsp_e2e() == 0, "auto_pgsp E2E hook, stem detect, attach, active teardown");

    char ppath[128];
    snprintf(ppath, sizeof(ppath), "/tmp/fa_pgsp_full_%d.bin", (int)getpid());
    CHECK(fa_test_pgsp_replay_full(ppath) == 0, "pgsp record, replay, WTLS bypass, cold tier, recycle");

    CHECK(fa_test_pgsp_bfs_3hop() == 0, "pgsp 3 hop BFS, hub cap, vector skip, inner max");

    CHECK(fa_test_pgsp_enm_ffm_and_retire() == 0, "pgsp ENM/FFM record, retire, claim_tick");
    CHECK(fa_test_pgsp_enm11_cat_and_hbm() == 0, "pgsp 1.1 ENM category walk and HBM walk");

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
    test_pgsp_loader_validation(argv[0], lib_path);

    // Verify FA_PGSP_HOT_SLICE=1 (gap-free 2-zone) vs =2 (3-zone)
    {
        size_t hsz = 0, esz = 0;
        uint32_t magic = 0, ver = 0;
        fa_test_pgsp_header_sizes(&hsz, &esz, &magic, &ver);
        char bid[80] = {0};
        fa_test_sym_info(NULL, bid, sizeof(bid), NULL, NULL);
        char zpath[128];
        snprintf(zpath, sizeof(zpath), "/tmp/fa_pgsp_zones_%d.bin", (int)getpid());
        struct {
            TestPgspHdr hdr;
            TestPgspEnt ent;
            uint32_t    slots[16384];
        } zp;
        memset(&zp, 0, sizeof(zp));
        zp.hdr.magic = magic;
        zp.hdr.version = ver;
        zp.hdr.num_entries = 1U;
        snprintf(zp.hdr.build_id, sizeof(zp.hdr.build_id), "%s", bid);
        zp.ent.sym_start = 0x10000;
        zp.ent.slot_size = 512;
        zp.ent.total_ord = 16384;
        zp.ent.hot_cnt = 4096;
        zp.ent.ranked_cnt = 4096;
        zp.ent.data_off = (uint32_t)(sizeof(TestPgspHdr) + sizeof(TestPgspEnt));
        for (uint32_t i = 0; i < 16384; i++) zp.slots[i] = i;
        REQUIRE(write_buf_file(zpath, &zp, sizeof(zp)) == 0, "write zone profile");

        for (int hs = 1; hs <= 2; hs++) {
            pid_t pid = fork();
            REQUIRE(pid >= 0, "fork zones");
            if (pid == 0) {
                char hsbuf[8];
                snprintf(hsbuf, sizeof(hsbuf), "%d", hs);
                setenv("LD_PRELOAD", lib_path, 1);
                setenv("FA_FORCE_INIT", "1", 1);
                setenv("FA_POOL_GB", "-1", 1);
                setenv("FA_PGSP_REPLAY", zpath, 1);
                setenv("FA_PGSP_HOT_SLICE", hsbuf, 1);
                char *zargv[] = { argv[0], (char *)"--query-zones", NULL };
                execv(argv[0], zargv);
                _exit(127);
            }
            int st = 0;
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
            int rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
            int exp = (hs == 1) ? 2 : 3;
            CHECK(rc == exp, "FA_PGSP_HOT_SLICE=%d zone layout rc=%d (exp=%d)", hs, rc, exp);
        }
        unlink(zpath);
    }

    heap_check("end");
    return test_finish("pgsp");
}
