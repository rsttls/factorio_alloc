// Tests for the x86 decoder, CB layout discovery, and detour patching guards.
#include "common.h"

static void check_truncated_fail(const uint8_t *buf, size_t full_len, const char *label, FaTestInsn *out) {
    FaTestInsn tmp;
    for (size_t l = 0; l < full_len; l++) {
        CHECK(fa_test_decode_insn(buf, l, &tmp) == 0,
              "%s truncated len %zu rejected", label, l);
    }
    CHECK(fa_test_decode_insn(buf, full_len, out ? out : &tmp) == 1 &&
          (out ? out->len : tmp.len) == full_len,
          "%s full len %zu decoded got %u", label, full_len, out ? out->len : tmp.len);
}

static void test_x86_decoder(void) {
    FaTestInsn ins;
    CHECK(fa_test_decode_insn(NULL, 16, &ins) == 0, "NULL code rejected");
    CHECK(fa_test_decode_insn((const uint8_t *)"\x90", 0, &ins) == 0, "zero len rejected");

    // Enter imm16 imm8 (c8)
    const uint8_t ins_enter[] = { 0xc8, 0x20, 0x00, 0x01 };
    check_truncated_fail(ins_enter, sizeof(ins_enter), "enter", &ins);

    // Xchg eax reg (91..97) and in out imm8 (e4..e7)
    const uint8_t ins_xchg[] = { 0x93 };
    CHECK(fa_test_decode_insn(ins_xchg, 1, &ins) == 1 && ins.len == 1, "xchg 0x93 len 1");
    const uint8_t ins_in8[] = { 0xe4, 0x60 };
    check_truncated_fail(ins_in8, sizeof(ins_in8), "in al imm8", &ins);

    // Movabs imm64 (REX.W + b8) and 16 bit imm16 (66 + b8) and 32 bit imm32 (b8)
    const uint8_t ins_mov64[] = { 0x48, 0xb8, 1, 2, 3, 4, 5, 6, 7, 8 };
    check_truncated_fail(ins_mov64, sizeof(ins_mov64), "movabs imm64", &ins);
    const uint8_t ins_mov16[] = { 0x66, 0xb8, 0x34, 0x12 };
    check_truncated_fail(ins_mov16, sizeof(ins_mov16), "mov ax imm16", &ins);
    CHECK(ins.imm == 0x1234, "mov ax imm16 value");
    const uint8_t ins_mov32[] = { 0xb8, 0x78, 0x56, 0x34, 0x12 };
    check_truncated_fail(ins_mov32, sizeof(ins_mov32), "mov eax imm32", &ins);

    // Group 3 f6 /0 (test imm8), f7 /0 (test imm32), f7 /2 (not, no imm)
    const uint8_t ins_f6_test[] = { 0xf6, 0xc0, 0x01 };
    check_truncated_fail(ins_f6_test, sizeof(ins_f6_test), "f6 test imm8", &ins);
    const uint8_t ins_f7_test[] = { 0xf7, 0xc0, 0x11, 0x22, 0x33, 0x44 };
    check_truncated_fail(ins_f7_test, sizeof(ins_f7_test), "f7 test imm32", &ins);
    const uint8_t ins_f7_not[] = { 0xf7, 0xd0 };
    check_truncated_fail(ins_f7_not, sizeof(ins_f7_not), "f7 not", &ins);
    CHECK(ins.has_imm == 0, "f7 not has no imm");

    // Indirect call ff /2 and jmp ff /4 mark is_branch
    const uint8_t ins_icall[] = { 0xff, 0x50, 0x10 };
    CHECK(fa_test_decode_insn(ins_icall, sizeof(ins_icall), &ins) == 1 &&
          ins.is_branch == 1 && ins.mem_base == 0 && ins.disp == 0x10, "ff /2 indirect call");
    const uint8_t ins_ijmp[] = { 0xff, 0x20 };
    CHECK(fa_test_decode_insn(ins_ijmp, sizeof(ins_ijmp), &ins) == 1 &&
          ins.is_branch == 1 && ins.mem_base == 0, "ff /4 indirect jmp");

    // Invalid legacy 1 byte opcodes rejected
    const uint8_t bad_ops[] = { 0x06, 0x1e, 0x27, 0x60, 0x9a, 0xea, 0xce };
    for (size_t i = 0; i < sizeof(bad_ops); i++) {
        CHECK(fa_test_decode_insn(&bad_ops[i], 1, &ins) == 0, "legacy bad op 0x%02x rejected", bad_ops[i]);
    }

    // Two byte 0f 84 rel32, 0f 38, 0f 3a imm8
    const uint8_t ins_je32[] = { 0x0f, 0x84, 0x10, 0x00, 0x00, 0x00 };
    check_truncated_fail(ins_je32, sizeof(ins_je32), "je rel32", &ins);
    CHECK(ins.op_class == 2 && ins.is_branch == 1 && ins.imm == 0x10, "je rel32 attrs");

    const uint8_t ins_0f38[] = { 0x66, 0x0f, 0x38, 0x00, 0xc1 };
    check_truncated_fail(ins_0f38, sizeof(ins_0f38), "0f 38 pshufb", &ins);
    CHECK(ins.op_class == 3 && ins.has_imm == 0, "0f 38 class 3");

    const uint8_t ins_0f3a[] = { 0x66, 0x0f, 0x3a, 0x0f, 0xc1, 0x04 };
    check_truncated_fail(ins_0f3a, sizeof(ins_0f3a), "0f 3a palignr", &ins);
    CHECK(ins.op_class == 4 && ins.has_imm == 1 && ins.imm == 4, "0f 3a class 4 imm8");

    // ModRM + SIB + r12 base + RIP relative
    const uint8_t ins_r12[] = { 0x49, 0x8b, 0x44, 0x24, 0x18 };
    check_truncated_fail(ins_r12, sizeof(ins_r12), "mov 0x18(r12) rax", &ins);
    CHECK(ins.has_sib == 1 && ins.sib_index == 4 && ins.mem_base == 12 && ins.disp == 0x18,
          "r12 SIB decoded mem_base 12");

    const uint8_t ins_sib_idx[] = { 0x48, 0x8b, 0x04, 0xcd, 0x00, 0x00, 0x00, 0x00 };
    check_truncated_fail(ins_sib_idx, sizeof(ins_sib_idx), "sib disp32 scaled", &ins);
    CHECK(ins.has_sib == 1 && ins.sib_scale == 8 && ins.mem_base == -1, "sib disp32 base -1");

    const uint8_t ins_rip[] = { 0x48, 0x8d, 0x05, 0x20, 0x00, 0x00, 0x00 };
    check_truncated_fail(ins_rip, sizeof(ins_rip), "lea rip rel", &ins);
    CHECK(ins.is_rip_rel == 1 && ins.mem_base == -1 && ins.disp == 0x20, "rip rel attrs");

    // VEX 2 byte vzeroupper, VEX 2 byte imm8, VEX 3 byte map 1 2 3, invalid maps 0 and 4
    const uint8_t ins_vzu[] = { 0xc5, 0xf8, 0x77 };
    check_truncated_fail(ins_vzu, sizeof(ins_vzu), "vzeroupper", &ins);
    CHECK(ins.op_class == 5 && ins.has_modrm == 0, "vzeroupper no modrm");

    const uint8_t ins_vex2_imm[] = { 0xc5, 0xf9, 0x70, 0xc0, 0x1b };
    check_truncated_fail(ins_vex2_imm, sizeof(ins_vex2_imm), "vpshufd imm8", &ins);
    CHECK(ins.op_class == 5 && ins.has_imm == 1 && ins.imm == 0x1b, "vex2 imm8");

    const uint8_t ins_vex3_m2[] = { 0xc4, 0xe2, 0x79, 0x18, 0x07 };
    check_truncated_fail(ins_vex3_m2, sizeof(ins_vex3_m2), "vex3 map 2", &ins);
    CHECK(ins.op_class == 5 && ins.mem_base == 7, "vex3 map 2 base rdi");

    const uint8_t ins_vex3_m3[] = { 0xc4, 0xe3, 0x7d, 0x46, 0xc1, 0x20 };
    check_truncated_fail(ins_vex3_m3, sizeof(ins_vex3_m3), "vex3 map 3 imm8", &ins);
    CHECK(ins.op_class == 5 && ins.has_imm == 1 && ins.imm == 0x20, "vex3 map 3 imm8");

    const uint8_t bad_vex_m0[] = { 0xc4, 0xe0, 0x78, 0x10, 0xc0 };
    const uint8_t bad_vex_m4[] = { 0xc4, 0xe4, 0x78, 0x10, 0xc0 };
    CHECK(fa_test_decode_insn(bad_vex_m0, sizeof(bad_vex_m0), &ins) == 0, "vex map 0 rejected");
    CHECK(fa_test_decode_insn(bad_vex_m4, sizeof(bad_vex_m4), &ins) == 0, "vex map 4 rejected");

    // EVEX valid and invalid prefix bits
    const uint8_t ins_evex[] = { 0x62, 0xf1, 0x7c, 0x48, 0x58, 0xc1 };
    check_truncated_fail(ins_evex, sizeof(ins_evex), "evex vaddps", &ins);
    CHECK(ins.op_class == 6, "evex class 6");

    const uint8_t bad_evex_p0[] = { 0x62, 0xf5, 0x7c, 0x48, 0x58, 0xc1 };
    const uint8_t bad_evex_p1[] = { 0x62, 0xf1, 0x78, 0x48, 0x58, 0xc1 };
    const uint8_t bad_evex_m0[] = { 0x62, 0xf0, 0x7c, 0x48, 0x58, 0xc1 };
    CHECK(fa_test_decode_insn(bad_evex_p0, sizeof(bad_evex_p0), &ins) == 0, "evex bad p0 rejected");
    CHECK(fa_test_decode_insn(bad_evex_p1, sizeof(bad_evex_p1), &ins) == 0, "evex bad p1 rejected");
    CHECK(fa_test_decode_insn(bad_evex_m0, sizeof(bad_evex_m0), &ins) == 0, "evex map 0 rejected");

    // Over 15 byte instruction rejected
    uint8_t over15[20];
    memset(over15, 0x66, 15);
    over15[15] = 0x90;
    CHECK(fa_test_decode_insn(over15, 16, &ins) == 0, "16 byte prefix+nop rejected");

    uint8_t over15_call[20];
    memset(over15_call, 0x66, 12);
    over15_call[12] = 0xe8;
    memset(over15_call + 13, 0, 4);
    CHECK(fa_test_decode_insn(over15_call, 17, &ins) == 0, "17 byte call rejected");
}

static void dummy_hook_fn(void) {}

static void test_prologue_and_patching(void) {
    // Reject NULL and < 14 bytes
    uint8_t nops[32];
    memset(nops, 0x90, sizeof(nops));
    CHECK(fa_test_prologue_len(NULL, 32) == 0, "prologue NULL rejected");
    CHECK(fa_test_prologue_len(nops, 13) == 0, "prologue < 14 rejected");
    CHECK(fa_test_prologue_len(nops, 14) == 14, "prologue 14 nops ok");

    // Reject RIP rel, branch, ret, int3, VEX, EVEX in prologue
    const uint8_t p_rip[]  = { 0x48, 0x8d, 0x05, 0,0,0,0, 0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90 };
    const uint8_t p_br[]   = { 0x55, 0x48, 0x89, 0xe5, 0xeb, 0x04, 0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90 };
    const uint8_t p_ret[]  = { 0x55, 0xc3, 0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90 };
    const uint8_t p_int3[] = { 0x55, 0xcc, 0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90 };
    const uint8_t p_vex[]  = { 0xc5, 0xf8, 0x77, 0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90 };
    const uint8_t p_evex[] = { 0x62, 0xf1, 0x7c, 0x48, 0x58, 0xc1, 0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90 };
    CHECK(fa_test_prologue_len(p_rip, sizeof(p_rip)) == 0, "prologue rejects RIP rel");
    CHECK(fa_test_prologue_len(p_br, sizeof(p_br)) == 0, "prologue rejects branch");
    CHECK(fa_test_prologue_len(p_ret, sizeof(p_ret)) == 0, "prologue rejects ret");
    CHECK(fa_test_prologue_len(p_int3, sizeof(p_int3)) == 0, "prologue rejects int3");
    CHECK(fa_test_prologue_len(p_vex, sizeof(p_vex)) == 0, "prologue rejects VEX");
    CHECK(fa_test_prologue_len(p_evex, sizeof(p_evex)) == 0, "prologue rejects EVEX");

    // Internal target checks (n = 16)
    uint8_t fn_eb[32];
    memset(fn_eb, 0x90, sizeof(fn_eb));
    // At pos 16 jmp rel8 to offset 4
    fn_eb[16] = 0xeb; fn_eb[17] = (uint8_t)(int8_t)-14;
    CHECK(fa_test_prologue_internal_target(fn_eb, 16, sizeof(fn_eb)) == 1, "short jmp into prologue caught");

    // Short je 0x74 to offset 1
    uint8_t fn_je[32];
    memset(fn_je, 0x90, sizeof(fn_je));
    fn_je[16] = 0x74; fn_je[17] = (uint8_t)(int8_t)-17;
    CHECK(fa_test_prologue_internal_target(fn_je, 16, sizeof(fn_je)) == 1, "short je into prologue caught");

    // Near jmp e9 to offset 8
    uint8_t fn_e9[32];
    memset(fn_e9, 0x90, sizeof(fn_e9));
    fn_e9[16] = 0xe9;
    int32_t d_e9 = -13;
    memcpy(fn_e9 + 17, &d_e9, 4);
    CHECK(fa_test_prologue_internal_target(fn_e9, 16, sizeof(fn_e9)) == 1, "near jmp into prologue caught");

    // Near jne 0f 85 to offset 15
    uint8_t fn_jne[32];
    memset(fn_jne, 0x90, sizeof(fn_jne));
    fn_jne[16] = 0x0f; fn_jne[17] = 0x85;
    int32_t d_jne = -7;
    memcpy(fn_jne + 18, &d_jne, 4);
    CHECK(fa_test_prologue_internal_target(fn_jne, 16, sizeof(fn_jne)) == 1, "near jne into prologue caught");

    // Jump to offset 0 (entry) and offset 16 (after prologue) must be allowed
    uint8_t fn_ok0[32];
    memset(fn_ok0, 0x90, sizeof(fn_ok0));
    fn_ok0[16] = 0xeb; fn_ok0[17] = (uint8_t)(int8_t)-18;
    CHECK(fa_test_prologue_internal_target(fn_ok0, 16, sizeof(fn_ok0)) == 0, "jump to offset 0 allowed");

    uint8_t fn_okn[32];
    memset(fn_okn, 0x90, sizeof(fn_okn));
    fn_okn[16] = 0xeb; fn_okn[17] = (uint8_t)(int8_t)-2;
    CHECK(fa_test_prologue_internal_target(fn_okn, 16, sizeof(fn_okn)) == 0, "jump to offset n allowed");

    // Patching error rejections on an isolated mmap page
    uint8_t *code_pg = (uint8_t *)mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(code_pg != MAP_FAILED, "mmap code page");
    memcpy(code_pg, fn_eb, sizeof(fn_eb));

    CHECK(fa_test_install_detour(0, 32, (void *)&dummy_hook_fn) == 0, "detour NULL target");
    CHECK(fa_test_install_detour((uintptr_t)code_pg, 32, NULL) == 0, "detour NULL hook");
    CHECK(fa_test_install_detour((uintptr_t)code_pg, sizeof(fn_eb), (void *)&dummy_hook_fn) == 0,
          "detour internal target rejected");
    munmap(code_pg, 4096);
}

static void test_factorio_decoders(void) {
    uint8_t garbage[96];
    memset(garbage, 0x90, sizeof(garbage));

    // fa_decode_cbm_code offset 0 begin + 0x69 imul imm32 + finish_addr check
    uint8_t cbm_code[128];
    memset(cbm_code, 0x90, sizeof(cbm_code));
    const uint8_t cbm_body[] = {
        0x48, 0x89, 0xfb,                         // mov %rdi, %rbx
        0x48, 0x69, 0xe8, 0x80, 0x00, 0x00, 0x00, // imul $128, %rax, %rbp
        0x48, 0x03, 0x6b, 0x48,                   // add 0x48(%rbx), %rbp
        0xf0, 0x48, 0x0f, 0xc1, 0x43, 0x58,       // lock xadd %rax, 0x58(%rbx)
        0x48, 0x8b, 0x43, 0x08,                   // mov 0x08(%rbx), %rax
        0x48, 0x2b, 0x03,                         // sub 0x00(%rbx), %rax
        0x4c, 0x8b, 0x63, 0x38,                   // mov 0x38(%rbx), %r12
        0x4c, 0x89, 0xe6,                         // mov %r12, %rsi
        0x48, 0x89, 0xea,                         // mov %rbp, %rdx
        0xff, 0x10,                               // call *0x00(%rax)
        0xe8, 0x00, 0x00, 0x00, 0x00              // call rel32 (target = next ip)
    };
    memcpy(cbm_code, cbm_body, sizeof(cbm_body));
    uintptr_t fin_ok = (uintptr_t)cbm_code + sizeof(cbm_body);
    uint32_t cf[7] = {0};
    CHECK(fa_test_decode_cbm_fin(cbm_code, sizeof(cbm_code), fin_ok, cf) == 1 &&
          cf[0] == 0x00 && cf[1] == 0x08 && cf[2] == 0x38 && cf[3] == 0x48 &&
          cf[4] == 128 && cf[5] == 0x58 && cf[6] == 0, "cbm offset 0 and imul32 decoded");
    CHECK(fa_test_decode_cbm_fin(cbm_code, sizeof(cbm_code), fin_ok + 16, cf) == 0,
          "cbm wrong finish_addr rejected");
    CHECK(fa_test_decode_cbm_fin(garbage, sizeof(garbage), 0, cf) == 0, "cbm garbage rejected");
    CHECK(fa_test_decode_cbm_fin(cbm_code, 32, 0, cf) == 0, "cbm short rejected");

    // Verify cmp $0, %r12 (49 83 fc 00) does not wipe tracked r12
    uint8_t cbm_cmp[128];
    memset(cbm_cmp, 0x90, sizeof(cbm_cmp));
    const uint8_t cbm_cmp_body[] = {
        0x48, 0x89, 0xfb,
        0x48, 0x6b, 0xe8, 0x60,
        0x48, 0x03, 0x6b, 0x48,
        0xf0, 0x48, 0x0f, 0xc1, 0x43, 0x58,
        0x48, 0x8b, 0x43, 0x08,
        0x48, 0x2b, 0x03,
        0x4c, 0x8b, 0x63, 0x38,
        0x49, 0x83, 0xfc, 0x00,                   // cmp $0, %r12
        0x4c, 0x89, 0xe6,
        0x48, 0x89, 0xea,
        0xff, 0x50, 0x10
    };
    memcpy(cbm_cmp, cbm_cmp_body, sizeof(cbm_cmp_body));
    CHECK(fa_test_decode_cbm_fin(cbm_cmp, sizeof(cbm_cmp), 0, cf) == 1 &&
          cf[2] == 0x38 && cf[6] == 2, "cbm decoder preserves r12 across cmp imm8");

    // Verify overwriting rdi clears rdi from cbm_mask so later rdi loads are ignored
    uint8_t cbm_rdi[128];
    memset(cbm_rdi, 0x90, sizeof(cbm_rdi));
    const uint8_t cbm_rdi_body[] = {
        0x48, 0x89, 0xfb,
        0x48, 0x6b, 0xe8, 0x60,
        0x48, 0x03, 0x6b, 0x48,
        0xf0, 0x48, 0x0f, 0xc1, 0x43, 0x58,
        0x48, 0x8b, 0x43, 0x08,
        0x48, 0x2b, 0x03,
        0x48, 0x89, 0xc7,                         // mov %rax, %rdi (clobbers rdi)
        0x4c, 0x8b, 0x67, 0x38,                   // mov 0x38(%rdi), %r12 (bogus)
        0x4c, 0x89, 0xe6,
        0x48, 0x89, 0xea,
        0xff, 0x50, 0x10
    };
    memcpy(cbm_rdi, cbm_rdi_body, sizeof(cbm_rdi_body));
    CHECK(fa_test_decode_cbm_fin(cbm_rdi, sizeof(cbm_rdi), 0, cf) == 0,
          "cbm decoder ignores loads from clobbered rdi");

    // fa_decode_goocb_code bounds and errors
    uint8_t goocb[96];
    memset(goocb, 0x90, sizeof(goocb));
    const uint8_t gb[] = {
        0x48, 0x8b, 0x87, 0x90, 0x00, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x05, 0x80, 0x78, 0x10, 0x00,
        0x48, 0x8b, 0x87, 0xa8, 0x00, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x05, 0x80, 0x78, 0x10, 0x00
    };
    memcpy(goocb, gb, sizeof(gb));
    uint32_t rg[3] = {0};
    CHECK(fa_test_decode_goocb(goocb, sizeof(goocb), 0, rg) == 0, "goocb delta 0 rejected");
    CHECK(fa_test_decode_goocb(goocb, sizeof(goocb), 64, rg) == 0, "goocb delta > 0 rejected");
    CHECK(fa_test_decode_goocb(goocb, sizeof(goocb), INT32_MIN, rg) == 0, "goocb INT32_MIN rejected");
    CHECK(fa_test_decode_goocb(goocb, sizeof(goocb), -128, rg) == 0, "goocb found[1]+8 > -delta rejected");
    CHECK(fa_test_decode_goocb(goocb, sizeof(goocb), -512, rg) == 1 && rg[0] == 0x90 && rg[1] == 0xa8,
          "goocb valid delta -512");
    CHECK(rg[2] == 0, "missing state stores leave the write hint off");

    // 2.1 restore of this, store of AL and clear of the next byte.
    const uint8_t state[] = {
        0x4c, 0x89, 0xff, 0x41, 0x88, 0x87, 0xd8, 0x01, 0, 0,
        0x41, 0xc6, 0x87, 0xd9, 0x01, 0, 0, 0
    };
    memcpy(goocb + 48, state, sizeof(state));
    CHECK(fa_test_decode_goocb(goocb, sizeof(goocb), -512, rg) && rg[2] == 0x1d8,
          "state hint follows the decoded store");
    CHECK(fa_test_decode_goocb(goocb, 65, -512, rg) && !rg[2],
          "truncated clear preserves wire discovery");
    CHECK(fa_test_decode_goocb(goocb, sizeof(goocb), -473, rg) && !rg[2],
          "both state bytes must precede the subobject");
    goocb[48 + 12] = 0x86;
    CHECK(fa_test_decode_goocb(goocb, sizeof(goocb), -512, rg) && !rg[2],
          "mismatched store bases rejected");

}

int main(void) {
    if (!has_test_hooks()) {
        printf("decoder_patch: needs an FA_TESTING build, skipping\n");
        return test_finish("decoder_patch");
    }

    test_x86_decoder();
    test_prologue_and_patching();
    test_factorio_decoders();

    heap_check("end");
    return test_finish("decoder_patch");
}
