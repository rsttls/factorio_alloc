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
