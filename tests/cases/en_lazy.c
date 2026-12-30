#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static double fa_abs(double x) { return x < 0.0 ? -x : x; }

static void (*fa_test_en_lazy_setup)(int mode, int period, int min_nsrc, uintptr_t flatmap_fn);
static void (*fa_test_en_lazy_set_beacon)(uintptr_t vec_addr, uintptr_t bcn_vt);
static void (*fa_test_en_lazy_begin)(void *mgr);
static void (*fa_test_en_lazy_end)(void *mgr);
static int  (*fa_test_en_lazy_gd)(void *g, double *out_sum);
static int  (*fa_test_en_lazy_ud)(void *g, double f, void *stats);
static void (*fa_test_en_lazy_flush_group)(void *g);
static void (*fa_test_en_lazy_flush_all)(void);
static uint32_t (*fa_test_en_lazy_active_entries)(void);

static void load_syms(void) {
    fa_test_en_lazy_setup          = dlsym(RTLD_DEFAULT, "fa_test_en_lazy_setup");
    fa_test_en_lazy_set_beacon     = dlsym(RTLD_DEFAULT, "fa_test_en_lazy_set_beacon");
    fa_test_en_lazy_begin          = dlsym(RTLD_DEFAULT, "fa_test_en_lazy_begin");
    fa_test_en_lazy_end            = dlsym(RTLD_DEFAULT, "fa_test_en_lazy_end");
    fa_test_en_lazy_gd             = dlsym(RTLD_DEFAULT, "fa_test_en_lazy_gd");
    fa_test_en_lazy_ud             = dlsym(RTLD_DEFAULT, "fa_test_en_lazy_ud");
    fa_test_en_lazy_flush_group    = dlsym(RTLD_DEFAULT, "fa_test_en_lazy_flush_group");
    fa_test_en_lazy_flush_all      = dlsym(RTLD_DEFAULT, "fa_test_en_lazy_flush_all");
    fa_test_en_lazy_active_entries = dlsym(RTLD_DEFAULT, "fa_test_en_lazy_active_entries");
    assert(fa_test_en_lazy_setup && fa_test_en_lazy_set_beacon &&
           fa_test_en_lazy_begin && fa_test_en_lazy_end &&
           fa_test_en_lazy_gd && fa_test_en_lazy_ud &&
           fa_test_en_lazy_flush_group && fa_test_en_lazy_flush_all &&
           fa_test_en_lazy_active_entries);
}

typedef struct {
    uint8_t  pad0[0x20];
    double   buf;
    double   bsz;
} FakeSrc;

typedef struct {
    uint8_t  raw[0xa0];
} FakeGroup;

typedef struct {
    uint8_t  raw[0x100];
} FakeNet;

typedef struct {
    uint8_t  raw[0x50];
} FakeSub;

static float g_stats_val;
static float *fake_flatmap(void *stats, const void *eid) {
    (void)stats; (void)eid;
    return &g_stats_val;
}

static void init_group(FakeGroup *g, FakeSrc *srcs, uint32_t n, FakeSub **sub_ptr,
                       uint16_t eid, double limit, double drain) {
    memset(g, 0, sizeof(*g));
    *(uint16_t *)(g->raw + 0x08) = eid;
    *(void **)(g->raw + 0x10) = sub_ptr;
    *(void **)(g->raw + 0x18) = sub_ptr + 1;
    *(void **)(g->raw + 0x28) = srcs;
    *(void **)(g->raw + 0x30) = srcs + n;
    *(double *)(g->raw + 0x48) = limit;
    *(double *)(g->raw + 0x58) = drain;
    *(uint8_t *)(g->raw + 0x61) = 0;
    *(double *)(g->raw + 0x88) = -1.0;
    *(uint8_t *)(g->raw + 0x90) = 0;
}

static void init_surplus_net(FakeNet *net) {
    memset(net, 0, sizeof(*net));
    // input at +0x20, usage at +0x68
    *(double *)(net->raw + 0x20 + 0x28) = 100000.0; // solar prod
    *(double *)(net->raw + 0x20 + 0x30) = 1000.0;   // prim dem
    *(double *)(net->raw + 0x20 + 0x38) = 2000.0;   // sec dem
    *(double *)(net->raw + 0x68 + 0x40) = 0.0;      // tert prod fac
    *(double *)(net->raw + 0x68 + 0x50) = 1.0;      // prim dem fac
    *(double *)(net->raw + 0x68 + 0x58) = 1.0;      // sec dem fac
}

static void test_beacon_steady(void) {
    static uintptr_t bcn_vt = 0x12345678ULL;
    static uintptr_t proto_obj = 0x12345678ULL;
    static uintptr_t proto_arr[4] = { 0, (uintptr_t)&proto_obj, 0, 0 };
    static uintptr_t proto_vec[2] = { (uintptr_t)proto_arr, (uintptr_t)(proto_arr + 4) };

    fa_test_en_lazy_setup(3, 16, 4, (uintptr_t)&fake_flatmap);
    fa_test_en_lazy_set_beacon((uintptr_t)proto_vec, bcn_vt);

    FakeNet net;
    init_surplus_net(&net);
    FakeSub sub;
    memset(&sub, 0, sizeof(sub));
    *(void **)(sub.raw + 0x38) = &net;
    FakeSub *subs[1] = { &sub };

    FakeSrc srcs[67];
    for (int i = 0; i < 67; i++) {
        memset(&srcs[i], 0, sizeof(srcs[i]));
        srcs[i].bsz = 100.0;
        srcs[i].buf = 100.0;
    }
    FakeGroup g;
    init_group(&g, srcs, 67, subs, 1, DBL_MAX, 8.0);
    uint8_t mgr[0x80];
    memset(mgr, 0, sizeof(mgr));
    g_stats_val = 0.0f;

    // Tick 0: enters BEACON_STEADY
    *(uint64_t *)(mgr + 0x40) = 0;
    fa_test_en_lazy_begin(mgr);
    double sum = 0.0;
    assert(fa_test_en_lazy_gd(&g, &sum) == 1);
    assert(fa_abs(sum - 67.0 * 8.0) < 1e-12);
    assert(fa_test_en_lazy_ud(&g, 1.0, NULL) == 1);
    assert(fa_test_en_lazy_active_entries() == 1U);
    assert(*(uint8_t *)(g.raw + 0x90) == 1U);
    fa_test_en_lazy_end(mgr);

    // Tick 1: steady hit
    *(uint8_t *)(g.raw + 0x90) = 0U;
    *(uint64_t *)(mgr + 0x40) = 1;
    fa_test_en_lazy_begin(mgr);
    sum = 0.0;
    assert(fa_test_en_lazy_gd(&g, &sum) == 1);
    assert(fa_abs(sum - 67.0 * 8.0) < 1e-12);
    assert(fa_test_en_lazy_ud(&g, 1.0, NULL) == 1);
    fa_test_en_lazy_end(mgr);

    // Brownout exits BEACON_STEADY
    *(uint8_t *)(g.raw + 0x90) = 0U;
    *(uint64_t *)(mgr + 0x40) = 2;
    fa_test_en_lazy_begin(mgr);
    assert(fa_test_en_lazy_gd(&g, &sum) == 1);
    assert(fa_test_en_lazy_ud(&g, 0.5, NULL) == 0);
    assert(fa_test_en_lazy_active_entries() == 0U);
    fa_test_en_lazy_end(mgr);

    // Native min(delta, limit) selects limit on an unordered comparison.
    // Probe the beacon scan's vector body and scalar tail independently.
    init_group(&g, srcs, 67, subs, 1, 9.0, 8.0);
    srcs[0].buf = srcs[66].buf = NAN;
    *(uint64_t *)(mgr + 0x40) = 3;
    fa_test_en_lazy_begin(mgr);
    assert(fa_test_en_lazy_gd(&g, &sum) == 1);
    assert(sum == 65.0 * 8.0 + 2.0 * 9.0);
    fa_test_en_lazy_end(mgr);
}

static void test_prefunded_conservation_and_flush(void) {
    fa_test_en_lazy_setup(1, 4, 4, (uintptr_t)&fake_flatmap);

    FakeNet net;
    init_surplus_net(&net);
    FakeSub sub;
    memset(&sub, 0, sizeof(sub));
    *(void **)(sub.raw + 0x38) = &net;
    FakeSub *subs[1] = { &sub };

    FakeSrc srcs[8];
    for (int i = 0; i < 8; i++) {
        memset(&srcs[i], 0, sizeof(srcs[i]));
        srcs[i].bsz = 100.0;
        srcs[i].buf = 90.0;
    }
    FakeGroup g;
    init_group(&g, srcs, 8, subs, 2, DBL_MAX, 5.0);
    uint8_t mgr[0x80];
    memset(mgr, 0, sizeof(mgr));
    g_stats_val = 0.0f;

    // Tick 0: NORMAL -> entry into PREFUNDED (M=5)
    *(uint64_t *)(mgr + 0x40) = 0;
    *(double *)(g.raw + 0x88) = 120.0; // pretend getDemand returned 120
    fa_test_en_lazy_begin(mgr);
    double sum = 0.0;
    assert(fa_test_en_lazy_gd(&g, &sum) == 0);
    assert(fa_test_en_lazy_ud(&g, 1.0, NULL) == 1);
    assert(fa_test_en_lazy_active_entries() == 1U);
    for (int i = 0; i < 8; i++) assert(srcs[i].buf == 500.0);
    fa_test_en_lazy_end(mgr);

    // Simulate 4 ticks of extraction (each source extracts 10 J/t)
    double total_reported = 0.0;
    for (int t = 1; t <= 4; t++) {
        for (int i = 0; i < 8; i++) srcs[i].buf -= 10.0;
        *(uint8_t *)(g.raw + 0x90) = 0U;
        *(uint64_t *)(mgr + 0x40) = (uint64_t)t;
        fa_test_en_lazy_begin(mgr);
        int h = fa_test_en_lazy_gd(&g, &sum);
        assert(h == 1);
        total_reported += sum;
        assert(fa_test_en_lazy_ud(&g, 1.0, NULL) == 1);
        fa_test_en_lazy_end(mgr);
    }
    // Flush clamps all buffers back to <= bsz
    fa_test_en_lazy_flush_group(&g);
    assert(fa_test_en_lazy_active_entries() == 0U);
    for (int i = 0; i < 8; i++) assert(srcs[i].buf >= 0.0 && srcs[i].buf <= 100.0);
    assert(total_reported > 0.0);
}

static void test_multi_network_excluded(void) {
    fa_test_en_lazy_setup(1, 4, 4, (uintptr_t)&fake_flatmap);
    FakeNet n1, n2;
    init_surplus_net(&n1);
    init_surplus_net(&n2);
    FakeSub s1, s2;
    memset(&s1, 0, sizeof(s1));
    memset(&s2, 0, sizeof(s2));
    *(void **)(s1.raw + 0x38) = &n1;
    *(void **)(s2.raw + 0x38) = &n2;
    FakeSub *subs[2] = { &s1, &s2 };
    FakeSrc srcs[8];
    for (int i = 0; i < 8; i++) {
        memset(&srcs[i], 0, sizeof(srcs[i]));
        srcs[i].bsz = 100.0;
        srcs[i].buf = 100.0;
    }
    FakeGroup g;
    init_group(&g, srcs, 8, subs, 3, DBL_MAX, 5.0);
    *(void **)(g.raw + 0x18) = subs + 2; // 2 distinct networks
    uint8_t mgr[0x80];
    memset(mgr, 0, sizeof(mgr));
    fa_test_en_lazy_begin(mgr);
    double sum = 0.0;
    assert(fa_test_en_lazy_gd(&g, &sum) == 0);
    fa_test_en_lazy_end(mgr);
}

static void test_blackout_and_midtick_surplus_loss(void) {
    fa_test_en_lazy_setup(1, 4, 4, (uintptr_t)&fake_flatmap);
    FakeNet net;
    init_surplus_net(&net);
    FakeSub sub;
    memset(&sub, 0, sizeof(sub));
    *(void **)(sub.raw + 0x38) = &net;
    FakeSub *subs[1] = { &sub };
    FakeSrc srcs[8];
    for (int i = 0; i < 8; i++) {
        memset(&srcs[i], 0, sizeof(srcs[i]));
        srcs[i].bsz = 100.0;
        srcs[i].buf = 90.0;
    }
    FakeGroup g;
    init_group(&g, srcs, 8, subs, 4, DBL_MAX, 5.0);
    uint8_t mgr[0x80];
    memset(mgr, 0, sizeof(mgr));
    double sum = 0.0;

    // Enter PREFUNDED on tick 0
    *(uint64_t *)(mgr + 0x40) = 0;
    *(double *)(g.raw + 0x88) = 120.0;
    fa_test_en_lazy_begin(mgr);
    assert(fa_test_en_lazy_gd(&g, &sum) == 0);
    assert(fa_test_en_lazy_ud(&g, 1.0, NULL) == 1);
    assert(fa_test_en_lazy_active_entries() == 1U);
    fa_test_en_lazy_end(mgr);

    // Total blackout (factor == 0.0) on tick 1 must flush to <= bsz and return 0
    *(uint8_t *)(g.raw + 0x90) = 0U;
    *(uint64_t *)(mgr + 0x40) = 1;
    fa_test_en_lazy_begin(mgr);
    assert(fa_test_en_lazy_gd(&g, &sum) == 1);
    assert(fa_test_en_lazy_ud(&g, 0.0, NULL) == 0);
    assert(fa_test_en_lazy_active_entries() == 0U);
    for (int i = 0; i < 8; i++) assert(srcs[i].buf <= 100.0);
    fa_test_en_lazy_end(mgr);

    // Re-enter PREFUNDED on tick 2, then lose surplus between gd and ud on tick 3
    init_surplus_net(&net);
    *(uint8_t *)(g.raw + 0x90) = 0U;
    *(uint64_t *)(mgr + 0x40) = 2;
    *(double *)(g.raw + 0x88) = 120.0;
    fa_test_en_lazy_begin(mgr);
    assert(fa_test_en_lazy_gd(&g, &sum) == 0);
    assert(fa_test_en_lazy_ud(&g, 1.0, NULL) == 1);
    assert(fa_test_en_lazy_active_entries() == 1U);
    fa_test_en_lazy_end(mgr);

    *(uint8_t *)(g.raw + 0x90) = 0U;
    *(uint64_t *)(mgr + 0x40) = 3;
    fa_test_en_lazy_begin(mgr);
    assert(fa_test_en_lazy_gd(&g, &sum) == 1); // sees surplus from before computeUsage
    *(double *)(net.raw + 0x68 + 0x58) = 0.5;   // brownout in computeUsage
    assert(fa_test_en_lazy_ud(&g, 1.0, NULL) == 1);
    assert(fa_test_en_lazy_active_entries() == 0U);
    for (int i = 0; i < 8; i++) assert(srcs[i].buf <= 100.0);
    fa_test_en_lazy_end(mgr);
}

int main(void) {
    if (!__builtin_cpu_supports("avx2")) { puts("SKIP en_lazy needs AVX2"); return 0; }
    load_syms();
    test_beacon_steady();
    test_prefunded_conservation_and_flush();
    test_multi_network_excluded();
    test_blackout_and_midtick_surplus_loss();
    printf("PASS en_lazy\n");
    return 0;
}
