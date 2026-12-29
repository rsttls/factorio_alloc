// Check the inlined blend selector's two scratch reads against the live
// limits. Supply arbitrary scores so the winner need not be near either end.
#include <assert.h>
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static size_t (*limit)(const uint8_t *, size_t, size_t, size_t, size_t, int, int *);
static uint8_t storage[512];
static uint8_t *const frame = storage + sizeof(storage);
static uint32_t seed = 0x102128U;
static uint32_t draw(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static void inputs(size_t from, size_t to, float len, float step, float goal, float stride) {
    uintptr_t f[] = {0x1000, 0x1000 + from * 4};
    uintptr_t t[] = {0x2000, 0x2000 + to * 4};
    memcpy(frame - 0x180, f, sizeof(f));
    memcpy(frame - 0x1c0, t, sizeof(t));
    memcpy(frame - 0x1cc, &len, 4);
    memcpy(frame - 0x188, &step, 4);
    memcpy(frame - 0x1d0, &goal, 4);
    memcpy(frame - 0x1c8, &stride, 4);
}

static void fallback(size_t n, size_t minimum) {
    for (int mode = 1; mode <= 3; mode++) {
        int shadow;
        assert(limit(frame, n, minimum, 1, 0, mode, &shadow) == n);
        assert(!shadow);
    }
}

int main(void) {
    limit = dlsym(RTLD_DEFAULT, "fa_test_acb_limit");
    assert(limit);
    int shadow;
    inputs(8, 8, 0, .3f, 2.4f, .3f);
    assert(limit(frame, 8, 0, 0, 0, 1, &shadow) == 1);
    assert(limit(frame, 8, 0, 1, 0, 3, &shadow) == 8 && shadow == 1);
    // Mismatches must be observable without shortening the native buffers.
    assert(limit(frame, 8, 0, 2, 0, 3, &shadow) == 8 && shadow == -1);
    assert(limit(frame, 8, 0, 1, 1, 3, &shadow) == 8 && shadow == -1);
    inputs(8, 8, 5, 1, 8, 1);
    fallback(8, 0);
    fallback(7, 1);
    inputs(8, 8, 9, 1, 9, 1);
    fallback(8, 1);
    inputs(0, 8, 0, 1, 8, 1);
    fallback(8, 1);
    inputs(8, 0, 0, 1, 8, 1);
    fallback(8, 1);
    inputs(65537, 8, 0, 1, 8, 1);
    fallback(65537, 1);
    const float bad[] = {-1, -0.0f, NAN, INFINITY, 0x1p-140f, 0x1p22f};
    for (unsigned i = 0; i < sizeof(bad)/sizeof(*bad); i++) {
        inputs(8, 8, bad[i], 1, 8, 1);
        fallback(8, 1);
        inputs(8, 8, 0, bad[i], 8, 1);
        fallback(8, 1);
        inputs(8, 8, 0, 1, bad[i], 1);
        fallback(8, 1);
        inputs(8, 8, 0, 1, 8, bad[i]);
        fallback(8, 1);
    }
    inputs(8, 8, 0, 0, 8, 1);
    fallback(8, 1);
    inputs(8, 8, 0, 1, 8, 0);
    fallback(8, 1);

    unsigned adjusted = 0, partial = 0;
    for (unsigned trial = 0; trial < 50000; trial++) {
        size_t from = 1 + draw() % 128, to = 1 + draw() % 128;
        size_t n = from > to ? from : to, minimum = 1 + draw() % 8;
        float step = (1 + draw() % 100) / 100.f;
        float stride = (1 + draw() % 100) / 100.f;
        float len = (draw() % (from + 1)) * step, goal = to * stride;
        // Test the f32 values immediately on either side of a step boundary.
        if (trial % 4 == 0) len = 0;
        else if (len && trial % 4 != 1) {
            uint32_t bits;
            memcpy(&bits, &len, 4);
            bits += (trial & 1) ? 1U : UINT32_MAX;
            memcpy(&len, &bits, 4);
        }
        inputs(from, to, len, step, goal, stride);
        size_t k = (size_t)(len / step), target = (size_t)(goal / stride);
        if (k > target) k = target;
        if (!k) k = 1;
        size_t cap = limit(frame, n, minimum, 0, 0, 2, &shadow);
        assert(cap == k && !shadow);
        assert(limit(frame, n, minimum, 0, 0, 1, &shadow) == (len ? n : 1));
        if (len && k < n) partial++;
        size_t winner = 0;
        float best = INFINITY;
        for (size_t i = 0; i < k; i++) {
            assert(i < cap);
            float score = (2 * (k - 1 - i)) * step + (draw() % 5000) * .01f;
            if (score < best) { winner = i; best = score; }
        }
        size_t j = winner;
        if (j > minimum) j -= minimum - 1;
        if (j != winner) adjusted++;
        assert(j < cap);
        assert(limit(frame, n, minimum, k, winner, 3, &shadow) == n && shadow == 1);
    }
    assert(partial > 10000 && adjusted > 10000);
    printf("PASS 50000 blend bounds, %u partial, %u adjusted winners\n", partial, adjusted);
    return 0;
}
