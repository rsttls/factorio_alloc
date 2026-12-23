// Test hooks for executable segments and the caller unwrapper.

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
    int32_t d = decode_wrapper_delta((uintptr_t)buf + pc_off);

    memcpy(exe_x_start, saved_s, sizeof(saved_s));
    memcpy(exe_x_end, saved_e, sizeof(saved_e));
    exe_x_count = saved_cnt;
    return d;
}
