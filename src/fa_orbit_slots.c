// Linux 2.1.28 headless. Only getUsedSlotCount is pure. Leave the launch
// checks, including validation of the destination, in canLaunchMixedRocket.
enum { ORBIT_RECORDS = 640, ORBIT_BUCKETS = 16 };
typedef struct {
    const void *point;
    size_t bytes[3];
    uint32_t slots;
    uint8_t records[ORBIT_RECORDS * 8];
} OrbitEntry;
typedef uint32_t (*OrbitCount)(const uint8_t *, uintptr_t, uintptr_t);
static OrbitCount orbit_native;
static int cfg_orbit_slots, orbit_active;
static struct {
    unsigned long updates, hits, misses, bypass, checks, mismatch;
} orbit_stats;
#define ORBIT_INC(field) __atomic_fetch_add(&orbit_stats.field, 1UL, __ATOMIC_RELAXED)

// An update has a fixed item prototype table. Expire every entry before
// each update, even on reload at the same tick with reused addresses.
// Only one thread may own scratch. Other threads use native counts.
// No allocation, stack-sized copies or waiting in the hook.
// The error of a script in an event of the update leaves it past orbit_leave.
// An update never runs inside of another one, so the next one starts over.
static OrbitEntry orbit_cache[ORBIT_BUCKETS][2];
static unsigned char orbit_busy;
static __thread int orbit_owner;

static void orbit_enter(void) {
    if (!orbit_owner && __atomic_test_and_set(&orbit_busy, __ATOMIC_ACQUIRE)) return;
    orbit_owner = 1;
    for (unsigned i = 0; i < ORBIT_BUCKETS; ++i) {
        orbit_cache[i][0].point = NULL;
        orbit_cache[i][1].point = NULL;
    }
    if (cfg_stats >= 2) ORBIT_INC(updates);
}

static void orbit_leave(void) {
    if (!orbit_owner) return;
    orbit_owner = 0;
    __atomic_clear(&orbit_busy, __ATOMIC_RELEASE);
}

static uint32_t orbit_count(const uint8_t *point, uintptr_t first, uintptr_t last) {
    if (!orbit_owner) return orbit_native(point, first, last);
    uintptr_t ranges[3][2];
    memcpy(ranges[0], point + 0x188, 16);
    memcpy(ranges[1], point + 0x1a0, 16);
    ranges[2][0] = first;
    ranges[2][1] = last;
    size_t bytes[3], total = 0;
    for (unsigned i = 0; i < 3; ++i) {
        size_t n = ranges[i][1] - ranges[i][0];
        if (n > ORBIT_RECORDS * 8 - total || n % 8) goto bypass;
        bytes[i] = n;
        total += n;
    }
    if (total < 8 * 8) goto bypass;

    uintptr_t key = (uintptr_t)point;
    unsigned bucket = ((key >> 6) ^ (key >> 13)) % ORBIT_BUCKETS;
    OrbitEntry *entry = &orbit_cache[bucket][first != last];
    if (entry->point == point && !memcmp(entry->bytes, bytes, sizeof(bytes))) {
        size_t offset = 0;
        for (unsigned i = 0; i < 3; ++i) {
            if (bytes[i] && memcmp(entry->records + offset, (const void *)ranges[i][0], bytes[i]))
                goto miss;
            offset += bytes[i];
        }
        if (cfg_stats >= 2) ORBIT_INC(hits);
        if (cfg_orbit_slots == 1) return entry->slots;
        uint32_t actual = orbit_native(point, first, last);
        ORBIT_INC(checks);
        if (actual != entry->slots) ORBIT_INC(mismatch);
        return actual;
    }
miss:
    if (cfg_stats >= 2) ORBIT_INC(misses);
    entry->slots = orbit_native(point, first, last);
    entry->point = point;
    memcpy(entry->bytes, bytes, sizeof(bytes));
    size_t offset = 0;
    for (unsigned i = 0; i < 3; ++i) {
        if (bytes[i]) memcpy(entry->records + offset, (const void *)ranges[i][0], bytes[i]);
        offset += bytes[i];
    }
    return entry->slots;
bypass:
    if (cfg_stats >= 2) ORBIT_INC(bypass);
    return orbit_native(point, first, last);
}
#undef ORBIT_INC

static void orbit_report(void) {
    char buf[256];
#define ORBIT_GET(field) __atomic_load_n(&orbit_stats.field, __ATOMIC_RELAXED)
    snprintf(buf, sizeof(buf),
        "[FA ORBIT_SLOTS] mode=%d on=%d updates=%lu hits=%lu misses=%lu bypass=%lu checks=%lu mism=%lu\n",
        cfg_orbit_slots, orbit_active, ORBIT_GET(updates), ORBIT_GET(hits), ORBIT_GET(misses),
        ORBIT_GET(bypass), ORBIT_GET(checks), ORBIT_GET(mismatch));
#undef ORBIT_GET
    fa_write_stderr(buf, strlen(buf));
}

static int orbit_install(void) {
    FaBuild2128 build = fa_build_id_2128(exe_build_id, exe_build_id_valid);
    if (!sym_table || !build) return 0;
    uintptr_t update = fa_symbol_at_size("_ZN16OrbitalLogistics6updateEv", 0x4302);
    uintptr_t launch = fa_symbol_at_size("_ZN16OrbitalLogistics20canLaunchMixedRocketERK10RocketSilo"
        "RK7FlatMapI13IDWithQualityI2IDI13ItemPrototypetEEjSt4lessIvEERK13SpacePlatform", 0x5a6);
    uintptr_t count = fa_symbol_at_size("_ZN26SpacePlatformRequestsCache16getUsedSlotCountERK13LogisticPoint"
        "RK7FlatMapI13IDWithQualityI2IDI13ItemPrototypetEEjSt4lessIvEE", 0x6b0);
    if (!update || !launch || !count ||
        !fa_code_matches_2128(build, (const uint8_t *)update, 0x4302,
                              UINT64_C(0x47014e03a037ed4b), UINT64_C(0x14ad71174db341f8), UINT64_C(0x695b12e4663b54e6)) ||
        !fa_code_matches_2128(build, (const uint8_t *)launch, 0x5a6,
                              UINT64_C(0x9ef969f8d61ca4c5), UINT64_C(0x75434b031c284e68), UINT64_C(0x470fcebca7ea5c68)) ||
        !fa_code_matches_2128(build, (const uint8_t *)count, 0x6b0,
                              UINT64_C(0xefe1543edc1d46fd), UINT64_C(0xca2e039633271c59), UINT64_C(0x0196ccebe42a7eb7)) ||
        !fa_call_matches((const uint8_t *)launch + 0x2fc, count) ||
        !fa_call_matches((const uint8_t *)launch + 0x326, count)) return 0;

    uint8_t *page = fa_rscan_alloc_near(update);
    if (!page) return 0;
    orbit_native = (OrbitCount)count;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patches[4];
    // SysV void update(this). Replay push rbp / mov rbp,rsp / push r15.
    // Saving this supplies the last eight bytes of call alignment.
    patches[0] = (FaRsPatch){update, rs_pc(&e), 6};
    rs_bytes(&e, (const void *)update, 6);
    rs_u8(&e, 0x57);
    rs_call_fn(&e, (uintptr_t)orbit_enter);
    rs_u8(&e, 0x5f);
    rs_jmp_abs(&e, update + 6);
    // Single normal exit, immediately before add rsp,0x198.
    uintptr_t exit_site = update + 0x3f7a;
    patches[1] = (FaRsPatch){exit_site, rs_pc(&e), 7};
    rs_call_fn(&e, (uintptr_t)orbit_leave);
    rs_bytes(&e, (const void *)exit_site, 7);
    rs_jmp_abs(&e, exit_site + 7);
    const uintptr_t calls[] = {launch + 0x2fc, launch + 0x326};
    for (unsigned i = 0; i < 2; ++i) {
        patches[2+i] = (FaRsPatch){calls[i], rs_pc(&e), 5};
        rs_call_fn(&e, (uintptr_t)orbit_count);
        rs_jmp_abs(&e, calls[i] + 5);
    }
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) ||
        !fa_rscan_patch_all(patches, 4)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
