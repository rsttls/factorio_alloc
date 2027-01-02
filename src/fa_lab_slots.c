// ============================================================================
// Shared science-pack slot-index cache for Lab::performResearch (FA_LAB_SLOTS)
//
// Linux 2.1.28: Lab::performResearch (+0x05a..+0x16f and +0x33f..+0x4fb) both
// restart a linear search over stackData for every researchUnitIngredient.
// Here we cache the first-match ingredient->stack slot index sequence in a
// small thread-local MRU table keyed on the exact ordered ingredient and stack
// itemID arrays.
//
// Pass 1 fast-paths only labs where every pack has durability >= d_base * drain.
// Pass 2 re-validates after the EnergySource::drain callback and fast-paths
// only labs where every pack remains >= -1e-6 after subtraction (no refills).
// Duplicate ingredient IDs, missing packs, spoilage, refills, energy,
// productivity, and final-unit clipping are left to the native game code.
//
// Modes: 0 = off, 1 = live, 2 = shadow (predict + compare against native)
// ============================================================================

enum {
    LS_FN_SIZE   = 0x7d1,
    LS_MAX_ING   = 32,
    LS_MAX_STACK = 32,
    LS_CACHE_CAP = 8,

    LS_FB_NONE   = 0,
    LS_FB_DUR    = 1,
    LS_FB_REFILL = 2,
    LS_FB_MISS   = 3,
    LS_FB_CAP    = 4
};

#define LS_REFILL_THRESH_BITS 0xbeb0c6f7a0b5ed8dULL // -1e-6

typedef struct {
    uint8_t  valid;
    uint8_t  n_ing;
    uint8_t  n_stack;
    uint8_t  pad;
    uint16_t ing_ids[LS_MAX_ING];
    uint16_t stack_ids[LS_MAX_STACK];
    uint8_t  slot_idx[LS_MAX_ING];
} FaLabSlotsEntry;

typedef struct {
    FaLabSlotsEntry entries[LS_CACHE_CAP];
} FaLabSlotsCache;

typedef struct {
    int      p1_active;
    int      p2_active;
    uint64_t p1_expect_d_bits;
    uint8_t *p2_sd_beg;
    size_t   p2_n_stack;
    uint16_t p2_expect_id[LS_MAX_STACK];
    uint8_t  p2_expect_qual[LS_MAX_STACK];
    uint64_t p2_expect_dur_bits[LS_MAX_STACK];
} FaLabSlotsShadow;

typedef struct {
    unsigned long p1_fast;
    unsigned long p1_fb_dur;
    unsigned long p1_fb_miss;
    unsigned long p1_fb_cap;
    unsigned long p1_checks;
    unsigned long p1_mism;
    unsigned long p2_fast;
    unsigned long p2_fb_refill;
    unsigned long p2_fb_miss;
    unsigned long p2_fb_cap;
    unsigned long p2_checks;
    unsigned long p2_mism;
    unsigned long cache_hit0;
    unsigned long cache_hitn;
    unsigned long cache_build;
} FaLabSlotsStats;

static int cfg_lab_slots, lab_slots_active;
static FaLabSlotsStats ls_stats;
static __thread FaLabSlotsCache  tls_ls_cache;
static __thread FaLabSlotsShadow tls_ls_shadow;

static inline uint16_t ls_ld_u16(const uint8_t *p) {
    uint16_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline int32_t ls_ld_i32(const uint8_t *p) {
    int32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint64_t ls_ld_u64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uintptr_t ls_ld_ptr(const uint8_t *p) {
    uintptr_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline double ls_ld_f64(const uint8_t *p) {
    double v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline void ls_st_f64(uint8_t *p, double v) {
    memcpy(p, &v, sizeof(v));
}

static inline uint64_t ls_f64_bits(double v) {
    uint64_t b;
    memcpy(&b, &v, sizeof(b));
    return b;
}

static inline int ls_entry_matches(const FaLabSlotsEntry *e,
                                   const uint8_t *ing_beg, size_t n_ing,
                                   const uint8_t *sd_beg, size_t n_stack) {
    if (!e->valid || e->n_ing != n_ing || e->n_stack != n_stack) return 0;
    uint32_t diff = 0;
    for (size_t j = 0; j < n_stack; j++) {
        diff |= (uint32_t)(ls_ld_u16(sd_beg + (j << 4)) ^ e->stack_ids[j]);
    }
    if (diff != 0) return 0;
    for (size_t i = 0; i < n_ing; i++) {
        diff |= (uint32_t)(ls_ld_u16(ing_beg + i * 0x18U) ^ e->ing_ids[i]);
    }
    return diff == 0;
}

static __attribute__((noinline)) const FaLabSlotsEntry *ls_lookup_or_build_slow(
    const uint8_t *ing_beg, size_t n_ing,
    const uint8_t *sd_beg, size_t n_stack,
    int *hit_kind) {
    FaLabSlotsEntry *entries = tls_ls_cache.entries;
    for (size_t k = 1; k < LS_CACHE_CAP; k++) {
        if (ls_entry_matches(&entries[k], ing_beg, n_ing, sd_beg, n_stack)) {
            FaLabSlotsEntry tmp = entries[k];
            memmove(&entries[1], &entries[0], k * sizeof(FaLabSlotsEntry));
            entries[0] = tmp;
            if (hit_kind) *hit_kind = 1;
            return &entries[0];
        }
    }

    FaLabSlotsEntry ne;
    memset(&ne, 0, sizeof(ne));
    ne.valid   = 1;
    ne.n_ing   = (uint8_t)n_ing;
    ne.n_stack = (uint8_t)n_stack;
    for (size_t j = 0; j < n_stack; j++) {
        ne.stack_ids[j] = ls_ld_u16(sd_beg + (j << 4));
    }

    uint32_t used_mask = 0;
    for (size_t i = 0; i < n_ing; i++) {
        uint16_t id = ls_ld_u16(ing_beg + i * 0x18U);
        size_t found = n_stack;
        for (size_t j = 0; j < n_stack; j++) {
            if (ne.stack_ids[j] == id) {
                found = j;
                break;
            }
        }
        if (found == n_stack) return NULL;
        uint32_t bit = 1U << found;
        if (used_mask & bit) return NULL; // duplicate ingredient ID
        used_mask |= bit;
        ne.ing_ids[i]  = id;
        ne.slot_idx[i] = (uint8_t)found;
    }

    memmove(&entries[1], &entries[0], (LS_CACHE_CAP - 1) * sizeof(FaLabSlotsEntry));
    entries[0] = ne;
    if (hit_kind) *hit_kind = 2;
    return &entries[0];
}

static inline const FaLabSlotsEntry *ls_lookup_or_build(
    const uint8_t *ing_beg, size_t n_ing,
    const uint8_t *sd_beg, size_t n_stack,
    int *hit_kind) {
    FaLabSlotsEntry *e0 = &tls_ls_cache.entries[0];
    if (__builtin_expect(ls_entry_matches(e0, ing_beg, n_ing, sd_beg, n_stack), 1)) {
        if (hit_kind) *hit_kind = 0;
        return e0;
    }
    return ls_lookup_or_build_slow(ing_beg, n_ing, sd_beg, n_stack, hit_kind);
}

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#else
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif

static inline int fa_lab_slots_p1_eval(uint8_t *lab,
                                       const uint8_t *ing_beg, const uint8_t *ing_end,
                                       double d_base, int *fb_reason, int *hit_kind) {
    if (hit_kind) *hit_kind = -1;
    if (ing_end <= ing_beg) {
        if (fb_reason) *fb_reason = LS_FB_CAP;
        return 0;
    }
    uintptr_t ing_bytes = (uintptr_t)(ing_end - ing_beg);
    if ((ing_bytes % 0x18U) != 0) {
        if (fb_reason) *fb_reason = LS_FB_CAP;
        return 0;
    }
    size_t n_ing = (size_t)(ing_bytes / 0x18U);
    if (n_ing == 0 || n_ing > LS_MAX_ING) {
        if (fb_reason) *fb_reason = LS_FB_CAP;
        return 0;
    }

    const uint8_t *sd_beg = (const uint8_t *)ls_ld_ptr(lab + 0x108);
    const uint8_t *sd_end = (const uint8_t *)ls_ld_ptr(lab + 0x110);
    if (!sd_beg || sd_end <= sd_beg) {
        if (fb_reason) *fb_reason = LS_FB_MISS;
        return 0;
    }
    uintptr_t sd_bytes = (uintptr_t)(sd_end - sd_beg);
    if ((sd_bytes & 0xfU) != 0) {
        if (fb_reason) *fb_reason = LS_FB_CAP;
        return 0;
    }
    size_t n_stack = (size_t)(sd_bytes >> 4);
    if (n_stack > LS_MAX_STACK) {
        if (fb_reason) *fb_reason = LS_FB_CAP;
        return 0;
    }

    const FaLabSlotsEntry *e = ls_lookup_or_build(ing_beg, n_ing, sd_beg, n_stack, hit_kind);
    if (!e) {
        if (fb_reason) *fb_reason = LS_FB_MISS;
        return 0;
    }

    double drain_pct = ls_ld_f64(lab + 0xe8);
    for (size_t i = 0; i < n_ing; i++) {
        uint16_t cnt = ls_ld_u16(ing_beg + i * 0x18U + 0x10U);
        double drain = (double)(uint32_t)cnt * drain_pct;
        double need  = d_base * drain;
        double dur   = ls_ld_f64(sd_beg + ((size_t)e->slot_idx[i] << 4) + 0x08U);
        if (!(dur >= need)) {
            if (fb_reason) *fb_reason = LS_FB_DUR;
            return 0;
        }
    }
    if (fb_reason) *fb_reason = LS_FB_NONE;
    return 1;
}

static inline int fa_lab_slots_p2_eval(uint8_t *lab,
                                       const uint8_t *ing_beg, const uint8_t *ing_end,
                                       double consume_amount, int do_write,
                                       FaLabSlotsShadow *sh, int *fb_reason, int *hit_kind) {
    if (hit_kind) *hit_kind = -1;
    if (ing_end <= ing_beg) {
        if (fb_reason) *fb_reason = LS_FB_CAP;
        return 0;
    }
    uintptr_t ing_bytes = (uintptr_t)(ing_end - ing_beg);
    if ((ing_bytes % 0x18U) != 0) {
        if (fb_reason) *fb_reason = LS_FB_CAP;
        return 0;
    }
    size_t n_ing = (size_t)(ing_bytes / 0x18U);
    if (n_ing == 0 || n_ing > LS_MAX_ING) {
        if (fb_reason) *fb_reason = LS_FB_CAP;
        return 0;
    }

    uint8_t *sd_beg = (uint8_t *)ls_ld_ptr(lab + 0x108);
    uint8_t *sd_end = (uint8_t *)ls_ld_ptr(lab + 0x110);
    if (!sd_beg || sd_end <= sd_beg) {
        if (fb_reason) *fb_reason = LS_FB_MISS;
        return 0;
    }
    uintptr_t sd_bytes = (uintptr_t)(sd_end - sd_beg);
    if ((sd_bytes & 0xfU) != 0) {
        if (fb_reason) *fb_reason = LS_FB_CAP;
        return 0;
    }
    size_t n_stack = (size_t)(sd_bytes >> 4);
    if (n_stack > LS_MAX_STACK) {
        if (fb_reason) *fb_reason = LS_FB_CAP;
        return 0;
    }

    const FaLabSlotsEntry *e = ls_lookup_or_build(ing_beg, n_ing, sd_beg, n_stack, hit_kind);
    if (!e) {
        if (fb_reason) *fb_reason = LS_FB_MISS;
        return 0;
    }

    static const double thresh = -1e-6;
    double drain_pct = ls_ld_f64(lab + 0xe8);
    double new_dur[LS_MAX_ING];
    for (size_t i = 0; i < n_ing; i++) {
        uint16_t cnt = ls_ld_u16(ing_beg + i * 0x18U + 0x10U);
        double drain = (double)(uint32_t)cnt * drain_pct;
        double delta = drain * consume_amount;
        double dur   = ls_ld_f64(sd_beg + ((size_t)e->slot_idx[i] << 4) + 0x08U);
        double rem   = dur - delta;
        if (!(rem >= thresh)) {
            if (fb_reason) *fb_reason = LS_FB_REFILL;
            return 0;
        }
        new_dur[i] = rem;
    }

    if (sh) {
        for (size_t j = 0; j < n_stack; j++) {
            const uint8_t *slot = sd_beg + (j << 4);
            sh->p2_expect_id[j]       = ls_ld_u16(slot);
            sh->p2_expect_qual[j]     = slot[2];
            sh->p2_expect_dur_bits[j] = ls_ld_u64(slot + 0x08U);
        }
        for (size_t i = 0; i < n_ing; i++) {
            sh->p2_expect_dur_bits[e->slot_idx[i]] = ls_f64_bits(new_dur[i]);
        }
        sh->p2_sd_beg  = sd_beg;
        sh->p2_n_stack = n_stack;
        sh->p2_active  = 1;
    }

    if (do_write) {
        for (size_t i = 0; i < n_ing; i++) {
            ls_st_f64(sd_beg + ((size_t)e->slot_idx[i] << 4) + 0x08U, new_dur[i]);
        }
    }
    if (fb_reason) *fb_reason = LS_FB_NONE;
    return 1;
}

#ifdef __clang__
#pragma STDC FP_CONTRACT DEFAULT
#else
#pragma GCC pop_options
#endif

static inline void ls_record_cache_hit(int hit_kind) {
    if (hit_kind == 0)      __atomic_fetch_add(&ls_stats.cache_hit0, 1UL, __ATOMIC_RELAXED);
    else if (hit_kind == 1) __atomic_fetch_add(&ls_stats.cache_hitn, 1UL, __ATOMIC_RELAXED);
    else if (hit_kind == 2) __atomic_fetch_add(&ls_stats.cache_build, 1UL, __ATOMIC_RELAXED);
}

static int fa_lab_slots_p1_live(uint8_t *lab, const uint8_t *ing_beg,
                                const uint8_t *ing_end, double d_base) {
    return fa_lab_slots_p1_eval(lab, ing_beg, ing_end, d_base, NULL, NULL);
}

static int fa_lab_slots_p2_live(uint8_t *lab, const uint8_t *ing_beg,
                                const uint8_t *ing_end, double consume_amount) {
    return fa_lab_slots_p2_eval(lab, ing_beg, ing_end, consume_amount, 1, NULL, NULL, NULL);
}

static int fa_lab_slots_p1_count(uint8_t *lab, const uint8_t *ing_beg,
                                 const uint8_t *ing_end, double d_base) {
    int reason = LS_FB_NONE, hit_kind = -1;
    int ok = fa_lab_slots_p1_eval(lab, ing_beg, ing_end, d_base, &reason, &hit_kind);
    ls_record_cache_hit(hit_kind);
    if (ok)                        __atomic_fetch_add(&ls_stats.p1_fast, 1UL, __ATOMIC_RELAXED);
    else if (reason == LS_FB_DUR)  __atomic_fetch_add(&ls_stats.p1_fb_dur, 1UL, __ATOMIC_RELAXED);
    else if (reason == LS_FB_MISS) __atomic_fetch_add(&ls_stats.p1_fb_miss, 1UL, __ATOMIC_RELAXED);
    else                           __atomic_fetch_add(&ls_stats.p1_fb_cap, 1UL, __ATOMIC_RELAXED);
    return ok;
}

static int fa_lab_slots_p2_count(uint8_t *lab, const uint8_t *ing_beg,
                                 const uint8_t *ing_end, double consume_amount) {
    int reason = LS_FB_NONE, hit_kind = -1;
    int ok = fa_lab_slots_p2_eval(lab, ing_beg, ing_end, consume_amount, 1, NULL, &reason, &hit_kind);
    ls_record_cache_hit(hit_kind);
    if (ok)                          __atomic_fetch_add(&ls_stats.p2_fast, 1UL, __ATOMIC_RELAXED);
    else if (reason == LS_FB_REFILL) __atomic_fetch_add(&ls_stats.p2_fb_refill, 1UL, __ATOMIC_RELAXED);
    else if (reason == LS_FB_MISS)   __atomic_fetch_add(&ls_stats.p2_fb_miss, 1UL, __ATOMIC_RELAXED);
    else                             __atomic_fetch_add(&ls_stats.p2_fb_cap, 1UL, __ATOMIC_RELAXED);
    return ok;
}

static int fa_lab_slots_p1_shadow_enter(uint8_t *lab, const uint8_t *ing_beg,
                                        const uint8_t *ing_end, double d_base) {
    int reason = LS_FB_NONE, hit_kind = -1;
    tls_ls_shadow.p1_active = 0;
    int ok = fa_lab_slots_p1_eval(lab, ing_beg, ing_end, d_base, &reason, &hit_kind);
    ls_record_cache_hit(hit_kind);
    if (ok) {
        tls_ls_shadow.p1_active = 1;
        tls_ls_shadow.p1_expect_d_bits = ls_f64_bits(d_base);
        __atomic_fetch_add(&ls_stats.p1_fast, 1UL, __ATOMIC_RELAXED);
    } else if (reason == LS_FB_DUR)  __atomic_fetch_add(&ls_stats.p1_fb_dur, 1UL, __ATOMIC_RELAXED);
    else if (reason == LS_FB_MISS)   __atomic_fetch_add(&ls_stats.p1_fb_miss, 1UL, __ATOMIC_RELAXED);
    else                             __atomic_fetch_add(&ls_stats.p1_fb_cap, 1UL, __ATOMIC_RELAXED);
    return ok;
}

static void fa_lab_slots_p1_shadow_verify(double d_base, double native_d) {
    if (!tls_ls_shadow.p1_active) return;
    tls_ls_shadow.p1_active = 0;
    uint64_t exp = tls_ls_shadow.p1_expect_d_bits;
    int bad = (ls_f64_bits(d_base) != exp) || (ls_f64_bits(native_d) != exp);
    __atomic_fetch_add(&ls_stats.p1_checks, 1UL, __ATOMIC_RELAXED);
    if (bad) __atomic_fetch_add(&ls_stats.p1_mism, 1UL, __ATOMIC_RELAXED);
}

static int fa_lab_slots_p2_shadow_enter(uint8_t *lab, const uint8_t *ing_beg,
                                        const uint8_t *ing_end, double consume_amount) {
    int reason = LS_FB_NONE, hit_kind = -1;
    tls_ls_shadow.p2_active = 0;
    int ok = fa_lab_slots_p2_eval(lab, ing_beg, ing_end, consume_amount, 0,
                                  &tls_ls_shadow, &reason, &hit_kind);
    ls_record_cache_hit(hit_kind);
    if (ok)                          __atomic_fetch_add(&ls_stats.p2_fast, 1UL, __ATOMIC_RELAXED);
    else if (reason == LS_FB_REFILL) __atomic_fetch_add(&ls_stats.p2_fb_refill, 1UL, __ATOMIC_RELAXED);
    else if (reason == LS_FB_MISS)   __atomic_fetch_add(&ls_stats.p2_fb_miss, 1UL, __ATOMIC_RELAXED);
    else                             __atomic_fetch_add(&ls_stats.p2_fb_cap, 1UL, __ATOMIC_RELAXED);
    return ok;
}

static void fa_lab_slots_p2_shadow_verify(uint8_t *lab) {
    if (!tls_ls_shadow.p2_active) return;
    tls_ls_shadow.p2_active = 0;
    uint8_t *sd_beg = (uint8_t *)ls_ld_ptr(lab + 0x108);
    uint8_t *sd_end = (uint8_t *)ls_ld_ptr(lab + 0x110);
    int bad = 0;
    if (sd_beg != tls_ls_shadow.p2_sd_beg || sd_end <= sd_beg ||
        (((uintptr_t)(sd_end - sd_beg)) & 0xfU) != 0) {
        bad = 1;
    } else {
        size_t n_stack = (size_t)((uintptr_t)(sd_end - sd_beg) >> 4);
        if (n_stack != tls_ls_shadow.p2_n_stack) {
            bad = 1;
        } else {
            for (size_t j = 0; j < n_stack; j++) {
                const uint8_t *slot = sd_beg + (j << 4);
                bad |= (ls_ld_u16(slot) != tls_ls_shadow.p2_expect_id[j]);
                bad |= (slot[2] != tls_ls_shadow.p2_expect_qual[j]);
                bad |= (ls_ld_u64(slot + 0x08U) != tls_ls_shadow.p2_expect_dur_bits[j]);
            }
        }
    }
    __atomic_fetch_add(&ls_stats.p2_checks, 1UL, __ATOMIC_RELAXED);
    if (bad) __atomic_fetch_add(&ls_stats.p2_mism, 1UL, __ATOMIC_RELAXED);
}

static void fa_lab_slots_shadow_epilogue(void) {
    if (tls_ls_shadow.p1_active) {
        tls_ls_shadow.p1_active = 0;
        __atomic_fetch_add(&ls_stats.p1_checks, 1UL, __ATOMIC_RELAXED);
        __atomic_fetch_add(&ls_stats.p1_mism, 1UL, __ATOMIC_RELAXED);
    }
    if (tls_ls_shadow.p2_active) {
        tls_ls_shadow.p2_active = 0;
        __atomic_fetch_add(&ls_stats.p2_checks, 1UL, __ATOMIC_RELAXED);
        __atomic_fetch_add(&ls_stats.p2_mism, 1UL, __ATOMIC_RELAXED);
    }
}

static void fa_lab_slots_report(void) {
    unsigned long p1_fast   = __atomic_load_n(&ls_stats.p1_fast, __ATOMIC_RELAXED);
    unsigned long p1_dur    = __atomic_load_n(&ls_stats.p1_fb_dur, __ATOMIC_RELAXED);
    unsigned long p1_miss   = __atomic_load_n(&ls_stats.p1_fb_miss, __ATOMIC_RELAXED);
    unsigned long p1_cap    = __atomic_load_n(&ls_stats.p1_fb_cap, __ATOMIC_RELAXED);
    unsigned long p1_checks = __atomic_load_n(&ls_stats.p1_checks, __ATOMIC_RELAXED);
    unsigned long p1_mism   = __atomic_load_n(&ls_stats.p1_mism, __ATOMIC_RELAXED);
    unsigned long p2_fast   = __atomic_load_n(&ls_stats.p2_fast, __ATOMIC_RELAXED);
    unsigned long p2_refill = __atomic_load_n(&ls_stats.p2_fb_refill, __ATOMIC_RELAXED);
    unsigned long p2_miss   = __atomic_load_n(&ls_stats.p2_fb_miss, __ATOMIC_RELAXED);
    unsigned long p2_cap    = __atomic_load_n(&ls_stats.p2_fb_cap, __ATOMIC_RELAXED);
    unsigned long p2_checks = __atomic_load_n(&ls_stats.p2_checks, __ATOMIC_RELAXED);
    unsigned long p2_mism   = __atomic_load_n(&ls_stats.p2_mism, __ATOMIC_RELAXED);
    unsigned long hit0      = __atomic_load_n(&ls_stats.cache_hit0, __ATOMIC_RELAXED);
    unsigned long hitn      = __atomic_load_n(&ls_stats.cache_hitn, __ATOMIC_RELAXED);
    unsigned long build     = __atomic_load_n(&ls_stats.cache_build, __ATOMIC_RELAXED);
    char buf[384];
    int n = snprintf(buf, sizeof(buf),
        "[FA LAB_SLOTS] mode=%d on=%d "
        "p1(fast=%lu fb_dur=%lu fb_miss=%lu fb_cap=%lu checks=%lu mism=%lu) "
        "p2(fast=%lu fb_refill=%lu fb_miss=%lu fb_cap=%lu checks=%lu mism=%lu) "
        "cache(hit0=%lu hitN=%lu build=%lu)\n",
        cfg_lab_slots, lab_slots_active,
        p1_fast, p1_dur, p1_miss, p1_cap, p1_checks, p1_mism,
        p2_fast, p2_refill, p2_miss, p2_cap, p2_checks, p2_mism,
        hit0, hitn, build);
    fa_write_stderr_sn(buf, sizeof(buf), n);
}

static int fa_lab_slots_install(void) {
    if (!sym_table || !fa_build_id_2128(exe_build_id, exe_build_id_valid)) return 0;
    const uint8_t *p = (const uint8_t *)fa_symbol_at_size("_ZN3Lab15performResearchEv", LS_FN_SIZE);
    if (!p ||
        memcmp(p + 0x000, "\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x55\x41\x54\x53\x48\x83\xec\x28", 17) ||
        memcmp(p + 0x045, "\x4c\x8b\xb1\x10\x02\x00\x00\x4c\x8b\xb9\x18\x02\x00\x00\x66\x0f\x28\xe3\x4d\x39\xfe\x0f\x84\x0f\x01\x00\x00", 27) ||
        memcmp(p + 0x060, "\x66\x0f\x28\xe3\x48\x8b\x97\x08\x01\x00\x00\x48\x8b\xb7\x10\x01\x00\x00\xb0\x03\x48\x39\xf2\x0f\x84\xee\x06\x00\x00", 29) ||
        memcmp(p + 0x090, "\x66\x39\x0a\x74\x0e\x48\x83\xc2\x10\x48\x39\xf2\x75\xf2\xe9\xc8\x06\x00\x00", 19) ||
        memcmp(p + 0x0a3, "\x41\x0f\xb7\x46\x10\x0f\x57\xc9\xf2\x0f\x2a\xc8\xf2\x0f\x59\x8f\xe8\x00\x00\x00\xf2\x0f\x10\x52\x08\x66\x0f\x28\xc4\xf2\x0f\x59\xc1\x66\x0f\x2e\xc2\x0f\x86", 39) ||
        memcmp(p + 0x16f, "\xb0\x03\x66\x0f\x57\xc0\x66\x0f\x2e\xc4\x0f\x83\xec\x05\x00\x00", 16) ||
        memcmp(p + 0x1e1, "\x48\x89\x7d\xd0\x48\x89\xc7\xb9\x01\x00", 10) ||
        memcmp(p + 0x329, "\x4c\x8b\xa8\x10\x02\x00\x00\x48\x8b\xb0\x18\x02\x00\x00\x49\x39\xf5\xf2\x0f\x11\x55\xb8\x0f\x84\xbd\x01\x00\x00", 28) ||
        memcmp(p + 0x345, "\xf2\x0f\x10\x1d", 4) ||
        memcmp(p + 0x34d, "\xf2\x0f\x11\x65\xc0\x48\x89\x75\xc8\xeb\x65", 11) ||
        memcmp(p + 0x3e0, "\x66\x41\x39\x07\x74\x0c\x49\x83\xc7\x10\x49\x39\xd7\x75\xf1\x45\x31\xff", 18) ||
        memcmp(p + 0x3f2, "\x41\x0f\xb7\x55\x10\x0f\x57\xc0\xf2\x0f\x2a\xc2\xf2\x0f\x59\x81\xe8\x00\x00\x00\xf2\x0f\x59\xc4\xf2\x41\x0f\x10\x4f\x08\xf2\x0f\x5c\xc8\xf2\x41\x0f\x11\x4f\x08\x66\x0f\x2e\xd9\x76\x90", 46) ||
        memcmp(p + 0x4fb, "\x48\x8b\x99\xf0\x00\x00\x00\x48\x83\xbb\x90\x00\x00\x00\x00", 15) ||
        memcmp(p + 0x76b, "\x48\x83\xc4\x28\x5b\x41\x5c\x41\x5d\x41\x5e\x41\x5f\x5d\xc3", 15)) {
        return 0;
    }

    int32_t th_rel = ls_ld_i32(p + 0x345 + 4);
    const uint8_t *th_ptr = (p + 0x345 + 8) + th_rel;
    if (ls_ld_u64(th_ptr) != LS_REFILL_THRESH_BITS) return 0;

    uintptr_t p1_enter = (uintptr_t)(p + 0x05a);
    uintptr_t p1_cont  = (uintptr_t)(p + 0x060);
    uintptr_t p1_exit  = (uintptr_t)(p + 0x16f);
    uintptr_t p2_enter = (uintptr_t)(p + 0x33f);
    uintptr_t p2_cont  = (uintptr_t)(p + 0x345);
    uintptr_t p2_exit  = (uintptr_t)(p + 0x4fb);
    uintptr_t p2_empty = (uintptr_t)(p + 0x502);
    uintptr_t epilogue = (uintptr_t)(p + 0x76b);

    uint8_t *page = fa_rscan_alloc_near(p1_enter);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patches[5];
    size_t npatches = 0;

    if (cfg_lab_slots == 1) {
        uintptr_t p1_fn = cfg_stats >= 2 ? (uintptr_t)fa_lab_slots_p1_count
                                         : (uintptr_t)fa_lab_slots_p1_live;
        uintptr_t p2_fn = cfg_stats >= 2 ? (uintptr_t)fa_lab_slots_p2_count
                                         : (uintptr_t)fa_lab_slots_p2_live;

        // Patch 0: p1_enter (+0x05a, 6B)
        patches[npatches++] = (FaRsPatch){ p1_enter, rs_pc(&e), 6 };
        rs_bytes(&e, "\x0f\x84", 2); // je .p1_hit
        size_t j_p1_empty = e.pos;
        rs_u32(&e, 0);
        rs_bytes(&e, "\x48\x83\xec\x10", 4);         // sub $0x10, %rsp
        rs_bytes(&e, "\x48\x89\x3c\x24", 4);         // mov %rdi, (%rsp)
        rs_bytes(&e, "\xf2\x0f\x11\x5c\x24\x08", 6); // movsd %xmm3, 8(%rsp)
        rs_bytes(&e, "\x4c\x89\xf6", 3);             // mov %r14, %rsi
        rs_bytes(&e, "\x4c\x89\xfa", 3);             // mov %r15, %rdx
        rs_bytes(&e, "\x66\x0f\x28\xc3", 4);         // movapd %xmm3, %xmm0
        rs_call_fn(&e, p1_fn);
        rs_bytes(&e, "\x48\x8b\x3c\x24", 4);         // mov (%rsp), %rdi
        rs_bytes(&e, "\xf2\x0f\x10\x5c\x24\x08", 6); // movsd 8(%rsp), %xmm3
        rs_bytes(&e, "\x66\x0f\x28\xe3", 4);         // movapd %xmm3, %xmm4
        rs_bytes(&e, "\x48\x83\xc4\x10", 4);         // add $0x10, %rsp
        rs_bytes(&e, "\x85\xc0", 2);                 // test %eax, %eax
        rs_bytes(&e, "\x0f\x85", 2);                 // jne .p1_hit
        size_t j_p1_hit = e.pos;
        rs_u32(&e, 0);
        rs_jmp_abs(&e, p1_cont);
        size_t lbl_p1_hit = e.pos;
        int32_t d1 = (int32_t)(lbl_p1_hit - (j_p1_empty + 4U));
        int32_t d2 = (int32_t)(lbl_p1_hit - (j_p1_hit + 4U));
        memcpy(e.buf + j_p1_empty, &d1, 4);
        memcpy(e.buf + j_p1_hit,   &d2, 4);
        rs_jmp_abs(&e, p1_exit);

        // Patch 1: p2_enter (+0x33f, 6B)
        rs_align16(&e);
        patches[npatches++] = (FaRsPatch){ p2_enter, rs_pc(&e), 6 };
        rs_bytes(&e, "\x0f\x84", 2); // je .p2_empty
        size_t j_p2_empty = e.pos;
        rs_u32(&e, 0);
        rs_bytes(&e, "\x48\x83\xec\x10", 4);         // sub $0x10, %rsp
        rs_bytes(&e, "\x48\x89\x34\x24", 4);         // mov %rsi, (%rsp)
        rs_bytes(&e, "\xf2\x0f\x11\x64\x24\x08", 6); // movsd %xmm4, 8(%rsp)
        rs_bytes(&e, "\x48\x89\xf2", 3);             // mov %rsi, %rdx
        rs_bytes(&e, "\x48\x89\xcf", 3);             // mov %rcx, %rdi
        rs_bytes(&e, "\x4c\x89\xee", 3);             // mov %r13, %rsi
        rs_bytes(&e, "\x66\x0f\x28\xc4", 4);         // movapd %xmm4, %xmm0
        rs_call_fn(&e, p2_fn);
        rs_bytes(&e, "\x48\x8b\x34\x24", 4);         // mov (%rsp), %rsi
        rs_bytes(&e, "\xf2\x0f\x10\x64\x24\x08", 6); // movsd 8(%rsp), %xmm4
        rs_bytes(&e, "\x48\x83\xc4\x10", 4);         // add $0x10, %rsp
        rs_bytes(&e, "\x48\x8b\x4d\xd0", 4);         // mov -0x30(%rbp), %rcx
        rs_bytes(&e, "\xf2\x0f\x10\x55\xb8", 5);     // movsd -0x48(%rbp), %xmm2
        rs_bytes(&e, "\x85\xc0", 2);                 // test %eax, %eax
        rs_bytes(&e, "\x0f\x85", 2);                 // jne .p2_hit
        size_t j_p2_hit = e.pos;
        rs_u32(&e, 0);
        rs_jmp_abs(&e, p2_cont);
        size_t lbl_p2_hit = e.pos;
        int32_t d3 = (int32_t)(lbl_p2_hit - (j_p2_hit + 4U));
        memcpy(e.buf + j_p2_hit, &d3, 4);
        rs_jmp_abs(&e, p2_exit);
        size_t lbl_p2_empty = e.pos;
        int32_t d4 = (int32_t)(lbl_p2_empty - (j_p2_empty + 4U));
        memcpy(e.buf + j_p2_empty, &d4, 4);
        rs_jmp_abs(&e, p2_empty);
    } else {
        // Patch 0: p1_enter (+0x05a, 6B)
        patches[npatches++] = (FaRsPatch){ p1_enter, rs_pc(&e), 6 };
        rs_bytes(&e, "\x0f\x84", 2); // je .p1_empty
        size_t j_p1_empty = e.pos;
        rs_u32(&e, 0);
        rs_bytes(&e, "\x48\x83\xec\x10", 4);         // sub $0x10, %rsp
        rs_bytes(&e, "\x48\x89\x3c\x24", 4);         // mov %rdi, (%rsp)
        rs_bytes(&e, "\xf2\x0f\x11\x5c\x24\x08", 6); // movsd %xmm3, 8(%rsp)
        rs_bytes(&e, "\x4c\x89\xf6", 3);             // mov %r14, %rsi
        rs_bytes(&e, "\x4c\x89\xfa", 3);             // mov %r15, %rdx
        rs_bytes(&e, "\x66\x0f\x28\xc3", 4);         // movapd %xmm3, %xmm0
        rs_call_fn(&e, (uintptr_t)fa_lab_slots_p1_shadow_enter);
        rs_bytes(&e, "\x48\x8b\x3c\x24", 4);         // mov (%rsp), %rdi
        rs_bytes(&e, "\xf2\x0f\x10\x5c\x24\x08", 6); // movsd 8(%rsp), %xmm3
        rs_bytes(&e, "\x66\x0f\x28\xe3", 4);         // movapd %xmm3, %xmm4
        rs_bytes(&e, "\x48\x83\xc4\x10", 4);         // add $0x10, %rsp
        rs_jmp_abs(&e, p1_cont);
        size_t lbl_p1_empty = e.pos;
        int32_t d1 = (int32_t)(lbl_p1_empty - (j_p1_empty + 4U));
        memcpy(e.buf + j_p1_empty, &d1, 4);
        rs_jmp_abs(&e, p1_exit);

        // Patch 1: p1_exit (+0x16f, 6B)
        rs_align16(&e);
        patches[npatches++] = (FaRsPatch){ p1_exit, rs_pc(&e), 6 };
        rs_bytes(&e, "\x48\x83\xec\x20", 4);         // sub $0x20, %rsp
        rs_bytes(&e, "\x48\x89\x3c\x24", 4);         // mov %rdi, (%rsp)
        rs_bytes(&e, "\xf2\x0f\x11\x5c\x24\x08", 6); // movsd %xmm3, 8(%rsp)
        rs_bytes(&e, "\xf2\x0f\x11\x64\x24\x10", 6); // movsd %xmm4, 16(%rsp)
        rs_bytes(&e, "\x66\x0f\x28\xc3", 4);         // movapd %xmm3, %xmm0
        rs_bytes(&e, "\x66\x0f\x28\xcc", 4);         // movapd %xmm4, %xmm1
        rs_call_fn(&e, (uintptr_t)fa_lab_slots_p1_shadow_verify);
        rs_bytes(&e, "\x48\x8b\x3c\x24", 4);         // mov (%rsp), %rdi
        rs_bytes(&e, "\xf2\x0f\x10\x5c\x24\x08", 6); // movsd 8(%rsp), %xmm3
        rs_bytes(&e, "\xf2\x0f\x10\x64\x24\x10", 6); // movsd 16(%rsp), %xmm4
        rs_bytes(&e, "\x48\x83\xc4\x20", 4);         // add $0x20, %rsp
        rs_bytes(&e, (const void *)p1_exit, 6);
        rs_jmp_abs(&e, p1_exit + 6);

        // Patch 2: p2_enter (+0x33f, 6B)
        rs_align16(&e);
        patches[npatches++] = (FaRsPatch){ p2_enter, rs_pc(&e), 6 };
        rs_bytes(&e, "\x0f\x84", 2); // je .p2_empty
        size_t j_p2_empty = e.pos;
        rs_u32(&e, 0);
        rs_bytes(&e, "\x48\x83\xec\x10", 4);         // sub $0x10, %rsp
        rs_bytes(&e, "\x48\x89\x34\x24", 4);         // mov %rsi, (%rsp)
        rs_bytes(&e, "\xf2\x0f\x11\x64\x24\x08", 6); // movsd %xmm4, 8(%rsp)
        rs_bytes(&e, "\x48\x89\xf2", 3);             // mov %rsi, %rdx
        rs_bytes(&e, "\x48\x89\xcf", 3);             // mov %rcx, %rdi
        rs_bytes(&e, "\x4c\x89\xee", 3);             // mov %r13, %rsi
        rs_bytes(&e, "\x66\x0f\x28\xc4", 4);         // movapd %xmm4, %xmm0
        rs_call_fn(&e, (uintptr_t)fa_lab_slots_p2_shadow_enter);
        rs_bytes(&e, "\x48\x8b\x34\x24", 4);         // mov (%rsp), %rsi
        rs_bytes(&e, "\xf2\x0f\x10\x64\x24\x08", 6); // movsd 8(%rsp), %xmm4
        rs_bytes(&e, "\x48\x83\xc4\x10", 4);         // add $0x10, %rsp
        rs_bytes(&e, "\x48\x8b\x4d\xd0", 4);         // mov -0x30(%rbp), %rcx
        rs_bytes(&e, "\xf2\x0f\x10\x55\xb8", 5);     // movsd -0x48(%rbp), %xmm2
        rs_jmp_abs(&e, p2_cont);
        size_t lbl_p2_empty = e.pos;
        int32_t d2 = (int32_t)(lbl_p2_empty - (j_p2_empty + 4U));
        memcpy(e.buf + j_p2_empty, &d2, 4);
        rs_jmp_abs(&e, p2_empty);

        // Patch 3: p2_exit (+0x4fb, 7B)
        rs_align16(&e);
        patches[npatches++] = (FaRsPatch){ p2_exit, rs_pc(&e), 7 };
        rs_bytes(&e, "\x48\x83\xec\x10", 4);         // sub $0x10, %rsp
        rs_bytes(&e, "\x48\x89\x0c\x24", 4);         // mov %rcx, (%rsp)
        rs_bytes(&e, "\xf2\x0f\x11\x54\x24\x08", 6); // movsd %xmm2, 8(%rsp)
        rs_bytes(&e, "\x48\x89\xcf", 3);             // mov %rcx, %rdi
        rs_call_fn(&e, (uintptr_t)fa_lab_slots_p2_shadow_verify);
        rs_bytes(&e, "\x48\x8b\x0c\x24", 4);         // mov (%rsp), %rcx
        rs_bytes(&e, "\xf2\x0f\x10\x54\x24\x08", 6); // movsd 8(%rsp), %xmm2
        rs_bytes(&e, "\x48\x83\xc4\x10", 4);         // add $0x10, %rsp
        rs_bytes(&e, (const void *)p2_exit, 7);
        rs_jmp_abs(&e, p2_exit + 7);

        // Patch 4: epilogue (+0x76b, 5B)
        rs_align16(&e);
        patches[npatches++] = (FaRsPatch){ epilogue, rs_pc(&e), 5 };
        rs_bytes(&e, "\x48\x83\xec\x10", 4);         // sub $0x10, %rsp
        rs_bytes(&e, "\x48\x89\x04\x24", 4);         // mov %rax, (%rsp)
        rs_call_fn(&e, (uintptr_t)fa_lab_slots_shadow_epilogue);
        rs_bytes(&e, "\x48\x8b\x04\x24", 4);         // mov (%rsp), %rax
        rs_bytes(&e, "\x48\x83\xc4\x10", 4);         // add $0x10, %rsp
        rs_bytes(&e, (const void *)epilogue, 5);
        rs_jmp_abs(&e, epilogue + 5);
    }

    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) != 0) {
        munmap(page, 4096);
        return 0;
    }
    __builtin___clear_cache((char *)page, (char *)(page + e.pos));
    if (!fa_patch_branches(patches, npatches, 0)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
