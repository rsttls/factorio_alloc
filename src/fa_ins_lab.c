// FA_INS_LAB: prove a single failed belt pickup at the inserter's real turn.
// No cross-visit cache. The same lab or line can change again this tick.
enum { EOL_INS_LAB = -1, IL_MAX_INPUTS = 64, IL_CONNECTOR = 0xd8, IL_STRIDE = 0x28 };

static struct {
    unsigned long visits, candidates, skipped, writes, checks, mism;
    unsigned bad;
} ins_lab_stats;

// Verify before any detours (including TL_SEEK) can change Inserter::update.
static int fa_ins_lab_verify(void) {
    FaBuild2128 build = fa_build_id_2128(exe_build_id, exe_build_id_valid);
    if (!build || !fa_ins_st.valid || !ins_lab_vtable || !fa_item_list_obj_addr ||
        !fa_cb_skip.elec_es_vtable || !fa_dyn.vt_tbelt || !fa_dyn.vt_tline ||
        fa_dyn.belt_left_off != IL_CONNECTOR || fa_dyn.belt_right_off != IL_CONNECTOR + IL_STRIDE)
        return 0;
    static const struct {
        const char *name;
        size_t len;
        uint64_t headless, steam, full;
    } methods[] = {
        { "_ZN8Inserter6updateEv", 0x2f66,
          0x43bc2693d5c82a3a, 0x77e6b7eddb71de00, 0x6b617429a56c19b6 },
        { "_ZN8Inserter15tryToGetToSleepEbb", 0x805,
          0xad791d9cebf4ea84, 0xac4db183c7b7bcaa, 0xfad0798524a55605 },
        { "_ZN8Inserter10moveHandToERK18InserterHandTarget", 0xc8b,
          0x05d982f2fb2eb0d2, 0xfe91a5e4ccf1f387, 0x2d6384378efaacaa },
        { "_ZN10DropTarget13tryFindTargetER15EntityWithOwnerRK11MapPosition", 0x1b0,
          0x4aa3ad2049f433e4, 0xff304f57e1cf63e5, 0xff304f57e1cf63e5 },
        { "_ZNK8Inserter13matchesFilterE13IDWithQualityI2IDI13ItemPrototypetEE", 0xf5,
          0x545366ee400a7178, 0x140fc29dc58c11c7, 0x6dbd00405ba2f244 },
        { "_ZNK24TransportBeltConnectable27getPickupOrderSpecificationERK12TilePosition17TransportLineSide", 0x15,
          0xa59b3706dd85fd9a, 0xa59b3706dd85fd9a, 0xa59b3706dd85fd9a },
        { "_ZN24TransportBeltConnectable16getTransportLineEh", 0xc3,
          0x53a7e55f5f43b176, 0xe6af290653c6844e, 0x70d8c6c9b3acab22 },
        { "_ZNK3Lab18isFullForInsertersEv", 0xfc,
          0x3a00911c675c7aeb, 0x783c56f77b1d125b, 0xd4f5532d79630c26 },
        { "_ZNK3Lab9canInsertE13CanInsertData", 0x22a,
          0x0be7e7e73a21e61f, 0xf599bb4ba8539bbf, 0x4e429a28900a5b19 },
    };
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); ++i) {
        uintptr_t addr = fa_symbol_at_size(methods[i].name, methods[i].len);
        if (!addr || (!i && addr != fa_eol_syms.inserter_upd) ||
            !fa_code_matches_2128(build, (const uint8_t *)addr, methods[i].len,
                                  methods[i].headless, methods[i].steam, methods[i].full))
            return 0;
    }
    return 1;
}

static inline const uint8_t *il_ptr(const uint8_t *p) {
    return (const uint8_t *)insm_ld_ptr(p);
}

// Live research and cached overload multiplier. Zero is also the fail-closed
// result for an unrecognized layout or an unusable limit.
static uint32_t il_limit(const uint8_t *lab, uint16_t id) {
    const uint8_t *vec = (const uint8_t *)fa_item_list_obj_addr;
    uintptr_t begin = insm_ld_ptr(vec), end = insm_ld_ptr(vec + 8);
    if (!begin || end < begin || id >= (end - begin) / 8) return 0;
    const uint8_t *item = il_ptr((const uint8_t *)begin + 8U * id);
    if (!item) return 0;
    if (item[0x400] & 0x80) return 1;

    const uint8_t *tech = il_ptr(lab + 0xe0);
    uint32_t amount = 1;
    if (tech) {
        begin = insm_ld_ptr(tech + 0x210);
        end = insm_ld_ptr(tech + 0x218);
        if (end < begin || end - begin > 24U * IL_MAX_INPUTS || (end - begin) % 24 ||
            (!begin && end)) return 0;
        for (uintptr_t p = begin; p < end; p += 24) {
            if (insm_ld_u16((const uint8_t *)p) == id) {
                amount = insm_ld_u16((const uint8_t *)p + 16);
                break;
            }
        }
    }
    uint64_t limit = (uint64_t)amount * insm_ld_u32(lab + 0x100);
    return limit <= UINT32_MAX ? (uint32_t)limit : 0;
}

// A slot below its limit proves isFullForInserters() false regardless
// of the lab energy source. Separately prove canInsert(automated, !onWay)
// false for every offered pack. Unknown IDs can take a module/fuel path.
static int il_denied(const uint8_t *lab, uint32_t packs[2]) {
    const uint8_t *proto = il_ptr(lab + 0x48), *data = il_ptr(lab + 0x128);
    if (!proto || !data) return 0;
    uintptr_t begin = insm_ld_ptr(proto + 0x820), end = insm_ld_ptr(proto + 0x828);
    unsigned slots = insm_ld_u16(lab + 0x130);
    if (!begin || end <= begin || slots > IL_MAX_INPUTS ||
        end - begin > slots * 16U || (end - begin) % 16) return 0;
    int space = 0;
    for (uintptr_t p = begin; p < end; p += 16, data += 24) {
        uint16_t id = insm_ld_u16((const uint8_t *)p);
        if (!id) return 0;
        int a = (uint16_t)packs[0] == id, b = (uint16_t)packs[1] == id;
        if (space && !a && !b) continue;
        uint16_t held = insm_ld_u16(data + 4);
        if (!held) {
            if (a || b) return 0;
            space = 1;
        } else if (held == id) {
            uint32_t limit = il_limit(lab, id);
            if (!limit) return 0;
            if (insm_ld_u32(data) < limit) {
                if ((a && data[6] == packs[0] >> 16) || (b && data[6] == packs[1] >> 16))
                    return 0;
                space = 1;
            }
        }
        // Native looks up the first matching slot.
        if (a) packs[0] = 0;
        if (b) packs[1] = 0;
        if (space && !packs[0] && !packs[1]) return 1;
    }
    return 0;
}

// Walk every reachable record in [lo, hi), including wrapped deques and
// zero gaps. One ordinary ID+quality per lane keeps the denial proof small.
static int il_scan(const uint8_t *r, const uint8_t *line, uint32_t count, uint32_t *pack) {
    const uint8_t *data = il_ptr(line + 0x50);
    uint32_t cap = insm_ld_u32(line + 0x58), head = insm_ld_u32(line + 0x5c);
    uint32_t pos = insm_ld_u32(line + 0x38);
    uint32_t lo = insm_ld_u32(r + 0x18), hi = insm_ld_u32(r + 0x1c);
    if (!data || count > 512 || count > cap || cap > INT32_MAX || head >= cap ||
        lo >= hi || hi > INT32_MAX || pos > INT32_MAX) return 0;
    for (uint32_t i = 0; i < count && pos < hi; ++i) {
        const uint8_t *item = data + (size_t)head * 32;
        if (pos >= lo) {
            uint32_t key = insm_ld_u32(item + 12) & 0xffffffU;
            if (!(uint16_t)key || insm_ld_ptr(item + 16) || (*pack && *pack != key)) return 0;
            *pack = key;
        }
        if (i + 1 == count) break;
        uint32_t gap = insm_ld_u32(item);
        if (gap > INT32_MAX - pos) return 0;
        pos += gap;
        if (++head == cap) head = 0;
    }
    return 1;
}

typedef struct {
    uint8_t *belt;
    const uint8_t *lab, *energy, *line[2];
    uint64_t tick;
    unsigned lanes, first;
} InsLabPlan;

static __attribute__((noinline)) int il_predict(uint8_t *e, InsLabPlan *p) {
    // Caller checked pickup, scan mode, belt, both lanes, no special
    // entry or previous valid target. Exclude partial stacks and motion.
    if (insm_ld_u32(e + 0x150) || insm_ld_u16(e + 0x154) || !e[0x21a] ||
        e[0x1b9] || insm_ld_u64(e + 0x1bc) != UINT32_MAX ||
        insm_ld_u32(e + 0x248) != insm_ld_u32(e + 0x2b8) ||
        insm_ld_u64(e + 0x250) != insm_ld_u64(e + 0x2b0) ||
        !insm_f64_finite(insm_ld_f64(e + 0x250))) return 0;
    p->lab = il_ptr(e + 0x1d0);
    if (!p->lab || insm_ld_ptr(p->lab) != ins_lab_vtable) return 0;
    p->belt = (uint8_t *)insm_ld_ptr(e + 0x198);
    p->energy = il_ptr(e + 0x258);
    const uint8_t *cb = il_ptr(e + 0x260), *proto = il_ptr(e + 0x48), *map = il_ptr(e + 0x78);
    if (!p->belt || insm_ld_ptr(p->belt) != fa_dyn.vt_tbelt || !proto || !map ||
        (cb && cb[0x1f9] == 1) || !p->energy || insm_ld_ptr(p->energy) != fa_cb_skip.elec_es_vtable ||
        p->energy[0x10] != 1 || !(insm_ld_f64(p->energy + 0x20) >= 1e-5)) return 0;

    // An empty whitelist can put the inserter to sleep before checking
    // lines. Otherwise filters can only remove candidates from our proof.
    unsigned nf = proto[0x73b];
    if (nf > 5) return 0;
    if (nf && (insm_ld_u16(e + 0x1c4) & 0x102) == 0x102) {
        unsigned i = 0;
        while (i < nf && !insm_ld_u16(e + 0x268 + 4 * i)) ++i;
        if (i == nf) return 0;
    }

    p->lanes = 0;
    p->first = e[0x1b8] != 0; // getPickupOrderSpecification: 0x0201 or 0x0102
    uint32_t packs[2] = {0, 0};
    int awake = 0;
    for (unsigned i = 0; i < 2; ++i) {
        const uint8_t *r = p->belt + IL_CONNECTOR + i * IL_STRIDE;
        const uint8_t *line = p->line[i] = il_ptr(r + 16);
        if (!line || insm_ld_ptr(line) != fa_dyn.vt_tline) return 0;
        if (il_ptr(line + 0x18) != line + 0x18) awake = 1;
        uint32_t count = insm_ld_u32(line + 0x60);
        if (!count) continue;
        // A sentinel would activate the line via a native callback.
        if (insm_ld_u64(r + 8) == UINT64_MAX || !il_scan(r, line, count, &packs[i])) return 0;
        p->lanes |= 1U << i;
    }
    // With a reachable item, tryToGetToSleep(true,true) must encounter
    // a non-self link before registering any wake nodes.
    if (!awake || !(packs[0] | packs[1]) || !il_denied(p->lab, packs)) return 0;
    p->tick = insm_ld_u64(map + 0x190);
    return p->tick != UINT64_MAX;
}

// Selection touches every enabled nonempty connector, even if none of
// its items are in reach. No writes until both lanes have been proved.
static inline void il_touch(uint8_t *belt, const InsLabPlan *p) {
    for (unsigned j = 0; j < 2; ++j) {
        unsigned i = p->first ^ j;
        if (p->lanes & (1U << i))
            insm_st_u64(belt + IL_CONNECTOR + i * IL_STRIDE + 8, p->tick);
    }
}

static __attribute__((noinline)) void il_shadow(uint8_t *e, void **it, eol_ent_upd_fn upd,
                                                 const InsLabPlan *p) {
    uint8_t entity[0x2c0], energy[40], belt[0x128], lab[0x1a8], lines[2][0x68];
    uint8_t stacks[IL_MAX_INPUTS * 24];
    void *next = *it;
    size_t bytes = 24U * insm_ld_u16(p->lab + 0x130);
    memcpy(entity, e, sizeof(entity));
    memcpy(energy, p->energy, sizeof(energy));
    memcpy(lab, p->lab, sizeof(lab));
    memcpy(stacks, il_ptr(p->lab + 0x128), bytes);
    memcpy(belt, p->belt, sizeof(belt));
    il_touch(belt, p);
    for (unsigned i = 0; i < 2; ++i) memcpy(lines[i], p->line[i], sizeof(lines[i]));

    upd(e);
    ++ins_lab_stats.checks;
    // Stop following stale pointers if an owning object changed.
    unsigned bad = 0;
    if (*it != next) bad |= 1;
    if (memcmp(entity, e, sizeof(entity))) bad |= 2;
    else {
        if (memcmp(energy, p->energy, sizeof(energy))) bad |= 4;
        if (memcmp(lab, p->lab, sizeof(lab))) bad |= 8;
        else if (memcmp(stacks, il_ptr(p->lab + 0x128), bytes)) bad |= 16;
        if (memcmp(belt, p->belt, sizeof(belt))) bad |= 32;
        else for (unsigned i = 0; i < 2; ++i)
            if (memcmp(lines[i], p->line[i], sizeof(lines[i]))) bad |= 64U << i;
    }
    ins_lab_stats.bad |= bad;
    ins_lab_stats.mism += bad != 0;
}

static inline void fa_ins_lab_update(uint8_t *e, void **it, eol_ent_upd_fn upd) {
    InsLabPlan p;
    if (cfg_stats >= 2) ++ins_lab_stats.visits;
    if ((insm_ld_u16(e + 0x1c4) & 0xc0dc) != 0x94 || !il_predict(e, &p)) {
        upd(e);
        return;
    }
    if (cfg_stats >= 2) ++ins_lab_stats.candidates;
    if (cfg_ins_lab == 2) {
        il_shadow(e, it, upd, &p);
        return;
    }
    il_touch(p.belt, &p);
    if (cfg_stats >= 2) {
        ++ins_lab_stats.skipped;
        ins_lab_stats.writes += p.lanes == 3 ? 2 : 1;
    }
}

static void fa_ins_lab_report(void) {
    char buf[320];
    int n = snprintf(buf, sizeof(buf),
        "[FA INS_LAB] mode=%d valid=%d on=%d visits=%lu candidates=%lu skipped=%lu "
        "writes=%lu checks=%lu mism=%lu bad=0x%x\n",
        cfg_ins_lab, ins_lab_valid, ins_lab_active, ins_lab_stats.visits,
        ins_lab_stats.candidates, ins_lab_stats.skipped, ins_lab_stats.writes,
        ins_lab_stats.checks, ins_lab_stats.mism, ins_lab_stats.bad);
    fa_write_stderr_sn(buf, sizeof(buf), n);
}
