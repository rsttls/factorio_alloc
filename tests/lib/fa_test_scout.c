// Test hooks for FA_SCOUT walkers, pacing, EMA, dual scout threads, surface hints, and live fork

typedef struct {
    void    *next;
    void    *prev;
    uint8_t  pad0[112];
    void    *child; // offset 128
    uint8_t  pad1[120];
} ScoutTestEnt;

typedef struct {
    void    *head;
    void    *tail;
    uint8_t  pad[16];
    uint32_t count; // offset 0x20
    uint32_t pad2;  // total 0x28
} ScoutTestEolEntry;

static void scout_test_free_maps(void) {
    if (scout_ht && scout_ht_sets > 0) {
        munmap(scout_ht, (size_t)scout_ht_sets * 2ULL * sizeof(ScoutHtEntry));
    }
    scout_ht = NULL;
    scout_ht_sets = 0;
    scout_ht_mask = 0;
    if (scout_ring) {
        munmap(scout_ring, (size_t)SCOUT_RING_SIZE * sizeof(ScoutRingItem));
        scout_ring = NULL;
    }
}

static int scout_test_fb(ScoutTestEolEntry *arr, void **iter, uint64_t *ep,
                         FaListPlan *plan, ScoutTestEnt *last) {
    ScoutFb saved = scout_fb, fb = {0};
    int saved_policy = cfg_fb_budget, saved_pipe = cfg_scout_pipe;
    int saved_mode = cfg_scout, saved_threads = cfg_scout_threads;
    int errs = 0;
    uint32_t penalty[33] = {0};
    penalty[8] = 300; // an isolated outlier is not a knee
    scout_fb_classify(&fb, penalty, 240);
    if (fb.burst) errs++;
    for (unsigned i = 13; i <= 32; ++i) penalty[i] = 150;
    scout_fb_classify(&fb, penalty, 240);
    if (fb.knee != 12 || fb.burst != 3 || fb.groups != 2) errs++;
    if (scout_fb_reserve(&fb, 1000) != 3 || scout_fb_reserve(&fb, 1010) != 3 ||
        scout_fb_reserve(&fb, 1239) != 0 || scout_fb_reserve(&fb, 1240) != 3 ||
        scout_fb_reserve(&fb, 1249) != 0 || scout_fb_reserve(&fb, 1250) != 3 ||
        fb.throttled != 2) errs++;
    memset(&fb, 0, sizeof(fb));
    for (unsigned i = 9; i <= 12; ++i) penalty[i] = 150;
    penalty[8] = 0;
    scout_fb_classify(&fb, penalty, 240);
    if (fb.burst != 2 || fb.groups != 1) errs++;

    cfg_fb_budget = 2;
    cfg_scout_threads = 2;
    cfg_scout_pipe = 0;
    if (scout_fb_mode()) errs++;
    cfg_scout_threads = 1;
    cfg_scout = 3;
    if (scout_fb_mode()) errs++;
    cfg_scout = 1;
    cfg_scout_pipe = 1;
    if (scout_fb_mode()) errs++;
    cfg_scout_pipe = 0;

    // Both walks include an invalid child, so compare actual sequence
    // offsets with each other, not the pipelined nominal weight.
    uint32_t before = 0, after = 0;
    cfg_fb_budget = 0;
    scout_fb_start();
    scout_shared.epoch = ++*ep;
    scout_walk_eol(arr, iter, *ep);
    if (!scout_ht_lookup((uintptr_t)last, (uint32_t)*ep, &before)) errs++;
    cfg_fb_budget = 2;
    scout_fb_start();
    scout_shared.epoch = ++*ep;
    scout_walk_eol(arr, iter, *ep);
    if (!scout_ht_lookup((uintptr_t)last, (uint32_t)*ep, &after) || after != before ||
        !scout_fb.issued || scout_fb.issued > 60U * 3U || scout_fb.nominal != 60U * 5U - 2U) errs++;

    uint64_t sink = 0;
    uintptr_t base = (uintptr_t)pool_base;
    size_t hw = (size_t)pool_high_water << PAGE_SHIFT;
    for (uint32_t n = 0; n <= 3; n++) {
        uint32_t left = n;
        if (scout_prefetch_plan(plan, last, 1, 1, base, hw, &sink, &left) != 5 || left) errs++;
        left = n;
        if (scout_prefetch_plan(NULL, last, 2, 0, base, hw, &sink, &left) < 4 || left) errs++;
    }
    cfg_fb_budget = 1;
    scout_fb_start(); // Hardware dependent. Check bounds only.
    if (scout_fb.burst && (scout_fb.burst > 3 || !scout_fb.groups ||
        scout_fb.groups * scout_fb.burst + 4 >= scout_fb.knee)) errs++;
    scout_fb = saved;
    cfg_fb_budget = saved_policy;
    cfg_scout_pipe = saved_pipe;
    cfg_scout = saved_mode;
    cfg_scout_threads = saved_threads;
    return errs;
}

static int scout_test_keep(ScoutTestEolEntry *arr, void **iter, uint64_t *ep,
                           ScoutTestEnt **ents, void **kids) {
    ScoutKeep saved = scout_keep;
    int saved_keep = cfg_keepalive, saved_fb = cfg_fb_budget, saved_pipe = cfg_scout_pipe;
    int saved_mode = cfg_scout;
    int errs = 0;
    memset(&scout_keep, 0, sizeof(scout_keep));
    cfg_scout = 1;
    cfg_fb_budget = 0;
    cfg_scout_pipe = 0;
    // Two targets on the same field of a 20-element list. Only the one
    // with eight references should qualify. Other lists have unique children.
    for (int i = 0; i < 15; ++i) ents[i]->child = kids[i < 8 ? 0 : 1];
    FaListPlan blank = {0};
    uint32_t seq[2] = {0};
    for (int r = 0; r < 2; ++r) {
        cfg_keepalive = r;
        scout_eol_plan_put(1, &blank);
        scout_shared.epoch = ++*ep;
        scout_walk_eol(arr, iter, *ep);
        if (!scout_ht_lookup((uintptr_t)ents[19], (uint32_t)*ep, &seq[r])) errs++;
        if (scout_keep.count != (uint32_t)r || scout_keep.hints != (unsigned)r) errs++;
    }
    if (seq[0] != seq[1] || scout_keep.lines[0] != ((uintptr_t)kids[0] & ~(uintptr_t)63)) errs++;
    for (int i = 0; i < 15; ++i) ents[i]->child = kids[i];

    // Aliases share a line. Limit work per burst and rotate over the tail.
    scout_keep_add(scout_keep.lines[0] + 8);
    if (scout_keep.count != 1) errs++;
    for (unsigned i = 1; i < 20; ++i) scout_keep_add((uintptr_t)kids[i]);
    uintptr_t base = (uintptr_t)pool_base;
    size_t hw = (size_t)pool_high_water << PAGE_SHIFT;
    scout_keep_refresh(base, hw);
    if (scout_keep.hints != 1 + SCOUT_KEEP_BURST || scout_keep.cursor != SCOUT_KEEP_BURST) errs++;
    scout_keep_refresh(base, 0);
    if (scout_keep.skipped != SCOUT_KEEP_BURST ||
        scout_keep.cursor != (2 * SCOUT_KEEP_BURST) % 20) errs++;
    cfg_fb_budget = 2;
    if (scout_keep_enabled()) errs++;
    cfg_fb_budget = 0;
    cfg_scout_pipe = 1;
    if (scout_keep_enabled()) errs++;
    cfg_scout_pipe = 0;
    cfg_scout = 3;
    if (scout_keep_enabled()) errs++;
    cfg_keepalive = saved_keep;
    cfg_scout = saved_mode;
    cfg_fb_budget = saved_fb;
    cfg_scout_pipe = saved_pipe;
    scout_keep = saved;
    return errs;
}

int fa_test_scout_walk_eol_full(void) {
    ensure_init();
    FaEolInfo s_eol = fa_eol;
    int s_scout = cfg_scout, s_ch = cfg_scout_children;
    ScoutHtEntry *s_ht = scout_ht;
    uint32_t s_sets = scout_ht_sets, s_mask = scout_ht_mask;
    uint32_t s_lhi = scout_lead_lines, s_llo = scout_lead_low;
    ScoutShared s_sh = scout_shared;

    const uint32_t tsets = 2048U;
    size_t ht_bytes = (size_t)tsets * 2ULL * sizeof(ScoutHtEntry);
    ScoutHtEntry *ht = (ScoutHtEntry *)mmap(NULL, ht_bytes, PROT_READ | PROT_WRITE,
                                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ht == MAP_FAILED) return -1;

    ScoutTestEolEntry arr[3];
    memset(arr, 0, sizeof(arr));
    const int N = 20;
    ScoutTestEnt *ents[3][20];
    void *kids[3][20];
    for (int k = 0; k < 3; k++) {
        for (int i = 0; i < N; i++) {
            ents[k][i] = (ScoutTestEnt *)calloc(1, sizeof(ScoutTestEnt));
            kids[k][i] = calloc(1, 128);
            ents[k][i]->child = kids[k][i];
        }
        arr[k].head = ents[k][0];
        arr[k].tail = ents[k][N - 1];
        arr[k].count = (uint32_t)N;
        for (int i = 0; i < N; i++) {
            ents[k][i]->next = (i + 1 < N) ? (void *)ents[k][i + 1] : (void *)&arr[k];
            ents[k][i]->prev = (i > 0) ? (void *)ents[k][i - 1] : (void *)&arr[k];
        }
    }
    // Corrupt one child pointer to verify safe skipping across all modes
    ents[0][3]->child = (void *)(uintptr_t)0xdeadbeef0000ULL;

    memset(&fa_eol, 0, sizeof(fa_eol));
    fa_eol.list_count = 3;
    fa_eol.entry_stride = sizeof(ScoutTestEolEntry);
    fa_eol.count_off = offsetof(ScoutTestEolEntry, count);
    fa_eol.valid = 1;

    scout_ht = ht;
    scout_ht_sets = tsets;
    scout_ht_mask = tsets - 1U;
    scout_lead_lines = 4096U;
    scout_lead_low = 3072U;
    cfg_scout_children = 1;

    for (int k = 0; k < 3; k++) {
        memset(&scout_plans_buf[0][k], 0, sizeof(FaListPlan));
        memset(&scout_plans_buf[1][k], 0, sizeof(FaListPlan));
        scout_plans_idx[k] = 0;
        scout_plans_runs[k] = 0;
    }

    int errs = 0;
    uint64_t ep = 100;
    void *iter = ents[0][0];

    // Run across modes 1, 2, 3 and iterate 18 times to trigger state 0 to 1 to 2
    for (int r = 0; r < 18; r++) {
        cfg_scout = (r % 3) + 1;
        scout_shared.state = 2;
        scout_shared.epoch = ++ep;
        scout_shared.ring_ep16 = 0;
        unsigned long long before = __atomic_load_n(&scout_stat_ents, __ATOMIC_RELAXED);
        scout_walk_eol(arr, &iter, ep);
        unsigned long long after = __atomic_load_n(&scout_stat_ents, __ATOMIC_RELAXED);
        if (after - before < (unsigned long long)(3 * N)) errs++;
    }
    if (scout_eol_plan_get(0)->state != 2U) errs++;
    if (scout_eol_plan_get(0)->uniform != 1U || scout_eol_plan_get(0)->n_children == 0U) errs++;

    // Give each list a known five-line cost. Even a bad child pointer should
    // leave the lead unchanged. Exercise ring wrap and short final batches.
    int old_pipe = cfg_scout_pipe, old_threads = cfg_scout_threads;
    cfg_scout_threads = 1;
    errs += scout_test_keep(arr, &iter, &ep, ents[1], kids[1]);
    cfg_scout_pipe = 1;
    cfg_scout = 1;
    FaListPlan plan = { .state = 2, .uniform = 1, .body_bytes = sizeof(ScoutTestEnt),
                        .n_children = 1, .ch = {{ .off = offsetof(ScoutTestEnt, child), .lines = 2 }} };
    for (int k = 0; k < 3; k++) scout_eol_plan_put(k, &plan);
    if (scout_pipe_mode() != 1) errs++;
    scout_shared.epoch = ++ep;
    scout_walk_eol(arr, &iter, ep);
    uint32_t seq = 0;
    if (!scout_ht_lookup((uintptr_t)ents[2][N - 1], (uint32_t)ep, &seq) ||
        seq != (3U * N - 1U) * 5U) errs++;

    ScoutPipe q = { .rd = SCOUT_PIPE_DEPTH - 1U, .wr = SCOUT_PIPE_DEPTH + 1U };
    q.objects[SCOUT_PIPE_DEPTH - 1U] = (const uint8_t *)ents[0][3];
    q.objects[0] = (const uint8_t *)ents[0][4];
    uint64_t sink = 0;
    uintptr_t base = (uintptr_t)pool_base;
    size_t hw = (size_t)pool_high_water << PAGE_SHIFT;
    if (scout_pipe_pop(&q, &plan, 0, 1, base, hw, &sink) != 0U ||
        scout_pipe_pop(&q, &plan, 0, 1, base, hw, &sink) != 2U || q.rd != q.wr) errs++;
    // Sparse hints must have identical pacing, including the invalid child.
    cfg_scout_pipe = 2;
    cfg_scout = 2;
    scout_shared.epoch = ++ep;
    scout_walk_eol(arr, &iter, ep);
    uint32_t sparse_seq = 0;
    if (scout_pipe_mode() != 2 ||
        !scout_ht_lookup((uintptr_t)ents[2][N - 1], (uint32_t)ep, &sparse_seq) ||
        sparse_seq != seq) errs++;
    errs += scout_test_fb(arr, &iter, &ep, &plan, ents[2][N - 1]);

    // Deliberately offset the object by 16 bytes. Fields at 48 and 64
    // share a physical line, and the node's line is already in cache.
    uint8_t *raw = (uint8_t *)calloc(1, 512);
    if (!raw) {
        errs++;
    } else {
        uint8_t *obj = (uint8_t *)(((uintptr_t)raw + 63U) & ~(uintptr_t)63U) + 16U;
        void *kid = obj + 240;
        void *alias = obj + 248;
        void *bad = (void *)(uintptr_t)1;
        FaListPlan sp = { .node_off = 128, .body_bytes = 224, .uniform = 1, .n_children = 6,
                          .ch = {{ .off = 8, .lines = 3, .has_sub = 1, .sub_lines = 2 },
                                 { .off = 48 }, { .off = 64 }, { .off = 136 },
                                 { .off = 184 }, { .off = 224 }} };
        memcpy(obj + 8, &kid, sizeof(kid));
        memcpy(obj + 48, &bad, sizeof(bad));
        memcpy(obj + 64, &alias, sizeof(alias));
        memcpy(obj + 136, &kids[0][4], sizeof(void *));
        memcpy(obj + 224, &kids[0][5], sizeof(void *));
        hw = (size_t)pool_high_water << PAGE_SHIFT;
        if (scout_sparse_body(&sp, obj, 2, base, hw, &sink) != 3U) errs++;
        if (scout_sparse_children(&sp, obj, 2, base, hw, &sink) != 2U) errs++;
        if (scout_sparse_children(&sp, obj, 2, base, (uintptr_t)obj - base + 223U, &sink)) errs++;
        free(raw);
    }
    cfg_scout_threads = 2;
    if (scout_pipe_mode()) errs++;
    cfg_scout_threads = 1;
    cfg_scout_children = 0;
    if (scout_pipe_mode()) errs++;
    cfg_scout_children = 1;
    cfg_scout = 3;
    if (scout_pipe_mode()) errs++;
    cfg_scout_threads = old_threads;
    cfg_scout_pipe = old_pipe;

    // Sentinel jump iter pointing at list 2 sentinel skips list 1
    iter = &arr[2];
    cfg_scout = 3;
    scout_shared.state = 2;
    scout_shared.epoch = ++ep;
    scout_walk_eol(arr, &iter, ep);

    // Cycle detection ents[0][5] points back to ents[0][2]
    void *saved_nxt = ents[0][5]->next;
    ents[0][5]->next = ents[0][2];
    iter = ents[0][0];
    scout_shared.state = 2;
    scout_shared.epoch = ++ep;
    unsigned long long b_cyc = __atomic_load_n(&scout_stat_ents, __ATOMIC_RELAXED);
    scout_walk_eol(arr, &iter, ep);
    unsigned long long a_cyc = __atomic_load_n(&scout_stat_ents, __ATOMIC_RELAXED);
    // List 0 stops after 6 nodes instead of infinite loop + lists 1 and 2 (40 nodes)
    if ((a_cyc - b_cyc) != (unsigned long long)(6 + 2 * N)) errs++;
    ents[0][5]->next = saved_nxt;

    for (int k = 0; k < 3; k++) {
        for (int i = 0; i < N; i++) {
            free(kids[k][i]);
            free(ents[k][i]);
        }
    }
    munmap(ht, ht_bytes);

    fa_eol = s_eol;
    cfg_scout = s_scout;
    cfg_scout_children = s_ch;
    scout_ht = s_ht;
    scout_ht_sets = s_sets;
    scout_ht_mask = s_mask;
    scout_lead_lines = s_lhi;
    scout_lead_low = s_llo;
    scout_shared = s_sh;

    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}

int fa_test_scout_pacing_and_ema(void) {
    ensure_init();
    int errs = 0;

    // 1. scout_mgr_update_ema clamping and smoothing
    uint64_t ema = 0;
    scout_mgr_update_ema(&ema, 4999ULL);
    if (ema != 0ULL) errs++;
    scout_mgr_update_ema(&ema, 500000001ULL);
    if (ema != 0ULL) errs++;
    scout_mgr_update_ema(&ema, 100000ULL);
    if (ema != 100000ULL) errs++;
    scout_mgr_update_ema(&ema, 200000ULL);
    if (ema != 125000ULL) errs++;

    // 2. scout_pace_time guards and negative TSC skew
    ScoutShared sh;
    memset(&sh, 0, sizeof(sh));
    sh.state = 2;
    sh.epoch = 42;
    // Work published before the monitor was armed and shutdown must both
    // bypass the hardware wait. An unchanged epoch must time out for futex.
    int saved_wait = cfg_scout_wait;
    for (int enabled = 0; enabled <= 1; ++enabled) {
        cfg_scout_wait = enabled;
        ScoutIdle idle = { .mode = scout_idle_mode() };
        if (!enabled && idle.mode != SCOUT_PAUSE) errs++;
        if (!scout_grace_wait(&sh, 41, 100000, &idle)) errs++;
        sh.shutdown = 1;
        if (!scout_grace_wait(&sh, 42, 100000, &idle) || idle.waits) errs++;
        sh.shutdown = 0;
        for (int attempt = 0; attempt < 3 && !idle.waits; ++attempt)
            if (scout_grace_wait(&sh, 42, 100000, &idle)) errs++;
        if ((idle.mode != SCOUT_PAUSE) != (idle.waits != 0)) errs++;
    }
    cfg_scout_wait = saved_wait;
    unsigned long long waits = 0;
    scout_pace_time(0, 0, 1000, 500, 100, 50, &sh, 42, &waits);
    if (waits != 0) errs++;
    scout_pace_time(0, 100000, 0, 500, 100, 50, &sh, 42, &waits);
    if (waits != 0) errs++;
    scout_pace_time(0, 100000, 1000, 50, 100, 50, &sh, 42, &waits);
    if (waits != 0) errs++;

    // Negative TSC skew (start_tsc in the future) with epoch mismatch exits immediately
    uint64_t future = __builtin_ia32_rdtsc() + 10000000000ULL;
    scout_pace_time(future, 100000, 1000, 500, 100, 50, &sh, 99, &waits);
    if (waits != 0) errs++;

    // Short real wait (last_dur = 100000 cycles ~30 us) increments waits and returns
    uint64_t now = __builtin_ia32_rdtsc();
    scout_pace_time(now, 100000ULL, 1000, 500, 100, 50, &sh, 42, &waits);
    if (waits == 0) errs++;

    // 3. scout_surface_hint 70 surfaces (> SCOUT_MAX_SURFACES = 64)
    ScoutSurfaceHint saved_surf[SCOUT_MAX_SURFACES];
    uint32_t saved_ev = scout_surface_evict;
    memcpy(saved_surf, scout_surfaces, sizeof(saved_surf));
    memset(scout_surfaces, 0, sizeof(scout_surfaces));
    scout_surface_evict = 0;
    for (uintptr_t i = 1; i <= 70; i++) {
        ScoutSurfaceHint *h = scout_surface_hint((void *)(i * 0x1000ULL));
        if (!h || h->arr != (void *)(i * 0x1000ULL)) errs++;
        h->is_tiny = (uint8_t)(i & 1U);
    }
    if (scout_surface_evict != 6U) errs++;
    // Surface 70 must still be cached with its is_tiny value
    ScoutSurfaceHint *h70 = scout_surface_hint((void *)(70ULL * 0x1000ULL));
    if (!h70 || h70->is_tiny != 0U) errs++;
    memcpy(scout_surfaces, saved_surf, sizeof(saved_surf));
    scout_surface_evict = saved_ev;

    // 4. ENM Mode 1 with esg_mem_stride > 0 + early abort preserving last_lines
    FaEnmInfo s_enm = fa_enm;
    FaFfmInfo s_ffm = fa_ffm;
    ScoutShared s_sh = scout_shared;
    int s_scout = cfg_scout, s_ch = cfg_scout_children;
    uint32_t s_ell = scout_enm_last_lines, s_fll = scout_ffm_last_lines;
    uint64_t s_elt = scout_enm_last_tsc, s_flt = scout_ffm_last_tsc;

    uint8_t *esg = (uint8_t *)calloc(1, 256);
    uint8_t *mbuf = (uint8_t *)calloc(1, 48 * 4);
    *(uint8_t **)(esg + 0x28) = mbuf;
    *(uint8_t **)(esg + 0x30) = mbuf + 48 * 4;
    void **evec = (void **)calloc(2, sizeof(void *));
    evec[0] = esg;
    uint8_t *sub = (uint8_t *)calloc(1, 128);
    uint8_t *net = (uint8_t *)calloc(1, 128);
    uint8_t *enm = (uint8_t *)calloc(1, 128);
    *(void **)(sub + 0x20) = evec;
    *(void **)(sub + 0x28) = evec + 1;
    *(void **)(sub + 0x00) = net + 0x10;
    *(void **)(net + 0x10) = sub;
    *(void **)(net + 0x00) = enm;
    *(void **)(enm + 0x00) = net;

    memset(&fa_enm, 0, sizeof(fa_enm));
    fa_enm.valid = 1;
    fa_enm.mode = 1;
    fa_enm.net_list_off = 0x00;
    fa_enm.sub_list_off = 0x10;
    fa_enm.esg_begin_off = 0x20;
    fa_enm.esg_end_off = 0x28;
    fa_enm.esg_mem_begin_off = 0x28;
    fa_enm.esg_mem_end_off = 0x30;
    fa_enm.esg_mem_stride = 48;

    cfg_scout = 3;
    cfg_scout_children = 0;
    scout_enm_last_tsc = 0;
    scout_enm_last_lines = 0;
    scout_shared.state = 2;
    scout_shared.epoch = 500;
    unsigned long long mo_before = __atomic_load_n(&scout_stat_mgr_objs, __ATOMIC_RELAXED);
    scout_walk_enm(enm, 0, 500);
    unsigned long long mo_after = __atomic_load_n(&scout_stat_mgr_objs, __ATOMIC_RELAXED);
    // Expect 1 ESG + 4 members = 5 objects
    if ((mo_after - mo_before) != 5ULL) errs++;
    uint32_t good_lines = __atomic_load_n(&scout_enm_last_lines, __ATOMIC_RELAXED);
    if (good_lines == 0U) errs++;

    // Early abort (state != 2) must preserve good_lines
    scout_shared.state = 0;
    scout_walk_enm(enm, 0, 500);
    if (__atomic_load_n(&scout_enm_last_lines, __ATOMIC_RELAXED) != good_lines) errs++;

    free(enm); free(net); free(sub); free(evec); free(mbuf); free(esg);

    fa_enm = s_enm;
    fa_ffm = s_ffm;
    scout_shared = s_sh;
    cfg_scout = s_scout;
    cfg_scout_children = s_ch;
    scout_enm_last_lines = s_ell;
    scout_ffm_last_lines = s_fll;
    scout_enm_last_tsc = s_elt;
    scout_ffm_last_tsc = s_flt;

    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}

int fa_test_scout_threads_and_dispatch(int thr, int cycles, int *out_s2_started) {
    ensure_init();
    if (cycles < 1) cycles = 1;
    int s_scout = cfg_scout, s_thr = cfg_scout_threads, s_ch = cfg_scout_children;
    int s_cpu = cfg_scout_cpu, s_cpu2 = cfg_scout_cpu2;
    FaEolInfo s_eol = fa_eol;
    FaFfmInfo s_ffm = fa_ffm;

    // Build small EOL and FFM targets
    ScoutTestEolEntry *arr = (ScoutTestEolEntry *)calloc(1, sizeof(ScoutTestEolEntry));
    ScoutTestEnt *ents[20];
    void *kids[20];
    for (int i = 0; i < 20; i++) {
        ents[i] = (ScoutTestEnt *)calloc(1, sizeof(ScoutTestEnt));
        kids[i] = calloc(1, 128);
        ents[i]->child = kids[i];
    }
    arr[0].head = ents[0];
    arr[0].tail = ents[19];
    arr[0].count = 200; // >= 128 so not marked tiny
    for (int i = 0; i < 20; i++) {
        ents[i]->next = (i + 1 < 20) ? (void *)ents[i + 1] : (void *)&arr[0];
        ents[i]->prev = (i > 0) ? (void *)ents[i - 1] : (void *)&arr[0];
    }

    uint8_t *fb = (uint8_t *)calloc(1, 256);
    void **fvec = (void **)calloc(2, sizeof(void *));
    fvec[0] = fb;
    uint8_t *ffm = (uint8_t *)calloc(1, 64);
    *(void **)(ffm + 0x00) = fvec;
    *(void **)(ffm + 0x08) = fvec + 1;

    memset(&fa_eol, 0, sizeof(fa_eol));
    fa_eol.list_count = 1;
    fa_eol.entry_stride = sizeof(ScoutTestEolEntry);
    fa_eol.count_off = offsetof(ScoutTestEolEntry, count);
    fa_eol.valid = 1;

    memset(&fa_ffm, 0, sizeof(fa_ffm));
    fa_ffm.valid = 1;
    fa_ffm.begin_off = 0x00;
    fa_ffm.end_off = 0x08;

    cfg_scout = 1;
    cfg_scout_threads = thr;
    cfg_scout_children = 1;
    cfg_scout_cpu = -1;
    cfg_scout_cpu2 = -1;

    int errs = 0;
    int saw_s2 = 0;
    int skipped = 0;
    int saved_wait = cfg_scout_wait;

    for (int c = 0; c < cycles; c++) {
        scout_shutdown();
        cfg_scout_wait = c & 1;
        scout_test_free_maps();
        __atomic_store_n(&scout_start_failed, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&scout_shutting_down, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&scout_topology_ok, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&scout2_topology_ok, 0, __ATOMIC_RELEASE);

        scout_ensure_started();
        if (!__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) {
            skipped = 1;
            break;
        }
        if (__atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE)) saw_s2 = 1;

        // Sleep > 400 us so scout threads finish grace spin and enter FUTEX_WAIT_PRIVATE
        struct timespec slp = { 0, 600000 };
        nanosleep(&slp, NULL);

        // Dispatch real EOL job via scout_call_enter and scout_call_exit
        void *iter = ents[0];
        ScoutSurfaceHint *sh = NULL;
        int skip = 1;
        uint64_t ep = 0;
        unsigned long long r0 = __atomic_load_n(&scout_stat_runs, __ATOMIC_RELAXED);
        scout_call_enter(arr, &iter, &sh, &skip, &ep);
        if (skip) {
            errs++;
        } else {
            // Wait up to 20 ms for scout_thread to complete the walk
            for (int w = 0; w < 200; w++) {
                if (__atomic_load_n(&scout_stat_runs, __ATOMIC_RELAXED) > r0) break;
                struct timespec wts = { 0, 100000 };
                nanosleep(&wts, NULL);
            }
            scout_call_exit(arr, sh, skip, ep);
            if (__atomic_load_n(&scout_stat_runs, __ATOMIC_RELAXED) <= r0) errs++;
        }

        // Allow scout2 to observe state 0 and exit scout2_walk_ring before next wake
        struct timespec gap_slp = { 0, 500000 };
        nanosleep(&gap_slp, NULL);

        // Dispatch FFM job (on scout2 when thr >= 2 and started, else scout0)
        unsigned long long mr0 = __atomic_load_n(&scout_stat_mgr_runs, __ATOMIC_RELAXED);
        int used_s2 = (__atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE) &&
                       __atomic_load_n(&scout2_topology_ok, __ATOMIC_ACQUIRE));
        int won = 0;
        if (used_s2) {
            scout2_wake(SCOUT2_JOB_FFM, ffm, __builtin_ia32_rdtsc(), &won);
        } else {
            won = scout_mgr_wake(SCOUT_JOB_FFM, ffm, __builtin_ia32_rdtsc()) != 0ULL;
        }
        if (won) {
            for (int w = 0; w < 200; w++) {
                if (__atomic_load_n(&scout_stat_mgr_runs, __ATOMIC_RELAXED) > mr0) break;
                struct timespec wts = { 0, 100000 };
                nanosleep(&wts, NULL);
            }
            if (used_s2) __atomic_store_n(&scout2_shared.state, 0, __ATOMIC_RELEASE);
            else         __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
            if (__atomic_load_n(&scout_stat_mgr_runs, __ATOMIC_RELAXED) <= mr0) errs++;
        } else {
            errs++;
        }

        scout_shutdown();
        scout_test_free_maps();
    }

    if (out_s2_started) *out_s2_started = saw_s2;
    cfg_scout_wait = saved_wait;

    free(ffm); free(fvec); free(fb);
    for (int i = 0; i < 20; i++) { free(kids[i]); free(ents[i]); }
    free(arr);
    fa_eol = s_eol;
    fa_ffm = s_ffm;
    cfg_scout = s_scout;
    cfg_scout_threads = s_thr;
    cfg_scout_children = s_ch;
    cfg_scout_cpu = s_cpu;
    cfg_scout_cpu2 = s_cpu2;

    if (skipped) return 1;
    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}

int fa_test_scout_start_for_fork(int *out_s1, int *out_s2) {
    ensure_init();
    scout_shutdown();
    scout_test_free_maps();
    __atomic_store_n(&scout_start_failed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shutting_down, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_topology_ok, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_topology_ok, 0, __ATOMIC_RELEASE);
    cfg_scout = 1;
    cfg_scout_threads = 2;
    cfg_scout_cpu = -1;
    cfg_scout_cpu2 = -1;
    scout_ensure_started();
    int s1 = __atomic_load_n(&scout_started, __ATOMIC_ACQUIRE);
    int s2 = __atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE);
    if (out_s1) *out_s1 = s1;
    if (out_s2) *out_s2 = s2;
    // Let threads settle into idle sleep before fork
    struct timespec slp = { 0, 500000 };
    nanosleep(&slp, NULL);
    return s1 ? 0 : 1;
}

int fa_test_scout_check_after_fork(void) {
    if (__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE) != 0) return -1;
    if (__atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE) != 0) return -2;
    if (scout_ht != NULL) return -3;
    if (scout_ring != NULL) return -4;
    if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 0) return -5;
    if (__atomic_load_n(&scout2_shared.state, __ATOMIC_ACQUIRE) != 0) return -6;
    // Verify child can cleanly restart and shut down scout after fork
    scout_ensure_started();
    struct timespec slp = { 0, 200000 };
    nanosleep(&slp, NULL);
    scout_shutdown();
    scout_test_free_maps();
    return fa_test_check_heap_after_fork();
}

int fa_test_scout_stop_after_fork(void) {
    scout_shutdown();
    scout_test_free_maps();
    return fa_test_check_heap();
}

// Verify scout2_walk_ring exits when epoch changes while state stays 2
typedef struct {
    volatile int finished;
} S2EpochProbe;

static void *s2_epoch_worker(void *arg) {
    S2EpochProbe *pr = (S2EpochProbe *)arg;
    scout2_walk_ring(1ULL);
    __atomic_store_n(&pr->finished, 1, __ATOMIC_RELEASE);
    return NULL;
}

int fa_test_scout2_epoch_exit(void) {
    ensure_init();
    ScoutRingItem *s_ring = scout_ring;
    ScoutShared s_s2 = scout2_shared;

    size_t rbytes = (size_t)SCOUT_RING_SIZE * sizeof(ScoutRingItem);
    ScoutRingItem *ring = (ScoutRingItem *)mmap(NULL, rbytes, PROT_READ | PROT_WRITE,
                                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ring == MAP_FAILED) return -1;
    scout_ring = ring;
    __atomic_store_n(&scout_ring_wr, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_ring_rd, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_shared.epoch, 1ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_shared.shutdown, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_shared.state, 2, __ATOMIC_RELEASE);

    S2EpochProbe pr = { 0 };
    pthread_t th;
    pthread_create(&th, NULL, s2_epoch_worker, &pr);

    // Give worker time to enter loop, then bump epoch while keeping state == 2
    struct timespec ts = { 0, 500000 };
    nanosleep(&ts, NULL);
    __atomic_store_n(&scout2_shared.epoch, 2ULL, __ATOMIC_RELEASE);
    for (int i = 0; i < 100 && __atomic_load_n(&pr.finished, __ATOMIC_ACQUIRE) == 0; i++) {
        struct timespec w = { 0, 100000 };
        nanosleep(&w, NULL);
    }

    int exited = (__atomic_load_n(&pr.finished, __ATOMIC_ACQUIRE) == 1);
    __atomic_store_n(&scout2_shared.state, 0, __ATOMIC_RELEASE);
    pthread_join(th, NULL);

    munmap(ring, rbytes);
    scout_ring = s_ring;
    scout2_shared = s_s2;
    return exited ? 0 : -1;
}

int fa_test_scout_hardening(void) {
    ensure_init();
    int errs = 0;

    // 1. scout_ep16 never returns 0 on 16 bit wraparound
    if (scout_ep16(0ULL) != 1U) errs++;
    if (scout_ep16(0x10000ULL) != 1U) errs++;
    if (scout_ep16(0x1234ULL) != 0x1234U) errs++;

    // 2. scout_walk_ffm rejects PROT_NONE and stack pointers without dereferencing
    FaFfmInfo s_ffm = fa_ffm;
    ScoutShared s_sh = scout_shared;
    memset(&fa_ffm, 0, sizeof(fa_ffm));
    fa_ffm.valid = 1;
    fa_ffm.begin_off = 0x00;
    fa_ffm.end_off = 0x08;
    scout_shared.state = 2;
    scout_shared.epoch = 777;

    void *prot_none = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (prot_none != MAP_FAILED) {
        scout_walk_ffm(prot_none, 0, &scout_shared, 777);
        munmap(prot_none, 4096);
    } else {
        errs++;
    }
    void *stack_ffm[2] = { NULL, NULL };
    scout_walk_ffm(stack_ffm, 0, &scout_shared, 777);

    fa_ffm = s_ffm;
    scout_shared = s_sh;

    // 3. scout_ensure_started refuses to spawn while scout_shutting_down is set
    scout_shutdown();
    scout_ensure_started();
    if (__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE) != 0) errs++;
    __atomic_store_n(&scout_shutting_down, 0, __ATOMIC_RELEASE);

    return errs;
}

int fa_test_scout_autotune(void) {
    ensure_init();
    int errs = 0;

    size_t s_l3 = scout_l3_bytes;
    uint32_t s_ll = scout_lead_lines, s_lo = scout_lead_low;
    int s_act = scout_tune_active, s_arm = scout_tune_arm;
    int s_paused = scout_auto_paused, s_choice = scout_auto_choice;
    uint32_t s_rearm = scout_tune_next_rearm, s_tick = scout_tune_tick;
    int s_cfg_auto = cfg_scout_auto, s_cfg_lead = cfg_scout_lead_kb;
    int s_topo = scout_topology_ok;
    uint32_t s_arr_cnt = scout_tick_arr_cnt;
    uint32_t s_enter_valid = scout_tune_enter_arm_valid;
    uint64_t s_t0 = scout_tune_t0;
    uint64_t s_cycles[4];
    uint32_t s_ticks[4];
    memcpy(s_cycles, scout_tune_cycles, sizeof(s_cycles));
    memcpy(s_ticks, scout_tune_ticks, sizeof(s_ticks));

    // 1. scout_arm_lead_lines clamping: default (0 -> 16 MiB), min (1 MiB), max (96 MiB X3D)
    scout_l3_bytes = 0ULL;
    if (scout_arm_lead_lines(1) != (512U << 10) >> 6) errs++;
    if (scout_arm_lead_lines(2) != (1024U << 10) >> 6) errs++;
    if (scout_arm_lead_lines(3) != (2048U << 10) >> 6) errs++;
    scout_l3_bytes = 1ULL << 20;
    if (scout_arm_lead_lines(1) != (128U << 10) >> 6) errs++;
    if (scout_arm_lead_lines(2) != (256U << 10) >> 6) errs++;
    if (scout_arm_lead_lines(3) != (512U << 10) >> 6) errs++;
    scout_l3_bytes = 96ULL << 20;
    if (scout_arm_lead_lines(3) != (4096U << 10) >> 6) errs++;

    scout_l3_bytes = 16ULL << 20;
    // Case A: Arm 0 (OFF) fastest -> scout_auto_paused = 1, choice = 0
    scout_tune_cycles[0] = 10000ULL; scout_tune_ticks[0] = 10U;
    scout_tune_cycles[1] = 10500ULL; scout_tune_ticks[1] = 10U;
    scout_tune_cycles[2] = 10200ULL; scout_tune_ticks[2] = 10U;
    scout_tune_cycles[3] = 10800ULL; scout_tune_ticks[3] = 10U;
    scout_tune_tick = 160U;
    scout_tune_apply_decision();
    if (scout_auto_paused != 1 || scout_auto_choice != 0) errs++;

    // Case B: Arm 3 (L3/8 = 2 MiB) beats Arm 0 by >0.5% -> unpaused, lead = L3/8
    scout_tune_cycles[0] = 10000ULL; scout_tune_ticks[0] = 10U;
    scout_tune_cycles[1] = 10100ULL; scout_tune_ticks[1] = 10U;
    scout_tune_cycles[2] = 9980ULL;  scout_tune_ticks[2] = 10U;
    scout_tune_cycles[3] = 9700ULL;  scout_tune_ticks[3] = 10U;
    scout_tune_apply_decision();
    if (scout_auto_paused != 0 || scout_auto_choice != 3) errs++;
    if (scout_lead_lines != scout_arm_lead_lines(3)) errs++;

    // A CPU repick after tuning must not reset the winning arm to L3/16.
    size_t old_l2 = scout_l2_bytes;
    cfg_scout_auto = 1;
    cfg_scout_lead_kb = 0;
    int cpu = sched_getcpu();
    if (cpu >= 0 && scout_pick_cpu(cpu, NULL, NULL) >= 0) {
        if (scout_lead_lines != scout_arm_lead_lines(3) ||
            scout_lead_low != (scout_lead_lines * 3U) / 4U) errs++;
        scout_tune_active = 1;
        scout_tune_arm = 1;
        (void)scout_pick_cpu(cpu, NULL, NULL);
        if (scout_lead_lines != scout_arm_lead_lines(1)) errs++;
    }
    scout_l2_bytes = old_l2;

    // Exercise cache changes even when this test only has a single CPU.
    scout_tune_active = 0;
    scout_l3_bytes = 24ULL << 20;
    scout_refresh_lead();
    if (scout_lead_lines != (3072U << 4) || scout_lead_low != (2304U << 4)) errs++;
    scout_tune_active = 1;
    scout_tune_arm = 1;
    scout_refresh_lead();
    if (scout_lead_lines != (768U << 4) || scout_lead_low != (576U << 4)) errs++;
    cfg_scout_lead_kb = 700;
    scout_refresh_lead();
    if (scout_lead_lines != (700U << 4)) errs++;
    cfg_scout_lead_kb = 0;
    cfg_scout_auto = 0;
    scout_refresh_lead();
    if (scout_lead_lines != (1536U << 4)) errs++;
    cfg_scout_auto = 1;
    scout_l3_bytes = 16ULL << 20;

    // Case B2: Zero-tick arm guard returns cleanly with active=0, arm=-1
    scout_tune_active = 1;
    scout_tune_arm = 2;
    scout_tune_ticks[2] = 0U;
    scout_tune_apply_decision();
    if (scout_tune_active != 0 || scout_tune_arm != -1) errs++;

    // Case B3: 0.5% noise margin (199/200)
    // 0.4% faster stays paused
    scout_tune_cycles[0] = 10000ULL; scout_tune_ticks[0] = 1U;
    scout_tune_cycles[1] = 9960ULL;  scout_tune_ticks[1] = 1U;
    scout_tune_cycles[2] = 10050ULL; scout_tune_ticks[2] = 1U;
    scout_tune_cycles[3] = 10100ULL; scout_tune_ticks[3] = 1U;
    scout_tune_apply_decision();
    if (scout_auto_paused != 1 || scout_auto_choice != 0) errs++;
    // 0.6% faster activates Arm 2
    scout_tune_cycles[2] = 9940ULL;  scout_tune_ticks[2] = 1U;
    scout_tune_apply_decision();
    if (scout_auto_paused != 0 || scout_auto_choice != 2) errs++;

    // Case B4: Full scout_tune_on_enter/on_exit progression + re-arm cycle completion
    cfg_scout_auto = 1;
    cfg_scout_lead_kb = 0;
    scout_topology_ok = 1;
    scout_tune_tick = 0U;
    scout_tune_next_rearm = 16384U;
    scout_tune_active = 0;
    scout_tune_arm = -1;
    scout_tick_arr_cnt = 0U;
    void *dummy_arr = (void *)(uintptr_t)0x1000;
    for (int i = 0; i < 31; i++) {
        scout_tune_on_enter(dummy_arr);
        scout_tune_on_exit();
    }
    if (scout_tune_active != 0 || scout_tune_tick != 31U) errs++;
    for (int i = 0; i < 128; i++) {
        scout_tune_on_enter(dummy_arr);
        volatile int spin = 0;
        for (int j = 0; j < 16; j++) spin += j;
        (void)spin;
        scout_tune_on_exit();
    }
    if (scout_tune_active != 1 || scout_tune_tick != 159U) errs++;
    for (int a = 0; a < 4; a++) {
        if (scout_tune_ticks[a] != 32U) errs++;
    }
    scout_tune_on_enter(dummy_arr);
    scout_tune_on_exit();
    if (scout_tune_active != 0 || scout_tune_arm != -1 || scout_tune_tick != 160U ||
        scout_tune_next_rearm != 160U + 16384U) errs++;
    // Re-arm cycle must also terminate cleanly after 128 ticks
    uint32_t rearm_t = scout_tune_next_rearm;
    scout_tune_tick = rearm_t - 1U;
    for (int i = 0; i < 128; i++) {
        scout_tune_on_enter(dummy_arr);
        volatile int spin = 0;
        for (int j = 0; j < 16; j++) spin += j;
        (void)spin;
        scout_tune_on_exit();
    }
    if (scout_tune_active != 1) errs++;
    for (int a = 0; a < 4; a++) {
        if (scout_tune_ticks[a] != 32U) errs++;
    }
    scout_tune_on_enter(dummy_arr);
    scout_tune_on_exit();
    if (scout_tune_active != 0 || scout_tune_arm != -1 ||
        scout_tune_next_rearm != rearm_t + 128U + 16384U) errs++;

    // Case C: per-surface lag_skip activates after 4 consecutive zero-wait high-resync calls
    ScoutSurfaceHint sh;
    memset(&sh, 0, sizeof(sh));
    ScoutShared saved_sh = scout_shared;
    FaEolInfo saved_eol = fa_eol;
    fa_eol.list_count = 0;
    scout_shared.last_waits = 0U;
    scout_shared.last_resyncs = 10U;
    scout_tune_active = 0;
    for (int i = 0; i < 4; i++) {
        scout_call_exit(NULL, &sh, 0, 999999ULL);
    }
    if (!sh.lag_skip) errs++;
    scout_shared.last_waits = 2U;
    scout_shared.last_resyncs = 1U;
    scout_call_exit(NULL, &sh, 0, 999999ULL);
    if (sh.lag_skip || sh.lag_streak != 0U) errs++;
    fa_eol = saved_eol;

    scout_shared = saved_sh;
    scout_l3_bytes = s_l3;
    scout_lead_lines = s_ll; scout_lead_low = s_lo;
    scout_tune_active = s_act; scout_tune_arm = s_arm;
    scout_auto_paused = s_paused; scout_auto_choice = s_choice;
    scout_tune_next_rearm = s_rearm; scout_tune_tick = s_tick;
    cfg_scout_auto = s_cfg_auto; cfg_scout_lead_kb = s_cfg_lead;
    scout_topology_ok = s_topo;
    scout_tick_arr_cnt = s_arr_cnt;
    scout_tune_enter_arm_valid = s_enter_valid;
    scout_tune_t0 = s_t0;
    memcpy(scout_tune_cycles, s_cycles, sizeof(s_cycles));
    memcpy(scout_tune_ticks, s_ticks, sizeof(s_ticks));
    return errs;
}

int fa_test_scout_enm11_cat(void) {
    ensure_init();
    int errs = 0;

    FaEnmInfo s_enm = fa_enm;
    ScoutShared s_sh = scout_shared;
    int s_mode = cfg_scout;
    uint64_t s_mgr_objs = __atomic_load_n(&scout_stat_mgr_objs, __ATOMIC_RELAXED);

    uint8_t *sub = (uint8_t *)malloc(256U);
    uint8_t *cat_arr = (uint8_t *)malloc(128U);
    void **es_vec = (void **)malloc(4U * sizeof(void *));
    uint8_t *es0 = (uint8_t *)malloc(128U);
    uint8_t *es1 = (uint8_t *)malloc(128U);
    uint8_t *net = (uint8_t *)malloc(128U);
    uint8_t *enm = (uint8_t *)calloc(1, 256U);

    if (sub && cat_arr && es_vec && es0 && es1 && net && enm) {
        memset(sub, 0, 256U);
        memset(net, 0, 128U);
        memset(cat_arr, 0, 128U);
        memset(es0, 0, 128U);
        memset(es1, 0, 128U);

        es_vec[0] = es0;
        es_vec[1] = (void *)(uintptr_t)0xdeadbeef0000ULL;
        es_vec[2] = es1;
        *(void **)(cat_arr + 0x10) = es_vec;
        *(void **)(cat_arr + 0x18) = es_vec + 3;

        // Circular lists: enm+0x10 -> net -> enm+0x10, net+0x20 -> sub -> net+0x20
        *(void **)(enm + 0x10) = net;
        *(void **)(net + 0x00) = enm + 0x10;
        *(void **)(net + 0x20) = sub;
        *(void **)(sub + 0x00) = net + 0x20;
        *(void **)(sub + 0xc8) = cat_arr;
        *(void **)(sub + 0xd0) = cat_arr + 0x40;
        *(void **)(sub + 0x40) = sub + 0x30; // empty Rb_tree

        memset(&fa_enm, 0, sizeof(fa_enm));
        fa_enm.valid = 1;
        fa_enm.mode = 2;
        fa_enm.net_list_off = 0x10;
        fa_enm.sub_list_off = 0x20;
        fa_enm.vec_begin_off = 0x10;
        fa_enm.vec_end_off = 0x18;
        fa_enm.has_cat_loop = 1;
        fa_enm.cat_begin_off = 0xc8;
        fa_enm.cat_end_off = 0xd0;
        fa_enm.cat_stride = 0x40;
        fa_enm.src_begin_off = 0x10;
        fa_enm.src_end_off = 0x18;
        fa_enm.tree_hdr_off = 0x30;
        fa_enm.tree_left_off = 0x40;

        cfg_scout = 1;
        scout_shared.state = 2;
        scout_shared.epoch = 42ULL;
        scout_walk_enm(enm, 0ULL, 42ULL);
        uint64_t delta = __atomic_load_n(&scout_stat_mgr_objs, __ATOMIC_RELAXED) - s_mgr_objs;
        if (delta < 2ULL) errs++;
    } else {
        errs++;
    }

    free(enm); free(net); free(es1); free(es0); free(es_vec); free(cat_arr); free(sub);
    fa_enm = s_enm;
    scout_shared = s_sh;
    cfg_scout = s_mode;
    __atomic_store_n(&scout_stat_mgr_objs, s_mgr_objs, __ATOMIC_RELAXED);
    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}
