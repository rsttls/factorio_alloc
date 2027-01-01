// FA_CRAFT_ITEMS. Shorten the read-only ProductionHelper checks between
// crafts. Never retain their answers across mutations, even within a tick.
static int cfg_craft_items, craft_items_active;
enum { CI_NATIVE = 0, CI_OK = 1, CI_OUTPUT_FULL = 6, CI_MISSING = 8 };
typedef uint8_t (*CraftTakeFn)(const uint8_t *, const void *, const uint8_t *, uint32_t);
typedef uint8_t (*CraftGiveFn)(const uint8_t *, const uint8_t *, const uint8_t *);
static CraftTakeFn citems_orig_take;
static CraftGiveFn citems_orig_give;
static struct { unsigned long take, give, missing, full, fallback, checks, mism; } citems_stats;
#define CI_INC(k) __atomic_fetch_add(&citems_stats.k, 1UL, __ATOMIC_RELAXED)

// Native takes the minimum of the low 16 bits of each count using
// unsigned 16-bit comparisons. Do not iterate the vector's full capacity.
static inline unsigned ci_slots(const uint8_t *count, const uint8_t *size) {
    unsigned n = cmid_ld_u16(count), slots = cmid_ld_u16(size);
    return n < slots ? n : slots;
}

static inline __attribute__((always_inline)) uint8_t ci_take(
        const uint8_t *inv, const void *fluids, const uint8_t *rec, uint8_t quality) {
    if (fluids && cmid_ld_ptr(rec + 0x200) != cmid_ld_ptr(rec + 0x208)) return CI_NATIVE;
    uintptr_t begin = cmid_ld_ptr(rec + 0x1e8), end = cmid_ld_ptr(rec + 0x1f0);
    if (begin == end) return CI_OK;
    unsigned n = ci_slots(rec + 0x390, inv + 0x10);
    if (end < begin || end - begin < n * 0x48U) return CI_NATIVE;
    const uint8_t *stack = (const uint8_t *)cmid_ld_ptr(inv + 8);
    const uint8_t *in = (const uint8_t *)begin;
    for (unsigned i = 0; i < n; ++i, in += 0x48, stack += 24) {
        if (cmid_ld_u16(stack + 4) != cmid_ld_u16(in + 8) ||
            cmid_ld_u32(stack) < cmid_ld_u16(in + 0x18)) return CI_MISSING;
        // A nonzero quality change or quality minimum walks prototype chains.
        if (in[0x40] || in[0x20]) return CI_NATIVE;
        if (stack[6] != quality) return CI_MISSING;
    }
    return CI_OK;
}

static inline __attribute__((always_inline)) uint8_t ci_give(
        const uint8_t *m, const uint8_t *rec, const uint8_t *params) {
    if (cmid_ld_ptr(rec + 0x248) != cmid_ld_ptr(rec + 0x250)) return CI_NATIVE;
    uintptr_t begin = cmid_ld_ptr(rec + 0x230), end = cmid_ld_ptr(rec + 0x238);
    if (begin == end) return CI_OK;
    unsigned n = ci_slots(rec + 0x388, m + 0x180);
    if (end < begin || end - begin < n * 0x78U) return CI_NATIVE;
    const uint8_t *stack = (const uint8_t *)cmid_ld_ptr(m + 0x178);
    const uint8_t *out = (const uint8_t *)begin;
    for (unsigned i = 0; i < n; ++i, out += 0x78, stack += 24) {
        uint16_t id = cmid_ld_u16(stack + 4);
        // Empty slots succeed before productQualityToGive or any spoil checks.
        if (!id) continue;
        if (out[0x50] || out[0x70] || cmid_ld_ptr(stack + 8)) return CI_NATIVE;
        uint16_t product = cmid_ld_u16(out + 0x28);
        const uint8_t *vec = (const uint8_t *)fa_item_list_obj_addr;
        uintptr_t items = cmid_ld_ptr(vec), limit = cmid_ld_ptr(vec + 8);
        if (!product || !items || limit <= items || product >= (limit - items) / 8U)
            return CI_NATIVE;
        const uint8_t *proto = (const uint8_t *)cmid_ld_ptr((const uint8_t *)items + 8U * product);
        if (!proto || cmid_ld_u64(proto + 0x408)) return CI_NATIVE;
        // With no change or clamp the quality has already been selected.
        if (id != product || stack[6] != params[out[0x71] == 1]) return CI_OUTPUT_FULL;
        unsigned count = cmid_ld_u16(out + 0x3a) + (cmid_ld_f32(out + 0x40) != 0.0f);
        unsigned size = stack[7] == 0xff ? cmid_ld_u32(proto + 0x404) : stack[7];
        // Preserve the game's unsigned addition and oversized single-product rule.
        if (cmid_ld_u32(stack) + count > (size > count ? size : count)) return CI_OUTPUT_FULL;
    }
    return CI_OK;
}

static inline void ci_record(uint8_t answer, int output) {
    if (!answer) { CI_INC(fallback); return; }
    if (output) CI_INC(give);
    else CI_INC(take);
    if (answer == CI_MISSING) CI_INC(missing);
    if (answer == CI_OUTPUT_FULL) CI_INC(full);
}

static inline uint8_t ci_compare(uint8_t answer, uint8_t native) {
    if (answer) {
        CI_INC(checks);
        if (answer != native) CI_INC(mism);
    }
    return native;
}

static uint8_t citems_take(const uint8_t *inv, const void *fluids,
                           const uint8_t *rec, uint32_t q) {
    uint8_t answer = ci_take(inv, fluids, rec, (uint8_t)q);
    return answer ? answer : citems_orig_take(inv, fluids, rec, q);
}

static uint8_t citems_give(const uint8_t *m, const uint8_t *rec, const uint8_t *params) {
    uint8_t answer = ci_give(m, rec, params);
    return answer ? answer : citems_orig_give(m, rec, params);
}

// Keep counter writes and shadow calls out of the live loops. In particular
// the normal success path does not need to spill arguments for a second call.
static uint8_t citems_diag_take(const uint8_t *inv, const void *fluids,
                                const uint8_t *rec, uint32_t q) {
    uint8_t answer = ci_take(inv, fluids, rec, (uint8_t)q);
    ci_record(answer, 0);
    if (cfg_craft_items == 2) return ci_compare(answer, citems_orig_take(inv, fluids, rec, q));
    return answer ? answer : citems_orig_take(inv, fluids, rec, q);
}

static uint8_t citems_diag_give(const uint8_t *m, const uint8_t *rec, const uint8_t *params) {
    uint8_t answer = ci_give(m, rec, params);
    ci_record(answer, 1);
    if (cfg_craft_items == 2) return ci_compare(answer, citems_orig_give(m, rec, params));
    return answer ? answer : citems_orig_give(m, rec, params);
}
#undef CI_INC

static void fa_craft_items_report(void) {
    char buf[256];
#define CI_GET(k) __atomic_load_n(&citems_stats.k, __ATOMIC_RELAXED)
    int n = snprintf(buf, sizeof(buf),
        "[FA CRAFT_ITEMS] mode=%d on=%d take=%lu give=%lu missing=%lu full=%lu "
        "fallback=%lu checks=%lu mism=%lu\n",
        cfg_craft_items, craft_items_active, CI_GET(take), CI_GET(give), CI_GET(missing),
        CI_GET(full), CI_GET(fallback), CI_GET(checks), CI_GET(mism));
#undef CI_GET
    fa_write_stderr_sn(buf, sizeof(buf), n);
}

static int fa_craft_items_install(void) {
#ifdef __FAST_MATH__
    return 0;
#endif
    FaBuild2128 b = fa_build_id_2128(exe_build_id, exe_build_id_valid);
    if (!b || !fa_item_list_obj_addr) return 0;
    static const struct {
        const char *name;
        size_t len;
        uint64_t headless, steam, full;
    } methods[] = {
        { "_ZN16ProductionHelper18canTakeIngredientsERK9InventoryPK15FluidBoxManagerRK15RecipePrototype2IDI16QualityPrototypehE",
          0x162, 0xf31c35be507195ba, 0x4e9a1333904aef42, 0xd6be307a115971a2 },
        { "_ZN16ProductionHelper15canGiveProductsERK15CraftingMachineRK15RecipePrototypeRK22GiveProductsParameters",
          0x1c9, 0x93293a92f85962e5, 0x93293a92f85962e5, 0x93293a92f85962e5 },
        { "_ZN16ProductionHelper21canTakeItemIngredientERK9ItemStackRK23ItemIngredientPrototype2IDI16QualityPrototypehE",
          0xda, 0x9755e4eeb6d56901, 0x4d15ca2e44b5fa9d, 0x1a328e494b389042 },
        { "_ZN16ProductionHelper18canGiveItemProductERK9ItemStackRK20ItemProductPrototypeRK22GiveProductsParametersRK3MapRK9ForceData9NamedBoolI17EnableSpoilingTagE",
          0x36f, 0xbcadfdcfda082ced, 0x8f8692176cee823a, 0xbaac6776b70d38c5 },
        { "_ZNK20ItemProductPrototype20productQualityToGiveERK22GiveProductsParametersRK13IDIndexedDataIc2IDI16QualityPrototypehEE",
          0x190, 0x727950e3891db8ff, 0x003e46a2ba6e5620, 0x02bcd1bea58165d2 },
    };
    uintptr_t addr[sizeof(methods) / sizeof(methods[0])];
    for (unsigned i = 0; i < sizeof(addr) / sizeof(addr[0]); ++i) {
        addr[i] = fa_symbol_at_size(methods[i].name, methods[i].len);
        if (!addr[i] || !fa_code_matches_2128(b, (const uint8_t *)addr[i], methods[i].len,
                methods[i].headless, methods[i].steam, methods[i].full)) return 0;
    }
    if (!fa_call_matches((const uint8_t *)addr[0] + 0x5d, addr[2]) ||
        !fa_call_matches((const uint8_t *)addr[1] + 0xcf, addr[3]) ||
        !fa_call_matches((const uint8_t *)addr[3] + 0x49, addr[4])) return 0;

    uint8_t *page = fa_rscan_alloc_near(addr[0]);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patches[2];
    int diag = cfg_stats >= 2 || cfg_craft_items == 2;
    CraftTakeFn take = diag ? citems_diag_take : citems_take;
    CraftGiveFn give = diag ? citems_diag_give : citems_give;
    for (unsigned i = 0; i < 2; ++i) {
        rs_align16(&e);
        patches[i] = (FaRsPatch){ addr[i], rs_pc(&e), 6 };
        rs_jmp_abs(&e, i ? (uintptr_t)give : (uintptr_t)take);
        rs_align16(&e);
        if (i) citems_orig_give = (CraftGiveFn)rs_pc(&e);
        else citems_orig_take = (CraftTakeFn)rs_pc(&e);
        // Both start with push rbp / mov rbp,rsp / push r15.
        rs_bytes(&e, (const void *)addr[i], 6);
        rs_jmp_abs(&e, addr[i] + 6);
    }
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) ||
        !fa_rscan_patch_all(patches, 2)) {
        citems_orig_take = NULL;
        citems_orig_give = NULL;
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
