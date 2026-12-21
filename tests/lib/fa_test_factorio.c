// Test hooks for x86 decoder, Factorio discovery, safe memory, RB tree, and calibrator

int fa_test_decode_insn(const uint8_t *code, size_t max_len, FaTestInsn *out) {
    X86Insn ins;
    if (!x86_decode_insn(code, max_len, &ins)) return 0;
    if (out) {
        out->len        = ins.len;
        out->op_class   = ins.op_class;
        out->op         = ins.op;
        out->has_modrm  = ins.has_modrm;
        out->has_sib    = ins.has_sib;
        out->sib_scale  = ins.sib_scale;
        out->sib_index  = ins.sib_index;
        out->sib_base   = ins.sib_base;
        out->mem_base   = ins.mem_base;
        out->is_rip_rel = ins.is_rip_rel;
        out->has_disp   = ins.has_disp;
        out->has_imm    = ins.has_imm;
        out->is_branch  = ins.is_branch;
        out->is_ret     = ins.is_ret;
        out->disp       = ins.disp;
        out->imm        = ins.imm;
    }
    return 1;
}

int fa_test_prologue_internal_target(const uint8_t *code, size_t n, size_t func_len) {
    return fa_prologue_has_internal_target(code, n, func_len);
}

int fa_test_decode_eol(const uint8_t *code, size_t len,
                       uint32_t *out_stride, uint32_t *out_cnt) {
    FaEolInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_eol_code(code, len, &info)) return 0;
    if (out_stride) *out_stride = info.entry_stride;
    if (out_cnt) *out_cnt = info.count_off;
    return 1;
}

int fa_test_decode_tlm11(const uint8_t *tlm_code, size_t tlm_len,
                         const uint8_t *st_code, size_t st_len,
                         uint32_t *out_fields4) {
    FaTlmInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_tlm_11_code(tlm_code, tlm_len, st_code, st_len, &info)) return 0;
    if (out_fields4) {
        out_fields4[0] = info.state_ptr_off;
        out_fields4[1] = info.groups_begin_off;
        out_fields4[2] = info.groups_end_off;
        out_fields4[3] = info.grp_sent_off;
    }
    return 1;
}

int fa_test_safe_mem(const void *p, size_t sz) {
    ensure_init();
    uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    return fa_safe_mem(p, sz, pbase, hw_bytes);
}

int fa_test_resolve_live_slot(const void *p, uint32_t max_inner_off,
                              uint16_t *out_aid, void **out_base,
                              uint32_t *out_ssz, uint32_t *out_inner) {
    ensure_init();
    uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    uint8_t *base = NULL;
    int ok = fa_resolve_live_slot_info(p, pbase, hw_bytes, max_inner_off,
                                       out_aid, &base, out_ssz, out_inner);
    if (ok && out_base) *out_base = (void *)base;
    return ok;
}

const void *fa_test_rb_tree_next(const void *node, const void *hdr, int max_steps) {
    ensure_init();
    uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    return fa_rb_tree_next(node, hdr, pbase, hw_bytes, max_steps);
}

int fa_test_calibrate_list_uniform(const void *head, const void *sent,
                                   int allow_same_arena_zero_off,
                                   int *out_uniform, uint16_t *out_node_off,
                                   uint16_t *out_body, uint8_t *out_nch) {
    ensure_init();
    uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    FaListPlan plan;
    if (!fa_calibrate_list_plan(head, sent, allow_same_arena_zero_off, pbase, hw_bytes, &plan)) {
        return 0;
    }
    if (out_uniform)  *out_uniform  = plan.uniform;
    if (out_node_off) *out_node_off = plan.node_off;
    if (out_body)     *out_body     = plan.body_bytes;
    if (out_nch)      *out_nch      = plan.n_children;
    return 1;
}

int fa_test_bm_retire_safety(void) {
    ensure_init();
    // Create a 576B arena and a 16B arena to force slab bitmap growth on page reuse
    futex_lock(&pc_lock);
    uint16_t a_big = next_arena;
    uint16_t a_sml = (uint16_t)(a_big + 1U);
    if (a_sml >= MAX_ARENAS) {
        futex_unlock(&pc_lock);
        return -1;
    }
    int c_big = 0, c_sml = 0;
    while (c_big < (int)num_classes && class_slots[c_big] < 576U) c_big++;
    while (c_sml < (int)num_classes && class_slots[c_sml] < 16U) c_sml++;
    if (c_big >= (int)num_classes || c_sml >= (int)num_classes) {
        futex_unlock(&pc_lock);
        return -1;
    }
    init_arena(a_big, (uint8_t)c_big, class_slots[c_big], 0, 0);
    init_arena(a_sml, (uint8_t)c_sml, class_slots[c_sml], 0, 0);
    __atomic_store_n(&next_arena, (uint16_t)(a_sml + 1U), __ATOMIC_RELEASE);
    futex_unlock(&pc_lock);

    void *p = arena_alloc(a_big, 576, 0);
    if (!p) return -1;
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    uint32_t head = page_metas[off >> PAGE_SHIFT].head_page;
    uint64_t *old_bm = __atomic_load_n(&page_metas[head].bm, __ATOMIC_ACQUIRE);
    if (!old_bm) { dispatch_free(p); return -1; }
    uint64_t old_cap = old_bm[-1];

    // Free so page returns to pool, then allocate small objects to remint same page
    dispatch_free(p);
    void *ptrs[64];
    int n_alloc = 0;
    for (int i = 0; i < 64; i++) {
        ptrs[i] = arena_alloc(a_sml, 16, 0);
        if (ptrs[i]) n_alloc++;
        if (__atomic_load_n(&page_metas[head].bm, __ATOMIC_ACQUIRE) != old_bm) break;
    }
    // Stale reader old_bm[-1] must remain intact and never be overwritten by meta_free
    int ok = (old_bm[-1] == old_cap);
    for (int i = 0; i < n_alloc; i++) {
        if (ptrs[i]) dispatch_free(ptrs[i]);
    }
    return (ok && fa_test_check_heap() == 0) ? 0 : -1;
}

FA_TEST_HOOK int fa_test_decode_en_cat(const uint8_t *code, size_t len, uint32_t *out5) {
    FaEnmInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_en_cat_code(code, len, &info) || !info.has_cat_loop) return 0;
    if (out5) {
        out5[0] = info.cat_begin_off;
        out5[1] = info.cat_end_off;
        out5[2] = info.cat_stride;
        out5[3] = info.src_begin_off;
        out5[4] = info.src_end_off;
    }
    return 1;
}

FA_TEST_HOOK int fa_test_decode_hbm(const uint8_t *code, size_t len, int is_v11,
                                    const uint8_t *grp_code, size_t grp_len,
                                    uint32_t *out5) {
    FaHbmInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_hbm_code(code, len, (uintptr_t)code, is_v11, grp_code, grp_len, &info) ||
        !info.valid) {
        return 0;
    }
    if (out5) {
        out5[0] = info.vec_begin_off;
        out5[1] = info.vec_end_off;
        out5[2] = info.net_buf_begin_off;
        out5[3] = info.net_buf_end_off;
        out5[4] = info.buf_stride;
    }
    return 1;
}
