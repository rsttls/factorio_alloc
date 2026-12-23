// ============================================================================
// PGSP v2: Profile-Guided Deterministic Slot Placement (Record & Replay)
// Universal across Factorio 1.1, 2.0, 2.1+ with zero hardcoded offsets.
//   - cfg_pgsp_hops == 0: auto-calibrated two-pass primary + 1/2-hop children
//   - cfg_pgsp_hops >  0: generic struct-offset-free N-pass BFS live-slot scan
// ============================================================================

typedef void (*pgsp_eol_3arg_fn)(void *, int, void *);
typedef void (*pgsp_eol_2arg_fn)(void *, void *);
typedef void (*pgsp_mgr_update_fn)(void *, uint32_t);
typedef void (*pgsp_tlm_11_fn)(void *, uint32_t, void *);
typedef void (*pgsp_chunk_ctor_fn)(void *, void *, const int32_t *, void *, void *, void *);

typedef void (*pgsp_map_load_fn)(void *, void *, const void *, void *);

static void               *orig_pgsp_map_load;
static void               *orig_eol_raw;
static pgsp_mgr_update_fn  orig_cbm_update;
static void               *orig_tlm_raw;
static void               *orig_enm_raw;
static void               *orig_ffm_raw;
static void               *orig_hbm_raw;
static void               *orig_chunk_ctor;

// Universal 2D Spatial / Morton Chunk Recording (FA_PGSP_CHUNK=1)
#define PGSP_CHUNK_MAX       (1U << 20)
#define PGSP_CHUNK_MAX_SURFS 1024U

typedef struct {
    uint8_t  *ptr;
    uint32_t  ord;
    int32_t   x;
    int32_t   y;
    uint16_t  aid;
    uint16_t  surf_id;
    uint16_t  active_hits;
    uint16_t  pad;
} PgspChunkRec;

typedef struct {
    uint64_t morton;
    uint32_t ord;
    uint16_t surf_rank;
    uint8_t  tier;
    uint8_t  pad;
} PgspChunkSortItem;

typedef struct {
    int32_t  x;
    int32_t  y;
    uint16_t surf_id;
    uint16_t used;
} PgspChunkCoordSlot;

static PgspChunkRec *pgsp_chunks;
static uint32_t      pgsp_chunk_cnt;
static const void   *pgsp_chunk_surfs[PGSP_CHUNK_MAX_SURFS];
static uint32_t      pgsp_chunk_surf_cnt;
static uint16_t      pgsp_chunk_node_offs[2];
static uint8_t       pgsp_chunk_node_cnt;
static uint8_t       pgsp_chunk_nodes_cal;
static uint16_t      pgsp_chunk_last_poll_sid;

static FaListPlan          pgsp_eol_plans[FA_MAX_EOL_LISTS];
static uint32_t            pgsp_eol_plan_cnt[FA_MAX_EOL_LISTS];
static FaListPlan          pgsp_tlm_plan;
static FaListPlan          pgsp_esg_plan;
static FaListPlan          pgsp_ffm_plan;
static uint64_t            pgsp_enm_last_tick; // ((tick << 1) | busy)
static uint64_t            pgsp_ffm_last_tick; // ((tick << 1) | busy)
static uint64_t            pgsp_hbm_last_tick; // ((tick << 1) | busy)

static inline int pgsp_claim_tick(uint64_t *state, uint32_t t) {
    uint64_t done = ((uint64_t)t << 1);
    uint64_t busy = done | 1ULL;
    for (;;) {
        uint64_t cur = __atomic_load_n(state, __ATOMIC_ACQUIRE);
        if (cur == done) return 0;
        if ((cur & 1ULL) != 0ULL) {
            __builtin_ia32_pause();
            continue;
        }
        if ((cur >> 1) > (uint64_t)t) return 0;
        if (__atomic_compare_exchange_n(state, &cur, busy, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return 1;
        }
    }
}

static inline void pgsp_finish_tick(uint64_t *state, uint32_t t) {
    __atomic_store_n(state, ((uint64_t)t << 1), __ATOMIC_RELEASE);
}
static uint16_t            pgsp_cn_offs[4];
static uint8_t             pgsp_cn_noffs;
static uint8_t             pgsp_cn_cal;
static uint32_t            pgsp_cached_hot[MAX_ARENAS];
static uint8_t             pgsp_has_w0[MAX_ARENAS];
#define PGSP_TICK_ARRS 256U
static void               *pgsp_tick_arrs[PGSP_TICK_ARRS];
static uint32_t            pgsp_tick_arr_cnt;
static uint32_t            pgsp_last_cbm_tick;
enum { PGSP_CLOCK_UNSET, PGSP_CLOCK_CBM, PGSP_CLOCK_EOL, PGSP_CLOCK_TLM };
static int pgsp_clock;

// An installed ControlBehaviorManager hook may never run on a map without
// active circuits. Pick a single observed source per recording instead.
static int pgsp_clock_is(int source) {
    if (pgsp_step_clock) return 0;
    int clock = __atomic_load_n(&pgsp_clock, __ATOMIC_ACQUIRE);
    if (clock == PGSP_CLOCK_UNSET &&
        __atomic_compare_exchange_n(&pgsp_clock, &clock, source, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 1;
    return clock == source;
}

// Flat double-buffered BFS wave queues (lazily allocated when cfg_pgsp_hops > 0)
#define PGSP_BFS_MAX_NODES (1U << 21) // 2,097,152 nodes (32 MiB virtual each)

typedef struct {
    uint8_t  *obj;
    uint32_t  ord;
    uint16_t  aid;
    uint16_t  scan_bytes;
} PgspBfsNode;

static PgspBfsNode       *pgsp_q_a;
static PgspBfsNode       *pgsp_q_b;
static uint32_t           pgsp_w0_len;
static uint16_t           pgsp_w0_sid;
static uint32_t           pgsp_w0_tick;
static unsigned long long pgsp_bfs_waves_run;
static unsigned long long pgsp_bfs_hub_skips;
static unsigned long long pgsp_bfs_wave_hits[8];

static inline int pgsp_sample_active_tick(uint32_t t) {
    const uint32_t start = (uint32_t)cfg_pgsp_start, end = (uint32_t)cfg_pgsp_end;
    if (t < start || t > end) return 0;
    const uint32_t stride = (uint32_t)cfg_pgsp_stride;
    const uint32_t elapsed = t - start;
    const uint32_t phase = elapsed % stride;
    if (!cfg_pgsp_rotate) return phase == 0U;

    // Keep one sample per stride bucket so IDs and snapshot timing stay intact.
    // Step by three unless it shares a factor with the stride.
    const uint32_t step = stride % 3U ? 3U : 1U;
    const uint32_t offset = (uint32_t)(((uint64_t)(elapsed / stride) * step) % stride);
    const uint32_t last = end - (t - phase);
    return phase == (offset < last ? offset : last);
}

static inline void pgsp_retire_sord(uint32_t *old_sord) {
    if (!old_sord) return;
    PgspOrdHdr *hdr = ((PgspOrdHdr *)old_sord) - 1;
    PgspOrdHdr *cur = __atomic_load_n(&pgsp_ord_retired_head, __ATOMIC_RELAXED);
    do {
        hdr->next_retired = cur;
    } while (!__atomic_compare_exchange_n(&pgsp_ord_retired_head, &cur, hdr, 0,
                                          __ATOMIC_RELEASE, __ATOMIC_RELAXED));
}

static void pgsp_flush_retired_sord(void) {
    PgspOrdHdr *cur = __atomic_exchange_n(&pgsp_ord_retired_head, NULL, __ATOMIC_ACQ_REL);
    while (cur) {
        PgspOrdHdr *next = cur->next_retired;
        munmap(cur, cur->map_bytes);
        cur = next;
    }
}

static inline uint16_t pgsp_sample_id_for_tick(uint32_t t) {
    return (uint16_t)((((t - (uint32_t)cfg_pgsp_start) / (uint32_t)cfg_pgsp_stride) % 65535U) + 1U);
}

static int pgsp_ensure_bfs_queues(void) {
    if (pgsp_q_a && pgsp_q_b) return 1;
    size_t qbytes = (size_t)PGSP_BFS_MAX_NODES * sizeof(PgspBfsNode);
    if (!pgsp_q_a) {
        void *m = mmap(NULL, qbytes, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (m == MAP_FAILED) return 0;
        pgsp_q_a = (PgspBfsNode *)m;
    }
    if (!pgsp_q_b) {
        void *m = mmap(NULL, qbytes, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (m == MAP_FAILED) return 0;
        pgsp_q_b = (PgspBfsNode *)m;
    }
    return 1;
}

static int pgsp_ensure_arena_rec(uint16_t aid, uint32_t cap) {
    if (pgsp_rank_map[aid] && pgsp_hit_cnt[aid] && pgsp_last_sample[aid] && pgsp_min_wave[aid]) {
        if (cfg_pgsp_hops <= 0 ||
            (pgsp_fanin[aid] && pgsp_fanin_sid[aid] && pgsp_bfs_seen_sid[aid])) {
            return 1;
        }
    }
    if (!pgsp_rank_map[aid]) {
        uint32_t *rm = (uint32_t *)mmap(NULL, (size_t)cap * sizeof(uint32_t),
                                        PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        uint16_t *hc = (uint16_t *)mmap(NULL, (size_t)cap * sizeof(uint16_t),
                                        PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        uint16_t *ls = (uint16_t *)mmap(NULL, (size_t)cap * sizeof(uint16_t),
                                        PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        uint8_t  *mw = (uint8_t *)mmap(NULL, (size_t)cap * sizeof(uint8_t),
                                       PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (rm == MAP_FAILED || hc == MAP_FAILED || ls == MAP_FAILED || mw == MAP_FAILED) {
            if (rm != MAP_FAILED) munmap(rm, (size_t)cap * sizeof(uint32_t));
            if (hc != MAP_FAILED) munmap(hc, (size_t)cap * sizeof(uint16_t));
            if (ls != MAP_FAILED) munmap(ls, (size_t)cap * sizeof(uint16_t));
            if (mw != MAP_FAILED) munmap(mw, (size_t)cap * sizeof(uint8_t));
            return 0;
        }
        memset(rm, 0xFF, (size_t)cap * sizeof(uint32_t));
        memset(mw, 0xFF, (size_t)cap * sizeof(uint8_t));
        pgsp_rank_map[aid]    = rm;
        pgsp_hit_cnt[aid]     = hc;
        pgsp_last_sample[aid] = ls;
        pgsp_min_wave[aid]    = mw;
        pgsp_rec_map_cap[aid] = cap;
    }
    if (cfg_pgsp_hops > 0 && !pgsp_fanin[aid]) {
        uint16_t *fi = (uint16_t *)mmap(NULL, (size_t)cap * sizeof(uint16_t),
                                        PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        uint16_t *fs = (uint16_t *)mmap(NULL, (size_t)cap * sizeof(uint16_t),
                                        PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        uint16_t *bs = (uint16_t *)mmap(NULL, (size_t)cap * sizeof(uint16_t),
                                        PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (fi == MAP_FAILED || fs == MAP_FAILED || bs == MAP_FAILED) {
            if (fi != MAP_FAILED) munmap(fi, (size_t)cap * sizeof(uint16_t));
            if (fs != MAP_FAILED) munmap(fs, (size_t)cap * sizeof(uint16_t));
            if (bs != MAP_FAILED) munmap(bs, (size_t)cap * sizeof(uint16_t));
            return 0;
        }
        pgsp_fanin[aid]        = fi;
        pgsp_fanin_sid[aid]    = fs;
        pgsp_bfs_seen_sid[aid] = bs;
    }
    return 1;
}

static inline size_t pgsp_hw_bytes(void) {
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    size_t hw  = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    return (hw < psz) ? hw : psz;
}

static inline int pgsp_resolve_live_slot(const void *p, uintptr_t pbase, size_t hw_bytes,
                                         uint32_t max_inner_off,
                                         uint16_t *out_aid, uint32_t *out_ord,
                                         uint8_t **out_base, uint32_t *out_ssz) {
    if (!p || !pgsp_slab_ord || (((uintptr_t)p & 7ULL) != 0ULL)) return 0;
    uint32_t tot_pages = __atomic_load_n(&pool_total_pages, __ATOMIC_ACQUIRE);
    uintptr_t off = (uintptr_t)p - pbase;
    if (off >= hw_bytes) return 0;
    uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
    if (pidx >= tot_pages) return 0;
    uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
    if (pkind != KIND_SLAB_HEAD && pkind != KIND_SLAB_TAIL) return 0;
    uint32_t head = __atomic_load_n(&page_metas[pidx].head_page, __ATOMIC_ACQUIRE);
    if (head >= tot_pages) return 0;
    PageMeta *pm = &page_metas[head];
    if (__atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD) return 0;
    uint16_t aid = __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE);
    if (aid >= MAX_ARENAS || arenas[aid].is_nursery || arena_sym_start[aid] == 0) return 0;
    uint32_t spages = __atomic_load_n(&pm->slab_pages, __ATOMIC_ACQUIRE);
    uint32_t bias = __atomic_load_n(&pm->base_bias, __ATOMIC_ACQUIRE);
    uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + bias;
    if (spages == 0 || off < slab_data_off) return 0;
    uintptr_t coff = off - slab_data_off;
    if (coff >= ((uintptr_t)spages << PAGE_SHIFT)) return 0;
    uint32_t ssz = arenas[aid].slot_size;
    if (ssz == 0) return 0;
    uint32_t slot = (uint32_t)(((uint64_t)coff * arenas[aid].magic_mul) >> 40);
    while (slot > 0 && (size_t)slot * ssz > coff) slot--;
    if (slot >= __atomic_load_n(&pm->num_slots, __ATOMIC_ACQUIRE)) return 0;
    uintptr_t inner_off = coff - (size_t)slot * ssz;
    if (inner_off > (uintptr_t)max_inner_off) return 0;
    uint64_t *bm = __atomic_load_n(&pm->bm, __ATOMIC_ACQUIRE);
    if (!bm || (slot >> 6) >= bm[-1]) return 0;
    if ((__atomic_load_n(&bm[slot >> 6], __ATOMIC_ACQUIRE) & (1ULL << (slot & 63U))) != 0ULL) {
        return 0;
    }
    uint32_t *sord = __atomic_load_n(&pgsp_slab_ord[head], __ATOMIC_ACQUIRE);
    if (!sord || slot >= (((const PgspOrdHdr *)sord) - 1)->cap) return 0;
    uint32_t ord = sord[slot];
    uint32_t cap = pgsp_rec_snap_ord[aid];
    if (ord == 0xFFFFFFFFU || ord >= cap) return 0;
    if (__atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD ||
        __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE) != aid ||
        __atomic_load_n(&pm->base_bias, __ATOMIC_ACQUIRE) != bias) {
        return 0;
    }

    *out_aid  = aid;
    *out_ord  = ord;
    *out_base = (uint8_t *)(pbase + slab_data_off + (size_t)slot * ssz);
    *out_ssz  = ssz;
    return 1;
}

static inline void pgsp_record_slot(uint16_t aid, uint32_t ord, uint16_t sid, uint8_t wave) {
    uint32_t cap = pgsp_rec_snap_ord[aid];
    if (ord >= cap) return;
    if (!pgsp_ensure_arena_rec(aid, cap)) return;
    if (__builtin_expect(pgsp_trace.active, 0)) pgsp_trace_add(aid, ord, wave);
    // Critical-path priority: earlier wave overrides rank assignment so e.g. ENM/FFM/HBM
    // (wave 4/5) never hijack first-sight order on arenas shared with EOL (wave 0/1).
    if (pgsp_rank_map[aid][ord] == 0xFFFFFFFFU || wave < pgsp_min_wave[aid][ord]) {
        pgsp_rank_map[aid][ord] = pgsp_rank_next[aid]++;
        pgsp_min_wave[aid][ord] = wave;
    }
    if ((cfg_pgsp_hops > 0 && wave == 0U) ||
        (cfg_pgsp_hops == 0 && (wave == 0U || wave == 2U))) {
        pgsp_has_w0[aid] = 1U;
    }
    if (pgsp_last_sample[aid][ord] != sid) {
        pgsp_last_sample[aid][ord] = sid;
        uint16_t h = pgsp_hit_cnt[aid][ord];
        if (h < 65535U) h++;
        pgsp_hit_cnt[aid][ord] = h;
        if (h > pgsp_max_hits[aid]) pgsp_max_hits[aid] = h;
    }
    if (wave < 8U) pgsp_bfs_wave_hits[wave]++;
}

static void pgsp_record_ptr(const void *p, uint16_t sample_id, uint8_t wave) {
    if (!p || !pgsp_slab_ord) return;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (off >= psz) return;
    uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
    uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
    if (pkind != KIND_SLAB_HEAD && pkind != KIND_SLAB_TAIL) return;
    uint32_t head = page_metas[pidx].head_page;
    PageMeta *pm = &page_metas[head];
    uint16_t aid = pm->arena_id;
    if (aid >= MAX_ARENAS || arenas[aid].is_nursery || arena_sym_start[aid] == 0) return;
    uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
    if (off < slab_data_off) return;
    uintptr_t coff = off - slab_data_off;
    uint32_t ssz = arenas[aid].slot_size;
    uint32_t slot = (uint32_t)(((uint64_t)coff * arenas[aid].magic_mul) >> 40);
    while (slot > 0 && (size_t)slot * ssz > coff) slot--;
    if (slot >= pm->num_slots) return;
    uint32_t *sord = __atomic_load_n(&pgsp_slab_ord[head], __ATOMIC_ACQUIRE);
    if (!sord || slot >= (((const PgspOrdHdr *)sord) - 1)->cap) return;
    uint32_t ord = sord[slot];
    uint32_t cap = pgsp_rec_snap_ord[aid];
    if (ord == 0xFFFFFFFFU || ord >= cap) return;
    pgsp_record_slot(aid, ord, sample_id, wave);
}

static void pgsp_flush_bfs(void);

static inline void pgsp_enqueue_w0(const void *p, uintptr_t pbase, size_t hw_bytes,
                                   uint16_t sid, uint32_t t) {
    if (pgsp_w0_len > 0U && t != pgsp_w0_tick) {
        pgsp_flush_bfs();
    }
    uint16_t aid = 0;
    uint32_t ord = 0, ssz = 0;
    uint8_t *obj_base = NULL;
    if (!pgsp_resolve_live_slot(p, pbase, hw_bytes, UINT32_MAX, &aid, &ord, &obj_base, &ssz)) {
        return;
    }
    pgsp_record_slot(aid, ord, sid, 0U);
    if (!pgsp_q_a && !pgsp_ensure_bfs_queues()) return;
    if (pgsp_w0_len == 0U) {
        pgsp_w0_sid  = sid;
        pgsp_w0_tick = t;
    }
    if (pgsp_bfs_seen_sid[aid] && pgsp_bfs_seen_sid[aid][ord] != sid &&
        pgsp_w0_len < PGSP_BFS_MAX_NODES) {
        pgsp_bfs_seen_sid[aid][ord] = sid;
        uint32_t scan_max = (uint32_t)cfg_pgsp_scan_max;
        pgsp_q_a[pgsp_w0_len].obj        = obj_base;
        pgsp_q_a[pgsp_w0_len].ord        = ord;
        pgsp_q_a[pgsp_w0_len].aid        = aid;
        pgsp_q_a[pgsp_w0_len].scan_bytes = (uint16_t)((ssz <= scan_max) ? ssz : 0U);
        pgsp_w0_len++;
    }
}

static void pgsp_flush_bfs(void) {
    uint32_t cur_len = pgsp_w0_len;
    if (cur_len == 0U || cfg_pgsp_hops <= 0 || !pgsp_q_a || !pgsp_q_b) {
        pgsp_w0_len = 0U;
        return;
    }
    const uint16_t sid       = pgsp_w0_sid;
    const uintptr_t pbase    = (uintptr_t)pool_base;
    const uint32_t max_hops  = (uint32_t)cfg_pgsp_hops;
    const uint16_t hub_cap   = (uint16_t)cfg_pgsp_hub_cap;
    const uint32_t inner_max = (uint32_t)cfg_pgsp_inner_max;
    const uint32_t scan_max  = (uint32_t)cfg_pgsp_scan_max;

    PgspBfsNode *cur = pgsp_q_a;
    PgspBfsNode *nxt = pgsp_q_b;

    for (uint32_t wave = 1U; wave <= max_hops; wave++) {
        uint32_t nxt_len = 0U;
        size_t hw_bytes = pgsp_hw_bytes();
        pgsp_bfs_waves_run++;

        for (uint32_t i = 0; i < cur_len; i++) {
            PgspBfsNode n = cur[i];
            if (n.scan_bytes == 0U) continue;
            if (wave >= 2U && hub_cap > 0U && pgsp_fanin_sid[n.aid] &&
                pgsp_fanin_sid[n.aid][n.ord] == sid &&
                pgsp_fanin[n.aid][n.ord] > hub_cap) {
                pgsp_bfs_hub_skips++;
                continue;
            }
            uint16_t vaid = 0;
            uint32_t vord = 0, vssz = 0;
            uint8_t *vbase = NULL;
            if (!pgsp_resolve_live_slot(n.obj, pbase, hw_bytes, 0U, &vaid, &vord, &vbase, &vssz) ||
                vaid != n.aid || vord != n.ord || vbase != n.obj) {
                continue;
            }

            const uintptr_t *words = (const uintptr_t *)n.obj;
            uint32_t nw = (uint32_t)(n.scan_bytes >> 3);
            for (uint32_t j = 0; j < nw; j++) {
                uintptr_t cand = words[j];
                if ((cand & 7ULL) != 0ULL) continue;
                if ((cand - pbase) >= hw_bytes) continue;

                uint16_t taid = 0;
                uint32_t tord = 0, tssz = 0;
                uint8_t *tbase = NULL;
                if (!pgsp_resolve_live_slot((const void *)cand, pbase, hw_bytes, inner_max,
                                            &taid, &tord, &tbase, &tssz)) {
                    continue;
                }
                if (taid == n.aid && tord == n.ord) continue;

                if (cand == (uintptr_t)tbase) {
                    if (j + 2U < nw && words[j + 1U] >= cand && words[j + 2U] >= words[j + 1U] &&
                        (words[j + 2U] - cand) <= (uintptr_t)tssz) {
                        j += 2U;
                    } else if (j + 1U < nw && words[j + 1U] > cand &&
                               (words[j + 1U] - cand) <= (uintptr_t)tssz) {
                        j += 1U;
                    }
                }

                pgsp_record_slot(taid, tord, sid, (uint8_t)wave);
                if (pgsp_fanin_sid[taid]) {
                    if (pgsp_fanin_sid[taid][tord] != sid) {
                        pgsp_fanin_sid[taid][tord] = sid;
                        pgsp_fanin[taid][tord] = 1U;
                    } else if (pgsp_fanin[taid][tord] < 65535U) {
                        pgsp_fanin[taid][tord]++;
                    }
                }
                if (wave < max_hops && pgsp_bfs_seen_sid[taid] &&
                    pgsp_bfs_seen_sid[taid][tord] != sid &&
                    nxt_len < PGSP_BFS_MAX_NODES) {
                    pgsp_bfs_seen_sid[taid][tord] = sid;
                    if (tssz <= scan_max) {
                        nxt[nxt_len].obj        = tbase;
                        nxt[nxt_len].ord        = tord;
                        nxt[nxt_len].aid        = taid;
                        nxt[nxt_len].scan_bytes = (uint16_t)tssz;
                        nxt_len++;
                    }
                }
            }
        }

        PgspBfsNode *tmp = cur;
        cur = nxt;
        nxt = tmp;
        cur_len = nxt_len;
        if (cur_len == 0U) break;
    }

    pgsp_w0_len = 0U;
}

static void pgsp_maybe_snapshot(uint32_t t) {
    if (!__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) && t >= (uint32_t)cfg_pgsp_start) {
        futex_lock(&pgsp_rec_lock);
        if (!pgsp_snapped) {
            uint16_t na = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);
            for (uint16_t a = 0; a < na; a++) {
                pgsp_rec_snap_ord[a] = __atomic_load_n(&pgsp_rec_ord[a], __ATOMIC_ACQUIRE);
            }
            __atomic_store_n(&pgsp_snapped, 1, __ATOMIC_RELEASE);
        }
        futex_unlock(&pgsp_rec_lock);
    }
}

static inline void pgsp_record_plan_children(const FaListPlan *plan, const void *node,
                                             uint16_t sid, uintptr_t pbase, size_t hw_bytes,
                                             uint8_t child_wave) {
    if (!plan || !plan->uniform || plan->n_children == 0U) return;
    const uint8_t *ent = (const uint8_t *)node - (size_t)plan->node_off;
    if (!fa_safe_mem(ent, plan->body_bytes, pbase, hw_bytes)) return;
    for (uint8_t c = 0; c < plan->n_children; c++) {
        const FaChildSpec *cs = &plan->ch[c];
        if ((size_t)cs->off + 8ULL > (size_t)plan->body_bytes) continue;
        const void *cp = *(const void *const *)(ent + cs->off);
        if (!fa_safe_mem(cp, 8ULL, pbase, hw_bytes)) continue;
        pgsp_record_ptr(cp, sid, child_wave);
        if (cs->has_sub) {
            uint16_t caid = 0;
            uint8_t *cbase = NULL;
            uint32_t cssz = 0, cinner = 0;
            if (fa_resolve_live_slot_info(cp, pbase, hw_bytes, 0U, &caid, &cbase, &cssz, &cinner) &&
                (size_t)cs->sub_off + 8ULL <= cssz &&
                fa_safe_mem(cbase + cs->sub_off, 8ULL, pbase, hw_bytes)) {
                const void *sub = *(const void *const *)(cbase + cs->sub_off);
                if (fa_safe_mem(sub, 8ULL, pbase, hw_bytes)) {
                    pgsp_record_ptr(sub, sid, child_wave);
                    if (cs->has_sub2) {
                        uint16_t said = 0;
                        uint8_t *sbase = NULL;
                        uint32_t sssz = 0, sinner = 0;
                        if (fa_resolve_live_slot_info(sub, pbase, hw_bytes, 0U, &said, &sbase, &sssz, &sinner) &&
                            (size_t)cs->sub2_off + 8ULL <= sssz &&
                            fa_safe_mem(sbase + cs->sub2_off, 8ULL, pbase, hw_bytes)) {
                            const void *sub2 = *(const void *const *)(sbase + cs->sub2_off);
                            if (fa_safe_mem(sub2, 8ULL, pbase, hw_bytes)) pgsp_record_ptr(sub2, sid, child_wave);
                        }
                    }
                }
            }
        }
    }
}

// A manager may stop running mid-recording. A repeated surface without
// another CBM callback hands the clock to EOL for the rest of this map.
static int pgsp_eol_tick_advance(void *arr) {
    if (pgsp_step_clock) return 0;
    int eol = pgsp_clock_is(PGSP_CLOCK_EOL);
    if (!eol && !pgsp_clock_is(PGSP_CLOCK_CBM)) return 0;
    futex_lock(&pgsp_rec_lock);
    if (!eol) {
        uint32_t tick = __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE);
        if (tick != pgsp_last_cbm_tick) pgsp_tick_arr_cnt = 0;
        pgsp_last_cbm_tick = tick;
    }
    int fresh = eol && pgsp_tick_arr_cnt == 0U;
    for (uint32_t i = 0; i < pgsp_tick_arr_cnt && !fresh; i++) {
        if (pgsp_tick_arrs[i] == arr) fresh = 1;
    }
    if (fresh) {
        if (!eol) __atomic_store_n(&pgsp_clock, PGSP_CLOCK_EOL, __ATOMIC_RELEASE);
        pgsp_tick_arr_cnt = 0U;
    }
    if (pgsp_tick_arr_cnt < PGSP_TICK_ARRS) pgsp_tick_arrs[pgsp_tick_arr_cnt++] = arr;
    futex_unlock(&pgsp_rec_lock);
    return fresh;
}

static inline int pgsp_resolve_rec_slot(const void *p, uintptr_t pbase, size_t hw_bytes,
                                        uint16_t *out_aid, uint32_t *out_ord,
                                        uint8_t **out_base, uint32_t *out_ssz) {
    if (!p || !pgsp_slab_ord || (((uintptr_t)p & 7ULL) != 0ULL)) return 0;
    uint32_t tot_pages = __atomic_load_n(&pool_total_pages, __ATOMIC_ACQUIRE);
    uintptr_t off = (uintptr_t)p - pbase;
    if (off >= hw_bytes) return 0;
    uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
    if (pidx >= tot_pages) return 0;
    uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
    if (pkind != KIND_SLAB_HEAD && pkind != KIND_SLAB_TAIL) return 0;
    uint32_t head = __atomic_load_n(&page_metas[pidx].head_page, __ATOMIC_ACQUIRE);
    if (head >= tot_pages) return 0;
    PageMeta *pm = &page_metas[head];
    if (__atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD) return 0;
    uint16_t aid = __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE);
    if (aid >= MAX_ARENAS || arenas[aid].is_nursery || arena_sym_start[aid] == 0) return 0;
    uint32_t spages = __atomic_load_n(&pm->slab_pages, __ATOMIC_ACQUIRE);
    uint32_t bias = __atomic_load_n(&pm->base_bias, __ATOMIC_ACQUIRE);
    uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + bias;
    if (spages == 0 || off < slab_data_off) return 0;
    uintptr_t coff = off - slab_data_off;
    if (coff >= ((uintptr_t)spages << PAGE_SHIFT)) return 0;
    uint32_t ssz = arenas[aid].slot_size;
    if (ssz == 0) return 0;
    uint32_t slot = (uint32_t)(((uint64_t)coff * arenas[aid].magic_mul) >> 40);
    while (slot > 0 && (size_t)slot * ssz > coff) slot--;
    if (slot >= __atomic_load_n(&pm->num_slots, __ATOMIC_ACQUIRE)) return 0;
    if (coff != (size_t)slot * ssz) return 0;
    uint32_t *sord = __atomic_load_n(&pgsp_slab_ord[head], __ATOMIC_ACQUIRE);
    if (!sord || slot >= (((const PgspOrdHdr *)sord) - 1)->cap) return 0;
    uint32_t ord = sord[slot];
    if (ord == 0xFFFFFFFFU) return 0;
    *out_aid  = aid;
    *out_ord  = ord;
    *out_base = (uint8_t *)(pbase + slab_data_off + (size_t)slot * ssz);
    *out_ssz  = ssz;
    return 1;
}

static inline uint64_t pgsp_morton2d_u32(uint32_t x, uint32_t y) {
    uint64_t xx = (uint64_t)x;
    uint64_t yy = (uint64_t)y;
    xx = (xx | (xx << 16)) & 0x0000FFFF0000FFFFULL;
    xx = (xx | (xx << 8))  & 0x00FF00FF00FF00FFULL;
    xx = (xx | (xx << 4))  & 0x0F0F0F0F0F0F0F0FULL;
    xx = (xx | (xx << 2))  & 0x3333333333333333ULL;
    xx = (xx | (xx << 1))  & 0x5555555555555555ULL;
    yy = (yy | (yy << 16)) & 0x0000FFFF0000FFFFULL;
    yy = (yy | (yy << 8))  & 0x00FF00FF00FF00FFULL;
    yy = (yy | (yy << 4))  & 0x0F0F0F0F0F0F0F0FULL;
    yy = (yy | (yy << 2))  & 0x3333333333333333ULL;
    yy = (yy | (yy << 1))  & 0x5555555555555555ULL;
    return xx | (yy << 1);
}

static inline int pgsp_chunk_item_less(const PgspChunkSortItem *a, const PgspChunkSortItem *b) {
    if (a->tier != b->tier) return a->tier < b->tier;
    if (a->surf_rank != b->surf_rank) return a->surf_rank < b->surf_rank;
    if (a->morton != b->morton) return a->morton < b->morton;
    return a->ord < b->ord;
}

static void pgsp_chunk_heapsort(PgspChunkSortItem *arr, size_t n) {
    if (n < 2U) return;
    for (size_t i = n / 2U; i > 0U; i--) {
        size_t root = i - 1U;
        for (;;) {
            size_t child = root * 2U + 1U;
            if (child >= n) break;
            if (child + 1U < n && pgsp_chunk_item_less(&arr[child], &arr[child + 1U])) {
                child++;
            }
            if (!pgsp_chunk_item_less(&arr[root], &arr[child])) break;
            PgspChunkSortItem tmp = arr[root];
            arr[root] = arr[child];
            arr[child] = tmp;
            root = child;
        }
    }
    for (size_t end = n - 1U; end > 0U; end--) {
        PgspChunkSortItem tmp = arr[0];
        arr[0] = arr[end];
        arr[end] = tmp;
        size_t root = 0U;
        for (;;) {
            size_t child = root * 2U + 1U;
            if (child >= end) break;
            if (child + 1U < end && pgsp_chunk_item_less(&arr[child], &arr[child + 1U])) {
                child++;
            }
            if (!pgsp_chunk_item_less(&arr[root], &arr[child])) break;
            PgspChunkSortItem t2 = arr[root];
            arr[root] = arr[child];
            arr[child] = t2;
            root = child;
        }
    }
}

static inline uint64_t pgsp_chunk_coord_hash(uint16_t surf_id, int32_t x, int32_t y) {
    uint64_t k = ((uint64_t)surf_id << 48) ^
                 (((uint64_t)(uint32_t)x & 0xFFFFFFULL) << 24) ^
                 ((uint64_t)(uint32_t)y & 0xFFFFFFULL);
    return hash64(k);
}

static void hook_chunk_ctor(void *self, void *surf, const int32_t *pos, void *a4, void *a5, void *a6) {
    int32_t cx = pos ? pos[0] : 0;
    int32_t cy = pos ? pos[1] : 0;
    ((pgsp_chunk_ctor_fn)orig_chunk_ctor)(self, surf, pos, a4, a5, a6);
    if (!__atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) ||
        !self || !pos) {
        return;
    }
    uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = pgsp_hw_bytes();
    futex_lock(&pgsp_rec_lock);
    if (!pgsp_snapped) {
        uint16_t aid = 0;
        uint32_t ord = 0, ssz = 0;
        uint8_t *base = NULL;
        if (pgsp_resolve_rec_slot(self, pbase, hw_bytes, &aid, &ord, &base, &ssz) &&
            base == (uint8_t *)self && ssz >= 1024U) {
            if (!pgsp_chunk_nodes_cal) {
                for (uint32_t off = 0U; off + 16U <= ssz; off += 8U) {
                    uintptr_t expect = (uintptr_t)(base + off);
                    uintptr_t w0 = *(const uintptr_t *)(base + off);
                    uintptr_t w1 = *(const uintptr_t *)(base + off + 8U);
                    if (w0 == expect && w1 == expect) {
                        pgsp_chunk_node_offs[0] = (uint16_t)off;
                        pgsp_chunk_node_cnt = 1U;
                        if (off + 32U <= ssz) {
                            uintptr_t expect2 = (uintptr_t)(base + off + 16U);
                            uintptr_t w2 = *(const uintptr_t *)(base + off + 16U);
                            uintptr_t w3 = *(const uintptr_t *)(base + off + 24U);
                            if (w2 == expect2 && w3 == expect2) {
                                pgsp_chunk_node_offs[1] = (uint16_t)(off + 16U);
                                pgsp_chunk_node_cnt = 2U;
                            }
                        }
                        pgsp_chunk_nodes_cal = 1U;
                        break;
                    }
                }
            }
            if (!pgsp_chunks) {
                size_t cbytes = (size_t)PGSP_CHUNK_MAX * sizeof(PgspChunkRec);
                void *m = mmap(NULL, cbytes, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
                if (m != MAP_FAILED) pgsp_chunks = (PgspChunkRec *)m;
            }
            if (pgsp_chunks && pgsp_chunk_cnt < PGSP_CHUNK_MAX) {
                uint16_t surf_id = PGSP_CHUNK_MAX_SURFS - 1U;
                uint32_t found = 0;
                for (uint32_t s = 0; s < pgsp_chunk_surf_cnt; s++) {
                    if (pgsp_chunk_surfs[s] == surf) {
                        surf_id = (uint16_t)s;
                        found = 1U;
                        break;
                    }
                }
                if (!found && pgsp_chunk_surf_cnt < PGSP_CHUNK_MAX_SURFS - 1U) {
                    surf_id = (uint16_t)pgsp_chunk_surf_cnt;
                    pgsp_chunk_surfs[pgsp_chunk_surf_cnt++] = surf;
                }
                PgspChunkRec *r = &pgsp_chunks[pgsp_chunk_cnt++];
                r->ptr         = base;
                r->ord         = ord;
                r->x           = cx;
                r->y           = cy;
                r->aid         = aid;
                r->surf_id     = surf_id;
                r->active_hits = 0U;
                r->pad         = 0U;
                pgsp_arena_is_chunk[aid] = 1U;
            }
        }
    }
    futex_unlock(&pgsp_rec_lock);
}

// Caller holds pgsp_rec_lock
static void pgsp_poll_chunks_locked(uint16_t sid) {
    if (!pgsp_chunks || pgsp_chunk_cnt == 0U || pgsp_chunk_node_cnt == 0U ||
        sid == 0U || sid == pgsp_chunk_last_poll_sid) {
        return;
    }
    pgsp_chunk_last_poll_sid = sid;
    uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = pgsp_hw_bytes();
    for (uint32_t i = 0; i < pgsp_chunk_cnt; i++) {
        PgspChunkRec *c = &pgsp_chunks[i];
        if (c->aid >= MAX_ARENAS || c->ord >= pgsp_rec_snap_ord[c->aid]) continue;
        uint16_t vaid = 0;
        uint32_t vord = 0, vssz = 0;
        uint8_t *vbase = NULL;
        if (!pgsp_resolve_live_slot(c->ptr, pbase, hw_bytes, 0U, &vaid, &vord, &vbase, &vssz) ||
            vaid != c->aid || vord != c->ord || vbase != c->ptr) {
            continue;
        }
        for (uint8_t n = 0; n < pgsp_chunk_node_cnt; n++) {
            uint16_t noff = pgsp_chunk_node_offs[n];
            if ((size_t)noff + 8ULL > (size_t)vssz) continue;
            uintptr_t expect = (uintptr_t)(c->ptr + noff);
            uintptr_t cur = *(const uintptr_t *)(c->ptr + noff);
            if (cur != expect) {
                if (c->active_hits < 65535U) c->active_hits++;
                break;
            }
        }
    }
}

static inline void pgsp_merge_list_plan(FaListPlan *dst, const FaListPlan *cand) {
    if (!dst || !cand || !cand->uniform) return;
    if (!dst->uniform || dst->state == 0U || dst->n_children == 0U) {
        *dst = *cand;
        return;
    }
    if (dst->node_off != cand->node_off) {
        if (cand->n_children > dst->n_children) *dst = *cand;
        return;
    }
    for (uint8_t ci = 0; ci < cand->n_children && dst->n_children < FA_MAX_CHILDREN; ci++) {
        int found = 0;
        for (uint8_t di = 0; di < dst->n_children; di++) {
            if (dst->ch[di].off == cand->ch[ci].off) {
                if (!dst->ch[di].has_sub && cand->ch[ci].has_sub) {
                    dst->ch[di].has_sub = cand->ch[ci].has_sub;
                    dst->ch[di].sub_off = cand->ch[ci].sub_off;
                    dst->ch[di].sub_lines = cand->ch[ci].sub_lines;
                }
                if (!dst->ch[di].has_sub2 && cand->ch[ci].has_sub2) {
                    dst->ch[di].has_sub2 = cand->ch[ci].has_sub2;
                    dst->ch[di].sub2_off = cand->ch[ci].sub2_off;
                    dst->ch[di].sub2_lines = cand->ch[ci].sub2_lines;
                }
                found = 1;
                break;
            }
        }
        if (!found) {
            dst->ch[dst->n_children++] = cand->ch[ci];
        }
    }
    if (cand->body_bytes > dst->body_bytes) dst->body_bytes = cand->body_bytes;
}

// Keep assigning process-wide allocation ordinals while waiting for a map.
// Only the sampling clock stops, including during deserialization.
static int pgsp_waiting_for_map;

static int pgsp_clock_enabled(void) {
    return __atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&pgsp_waiting_for_map, __ATOMIC_ACQUIRE);
}

static void pgsp_advance_clock(void) {
    if (!pgsp_clock_enabled()) return;
    uint32_t t = __atomic_add_fetch(&pgsp_tick, 1U, __ATOMIC_RELEASE);
    pgsp_maybe_snapshot(t);
    pgsp_maybe_finish_auto_record(t);
}

static void pgsp_record_eol_common(void *arr) {
    if (!pgsp_clock_enabled()) return;
    if (pgsp_eol_tick_advance(arr)) pgsp_advance_clock();
    uint32_t t = __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE);
    if (!__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE)) return;

    if (cfg_pgsp_hops > 0 && __atomic_load_n(&pgsp_w0_len, __ATOMIC_RELAXED) > 0U && t > pgsp_w0_tick) {
        futex_lock(&pgsp_rec_lock);
        if (pgsp_w0_len > 0U && t > pgsp_w0_tick) {
            pgsp_flush_bfs();
        }
        futex_unlock(&pgsp_rec_lock);
    }
    if (!pgsp_sample_active_tick(t)) return;

    const size_t list_count = (size_t)fa_eol.list_count;
    const size_t stride     = (size_t)fa_eol.entry_stride;
    uint16_t sid = pgsp_sample_id_for_tick(t);
    uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = pgsp_hw_bytes();
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);

    futex_lock(&pgsp_rec_lock);
    pgsp_trace_begin(t, 0);
    pgsp_poll_chunks_locked(sid);
    if (cfg_pgsp_hops > 0) {
        for (size_t k = 0; k < list_count; k++) {
            uint8_t *sent = (uint8_t *)arr + k * stride;
            void *node = *(void *const *)sent;
            size_t steps = 0;
            while (node && node != sent && steps < 4000000ULL) {
                if (!ptr_in_pool(node, pbase, psz)) break;
                pgsp_enqueue_w0(node, pbase, hw_bytes, sid, t);
                node = *(void *const *)node;
                steps++;
            }
        }
    } else {
        const int do_ch = cfg_pgsp_children;
        // Pass 1: record primary active entity lists in exact traversal order
        for (size_t k = 0; k < list_count; k++) {
            uint8_t *sent = (uint8_t *)arr + k * stride;
            void *node = *(void *const *)sent;
            uint32_t cur_cnt = *(const uint32_t *)(sent + fa_eol.count_off);
            if (pgsp_trace.active) {
                pgsp_trace.consumer = (uint16_t)k;
                pgsp_trace.position = 0;
                if (cur_cnt) pgsp_trace_add(UINT16_MAX, cur_cnt, 0); // surface signature
            }
            int want_cal = (pgsp_eol_plans[k].state == 0U ||
                            (pgsp_eol_plans[k].n_children == 0U && pgsp_eol_plans[k].runs_seen < 8U) ||
                            (cur_cnt >= 64U && cur_cnt > pgsp_eol_plan_cnt[k] * 4U));
            if (do_ch && node && node != sent && want_cal &&
                ptr_in_pool(node, pbase, hw_bytes)) {
                uint8_t prev_runs = pgsp_eol_plans[k].runs_seen;
                FaListPlan tmp_pl;
                if (fa_calibrate_list_plan(node, sent, 0, pbase, hw_bytes, &tmp_pl)) {
                    pgsp_merge_list_plan(&pgsp_eol_plans[k], &tmp_pl);
                    if (cur_cnt > pgsp_eol_plan_cnt[k]) pgsp_eol_plan_cnt[k] = cur_cnt;
                }
                pgsp_eol_plans[k].runs_seen = (prev_runs < 255U) ? (uint8_t)(prev_runs + 1U) : 255U;
            }
            size_t steps = 0;
            while (node && node != sent && steps < 4000000ULL) {
                if (!ptr_in_pool(node, pbase, psz)) break;
                if (pgsp_trace.active) pgsp_trace.position = (uint32_t)steps;
                pgsp_record_ptr(node, sid, 0U);
                node = *(void *const *)node;
                steps++;
            }
        }
        // Pass 2: record auto-discovered owned subobjects & targets without scrambling primary order
        if (do_ch) {
            for (size_t k = 0; k < list_count; k++) {
                const FaListPlan *pl = &pgsp_eol_plans[k];
                if (!pl->uniform || pl->n_children == 0U) continue;
                if (pgsp_trace.active) pgsp_trace.consumer = (uint16_t)k;
                uint8_t *sent = (uint8_t *)arr + k * stride;
                void *node = *(void *const *)sent;
                size_t steps = 0;
                while (node && node != sent && steps < 4000000ULL) {
                    if (!ptr_in_pool(node, pbase, psz)) break;
                    if (pgsp_trace.active) pgsp_trace.position = (uint32_t)steps;
                    pgsp_record_plan_children(pl, node, sid, pbase, hw_bytes, 1U);
                    node = *(void *const *)node;
                    steps++;
                }
            }
        }
    }
    pgsp_trace.active = 0;
    futex_unlock(&pgsp_rec_lock);
}

static void hook_eol_update_3arg(void *arr, int flag, void *iter) {
    fa_pin_on_tick();
    pgsp_record_eol_common(arr);
    ((pgsp_eol_3arg_fn)orig_eol_raw)(arr, flag, iter);
}

static void hook_eol_update_2arg(void *arr, void *iter) {
    fa_pin_on_tick();
    pgsp_record_eol_common(arr);
    ((pgsp_eol_2arg_fn)orig_eol_raw)(arr, iter);
}

static void pgsp_record_cbm_common(void *cbm_ptr) {
    if (!pgsp_clock_enabled()) return;
    if (pgsp_clock_is(PGSP_CLOCK_CBM)) pgsp_advance_clock();
    uint32_t t = __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) && pgsp_sample_active_tick(t)) {
            uint16_t sid = pgsp_sample_id_for_tick(t);
            uint8_t *cbm = (uint8_t *)cbm_ptr;
            void *const *begin = *(void *const *const *)(cbm + fa_cbm.begin_off);
            void *const *end   = *(void *const *const *)(cbm + fa_cbm.end_off);
            size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
            size_t hw_bytes = pgsp_hw_bytes();
            uintptr_t pbase = (uintptr_t)pool_base;
            futex_lock(&pgsp_rec_lock);
            pgsp_trace_begin(t, TRACE_CBM);
            pgsp_poll_chunks_locked(sid);
            if (cfg_pgsp_hops > 0) {
                for (void *const *p = begin; p < end; p++) {
                    void *obj = *p;
                    if (!ptr_in_pool(obj, pbase, psz)) continue;
                    pgsp_enqueue_w0(obj, pbase, hw_bytes, sid, t);
                }
            } else {
                const int do_ch = cfg_pgsp_children && fa_cbm.goocb_valid;
                if (do_ch && !pgsp_cn_cal) {
                    // Multi-sample CircuitNetwork child-offset auto-discovery (up to 32 distinct nets)
                    uint8_t  *cn_objs[32];
                    uint16_t  cn_aids[32];
                    int cn_n = 0;
                    uint32_t min_cn_ssz = UINT32_MAX;
                    for (void *const *p = begin; p < end && cn_n < 32; p++) {
                        void *obj = *p;
                        if (!ptr_in_pool(obj, pbase, psz)) continue;
                        uintptr_t vt = *(const uintptr_t *)obj;
                        int32_t delta = 0;
                        uint32_t is_goocb = 0;
                        cb_lookup_vt(cb_vt_cache, vt, &delta, &is_goocb, NULL);
                        if (!is_goocb) continue;
                        const uint8_t *cb = (const uint8_t *)obj + fa_cbm.goocb_delta;
                        if (!ptr_in_pool(cb, pbase, psz)) continue;
                        const void *nets[2] = {
                            *(const void *const *)(cb + fa_cbm.goocb_red_off),
                            *(const void *const *)(cb + fa_cbm.goocb_grn_off)
                        };
                        for (int ni = 0; ni < 2 && cn_n < 32; ni++) {
                            if (!ptr_in_pool(nets[ni], pbase, hw_bytes)) continue;
                            uint16_t raid = 0;
                            uint8_t *rbase = NULL;
                            uint32_t rssz = 0, rinner = 0;
                            if (!fa_resolve_live_slot_info(nets[ni], pbase, hw_bytes, 0U,
                                                           &raid, &rbase, &rssz, &rinner)) continue;
                            int dup = 0;
                            for (int d = 0; d < cn_n; d++) {
                                if (cn_objs[d] == rbase) { dup = 1; break; }
                            }
                            if (dup) continue;
                            cn_objs[cn_n] = rbase;
                            cn_aids[cn_n] = raid;
                            if (rssz < min_cn_ssz) min_cn_ssz = rssz;
                            cn_n++;
                        }
                    }
                    if (cn_n >= 8 && min_cn_ssz >= 16U) {
                        uint32_t slim = (min_cn_ssz < 64U) ? (min_cn_ssz & ~7U) : 64U;
                        uintptr_t prev_c[32];
                        uint32_t  prev_s[32];
                        memset(prev_c, 0, sizeof(prev_c));
                        memset(prev_s, 0, sizeof(prev_s));
                        for (uint32_t off = 0U; off + 8U <= slim && pgsp_cn_noffs < 4U; off += 8U) {
                            int vcnt = 0, dcnt = 0, vtail = 0;
                            uintptr_t seen[32];
                            for (int i = 0; i < cn_n; i++) {
                                uintptr_t raw = *(const uintptr_t *)(cn_objs[i] + off);
                                if ((raw & 7ULL) != 0ULL || (raw - pbase) >= hw_bytes) {
                                    prev_c[i] = 0; prev_s[i] = 0; continue;
                                }
                                if (prev_c[i] != 0 && raw >= prev_c[i] &&
                                    ((raw - prev_c[i]) < (uintptr_t)prev_s[i] ||
                                     ((raw - prev_c[i]) == (uintptr_t)prev_s[i] &&
                                      off + 16U <= slim &&
                                      *(const uintptr_t *)(cn_objs[i] + off + 8U) == raw))) {
                                    vtail++;
                                    prev_c[i] = raw;
                                    continue;
                                }
                                uint16_t taid = 0;
                                uint8_t *tbase = NULL;
                                uint32_t tssz = 0, tinner = 0;
                                if (!fa_resolve_live_slot_info((const void *)raw, pbase, hw_bytes, 0U,
                                                               &taid, &tbase, &tssz, &tinner) ||
                                    taid == cn_aids[i] || tssz >= 4096U) {
                                    prev_c[i] = 0; prev_s[i] = 0; continue;
                                }
                                prev_c[i] = raw;
                                prev_s[i] = tssz;
                                int dup = 0;
                                for (int d = 0; d < dcnt; d++) {
                                    if (seen[d] == (uintptr_t)tbase) { dup = 1; break; }
                                }
                                if (!dup && dcnt < 32) seen[dcnt++] = (uintptr_t)tbase;
                                vcnt++;
                            }
                            if (vcnt >= 4 && dcnt * 4 >= vcnt && vtail * 2 < vcnt) {
                                pgsp_cn_offs[pgsp_cn_noffs++] = (uint16_t)off;
                            }
                        }
                        pgsp_cn_cal = 1U;
                    }
                }
                for (void *const *p = begin; p < end; p++) {
                    void *obj = *p;
                    if (!fa_safe_mem(obj, 8ULL, pbase, hw_bytes)) continue;
                    pgsp_record_ptr(obj, sid, 2U);
                    if (do_ch) {
                        uintptr_t vt = *(const uintptr_t *)obj;
                        int32_t delta = 0;
                        uint32_t is_goocb = 0;
                        cb_lookup_vt(cb_vt_cache, vt, &delta, &is_goocb, NULL);
                        if (is_goocb) {
                            const uint8_t *cb = (const uint8_t *)obj + fa_cbm.goocb_delta;
                            size_t cb_need = (size_t)(fa_cbm.goocb_red_off > fa_cbm.goocb_grn_off ? fa_cbm.goocb_red_off : fa_cbm.goocb_grn_off) + 8ULL;
                            if (fa_safe_mem(cb, cb_need, pbase, hw_bytes)) {
                                const uint8_t *red = *(const uint8_t *const *)(cb + fa_cbm.goocb_red_off);
                                if (fa_safe_mem(red, 8ULL, pbase, hw_bytes)) {
                                    pgsp_record_ptr(red, sid, 3U);
                                    for (uint8_t ci = 0; ci < pgsp_cn_noffs; ci++) {
                                        if (!fa_safe_mem(red + pgsp_cn_offs[ci], 8ULL, pbase, hw_bytes)) continue;
                                        const void *rsig = *(const void *const *)(red + pgsp_cn_offs[ci]);
                                        if (fa_safe_mem(rsig, 8ULL, pbase, hw_bytes)) pgsp_record_ptr(rsig, sid, 3U);
                                    }
                                }
                                const uint8_t *grn = *(const uint8_t *const *)(cb + fa_cbm.goocb_grn_off);
                                if (fa_safe_mem(grn, 8ULL, pbase, hw_bytes)) {
                                    pgsp_record_ptr(grn, sid, 3U);
                                    for (uint8_t ci = 0; ci < pgsp_cn_noffs; ci++) {
                                        if (!fa_safe_mem(grn + pgsp_cn_offs[ci], 8ULL, pbase, hw_bytes)) continue;
                                        const void *gsig = *(const void *const *)(grn + pgsp_cn_offs[ci]);
                                        if (fa_safe_mem(gsig, 8ULL, pbase, hw_bytes)) pgsp_record_ptr(gsig, sid, 3U);
                                    }
                                }
                            }
                        }
                    }
                }
            }
            pgsp_trace.active = 0;
            futex_unlock(&pgsp_rec_lock);
        }
}

static void hook_cbm_record(void *cbm_ptr, uint32_t worker_idx) {
    if (worker_idx == 0U) {
        pgsp_record_cbm_common(cbm_ptr);
    }
    orig_cbm_update(cbm_ptr, worker_idx);
}

static void pgsp_record_tlm_groups(void *const *gb, void *const *ge, uint32_t t) {
    if (!__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) || !pgsp_sample_active_tick(t)) return;
    if (!gb || !ge || ge <= gb) return;
    uint16_t sid = pgsp_sample_id_for_tick(t);
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    size_t hw_bytes = pgsp_hw_bytes();
    uintptr_t pbase = (uintptr_t)pool_base;
    const size_t sent_off = (size_t)fa_tlm.grp_sent_off;

    futex_lock(&pgsp_rec_lock);
    pgsp_trace_begin(t, TRACE_TLM);
    pgsp_poll_chunks_locked(sid);
    if (cfg_pgsp_hops > 0) {
        for (void *const *gp = gb; gp < ge; gp++) {
            uint8_t *grp = (uint8_t *)(*gp);
            if (!ptr_in_pool(grp, pbase, psz)) continue;
            uint8_t *sent = grp + sent_off;
            void *node = *(void *const *)sent;
            size_t steps = 0;
            while (node && node != sent && steps < 4000000ULL) {
                if (!ptr_in_pool(node, pbase, psz)) break;
                pgsp_enqueue_w0(node, pbase, hw_bytes, sid, t);
                node = *(void *const *)node;
                steps++;
            }
        }
    } else {
        const int do_ch = cfg_pgsp_children;
        // Pass 1: record primary active TransportLine list order
        for (void *const *gp = gb; gp < ge; gp++) {
            uint8_t *grp = (uint8_t *)(*gp);
            if (!ptr_in_pool(grp, pbase, psz)) continue;
            uint8_t *sent = grp + sent_off;
            void *node = *(void *const *)sent;
            if (do_ch && node && node != sent &&
                (pgsp_tlm_plan.state == 0U ||
                 (pgsp_tlm_plan.n_children == 0U && pgsp_tlm_plan.runs_seen < 8U)) &&
                ptr_in_pool(node, pbase, hw_bytes)) {
                uint8_t prev_runs = pgsp_tlm_plan.runs_seen;
                (void)fa_calibrate_list_plan(node, sent, 1, pbase, hw_bytes, &pgsp_tlm_plan);
                pgsp_tlm_plan.runs_seen = (prev_runs < 255U) ? (uint8_t)(prev_runs + 1U) : 255U;
            }
            size_t steps = 0;
            while (node && node != sent && steps < 4000000ULL) {
                if (!ptr_in_pool(node, pbase, psz)) break;
                pgsp_record_ptr(node, sid, 2U);
                node = *(void *const *)node;
                steps++;
            }
        }
        // Pass 2: record auto-discovered owned deque & neighbor/splitter pointers
        if (do_ch && pgsp_tlm_plan.uniform && pgsp_tlm_plan.n_children > 0U) {
            for (void *const *gp = gb; gp < ge; gp++) {
                uint8_t *grp = (uint8_t *)(*gp);
                if (!ptr_in_pool(grp, pbase, psz)) continue;
                uint8_t *sent = grp + sent_off;
                void *node = *(void *const *)sent;
                size_t steps = 0;
                while (node && node != sent && steps < 4000000ULL) {
                    if (!ptr_in_pool(node, pbase, psz)) break;
                    pgsp_record_plan_children(&pgsp_tlm_plan, node, sid, pbase, hw_bytes, 3U);
                    node = *(void *const *)node;
                    steps++;
                }
            }
        }
    }
    pgsp_trace.active = 0;
    futex_unlock(&pgsp_rec_lock);
}

static void hook_tlm_record_2x(void *tlm_ptr, uint32_t worker_idx) {
    if (worker_idx == 0U) {
        uint32_t t = __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE);
        uint8_t *tlm = (uint8_t *)tlm_ptr;
        void *const *gb = *(void *const *const *)(tlm + fa_tlm.groups_begin_off);
        void *const *ge = *(void *const *const *)(tlm + fa_tlm.groups_end_off);
        pgsp_record_tlm_groups(gb, ge, t);
    }
    ((pgsp_mgr_update_fn)orig_tlm_raw)(tlm_ptr, worker_idx);
}

static void hook_tlm_record_11(void *tlm_ptr, uint32_t map_tick, void *tp) {
    if (!pgsp_clock_enabled()) {
        ((pgsp_tlm_11_fn)orig_tlm_raw)(tlm_ptr, map_tick, tp);
        return;
    }
    uint32_t t = __atomic_add_fetch(&pgsp_tick, 1U, __ATOMIC_RELEASE);
    pgsp_maybe_snapshot(t);
    uint8_t *tlm = (uint8_t *)tlm_ptr;
    uint8_t *st = *(uint8_t **)(tlm + fa_tlm.state_ptr_off);
    if (st) {
        void *const *gb = *(void *const *const *)(st + fa_tlm.groups_begin_off);
        void *const *ge = *(void *const *const *)(st + fa_tlm.groups_end_off);
        pgsp_record_tlm_groups(gb, ge, t);
    }
    ((pgsp_tlm_11_fn)orig_tlm_raw)(tlm_ptr, map_tick, tp);
    pgsp_maybe_finish_auto_record(t);
}

static void pgsp_record_enm_common(void *enm_ptr, uint32_t t) {
    if (!enm_ptr || !fa_enm.valid) return;
    if (!__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) || !pgsp_sample_active_tick(t)) return;
    if (__atomic_load_n(&pgsp_enm_last_tick, __ATOMIC_ACQUIRE) == ((uint64_t)t << 1)) return;

    uint16_t sid = pgsp_sample_id_for_tick(t);
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    size_t hw_bytes = pgsp_hw_bytes();
    uintptr_t pbase = (uintptr_t)pool_base;
    const uint8_t *enm = (const uint8_t *)enm_ptr;
    const uint8_t *net_hdr = enm + fa_enm.net_list_off;
    const uint8_t *net = *(const uint8_t *const *)net_hdr;
    if (!net || net == net_hdr) return;

    if (!pgsp_claim_tick(&pgsp_enm_last_tick, t)) return;
    futex_lock(&pgsp_rec_lock);
    pgsp_trace_begin(t, TRACE_ENM);

    size_t net_steps = 0;
    while (net && net != net_hdr && net_steps < 65536ULL) {
        if (!fa_safe_mem(net, fa_enm.sub_list_off + 8U, pbase, hw_bytes)) break;
        const uint8_t *sub_hdr = net + fa_enm.sub_list_off;
        const uint8_t *sub = *(const uint8_t *const *)sub_hdr;
        size_t sub_steps = 0;
        while (sub && sub != sub_hdr && sub_steps < 65536ULL) {
            size_t sub_need = (fa_enm.mode == 1) ? (fa_enm.esg_end_off + 8U) : (fa_enm.tree_left_off + 8U);
            if (sub_need < 8U) sub_need = 8U;
            if (!fa_safe_mem(sub, sub_need, pbase, hw_bytes)) break;
            if (fa_enm.mode == 1) {
                void *const *gb = *(void *const *const *)(sub + fa_enm.esg_begin_off);
                void *const *ge = *(void *const *const *)(sub + fa_enm.esg_end_off);
                if (gb && ge && ge > gb && fa_safe_mem(gb, 8U, pbase, hw_bytes)) {
                    size_t cnt = (size_t)(ge - gb);
                    if (cnt > 1000000ULL) cnt = 1000000ULL;
                    if (cfg_pgsp_hops > 0) {
                        for (size_t i = 0; i < cnt; i++) {
                            if (!fa_safe_mem(&gb[i], 8U, pbase, hw_bytes)) break;
                            if (ptr_in_pool(gb[i], pbase, psz)) {
                                pgsp_enqueue_w0(gb[i], pbase, hw_bytes, sid, t);
                                if (fa_enm.esg_mem_stride > 0U &&
                                    fa_safe_mem(gb[i], (size_t)fa_enm.esg_mem_end_off + 8U, pbase, hw_bytes)) {
                                    const uint8_t *esg = (const uint8_t *)gb[i];
                                    const uint8_t *mb = *(const uint8_t *const *)(esg + fa_enm.esg_mem_begin_off);
                                    const uint8_t *me = *(const uint8_t *const *)(esg + fa_enm.esg_mem_end_off);
                                    if (mb && me > mb && ptr_in_pool(mb, pbase, psz)) {
                                        pgsp_enqueue_w0(mb, pbase, hw_bytes, sid, t);
                                    }
                                }
                            }
                        }
                    } else {
                        const int do_ch = cfg_pgsp_children;
                        if (do_ch && pgsp_esg_plan.state == 0U && cnt >= 16U) {
                            (void)fa_calibrate_ptr_array_plan(gb, cnt, 0, pbase, hw_bytes, &pgsp_esg_plan);
                        }
                        // Pass 1: record ElectricSourceGroup* bodies in traversal order
                        for (size_t i = 0; i < cnt; i++) {
                            if (!fa_safe_mem(&gb[i], 8U, pbase, hw_bytes)) break;
                            if (ptr_in_pool(gb[i], pbase, psz)) {
                                pgsp_record_ptr(gb[i], sid, 4U);
                            }
                        }
                        // Pass 1b: record ESG::members backing buffers (2.1+)
                        if (fa_enm.esg_mem_stride > 0U) {
                            for (size_t i = 0; i < cnt; i++) {
                                if (!fa_safe_mem(&gb[i], 8U, pbase, hw_bytes)) break;
                                if (!fa_safe_mem(gb[i], (size_t)fa_enm.esg_mem_end_off + 8U, pbase, hw_bytes)) continue;
                                const uint8_t *esg = (const uint8_t *)gb[i];
                                if (!ptr_in_pool(esg, pbase, psz)) continue;
                                const uint8_t *mb = *(const uint8_t *const *)(esg + fa_enm.esg_mem_begin_off);
                                const uint8_t *me = *(const uint8_t *const *)(esg + fa_enm.esg_mem_end_off);
                                if (mb && me > mb && ptr_in_pool(mb, pbase, psz)) {
                                    pgsp_record_ptr(mb, sid, 4U);
                                }
                            }
                        }
                        // Pass 2: record auto-calibrated child subobjects
                        if (do_ch && pgsp_esg_plan.uniform && pgsp_esg_plan.n_children > 0U) {
                            for (size_t i = 0; i < cnt; i++) {
                                if (!fa_safe_mem(&gb[i], 8U, pbase, hw_bytes)) break;
                                if (ptr_in_pool(gb[i], pbase, psz)) {
                                    pgsp_record_plan_children(&pgsp_esg_plan, gb[i], sid, pbase, hw_bytes, 5U);
                                }
                            }
                        }
                    }
                }
            } else if (fa_enm.mode == 2) {
                if (fa_enm.has_cat_loop &&
                    fa_safe_mem(sub, (size_t)fa_enm.cat_end_off + 8U, pbase, hw_bytes)) {
                    const uint8_t *cb = *(const uint8_t *const *)(sub + fa_enm.cat_begin_off);
                    const uint8_t *ce = *(const uint8_t *const *)(sub + fa_enm.cat_end_off);
                    size_t stride = (size_t)fa_enm.cat_stride;
                    if (cb && ce && ce > cb && stride >= 0x20U &&
                        fa_safe_mem(cb, stride, pbase, hw_bytes)) {
                        size_t ncats = (size_t)(ce - cb) / stride;
                        if (ncats > 256ULL) ncats = 256ULL;
                        for (size_t ci = 0; ci < ncats; ci++) {
                            const uint8_t *cat = cb + ci * stride;
                            if (!fa_safe_mem(cat, (size_t)fa_enm.src_end_off + 8U, pbase, hw_bytes)) break;
                            void *const *sb = *(void *const *const *)(cat + fa_enm.src_begin_off);
                            void *const *se = *(void *const *const *)(cat + fa_enm.src_end_off);
                            if (!sb || !se || se <= sb || !fa_safe_mem(sb, 8U, pbase, hw_bytes)) continue;
                            if (cfg_pgsp_hops == 0) pgsp_record_ptr(sb, sid, 4U);
                            size_t scnt = (size_t)(se - sb);
                            if (scnt > 1000000ULL) scnt = 1000000ULL;
                            for (size_t i = 0; i < scnt; i++) {
                                if (!fa_safe_mem(&sb[i], 8U, pbase, hw_bytes)) break;
                                if (!ptr_in_pool(sb[i], pbase, psz)) continue;
                                if (cfg_pgsp_hops > 0) pgsp_enqueue_w0(sb[i], pbase, hw_bytes, sid, t);
                                else pgsp_record_ptr(sb[i], sid, 4U);
                            }
                        }
                    }
                }
                const uint8_t *tr_hdr = sub + fa_enm.tree_hdr_off;
                const uint8_t *tn = *(const uint8_t *const *)(sub + fa_enm.tree_left_off);
                size_t tr_steps = 0;
                while (tn && tn != tr_hdr && tr_steps < 131072ULL) {
                    if (!fa_safe_mem(tn, fa_enm.vec_end_off + 8U, pbase, hw_bytes)) break;
                    if (cfg_pgsp_hops == 0) {
                        pgsp_record_ptr(tn, sid, 4U);
                    }
                    void *const *vb = *(void *const *const *)(tn + fa_enm.vec_begin_off);
                    void *const *ve = *(void *const *const *)(tn + fa_enm.vec_end_off);
                    if (vb && ve && ve > vb && fa_safe_mem(vb, 8U, pbase, hw_bytes)) {
                        if (cfg_pgsp_hops == 0) {
                            pgsp_record_ptr(vb, sid, 4U);
                        }
                        size_t cnt = (size_t)(ve - vb);
                        if (cnt > 1000000ULL) cnt = 1000000ULL;
                        for (size_t i = 0; i < cnt; i++) {
                            if (!fa_safe_mem(&vb[i], 8U, pbase, hw_bytes)) break;
                            if (!ptr_in_pool(vb[i], pbase, psz)) continue;
                            if (cfg_pgsp_hops > 0) {
                                pgsp_enqueue_w0(vb[i], pbase, hw_bytes, sid, t);
                            } else {
                                pgsp_record_ptr(vb[i], sid, 4U);
                            }
                        }
                    }
                    tn = (const uint8_t *)fa_rb_tree_next(tn, tr_hdr, pbase, hw_bytes, 64);
                    tr_steps++;
                }
            }
            sub = *(const uint8_t *const *)sub;
            sub_steps++;
        }
        net = *(const uint8_t *const *)net;
        net_steps++;
    }
    pgsp_trace.active = 0;
    futex_unlock(&pgsp_rec_lock);
    pgsp_finish_tick(&pgsp_enm_last_tick, t);
}

static void hook_enm_record_2x(void *enm_ptr, uint32_t worker_idx) {
    uint32_t t = __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE);
    pgsp_record_enm_common(enm_ptr, t);
    ((pgsp_mgr_update_fn)orig_enm_raw)(enm_ptr, worker_idx);
}

static void hook_enm_record_11(void *enm_ptr, uint32_t map_tick) {
    uint32_t t = __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE);
    pgsp_record_enm_common(enm_ptr, t);
    ((pgsp_mgr_update_fn)orig_enm_raw)(enm_ptr, map_tick);
}

static void pgsp_record_ffm_common(void *ffm_ptr, uint32_t t) {
    if (!ffm_ptr || !fa_ffm.valid) return;
    if (!__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) || !pgsp_sample_active_tick(t)) return;
    if (__atomic_load_n(&pgsp_ffm_last_tick, __ATOMIC_ACQUIRE) == ((uint64_t)t << 1)) return;

    uint16_t sid = pgsp_sample_id_for_tick(t);
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    size_t hw_bytes = pgsp_hw_bytes();
    uintptr_t pbase = (uintptr_t)pool_base;
    const uint8_t *ffm = (const uint8_t *)ffm_ptr;
    void *const *fb = *(void *const *const *)(ffm + fa_ffm.begin_off);
    void *const *fe = *(void *const *const *)(ffm + fa_ffm.end_off);
    if (!fb || !fe || fe <= fb || !fa_safe_mem(fb, 8U, pbase, hw_bytes)) return;
    size_t cnt = (size_t)(fe - fb);
    if (cnt > 2000000ULL) cnt = 2000000ULL;

    if (!pgsp_claim_tick(&pgsp_ffm_last_tick, t)) return;
    futex_lock(&pgsp_rec_lock);
    pgsp_trace_begin(t, TRACE_FFM);

    if (cfg_pgsp_hops > 0) {
        for (size_t i = 0; i < cnt; i++) {
            if (!fa_safe_mem(&fb[i], 8U, pbase, hw_bytes)) break;
            if (ptr_in_pool(fb[i], pbase, psz)) {
                pgsp_enqueue_w0(fb[i], pbase, hw_bytes, sid, t);
            }
        }
    } else {
        const int do_ch = cfg_pgsp_children;
        if (do_ch && pgsp_ffm_plan.state == 0U && cnt >= 16U) {
            (void)fa_calibrate_ptr_array_plan(fb, cnt, 0, pbase, hw_bytes, &pgsp_ffm_plan);
        }
        // Pass 1: record primary FluidBox* array
        for (size_t i = 0; i < cnt; i++) {
            if (!fa_safe_mem(&fb[i], 8U, pbase, hw_bytes)) break;
            if (ptr_in_pool(fb[i], pbase, psz)) {
                pgsp_record_ptr(fb[i], sid, 4U);
            }
        }
        // Pass 2: record segment pointer (2.1+) and auto-calibrated children
        if (do_ch) {
            const uint32_t seg_off = fa_ffm.seg_ptr_off;
            for (size_t i = 0; i < cnt; i++) {
                if (!fa_safe_mem(&fb[i], 8U, pbase, hw_bytes)) break;
                const uint8_t *box = (const uint8_t *)fb[i];
                if (!ptr_in_pool(box, pbase, psz)) continue;
                if (seg_off > 0U && fa_safe_mem(box + seg_off, 8U, pbase, hw_bytes)) {
                    const void *seg = *(const void *const *)(box + seg_off);
                    if (ptr_in_pool(seg, pbase, psz)) pgsp_record_ptr(seg, sid, 5U);
                }
                if (pgsp_ffm_plan.uniform && pgsp_ffm_plan.n_children > 0U) {
                    pgsp_record_plan_children(&pgsp_ffm_plan, box, sid, pbase, hw_bytes, 5U);
                }
            }
        }
    }
    pgsp_trace.active = 0;
    futex_unlock(&pgsp_rec_lock);
    pgsp_finish_tick(&pgsp_ffm_last_tick, t);
}

static void hook_ffm_record(void *ffm_ptr, uint32_t worker_idx) {
    uint32_t t = __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE);
    pgsp_record_ffm_common(ffm_ptr, t);
    ((pgsp_mgr_update_fn)orig_ffm_raw)(ffm_ptr, worker_idx);
}

static void pgsp_record_hbm_common(void *hbm_ptr, uint32_t t) {
    if (!hbm_ptr || !fa_hbm.valid) return;
    if (!__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) || !pgsp_sample_active_tick(t)) return;
    if (__atomic_load_n(&pgsp_hbm_last_tick, __ATOMIC_ACQUIRE) == ((uint64_t)t << 1)) return;

    uint16_t sid = pgsp_sample_id_for_tick(t);
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    size_t hw_bytes = pgsp_hw_bytes();
    uintptr_t pbase = (uintptr_t)pool_base;
    const uint8_t *hbm = (const uint8_t *)hbm_ptr;
    void *const *vb = *(void *const *const *)(hbm + fa_hbm.vec_begin_off);
    void *const *ve = *(void *const *const *)(hbm + fa_hbm.vec_end_off);
    if (!vb || !ve || ve <= vb || !fa_safe_mem(vb, 8U, pbase, hw_bytes)) return;
    size_t cnt = (size_t)(ve - vb);
    if (cnt > 262144ULL) cnt = 262144ULL;

    if (!pgsp_claim_tick(&pgsp_hbm_last_tick, t)) return;
    futex_lock(&pgsp_rec_lock);
    pgsp_trace_begin(t, TRACE_HBM);
    for (size_t i = 0; i < cnt; i++) {
        if (!fa_safe_mem(&vb[i], 8U, pbase, hw_bytes)) break;
        const uint8_t *hn = (const uint8_t *)vb[i];
        if (!ptr_in_pool(hn, pbase, psz)) continue;
        if (cfg_pgsp_hops > 0) {
            pgsp_enqueue_w0(hn, pbase, hw_bytes, sid, t);
        } else {
            pgsp_record_ptr(hn, sid, 4U);
            if (fa_safe_mem(hn, (size_t)fa_hbm.net_buf_end_off + 8U, pbase, hw_bytes)) {
                const uint8_t *bb = *(const uint8_t *const *)(hn + fa_hbm.net_buf_begin_off);
                const uint8_t *be = *(const uint8_t *const *)(hn + fa_hbm.net_buf_end_off);
                if (bb && be > bb && ptr_in_pool(bb, pbase, psz)) {
                    pgsp_record_ptr(bb, sid, 4U);
                }
            }
        }
    }
    pgsp_trace.active = 0;
    futex_unlock(&pgsp_rec_lock);
    pgsp_finish_tick(&pgsp_hbm_last_tick, t);
}

static void hook_hbm_record(void *hbm_ptr, uint32_t worker_idx) {
    uint32_t t = __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE);
    pgsp_record_hbm_common(hbm_ptr, t);
    ((pgsp_mgr_update_fn)orig_hbm_raw)(hbm_ptr, worker_idx);
}

static void hook_pgsp_map_load(void *map, void *deser, const void *settings, void *observer) {
    __atomic_store_n(&pgsp_waiting_for_map, 1, __ATOMIC_RELEASE);
    futex_lock(&pgsp_rec_lock);
    pgsp_reset_record_state_locked();
    futex_unlock(&pgsp_rec_lock);

    // Chunk constructors and allocations inside loadData must still be visible.
    ((pgsp_map_load_fn)orig_pgsp_map_load)(map, deser, settings, observer);
    __atomic_store_n(&pgsp_waiting_for_map, 0, __ATOMIC_RELEASE);
}

static void install_pgsp_hooks(void) {
    if (!pgsp_rec_active || !cfg_target_proc) return;

    int ok_eol = 0, ok_cbm = 0, ok_tlm = 0, ok_enm = 0, ok_ffm = 0, ok_hbm = 0, ok_chk = 0;
    if (!auto_pgsp_hook_active && !orig_pgsp_map_load) {
        if (fa_map_load.valid && install_trampoline_auto(fa_map_load.addr, fa_map_load.func_len,
                                                        (void *)&hook_pgsp_map_load, &orig_pgsp_map_load)) {
            pgsp_waiting_for_map = 1;
        } else {
            static const char msg[] = "[FA PGSP] warning: cannot hook Map::loadData, counting from process start. Load the save directly to avoid menu samples.\n";
            fa_write_stderr(msg, sizeof(msg) - 1);
        }
    }
    // Pinning may already own the fallback EOL trampoline on an Auto-PGSP miss.
    if (fa_eol.valid && !orig_eol_raw && !scout_detour_active && !orig_pin_eol_raw) {
        void *eol_hook = fa_eol.has_flag ? (void *)&hook_eol_update_3arg : (void *)&hook_eol_update_2arg;
        ok_eol = install_trampoline_auto(fa_eol.addr, fa_eol.func_len, eol_hook, &orig_eol_raw);
        pgsp_eol_hook_active = ok_eol ? 1 : 0;
    } else if (orig_eol_raw || scout_detour_active || orig_pin_eol_raw) {
        ok_eol = 1;
    }
    if (fa_cbm.valid && !orig_cbm_update && !cb_detour_active) {
        ok_cbm = install_trampoline_auto(fa_cbm.addr, fa_cbm.func_len,
                                         (void *)&hook_cbm_record, (void **)&orig_cbm_update);
    } else if (orig_cbm_update || cb_detour_active) {
        ok_cbm = 1;
    }
    if (fa_tlm.valid && !orig_tlm_raw && !tl_detour_active) {
        if (fa_tlm.is_v11) {
            ok_tlm = install_trampoline_auto(fa_tlm.addr, fa_tlm.func_len,
                                             (void *)&hook_tlm_record_11, &orig_tlm_raw);
        } else {
            ok_tlm = install_trampoline_auto(fa_tlm.addr, fa_tlm.func_len,
                                             (void *)&hook_tlm_record_2x, &orig_tlm_raw);
        }
    } else if (orig_tlm_raw) {
        ok_tlm = 1;
    }
    if (ok_tlm && fa_tlm.is_v11) pgsp_clock = PGSP_CLOCK_TLM;
    if (cfg_pgsp_ext > 0) {
        if (fa_enm.valid && !orig_enm_raw && !scout_enm_detour_active) {
            void *eh = fa_enm.is_v11 ? (void *)&hook_enm_record_11 : (void *)&hook_enm_record_2x;
            ok_enm = install_trampoline_auto(fa_enm.addr, fa_enm.func_len, eh, &orig_enm_raw);
        }
        if (fa_ffm.valid && !orig_ffm_raw && !scout_ffm_detour_active) {
            size_t flen = fa_ffm.func_len - (fa_ffm.hook_addr - fa_ffm.addr);
            ok_ffm = install_trampoline_auto(fa_ffm.hook_addr, flen,
                                             (void *)&hook_ffm_record, &orig_ffm_raw);
        }
        if (fa_hbm.valid && !orig_hbm_raw) {
            ok_hbm = install_trampoline_auto(fa_hbm.addr, fa_hbm.func_len,
                                             (void *)&hook_hbm_record, &orig_hbm_raw);
        }
    }
    if (cfg_pgsp_chunk > 0 && fa_chunk.valid && !orig_chunk_ctor) {
        ok_chk = install_trampoline_auto(fa_chunk.addr, fa_chunk.func_len,
                                         (void *)&hook_chunk_ctor, &orig_chunk_ctor);
    }
    if (cfg_stats) {
        char msg[224];
        int n = snprintf(msg, sizeof(msg),
                         "[FA PGSP] hooks installed: mapload=%d eol=%d cbm=%d tlm=%d enm=%d ffm=%d hbm=%d chunk=%d hops=%d ext=%d\n",
                         orig_pgsp_map_load != NULL, ok_eol, ok_cbm, ok_tlm, ok_enm, ok_ffm, ok_hbm, ok_chk, cfg_pgsp_hops, cfg_pgsp_ext);
        fa_write_stderr_sn(msg, sizeof(msg), n);
    }
}

static int write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t w = write(fd, p, len);
        if (w <= 0) return -1;
        p += (size_t)w;
        len -= (size_t)w;
    }
    return 0;
}

static inline int pgsp_arena_should_emit(uint16_t a, uint32_t rcnt, uint32_t snap, uint32_t hcnt) {
    if (pgsp_arena_is_chunk[a] && snap >= 64U && arena_sym_start[a] != 0) {
        return 1;
    }
    if (!(rcnt >= 64U && snap >= rcnt && pgsp_rank_map[a] && pgsp_hit_cnt[a] &&
          pgsp_min_wave[a] && arena_sym_start[a] != 0)) {
        return 0;
    }
    // Wave-0 primary arenas (EntityOrderList, ControlBehaviorManager, TransportLineManager)
    // are ALWAYS emitted — even low active % on huge maps (e.g. TransportLine at 1.9% of 517 MiB)
    // gives the largest PGSP compaction speedup.
    if (pgsp_has_w0[a]) return 1;
    // Wave-1+ child-only arenas: require real hotness and filter out giant sparse passive targets
    // so cold slabs never evict hot arenas from 1 GiB HugeTLB pages.
    if (hcnt < 64U) return 0;
    uint64_t ram = (uint64_t)snap * (uint64_t)arenas[a].slot_size;
    if (ram > (100ULL << 20) && (uint64_t)rcnt * 20ULL < (uint64_t)snap && hcnt < 2048U) return 0;
    if (ram > (10ULL << 20) && (uint64_t)rcnt * 50ULL < (uint64_t)snap && hcnt < 1024U) return 0;
    return 1;
}

static int pgsp_build_chunk_tmap(uint16_t a, uint32_t snap, uint32_t *tmap,
                                 uint32_t *out_hot, uint32_t *out_warm,
                                 uint32_t *out_cold, uint32_t *out_rec,
                                 uint32_t *out_surfs) {
    if (!pgsp_chunks || pgsp_chunk_cnt == 0U || snap == 0U) return 0;
    size_t idx_bytes = (size_t)snap * sizeof(uint32_t);
    uint32_t *ord_rec = (uint32_t *)mmap(NULL, idx_bytes, PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ord_rec == MAP_FAILED) return 0;
    memset(ord_rec, 0xFF, idx_bytes);

    uint16_t max_hits = 0U;
    uint32_t rec_cnt = 0U;
    for (uint32_t i = 0; i < pgsp_chunk_cnt; i++) {
        const PgspChunkRec *c = &pgsp_chunks[i];
        if (c->aid != a || c->ord >= snap) continue;
        if (ord_rec[c->ord] == 0xFFFFFFFFU) rec_cnt++;
        ord_rec[c->ord] = i;
    }
    if (rec_cnt == 0U) {
        munmap(ord_rec, idx_bytes);
        return 0;
    }
    for (uint32_t ord = 0; ord < snap; ord++) {
        uint32_t ri = ord_rec[ord];
        if (ri != 0xFFFFFFFFU && pgsp_chunks[ri].active_hits > max_hits) {
            max_hits = pgsp_chunks[ri].active_hits;
        }
    }
    uint16_t hot_thresh = (max_hits >= 2U) ? (uint16_t)(max_hits >> 1) : 1U;

    const uint32_t ns = PGSP_CHUNK_MAX_SURFS;
    uint32_t surf_hot[PGSP_CHUNK_MAX_SURFS];
    uint32_t surf_warm[PGSP_CHUNK_MAX_SURFS];
    uint32_t surf_tot[PGSP_CHUNK_MAX_SURFS];
    int32_t  surf_min_x[PGSP_CHUNK_MAX_SURFS];
    int32_t  surf_min_y[PGSP_CHUNK_MAX_SURFS];
    uint16_t surf_rank[PGSP_CHUNK_MAX_SURFS];
    memset(surf_hot, 0, sizeof(surf_hot));
    memset(surf_warm, 0, sizeof(surf_warm));
    memset(surf_tot, 0, sizeof(surf_tot));
    for (uint32_t s = 0; s < ns; s++) {
        surf_min_x[s] = INT32_MAX;
        surf_min_y[s] = INT32_MAX;
        surf_rank[s] = (uint16_t)s;
    }

    uint32_t n_hot = 0U;
    uint32_t n_surfs_used = 0U;
    for (uint32_t ord = 0; ord < snap; ord++) {
        uint32_t ri = ord_rec[ord];
        if (ri == 0xFFFFFFFFU) continue;
        const PgspChunkRec *c = &pgsp_chunks[ri];
        uint16_t s = c->surf_id;
        if (s >= ns) s = (uint16_t)(ns - 1U);
        if (surf_tot[s] == 0U) n_surfs_used++;
        surf_tot[s]++;
        if (c->x < surf_min_x[s]) surf_min_x[s] = c->x;
        if (c->y < surf_min_y[s]) surf_min_y[s] = c->y;
        if (max_hits > 0U && c->active_hits >= hot_thresh) {
            n_hot++;
            surf_hot[s]++;
        }
    }

    // Build open-addressed hash set of Tier-0 (hot) chunk coordinates for 1-ring neighbor lookup
    uint32_t hcap = 16U;
    while (hcap < n_hot * 2U + 8U) hcap <<= 1;
    uint32_t hmask = hcap - 1U;
    size_t hbytes = (size_t)hcap * sizeof(PgspChunkCoordSlot);
    PgspChunkCoordSlot *hset = NULL;
    if (n_hot > 0U) {
        hset = (PgspChunkCoordSlot *)mmap(NULL, hbytes, PROT_READ | PROT_WRITE,
                                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (hset == MAP_FAILED) hset = NULL;
        else {
            for (uint32_t ord = 0; ord < snap; ord++) {
                uint32_t ri = ord_rec[ord];
                if (ri == 0xFFFFFFFFU) continue;
                const PgspChunkRec *c = &pgsp_chunks[ri];
                if (c->active_hits < hot_thresh) continue;
                uint32_t h = (uint32_t)pgsp_chunk_coord_hash(c->surf_id, c->x, c->y) & hmask;
                while (hset[h].used &&
                       !(hset[h].surf_id == c->surf_id && hset[h].x == c->x && hset[h].y == c->y)) {
                    h = (h + 1U) & hmask;
                }
                hset[h].x = c->x;
                hset[h].y = c->y;
                hset[h].surf_id = c->surf_id;
                hset[h].used = 1U;
            }
        }
    }

    size_t items_bytes = (size_t)rec_cnt * sizeof(PgspChunkSortItem);
    PgspChunkSortItem *items = (PgspChunkSortItem *)mmap(NULL, items_bytes, PROT_READ | PROT_WRITE,
                                                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (items == MAP_FAILED) {
        if (hset) munmap(hset, hbytes);
        munmap(ord_rec, idx_bytes);
        return 0;
    }

    uint32_t n_warm = 0U, n_cold = 0U, ii = 0U;
    for (uint32_t ord = 0; ord < snap; ord++) {
        uint32_t ri = ord_rec[ord];
        if (ri == 0xFFFFFFFFU) continue;
        const PgspChunkRec *c = &pgsp_chunks[ri];
        uint16_t s = c->surf_id;
        if (s >= ns) s = (uint16_t)(ns - 1U);
        uint8_t tier = 2U;
        if (max_hits > 0U && c->active_hits >= hot_thresh) {
            tier = 0U;
        } else if (c->active_hits > 0U) {
            tier = 1U;
        } else if (hset) {
            for (int dy = -1; dy <= 1 && tier == 2U; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    if (dx == 0 && dy == 0) continue;
                    int32_t nx = (int32_t)((uint32_t)c->x + (uint32_t)dx);
                    int32_t ny = (int32_t)((uint32_t)c->y + (uint32_t)dy);
                    uint32_t h = (uint32_t)pgsp_chunk_coord_hash(c->surf_id, nx, ny) & hmask;
                    while (hset[h].used) {
                        if (hset[h].surf_id == c->surf_id && hset[h].x == nx && hset[h].y == ny) {
                            tier = 1U;
                            break;
                        }
                        h = (h + 1U) & hmask;
                    }
                    if (tier == 1U) break;
                }
            }
        }
        if (tier == 1U) {
            n_warm++;
            surf_warm[s]++;
        } else if (tier == 2U) {
            n_cold++;
        }
        uint32_t rx = (uint32_t)((int64_t)c->x - (int64_t)surf_min_x[s]);
        uint32_t ry = (uint32_t)((int64_t)c->y - (int64_t)surf_min_y[s]);
        items[ii].morton    = pgsp_morton2d_u32(rx, ry);
        items[ii].ord       = ord;
        items[ii].surf_rank = s;
        items[ii].tier      = tier;
        items[ii].pad       = 0U;
        ii++;
    }
    if (hset) munmap(hset, hbytes);

    // Rank active surfaces by descending (hot, warm, total)
    uint16_t order[PGSP_CHUNK_MAX_SURFS];
    uint32_t no = 0U;
    for (uint32_t s = 0; s < ns; s++) {
        if (surf_tot[s] > 0U) order[no++] = (uint16_t)s;
    }
    for (uint32_t i = 1; i < no; i++) {
        uint16_t key = order[i];
        uint32_t j = i;
        while (j > 0U) {
            uint16_t prev = order[j - 1U];
            int better = 0;
            if (surf_hot[key] != surf_hot[prev]) better = (surf_hot[key] > surf_hot[prev]);
            else if (surf_warm[key] != surf_warm[prev]) better = (surf_warm[key] > surf_warm[prev]);
            else if (surf_tot[key] != surf_tot[prev]) better = (surf_tot[key] > surf_tot[prev]);
            else better = (key < prev);
            if (!better) break;
            order[j] = prev;
            j--;
        }
        order[j] = key;
    }
    for (uint32_t i = 0; i < no; i++) surf_rank[order[i]] = (uint16_t)i;
    for (uint32_t i = 0; i < ii; i++) items[i].surf_rank = surf_rank[items[i].surf_rank];

    pgsp_chunk_heapsort(items, ii);

    uint32_t slot = 0U;
    for (uint32_t i = 0; i < ii; i++) {
        tmap[items[i].ord] = slot++;
    }
    for (uint32_t ord = 0; ord < snap; ord++) {
        if (ord_rec[ord] == 0xFFFFFFFFU) tmap[ord] = slot++;
    }
    munmap(items, items_bytes);
    munmap(ord_rec, idx_bytes);
    if (out_hot)   *out_hot   = n_hot;
    if (out_warm)  *out_warm  = n_warm;
    if (out_cold)  *out_cold  = n_cold;
    if (out_rec)   *out_rec   = rec_cnt;
    if (out_surfs) *out_surfs = n_surfs_used;
    return 1;
}

// Caller holds pgsp_rec_lock
static void pgsp_write_profile_locked(void) {
    if (cfg_stats) {
        char msg[128];
        const char *clock = pgsp_step_clock ? "step" : pgsp_clock == PGSP_CLOCK_TLM ? "tlm" :
                            pgsp_clock == PGSP_CLOCK_CBM ? "cbm" : pgsp_clock == PGSP_CLOCK_EOL ? "eol" : "none";
        int n = snprintf(msg, sizeof(msg), "[FA PGSP] clock=%s ticks_seen=%u\n",
                         clock, __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE));
        fa_write_stderr_sn(msg, sizeof(msg), n);
    }
    if (cfg_pgsp_hops > 0 && pgsp_w0_len > 0U) {
        pgsp_flush_bfs();
    }
    uint16_t na = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);

    uint32_t nent = 0;
    uint64_t est_off = sizeof(PgspFileHeader);
    uint8_t emit_mask[MAX_ARENAS];
    memset(emit_mask, 0, sizeof(emit_mask));
    uint32_t uniq_ranked[MAX_ARENAS];
    memset(uniq_ranked, 0, sizeof(uint32_t) * na);
    for (uint16_t a = 0; a < na; a++) {
        uint32_t snap = pgsp_rec_snap_ord[a];
        uint32_t hcnt = 0;
        uint32_t ucnt = 0;
        if (snap >= 64U && pgsp_rank_map[a] && pgsp_hit_cnt[a] &&
            pgsp_min_wave[a] && arena_sym_start[a] != 0) {
            uint16_t hot_thresh = (pgsp_max_hits[a] >= 2U) ? (uint16_t)(pgsp_max_hits[a] >> 1) : 1U;
            const uint32_t *rm = pgsp_rank_map[a];
            const uint16_t *hc = pgsp_hit_cnt[a];
            for (uint32_t ord = 0; ord < snap; ord++) {
                if (rm[ord] != 0xFFFFFFFFU) {
                    ucnt++;
                    if (hc[ord] >= hot_thresh) hcnt++;
                }
            }
        }
        uniq_ranked[a] = ucnt;
        pgsp_cached_hot[a] = hcnt;
        if (pgsp_arena_should_emit(a, ucnt, snap, hcnt)) {
            uint64_t need = sizeof(PgspArenaEntry) + (uint64_t)snap * sizeof(uint32_t);
            if (est_off + need <= (uint64_t)UINT32_MAX) {
                est_off += need;
                emit_mask[a] = 1U;
                nent++;
            }
        }
    }

    if (nent == 0U) {
        static const char msg[] = "[FA PGSP] warning: no eligible arenas sampled, profile left untouched\n";
        fa_write_stderr(msg, sizeof(msg) - 1);
        if (pgsp_chunks) {
            munmap(pgsp_chunks, (size_t)PGSP_CHUNK_MAX * sizeof(PgspChunkRec));
            pgsp_chunks = NULL;
            pgsp_chunk_cnt = 0U;
        }
        return;
    }

    char tmp_path[sizeof(cfg_pgsp_record_buf) + 32];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%d", cfg_pgsp_record, (int)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) return;
    int access_mode = pgsp_trace.limit ? O_RDWR : O_WRONLY;
    int fd = open(tmp_path, access_mode | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;

    PgspFileHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = PGSP_MAGIC;
    hdr.version = PGSP_VERSION;
    hdr.num_entries = nent;
    hdr.reserved = 0;
    if (exe_build_id[0]) {
        size_t blen = strlen(exe_build_id);
        // The on-disk field is fixed width and can hold a full 32-byte Build ID in hex.
        if (blen > sizeof(hdr.build_id)) blen = sizeof(hdr.build_id);
        memcpy(hdr.build_id, exe_build_id, blen);
    }

    size_t entries_bytes = (size_t)nent * sizeof(PgspArenaEntry);
    PgspArenaEntry *ents = NULL;
    if (nent > 0) {
        ents = (PgspArenaEntry *)mmap(NULL, entries_bytes, PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (ents == MAP_FAILED) {
            close(fd);
            unlink(tmp_path);
            return;
        }
    }

    uint64_t cur_off = (uint64_t)(sizeof(PgspFileHeader) + entries_bytes);
    uint32_t ei = 0;
    for (uint16_t a = 0; a < na; a++) {
        if (!emit_mask[a]) continue;
        uint32_t ucnt = uniq_ranked[a];
        uint32_t snap = pgsp_rec_snap_ord[a];
        uint32_t hcnt = pgsp_cached_hot[a];
        ents[ei].sym_start  = arena_sym_start[a];
        ents[ei].slot_size  = arenas[a].slot_size;
        ents[ei].total_ord  = snap;
        ents[ei].hot_cnt    = hcnt;
        ents[ei].ranked_cnt = ucnt;
        ents[ei].data_off   = (uint32_t)cur_off;
        cur_off += (uint64_t)snap * sizeof(uint32_t);
        ei++;
    }

    uint8_t max_wave = (cfg_pgsp_hops > 0) ? (uint8_t)cfg_pgsp_hops : 5U;
    int write_err = 0;
    uint32_t wei = 0U;
    if (write_all(fd, &hdr, sizeof(hdr)) != 0) write_err = 1;
    if (!write_err && nent > 0) {
        if (write_all(fd, ents, entries_bytes) != 0) write_err = 1;
        for (uint16_t a = 0; !write_err && a < na; a++) {
            if (!emit_mask[a]) continue;
            uint32_t rcnt = pgsp_rank_next[a];
            uint32_t snap = pgsp_rec_snap_ord[a];
            size_t tbytes = (size_t)snap * sizeof(uint32_t);
            uint32_t *tmap = (uint32_t *)mmap(NULL, tbytes, PROT_READ | PROT_WRITE,
                                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (tmap == MAP_FAILED) {
                write_err = 1;
            } else if (pgsp_arena_is_chunk[a]) {
                uint32_t ch_hot = 0U, ch_warm = 0U, ch_cold = 0U, ch_rec = 0U, ch_surfs = 0U;
                if (pgsp_build_chunk_tmap(a, snap, tmap, &ch_hot, &ch_warm, &ch_cold, &ch_rec, &ch_surfs)) {
                    ents[wei].hot_cnt    = ch_hot;
                    ents[wei].ranked_cnt = ch_hot + ch_warm;
                    char cmsg[224];
                    int cn = snprintf(cmsg, sizeof(cmsg),
                        "[FA PGSP CHUNK] arena=%u slot=%u chunks=%u/%u surfs=%u nodes=%u(0x%x/0x%x) hot=%u warm=%u cold=%u\n",
                        (unsigned)a, arenas[a].slot_size, ch_rec, snap, ch_surfs,
                        (unsigned)pgsp_chunk_node_cnt,
                        (unsigned)pgsp_chunk_node_offs[0],
                        (unsigned)pgsp_chunk_node_offs[1],
                        ch_hot, ch_warm, ch_cold);
                    fa_write_stderr_sn(cmsg, sizeof(cmsg), cn);
                } else {
                    for (uint32_t ord = 0; ord < snap; ord++) tmap[ord] = ord;
                }
                if (write_all(fd, tmap, tbytes) != 0) write_err = 1;
            } else {
                uint16_t hot_thresh = (pgsp_max_hits[a] >= 2U) ? (uint16_t)(pgsp_max_hits[a] >> 1) : 1U;
                size_t rbytes = (size_t)rcnt * sizeof(uint32_t);
                uint32_t *r2o  = (uint32_t *)mmap(NULL, rbytes, PROT_READ | PROT_WRITE,
                                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (r2o == MAP_FAILED) {
                    write_err = 1;
                } else {
                    memset(r2o, 0xFF, rbytes);
                    const uint32_t *rm = pgsp_rank_map[a];
                    const uint16_t *hc = pgsp_hit_cnt[a];
                    const uint8_t  *mw = pgsp_min_wave[a];
                    for (uint32_t ord = 0; ord < snap; ord++) {
                        uint32_t r = rm[ord];
                        if (r != 0xFFFFFFFFU && r < rcnt) r2o[r] = ord;
                    }
                    uint32_t slot = 0;
                    for (uint8_t w = 0; w <= max_wave; w++) {
                        for (uint32_t r = 0; r < rcnt; r++) {
                            uint32_t ord = r2o[r];
                            if (ord != 0xFFFFFFFFU && mw[ord] == w && hc[ord] >= hot_thresh) tmap[ord] = slot++;
                        }
                    }
                    for (uint8_t w = 0; w <= max_wave; w++) {
                        for (uint32_t r = 0; r < rcnt; r++) {
                            uint32_t ord = r2o[r];
                            if (ord != 0xFFFFFFFFU && mw[ord] == w && hc[ord] < hot_thresh) tmap[ord] = slot++;
                        }
                    }
                    for (uint32_t r = 0; r < rcnt; r++) {
                        uint32_t ord = r2o[r];
                        if (ord != 0xFFFFFFFFU && mw[ord] > max_wave) tmap[ord] = slot++;
                    }
                    for (uint32_t ord = 0; ord < snap; ord++) {
                        if (rm[ord] == 0xFFFFFFFFU) tmap[ord] = slot++;
                    }
                    if (write_all(fd, tmap, tbytes) != 0) write_err = 1;
                    munmap(r2o, rbytes);
                }
            }
            if (tmap != MAP_FAILED) munmap(tmap, tbytes);
            wei++;
        }
        if (!write_err && (lseek(fd, (off_t)sizeof(PgspFileHeader), SEEK_SET) != (off_t)sizeof(PgspFileHeader) ||
                           write_all(fd, ents, entries_bytes) != 0)) write_err = 1;
    }
    if (pgsp_chunks) {
        munmap(pgsp_chunks, (size_t)PGSP_CHUNK_MAX * sizeof(PgspChunkRec));
        pgsp_chunks = NULL;
        pgsp_chunk_cnt = 0U;
    }
    unsigned long long tot_hot = 0, tot_ranked = 0, tot_ords = 0;
    for (uint32_t i = 0; i < nent; i++) {
        tot_hot    += ents[i].hot_cnt;
        tot_ranked += ents[i].ranked_cnt;
        tot_ords   += ents[i].total_ord;
    }
    if (ents) munmap(ents, entries_bytes);
    uint32_t crc = 0;
    int have_crc = 0;
    if (!write_err && pgsp_trace.limit && pgsp_trace.count) {
        void *map = mmap(NULL, est_off, PROT_READ, MAP_PRIVATE, fd, 0);
        if (map != MAP_FAILED) {
            crc = pgsp_crc32(map, est_off);
            have_crc = 1;
            munmap(map, est_off);
        }
    }
    if (close(fd) != 0) write_err = 1;
    if (write_err) {
        unlink(tmp_path);
        return;
    }
    if (rename(tmp_path, cfg_pgsp_record) != 0) {
        unlink(tmp_path);
        return;
    }

    if (pgsp_trace.limit && (!have_crc || !pgsp_trace_write(emit_mask, crc))) {
        static const char warn[] = "[FA PGSP] no trace emitted (empty, capped or write failed)\n";
        fa_write_stderr(warn, sizeof(warn) - 1);
    }
    char msg[384];
    int n = snprintf(msg, sizeof(msg),
        "[FA PGSP] recorded %u arenas (ticks %d..%d stride %d rotate=%d ch=%d hops=%d hub=%d inner=%d scan=%d hub_skips=%llu waves=%llu), %llu hot / %llu active / %llu total objects -> %s\n",
        nent, cfg_pgsp_start, cfg_pgsp_end, cfg_pgsp_stride, cfg_pgsp_rotate, cfg_pgsp_children,
        cfg_pgsp_hops, cfg_pgsp_hub_cap, cfg_pgsp_inner_max, cfg_pgsp_scan_max,
        pgsp_bfs_hub_skips, pgsp_bfs_waves_run,
        tot_hot, tot_ranked, tot_ords, cfg_pgsp_record);
    fa_write_stderr_sn(msg, sizeof(msg), n);
}

static void pgsp_write_profile(void) {
    if (!__atomic_exchange_n(&pgsp_rec_active, 0, __ATOMIC_ACQ_REL) || !cfg_pgsp_record) return;
    futex_lock(&pgsp_rec_lock);
    pgsp_write_profile_locked();
    pgsp_trace_reset();
    pgsp_flush_retired_sord();
    futex_unlock(&pgsp_rec_lock);
}

static void pgsp_maybe_finish_auto_record(uint32_t t) {
    if (cfg_pgsp_auto <= 0 || !__atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE)) return;
    if (t <= (uint32_t)cfg_pgsp_end) return;
    int expected = 0;
    if (__atomic_compare_exchange_n(&auto_pgsp_done_write, &expected, 1, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        pgsp_write_profile();
    }
}

// Caller holds pgsp_rec_lock
static void pgsp_reset_record_state_locked(void) {
    uint8_t trace_limit = pgsp_trace.limit;
    pgsp_trace_reset();
    pgsp_trace.limit = trace_limit;
    __atomic_store_n(&pgsp_clock, fa_tlm.is_v11 && orig_tlm_raw ? PGSP_CLOCK_TLM : PGSP_CLOCK_UNSET,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&pgsp_tick, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&pgsp_snapped, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&auto_pgsp_done_write, 0, __ATOMIC_RELEASE);
    pgsp_w0_len = 0U;
    pgsp_w0_sid = 0U;
    pgsp_w0_tick = 0U;
    pgsp_tick_arr_cnt = 0U;
    pgsp_last_cbm_tick = 0U;
    pgsp_enm_last_tick = 0ULL;
    pgsp_ffm_last_tick = 0ULL;
    pgsp_hbm_last_tick = 0ULL;
    pgsp_chunk_cnt = 0U;
    pgsp_chunk_surf_cnt = 0U;
    pgsp_chunk_last_poll_sid = 0U;
    pgsp_chunk_node_cnt = 0U;
    pgsp_chunk_nodes_cal = 0U;
    memset(pgsp_eol_plans, 0, sizeof(pgsp_eol_plans));
    memset(pgsp_eol_plan_cnt, 0, sizeof(pgsp_eol_plan_cnt));
    memset(&pgsp_tlm_plan, 0, sizeof(pgsp_tlm_plan));
    memset(&pgsp_esg_plan, 0, sizeof(pgsp_esg_plan));
    memset(&pgsp_ffm_plan, 0, sizeof(pgsp_ffm_plan));
    memset(pgsp_cn_offs, 0, sizeof(pgsp_cn_offs));
    pgsp_cn_noffs = 0U;
    pgsp_cn_cal = 0U;
    pgsp_bfs_waves_run = 0ULL;
    pgsp_bfs_hub_skips = 0ULL;
    memset(pgsp_bfs_wave_hits, 0, sizeof(pgsp_bfs_wave_hits));

    uint16_t na = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);
    for (uint16_t a = 0; a < na; a++) {
        uint32_t cap = pgsp_rec_map_cap[a];
        if (cap > 0U) {
            if (pgsp_rank_map[a])     { munmap(pgsp_rank_map[a],     (size_t)cap * sizeof(uint32_t)); pgsp_rank_map[a]     = NULL; }
            if (pgsp_hit_cnt[a])      { munmap(pgsp_hit_cnt[a],      (size_t)cap * sizeof(uint16_t)); pgsp_hit_cnt[a]      = NULL; }
            if (pgsp_last_sample[a])  { munmap(pgsp_last_sample[a],  (size_t)cap * sizeof(uint16_t)); pgsp_last_sample[a]  = NULL; }
            if (pgsp_min_wave[a])     { munmap(pgsp_min_wave[a],     (size_t)cap * sizeof(uint8_t));  pgsp_min_wave[a]     = NULL; }
            if (pgsp_fanin[a])        { munmap(pgsp_fanin[a],        (size_t)cap * sizeof(uint16_t)); pgsp_fanin[a]        = NULL; }
            if (pgsp_fanin_sid[a])    { munmap(pgsp_fanin_sid[a],    (size_t)cap * sizeof(uint16_t)); pgsp_fanin_sid[a]    = NULL; }
            if (pgsp_bfs_seen_sid[a]) { munmap(pgsp_bfs_seen_sid[a], (size_t)cap * sizeof(uint16_t)); pgsp_bfs_seen_sid[a] = NULL; }
            pgsp_rec_map_cap[a] = 0U;
        }
        // Manual replay starts at process startup. Keep slab ordinals unique
        // across loads, discarding only the previous map's samples.
        if (auto_pgsp_hook_active) pgsp_rec_ord[a] = 0U;
        pgsp_rec_snap_ord[a] = 0U;
        pgsp_rank_next[a] = 0U;
        pgsp_max_hits[a] = 0U;
        pgsp_cached_hot[a] = 0U;
        pgsp_has_w0[a] = 0U;
        pgsp_arena_is_chunk[a] = 0U;
    }
    pgsp_flush_retired_sord();
}

static void pgsp_teardown_replay_all(void) {
    uint16_t na = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);
    for (uint16_t a = 0; a < na; a++) {
        if (!__atomic_load_n(&arena_pgsp_active[a], __ATOMIC_ACQUIRE)) continue;
        futex_lock(&arenas[a].lock);
        if (__atomic_load_n(&arena_pgsp_active[a], __ATOMIC_ACQUIRE) && arena_pgsp[a]) {
            pgsp_replay_finish(&arenas[a], a);
        }
        futex_unlock(&arenas[a].lock);
    }
    if (pgsp_file_base && pgsp_file_size > 0U) {
        munmap((void *)pgsp_file_base, pgsp_file_size);
    }
    pgsp_file_base = NULL;
    pgsp_file_size = 0U;
    pgsp_entries = NULL;
    pgsp_num_entries = 0U;
    __atomic_store_n(&pgsp_replay_matched, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&pgsp_replay_done, 0U, __ATOMIC_RELAXED);
}

static const PgspArenaEntry *pgsp_find_entry(uint64_t sym_start, uint32_t slot_size) {
    if (!pgsp_entries || sym_start == 0) return NULL;
    for (uint32_t i = 0; i < pgsp_num_entries; i++) {
        if (pgsp_entries[i].sym_start == sym_start &&
            pgsp_entries[i].slot_size == slot_size) {
            return &pgsp_entries[i];
        }
    }
    return NULL;
}

static inline uint32_t pgsp_map_hash(const PgspReplay *rs, uint32_t pidx) {
    return (pidx * 0x9E3779B1U) >> rs->map_shift;
}

static uint32_t pgsp_replay_slab_of(const PgspReplay *rs, uint32_t pidx) {
    uint32_t mask = (1U << (32U - rs->map_shift)) - 1U;
    for (uint32_t h = pgsp_map_hash(rs, pidx);; h = (h + 1U) & mask) {
        uint32_t k = rs->map_page[h];
        if (k == pidx) return rs->map_slab[h];
        if (k == PGSP_NO_SLAB) return PGSP_NO_SLAB;
    }
}

// Caller holds the arena lock
static uint32_t pgsp_replay_mint(Arena *a, uint16_t aid, PgspReplay *rs, uint32_t si) {
    const uint32_t spages = 32U;
    uint32_t nslots = rs->slots_per_slab;
    uint32_t min_p = 0U;
    if (si >= rs->hot_slabs) {
        if (pgsp_zone2_start_page > 0U) {
            min_p = pgsp_zone2_start_page;
        } else if (cfg_pgsp_cold_tier > 0 && pgsp_cold_start_page > 0U) {
            min_p = pgsp_cold_start_page;
        }
    }
    int32_t np = pool_alloc_pages_from(min_p, spages, NULL);
    if (np < 0) return PGSP_NO_SLAB;
    uint32_t pidx = (uint32_t)np;
    uint32_t full_w = nslots >> 6;
    uint32_t rem_b  = nslots & 63U;
    uint32_t nwords = full_w + (rem_b ? 1U : 0U);
    PageMeta *pm = &page_metas[pidx];
    uint64_t *cur_bm = pm->bm;
    uint64_t bm_cap = cur_bm ? cur_bm[-1] : 0ULL;
    if (!cur_bm || bm_cap < nwords) {
        uint64_t *new_bm = bm_alloc_words(nwords);
        if (!new_bm) {
            pool_free_pages(pidx, spages);
            return PGSP_NO_SLAB;
        }
        for (uint32_t w = 0; w < full_w; w++) new_bm[w] = ~0ULL;
        if (rem_b) new_bm[full_w] = (1ULL << rem_b) - 1ULL;
        __atomic_store_n(&pm->bm, new_bm, __ATOMIC_RELEASE);
        if (cur_bm) bm_retire(cur_bm);
    } else {
        for (uint32_t w = 0; w < full_w; w++) cur_bm[w] = ~0ULL;
        if (rem_b) cur_bm[full_w] = (1ULL << rem_b) - 1ULL;
    }

    uint16_t bias = 0;
    if (!a->no_color && cfg_slack_col && rs->tail_slack >= 64U) {
        uint32_t max_lines = rs->tail_slack >> 6;
        if (max_lines > 1023U) max_lines = 1023U;
        uint32_t seq = a->color_seq++;
        bias = (uint16_t)(((seq * 29U) % (max_lines + 1U)) << 6);
    }

    pm->head_page  = pidx;
    pm->num_slots  = nslots;
    pm->free_count = nslots;
    pm->heap_pos   = 0xFFFFFFFFU;
    pm->base_bias  = bias;
    pm->hint_word  = 0;
    pm->arena_id   = aid;
    pm->slab_pages = (uint8_t)spages;
    for (uint32_t k = 1; k < spages; k++) {
        page_metas[pidx + k].head_page = pidx;
        __atomic_store_n(&page_metas[pidx + k].kind, KIND_SLAB_TAIL, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&pm->kind, KIND_SLAB_HEAD, __ATOMIC_RELEASE);
    page_live_bm_set_range(pidx, spages);

    uint32_t mask = (1U << (32U - rs->map_shift)) - 1U;
    uint32_t h = pgsp_map_hash(rs, pidx);
    while (rs->map_page[h] != PGSP_NO_SLAB && rs->map_page[h] != pidx) h = (h + 1U) & mask;
    rs->map_page[h] = pidx;
    rs->map_slab[h] = (uint16_t)si;
    rs->slab_pidx[si] = pidx;
    if (pgsp_plan.header) {
        pgsp_plan_mint(rs->entry_index, si * nslots, nslots, pidx, bias, a->slot_size);
    }

    a->live_pages += spages;
    if (a->live_pages > a->peak_pages) a->peak_pages = a->live_pages;
    return pidx;
}

// Caller holds the arena lock. Drops a fully free slab that no pending ord targets
static int pgsp_replay_release(Arena *a, PgspReplay *rs, uint32_t head) {
    uint32_t si = pgsp_replay_slab_of(rs, head);
    if (si == PGSP_NO_SLAB || rs->slab_pending[si] != 0U) return 0;
    rs->slab_pidx[si] = PGSP_NO_SLAB;
    uint32_t spg = page_metas[head].slab_pages;
    a->live_pages -= spg;
    page_live_bm_clear_range(head, spg);
    for (uint32_t k = 0; k < spg; k++) {
        __atomic_store_n(&page_metas[head + k].kind, KIND_FREE, __ATOMIC_RELEASE);
    }
    return 1;
}

// Caller holds the arena lock. Hands the minted slabs over to the regular path
static void pgsp_replay_finish(Arena *a, uint16_t aid) {
    PgspReplay *rs = arena_pgsp[aid];
    for (uint32_t i = 0; i < rs->nslabs; i++) {
        uint32_t hp = rs->slab_pidx[i];
        if (hp == PGSP_NO_SLAB) continue;
        PageMeta *hpm = &page_metas[hp];
        if (hpm->free_count > 0U && hpm->free_count < hpm->num_slots) {
            arena_heap_push(a, hp);
        }
    }
    for (uint32_t i = 0; i < rs->nslabs; i++) {
        uint32_t hp = rs->slab_pidx[i];
        if (hp == PGSP_NO_SLAB) continue;
        PageMeta *hpm = &page_metas[hp];
        if (hpm->free_count == hpm->num_slots) {
            int can_recycle_last = cfg_full_recycle && !a->is_nursery && hpm->num_slots >= 32U &&
                                   (!cfg_recycle_hyst || a->peak_pages > a->min_slab_pages);
            if (a->avail_len > 0U || can_recycle_last) {
                uint32_t spg = hpm->slab_pages;
                a->live_pages -= spg;
                page_live_bm_clear_range(hp, spg);
                for (uint32_t k = 0; k < spg; k++) {
                    __atomic_store_n(&page_metas[hp + k].kind, KIND_FREE, __ATOMIC_RELEASE);
                }
                pool_free_pages(hp, spg);
            } else {
                arena_heap_push(a, hp);
            }
        }
    }
    if (a->live_pages == 0U) a->slabs_minted = 0U;
    __atomic_store_n(&arena_pgsp_active[aid], 0U, __ATOMIC_RELEASE);
    arena_pgsp[aid] = NULL;
    meta_free(rs, rs->meta_bytes);
    __atomic_fetch_add(&pgsp_replay_done, 1U, __ATOMIC_RELAXED);
}

// V2 identifies the original class, not the individual request sizes. Use
// the promoting request as a hint only. Mixed sites can still spill later.
static uint32_t pgsp_replay_stride(const PgspArenaEntry *ent, uint32_t request) {
    uint32_t orig = ent->slot_size;
    uint32_t q = (uint32_t)cfg_pgsp_tight;
    if (!q || !request || request >= orig || orig < 256U ||
        (uint64_t)orig * ent->total_ord < (16ULL << 20) ||
        (uint64_t)orig * ent->ranked_cnt < (1ULL << 20) ||
        ent->ranked_cnt > ent->total_ord) return orig;
    uint32_t stride = (request + q - 1U) & ~(q - 1U);
    // Keep power-of-two objects from repeatedly hitting the same sets.
    if ((stride & (stride - 1U)) == 0U) stride += q;
    return stride < orig ? stride : orig;
}

static void pgsp_setup_replay_sized(uint16_t aid, uint64_t sym_start, uint32_t request) {
    if (!pgsp_entries || sym_start == 0) return;
    Arena *a = &arenas[aid];
    const PgspArenaEntry *ent = pgsp_find_entry(sym_start, a->slot_size);
    if (!ent || !ent->slot_size || !ent->total_ord || ent->hot_cnt > ent->ranked_cnt ||
        ent->ranked_cnt > ent->total_ord) return;
    size_t table_end = sizeof(PgspFileHeader) + (size_t)pgsp_num_entries * sizeof(PgspArenaEntry);
    if (ent->data_off < table_end || (ent->data_off & 3U) != 0U ||
        ent->data_off > pgsp_file_size) return;
    if ((size_t)ent->total_ord > (pgsp_file_size - (size_t)ent->data_off) / sizeof(uint32_t)) return;

    uint32_t stride = pgsp_replay_stride(ent, request);
    const uint32_t spages = 32U;
    size_t slab_bytes = (size_t)spages << PAGE_SHIFT;
    int want_ckb = (!a->no_color && cfg_color_kb > 0 && spages >= 8U);
    if (want_ckb && cfg_even_color) {
        uint32_t s = stride;
        int is_odd64 = (s >= 192U) && ((s & 63U) == 0) && (((s >> 6) & 1U) == 1U);
        if (is_odd64) want_ckb = 0;
    }
    size_t min_slack = want_ckb ? ((size_t)cfg_color_kb << 10) : 0ULL;
    size_t max_slack = (slab_bytes >> 4) & ~63ULL;
    if (min_slack > max_slack) min_slack = max_slack;
    uint32_t nslots = (uint32_t)((slab_bytes - min_slack) / stride);
    if (nslots == 0U) return;
    size_t tail_slack = slab_bytes - (size_t)nslots * stride;

    uint64_t nslabs64 = ((uint64_t)ent->total_ord + (uint64_t)nslots - 1ULL) / (uint64_t)nslots;
    if (nslabs64 == 0ULL || nslabs64 > 2048ULL) return;
    uint32_t nslabs = (uint32_t)nslabs64;

    const uint32_t *tslots = (const uint32_t *)(pgsp_file_base + ent->data_off);
    // V2 maps are permutations. The last slab's unused capacity is not
    // part of the ordinal space, even if a padded target would fit there.
    size_t seen_bytes = (size_t)((ent->total_ord + 63ULL) >> 6) * sizeof(uint64_t);
    uint64_t *seen_bm = (uint64_t *)mmap(NULL, seen_bytes, PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (seen_bm == MAP_FAILED) return;
    for (uint32_t i = 0; i < ent->total_ord; i++) {
        uint64_t ts = (uint64_t)tslots[i];
        if (ts >= ent->total_ord) {
            munmap(seen_bm, seen_bytes);
            return;
        }
        uint64_t mask = 1ULL << (ts & 63ULL);
        if ((seen_bm[ts >> 6] & mask) != 0ULL) {
            munmap(seen_bm, seen_bytes);
            return;
        }
        seen_bm[ts >> 6] |= mask;
    }
    munmap(seen_bm, seen_bytes);

    uint32_t map_bits = 1U;
    while ((1U << map_bits) < nslabs * 2U) map_bits++;
    uint32_t map_size = 1U << map_bits;
    size_t got = 0;
    size_t need = sizeof(PgspReplay) + (size_t)nslabs * 2U * sizeof(uint32_t) +
                  (size_t)map_size * (sizeof(uint32_t) + sizeof(uint16_t));
    PgspReplay *rs = (PgspReplay *)meta_alloc(need, &got);
    if (!rs) return;
    rs->slab_pidx    = (uint32_t *)(rs + 1);
    rs->slab_pending = rs->slab_pidx + nslabs;
    rs->map_page     = rs->slab_pending + nslabs;
    rs->map_slab     = (uint16_t *)(rs->map_page + map_size);
    rs->meta_bytes   = got;
    rs->map_shift    = 32U - map_bits;
    memset(rs->slab_pidx, 0xFF, (size_t)nslabs * sizeof(uint32_t));
    memset(rs->slab_pending, 0, (size_t)nslabs * sizeof(uint32_t));
    memset(rs->map_page, 0xFF, (size_t)map_size * sizeof(uint32_t));
    for (uint32_t i = 0; i < ent->total_ord; i++) rs->slab_pending[tslots[i] / nslots]++;

    rs->entry_index    = (uint32_t)(ent - pgsp_entries);
    rs->target_slot    = tslots;
    rs->nslabs         = nslabs;
    rs->slots_per_slab = nslots;
    rs->total_ord      = ent->total_ord;
    rs->cur_ord        = 0;
    uint64_t hot_slabs64 = ((uint64_t)ent->ranked_cnt + (uint64_t)nslots - 1ULL) / (uint64_t)nslots;
    rs->hot_slabs      = (hot_slabs64 > (uint64_t)nslabs) ? nslabs : (uint32_t)hot_slabs64;
    rs->tail_slack     = (uint32_t)tail_slack;
    if (stride != a->slot_size) {
        arena_set_stride(a, stride);
        pgsp_tight_expected[aid] = ent->total_ord;
    }
    a->slabs_minted    = 5U;
    arena_pgsp[aid]    = rs;
    __atomic_store_n(&arena_pgsp_active[aid], 1U, __ATOMIC_RELEASE);
    __atomic_fetch_add(&pgsp_replay_matched, 1U, __ATOMIC_RELAXED);
}

static void pgsp_setup_replay_arena(uint16_t aid, uint64_t sym_start) {
    // Auto-PGSP can attach to already published arenas. Never resize them.
    pgsp_setup_replay_sized(aid, sym_start, 0U);
}
