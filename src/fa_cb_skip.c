// ============================================================================
// Event-Driven / Dirty-Network ControlBehavior Dispatch (FA_CB_SKIP)
// Groups quiet-eligible ControlBehavior objects (12 classes: Inserter,
// DeciderCombinator, ArithmeticCombinator, AssemblingMachine,
// AgriculturalTower, TransportBelt, Furnace, AsteroidCollector, Lamp,
// MiningDrill, DisplayPanel, LogisticContainer) by connected
// CircuitNetwork*(s) in a CSR wake table. When a network's changed-bitmask
// (+0x28) is zero, all quiet behaviors on that network are skipped entirely.
// Idle combinators have their energy drained in parallel 256-item chunks.
//
// Modes:
//   0 = off
//   1 = relaxed two-segment (always_items + woken_items, zero merge copy)
//   2 = diagnostic + full-object shadow exactness verifier (runs full vanilla)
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
    uint32_t       comb_id; // 0 = non-combinator, cid + 1 = combinator index
} CbSkipDual;

typedef struct {
    double *eptr;
    double  usage;
} CbSkipCombEs;

typedef struct {
    void    *item;
    uint32_t orig_idx;
    uint32_t pad;
} CbSkipCombMeta;

typedef struct {
    const uint8_t *net;
    uint32_t       nid;
    uint32_t       count;
} CbSkipHashSlot;

typedef struct {
    uintptr_t fn_addr;
    uint64_t  count;
    uint64_t  cyc;
} CbSkipDiagCls;

typedef struct __attribute__((aligned(64))) {
    uint64_t      shadow_checked;
    uint64_t      shadow_mismatch;
    uint32_t      first_mm_kind;
    uint32_t      first_mm_off;
    uint32_t      first_mm_mt;
    uint64_t      total_always_cyc;
    uint64_t      total_woken_cyc;
    uint64_t      total_skipped_cyc;
    CbSkipDiagCls cls[FA_CB_SKIP_MAX_DIAG];
    uint32_t      cls_count;
} CbSkipWorkerStats;

typedef struct {
    // Atomic dirty flag written by ABI-preserving invalidation stubs
    uint8_t   dirty __attribute__((aligned(64)));
    int       built;
    int       active_tick; // 0=vanilla, 1=2seg, 2=diag shadow, 3=merged

    // Parallel combinator fast-drain cursor (reset each tick in prepare)
    size_t    comb_drain_idx __attribute__((aligned(64)));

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
    uint8_t        *net_has_comb;
    uint32_t        n_nets;

    void          **csr_items;
    uint32_t       *csr_orig_idx;
    uint32_t       *csr_comb_id;
    uint32_t        n_csr;

    CbSkipCombMeta *comb_meta;
    CbSkipCombEs   *comb_es;
    uint32_t       *comb_woken_gen;
    uint32_t       *comb_settle_a;
    uint32_t       *comb_settle_b;
    uint32_t        n_comb;
    uint32_t        comb_gen;
    uint32_t        n_comb_settle;
    uint32_t        comb_settle_buf;

    uint32_t        n_nowire;

    // Per-tick output arrays (slice into slab)
    void          **woken_items;
    uint32_t       *woken_orig_idx;
    uint32_t        n_woken;

    void          **run_items;
    void          **run_ptr;
    uint32_t        n_run;

    uint8_t        *skip_flags; // mode 2 only (0=always, 1=skipped, 2=woken)
    uint8_t        *skip_kind;  // mode 2 only (0..CB_KIND_COUNT-1)

    // FA_CB_PREP: one bit per behavior, in the order of the game's list
    uint64_t       *always_bits;
    uint64_t       *woken_bits; // all zero between ticks
    uint64_t        stat_prep_ticks;
    uint64_t        stat_prep_fallback;
    uint64_t        stat_prep_mismatch;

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
    uint64_t stat_comb_drained;
    uint64_t stat_comb_settle_wakes;
    uint64_t stat_elig_by_kind[CB_KIND_COUNT];
    uint64_t stat_rej[12];
    uint64_t stat_ins_flg_logi;
    uint64_t stat_ins_flg_hand;
    uint64_t stat_ins_flg_other;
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

static inline int cb_skip_lookup_kind(uintptr_t vt) {
    if (__builtin_expect(vt == fa_cbm.ins_vtable, 1)) return CB_KIND_INS;
    for (int k = 1; k < CB_KIND_COUNT; k++) {
        if (fa_cb_skip.classes[k].valid && vt == fa_cb_skip.classes[k].sec_vtable) {
            return k;
        }
    }
    return -1;
}

static inline int cb_skip_check_goocb_base(const uint8_t *b, uint64_t map_tick,
                                           int *out_has_wire, int *out_circ_active,
                                           int *out_recent_last, uint64_t *out_last,
                                           int *out_rej) {
    if (b[0x11] != 1U) { if (out_rej) *out_rej = 2; return 0; }
    if (b[0x1b8] > 1U || b[0x1f8] != 0U || b[0x29] > 1U || b[0x2a] > 1U) {
        if (out_rej) *out_rej = 3;
        return 0;
    }
    int has_wire = (cb_skip_ld_u64(b + 0x98) != cb_skip_ld_u64(b + 0xa0)) ||
                   (cb_skip_ld_u64(b + 0x120) != cb_skip_ld_u64(b + 0x128));
    int circ_active = (b[0x1b8] == 1U) && has_wire;
    if (circ_active && b[0x1d9] != 0U) {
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
    *out_has_wire = has_wire;
    *out_circ_active = circ_active;
    return 1;
}

static inline int cb_skip_load_goocb_nets(const uint8_t *b, uint64_t map_tick,
                                          int force_last, int has_wire,
                                          const uint8_t **out_rnet,
                                          const uint8_t **out_gnet,
                                          int *out_recent_last, uint64_t *out_last,
                                          int *out_rej) {
    if (force_last || has_wire) {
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

// Returns 1 if quiet-eligible (may be skipped when connected net[0x28]==0).
// Returns 0 if must run every tick (placed in always_items).
static inline int cb_skip_classify_item(const void *p, uint64_t map_tick,
                                        int *out_kind,
                                        const uint8_t **out_rnet,
                                        const uint8_t **out_gnet,
                                        double **out_eptr,
                                        double *out_usage,
                                        int *out_recent_last,
                                        uint64_t *out_last,
                                        int *out_rej) {
    *out_kind = -1;
    *out_rnet = NULL;
    *out_gnet = NULL;
    if (out_eptr) *out_eptr = NULL;
    if (out_usage) *out_usage = 0.0;
    *out_recent_last = 0;
    *out_last = 0;
    if (out_rej) *out_rej = 0;
    if (!p) { if (out_rej) *out_rej = 1; return 0; }

    int kind = cb_skip_lookup_kind(*(const uintptr_t *)p);
    if (kind < 0) { if (out_rej) *out_rej = 1; return 0; }
    *out_kind = kind;

    const int32_t delta = (kind == CB_KIND_INS) ? fa_cbm.ins_delta : fa_cb_skip.classes[kind].delta;
    const uint8_t *b = (const uint8_t *)p + delta;

    if (kind == CB_KIND_INS) {
        if (b[0x11] != 1U) { if (out_rej) *out_rej = 2; return 0; }
        if (b[0x1b8] > 1U || b[0x1f8] != 0U || b[0x20e] != 0U ||
            b[0x29] > 1U || b[0x2a] > 1U) {
            if (out_rej) {
                *out_rej = 3;
                if (b[0x1f8] != 0U) cb_skip.stat_ins_flg_logi++;
                else if (b[0x20e] != 0U) cb_skip.stat_ins_flg_hand++;
                else cb_skip.stat_ins_flg_other++;
            }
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
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    }

    if (kind == CB_KIND_DEC || kind == CB_KIND_ARI) {
        if (!fa_cb_skip.es_valid || b[0x31] > 1U || b[0x32] > 1U) {
            if (out_rej) *out_rej = 3;
            return 0;
        }
        if (b[0x2b8] != 0U || b[0x2d8] != 0U) {
            *out_recent_last = 1;
            *out_last = map_tick + (uint64_t)b[0x2d8];
            if (out_rej) *out_rej = 7;
            return 0;
        }
        uint64_t last = cb_skip_ld_u64(b + 0x168);
        if (map_tick < 2ULL || last >= map_tick - 1ULL) {
            *out_recent_last = 1;
            *out_last = last;
            if (out_rej) *out_rej = 7;
            return 0;
        }
        const uint8_t *ent = cb_skip_ld_ptr(b + 0x8);
        if (!ent) { if (out_rej) *out_rej = 3; return 0; }
        const uint8_t *proto = cb_skip_ld_ptr(ent + 0x48);
        const uint8_t *es    = cb_skip_ld_ptr(ent + 0xb8);
        if (!proto || !es) { if (out_rej) *out_rej = 3; return 0; }
        uintptr_t es_vt = *(const uintptr_t *)es;
        if (es_vt == fa_cb_skip.elec_es_vtable) {
            if (out_eptr) *out_eptr = (double *)(uintptr_t)(es + 0x20);
            if (out_usage) memcpy(out_usage, proto + 0x718, 8);
        } else if (es_vt == fa_cb_skip.void_es_vtable) {
            if (out_eptr) *out_eptr = NULL;
            if (out_usage) *out_usage = 0.0;
        } else {
            if (out_rej) *out_rej = 3;
            return 0;
        }
        const uint8_t *rnet = (b[0x31] == 1U) ? cb_skip_ld_ptr(b + 0xc0) : NULL;
        const uint8_t *gnet = (b[0x32] == 1U) ? cb_skip_ld_ptr(b + 0x148) : NULL;
        if (rnet && gnet && rnet == gnet) gnet = NULL;
        *out_rnet = rnet;
        *out_gnet = gnet;
        return 1;
    }

    if (kind == CB_KIND_DISP) {
        if (b[0x29] > 1U || b[0x2a] > 1U) { if (out_rej) *out_rej = 3; return 0; }
        if (b[0x190] != 0U) { *out_recent_last = 1; *out_last = map_tick; if (out_rej) *out_rej = 7; return 0; }
        return cb_skip_load_goocb_nets(b, map_tick, 1, 1, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    }

    if (kind == CB_KIND_LOGI) {
        if (b[0x29] > 1U || b[0x2a] > 1U) { if (out_rej) *out_rej = 3; return 0; }
        if (b[0x1a2] != 0U) { *out_recent_last = 1; *out_last = map_tick; if (out_rej) *out_rej = 7; return 0; }
        return cb_skip_load_goocb_nets(b, map_tick, 1, 1, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    }

    int has_wire = 0, circ_active = 0;
    if (!cb_skip_check_goocb_base(b, map_tick, &has_wire, &circ_active,
                                  out_recent_last, out_last, out_rej)) {
        return 0;
    }

    switch (kind) {
    case CB_KIND_ASM:
        if (b[0x218] != 0U || b[0x219] == 1U || b[0x21b] == 1U ||
            b[0x21d] == 1U || b[0x21e] == 1U) {
            if (out_rej) *out_rej = 3;
            return 0;
        }
        if (cb_skip_ld_u64(b + 0x148) != cb_skip_ld_u64(b + 0x150) ||
            cb_skip_ld_u64(b + 0x220) != cb_skip_ld_u64(b + 0x228)) {
            if (out_rej) *out_rej = 4;
            return 0;
        }
        if (has_wire && b[0x249] != 0U) {
            *out_recent_last = 1; *out_last = map_tick; if (out_rej) *out_rej = 7; return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    case CB_KIND_AGT:
        if (b[0x20c] == 1U) { if (out_rej) *out_rej = 3; return 0; }
        if (cb_skip_ld_u64(b + 0x148) != cb_skip_ld_u64(b + 0x150) ||
            cb_skip_ld_u64(b + 0x210) != cb_skip_ld_u64(b + 0x218)) {
            if (out_rej) *out_rej = 4;
            return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    case CB_KIND_BELT:
        if (b[0x20c] == 1U) { if (out_rej) *out_rej = 3; return 0; }
        if (b[0x218] != 0U) {
            *out_recent_last = 1; *out_last = map_tick + (uint64_t)b[0x218]; if (out_rej) *out_rej = 7; return 0;
        }
        if (cb_skip_ld_u64(b + 0x148) != cb_skip_ld_u64(b + 0x150) ||
            cb_skip_ld_u64(b + 0x228) != cb_skip_ld_u64(b + 0x230)) {
            if (out_rej) *out_rej = 4;
            return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    case CB_KIND_FUR:
        if (b[0x20c] == 1U || b[0x20e] == 1U || b[0x210] == 1U || b[0x211] == 1U) {
            if (out_rej) *out_rej = 3;
            return 0;
        }
        if (cb_skip_ld_u64(b + 0x148) != cb_skip_ld_u64(b + 0x150) ||
            cb_skip_ld_u64(b + 0x218) != cb_skip_ld_u64(b + 0x220)) {
            if (out_rej) *out_rej = 4;
            return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    case CB_KIND_AC:
        if (b[0x20d] == 1U) { if (out_rej) *out_rej = 3; return 0; }
        if (cb_skip_ld_u64(b + 0x148) != cb_skip_ld_u64(b + 0x150) ||
            cb_skip_ld_u64(b + 0x228) != cb_skip_ld_u64(b + 0x230)) {
            if (out_rej) *out_rej = 4;
            return 0;
        }
        if (has_wire && b[0x20f] != 0U) {
            *out_recent_last = 1; *out_last = map_tick; if (out_rej) *out_rej = 7; return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    case CB_KIND_LAMP:
        if (b[0x20c] != 0U) {
            *out_recent_last = 1; *out_last = map_tick; if (out_rej) *out_rej = 7; return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 1, 1, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    case CB_KIND_DRILL:
        if (b[0x20d] == 1U) { if (out_rej) *out_rej = 3; return 0; }
        if (b[0x228] != 0U) {
            *out_recent_last = 1; *out_last = map_tick + (uint64_t)b[0x228]; if (out_rej) *out_rej = 7; return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    default:
        return 0;
    }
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
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint8_t);          // net_has_comb
    sz = cb_skip_align_up(sz, 64) + count * sizeof(void *);           // csr_items
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // csr_orig_idx
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // csr_comb_id
    sz = cb_skip_align_up(sz, 64) + count * sizeof(CbSkipCombMeta);   // comb_meta
    sz = cb_skip_align_up(sz, 64) + count * sizeof(CbSkipCombEs);     // comb_es
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // comb_woken_gen
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // comb_settle_a
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // comb_settle_b
    sz = cb_skip_align_up(sz, 64) + count * sizeof(void *);           // woken_items
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // woken_orig_idx
    sz = cb_skip_align_up(sz, 64) + count * sizeof(void *);           // run_items
    sz = cb_skip_align_up(sz, 64) + (size_t)ht_cap * sizeof(CbSkipHashSlot);
    if (need_skip_flags) {
        sz = cb_skip_align_up(sz, 64) + count * sizeof(uint8_t);      // skip_flags
        sz = cb_skip_align_up(sz, 64) + count * sizeof(uint8_t);      // skip_kind
    }
    if (cfg_cb_prep) {
        sz = cb_skip_align_up(sz, 64) + ((count + 63U) / 64U) * sizeof(uint64_t); // always_bits
        sz = cb_skip_align_up(sz, 64) + ((count + 63U) / 64U) * sizeof(uint64_t); // woken_bits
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
    off = cb_skip_align_up(off, 64); cb_skip.net_has_comb    = (uint8_t *)(base + off);        off += count * sizeof(uint8_t);
    off = cb_skip_align_up(off, 64); cb_skip.csr_items       = (void **)(base + off);          off += count * sizeof(void *);
    off = cb_skip_align_up(off, 64); cb_skip.csr_orig_idx    = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.csr_comb_id     = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.comb_meta       = (CbSkipCombMeta *)(base + off); off += count * sizeof(CbSkipCombMeta);
    off = cb_skip_align_up(off, 64); cb_skip.comb_es         = (CbSkipCombEs *)(base + off);   off += count * sizeof(CbSkipCombEs);
    off = cb_skip_align_up(off, 64); cb_skip.comb_woken_gen  = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.comb_settle_a   = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.comb_settle_b   = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.woken_items     = (void **)(base + off);          off += count * sizeof(void *);
    off = cb_skip_align_up(off, 64); cb_skip.woken_orig_idx  = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.run_items       = (void **)(base + off);          off += count * sizeof(void *);
    off = cb_skip_align_up(off, 64); cb_skip.ht              = (CbSkipHashSlot *)(base + off); off += (size_t)ht_cap * sizeof(CbSkipHashSlot);
    if (need_skip_flags) {
        off = cb_skip_align_up(off, 64); cb_skip.skip_flags  = (uint8_t *)(base + off);        off += count * sizeof(uint8_t);
        off = cb_skip_align_up(off, 64); cb_skip.skip_kind   = (uint8_t *)(base + off);        off += count * sizeof(uint8_t);
    } else {
        cb_skip.skip_flags = NULL;
        cb_skip.skip_kind  = NULL;
    }
    cb_skip.always_bits = NULL;
    cb_skip.woken_bits  = NULL;
    if (cfg_cb_prep) {
        size_t bytes = ((count + 63U) / 64U) * sizeof(uint64_t);
        off = cb_skip_align_up(off, 64); cb_skip.always_bits = (uint64_t *)(base + off);       off += bytes;
        off = cb_skip_align_up(off, 64); cb_skip.woken_bits  = (uint64_t *)(base + off);
        memset(cb_skip.always_bits, 0, bytes);
        memset(cb_skip.woken_bits, 0, bytes);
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
    if (need_flags) {
        memset(cb_skip.skip_flags, 0, count * sizeof(uint8_t));
        memset(cb_skip.skip_kind, 0, count * sizeof(uint8_t));
    }

    uint32_t n_always = 0U, n_dual = 0U, n_nets = 0U, n_csr = 0U, n_nowire = 0U, n_comb = 0U;
    uint32_t settle_count = 0U;
    uint64_t settle_max_tick = 0ULL;

    memset(cb_skip.stat_rej, 0, sizeof(cb_skip.stat_rej));
    memset(cb_skip.stat_elig_by_kind, 0, sizeof(cb_skip.stat_elig_by_kind));
    cb_skip.stat_ins_flg_logi  = 0ULL;
    cb_skip.stat_ins_flg_hand  = 0ULL;
    cb_skip.stat_ins_flg_other = 0ULL;

    // Pass 1: classify, collect always/dual/comb, count per-network CSR buckets.
    // During rebuild, woken_orig_idx[i] temporarily stores cid_plus1 for pass 2.
    for (size_t i = 0; i < count; i++) {
        void *item = begin[i];
        int kind = -1, recent = 0, rej = 0;
        const uint8_t *rnet = NULL, *gnet = NULL;
        double *eptr = NULL;
        double usage = 0.0;
        uint64_t last = 0ULL;
        int elig = cb_skip_classify_item(item, map_tick, &kind, &rnet, &gnet,
                                         &eptr, &usage, &recent, &last, &rej);
        if (!elig) {
            if (rej >= 0 && rej < 12) cb_skip.stat_rej[rej]++;
            cb_skip.always_items[n_always] = item;
            cb_skip.always_orig_idx[n_always] = (uint32_t)i;
            if (cb_skip.always_bits) cb_skip.always_bits[i >> 6] |= 1ULL << (i & 63U);
            n_always++;
            if (recent) {
                settle_count++;
                if (last > settle_max_tick) settle_max_tick = last;
            }
            cb_skip.woken_orig_idx[i] = 0U;
            continue;
        }
        if (kind >= 0 && kind < CB_KIND_COUNT) cb_skip.stat_elig_by_kind[kind]++;
        uint32_t cid_plus1 = 0U;
        if (kind == CB_KIND_DEC || kind == CB_KIND_ARI) {
            uint32_t cid = n_comb++;
            cb_skip.comb_meta[cid] = (CbSkipCombMeta){ item, (uint32_t)i, 0U };
            cb_skip.comb_es[cid]   = (CbSkipCombEs){ eptr, usage };
            cid_plus1 = cid + 1U;
        }
        cb_skip.woken_orig_idx[i] = cid_plus1;

        if (need_flags) {
            cb_skip.skip_flags[i] = 1U;
            cb_skip.skip_kind[i]  = (uint8_t)kind;
        }
        if (!rnet && !gnet) {
            n_nowire++;
        } else if (rnet && gnet) {
            cb_skip.dual_items[n_dual++] = (CbSkipDual){ item, rnet, gnet, (uint32_t)i, cid_plus1 };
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
        cb_skip.net_has_comb[k] = 0U;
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
            int kind = -1, recent = 0;
            const uint8_t *rnet = NULL, *gnet = NULL;
            uint64_t last = 0ULL;
            if (!cb_skip_classify_item(item, map_tick, &kind, &rnet, &gnet,
                                       NULL, NULL, &recent, &last, NULL)) {
                continue;
            }
            if ((rnet != NULL) == (gnet != NULL)) continue; // skip nowire and dual
            const uint8_t *net = rnet ? rnet : gnet;
            CbSkipHashSlot *s = cb_skip_ht_find(net);
            if (!s) continue;
            uint32_t cid_plus1 = cb_skip.woken_orig_idx[i];
            uint32_t dst = s->count++;
            cb_skip.csr_items[dst]    = item;
            cb_skip.csr_orig_idx[dst] = (uint32_t)i;
            cb_skip.csr_comb_id[dst]  = cid_plus1;
            if (cid_plus1 != 0U) cb_skip.net_has_comb[s->nid] = 1U;
        }
    }

    if (n_comb > 0U) {
        memset(cb_skip.comb_woken_gen, 0, n_comb * sizeof(uint32_t));
    }
    cb_skip.comb_gen        = 1U;
    cb_skip.n_comb_settle   = 0U;
    cb_skip.comb_settle_buf = 0U;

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
    cb_skip.n_comb          = n_comb;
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

static inline void cb_skip_drain_combinators(void) {
    const uint32_t n = cb_skip.n_comb;
    if (n == 0U) return;
    const uint32_t gen = cb_skip.comb_gen;
    const uint32_t *wgen = cb_skip.comb_woken_gen;
    const CbSkipCombEs *es = cb_skip.comb_es;
    for (;;) {
        size_t s = __atomic_fetch_add(&cb_skip.comb_drain_idx, 256U, __ATOMIC_RELAXED);
        if (s >= n) return;
        size_t e = s + 256U;
        if (e > n) e = n;
        for (size_t k = s; k < e; k++) {
            if (k + 16U < e && es[k + 16U].eptr) {
                __builtin_prefetch(es[k + 16U].eptr, 1, 0);
            }
            if (wgen[k] != gen && es[k].eptr) {
                double *ep = es[k].eptr;
                double val = *ep - es[k].usage;
                if (val >= 0.0) *ep = val;
            }
        }
    }
}

// Writes the always and woken items to out in the order of the game's list,
// as the sort and merge below does. Clears woken_bits again. An index which
// occurs twice leaves the result shorter than n_always + n_woken.
static uint32_t cb_skip_merge_bits(void **begin, size_t count, uint32_t n_woken, void **out) {
    const uint32_t *w = cb_skip.woken_orig_idx;
    uint64_t *wb = cb_skip.woken_bits;
    const uint64_t *ab = cb_skip.always_bits;
    void **always = cb_skip.always_items;
    for (uint32_t i = 0; i < n_woken; i++) wb[w[i] >> 6] |= 1ULL << (w[i] & 63U);
    uint32_t n = 0U, ia = 0U;
    size_t words = (count + 63U) / 64U;
    for (size_t k = 0; k < words; k++) {
        uint64_t a = ab[k], m = a | wb[k];
        wb[k] = 0ULL;
        while (m) {
            unsigned b = (unsigned)__builtin_ctzll(m);
            m &= m - 1U;
            uint32_t is_always = (uint32_t)(a >> b) & 1U;
            void **src = is_always ? &always[ia] : &begin[k * 64U + b];
            ia += is_always;
            out[n++] = *src;
        }
    }
    return n;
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

    // Undo previous tick's mode-2 skip_flags unmarks (if not freshly rebuilt)
    if (mode == 2 && !need_rebuild && cb_skip.skip_flags && cb_skip.n_woken > 0U) {
        for (uint32_t i = 0; i < cb_skip.n_woken; i++) {
            cb_skip.skip_flags[cb_skip.woken_orig_idx[i]] = 1U;
        }
    }

    __atomic_store_n(&cb_skip.comb_drain_idx, 0U, __ATOMIC_RELAXED);
    uint32_t gen = ++cb_skip.comb_gen;
    if (gen == 0U) {
        if (cb_skip.n_comb > 0U) memset(cb_skip.comb_woken_gen, 0, cb_skip.n_comb * sizeof(uint32_t));
        gen = cb_skip.comb_gen = 1U;
    }
    uint32_t *settle_prev = cb_skip.comb_settle_buf ? cb_skip.comb_settle_b : cb_skip.comb_settle_a;
    uint32_t *settle_next = cb_skip.comb_settle_buf ? cb_skip.comb_settle_a : cb_skip.comb_settle_b;
    uint32_t n_settle_next = 0U;
    uint32_t woken_comb = 0U;

    uint32_t n_woken = 0U;
    // Step A: Re-wake combinators still settling from the previous tick
    for (uint32_t i = 0; i < cb_skip.n_comb_settle; i++) {
        uint32_t cid = settle_prev[i];
        const uint8_t *b = (const uint8_t *)cb_skip.comb_meta[cid].item - 24;
        if (b[0x2b8] != 0U || b[0x2d8] != 0U ||
            (map_tick >= 2ULL && cb_skip_ld_u64(b + 0x168) >= map_tick - 1ULL)) {
            cb_skip.comb_woken_gen[cid] = gen;
            if (mode == 1) cb_skip.woken_items[n_woken] = cb_skip.comb_meta[cid].item;
            else cb_skip.woken_orig_idx[n_woken] = cb_skip.comb_meta[cid].orig_idx;
            n_woken++;
            woken_comb++;
            settle_next[n_settle_next++] = cid;
            cb_skip.stat_comb_settle_wakes++;
        }
    }

    // Step B: Scan unique CircuitNetwork* changed flags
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
            if (!cb_skip.net_has_comb[k]) {
                if (mode == 1) {
                    memcpy(cb_skip.woken_items + n_woken, cb_skip.csr_items + s, n * sizeof(void *));
                } else {
                    memcpy(cb_skip.woken_orig_idx + n_woken, cb_skip.csr_orig_idx + s, n * sizeof(uint32_t));
                }
                n_woken += n;
            } else {
                for (uint32_t j = s; j < e; j++) {
                    uint32_t cid_p1 = cb_skip.csr_comb_id[j];
                    if (cid_p1 != 0U) {
                        uint32_t cid = cid_p1 - 1U;
                        if (cb_skip.comb_woken_gen[cid] == gen) continue;
                        cb_skip.comb_woken_gen[cid] = gen;
                        settle_next[n_settle_next++] = cid;
                        woken_comb++;
                    }
                    if (mode == 1) cb_skip.woken_items[n_woken] = cb_skip.csr_items[j];
                    else cb_skip.woken_orig_idx[n_woken] = cb_skip.csr_orig_idx[j];
                    n_woken++;
                }
            }
        }
    }

    // Step C: Dual-wire items
    const uint32_t n_dual = cb_skip.n_dual;
    for (uint32_t i = 0; i < n_dual; i++) {
        const CbSkipDual *d = &cb_skip.dual_items[i];
        if ((d->rnet[0x28] | d->gnet[0x28]) != 0U) {
            if (d->comb_id != 0U) {
                uint32_t cid = d->comb_id - 1U;
                if (cb_skip.comb_woken_gen[cid] == gen) continue;
                cb_skip.comb_woken_gen[cid] = gen;
                settle_next[n_settle_next++] = cid;
                woken_comb++;
            }
            if (mode == 1) cb_skip.woken_items[n_woken] = d->item;
            else cb_skip.woken_orig_idx[n_woken] = d->orig_idx;
            n_woken++;
        }
    }

    cb_skip.comb_settle_buf ^= 1U;
    cb_skip.n_comb_settle = n_settle_next;
    cb_skip.n_woken = n_woken;
    cb_skip.stat_ticks++;
    cb_skip.stat_total_items   += count;
    cb_skip.stat_always_items  += cb_skip.n_always;
    cb_skip.stat_woken_items   += n_woken;
    cb_skip.stat_skipped_items += (count - (size_t)cb_skip.n_always - (size_t)n_woken);
    cb_skip.stat_active_nets   += active_nets;
    cb_skip.stat_total_nets    += n_nets;
    cb_skip.stat_nowire_items  += cb_skip.n_nowire;
    if (cb_skip.n_comb >= woken_comb) {
        cb_skip.stat_comb_drained += (cb_skip.n_comb - woken_comb);
    }

    if (mode == 1) {
        cb_skip.active_tick = 1;
    } else if (mode == 2) {
        for (uint32_t i = 0; i < n_woken; i++) {
            cb_skip.skip_flags[cb_skip.woken_orig_idx[i]] = 2U;
        }
        cb_skip.active_tick = 2;
    } else {
        if (n_woken == 0U) {
            cb_skip.run_ptr = cb_skip.always_items;
            cb_skip.n_run   = cb_skip.n_always;
        } else {
            uint32_t ia = 0U, iw = 0U, out = 0U;
            const uint32_t na = cb_skip.n_always;
            uint32_t bits_n = 0U;
            if (cb_skip.woken_bits) {
                // Shadow mode keeps the list of the bitmap in woken_items,
                // which mode 3 does not use otherwise.
                void **dst = cfg_cb_prep == 2 ? cb_skip.woken_items : cb_skip.run_items;
                bits_n = cb_skip_merge_bits(begin, count, n_woken, dst);
                cb_skip.stat_prep_ticks++;
                if (bits_n != na + n_woken) cb_skip.stat_prep_fallback++;
                if (cfg_cb_prep == 1 && bits_n == na + n_woken) {
                    cb_skip.run_ptr = cb_skip.run_items;
                    cb_skip.n_run   = bits_n;
                    cb_skip.active_tick = 3;
                    return;
                }
            }
            cb_skip_sort_u32(cb_skip.woken_orig_idx, n_woken);
            while (ia < na && iw < n_woken) {
                if (cb_skip.always_orig_idx[ia] < cb_skip.woken_orig_idx[iw]) {
                    cb_skip.run_items[out++] = cb_skip.always_items[ia++];
                } else {
                    cb_skip.run_items[out++] = begin[cb_skip.woken_orig_idx[iw++]];
                }
            }
            while (ia < na) cb_skip.run_items[out++] = cb_skip.always_items[ia++];
            while (iw < n_woken) cb_skip.run_items[out++] = begin[cb_skip.woken_orig_idx[iw++]];
            if (cfg_cb_prep == 2 && cb_skip.woken_bits &&
                (bits_n != out || memcmp(cb_skip.woken_items, cb_skip.run_items, out * sizeof(void *)) != 0)) {
                cb_skip.stat_prep_mismatch++;
            }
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
    uint32_t mm_kind = 0, mm_off = 0, mm_mt = 0;
    for (int i = 0; i < 64; i++) {
        sc  += cb_skip_wstats[i].shadow_checked;
        smm += cb_skip_wstats[i].shadow_mismatch;
        if (cb_skip_wstats[i].shadow_mismatch && !mm_off && !mm_mt && !mm_kind) {
            mm_kind = cb_skip_wstats[i].first_mm_kind;
            mm_off  = cb_skip_wstats[i].first_mm_off;
            mm_mt   = cb_skip_wstats[i].first_mm_mt;
        }
    }
    uint32_t cls_ok = 0;
    for (int k = 0; k < CB_KIND_COUNT; k++) {
        if (fa_cb_skip.classes[k].valid) cls_ok++;
    }
    double ticks = cb_skip.stat_ticks ? (double)cb_skip.stat_ticks : 1.0;
    double tot_pct = cb_skip.stat_total_items ? 100.0 / (double)cb_skip.stat_total_items : 0.0;
    int off = snprintf(buf, cap,
        "[FA CB SKIP] ticks=%lu rebuilds=%lu cls=%u/%u es=%u inv=%u/%u nets/t=%.1f act_nets/t=%.2f | "
        "always/t=%.1f woken/t=%.1f nowire/t=%.1f skip=%.1f%% | shadow=%lu mm=%lu(k=%u,off=0x%x,mt=%u) | "
        "rej=[vt=%lu,inact=%lu,flg=%lu,out=%lu,nc=%lu,st=%lu,last=%lu] ins_flg=[logi=%lu,hand=%lu,oth=%lu]\n",
        (unsigned long)cb_skip.stat_ticks,
        (unsigned long)cb_skip.stat_rebuilds,
        cls_ok, (unsigned)CB_KIND_COUNT, (unsigned)fa_cb_skip.es_valid,
        fa_cb_skip.inval_installed, fa_cb_skip.inval_count,
        (double)cb_skip.stat_total_nets / ticks,
        (double)cb_skip.stat_active_nets / ticks,
        (double)cb_skip.stat_always_items / ticks,
        (double)cb_skip.stat_woken_items / ticks,
        (double)cb_skip.stat_nowire_items / ticks,
        (double)cb_skip.stat_skipped_items * tot_pct,
        (unsigned long)sc, (unsigned long)smm, mm_kind, mm_off, mm_mt,
        (unsigned long)cb_skip.stat_rej[1], (unsigned long)cb_skip.stat_rej[2],
        (unsigned long)cb_skip.stat_rej[3], (unsigned long)cb_skip.stat_rej[4],
        (unsigned long)cb_skip.stat_rej[5], (unsigned long)cb_skip.stat_rej[6],
        (unsigned long)cb_skip.stat_rej[7],
        (unsigned long)cb_skip.stat_ins_flg_logi,
        (unsigned long)cb_skip.stat_ins_flg_hand,
        (unsigned long)cb_skip.stat_ins_flg_other);
    if (off > 0 && (size_t)off < cap) {
        int n = snprintf(buf + off, cap - (size_t)off,
            "[FA CB SKIP ELIG] ins=%lu dec=%lu ari=%lu asm=%lu agt=%lu belt=%lu fur=%lu ac=%lu lamp=%lu drill=%lu disp=%lu logi=%lu | comb_drain/t=%.1f comb_settle/t=%.2f\n",
            (unsigned long)cb_skip.stat_elig_by_kind[CB_KIND_INS],
            (unsigned long)cb_skip.stat_elig_by_kind[CB_KIND_DEC],
            (unsigned long)cb_skip.stat_elig_by_kind[CB_KIND_ARI],
            (unsigned long)cb_skip.stat_elig_by_kind[CB_KIND_ASM],
            (unsigned long)cb_skip.stat_elig_by_kind[CB_KIND_AGT],
            (unsigned long)cb_skip.stat_elig_by_kind[CB_KIND_BELT],
            (unsigned long)cb_skip.stat_elig_by_kind[CB_KIND_FUR],
            (unsigned long)cb_skip.stat_elig_by_kind[CB_KIND_AC],
            (unsigned long)cb_skip.stat_elig_by_kind[CB_KIND_LAMP],
            (unsigned long)cb_skip.stat_elig_by_kind[CB_KIND_DRILL],
            (unsigned long)cb_skip.stat_elig_by_kind[CB_KIND_DISP],
            (unsigned long)cb_skip.stat_elig_by_kind[CB_KIND_LOGI],
            (double)cb_skip.stat_comb_drained / ticks,
            (double)cb_skip.stat_comb_settle_wakes / ticks);
        if (n > 0) off += n;
    }
    if (cfg_cb_prep && off > 0 && (size_t)off < cap) {
        int n = snprintf(buf + off, cap - (size_t)off, "[FA CB PREP] mode=%d ticks=%lu fallback=%lu mismatch=%lu\n",
            cfg_cb_prep, (unsigned long)cb_skip.stat_prep_ticks,
            (unsigned long)cb_skip.stat_prep_fallback, (unsigned long)cb_skip.stat_prep_mismatch);
        if (n > 0) off += n;
    }
    if (cfg_cb_skip == 2 && off > 0 && (size_t)off < cap) {
        uint64_t always_cyc = 0, woken_cyc = 0, skipped_cyc = 0;
        CbSkipDiagCls merged[FA_CB_SKIP_MAX_DIAG];
        uint32_t mcnt = 0;
        for (int i = 0; i < 64; i++) {
            always_cyc  += cb_skip_wstats[i].total_always_cyc;
            woken_cyc   += cb_skip_wstats[i].total_woken_cyc;
            skipped_cyc += cb_skip_wstats[i].total_skipped_cyc;
            for (uint32_t j = 0; j < cb_skip_wstats[i].cls_count; j++) {
                const CbSkipDiagCls *c = &cb_skip_wstats[i].cls[j];
                uint32_t k = 0;
                for (; k < mcnt; k++) {
                    if (merged[k].fn_addr == c->fn_addr) {
                        merged[k].count += c->count;
                        merged[k].cyc   += c->cyc;
                        break;
                    }
                }
                if (k == mcnt && mcnt < FA_CB_SKIP_MAX_DIAG) {
                    merged[mcnt++] = *c;
                }
            }
        }
        uint64_t tot_cyc = always_cyc + woken_cyc + skipped_cyc;
        double inv_tot_cyc = tot_cyc ? 100.0 / (double)tot_cyc : 0.0;
        double inv_alw_cyc = always_cyc ? 100.0 / (double)always_cyc : 0.0;
        int n = snprintf(buf + off, cap - (size_t)off,
            "[FA CB SKIP CYC] always=%.1f%% woken=%.1f%% skipped=%.1f%%\n",
            (double)always_cyc * inv_tot_cyc,
            (double)woken_cyc * inv_tot_cyc,
            (double)skipped_cyc * inv_tot_cyc);
        if (n > 0) off += n;
        for (uint32_t i = 1; i < mcnt; i++) {
            CbSkipDiagCls key = merged[i];
            uint32_t j = i;
            while (j > 0 && merged[j - 1].cyc < key.cyc) {
                merged[j] = merged[j - 1];
                j--;
            }
            merged[j] = key;
        }
        uint32_t show = mcnt < 16U ? mcnt : 16U;
        if (show > 0 && (size_t)off < cap) {
            n = snprintf(buf + off, cap - (size_t)off, "[FA CB SKIP ALWAYS]");
            if (n > 0) off += n;
            for (uint32_t i = 0; i < show && (size_t)off < cap; i++) {
                const char *cname = NULL;
                for (uint32_t s = 0; s < fa_cb_skip.diag_sym_count; s++) {
                    if (fa_cb_skip.diag_syms[s].fn_addr == merged[i].fn_addr) {
                        cname = fa_cb_skip.diag_syms[s].name;
                        break;
                    }
                }
                double c_per_t = (double)merged[i].count / ticks;
                double pct_alw = (double)merged[i].cyc * inv_alw_cyc;
                double cyc_it  = merged[i].count ? (double)merged[i].cyc / (double)merged[i].count : 0.0;
                if (cname) {
                    n = snprintf(buf + off, cap - (size_t)off, " %s:%.1f/t(%.1f%%,%.0fc)",
                                 cname, c_per_t, pct_alw, cyc_it);
                } else {
                    n = snprintf(buf + off, cap - (size_t)off, " 0x%lx:%.1f/t(%.1f%%,%.0fc)",
                                 (unsigned long)(merged[i].fn_addr - exe_load_bias), c_per_t, pct_alw, cyc_it);
                }
                if (n > 0) off += n;
            }
            if ((size_t)off + 1U < cap) {
                buf[off++] = '\n';
                buf[off] = '\0';
            }
        }
    }
}

// Every setter has to be hooked. Without one of them edits could go unnoticed,
// so skipping stays off and a message says so.
static void install_cb_skip_detours(void) {
    if (!cfg_target_proc || cfg_cb_skip <= 0) return;
    const uint32_t n = fa_cb_skip.inval_count;
    const size_t size = ((size_t)n * FA_MARK_SLOT + 4095U) & ~(size_t)4095U;
    uint8_t *page = NULL;
    uintptr_t at = 0;
    if (!cb_detour_active || !fa_cb_skip.valid || n == 0U) goto off;

    page = (uint8_t *)fa_mmap_near(fa_cb_skip.inval_addrs[0], size);
    if (!page) { fa_cb_skip.fail_step = 20; goto off; }
    for (uint32_t i = 0; i < n; i++) {
        if (!fa_build_mark_stub(page + (size_t)i * FA_MARK_SLOT, fa_cb_skip.inval_addrs[i],
                                fa_cb_skip.inval_lens[i], &cb_skip.dirty)) {
            fa_cb_skip.fail_step = 1000 + (int)i;
            at = fa_cb_skip.inval_addrs[i] - exe_load_bias;
            goto off;
        }
    }
    if (mprotect(page, size, PROT_READ | PROT_EXEC) != 0) { fa_cb_skip.fail_step = 21; goto off; }
    __builtin___clear_cache((char *)page, (char *)(page + size));
    orig_cbm_prepare = (cb_prepare_fn)fa_build_trampoline(fa_cb_skip.prepare_addr, fa_cb_skip.prepare_len);
    if (!orig_cbm_prepare) { fa_cb_skip.fail_step = 22; goto off; }

    // From here on the page stays: a patched setter only sets a flag which nobody reads
    for (uint32_t i = 0; i < n; i++) {
        if (!fa_patch_entry_jmp5(fa_cb_skip.inval_addrs[i], page + (size_t)i * FA_MARK_SLOT)) {
            fa_cb_skip.fail_step = 2000 + (int)i;
            at = fa_cb_skip.inval_addrs[i] - exe_load_bias;
            page = NULL;
            goto off;
        }
        fa_cb_skip.inval_installed++;
    }
    page = NULL;
    if (fa_patch_entry_jmp(fa_cb_skip.prepare_addr, (void *)fa_cbm_prepare_wrap)) {
        cb_skip_active = 1;
        return;
    }
    fa_cb_skip.fail_step = 23;
off:
    if (page) munmap(page, size);
    char msg[128];
    int len = snprintf(msg, sizeof(msg), "[FA WARNING] FA_CB_SKIP is off: this game build is not supported (step %d, at 0x%lx)\n",
                       fa_cb_skip.fail_step, (unsigned long)at);
    if (len > 0) fa_write_stderr(msg, (size_t)len);
}

#ifdef FA_TESTING
int fa_test_cb_skip_is_setter(const char *name) { return fa_cb_skip_is_setter(name); }
// Hooks a function like install_cb_skip_detours does, returns 0 if it was left alone
int fa_test_mark_hook(void *fn, size_t len, const uint8_t *flag) {
    uint8_t *slot = (uint8_t *)fa_mmap_near((uintptr_t)fn, 4096);
    if (!slot) return 0;
    if (!fa_build_mark_stub(slot, (uintptr_t)fn, len, flag) ||
        mprotect(slot, 4096, PROT_READ | PROT_EXEC) != 0) {
        munmap(slot, 4096);
        return 0;
    }
    return fa_patch_entry_jmp5((uintptr_t)fn, slot);
}
void fa_test_cb_skip_setup(uintptr_t ins_vtable, int32_t ins_delta,
                           uint32_t begin_off, uint32_t end_off,
                           uint32_t tick_off, uint32_t atomic_off,
                           uint32_t mt_out_off, uint32_t mt_stride,
                           uint32_t vt_idx, int mode) {
    memset(&cb_skip, 0, sizeof(cb_skip));
    memset(cb_skip_wstats, 0, sizeof(cb_skip_wstats));
    memset(fa_cb_skip.classes, 0, sizeof(fa_cb_skip.classes));
    fa_cb_skip.elec_es_vtable = 0;
    fa_cb_skip.void_es_vtable = 0;
    fa_cb_skip.es_valid       = 0;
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
    fa_cb_skip.classes[CB_KIND_INS].sec_vtable = ins_vtable;
    fa_cb_skip.classes[CB_KIND_INS].delta      = ins_delta;
    fa_cb_skip.classes[CB_KIND_INS].obj_size   = 568U;
    fa_cb_skip.classes[CB_KIND_INS].valid      = 1;
    cfg_cb_skip       = mode;
    cb_skip_active    = (mode > 0);
}
void fa_test_cb_skip_register_class(uint8_t kind, uintptr_t vt, int32_t delta, uint16_t obj_size) {
    if (kind >= CB_KIND_COUNT) return;
    fa_cb_skip.classes[kind].sec_vtable = vt;
    fa_cb_skip.classes[kind].delta      = delta;
    fa_cb_skip.classes[kind].obj_size   = obj_size;
    fa_cb_skip.classes[kind].valid      = 1;
}
void fa_test_cb_skip_set_es(uintptr_t elec_vt, uintptr_t void_vt) {
    fa_cb_skip.elec_es_vtable = elec_vt;
    fa_cb_skip.void_es_vtable = void_vt;
    fa_cb_skip.es_valid       = 1;
}
void fa_test_cb_skip_drain(void) { cb_skip_drain_combinators(); }
void fa_test_cb_skip_mark_dirty(void) { __atomic_store_n(&cb_skip.dirty, 1U, __ATOMIC_RELEASE); }
void fa_test_cb_skip_prepare(void *cbm, uint64_t tick, int mode) { fa_cbm_prepare_core(cbm, tick, mode); }
int  fa_test_cb_skip_classify(const void *p, uint64_t tick) {
    int kind = -1, rec = 0;
    const uint8_t *r = NULL, *g = NULL;
    uint64_t last = 0;
    return cb_skip_classify_item(p, tick, &kind, &r, &g, NULL, NULL, &rec, &last, NULL);
}
uint32_t fa_test_cb_skip_n_always(void) { return cb_skip.n_always; }
uint32_t fa_test_cb_skip_n_woken(void)  { return cb_skip.n_woken; }
uint32_t fa_test_cb_skip_n_run(void)    { return cb_skip.n_run; }
uint32_t fa_test_cb_skip_n_nowire(void) { return cb_skip.n_nowire; }
void     fa_test_cb_prep(int mode)        { cfg_cb_prep = mode; cb_skip.slab_cap = 0; cb_skip.slab = NULL; cb_skip.built = 0; }
uint64_t fa_test_cb_prep_ticks(void)      { return cb_skip.stat_prep_ticks; }
uint64_t fa_test_cb_prep_bad(void)        { return cb_skip.stat_prep_fallback + cb_skip.stat_prep_mismatch; }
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
