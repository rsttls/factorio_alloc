#define _GNU_SOURCE
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

enum {
    FA_ACR_ACT_OUT_APPROACH = 0,
    FA_ACR_ACT_OUT_ERASE    = 1,
    FA_ACR_ACT_IN_NOIMP     = 2,
    FA_ACR_ACT_IN_SAME_ID   = 3,
    FA_ACR_ACT_IN_HARVEST   = 4,
    FA_ACR_ACT_UNSUP_FP     = 5
};

enum {
    FA_ACR_REJ_NONE           = 0,
    FA_ACR_REJ_RANGE          = 1,
    FA_ACR_REJ_NULL           = 2,
    FA_ACR_REJ_OWNER          = 3,
    FA_ACR_REJ_PLAT           = 4,
    FA_ACR_REJ_RESERVED       = 5,
    FA_ACR_REJ_FILTER_MISS    = 6,
    FA_ACR_REJ_FILTER_LONG    = 7,
    FA_ACR_REJ_CB_WIRED_EMPTY = 8,
    FA_ACR_REJ_FP             = 9
};

typedef struct {
    double   hx, hy;
    double   px, py;
    double   ux, uy;
    double   plat_speed;
    double   min_dist;
    double   speed;
    double   lo_x, lo_y;
    double   hi_x, hi_y;
    double   cx, cy;
    double   best_score;
    int      has_best;
    uint16_t best_proto;
    uint16_t chunk_proto;
} FaAcRelGeomIn;

typedef struct {
    const uint8_t *col;
    uintptr_t      pbeg, pend, pcap;
    uintptr_t      plat_beg, plat_end;
    uint64_t       idx;
    uint64_t       count;
    const uint8_t *best_chunk;
    FaAcRelGeomIn  base_geom;
} FaAcRelSnap;

typedef struct {
    const uint8_t *chunk;
    uint64_t       idx;
    double         score;
    double         qx;
    double         qy;
    int            updated;
} FaAcRelWinOut;

typedef struct {
    uintptr_t upd_addr;
    size_t    upd_len;
    uintptr_t mtv_addr;
    size_t    mtv_len;
    uintptr_t harv_addr;
    size_t    harv_len;
    uintptr_t set_tgt_addr;
    size_t    set_tgt_len;
    uintptr_t blend_addr;
    size_t    blend_len;
    uintptr_t start_addr;
    uintptr_t start_resume;
    uint8_t   start_orig[16];
    uint8_t   start_len;
    uintptr_t visit_addr;
    uintptr_t visit_resume;
    uint8_t   visit_orig[16];
    uint8_t   visit_len;
    uintptr_t exit_addr;
    uintptr_t exit_nonzero;
    uintptr_t exit_zero;
    uint8_t   exit_orig[16];
    uint8_t   exit_len;
    uintptr_t loop_inc_addr;
    uintptr_t mtv_ret_early0;
    uintptr_t mtv_ret_earlyN;
    uintptr_t mtv_ret_init;
    uintptr_t mtv_ret_loop;
    uintptr_t mtv_ret_clean0;
    uintptr_t mtv_ret_cleanN;
    uintptr_t harv_ret1;
    uintptr_t harv_ret2;
    uintptr_t set_tgt_ret_sel;
    uintptr_t set_tgt_ret_retgt;
    uintptr_t blend_ret_search;
    uintptr_t blend_ret_pass2;
    uintptr_t blend_ret_focus;
    uintptr_t blend_ret_setup;
    int32_t   pad_slots[9];
    uint32_t  arms_beg_off;
    uint32_t  arms_end_off;
    uint32_t  arm_stride;
    uint32_t  prosp_beg_off;
    uint32_t  prosp_end_off;
    uint32_t  prosp_cap_off;
    uint32_t  prosp_slot_stride;
    uint32_t  prosp_target_off;
    uint32_t  prosp_owner_off;
    uint32_t  filters_beg_off;
    uint32_t  filters_end_off;
    uint32_t  cb_off;
    uint32_t  cb_set_filters_off;
    uint32_t  conn1_a;
    uint32_t  conn1_b;
    uint32_t  conn2_a;
    uint32_t  conn2_b;
    uint32_t  center_off;
    uint32_t  plat_chunks_beg_off;
    uint32_t  plat_chunks_end_off;
    uint32_t  plat_speed_off;
    uint32_t  chunk_proto_off;
    uint32_t  chunk_reserved_off;
    uint32_t  chunk_pos_off;
    uint32_t  chunk_spd_off;
    uint32_t  blend_offs[4];
    uint8_t   flags[4];
} FaAcRelaxedInfoMirror;

typedef int (*isa_bits_fn_t)(uint32_t, uint32_t, uint64_t, uint32_t, int);
typedef int (*has_avx2_fn_t)(int);
typedef void (*transpose_fn_t)(const double *, const double *, const double *, const double *,
                               double *, double *, double *, double *);
typedef int (*classify_fn_t)(const FaAcRelGeomIn *, double *);
typedef uint64_t (*sim_ex_fn_t)(const void *, const FaAcRelSnap *, int, int *, FaAcRelWinOut *);
typedef uintptr_t (*emit_bridge_fn_t)(uint8_t *, size_t, const uint8_t *, size_t,
                                      uintptr_t, uintptr_t, int, uintptr_t);

static uint64_t f64_bits(double x) {
    uint64_t u = 0;
    memcpy(&u, &x, 8);
    return u;
}

static void fill_info(FaAcRelaxedInfoMirror *info) {
    memset(info, 0, sizeof(*info));
    info->prosp_slot_stride  = 40U;
    info->prosp_target_off   = 8U;
    info->prosp_owner_off    = 0x20U;
    info->filters_beg_off    = 0x148U;
    info->filters_end_off    = 0x150U;
    info->cb_off             = 0x160U;
    info->cb_set_filters_off = 0x20cU;
    info->conn1_a            = 0x98U;
    info->conn1_b            = 0xa0U;
    info->conn2_a            = 0x120U;
    info->conn2_b            = 0x128U;
    info->chunk_proto_off    = 0x18U;
    info->chunk_reserved_off = 0x1cU;
    info->chunk_pos_off      = 0x20U;
    info->chunk_spd_off      = 0x30U;
}

static void put_chunk(uint8_t *base, size_t idx, uint16_t proto, uint8_t res,
                      double px, double py, double ux, double uy) {
    uint8_t *ck = base + idx * 64U;
    memset(ck, 0, 64U);
    memcpy(ck + 0x18U, &proto, 2);
    ck[0x1cU] = res;
    memcpy(ck + 0x20U, &px, 8);
    memcpy(ck + 0x28U, &py, 8);
    memcpy(ck + 0x30U, &ux, 8);
    memcpy(ck + 0x38U, &uy, 8);
}

static void put_slot(uint8_t *slots, size_t idx, const void *tgt, const void *owner) {
    uint8_t *s = slots + idx * 40U;
    memset(s, 0, 40U);
    memcpy(s + 8U, &tgt, 8);
    memcpy(s + 0x20U, &owner, 8);
}

static void check_eq_win(const FaAcRelWinOut *a, const FaAcRelWinOut *b) {
    CHECK(a->updated == b->updated);
    if (a->updated) {
        CHECK(a->chunk == b->chunk);
        CHECK(a->idx == b->idx);
        CHECK(f64_bits(a->score) == f64_bits(b->score));
        CHECK(f64_bits(a->qx) == f64_bits(b->qx));
        CHECK(f64_bits(a->qy) == f64_bits(b->qy));
    }
}

static void test_isa_gating(isa_bits_fn_t isa) {
    const uint32_t osxsave = (1U << 27);
    const uint32_t avx     = (1U << 28);
    const uint32_t fma     = (1U << 12);
    const uint32_t avx2    = (1U << 5);
    CHECK(isa(7, osxsave | avx, 0x6ULL, avx2, 0) == 1);
    CHECK(isa(6, osxsave | avx, 0x6ULL, avx2, 0) == 0);
    CHECK(isa(7, avx, 0x6ULL, avx2, 0) == 0);
    CHECK(isa(7, osxsave, 0x6ULL, avx2, 0) == 0);
    CHECK(isa(7, osxsave | avx, 0x2ULL, avx2, 0) == 0);
    CHECK(isa(7, osxsave | avx, 0x4ULL, avx2, 0) == 0);
    CHECK(isa(7, osxsave | avx, 0x6ULL, 0, 0) == 0);
    CHECK(isa(7, osxsave | avx, 0x6ULL, avx2, 1) == 0);
    CHECK(isa(7, osxsave | avx | fma, 0x6ULL, avx2, 1) == 1);
}

static void test_transpose(transpose_fn_t tr) {
    double c0[4] = { 10.0, 20.0, 30.0, 40.0 };
    double c1[4] = { 11.0, 21.0, 31.0, 41.0 };
    double c2[4] = { 12.0, 22.0, 32.0, 42.0 };
    double c3[4] = { 13.0, 23.0, 33.0, 43.0 };
    double px[4], py[4], ux[4], uy[4];
    tr(c0, c1, c2, c3, px, py, ux, uy);
    for (int i = 0; i < 4; i++) {
        CHECK(px[i] == 10.0 + i);
        CHECK(py[i] == 20.0 + i);
        CHECK(ux[i] == 30.0 + i);
        CHECK(uy[i] == 40.0 + i);
    }
}

static void test_oracle(classify_fn_t cls) {
    FaAcRelGeomIn g;
    double score = 0.0;
    memset(&g, 0, sizeof(g));
    g.hx = 0.0; g.hy = 0.0;
    g.lo_x = -5.0; g.lo_y = -5.0; g.hi_x = 5.0; g.hi_y = 5.0;
    g.cx = 0.0; g.cy = 0.0;
    g.speed = 1.0; g.min_dist = 0.0; g.plat_speed = 0.0;
    g.best_score = 100.0;

    g.px = 1.0; g.py = 0.0; g.ux = 0.0; g.uy = 0.0; g.has_best = 0; g.chunk_proto = 3;
    CHECK(cls(&g, &score) == FA_ACR_ACT_IN_HARVEST);
    CHECK(score == 1.0);
    g.has_best = 1; g.best_proto = 3;
    CHECK(cls(&g, &score) == FA_ACR_ACT_IN_SAME_ID);
    g.best_score = 1.0;
    CHECK(cls(&g, &score) == FA_ACR_ACT_IN_NOIMP);
    g.px = 10.0; g.py = 0.0; g.ux = -0.2; g.uy = 0.0;
    CHECK(cls(&g, &score) == FA_ACR_ACT_OUT_APPROACH);
    g.px = 6.0; g.py = 0.0; g.ux = 0.0; g.uy = 0.0;
    CHECK(cls(&g, &score) == FA_ACR_ACT_OUT_ERASE);
    g.px = 6.0; g.py = 0.0; g.ux = 0.5; g.uy = 0.0;
    CHECK(cls(&g, &score) == FA_ACR_ACT_OUT_ERASE);
    g.px = 5.0; g.py = 0.0; g.ux = 0.0; g.uy = 0.0; g.best_score = 100.0; g.has_best = 0;
    CHECK(cls(&g, &score) == FA_ACR_ACT_IN_HARVEST);

    // IDEAS.md §6 exact vs FMA boundary case:
    // H=(2^-27,0), P=(-1,0), U=(1-2^-27,0), L=0, S=1, C=(1,0), R=1 -> exact Q.x == 0.0 (inside)
    double e = ldexp(1.0, -27);
    memset(&g, 0, sizeof(g));
    g.hx = e; g.px = -1.0; g.ux = 1.0 - e;
    g.speed = 1.0; g.cx = 1.0; g.lo_x = 0.0; g.lo_y = -1.0; g.hi_x = 2.0; g.hi_y = 1.0;
    g.best_score = 100.0;
    CHECK(cls(&g, &score) == FA_ACR_ACT_IN_HARVEST);

    g.speed = 0.0;
    CHECK(cls(&g, &score) == FA_ACR_ACT_UNSUP_FP);
    g.speed = 1.0;
    g.px = NAN;
    CHECK(cls(&g, &score) == FA_ACR_ACT_UNSUP_FP);
}

static void test_avx2_vs_scalar(sim_ex_fn_t sim, sim_ex_fn_t avx) {
    FaAcRelaxedInfoMirror info;
    fill_info(&info);

    uint8_t col[0x200];
    uint8_t cb[0x220];
    uint8_t chunks[8 * 64];
    uint8_t slots[8 * 40];
    memset(col, 0, sizeof(col));
    memset(cb, 0, sizeof(cb));
    memset(chunks, 0, sizeof(chunks));
    memset(slots, 0, sizeof(slots));

    for (size_t i = 0; i < 4; i++) {
        put_chunk(chunks, i, 1, 0, 10.0, 0.0, -0.2, 0.0);
        put_slot(slots, i, chunks + i * 64, col);
    }

    FaAcRelSnap sn;
    memset(&sn, 0, sizeof(sn));
    sn.col = col;
    sn.pbeg = (uintptr_t)slots;
    sn.pend = (uintptr_t)(slots + 4 * 40);
    sn.plat_beg = (uintptr_t)chunks;
    sn.plat_end = (uintptr_t)(chunks + 8 * 64);
    sn.idx = 0;
    sn.count = 4;
    sn.base_geom.lo_x = -5.0; sn.base_geom.lo_y = -5.0;
    sn.base_geom.hi_x = 5.0;  sn.base_geom.hi_y = 5.0;
    sn.base_geom.speed = 1.0;
    sn.base_geom.best_score = 100.0;

    int rs = -1, ra = -1;
    FaAcRelWinOut ws, wa;
    CHECK(sim(&info, &sn, 0, &rs, &ws) == 4ULL);
    CHECK(avx(&info, &sn, 0, &ra, &wa) == 4ULL);
    CHECK(rs == ra && rs == FA_ACR_REJ_NONE);

    // Null / owner / reserved / wired empty
    put_slot(slots, 2, NULL, col);
    CHECK(avx(&info, &sn, 0, &ra, &wa) == 0ULL && ra == FA_ACR_REJ_NULL);
    put_slot(slots, 2, chunks + 2 * 64, cb);
    CHECK(avx(&info, &sn, 0, &ra, &wa) == 0ULL && ra == FA_ACR_REJ_OWNER);
    put_chunk(chunks, 2, 1, 1, 10.0, 0.0, -0.5, 0.0);
    put_slot(slots, 2, chunks + 2 * 64, col);
    CHECK(avx(&info, &sn, 0, &ra, &wa) == 0ULL && ra == FA_ACR_REJ_RESERVED);

    put_chunk(chunks, 2, 1, 0, 10.0, 0.0, -0.5, 0.0);
    void *cbp = cb;
    memcpy(col + 0x160U, &cbp, 8);
    cb[0x20cU] = 1U;
    uintptr_t w = 1234U;
    memcpy(cb + 0x98U, &w, 8);
    CHECK(avx(&info, &sn, 0, &ra, &wa) == 0ULL && ra == FA_ACR_REJ_CB_WIRED_EMPTY);
    cb[0x20cU] = 0U;

    // All 16 action masks (bit i: 0=outside approaching, 1=outside erase)
    for (int mask = 0; mask < 16; mask++) {
        for (int i = 0; i < 4; i++) {
            double ux = (mask & (1 << i)) ? 0.5 : -0.2;
            put_chunk(chunks, (size_t)i, 1, 0, 10.0, 0.0, ux, 0.0);
            put_slot(slots, (size_t)i, chunks + i * 64, col);
        }
        uint64_t ks = sim(&info, &sn, 0, &rs, &ws);
        uint64_t ka = avx(&info, &sn, 0, &ra, &wa);
        CHECK(ks == ka && rs == ra);
    }

    // Mode 4 stale-mask superset test: lane 0 improves to 4.0, lane 1 is 9.0 (<100 but >=4.0)
    put_chunk(chunks, 0, 1, 0, 2.0, 0.0, 0.0, 0.0); // score 4.0
    put_chunk(chunks, 1, 2, 0, 3.0, 0.0, 0.0, 0.0); // score 9.0 (diff ID, but stale vs 4.0!)
    put_chunk(chunks, 2, 1, 0, 10.0, 0.0, -0.2, 0.0);
    put_chunk(chunks, 3, 1, 0, 10.0, 0.0, 0.5, 0.0); // erase at lane 3
    sn.base_geom.has_best = 1;
    sn.base_geom.best_proto = 1;
    sn.best_chunk = chunks + 7 * 64;
    CHECK(sim(&info, &sn, 0, &rs, &ws) == avx(&info, &sn, 0, &ra, &wa));
    uint64_t ks4 = sim(&info, &sn, 1, &rs, &ws);
    uint64_t ka4 = avx(&info, &sn, 1, &ra, &wa);
    CHECK(ks4 == 3ULL && ka4 == 3ULL);
    check_eq_win(&ws, &wa);
    CHECK(wa.updated == 1 && wa.idx == 0ULL && wa.chunk == chunks);

    // Filter tests: 1..8 accepted, 9 rejected
    uint16_t flist[9] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };
    uintptr_t fb = (uintptr_t)flist;
    uintptr_t fe = (uintptr_t)(flist + 8);
    memcpy(col + 0x148U, &fb, 8);
    memcpy(col + 0x150U, &fe, 8);
    for (int i = 0; i < 4; i++) put_chunk(chunks, (size_t)i, 1, 0, 10.0, 0.0, -0.2, 0.0);
    CHECK(avx(&info, &sn, 0, &ra, &wa) == 4ULL && ra == FA_ACR_REJ_NONE);
    fe = (uintptr_t)(flist + 9);
    memcpy(col + 0x150U, &fe, 8);
    CHECK(avx(&info, &sn, 0, &ra, &wa) == 0ULL && ra == FA_ACR_REJ_FILTER_LONG);
    fb = 0; fe = 0;
    memcpy(col + 0x148U, &fb, 8);
    memcpy(col + 0x150U, &fe, 8);

    // Randomized differential test (10,000 seeds)
    uint64_t rng = 0x123456789abcdef0ULL;
    for (int it = 0; it < 10000; it++) {
        for (int i = 0; i < 4; i++) {
            rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
            double px = ((double)((int64_t)(rng & 0xffff) - 32768)) * 0.001;
            rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
            double py = ((double)((int64_t)(rng & 0xffff) - 32768)) * 0.001;
            rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
            double ux = ((double)((int64_t)(rng & 0x3fff) - 8192)) * 0.001;
            rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
            double uy = ((double)((int64_t)(rng & 0x3fff) - 8192)) * 0.001;
            uint16_t pid = (uint16_t)(rng & 1ULL);
            put_chunk(chunks, (size_t)i, pid, 0, px, py, ux, uy);
        }
        rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
        sn.base_geom.plat_speed = ((double)((int64_t)(rng & 0xff) - 128)) * 0.01;
        sn.base_geom.min_dist = ((double)(rng & 0xff)) * 0.02;
        sn.base_geom.speed = 0.5 + ((double)(rng & 0xff)) * 0.01;
        sn.base_geom.best_score = ((double)(rng & 0x3ff)) * 0.1;
        sn.base_geom.has_best = (int)(rng & 1ULL);
        sn.base_geom.best_proto = (uint16_t)((rng >> 1) & 1ULL);

        for (int m4 = 0; m4 <= 1; m4++) {
            uint64_t ks = sim(&info, &sn, m4, &rs, &ws);
            uint64_t ka = avx(&info, &sn, m4, &ra, &wa);
            CHECK(ks == ka && rs == ra);
            if (m4) check_eq_win(&ws, &wa);
        }
    }
}

static void test_guard_page(sim_ex_fn_t avx) {
    FaAcRelaxedInfoMirror info;
    fill_info(&info);
    uint8_t col[0x200];
    uint8_t chunks[8 * 64];
    memset(col, 0, sizeof(col));
    memset(chunks, 0, sizeof(chunks));

    uint8_t *pages = (uint8_t *)mmap(NULL, 8192, PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(pages != MAP_FAILED);
    CHECK(mprotect(pages + 4096, 4096, PROT_NONE) == 0);

    for (size_t i = 0; i < 8; i++) put_chunk(chunks, i, 1, 0, 10.0, 0.0, -0.2, 0.0);
    for (size_t n = 1; n <= 9; n++) {
        uint8_t *slots = pages + 4096 - n * 40;
        for (size_t i = 0; i < n; i++) put_slot(slots, i, chunks + (i & 7) * 64, col);
        FaAcRelSnap sn;
        memset(&sn, 0, sizeof(sn));
        sn.col = col;
        sn.pbeg = (uintptr_t)slots;
        sn.pend = (uintptr_t)(slots + n * 40);
        sn.pcap = sn.pend;
        sn.plat_beg = (uintptr_t)chunks;
        sn.plat_end = (uintptr_t)(chunks + 8 * 64);
        sn.idx = 0;
        sn.count = n;
        sn.base_geom.lo_x = -5.0; sn.base_geom.lo_y = -5.0;
        sn.base_geom.hi_x = 5.0;  sn.base_geom.hi_y = 5.0;
        sn.base_geom.speed = 1.0;
        sn.base_geom.best_score = 100.0;
        int rej = -1;
        uint64_t k = avx(&info, &sn, 0, &rej, NULL);
        CHECK(k == (n / 4) * 4 && rej == FA_ACR_REJ_NONE);
    }
    munmap(pages, 8192);
}

typedef struct {
    int      path; // 1 = replay, 2 = loop_inc
    uint64_t r15, r13, r10, rax, rcx, rdx;
} BridgeRes;

static int      g_mock_calls = 0;
static uint64_t g_mock_ret = 0;
static uint64_t g_mock_win_chunk = 0;
static int      g_mock_sp_misaligned = 0;

static uint64_t mock_m1(const void *rbp, const void *plat, const void *best,
                        uint64_t idx, const uint64_t *regs) {
    (void)rbp; (void)plat; (void)best; (void)idx; (void)regs;
    uintptr_t sp = 0;
    __asm__ volatile ("mov %%rsp, %0" : "=r"(sp));
    if ((sp & 15U) != 8U) g_mock_sp_misaligned = 1; // at function entry after call, rsp % 16 == 8
    g_mock_calls++;
    return g_mock_ret;
}

static uint64_t mock_m4(void *rbp, const void *plat, const void *best,
                        uint64_t idx, const uint64_t *regs, FaAcRelWinOut *out_win) {
    (void)rbp; (void)plat; (void)best; (void)idx; (void)regs;
    uintptr_t sp = 0;
    __asm__ volatile ("mov %%rsp, %0" : "=r"(sp));
    if ((sp & 15U) != 8U) g_mock_sp_misaligned = 1;
    g_mock_calls++;
    out_win->chunk = (const uint8_t *)(uintptr_t)g_mock_win_chunk;
    return g_mock_ret;
}

static BridgeRes g_br;
static uint64_t g_saved_rsp;
// Operands of CALL_STUB. In registers, one could be overwritten before it is read.
static uint64_t g_in_stub, g_in_r15, g_in_rdx, g_in_r13, g_in_mis;

static void test_live_bridge(emit_bridge_fn_t emit_fn) {
    uint8_t *page = (uint8_t *)mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(page != MAP_FAILED);

    // Put a 2-byte NOP replay sequence that jumps to a tiny return-to-C epilogue
    // Instead, emit our own landing code inside page[2048..] that stores regs into g_br and returns.
    uint8_t *ep = page + 2048;
    // landing replay (path=1): mov [g_br_ptr], ...; mov rsp, [g_saved_rsp]; ret
    // Use r11 as scratch to load &g_br
    uint8_t land1[64], land2[64];
    size_t o1 = 0, o2 = 0;
    uintptr_t p_br = (uintptr_t)&g_br;
    uintptr_t p_sp = (uintptr_t)&g_saved_rsp;

    // land1: path = 1
    memcpy(land1 + o1, "\x49\xbb", 2); o1 += 2; memcpy(land1 + o1, &p_br, 8); o1 += 8; // movabs r11, &g_br
    memcpy(land1 + o1, "\x41\xc7\x03\x01\x00\x00\x00", 7); o1 += 7;                    // mov dword [r11], 1
    memcpy(land1 + o1, "\x4d\x89\x7b\x08", 4); o1 += 4;                                // mov [r11+8], r15
    memcpy(land1 + o1, "\x4d\x89\x6b\x10", 4); o1 += 4;                                // mov [r11+16], r13
    memcpy(land1 + o1, "\x4d\x89\x53\x18", 4); o1 += 4;                                // mov [r11+24], r10
    memcpy(land1 + o1, "\x49\x89\x43\x20", 4); o1 += 4;                                // mov [r11+32], rax
    memcpy(land1 + o1, "\x49\x89\x4b\x28", 4); o1 += 4;                                // mov [r11+40], rcx
    memcpy(land1 + o1, "\x49\x89\x53\x30", 4); o1 += 4;                                // mov [r11+48], rdx
    memcpy(land1 + o1, "\x49\xbb", 2); o1 += 2; memcpy(land1 + o1, &p_sp, 8); o1 += 8; // movabs r11, &g_saved_rsp
    memcpy(land1 + o1, "\x49\x8b\x23", 3); o1 += 3;                                    // mov rsp, [r11]
    land1[o1++] = 0xc3;                                                                // ret

    // land2: path = 2
    memcpy(land2, land1, o1);
    o2 = o1;
    land2[13] = 2; // path = 2

    uintptr_t replay_addr = (uintptr_t)(ep);
    uintptr_t inc_addr    = (uintptr_t)(ep + 128);
    memcpy((void *)replay_addr, land1, o1);
    memcpy((void *)inc_addr,    land2, o2);

    uint8_t nops[14];
    memset(nops, 0x90, sizeof(nops));
    uintptr_t stub_m1 = emit_fn(page, 1024, nops, 14, replay_addr, inc_addr, 0, (uintptr_t)&mock_m1);
    uintptr_t stub_m4 = emit_fn(page + 1024, 1024, nops, 14, replay_addr, inc_addr, 1, (uintptr_t)&mock_m4);
    CHECK(stub_m1 != 0 && stub_m4 != 0);
    CHECK(mprotect(page, 4096, PROT_READ | PROT_EXEC) == 0);

    // Helper macro to invoke stub with sentinel registers
    #define CALL_STUB(STUB, R15, RDX, R13, MIS) do { \
        memset(&g_br, 0, sizeof(g_br)); \
        g_mock_calls = 0; \
        g_mock_sp_misaligned = 0; \
        g_in_stub = (uint64_t)(STUB); \
        g_in_r15 = (uint64_t)(R15); \
        g_in_rdx = (uint64_t)(RDX); \
        g_in_r13 = (uint64_t)(R13); \
        g_in_mis = (uint64_t)(MIS); \
        __asm__ volatile ( \
            "push %%rbx\n\tpush %%r12\n\tpush %%r13\n\tpush %%r14\n\tpush %%r15\n\t" \
            "lea 1f(%%rip), %%rax\n\tpush %%rax\n\t" \
            "mov %%rsp, %[sp]\n\t" \
            "cmpq $0, %[mis]\n\tje 2f\n\tsub $8, %%rsp\n\t2:\n\t" \
            "mov %[stub], %%r11\n\t" \
            "mov %[r15], %%r15\n\tmov %[rdx], %%rdx\n\tmov %[r13], %%r13\n\t" \
            "mov $0x1111, %%rax\n\tmov $0x2222, %%rcx\n\tmov $0x3333, %%r10\n\t" \
            "jmp *%%r11\n\t" \
            "1:\n\t" \
            "pop %%r15\n\tpop %%r14\n\tpop %%r13\n\tpop %%r12\n\tpop %%rbx\n\t" \
            : [sp]"=m"(g_saved_rsp) \
            : [stub]"m"(g_in_stub), [r15]"m"(g_in_r15), [rdx]"m"(g_in_rdx), \
              [r13]"m"(g_in_r13), [mis]"m"(g_in_mis) \
            : "rax", "rcx", "rdx", "rdi", "rsi", "r8", "r9", "r10", "r11", "memory", "cc" \
        ); \
    } while (0)

    // Test Mode 1 & Mode 4: rem < 4 bypasses helper completely
    for (int m = 0; m <= 1; m++) {
        uintptr_t st = m ? stub_m4 : stub_m1;
        for (int mis = 0; mis <= 1; mis++) {
            g_mock_ret = 4;
            CALL_STUB(st, 5, 8, 0xabcd, mis); // rem = 3
            CHECK(g_mock_calls == 0 && g_br.path == 1);
            CHECK(g_br.r15 == 5 && g_br.rdx == 8 && g_br.r13 == 0xabcd && g_br.r10 == 0x3333);

            // rem = 8, k = 0 -> helper called once, takes replay, regs intact
            g_mock_ret = 0;
            CALL_STUB(st, 5, 13, 0xabcd, mis);
            CHECK(g_mock_calls == 1 && g_mock_sp_misaligned == 0 && g_br.path == 1);
            CHECK(g_br.r15 == 5 && g_br.rdx == 13 && g_br.r13 == 0xabcd && g_br.r10 == 0x3333);
            CHECK(g_br.rax == 0x1111 && g_br.rcx == 0x2222);

            // rem = 10, k = 1,2,3,4,8 -> takes loop_inc, r15 == 5 + k - 1
            uint64_t ks[5] = { 1, 2, 3, 4, 8 };
            for (int ki = 0; ki < 5; ki++) {
                g_mock_ret = ks[ki];
                g_mock_win_chunk = 0xdeadbeefULL;
                CALL_STUB(st, 5, 15, 0xabcd, mis);
                CHECK(g_mock_calls == 1 && g_mock_sp_misaligned == 0 && g_br.path == 2);
                CHECK(g_br.r15 == 5 + ks[ki] - 1);
                CHECK(g_br.r10 == 0x3333);
                CHECK(g_br.r13 == (m ? 0xdeadbeefULL : 0xabcdULL));
            }
        }
    }
    #undef CALL_STUB
    munmap(page, 4096);
}

int main(void) {
    isa_bits_fn_t isa = (isa_bits_fn_t)dlsym(RTLD_DEFAULT, "fa_test_ac_rel_isa_bits_ok");
    has_avx2_fn_t has = (has_avx2_fn_t)dlsym(RTLD_DEFAULT, "fa_test_ac_rel_has_avx2_os");
    transpose_fn_t tr = (transpose_fn_t)dlsym(RTLD_DEFAULT, "fa_test_ac_rel_transpose4");
    classify_fn_t cls = (classify_fn_t)dlsym(RTLD_DEFAULT, "fa_test_ac_rel_classify_one");
    sim_ex_fn_t sim   = (sim_ex_fn_t)dlsym(RTLD_DEFAULT, "fa_test_ac_rel_sim_prefix_ex");
    sim_ex_fn_t avx   = (sim_ex_fn_t)dlsym(RTLD_DEFAULT, "fa_test_ac_rel_avx2_prefix");
    emit_bridge_fn_t eb = (emit_bridge_fn_t)dlsym(RTLD_DEFAULT, "fa_test_ac_rel_emit_live_bridge");
    if (!isa || !has || !tr || !cls || !sim || !avx || !eb) {
        fprintf(stderr, "missing fa_test_ac_rel_* hooks\n");
        return 1;
    }
    test_isa_gating(isa);
    test_oracle(cls);
    test_live_bridge(eb);
    if (has(0)) {
        test_transpose(tr);
        test_avx2_vs_scalar(sim, avx);
        test_guard_page(avx);
    }
    printf("ac_relaxed: ok\n");
    return 0;
}
