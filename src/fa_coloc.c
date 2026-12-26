// ============================================================================
// Constructor-Scoped Vertical [Parent | Child] Co-Location (FA_COLOC_OPT)
// Places strict 1:1 owned children (Inventory::data, ElectricEnergySource,
// small EnergySource) immediately adjacent to their parent entity in 256 KiB
// fused blocks with 64 B parent alignment and odd-64 B parent stride.
// ============================================================================

#define FUSED_MAGIC_LIVE  0xFA5ED10EU
#define FUSED_MAGIC_FREED 0xFA5EDBADU

typedef struct {
    uint32_t magic;
    uint32_t usable;
    uint64_t reserved;
} FusedHdr;
_Static_assert(sizeof(FusedHdr) == 16, "FusedHdr must remain 16 bytes");

static void coloc_init_streams(void) {
    for (int i = 0; i < COLOC_NUM_STREAMS; i++) {
        coloc_streams[i].lock            = 0;
        coloc_streams[i].cur_head        = 0xFFFFFFFFU;
        coloc_streams[i].cur_off         = 0;
        coloc_streams[i].cur_end         = 0;
        coloc_streams[i].last_parent_off = 0xFFFFFFFFU;
        coloc_streams[i].live_blocks     = 0;
        coloc_streams[i].peak_blocks     = 0;
        coloc_streams[i].parents_fused   = 0;
        coloc_streams[i].children_fused  = 0;
        coloc_streams[i].children_skipped = 0;
    }
}

static inline int coloc_in_range(uintptr_t addr, const FaAddrRange *r) {
    return addr >= r->start && addr < r->end;
}

static inline int coloc_child_allowed(size_t size, uintptr_t caller) {
    static const size_t max_sz[COLOC_NUM_CHILD] = {
        2048U, // Inventory::resizeData
        128U,  // ElectricEnergySourcePrototype::createInternal
        256U   // EnergySourcePrototype::loadInstance (Burner/Heat)
    };
    for (int i = 0; i < COLOC_NUM_CHILD; i++) {
        if (fa_coloc.child_valid[i] && size <= max_sz[i] &&
            coloc_in_range(caller, &fa_coloc.child[i])) {
            return 1;
        }
    }
    return 0;
}

FA_NOAVX_ATTR
__attribute__((noinline))
static void *fused_alloc_slow(size_t size, int zero, uintptr_t caller) {
    uint8_t sid = tls_coloc.stream_id;
    if (__builtin_expect(sid >= COLOC_NUM_STREAMS, 0)) return NULL;
    ColocStream *st = &coloc_streams[sid];

    if (!tls_coloc.have_parent) {
        if (size < 128ULL || size > 4096ULL) return NULL;
        if (!fa_coloc.loader_valid[sid] || !coloc_in_range(caller, &fa_coloc.loader[sid])) {
            return NULL;
        }
        uint32_t usable = (uint32_t)((size + 15ULL) & ~15ULL);
        uint32_t free_old_head = 0xFFFFFFFFU;
        uint32_t free_old_pages = 0;

        futex_lock(&st->lock);
        uint32_t off = (st->cur_off + 16U + 63U) & ~63U;
        if (cfg_odd64 >= 1 && st->cur_head != 0xFFFFFFFFU && st->last_parent_off != 0xFFFFFFFFU) {
            if ((((off - st->last_parent_off) >> 6) & 1U) == 0U) {
                off += 64U;
            }
        }
        if (st->cur_head == 0xFFFFFFFFU || off + usable + 2048U > st->cur_end) {
            if (st->cur_head != 0xFFFFFFFFU) {
                uint32_t old_head = st->cur_head;
                PageMeta *opm = &page_metas[old_head];
                uint32_t rem = __atomic_sub_fetch(&opm->num_slots, 1U, __ATOMIC_ACQ_REL);
                if (rem == 0U) {
                    free_old_head = old_head;
                    free_old_pages = opm->slab_pages;
                    __atomic_sub_fetch(&st->live_blocks, 1U, __ATOMIC_RELAXED);
                }
                st->cur_head = 0xFFFFFFFFU;
                st->cur_off  = 0;
                st->cur_end  = 0;
                st->last_parent_off = 0xFFFFFFFFU;
            }
            int32_t np = pool_alloc_pages(COLOC_BLOCK_PAGES, NULL);
            if (__builtin_expect(np < 0, 0)) {
                futex_unlock(&st->lock);
                if (free_old_head != 0xFFFFFFFFU) pool_free_pages(free_old_head, free_old_pages);
                return NULL;
            }
            uint32_t head = (uint32_t)np;
            PageMeta *hpm = &page_metas[head];
            hpm->bm         = NULL;
            hpm->head_page  = head;
            hpm->free_count = 0;
            hpm->num_slots  = 1U; // stream active reference
            hpm->heap_pos   = 0xFFFFFFFFU;
            hpm->base_bias  = 0;
            hpm->hint_word  = 0;
            hpm->arena_id   = sid;
            hpm->slab_pages = (uint8_t)COLOC_BLOCK_PAGES;
            for (uint32_t k = 1U; k < COLOC_BLOCK_PAGES; k++) {
                page_metas[head + k].head_page = head;
                __atomic_store_n(&page_metas[head + k].kind, KIND_FUSED_TAIL, __ATOMIC_RELEASE);
            }
            __atomic_store_n(&hpm->kind, KIND_FUSED_HEAD, __ATOMIC_RELEASE);

            uint32_t lb = __atomic_add_fetch(&st->live_blocks, 1U, __ATOMIC_RELAXED);
            if (lb > st->peak_blocks) st->peak_blocks = lb;

            st->cur_head = head;
            st->cur_off  = 0;
            st->cur_end  = (uint32_t)(COLOC_BLOCK_PAGES << PAGE_SHIFT);
            st->last_parent_off = 0xFFFFFFFFU;
            off = 64U; // FusedHdr at [48..63], parent at 64 (64B-aligned)
        }

        uint32_t head = st->cur_head;
        PageMeta *hpm = &page_metas[head];
        uint8_t *blk = pool_base + ((size_t)head << PAGE_SHIFT);
        FusedHdr *hdr = (FusedHdr *)(blk + off - 16U);
        hdr->magic    = FUSED_MAGIC_LIVE;
        hdr->usable   = usable;
        hdr->reserved = 0;
        __atomic_add_fetch(&hpm->num_slots, 1U, __ATOMIC_RELAXED);
        st->cur_off         = off + usable;
        st->last_parent_off = off;
        st->parents_fused++;
        futex_unlock(&st->lock);

        if (free_old_head != 0xFFFFFFFFU) pool_free_pages(free_old_head, free_old_pages);
        tls_coloc.have_parent = 1U;
        void *p = blk + off;
        if (zero) memset(p, 0, size);
        return p;
    }

    // Strict 1:1 owned child path
    if (!coloc_child_allowed(size, caller)) return NULL;
    uint32_t usable = (uint32_t)((size + 15ULL) & ~15ULL);

    futex_lock(&st->lock);
    uint32_t off = (st->cur_off + 16U + 15U) & ~15U;
    if (st->cur_head == 0xFFFFFFFFU || off + usable > st->cur_end) {
        st->children_skipped++;
        futex_unlock(&st->lock);
        return NULL;
    }
    uint32_t head = st->cur_head;
    PageMeta *hpm = &page_metas[head];
    uint8_t *blk = pool_base + ((size_t)head << PAGE_SHIFT);
    FusedHdr *hdr = (FusedHdr *)(blk + off - 16U);
    hdr->magic    = FUSED_MAGIC_LIVE;
    hdr->usable   = usable;
    hdr->reserved = 0;
    __atomic_add_fetch(&hpm->num_slots, 1U, __ATOMIC_RELAXED);
    st->cur_off = off + usable;
    st->children_fused++;
    futex_unlock(&st->lock);

    void *p = blk + off;
    if (zero) memset(p, 0, size);
    return p;
}

__attribute__((noinline))
static void fused_free(void *p, uintptr_t off, uint32_t pidx) {
    uint32_t head = page_metas[pidx].head_page;
    PageMeta *hpm = &page_metas[head];
    if (__builtin_expect(__atomic_load_n(&hpm->kind, __ATOMIC_ACQUIRE) != KIND_FUSED_HEAD, 0)) {
        abort();
    }
    uint32_t spages = hpm->slab_pages;
    uint16_t sid    = hpm->arena_id;
    uintptr_t blk_start = (uintptr_t)head << PAGE_SHIFT;
    uintptr_t blk_end   = ((uintptr_t)(head + spages)) << PAGE_SHIFT;
    if (__builtin_expect(sid >= COLOC_NUM_STREAMS || off < blk_start + 16ULL ||
                         off >= blk_end || (off & 15ULL) != 0, 0)) {
        abort();
    }
    FusedHdr *hdr = (FusedHdr *)((uint8_t *)p - 16U);
    uint32_t expected = FUSED_MAGIC_LIVE;
    if (__builtin_expect(!__atomic_compare_exchange_n(&hdr->magic, &expected, FUSED_MAGIC_FREED,
                                                      0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED), 0)) {
        abort();
    }

    ColocStream *st = &coloc_streams[sid];
    uint32_t rem = __atomic_sub_fetch(&hpm->num_slots, 1U, __ATOMIC_ACQ_REL);
    if (rem == 0U) {
        __atomic_sub_fetch(&st->live_blocks, 1U, __ATOMIC_RELAXED);
        pool_free_pages(head, spages);
        return;
    }
    if (rem == 1U) {
        int detach = 0;
        futex_lock(&st->lock);
        if (st->cur_head == head && __atomic_load_n(&hpm->num_slots, __ATOMIC_ACQUIRE) == 1U) {
            st->cur_head = 0xFFFFFFFFU;
            st->cur_off  = 0;
            st->cur_end  = 0;
            st->last_parent_off = 0xFFFFFFFFU;
            __atomic_store_n(&hpm->num_slots, 0U, __ATOMIC_RELEASE);
            __atomic_sub_fetch(&st->live_blocks, 1U, __ATOMIC_RELAXED);
            detach = 1;
        }
        futex_unlock(&st->lock);
        if (detach) {
            pool_free_pages(head, spages);
        }
    }
}

static size_t fused_usable_size(void *p, uintptr_t off, uint32_t pidx) {
    uint32_t head = page_metas[pidx].head_page;
    PageMeta *hpm = &page_metas[head];
    if (__atomic_load_n(&hpm->kind, __ATOMIC_ACQUIRE) != KIND_FUSED_HEAD) return 0;
    uint32_t spages = hpm->slab_pages;
    uintptr_t blk_start = (uintptr_t)head << PAGE_SHIFT;
    uintptr_t blk_end   = ((uintptr_t)(head + spages)) << PAGE_SHIFT;
    if (off < blk_start + 16ULL || off >= blk_end || (off & 15ULL) != 0) return 0;
    const FusedHdr *hdr = (const FusedHdr *)((const uint8_t *)p - 16U);
    if (__atomic_load_n(&hdr->magic, __ATOMIC_ACQUIRE) != FUSED_MAGIC_LIVE) return 0;
    return hdr->usable;
}

#if defined(__x86_64__)
typedef void *(*coloc_loader_fn)(const void *, void *);
static coloc_loader_fn coloc_orig[COLOC_NUM_STREAMS];

#define DEFINE_COLOC_WRAP(idx) \
    static void *coloc_wrap_##idx(const void *params, void *deser) { \
        ColocScope prev = tls_coloc; \
        tls_coloc = (ColocScope){ 1U, (uint8_t)(idx), 0U, 0U }; \
        void *res = coloc_orig[idx](params, deser); \
        tls_coloc = prev; \
        return res; \
    }

DEFINE_COLOC_WRAP(0)
DEFINE_COLOC_WRAP(1)
DEFINE_COLOC_WRAP(2)
DEFINE_COLOC_WRAP(3)
DEFINE_COLOC_WRAP(4)

static void install_coloc_detours(void) {
    if (!cfg_target_proc || cfg_coloc_opt <= 0 || !fa_coloc.valid) return;
    static const coloc_loader_fn wrappers[COLOC_NUM_STREAMS] = {
        coloc_wrap_0, coloc_wrap_1, coloc_wrap_2, coloc_wrap_3, coloc_wrap_4
    };
    uint8_t want_mask = (cfg_coloc_opt == 1) ? 0x1FU
                      : (cfg_coloc_opt == 2) ? 0x17U  // exclude Inserter (bit 3)
                      : 0x07U;                        // AssemblingMachine + Furnace + Lab

    uint8_t installed = 0;
    for (int i = 0; i < COLOC_NUM_STREAMS; i++) {
        if (!(want_mask & (1U << i)) || !fa_coloc.loader_valid[i]) continue;
        uintptr_t addr = fa_coloc.loader[i].start;
        size_t flen = (size_t)(fa_coloc.loader[i].end - addr);
        coloc_orig[i] = (coloc_loader_fn)fa_build_trampoline(addr, flen);
        if (!coloc_orig[i]) continue;
        if (fa_patch_entry_jmp(addr, (void *)wrappers[i])) {
            installed |= (uint8_t)(1U << i);
        }
    }
    fa_coloc.active_mask = installed;
    coloc_detour_active = (installed != 0);
}
#else
static void install_coloc_detours(void) {}
#endif

static void fa_coloc_format_stats(char *buf, size_t cap) {
    static const char *const names[COLOC_NUM_STREAMS] = {
        "asm", "furn", "lab", "ins", "acoll"
    };
    if (cap == 0) return;
    int n = snprintf(buf, cap, "[FA COLOC] mode=%d on=%d", cfg_coloc_opt, coloc_detour_active);
    for (int i = 0; i < COLOC_NUM_STREAMS && (size_t)n < cap; i++) {
        const ColocStream *st = &coloc_streams[i];
        n += snprintf(buf + n, cap - (size_t)n, " %s=%llu/%llu(sk=%llu,lb=%u/%u)",
                      names[i],
                      (unsigned long long)st->parents_fused,
                      (unsigned long long)st->children_fused,
                      (unsigned long long)st->children_skipped,
                      __atomic_load_n(&st->live_blocks, __ATOMIC_RELAXED),
                      st->peak_blocks);
    }
    if ((size_t)n < cap - 1U) {
        buf[n++] = '\n';
        buf[n] = '\0';
    }
}
