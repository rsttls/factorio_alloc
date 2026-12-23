// Test hooks for fa_sym.c, fa_unwrap.c, tiering, and huge text

int fa_test_sym_info(uint32_t *out_sym_count, char *out_bid, size_t bid_cap,
                     uintptr_t *out_x_start, uintptr_t *out_x_end) {
    ensure_init();
    if (out_sym_count) *out_sym_count = sym_count;
    if (out_bid && bid_cap > 0) {
        snprintf(out_bid, bid_cap, "%s", exe_build_id);
    }
    if (out_x_start) *out_x_start = exe_x_count > 0 ? exe_x_start[0] : 0;
    if (out_x_end) *out_x_end = exe_x_count > 0 ? exe_x_end[0] : 0;
    return exe_x_count;
}

int fa_test_sym_lookup(uintptr_t pc, uint64_t *out_start, uint64_t *out_end,
                       char *out_name, size_t cap) {
    ensure_init();
    const SymEntry *se = sym_lookup(pc);
    if (!se) return 0;
    if (out_start) *out_start = se->start;
    if (out_end) *out_end = se->end;
    if (out_name && cap > 0) {
        const char *nm = sym_name_at(se->name_off);
        snprintf(out_name, cap, "%s", nm ? nm : "");
    }
    return 1;
}

uint8_t fa_test_sym_classify(const char *mangled, uint32_t slot_size) {
    return sym_classify(mangled, slot_size);
}

uint8_t fa_test_sym_tier_classify(const char *mangled, int tier_level, int target_proc) {
    int saved_tier = cfg_tier;
    int saved_target = cfg_target_proc;
    cfg_tier = tier_level;
    cfg_target_proc = target_proc;
    uint8_t res = sym_tier_classify(mangled);
    cfg_tier = saved_tier;
    cfg_target_proc = saved_target;
    return res;
}

void fa_test_sym_format(const char *mangled, char *out, size_t cap) {
    format_sym_name(mangled, out, cap);
}

void fa_test_sym_parse_build_id(const uint8_t *note, size_t sz, char *out_bid, size_t cap) {
    char saved[65];
    memcpy(saved, exe_build_id, sizeof(saved));
    exe_build_id[0] = '\0';
    sym_parse_build_id(note, 0, sz);
    if (out_bid && cap > 0) {
        snprintf(out_bid, cap, "%s", exe_build_id);
    }
    memcpy(exe_build_id, saved, sizeof(saved));
}

int fa_test_func_arena_ops(void) {
    ensure_init();
    if (!func_arena_table) return -1;
    // Pick high synthetic keys outside any real exe address range
    uint64_t k1 = (1ULL << 48) | 0x0000DEAD1000ULL;
    uint64_t k2 = (2ULL << 48) | 0x0000DEAD2000ULL;
    int ok = 1;
    if (func_arena_find(k1) != 0xFFFFU) ok = 0;
    func_arena_insert(k1, 1234U);
    func_arena_insert(k2, 2345U);
    if (func_arena_find(k1) != 1234U) ok = 0;
    if (func_arena_find(k2) != 2345U) ok = 0;
    // Update existing key in place
    func_arena_insert(k1, 3456U);
    if (func_arena_find(k1) != 3456U) ok = 0;
    return ok ? 0 : -1;
}

int fa_test_tier_alloc_check(void) {
    ensure_init();
    if (pool_total_pages < 4096U) return -1;
    uint32_t saved_cold = cold_start_page;
    uint32_t saved_pg_cold = pgsp_cold_start_page;
    uint32_t saved_hot_hw = pool_hot_hw;
    uint32_t saved_hw = pool_high_water;

    uint32_t split = pool_total_pages >> 1;
    split &= ~4095U;
    if (split < 4096U || split + 64U > pool_total_pages) return -1;

    int ok = 1;
    // Test FA_TIER cold region keeps pool_hot_hw below cold_start_page
    cold_start_page = split;
    pgsp_cold_start_page = 0;
    int fresh1 = 0;
    int32_t p_cold = pool_alloc_pages_from(split, 4U, &fresh1);
    if (p_cold < (int32_t)split) ok = 0;
    if (pool_hot_hw > split) ok = 0;
    if (pool_high_water < (uint32_t)p_cold + 4U) ok = 0;
    if (p_cold >= 0) pool_free_pages((uint32_t)p_cold, 4U);

    // Test PGSP cold tier eff_cold also keeps pool_hot_hw separate
    cold_start_page = 0;
    pgsp_cold_start_page = split;
    uint32_t hot_before = pool_hot_hw;
    int32_t p_pg = pool_alloc_pages_from(split, 1U, NULL);
    if (p_pg < (int32_t)split) ok = 0;
    if (pool_hot_hw != hot_before) ok = 0;
    if (p_pg >= 0) pool_free_pages((uint32_t)p_pg, 1U);

    // Spillback when min_page exceeds pool limit falls back to page 0
    int32_t p_spill = pool_alloc_pages_from(pool_total_pages + 100U, 2U, NULL);
    if (p_spill < 0) ok = 0;
    if (p_spill >= 0) pool_free_pages((uint32_t)p_spill, 2U);

    cold_start_page = saved_cold;
    pgsp_cold_start_page = saved_pg_cold;
    if (pool_hot_hw < saved_hot_hw) pool_hot_hw = saved_hot_hw;
    if (pool_high_water < saved_hw) pool_high_water = saved_hw;
    return ok ? 0 : -1;
}

int fa_test_unwrap_check(uintptr_t pc) {
    ensure_init();
    return pc_is_readable_window(pc);
}

int32_t fa_test_unwrap_decode_buf(const uint8_t *buf, size_t len, size_t pc_off) {
    ensure_init();
    if (!buf || pc_off >= len) return -1;
    int saved_cnt = exe_x_count;
    uintptr_t saved_s[4], saved_e[4];
    memcpy(saved_s, exe_x_start, sizeof(saved_s));
    memcpy(saved_e, exe_x_end, sizeof(saved_e));

    exe_x_start[0] = (uintptr_t)buf;
    exe_x_end[0] = (uintptr_t)buf + len;
    exe_x_count = 1;
    int32_t d = decode_wrapper_delta((uintptr_t)buf + pc_off);

    memcpy(exe_x_start, saved_s, sizeof(saved_s));
    memcpy(exe_x_end, saved_e, sizeof(saved_e));
    exe_x_count = saved_cnt;
    return d;
}

#include <sys/wait.h>

static uint32_t g_ss_obs_shard;
static int      g_ss_obs_calls;

static void ss_mock_eol_3arg(void *arr, int flag, void *iter) {
    (void)arr; (void)flag; (void)iter;
    g_ss_obs_shard = tls_surf_shard;
    g_ss_obs_calls++;
}

static void ss_mock_eol_2arg(void *arr, void *iter) {
    (void)arr; (void)iter;
    g_ss_obs_shard = tls_surf_shard;
    g_ss_obs_calls++;
}

static uint16_t ss_promote_at(int bclass, uintptr_t caller, int n) {
    uint16_t aid = 0;
    for (int i = 0; i < n; i++) {
        aid = lookup_or_promote_arena(bclass, caller, 0U);
    }
    return aid;
}

int fa_test_surf_shard(void) {
    ensure_init();
    int errs = 0;

    int saved_ss = cfg_surf_shard;
    int saved_sym = cfg_sym;
    int saved_sym_cat = cfg_sym_cat;
    int saved_promote = cfg_promote;
    uint32_t saved_tls_ss = tls_surf_shard;
    const PgspArenaEntry *saved_ents = pgsp_entries;
    uint32_t saved_nents = pgsp_num_entries;
    int saved_rec = pgsp_rec_active;
    void *saved_orig_eol = orig_scout_eol_raw;
    FaEolInfo saved_eol = fa_eol;
    SymEntry *saved_syms = sym_table;
    uint32_t saved_scnt = sym_count;
    int saved_xcnt = exe_x_count;
    uintptr_t saved_xs0 = exe_x_start[0], saved_xe0 = exe_x_end[0];
    uintptr_t saved_bias = exe_load_bias;

    // Install 3 synthetic symbol entries so lookup_or_promote_arena resolves distinct se->start
    SymEntry fake_syms[3];
    memset(fake_syms, 0, sizeof(fake_syms));
    fake_syms[0].start = 0x50000000ULL; fake_syms[0].end = 0x50000100ULL;
    fake_syms[1].start = 0x50001000ULL; fake_syms[1].end = 0x50001100ULL;
    fake_syms[2].start = 0x50002000ULL; fake_syms[2].end = 0x50002100ULL;

    exe_x_count = 1;
    exe_x_start[0] = 0x50000000ULL;
    exe_x_end[0]   = 0x50003000ULL;
    exe_load_bias  = 0ULL;
    sym_table = fake_syms;
    sym_count = 3U;
    cfg_sym = 1;
    cfg_sym_cat = 0;
    cfg_promote = 4;
    pgsp_entries = NULL;
    pgsp_num_entries = 0U;
    memset(tls_pc_cache, 0, sizeof(tls_pc_cache));

    const int bc = 4; // 128 B or similar small class

    // 1. Default off (cfg_surf_shard == 0): distinct tls_surf_shard values share the same arena
    if (saved_ss != 0) {
        // When invoked under matrix FA_SURF_SHARD=1, temporarily set to 0 for the off-path check
        cfg_surf_shard = 0;
    }
    tls_surf_shard = 1U;
    uint16_t a_off1 = ss_promote_at(bc, (uintptr_t)fake_syms[0].start + 8U, 16);
    tls_surf_shard = 2U;
    uint16_t a_off2 = ss_promote_at(bc, (uintptr_t)fake_syms[0].start + 8U, 16);
    if (a_off1 != a_off2 || arenas[a_off1].is_nursery) errs++;

    // 2. Opt-in sharding (cfg_surf_shard == 1): distinct tls_surf_shard values get distinct arenas
    cfg_surf_shard = 1;
    memset(tls_pc_cache, 0, sizeof(tls_pc_cache));
    tls_surf_shard = 1U;
    uint16_t a_on1 = ss_promote_at(bc, (uintptr_t)fake_syms[1].start + 8U, 16);
    tls_surf_shard = 2U;
    uint16_t a_on2 = ss_promote_at(bc, (uintptr_t)fake_syms[1].start + 8U, 16);
    if (a_on1 == a_on2 || arenas[a_on1].is_nursery || arenas[a_on2].is_nursery) errs++;

    // 3. PGSP replay protection: matching PgspArenaEntry prevents sharding
    PgspArenaEntry fake_pgsp;
    memset(&fake_pgsp, 0, sizeof(fake_pgsp));
    fake_pgsp.sym_start = fake_syms[2].start;
    fake_pgsp.slot_size = class_slots[bc];
    pgsp_entries = &fake_pgsp;
    pgsp_num_entries = 1U;
    memset(tls_pc_cache, 0, sizeof(tls_pc_cache));
    tls_surf_shard = 1U;
    uint16_t a_pg1 = ss_promote_at(bc, (uintptr_t)fake_syms[2].start + 8U, 16);
    tls_surf_shard = 2U;
    uint16_t a_pg2 = ss_promote_at(bc, (uintptr_t)fake_syms[2].start + 8U, 16);
    if (a_pg1 != a_pg2 || arenas[a_pg1].is_nursery) errs++;

    // 4. hook_eol_scout_3arg / hook_eol_scout_2arg set & clear tls_surf_shard, skipped during recording
    fa_eol.list_count = 0;
    uint8_t dummy_arr[64] = {0};
    cfg_surf_shard = 1;
    pgsp_rec_active = 0;
    tls_surf_shard = 0U;

    orig_scout_eol_raw = (void *)&ss_mock_eol_3arg;
    g_ss_obs_shard = 0U; g_ss_obs_calls = 0;
    hook_eol_scout_3arg(dummy_arr, 0, NULL);
    if (g_ss_obs_calls != 1 || g_ss_obs_shard < 1U || g_ss_obs_shard > 8U || tls_surf_shard != 0U) errs++;

    orig_scout_eol_raw = (void *)&ss_mock_eol_2arg;
    g_ss_obs_shard = 0U; g_ss_obs_calls = 0;
    hook_eol_scout_2arg(dummy_arr, NULL);
    if (g_ss_obs_calls != 1 || g_ss_obs_shard < 1U || g_ss_obs_shard > 8U || tls_surf_shard != 0U) errs++;

    pgsp_rec_active = 1;
    orig_scout_eol_raw = (void *)&ss_mock_eol_3arg;
    g_ss_obs_shard = 99U; g_ss_obs_calls = 0;
    hook_eol_scout_3arg(dummy_arr, 0, NULL);
    if (g_ss_obs_calls != 1 || g_ss_obs_shard != 0U || tls_surf_shard != 0U) errs++;

    orig_scout_eol_raw = (void *)&ss_mock_eol_2arg;
    g_ss_obs_shard = 99U; g_ss_obs_calls = 0;
    hook_eol_scout_2arg(dummy_arr, NULL);
    if (g_ss_obs_calls != 1 || g_ss_obs_shard != 0U || tls_surf_shard != 0U) errs++;

    // Restore globals
    exe_x_count = saved_xcnt;
    exe_x_start[0] = saved_xs0;
    exe_x_end[0] = saved_xe0;
    exe_load_bias = saved_bias;
    sym_table = saved_syms;
    sym_count = saved_scnt;
    fa_eol = saved_eol;
    orig_scout_eol_raw = saved_orig_eol;
    pgsp_rec_active = saved_rec;
    pgsp_entries = saved_ents;
    pgsp_num_entries = saved_nents;
    tls_surf_shard = saved_tls_ss;
    cfg_promote = saved_promote;
    cfg_sym_cat = saved_sym_cat;
    cfg_sym = saved_sym;
    cfg_surf_shard = saved_ss;
    memset(tls_pc_cache, 0, sizeof(tls_pc_cache));

    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}

int fa_test_surf_shard_fork_check(void) {
    ensure_init();
    tls_surf_shard = 5U;
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) { tls_surf_shard = 0U; return -1; }
    if (pid == 0) {
        int ok = (tls_surf_shard == 0U);
        _exit(ok ? 0 : 1);
    }
    tls_surf_shard = 0U;
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}
