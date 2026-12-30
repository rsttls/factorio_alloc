// Independent full basis recurrence and derivative walk. Do not share the
// three-point shortcut, even when testing exactly on an internal knot.
#include <assert.h>
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <xmmintrin.h>

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#else
#pragma GCC optimize("fp-contract=off")
#endif

typedef struct { double x, y; } Point;
static Point p[65];
static float k[68];
static struct {
    int degree, flags;
    Point *begin, *end, *cap;
    float *first, *last;
} curve;
static uint8_t bytes[208], *const frame = bytes + sizeof(bytes);
static int (*eval)(uint8_t *, const void *, int);
static unsigned samples;
static uint32_t seed = 0xace2128;
static uint32_t draw(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static float weight(int i, int degree, float t) {
    float a[3] = {0};
    if (t < k[i] || t >= k[i+degree+1]) return 0;
    for (int j = 0; j <= degree; ++j)
        a[j] = k[i+j] <= t && t < k[i+j+1];
    for (int d = 1; d <= degree; ++d) {
        float carry = __builtin_fabs(a[0]) < 1e-6 ? 0 : a[0] * (t - k[i]) / (k[i+d] - k[i]);
        for (int j = 0; j <= degree-d; ++j) {
            double l = k[i+j+1], r = k[i+j+d+1];
            float q = a[j+1] == 0 ? 0 : (float)(a[j+1] / (r - l));
            a[j] = (float)(carry + (r - t) * q);
            carry = (float)((t - l) * q);
        }
    }
    return a[0];
}

static void check(int n, float t) {
    if (!(t > 0 && t < 1)) return;
    Point pos = {0}, vel = {0};
    for (int i = 0; i < n; ++i) {
        float w = weight(i, 2, t);
        pos.x += p[i].x * w;
        pos.y += p[i].y * w;
    }
    for (int i = 1; i < n; ++i) {
        float w = weight(i, 1, t), factor = 2.f / (k[i+2] - k[i]);
        vel.x += (p[i].x - p[i-1].x) * factor * w;
        vel.y += (p[i].y - p[i-1].y) * factor * w;
    }
    memcpy(frame - 0x2c, &t, sizeof(t));
    assert(eval(frame, &curve, 0) == 1);
    assert(!memcmp(frame - 0x50, &pos, sizeof(pos)));
    assert(!memcmp(frame - 0x68, &vel, sizeof(vel)));
    uint8_t original[sizeof(bytes)];
    memcpy(original, bytes, sizeof(bytes));
    assert(eval(frame, &curve, 1) == 1);
    assert(!memcmp(original, bytes, sizeof(bytes)));
    ++samples;
}

static void fallback(float t) {
    memset(bytes, 0xff, sizeof(bytes));
    memset(frame - 0x30, 0, 4);
    memcpy(frame - 0x2c, &t, 4);
    for (int shadow = 0; shadow <= 1; ++shadow) {
        assert(eval(frame, &curve, shadow) == 0);
        for (int i = 0x41; i <= 0x68; ++i) assert(frame[-i] == 0xff);
    }
}

static void init(int n) {
    memset(bytes, 0, sizeof(bytes));
    curve.degree = 2;
    curve.begin = p;
    curve.end = curve.cap = p + n;
    curve.first = k;
    curve.last = k + n + 3;
    k[0] = k[1] = k[2] = 0;
    k[n] = k[n+1] = k[n+2] = 1;
    for (int i = 3; i < n; ++i)
        k[i] = (i - 3 + (draw() % 999 + 1) / 1000.f) / (n - 2);
    for (int i = 0; i < n; ++i)
        p[i] = (Point){(int32_t)draw() / 703.0, (int32_t)draw() / 1003.0};
}

static float adjacent(float a, int up) {
    uint32_t bits;
    memcpy(&bits, &a, 4);
    bits = up ? bits + 1 : bits - 1;
    memcpy(&a, &bits, 4);
    return a;
}

int main(void) {
    eval = dlsym(RTLD_DEFAULT, "fa_test_acn_eval");
    assert(eval);
    for (int trial = 0; trial < 600; ++trial) {
        int n = 3 + trial % 62;
        init(n);
        if (trial % 9 == 0) p[1] = p[0];
        if (trial % 13 == 0) p[n-1] = (Point){-0., 0.};
        for (int i = 2; i < n; ++i) {
            float a = k[i], span = k[i+1] - a;
            check(n, a);
            check(n, adjacent(a, 1));
            check(n, adjacent(k[i+1], 0));
            check(n, a + span * 0.00000099f);
            check(n, a + span * 0.00000101f);
            check(n, a + span * (draw() / 4294967296.f));
        }
    }
    init(3);
    check(3, 0.5f);
    for (int i = 0; i < 4; ++i) {
        int off = (i < 2 ? 0x50 : 0x68) - 8 * (i % 2);
        frame[-off] ^= 1;
        assert(eval(frame, &curve, 1) == -1);
        frame[-off] ^= 1;
        assert(eval(frame, &curve, 1) == 1);
    }
    fallback(0); fallback(1); fallback(NAN); fallback(-1); fallback(INFINITY);
    init(2); fallback(.5f);
    init(65); fallback(.5f);
    init(5); curve.degree = 3; fallback(.5f);
    init(5); curve.last--; fallback(.5f);
    init(5); curve.begin = NULL; fallback(.5f);
    init(5); curve.first = NULL; fallback(.5f);
    init(5); k[1] = -1; fallback(.5f);
    init(5); k[6] = 2; fallback(.5f);
    init(5); k[3] = k[4]; fallback(.5f);
    init(5); k[3] = 1e-14f; fallback(.5f);
    init(5); k[3] = NAN; fallback(.5f);
    init(5); p[4].x = NAN; fallback(.5f);
    init(5); p[0].y = INFINITY; fallback(.5f);
    init(5); p[3].x = 1e10; fallback(.5f);
    init(5); _MM_SET_ROUNDING_MODE(_MM_ROUND_DOWN); fallback(.5f);
    _MM_SET_ROUNDING_MODE(_MM_ROUND_NEAREST);
    printf("PASS %u bit-exact spline samples, shadow and fallback checks\n", samples);
}
