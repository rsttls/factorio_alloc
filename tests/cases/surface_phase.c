#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

typedef void (*CbFn)(void *, double *);
typedef void (*EntFn)(void *);
typedef void (*TaskFn)(void *ctx, uint32_t task_idx, uint32_t worker_id);

static int      (*fa_test_sphase_eligible)(const uint8_t *surf, uint32_t plat_off, uint32_t poll_off);
static void     (*fa_test_sphase_slot_prepare)(uint8_t *entry, uint8_t is_periodic, CbFn cb);
static void     (*fa_test_sphase_slot_finish)(uint8_t *entry, uint64_t elapsed_ns, uint32_t count);
static size_t   (*fa_test_sphase_emit_ac_p1_hook)(uint8_t *buf, size_t cap, volatile uint8_t *flag_ptr,
                                                  const uint8_t *orig_bytes, uint8_t orig_len,
                                                  uintptr_t cont_addr, uintptr_t epilogue_addr);
static size_t   (*fa_test_sphase_emit_ac_p2_stub)(uint8_t *buf, size_t cap, uint32_t frame_size,
                                                  const uint8_t *orig_bytes, uint8_t orig_len,
                                                  uintptr_t cont_addr);
static void     (*fa_test_sphase_sort_order)(const uint32_t *counts, const uint32_t *surf_idxs,
                                             uint32_t n, uint32_t *out_order);
static uint32_t (*fa_test_sphase_pick_cpus)(int main_cpu, uint32_t max_w,
                                            int *out_cpus, uint32_t *out_same_l3_phys);
static int      (*fa_test_sphase_pool_run)(uint32_t n_threads, uint32_t n_tasks,
                                           TaskFn fn, void *ctx);
static void     (*fa_test_sphase_pool_shutdown)(void);

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "FAIL: %s\n", msg); failures++; } \
} while (0)

static double g_cb_last = -1.0;
static void mock_cb_emplace(void *cb, double *val) {
    (void)cb;
    g_cb_last = *val;
}

static void test_eligibility(void) {
    uint8_t surf[256];
    memset(surf, 0, sizeof(surf));
    CHECK(fa_test_sphase_eligible(NULL, 0x38, 0x40) == 0, "null surf rejected");
    CHECK(fa_test_sphase_eligible(surf, 0x38, 0x40) == 0, "no platform rejected");
    uintptr_t dummy_plat = 0x12345678ULL;
    memcpy(surf + 0x38, &dummy_plat, 8);
    CHECK(fa_test_sphase_eligible(surf, 0x38, 0x40) == 1, "platform + poll=0 accepted");
    uint16_t poll = 1U;
    memcpy(surf + 0x40, &poll, 2);
    CHECK(fa_test_sphase_eligible(surf, 0x38, 0x40) == 0, "platform + poll!=0 rejected");
}

static void test_slot_timing(void) {
    uint8_t entry[0x58];
    memset(entry, 0, sizeof(entry));
    double v = 2.5, cmax = 4.0, cmin = 1.0;
    uint32_t cnt = 7;
    memcpy(entry + 0x28, &v, 8);
    memcpy(entry + 0x38, &cmax, 8);
    memcpy(entry + 0x48, &cmin, 8);
    memcpy(entry + 0x50, &cnt, 4);

    fa_test_sphase_slot_prepare(entry, 1, mock_cb_emplace);
    double z = -1.0, pmax = 0.0, pmin = 0.0;
    memcpy(&z, entry + 0x28, 8);
    memcpy(&pmax, entry + 0x30, 8);
    memcpy(&cmax, entry + 0x38, 8);
    memcpy(&pmin, entry + 0x40, 8);
    memcpy(&cmin, entry + 0x48, 8);
    memcpy(&cnt, entry + 0x50, 4);
    CHECK(g_cb_last == 2.5, "cb received previous lastTime");
    CHECK(z == 0.0 && cnt == 0, "lastTime and count zeroed");
    CHECK(pmax == 4.0 && cmax == 0.0, "periodic max rotated");
    CHECK(pmin == 1.0 && cmin == 0.0, "periodic min rotated");

    fa_test_sphase_slot_finish(entry, 1500000ULL, 3U);
    memcpy(&z, entry + 0x28, 8);
    memcpy(&cmax, entry + 0x38, 8);
    memcpy(&cmin, entry + 0x48, 8);
    memcpy(&cnt, entry + 0x50, 4);
    CHECK(z == 1.5 && cmax == 1.5 && cmin == 1.5 && cnt == 3U, "finish sets ms/max/min/count");

    fa_test_sphase_slot_finish(entry, 500000ULL, 2U);
    memcpy(&cmax, entry + 0x38, 8);
    memcpy(&cmin, entry + 0x48, 8);
    CHECK(cmax == 1.5 && cmin == 0.5, "finish updates min without lowering max");
}

static uint64_t g_p2_seen_r14 = 0;
static uint64_t g_p2_seen_r13 = 0;
static void __attribute__((noinline)) record_p2(uint64_t r14, uint64_t r13) {
    g_p2_seen_r14 = r14;
    g_p2_seen_r13 = r13;
}

static void test_emitted_stubs(void) {
    uint8_t *page = (uint8_t *)mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(page != MAP_FAILED, "mmap RWX page");
    if (page == MAP_FAILED) return;

    // Synthetic entity object with fake fields at +0x128 and +0x130
    uint8_t ent[0x140];
    memset(ent, 0, sizeof(ent));
    uint64_t v14 = 0x1122334455667788ULL;
    uint64_t v13 = 0xaabbccddeeff0011ULL;
    memcpy(ent + 0x128, &v14, 8);
    memcpy(ent + 0x130, &v13, 8);

    // Build synthetic Phase 2 continuation: mov %r14,%rdi; mov %r13,%rsi; call record_p2; epilogue
    static const uint8_t orig7[7] = { 0x4d, 0x8b, 0xb2, 0x28, 0x01, 0x00, 0x00 }; // mov 0x128(%r10),%r14
    uint8_t *cont = page + 512;
    size_t co = 0;
    // mov 0x130(%r10), %r13
    const uint8_t m13[7] = { 0x4d, 0x8b, 0xaa, 0x30, 0x01, 0x00, 0x00 };
    memcpy(cont + co, m13, 7); co += 7;
    // mov %r14,%rdi; mov %r13,%rsi; movabs record_p2,%rax; call *%rax
    cont[co++] = 0x4c; cont[co++] = 0x89; cont[co++] = 0xf7;
    cont[co++] = 0x4c; cont[co++] = 0x89; cont[co++] = 0xee;
    cont[co++] = 0x48; cont[co++] = 0xb8;
    uintptr_t rfn = (uintptr_t)record_p2;
    memcpy(cont + co, &rfn, 8); co += 8;
    cont[co++] = 0xff; cont[co++] = 0xd0;
    // Epilogue matching frame_size = 0x1f8
    uint8_t *epi = cont + co;
    const uint8_t ep[18] = {
        0x48,0x81,0xc4,0xf8,0x01,0x00,0x00,
        0x5b,0x41,0x5c,0x41,0x5d,0x41,0x5e,0x41,0x5f,0x5d,0xc3
    };
    memcpy(epi, ep, 18);

    // Emit ac_p2_stub
    uint8_t *p2_stub = page;
    size_t p2_sz = fa_test_sphase_emit_ac_p2_stub(p2_stub, 256, 0x1f8U, orig7, 7, (uintptr_t)cont);
    CHECK(p2_sz > 0, "emit_ac_p2_stub succeeded");
    __builtin___clear_cache((char *)page, (char *)(page + 1024));

    g_p2_seen_r14 = 0; g_p2_seen_r13 = 0;
    ((EntFn)p2_stub)(ent);
    CHECK(g_p2_seen_r14 == v14 && g_p2_seen_r13 == v13, "p2_stub entered Phase 2 with r10=ent");

    // Test ac_p1_hook with flag=1 (early exit) and flag=0 (fallthrough to Phase 2)
    volatile uint8_t flag = 1;
    uint8_t *p1_hook = page + 1024;
    size_t p1_sz = fa_test_sphase_emit_ac_p1_hook(p1_hook, 256, &flag, orig7, 7,
                                                  (uintptr_t)cont, (uintptr_t)epi);
    CHECK(p1_sz > 0, "emit_ac_p1_hook succeeded");
    // Build small caller with matching frame calling p1_hook
    uint8_t *p1_entry = page + 1536;
    size_t eo = 0;
    const uint8_t pro[20] = {
        0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,
        0x48,0x81,0xec,0xf8,0x01,0x00,0x00
    };
    memcpy(p1_entry + eo, pro, 20); eo += 20;
    p1_entry[eo++] = 0x49; p1_entry[eo++] = 0x89; p1_entry[eo++] = 0xfa; // mov %rdi,%r10
    p1_entry[eo++] = 0x48; p1_entry[eo++] = 0xb8;
    uintptr_t haddr = (uintptr_t)p1_hook;
    memcpy(p1_entry + eo, &haddr, 8); eo += 8;
    p1_entry[eo++] = 0xff; p1_entry[eo++] = 0xe0;
    __builtin___clear_cache((char *)p1_hook, (char *)(page + 2048));

    g_p2_seen_r14 = 0; g_p2_seen_r13 = 0;
    flag = 1;
    ((EntFn)p1_entry)(ent);
    CHECK(g_p2_seen_r14 == 0 && g_p2_seen_r13 == 0, "p1_hook flag=1 skipped Phase 2");

    flag = 0;
    ((EntFn)p1_entry)(ent);
    CHECK(g_p2_seen_r14 == v14 && g_p2_seen_r13 == v13, "p1_hook flag=0 fell through to Phase 2");

    munmap(page, 4096);
}

typedef struct {
    uint64_t out[32];
    uint32_t seen[32];
    uint32_t iter;
} PoolTestCtx;

static void pool_test_task(void *ctx, uint32_t task_idx, uint32_t worker_id) {
    (void)worker_id;
    PoolTestCtx *pt = (PoolTestCtx *)ctx;
    __atomic_fetch_add(&pt->seen[task_idx], 1U, __ATOMIC_RELAXED);
    uint64_t x = (uint64_t)task_idx * 0x9e3779b97f4a7c15ULL + (uint64_t)pt->iter * 31ULL;
    for (int i = 0; i < 16; i++) {
        x = (x ^ (x >> 13)) * 0xbf58476d1ce4e5b9ULL;
    }
    pt->out[task_idx] = x;
}

static void test_sort_order(void) {
    const uint32_t counts[5]    = { 10, 200, 50, 200, 10 };
    const uint32_t surf_idxs[5] = {  7,  17,  3,   1,  2 };
    uint32_t order[5] = { 0 };
    fa_test_sphase_sort_order(counts, surf_idxs, 5U, order);
    // Expected: idx=3(200,s=1), idx=1(200,s=17), idx=2(50,s=3), idx=4(10,s=2), idx=0(10,s=7)
    CHECK(order[0] == 3U && order[1] == 1U && order[2] == 2U &&
          order[3] == 4U && order[4] == 0U, "sort_order desc count + asc surf_idx tie-break");
}

static void test_pick_cpus(void) {
    int cpus[7];
    uint32_t l3_phys = 0U;
    uint32_t got = fa_test_sphase_pick_cpus(0, 7U, cpus, &l3_phys);
    for (uint32_t i = 0; i < got; i++) {
        CHECK(cpus[i] != 0 && cpus[i] >= 0, "picked cpu excludes main_cpu");
        for (uint32_t j = i + 1U; j < got; j++) {
            CHECK(cpus[i] != cpus[j], "picked cpus have no duplicates");
        }
    }
}

static void test_worker_pool_determinism(void) {
    const uint32_t tcounts[4] = { 1U, 2U, 4U, 8U };
    uint64_t ref[32];
    memset(ref, 0, sizeof(ref));

    for (int ti = 0; ti < 4; ti++) {
        uint32_t nt = tcounts[ti];
        PoolTestCtx ctx;
        memset(&ctx, 0, sizeof(ctx));
        for (uint32_t it = 0; it < 100U; it++) {
            ctx.iter = it;
            memset(ctx.seen, 0, sizeof(ctx.seen));
            int ok = fa_test_sphase_pool_run(nt, 32U, pool_test_task, &ctx);
            CHECK(ok == 1, "pool_run succeeded");
            for (uint32_t k = 0; k < 32U; k++) {
                CHECK(ctx.seen[k] == 1U, "each task executed exactly once");
            }
            if (it == 99U) {
                if (ti == 0) {
                    memcpy(ref, ctx.out, sizeof(ref));
                } else {
                    CHECK(memcmp(ref, ctx.out, sizeof(ref)) == 0,
                          "worker pool output bit-identical across 1/2/4/8 threads");
                }
            }
        }
        fa_test_sphase_pool_shutdown();
    }
}

static void test_fork_safety(void) {
    PoolTestCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.iter = 7U;
    CHECK(fa_test_sphase_pool_run(2U, 32U, pool_test_task, &ctx) == 1, "parent pre-fork pool_run");
    pid_t pid = fork();
    CHECK(pid >= 0, "fork succeeded");
    if (pid == 0) {
        PoolTestCtx cctx;
        memset(&cctx, 0, sizeof(cctx));
        cctx.iter = 7U;
        if (!fa_test_sphase_pool_run(2U, 32U, pool_test_task, &cctx)) _exit(2);
        fa_test_sphase_pool_shutdown();
        _exit(memcmp(ctx.out, cctx.out, sizeof(ctx.out)) == 0 ? 0 : 3);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "forked child ran pool cleanly with matching output");
    memset(ctx.seen, 0, sizeof(ctx.seen));
    CHECK(fa_test_sphase_pool_run(2U, 32U, pool_test_task, &ctx) == 1, "parent post-fork pool_run");
    fa_test_sphase_pool_shutdown();
}

int main(void) {
    fa_test_sphase_eligible = dlsym(RTLD_DEFAULT, "fa_test_sphase_eligible");
    fa_test_sphase_slot_prepare = dlsym(RTLD_DEFAULT, "fa_test_sphase_slot_prepare");
    fa_test_sphase_slot_finish = dlsym(RTLD_DEFAULT, "fa_test_sphase_slot_finish");
    fa_test_sphase_emit_ac_p1_hook = dlsym(RTLD_DEFAULT, "fa_test_sphase_emit_ac_p1_hook");
    fa_test_sphase_emit_ac_p2_stub = dlsym(RTLD_DEFAULT, "fa_test_sphase_emit_ac_p2_stub");
    fa_test_sphase_sort_order = dlsym(RTLD_DEFAULT, "fa_test_sphase_sort_order");
    fa_test_sphase_pick_cpus = dlsym(RTLD_DEFAULT, "fa_test_sphase_pick_cpus");
    fa_test_sphase_pool_run = dlsym(RTLD_DEFAULT, "fa_test_sphase_pool_run");
    fa_test_sphase_pool_shutdown = dlsym(RTLD_DEFAULT, "fa_test_sphase_pool_shutdown");
    if (!fa_test_sphase_eligible || !fa_test_sphase_slot_prepare ||
        !fa_test_sphase_slot_finish || !fa_test_sphase_emit_ac_p1_hook ||
        !fa_test_sphase_emit_ac_p2_stub || !fa_test_sphase_sort_order ||
        !fa_test_sphase_pick_cpus || !fa_test_sphase_pool_run ||
        !fa_test_sphase_pool_shutdown) {
        fprintf(stderr, "FAIL: missing fa_test_sphase_* symbols (run under LD_PRELOAD=libfa_test.so)\n");
        return 1;
    }
    test_eligibility();
    test_slot_timing();
    test_emitted_stubs();
    test_sort_order();
    test_pick_cpus();
    test_worker_pool_determinism();
    test_fork_safety();
    if (failures == 0) printf("surface_phase: OK\n");
    return failures ? 1 : 0;
}
