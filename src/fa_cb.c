// ============================================================================
// ControlBehaviorManager::update Batched AMAC Prefetch Detour (FA_CB_OPT)
// Kept alongside FA_SCOUT. Auto-discovered via .symtab & machine-code decode.
// Works across Factorio 2.0.x, 2.1.x, and future versions with matching shape.
// ============================================================================

#include <cpuid.h>

static int cb_has_prefetchw(void) {
    unsigned a, b, c, d;
    return __get_cpuid(0x80000001U, &a, &b, &c, &d) && (c & bit_PRFCHW);
}

static int cb_write_mask(int requested, int supported, uint32_t state_off) {
    if (!supported || requested < 0 || requested > (CB_WRITE_STATE | CB_WRITE_OUTPUT))
        return 0;
    return state_off ? requested : requested & CB_WRITE_OUTPUT;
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

static inline __attribute__((always_inline))
void cb_prefetch_body(const void *p, CbProfile profile) {
    if (profile == CB_FULL_T0) __builtin_prefetch(p, 0, 3);
    else if (profile == CB_FULL_T1 || profile == CB_COMPACT_T1 || profile == CB_COMPACT_T1_4)
        __builtin_prefetch(p, 0, 2);
    else __builtin_prefetch(p, 0, 0);
}

// A base need not be cache-line aligned. Precompute the surviving read
// targets for every possible alignment before publishing the write worker.
enum {
    CB_BASE = 1, CB_RED = 2, CB_GRN = 4, CB_100 = 8, CB_180 = 16, CB_1C0 = 32
};
static uint8_t cb_state_reads[64] __attribute__((aligned(64)));

static inline uint8_t cb_profile_reads(CbProfile profile) {
    const uint8_t compact = CB_BASE | CB_RED | CB_GRN;
    if (profile == CB_COMPACT_T1 || profile == CB_COMPACT_NTA) return compact;
    if (profile == CB_COMPACT_T1_4) return compact | CB_180;
    return compact | CB_100 | CB_180 | CB_1C0;
}

static void cb_build_read_masks(uint8_t masks[64], const FaCbmInfo *layout) {
    for (unsigned a = 0; a < 64; a++) {
        unsigned state_line = (a + layout->goocb_state_off) >> 6;
        unsigned red_line = (a + layout->goocb_red_off) >> 6;
        unsigned grn_line = (a + layout->goocb_grn_off) >> 6;
        masks[a] = (state_line != 0 ? CB_BASE : 0) |
                   (state_line != red_line ? CB_RED : 0) |
                   (state_line != grn_line && grn_line != red_line ? CB_GRN : 0) |
                   (state_line != (0x100 >> 6) ? CB_100 : 0) |
                   (state_line != (0x180 >> 6) ? CB_180 : 0) |
                   (state_line != (0x1c0 >> 6) ? CB_1C0 : 0);
    }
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
    uint8_t reads = cb_profile_reads(profile);
    if (write_state) reads &= cb_state_reads[(uintptr_t)b & 63U];
    else if (((uintptr_t)red >> 6) == ((uintptr_t)grn >> 6)) reads &= ~CB_GRN;

    if (reads & CB_BASE) cb_prefetch_body(b, profile);
    if (reads & CB_RED) cb_prefetch_body(red, profile);
    if (reads & CB_GRN) cb_prefetch_body(grn, profile);
    if (reads & CB_100) cb_prefetch_body(b + 0x100, profile);
    if (reads & CB_180) cb_prefetch_body(b + 0x180, profile);
    if (reads & CB_1C0) cb_prefetch_body(b + 0x1c0, profile);
    if (write_state) cb_prefetch_write(b + layout->goocb_state_off);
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
                       void *mt_out, CbProfile profile, int write_state) {
    // Stage 1 writes k+d2 before dispatch reads k. Keep strictly more
    // than d2 slots, including for custom distances up to batch-1 (127).
    const size_t mask = d2 < 32 ? 31 : 127;
    CbPending ring[128];
    uint8_t flags[128];

    for (size_t j = 0; j < d1 - d2; j++) {
        __builtin_prefetch(items[j], 0, 3);
    }
    for (size_t j = 0; j < d2 - d3; j++) {
        __builtin_prefetch(items[j + (d1 - d2)], 0, 3);
        cb_stage1(items[j], j & mask, ring, flags, last, layout, profile, write_state);
    }
    for (size_t j = 0; j < d3; j++) {
        __builtin_prefetch(items[j + (d1 - d3)], 0, 3);
        size_t idx = j + (d2 - d3);
        cb_stage1(items[idx], idx & mask, ring, flags, last, layout, profile, write_state);
        cb_stage2(j & mask, ring, flags, layout);
    }

    size_t steady_end = len - d1;
    for (size_t k = 0; k < steady_end; k++) {
        __builtin_prefetch(items[k + d1], 0, 3);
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
                        int write_state, int write_out) {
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
    if (write_out) cb_prefetch_write(mt_out);
    size_t *atomic_idx = (size_t *)(cbm + layout.atomic_off);
    cb_finish_fn finish_fn = (cb_finish_fn)layout.finish_addr;

    const size_t batch = (size_t)cfg_cb_batch;
    const size_t d1 = (size_t)cfg_cb_d1;
    const size_t d2 = (size_t)cfg_cb_d2;
    const size_t d3 = (size_t)cfg_cb_d3;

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
            cb_prefetch_batch(items, len, d1, d2, d3, &last, &layout, map_tick, mt_out, profile, write_state);
        }
        finish_fn(mt_out, start);
    }
}

// Only the selected entry is installed. Keep all profile decisions out of
// the worker loop, including the batch-only bypass.
#define CB_WORKER(name, profile, state, output)                                 \
    static void fa_cbm_update_##name(void *cbm, uint32_t worker) {             \
        fa_cbm_update_impl(cbm, worker, profile, state, output);                \
    }
#define CB_PROFILE_WORKERS(name, profile)                                      \
    CB_WORKER(name, profile, 0, cfg_cb_prefetchw & CB_WRITE_OUTPUT)            \
    CB_WORKER(name##_write, profile, 1, cfg_cb_prefetchw & CB_WRITE_OUTPUT)

CB_WORKER(batch_only, CB_BATCH_ONLY, 0, 0)
CB_WORKER(full_t0, CB_FULL_T0, 0, 0)
CB_PROFILE_WORKERS(full_nta, CB_FULL_NTA)
CB_PROFILE_WORKERS(compact_nta, CB_COMPACT_NTA)
CB_PROFILE_WORKERS(compact_t1, CB_COMPACT_T1)
CB_PROFILE_WORKERS(full_t1, CB_FULL_T1)
CB_PROFILE_WORKERS(compact_t1_4, CB_COMPACT_T1_4)
#undef CB_PROFILE_WORKERS
#undef CB_WORKER

static cb_worker_fn cb_select_update(void) {
    if (cfg_cb_opt == 3) return fa_cbm_update_batch_only;
    if (cfg_cb_opt != 2) return fa_cbm_update_full_t0;

    static const cb_worker_fn workers[][2] = {
        [CB_FULL_NTA]     = {fa_cbm_update_full_nta, fa_cbm_update_full_nta_write},
        [CB_COMPACT_NTA]  = {fa_cbm_update_compact_nta, fa_cbm_update_compact_nta_write},
        [CB_COMPACT_T1]   = {fa_cbm_update_compact_t1, fa_cbm_update_compact_t1_write},
        [CB_FULL_T1]      = {fa_cbm_update_full_t1, fa_cbm_update_full_t1_write},
        [CB_COMPACT_T1_4] = {fa_cbm_update_compact_t1_4, fa_cbm_update_compact_t1_4_write},
    };
    int state = !!(cfg_cb_prefetchw & CB_WRITE_STATE);
    if (state) cb_build_read_masks(cb_state_reads, &fa_cbm);
    return workers[cfg_cb_profile][state];
}

static void install_cbm_detour(void) {
    if (!cfg_target_proc || cfg_cb_opt <= 0) return;
    if (!fa_cbm.valid || !fa_cbm.finish_addr) return;
    if (install_detour_replace(fa_cbm.addr, fa_cbm.func_len, (void *)cb_select_update())) {
        cb_detour_active = 1;
    } else if (cfg_stats) {
        static const char msg[] = "[FA] warn: cbm_update prologue rejected, detour skipped\n";
        fa_write_stderr(msg, sizeof(msg) - 1);
    }
}
