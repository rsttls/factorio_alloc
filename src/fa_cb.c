// ============================================================================
// ControlBehaviorManager::update Batched AMAC Prefetch Detour (FA_CB_OPT)
// Kept alongside FA_SCOUT. Auto-discovered via .symtab & machine-code decode.
// Works across Factorio 2.0.x, 2.1.x, and future versions with matching shape.
// ============================================================================

#include <cpuid.h>

typedef enum { CB_FULL_T0, CB_FULL_NTA, CB_BATCH_ONLY } CbProfile;
static int cb_write_active, cb_early_active;

static int cb_has_prefetchw(void) {
    unsigned a, b, c, d;
    return __get_cpuid(0x80000001U, &a, &b, &c, &d) && (c & bit_PRFCHW);
}

static int cb_can_write_state(const FaCbmInfo *layout, int supported) {
    // Replace the final body hint only for the decoded state region.
    // A full line of separation also covers unaligned behavior bases.
    uint32_t state = layout->goocb_state_off;
    return supported && layout->goocb_valid && state >= 0x1c0 && state < 0x200 &&
           layout->goocb_red_off <= state - 64U && layout->goocb_grn_off <= state - 64U;
}

static inline void cb_prefetch_write(const void *p) {
    // The portable build can lower __builtin_prefetch(p, 1, 3) to a read.
    // Only the CPUID-gated paths may issue this instruction.
    __asm__ volatile ("prefetchw %0" : : "m"(*(const char *)p));
}

typedef void (*cb_update_fn)(void *, uint64_t, void *);
typedef void (*cb_worker_fn)(void *, uint32_t);
typedef void (*cb_finish_fn)(void *, size_t);

typedef struct {
    uintptr_t    vt;
    int32_t      delta;
    uint32_t     is_goocb;
    cb_update_fn real_fn;
    uint64_t     padding;
} CbVtEntry;

_Static_assert(sizeof(CbVtEntry) == 32, "two complete entries per cache line");

#define CB_VT_CACHE_SIZE 128U
static __thread CbVtEntry cb_vt_cache[CB_VT_CACHE_SIZE] __attribute__((aligned(64)));

// Share the cold thunk decoder across all specialized stage-1 loops.
static __attribute__((noinline)) int32_t cb_decode_thunk(const uint8_t *fn, uintptr_t *out_target) {
    if (out_target) *out_target = 0;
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
    if (p[0] == 0xe9) {
        if (out_target) {
            int32_t rel = 0;
            memcpy(&rel, p + 1, 4);
            *out_target = (uintptr_t)(p + 5 + (intptr_t)rel);
        }
    } else if (p[0] == 0xeb) {
        if (out_target) {
            int8_t rel = (int8_t)p[1];
            *out_target = (uintptr_t)(p + 2 + (intptr_t)rel);
        }
    } else if (p[0] == 0xff && (p[1] & 0x38) == 0x20) {
        if (out_target) *out_target = 0;
    } else {
        if (out_target) *out_target = 0;
        return 0;
    }
    return delta;
}

static inline int32_t cb_decode_thunk_delta(const uint8_t *fn) {
    return cb_decode_thunk(fn, NULL);
}

static inline size_t cb_vt_slot(uintptr_t vt) {
    return ((vt >> 5) ^ (vt >> 12)) & (CB_VT_CACHE_SIZE - 1U);
}

static inline CbVtEntry cb_lookup_vt(uintptr_t vt, const FaCbmInfo *layout) {
    if (__builtin_expect(vt == 0, 0)) return (CbVtEntry){0};
    CbVtEntry *entry = &cb_vt_cache[cb_vt_slot(vt)];
    if (__builtin_expect(entry->vt == vt, 1)) return *entry;

    const uint8_t *fn = (const uint8_t *)((const uintptr_t *)vt)[layout->vt_idx];
    uintptr_t target = 0;
    int32_t delta = cb_decode_thunk(fn, &target);
    *entry = (CbVtEntry){
        .vt = vt, .delta = delta,
        .is_goocb = layout->goocb_valid && delta == layout->goocb_delta,
        .real_fn = delta == 0 ? (cb_update_fn)fn : (cb_update_fn)target
    };
    return *entry;
}

typedef struct {
    uint8_t *base;
    cb_update_fn fn;
} CbPending;

typedef struct {
    uintptr_t pool, red_delta, wire_span;
    size_t valid_starts;
} CbLookahead;

static inline CbLookahead cb_lookahead(const FaCbmInfo *layout, uintptr_t pool, size_t bytes) {
    // The decoder guarantees red precedes green. Count the red addresses
    // that leave room through the last byte of the green pointer.
    uintptr_t span = layout->goocb_grn_off - layout->goocb_red_off;
    size_t need = span + sizeof(void *);
    return (CbLookahead){
        .pool = pool,
        .red_delta = (uintptr_t)(intptr_t)layout->goocb_delta + layout->goocb_red_off,
        .wire_span = span,
        .valid_starts = bytes < need ? 0 : bytes - need + 1,
    };
}

typedef struct {
    const void *red, *grn;
} CbWireHints;

// The predicted layout can be wrong. Use unsigned address arithmetic
// and redirect both hints to the behavior itself if either field falls outside.
static inline __attribute__((always_inline))
CbWireHints cb_early_targets(const void *p, const CbLookahead *early) {
    uintptr_t red = (uintptr_t)p + early->red_delta;
    uintptr_t grn = red + early->wire_span;
    // GCC can turn two ternaries back into a branch in the warm-up loop.
    // Share one unsigned comparison across both conditional moves.
    __asm__("cmp %[limit], %[off]\n\t"
            "cmovae %[item], %[red]\n\t"
            "cmovae %[item], %[grn]"
            : [red] "+&r"(red), [grn] "+r"(grn)
            : [off] "r"(red - early->pool), [limit] "rm"(early->valid_starts), [item] "r"(p)
            : "cc");
    return (CbWireHints){ (const void *)red, (const void *)grn };
}

static inline __attribute__((always_inline))
void cb_stage0(const void *p, const CbVtEntry *last, const CbLookahead *early) {
    __builtin_prefetch(p, 0, 3);
    if (early && __builtin_expect(last->is_goocb, 1)) {
        CbWireHints hints = cb_early_targets(p, early);
        __builtin_prefetch(hints.red, 0, 0);
        __builtin_prefetch(hints.grn, 0, 0);
    }
}

static inline __attribute__((always_inline))
void cb_prefetch_body(const void *p, CbProfile profile) {
    if (profile == CB_FULL_T0) __builtin_prefetch(p, 0, 3);
    else __builtin_prefetch(p, 0, 0);
}

static inline __attribute__((always_inline))
void cb_stage1(uint8_t *p, size_t slot, CbPending *ring, uint8_t *flags,
               CbVtEntry *last, const FaCbmInfo *layout, CbProfile profile, int write_state) {
    uintptr_t vt = *(const uintptr_t *)p;
    if (__builtin_expect(vt != last->vt, 0)) *last = cb_lookup_vt(vt, layout);
    uint8_t *b = p + last->delta;
    ring[slot] = (CbPending){ b, last->real_fn };
    flags[slot] = (uint8_t)last->is_goocb;

    if (!last->is_goocb) {
        cb_prefetch_body(b, profile);
        if (last->delta < 0) {
            if (last->delta < -0x80) cb_prefetch_body(b + 0x80, profile);
            if (last->delta < -0x100) cb_prefetch_body(b + 0x100, profile);
        } else {
            cb_prefetch_body(b + 0x40, profile);
        }
        return;
    }

    const uint8_t *red = b + layout->goocb_red_off;
    const uint8_t *grn = b + layout->goocb_grn_off;
    cb_prefetch_body(b, profile);
    cb_prefetch_body(red, profile);
    if (((uintptr_t)red >> 6) != ((uintptr_t)grn >> 6)) cb_prefetch_body(grn, profile);
    cb_prefetch_body(b + 0x100, profile);
    cb_prefetch_body(b + 0x180, profile);
    if (write_state) cb_prefetch_write(b + layout->goocb_state_off);
    else cb_prefetch_body(b + 0x1c0, profile);
}

static inline void cb_stage2(size_t slot, const CbPending *ring, const uint8_t *flags,
                             const FaCbmInfo *layout) {
    if (__builtin_expect(flags[slot], 1)) {
        const uint8_t *b = ring[slot].base;
        const void *red = *(const void *const *)(b + layout->goocb_red_off);
        const void *grn = *(const void *const *)(b + layout->goocb_grn_off);
        __builtin_prefetch(red ? red : b, 0, 3);
        __builtin_prefetch(grn ? grn : b, 0, 3);
    }
}

static inline void cb_dispatch(void *p, uint32_t vt_idx, uint64_t tick, void *out) {
    const uintptr_t *vt = *(const uintptr_t *const *)p;
    ((cb_update_fn)vt[vt_idx])(p, tick, out);
}

static inline void cb_run_pending(CbPending pending, void *const *items, size_t k,
                                  uint32_t vt_idx, uint64_t tick, void *out) {
    if (__builtin_expect(pending.fn != NULL, 1)) pending.fn(pending.base, tick, out);
    else cb_dispatch(items[k], vt_idx, tick, out);
}

// Each installed worker has one compile-time body profile.
// Keep the last vtable across batches, but only pending work needs ring slots.
static inline __attribute__((always_inline))
void cb_prefetch_batch(void *const *items, size_t len, size_t d1, size_t d2, size_t d3,
                       CbVtEntry *last, const FaCbmInfo *layout, uint64_t map_tick,
                       void *mt_out, CbProfile profile, int write_state, const CbLookahead *early) {
    // Stage 1 writes k+d2 before dispatch reads k. Keep strictly more
    // than d2 slots, including for custom distances up to batch-1 (127).
    const size_t mask = d2 < 32 ? 31 : 127;
    CbPending ring[128];
    uint8_t flags[128];

    for (size_t j = 0; j < d1 - d2; j++) {
        cb_stage0(items[j], last, early);
    }
    for (size_t j = 0; j < d2 - d3; j++) {
        cb_stage0(items[j + (d1 - d2)], last, early);
        cb_stage1(items[j], j & mask, ring, flags, last, layout, profile, write_state);
    }
    for (size_t j = 0; j < d3; j++) {
        cb_stage0(items[j + (d1 - d3)], last, early);
        size_t idx = j + (d2 - d3);
        cb_stage1(items[idx], idx & mask, ring, flags, last, layout, profile, write_state);
        cb_stage2(j & mask, ring, flags, layout);
    }

    size_t steady_end = len - d1;
    for (size_t k = 0; k < steady_end; k++) {
        cb_stage0(items[k + d1], last, early);
        cb_stage1(items[k + d2], (k + d2) & mask, ring, flags, last, layout, profile, write_state);
        cb_stage2((k + d3) & mask, ring, flags, layout);
        cb_run_pending(ring[k & mask], items, k, layout->vt_idx, map_tick, mt_out);
    }
    for (size_t k = steady_end; k < len; k++) {
        if (k + d2 < len)
            cb_stage1(items[k + d2], (k + d2) & mask, ring, flags, last, layout, profile, write_state);
        if (k + d3 < len) cb_stage2((k + d3) & mask, ring, flags, layout);
        cb_run_pending(ring[k & mask], items, k, layout->vt_idx, map_tick, mt_out);
    }
}

static inline __attribute__((always_inline))
void fa_cbm_update_impl(void *cbm_ptr, uint32_t worker_idx, CbProfile profile,
                        int write_state, int early) {
    if (__builtin_expect(worker_idx == 0U &&
                         __atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE), 0)) {
        pgsp_record_cbm_common(cbm_ptr);
    }
    // A worker uses one decoded layout across all indirect update calls.
    const FaCbmInfo layout = fa_cbm;
    uint8_t *cbm = (uint8_t *)cbm_ptr;
    void **begin = *(void ***)(cbm + layout.begin_off);
    void **end   = *(void ***)(cbm + layout.end_off);
    size_t count = (size_t)(end - begin);
    uint64_t map_tick = *(uint64_t *)(cbm + layout.tick_off);
    uint8_t *mt_out = *(uint8_t **)(cbm + layout.mt_out_off) + (size_t)worker_idx * layout.mt_stride;
    size_t *atomic_idx = (size_t *)(cbm + layout.atomic_off);
    cb_finish_fn finish_fn = (cb_finish_fn)layout.finish_addr;

    const size_t batch = (size_t)cfg_cb_batch;
    const size_t d1 = (size_t)cfg_cb_d1;
    const size_t d2 = (size_t)cfg_cb_d2;
    const size_t d3 = (size_t)cfg_cb_d3;

    CbLookahead lookahead;
    if (early) {
        size_t hw = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
        size_t size = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
        lookahead = cb_lookahead(&layout, (uintptr_t)pool_base, hw < size ? hw : size);
    }
    CbVtEntry last = {0};

    for (;;) {
        size_t start = __atomic_fetch_add(atomic_idx, batch, __ATOMIC_RELAXED);
        if (start >= count) {
            finish_fn(mt_out, start);
            return;
        }
        size_t len = count - start;
        if (len > batch) len = batch;
        void *const *items = begin + start;

        if (profile == CB_BATCH_ONLY || len <= d1) {
            for (size_t k = 0; k < len; k++) cb_dispatch(items[k], layout.vt_idx, map_tick, mt_out);
        } else {
            cb_prefetch_batch(items, len, d1, d2, d3, &last, &layout, map_tick,
                              mt_out, profile, write_state, early ? &lookahead : NULL);
        }
        finish_fn(mt_out, start);
    }
}

// Only the selected entry is installed. Keep all profile decisions out of
// the worker loop, including the batch-only bypass.
#define CB_WORKER(name, profile, state, early)                                 \
    static void fa_cbm_update_##name(void *cbm, uint32_t worker) {             \
        fa_cbm_update_impl(cbm, worker, profile, state, early);                \
    }
CB_WORKER(batch_only, CB_BATCH_ONLY, 0, 0)
CB_WORKER(full_t0, CB_FULL_T0, 0, 0)
CB_WORKER(full_nta, CB_FULL_NTA, 0, 0)
CB_WORKER(full_nta_write, CB_FULL_NTA, 1, 0)
CB_WORKER(full_nta_early, CB_FULL_NTA, 0, 1)
CB_WORKER(full_nta_early_write, CB_FULL_NTA, 1, 1)
#undef CB_WORKER

static cb_worker_fn cb_select_update(void) {
    if (cfg_cb_opt == 3) return fa_cbm_update_batch_only;
    if (cfg_cb_opt != 2) return fa_cbm_update_full_t0;
    int write = cfg_cb_prefetchw && cb_can_write_state(&fa_cbm, cb_has_prefetchw());
    if (cfg_cb_early && fa_cbm.goocb_valid && cfg_cb_d1 > cfg_cb_d2 && cfg_cb_batch > cfg_cb_d1)
        return write ? fa_cbm_update_full_nta_early_write : fa_cbm_update_full_nta_early;
    return write ? fa_cbm_update_full_nta_write : fa_cbm_update_full_nta;
}

static void install_cbm_detour(void) {
    if (!cfg_target_proc || cfg_cb_opt <= 0) return;
    if (!fa_cbm.valid || !fa_cbm.finish_addr) return;
    cb_worker_fn update = cb_select_update();
    if (install_detour_replace(fa_cbm.addr, fa_cbm.func_len, (void *)update)) {
        cb_write_active = update == fa_cbm_update_full_nta_write || update == fa_cbm_update_full_nta_early_write;
        cb_early_active = update == fa_cbm_update_full_nta_early || update == fa_cbm_update_full_nta_early_write;
        cb_detour_active = 1;
    } else if (cfg_stats) {
        static const char msg[] = "[FA] warn: cbm_update prologue rejected, detour skipped\n";
        fa_write_stderr(msg, sizeof(msg) - 1);
    }
}
