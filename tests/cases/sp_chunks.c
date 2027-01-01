// FA_SP_CHUNKS: the block-wise asteroid chunk loop against a plain model of the
// native one. Positions, flags, removal order and the chunks handed back must agree.
#define _GNU_SOURCE
#include <emmintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define FA_TEST_HOOK __attribute__((weak))
#include "../lib/fa_test_api.h"

#define MAX_N 1500
#define COLS  6
#define ROWS  5
#define EMPTY 7

typedef struct { uint8_t **chunks; int32_t lo, hi; } Column;

static _Alignas(64) uint8_t own[MAX_N * 64], ref[MAX_N * 64];
static _Alignas(16) uint8_t frame_mem[0x200];
static uint8_t platform[0x200], surface[0x100];
static uint8_t *const frame = frame_mem + 0x180;
static Column cols[COLS];
static uint8_t *rows[COLS][ROWS];
static uint32_t own_list[MAX_N], ref_list[MAX_N];
static uint32_t rng = 12345;

static uint32_t rnd(uint32_t n) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng % n; }
static double rndf(double lo, double hi) { return lo + (hi - lo) * (double)rnd(1000000) / 1e6; }
static void put(uint8_t *p, double v) { memcpy(p, &v, 8); }
static double get(const uint8_t *p) { double v; memcpy(&v, p, 8); return v; }

// 0 keep, 1 remove, 2 native code decides. Also moves the chunk
static int model(uint8_t *c, double dx, double dy) {
    volatile double mx = get(c + 0x30) + dx, my = get(c + 0x38) + dy;
    double ox = get(c + 0x20), oy = get(c + 0x28);
    volatile double x = mx + ox, y = my + oy;
    put(c + 0x20, x);
    put(c + 0x28, y);
    int32_t ax = (int32_t)(ox * 256.0), ay = (int32_t)(oy * 256.0), bx = (int32_t)(x * 256.0), by = (int32_t)(y * 256.0);
    if (ax >> 8 == bx >> 8 && ay >> 8 == by >> 8) return 0;
    if (ax >> 13 != bx >> 13 || ay >> 13 != by >> 13 || (c[0x1c] & 6) != 2) {
        int cx = bx >> 13, cy = by >> 13;
        int32_t x0, x1;
        memcpy(&x0, surface + 0x20, 4);
        memcpy(&x1, surface + 0x24, 4);
        if (cx < x0 || cx >= x1) return 1;
        Column *k = &cols[cx - x0];
        if (!k->chunks || cy < k->lo || cy >= k->hi || !k->chunks[cy - k->lo]) return 1;
        uint8_t *m = k->chunks[cy - k->lo];
        if (m[0x1424] < 0x32) return 1;
        uint16_t t, any;
        memcpy(&t, m + 0x20 + ((bx >> 8) & 31) * 96 + ((by >> 8) & 31) * 3, 2);
        if (t != EMPTY) return 2;
        memcpy(&any, m + 0x14ee, 2);
        c[0x1c] = (uint8_t)((c[0x1c] & ~4) | 2 | (any ? 4 : 0));
    }
    if (get(frame - 0xe0) <= x && (frame[-0x80] & 1) && get(frame - 0xc0) <= y &&
        x <= get(frame - 0xd0) && y <= get(frame - 0x78)) return 0;
    volatile double a = (get(frame - 0x90) - x) * get(c + 0x30), b = (get(frame - 0x88) - y) * get(c + 0x38);
    return a + b <= 0.0;
}

static void set_ptr(uint8_t *at, const void *p) { memcpy(at, &p, sizeof(p)); }
static uint32_t *get_ptr(const uint8_t *at) { uint32_t *p; memcpy(&p, at, sizeof(p)); return p; }

static int round_trip(uint32_t n, uint32_t cap, double speed) {
    double dx = rndf(-speed, speed), dy = rndf(-speed, speed);
    put(frame - 0xa0, dx);
    put(frame - 0x98, dy);
    for (uint32_t i = 0; i < n * 64; i++) own[i] = (uint8_t)rnd(256);
    for (uint32_t i = 0; i < n; i++) {
        put(own + i * 64 + 0x20, rndf(-110, 100));
        put(own + i * 64 + 0x28, rndf(-90, 90));
        put(own + i * 64 + 0x30, rndf(-0.1, 0.1));
        put(own + i * 64 + 0x38, rndf(-0.1, 0.1));
    }
    memcpy(ref, own, n * 64);
    set_ptr(platform + 0x98, own_list);
    set_ptr(platform + 0xa0, own_list);
    set_ptr(platform + 0xa8, own_list + cap);
    uint32_t rl = 0, at = 0; // at: next chunk the model looks at
    uint8_t *cur = own, *end = own + n * 64;
    uint64_t idx = 0;
    if (!n) return 1; // the native code never enters the loop with an empty list
    for (;;) {
        FaSpcTestOut out;
        int r = fa_test_sp_chunks_run(cur, end, idx, frame, platform, EMPTY, &out);
        uint32_t stop = r ? (uint32_t)out.idx : n;
        if (out.cur != own + (size_t)stop * 64 || stop < at || stop > n) { fprintf(stderr, "FAIL stop at %u\n", stop); return 0; }
        for (; at < stop; at++) {
            int m = model(ref + at * 64, dx, dy);
            if (m == 2) { fprintf(stderr, "FAIL chunk %u belongs to the native code\n", at); return 0; }
            if (m == 1) ref_list[rl++] = at;
        }
        if (!r) break;
        double ox = get(ref + at * 64 + 0x20), oy = get(ref + at * 64 + 0x28);
        int m = model(ref + at * 64, dx, dy);
        uint32_t *e = get_ptr(platform + 0xa0);
        int full = e == get_ptr(platform + 0xa8);
        if ((r == 1 && m != 2) || (r == 2 && (m != 1 || !full))) { fprintf(stderr, "FAIL chunk %u: %d, model %d\n", at, r, m); return 0; }
        double x = get(ref + at * 64 + 0x20), y = get(ref + at * 64 + 0x28);
        int32_t want[6] = { (int32_t)(x * 256.0), (int32_t)(y * 256.0), (int32_t)(x * 256.0) >> 8, (int32_t)(y * 256.0) >> 8,
                            (int32_t)(ox * 256.0), (int32_t)(oy * 256.0) };
        if (memcmp(want, out.regs, sizeof(want)) || memcmp(out.pos, ref + at * 64 + 0x20, 16)) { fprintf(stderr, "FAIL registers of chunk %u\n", at); return 0; }
        // Act as the native code: remove the chunk, grow the list when it is full
        if (full) set_ptr(platform + 0xa8, own_list + MAX_N);
        *e = at;
        set_ptr(platform + 0xa0, e + 1);
        ref_list[rl++] = at++;
        cur = own + (size_t)at * 64;
        idx = at;
        if (cur == end) break; // the native loop ends without coming back
    }
    if (memcmp(own, ref, n * 64)) { fprintf(stderr, "FAIL chunks differ, n=%u\n", n); return 0; }
    if ((size_t)(get_ptr(platform + 0xa0) - own_list) != rl || memcmp(own_list, ref_list, rl * 4)) {
        fprintf(stderr, "FAIL removal list, %u entries expected\n", rl);
        return 0;
    }
    return 1;
}

int main(void) {
    int32_t x0 = -3, x1 = x0 + COLS;
    set_ptr(platform + 0x30, surface);
    set_ptr(surface + 0x18, cols);
    memcpy(surface + 0x20, &x0, 4);
    memcpy(surface + 0x24, &x1, 4);
    for (int c = 0; c < COLS; c++) {
        cols[c] = (Column){ c == 5 ? NULL : rows[c], -2, -2 + ROWS - (c & 1) };
        for (int r = 0; r < ROWS; r++) {
            if (rnd(8) == 0) continue;
            uint8_t *m = calloc(1, 0x1630);
            if (!m) return 1;
            m[0x1424] = rnd(8) ? 0x32 : 0x31;
            uint16_t any = (uint16_t)rnd(2), t;
            memcpy(m + 0x14ee, &any, 2);
            for (int i = 0; i < 1024; i++) {
                t = (any && rnd(10) == 0) ? 9 : EMPTY;
                memcpy(m + 0x20 + i * 3, &t, 2);
            }
            rows[c][r] = m;
        }
    }
    put(frame - 0xe0, -60.0); // left, top, right, bottom, center
    put(frame - 0xc0, -50.0);
    put(frame - 0xd0, 60.0);
    put(frame - 0x78, 50.0);
    put(frame - 0x90, 0.0);
    put(frame - 0x88, 0.0);

    static const uint32_t sizes[] = { 0, 1, 2, 63, 64, 65, 127, 128, 129, 500, MAX_N };
    for (int pass = 0; pass < 400; pass++) {
        frame[-0x80] = (uint8_t)(pass % 5 ? 0xff : 0);
        for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++)
            if (!round_trip(sizes[s], pass % 3 ? MAX_N : rnd(4), pass % 2 ? 0.3 : 3.0)) return 1;
    }
    puts("sp_chunks ok");
    return 0;
}
