// Test hooks for executable segments, the caller unwrapper and the symbol table.

int fa_test_exe_segments(uintptr_t *out_x_start, uintptr_t *out_x_end) {
    ensure_init();
    *out_x_start = exe_x_count > 0 ? exe_x_start[0] : 0;
    *out_x_end = exe_x_count > 0 ? exe_x_end[0] : 0;
    return exe_x_count;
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
    uintptr_t pc = (uintptr_t)buf + pc_off;
    int32_t d = decode_wrapper_delta(pc);
    // The lookup has to agree, the second time it answers from the cache
    memset(wrap_cache, 0, sizeof(wrap_cache));
    for (int i = 0; i < 2; i++) {
        if (lookup_wrapper_delta(pc) != d) d = -1;
    }

    memcpy(exe_x_start, saved_s, sizeof(saved_s));
    memcpy(exe_x_end, saved_e, sizeof(saved_e));
    exe_x_count = saved_cnt;
    return d;
}

// Counts entries that are out of order after sorting n pseudo random ones
int fa_test_sort_errors(uint32_t n) {
    static SymEntry e[1000];
    if (n > 1000U) return -1;
    uint64_t sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        e[i].start = hash64(i / 2U + n) >> 40;
        sum += e[i].start;
    }
    sym_sort(e, n);
    int errors = 0;
    for (uint32_t i = 0; i < n; i++) {
        sum -= e[i].start;
        if (i > 0 && e[i - 1U].start > e[i].start) errors++;
    }
    return errors + (sum != 0);
}

// Counts functions that are out of order, not found by their address or found behind
// their end, -1 without symbols
int fa_test_sym_errors(void) {
    ensure_init();
    if (!sym_table) return -1;
    int errors = 0;
    for (uint32_t i = 0; i < sym_count; i++) {
        const SymEntry *s = &sym_table[i];
        const SymEntry *found = sym_lookup(exe_load_bias + (uintptr_t)s->start);
        const SymEntry *last = sym_lookup(exe_load_bias + (uintptr_t)s->end - 1U);
        const SymEntry *behind = sym_lookup(exe_load_bias + (uintptr_t)s->end);
        if (!found || found->start != s->start || !last || last->end < s->end) errors++;
        if (i > 0 && s[-1].start > s->start) errors++;
        if (behind && behind->end <= s->end) errors++;
    }
    return errors;
}
