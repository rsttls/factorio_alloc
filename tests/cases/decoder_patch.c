// Tests for x86 decoder, Factorio binary discovery, patching guards, safe mem, RB tree, and calibrator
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

    void *orig = NULL;
    CHECK(fa_test_install_trampoline(0, 32, (void *)&dummy_hook_fn, &orig) == 0, "tramp NULL target");
    CHECK(fa_test_install_trampoline((uintptr_t)code_pg, 32, NULL, &orig) == 0, "tramp NULL hook");
    CHECK(fa_test_install_trampoline((uintptr_t)code_pg, 32, (void *)&dummy_hook_fn, NULL) == 0, "tramp NULL out");
    CHECK(fa_test_install_trampoline((uintptr_t)code_pg, 8, (void *)&dummy_hook_fn, &orig) == 0, "tramp short func");
    CHECK(fa_test_install_trampoline((uintptr_t)code_pg, sizeof(fn_eb), (void *)&dummy_hook_fn, &orig) == 0,
          "tramp internal target rejected");
    CHECK(fa_test_install_detour(0, 32, (void *)&dummy_hook_fn) == 0, "detour NULL target");
    CHECK(fa_test_install_detour((uintptr_t)code_pg, 32, NULL) == 0, "detour NULL hook");
    CHECK(fa_test_install_detour((uintptr_t)code_pg, sizeof(fn_eb), (void *)&dummy_hook_fn) == 0,
          "detour internal target rejected");
    munmap(code_pg, 4096);
}

static void test_factorio_decoders(void) {
    // fa_parse_eol_symbol edge and error cases
    uint32_t cnt = 0;
    int hf = -1;
    CHECK(fa_test_parse_eol_sym(NULL, &cnt, &hf) == 0, "eol NULL rejected");
    CHECK(fa_test_parse_eol_sym("_ZN3Foo3barEv", &cnt, &hf) == 0, "eol bad prefix");
    CHECK(fa_test_parse_eol_sym(
        "_ZN18EntityOrderHelpers15EntityOrderListIJ1AE6updateERSt5arrayINS_19ActiveEntitiesEntryELm40EEbRN27MapE.cold",
        &cnt, &hf) == 0, "eol .cold rejected");
    CHECK(fa_test_parse_eol_sym(
        "_ZN18EntityOrderHelpers15EntityOrderListIJ1AEE6updateERSt5arrayINS_19ActiveEntitiesEntryELm0EEbRN27MapE",
        &cnt, &hf) == 0, "eol N=0 rejected");
    CHECK(fa_test_parse_eol_sym(
        "_ZN18EntityOrderHelpers15EntityOrderListIJ1AEE6updateERSt5arrayINS_19ActiveEntitiesEntryELm15EEbRN27MapE",
        &cnt, &hf) == 0, "eol N=15 rejected");
    CHECK(fa_test_parse_eol_sym(
        "_ZN18EntityOrderHelpers15EntityOrderListIJ1AEE6updateERSt5arrayINS_19ActiveEntitiesEntryELm257EEbRN27MapE",
        &cnt, &hf) == 0, "eol N=257 rejected");
    CHECK(fa_test_parse_eol_sym(
        "_ZN18EntityOrderHelpers15EntityOrderListIJ1AEE6updateERSt5arrayINS_19ActiveEntitiesEntryELm40EEbad",
        &cnt, &hf) == 0, "eol bad suffix rejected");
    CHECK(fa_test_parse_eol_sym(
        "_ZN18EntityOrderHelpers15EntityOrderListIJ1AEE6updateERSt5arrayINS_19ActiveEntitiesEntryELm40EERN27MapE",
        &cnt, &hf) == 1 && cnt == 40 && hf == 0, "eol 2 arg parsed");
    CHECK(fa_test_parse_eol_sym(
        "_ZN18EntityOrderHelpers15EntityOrderListIJ1AEE6updateERSt5arrayINS_19ActiveEntitiesEntryELm48EEbRN27MapE",
        &cnt, &hf) == 1 && cnt == 48 && hf == 1, "eol 3 arg parsed");

    // fa_decode_eol_code positive and negative
    uint8_t eol_code[96];
    memset(eol_code, 0x90, sizeof(eol_code));
    // mov %rdi, %rbx; movl $0, 0x20(%rbx); mov %eax, 0x20(%rbx); lea 0x28(%rbx), %rax; lea 0x50(%rbx), %rcx; movl $0, 0x48(%rbx)
    const uint8_t eol_body[] = {
        0x48, 0x89, 0xfb,
        0xc7, 0x43, 0x20, 0x00, 0x00, 0x00, 0x00,
        0x89, 0x43, 0x20,
        0x48, 0x8d, 0x43, 0x28,
        0x48, 0x8d, 0x4b, 0x50,
        0xc7, 0x43, 0x48, 0x00, 0x00, 0x00, 0x00
    };
    memcpy(eol_code, eol_body, sizeof(eol_body));
    uint32_t estride = 0, ecnt = 0;
    CHECK(fa_test_decode_eol(eol_code, sizeof(eol_code), &estride, &ecnt) == 1 &&
          estride == 0x28 && ecnt == 0x20, "eol 2.x decoded");
    CHECK(fa_test_decode_eol(NULL, 96, &estride, &ecnt) == 0, "eol NULL rejected");
    CHECK(fa_test_decode_eol(eol_code, 32, &estride, &ecnt) == 0, "eol short rejected");
    uint8_t garbage[96];
    memset(garbage, 0x90, sizeof(garbage));
    CHECK(fa_test_decode_eol(garbage, sizeof(garbage), &estride, &ecnt) == 0, "eol garbage rejected");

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

    // fa_decode_tlm_2x_code with 0x81 imm32 node_delta and wrong call targets
    uint8_t tlm2[160];
    memset(tlm2, 0x90, sizeof(tlm2));
    uintptr_t tlm_base = (uintptr_t)tlm2;
    size_t tp = 0;
    const uint8_t t2_pre[] = {
        0x48, 0x89, 0xfb,                         // mov %rdi, %rbx
        0x48, 0x8b, 0x43, 0x20,                   // mov 0x20(%rbx), %rax (mt_begin)
        0x48, 0x8b, 0x4b, 0x28,                   // mov 0x28(%rbx), %rcx (mt_end)
        0x48, 0x29, 0xc1,                         // sub %rax, %rcx
        0x48, 0x8b, 0x53, 0x38,                   // mov 0x38(%rbx), %rdx (map_ptr)
        0x48, 0x8b, 0x82, 0x90, 0x00, 0x00, 0x00, // mov 0x90(%rdx), %rax (tick_in_map)
        0x48, 0x6b, 0xc0, 0x60,                   // imul $96, %rax, %rax
        0x48, 0x8d, 0x05, 0x40, 0x00, 0x00, 0x00, // lea 0x40(%rip), %rax (ctx_vt)
        0xf0, 0x48, 0x0f, 0xc1, 0x43, 0x40,       // lock xadd %rax, 0x40(%rbx)
        0x48, 0x8b, 0x43, 0x10,                   // mov 0x10(%rbx), %rax (groups_begin)
        0x48, 0x8b, 0x4b, 0x18,                   // mov 0x18(%rbx), %rcx (groups_end)
        0x48, 0x29, 0xc1,                         // sub %rax, %rcx
        0x48, 0xc1, 0xf9, 0x03,                   // sar $3, %rcx
        0x4c, 0x8b, 0x24, 0xd0,                   // mov (%rax,%rdx,8), %r12 (grp_reg)
        0x49, 0xc7, 0x44, 0x24, 0x28, 0,0,0,0,    // movq $0, 0x28(%r12) (grp_iter)
        0x4d, 0x89, 0x64, 0x24, 0x08,             // mov %r12, 0x08(%r12) (grp_ctx)
        0x41, 0x8b, 0x74, 0x24, 0x18,             // mov 0x18(%r12), %esi (grp_id)
        0x49, 0x8d, 0x6c, 0x24, 0x38,             // lea 0x38(%r12), %rbp (grp_sent)
        0x48, 0x81, 0xc7, 0x00, 0xff, 0xff, 0xff  // add neg 256 to rdi (0x81 node_delta)
    };
    memcpy(tlm2 + tp, t2_pre, sizeof(t2_pre));
    tp += sizeof(t2_pre);
    // call tl_upd (+0x100) and call finish (+0x200)
    tlm2[tp] = 0xe8;
    int32_t rel_tl = 0x100;
    memcpy(tlm2 + tp + 1, &rel_tl, 4);
    uintptr_t tl_upd_addr = tlm_base + tp + 5 + (uintptr_t)rel_tl;
    tp += 5;
    tlm2[tp] = 0xe8;
    int32_t rel_fin = 0x200;
    memcpy(tlm2 + tp + 1, &rel_fin, 4);
    uintptr_t tl_fin_addr = tlm_base + tp + 5 + (uintptr_t)rel_fin;
    tp += 5;
    // Append standard pop r12 + ret epilogue to verify grp_reg is preserved for Pass 2
    tlm2[tp++] = 0x41; tlm2[tp++] = 0x5c; tlm2[tp++] = 0xc3;

    uint32_t tf[12] = {0};
    int32_t nd = 0;
    uintptr_t cvt = 0;
    CHECK(fa_test_decode_tlm2x_full(tlm2, sizeof(tlm2), tlm_base, tl_upd_addr, tl_fin_addr,
                                    tf, &nd, &cvt) == 1 &&
          tf[11] == 0x28 && nd == -256 && cvt != 0, "tlm2x 0x81 node_delta decoded");
    // Wrong finish_addr disables detour_valid so decode_tlm2x_full returns 0
    memset(tf, 0, sizeof(tf));
    CHECK(fa_test_decode_tlm2x_full(tlm2, sizeof(tlm2), tlm_base, tl_upd_addr, tl_fin_addr + 8,
                                    tf, &nd, &cvt) == 0,
          "tlm2x wrong finish_addr clears detour_valid");
    CHECK(fa_test_decode_tlm2x_full(garbage, sizeof(garbage), tlm_base, tl_upd_addr, tl_fin_addr,
                                    tf, &nd, &cvt) == 0, "tlm2x garbage rejected");

    // fa_decode_tlm_11_code positive and negative
    uint8_t tlm11_st[96], tlm11_fn[96];
    memset(tlm11_st, 0x90, sizeof(tlm11_st));
    memset(tlm11_fn, 0x90, sizeof(tlm11_fn));
    const uint8_t st11[] = {
        0x49, 0x89, 0xfe,             // mov %rdi, %r14
        0x49, 0x8b, 0x06,             // mov (%r14), %rax
        0x48, 0x8b, 0x48, 0x10,       // mov 0x10(%rax), %rcx (groups_begin)
        0x4c, 0x8b, 0x24, 0xd1,       // mov (%rcx,%rdx,8), %r12 (grp_reg)
        0x49, 0x8d, 0x6c, 0x24, 0x30  // lea 0x30(%r12), %rbp (grp_sent)
    };
    const uint8_t fn11[] = {
        0x48, 0x89, 0xfb,             // mov %rdi, %rbx
        0x48, 0x8b, 0x43, 0x40,       // mov 0x40(%rbx), %rax (state_ptr_off)
        0x48, 0x8b, 0x48, 0x18,       // mov 0x18(%rax), %rcx (groups_end)
        0x48, 0x2b, 0x48, 0x10        // sub 0x10(%rax), %rcx (groups_begin)
    };
    memcpy(tlm11_st, st11, sizeof(st11));
    memcpy(tlm11_fn, fn11, sizeof(fn11));
    uint32_t t11f[4] = {0};
    CHECK(fa_test_decode_tlm11(tlm11_fn, sizeof(tlm11_fn), tlm11_st, sizeof(tlm11_st), t11f) == 1 &&
          t11f[0] == 0x40 && t11f[1] == 0x10 && t11f[2] == 0x18 && t11f[3] == 0x30,
          "tlm11 decoded");
    CHECK(fa_test_decode_tlm11(garbage, sizeof(garbage), tlm11_st, sizeof(tlm11_st), t11f) == 0,
          "tlm11 garbage tlm rejected");
    CHECK(fa_test_decode_tlm11(tlm11_fn, sizeof(tlm11_fn), garbage, sizeof(garbage), t11f) == 0,
          "tlm11 garbage state rejected");

    // fa_decode_enm_code Mode 1 with 0x81 imm32 stride and error cases
    uint8_t enm1[128];
    memset(enm1, 0x90, sizeof(enm1));
    const uint8_t e1_body[] = {
        0x48, 0x89, 0xfb,                         // mov %rdi, %rbx
        0x86, 0x43, 0x20,                         // xchg %al, 0x20(%rbx) (flag_off)
        0x48, 0x8d, 0x43, 0x10,                   // lea 0x10(%rbx), %rax (net_list)
        0x4c, 0x8b, 0x63, 0x10,                   // mov 0x10(%rbx), %r12 (net_reg)
        0x49, 0x8d, 0x44, 0x24, 0x18,             // lea 0x18(%r12), %rax (sub_list)
        0x4d, 0x8b, 0x6c, 0x24, 0x18,             // mov 0x18(%r12), %r13 (sub_reg)
        0x49, 0x8b, 0x45, 0x28,                   // mov 0x28(%r13), %rax (esg_beg)
        0x49, 0x8b, 0x4d, 0x30,                   // mov 0x30(%r13), %rcx (esg_end)
        0x48, 0x8b, 0x10,                         // mov (%rax), %rdx (esg_ptr_reg)
        0x48, 0x8b, 0x72, 0x28,                   // mov 0x28(%rdx), %rsi (esg_mem_beg)
        0x48, 0x8b, 0x7a, 0x30,                   // mov 0x30(%rdx), %rdi (esg_mem_end)
        0x48, 0x81, 0xc6, 0x00, 0x01, 0x00, 0x00, // add $256, %rsi (0x81 stride)
        0x48, 0x8b, 0x46, 0x08                    // mov 0x08(%rsi), %rax (ptr_off)
    };
    memcpy(enm1, e1_body, sizeof(e1_body));
    uint32_t ef[9] = {0}, em[4] = {0};
    int emode = 0;
    CHECK(fa_test_decode_enm(enm1, sizeof(enm1), 0, ef, &emode) == 1 && emode == 1, "enm m1 decoded");
    CHECK(fa_test_decode_enm_mem(enm1, sizeof(enm1), 0, em) == 1 &&
          em[0] == 0x28 && em[1] == 0x30 && em[2] == 256 && em[3] == 0x08, "enm m1 0x81 stride 256");
    CHECK(fa_test_decode_enm(garbage, sizeof(garbage), 0, ef, &emode) == 0, "enm garbage rejected");

    // Duplicate mov at same disp without lea must be rejected
    uint8_t enm_dup[128];
    memset(enm_dup, 0x90, sizeof(enm_dup));
    const uint8_t e_dup[] = {
        0x48, 0x89, 0xfb,
        0x86, 0x43, 0x20,
        0x48, 0x8d, 0x43, 0x10,
        0x4c, 0x8b, 0x63, 0x10,
        0x4d, 0x8b, 0x6c, 0x24, 0x18,             // mov 0x18(%r12), %r13 (no lea)
        0x4d, 0x8b, 0x6c, 0x24, 0x18,             // duplicate mov 0x18(%r12), %r13
        0x49, 0x8b, 0x45, 0x28,
        0x49, 0x8b, 0x4d, 0x30
    };
    memcpy(enm_dup, e_dup, sizeof(e_dup));
    CHECK(fa_test_decode_enm(enm_dup, sizeof(enm_dup), 0, ef, &emode) == 0,
          "enm rejects duplicate mov without lea");

    // fa_decode_ffm_code rejections
    uint32_t ff[5] = {0};
    int pre = 0;
    CHECK(fa_test_decode_ffm(NULL, 96, 0x1000, ff, &pre) == 0, "ffm NULL rejected");
    CHECK(fa_test_decode_ffm(garbage, 32, 0x1000, ff, &pre) == 0, "ffm short rejected");
    CHECK(fa_test_decode_ffm(garbage, sizeof(garbage), 0x1000, ff, &pre) == 0, "ffm garbage rejected");
}

typedef struct {
    uintptr_t color;
    void *parent;
    void *left;
    void *right;
    int key;
} TestRbNode;

typedef struct {
    void *next;
    void *prev;
    void *child;
    uint8_t pad[104];
} TestListObjA;

typedef struct {
    void *next;
    void *prev;
    void *child;
    uint8_t pad[232];
} TestListObjB;

static void test_safety_rb_and_calibrator(void) {
    FaTestInfo info;
    fa_test_info(&info);

    // fa_safe_mem positive and error cases
    void *slab_p = malloc(128);
    REQUIRE(slab_p != NULL, "malloc 128");
    fa_test_info(&info);
    CHECK(fa_test_safe_mem(slab_p, 128) == 1, "safe_mem accepts live slab");
    CHECK(fa_test_safe_mem(NULL, 8) == 0, "safe_mem rejects NULL");
    CHECK(fa_test_safe_mem(slab_p, 0) == 0, "safe_mem rejects size 0");
    CHECK(fa_test_safe_mem((const void *)(info.pool_base - 64), 8) == 0, "safe_mem rejects underflow");
    CHECK(fa_test_safe_mem((const void *)(info.pool_base + (info.pool_high_water << 16) + 4096), 8) == 0,
          "safe_mem rejects beyond hw");
    CHECK(fa_test_safe_mem(slab_p, SIZE_MAX - 16) == 0, "safe_mem rejects wrap overflow");

    void *large_p = malloc(65536);
    REQUIRE(large_p != NULL, "malloc 64 KiB large");
    CHECK(fa_test_safe_mem(large_p, 64) == 1, "safe_mem accepts live KIND_LARGE");
    uint16_t laid = 0;
    CHECK(fa_test_resolve_live_slot(large_p, 64, &laid, NULL, NULL, NULL) == 0,
          "resolve rejects KIND_LARGE");
    free(large_p);
    CHECK(fa_test_safe_mem(large_p, 64) == 0, "safe_mem rejects freed KIND_FREE span");

    // fa_resolve_live_slot_info positive and error cases
    uint16_t aid = 0;
    void *base = NULL;
    uint32_t ssz = 0, inner = 0;
    CHECK(fa_test_resolve_live_slot(slab_p, 64, &aid, &base, &ssz, &inner) == 1 &&
          base == slab_p && ssz >= 128 && inner == 0, "resolve exact slot");
    CHECK(fa_test_resolve_live_slot((uint8_t *)slab_p + 32, 64, &aid, &base, &ssz, &inner) == 1 &&
          base == slab_p && inner == 32, "resolve inner offset 32");
    CHECK(fa_test_resolve_live_slot((uint8_t *)slab_p + 32, 16, &aid, &base, &ssz, &inner) == 0,
          "resolve rejects inner > max_inner_off");
    CHECK(fa_test_resolve_live_slot((uint8_t *)slab_p + 3, 64, &aid, &base, &ssz, &inner) == 0,
          "resolve rejects unaligned");
    int stack_val = 0;
    CHECK(fa_test_resolve_live_slot(&stack_val, 64, &aid, &base, &ssz, &inner) == 0,
          "resolve rejects stack ptr");
    free(slab_p);
    CHECK(fa_test_resolve_live_slot(slab_p, 64, &aid, &base, &ssz, &inner) == 0,
          "resolve rejects freed slot");

    // fa_rb_tree_next 7 node BST + corrupt pointers + cycle
    TestRbNode *hdr = (TestRbNode *)calloc(1, sizeof(TestRbNode));
    TestRbNode *n[7];
    for (int i = 0; i < 7; i++) {
        n[i] = (TestRbNode *)calloc(1, sizeof(TestRbNode));
        n[i]->key = i + 1;
    }
    // Balanced tree root n[3] (key 4), left n[1] (2) with n[0] and n[2], right n[5] (6) with n[4] and n[6]
    hdr->parent = n[3];
    hdr->left   = n[0];
    hdr->right  = n[6];
    n[3]->parent = hdr; n[3]->left = n[1]; n[3]->right = n[5];
    n[1]->parent = n[3]; n[1]->left = n[0]; n[1]->right = n[2];
    n[0]->parent = n[1];
    n[2]->parent = n[1];
    n[5]->parent = n[3]; n[5]->left = n[4]; n[5]->right = n[6];
    n[4]->parent = n[5];
    n[6]->parent = n[5];

    const void *cur = n[0];
    for (int i = 0; i < 7; i++) {
        CHECK(cur == n[i], "rb in order step %d", i);
        cur = fa_test_rb_tree_next(cur, hdr, 32);
    }
    CHECK(cur == hdr, "rb ends at hdr");
    CHECK(fa_test_rb_tree_next(NULL, hdr, 32) == hdr, "rb NULL returns hdr");
    CHECK(fa_test_rb_tree_next(hdr, hdr, 32) == hdr, "rb hdr returns hdr");

    // Corrupt right, left, parent pointers out of pool
    void *saved = n[1]->right;
    n[1]->right = (void *)(uintptr_t)0xdeadbeef0000ULL;
    CHECK(fa_test_rb_tree_next(n[1], hdr, 32) == hdr, "rb corrupt right returns hdr");
    n[1]->right = saved;

    saved = n[5]->left;
    n[5]->left = (void *)(uintptr_t)0xdeadbeef0000ULL;
    CHECK(fa_test_rb_tree_next(n[3], hdr, 32) == hdr, "rb corrupt left returns hdr");
    n[5]->left = saved;

    saved = n[2]->parent;
    n[2]->parent = (void *)(uintptr_t)0xdeadbeef0000ULL;
    CHECK(fa_test_rb_tree_next(n[2], hdr, 32) == hdr, "rb corrupt parent returns hdr");
    n[2]->parent = saved;

    // Cycle hits max_steps cleanly
    saved = n[0]->left;
    n[0]->left = n[0];
    n[1]->right = n[0];
    CHECK(fa_test_rb_tree_next(n[1], hdr, 8) == hdr, "rb left cycle hits max_steps");
    n[0]->left = saved;
    n[1]->right = n[2];

    for (int i = 0; i < 7; i++) free(n[i]);
    free(hdr);

    // Calibrator short list (< 8 nodes) rejected
    TestListObjA *a[16];
    TestListObjB *b[16];
    void *ch_same[16];
    for (int i = 0; i < 16; i++) {
        a[i] = (TestListObjA *)calloc(1, sizeof(TestListObjA));
        b[i] = (TestListObjB *)calloc(1, sizeof(TestListObjB));
        ch_same[i] = calloc(1, sizeof(TestListObjA));
    }
    int sent = 0;
    for (int i = 0; i < 6; i++) a[i]->next = (i + 1 < 6) ? (void *)a[i + 1] : (void *)&sent;
    int unif = -1;
    uint16_t noff = 0, body = 0;
    uint8_t nch = 0;
    CHECK(fa_test_calibrate_list_uniform(a[0], &sent, 0, &unif, &noff, &body, &nch) == 0,
          "calibrator rejects < 8 nodes");

    // Heterogeneous list (8 of size A + 8 of size B) marks uniform == 0
    for (int i = 0; i < 8; i++) {
        a[i]->next = (void *)b[i];
        b[i]->next = (i + 1 < 8) ? (void *)a[i + 1] : (void *)&sent;
    }
    CHECK(fa_test_calibrate_list_uniform(a[0], &sent, 0, &unif, &noff, &body, &nch) == 1 &&
          unif == 0, "calibrator marks heterogeneous list non uniform");

    // Same arena child pointer rejected when allow_same_arena_zero_off=0, accepted when 1
    for (int i = 0; i < 16; i++) {
        a[i]->next  = (i + 1 < 16) ? (void *)a[i + 1] : (void *)&sent;
        a[i]->child = ch_same[i];
    }
    // Put a corrupt out of pool pointer in one node to confirm safe skip
    a[3]->child = (void *)(uintptr_t)0xdead00001000ULL;
    CHECK(fa_test_calibrate_list_uniform(a[0], &sent, 0, &unif, &noff, &body, &nch) == 1 &&
          unif == 1 && nch == 0, "calibrator blocks same arena child when flag 0");
    CHECK(fa_test_calibrate_list_uniform(a[0], &sent, 1, &unif, &noff, &body, &nch) == 1 &&
          unif == 1 && nch == 1, "calibrator allows same arena child when flag 1");

    // Ptr array calibrator rejects stack array, rejects < 8, and skips corrupt entries safely
    void *stack_arr[16];
    void **pool_arr = (void **)calloc(16, sizeof(void *));
    REQUIRE(pool_arr != NULL, "calloc pool_arr");
    for (int i = 0; i < 16; i++) {
        stack_arr[i] = a[i];
        pool_arr[i] = a[i];
    }
    pool_arr[2] = (void *)(uintptr_t)0xdead00002000ULL;
    uint16_t ch_offs[8];
    uint8_t ch_sub[8], ch_sub2[8];
    CHECK(fa_test_calibrate_ptr_array(stack_arr, 16, 1, &body, &nch, ch_offs, ch_sub, ch_sub2) == 0,
          "ptr array calibrator rejects stack array");
    CHECK(fa_test_calibrate_ptr_array(pool_arr, 4, 1, &body, &nch, ch_offs, ch_sub, ch_sub2) == 0,
          "ptr array calibrator rejects < 8");
    CHECK(fa_test_calibrate_ptr_array(pool_arr, 16, 1, &body, &nch, ch_offs, ch_sub, ch_sub2) == 1 &&
          nch >= 1, "ptr array calibrator succeeds with corrupt entry skipped");
    free(pool_arr);

    for (int i = 0; i < 16; i++) {
        free(ch_same[i]);
        free(b[i]);
        free(a[i]);
    }
}

static void test_en_cat_and_hbm_decoders(void) {
    // 1.1 ElectricNetwork::update category + sources loop
    static const uint8_t en11[] = {
        0x48, 0x8b, 0x93, 0xc8, 0x00, 0x00, 0x00, // mov 0xc8(%rbx),%rdx
        0x48, 0x8b, 0xb3, 0xd0, 0x00, 0x00, 0x00, // mov 0xd0(%rbx),%rsi
        0x48, 0x8b, 0x42, 0x10,                   // mov 0x10(%rdx),%rax
        0x48, 0x8b, 0x4a, 0x18,                   // mov 0x18(%rdx),%rcx
        0x48, 0x83, 0xc2, 0x40,                   // add $0x40,%rdx
        0x48, 0x39, 0xd6,                         // cmp %rdx,%rsi
        0x90, 0x90, 0x90, 0x90, 0x90
    };
    uint32_t out[5] = {0};
    CHECK(fa_test_decode_en_cat(en11, sizeof(en11), out) == 1 &&
          out[0] == 0xc8 && out[1] == 0xd0 && out[2] == 0x40 &&
          out[3] == 0x10 && out[4] == 0x18,
          "decode 1.1 ElectricNetwork category loop");
    CHECK(fa_test_decode_en_cat(en11, 10, out) == 0, "reject truncated en_cat");

    // 1.1.110 ElectricNetwork::update with earlier 0x78/0x80(%rdi) vector decoy
    static const uint8_t en11_decoy[] = {
        0x48, 0x8b, 0x4f, 0x78,                   // mov 0x78(%rdi),%rcx
        0x48, 0x8b, 0xb7, 0x80, 0x00, 0x00, 0x00, // mov 0x80(%rdi),%rsi
        0x48, 0x8b, 0x93, 0xc8, 0x00, 0x00, 0x00, // mov 0xc8(%rbx),%rdx
        0x48, 0x8b, 0xb3, 0xd0, 0x00, 0x00, 0x00, // mov 0xd0(%rbx),%rsi
        0x48, 0x8b, 0x42, 0x10,                   // mov 0x10(%rdx),%rax
        0x48, 0x8b, 0x4a, 0x18,                   // mov 0x18(%rdx),%rcx
        0x48, 0x83, 0xc2, 0x40,                   // add $0x40,%rdx
        0x48, 0x39, 0xd6,                         // cmp %rdx,%rsi
        0x90, 0x90, 0x90, 0x90
    };
    memset(out, 0, sizeof(out));
    CHECK(fa_test_decode_en_cat(en11_decoy, sizeof(en11_decoy), out) == 1 &&
          out[0] == 0xc8 && out[1] == 0xd0 && out[2] == 0x40 &&
          out[3] == 0x10 && out[4] == 0x18,
          "decode 1.1.110 en_cat skips earlier 0x78/0x80 decoy");

    // 1.1.110 ElectricNetwork::update clobber sequence: mov 0x90(%rax),%rdx then mov 0xc8(%rbx),%rdx
    static const uint8_t en11_clobber[] = {
        0x48, 0x8b, 0x90, 0x90, 0x00, 0x00, 0x00, // mov 0x90(%rax),%rdx
        0x48, 0x8b, 0x88, 0x98, 0x00, 0x00, 0x00, // mov 0x98(%rax),%rcx
        0x48, 0x8b, 0x93, 0xc8, 0x00, 0x00, 0x00, // mov 0xc8(%rbx),%rdx (clobbers %rdx!)
        0x48, 0x8b, 0xb3, 0xd0, 0x00, 0x00, 0x00, // mov 0xd0(%rbx),%rsi
        0x48, 0x8b, 0x42, 0x10,                   // mov 0x10(%rdx),%rax
        0x48, 0x8b, 0x4a, 0x18,                   // mov 0x18(%rdx),%rcx
        0x48, 0x83, 0xc2, 0x40,                   // add $0x40,%rdx
        0x48, 0x39, 0xd6,                         // cmp %rdx,%rsi
        0x90, 0x90, 0x90, 0x90
    };
    memset(out, 0, sizeof(out));
    CHECK(fa_test_decode_en_cat(en11_clobber, sizeof(en11_clobber), out) == 1 &&
          out[0] == 0xc8 && out[1] == 0xd0 && out[2] == 0x40 &&
          out[3] == 0x10 && out[4] == 0x18,
          "decode 1.1.110 en_cat handles 0x90/0x98->0xc8/0xd0 %rdx clobber");

    // 2.1 HeatBufferManager::update
    static const uint8_t hbm21[] = {
        0x55, 0x48, 0x89, 0xe5,                   // push %rbp; mov %rsp,%rbp
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55,       // push %r15,%r14,%r13
        0x48, 0x83, 0xec, 0x20,                   // sub $0x20,%rsp (14B clean prologue)
        0x49, 0x89, 0xfd,                         // mov %rdi,%r13
        0x49, 0x8b, 0x4d, 0x60,                   // mov 0x60(%r13),%rcx
        0x49, 0x8b, 0x55, 0x68,                   // mov 0x68(%r13),%rdx
        0x4d, 0x8b, 0x27,                         // mov (%r15),%r12
        0x49, 0x8b, 0x5f, 0x08,                   // mov 0x8(%r15),%rbx
        0x49, 0x83, 0xec, 0x80,                   // sub $-0x80,%r12
        0xc3
    };
    memset(out, 0, sizeof(out));
    CHECK(fa_test_decode_hbm(hbm21, sizeof(hbm21), 0, NULL, 0, out) == 1 &&
          out[0] == 0x60 && out[1] == 0x68 && out[2] == 0x0 && out[3] == 0x8 && out[4] == 0x80,
          "decode 2.1 HeatBufferManager::update");

    // 2.0 HeatBufferManager::update + updateGroupInThread
    static const uint8_t hbm20[] = {
        0x55, 0x48, 0x89, 0xe5,
        0x41, 0x57, 0x41, 0x56, 0x53, 0x50,       // 10B
        0x48, 0x8b, 0x47, 0x60,                   // mov 0x60(%rdi),%rax (14B)
        0x48, 0x2b, 0x47, 0x58,                   // sub 0x58(%rdi),%rax
        0x48, 0xc1, 0xf8, 0x03,                   // sar $3,%rax
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
    };
    static const uint8_t hbm20_grp[] = {
        0x55, 0x48, 0x89, 0xe5,
        0x4c, 0x8b, 0x39,                         // mov (%rcx),%r15
        0x48, 0x8b, 0x59, 0x08,                   // mov 0x8(%rcx),%rbx
        0x49, 0x83, 0xef, 0x80,                   // sub $-0x80,%r15
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
    };
    memset(out, 0, sizeof(out));
    CHECK(fa_test_decode_hbm(hbm20, sizeof(hbm20), 0, hbm20_grp, sizeof(hbm20_grp), out) == 1 &&
          out[0] == 0x58 && out[1] == 0x60 && out[2] == 0x0 && out[3] == 0x8 && out[4] == 0x80,
          "decode 2.0 HeatBufferManager::update");

    // 1.1 HeatBufferManager::update
    static const uint8_t hbm11[] = {
        0x55, 0x48, 0x89, 0xe5,
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, // 13B
        0x48, 0x89, 0xfb,                         // mov %rdi,%rbx (16B)
        0x4c, 0x8b, 0x6b, 0x58,                   // mov 0x58(%rbx),%r13
        0x48, 0x8b, 0x43, 0x50,                   // mov 0x50(%rbx),%rax
        0x48, 0x8b, 0x3a,                         // mov (%rdx),%rdi
        0x48, 0x39, 0x7a, 0x08,                   // cmp %rdi,0x8(%rdx)
        0x90, 0x90
    };
    memset(out, 0, sizeof(out));
    CHECK(fa_test_decode_hbm(hbm11, sizeof(hbm11), 1, NULL, 0, out) == 1 &&
          out[0] == 0x50 && out[1] == 0x58 && out[2] == 0x0 && out[3] == 0x8,
          "decode 1.1 HeatBufferManager::update");

    CHECK(fa_test_decode_hbm(hbm21, 10, 0, NULL, 0, out) == 0, "reject truncated hbm");
}

int main(void) {
    if (!has_test_hooks()) {
        printf("decoder_patch: needs an FA_TESTING build, skipping\n");
        return test_finish("decoder_patch");
    }

    test_x86_decoder();
    test_prologue_and_patching();
    test_factorio_decoders();
    test_en_cat_and_hbm_decoders();
    test_safety_rb_and_calibrator();
    CHECK(fa_test_bm_retire_safety() == 0, "pm->bm retirement preserves stale reader bm[-1]");
    CHECK(fa_test_page_live_bm_and_prefetch() == 0, "page_live_bm cross-word and fa_safe_prefetch bounds");

    heap_check("end");
    return test_finish("decoder_patch");
}
