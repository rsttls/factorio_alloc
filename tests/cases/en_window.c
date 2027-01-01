#define _GNU_SOURCE
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <float.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int (*p_decode)(const uint8_t *, size_t, uintptr_t, uintptr_t, uint32_t[14]);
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

static void test_real_elf_decoder(void) {
    const char *path = getenv("FA_TEST_FACTORIO");
    if (!path || !*path) {
        printf("  (set FA_TEST_FACTORIO to the 2.1.28 headless binary for the real ELF check)\n");
        return;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) die("cannot read FA_TEST_FACTORIO");
    struct stat st;
    if (fstat(fd, &st) != 0) die("fstat FA_TEST_FACTORIO");
    size_t fsz = (size_t)st.st_size;
    uint8_t *base = mmap(NULL, fsz, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (base == MAP_FAILED) die("mmap FA_TEST_FACTORIO");

    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)base;
    const Elf64_Shdr *sh = (const Elf64_Shdr *)(base + eh->e_shoff);
    const Elf64_Shdr *sym_sh = NULL;
    for (uint16_t i = 0; i < eh->e_shnum; i++) {
        if (sh[i].sh_type == SHT_SYMTAB) { sym_sh = &sh[i]; break; }
    }
    if (!sym_sh) die("no symtab in FA_TEST_FACTORIO");
    const Elf64_Shdr *str_sh = &sh[sym_sh->sh_link];
    const Elf64_Sym *syms = (const Elf64_Sym *)(base + sym_sh->sh_offset);
    size_t nsyms = sym_sh->sh_size / sizeof(Elf64_Sym);
    const char *strtab = (const char *)(base + str_sh->sh_offset);

    uintptr_t enm_va = 0, gd_va = 0;
    size_t enm_len = 0;
    for (size_t i = 0; i < nsyms; i++) {
        if (ELF64_ST_TYPE(syms[i].st_info) != STT_FUNC) continue;
        const char *name = strtab + syms[i].st_name;
        if (strcmp(name, "_ZN22ElectricNetworkManager6updateEj") == 0) {
            enm_va = syms[i].st_value;
            enm_len = syms[i].st_size;
        } else if (strcmp(name, "_ZN19ElectricSourceGroup9getDemandEv") == 0) {
            gd_va = syms[i].st_value;
        }
    }
    if (!enm_va || !gd_va || !enm_len) die("symbols not found in FA_TEST_FACTORIO");

    // Map with exact virtual address spacing (file offset == vaddr for .rodata and .text in ET_DYN)
    // Use base pointer directly since file offsets for .rodata and .text are 1:1 with vaddr in Factorio ELF.
    const Elf64_Phdr *ph = (const Elf64_Phdr *)(base + eh->e_phoff);
    uintptr_t max_end = 0;
    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_LOAD) {
            uintptr_t e = ph[i].p_vaddr + ph[i].p_memsz;
            if (e > max_end) max_end = e;
        }
    }
    uint8_t *vimg = mmap(NULL, 0x03000000ULL, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (vimg == MAP_FAILED) die("mmap vimg");
    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        if (ph[i].p_vaddr >= 0x03000000ULL) continue;
        size_t cp = ph[i].p_filesz;
        if (ph[i].p_vaddr + cp > 0x03000000ULL) cp = 0x03000000ULL - ph[i].p_vaddr;
        memcpy(vimg + ph[i].p_vaddr, base + ph[i].p_offset, cp);
    }

    uintptr_t enm_addr = (uintptr_t)(vimg + enm_va);
    uintptr_t gd_addr  = (uintptr_t)(vimg + gd_va);
    uint32_t f[14] = {0};
    if (!p_decode((const uint8_t *)enm_addr, enm_len, enm_addr, gd_addr, f)) {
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
    if (p_decode((const uint8_t *)enm_addr, enm_len, enm_addr, gd_addr + 0x100U, f)) {
        die("negative check: wrong gd_addr should fail");
    }
    if (p_decode((const uint8_t *)enm_addr, 0x200U, enm_addr, gd_addr, f)) {
        die("negative check: truncated buffer should fail");
    }

    munmap(vimg, 0x03000000ULL);
    munmap(base, fsz);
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

// The helpers must not sleep through the end of the process. A hang ends in SIGALRM.
static void test_start_stop(void) {
    int (*start_stop)(int) = dlsym(RTLD_DEFAULT, "fa_test_en_window_start_stop");
    if (!start_stop) die("missing fa_test_en_window_start_stop");
    alarm(120);
    for (int i = 0; i < 20000; i++) {
        if (!start_stop(1 + i % 3)) die("helpers do not start");
    }
    alarm(0);
}

int main(void) {
    p_decode   = dlsym(RTLD_DEFAULT, "fa_test_decode_enm_window");
    p_diag_run = dlsym(RTLD_DEFAULT, "fa_test_en_window_diag_run");
    if (!p_decode || !p_diag_run) {
        die("missing FA_TESTING symbols (run with LD_PRELOAD=libfa_test.so)");
    }
    test_real_elf_decoder();
    test_diag_walk();
    test_start_stop();
    printf("PASS en_window\n");
    return 0;
}
