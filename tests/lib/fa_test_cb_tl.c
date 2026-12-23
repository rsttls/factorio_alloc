// Test hooks for CB (fa_cb.c) and TL (fa_tl.c) detours, thunks, and MT stress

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
    for (int i = 0; i < 8; i++) {
        args[i].targets = targets;
        args[i].n_targets = 2;
        args[i].iters = 4000;
        args[i].errs = 0;
        pthread_create(&th[i], NULL, cb_coll_worker, &args[i]);
    }
    int total_errs = 0;
    for (int i = 0; i < 8; i++) {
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
        for (int w = 0; w < n_workers; w++) {
            args[w].update = update;
            args[w].cbm = &cbm;
            args[w].widx = (uint32_t)w;
            pthread_create(&th[w], NULL, cb_run_worker, &args[w]);
        }
        for (int w = 0; w < n_workers; w++) pthread_join(th[w], NULL);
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

// Synthetic multi worker TL detour harness with pool calibration and corrupt child test

typedef struct {
    uint64_t magic;
    uint32_t id;
    uint32_t visited;
    void    *neighbor;
    void    *other;
    uint8_t  pad0[32];
    void    *next;    // offset 64
    void    *prev;    // offset 72
    uint8_t  pad1[48];
    void    *child;   // offset 128
    uint8_t  pad2[120];
} TestTlPoolObj;

typedef struct {
    uint64_t pad0;
    void    *ctx;      // offset 8
    uint32_t grp_id;   // offset 16
    uint32_t pad1;
    void    *iter;     // offset 24
    void    *sent_nxt; // offset 32 (sentinel)
    void    *sent_prv; // offset 40
} TestTlMtGroup;

static int      g_tl_mt_visits;
static int      g_tl_mt_finishes;
static int      g_tl_mt_errs;
static uint64_t g_tl_mt_exp_tick;

static void tl_mt_upd_cb(void *obj_ptr, uint64_t tick, uint32_t arg3) {
    (void)arg3;
    TestTlPoolObj *o = (TestTlPoolObj *)obj_ptr;
    if (o->magic != 0x710B710BULL || tick != g_tl_mt_exp_tick) {
        __atomic_add_fetch(&g_tl_mt_errs, 1, __ATOMIC_RELAXED);
        return;
    }
    __atomic_add_fetch(&o->visited, 1U, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_tl_mt_visits, 1, __ATOMIC_RELAXED);
}

static void tl_mt_fin_cb(void *mt_out, size_t gid) {
    (void)mt_out;
    (void)gid;
    __atomic_add_fetch(&g_tl_mt_finishes, 1, __ATOMIC_RELAXED);
}

typedef struct {
    tl_worker_fn update;
    void    *tlm;
    uint32_t widx;
} TlMtArg;

static void *tl_mt_worker(void *arg) {
    TlMtArg *a = (TlMtArg *)arg;
    a->update(a->tlm, a->widx);
    return NULL;
}

int fa_test_tl_detour_mt(int mode, int batch, int n_groups, int n_workers,
                         int inject_corrupt_child,
                         int *out_visits, int *out_finishes,
                         int *out_cal_state, int *out_errors) {
    ensure_init();
    if (n_groups < 1 || n_groups > 128 || n_workers < 1 || n_workers > 8) return -1;

    const int per_grp = 12;
    int total_objs = n_groups * per_grp;
    TestTlMtGroup **grps = (TestTlMtGroup **)calloc((size_t)n_groups, sizeof(TestTlMtGroup *));
    TestTlPoolObj **objs = (TestTlPoolObj **)calloc((size_t)total_objs, sizeof(TestTlPoolObj *));
    void **children = (void **)calloc((size_t)total_objs, sizeof(void *));
    uint8_t *mt_buf = (uint8_t *)calloc((size_t)n_workers, 64);
    uint64_t *fake_map = (uint64_t *)calloc(32, sizeof(uint64_t));
    if (!grps || !objs || !children || !mt_buf || !fake_map) {
        free(grps); free(objs); free(children); free(mt_buf); free(fake_map);
        return -2;
    }
    fake_map[16] = 987654321ULL; // offset 0x80

    for (int g = 0; g < n_groups; g++) {
        grps[g] = (TestTlMtGroup *)calloc(1, sizeof(TestTlMtGroup));
        grps[g]->grp_id = (uint32_t)(g + 1);
        grps[g]->ctx = (void *)(uintptr_t)0x1234;
        void *sent = &grps[g]->sent_nxt;
        for (int k = 0; k < per_grp; k++) {
            int idx = g * per_grp + k;
            objs[idx] = (TestTlPoolObj *)calloc(1, sizeof(TestTlPoolObj));
            children[idx] = calloc(1, 128);
            objs[idx]->magic = 0x710B710BULL;
            objs[idx]->id = (uint32_t)idx;
            objs[idx]->child = children[idx];
            if (k % 2 == 0) objs[idx]->other = children[idx];
            if (inject_corrupt_child && (k == 5 || k == 9)) {
                // Corrupt child pointer outside pool after initial calibration group
                if (g >= 2) objs[idx]->child = (void *)(uintptr_t)0xdeadbeef0000ULL;
            }
        }
        grps[g]->sent_nxt = &objs[g * per_grp]->next;
        for (int k = 0; k < per_grp; k++) {
            int idx = g * per_grp + k;
            objs[idx]->neighbor = objs[g * per_grp + (k + 1) % per_grp];
            objs[idx]->next = (k + 1 < per_grp) ? (void *)&objs[idx + 1]->next : sent;
            objs[idx]->prev = (k > 0) ? (void *)&objs[idx - 1]->next : sent;
        }
        grps[g]->sent_prv = &objs[g * per_grp + per_grp - 1]->next;
    }

    struct {
        uint8_t *mt_beg;
        uint8_t *mt_end;
        void    *map_ptr;
        size_t   atomic_idx;
        void   **groups_beg;
        void   **groups_end;
    } tlm;
    tlm.mt_beg = mt_buf;
    tlm.mt_end = mt_buf + (size_t)n_workers * 64;
    tlm.map_ptr = fake_map;
    tlm.atomic_idx = 0;
    tlm.groups_beg = (void **)grps;
    tlm.groups_end = (void **)grps + n_groups;

    FaTlmInfo saved_tlm = fa_tlm;
    FaListPlan saved_plan = tl_plan;
    unsigned saved_attempts = tl_attempts;
    tl_attempts = 0;
    int saved_cal = tl_plan_cal_state;
    int saved_d1 = cfg_tl_d1, saved_d2 = cfg_tl_d2, saved_lines = cfg_tl_lines;
    cfg_tl_d1 = batch == 1 ? 2 : batch == 4 ? 3 : 4;
    cfg_tl_d2 = cfg_tl_d1 / 2;
    cfg_tl_lines = batch == 4 ? 3 : batch == 8 ? 4 : 2;
    int saved_child_count = cfg_tl_children;
    cfg_tl_children = batch == 1 ? 0 : batch == 4 ? 1 : 2;
    int saved_stats = cfg_stats, saved_writes = cfg_tl_prefetchw;
    cfg_tl_prefetchw = batch == 8;
    TlStats saved_totals = tl_totals;
    tl_totals = (TlStats){0};
    cfg_stats = 1;
    int saved_opt = cfg_tl_opt, saved_batch = cfg_tl_batch;

    memset(&fa_tlm, 0, sizeof(fa_tlm));
    fa_tlm.mt_begin_off     = (uint32_t)offsetof(typeof(tlm), mt_beg);
    fa_tlm.mt_end_off       = (uint32_t)offsetof(typeof(tlm), mt_end);
    fa_tlm.mt_stride        = 64;
    fa_tlm.map_ptr_off      = (uint32_t)offsetof(typeof(tlm), map_ptr);
    fa_tlm.tick_in_map_off  = 0x80;
    fa_tlm.atomic_off       = (uint32_t)offsetof(typeof(tlm), atomic_idx);
    fa_tlm.groups_begin_off = (uint32_t)offsetof(typeof(tlm), groups_beg);
    fa_tlm.groups_end_off   = (uint32_t)offsetof(typeof(tlm), groups_end);
    fa_tlm.ctx_vtable_addr  = 0x5555;
    fa_tlm.grp_ctx_off      = (uint32_t)offsetof(TestTlMtGroup, ctx);
    fa_tlm.grp_id_off       = (uint32_t)offsetof(TestTlMtGroup, grp_id);
    fa_tlm.grp_iter_off     = (uint32_t)offsetof(TestTlMtGroup, iter);
    fa_tlm.grp_sent_off     = (uint32_t)offsetof(TestTlMtGroup, sent_nxt);
    fa_tlm.node_delta       = -(int32_t)offsetof(TestTlPoolObj, next);
    fa_tlm.tl_update_addr   = (uintptr_t)&tl_mt_upd_cb;
    fa_tlm.finish_addr      = (uintptr_t)&tl_mt_fin_cb;
    fa_tlm.valid            = 1;
    fa_tlm.detour_valid     = 1;

    memset(&tl_plan, 0, sizeof(tl_plan));
    tl_plan_cal_state = 0;
    cfg_tl_opt = mode;
    cfg_tl_batch = batch;

    g_tl_mt_visits = 0;
    g_tl_mt_finishes = 0;
    g_tl_mt_errs = 0;
    g_tl_mt_exp_tick = fake_map[16];

    if (mode == 1 && batch == 1) {
        uintptr_t pool = (uintptr_t)pool_base;
        size_t bytes = (size_t)pool_high_water << PAGE_SHIFT;
        void *first = grps[0]->sent_nxt, *sent = &grps[0]->sent_nxt;
        // A whole group of same-arena neighbors must not lock in a plan.
        for (int k = 0; k < per_grp; k++) objs[k]->other = objs[k]->child = NULL;
        for (int attempt = 1; attempt <= 16; ++attempt) {
            if (tl_try_calibrate(first, sent, pool, bytes) !=
                (attempt == 16 ? TL_EXHAUSTED : TL_PENDING)) g_tl_mt_errs++;
        }
        if (tl_try_calibrate(first, sent, pool, bytes) != TL_EXHAUSTED ||
            tl_attempts != 16 || tl_plan.n_children) g_tl_mt_errs++;
        tl_plan_cal_state = TL_PENDING;
        tl_attempts = 0;
        if (tl_try_calibrate(first, sent, pool, bytes) != TL_PENDING) g_tl_mt_errs++;
        for (int k = 0; k < per_grp; k++) {
            objs[k]->child = children[k];
            if (k % 2 == 0) objs[k]->other = children[k];
        }
        if (tl_try_calibrate(first, sent, pool, bytes) != TL_READY || tl_attempts != 2)
            g_tl_mt_errs++;
        TlChildren one = tl_children(&tl_plan, 1), two = tl_children(&tl_plan, 2);
        if (one.first != offsetof(TestTlPoolObj, child) || one.second ||
            two.first != one.first || two.second != offsetof(TestTlPoolObj, other)) g_tl_mt_errs++;
        uintptr_t obj = (uintptr_t)objs[0];
        if (!tl_word_live(obj, pool, bytes) || tl_word_live(obj + 1, pool, bytes) ||
            tl_word_live(pool + bytes, pool, bytes) || tl_word_live(pool - 8, pool, bytes) ||
            tl_child_target(0, obj, pool, bytes) != obj ||
            tl_child_target(pool - 1, obj, pool, bytes) != obj ||
            tl_child_target(pool + bytes, obj, pool, bytes) != obj ||
            tl_child_target(pool + bytes - 1, obj, pool, bytes) != pool + bytes - 1)
            g_tl_mt_errs++;
        tl_plan_cal_state = TL_PENDING;
        tl_attempts = 0;
    }

    // Verify out of range worker_idx returns cleanly without running any group
    tl_worker_fn update = tl_select_update();
    int write = (mode == 1 || mode == 3) && cfg_tl_prefetchw && fa_has_prefetchw();
    if (update != (write ? (mode == 3 ? fa_tlm_update_one_write_stats : fa_tlm_update_write) :
                   mode == 1 ? fa_tlm_update_t0 :
                   mode == 2 ? fa_tlm_update_nta :
                   mode == 3 ? fa_tlm_update_one_ahead_stats : fa_tlm_update_batch_stats)) g_tl_mt_errs++;
    update(&tlm, (uint32_t)n_workers);
    if (g_tl_mt_visits != 0 || g_tl_mt_finishes != 0) g_tl_mt_errs++;

    if (n_workers == 1) {
        update(&tlm, 0);
    } else {
        pthread_t th[8];
        TlMtArg args[8];
        for (int w = 0; w < n_workers; w++) {
            args[w].update = update;
            args[w].tlm = &tlm;
            args[w].widx = (uint32_t)w;
            pthread_create(&th[w], NULL, tl_mt_worker, &args[w]);
        }
        for (int w = 0; w < n_workers; w++) pthread_join(th[w], NULL);
    }

    for (int i = 0; i < total_objs; i++) {
        if (objs[i]->visited != 1U) g_tl_mt_errs++;
    }
    for (int g = 0; g < n_groups; g++) {
        if (grps[g]->ctx != (void *)(uintptr_t)0x1234 || grps[g]->iter != NULL) {
            g_tl_mt_errs++;
        }
    }

    if (tl_totals.groups != (uint64_t)n_groups || tl_totals.lines != (uint64_t)total_objs ||
        tl_totals.empty_groups || tl_totals.resyncs) g_tl_mt_errs++;
    char report[512];
    tl_format_stats(report, sizeof(report));
    if (!strstr(report, "[FA TL] groups=") || !strstr(report, "avg_len=12.000 ") ||
        !strstr(report, "decoded_off=0x40 ") || !strstr(report, "resyncs=0")) g_tl_mt_errs++;
    if (tl_claim_size(8, 100, 35) != 8 || tl_claim_size(8, 100, 36) != 4 ||
        tl_claim_size(8, 100, 83) != 4 || tl_claim_size(8, 100, 84) != 1 ||
        tl_claim_size(8, 100, 105) != 1 || tl_claim_size(2, 32, 0) != 2) g_tl_mt_errs++;
    cfg_tl_d1 = saved_d1;
    cfg_tl_d2 = saved_d2;
    cfg_tl_lines = saved_lines;
    cfg_tl_children = saved_child_count;
    cfg_tl_prefetchw = saved_writes;
    cfg_stats = saved_stats;
    tl_totals = saved_totals;
    if (out_visits)    *out_visits    = g_tl_mt_visits;
    if (out_finishes)  *out_finishes  = g_tl_mt_finishes;
    if (out_cal_state) *out_cal_state = tl_plan_cal_state;
    if (out_errors)    *out_errors    = g_tl_mt_errs;

    fa_tlm = saved_tlm;
    tl_plan = saved_plan;
    tl_attempts = saved_attempts;
    tl_plan_cal_state = saved_cal;
    cfg_tl_opt = saved_opt;
    cfg_tl_batch = saved_batch;

    for (int i = 0; i < total_objs; i++) { free(children[i]); free(objs[i]); }
    for (int g = 0; g < n_groups; g++) free(grps[g]);
    free(grps); free(objs); free(children); free(mt_buf); free(fake_map);
    return 0;
}
