// Differential coverage for both inlined TransportLine operations. Build the
// answer from absolute positions before encoding any ring slots or hints.
#include <assert.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int (*seek)(const uint8_t *, int32_t, int, uint32_t *, uint32_t *, uint32_t *);
static uint32_t seed = 0x2128b317, checks, paths[5];
static uint32_t draw(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

enum { MAX_ITEMS = 320 };
static uint8_t line[0x68], items[MAX_ITEMS * 32];
static uint32_t pos[MAX_ITEMS];
static void word(unsigned off, uint32_t v) { memcpy(line + off, &v, 4); }

static void encode(uint32_t n, uint32_t cap, uint32_t head, uint32_t after) {
    const uint8_t *base = items;
    memset(items, 0xff, sizeof(items));
    uint32_t gap = UINT32_MAX, squash = UINT32_MAX;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t d = i + 1 == n ? 0 : pos[i + 1] - pos[i];
        if (d > 64 && gap == UINT32_MAX) gap = i;
        if (d < 64 && squash == UINT32_MAX && i + 1 < n) squash = i;
        memcpy(items + ((head + i) % cap) * 32, &d, 4);
    }
    word(0x38, pos[0]);
    word(0x3c, after);
    word(0x44, gap);
    word(0x48, squash);
    word(0x4c, pos[n - 1] + after);
    memcpy(line + 0x50, &base, sizeof(base));
    word(0x58, cap);
    word(0x5c, head);
    word(0x60, n);
}

static void check(uint32_t n, int32_t q, int by_index) {
    uint32_t i, p, reads, want = 0;
    if (by_index) want = (uint32_t)q;
    else while (want < n && (int32_t)pos[want] < q) ++want;
    int path = seek(line, q, by_index, &i, &p, &reads);
    assert(path > 0 && path < 5);
    assert(i == want && p == pos[want < n ? want : n - 1]);
    assert(reads < n);
    if (path <= 2) assert(reads == 0);
    if (by_index) assert(reads <= want && reads <= n - 1 - want);
    ++paths[path];
    ++checks;
}

static void fallback(int32_t q, int by_index) {
    uint32_t i, p, reads;
    assert(seek(line, q, by_index, &i, &p, &reads) == 0);
    assert(i == UINT32_MAX && p == pos[0]);
}

int main(void) {
    seek = dlsym(RTLD_DEFAULT, "fa_test_tl_seek");
    assert(seek);
    const uint32_t steps[] = {0, 1, 63, 64, 65, 129};
    // Exhaust short patterns including ties across the physical wrap.
    for (uint32_t n = 1, cases = 1; n <= 6; ++n, cases *= 6) {
        for (uint32_t c = 0; c < cases; ++c) {
            uint32_t bits = c;
            pos[0] = 0;
            for (uint32_t i = 1; i < n; ++i, bits /= 6)
                pos[i] = pos[i - 1] + steps[bits % 6];
            encode(n, n, draw() % n, 1);
            for (uint32_t i = 0; i < n; ++i) {
                check(n, i, 1);
                for (int d = -1; d <= 1; ++d) check(n, (int32_t)pos[i] + d, 0);
            }
        }
    }
    for (int trial = 0; trial < 50000; ++trial) {
        uint32_t n = 8 + draw() % 280, cap = n + draw() % 32, prefix = draw() % n;
        pos[0] = draw() % 500;
        for (uint32_t i = 1; i < n; ++i) {
            uint32_t d = i <= prefix ? 64 : (draw() & 1) ? steps[draw() % 6] : draw() % 2048;
            pos[i] = pos[i - 1] + d;
        }
        encode(n, cap, draw() % cap, 1 + draw() % 1200);
        check(n, draw() % n, 1);
        check(n, n - 1, 1);
        check(n, pos[prefix], 0);
        check(n, pos[prefix] + 1, 0);
        check(n, draw() % (pos[n - 1] + 500), 0);
        check(n, pos[draw() % n], 0);
        check(n, pos[n - 1], 0);
        check(n, pos[n - 1] + 1, 0);
    }
    for (unsigned i = 1; i < 5; ++i) assert(paths[i]);

    pos[0] = INT32_MAX - 65;
    pos[1] = INT32_MAX - 1;
    encode(2, 2, 1, 1);
    check(2, INT32_MIN, 0);
    check(2, INT32_MAX - 1, 0);
    check(2, INT32_MAX, 0);
    fallback(-1, 1);
    fallback(2, 1);
    // Bad endpoints, markers, deque metadata and a step outside the line.
    pos[0] = 5; pos[1] = 100; pos[2] = 300;
    encode(3, 3, 0, 1);
    word(0x3c, 0); fallback(50, 0);
    word(0x3c, 301); fallback(50, 0);
    word(0x3c, 1); word(0x44, 2); fallback(50, 0);
    word(0x44, UINT32_MAX); fallback(50, 0);
    word(0x44, 0); word(0x48, 0); fallback(50, 0);
    word(0x48, 3); fallback(50, 0);
    word(0x48, UINT32_MAX); word(0x58, 2); fallback(50, 0);
    word(0x58, 3); word(0x5c, 3); fallback(50, 0);
    word(0x5c, 0); word(0x60, 0); fallback(50, 0);
    word(0x60, 3); memset(items, 0xff, sizeof(items));
    fallback(50, 0); fallback(299, 0);
    memset(line + 0x50, 0, 8); fallback(50, 0);
    // Plausible but stale metadata: shadow must catch the wrong prediction.
    encode(3, 3, 0, 1);
    word(0x44, 1);
    uint32_t i, p, reads;
    assert(seek(line, 60, 0, &i, &p, &reads) == -1);
    printf("tl_seek: %u differential checks passed\n", checks);
    return 0;
}
