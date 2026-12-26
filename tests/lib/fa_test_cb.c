// Test hooks for CB (fa_cb.c) detours, thunks, and MT stress

typedef struct {
    uintptr_t *vt;
    int32_t    delta;
    uint32_t   is_goocb;
    uintptr_t  real_fn;
} CbCollTarget;

typedef struct {
    const CbCollTarget *targets;
    int n_targets;
    int iters;
    int errs;
} CbCollArg;

static void *cb_coll_worker(void *arg) {
    CbCollArg *ca = (CbCollArg *)arg;
    memset(cb_vt_cache, 0, sizeof(cb_vt_cache));
    for (int it = 0; it < ca->iters; it++) {
        for (int i = 0; i < ca->n_targets; i++) {
            CbVtEntry e = cb_lookup_vt((uintptr_t)ca->targets[i].vt, &fa_cbm);
            if (e.delta != ca->targets[i].delta || e.is_goocb != ca->targets[i].is_goocb ||
                (uintptr_t)e.real_fn != ca->targets[i].real_fn) {
                ca->errs++;
                return NULL;
            }
        }
    }
    return NULL;
}

int32_t fa_test_cb_decode_thunk_target(const uint8_t *fn, uintptr_t *out_target) {
    return cb_decode_thunk(fn, out_target);
}

int fa_test_cb_vt_collision_stress(void) {
    ensure_init();
    FaCbmInfo saved_cbm = fa_cbm;
    fa_cbm.vt_idx = 1;
    fa_cbm.goocb_valid = 1;
    fa_cbm.goocb_delta = -512;

    static const uint8_t th_goocb[] = { 0x48, 0x81, 0xc7, 0x00, 0xfe, 0xff, 0xff, 0xe9, 0x10, 0x00, 0x00, 0x00 };
    static const uint8_t th_other[] = { 0x48, 0x83, 0xef, 0x40, 0xeb, 0x08 };

    // Allocate vtable array large enough to guarantee a slot collision
    uintptr_t (*vts)[4] = (uintptr_t (*)[4])calloc(512, sizeof(*vts));
    if (!vts) { fa_cbm = saved_cbm; return -1; }

    int idx_a = -1, idx_b = -1;
    int first_for_slot[128];
    for (int s = 0; s < 128; s++) first_for_slot[s] = -1;
    for (int i = 0; i < 512; i++) {
        uint32_t slot = cb_vt_slot((uintptr_t)vts[i]);
        if (first_for_slot[slot] >= 0) {
            idx_a = first_for_slot[slot];
            idx_b = i;
            break;
        }
        first_for_slot[slot] = i;
    }
    if (idx_a < 0 || idx_b < 0) {
        free(vts);
        fa_cbm = saved_cbm;
        return -2;
    }

    vts[idx_a][1] = (uintptr_t)th_goocb;
    vts[idx_b][1] = (uintptr_t)th_other;
    CbCollTarget targets[2] = {
        { &vts[idx_a][0], -512, 1U, (uintptr_t)th_goocb + 12U + 0x10U },
        { &vts[idx_b][0],  -64, 0U, (uintptr_t)th_other + 6U + 0x08U },
    };

    pthread_t th[8];
    CbCollArg args[8];
    int started = 0;
    for (; started < 8; started++) {
        CbCollArg *a = &args[started];
        a->targets = targets;
        a->n_targets = 2;
        a->iters = 4000;
        a->errs = 0;
        if (pthread_create(&th[started], NULL, cb_coll_worker, a) != 0) break;
    }
    int total_errs = 8 - started;
    for (int i = 0; i < started; i++) {
        pthread_join(th[i], NULL);
        total_errs += args[i].errs;
    }

    free(vts);
    fa_cbm = saved_cbm;
    return total_errs;
}

int fa_test_cb_lookup_null_vt(void) {
    ensure_init();
    CbVtEntry e = cb_lookup_vt(0, &fa_cbm);
    return (e.delta == 0 && !e.is_goocb && !e.real_fn) ? 0 : -1;
}

// Synthetic CB detour runtime harness

typedef struct {
    uint64_t magic;
    uint32_t id;
    uint32_t kind;
    uint8_t  body[0x200];
    uintptr_t *sub_vt; // offset 0x210 (528 bytes from base)
} TestCbObj;

static int      *g_cb_visits;
static int       g_cb_n_items;
static uint64_t  g_cb_exp_tick;
static uint8_t  *g_cb_mt_base;
static size_t    g_cb_mt_stride;
static int       g_cb_n_workers;
static int       g_cb_finishes;
static int       g_cb_errs;

static void cb_test_record_visit(uint32_t id, uint64_t tick, void *mt_out) {
    if (tick != g_cb_exp_tick) {
        __atomic_add_fetch(&g_cb_errs, 1, __ATOMIC_RELAXED);
        return;
    }
    uintptr_t diff = (uintptr_t)mt_out - (uintptr_t)g_cb_mt_base;
    if ((diff % g_cb_mt_stride) != 0 || (diff / g_cb_mt_stride) >= (size_t)g_cb_n_workers) {
        __atomic_add_fetch(&g_cb_errs, 1, __ATOMIC_RELAXED);
        return;
    }
    if ((int)id >= g_cb_n_items) {
        __atomic_add_fetch(&g_cb_errs, 1, __ATOMIC_RELAXED);
        return;
    }
    __atomic_add_fetch(&g_cb_visits[id], 1, __ATOMIC_RELAXED);
}

static void cb_test_goocb_upd(void *base_ptr, uint64_t tick, void *mt_out) {
    TestCbObj *o = (TestCbObj *)base_ptr;
    if (o->magic != 0xC0B00001ULL) {
        __atomic_add_fetch(&g_cb_errs, 1, __ATOMIC_RELAXED);
        return;
    }
    cb_test_record_visit(o->id, tick, mt_out);
}

static void cb_test_sub64_upd(void *base_ptr, uint64_t tick, void *mt_out) {
    // Subobject is at offset 0x210, thunk adjusted by neg 64 so base_ptr is at 0x1d0
    TestCbObj *o = (TestCbObj *)((uint8_t *)base_ptr - (0x210 - 64));
    if (o->magic != 0xC0B00002ULL) {
        __atomic_add_fetch(&g_cb_errs, 1, __ATOMIC_RELAXED);
        return;
    }
    cb_test_record_visit(o->id, tick, mt_out);
}

static void cb_test_direct_upd(void *sub_ptr, uint64_t tick, void *mt_out) {
    TestCbObj *o = (TestCbObj *)((uint8_t *)sub_ptr - offsetof(TestCbObj, sub_vt));
    if (o->magic != 0xC0B00003ULL) {
        __atomic_add_fetch(&g_cb_errs, 1, __ATOMIC_RELAXED);
        return;
    }
    cb_test_record_visit(o->id, tick, mt_out);
}

static void cb_test_finish(void *mt_out, size_t start) {
    (void)start;
    uintptr_t diff = (uintptr_t)mt_out - (uintptr_t)g_cb_mt_base;
    if ((diff % g_cb_mt_stride) != 0 || (diff / g_cb_mt_stride) >= (size_t)g_cb_n_workers) {
        __atomic_add_fetch(&g_cb_errs, 1, __ATOMIC_RELAXED);
    }
    __atomic_add_fetch(&g_cb_finishes, 1, __ATOMIC_RELAXED);
}

typedef struct {
    void    *cbm;
    uint32_t widx;
    cb_worker_fn update;
} CbRunArg;

static void *cb_run_worker(void *arg) {
    CbRunArg *a = (CbRunArg *)arg;
    memset(cb_vt_cache, 0, sizeof(cb_vt_cache));
    a->update(a->cbm, a->widx);
    return NULL;
}

int fa_test_cb_write_gate(void) {
    FaCbmInfo layout = {.goocb_valid = 1, .goocb_red_off = 0xb8, .goocb_grn_off = 0x140};
    for (unsigned off = 0; off <= 0x210; off++) {
        layout.goocb_state_off = off;
        if (cb_can_write_state(&layout, 0) ||
            cb_can_write_state(&layout, 1) != (off >= 0x1c0 && off <= 0x1ff)) return -1;
    }
    layout.goocb_state_off = 0x1d8;
    layout.goocb_valid = 0;
    if (cb_can_write_state(&layout, 1)) return -2;
    layout.goocb_valid = 1;
    layout.goocb_red_off = 0x1c0;
    if (cb_can_write_state(&layout, 1)) return -3;
    layout.goocb_red_off = 0xb8;
    layout.goocb_grn_off = 0x1b8; // shares a line with state for some base alignments
    if (cb_can_write_state(&layout, 1)) return -4;
    layout.goocb_grn_off = 0x198;
    return cb_can_write_state(&layout, 1) ? 0 : -5;
}

int fa_test_cb_detour_run(int mode, int writes, int batch, int d1, int d2, int d3,
                          int n_items, int n_workers,
                          int *out_visits, int *out_finishes, int *out_errors) {
    ensure_init();
    if (n_workers < 1 || n_workers > 8 || n_items < 0 || n_items > 4096) return -1;

    // Build executable thunks in an isolated page
    uint8_t *tpage = (uint8_t *)mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (tpage == MAP_FAILED) return -2;

    // Exercise both decoded layouts. Mode 1 uses the smaller subobject offset.
    const size_t sub = mode == 1 ? 0x200 : 0x210;
    const size_t red = mode == 1 ? 0xb8 : 0xc8;
    const size_t grn = mode == 1 ? 0x140 : 0x150;
    uint8_t *th0 = tpage;
    int32_t d0 = -(int32_t)sub;
    th0[0] = 0x48; th0[1] = 0x81; th0[2] = 0xc7;
    memcpy(th0 + 3, &d0, 4);
    th0[7] = 0xeb;
    th0[8] = (uint8_t)(32 - 9); // jump to tpage + 32

    // Stub at tpage + 32: ff 25 00000000 + abs64 cb_test_goocb_upd
    uint8_t *stub0 = tpage + 32;
    stub0[0] = 0xff; stub0[1] = 0x25;
    memset(stub0 + 2, 0, 4);
    uintptr_t fn0 = (uintptr_t)&cb_test_goocb_upd;
    memcpy(stub0 + 6, &fn0, 8);

    // Thunk 1 sub 64 from rdi + ff 25 00000000 + abs64 cb_test_sub64_upd
    uint8_t *th1 = tpage + 64;
    th1[0] = 0x48; th1[1] = 0x83; th1[2] = 0xef; th1[3] = 64;
    th1[4] = 0xff; th1[5] = 0x25;
    memset(th1 + 6, 0, 4);
    uintptr_t fn1 = (uintptr_t)&cb_test_sub64_upd;
    memcpy(th1 + 10, &fn1, 8);

    __builtin___clear_cache((char *)tpage, (char *)(tpage + 128));
    if (mprotect(tpage, 4096, PROT_READ | PROT_EXEC) != 0) {
        munmap(tpage, 4096);
        return -3;
    }

    uintptr_t vt_goocb[4]  = { 0, 0, (uintptr_t)th0, 0 };
    uintptr_t vt_sub64[4]  = { 0, 0, (uintptr_t)th1, 0 };
    uintptr_t vt_direct[4] = { 0, 0, (uintptr_t)&cb_test_direct_upd, 0 };

    uint64_t *net_dummy = (uint64_t *)calloc(16, sizeof(uint64_t));
    TestCbObj *objs = (TestCbObj *)calloc((size_t)(n_items > 0 ? n_items : 1), sizeof(TestCbObj));
    void **vec = (void **)calloc((size_t)(n_items > 0 ? n_items : 1), sizeof(void *));
    int *visits = (int *)calloc((size_t)(n_items > 0 ? n_items : 1), sizeof(int));
    uint8_t *mt_buf = (uint8_t *)calloc((size_t)n_workers, 128);
    if (!net_dummy || !objs || !vec || !visits || !mt_buf) {
        free(net_dummy); free(objs); free(vec); free(visits); free(mt_buf);
        munmap(tpage, 4096);
        return -4;
    }

    for (int i = 0; i < n_items; i++) {
        objs[i].id = (uint32_t)i;
        // Mix adjacent hits, vtable changes and all four wire combinations.
        if (i % 5 < 3) {
            objs[i].magic = 0xC0B00001ULL;
            uint8_t *base = (uint8_t *)&objs[i];
            *(void **)(base + red) = (i & 1) ? NULL : &net_dummy[0];
            *(void **)(base + grn) = (i & 2) ? NULL : &net_dummy[8];
            *(uintptr_t **)(base + sub) = vt_goocb;
            vec[i] = base + sub;
            continue;
        } else if (i % 5 == 3) {
            objs[i].magic = 0xC0B00002ULL;
            objs[i].sub_vt = vt_sub64;
        } else {
            objs[i].magic = 0xC0B00003ULL;
            objs[i].sub_vt = vt_direct;
        }
        vec[i] = &objs[i].sub_vt;
    }

    struct {
        void   **begin;
        void   **end;
        uint64_t map_tick;
        uint8_t *mt_out;
        size_t   atomic_idx;
    } cbm;
    cbm.begin = vec;
    cbm.end = vec + n_items;
    cbm.map_tick = 123456789ULL;
    cbm.mt_out = mt_buf;
    cbm.atomic_idx = 0;

    FaCbmInfo saved_cbm = fa_cbm;
    int s_opt = cfg_cb_opt, s_batch = cfg_cb_batch;
    int s_writes = cfg_cb_prefetchw;
    int s_d1 = cfg_cb_d1, s_d2 = cfg_cb_d2, s_d3 = cfg_cb_d3;

    memset(&fa_cbm, 0, sizeof(fa_cbm));
    fa_cbm.begin_off     = (uint32_t)offsetof(typeof(cbm), begin);
    fa_cbm.end_off       = (uint32_t)offsetof(typeof(cbm), end);
    fa_cbm.tick_off      = (uint32_t)offsetof(typeof(cbm), map_tick);
    fa_cbm.mt_out_off    = (uint32_t)offsetof(typeof(cbm), mt_out);
    fa_cbm.mt_stride     = 128;
    fa_cbm.atomic_off    = (uint32_t)offsetof(typeof(cbm), atomic_idx);
    fa_cbm.vt_idx        = 2;
    fa_cbm.finish_addr   = (uintptr_t)&cb_test_finish;
    fa_cbm.goocb_delta   = d0;
    fa_cbm.goocb_red_off = (uint32_t)red;
    fa_cbm.goocb_grn_off = (uint32_t)grn;
    fa_cbm.goocb_state_off = 0x1d8;
    fa_cbm.goocb_valid   = 1;
    fa_cbm.valid         = 1;

    cfg_cb_prefetchw = writes;
    cfg_cb_opt   = mode;
    cfg_cb_batch = batch;
    cfg_cb_d1    = d1;
    cfg_cb_d2    = d2;
    cfg_cb_d3    = d3;

    g_cb_visits    = visits;
    g_cb_n_items   = n_items;
    g_cb_exp_tick  = cbm.map_tick;
    g_cb_mt_base   = mt_buf;
    g_cb_mt_stride = 128;
    g_cb_n_workers = n_workers;
    g_cb_finishes  = 0;
    g_cb_errs      = 0;

    cb_worker_fn update = cb_select_update();
    if ((update == fa_cbm_update_full_nta_write) != (mode == 2 && writes && fa_has_prefetchw()))
        g_cb_errs++;
    if (n_workers == 1) {
        memset(cb_vt_cache, 0, sizeof(cb_vt_cache));
        update(&cbm, 0);
    } else {
        pthread_t th[8];
        CbRunArg args[8];
        int started = 0;
        for (; started < n_workers; started++) {
            CbRunArg *a = &args[started];
            a->update = update;
            a->cbm = &cbm;
            a->widx = (uint32_t)started;
            if (pthread_create(&th[started], NULL, cb_run_worker, a) != 0) break;
        }
        g_cb_errs += n_workers - started;
        for (int w = 0; w < started; w++) pthread_join(th[w], NULL);
    }

    int total_v = 0;
    for (int i = 0; i < n_items; i++) {
        if (visits[i] != 1) g_cb_errs++;
        total_v += visits[i];
    }
    if (out_visits)   *out_visits   = total_v;
    if (out_finishes) *out_finishes = g_cb_finishes;
    if (out_errors)   *out_errors   = g_cb_errs;

    fa_cbm       = saved_cbm;
    cfg_cb_prefetchw = s_writes;
    cfg_cb_opt   = s_opt;
    cfg_cb_batch = s_batch;
    cfg_cb_d1    = s_d1;
    cfg_cb_d2    = s_d2;
    cfg_cb_d3    = s_d3;

    free(net_dummy); free(objs); free(vec); free(visits); free(mt_buf);
    munmap(tpage, 4096);
    return 0;
}

int fa_test_cb_ins_try(void *b, uint64_t tick, int mode, const uint8_t cmp_op[6]) {
    if (mode == 1) return cb_ins_try_v1((uint8_t *)b, tick);
    if (mode == 3) return cb_ins_try_ext((uint8_t *)b, tick, cmp_op);
    return 0;
}

static int g_cbi_native_calls;
static uint8_t g_cbi_cmp_op[6] = { CB_CMP_GT, CB_CMP_LT, CB_CMP_EQ, CB_CMP_GE, CB_CMP_LE, CB_CMP_NE };

static void cbi_test_ins_upd(void *base_ptr, uint64_t tick, void *mt_out) {
    __atomic_add_fetch(&g_cbi_native_calls, 1, __ATOMIC_RELAXED);
    uint8_t *b = (uint8_t *)base_ptr;
    (void)mt_out;
    // Minimal faithful reference for the synthetic test objects:
    // if active & enabled & red/grn input, evaluate condition and update +1d8/+1d9/+1f9.
    if (b[0x11] != 1U) return;
    uint8_t red_in = b[0x29], grn_in = b[0x2a];
    const uint8_t *net = NULL;
    if (red_in == 1U && grn_in == 0U && cb_ins_ld_u64(b + 0x98) != cb_ins_ld_u64(b + 0xa0))
        net = cb_ins_ld_ptr(b + 0xb8);
    else if (grn_in == 1U && red_in == 0U && cb_ins_ld_u64(b + 0x120) != cb_ins_ld_u64(b + 0x128))
        net = cb_ins_ld_ptr(b + 0x140);
    if (!net) return;
    uint64_t last = cb_ins_ld_u64(b + 0x160);
    int refresh = (net[0x28] != 0U) || (last == tick) || (last == tick - 1ULL) || (b[0x1d9] != 0U);
    int c = b[0x1d8];
    if (refresh) {
        uint32_t id = cb_ins_ld_u32(b + 0x1bc);
        uint32_t key = (id << 8) | (uint32_t)b[0x1c0];
        const uint8_t *a = cb_ins_ld_ptr(net + 0x10);
        const uint8_t *z = cb_ins_ld_ptr(net + 0x18);
        int32_t x = 0;
        (void)cb_ins_lookup_any(a, z, key, &x);
        c = cb_ins_eval_cmp(g_cbi_cmp_op[b[0x1c4]], x, cb_ins_ld_i32(b + 0x1cc));
        b[0x1d8] = (uint8_t)c;
        b[0x1d9] = 0U;
    }
    if (b[0x1f9] != (uint8_t)(1 + c)) {
        b[0x1f9] = (uint8_t)(1 + c);
        void **endp = (void **)((uint8_t *)mt_out + 8);
        *endp = (uint8_t *)(*endp) + 32;
    }
}

static void cbi_test_other_upd(void *base_ptr, uint64_t tick, void *mt_out) {
    (void)base_ptr; (void)tick; (void)mt_out;
    __atomic_add_fetch(&g_cbi_native_calls, 1, __ATOMIC_RELAXED);
}

static void cbi_test_finish(void *mt_out, size_t start) {
    (void)mt_out; (void)start;
}

int fa_test_cb_ins_batch_run(int cb_mode, int ins_mode, int n_items, int n_workers,
                             int *out_native, int *out_errs,
                             uint64_t *out_checked, uint64_t *out_mismatches) {
    ensure_init();
    if (n_workers < 1 || n_workers > 4 || n_items < 0 || n_items > 1024) return -1;

    uint8_t *tpage = (uint8_t *)mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (tpage == MAP_FAILED) return -2;

    int32_t d0 = -512;
    uint8_t *th_ins = tpage;
    th_ins[0] = 0x48; th_ins[1] = 0x81; th_ins[2] = 0xc7;
    memcpy(th_ins + 3, &d0, 4);
    th_ins[7] = 0xeb; th_ins[8] = (uint8_t)(32 - 9);
    uint8_t *stub_ins = tpage + 32;
    stub_ins[0] = 0xff; stub_ins[1] = 0x25;
    memset(stub_ins + 2, 0, 4);
    uintptr_t fn_ins = (uintptr_t)&cbi_test_ins_upd;
    memcpy(stub_ins + 6, &fn_ins, 8);

    uint8_t *th_oth = tpage + 64;
    th_oth[0] = 0x48; th_oth[1] = 0x81; th_oth[2] = 0xc7;
    memcpy(th_oth + 3, &d0, 4);
    th_oth[7] = 0xeb; th_oth[8] = (uint8_t)(96 - (64 + 9));
    uint8_t *stub_oth = tpage + 96;
    stub_oth[0] = 0xff; stub_oth[1] = 0x25;
    memset(stub_oth + 2, 0, 4);
    uintptr_t fn_oth = (uintptr_t)&cbi_test_other_upd;
    memcpy(stub_oth + 6, &fn_oth, 8);

    __builtin___clear_cache((char *)tpage, (char *)(tpage + 128));
    if (mprotect(tpage, 4096, PROT_READ | PROT_EXEC) != 0) {
        munmap(tpage, 4096);
        return -3;
    }

    uintptr_t vt_ins[4] = { 0, (uintptr_t)th_ins, 0, 0 };
    uintptr_t vt_oth[4] = { 0, (uintptr_t)th_oth, 0, 0 };

    uint8_t *objs = (uint8_t *)calloc((size_t)(n_items > 0 ? n_items : 1), 576);
    uint8_t *nets = (uint8_t *)calloc(4, 192);
    void **vec = (void **)calloc((size_t)(n_items > 0 ? n_items : 1), sizeof(void *));
    uint8_t *mt_buf = (uint8_t *)calloc((size_t)n_workers, 128);
    if (!objs || !nets || !vec || !mt_buf) {
        free(objs); free(nets); free(vec); free(mt_buf);
        munmap(tpage, 4096);
        return -4;
    }
    for (int n = 0; n < 4; n++) {
        uint8_t *net = nets + n * 192;
        net[0x28] = 1U;
        uint8_t *sigs = net + 112;
        for (int j = 0; j < 4; j++) {
            uint32_t k = (uint32_t)(j + 1) << 8;
            int32_t v = 10 + j;
            memcpy(sigs + j * 8, &k, 4);
            memcpy(sigs + j * 8 + 4, &v, 4);
        }
        uint8_t *e = sigs + 32;
        memcpy(net + 0x10, &sigs, 8);
        memcpy(net + 0x18, &e, 8);
    }

    for (int i = 0; i < n_items; i++) {
        uint8_t *b = objs + (size_t)i * 576;
        uint8_t *net = nets + (i % 4) * 192;
        if (i % 5 == 4) {
            // Sibling GOOCB with same -512 delta, MUST NOT be treated as is_ins.
            uintptr_t vt = (uintptr_t)vt_oth;
            memcpy(b + 512, &vt, 8);
            vec[i] = b + 512;
            continue;
        }
        uintptr_t vt = (uintptr_t)vt_ins;
        memcpy(b + 512, &vt, 8);
        b[0x11] = 1U;
        b[0x1b8] = 1U;
        uint32_t sig = 2U;
        memcpy(b + 0x1bc, &sig, 4);
        int32_t rhs = 5;
        memcpy(b + 0x1cc, &rhs, 4);
        if (i % 5 == 0 || i % 5 == 1) {
            // v1 eligible: red-only, cmp=0 (GT), 11 > 5 -> c=1 -> state=2
            b[0x29] = 1U;
            uintptr_t dummy = (uintptr_t)(b + 16);
            memcpy(b + 0xa0, &dummy, 8);
            memcpy(b + 0xb8, &net, 8);
            b[0x1c4] = 0U;
            b[0x1d8] = 0U;
            b[0x1d9] = 1U;
            b[0x1f9] = 2U;
        } else if (i % 5 == 2) {
            // ext-only eligible: green-only, cmp=2 (EQ), rhs=11, 11==11 -> c=1 -> state=2
            b[0x2a] = 1U;
            uintptr_t dummy = (uintptr_t)(b + 16);
            memcpy(b + 0x128, &dummy, 8);
            memcpy(b + 0x140, &net, 8);
            b[0x1c4] = 2U;
            rhs = 11;
            memcpy(b + 0x1cc, &rhs, 4);
            b[0x1d8] = 1U;
            b[0x1d9] = 0U;
            b[0x1f9] = 2U;
        } else {
            // rejected (hand read)
            b[0x29] = 1U;
            uintptr_t dummy = (uintptr_t)(b + 16);
            memcpy(b + 0xa0, &dummy, 8);
            memcpy(b + 0xb8, &net, 8);
            b[0x20e] = 1U;
            b[0x1f9] = 2U;
        }
        vec[i] = b + 512;
    }

    struct {
        void   **begin;
        void   **end;
        uint64_t map_tick;
        uint8_t *mt_out;
        size_t   atomic_idx;
    } cbm;
    cbm.begin = vec;
    cbm.end = vec + n_items;
    cbm.map_tick = 100ULL;
    cbm.mt_out = mt_buf;
    cbm.atomic_idx = 0;

    FaCbmInfo saved_cbm = fa_cbm;
    int s_opt = cfg_cb_opt, s_ins = cfg_cb_ins, s_batch = cfg_cb_batch;
    int s_d1 = cfg_cb_d1, s_d2 = cfg_cb_d2, s_d3 = cfg_cb_d3;
    memset(cb_ins_wstats, 0, sizeof(cb_ins_wstats));
    g_cbi_native_calls = 0;

    memset(&fa_cbm, 0, sizeof(fa_cbm));
    fa_cbm.begin_off = (uint32_t)offsetof(typeof(cbm), begin);
    fa_cbm.end_off = (uint32_t)offsetof(typeof(cbm), end);
    fa_cbm.tick_off = (uint32_t)offsetof(typeof(cbm), map_tick);
    fa_cbm.mt_out_off = (uint32_t)offsetof(typeof(cbm), mt_out);
    fa_cbm.mt_stride = 128;
    fa_cbm.atomic_off = (uint32_t)offsetof(typeof(cbm), atomic_idx);
    fa_cbm.vt_idx = 1;
    fa_cbm.finish_addr = (uintptr_t)&cbi_test_finish;
    fa_cbm.goocb_delta = -512;
    fa_cbm.goocb_red_off = 0xb8;
    fa_cbm.goocb_grn_off = 0x140;
    fa_cbm.goocb_state_off = 0x1d8;
    fa_cbm.goocb_valid = 1;
    fa_cbm.valid = 1;
    fa_cbm.ins_vtable = (uintptr_t)vt_ins;
    fa_cbm.ins_upd_addr = (uintptr_t)stub_ins;
    fa_cbm.ins_delta = -512;
    memcpy(fa_cbm.ins_cmp_op, g_cbi_cmp_op, sizeof(g_cbi_cmp_op));
    fa_cbm.ins_valid = 1;

    cfg_cb_opt = cb_mode;
    cfg_cb_ins = ins_mode;
    cfg_cb_batch = 64;
    cfg_cb_d1 = 16; cfg_cb_d2 = 10; cfg_cb_d3 = 4;

    cb_worker_fn update = cb_select_update();
    if (n_workers == 1) {
        memset(cb_vt_cache, 0, sizeof(cb_vt_cache));
        update(&cbm, 0);
    } else {
        pthread_t th[4];
        CbRunArg args[4];
        for (int w = 0; w < n_workers; w++) {
            args[w].cbm = &cbm;
            args[w].widx = (uint32_t)w;
            args[w].update = update;
            pthread_create(&th[w], NULL, cb_run_worker, &args[w]);
        }
        for (int w = 0; w < n_workers; w++) pthread_join(th[w], NULL);
    }

    int errs = 0;
    uint64_t checked = 0, mm = 0;
    for (int w = 0; w < 64; w++) {
        checked += cb_ins_wstats[w].shadow_checked;
        mm += cb_ins_wstats[w].shadow_mismatch;
    }
    for (int i = 0; i < n_items; i++) {
        uint8_t *b = objs + (size_t)i * 576;
        if (i % 5 == 0 || i % 5 == 1) {
            if (b[0x1d8] != 1U || b[0x1d9] != 0U || b[0x1f9] != 2U) errs++;
        } else if (i % 5 == 2) {
            if (b[0x1d8] != 1U || b[0x1d9] != 0U || b[0x1f9] != 2U) errs++;
        }
    }
    if (out_native) *out_native = g_cbi_native_calls;
    if (out_errs) *out_errs = errs;
    if (out_checked) *out_checked = checked;
    if (out_mismatches) *out_mismatches = mm;

    fa_cbm = saved_cbm;
    cfg_cb_opt = s_opt; cfg_cb_ins = s_ins; cfg_cb_batch = s_batch;
    cfg_cb_d1 = s_d1; cfg_cb_d2 = s_d2; cfg_cb_d3 = s_d3;
    free(objs); free(nets); free(vec); free(mt_buf);
    munmap(tpage, 4096);
    return 0;
}
