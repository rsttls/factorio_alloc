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
