// FA_CRAFT_FLOW. Both ItemStack::remove and ProductionHelper::giveProducts
// look up the double for (item, quality) in a sorted FlatMap. Let the caller
// perform every original addition, even on consecutive crafts in one tick.
static int cfg_craft_flow, craft_flow_active;
static struct { unsigned long hits, misses, checks, mism; } cflow_stats;
static uint16_t cflow_hints[4096] __attribute__((aligned(64)));
typedef uint8_t *(*CraftFlowLookup)(uint8_t *map, const uint8_t *key);
static CraftFlowLookup cflow_native;

#define CFLOW_INC(f) __atomic_fetch_add(&cflow_stats.f, 1UL, __ATOMIC_RELAXED)

static inline __attribute__((always_inline)) uint8_t *cflow_lookup(
        uint8_t *map, const uint8_t *key, int shadow, int stats) {
    // IDWithQuality has one padding byte. The native comparator uses only
    // the 16-bit item and the 8-bit quality. Each pair spans 16 bytes.
    uint32_t id = cmid_ld_u16(key), q = key[2];
    unsigned bucket = (id ^ (q * 4051U) ^ ((uintptr_t)map >> 3)) & 4095U;
    uint16_t *hint = &cflow_hints[bucket];
    size_t off = 16U * __atomic_load_n(hint, __ATOMIC_RELAXED);
    uintptr_t begin = cmid_ld_ptr(map), end = cmid_ld_ptr(map + 8);
    uintptr_t predicted = 0;
    // Never retain an iterator. Erasure, insertion, a new surface, address
    // reuse or an unrelated thread can at worst give us the wrong index.
    if (end > begin && end - begin >= off + 16U &&
        (cmid_ld_u32((const uint8_t *)(begin + off)) & 0x00ffffffU) == (id | (q << 16))) {
        if (stats) CFLOW_INC(hits);
        predicted = begin + off + 8U;
        if (!shadow) return (uint8_t *)predicted;
    } else if (stats) {
        CFLOW_INC(misses);
    }

    // Only Factorio inserts. Re-read the vector AFTER a possible allocation.
    uint8_t *value = cflow_native(map, key);
    if (shadow && predicted) {
        CFLOW_INC(checks);
        if (predicted != (uintptr_t)value) CFLOW_INC(mism);
    }
    uintptr_t delta = (uintptr_t)value - cmid_ld_ptr(map) - 8U;
    if (delta / 16U <= UINT16_MAX)
        __atomic_store_n(hint, (uint16_t)(delta / 16U), __ATOMIC_RELAXED);
    return value;
}
#undef CFLOW_INC

static uint8_t *cflow_live(uint8_t *map, const uint8_t *key) {
    return cflow_lookup(map, key, 0, 0);
}
static uint8_t *cflow_count(uint8_t *map, const uint8_t *key) {
    return cflow_lookup(map, key, 0, 1);
}
static uint8_t *cflow_shadow(uint8_t *map, const uint8_t *key) {
    return cflow_lookup(map, key, 1, 1);
}

static int fa_craft_flow_install(void) {
    FaBuild2128 build = fa_build_id_2128(exe_build_id, exe_build_id_valid);
    uintptr_t fn = fa_symbol_at_size(
        "_ZN7FlatMapI13IDWithQualityI2IDI13ItemPrototypetEEdSt4lessIvEE17private_subscriptERKS4_",
        0x100);
    // Identical function body (including the insertion call) in all three builds.
    if (!build || !fn || fa_code_fingerprint((const uint8_t *)fn, 0x100) !=
                          UINT64_C(0x73b418446fc5f372)) return 0;

    uint8_t *page = fa_rscan_alloc_near(fn);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patch = { fn, rs_pc(&e), 7 };
    CraftFlowLookup lookup = cfg_craft_flow == 2 ? cflow_shadow :
                             cfg_stats >= 2 ? cflow_count : cflow_live;
    rs_jmp_abs(&e, (uintptr_t)lookup);
    rs_align16(&e);
    cflow_native = (CraftFlowLookup)rs_pc(&e);
    // Replay push rbp / mov rbp,rsp / push r14 / push rbx. No RIP operands.
    rs_bytes(&e, (const void *)fn, patch.len);
    rs_jmp_abs(&e, fn + patch.len);
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) ||
        !fa_rscan_patch_all(&patch, 1)) {
        cflow_native = NULL;
        munmap(page, 4096);
        return 0;
    }
    return 1;
}

static void fa_craft_flow_report(void) {
    char buf[192];
#define CFLOW_GET(f) __atomic_load_n(&cflow_stats.f, __ATOMIC_RELAXED)
    int n = snprintf(buf, sizeof(buf),
        "[FA CRAFT_FLOW] mode=%d on=%d hits=%lu misses=%lu checks=%lu mism=%lu\n",
        cfg_craft_flow, craft_flow_active, CFLOW_GET(hits), CFLOW_GET(misses),
        CFLOW_GET(checks), CFLOW_GET(mism));
#undef CFLOW_GET
    fa_write_stderr_sn(buf, sizeof(buf), n);
}
