#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define FA_TEST_HOOK __attribute__((weak))
#include "fa_test_api.h"

enum {
    CHUNK_SIZE  = 0x1630,
    OFF_AHOOK   = 0x00,
    OFF_PHOOK   = 0x10,
    OFF_STATUS  = 0x1424,
    OFF_SURF    = 0x1440,
    OFF_POS     = 0x1448,
    OFF_ENT     = 0x1488,
    OFF_POLL    = 0x14a8
};

typedef struct {
    uint8_t **cells;
    int32_t   y_lo;
    int32_t   y_hi;
} FakeCol;

typedef struct {
    uint8_t  pad0[0x18];
    FakeCol *cols;
    int32_t  x_lo;
    int32_t  x_hi;
} FakeSurface;

typedef struct {
    uint8_t         pad0[0x10];
    const uint8_t  *parent;
    double          value;
    uint8_t         overridden;
    uint8_t         pad1[7];
} FakeSettings;

typedef struct {
    const uint8_t *parent;
    double         value;
    uint8_t        overridden;
    uint8_t        pad[7];
} FakeOverride;

static inline uint64_t f64_bits(double v) {
    uint64_t b;
    memcpy(&b, &v, sizeof(b));
    return b;
}

static inline double ld_f64(const uint8_t *p) {
    double v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline void st_f64(uint8_t *p, double v) {
    memcpy(p, &v, sizeof(v));
}

static inline uintptr_t ld_ptr(const uint8_t *p) {
    uintptr_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline void st_ptr(uint8_t *p, uintptr_t v) {
    memcpy(p, &v, sizeof(v));
}

static void init_chunk(uint8_t *c, FakeSurface *surf, int32_t x, int32_t y,
                       double poll, uint8_t status, int p_active, int a_active, int ent_nonempty) {
    memset(c, 0, CHUNK_SIZE);
    uintptr_t base = (uintptr_t)c;
    // Linked means next != &self; unlinked means next == &self.
    st_ptr(c + OFF_AHOOK, a_active ? 0x1000U : base);
    st_ptr(c + OFF_PHOOK, p_active ? 0x2000U : (base + OFF_PHOOK));
    st_ptr(c + OFF_ENT,   ent_nonempty ? 0x3000U : (base + OFF_ENT));
    c[OFF_STATUS] = status;
    st_ptr(c + OFF_SURF, (uintptr_t)surf);
    memcpy(c + OFF_POS, &x, 4);
    memcpy(c + OFF_POS + 4, &y, 4);
    st_f64(c + OFF_POLL, poll);
}

static double ref_ratio(const uint8_t *settings) {
    const uint8_t *p = settings + 0x10;
    if (p[0x10] == 0) {
        do {
            p = (const uint8_t *)ld_ptr(p);
        } while (p[0x10] != 1);
    }
    return ld_f64(p + 0x08);
}

static void ref_diffuse(uint8_t *node, const uint8_t *settings) {
    static const int32_t nc[4][2] = { {0, 1}, {0, -1}, {1, 0}, {-1, 0} };
    const FakeSurface *surf = (const FakeSurface *)ld_ptr(node + 0x1430);
    int32_t cx, cy;
    memcpy(&cx, node + 0x1438, 4);
    memcpy(&cy, node + 0x143c, 4);
    for (int i = 0; i < 4; i++) {
        int32_t nx = cx + nc[i][0];
        int32_t ny = cy + nc[i][1];
        uint32_t bx = ((uint32_t)nx << 13) + 0x10000000U;
        uint32_t by = ((uint32_t)ny << 13) + 0x10000000U;
        if ((bx | by) > 0x1fffffffU) continue;
        if (!surf->cols || nx < surf->x_lo || nx >= surf->x_hi) continue;
        const FakeCol *col = &surf->cols[(int64_t)nx - surf->x_lo];
        if (!col->cells || ny < col->y_lo || ny >= col->y_hi) continue;
        uint8_t *nb = col->cells[(int64_t)ny - col->y_lo];
        if (!nb) continue;
        double s = ld_f64(node + 0x1498);
        double p = ld_f64(nb + OFF_POLL);
        if (p < s) {
            double r = ref_ratio(settings);
            double t = (s - p) * r;
            p = p + t;
            st_f64(nb + OFF_POLL, p);
            s = s - t;
            st_f64(node + 0x1498, s);
        }
    }
}

typedef struct {
    FakeSurface surf;
    FakeCol     cols[3];
    uint8_t    *cells[3][3];
    uint8_t     chunks[5][CHUNK_SIZE]; // 0=center, 1=+Y, 2=-Y, 3=+X, 4=-X
} Rig;

static void rig_setup(Rig *r, int32_t cx, int32_t cy,
                      double sc, double p0, double p1, double p2, double p3) {
    memset(r, 0, sizeof(*r));
    r->surf.cols = r->cols;
    r->surf.x_lo = cx - 1;
    r->surf.x_hi = cx + 2;
    for (int i = 0; i < 3; i++) {
        r->cols[i].cells = r->cells[i];
        r->cols[i].y_lo = cy - 1;
        r->cols[i].y_hi = cy + 2;
    }
    init_chunk(r->chunks[0], &r->surf, cx,     cy,     sc, 0x32, 1, 1, 0);
    init_chunk(r->chunks[1], &r->surf, cx,     cy + 1, p0, 0x32, 1, 1, 0);
    init_chunk(r->chunks[2], &r->surf, cx,     cy - 1, p1, 0x32, 1, 1, 0);
    init_chunk(r->chunks[3], &r->surf, cx + 1, cy,     p2, 0x32, 1, 1, 0);
    init_chunk(r->chunks[4], &r->surf, cx - 1, cy,     p3, 0x32, 1, 1, 0);
    r->cells[1][1] = r->chunks[0];
    r->cells[1][2] = r->chunks[1]; // +Y
    r->cells[1][0] = r->chunks[2]; // -Y
    r->cells[2][1] = r->chunks[3]; // +X
    r->cells[0][1] = r->chunks[4]; // -X
}

static void assert_rig_eq(const Rig *a, const Rig *b) {
    for (int i = 0; i < 5; i++) {
        assert(f64_bits(ld_f64(a->chunks[i] + OFF_POLL)) ==
               f64_bits(ld_f64(b->chunks[i] + OFF_POLL)));
    }
}

static void test_basic_and_order(void) {
    FakeSettings st = { .value = 0.02, .overridden = 1 };
    Rig a, b;
    // Sequential subtraction: +Y transfer pulls s below p1/p2/p3 threshold!
    rig_setup(&a, 0, 0, 100.0, 0.0, 98.5, 97.5, 95.0);
    rig_setup(&b, 0, 0, 100.0, 0.0, 98.5, 97.5, 95.0);
    int rc = fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL);
    assert(rc == 1);
    ref_diffuse(b.chunks[0] + OFF_PHOOK, (const uint8_t *)&st);
    assert_rig_eq(&a, &b);

    // Shadow mode on the same case
    unsigned long checks = 0, mism = 0;
    rig_setup(&a, 0, 0, 100.0, 0.0, 98.5, 97.5, 95.0);
    rc = fa_test_poll_quad(2, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, ref_diffuse, &checks, &mism);
    assert(rc == 1 && checks == 1 && mism == 0);

    // No transfer case (all neighbors >= source)
    rig_setup(&a, 0, 0, 10.0, 10.0, 15.0, 20.0, 10.0);
    rc = fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL);
    assert(rc == 1);
    assert(ld_f64(a.chunks[0] + OFF_POLL) == 10.0);

    // OverridableSetting parent chain (depth 3)
    FakeOverride root = { NULL, 0.03125, 1, {0} };
    FakeOverride mid1 = { (const uint8_t *)&root, 9.0, 0, {0} };
    FakeOverride mid2 = { (const uint8_t *)&mid1, 8.0, 0, {0} };
    FakeSettings st_chain = { .parent = (const uint8_t *)&mid2, .value = 7.0, .overridden = 0 };
    rig_setup(&a, 5, -5, 42.0, 1.0, 2.0, 3.0, 4.0);
    rig_setup(&b, 5, -5, 42.0, 1.0, 2.0, 3.0, 4.0);
    rc = fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st_chain, NULL, NULL, NULL);
    assert(rc == 1);
    ref_diffuse(b.chunks[0] + OFF_PHOOK, (const uint8_t *)&st_chain);
    assert_rig_eq(&a, &b);
}

static void test_fallbacks_and_bounds(void) {
    FakeSettings st = { .value = 0.02, .overridden = 1 };
    Rig a, orig;

    // Boundary coords: -32767 and 32766 allowed; -32768 and 32767 fallback
    rig_setup(&a, -32767, 32766, 50.0, 1.0, 2.0, 3.0, 4.0);
    assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 1);
    rig_setup(&a, -32768, 0, 50.0, 1.0, 2.0, 3.0, 4.0);
    orig = a;
    assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 0);
    assert_rig_eq(&a, &orig);
    rig_setup(&a, 0, 32767, 50.0, 1.0, 2.0, 3.0, 4.0);
    orig = a;
    assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 0);
    assert_rig_eq(&a, &orig);

    // Null cols / x out of range / null cells / y out of range
    rig_setup(&a, 0, 0, 50.0, 1.0, 2.0, 3.0, 4.0);
    a.surf.cols = NULL;
    assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 0);

    rig_setup(&a, 0, 0, 50.0, 1.0, 2.0, 3.0, 4.0);
    a.surf.x_lo = 0;
    assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 0);

    rig_setup(&a, 0, 0, 50.0, 1.0, 2.0, 3.0, 4.0);
    a.cols[2].cells = NULL;
    assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 0);

    rig_setup(&a, 0, 0, 50.0, 1.0, 2.0, 3.0, 4.0);
    a.cols[1].y_hi = 1;
    assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 0);

    // Each null neighbor
    int ni_map[4][2] = { {1, 2}, {1, 0}, {2, 1}, {0, 1} };
    for (int i = 0; i < 4; i++) {
        rig_setup(&a, 0, 0, 50.0, 1.0, 2.0, 3.0, 4.0);
        a.cells[ni_map[i][0]][ni_map[i][1]] = NULL;
        orig = a;
        assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 0);
        assert_rig_eq(&a, &orig);
    }

    // Status 0x31 falls back; 0x32 passes
    rig_setup(&a, 0, 0, 50.0, 1.0, 2.0, 3.0, 4.0);
    a.chunks[3][OFF_STATUS] = 0x31;
    orig = a;
    assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 0);
    assert_rig_eq(&a, &orig);

    // Unlinked pollutionActiveHook falls back
    rig_setup(&a, 0, 0, 50.0, 1.0, 2.0, 3.0, 4.0);
    st_ptr(a.chunks[2] + OFF_PHOOK, (uintptr_t)(a.chunks[2] + OFF_PHOOK));
    orig = a;
    assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 0);
    assert_rig_eq(&a, &orig);

    // Unlinked activeChunkHook with non-empty entitiesToUpdate falls back
    rig_setup(&a, 0, 0, 50.0, 1.0, 2.0, 3.0, 4.0);
    st_ptr(a.chunks[4] + OFF_AHOOK, (uintptr_t)a.chunks[4]);
    st_ptr(a.chunks[4] + OFF_ENT, 0x4000U);
    orig = a;
    assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 0);
    assert_rig_eq(&a, &orig);

    // Unlinked activeChunkHook with EMPTY entitiesToUpdate is safe (fast path)
    rig_setup(&a, 0, 0, 50.0, 1.0, 2.0, 3.0, 4.0);
    st_ptr(a.chunks[4] + OFF_AHOOK, (uintptr_t)a.chunks[4]);
    st_ptr(a.chunks[4] + OFF_ENT, (uintptr_t)(a.chunks[4] + OFF_ENT));
    assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 1);

    // NaN source / neighbor falls back without writing
    rig_setup(&a, 0, 0, NAN, 1.0, 2.0, 3.0, 4.0);
    assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 0);
    rig_setup(&a, 0, 0, 50.0, 1.0, NAN, 3.0, 4.0);
    orig = a;
    assert(fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL) == 0);
    assert_rig_eq(&a, &orig);
}

static uint64_t rng_next(uint64_t *s) {
    uint64_t x = *s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return *s = x;
}

static void *worker_fn(void *arg) {
    uint64_t seed = *(uint64_t *)arg;
    FakeSettings st = { .value = 0.02, .overridden = 1 };
    Rig a, b;
    for (int i = 0; i < 5000; i++) {
        int32_t cx = (int32_t)(rng_next(&seed) % 200U) - 100;
        int32_t cy = (int32_t)(rng_next(&seed) % 200U) - 100;
        double sc = (double)(rng_next(&seed) % 10000U) * 0.03125;
        double p0 = (double)(rng_next(&seed) % 10000U) * 0.03125;
        double p1 = (double)(rng_next(&seed) % 10000U) * 0.03125;
        double p2 = (double)(rng_next(&seed) % 10000U) * 0.03125;
        double p3 = (double)(rng_next(&seed) % 10000U) * 0.03125;
        st.value = 0.005 + (double)(rng_next(&seed) % 50U) * 0.002;
        rig_setup(&a, cx, cy, sc, p0, p1, p2, p3);
        rig_setup(&b, cx, cy, sc, p0, p1, p2, p3);
        if ((i & 1) == 0) {
            int rc = fa_test_poll_quad(1, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, NULL, NULL, NULL);
            assert(rc == 1);
            ref_diffuse(b.chunks[0] + OFF_PHOOK, (const uint8_t *)&st);
            assert_rig_eq(&a, &b);
        } else {
            unsigned long checks = 0, mism = 0;
            int rc = fa_test_poll_quad(2, a.chunks[0] + OFF_PHOOK, (const uint8_t *)&st, ref_diffuse, &checks, &mism);
            assert(rc == 1 && mism == 0);
            (void)checks;
        }
    }
    return NULL;
}

int main(void) {
    test_basic_and_order();
    test_fallbacks_and_bounds();
    uint64_t s1 = 0x123456789abcdef0ULL, s2 = 0xfedcba9876543210ULL;
    pthread_t t1, t2;
    assert(pthread_create(&t1, NULL, worker_fn, &s1) == 0);
    assert(pthread_create(&t2, NULL, worker_fn, &s2) == 0);
    assert(pthread_join(t1, NULL) == 0);
    assert(pthread_join(t2, NULL) == 0);
    puts("poll_quad ok");
    return 0;
}
