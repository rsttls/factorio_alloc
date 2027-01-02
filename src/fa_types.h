#ifndef FA_TYPES_H
#define FA_TYPES_H

#include <cpuid.h>

// ============================================================================
// factorio_alloc — Custom Linux LD_PRELOAD Allocator for Factorio (1.1 & 2.0+)
// - Standalone unified 128 GiB virtual pool (zero external allocator deps):
//     * Auto-claims all free 1 GiB HugeTLB pages at the front via MAP_FIXED
//     * Seamless 2 MiB THP overflow behind 1 GiB huge pages
// - 64 KiB base page quantum + compact 32-byte PageMeta:
//     * 64 KiB -> 2 MiB geometric slabs for small/medium classes (<= 32832 B)
//     * K x 64 KiB colored multi-page spans for large simulation arrays (> 32832 B)
//     * OS mmap fallback if pool is exceeded or alignment > 64 KiB
// - Portable x86_64 machine-code epilogue unwrapper for statically linked C++
//   operator new / operator new[] / nothrow new (works on 1.1 & 2.0+ PIE/stripped)
// - Call-site promotion (up to 16384 arenas) with 256B PC locality bucketing
//   to co-locate sibling constructor allocations (e.g. Left & Right TransportLines)
// - Exact binary min-heap per arena + lowest-bit slab bitmap compaction +
//   next-fit within the current slab (FA_NEXT_FIT) +
//   single-slab recycle hysteresis (prevents 0->1->0 scratch pool_lock thrashing)
// - Lock-free per-arena TLS magazine for worker threads only (eliminates cross-core
//   spinlock bouncing during multi-threaded simulation while keeping the
//   main-thread slab placement order intact)
// - 64B cache-line alignment (>= 240 B) + odd-64B anti-aliasing (>= 512 B) +
//   4 KiB L1d coloring on even-64B / small slabs
// ============================================================================

#define PAGE_SHIFT        16ULL                        // 64 KiB base quantum
#define PAGE_SIZE         (1ULL << PAGE_SHIFT)         // 65,536 B
#define MED_SLAB_PAGES    4U                           // 256 KiB for > 1024 B classes
#define MAX_POOL_GB       128ULL                       // Up to 128 GiB virtual pool (1GiB HugeTLB + 2MiB THP)
#define MAX_PAGES         ((MAX_POOL_GB << 30) >> PAGE_SHIFT) // 2,097,152 pages
#define PAGE_BM_WORDS     (MAX_PAGES / 64)             // 32,768 words (256 KiB)
#define PAGE_BM_L1_WORDS  (PAGE_BM_WORDS / 64)         // 512 words

#define MAX_CLASSES       128
#define SLOT_EXACT        0x80000000U                  // size class entry that keeps its size
#define MAX_LUT_IDX       2053                         // (32832 + 15) >> 4
#define MAX_ARENAS        16384
#define ALIGNED_ARENAS    9                            // 128 B .. 32 KiB power-of-two slots
#define PC_TABLE_SIZE     131072                       // Power of 2 (covers 30K+ sites at <25% load)
#define WRAP_CACHE_SIZE   16384
#define OS_INIT_CAP       16384U
#define OS_TOMBSTONE      ((void *)(uintptr_t)1)

#define KIND_FREE         0
#define KIND_SLAB_HEAD    1
#define KIND_SLAB_TAIL    2
#define KIND_LARGE_HEAD   3
#define KIND_LARGE_TAIL   4
#define KIND_FUSED_HEAD   5
#define KIND_FUSED_TAIL   6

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
    uint8_t   slot_phase;     // 0, 16, 32, or 48 B intra-cache-line phase shift (uses tail pad)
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

// Lock-free per-arena TLS magazine for worker threads only (!tls_is_main):
// eliminates cross-core Arena spinlock bouncing on mid-tick worker scratch allocs
// (<= 8256 B) while keeping the main-thread slab placement order intact.
// Uses an 8-byte initial-exec TLS pointer; table carved lazily.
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
static __thread __attribute__((tls_model("initial-exec"))) int tls_in_init;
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
static int            slice_state[MAX_POOL_GB]; // 0=reserved without access, 2=ready (1GiB/THP), 3=quarantined
static uint8_t        slice_hugetlb[MAX_POOL_GB]; // set before slice_state becomes ready
static int            pool_huge_failed;
static int            huge_lock;
static uint32_t       pool_total_pages;
static uint32_t       pool_high_water;
static uint32_t       pool_live_pages;
static uint32_t       pool_peak_pages;
static int            pool_is_1gb;
static int            pool_lock;
static uintptr_t      exe_load_bias;
static uintptr_t      exe_x_start[4];
static uintptr_t      exe_x_end[4];
static int            exe_x_count;
static uintptr_t      exe_r_start[8];
static uintptr_t      exe_r_end[8];
static int            exe_r_count;
static uint8_t        exe_build_id[20];
static int            exe_build_id_valid;

// Global free 64 KiB page bitmap (bit 1 = free, bit 0 = allocated)
static uint64_t       page_bm_l2[PAGE_BM_WORDS];
static uint64_t       page_bm_l1[PAGE_BM_L1_WORDS];
// Lock-free live 64 KiB page bitmap (bit 1 = allocated and materialized)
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
static uint16_t       first_aligned_arena; // first of ALIGNED_ARENAS consecutive arenas
static uint16_t       next_arena;
static uint8_t        size_lut[MAX_LUT_IDX + 1]; // (size + 15) >> 4 -> class index
static uint8_t        class_8b = 0xFF;

static PcSite        *pc_table;
static int            pc_lock;
static uint32_t       stat_promotion_refusals;

static OsAllocEntry  *os_table;
static uint32_t       os_cap;
static uint32_t       os_count;
static uint32_t       os_used;
static int            os_lock;
static uint32_t       atfork_held;        // number of locks that fork holds
static sigset_t       atfork_signals;     // signal mask of the thread that holds them

// Runtime configuration flags (tuned defaults from Factorio 1.1 & 2.0 PMU/UPS sweeps)
static int            cfg_pool_gb      = 0;  // 0 = auto-claim all free 1 GiB hugepages (up to MAX_POOL_GB)
static int            cfg_lazy         = 1;  // 1 = lazy 1 GiB slice commitment on demand, 0 = upfront
static int            cfg_unwrap       = 1;
static int            cfg_promote      = 32;
static int            cfg_pc_shift     = 8;  // right-shift caller PC (256B bucket) to co-locate sibling allocs
static int            cfg_geom_slab    = 2;
static int            cfg_full_recycle = 1;
static int            cfg_recycle_hyst = 1;  // retain single initial slab of tiny scratch arenas (no pool_lock thrash)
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
static int            cfg_sym          = 1;  // 1=group promoted sites by enclosing ELF function
static int            cfg_huge_text    = 0;  // 0=off, 1=.text only, 2=.text+.rodata+.data.rel.ro
static size_t         huge_text_bytes  = 0;
static int            cfg_cb_opt       = 0;  // 0=off, 1=AMAC prefetcht0, 2=AMAC prefetchnta+t0, 3=batch only
static int            cfg_cb_prefetchw = 1; // mode 2 state hint, subject to CPU and layout checks
static int            cfg_cb_batch     = 64; // 8..128
static int            cfg_cb_d1        = 16;
static int            cfg_cb_d2        = 10;
static int            cfg_cb_d3        = 4;
static int            cb_detour_active = 0;
static int            cfg_cb_ins       = 0;  // 0=off, 1=v1 strict, 2=diag+shadow, 3=ext, 4=ext+bypass
static int            cb_ins_active    = 0;
static int            cfg_cb_skip      = 0;  // 0=off, 1=relaxed 2-seg, 2=diag+shadow, 3=vanilla-exact merge
static int            cb_skip_active   = 0;
static int            cfg_cb_prep      = 0;  // FA_CB_SKIP=3: 1=bitmap instead of sort and merge, 2=shadow
static int            cfg_all_opt      = 0;  // 0=off, 1=enable recommended vanilla-exact opt stack
static int            cfg_relaxed      = 0;  // 0=off, 1=enable verified self-deterministic relaxed opts
static uintptr_t      fa_cbm_ins_ztv_addr = 0;
static size_t         fa_cbm_ins_ztv_size = 0;
static int            cfg_en_opt           = 0;  // 0=off, 1=AVX2 zskip+condstore, 2=+prefetch, 3=branchless+condstore
static int            en_detour_active     = 0;
static int            cfg_en_sparse        = 0;  // 0=off, 1=sparse replay+pf, 2=diag verify (dense), 3=sparse replay no-pf
static int            cfg_en_sparse_thresh = 25; // max % changed 4-wide blocks for sparse replay (1..100)
static int            en_sparse_active     = 0;
static int            cfg_en_window         = 0; // 0=off, 1=2-way LPT, 2=diag, 3=2-way+verify, 4=3-way, 5=4-way
static int            cfg_en_window_min     = 4096;
static int            en_window_active      = 0;
static int            en_window_diag_active = 0;
static int            en_window_par_active  = 0;
static int            cfg_en_lazy           = 0; // 0=off, 1=full lazy, 2=diag+beacon verify, 3=beacon vanilla-exact
static int            cfg_en_lazy_period    = 16;
static int            cfg_en_lazy_min       = 64;
static int            en_lazy_active        = 0;
static int            cfg_surf_part    = 0;  // 0=off, 1=all>=64B, 2=classes>=240B, 3=Surface::load only >=64B
static int            surf_detour_active = 0;
static __thread __attribute__((tls_model("initial-exec"))) uint8_t tls_surface_tag;
static int            cfg_pack_21      = 0;  // 0=off, 1=tight 464/624 slots, 2=256->320 Asteroid/LogisticCell, 3=both
static int            cfg_churn_iso    = 0;  // 0=off, 1=Zone-1 + 4p cap, 2=+no next_fit + aggressive recycle
static uint8_t        arena_is_churn[MAX_ARENAS];
static uint32_t       zone1_start_page = 0;
static uint32_t       stat_churn_arenas = 0;
static int            cfg_repack       = 0;  // 0=off, 1=entity-major POD Inventory repack, 2=field-grouped
static int            repack_active    = 0;
static int            eol_detour_active = 0;
static int            cfg_scout        = 0;  // 0=off, 1=surgical T2, 2=children-only T2, 3=surgical T0, 4=hot-lists T2
static int            cfg_scout_lead_kb = 0;
static int            cfg_scout_cpu    = -1;
static int            scout_active     = 0;
static int            cfg_eol_opt      = 0;
static uint32_t       cfg_eol_mask     = 0;
static int            eol_opt_count    = 0;
static int            cfg_eol_pred     = 0;  // 0=off, 1=live, 2=live with prediction counters
static uint32_t       cfg_eol_pred_mask = 0; // 0=all supported lists
static int            cfg_eol_trace    = 0;  // 0=off, 1=guard8, 2=record-only, 3=guard4, 4=unguard8, 5=cool8
static int            eol_trace_active = 0;
static int            eol_trace_load_hook_ok = 0;
static uint64_t       eol_trace_owner_gen = 1ULL;
static int            eol_trace_in_progress = 0;
static int            cfg_eol_dyn      = 0;  // 0=off, 1=diag, 2=vert, 3=horiz, 4=hybrid, 5=multi-vert
static int            cfg_eol_dyn_period = 128; // ticks between lazy scout rebuilds [4..4096]
static int            cfg_eol_dyn_cpu  = -1; // optional CPU pin override
static int            eol_dyn_active   = 0;

typedef struct {
    uintptr_t vt_tbelt;
    uintptr_t vt_ubelt;
    uintptr_t vt_splitter;
    uintptr_t vt_tline;
    uintptr_t vt_container;
    uintptr_t vt_logi_container;
    uintptr_t vt_asm;
    uintptr_t vt_fur;
    uintptr_t vt_silo;
    uintptr_t belt_fn_addr;
    size_t    belt_fn_len;
    uintptr_t cont_fn_addr;
    size_t    cont_fn_len;
    uintptr_t craft_fn_addr;
    size_t    craft_fn_len;
    uint32_t  belt_left_off;
    uint32_t  belt_right_off;
    uint32_t  belt_tl_off;
    uint32_t  cont_inv_off;
    uint32_t  craft_src_inv_off;
    uint32_t  craft_res_inv_off;
    uint32_t  craft_mod_inv_off;
    uint32_t  craft_trash_inv_off;
    uint8_t   belt_tl_discovered;
    uint8_t   valid;
    uint8_t   fail_step;
} FaDynInfo;

static FaDynInfo fa_dyn;
static int   eol_dyn_init(void);
static void *eol_dyn_pick_fn(int idx);
static int   cfg_eol_win      = 0; // 0=off, 1=K4, 2=K6, 3=state1, 4=2hop, 5=all8+2hop, 6=all8, 7=diag
static int   eol_win_active   = 0;
static int   cfg_ins_motion   = 0; // 0=off, 1=both, 2=shadow, 3=drop, 4=pickup
static int   ins_motion_active = 0;
static int   cfg_ins_lab; // 0=off, 1=live, 2=shadow
static int   ins_lab_active, ins_lab_valid;
static uintptr_t ins_lab_vtable;
static uintptr_t eol_rank_vt_inserter, eol_rank_vt_acoll;
static uintptr_t fa_item_list_obj_addr;
static int fa_ins_lab_verify(void);
static uint32_t fa_eol_inserter_win_lab(void *, void **);
static uint8_t ins_motion_inactive_reason = 0; // 0=ok/unreq, 1=discover, 2=eol_off, 3=win_inelig, 4=bridge, 5=leg

typedef struct {
    uintptr_t upd_addr;
    size_t    upd_len;
    uintptr_t move_addr;
    size_t    move_len;
    uintptr_t tryfind_addr;
    size_t    tryfind_len;
    uintptr_t elec_es_vtable;
    uintptr_t jt_addr;
    uintptr_t move_elec_addr;
    uint32_t  pos_x_off;
    uint32_t  pos_y_off;
    uint32_t  active_bit_off;
    uint32_t  held_cnt_off;
    uint32_t  pickup_off;
    uint32_t  belt_byte_off;
    uint32_t  belt_qword_off;
    uint32_t  flags_off;
    uint32_t  drop_tgt_obj_off;
    uint32_t  drop_off;
    uint32_t  live_sz_off;
    uint32_t  e_move_off;
    uint32_t  e_rot_off;
    uint32_t  ext_spd_off;
    uint32_t  rot_spd_off;
    uint32_t  ori_off;
    uint32_t  height_off;
    uint32_t  dist_off;
    uint32_t  es_off;
    uint32_t  cb_off;
    uint32_t  pickup_vec_off;
    uint32_t  drop_hand_off;
    uint32_t  pickup_hand_off;
    uint32_t  es_type_off;
    uint32_t  es_energy_off;
    uint32_t  cb_disable_off;
    uint16_t  drop_flags_mask;
    uint16_t  cw_flag_bit;
    double    min_energy;
    float     height_scale;
    float     height_bias;
    float     height_max;
    int32_t   pickup_half_box;
    uint8_t   valid_common;
    uint8_t   valid_drop;
    uint8_t   valid_pickup;
    uint8_t   build_id_ok;
    uint8_t   fail_step;
    uint8_t   pickup_fail_step;
} FaInsMotionInfo;

static FaInsMotionInfo fa_ins_motion;
static void fa_ins_motion_format_stats(char *buf, size_t cap);
static void fa_ins_motion_atfork_child(void);
static void *eol_win_pick_ins_motion_fn(void);

static int       cfg_ac_blend; // 0=off, 1=zero extension, 2=prefix, 3=shadow
static int       ac_blend_active;
static uintptr_t ac_blend_target;
static int       cfg_ac_nurbs; // 0=off, 1=live, 2=shadow
static int       ac_nurbs_active;
static uintptr_t ac_nurbs_target;
static int     cfg_ac_relaxed = 0; // 0=off, 1=live exact unchanged-winner, 2=shadow AVX2 verifier, 3=Phase 1 discovery/counter probe, 4=live exact same-ID widening
static int     ac_relaxed_active = 0;
static uint8_t ac_relaxed_inactive_reason = 0; // 0=ok/off, 1=mode unimpl, 2=discover, 3=install, 4=no avx2

typedef struct {
    uintptr_t upd_addr;
    size_t    upd_len;
    uintptr_t mtv_addr;
    size_t    mtv_len;
    uintptr_t harv_addr;
    size_t    harv_len;
    uintptr_t set_tgt_addr;
    size_t    set_tgt_len;
    uintptr_t blend_addr;
    size_t    blend_len;
    uintptr_t start_addr;
    uintptr_t start_resume;
    uint8_t   start_orig[16];
    uint8_t   start_len;
    uintptr_t visit_addr;
    uintptr_t visit_resume;
    uint8_t   visit_orig[16];
    uint8_t   visit_len;
    uintptr_t exit_addr;
    uintptr_t exit_nonzero;
    uintptr_t exit_zero;
    uint8_t   exit_orig[16];
    uint8_t   exit_len;
    uintptr_t loop_inc_addr;
    uintptr_t mtv_ret_early0;
    uintptr_t mtv_ret_earlyN;
    uintptr_t mtv_ret_init;
    uintptr_t mtv_ret_loop;
    uintptr_t mtv_ret_clean0;
    uintptr_t mtv_ret_cleanN;
    uintptr_t harv_ret1;
    uintptr_t harv_ret2;
    uintptr_t set_tgt_ret_sel;
    uintptr_t set_tgt_ret_retgt;
    uintptr_t blend_ret_search;
    uintptr_t blend_ret_pass2;
    uintptr_t blend_ret_focus;
    uintptr_t blend_ret_setup;
    int32_t   slot_col;
    int32_t   slot_head;
    int32_t   slot_min_dist;
    int32_t   slot_best_score;
    int32_t   slot_best_idx;
    int32_t   slot_speed;
    int32_t   slot_best_xy;
    int32_t   slot_lo;
    int32_t   slot_hi;
    uint32_t  arms_beg_off;
    uint32_t  arms_end_off;
    uint32_t  arm_stride;
    uint32_t  prosp_beg_off;
    uint32_t  prosp_end_off;
    uint32_t  prosp_cap_off;
    uint32_t  prosp_slot_stride;
    uint32_t  prosp_target_off;
    uint32_t  prosp_owner_off;
    uint32_t  filters_beg_off;
    uint32_t  filters_end_off;
    uint32_t  cb_off;
    uint32_t  cb_set_filters_off;
    uint32_t  conn1_a;
    uint32_t  conn1_b;
    uint32_t  conn2_a;
    uint32_t  conn2_b;
    uint32_t  center_off;
    uint32_t  plat_chunks_beg_off;
    uint32_t  plat_chunks_end_off;
    uint32_t  plat_speed_off;
    uint32_t  chunk_proto_off;
    uint32_t  chunk_reserved_off;
    uint32_t  chunk_pos_off;
    uint32_t  chunk_spd_off;
    uint32_t  blend_to_beg_off;
    uint32_t  blend_to_end_off;
    uint32_t  blend_from_beg_off;
    uint32_t  blend_from_end_off;
    uint8_t   valid;
    uint8_t   fail_step;
    uint8_t   blend_valid;
    uint8_t   blend_fail_step;
} FaAcRelaxedInfo;

static FaAcRelaxedInfo fa_ac_relaxed;
static void install_ac_relaxed_detour(void);
static void fa_ac_relaxed_format_stats(char *buf, size_t cap);
static void fa_ac_relaxed_atfork_child(void);

typedef struct {
    uint32_t flags_off;
    uint32_t held_cnt_off;
    uint32_t live_sz_off;
    uint32_t pickup_off;
    uint32_t drop_off;
    uint32_t es_off;
    uint32_t cb_off;
    uint8_t  valid;
    uint8_t  fail_step;
} FaInsStateInfo;

static FaInsStateInfo fa_ins_st;
static void *eol_win_pick_fn(int idx);
static void *eol_pred_pick_fn(int idx);
static uint32_t eol_pred_mask(void);
static int eol_pred_active;
static void  eol_win_format_stats(char *buf, size_t cap, int *n);
static int   cfg_eol_sort        = 0;  // 0=off, 1=ins addr, 2=all8 addr, 3=ins tgt+addr, 4=morton, 5=chunk+addr, 6=diag
static int   cfg_eol_sort_period = 64; // ticks between staggered sorts [1..4096]
static int   eol_sort_active     = 0;

typedef struct {
    uint8_t  valid;
    uint8_t  fail_step;
    uint32_t pos_x_off;
    uint32_t pos_y_off;
    uint32_t hook_chunk_off;
    uint32_t unit_num_off;
} FaEolPosInfo;

static FaEolPosInfo fa_eol_pos;
static void eol_sort_maybe(void *sent, int eol_idx, uint32_t node_off);
static void eol_sort_atfork_child(void);
static void eol_sort_format_stats(char *buf, size_t cap, int *n);
static int            cfg_sp_opt       = 0;  // 0=off, 1=SpacePlatform AsteroidChunk 2-wide AVX2 bridge
static int            sp_opt_active    = 0;
static int            cfg_cn_opt       = 0;  // 0=off, 1=CircuitNetwork::nextTick + SignalMapping::operator+= AVX2
static int            cn_opt_active    = 0;
static int            cfg_ln_opt       = 0;  // 0=off, 1=LogisticNetwork::isInNetworkArea AVX2
static int            ln_opt_active    = 0;
static int            cfg_ac_opt       = 0;  // 0=off, 1=AVX2 4-wide, 2=scalar C ref
static int            ac_detour_active = 0;
static int            cfg_coloc_opt    = 0;  // 0=off, 1=all 5, 2=4 excl. Inserter, 3=CraftingMachine+Lab
static int            coloc_detour_active = 0;
static int            cfg_radar_opt    = 0;  // 0=off, 1=in-place BMI2, 2=diag verify, 3=detour C BMI2
static int            radar_opt_active = 0;
static int            cfg_radar_scan   = 0;  // 0=off, 1=ordered axes, 2=shadow diag, 3=ordered+pf, 4=columns, 5=columns+pf
static int            cfg_pollution_prefetch;
static int            cfg_chart_batch; // 0=off, 1=both, 2=shadow, 3=submit, 4=drain, 5=prefetch only
static int            cfg_radar_queue  = 0;  // 0=off, 1=live, 2=shadow against scan 4
static int            radar_scan_active = 0;
static int            cfg_craft_opt    = 0;  // 0=off, 1=live full, 2=diag shadow, 3=live fused, 4=checked 1-entry cache
static int            craft_opt_active = 0;
static int            cfg_phase_opt    = 0;  // 0=off, 1=phase 0B, 2|16=16B, 3|32=32B, 4|48=48B
static int            cfg_phase_eol_pf = 0;  // 0=off, 1=also prefetch e2+0x2a0 in Inserter EOL
static int            cfg_phase_diag   = 0;  // 0=off, 1=sample Inserter EOL layout/distances
static int            phase_opt_active = 0;
static uint8_t        phase_opt_bytes  = 0;
static uint16_t       phase_inserter_arena = 0xFFFFU;

#define FA_TL_REQ_SIZE   312U
#define FA_TL_SLOT_SIZE  320U
#define FA_TL_MAX_SITES  32U
#define FA_TL_HT_SIZE    64U

typedef struct {
    uintptr_t sites[FA_TL_MAX_SITES];
    uint32_t  site_count;
    uint32_t  func_found;
    int       valid;
} FaTlPhaseInfo;

static FaTlPhaseInfo  fa_tl_phase;
static int            cfg_tl_phase     = 0;  // 0=off, 1|48=48B phase, 2=0B control, 16=16B, 32=32B
static int            tl_phase_active  = 0;
static uint8_t        tl_phase_bytes   = 0;
static uint16_t       tl_phase_arena   = 0xFFFFU;
static uint64_t       tl_phase_pc_ht[FA_TL_HT_SIZE];
static uint64_t       tl_phase_stat_allocs = 0;
static uint64_t       tl_phase_stat_mod64[5];
static int            en_prod_active   = 0;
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

#if defined(__x86_64__)
#define FA_NOAVX_ATTR __attribute__((target("no-avx")))
#define FA_ENTRY_ATTR __attribute__((noinline, optimize("no-omit-frame-pointer"), target("no-avx")))
#else
#define FA_NOAVX_ATTR
#define FA_ENTRY_ATTR __attribute__((noinline, optimize("no-omit-frame-pointer")))
#endif

FA_NOAVX_ATTR
static inline uint64_t hash64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return k;
}

static int env_flag(const char *name, int def) {
    const char *v = getenv(name);
    if (!v || !*v) return def;
    return atoi(v);
}

static inline int meta_bucket(size_t bytes) {
    if (bytes <= 64ULL) return 0;
    uint32_t lg = 64U - (uint32_t)__builtin_clzll(bytes - 1ULL);
    return (lg <= 6U) ? 0 : (int)(lg - 6U);
}

// Unmapping the middle of a merged mapping fails at vm.max_map_count, then the
// memory goes back without the address range. free must not change errno.
static void unmap_or_drop(void *p, size_t bytes) {
    int saved_errno = errno;
    if (munmap(p, bytes) != 0) madvise(p, bytes, MADV_DONTNEED);
    errno = saved_errno;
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
        unmap_or_drop(p, (bytes + 4095ULL) & ~4095ULL);
        return;
    }
    int bk = meta_bucket(bytes);
    futex_lock(&meta_lock);
    *(void **)p = meta_freelists[bk];
    meta_freelists[bk] = p;
    futex_unlock(&meta_lock);
}


// CB discovery metadata (used only when the optional CB detour is enabled).
enum {
    CB_CMP_NONE = 0,
    CB_CMP_GT   = 1,
    CB_CMP_LT   = 2,
    CB_CMP_EQ   = 3,
    CB_CMP_GE   = 4,
    CB_CMP_LE   = 5,
    CB_CMP_NE   = 6
};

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
    uintptr_t ins_vtable;
    uintptr_t ins_upd_addr;
    int32_t   ins_delta;
    uint8_t   ins_cmp_op[6];
    int       ins_valid;
} FaCbmInfo;

static FaCbmInfo fa_cbm;

#define FA_CB_SKIP_MAX_INVAL 384
#define FA_CB_SKIP_MAX_DIAG  64

enum {
    CB_KIND_INS   = 0,
    CB_KIND_DEC   = 1,
    CB_KIND_ARI   = 2,
    CB_KIND_ASM   = 3,
    CB_KIND_AGT   = 4,
    CB_KIND_BELT  = 5,
    CB_KIND_FUR   = 6,
    CB_KIND_AC    = 7,
    CB_KIND_LAMP  = 8,
    CB_KIND_DRILL = 9,
    CB_KIND_DISP  = 10,
    CB_KIND_LOGI  = 11,
    CB_KIND_COUNT = 12
};

typedef struct {
    uintptr_t ztv_addr;
    size_t    ztv_size;
    uintptr_t sec_vtable;
    int32_t   delta;
    uint16_t  obj_size;
    uint8_t   valid;
} FaCbSkipClassInfo;

typedef struct {
    uintptr_t fn_addr;
    char      name[40];
} FaCbSkipDiagSym;

typedef struct {
    int       valid;
    int       fail_step;
    uintptr_t prepare_addr;
    size_t    prepare_len;
    uintptr_t inval_addrs[FA_CB_SKIP_MAX_INVAL];
    size_t    inval_lens[FA_CB_SKIP_MAX_INVAL];
    uint32_t  inval_count;
    uint32_t  inval_installed;
    FaCbSkipClassInfo classes[CB_KIND_COUNT];
    uintptr_t elec_es_vtable;
    uintptr_t void_es_vtable;
    uint32_t  es_valid;
    FaCbSkipDiagSym diag_syms[FA_CB_SKIP_MAX_DIAG];
    uint32_t  diag_sym_count;
} FaCbSkipInfo;

static FaCbSkipInfo fa_cb_skip;

static void fa_cb_skip_format_stats(char *buf, size_t cap);
static void install_cb_skip_detours(void);

typedef struct {
    uintptr_t addr;
    size_t    func_len;
    uintptr_t add_fn;
    uintptr_t qual_table_addr;
    uint32_t  flags_off;
    uint8_t   flags_mask;
    uint32_t  cb_off;
    uint32_t  cb_set_filters_off;
    uint32_t  conn1_a;
    uint32_t  conn1_b;
    uint32_t  conn2_a;
    uint32_t  conn2_b;
    uint32_t  filters_beg_off;
    uint32_t  filters_end_off;
    uint32_t  needs_prospect_off;
    uint32_t  plat_map_off;
    uint32_t  map_tick_off;
    uint32_t  next_tick_off;
    uint32_t  prospect_interval;
    uint32_t  chunks_beg_off;
    uint32_t  chunks_end_off;
    uint32_t  ent_proto_off;
    uint32_t  ent_qual_off;
    uint32_t  proto_sub_off;
    uint32_t  proto_radius_off;
    uint32_t  qual_radius_off;
    uint32_t  center_off;
    uint32_t  chunk_pos_off;
    uint32_t  chunk_spd_off;
    uint32_t  plat_speed_off;
    int       valid;
} FaAcInfo;

static FaAcInfo fa_ac;

#define COLOC_NUM_STREAMS 5
#define COLOC_NUM_CHILD   3
#define COLOC_BLOCK_PAGES 4U // 256 KiB fused block

enum {
    COLOC_ASSEMBLER = 0,
    COLOC_FURNACE   = 1,
    COLOC_LAB       = 2,
    COLOC_INSERTER  = 3,
    COLOC_ACOLL     = 4
};

typedef struct {
    uintptr_t start;
    uintptr_t end;
} FaAddrRange;

typedef struct {
    FaAddrRange loader[COLOC_NUM_STREAMS];
    FaAddrRange child[COLOC_NUM_CHILD];
    uint8_t     loader_valid[COLOC_NUM_STREAMS];
    uint8_t     child_valid[COLOC_NUM_CHILD];
    uint8_t     active_mask;
    int         valid;
} FaColocInfo;

static FaColocInfo fa_coloc;

typedef struct {
    uint8_t active;      // 0 outside target InstanceLoader
    uint8_t stream_id;   // 0..COLOC_NUM_STREAMS-1
    uint8_t have_parent; // 0 before parent alloc, 1 after
    uint8_t pad;
} ColocScope;

static __thread __attribute__((tls_model("initial-exec"))) ColocScope tls_coloc;

typedef struct __attribute__((aligned(64))) {
    int       lock;
    uint32_t  cur_head;
    uint32_t  cur_off;
    uint32_t  cur_end;
    uint32_t  last_parent_off;
    uint32_t  live_blocks;
    uint32_t  peak_blocks;
    uint64_t  parents_fused;
    uint64_t  children_fused;
    uint64_t  children_skipped;
} ColocStream;

static ColocStream coloc_streams[COLOC_NUM_STREAMS];

// ElectricSourceGroup discovery metadata (used only when FA_EN_OPT > 0).
typedef struct {
    uintptr_t gd_addr;
    size_t    gd_len;
    uintptr_t ud_addr;
    size_t    ud_len;
    uintptr_t flatmap_sub_fn;
    uint32_t  entity_id_off;
    uint32_t  sources_beg_off;
    uint32_t  sources_end_off;
    uint32_t  limit_off;
    uint32_t  drain_off;
    uint32_t  var_buf_off;
    uint32_t  demand_total_off;
    uint32_t  drain_applied_off;
    uint32_t  src_stride;
    uint32_t  src_buf_off;
    uint32_t  src_bsz_off;
    int       gd_valid;
    int       ud_valid;
    uintptr_t up_addr;
    size_t    up_len;
    uint32_t  out_limit_off;
    uint32_t  prod_total_off;
    uint32_t  stats_prod_off;
    int       up_valid;
    uintptr_t enm_upd_addr;
    size_t    enm_upd_len;
    int       enm_upd_valid;
    uint32_t  mgr_busy_off;
    uint32_t  mgr_nets_off;
    uint32_t  net_subs_off;
    int32_t   sub_node_delta;
    uint32_t  sub_grps_beg_off;
    uint32_t  sub_grps_end_off;
    uint32_t  sub_parent_off;
    uint32_t  node_parent_off;
    uint32_t  grp_subs_beg_off;
    uint32_t  grp_subs_end_off;
    uint32_t  grp_prio_off;
    uint32_t  prio_max;
    uint32_t  prio_gd_mask;
    uint32_t  prio_nocall_mask;
    int       win_valid;
} FaEnInfo;

static FaEnInfo fa_en;

typedef struct {
    uintptr_t addr;
    size_t    len;
} FaEnLazyHookTarget;

typedef struct {
    uint32_t  mgr_tick_off;
    uint32_t  es_grp_off;
    uint32_t  net_input_off;
    uint32_t  net_usage_off;
    uint32_t  in_acc_energy_off;
    uint32_t  in_prim_prod_off;
    uint32_t  in_sec_prod_off;
    uint32_t  in_tert_prod_off;
    uint32_t  in_solar_prod_off;
    uint32_t  in_prim_dem_off;
    uint32_t  in_sec_dem_off;
    uint32_t  us_tert_prod_off;
    uint32_t  us_prim_dem_off;
    uint32_t  us_sec_dem_off;
    uintptr_t entity_proto_vec_addr;
    uintptr_t beacon_vtable;
    FaEnLazyHookTarget enm_load;
    FaEnLazyHookTarget esg_insert;
    FaEnLazyHookTarget esg_remove;
    FaEnLazyHookTarget esg_rem_net;
    FaEnLazyHookTarget esg_dtor;
    FaEnLazyHookTarget es_set_bsz;
    FaEnLazyHookTarget es_set_avail;
    FaEnLazyHookTarget enet_merge;
    FaEnLazyHookTarget esub_add_conn;
    FaEnLazyHookTarget esub_rem_conn;
    FaEnLazyHookTarget map_save;
    int       valid;
    int       beacon_valid;
    int       fail_step;
    uint32_t  hooks_installed;
    uint32_t  hooks_failed;
} FaEnLazyInfo;

static FaEnLazyInfo fa_en_lazy;

static void fa_en_lazy_install_hooks(void);
static void fa_en_lazy_format_stats(char *buf, size_t cap);
static void fa_en_lazy_atfork_child(void);
static void fa_en_lazy_begin_enm(void *mgr);
static void fa_en_lazy_end_enm(void *mgr);
static int  fa_en_lazy_is_handled_for_window(void *g);
static int  fa_en_lazy_gd(void *g, double *out_sum);
static int  fa_en_lazy_ud(void *g, double factor, void *stats);

typedef struct {
    uintptr_t func_addr;
    size_t    func_len;
    uintptr_t entry_addr;
    uintptr_t slow_addr;
    uintptr_t exit_addr;
    int       valid;
} FaSpInfo;

static FaSpInfo fa_sp;

typedef struct {
    uintptr_t nt_addr;
    size_t    nt_len;
    uintptr_t sm_addr;
    size_t    sm_len;
    int       valid;
} FaCnInfo;

static FaCnInfo fa_cn;

typedef struct {
    uintptr_t area_addr;
    size_t    area_len;
    int       valid;
} FaLnInfo;

static FaLnInfo fa_ln;

typedef struct {
    uintptr_t addr;
    size_t    func_len;
    uintptr_t table_addr;
    int       valid;
} FaRadarInfo;

static FaRadarInfo fa_radar;

typedef struct {
    uintptr_t upd_addr;
    size_t    upd_len;
    uintptr_t hook_addr;
    uintptr_t resume_addr;
    uint8_t   hook_orig[16];
    uint8_t   hook_len;
    uintptr_t missing_exit;
    uintptr_t miss_resume;
    uint8_t   miss_orig[16];
    uint8_t   miss_len;
    uintptr_t selected_exit;
    uintptr_t sel_resume;
    uint8_t   sel_orig[16];
    uint8_t   sel_len;
    int32_t   chart_slot;
    int32_t   sel_slot;
    int32_t   miss_slot;
    int32_t   radar_slot;
    int32_t   radius_slot;
    uint32_t  ent_pos_off;
    uint32_t  ent_surf_off;
    uint32_t  surf_idx_off;
    uint32_t  surf_mgs_off;
    uint32_t  mgs_w_off;
    uint32_t  mgs_h_off;
    uint32_t  chart_cols_off;
    uint32_t  chart_xlo_off;
    uint32_t  chart_xhi_off;
    uint32_t  chart_req_beg_off;
    uint32_t  chart_req_end_off;
    uint8_t   valid;
    uint8_t   fail_step;
} FaRadarScanInfo;

static FaRadarScanInfo fa_radar_scan;

typedef struct {
    uintptr_t craft_addr;
    size_t    craft_len;
    uintptr_t speed_addr;
    size_t    speed_len;
    uintptr_t anim_addr;
    size_t    anim_len;
    uintptr_t jt_addr;
    uintptr_t electric_entry;
    uintptr_t ratio_addr;
    uintptr_t speed_call_addr;
    uintptr_t rejoin_after_anim;
    uintptr_t prod_addr;
    uintptr_t rejoin_after_prod;
    uintptr_t k_10000_addr;
    uintptr_t k_1_0_addr;
    uintptr_t k_60_0_addr;
    uintptr_t vptr_asm;
    uintptr_t vptr_fur;
    uintptr_t vptr_silo;
    uint32_t  es_off;
    uint32_t  es_type_off;
    uint32_t  es_owner_off;
    uint32_t  es_emiss_off;
    uint32_t  es_energy_off;
    uint32_t  proto_off;
    uint32_t  qual_off;
    uint32_t  proto_energy_off;
    uint32_t  proto_eq_flag_off;
    uint32_t  proto_eq_arr_off;
    uint32_t  proto_speed_off;
    uint32_t  proto_sq_arr_off;
    uint32_t  eff_cons_off;
    uint32_t  eff_spd_off;
    uint32_t  eff_prod_off;
    uint32_t  cached_prod_off;
    uint32_t  recipe_prod_cap_off;
    uint32_t  recipe_energy_off;
    uint32_t  recipe_id_off;
    uint32_t  chunk_off;
    uint32_t  chunk_surf_off;
    uint32_t  surf_poll_off;
    uint32_t  prog_off;
    uint32_t  vtbl_speed_off;
    uint32_t  vtbl_anim_off;
    int32_t   speed_slot;
    int32_t   prod_slot;
    uint8_t   valid;
    uint8_t   has_zero_emiss;
    uint8_t   fail_step;
} FaCraftInfo;

static FaCraftInfo fa_craft;
static uintptr_t fa_craft_ztv_asm = 0;
static uintptr_t fa_craft_ztv_fur = 0;
static uintptr_t fa_craft_ztv_silo = 0;
static size_t    fa_craft_ztv_asm_size = 0;
static size_t    fa_craft_ztv_fur_size = 0;
static size_t    fa_elec_es_ztv_size = 0;
static uintptr_t fa_recipe_list_obj_addr = 0;
static size_t    fa_recipe_list_obj_size = 0;

static int      cfg_craft_mid = 0; // 0=off, 1=live, 2=shadow, 3=counters, 4=wrapper-only, 5=classify-discard
static uint32_t cfg_craft_mid_mask = 3U; // bit 0=assembler, bit 1=furnace
static uint32_t craft_mid_active_mask = 0U;
static uint8_t  craft_mid_inactive_reason = 0U; // 0=ok/unreq, 1=discover, 2=eol_off, 3=eol_mode_inelig, 4=bridge_fail, 5=mask_empty, 6=craft_opt_conflict

typedef struct {
    uintptr_t upd_addr;
    size_t    upd_len;
    uintptr_t asm_use_addr;
    size_t    asm_use_len;
    uintptr_t fur_use_addr;
    size_t    fur_use_len;
    uintptr_t try_prod_addr;
    size_t    try_prod_len;
    uintptr_t es_extract_addr;
    size_t    es_extract_len;
    uintptr_t chunk_pollute_addr;
    uintptr_t anim_addr;
    uintptr_t speed_addr;
    uintptr_t vptr_asm;
    uintptr_t vptr_fur;
    uintptr_t vptr_silo;
    uintptr_t elec_es_vtable;
    uintptr_t recipe_vec_addr;
    uint32_t  entity_word_off;
    uint32_t  proto_off;
    uint32_t  entity_deleted_off;
    uint8_t   entity_deleted_mask;
    uint32_t  map_off;
    uint32_t  qual_off;
    uint32_t  unit_num_off;
    uint32_t  chunk_off;
    uint32_t  entity_mirror_src_off;
    uint32_t  es_off;
    uint32_t  bonus_off;
    uint32_t  eff_cons_off;
    uint32_t  eff_spd_off;
    uint32_t  eff_prod_off;
    uint32_t  eff_poll_off;
    uint32_t  prog_off;
    uint32_t  drop_target_off;
    uint32_t  cm_flags_off;
    uint32_t  sleep_reason_off;
    uint32_t  recipe_id_off;
    uint32_t  recipe_qual_off;
    uint32_t  products_fin_off;
    uint32_t  cached_prod_off;
    uint32_t  anim_tick_off;
    uint32_t  map_tick_off;
    uint32_t  proto_entity_id_off;
    uint32_t  proto_eq_flag_off;
    uint32_t  proto_energy_off;
    uint32_t  proto_speed_off;
    uint32_t  proto_health_prod_off;
    uint32_t  proto_sq_vec_off;
    uint32_t  proto_eq_vec_off;
    uint32_t  recipe_is_param_off;
    uint32_t  recipe_id_field_off;
    uint32_t  recipe_energy_off;
    uint32_t  recipe_emiss_mul_off;
    uint32_t  recipe_prod_cap_off;
    uint32_t  recipe_fluid_prod_off;
    uint32_t  recipe_item_ing_off;
    uint32_t  es_owner_ptr_off;
    uint32_t  es_type_off;
    uint32_t  es_owner_off;
    uint32_t  es_emiss_off;
    uint32_t  es_energy_off;
    uint32_t  chunk_surf_off;
    uint32_t  chunk_poll_off;
    uint32_t  surf_poll_off;
    double    bonus_eps;
    uint8_t   valid;
    uint8_t   build_id_ok;
    uint8_t   fail_step;
} FaCraftMidInfo;

static FaCraftMidInfo fa_craft_mid;

typedef struct {
    uintptr_t loader_ret_pc;
    uintptr_t create_ret_pc;
    uint32_t  req_size;
    int       valid;
} FaPhaseInfo;

static FaPhaseInfo fa_phase;

static uint64_t phase_stat_loader_allocs;
static uint64_t phase_stat_create_allocs;
static uint64_t phase_stat_alloc_mod64[5];
static uint64_t phase_diag_visits;
static uint64_t phase_diag_in_arena;
static uint64_t phase_diag_mod64[5];
static uint64_t phase_diag_dist_stride;
static uint64_t phase_diag_dist_64k;
static uint64_t phase_diag_dist_2m;
static uint64_t phase_diag_dist_far;
static uint64_t phase_diag_moving_flag;
static uint64_t phase_diag_es_type[6];

// Surface discovery metadata (used only when FA_SURF_PART > 0).
typedef struct {
    uintptr_t load_addr;
    size_t    load_len;
    uintptr_t update_addr;
    size_t    update_len;
    int       load_valid;
    int       update_valid;
} FaSurfInfo;

static FaSurfInfo fa_surf;

#define FA_MAX_EOL_LISTS 96U

typedef struct {
    uintptr_t addr;
    size_t    func_len;
    uint32_t  list_count;
    uint32_t  entry_stride;
    uint32_t  count_off;
    uint64_t  hot_list_mask;
    uint64_t  hot_list_mask_hi;
    int       has_flag;
    int       valid;
} FaEolInfo;

static FaEolInfo fa_eol;

typedef struct {
    uintptr_t resize_addr;
    size_t    resize_len;
    uint32_t  data_off;
    uint32_t  size_off;
    uint32_t  cap_off;
    uint32_t  stack_stride;
    uint32_t  cookie_bytes;
    uint32_t  item_ptr_off;
    uint32_t  owner_ptr_off;
    uintptr_t vtables[16];
    uint32_t  nvtable;
    int       valid;
} FaInvInfo;

static FaInvInfo fa_inv;

typedef struct {
    uint64_t start;
    uint64_t end;
    uint32_t name_off;
} SymEntry;

static SymEntry       *sym_table;
static uint32_t        sym_count;
static const char     *sym_strtab;
static size_t          sym_strtab_size;

// Maps a function and size class to the arena shared by its promoted sites.
// Entries are accessed under pc_lock.
#define FUNC_ARENA_SIZE 32768U
typedef struct {
    uint64_t key;
    uint16_t arena_id;
} FuncArenaEntry;

static FuncArenaEntry *func_arena_table;

static inline void fa_write_stderr(const void *buf, size_t len) {
    ssize_t r = write(2, buf, len);
    (void)r;
}

static inline void fa_write_stderr_sn(const char *buf, size_t cap, int n) {
    if (n <= 0 || cap == 0) return;
    size_t len = ((size_t)n >= cap) ? (cap - 1U) : (size_t)n;
    fa_write_stderr(buf, len);
}

static int fa_has_prefetchw(void) {
    unsigned a, b, c, d;
    return __get_cpuid(0x80000001U, &a, &b, &c, &d) && (c & bit_PRFCHW);
}

static int fa_has_avx2(void) {
    unsigned a, b, c, d;
    if (__get_cpuid_max(0, NULL) < 7U) return 0;
    __cpuid_count(7, 0, a, b, c, d);
    return (b & bit_AVX2) != 0;
}

static int fa_has_bmi2(void) {
    unsigned a, b, c, d;
    if (__get_cpuid_max(0, NULL) < 7U) return 0;
    __cpuid_count(7, 0, a, b, c, d);
    return (b & bit_BMI2) != 0;
}

static int fa_is_amd_cpu(void) {
    unsigned a, b, c, d;
    if (!__get_cpuid(0, &a, &b, &c, &d)) return 0;
    // "AuthenticAMD": ebx="Auth" (0x68747541), edx="enti" (0x69746e65), ecx="cAMD" (0x444d4163)
    return b == 0x68747541U && d == 0x69746e65U && c == 0x444d4163U;
}

static inline void fa_prefetch_write(const void *p) {
    // The portable build can lower __builtin_prefetch(p, 1, 3) to a read.
    // Only the CPUID-gated paths may issue this instruction.
    __asm__ volatile ("prefetchw %0" : : "m"(*(const char *)p));
}

static void *mmap_aligned(size_t size, size_t align, int prot, int use_thp) {
    size_t rsz = (size + align - 1ULL) & ~(align - 1ULL);
    void *raw = mmap(NULL, rsz + align, prot,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (raw == MAP_FAILED) return NULL;
    uintptr_t raw_addr = (uintptr_t)raw;
    uintptr_t aligned  = (raw_addr + align - 1ULL) & ~(align - 1ULL);
    size_t lead_trim   = aligned - raw_addr;
    size_t trail_trim  = align - lead_trim;
    if (lead_trim > 0)  munmap((void *)raw_addr, lead_trim);
    if (trail_trim > 0) munmap((void *)(aligned + rsz), trail_trim);
    if (use_thp) madvise((void *)aligned, rsz, MADV_HUGEPAGE);
    return (void *)aligned;
}

static void *mmap_2m_aligned(size_t size, int use_thp) {
    return mmap_aligned(size, 2ULL << 20, PROT_READ | PROT_WRITE, use_thp);
}

static void arena_free_direct(uintptr_t off, uint32_t pidx, uint32_t head, PageMeta *pm);
static inline void *arena_alloc(uint16_t aid, size_t req_size, int zero);
static inline int pick_base_class(size_t size);
static inline void dispatch_free(void *p);
static int32_t cb_decode_thunk(const uint8_t *fn, uintptr_t *out_target);
static void fa_cb_ins_format_stats(char *buf, size_t cap);
static void fa_en_window_format_stats(char *buf, size_t cap);
static void fa_en_window_shutdown(void);
static void fa_en_window_atfork_child(void);
static int eol_trace_init(void);
static void *eol_trace_pick_fn(int diag);
static void fa_eol_trace_format_stats(char *buf, size_t cap);
static void install_craft_detour(void);
static void fa_craft_format_stats(char *buf, size_t cap);
static void fa_craft_atfork_child(void);
static void fa_craft_mid_format_stats(char *buf, size_t cap);
static void fa_craft_mid_atfork_child(void);
static void install_radar_scan_detour(void);
static void fa_radar_scan_format_stats(char *buf, size_t cap);

// Inserter belt lookups (FA_TL_SEEK)
static int       cfg_tl_seek; // 0=off, 1=live, 2=shadow
static int       tl_seek_active;
static uintptr_t tl_seek_target;

// Transport-line group scheduling (FA_TL_SCHEDULE)
static int      cfg_tl_schedule = 0;       // 0=off, 1=live, 2=shadow/audit/replay, 3=census, 4=two-bank identity
static uint32_t cfg_tl_sched_win = 256U;   // FA_TL_SCHED_WIN, clamped [1, 256]
static uint32_t cfg_tl_sched_thresh = 64U; // FA_TL_SCHED_THRESH, clamped [1, 65536]
static int      tl_schedule_active = 0;
static uint8_t  tl_schedule_inactive_reason = 0U; // 0=ok/unreq, 1=invalid_mode, 2=discover_fail, 3=install_fail

static uintptr_t fa_tl_mgr_ztv_addr = 0;
static size_t    fa_tl_mgr_ztv_size = 0;
static uintptr_t fa_tl_ctx_ztv_addr = 0;
static size_t    fa_tl_ctx_ztv_size = 0;

typedef struct {
    uintptr_t prep_addr;
    size_t    prep_len;
    uintptr_t upd_addr;
    size_t    upd_len;
    uintptr_t fin_addr;
    size_t    fin_len;
    uintptr_t out_fin_addr;
    size_t    out_fin_len;
    uintptr_t dispatch_addr;
    size_t    dispatch_len;
    uintptr_t vec_resize_addr;
    size_t    vec_resize_len;
    uintptr_t mt_runner_addr;
    size_t    mt_runner_len;
    uintptr_t mt_runner_prep_ret;
    uintptr_t mt_task_addr;
    size_t    mt_task_len;
    uintptr_t st_runner_addr;
    size_t    st_runner_len;
    uintptr_t vptr_mgr;
    uintptr_t vptr_ctx;
    uint8_t   prep_steal;
    uint8_t   upd_steal;
    uint8_t   fin_steal;
    uintptr_t select_addr;
    uintptr_t select_resume;
    uint8_t   select_len;
    uint8_t   select_orig[24];
    uintptr_t post_addr;
    uintptr_t post_resume;
    uint8_t   post_len;
    uint8_t   post_orig[16];
    uint32_t  mgr_map_off;
    uint32_t  mgr_all_cnt_off;
    uint32_t  mgr_act_beg_off;
    uint32_t  mgr_act_end_off;
    uint32_t  mgr_act_cap_off;
    uint32_t  mgr_common_ctx_off;
    uint32_t  mgr_req_cnt_off;
    uint32_t  mgr_remerge_off;
    uint32_t  mgr_upd_in_prog_off;
    uint32_t  mgr_out_beg_off;
    uint32_t  mgr_out_end_off;
    uint32_t  mgr_out_cap_off;
    uint32_t  mgr_claim_off;
    uint32_t  map_tick_off;
    uint32_t  grp_ctx_off;
    uint32_t  grp_mgr_off;
    uint32_t  grp_all_cnt_off;
    uint32_t  grp_all_sent_off;
    uint32_t  grp_order_off;
    uint32_t  grp_dirty_off;
    uint32_t  grp_act_cnt_off;
    uint32_t  grp_act_sent_off;
    uint32_t  grp_cursor_off;
    uint32_t  line_all_hook_off;
    uint32_t  line_act_hook_off;
    uint32_t  line_grp_off;
    uint32_t  line_out_conn_off;
    uint32_t  line_in_conn_off;
    uint32_t  line_out_split_off;
    uint32_t  line_in_split_off;
    uint32_t  line_side_beg_off;
    uint32_t  line_side_end_off;
    uint32_t  out_stride;
    uint32_t  out_act_beg_off;
    uint32_t  out_act_end_off;
    uint32_t  out_fin_cnt_off;
    uint32_t  out_pair_beg_off;
    uint32_t  out_pair_end_off;
    uint32_t  action_stride;
    uint32_t  pair_stride;
    int32_t   slot_ctx_vptr;
    int32_t   slot_out_ptr;
    int32_t   slot_mgr_ptr;
    uint8_t   valid;
    uint8_t   build_id_ok;
    uint8_t   fail_step;
} FaTlScheduleInfo;

static FaTlScheduleInfo fa_tl_sched;

static void fa_tl_schedule_atfork_child(void);
static void install_tl_schedule_detour(void);
static void fa_tl_schedule_format_stats(char *buf, size_t cap);

// Agricultural tower idle searches (FA_AGT_IDLE)
static int      cfg_agt_idle = 0;               // 0=off, 1=live, 2=shadow, 3=census, 4=identity
static int      agt_idle_active = 0;
static uint8_t  agt_idle_inactive_reason = 0U;  // 0=ok/unreq, 1=invalid_mode, 2=discover_fail, 3=install_fail

static uintptr_t fa_agt_ztv_plant_addr = 0;
static size_t    fa_agt_ztv_plant_size = 0;
static uintptr_t fa_agt_ztv_tree_addr = 0;
static size_t    fa_agt_ztv_tree_size = 0;
static uintptr_t fa_agt_ent_proto_list_addr = 0;
static size_t    fa_agt_ent_proto_list_size = 0;
static uintptr_t fa_agt_cmask_list_addr = 0;
static size_t    fa_agt_cmask_list_size = 0;

typedef struct {
    uintptr_t upd_addr;
    size_t    upd_len;
    uint8_t   upd_steal;
    uintptr_t upd_phase_call_addr;
    uintptr_t upd_done_call_addr;
    uintptr_t try_addr;
    size_t    try_len;
    uintptr_t pre_addr;
    uintptr_t loop_head_addr;
    uintptr_t cand_call_addr;
    uintptr_t exhaust_addr;
    uintptr_t task_dtor_call_addr;
    uintptr_t task_dtor_addr;
    uint8_t   pre_orig[16];
    uint8_t   pre_len;
    uintptr_t can_addr;
    size_t    can_len;
    uintptr_t first_coll_call_addr;
    uintptr_t surf_coll_addr;
    size_t    surf_coll_len;
    uintptr_t tile_coll_addr;
    size_t    tile_coll_len;
    uintptr_t ent_collide_addr;
    size_t    ent_collide_len;
    uintptr_t as_ghost_addr;
    size_t    as_ghost_len;
    uintptr_t get_aabb_addr;
    size_t    get_aabb_len;
    uintptr_t vptr_plant;
    uintptr_t vptr_tree;
    uintptr_t ent_proto_vec;
    uintptr_t cmask_vec;
    uint8_t   valid;
    uint8_t   build_id_ok;
    uint8_t   fail_step;
} FaAgtIdleInfo;

static FaAgtIdleInfo fa_agt_idle;

static void fa_agt_idle_atfork_child(void);
static void install_agt_idle_detour(void);
static void fa_agt_idle_format_stats(char *buf, size_t cap);

// SpacePlatform tail phase scheduler (FA_SURFACE_PHASE — Stage A, FA_SURFACE_AC — Stage B)
static int      cfg_surface_phase = 0;               // 0=off, 1=defer+split, 2=defer+unsplit, 3=inline+split
static int      cfg_surface_ac = 0;                  // 0=off, 1=parallel per-platform AC Phase 1
static int      cfg_surface_threads = 0;             // 0=auto, 1..8=total threads incl. main
static int      cfg_surface_ac_min_ents = 32;        // deterministic min total collectors for parallel dispatch
static int      surface_phase_active = 0;
static int      surface_ac_active = 0;
static uint8_t  surface_phase_inactive_reason = 0U;  // 0=ok/unreq, 1=invalid_mode, 2=discover_fail, 3=install_fail

typedef struct {
    uintptr_t map_upd_addr;
    size_t    map_upd_len;
    uintptr_t map_loop_addr;
    uintptr_t map_loop_exit_addr;
    uint32_t  map_surfaces_beg_off;
    uint32_t  map_surfaces_end_off;
    uintptr_t surf_upd_addr;
    uint8_t   map_loop_orig[16];
    uint8_t   map_loop_len;

    uintptr_t eol_slot63_addr;
    uintptr_t eol_slot64_addr;
    uintptr_t eol_slot66_addr;
    uint32_t  eol_slot63_off;
    uint32_t  eol_slot64_off;
    uint32_t  eol_slot65_off;
    uint32_t  eol_node_off;
    uintptr_t cb_emplace_back_addr;
    uint8_t   eol_slot63_orig[16];
    uint8_t   eol_slot63_len;

    uintptr_t ac_upd_addr;
    size_t    ac_upd_len;
    uintptr_t ac_p2_addr;
    uintptr_t ac_p2_next_addr;
    uintptr_t ac_epilogue_addr;
    uint32_t  ac_frame_size;
    uint8_t   ac_prologue_bytes[20];
    uint8_t   ac_p2_orig[8];
    uint8_t   ac_p2_len;

    uintptr_t asteroid_upd_addr;
    uintptr_t thruster_upd_addr;
    uint32_t  surf_plat_off;
    uint32_t  surf_poll_off;
    uintptr_t vptr_elec_es;
    uintptr_t vptr_void_es;

    uint8_t   valid;
    uint8_t   build_id_ok;
    uint8_t   fail_step;
} FaSurfacePhaseInfo;

static FaSurfacePhaseInfo fa_surface_phase;

static void fa_surface_phase_atfork_child(void);
static void fa_surface_phase_shutdown(void);
static void install_surface_phase_detour(void);
static void fa_surface_phase_format_stats(char *buf, size_t cap);

#endif
