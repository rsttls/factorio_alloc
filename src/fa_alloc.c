// ============================================================================
// Initialization, Lifecycle, Allocation Dispatch & Exported C/C++ Entry Points
// ============================================================================

static void register_fork_handlers(void);

// Steam combines an 8-aligned GNU property with 4-aligned ABI, dlopen
// and build-ID notes in one PT_NOTE. Segment p_align does not specify the
// padding of each record. The property descriptor already spans whole
// 8-byte units, so the GNU/Linux 4-byte note walk handles it too.
static int fa_note_build_id(const uint8_t *notes, size_t len, uint8_t out[20]) {
    while (len >= sizeof(Elf64_Nhdr)) {
        Elf64_Nhdr nh;
        memcpy(&nh, notes, sizeof(nh));
        notes += sizeof(nh);
        len -= sizeof(nh);
        size_t names = ((size_t)nh.n_namesz + 3) & ~(size_t)3;
        size_t desc = ((size_t)nh.n_descsz + 3) & ~(size_t)3;
        if (names > len || desc > len - names) return 0;
        if (nh.n_type == NT_GNU_BUILD_ID && nh.n_namesz == 4 && nh.n_descsz == 20 &&
            !memcmp(notes, "GNU\0", 4)) {
            memcpy(out, notes + names, 20);
            return 1;
        }
        notes += names + desc;
        len -= names + desc;
    }
    return 0;
}

// Any setting that changes the code of the game. Those need its symbols, also with FA_SYM=0
static int wants_patches(void) {
    return cfg_cb_opt > 0 || cfg_cb_skip > 0 || cfg_en_opt > 0 || cfg_en_sparse > 0 || cfg_en_window > 0 ||
           cfg_en_lazy > 0 || cfg_surf_part > 0 || cfg_repack > 0 || cfg_scout > 0 || cfg_eol_opt > 0 ||
           cfg_eol_trace > 0 || cfg_eol_dyn > 0 || cfg_eol_win > 0 || cfg_eol_sort > 0 || cfg_ins_motion > 0 ||
           cfg_sp_opt > 0 || cfg_cn_opt > 0 || cfg_ln_opt > 0 || cfg_ac_opt > 0 || cfg_ac_relaxed > 0 ||
           cfg_ac_blend > 0 || cfg_ac_nurbs > 0 || cfg_ac_fanout > 0 || cfg_orbit_slots > 0 || cfg_coloc_opt > 0 ||
           cfg_radar_opt > 0 || cfg_radar_scan > 0 || cfg_craft_flow > 0 || cfg_craft_step > 0 ||
           cfg_craft_items > 0 || cfg_craft_opt > 0 || cfg_craft_mid > 0 || cfg_phase_opt > 0 ||
           cfg_tl_phase > 0 ||
           cfg_phase_diag > 0 || cfg_pollution_prefetch || cfg_chart_batch > 0 || cfg_tl_seek > 0 ||
           cfg_tl_schedule > 0 || cfg_agt_idle > 0 || cfg_surface_phase > 0 || cfg_sp_chunks > 0 ||
           cfg_ac_spawn > 0 || cfg_hub_counts > 0 || cfg_ins_stacks > 0 || cfg_flow_fanout > 0 || cfg_poll_quad > 0 || cfg_lab_slots > 0 || cfg_tt_view > 0 || cfg_tl_front > 0;
}

// Returns 0 when this thread allocates inside its own initialization. Another library
// can replace open or read and do that, such blocks come straight from the OS.
static int ensure_init(void) {
    if (__atomic_load_n(&init_state, __ATOMIC_ACQUIRE) == 2) return 1;
    if (tls_in_init) return 0;
    int expected = 0;
    if (__atomic_compare_exchange_n(&init_state, &expected, 1, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        tls_in_init = 1;
        tls_is_main = 1;
        int target_proc  = is_target_process();
        cfg_pool_gb      = env_flag("FA_POOL_GB",      0);
        cfg_lazy         = env_flag("FA_LAZY",         1);
        cfg_unwrap       = env_flag("FA_UNWRAP",       1);
        cfg_promote      = env_flag("FA_PROMOTE",      32);
        cfg_pc_shift     = env_flag("FA_PC_SHIFT",     8);
        cfg_geom_slab    = env_flag("FA_GEOM_SLAB",    2);
        cfg_full_recycle = env_flag("FA_FULL_RECYCLE", 1);
        cfg_recycle_hyst = env_flag("FA_RECYCLE_HYST", 1);
        cfg_wtls         = env_flag("FA_WTLS",         1);
        cfg_color        = env_flag("FA_COLOR",        1);
        cfg_odd64        = env_flag("FA_ODD64",        1);
        cfg_align64      = env_flag("FA_ALIGN64",      1);
        cfg_slack_col    = env_flag("FA_SLACK_COLOR",  1);
        cfg_color_kb     = env_flag("FA_COLOR_KB",     4);
        cfg_even_color   = env_flag("FA_EVEN_COLOR",   1);
        cfg_a48          = env_flag("FA_A48",          0);
        cfg_a600         = env_flag("FA_A600",         1);
        cfg_allow_8b     = env_flag("FA_ALLOW_8B",     0);
        cfg_tight_big    = env_flag("FA_TIGHT",        0);
        cfg_next_fit     = env_flag("FA_NEXT_FIT",     1);
        cfg_sym          = env_flag("FA_SYM",          1);
        cfg_all_opt      = target_proc && env_flag("FA_ALL_OPT", env_flag("FA_OPT_ALL", 0)) > 0;
        cfg_huge_text    = env_flag("FA_HUGE_TEXT",    cfg_all_opt ? 2 : 0);
        cfg_cb_opt       = env_flag("FA_CB_OPT",       cfg_all_opt ? (fa_is_amd_cpu() ? 2 : 1) : 0);
        cfg_cb_ins       = target_proc ? env_flag("FA_CB_INS", 0) : 0;
        cfg_cb_prefetchw = env_flag("FA_CB_PREFETCHW", 1) == 1;
        cfg_cb_batch     = env_flag("FA_CB_BATCH",     64);
        cfg_cb_d1        = env_flag("FA_CB_D1",        16);
        cfg_cb_d2        = env_flag("FA_CB_D2",        10);
        cfg_cb_d3        = env_flag("FA_CB_D3",        4);
        cfg_en_opt           = target_proc ? env_flag("FA_EN_OPT",           cfg_all_opt ? 1 : 0) : 0;
        cfg_en_sparse        = target_proc ? env_flag("FA_EN_SPARSE",        cfg_all_opt ? 1 : 0) : 0;
        cfg_en_sparse_thresh = target_proc ? env_flag("FA_EN_SPARSE_THRESH", 25) : 25;
        cfg_en_window        = target_proc ? env_flag("FA_EN_WINDOW",        cfg_all_opt ? 1 : 0) : 0;
        cfg_en_window_min    = target_proc ? env_flag("FA_EN_WINDOW_MIN",    4096) : 4096;
        cfg_surf_part    = env_flag("FA_SURF_PART",    0);
        cfg_pack_21      = env_flag("FA_PACK_21",      cfg_all_opt ? 3 : 0);
        cfg_churn_iso    = env_flag("FA_CHURN_ISO",    0);
        cfg_repack       = env_flag("FA_REPACK",       cfg_all_opt ? 2 : 0);
        cfg_scout        = env_flag("FA_SCOUT",        0);
        cfg_scout_lead_kb = env_flag("FA_SCOUT_LEAD_KB", 0);
        cfg_scout_cpu    = env_flag("FA_SCOUT_CPU",    -1);
        cfg_eol_opt      = target_proc ? env_flag("FA_EOL_OPT", cfg_all_opt ? 2 : 0) : 0;
        cfg_eol_trace    = target_proc ? env_flag("FA_EOL_TRACE", 0) : 0;
        cfg_eol_dyn      = target_proc ? env_flag("FA_EOL_DYN", 0) : 0;
        cfg_eol_dyn_period = target_proc ? env_flag("FA_EOL_DYN_PERIOD", 128) : 128;
        cfg_eol_dyn_cpu  = target_proc ? env_flag("FA_EOL_DYN_CPU", -1) : -1;
        cfg_eol_win      = target_proc ? env_flag("FA_EOL_WIN", cfg_all_opt ? 4 : 0) : 0;
        cfg_eol_pred     = target_proc ? env_flag("FA_EOL_PRED", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_eol_pred < 0 || cfg_eol_pred > 2) cfg_eol_pred = 0;
        {
            const char *pm = target_proc ? getenv("FA_EOL_PRED_MASK") : NULL;
            cfg_eol_pred_mask = (pm && *pm) ? (uint32_t)strtoul(pm, NULL, 0) : 0U;
        }
        cfg_sp_chunks    = target_proc ? env_flag("FA_SP_CHUNKS", 0) : 0;
        if (cfg_sp_chunks < 0 || cfg_sp_chunks > 2) cfg_sp_chunks = 0;
        // The preset leaves the code which FA_AC_FANOUT and FA_INS_LAB work on to them
        cfg_ac_spawn     = target_proc ? env_flag("FA_AC_SPAWN", cfg_all_opt && env_flag("FA_AC_FANOUT", 0) <= 0 ? 1 : 0) : 0;
        if (cfg_ac_spawn < 0 || cfg_ac_spawn > 2) cfg_ac_spawn = 0;
        cfg_hub_counts   = target_proc ? env_flag("FA_HUB_COUNTS", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_hub_counts < 0 || cfg_hub_counts > 2) cfg_hub_counts = 0;
        cfg_ins_stacks   = target_proc ? env_flag("FA_INS_STACKS", cfg_all_opt && env_flag("FA_INS_LAB", 0) <= 0 ? 1 : 0) : 0;
        if (cfg_ins_stacks < 0 || cfg_ins_stacks > 2) cfg_ins_stacks = 0;
        cfg_flow_fanout  = target_proc ? env_flag("FA_FLOW_FANOUT", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_flow_fanout < 0 || cfg_flow_fanout > 2) cfg_flow_fanout = 0;
        cfg_poll_quad    = target_proc ? env_flag("FA_POLL_QUAD", 0) : 0;
        if (cfg_poll_quad < 0 || cfg_poll_quad > 2) cfg_poll_quad = 0;
        cfg_lab_slots    = target_proc ? env_flag("FA_LAB_SLOTS", 0) : 0;
        if (cfg_lab_slots < 0 || cfg_lab_slots > 2) cfg_lab_slots = 0;
        cfg_tt_view      = target_proc ? env_flag("FA_TT_VIEW", 0) : 0;
        if (cfg_tt_view < 0 || cfg_tt_view > 2) cfg_tt_view = 0;
        cfg_tl_front     = target_proc ? env_flag("FA_TL_FRONT", 0) : 0;
        if (cfg_tl_front < 0 || cfg_tl_front > 2) cfg_tl_front = 0;
        cfg_ins_lab      = target_proc ? env_flag("FA_INS_LAB", 0) : 0;
        if (cfg_ins_lab < 0 || cfg_ins_lab > 2) cfg_ins_lab = 0;
        cfg_ins_motion   = target_proc ? env_flag("FA_INS_MOTION", 0) : 0;
        if (cfg_ins_motion < 0 || cfg_ins_motion > 4) cfg_ins_motion = 0;
        cfg_relaxed      = target_proc ? (env_flag("FA_RELAXED", 0) > 0) : 0;
        cfg_eol_sort     = target_proc ? env_flag("FA_EOL_SORT", cfg_relaxed ? 7 : 0) : 0;
        cfg_eol_sort_period = target_proc ? env_flag("FA_EOL_SORT_PERIOD", 64) : 64;
        cfg_cb_skip      = target_proc ? env_flag("FA_CB_SKIP", cfg_relaxed ? 1 : (cfg_all_opt ? 3 : 0)) : 0;
        {
            const char *em = target_proc ? getenv("FA_EOL_MASK") : NULL;
            cfg_eol_mask = (em && *em) ? (uint32_t)strtoul(em, NULL, 0) : 0U;
        }
        cfg_sp_opt       = target_proc ? env_flag("FA_SP_OPT", 0) : 0;
        cfg_cn_opt       = target_proc ? env_flag("FA_CN_OPT", 0) : 0;
        cfg_ln_opt       = target_proc ? env_flag("FA_LN_OPT", 0) : 0;
        cfg_ac_opt       = target_proc ? env_flag("FA_AC_OPT", 0) : 0;
        cfg_ac_blend     = target_proc ? env_flag("FA_AC_BLEND", cfg_all_opt ? 2 : 0) : 0;
        if (cfg_ac_blend < 0 || cfg_ac_blend > 3) cfg_ac_blend = 0;
        cfg_ac_nurbs     = target_proc ? env_flag("FA_AC_NURBS", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_ac_nurbs < 0 || cfg_ac_nurbs > 2) cfg_ac_nurbs = 0;
        cfg_orbit_slots = target_proc ? env_flag("FA_ORBIT_SLOTS", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_orbit_slots < 0 || cfg_orbit_slots > 2) cfg_orbit_slots = 0;
        cfg_ac_fanout = target_proc ? env_flag("FA_AC_FANOUT", 0) : 0;
        if (cfg_ac_fanout < 0 || cfg_ac_fanout > 2) cfg_ac_fanout = 0;
        cfg_ac_relaxed   = target_proc ? env_flag("FA_AC_RELAXED", 0) : 0;
        if (cfg_ac_relaxed < 0 || cfg_ac_relaxed > 5) cfg_ac_relaxed = 0;
        cfg_coloc_opt    = target_proc ? env_flag("FA_COLOC_OPT", 0) : 0;
        cfg_radar_opt    = target_proc ? env_flag("FA_RADAR_OPT", cfg_all_opt ? 1 : 0) : 0;
        cfg_pollution_prefetch = target_proc && env_flag("FA_POLLUTION_PREFETCH", 0) == 1;
        cfg_chart_batch  = target_proc ? env_flag("FA_CHART_BATCH", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_chart_batch < 0 || cfg_chart_batch > 5) cfg_chart_batch = 0;
        cfg_radar_queue  = target_proc ? env_flag("FA_RADAR_QUEUE", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_radar_queue < 0 || cfg_radar_queue > 2) cfg_radar_queue = 0;
        cfg_radar_scan   = target_proc ? env_flag("FA_RADAR_SCAN", (cfg_all_opt || cfg_radar_queue) ? 4 : 0) : 0;
        cfg_craft_opt    = target_proc ? env_flag("FA_CRAFT_OPT", 0) : 0;
        cfg_craft_flow   = target_proc ? env_flag("FA_CRAFT_FLOW", cfg_all_opt ? 1 : 0) : 0;
        cfg_craft_step   = target_proc ? env_flag("FA_CRAFT_STEP", cfg_all_opt ? 1 : 0) : 0;
        cfg_craft_items  = target_proc ? env_flag("FA_CRAFT_ITEMS", cfg_all_opt ? 1 : 0) : 0;
        cfg_craft_mid    = target_proc ? env_flag("FA_CRAFT_MID", 0) : 0;
        if (cfg_craft_mid < 0 || cfg_craft_mid > 5) cfg_craft_mid = 0;
        cfg_tl_seek      = target_proc ? env_flag("FA_TL_SEEK", 0) : 0;
        if (cfg_tl_seek < 0 || cfg_tl_seek > 2) cfg_tl_seek = 0;
        cfg_tl_schedule  = target_proc ? env_flag("FA_TL_SCHEDULE", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_tl_schedule < 0 || cfg_tl_schedule > 4) cfg_tl_schedule = 0;
        cfg_agt_idle     = target_proc ? env_flag("FA_AGT_IDLE", 0) : 0;
        if (cfg_agt_idle < 0 || cfg_agt_idle > 4) cfg_agt_idle = 0;
        cfg_surface_phase = target_proc ? env_flag("FA_SURFACE_PHASE", 0) : 0;
        if (cfg_surface_phase < 0 || cfg_surface_phase > 3) cfg_surface_phase = 0;
        cfg_surface_ac = target_proc ? env_flag("FA_SURFACE_AC", 0) : 0;
        if (cfg_surface_ac < 0 || cfg_surface_ac > 1) cfg_surface_ac = 0;
        cfg_surface_threads = target_proc ? env_flag("FA_SURFACE_THREADS", 0) : 0;
        if (cfg_surface_threads < 0 || cfg_surface_threads > 8) cfg_surface_threads = 0;
        cfg_surface_ac_min_ents = target_proc ? env_flag("FA_SURFACE_AC_MIN_ENTS", 32) : 32;
        if (cfg_surface_ac_min_ents < 1) cfg_surface_ac_min_ents = 1;
        if (cfg_surface_ac_min_ents > 65536) cfg_surface_ac_min_ents = 65536;
        if (cfg_surface_ac > 0) {
            if (cfg_surface_phase == 0) cfg_surface_phase = 1;
            else if (cfg_surface_phase != 1) cfg_surface_ac = 0;
        }
        {
            int tw = target_proc ? env_flag("FA_TL_SCHED_WIN", 256) : 256;
            if (tw < 1) tw = 1;
            if (tw > 256) tw = 256;
            cfg_tl_sched_win = (uint32_t)tw;
            int tt = target_proc ? env_flag("FA_TL_SCHED_THRESH", 64) : 64;
            if (tt < 1) tt = 1;
            if (tt > 65536) tt = 65536;
            cfg_tl_sched_thresh = (uint32_t)tt;
        }
        {
            const char *cm = target_proc ? getenv("FA_CRAFT_MID_MASK") : NULL;
            cfg_craft_mid_mask = (cm && *cm) ? ((uint32_t)strtoul(cm, NULL, 0) & 3U) : 3U;
        }
        cfg_phase_opt    = target_proc ? env_flag("FA_PHASE_OPT", 0) : 0;
        cfg_phase_eol_pf = target_proc ? env_flag("FA_PHASE_EOL_PF", 0) : 0;
        cfg_phase_diag   = target_proc ? env_flag("FA_PHASE_DIAG", 0) : 0;
        cfg_tl_phase     = target_proc ? env_flag("FA_TL_PHASE", 0) : 0;
        if (cfg_cb_opt < 0 || cfg_cb_opt > 3) cfg_cb_opt = 0;
        if (cfg_cb_ins < 0 || cfg_cb_ins > 4) cfg_cb_ins = 0;
        if (cfg_cb_skip < 0 || cfg_cb_skip > 3) cfg_cb_skip = 0;
        cfg_cb_prep = target_proc ? env_flag("FA_CB_PREP", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_cb_prep < 0 || cfg_cb_prep > 2 || cfg_cb_skip != 3) cfg_cb_prep = 0;
        if (cfg_en_opt < 0 || cfg_en_opt > 4) cfg_en_opt = 0;
        if (cfg_en_sparse < 0 || cfg_en_sparse > 3) cfg_en_sparse = 0;
        if (cfg_en_sparse_thresh < 1 || cfg_en_sparse_thresh > 100) cfg_en_sparse_thresh = 25;
        if (cfg_en_window < 0 || cfg_en_window > 5) cfg_en_window = 0;
        if (cfg_en_window_min < 256) cfg_en_window_min = 256;
        if (cfg_en_window_min > 65536) cfg_en_window_min = 65536;
        cfg_en_lazy        = target_proc ? env_flag("FA_EN_LAZY", cfg_all_opt ? 3 : 0) : 0;
        cfg_en_lazy_period = target_proc ? env_flag("FA_EN_LAZY_PERIOD", 16) : 16;
        cfg_en_lazy_min    = target_proc ? env_flag("FA_EN_LAZY_MIN", 64) : 64;
        if (cfg_en_lazy < 0 || cfg_en_lazy > 3) cfg_en_lazy = 0;
        if (cfg_en_lazy_period < 2) cfg_en_lazy_period = 2;
        if (cfg_en_lazy_period > 64) cfg_en_lazy_period = 64;
        if (cfg_en_lazy_min < 4) cfg_en_lazy_min = 4;
        if (cfg_en_lazy_min > 4096) cfg_en_lazy_min = 4096;
        if (cfg_sp_opt < 0 || cfg_sp_opt > 1) cfg_sp_opt = 0;
        if (cfg_cn_opt < 0 || cfg_cn_opt > 1) cfg_cn_opt = 0;
        if (cfg_ln_opt < 0 || cfg_ln_opt > 1) cfg_ln_opt = 0;
        if (cfg_ac_opt < 0 || cfg_ac_opt > 2) cfg_ac_opt = 0;
        if (cfg_coloc_opt < 0 || cfg_coloc_opt > 3) cfg_coloc_opt = 0;
        if (cfg_radar_opt < 0 || cfg_radar_opt > 3) cfg_radar_opt = 0;
        if (cfg_radar_scan < 0 || cfg_radar_scan > 5) cfg_radar_scan = 0;
        if (cfg_craft_flow < 0 || cfg_craft_flow > 2) cfg_craft_flow = 0;
        if (cfg_craft_step < 0 || cfg_craft_step > 2) cfg_craft_step = 0;
        if (cfg_craft_items < 0 || cfg_craft_items > 2) cfg_craft_items = 0;
        if (cfg_craft_opt < 0 || cfg_craft_opt > 4) cfg_craft_opt = 0;
        if (fa_phase_decode_flag(cfg_phase_opt) < 0) cfg_phase_opt = 0;
        if (fa_tl_phase_decode_flag(cfg_tl_phase) < 0) cfg_tl_phase = 0;
        if (cfg_phase_eol_pf < 0 || cfg_phase_eol_pf > 1) cfg_phase_eol_pf = 0;
        if (cfg_phase_diag < 0 || cfg_phase_diag > 1) cfg_phase_diag = 0;
        if (cfg_surf_part < 0 || cfg_surf_part > 3) cfg_surf_part = 0;
        if (cfg_pack_21 < 0 || cfg_pack_21 > 3) cfg_pack_21 = 0;
        if (cfg_churn_iso < 0 || cfg_churn_iso > 2) cfg_churn_iso = 0;
        if (cfg_repack < 0 || cfg_repack > 2) cfg_repack = 0;
        if (cfg_scout < 0 || cfg_scout > 5) cfg_scout = 0;
        if (cfg_eol_opt < 0 || cfg_eol_opt > 6) cfg_eol_opt = 0;
        if (cfg_eol_trace < 0 || cfg_eol_trace > 5) cfg_eol_trace = 0;
        if (cfg_eol_dyn < 0 || cfg_eol_dyn > 5) cfg_eol_dyn = 0;
        if (cfg_eol_win < 0 || cfg_eol_win > 7) cfg_eol_win = 0;
        if (cfg_eol_sort < 0 || cfg_eol_sort > 10) cfg_eol_sort = 0;
        if (cfg_eol_sort_period < 1) cfg_eol_sort_period = 1;
        if (cfg_eol_sort_period > 4096) cfg_eol_sort_period = 4096;
        if (cfg_eol_dyn_period < 4) cfg_eol_dyn_period = 4;
        if (cfg_eol_dyn_period > 4096) cfg_eol_dyn_period = 4096;
        if (cfg_cb_batch < 8) cfg_cb_batch = 8;
        if (cfg_cb_batch > 128) cfg_cb_batch = 128;
        if (cfg_cb_d1 < 0) cfg_cb_d1 = 0;
        if (cfg_cb_d2 < 0) cfg_cb_d2 = 0;
        if (cfg_cb_d3 < 0) cfg_cb_d3 = 0;
        if (cfg_cb_d2 > cfg_cb_d1) cfg_cb_d2 = cfg_cb_d1;
        if (cfg_cb_d3 > cfg_cb_d2) cfg_cb_d3 = cfg_cb_d2;
        cfg_target_proc  = target_proc;
        cfg_stats        = target_proc ? env_flag("FA_STATS", 0) : 0;

        if (cfg_pc_shift < 0) cfg_pc_shift = 0;
        if (cfg_pc_shift > 16) cfg_pc_shift = 16;
        if (cfg_color_kb < 0) cfg_color_kb = 0;
        if (cfg_color_kb > 60) cfg_color_kb = 60;

        if (cfg_pool_gb < 0) {
            cfg_pool_gb = 0; // explicitly force 2 MiB THP fallback
        } else if (cfg_pool_gb == 0) {
            cfg_pool_gb = target_proc ? detect_free_1gb_hugepages() : 0;
        }
        if ((uint64_t)cfg_pool_gb > MAX_POOL_GB) cfg_pool_gb = (int)MAX_POOL_GB;

        meta_pool = (uint8_t *)mmap_2m_aligned(META_POOL_BYTES, target_proc);
        pc_table  = (PcSite *)mmap_2m_aligned(PC_TABLE_SIZE * sizeof(PcSite), target_proc);
        if (!pc_table) cfg_promote = 0;

        // Detect PIE ASLR load bias and executable PT_LOAD text segments from AT_PHDR
        const Elf64_Phdr *phdr = (const Elf64_Phdr *)getauxval(AT_PHDR);
        unsigned long phnum = getauxval(AT_PHNUM);
        if (phdr && phnum > 0) {
            int found_bias = 0;
            for (unsigned long i = 0; i < phnum; i++) {
                if (phdr[i].p_type == PT_PHDR) {
                    exe_load_bias = (uintptr_t)phdr - (uintptr_t)phdr[i].p_vaddr;
                    found_bias = 1;
                    break;
                }
            }
            if (found_bias) {
                for (unsigned long i = 0; i < phnum; i++) {
                    if (phdr[i].p_type == PT_LOAD) {
                        uintptr_t s = exe_load_bias + (uintptr_t)phdr[i].p_vaddr;
                        uintptr_t e = s + (uintptr_t)phdr[i].p_memsz;
                        if ((phdr[i].p_flags & PF_X) != 0 && exe_x_count < 4) {
                            exe_x_start[exe_x_count] = s;
                            exe_x_end[exe_x_count]   = e;
                            exe_x_count++;
                        }
                        if ((phdr[i].p_flags & PF_R) != 0 && exe_r_count < 8) {
                            exe_r_start[exe_r_count] = s;
                            exe_r_end[exe_r_count]   = e;
                            exe_r_count++;
                        }
                    } else if (phdr[i].p_type == PT_NOTE && !exe_build_id_valid) {
                        uintptr_t ns = exe_load_bias + (uintptr_t)phdr[i].p_vaddr;
                        size_t nlen = (size_t)phdr[i].p_filesz;
                        // PT_NOTE need not be mapped. Only inspect file-backed bytes
                        // inside a readable load segment of the main executable.
                        for (unsigned long j = 0; j < phnum; ++j) {
                            if (phdr[j].p_type != PT_LOAD || !(phdr[j].p_flags & PF_R) ||
                                phdr[i].p_vaddr < phdr[j].p_vaddr) continue;
                            uint64_t delta = phdr[i].p_vaddr - phdr[j].p_vaddr;
                            if (delta > phdr[j].p_filesz || nlen > phdr[j].p_filesz - delta) continue;
                            exe_build_id_valid = fa_note_build_id((const uint8_t *)ns, nlen, exe_build_id);
                            break;
                        }
                    }
                }
            }
        }

        if (cfg_sym || (target_proc && wants_patches())) {
            sym_init();
        }
        if (cfg_sym && sym_count > 0 && cfg_promote > 0) {
            func_arena_table = (FuncArenaEntry *)mmap_2m_aligned(
                FUNC_ARENA_SIZE * sizeof(FuncArenaEntry), target_proc);
        }

        size_t test_pool_bytes = 0;
#ifdef FA_TESTING
        test_fail_huge = env_flag("FA_TEST_FAIL_HUGE", 0);
        int test_pool_mb = env_flag("FA_TEST_POOL_MB", 0);
        if (test_pool_mb > (int)(MAX_POOL_GB << 10)) test_pool_mb = (int)(MAX_POOL_GB << 10);
        if (test_pool_mb > 0) test_pool_bytes = (size_t)test_pool_mb << 20;
#endif

        // Only reserved here, materialize_1g_slices opens it slice by slice. Core dumps
        // contain writable memory and strict overcommit charges for it, used or not.
        uint8_t *base = NULL;
        size_t mapped_sz = 0;
        if (target_proc) {
            static const uint64_t try_gb[] = { MAX_POOL_GB, 64ULL, 32ULL, 16ULL, 8ULL, 4ULL, 1ULL };
            for (size_t i = 0; i < sizeof(try_gb) / sizeof(try_gb[0]) && !base; i++) {
                mapped_sz = test_pool_bytes ? test_pool_bytes : (size_t)try_gb[i] << 30;
                base = (uint8_t *)mmap_aligned(mapped_sz, 1ULL << 30, PROT_NONE, 1);
            }
        }
        if (!base) {
            static const size_t try_sz[] = { 4ULL << 30, 1ULL << 30, 256ULL << 20, 64ULL << 20 };
            for (size_t i = 0; i < sizeof(try_sz) / sizeof(try_sz[0]) && !base; i++) {
                mapped_sz = try_sz[i];
                base = (uint8_t *)mmap_aligned(mapped_sz, 2ULL << 20, PROT_NONE, target_proc);
            }
            if (!base) mapped_sz = 0;
            cfg_pool_gb = 0;
        }

        if (base) {
            size_t pm_bytes = (mapped_sz >> PAGE_SHIFT) * sizeof(PageMeta);
            page_metas = (PageMeta *)mmap_2m_aligned(pm_bytes, target_proc);
            if (!page_metas) {
                munmap(base, mapped_sz);
                base = NULL;
                mapped_sz = 0;
            }
        }
        uint32_t mapped_gb = (uint32_t)(mapped_sz >> 30);
        if ((uint32_t)cfg_pool_gb > mapped_gb) cfg_pool_gb = (int)mapped_gb;

        pool_huge_budget = (size_t)cfg_pool_gb << 30;
        pool_huge_failed = (cfg_pool_gb <= 0) ? 1 : 0;

        pool_total_pages = (uint32_t)(mapped_sz >> PAGE_SHIFT);
        if (cfg_churn_iso > 0) {
            if (pool_huge_budget >= (2ULL << 30)) {
                zone1_start_page = (uint32_t)((pool_huge_budget - (1ULL << 30)) >> PAGE_SHIFT);
            } else if (pool_total_pages >= 64U) {
                uint32_t half = pool_total_pages >> 1;
                if (half > 4096U) half = 4096U;
                zone1_start_page = half;
            } else {
                zone1_start_page = 0;
            }
        }
        page_bm_set_range(0, pool_total_pages);

        if (base && !cfg_lazy && cfg_pool_gb > 0) {
            pool_base = base;
            uint32_t max_s = (uint32_t)cfg_pool_gb - 1U;
            if (materialize_1g_slices(0, max_s) != 0) {
                for (uint32_t s = 0; s <= max_s; s++) {
                    if (__atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE) == 3) {
                        uint32_t sb = s << 14;
                        uint32_t se = sb + (1U << 14);
                        if (se > pool_total_pages) se = pool_total_pages;
                        if (se > sb) page_bm_clear_range(sb, se - sb);
                    }
                }
            }
        }

        // Build exact-fit + Zen 3 cache-colored size-class table (strictly ascending, 16B multiples).
        // FA_ALIGN64 and FA_ODD64 round every entry below except the ones with SLOT_EXACT.
        uint32_t raw_slots[] = {
            16,
            32,
            cfg_a48 ? 64 : 48,   // 48B EntityConnector -> 64B eliminates 50% split-line pointer chases
            64,
            80,
            96,
            112,
            128,
            144,                 // exact fit: Cliff (144 B)
            160,                 // exact 16B fit: FluidBox, ResourceEntity, Tree, EntityWithHealth (152..160 B)
            176,
            192,                 // 64B-aligned (3*64): Pipe, WanderBehavior (184 B)
            208,                 // exact fit: Fish (208 B)
            224,
            240,
            256,
            288,
            304,                 // exact fit: TransportBelt (304 B) - separates from TransportLine (320 B)!
            320,                 // 64B-aligned (5*64): TransportLine (320 B), EnemySpawner (320 B)
            336,                 // exact fit: InserterControlBehavior (336 B)
            352,                 // exact fit: Rail (352 B), UndergroundBelt (344 B)
            384,                 // 64B-aligned (6*64): Container (384 B)
            416,                 // exact 16B fit: ElectricPole (408 B)
            448,                 // 64B-aligned (7*64): Turret (440 B), Lua (448 B)
            (cfg_pack_21 == 1 || cfg_pack_21 == 3) ? (464 | SLOT_EXACT) : 448, // Linux 2.1.28 Pipe/AsteroidCollector (464 B)
            480,                 // exact fit: Sprite (480 B)
            496,                 // exact fit: Loader (496 B)
            cfg_color ? 576 : 512, // odd-64B (9*64): colors 512B deques AND 64B-aligns Assembler (536B) & Splitter (552B)!
            (cfg_pack_21 == 1 || cfg_pack_21 == 3) ? (624 | SLOT_EXACT) : (cfg_color ? 576 : 512), // Linux 2.1.28 Loader (592 B), Lab (616 B)
            cfg_a600 ? 640 : (608 | SLOT_EXACT),  // Inserter (600 B), 4*152B FluidBox vector (608 B)
            640,                 // Unit (632 B), Sprite (640 B)
            704,
            768,                 // MiningDrill (768 B)
            896,                 // Lua (896 B)
            cfg_color ? 1088 : 1024, // odd-64B (17*64): 1024B CompactDeque & NoiseProcedureOp
            1216,                // exact fit: 8*152B std::vector<FluidBox>
            1280,                // Sprite (1280 B)
            cfg_odd64 ? 1472 : 1280, // odd-64B (23*64) bridge between 1344 and 1600
            1536,
            cfg_odd64 ? 1728 : 1536, // odd-64B (27*64) bridge between 1600 and 1856
            1792,                // Lua (1792 B)
            1920,                // exact fit: 47,016 FluidBoxPrototypeCompound & Sprite (1920 B -> saves 8.6 MiB!)
            cfg_color ? 2112 : 2048, // odd-64B (33*64): 2048B CompactDeque<float> (43.3 MiB)
            cfg_tight_big ? (2128 | SLOT_EXACT) : (cfg_color ? 2240 : 2176), // SubChartSprite (2120 B, 181.6 MiB; 35*64 = 2240)
            2432,                // exact fit: 16*152B std::vector<FluidBox>
            cfg_color ? 2624 : 2560, // odd-64B (41*64): Sprite (2560 B)
            2880,                // FactorioMultioctaveNoise / BasisNoise (2856..2864 B, 22.5 MiB)
            3136,
            cfg_color ? 3648 : 3584, // odd-64B (57*64): Lua (3584 B)
            cfg_color ? 4160 : 4096, // odd-64B (65*64): 4096B CompactDeque
            cfg_tight_big ? (4640 | SLOT_EXACT) : 4672, // Surface::Chunk (4640 B, 885.2 MiB; prime 73*64 = 4672)
            4864,                // exact fit: 32*152B std::vector<FluidBox>
            cfg_color ? 5184 : 5120, // odd-64B (81*64): FrameStyleSpecification (5072 B) & Sprite (5120 B)
            5696,                // exact prime-64B (89*64): Factorio 2.0 Surface::Chunk (5688 B, saves ~100 MiB!)
            6208,
            cfg_color ? 8256 : 8192, // odd-64B (129*64): 8192B CompactDeque (11.7 MiB)
            9792,                // 64*152B std::vector<FluidBox> (9728 B)
            12352,               // odd-64B (193*64): InventoryContainerType (12296 B, 14.0 MiB)
            cfg_color ? 16448 : 16384, // odd-64B (257*64): 16384B CompactDeque (12.5 MiB)
            19520,               // 128*152B std::vector<FluidBox> (19456 B)
            24640,
            32832                // odd-64B (513*64): 32768B CompactDeque (20.1 MiB)
        };

        uint32_t nraw = (uint32_t)(sizeof(raw_slots) / sizeof(raw_slots[0]));
        num_classes = 0;

        if (cfg_allow_8b) {
            class_8b = 0;
            class_slots[num_classes++] = 8;
        }

        // Deduplicate, apply optional 64B alignment / odd-64B anti-aliasing, and enforce strictly ascending order
        for (uint32_t i = 0; i < nraw; i++) {
            uint32_t s = raw_slots[i] & ~SLOT_EXACT;
            if (!(raw_slots[i] & SLOT_EXACT)) {
                if (cfg_align64 >= 2 && s >= 192U && (s & 63U) != 0) {
                    s = (s + 63U) & ~63U;
                } else if (cfg_align64 >= 1 && s >= 240U && (s & 63U) != 0) {
                    s = (s + 63U) & ~63U;
                }
                if (cfg_color && (s == 512U || s == 1024U || s == 2048U || s == 4096U)) {
                    s += 64U;
                }
                if (cfg_odd64 >= 2 && s >= 256U && (s & 63U) == 0 && ((s >> 6) & 1U) == 0) {
                    s += 64U;
                } else if (cfg_odd64 >= 1 && s >= 512U && (s & 63U) == 0 && ((s >> 6) & 1U) == 0) {
                    s += 64U;
                }
            }
            if (num_classes > 0 && s <= class_slots[num_classes - 1]) continue;
            class_slots[num_classes++] = s;
        }

        for (uint32_t c = 0; c < num_classes; c++) {
            nursery_arena[c] = (uint16_t)c;
            init_arena((uint16_t)c, (uint8_t)c, class_slots[c], 0, 1);
        }
        // Created up front because promoted call sites can use up every arena id
        first_aligned_arena = (uint16_t)num_classes;
        for (uint32_t i = 0; i < ALIGNED_ARENAS; i++) {
            uint16_t aid = (uint16_t)(first_aligned_arena + i);
            init_arena(aid, 0xFF, 128U << i, 0, 1);
            arenas[aid].min_slab_pages = 1U;
            arenas[aid].no_color = 1U;
        }
        next_arena = (uint16_t)(first_aligned_arena + ALIGNED_ARENAS);
        coloc_init_streams();

        // Auto-build invariant-safe 16B lookup table: class_slots[size_lut[q]] >= q * 16
        uint32_t cur_c = (class_8b == 0) ? 1U : 0U;
        size_lut[0] = (uint8_t)cur_c;
        for (uint32_t q = 1; q <= MAX_LUT_IDX; q++) {
            uint32_t max_req = q << 4;
            while (cur_c < num_classes && class_slots[cur_c] < max_req) {
                cur_c++;
            }
            size_lut[q] = (cur_c < num_classes) ? (uint8_t)cur_c : 0xFF;
        }

        pool_base = base;
        __atomic_store_n(&pool_size, mapped_sz, __ATOMIC_RELEASE);
        __atomic_store_n(&init_state, 2, __ATOMIC_RELEASE);
        tls_in_init = 0;
        register_fork_handlers();
    } else {
        while (__atomic_load_n(&init_state, __ATOMIC_ACQUIRE) != 2) {
            __builtin_ia32_pause();
        }
    }
    return 1;
}

// fork takes the stream list lock of glibc after all prepare handlers have run.
// Its owner can wait for a getline that waits for malloc, so it goes before our locks.
extern void _IO_list_lock(void) __attribute__((weak));
extern void _IO_list_unlock(void) __attribute__((weak));
extern void _IO_list_resetlock(void) __attribute__((weak));

// A single thread can only hold a lock when fork runs in a signal handler that
// interrupted it. Waiting would never end then, glibc skips its malloc locks as well.
extern char __libc_single_threaded __attribute__((weak));

static int single_threaded(void) {
    if (&__libc_single_threaded) return __libc_single_threaded != 0;
    // glibc before 2.32 reads this flag of the thread header in fork
    int multiple_threads;
    __asm__ volatile("movl %%fs:0x18, %0" : "=r"(multiple_threads));
    return multiple_threads == 0;
}

// A 1 GiB page that changes while the child runs needs a second free page
static void warn_huge_fork(void) {
    static const char msg[] = "[FA] warn: fork with 1 GiB pages can fail, set non-blocking-saving=false\n";
    static int warned;
    if (!__atomic_load_n(&pool_is_1gb, __ATOMIC_RELAXED)) return;
    if (!__atomic_exchange_n(&warned, 1, __ATOMIC_RELAXED)) fa_write_stderr(msg, sizeof(msg) - 1);
}

// All locks in the order they are taken, NULL after the last one. The number of
// arenas only changes under the first lock.
static int *fork_lock(uint32_t k) {
    static int *const last[] = {
        &huge_lock,
        &coloc_streams[0].lock, &coloc_streams[1].lock, &coloc_streams[2].lock,
        &coloc_streams[3].lock, &coloc_streams[4].lock,
        &pool_lock, &meta_lock, &os_lock, NULL
    };
    uint32_t n = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);
    if (k == 0) return &pc_lock;
    return (k <= n) ? &arenas[k - 1U].lock : last[k - n - 1U];
}

// Returns 0 when nobody releases the lock within the limit
static int futex_lock_limit(int *lk, const struct timespec *limit) {
    int unlocked = 0;
    if (__atomic_compare_exchange_n(lk, &unlocked, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 1;
    int saved_errno = errno;
    int waiting = 1;
    while (waiting && __atomic_exchange_n(lk, 2, __ATOMIC_ACQUIRE) != 0) {
        waiting = syscall(SYS_futex, lk, FUTEX_WAIT_PRIVATE, 2, limit, NULL, 0) == 0 || errno != ETIMEDOUT;
    }
    errno = saved_errno;
    return waiting;
}

static void atfork_prepare(void) {
    warn_huge_fork();
    if (single_threaded()) return;
    if (_IO_list_lock) _IO_list_lock();
    sigset_t all, old;
    sigfillset(&all);
    for (long ms = 100;; ms *= 2) {
        const struct timespec limit = { ms / 1000, (ms % 1000) * 1000000L };
        uint32_t held = 0;
        int *lk;
        // A signal handler that allocates would wait for the locks of its own thread
        sigprocmask(SIG_SETMASK, &all, &old);
        while ((lk = fork_lock(held)) != NULL && futex_lock_limit(lk, &limit)) held++;
        if (!lk) {
            atfork_held = held;
            atfork_signals = old;
            return;
        }
        // Some garbage collectors stop the owner of a lock in a signal handler until this
        // thread answers its signal too. So release everything, let it in and start again.
        while (held > 0) futex_unlock(fork_lock(--held));
        sigprocmask(SIG_SETMASK, &old, NULL);
    }
}

static void atfork_parent(void) {
    uint32_t held = atfork_held;
    if (held == 0) return;
    sigset_t old = atfork_signals;
    atfork_held = 0;
    while (held > 0) futex_unlock(fork_lock(--held));
    if (_IO_list_unlock) _IO_list_unlock();
    sigprocmask(SIG_SETMASK, &old, NULL);
}

// Linux 6.17 to 7.3.4 can lose private 1 GiB pages in the child. It would read zeros
// and write a broken save, so it ends here. When glibc already needs that memory in
// fork, the child crashes with all signals blocked, which ends it as well.
static void require_huge_slices(void) {
    static const char msg[] = "[FA] error: the kernel lost a 1 GiB page in fork, this child ends\n";
    if (!__atomic_load_n(&pool_is_1gb, __ATOMIC_RELAXED)) return;
    for (uint32_t s = 0; s < MAX_POOL_GB; s++) {
        if (!slice_hugetlb[s] || huge_1g_present(pool_base + ((size_t)s << 30))) continue;
        fa_write_stderr(msg, sizeof(msg) - 1);
        _exit(1);
    }
}

static void atfork_child(void) {
    require_huge_slices();
    eol_trace_in_progress = 0;
    __atomic_fetch_add(&eol_trace_owner_gen, 1ULL, __ATOMIC_RELEASE);
    scout_started = 0;
    fa_en_window_atfork_child();
    fa_en_lazy_atfork_child();
    fa_craft_atfork_child();
    memset(&cflow_stats, 0, sizeof(cflow_stats));
    memset(&cstep_stats, 0, sizeof(cstep_stats));
    memset(&citems_stats, 0, sizeof(citems_stats));
    fa_craft_mid_atfork_child();
    fa_eol_dyn_atfork_child();
    eol_sort_atfork_child();
    fa_ins_motion_atfork_child();
    memset(&ins_lab_stats, 0, sizeof(ins_lab_stats));
    fa_ac_relaxed_atfork_child();
    fa_tl_schedule_atfork_child();
    fa_agt_idle_atfork_child();
    fa_surface_phase_atfork_child();
    scout_shutting_down = 0;
    scout_shared.state = 0;
    uint32_t held = atfork_held;
    if (held == 0) return;
    sigset_t old = atfork_signals;
    atfork_held = 0;
    while (held > 0) __atomic_store_n(fork_lock(--held), 0, __ATOMIC_RELEASE);
    if (_IO_list_resetlock) _IO_list_resetlock();
    sigprocmask(SIG_SETMASK, &old, NULL);
}

typedef int (*RegisterAtforkFn)(void (*)(void), void (*)(void), void (*)(void), void *);
static RegisterAtforkFn next_register_atfork;
extern void *__dso_handle __attribute__((visibility("hidden")));

// Runs after the allocator is ready because dlvsym allocates in older glibc.
// Overlays like MangoHud replace dlsym. RTLD_NEXT then counts from the overlay and
// finds our own function, which has no version, so dlvsym never returns it.
static void register_fork_handlers(void) {
    next_register_atfork = (RegisterAtforkFn)dlvsym(RTLD_NEXT, "__register_atfork", "GLIBC_2.3.2");
    if (!next_register_atfork) return;
    next_register_atfork(atfork_prepare, atfork_parent, atfork_child, __dso_handle);
}

// pthread_atfork of every library ends up here. Ours are registered first, so glibc
// never runs a handler of another library while our locks are held.
int __register_atfork(void (*prepare)(void), void (*parent)(void), void (*child)(void), void *dso) {
    ensure_init();
    return next_register_atfork ? next_register_atfork(prepare, parent, child, dso) : ENOMEM;
}

__attribute__((constructor))
static void on_load(void) {
    tls_is_main = 1;
    ensure_init();
    // Not in ensure_init, the first malloc can come from setenv with the environment locked
    if (cfg_target_proc) {
        if (!env_flag("FA_INHERIT", 0))       unsetenv("LD_PRELOAD");
        if (!env_flag("FA_INHERIT_STATS", 0)) unsetenv("FA_STATS");
    }
    if (cfg_target_proc && wants_patches()) {
        fa_factorio_discover();
        if (cfg_phase_opt > 0) install_phase_opt();
        if (cfg_tl_phase > 0) install_tl_phase();
        if (cfg_cb_opt > 0) FA_INSTALL("CB_OPT", &cb_detour_active, install_cbm_detour());
        if (cfg_cb_opt > 0 && cfg_cb_skip > 0) FA_INSTALL("CB_SKIP", &cb_skip_active, install_cb_skip_detours());
        if (cfg_en_opt > 0 || cfg_en_sparse > 0 || cfg_en_window > 0 || cfg_en_lazy > 0) FA_INSTALL("EN_OPT", &en_detour_active, install_en_detours());
        if (cfg_surf_part > 0) FA_INSTALL("SURF_PART", &surf_detour_active, install_surf_detours());
        if (cfg_repack > 0 || cfg_scout > 0) FA_INSTALL("REPACK", &eol_detour_active, install_eol_detour());
        if (cfg_eol_opt > 0) FA_INSTALL("EOL_OPT", &eol_opt_count, install_eol_opt_detours());
        else {
            if (cfg_ins_motion > 0) ins_motion_inactive_reason = 2U;
            if (cfg_craft_mid > 0)  craft_mid_inactive_reason = 2U;
        }
        if (cfg_sp_opt > 0) FA_INSTALL("SP_OPT", &sp_opt_active, install_sp_detour());
        if (cfg_sp_chunks) FA_INSTALL("SP_CHUNKS", &sp_chunks_active, sp_chunks_active = sp_chunks_install());
        if (cfg_eol_sort > 0 && !fa_build_id_2128(exe_build_id, exe_build_id_valid)) {
            static const char msg[] = "[FA WARNING] FA_EOL_SORT is off, it needs a known build of Factorio 2.1.28\n";
            fa_write_stderr(msg, sizeof(msg) - 1);
            cfg_eol_sort = 0;
        }
        if (cfg_eol_sort == 10 && !eol_rank_ready()) cfg_eol_sort = 7;
        if (cfg_eol_sort == 10) FA_INSTALL("EOL_SORT", &eol_load_active, eol_load_active = eol_load_install());
        if (cfg_eol_sort == 10 && !eol_load_active) cfg_eol_sort = 7;
        if (cfg_ac_spawn) FA_INSTALL("AC_SPAWN", &ac_spawn_active, ac_spawn_active = ac_spawn_install());
        if (cfg_hub_counts) FA_INSTALL("HUB_COUNTS", &hub_counts_active, hub_counts_active = hub_counts_install());
        if (cfg_ins_stacks) FA_INSTALL("INS_STACKS", &ins_stacks_active, ins_stacks_active = ins_stacks_install());
        if (cfg_flow_fanout) FA_INSTALL("FLOW_FANOUT", &flow_fanout_active, flow_fanout_active = fa_flow_fanout_install());
        if (cfg_cn_opt > 0) FA_INSTALL("CN_OPT", &cn_opt_active, install_cn_detours());
        if (cfg_ln_opt > 0) FA_INSTALL("LN_OPT", &ln_opt_active, install_ln_detour());
        if (cfg_ac_opt > 0) FA_INSTALL("AC_OPT", &ac_detour_active, install_ac_detours());
        if (cfg_orbit_slots) FA_INSTALL("ORBIT_SLOTS", &orbit_active, orbit_active = orbit_install());
        if (cfg_ac_fanout) FA_INSTALL("AC_FANOUT", &acf_active, acf_active = acf_install());
        if (cfg_ac_nurbs) FA_INSTALL("AC_NURBS", &ac_nurbs_active, ac_nurbs_active = fa_acn_install(ac_nurbs_target, cfg_ac_nurbs));
        // Validate the frame before FA_AC_RELAXED=3 wraps the same function entry.
        if (cfg_ac_blend) FA_INSTALL("AC_BLEND", &ac_blend_active, ac_blend_active = fa_acb_install(ac_blend_target, cfg_ac_blend));
        if (cfg_ac_relaxed > 0) {
            if (cfg_ac_relaxed < 1 || cfg_ac_relaxed > 4) ac_relaxed_inactive_reason = 1U;
            else if (!fa_ac_relaxed.valid) ac_relaxed_inactive_reason = 2U;
            else FA_INSTALL("AC_RELAXED", &ac_relaxed_active, install_ac_relaxed_detour());
        }
        if (cfg_coloc_opt > 0) FA_INSTALL("COLOC_OPT", &coloc_detour_active, install_coloc_detours());
        if (cfg_radar_opt > 0) FA_INSTALL("RADAR_OPT", &radar_opt_active, install_radar_detour());
        if (cfg_radar_scan > 0) FA_INSTALL("RADAR_SCAN", &radar_scan_active, install_radar_scan_detour());
        if (cfg_craft_flow) FA_INSTALL("CRAFT_FLOW", &craft_flow_active, craft_flow_active = fa_craft_flow_install());
        if (cfg_craft_step) FA_INSTALL("CRAFT_STEP", &craft_step_active, craft_step_active = fa_craft_step_install());
        if (cfg_craft_items) FA_INSTALL("CRAFT_ITEMS", &craft_items_active, craft_items_active = fa_craft_items_install());
        if (cfg_craft_opt > 0) FA_INSTALL("CRAFT_OPT", &craft_opt_active, install_craft_detour());
        if (cfg_poll_quad) FA_INSTALL("POLL_QUAD", &poll_quad_active, poll_quad_active = fa_poll_quad_install());
        if (cfg_lab_slots) FA_INSTALL("LAB_SLOTS", &lab_slots_active, lab_slots_active = fa_lab_slots_install());
        if (cfg_tt_view)   FA_INSTALL("TT_VIEW",   &tt_view_active,   tt_view_active   = fa_tt_view_install());
        if (cfg_tl_front)  FA_INSTALL("TL_FRONT",  &tl_front_active,  tl_front_active  = fa_tl_front_install());
        if (cfg_pollution_prefetch && !poll_quad_active) FA_INSTALL("POLLUTION_PREFETCH", &pollution_prefetch_active, pollution_prefetch_active = fa_poll_install());
        if (cfg_chart_batch) FA_INSTALL("CHART_BATCH", &chart_batch_active, chart_batch_active = fa_chart_install());
        if (cfg_tl_seek) FA_INSTALL("TL_SEEK", &tl_seek_active, tl_seek_active = fa_tl_seek_install(tl_seek_target));
        if (cfg_tl_schedule > 0) FA_INSTALL("TL_SCHEDULE", &tl_schedule_active, install_tl_schedule_detour());
        if (cfg_agt_idle > 0) FA_INSTALL("AGT_IDLE", &agt_idle_active, install_agt_idle_detour());
        if (cfg_surface_phase > 0) FA_INSTALL("SURFACE_PHASE", &surface_phase_active, install_surface_phase_detour());
        if (cfg_stats >= 2) fa_hook_finish();
    }
    if (!func_arena_table && cfg_churn_iso == 0 && cfg_pack_21 < 2) sym_release();
    remap_exe_huge_segments();
    if (cfg_wtls && pthread_key_create(&wtls_key, wtls_flush_thread) == 0) {
        __atomic_store_n(&wtls_key_ready, 1, __ATOMIC_RELEASE);
    }
}

typedef struct {
    uint32_t refused;
    uint32_t empty_slabs;
    uint32_t empty_pages;
    uint32_t busy;
} ArenaStats;

// Inspect the available-slab heaps only at reporting time. A worker may
// still be allocating at exit, so never wait for an arena or read an
// unlocked heap that could be resized underneath us.
static ArenaStats arena_stats_snapshot(uint16_t count) {
    ArenaStats st = {0};
    st.refused = __atomic_load_n(&stat_promotion_refusals, __ATOMIC_RELAXED);
    for (uint16_t i = 0; i < count; i++) {
        Arena *a = &arenas[i];
        int unlocked = 0;
        if (!__atomic_compare_exchange_n(&a->lock, &unlocked, 1, 0,
                                         __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            st.busy++;
            continue;
        }
        for (uint32_t j = 0; j < a->avail_len; j++) {
            const PageMeta *pm = &page_metas[a->avail_heap[j]];
            if (pm->free_count == pm->num_slots) {
                st.empty_slabs++;
                st.empty_pages += pm->slab_pages;
            }
        }
        futex_unlock(&a->lock);
    }
    return st;
}

__attribute__((destructor))
static void on_exit_stats(void) {
    fa_scout_shutdown();
    fa_eol_dyn_shutdown();
    fa_en_window_shutdown();
    fa_surface_phase_shutdown();
    if ((uintptr_t)tls_wtls_ptr > 1ULL) {
        if (__atomic_load_n(&wtls_key_ready, __ATOMIC_ACQUIRE)) {
            pthread_setspecific(wtls_key, NULL);
        }
        wtls_flush_thread(tls_wtls_ptr);
    }
    if (!cfg_stats) return;
    char dbuf[1024];
    fa_discover_format_stats(dbuf, sizeof(dbuf));
    if (dbuf[0]) fa_write_stderr(dbuf, strlen(dbuf));
    if (cfg_stats >= 2 && fa_hook_nfeatures > 0U) fa_hook_write_stats();
    if (cfg_ac_opt > 0 && cfg_stats >= 2) {
        char abuf[256];
        fa_ac_format_stats(abuf, sizeof(abuf));
        if (abuf[0]) fa_write_stderr(abuf, strlen(abuf));
    }
    if (cfg_coloc_opt > 0) {
        char cbuf[512];
        fa_coloc_format_stats(cbuf, sizeof(cbuf));
        if (cbuf[0]) fa_write_stderr(cbuf, strlen(cbuf));
    }
    if (cfg_stats >= 2 && en_detour_active) {
        char ebuf[256];
        int en = snprintf(ebuf, sizeof(ebuf),
                          "[FA EN] gd_zero=%lu/%lu ud_skip=%lu/%lu\n",
                          (unsigned long)en_stat_gd_zero_blocks,
                          (unsigned long)en_stat_gd_blocks,
                          (unsigned long)en_stat_ud_skip_blocks,
                          (unsigned long)en_stat_ud_blocks);
        fa_write_stderr_sn(ebuf, sizeof(ebuf), en);
    }
    if (cfg_stats >= 2 && en_sparse_active) {
        char sbuf[512];
        fa_en_sparse_format_stats(sbuf, sizeof(sbuf));
        if (sbuf[0]) fa_write_stderr(sbuf, strlen(sbuf));
    }
    if (cfg_stats >= 2 && cfg_en_window > 0) {
        char wbuf[2048];
        fa_en_window_format_stats(wbuf, sizeof(wbuf));
        if (wbuf[0]) fa_write_stderr(wbuf, strlen(wbuf));
    }
    if (cfg_stats >= 2 && cfg_en_lazy > 0) {
        char lbuf[1024];
        fa_en_lazy_format_stats(lbuf, sizeof(lbuf));
        if (lbuf[0]) fa_write_stderr(lbuf, strlen(lbuf));
    }
    if (cfg_stats >= 2 && radar_opt_active && cfg_radar_opt == 2) {
        char rbuf[256];
        fa_radar_format_stats(rbuf, sizeof(rbuf));
        if (rbuf[0]) fa_write_stderr(rbuf, strlen(rbuf));
    }
    if (cfg_stats >= 2 && cfg_radar_queue) fa_rq_print_stats();
    if (cfg_stats >= 2 && radar_scan_active && cfg_radar_scan == 2) {
        char rsbuf[2048];
        fa_radar_scan_format_stats(rsbuf, sizeof(rsbuf));
        if (rsbuf[0]) fa_write_stderr(rsbuf, strlen(rsbuf));
    }
    if (cfg_stats >= 2 && cfg_craft_flow) fa_craft_flow_report();
    if (cfg_stats >= 2 && cfg_craft_step) fa_craft_step_report();
    if (cfg_stats >= 2 && cfg_craft_items) fa_craft_items_report();
    if (cfg_stats >= 2 && craft_opt_active && cfg_craft_opt == 2) {
        char crbuf[512];
        fa_craft_format_stats(crbuf, sizeof(crbuf));
        if (crbuf[0]) fa_write_stderr(crbuf, strlen(crbuf));
    }
    if (cfg_stats >= 2 && cfg_craft_mid > 0) {
        char cmbuf[2048];
        fa_craft_mid_format_stats(cmbuf, sizeof(cmbuf));
        if (cmbuf[0]) fa_write_stderr(cmbuf, strlen(cmbuf));
    }
    if (cfg_stats >= 2 && (phase_opt_active || cfg_phase_diag > 0)) {
        char pbuf[512];
        fa_phase_format_stats(pbuf, sizeof(pbuf));
        if (pbuf[0]) fa_write_stderr(pbuf, strlen(pbuf));
    }
    if (cfg_stats >= 2 && (tl_phase_active || cfg_tl_phase > 0)) {
        char tlpbuf[256];
        fa_tl_phase_format_stats(tlpbuf, sizeof(tlpbuf));
        if (tlpbuf[0]) fa_write_stderr(tlpbuf, strlen(tlpbuf));
    }
    if (cfg_stats >= 2 && cfg_cb_ins == 2 && cb_ins_active) {
        char ibuf[1536];
        fa_cb_ins_format_stats(ibuf, sizeof(ibuf));
        if (ibuf[0]) fa_write_stderr(ibuf, strlen(ibuf));
    }
    if (cfg_stats >= 2 && cfg_cb_skip > 0) {
        char skbuf[4096];
        fa_cb_skip_format_stats(skbuf, sizeof(skbuf));
        if (skbuf[0]) fa_write_stderr(skbuf, strlen(skbuf));
    }
    if (cfg_stats >= 2 && (eol_trace_active || cfg_eol_trace > 0)) {
        char tbuf[512];
        fa_eol_trace_format_stats(tbuf, sizeof(tbuf));
        if (tbuf[0]) fa_write_stderr(tbuf, strlen(tbuf));
    }
    if (cfg_stats >= 2 && (eol_dyn_active || cfg_eol_dyn > 0)) {
        char dybuf[1024];
        fa_eol_dyn_format_stats(dybuf, sizeof(dybuf));
        if (dybuf[0]) fa_write_stderr(dybuf, strlen(dybuf));
    }
    if (cfg_stats >= 2 && cfg_ins_lab) fa_ins_lab_report();
    if (cfg_stats >= 2 && cfg_ins_motion > 0) {
        char imbuf[2048];
        fa_ins_motion_format_stats(imbuf, sizeof(imbuf));
        if (imbuf[0]) fa_write_stderr(imbuf, strlen(imbuf));
    }
    if (cfg_stats >= 2 && cfg_ac_blend) fa_acb_report();
    if (cfg_eol_pred == 2) eol_pred_report();
    if (cfg_stats >= 2 && cfg_sp_chunks) sp_chunks_report();
    if (cfg_stats >= 2 && cfg_ac_spawn) ac_spawn_report();
    if (cfg_stats >= 2 && cfg_hub_counts) hub_counts_report();
    if (cfg_stats >= 2 && cfg_ins_stacks) ins_stacks_report();
    if (cfg_stats >= 2 && cfg_flow_fanout) fa_flow_fanout_report();
    if (cfg_stats >= 2 && cfg_orbit_slots) orbit_report();
    if (cfg_stats >= 2 && cfg_ac_fanout) acf_report();
    if (cfg_stats >= 2 && cfg_ac_nurbs) fa_acn_report();
    if (cfg_stats >= 2 && cfg_ac_relaxed > 0) {
        char acrbuf[4096];
        fa_ac_relaxed_format_stats(acrbuf, sizeof(acrbuf));
        if (acrbuf[0]) fa_write_stderr(acrbuf, strlen(acrbuf));
    }
    if (cfg_stats >= 2 && cfg_poll_quad) fa_poll_quad_report();
    if (cfg_stats >= 2 && cfg_lab_slots) fa_lab_slots_report();
    if (cfg_stats >= 2 && cfg_tt_view)   fa_tt_view_report();
    if (cfg_stats >= 2 && cfg_tl_front)  fa_tl_front_report();
    if (cfg_stats >= 2 && cfg_pollution_prefetch) fa_poll_report();
    if (cfg_stats >= 2 && cfg_chart_batch) fa_chart_report();
    if (cfg_stats >= 2 && cfg_tl_seek) fa_tl_seek_report();
    if (cfg_stats >= 2 && cfg_tl_schedule > 0) {
        char tlbuf[4096];
        fa_tl_schedule_format_stats(tlbuf, sizeof(tlbuf));
        if (tlbuf[0]) fa_write_stderr(tlbuf, strlen(tlbuf));
    }
    if (cfg_stats >= 2 && cfg_agt_idle > 0) {
        char agbuf[4096];
        fa_agt_idle_format_stats(agbuf, sizeof(agbuf));
        if (agbuf[0]) fa_write_stderr(agbuf, strlen(agbuf));
    }
    if (cfg_stats >= 2 && cfg_surface_phase > 0) {
        char sphbuf[4096];
        fa_surface_phase_format_stats(sphbuf, sizeof(sphbuf));
        if (sphbuf[0]) fa_write_stderr(sphbuf, strlen(sphbuf));
    }
    int is_1gb = __atomic_load_n(&pool_is_1gb, __ATOMIC_RELAXED);
    size_t hbytes = __atomic_load_n(&pool_huge_bytes, __ATOMIC_RELAXED);
    size_t psize = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    uint32_t ppeak = __atomic_load_n(&pool_peak_pages, __ATOMIC_RELAXED);
    uint32_t phw = __atomic_load_n(&pool_high_water, __ATOMIC_RELAXED);
    size_t mbump = __atomic_load_n(&meta_bump, __ATOMIC_ACQUIRE);
    uint16_t na = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);

    char buf[2560];
    int pos = snprintf(buf, sizeof(buf),
        "\n[FA] huge: %.1f GiB (%s) / %.1f GiB virtual | peak-live: %.1f MiB | high-water: %.1f MiB | meta: %.1f MiB | arenas: %u/%u | wrap-misses: %u | "
        "flags: lazy=%d a64=%d odd64=%d pcsh=%d ckb=%d ecol=%d hyst=%d wtls=%d nf=%d sym=%d(%u funcs) htext=%d(%.0fM) cb=%d(b=%d,%d/%d/%d,on=%d) cbw=%d(state=0x%x) cb_ins=%d(on=%d) cbsk=%d(on=%d) all=%d rel=%d en=%d(on=%d,enp=%d) ensp=%d(on=%d,th=%d) enw=%d(on=%d) enlz=%d(on=%d) surf=%d(on=%d,n=%u) p21=%d churn=%d(n=%u,z1=%u) repack=%d(on=%d,n=%lu,sk=%lu/%lu) scout=%d(on=%d,cpu=%d,w=%lu,e=%lu,rs=%lu) eol=%d eol_opt=%d(n=%d,m=0x%x) eolw=%d(on=%d) insm=%d(on=%d) ins_lab=%d(on=%d) ac_rel=%d(on=%d) acb=%d(on=%d) acn=%d(on=%d) acf=%d(on=%d) orbit=%d(on=%d) eol_tr=%d(on=%d) eols=%d(on=%d,p=%d) sp=%d(on=%d) cn=%d(on=%d) ln=%d(on=%d) radar=%d(on=%d) rscan=%d(on=%d) rq=%d(on=%d) chart=%d(on=%d) pollpf=%d(on=%d) craft=%d(on=%d) craft_flow=%d(on=%d) craft_step=%d(on=%d) craft_items=%d(on=%d) cmid=%d(on=0x%x) phase=%d(on=%d,ph=%u,pf=%d) tl_ph=%d(on=%d,ph=%u,n=%u) tl_seek=%d(on=%d) tl_s=%d(on=%d) agt_i=%d(on=%d) sph=%d(on=%d,ac=%d,t=%d) eolp=%d(on=%d) ac_spawn=%d(on=%d) ins_stacks=%d(on=%d) cb_prep=%d hubc=%d(on=%d) flowf=%d(on=%d) pollq=%d(on=%d) lab_sl=%d(on=%d) tt_vw=%d(on=%d) tl_fr=%d(on=%d)\n",
        (double)(is_1gb ? hbytes : psize) / (1024.0 * 1024.0 * 1024.0),
        is_1gb ? "1GiB hugetlb" : "2MiB THP",
        (double)psize / (1024.0 * 1024.0 * 1024.0),
        (double)ppeak * 0.0625,
        (double)phw * 0.0625,
        (double)mbump / (1024.0 * 1024.0),
        na, MAX_ARENAS,
        __atomic_load_n(&stat_wrap_misses, __ATOMIC_RELAXED),
        cfg_lazy, cfg_align64, cfg_odd64, cfg_pc_shift, cfg_color_kb,
        cfg_even_color, cfg_recycle_hyst, cfg_wtls, cfg_next_fit,
        cfg_sym, sym_count,
        cfg_huge_text, (double)huge_text_bytes / (1024.0 * 1024.0),
        cfg_cb_opt, cfg_cb_batch, cfg_cb_d1, cfg_cb_d2, cfg_cb_d3, cb_detour_active,
        cb_write_active, fa_cbm.goocb_state_off, cfg_cb_ins, cb_ins_active, cfg_cb_skip, cb_skip_active, cfg_all_opt, cfg_relaxed, cfg_en_opt, en_detour_active, en_prod_active,
        cfg_en_sparse, en_sparse_active, cfg_en_sparse_thresh,
        cfg_en_window, en_window_active,
        cfg_en_lazy, en_lazy_active,
        cfg_surf_part, surf_detour_active, surf_stat_surfaces,
        cfg_pack_21, cfg_churn_iso, stat_churn_arenas, zone1_start_page,
        cfg_repack, repack_active, (unsigned long)repack_stat_done,
        (unsigned long)repack_stat_skipped_item, (unsigned long)repack_stat_skipped_owner,
        cfg_scout, scout_active, scout_pinned_cpu,
        (unsigned long)scout_stat_walks, (unsigned long)scout_stat_ents,
        (unsigned long)scout_stat_resyncs, eol_detour_active,
        cfg_eol_opt, eol_opt_count, (unsigned)cfg_eol_mask,
        cfg_eol_win, eol_win_active,
        cfg_ins_motion, ins_motion_active, cfg_ins_lab, ins_lab_active,
        cfg_ac_relaxed, ac_relaxed_active,
        cfg_ac_blend, ac_blend_active,
        cfg_ac_nurbs, ac_nurbs_active,
        cfg_ac_fanout, acf_active,
        cfg_orbit_slots, orbit_active,
        cfg_eol_trace, eol_trace_active,
        cfg_eol_sort, eol_sort_active, cfg_eol_sort_period,
        cfg_sp_opt, sp_opt_active,
        cfg_cn_opt, cn_opt_active,
        cfg_ln_opt, ln_opt_active,
        cfg_radar_opt, radar_opt_active,
        cfg_radar_scan, radar_scan_active, cfg_radar_queue, radar_queue_active,
        cfg_chart_batch, chart_batch_active,
        cfg_pollution_prefetch, pollution_prefetch_active,
        cfg_craft_opt, craft_opt_active,
        cfg_craft_flow, craft_flow_active,
        cfg_craft_step, craft_step_active,
        cfg_craft_items, craft_items_active,
        cfg_craft_mid, (unsigned)craft_mid_active_mask,
        cfg_phase_opt, phase_opt_active, (unsigned)phase_opt_bytes, cfg_phase_eol_pf,
        cfg_tl_phase, tl_phase_active, (unsigned)tl_phase_bytes, (unsigned)fa_tl_phase.site_count,
        cfg_tl_seek, tl_seek_active,
        cfg_tl_schedule, tl_schedule_active,
        cfg_agt_idle, agt_idle_active,
        cfg_surface_phase, surface_phase_active, surface_ac_active, cfg_surface_threads,
        cfg_eol_pred, eol_pred_active, cfg_ac_spawn, ac_spawn_active, cfg_ins_stacks, ins_stacks_active, cfg_cb_prep, cfg_hub_counts, hub_counts_active, cfg_flow_fanout, flow_fanout_active, cfg_poll_quad, poll_quad_active, cfg_lab_slots, lab_slots_active, cfg_tt_view, tt_view_active, cfg_tl_front, tl_front_active);

    fa_write_stderr_sn(buf, sizeof(buf), pos);

    ArenaStats ast = arena_stats_snapshot(na);
    pos = snprintf(buf, sizeof(buf),
                   "[FA ARENAS] refused=%u empty_slabs=%u empty_KiB=%llu busy=%u\n",
                   ast.refused, ast.empty_slabs, ast.empty_pages * (PAGE_SIZE >> 10), ast.busy);
    fa_write_stderr_sn(buf, sizeof(buf), pos);

    int max_show = (cfg_stats >= 2) ? 128 : 25;
    uint16_t top[128];
    int top_n = 0;
    for (uint16_t a = 0; a < na; a++) {
        uint32_t pk_pages = __atomic_load_n(&arenas[a].peak_pages, __ATOMIC_RELAXED);
        if (pk_pages == 0) continue;
        int ins;
        if (cfg_stats >= 2 && pk_pages < 4U) continue;
        if (top_n == max_show) {
            if (pk_pages <= __atomic_load_n(&arenas[top[max_show - 1]].peak_pages, __ATOMIC_RELAXED)) continue;
            ins = max_show - 1;
        } else {
            ins = top_n++;
        }
        while (ins > 0 && pk_pages > __atomic_load_n(&arenas[top[ins - 1]].peak_pages, __ATOMIC_RELAXED)) {
            top[ins] = top[ins - 1];
            ins--;
        }
        top[ins] = a;
    }
    for (int i = 0; i < top_n; i++) {
        Arena *a = &arenas[top[i]];
        double pk_mib   = (double)__atomic_load_n(&a->peak_pages, __ATOMIC_RELAXED) * 0.0625;
        double live_mib = (double)__atomic_load_n(&a->live_pages, __ATOMIC_RELAXED) * 0.0625;
        uintptr_t rel_pc = a->caller_pc;
        if (exe_load_bias && rel_pc >= exe_load_bias && rel_pc < exe_load_bias + (256ULL << 20)) {
            rel_pc -= exe_load_bias;
        }
        int n = snprintf(buf, sizeof(buf),
            "  #%2d slot=%5u B | peak=%6.1f MiB (end=%5.1f MiB) | %s pc=0x%lx\n",
            i + 1, a->slot_size, pk_mib, live_mib,
            a->is_nursery ? "nursery" : "dedic  ", (unsigned long)rel_pc);
        fa_write_stderr_sn(buf, sizeof(buf), n);
    }
}

// ============================================================================
// Call-Site Lookup & Automatic Promotion
// ============================================================================
static int is_antialias_256_sym(const char *name) {
    if (!name) return 0;
    return strstr(name, "8Asteroid") != NULL || strstr(name, "12LogisticCell") != NULL;
}

static int is_churn_sym(const char *name) {
    if (!name) return 0;
    static const char *const kChurn[] = {
        "8Asteroid", "10Projectile", "17AsteroidCollector6update",
        "14ItemSpoilQueue", "_Rb_tree", "12CompactDeque",
        "9Explosion", "8Particle", "Smoke", "4Beam", "11FluidStream"
    };
    for (size_t i = 0; i < sizeof(kChurn) / sizeof(kChurn[0]); i++) {
        if (strstr(name, kChurn[i]) != NULL) return 1;
    }
    return 0;
}

static inline uint16_t lookup_or_promote_arena(int bclass, uintptr_t caller) {
    if (cfg_promote <= 0 || !pc_table) return nursery_arena[bclass];

    int use_sym = (func_arena_table != NULL);
    uintptr_t bucket_pc = use_sym ? caller : (cfg_pc_shift ? (caller >> cfg_pc_shift) : caller);
    uint8_t stag = 0;
    if (__builtin_expect(cfg_surf_part > 0 && tls_surface_tag != 0, 0)) {
        uint32_t min_sz = (cfg_surf_part == 2) ? 240U : 64U;
        if (class_slots[bclass] >= min_sz &&
            __atomic_load_n(&next_arena, __ATOMIC_RELAXED) < MAX_ARENAS - 512U) {
            stag = tls_surface_tag;
        }
    }
    uint64_t key = ((uint64_t)stag << 56) |
                   (((uint64_t)(uint32_t)(bclass + 1)) << 48) |
                   ((uint64_t)bucket_pc & 0x0000FFFFFFFFFFFFULL);
    uint64_t h64 = hash64(key);
    uint32_t tidx = (uint32_t)(h64 & (TLS_PC_CACHE_SIZE - 1));
    if (__builtin_expect(tls_pc_cache[tidx].key == key, 1)) {
        return tls_pc_cache[tidx].arena_id;
    }

    // Medium classes (> 1024 B) hold 8-64x more bytes per object, so promote 4x sooner
    uint32_t thresh = (class_slots[bclass] > 1024U)
                        ? ((uint32_t)cfg_promote >> 2)
                        : (uint32_t)cfg_promote;
    if (thresh < 2U) thresh = 2U;

    uint32_t idx = (uint32_t)(h64 & (PC_TABLE_SIZE - 1));
    int hit_counted = 0;

    // Fast lock-free read probe for already-registered sites
    for (uint32_t pr = 0; pr < 16; pr++) {
        uint64_t k = __atomic_load_n(&pc_table[idx].key, __ATOMIC_ACQUIRE);
        if (__builtin_expect(k == key, 1)) {
            uint16_t aid = __atomic_load_n(&pc_table[idx].arena_id, __ATOMIC_ACQUIRE);
            if (__builtin_expect(aid != 0xFFFFU, 1)) {
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = aid;
                return aid;
            }
            uint32_t h = __atomic_add_fetch(&pc_table[idx].hits, 1U, __ATOMIC_RELAXED);
            hit_counted = 1;
            if (__builtin_expect(h < thresh, 1)) return nursery_arena[bclass];
            break; // Ready to promote under pc_lock
        }
        if (k == 0) break;
        idx = (idx + 1U) & (PC_TABLE_SIZE - 1);
    }

    futex_lock(&pc_lock);
    idx = (uint32_t)(h64 & (PC_TABLE_SIZE - 1));
    for (uint32_t pr = 0; pr < 64; pr++) {
        uint64_t k = pc_table[idx].key;
        if (k == key) {
            if (pc_table[idx].arena_id != 0xFFFFU) {
                uint16_t aid = pc_table[idx].arena_id;
                futex_unlock(&pc_lock);
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = aid;
                return aid;
            }
            uint32_t h = hit_counted
                             ? __atomic_load_n(&pc_table[idx].hits, __ATOMIC_RELAXED)
                             : __atomic_add_fetch(&pc_table[idx].hits, 1U, __ATOMIC_RELAXED);
            if (h >= thresh) {
                uint16_t aid = 0xFFFFU;
                uint64_t fkey = 0;
                const SymEntry *se = use_sym ? sym_lookup(caller) : NULL;
                if (se) {
                    fkey = ((uint64_t)stag << 56) |
                           (((uint64_t)(uint32_t)(bclass + 1)) << 48) |
                           (se->start & 0x0000FFFFFFFFFFFFULL);
                    aid = func_arena_find(fkey);
                }
                if (aid == 0xFFFFU && next_arena < MAX_ARENAS) {
                    aid = next_arena;
                    uint32_t slot_sz = class_slots[bclass];
                    const char *sname = se ? sym_name_at(se->name_off) : NULL;
                    if (cfg_pack_21 >= 2 && slot_sz == 256U && is_antialias_256_sym(sname)) {
                        slot_sz = 320U;
                    }
                    init_arena(aid, (uint8_t)bclass, slot_sz, caller, 0);
                    if (cfg_churn_iso > 0 && is_churn_sym(sname)) {
                        arena_is_churn[aid] = 1;
                        __atomic_fetch_add(&stat_churn_arenas, 1U, __ATOMIC_RELAXED);
                    }
                    if (fkey) func_arena_insert(fkey, aid);
                    __atomic_store_n(&next_arena, (uint16_t)(aid + 1U), __ATOMIC_RELEASE);
                }
                if (aid != 0xFFFFU) {
                    __atomic_store_n(&pc_table[idx].arena_id, aid, __ATOMIC_RELEASE);
                    futex_unlock(&pc_lock);
                    tls_pc_cache[tidx].key = key;
                    tls_pc_cache[tidx].arena_id = aid;
                    return aid;
                }
                // Only a failed promotion reaches here. Pin under pc_lock so
                // later requests for the same key cannot count it again.
                __atomic_fetch_add(&stat_promotion_refusals, 1U, __ATOMIC_RELAXED);
                __atomic_store_n(&pc_table[idx].arena_id, nursery_arena[bclass], __ATOMIC_RELEASE);
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = nursery_arena[bclass];
            }
            futex_unlock(&pc_lock);
            return nursery_arena[bclass];
        }
        if (k == 0) {
            pc_table[idx].hits = 1U;
            pc_table[idx].arena_id = 0xFFFFU;
            __atomic_store_n(&pc_table[idx].key, key, __ATOMIC_RELEASE);
            futex_unlock(&pc_lock);
            return nursery_arena[bclass];
        }
        idx = (idx + 1U) & (PC_TABLE_SIZE - 1);
    }
    futex_unlock(&pc_lock);
    return nursery_arena[bclass];
}

static void *arena_alloc_aligned(uint16_t aid, size_t req_size, int zero, size_t align) {
    if (__builtin_expect(cfg_wtls && !tls_is_main, 0)) {
        WtlsCache *wc = tls_wtls_ptr;
        if ((uintptr_t)wc > 1ULL) {
            WtlsBucket *bk = &wc->b[aid & (WTLS_BUCKETS - 1)];
            if (__builtin_expect(bk->count > 0 && bk->arena_id == aid, 1)) {
                void *p = bk->ptrs[--bk->count];
                if (zero) memset(p, 0, req_size);
                return p;
            }
        }
    }

    Arena *a = &arenas[aid];
    futex_lock(&a->lock);

    int is_churn = (cfg_churn_iso > 0) && arena_is_churn[aid];
    uint32_t pidx;
    if (__builtin_expect(a->avail_len == 0, 0)) {
        uint32_t spages = a->min_slab_pages;
        if (cfg_geom_slab > 0 && !a->is_nursery) {
            uint32_t max_p = is_churn ? 4U : ((cfg_geom_slab >= 2) ? 32U : 16U);
            uint32_t shift = (a->slabs_minted < 5U) ? a->slabs_minted : 5U;
            spages <<= shift;
            if (spages > max_p) spages = max_p;
        }
        uint32_t min_pg = is_churn ? zone1_start_page : 0U;
        int32_t np = pool_alloc_pages_from(spages, min_pg, NULL);
        if (__builtin_expect(np < 0 && spages > a->min_slab_pages, 0)) {
            spages = a->min_slab_pages;
            np = pool_alloc_pages_from(spages, min_pg, NULL);
        }
        if (__builtin_expect(np < 0, 0)) {
            futex_unlock(&a->lock);
            return os_fallback_alloc(req_size, align, zero);
        }
        pidx = (uint32_t)np;
        size_t slab_bytes = (size_t)spages << PAGE_SHIFT;
        size_t phase = a->slot_phase;
        if (__builtin_expect(phase >= slab_bytes || slab_bytes - phase < a->slot_size, 0)) {
            futex_unlock(&a->lock);
            pool_free_pages(pidx, spages);
            return os_fallback_alloc(req_size, align, zero);
        }
        size_t avail_bytes = slab_bytes - phase;
        int want_ckb = (!a->no_color && cfg_color_kb > 0 && spages >= 8U);
        if (want_ckb && cfg_even_color) {
            // Odd-64B classes (>= 192 B) already sweep all L1d/L2 sets naturally;
            // only reserve coloring slack for even-64B / small classes (<= 160 B, 256 B, 384 B).
            uint32_t s = a->slot_size;
            int is_odd64 = (s >= 192U) && ((s & 63U) == 0) && (((s >> 6) & 1U) == 1U);
            if (is_odd64) want_ckb = 0;
        }
        size_t min_slack = want_ckb ? ((size_t)cfg_color_kb << 10) : 0ULL;
        size_t max_slack = (avail_bytes >> 4) & ~63ULL;
        if (max_slack > avail_bytes - a->slot_size) {
            max_slack = (avail_bytes - a->slot_size) & ~63ULL;
        }
        if (min_slack > max_slack) min_slack = max_slack;

        uint32_t nslots = (uint32_t)((avail_bytes - min_slack) / a->slot_size);
        if (__builtin_expect(nslots == 0U, 0)) {
            futex_unlock(&a->lock);
            pool_free_pages(pidx, spages);
            return os_fallback_alloc(req_size, align, zero);
        }
        size_t tail_slack = avail_bytes - (size_t)nslots * a->slot_size;

        size_t color_off = 0;
        if (!a->no_color && cfg_slack_col && tail_slack >= 64ULL) {
            size_t max_lines = tail_slack >> 6;
            size_t bias_lines = ((size_t)UINT16_MAX - phase) >> 6;
            if (max_lines > bias_lines) max_lines = bias_lines;
            if (max_lines > 1023ULL) max_lines = 1023ULL;
            uint32_t seq = a->color_seq++;
            color_off = (size_t)(((seq * 29U) % ((uint32_t)max_lines + 1U)) << 6);
        }
        size_t bias_sz = color_off + phase;
        if (__builtin_expect(bias_sz > UINT16_MAX ||
                             bias_sz + (size_t)nslots * a->slot_size > slab_bytes, 0)) {
            futex_unlock(&a->lock);
            pool_free_pages(pidx, spages);
            return os_fallback_alloc(req_size, align, zero);
        }
        uint16_t bias = (uint16_t)bias_sz;

        uint32_t full_w = nslots >> 6;
        uint32_t rem_b  = nslots & 63U;
        uint32_t nwords = full_w + (rem_b ? 1U : 0U);

        PageMeta *pm = &page_metas[pidx];
        uint64_t bm_cap = pm->bm ? pm->bm[-1] : 0ULL;
        if (!pm->bm || bm_cap < nwords) {
            uint64_t *old_raw = pm->bm ? (pm->bm - 1) : NULL;
            size_t got_bytes = 0;
            uint64_t *raw = (uint64_t *)meta_alloc((size_t)(nwords + 1U) * sizeof(uint64_t), &got_bytes);
            if (__builtin_expect(!raw, 0)) {
                futex_unlock(&a->lock);
                pool_free_pages(pidx, spages);
                return os_fallback_alloc(req_size, align, zero);
            }
            raw[0] = (got_bytes / sizeof(uint64_t)) - 1ULL;
            pm->bm = raw + 1;
            if (old_raw) {
                meta_free(old_raw, (size_t)(bm_cap + 1ULL) * sizeof(uint64_t));
            }
        }
        for (uint32_t i = 0; i < full_w; i++) pm->bm[i] = ~0ULL;
        if (rem_b) pm->bm[full_w] = (1ULL << rem_b) - 1ULL;

        pm->head_page  = pidx;
        pm->num_slots  = nslots;
        pm->free_count = nslots;
        pm->heap_pos   = 0xFFFFFFFFU;
        pm->base_bias  = bias;
        pm->hint_word  = 0;
        pm->arena_id   = aid;
        pm->slab_pages = (uint8_t)spages;

        for (uint32_t k = 1; k < spages; k++) {
            page_metas[pidx + k].head_page = pidx;
            __atomic_store_n(&page_metas[pidx + k].kind, KIND_SLAB_TAIL, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&pm->kind, KIND_SLAB_HEAD, __ATOMIC_RELEASE);

        arena_heap_push(a, pidx);
        if (a->slabs_minted < 5U) a->slabs_minted++;
        a->live_pages += spages;
        if (a->live_pages > a->peak_pages) a->peak_pages = a->live_pages;
    } else {
        pidx = a->avail_heap[0];
        // Stay on the slab of the previous allocation while it has room.
        // cur_pidx is reset under the arena lock once that slab empties, so it is always ours
        if (cfg_next_fit && !(cfg_churn_iso >= 2 && is_churn) && a->cur_pidx != 0xFFFFFFFFU) {
            PageMeta *cm = &page_metas[a->cur_pidx];
            if (cm->free_count > 0U) pidx = a->cur_pidx;
        }
    }

    PageMeta *pm = &page_metas[pidx];
    uint64_t *bm = pm->bm;
    uint32_t nw = (pm->num_slots + 63U) >> 6;
    uint32_t w, b;
    if (cfg_next_fit && pidx == a->cur_pidx) {
        // Continue after the previous slot and wrap around
        uint32_t s0 = a->cur_slot + 1U;
        if (s0 >= pm->num_slots) s0 = 0;
        w = s0 >> 6;
        uint64_t bits = bm[w] & (~0ULL << (s0 & 63U));
        uint32_t steps = 0;
        while (!bits) {
            if (__builtin_expect(++steps > nw, 0)) {
                futex_unlock(&a->lock);
                abort();
            }
            if (++w >= nw) w = 0;
            bits = bm[w];
        }
        b = (uint32_t)__builtin_ctzll(bits);
        uint64_t left = bm[w] & ~(1ULL << b);
        __atomic_store_n(&bm[w], left, __ATOMIC_RELAXED);
        if (w == pm->hint_word && left == 0) pm->hint_word = (uint16_t)(w + 1U);
    } else {
        w = pm->hint_word;
        while (w < nw && bm[w] == 0) w++;
        if (__builtin_expect(w >= nw, 0)) {
            futex_unlock(&a->lock);
            abort();
        }
        uint64_t bits = bm[w];
        b = (uint32_t)__builtin_ctzll(bits);
        uint64_t left = bits & (bits - 1ULL);
        __atomic_store_n(&bm[w], left, __ATOMIC_RELAXED);
        pm->hint_word = (uint16_t)(left ? w : (w + 1U));
    }
    a->cur_pidx = pidx;
    a->cur_slot = (w << 6) + b;
    if (--pm->free_count == 0) {
        arena_heap_remove(a, pidx);
    }

    size_t ssz = a->slot_size;
    size_t bias = pm->base_bias;
    futex_unlock(&a->lock);

    uint32_t slot = (w << 6) + b;
    void *p = pool_base + ((size_t)pidx << PAGE_SHIFT) + bias + (size_t)slot * ssz;
    if (zero) memset(p, 0, req_size);
    return p;
}

static inline void *arena_alloc(uint16_t aid, size_t req_size, int zero) {
    return arena_alloc_aligned(aid, req_size, zero, 16);
}

static inline int pick_base_class(size_t size) {
    if (__builtin_expect(size <= 32832ULL, 1)) {
        if (class_8b == 0 && size <= 8ULL) return 0;
        uint8_t c = size_lut[(size + 15ULL) >> 4];
        return (c == 0xFF) ? -1 : (int)c;
    }
    return -1;
}

static inline void *dispatch_alloc(size_t size, int zero, uintptr_t caller) {
    if (__builtin_expect(!ensure_init(), 0)) return os_fallback_alloc(size, 16, zero);
    if (__builtin_expect(size > (1ULL << 46), 0)) { errno = ENOMEM; return NULL; }
    if (__builtin_expect(size == 0, 0)) size = 1;
    if (__builtin_expect(tls_coloc.active, 0)) {
        void *fp = fused_alloc_slow(size, zero, caller);
        if (fp) return fp;
    }
    if (__builtin_expect(phase_inserter_arena != 0xFFFFU && size == fa_phase.req_size, 0)) {
        int is_loader = (caller == fa_phase.loader_ret_pc);
        int is_create = (fa_phase.create_ret_pc && caller == fa_phase.create_ret_pc);
        if (is_loader || is_create) {
            void *p = arena_alloc(phase_inserter_arena, size, zero);
            if (__builtin_expect(cfg_stats >= 2 && p != NULL, 0)) {
                if (is_loader) __atomic_fetch_add(&phase_stat_loader_allocs, 1ULL, __ATOMIC_RELAXED);
                else           __atomic_fetch_add(&phase_stat_create_allocs, 1ULL, __ATOMIC_RELAXED);
                __atomic_fetch_add(&phase_stat_alloc_mod64[fa_phase_mod64_bucket((uintptr_t)p)], 1ULL, __ATOMIC_RELAXED);
            }
            return p;
        }
    }
    uint16_t tl_aid = __atomic_load_n(&tl_phase_arena, __ATOMIC_ACQUIRE);
    if (__builtin_expect(tl_aid != 0xFFFFU && size == FA_TL_REQ_SIZE, 0)) {
        if (fa_tl_phase_match_caller(caller)) {
            void *p = arena_alloc(tl_aid, size, zero);
            if (__builtin_expect(cfg_stats >= 2 && p != NULL, 0)) {
                __atomic_fetch_add(&tl_phase_stat_allocs, 1ULL, __ATOMIC_RELAXED);
                __atomic_fetch_add(&tl_phase_stat_mod64[fa_phase_mod64_bucket((uintptr_t)p)], 1ULL, __ATOMIC_RELAXED);
            }
            return p;
        }
    }
    int bclass = pick_base_class(size);
    if (__builtin_expect(bclass < 0, 0)) {
        return large_span_alloc(size, 16, zero);
    }
    uint16_t aid = lookup_or_promote_arena(bclass, caller);
    return arena_alloc(aid, size, zero);
}

static inline void *dispatch_aligned_alloc(size_t align, size_t size, uintptr_t caller) {
    int ready = ensure_init();
    if (__builtin_expect(align == 0 || (align & (align - 1ULL)) != 0 || align > (1ULL << 30), 0)) {
        errno = EINVAL;
        return NULL;
    }
    if (__builtin_expect(!ready, 0)) return os_fallback_alloc(size, align, 0);
    if (__builtin_expect(size > (1ULL << 46), 0)) { errno = ENOMEM; return NULL; }
    if (__builtin_expect(size == 0, 0)) size = 1;
    if (align <= 16ULL) {
        if (align > 8ULL && size <= 8ULL) size = 16ULL;
        return dispatch_alloc(size, 0, caller);
    }
    // Any slot_size that is a multiple of `align` (with align <= 64) is naturally aligned
    // because pool_base, PAGE_SIZE (64 KiB), and base_bias (64 B) are all >= 64B-aligned!
    if (align <= 64ULL && size <= 32832ULL) {
        size_t rsz = (size + align - 1ULL) & ~(align - 1ULL);
        int bclass = pick_base_class(rsz);
        while (bclass >= 0 && (uint32_t)bclass < num_classes) {
            if ((class_slots[bclass] & (align - 1ULL)) == 0) {
                uint16_t aid = lookup_or_promote_arena(bclass, caller);
                return arena_alloc_aligned(aid, size, 0, align);
            }
            bclass++;
        }
    }
    if (align > 64ULL && align <= 32768ULL && size <= 32768ULL) {
        size_t req = (size > align) ? size : align;
        uint32_t lg = 64U - (uint32_t)__builtin_clzll(req - 1ULL);
        return arena_alloc_aligned((uint16_t)(first_aligned_arena + lg - 7U), size, 0, align);
    }
    return large_span_alloc(size, align, 0);
}

static void arena_free_direct(uintptr_t off, uint32_t pidx, uint32_t head, PageMeta *pm) {
    uint16_t aid = __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE);
    if (__builtin_expect(aid >= MAX_ARENAS, 0)) abort();
    Arena *a = &arenas[aid];
    int recycle = 0;
    uint32_t spages = 0;

    futex_lock(&a->lock);
    uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
    if (__builtin_expect((pkind != KIND_SLAB_HEAD && pkind != KIND_SLAB_TAIL) ||
                         page_metas[pidx].head_page != head ||
                         __atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD ||
                         pm->arena_id != aid, 0)) {
        futex_unlock(&a->lock);
        abort();
    }
    spages = pm->slab_pages;
    uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
    if (__builtin_expect(off < slab_data_off, 0)) {
        futex_unlock(&a->lock);
        abort();
    }
    uintptr_t coff = off - slab_data_off;
    uint32_t slot = (uint32_t)(((uint64_t)coff * a->magic_mul) >> 40);
    if (__builtin_expect(slot >= pm->num_slots || (size_t)slot * a->slot_size != coff, 0)) {
        futex_unlock(&a->lock);
        abort();
    }
    uint32_t w = slot >> 6;
    uint32_t b = slot & 63U;
    uint64_t mask = 1ULL << b;
    uint64_t word = pm->bm[w];
    if (__builtin_expect((word & mask) != 0, 0)) {
        futex_unlock(&a->lock);
        abort();
    }
    __atomic_store_n(&pm->bm[w], word | mask, __ATOMIC_RELAXED);
    if (w < pm->hint_word) pm->hint_word = (uint16_t)w;
    uint32_t fc = ++pm->free_count;
    if (fc == 1U) {
        arena_heap_push(a, head);
    }
    // An empty slab restarts at slot 0, and a recycled one must not stay the cursor
    if (fc == pm->num_slots && a->cur_pidx == head) a->cur_pidx = 0xFFFFFFFFU;
    // Recycle completely empty slabs back to the lowest-address global page pool.
    // With cfg_recycle_hyst=1, retain a single initial slab of small scratch arenas
    // (peak_pages <= min_slab_pages) so 0->1->0 scratch arenas never thrash pool_lock + bitmap refills,
    // while arenas that grew larger still recycle 100% back to the pool.
    int can_recycle_last = (cfg_churn_iso >= 2 && arena_is_churn[aid]) ||
                           (cfg_full_recycle && !a->is_nursery && pm->num_slots >= 32U &&
                            (!cfg_recycle_hyst || a->peak_pages > a->min_slab_pages));
    if (fc == pm->num_slots && (a->avail_len > 1U || can_recycle_last)) {
        arena_heap_remove(a, head);
        a->live_pages -= spages;
        if (a->live_pages == 0) a->slabs_minted = 0;
        for (uint32_t k = 0; k < spages; k++) {
            __atomic_store_n(&page_metas[head + k].kind, KIND_FREE, __ATOMIC_RELEASE);
        }
        recycle = 1;
    }
    futex_unlock(&a->lock);

    if (recycle) {
        pool_free_pages(head, spages);
    }
}

// Keeps a small block in the magazine of a worker thread. Returns 0 when it belongs
// back in its arena. Not inlined, otherwise free saves registers on the main thread too.
__attribute__((noinline))
static int wtls_free(void *p, uintptr_t off, uint32_t head, const PageMeta *pm) {
    if (__builtin_expect(__atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD, 0)) abort();
    uint16_t aid = __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE);
    if (__builtin_expect(aid >= MAX_ARENAS, 0)) abort();
    uint32_t ssz = arenas[aid].slot_size;
    if (ssz > 8256U) return 0;
    WtlsCache *wc = wtls_get_or_init();
    if (__builtin_expect(wc == NULL, 0)) return 0;

    uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
    if (__builtin_expect(off < slab_data_off, 0)) abort();
    uintptr_t coff = off - slab_data_off;
    uint32_t slot = (uint32_t)(((uint64_t)coff * arenas[aid].magic_mul) >> 40);
    if (__builtin_expect(slot >= pm->num_slots || (size_t)slot * ssz != coff, 0)) abort();
    // Another thread freed this slot already, two owners would get it
    uint64_t word = __atomic_load_n(&pm->bm[slot >> 6], __ATOMIC_RELAXED);
    if (__builtin_expect((word >> (slot & 63U)) & 1U, 0)) abort();

    WtlsBucket *bk = &wc->b[aid & (WTLS_BUCKETS - 1)];
    if (bk->count == 0) {
        bk->arena_id = aid;
        bk->ptrs[0] = p;
        bk->count = 1;
        return 1;
    }
    if (bk->arena_id != aid) return 0;
    for (uint16_t j = 0; j < bk->count; j++) {
        if (__builtin_expect(bk->ptrs[j] == p, 0)) abort();
    }
    if (bk->count >= WTLS_DEPTH) return 0;
    bk->ptrs[bk->count++] = p;
    return 1;
}

static inline void dispatch_free(void *p) {
    if (!p) return;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (__builtin_expect(off < psz, 1)) {
        uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
        uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
        if (__builtin_expect(pkind == KIND_SLAB_HEAD || pkind == KIND_SLAB_TAIL, 1)) {
            uint32_t head = page_metas[pidx].head_page;
            PageMeta *pm  = &page_metas[head];
            if (__builtin_expect(cfg_wtls && !tls_is_main, 0) && wtls_free(p, off, head, pm)) return;
            arena_free_direct(off, pidx, head, pm);
            return;
        }

        if (pkind == KIND_FUSED_HEAD || pkind == KIND_FUSED_TAIL) {
            fused_free(p, off, pidx);
            return;
        }
        if (pkind == KIND_LARGE_HEAD) {
            PageMeta *pm = &page_metas[pidx];
            uintptr_t expected_off = ((uintptr_t)pidx << PAGE_SHIFT) + pm->base_bias;
            if (__builtin_expect(off != expected_off, 0)) abort();
            pool_free_large(pidx);
            return;
        }
        // The kernel can place a fallback block in the hole of a quarantined slice
        if (!os_fallback_free(p)) abort();
        return;
    }
    (void)os_fallback_free(p);
}

static inline size_t query_usable_size(void *p) {
    if (!p) return 0;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (__builtin_expect(off < psz, 1)) {
        uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
        uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
        if (pkind == KIND_SLAB_HEAD || pkind == KIND_SLAB_TAIL) {
            uint32_t head = page_metas[pidx].head_page;
            PageMeta *pm  = &page_metas[head];
            if (__atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD) return 0;
            uint16_t aid = __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE);
            if (aid >= MAX_ARENAS) return 0;
            uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
            if (off < slab_data_off) return 0;
            uintptr_t coff = off - slab_data_off;
            Arena *a = &arenas[aid];
            uint32_t slot = (uint32_t)(((uint64_t)coff * a->magic_mul) >> 40);
            if (slot >= pm->num_slots || (size_t)slot * a->slot_size != coff) return 0;
            if (pm->bm && (__atomic_load_n(&pm->bm[slot >> 6], __ATOMIC_ACQUIRE) & (1ULL << (slot & 63U))) != 0) {
                return 0;
            }
            return a->slot_size;
        }
        if (pkind == KIND_FUSED_HEAD || pkind == KIND_FUSED_TAIL) {
            return fused_usable_size(p, off, pidx);
        }
        if (pkind == KIND_LARGE_HEAD) {
            PageMeta *pm = &page_metas[pidx];
            uintptr_t expected_off = ((uintptr_t)pidx << PAGE_SHIFT) + pm->base_bias;
            if (off != expected_off) return 0;
            return ((size_t)pm->free_count << PAGE_SHIFT) - pm->base_bias;
        }
    }
    return os_fallback_usable(p);
}

// ============================================================================
// Exported C & C++ (Itanium ABI) Allocation Entry Points
// ============================================================================
FA_ENTRY_ATTR
void *malloc(size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_alloc(size, 0, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *calloc(size_t n, size_t size) {
    size_t total;
    if (__builtin_mul_overflow(n, size, &total)) {
        errno = ENOMEM;
        return NULL;
    }
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_alloc(total, 1, resolve_caller(fp));
}

void free(void *p) {
    dispatch_free(p);
}

void cfree(void *p) {
    dispatch_free(p);
}

size_t malloc_usable_size(void *p) {
    return query_usable_size(p);
}

int malloc_trim(size_t pad) {
    (void)pad;
    return ensure_init() ? pool_trim() : 0;
}

int mallopt(int param, int value) {
    (void)param;
    (void)value;
    return 1;
}

// Handles a realloc to less than half of the block.
// Returns 1 when the block stays, 0 when a smaller one should replace it.
static int shrink_in_place(void *p, size_t size, size_t cap) {
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    PageMeta *pm = NULL;
    uint8_t kind = KIND_FREE;
    if (off < __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE)) {
        pm = &page_metas[off >> PAGE_SHIFT];
        kind = __atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE);
    }
    if (kind == KIND_FREE) {
        os_fallback_shrink(p, size);
        return 1;
    }
    int bclass = pick_base_class(size);
    if (kind == KIND_FUSED_HEAD || kind == KIND_FUSED_TAIL) return 1;
    if (kind == KIND_LARGE_HEAD) {
        if (bclass >= 0) return 0;
        pool_shrink_large((uint32_t)(off >> PAGE_SHIFT), size);
        return 1;
    }
    // Slots of the aligned arenas stay, a new block would lose the alignment
    const Arena *a = &arenas[page_metas[pm->head_page].arena_id];
    return a->base_class == 0xFF || class_slots[bclass] >= cap;
}

__attribute__((noinline))
static void *realloc_impl(void *p, size_t size, uintptr_t caller) {
    if (!p) return dispatch_alloc(size, 0, caller);
    size_t cap = query_usable_size(p);
    if (__builtin_expect(cap == 0, 0)) abort();
    if (size == 0) {
        dispatch_free(p);
        return NULL;
    }
    if (size <= cap && (size >= cap / 2U || shrink_in_place(p, size, cap))) return p;
    int saved_errno = errno;
    void *np = dispatch_alloc(size, 0, caller);
    if (!np) {
        if (size > cap) return NULL;
        errno = saved_errno;
        return p; // shrinking never fails
    }
    memcpy(np, p, size < cap ? size : cap);
    dispatch_free(p);
    return np;
}

FA_ENTRY_ATTR
void *realloc(void *p, size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return realloc_impl(p, size, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *reallocarray(void *p, size_t n, size_t size) {
    size_t total;
    if (__builtin_mul_overflow(n, size, &total)) {
        errno = ENOMEM;
        return NULL;
    }
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return realloc_impl(p, total, resolve_caller(fp));
}

FA_ENTRY_ATTR
int posix_memalign(void **memptr, size_t align, size_t size) {
    if (align < sizeof(void *) || (align & (align - 1ULL)) != 0 || align > (1ULL << 30)) {
        return EINVAL;
    }
    int saved_errno = errno;
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    void *p = dispatch_aligned_alloc(align, size, resolve_caller(fp));
    errno = saved_errno;
    if (!p) return ENOMEM;
    *memptr = p;
    return 0;
}

FA_ENTRY_ATTR
void *aligned_alloc(size_t align, size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_aligned_alloc(align, size, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *memalign(size_t align, size_t size) {
    if (align < 1ULL) align = 1ULL;
    if ((align & (align - 1ULL)) != 0) {
        if (align > (1ULL << 30)) {
            errno = ENOMEM;
            return NULL;
        }
        align = 1ULL << (64U - (uint32_t)__builtin_clzll(align - 1ULL));
        if (align > (1ULL << 30)) {
            errno = ENOMEM;
            return NULL;
        }
    }
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_aligned_alloc(align, size, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *valloc(size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_aligned_alloc(4096ULL, size, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *pvalloc(size_t size) {
    if (__builtin_expect(size > SIZE_MAX - 4095ULL, 0)) {
        errno = ENOMEM;
        return NULL;
    }
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    size_t rsz = (size + 4095ULL) & ~4095ULL;
    return dispatch_aligned_alloc(4096ULL, rsz ? rsz : 4096ULL, resolve_caller(fp));
}

typedef void (*fa_new_handler_t)(void);
extern fa_new_handler_t _ZSt15get_new_handlerv(void) __attribute__((weak));
extern void _ZSt17__throw_bad_allocv(void) __attribute__((weak));

static void *cpp_new_alloc(size_t s, int has_align, size_t align, uintptr_t caller) {
    if (has_align && (align == 0 || (align & (align - 1ULL)) != 0 || align > (1ULL << 30))) {
        if (_ZSt17__throw_bad_allocv) _ZSt17__throw_bad_allocv();
        abort();
    }
    int saved_errno = errno;
    for (;;) {
        void *p = has_align ? dispatch_aligned_alloc(align, s, caller)
                            : dispatch_alloc(s, 0, caller);
        if (__builtin_expect(p != NULL, 1)) {
            errno = saved_errno;
            return p;
        }
        fa_new_handler_t nh = _ZSt15get_new_handlerv ? _ZSt15get_new_handlerv() : NULL;
        if (!nh) {
            if (_ZSt17__throw_bad_allocv) _ZSt17__throw_bad_allocv();
            abort();
        }
        nh();
    }
}

// Nothrow new without memory. With a new handler installed libstdc++ takes over,
// it runs the handler through our throwing operator and catches the exception.
static void *nothrow_new_failed(const char *name, size_t s, void *nt) {
    if (!_ZSt15get_new_handlerv || !_ZSt15get_new_handlerv()) return NULL;
    void *(*next)(size_t, void *) = (void *(*)(size_t, void *))dlvsym(RTLD_NEXT, name, "GLIBCXX_3.4");
    return next ? next(s, nt) : NULL;
}

static void *nothrow_aligned_new_failed(const char *name, size_t s, size_t a, void *nt) {
    if (!_ZSt15get_new_handlerv || !_ZSt15get_new_handlerv()) return NULL;
    void *(*next)(size_t, size_t, void *) =
        (void *(*)(size_t, size_t, void *))dlvsym(RTLD_NEXT, name, "CXXABI_1.3.11");
    return next ? next(s, a, nt) : NULL;
}

// C++ operator new / delete (for dynamically linked libstdc++ binaries)
void *_Znwm(size_t s) {
    return cpp_new_alloc(s, 0, 0, (uintptr_t)__builtin_return_address(0));
}
void *_Znam(size_t s) {
    return cpp_new_alloc(s, 0, 0, (uintptr_t)__builtin_return_address(0));
}
void *_ZnwmRKSt9nothrow_t(size_t s, void *nt) {
    void *p = dispatch_alloc(s, 0, (uintptr_t)__builtin_return_address(0));
    return __builtin_expect(p != NULL, 1) ? p : nothrow_new_failed("_ZnwmRKSt9nothrow_t", s, nt);
}
void *_ZnamRKSt9nothrow_t(size_t s, void *nt) {
    void *p = dispatch_alloc(s, 0, (uintptr_t)__builtin_return_address(0));
    return __builtin_expect(p != NULL, 1) ? p : nothrow_new_failed("_ZnamRKSt9nothrow_t", s, nt);
}
void *_ZnwmSt11align_val_t(size_t s, size_t a) {
    return cpp_new_alloc(s, 1, a, (uintptr_t)__builtin_return_address(0));
}
void *_ZnamSt11align_val_t(size_t s, size_t a) {
    return cpp_new_alloc(s, 1, a, (uintptr_t)__builtin_return_address(0));
}
void *_ZnwmSt11align_val_tRKSt9nothrow_t(size_t s, size_t a, void *nt) {
    void *p = dispatch_aligned_alloc(a, s, (uintptr_t)__builtin_return_address(0));
    return __builtin_expect(p != NULL, 1) ? p : nothrow_aligned_new_failed("_ZnwmSt11align_val_tRKSt9nothrow_t", s, a, nt);
}
void *_ZnamSt11align_val_tRKSt9nothrow_t(size_t s, size_t a, void *nt) {
    void *p = dispatch_aligned_alloc(a, s, (uintptr_t)__builtin_return_address(0));
    return __builtin_expect(p != NULL, 1) ? p : nothrow_aligned_new_failed("_ZnamSt11align_val_tRKSt9nothrow_t", s, a, nt);
}

void _ZdlPv(void *p)                                       { dispatch_free(p); }
void _ZdaPv(void *p)                                       { dispatch_free(p); }
void _ZdlPvm(void *p, size_t s)                            { (void)s; dispatch_free(p); }
void _ZdaPvm(void *p, size_t s)                            { (void)s; dispatch_free(p); }
void _ZdlPvRKSt9nothrow_t(void *p, void *nt)               { (void)nt; dispatch_free(p); }
void _ZdaPvRKSt9nothrow_t(void *p, void *nt)               { (void)nt; dispatch_free(p); }
void _ZdlPvSt11align_val_t(void *p, size_t a)              { (void)a; dispatch_free(p); }
void _ZdaPvSt11align_val_t(void *p, size_t a)              { (void)a; dispatch_free(p); }
void _ZdlPvmSt11align_val_t(void *p, size_t s, size_t a)   { (void)s; (void)a; dispatch_free(p); }
void _ZdaPvmSt11align_val_t(void *p, size_t s, size_t a)   { (void)s; (void)a; dispatch_free(p); }
void _ZdlPvSt11align_val_tRKSt9nothrow_t(void *p, size_t a, void *nt) { (void)a; (void)nt; dispatch_free(p); }
void _ZdaPvSt11align_val_tRKSt9nothrow_t(void *p, size_t a, void *nt) { (void)a; (void)nt; dispatch_free(p); }
