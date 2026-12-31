#include <assert.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef void (*Offer)(void *, void *, uint64_t);
static int (*spawn)(uint8_t *, uint8_t *, uint8_t *, uint8_t *, uint8_t ***, Offer);
enum { N = 35 };
static uint8_t platform[0x2e8], effect[0x40], frame[0xa0], offsets[32], chunks[2][64];
static uint8_t collectors[N+1][0x1c8], nodes[N][0x28], prototype[0x528], radius[0xb0];
static uint8_t quality[2][0x408], *qualities[] = {quality[0], quality[1]}, **table = qualities;
static uint8_t *expected[N], *current;
static uint64_t ticks[N];
static unsigned observed, predicted, total;
static uint32_t seed = 0x37bab1;

static void pointer(void *p, void *v) { memcpy(p, &v, 8); }
static void number(void *p, double x) { memcpy(p, &x, 8); }
static double random_coord(void) {
    seed = seed * 1664525u + 1013904223u;
    return (double)(int32_t)seed * 0x1p-26;
}

static void observe(void *collector, void *chunk, uint64_t tick) {
    assert(chunk == current && observed < predicted);
    assert(expected[observed] == collector && ticks[observed] == tick);
    ++observed;
}

static void reference(uint8_t *collector, double x, double y, double vx, double vy) {
    double cx, cy;
    memcpy(&cx, collector + 0x1b8, 8);
    memcpy(&cy, collector + 0x1c0, 8);
    double r = (7 + collector[0x91]) * 0x1.6a09e667f3bcdp0;
    double dx = cx - x, dy = cy - y;
    double dot = dy * vy + dx * vx;
    if (dot <= 0 && dy*dy + dx*dx > r*r) return;
    double speed2 = vy*vy + vx*vx;
    double t = dot / speed2;
    double ex = x + vx*t - cx, ey = y + vy*t - cy;
    if (ey*ey + ex*ex > r*r) return;
    double duration;
    __asm__("sqrtsd %1, %0" : "=x"(duration) : "x"(r*r / speed2));
    double arrival = t - duration;
    if (arrival >= 0x1p64) return;
    expected[predicted] = collector;
    ticks[predicted++] = arrival > 0 ? (uint64_t)arrival : 0;
}

static void run(size_t n, unsigned round) {
    uint8_t *list[N];
    memcpy(platform + 0xf0, &n, 8);
    for (size_t i = 0; i < n; ++i) {
        // Replace a middle member without changing the sentinel or node addresses.
        uint8_t *c = list[i] = collectors[i == 2 && round % 2 ? N : i];
        pointer(nodes[i], i+1 == n ? platform+0xd0 : nodes[i+1]);
        pointer(nodes[i]+0x20, c);
        pointer(c+0x48, prototype);
        c[0x91] = i % 2;
        number(c+0x1b8, i < 2 ? 10 : random_coord());
        number(c+0x1c0, i < 2 ? (7+i)*0x1.6a09e667f3bcdp0 : random_coord());
    }
    for (unsigned j = 0; j < 2; ++j) {
        current = chunks[j];
        double x = j ? random_coord() : 0, y = j ? random_coord() : 0;
        double vx = j ? random_coord() : (round % 3 == 0 ? 0 : (round % 3 == 1 ? 1 : 0x1p-80));
        double vy = j ? random_coord() : -0.5;
        double motion[] = {x, y, vx, vy};
        memcpy(current + 0x20, motion, sizeof(motion));
        observed = predicted = 0;
        for (size_t i = 0; i < n; ++i) reference(list[i], x, y, vx, vy + 0.5);
        assert(spawn(platform, current, frame+sizeof(frame), offsets+j*16, &table, observe));
        assert(observed == predicted);
        total += observed;
    }
}

int main(void) {
    if (!__builtin_cpu_supports("avx2")) { puts("SKIP fanout needs AVX2"); return 0; }
    spawn = dlsym(RTLD_DEFAULT, "fa_test_acf_spawn");
    assert(spawn);
    pointer(frame+sizeof(frame)-0x30, effect);
    pointer(frame+sizeof(frame)-0x90, offsets+sizeof(offsets));
    pointer(effect+0x30, offsets);
    pointer(platform+0xe0, nodes);
    number(platform+0x2e0, 0.5);
    pointer(prototype+0x520, radius);
    number(radius+0xa8, 7);
    number(quality[1]+0x400, 1);
    for (unsigned i = 0; i < 20000; ++i) run(4+(i/2)%32, i);
    // Inconsistent tree length must bail before emitting even one offer.
    size_t count = N;
    memcpy(platform+0xf0, &count, 8);
    pointer(nodes[3], platform+0xd0);
    assert(!spawn(platform, chunks[0], frame+sizeof(frame), offsets, &table, observe));
    assert(total > 10000);
    printf("PASS ac_fanout %u ordered offers\n", total);
}
