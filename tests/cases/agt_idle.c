#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

typedef struct {
    uintptr_t upd_addr;
    size_t    upd_len;
    uint8_t   upd_steal;
    uintptr_t upd_phase_call_addr;
    uintptr_t upd_done_call_addr;
    uintptr_t try_addr;
    size_t    try_len;
    uintptr_t pre_addr;
    uintptr_t loop_head_addr;
    uintptr_t cand_call_addr;
    uintptr_t exhaust_addr;
    uintptr_t task_dtor_call_addr;
    uintptr_t task_dtor_addr;
    uint8_t   pre_orig[16];
    uint8_t   pre_len;
    uintptr_t can_addr;
    size_t    can_len;
    uintptr_t first_coll_call_addr;
    uintptr_t surf_coll_addr;
    size_t    surf_coll_len;
    uintptr_t tile_coll_addr;
    size_t    tile_coll_len;
    uintptr_t ent_collide_addr;
    size_t    ent_collide_len;
    uintptr_t as_ghost_addr;
    size_t    as_ghost_len;
    uintptr_t get_aabb_addr;
    size_t    get_aabb_len;
    uintptr_t vptr_plant;
    uintptr_t vptr_tree;
    uintptr_t ent_proto_vec;
    uintptr_t cmask_vec;
    uint8_t   valid;
    uint8_t   build_id_ok;
    uint8_t   fail_step;
} TestAgtInfo;

typedef int (*DecodeRadFn)(uint64_t bits, int32_t *out_r);
typedef int (*MaskMatchFn)(const uint8_t *xm, const uint8_t *ym);
typedef void (*ProbeFn)(const uint8_t *E, const uint8_t *T, uint64_t N64, uint32_t start32,
                        const TestAgtInfo *info, uint64_t *out_k, uint64_t *out_lc, uint8_t *out_stop);

static uint64_t d2u(double d) {
    uint64_t u;
    memcpy(&u, &d, 8);
    return u;
}

static void test_radius(DecodeRadFn fn) {
    int32_t r = -1;
    assert(!fn(d2u(0.0), &r));
    assert(!fn(d2u(-0.0), &r));
    assert(!fn(d2u(-1.0), &r));
    assert(!fn(0x0000000000000001ULL, &r)); // subnormal
    assert(!fn(0x7ff0000000000000ULL, &r)); // +Inf
    assert(!fn(0x7ff8000000000000ULL, &r)); // NaN
    assert(!fn(d2u(1.0 / 512.0), &r));      // < 1 scaled
    assert(fn(d2u(1.0 / 256.0), &r) && r == 1);
    assert(fn(d2u(0.5), &r) && r == 128);
    assert(fn(d2u(1.5), &r) && r == 384);
    assert(fn(d2u(8388608.0), &r) == 0);    // 2^23 * 256 = 2^31 overflows i32
    assert(fn(d2u(8388607.0), &r) && r == 8388607 * 256);
}

static void test_masks(MaskMatchFn fn) {
    uint8_t x[40], y[40];
    memset(x, 0, sizeof(x));
    memset(y, 0, sizeof(y));
    // No shared layer
    x[0] = 1; y[0] = 2;
    assert(fn(x, y) == 0);
    // Equal layers without self-collision flag
    x[0] = 1; y[0] = 1; x[0x20] = 0; y[0x20] = 0;
    assert(fn(x, y) == 0);
    // Equal layers WITH self-collision flag
    x[0x20] = 1; y[0x20] = 0;
    assert(fn(x, y) == 1);
    // Distinct layers with shared bit
    x[0] = 3; y[0] = 1; x[0x20] = 0; y[0x20] = 0;
    assert(fn(x, y) == 1);
    // tiles-only vs non-tile
    x[0x20] = 4; y[0x20] = 0;
    assert(fn(x, y) == 0);
    // tiles-only vs is-tile
    y[0x20] = 8;
    assert(fn(x, y) == 1);
    // Unknown high flag bit
    x[0x20] = 0x10;
    assert(fn(x, y) == -1);
}

static void test_spatial_probe(ProbeFn probe_fn) {
    static uint8_t E[0x400], P[0x1000], T[0x80], S[0x100], Q[0x400];
    static uint8_t chunk[0x2000], row_mem[32], chunk_ptrs[16];
    static uint8_t offsets[64], cmasks[80];
    static uint8_t ent_plant[0x80], ent_unk[0x80], conn1[0x40], conn2[0x40];
    static uint8_t *proto_ptrs[4];
    static uintptr_t proto_vec[3], cmask_vec[3];

    memset(E, 0, sizeof(E)); memset(P, 0, sizeof(P)); memset(T, 0, sizeof(T));
    memset(S, 0, sizeof(S)); memset(Q, 0, sizeof(Q)); memset(chunk, 0, sizeof(chunk));
    memset(row_mem, 0, sizeof(row_mem)); memset(chunk_ptrs, 0, sizeof(chunk_ptrs));
    memset(offsets, 0, sizeof(offsets)); memset(cmasks, 0, sizeof(cmasks));
    memset(ent_plant, 0, sizeof(ent_plant)); memset(ent_unk, 0, sizeof(ent_unk));
    memset(conn1, 0, sizeof(conn1)); memset(conn2, 0, sizeof(conn2));

    TestAgtInfo info;
    memset(&info, 0, sizeof(info));
    info.vptr_plant = 0xdead0010ULL;
    info.vptr_tree  = 0xdead0020ULL;
    info.ent_proto_vec = (uintptr_t)proto_vec;
    info.cmask_vec     = (uintptr_t)cmask_vec;

    proto_ptrs[1] = Q;
    proto_vec[0] = (uintptr_t)proto_ptrs;
    proto_vec[1] = (uintptr_t)(proto_ptrs + 4);
    cmask_vec[0] = (uintptr_t)cmasks;
    cmask_vec[1] = (uintptr_t)(cmasks + 80);

    // Query mask: layer 0 bit 0
    Q[0x2f0] = 1;
    // Entity mask 0: layer 0 bits 0,1 (distinct from query -> collides)
    cmasks[0] = 3;

    // Surface covers chunk (-1, -1)
    int32_t xmin = -1, xmax = 0, ymin = -1, ymax = 0;
    uintptr_t cptr = (uintptr_t)chunk;
    memcpy(chunk_ptrs, &cptr, 8);
    uintptr_t rd = (uintptr_t)chunk_ptrs;
    memcpy(row_mem + 0, &rd, 8);
    memcpy(row_mem + 8, &ymin, 4);
    memcpy(row_mem + 12, &ymax, 4);
    uintptr_t rb = (uintptr_t)row_mem;
    memcpy(S + 0x18, &rb, 8);
    memcpy(S + 0x20, &xmin, 4);
    memcpy(S + 0x24, &xmax, 4);

    // Tower at (-1, -1) in negative chunk (-1, -1), local cell (15, 15)
    int32_t ex = -1, ey = -1;
    memcpy(E + 0x50, &ex, 4);
    memcpy(E + 0x54, &ey, 4);
    uintptr_t pp = (uintptr_t)P, sp = (uintptr_t)S;
    memcpy(E + 0x48, &pp, 8);
    memcpy(E + 0x70, &sp, 8);

    // Radius 0.25 -> 64 units
    double rad = 0.25;
    memcpy(P + 0xe48, &rad, 8);
    uintptr_t ob = (uintptr_t)offsets, oe = (uintptr_t)(offsets + 16);
    memcpy(P + 0xe50, &ob, 8);
    memcpy(P + 0xe58, &oe, 8);

    // Offset 0: (0,0) -> center (-1,-1). Offset 1: (-2000,0) -> missing chunk.
    int32_t ox1 = -2000;
    memcpy(offsets + 8, &ox1, 4);

    uint16_t sid = 1;
    T[0] = 0; // Plant
    memcpy(T + 0x58, &sid, 2);

    // Place blocking Plant at cell (-1, -1) -> local (15, 15)
    uintptr_t vp = info.vptr_plant;
    memcpy(ent_plant, &vp, 8);
    int32_t al = -100, at = -100, ar = 100, ab = 100;
    memcpy(ent_plant + 0x58, &al, 4);
    memcpy(ent_plant + 0x5c, &at, 4);
    memcpy(ent_plant + 0x60, &ar, 4);
    memcpy(ent_plant + 0x64, &ab, 4);
    uintptr_t ep = (uintptr_t)ent_plant;
    memcpy(conn1 + 0x20, &ep, 8);
    uintptr_t c1 = (uintptr_t)conn1;
    memcpy(chunk + 0xc20 + 15 * 128 + 15 * 8, &c1, 8);

    uint64_t k = 0, lc = 0;
    uint8_t stop = 0;
    probe_fn(E, T, 2, 0, &info, &k, &lc, &stop);
    assert(k == 1 && stop == 5 /* missing_chunk */);
    assert((int32_t)(lc & 0xffffffffU) == -1 && (int32_t)(lc >> 32) == -1);

    // Put unknown vptr AHEAD of the blocking plant -> must stop with k=0!
    uintptr_t vu = 0xdead9999ULL;
    memcpy(ent_unk, &vu, 8);
    uintptr_t eu = (uintptr_t)ent_unk;
    memcpy(conn2 + 0x20, &eu, 8);
    memcpy(conn2 + 0x08, &c1, 8);
    uintptr_t c2 = (uintptr_t)conn2;
    memcpy(chunk + 0xc20 + 15 * 128 + 15 * 8, &c2, 8);
    probe_fn(E, T, 2, 0, &info, &k, &lc, &stop);
    assert(k == 0 && stop == 8 /* unknown_vptr */);
}

int main(void) {
    DecodeRadFn rad_fn = (DecodeRadFn)dlsym(RTLD_DEFAULT, "fa_test_agt_decode_radius");
    MaskMatchFn mm_fn  = (MaskMatchFn)dlsym(RTLD_DEFAULT, "fa_test_agt_mask_matches");
    ProbeFn pr_fn      = (ProbeFn)dlsym(RTLD_DEFAULT, "fa_test_agt_probe");
    assert(rad_fn && mm_fn && pr_fn);

    test_radius(rad_fn);
    test_masks(mm_fn);
    test_spatial_probe(pr_fn);
    printf("agt_idle: PASS\n");
    return 0;
}
