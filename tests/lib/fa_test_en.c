void *fa_test_en_thread_maps(void *arg) {
    void **maps = arg;
    EnSparseCtx *ctx = en_sp_get_ctx();
    if (ctx) {
        maps[0] = ctx;
        maps[1] = ctx->log_buf;
    }
    return NULL;
}
