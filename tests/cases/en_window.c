#define _GNU_SOURCE
#include <dlfcn.h>
#include "factorio_image.h"
#include <errno.h>
#include <float.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

static int (*p_decode)(const uint8_t *, size_t, uintptr_t, uintptr_t, uint32_t[14], uintptr_t, size_t);
static int (*p_diag_run)(void *, void **, uint32_t, uint32_t *, uint64_t[24]);

static void die(const char *msg) {
    fprintf(stderr, "FAIL en_window: %s\n", msg);
    exit(1);
}

typedef struct {
    uint8_t bytes[0xa0];
} FakeGroup;

typedef struct {
    uint8_t bytes[0x60];
} FakeSub;

typedef struct {
    uint8_t bytes[0x40];
} FakeNet;

typedef struct {
    uint8_t bytes[0xa0];
} FakeMgr;

#define PUT(obj, off, T, val) (*(T *)((obj)->bytes + (off)) = (val))

static void test_thread_exit(void) {
    void *(*worker)(void *) = dlsym(RTLD_DEFAULT, "fa_test_en_thread_maps");
    pthread_t tid;
    void *maps[2] = {0};
    if (!worker || pthread_create(&tid, NULL, worker, maps) || pthread_join(tid, NULL))
        die("energy thread failed");
    for (int i = 0; i < 2; ++i) {
        unsigned char vec;
        if (!maps[i] || mincore(maps[i], 1, &vec) != -1 || errno != ENOMEM)
            die("energy mapping survived thread exit");
    }
}

static void test_mapping_elf(TestImage *im, uint8_t *gd, size_t gd_len) {
    int (*find)(const uint8_t *,size_t,int,int,size_t *) =
        dlsym(RTLD_DEFAULT,"fa_test_mapping_match");
    if (!find) die("missing mapping decoder");
    uint8_t *ud = NULL;
    size_t ud_len = 0;
    int old = 0;
    for (size_t i = 0; i < im->count; ++i) {
        const Elf64_Sym *s = im->symbols + i;
        if (ELF64_ST_TYPE(s->st_info) != STT_FUNC) continue;
        const char *name = im->names + s->st_name;
        if (!strcmp(name, "_ZN15ElectricNetwork9useDemandEdM18ElectricSubNetworkNS0_19EnergySourceMappingERSt6vectorIfSaIfEE.part.0"))
            old = 1;
        else if (strcmp(name, "_ZN18ElectricSubNetwork9useDemandEdRNS_19EnergySourceMappingER7FlatMapI13IDWithQualityI2IDI15EntityPrototypetEEfSt4lessIvEE"))
            continue;
        ud = im->image + s->st_value;
        ud_len = s->st_size;
        break;
    }
    if (!ud) die("missing distribution loop");
    size_t fill_off;
    int loops = find(ud, ud_len, old, 4, &fill_off) ? 5 : 4;
    for (int k = 0; k < loops; ++k) {
        uint8_t *p = k < 2 ? gd : ud;
        size_t len = k < 2 ? gd_len : ud_len;
        size_t off, ignored;
        if (!find(p,len,old,k,&off) || off < 5 || off+29 >= len) die("mapping match failed");
        if (find(p,off+28,old,k,&ignored)) die("accepted truncated mapping loop");
        p[off+8] ^= 1;
        if (find(p,len,old,k,&ignored)) die("accepted changed arithmetic");
        p[off+8] ^= 1;
        // A branch from outside the loop into the call header must veto it.
        uint8_t saved[5];
        memcpy(saved,p,5);
        p[0] = 0xe9;
        int32_t rel = (int32_t)off+1-5;
        memcpy(p+1,&rel,4);
        if (find(p,len,old,k,&ignored)) die("accepted interior branch");
        memcpy(p,saved,5);
    }
}

static void test_real_elf_decoder(void) {
    TestImage im;
    if (!load_factorio_image(&im)) return;
    uintptr_t enm_addr = 0, gd_addr = 0;
    size_t enm_len = 0;
    for (size_t i = 0; i < im.count; ++i) {
        const Elf64_Sym *sym = &im.symbols[i];
        if (ELF64_ST_TYPE(sym->st_info) != STT_FUNC) continue;
        const char *name = im.names + sym->st_name;
        if (!strcmp(name, "_ZN18ElectricSubNetwork9getDemandERNS_19EnergySourceMappingE")) {
            test_mapping_elf(&im,im.image + sym->st_value,sym->st_size);
            unload_factorio_image(&im);
            return;
        }
        if (!strcmp(name, "_ZN22ElectricNetworkManager6updateEj")) {
            enm_addr = (uintptr_t)im.image + sym->st_value;
            enm_len = sym->st_size;
        } else if (!strcmp(name, "_ZN19ElectricSourceGroup9getDemandEv")) {
            gd_addr = (uintptr_t)im.image + sym->st_value;
        }
    }
    if (!enm_addr || !gd_addr || !enm_len) die("missing energy symbols");
    uint32_t f[14] = {0};
    if (!p_decode((const uint8_t *)enm_addr, enm_len, enm_addr, gd_addr, f, (uintptr_t)im.image, im.size)) {
        die("real Factorio 2.1.28 fa_decode_enm_window failed");
    }
    if (f[0] != 0x90U) die("mgr_busy_off != 0x90");
    if (f[1] != 0x28U) die("mgr_nets_off != 0x28");
    if (f[2] != 0x10U) die("net_subs_off != 0x10");
    if ((int32_t)f[3] != -24) die("sub_node_delta != -24");
    if (f[4] != 0x38U || f[5] != 0x40U) die("sub_grps_off != 0x38/0x40");
    if (f[6] != 0x38U || f[7] != 0x20U) die("parent_off != 0x38/0x20");
    if (f[8] != 0x10U || f[9] != 0x18U) die("grp_subs_off != 0x10/0x18");
    if (f[10] != 0x60U) die("grp_prio_off != 0x60");
    if (f[11] != 8U) die("prio_max != 8");
    if (f[12] != 0x03U) die("prio_gd_mask != 0x03");
    if ((f[13] & 0xecU) != 0xecU || (f[13] & 0x103U) != 0U) {
        fprintf(stderr, "got prio_nocall_mask=0x%x\n", f[13]);
        die("prio_nocall_mask invalid");
    }

    // Negative decoder checks
    if (p_decode((const uint8_t *)enm_addr, enm_len, enm_addr, gd_addr + 0x100U, f, (uintptr_t)im.image, im.size)) {
        die("negative check: wrong gd_addr should fail");
    }
    if (p_decode((const uint8_t *)enm_addr, 0x200U, enm_addr, gd_addr, f, (uintptr_t)im.image, im.size)) {
        die("negative check: truncated buffer should fail");
    }

    if (p_decode((const uint8_t *)enm_addr, enm_len, enm_addr, gd_addr, f, enm_addr, enm_len)) {
        die("out-of-image jump table should fail");
    }
    unload_factorio_image(&im);
}

static void init_group(FakeGroup *g, uint8_t prio, uint8_t *buf, size_t nsrc,
                       double limit, uint8_t var_buf, FakeSub **subs, size_t nsubs) {
    memset(g, 0, sizeof(*g));
    PUT(g, 0x10, FakeSub **, subs);
    PUT(g, 0x18, FakeSub **, subs + nsubs);
    PUT(g, 0x28, uint8_t *, buf);
    PUT(g, 0x30, uint8_t *, buf + nsrc * 48U);
    PUT(g, 0x48, double, limit);
    PUT(g, 0x60, uint8_t, prio);
    PUT(g, 0x61, uint8_t, var_buf);
}

static void test_diag_walk(void) {
    static uint8_t src_pool[4096 * 48];

    // Network 1 with 2 subnetworks (s1a, s1b), Network 2 with 1 subnetwork (s2a)
    FakeMgr mgr; memset(&mgr, 0, sizeof(mgr));
    FakeNet n1, n2; memset(&n1, 0, sizeof(n1)); memset(&n2, 0, sizeof(n2));
    FakeSub s1a, s1b, s2a;
    memset(&s1a, 0, sizeof(s1a)); memset(&s1b, 0, sizeof(s1b)); memset(&s2a, 0, sizeof(s2a));

    // Intrusive network list at mgr + 0x28
    PUT(&mgr, 0x28, uint8_t *, n1.bytes);
    PUT(&n1,  0x00, uint8_t *, n2.bytes);
    PUT(&n2,  0x00, uint8_t *, mgr.bytes + 0x28);

    // Intrusive subnetwork list at net + 0x10; node is at sub + 0x18
    PUT(&n1, 0x10, uint8_t *, s1a.bytes + 0x18);
    PUT(&s1a, 0x18, uint8_t *, s1b.bytes + 0x18);
    PUT(&s1b, 0x18, uint8_t *, n1.bytes + 0x10);
    PUT(&s1a, 0x38, uint8_t *, n1.bytes);
    PUT(&s1b, 0x38, uint8_t *, n1.bytes);

    PUT(&n2, 0x10, uint8_t *, s2a.bytes + 0x18);
    PUT(&s2a, 0x18, uint8_t *, n2.bytes + 0x10);
    PUT(&s2a, 0x38, uint8_t *, n2.bytes);

    FakeGroup g0, g1, g_nc, g_shared, g_vb, g_lim0, g_sm, g_call, g_ov;
    FakeSub *subs_1a[1] = { &s1a };
    FakeSub *subs_1b[1] = { &s1b };
    FakeSub *subs_sh[3] = { &s1a, &s1b, &s2a }; // dedup s1b (same n1), visit s2a (diff n2)

    init_group(&g0,       0, src_pool + 0 * 48,    100,  DBL_MAX, 0, subs_1a, 1);
    init_group(&g1,       1, src_pool + 100 * 48,  1000, DBL_MAX, 0, subs_1a, 1);
    init_group(&g_nc,     4, src_pool + 1100 * 48, 50,   DBL_MAX, 0, subs_1a, 1);
    init_group(&g_shared, 0, src_pool + 1200 * 48, 100,  DBL_MAX, 0, subs_sh, 3);
    init_group(&g_vb,     0, src_pool + 1300 * 48, 200,  DBL_MAX, 1, subs_1b, 1);
    init_group(&g_lim0,   0, src_pool + 1500 * 48, 200,  0.0,     0, subs_1b, 1);
    init_group(&g_sm,     0, src_pool + 1700 * 48, 3,    DBL_MAX, 0, subs_1b, 1);
    init_group(&g_ov,     0, src_pool + 50 * 48,   800,  DBL_MAX, 0, subs_1b, 1); // overlaps g0
    init_group(&g_call,   8, src_pool + 2600 * 48, 10,   DBL_MAX, 0, subs_1b, 1);

    // s1a: g0, g1, g_nc, g_shared
    FakeGroup *s1a_list[4] = { &g0, &g1, &g_nc, &g_shared };
    // s1b: g_shared (dedup skip!), g_vb, g_lim0, g_sm, g_ov, g_call
    FakeGroup *s1b_list[6] = { &g_shared, &g_vb, &g_lim0, &g_sm, &g_ov, &g_call };
    // s2a: g_shared (visited under n2!)
    FakeGroup *s2a_list[1] = { &g_shared };

    PUT(&s1a, 0x18 + 0x38, FakeGroup **, s1a_list);
    PUT(&s1a, 0x18 + 0x40, FakeGroup **, s1a_list + 4);
    PUT(&s1b, 0x18 + 0x38, FakeGroup **, s1b_list);
    PUT(&s1b, 0x18 + 0x40, FakeGroup **, s1b_list + 6);
    PUT(&s2a, 0x18 + 0x38, FakeGroup **, s2a_list);
    PUT(&s2a, 0x18 + 0x40, FakeGroup **, s2a_list + 1);

    void *pred[32] = {0};
    uint32_t pred_n = 0;
    uint64_t sum[24] = {0};
    if (!p_diag_run(&mgr, pred, 32, &pred_n, sum)) die("diag_run failed");

    if (sum[0] != 2ULL) die("nets != 2");
    if (sum[1] != 3ULL) die("subs != 3");
    if (sum[2] != 11ULL) die("grp_refs != 11");
    if (sum[3] != 1ULL) die("grp_dedup_skip != 1");
    if (sum[4] != 10ULL) die("grp_visited != 10");
    if (sum[5] != 1ULL || sum[6] != 1ULL || sum[7] != 1ULL) die("rej vb/lim0/small mismatch");
    if (sum[22] != 1ULL || sum[23] != 1ULL) die("brk nc/call mismatch");
    if (sum[11] != 1ULL) die("Mode B overlap not detected");
    if (pred_n != 8U) die("pred_n != 8");
    if (pred[0] != &g0 || pred[1] != &g1 || pred[2] != &g_shared || pred[7] != &g_shared) {
        die("pred order mismatch");
    }
    // Mode A windows: [g0,g1] (1100), [g_shared] (100), [g_ov] (800), [g_shared] (100) -> 4 windows, 2100 srcs
    if (sum[12] != 4ULL || sum[13] != 2100ULL) die("Mode A totals mismatch");
    // Mode B windows: [g0,g1,g_shared] (1200) -> overlap flush at g_ov -> [g_ov] (800), [g_shared] (100) -> 3 windows, 2100 srcs
    if (sum[17] != 3ULL || sum[18] != 2100ULL) die("Mode B totals mismatch");
    // Mode B [100,1000,100]: prefix2 = min(max(100,1100), max(1100,100)) = 1100; lpt2 = max(1000,200) = 1000
    if (sum[19] != (1100ULL + 800ULL + 100ULL)) die("Mode B prefix2 mismatch");
    if (sum[20] != (1000ULL + 800ULL + 100ULL)) die("Mode B lpt2 mismatch");
}

// Exercise actual worker dispatch across subnetwork boundaries, including an
// empty subnetwork. The diagnostic walk above never executes the worker path.
static void test_parallel_walk(int mode) {
    int (*run)(void *, int, int) = dlsym(RTLD_DEFAULT, "fa_test_en_window_run");
    if (!run) die("missing parallel window hook");
    FakeMgr mgr = {0};
    FakeNet net = {0};
    FakeSub sub[3] = {0};
    FakeGroup g[4];
    FakeGroup *groups[] = {&g[0], &g[1], &g[2], &g[3]};
    FakeSub *owners[] = {&sub[0], &sub[0], &sub[2], &sub[2]};
    double src[4][65][6] = {0};

    PUT(&mgr, 0x00, FakeGroup **, groups);
    PUT(&mgr, 0x28, uint8_t *, net.bytes);
    PUT(&net, 0x00, uint8_t *, mgr.bytes + 0x28);
    PUT(&net, 0x10, uint8_t *, sub[0].bytes + 0x18);
    for (int i = 0; i < 3; ++i) {
        PUT(&sub[i], 0x18, uint8_t *, i < 2 ? sub[i+1].bytes + 0x18 : net.bytes + 0x10);
        PUT(&sub[i], 0x38, uint8_t *, net.bytes);
        if (i == 1) continue;
        PUT(&sub[i], 0x50, FakeGroup **, groups + i);
        PUT(&sub[i], 0x58, FakeGroup **, groups + i + 2);
    }
    for (int rep = 0; rep < 32; ++rep) {
        for (int i = 0; i < 4; ++i) {
            init_group(&g[i], i & 1, (uint8_t *)src[i], 65, i & 1 ? 5.0 : DBL_MAX,
                       0, &owners[i], 1);
            for (int j = 0; j < 65; ++j) src[i][j][4] = src[i][j][5] = 100.0;
            src[i][i + 4][4] = 96.0;
            src[i][64][4] = 97.0;
        }
        if (!run(&mgr, mode, rep & 1)) die("parallel dispatch/replay failed");
        if (rep == 1) {
            int (*has_workers)(void) = dlsym(RTLD_DEFAULT, "fa_test_en_has_workers");
            if (!has_workers || !has_workers()) die("missing parent workers");
            pid_t pid = fork();
            if (pid == 0) _exit(has_workers());
            int status;
            if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
                WEXITSTATUS(status) != 0 || !has_workers()) die("worker state after fork");
        }
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 65; ++j) {
                if (src[i][j][4] != 100.0) die("worker replay missed a source");
            }
        }
    }
}

int main(int argc, char **argv) {
    p_decode   = dlsym(RTLD_DEFAULT, "fa_test_decode_enm_window");
    p_diag_run = dlsym(RTLD_DEFAULT, "fa_test_en_window_diag_run");
    if (!p_decode || !p_diag_run) {
        die("missing FA_TESTING symbols (run with LD_PRELOAD=libfa_test.so)");
    }
    test_real_elf_decoder();
    test_thread_exit();
    test_diag_walk();
    if (__builtin_cpu_supports("avx2")) test_parallel_walk(argc > 1 ? atoi(argv[1]) : 3);
    printf("PASS en_window\n");
    return 0;
}
