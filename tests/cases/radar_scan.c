#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


typedef struct {
    uintptr_t upd_addr;
    size_t    upd_len;
    uintptr_t hook_addr;
    uintptr_t resume_addr;
    uint8_t   hook_orig[16];
    uint8_t   hook_len;
    uintptr_t missing_exit;
    uintptr_t miss_resume;
    uint8_t   miss_orig[16];
    uint8_t   miss_len;
    uintptr_t selected_exit;
    uintptr_t sel_resume;
    uint8_t   sel_orig[16];
    uint8_t   sel_len;
    int32_t   chart_slot;
    int32_t   sel_slot;
    int32_t   miss_slot;
    int32_t   radar_slot;
    int32_t   radius_slot;
    uint32_t  ent_pos_off;
    uint32_t  ent_surf_off;
    uint32_t  surf_idx_off;
    uint32_t  surf_mgs_off;
    uint32_t  mgs_w_off;
    uint32_t  mgs_h_off;
    uint32_t  chart_cols_off;
    uint32_t  chart_xlo_off;
    uint32_t  chart_xhi_off;
    uint32_t  chart_req_beg_off;
    uint32_t  chart_req_end_off;
    uint8_t   valid;
    uint8_t   fail_step;
} TestRadarScanInfo;

typedef int (*fa_test_rscan_run_mode_fn)(const TestRadarScanInfo *info, int mode,
                                          const uint8_t *chart, const uint8_t *radar,
                                          uint64_t packed_center, int32_t radius,
                                          uint64_t *out_kind, uint64_t *out_pos);

typedef struct {
    const uint64_t *const *entries;
    int32_t y_lo;
    int32_t y_hi;
} TestCol;

enum { W = 64, H = 32, MAX_R = 19 };

static uint32_t rng_state = 0x12345678u;
static uint32_t xrand(void) {
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static uint64_t ref_zigzag(int32_t v) {
    uint32_t u = (uint32_t)v;
    return (uint64_t)((u << 1) ^ (0u - (u >> 31)));
}

static uint64_t ref_morton(int32_t x, int32_t y) {
    uint64_t zx = ref_zigzag(x);
    uint64_t zy = ref_zigzag(y);
    uint64_t key = 0;
    for (int i = 0; i < 32; i++) {
        key |= ((zx >> i) & 1ULL) << (2 * i);
        key |= ((zy >> i) & 1ULL) << (2 * i + 1);
    }
    return key;
}

static uint64_t ref_pack(int32_t x, int32_t y) {
    return (uint64_t)(uint32_t)x | ((uint64_t)(uint32_t)y << 32);
}

static void ref_scan(const uint8_t *chart, const uint8_t *radar,
                     const TestRadarScanInfo *info,
                     int32_t cx, int32_t cy, int32_t r,
                     uint64_t *out_kind, uint64_t *out_pos) {
    if (r < 1 || r > MAX_R) { *out_kind = 2; *out_pos = 0; return; }
    const uint8_t *surf = *(const uint8_t *const *)(radar + info->ent_surf_off);
    const uint8_t *mgs  = *(const uint8_t *const *)(surf + info->surf_mgs_off);
    uint32_t mw = *(const uint32_t *)(mgs + info->mgs_w_off);
    uint32_t mh = *(const uint32_t *)(mgs + info->mgs_h_off);
    int64_t min_tx = -(int64_t)(mw >> 1), max_tx = (int64_t)(((uint64_t)mw + 1ULL) >> 1);
    int64_t min_ty = -(int64_t)(mh >> 1), max_ty = (int64_t)(((uint64_t)mh + 1ULL) >> 1);
    int64_t x0 = (int64_t)cx - r, x1 = (int64_t)cx + r;
    int64_t y0 = (int64_t)cy - r, y1 = (int64_t)cy + r;
    if ((x0 * 32) < min_tx || ((x1 * 32) + 31) >= max_tx ||
        (y0 * 32) < min_ty || ((y1 * 32) + 31) >= max_ty) {
        *out_kind = 2; *out_pos = 0; return;
    }
    const TestCol *cols = *(const TestCol *const *)(chart + info->chart_cols_off);
    int32_t xlo = *(const int32_t *)(chart + info->chart_xlo_off);
    int32_t xhi = *(const int32_t *)(chart + info->chart_xhi_off);
    if (!cols || x0 < xlo || x1 >= xhi) { *out_kind = 2; *out_pos = 0; return; }
    for (int32_t x = cx - r; x <= cx + r; x++) {
        TestCol c = cols[x - xlo];
        if (!c.entries || y0 < c.y_lo || y1 >= c.y_hi) { *out_kind = 2; *out_pos = 0; return; }
    }
    const uint64_t *rb = *(const uint64_t *const *)(chart + info->chart_req_beg_off);
    const uint64_t *re = *(const uint64_t *const *)(chart + info->chart_req_end_off);
    uint64_t words = (rb == re) ? 0ULL : (uint64_t)(re - rb);

    uint64_t best = UINT64_MAX;
    int32_t bx = cx, by = cy;
    for (int rad = 0; rad <= r; rad++) {
        int32_t x = cx - rad, y = cy - rad;
        int steps = rad ? (8 * rad) : 1;
        for (int k = 0; k < steps; k++) {
            uint64_t z = ref_morton(x, y);
            int pending = ((z >> 6) < words) && (((rb[z >> 6] >> (z & 63U)) & 1ULL) != 0);
            if (!pending) {
                TestCol c = cols[x - xlo];
                const uint64_t *sc = c.entries[y - c.y_lo];
                if (!sc) { *out_kind = 1; *out_pos = ref_pack(x, y); return; }
                if (*sc < best) { best = *sc; bx = x; by = y; }
            }
            if (k < 2 * rad) x++;
            else if (k < 4 * rad) y++;
            else if (k < 6 * rad) x--;
            else y--;
        }
    }
    *out_kind = 0;
    *out_pos = ref_pack(bx, by);
}

static uint64_t check_queue(fa_test_rscan_run_mode_fn run, const TestRadarScanInfo *info,
                            const uint8_t *chart, const uint8_t *radar,
                            int cx, int cy, int r, int mode) {
    uint64_t rk, rp, gk, gp;
    ref_scan(chart, radar, info, cx, cy, r, &rk, &rp);
    assert(run(info, mode, chart, radar, ref_pack(cx, cy), r, &gk, &gp));
    assert(gk == rk && gp == rp);
    return rp;
}

int main(void) {
    if (!__builtin_cpu_supports("bmi2")) {
        puts("SKIP radar_scan (requires BMI2)");
        return 0;
    }
    static uint8_t chart[128], radar[256], surf[256], mgs[256];
    static TestCol cols[W];
    static const uint64_t *ptrs[W * W];
    static uint64_t ticks[W * W];
    static uint64_t bits[4096];

    TestRadarScanInfo info;
    memset(&info, 0, sizeof(info));
    info.ent_surf_off = 0x70;
    info.surf_idx_off = 0x28;
    info.surf_mgs_off = 0xd8;
    info.mgs_w_off = 0xc8;
    info.mgs_h_off = 0xcc;
    info.chart_cols_off = 0x18;
    info.chart_xlo_off = 0x20;
    info.chart_xhi_off = 0x24;
    info.chart_req_beg_off = 0x58;
    info.chart_req_end_off = 0x60;
    info.valid = 1;

    uint8_t *psurf = surf;
    uint8_t *pmgs = mgs;
    memcpy(radar + info.ent_surf_off, &psurf, 8);
    memcpy(surf + info.surf_mgs_off, &pmgs, 8);
    uint32_t mw = W * 32, mh = W * 32;
    memcpy(mgs + info.mgs_w_off, &mw, 4);
    memcpy(mgs + info.mgs_h_off, &mh, 4);

    for (int x = 0; x < W; x++) {
        cols[x].entries = &ptrs[x * W];
        cols[x].y_lo = -H;
        cols[x].y_hi = H;
        for (int y = 0; y < W; y++) {
            ticks[x * W + y] = xrand() % 64;
            ptrs[x * W + y] = &ticks[x * W + y];
        }
    }
    const TestCol *pcols = cols;
    int32_t xlo = -H, xhi = H;
    const uint64_t *rb = bits, *re = bits + 4096;
    memcpy(chart + info.chart_cols_off, &pcols, 8);
    memcpy(chart + info.chart_xlo_off, &xlo, 4);
    memcpy(chart + info.chart_xhi_off, &xhi, 4);
    memcpy(chart + info.chart_req_beg_off, &rb, 8);
    memcpy(chart + info.chart_req_end_off, &re, 8);

    fa_test_rscan_run_mode_fn run_mode =
        (fa_test_rscan_run_mode_fn)dlsym(RTLD_DEFAULT, "fa_test_rscan_run_mode");
    void (*invalidate)(void) = dlsym(RTLD_DEFAULT, "fa_test_rq_invalidate");
    int (*coverage)(void) = dlsym(RTLD_DEFAULT, "fa_test_rq_coverage");
    int (*probes)(void) = dlsym(RTLD_DEFAULT, "fa_test_rq_probes");
    assert(run_mode && invalidate && coverage && probes && probes());
    static const int modes[4] = {1, 3, 4, 5};
    for (int t = 0; t < 2000; t++) {
        int32_t r = (t % 22);
        int32_t cx = (int32_t)(xrand() % 41) - 20;
        int32_t cy = (int32_t)(xrand() % 41) - 20;
        if (t % 5 == 0) {
            for (int i = 0; i < W * W; i++) {
                ticks[i] = (t % 10 == 0) ? 0ULL : ((t % 10 == 5) ? UINT64_MAX : (xrand() % 32));
                ptrs[i] = ((xrand() % 40) == 0) ? NULL : &ticks[i];
            }
            for (int i = 0; i < 64; i++) bits[i] = ((uint64_t)xrand() << 32) | xrand();
        }
        uint64_t rk = 0, rp = 0;
        ref_scan(chart, radar, &info, cx, cy, r, &rk, &rp);
        for (int m = 0; m < 4; m++) {
            uint64_t gk = 0, gp = 0;
            assert(run_mode(&info, modes[m], chart, radar, ref_pack(cx, cy), r, &gk, &gp) == 1);
            assert(gk == rk && gp == rp);
        }
    }

    // Persist the same cache through many searches. Refresh winners, mutate
    // unrelated cells, toggle requests, and occasionally simulate chart resets.
    memset(bits, 0, sizeof(bits));
    for (int i = 0; i < W * W; i++) {
        ticks[i] = xrand() % 3;
        ptrs[i] = &ticks[i];
    }
    invalidate();
    for (int t = 0; t < 6000; t++) {
        int32_t r = (t & 1) ? 14 : 19;
        int32_t cx = (t % 3) - 1, cy = -2;
        if (t % 397 == 0) {
            invalidate();
            for (int i = 0; i < W * W; i++) ticks[i] = xrand() % 16;
        }
        if (t % 97 == 0) memset(bits, 0xff, sizeof(bits));
        if (t % 97 == 1) memset(bits, 0, sizeof(bits));
        for (int j = 0; j < 17; j++) {
            int x = (int)(xrand() % 39) - 19, y = (int)(xrand() % 39) - 19;
            uint64_t z = ref_morton(x, y);
            bits[z >> 6] ^= 1ULL << (z & 63U);
            ticks[(x+H)*W + y+H] += xrand() % 8;
        }
        uint64_t pos = check_queue(run_mode, &info, chart, radar, cx, cy, r, 6 + (t % 5 == 0));
        int x = (int32_t)pos, y = (int32_t)(pos >> 32);
        if (t & 4) {
            uint64_t z = ref_morton(x, y);
            bits[z >> 6] |= 1ULL << (z & 63U);
        } else {
            ticks[(x+H)*W + y+H] += 500;
        }
    }

    // Exercise eviction, all-pending, all-max, an unqueued hole away from
    // the old root, a pending hole, and reusing a Chart address after reset.
    memset(bits, 0, sizeof(bits));
    for (int x = -10; x <= 10; x++)
        for (int y = -10; y <= 10; y++)
            check_queue(run_mode, &info, chart, radar, x, y, 4, 6);
    invalidate();
    memset(ticks, 0xff, sizeof(ticks));
    check_queue(run_mode, &info, chart, radar, -2, 1, 19, 6);
    memset(bits, 0xff, sizeof(bits));
    check_queue(run_mode, &info, chart, radar, -2, 1, 19, 6);
    memset(bits, 0, sizeof(bits));
    check_queue(run_mode, &info, chart, radar, -2, 1, 19, 6);
    invalidate();
    int cell = (H+8)*W + H+7;
    ptrs[cell] = NULL;
    check_queue(run_mode, &info, chart, radar, -2, 1, 19, 6);
    uint64_t z = ref_morton(8, 7);
    bits[z >> 6] = 1ULL << (z & 63U);
    check_queue(run_mode, &info, chart, radar, -2, 1, 19, 6);
    ptrs[cell] = &ticks[cell];
    check_queue(run_mode, &info, chart, radar, -2, 1, 19, 6);
    invalidate();
    bits[z >> 6] = 0;
    ticks[cell] = 0;
    assert(check_queue(run_mode, &info, chart, radar, -2, 1, 19, 6) == ref_pack(8, 7));
    check_queue(run_mode, &info, chart, radar, 30, 30, 19, 6);
    // Two forces can have different charts for the same surface and center.
    // The second chart also relocates its request bitmap between calls.
    static uint8_t other[sizeof(chart)];
    static TestCol other_cols[W];
    static const uint64_t *other_ptrs[W * W];
    static uint64_t other_ticks[W * W], other_bits[4096];
    memcpy(other, chart, sizeof(other));
    memcpy(other_cols, cols, sizeof(cols));
    for (int i = 0; i < W * W; i++) other_ptrs[i] = &other_ticks[i];
    for (int i = 0; i < W; i++) other_cols[i].entries = other_ptrs + W*i;
    pcols = other_cols;
    memcpy(other + info.chart_cols_off, &pcols, 8);
    assert(check_queue(run_mode, &info, other, radar, -2, 1, 19, 6) == ref_pack(-2, 1));
    rb = other_bits;
    re = rb + 4096;
    memcpy(other + info.chart_req_beg_off, &rb, 8);
    memcpy(other + info.chart_req_end_off, &re, 8);
    z = ref_morton(-2, 1);
    other_bits[z >> 6] = 1ULL << (z & 63U);
    assert(check_queue(run_mode, &info, other, radar, -2, 1, 19, 6) == ref_pack(-3, 0));
    assert(check_queue(run_mode, &info, chart, radar, -2, 1, 19, 6) == ref_pack(8, 7));
    assert(coverage());

    // Deliberately omit a required invalidation on a hidden decrease.
    // Shadow must return the correct result and retire the queue. A second
    // hidden decrease in live mode must then also return the scan result.
    ticks[cell] = 20;
    check_queue(run_mode, &info, chart, radar, -2, 1, 19, 7);
    ticks[H*W + H] = 5;
    assert(check_queue(run_mode, &info, chart, radar, -2, 1, 19, 7) == ref_pack(0, 0));
    ticks[H*W + H + 1] = 2;
    assert(check_queue(run_mode, &info, chart, radar, -2, 1, 19, 6) == ref_pack(0, 1));

    printf("PASS radar_scan\n");
    return 0;
}
