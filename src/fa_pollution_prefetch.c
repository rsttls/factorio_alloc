// Surface::update on Linux 2.1.28. Diffusion revisits the same list every
// 64 ticks. Learn its traversal order without touching the intrusive list.
// History is *only* for x86 prefetch hints. No game pointer from an earlier
// tick is dereferenced, even if a surface was destroyed and its ID reused.
enum { POLL_PHASES = 64, POLL_WAYS = 8, POLL_LIMIT = 2048, POLL_AHEAD = 12 };

typedef struct {
    uintptr_t node, neighbor[4];
} FaPollRow;

typedef struct {
    uintptr_t surface;
    uint64_t tick;
    unsigned used, previous;
    FaPollRow *rows;
} FaPollSlot;

typedef struct {
    FaPollSlot *last;
    unsigned next[POLL_PHASES];
    FaPollSlot slots[POLL_PHASES][POLL_WAYS];
    unsigned long visits, matched, issued, capped, evictions;
    FaPollRow rows[POLL_PHASES][POLL_WAYS][POLL_LIMIT];
} FaPollHistory;

static int pollution_prefetch_active;
static FaPollHistory *poll_history;
static uintptr_t poll_owner;

// Keep independent cursors for different surfaces. If a list was empty
// last time, start cold. Missing, reordered or truncated hints are harmless.
static FaPollSlot *fa_poll_select(FaPollHistory *h, uintptr_t surface, uint64_t tick) {
    unsigned phase = tick % POLL_PHASES;
    FaPollSlot *slots = h->slots[phase];
    for (unsigned i = 0; i < POLL_WAYS; ++i) {
        FaPollSlot *s = slots + i;
        if (s->surface != surface) continue;
        if (s->tick != tick) {
            s->previous = tick - s->tick == POLL_PHASES ? s->used : 0;
            s->used = 0;
            s->tick = tick;
        }
        return h->last = s;
    }
    unsigned way = h->next[phase]++ % POLL_WAYS;
    FaPollSlot *s = slots + way;
    h->evictions += s->surface != 0;
    *s = (FaPollSlot){ surface, tick, 0, 0, h->rows[phase][way] };
    return h->last = s;
}

static inline void fa_poll_hint(const FaPollRow *r) {
    // All arithmetic on remembered addresses is unsigned integer arithmetic.
    __builtin_prefetch((const void *)r->node);
    __builtin_prefetch((const void *)(r->node + 0x1438));
    __builtin_prefetch((const void *)(r->node + 0x1498));
    for (unsigned j = 0; j < 4; ++j) {
        uintptr_t c = r->neighbor[j];
        if (!c) continue;
        __builtin_prefetch((const void *)(c + 0x1424));
        __builtin_prefetch((const void *)(c + 0x14a8));
        __builtin_prefetch((const void *)c);
    }
}

static inline void fa_poll_step(FaPollHistory *h, const uint8_t *surface, uint64_t tick,
                                const uint8_t *node, int diag) {
    FaPollSlot *s = h->last;
    if (!s || s->surface != (uintptr_t)surface || s->tick != tick)
        s = fa_poll_select(h, (uintptr_t)surface, tick);
    if (diag) h->visits++;
    if (s->used == POLL_LIMIT) {
        if (diag) h->capped++;
        return;
    }
    unsigned i = s->used++;
    if (i + POLL_AHEAD < s->previous) {
        fa_poll_hint(s->rows + i + POLL_AHEAD);
        if (diag) h->issued++;
    }
    FaPollRow *r = s->rows + i;
    if (i < s->previous && r->node == (uintptr_t)node) {
        if (diag) h->matched++;
        // Refresh one stripe per rotation for newly generated neighbors.
        if ((i % POLL_PHASES) != ((tick / POLL_PHASES) % POLL_PHASES)) return;
    }
    // Read only the current node and the current Surface::chunks grid.
    // node is the intrusive list link at Chunk + 0x10, not the chunk base.
    uint32_t x = chart_u32(node + 0x1438), y = chart_u32(node + 0x143c);
    uint64_t hi = (uint64_t)y << 32;
    r->node = (uintptr_t)node;
    r->neighbor[0] = (uintptr_t)chart_at(surface, x | ((uint64_t)(y + 1U) << 32));
    r->neighbor[1] = (uintptr_t)chart_at(surface, x | ((uint64_t)(y - 1U) << 32));
    r->neighbor[2] = (uintptr_t)chart_at(surface, (x + 1U) | hi);
    r->neighbor[3] = (uintptr_t)chart_at(surface, (x - 1U) | hi);
}

static void fa_poll_visit(const uint8_t *frame) {
    // Serial in this build. Bypass any other thread without sharing cursors.
    uintptr_t me = (uintptr_t)&tls_is_main;
    uintptr_t owner = __atomic_load_n(&poll_owner, __ATOMIC_RELAXED);
    if (owner != me && (owner || !__atomic_compare_exchange_n(&poll_owner, &owner, me,
            0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))) return;
    const uint8_t *node = chart_ptr(frame - 0xa0);
    const uint8_t *surface = chart_ptr(node + 0x1430);
    uint64_t tick = chart_u64(chart_ptr(surface + 0xd0) + 0x190);
    fa_poll_step(poll_history, surface, tick, node, cfg_stats >= 2);
}

static void fa_poll_report(void) {
    const FaPollHistory *h = poll_history;
    char buf[256];
    snprintf(buf, sizeof(buf),
        "[FA POLLUTION_PREFETCH] on=%d visits=%lu matched=%lu issued=%lu capped=%lu evictions=%lu\n",
        pollution_prefetch_active, h ? h->visits : 0, h ? h->matched : 0,
        h ? h->issued : 0, h ? h->capped : 0, h ? h->evictions : 0);
    fa_write_stderr(buf, strlen(buf));
}

static int fa_poll_install(void) {
    if (!sym_table || !fa_build_id_2128(exe_build_id, exe_build_id_valid)) return 0;
    const uint8_t *p = (const uint8_t *)fa_symbol_at_size("_ZN7Surface6updateEv", 0xa59a);
    uintptr_t activate = fa_symbol_at_size("_ZN5Chunk25activateChunkForPollutionEv", 0x14a);
    if (!p || !activate ||
        memcmp(p + 0x33f4, "\x48\x8b\x83\xd0\0\0\0\x48\x8b\x80\x90\x01\0\0\x83\xe0\x3f", 17) ||
        memcmp(p + 0x341c, "\x48\x89\x8d\xa0\xfd\xff\xff", 7) ||
        memcmp(p + 0x3b8b, "\x4c\x89\x95\x60\xff\xff\xff", 7) ||
        memcmp(p + 0x3d49, "\x4d\x8d\x6c\x24\x10\x31\xdb\xeb\x1c", 9) ||
        memcmp(p + 0x3d6e, "\x48\x8b\x85\x60\xff\xff\xff\x48\x8b\x80\x38\x14\0\0", 14) ||
        memcmp(p + 0x3dc3, "\x4c\x8b\xba\x30\x14\0\0", 7) ||
        memcmp(p + 0x3e4d, "\x41\x0f\xb6\x86\x24\x14\0\0\x3c\x31", 10) ||
        !fa_call_matches(p + 0x3f14, activate)) return 0;

    uintptr_t site = (uintptr_t)(p + 0x3d49);
    uint8_t *page = fa_rscan_alloc_near(site);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patch = {site, rs_pc(&e), 7};
    // This branch is after the threshold test. The loop reloads the node
    // and all volatile inputs from the frame. Replay lea r13 / xor ebx.
    rs_bytes(&e, "\x48\x89\xef", 3);
    rs_call_fn(&e, (uintptr_t)fa_poll_visit);
    rs_bytes(&e, (const void *)site, 7);
    rs_jmp_abs(&e, site + 7);
    // Demand-zero pages. Keep the table outside allocator arenas and only
    // back the prefixes actually visited on this map.
    FaPollHistory *h = mmap(NULL, sizeof(*h), PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (h != MAP_FAILED) {
        madvise(h, sizeof(*h), MADV_NOHUGEPAGE);
        poll_history = h;
        if (!e.oom && !mprotect(page, 4096, PROT_READ | PROT_EXEC) &&
            fa_rscan_patch_all(&patch, 1)) return 1;
        poll_history = NULL;
        munmap(h, sizeof(*h));
    }
    munmap(page, 4096);
    return 0;
}
