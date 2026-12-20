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

