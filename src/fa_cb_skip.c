// ============================================================================
// Event-Driven / Dirty-Network ControlBehavior Dispatch (FA_CB_SKIP)
// Groups quiet-eligible InserterControlBehavior objects by connected
// CircuitNetwork*(s) in a CSR wake table. When a network's changed-bitmask
// (+0x28) is zero, all quiet behaviors on that network are skipped entirely.
//
// Modes:
//   0 = off
//   1 = relaxed two-segment (always_items + woken_items, zero merge copy)
//   2 = diagnostic + 568-byte shadow exactness verifier (runs full vanilla)
//   3 = vanilla-exact merge (sorts woken_orig_idx and merges with always)
// ============================================================================

#define CB_SKIP_MIN_COUNT 64U
#define CB_SKIP_OBJ_SIZE  568U

typedef void (*cb_prepare_fn)(void *, uint64_t, uint32_t);

typedef struct {
    void          *item;
    const uint8_t *rnet;
    const uint8_t *gnet;
    uint32_t       orig_idx;
    uint32_t       pad;
} CbSkipDual;

typedef struct {
    const uint8_t *net;
    uint32_t       nid;
    uint32_t       count;
} CbSkipHashSlot;

typedef struct __attribute__((aligned(64))) {
    uint64_t shadow_checked;
    uint64_t shadow_mismatch;
    uint32_t first_mm_off;
    uint32_t first_mm_mt;
} CbSkipWorkerStats;

typedef struct {
    // Atomic dirty flag written by ABI-preserving invalidation stubs
    uint8_t   dirty __attribute__((aligned(64)));
    int       built;
    int       active_tick; // 0=vanilla, 1=2seg, 2=diag shadow, 3=merged

    // Cache identity
    void     *cached_cbm;
    void    **cached_begin;
    void    **cached_end;
    size_t    cached_count;
    uint64_t  last_tick;
    uint32_t  settle_count;
    uint32_t  settle_retries;
    uint64_t  settle_max_tick;

    // Raw mmap slabs (never hooked malloc/free)
    uint8_t  *slab;
    size_t    slab_cap;

    // Index arrays (slice into slab)
    void          **always_items;
    uint32_t       *always_orig_idx;
    uint32_t        n_always;

    CbSkipDual     *dual_items;
    uint32_t        n_dual;

    const uint8_t **net_ptrs;
    uint32_t       *net_off;
    uint32_t        n_nets;

    void          **csr_items;
    uint32_t       *csr_orig_idx;
    uint32_t        n_csr;

    uint32_t        n_nowire;

    // Per-tick output arrays (slice into slab)
    void          **woken_items;
    uint32_t       *woken_orig_idx;
    uint32_t        n_woken;

    void          **run_items;
    void          **run_ptr;
    uint32_t        n_run;

    uint8_t        *skip_flags; // mode 2 only

    // Hash table (slice into slab)
    CbSkipHashSlot *ht;
    uint32_t        ht_cap;

    // Stats (prepare thread only)
    uint64_t stat_ticks;
    uint64_t stat_rebuilds;
    uint64_t stat_total_items;
    uint64_t stat_always_items;
    uint64_t stat_woken_items;
    uint64_t stat_skipped_items;
    uint64_t stat_active_nets;
    uint64_t stat_total_nets;
    uint64_t stat_nowire_items;
    uint64_t stat_rej[12];
} CbSkipState;

static CbSkipState       cb_skip;
static CbSkipWorkerStats cb_skip_wstats[64];
static cb_prepare_fn     orig_cbm_prepare;

static inline uint32_t cb_skip_ld_u32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static inline uint64_t cb_skip_ld_u64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}

static inline const uint8_t *cb_skip_ld_ptr(const uint8_t *p) {
    const uint8_t *v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline size_t cb_skip_align_up(size_t x, size_t a) {
    return (x + (a - 1U)) & ~(a - 1U);
}

static inline uint32_t cb_skip_hash_ptr(const void *p) {
    uintptr_t x = (uintptr_t)p;
    x ^= x >> 17;
    x *= 0xed5ad4bbULL;
    x ^= x >> 11;
    x *= 0xac4c1b51ULL;
    x ^= x >> 15;
    return (uint32_t)x;
}

// Returns 1 if quiet-eligible (may be skipped when connected net[0x28]==0).
// Returns 0 if must run every tick (placed in always_items).
static inline int cb_skip_classify_item(const void *p, uint64_t map_tick,
                                        const uint8_t **out_rnet,
                                        const uint8_t **out_gnet,
                                        int *out_recent_last,
                                        uint64_t *out_last,
                                        int *out_rej) {
    *out_rnet = NULL;
    *out_gnet = NULL;
    *out_recent_last = 0;
    *out_last = 0;
    if (out_rej) *out_rej = 0;
    if (!p || *(const uintptr_t *)p != fa_cbm.ins_vtable) { if (out_rej) *out_rej = 1; return 0; }

    const uint8_t *b = (const uint8_t *)p + fa_cbm.ins_delta;
    if (b[0x11] != 1U) { if (out_rej) *out_rej = 2; return 0; }
    if (b[0x1b8] > 1U || b[0x1f8] != 0U || b[0x20e] != 0U ||
        b[0x29] > 1U || b[0x2a] > 1U) {
        if (out_rej) *out_rej = 3;
        return 0;
    }
    if (cb_skip_ld_u64(b + 0x148) != cb_skip_ld_u64(b + 0x150) ||
        cb_skip_ld_u64(b + 0x210) != cb_skip_ld_u64(b + 0x218)) {
        if (out_rej) *out_rej = 4;
        return 0;
    }
    int has_wire = (cb_skip_ld_u64(b + 0x98) != cb_skip_ld_u64(b + 0xa0)) ||
                   (cb_skip_ld_u64(b + 0x120) != cb_skip_ld_u64(b + 0x128));
    int circ_active = (b[0x1b8] == 1U) && has_wire;
    if ((has_wire && b[0x20c] != 0U) || (circ_active && b[0x1d9] != 0U)) {
        *out_recent_last = 1;
        *out_last = map_tick;
        if (out_rej) *out_rej = 7;
        return 0;
    }
    if (!circ_active) {
        if (b[0x1f9] != 0U) { if (out_rej) *out_rej = 5; return 0; }
    } else {
        uint8_t c = b[0x1d8];
        if (c > 1U || b[0x1f9] != (uint8_t)(1U + c)) { if (out_rej) *out_rej = 6; return 0; }
    }

    if (has_wire) {
        uint64_t last = cb_skip_ld_u64(b + 0x160);
        if (map_tick < 2ULL || last >= map_tick - 1ULL) {
            *out_recent_last = 1;
            *out_last = last;
            if (out_rej) *out_rej = 7;
            return 0;
        }
        const uint8_t *rnet = (b[0x29] == 1U) ? cb_skip_ld_ptr(b + 0xb8) : NULL;
        const uint8_t *gnet = (b[0x2a] == 1U) ? cb_skip_ld_ptr(b + 0x140) : NULL;
        if (rnet && gnet && rnet == gnet) gnet = NULL;
        *out_rnet = rnet;
        *out_gnet = gnet;
    }
    return 1;
}

static int cb_skip_ensure_slab(size_t count, int need_skip_flags) {
    uint32_t ht_cap = 256U;
    while (ht_cap < count * 2U + 16U) {
        if (ht_cap >= (1U << 24)) return 0;
        ht_cap <<= 1;
    }
    size_t sz = 0;
    sz = cb_skip_align_up(sz, 64) + count * sizeof(void *);           // always_items
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // always_orig_idx
    sz = cb_skip_align_up(sz, 64) + count * sizeof(CbSkipDual);       // dual_items
    sz = cb_skip_align_up(sz, 64) + count * sizeof(const uint8_t *);  // net_ptrs
    sz = cb_skip_align_up(sz, 64) + (count + 1U) * sizeof(uint32_t);  // net_off
    sz = cb_skip_align_up(sz, 64) + count * sizeof(void *);           // csr_items
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // csr_orig_idx
    sz = cb_skip_align_up(sz, 64) + count * sizeof(void *);           // woken_items
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // woken_orig_idx
    sz = cb_skip_align_up(sz, 64) + count * sizeof(void *);           // run_items
    sz = cb_skip_align_up(sz, 64) + (size_t)ht_cap * sizeof(CbSkipHashSlot);
    if (need_skip_flags) {
        sz = cb_skip_align_up(sz, 64) + count * sizeof(uint8_t);
    }
    sz = cb_skip_align_up(sz, 4096);

    if (sz > cb_skip.slab_cap || (need_skip_flags && !cb_skip.skip_flags)) {
        if (cb_skip.slab && cb_skip.slab_cap) {
            munmap(cb_skip.slab, cb_skip.slab_cap);
            cb_skip.slab = NULL;
            cb_skip.slab_cap = 0;
        }
        size_t alloc_sz = sz + (sz >> 2);
        alloc_sz = cb_skip_align_up(alloc_sz, 4096);
        uint8_t *p = (uint8_t *)mmap(NULL, alloc_sz, PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) return 0;
        cb_skip.slab = p;
        cb_skip.slab_cap = alloc_sz;
    }

    size_t off = 0;
    uint8_t *base = cb_skip.slab;
    off = cb_skip_align_up(off, 64); cb_skip.always_items    = (void **)(base + off);          off += count * sizeof(void *);
    off = cb_skip_align_up(off, 64); cb_skip.always_orig_idx = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.dual_items      = (CbSkipDual *)(base + off);     off += count * sizeof(CbSkipDual);
    off = cb_skip_align_up(off, 64); cb_skip.net_ptrs        = (const uint8_t **)(base + off); off += count * sizeof(const uint8_t *);
    off = cb_skip_align_up(off, 64); cb_skip.net_off         = (uint32_t *)(base + off);       off += (count + 1U) * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.csr_items       = (void **)(base + off);          off += count * sizeof(void *);
    off = cb_skip_align_up(off, 64); cb_skip.csr_orig_idx    = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.woken_items     = (void **)(base + off);          off += count * sizeof(void *);
    off = cb_skip_align_up(off, 64); cb_skip.woken_orig_idx  = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.run_items       = (void **)(base + off);          off += count * sizeof(void *);
    off = cb_skip_align_up(off, 64); cb_skip.ht              = (CbSkipHashSlot *)(base + off); off += (size_t)ht_cap * sizeof(CbSkipHashSlot);
    if (need_skip_flags) {
        off = cb_skip_align_up(off, 64); cb_skip.skip_flags  = (uint8_t *)(base + off);
    } else {
        cb_skip.skip_flags = NULL;
    }
    cb_skip.ht_cap = ht_cap;
    return 1;
}

static inline CbSkipHashSlot *cb_skip_ht_get_or_insert(const uint8_t *net, uint32_t *io_nnets) {
    uint32_t mask = cb_skip.ht_cap - 1U;
    uint32_t idx = cb_skip_hash_ptr(net) & mask;
    for (;;) {
        CbSkipHashSlot *s = &cb_skip.ht[idx];
        if (!s->net) {
            uint32_t nid = (*io_nnets)++;
            s->net = net;
            s->nid = nid;
            s->count = 0U;
            cb_skip.net_ptrs[nid] = net;
            return s;
        }
        if (s->net == net) return s;
        idx = (idx + 1U) & mask;
    }
}

static inline CbSkipHashSlot *cb_skip_ht_find(const uint8_t *net) {
    uint32_t mask = cb_skip.ht_cap - 1U;
    uint32_t idx = cb_skip_hash_ptr(net) & mask;
    for (;;) {
        CbSkipHashSlot *s = &cb_skip.ht[idx];
        if (s->net == net) return s;
        if (!s->net) return NULL;
        idx = (idx + 1U) & mask;
    }
}

static int cb_skip_rebuild(void *cbm, void **begin, size_t count, uint64_t map_tick, int mode) {
    int need_flags = (mode == 2);
    if (!cb_skip_ensure_slab(count, need_flags)) {
        cb_skip.built = 0;
        return 0;
    }

    memset(cb_skip.ht, 0, (size_t)cb_skip.ht_cap * sizeof(CbSkipHashSlot));
    if (need_flags) memset(cb_skip.skip_flags, 0, count * sizeof(uint8_t));

    uint32_t n_always = 0U, n_dual = 0U, n_nets = 0U, n_csr = 0U, n_nowire = 0U;
    uint32_t settle_count = 0U;
    uint64_t settle_max_tick = 0ULL;

    // Pass 1: classify, collect always/dual, count per-network CSR buckets
    memset(cb_skip.stat_rej, 0, sizeof(cb_skip.stat_rej));
    for (size_t i = 0; i < count; i++) {
        void *item = begin[i];
        const uint8_t *rnet = NULL, *gnet = NULL;
        int recent = 0, rej = 0;
        uint64_t last = 0ULL;
        int elig = cb_skip_classify_item(item, map_tick, &rnet, &gnet, &recent, &last, &rej);
        if (!elig) {
            if (rej >= 0 && rej < 12) cb_skip.stat_rej[rej]++;
            cb_skip.always_items[n_always] = item;
            cb_skip.always_orig_idx[n_always] = (uint32_t)i;
            n_always++;
            if (recent) {
                settle_count++;
                if (last > settle_max_tick) settle_max_tick = last;
            }
            continue;
        }
        if (need_flags) cb_skip.skip_flags[i] = 1U;
        if (!rnet && !gnet) {
            n_nowire++;
        } else if (rnet && gnet) {
            cb_skip.dual_items[n_dual++] = (CbSkipDual){ item, rnet, gnet, (uint32_t)i, 0U };
        } else {
            const uint8_t *net = rnet ? rnet : gnet;
            CbSkipHashSlot *s = cb_skip_ht_get_or_insert(net, &n_nets);
            s->count++;
            n_csr++;
        }
    }

    // Build CSR offsets (reuse net_off[0..n_nets])
    uint32_t cur = 0U;
    for (uint32_t k = 0; k < n_nets; k++) {
        cb_skip.net_off[k] = cur;
        CbSkipHashSlot *s = cb_skip_ht_find(cb_skip.net_ptrs[k]);
        if (s) {
            cur += s->count;
            s->count = cb_skip.net_off[k]; // write cursor for pass 2
        }
    }
    cb_skip.net_off[n_nets] = cur;

    // Pass 2: scatter single-wire eligible items into CSR buckets
    if (n_csr > 0U) {
        for (size_t i = 0; i < count; i++) {
            if (need_flags && cb_skip.skip_flags[i] == 0U) continue;
            void *item = begin[i];
            const uint8_t *rnet = NULL, *gnet = NULL;
            int recent = 0;
            uint64_t last = 0ULL;
            if (!cb_skip_classify_item(item, map_tick, &rnet, &gnet, &recent, &last, NULL)) continue;
            if ((rnet != NULL) == (gnet != NULL)) continue; // skip nowire and dual
            const uint8_t *net = rnet ? rnet : gnet;
            CbSkipHashSlot *s = cb_skip_ht_find(net);
            if (!s) continue;
            uint32_t dst = s->count++;
            cb_skip.csr_items[dst] = item;
            cb_skip.csr_orig_idx[dst] = (uint32_t)i;
        }
    }

    cb_skip.cached_cbm      = cbm;
    cb_skip.cached_begin    = begin;
    cb_skip.cached_end      = begin + count;
    cb_skip.cached_count    = count;
    cb_skip.settle_count    = settle_count;
    cb_skip.settle_max_tick = settle_max_tick;
    cb_skip.n_always        = n_always;
    cb_skip.n_dual          = n_dual;
    cb_skip.n_nets          = n_nets;
    cb_skip.n_csr           = n_csr;
    cb_skip.n_nowire        = n_nowire;
    cb_skip.built           = 1;
    cb_skip.stat_rebuilds++;
    return 1;
}

static void cb_skip_sort_u32(uint32_t *a, uint32_t n) {
    if (n <= 1U) return;
    struct { uint32_t lo, hi; } stk[64];
    int top = 0;
    stk[top].lo = 0U;
    stk[top].hi = n - 1U;
    top++;
    while (top > 0) {
        top--;
        uint32_t lo = stk[top].lo;
        uint32_t hi = stk[top].hi;
        if (hi - lo <= 24U) {
            for (uint32_t i = lo + 1U; i <= hi; i++) {
                uint32_t v = a[i];
                uint32_t j = i;
                while (j > lo && a[j - 1U] > v) {
                    a[j] = a[j - 1U];
                    j--;
                }
                a[j] = v;
            }
            continue;
        }
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t pivot = a[mid];
        uint32_t i = lo, j = hi;
        for (;;) {
            while (a[i] < pivot) i++;
            while (a[j] > pivot) j--;
            if (i >= j) break;
            uint32_t tmp = a[i];
            a[i] = a[j];
            a[j] = tmp;
            i++;
            j--;
        }
        if (j - lo < hi - (j + 1U)) {
            if (j + 1U < hi) { stk[top].lo = j + 1U; stk[top].hi = hi; top++; }
            if (lo < j)      { stk[top].lo = lo;     stk[top].hi = j;  top++; }
        } else {
            if (lo < j)      { stk[top].lo = lo;     stk[top].hi = j;  top++; }
            if (j + 1U < hi) { stk[top].lo = j + 1U; stk[top].hi = hi; top++; }
        }
    }
}

static void fa_cbm_prepare_core(void *cbm_ptr, uint64_t map_tick, int mode) {
    uint8_t *cbm = (uint8_t *)cbm_ptr;
    void **begin = *(void ***)(cbm + fa_cbm.begin_off);
    void **end   = *(void ***)(cbm + fa_cbm.end_off);
    if (end < begin) {
        cb_skip.active_tick = 0;
        return;
    }
    size_t count = (size_t)(end - begin);

    uint8_t was_dirty = __atomic_exchange_n(&cb_skip.dirty, 0U, __ATOMIC_ACQ_REL);
    int hard_inval = !cb_skip.built ||
                     was_dirty ||
                     cbm_ptr != cb_skip.cached_cbm ||
                     begin != cb_skip.cached_begin ||
                     end != cb_skip.cached_end ||
                     map_tick != cb_skip.last_tick + 1ULL;
    if (hard_inval) cb_skip.settle_retries = 0U;
    int settle_inval = !hard_inval &&
                       cb_skip.settle_count > 0U &&
                       cb_skip.settle_retries < 2U &&
                       map_tick > cb_skip.settle_max_tick + 1ULL;
    if (settle_inval) cb_skip.settle_retries++;
    int need_rebuild = hard_inval || settle_inval;
    cb_skip.last_tick = map_tick;

    if (count < CB_SKIP_MIN_COUNT || mode <= 0 || mode > 3) {
        cb_skip.active_tick = 0;
        return;
    }
    if (need_rebuild) {
        if (!cb_skip_rebuild(cbm_ptr, begin, count, map_tick, mode)) {
            cb_skip.active_tick = 0;
            return;
        }
    }

    // Undo previous tick's mode-2 skip_flags unmarks (if any)
    if (mode == 2 && cb_skip.skip_flags && cb_skip.n_woken > 0U) {
        for (uint32_t i = 0; i < cb_skip.n_woken; i++) {
            cb_skip.skip_flags[cb_skip.woken_orig_idx[i]] = 1U;
        }
    }

    uint32_t n_woken = 0U;
    uint32_t active_nets = 0U;
    const uint32_t n_nets = cb_skip.n_nets;
    for (uint32_t k = 0; k < n_nets; k++) {
        if (k + 8U < n_nets) {
            __builtin_prefetch(cb_skip.net_ptrs[k + 8U], 0, 3);
        }
        if (cb_skip.net_ptrs[k][0x28] != 0U) {
            active_nets++;
            uint32_t s = cb_skip.net_off[k];
            uint32_t e = cb_skip.net_off[k + 1U];
            uint32_t n = e - s;
            if (mode == 1) {
                memcpy(cb_skip.woken_items + n_woken, cb_skip.csr_items + s, n * sizeof(void *));
            } else {
                memcpy(cb_skip.woken_orig_idx + n_woken, cb_skip.csr_orig_idx + s, n * sizeof(uint32_t));
            }
            n_woken += n;
        }
    }

    const uint32_t n_dual = cb_skip.n_dual;
    for (uint32_t i = 0; i < n_dual; i++) {
        const CbSkipDual *d = &cb_skip.dual_items[i];
        if ((d->rnet[0x28] | d->gnet[0x28]) != 0U) {
            if (mode == 1) cb_skip.woken_items[n_woken] = d->item;
            else cb_skip.woken_orig_idx[n_woken] = d->orig_idx;
            n_woken++;
        }
    }

    cb_skip.n_woken = n_woken;
    cb_skip.stat_ticks++;
    cb_skip.stat_total_items   += count;
    cb_skip.stat_always_items  += cb_skip.n_always;
    cb_skip.stat_woken_items   += n_woken;
    cb_skip.stat_skipped_items += (count - (size_t)cb_skip.n_always - (size_t)n_woken);
    cb_skip.stat_active_nets   += active_nets;
    cb_skip.stat_total_nets    += n_nets;
    cb_skip.stat_nowire_items  += cb_skip.n_nowire;

    if (mode == 1) {
        cb_skip.active_tick = 1;
    } else if (mode == 2) {
        for (uint32_t i = 0; i < n_woken; i++) {
            cb_skip.skip_flags[cb_skip.woken_orig_idx[i]] = 0U;
        }
        cb_skip.active_tick = 2;
    } else {
        if (n_woken == 0U) {
            cb_skip.run_ptr = cb_skip.always_items;
            cb_skip.n_run   = cb_skip.n_always;
        } else {
            cb_skip_sort_u32(cb_skip.woken_orig_idx, n_woken);
            uint32_t ia = 0U, iw = 0U, out = 0U;
            const uint32_t na = cb_skip.n_always;
            while (ia < na && iw < n_woken) {
                if (cb_skip.always_orig_idx[ia] < cb_skip.woken_orig_idx[iw]) {
                    cb_skip.run_items[out++] = cb_skip.always_items[ia++];
                } else {
                    cb_skip.run_items[out++] = begin[cb_skip.woken_orig_idx[iw++]];
                }
            }
            while (ia < na) cb_skip.run_items[out++] = cb_skip.always_items[ia++];
            while (iw < n_woken) cb_skip.run_items[out++] = begin[cb_skip.woken_orig_idx[iw++]];
            cb_skip.run_ptr = cb_skip.run_items;
            cb_skip.n_run   = out;
        }
        cb_skip.active_tick = 3;
    }
}

static void fa_cbm_prepare_wrap(void *cbm_ptr, uint64_t map_tick, uint32_t workers) {
    orig_cbm_prepare(cbm_ptr, map_tick, workers);
    if (__builtin_expect(cb_skip_active, 1)) {
        fa_cbm_prepare_core(cbm_ptr, map_tick, cfg_cb_skip);
    }
}

static void fa_cb_skip_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    buf[0] = '\0';
    uint64_t sc = 0, smm = 0;
    uint32_t mm_off = 0, mm_mt = 0;
    for (int i = 0; i < 64; i++) {
        sc  += cb_skip_wstats[i].shadow_checked;
        smm += cb_skip_wstats[i].shadow_mismatch;
        if (cb_skip_wstats[i].shadow_mismatch && !mm_off && !mm_mt) {
            mm_off = cb_skip_wstats[i].first_mm_off;
            mm_mt  = cb_skip_wstats[i].first_mm_mt;
        }
    }
    double ticks = cb_skip.stat_ticks ? (double)cb_skip.stat_ticks : 1.0;
    double tot_pct = cb_skip.stat_total_items ? 100.0 / (double)cb_skip.stat_total_items : 0.0;
    snprintf(buf, cap,
        "[FA CB SKIP] ticks=%lu rebuilds=%lu inv=%u/%u(fail=%u) nets/t=%.1f act_nets/t=%.2f | "
        "always/t=%.1f woken/t=%.1f nowire/t=%.1f skip=%.1f%% | shadow=%lu mm=%lu(off=0x%x,mt=%u) | "
        "rej=[vt=%lu,inact=%lu,flg=%lu,out=%lu,nc=%lu,st=%lu,last=%lu]\n",
        (unsigned long)cb_skip.stat_ticks,
        (unsigned long)cb_skip.stat_rebuilds,
        fa_cb_skip.inval_installed, fa_cb_skip.inval_count, fa_cb_skip.inval_failed,
        (double)cb_skip.stat_total_nets / ticks,
        (double)cb_skip.stat_active_nets / ticks,
        (double)cb_skip.stat_always_items / ticks,
        (double)cb_skip.stat_woken_items / ticks,
        (double)cb_skip.stat_nowire_items / ticks,
        (double)cb_skip.stat_skipped_items * tot_pct,
        (unsigned long)sc, (unsigned long)smm, mm_off, mm_mt,
        (unsigned long)cb_skip.stat_rej[1], (unsigned long)cb_skip.stat_rej[2],
        (unsigned long)cb_skip.stat_rej[3], (unsigned long)cb_skip.stat_rej[4],
        (unsigned long)cb_skip.stat_rej[5], (unsigned long)cb_skip.stat_rej[6],
        (unsigned long)cb_skip.stat_rej[7]);
}

static void install_cb_skip_detours(void) {
    if (!cfg_target_proc || cfg_cb_skip <= 0 || !cb_detour_active || !fa_cb_skip.valid) return;

    uint8_t *stub_page = (uint8_t *)mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stub_page == MAP_FAILED) return;

    void *tramps[FA_CB_SKIP_MAX_INVAL];
    uint8_t *stubs[FA_CB_SKIP_MAX_INVAL];
    memset(tramps, 0, sizeof(tramps));
    memset(stubs, 0, sizeof(stubs));

    uint64_t dirty_addr = (uint64_t)(uintptr_t)&cb_skip.dirty;
    uint32_t built_ok = 0;
    for (uint32_t i = 0; i < fa_cb_skip.inval_count; i++) {
        void *tr = fa_build_trampoline(fa_cb_skip.inval_addrs[i], fa_cb_skip.inval_lens[i]);
        if (!tr) {
            if (fa_cb_skip.inval_req[i]) {
                munmap(stub_page, 4096);
                return;
            }
            fa_cb_skip.inval_failed++;
            continue;
        }
        uint8_t *s = stub_page + (size_t)i * 32U;
        // movabs $&cb_skip.dirty, %r11  (49 bb <8>)
        s[0] = 0x49; s[1] = 0xbb;
        memcpy(s + 2, &dirty_addr, 8);
        // movb $1, (%r11)               (41 c6 03 01)
        s[10] = 0x41; s[11] = 0xc6; s[12] = 0x03; s[13] = 0x01;
        // jmp *tr(%rip)                 (ff 25 00 00 00 00 <8>)
        s[14] = 0xff; s[15] = 0x25;
        s[16] = 0; s[17] = 0; s[18] = 0; s[19] = 0;
        uint64_t tr_addr = (uint64_t)(uintptr_t)tr;
        memcpy(s + 20, &tr_addr, 8);

        tramps[i] = tr;
        stubs[i]  = s;
        built_ok++;
    }

    if (mprotect(stub_page, 4096, PROT_READ | PROT_EXEC) != 0) {
        munmap(stub_page, 4096);
        return;
    }
    __builtin___clear_cache((char *)stub_page, (char *)(stub_page + 4096));

    orig_cbm_prepare = (cb_prepare_fn)fa_build_trampoline(fa_cb_skip.prepare_addr,
                                                          fa_cb_skip.prepare_len);
    if (!orig_cbm_prepare) return;

    uint32_t installed = 0;
    for (uint32_t i = 0; i < fa_cb_skip.inval_count; i++) {
        if (!stubs[i]) continue;
        if (!fa_patch_entry_jmp(fa_cb_skip.inval_addrs[i], stubs[i])) {
            if (fa_cb_skip.inval_req[i]) return;
            fa_cb_skip.inval_failed++;
            continue;
        }
        installed++;
    }
    fa_cb_skip.inval_installed = installed;
    (void)built_ok;

    if (fa_patch_entry_jmp(fa_cb_skip.prepare_addr, (void *)fa_cbm_prepare_wrap)) {
        cb_skip_active = 1;
    }
}

#ifdef FA_TESTING
void fa_test_cb_skip_setup(uintptr_t ins_vtable, int32_t ins_delta,
                           uint32_t begin_off, uint32_t end_off,
                           uint32_t tick_off, uint32_t atomic_off,
                           uint32_t mt_out_off, uint32_t mt_stride,
                           uint32_t vt_idx, int mode) {
    memset(&cb_skip, 0, sizeof(cb_skip));
    memset(cb_skip_wstats, 0, sizeof(cb_skip_wstats));
    fa_cbm.ins_vtable = ins_vtable;
    fa_cbm.ins_delta  = ins_delta;
    fa_cbm.begin_off  = begin_off;
    fa_cbm.end_off    = end_off;
    fa_cbm.tick_off   = tick_off;
    fa_cbm.atomic_off = atomic_off;
    fa_cbm.mt_out_off = mt_out_off;
    fa_cbm.mt_stride  = mt_stride;
    fa_cbm.vt_idx     = vt_idx;
    fa_cbm.valid      = 1;
    fa_cbm.ins_valid  = 1;
    cfg_cb_skip       = mode;
    cb_skip_active    = (mode > 0);
}
void fa_test_cb_skip_mark_dirty(void) { __atomic_store_n(&cb_skip.dirty, 1U, __ATOMIC_RELEASE); }
void fa_test_cb_skip_prepare(void *cbm, uint64_t tick, int mode) { fa_cbm_prepare_core(cbm, tick, mode); }
int  fa_test_cb_skip_classify(const void *p, uint64_t tick) {
    const uint8_t *r = NULL, *g = NULL;
    int rec = 0;
    uint64_t last = 0;
    return cb_skip_classify_item(p, tick, &r, &g, &rec, &last, NULL);
}
uint32_t fa_test_cb_skip_n_always(void) { return cb_skip.n_always; }
uint32_t fa_test_cb_skip_n_woken(void)  { return cb_skip.n_woken; }
uint32_t fa_test_cb_skip_n_run(void)    { return cb_skip.n_run; }
uint32_t fa_test_cb_skip_n_nowire(void) { return cb_skip.n_nowire; }
uint64_t fa_test_cb_skip_rebuilds(void) { return cb_skip.stat_rebuilds; }
uint64_t fa_test_cb_skip_mismatches(void) {
    uint64_t s = 0;
    for (int i = 0; i < 64; i++) s += cb_skip_wstats[i].shadow_mismatch;
    return s;
}
void   **fa_test_cb_skip_run_ptr(void)    { return cb_skip.run_ptr; }
void   **fa_test_cb_skip_always_ptr(void) { return cb_skip.always_items; }
void   **fa_test_cb_skip_woken_ptr(void)  { return cb_skip.woken_items; }
uint8_t *fa_test_cb_skip_flags(void)      { return cb_skip.skip_flags; }
#endif
