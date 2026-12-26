// ============================================================================
// Single-Pass Online Repacking of POD Inventory::data Buffers (FA_REPACK)
// Runs once per surface at the start of EntityOrderList::update (quiescent,
// single-threaded). Only moves Inventory::data arrays where EVERY ItemStack
// has item == nullptr (zero external interior pointers).
// ============================================================================

#define REPACK_MAX_ARRS 64U
#define REPACK_MAX_INVS 8U

static void     *repack_done_arrs[REPACK_MAX_ARRS];
static uint32_t  repack_done_cnt;
static uint64_t  repack_stat_done;
static uint64_t  repack_stat_skipped_item;
static uint64_t  repack_stat_skipped_owner;
static uint64_t  repack_stat_bytes;

static inline int fa_is_inv_vptr(uintptr_t vptr) {
    for (uint32_t i = 0; i < fa_inv.nvtable; i++) {
        if (fa_inv.vtables[i] == vptr) return 1;
    }
    return 0;
}

static uint16_t repack_get_arena(int bclass) {
    if (bclass < 0 || (uint32_t)bclass >= num_classes) return 0xFFFFU;
    uint16_t aid = 0xFFFFU;
    futex_lock(&pc_lock);
    if (next_arena < MAX_ARENAS - 128U) {
        aid = next_arena;
        init_arena(aid, (uint8_t)bclass, class_slots[bclass], 0, 0);
        __atomic_store_n(&next_arena, (uint16_t)(aid + 1U), __ATOMIC_RELEASE);
    }
    futex_unlock(&pc_lock);
    return aid;
}

static int repack_one_inventory(uint8_t *inv, uintptr_t pbase, size_t hw_bytes,
                                uint16_t *class_arenas) {
    if (!fa_safe_mem(inv, 0x18ULL, pbase, hw_bytes)) return 0;
    uintptr_t vptr = *(const uintptr_t *)inv;
    if (!fa_is_inv_vptr(vptr)) return 0;

    uint8_t *data = *(uint8_t *const *)(inv + fa_inv.data_off);
    uint16_t sz   = *(const uint16_t *)(inv + fa_inv.size_off);
    uint16_t cap  = *(const uint16_t *)(inv + fa_inv.cap_off);
    if (!data || cap == 0U || cap > 512U || sz > cap) return 0;

    size_t total_bytes = (size_t)cap * fa_inv.stack_stride + fa_inv.cookie_bytes;
    uint8_t *raw = data - fa_inv.cookie_bytes;
    if (!fa_safe_mem(raw, total_bytes, pbase, hw_bytes)) return 0;

    uint16_t old_aid = 0;
    uint8_t *old_base = NULL;
    uint32_t old_ssz = 0, inner = 0;
    if (!fa_resolve_live_slot_info(raw, pbase, hw_bytes, 0U,
                                   &old_aid, &old_base, &old_ssz, &inner)) {
        return 0;
    }
    if (inner != 0U || old_ssz < total_bytes) return 0;
    if (*(const uint64_t *)raw != (uint64_t)cap) return 0;

    // Strict POD check: every ItemStack must have item == NULL and valid owner
    for (uint16_t j = 0; j < cap; j++) {
        const uint8_t *stk = data + (size_t)j * fa_inv.stack_stride;
        const void *item = *(const void *const *)(stk + fa_inv.item_ptr_off);
        if (item != NULL) {
            repack_stat_skipped_item++;
            return 0;
        }
        const void *owner = *(const void *const *)(stk + fa_inv.owner_ptr_off);
        if (owner != NULL && owner != (const void *)inv) {
            repack_stat_skipped_owner++;
            return 0;
        }
    }

    int bclass = pick_base_class(total_bytes);
    if (bclass < 0) return 0;
    uint16_t aid = class_arenas[bclass];
    if (aid == 0xFFFFU) {
        aid = repack_get_arena(bclass);
        class_arenas[bclass] = aid;
    }
    if (aid == 0xFFFFU) return 0;

    uint8_t *new_raw = (uint8_t *)arena_alloc(aid, total_bytes, 0);
    if (!new_raw) return 0;
    memcpy(new_raw, raw, total_bytes);
    *(uint8_t **)(inv + fa_inv.data_off) = new_raw + fa_inv.cookie_bytes;
    dispatch_free(raw);

    repack_stat_done++;
    repack_stat_bytes += total_bytes;
    return 1;
}

static void fa_repack_on_eol(void *arr_ptr) {
    if (cfg_repack <= 0 || !fa_eol.valid || !fa_inv.valid || fa_inv.nvtable == 0U || !arr_ptr) {
        return;
    }
    for (uint32_t i = 0; i < repack_done_cnt; i++) {
        if (repack_done_arrs[i] == arr_ptr) return;
    }
    if (repack_done_cnt < REPACK_MAX_ARRS) {
        repack_done_arrs[repack_done_cnt++] = arr_ptr;
    } else {
        return;
    }

    const uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    if (hw_bytes > psz) hw_bytes = psz;

    uint8_t *arr = (uint8_t *)arr_ptr;
    uint32_t list_count = fa_eol.list_count;
    uint32_t stride = fa_eol.entry_stride;

    for (uint32_t k = 0; k < list_count; k++) {
        uint8_t *sent = arr + (size_t)k * stride;
        void *node = *(void *const *)sent;
        if (!node || node == sent) continue;

        // Sample up to 16 entities to discover mode (node_off, slot_size)
        uint32_t inners[16], sszs[16];
        uint8_t *bases[16];
        int n = 0;
        void *cur = node;
        while (cur && cur != sent && n < 16) {
            if (!fa_safe_mem(cur, 8ULL, pbase, hw_bytes)) break;
            uint16_t aid;
            if (!fa_resolve_live_slot_info(cur, pbase, hw_bytes, 512U,
                                           &aid, &bases[n], &sszs[n], &inners[n])) {
                break;
            }
            n++;
            cur = *(void *const *)cur;
        }
        if (n < 4) continue;

        uint32_t node_off = inners[0], slot_sz = sszs[0];
        int best = 0;
        for (int i = 0; i < n; i++) {
            int c = 0;
            for (int j = 0; j < n; j++) {
                if (inners[j] == inners[i] && sszs[j] == sszs[i]) c++;
            }
            if (c > best) { best = c; node_off = inners[i]; slot_sz = sszs[i]; }
        }
        if (best * 10 < n * 9 || slot_sz < 64U) continue;

        // Discover inline Inventory offsets matching fa_inv.vtables[]
        uint32_t scan_lim = (slot_sz > 1536U) ? 1536U : slot_sz;
        uint32_t inv_offs[REPACK_MAX_INVS];
        uint32_t n_invs = 0;
        int sn = (n < 8) ? n : 8;
        for (uint32_t off = 0; off + 24U <= scan_lim && n_invs < REPACK_MAX_INVS; off += 8U) {
            int hits = 0;
            for (int i = 0; i < sn; i++) {
                if (off + 8U <= sszs[i] && fa_is_inv_vptr(*(const uintptr_t *)(bases[i] + off))) {
                    hits++;
                }
            }
            if (hits * 2 >= sn) {
                inv_offs[n_invs++] = off;
            }
        }
        if (n_invs == 0U) continue;

        uint16_t class_arenas[MAX_CLASSES];
        memset(class_arenas, 0xFF, sizeof(class_arenas));

        if (cfg_repack == 1) {
            // Mode 1: entity-major linear repack
            cur = node;
            size_t steps = 0;
            while (cur && cur != sent && steps < 2000000ULL) {
                if (!fa_safe_mem(cur, 8ULL, pbase, hw_bytes)) break;
                uint8_t *obj = (uint8_t *)((uintptr_t)cur - node_off);
                if (fa_safe_mem(obj, slot_sz, pbase, hw_bytes)) {
                    for (uint32_t ii = 0; ii < n_invs; ii++) {
                        repack_one_inventory(obj + inv_offs[ii], pbase, hw_bytes, class_arenas);
                    }
                }
                cur = *(void *const *)cur;
                steps++;
            }
        } else {
            // Mode 2: field-grouped linear repack (one stream per inv_off)
            for (uint32_t ii = 0; ii < n_invs; ii++) {
                memset(class_arenas, 0xFF, sizeof(class_arenas));
                cur = node;
                size_t steps = 0;
                while (cur && cur != sent && steps < 2000000ULL) {
                    if (!fa_safe_mem(cur, 8ULL, pbase, hw_bytes)) break;
                    uint8_t *obj = (uint8_t *)((uintptr_t)cur - node_off);
                    if (fa_safe_mem(obj, slot_sz, pbase, hw_bytes)) {
                        repack_one_inventory(obj + inv_offs[ii], pbase, hw_bytes, class_arenas);
                    }
                    cur = *(void *const *)cur;
                    steps++;
                }
            }
        }
    }
}
