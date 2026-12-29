#define _GNU_SOURCE
#include <dlfcn.h>
#include <emmintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int (*bid_fn)(const uint8_t bid[20], int valid);
typedef int (*oracle_fn)(int32_t px, int32_t py, uint32_t ori, double dist, double pvx, double pvy);
typedef int (*predict_fn)(const uint8_t *e, int policy, uintptr_t vt, int vd, int vp,
                          uint8_t *leg, uint8_t *rej, uint16_t *fm, uint16_t *f1,
                          uint32_t *o1, float *h1, double *d1, double *e1);
typedef int (*pred_commit_fn)(uint8_t *e, uint8_t *es_ptr, int policy, uintptr_t vt,
                              int vd, int vp, uint8_t *leg, uint8_t *rej);
typedef uint32_t (*walk_fn)(int policy, uintptr_t vt, int vd, int vp,
                            void *sent, void **iter_ptr, void (*upd)(void *), uint64_t out[8]);

#define ENT_SZ   704U
#define NODE_OFF 0xb8U
#define FAKE_VT  UINT64_C(0x0000555512345670)

typedef struct { void *next; void *prev; } Node;

static uint8_t dummy_ent;
static uint8_t dummy_cb[0x200];

static void put_u16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static void put_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put_i32(uint8_t *p, int32_t v)  { memcpy(p, &v, 4); }
static void put_u64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static void put_ptr(uint8_t *p, void *v)    { memcpy(p, &v, sizeof(v)); }
static void put_f32(uint8_t *p, float v)    { memcpy(p, &v, 4); }
static void put_f64(uint8_t *p, double v)   { memcpy(p, &v, 8); }

static uint16_t get_u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t get_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t get_u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static float    get_f32(const uint8_t *p) { float v;    memcpy(&v, p, 4); return v; }
static double   get_f64(const uint8_t *p) { double v;   memcpy(&v, p, 8); return v; }

static void init_drop_entity(uint8_t e[ENT_SZ], uint8_t es[0x30]) {
    memset(e, 0xA5, ENT_SZ);
    memset(es, 0xA5, 0x30);
    put_u64(es + 0x00, FAKE_VT);
    es[0x10] = 1U;
    put_f64(es + 0x20, 100.0);

    put_i32(e + 0x50, 0);
    put_i32(e + 0x54, 0);
    put_u32(e + 0x150, 1U);
    put_ptr(e + 0x198, &dummy_ent);
    e[0x1b9] = 0x55U;
    put_u64(e + 0x1bc, UINT64_C(0x1122334455667788));
    put_u16(e + 0x1c4, 0x0088U); // drop route, stale scan/pickup bits
    put_ptr(e + 0x1d0, &dummy_ent);
    e[0x21a] = 1U;
    put_f64(e + 0x228, 1.0);     // e_move
    put_f64(e + 0x230, 2.0);     // e_rot
    put_f64(e + 0x238, 0.05);    // ext_spd
    put_u32(e + 0x240, 0x04000000U); // rot_spd (1/64 turn)
    put_u32(e + 0x248, 0x00000000U); // cur_ori
    put_f32(e + 0x24c, 0.25f);   // height
    put_f64(e + 0x250, 0.80);    // dist
    put_ptr(e + 0x258, es);
    put_ptr(e + 0x260, NULL);
    put_f64(e + 0x290, 0.0);
    put_f64(e + 0x298, -1.0);
    put_f64(e + 0x2a0, 1.0);     // drop tgt_dist
    put_u32(e + 0x2a8, 0x80000000U); // drop tgt_ori (half turn)
    put_f64(e + 0x2b0, 1.0);     // pickup tgt_dist
    put_u32(e + 0x2b8, 0x00000000U); // pickup tgt_ori
}

static void init_pickup_entity(uint8_t e[ENT_SZ], uint8_t es[0x30]) {
    init_drop_entity(e, es);
    put_u32(e + 0x150, 0U);
    e[0x21a] = 1U;
    put_u16(e + 0x1c4, 0x0004U); // pickup route, scan bit clear
    put_u32(e + 0x248, 0x80000000U); // facing opposite of (0,-1)
    put_f64(e + 0x290, 0.0);
    put_f64(e + 0x298, -1.0);
    put_u32(e + 0x2b8, 0x00000000U);
}

static void assert_eq_u64(uint64_t got, uint64_t want, const char *msg) {
    if (got != want) {
        fprintf(stderr, "FAIL %s: got=0x%llx want=0x%llx\n", msg,
                (unsigned long long)got, (unsigned long long)want);
        exit(1);
    }
}

static void test_build_id(bid_fn fn) {
    uint8_t bid[20] = {
        0x8e, 0x96, 0xf8, 0x6f, 0xca, 0x72, 0xe2, 0x43, 0x94, 0x9c,
        0xba, 0x5b, 0x63, 0x7b, 0x30, 0x9a, 0xee, 0x0c, 0x84, 0xdd
    };
    if (!fn(bid, 1)) { fprintf(stderr, "FAIL valid build id rejected\n"); exit(1); }
    if (fn(bid, 0))  { fprintf(stderr, "FAIL invalid build id flag accepted\n"); exit(1); }
    bid[19] ^= 1U;
    if (fn(bid, 1))  { fprintf(stderr, "FAIL wrong build id accepted\n"); exit(1); }
}

static void test_direction_and_arrival(predict_fn pred) {
    uint8_t e[ENT_SZ], es[0x30];
    uint8_t leg = 9, rej = 9;
    uint16_t fm = 0, f1 = 0;
    uint32_t o1 = 0;
    float h1 = 0;
    double d1 = 0, e1 = 0;

    // Half-turn preserves CW=0
    init_drop_entity(e, es);
    put_u16(e + 0x1c4, 0x0000U);
    int v = pred(e, 1, FAKE_VT, 1, 1, &leg, &rej, &fm, &f1, &o1, &h1, &d1, &e1);
    assert_eq_u64((uint64_t)v, 1, "half-turn CW=0 hit");
    assert_eq_u64(o1, 0xFC000000U, "half-turn CW=0 ori1");
    assert_eq_u64(f1 & 0x0400U, 0U, "half-turn CW=0 flag");

    // Half-turn preserves CW=1
    init_drop_entity(e, es);
    put_u16(e + 0x1c4, 0x0400U);
    v = pred(e, 1, FAKE_VT, 1, 1, &leg, &rej, &fm, &f1, &o1, &h1, &d1, &e1);
    assert_eq_u64((uint64_t)v, 1, "half-turn CW=1 hit");
    assert_eq_u64(o1, 0x04000000U, "half-turn CW=1 ori1");
    assert_eq_u64(f1 & 0x0400U, 0x0400U, "half-turn CW=1 flag");

    // Strict no-arrival boundary: gap = 2R-1 must reject, gap = 2R must hit
    const uint32_t R = 0x04000000U;
    init_drop_entity(e, es);
    put_u32(e + 0x240, R);
    put_u32(e + 0x248, 0U);
    put_u32(e + 0x2a8, 2U * R - 1U);
    v = pred(e, 1, FAKE_VT, 1, 1, &leg, &rej, &fm, &f1, &o1, &h1, &d1, &e1);
    assert_eq_u64((uint64_t)v, 0, "gap=2R-1 must reject");
    assert_eq_u64(rej, 11, "gap=2R-1 rej=FINAL_APPROACH");

    put_u32(e + 0x2a8, 2U * R);
    v = pred(e, 1, FAKE_VT, 1, 1, &leg, &rej, &fm, &f1, &o1, &h1, &d1, &e1);
    assert_eq_u64((uint64_t)v, 1, "gap=2R must hit");

    // R == 0 and R > 0x40000000 reject
    put_u32(e + 0x240, 0U);
    v = pred(e, 1, FAKE_VT, 1, 1, &leg, &rej, &fm, &f1, &o1, &h1, &d1, &e1);
    assert_eq_u64((uint64_t)v, 0, "R=0 must reject");
    put_u32(e + 0x240, 0x40000001U);
    v = pred(e, 1, FAKE_VT, 1, 1, &leg, &rej, &fm, &f1, &o1, &h1, &d1, &e1);
    assert_eq_u64((uint64_t)v, 0, "R>0x40000000 must reject");
}

static void test_stores_and_canaries(pred_commit_fn pc) {
    uint8_t e[ENT_SZ], es[0x30], orig_e[ENT_SZ], orig_es[0x30];
    uint8_t leg = 0, rej = 0;

    // Drop exact allowed byte set
    init_drop_entity(e, es);
    memcpy(orig_e, e, ENT_SZ);
    memcpy(orig_es, es, 0x30);
    int v = pc(e, es, 3, FAKE_VT, 1, 0, &leg, &rej);
    assert_eq_u64((uint64_t)v, 1, "drop commit hit");
    for (uint32_t i = 0; i < ENT_SZ; i++) {
        int allowed = (i == 0x1b9U) || (i >= 0x1bcU && i < 0x1c4U) ||
                      (i == 0x1c4U || i == 0x1c5U) ||
                      (i >= 0x248U && i < 0x258U);
        if (!allowed && e[i] != orig_e[i]) {
            fprintf(stderr, "FAIL drop wrote unexpected byte 0x%x\n", i);
            exit(1);
        }
    }
    assert_eq_u64(e[0x1b9], 0U, "drop belt byte reset");
    assert_eq_u64(get_u64(e + 0x1bc), UINT64_C(0x00000000ffffffff), "drop belt qword reset");
    assert_eq_u64(get_u16(e + 0x1c4) & 0x008cU, 0U, "drop flags masked 0xff73");
    for (uint32_t i = 0; i < 0x30; i++) {
        int allowed = (i >= 0x20U && i < 0x28U);
        if (!allowed && es[i] != orig_es[i]) {
            fprintf(stderr, "FAIL drop wrote unexpected es byte 0x%x\n", i);
            exit(1);
        }
    }

    // Pickup must NOT touch belt bytes
    init_pickup_entity(e, es);
    memcpy(orig_e, e, ENT_SZ);
    v = pc(e, es, 4, FAKE_VT, 0, 1, &leg, &rej);
    assert_eq_u64((uint64_t)v, 2, "pickup commit hit");
    for (uint32_t i = 0; i < ENT_SZ; i++) {
        int allowed = (i == 0x1c4U || i == 0x1c5U) || (i >= 0x248U && i < 0x258U);
        if (!allowed && e[i] != orig_e[i]) {
            fprintf(stderr, "FAIL pickup wrote unexpected byte 0x%x\n", i);
            exit(1);
        }
    }

    // Rejections must not touch any bytes
    init_pickup_entity(e, es);
    dummy_cb[0x1f9] = 1U;
    put_ptr(e + 0x260, dummy_cb);
    memcpy(orig_e, e, ENT_SZ);
    v = pc(e, es, 1, FAKE_VT, 1, 1, &leg, &rej);
    assert_eq_u64((uint64_t)v, 0, "cb special rejected");
    assert_eq_u64(rej, 5, "cb special code");
    if (memcmp(e, orig_e, ENT_SZ) != 0) {
        fprintf(stderr, "FAIL rejected entity modified\n");
        exit(1);
    }

    // MXCSR non-default rounding rejects
    uint32_t old_csr = _mm_getcsr();
    _mm_setcsr((old_csr & ~0x6000U) | 0x6000U); // round toward zero
    init_drop_entity(e, es);
    v = pc(e, es, 1, FAKE_VT, 1, 1, &leg, &rej);
    _mm_setcsr(old_csr);
    assert_eq_u64((uint64_t)v, 0, "non-default MXCSR rejected");
    assert_eq_u64(rej, 14, "MXCSR rej=FP_ENV");
}

static void test_pickup_geometry(predict_fn pred, oracle_fn oracle) {
    static const double dirs[4][2] = { {0.0, -1.0}, {1.0, 0.0}, {0.0, 1.0}, {-1.0, 0.0} };
    static const uint32_t facings[4] = { 0x00000000U, 0x40000000U, 0x80000000U, 0xc0000000U };
    static const double reaches[2] = { 1.0, 2.0 };
    static const double hdists[3] = { 0.0, 1.0, 2.0 };
    uint8_t e[ENT_SZ], es[0x30];
    uint8_t leg, rej;
    uint16_t fm, f1;
    uint32_t o1;
    float h1;
    double d1, e1;

    for (int d = 0; d < 4; d++) {
        for (int r = 0; r < 2; r++) {
            double pvx = dirs[d][0] * reaches[r];
            double pvy = dirs[d][1] * reaches[r];
            uint32_t face = facings[d];
            static const int32_t offs[5] = { -1, 0, 1, 0x40000000, -0x40000000 };
            for (int oi = 0; oi < 5; oi++) {
                uint32_t ori = face + (uint32_t)offs[oi];
                for (int hi = 0; hi < 3; hi++) {
                    init_pickup_entity(e, es);
                    put_u32(e + 0x248, ori);
                    put_f64(e + 0x250, hdists[hi]);
                    put_f64(e + 0x290, pvx);
                    put_f64(e + 0x298, pvy);
                    put_u32(e + 0x2b8, face);
                    int v = pred(e, 4, FAKE_VT, 0, 1, &leg, &rej, &fm, &f1, &o1, &h1, &d1, &e1);
                    if (v == 2) {
                        if (!oracle(0, 0, ori, hdists[hi], pvx, pvy)) {
                            fprintf(stderr, "FAIL false positive pickup d=%d r=%d ori=0x%x hd=%.1f\n",
                                    d, r, ori, hdists[hi]);
                            exit(1);
                        }
                    }
                }
            }
        }
    }
    // Diagonal vector must reject with UNSUP_GEOM
    init_pickup_entity(e, es);
    put_f64(e + 0x290, 1.0);
    put_f64(e + 0x298, 1.0);
    int v = pred(e, 4, FAKE_VT, 0, 1, &leg, &rej, &fm, &f1, &o1, &h1, &d1, &e1);
    assert_eq_u64((uint64_t)v, 0, "diagonal rejected");
    assert_eq_u64(rej, 7, "diagonal rej=UNSUP_GEOM");
}

static uint8_t walk_ents[8][ENT_SZ] __attribute__((aligned(64)));
static uint8_t walk_es[8][0x30];
static Node walk_sent;
static void *walk_iter;
static int g_inject_bug;

static void mock_native_upd(void *ent) {
    uint8_t *e = (uint8_t *)ent;
    uint8_t *es = NULL;
    memcpy(&es, e + 0x258, sizeof(es));
    uint16_t flg = get_u16(e + 0x1c4);
    uint32_t cnt = get_u32(e + 0x150);
    uint8_t  lsz = e[0x21a];
    int pu = ((flg & 4U) != 0U) && (cnt < (uint32_t)lsz);
    if (!pu) {
        flg = (uint16_t)(flg & 0xff73U);
        put_u16(e + 0x1c4, flg);
        e[0x1b9] = 0U;
        put_u64(e + 0x1bc, UINT64_C(0x00000000ffffffff));
    }
    uint32_t ho = pu ? 0x2b0U : 0x2a0U;
    uint32_t ori = get_u32(e + 0x248);
    uint32_t tgt = get_u32(e + ho + 8U);
    uint32_t R   = get_u32(e + 0x240);
    uint32_t q   = tgt - ori;
    int cw = (q < 0x80000000U) || (q == 0x80000000U && (flg & 0x0400U) != 0U);
    uint32_t ori1 = ori + (cw ? R : (uint32_t)(0U - R));
    flg = cw ? (uint16_t)(flg | 0x0400U) : (uint16_t)(flg & (uint16_t)~0x0400U);
    double dist = get_f64(e + 0x250);
    double tdist = get_f64(e + ho);
    double ext = get_f64(e + 0x238);
    double dx = tdist - dist;
    if (dx < -ext) dx = -ext;
    if (dx > ext) dx = ext;
    double em = get_f64(e + 0x228);
    double er = get_f64(e + 0x230);
    double need = er * ((double)R * 0x1p-32) + em * (dx < 0.0 ? -dx : dx);
    double en = get_f64(es + 0x20) - need;
    if (en < 0.0) en = 0.0;
    float scale = ((float)R * 0x1p-32f) * 20.0f;
    float tf = (float)tgt * 0x1p-32f;
    float af = (float)ori1 * 0x1p-32f;
    float hg = tf - af;
    if (hg < 0.0f) hg = -hg;
    float arc = (hg < (1.0f - hg)) ? hg : (1.0f - hg);
    float h1 = get_f32(e + 0x24c) + (arc - 0.25f) * scale;
    if (h1 < 0.0f) h1 = 0.0f;
    if (h1 > 0.75f) h1 = 0.75f;
    put_u16(e + 0x1c4, flg);
    put_f64(es + 0x20, en);
    put_f64(e + 0x250, dist + dx);
    put_u32(e + 0x248, ori1);
    put_f32(e + 0x24c, h1);
    if (g_inject_bug) e[0x150] ^= 1U;
}

static void setup_walk_list(void) {
    walk_sent.next = walk_ents[0] + NODE_OFF;
    walk_sent.prev = walk_ents[7] + NODE_OFF;
    for (int i = 0; i < 8; i++) {
        if (i & 1) init_pickup_entity(walk_ents[i], walk_es[i]);
        else       init_drop_entity(walk_ents[i], walk_es[i]);
        Node *n = (Node *)(walk_ents[i] + NODE_OFF);
        n->next = (i + 1 < 8) ? (walk_ents[i + 1] + NODE_OFF) : (uint8_t *)&walk_sent;
        n->prev = (i > 0) ? (walk_ents[i - 1] + NODE_OFF) : (uint8_t *)&walk_sent;
    }
}

static void test_walk_and_shadow(walk_fn walk) {
    uint64_t cnt[8] = {0};
    g_inject_bug = 0;
    setup_walk_list();
    uint32_t n = walk(2, FAKE_VT, 1, 1, &walk_sent, &walk_iter, mock_native_upd, cnt);
    assert_eq_u64(n, 8, "shadow walk count");
    assert_eq_u64(cnt[0], 8, "shadow visits");
    assert_eq_u64(cnt[1], 8, "shadow native_calls");
    assert_eq_u64(cnt[4], 4, "shadow drop verified");
    assert_eq_u64(cnt[5], 4, "shadow pickup verified");
    assert_eq_u64(cnt[6], 0, "shadow unverified");
    assert_eq_u64(cnt[7], 0, "shadow mismatches");

    // Injected single-byte mutation must be caught by shadow
    g_inject_bug = 1;
    setup_walk_list();
    walk(2, FAKE_VT, 1, 1, &walk_sent, &walk_iter, mock_native_upd, cnt);
    if (cnt[7] == 0) { fprintf(stderr, "FAIL shadow missed injected bug\n"); exit(1); }

    // Live both must skip native calls completely on all 8 eligible nodes
    g_inject_bug = 0;
    setup_walk_list();
    n = walk(1, FAKE_VT, 1, 1, &walk_sent, &walk_iter, mock_native_upd, cnt);
    assert_eq_u64(n, 8, "live walk count");
    assert_eq_u64(cnt[1], 0, "live native_calls == 0");
    assert_eq_u64(cnt[2], 4, "live drop hits");
    assert_eq_u64(cnt[3], 4, "live pickup hits");
}

int main(void) {
    bid_fn bfn = (bid_fn)dlsym(RTLD_DEFAULT, "fa_test_ins_motion_build_id");
    oracle_fn ofn = (oracle_fn)dlsym(RTLD_DEFAULT, "fa_test_ins_motion_pickup_oracle");
    predict_fn pfn = (predict_fn)dlsym(RTLD_DEFAULT, "fa_test_ins_motion_predict");
    pred_commit_fn pcfn = (pred_commit_fn)dlsym(RTLD_DEFAULT, "fa_test_ins_motion_predict_commit");
    walk_fn wfn = (walk_fn)dlsym(RTLD_DEFAULT, "fa_test_ins_motion_walk");
    if (!bfn || !ofn || !pfn || !pcfn || !wfn) {
        fprintf(stderr, "FAIL missing fa_test_ins_motion_* hooks\n");
        return 1;
    }
    test_build_id(bfn);
    test_direction_and_arrival(pfn);
    test_stores_and_canaries(pcfn);
    test_pickup_geometry(pfn, ofn);
    test_walk_and_shadow(wfn);
    printf("PASS ins_motion\n");
    return 0;
}
