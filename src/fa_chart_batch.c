// Linux 2.1.28 Map::runUpdateTick. The recurring force-area requests are
// already ordered. Overlap the two sparse grid lookups without reordering
// submissions or changing the native charting budget. No cross-tick cache.
static int chart_batch_active;
static struct {
    unsigned long requests, appended, duplicate, native, drained, batches;
    unsigned long submit_checks, drain_checks, mismatch, pipelined;
} chart_stats;

typedef uint8_t *FaChartPtr;
typedef void (*FaChartRequest)(FaChartPtr, const uint8_t *);
static FaChartRequest chart_request;
static FaChartPtr (*chart_next)(FaChartPtr);

static inline uint64_t chart_u64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline FaChartPtr chart_ptr(const uint8_t *p) {
    FaChartPtr v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint32_t chart_u32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

// Chart::chartedChunks and Surface::chunks are columns of [lo, hi) slices.
// Use signed bounds before subtracting, including at negative coordinates.
static inline FaChartPtr chart_cell(const uint8_t *grid, uint64_t pos) {
    int32_t x = (int32_t)pos, y = (int32_t)(pos >> 32);
    int32_t lo = fa_rscan_read_i32_at(grid, 32);
    FaChartPtr cols = chart_ptr(grid + 24);
    if (!cols || x < lo || x >= fa_rscan_read_i32_at(grid, 36)) return NULL;
    FaChartPtr col = cols + 16 * ((int64_t)x - lo);
    lo = fa_rscan_read_i32_at(col, 8);
    FaChartPtr cells = chart_ptr(col);
    if (!cells || y < lo || y >= fa_rscan_read_i32_at(col, 12)) return NULL;
    return cells + 8 * ((int64_t)y - lo);
}

static inline FaChartPtr chart_at(const uint8_t *grid, uint64_t pos) {
    FaChartPtr cell = chart_cell(grid, pos);
    return cell ? chart_ptr(cell) : NULL;
}

__attribute__((target("bmi2")))
static inline FaChartPtr chart_bit(const uint8_t *chart, uint64_t pos, uint64_t *mask) {
    uint64_t k = fa_radar_morton_key_bmi2((int32_t)pos, (int32_t)(pos >> 32));
    FaChartPtr beg = chart_ptr(chart + 0x58);
    uintptr_t end = (uintptr_t)chart_ptr(chart + 0x60);
    if (!beg || end <= (uintptr_t)beg || (k >> 6) >= (end - (uintptr_t)beg) / 8) return NULL;
    *mask = UINT64_C(1) << (k & 63U);
    return beg + 8 * (k >> 6);
}

static inline FaChartPtr chart_bucket(const uint8_t *chart, uint64_t tick) {
    // std::map<MapTick, CompactDeque<ChunkPosition>>, libstdc++ node layout.
    FaChartPtr node = chart_ptr(chart + 0x80);
    while (node) {
        uint64_t key = chart_u64(node + 32);
        if (key == tick) return node;
        node = chart_ptr(node + (tick < key ? 16 : 24));
    }
    return NULL;
}

enum { CHART_NATIVE, CHART_APPEND, CHART_DUPLICATE };

__attribute__((target("bmi2")))
static inline int chart_submit_one(FaChartPtr chart, const uint8_t *xy, FaChartPtr *last,
                                   int shadow, int *mismatch) {
    uint64_t pos = chart_u64(xy), mask;
    FaChartPtr bit = chart_bit(chart, pos, &mask);
    if (!bit) return CHART_NATIVE;
    uint64_t word = chart_u64(bit);
    if (word & mask) {
        if (shadow) {
            chart_request(chart, xy);
            *mismatch = chart_u64(bit) != word;
        }
        return CHART_DUPLICATE;
    }
    FaChartPtr sub = chart_at(chart, pos);
    if (!sub) return CHART_NATIVE;
    uint64_t tick = chart_u64(sub);
    FaChartPtr h = *last;
    if (!h || chart_u64(h + 32) != tick) *last = h = chart_bucket(chart, tick);
    if (!h) return CHART_NATIVE;
    FaChartPtr data = chart_ptr(h + 0x28);
    uint32_t cap = chart_u32(h + 0x30), head = chart_u32(h + 0x34), n = chart_u32(h + 0x38);
    if (!data || cap > INT32_MAX || head >= cap || n >= cap) return CHART_NATIVE;
    uint32_t slot = head + n;
    if (slot >= cap) slot -= cap;
    FaChartPtr dst = data + 8UL * slot;
    word |= mask;
    ++n;
    if (shadow) {
        chart_request(chart, xy);
        *mismatch = chart_u64(bit) != word || chart_ptr(h + 0x28) != data ||
                    chart_u32(h + 0x30) != cap || chart_u32(h + 0x34) != head ||
                    chart_u32(h + 0x38) != n || chart_u64(dst) != pos;
    } else {
        memcpy(bit, &word, 8);
        memcpy(h + 0x38, &n, 4);
        memcpy(dst, &pos, 8);
    }
    return CHART_APPEND;
}

// No request can change the input set in the single-force path. Its only
// allocations are for bitset growth, a new priority or deque growth. Leave
// all three to Factorio and drop the local bucket hint on any such call.
__attribute__((target("bmi2")))
static void chart_submit(FaChartPtr chart, FaChartPtr it, FaChartPtr end) {
    FaChartPtr map = chart_ptr(chart + 8);
    // The branch leading here checked the force index and the pointer.
    FaChartPtr force = chart_ptr(chart_ptr(map + 0x3c8) + 8U * chart[0xd0]);
    uintptr_t a = (uintptr_t)chart_ptr(map + 0x2a0), b = (uintptr_t)chart_ptr(map + 0x2a8);
    uint32_t id = chart_u32(chart + 16);
    FaChartPtr surf = a && b > a && id < (b - a) / 8 ? chart_ptr((uint8_t *)a + 8UL * id) : NULL;
    int shadow = cfg_chart_batch == 2, diag = cfg_stats >= 2 || shadow;
    unsigned long counts[3] = {0}, errors = 0;
    if (!surf || force[0x4a]) {
        // Sharing propagates to other charts, even when a request is a duplicate.
        for (; it != end; it = chart_next(it)) {
            chart_request(chart, it + 32);
            counts[CHART_NATIVE]++;
        }
    } else {
        // Mode 5 isolates the 16-request lookahead. Both paths keep value
        // copies, never pointers into set nodes across a native request.
        const int pipe_only = cfg_chart_batch == 5;
        const size_t window = pipe_only ? 16 : 32;
        const size_t delay = pipe_only ? 6 : 12;
        uint64_t ring[32];
        FaChartPtr last = NULL;
        size_t in = 0, out = 0;
        while (it != end || out != in) {
            if (it != end) {
                uint64_t pos = chart_u64(it + 32);
                ring[in++ & 31] = pos;
                __builtin_prefetch(chart_cell(chart, pos));
                __builtin_prefetch(chart_cell(surf, pos));
                it = chart_next(it);
                if (in >= delay) {
                    pos = ring[(in - delay) & 31];
                    __builtin_prefetch(chart_at(chart, pos));
                    FaChartPtr c = chart_at(surf, pos);
                    if (c) __builtin_prefetch(c + 0x14a0);
                }
                if (in - out < window) continue;
            }
            const uint8_t *xy = (const uint8_t *)&ring[out++ & 31];
            if (pipe_only) {
                chart_request(chart, xy);
                continue;
            }
            int mismatch = 0;
            int action = chart_submit_one(chart, xy, &last, shadow, &mismatch);
            if (action == CHART_NATIVE) {
                last = NULL;
                chart_request(chart, xy);
            }
            if (mismatch) last = NULL;
            if (diag) { counts[action]++; errors += mismatch; }
        }
        if (pipe_only && diag) {
            counts[CHART_NATIVE] += out;
            chart_stats.pipelined += out;
        }
    }
    if (diag) {
        chart_stats.requests += counts[0] + counts[1] + counts[2];
        chart_stats.native += counts[CHART_NATIVE];
        chart_stats.appended += counts[CHART_APPEND];
        chart_stats.duplicate += counts[CHART_DUPLICATE];
        if (shadow) chart_stats.submit_checks += counts[1] + counts[2];
        chart_stats.mismatch += errors;
    }
}

// A clean head still gets a timestamp, has its request bit cleared and is
// popped. It does not consume any of the three native work budgets. Keep
// at least one entry so only native code ever removes a bucket/advances
// the tree iterator. Reading ahead never commits anything past a miss.
typedef struct {
    uint64_t pos, word, tick;
    uintptr_t chart, bucket;
    uint32_t head, count;
} FaChartPrediction;

typedef struct {
    uint64_t pos;
    FaChartPtr sub, chunk;
} FaChartPair;

__attribute__((target("bmi2")))
static uint32_t chart_clean_prefix(FaChartPtr chart, FaChartPtr surf, FaChartPtr h,
                                   uint64_t now, FaChartPrediction *prediction) {
    uint32_t n = chart_u32(h + 0x38), cap = chart_u32(h + 0x30), head = chart_u32(h + 0x34);
    FaChartPtr data = chart_ptr(h + 0x28);
    if (n < 2 || !data || head >= cap || n > cap || cap > INT32_MAX) return 0;
    FaChartPair ring[16];
    uint32_t limit = prediction ? 1 : n - 1, in = 0, out = 0;
    while (out < limit) {
        if (in < limit) {
            uint32_t slot = head + in;
            if (slot >= cap) slot -= cap;
            uint64_t pos = chart_u64(data + 8UL * slot);
            FaChartPtr sub = chart_at(chart, pos), c = chart_at(surf, pos);
            if (sub) __builtin_prefetch(sub);
            if (c) __builtin_prefetch(c + 0x14a0);
            ring[in++ & 15] = (FaChartPair){pos, sub, c};
            if (in - out < 16) continue;
        }
        FaChartPair p = ring[out & 15];
        if (!p.sub || !p.chunk || chart_u64(p.chunk + 0x14a0) >= chart_u64(p.sub)) break;
        uint64_t mask;
        FaChartPtr bit = chart_bit(chart, p.pos, &mask);
        if (!bit || !(chart_u64(bit) & mask)) break;
        uint64_t word = chart_u64(bit) & ~mask;
        if (prediction) {
            *prediction = (FaChartPrediction){ p.pos, word, now, (uintptr_t)chart,
                (uintptr_t)h, head + 1 == cap ? 0 : head + 1, n - 1 };
            return 1;
        }
        memcpy(p.sub, &now, 8);
        memcpy(bit, &word, 8);
        out++;
    }
    if (out) {
        head += out;
        if (head >= cap) head -= cap;
        n -= out;
        memcpy(h + 0x34, &head, 4);
        memcpy(h + 0x38, &n, 4);
    }
    return out;
}

// Map::runUpdateTick is serial. In shadow mode the *next* native iteration
// checks the preceding pop. Retain only values and identities. Re-resolve
// both cells from the current chart, never dereference a remembered pointer.
static FaChartPrediction chart_pending;
__attribute__((target("bmi2")))
static void chart_drain(const uint8_t *frame, FaChartPtr h) {
    FaChartPtr chart = chart_ptr(frame - 0x40);
    uint32_t inner = chart_u32(frame - 0x128);
    int shadow = cfg_chart_batch == 2;
    int continuing = shadow && chart_pending.count;
    if (continuing) {
        FaChartPrediction p = chart_pending;
        chart_pending.count = 0;
        uint64_t mask;
        FaChartPtr bit = chart_bit(chart, p.pos, &mask);
        FaChartPtr sub = chart_at(chart, p.pos);
        chart_stats.drain_checks++;
        chart_stats.mismatch += inner || (uintptr_t)chart != p.chart || (uintptr_t)h != p.bucket ||
            chart_u32(h + 0x34) != p.head || chart_u32(h + 0x38) != p.count ||
            !bit || chart_u64(bit) != p.word || !sub || chart_u64(sub) != p.tick;
    }
    // A live call continues through the last seven entries of a large
    // bucket. Validate that tail too, even though a fresh batch must
    // start with at least eight entries.
    if (inner || (!continuing && chart_u32(h + 0x38) < 8)) return;
    FaChartPtr surf = chart_ptr(frame - 0x90);
    uint64_t now = chart_u64(chart_ptr(surf + 0xd0) + 0x190);
    uint32_t n = chart_clean_prefix(chart, surf, h, now, shadow ? &chart_pending : NULL);
    if (cfg_stats >= 2 || shadow) {
        chart_stats.batches += n != 0;
        chart_stats.drained += n;
    }
}

static void fa_chart_report(void) {
    char buf[480];
    snprintf(buf, sizeof(buf),
        "[FA CHART_BATCH] mode=%d on=%d requests=%lu appended=%lu dup=%lu native=%lu "
        "drained=%lu batches=%lu pipelined=%lu submit_checks=%lu drain_checks=%lu mism=%lu pending=%d\n",
        cfg_chart_batch, chart_batch_active, chart_stats.requests, chart_stats.appended,
        chart_stats.duplicate, chart_stats.native, chart_stats.drained, chart_stats.batches,
        chart_stats.pipelined, chart_stats.submit_checks, chart_stats.drain_checks, chart_stats.mismatch,
        chart_pending.count != 0);
    fa_write_stderr(buf, strlen(buf));
}

static int chart_validate(const uint8_t *map, uintptr_t req, uintptr_t next, uintptr_t erase,
                          const uint8_t *internal, uintptr_t set) {
    if (!map || !req || !next || !erase || !internal || !set) return 0;
    const uint8_t *submit = map + 0x27b0, *drain = map + 0x29ab;
    return !memcmp(submit, "\x49\x8d\x76\x20\x48\x8b\x7d\xc0", 8) &&
        fa_call_matches(submit + 8, req) &&
        !memcmp(submit + 13, "\x4c\x89\xf7", 3) && fa_call_matches(submit + 16, next) &&
        !memcmp(submit + 21, "\x49\x89\xc6\x48\x39\xd8\x75\xe3\x48\x8b\x45\xc0", 12) &&
        !memcmp((const uint8_t *)req + 0x11, "\xba\x01\0\0\0", 5) &&
        fa_call_matches((const uint8_t *)req + 0x16, (uintptr_t)internal) &&
        fa_call_matches(internal + 0xb8, set) &&
        !memcmp(internal + 0x370, "\x41\x89\x4f\x38\x29\xd0\x48\x8b\x0b\x49\x89\x0c\xc6", 13) &&
        !memcmp(drain, "\x44\x8b\x8d\xd8\xfe\xff\xff\x41\x8b\x46\x34\x44\x01\xc8", 14) &&
        !memcmp(map + 0x2b99, "\x49\x8b\x86\xa0\x14\0\0\x48\x8b\x8d\x90\xfe\xff\xff"
                "\x48\x3b\x01\x0f\x82\xab\xfd\xff\xff", 23) &&
        !memcmp(map + 0x295b, "\x48\x8b\x85\x70\xff\xff\xff\x48\x8b\x80\xd0\0\0\0"
                "\x48\x8b\x80\x90\x01\0\0\x48\x89\x01", 24) &&
        fa_call_matches(map + 0x298a, erase);
}

static int fa_chart_install(void) {
    if (!fa_has_bmi2() || !sym_table || !fa_build_id_2128(exe_build_id, exe_build_id_valid)) return 0;
    uintptr_t map = fa_symbol_at_size("_ZN3Map13runUpdateTickEP10LuaContext", 0x4c49);
    uintptr_t req = fa_symbol_at_size("_ZN5Chart19requestToChartChunkERK13ChunkPositionNS_8PriorityE", 0x104);
    uintptr_t next = fa_symbol_at_size("_ZSt18_Rb_tree_incrementPSt18_Rb_tree_node_base", 0x49);
    uintptr_t erase = fa_symbol_at_size("_ZN38ChartRequestsByPriorityMappingIterator16eraseAndIncreaseEm", 0x150);
    uintptr_t internal = fa_symbol_at_size("_ZN5Chart27requestToChartChunkInternalERK13ChunkPositionNS_8PriorityE", 0x413);
    uintptr_t set = fa_symbol_at_size("_ZN14InfiniteBitset3setEmb", 0x142);
    if (!chart_validate((const uint8_t *)map, req, next, erase, (const uint8_t *)internal, set)) return 0;
    uint8_t *page = fa_rscan_alloc_near(map);
    if (!page) return 0;
    chart_request = (FaChartRequest)req;
    chart_next = (FaChartPtr (*)(FaChartPtr))next;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patches[2];
    size_t count = 0;
    // Both sites have SysV call alignment. Native calls already kill the
    // volatile registers. Preserve the loop's final iterator on exit.
    if (cfg_chart_batch != 4) {
        uintptr_t site = map + 0x27b0;
        patches[count++] = (FaRsPatch){site, rs_pc(&e), 8};
        rs_bytes(&e, "\x48\x8b\x7d\xc0\x4c\x89\xf6\x48\x89\xda", 10); // chart, r14, rbx
        rs_call_fn(&e, (uintptr_t)chart_submit);
        rs_bytes(&e, "\x49\x89\xde", 3); // r14 = end. Resume reloads rax.
        rs_jmp_abs(&e, site + 29);
    }
    if (cfg_chart_batch != 3 && cfg_chart_batch != 5) {
        rs_align16(&e);
        uintptr_t site = map + 0x29ab;
        patches[count++] = (FaRsPatch){site, rs_pc(&e), 7};
        rs_bytes(&e, "\x48\x89\xef\x4c\x89\xf6", 6); // rbp, r14
        rs_call_fn(&e, (uintptr_t)chart_drain);
        rs_bytes(&e, (const void *)site, 7); // reload inner index into r9d
        rs_jmp_abs(&e, site + 7);
    }
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) ||
        !fa_rscan_patch_all(patches, count)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
