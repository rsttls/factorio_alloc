#define _GNU_SOURCE
#include <dlfcn.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint64_t pad[4];
    double buffer;
    double capacity;
} Source;

typedef struct {
    uint8_t bytes[0xa0];
} Group;

#define AT(g, off, T) (*(T *)((g)->bytes + (off)))

static float *dummy_stats_slot(void *stats, const void *entity) {
    (void)entity;
    return (float *)stats;
}

static void (*p_setup)(uintptr_t, int);
static void (*p_begin)(void);
static void (*p_end)(void);
static double (*p_sp_gd)(void *, int);
static void (*p_sp_ud)(void *, double, void *, int, int);
static double (*p_dn_gd)(void *);
static void (*p_dn_ud)(void *, double, void *);
static uint64_t (*p_mismatches)(void);

static void die(const char *msg) {
    fprintf(stderr, "FAIL en_sparse: %s\n", msg);
    exit(1);
}

static void fill_group(Group *g, Source *src, int n, double limit, double drain, uint8_t drain_applied) {
    memset(g, 0, sizeof(*g));
    AT(g, 0x28, Source *) = src;
    AT(g, 0x30, Source *) = n ? src + n : src;
    AT(g, 0x48, double)   = limit;
    AT(g, 0x58, double)   = drain;
    AT(g, 0x61, uint8_t)  = 0;
    AT(g, 0x88, double)   = 0.0;
    AT(g, 0x90, uint8_t)  = drain_applied;
}

// Independent scalar reference for the non-variable buffers. Preserve the
// operand order of MINSD/MAXSD for unordered values and signed zero.
static void check_scalar(const Source *src, const Source *result, int n, double limit,
                         double drain, int applied, double factor, double demand) {
    double sum = 0.0;
    for (int i = 0; i < n; ++i) {
        double cap = src[i].capacity;
        double left = src[i].buffer - (applied ? 0.0 : drain);
        if (left < 0.0) left = 0.0;
        double diff = cap - left;
        sum += limit == DBL_MAX || diff < limit ? diff : limit;

        double want = src[i].buffer;
        if (factor > 1e-9 && limit != 0.0) {
            if (factor == 1.0 && limit == DBL_MAX) {
                want = cap;
            } else {
                double add = factor == 1.0 ? limit : (limit < diff ? limit : diff);
                volatile double rounded = add * factor;
                want = rounded + left;
                if (cap < want) want = cap;
            }
        }
        if (memcmp(&want, &result[i].buffer, sizeof(want))) die("scalar buffer");
    }
    if (memcmp(&sum, &demand, sizeof(sum))) die("scalar demand");
}

static void check_pair(const char *name, const Source *init, int n,
                       double limit, double drain, uint8_t drain_applied,
                       double factor, int thresh) {
    Source *a = n ? calloc((size_t)n, sizeof(Source)) : NULL;
    Source *b = n ? calloc((size_t)n, sizeof(Source)) : NULL;
    if (n && (!a || !b)) die("oom");
    if (n) {
        memcpy(a, init, (size_t)n * sizeof(Source));
        memcpy(b, init, (size_t)n * sizeof(Source));
    }

    Group ga, gb;
    fill_group(&ga, a, n, limit, drain, drain_applied);
    fill_group(&gb, b, n, limit, drain, drain_applied);

    float sa = 0.0f, sb = 0.0f;
    double da = p_dn_gd(&ga);
    p_dn_ud(&ga, factor, &sa);
    check_scalar(init, a, n, limit, drain, drain_applied, factor, da);

    p_setup((uintptr_t)dummy_stats_slot, thresh);
    p_begin();
    double db = p_sp_gd(&gb, 0);
    p_sp_ud(&gb, factor, &sb, 1, 0);
    p_end();

    if (memcmp(&da, &db, 8) != 0) die(name);
    if (memcmp(&sa, &sb, 4) != 0) die(name);
    if (memcmp(&ga.bytes[0x88], &gb.bytes[0x88], 8) != 0) die(name);
    if (ga.bytes[0x90] != gb.bytes[0x90]) die(name);
    if (n && memcmp(a, b, (size_t)n * sizeof(Source)) != 0) die(name);

    free(a);
    free(b);
}

int main(void) {
    p_setup      = dlsym(RTLD_DEFAULT, "fa_test_en_sparse_setup");
    p_begin      = dlsym(RTLD_DEFAULT, "fa_test_en_sparse_begin_upd");
    p_end        = dlsym(RTLD_DEFAULT, "fa_test_en_sparse_end_upd");
    p_sp_gd      = dlsym(RTLD_DEFAULT, "fa_test_en_sparse_gd");
    p_sp_ud      = dlsym(RTLD_DEFAULT, "fa_test_en_sparse_ud");
    p_dn_gd      = dlsym(RTLD_DEFAULT, "fa_test_en_dense_gd");
    p_dn_ud      = dlsym(RTLD_DEFAULT, "fa_test_en_dense_ud");
    p_mismatches = dlsym(RTLD_DEFAULT, "fa_test_en_sparse_mismatches");
    if (!p_setup || !p_begin || !p_end || !p_sp_gd || !p_sp_ud || !p_dn_gd || !p_dn_ud || !p_mismatches) {
        die("missing FA_TESTING symbols (run with LD_PRELOAD=libfa_test.so)");
    }

    p_setup((uintptr_t)dummy_stats_slot, 25);

    // Factorio rounds the multiply before the add. Fusing these operations
    // produces 1.7 instead of the next larger double. Cover SIMD and tail.
    for (int limited = 0; limited <= 1; limited++) {
        Source src[5] = {0};
        Group g;
        float stats = 0.0f;
        for (int i = 0; i < 5; i++) {
            src[i].buffer = 1.0;
            src[i].capacity = limited ? 10.0 : 8.0;
        }
        fill_group(&g, src, 5, limited ? 7.0 : DBL_MAX, 0.0, 0);
        if (p_dn_gd(&g) != 35.0) die("partial power demand");
        p_dn_ud(&g, 0.1, &stats);
        if (stats != 3.5f || AT(&g, 0x88, double) != -1.0) die("partial power stats");
        for (int i = 0; i < 5; i++) {
            if (src[i].buffer != 0x1.b333333333334p+0) die("partial power rounding");
        }
    }

    int sizes[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 16, 64, 1024};
    double limits[] = {DBL_MAX, 5.0, 0.0};
    double drains[] = {0.0, 0.1, 2000.0};
    double factors[] = {0.0, 1e-9, 1e-8, 0.1, 0.5, 1.0};

    Source buf[1024];
    uint32_t seed = 0x12345678u;
    for (int i = 0; i < 1024; i++) {
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        buf[i].capacity = 1000.0 + (double)(seed & 3u);
        buf[i].buffer = (i % 16 == 0) ? (buf[i].capacity - 1.0 - (double)(seed % 10u)) : buf[i].capacity;
    }

    for (size_t si = 0; si < sizeof(sizes)/sizeof(sizes[0]); si++) {
        for (size_t li = 0; li < sizeof(limits)/sizeof(limits[0]); li++) {
            for (size_t di = 0; di < sizeof(drains)/sizeof(drains[0]); di++) {
                for (size_t fi = 0; fi < sizeof(factors)/sizeof(factors[0]); fi++) {
                    check_pair("matrix", buf, sizes[si], limits[li], drains[di], 0, factors[fi], 25);
                    check_pair("matrix_da1", buf, sizes[si], limits[li], drains[di], 1, factors[fi], 25);
                }
            }
        }
    }

    // MINSD/MAXSD take the second operand for equal or unordered values.
    Source edge[8];
    memset(edge, 0, sizeof(edge));
    edge[0].buffer = -0.0; edge[0].capacity = 0.0;
    edge[1].buffer =  0.0; edge[1].capacity = -0.0;
    edge[2].buffer =  0.0; edge[2].capacity = 10.0;
    edge[3].buffer = 10.0; edge[3].capacity = 10.0;
    edge[4].buffer = 1e-310; edge[4].capacity = 1.0;
    edge[5].buffer = 5.0;  edge[5].capacity = 5.0;
    edge[6].buffer = 4.9;  edge[6].capacity = 5.0;
    edge[7].buffer = 0.0;  edge[7].capacity = 100.0;
    check_pair("edge_dmax", edge, 8, DBL_MAX, 0.1, 0, 1.0, 100);
    check_pair("edge_lim",  edge, 8, 2.0,     0.1, 0, 1.0, 100);

    edge[0].buffer = NAN;
    edge[4].buffer = NAN;
    check_pair("nan SIMD and tail", edge, 5, 2.0, 0.1, 0, 1.0, 100);
    check_pair("nan unlimited", edge, 5, DBL_MAX, 0.1, 0, 0.1, 100);

    // A changed drain makes the saved list of changed lanes obsolete.
    {
        Source src[16];
        memcpy(src, buf, sizeof(src));
        Group g;
        fill_group(&g, src, 16, 5.0, 0.0, 0);
        float stats = 0.0f;
        p_begin();
        p_sp_gd(&g, 0);
        AT(&g, 0x58, double) = 10.0;
        p_sp_ud(&g, 1.0, &stats, 0, 0);
        p_end();
        for (int i = 0; i < 16; ++i)
            if (src[i].buffer != buf[i].buffer - 5.0) die("changed drain");
    }

    // Multi-group interleaved: A-get, B-get, A-use, B-use
    {
        Source sa1[64], sb1[64], sa2[64], sb2[64];
        memcpy(sa1, buf, sizeof(sa1)); memcpy(sa2, buf, sizeof(sa2));
        memcpy(sb1, buf, sizeof(sb1)); memcpy(sb2, buf, sizeof(sb2));
        Group ga1, gb1, ga2, gb2;
        fill_group(&ga1, sa1, 64, 5.0, 0.1, 0); fill_group(&ga2, sa2, 64, 5.0, 0.1, 0);
        fill_group(&gb1, sb1, 64, DBL_MAX, 0.1, 0); fill_group(&gb2, sb2, 64, DBL_MAX, 0.1, 0);
        float fa1 = 0, fb1 = 0, fa2 = 0, fb2 = 0;
        p_dn_gd(&ga1); p_dn_gd(&gb1); p_dn_ud(&ga1, 1.0, &fa1); p_dn_ud(&gb1, 1.0, &fb1);
        p_begin();
        p_sp_gd(&ga2, 0); p_sp_gd(&gb2, 0); p_sp_ud(&ga2, 1.0, &fa2, 1, 0); p_sp_ud(&gb2, 1.0, &fb2, 0, 0);
        p_end();
        if (memcmp(sa1, sa2, sizeof(sa1)) != 0 || memcmp(sb1, sb2, sizeof(sb1)) != 0) die("interleaved");
    }

    // Deliberate in-place mutation caught by diag verify mode
    {
        Source sm[16];
        memcpy(sm, buf, sizeof(sm));
        Group gm;
        fill_group(&gm, sm, 16, DBL_MAX, 0.1, 0);
        float fm = 0.0f;
        p_setup((uintptr_t)dummy_stats_slot, 25);
        p_begin();
        p_sp_gd(&gm, 1);
        sm[1].buffer = 42.0; // mutate an unchanged slot in place between getDemand and useDemand
        p_sp_ud(&gm, 1.0, &fm, 0, 1);
        p_end();
        if (p_mismatches() != 1ULL) die("diag mismatch not detected");
    }

    printf("PASS en_sparse\n");
    return 0;
}
