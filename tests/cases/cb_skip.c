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

typedef void (*reg_cls_fn)(uint8_t, uintptr_t, int32_t, uint16_t);
typedef void (*set_es_fn)(uintptr_t, uintptr_t);
typedef void (*drain_fn)(void);

static void init_comb(uint8_t *b, uintptr_t vt, uint8_t *rnet, uint8_t *gnet,
                      uint8_t *ent, uint64_t last_tick) {
    memset(b, 0, 864);
    *(uintptr_t *)(b + 24) = vt;
    memcpy(b + 0x8, &ent, 8);
    b[0x31] = rnet ? 1U : 0U;
    b[0x32] = gnet ? 1U : 0U;
    memcpy(b + 0xc0, &rnet, 8);
    memcpy(b + 0x148, &gnet, 8);
    memcpy(b + 0x168, &last_tick, 8);
}

static int test_extended_classes(void *h) {
    setup_fn   setup   = (setup_fn)dlsym(h, "fa_test_cb_skip_setup");
    reg_cls_fn reg_cls = (reg_cls_fn)dlsym(h, "fa_test_cb_skip_register_class");
    set_es_fn  set_es  = (set_es_fn)dlsym(h, "fa_test_cb_skip_set_es");
    drain_fn   drain   = (drain_fn)dlsym(h, "fa_test_cb_skip_drain");
    prep_fn    prep    = (prep_fn)dlsym(h, "fa_test_cb_skip_prepare");
    classify_fn classify = (classify_fn)dlsym(h, "fa_test_cb_skip_classify");
    u32_fn     n_always = (u32_fn)dlsym(h, "fa_test_cb_skip_n_always");
    u32_fn     n_woken  = (u32_fn)dlsym(h, "fa_test_cb_skip_n_woken");
    if (!reg_cls || !set_es || !drain) return 0;

    int fail = 0;
    const uintptr_t vt_ins = 0x1000, vt_dec = 0x1001, vt_ari = 0x1002;
    const uintptr_t vt_asm = 0x1003, vt_agt = 0x1004, vt_belt = 0x1005;
    const uintptr_t vt_fur = 0x1006, vt_ac = 0x1007, vt_lamp = 0x1008;
    const uintptr_t vt_drill = 0x1009, vt_disp = 0x100a, vt_logi = 0x100b;
    const uintptr_t vt_elec = 0x2001, vt_void = 0x2002;

    setup(vt_ins, -512, 0x28, 0x30, 0x38, 0x40, 0x48, 0x38, 1, 1);
    reg_cls(1, vt_dec, -24, 856);
    reg_cls(2, vt_ari, -24, 800);
    reg_cls(3, vt_asm, -512, 664);
    reg_cls(4, vt_agt, -512, 608);
    reg_cls(5, vt_belt, -512, 576);
    reg_cls(6, vt_fur, -512, 608);
    reg_cls(7, vt_ac, -512, 576);
    reg_cls(8, vt_lamp, -512, 584);
    reg_cls(9, vt_drill, -512, 560);
    reg_cls(10, vt_disp, -360, 408);
    reg_cls(11, vt_logi, -376, 424);
    set_es(vt_elec, vt_void);

    uint8_t netA[64], proto[0x730], es_el[64], es_el_low[64], es_vd[64], ent_el[0xc8], ent_el_low[0xc8], ent_vd[0xc8];
    memset(netA, 0, sizeof(netA));
    memset(proto, 0, sizeof(proto));
    memset(es_el, 0, sizeof(es_el));
    memset(es_el_low, 0, sizeof(es_el_low));
    memset(es_vd, 0, sizeof(es_vd));
    memset(ent_el, 0, sizeof(ent_el));
    memset(ent_el_low, 0, sizeof(ent_el_low));
    memset(ent_vd, 0, sizeof(ent_vd));

    double usage = 16.0, e_ok = 100.0, e_low = 5.0;
    memcpy(proto + 0x718, &usage, 8);
    *(uintptr_t *)es_el = vt_elec;
    memcpy(es_el + 0x20, &e_ok, 8);
    *(uintptr_t *)es_el_low = vt_elec;
    memcpy(es_el_low + 0x20, &e_low, 8);
    *(uintptr_t *)es_vd = vt_void;

    uint8_t *pp = proto, *pel = es_el, *plow = es_el_low, *pvd = es_vd;
    memcpy(ent_el + 0x48, &pp, 8);     memcpy(ent_el + 0xb8, &pel, 8);
    memcpy(ent_el_low + 0x48, &pp, 8); memcpy(ent_el_low + 0xb8, &plow, 8);
    memcpy(ent_vd + 0x48, &pp, 8);     memcpy(ent_vd + 0xb8, &pvd, 8);

    // Individual subclass eligibility checks
    uint8_t b[864] = {0};
    init_ins_quiet(b, vt_asm, netA, NULL, 1, 0, 10);
    fail |= check(classify(b + 512, 100) == 1, "asm quiet eligible");
    b[0x219] = 1; fail |= check(classify(b + 512, 100) == 0, "asm readContents rejected"); b[0x219] = 0;
    b[0x218] = 1; fail |= check(classify(b + 512, 100) == 0, "asm setRecipe rejected");

    init_ins_quiet(b, vt_agt, netA, NULL, 1, 0, 10);
    fail |= check(classify(b + 512, 100) == 1, "agt quiet eligible");
    b[0x20c] = 1; fail |= check(classify(b + 512, 100) == 0, "agt readContents rejected");

    init_ins_quiet(b, vt_belt, netA, NULL, 1, 0, 10);
    fail |= check(classify(b + 512, 100) == 1, "belt quiet eligible");
    b[0x218] = 2; fail |= check(classify(b + 512, 100) == 0, "belt LED timer rejected"); b[0x218] = 0;
    b[0x20c] = 1; fail |= check(classify(b + 512, 100) == 0, "belt readContents rejected");

    init_ins_quiet(b, vt_fur, netA, NULL, 1, 0, 10);
    fail |= check(classify(b + 512, 100) == 1, "fur quiet eligible");
    b[0x20e] = 1; fail |= check(classify(b + 512, 100) == 0, "fur readWorking rejected");

    init_ins_quiet(b, vt_ac, netA, NULL, 1, 0, 10);
    fail |= check(classify(b + 512, 100) == 1, "ac quiet eligible");
    b[0x20d] = 1; fail |= check(classify(b + 512, 100) == 0, "ac readContents rejected");

    init_ins_quiet(b, vt_lamp, netA, NULL, 1, 0, 10);
    fail |= check(classify(b + 512, 100) == 1, "lamp quiet eligible");
    b[0x20c] = 1; fail |= check(classify(b + 512, 100) == 0, "lamp dirty 0x20c rejected");

    init_ins_quiet(b, vt_drill, netA, NULL, 1, 0, 10);
    fail |= check(classify(b + 512, 100) == 1, "drill quiet eligible");
    b[0x20d] = 1; fail |= check(classify(b + 512, 100) == 0, "drill readResources rejected");

    memset(b, 0, 424); *(uintptr_t *)(b + 360) = vt_disp;
    b[0x29] = 1; memcpy(b + 0xb8, &netA, 8); { uint64_t lt = 10; memcpy(b + 0x160, &lt, 8); }
    fail |= check(classify(b + 360, 100) == 1, "disp quiet eligible");
    b[0x190] = 1; fail |= check(classify(b + 360, 100) == 0, "disp dirty 0x190 rejected");

    memset(b, 0, 424); *(uintptr_t *)(b + 376) = vt_logi;
    b[0x29] = 1; memcpy(b + 0xb8, &netA, 8); { uint64_t lt = 10; memcpy(b + 0x160, &lt, 8); }
    fail |= check(classify(b + 376, 100) == 1, "logi quiet eligible");
    b[0x1a2] = 1; fail |= check(classify(b + 376, 100) == 0, "logi dirty 0x1a2 rejected");

    // Combinator drain + settle carryover test (N = 64)
    static uint8_t combs[64][864];
    void *cptrs[64];
    for (int i = 0; i < 64; i++) {
        if (i == 0) init_comb(combs[i], vt_dec, netA, NULL, ent_el, 10);
        else if (i == 1) init_comb(combs[i], vt_ari, netA, NULL, ent_el_low, 10);
        else init_comb(combs[i], vt_dec, NULL, NULL, ent_vd, 10);
        cptrs[i] = combs[i] + 24;
    }
    FakeCbm cbm;
    memset(&cbm, 0, sizeof(cbm));
    cbm.begin = cptrs;
    cbm.end   = cptrs + 64;

    // Tick 100: quiet -> all 64 eligible, drain subtracts 16 from es_el (100->84) and skips es_el_low (5)
    prep(&cbm, 100, 1);
    fail |= check(n_always() == 0 && n_woken() == 0, "comb quiet at t=100");
    drain();
    double e_after = 0.0, e_low_after = 0.0;
    memcpy(&e_after, es_el + 0x20, 8);
    memcpy(&e_low_after, es_el_low + 0x20, 8);
    fail |= check(e_after == 84.0, "comb powered drain 100->84");
    fail |= check(e_low_after == 5.0, "comb unpowered unchanged at 5");

    // Tick 101: netA dirty -> wakes combs 0 and 1; simulate comb 0 staying dirty (0x2d8=1)
    netA[0x28] = 1;
    prep(&cbm, 101, 1);
    fail |= check(n_woken() == 2, "netA wakes 2 combinators");
    drain();
    memcpy(&e_after, es_el + 0x20, 8);
    fail |= check(e_after == 84.0, "woken comb NOT drained by fast-drain");
    combs[0][0x2d8] = 1;

    // Tick 102: netA quiet again, but comb 0 has 0x2d8=1 -> kept awake by settle carryover!
    netA[0x28] = 0;
    prep(&cbm, 102, 1);
    fail |= check(n_woken() == 1, "comb 0 stays woken via settle carryover");
    combs[0][0x2d8] = 0;

    // Tick 103: comb 0 settled -> back to sleep
    prep(&cbm, 103, 1);
    fail |= check(n_woken() == 0, "comb 0 returns to sleep after settle");
    return fail;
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

    // FA_CB_PREP: the bitmap gives the same list as the sort and merge, for
    // every combination of changed networks, on a rebuild tick and after it.
    void (*cb_prep)(int) = (void (*)(int))dlsym(h, "fa_test_cb_prep");
    u64_fn prep_ticks = (u64_fn)dlsym(h, "fa_test_cb_prep_ticks");
    u64_fn prep_bad   = (u64_fn)dlsym(h, "fa_test_cb_prep_bad");
    fail |= check(cb_prep && prep_ticks && prep_bad, "FA_CB_PREP hooks");
    if (!fail) {
        uint64_t tick = 1000U;
        for (int pat = 0; pat < 4; pat++) {
            void *want[2][N];
            uint32_t want_n[2];
            for (int m = 0; m <= 2; m++) {
                cb_prep(m);
                for (int k = 0; k < 2; k++) {
                    netA[0x28] = (uint8_t)(k ? pat & 1 : 1);
                    netB[0x28] = (uint8_t)(k ? pat >> 1 : 1);
                    prep(&cbm, ++tick, 3);
                    if (m == 0) {
                        want_n[k] = n_run();
                        memcpy(want[k], run_ptr(), want_n[k] * sizeof(void *));
                    }
                    fail |= check(n_run() == want_n[k] &&
                                  memcmp(want[k], run_ptr(), want_n[k] * sizeof(void *)) == 0,
                                  "FA_CB_PREP list equals sort and merge");
                }
                tick += 10U;
            }
        }
        fail |= check(prep_ticks() == 14U, "FA_CB_PREP ran on every tick with woken items");
        fail |= check(prep_bad() == 0U, "FA_CB_PREP no fallback and no mismatch");
        cb_prep(0);
        netA[0x28] = netB[0x28] = 0U;
    }

    // Mode 2 skip_flags check
    setup(fake_ins_vt, INS_DELTA, 0x28, 0x30, 0x38, 0x40, 0x48, 0x38, 1, 2);
    netB[0x28] = 1U;
    prep(&cbm, 200, 2);
    uint8_t *sf = flags_ptr();
    fail |= check(sf != NULL, "mode 2 allocates skip_flags");
    if (sf) {
        fail |= check(sf[0] == 1U, "netA quiet flagged skipped");
        fail |= check(sf[25] == 2U, "netB active flagged woken");
        fail |= check(sf[45] == 2U, "dual netB active flagged woken");
        fail |= check(sf[56] == 1U, "nowire flagged skipped");
        fail |= check(sf[60] == 0U, "non-inserter NOT skipped");
    }

    fail |= test_extended_classes(h);
    if (!fail) printf("PASS cb_skip\n");
    return fail;
}
