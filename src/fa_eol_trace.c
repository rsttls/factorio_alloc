// ============================================================================
// Predictive Inserter Visit-Order Prefetcher (FA_EOL_TRACE)
// Modes:
//   0 = off (standard FA_EOL_OPT Inserter bridge)
//   1 = guarded trace prefetch, lead 8 (production candidate)
//   2 = record-only + EOL2 hints (overhead & telemetry probe)
//   3 = guarded trace prefetch, lead 4 (ablation)
//   4 = unguarded trace prefetch, lead 8 (ablation)
//   5 = guarded trace prefetch, lead 8 + adaptive cooldown (skip 32 after 2 rev)
// ============================================================================

#define EOL_TRACE_INVALID       (~0ULL)
#define EOL_TRACE_MAX_LISTS     64U
#define EOL_TRACE_INIT_CAP      2048U
#define EOL_TRACE_MAX_LIST_CAP  131072U
#define EOL_TRACE_POOL_ENTRIES  1048576U // 16 MiB fixed pre-allocated pool
#define EOL_TRACE_GUARD_WIN     64U
#define EOL_TRACE_GUARD_MAX_BAD 16U
#define EOL_TRACE_COOL_FAILS    2U
#define EOL_TRACE_COOL_SKIP     32U
#define EOL_TRACE_BODY_SPAN     0x2c0U   // 704 B Inserter
#define EOL_TRACE_ES_SPAN       0x30U    // 48 B ElectricEnergySource

typedef struct {
    uint64_t body_off;
    uint64_t es_off;
} EolTraceEntry;
_Static_assert(sizeof(EolTraceEntry) == 16, "EolTraceEntry must remain 16 bytes");

typedef struct {
    uintptr_t      sent;
    uintptr_t      iter_ptr;
    uint64_t       owner_gen;
    uint64_t       last_epoch;
    EolTraceEntry *buf[2];
    uint32_t       cap;
    uint32_t       prev_len;
    uint8_t        prev_idx;
    uint8_t        prev_valid;
    uint8_t        consec_reverts;
    uint8_t        cool_rem;
} EolTraceList;

typedef void (*eol_trace_surf_load_fn)(void *, void *, void *, uint32_t, void *);

static EolTraceEntry         *eol_trace_pool;
static uint32_t               eol_trace_pool_used;
static EolTraceList           eol_trace_lists[EOL_TRACE_MAX_LISTS];
static uint32_t               eol_trace_num_lists;
static uint64_t               eol_trace_epoch = 1ULL;
static uint64_t               eol_trace_seen_gen = 1ULL;
static eol_trace_surf_load_fn eol_trace_orig_surf_load;

// Diagnostic counters (only updated when diag != 0)
static uint64_t eol_trace_stat_passes;
static uint64_t eol_trace_stat_trace_passes;
static uint64_t eol_trace_stat_reverted_passes;
static uint64_t eol_trace_stat_cool_passes;
static uint64_t eol_trace_stat_visits;
static uint32_t eol_trace_stat_max_len;
static uint64_t eol_trace_stat_hit_exact;
static uint64_t eol_trace_stat_hit_pm1;
static uint64_t eol_trace_stat_hit_pm4;
static uint64_t eol_trace_stat_miss_gt4;
static uint64_t eol_trace_stat_es_changed;
static uint64_t eol_trace_stat_has_cb;
static uint64_t eol_trace_stat_pf_body;
static uint64_t eol_trace_stat_pf_body_skip;
static uint64_t eol_trace_stat_pf_es;
static uint64_t eol_trace_stat_pf_es_skip;
static uint64_t eol_trace_stat_ext_body;
static uint64_t eol_trace_stat_ext_es;
static uint64_t eol_trace_stat_overflows;
static uint64_t eol_trace_stat_pool_full;
static uint64_t eol_trace_stat_inval_gen;
static uint64_t eol_trace_stat_inval_ident;
static uint64_t eol_trace_stat_inval_epoch;
static uint64_t eol_trace_stat_reentrant;

static void fa_eol_trace_surf_load_wrapper(void *surf, void *des, void *a2, uint32_t a3, void *a4) {
    __atomic_fetch_add(&eol_trace_owner_gen, 1ULL, __ATOMIC_RELEASE);
    eol_trace_orig_surf_load(surf, des, a2, a3, a4);
}

static int eol_trace_init(void) {
    if (eol_trace_pool) return 1;
    eol_trace_pool = (EolTraceEntry *)mmap_2m_aligned(
        (size_t)EOL_TRACE_POOL_ENTRIES * sizeof(EolTraceEntry), cfg_target_proc);
    if (!eol_trace_pool) return 0;

    eol_trace_num_lists = 0U;
    eol_trace_pool_used = 0U;
    eol_trace_epoch     = 1ULL;
    eol_trace_seen_gen  = __atomic_load_n(&eol_trace_owner_gen, __ATOMIC_ACQUIRE);
    memset(eol_trace_lists, 0, sizeof(eol_trace_lists));

    if (cfg_surf_part == 0 && fa_surf.load_valid && !eol_trace_load_hook_ok) {
        eol_trace_orig_surf_load = (eol_trace_surf_load_fn)fa_build_trampoline(
            fa_surf.load_addr, fa_surf.load_len);
        if (eol_trace_orig_surf_load &&
            fa_patch_entry_jmp(fa_surf.load_addr, (void *)fa_eol_trace_surf_load_wrapper)) {
            eol_trace_load_hook_ok = 1;
        }
    }

    eol_trace_active = 1;
    return 1;
}

static inline void eol_trace_snapshot_slices(size_t psz, uint64_t rmask[2]) {
    rmask[0] = 0ULL;
    rmask[1] = 0ULL;
    uint32_t nslices = (uint32_t)(psz >> 30);
    if (nslices > MAX_POOL_GB) nslices = MAX_POOL_GB;
    if (nslices == 0U && psz > 0U) nslices = 1U;
    for (uint32_t s = 0; s < nslices; s++) {
        if (__atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE) == 2) {
            rmask[s >> 6] |= (1ULL << (s & 63U));
        }
    }
}

static inline int eol_trace_range_ready(const uint64_t rmask[2], uint64_t off, uint32_t span) {
    uint32_t s0 = (uint32_t)(off >> 30);
    if (s0 >= MAX_POOL_GB) return 0;
    if (((rmask[s0 >> 6] >> (s0 & 63U)) & 1ULL) == 0ULL) return 0;
    uint32_t s1 = (uint32_t)((off + (uint64_t)(span - 1U)) >> 30);
    if (__builtin_expect(s1 != s0, 0)) {
        if (s1 >= MAX_POOL_GB) return 0;
        if (((rmask[s1 >> 6] >> (s1 & 63U)) & 1ULL) == 0ULL) return 0;
    }
    return 1;
}

static __attribute__((noinline)) int eol_trace_refresh_ready(uint64_t rmask[2], uint64_t off, uint32_t span) {
    uint32_t s0 = (uint32_t)(off >> 30);
    uint32_t s1 = (uint32_t)((off + (uint64_t)(span - 1U)) >> 30);
    if (s0 >= MAX_POOL_GB || s1 >= MAX_POOL_GB) return 0;
    for (uint32_t s = s0; s <= s1; s++) {
        if (__atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE) != 2) return 0;
        rmask[s >> 6] |= (1ULL << (s & 63U));
    }
    return 1;
}

static inline uint64_t eol_trace_encode_ptr(const void *ptr, uintptr_t pbase,
                                            uint64_t max_off, uint64_t rmask[2],
                                            uint32_t span) {
    if (!ptr || (uintptr_t)ptr < pbase) return EOL_TRACE_INVALID;
    uint64_t off = (uint64_t)((uintptr_t)ptr - pbase);
    if (off > max_off) return EOL_TRACE_INVALID;
    if (__builtin_expect(!eol_trace_range_ready(rmask, off, span), 0)) {
        if (!eol_trace_refresh_ready(rmask, off, span)) return EOL_TRACE_INVALID;
    }
    return off;
}

static inline void eol_trace_pf_entry(const EolTraceEntry *h, const uint8_t *pbase,
                                      uint64_t max_body_off, uint64_t max_es_off,
                                      const uint64_t rmask[2], int diag) {
    if (__builtin_expect(h->body_off <= max_body_off &&
                         eol_trace_range_ready(rmask, h->body_off, EOL_TRACE_BODY_SPAN), 1)) {
        const uint8_t *b = pbase + h->body_off;
        __builtin_prefetch(b + 0x0b8, 0, 3);
        __builtin_prefetch(b + 0x0d0, 0, 3);
        __builtin_prefetch(b + 0x140, 0, 3);
        __builtin_prefetch(b + 0x180, 0, 3);
        __builtin_prefetch(b + 0x1c0, 0, 3);
        __builtin_prefetch(b + 0x228, 0, 3);
        __builtin_prefetch(b + 0x240, 0, 3);
        __builtin_prefetch(b + 0x280, 0, 3);
        if (diag) eol_trace_stat_pf_body++;
    } else if (diag) {
        eol_trace_stat_pf_body_skip++;
    }

    if (__builtin_expect(h->es_off <= max_es_off &&
                         eol_trace_range_ready(rmask, h->es_off, EOL_TRACE_ES_SPAN), 1)) {
        const uint8_t *es = pbase + h->es_off;
        __builtin_prefetch(es + 0x10, 0, 3);
        __builtin_prefetch(es + 0x20, 0, 3);
        if (diag) eol_trace_stat_pf_es++;
    } else if (diag) {
        eol_trace_stat_pf_es_skip++;
    }
}

static inline void eol_trace_invalidate_all(void) {
    for (uint32_t i = 0; i < eol_trace_num_lists; i++) {
        eol_trace_lists[i].prev_valid     = 0U;
        eol_trace_lists[i].prev_len       = 0U;
        eol_trace_lists[i].consec_reverts = 0U;
        eol_trace_lists[i].cool_rem       = 0U;
    }
}

static inline void eol_trace_pf_eol2(void *sent, void *n1) {
    if (n1 == sent) return;
    void *n2 = *(void *const *)n1;
    const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
    eol_pf_es(*(const uint8_t *const *)(e1 + 0x258));
    eol_pf_cb(*(const uint8_t *const *)(e1 + 0x260));
    __builtin_prefetch(*(const void *const *)(e1 + 0x1d0), 0, 3);
    __builtin_prefetch(*(const void *const *)(e1 + 0x198), 0, 3);
    __builtin_prefetch(*(const void *const *)(e1 + 0x1f8), 0, 3);
    if (n2 != sent) {
        const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
        __builtin_prefetch(e2 + 0x040, 0, 3);
        __builtin_prefetch(e2 + 0x140, 0, 3);
        __builtin_prefetch(e2 + 0x180, 0, 3);
        __builtin_prefetch(e2 + 0x1c0, 0, 3);
        __builtin_prefetch(e2 + 0x240, 0, 3);
        __builtin_prefetch(e2 + 0x280, 0, 3);
        void *n3 = *(void *const *)n2;
        if (n3 != sent) __builtin_prefetch(n3, 0, 3);
    } else {
        __builtin_prefetch(e1 + 0x040, 0, 3);
        __builtin_prefetch(e1 + 0x180, 0, 3);
        __builtin_prefetch(e1 + 0x240, 0, 3);
    }
}

static __attribute__((noinline)) EolTraceList *eol_trace_alloc_list(uintptr_t sent, uintptr_t iter_ptr, uint64_t gen) {
    if (eol_trace_num_lists < EOL_TRACE_MAX_LISTS &&
        eol_trace_pool_used + 2U * EOL_TRACE_INIT_CAP <= EOL_TRACE_POOL_ENTRIES) {
        EolTraceList *lst = &eol_trace_lists[eol_trace_num_lists++];
        lst->sent           = sent;
        lst->iter_ptr       = iter_ptr;
        lst->owner_gen      = gen;
        lst->last_epoch     = eol_trace_epoch;
        lst->buf[0]         = eol_trace_pool + eol_trace_pool_used;
        lst->buf[1]         = lst->buf[0] + EOL_TRACE_INIT_CAP;
        eol_trace_pool_used += 2U * EOL_TRACE_INIT_CAP;
        lst->cap            = EOL_TRACE_INIT_CAP;
        lst->prev_len       = 0U;
        lst->prev_idx       = 0U;
        lst->prev_valid     = 0U;
        lst->consec_reverts = 0U;
        lst->cool_rem       = 0U;
        return lst;
    }
    // Evict oldest stale list if inactive for > 4 epochs
    int victim = -1;
    uint64_t oldest = eol_trace_epoch;
    for (uint32_t i = 0; i < eol_trace_num_lists; i++) {
        uint64_t ep = eol_trace_lists[i].last_epoch;
        if (eol_trace_epoch > ep + 4ULL && ep < oldest) {
            oldest = ep;
            victim = (int)i;
        }
    }
    if (victim >= 0) {
        EolTraceList *lst = &eol_trace_lists[victim];
        lst->sent           = sent;
        lst->iter_ptr       = iter_ptr;
        lst->owner_gen      = gen;
        lst->last_epoch     = eol_trace_epoch;
        lst->prev_len       = 0U;
        lst->prev_idx       = 0U;
        lst->prev_valid     = 0U;
        lst->consec_reverts = 0U;
        lst->cool_rem       = 0U;
        return lst;
    }
    return NULL;
}

static inline __attribute__((always_inline)) uint32_t eol_inserter_trace_impl(
    void *sent, void **iter_ptr, int mode, int lead, int diag) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.inserter_upd;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    if (cur == sent) return 0U;

    if (__builtin_expect(__atomic_exchange_n(&eol_trace_in_progress, 1, __ATOMIC_ACQ_REL) != 0, 0)) {
        eol_trace_invalidate_all();
        if (diag) eol_trace_stat_reentrant++;
        return eol_inserter_impl(sent, iter_ptr, 0, 0, 0, 0);
    }

    uint8_t *pbase_ptr = __atomic_load_n(&pool_base, __ATOMIC_ACQUIRE);
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    if (__builtin_expect(!pbase_ptr || psz < EOL_TRACE_BODY_SPAN || !eol_trace_pool, 0)) {
        __atomic_store_n(&eol_trace_in_progress, 0, __ATOMIC_RELEASE);
        return eol_inserter_impl(sent, iter_ptr, 0, 0, 0, 0);
    }
    const uintptr_t pbase = (uintptr_t)pbase_ptr;
    const uint64_t max_body_off = (uint64_t)(psz - EOL_TRACE_BODY_SPAN);
    const uint64_t max_es_off   = (uint64_t)(psz - EOL_TRACE_ES_SPAN);
    uint64_t rmask[2];
    eol_trace_snapshot_slices(psz, rmask);

    uint64_t gen = __atomic_load_n(&eol_trace_owner_gen, __ATOMIC_ACQUIRE);
    if (__builtin_expect(gen != eol_trace_seen_gen, 0)) {
        memset(eol_trace_lists, 0, sizeof(eol_trace_lists));
        eol_trace_num_lists = 0U;
        eol_trace_pool_used = 0U;
        eol_trace_seen_gen  = gen;
        eol_trace_epoch++;
        if (diag) eol_trace_stat_inval_gen++;
    }

    EolTraceList *lst = NULL;
    for (uint32_t i = 0; i < eol_trace_num_lists; i++) {
        if (eol_trace_lists[i].sent == (uintptr_t)sent) {
            lst = &eol_trace_lists[i];
            break;
        }
    }
    if (!lst) {
        lst = eol_trace_alloc_list((uintptr_t)sent, (uintptr_t)iter_ptr, gen);
        if (!lst) {
            if (diag) eol_trace_stat_pool_full++;
            __atomic_store_n(&eol_trace_in_progress, 0, __ATOMIC_RELEASE);
            return eol_inserter_impl(sent, iter_ptr, 0, 0, 0, 0);
        }
    } else {
        if (__builtin_expect(lst->iter_ptr != (uintptr_t)iter_ptr, 0)) {
            lst->prev_valid     = 0U;
            lst->prev_len       = 0U;
            lst->iter_ptr       = (uintptr_t)iter_ptr;
            lst->consec_reverts = 0U;
            lst->cool_rem       = 0U;
            if (diag) eol_trace_stat_inval_ident++;
        }
        if (lst->last_epoch == eol_trace_epoch) {
            eol_trace_epoch++;
        }
        if (__builtin_expect(lst->prev_valid && lst->last_epoch + 1ULL != eol_trace_epoch, 0)) {
            lst->prev_valid     = 0U;
            lst->prev_len       = 0U;
            lst->consec_reverts = 0U;
            if (diag) eol_trace_stat_inval_epoch++;
        }
        lst->last_epoch = eol_trace_epoch;
    }

    if (mode == 5 && lst->cool_rem > 0U) {
        lst->cool_rem--;
        lst->prev_valid = 0U;
        if (diag) {
            eol_trace_stat_passes++;
            eol_trace_stat_cool_passes++;
        }
        uint32_t c = eol_inserter_impl(sent, iter_ptr, 0, 0, 0, 0);
        __atomic_store_n(&eol_trace_in_progress, 0, __ATOMIC_RELEASE);
        return c;
    }

    uint8_t cur_idx          = lst->prev_idx ^ 1U;
    const EolTraceEntry *prev = lst->buf[lst->prev_idx];
    EolTraceEntry *out       = lst->buf[cur_idx];
    uint32_t prev_len        = lst->prev_valid ? lst->prev_len : 0U;
    uint32_t cap             = lst->cap;
    int guarded              = (mode == 1 || mode == 3 || mode == 5);
    int use_trace            = (mode != 2 && prev_len > (uint32_t)lead);
    int started_trace        = use_trace;
    int reverted             = 0;
    int overflowed           = 0;
    uint32_t bad             = 0U;
    uint32_t count           = 0U;

    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;

        uint8_t *ent = (uint8_t *)cur - 0xb8;
        const uint8_t *es = *(const uint8_t *const *)(ent + 0x258);
        uint64_t boff = eol_trace_encode_ptr(ent, pbase, max_body_off, rmask, EOL_TRACE_BODY_SPAN);
        uint64_t eoff = eol_trace_encode_ptr(es,  pbase, max_es_off,   rmask, EOL_TRACE_ES_SPAN);

        if (__builtin_expect(count < cap, 1)) {
            out[count].body_off = boff;
            out[count].es_off   = eoff;
        } else {
            overflowed = 1;
        }

        if (diag) {
            if (boff == EOL_TRACE_INVALID) eol_trace_stat_ext_body++;
            if (es && eoff == EOL_TRACE_INVALID) eol_trace_stat_ext_es++;
            if (*(const void *const *)(ent + 0x260)) eol_trace_stat_has_cb++;
            if (prev_len > 0U && boff != EOL_TRACE_INVALID) {
                if (count < prev_len && prev[count].body_off == boff) {
                    eol_trace_stat_hit_exact++;
                    if (prev[count].es_off != eoff) eol_trace_stat_es_changed++;
                } else {
                    int m1 = ((count + 1U < prev_len && prev[count + 1U].body_off == boff) ||
                              (count > 0U && count - 1U < prev_len && prev[count - 1U].body_off == boff));
                    if (m1) {
                        eol_trace_stat_hit_pm1++;
                    } else {
                        int m4 = 0;
                        uint32_t lo = (count > 4U) ? (count - 4U) : 0U;
                        uint32_t hi = (count + 4U < prev_len) ? (count + 4U) : (prev_len - 1U);
                        for (uint32_t k = lo; k <= hi; k++) {
                            if (prev[k].body_off == boff) { m4 = 1; break; }
                        }
                        if (m4) eol_trace_stat_hit_pm4++;
                        else    eol_trace_stat_miss_gt4++;
                    }
                }
            }
        }

        if (guarded && use_trace) {
            int match = (count < prev_len && prev[count].body_off == boff) ||
                        (count + 1U < prev_len && prev[count + 1U].body_off == boff) ||
                        (count > 0U && count - 1U < prev_len && prev[count - 1U].body_off == boff);
            bad += (uint32_t)(!match);
            if ((count & (EOL_TRACE_GUARD_WIN - 1U)) == (EOL_TRACE_GUARD_WIN - 1U)) {
                if (bad > EOL_TRACE_GUARD_MAX_BAD) {
                    use_trace = 0;
                    reverted  = 1;
                }
                bad = 0U;
            }
        }

        if (use_trace) {
            uint32_t target = count + (uint32_t)lead;
            if (target < prev_len) {
                eol_trace_pf_entry(&prev[target], pbase_ptr, max_body_off, max_es_off, rmask, diag);
            } else if (count >= prev_len) {
                eol_trace_pf_eol2(sent, n1);
            }
        } else {
            eol_trace_pf_eol2(sent, n1);
        }

        upd(ent);
        cur = *iter_ptr;
        count++;
    }

    if (__builtin_expect(overflowed, 0)) {
        lst->prev_valid = 0U;
        lst->prev_len   = 0U;
        if (diag) eol_trace_stat_overflows++;
        uint32_t new_cap = cap;
        while (new_cap < count && new_cap < EOL_TRACE_MAX_LIST_CAP) {
            new_cap <<= 1;
        }
        if (new_cap > cap && eol_trace_pool_used + 2U * new_cap <= EOL_TRACE_POOL_ENTRIES) {
            lst->buf[0] = eol_trace_pool + eol_trace_pool_used;
            lst->buf[1] = lst->buf[0] + new_cap;
            eol_trace_pool_used += 2U * new_cap;
            lst->cap = new_cap;
        }
    } else {
        lst->prev_idx   = cur_idx;
        lst->prev_len   = count;
        lst->prev_valid = 1U;
        lst->owner_gen  = gen;
    }

    if (mode == 5) {
        if (reverted) {
            lst->consec_reverts++;
            if (lst->consec_reverts >= EOL_TRACE_COOL_FAILS) {
                lst->cool_rem       = EOL_TRACE_COOL_SKIP;
                lst->consec_reverts = 0U;
            }
        } else if (started_trace) {
            lst->consec_reverts = 0U;
        }
    }

    if (diag) {
        eol_trace_stat_passes++;
        eol_trace_stat_visits += count;
        if (count > eol_trace_stat_max_len) eol_trace_stat_max_len = count;
        if (started_trace) eol_trace_stat_trace_passes++;
        if (reverted)      eol_trace_stat_reverted_passes++;
    }

    __atomic_store_n(&eol_trace_in_progress, 0, __ATOMIC_RELEASE);
    return count;
}

static uint32_t fa_eol_trace_m1(void *s, void **it)      { return eol_inserter_trace_impl(s, it, 1, 8, 0); }
static uint32_t fa_eol_trace_m1_diag(void *s, void **it) { return eol_inserter_trace_impl(s, it, 1, 8, 1); }
static uint32_t fa_eol_trace_m2(void *s, void **it)      { return eol_inserter_trace_impl(s, it, 2, 8, 0); }
static uint32_t fa_eol_trace_m2_diag(void *s, void **it) { return eol_inserter_trace_impl(s, it, 2, 8, 1); }
static uint32_t fa_eol_trace_m3(void *s, void **it)      { return eol_inserter_trace_impl(s, it, 3, 4, 0); }
static uint32_t fa_eol_trace_m3_diag(void *s, void **it) { return eol_inserter_trace_impl(s, it, 3, 4, 1); }
static uint32_t fa_eol_trace_m4(void *s, void **it)      { return eol_inserter_trace_impl(s, it, 4, 8, 0); }
static uint32_t fa_eol_trace_m4_diag(void *s, void **it) { return eol_inserter_trace_impl(s, it, 4, 8, 1); }
static uint32_t fa_eol_trace_m5(void *s, void **it)      { return eol_inserter_trace_impl(s, it, 5, 8, 0); }
static uint32_t fa_eol_trace_m5_diag(void *s, void **it) { return eol_inserter_trace_impl(s, it, 5, 8, 1); }

static void *eol_trace_pick_fn(int diag) {
    switch (cfg_eol_trace) {
        case 1:  return diag ? (void *)&fa_eol_trace_m1_diag : (void *)&fa_eol_trace_m1;
        case 2:  return diag ? (void *)&fa_eol_trace_m2_diag : (void *)&fa_eol_trace_m2;
        case 3:  return diag ? (void *)&fa_eol_trace_m3_diag : (void *)&fa_eol_trace_m3;
        case 4:  return diag ? (void *)&fa_eol_trace_m4_diag : (void *)&fa_eol_trace_m4;
        case 5:  return diag ? (void *)&fa_eol_trace_m5_diag : (void *)&fa_eol_trace_m5;
        default: return NULL;
    }
}

static void fa_eol_trace_format_stats(char *buf, size_t cap) {
    if (cap == 0) return;
    snprintf(buf, cap,
        "[FA EOL TRACE] mode=%d on=%d ld=%d lists=%u pool=%u/%u "
        "passes=%lu(tr=%lu,rev=%lu,cool=%lu) visits=%lu max=%u "
        "hit=[ex=%lu,pm1=%lu,pm4=%lu,miss=%lu] es_chg=%lu cb=%lu "
        "pf=[b=%lu/%lu,e=%lu/%lu] ext=[b=%lu,e=%lu] "
        "ovf=%lu full=%lu inv=[gen=%lu,id=%lu,ep=%lu,re=%lu]\n",
        cfg_eol_trace, eol_trace_active, eol_trace_load_hook_ok,
        eol_trace_num_lists, eol_trace_pool_used, (unsigned)EOL_TRACE_POOL_ENTRIES,
        (unsigned long)eol_trace_stat_passes,
        (unsigned long)eol_trace_stat_trace_passes,
        (unsigned long)eol_trace_stat_reverted_passes,
        (unsigned long)eol_trace_stat_cool_passes,
        (unsigned long)eol_trace_stat_visits,
        eol_trace_stat_max_len,
        (unsigned long)eol_trace_stat_hit_exact,
        (unsigned long)eol_trace_stat_hit_pm1,
        (unsigned long)eol_trace_stat_hit_pm4,
        (unsigned long)eol_trace_stat_miss_gt4,
        (unsigned long)eol_trace_stat_es_changed,
        (unsigned long)eol_trace_stat_has_cb,
        (unsigned long)eol_trace_stat_pf_body,
        (unsigned long)eol_trace_stat_pf_body_skip,
        (unsigned long)eol_trace_stat_pf_es,
        (unsigned long)eol_trace_stat_pf_es_skip,
        (unsigned long)eol_trace_stat_ext_body,
        (unsigned long)eol_trace_stat_ext_es,
        (unsigned long)eol_trace_stat_overflows,
        (unsigned long)eol_trace_stat_pool_full,
        (unsigned long)eol_trace_stat_inval_gen,
        (unsigned long)eol_trace_stat_inval_ident,
        (unsigned long)eol_trace_stat_inval_epoch,
        (unsigned long)eol_trace_stat_reentrant);
}

#ifdef FA_TESTING
static void fa_eol_trace_test_reset(void) {
    eol_trace_num_lists            = 0U;
    eol_trace_pool_used            = 0U;
    eol_trace_epoch                = 1ULL;
    eol_trace_seen_gen             = __atomic_load_n(&eol_trace_owner_gen, __ATOMIC_ACQUIRE);
    eol_trace_in_progress          = 0;
    memset(eol_trace_lists, 0, sizeof(eol_trace_lists));
    eol_trace_stat_passes          = 0ULL;
    eol_trace_stat_trace_passes    = 0ULL;
    eol_trace_stat_reverted_passes = 0ULL;
    eol_trace_stat_cool_passes     = 0ULL;
    eol_trace_stat_visits          = 0ULL;
    eol_trace_stat_max_len         = 0U;
    eol_trace_stat_hit_exact       = 0ULL;
    eol_trace_stat_hit_pm1         = 0ULL;
    eol_trace_stat_hit_pm4         = 0ULL;
    eol_trace_stat_miss_gt4        = 0ULL;
    eol_trace_stat_es_changed      = 0ULL;
    eol_trace_stat_has_cb          = 0ULL;
    eol_trace_stat_pf_body         = 0ULL;
    eol_trace_stat_pf_body_skip    = 0ULL;
    eol_trace_stat_pf_es           = 0ULL;
    eol_trace_stat_pf_es_skip      = 0ULL;
    eol_trace_stat_ext_body        = 0ULL;
    eol_trace_stat_ext_es          = 0ULL;
    eol_trace_stat_overflows       = 0ULL;
    eol_trace_stat_pool_full       = 0ULL;
    eol_trace_stat_inval_gen       = 0ULL;
    eol_trace_stat_inval_ident     = 0ULL;
    eol_trace_stat_inval_epoch     = 0ULL;
    eol_trace_stat_reentrant       = 0ULL;
}

static uint32_t fa_eol_trace_test_run(void *sent, void **iter_ptr, void (*upd_fn)(void *), int mode, int diag) {
    if (!eol_trace_init()) return 0U;
    uintptr_t prev_upd = fa_eol_syms.inserter_upd;
    fa_eol_syms.inserter_upd = (uintptr_t)upd_fn;
    int lead = (mode == 3) ? 4 : 8;
    uint32_t n = eol_inserter_trace_impl(sent, iter_ptr, mode, lead, diag);
    fa_eol_syms.inserter_upd = prev_upd;
    return n;
}

static void fa_eol_trace_test_bump_gen(void) {
    __atomic_fetch_add(&eol_trace_owner_gen, 1ULL, __ATOMIC_RELEASE);
}

static int fa_eol_trace_test_validate_off(uint64_t off, uint32_t span) {
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    if (psz < span || span == 0U) return 0;
    uint64_t max_off = (uint64_t)(psz - span);
    if (off > max_off) return 0;
    uint64_t rmask[2];
    eol_trace_snapshot_slices(psz, rmask);
    return eol_trace_range_ready(rmask, off, span);
}

static void fa_eol_trace_test_get_stats(uint64_t out[20]) {
    out[0]  = eol_trace_stat_passes;
    out[1]  = eol_trace_stat_trace_passes;
    out[2]  = eol_trace_stat_reverted_passes;
    out[3]  = eol_trace_stat_cool_passes;
    out[4]  = eol_trace_stat_visits;
    out[5]  = eol_trace_stat_max_len;
    out[6]  = eol_trace_stat_hit_exact;
    out[7]  = eol_trace_stat_hit_pm1;
    out[8]  = eol_trace_stat_hit_pm4;
    out[9]  = eol_trace_stat_miss_gt4;
    out[10] = eol_trace_stat_es_changed;
    out[11] = eol_trace_stat_pf_body;
    out[12] = eol_trace_stat_pf_es;
    out[13] = eol_trace_stat_ext_body;
    out[14] = eol_trace_stat_ext_es;
    out[15] = eol_trace_stat_overflows;
    out[16] = eol_trace_stat_inval_gen;
    out[17] = eol_trace_stat_inval_ident;
    out[18] = eol_trace_stat_inval_epoch;
    out[19] = eol_trace_stat_reentrant;
}
#endif
