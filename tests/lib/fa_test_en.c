// Feed a synthetic native update through the real manager wrapper and workers.
void *fa_test_en_thread_maps(void *arg) {
    void **maps = arg;
    EnSparseCtx *ctx = en_sp_get_ctx();
    if (ctx) {
        maps[0] = ctx;
        maps[1] = ctx->log_buf;
    }
    return NULL;
}

int fa_test_en_has_workers(void) {
    return en_win_pool != NULL || en_window_par_active || en_window_diag_active;
}

static float *test_en_stats(void *stats, const void *entity) {
    (void)entity;
    return (float *)stats;
}

static void test_en_update(void *mgr, uint32_t tick) {
    (void)tick;
    void **groups = *(void ***)mgr; // test-only payload outside the network list
    for (int i = 0; i < 4; ++i) {
        double demand = en_sparse_active ? fa_esg_gd_sparse(groups[i]) : fa_esg_gd_zskip(groups[i]);
        if (demand != 7.0) test_report("window demand for group %d is %g", i, demand);
    }
    float stats = 0.0f;
    for (int i = 3; i >= 0; --i) {
        if (en_sparse_active) fa_esg_ud_sparse_pf(groups[i], 1.0, &stats);
        else fa_esg_ud_nopf(groups[i], 1.0, &stats);
    }
    if (stats != 28.0f) test_report("window stats %g", stats);
}

int fa_test_en_window_run(void *mgr, int mode, int sparse) {
    fa_test_en_window_setup();
    fa_test_en_sparse_setup((uintptr_t)test_en_stats, 25);
    cfg_en_window = mode;
    cfg_en_window_min = 256;
    en_window_active = en_window_par_active = 1;
    cfg_en_sparse = sparse;
    en_sparse_active = sparse;
    en_orig_enm_upd = test_en_update;
    uint64_t before = par_stat_dispatches;
    uint64_t replay = en_sp_stat_replay_groups;
    fa_enm_update_wrap(mgr, 1);
    return !test_errors && par_stat_dispatches == before + 1 &&
           en_sp_stat_replay_groups == replay + (sparse ? 4U : 0U) &&
           par_stat_shadow_mismatch == 0 && !par_stat_desync && !par_stat_miss;
}

double fa_test_mapping(void *src, size_t count, double sum, double param,
                       double limit, int use, int limited, int mode, int window) {
    EnMapping m = {src, count, param, limit, use, limited};
    cfg_en_opt = mode;
    cfg_en_sparse = mode;
    en_sparse_active = 1;
    cfg_en_window_min = 256;
    cfg_en_window = window;
    en_window_par_active = window != 0;
    return use ? en_mapping_sparse(&m) : en_mapping_demand(&m, sum);
}

int fa_test_mapping_match(const uint8_t *code, size_t len, int old, int k, size_t *off) {
    FaCodePatch p;
    for (int layout = 0; layout < MAP_COUNT; ++layout) {
        if ((layout == MAP_GCC) != old) continue;
        if (!en_mapping_find((FaLoopText){code,len},layout,k,&p)) continue;
        *off = p.addr - (uintptr_t)code;
        return 1;
    }
    return 0;
}
