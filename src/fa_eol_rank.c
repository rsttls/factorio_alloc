// ============================================================================
// Load order as a sort key (FA_EOL_SORT=10)
//
// The game loads the entities of a surface one after the other, so their load
// order is close to their order in memory. Unlike the address it is the same
// on every run. eol_load_note (fa_eol_load.c) sees every loaded entity, and the
// entities of the sorted types are numbered here.
//
// The table maps unit numbers to ranks. The game never gives a unit number
// twice within a map, so an entity which was built later can never take over
// the rank of an old one, not even at the same address. Entities without a
// rank sort behind all others, by unit number.
//
// A new map starts with an empty table.
// ============================================================================

#define EOL_RANK_BITS  20U
#define EOL_RANK_SLOTS (1U << EOL_RANK_BITS)
#define EOL_RANK_MAX   (EOL_RANK_SLOTS / 4U * 3U)
#define EOL_RANK_UNITS (UINT64_C(1) << 40)

static uint64_t     *eol_rank_table;   // 40 bits of unit number, 24 bits of rank + 1

static inline uint32_t eol_rank_slot(uint64_t unit) {
    return (uint32_t)((unit * UINT64_C(0x9E3779B97F4A7C15)) >> (64U - EOL_RANK_BITS));
}

static void eol_rank_prefetch(uint64_t unit) {
    __builtin_prefetch(&eol_rank_table[eol_rank_slot(unit)]);
}

static void eol_rank_clear(void) {
    if (!eol_rank_table) return;
    madvise(eol_rank_table, EOL_RANK_SLOTS * sizeof(*eol_rank_table), MADV_DONTNEED);
    eol_rank_n = 0;
}

static void eol_rank_add(uint64_t unit) {
    if (!unit || unit >= EOL_RANK_UNITS) return;
    uint32_t rank = __atomic_fetch_add(&eol_rank_n, 1U, __ATOMIC_RELAXED);
    if (rank >= EOL_RANK_MAX) {
        __atomic_store_n(&eol_rank_n, EOL_RANK_MAX, __ATOMIC_RELAXED);
        return;
    }
    for (uint32_t h = eol_rank_slot(unit);; h = (h + 1U) & (EOL_RANK_SLOTS - 1U)) {
        uint64_t old = 0;
        if (__atomic_compare_exchange_n(&eol_rank_table[h], &old, (unit << 24) | (rank + 1U), 0,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
        if (old >> 24 == unit) return;
    }
}

static uint64_t eol_rank_key(uint64_t unit) {
    if (unit && unit < EOL_RANK_UNITS) {
        for (uint32_t h = eol_rank_slot(unit); eol_rank_table[h]; h = (h + 1U) & (EOL_RANK_SLOTS - 1U))
            if (eol_rank_table[h] >> 24 == unit) return eol_rank_table[h] & 0xffffffU;
    }
    eol_rank_missing++;
    return (UINT64_C(1) << 63) | unit;
}

static void eol_rank_note(const uint8_t *entity) {
    uintptr_t vt;
    memcpy(&vt, entity, sizeof(vt));
    if (vt != eol_rank_vt_inserter && vt != eol_rank_vt_acoll && vt != fa_craft_ztv_asm &&
        vt != fa_craft_ztv_fur && vt != ins_lab_vtable) return;
    uint64_t unit;
    memcpy(&unit, entity + fa_eol_pos.unit_num_off, sizeof(unit));
    eol_rank_add(unit);
}

static int eol_rank_init(void) {
    void *p = mmap(NULL, EOL_RANK_SLOTS * sizeof(*eol_rank_table), PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return 0;
    eol_rank_table = p;
    return 1;
}

// Before the loader is patched
static int eol_rank_ready(void) {
    return fa_eol_pos.valid && fa_eol_pos.unit_num_off && eol_rank_vt_inserter && eol_rank_vt_acoll &&
           fa_craft_ztv_asm && fa_craft_ztv_fur && ins_lab_vtable && eol_rank_init();
}
