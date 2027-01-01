// ============================================================================
// Periodic Self-Deterministic EntityOrderList Re-Linking (FA_EOL_SORT)
// Relaxes vanilla checksum compatibility while preserving strict run-to-run
// determinism. Zero entity moves, zero dangling pointers, 60 FPS unchanged.
//
// Modes (FA_EOL_SORT, default 0):
//   0 = off
//   1 = Inserter sorted by pool/node address
//   2 = All 8 hot lists sorted by pool/node address
//   3 = Inserter sorted by target (pickup ? pickup : drop) + node address;
//       other 7 hot lists by node address
//   4 = All 8 hot lists sorted by 2D Morton (pos.x, pos.y) (address-independent)
//   5 = All 8 hot lists sorted by Chunk Morton + node address
//   6 = Diagnostic (mode 2 + CLOCK_MONOTONIC timing & inversion counters)
//   7 = Address-independent row-major (cx, cy) + unitNumber (skips Projectile & Radar)
//   8 = Address-independent unitNumber only (skips Projectile & Radar)
//   9 = Address-independent row-major (cy, cx) + unitNumber (skips Projectile & Radar)
//  10 = Order in which the save loaded them (fa_eol_rank.c), Asteroid as in mode 7
//       (skips Projectile & Radar). Becomes mode 7 if the loader cannot be patched
//
// FA_EOL_SORT_PERIOD = ticks between staggered sorts per list (default 64, [1..4096])
// ============================================================================

typedef struct FaEolNode {
    struct FaEolNode *next;
    struct FaEolNode *prev;
} FaEolNode;

typedef struct {
    uint64_t   key;
    FaEolNode *node;
} FaEolSortItem;

// Same offsets in the three Linux 2.1.28 builds
enum { EOL_ENT_SURFACE = 0x70, EOL_SURFACE_INDEX = 0x28, EOL_SURFACE_MAP = 0xd0, EOL_MAP_TICK = 0x190 };

#define EOL_SORT_INIT_CAP    65536U
#define EOL_SORT_MAX_NODES   (1U << 20)
#define EOL_SORT_MIN_NODES   64U

static uint32_t      eol_rank_n;
static unsigned long eol_rank_missing;
static void          eol_rank_clear(void);
static void          eol_rank_prefetch(uint64_t unit);
static uint64_t      eol_rank_key(uint64_t unit);

static uint64_t       eol_sort_last_tick = 0;
static int            eol_load_active = 0;
static FaEolSortItem *eol_sort_buf_a   = NULL;
static FaEolSortItem *eol_sort_buf_b   = NULL;
static size_t         eol_sort_cap     = 0;
static int            eol_sort_in_progress = 0;

static uint64_t sort_stat_sorts;
static uint64_t sort_stat_nodes;
static uint64_t sort_stat_skips;
static uint64_t sort_stat_already;
static uint64_t sort_stat_aborts;
static uint64_t sort_stat_inversions;
static uint64_t sort_stat_pairs;
static uint64_t sort_stat_ns;

static inline uint64_t eol_part1by1_32(uint32_t v) {
    uint64_t x = v;
    x = (x | (x << 16)) & 0x0000FFFF0000FFFFULL;
    x = (x | (x <<  8)) & 0x00FF00FF00FF00FFULL;
    x = (x | (x <<  4)) & 0x0F0F0F0F0F0F0F0FULL;
    x = (x | (x <<  2)) & 0x3333333333333333ULL;
    x = (x | (x <<  1)) & 0x5555555555555555ULL;
    return x;
}

static inline uint64_t eol_morton64(uint32_t x, uint32_t y) {
    return eol_part1by1_32(x) | (eol_part1by1_32(y) << 1);
}

static inline uint32_t eol_morton32(uint16_t x, uint16_t y) {
    uint32_t ax = x;
    uint32_t ay = y;
    ax = (ax | (ax << 8)) & 0x00FF00FFU;
    ax = (ax | (ax << 4)) & 0x0F0F0F0FU;
    ax = (ax | (ax << 2)) & 0x33333333U;
    ax = (ax | (ax << 1)) & 0x55555555U;
    ay = (ay | (ay << 8)) & 0x00FF00FFU;
    ay = (ay | (ay << 4)) & 0x0F0F0F0FU;
    ay = (ay | (ay << 2)) & 0x33333333U;
    ay = (ay | (ay << 1)) & 0x55555555U;
    return ax | (ay << 1);
}

static int eol_sort_ensure_buf(size_t need) {
    if (need <= eol_sort_cap && eol_sort_buf_a && eol_sort_buf_b) return 1;
    size_t new_cap = (eol_sort_cap > 0) ? eol_sort_cap : EOL_SORT_INIT_CAP;
    while (new_cap < need) {
        if (new_cap >= EOL_SORT_MAX_NODES) return 0;
        new_cap <<= 1;
    }
    if (new_cap > EOL_SORT_MAX_NODES) new_cap = EOL_SORT_MAX_NODES;
    size_t bytes = new_cap * sizeof(FaEolSortItem);
    FaEolSortItem *na = (FaEolSortItem *)mmap(NULL, bytes, PROT_READ | PROT_WRITE,
                                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (na == MAP_FAILED) return 0;
    FaEolSortItem *nb = (FaEolSortItem *)mmap(NULL, bytes, PROT_READ | PROT_WRITE,
                                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (nb == MAP_FAILED) {
        munmap(na, bytes);
        return 0;
    }
    if (eol_sort_buf_a && eol_sort_cap > 0) {
        size_t old_bytes = eol_sort_cap * sizeof(FaEolSortItem);
        memcpy(na, eol_sort_buf_a, old_bytes);
        munmap(eol_sort_buf_a, old_bytes);
    }
    if (eol_sort_buf_b && eol_sort_cap > 0) {
        munmap(eol_sort_buf_b, eol_sort_cap * sizeof(FaEolSortItem));
    }
    eol_sort_buf_a = na;
    eol_sort_buf_b = nb;
    eol_sort_cap   = new_cap;
    return 1;
}

static inline uint64_t eol_sort_key(const FaEolNode *node, int eol_idx,
                                    uint32_t node_off, int mode, uintptr_t pbase) {
    if (mode == 10) {
        if (eol_idx == EOL_IDX_ASTEROID) {
            mode = 7;
        } else {
            // Only the unit number, eol_sort_rank_keys turns it into the rank
            uint64_t unit;
            memcpy(&unit, (const uint8_t *)node - node_off + fa_eol_pos.unit_num_off, sizeof(unit));
            eol_rank_prefetch(unit);
            return unit;
        }
    }
    if (mode >= 7 && mode <= 9) {
        const uint8_t *ent = (const uint8_t *)node - node_off;
        int32_t px = 0, py = 0;
        if (fa_eol_pos.valid) {
            memcpy(&px, ent + fa_eol_pos.pos_x_off, 4);
            memcpy(&py, ent + fa_eol_pos.pos_y_off, 4);
        }
        const uint64_t cx = (uint64_t)(uint16_t)((px >> 13) + 0x8000);
        const uint64_t cy = (uint64_t)(uint16_t)((py >> 13) + 0x8000);
        const uint64_t pos_tie = ((uint64_t)(uint16_t)(px >> 4) << 16) | (uint16_t)(py >> 4);
        if (eol_idx == EOL_IDX_ASTEROID || fa_eol_pos.unit_num_off == 0U) {
            if (mode == 9) return (cy << 48) | (cx << 32) | pos_tie;
            return (cx << 48) | (cy << 32) | pos_tie;
        }
        uint64_t unit_num = 0;
        memcpy(&unit_num, ent + fa_eol_pos.unit_num_off, 8);
        if (mode == 8) return unit_num;
        if (mode == 9) return (cy << 48) | (cx << 32) | (unit_num & 0xFFFFFFFFULL);
        return (cx << 48) | (cy << 32) | (unit_num & 0xFFFFFFFFULL);
    }
    const uint64_t node_key = ((uint64_t)((uintptr_t)node - pbase)) >> 4;
    if (mode == 3 && eol_idx == EOL_IDX_INSERTER && fa_ins_st.valid) {
        const uint8_t *ent = (const uint8_t *)node - node_off;
        const void *pickup = *(const void *const *)(ent + fa_ins_st.pickup_off);
        const void *drop   = *(const void *const *)(ent + fa_ins_st.drop_off);
        const void *tgt    = pickup ? pickup : drop;
        const uint64_t tgt_key = tgt ? (((uint64_t)((uintptr_t)tgt - pbase)) >> 6) : 0xFFFFFFFFULL;
        return (tgt_key << 32) | (node_key & 0xFFFFFFFFULL);
    }
    if (mode == 4 && fa_eol_pos.valid) {
        const uint8_t *ent = (const uint8_t *)node - node_off;
        int32_t px = 0, py = 0;
        memcpy(&px, ent + fa_eol_pos.pos_x_off, 4);
        memcpy(&py, ent + fa_eol_pos.pos_y_off, 4);
        return eol_morton64((uint32_t)px ^ 0x80000000U, (uint32_t)py ^ 0x80000000U);
    }
    if (mode == 5 && fa_eol_pos.valid) {
        const uint8_t *ent = (const uint8_t *)node - node_off;
        int32_t px = 0, py = 0;
        memcpy(&px, ent + fa_eol_pos.pos_x_off, 4);
        memcpy(&py, ent + fa_eol_pos.pos_y_off, 4);
        int32_t cx = px >> 13;
        int32_t cy = py >> 13;
        uint32_t cm = eol_morton32((uint16_t)(cx + 0x8000), (uint16_t)(cy + 0x8000));
        return ((uint64_t)cm << 32) | (node_key & 0xFFFFFFFFULL);
    }
    return node_key;
}

// Returns the number of inversions, like the loop in eol_sort_list_impl
static uint64_t eol_sort_rank_keys(FaEolSortItem *items, size_t n, uint64_t *diff) {
    uint64_t inv = 0;
    *diff = 0;
    for (size_t i = 0; i < n; i++) {
        if (i + 12U < n) eol_rank_prefetch(items[i + 12U].key);
        items[i].key = eol_rank_key(items[i].key);
        *diff |= items[i].key ^ items[0].key;
        if (i && items[i].key < items[i - 1U].key) inv++;
    }
    return inv;
}

static int eol_sort_list_impl(void *sent_v, int eol_idx, uint32_t node_off, int mode) {
    FaEolNode *sent = (FaEolNode *)sent_v;
    if (!sent || sent->next == sent) return 0;

    if (!eol_sort_ensure_buf(EOL_SORT_INIT_CAP)) {
        sort_stat_aborts++;
        return -1;
    }

    const uintptr_t pbase = (uintptr_t)pool_base;
    FaEolNode *prev = sent;
    FaEolNode *cur  = sent->next;
    size_t n = 0;
    uint64_t first_key = 0;
    uint64_t prev_key  = 0;
    uint64_t k_diff    = 0;
    uint64_t inv       = 0;

    while (cur != sent) {
        if (!cur || cur->prev != prev || n >= EOL_SORT_MAX_NODES) {
            sort_stat_aborts++;
            return -1;
        }
        if (n >= eol_sort_cap) {
            if (!eol_sort_ensure_buf(n + 1U)) {
                sort_stat_aborts++;
                return -1;
            }
        }
        uint64_t key = eol_sort_key(cur, eol_idx, node_off, mode, pbase);
        eol_sort_buf_a[n].key  = key;
        eol_sort_buf_a[n].node = cur;
        if (n == 0) {
            first_key = key;
        } else {
            k_diff |= (key ^ first_key);
            if (key < prev_key) inv++;
        }
        prev_key = key;
        prev = cur;
        cur  = cur->next;
        n++;
    }
    if (sent->prev != prev) {
        sort_stat_aborts++;
        return -1;
    }

    if (n < EOL_SORT_MIN_NODES) {
        sort_stat_skips++;
        return 0;
    }
    if (mode == 10 && eol_idx != EOL_IDX_ASTEROID) inv = eol_sort_rank_keys(eol_sort_buf_a, n, &k_diff);
    if (inv == 0) {
        sort_stat_already++;
        return 0;
    }

    if (mode == 6) {
        sort_stat_inversions += inv;
        sort_stat_pairs += (n - 1U);
    }

    // Adaptive-byte 8-bit LSD radix sort
    FaEolSortItem *src = eol_sort_buf_a;
    FaEolSortItem *dst = eol_sort_buf_b;
    uint32_t counts[256];
    for (unsigned b = 0; b < 8U; b++) {
        unsigned shift = b * 8U;
        if (((k_diff >> shift) & 0xFFULL) == 0ULL) continue;
        memset(counts, 0, sizeof(counts));
        for (size_t i = 0; i < n; i++) {
            counts[(src[i].key >> shift) & 0xFFULL]++;
        }
        uint32_t sum = 0;
        for (unsigned c = 0; c < 256U; c++) {
            uint32_t v = counts[c];
            counts[c] = sum;
            sum += v;
        }
        for (size_t i = 0; i < n; i++) {
            unsigned bucket = (unsigned)((src[i].key >> shift) & 0xFFULL);
            dst[counts[bucket]++] = src[i];
        }
        FaEolSortItem *tmp = src;
        src = dst;
        dst = tmp;
    }

    // Re-link circular doubly-linked list in sorted order
    FaEolNode *p = sent;
    for (size_t i = 0; i < n; i++) {
        FaEolNode *nd = src[i].node;
        p->next  = nd;
        nd->prev = p;
        p = nd;
    }
    p->next    = sent;
    sent->prev = p;

    sort_stat_sorts++;
    sort_stat_nodes += n;
    eol_sort_active = 1;
    return 1;
}

// Whether the list is sorted in this tick. Uses nothing but the game's state
// (tick, surface, type of the list), so neither addresses nor the time of
// loading matter, and a reloaded game sorts in the same ticks as one which
// kept running. Surfaces and types take turns.
static int eol_sort_due(const FaEolNode *sent, int eol_idx, uint32_t node_off) {
    const FaEolNode *first = sent->next;
    if (!first || first == sent) return 0;
    const uint8_t *surface, *map;
    uint32_t index;
    uint64_t tick;
    memcpy(&surface, (const uint8_t *)first - node_off + EOL_ENT_SURFACE, sizeof(surface));
    if (!surface) return 0;
    memcpy(&index, surface + EOL_SURFACE_INDEX, sizeof(index));
    memcpy(&map, surface + EOL_SURFACE_MAP, sizeof(map));
    if (!map) return 0;
    memcpy(&tick, map + EOL_MAP_TICK, sizeof(tick));
    // A new game was started without loading a map. Its unit numbers start
    // over, so the ranks of the last map would be wrong.
    if (tick < eol_sort_last_tick) eol_rank_clear();
    eol_sort_last_tick = tick;
    uint64_t phase = (uint64_t)index * EOL_NUM_BRIDGES + (uint64_t)eol_idx;
    return (tick + phase) % (uint64_t)cfg_eol_sort_period == 0;
}

static void eol_sort_maybe(void *sent, int eol_idx, uint32_t node_off) {
    const int mode = cfg_eol_sort;
    if (mode <= 0 || !sent) return;
    if (mode == 1 && eol_idx != EOL_IDX_INSERTER) return;
    if (mode >= 7 && mode <= 10 &&
        (eol_idx == EOL_IDX_PROJECTILE || eol_idx == EOL_IDX_RADAR)) return;
    if (__builtin_expect(eol_sort_in_progress, 0)) return;

    if (!eol_sort_due((const FaEolNode *)sent, eol_idx, node_off)) return;

    eol_sort_in_progress = 1;
    if (mode == 6) {
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        (void)eol_sort_list_impl(sent, eol_idx, node_off, mode);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        uint64_t dt = (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000ULL +
                      (uint64_t)(t1.tv_nsec - t0.tv_nsec);
        sort_stat_ns += dt;
    } else {
        (void)eol_sort_list_impl(sent, eol_idx, node_off, mode);
    }
    eol_sort_in_progress = 0;
}

static void eol_sort_atfork_child(void) {
    eol_sort_buf_a   = NULL;
    eol_sort_buf_b   = NULL;
    eol_sort_cap     = 0;
    eol_sort_in_progress = 0;
}

static void eol_sort_format_stats(char *buf, size_t cap, int *n) {
    if (!buf || !n || (size_t)*n >= cap) return;
    if (*n > 0) *n += snprintf(buf + *n, cap - (size_t)*n, " ");
    else        *n += snprintf(buf + *n, cap - (size_t)*n, "[FA DISCOVER] ");
    *n += snprintf(buf + *n, cap - (size_t)*n,
                   "sort:m=%d(on=%d,p=%d,pos:v=%u,err=%u,px=0x%x,py=0x%x,chk=0x%x,un=0x%x,sorts=%llu,nodes=%llu,skips=%llu,alr=%llu,aborts=%llu,load=%d",
                   cfg_eol_sort, eol_sort_active, cfg_eol_sort_period,
                   (unsigned)fa_eol_pos.valid, (unsigned)fa_eol_pos.fail_step,
                   fa_eol_pos.pos_x_off, fa_eol_pos.pos_y_off, fa_eol_pos.hook_chunk_off,
                   fa_eol_pos.unit_num_off,
                   (unsigned long long)sort_stat_sorts,
                   (unsigned long long)sort_stat_nodes,
                   (unsigned long long)sort_stat_skips,
                   (unsigned long long)sort_stat_already,
                   (unsigned long long)sort_stat_aborts, eol_load_active);
    if (cfg_eol_sort == 6 && (size_t)*n < cap) {
        double inv_pct = sort_stat_pairs > 0
            ? (100.0 * (double)sort_stat_inversions / (double)sort_stat_pairs) : 0.0;
        *n += snprintf(buf + *n, cap - (size_t)*n, ",inv=%.1f%%,us=%llu",
                       inv_pct, (unsigned long long)(sort_stat_ns / 1000ULL));
    }
    if (cfg_eol_sort == 10 && (size_t)*n < cap)
        *n += snprintf(buf + *n, cap - (size_t)*n, ",ranks=%u,norank=%lu", eol_rank_n, eol_rank_missing);
    if ((size_t)*n < cap) *n += snprintf(buf + *n, cap - (size_t)*n, ")");
}
