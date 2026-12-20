// ============================================================================
// Portable Machine-Code Epilogue Unwrapper for Statically-Linked operator new
// ============================================================================
// Inspects the literal return-site instruction stream at `pc` to check if `pc`
// is an allocator wrapper (such as libstdc++'s `operator new(size_t)`,
// `operator new[](size_t)`, or `operator new(size_t, nothrow_t)`).
// Only unwraps when the epilogue up to `ret` (`0xc3`) consists exclusively of
// constant stack pops / `add $imm8, %rsp`, guaranteeing 100% exact stack delta.

static inline int pc_is_readable_window(uintptr_t pc) {
    if (pc < 0x400000ULL) return 0;
    for (int i = 0; i < exe_x_count; i++) {
        if (pc >= exe_x_start[i] + 6ULL && pc + 68ULL <= exe_x_end[i]) {
            return 1;
        }
    }
    return 0;
}

static int32_t decode_wrapper_delta(uintptr_t pc) {
    if (!pc_is_readable_window(pc)) return 0;
    const uint8_t *ins = (const uint8_t *)pc;

    // Must immediately follow a relative `call rel32` (0xe8) or indirect `call *mem` (0xff 0x15)
    int after_call = (ins[-5] == 0xe8) || (ins[-6] == 0xff && ins[-5] == 0x15);
    if (!after_call) return 0;

    const uint8_t *ep = NULL;
    // Pattern A: `test %rax, %rax` (48 85 c0) followed by conditional branch
    if (ins[0] == 0x48 && ins[1] == 0x85 && ins[2] == 0xc0) {
        if (ins[3] == 0x74) {
            // `je rel8` (branch on NULL to cold OOM handler; fallthrough is epilogue)
            ep = ins + 5;
        } else if (ins[3] == 0x0f && ins[4] == 0x84) {
            // `je rel32`
            ep = ins + 9;
        } else if (ins[3] == 0x75) {
            // `jne rel8` (branch on non-NULL directly to epilogue)
            int8_t disp = (int8_t)ins[4];
            if (disp >= 0 && disp <= 32) ep = ins + 5 + disp;
        }
    } else if (ins[0] == 0x48 && ins[1] == 0x83 && ins[2] == 0xc4) {
        // Pattern B: direct wrapper epilogue (`add $imm8, %rsp; ...; ret`), e.g. nothrow new
        ep = ins;
    } else if ((ins[0] >= 0x59 && ins[0] <= 0x5f && ins[0] != 0x5c) ||
               (ins[0] == 0x41 && ins[1] >= 0x58 && ins[1] <= 0x5f)) {
        // Pattern C: direct pop epilogue (`pop r64; ...; ret`, excluding %rax/%rsp)
        ep = ins;
    }

    if (!ep) return 0;

    int32_t qwords = 1; // return address slot itself
    for (int steps = 0; steps < 7; steps++) {
        if (ep[0] == 0xc3) {
            // Valid x86_64 SysV ABI call frame before `call` must be 16B-aligned,
            // so total qwords (1 ret addr + odd frame qwords) is always even >= 2.
            return (qwords >= 2 && (qwords & 1) == 0 && qwords <= 10) ? qwords : 0;
        }
        if (ep[0] == 0x48 && ep[1] == 0x83 && ep[2] == 0xc4) {
            uint8_t imm = ep[3];
            if (imm == 0 || (imm & 7) != 0 || imm > 64) return 0;
            qwords += (int32_t)(imm >> 3);
            ep += 4;
        } else if (ep[0] >= 0x59 && ep[0] <= 0x5f && ep[0] != 0x5c) {
            // `pop %rcx..%rdi` (excluding %rax and %rsp)
            qwords += 1;
            ep += 1;
        } else if (ep[0] == 0x41 && ep[1] >= 0x58 && ep[1] <= 0x5f) {
            // `pop %r8..%r15`
            qwords += 1;
            ep += 2;
        } else {
            return 0;
        }
    }
    return 0;
}

FA_NOAVX_ATTR
static inline int32_t lookup_wrapper_delta(uintptr_t pc) {
    if (!pc_is_readable_window(pc)) return 0;
    const uint8_t *ins = (const uint8_t *)pc;
    uint8_t b0 = ins[0];
    if (b0 != 0x48 && (b0 < 0x59 || b0 > 0x5f || b0 == 0x5c) && b0 != 0x41) return 0;
    if (b0 == 0x48) {
        if (!((ins[1] == 0x85 && ins[2] == 0xc0) ||
              (ins[1] == 0x83 && ins[2] == 0xc4))) {
            return 0;
        }
    } else if (b0 == 0x41) {
        if (ins[1] < 0x58 || ins[1] > 0x5f) return 0;
    }

    uint64_t pc48 = (uint64_t)pc & 0x0000FFFFFFFFFFFFULL;
    uint64_t h    = hash64(pc48);
    uint32_t base = (uint32_t)(h & (WRAP_CACHE_SIZE - 4U));
    for (uint32_t w = 0; w < 4U; w++) {
        uint64_t entry = __atomic_load_n(&wrap_cache[base + w], __ATOMIC_RELAXED);
        if (__builtin_expect((entry & 0x0000FFFFFFFFFFFFULL) == pc48 && entry != 0, 1)) {
            return (int32_t)((entry >> 48) & 0x7FFFU);
        }
        if (entry == 0) break;
    }

    if (__builtin_expect(cfg_stats, 0)) {
        __atomic_fetch_add(&stat_wrap_misses, 1U, __ATOMIC_RELAXED);
    }
    int32_t d = decode_wrapper_delta(pc);
    // Bit 63 marks valid entry even when delta == 0
    uint64_t packed = (1ULL << 63) | ((uint64_t)(uint32_t)d << 48) | pc48;

    uint32_t victim = base + (uint32_t)((h >> 16) & 3U);
    int placed = 0;
    for (uint32_t w = 0; w < 4U; w++) {
        uint64_t entry = __atomic_load_n(&wrap_cache[base + w], __ATOMIC_RELAXED);
        if (entry == 0 || (entry & 0x0000FFFFFFFFFFFFULL) == pc48) {
            victim = base + w;
            placed = 1;
            break;
        }
    }
    if (!placed) {
        uint32_t rot = (uint32_t)((h >> 16) & 3U);
        for (uint32_t w = 0; w < 4U; w++) {
            uint32_t slot = base + ((rot + w) & 3U);
            uint64_t entry = __atomic_load_n(&wrap_cache[slot], __ATOMIC_RELAXED);
            if (((entry >> 48) & 0x7FFFU) == 0) {
                victim = slot;
                break;
            }
        }
    }
    __atomic_store_n(&wrap_cache[victim], packed, __ATOMIC_RELAXED);
    return d;
}

FA_NOAVX_ATTR
static inline uintptr_t resolve_caller(uintptr_t *fp) {
    uintptr_t pc = fp[1];
    if (!cfg_unwrap) return pc;
    int32_t d1 = lookup_wrapper_delta(pc);
    if (d1 > 0) {
        int32_t off = 1 + d1;
        pc = fp[off];
        // Unwrap 2nd thin wrapper if chained (e.g. nothrow operator new -> operator new)
        int32_t d2 = lookup_wrapper_delta(pc);
        if (d2 > 0) {
            pc = fp[off + d2];
        }
    }
    return pc;
}
