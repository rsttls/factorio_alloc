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
#include <sys/syscall.h>
#include <linux/futex.h>
#include <linux/mman.h>

#ifndef MAP_HUGE_SHIFT
#define MAP_HUGE_SHIFT 26
#endif
#ifndef MAP_HUGE_1GB
#define MAP_HUGE_1GB (30 << MAP_HUGE_SHIFT)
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
//   single-slab recycle hysteresis (prevents 0->1->0 scratch pool_lock thrashing)
// - Lock-free per-arena TLS magazine for worker threads only (eliminates cross-core
//   spinlock bouncing during multi-threaded simulation while keeping main-thread
//   save-load spatial bitmap ordering 100% intact)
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
    uint32_t  slabs_minted;
    uint32_t  color_seq;
    uintptr_t caller_pc;
    uint8_t   base_class;
    uint8_t   min_slab_pages;
    uint8_t   is_nursery;
    uint8_t   no_color;
} Arena;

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
// (<= 8256 B) while keeping main-thread save-load lowest-address spatial bitmap
// ordering 100% intact. Uses an 8-byte initial-exec TLS pointer; table carved lazily.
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
static int            cfg_stats        = 0;
static int            init_state       = 0;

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
        void *hp = mmap(cur, slice_1g, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | MAP_HUGE_1GB | MAP_POPULATE | MAP_FIXED,
                        -1, 0);
        if (hp == MAP_FAILED) {
            __atomic_store_n(&pool_huge_failed, 1, __ATOMIC_RELAXED);
            void *rp = mmap(cur, slice_1g, PROT_READ | PROT_WRITE,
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

// Allocate `npages` contiguous 64 KiB pages at the lowest available physical offset
static int32_t pool_alloc_pages(uint32_t npages, int *is_fresh) {
    if (npages == 0 || npages > pool_total_pages) return -1;
    uint32_t alloc_p = 0;
    int fresh = 0;

    futex_lock(&pool_lock);

    if (npages == 1) {
        uint32_t l1_cnt = (pool_total_pages + 4095U) >> 12;
        for (uint32_t g = 0; g < l1_cnt; g++) {
            uint64_t l1 = page_bm_l1[g];
            if (!l1) continue;
            uint32_t w = (g << 6) + (uint32_t)__builtin_ctzll(l1);
            uint32_t b = (uint32_t)__builtin_ctzll(page_bm_l2[w]);
            uint32_t p = (w << 6) + b;
            if (p >= pool_total_pages) break;
            uint32_t prev_hw = pool_high_water;
            page_bm_clear_free(p);
            if (p + 1 > pool_high_water) pool_high_water = p + 1;
            pool_live_pages += 1U;
            if (pool_live_pages > pool_peak_pages) pool_peak_pages = pool_live_pages;
            alloc_p = p;
            fresh = (p >= prev_hw);
            futex_unlock(&pool_lock);
            goto got_pages;
        }
        futex_unlock(&pool_lock);
        return -1;
    }

    // Multi-page contiguous scan using L1 summary words and word-at-a-time run checks
    uint32_t limit = pool_total_pages;
    uint32_t p = 0;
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
            uint32_t prev_hw = pool_high_water;
            page_bm_clear_range(p, npages);
            if (p + npages > pool_high_water) pool_high_water = p + npages;
            pool_live_pages += npages;
            if (pool_live_pages > pool_peak_pages) pool_peak_pages = pool_live_pages;
            alloc_p = p;
            fresh = (p >= prev_hw);
            futex_unlock(&pool_lock);
            goto got_pages;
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
    a->color_seq      = (uint32_t)aid * 17U;
    a->caller_pc      = pc;
    a->base_class     = bclass;
    a->min_slab_pages = (slot_size <= 1024U) ? 1U : (uint8_t)MED_SLAB_PAGES;
    a->is_nursery     = is_nursery;
    a->no_color       = 0;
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
        cfg_stats        = target_proc ? env_flag("FA_STATS", 0) : 0;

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

        uint8_t *base = NULL;
        size_t mapped_sz = 0;
        if (target_proc) {
            static const uint64_t try_gb[] = { MAX_POOL_GB, 64ULL, 32ULL, 16ULL, 8ULL, 4ULL, 1ULL };
            size_t align_1g = 1ULL << 30;
            for (size_t i = 0; i < sizeof(try_gb) / sizeof(try_gb[0]); i++) {
                size_t total_sz = (size_t)try_gb[i] << 30;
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

        if (target_proc) {
            unsetenv("LD_PRELOAD");
        }
    } else {
        while (__atomic_load_n(&init_state, __ATOMIC_ACQUIRE) != 2) {
            __builtin_ia32_pause();
        }
    }
}

static void atfork_prepare(void) {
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
}

__attribute__((constructor))
static void on_load(void) {
    tls_is_main = 1;
    ensure_init();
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
    if (!cfg_stats) return;
    int is_1gb = __atomic_load_n(&pool_is_1gb, __ATOMIC_RELAXED);
    size_t hbytes = __atomic_load_n(&pool_huge_bytes, __ATOMIC_RELAXED);
    size_t psize = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    uint32_t ppeak = __atomic_load_n(&pool_peak_pages, __ATOMIC_RELAXED);
    uint32_t phw = __atomic_load_n(&pool_high_water, __ATOMIC_RELAXED);
    size_t mbump = __atomic_load_n(&meta_bump, __ATOMIC_ACQUIRE);
    uint16_t na = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);

    char buf[2560];
    int pos = snprintf(buf, sizeof(buf),
        "\n[FA] huge: %.1f GiB (%s) / %.1f GiB virtual | peak-live: %.1f MiB | high-water: %.1f MiB | meta: %.1f MiB | arenas: %u/%u | wrap-misses: %u | "
        "flags: lazy=%d a64=%d odd64=%d pcsh=%d ckb=%d ecol=%d hyst=%d wtls=%d\n",
        (double)(is_1gb ? hbytes : psize) / (1024.0 * 1024.0 * 1024.0),
        is_1gb ? "1GiB hugetlb" : "2MiB THP",
        (double)psize / (1024.0 * 1024.0 * 1024.0),
        (double)ppeak * 0.0625,
        (double)phw * 0.0625,
        (double)mbump / (1024.0 * 1024.0),
        na, MAX_ARENAS,
        __atomic_load_n(&stat_wrap_misses, __ATOMIC_RELAXED),
        cfg_lazy, cfg_align64, cfg_odd64, cfg_pc_shift, cfg_color_kb,
        cfg_even_color, cfg_recycle_hyst, cfg_wtls);

    uint16_t top[15];
    int top_n = 0;
    for (uint16_t a = 0; a < na; a++) {
        uint32_t pk_pages = __atomic_load_n(&arenas[a].peak_pages, __ATOMIC_RELAXED);
        if (pk_pages == 0) continue;
        int ins;
        if (top_n == 15) {
            if (pk_pages <= __atomic_load_n(&arenas[top[14]].peak_pages, __ATOMIC_RELAXED)) continue;
            ins = 14;
        } else {
            ins = top_n++;
        }
        while (ins > 0 && pk_pages > __atomic_load_n(&arenas[top[ins - 1]].peak_pages, __ATOMIC_RELAXED)) {
            top[ins] = top[ins - 1];
            ins--;
        }
        top[ins] = a;
    }
    for (int i = 0; i < top_n && pos < (int)sizeof(buf) - 120; i++) {
        Arena *a = &arenas[top[i]];
        double pk_mib   = (double)__atomic_load_n(&a->peak_pages, __ATOMIC_RELAXED) * 0.0625;
        double live_mib = (double)__atomic_load_n(&a->live_pages, __ATOMIC_RELAXED) * 0.0625;
        uintptr_t rel_pc = a->caller_pc;
        if (exe_load_bias && rel_pc >= exe_load_bias && rel_pc < exe_load_bias + (256ULL << 20)) {
            rel_pc -= exe_load_bias;
        }
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,
            "  #%2d slot=%5u B | peak=%6.1f MiB (end=%5.1f MiB) | %s pc=0x%lx\n",
            i + 1, a->slot_size, pk_mib, live_mib,
            a->is_nursery ? "nursery" : "dedic  ", (unsigned long)rel_pc);
    }
    if (pos > 0) (void)write(2, buf, (size_t)pos);
}

// ============================================================================
// Call-Site Lookup & Automatic Promotion
// ============================================================================
static inline uint16_t lookup_or_promote_arena(int bclass, uintptr_t caller) {
    if (cfg_promote <= 0 || !pc_table) return nursery_arena[bclass];

    uintptr_t bucket_pc = cfg_pc_shift ? (caller >> cfg_pc_shift) : caller;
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
            if (h >= thresh && next_arena < MAX_ARENAS) {
                uint16_t aid = next_arena;
                init_arena(aid, (uint8_t)bclass, class_slots[bclass], caller, 0);
                __atomic_store_n(&next_arena, (uint16_t)(aid + 1U), __ATOMIC_RELEASE);
                __atomic_store_n(&pc_table[idx].arena_id, aid, __ATOMIC_RELEASE);
                futex_unlock(&pc_lock);
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = aid;
                return aid;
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

static void *large_span_alloc(size_t size, size_t align, int zero) {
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

    int is_fresh = 0;
    int32_t start = pool_alloc_pages(npages, &is_fresh);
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
    if (__builtin_expect(cfg_wtls && !tls_is_main, 0)) {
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

    uint32_t pidx;
    if (__builtin_expect(a->avail_len == 0, 0)) {
        uint32_t spages = a->min_slab_pages;
        if (cfg_geom_slab > 0 && !a->is_nursery) {
            uint32_t max_p = (cfg_geom_slab >= 2) ? 32U : 16U;
            uint32_t shift = (a->slabs_minted < 5U) ? a->slabs_minted : 5U;
            spages <<= shift;
            if (spages > max_p) spages = max_p;
        }
        int32_t np = pool_alloc_pages(spages, NULL);
        if (__builtin_expect(np < 0 && spages > a->min_slab_pages, 0)) {
            spages = a->min_slab_pages;
            np = pool_alloc_pages(spages, NULL);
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
        a->slabs_minted++;
        a->live_pages += spages;
        if (a->live_pages > a->peak_pages) a->peak_pages = a->live_pages;
    } else {
        pidx = a->avail_heap[0];
    }

    PageMeta *pm = &page_metas[pidx];
    uint64_t *bm = pm->bm;
    uint32_t w = pm->hint_word;
    uint32_t nw = (pm->num_slots + 63U) >> 6;
    while (w < nw && bm[w] == 0) w++;
    if (__builtin_expect(w >= nw, 0)) {
        futex_unlock(&a->lock);
        abort();
    }
    uint64_t bits = bm[w];
    uint32_t b = (uint32_t)__builtin_ctzll(bits);
    bm[w] = bits & (bits - 1ULL);
    pm->hint_word = (uint16_t)(bm[w] ? w : (w + 1U));
    if (--pm->free_count == 0) {
        arena_heap_remove(a, pidx);
    }

    size_t ssz = a->slot_size;
    size_t bias = pm->base_bias;
    futex_unlock(&a->lock);

    uint32_t slot = (w << 6) + b;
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
        return large_span_alloc(size, 16, zero);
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
    return large_span_alloc(size, align, 0);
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
    if (fc == 1U) {
        arena_heap_push(a, head);
    }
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
__attribute__((noinline, optimize("no-omit-frame-pointer")))
void *malloc(size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_alloc(size, 0, resolve_caller(fp));
}

__attribute__((noinline, optimize("no-omit-frame-pointer")))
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

__attribute__((noinline, optimize("no-omit-frame-pointer")))
void *realloc(void *p, size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    uintptr_t caller = resolve_caller(fp);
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

__attribute__((noinline, optimize("no-omit-frame-pointer")))
void *reallocarray(void *p, size_t n, size_t size) {
    size_t total;
    if (__builtin_mul_overflow(n, size, &total)) {
        errno = ENOMEM;
        return NULL;
    }
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    uintptr_t caller = resolve_caller(fp);
    if (!p) return dispatch_alloc(total, 0, caller);
    size_t cap = query_usable_size(p);
    if (__builtin_expect(cap == 0, 0)) abort();
    if (total == 0) {
        dispatch_free(p);
        return NULL;
    }
    if (total <= cap) return p;
    void *np = dispatch_alloc(total, 0, caller);
    if (np) {
        memcpy(np, p, cap);
        dispatch_free(p);
    }
    return np;
}

__attribute__((noinline, optimize("no-omit-frame-pointer")))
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

__attribute__((noinline, optimize("no-omit-frame-pointer")))
void *aligned_alloc(size_t align, size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_aligned_alloc(align, size, resolve_caller(fp));
}

__attribute__((noinline, optimize("no-omit-frame-pointer")))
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

__attribute__((noinline, optimize("no-omit-frame-pointer")))
void *valloc(size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_aligned_alloc(4096ULL, size, resolve_caller(fp));
}

__attribute__((noinline, optimize("no-omit-frame-pointer")))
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
