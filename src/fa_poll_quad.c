// ============================================================================
// Quad-neighbor pollution diffusion (FA_POLL_QUAD), Linux 2.1.28
//
// Surface::update (+0x3d49..+0x3f19) diffuses pollution from the active chunk
// node (Chunk* + 0x10) to four neighbors in strict order: +Y, -Y, +X, -X.
// Here we fetch all four neighbor Chunk* pointers from the three grid columns,
// issue independent status, pollution, and activation reads together, validate
// every precondition before any store, and perform the sequential transfers in
// native +Y, -Y, +X, -X order with FMA disabled and zero rounding changes.
//
// Modes: 0 = off, 1 = live, 2 = shadow (predict + compare against native)
// ============================================================================

enum {
    PQ_FB_NONE   = 0,
    PQ_FB_BOUNDS = 1,
    PQ_FB_GRID   = 2,
    PQ_FB_NULL   = 3,
    PQ_FB_STATUS = 4,
    PQ_FB_ACT    = 5,
    PQ_FB_NAN    = 6
};

typedef struct {
    uint8_t  *node;
    uint8_t  *nb[4];
    uint64_t  src_bits;
    uint64_t  nb_bits[4];
    uintptr_t anext[4];
    uintptr_t pnext[4];
} FaPollQuadPred;

typedef struct {
    int            active;
    FaPollQuadPred pred;
} FaPollQuadShadow;

typedef struct {
    unsigned long fast;
    unsigned long xfer;
    unsigned long no_xfer;
    unsigned long fb_bounds;
    unsigned long fb_grid;
    unsigned long fb_null;
    unsigned long fb_status;
    unsigned long fb_act;
    unsigned long fb_nan;
    unsigned long checks;
    unsigned long mism;
} FaPollQuadStats;

static int cfg_poll_quad, poll_quad_active;
static FaPollQuadStats pq_stats;
static __thread FaPollQuadShadow tls_pq_shadow;

static inline uint64_t pq_ld_u64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline int32_t pq_ld_i32(const uint8_t *p) {
    int32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uintptr_t pq_ld_ptr(const uint8_t *p) {
    uintptr_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline double pq_ld_f64(const uint8_t *p) {
    double v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline void pq_st_f64(uint8_t *p, double v) {
    memcpy(p, &v, sizeof(v));
}

static inline uint64_t pq_f64_bits(double v) {
    uint64_t b;
    memcpy(&b, &v, sizeof(b));
    return b;
}

static inline int pq_chunk_active_noop(const uint8_t *chunk, uintptr_t anext,
                                       uintptr_t pnext, uintptr_t ent) {
    uintptr_t base = (uintptr_t)chunk;
    return pnext != (base + 0x10U) && (anext != base || ent == (base + 0x1488U));
}

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#else
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif

static inline double pq_diffusion_ratio(const uint8_t *settings) {
    const uint8_t *p = settings + 0x10;
    if (p[0x10] == 0) {
        do {
            p = (const uint8_t *)pq_ld_ptr(p);
        } while (p[0x10] != 1);
    }
    return pq_ld_f64(p + 0x08);
}

static inline int fa_poll_quad_eval(uint8_t *node, const uint8_t *settings,
                                    int do_write, FaPollQuadPred *pred,
                                    int *reason, int *did_xfer) {
    if (did_xfer) *did_xfer = 0;
    const uint8_t *surface = (const uint8_t *)pq_ld_ptr(node + 0x1430);
    uint64_t xy = pq_ld_u64(node + 0x1438);
    int32_t x = (int32_t)(uint32_t)xy;
    int32_t y = (int32_t)(uint32_t)(xy >> 32);

    // Ensure all four neighbors stay inside native [-32768, 32767] bounds
    // without signed overflow on x +/- 1 or y +/- 1.
    if (((uint32_t)x + 32767U) > 65533U || ((uint32_t)y + 32767U) > 65533U) {
        if (reason) *reason = PQ_FB_BOUNDS;
        return 0;
    }

    const uint8_t *cols = (const uint8_t *)pq_ld_ptr(surface + 0x18);
    int32_t x_lo = pq_ld_i32(surface + 0x20);
    int32_t x_hi = pq_ld_i32(surface + 0x24);
    if (!cols || (int64_t)x - 1 < (int64_t)x_lo || (int64_t)x + 1 >= (int64_t)x_hi) {
        if (reason) *reason = PQ_FB_GRID;
        return 0;
    }

    const uint8_t *col_c = cols + ((int64_t)x - (int64_t)x_lo) * 16;
    const uint8_t *col_r = col_c + 16;
    const uint8_t *col_l = col_c - 16;

    const uint8_t *cells_c = (const uint8_t *)pq_ld_ptr(col_c);
    int32_t cy_lo = pq_ld_i32(col_c + 8);
    int32_t cy_hi = pq_ld_i32(col_c + 12);
    const uint8_t *cells_r = (const uint8_t *)pq_ld_ptr(col_r);
    int32_t ry_lo = pq_ld_i32(col_r + 8);
    int32_t ry_hi = pq_ld_i32(col_r + 12);
    const uint8_t *cells_l = (const uint8_t *)pq_ld_ptr(col_l);
    int32_t ly_lo = pq_ld_i32(col_l + 8);
    int32_t ly_hi = pq_ld_i32(col_l + 12);

    if (!cells_c || !cells_r || !cells_l ||
        (int64_t)y - 1 < (int64_t)cy_lo || (int64_t)y + 1 >= (int64_t)cy_hi ||
        (int64_t)y < (int64_t)ry_lo || (int64_t)y >= (int64_t)ry_hi ||
        (int64_t)y < (int64_t)ly_lo || (int64_t)y >= (int64_t)ly_hi) {
        if (reason) *reason = PQ_FB_GRID;
        return 0;
    }

    // Order: n0 = +Y, n1 = -Y, n2 = +X, n3 = -X (matches neighborCoords).
    int64_t cy_idx = (int64_t)y - (int64_t)cy_lo;
    int64_t ry_idx = (int64_t)y - (int64_t)ry_lo;
    int64_t ly_idx = (int64_t)y - (int64_t)ly_lo;
    uint8_t *n0 = (uint8_t *)pq_ld_ptr(cells_c + (cy_idx + 1) * 8);
    uint8_t *n1 = (uint8_t *)pq_ld_ptr(cells_c + (cy_idx - 1) * 8);
    uint8_t *n2 = (uint8_t *)pq_ld_ptr(cells_r + ry_idx * 8);
    uint8_t *n3 = (uint8_t *)pq_ld_ptr(cells_l + ly_idx * 8);
    if (!n0 || !n1 || !n2 || !n3) {
        if (reason) *reason = PQ_FB_NULL;
        return 0;
    }

    // Issue all independent status, pollution, and activation reads together.
    uint8_t st0 = n0[0x1424], st1 = n1[0x1424], st2 = n2[0x1424], st3 = n3[0x1424];
    double p0 = pq_ld_f64(n0 + 0x14a8);
    double p1 = pq_ld_f64(n1 + 0x14a8);
    double p2 = pq_ld_f64(n2 + 0x14a8);
    double p3 = pq_ld_f64(n3 + 0x14a8);
    uintptr_t ent0 = pq_ld_ptr(n0 + 0x1488), an0 = pq_ld_ptr(n0), pn0 = pq_ld_ptr(n0 + 0x10);
    uintptr_t ent1 = pq_ld_ptr(n1 + 0x1488), an1 = pq_ld_ptr(n1), pn1 = pq_ld_ptr(n1 + 0x10);
    uintptr_t ent2 = pq_ld_ptr(n2 + 0x1488), an2 = pq_ld_ptr(n2), pn2 = pq_ld_ptr(n2 + 0x10);
    uintptr_t ent3 = pq_ld_ptr(n3 + 0x1488), an3 = pq_ld_ptr(n3), pn3 = pq_ld_ptr(n3 + 0x10);

    if (((st0 > 0x31U) & (st1 > 0x31U) & (st2 > 0x31U) & (st3 > 0x31U)) == 0) {
        if (reason) *reason = PQ_FB_STATUS;
        return 0;
    }
    if ((pq_chunk_active_noop(n0, an0, pn0, ent0) &
         pq_chunk_active_noop(n1, an1, pn1, ent1) &
         pq_chunk_active_noop(n2, an2, pn2, ent2) &
         pq_chunk_active_noop(n3, an3, pn3, ent3)) == 0) {
        if (reason) *reason = PQ_FB_ACT;
        return 0;
    }
    if (((p0 == p0) & (p1 == p1) & (p2 == p2) & (p3 == p3)) == 0) {
        if (reason) *reason = PQ_FB_NAN;
        return 0;
    }

    double s = pq_ld_f64(node + 0x1498);
    if (!(s == s)) {
        if (reason) *reason = PQ_FB_NAN;
        return 0;
    }

    if (p0 < s || p1 < s || p2 < s || p3 < s) {
        double ratio = pq_diffusion_ratio(settings);
        if (!(ratio == ratio)) {
            if (reason) *reason = PQ_FB_NAN;
            return 0;
        }
        if (did_xfer) *did_xfer = 1;
        if (p0 < s) {
            double t = (s - p0) * ratio;
            p0 = p0 + t;
            if (do_write) pq_st_f64(n0 + 0x14a8, p0);
            s = s - t;
        }
        if (p1 < s) {
            double t = (s - p1) * ratio;
            p1 = p1 + t;
            if (do_write) pq_st_f64(n1 + 0x14a8, p1);
            s = s - t;
        }
        if (p2 < s) {
            double t = (s - p2) * ratio;
            p2 = p2 + t;
            if (do_write) pq_st_f64(n2 + 0x14a8, p2);
            s = s - t;
        }
        if (p3 < s) {
            double t = (s - p3) * ratio;
            p3 = p3 + t;
            if (do_write) pq_st_f64(n3 + 0x14a8, p3);
            s = s - t;
        }
        if (do_write) pq_st_f64(node + 0x1498, s);
    }

    if (pred) {
        pred->node = node;
        pred->nb[0] = n0; pred->nb[1] = n1; pred->nb[2] = n2; pred->nb[3] = n3;
        pred->src_bits = pq_f64_bits(s);
        pred->nb_bits[0] = pq_f64_bits(p0);
        pred->nb_bits[1] = pq_f64_bits(p1);
        pred->nb_bits[2] = pq_f64_bits(p2);
        pred->nb_bits[3] = pq_f64_bits(p3);
        pred->anext[0] = an0; pred->anext[1] = an1; pred->anext[2] = an2; pred->anext[3] = an3;
        pred->pnext[0] = pn0; pred->pnext[1] = pn1; pred->pnext[2] = pn2; pred->pnext[3] = pn3;
    }
    if (reason) *reason = PQ_FB_NONE;
    return 1;
}

static int fa_poll_quad_live(uint8_t *node, const uint8_t *settings) {
    return fa_poll_quad_eval(node, settings, 1, NULL, NULL, NULL);
}

static int fa_poll_quad_count(uint8_t *node, const uint8_t *settings) {
    int reason = PQ_FB_NONE, did_xfer = 0;
    int ok = fa_poll_quad_eval(node, settings, 1, NULL, &reason, &did_xfer);
    if (ok) {
        __atomic_fetch_add(&pq_stats.fast, 1UL, __ATOMIC_RELAXED);
        if (did_xfer) __atomic_fetch_add(&pq_stats.xfer, 1UL, __ATOMIC_RELAXED);
        else          __atomic_fetch_add(&pq_stats.no_xfer, 1UL, __ATOMIC_RELAXED);
    } else {
        if (reason == PQ_FB_BOUNDS)      __atomic_fetch_add(&pq_stats.fb_bounds, 1UL, __ATOMIC_RELAXED);
        else if (reason == PQ_FB_GRID)   __atomic_fetch_add(&pq_stats.fb_grid, 1UL, __ATOMIC_RELAXED);
        else if (reason == PQ_FB_NULL)   __atomic_fetch_add(&pq_stats.fb_null, 1UL, __ATOMIC_RELAXED);
        else if (reason == PQ_FB_STATUS) __atomic_fetch_add(&pq_stats.fb_status, 1UL, __ATOMIC_RELAXED);
        else if (reason == PQ_FB_ACT)    __atomic_fetch_add(&pq_stats.fb_act, 1UL, __ATOMIC_RELAXED);
        else if (reason == PQ_FB_NAN)    __atomic_fetch_add(&pq_stats.fb_nan, 1UL, __ATOMIC_RELAXED);
    }
    return ok;
}

static int fa_poll_quad_shadow_enter(uint8_t *node, const uint8_t *settings) {
    int reason = PQ_FB_NONE, did_xfer = 0;
    tls_pq_shadow.active = 0;
    int ok = fa_poll_quad_eval(node, settings, 0, &tls_pq_shadow.pred, &reason, &did_xfer);
    if (ok) {
        tls_pq_shadow.active = 1;
        __atomic_fetch_add(&pq_stats.fast, 1UL, __ATOMIC_RELAXED);
        if (did_xfer) __atomic_fetch_add(&pq_stats.xfer, 1UL, __ATOMIC_RELAXED);
        else          __atomic_fetch_add(&pq_stats.no_xfer, 1UL, __ATOMIC_RELAXED);
    } else {
        if (reason == PQ_FB_BOUNDS)      __atomic_fetch_add(&pq_stats.fb_bounds, 1UL, __ATOMIC_RELAXED);
        else if (reason == PQ_FB_GRID)   __atomic_fetch_add(&pq_stats.fb_grid, 1UL, __ATOMIC_RELAXED);
        else if (reason == PQ_FB_NULL)   __atomic_fetch_add(&pq_stats.fb_null, 1UL, __ATOMIC_RELAXED);
        else if (reason == PQ_FB_STATUS) __atomic_fetch_add(&pq_stats.fb_status, 1UL, __ATOMIC_RELAXED);
        else if (reason == PQ_FB_ACT)    __atomic_fetch_add(&pq_stats.fb_act, 1UL, __ATOMIC_RELAXED);
        else if (reason == PQ_FB_NAN)    __atomic_fetch_add(&pq_stats.fb_nan, 1UL, __ATOMIC_RELAXED);
    }
    return ok;
}

static void fa_poll_quad_shadow_verify(void) {
    if (!tls_pq_shadow.active) return;
    tls_pq_shadow.active = 0;
    const FaPollQuadPred *p = &tls_pq_shadow.pred;
    int bad = (pq_ld_u64(p->node + 0x1498) != p->src_bits);
    for (int i = 0; i < 4; i++) {
        uint8_t *n = p->nb[i];
        bad |= (pq_ld_u64(n + 0x14a8) != p->nb_bits[i]);
        bad |= (pq_ld_ptr(n) != p->anext[i]);
        bad |= (pq_ld_ptr(n + 0x10) != p->pnext[i]);
    }
    __atomic_fetch_add(&pq_stats.checks, 1UL, __ATOMIC_RELAXED);
    if (bad) __atomic_fetch_add(&pq_stats.mism, 1UL, __ATOMIC_RELAXED);
}

#ifdef __clang__
#pragma STDC FP_CONTRACT DEFAULT
#else
#pragma GCC pop_options
#endif

static void fa_poll_quad_report(void) {
    unsigned long fast   = __atomic_load_n(&pq_stats.fast, __ATOMIC_RELAXED);
    unsigned long xfer   = __atomic_load_n(&pq_stats.xfer, __ATOMIC_RELAXED);
    unsigned long no_x   = __atomic_load_n(&pq_stats.no_xfer, __ATOMIC_RELAXED);
    unsigned long bnds   = __atomic_load_n(&pq_stats.fb_bounds, __ATOMIC_RELAXED);
    unsigned long grid   = __atomic_load_n(&pq_stats.fb_grid, __ATOMIC_RELAXED);
    unsigned long nullp  = __atomic_load_n(&pq_stats.fb_null, __ATOMIC_RELAXED);
    unsigned long status = __atomic_load_n(&pq_stats.fb_status, __ATOMIC_RELAXED);
    unsigned long act    = __atomic_load_n(&pq_stats.fb_act, __ATOMIC_RELAXED);
    unsigned long nan    = __atomic_load_n(&pq_stats.fb_nan, __ATOMIC_RELAXED);
    unsigned long fb     = bnds + grid + nullp + status + act + nan;
    unsigned long checks = __atomic_load_n(&pq_stats.checks, __ATOMIC_RELAXED);
    unsigned long mism   = __atomic_load_n(&pq_stats.mism, __ATOMIC_RELAXED);
    char buf[320];
    int n = snprintf(buf, sizeof(buf),
        "[FA POLL_QUAD] mode=%d on=%d fast=%lu xfer=%lu no_xfer=%lu fb=%lu "
        "(bounds=%lu grid=%lu null=%lu status=%lu act=%lu nan=%lu) checks=%lu mism=%lu\n",
        cfg_poll_quad, poll_quad_active, fast, xfer, no_x, fb,
        bnds, grid, nullp, status, act, nan, checks, mism);
    fa_write_stderr_sn(buf, sizeof(buf), n);
}

static int fa_poll_quad_install(void) {
    static const int32_t expect_nc[8] = { 0, 1, 0, -1, 1, 0, -1, 0 };
    if (!sym_table || !fa_build_id_2128(exe_build_id, exe_build_id_valid)) return 0;
    const uint8_t *p = (const uint8_t *)fa_symbol_at_size("_ZN7Surface6updateEv", 0xa59a);
    uintptr_t activate = fa_symbol_at_size("_ZN5Chunk25activateChunkForPollutionEv", 0x14a);
    if (!p || !activate ||
        memcmp(p + 0x3515, "\x4c\x8b\xa1\x18\x02\x00\x00", 7) ||
        memcmp(p + 0x3b8b, "\x4c\x89\x95\x60\xff\xff\xff", 7) ||
        memcmp(p + 0x3bb3, "\x0f\x83\x90\x01\x00\x00", 6) ||
        memcmp(p + 0x3bb9, "\xf2\x0f\x10\x8d\x70\xff\xff\xff", 8) ||
        memcmp(p + 0x3d49, "\x4d\x8d\x6c\x24\x10\x31\xdb\xeb\x1c", 9) ||
        memcmp(p + 0x3d60, "\x48\x83\xc3\x08\x48\x83\xfb\x20\x0f\x84\x4b\xfe\xff\xff", 14) ||
        memcmp(p + 0x3d6e, "\x48\x8b\x85\x60\xff\xff\xff\x48\x8b\x80\x38\x14\x00\x00", 14) ||
        memcmp(p + 0x3d7c, "\x48\x8d\x15", 3) ||
        memcmp(p + 0x3e4d, "\x41\x0f\xb6\x86\x24\x14\x00\x00\x3c\x31\x77\x37", 12) ||
        !fa_call_matches(p + 0x3f14, activate) ||
        memcmp((const uint8_t *)activate + 0x006,
               "\x48\x8d\x87\x88\x14\x00\x00\x48\x39\x87\x88\x14\x00\x00\x0f\x84\xde\x00\x00\x00\x48\x39\x3f", 23) ||
        memcmp((const uint8_t *)activate + 0x0f8,
               "\x48\x8d\x47\x10\x48\x39\x47\x10\x75\x41", 10)) return 0;

    int32_t nc_rel = pq_ld_i32(p + 0x3d7c + 3);
    const uint8_t *nc = (p + 0x3d7c + 7) + nc_rel;
    if (memcmp(nc, expect_nc, sizeof(expect_nc)) != 0) return 0;

    uintptr_t site_enter = (uintptr_t)(p + 0x3d49);
    uintptr_t site_exit  = (uintptr_t)(p + 0x3bb9);
    uint8_t *page = fa_rscan_alloc_near(site_enter);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patches[2];
    size_t npatches = 0;

    if (cfg_poll_quad == 1) {
        uintptr_t target = cfg_stats >= 2 ? (uintptr_t)fa_poll_quad_count
                                          : (uintptr_t)fa_poll_quad_live;
        patches[npatches++] = (FaRsPatch){ site_enter, rs_pc(&e), 7 };
        rs_bytes(&e, "\x48\x8b\xbd\x60\xff\xff\xff", 7); // mov rdi, [rbp-0xa0]
        rs_bytes(&e, "\x4c\x89\xe6", 3);                 // mov rsi, r12
        rs_call_fn(&e, target);
        rs_bytes(&e, "\x85\xc0", 2);                     // test eax, eax
        rs_bytes(&e, "\x0f\x84", 2);                     // je rel32 .fb
        size_t j_fb = e.pos;
        rs_u32(&e, 0);
        rs_jmp_abs(&e, site_exit);
        size_t lbl_fb = e.pos;
        int32_t d_fb = (int32_t)(lbl_fb - (j_fb + 4U));
        memcpy(e.buf + j_fb, &d_fb, 4);
        rs_bytes(&e, (const void *)site_enter, 7);
        rs_jmp_abs(&e, site_enter + 7);
    } else {
        patches[npatches++] = (FaRsPatch){ site_enter, rs_pc(&e), 7 };
        rs_bytes(&e, "\x48\x8b\xbd\x60\xff\xff\xff", 7); // mov rdi, [rbp-0xa0]
        rs_bytes(&e, "\x4c\x89\xe6", 3);                 // mov rsi, r12
        rs_call_fn(&e, (uintptr_t)fa_poll_quad_shadow_enter);
        rs_bytes(&e, (const void *)site_enter, 7);
        rs_jmp_abs(&e, site_enter + 7);

        rs_align16(&e);
        patches[npatches++] = (FaRsPatch){ site_exit, rs_pc(&e), 8 };
        rs_call_fn(&e, (uintptr_t)fa_poll_quad_shadow_verify);
        rs_bytes(&e, (const void *)site_exit, 8);
        rs_jmp_abs(&e, site_exit + 8);
    }

    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) != 0) {
        munmap(page, 4096);
        return 0;
    }
    __builtin___clear_cache((char *)page, (char *)(page + e.pos));
    if (!fa_patch_branches(patches, npatches, 0)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
