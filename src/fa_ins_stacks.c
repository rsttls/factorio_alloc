// ============================================================================
// Stack search of inserters (FA_INS_STACKS), Linux 2.1.28
//
// An inserter which takes from an inventory walks its stacks from the last to
// the first. Empty stacks, stacks of the same item as the stack before and, with
// an item in hand, stacks of other items are passed over one by one, which on
// large and mostly empty chests is nearly all of them. Pass over them four at a
// time where possible and hand the first other stack back to the native loop,
// which then does what it would have done on arriving there.
//
// Modes: 0 = off, 1 = live, 2 = shadow, every stack the native loop takes up is
// checked against the one found here
// ============================================================================
enum {
    ISK_FN_SIZE = 0x2f66,
    ISK_ENTRY = 0xf66, ISK_NEXT = 0xf7c, ISK_STACK = 0xf8a, // Inserter::update: before the loop, next stack, loop body
    ISK_FILTER = 0x101c, ISK_END = 0x118e,                  // call to matchesFilter, all stacks done
    ISK_HAND = 0x154,                                       // Inserter: item and quality in hand
    ISK_STEP = 24, ISK_KEY = 4, ISK_DATA = 8                // ItemStack: size, item and quality, item with data
};
typedef struct { int64_t left; const uint8_t *last; } FaIskPos; // rax, rdx

static int cfg_ins_stacks, ins_stacks_active;
static struct { unsigned long scans, stacks, checks, mism; } isk_stats;
static struct { const uint8_t *at; int open; } isk_expect; // shadow mode

static inline __attribute__((always_inline)) uint32_t isk_key(const uint8_t *stack) {
    uint32_t v;
    memcpy(&v, stack + ISK_KEY, sizeof(v));
    return v & 0xffffffU; // item in the low half, then quality
}
static inline __attribute__((always_inline)) uint64_t isk_data(const uint8_t *stack) {
    uint64_t v;
    memcpy(&v, stack + ISK_DATA, sizeof(v));
    return v;
}

// stack is the next one to look at and left the negative size of the stacks from
// there to the first one. last is the last stack taken up, or NULL
static FaIskPos isk_skip(const uint8_t *stack, int64_t left, const uint8_t *last, const uint8_t *inserter) {
    const uint32_t hand = isk_key(inserter + ISK_HAND - ISK_KEY);
    const int64_t start = left;
    while (left) {
        const uint32_t key = isk_key(stack);
        uint32_t same = 0;
        if (key & 0xffffU) {
            if (last && isk_key(last) == key) {
                if (isk_data(last) | isk_data(stack)) break; // the items decide
                same = key;
            } else if ((hand & 0xffffU) && key != hand) {
                last = stack;
                if (isk_data(stack)) goto one;
                same = key;
            } else {
                break;
            }
        }
        while (left <= -5 * ISK_STEP) {
            const uint8_t *s = stack - ISK_STEP;
            uint32_t a = isk_key(s), b = isk_key(s - ISK_STEP), c = isk_key(s - 2 * ISK_STEP), d = isk_key(s - 3 * ISK_STEP);
            __builtin_prefetch(stack - 448, 0, 3);
            if (same) {
                if (((a ^ same) | (b ^ same) | (c ^ same) | (d ^ same)) ||
                    (isk_data(s) | isk_data(s - ISK_STEP) | isk_data(s - 2 * ISK_STEP) | isk_data(s - 3 * ISK_STEP))) break;
            } else if ((a | b | c | d) & 0xffffU) {
                break;
            }
            stack -= 4 * ISK_STEP;
            left += 4 * ISK_STEP;
        }
    one:
        stack -= ISK_STEP;
        left += ISK_STEP;
    }
    isk_stats.scans++;
    isk_stats.stacks += (unsigned long)(left - start) / ISK_STEP;
    return (FaIskPos){ left, last };
}

// Shadow: the native loop is about to look at stack
static void isk_shadow(const uint8_t *stack, int64_t left, const uint8_t *last, const uint8_t *inserter) {
    if (last && isk_expect.open && stack >= isk_expect.at) return; // still on the way
    FaIskPos p = isk_skip(stack, left, last, inserter);
    isk_expect.at   = p.left ? stack - (p.left - left) : NULL;
    isk_expect.open = 1;
}

// Shadow: the native loop takes up stack
static void isk_shadow_take(const uint8_t *stack) {
    isk_stats.checks++;
    if (!isk_expect.open || stack != isk_expect.at) isk_stats.mism++;
    isk_expect.open = 0;
}

static void ins_stacks_report(void) {
    char buf[192];
    snprintf(buf, sizeof(buf), "[FA INS_STACKS] mode=%d on=%d scans=%lu stacks=%lu checks=%lu mism=%lu\n", cfg_ins_stacks,
             ins_stacks_active, isk_stats.scans, isk_stats.stacks, isk_stats.checks, isk_stats.mism);
    fa_write_stderr(buf, strlen(buf));
}

static int ins_stacks_install(void) {
    FaBuild2128 build = fa_build_id_2128(exe_build_id, exe_build_id_valid);
    if (!sym_table || !build) return 0;
    uintptr_t fn = fa_symbol_at_size("_ZN8Inserter6updateEv", ISK_FN_SIZE);
    if (!fn || !fa_code_matches_2128(build, (const uint8_t *)fn, ISK_FN_SIZE, UINT64_C(0x43bc2693d5c82a3a),
                                     UINT64_C(0x77e6b7eddb71de00), UINT64_C(0x6b617429a56c19b6))) return 0;
    const uint8_t *code = (const uint8_t *)fn;
    uint8_t *page = fa_rscan_alloc_near(fn);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patch[3];
    size_t n = 0, calls = 0;

    // r12 is the stack, r14 the size left, r15 the last stack taken up, rbx the inserter.
    // The native loop makes calls, so nothing else is live
    if (cfg_ins_stacks == 2) {
        patch[n++] = (FaRsPatch){ fn + ISK_FILTER, rs_pc(&e), 5 };
        calls = 1;
        rs_bytes(&e, "\x57\x56\x48\x83\xec\x08\x4c\x89\xe7", 9); // push rdi; push rsi; sub 8, rsp; mov r12, rdi
        rs_call_fn(&e, (uintptr_t)&isk_shadow_take);
        rs_bytes(&e, "\x48\x83\xc4\x08\x5e\x5f", 6);             // add 8, rsp; pop rsi; pop rdi
        rs_jmp_abs(&e, fa_ins_rel32_target(code, fn, ISK_FILTER + 1, ISK_FILTER + 5));
    }
    patch[n++] = (FaRsPatch){ fn + ISK_NEXT, rs_pc(&e), 8 };
    rs_bytes(&e, (const void *)(fn + ISK_NEXT), 8);              // next stack
    rs_bytes(&e, "\x75\x00", 2);                                 // jne search
    size_t more = e.pos;
    rs_jmp_abs(&e, fn + ISK_END);
    patch[n++] = (FaRsPatch){ fn + ISK_ENTRY, rs_pc(&e), 5 };
    rs_bytes(&e, "\x45\x31\xff", 3);                             // xor r15d, r15d
    size_t used = 0;
    if (cfg_ins_stacks != 2) {
        rs_bytes(&e, "\x66\x41\x83\x7c\x24\x04\x00\x75\x00", 9); // cmpw 0, 4(r12); jne stack, often the last is in use
        used = e.pos;
    }
    if (!e.oom) page[more - 1] = (uint8_t)(e.pos - more);
    rs_bytes(&e, "\x4c\x89\xe7\x4c\x89\xf6\x4c\x89\xfa\x48\x89\xd9", 12); // mov r12, rdi; r14, rsi; r15, rdx; rbx, rcx
    if (cfg_ins_stacks == 2) {
        rs_call_fn(&e, (uintptr_t)&isk_shadow);
    } else {
        rs_call_fn(&e, (uintptr_t)&isk_skip);
        rs_bytes(&e, "\x49\x89\xd7\x4c\x29\xf0", 6);             // mov rdx, r15; sub r14, rax
        rs_bytes(&e, "\x49\x29\xc4\x49\x01\xc6\x75\x00", 8);     // sub rax, r12; add rax, r14; jne stack
        size_t at = e.pos;
        rs_jmp_abs(&e, fn + ISK_END);
        if (!e.oom) page[at - 1] = (uint8_t)(e.pos - at);
    }
    if (used && !e.oom) page[used - 1] = (uint8_t)(e.pos - used);
    rs_jmp_abs(&e, fn + ISK_STACK);
    if (e.oom || (used && e.pos - used > 127) || mprotect(page, 4096, PROT_READ | PROT_EXEC) || !fa_patch_branches(patch, n, calls)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
