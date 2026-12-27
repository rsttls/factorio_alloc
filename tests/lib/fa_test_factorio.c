// Test hooks for the x86 decoder and detour patching.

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

uint32_t fa_test_eol_lab(void *sent, void **iter, int deep,
                         eol_lab_perf_fn perform, eol_ent_deact_fn deactivate) {
    FaEolSyms saved = fa_eol_syms;
    fa_eol_syms.lab_perf = (uintptr_t)perform;
    fa_eol_syms.ent_deact = (uintptr_t)deactivate;
    uint32_t count = deep ? fa_eol_lab_d3(sent, iter) : fa_eol_lab_d2(sent, iter);
    fa_eol_syms = saved;
    return count;
}

// Simulate refusal of a later patch. No byte of the first site may change.
int fa_test_patch_batch(void) {
    uint8_t *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) return 0;
    memset(page, 0x90, 4096);
    FaCodePatch patches[] = {
        fa_entry_patch((uintptr_t)page, page + 256),
        fa_entry_patch(UINTPTR_MAX - 4095, page + 256)
    };
    int ok = !fa_apply_patches(patches, 2) && page[0] == 0x90;
    patches[1].addr = (uintptr_t)page + 32;
    ok = ok && fa_apply_patches(patches, 2) &&
         !memcmp(page, patches[0].bytes, 14) && !memcmp(page + 32, patches[1].bytes, 14);
    munmap(page, 4096);
    return ok;
}

uint64_t fa_test_vector_scan(const uint8_t *chart, const uint8_t *settings, uint64_t center,
                             int r, int old, int mode, uint64_t *pos) {
    fa_rscan_init_tables();
    FaRadarScanResult result = vector_select(chart, settings, center, r, old, mode);
    *pos = result.pos;
    return result.kind;
}

int fa_test_find_eol_hints(const uint8_t *code, size_t len, const uintptr_t *s, uintptr_t *entries) {
    FaEolSyms syms = {s[0],s[1],s[2],s[3],s[4],s[5],s[6],s[7],s[8],s[9]};
    FaCodePatch hints[8];
    int n = eol_find_hints(code,len,0xff,&syms,hints);
    if (!n) {
        int bits = eol_collect_hints((FaLoopText){code,len}, &syms, 0xff, hints);
        if (bits < 0) return -1;
        for (int i = 0; i < 8; ++i)
            if (bits & (1 << i)) entries[n++] = hints[i].addr;
        return n;
    }
    for (int i = 0; i < n; ++i) entries[i] = hints[i].addr;
    return n;
}
