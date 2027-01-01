// ============================================================================
// Item totals of a space platform hub (FA_HUB_COUNTS), Linux 2.1.28
//
// Wait conditions, circuit conditions and orbital logistics ask for the totals of
// everything in a hub. Entity::sumCounts walks all slots of its inventories for
// that, thousands of them on large platforms, for a handful of different items.
// The requester of the hub keeps the same totals for the main inventory already,
// updated on every transfer. Take those and count only the trash slots.
//
// The requester retains old keys at zero. Omit them only when the main
// inventory cannot hold enough of that item for a uint32_t sum to wrap.
//
// Modes: 0 = off, 1 = live, 2 = shadow, the native walk is compared
// ============================================================================
enum {
    HBC_GET_INVENTORY = 0x350,               // Entity vtable slot
    HBC_MAIN = 0xb8, HBC_TRASH = 0xe0,       // SpacePlatformHub: its two inventories
    HBC_REQUESTER = 0x1b8,                   // SpacePlatformHub: requester logistic point
    HBC_SLOTS = 0x8, HBC_SIZE = 0x16,        // Inventory
    HBC_STACK_SIZE = 0x404,                  // ItemPrototype
    HBC_OWNER = 0x40, HBC_READS = 0x120,     // LogisticPoint: entity, inventories it reads
    HBC_CURSOR = 0x138, HBC_MODE = 0x168, HBC_COUNTS = 0x1a0,
    HBC_MODE_REQUESTER = 3,
    HBC_PROTOTYPE = 0x48, HBC_FIXED = 0x329  // Entity: prototype, its flag not-deconstructable (0x20)
};
typedef struct { uint16_t item; uint8_t quality, pad; uint32_t count; } FaHbcPair;
typedef struct { FaHbcPair *first, *last, *end; } FaHbcMap;
typedef void (*FaHbcSum)(const uint8_t *entity, FaHbcMap *map, uint32_t external);

static int cfg_hub_counts, hub_counts_active;
static FaHbcSum  hbc_native;
static void      (*hbc_sum_slots)(const uint8_t *slots, uint16_t size, FaHbcMap *map);
static uint32_t *(*hbc_subscript)(FaHbcMap *map, const FaHbcPair *key);
static uintptr_t hbc_get_inventory;
static struct { unsigned long hubs, others, slots, checks, mism; } hbc_stats;

// The totals the requester of this hub keeps, or NULL if they may not be used
static inline const FaHbcMap *hbc_totals(const uint8_t *hub) {
    if (*(const uintptr_t *)(*(const uint8_t *const *)hub + HBC_GET_INVENTORY) != hbc_get_inventory) return NULL;
    const uint8_t *req = *(const uint8_t *const *)(hub + HBC_REQUESTER);
    // The game leaves the totals alone while the owner is marked for deconstruction and
    // does not count again when that is cancelled. Hubs cannot be marked, unless a mod
    // takes away their flag
    if (!((*(const uint8_t *const *)(hub + HBC_PROTOTYPE))[HBC_FIXED] & 0x20U)) return NULL;
    if (!req || req[HBC_MODE] != HBC_MODE_REQUESTER || (hub[0x6f] & 0x40U) ||
        *(const uint8_t *const *)(req + HBC_OWNER) != hub || *(const void *const *)(req + HBC_CURSOR)) return NULL;
    const uint8_t *const *reads = *(const uint8_t *const *const *)(req + HBC_READS);
    const uint8_t *const *reads_end = *(const uint8_t *const *const *)(req + HBC_READS + 8);
    if (reads_end - reads != 1 || *reads != hub + HBC_MAIN) return NULL;
    // Native sumCounts inserts a key even if its count wraps to zero. Check
    // before writing the destination so an ambiguous key can fall back cleanly.
    const FaHbcMap *totals = (const FaHbcMap *)(req + HBC_COUNTS);
    uint16_t slots = *(const uint16_t *)(hub + HBC_MAIN + HBC_SIZE);
    for (const FaHbcPair *p = totals->first; p != totals->last; p++) {
        if (p->count) continue;
        const uint8_t *vec = (const uint8_t *)fa_item_list_obj_addr;
        if (!vec || !p->item) return NULL;
        uintptr_t first = cmid_ld_ptr(vec), end = cmid_ld_ptr(vec + 8);
        if (!first || end <= first || p->item >= (end - first) / 8U) return NULL;
        const uint8_t *proto = (const uint8_t *)cmid_ld_ptr((const uint8_t *)first + 8U * p->item);
        if (!proto) return NULL;
        uint32_t limit = cmid_ld_u32(proto + HBC_STACK_SIZE);
        if (!limit || (uint64_t)slots * limit > UINT32_MAX) return NULL;
    }
    return totals;
}

static void hbc_fill(const uint8_t *hub, const FaHbcMap *totals, FaHbcMap *map, uint32_t external) {
    for (const FaHbcPair *p = totals->first; p != totals->last; p++) {
        if (!p->count) continue;
        if (map->last != map->end) *map->last++ = (FaHbcPair){ p->item, p->quality, 0U, p->count };
        else *hbc_subscript(map, p) = p->count; // the game's own growth
    }
    if (external) {
        const uint8_t *trash = hub + HBC_TRASH;
        hbc_sum_slots(*(const uint8_t *const *)(trash + HBC_SLOTS), *(const uint16_t *)(trash + HBC_SIZE), map);
    }
}

static void hub_counts_sum(const uint8_t *entity, FaHbcMap *map, uint32_t external) {
    external &= 1U;
    const FaHbcMap *totals = map->first == map->last ? hbc_totals(entity) : NULL;
    if (!totals) {
        hbc_stats.others++;
        hbc_native(entity, map, external);
        return;
    }
    hbc_stats.hubs++;
    hbc_stats.slots += *(const uint16_t *)(entity + HBC_MAIN + HBC_SIZE);
    if (cfg_hub_counts == 2) {
        static FaHbcPair room[4096];
        FaHbcMap mine = { room, room, room + 4096 };
        hbc_native(entity, map, external);
        if ((size_t)(totals->last - totals->first) + *(const uint16_t *)(entity + HBC_TRASH + HBC_SIZE) > 4096U) return;
        hbc_fill(entity, totals, &mine, external);
        size_t n = (size_t)(map->last - map->first);
        int same = n == (size_t)(mine.last - mine.first);
        for (size_t i = 0; same && i < n; i++) {
            same = map->first[i].item == room[i].item && map->first[i].quality == room[i].quality &&
                   map->first[i].count == room[i].count;
        }
        hbc_stats.checks++;
        hbc_stats.mism += !same;
        return;
    }
    hbc_fill(entity, totals, map, external);
}

static void hub_counts_report(void) {
    char buf[192];
    snprintf(buf, sizeof(buf), "[FA HUB_COUNTS] mode=%d on=%d hubs=%lu others=%lu slots=%lu checks=%lu mism=%lu\n",
             cfg_hub_counts, hub_counts_active, hbc_stats.hubs, hbc_stats.others, hbc_stats.slots,
             hbc_stats.checks, hbc_stats.mism);
    fa_write_stderr(buf, strlen(buf));
}

typedef struct { const char *name; size_t size; uint64_t print[3]; } FaHbcCode;
enum { HBC_SUM, HBC_SUM_SLOTS, HBC_SUBSCRIPT, HBC_GET_INV, HBC_EXTERNAL, HBC_LP_HOOK, HBC_LP_INIT, HBC_HUB_HOOK, HBC_CODE };
static const FaHbcCode hbc_code[HBC_CODE] = {
    { "_ZNK6Entity9sumCountsER7FlatMapI13IDWithQualityI2IDI13ItemPrototypetEEjSt4lessIvEE9NamedBoolI29IncludeExternalInventoriesTagE", 0x144,
      { UINT64_C(0x53a0acaf6a4e01d8), UINT64_C(0xfa16126570881554), UINT64_C(0xfa0cac09185b1bcb) } },
    { "_ZNK9Inventory9sumCountsER7FlatMapI13IDWithQualityI2IDI13ItemPrototypetEEjSt4lessIvEE", 0xd7,
      { UINT64_C(0x5709ce9f887ac5e9), UINT64_C(0x5709ce9f887ac5e9), UINT64_C(0x5709ce9f887ac5e9) } },
    { "_ZN7FlatMapI13IDWithQualityI2IDI13ItemPrototypetEEjSt4lessIvEE17private_subscriptERKS4_", 0xf9,
      { UINT64_C(0x1d753f035a958b74), UINT64_C(0x1d753f035a958b74), UINT64_C(0x1d753f035a958b74) } },
    { "_ZN16SpacePlatformHub12getInventoryEh", 0x25,
      { UINT64_C(0x6d5205352d57d9f9), UINT64_C(0x6d5205352d57d9f9), UINT64_C(0x6d5205352d57d9f9) } },
    { "_ZNK16SpacePlatformHub19isExternalInventoryEPK9Inventory", 0x13,
      { UINT64_C(0x775216c311e39f0a), UINT64_C(0x775216c311e39f0a), UINT64_C(0x775216c311e39f0a) } },
    { "_ZN13LogisticPoint16postTransferHookERK16NotificationData", 0x1e2,
      { UINT64_C(0xaedbc8656270b66d), UINT64_C(0x292701e212015a98), UINT64_C(0x66c2821939689e89) } },
    { "_ZN13LogisticPoint12reInitSupplyEv", 0x14d,
      { UINT64_C(0x045c234fe66309a0), UINT64_C(0x00865ab7bbfd2d9d), UINT64_C(0xa443ad8d0190815d) } },
    { "_ZN16SpacePlatformHub16postTransferHookERK16NotificationData", 0x2cb,
      { UINT64_C(0x5564ffb779a68f4d), UINT64_C(0x42acb07d08d8d28a), UINT64_C(0x1370653bf7c81c36) } },
};

static int hub_counts_install(void) {
    FaBuild2128 build = fa_build_id_2128(exe_build_id, exe_build_id_valid);
    if (!sym_table || !build) return 0;
    uintptr_t at[HBC_CODE];
    for (size_t i = 0; i < HBC_CODE; i++) {
        const FaHbcCode *c = &hbc_code[i];
        at[i] = fa_symbol_at_size(c->name, c->size);
        if (!at[i] || !fa_code_matches_2128(build, (const uint8_t *)at[i], c->size, c->print[0], c->print[1], c->print[2])) return 0;
    }
    // Entity::orderDeconstruction refuses entities with the flag: mov 0x48(rdi), rax; testb $0x20, 0x329(rax)
    static const uint8_t fixed[7] = { 0xf6, 0x80, 0x29, 0x03, 0, 0, 0x20 };
    uintptr_t order = fa_symbol_at_size("_ZN6Entity19orderDeconstructionE7ForceIDP6Player", 0xd09);
    if (!order || memcmp((const void *)(order + 0x2b), fixed, sizeof(fixed))) return 0;
    hbc_sum_slots     = (void (*)(const uint8_t *, uint16_t, FaHbcMap *))at[HBC_SUM_SLOTS];
    hbc_subscript     = (uint32_t *(*)(FaHbcMap *, const FaHbcPair *))at[HBC_SUBSCRIPT];
    hbc_get_inventory = at[HBC_GET_INV];

    uint8_t *page = fa_rscan_alloc_near(at[HBC_SUM]);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    hbc_native = (FaHbcSum)rs_pc(&e);
    rs_bytes(&e, (const void *)at[HBC_SUM], 6); // push rbp; mov rsp, rbp; push r15
    rs_jmp_abs(&e, at[HBC_SUM] + 6);
    FaRsPatch patch = { at[HBC_SUM], rs_pc(&e), 6 };
    rs_jmp_abs(&e, (uintptr_t)&hub_counts_sum);
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) || !fa_rscan_patch_all(&patch, 1)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
