// ============================================================================
// Radar::update Sector Search Geometry Reuse (FA_RADAR_SCAN)
//
// Modes:
//   0 = off (default)
//   1 = ordered axes (3,042 B ring-order table, <= 39 live col slices + BMI2
//       PDEP axis arrays on stack; 58/78 PDEPs instead of 1,682/3,042)
//   2 = shadow diagnostic + live bitwise verifier (runs both ordered-axes and
//       columns-first before the native loop without mutating game state,
//       verifies exact (exit_kind, packed_pos) at both exits)
//   3 = ordered axes + prefetchnta lookahead (PF_DIST = 12)
//   4 = columns-first (contiguous SubChart** scan, radar_rank tie-break;
//       falls through to ordered-axes over built stack arrays on unqueued hole)
//   5 = columns-first + prefetchnta lookahead (PF_DIST = 8)
//
// Self-contained: no dependency on fa_craft.c or fa_radar.c internals.
// ============================================================================

static int radar_queue_active;

#if defined(__x86_64__)
#include <immintrin.h>

#define FA_RSCAN_M          19
#define FA_RSCAN_D          39
#define FA_RSCAN_MAX        (FA_RSCAN_D * FA_RSCAN_D)
#define FA_RSCAN_ORD_PF     12
#define FA_RSCAN_COL_PF     8
#define FA_RSCAN_MAX_SURFS  8

typedef struct {
    uint64_t pos;   // RAX: (uint64_t)(uint32_t)x | ((uint64_t)(uint32_t)y << 32)
    uint64_t kind;  // RDX: 0 = selected, 1 = missing, 2 = fallback to native
} FaRadarScanResult;

typedef struct {
    const uint64_t *const *entries;
    int32_t y_lo;
    int32_t y_hi;
} FaChartCol;

typedef struct {
    uint32_t surf_idx;
    uint64_t scans;
    uint64_t holes;
    uint64_t rej_col;
} FaRscanSurfStat;

typedef struct {
    uint64_t total;
    uint64_t eligible;
    uint64_t rej_radius;
    uint64_t rej_map;
    uint64_t rej_col_x;
    uint64_t rej_col_y;
    uint64_t candidates;
    uint64_t pending_skips;
    uint64_t holes;
    uint64_t ties;
    uint64_t all_max;
    uint64_t repeat_hit128;
    uint64_t repeat_dist_sum;
    uint64_t ord_mismatch;
    uint64_t col_mismatch;
    uint64_t other_tid;
    uint64_t unpaired;
    uint64_t min_r_seen;
    uint64_t max_r_seen;
    uint64_t rad_hist[FA_RSCAN_M + 2]; // [0..19], [20] = >19
    uint64_t native_cyc;
    uint64_t ord_cyc;
    uint64_t col_cyc;
    FaRscanSurfStat surfs[FA_RSCAN_MAX_SURFS];
    uint32_t nsurfs;
} FaRscanStats;

typedef struct {
    uint64_t packed_center;
    int32_t  radius;
    uint32_t surf_idx;
} FaRscanHistEntry;

typedef struct {
    uint64_t          active;
    uint64_t          t0;
    uint64_t          packed_center;
    int32_t           radius;
    uint32_t          surf_idx;
    FaRadarScanResult ord_res;
    FaRadarScanResult col_res;
} FaRscanShadowTls;

_Alignas(64) static uint16_t rscan_path_u16[FA_RSCAN_MAX];
_Alignas(64) static uint16_t rscan_rank[FA_RSCAN_D][FA_RSCAN_D];
static int rscan_tables_ready = 0;

static uint8_t *rscan_stub_page = NULL;
static FaRscanStats rscan_stats;
static uint64_t rscan_diag_tid = 0;
static FaRscanHistEntry rscan_hist[128];
static uint32_t rscan_hist_pos = 0;
static uint32_t rscan_hist_valid = 0;
static uint32_t rscan_mism_printed = 0;

static __thread __attribute__((tls_model("initial-exec"))) FaRscanShadowTls tls_rscan_shadow;

static void fa_rscan_init_tables(void) {
    if (rscan_tables_ready) return;
    int n = 0;
    for (int r = 0; r <= FA_RSCAN_M; r++) {
        int x = FA_RSCAN_M - r;
        int y = FA_RSCAN_M - r;
        int steps = r ? (8 * r) : 1;
        for (int k = 0; k < steps; k++) {
            rscan_rank[x][y] = (uint16_t)n;
            rscan_path_u16[n++] = (uint16_t)(((uint32_t)y << 8) | (uint32_t)x);
            if (k < 2 * r) x++;
            else if (k < 4 * r) y++;
            else if (k < 6 * r) x--;
            else y--;
        }
    }
    rscan_tables_ready = 1;
}

static inline uint64_t fa_rscan_rdtsc(void) {
    unsigned lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static inline uint32_t fa_rscan_zigzag(int32_t v) {
    uint32_t u = (uint32_t)v;
    return (u << 1) ^ (0u - (u >> 31));
}

static inline uint64_t fa_rscan_pack_pos(int32_t x, int32_t y) {
    return (uint64_t)(uint32_t)x | ((uint64_t)(uint32_t)y << 32);
}

static inline uint32_t fa_rscan_read_u32_at(const uint8_t *p, uint32_t off) {
    uint32_t v = 0;
    memcpy(&v, p + off, 4);
    return v;
}

static inline int32_t fa_rscan_read_i32_at(const uint8_t *p, uint32_t off) {
    int32_t v = 0;
    memcpy(&v, p + off, 4);
    return v;
}

static inline const uint8_t *fa_rscan_read_ptr_at(const uint8_t *p, uint32_t off) {
    const uint8_t *v = NULL;
    memcpy(&v, p + off, 8);
    return v;
}

static inline int fa_rscan_prepare(const uint8_t *chart, const uint8_t *radar,
                                   uint64_t packed_center, int32_t r,
                                   uintptr_t grid_addr[FA_RSCAN_D],
                                   uint64_t ax[FA_RSCAN_D],
                                   uint64_t ay[FA_RSCAN_D],
                                   const uint64_t **out_bits,
                                   uint64_t *out_words,
                                   int *out_l, int *out_h,
                                   int32_t *out_cx, int32_t *out_cy,
                                   int *out_rej_reason) {
    if (r < 1 || r > FA_RSCAN_M) {
        if (out_rej_reason) *out_rej_reason = 1; // radius
        return 0;
    }
    int32_t cx = (int32_t)(uint32_t)(packed_center & 0xffffffffULL);
    int32_t cy = (int32_t)(uint32_t)(packed_center >> 32);

    const uint8_t *surf = fa_rscan_read_ptr_at(radar, fa_radar_scan.ent_surf_off);
    const uint8_t *mgs  = fa_rscan_read_ptr_at(surf, fa_radar_scan.surf_mgs_off);
    uint32_t map_w = fa_rscan_read_u32_at(mgs, fa_radar_scan.mgs_w_off);
    uint32_t map_h = fa_rscan_read_u32_at(mgs, fa_radar_scan.mgs_h_off);

    int64_t min_tx = -(int64_t)(map_w >> 1);
    int64_t max_tx = (int64_t)(((uint64_t)map_w + 1ULL) >> 1);
    int64_t min_ty = -(int64_t)(map_h >> 1);
    int64_t max_ty = (int64_t)(((uint64_t)map_h + 1ULL) >> 1);

    int64_t x0 = (int64_t)cx - (int64_t)r;
    int64_t x1 = (int64_t)cx + (int64_t)r;
    int64_t y0 = (int64_t)cy - (int64_t)r;
    int64_t y1 = (int64_t)cy + (int64_t)r;

    if (x0 < -67108864LL || x1 > 67108863LL || y0 < -67108864LL || y1 > 67108863LL ||
        (x0 * 32) < min_tx || ((x1 * 32) + 31LL) >= max_tx ||
        (y0 * 32) < min_ty || ((y1 * 32) + 31LL) >= max_ty) {
        if (out_rej_reason) *out_rej_reason = 2; // map bounds
        return 0;
    }

    const FaChartCol *cols = (const FaChartCol *)fa_rscan_read_ptr_at(chart, fa_radar_scan.chart_cols_off);
    int32_t x_lo = fa_rscan_read_i32_at(chart, fa_radar_scan.chart_xlo_off);
    int32_t x_hi = fa_rscan_read_i32_at(chart, fa_radar_scan.chart_xhi_off);
    if (!cols || x0 < (int64_t)x_lo || x1 >= (int64_t)x_hi) {
        if (out_rej_reason) *out_rej_reason = 3; // col_x
        return 0;
    }

    int l = FA_RSCAN_M - r;
    int h = FA_RSCAN_M + r;
    for (int i = l; i <= h; i++) {
        int64_t ix = (int64_t)cx + (int64_t)(i - FA_RSCAN_M) - (int64_t)x_lo;
        FaChartCol c = cols[ix];
        if (!c.entries || y0 < (int64_t)c.y_lo || y1 >= (int64_t)c.y_hi) {
            if (out_rej_reason) *out_rej_reason = 4; // col_y
            return 0;
        }
        // Compute base address using uintptr_t to avoid pointer-before-start UB
        const uint64_t *const *y0_ptr = c.entries + (y0 - (int64_t)c.y_lo);
        grid_addr[i] = (uintptr_t)y0_ptr - (uintptr_t)l * sizeof(const uint64_t *);
    }

    const uint64_t *req_b = (const uint64_t *)fa_rscan_read_ptr_at(chart, fa_radar_scan.chart_req_beg_off);
    const uint64_t *req_e = (const uint64_t *)fa_rscan_read_ptr_at(chart, fa_radar_scan.chart_req_end_off);
    uint64_t words = (req_b == req_e) ? 0ULL : (uint64_t)(((intptr_t)req_e - (intptr_t)req_b) >> 3);

    *out_bits  = req_b;
    *out_words = words;
    *out_l     = l;
    *out_h     = h;
    *out_cx    = cx;
    *out_cy    = cy;
    (void)ax;
    (void)ay;
    return 1;
}

__attribute__((target("bmi2")))
static inline void fa_rscan_fill_axes(int32_t cx, int32_t cy, int l, int h,
                                      uint64_t ax[FA_RSCAN_D], uint64_t ay[FA_RSCAN_D]) {
    for (int i = l; i <= h; i++) {
        ax[i] = _pdep_u64((uint64_t)fa_rscan_zigzag(cx + (i - FA_RSCAN_M)), 0x5555555555555555ULL);
        ay[i] = _pdep_u64((uint64_t)fa_rscan_zigzag(cy + (i - FA_RSCAN_M)), 0xaaaaaaaaaaaaaaaaULL);
    }
}

static inline FaRadarScanResult fa_rscan_ordered_core(const uintptr_t grid_addr[FA_RSCAN_D],
                                                      const uint64_t ax[FA_RSCAN_D],
                                                      const uint64_t ay[FA_RSCAN_D],
                                                      const uint64_t *bits, uint64_t words,
                                                      int32_t cx, int32_t cy, int32_t r,
                                                      int use_pf) {
    int n = (2 * r + 1) * (2 * r + 1);
    uint64_t best = UINT64_MAX;
    int best_i = FA_RSCAN_M, best_j = FA_RSCAN_M;

    if (use_pf && n > FA_RSCAN_ORD_PF) {
        int lim = n - FA_RSCAN_ORD_PF;
        for (int k = 0; k < lim; k++) {
            uint16_t pstep = rscan_path_u16[k + FA_RSCAN_ORD_PF];
            int pi = pstep & 0xffU;
            int pj = pstep >> 8;
            const uint64_t *const *pcol = (const uint64_t *const *)grid_addr[pi];
            const uint64_t *psc = pcol[pj];
            if (__builtin_expect(psc != NULL, 1)) {
                __builtin_prefetch(psc, 0, 0);
            }

            uint16_t step = rscan_path_u16[k];
            int i = step & 0xffU;
            int j = step >> 8;
            uint64_t z = ax[i] | ay[j];
            if ((z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL)) continue;
            const uint64_t *const *col = (const uint64_t *const *)grid_addr[i];
            const uint64_t *sc = col[j];
            if (!sc) {
                return (FaRadarScanResult){
                    fa_rscan_pack_pos(cx + (i - FA_RSCAN_M), cy + (j - FA_RSCAN_M)), 1ULL
                };
            }
            uint64_t t = *sc;
            if (t < best) {
                best = t;
                best_i = i;
                best_j = j;
            }
        }
        for (int k = lim; k < n; k++) {
            uint16_t step = rscan_path_u16[k];
            int i = step & 0xffU;
            int j = step >> 8;
            uint64_t z = ax[i] | ay[j];
            if ((z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL)) continue;
            const uint64_t *const *col = (const uint64_t *const *)grid_addr[i];
            const uint64_t *sc = col[j];
            if (!sc) {
                return (FaRadarScanResult){
                    fa_rscan_pack_pos(cx + (i - FA_RSCAN_M), cy + (j - FA_RSCAN_M)), 1ULL
                };
            }
            uint64_t t = *sc;
            if (t < best) {
                best = t;
                best_i = i;
                best_j = j;
            }
        }
    } else {
        for (int k = 0; k < n; k++) {
            uint16_t step = rscan_path_u16[k];
            int i = step & 0xffU;
            int j = step >> 8;
            uint64_t z = ax[i] | ay[j];
            if ((z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL)) continue;
            const uint64_t *const *col = (const uint64_t *const *)grid_addr[i];
            const uint64_t *sc = col[j];
            if (!sc) {
                return (FaRadarScanResult){
                    fa_rscan_pack_pos(cx + (i - FA_RSCAN_M), cy + (j - FA_RSCAN_M)), 1ULL
                };
            }
            uint64_t t = *sc;
            if (t < best) {
                best = t;
                best_i = i;
                best_j = j;
            }
        }
    }
    return (FaRadarScanResult){
        fa_rscan_pack_pos(cx + (best_i - FA_RSCAN_M), cy + (best_j - FA_RSCAN_M)), 0ULL
    };
}

static inline FaRadarScanResult fa_rscan_columns_core(const uintptr_t grid_addr[FA_RSCAN_D],
                                                      const uint64_t ax[FA_RSCAN_D],
                                                      const uint64_t ay[FA_RSCAN_D],
                                                      const uint64_t *bits, uint64_t words,
                                                      int l, int h,
                                                      int32_t cx, int32_t cy, int32_t r,
                                                      int use_pf) {
    uint64_t best = UINT64_MAX;
    int best_i = FA_RSCAN_M, best_j = FA_RSCAN_M;
    uint16_t best_rank = 0; // rank[M][M] == 0

    for (int i = l; i <= h; i++) {
        const uint64_t *const *col = (const uint64_t *const *)grid_addr[i];
        uint64_t u = ax[i];
        if (use_pf && (h - l + 1) > FA_RSCAN_COL_PF) {
            int jlim = h - FA_RSCAN_COL_PF + 1;
            for (int j = l; j < jlim; j++) {
                const uint64_t *psc = col[j + FA_RSCAN_COL_PF];
                if (__builtin_expect(psc != NULL, 1)) {
                    __builtin_prefetch(psc, 0, 0);
                }
                uint64_t z = u | ay[j];
                if ((z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL)) continue;
                const uint64_t *sc = col[j];
                if (!sc) {
                    return fa_rscan_ordered_core(grid_addr, ax, ay, bits, words, cx, cy, r, 0);
                }
                uint64_t t = *sc;
                if (t <= best) {
                    uint16_t rk = rscan_rank[i][j];
                    if (t < best || rk < best_rank) {
                        best = t;
                        best_i = i;
                        best_j = j;
                        best_rank = rk;
                    }
                }
            }
            for (int j = jlim; j <= h; j++) {
                uint64_t z = u | ay[j];
                if ((z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL)) continue;
                const uint64_t *sc = col[j];
                if (!sc) {
                    return fa_rscan_ordered_core(grid_addr, ax, ay, bits, words, cx, cy, r, 0);
                }
                uint64_t t = *sc;
                if (t <= best) {
                    uint16_t rk = rscan_rank[i][j];
                    if (t < best || rk < best_rank) {
                        best = t;
                        best_i = i;
                        best_j = j;
                        best_rank = rk;
                    }
                }
            }
        } else {
            for (int j = l; j <= h; j++) {
                uint64_t z = u | ay[j];
                if ((z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL)) continue;
                const uint64_t *sc = col[j];
                if (!sc) {
                    return fa_rscan_ordered_core(grid_addr, ax, ay, bits, words, cx, cy, r, 0);
                }
                uint64_t t = *sc;
                if (t <= best) {
                    uint16_t rk = rscan_rank[i][j];
                    if (t < best || rk < best_rank) {
                        best = t;
                        best_i = i;
                        best_j = j;
                        best_rank = rk;
                    }
                }
            }
        }
    }
    return (FaRadarScanResult){
        fa_rscan_pack_pos(cx + (best_i - FA_RSCAN_M), cy + (best_j - FA_RSCAN_M)), 0ULL
    };
}

__attribute__((target("bmi2")))
static FaRadarScanResult fa_rscan_ordered_live(const uint8_t *chart, const uint8_t *radar,
                                               uint64_t packed_center, int32_t r) {
    uintptr_t grid_addr[FA_RSCAN_D];
    uint64_t ax[FA_RSCAN_D], ay[FA_RSCAN_D];
    const uint64_t *bits = NULL;
    uint64_t words = 0;
    int l = 0, h = 0;
    int32_t cx = 0, cy = 0;
    if (!fa_rscan_prepare(chart, radar, packed_center, r, grid_addr, ax, ay,
                          &bits, &words, &l, &h, &cx, &cy, NULL)) {
        return (FaRadarScanResult){0ULL, 2ULL};
    }
    fa_rscan_fill_axes(cx, cy, l, h, ax, ay);
    return fa_rscan_ordered_core(grid_addr, ax, ay, bits, words, cx, cy, r, 0);
}

__attribute__((target("bmi2")))
static FaRadarScanResult fa_rscan_ordered_pf_live(const uint8_t *chart, const uint8_t *radar,
                                                  uint64_t packed_center, int32_t r) {
    uintptr_t grid_addr[FA_RSCAN_D];
    uint64_t ax[FA_RSCAN_D], ay[FA_RSCAN_D];
    const uint64_t *bits = NULL;
    uint64_t words = 0;
    int l = 0, h = 0;
    int32_t cx = 0, cy = 0;
    if (!fa_rscan_prepare(chart, radar, packed_center, r, grid_addr, ax, ay,
                          &bits, &words, &l, &h, &cx, &cy, NULL)) {
        return (FaRadarScanResult){0ULL, 2ULL};
    }
    fa_rscan_fill_axes(cx, cy, l, h, ax, ay);
    return fa_rscan_ordered_core(grid_addr, ax, ay, bits, words, cx, cy, r, 1);
}

__attribute__((target("bmi2")))
static FaRadarScanResult fa_rscan_columns_live(const uint8_t *chart, const uint8_t *radar,
                                               uint64_t packed_center, int32_t r) {
    uintptr_t grid_addr[FA_RSCAN_D];
    uint64_t ax[FA_RSCAN_D], ay[FA_RSCAN_D];
    const uint64_t *bits = NULL;
    uint64_t words = 0;
    int l = 0, h = 0;
    int32_t cx = 0, cy = 0;
    if (!fa_rscan_prepare(chart, radar, packed_center, r, grid_addr, ax, ay,
                          &bits, &words, &l, &h, &cx, &cy, NULL)) {
        return (FaRadarScanResult){0ULL, 2ULL};
    }
    fa_rscan_fill_axes(cx, cy, l, h, ax, ay);
    return fa_rscan_columns_core(grid_addr, ax, ay, bits, words, l, h, cx, cy, r, 0);
}

__attribute__((target("bmi2")))
static FaRadarScanResult fa_rscan_columns_pf_live(const uint8_t *chart, const uint8_t *radar,
                                                  uint64_t packed_center, int32_t r) {
    uintptr_t grid_addr[FA_RSCAN_D];
    uint64_t ax[FA_RSCAN_D], ay[FA_RSCAN_D];
    const uint64_t *bits = NULL;
    uint64_t words = 0;
    int l = 0, h = 0;
    int32_t cx = 0, cy = 0;
    if (!fa_rscan_prepare(chart, radar, packed_center, r, grid_addr, ax, ay,
                          &bits, &words, &l, &h, &cx, &cy, NULL)) {
        return (FaRadarScanResult){0ULL, 2ULL};
    }
    fa_rscan_fill_axes(cx, cy, l, h, ax, ay);
    return fa_rscan_columns_core(grid_addr, ax, ay, bits, words, l, h, cx, cy, r, 1);
}

static FaRscanSurfStat *fa_rscan_surf_slot(uint32_t surf_idx) {
    for (uint32_t i = 0; i < rscan_stats.nsurfs; i++) {
        if (rscan_stats.surfs[i].surf_idx == surf_idx) return &rscan_stats.surfs[i];
    }
    if (rscan_stats.nsurfs < FA_RSCAN_MAX_SURFS) {
        FaRscanSurfStat *s = &rscan_stats.surfs[rscan_stats.nsurfs++];
        s->surf_idx = surf_idx;
        return s;
    }
    return NULL;
}

__attribute__((target("bmi2")))
static void fa_rscan_shadow_enter(const uint8_t *chart, const uint8_t *radar,
                                  uint64_t packed_center, int32_t r) {
    uint64_t tid = (uint64_t)(uintptr_t)pthread_self();
    if (rscan_diag_tid == 0) rscan_diag_tid = tid;
    if (tid != rscan_diag_tid) {
        __atomic_fetch_add(&rscan_stats.other_tid, 1ULL, __ATOMIC_RELAXED);
        tls_rscan_shadow.active = 0;
        return;
    }
    if (tls_rscan_shadow.active) {
        rscan_stats.unpaired++;
    }
    rscan_stats.total++;
    if (rscan_stats.total == 1) {
        rscan_stats.min_r_seen = (uint64_t)(int64_t)r;
        rscan_stats.max_r_seen = (uint64_t)(int64_t)r;
    } else {
        if (r < (int32_t)rscan_stats.min_r_seen) rscan_stats.min_r_seen = (uint64_t)(int64_t)r;
        if (r > (int32_t)rscan_stats.max_r_seen) rscan_stats.max_r_seen = (uint64_t)(int64_t)r;
    }
    int rbin = (r < 0) ? 0 : (r > FA_RSCAN_M ? FA_RSCAN_M + 1 : r);
    rscan_stats.rad_hist[rbin]++;

    const uint8_t *surf = fa_rscan_read_ptr_at(radar, fa_radar_scan.ent_surf_off);
    uint32_t surf_idx = fa_rscan_read_u32_at(surf, fa_radar_scan.surf_idx_off);
    FaRscanSurfStat *ss = fa_rscan_surf_slot(surf_idx);
    if (ss) ss->scans++;

    // Repeat-128 history check
    for (uint32_t d = 1; d <= rscan_hist_valid; d++) {
        uint32_t idx = (rscan_hist_pos - d) & 127U;
        if (rscan_hist[idx].packed_center == packed_center &&
            rscan_hist[idx].radius == r &&
            rscan_hist[idx].surf_idx == surf_idx) {
            rscan_stats.repeat_hit128++;
            rscan_stats.repeat_dist_sum += d;
            break;
        }
    }
    rscan_hist[rscan_hist_pos & 127U] = (FaRscanHistEntry){packed_center, r, surf_idx};
    rscan_hist_pos++;
    if (rscan_hist_valid < 128U) rscan_hist_valid++;

    uintptr_t grid_addr[FA_RSCAN_D];
    uint64_t ax[FA_RSCAN_D], ay[FA_RSCAN_D];
    const uint64_t *bits = NULL;
    uint64_t words = 0;
    int l = 0, h = 0, rej = 0;
    int32_t cx = 0, cy = 0;
    if (!fa_rscan_prepare(chart, radar, packed_center, r, grid_addr, ax, ay,
                          &bits, &words, &l, &h, &cx, &cy, &rej)) {
        if (rej == 1) rscan_stats.rej_radius++;
        else if (rej == 2) rscan_stats.rej_map++;
        else if (rej == 3) { rscan_stats.rej_col_x++; if (ss) ss->rej_col++; }
        else if (rej == 4) { rscan_stats.rej_col_y++; if (ss) ss->rej_col++; }
        tls_rscan_shadow.active = 0;
        return;
    }

    rscan_stats.eligible++;
    uint64_t t0 = fa_rscan_rdtsc();
    fa_rscan_fill_axes(cx, cy, l, h, ax, ay);
    FaRadarScanResult o_res = fa_rscan_ordered_core(grid_addr, ax, ay, bits, words, cx, cy, r, 0);
    uint64_t t1 = fa_rscan_rdtsc();
    FaRadarScanResult c_res = fa_rscan_columns_core(grid_addr, ax, ay, bits, words, l, h, cx, cy, r, 0);
    uint64_t t2 = fa_rscan_rdtsc();
    rscan_stats.ord_cyc += (t1 - t0);
    rscan_stats.col_cyc += (t2 - t1);

    // Count candidates / pending / ties / all_max on eligible scan
    int n = (2 * r + 1) * (2 * r + 1);
    uint64_t best = UINT64_MAX;
    for (int k = 0; k < n; k++) {
        uint16_t step = rscan_path_u16[k];
        int i = step & 0xffU;
        int j = step >> 8;
        rscan_stats.candidates++;
        uint64_t z = ax[i] | ay[j];
        if ((z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL)) {
            rscan_stats.pending_skips++;
            continue;
        }
        const uint64_t *const *col = (const uint64_t *const *)grid_addr[i];
        const uint64_t *sc = col[j];
        if (!sc) {
            rscan_stats.holes++;
            if (ss) ss->holes++;
            break;
        }
        uint64_t t = *sc;
        if (t < best) best = t;
        else if (t == best) rscan_stats.ties++;
    }
    if (o_res.kind == 0 && best == UINT64_MAX) rscan_stats.all_max++;

    tls_rscan_shadow.active = 1;
    tls_rscan_shadow.packed_center = packed_center;
    tls_rscan_shadow.radius = r;
    tls_rscan_shadow.surf_idx = surf_idx;
    tls_rscan_shadow.ord_res = o_res;
    tls_rscan_shadow.col_res = c_res;
    tls_rscan_shadow.t0 = fa_rscan_rdtsc();
}

static void fa_rscan_shadow_verify(uint64_t actual_kind, uint64_t actual_pos) {
    if (!tls_rscan_shadow.active) return;
    uint64_t t1 = fa_rscan_rdtsc();
    rscan_stats.native_cyc += (t1 - tls_rscan_shadow.t0);
    tls_rscan_shadow.active = 0;

    int om = (tls_rscan_shadow.ord_res.kind != actual_kind ||
              tls_rscan_shadow.ord_res.pos  != actual_pos);
    int cm = (tls_rscan_shadow.col_res.kind != actual_kind ||
              tls_rscan_shadow.col_res.pos  != actual_pos);
    if (om) rscan_stats.ord_mismatch++;
    if (cm) rscan_stats.col_mismatch++;
    if ((om || cm) && rscan_mism_printed < 4U) {
        rscan_mism_printed++;
        char buf[256];
        int n = snprintf(buf, sizeof(buf),
            "[FA RADAR_SCAN] MISMATCH surf=%u r=%d c=(%d,%d) act=(%lu:%d,%d) ord=(%lu:%d,%d) col=(%lu:%d,%d)\n",
            tls_rscan_shadow.surf_idx, tls_rscan_shadow.radius,
            (int32_t)(uint32_t)tls_rscan_shadow.packed_center,
            (int32_t)(uint32_t)(tls_rscan_shadow.packed_center >> 32),
            (unsigned long)actual_kind,
            (int32_t)(uint32_t)actual_pos, (int32_t)(uint32_t)(actual_pos >> 32),
            (unsigned long)tls_rscan_shadow.ord_res.kind,
            (int32_t)(uint32_t)tls_rscan_shadow.ord_res.pos,
            (int32_t)(uint32_t)(tls_rscan_shadow.ord_res.pos >> 32),
            (unsigned long)tls_rscan_shadow.col_res.kind,
            (int32_t)(uint32_t)tls_rscan_shadow.col_res.pos,
            (int32_t)(uint32_t)(tls_rscan_shadow.col_res.pos >> 32));
        fa_write_stderr_sn(buf, sizeof(buf), n);
    }
}

static void fa_radar_scan_format_stats(char *buf, size_t cap) {
    if (cap == 0) return;
    const FaRscanStats *s = &rscan_stats;
    double n_cyc = s->eligible ? (double)s->native_cyc / (double)s->eligible : 0.0;
    double o_cyc = s->eligible ? (double)s->ord_cyc / (double)s->eligible : 0.0;
    double c_cyc = s->eligible ? (double)s->col_cyc / (double)s->eligible : 0.0;
    double rdist = s->repeat_hit128 ? (double)s->repeat_dist_sum / (double)s->repeat_hit128 : 0.0;
    int pos = snprintf(buf, cap,
        "[FA RADAR_SCAN] total=%lu elig=%lu rej=(rad=%lu,map=%lu,cx=%lu,cy=%lu) "
        "r=[%lu..%lu] cand=%lu pend=%lu holes=%lu ties=%lu allmax=%lu "
        "rep128=%lu(dist=%.1f) mism=(ord=%lu,col=%lu) tid=%lu unp=%lu "
        "cyc=(nat=%.1f,ord=%.1f,col=%.1f)\n",
        (unsigned long)s->total, (unsigned long)s->eligible,
        (unsigned long)s->rej_radius, (unsigned long)s->rej_map,
        (unsigned long)s->rej_col_x, (unsigned long)s->rej_col_y,
        (unsigned long)s->min_r_seen, (unsigned long)s->max_r_seen,
        (unsigned long)s->candidates, (unsigned long)s->pending_skips,
        (unsigned long)s->holes, (unsigned long)s->ties, (unsigned long)s->all_max,
        (unsigned long)s->repeat_hit128, rdist,
        (unsigned long)s->ord_mismatch, (unsigned long)s->col_mismatch,
        (unsigned long)s->other_tid, (unsigned long)s->unpaired,
        n_cyc, o_cyc, c_cyc);
    if (pos > 0 && (size_t)pos < cap) {
        pos += snprintf(buf + pos, cap - (size_t)pos, "[FA RADAR_SCAN] rad:");
        for (int i = 0; i <= FA_RSCAN_M + 1 && (size_t)pos < cap; i++) {
            if (s->rad_hist[i]) {
                pos += snprintf(buf + pos, cap - (size_t)pos, " r%d=%lu", i, (unsigned long)s->rad_hist[i]);
            }
        }
        if ((size_t)pos < cap - 1U) buf[pos++] = '\n';
        if (s->nsurfs && (size_t)pos < cap) {
            pos += snprintf(buf + pos, cap - (size_t)pos, "[FA RADAR_SCAN] surf:");
            for (uint32_t i = 0; i < s->nsurfs && (size_t)pos < cap; i++) {
                pos += snprintf(buf + pos, cap - (size_t)pos, " s%u=(n=%lu,h=%lu,rc=%lu)",
                                s->surfs[i].surf_idx, (unsigned long)s->surfs[i].scans,
                                (unsigned long)s->surfs[i].holes, (unsigned long)s->surfs[i].rej_col);
            }
            if ((size_t)pos < cap - 1U) buf[pos++] = '\n';
        }
        buf[pos] = '\0';
    }
}

// ============================================================================
// Near-mmap RX trampoline emitter
// ============================================================================

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   pos;
    int      oom;
} FaRsEmit;

static inline void rs_u8(FaRsEmit *e, uint8_t b) {
    if (e->pos + 1U > e->cap) { e->oom = 1; return; }
    e->buf[e->pos++] = b;
}
static inline void rs_u32(FaRsEmit *e, uint32_t v) {
    if (e->pos + 4U > e->cap) { e->oom = 1; return; }
    memcpy(e->buf + e->pos, &v, 4);
    e->pos += 4U;
}
static inline void rs_u64(FaRsEmit *e, uint64_t v) {
    if (e->pos + 8U > e->cap) { e->oom = 1; return; }
    memcpy(e->buf + e->pos, &v, 8);
    e->pos += 8U;
}
static inline void rs_bytes(FaRsEmit *e, const void *src, size_t n) {
    if (e->pos + n > e->cap) { e->oom = 1; return; }
    memcpy(e->buf + e->pos, src, n);
    e->pos += n;
}
static inline uintptr_t rs_pc(const FaRsEmit *e) { return (uintptr_t)(e->buf + e->pos); }
static inline void rs_align16(FaRsEmit *e) {
    while (e->pos & 15U) rs_u8(e, 0x90);
}
static inline void rs_jmp_abs(FaRsEmit *e, uintptr_t target) {
    int64_t rel = (int64_t)target - (int64_t)(rs_pc(e) + 5U);
    if (rel >= INT32_MIN && rel <= INT32_MAX) {
        rs_u8(e, 0xe9);
        rs_u32(e, (uint32_t)(int32_t)rel);
    } else {
        rs_bytes(e, "\xff\x25\x00\x00\x00\x00", 6);
        rs_u64(e, (uint64_t)target);
    }
}
static inline void rs_call_fn(FaRsEmit *e, uintptr_t target) {
    // movabs $target, %rax; call *%rax (always works regardless of distance to .so)
    rs_bytes(e, "\x48\xb8", 2);
    rs_u64(e, (uint64_t)target);
    rs_bytes(e, "\xff\xd0", 2);
}

static uint8_t *fa_rscan_alloc_near(uintptr_t anchor) {
    const uintptr_t step = 16ULL << 20;
    const uintptr_t max_off = 1792ULL << 20;
    for (uintptr_t off = step; off <= max_off; off += step) {
        uintptr_t cand[2] = { anchor + off, (anchor > off) ? (anchor - off) : 0ULL };
        for (int i = 0; i < 2; i++) {
            if (cand[i] < 0x10000ULL) continue;
            void *p = mmap((void *)(cand[i] & ~4095ULL), 4096U,
                           PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (p != MAP_FAILED) return (uint8_t *)p;
        }
    }
    return NULL;
}

typedef struct {
    uintptr_t site, target;
    size_t len;
} FaRsPatch;

// Constructor only. Make all sites writable before publishing any branch.
// The first ncalls sites redirect existing direct calls, preserving their
// return addresses and unwind frames. The remaining sites are jumps.
static int fa_patch_branches(const FaRsPatch *sites, size_t count, size_t ncalls) {
    if (ncalls > count) return 0;
    size_t ready = 0;
    for (size_t i = 0; i < count; i++) fa_hook_expect(sites[i].site, sites[i].len, FA_HOOK_PATCH);
    for (; ready < count; ready++) {
        const FaRsPatch *p = &sites[ready];
        fa_hook_fail(p->site, "the site is too short or too far from the new code");
        if (ready < ncalls && (p->len != 5U || *(const uint8_t *)p->site != 0xe8)) break;
        int64_t rel = (int64_t)p->target - (int64_t)(p->site + 5U);
        if (p->len < 5U || p->len > 16U || rel < INT32_MIN || rel > INT32_MAX) break;
        uintptr_t pg = p->site & ~4095ULL;
        if (!fa_hook_unprotect(p->site, (void *)pg, p->site - pg + p->len,
                               PROT_READ | PROT_WRITE | PROT_EXEC)) break;
        fa_hook_fail(p->site, "another site of the same feature failed");
    }
    if (ready == count) {
        for (size_t i = 0; i < count; i++) {
            const FaRsPatch *p = &sites[i];
            uint8_t *dst = (uint8_t *)p->site;
            int32_t rel = (int32_t)((int64_t)p->target - (int64_t)(p->site + 5U));
            dst[0] = i < ncalls ? 0xe8 : 0xe9;
            memcpy(dst + 1, &rel, 4);
            memset(dst + 5, 0x90, p->len - 5U);
            __builtin___clear_cache((char *)dst, (char *)dst + p->len);
        }
    }
    for (size_t i = 0; i < ready; i++) {
        uintptr_t pg = sites[i].site & ~4095ULL;
        (void)mprotect((void *)pg, sites[i].site - pg + sites[i].len, PROT_READ | PROT_EXEC);
    }
    return ready == count;
}

static int fa_rscan_patch_all(const FaRsPatch *sites, size_t count) {
    return fa_patch_branches(sites, count, 0);
}

#include "fa_radar_queue.c"

static int fa_rscan_install_mode(const FaRadarScanInfo *info, int mode, int queue) {
    if (!info || !info->valid || mode < 1 || mode > 5) return 0;
    fa_rscan_init_tables();

    uint8_t *page = fa_rscan_alloc_near(info->hook_addr);
    if (!page) return 0;
    memset(page, 0xcc, 4096U);

    FaRsEmit e = { page, 4096U, 0, 0 };
    uintptr_t hook_stub = rs_pc(&e);
    uintptr_t miss_stub = 0;
    uintptr_t sel_stub  = 0;

    if (mode == 2) {
        // Shadow hook_addr: save chart -> [rbp+chart_slot], call shadow_enter, restore rdi, replay orig, jmp resume
        rs_bytes(&e, "\x48\x89\xbd", 3); rs_u32(&e, (uint32_t)info->chart_slot); // mov rdi, chart_slot(%rbp)
        rs_bytes(&e, "\x4c\x89\xf6", 3);                                         // mov r14, rsi (radar)
        rs_bytes(&e, "\x4c\x89\xe2", 3);                                         // mov r12, rdx (packed_center)
        rs_bytes(&e, "\x8b\x8d", 2);     rs_u32(&e, (uint32_t)info->radius_slot);// mov radius_slot(%rbp), ecx
        rs_call_fn(&e, (uintptr_t)&fa_rscan_shadow_enter);
        rs_bytes(&e, "\x48\x8b\xbd", 3); rs_u32(&e, (uint32_t)info->chart_slot); // mov chart_slot(%rbp), rdi
        rs_bytes(&e, info->hook_orig, info->hook_len);
        rs_jmp_abs(&e, info->resume_addr);

        // Shadow missing_exit: push rdi; sub $8, rsp; call shadow_verify(1, [rbp+miss_slot]); add $8, rsp; pop rdi; replay; jmp
        rs_align16(&e);
        miss_stub = rs_pc(&e);
        rs_u8(&e, 0x57);                                                         // push rdi
        rs_bytes(&e, "\x48\x83\xec\x08", 4);                                     // sub $8, rsp (align 16)
        rs_bytes(&e, "\xbf\x01\x00\x00\x00", 5);                                 // mov $1, edi
        rs_bytes(&e, "\x48\x8b\x75", 3); rs_u8(&e, (uint8_t)info->miss_slot);    // mov miss_slot(%rbp), rsi
        rs_call_fn(&e, (uintptr_t)&fa_rscan_shadow_verify);
        rs_bytes(&e, "\x48\x83\xc4\x08", 4);                                     // add $8, rsp
        rs_u8(&e, 0x5f);                                                         // pop rdi
        rs_bytes(&e, info->miss_orig, info->miss_len);
        rs_jmp_abs(&e, info->miss_resume);

        // Shadow selected_exit: call shadow_verify(0, [rbp+sel_slot]); replay; jmp
        rs_align16(&e);
        sel_stub = rs_pc(&e);
        rs_bytes(&e, "\x31\xff", 2);                                             // xor edi, edi
        rs_bytes(&e, "\x48\x8b\x75", 3); rs_u8(&e, (uint8_t)info->sel_slot);     // mov sel_slot(%rbp), rsi
        rs_call_fn(&e, (uintptr_t)&fa_rscan_shadow_verify);
        rs_bytes(&e, info->sel_orig, info->sel_len);
        rs_jmp_abs(&e, info->sel_resume);
    } else {
        uintptr_t fn = queue ? (uintptr_t)&fa_rq_live
                     : (mode == 1) ? (uintptr_t)&fa_rscan_ordered_live
                     : (mode == 3) ? (uintptr_t)&fa_rscan_ordered_pf_live
                     : (mode == 4) ? (uintptr_t)&fa_rscan_columns_live
                                   : (uintptr_t)&fa_rscan_columns_pf_live;
        rs_bytes(&e, "\x48\x89\xbd", 3); rs_u32(&e, (uint32_t)info->chart_slot); // mov rdi, chart_slot(%rbp)
        rs_bytes(&e, "\x4c\x89\xf6", 3);                                         // mov r14, rsi
        rs_bytes(&e, "\x4c\x89\xe2", 3);                                         // mov r12, rdx
        rs_bytes(&e, "\x8b\x8d", 2);     rs_u32(&e, (uint32_t)info->radius_slot);// mov radius_slot(%rbp), ecx
        rs_call_fn(&e, fn);
        // test edx, edx; je .sel; cmp $1, edx; je .miss; fallback
        rs_bytes(&e, "\x85\xd2", 2);
        rs_bytes(&e, "\x0f\x84", 2); size_t j_sel = e.pos; rs_u32(&e, 0);
        rs_bytes(&e, "\x83\xfa\x01", 3);
        rs_bytes(&e, "\x0f\x84", 2); size_t j_miss = e.pos; rs_u32(&e, 0);
        // Fallback: restore rdi, replay hook_orig, jmp resume_addr
        rs_bytes(&e, "\x48\x8b\xbd", 3); rs_u32(&e, (uint32_t)info->chart_slot);
        rs_bytes(&e, info->hook_orig, info->hook_len);
        rs_jmp_abs(&e, info->resume_addr);
        // .sel: mov rax, sel_slot(%rbp); jmp selected_exit
        size_t lbl_sel = e.pos;
        int32_t d_sel = (int32_t)(lbl_sel - (j_sel + 4U));
        memcpy(e.buf + j_sel, &d_sel, 4);
        rs_bytes(&e, "\x48\x89\x45", 3); rs_u8(&e, (uint8_t)info->sel_slot);
        rs_jmp_abs(&e, info->selected_exit);
        // .miss: mov rax, miss_slot(%rbp); movslq eax, rdi; mov eax, r12d; shr $32, rax; mov eax, r14d; jmp missing_exit
        size_t lbl_miss = e.pos;
        int32_t d_miss = (int32_t)(lbl_miss - (j_miss + 4U));
        memcpy(e.buf + j_miss, &d_miss, 4);
        rs_bytes(&e, "\x48\x89\x45", 3); rs_u8(&e, (uint8_t)info->miss_slot);
        rs_bytes(&e, "\x48\x63\xf8", 3);
        rs_bytes(&e, "\x41\x89\xc4", 3);
        rs_bytes(&e, "\x48\xc1\xe8\x20", 4);
        rs_bytes(&e, "\x41\x89\xc6", 3);
        rs_jmp_abs(&e, info->missing_exit);
    }

    FaRsPatch sites[3 + FA_RQ_NPROBES] = {
        {info->hook_addr, hook_stub, info->hook_len},
        {info->missing_exit, miss_stub, info->miss_len},
        {info->selected_exit, sel_stub, info->sel_len}
    };
    size_t count = mode == 2 ? 3U : 1U;
    if (queue) {
        if (!rq_prepare_probes(&e, sites + count)) {
            munmap(page, 4096U);
            return 0;
        }
        count += FA_RQ_NPROBES;
    }
    if (e.oom || mprotect(page, 4096U, PROT_READ | PROT_EXEC) != 0) {
        munmap(page, 4096U);
        return 0;
    }
    __builtin___clear_cache((char *)page, (char *)(page + e.pos));

    if (!fa_rscan_patch_all(sites, count)) {
        munmap(page, 4096U);
        return 0;
    }
    rscan_stub_page = page;
    return 1;
}

static void install_radar_scan_detour(void) {
    if (!cfg_target_proc || cfg_radar_scan < 1 || cfg_radar_scan > 5 ||
        !fa_radar_scan.valid || !fa_has_bmi2()) {
        return;
    }
    memset(&rscan_stats, 0, sizeof(rscan_stats));
    rscan_diag_tid = 0;
    rscan_hist_pos = 0;
    rscan_hist_valid = 0;
    rscan_mism_printed = 0;
    if (cfg_radar_queue && cfg_radar_scan == 4) {
        void *mem = mmap(NULL, sizeof(FaRqCache), PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mem != MAP_FAILED) {
            rq_cache = mem;
            // All or nothing. Without it the plain scan below is installed instead.
            FA_INSTALL("RADAR_QUEUE", &radar_queue_active,
                       radar_queue_active = fa_rscan_install_mode(&fa_radar_scan, 4, 1));
            if (radar_queue_active) {
                radar_scan_active = 1;
                return;
            }
            rq_cache = NULL;
            munmap(mem, sizeof(FaRqCache));
        }
    }
    if (fa_rscan_install_mode(&fa_radar_scan, cfg_radar_scan, 0)) {
        radar_scan_active = 1;
    }
}

#ifdef FA_TESTING
int fa_test_decode_radar_scan(const uint8_t *code, size_t len, uintptr_t base,
                              uintptr_t get_chart_addr, uintptr_t bp_addr,
                              uintptr_t req_addr, FaRadarScanInfo *out) {
    return fa_decode_radar_scan(code, len, base, get_chart_addr, bp_addr, req_addr, out);
}

int fa_test_rscan_run_mode(const FaRadarScanInfo *info, int mode,
                           const uint8_t *chart, const uint8_t *radar,
                           uint64_t packed_center, int32_t radius,
                           uint64_t *out_kind, uint64_t *out_pos) {
    fa_radar_scan = *info;
    fa_rscan_init_tables();
    FaRadarScanResult res;
    if (mode == 1) res = fa_rscan_ordered_live(chart, radar, packed_center, radius);
    else if (mode == 3) res = fa_rscan_ordered_pf_live(chart, radar, packed_center, radius);
    else if (mode == 4) res = fa_rscan_columns_live(chart, radar, packed_center, radius);
    else if (mode == 5) res = fa_rscan_columns_pf_live(chart, radar, packed_center, radius);
    else if (mode == 6 || mode == 7) {
        static FaRqCache test_cache;
        rq_cache = &test_cache;
        cfg_radar_queue = mode - 5;
        res = fa_rq_live(chart, radar, packed_center, radius);
    } else return 0;
    if (out_kind) *out_kind = res.kind;
    if (out_pos) *out_pos = res.pos;
    return 1;
}
#endif
#else
static void fa_radar_scan_format_stats(char *buf, size_t cap) {
    if (cap) buf[0] = '\0';
}
static void fa_rq_print_stats(void) {}
static void install_radar_scan_detour(void) {}
#endif
