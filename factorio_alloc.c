#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <elf.h>
#include <pthread.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <linux/futex.h>
#include <linux/mman.h>

#ifndef NT_GNU_BUILD_ID
#define NT_GNU_BUILD_ID 3
#endif

#ifndef MAP_HUGE_SHIFT
#define MAP_HUGE_SHIFT 26
#endif
#ifndef MAP_HUGE_1GB
#define MAP_HUGE_1GB (30 << MAP_HUGE_SHIFT)
#endif
#ifndef MADV_COLLAPSE
#define MADV_COLLAPSE 25
#endif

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
// - Call-site promotion (up to 8192 arenas) with 256B PC locality bucketing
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

// ============================================================================
// ELF .symtab Symbol Resolver, Semantic Categorizer & Caller Monitor (Cold)
// ============================================================================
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

// ============================================================================
// PGSP: Profile-Guided Deterministic Slot Placement (Record & Replay)
// ============================================================================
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
    uint32_t        tail_slack;
} PgspReplay;

static char            cfg_pgsp_record_buf[4096];
static char            cfg_pgsp_replay_buf[4096];
static const char     *cfg_pgsp_record    = NULL;
static const char     *cfg_pgsp_replay    = NULL;
static int             cfg_pgsp_start     = 50;
static int             cfg_pgsp_end       = 1050;
static int             cfg_pgsp_stride    = 10;
static int             cfg_pgsp_children  = 1;
static int             cfg_pgsp_cold_tier = 0;
static int             cfg_eol_opt        = 0;
static int             cfg_eol_mask       = 0;  // 0 = curated default bitmask; else explicit bitmask (bits 0..5)
static int             eol_detour_count   = 0;
static int             cfg_tl_opt         = 0;  // 0 = off, 1 = TransportLineManager::update 3-stage prefetch bridge
static int             tl_detour_active   = 0;
static uint32_t        pgsp_cold_start_page = 0;
static int             pgsp_rec_active    = 0;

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
static uint32_t       *pgsp_rank_map[MAX_ARENAS];
static uint16_t       *pgsp_hit_cnt[MAX_ARENAS];
static uint16_t       *pgsp_last_sample[MAX_ARENAS];
static uint16_t        pgsp_max_hits[MAX_ARENAS];
static uint32_t        pgsp_rank_next[MAX_ARENAS];
static int             pgsp_rec_lock;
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

static OsAllocEntry  *os_table;
static uint32_t       os_cap;
static uint32_t       os_count;
static uint32_t       os_used;
static int            os_lock;
static uint16_t       atfork_arena_count;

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
static int            cfg_sym          = 1;  // resolve ELF .symtab enclosing function per caller
static int            cfg_sym_cat      = 0;  // semantic cross-function Factorio categorization (0 = sym_fn)
static int            cfg_tier         = 0;  // 0=off, 1=load-tmp only, 2=+passive/cold, 3=+ForceData chart
static int            cfg_huge_text    = 0;  // 0=off, 1=.text only, 2=.text+.rodata+.data.rel.ro
static size_t         huge_text_bytes  = 0;
static int            cfg_cb_opt       = 0;  // 0=off, 1=AMAC prefetcht0, 2=AMAC prefetchnta+t0, 3=batch only
static int            cfg_cb_batch     = 64; // 8..128
static int            cfg_cb_d1        = 16;
static int            cfg_cb_d2        = 10;
static int            cfg_cb_d3        = 4;
static int            cb_detour_active = 0;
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

static inline void fa_write_stderr(const void *buf, size_t len) {
    ssize_t r = write(2, buf, len);
    (void)r;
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

// ============================================================================
// Portable Machine-Code Epilogue Unwrapper for Statically-Linked operator new
// ============================================================================
// Inspects the literal return-site instruction stream at `pc` to check if `pc`
// is an allocator wrapper (such as libstdc++'s `operator new(size_t)`,
// `operator new[](size_t)`, or `operator new(size_t, nothrow_t)`).
// Only unwraps when the epilogue up to `ret` (`0xc3`) consists exclusively of
// constant stack pops / `add $imm8, %rsp`, guaranteeing 100% exact stack delta.
static inline int pc_is_readable_window(uintptr_t pc) {
    if (pc < 0x400000ULL) return 0;
    for (int i = 0; i < exe_x_count; i++) {
        if (pc >= exe_x_start[i] + 6ULL && pc + 68ULL <= exe_x_end[i]) {
            return 1;
        }
    }
    uintptr_t off = pc & 4095ULL;
    return (off >= 6ULL && off <= (4096ULL - 68ULL));
}

static int32_t decode_wrapper_delta(uintptr_t pc) {
    if (!pc_is_readable_window(pc)) return 0;
    const uint8_t *ins = (const uint8_t *)pc;

    // Must immediately follow a relative `call rel32` (0xe8) or indirect `call *mem` (0xff 0x15)
    int after_call = (ins[-5] == 0xe8) || (ins[-6] == 0xff && ins[-5] == 0x15);
    if (!after_call) return 0;

    const uint8_t *ep = NULL;
    // Pattern A: `test %rax, %rax` (48 85 c0) followed by conditional branch
    if (ins[0] == 0x48 && ins[1] == 0x85 && ins[2] == 0xc0) {
        if (ins[3] == 0x74) {
            // `je rel8` (branch on NULL to cold OOM handler; fallthrough is epilogue)
            ep = ins + 5;
        } else if (ins[3] == 0x0f && ins[4] == 0x84) {
            // `je rel32`
            ep = ins + 9;
        } else if (ins[3] == 0x75) {
            // `jne rel8` (branch on non-NULL directly to epilogue)
            int8_t disp = (int8_t)ins[4];
            if (disp >= 0 && disp <= 32) ep = ins + 5 + disp;
        }
    } else if (ins[0] == 0x48 && ins[1] == 0x83 && ins[2] == 0xc4) {
        // Pattern B: direct wrapper epilogue (`add $imm8, %rsp; ...; ret`), e.g. nothrow new
        ep = ins;
    } else if ((ins[0] >= 0x58 && ins[0] <= 0x5f) ||
               (ins[0] == 0x41 && ins[1] >= 0x58 && ins[1] <= 0x5f)) {
        // Pattern C: direct pop epilogue (`pop r64; ...; ret`)
        ep = ins;
    }

    if (!ep) return 0;

    int32_t qwords = 1; // return address slot itself
    for (int steps = 0; steps < 7; steps++) {
        if (ep[0] == 0xc3) {
            // Valid x86_64 SysV ABI call frame before `call` must be 16B-aligned,
            // so total qwords (1 ret addr + odd frame qwords) is always even >= 2.
            return (qwords >= 2 && (qwords & 1) == 0 && qwords <= 10) ? qwords : 0;
        }
        if (ep[0] == 0x48 && ep[1] == 0x83 && ep[2] == 0xc4) {
            uint8_t imm = ep[3];
            if (imm == 0 || (imm & 7) != 0 || imm > 64) return 0;
            qwords += (int32_t)(imm >> 3);
            ep += 4;
        } else if (ep[0] >= 0x58 && ep[0] <= 0x5f && ep[0] != 0x5c) {
            // `pop %rax..%rdi` (excluding %rsp)
            qwords += 1;
            ep += 1;
        } else if (ep[0] == 0x41 && ep[1] >= 0x58 && ep[1] <= 0x5f) {
            // `pop %r8..%r15`
            qwords += 1;
            ep += 2;
        } else {
            return 0;
        }
    }
    return 0;
}

FA_NOAVX_ATTR
static inline int32_t lookup_wrapper_delta(uintptr_t pc) {
    if (pc < 0x400000ULL) return 0;
    const uint8_t *ins = (const uint8_t *)pc;
    uint8_t b0 = ins[0];
    if (b0 != 0x48 && (b0 < 0x58 || b0 > 0x5f) && b0 != 0x41) return 0;
    if ((pc & 4095ULL) <= 4093ULL) {
        if (b0 == 0x48) {
            if (!((ins[1] == 0x85 && ins[2] == 0xc0) ||
                  (ins[1] == 0x83 && ins[2] == 0xc4))) {
                return 0;
            }
        } else if (b0 == 0x41) {
            if (ins[1] < 0x58 || ins[1] > 0x5f) return 0;
        }
    }

    uint64_t pc48 = (uint64_t)pc & 0x0000FFFFFFFFFFFFULL;
    uint64_t h    = hash64(pc48);
    uint32_t base = (uint32_t)(h & (WRAP_CACHE_SIZE - 4U));
    for (uint32_t w = 0; w < 4U; w++) {
        uint64_t entry = __atomic_load_n(&wrap_cache[base + w], __ATOMIC_RELAXED);
        if (__builtin_expect((entry & 0x0000FFFFFFFFFFFFULL) == pc48 && entry != 0, 1)) {
            return (int32_t)((entry >> 48) & 0x7FFFU);
        }
        if (entry == 0) break;
    }

    if (__builtin_expect(cfg_stats, 0)) {
        __atomic_fetch_add(&stat_wrap_misses, 1U, __ATOMIC_RELAXED);
    }
    int32_t d = decode_wrapper_delta(pc);
    // Bit 63 marks valid entry even when delta == 0
    uint64_t packed = (1ULL << 63) | ((uint64_t)(uint32_t)d << 48) | pc48;

    uint32_t victim = base + (uint32_t)((h >> 16) & 3U);
    int placed = 0;
    for (uint32_t w = 0; w < 4U; w++) {
        uint64_t entry = __atomic_load_n(&wrap_cache[base + w], __ATOMIC_RELAXED);
        if (entry == 0 || (entry & 0x0000FFFFFFFFFFFFULL) == pc48) {
            victim = base + w;
            placed = 1;
            break;
        }
    }
    if (!placed) {
        uint32_t rot = (uint32_t)((h >> 16) & 3U);
        for (uint32_t w = 0; w < 4U; w++) {
            uint32_t slot = base + ((rot + w) & 3U);
            uint64_t entry = __atomic_load_n(&wrap_cache[slot], __ATOMIC_RELAXED);
            if (((entry >> 48) & 0x7FFFU) == 0) {
                victim = slot;
                break;
            }
        }
    }
    __atomic_store_n(&wrap_cache[victim], packed, __ATOMIC_RELAXED);
    return d;
}

FA_NOAVX_ATTR
static inline uintptr_t resolve_caller(uintptr_t *fp) {
    uintptr_t pc = fp[1];
    if (!cfg_unwrap) return pc;
    int32_t d1 = lookup_wrapper_delta(pc);
    if (d1 > 0) {
        int32_t off = 1 + d1;
        pc = fp[off];
        // Unwrap 2nd thin wrapper if chained (e.g. nothrow operator new -> operator new)
        int32_t d2 = lookup_wrapper_delta(pc);
        if (d2 > 0) {
            pc = fp[off + d2];
        }
    }
    return pc;
}

// ============================================================================
// Global 64 KiB Free-Page Bitmap (Lowest Physical Address First)
// ============================================================================
static inline void page_bm_set_free(uint32_t p) {
    uint32_t w = p >> 6;
    uint32_t b = p & 63;
    page_bm_l2[w] |= (1ULL << b);
    page_bm_l1[w >> 6] |= (1ULL << (w & 63));
}

static inline void page_bm_clear_free(uint32_t p) {
    uint32_t w = p >> 6;
    uint32_t b = p & 63;
    uint64_t nw = (page_bm_l2[w] &= ~(1ULL << b));
    if (nw == 0) {
        page_bm_l1[w >> 6] &= ~(1ULL << (w & 63));
    }
}

static void page_bm_set_range(uint32_t p, uint32_t npages) {
    uint32_t end = p + npages;
    while (p < end) {
        uint32_t w = p >> 6;
        uint32_t b = p & 63U;
        uint32_t take = 64U - b;
        if (take > end - p) take = end - p;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        page_bm_l2[w] |= mask;
        page_bm_l1[w >> 6] |= (1ULL << (w & 63U));
        p += take;
    }
}

static void page_bm_clear_range(uint32_t p, uint32_t npages) {
    uint32_t end = p + npages;
    while (p < end) {
        uint32_t w = p >> 6;
        uint32_t b = p & 63U;
        uint32_t take = 64U - b;
        if (take > end - p) take = end - p;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        uint64_t nw = (page_bm_l2[w] &= ~mask);
        if (nw == 0) {
            page_bm_l1[w >> 6] &= ~(1ULL << (w & 63U));
        }
        p += take;
    }
}

// Materialize 1 GiB HugeTLB slices [s0 .. s1] outside pool_lock so other threads
// never stall on pool_lock while the kernel zeroes a 1 GiB page.
static int materialize_1g_slices(uint32_t s0, uint32_t s1) {
    int need_work = 0;
    for (uint32_t s = s0; s <= s1; s++) {
        int st = __atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE);
        if (st == 3) return -1;
        if (st != 2) need_work = 1;
    }
    if (!need_work) return 0;

    const size_t slice_1g = 1ULL << 30;
    int ok = 0;
    futex_lock(&huge_lock);
    for (uint32_t s = s0; s <= s1; s++) {
        int st = __atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE);
        if (st == 2) continue;
        if (st == 3) {
            ok = -1;
            break;
        }
        if (__atomic_load_n(&pool_huge_failed, __ATOMIC_RELAXED) ||
            ((size_t)s << 30) >= pool_huge_budget) {
            __atomic_store_n(&slice_state[s], 2, __ATOMIC_RELEASE);
            continue;
        }
        uint8_t *cur = pool_base + ((size_t)s << 30);
        void *hp = TEST_FAIL_HUGE ? MAP_FAILED :
                   mmap(cur, slice_1g, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | MAP_HUGE_1GB | MAP_POPULATE | MAP_FIXED,
                        -1, 0);
        if (hp == MAP_FAILED) {
            __atomic_store_n(&pool_huge_failed, 1, __ATOMIC_RELAXED);
            void *rp = TEST_FAIL_RESTORE ? MAP_FAILED :
                       mmap(cur, slice_1g, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
            if (rp != MAP_FAILED) {
                madvise(cur, slice_1g, MADV_HUGEPAGE);
                __atomic_store_n(&slice_state[s], 2, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&slice_state[s], 3, __ATOMIC_RELEASE);
                ok = -1;
                break;
            }
        } else {
            __atomic_store_n(&pool_is_1gb, 1, __ATOMIC_RELAXED);
            __atomic_fetch_add(&pool_huge_bytes, slice_1g, __ATOMIC_RELAXED);
            __atomic_store_n(&slice_state[s], 2, __ATOMIC_RELEASE);
        }
    }
    futex_unlock(&huge_lock);
    return ok;
}

// Allocate `npages` contiguous 64 KiB pages at the lowest available physical offset >= min_page
static int32_t pool_alloc_pages_from(uint32_t min_page, uint32_t npages, int *is_fresh) {
    if (npages == 0 || npages > pool_total_pages) return -1;
    uint32_t limit = pool_total_pages;
    if (min_page > limit - npages) min_page = 0;
    uint32_t alloc_p = 0;
    int fresh = 0;

    futex_lock(&pool_lock);

    for (int attempt = 0; attempt < 2; attempt++) {
        uint32_t start_p = (attempt == 0) ? min_page : 0U;
        if (attempt == 1 && min_page == 0) break;

        if (npages == 1 && (start_p & 4095U) == 0U) {
            uint32_t g0 = start_p >> 12;
            uint32_t l1_cnt = (limit + 4095U) >> 12;
            for (uint32_t g = g0; g < l1_cnt; g++) {
                uint64_t l1 = page_bm_l1[g];
                if (!l1) continue;
                uint32_t w = (g << 6) + (uint32_t)__builtin_ctzll(l1);
                uint32_t b = (uint32_t)__builtin_ctzll(page_bm_l2[w]);
                uint32_t p = (w << 6) + b;
                if (p >= limit) break;
                page_bm_clear_free(p);
                uint32_t eff_cold = cold_start_page ? cold_start_page : pgsp_cold_start_page;
                if (eff_cold == 0 || p + 1U <= eff_cold) {
                    uint32_t prev_hw = pool_hot_hw;
                    if (p + 1U > pool_hot_hw) pool_hot_hw = p + 1U;
                    if (p + 1U > pool_high_water) pool_high_water = p + 1U;
                    fresh = (p >= prev_hw);
                } else {
                    uint32_t prev_hw = (pool_high_water > eff_cold) ? pool_high_water : eff_cold;
                    if (p + 1U > pool_high_water) pool_high_water = p + 1U;
                    fresh = (p >= prev_hw);
                }
                pool_live_pages += 1U;
                if (pool_live_pages > pool_peak_pages) pool_peak_pages = pool_live_pages;
                alloc_p = p;
                futex_unlock(&pool_lock);
                goto got_pages;
            }
            continue;
        }

        // Multi-page (or unaligned-start) contiguous scan using L1 summary words and word-at-a-time run checks
        uint32_t p = start_p;
        while (p <= limit - npages) {
            uint32_t g = p >> 12;
            if (page_bm_l1[g] == 0) {
                p = (g + 1U) << 12;
                continue;
            }
            uint32_t w = p >> 6;
            uint64_t word = page_bm_l2[w] >> (p & 63U);
            if (word == 0) {
                p = (w + 1U) << 6;
                continue;
            }
            p += (uint32_t)__builtin_ctzll(word);
            if (p > limit - npages) break;

            uint32_t rem = npages;
            uint32_t cur = p;
            int ok = 1;
            while (rem > 0) {
                uint32_t cw = cur >> 6;
                uint32_t cb = cur & 63U;
                uint32_t need = 64U - cb;
                if (need > rem) need = rem;
                uint64_t shifted = page_bm_l2[cw] >> cb;
                uint64_t mask = (need == 64U) ? ~0ULL : ((1ULL << need) - 1ULL);
                if ((shifted & mask) != mask) {
                    uint32_t fail_off = (uint32_t)__builtin_ctzll(~shifted);
                    p = cur + fail_off + 1U;
                    ok = 0;
                    break;
                }
                cur += need;
                rem -= need;
            }
            if (ok) {
                page_bm_clear_range(p, npages);
                uint32_t eff_cold = cold_start_page ? cold_start_page : pgsp_cold_start_page;
                if (eff_cold == 0 || p + npages <= eff_cold) {
                    uint32_t prev_hw = pool_hot_hw;
                    if (p + npages > pool_hot_hw) pool_hot_hw = p + npages;
                    if (p + npages > pool_high_water) pool_high_water = p + npages;
                    fresh = (p >= prev_hw);
                } else if (p >= eff_cold) {
                    uint32_t prev_hw = (pool_high_water > eff_cold) ? pool_high_water : eff_cold;
                    if (p + npages > pool_high_water) pool_high_water = p + npages;
                    fresh = (p >= prev_hw);
                } else {
                    pool_hot_hw = eff_cold;
                    if (p + npages > pool_high_water) pool_high_water = p + npages;
                    fresh = 0;
                }
                pool_live_pages += npages;
                if (pool_live_pages > pool_peak_pages) pool_peak_pages = pool_live_pages;
                alloc_p = p;
                futex_unlock(&pool_lock);
                goto got_pages;
            }
        }
    }

    futex_unlock(&pool_lock);
    return -1;

got_pages:;
    uint32_t s0 = alloc_p >> 14;
    uint32_t s1 = (alloc_p + npages - 1U) >> 14;
    if (__builtin_expect(materialize_1g_slices(s0, s1) != 0, 0)) {
        futex_lock(&pool_lock);
        for (uint32_t s = s0; s <= s1; s++) {
            uint32_t sb = s << 14;
            uint32_t se = sb + (1U << 14);
            if (se > pool_total_pages) se = pool_total_pages;
            if (__atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE) == 3) {
                if (se > sb) page_bm_clear_range(sb, se - sb);
            } else {
                uint32_t rb = (alloc_p > sb) ? alloc_p : sb;
                uint32_t re = (alloc_p + npages < se) ? (alloc_p + npages) : se;
                if (re > rb) page_bm_set_range(rb, re - rb);
            }
        }
        if (pool_live_pages >= npages) pool_live_pages -= npages;
        futex_unlock(&pool_lock);
        return -1;
    }
    if (is_fresh) *is_fresh = fresh;
    return (int32_t)alloc_p;
}

static inline int32_t pool_alloc_pages(uint32_t npages, int *is_fresh) {
    return pool_alloc_pages_from(0U, npages, is_fresh);
}

static void pool_free_pages(uint32_t start_page, uint32_t npages) {
    futex_lock(&pool_lock);
    for (uint32_t k = 0; k < npages; k++) {
        __atomic_store_n(&page_metas[start_page + k].kind, KIND_FREE, __ATOMIC_RELEASE);
    }
    page_bm_set_range(start_page, npages);
    if (pool_live_pages >= npages) pool_live_pages -= npages;
    futex_unlock(&pool_lock);
}

static void pool_free_large(uint32_t head) {
    futex_lock(&pool_lock);
    PageMeta *pm = &page_metas[head];
    if (__builtin_expect(pm->kind != KIND_LARGE_HEAD, 0)) {
        futex_unlock(&pool_lock);
        abort();
    }
    uint32_t npages = pm->free_count;
    for (uint32_t k = 0; k < npages; k++) {
        __atomic_store_n(&page_metas[head + k].kind, KIND_FREE, __ATOMIC_RELEASE);
    }
    page_bm_set_range(head, npages);
    if (pool_live_pages >= npages) pool_live_pages -= npages;
    futex_unlock(&pool_lock);
}

// ============================================================================
// Exact Per-Arena Binary Min-Heap of Partially-Free Slabs
// ============================================================================
static inline void arena_heap_push(Arena *a, uint32_t pidx) {
    if (a->avail_len >= a->avail_cap) {
        uint32_t old_cap = a->avail_cap;
        uint32_t *old_heap = a->avail_heap;
        uint32_t ncap = (old_cap == 0) ? 16U : (old_cap << 1);
        size_t got_bytes = 0;
        uint32_t *nh = (uint32_t *)meta_alloc((size_t)ncap * sizeof(uint32_t), &got_bytes);
        if (!nh) return;
        if (a->avail_len > 0) {
            memcpy(nh, old_heap, (size_t)a->avail_len * sizeof(uint32_t));
        }
        a->avail_heap = nh;
        a->avail_cap = (uint32_t)(got_bytes / sizeof(uint32_t));
        if (old_heap) {
            meta_free(old_heap, (size_t)old_cap * sizeof(uint32_t));
        }
    }
    uint32_t i = a->avail_len++;
    while (i > 0) {
        uint32_t parent = (i - 1U) >> 1;
        uint32_t pp = a->avail_heap[parent];
        if (pp <= pidx) break;
        a->avail_heap[i] = pp;
        page_metas[pp].heap_pos = i;
        i = parent;
    }
    a->avail_heap[i] = pidx;
    page_metas[pidx].heap_pos = i;
}

static inline void arena_heap_remove(Arena *a, uint32_t pidx) {
    uint32_t i = page_metas[pidx].heap_pos;
    if (i >= a->avail_len) return;
    page_metas[pidx].heap_pos = 0xFFFFFFFFU;
    uint32_t last = a->avail_heap[--a->avail_len];
    if (i == a->avail_len) return;

    // Sift up or down as needed
    while (i > 0) {
        uint32_t parent = (i - 1U) >> 1;
        uint32_t pp = a->avail_heap[parent];
        if (pp <= last) break;
        a->avail_heap[i] = pp;
        page_metas[pp].heap_pos = i;
        i = parent;
    }
    for (;;) {
        uint32_t l = (i << 1) + 1U;
        if (l >= a->avail_len) break;
        uint32_t r = l + 1U;
        uint32_t c = (r < a->avail_len && a->avail_heap[r] < a->avail_heap[l]) ? r : l;
        uint32_t cp = a->avail_heap[c];
        if (last <= cp) break;
        a->avail_heap[i] = cp;
        page_metas[cp].heap_pos = i;
        i = c;
    }
    a->avail_heap[i] = last;
    page_metas[last].heap_pos = i;
}

// ============================================================================
// Initialization & Size-Class Table Construction
// ============================================================================
static void init_arena(uint16_t aid, uint8_t bclass, uint32_t slot_size,
                       uintptr_t pc, uint8_t is_nursery) {
    Arena *a = &arenas[aid];
    a->lock           = 0;
    a->slot_size      = slot_size;
    a->magic_mul      = ((1ULL << 40) + slot_size - 1ULL) / slot_size;
    a->avail_heap     = NULL;
    a->avail_len      = 0;
    a->avail_cap      = 0;
    a->live_pages     = 0;
    a->peak_pages     = 0;
    a->slabs_minted   = 0;
    a->color_seq      = (uint16_t)(aid * 17U);
    a->cur_pidx       = 0xFFFFFFFFU;
    a->cur_slot       = 0;
    a->caller_pc      = pc;
    a->base_class     = bclass;
    a->min_slab_pages = (slot_size <= 1024U) ? 1U : (uint8_t)MED_SLAB_PAGES;
    a->is_nursery     = is_nursery;
    a->no_color       = 0;
    arena_cat[aid]        = CAT_NONE;
    arena_tier[aid]       = TIER_HOT;
    arena_sym_off[aid]    = 0xFFFFFFFFU;
    arena_sym_start[aid]  = 0;
    arena_site_count[aid] = is_nursery ? 0U : 1U;
    arena_pgsp[aid]       = NULL;
    arena_pgsp_active[aid] = 0;
}

static void sym_sort(SymEntry *arr, uint32_t n) {
    if (n < 2U) return;
    for (uint32_t start = n >> 1; start > 0; ) {
        start--;
        uint32_t root = start;
        for (;;) {
            uint32_t child = (root << 1) + 1U;
            if (child >= n) break;
            if (child + 1U < n && arr[child].start < arr[child + 1U].start) {
                child++;
            }
            if (arr[root].start >= arr[child].start) break;
            SymEntry tmp = arr[root];
            arr[root] = arr[child];
            arr[child] = tmp;
            root = child;
        }
    }
    for (uint32_t end = n; end > 1U; ) {
        end--;
        SymEntry tmp = arr[end];
        arr[end] = arr[0];
        arr[0] = tmp;
        uint32_t root = 0;
        for (;;) {
            uint32_t child = (root << 1) + 1U;
            if (child >= end) break;
            if (child + 1U < end && arr[child].start < arr[child + 1U].start) {
                child++;
            }
            if (arr[root].start >= arr[child].start) break;
            SymEntry t2 = arr[root];
            arr[root] = arr[child];
            arr[child] = t2;
            root = child;
        }
    }
}

static void sym_parse_build_id(const uint8_t *base, size_t off, size_t sz) {
    size_t pos = 0;
    while (pos + sizeof(Elf64_Nhdr) <= sz) {
        const Elf64_Nhdr *nh = (const Elf64_Nhdr *)(base + off + pos);
        size_t name_off = pos + sizeof(Elf64_Nhdr);
        size_t name_aln = ((size_t)nh->n_namesz + 3ULL) & ~3ULL;
        size_t desc_off = name_off + name_aln;
        size_t desc_aln = ((size_t)nh->n_descsz + 3ULL) & ~3ULL;
        if (desc_off > sz || desc_aln > sz - desc_off) break;
        if (nh->n_type == NT_GNU_BUILD_ID && nh->n_namesz == 4 &&
            memcmp(base + off + name_off, "GNU", 4) == 0 && nh->n_descsz > 0) {
            static const char hex[] = "0123456789abcdef";
            size_t n = nh->n_descsz;
            if (n > 32U) n = 32U;
            const uint8_t *d = base + off + desc_off;
            for (size_t i = 0; i < n; i++) {
                exe_build_id[i * 2U]     = hex[d[i] >> 4];
                exe_build_id[i * 2U + 1] = hex[d[i] & 0xFU];
            }
            exe_build_id[n * 2U] = '\0';
            return;
        }
        pos = desc_off + desc_aln;
    }
}

static void sym_init(void) {
    if (!cfg_sym || exe_x_count == 0) return;
    int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(Elf64_Ehdr)) {
        close(fd);
        return;
    }
    size_t fsz = (size_t)st.st_size;
    void *fmap = mmap(NULL, fsz, PROT_READ, MAP_PRIVATE, fd, 0);
    if (fmap == MAP_FAILED) {
        close(fd);
        return;
    }
    const uint8_t *base = (const uint8_t *)fmap;
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)base;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 ||
        eh->e_ident[EI_CLASS] != ELFCLASS64 ||
        eh->e_shoff == 0 ||
        eh->e_shentsize != sizeof(Elf64_Shdr) ||
        eh->e_shnum == 0 ||
        eh->e_shoff > fsz ||
        (size_t)eh->e_shnum * sizeof(Elf64_Shdr) > fsz - eh->e_shoff) {
        munmap(fmap, fsz);
        close(fd);
        return;
    }

    const Elf64_Shdr *shdr = (const Elf64_Shdr *)(base + eh->e_shoff);
    const Elf64_Shdr *sym_sh = NULL;
    for (uint16_t i = 0; i < eh->e_shnum; i++) {
        if (shdr[i].sh_type == SHT_NOTE && exe_build_id[0] == '\0' &&
            shdr[i].sh_offset <= fsz && shdr[i].sh_size <= fsz - shdr[i].sh_offset) {
            sym_parse_build_id(base, (size_t)shdr[i].sh_offset, (size_t)shdr[i].sh_size);
        } else if (shdr[i].sh_type == SHT_SYMTAB && !sym_sh) {
            sym_sh = &shdr[i];
        }
    }
    if (exe_build_id[0] == '\0') {
        snprintf(exe_build_id, sizeof(exe_build_id), "nobid-%016llx-%016llx",
                 (unsigned long long)eh->e_entry, (unsigned long long)fsz);
    }

    if (!sym_sh || sym_sh->sh_entsize != sizeof(Elf64_Sym) ||
        sym_sh->sh_link >= eh->e_shnum ||
        sym_sh->sh_offset > fsz || sym_sh->sh_size > fsz - sym_sh->sh_offset) {
        munmap(fmap, fsz);
        close(fd);
        return;
    }

    const Elf64_Shdr *str_sh = &shdr[sym_sh->sh_link];
    if (str_sh->sh_type != SHT_STRTAB ||
        str_sh->sh_offset > fsz || str_sh->sh_size > fsz - str_sh->sh_offset ||
        str_sh->sh_size == 0 ||
        base[str_sh->sh_offset + str_sh->sh_size - 1U] != '\0') {
        munmap(fmap, fsz);
        close(fd);
        return;
    }

    const Elf64_Sym *syms = (const Elf64_Sym *)(base + sym_sh->sh_offset);
    size_t nsyms = (size_t)(sym_sh->sh_size / sizeof(Elf64_Sym));
    uint32_t nvalid = 0;
    for (size_t i = 0; i < nsyms; i++) {
        if (ELF64_ST_TYPE(syms[i].st_info) == STT_FUNC &&
            syms[i].st_size > 0 && syms[i].st_value != 0 &&
            syms[i].st_name < str_sh->sh_size) {
            nvalid++;
        }
    }
    if (nvalid == 0) {
        munmap(fmap, fsz);
        close(fd);
        return;
    }

    size_t tab_bytes = (size_t)nvalid * sizeof(SymEntry);
    SymEntry *tab = (SymEntry *)mmap(NULL, tab_bytes, PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (tab == MAP_FAILED) {
        munmap(fmap, fsz);
        close(fd);
        return;
    }

    uint32_t out_i = 0;
    for (size_t i = 0; i < nsyms; i++) {
        if (ELF64_ST_TYPE(syms[i].st_info) == STT_FUNC &&
            syms[i].st_size > 0 && syms[i].st_value != 0 &&
            syms[i].st_name < str_sh->sh_size) {
            tab[out_i].start    = syms[i].st_value;
            tab[out_i].end      = syms[i].st_value + syms[i].st_size;
            tab[out_i].name_off = syms[i].st_name;
            out_i++;
        }
    }

    size_t pg = 4096ULL;
    size_t str_off = (size_t)str_sh->sh_offset;
    size_t str_sz  = (size_t)str_sh->sh_size;
    size_t map_off = str_off & ~(pg - 1ULL);
    size_t delta   = str_off - map_off;
    void *smap = mmap(NULL, delta + str_sz, PROT_READ, MAP_PRIVATE, fd, (off_t)map_off);
    munmap(fmap, fsz);
    close(fd);
    if (smap == MAP_FAILED) {
        munmap(tab, tab_bytes);
        return;
    }

    sym_sort(tab, nvalid);
    sym_strtab      = (const char *)smap + delta;
    sym_strtab_size = str_sz;
    sym_table       = tab;
    sym_count       = nvalid;
}

static inline const SymEntry *sym_lookup(uintptr_t caller) {
    if (!sym_table || sym_count == 0) return NULL;
    int in_exe = 0;
    for (int i = 0; i < exe_x_count; i++) {
        if (caller >= exe_x_start[i] && caller < exe_x_end[i]) {
            in_exe = 1;
            break;
        }
    }
    if (!in_exe) return NULL;
    uint64_t rel = (uint64_t)(caller - exe_load_bias);
    uint32_t lo = 0, hi = sym_count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (sym_table[mid].start <= rel) lo = mid + 1U;
        else hi = mid;
    }
    if (lo == 0) return NULL;
    uint32_t idx = lo - 1U;
    if (rel < sym_table[idx].end) return &sym_table[idx];
    // Handle duplicate/overlapping outer symbol sharing an earlier start
    while (idx > 0 && sym_table[idx - 1U].start == sym_table[lo - 1U].start) {
        idx--;
        if (rel < sym_table[idx].end) return &sym_table[idx];
    }
    return NULL;
}

static inline const char *sym_name_at(uint32_t off) {
    if (!sym_strtab || off >= sym_strtab_size) return NULL;
    return sym_strtab + off;
}

static uint8_t sym_classify(const char *mangled, uint32_t slot_size) {
    if (!mangled) return CAT_NONE;
    // Keep load-time TransportLineDeserialiser strictly isolated from steady-state TransportLine
    if (strstr(mangled, "25TransportLineDeserialiser")) {
        return CAT_DESERIALISER_TMP;
    }
    if (slot_size == 320U) {
        if (strstr(mangled, "24TransportBeltConnectableC") ||
            strstr(mangled, "15UndergroundBelt") ||
            strstr(mangled, "24UndergroundBeltPrototype") ||
            strstr(mangled, "8Splitter") ||
            strstr(mangled, "17SplitterPrototype") ||
            strstr(mangled, "12LaneSplitter") ||
            strstr(mangled, "21LaneSplitterPrototype") ||
            strstr(mangled, "13TransportLine20unmergeTransportLine")) {
            return CAT_TRANSPORT_LINE;
        }
        if (strstr(mangled, "registerLoaderI13TransportBelt") ||
            strstr(mangled, "22TransportBeltPrototype14createInternal")) {
            return CAT_TRANSPORT_BELT;
        }
    }
    if (slot_size >= 384U &&
        (strstr(mangled, "registerLoaderI15UndergroundBelt") ||
         strstr(mangled, "24UndergroundBeltPrototype14createInternal"))) {
        return CAT_UNDERGROUND_BELT;
    }
    if (slot_size >= 704U &&
        (strstr(mangled, "registerLoaderI8Splitter") ||
         strstr(mangled, "17SplitterPrototype14createInternal"))) {
        return CAT_SPLITTER;
    }
    if (slot_size >= 576U &&
        (strstr(mangled, "registerLoaderI6Loader") ||
         strstr(mangled, "15LoaderPrototype14createInternal"))) {
        return CAT_LOADER;
    }
    if (slot_size >= 320U &&
        (strstr(mangled, "registerLoaderI10LinkedBelt") ||
         strstr(mangled, "19LinkedBeltPrototype14createInternal"))) {
        return CAT_LINKED_BELT;
    }
    if (slot_size >= 448U &&
        (strstr(mangled, "registerLoaderI12LaneSplitter") ||
         strstr(mangled, "21LaneSplitterPrototype14createInternal"))) {
        return CAT_LANE_SPLITTER;
    }
    if (strstr(mangled, "CompactDequeI19ItemOnTransportLine")) {
        return CAT_BELT_ITEMS;
    }
    if (slot_size >= 576U &&
        (strstr(mangled, "registerLoaderI8Inserter") ||
         strstr(mangled, "17InserterPrototype14createInternal"))) {
        return CAT_INSERTER;
    }
    if (slot_size >= 576U &&
        (strstr(mangled, "registerLoaderI17AssemblingMachine") ||
         strstr(mangled, "26AssemblingMachinePrototype14createInternal"))) {
        return CAT_ASSEMBLER;
    }
    if (slot_size >= 320U &&
        (strstr(mangled, "registerLoaderI12ElectricPole") ||
         strstr(mangled, "21ElectricPolePrototype14createInternal"))) {
        return CAT_ELECTRIC_POLE;
    }
    if (slot_size >= 320U &&
        (strstr(mangled, "registerLoaderI4Pipe") ||
         strstr(mangled, "13PipePrototype14createInternal") ||
         strstr(mangled, "registerLoaderI12PipeToGround") ||
         strstr(mangled, "21PipeToGroundPrototype14createInternal"))) {
        return CAT_PIPE;
    }
    if (strstr(mangled, "8FluidBox")) {
        return CAT_FLUID_BOX;
    }
    if (slot_size >= 4096U && strstr(mangled, "5Chunk")) {
        return CAT_CHUNK;
    }
    if (strstr(mangled, "luaM_realloc_") || strstr(mangled, "luaD_") ||
        strstr(mangled, "luaH_") || strstr(mangled, "luaS_")) {
        return CAT_LUA;
    }
    if (strstr(mangled, "6Sprite") || strstr(mangled, "13RotatedSprite")) {
        return CAT_SPRITE_COLD;
    }
    if (strncmp(mangled, "_ZN12PropertyTree", 17) == 0 ||
        strncmp(mangled, "_ZNK12PropertyTree", 18) == 0 ||
        strstr(mangled, "St6vectorI12PropertyTree") != NULL) {
        return CAT_PROPTREE_COLD;
    }
    return CAT_NONE;
}

static uint8_t sym_tier_classify(const char *mangled) {
    if (!mangled || cfg_tier <= 0 || !cfg_target_proc) return TIER_HOT;
    // Tier 1+: Ephemeral load-time temporaries (freed before tick 0)
    if (strstr(mangled, "14MapSetupHelper") != NULL ||
        strstr(mangled, "25TransportLineDeserialiser") != NULL ||
        strncmp(mangled, "_ZN12PropertyTree", 17) == 0 ||
        strncmp(mangled, "_ZNK12PropertyTree", 18) == 0 ||
        strstr(mangled, "St6vectorI12PropertyTree") != NULL) {
        return TIER_COLD;
    }
    if (cfg_tier < 2) return TIER_HOT;
    // Tier 2+: Startup graphics/prototypes & non-update() passive map entities/UI history
    if (strstr(mangled, "St6vectorI6Sprite") != NULL ||
        strstr(mangled, "13RotatedSprite") != NULL ||
        strstr(mangled, "St6vectorI9Animation") != NULL ||
        strncmp(mangled, "_ZN15PrototypeLoader", 20) == 0 ||
        strstr(mangled, "registerLoaderI14ResourceEntityJ") != NULL ||
        strstr(mangled, "registerLoaderI10SolarPanelJ") != NULL ||
        strstr(mangled, "registerLoaderI4RailJ") != NULL ||
        strstr(mangled, "registerLoaderI11RailSupportJ") != NULL ||
        strstr(mangled, "registerLoaderI12RailRemnantsJ") != NULL ||
        strstr(mangled, "registerLoaderI5CliffJ") != NULL ||
        strstr(mangled, "registerLoaderI4TreeJ") != NULL ||
        strstr(mangled, "registerLoaderI5PlantJ") != NULL ||
        strstr(mangled, "registerLoaderI12SimpleEntityJ") != NULL ||
        strstr(mangled, "20loadCompactDequeDataIfE") != NULL ||
        strstr(mangled, "I13ChunkPositionSt4pairIKS0_St5arrayIS3_I2IDI13TilePrototypet") != NULL) {
        return TIER_COLD;
    }
    if (cfg_tier >= 3 && strncmp(mangled, "_ZN9ForceDataC", 14) == 0) {
        return TIER_COLD;
    }
    return TIER_HOT;
}

static uint16_t func_arena_find(uint64_t fkey) {
    if (!func_arena_table) return 0xFFFFU;
    uint32_t idx = (uint32_t)(hash64(fkey) & (FUNC_ARENA_SIZE - 1U));
    for (uint32_t pr = 0; pr < 256U; pr++) {
        uint64_t k = func_arena_table[idx].key;
        if (k == fkey) return func_arena_table[idx].arena_id;
        if (k == 0) return 0xFFFFU;
        idx = (idx + 1U) & (FUNC_ARENA_SIZE - 1U);
    }
    return 0xFFFFU;
}

static void func_arena_insert(uint64_t fkey, uint16_t aid) {
    if (!func_arena_table) return;
    uint32_t idx = (uint32_t)(hash64(fkey) & (FUNC_ARENA_SIZE - 1U));
    for (uint32_t pr = 0; pr < 256U; pr++) {
        uint64_t k = func_arena_table[idx].key;
        if (k == 0 || k == fkey) {
            func_arena_table[idx].key      = fkey;
            func_arena_table[idx].arena_id = aid;
            return;
        }
        idx = (idx + 1U) & (FUNC_ARENA_SIZE - 1U);
    }
}

static void format_sym_name(const char *mangled, char *out, size_t cap) {
    if (!mangled || !*mangled || cap < 4) {
        if (cap > 0) out[0] = '\0';
        return;
    }
    // Extract compact readable name from Itanium C++ mangled symbol without allocating
    const char *p = mangled;
    size_t pos = 0;
    if (p[0] == '_' && p[1] == 'Z') {
        p += 2;
        if (*p == 'N') {
            p++;
            while (*p >= '0' && *p <= '9') {
                size_t len = 0;
                while (*p >= '0' && *p <= '9') {
                    len = len * 10U + (size_t)(*p - '0');
                    p++;
                }
                if (len == 0 || strlen(p) < len) break;
                if (pos > 0 && pos + 2 < cap) {
                    out[pos++] = ':';
                    out[pos++] = ':';
                }
                size_t copy = len;
                if (pos + copy >= cap) copy = cap - pos - 1U;
                memcpy(out + pos, p, copy);
                pos += copy;
                p += len;
                if (pos + 1 >= cap) break;
                if (*p == 'C' || *p == 'D') {
                    if (pos + 5 < cap) {
                        memcpy(out + pos, "::", 2); pos += 2;
                        if (*p == 'D') out[pos++] = '~';
                        out[pos++] = 'c'; out[pos++] = 't';
                    }
                    break;
                }
                if (*p == 'I') {
                    // Append raw remaining hint up to cap if space remains
                    break;
                }
            }
        }
    }
    if (pos == 0) {
        snprintf(out, cap, "%s", mangled);
    } else {
        out[pos] = '\0';
    }
}

static int is_target_process(void) {
    if (env_flag("FA_FORCE_INIT", 0)) return 1;
    const char *prog = program_invocation_short_name;
    if (!prog) return 0;
    return strncmp(prog, "factorio", 8) == 0;
}

static int detect_free_1gb_hugepages(void) {
    int fd = open("/sys/kernel/mm/hugepages/hugepages-1048576kB/free_hugepages", O_RDONLY);
    if (fd < 0) return 0;
    char buf[32];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';
    return atoi(buf);
}

static void arena_free_direct(uintptr_t off, uint32_t pidx, uint32_t head, PageMeta *pm);

static WtlsCache *wtls_alloc_cache(void) {
    futex_lock(&meta_lock);
    WtlsCache *c = wtls_free_list;
    if (c) {
        wtls_free_list = c->next_free;
        futex_unlock(&meta_lock);
        c->next_free = NULL;
        return c;
    }
    size_t csz = (sizeof(WtlsCache) + 63ULL) & ~63ULL;
    if (meta_pool && meta_bump + csz <= META_POOL_BYTES) {
        c = (WtlsCache *)(meta_pool + meta_bump);
        __atomic_store_n(&meta_bump, meta_bump + csz, __ATOMIC_RELEASE);
        futex_unlock(&meta_lock);
        memset(c, 0, sizeof(WtlsCache));
        return c;
    }
    futex_unlock(&meta_lock);

    c = (WtlsCache *)mmap(NULL, csz, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (c == MAP_FAILED) ? NULL : c;
}

static void wtls_return_cache(WtlsCache *c) {
    if (!c) return;
    futex_lock(&meta_lock);
    c->next_free = wtls_free_list;
    wtls_free_list = c;
    futex_unlock(&meta_lock);
}

static void wtls_flush_thread(void *arg) {
    WtlsCache *c = (WtlsCache *)arg;
    if (!c || c == WTLS_EXITED) return;
    tls_wtls_ptr = WTLS_EXITED;
    uintptr_t pbase = (uintptr_t)pool_base;
    for (int i = 0; i < WTLS_BUCKETS; i++) {
        uint16_t cnt = c->b[i].count;
        c->b[i].count = 0;
        for (uint16_t j = 0; j < cnt; j++) {
            void *p = c->b[i].ptrs[j];
            uintptr_t off = (uintptr_t)p - pbase;
            uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
            uint32_t head = page_metas[pidx].head_page;
            arena_free_direct(off, pidx, head, &page_metas[head]);
        }
    }
    wtls_return_cache(c);
}

static WtlsCache *wtls_get_or_init(void) {
    WtlsCache *c = tls_wtls_ptr;
    if (__builtin_expect((uintptr_t)c > 1ULL, 1)) return c;
    if (c == WTLS_EXITED) return NULL;
    if (!__atomic_load_n(&wtls_key_ready, __ATOMIC_ACQUIRE)) return NULL;
    c = wtls_alloc_cache();
    if (!c) return NULL;
    tls_wtls_ptr = WTLS_EXITED;
    if (pthread_setspecific(wtls_key, c) != 0) {
        tls_wtls_ptr = NULL;
        wtls_return_cache(c);
        return NULL;
    }
    tls_wtls_ptr = c;
    return c;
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

static void ensure_init(void) {
    if (__atomic_load_n(&init_state, __ATOMIC_ACQUIRE) == 2) return;
    int expected = 0;
    if (__atomic_compare_exchange_n(&init_state, &expected, 1, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        tls_is_main = 1;
        int target_proc  = is_target_process();
        cfg_pool_gb      = env_flag("FA_POOL_GB",      0);
        cfg_lazy         = env_flag("FA_LAZY",         1);
        cfg_unwrap       = env_flag("FA_UNWRAP",       1);
        cfg_promote      = env_flag("FA_PROMOTE",      32);
        cfg_pc_shift     = env_flag("FA_PC_SHIFT",     8);
        cfg_geom_slab    = env_flag("FA_GEOM_SLAB",    2);
        cfg_full_recycle = env_flag("FA_FULL_RECYCLE", 1);
        cfg_recycle_hyst = env_flag("FA_RECYCLE_HYST", 1);
        cfg_wtls         = env_flag("FA_WTLS",         1);
        cfg_color        = env_flag("FA_COLOR",        1);
        cfg_odd64        = env_flag("FA_ODD64",        1);
        cfg_align64      = env_flag("FA_ALIGN64",      1);
        cfg_slack_col    = env_flag("FA_SLACK_COLOR",  1);
        cfg_color_kb     = env_flag("FA_COLOR_KB",     4);
        cfg_even_color   = env_flag("FA_EVEN_COLOR",   1);
        cfg_a48          = env_flag("FA_A48",          0);
        cfg_a600         = env_flag("FA_A600",         1);
        cfg_allow_8b     = env_flag("FA_ALLOW_8B",     0);
        cfg_tight_big    = env_flag("FA_TIGHT",        0);
        cfg_next_fit     = env_flag("FA_NEXT_FIT",     1);
        cfg_sym          = env_flag("FA_SYM",          1);
        cfg_sym_cat      = env_flag("FA_SYM_CAT",      0);
        cfg_tier         = env_flag("FA_TIER",         0);
        cfg_huge_text    = env_flag("FA_HUGE_TEXT",    0);
        cfg_cb_opt       = env_flag("FA_CB_OPT",       0);
        cfg_cb_batch     = env_flag("FA_CB_BATCH",     64);
        cfg_cb_d1        = env_flag("FA_CB_D1",        16);
        cfg_cb_d2        = env_flag("FA_CB_D2",        10);
        cfg_cb_d3        = env_flag("FA_CB_D3",        4);
        cfg_eol_opt        = env_flag("FA_EOL_OPT",        0);
        cfg_eol_mask       = env_flag("FA_EOL_MASK",       0);
        cfg_tl_opt         = env_flag("FA_TL_OPT",         0);
        cfg_pgsp_start     = env_flag("FA_PGSP_START",     50);
        cfg_pgsp_end       = env_flag("FA_PGSP_END",       1050);
        cfg_pgsp_stride    = env_flag("FA_PGSP_STRIDE",    10);
        cfg_pgsp_children  = env_flag("FA_PGSP_CHILDREN",  1);
        cfg_pgsp_cold_tier = env_flag("FA_PGSP_COLD_TIER", 0);
        if (cfg_pgsp_start < 1) cfg_pgsp_start = 1;
        if (cfg_pgsp_end < cfg_pgsp_start) cfg_pgsp_end = cfg_pgsp_start;
        if (cfg_pgsp_stride < 1) cfg_pgsp_stride = 1;
        if (target_proc) {
            const char *pr = getenv("FA_PGSP_RECORD");
            const char *pp = getenv("FA_PGSP_REPLAY");
            if (pr && pr[0]) {
                snprintf(cfg_pgsp_record_buf, sizeof(cfg_pgsp_record_buf), "%s", pr);
                cfg_pgsp_record = cfg_pgsp_record_buf;
            }
            if (pp && pp[0] && !cfg_pgsp_record) {
                snprintf(cfg_pgsp_replay_buf, sizeof(cfg_pgsp_replay_buf), "%s", pp);
                cfg_pgsp_replay = cfg_pgsp_replay_buf;
            }
        }
        if (cfg_cb_batch < 8) cfg_cb_batch = 8;
        if (cfg_cb_batch > 128) cfg_cb_batch = 128;
        if (cfg_cb_d1 < 0) cfg_cb_d1 = 0;
        if (cfg_cb_d2 < 0) cfg_cb_d2 = 0;
        if (cfg_cb_d3 < 0) cfg_cb_d3 = 0;
        if (cfg_cb_d2 > cfg_cb_d1) cfg_cb_d2 = cfg_cb_d1;
        if (cfg_cb_d3 > cfg_cb_d2) cfg_cb_d3 = cfg_cb_d2;
        cfg_target_proc  = target_proc;
        cfg_stats        = target_proc ? env_flag("FA_STATS", 0) : 0;

        for (int c = 0; c < CAT_COUNT; c++) {
            for (int k = 0; k < MAX_CLASSES; k++) cat_arena[c][k] = 0xFFFFU;
        }

        if (cfg_pc_shift < 0) cfg_pc_shift = 0;
        if (cfg_pc_shift > 16) cfg_pc_shift = 16;
        if (cfg_color_kb < 0) cfg_color_kb = 0;
        if (cfg_color_kb > 60) cfg_color_kb = 60;

        if (cfg_pool_gb < 0) {
            cfg_pool_gb = 0; // explicitly force 2 MiB THP fallback
        } else if (cfg_pool_gb == 0) {
            cfg_pool_gb = target_proc ? detect_free_1gb_hugepages() : 0;
        }
        if ((uint64_t)cfg_pool_gb > MAX_POOL_GB) cfg_pool_gb = (int)MAX_POOL_GB;

        meta_pool = (uint8_t *)mmap_2m_aligned(META_POOL_BYTES, target_proc);
        pc_table  = (PcSite *)mmap_2m_aligned(PC_TABLE_SIZE * sizeof(PcSite), target_proc);
        if (cfg_sym) {
            func_arena_table = (FuncArenaEntry *)mmap_2m_aligned(FUNC_ARENA_SIZE * sizeof(FuncArenaEntry), target_proc);
        }
        if (!pc_table) cfg_promote = 0;

        // Detect PIE ASLR load bias and executable PT_LOAD text segments from AT_PHDR
        const Elf64_Phdr *phdr = (const Elf64_Phdr *)getauxval(AT_PHDR);
        unsigned long phnum = getauxval(AT_PHNUM);
        if (phdr && phnum > 0) {
            int found_bias = 0;
            for (unsigned long i = 0; i < phnum; i++) {
                if (phdr[i].p_type == PT_PHDR) {
                    exe_load_bias = (uintptr_t)phdr - (uintptr_t)phdr[i].p_vaddr;
                    found_bias = 1;
                    break;
                }
            }
            if (found_bias) {
                for (unsigned long i = 0; i < phnum; i++) {
                    if (phdr[i].p_type == PT_LOAD && (phdr[i].p_flags & PF_X) != 0 &&
                        exe_x_count < 4) {
                        exe_x_start[exe_x_count] = exe_load_bias + (uintptr_t)phdr[i].p_vaddr;
                        exe_x_end[exe_x_count]   = exe_x_start[exe_x_count] + (uintptr_t)phdr[i].p_memsz;
                        exe_x_count++;
                    }
                }
            }
        }
        sym_init();

        if (cfg_pgsp_record) {
            void *tab = mmap(NULL, (size_t)MAX_PAGES * sizeof(uint32_t *),
                             PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            if (tab != MAP_FAILED) {
                pgsp_slab_ord = (uint32_t **)tab;
                pgsp_rec_active = 1;
            }
        } else if (cfg_pgsp_replay) {
            int pfd = open(cfg_pgsp_replay, O_RDONLY | O_CLOEXEC);
            if (pfd >= 0) {
                struct stat pst;
                if (fstat(pfd, &pst) == 0 && pst.st_size >= (off_t)sizeof(PgspFileHeader)) {
                    size_t fsz = (size_t)pst.st_size;
                    void *pmap = mmap(NULL, fsz, PROT_READ, MAP_PRIVATE, pfd, 0);
                    if (pmap != MAP_FAILED) {
                        const PgspFileHeader *hdr = (const PgspFileHeader *)pmap;
                        if (hdr->magic == PGSP_MAGIC && hdr->version == PGSP_VERSION &&
                            hdr->num_entries > 0 &&
                            (exe_build_id[0] != '\0' && strncmp(hdr->build_id, exe_build_id, 64) == 0) &&
                            sizeof(PgspFileHeader) + (size_t)hdr->num_entries * sizeof(PgspArenaEntry) <= fsz) {
                            pgsp_file_base   = (const uint8_t *)pmap;
                            pgsp_file_size   = fsz;
                            pgsp_entries     = (const PgspArenaEntry *)((const uint8_t *)pmap + sizeof(PgspFileHeader));
                            pgsp_num_entries = hdr->num_entries;
                        } else {
                            munmap(pmap, fsz);
                        }
                    }
                }
                close(pfd);
            }
        }

        size_t test_pool_bytes = 0;
#ifdef FA_TESTING
        test_fail_huge = env_flag("FA_TEST_FAIL_HUGE", 0);
        int test_pool_mb = env_flag("FA_TEST_POOL_MB", 0);
        if (test_pool_mb > (int)(MAX_POOL_GB << 10)) test_pool_mb = (int)(MAX_POOL_GB << 10);
        if (test_pool_mb > 0) test_pool_bytes = (size_t)test_pool_mb << 20;
#endif

        uint8_t *base = NULL;
        size_t mapped_sz = 0;
        if (target_proc) {
            static const uint64_t try_gb[] = { MAX_POOL_GB, 64ULL, 32ULL, 16ULL, 8ULL, 4ULL, 1ULL };
            size_t align_1g = 1ULL << 30;
            for (size_t i = 0; i < sizeof(try_gb) / sizeof(try_gb[0]); i++) {
                size_t total_sz = test_pool_bytes ? test_pool_bytes : (size_t)try_gb[i] << 30;
                void *raw = mmap(NULL, total_sz + align_1g, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
                if (raw != MAP_FAILED) {
                    uintptr_t raw_addr = (uintptr_t)raw;
                    uintptr_t aligned  = (raw_addr + align_1g - 1ULL) & ~(align_1g - 1ULL);
                    size_t lead_trim   = aligned - raw_addr;
                    size_t trail_trim  = align_1g - lead_trim;
                    if (lead_trim > 0)  munmap((void *)raw_addr, lead_trim);
                    if (trail_trim > 0) munmap((void *)(aligned + total_sz), trail_trim);
                    base = (uint8_t *)aligned;
                    mapped_sz = total_sz;
                    madvise(base, mapped_sz, MADV_HUGEPAGE);
                    break;
                }
            }
        }
        if (!base) {
            static const size_t try_sz[] = { 4ULL << 30, 1ULL << 30, 256ULL << 20, 64ULL << 20 };
            for (size_t i = 0; i < sizeof(try_sz) / sizeof(try_sz[0]); i++) {
                void *p = mmap_2m_aligned(try_sz[i], target_proc);
                if (p) {
                    base = (uint8_t *)p;
                    mapped_sz = try_sz[i];
                    break;
                }
            }
            cfg_pool_gb = 0;
        }

        if (base) {
            size_t pm_bytes = (mapped_sz >> PAGE_SHIFT) * sizeof(PageMeta);
            page_metas = (PageMeta *)mmap_2m_aligned(pm_bytes, target_proc);
            if (!page_metas) {
                munmap(base, mapped_sz);
                base = NULL;
                mapped_sz = 0;
            }
        }
        uint32_t mapped_gb = (uint32_t)(mapped_sz >> 30);
        if ((uint32_t)cfg_pool_gb > mapped_gb) cfg_pool_gb = (int)mapped_gb;

        for (uint32_t s = 0; s < MAX_POOL_GB; s++) {
            slice_state[s] = (s < (uint32_t)cfg_pool_gb) ? 0 : 2;
        }
        pool_huge_budget = (size_t)cfg_pool_gb << 30;
        pool_huge_failed = (cfg_pool_gb <= 0) ? 1 : 0;

        for (uint32_t i = 0; i < 9; i++) {
            aligned_arena_id[i] = 0xFFFFU;
        }

        pool_total_pages = (uint32_t)(mapped_sz >> PAGE_SHIFT);
        cold_start_page = 0;
        pgsp_cold_start_page = 0;
        pool_hot_hw = 0;
        if (cfg_tier > 0 && target_proc) {
            if (cfg_pool_gb > 0) {
                uint32_t hot_gb = ((uint32_t)cfg_pool_gb <= 8U) ? (uint32_t)cfg_pool_gb : 8U;
                uint32_t cp = hot_gb << 14;
                if (cp < pool_total_pages) cold_start_page = cp;
            } else if (pool_total_pages >= (32U << 14)) {
                cold_start_page = 16U << 14;
            }
        }
        if (cfg_pgsp_cold_tier > 0 && target_proc && cfg_pool_gb > 0) {
            uint32_t hot_gb = ((uint32_t)cfg_pool_gb <= 8U) ? (uint32_t)cfg_pool_gb : 8U;
            uint32_t cp = hot_gb << 14;
            if (cp < pool_total_pages) pgsp_cold_start_page = cp;
        }
        page_bm_set_range(0, pool_total_pages);

        if (base && !cfg_lazy && cfg_pool_gb > 0) {
            pool_base = base;
            uint32_t max_s = (uint32_t)cfg_pool_gb - 1U;
            if (materialize_1g_slices(0, max_s) != 0) {
                for (uint32_t s = 0; s <= max_s; s++) {
                    if (__atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE) == 3) {
                        uint32_t sb = s << 14;
                        uint32_t se = sb + (1U << 14);
                        if (se > pool_total_pages) se = pool_total_pages;
                        if (se > sb) page_bm_clear_range(sb, se - sb);
                    }
                }
            }
        }

        // Build exact-fit + Zen 3 cache-colored size-class table (strictly ascending, 16B multiples)
        uint32_t raw_slots[] = {
            16,
            32,
            cfg_a48 ? 64 : 48,   // 48B EntityConnector -> 64B eliminates 50% split-line pointer chases
            64,
            80,
            96,
            112,
            128,
            144,                 // exact fit: Cliff (144 B)
            160,                 // exact 16B fit: FluidBox, ResourceEntity, Tree, EntityWithHealth (152..160 B)
            176,
            192,                 // 64B-aligned (3*64): Pipe, WanderBehavior (184 B)
            208,                 // exact fit: Fish (208 B)
            224,
            240,
            256,
            288,
            304,                 // exact fit: TransportBelt (304 B) - separates from TransportLine (320 B)!
            320,                 // 64B-aligned (5*64): TransportLine (320 B), EnemySpawner (320 B)
            336,                 // exact fit: InserterControlBehavior (336 B)
            352,                 // exact fit: Rail (352 B), UndergroundBelt (344 B)
            384,                 // 64B-aligned (6*64): Container (384 B)
            416,                 // exact 16B fit: ElectricPole (408 B)
            448,                 // 64B-aligned (7*64): Turret (440 B), Lua (448 B)
            480,                 // exact fit: Sprite (480 B)
            496,                 // exact fit: Loader (496 B)
            cfg_color ? 576 : 512, // odd-64B (9*64): colors 512B deques AND 64B-aligns Assembler (536B) & Splitter (552B)!
            cfg_a600 ? 640 : 608,  // Inserter (600 B), 4*152B FluidBox vector (608 B)
            640,                 // Unit (632 B), Sprite (640 B)
            704,
            768,                 // MiningDrill (768 B)
            896,                 // Lua (896 B)
            cfg_color ? 1088 : 1024, // odd-64B (17*64): 1024B CompactDeque & NoiseProcedureOp
            1216,                // exact fit: 8*152B std::vector<FluidBox>
            1280,                // Sprite (1280 B)
            cfg_odd64 ? 1472 : 1280, // odd-64B (23*64) bridge between 1344 and 1600
            1536,
            cfg_odd64 ? 1728 : 1536, // odd-64B (27*64) bridge between 1600 and 1856
            1792,                // Lua (1792 B)
            1920,                // exact fit: 47,016 FluidBoxPrototypeCompound & Sprite (1920 B -> saves 8.6 MiB!)
            cfg_color ? 2112 : 2048, // odd-64B (33*64): 2048B CompactDeque<float> (43.3 MiB)
            cfg_tight_big ? 2128 : (cfg_color ? 2240 : 2176), // SubChartSprite (2120 B, 181.6 MiB; 35*64 = 2240)
            2432,                // exact fit: 16*152B std::vector<FluidBox>
            cfg_color ? 2624 : 2560, // odd-64B (41*64): Sprite (2560 B)
            2880,                // FactorioMultioctaveNoise / BasisNoise (2856..2864 B, 22.5 MiB)
            3136,
            cfg_color ? 3648 : 3584, // odd-64B (57*64): Lua (3584 B)
            cfg_color ? 4160 : 4096, // odd-64B (65*64): 4096B CompactDeque
            cfg_tight_big ? 4640 : 4672, // Surface::Chunk (4640 B, 885.2 MiB; prime 73*64 = 4672)
            4864,                // exact fit: 32*152B std::vector<FluidBox>
            cfg_color ? 5184 : 5120, // odd-64B (81*64): FrameStyleSpecification (5072 B) & Sprite (5120 B)
            5696,                // exact prime-64B (89*64): Factorio 2.0 Surface::Chunk (5688 B, saves ~100 MiB!)
            6208,
            cfg_color ? 8256 : 8192, // odd-64B (129*64): 8192B CompactDeque (11.7 MiB)
            9792,                // 64*152B std::vector<FluidBox> (9728 B)
            12352,               // odd-64B (193*64): InventoryContainerType (12296 B, 14.0 MiB)
            cfg_color ? 16448 : 16384, // odd-64B (257*64): 16384B CompactDeque (12.5 MiB)
            19520,               // 128*152B std::vector<FluidBox> (19456 B)
            24640,
            32832                // odd-64B (513*64): 32768B CompactDeque (20.1 MiB)
        };

        uint32_t nraw = (uint32_t)(sizeof(raw_slots) / sizeof(raw_slots[0]));
        num_classes = 0;

        if (cfg_allow_8b) {
            class_8b = 0;
            class_slots[num_classes++] = 8;
        }

        // Deduplicate, apply optional 64B alignment / odd-64B anti-aliasing, and enforce strictly ascending order
        for (uint32_t i = 0; i < nraw; i++) {
            uint32_t s = raw_slots[i];
            if (cfg_align64 >= 2 && s >= 192U && (s & 63U) != 0) {
                s = (s + 63U) & ~63U;
            } else if (cfg_align64 >= 1 && s >= 240U && (s & 63U) != 0) {
                s = (s + 63U) & ~63U;
            }
            if (cfg_color && (s == 512U || s == 1024U || s == 2048U || s == 4096U)) {
                s += 64U;
            }
            if (cfg_odd64 >= 2 && s >= 256U && (s & 63U) == 0 && ((s >> 6) & 1U) == 0) {
                s += 64U;
            } else if (cfg_odd64 >= 1 && s >= 512U && (s & 63U) == 0 && ((s >> 6) & 1U) == 0) {
                s += 64U;
            }
            if (num_classes > 0 && s <= class_slots[num_classes - 1]) continue;
            class_slots[num_classes++] = s;
        }

        for (uint32_t c = 0; c < num_classes; c++) {
            nursery_arena[c] = (uint16_t)c;
            init_arena((uint16_t)c, (uint8_t)c, class_slots[c], 0, 1);
        }
        next_arena = (uint16_t)num_classes;

        // Auto-build invariant-safe 16B lookup table: class_slots[size_lut[q]] >= q * 16
        uint32_t cur_c = (class_8b == 0) ? 1U : 0U;
        size_lut[0] = (uint8_t)cur_c;
        for (uint32_t q = 1; q <= MAX_LUT_IDX; q++) {
            uint32_t max_req = q << 4;
            while (cur_c < num_classes && class_slots[cur_c] < max_req) {
                cur_c++;
            }
            size_lut[q] = (cur_c < num_classes) ? (uint8_t)cur_c : 0xFF;
        }

        pool_base = base;
        __atomic_store_n(&pool_size, mapped_sz, __ATOMIC_RELEASE);
        __atomic_store_n(&init_state, 2, __ATOMIC_RELEASE);
        int cfg_inherit       = env_flag("FA_INHERIT",       0);
        int cfg_inherit_stats = env_flag("FA_INHERIT_STATS", 0);
        if (target_proc) {
            if (!cfg_inherit)       unsetenv("LD_PRELOAD");
            if (!cfg_inherit_stats) unsetenv("FA_STATS");
        }
    } else {
        while (__atomic_load_n(&init_state, __ATOMIC_ACQUIRE) != 2) {
            __builtin_ia32_pause();
        }
    }
}

static void atfork_prepare(void) {
    futex_lock(&pgsp_rec_lock);
    futex_lock(&pc_lock);
    uint16_t n = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);
    atfork_arena_count = n;
    for (uint16_t i = 0; i < n; i++) {
        futex_lock(&arenas[i].lock);
    }
    futex_lock(&huge_lock);
    futex_lock(&pool_lock);
    futex_lock(&meta_lock);
    futex_lock(&os_lock);
}

static void atfork_parent(void) {
    futex_unlock(&os_lock);
    futex_unlock(&meta_lock);
    futex_unlock(&pool_lock);
    futex_unlock(&huge_lock);
    for (uint16_t i = atfork_arena_count; i > 0; i--) {
        futex_unlock(&arenas[i - 1U].lock);
    }
    futex_unlock(&pc_lock);
    futex_unlock(&pgsp_rec_lock);
}

static void atfork_child(void) {
    __atomic_store_n(&os_lock, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&meta_lock, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pool_lock, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&huge_lock, 0, __ATOMIC_RELEASE);
    for (uint16_t i = atfork_arena_count; i > 0; i--) {
        __atomic_store_n(&arenas[i - 1U].lock, 0, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&pc_lock, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pgsp_rec_lock, 0, __ATOMIC_RELEASE);
}

static size_t remap_range_2m(uintptr_t seg_start, uintptr_t seg_end, int prot) {
    const uintptr_t align_2m = 2ULL << 20;
    uintptr_t a_start = (seg_start + align_2m - 1ULL) & ~(align_2m - 1ULL);
    uintptr_t a_end   = seg_end & ~(align_2m - 1ULL);
    if (a_end <= a_start) return 0;

    uintptr_t self_pc = (uintptr_t)&remap_range_2m;
    if (self_pc >= a_start && self_pc < a_end) return 0;

    size_t len = (size_t)(a_end - a_start);
    void *tmp = mmap_2m_aligned(len, 1);
    if (!tmp) return 0;

    memcpy(tmp, (const void *)a_start, len);
    if (madvise(tmp, len, MADV_COLLAPSE) != 0) {
        if (cfg_stats) {
            static const char msg[] = "[FA] warn: MADV_COLLAPSE failed, keeping original segment mapping\n";
            fa_write_stderr(msg, sizeof(msg) - 1);
        }
        munmap(tmp, len);
        return 0;
    }
    if (mprotect(tmp, len, prot) != 0) {
        munmap(tmp, len);
        return 0;
    }
    void *m = mremap(tmp, len, len, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)a_start);
    if (m == MAP_FAILED) {
        munmap(tmp, len);
        return 0;
    }
    return len;
}

static void remap_exe_huge_segments(void) {
    if (!cfg_target_proc || cfg_huge_text <= 0) return;
    const Elf64_Phdr *phdr = (const Elf64_Phdr *)getauxval(AT_PHDR);
    unsigned long phnum = getauxval(AT_PHNUM);
    if (!phdr || phnum == 0) return;

    int found_bias = 0;
    for (unsigned long i = 0; i < phnum; i++) {
        if (phdr[i].p_type == PT_PHDR) {
            found_bias = 1;
            break;
        }
    }
    if (!found_bias) return;

    size_t total = 0;
    for (unsigned long i = 0; i < phnum; i++) {
        uintptr_t s = exe_load_bias + (uintptr_t)phdr[i].p_vaddr;
        uintptr_t e = s + (uintptr_t)phdr[i].p_memsz;
        if (phdr[i].p_type == PT_LOAD && (phdr[i].p_flags & (PF_R | PF_X)) == (PF_R | PF_X)) {
            int prot = PROT_READ | PROT_EXEC | ((phdr[i].p_flags & PF_W) ? PROT_WRITE : 0);
            total += remap_range_2m(s, e, prot);
        } else if (cfg_huge_text >= 2) {
            if (phdr[i].p_type == PT_LOAD && phdr[i].p_flags == PF_R) {
                total += remap_range_2m(s, e, PROT_READ);
            } else if (phdr[i].p_type == PT_GNU_RELRO) {
                total += remap_range_2m(s, e, PROT_READ);
            }
        }
    }
    huge_text_bytes = total;
}

typedef struct {
    uintptr_t vt;
    int32_t   delta;
    uint32_t  is_goocb;
} CbVtEntry;

#define CB_VT_CACHE_SIZE 128U
static __thread CbVtEntry cb_vt_cache[CB_VT_CACHE_SIZE] __attribute__((aligned(64)));

typedef void (*cb_update_fn)(void *, uint64_t, void *);
typedef void (*cb_finish_fn)(void *, size_t);

static inline int32_t cb_decode_thunk_delta(const uint8_t *fn) {
    if (!fn) return 0;
    int32_t delta = 0;
    const uint8_t *p = fn;
    // Skip optional endbr64 (f3 0f 1e fa)
    if (p[0] == 0xf3 && p[1] == 0x0f && p[2] == 0x1e && p[3] == 0xfa) {
        p += 4;
    }
    // Skip optional frame pointer setup: push %rbp; mov %rsp, %rbp
    int has_fp = 0;
    if (p[0] == 0x55 && p[1] == 0x48 && p[2] == 0x89 && p[3] == 0xe5) {
        p += 4;
        has_fp = 1;
    }
    if (p[0] == 0x48 && p[1] == 0x81 && p[2] == 0xc7) {
        memcpy(&delta, p + 3, 4);
        p += 7;
    } else if (p[0] == 0x48 && p[1] == 0x83 && p[2] == 0xc7) {
        delta = (int32_t)(int8_t)p[3];
        p += 4;
    } else if (p[0] == 0x48 && p[1] == 0x81 && p[2] == 0xef) {
        int32_t sub_v = 0;
        memcpy(&sub_v, p + 3, 4);
        if (sub_v == INT32_MIN) return 0;
        delta = -sub_v;
        p += 7;
    } else if (p[0] == 0x48 && p[1] == 0x83 && p[2] == 0xef) {
        delta = -(int32_t)(int8_t)p[3];
        p += 4;
    } else {
        return 0;
    }
    if (has_fp && (p[0] == 0x5d || p[0] == 0xc9)) {
        p++;
    }
    if (!(p[0] == 0xe9 || p[0] == 0xeb || (p[0] == 0xff && (p[1] & 0x38) == 0x20))) {
        return 0;
    }
    return delta;
}

static inline void cb_lookup_vt(CbVtEntry *vt_cache, uintptr_t vt,
                                int32_t *out_delta, uint32_t *out_goocb) {
    if (__builtin_expect(vt == 0, 0)) {
        *out_delta = 0;
        *out_goocb = 0;
        return;
    }
    uint32_t slot = (uint32_t)(hash64((uint64_t)vt) & (CB_VT_CACHE_SIZE - 1U));
    if (__builtin_expect(vt != 0 && vt_cache[slot].vt == vt, 1)) {
        *out_delta = vt_cache[slot].delta;
        *out_goocb = vt_cache[slot].is_goocb;
        return;
    }
    const uint8_t *fn = (const uint8_t *)((const uintptr_t *)vt)[1];
    int32_t delta = cb_decode_thunk_delta(fn);
    uint32_t is_goocb = (delta == -512) ? 1U : 0U;
    vt_cache[slot].vt       = vt;
    vt_cache[slot].delta    = delta;
    vt_cache[slot].is_goocb = is_goocb;
    *out_delta = delta;
    *out_goocb = is_goocb;
}

static inline void cb_stage1(CbVtEntry *vt_cache, void *const *begin, size_t start, size_t idx,
                             uint8_t **bases, uint8_t *flags, int is_nta) {
    uint8_t *p1 = (uint8_t *)begin[start + idx];
    uintptr_t vt1 = *(const uintptr_t *)p1;
    int32_t delta = 0;
    uint32_t is_goocb = 0;
    cb_lookup_vt(vt_cache, vt1, &delta, &is_goocb);
    uint8_t *b = p1 + delta;
    bases[idx] = b;
    flags[idx] = (uint8_t)is_goocb;
    if (is_nta) {
        if (is_goocb) {
            __builtin_prefetch(b + 0x00, 0, 0);
            __builtin_prefetch(b + 0x80, 0, 0);
            __builtin_prefetch(b + 0x100, 0, 0);
            __builtin_prefetch(b + 0x140, 0, 0);
            __builtin_prefetch(b + 0x180, 0, 0);
            __builtin_prefetch(b + 0x1c0, 0, 0);
        } else if (delta < 0) {
            __builtin_prefetch(b + 0x00, 0, 0);
            if (b + 0x80 < p1) __builtin_prefetch(b + 0x80, 0, 0);
            if (b + 0x100 < p1) __builtin_prefetch(b + 0x100, 0, 0);
        } else {
            __builtin_prefetch(b + 0x00, 0, 0);
            __builtin_prefetch(b + 0x40, 0, 0);
        }
    } else {
        if (is_goocb) {
            __builtin_prefetch(b + 0x00, 0, 3);
            __builtin_prefetch(b + 0x80, 0, 3);
            __builtin_prefetch(b + 0x100, 0, 3);
            __builtin_prefetch(b + 0x140, 0, 3);
            __builtin_prefetch(b + 0x180, 0, 3);
            __builtin_prefetch(b + 0x1c0, 0, 3);
        } else if (delta < 0) {
            __builtin_prefetch(b + 0x00, 0, 3);
            if (b + 0x80 < p1) __builtin_prefetch(b + 0x80, 0, 3);
            if (b + 0x100 < p1) __builtin_prefetch(b + 0x100, 0, 3);
        } else {
            __builtin_prefetch(b + 0x00, 0, 3);
            __builtin_prefetch(b + 0x40, 0, 3);
        }
    }
}

static inline void cb_stage2(size_t idx, uint8_t *const *bases, const uint8_t *flags) {
    if (__builtin_expect(flags[idx], 1)) {
        const uint8_t *b = bases[idx];
        __builtin_prefetch(*(const void *const *)(b + 0xb8), 0, 3);
        __builtin_prefetch(*(const void *const *)(b + 0x140), 0, 3);
    }
}

static void fa_cbm_update(void *cbm_ptr, uint32_t worker_idx) {
    uint8_t *cbm = (uint8_t *)cbm_ptr;
    void **begin = *(void ***)(cbm + 0x10);
    void **end   = *(void ***)(cbm + 0x18);
    size_t count = (size_t)(end - begin);
    uint64_t map_tick = *(uint64_t *)(cbm + 0x28);
    uint8_t *mt_out = *(uint8_t **)(cbm + 0x30) + (size_t)worker_idx * 0x38ULL;
    size_t *atomic_idx = (size_t *)(cbm + 0x80);
    cb_finish_fn finish_fn = (cb_finish_fn)(exe_load_bias + 0x26a6440ULL);

    const size_t batch = (size_t)cfg_cb_batch;
    const int mode = cfg_cb_opt;
    const int is_nta = (mode == 2);
    const size_t d1 = (size_t)cfg_cb_d1;
    const size_t d2 = (size_t)cfg_cb_d2;
    const size_t d3 = (size_t)cfg_cb_d3;

    uint8_t *bases[128];
    uint8_t  flags[128];
    CbVtEntry *vt_cache = cb_vt_cache;

    for (;;) {
        size_t start = __atomic_fetch_add(atomic_idx, batch, __ATOMIC_RELAXED);
        if (start >= count) {
            finish_fn(mt_out, start);
            return;
        }
        size_t stop = start + batch;
        if (stop > count) stop = count;
        size_t len = stop - start;

        if (mode == 3 || len <= d1) {
            for (size_t k = 0; k < len; k++) {
                void *p = begin[start + k];
                const uintptr_t *vt = *(const uintptr_t *const *)p;
                ((cb_update_fn)vt[1])(p, map_tick, mt_out);
            }
        } else {
            // Prologue: prime Stages 0, 1, 2 with exact pipeline spacing
            size_t p0 = d1 - d2;
            for (size_t j = 0; j < p0; j++) {
                __builtin_prefetch(begin[start + j], 0, 3);
            }
            size_t p1 = d2 - d3;
            for (size_t j = 0; j < p1; j++) {
                __builtin_prefetch(begin[start + j + p0], 0, 3);
                cb_stage1(vt_cache, begin, start, j, bases, flags, is_nta);
            }
            for (size_t j = 0; j < d3; j++) {
                __builtin_prefetch(begin[start + j + (d1 - d3)], 0, 3);
                cb_stage1(vt_cache, begin, start, j + p1, bases, flags, is_nta);
                cb_stage2(j, bases, flags);
            }

            // Steady-state: zero bounds checks
            size_t steady_end = len - d1;
            if (is_nta) {
                for (size_t k = 0; k < steady_end; k++) {
                    __builtin_prefetch(begin[start + k + d1], 0, 3);
                    cb_stage1(vt_cache, begin, start, k + d2, bases, flags, 1);
                    cb_stage2(k + d3, bases, flags);
                    void *p = begin[start + k];
                    const uintptr_t *vt = *(const uintptr_t *const *)p;
                    ((cb_update_fn)vt[1])(p, map_tick, mt_out);
                }
            } else {
                for (size_t k = 0; k < steady_end; k++) {
                    __builtin_prefetch(begin[start + k + d1], 0, 3);
                    cb_stage1(vt_cache, begin, start, k + d2, bases, flags, 0);
                    cb_stage2(k + d3, bases, flags);
                    void *p = begin[start + k];
                    const uintptr_t *vt = *(const uintptr_t *const *)p;
                    ((cb_update_fn)vt[1])(p, map_tick, mt_out);
                }
            }

            // Epilogue: drain remaining items
            for (size_t k = steady_end; k < len; k++) {
                if (k + d2 < len) cb_stage1(vt_cache, begin, start, k + d2, bases, flags, is_nta);
                if (k + d3 < len) cb_stage2(k + d3, bases, flags);
                void *p = begin[start + k];
                const uintptr_t *vt = *(const uintptr_t *const *)p;
                ((cb_update_fn)vt[1])(p, map_tick, mt_out);
            }
        }
        finish_fn(mt_out, start);
    }
}

static void install_cbm_detour(void) {
    if (!cfg_target_proc || cfg_cb_opt <= 0) return;
    if (strcmp(exe_build_id, "8e96f86fca72e243949cba5b637b309aee0c84dd") != 0) return;

    uint8_t *target = (uint8_t *)(exe_load_bias + 0x26a5aa0ULL);
    static const uint8_t expected[8] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56};
    if (memcmp(target, expected, sizeof(expected)) != 0) {
        if (cfg_stats) {
            static const char msg[] = "[FA] warn: cbm_update prologue mismatch, detour skipped\n";
            fa_write_stderr(msg, sizeof(msg) - 1);
        }
        return;
    }
    uintptr_t pg = (uintptr_t)target & ~4095ULL;
    size_t mlen = (((uintptr_t)target + 14ULL) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    if (mprotect((void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return;
    uint8_t stub[14] = {0xff, 0x25, 0, 0, 0, 0};
    uintptr_t dst = (uintptr_t)&fa_cbm_update;
    memcpy(stub + 6, &dst, 8);
    memcpy(target, stub, 14);
    __builtin___clear_cache((char *)target, (char *)(target + 14));
    mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
    cb_detour_active = 1;
}

// ============================================================================
// PGSP Pass-1 Observers & Profile Writer (Zero-malloc)
// ============================================================================
typedef void (*eol_update_fn)(void *, int, void *);
typedef void (*mgr_update_fn)(void *, uint32_t);

static eol_update_fn orig_eol_update;
static mgr_update_fn orig_cbm_update;
static mgr_update_fn orig_tlm_update;
static uint8_t      *pgsp_tramp_page;
static size_t        pgsp_tramp_off;

static inline int ptr_in_pool(const void *p, uintptr_t pbase, size_t psz) {
    return p && ((uintptr_t)p - pbase) < psz;
}

static inline int pgsp_sample_active_tick(uint32_t t) {
    return t >= (uint32_t)cfg_pgsp_start && t <= (uint32_t)cfg_pgsp_end &&
           ((t - (uint32_t)cfg_pgsp_start) % (uint32_t)cfg_pgsp_stride == 0U);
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

static void pgsp_record_ptr(const void *p, uint16_t sample_id) {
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
        if (rm == MAP_FAILED || hc == MAP_FAILED || ls == MAP_FAILED) {
            if (rm != MAP_FAILED) munmap(rm, (size_t)cap * sizeof(uint32_t));
            if (hc != MAP_FAILED) munmap(hc, (size_t)cap * sizeof(uint16_t));
            if (ls != MAP_FAILED) munmap(ls, (size_t)cap * sizeof(uint16_t));
            return;
        }
        memset(rm, 0xFF, (size_t)cap * sizeof(uint32_t));
        pgsp_rank_map[aid]    = rm;
        pgsp_hit_cnt[aid]     = hc;
        pgsp_last_sample[aid] = ls;
    }
    if (pgsp_rank_map[aid][ord] == 0xFFFFFFFFU) {
        pgsp_rank_map[aid][ord] = pgsp_rank_next[aid]++;
    }
    if (pgsp_last_sample[aid][ord] != sample_id) {
        pgsp_last_sample[aid][ord] = sample_id;
        uint16_t h = pgsp_hit_cnt[aid][ord];
        if (h < 65535U) h++;
        pgsp_hit_cnt[aid][ord] = h;
        if (h > pgsp_max_hits[aid]) pgsp_max_hits[aid] = h;
    }
}

static void hook_eol_update(void *arr, int flag, void *iter) {
    uint32_t t = __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) && pgsp_sample_active_tick(t)) {
        uint16_t sid = (uint16_t)(((t - (uint32_t)cfg_pgsp_start) / (uint32_t)cfg_pgsp_stride) + 1U);
        size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
        uintptr_t pbase = (uintptr_t)pool_base;
        const int do_ch = cfg_pgsp_children;
        futex_lock(&pgsp_rec_lock);
        // Pass 1: record primary active entity lists in exact traversal order
        for (size_t k = 0; k < 68U; k++) {
            uint8_t *sent = (uint8_t *)arr + k * 0x58ULL;
            void *node = *(void *const *)sent;
            size_t steps = 0;
            while (node && node != sent && steps < 4000000ULL) {
                if (!ptr_in_pool(node, pbase, psz)) break;
                pgsp_record_ptr(node, sid);
                node = *(void *const *)node;
                steps++;
            }
        }
        // Pass 2: record owned subobjects and passive targets without scrambling primary order
        if (do_ch) {
            static const uint8_t ch_kinds[] = { 2U, 5U, 8U, 20U, 54U, 63U };
            for (size_t ci = 0; ci < sizeof(ch_kinds) / sizeof(ch_kinds[0]); ci++) {
                size_t k = ch_kinds[ci];
                uint8_t *sent = (uint8_t *)arr + k * 0x58ULL;
                void *node = *(void *const *)sent;
                size_t steps = 0;
                while (node && node != sent && steps < 4000000ULL) {
                    if (!ptr_in_pool(node, pbase, psz)) break;
                    const uint8_t *ent = (const uint8_t *)node - 0xb8;
                    if (ptr_in_pool(ent, pbase, psz)) {
                        if (k == 2U) {
                            const void *es  = *(const void *const *)(ent + 0x258);
                            const void *cb  = *(const void *const *)(ent + 0x260);
                            const void *dt  = *(const void *const *)(ent + 0x1d0);
                            const void *pt  = *(const void *const *)(ent + 0x198);
                            const void *dtl = *(const void *const *)(ent + 0x1f8);
                            if (ptr_in_pool(es,  pbase, psz)) pgsp_record_ptr(es,  sid);
                            if (ptr_in_pool(cb,  pbase, psz)) pgsp_record_ptr(cb,  sid);
                            if (ptr_in_pool(dt,  pbase, psz)) pgsp_record_ptr(dt,  sid);
                            if (ptr_in_pool(pt,  pbase, psz)) pgsp_record_ptr(pt,  sid);
                            if (ptr_in_pool(dtl, pbase, psz)) pgsp_record_ptr(dtl, sid);
                        } else if (k == 5U || k == 8U) {
                            const void *es  = *(const void *const *)(ent + 0x1f0);
                            const void *ii  = *(const void *const *)(ent + 0x150);
                            const void *oi  = *(const void *const *)(ent + 0x178);
                            const void *dt  = *(const void *const *)(ent + 0x280);
                            const void *fb  = *(const void *const *)(ent + 0x2f0);
                            if (ptr_in_pool(es, pbase, psz)) pgsp_record_ptr(es, sid);
                            if (ptr_in_pool(ii, pbase, psz)) pgsp_record_ptr(ii, sid);
                            if (ptr_in_pool(oi, pbase, psz)) pgsp_record_ptr(oi, sid);
                            if (ptr_in_pool(dt, pbase, psz)) pgsp_record_ptr(dt, sid);
                            if (ptr_in_pool(fb, pbase, psz)) {
                                pgsp_record_ptr(fb, sid);
                                const void *fb_arr = *(const void *const *)fb;
                                if (ptr_in_pool(fb_arr, pbase, psz)) pgsp_record_ptr(fb_arr, sid);
                            }
                        } else if (k == 20U) {
                            const void *es = *(const void *const *)(ent + 0x1a0);
                            const void *sp = *(const void *const *)(ent + 0x108);
                            const void *ii = *(const void *const *)(ent + 0x128);
                            if (ptr_in_pool(es, pbase, psz)) pgsp_record_ptr(es, sid);
                            if (ptr_in_pool(sp, pbase, psz)) pgsp_record_ptr(sp, sid);
                            if (ptr_in_pool(ii, pbase, psz)) pgsp_record_ptr(ii, sid);
                        } else if (k == 54U) {
                            const void *es = *(const void *const *)(ent + 0xd8);
                            const void *cb = *(const void *const *)(ent + 0x150);
                            if (ptr_in_pool(es, pbase, psz)) pgsp_record_ptr(es, sid);
                            if (ptr_in_pool(cb, pbase, psz)) pgsp_record_ptr(cb, sid);
                        } else if (k == 63U) {
                            const void *es = *(const void *const *)(ent + 0x140);
                            if (ptr_in_pool(es, pbase, psz)) pgsp_record_ptr(es, sid);
                        }
                    }
                    node = *(void *const *)node;
                    steps++;
                }
            }
        }
        futex_unlock(&pgsp_rec_lock);
    }
    orig_eol_update(arr, flag, iter);
}

static void hook_cbm_record(void *cbm_ptr, uint32_t worker_idx) {
    if (worker_idx == 0U) {
        uint32_t t = __atomic_add_fetch(&pgsp_tick, 1U, __ATOMIC_RELEASE);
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
        if (__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) && pgsp_sample_active_tick(t)) {
            uint16_t sid = (uint16_t)(((t - (uint32_t)cfg_pgsp_start) / (uint32_t)cfg_pgsp_stride) + 1U);
            uint8_t *cbm = (uint8_t *)cbm_ptr;
            void *const *begin = *(void *const *const *)(cbm + 0x10);
            void *const *end   = *(void *const *const *)(cbm + 0x18);
            size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
            uintptr_t pbase = (uintptr_t)pool_base;
            const int do_ch = cfg_pgsp_children;
            futex_lock(&pgsp_rec_lock);
            for (void *const *p = begin; p < end; p++) {
                void *obj = *p;
                if (!ptr_in_pool(obj, pbase, psz)) continue;
                pgsp_record_ptr(obj, sid);
                if (do_ch) {
                    uintptr_t vt = *(const uintptr_t *)obj;
                    int32_t delta = 0;
                    uint32_t is_goocb = 0;
                    cb_lookup_vt(cb_vt_cache, vt, &delta, &is_goocb);
                    if (is_goocb) {
                        const uint8_t *cb = (const uint8_t *)obj - 512;
                        if (ptr_in_pool(cb, pbase, psz)) {
                            const uint8_t *red = *(const uint8_t *const *)(cb + 0xb8);
                            if (ptr_in_pool(red, pbase, psz)) {
                                pgsp_record_ptr(red, sid);
                                const void *rsig = *(const void *const *)(red + 0x10);
                                if (ptr_in_pool(rsig, pbase, psz)) pgsp_record_ptr(rsig, sid);
                            }
                            const uint8_t *grn = *(const uint8_t *const *)(cb + 0x140);
                            if (ptr_in_pool(grn, pbase, psz)) {
                                pgsp_record_ptr(grn, sid);
                                const void *gsig = *(const void *const *)(grn + 0x10);
                                if (ptr_in_pool(gsig, pbase, psz)) pgsp_record_ptr(gsig, sid);
                            }
                        }
                    }
                }
            }
            futex_unlock(&pgsp_rec_lock);
        }
    }
    orig_cbm_update(cbm_ptr, worker_idx);
}

static void hook_tlm_record(void *tlm_ptr, uint32_t worker_idx) {
    if (worker_idx == 0U) {
        uint32_t t = __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) && pgsp_sample_active_tick(t)) {
            uint16_t sid = (uint16_t)(((t - (uint32_t)cfg_pgsp_start) / (uint32_t)cfg_pgsp_stride) + 1U);
            uint8_t *tlm = (uint8_t *)tlm_ptr;
            void *const *gb = *(void *const *const *)(tlm + 0x28);
            void *const *ge = *(void *const *const *)(tlm + 0x30);
            size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
            uintptr_t pbase = (uintptr_t)pool_base;
            const int do_ch = cfg_pgsp_children;
            futex_lock(&pgsp_rec_lock);
            // Pass 1: record primary active TransportLine list order
            for (void *const *gp = gb; gp < ge; gp++) {
                uint8_t *grp = (uint8_t *)(*gp);
                if (!ptr_in_pool(grp, pbase, psz)) continue;
                uint8_t *sent = grp + 0x48;
                void *node = *(void *const *)sent;
                size_t steps = 0;
                while (node && node != sent && steps < 4000000ULL) {
                    if (!ptr_in_pool(node, pbase, psz)) break;
                    pgsp_record_ptr(node, sid);
                    node = *(void *const *)node;
                    steps++;
                }
            }
            // Pass 2: record owned CompactDeque, splitters, and passive neighbor lines
            if (do_ch) {
                for (void *const *gp = gb; gp < ge; gp++) {
                    uint8_t *grp = (uint8_t *)(*gp);
                    if (!ptr_in_pool(grp, pbase, psz)) continue;
                    uint8_t *sent = grp + 0x48;
                    void *node = *(void *const *)sent;
                    size_t steps = 0;
                    while (node && node != sent && steps < 4000000ULL) {
                        if (!ptr_in_pool(node, pbase, psz)) break;
                        const uint8_t *line = (const uint8_t *)node - 0x18;
                        if (ptr_in_pool(line, pbase, psz)) {
                            const void *deq  = *(const void *const *)(line + 0x50);
                            const void *outl = *(const void *const *)(line + 0x68);
                            const void *inl  = *(const void *const *)(line + 0x70);
                            const void *ospl = *(const void *const *)(line + 0x88);
                            const void *ispl = *(const void *const *)(line + 0x90);
                            if (ptr_in_pool(deq,  pbase, psz)) pgsp_record_ptr(deq,  sid);
                            if (ptr_in_pool(outl, pbase, psz)) pgsp_record_ptr(outl, sid);
                            if (ptr_in_pool(inl,  pbase, psz)) pgsp_record_ptr(inl,  sid);
                            if (ptr_in_pool(ospl, pbase, psz)) pgsp_record_ptr(ospl, sid);
                            if (ptr_in_pool(ispl, pbase, psz)) pgsp_record_ptr(ispl, sid);
                        }
                        node = *(void *const *)node;
                        steps++;
                    }
                }
            }
            futex_unlock(&pgsp_rec_lock);
        }
    }
    orig_tlm_update(tlm_ptr, worker_idx);
}

static int install_trampoline_17(uintptr_t target_addr, const uint8_t expected[17],
                                 void *hook_fn, void **out_orig) {
    uint8_t *target = (uint8_t *)target_addr;
    if (memcmp(target, expected, 17) != 0) return 0;
    if (!pgsp_tramp_page) {
        void *tp = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tp == MAP_FAILED) return 0;
        pgsp_tramp_page = (uint8_t *)tp;
        pgsp_tramp_off = 0;
    }
    if (pgsp_tramp_off + 64U > 4096U) return 0;
    uint8_t *tr = pgsp_tramp_page + pgsp_tramp_off;
    pgsp_tramp_off += 64U;

    memcpy(tr, target, 17);
    uint8_t back[14] = {0xff, 0x25, 0, 0, 0, 0};
    uintptr_t cont = target_addr + 17ULL;
    memcpy(back + 6, &cont, 8);
    memcpy(tr + 17, back, 14);
    __builtin___clear_cache((char *)tr, (char *)(tr + 31));

    uintptr_t pg = target_addr & ~4095ULL;
    size_t mlen = ((target_addr + 14ULL) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    if (mprotect((void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    uint8_t stub[14] = {0xff, 0x25, 0, 0, 0, 0};
    uintptr_t dst = (uintptr_t)hook_fn;
    memcpy(stub + 6, &dst, 8);
    memcpy(target, stub, 14);
    __builtin___clear_cache((char *)target, (char *)(target + 14));
    mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
    *out_orig = (void *)tr;
    return 1;
}

static void install_pgsp_hooks(void) {
    if (!pgsp_rec_active || !cfg_target_proc) return;
    if (strcmp(exe_build_id, "8e96f86fca72e243949cba5b637b309aee0c84dd") != 0) return;

    static const uint8_t exp_eol[17] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
        0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x28
    };
    static const uint8_t exp_mgr[17] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
        0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x18
    };
    int ok_eol = install_trampoline_17(exe_load_bias + 0x292ea30ULL, exp_eol,
                                       (void *)&hook_eol_update, (void **)&orig_eol_update);
    int ok_cbm = install_trampoline_17(exe_load_bias + 0x26a5aa0ULL, exp_mgr,
                                       (void *)&hook_cbm_record, (void **)&orig_cbm_update);
    int ok_tlm = install_trampoline_17(exe_load_bias + 0x26a7b00ULL, exp_mgr,
                                       (void *)&hook_tlm_record, (void **)&orig_tlm_update);
    if (cfg_stats) {
        char msg[128];
        int n = snprintf(msg, sizeof(msg), "[FA PGSP] hooks installed: eol=%d cbm=%d tlm=%d\n",
                         ok_eol, ok_cbm, ok_tlm);
        if (n > 0) fa_write_stderr(msg, (size_t)n);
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

// Caller holds pgsp_rec_lock
static void pgsp_write_profile_locked(void) {
    uint16_t na = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);

    uint32_t nent = 0;
    for (uint16_t a = 0; a < na; a++) {
        uint32_t rcnt = pgsp_rank_next[a];
        uint32_t snap = pgsp_rec_snap_ord[a];
        if (rcnt >= 64U && snap >= rcnt && pgsp_rank_map[a] && arena_sym_start[a] != 0) {
            nent++;
        }
    }

    char tmp_path[sizeof(cfg_pgsp_record_buf) + 32];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%d", cfg_pgsp_record, (int)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) return;
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;

    PgspFileHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = PGSP_MAGIC;
    hdr.version = PGSP_VERSION;
    hdr.num_entries = nent;
    hdr.reserved = 0;
    if (exe_build_id[0]) {
        size_t blen = strlen(exe_build_id);
        if (blen >= sizeof(hdr.build_id)) blen = sizeof(hdr.build_id) - 1U;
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

    uint32_t cur_off = (uint32_t)(sizeof(PgspFileHeader) + entries_bytes);
    uint32_t ei = 0;
    unsigned long long tot_hot = 0, tot_ranked = 0, tot_ords = 0;
    for (uint16_t a = 0; a < na; a++) {
        uint32_t rcnt = pgsp_rank_next[a];
        uint32_t snap = pgsp_rec_snap_ord[a];
        if (!(rcnt >= 64U && snap >= rcnt && pgsp_rank_map[a] && pgsp_hit_cnt[a] && arena_sym_start[a] != 0)) continue;
        uint16_t hot_thresh = (pgsp_max_hits[a] >= 2U) ? (uint16_t)(pgsp_max_hits[a] >> 1) : 1U;
        uint32_t hcnt = 0;
        const uint32_t *rm = pgsp_rank_map[a];
        const uint16_t *hc = pgsp_hit_cnt[a];
        for (uint32_t ord = 0; ord < snap; ord++) {
            if (rm[ord] != 0xFFFFFFFFU && hc[ord] >= hot_thresh) hcnt++;
        }
        ents[ei].sym_start  = arena_sym_start[a];
        ents[ei].slot_size  = arenas[a].slot_size;
        ents[ei].total_ord  = snap;
        ents[ei].hot_cnt    = hcnt;
        ents[ei].ranked_cnt = rcnt;
        ents[ei].data_off   = cur_off;
        cur_off += snap * (uint32_t)sizeof(uint32_t);
        tot_hot    += hcnt;
        tot_ranked += rcnt;
        tot_ords   += snap;
        ei++;
    }

    int write_err = 0;
    if (write_all(fd, &hdr, sizeof(hdr)) != 0) write_err = 1;
    if (!write_err && nent > 0) {
        if (write_all(fd, ents, entries_bytes) != 0) write_err = 1;
        for (uint16_t a = 0; !write_err && a < na; a++) {
            uint32_t rcnt = pgsp_rank_next[a];
            uint32_t snap = pgsp_rec_snap_ord[a];
            if (!(rcnt >= 64U && snap >= rcnt && pgsp_rank_map[a] && pgsp_hit_cnt[a] && arena_sym_start[a] != 0)) continue;
            uint16_t hot_thresh = (pgsp_max_hits[a] >= 2U) ? (uint16_t)(pgsp_max_hits[a] >> 1) : 1U;
            size_t tbytes = (size_t)snap * sizeof(uint32_t);
            size_t rbytes = (size_t)rcnt * sizeof(uint32_t);
            uint32_t *tmap = (uint32_t *)mmap(NULL, tbytes, PROT_READ | PROT_WRITE,
                                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            uint32_t *r2o  = (uint32_t *)mmap(NULL, rbytes, PROT_READ | PROT_WRITE,
                                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (tmap == MAP_FAILED || r2o == MAP_FAILED) {
                write_err = 1;
            } else {
                const uint32_t *rm = pgsp_rank_map[a];
                const uint16_t *hc = pgsp_hit_cnt[a];
                for (uint32_t ord = 0; ord < snap; ord++) {
                    uint32_t r = rm[ord];
                    if (r != 0xFFFFFFFFU && r < rcnt) r2o[r] = ord;
                }
                uint32_t slot = 0;
                for (uint32_t r = 0; r < rcnt; r++) {
                    uint32_t ord = r2o[r];
                    if (hc[ord] >= hot_thresh) tmap[ord] = slot++;
                }
                for (uint32_t r = 0; r < rcnt; r++) {
                    uint32_t ord = r2o[r];
                    if (hc[ord] < hot_thresh) tmap[ord] = slot++;
                }
                for (uint32_t ord = 0; ord < snap; ord++) {
                    if (rm[ord] == 0xFFFFFFFFU) tmap[ord] = slot++;
                }
                if (write_all(fd, tmap, tbytes) != 0) write_err = 1;
            }
            if (tmap != MAP_FAILED) munmap(tmap, tbytes);
            if (r2o != MAP_FAILED) munmap(r2o, rbytes);
        }
    }
    if (ents) munmap(ents, entries_bytes);
    if (close(fd) != 0) write_err = 1;
    if (write_err) {
        unlink(tmp_path);
        return;
    }
    if (rename(tmp_path, cfg_pgsp_record) != 0) {
        unlink(tmp_path);
        return;
    }

    char msg[320];
    int n = snprintf(msg, sizeof(msg),
        "[FA PGSP] recorded %u arenas (ticks %d..%d stride %d ch=%d), %llu hot / %llu active / %llu total objects -> %s\n",
        nent, cfg_pgsp_start, cfg_pgsp_end, cfg_pgsp_stride, cfg_pgsp_children,
        tot_hot, tot_ranked, tot_ords, cfg_pgsp_record);
    if (n > 0) fa_write_stderr(msg, (size_t)n);
}

static void pgsp_write_profile(void) {
    if (!pgsp_rec_active || !cfg_pgsp_record) return;
    futex_lock(&pgsp_rec_lock);
    pgsp_write_profile_locked();
    __atomic_store_n(&pgsp_rec_active, 0, __ATOMIC_RELEASE);
    pgsp_flush_retired_sord();
    futex_unlock(&pgsp_rec_lock);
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
    uint32_t min_p = (cfg_pgsp_cold_tier > 0 && pgsp_cold_start_page > 0 && si >= rs->hot_slabs)
                         ? pgsp_cold_start_page
                         : 0U;
    int32_t np = pool_alloc_pages_from(min_p, spages, NULL);
    if (np < 0) return PGSP_NO_SLAB;
    uint32_t pidx = (uint32_t)np;
    uint32_t full_w = nslots >> 6;
    uint32_t rem_b  = nslots & 63U;
    uint32_t nwords = full_w + (rem_b ? 1U : 0U);
    PageMeta *pm = &page_metas[pidx];
    uint64_t bm_cap = pm->bm ? pm->bm[-1] : 0ULL;
    if (!pm->bm || bm_cap < nwords) {
        uint64_t *old_raw = pm->bm ? (pm->bm - 1) : NULL;
        size_t bm_got = 0;
        uint64_t *raw = (uint64_t *)meta_alloc((size_t)(nwords + 1U) * sizeof(uint64_t), &bm_got);
        if (!raw) {
            pool_free_pages(pidx, spages);
            return PGSP_NO_SLAB;
        }
        raw[0] = (bm_got / sizeof(uint64_t)) - 1ULL;
        pm->bm = raw + 1;
        if (old_raw) meta_free(old_raw, (size_t)(bm_cap + 1ULL) * sizeof(uint64_t));
    }
    for (uint32_t w = 0; w < full_w; w++) pm->bm[w] = ~0ULL;
    if (rem_b) pm->bm[full_w] = (1ULL << rem_b) - 1ULL;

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

    uint32_t mask = (1U << (32U - rs->map_shift)) - 1U;
    uint32_t h = pgsp_map_hash(rs, pidx);
    while (rs->map_page[h] != PGSP_NO_SLAB && rs->map_page[h] != pidx) h = (h + 1U) & mask;
    rs->map_page[h] = pidx;
    rs->map_slab[h] = (uint16_t)si;
    rs->slab_pidx[si] = pidx;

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

static void pgsp_setup_replay_arena(uint16_t aid, uint64_t sym_start) {
    if (!pgsp_entries || sym_start == 0) return;
    Arena *a = &arenas[aid];
    const PgspArenaEntry *ent = pgsp_find_entry(sym_start, a->slot_size);
    if (!ent || ent->total_ord == 0) return;
    if (ent->data_off < sizeof(PgspFileHeader) || (ent->data_off & 3U) != 0U ||
        ent->data_off > pgsp_file_size) return;
    if ((size_t)ent->total_ord > (pgsp_file_size - (size_t)ent->data_off) / sizeof(uint32_t)) return;

    const uint32_t spages = 32U;
    size_t slab_bytes = (size_t)spages << PAGE_SHIFT;
    int want_ckb = (!a->no_color && cfg_color_kb > 0 && spages >= 8U);
    if (want_ckb && cfg_even_color) {
        uint32_t s = a->slot_size;
        int is_odd64 = (s >= 192U) && ((s & 63U) == 0) && (((s >> 6) & 1U) == 1U);
        if (is_odd64) want_ckb = 0;
    }
    size_t min_slack = want_ckb ? ((size_t)cfg_color_kb << 10) : 0ULL;
    size_t max_slack = (slab_bytes >> 4) & ~63ULL;
    if (min_slack > max_slack) min_slack = max_slack;
    uint32_t nslots = (uint32_t)((slab_bytes - min_slack) / a->slot_size);
    if (nslots == 0U) return;
    size_t tail_slack = slab_bytes - (size_t)nslots * a->slot_size;

    uint32_t nslabs = (ent->total_ord + nslots - 1U) / nslots;
    if (nslabs == 0U || nslabs > 2048U) return;

    const uint32_t *tslots = (const uint32_t *)(pgsp_file_base + ent->data_off);
    uint64_t max_slots = (uint64_t)nslabs * (uint64_t)nslots;
    size_t seen_bytes = (size_t)((max_slots + 63U) >> 6) * sizeof(uint64_t);
    uint64_t *seen = (uint64_t *)mmap(NULL, seen_bytes, PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (seen == MAP_FAILED) return;
    int bad = 0;
    for (uint32_t i = 0; i < ent->total_ord; i++) {
        uint32_t t = tslots[i];
        uint64_t bit = 1ULL << (t & 63U);
        if ((uint64_t)t >= max_slots || (seen[t >> 6] & bit)) {
            bad = 1;
            break;
        }
        seen[t >> 6] |= bit;
    }
    munmap(seen, seen_bytes);
    if (bad) return;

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

    rs->target_slot    = tslots;
    rs->nslabs         = nslabs;
    rs->slots_per_slab = nslots;
    rs->total_ord      = ent->total_ord;
    rs->cur_ord        = 0;
    rs->hot_slabs      = (ent->ranked_cnt + nslots - 1U) / nslots;
    rs->tail_slack     = (uint32_t)tail_slack;
    a->slabs_minted    = 5U;
    arena_pgsp[aid]    = rs;
    __atomic_store_n(&arena_pgsp_active[aid], 1U, __ATOMIC_RELEASE);
    __atomic_fetch_add(&pgsp_replay_matched, 1U, __ATOMIC_RELAXED);
}

typedef void (*eol_ent_update_fn)(void *);

static uint32_t fa_eol_inserter_loop(void *sent, void **iter_ptr) {
    eol_ent_update_fn upd = (eol_ent_update_fn)(exe_load_bias + 0x1c5b7b0ULL);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    const int is_nta = (cfg_eol_opt == 2);
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            const uint8_t *es1 = *(const uint8_t *const *)(e1 + 0x258);
            if (es1) {
                __builtin_prefetch(es1 + 0x00, 0, 3);
                __builtin_prefetch(es1 + 0x40, 0, 3);
            }
            const uint8_t *cb1 = *(const uint8_t *const *)(e1 + 0x260);
            if (cb1) __builtin_prefetch(cb1 + 0x1c0, 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x1d0), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x198), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x1f8), 0, 3);
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                if (is_nta) {
                    __builtin_prefetch(e2 + 0x040, 0, 0);
                    __builtin_prefetch(e2 + 0x140, 0, 0);
                    __builtin_prefetch(e2 + 0x180, 0, 0);
                    __builtin_prefetch(e2 + 0x1c0, 0, 0);
                    __builtin_prefetch(e2 + 0x240, 0, 0);
                    __builtin_prefetch(e2 + 0x280, 0, 0);
                } else {
                    __builtin_prefetch(e2 + 0x040, 0, 3);
                    __builtin_prefetch(e2 + 0x140, 0, 3);
                    __builtin_prefetch(e2 + 0x180, 0, 3);
                    __builtin_prefetch(e2 + 0x1c0, 0, 3);
                    __builtin_prefetch(e2 + 0x240, 0, 3);
                    __builtin_prefetch(e2 + 0x280, 0, 3);
                }
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                __builtin_prefetch(e1 + 0x180, 0, 3);
                __builtin_prefetch(e1 + 0x240, 0, 3);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_assembler_loop(void *sent, void **iter_ptr) {
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            const uint8_t *es1 = *(const uint8_t *const *)(e1 + 0x1f0);
            if (es1) {
                __builtin_prefetch(es1 + 0x00, 0, 3);
                __builtin_prefetch(es1 + 0x40, 0, 3);
            }
            __builtin_prefetch(*(const void *const *)(e1 + 0x150), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x178), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x2f0), 0, 3);
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x000, 0, 3);
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                __builtin_prefetch(e2 + 0x200, 0, 3);
                __builtin_prefetch(e2 + 0x240, 0, 3);
                __builtin_prefetch(e2 + 0x280, 0, 3);
                __builtin_prefetch(e2 + 0x2c0, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x000, 0, 3);
                __builtin_prefetch(e1 + 0x140, 0, 3);
                __builtin_prefetch(e1 + 0x240, 0, 3);
            }
        }
        uint8_t *ent = (uint8_t *)cur - 0xb8;
        const uintptr_t *vt = *(const uintptr_t *const *)ent;
        ((eol_ent_update_fn)vt[0x12d8 / 8])(ent);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_furnace_loop(void *sent, void **iter_ptr) {
    eol_ent_update_fn upd = (eol_ent_update_fn)(exe_load_bias + 0x25fd5b0ULL);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            const uint8_t *es1 = *(const uint8_t *const *)(e1 + 0x1f0);
            if (es1) {
                __builtin_prefetch(es1 + 0x00, 0, 3);
                __builtin_prefetch(es1 + 0x40, 0, 3);
            }
            __builtin_prefetch(*(const void *const *)(e1 + 0x150), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x178), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x2f0), 0, 3);
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x000, 0, 3);
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                __builtin_prefetch(e2 + 0x200, 0, 3);
                __builtin_prefetch(e2 + 0x240, 0, 3);
                __builtin_prefetch(e2 + 0x280, 0, 3);
                __builtin_prefetch(e2 + 0x2c0, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x000, 0, 3);
                __builtin_prefetch(e1 + 0x140, 0, 3);
                __builtin_prefetch(e1 + 0x240, 0, 3);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_lab_loop(void *sent, void **iter_ptr) {
    typedef uint8_t (*lab_perf_fn)(void *);
    typedef void (*upd_deact_fn)(void *, void *);
    typedef void (*es_upd_fn)(void *, void *, void *, int, int);
    lab_perf_fn perf = (lab_perf_fn)(exe_load_bias + 0x2640390ULL);
    upd_deact_fn deact = (upd_deact_fn)(exe_load_bias + 0x1722c30ULL);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            const uint8_t *es1 = *(const uint8_t *const *)(e1 + 0x1a0);
            if (es1) {
                __builtin_prefetch(es1 + 0x00, 0, 3);
                __builtin_prefetch(es1 + 0x40, 0, 3);
            }
            __builtin_prefetch(*(const void *const *)(e1 + 0x108), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x128), 0, 3);
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x100, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x180, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x0c0, 0, 3);
                __builtin_prefetch(e1 + 0x100, 0, 3);
                __builtin_prefetch(e1 + 0x180, 0, 3);
            }
        }
        uint8_t *ent = (uint8_t *)cur - 0xb8;
        uint8_t st = perf(ent);
        ((uint8_t *)cur)[0x4c] = st;
        if (st >= 2U) deact((uint8_t *)cur - 8, ent);
        uint8_t *es = *(uint8_t *const *)((uint8_t *)cur + 0xe8);
        if ((es[0x10] & 0xfbU) == 0U) {
            void *surf = *(void *const *)((uint8_t *)cur - 0x40);
            const uintptr_t *vt = *(const uintptr_t *const *)es;
            ((es_upd_fn)vt[0x78 / 8])(es, surf, ent, 1, 0);
        }
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_asteroid_loop(void *sent, void **iter_ptr) {
    eol_ent_update_fn upd = (eol_ent_update_fn)(exe_load_bias + 0x29421d0ULL);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x080, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) {
                    const uint8_t *e3 = (const uint8_t *)n3 - 0xb8;
                    __builtin_prefetch(n3, 0, 3);
                    __builtin_prefetch(e3 + 0x040, 0, 3);
                    __builtin_prefetch(e3 + 0x0c0, 0, 3);
                    void *n4 = *(void *const *)n3;
                    if (n4 != sent) __builtin_prefetch(n4, 0, 3);
                }
            } else {
                const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
                __builtin_prefetch(e1 + 0x040, 0, 3);
                __builtin_prefetch(e1 + 0x0c0, 0, 3);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_projectile_loop(void *sent, void **iter_ptr) {
    eol_ent_update_fn upd = (eol_ent_update_fn)(exe_load_bias + 0x295ed60ULL);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                // Projectile intrusive list node is at +0x88 (NOT +0xb8)
                const uint8_t *e2 = (const uint8_t *)n2 - 0x88;
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                __builtin_prefetch(e2 + 0x200, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                const uint8_t *e1 = (const uint8_t *)n1 - 0x88;
                __builtin_prefetch(e1 + 0x040, 0, 3);
                __builtin_prefetch(e1 + 0x1c0, 0, 3);
            }
        }
        upd((uint8_t *)cur - 0x88);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static int install_eol_loop_bridge(uintptr_t entry_addr, uintptr_t exit_addr, void *c_loop_fn) {
    static const uint8_t expected[9] = {0x49, 0x8b, 0x3e, 0x48, 0x89, 0x3b, 0x45, 0x31, 0xff};
    uint8_t *target = (uint8_t *)entry_addr;
    if (memcmp(target, expected, sizeof(expected)) != 0) return 0;
    if (!pgsp_tramp_page) {
        void *tp = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tp == MAP_FAILED) return 0;
        pgsp_tramp_page = (uint8_t *)tp;
        pgsp_tramp_off = 0;
    }
    if (pgsp_tramp_off + 64U > 4096U) return 0;
    uint8_t *br = pgsp_tramp_page + pgsp_tramp_off;
    pgsp_tramp_off += 64U;

    // mov %r14, %rdi; mov %rbx, %rsi; movabs $c_loop_fn, %rax; call *%rax; mov %eax, %r15d; jmp *0(%rip); .quad exit_addr
    size_t o = 0;
    br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xf7;
    br[o++] = 0x48; br[o++] = 0x89; br[o++] = 0xde;
    br[o++] = 0x48; br[o++] = 0xb8;
    uintptr_t fn = (uintptr_t)c_loop_fn;
    memcpy(br + o, &fn, 8); o += 8;
    br[o++] = 0xff; br[o++] = 0xd0;
    br[o++] = 0x41; br[o++] = 0x89; br[o++] = 0xc7;
    uint8_t back[14] = {0xff, 0x25, 0, 0, 0, 0};
    memcpy(back + 6, &exit_addr, 8);
    memcpy(br + o, back, 14); o += 14;
    __builtin___clear_cache((char *)br, (char *)(br + o));

    uintptr_t pg = entry_addr & ~4095ULL;
    size_t mlen = ((entry_addr + 14ULL) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    if (mprotect((void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    uint8_t stub[14] = {0xff, 0x25, 0, 0, 0, 0};
    uintptr_t dst = (uintptr_t)br;
    memcpy(stub + 6, &dst, 8);
    memcpy(target, stub, 14);
    __builtin___clear_cache((char *)target, (char *)(target + 14));
    mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
    return 1;
}

static int install_eol_lab_bridge(uintptr_t entry_addr, uintptr_t exit_addr, void *c_loop_fn) {
    // mov (%r15),%r14; mov %r14,(%rbx); xor %r12d,%r12d
    static const uint8_t expected[9] = {0x4d, 0x8b, 0x37, 0x4c, 0x89, 0x33, 0x45, 0x31, 0xe4};
    uint8_t *target = (uint8_t *)entry_addr;
    if (memcmp(target, expected, sizeof(expected)) != 0) return 0;
    if (!pgsp_tramp_page) {
        void *tp = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tp == MAP_FAILED) return 0;
        pgsp_tramp_page = (uint8_t *)tp;
        pgsp_tramp_off = 0;
    }
    if (pgsp_tramp_off + 64U > 4096U) return 0;
    uint8_t *br = pgsp_tramp_page + pgsp_tramp_off;
    pgsp_tramp_off += 64U;

    // mov %r15, %rdi; mov %rbx, %rsi; movabs $c_loop_fn, %rax; call *%rax; mov %eax, %r12d; jmp *0(%rip); .quad exit_addr
    size_t o = 0;
    br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xff;
    br[o++] = 0x48; br[o++] = 0x89; br[o++] = 0xde;
    br[o++] = 0x48; br[o++] = 0xb8;
    uintptr_t fn = (uintptr_t)c_loop_fn;
    memcpy(br + o, &fn, 8); o += 8;
    br[o++] = 0xff; br[o++] = 0xd0;
    br[o++] = 0x41; br[o++] = 0x89; br[o++] = 0xc4;
    uint8_t back[14] = {0xff, 0x25, 0, 0, 0, 0};
    memcpy(back + 6, &exit_addr, 8);
    memcpy(br + o, back, 14); o += 14;
    __builtin___clear_cache((char *)br, (char *)(br + o));

    uintptr_t pg = entry_addr & ~4095ULL;
    size_t mlen = ((entry_addr + 14ULL) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    if (mprotect((void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    uint8_t stub[14] = {0xff, 0x25, 0, 0, 0, 0};
    uintptr_t dst = (uintptr_t)br;
    memcpy(stub + 6, &dst, 8);
    memcpy(target, stub, 14);
    __builtin___clear_cache((char *)target, (char *)(target + 14));
    mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
    return 1;
}

static void install_eol_detours(void) {
    if (pgsp_rec_active || !cfg_target_proc || cfg_eol_opt <= 0) return;
    if (strcmp(exe_build_id, "8e96f86fca72e243949cba5b637b309aee0c84dd") != 0) return;
    int mask = (cfg_eol_mask > 0) ? cfg_eol_mask : 0x01;
    int ok = 0;
    if (mask & 0x01) {
        ok += install_eol_loop_bridge(exe_load_bias + 0x292ee12ULL, exe_load_bias + 0x292ee85ULL,
                                      (void *)&fa_eol_inserter_loop);
    }
    if (mask & 0x02) {
        ok += install_eol_loop_bridge(exe_load_bias + 0x292f273ULL, exe_load_bias + 0x292f2fbULL,
                                      (void *)&fa_eol_assembler_loop);
    }
    if (mask & 0x04) {
        ok += install_eol_loop_bridge(exe_load_bias + 0x292f720ULL, exe_load_bias + 0x292f7a3ULL,
                                      (void *)&fa_eol_furnace_loop);
    }
    if (mask & 0x08) {
        ok += install_eol_lab_bridge(exe_load_bias + 0x2930a0fULL, exe_load_bias + 0x2930ac4ULL,
                                     (void *)&fa_eol_lab_loop);
    }
    if (mask & 0x10) {
        ok += install_eol_loop_bridge(exe_load_bias + 0x2934af5ULL, exe_load_bias + 0x2934b37ULL,
                                      (void *)&fa_eol_asteroid_loop);
    }
    if (mask & 0x20) {
        ok += install_eol_loop_bridge(exe_load_bias + 0x2933865ULL, exe_load_bias + 0x29338c7ULL,
                                      (void *)&fa_eol_projectile_loop);
    }
    eol_detour_count = ok;
}

typedef void (*tl_upd_fn)(void *, uint64_t, uint32_t);

static void fa_tl_group_loop(void *sent, void **iter_ptr, uint64_t map_tick) {
    tl_upd_fn tl_upd = (tl_upd_fn)(exe_load_bias + 0x26a7d50ULL);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            const uint8_t *l1 = (const uint8_t *)n1 - 0x18;
            const uint8_t *deq1 = *(const uint8_t *const *)(l1 + 0x50);
            uint32_t cap1 = *(const uint32_t *)(l1 + 0x58);
            if (deq1 && cap1 > 0U) {
                uint32_t fidx1 = *(const uint32_t *)(l1 + 0x5c);
                __builtin_prefetch(deq1 + ((size_t)fidx1 << 5), 0, 3);
                uint32_t gidx1 = *(const uint32_t *)(l1 + 0x44);
                if (gidx1 != 0xFFFFFFFFU) {
                    uint32_t idx = fidx1 + gidx1;
                    if (idx >= cap1) idx -= cap1;
                    __builtin_prefetch(deq1 + ((size_t)idx << 5), 0, 3);
                }
            }
            __builtin_prefetch(*(const void *const *)(l1 + 0x68), 0, 3);
            __builtin_prefetch(*(const void *const *)(l1 + 0x70), 0, 3);
            __builtin_prefetch(*(const void *const *)(l1 + 0x88), 0, 3);
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                const uint8_t *l2 = (const uint8_t *)n2 - 0x18;
                __builtin_prefetch(l2 + 0x00, 0, 3);
                __builtin_prefetch(l2 + 0x40, 0, 3);
                __builtin_prefetch(l2 + 0x80, 0, 3);
                __builtin_prefetch(l2 + 0xc0, 0, 3);
                __builtin_prefetch(l2 + 0x100, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(l1 + 0x00, 0, 3);
                __builtin_prefetch(l1 + 0x40, 0, 3);
                __builtin_prefetch(l1 + 0x80, 0, 3);
            }
        }
        tl_upd((uint8_t *)cur - 0x18, map_tick, 0U);
        cur = *iter_ptr;
    }
}

static void install_tl_detour(void) {
    if (pgsp_rec_active || !cfg_target_proc || cfg_tl_opt <= 0) return;
    if (strcmp(exe_build_id, "8e96f86fca72e243949cba5b637b309aee0c84dd") != 0) return;
    static const uint8_t expected[14] = {
        0x49, 0x89, 0x45, 0x58, 0xeb, 0x12, 0x0f, 0x1f,
        0x40, 0x00, 0x48, 0x83, 0xc7, 0xe8
    };
    uintptr_t entry_addr = exe_load_bias + 0x26a7be6ULL;
    uintptr_t exit_addr  = exe_load_bias + 0x26a7b90ULL;
    uint8_t *target = (uint8_t *)entry_addr;
    if (memcmp(target, expected, sizeof(expected)) != 0) return;
    if (!pgsp_tramp_page) {
        void *tp = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tp == MAP_FAILED) return;
        pgsp_tramp_page = (uint8_t *)tp;
        pgsp_tramp_off = 0;
    }
    if (pgsp_tramp_off + 64U > 4096U) return;
    uint8_t *br = pgsp_tramp_page + pgsp_tramp_off;
    pgsp_tramp_off += 64U;

    // mov %r14,%rdi; lea 0x58(%r13),%rsi; mov %r15,%rdx; movabs $fa_tl_group_loop,%rax; call *%rax; jmp *0(%rip); .quad exit_addr
    size_t o = 0;
    br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xf7;
    br[o++] = 0x49; br[o++] = 0x8d; br[o++] = 0x75; br[o++] = 0x58;
    br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xfa;
    br[o++] = 0x48; br[o++] = 0xb8;
    uintptr_t fn = (uintptr_t)&fa_tl_group_loop;
    memcpy(br + o, &fn, 8); o += 8;
    br[o++] = 0xff; br[o++] = 0xd0;
    uint8_t back[14] = {0xff, 0x25, 0, 0, 0, 0};
    memcpy(back + 6, &exit_addr, 8);
    memcpy(br + o, back, 14); o += 14;
    __builtin___clear_cache((char *)br, (char *)(br + o));

    uintptr_t pg = entry_addr & ~4095ULL;
    size_t mlen = ((entry_addr + 14ULL) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    if (mprotect((void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return;
    uint8_t stub[14] = {0xff, 0x25, 0, 0, 0, 0};
    uintptr_t dst = (uintptr_t)br;
    memcpy(stub + 6, &dst, 8);
    memcpy(target, stub, 14);
    __builtin___clear_cache((char *)target, (char *)(target + 14));
    mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
    tl_detour_active = 1;
}

__attribute__((constructor))
static void on_load(void) {
    tls_is_main = 1;
    ensure_init();
    if (pgsp_rec_active) {
        install_pgsp_hooks();
    } else {
        install_cbm_detour();
        install_eol_detours();
        install_tl_detour();
    }
    remap_exe_huge_segments();
    if (cfg_wtls && pthread_key_create(&wtls_key, wtls_flush_thread) == 0) {
        __atomic_store_n(&wtls_key_ready, 1, __ATOMIC_RELEASE);
    }
    pthread_atfork(atfork_prepare, atfork_parent, atfork_child);
}

__attribute__((destructor))
static void on_exit_stats(void) {
    if ((uintptr_t)tls_wtls_ptr > 1ULL) {
        if (__atomic_load_n(&wtls_key_ready, __ATOMIC_ACQUIRE)) {
            pthread_setspecific(wtls_key, NULL);
        }
        wtls_flush_thread(tls_wtls_ptr);
    }
    if (pgsp_rec_active) {
        pgsp_write_profile();
    }
    if (!cfg_stats) return;
    if (pgsp_entries) {
        char pbuf[160];
        int pn = snprintf(pbuf, sizeof(pbuf),
            "[FA PGSP] replayed %u/%u arenas (completed=%u)\n",
            __atomic_load_n(&pgsp_replay_matched, __ATOMIC_RELAXED),
            pgsp_num_entries,
            __atomic_load_n(&pgsp_replay_done, __ATOMIC_RELAXED));
        if (pn > 0) fa_write_stderr(pbuf, (size_t)pn);
    }
    int is_1gb = __atomic_load_n(&pool_is_1gb, __ATOMIC_RELAXED);
    size_t hbytes = __atomic_load_n(&pool_huge_bytes, __ATOMIC_RELAXED);
    size_t psize = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    uint32_t ppeak = __atomic_load_n(&pool_peak_pages, __ATOMIC_RELAXED);
    uint32_t phw = __atomic_load_n(&pool_high_water, __ATOMIC_RELAXED);
    uint32_t phot = __atomic_load_n(&pool_hot_hw, __ATOMIC_RELAXED);
    uint32_t eff_cold = cold_start_page ? cold_start_page : pgsp_cold_start_page;
    uint32_t pcold = (eff_cold > 0 && phw > eff_cold) ? (phw - eff_cold) : 0U;
    size_t mbump = __atomic_load_n(&meta_bump, __ATOMIC_ACQUIRE);
    uint16_t na = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);

    char buf[2560];
    int pos = snprintf(buf, sizeof(buf),
        "\n[FA] huge: %.1f GiB (%s) / %.1f GiB virtual | peak-live: %.1f MiB | hot-hw: %.1f MiB | cold-hw: %.1f MiB | high-water: %.1f MiB | meta: %.1f MiB | arenas: %u/%u | wrap-misses: %u | "
        "flags: lazy=%d a64=%d odd64=%d pcsh=%d ckb=%d ecol=%d hyst=%d wtls=%d nf=%d sym=%d(%u funcs) symcat=%d tier=%d htext=%d(%.0fM) cb=%d(b=%d,%d/%d/%d,on=%d) eol=%d(on=%d) tl=%d(on=%d) pgcold=%d build=%s\n",
        (double)(is_1gb ? hbytes : psize) / (1024.0 * 1024.0 * 1024.0),
        is_1gb ? "1GiB hugetlb" : "2MiB THP",
        (double)psize / (1024.0 * 1024.0 * 1024.0),
        (double)ppeak * 0.0625,
        (double)phot * 0.0625,
        (double)pcold * 0.0625,
        (double)phw * 0.0625,
        (double)mbump / (1024.0 * 1024.0),
        na, MAX_ARENAS,
        __atomic_load_n(&stat_wrap_misses, __ATOMIC_RELAXED),
        cfg_lazy, cfg_align64, cfg_odd64, cfg_pc_shift, cfg_color_kb,
        cfg_even_color, cfg_recycle_hyst, cfg_wtls, cfg_next_fit,
        cfg_sym, sym_count, cfg_sym_cat, cfg_tier,
        cfg_huge_text, (double)huge_text_bytes / (1024.0 * 1024.0),
        cfg_cb_opt, cfg_cb_batch, cfg_cb_d1, cfg_cb_d2, cfg_cb_d3, cb_detour_active,
        cfg_eol_opt, eol_detour_count, cfg_tl_opt, tl_detour_active, cfg_pgsp_cold_tier,
        exe_build_id[0] ? exe_build_id : "none");
    if (pos > 0) fa_write_stderr(buf, (size_t)pos);

    // Category summary
    if (cfg_sym && sym_count > 0) {
        uint32_t cat_arenas[CAT_COUNT] = {0};
        uint32_t cat_sites[CAT_COUNT]  = {0};
        uint64_t cat_pk[CAT_COUNT]     = {0};
        uint64_t cat_lv[CAT_COUNT]     = {0};
        for (uint16_t a = 0; a < na; a++) {
            uint32_t pk = __atomic_load_n(&arenas[a].peak_pages, __ATOMIC_RELAXED);
            if (pk == 0) continue;
            uint8_t c = arena_cat[a];
            if (c >= CAT_COUNT) c = CAT_NONE;
            cat_arenas[c]++;
            cat_sites[c] += arena_site_count[a];
            cat_pk[c]    += pk;
            cat_lv[c]    += __atomic_load_n(&arenas[a].live_pages, __ATOMIC_RELAXED);
        }
        int printed_hdr = 0;
        for (int c = 1; c < CAT_COUNT; c++) {
            if (cat_pk[c] == 0) continue;
            if (!printed_hdr) {
                const char *hdr = "  [FA categories]\n";
                fa_write_stderr(hdr, strlen(hdr));
                printed_hdr = 1;
            }
            int n = snprintf(buf, sizeof(buf),
                "    %-18s | arenas=%3u sites=%3u | peak=%6.1f MiB (end=%5.1f MiB)\n",
                cat_names[c], cat_arenas[c], cat_sites[c],
                (double)cat_pk[c] * 0.0625, (double)cat_lv[c] * 0.0625);
            if (n > 0) fa_write_stderr(buf, (size_t)n);
        }
    }

    int max_show = (cfg_stats >= 2) ? 128 : 25;
    uint16_t top[128];
    int top_n = 0;
    for (uint16_t a = 0; a < na; a++) {
        uint32_t pk_pages = __atomic_load_n(&arenas[a].peak_pages, __ATOMIC_RELAXED);
        if (pk_pages == 0) continue;
        if (cfg_stats >= 2 && pk_pages < 4U) continue;
        int ins;
        if (top_n == max_show) {
            if (pk_pages <= __atomic_load_n(&arenas[top[max_show - 1]].peak_pages, __ATOMIC_RELAXED)) continue;
            ins = max_show - 1;
        } else {
            ins = top_n++;
        }
        while (ins > 0 && pk_pages > __atomic_load_n(&arenas[top[ins - 1]].peak_pages, __ATOMIC_RELAXED)) {
            top[ins] = top[ins - 1];
            ins--;
        }
        top[ins] = a;
    }
    for (int i = 0; i < top_n; i++) {
        Arena *a = &arenas[top[i]];
        double pk_mib   = (double)__atomic_load_n(&a->peak_pages, __ATOMIC_RELAXED) * 0.0625;
        double live_mib = (double)__atomic_load_n(&a->live_pages, __ATOMIC_RELAXED) * 0.0625;
        uintptr_t rel_pc = a->caller_pc;
        if (exe_load_bias && rel_pc >= exe_load_bias && rel_pc < exe_load_bias + (256ULL << 20)) {
            rel_pc -= exe_load_bias;
        }
        uint8_t c = arena_cat[top[i]];
        if (c >= CAT_COUNT) c = CAT_NONE;
        char sym_buf[96];
        sym_buf[0] = '\0';
        const char *sname = sym_name_at(arena_sym_off[top[i]]);
        if (sname) format_sym_name(sname, sym_buf, sizeof(sym_buf));
        int n = snprintf(buf, sizeof(buf),
            "  #%2d slot=%5u B | peak=%6.1f MiB (end=%5.1f MiB) | %s sites=%3u [%c %-14s] pc=0x%lx%s%s\n",
            i + 1, a->slot_size, pk_mib, live_mib,
            a->is_nursery ? "nursery" : "dedic  ",
            arena_site_count[top[i]],
            (arena_tier[top[i]] == TIER_COLD) ? 'C' : 'H',
            cat_names[c], (unsigned long)rel_pc,
            sym_buf[0] ? " " : "", sym_buf);
        if (n > 0) fa_write_stderr(buf, (size_t)n);
    }
}

// ============================================================================
// Call-Site Lookup & Automatic Promotion
// ============================================================================
static inline uint16_t lookup_or_promote_arena(int bclass, uintptr_t caller) {
    if (cfg_promote <= 0 || !pc_table) return nursery_arena[bclass];

    int use_sym = (cfg_sym && sym_count > 0);
    uintptr_t bucket_pc = use_sym ? caller : (cfg_pc_shift ? (caller >> cfg_pc_shift) : caller);
    uint64_t key = (((uint64_t)(uint32_t)(bclass + 1)) << 48) |
                   ((uint64_t)bucket_pc & 0x0000FFFFFFFFFFFFULL);
    uint64_t h64 = hash64(key);
    uint32_t tidx = (uint32_t)(h64 & (TLS_PC_CACHE_SIZE - 1));
    if (__builtin_expect(tls_pc_cache[tidx].key == key, 1)) {
        return tls_pc_cache[tidx].arena_id;
    }

    // Medium classes (> 1024 B) hold 8-64x more bytes per object, so promote 4x sooner
    uint32_t thresh = (class_slots[bclass] > 1024U)
                        ? ((uint32_t)cfg_promote >> 2)
                        : (uint32_t)cfg_promote;
    if (thresh < 2U) thresh = 2U;

    uint32_t idx = (uint32_t)(h64 & (PC_TABLE_SIZE - 1));
    int hit_counted = 0;

    // Fast lock-free read probe for already-registered sites
    for (uint32_t pr = 0; pr < 16; pr++) {
        uint64_t k = __atomic_load_n(&pc_table[idx].key, __ATOMIC_ACQUIRE);
        if (__builtin_expect(k == key, 1)) {
            uint16_t aid = __atomic_load_n(&pc_table[idx].arena_id, __ATOMIC_ACQUIRE);
            if (__builtin_expect(aid != 0xFFFFU, 1)) {
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = aid;
                return aid;
            }
            uint32_t h = __atomic_add_fetch(&pc_table[idx].hits, 1U, __ATOMIC_RELAXED);
            hit_counted = 1;
            if (__builtin_expect(h < thresh, 1)) return nursery_arena[bclass];
            break; // Ready to promote under pc_lock
        }
        if (k == 0) break;
        idx = (idx + 1U) & (PC_TABLE_SIZE - 1);
    }

    futex_lock(&pc_lock);
    idx = (uint32_t)(h64 & (PC_TABLE_SIZE - 1));
    for (uint32_t pr = 0; pr < 64; pr++) {
        uint64_t k = pc_table[idx].key;
        if (k == key) {
            if (pc_table[idx].arena_id != 0xFFFFU) {
                uint16_t aid = pc_table[idx].arena_id;
                futex_unlock(&pc_lock);
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = aid;
                return aid;
            }
            uint32_t h = hit_counted
                             ? __atomic_load_n(&pc_table[idx].hits, __ATOMIC_RELAXED)
                             : __atomic_add_fetch(&pc_table[idx].hits, 1U, __ATOMIC_RELAXED);
            if (h >= thresh) {
                uint16_t aid = 0xFFFFU;
                const SymEntry *se = use_sym ? sym_lookup(caller) : NULL;
                uint8_t disp_cat = CAT_NONE;
                uint8_t cat = CAT_NONE;
                uint8_t tier = TIER_HOT;
                uint64_t fkey = 0;

                if (se) {
                    const char *mangled = sym_name_at(se->name_off);
                    if (cfg_target_proc && mangled) {
                        disp_cat = sym_classify(mangled, class_slots[bclass]);
                        tier = sym_tier_classify(mangled);
                        if (cfg_sym_cat) cat = disp_cat;
                    }
                    if (cat != CAT_NONE) {
                        aid = cat_arena[cat][bclass];
                    } else {
                        fkey = (((uint64_t)(uint32_t)(bclass + 1)) << 48) |
                               (se->start & 0x0000FFFFFFFFFFFFULL);
                        aid = func_arena_find(fkey);
                    }
                }

                if (aid != 0xFFFFU) {
                    arena_site_count[aid]++;
                    __atomic_store_n(&pc_table[idx].arena_id, aid, __ATOMIC_RELEASE);
                    futex_unlock(&pc_lock);
                    tls_pc_cache[tidx].key = key;
                    tls_pc_cache[tidx].arena_id = aid;
                    return aid;
                }

                if (next_arena < MAX_ARENAS) {
                    aid = next_arena;
                    init_arena(aid, (uint8_t)bclass, class_slots[bclass], caller, 0);
                    if (se) {
                        arena_cat[aid]       = disp_cat;
                        arena_tier[aid]      = tier;
                        arena_sym_off[aid]   = se->name_off;
                        arena_sym_start[aid] = se->start;
                        if (cat != CAT_NONE) {
                            cat_arena[cat][bclass] = aid;
                        } else if (fkey != 0) {
                            func_arena_insert(fkey, aid);
                            if (pgsp_entries) {
                                pgsp_setup_replay_arena(aid, se->start);
                            }
                        }
                    }
                    __atomic_store_n(&next_arena, (uint16_t)(aid + 1U), __ATOMIC_RELEASE);
                    __atomic_store_n(&pc_table[idx].arena_id, aid, __ATOMIC_RELEASE);
                    futex_unlock(&pc_lock);
                    tls_pc_cache[tidx].key = key;
                    tls_pc_cache[tidx].arena_id = aid;
                    return aid;
                }
            }
            // If MAX_ARENAS exhausted, pin to nursery so we stop taking pc_lock
            if (next_arena >= MAX_ARENAS) {
                __atomic_store_n(&pc_table[idx].arena_id, nursery_arena[bclass], __ATOMIC_RELEASE);
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = nursery_arena[bclass];
            }
            futex_unlock(&pc_lock);
            return nursery_arena[bclass];
        }
        if (k == 0) {
            pc_table[idx].hits = 1U;
            pc_table[idx].arena_id = 0xFFFFU;
            __atomic_store_n(&pc_table[idx].key, key, __ATOMIC_RELEASE);
            futex_unlock(&pc_lock);
            return nursery_arena[bclass];
        }
        idx = (idx + 1U) & (PC_TABLE_SIZE - 1);
    }
    futex_unlock(&pc_lock);
    return nursery_arena[bclass];
}

static uint16_t get_or_init_aligned_arena(uint32_t ai) {
    uint16_t aid = __atomic_load_n(&aligned_arena_id[ai], __ATOMIC_ACQUIRE);
    if (__builtin_expect(aid != 0xFFFFU, 1)) return aid;

    futex_lock(&pc_lock);
    aid = aligned_arena_id[ai];
    if (aid == 0xFFFFU && next_arena < MAX_ARENAS) {
        aid = next_arena;
        init_arena(aid, 0xFF, 128U << ai, 0, 1);
        arenas[aid].min_slab_pages = 1U;
        arenas[aid].no_color = 1U;
        __atomic_store_n(&next_arena, (uint16_t)(aid + 1U), __ATOMIC_RELEASE);
        __atomic_store_n(&aligned_arena_id[ai], aid, __ATOMIC_RELEASE);
    }
    futex_unlock(&pc_lock);
    return aid;
}

// ============================================================================
// Slab, Multi-Page Span, and OS Fallback Allocators
// ============================================================================
static int os_table_ensure_cap(void) {
    if (os_table && (os_used + 1U) * 2U <= os_cap) return 1;
    uint32_t ncap;
    if (!os_table) {
        ncap = OS_INIT_CAP;
    } else if (os_count * 4U < os_cap) {
        ncap = os_cap; // purge tombstones without doubling
    } else {
        ncap = os_cap << 1;
        if (ncap <= os_cap) return 0;
    }
    size_t nbytes = (size_t)ncap * sizeof(OsAllocEntry);
    OsAllocEntry *nt = (OsAllocEntry *)mmap(NULL, nbytes, PROT_READ | PROT_WRITE,
                                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (nt == MAP_FAILED) return 0;

    if (os_table) {
        for (uint32_t i = 0; i < os_cap; i++) {
            void *up = os_table[i].user_ptr;
            if (up && up != OS_TOMBSTONE) {
                uint32_t start = (uint32_t)(hash64((uint64_t)(uintptr_t)up) & (ncap - 1U));
                for (uint32_t j = 0; j < ncap; j++) {
                    uint32_t idx = (start + j) & (ncap - 1U);
                    if (!nt[idx].user_ptr) {
                        nt[idx] = os_table[i];
                        break;
                    }
                }
            }
        }
        munmap(os_table, (size_t)os_cap * sizeof(OsAllocEntry));
    }
    os_table = nt;
    os_cap   = ncap;
    os_used  = os_count;
    return 1;
}

static void *os_fallback_alloc(size_t size, size_t align, int zero) {
    if (align < 4096ULL) align = 4096ULL;
    if (__builtin_expect(size > (1ULL << 46) || align > (1ULL << 30), 0)) {
        errno = ENOMEM;
        return NULL;
    }
    size_t total = size + align;
    void *raw = mmap(NULL, total, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) {
        errno = ENOMEM;
        return NULL;
    }
    uintptr_t up = ((uintptr_t)raw + align - 1ULL) & ~(align - 1ULL);
    size_t usable = total - (up - (uintptr_t)raw);

    futex_lock(&os_lock);
    if (!os_table_ensure_cap()) {
        futex_unlock(&os_lock);
        munmap(raw, total);
        errno = ENOMEM;
        return NULL;
    }
    uint32_t mask = os_cap - 1U;
    uint32_t start = (uint32_t)(hash64((uint64_t)up) & mask);
    uint32_t first_tomb = UINT32_MAX;
    uint32_t dst = UINT32_MAX;
    for (uint32_t i = 0; i < os_cap; i++) {
        uint32_t idx = (start + i) & mask;
        void *cur = os_table[idx].user_ptr;
        if (!cur) {
            dst = (first_tomb != UINT32_MAX) ? first_tomb : idx;
            break;
        }
        if (cur == OS_TOMBSTONE && first_tomb == UINT32_MAX) {
            first_tomb = idx;
        }
    }
    if (dst == UINT32_MAX) dst = first_tomb;
    if (dst == UINT32_MAX) {
        futex_unlock(&os_lock);
        munmap(raw, total);
        errno = ENOMEM;
        return NULL;
    }
    if (os_table[dst].user_ptr == NULL) os_used++;
    os_table[dst].base     = raw;
    os_table[dst].user_ptr = (void *)up;
    os_table[dst].map_size = total;
    os_table[dst].usable   = usable;
    __atomic_store_n(&os_count, os_count + 1U, __ATOMIC_RELEASE);
    futex_unlock(&os_lock);
    (void)zero; // fresh anonymous mmap is already zero-filled
    return (void *)up;
}

static int os_fallback_free(void *p) {
    if (__builtin_expect(p == OS_TOMBSTONE, 0)) return 0;
    if (__builtin_expect(__atomic_load_n(&os_count, __ATOMIC_ACQUIRE) == 0, 1)) return 0;
    futex_lock(&os_lock);
    if (!os_table || os_count == 0) {
        futex_unlock(&os_lock);
        return 0;
    }
    uint32_t mask = os_cap - 1U;
    uint32_t start = (uint32_t)(hash64((uint64_t)(uintptr_t)p) & mask);
    for (uint32_t i = 0; i < os_cap; i++) {
        uint32_t idx = (start + i) & mask;
        void *cur = os_table[idx].user_ptr;
        if (!cur) break;
        if (cur == p) {
            void *base = os_table[idx].base;
            size_t msz = os_table[idx].map_size;
            os_table[idx].user_ptr = OS_TOMBSTONE;
            os_table[idx].base     = NULL;
            __atomic_store_n(&os_count, os_count - 1U, __ATOMIC_RELEASE);
            futex_unlock(&os_lock);
            munmap(base, msz);
            return 1;
        }
    }
    futex_unlock(&os_lock);
    return 0;
}

static size_t os_fallback_usable(void *p) {
    if (__builtin_expect(p == OS_TOMBSTONE, 0)) return 0;
    if (__builtin_expect(__atomic_load_n(&os_count, __ATOMIC_ACQUIRE) == 0, 1)) return 0;
    futex_lock(&os_lock);
    if (!os_table || os_count == 0) {
        futex_unlock(&os_lock);
        return 0;
    }
    uint32_t mask = os_cap - 1U;
    uint32_t start = (uint32_t)(hash64((uint64_t)(uintptr_t)p) & mask);
    for (uint32_t i = 0; i < os_cap; i++) {
        uint32_t idx = (start + i) & mask;
        void *cur = os_table[idx].user_ptr;
        if (!cur) break;
        if (cur == p) {
            size_t u = os_table[idx].usable;
            futex_unlock(&os_lock);
            return u;
        }
    }
    futex_unlock(&os_lock);
    return 0;
}

static void *large_span_alloc(size_t size, size_t align, int zero, uintptr_t caller) {
    if (__builtin_expect(size > (1ULL << 46), 0)) {
        errno = ENOMEM;
        return NULL;
    }
    if (align > PAGE_SIZE) {
        return os_fallback_alloc(size, align, zero);
    }
    size_t aligned_req = (size + 63ULL) & ~63ULL;
    if (aligned_req == 0) aligned_req = 64ULL;
    size_t npages_sz = (aligned_req + PAGE_SIZE - 1ULL) >> PAGE_SHIFT;
    if (npages_sz == 0) npages_sz = 1ULL;
    if (npages_sz > (size_t)pool_total_pages) {
        return os_fallback_alloc(size, align, zero);
    }
    uint32_t npages = (uint32_t)npages_sz;

    uint32_t min_page = 0;
    if (cold_start_page > 0 && cfg_tier > 0 && cfg_sym && sym_count > 0 && caller != 0) {
        const SymEntry *se = sym_lookup(caller);
        if (se && sym_tier_classify(sym_name_at(se->name_off)) == TIER_COLD) {
            min_page = cold_start_page;
        }
    }
    int is_fresh = 0;
    int32_t start = pool_alloc_pages_from(min_page, npages, &is_fresh);
    if (__builtin_expect(start < 0, 0)) {
        return os_fallback_alloc(size, align, zero);
    }

    size_t span_bytes = (size_t)npages << PAGE_SHIFT;
    size_t slack = span_bytes - aligned_req;
    uint16_t bias = 0;
    // Color large arrays (e.g. 117.8 KiB FlowStatistics, 77.8 KiB std::vector<FluidBox>)
    // within free trailing page slack so element[0] spreads across all L1d/L2 sets!
    if (cfg_slack_col && align <= 64ULL && slack >= 64ULL) {
        uint32_t max_lines = (uint32_t)(slack >> 6);
        if (max_lines > 255U) max_lines = 255U;
        uint32_t seq = __atomic_fetch_add(&large_color_seq, 1U, __ATOMIC_RELAXED);
        bias = (uint16_t)(((seq * 37U) % (max_lines + 1U)) << 6);
    }

    PageMeta *pm = &page_metas[start];
    pm->head_page    = (uint32_t)start;
    pm->free_count   = npages;
    pm->base_bias    = bias;
    for (uint32_t k = 1; k < npages; k++) {
        page_metas[start + (int32_t)k].head_page = (uint32_t)start;
        __atomic_store_n(&page_metas[start + (int32_t)k].kind, KIND_LARGE_TAIL, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&pm->kind, KIND_LARGE_HEAD, __ATOMIC_RELEASE);

    void *p = pool_base + ((size_t)(uint32_t)start << PAGE_SHIFT) + bias;
    if (zero && !is_fresh) memset(p, 0, size);
    return p;
}

static void *arena_alloc(uint16_t aid, size_t req_size, int zero) {
    if (__builtin_expect(cfg_wtls && !tls_is_main &&
                         !__atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE) &&
                         !__atomic_load_n(&arena_pgsp_active[aid], __ATOMIC_ACQUIRE), 0)) {
        WtlsCache *wc = tls_wtls_ptr;
        if ((uintptr_t)wc > 1ULL) {
            WtlsBucket *bk = &wc->b[aid & (WTLS_BUCKETS - 1)];
            if (__builtin_expect(bk->count > 0 && bk->arena_id == aid, 1)) {
                void *p = bk->ptrs[--bk->count];
                if (zero) memset(p, 0, req_size);
                return p;
            }
        }
    }

    Arena *a = &arenas[aid];
    futex_lock(&a->lock);

    if (__builtin_expect(arena_pgsp_active[aid], 0)) {
        PgspReplay *rs = arena_pgsp[aid];
        uint32_t ord = rs->cur_ord;
        uint32_t tslot = rs->target_slot[ord];
        uint32_t si = tslot / rs->slots_per_slab;
        uint32_t sl = tslot % rs->slots_per_slab;
        if (__builtin_expect(si >= rs->nslabs || sl >= rs->slots_per_slab, 0)) {
            futex_unlock(&a->lock);
            abort();
        }
        uint32_t spidx = rs->slab_pidx[si];
        if (__builtin_expect(spidx == PGSP_NO_SLAB, 0)) {
            spidx = pgsp_replay_mint(a, aid, rs, si);
        }
        if (__builtin_expect(spidx == PGSP_NO_SLAB, 0)) {
            pgsp_replay_finish(a, aid);
        } else {
            rs->cur_ord = ord + 1U;
            rs->slab_pending[si]--;
            PageMeta *spm = &page_metas[spidx];
            spm->bm[sl >> 6] &= ~(1ULL << (sl & 63U));
            spm->free_count--;
            size_t ssz = a->slot_size;
            size_t bias = spm->base_bias;
            if (rs->cur_ord == rs->total_ord) pgsp_replay_finish(a, aid);
            futex_unlock(&a->lock);
            void *p = pool_base + ((size_t)spidx << PAGE_SHIFT) + bias + (size_t)sl * ssz;
            if (zero) memset(p, 0, req_size);
            return p;
        }
    }

    uint32_t pidx;
    if (__builtin_expect(a->avail_len == 0, 0)) {
        uint32_t spages = a->min_slab_pages;
        if (cfg_geom_slab > 0 && !a->is_nursery) {
            uint32_t max_p = (cfg_geom_slab >= 2) ? 32U : 16U;
            uint32_t shift = (a->slabs_minted < 5U) ? a->slabs_minted : 5U;
            spages <<= shift;
            if (spages > max_p) spages = max_p;
        }
        uint32_t min_p = (arena_tier[aid] == TIER_COLD) ? cold_start_page : 0U;
        int32_t np = pool_alloc_pages_from(min_p, spages, NULL);
        if (__builtin_expect(np < 0 && spages > a->min_slab_pages, 0)) {
            spages = a->min_slab_pages;
            np = pool_alloc_pages_from(min_p, spages, NULL);
        }
        if (__builtin_expect(np < 0, 0)) {
            futex_unlock(&a->lock);
            return os_fallback_alloc(req_size, 16, zero);
        }
        pidx = (uint32_t)np;
        size_t slab_bytes = (size_t)spages << PAGE_SHIFT;
        int want_ckb = (!a->no_color && cfg_color_kb > 0 && spages >= 8U);
        if (want_ckb && cfg_even_color) {
            // Odd-64B classes (>= 192 B) already sweep all L1d/L2 sets naturally;
            // only reserve coloring slack for even-64B / small classes (<= 160 B, 256 B, 384 B).
            uint32_t s = a->slot_size;
            int is_odd64 = (s >= 192U) && ((s & 63U) == 0) && (((s >> 6) & 1U) == 1U);
            if (is_odd64) want_ckb = 0;
        }
        size_t min_slack = want_ckb ? ((size_t)cfg_color_kb << 10) : 0ULL;
        size_t max_slack = (slab_bytes >> 4) & ~63ULL;
        if (min_slack > max_slack) min_slack = max_slack;

        uint32_t nslots = (uint32_t)((slab_bytes - min_slack) / a->slot_size);
        if (nslots == 0U) nslots = 1U;
        size_t tail_slack = slab_bytes - (size_t)nslots * a->slot_size;

        uint16_t bias = 0;
        if (!a->no_color && cfg_slack_col && tail_slack >= 64ULL) {
            uint32_t max_lines = (uint32_t)(tail_slack >> 6);
            if (max_lines > 1023U) max_lines = 1023U;
            uint32_t seq = a->color_seq++;
            bias = (uint16_t)(((seq * 29U) % (max_lines + 1U)) << 6);
        }

        uint32_t full_w = nslots >> 6;
        uint32_t rem_b  = nslots & 63U;
        uint32_t nwords = full_w + (rem_b ? 1U : 0U);

        PageMeta *pm = &page_metas[pidx];
        uint64_t bm_cap = pm->bm ? pm->bm[-1] : 0ULL;
        if (!pm->bm || bm_cap < nwords) {
            uint64_t *old_raw = pm->bm ? (pm->bm - 1) : NULL;
            size_t got_bytes = 0;
            uint64_t *raw = (uint64_t *)meta_alloc((size_t)(nwords + 1U) * sizeof(uint64_t), &got_bytes);
            if (__builtin_expect(!raw, 0)) {
                futex_unlock(&a->lock);
                pool_free_pages(pidx, spages);
                return os_fallback_alloc(req_size, 16, zero);
            }
            raw[0] = (got_bytes / sizeof(uint64_t)) - 1ULL;
            pm->bm = raw + 1;
            if (old_raw) {
                meta_free(old_raw, (size_t)(bm_cap + 1ULL) * sizeof(uint64_t));
            }
        }
        for (uint32_t i = 0; i < full_w; i++) pm->bm[i] = ~0ULL;
        if (rem_b) pm->bm[full_w] = (1ULL << rem_b) - 1ULL;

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

        arena_heap_push(a, pidx);
        if (a->slabs_minted < 5U) a->slabs_minted++;
        a->live_pages += spages;
        if (a->live_pages > a->peak_pages) a->peak_pages = a->live_pages;
        if (__builtin_expect(pgsp_rec_active && !a->is_nursery && pgsp_slab_ord != NULL, 0)) {
            uint32_t *old_sord = pgsp_slab_ord[pidx];
            if (old_sord && (((const PgspOrdHdr *)old_sord) - 1)->cap >= nslots) {
                memset(old_sord, 0xFF, (size_t)nslots * sizeof(uint32_t));
            } else {
                size_t new_bytes = sizeof(PgspOrdHdr) + (size_t)nslots * sizeof(uint32_t);
                uint8_t *nraw = (uint8_t *)mmap(NULL, new_bytes,
                                                PROT_READ | PROT_WRITE,
                                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (nraw != MAP_FAILED) {
                    PgspOrdHdr *nhdr = (PgspOrdHdr *)nraw;
                    nhdr->next_retired = NULL;
                    nhdr->map_bytes    = new_bytes;
                    nhdr->cap          = nslots;
                    nhdr->pad          = 0U;
                    uint32_t *nords = (uint32_t *)(nhdr + 1);
                    memset(nords, 0xFF, (size_t)nslots * sizeof(uint32_t));
                    __atomic_store_n(&pgsp_slab_ord[pidx], nords, __ATOMIC_RELEASE);
                    if (old_sord) pgsp_retire_sord(old_sord);
                } else {
                    __atomic_store_n(&pgsp_slab_ord[pidx], NULL, __ATOMIC_RELEASE);
                    if (old_sord) pgsp_retire_sord(old_sord);
                }
            }
        }
    } else {
        pidx = a->avail_heap[0];
        // Stay on the slab of the previous allocation while it has room.
        // cur_pidx is reset under the arena lock once that slab empties, so it is always ours
        if (cfg_next_fit && a->cur_pidx != 0xFFFFFFFFU) {
            PageMeta *cm = &page_metas[a->cur_pidx];
            if (cm->free_count > 0U) pidx = a->cur_pidx;
        }
    }

    PageMeta *pm = &page_metas[pidx];
    uint64_t *bm = pm->bm;
    uint32_t nw = (pm->num_slots + 63U) >> 6;
    uint32_t w, b;
    if (cfg_next_fit && pidx == a->cur_pidx) {
        // Continue after the previous slot and wrap around
        uint32_t s0 = a->cur_slot + 1U;
        if (s0 >= pm->num_slots) s0 = 0;
        w = s0 >> 6;
        uint64_t bits = bm[w] & (~0ULL << (s0 & 63U));
        uint32_t steps = 0;
        while (!bits) {
            if (__builtin_expect(++steps > nw, 0)) {
                futex_unlock(&a->lock);
                abort();
            }
            if (++w >= nw) w = 0;
            bits = bm[w];
        }
        b = (uint32_t)__builtin_ctzll(bits);
        bm[w] &= ~(1ULL << b);
        if (w == pm->hint_word && bm[w] == 0) pm->hint_word = (uint16_t)(w + 1U);
    } else {
        w = pm->hint_word;
        while (w < nw && bm[w] == 0) w++;
        if (__builtin_expect(w >= nw, 0)) {
            futex_unlock(&a->lock);
            abort();
        }
        uint64_t bits = bm[w];
        b = (uint32_t)__builtin_ctzll(bits);
        bm[w] = bits & (bits - 1ULL);
        pm->hint_word = (uint16_t)(bm[w] ? w : (w + 1U));
    }
    a->cur_pidx = pidx;
    a->cur_slot = (w << 6) + b;
    if (--pm->free_count == 0) {
        arena_heap_remove(a, pidx);
    }

    size_t ssz = a->slot_size;
    size_t bias = pm->base_bias;
    uint32_t slot = (w << 6) + b;
    if (__builtin_expect(pgsp_rec_active && !a->is_nursery && pgsp_slab_ord != NULL, 0)) {
        uint32_t *sord = pgsp_slab_ord[pidx];
        if (sord && slot < (((const PgspOrdHdr *)sord) - 1)->cap) {
            uint32_t ord = pgsp_rec_ord[aid]++;
            sord[slot] = ord;
        }
    }
    futex_unlock(&a->lock);

    void *p = pool_base + ((size_t)pidx << PAGE_SHIFT) + bias + (size_t)slot * ssz;
    if (zero) memset(p, 0, req_size);
    return p;
}

static inline int pick_base_class(size_t size) {
    if (__builtin_expect(size <= 32832ULL, 1)) {
        if (class_8b == 0 && size <= 8ULL) return 0;
        uint8_t c = size_lut[(size + 15ULL) >> 4];
        return (c == 0xFF) ? -1 : (int)c;
    }
    return -1;
}

static inline void *dispatch_alloc(size_t size, int zero, uintptr_t caller) {
    ensure_init();
    if (__builtin_expect(size > (1ULL << 46), 0)) { errno = ENOMEM; return NULL; }
    if (__builtin_expect(size == 0, 0)) size = 1;
    int bclass = pick_base_class(size);
    if (__builtin_expect(bclass < 0, 0)) {
        return large_span_alloc(size, 16, zero, caller);
    }
    uint16_t aid = lookup_or_promote_arena(bclass, caller);
    return arena_alloc(aid, size, zero);
}

static inline void *dispatch_aligned_alloc(size_t align, size_t size, uintptr_t caller) {
    ensure_init();
    if (__builtin_expect(align == 0 || (align & (align - 1ULL)) != 0 || align > (1ULL << 30), 0)) {
        errno = EINVAL;
        return NULL;
    }
    if (__builtin_expect(size > (1ULL << 46), 0)) { errno = ENOMEM; return NULL; }
    if (__builtin_expect(size == 0, 0)) size = 1;
    if (align <= 16ULL) {
        if (align > 8ULL && size <= 8ULL) size = 16ULL;
        return dispatch_alloc(size, 0, caller);
    }
    // Any slot_size that is a multiple of `align` (with align <= 64) is naturally aligned
    // because pool_base, PAGE_SIZE (64 KiB), and base_bias (64 B) are all >= 64B-aligned!
    if (align <= 64ULL && size <= 32832ULL) {
        size_t rsz = (size + align - 1ULL) & ~(align - 1ULL);
        int bclass = pick_base_class(rsz);
        while (bclass >= 0 && (uint32_t)bclass < num_classes) {
            if ((class_slots[bclass] & (align - 1ULL)) == 0) {
                uint16_t aid = lookup_or_promote_arena(bclass, caller);
                return arena_alloc(aid, size, 0);
            }
            bclass++;
        }
    }
    if (align > 64ULL && align <= 32768ULL && size <= 32768ULL) {
        size_t req = (size > align) ? size : align;
        if (req < 128ULL) req = 128ULL;
        uint32_t lg = 64U - (uint32_t)__builtin_clzll(req - 1ULL);
        uint32_t ai = (lg <= 7U) ? 0U : (lg - 7U);
        if (ai <= 8U) {
            uint16_t aid = get_or_init_aligned_arena(ai);
            if (aid != 0xFFFFU) {
                return arena_alloc(aid, size, 0);
            }
        }
    }
    return large_span_alloc(size, align, 0, caller);
}

static void arena_free_direct(uintptr_t off, uint32_t pidx, uint32_t head, PageMeta *pm) {
    uint16_t aid = __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE);
    if (__builtin_expect(aid >= MAX_ARENAS, 0)) abort();
    Arena *a = &arenas[aid];
    int recycle = 0;
    uint32_t spages = 0;

    futex_lock(&a->lock);
    uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
    if (__builtin_expect((pkind != KIND_SLAB_HEAD && pkind != KIND_SLAB_TAIL) ||
                         page_metas[pidx].head_page != head ||
                         __atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD ||
                         pm->arena_id != aid, 0)) {
        futex_unlock(&a->lock);
        abort();
    }
    spages = pm->slab_pages;
    uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
    if (__builtin_expect(off < slab_data_off, 0)) {
        futex_unlock(&a->lock);
        abort();
    }
    uintptr_t coff = off - slab_data_off;
    uint32_t slot = (uint32_t)(((uint64_t)coff * a->magic_mul) >> 40);
    if (__builtin_expect(slot >= pm->num_slots || (size_t)slot * a->slot_size != coff, 0)) {
        futex_unlock(&a->lock);
        abort();
    }
    uint32_t w = slot >> 6;
    uint32_t b = slot & 63U;
    uint64_t mask = 1ULL << b;
    if (__builtin_expect((pm->bm[w] & mask) != 0, 0)) {
        futex_unlock(&a->lock);
        abort();
    }
    pm->bm[w] |= mask;
    if (w < pm->hint_word) pm->hint_word = (uint16_t)w;
    uint32_t fc = ++pm->free_count;
    int pgsp_act = __atomic_load_n(&arena_pgsp_active[aid], __ATOMIC_RELAXED);
    if (pgsp_act) {
        if (fc == pm->num_slots) recycle = pgsp_replay_release(a, arena_pgsp[aid], head);
    } else {
        if (fc == 1U) {
            arena_heap_push(a, head);
        }
        // An empty slab restarts at slot 0, and a recycled one must not stay the cursor
        if (fc == pm->num_slots && a->cur_pidx == head) a->cur_pidx = 0xFFFFFFFFU;
        // Recycle completely empty slabs back to the lowest-address global page pool.
        // With cfg_recycle_hyst=1, retain a single initial slab of small scratch arenas
        // (peak_pages <= min_slab_pages) so 0->1->0 scratch arenas never thrash pool_lock + bitmap refills,
        // while arenas that grew larger still recycle 100% back to the pool.
        int can_recycle_last = cfg_full_recycle && !a->is_nursery && pm->num_slots >= 32U &&
                               (!cfg_recycle_hyst || a->peak_pages > a->min_slab_pages);
        if (fc == pm->num_slots && (a->avail_len > 1U || can_recycle_last)) {
            arena_heap_remove(a, head);
            a->live_pages -= spages;
            if (a->live_pages == 0) a->slabs_minted = 0;
            for (uint32_t k = 0; k < spages; k++) {
                __atomic_store_n(&page_metas[head + k].kind, KIND_FREE, __ATOMIC_RELEASE);
            }
            recycle = 1;
        }
    }
    futex_unlock(&a->lock);

    if (recycle) {
        pool_free_pages(head, spages);
    }
}

static inline void dispatch_free(void *p) {
    if (!p) return;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (__builtin_expect(off < psz, 1)) {
        uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
        uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
        if (__builtin_expect(pkind == KIND_SLAB_HEAD || pkind == KIND_SLAB_TAIL, 1)) {
            uint32_t head = page_metas[pidx].head_page;
            PageMeta *pm  = &page_metas[head];
            if (__builtin_expect(cfg_wtls && !tls_is_main, 0)) {
                if (__builtin_expect(__atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD, 0)) {
                    abort();
                }
                uint16_t aid = __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE);
                if (__builtin_expect(aid >= MAX_ARENAS, 0)) abort();
                if (__builtin_expect(!__atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE) &&
                                     !__atomic_load_n(&arena_pgsp_active[aid], __ATOMIC_ACQUIRE), 1)) {
                uint32_t ssz = arenas[aid].slot_size;
                if (ssz <= 8256U) {
                    WtlsCache *wc = wtls_get_or_init();
                    if (__builtin_expect(wc != NULL, 1)) {
                        uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
                        if (__builtin_expect(off < slab_data_off, 0)) {
                            abort();
                        }
                        uintptr_t coff = off - slab_data_off;
                        uint32_t slot = (uint32_t)(((uint64_t)coff * arenas[aid].magic_mul) >> 40);
                        if (__builtin_expect(slot >= pm->num_slots || (size_t)slot * ssz != coff, 0)) {
                            abort();
                        }
                        WtlsBucket *bk = &wc->b[aid & (WTLS_BUCKETS - 1)];
                        if (bk->count == 0) {
                            bk->arena_id = aid;
                            bk->ptrs[0] = p;
                            bk->count = 1;
                            return;
                        }
                        if (bk->arena_id == aid) {
                            for (uint16_t j = 0; j < bk->count; j++) {
                                if (__builtin_expect(bk->ptrs[j] == p, 0)) abort();
                            }
                            if (bk->count < WTLS_DEPTH) {
                                bk->ptrs[bk->count++] = p;
                                return;
                            }
                        }
                    }
                }
                }
            }
            arena_free_direct(off, pidx, head, pm);
            return;
        }

        if (pkind == KIND_LARGE_HEAD) {
            PageMeta *pm = &page_metas[pidx];
            uintptr_t expected_off = ((uintptr_t)pidx << PAGE_SHIFT) + pm->base_bias;
            if (__builtin_expect(off != expected_off, 0)) abort();
            pool_free_large(pidx);
            return;
        }
        abort();
    }
    (void)os_fallback_free(p);
}

static inline size_t query_usable_size(void *p) {
    if (!p) return 0;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (__builtin_expect(off < psz, 1)) {
        uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
        uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
        if (pkind == KIND_SLAB_HEAD || pkind == KIND_SLAB_TAIL) {
            uint32_t head = page_metas[pidx].head_page;
            PageMeta *pm  = &page_metas[head];
            if (__atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD) return 0;
            uint16_t aid = __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE);
            if (aid >= MAX_ARENAS) return 0;
            uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
            if (off < slab_data_off) return 0;
            uintptr_t coff = off - slab_data_off;
            Arena *a = &arenas[aid];
            uint32_t slot = (uint32_t)(((uint64_t)coff * a->magic_mul) >> 40);
            if (slot >= pm->num_slots || (size_t)slot * a->slot_size != coff) return 0;
            if (pm->bm && (__atomic_load_n(&pm->bm[slot >> 6], __ATOMIC_ACQUIRE) & (1ULL << (slot & 63U))) != 0) {
                return 0;
            }
            return a->slot_size;
        }
        if (pkind == KIND_LARGE_HEAD) {
            PageMeta *pm = &page_metas[pidx];
            uintptr_t expected_off = ((uintptr_t)pidx << PAGE_SHIFT) + pm->base_bias;
            if (off != expected_off) return 0;
            return ((size_t)pm->free_count << PAGE_SHIFT) - pm->base_bias;
        }
        return 0;
    }
    return os_fallback_usable(p);
}

// ============================================================================
// Exported C & C++ (Itanium ABI) Allocation Entry Points
// ============================================================================
FA_ENTRY_ATTR
void *malloc(size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_alloc(size, 0, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *calloc(size_t n, size_t size) {
    size_t total;
    if (__builtin_mul_overflow(n, size, &total)) {
        errno = ENOMEM;
        return NULL;
    }
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_alloc(total, 1, resolve_caller(fp));
}

void free(void *p) {
    dispatch_free(p);
}

void cfree(void *p) {
    dispatch_free(p);
}

size_t malloc_usable_size(void *p) {
    return query_usable_size(p);
}

int malloc_trim(size_t pad) {
    (void)pad;
    return 0;
}

int mallopt(int param, int value) {
    (void)param;
    (void)value;
    return 1;
}

__attribute__((noinline))
static void *realloc_impl(void *p, size_t size, uintptr_t caller) {
    if (!p) return dispatch_alloc(size, 0, caller);
    size_t cap = query_usable_size(p);
    if (__builtin_expect(cap == 0, 0)) abort();
    if (size == 0) {
        dispatch_free(p);
        return NULL;
    }
    if (size <= cap) return p;
    void *np = dispatch_alloc(size, 0, caller);
    if (np) {
        memcpy(np, p, cap);
        dispatch_free(p);
    }
    return np;
}

FA_ENTRY_ATTR
void *realloc(void *p, size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return realloc_impl(p, size, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *reallocarray(void *p, size_t n, size_t size) {
    size_t total;
    if (__builtin_mul_overflow(n, size, &total)) {
        errno = ENOMEM;
        return NULL;
    }
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return realloc_impl(p, total, resolve_caller(fp));
}

FA_ENTRY_ATTR
int posix_memalign(void **memptr, size_t align, size_t size) {
    if (align < sizeof(void *) || (align & (align - 1ULL)) != 0 || align > (1ULL << 30)) {
        return EINVAL;
    }
    int saved_errno = errno;
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    void *p = dispatch_aligned_alloc(align, size, resolve_caller(fp));
    errno = saved_errno;
    if (!p) return ENOMEM;
    *memptr = p;
    return 0;
}

FA_ENTRY_ATTR
void *aligned_alloc(size_t align, size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_aligned_alloc(align, size, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *memalign(size_t align, size_t size) {
    if (align < 1ULL) align = 1ULL;
    if ((align & (align - 1ULL)) != 0) {
        if (align > (1ULL << 30)) {
            errno = ENOMEM;
            return NULL;
        }
        align = 1ULL << (64U - (uint32_t)__builtin_clzll(align - 1ULL));
        if (align > (1ULL << 30)) {
            errno = ENOMEM;
            return NULL;
        }
    }
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_aligned_alloc(align, size, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *valloc(size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_aligned_alloc(4096ULL, size, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *pvalloc(size_t size) {
    if (__builtin_expect(size > SIZE_MAX - 4095ULL, 0)) {
        errno = ENOMEM;
        return NULL;
    }
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    size_t rsz = (size + 4095ULL) & ~4095ULL;
    return dispatch_aligned_alloc(4096ULL, rsz ? rsz : 4096ULL, resolve_caller(fp));
}

typedef void (*fa_new_handler_t)(void);
extern fa_new_handler_t _ZSt15get_new_handlerv(void) __attribute__((weak));
extern void _ZSt17__throw_bad_allocv(void) __attribute__((weak));

static void *cpp_new_alloc(size_t s, int has_align, size_t align, uintptr_t caller) {
    if (has_align && (align == 0 || (align & (align - 1ULL)) != 0 || align > (1ULL << 30))) {
        if (_ZSt17__throw_bad_allocv) _ZSt17__throw_bad_allocv();
        abort();
    }
    int saved_errno = errno;
    for (;;) {
        void *p = has_align ? dispatch_aligned_alloc(align, s, caller)
                            : dispatch_alloc(s, 0, caller);
        if (__builtin_expect(p != NULL, 1)) {
            errno = saved_errno;
            return p;
        }
        fa_new_handler_t nh = _ZSt15get_new_handlerv ? _ZSt15get_new_handlerv() : NULL;
        if (!nh) {
            if (_ZSt17__throw_bad_allocv) _ZSt17__throw_bad_allocv();
            abort();
        }
        nh();
    }
}

// C++ operator new / delete (for dynamically linked libstdc++ binaries)
void *_Znwm(size_t s) {
    return cpp_new_alloc(s, 0, 0, (uintptr_t)__builtin_return_address(0));
}
void *_Znam(size_t s) {
    return cpp_new_alloc(s, 0, 0, (uintptr_t)__builtin_return_address(0));
}
void *_ZnwmRKSt9nothrow_t(size_t s, void *nt) {
    (void)nt;
    return dispatch_alloc(s, 0, (uintptr_t)__builtin_return_address(0));
}
void *_ZnamRKSt9nothrow_t(size_t s, void *nt) {
    (void)nt;
    return dispatch_alloc(s, 0, (uintptr_t)__builtin_return_address(0));
}
void *_ZnwmSt11align_val_t(size_t s, size_t a) {
    return cpp_new_alloc(s, 1, a, (uintptr_t)__builtin_return_address(0));
}
void *_ZnamSt11align_val_t(size_t s, size_t a) {
    return cpp_new_alloc(s, 1, a, (uintptr_t)__builtin_return_address(0));
}
void *_ZnwmSt11align_val_tRKSt9nothrow_t(size_t s, size_t a, void *nt) {
    (void)nt;
    return dispatch_aligned_alloc(a, s, (uintptr_t)__builtin_return_address(0));
}
void *_ZnamSt11align_val_tRKSt9nothrow_t(size_t s, size_t a, void *nt) {
    (void)nt;
    return dispatch_aligned_alloc(a, s, (uintptr_t)__builtin_return_address(0));
}

void _ZdlPv(void *p)                                       { dispatch_free(p); }
void _ZdaPv(void *p)                                       { dispatch_free(p); }
void _ZdlPvm(void *p, size_t s)                            { (void)s; dispatch_free(p); }
void _ZdaPvm(void *p, size_t s)                            { (void)s; dispatch_free(p); }
void _ZdlPvRKSt9nothrow_t(void *p, void *nt)               { (void)nt; dispatch_free(p); }
void _ZdaPvRKSt9nothrow_t(void *p, void *nt)               { (void)nt; dispatch_free(p); }
void _ZdlPvSt11align_val_t(void *p, size_t a)              { (void)a; dispatch_free(p); }
void _ZdaPvSt11align_val_t(void *p, size_t a)              { (void)a; dispatch_free(p); }
void _ZdlPvmSt11align_val_t(void *p, size_t s, size_t a)   { (void)s; (void)a; dispatch_free(p); }
void _ZdaPvmSt11align_val_t(void *p, size_t s, size_t a)   { (void)s; (void)a; dispatch_free(p); }
void _ZdlPvSt11align_val_tRKSt9nothrow_t(void *p, size_t a, void *nt) { (void)a; (void)nt; dispatch_free(p); }
void _ZdaPvSt11align_val_tRKSt9nothrow_t(void *p, size_t a, void *nt) { (void)a; (void)nt; dispatch_free(p); }
