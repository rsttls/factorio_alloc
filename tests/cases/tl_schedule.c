#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

typedef struct __attribute__((aligned(64))) {
    uintptr_t published_owner;
    uint32_t  H;
    uint32_t  P;
    uint32_t  S;
    uint32_t  W;
    uintptr_t bank_boundary;
    uint64_t  bank_stride;
    uint32_t  promoted[256];
    uint32_t  rest[256];
} TestTlLivePlan;

typedef struct {
    uintptr_t prep_addr; size_t prep_len;
    uintptr_t upd_addr;  size_t upd_len;
    uintptr_t fin_addr;  size_t fin_len;
    uintptr_t out_fin_addr; size_t out_fin_len;
    uintptr_t dispatch_addr; size_t dispatch_len;
    uintptr_t vec_resize_addr; size_t vec_resize_len;
    uintptr_t mt_runner_addr; size_t mt_runner_len;
    uintptr_t mt_runner_prep_ret;
    uintptr_t mt_task_addr; size_t mt_task_len;
    uintptr_t st_runner_addr; size_t st_runner_len;
    uintptr_t vptr_mgr;
    uintptr_t vptr_ctx;
    uint8_t   prep_steal, upd_steal, fin_steal;
    uintptr_t select_addr, select_resume;
    uint8_t   select_len, select_orig[24];
    uintptr_t post_addr, post_resume;
    uint8_t   post_len, post_orig[16];
    uint32_t  mgr_map_off, mgr_all_cnt_off, mgr_act_beg_off, mgr_act_end_off, mgr_act_cap_off;
    uint32_t  mgr_common_ctx_off, mgr_req_cnt_off, mgr_remerge_off, mgr_upd_in_prog_off;
    uint32_t  mgr_out_beg_off, mgr_out_end_off, mgr_out_cap_off, mgr_claim_off;
    uint32_t  map_tick_off;
    uint32_t  grp_ctx_off, grp_mgr_off, grp_all_cnt_off, grp_all_sent_off;
    uint32_t  grp_order_off, grp_dirty_off, grp_act_cnt_off, grp_act_sent_off, grp_cursor_off;
    uint32_t  line_all_hook_off, line_act_hook_off, line_grp_off;
    uint32_t  line_out_conn_off, line_in_conn_off, line_out_split_off, line_in_split_off;
    uint32_t  line_side_beg_off, line_side_end_off;
    uint32_t  out_stride, out_act_beg_off, out_act_end_off, out_fin_cnt_off;
    uint32_t  out_pair_beg_off, out_pair_end_off, action_stride, pair_stride;
    int32_t   slot_ctx_vptr, slot_out_ptr, slot_mgr_ptr;
    uint8_t   valid, build_id_ok, fail_step;
} TestTlInfo;

typedef int (*BuildPlanFn)(uintptr_t mgr, const uint8_t *const *A, uint64_t N, uint32_t W,
                           uint32_t win_cap, uint32_t thresh, const TestTlInfo *info,
                           TestTlLivePlan *out_plan, uint32_t *out_reason);
typedef void (*SelectFn)(const TestTlLivePlan *p, uint64_t q, uint32_t w,
                         uint32_t *out_idx, uint32_t *out_bank);
typedef uintptr_t (*EmitStubFn)(uint8_t *buf, size_t cap, const TestTlLivePlan *plan,
                                const uint8_t *select_orig, size_t select_len,
                                uintptr_t select_resume);

static void init_info(TestTlInfo *in) {
    memset(in, 0, sizeof(*in));
    in->mgr_common_ctx_off = 0x40U;
    in->grp_ctx_off        = 0x10U;
    in->grp_mgr_off        = 0x18U;
    in->grp_all_cnt_off    = 0x20U;
    in->grp_order_off      = 0x38U;
    in->grp_act_cnt_off    = 0x40U;
    in->grp_act_sent_off   = 0x48U;
    in->grp_cursor_off     = 0x58U;
    in->out_stride         = 0x38U;
}

typedef struct {
    uint8_t data[128];
} FakeGroup;

static void init_group(FakeGroup *g, uintptr_t mgr, uint32_t idx, uint64_t act, uint64_t tot) {
    memset(g, 0, sizeof(*g));
    uintptr_t ctx = mgr + 0x40U;
    uintptr_t dummy_node = (uintptr_t)g + 0x60U;
    memcpy(g->data + 0x10, &ctx, 8);
    memcpy(g->data + 0x18, &mgr, 8);
    memcpy(g->data + 0x20, &tot, 8);
    memcpy(g->data + 0x38, &idx, 4);
    memcpy(g->data + 0x40, &act, 8);
    memcpy(g->data + 0x48, &dummy_node, 8);
    memcpy(g->data + 0x50, &dummy_node, 8);
}

static void test_planner_and_algebra(BuildPlanFn build_fn, SelectFn sel_fn) {
    TestTlInfo in;
    init_info(&in);
    uintptr_t mgr = 0x100000ULL;

    // Edge cases: W=0,1,64,65, N around 4W
    static FakeGroup grps[600];
    static const uint8_t *ptrs[600];
    for (uint32_t i = 0; i < 600; i++) {
        init_group(&grps[i], mgr, i, 10, 20);
        ptrs[i] = grps[i].data;
    }
    TestTlLivePlan plan;
    uint32_t reason = 0;
    assert(!build_fn(mgr, ptrs, 16, 0, 256, 64, &in, &plan, &reason) && reason == 1);
    assert(!build_fn(mgr, ptrs, 16, 1, 256, 64, &in, &plan, &reason) && reason == 1);
    assert(!build_fn(mgr, ptrs, 300, 65, 256, 64, &in, &plan, &reason) && reason == 1);
    assert(!build_fn(mgr, ptrs, 7, 2, 256, 64, &in, &plan, &reason) && reason == 2);
    assert(!build_fn(mgr, ptrs, 8, 2, 256, 64, &in, &plan, &reason) && reason == 3); // no heavy

    // Heavy groups in suffix (N=10, W=2, P=5, heavy={7,9})
    init_group(&grps[7], mgr, 7, 64, 100);
    init_group(&grps[9], mgr, 9, 100, 100);
    assert(build_fn(mgr, ptrs, 10, 2, 256, 64, &in, &plan, &reason) && reason == 0);
    assert(plan.H == 2 && plan.P == 5 && plan.S == 5);
    assert(plan.promoted[0] == 7 && plan.promoted[1] == 9);

    // Check permutation bijection & strict per-bank monotonicity for arbitrary worker assignment
    uint8_t seen[10] = {0};
    uint32_t last_key[4];
    uint8_t has_key[4] = {0};
    for (uint32_t q = 0; q < 10; q++) {
        uint32_t idx = 0, bank = 0;
        uint32_t w = (q == 0 || q == 1 || q == 4) ? 0U : 1U;
        sel_fn(&plan, q, w, &idx, &bank);
        assert(idx < 10 && !seen[idx]);
        seen[idx] = 1;
        assert(bank < 4);
        if (has_key[bank]) assert(idx > last_key[bank]);
        last_key[bank] = idx;
        has_key[bank] = 1;
    }

    // Too many heavy (H = W + 1)
    init_group(&grps[8], mgr, 8, 65, 100);
    assert(!build_fn(mgr, ptrs, 10, 2, 256, 64, &in, &plan, &reason) && reason == 4);
    init_group(&grps[8], mgr, 8, 63, 100);
    assert(build_fn(mgr, ptrs, 10, 2, 256, 64, &in, &plan, &reason) && reason == 0);

    // Invalid group guards: active > total, cursor != 0, order != i
    init_group(&grps[6], mgr, 6, 50, 40);
    assert(!build_fn(mgr, ptrs, 10, 2, 256, 64, &in, &plan, &reason) && reason == 5);
    init_group(&grps[6], mgr, 6, 10, 40);
    uintptr_t cur = 0x1234;
    memcpy(grps[6].data + 0x58, &cur, 8);
    assert(!build_fn(mgr, ptrs, 10, 2, 256, 64, &in, &plan, &reason) && reason == 5);
    cur = 0;
    memcpy(grps[6].data + 0x58, &cur, 8);
    uint32_t bad_ord = 99;
    memcpy(grps[6].data + 0x38, &bad_ord, 4);
    assert(!build_fn(mgr, ptrs, 10, 2, 256, 64, &in, &plan, &reason) && reason == 5);
}

static void test_random_algebra(BuildPlanFn build_fn, SelectFn sel_fn) {
    TestTlInfo in;
    init_info(&in);
    uintptr_t mgr = 0x200000ULL;
    static FakeGroup grps[520];
    static const uint8_t *ptrs[520];
    uint64_t rng = 0x62128ULL;
    for (int t = 0; t < 2000; t++) {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        uint32_t W = (uint32_t)(2 + ((rng >> 32) % 16));
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        uint32_t N = 4U * W + (uint32_t)((rng >> 32) % 300U);
        if (N > 520U) N = 520U;
        for (uint32_t i = 0; i < N; i++) {
            rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
            uint64_t act = ((rng >> 48) < 128) ? (64 + (rng & 63)) : (1 + (rng & 31));
            init_group(&grps[i], mgr, i, act, act + 10);
            ptrs[i] = grps[i].data;
        }
        TestTlLivePlan plan;
        uint32_t reason = 0;
        if (!build_fn(mgr, ptrs, N, W, 256, 64, &in, &plan, &reason)) continue;
        uint8_t seen[520];
        memset(seen, 0, N);
        uint32_t last_k[64];
        uint8_t has_k[64];
        memset(has_k, 0, 2U * W);
        for (uint32_t q = 0; q < N; q++) {
            rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
            uint32_t w = (uint32_t)((rng >> 32) % W);
            uint32_t idx = 0, bank = 0;
            sel_fn(&plan, q, w, &idx, &bank);
            assert(idx < N && !seen[idx]);
            seen[idx] = 1;
            assert(bank < 2U * W);
            if (has_k[bank]) assert(idx > last_k[bank]);
            last_k[bank] = idx;
            has_k[bank] = 1;
        }
    }
}

static void test_live_stub_emission(EmitStubFn emit_fn) {
    uint8_t *page = (uint8_t *)mmap(NULL, 4096U, PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(page != MAP_FAILED);
    static const uint8_t orig[16] = {
        0x4c,0x8b,0x2c,0xc1,0x4d,0x8b,0x65,0x10,
        0x49,0x8b,0x45,0x48,0x48,0x8d,0x4d,0xc0
    };
    TestTlLivePlan plan;
    memset(&plan, 0, sizeof(plan));
    uintptr_t stub = emit_fn(page, 4096U, &plan, orig, 16, 0xdeadbeefULL);
    assert(stub != 0);
    munmap(page, 4096U);
}

int main(void) {
    void *h = dlopen(NULL, RTLD_NOW);
    BuildPlanFn build_fn = (BuildPlanFn)dlsym(h, "fa_test_tl_build_plan");
    SelectFn    sel_fn   = (SelectFn)dlsym(h, "fa_test_tl_select");
    EmitStubFn  emit_fn  = (EmitStubFn)dlsym(h, "fa_test_tl_emit_live_stub");
    if (!build_fn || !sel_fn || !emit_fn) {
        fprintf(stderr, "tl_schedule: test hooks not exported (run with libfa_test.so)\n");
        return 1;
    }
    test_planner_and_algebra(build_fn, sel_fn);
    test_random_algebra(build_fn, sel_fn);
    test_live_stub_emission(emit_fn);
    printf("tl_schedule: PASS\n");
    return 0;
}
