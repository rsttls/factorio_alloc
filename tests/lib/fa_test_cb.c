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

// Exercise both manager ABIs on a private, non-executable ELF image.
int fa_test_cb_layout(const uint8_t *code, size_t len, uintptr_t finish, int claim) {
    FaCbmInfo info = {0};
    if (!claim && fa_decode_cbm_code(code, len, (uintptr_t)code, finish, &info)) return 1;
    return fa_decode_gcc_cbm(code, len, (uintptr_t)code, finish, claim, &info);
}

static void cb_claim_finish(void *output, size_t start) {
    size_t *counts = output;
    counts[0]++;
    counts[1] = start;
}

static void cb_claim_visit(void *behavior, uint64_t tick, void *output) {
    (void)behavior;
    size_t *counts = output;
    if (tick == 0x123456789ULL) counts[2]++;
}

int fa_test_cb_claim(void) {
    struct {
        void **begin, **end;
        uint64_t tick;
        size_t next, worker;
        void *out;
    } manager;
    size_t outputs[3][7] = {0};
    cb_update_fn vt[] = {cb_claim_visit};
    cb_update_fn *behavior = vt;
    void *list[70];
    for (size_t i = 0; i < 70; ++i) list[i] = &behavior;
    manager = (typeof(manager)){list, list + 70, 0x123456789ULL, 0, 1, outputs};

    FaCbmInfo saved = fa_cbm;
    int opt = cfg_cb_opt, batch = cfg_cb_batch;
    cfg_cb_opt = 3;
    cfg_cb_batch = 64;
    fa_cbm = (FaCbmInfo){
        .begin_off = offsetof(typeof(manager), begin), .end_off = offsetof(typeof(manager), end),
        .tick_off = offsetof(typeof(manager), tick), .mt_out_off = offsetof(typeof(manager), out),
        .atomic_off = offsetof(typeof(manager), next), .worker_off = offsetof(typeof(manager), worker),
        .mt_stride = sizeof(outputs[0]), .finish_addr = (uintptr_t)cb_claim_finish, .gcc_batches = 1
    };
    cb_claim_worker(&manager);
    cb_claim_worker(&manager);
    fa_cbm = saved;
    cfg_cb_opt = opt;
    cfg_cb_batch = batch;
    return manager.worker == 3 && manager.next == 192 && !outputs[0][0] &&
           outputs[1][0] == 2 && outputs[1][1] == 64 && outputs[1][2] == 70 &&
           outputs[2][0] == 1 && outputs[2][1] == 128 && !outputs[2][2];
}
