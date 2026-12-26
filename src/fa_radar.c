// ============================================================================
// Chart::beingProcessed BMI2 PDEP Replacement (FA_RADAR_OPT)
// Replaces 8-load Util::mortonTable lookup with two hardware PDEP deposits.
// Verified ABI on Factorio 2.1.28 Linux ELF:
//   RDI = begin (const uint64_t *), RSI = end (const uint64_t *)
//   EDX = int32_t x, ECX = int32_t y  ->  AL = bool
// ============================================================================

#if defined(__x86_64__)
#include <immintrin.h>

typedef uint8_t (*radar_bp_fn)(const uint64_t *, const uint64_t *, int32_t, int32_t);
static radar_bp_fn orig_chart_being_processed;

static uint64_t radar_stat_calls;
static uint64_t radar_stat_empty;
static uint64_t radar_stat_oob;
static uint64_t radar_stat_hits;
static uint64_t radar_stat_mismatch;
static uint64_t radar_stat_orig_cyc;
static uint64_t radar_stat_bmi2_cyc;

static inline uint32_t fa_radar_zigzag(int32_t v) {
    uint32_t u = (uint32_t)v;
    return (u << 1) ^ (0u - (u >> 31));
}

__attribute__((target("bmi2")))
static inline uint64_t fa_radar_morton_key_bmi2(int32_t x, int32_t y) {
    return _pdep_u64((uint64_t)fa_radar_zigzag(x), 0x5555555555555555ULL) |
           _pdep_u64((uint64_t)fa_radar_zigzag(y), 0xaaaaaaaaaaaaaaaaULL);
}

__attribute__((target("bmi2")))
static uint8_t fa_chart_being_processed_bmi2(const uint64_t *begin, const uint64_t *end,
                                             int32_t x, int32_t y) {
    if (begin == end) return 0U;
    uint64_t key = fa_radar_morton_key_bmi2(x, y);
    uint64_t idx = key >> 6;
    uint64_t nwords = (uint64_t)(((intptr_t)end - (intptr_t)begin) >> 3);
    if (idx >= nwords) return 0U;
    return (uint8_t)((begin[idx] >> (key & 63U)) & 1ULL);
}

// Position-independent, zero-stack in-place BMI2 stub (~78 B, fits inside 186 B native body).
// Clobbers only {rax, rcx, rdx, rsi, r8, rflags} — strictly fewer than native.
extern const uint8_t fa_radar_inplace_start[] __attribute__((visibility("hidden")));
extern const uint8_t fa_radar_inplace_end[]   __attribute__((visibility("hidden")));

__asm__(
    ".pushsection .text.fa_radar_stub,\"ax\",@progbits\n"
    ".p2align 4\n"
    ".globl fa_radar_inplace_start\n"
    ".hidden fa_radar_inplace_start\n"
    "fa_radar_inplace_start:\n"
    "    cmpq %rsi, %rdi\n"
    "    je 1f\n"
    "    leal (%rdx,%rdx,1), %eax\n"
    "    sarl $31, %edx\n"
    "    xorl %eax, %edx\n"
    "    leal (%rcx,%rcx,1), %eax\n"
    "    sarl $31, %ecx\n"
    "    xorl %eax, %ecx\n"
    "    movabsq $0x5555555555555555, %r8\n"
    "    pdepq %r8, %rdx, %rax\n"
    "    addq %r8, %r8\n"
    "    pdepq %r8, %rcx, %rcx\n"
    "    orq %rcx, %rax\n"
    "    movq %rax, %rcx\n"
    "    shrq $6, %rcx\n"
    "    subq %rdi, %rsi\n"
    "    sarq $3, %rsi\n"
    "    cmpq %rsi, %rcx\n"
    "    jae 1f\n"
    "    movq (%rdi,%rcx,8), %rcx\n"
    "    btq %rax, %rcx\n"
    "    setb %al\n"
    "    movzbl %al, %eax\n"
    "    ret\n"
    "1:\n"
    "    xorl %eax, %eax\n"
    "    ret\n"
    ".globl fa_radar_inplace_end\n"
    ".hidden fa_radar_inplace_end\n"
    "fa_radar_inplace_end:\n"
    ".popsection\n"
);

static int fa_radar_patch_entry_jmp(uintptr_t addr, void *target) {
    uintptr_t page = addr & ~4095ULL;
    size_t plen = (((addr + 14U) + 4095ULL) & ~4095ULL) - page;
    if (mprotect((void *)page, plen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    uint8_t *dst = (uint8_t *)addr;
    dst[0] = 0xff;
    dst[1] = 0x25;
    dst[2] = 0;
    dst[3] = 0;
    dst[4] = 0;
    dst[5] = 0;
    uint64_t taddr = (uint64_t)(uintptr_t)target;
    memcpy(dst + 6, &taddr, 8);
    if (mprotect((void *)page, plen, PROT_READ | PROT_EXEC) != 0) return 0;
    __builtin___clear_cache((char *)addr, (char *)(addr + 14U));
    return 1;
}

static int fa_patch_inplace(uintptr_t addr, const uint8_t *stub, size_t stub_len) {
    if (!addr || !stub || stub_len == 0) return 0;
    uintptr_t page = addr & ~4095ULL;
    size_t plen = (((addr + stub_len) + 4095ULL) & ~4095ULL) - page;
    if (mprotect((void *)page, plen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    memcpy((void *)addr, stub, stub_len);
    if (mprotect((void *)page, plen, PROT_READ | PROT_EXEC) != 0) return 0;
    __builtin___clear_cache((char *)addr, (char *)(addr + stub_len));
    return 1;
}

static inline uint64_t fa_radar_rdtsc(void) {
    unsigned lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

__attribute__((target("bmi2")))
static uint8_t fa_chart_being_processed_diag(const uint64_t *begin, const uint64_t *end,
                                             int32_t x, int32_t y) {
    uint64_t t0 = fa_radar_rdtsc();
    uint8_t orig = orig_chart_being_processed(begin, end, x, y);
    uint64_t t1 = fa_radar_rdtsc();
    uint8_t fast = fa_chart_being_processed_bmi2(begin, end, x, y);
    uint64_t t2 = fa_radar_rdtsc();

    __atomic_fetch_add(&radar_stat_calls, 1ULL, __ATOMIC_RELAXED);
    if (begin == end) {
        __atomic_fetch_add(&radar_stat_empty, 1ULL, __ATOMIC_RELAXED);
    } else {
        uint64_t key = fa_radar_morton_key_bmi2(x, y);
        uint64_t idx = key >> 6;
        uint64_t nwords = (uint64_t)(((intptr_t)end - (intptr_t)begin) >> 3);
        if (idx >= nwords) __atomic_fetch_add(&radar_stat_oob, 1ULL, __ATOMIC_RELAXED);
    }
    if (orig) __atomic_fetch_add(&radar_stat_hits, 1ULL, __ATOMIC_RELAXED);
    if (fast != orig) __atomic_fetch_add(&radar_stat_mismatch, 1ULL, __ATOMIC_RELAXED);
    __atomic_fetch_add(&radar_stat_orig_cyc, t1 - t0, __ATOMIC_RELAXED);
    __atomic_fetch_add(&radar_stat_bmi2_cyc, t2 - t1, __ATOMIC_RELAXED);
    return orig;
}

static void fa_radar_format_stats(char *buf, size_t cap) {
    if (cap == 0) return;
    uint64_t calls = __atomic_load_n(&radar_stat_calls, __ATOMIC_RELAXED);
    uint64_t empty = __atomic_load_n(&radar_stat_empty, __ATOMIC_RELAXED);
    uint64_t oob   = __atomic_load_n(&radar_stat_oob, __ATOMIC_RELAXED);
    uint64_t hits  = __atomic_load_n(&radar_stat_hits, __ATOMIC_RELAXED);
    uint64_t mism  = __atomic_load_n(&radar_stat_mismatch, __ATOMIC_RELAXED);
    uint64_t ocyc  = __atomic_load_n(&radar_stat_orig_cyc, __ATOMIC_RELAXED);
    uint64_t bcyc  = __atomic_load_n(&radar_stat_bmi2_cyc, __ATOMIC_RELAXED);
    double avg_o = calls ? (double)ocyc / (double)calls : 0.0;
    double avg_b = calls ? (double)bcyc / (double)calls : 0.0;
    snprintf(buf, cap,
             "[FA RADAR] calls=%lu empty=%lu oob=%lu hits=%lu mismatch=%lu orig_cyc=%.1f bmi2_cyc=%.1f\n",
             (unsigned long)calls, (unsigned long)empty, (unsigned long)oob,
             (unsigned long)hits, (unsigned long)mism, avg_o, avg_b);
}

static void install_radar_detour(void) {
    if (!cfg_target_proc || cfg_radar_opt <= 0 || !fa_radar.valid || !fa_has_bmi2()) return;
    if (cfg_radar_opt == 1) {
        size_t stub_len = (size_t)(fa_radar_inplace_end - fa_radar_inplace_start);
        if (stub_len > 0 && stub_len <= fa_radar.func_len &&
            fa_patch_inplace(fa_radar.addr, fa_radar_inplace_start, stub_len)) {
            radar_opt_active = 1;
        }
    } else if (cfg_radar_opt == 2) {
        orig_chart_being_processed =
            (radar_bp_fn)fa_build_trampoline(fa_radar.addr, fa_radar.func_len);
        if (!orig_chart_being_processed) return;
        if (fa_radar_patch_entry_jmp(fa_radar.addr, (void *)&fa_chart_being_processed_diag)) {
            radar_opt_active = 1;
        }
    } else if (cfg_radar_opt == 3) {
        if (fa_radar_patch_entry_jmp(fa_radar.addr, (void *)&fa_chart_being_processed_bmi2)) {
            radar_opt_active = 1;
        }
    }
}

#ifdef FA_TESTING
uint64_t fa_test_radar_morton_key(int32_t x, int32_t y) {
    return fa_radar_morton_key_bmi2(x, y);
}

uint8_t fa_test_radar_being_processed(const uint64_t *begin, const uint64_t *end,
                                      int32_t x, int32_t y) {
    return fa_chart_being_processed_bmi2(begin, end, x, y);
}

size_t fa_test_radar_copy_inplace_stub(void *dst, size_t cap) {
    size_t len = (size_t)(fa_radar_inplace_end - fa_radar_inplace_start);
    if (!dst || cap < len) return 0;
    memcpy(dst, fa_radar_inplace_start, len);
    return len;
}

int fa_test_decode_chart_being_processed(const uint8_t *code, size_t len, uintptr_t addr) {
    FaRadarInfo info;
    memset(&info, 0, sizeof(info));
    return fa_decode_chart_being_processed(code, len, addr, &info);
}
#endif
#else
static void fa_radar_format_stats(char *buf, size_t cap) {
    if (cap) buf[0] = '\0';
}
static void install_radar_detour(void) {}
#endif
