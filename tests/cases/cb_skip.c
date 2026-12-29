#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define INS_SIZE 568U
#define INS_DELTA (-512)

typedef void (*setup_fn)(uintptr_t, int32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                         uint32_t, uint32_t, uint32_t, int);
typedef void (*mark_dirty_fn)(void);
typedef void (*prep_fn)(void *, uint64_t, int);
typedef int  (*classify_fn)(const void *, uint64_t);
typedef uint32_t (*u32_fn)(void);
typedef uint64_t (*u64_fn)(void);
typedef void **(*ptr_fn)(void);
typedef uint8_t *(*u8p_fn)(void);

typedef struct {
    void *pad[5];
    void **begin;     // +0x28 (arbitrary test offset)
    void **end;       // +0x30
    uint64_t tick;    // +0x38
    uint64_t atomic;  // +0x40
    void *mt_out;     // +0x48
} FakeCbm;

static void init_ins_quiet(uint8_t *b, uintptr_t ins_vt, uint8_t *rnet, uint8_t *gnet,
                           int has_rwire, int has_gwire, uint64_t last_tick) {
    memset(b, 0, INS_SIZE);
    uintptr_t *sec_vt = (uintptr_t *)(b + 512);
    *sec_vt = ins_vt;
    b[0x11]  = 1U; // active
    b[0x1b8] = (has_rwire || has_gwire) ? 1U : 0U;
    b[0x1f8] = 0U; // no logistics
    b[0x20e] = 0U; // no read hand
    b[0x20c] = 0U; // no reval
    b[0x1d9] = 0U; // not dirty
    b[0x29]  = rnet ? 1U : 0U;
    b[0x2a]  = gnet ? 1U : 0U;
    if (has_rwire) {
        uint64_t a = 1, z = 2;
        memcpy(b + 0x98, &a, 8);
        memcpy(b + 0xa0, &z, 8);
    }
    if (has_gwire) {
        uint64_t a = 3, z = 4;
        memcpy(b + 0x120, &a, 8);
        memcpy(b + 0x128, &z, 8);
    }
    memcpy(b + 0xb8, &rnet, 8);
    memcpy(b + 0x140, &gnet, 8);
    memcpy(b + 0x160, &last_tick, 8);
    if (has_rwire || has_gwire) {
        b[0x1d8] = 1U;
        b[0x1f9] = 2U; // 1 + cond
    } else {
        b[0x1f9] = 0U;
    }
}

static int check(int cond, const char *msg) {
    if (!cond) {
        fprintf(stderr, "FAIL cb_skip: %s\n", msg);
        return 1;
    }
    return 0;
}

int main(void) {
    void *h = dlopen(NULL, RTLD_NOW);
    setup_fn      setup      = (setup_fn)dlsym(h, "fa_test_cb_skip_setup");
    mark_dirty_fn mark_dirty = (mark_dirty_fn)dlsym(h, "fa_test_cb_skip_mark_dirty");
    prep_fn       prep       = (prep_fn)dlsym(h, "fa_test_cb_skip_prepare");
    classify_fn   classify   = (classify_fn)dlsym(h, "fa_test_cb_skip_classify");
    u32_fn        n_always   = (u32_fn)dlsym(h, "fa_test_cb_skip_n_always");
    u32_fn        n_woken    = (u32_fn)dlsym(h, "fa_test_cb_skip_n_woken");
    u32_fn        n_run      = (u32_fn)dlsym(h, "fa_test_cb_skip_n_run");
    u32_fn        n_nowire   = (u32_fn)dlsym(h, "fa_test_cb_skip_n_nowire");
    u64_fn        rebuilds   = (u64_fn)dlsym(h, "fa_test_cb_skip_rebuilds");
    ptr_fn        run_ptr    = (ptr_fn)dlsym(h, "fa_test_cb_skip_run_ptr");
    u8p_fn        flags_ptr  = (u8p_fn)dlsym(h, "fa_test_cb_skip_flags");

    if (!setup || !mark_dirty || !prep || !classify) {
        fprintf(stderr, "SKIP cb_skip: test hooks not present\n");
        return 0;
    }

    int fail = 0;
    uintptr_t fake_ins_vt   = 0x12345678ULL;
    uintptr_t fake_other_vt = 0x87654321ULL;
    setup(fake_ins_vt, INS_DELTA, 0x28, 0x30, 0x38, 0x40, 0x48, 0x38, 1, 3);

    uint8_t netA[64], netB[64];
    memset(netA, 0, sizeof(netA));
    memset(netB, 0, sizeof(netB));

    enum { N = 80 };
    uint8_t objs[N][INS_SIZE];
    void *ptrs[N];

    for (int i = 0; i < N; i++) {
        ptrs[i] = objs[i] + 512;
        if (i < 20) {
            init_ins_quiet(objs[i], fake_ins_vt, netA, NULL, 1, 0, 10);
        } else if (i < 40) {
            init_ins_quiet(objs[i], fake_ins_vt, NULL, netB, 0, 1, 10);
        } else if (i < 50) {
            // dual wire on netA + netB
            init_ins_quiet(objs[i], fake_ins_vt, netA, netB, 1, 1, 10);
        } else if (i < 55) {
            // same net on both wires (must not duplicate on wake)
            init_ins_quiet(objs[i], fake_ins_vt, netA, netA, 1, 1, 10);
        } else if (i < 60) {
            // no-wire quiet
            init_ins_quiet(objs[i], fake_ins_vt, NULL, NULL, 0, 0, 0);
        } else if (i == 60) {
            // non-inserter CB
            init_ins_quiet(objs[i], fake_other_vt, netA, NULL, 1, 0, 10);
        } else if (i == 61) {
            // hand read -> always
            init_ins_quiet(objs[i], fake_ins_vt, netA, NULL, 1, 0, 10);
            objs[i][0x20e] = 1U;
        } else if (i == 62) {
            // logistics -> always
            init_ins_quiet(objs[i], fake_ins_vt, netA, NULL, 1, 0, 10);
            objs[i][0x1f8] = 1U;
        } else if (i == 63) {
            // recent last_tick = 99 at map_tick = 100 -> always until tick 101
            init_ins_quiet(objs[i], fake_ins_vt, netA, NULL, 1, 0, 99);
        } else {
            // quiet on netA
            init_ins_quiet(objs[i], fake_ins_vt, netA, NULL, 1, 0, 10);
        }
    }

    fail |= check(classify(ptrs[0], 100) == 1, "single red quiet eligible");
    fail |= check(classify(ptrs[25], 100) == 1, "single green quiet eligible");
    fail |= check(classify(ptrs[45], 100) == 1, "dual wire quiet eligible");
    fail |= check(classify(ptrs[52], 100) == 1, "same-net dual wire eligible");
    fail |= check(classify(ptrs[56], 100) == 1, "no-wire quiet eligible");
    fail |= check(classify(ptrs[60], 100) == 0, "non-inserter rejected");
    fail |= check(classify(ptrs[61], 100) == 0, "hand_read rejected");
    fail |= check(classify(ptrs[62], 100) == 0, "logistics rejected");
    fail |= check(classify(ptrs[63], 100) == 0, "recent last_tick rejected at t=100");
    fail |= check(classify(ptrs[63], 101) == 1, "recent last_tick settles at t=101");

    // nocirc with stale 0x1d9==1 and nowire with stale 0x20c==1 remain eligible
    {
        uint8_t nc[INS_SIZE], nw[INS_SIZE];
        init_ins_quiet(nc, fake_ins_vt, netA, NULL, 1, 0, 10);
        nc[0x1b8] = 0U;
        nc[0x1f9] = 0U;
        nc[0x1d9] = 1U;
        fail |= check(classify(nc + 512, 100) == 1, "nocirc with 0x1d9==1 eligible");

        init_ins_quiet(nw, fake_ins_vt, NULL, NULL, 0, 0, 0);
        nw[0x20c] = 1U;
        fail |= check(classify(nw + 512, 100) == 1, "nowire with 0x20c==1 eligible");
    }

    FakeCbm cbm;
    memset(&cbm, 0, sizeof(cbm));
    cbm.begin = ptrs;
    cbm.end   = ptrs + N;

    // Mode 3: tick 100, neither net changed -> only 4 always items run
    prep(&cbm, 100, 3);
    fail |= check(rebuilds() == 1, "initial rebuild");
    fail |= check(n_always() == 4, "4 always items at t=100");
    fail |= check(n_nowire() == 5, "5 nowire items");
    fail |= check(n_woken() == 0, "0 woken when nets quiet");
    fail |= check(n_run() == 4, "4 run items");

    // Tick 101: settle item 63 should trigger rebuild (always drops 4 -> 3)
    prep(&cbm, 101, 3);
    fail |= check(rebuilds() == 2, "settle triggers rebuild at t=101");
    fail |= check(n_always() == 3, "3 always items after settle");

    // Tick 102: netA dirty -> wakes 20 (0..19) + 10 (dual 40..49) + 5 (same 50..54) + 17 (63..79) = 52
    netA[0x28] = 1U;
    prep(&cbm, 102, 3);
    fail |= check(rebuilds() == 2, "no rebuild on net change");
    fail |= check(n_woken() == 52, "netA wakes 52 unique items (no same-net dup)");
    fail |= check(n_run() == 55, "52 woken + 3 always = 55");

    // Verify strictly ascending original index order in Mode 3 merged output
    void **rp = run_ptr();
    int prev = -1;
    for (uint32_t k = 0; k < n_run(); k++) {
        int idx = -1;
        for (int i = 0; i < N; i++) {
            if (ptrs[i] == rp[k]) { idx = i; break; }
        }
        fail |= check(idx > prev, "mode 3 merged order strictly ascending");
        prev = idx;
    }

    // Dirty flag invalidation forces rebuild
    netA[0x28] = 0U;
    mark_dirty();
    prep(&cbm, 103, 3);
    fail |= check(rebuilds() == 3, "mark_dirty triggers rebuild");

    // Mode 2 skip_flags check
    setup(fake_ins_vt, INS_DELTA, 0x28, 0x30, 0x38, 0x40, 0x48, 0x38, 1, 2);
    netB[0x28] = 1U;
    prep(&cbm, 200, 2);
    uint8_t *sf = flags_ptr();
    fail |= check(sf != NULL, "mode 2 allocates skip_flags");
    if (sf) {
        fail |= check(sf[0] == 1U, "netA quiet flagged skipped");
        fail |= check(sf[25] == 0U, "netB active NOT skipped");
        fail |= check(sf[45] == 0U, "dual netB active NOT skipped");
        fail |= check(sf[56] == 1U, "nowire flagged skipped");
        fail |= check(sf[60] == 0U, "non-inserter NOT skipped");
    }

    if (!fail) printf("PASS cb_skip\n");
    return fail;
}
