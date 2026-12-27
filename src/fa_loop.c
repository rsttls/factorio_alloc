// Some releases inline the hot loop inside a larger method. Preserve the full
// register set of those SSE2 methods, including caller-saved registers live at
// the continuation. Only use this for non-leaf functions with no live red zone.
#if defined(__x86_64__)
typedef struct {
    double xmm[16][2];
    uintptr_t rax, rcx, rdx, rbx, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15, pc;
} FaLoopFrame;
_Static_assert(offsetof(FaLoopFrame, pc) == 376, "loop bridge stack layout");
typedef void (*FaLoopFn)(FaLoopFrame *);

extern void fa_loop_bridge(void) __attribute__((visibility("hidden")));
__asm__(".pushsection .text.fa_loop,\"ax\",@progbits\n"
        ".hidden fa_loop_bridge\n"
        ".globl fa_loop_bridge\n"
        "fa_loop_bridge:\n"
        " .irp r,r15,r14,r13,r12,r11,r10,r9,r8,rdi,rsi,rbp,rbx,rdx,rcx,rax\n"
        " pushq %\\r\n .endr\n"
        " subq $256,%rsp\n"
        " .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n"
        " movdqu %xmm\\n,16*\\n(%rsp)\n .endr\n"
        " movq %rsp,%rbx\n movq %rsp,%rdi\n andq $-16,%rsp\n"
        " movq 376(%rbx),%rax\n call *10(%rax)\n"
        " movq %rbx,%rsp\n"
        " .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n"
        " movdqu 16*\\n(%rsp),%xmm\\n\n .endr\n"
        " addq $256,%rsp\n"
        " .irp r,rax,rcx,rdx,rbx,rbp,rsi,rdi,r8,r9,r10,r11,r12,r13,r14,r15\n"
        " popq %\\r\n .endr\n"
        " ret\n .popsection\n");

typedef struct {
    const uint8_t *code;
    size_t len;
} FaLoopText;

// Check every instruction boundary and reject branches into a patch. A
// replacement can skip a whole loop, but must never straddle its entry test.
static int fa_loop_boundaries(FaLoopText t, size_t start, size_t end, size_t width) {
    if (start >= end || end > t.len || width > end - start) return 0;
    int entry = 0, exit = end == t.len;
    for (size_t pos = 0; pos < t.len;) {
        X86Insn ins;
        if (!x86_decode_insn(t.code + pos, t.len - pos, &ins)) return 0;
        entry |= pos == start;
        exit |= pos == end;
        size_t next = pos + ins.len;
        if (ins.is_branch && ins.has_imm && !ins.is_ret) {
            size_t target = next + ins.imm;
            if ((pos < start || pos >= end) && target > start && target < start + width) return 0;
        }
        pos = next;
    }
    return entry && exit;
}

static FaCodePatch fa_loop_header(const uint8_t *entry, FaLoopFn fn) {
    // call [rip+2]; jmp past the bridge and callback pointers; jmp resume
    FaCodePatch p = {(uintptr_t)entry, 24, {0xff, 0x15, 2, 0, 0, 0, 0xeb, 16}};
    void (*bridge)(void) = fa_loop_bridge;
    memcpy(p.bytes + 8, &bridge, 8);
    memcpy(p.bytes + 16, &fn, 8);
    return p;
}

static FaCodePatch fa_loop_call(const uint8_t *entry, FaLoopFn fn, const uint8_t *resume) {
    FaCodePatch p = fa_loop_header(entry, fn);
    p.len = 29;
    p.bytes[24] = 0xe9;
    int32_t rel = (int32_t)(resume - entry - 29);
    memcpy(p.bytes + 25, &rel, 4);
    return p;
}

// FNV-1a over just the fixed instructions of a recognized inner loop. No
// addresses, build IDs or absolute offsets in the executable are required.
static uint64_t fa_loop_signature(const uint8_t *p, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ULL;
    return h;
}

static FaLoopText fa_loop_symbol(const char *name) {
    FaImage image = fa_main_image();
    FaLoopText found = {0};
    for (uint32_t i = 0; i < sym_count; i++) {
        const SymEntry *s = &sym_table[i];
        const char *n = sym_name_at(s->name_off);
        if (!n || strcmp(n, name)) continue;
        uintptr_t pc = exe_load_bias + s->start;
        if (found.code || s->end <= s->start || s->end - s->start > 65536 ||
            !fa_image_contains(image, pc, s->end - s->start, PF_R | PF_X))
            return (FaLoopText){0};
        found = (FaLoopText){(const uint8_t *)pc, s->end - s->start};
    }
    return found;
}
#endif
