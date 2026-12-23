#ifndef FA_TYPES_H
#define FA_TYPES_H

#include <cpuid.h>

// ============================================================================
// Shared constants, data structures, globals, and low-level helpers
// ============================================================================

#define PAGE_SHIFT        16ULL                        // 64 KiB base quantum
#define PAGE_SIZE         (1ULL << PAGE_SHIFT)         // 65,536 B
#define MED_SLAB_PAGES    4U                           // 256 KiB for > 1024 B classes
#define MAX_POOL_GB       128ULL                       // Up to 128 GiB virtual pool (1GiB HugeTLB + 2MiB THP)
#define MAX_PAGES         ((MAX_POOL_GB << 30) >> PAGE_SHIFT) // 2,097,152 pages
#define PAGE_BM_WORDS     (MAX_PAGES / 64)             // 32,768 words (256 KiB)
#define PAGE_BM_L1_WORDS  (PAGE_BM_WORDS / 64)         // 512 words

#define MAX_CLASSES       128
#define MAX_LUT_IDX       2053                         // (32832 + 15) >> 4
#define MAX_ARENAS        8192
#define PC_TABLE_SIZE     131072                       // Power of 2 (covers 30K+ sites at <25% load)
#define WRAP_CACHE_SIZE   16384
#define OS_INIT_CAP       16384U
#define OS_TOMBSTONE      ((void *)(uintptr_t)1)

#define KIND_FREE         0
#define KIND_SLAB_HEAD    1
#define KIND_SLAB_TAIL    2
#define KIND_LARGE_HEAD   3
#define KIND_LARGE_TAIL   4

#define FA_MAX_EOL_LISTS  256
#define FA_MAX_CHILDREN   8

typedef struct {
    uintptr_t addr;
    size_t    func_len;
    uint32_t  list_count;
    uint32_t  entry_stride;
    uint32_t  count_off;
    int       has_flag;
    int       valid;
} FaEolInfo;

typedef struct {
    uintptr_t addr;
    size_t    func_len;
    uintptr_t finish_addr;
    uint32_t  begin_off;
    uint32_t  end_off;
    uint32_t  tick_off;
    uint32_t  mt_out_off;
    uint32_t  mt_stride;
    uint32_t  atomic_off;
    uint32_t  vt_idx;
    int32_t   goocb_delta;
    uint32_t  goocb_red_off;
    uint32_t  goocb_grn_off;
    uint32_t  goocb_state_off; // optional prefetch target only, zero if unknown
    int       valid;
    int       goocb_valid;
} FaCbmInfo;

typedef struct {
    uintptr_t addr;
    size_t    func_len;
    uintptr_t tl_update_addr;
    uintptr_t finish_addr;
    uintptr_t ctx_vtable_addr;
    uint32_t  state_ptr_off;
    uint32_t  groups_begin_off;
    uint32_t  groups_end_off;
    uint32_t  grp_sent_off;
    uint32_t  mt_begin_off;
    uint32_t  mt_end_off;
    uint32_t  mt_stride;
    uint32_t  map_ptr_off;
    uint32_t  tick_in_map_off;
    uint32_t  atomic_off;
    uint32_t  grp_ctx_off;
    uint32_t  grp_id_off;
    uint32_t  grp_iter_off;
    int32_t   node_delta;
    int       is_v11;
    int       valid;
    int       detour_valid;
} FaTlmInfo;

typedef struct {
    uintptr_t addr;
    size_t    func_len;
    uint32_t  flag_off;
    uint32_t  net_list_off;
    uint32_t  sub_list_off;
    uint32_t  esg_begin_off;
    uint32_t  esg_end_off;
    uint32_t  esg_mem_begin_off; // Mode 1 (2.1+): ESG::members begin (0x28)
    uint32_t  esg_mem_end_off;   // Mode 1 (2.1+): ESG::members end (0x30)
    uint32_t  esg_mem_stride;    // Mode 1 (2.1+): sizeof(Member) (0x30)
    uint32_t  esg_mem_ptr_off;   // Mode 1 (2.1+): ptr field inside Member (0x08)
    uint32_t  tree_hdr_off;
    uint32_t  tree_left_off;
    uint32_t  vec_begin_off;
    uint32_t  vec_end_off;
    uint32_t  cat_begin_off;     // Mode 2 (1.1/2.0): ElectricNetwork::categories begin (0xc8)
    uint32_t  cat_end_off;       // Mode 2 (1.1/2.0): ElectricNetwork::categories end (0xd0)
    uint32_t  cat_stride;        // Mode 2 (1.1/2.0): sizeof(Category) (0x40)
    uint32_t  src_begin_off;     // Mode 2 (1.1/2.0): Category::sources begin (0x10)
    uint32_t  src_end_off;       // Mode 2 (1.1/2.0): Category::sources end (0x18)
    int       has_cat_loop;
    int       mode;      // 1=ESG ptr vector (2.1+), 2=_Rb_tree of energy source vectors (1.1/2.0)
    int       is_v11;
    int       valid;
} FaEnmInfo;

typedef struct {
    uintptr_t addr;
    size_t    func_len;
    uint32_t  vec_begin_off;
    uint32_t  vec_end_off;
    uint32_t  net_buf_begin_off;
    uint32_t  net_buf_end_off;
    uint32_t  buf_stride;
    int       is_v11;
    int       valid;
} FaHbmInfo;

typedef struct {
    uintptr_t addr;
    uintptr_t hook_addr;
    size_t    func_len;
    uint32_t  flag_off;
    uint32_t  begin_off;
    uint32_t  end_off;
    uint32_t  seg_ptr_off;
    int       pre_claimed;
    int       valid;
} FaFfmInfo;

typedef struct {
    uintptr_t addr;
    size_t    func_len;
    int       valid;
} FaChunkInfo;

typedef struct {
    uintptr_t addr;
    size_t    func_len;
    int       valid;
} FaMapLoadInfo;

typedef struct {
    uint16_t off;
    uint16_t sub_off;
    uint16_t sub2_off;
    uint8_t  lines;
    uint8_t  tail_line;
    uint8_t  has_sub;
    uint8_t  sub_lines;
    uint8_t  has_sub2;
    uint8_t  sub2_lines;
} FaChildSpec;

typedef struct {
    uint16_t    node_off;
    uint16_t    body_bytes;
    uint16_t    primary_aid;
    uint8_t     uniform;
    uint8_t     n_children;
    uint8_t     state;      // 0=uncalibrated, 1=initial, 2=locked
    uint8_t     runs_seen;
    FaChildSpec ch[FA_MAX_CHILDREN];
} FaListPlan;

typedef struct {
    uintptr_t addr;
    size_t    func_len;
    int       valid;
} FaTickInfo;

static FaEolInfo   fa_eol;
static FaCbmInfo   fa_cbm;
static FaTlmInfo   fa_tlm;
static FaEnmInfo   fa_enm;
static FaFfmInfo   fa_ffm;
static FaHbmInfo   fa_hbm;
static FaChunkInfo fa_chunk;
static FaTickInfo    fa_tick;
static FaMapLoadInfo fa_map_load;

typedef struct {
    uint64_t *bm;             // KIND_SLAB_HEAD: bitmap storage (bm[-1] holds bm_cap); preserved across reuse
    uint32_t  head_page;      // head page index for SLAB_TAIL / LARGE_TAIL
    uint32_t  free_count;     // KIND_SLAB_HEAD: free slots; KIND_LARGE_HEAD: span npages
    uint32_t  num_slots;      // KIND_SLAB_HEAD: total slots in slab
    uint32_t  heap_pos;       // index in Arena::avail_heap (0xFFFFFFFF if not in heap)
    uint16_t  base_bias;      // 64B-multiple cache-set color offset
    uint16_t  hint_word;      // first potentially non-zero bitmap word
    uint16_t  arena_id;       // owning Arena index
    uint8_t   slab_pages;     // 1..64 pages
    uint8_t   kind;           // KIND_FREE..KIND_LARGE_TAIL
} PageMeta;
_Static_assert(sizeof(PageMeta) == 32, "PageMeta must remain 32 bytes");

typedef struct __attribute__((aligned(64))) {
    int       lock;
    uint32_t  slot_size;
    uint64_t  magic_mul;
    uint32_t *avail_heap;     // binary min-heap of PageMeta indices ordered by physical page
    uint32_t  avail_len;
    uint32_t  avail_cap;
    uint32_t  live_pages;
    uint32_t  peak_pages;
    uint32_t  cur_pidx;       // slab of the previous allocation
    uint32_t  cur_slot;
    uintptr_t caller_pc;
    uint16_t  color_seq;
    uint8_t   slabs_minted;   // saturates at 5, only the geometric slab growth reads it
    uint8_t   base_class;
    uint8_t   min_slab_pages;
    uint8_t   is_nursery;
    uint8_t   no_color;
} Arena;
_Static_assert(sizeof(Arena) == 64, "Arena must remain 64 bytes");

typedef struct {
    uint64_t key;             // ((uint64_t)(bclass + 1) << 48) | (pc & 0xFFFFFFFFFFFF)
    uint32_t hits;
    uint16_t arena_id;        // 0xFFFF until promoted
} PcSite;

typedef struct {
    uint64_t key;
    uint16_t arena_id;
} TlsPcEntry;

#define TLS_PC_CACHE_SIZE 128 // 2 KiB per thread in L1d, prevents 1 MiB pc_table L2/L3 pollution
static __thread __attribute__((tls_model("initial-exec"))) TlsPcEntry tls_pc_cache[TLS_PC_CACHE_SIZE];

// Lock-free per-arena TLS magazine for worker threads only (!tls_is_main)
#define WTLS_BUCKETS 64
#define WTLS_DEPTH   16
typedef struct {
    uint16_t arena_id;
    uint16_t count;
    void    *ptrs[WTLS_DEPTH];
} WtlsBucket;
typedef struct WtlsCache {
    WtlsBucket        b[WTLS_BUCKETS];
    struct WtlsCache *next_free;
} WtlsCache;

#define WTLS_EXITED ((WtlsCache *)(uintptr_t)1)

static __thread __attribute__((tls_model("initial-exec"))) int tls_is_main;
static __thread __attribute__((tls_model("initial-exec"))) uint32_t tls_surf_shard;
static __thread __attribute__((tls_model("initial-exec"))) WtlsCache *tls_wtls_ptr;
static pthread_key_t wtls_key;
static int           wtls_key_ready;
static WtlsCache    *wtls_free_list;

// Packed single-word atomic entry: bit 63 = valid, bits [62:48] = qword_delta, bits [47:0] = pc
static uint64_t       wrap_cache[WRAP_CACHE_SIZE] __attribute__((aligned(64)));
static uint32_t       stat_wrap_misses;

typedef struct {
    void  *base;
    void  *user_ptr;
    size_t map_size;
    size_t usable;
} OsAllocEntry;

static uint8_t       *pool_base;
static size_t         pool_size;
static size_t         pool_huge_bytes;
static size_t         pool_huge_budget;
static int            slice_state[MAX_POOL_GB]; // 0=1GiB candidate, 2=ready (1GiB/THP), 3=quarantined
static int            pool_huge_failed;
static int            huge_lock;
static uint32_t       pool_total_pages;
static uint32_t       pool_high_water;
static uint32_t       pool_hot_hw;
static uint32_t       cold_start_page;
static uint32_t       pool_live_pages;
static uint32_t       pool_peak_pages;
static int            pool_is_1gb;
static int            pool_lock;
static uintptr_t      exe_load_bias;
static uintptr_t      exe_x_start[4];
static uintptr_t      exe_x_end[4];
static int            exe_x_count;

// Global free 64 KiB page bitmap (bit 1 = free, bit 0 = allocated)
static uint64_t       page_bm_l2[PAGE_BM_WORDS];
static uint64_t       page_bm_l1[PAGE_BM_L1_WORDS];
// Compact committed-live 64 KiB page bitmap (bit 1 = KIND_SLAB_HEAD..KIND_LARGE_TAIL)
// 32 KiB per 16 GiB (256x smaller than page_metas) for low-footprint safe-mem checks.
static uint64_t       page_live_bm[PAGE_BM_WORDS];
static uint32_t       large_color_seq;

// Metadata bump pool + size-segregated free lists (64 B .. 64 KiB)
#define META_POOL_BYTES (128ULL << 20)
#define META_BUCKETS    11
static uint8_t       *meta_pool;
static size_t         meta_bump;
static int            meta_lock;
static void          *meta_freelists[META_BUCKETS];

static PageMeta      *page_metas;
static Arena          arenas[MAX_ARENAS];
static uint32_t       num_classes;
static uint32_t       class_slots[MAX_CLASSES];
static uint16_t       nursery_arena[MAX_CLASSES];
static uint16_t       aligned_arena_id[9]; // 128 B .. 32 KiB power-of-two aligned arenas
static uint16_t       next_arena;
static uint8_t        size_lut[MAX_LUT_IDX + 1]; // (size + 15) >> 4 -> class index
static uint8_t        class_8b = 0xFF;

static PcSite        *pc_table;
static int            pc_lock;

// ELF .symtab Symbol Resolver, Semantic Categorizer & Tiering Metadata
typedef struct {
    uint64_t start;
    uint64_t end;
    uint32_t name_off;
} SymEntry;

#define FUNC_ARENA_SIZE 32768U
typedef struct {
    uint64_t key;      // ((uint64_t)(bclass + 1) << 48) | (func_start & 0xFFFFFFFFFFFFULL)
    uint16_t arena_id;
} FuncArenaEntry;

enum FaCategory {
    CAT_NONE = 0,
    CAT_TRANSPORT_LINE,
    CAT_TRANSPORT_BELT,
    CAT_UNDERGROUND_BELT,
    CAT_SPLITTER,
    CAT_LOADER,
    CAT_LINKED_BELT,
    CAT_LANE_SPLITTER,
    CAT_BELT_ITEMS,
    CAT_INSERTER,
    CAT_ASSEMBLER,
    CAT_ELECTRIC_POLE,
    CAT_PIPE,
    CAT_FLUID_BOX,
    CAT_CHUNK,
    CAT_DESERIALISER_TMP,
    CAT_LUA,
    CAT_SPRITE_COLD,
    CAT_PROPTREE_COLD,
    CAT_COUNT
};

static const char *const cat_names[CAT_COUNT] = {
    "-",
    "TransportLine",
    "TransportBelt",
    "UndergroundBelt",
    "Splitter",
    "Loader",
    "LinkedBelt",
    "LaneSplitter",
    "BeltItems",
    "Inserter",
    "AssemblingMachine",
    "ElectricPole",
    "Pipe",
    "FluidBox",
    "SurfaceChunk",
    "Tmp:Deserialiser",
    "Lua",
    "Cold:Sprite",
    "Cold:PropTree"
};

static SymEntry       *sym_table;
static uint32_t        sym_count;
static const char     *sym_strtab;
static size_t          sym_strtab_size;
static char            exe_build_id[65];

static FuncArenaEntry *func_arena_table;
static uint16_t        cat_arena[CAT_COUNT][MAX_CLASSES];
static uint8_t         arena_cat[MAX_ARENAS];
#define TIER_HOT  0
#define TIER_COLD 1
static uint8_t         arena_tier[MAX_ARENAS];
static uint32_t        arena_sym_off[MAX_ARENAS];
static uint64_t        arena_sym_start[MAX_ARENAS];
static uint32_t        arena_site_count[MAX_ARENAS];

// PGSP: Profile-Guided Deterministic Slot Placement (Record & Replay)
#define PGSP_MAGIC   0x50475350U
#define PGSP_VERSION 2U

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t num_entries;
    uint32_t reserved;
    char     build_id[64];
} PgspFileHeader;

typedef struct {
    uint64_t sym_start;
    uint32_t slot_size;
    uint32_t total_ord;
    uint32_t hot_cnt;
    uint32_t ranked_cnt;
    uint32_t data_off;
} PgspArenaEntry;

#define PGSP_NO_SLAB 0xFFFFFFFFU

typedef struct {
    const uint32_t *target_slot;
    uint32_t       *slab_pidx;    // PGSP_NO_SLAB until minted and after release
    uint32_t       *slab_pending; // ords still to be placed in each slab
    uint32_t       *map_page;     // head page to slab index, open addressing
    uint16_t       *map_slab;
    size_t          meta_bytes;
    uint32_t        map_shift;
    uint32_t        nslabs;
    uint32_t        slots_per_slab;
    uint32_t        total_ord;
    uint32_t        cur_ord;
    uint32_t        hot_slabs;
    uint32_t        entry_index;
    uint32_t        tail_slack;
} PgspReplay;

static char            cfg_pgsp_record_buf[4096];
static char            cfg_pgsp_replay_buf[4096];
static const char     *cfg_pgsp_record    = NULL;
static const char     *cfg_pgsp_replay    = NULL;
static int             cfg_pgsp_start     = 50;
static int             cfg_pgsp_end       = 1050;
static int             cfg_pgsp_stride    = 10;
static int             cfg_pgsp_rotate    = 0;
static int             cfg_pgsp_children  = 1;
static int             cfg_pgsp_ext       = 0;     // 0=EOL+CBM+TLM only, 1=+ENM+FFM Wave-0 recording
static int             cfg_pgsp_chunk     = 0;     // 0=off, 1=2D spatial Morton Chunk packing
static int             cfg_pgsp_cold_tier = 0;
static int             cfg_pgsp_hot_slice = 0;     // 1=3-zone hot-first HugeTLB packing on replay
static int             cfg_pgsp_tight     = 0;     // manual replay, 16 or 32 byte stride quantum
static uint32_t        pgsp_zone1_start_page = 0;
static uint32_t        pgsp_zone2_start_page = 0;
static int             cfg_pgsp_hops      = 0;     // 0=legacy Round 3 offsets, 1..6=generic BFS N-hop scanner
static int             cfg_pgsp_hub_cap   = 32;    // max per-sample fan-in before skipping BFS expansion
static int             cfg_pgsp_inner_max = 0;     // max inner-object offset accepted by BFS slot resolver
static int             cfg_pgsp_scan_max  = 4096;  // max slot body size (bytes) scanned by BFS
static uint32_t        pgsp_cold_start_page = 0;
static int             pgsp_rec_active    = 0;
static int             pgsp_eol_hook_active = 0;

typedef struct PgspOrdHdr {
    struct PgspOrdHdr *next_retired;
    size_t             map_bytes;
    uint32_t           cap;
    uint32_t           pad;
} PgspOrdHdr;

// Record-mode state (allocated only when FA_PGSP_RECORD is set)
static uint32_t      **pgsp_slab_ord;
static PgspOrdHdr     *pgsp_ord_retired_head;
static uint32_t        pgsp_rec_ord[MAX_ARENAS];
static uint32_t        pgsp_rec_snap_ord[MAX_ARENAS];
static uint32_t        pgsp_rec_map_cap[MAX_ARENAS];
static uint32_t       *pgsp_rank_map[MAX_ARENAS];
static uint16_t       *pgsp_hit_cnt[MAX_ARENAS];
static uint16_t       *pgsp_last_sample[MAX_ARENAS];
static uint16_t        pgsp_max_hits[MAX_ARENAS];
static uint32_t        pgsp_rank_next[MAX_ARENAS];
static uint8_t       pgsp_arena_is_chunk[MAX_ARENAS];
static uint8_t        *pgsp_min_wave[MAX_ARENAS];
static uint16_t       *pgsp_fanin[MAX_ARENAS];
static uint16_t       *pgsp_fanin_sid[MAX_ARENAS];
static uint16_t       *pgsp_bfs_seen_sid[MAX_ARENAS];
static int             pgsp_rec_lock;
static int             scout_init_lock;
static uint32_t        pgsp_tick;
static int             pgsp_snapped;

// Replay-mode state (allocated only when FA_PGSP_REPLAY is set)
static const uint8_t        *pgsp_file_base;
static size_t                pgsp_file_size;
static const PgspArenaEntry *pgsp_entries;
static uint32_t              pgsp_num_entries;
static PgspReplay           *arena_pgsp[MAX_ARENAS];
static uint8_t               arena_pgsp_active[MAX_ARENAS];
static uint32_t              pgsp_replay_matched;
static uint32_t              pgsp_replay_done;
static uint32_t              pgsp_tight_expected[MAX_ARENAS];
static uint32_t              pgsp_tight_placed[MAX_ARENAS];
static uint32_t              pgsp_tight_skipped[MAX_ARENAS];

// Shared trampoline page for auto-decoded detours
static uint8_t        *fa_tramp_page;
static size_t          fa_tramp_off;

// Scout / Helper Prefetch Thread configuration (replaces FA_EOL_OPT)
static int             cfg_scout          = 0;     // 0=off, 1=prefetcht0, 2=prefetcht2, 3=demand load
static int             cfg_scout_pipe     = 0;     // 1=delayed children, 2=delayed sparse hints
static int             cfg_fb_budget      = 0;     // Scout EOL hints, 1=probe, 2=fixed cap
static int             cfg_scout_wait     = 0;     // monitored idle grace period
static int             cfg_keepalive      = 0;     // refresh shared targets discovered by Scout
static int             cfg_scout_lead_kb  = 0;     // 0=auto (L3/16 clamped [256, 4096] KiB)
static int             cfg_scout_children = 1;     // 1=entity-aware children + generic fallback, 0=body only
static int             cfg_scout_cpu      = -1;    // -1=auto physical core sharing L3 with main thread
static int             cfg_scout_mgr      = 0;     // bit 0=ElectricNetworkManager, bit 1=FluidFlowManager
static int             cfg_scout_threads  = 1;     // 1=single scout, 2=dual-scout split pipeline
static int             cfg_scout_cpu2     = -1;    // -1=auto 2nd non-sibling physical core sharing L3
static int             cfg_pin_threads    = 0;     // 0 off, 1 pin tick and scout, 2 confine workers to tick L3
static int             cfg_main_cpu       = -1;    // auto best primary core, or explicit tick CPU
static int             cfg_scout_auto     = 1;     // 1=online A/B auto-tune ({off,L3/32,L3/16,L3/8}) when lead_kb==0
static int             scout_detour_active = 0;
static int             scout_enm_detour_active = 0;
static int             scout_ffm_detour_active = 0;

static OsAllocEntry  *os_table;
static uint32_t       os_cap;
static uint32_t       os_count;
static uint32_t       os_used;
static int            os_lock;
static uint16_t       atfork_arena_count;

// Runtime configuration flags
static int            cfg_pool_gb      = 0;  // 0 = auto-claim all free 1 GiB hugepages (up to MAX_POOL_GB)
static int            cfg_lazy         = 1;  // 1 = lazy 1 GiB slice commitment on demand, 0 = upfront
static int            cfg_unwrap       = 1;
static int            cfg_promote      = 32;
static int            cfg_pc_shift     = 8;  // right-shift caller PC (256B bucket) to co-locate sibling allocs
static int            cfg_geom_slab    = 2;
static int            cfg_full_recycle = 1;
static int            cfg_recycle_hyst = 1;  // retain single initial slab of tiny scratch arenas
static int            cfg_wtls         = 1;  // lock-free per-arena TLS magazine on worker threads (!tls_is_main)
static int            cfg_color        = 1;
static int            cfg_odd64        = 1;  // odd-64B anti-aliasing for classes >= 512 B
static int            cfg_align64      = 1;  // 64B cache-line alignment for classes >= 240 B
static int            cfg_slack_col    = 1;
static int            cfg_color_kb     = 4;  // 4 KiB L1d coloring slack on >= 512 KiB slabs
static int            cfg_even_color   = 1;  // apply cfg_color_kb only to even-64B / <= 160 B classes
static int            cfg_a48          = 0;
static int            cfg_a600         = 1;
static int            cfg_allow_8b     = 0;
static int            cfg_tight_big    = 0;
static int            cfg_next_fit     = 1;  // keep filling the previous slab in slot order
static int            cfg_sym          = 1;  // resolve ELF .symtab enclosing function per caller
static int            cfg_sym_cat      = 0;  // semantic cross-function Factorio categorization (0 = sym_fn)
static int            cfg_surf_shard   = 0;  // 1=per-surface post-load churn sharding (opt-in)
static int            cfg_tier         = 0;  // 0=off, 1=load-tmp only, 2=+passive/cold, 3=+ForceData chart
static int            cfg_huge_text    = 0;  // 0=off, 1=.text only, 2=.text+.rodata+.data.rel.ro
static size_t         huge_text_bytes  = 0;
static int            cfg_cb_opt       = 0;  // 0=off, 1=AMAC prefetcht0, 2=AMAC prefetchnta+t0, 3=batch only
static int            cfg_cb_prefetchw = 1; // mode 2 state hint, subject to CPU and layout checks
static int            cfg_cb_batch     = 64; // 8..128
static int            cfg_cb_d1        = 16;
static int            cfg_cb_d2        = 10;
static int            cfg_cb_d3        = 4;
static int            cb_detour_active = 0;
static int            cfg_tl_opt       = 0;  // 0=off, 1=rolling T0, 2=rolling NTA, 3=one ahead, 4=batch only
static int            cfg_tl_batch     = 1;  // 1..16 groups per lock xadd
static int            cfg_tl_prefetchw = 0;  // write hints on supported CPUs
static int            cfg_tl_children  = 0;  // 0..2 ranked child fields
static int            cfg_tl_d1        = 2;  // 2..4 body distance
static int            cfg_tl_d2        = 1;  // 1..D1-1 child distance
static int            cfg_tl_lines     = 2;  // 2..4 body cache lines
static int            tl_detour_active = 0;
static int            cfg_target_proc  = 0;
static int            cfg_stats        = 0;
static int            init_state       = 0;

#ifdef FA_TESTING
static int            test_fail_huge   = 0;  // 1 fails HugeTLB mmap, 2 also fails the THP restore
#define TEST_FAIL_HUGE    (test_fail_huge >= 1)
#define TEST_FAIL_RESTORE (test_fail_huge >= 2)
#else
#define TEST_FAIL_HUGE    0
#define TEST_FAIL_RESTORE 0
#endif

#if defined(__x86_64__)
#define FA_NOAVX_ATTR __attribute__((target("no-avx")))
#define FA_ENTRY_ATTR __attribute__((noinline, optimize("no-omit-frame-pointer"), target("no-avx")))
#else
#define FA_NOAVX_ATTR
#define FA_ENTRY_ATTR __attribute__((noinline, optimize("no-omit-frame-pointer")))
#endif

static inline void futex_lock(int *lk) {
    int c = 0;
    if (__builtin_expect(__atomic_compare_exchange_n(lk, &c, 1, 0,
                                                     __ATOMIC_ACQUIRE, __ATOMIC_RELAXED), 1)) {
        return;
    }
    for (int i = 0; i < 256; i++) {
        if (__atomic_load_n(lk, __ATOMIC_RELAXED) == 0) {
            c = 0;
            if (__atomic_compare_exchange_n(lk, &c, 1, 0,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                return;
            }
        }
        __builtin_ia32_pause();
    }
    int saved_errno = errno;
    while (__atomic_exchange_n(lk, 2, __ATOMIC_ACQUIRE) != 0) {
        syscall(SYS_futex, lk, FUTEX_WAIT_PRIVATE, 2, NULL, NULL, 0);
    }
    errno = saved_errno;
}

static inline void futex_unlock(int *lk) {
    if (__builtin_expect(__atomic_exchange_n(lk, 0, __ATOMIC_RELEASE) == 2, 0)) {
        int saved_errno = errno;
        syscall(SYS_futex, lk, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
        errno = saved_errno;
    }
}

FA_NOAVX_ATTR
static inline uint64_t hash64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return k;
}

static inline void fa_write_stderr(const void *buf, size_t len) {
    ssize_t r = write(2, buf, len);
    (void)r;
}

static inline void fa_write_stderr_sn(const char *buf, size_t cap, int n) {
    if (n <= 0 || cap == 0) return;
    size_t len = ((size_t)n >= cap) ? (cap - 1U) : (size_t)n;
    fa_write_stderr(buf, len);
}

static int env_flag(const char *name, int def) {
    const char *v = getenv(name);
    if (!v || !*v) return def;
    return atoi(v);
}

static inline int ptr_in_pool(const void *p, uintptr_t pbase, size_t psz) {
    return p && ((uintptr_t)p - pbase) < psz;
}

static inline void page_live_bm_set_range(uint32_t p, uint32_t npages) {
    uint32_t end = p + npages;
    while (p < end) {
        uint32_t w = p >> 6;
        uint32_t b = p & 63U;
        uint32_t take = 64U - b;
        if (take > end - p) take = end - p;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        __atomic_fetch_or(&page_live_bm[w], mask, __ATOMIC_RELEASE);
        p += take;
    }
}

static inline void page_live_bm_clear_range(uint32_t p, uint32_t npages) {
    uint32_t end = p + npages;
    while (p < end) {
        uint32_t w = p >> 6;
        uint32_t b = p & 63U;
        uint32_t take = 64U - b;
        if (take > end - p) take = end - p;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        __atomic_fetch_and(&page_live_bm[w], ~mask, __ATOMIC_RELEASE);
        p += take;
    }
}

static int fa_has_prefetchw(void) {
    unsigned a, b, c, d;
    return __get_cpuid(0x80000001U, &a, &b, &c, &d) && (c & bit_PRFCHW);
}

static inline void fa_prefetch_write(const void *p) {
    // The portable build can lower __builtin_prefetch(p, 1, 3) to a read.
    // Only the CPUID-gated paths may issue this instruction.
    __asm__ volatile ("prefetchw %0" : : "m"(*(const char *)p));
}

// Range-only check for non-faulting PREFETCH* instructions (zero metadata loads).
static inline int fa_safe_prefetch(const void *p, size_t need_bytes, uintptr_t pbase, size_t hw_bytes) {
    if (!p || need_bytes == 0ULL) return 0;
    uintptr_t off = (uintptr_t)p - pbase;
    return off < hw_bytes && need_bytes <= hw_bytes - off;
}

static inline int fa_safe_mem(const void *p, size_t need_bytes, uintptr_t pbase, size_t hw_bytes) {
    if (!p || need_bytes == 0ULL) return 0;
    uintptr_t off = (uintptr_t)p - pbase;
    if (off >= hw_bytes || need_bytes > hw_bytes - off) return 0;
    uint32_t p0 = (uint32_t)(off >> PAGE_SHIFT);
    uint32_t p1 = (uint32_t)((off + need_bytes - 1ULL) >> PAGE_SHIFT);
    if (p1 >= pool_total_pages) return 0;
    for (uint32_t pg = p0; pg <= p1; pg++) {
        if (((__atomic_load_n(&page_live_bm[pg >> 6], __ATOMIC_ACQUIRE) >> (pg & 63U)) & 1ULL) == 0ULL) {
            return 0;
        }
    }
    return 1;
}

static inline int meta_bucket(size_t bytes) {
    if (bytes <= 64ULL) return 0;
    uint32_t lg = 64U - (uint32_t)__builtin_clzll(bytes - 1ULL);
    return (lg <= 6U) ? 0 : (int)(lg - 6U);
}

static void *meta_alloc(size_t bytes, size_t *actual_bytes) {
    if (bytes > (64ULL << 10)) {
        size_t rsz = (bytes + 4095ULL) & ~4095ULL;
        void *p = mmap(NULL, rsz, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) return NULL;
        if (actual_bytes) *actual_bytes = rsz;
        return p;
    }
    int bk = meta_bucket(bytes);
    size_t bsz = 64ULL << bk;
    if (actual_bytes) *actual_bytes = bsz;

    futex_lock(&meta_lock);
    void *fl = meta_freelists[bk];
    if (fl) {
        meta_freelists[bk] = *(void **)fl;
        futex_unlock(&meta_lock);
        return fl;
    }
    if (meta_pool && meta_bump + bsz <= META_POOL_BYTES) {
        void *p = meta_pool + meta_bump;
        __atomic_store_n(&meta_bump, meta_bump + bsz, __ATOMIC_RELEASE);
        futex_unlock(&meta_lock);
        return p;
    }
    futex_unlock(&meta_lock);

    void *p = mmap(NULL, bsz, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (p == MAP_FAILED) ? NULL : p;
}

static void meta_free(void *p, size_t bytes) {
    if (!p || bytes == 0) return;
    if (bytes > (64ULL << 10)) {
        size_t rsz = (bytes + 4095ULL) & ~4095ULL;
        munmap(p, rsz);
        return;
    }
    int bk = meta_bucket(bytes);
    futex_lock(&meta_lock);
    *(void **)p = meta_freelists[bk];
    meta_freelists[bk] = p;
    futex_unlock(&meta_lock);
}

typedef struct BmRetireHdr {
    struct BmRetireHdr *next;
    size_t              bytes;
    uint64_t            cap;
} BmRetireHdr;

static BmRetireHdr *bm_retired_head;

static inline uint64_t *bm_alloc_words(uint32_t nwords) {
    size_t got = 0;
    size_t need = sizeof(BmRetireHdr) + (size_t)nwords * sizeof(uint64_t);
    BmRetireHdr *hdr = (BmRetireHdr *)meta_alloc(need, &got);
    if (!hdr) return NULL;
    hdr->next = NULL;
    hdr->bytes = got;
    hdr->cap = (got - sizeof(BmRetireHdr)) / sizeof(uint64_t);
    return (uint64_t *)(hdr + 1);
}

static inline void bm_retire(uint64_t *old_bm) {
    if (!old_bm) return;
    BmRetireHdr *hdr = ((BmRetireHdr *)old_bm) - 1;
    BmRetireHdr *cur = __atomic_load_n(&bm_retired_head, __ATOMIC_RELAXED);
    do {
        hdr->next = cur;
    } while (!__atomic_compare_exchange_n(&bm_retired_head, &cur, hdr, 0,
                                          __ATOMIC_RELEASE, __ATOMIC_RELAXED));
}

static void *mmap_2m_aligned(size_t size, int use_thp) {
    const size_t align_2m = 2ULL << 20;
    size_t rsz = (size + align_2m - 1ULL) & ~(align_2m - 1ULL);
    void *raw = mmap(NULL, rsz + align_2m, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (raw == MAP_FAILED) return NULL;
    uintptr_t raw_addr = (uintptr_t)raw;
    uintptr_t aligned  = (raw_addr + align_2m - 1ULL) & ~(align_2m - 1ULL);
    size_t lead_trim   = aligned - raw_addr;
    size_t trail_trim  = align_2m - lead_trim;
    if (lead_trim > 0)  munmap((void *)raw_addr, lead_trim);
    if (trail_trim > 0) munmap((void *)(aligned + rsz), trail_trim);
    if (use_thp) madvise((void *)aligned, rsz, MADV_HUGEPAGE);
    return (void *)aligned;
}

// Forward declarations for cross-module static functions
static size_t  fa_decode_prologue_len(const uint8_t *code, size_t max_len);
static int     install_trampoline_auto(uintptr_t target_addr, size_t func_len,
                                       void *hook_fn, void **out_orig);
static int     install_detour_replace(uintptr_t target_addr, size_t func_len,
                                      void *hook_fn);
static void    fa_factorio_discover(void);
static void    fa_discover_format_stats(char *buf, size_t cap);
static int     fa_calibrate_list_plan(const void *head, const void *sent,
                                      int allow_same_arena_zero_off,
                                      uintptr_t pbase, size_t hw_bytes,
                                      FaListPlan *plan);
static int     fa_calibrate_ptr_array_plan(void *const *ptrs, size_t count,
                                           int allow_same_arena_zero_off,
                                           uintptr_t pbase, size_t hw_bytes,
                                           FaListPlan *plan);
static const void *fa_rb_tree_next(const void *node, const void *hdr,
                                   uintptr_t pbase, size_t hw_bytes, int max_steps);
static int     fa_resolve_live_slot_info(const void *p, uintptr_t pbase, size_t hw_bytes,
                                         uint32_t max_inner_off,
                                         uint16_t *out_aid, uint8_t **out_base,
                                         uint32_t *out_ssz, uint32_t *out_inner);
static void    arena_free_direct(uintptr_t off, uint32_t pidx, uint32_t head, PageMeta *pm);
static int32_t pool_alloc_pages_from(uint32_t min_page, uint32_t npages, int *is_fresh);
static void    pool_free_pages(uint32_t start_page, uint32_t npages);
static inline void arena_heap_push(Arena *a, uint32_t pidx);
static inline void arena_heap_remove(Arena *a, uint32_t pidx);
static void    pgsp_plan_release(uint32_t head);
static void    pgsp_record_cbm_common(void *cbm_ptr);
static void    pgsp_reset_record_state_locked(void);
static void    pgsp_replay_finish(Arena *a, uint16_t aid);
static void    pgsp_write_profile(void);
static void    install_pgsp_hooks(void);
static void    install_cbm_detour(void);
static void    install_tl_detour(void);
static void    install_scout_hook(void);
static void    fa_pin_init(void);
static void    install_pin_hook(void);
static void    fa_pin_atfork_prepare(void);
static void    fa_pin_atfork_parent(void);
static void    fa_pin_atfork_child(void);
static void    fa_pin_format_stats(char *buf, size_t cap);
static void    scout_atfork_child(void);
static void    scout_shutdown(void);
static void    scout_format_stats(char *buf, size_t cap);

#endif // FA_TYPES_H
