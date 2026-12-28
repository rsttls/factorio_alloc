// ============================================================================
// Dynamic Lazy-Scout Prefetch Table + FA_EOL_OPT Hook (FA_EOL_DYN)
// Modes:
//   0 = off
//   1 = telemetry/diagnostic only (runs standard d2 hints + T+1/T+10/T+128 survival)
//   2 = vertical 2-hop targets on Inserter
//   3 = horizontal chain n4..n6 on Inserter
//   4 = hybrid vertical (pickup, drop) + horizontal (n4) on Inserter
//   5 = multi-entity vertical (Inserter + AssemblingMachine + Furnace + AsteroidCollector)
// ============================================================================

#define EOL_DYN_SET_BITS_BASE   17U   // 131,072 sets * 2 ways * 16 B = 4.0 MiB / buffer
#define EOL_DYN_SET_BITS_MULTI  18U   // 262,144 sets * 2 ways * 16 B = 8.0 MiB / buffer
#define EOL_DYN_MAX_LISTS       64U
#define EOL_DYN_MAX_STEPS       500000U
#define EOL_DYN_INIT_TICK       4U
#define EOL_DYN_DIAG_SNAP_TICK  50U
#define EOL_DYN_DIAG_T1         51U
#define EOL_DYN_DIAG_T10        60U
#define EOL_DYN_DIAG_T128       178U
#define EOL_DYN_DIAG_BITS       18U   // 262,144 slots
#define EOL_DYN_DIAG_MASK       ((1U << EOL_DYN_DIAG_BITS) - 1U)

enum {
    DYN_KIND_INSERTER  = 0,
    DYN_KIND_ASSEMBLER = 1,
    DYN_KIND_FURNACE   = 2,
    DYN_KIND_ACOLL     = 3
};

typedef struct {
    uint32_t tag;    // (uint32_t)(((uintptr_t)ent - pbase) >> 6), non-zero
    uint32_t pf[3];  // 3 packed 32-bit cache-line pool offsets ((target - pbase) >> 6), 0 = unused
} EolDynEntry;
_Static_assert(sizeof(EolDynEntry) == 16, "EolDynEntry must remain 16 bytes");

typedef struct {
    uint32_t tag;
    uint32_t n[4];   // next1..next4 entity cache-line offsets
    uint32_t v[3];   // vertical target cache-line offsets
} EolDynDiagSlot;

typedef struct {
    uintptr_t sent;
    uint8_t   kind;
} EolDynList;

static EolDynEntry *eol_dyn_buf[2];
static EolDynEntry *eol_dyn_active_tab;
static uint32_t     eol_dyn_set_bits;
static uint32_t     eol_dyn_set_mask;
static uint8_t      eol_dyn_back_idx;
static size_t       eol_dyn_table_bytes;

static EolDynList   eol_dyn_lists[EOL_DYN_MAX_LISTS];
static uint32_t     eol_dyn_num_lists;
static uint64_t     eol_dyn_tick;
static uint64_t     eol_dyn_next_build_tick = EOL_DYN_INIT_TICK;

static pthread_t    eol_dyn_thread;
static int          eol_dyn_init_lock;
static int          eol_dyn_started;
static int          eol_dyn_shutting_down;
static int          eol_dyn_pinned_cpu = -1;
static int          eol_dyn_busy;
static int          eol_dyn_futex_word;
static uint64_t     eol_dyn_req_epoch;

// Scout / build telemetry
static uint64_t dyn_stat_rebuilds;
static uint64_t dyn_stat_rebuild_ns_sum;
static uint64_t dyn_stat_rebuild_ns_max;
static uint64_t dyn_stat_entries;
static uint64_t dyn_stat_collisions;
static uint64_t dyn_stat_lookups;
static uint64_t dyn_stat_hits;
static uint64_t dyn_stat_pf_emitted;

// Target class breakdown (counts target slots inspected during rebuilds)
static uint64_t dyn_stat_tgt_belt;
static uint64_t dyn_stat_tgt_cont;
static uint64_t dyn_stat_tgt_craft;
static uint64_t dyn_stat_tgt_gen_inv;
static uint64_t dyn_stat_tgt_other;
static uint64_t dyn_stat_tgt_null;

// Mode-1 survival diagnostic state (main thread only)
static EolDynDiagSlot *eol_dyn_diag_snap;
static uint64_t dyn_diag_snap_count;
static uint64_t dyn_diag_seen[3];     // T+1, T+10, T+128
static uint64_t dyn_diag_h_n1[3];
static uint64_t dyn_diag_h_any4[3];
static uint64_t dyn_diag_h_tot4[3];
static uint64_t dyn_diag_v_match[3];
static uint64_t dyn_diag_v_tot[3];

static inline uint32_t eol_dyn_hash(uint32_t cl, uint32_t set_bits, uint32_t set_mask) {
    return (cl * 0x9E3779B1U) >> (32U - set_bits) & set_mask;
}

static inline uint32_t eol_dyn_pack_cl(const void *p, uintptr_t pbase, size_t hw_bytes) {
    uintptr_t addr = (uintptr_t)p;
    if (addr < pbase || addr - pbase >= hw_bytes) return 0U;
    uint64_t cl = (uint64_t)(addr - pbase) >> 6;
    if (cl == 0ULL || cl > 0xFFFFFFFFULL) return 0U;
    return (uint32_t)cl;
}

static inline void eol_dyn_insert_entry(EolDynEntry *tab, uint32_t set_bits, uint32_t set_mask,
                                        uint32_t tag, const uint32_t pf[3], uint64_t *out_coll) {
    if (!tag) return;
    uint32_t set = eol_dyn_hash(tag, set_bits, set_mask);
    EolDynEntry *w0 = &tab[set * 2U];
    EolDynEntry *w1 = w0 + 1;
    if (w0->tag == 0U || w0->tag == tag) {
        w0->tag = tag;
        w0->pf[0] = pf[0]; w0->pf[1] = pf[1]; w0->pf[2] = pf[2];
    } else if (w1->tag == 0U || w1->tag == tag) {
        w1->tag = tag;
        w1->pf[0] = pf[0]; w1->pf[1] = pf[1]; w1->pf[2] = pf[2];
    } else {
        if (out_coll) (*out_coll)++;
        w1->tag = tag;
        w1->pf[0] = pf[0]; w1->pf[1] = pf[1]; w1->pf[2] = pf[2];
    }
}

static inline const EolDynEntry *eol_dyn_lookup(const EolDynEntry *tab, uint32_t set_bits,
                                                uint32_t set_mask, uint32_t tag) {
    if (!tab || !tag) return NULL;
    uint32_t set = eol_dyn_hash(tag, set_bits, set_mask);
    const EolDynEntry *w0 = &tab[set * 2U];
    if (w0->tag == tag) return w0;
    const EolDynEntry *w1 = w0 + 1;
    if (w1->tag == tag) return w1;
    return NULL;
}

static inline void eol_dyn_add_unique(uint32_t out[3], int *nout, uint32_t cl) {
    if (!cl || *nout >= 3) return;
    for (int i = 0; i < *nout; i++) {
        if (out[i] == cl) return;
    }
    out[(*nout)++] = cl;
}

static void eol_dyn_maybe_discover_belt_tl(const uint8_t *belt, uintptr_t pbase, size_t hw_bytes) {
    if (fa_dyn.belt_tl_discovered || !fa_dyn.vt_tline || !fa_dyn.belt_left_off) return;
    const uint8_t *lc = belt + fa_dyn.belt_left_off;
    for (uint32_t off = 0; off <= 0x28U; off += 8U) {
        if (!fa_safe_mem(lc + off, 8ULL, pbase, hw_bytes)) continue;
        const void *tl = *(const void *const *)(lc + off);
        if (!tl || !fa_safe_mem(tl, 8ULL, pbase, hw_bytes)) continue;
        if (*(const uintptr_t *)tl == fa_dyn.vt_tline) {
            fa_dyn.belt_tl_off = off;
            __atomic_store_n(&fa_dyn.belt_tl_discovered, 1U, __ATOMIC_RELEASE);
            return;
        }
    }
}

static void eol_dyn_resolve_target(const uint8_t *tgt, int is_drop, uintptr_t pbase, size_t hw_bytes,
                                   uint32_t out[3], int *nout, int record_stats) {
    if (!tgt) {
        if (record_stats) dyn_stat_tgt_null++;
        return;
    }
    if (!fa_safe_mem(tgt, 64ULL, pbase, hw_bytes)) {
        if (record_stats) dyn_stat_tgt_other++;
        return;
    }
    uintptr_t vt = *(const uintptr_t *)tgt;

    // 1. Belt (TransportBelt, UndergroundBelt, Splitter)
    if (fa_dyn.valid && fa_dyn.vt_tline &&
        (vt == fa_dyn.vt_tbelt || vt == fa_dyn.vt_ubelt || vt == fa_dyn.vt_splitter)) {
        if (record_stats) dyn_stat_tgt_belt++;
        if (!__atomic_load_n(&fa_dyn.belt_tl_discovered, __ATOMIC_ACQUIRE)) {
            eol_dyn_maybe_discover_belt_tl(tgt, pbase, hw_bytes);
        }
        if (__atomic_load_n(&fa_dyn.belt_tl_discovered, __ATOMIC_ACQUIRE)) {
            uint32_t tloff = fa_dyn.belt_tl_off;
            uint32_t loffs[2] = { fa_dyn.belt_left_off, fa_dyn.belt_right_off };
            for (int side = 0; side < 2 && *nout < 3; side++) {
                if (!fa_safe_mem(tgt + loffs[side] + tloff, 8ULL, pbase, hw_bytes)) continue;
                const uint8_t *tl = *(const uint8_t *const *)(tgt + loffs[side] + tloff);
                if (!tl || !fa_safe_mem(tl, 0x60ULL, pbase, hw_bytes)) continue;
                if (*(const uintptr_t *)tl != fa_dyn.vt_tline) continue;
                eol_dyn_add_unique(out, nout, eol_dyn_pack_cl(tl + 0x40, pbase, hw_bytes));
            }
        }
        return;
    }

    // 2. Container (ContainerEntity, LogisticContainer)
    if (fa_dyn.valid &&
        (vt == fa_dyn.vt_container || vt == fa_dyn.vt_logi_container)) {
        if (record_stats) dyn_stat_tgt_cont++;
        if (fa_safe_mem(tgt + fa_dyn.cont_inv_off, 8ULL, pbase, hw_bytes)) {
            const uint8_t *inv = *(const uint8_t *const *)(tgt + fa_dyn.cont_inv_off);
            if (inv && fa_safe_mem(inv, 16ULL, pbase, hw_bytes) && fa_is_inv_vptr(*(const uintptr_t *)inv)) {
                const void *data = *(const void *const *)(inv + 8);
                if (data) eol_dyn_add_unique(out, nout, eol_dyn_pack_cl(data, pbase, hw_bytes));
                eol_dyn_add_unique(out, nout, eol_dyn_pack_cl(inv, pbase, hw_bytes));
            }
        }
        return;
    }

    // 3. CraftingMachine (AssemblingMachine, Furnace, RocketSilo)
    if (fa_dyn.valid &&
        (vt == fa_dyn.vt_asm || vt == fa_dyn.vt_fur || (fa_dyn.vt_silo && vt == fa_dyn.vt_silo))) {
        if (record_stats) dyn_stat_tgt_craft++;
        uint32_t ioff = is_drop ? fa_dyn.craft_src_inv_off : fa_dyn.craft_res_inv_off;
        if (fa_safe_mem(tgt + ioff, 16ULL, pbase, hw_bytes)) {
            const uint8_t *inv = tgt + ioff;
            if (fa_is_inv_vptr(*(const uintptr_t *)inv)) {
                const void *data = *(const void *const *)(inv + 8);
                if (data) eol_dyn_add_unique(out, nout, eol_dyn_pack_cl(data, pbase, hw_bytes));
                eol_dyn_add_unique(out, nout, eol_dyn_pack_cl(inv, pbase, hw_bytes));
            }
        }
        return;
    }

    // 4. Generic live-slab fallback (CargoWagon, SpacePlatformHub, Lab, etc.)
    if (fa_inv.valid && fa_inv.nvtable > 0U) {
        uint16_t aid = 0; uint8_t *base = NULL; uint32_t ssz = 0, inn = 0;
        if (fa_resolve_live_slot_info(tgt, pbase, hw_bytes, 0U, &aid, &base, &ssz, &inn) && inn == 0U) {
            uint32_t lim = (ssz > 0x2c0U) ? 0x2c0U : (ssz & ~7U);
            for (uint32_t off = 0x40U; off + 16U <= lim; off += 8U) {
                if (!fa_safe_mem(tgt + off, 16ULL, pbase, hw_bytes)) break;
                if (fa_is_inv_vptr(*(const uintptr_t *)(tgt + off))) {
                    if (record_stats) dyn_stat_tgt_gen_inv++;
                    const void *data = *(const void *const *)(tgt + off + 8U);
                    if (data) eol_dyn_add_unique(out, nout, eol_dyn_pack_cl(data, pbase, hw_bytes));
                    eol_dyn_add_unique(out, nout, eol_dyn_pack_cl(tgt + off, pbase, hw_bytes));
                    return;
                }
            }
        }
    }
    if (record_stats) dyn_stat_tgt_other++;
}

static void eol_dyn_resolve_inserter_vert(const uint8_t *e, uintptr_t pbase, size_t hw_bytes,
                                          uint32_t pf[3], int record_stats) {
    pf[0] = pf[1] = pf[2] = 0U;
    if (!fa_safe_mem(e, 0x200ULL, pbase, hw_bytes)) return;
    int nout = 0;
    const uint8_t *pickup = *(const uint8_t *const *)(e + 0x198);
    const uint8_t *drop   = *(const uint8_t *const *)(e + 0x1d0);
    eol_dyn_resolve_target(pickup, 0, pbase, hw_bytes, pf, &nout, record_stats);
    eol_dyn_resolve_target(drop,   1, pbase, hw_bytes, pf, &nout, record_stats);
}

static void eol_dyn_resolve_craft_vert(const uint8_t *e, uintptr_t pbase, size_t hw_bytes,
                                       uint32_t pf[3]) {
    pf[0] = pf[1] = pf[2] = 0U;
    if (!fa_dyn.valid || !fa_safe_mem(e, 0x300ULL, pbase, hw_bytes)) return;
    int nout = 0;
    uint32_t ioffs[2] = { fa_dyn.craft_mod_inv_off, fa_dyn.craft_trash_inv_off };
    for (int k = 0; k < 2 && nout < 3; k++) {
        const uint8_t *inv = e + ioffs[k];
        if (fa_is_inv_vptr(*(const uintptr_t *)inv)) {
            const void *data = *(const void *const *)(inv + 8);
            if (data) eol_dyn_add_unique(pf, &nout, eol_dyn_pack_cl(data, pbase, hw_bytes));
        }
    }
    const uint8_t *drop = *(const uint8_t *const *)(e + 0x280);
    if (drop && nout < 3 && fa_safe_mem(drop, 64ULL, pbase, hw_bytes)) {
        eol_dyn_add_unique(pf, &nout, eol_dyn_pack_cl(drop, pbase, hw_bytes));
    }
}

static void eol_dyn_resolve_acoll_vert(const uint8_t *e, uintptr_t pbase, size_t hw_bytes,
                                       uint32_t pf[3]) {
    pf[0] = pf[1] = pf[2] = 0U;
    if (!fa_safe_mem(e, 0x1b0ULL, pbase, hw_bytes)) return;
    int nout = 0;
    // resultInventory.data at offset 216+8 = 0xe0 (check via vptr if available)
    if (fa_inv.valid && fa_is_inv_vptr(*(const uintptr_t *)(e + 0xd8))) {
        const void *data = *(const void *const *)(e + 0xe0);
        if (data) eol_dyn_add_unique(pf, &nout, eol_dyn_pack_cl(data, pbase, hw_bytes));
    }
    const void *arms_beg = *(const void *const *)(e + 0x128);
    if (arms_beg) eol_dyn_add_unique(pf, &nout, eol_dyn_pack_cl(arms_beg, pbase, hw_bytes));
    const void *pros_beg = *(const void *const *)(e + 0x168);
    if (pros_beg) eol_dyn_add_unique(pf, &nout, eol_dyn_pack_cl(pros_beg, pbase, hw_bytes));
}

static void eol_dyn_rebuild_once(void) {
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    int mode = cfg_eol_dyn;
    uint32_t sb = eol_dyn_set_bits;
    uint32_t sm = eol_dyn_set_mask;
    EolDynEntry *tab = eol_dyn_buf[eol_dyn_back_idx];
    if (!tab) return;
    memset(tab, 0, eol_dyn_table_bytes);

    uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    if (hw_bytes > psz) hw_bytes = psz;

    uint32_t nlists = __atomic_load_n(&eol_dyn_num_lists, __ATOMIC_ACQUIRE);
    uint64_t entries = 0, colls = 0;

    for (uint32_t i = 0; i < nlists; i++) {
        if (__atomic_load_n(&eol_dyn_shutting_down, __ATOMIC_ACQUIRE)) return;
        uintptr_t sent = eol_dyn_lists[i].sent;
        uint8_t kind = eol_dyn_lists[i].kind;
        if (!sent || !fa_safe_mem((const void *)sent, 8ULL, pbase, hw_bytes)) continue;

        void *cur = *(void *const *)sent;
        if (mode == 3 || mode == 4) {
            // Sliding window for horizontal chains (n4..n6 node->next lines)
            uint32_t win_tag[8];
            uint32_t win_node_cl[8];
            uint32_t win_pf[8][3];
            uint32_t win_len = 0, win_head = 0;
            uint32_t steps = 0;
            while (cur && (uintptr_t)cur != sent && steps < EOL_DYN_MAX_STEPS) {
                if (!fa_safe_mem(cur, 8ULL, pbase, hw_bytes)) break;
                const uint8_t *e = (const uint8_t *)cur - 0xb8;
                uint32_t cl = eol_dyn_pack_cl(e, pbase, hw_bytes);
                uint32_t ncl = eol_dyn_pack_cl(cur, pbase, hw_bytes);
                uint32_t pf[3] = { 0U, 0U, 0U };
                if (kind == DYN_KIND_INSERTER && mode == 4) {
                    eol_dyn_resolve_inserter_vert(e, pbase, hw_bytes, pf, 0);
                }
                if (win_len == 7U) {
                    uint32_t oidx = win_head;
                    uint32_t opf[3];
                    if (mode == 3) {
                        opf[0] = win_node_cl[(oidx + 4U) & 7U];
                        opf[1] = win_node_cl[(oidx + 5U) & 7U];
                        opf[2] = win_node_cl[(oidx + 6U) & 7U];
                    } else {
                        opf[0] = win_pf[oidx][0];
                        opf[1] = win_pf[oidx][1];
                        opf[2] = win_node_cl[(oidx + 4U) & 7U];
                    }
                    if (opf[0] || opf[1] || opf[2]) {
                        eol_dyn_insert_entry(tab, sb, sm, win_tag[oidx], opf, &colls);
                        entries++;
                    }
                    win_head = (win_head + 1U) & 7U;
                    win_len--;
                }
                uint32_t slot = (win_head + win_len) & 7U;
                win_tag[slot] = cl;
                win_node_cl[slot] = ncl;
                win_pf[slot][0] = pf[0]; win_pf[slot][1] = pf[1]; win_pf[slot][2] = pf[2];
                win_len++;
                cur = *(void *const *)cur;
                steps++;
            }
        } else {
            uint32_t steps = 0;
            while (cur && (uintptr_t)cur != sent && steps < EOL_DYN_MAX_STEPS) {
                if (!fa_safe_mem(cur, 8ULL, pbase, hw_bytes)) break;
                const uint8_t *e = (const uint8_t *)cur - 0xb8;
                uint32_t cl = eol_dyn_pack_cl(e, pbase, hw_bytes);
                uint32_t pf[3] = { 0U, 0U, 0U };
                if (kind == DYN_KIND_INSERTER) {
                    eol_dyn_resolve_inserter_vert(e, pbase, hw_bytes, pf, (mode == 1));
                } else if (mode == 5 && (kind == DYN_KIND_ASSEMBLER || kind == DYN_KIND_FURNACE)) {
                    eol_dyn_resolve_craft_vert(e, pbase, hw_bytes, pf);
                } else if (mode == 5 && kind == DYN_KIND_ACOLL) {
                    eol_dyn_resolve_acoll_vert(e, pbase, hw_bytes, pf);
                }
                if (cl && (pf[0] || pf[1] || pf[2])) {
                    eol_dyn_insert_entry(tab, sb, sm, cl, pf, &colls);
                    entries++;
                }
                cur = *(void *const *)cur;
                steps++;
            }
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &t1);
    uint64_t ns = (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000ULL +
                  (uint64_t)(t1.tv_nsec - t0.tv_nsec);
    dyn_stat_rebuilds++;
    dyn_stat_rebuild_ns_sum += ns;
    if (ns > dyn_stat_rebuild_ns_max) dyn_stat_rebuild_ns_max = ns;
    dyn_stat_entries = entries;
    dyn_stat_collisions = colls;

    __atomic_store_n(&eol_dyn_active_tab, tab, __ATOMIC_RELEASE);
    eol_dyn_back_idx ^= 1U;
}

static void *eol_dyn_thread_main(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "fa-eol-dyn");
    if (eol_dyn_pinned_cpu >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(eol_dyn_pinned_cpu, &set);
        (void)pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    }

    uint64_t seen = 0;
    for (;;) {
        if (__atomic_load_n(&eol_dyn_shutting_down, __ATOMIC_ACQUIRE)) break;
        uint64_t ep = __atomic_load_n(&eol_dyn_req_epoch, __ATOMIC_ACQUIRE);
        if (ep != seen) {
            seen = ep;
            eol_dyn_rebuild_once();
            __atomic_store_n(&eol_dyn_busy, 0, __ATOMIC_RELEASE);
            continue;
        }
        __atomic_store_n(&eol_dyn_futex_word, 0, __ATOMIC_RELEASE);
        if (__atomic_load_n(&eol_dyn_shutting_down, __ATOMIC_ACQUIRE)) break;
        if (__atomic_load_n(&eol_dyn_req_epoch, __ATOMIC_ACQUIRE) != seen) continue;
        syscall(SYS_futex, &eol_dyn_futex_word, FUTEX_WAIT_PRIVATE, 0, NULL, NULL, 0);
    }
    return NULL;
}

static int eol_dyn_init(void) {
    if (__atomic_load_n(&eol_dyn_started, __ATOMIC_ACQUIRE)) return 1;
    if (__atomic_load_n(&eol_dyn_shutting_down, __ATOMIC_ACQUIRE)) return 0;

    futex_lock(&eol_dyn_init_lock);
    if (eol_dyn_started || eol_dyn_shutting_down) {
        int ok = eol_dyn_started;
        futex_unlock(&eol_dyn_init_lock);
        return ok;
    }

    eol_dyn_set_bits = (cfg_eol_dyn == 5) ? EOL_DYN_SET_BITS_MULTI : EOL_DYN_SET_BITS_BASE;
    eol_dyn_set_mask = (1U << eol_dyn_set_bits) - 1U;
    eol_dyn_table_bytes = (size_t)(1U << eol_dyn_set_bits) * 2U * sizeof(EolDynEntry);

    eol_dyn_buf[0] = (EolDynEntry *)mmap_2m_aligned(eol_dyn_table_bytes, cfg_target_proc);
    eol_dyn_buf[1] = (EolDynEntry *)mmap_2m_aligned(eol_dyn_table_bytes, cfg_target_proc);
    if (!eol_dyn_buf[0] || !eol_dyn_buf[1]) {
        eol_dyn_shutting_down = 1;
        futex_unlock(&eol_dyn_init_lock);
        return 0;
    }
    if (cfg_eol_dyn == 1) {
        size_t dsz = (size_t)(1U << EOL_DYN_DIAG_BITS) * sizeof(EolDynDiagSlot);
        eol_dyn_diag_snap = (EolDynDiagSlot *)mmap_2m_aligned(dsz, cfg_target_proc);
    }

    int main_cpu = sched_getcpu();
    if (cfg_eol_dyn_cpu >= 0 && cfg_eol_dyn_cpu < CPU_SETSIZE) {
        eol_dyn_pinned_cpu = cfg_eol_dyn_cpu;
    } else {
        eol_dyn_pinned_cpu = scout_pick_cpu(main_cpu);
    }

    if (pthread_create(&eol_dyn_thread, NULL, eol_dyn_thread_main, NULL) != 0) {
        eol_dyn_shutting_down = 1;
        futex_unlock(&eol_dyn_init_lock);
        return 0;
    }
    __atomic_store_n(&eol_dyn_started, 1, __ATOMIC_RELEASE);
    eol_dyn_active = 1;
    futex_unlock(&eol_dyn_init_lock);
    return 1;
}

static void fa_eol_dyn_atfork_child(void) {
    eol_dyn_started = 0;
    eol_dyn_shutting_down = 0;
    eol_dyn_busy = 0;
    eol_dyn_active_tab = NULL;
    eol_dyn_num_lists = 0;
    eol_dyn_tick = 0;
    eol_dyn_next_build_tick = EOL_DYN_INIT_TICK;
}

static void fa_eol_dyn_shutdown(void) {
    if (!__atomic_load_n(&eol_dyn_started, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&eol_dyn_shutting_down, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&eol_dyn_futex_word, 1, __ATOMIC_RELEASE);
    syscall(SYS_futex, &eol_dyn_futex_word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
    pthread_join(eol_dyn_thread, NULL);
    __atomic_store_n(&eol_dyn_started, 0, __ATOMIC_RELEASE);
}

static inline void eol_dyn_register_and_tick(void *sent, uint8_t kind) {
    uintptr_t s = (uintptr_t)sent;
    uint32_t n = eol_dyn_num_lists;
    for (uint32_t i = 0; i < n; i++) {
        if (eol_dyn_lists[i].sent == s) {
            if (i == 0U) {
                eol_dyn_tick++;
                if (eol_dyn_tick >= eol_dyn_next_build_tick &&
                    __atomic_load_n(&eol_dyn_busy, __ATOMIC_ACQUIRE) == 0) {
                    __atomic_store_n(&eol_dyn_busy, 1, __ATOMIC_RELEASE);
                    __atomic_fetch_add(&eol_dyn_req_epoch, 1ULL, __ATOMIC_RELEASE);
                    __atomic_store_n(&eol_dyn_futex_word, 1, __ATOMIC_RELEASE);
                    syscall(SYS_futex, &eol_dyn_futex_word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
                    eol_dyn_next_build_tick = eol_dyn_tick + (uint64_t)cfg_eol_dyn_period;
                }
            }
            return;
        }
    }
    if (n < EOL_DYN_MAX_LISTS) {
        eol_dyn_lists[n].sent = s;
        eol_dyn_lists[n].kind = kind;
        __atomic_store_n(&eol_dyn_num_lists, n + 1U, __ATOMIC_RELEASE);
    }
}

static inline void eol_dyn_diag_visit(const uint8_t *e, void *sent, void *cur,
                                      uintptr_t pbase, size_t hw_bytes) {
    if (!eol_dyn_diag_snap) return;
    uint64_t tk = eol_dyn_tick;
    int bucket = -1;
    if (tk == EOL_DYN_DIAG_T1) bucket = 0;
    else if (tk == EOL_DYN_DIAG_T10) bucket = 1;
    else if (tk == EOL_DYN_DIAG_T128) bucket = 2;
    else if (tk != EOL_DYN_DIAG_SNAP_TICK) return;

    uint32_t cl = eol_dyn_pack_cl(e, pbase, hw_bytes);
    if (!cl) return;
    uint32_t idx = (cl * 0x9E3779B1U) >> (32U - EOL_DYN_DIAG_BITS) & EOL_DYN_DIAG_MASK;

    // Walk up to 4 next nodes safely
    uint32_t ncl[4] = { 0U, 0U, 0U, 0U };
    void *p = cur;
    for (int k = 0; k < 4; k++) {
        if (!p || p == sent || !fa_safe_mem(p, 8ULL, pbase, hw_bytes)) break;
        p = *(void *const *)p;
        if (!p || p == sent) break;
        ncl[k] = eol_dyn_pack_cl((const uint8_t *)p - 0xb8, pbase, hw_bytes);
    }
    uint32_t vcl[3] = { 0U, 0U, 0U };
    eol_dyn_resolve_inserter_vert(e, pbase, hw_bytes, vcl, 0);

    if (bucket < 0) {
        eol_dyn_diag_snap[idx].tag = cl;
        for (int k = 0; k < 4; k++) eol_dyn_diag_snap[idx].n[k] = ncl[k];
        for (int k = 0; k < 3; k++) eol_dyn_diag_snap[idx].v[k] = vcl[k];
        dyn_diag_snap_count++;
    } else {
        const EolDynDiagSlot *s = &eol_dyn_diag_snap[idx];
        if (s->tag != cl) return;
        dyn_diag_seen[bucket]++;
        if (ncl[0] && ncl[0] == s->n[0]) dyn_diag_h_n1[bucket]++;
        for (int k = 0; k < 4; k++) {
            if (!ncl[k]) continue;
            dyn_diag_h_tot4[bucket]++;
            for (int j = 0; j < 4; j++) {
                if (ncl[k] == s->n[j]) { dyn_diag_h_any4[bucket]++; break; }
            }
        }
        for (int k = 0; k < 3; k++) {
            if (!s->v[k]) continue;
            dyn_diag_v_tot[bucket]++;
            if (vcl[k] == s->v[k]) dyn_diag_v_match[bucket]++;
        }
    }
}

static inline __attribute__((always_inline)) uint32_t
eol_inserter_dyn_impl(void *sent, void **iter_ptr, int is_diag, int count_stats) {
    eol_dyn_register_and_tick(sent, DYN_KIND_INSERTER);
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.inserter_upd;
    const EolDynEntry *tab = __atomic_load_n(&eol_dyn_active_tab, __ATOMIC_ACQUIRE);
    const uint32_t sb = eol_dyn_set_bits;
    const uint32_t sm = eol_dyn_set_mask;
    const uintptr_t pbase = (uintptr_t)pool_base;
    const size_t hw_bytes = is_diag
        ? (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT : 0U;

    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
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
                if (n3 != sent) {
                    __builtin_prefetch(n3, 0, 3);
                    if (tab && !is_diag) {
                        uint32_t cl3 = (uint32_t)(((uintptr_t)n3 - 0xb8U - pbase) >> 6);
                        __builtin_prefetch(&tab[eol_dyn_hash(cl3, sb, sm) * 2U], 0, 3);
                    }
                }
                if (tab) {
                    uint32_t cl2 = (uint32_t)(((uintptr_t)e2 - pbase) >> 6);
                    if (count_stats) dyn_stat_lookups++;
                    const EolDynEntry *hit = eol_dyn_lookup(tab, sb, sm, cl2);
                    if (hit) {
                        if (count_stats) dyn_stat_hits++;
                        if (!is_diag) {
                            if (hit->pf[0]) {
                                __builtin_prefetch((const uint8_t *)(pbase + ((uintptr_t)hit->pf[0] << 6)), 0, 3);
                                if (count_stats) dyn_stat_pf_emitted++;
                            }
                            if (hit->pf[1]) {
                                __builtin_prefetch((const uint8_t *)(pbase + ((uintptr_t)hit->pf[1] << 6)), 0, 3);
                                if (count_stats) dyn_stat_pf_emitted++;
                            }
                            if (hit->pf[2]) {
                                __builtin_prefetch((const uint8_t *)(pbase + ((uintptr_t)hit->pf[2] << 6)), 0, 3);
                                if (count_stats) dyn_stat_pf_emitted++;
                            }
                        }
                    }
                }
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                __builtin_prefetch(e1 + 0x180, 0, 3);
                __builtin_prefetch(e1 + 0x240, 0, 3);
            }
        }
        if (is_diag) eol_dyn_diag_visit((const uint8_t *)cur - 0xb8, sent, cur, pbase, hw_bytes);
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_inserter_dyn_fast(void *s, void **it)  { return eol_inserter_dyn_impl(s, it, 0, 0); }
static uint32_t fa_eol_inserter_dyn_stats(void *s, void **it) { return eol_inserter_dyn_impl(s, it, 0, 1); }
static uint32_t fa_eol_inserter_dyn_diag(void *s, void **it)  { return eol_inserter_dyn_impl(s, it, 1, 1); }

static uint32_t fa_eol_assembler_dyn(void *sent, void **iter_ptr) {
    eol_dyn_register_and_tick(sent, DYN_KIND_ASSEMBLER);
    const EolDynEntry *tab = __atomic_load_n(&eol_dyn_active_tab, __ATOMIC_ACQUIRE);
    const uint32_t sb = eol_dyn_set_bits;
    const uint32_t sm = eol_dyn_set_mask;
    const uintptr_t pbase = (uintptr_t)pool_base;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x1f0));
            __builtin_prefetch(*(const void *const *)(e1 + 0x150), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x178), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x2f0), 0, 3);
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x000, 0, 3);
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                __builtin_prefetch(e2 + 0x200, 0, 3);
                __builtin_prefetch(e2 + 0x240, 0, 3);
                __builtin_prefetch(e2 + 0x280, 0, 3);
                __builtin_prefetch(e2 + 0x2c0, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) {
                    __builtin_prefetch(n3, 0, 3);
                    if (tab) {
                        uint32_t cl3 = (uint32_t)(((uintptr_t)n3 - 0xb8U - pbase) >> 6);
                        __builtin_prefetch(&tab[eol_dyn_hash(cl3, sb, sm) * 2U], 0, 3);
                    }
                }
                if (tab) {
                    uint32_t cl2 = (uint32_t)(((uintptr_t)e2 - pbase) >> 6);
                    const EolDynEntry *hit = eol_dyn_lookup(tab, sb, sm, cl2);
                    if (hit) {
                        if (hit->pf[0]) __builtin_prefetch((const uint8_t *)(pbase + ((uintptr_t)hit->pf[0] << 6)), 0, 3);
                        if (hit->pf[1]) __builtin_prefetch((const uint8_t *)(pbase + ((uintptr_t)hit->pf[1] << 6)), 0, 3);
                        if (hit->pf[2]) __builtin_prefetch((const uint8_t *)(pbase + ((uintptr_t)hit->pf[2] << 6)), 0, 3);
                    }
                }
            } else {
                __builtin_prefetch(e1 + 0x000, 0, 3);
                __builtin_prefetch(e1 + 0x140, 0, 3);
                __builtin_prefetch(e1 + 0x240, 0, 3);
            }
        }
        uint8_t *ent = (uint8_t *)cur - 0xb8;
        const uintptr_t *vt = *(const uintptr_t *const *)ent;
        ((eol_ent_upd_fn)vt[0x12d8 / 8])(ent);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_furnace_dyn(void *sent, void **iter_ptr) {
    eol_dyn_register_and_tick(sent, DYN_KIND_FURNACE);
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.crafting_upd;
    const EolDynEntry *tab = __atomic_load_n(&eol_dyn_active_tab, __ATOMIC_ACQUIRE);
    const uint32_t sb = eol_dyn_set_bits;
    const uint32_t sm = eol_dyn_set_mask;
    const uintptr_t pbase = (uintptr_t)pool_base;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x1f0));
            __builtin_prefetch(*(const void *const *)(e1 + 0x150), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x178), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x2f0), 0, 3);
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x000, 0, 3);
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                __builtin_prefetch(e2 + 0x200, 0, 3);
                __builtin_prefetch(e2 + 0x240, 0, 3);
                __builtin_prefetch(e2 + 0x280, 0, 3);
                __builtin_prefetch(e2 + 0x2c0, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) {
                    __builtin_prefetch(n3, 0, 3);
                    if (tab) {
                        uint32_t cl3 = (uint32_t)(((uintptr_t)n3 - 0xb8U - pbase) >> 6);
                        __builtin_prefetch(&tab[eol_dyn_hash(cl3, sb, sm) * 2U], 0, 3);
                    }
                }
                if (tab) {
                    uint32_t cl2 = (uint32_t)(((uintptr_t)e2 - pbase) >> 6);
                    const EolDynEntry *hit = eol_dyn_lookup(tab, sb, sm, cl2);
                    if (hit) {
                        if (hit->pf[0]) __builtin_prefetch((const uint8_t *)(pbase + ((uintptr_t)hit->pf[0] << 6)), 0, 3);
                        if (hit->pf[1]) __builtin_prefetch((const uint8_t *)(pbase + ((uintptr_t)hit->pf[1] << 6)), 0, 3);
                        if (hit->pf[2]) __builtin_prefetch((const uint8_t *)(pbase + ((uintptr_t)hit->pf[2] << 6)), 0, 3);
                    }
                }
            } else {
                __builtin_prefetch(e1 + 0x000, 0, 3);
                __builtin_prefetch(e1 + 0x140, 0, 3);
                __builtin_prefetch(e1 + 0x240, 0, 3);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_acoll_dyn(void *sent, void **iter_ptr) {
    eol_dyn_register_and_tick(sent, DYN_KIND_ACOLL);
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.acoll_upd;
    const EolDynEntry *tab = __atomic_load_n(&eol_dyn_active_tab, __ATOMIC_ACQUIRE);
    const uint32_t sb = eol_dyn_set_bits;
    const uint32_t sm = eol_dyn_set_mask;
    const uintptr_t pbase = (uintptr_t)pool_base;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x140));
            __builtin_prefetch(*(const void *const *)(e1 + 0x128), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x148), 0, 3);
            eol_pf_cb(*(const uint8_t *const *)(e1 + 0x160));
            __builtin_prefetch(*(const void *const *)(e1 + 0x168), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x198), 0, 3);
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x180, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) {
                    __builtin_prefetch(n3, 0, 3);
                    if (tab) {
                        uint32_t cl3 = (uint32_t)(((uintptr_t)n3 - 0xb8U - pbase) >> 6);
                        __builtin_prefetch(&tab[eol_dyn_hash(cl3, sb, sm) * 2U], 0, 3);
                    }
                }
                if (tab) {
                    uint32_t cl2 = (uint32_t)(((uintptr_t)e2 - pbase) >> 6);
                    const EolDynEntry *hit = eol_dyn_lookup(tab, sb, sm, cl2);
                    if (hit) {
                        if (hit->pf[0]) __builtin_prefetch((const uint8_t *)(pbase + ((uintptr_t)hit->pf[0] << 6)), 0, 3);
                        if (hit->pf[1]) __builtin_prefetch((const uint8_t *)(pbase + ((uintptr_t)hit->pf[1] << 6)), 0, 3);
                        if (hit->pf[2]) __builtin_prefetch((const uint8_t *)(pbase + ((uintptr_t)hit->pf[2] << 6)), 0, 3);
                    }
                }
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                __builtin_prefetch(e1 + 0x140, 0, 3);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static void *eol_dyn_pick_fn(int idx) {
    if (cfg_eol_dyn <= 0 || !eol_dyn_active) return NULL;
    if (idx == EOL_IDX_INSERTER) {
        if (cfg_eol_dyn == 1) return (void *)&fa_eol_inserter_dyn_diag;
        if (cfg_stats >= 2)   return (void *)&fa_eol_inserter_dyn_stats;
        return (void *)&fa_eol_inserter_dyn_fast;
    }
    if (cfg_eol_dyn == 5) {
        if (idx == EOL_IDX_ASSEMBLER) return (void *)&fa_eol_assembler_dyn;
        if (idx == EOL_IDX_FURNACE)   return (void *)&fa_eol_furnace_dyn;
        if (idx == EOL_IDX_ACOLL)     return (void *)&fa_eol_acoll_dyn;
    }
    return NULL;
}

static void fa_eol_dyn_format_stats(char *buf, size_t cap) {
    if (!cap) return;
    double mean_us = dyn_stat_rebuilds ? ((double)dyn_stat_rebuild_ns_sum / (double)dyn_stat_rebuilds / 1000.0) : 0.0;
    double max_us = (double)dyn_stat_rebuild_ns_max / 1000.0;
    int pos = snprintf(buf, cap,
        "[FA EOL_DYN] m=%d on=%d cpu=%d p=%d ticks=%lu reb=%lu(mean=%.0fus max=%.0fus) ent=%lu coll=%lu "
        "tgt=(belt=%lu cont=%lu craft=%lu gen_inv=%lu other=%lu null=%lu) "
        "hit=%lu/%lu pf=%lu\n",
        cfg_eol_dyn, eol_dyn_active, eol_dyn_pinned_cpu, cfg_eol_dyn_period,
        (unsigned long)eol_dyn_tick,
        (unsigned long)dyn_stat_rebuilds, mean_us, max_us,
        (unsigned long)dyn_stat_entries, (unsigned long)dyn_stat_collisions,
        (unsigned long)dyn_stat_tgt_belt, (unsigned long)dyn_stat_tgt_cont,
        (unsigned long)dyn_stat_tgt_craft, (unsigned long)dyn_stat_tgt_gen_inv,
        (unsigned long)dyn_stat_tgt_other, (unsigned long)dyn_stat_tgt_null,
        (unsigned long)dyn_stat_hits, (unsigned long)dyn_stat_lookups,
        (unsigned long)dyn_stat_pf_emitted);
    if (cfg_eol_dyn == 1 && (size_t)pos < cap) {
        const char *labels[3] = { "T+1", "T+10", "T+128" };
        for (int b = 0; b < 3 && (size_t)pos < cap; b++) {
            double h1 = dyn_diag_seen[b] ? (100.0 * (double)dyn_diag_h_n1[b] / (double)dyn_diag_seen[b]) : 0.0;
            double ha = dyn_diag_h_tot4[b] ? (100.0 * (double)dyn_diag_h_any4[b] / (double)dyn_diag_h_tot4[b]) : 0.0;
            double vm = dyn_diag_v_tot[b] ? (100.0 * (double)dyn_diag_v_match[b] / (double)dyn_diag_v_tot[b]) : 0.0;
            pos += snprintf(buf + pos, cap - (size_t)pos,
                "[FA EOL_DYN] surv %s: seen=%lu h_n1=%.1f%% h_any4=%.1f%% v_match=%.1f%% (%lu/%lu)\n",
                labels[b], (unsigned long)dyn_diag_seen[b], h1, ha, vm,
                (unsigned long)dyn_diag_v_match[b], (unsigned long)dyn_diag_v_tot[b]);
        }
    }
}
