// Included from fa_radar_scan.c. Only the choice of sector is cached.
// All requests, events and changes to the chart still happen in Radar::update.
#define FA_RQ_SET_BITS 4
#define FA_RQ_SETS (1U << FA_RQ_SET_BITS)
#define FA_RQ_WAYS 16

typedef struct {
    uint64_t tick[FA_RSCAN_MAX];  // indexed by native ring rank
    uint16_t rank[FA_RSCAN_MAX];  // min heap, then pending ranks
    int active;
} FaRqHeap;

typedef struct {
    uintptr_t chart, surface;     // identity only, never dereferenced
    uint64_t center, generation, used;
    int radius;
} FaRqKey;

typedef struct {
    FaRqKey keys[FA_RQ_SETS][FA_RQ_WAYS];
    FaRqHeap heaps[FA_RQ_SETS][FA_RQ_WAYS];
    uint64_t serial;
} FaRqCache;

typedef struct {
    uint64_t builds, hits, evictions, holes, refreshes, parked, restored;
    uint64_t checks, mismatches, unexpected, busy, rejected;
} FaRqStats;

static FaRqCache *rq_cache;
static FaRqStats rq_stats;
static uint64_t rq_generation;
static unsigned char rq_busy;
static int rq_disabled;

static inline int rq_before(const FaRqHeap *q, unsigned a, unsigned b) {
    return q->tick[a] < q->tick[b] || (q->tick[a] == q->tick[b] && a < b);
}

static inline void rq_sink(FaRqHeap *q, int i) {
    uint16_t rank = q->rank[i];
    for (int c = 2*i + 1; c < q->active; c = 2*i + 1) {
        if (c + 1 < q->active && rq_before(q, q->rank[c+1], q->rank[c])) c++;
        if (!rq_before(q, q->rank[c], rank)) break;
        q->rank[i] = q->rank[c];
        i = c;
    }
    q->rank[i] = rank;
}

static inline int rq_pending(const uint64_t *bits, uint64_t words, uint64_t z) {
    return (z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL);
}

static inline const uint64_t *rq_cell(const uintptr_t *grid, int x, int y) {
    return *(const uint64_t *const *)(grid[x] + (uintptr_t)y * sizeof(uint64_t *));
}

// Every saved tick is a lower bound. On a hit, only the minimum needs a
// fresh timestamp. A current, non-pending minimum wins even with stale ties.
// No Chart storage survives a call. Rebuilds require a fully populated square,
// including pending cells, since a hole takes priority over *any* old tick.
static int rq_select(const uint8_t *chart, const uint8_t *radar, uint64_t center,
                     int r, const uintptr_t *grid, const uint64_t *ax, const uint64_t *ay,
                     const uint64_t *bits, uint64_t words, int32_t cx, int32_t cy,
                     uint64_t *result) {
    uint64_t generation = __atomic_load_n(&rq_generation, __ATOMIC_ACQUIRE);
    uintptr_t surface = (uintptr_t)fa_rscan_read_ptr_at(radar, fa_radar_scan.ent_surf_off);
    uint64_t hash = center ^ ((uintptr_t)chart >> 3) ^ (uint64_t)r;
    unsigned set = ((hash ^ (hash >> 29)) * 0x9e3779b97f4a7c15ULL) >> (64 - FA_RQ_SET_BITS);
    FaRqKey *keys = rq_cache->keys[set];
    int way = 0, hit = 0;
    for (int w = 0; w < FA_RQ_WAYS; w++) {
        FaRqKey *k = &keys[w];
        if (k->generation == generation && k->radius == r && k->chart == (uintptr_t)chart &&
            k->surface == surface && k->center == center) {
            way = w;
            hit = 1;
            break;
        }
        if (!k->radius || k->generation != generation ||
            (keys[way].radius && keys[way].generation == generation && k->used < keys[way].used))
            way = w;
    }
    FaRqKey *key = &keys[way];
    FaRqHeap *q = &rq_cache->heaps[set][way];
    int n = (2*r + 1) * (2*r + 1);
    if (!hit) {
        if (key->radius && key->generation == generation) rq_stats.evictions++;
        key->radius = 0;
        for (int k = 0; k < n; k++) {
            uint16_t step = rscan_path_u16[k];
            const uint64_t *sc = rq_cell(grid, step & 255, step >> 8);
            if (!sc) {
                rq_stats.holes++;
                return 0;
            }
            q->tick[k] = *sc;
            q->rank[k] = (uint16_t)k;
        }
        q->active = n;
        for (int i = n/2 - 1; i >= 0; i--) rq_sink(q, i);
        *key = (FaRqKey){(uintptr_t)chart, surface, center, generation, 0, r};
        rq_stats.builds++;
    } else {
        rq_stats.hits++;
    }
    key->used = ++rq_cache->serial;

    // Restore cleared pending roots. Move an already checked pending rank
    // into the vacated slot as the heap grows into its parked suffix.
    for (int i = q->active; i < n; i++) {
        uint16_t k = q->rank[i], step = rscan_path_u16[k];
        int x = step & 255, y = step >> 8;
        if (rq_pending(bits, words, ax[x] | ay[y])) continue;
        const uint64_t *sc = rq_cell(grid, x, y);
        if (!sc || *sc < q->tick[k]) goto unexpected;
        q->tick[k] = *sc;
        int j = q->active++;
        q->rank[i] = q->rank[j];
        while (j > 0 && rq_before(q, k, q->rank[(j-1)/2])) {
            q->rank[j] = q->rank[(j-1)/2];
            j = (j-1)/2;
        }
        q->rank[j] = k;
        rq_stats.restored++;
    }
    *result = center;  // all pending, or all remaining ticks == UINT64_MAX
    while (q->active) {
        uint16_t k = q->rank[0], step = rscan_path_u16[k];
        int x = step & 255, y = step >> 8;
        if (rq_pending(bits, words, ax[x] | ay[y])) {
            q->rank[0] = q->rank[--q->active];
            q->rank[q->active] = k;
            rq_stats.parked++;
        } else {
            const uint64_t *sc = rq_cell(grid, x, y);
            if (!sc || *sc < q->tick[k]) goto unexpected;
            if (*sc == q->tick[k]) {
                if (*sc != UINT64_MAX)
                    *result = fa_rscan_pack_pos(cx + x - FA_RSCAN_M, cy + y - FA_RSCAN_M);
                break;
            }
            q->tick[k] = *sc;
            rq_stats.refreshes++;
        }
        if (q->active) rq_sink(q, 0);
    }
    return generation == __atomic_load_n(&rq_generation, __ATOMIC_ACQUIRE);

unexpected:
    // A decrease or removal without invalidation violates the cache contract.
    rq_stats.unexpected++;
    rq_disabled = 1;
    return 0;
}

__attribute__((target("bmi2")))
static FaRadarScanResult fa_rq_live(const uint8_t *chart, const uint8_t *radar,
                                    uint64_t center, int32_t r) {
    if (__atomic_test_and_set(&rq_busy, __ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&rq_stats.busy, 1ULL, __ATOMIC_RELAXED);
        return fa_rscan_columns_live(chart, radar, center, r);
    }
    uintptr_t grid[FA_RSCAN_D];
    uint64_t ax[FA_RSCAN_D], ay[FA_RSCAN_D], words;
    const uint64_t *bits;
    int l, h;
    int32_t cx, cy;
    FaRadarScanResult res = {0, 2};
    if (fa_rscan_prepare(chart, radar, center, r, grid, ax, ay, &bits, &words,
                         &l, &h, &cx, &cy, NULL)) {
        fa_rscan_fill_axes(cx, cy, l, h, ax, ay);
        uint64_t pos = 0;
        int ok = !rq_disabled && rq_select(chart, radar, center, r, grid, ax, ay,
                                           bits, words, cx, cy, &pos);
        if (ok && cfg_radar_queue == 1) {
            res = (FaRadarScanResult){pos, 0};
        } else {
            res = fa_rscan_columns_core(grid, ax, ay, bits, words, l, h, cx, cy, r, 0);
            if (ok) {
                rq_stats.checks++;
                if (res.kind != 0 || pos != res.pos) {
                    rq_stats.mismatches++;
                    rq_disabled = 1;
                }
            }
        }
    } else {
        rq_stats.rejected++;
    }
    __atomic_clear(&rq_busy, __ATOMIC_RELEASE);
    return res;
}

// Exact 2.1.28 Linux build only. Entry probes replay the frame prologue.
// processClearOrder is called even when there's no clear request, so probe
// only its taken body. copyFrom can reduce ticks, even on existing cells.
// A global epoch also covers chart destruction, load and address reuse.
typedef struct {
    const char *name;
    size_t size, offset;
    enum { RQ_ENTRY, RQ_CLEAR, RQ_STORE } kind;
} FaRqProbe;

static const FaRqProbe rq_probes[] = {
    {"_ZN5ChartC2ER3Map12SurfaceIndex7ForceID", 0x17f, 0, RQ_ENTRY},
    {"_ZN5ChartD2Ev", 0x27e, 0, RQ_ENTRY},
    {"_ZN5Chart13flagForDeleteEv", 0x1a7, 0, RQ_ENTRY},
    {"_ZN5Chart12initNewChartEv", 0x377, 0, RQ_ENTRY},
    {"_ZN5Chart12unchartChunkERK13ChunkPosition", 0x2c4, 0, RQ_ENTRY},
    {"_ZN5Chart8copyFromERKS_", 0xba6, 0, RQ_ENTRY},
    {"_ZN5Chart17processClearOrderEv", 0x3f0, 13, RQ_CLEAR},
    {"_ZN5Chart18chartChunkInternalERNS_16ChunkToChartDataE", 0x4fc, 0x4a4, RQ_STORE}
};
#define FA_RQ_NPROBES (sizeof(rq_probes) / sizeof(rq_probes[0]))

static void rq_emit_invalidate(FaRsEmit *e) {
    rs_u8(e, 0x51);                              // push rcx
    rs_bytes(e, "\x48\xb9", 2);
    rs_u64(e, (uintptr_t)&rq_generation);
    rs_bytes(e, "\xf0\x48\xff\x01", 4);          // lock incq (rcx)
    rs_u8(e, 0x59);                              // pop rcx
}

static int rq_emit_probe(FaRsEmit *e, FaRsPatch *patch, uintptr_t pc, int tick_store) {
    rs_align16(e);
    *patch = (FaRsPatch){pc, rs_pc(e), tick_store ? 10U : 6U};
    if (tick_store) {
        // mov rax,[rax+0x190] / mov [r14],rax. Only invalidate on
        // regression. The following add rsp,0x98 overwrites flags.
        const uint8_t *p = (const uint8_t *)pc;
        if (memcmp(p, "\x48\x8b\x80\x90\x01\0\0\x49\x89\x06\x48\x81\xc4\x98\0\0\0", 17)) return 0;
        rs_bytes(e, p, 7);
        rs_bytes(e, "\x49\x3b\x06\x73\x10", 5);  // cmp rax,[r14] / jae past increment
        size_t before = e->pos;
        rq_emit_invalidate(e);
        if (e->pos - before != 16) return 0;
        rs_bytes(e, p + 7, 3);
    } else {
        if (memcmp((const void *)pc, "\x55\x48\x89\xe5\x41\x57", 6)) return 0;
        rq_emit_invalidate(e);
        rs_bytes(e, (const void *)pc, patch->len);
    }
    rs_jmp_abs(e, pc + patch->len);
    return !e->oom;
}

static int rq_prepare_probes(FaRsEmit *e, FaRsPatch *patches) {
    if (!fa_build_id_2128(exe_build_id, exe_build_id_valid)) return 0;
    for (size_t i = 0; i < FA_RQ_NPROBES; i++) {
        const FaRqProbe *p = &rq_probes[i];
        const SymEntry *sym = fa_sym_find_exact(p->name);
        if (!sym || sym->end - sym->start != p->size) return 0;
        uintptr_t start = exe_load_bias + sym->start;
        if (p->kind == RQ_CLEAR && memcmp((const void *)start,
            "\x80\xbf\xd1\0\0\0\x01\x0f\x85\xe2\x03\0\0", 13)) return 0;
        if (!rq_emit_probe(e, &patches[i], start + p->offset, p->kind == RQ_STORE)) return 0;
    }
    return 1;
}

static void fa_rq_print_stats(void) {
    char buf[512];
    int n = snprintf(buf, sizeof(buf),
        "[FA RADAR_QUEUE] mode=%d on=%d disabled=%d gen=%lu builds=%lu hits=%lu evict=%lu "
        "holes=%lu refresh=%lu parked=%lu restored=%lu checks=%lu mism=%lu unexpected=%lu "
        "busy=%lu reject=%lu\n",
        cfg_radar_queue, rq_cache != NULL, rq_disabled, __atomic_load_n(&rq_generation, __ATOMIC_RELAXED),
        rq_stats.builds, rq_stats.hits, rq_stats.evictions, rq_stats.holes, rq_stats.refreshes,
        rq_stats.parked, rq_stats.restored, rq_stats.checks, rq_stats.mismatches, rq_stats.unexpected,
        __atomic_load_n(&rq_stats.busy, __ATOMIC_RELAXED), rq_stats.rejected);
    fa_write_stderr_sn(buf, sizeof(buf), n);
}
