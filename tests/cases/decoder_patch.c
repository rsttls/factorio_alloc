// Tests for the x86 decoder, CB layout discovery, and detour patching guards.
#include "common.h"
#include "update_loop.h"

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

    // Opcodes the decoder has no length for are rejected with enough bytes after them
    const uint8_t bad_ops[] = { 0x06, 0x1e, 0x27, 0x60, 0x9a, 0xea, 0xce, 0xcf, 0xd4, 0xd5, 0xd6 };
    for (size_t i = 0; i < sizeof(bad_ops); i++) {
        const uint8_t code[16] = { bad_ops[i], 0xc0 };
        CHECK(fa_test_decode_insn(code, sizeof(code), &ins) == 0, "legacy bad op 0x%02x rejected", bad_ops[i]);
    }
    const uint8_t bad_ops2[] = { 0x06, 0x07, 0x0e, 0x0f, 0x30, 0x32, 0x33, 0x37, 0xaa };
    for (size_t i = 0; i < sizeof(bad_ops2); i++) {
        const uint8_t code[16] = { 0x0f, bad_ops2[i], 0xc0 };
        CHECK(fa_test_decode_insn(code, sizeof(code), &ins) == 0, "bad op 0f %02x rejected", bad_ops2[i]);
    }
    static const struct { const char *name; uint8_t code[16]; } bad_seq[] = {
        { "XOP vprotd",       { 0x8f, 0xe8, 0x78, 0xc2, 0xc1, 0x0a } },
        { "SSE4a insertq",    { 0xf2, 0x0f, 0x78, 0xc1, 0x10, 0x08 } },
        { "SSE4a extrq",      { 0x66, 0x0f, 0x78, 0xc0, 0x10, 0x08 } },
        { "REX before 66",    { 0x48, 0x66, 0x89, 0xc0 } },
        { "REX before VEX",   { 0x48, 0xc5, 0xf8, 0x77 } },
        { "66 before jmp",    { 0x66, 0xe9, 0x10, 0x00 } },
        { "66 before jcc",    { 0x66, 0x0f, 0x84, 0x10, 0x00 } },
    };
    for (size_t i = 0; i < sizeof(bad_seq) / sizeof(bad_seq[0]); i++) {
        CHECK(fa_test_decode_insn(bad_seq[i].code, 16, &ins) == 0, "%s rejected", bad_seq[i].name);
    }
    // The neighbours of the rejected encodings stay valid
    const uint8_t ins_pop[] = { 0x8f, 0x43, 0x08 };
    check_truncated_fail(ins_pop, sizeof(ins_pop), "pop 8(rbx)", &ins);
    const uint8_t ins_tls_call[] = { 0x66, 0x66, 0x48, 0xe8, 0x10, 0x00, 0x00, 0x00 };
    check_truncated_fail(ins_tls_call, sizeof(ins_tls_call), "data16 rex.W call", &ins);
    CHECK(ins.is_branch == 1 && ins.imm == 0x10, "data16 rex.W call target");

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

// The assembler writes down the length of every instruction, none of them runs
extern const uint8_t insn_code[], insn_code_end[], insn_lens[], insn_lens_end[];
#define I(text) "insn " text "\n"
__asm__(
    ".pushsection .rodata.insn_lens,\"a\"\n"
    "insn_lens:\n"
    ".popsection\n"
    ".macro insn text:vararg\n"
    "881: \\text\n"
    "882: .pushsection .rodata.insn_lens,\"a\"\n"
    ".byte 882b - 881b\n"
    ".popsection\n"
    ".endm\n"
    ".pushsection .rodata\n"
    "insn_code:\n"
    // One byte opcodes with and without immediates. As a ModRM byte 0x44 would be longer.
    I("add $0x44, %al") I("or $0x44, %al") I("adc $0x44, %al") I("sbb $0x44, %al") I("and $0x44, %al") I("sub $0x44, %al")
    I("xor $0x44, %al") I("cmp $0x44, %al") I("test $0x44, %al") I("push $0x44") I("in $0x44, %al") I("out %eax, $0x44") I("int $0x44")
    I("add $0x12345678, %eax") I("or $0x12345678, %eax") I("adc $0x12345678, %eax") I("sbb $0x12345678, %eax")
    I("and $0x12345678, %eax") I("sub $0x12345678, %eax") I("xor $0x12345678, %eax") I("cmp $0x12345678, %eax")
    I("test $0x12345678, %eax") I("push $0x12345678") I("add $0x1234, %ax") I("test $0x1234, %ax") I("cmp $0x12345678, %rax")
    I("mov $0x44, %al") I("mov $0x44, %cl") I("mov $0x44, %bh") I("mov $0x44, %r15b") I("mov $0x1234, %bx") I("mov $1, %ecx")
    I("mov $1, %r8d") I("movabs $0x123456789abcdef0, %rdx") I("movabs $0x123456789abcdef0, %r9")
    I("push %rax") I("push %r12") I("pop %rdi") I("pop %r15") I("push 8(%rbx)") I("pop 8(%rbx)") I("nop") I("xchg %eax, %ebx")
    I("cltq") I("cqto") I("cwtl") I("leave") I("ret") I("ret $16") I("enter $32, $1") I("int3") I("hlt") I("pushf") I("popf")
    I("rep movsb") I("rep movsq") I("rep stosq") I("repne scasb") I("lodsb") I("cmpsb") I("cld") I("stc") I("xlat")
    I("movabs 0x123456789abcdef0, %al") I("movabs %eax, 0x123456789abcdef0") I("fwait")
    // One byte opcodes with ModRM
    I("add %eax, %ebx") I("add 8(%rax), %bl") I("xor %r8, %r9") I("cmp %al, 0x1000(%rdi)") I("movslq %eax, %rdx")
    I("imul $5, %rax, %rbx") I("imul $0x12345678, %rax, %rbx") I("imul $0x1234, %ax, %bx") I("test %rdi, %rdi")
    I("addb $1, (%rdi)") I("addl $0x12345678, (%rdi)") I("addw $0x1234, (%rdi)") I("addq $1, 8(%r13)") I("subq $0x1000, %rsp")
    I("shl $3, %eax") I("shlb $3, (%rdi)") I("sar %eax") I("shr %cl, %rdx") I("rorb %cl, (%rsi)")
    I("movb $1, (%rdi)") I("movw $0x1234, 8(%rdi)") I("movl $1, 0x1000(%rdi)") I("movq $1, (%rdi,%rcx,8)")
    I("testb $1, (%rdi)") I("testb $1, %r9b") I("testw $0x1234, (%rdi)") I("testl $1, (%rdi)") I("testq $1, %rbx")
    I("not %rax") I("negl (%rdi)") I("mul %rcx") I("idivl 4(%rsi)") I("incq (%rdi)") I("decb 1(%rdi)") I("lea (%rax,%rax,2), %rdx")
    I("fldl (%rdi)") I("fstpt 16(%rsp)") I("fxch %st(1)") I("xchg %rax, (%rdi)") I("mov %fs:0x28, %rax") I("mov %cl, (%r12)")
    // Every form of memory operand
    I("mov (%rbx), %rax") I("mov (%rbp), %rax") I("mov (%rsp), %rax") I("mov (%r12), %rax") I("mov (%r13), %rax")
    I("mov 0x7f(%rsp), %rax") I("mov 0x80(%rsp), %rax") I("mov -0x81(%r13), %rax") I("mov (%rbp,%rbx), %rax")
    I("mov 0x1000(%r13,%r12,4), %r11") I("mov 0x1000(,%r14,8), %rax") I("mov 0x1000, %eax") I("mov 0x1000(%rip), %rax")
    I("movl $1, 0x1000(%rip)") I("mov (%eax), %ebx") I("mov %gs:(%rax,%rcx), %edx")
    // Branches
    I("jmp .") I("jmp .+0x1000") I("je .") I("jg .+0x1000") I("call .+0x1000") I("jrcxz .") I("loop .") I("call *%rax")
    I("call *8(%rax)") I("jmp *(%rdi)") I("jmp *0x1000(%rip)") I("jmp *(%r13,%rax,8)") I("notrack jmp *%rax")
    // Two byte opcodes
    I("push %fs") I("pop %gs") I("sysenter") I("wbinvd") I("syscall") I("ud2") I("cpuid") I("rdtsc") I("emms") I("bswap %eax") I("bswap %r9") I("mfence") I("ldmxcsr (%rsp)")
    I("nopw 0(%rax,%rax)") I("nopl 0x200(%rax,%rax)") I("endbr64") I("prefetcht0 (%rdi)") I("prefetchw 64(%rdi)")
    I("cmovne %rax, %rbx") I("cmovb (%rdi), %ecx") I("sete %al") I("setb 8(%rdi)") I("movzbl %al, %eax") I("movswq (%rdi), %rax")
    I("bsr %rax, %rbx") I("tzcnt %eax, %ebx") I("popcnt (%rdi), %rax") I("bt $5, %rax") I("btsq $5, (%rdi)") I("bt %rax, %rbx")
    I("shld $4, %rax, %rbx") I("shrd $4, %eax, (%rdi)") I("shld %cl, %rax, %rbx") I("shrd %cl, %rax, %rbx") I("imul %rax, %rbx")
    I("lock xadd %rax, 0x58(%rbx)") I("lock cmpxchg %ecx, (%rdi)") I("lock cmpxchg16b (%rdi)") I("lock orl $0, (%rsp)")
    I("movups (%rdi), %xmm0") I("movaps %xmm9, 16(%rsp)") I("movss 4(%rdi), %xmm1") I("movdqu %xmm0, (%rsi)") I("movq %xmm0, %rax")
    I("cvtsi2sd %rax, %xmm0") I("addsd (%rdi), %xmm2") I("ucomiss %xmm1, %xmm0") I("pxor %xmm0, %xmm0") I("movmskps %xmm0, %eax")
    I("pshufd $0x1b, %xmm0, %xmm1") I("pshufhw $1, (%rdi), %xmm1") I("psrlw $1, %xmm0") I("pslld $1, %xmm0") I("psrldq $8, %xmm0")
    I("cmpps $1, %xmm0, %xmm1") I("cmpltsd (%rdi), %xmm1") I("shufps $1, %xmm0, %xmm1") I("pinsrw $1, %eax, %xmm0")
    I("pextrw $1, %xmm0, %eax")
    // Three byte opcodes
    I("pshufb %xmm1, %xmm0") I("crc32q (%rdi), %rax") I("movbe (%rdi), %eax") I("ptest %xmm0, %xmm1") I("aesenc (%rdi), %xmm9")
    I("pinsrd $1, %eax, %xmm0") I("pextrq $1, %xmm0, (%rdi)") I("roundsd $1, %xmm0, %xmm1") I("palignr $8, (%rdi), %xmm8")
    // VEX in both lengths and all maps
    I("vzeroupper") I("vzeroall") I("vmovaps %ymm0, %ymm1") I("vmovups 32(%rdi), %ymm9") I("vmovsd %xmm0, 8(%r12)")
    I("vaddpd (%rdi,%rcx,8), %ymm1, %ymm2") I("vaddpd (%r8,%r9,8), %ymm11, %ymm12") I("vxorps %xmm0, %xmm0, %xmm0") I("vldmxcsr (%rsp)")
    I("vpshufd $1, %ymm0, %ymm1") I("vpsrlw $1, %ymm8, %ymm9") I("vpslld $1, %ymm0, %ymm1") I("vpsrldq $8, %ymm0, %ymm1")
    I("vcmpltpd (%rdi), %ymm0, %ymm1") I("vpinsrw $1, %eax, %xmm0, %xmm1") I("vpextrw $1, %xmm0, %eax") I("vshufps $1, %xmm8, %xmm0, %xmm1")
    I("vpshufb %ymm0, %ymm1, %ymm2") I("vfmadd231pd (%rdi), %ymm1, %ymm2") I("vbroadcastss (%rdi), %ymm0") I("vpgatherdd %ymm2, (%rdi,%ymm1,4), %ymm0")
    I("andn %eax, %ebx, %ecx") I("shlx %rax, (%rdi), %rbx") I("mulx %rax, %rbx, %rcx") I("rorx $5, %rax, %rbx")
    I("vextracti128 $1, %ymm0, (%rdi)") I("vperm2i128 $0x20, %ymm0, %ymm1, %ymm2") I("vblendvps %xmm3, (%rdi), %xmm1, %xmm2")
    // EVEX in all maps
    I("vaddps %zmm0, %zmm1, %zmm2") I("vmovups 64(%rdi), %zmm17") I("vmovdqu64 0x1234(%rsp), %zmm0") I("vcmpps $1, (%rdi), %zmm0, %k1")
    I("vpsrld $1, %zmm0, %zmm1") I("vpshufd $1, (%rdi), %zmm1") I("vpermd (%rdi), %zmm0, %zmm1{%k1}{z}") I("vpternlogd $1, %zmm0, %zmm1, %zmm2")
    I("vpcmpud $1, (%rdi){1to16}, %zmm1, %k2")
    "insn_code_end:\n"
    ".popsection\n"
    ".pushsection .rodata.insn_lens,\"a\"\n"
    "insn_lens_end:\n"
    ".popsection\n");

static void test_assembled_lengths(void) {
    const uint8_t *code = insn_code;
    for (const uint8_t *len = insn_lens; len < insn_lens_end; len++) {
        uint8_t buf[32];
        char name[32] = "";
        memset(buf, 0x90, sizeof(buf));
        memcpy(buf, code, *len);
        for (int i = 0; i < *len && i < 10; i++) snprintf(name + 3 * i, 4, "%02x ", code[i]);
        check_truncated_fail(buf, *len, name, NULL);
        code += *len;
    }
    CHECK(code == insn_code_end && insn_lens_end - insn_lens > 200, "%d instructions", (int)(insn_lens_end - insn_lens));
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

static void test_goocb_decoder(void) {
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

// Working update functions with one more piece of code each. They call the address
// update_finish as finish and none of them runs.
typedef struct {
    uint32_t start, len, ok;
    char     name[52];
} UpdateCase;
extern const uint8_t update_code[], update_finish[];
extern const UpdateCase update_cases[], update_cases_end[];

#define LONG_LOOP(name, ok, place, text) "long_loop \"" name "\", " #ok ", " #place "=\"" text "\"\n"
#define SHORT_LOOP(name, ok, layout, text) "short_loop \"" name "\", " #ok ", " layout ", \"" text "\"\n"
#define LAYOUT_20 "0x08, 0x10, 0x38, 0x48, 56, 0x40, 16"
#define LAYOUT_0  "0x00, 0x08, 0x38, 0x48, 128, 0x58, 0"
__asm__(
    ".pushsection .rodata.update_cases,\"a\"\n"
    ".balign 64\n"
    "update_cases:\n"
    ".popsection\n"
    ".macro update_case name, ok\n"
    ".pushsection .rodata.update_cases,\"a\"\n"
    ".long 881f - update_code, 882f - 881f, \\ok\n"
    ".asciz \"\\name\"\n"
    ".balign 64\n"
    ".popsection\n"
    "881:\n"
    ".endm\n"
    ".macro long_loop name, ok, entry, args, after, last\n"
    "update_case \"\\name\", \\ok\n"
    UPDATE_LOOP("update_finish", "\\entry", "\\args", "\\after", "\\last")
    "882:\n"
    ".endm\n"
    // Another way to compile the same source, reads the list again like 2.0
    ".macro short_loop name, ok, begin, end, tick, out, stride, next, method, exit\n"
    "update_case \"\\name\", \\ok\n"
    "push %rbp\n push %r15\n push %r14\n push %r13\n push %r12\n push %rbx\n push %rax\n"
    "mov %rdi, %rbx\n"
    "mov %esi, %eax\n"
    "imul $\\stride, %rax, %r14\n"
    "add \\out(%rdi), %r14\n"
    "mov \\tick(%rdi), %r15\n"
    "1: mov $8, %r12d\n"
    "lock xadd %r12, \\next(%rbx)\n"
    "lea 8(%r12), %rax\n"
    "mov \\end(%rbx), %r13\n"
    "sub \\begin(%rbx), %r13\n"
    "sar $3, %r13\n"
    "cmp %rax, %r13\n"
    "cmovae %rax, %r13\n"
    "mov %r12, %rbp\n"
    "cmp %r13, %r12\n"
    "jae 3f\n"
    "2: mov \\begin(%rbx), %rax\n"
    "mov (%rax,%rbp,8), %rdi\n"
    "mov (%rdi), %rax\n"
    "mov %r15, %rsi\n"
    "mov %r14, %rdx\n"
    "call *\\method(%rax)\n"
    "inc %rbp\n"
    "cmp %rbp, %r13\n"
    "jne 2b\n"
    "3: mov %r14, %rdi\n"
    "mov %r12, %rsi\n"
    "call update_finish\n"
    "mov \\end(%rbx), %rax\n"
    "sub \\begin(%rbx), %rax\n"
    "sar $3, %rax\n"
    "cmp %rax, %r13\n"
    "jb 1b\n"
    "\\exit\n"
    "add $8, %rsp\n"
    "pop %rbx\n pop %r12\n pop %r13\n pop %r14\n pop %r15\n pop %rbp\n"
    "ret\n"
    "882:\n"
    ".endm\n"
    ".pushsection .rodata\n"
    "update_code:\n"
    LONG_LOOP("nothing",                  1, entry, "")
    SHORT_LOOP("nothing and a layout like 2.0", 1, LAYOUT_20, "")
    SHORT_LOOP("nothing and an offset 0",  1, LAYOUT_0, "")
    // Harmless code
    LONG_LOOP("spill to the stack",       1, entry, "mov %r14, -48(%rbp)")
    LONG_LOOP("address computation",      1, entry, "lea 0x58(%rdi), %rdx")
    LONG_LOOP("long nop",                 1, args,  "nopw 0(%rax,%rax)")
    LONG_LOOP("jump inside",              1, after, "test %r15, %r15; je 9f; 9:")
    // Other work
    LONG_LOOP("direct call",              0, args,  "call .+5")
    LONG_LOOP("second finish",            0, last,  "call update_finish")
    LONG_LOOP("call of another slot",     0, after, "call *16(%rax)")
    LONG_LOOP("call of a register",       0, after, "call *%r14")
    LONG_LOOP("call through the GOT",     0, after, "call *0(%rip)")
    LONG_LOOP("system call",              0, after, "syscall")
    LONG_LOOP("jump out",                 0, args,  "jmp .+0x1000")
    LONG_LOOP("conditional jump out",     0, args,  "test %r15, %r15; je .+0x1000")
    LONG_LOOP("indirect jump",            0, args,  "jmp *%rax")
    LONG_LOOP("flag check",               0, args,  "cmpb $0, 0x58(%rdi)")
    LONG_LOOP("read of a behavior",       0, args,  "mov 0x28(%rdi), %r11")
    LONG_LOOP("read of a global",         0, args,  "mov 0(%rip), %r11")
    LONG_LOOP("read of a thread variable", 0, args, "mov %fs:-64(%rbp), %r11")
    LONG_LOOP("write to a behavior",      0, args,  "movb $1, 0x58(%rdi)")
    LONG_LOOP("counter",                  0, args,  "incl 0x58(%rdi)")
    LONG_LOOP("vector store",             0, args,  "movups %xmm0, 0x10(%rdi)")
    LONG_LOOP("string store",             0, after, "stosq")
    LONG_LOOP("unknown instruction",      0, after, ".byte 6")
    // Other arguments
    LONG_LOOP("a fourth argument",        0, args,  "mov %r15, %rcx")
    LONG_LOOP("an argument on the stack", 0, args,  "mov %r15, (%rsp)")
    LONG_LOOP("a floating point argument", 0, args, "cvtsi2sd %r15, %xmm0")
    LONG_LOOP("the next tick",            0, args,  "inc %rsi")
    LONG_LOOP("a tick of 32 bits",        0, args,  "mov %esi, %esi")
    LONG_LOOP("a tick that changes",      0, after, "inc %r14")
    LONG_LOOP("another output",           0, args,  "add $56, %rdx")
    LONG_LOOP("a finish of another batch", 0, last, "sub $8, %rsi")
    LONG_LOOP("a finish without output",  0, last,  "mov %rsi, %rdi")
    SHORT_LOOP("a result",                0, LAYOUT_20, "mov %r13, %rax")
    // Other behaviors
    LONG_LOOP("skipped behaviors",        0, after, "inc %r15")
    LONG_LOOP("a condition on the index", 0, args,  "cmp $20, %r15; jne 9f; mov %r13, %rdx; 9:")
    LONG_LOOP("a null check",             0, args,  "test %rdi, %rdi; je 4b")
    LONG_LOOP("a condition on the tick",  0, entry, "cmp $9, %r14; jb 1f")
    LONG_LOOP("a condition on the count", 0, entry, "cmp $100, %rax; je 1f")
    LONG_LOOP("an index of 32 bits",      0, after, "mov %r15d, %r15d")
    LONG_LOOP("a list pointer that moves", 0, entry, "add $8, %r13")
    LONG_LOOP("code that nothing reaches", 0, after, "jmp 9f; inc %r15; 9:")
    // Within reach of the jump instructions above
    "update_finish:\n"
    ".popsection\n"
    ".pushsection .rodata.update_cases,\"a\"\n"
    "update_cases_end:\n"
    ".popsection\n");
#undef LONG_LOOP
#undef SHORT_LOOP

// The replacement knows nothing about other work, so the original has to stay
static void test_cbm_decoder(void) {
    static const uint32_t layouts[][7] = {
        { 0x10, 0x18, 0x28, 0x30, 56, 0x80, 1 }, { 0x08, 0x10, 0x38, 0x48, 56, 0x40, 2 }, { 0, 0x08, 0x38, 0x48, 128, 0x58, 0 },
    };
    const uintptr_t finish = (uintptr_t)update_finish;
    uint32_t f[7];
    for (const UpdateCase *c = update_cases; c < update_cases_end; c++) {
        const size_t i = (size_t)(c - update_cases);
        int ok = fa_test_decode_cbm(update_code + c->start, c->len, finish, f);
        CHECK(ok == (int)c->ok, "update function with %s", c->name);
        CHECK(!ok || memcmp(f, layouts[i < 3 ? i : 0], sizeof(f)) == 0, "layout with %s", c->name);
    }
    CHECK(update_cases_end - update_cases > 40, "%d update functions", (int)(update_cases_end - update_cases));

    const size_t len = update_cases[0].len;
    CHECK(!fa_test_decode_cbm(update_code, len, finish + 16, f), "call of another function than finish");
    CHECK(!fa_test_decode_cbm(update_code, len, 0, f), "unknown finish");
    CHECK(!fa_test_decode_cbm(update_code, len - 2, finish, f), "function without its end");
    CHECK(!fa_test_decode_cbm(update_code, 32, finish, f), "short function");

    static uint8_t code[8192];
    const uintptr_t copy_finish = (uintptr_t)code + (size_t)(update_finish - update_code);
    REQUIRE(update_finish - update_code > 5000 + (ptrdiff_t)len, "finish behind the copy");
    memset(code, 0x90, sizeof(code));
    CHECK(!fa_test_decode_cbm(code, 96, copy_finish, f), "garbage");
    memcpy(code, update_code, len);
    CHECK(fa_test_decode_cbm(code, len + 600, copy_finish, f), "padding is no other work");
    CHECK(!fa_test_decode_cbm(code, 5000, copy_finish, f), "too long function");
    code[len + 600] = 0xc3;
    CHECK(!fa_test_decode_cbm(code, len + 601, copy_finish, f), "code far behind the loop");
}

int main(void) {
    if (!has_test_hooks()) {
        printf("decoder_patch: needs an FA_TESTING build, skipping\n");
        return test_finish("decoder_patch");
    }

    test_x86_decoder();
    test_assembled_lengths();
    test_prologue_and_patching();
    CHECK(fa_test_patch_batch(), "patch sites must install together");
    test_goocb_decoder();
    test_cbm_decoder();

    heap_check("end");
    return test_finish("decoder_patch");
}
