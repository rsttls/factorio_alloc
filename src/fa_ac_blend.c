// Linux 2.1.28, AsteroidCollectorArm::setAsteroidChunkTarget, inlined
// AUSLBlendData::prepareBlend. Both scratch vectors contain N independent
// rows. Row i uses the first min(i, angle_count) angles of each input.
// Only rows [0,K) of the second vector participate in the native minimum.
// The final distance reads the adjusted winner, also below K for min >= 1.
// Keep the original loop, selector, tie breaking, and both sized deletes.

static struct {
    unsigned long calls, fallback, zero, trimmed, partial, rows, saved, terms, skipped;
    unsigned long checks, mismatch;
} acb_stats;

static inline uint32_t fa_acb_word(const uint8_t *frame, unsigned off) {
    uint32_t x;
    memcpy(&x, frame - off, sizeof(x));
    return x;
}

// Positive normal steps, nonnegative bounded lengths. Match the game's
// single-precision DIVSS before truncation, including near integer boundaries.
static inline int fa_acb_count(uint32_t length, uint32_t step, size_t *count) {
    if (step < 0x35800000U || step > 0x49800000U || // 2^-20 .. 2^20
        length > 0x49800000U || (length && length < 0x00800000U)) return 0;
    float x, s;
    memcpy(&x, &length, 4);
    memcpy(&s, &step, 4);
    __asm__("divss %1, %0" : "+x"(x) : "x"(s));
    if (x > 65536.0f) return 0;
    *count = (size_t)x;
    return 1;
}

static inline size_t fa_acb_angles(const uint8_t *frame, unsigned off) {
    uintptr_t v[2];
    memcpy(v, frame - off, sizeof(v));
    if (!v[0] || v[1] <= v[0] || ((v[1] - v[0]) & 3)) return 0;
    return (v[1] - v[0]) / 4;
}

static inline size_t fa_acb_terms(size_t rows, size_t angles) {
    size_t m = rows < angles ? rows : angles;
    return m * (m - 1) / 2 + (rows - m) * m;
}

#define ACB_ADD(field, value) __atomic_fetch_add(&acb_stats.field, (value), __ATOMIC_RELAXED)

// In shadow mode the inputs come from the selector exit. Neither the scratch
// size nor the game's choice changes. No shared per-arm or per-thread state.
static size_t fa_acb_limit(const uint8_t *frame, size_t n, size_t minimum,
                           size_t actual_k, size_t winner, int mode) {
    uint32_t extension = fa_acb_word(frame, 0x1cc);
    int stats = cfg_stats >= 2;
    if (stats) ACB_ADD(calls, 1);
    if (mode == 1 && extension) return n;
    size_t from = fa_acb_angles(frame, 0x180);
    size_t to = fa_acb_angles(frame, 0x1c0);
    size_t a, b;
    if (!n || n > 65536 || !from || !to || (from > to ? from : to) != n ||
        !fa_acb_count(extension, fa_acb_word(frame, 0x188), &a) ||
        !fa_acb_count(fa_acb_word(frame, 0x1d0), fa_acb_word(frame, 0x1c8), &b))
        goto fallback;
    size_t k = a < b ? a : b;
    if (!k) k = 1;
    // The native adjustment subtracts (uint32_t)(minimum - 1) if
    // winner > minimum. With just one row the winner must be zero.
    if (k > n || (k > 1 && !minimum)) goto fallback;
    if (mode == 3) {
        size_t adjusted = winner > minimum ? winner - (uint32_t)(minimum - 1) : winner;
        ACB_ADD(checks, 1);
        if (k != actual_k || winner >= k || adjusted >= k) ACB_ADD(mismatch, 1);
    }
    if (stats) {
        size_t full = fa_acb_terms(n, from) + fa_acb_terms(n, to);
        ACB_ADD(rows, n);
        ACB_ADD(terms, full);
        if (!extension) ACB_ADD(zero, 1);
        if (k < n) {
            ACB_ADD(trimmed, 1);
            if (extension) ACB_ADD(partial, 1);
            ACB_ADD(saved, n - k);
            ACB_ADD(skipped, full - fa_acb_terms(k, from) - fa_acb_terms(k, to));
        }
    }
    return mode == 3 ? n : k;

fallback:
    if (stats) ACB_ADD(fallback, 1);
    return n;
}
#undef ACB_ADD

static size_t fa_acb_live(const uint8_t *frame, size_t n, size_t minimum) {
    return fa_acb_limit(frame, n, minimum, 0, 0, cfg_ac_blend);
}

static void fa_acb_shadow(const uint8_t *frame, size_t n, size_t minimum,
                          size_t k, size_t winner) {
    (void)fa_acb_limit(frame, n, minimum, k, winner, 3);
}

static void fa_acb_report(void) {
    char buf[512];
#define ACB_GET(field) __atomic_load_n(&acb_stats.field, __ATOMIC_RELAXED)
    snprintf(buf, sizeof(buf),
        "[FA AC_BLEND] mode=%d on=%d calls=%lu fallback=%lu zero=%lu trimmed=%lu "
        "partial=%lu rows=%lu saved=%lu terms=%lu skipped=%lu checks=%lu mism=%lu\n",
        cfg_ac_blend, ac_blend_active, ACB_GET(calls), ACB_GET(fallback), ACB_GET(zero),
        ACB_GET(trimmed), ACB_GET(partial), ACB_GET(rows), ACB_GET(saved),
        ACB_GET(terms), ACB_GET(skipped), ACB_GET(checks), ACB_GET(mismatch));
#undef ACB_GET
    fa_write_stderr(buf, strlen(buf));
}

enum { ACB_SIZE_SITE = 0x39d5, ACB_PICK_SITE = 0x3df2 };

static int fa_acb_install(uintptr_t target, int mode) {
    // Symbol size and ELF build ID checked during discovery. Check the
    // frame, allocation, loop exit, divisions, selector and last row read.
    const uint8_t *p = (const uint8_t *)target;
    if (!p || mode < 1 || mode > 3 ||
        memcmp(p, "\x55\x48\x89\xe5", 4) ||
        memcmp(p + 0x0d, "\x48\x81\xec\x18\x05\x00\x00", 7) ||
        memcmp(p + ACB_SIZE_SITE, "\x48\x89\x45\xc0\x48\x8d\x3c\x85\0\0\0\0", 12) ||
        memcmp(p + 0x3b1a, "\x4d\x39\xcd\x0f\x84\x5d\x01\0\0", 9) ||
        memcmp(p + 0x3cb9, "\xf3\x0f\x10\x85\x34\xfe\xff\xff", 8) ||
        memcmp(p + 0x3d10, "\xf3\x0f\x10\x85\x30\xfe\xff\xff\xf3\x0f\x5e\x85\x38\xfe\xff\xff", 16) ||
        memcmp(p + ACB_PICK_SITE, "\x41\x8d\x4d\xff\x31\xd2\x4c\x39\xe8\x48\x0f\x47\xd1", 13) ||
        memcmp(p + 0x3e6c, "\xf3\x0f\x58\x24\x87", 5)) return 0;

    int shadow = mode == 3;
    uintptr_t site = target + (shadow ? ACB_PICK_SITE : ACB_SIZE_SITE);
    uint8_t *page = fa_rscan_alloc_near(site);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    // SysV stack already aligned at both sites. RBP and R13 hold the
    // frame and minimum. Live caller-saved state is listed below.
    rs_bytes(&e, "\x4c\x89\xea", 3);             // rdx = r13
    if (shadow) {
        // Preserve winner and scratch pointer. No live XMM or flags.
        rs_bytes(&e, "\x50\x57", 2);             // push rax, rdi
        rs_bytes(&e, "\x49\x89\xc0", 3);         // r8 = winner
        rs_bytes(&e, "\x48\x89\xd9", 3);         // rcx = K
        rs_bytes(&e, "\x4c\x89\xf6\x48\x29\xfe\x48\xc1\xee\x02", 10); // (r14-rdi)/4
        rs_bytes(&e, "\x48\x89\xef", 3);         // rdi = rbp
        rs_call_fn(&e, (uintptr_t)fa_acb_shadow);
        rs_bytes(&e, "\x5f\x58", 2);
    } else {
        // RAX is the sole live volatile input before operator new.
        // Change N once, before both allocations and both sized deletes.
        rs_bytes(&e, "\x48\x89\xc6\x48\x89\xef", 6); // rsi = n, rdi = rbp
        rs_call_fn(&e, (uintptr_t)fa_acb_live);
    }
    FaRsPatch patch = { site, (uintptr_t)page, shadow ? 6U : 12U };
    rs_bytes(&e, (const void *)site, patch.len);
    rs_jmp_abs(&e, site + patch.len);
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) ||
        !fa_rscan_patch_all(&patch, 1)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
