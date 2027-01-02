// ============================================================================
// Recursive source deque-head prefetch in TransportLine::update (FA_TL_FRONT)
//
// Linux 2.1.28: In TransportLine::update(MapTick, unsigned int) (size 0x4d5),
// on the no-leading-splitter path (+0x28c..+0x2bc), if the direct downstream
// line is active, the function makes a self-recursive call at +0x2b1.
// Before entering the recursive call, prefetch the *source* line's deque head
// at items.data + 32 * items.head when the line is nonempty and its front gap
// is below one step (firstItemDistance < speed).
//
// Modes:
//   0 = off
//   1 = live prefetch (fast inline asm stub when FA_STATS < 2)
//   2 = shadow/diagnostic (counts & verifies invariants without prefetcht0)
// ============================================================================

typedef struct {
    unsigned long calls;
    unsigned long empty;
    unsigned long gap_ge;
    unsigned long bad_state;
    unsigned long prefetched;
    unsigned long down_already;
    unsigned long depth_cap;
    unsigned long down_speed0;
    unsigned long down_blocked_pre;
    unsigned long side_conn;
    unsigned long same_line;
} FaTlFrontStats;

static int cfg_tl_front, tl_front_active;
static FaTlFrontStats tl_front_stats;

static inline uint32_t tl_fr_u32(const void *p) {
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline int32_t tl_fr_i32(const void *p) {
    int32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint64_t tl_fr_u64(const void *p) {
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uintptr_t tl_fr_ptr(const void *p) {
    uintptr_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static uintptr_t fa_tl_front_eval(const uint8_t *src, const uint8_t *down,
                                  uint64_t tick, uint32_t depth,
                                  int do_prefetch, int record_stats) {
    if (record_stats)
        __atomic_fetch_add(&tl_front_stats.calls, 1UL, __ATOMIC_RELAXED);

    uint32_t size = tl_fr_u32(src + 0x60);
    if (size == 0U) {
        if (record_stats)
            __atomic_fetch_add(&tl_front_stats.empty, 1UL, __ATOMIC_RELAXED);
        return 0;
    }

    int32_t first = tl_fr_i32(src + 0x38);
    int32_t speed = tl_fr_i32(src + 0x40);
    if (first >= speed) {
        if (record_stats)
            __atomic_fetch_add(&tl_front_stats.gap_ge, 1UL, __ATOMIC_RELAXED);
        return 0;
    }

    uintptr_t data = tl_fr_ptr(src + 0x50);
    uint32_t cap   = tl_fr_u32(src + 0x58);
    uint32_t head  = tl_fr_u32(src + 0x5c);
    if (data == 0 || cap == 0U || head >= cap || size > cap) {
        if (record_stats)
            __atomic_fetch_add(&tl_front_stats.bad_state, 1UL, __ATOMIC_RELAXED);
        return 0;
    }

    uintptr_t target = data + ((uintptr_t)head << 5);
    if (do_prefetch)
        __builtin_prefetch((const void *)target, 0, 3);

    if (record_stats) {
        __atomic_fetch_add(&tl_front_stats.prefetched, 1UL, __ATOMIC_RELAXED);
        if (depth > 0x3e7U)
            __atomic_fetch_add(&tl_front_stats.depth_cap, 1UL, __ATOMIC_RELAXED);
        if (down) {
            if (down == src)
                __atomic_fetch_add(&tl_front_stats.same_line, 1UL, __ATOMIC_RELAXED);
            if (tl_fr_u64(down + 0x30) == tick)
                __atomic_fetch_add(&tl_front_stats.down_already, 1UL, __ATOMIC_RELAXED);
            if (tl_fr_i32(down + 0x40) == 0)
                __atomic_fetch_add(&tl_front_stats.down_speed0, 1UL, __ATOMIC_RELAXED);
            if (tl_fr_i32(src + 0x78) != 0) {
                __atomic_fetch_add(&tl_front_stats.side_conn, 1UL, __ATOMIC_RELAXED);
            } else if (tl_fr_u32(down + 0x60) > 0U &&
                       (int64_t)first + (int64_t)tl_fr_i32(down + 0x3c) <= 64) {
                __atomic_fetch_add(&tl_front_stats.down_blocked_pre, 1UL, __ATOMIC_RELAXED);
            }
        }
    }
    return target;
}

static void fa_tl_front_diag_live(const uint8_t *src, const uint8_t *down,
                                  uint64_t tick, uint32_t depth) {
    (void)fa_tl_front_eval(src, down, tick, depth, 1, 1);
}

static void fa_tl_front_diag_shadow(const uint8_t *src, const uint8_t *down,
                                    uint64_t tick, uint32_t depth) {
    (void)fa_tl_front_eval(src, down, tick, depth, 0, 1);
}

static void fa_tl_front_report(void) {
    char buf[512];
    int n = snprintf(buf, sizeof(buf),
        "[FA TL_FRONT] mode=%d on=%d calls=%lu empty=%lu gap_ge=%lu bad_state=%lu "
        "prefetched=%lu down_already=%lu depth_cap=%lu down_speed0=%lu "
        "down_blocked_pre=%lu side_conn=%lu same_line=%lu\n",
        cfg_tl_front, tl_front_active,
        __atomic_load_n(&tl_front_stats.calls, __ATOMIC_RELAXED),
        __atomic_load_n(&tl_front_stats.empty, __ATOMIC_RELAXED),
        __atomic_load_n(&tl_front_stats.gap_ge, __ATOMIC_RELAXED),
        __atomic_load_n(&tl_front_stats.bad_state, __ATOMIC_RELAXED),
        __atomic_load_n(&tl_front_stats.prefetched, __ATOMIC_RELAXED),
        __atomic_load_n(&tl_front_stats.down_already, __ATOMIC_RELAXED),
        __atomic_load_n(&tl_front_stats.depth_cap, __ATOMIC_RELAXED),
        __atomic_load_n(&tl_front_stats.down_speed0, __ATOMIC_RELAXED),
        __atomic_load_n(&tl_front_stats.down_blocked_pre, __ATOMIC_RELAXED),
        __atomic_load_n(&tl_front_stats.side_conn, __ATOMIC_RELAXED),
        __atomic_load_n(&tl_front_stats.same_line, __ATOMIC_RELAXED));
    if (n > 0) fa_write_stderr(buf, (size_t)n);
}

static int fa_tl_front_install(void) {
    if (!fa_build_id_2128(exe_build_id, exe_build_id_valid)) return 0;

    uintptr_t update_base = fa_symbol_at_size(
        "_ZN13TransportLine6updateE7MapTickj", 0x4d5);
    if (!update_base) return 0;

    static const uint8_t fp_update[48] = {
        0x49, 0x89, 0xf6, 0x48, 0x89, 0x77, 0x30, 0x48,
        0x8b, 0x47, 0x68, 0x48, 0x85, 0xc0, 0x48, 0x89,
        0xfb, 0x74, 0x1a, 0x48, 0x8d, 0x48, 0x18, 0x48,
        0x39, 0x48, 0x18, 0x74, 0x10, 0xff, 0xc2, 0x48,
        0x89, 0xc7, 0x4c, 0x89, 0xf6, 0xe8, 0x4a, 0xfd,
        0xff, 0xff, 0x48, 0x89, 0xdf, 0x8b, 0x77, 0x40
    };

    if (memcmp((const void *)(update_base + 0x28c), fp_update, sizeof(fp_update)) != 0)
        return 0;

    uint8_t *page = fa_rscan_alloc_near(update_base);
    if (!page) return 0;

    FaRsEmit e = { page, 4096U, 0, 0 };
    uintptr_t stub = rs_pc(&e);

    if (cfg_tl_front == 1 && cfg_stats < 2) {
        // Fast inline prefetch stub (34 bytes):
        //   %rbx = source TransportLine*, preserves %rdi/%rsi/%rdx/%rbx.
        static const uint8_t live_stub[34] = {
            0x83, 0x7b, 0x60, 0x00, // cmpl $0, 0x60(%rbx)
            0x74, 0x1c,             // je L_call
            0x8b, 0x43, 0x38,       // mov 0x38(%rbx), %eax
            0x3b, 0x43, 0x40,       // cmp 0x40(%rbx), %eax
            0x7d, 0x14,             // jge L_call
            0x48, 0x8b, 0x43, 0x50, // mov 0x50(%rbx), %rax
            0x48, 0x85, 0xc0,       // test %rax, %rax
            0x74, 0x0b,             // je L_call
            0x8b, 0x4b, 0x5c,       // mov 0x5c(%rbx), %ecx
            0x48, 0xc1, 0xe1, 0x05, // shl $5, %rcx
            0x0f, 0x18, 0x0c, 0x08  // prefetcht0 (%rax, %rcx, 1)
        };
        rs_bytes(&e, live_stub, sizeof(live_stub));
    } else {
        // Diagnostic/shadow stub: rsp is 8 mod 16 on entry; pushing 3 regs aligns to 0 mod 16.
        rs_bytes(&e, "\x57\x56\x52", 3);                                 // push %rdi; push %rsi; push %rdx
        rs_bytes(&e, "\x48\x89\xd1\x48\x89\xf2\x48\x89\xfe\x48\x89\xdf", 12); // rcx=rdx, rdx=rsi, rsi=rdi, rdi=rbx
        rs_call_fn(&e, (uintptr_t)(cfg_tl_front == 1 ? fa_tl_front_diag_live
                                                     : fa_tl_front_diag_shadow));
        rs_bytes(&e, "\x5a\x5e\x5f", 3);                                 // pop %rdx; pop %rsi; pop %rdi
    }

    int64_t rel = (int64_t)update_base - (int64_t)(rs_pc(&e) + 5U);
    if (rel >= INT32_MIN && rel <= INT32_MAX) {
        rs_u8(&e, 0xe9);
        rs_u32(&e, (uint32_t)(int32_t)rel);
    } else {
        rs_jmp_abs(&e, update_base);
    }

    if (e.oom || mprotect(page, 4096U, PROT_READ | PROT_EXEC) != 0) {
        munmap(page, 4096U);
        return 0;
    }

    FaRsPatch patch = { update_base + 0x2b1, stub, 5U };
    if (!fa_patch_branches(&patch, 1, 1)) {
        munmap(page, 4096U);
        return 0;
    }
    return 1;
}
