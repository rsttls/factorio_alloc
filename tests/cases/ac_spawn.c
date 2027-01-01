// FA_AC_SPAWN: the collector search against a plain model of the native one.
// The same collectors must get the same arrival ticks in the same order, also
// after collectors were added, removed or moved.
#define _GNU_SOURCE
#include <emmintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define FA_TEST_HOOK __attribute__((weak))
#include "../lib/fa_test_api.h"

#define MAX_N 300

typedef struct Node { uint64_t color; struct Node *parent, *left, *right; const uint8_t *value; } Node;
typedef struct { const uint8_t *col; uint64_t ticks; } Call;

static uint8_t platforms[2][0x400], protos[3][0x600], ranges[3][0x100], quality[5][0x500];
static const uint8_t *qualities[5];
static uint8_t collectors[MAX_N][0x200];
static Node nodes[MAX_N];
static Call got[MAX_N], want[MAX_N];
static size_t got_n, want_n;
static uint32_t rng = 99;

static uint32_t rnd(uint32_t n) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng % n; }
static double rndf(double lo, double hi) { return lo + (hi - lo) * (double)rnd(1000000) / 1e6; }
static void put(uint8_t *p, double v) { memcpy(p, &v, 8); }
static double get(const uint8_t *p) { double v; memcpy(&v, p, 8); return v; }
static void set_ptr(uint8_t *at, const void *p) { memcpy(at, &p, sizeof(p)); }

static const void *next_node(const void *n) { return ((const Node *)n)->right; }

static void offer(const uint8_t *col, uint8_t *chunk, uint64_t ticks) {
    (void)chunk;
    got[got_n].col = col;
    got[got_n++].ticks = ticks;
}

// The set is a plain chain here, the header sits in the platform as in the game
static void link_set(uint8_t *platform, uint32_t from, uint32_t n) {
    Node *head = (Node *)(void *)(platform + 0xd0);
    uint64_t size = n;
    for (uint32_t i = 0; i < n; i++) {
        nodes[from + i].value = collectors[from + i];
        nodes[from + i].right = i + 1 < n ? &nodes[from + i + 1] : head;
    }
    head->left = n ? &nodes[from] : head;
    memcpy(platform + 0xf0, &size, 8);
}

static void place(uint32_t i) {
    set_ptr(collectors[i] + 0x48, protos[rnd(3)]);
    collectors[i][0x91] = (uint8_t)rnd(5);
    put(collectors[i] + 0x1b8, rndf(-60, 60));
    put(collectors[i] + 0x1c0, rndf(-60, 60));
}

static void model(const uint8_t *platform, const uint8_t *chunk) {
    const Node *head = (const Node *)(const void *)(platform + 0xd0);
    want_n = 0;
    for (const Node *i = head->left; i != head; i = i->right) {
        const uint8_t *c = i->value, *proto, *range;
        memcpy(&proto, c + 0x48, 8);
        memcpy(&range, proto + 0x520, 8);
        volatile double r = (get(range + 0xa8) + get(qualities[c[0x91]] + 0x400)) * 1.4142135623730951;
        volatile double r2 = r * r;
        double px = get(chunk + 0x20), py = get(chunk + 0x28), cx = get(c + 0x1b8), cy = get(c + 0x1c0);
        volatile double vx = get(chunk + 0x30), vy = get(platform + 0x2e0) + get(chunk + 0x38);
        volatile double dx = cx - px, dy = cy - py;
        volatile double a = vx * dx, b = vy * dy, s = a + b;
        volatile double e = dx * dx, f = dy * dy, d2 = e + f;
        if (0.0 >= s && d2 > r2) continue;
        volatile double g = vx * vx, h = vy * vy, vv = g + h, t = s / vv;
        volatile double mx = t * vx, my = t * vy, qx = px + mx, qy = py + my;
        volatile double ex = qx - cx, ey = qy - cy, ex2 = ex * ex, ey2 = ey * ey, e2 = ex2 + ey2;
        if (e2 > r2) continue;
        volatile double q = r2 / vv, root = _mm_cvtsd_f64(_mm_sqrt_sd(_mm_set_sd(q), _mm_set_sd(q))), at = t - root;
        uint64_t ticks = 0;
        if (at >= 18446744073709551616.0) continue;
        if (at > 0.0) ticks = (uint64_t)at;
        want[want_n].col = c;
        want[want_n++].ticks = ticks;
    }
}

static int check(uint8_t *platform, const char *what) {
    uint8_t chunk[0x40];
    memset(chunk, 0, sizeof(chunk));
    put(chunk + 0x20, rndf(-90, 90));
    put(chunk + 0x28, rndf(-90, 90));
    if (rnd(10)) { // else it hangs still unless the platform moves
        put(chunk + 0x30, rndf(-0.2, 0.2));
        put(chunk + 0x38, rndf(-0.2, 0.2));
    }
    got_n = 0;
    if (!fa_test_ac_spawn_run(platform, chunk, qualities, next_node, offer)) { fprintf(stderr, "FAIL %s: refused\n", what); return 0; }
    model(platform, chunk);
    if (got_n != want_n) { fprintf(stderr, "FAIL %s: %zu calls, %zu expected\n", what, got_n, want_n); return 0; }
    for (size_t i = 0; i < want_n; i++)
        if (got[i].col != want[i].col || got[i].ticks != want[i].ticks) { fprintf(stderr, "FAIL %s: call %zu\n", what, i); return 0; }
    return 1;
}

int main(void) {
    if (!__builtin_cpu_supports("avx2")) { puts("no AVX2"); return 0; }
    for (int i = 0; i < 5; i++) {
        put(quality[i] + 0x400, i * 0.7);
        qualities[i] = quality[i];
    }
    for (int i = 0; i < 3; i++) {
        put(ranges[i] + 0xa8, 3.0 + i * 4.3);
        set_ptr(protos[i] + 0x520, ranges[i]);
    }
    size_t calls = 0;
    for (int round = 0; round < 3000; round++) {
        uint32_t n = round < 20 ? (uint32_t)round : rnd(MAX_N / 2), m = rnd(MAX_N / 2);
        for (uint32_t i = 0; i < n + m; i++) place(i);
        put(platforms[0] + 0x2e0, round % 7 ? rndf(0, 0.5) : 0.0);
        put(platforms[1] + 0x2e0, rndf(0, 0.5));
        link_set(platforms[0], 0, n);
        link_set(platforms[1], n, m);
        fa_test_ac_spawn_changed(); // the map was replaced
        for (int k = 0; k < 20; k++) {
            if (!check(platforms[k == 7 || k == 8], "search")) return 1;
            calls += want_n;
        }
        if (!n) continue;
        place(rnd(n)); // moved or rotated
        fa_test_ac_spawn_changed();
        if (!check(platforms[0], "after a move")) return 1;
        link_set(platforms[0], 0, n - 1); // the size alone gives this away
        if (!check(platforms[0], "after a removal")) return 1;
    }
    if (calls < 10000) { fprintf(stderr, "FAIL only %zu calls\n", calls); return 1; }
    printf("ac_spawn ok, %zu calls\n", calls);
    return 0;
}
