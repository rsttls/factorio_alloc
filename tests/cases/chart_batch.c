// Independent byte fixtures for libstdc++ MapTick buckets and the two
// sparse grids. Only active cells have both a chunk and a subchart.
#include <assert.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int (*submit)(uint8_t *, uint64_t);
static uint32_t (*drain)(uint8_t *, uint8_t *, uint8_t *, uint64_t, int);
static uint32_t seed = 0x213af211;
static uint32_t draw(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

enum { WIDTH = 16, N = WIDTH * WIDTH, WORDS = N / 64 };
static uint8_t chart[0xe0], surface[0x30], node[3][64], cols[2][WIDTH * 16];
static uint8_t *grid[2][N], chunks[N][0x14a8];
static uint64_t bits[WORDS], ticks[N], ring[N];
static void ptr(void *p, void *v) { memcpy(p, &v, 8); }
static void word(void *p, uint32_t v) { memcpy(p, &v, 4); }
static void wide(void *p, uint64_t v) { memcpy(p, &v, 8); }
static uint32_t read32(void *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static uint64_t xy(unsigned i) {
    return (uint32_t)(i / WIDTH - 8) | ((uint64_t)(uint32_t)(i % WIDTH - 8) << 32);
}

static unsigned key(unsigned i) {
    int x = (int)(i / WIDTH) - 8, y = (int)(i % WIDTH) - 8;
    unsigned a = x < 0 ? -2*x-1 : 2*x, b = y < 0 ? -2*y-1 : 2*y, k = 0;
    for (unsigned j = 0; j < 4; ++j) {
        k |= ((a >> j) & 1) << (j*2);
        k |= ((b >> j) & 1) << (j*2+1);
    }
    return k;
}

static void setup(void) {
    for (int d = 0; d < 2; ++d) {
        uint8_t *m = d ? surface : chart;
        ptr(m + 24, cols[d]);
        word(m + 32, -8); word(m + 36, 8);
        for (int x = 0; x < WIDTH; ++x) {
            uint8_t *col = cols[d] + x * 16;
            ptr(col, grid[d] + x * WIDTH);
            word(col + 8, -8); word(col + 12, 8);
        }
    }
    ptr(chart + 0x58, bits);
    ptr(chart + 0x60, bits + WORDS);
    ptr(chart + 0x80, node[1]);
    ptr(node[1] + 16, node[0]);
    ptr(node[1] + 24, node[2]);
    for (int i = 0; i < 3; ++i) {
        wide(node[i]+32, 99+i);
        ptr(node[i]+40, ring);
    }
    for (unsigned i = 0; i < N; ++i) {
        grid[0][i] = (uint8_t *)&ticks[i];
        grid[1][i] = chunks[i];
    }
}

static void request_test(void) {
    for (unsigned t = 0; t < 24000; ++t) {
        unsigned i = draw()%N, k = key(i);
        unsigned cap = 1+draw()%N, n = draw()%(cap+1), head = draw()%cap;
        unsigned b = draw()%3;
        uint8_t *h = node[b];
        word(h+48,cap); word(h+52,head); word(h+56,n);
        ticks[i] = 99+b;
        memset(bits,0,sizeof(bits));
        uint64_t mask = UINT64_C(1) << (k%64);
        int dup = draw()%7 == 0;
        if (dup) bits[k/64] = mask;
        int missing = draw()%11 == 0;
        if (missing) ticks[i] = 102;
        unsigned slot = (head+n)%cap;
        ring[slot] = 0xdeadbeef;
        int expected = dup ? 2 : (missing || n == cap) ? 0 : 1;
        assert(submit(chart,xy(i)) == expected);
        assert(read32(h+56) == n + (expected == 1) && read32(h+52) == head);
        assert(ring[slot] == (expected == 1 ? xy(i) : 0xdeadbeef));
        assert(bits[k/64] == (expected ? mask : 0));
    }
    memset(bits,0,sizeof(bits));
    assert(submit(chart, UINT64_C(0x7fffffff80000000)) == 0);
    ptr(chart+0x60,bits);
    assert(submit(chart,0) == 0);
    ptr(chart+0x60,bits+WORDS);
}

static void drain_test(void) {
    uint8_t *h = node[1];
    unsigned total = 0;
    const uint64_t now = UINT64_C(0x100000003);
    for (int t = 0; t < 20000; ++t) {
        unsigned cap = 1 + draw()%N, head = draw()%cap, n = draw()%(cap+1);
        unsigned start = draw()%N, step = (draw()%N)|1;
        unsigned stop = draw()%(n+1), fault = draw()%6;
        unsigned expect = n < 2 ? 0 : stop < n-1 ? stop : n-1;
        uint64_t want[WORDS], before[WORDS], ref[N];
        for (unsigned j = 0; j < WORDS; ++j) bits[j] = UINT64_MAX;
        word(h+48,cap); word(h+52,head); word(h+56,n);
        for (unsigned j = 0; j < n; ++j) {
            unsigned i = (start + step*j)%N, k = key(i);
            ticks[i] = 100;
            wide(chunks[i]+0x14a0,99);
            ring[(head+j)%cap] = xy(i);
            if (j != stop) continue;
            if (fault == 0) grid[0][i] = NULL;
            if (fault == 1) grid[1][i] = NULL;
            if (fault == 2) wide(chunks[i]+0x14a0,100);
            if (fault == 3) wide(chunks[i]+0x14a0,101);
            if (fault == 4) bits[k/64] &= ~(UINT64_C(1) << (k%64));
            if (fault == 5) ring[(head+j)%cap] = UINT64_C(0x8000000000000008);
        }
        memcpy(want,bits,sizeof(bits)); memcpy(before,bits,sizeof(bits));
        memcpy(ref,ticks,sizeof(ticks));
        assert(drain(chart,surface,h,now,1) == (expect != 0));
        assert(!memcmp(before,bits,sizeof(bits)) && !memcmp(ref,ticks,sizeof(ticks)));
        assert(read32(h+52) == head && read32(h+56) == n);
        for (unsigned j = 0; j < expect; ++j) {
            unsigned i = (start + step*j)%N, k = key(i);
            ref[i] = now;
            want[k/64] &= ~(UINT64_C(1) << (k%64));
        }
        assert(drain(chart,surface,h,now,0) == expect);
        assert(!memcmp(want,bits,sizeof(bits)) && !memcmp(ref,ticks,sizeof(ticks)));
        assert(read32(h+52) == (head+expect)%cap && read32(h+56) == n-expect);
        unsigned i = (start + step*stop)%N;
        grid[0][i] = (uint8_t *)&ticks[i]; grid[1][i] = chunks[i];
        total += expect;
    }
    assert(total > 500000);
    printf("PASS chart_batch 24000 requests, 20000 queues, %u clean pops\n",total);
}

int main(void) {
    if (!__builtin_cpu_supports("bmi2")) { puts("SKIP chart_batch needs BMI2"); return 0; }
    submit = dlsym(RTLD_DEFAULT,"fa_test_chart_submit");
    drain = dlsym(RTLD_DEFAULT,"fa_test_chart_drain");
    assert(submit && drain);
    setup();
    request_test();
    drain_test();
    return 0;
}
