// ============================================================================
// ControlBehaviorManager::update Batched AMAC Prefetch Detour (FA_CB_OPT)
// Auto-discovered via .symtab & machine-code decode.
// Works across Factorio 2.0.x, 2.1.x, and future versions with matching shape.
// ============================================================================

typedef enum { CB_FULL_T0, CB_FULL_NTA, CB_BATCH_ONLY } CbProfile;
static int cb_write_active;

static int cb_can_write_state(const FaCbmInfo *layout, int supported) {
    // Replace the final body hint only for the decoded state region.
    // A full line of separation also covers unaligned behavior bases.
    uint32_t state = layout->goocb_state_off;
    return supported && layout->goocb_valid && state >= 0x1c0 && state < 0x200 &&
           layout->goocb_red_off <= state - 64U && layout->goocb_grn_off <= state - 64U;
}

typedef void (*cb_update_fn)(void *, uint64_t, void *);
typedef void (*cb_worker_fn)(void *, uint32_t);
typedef void (*cb_finish_fn)(void *, size_t);

typedef struct {
    uintptr_t    vt;
    int32_t      delta;
    uint32_t     is_goocb;
    cb_update_fn real_fn;
    uint32_t     is_ins;
    uint32_t     padding;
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
    // A function that jumps with its frame still set up is not a thunk
    if (has_fp) {
        if (p[0] != 0x5d && p[0] != 0xc9) return 0;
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
    uint32_t is_goocb = (uint32_t)(layout->goocb_valid && delta == layout->goocb_delta);
    uint32_t is_ins = (uint32_t)(is_goocb && layout->ins_valid &&
                                 vt == layout->ins_vtable &&
                                 delta == layout->ins_delta &&
                                 target == layout->ins_upd_addr);
    *entry = (CbVtEntry){
        .vt = vt, .delta = delta,
        .is_goocb = is_goocb,
        .real_fn = delta == 0 ? (cb_update_fn)fn : (cb_update_fn)target,
        .is_ins = is_ins,
        .padding = 0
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
    else __builtin_prefetch(p, 0, 0);
}

static inline __attribute__((always_inline))
void cb_stage1(uint8_t *p, size_t slot, CbPending *ring, uint8_t *flags,
               CbVtEntry *last, const FaCbmInfo *layout, CbProfile profile, int write_state) {
    uintptr_t vt = *(const uintptr_t *)p;
    if (__builtin_expect(vt != last->vt, 0)) *last = cb_lookup_vt(vt, layout);
    uint8_t *b = p + last->delta;
    ring[slot] = (CbPending){ b, last->real_fn };
    flags[slot] = (uint8_t)(last->is_goocb | (last->is_ins << 1));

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
    if (write_state) fa_prefetch_write(b + layout->goocb_state_off);
    else cb_prefetch_body(b + 0x1c0, profile);
}

static inline void cb_stage2(size_t slot, const CbPending *ring, const uint8_t *flags,
                             const FaCbmInfo *layout) {
    if (__builtin_expect(flags[slot] != 0, 1)) {
        const uint8_t *b = ring[slot].base;
        const void *red = *(const void *const *)(b + layout->goocb_red_off);
        const void *grn = *(const void *const *)(b + layout->goocb_grn_off);
        __builtin_prefetch(red ? red : b, 0, 3);
        __builtin_prefetch(grn ? grn : b, 0, 3);
    }
}

// ============================================================================
// FA_CB_INS: Evaluate simple InserterControlBehavior controls once
// ============================================================================

#define CB_INS_OBJ_SIZE 568U

static inline uint32_t cb_ins_ld_u32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static inline int32_t cb_ins_ld_i32(const uint8_t *p) {
    int32_t v;
    memcpy(&v, p, 4);
    return v;
}

static inline uint64_t cb_ins_ld_u64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}

static inline const uint8_t *cb_ins_ld_ptr(const uint8_t *p) {
    const uint8_t *v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline int cb_ins_eval_cmp(uint8_t op, int32_t x, int32_t rhs) {
    switch (op) {
    case CB_CMP_GT: return x > rhs;
    case CB_CMP_LT: return x < rhs;
    case CB_CMP_EQ: return x == rhs;
    case CB_CMP_GE: return x >= rhs;
    case CB_CMP_LE: return x <= rhs;
    case CB_CMP_NE: return x != rhs;
    default:        return -1;
    }
}

static inline int cb_ins_lookup_any(const uint8_t *a, const uint8_t *z, uint32_t key,
                                    int32_t *out_val) {
    if (a == z) {
        *out_val = 0;
        return 1;
    }
    uintptr_t ua = (uintptr_t)a;
    uintptr_t uz = (uintptr_t)z;
    if (uz < ua) return 0;
    uintptr_t span = uz - ua;
    if ((span & 7U) != 0U) return 0;
    size_t n = (size_t)(span >> 3);
    const uint8_t *cur = a;
    if (n < 10U) {
        while (cur != z && cb_ins_ld_u32(cur) < key) cur += 8;
    } else {
        size_t len = n;
        while (len > 0) {
            size_t half = len >> 1;
            const uint8_t *mid = cur + (half << 3);
            if (cb_ins_ld_u32(mid) < key) {
                cur = mid + 8;
                len = len - half - 1U;
            } else {
                len = half;
            }
        }
    }
    *out_val = (cur != z && cb_ins_ld_u32(cur) == key) ? cb_ins_ld_i32(cur + 4) : 0;
    return 1;
}

static inline int cb_ins_get_value(const uint8_t *rnet, const uint8_t *gnet,
                                   uint32_t key, int32_t *out_val) {
    int32_t xr = 0, xg = 0;
    if (rnet && !cb_ins_lookup_any(cb_ins_ld_ptr(rnet + 0x10), cb_ins_ld_ptr(rnet + 0x18), key, &xr)) {
        return 0;
    }
    if (gnet && !cb_ins_lookup_any(cb_ins_ld_ptr(gnet + 0x10), cb_ins_ld_ptr(gnet + 0x18), key, &xg)) {
        return 0;
    }
    *out_val = (int32_t)((uint32_t)xr + (uint32_t)xg);
    return 1;
}

static inline int cb_ins_try_v1(uint8_t *b, uint64_t tick) {
    if (b[0x11] != 1U || b[0x1b8] != 1U || b[0x1f8] != 0U ||
        b[0x20c] != 0U || b[0x20d] != 0U || b[0x20e] != 0U || b[0x228] != 0U) {
        return 0;
    }
    if (cb_ins_ld_u64(b + 0x148) != cb_ins_ld_u64(b + 0x150) ||
        cb_ins_ld_u64(b + 0x210) != cb_ins_ld_u64(b + 0x218)) {
        return 0;
    }
    if (b[0x29] > 1U || b[0x2a] > 1U) return 0;
    const uint8_t *rnet = (b[0x29] == 1U) ? cb_ins_ld_ptr(b + 0xb8) : NULL;
    const uint8_t *gnet = (b[0x2a] == 1U) ? cb_ins_ld_ptr(b + 0x140) : NULL;
    if (!rnet || gnet || cb_ins_ld_u64(b + 0x98) == cb_ins_ld_u64(b + 0xa0)) return 0;

    uint64_t last = cb_ins_ld_u64(b + 0x160);
    int refresh = (rnet[0x28] != 0U) || (last == tick) || (last == tick - 1ULL) || (b[0x1d9] != 0U);
    int c;
    if (refresh) {
        uint32_t id = cb_ins_ld_u32(b + 0x1bc);
        if ((uint16_t)id == 0U || (id & 0xff0000U) == 0x20000U) return 0;
        if (b[0x1c8] != 0U || b[0x1c4] != 0U) return 0;
        const uint8_t *a = cb_ins_ld_ptr(rnet + 0x10);
        const uint8_t *z = cb_ins_ld_ptr(rnet + 0x18);
        int32_t x = 0;
        if (a != z) {
            uintptr_t ua = (uintptr_t)a;
            uintptr_t uz = (uintptr_t)z;
            if (uz < ua) return 0;
            uintptr_t span = uz - ua;
            if ((span & 7U) != 0U || span > 72U) return 0;
            uint32_t key = (id << 8) | (uint32_t)b[0x1c0];
            while (a != z && cb_ins_ld_u32(a) < key) a += 8;
            if (a != z && cb_ins_ld_u32(a) == key) x = cb_ins_ld_i32(a + 4);
        }
        c = (x > cb_ins_ld_i32(b + 0x1cc)) ? 1 : 0;
    } else {
        c = (int)b[0x1d8];
        if ((unsigned)c > 1U) return 0;
    }
    if (b[0x1f9] != (uint8_t)(1 + c)) return 0;
    if (refresh) {
        b[0x1d8] = (uint8_t)c;
        b[0x1d9] = 0U;
    }
    return 1;
}

static inline int cb_ins_try_ext(uint8_t *b, uint64_t tick, const uint8_t cmp_op[6]) {
    if (b[0x11] != 1U || b[0x1b8] > 1U || b[0x1f8] != 0U ||
        b[0x20c] != 0U || b[0x20e] != 0U || b[0x228] > 1U ||
        b[0x29] > 1U || b[0x2a] > 1U) {
        return 0;
    }
    if (cb_ins_ld_u64(b + 0x148) != cb_ins_ld_u64(b + 0x150) ||
        cb_ins_ld_u64(b + 0x210) != cb_ins_ld_u64(b + 0x218)) {
        return 0;
    }
    int has_wire = (cb_ins_ld_u64(b + 0x98) != cb_ins_ld_u64(b + 0xa0)) ||
                   (cb_ins_ld_u64(b + 0x120) != cb_ins_ld_u64(b + 0x128));
    const uint8_t *rnet = (b[0x29] == 1U) ? cb_ins_ld_ptr(b + 0xb8) : NULL;
    const uint8_t *gnet = (b[0x2a] == 1U) ? cb_ins_ld_ptr(b + 0x140) : NULL;
    uint64_t last = cb_ins_ld_u64(b + 0x160);
    int outer_refresh = has_wire && ((rnet && rnet[0x28] != 0U) ||
                                     (gnet && gnet[0x28] != 0U) ||
                                     (last == tick) || (last == tick - 1ULL));
    if (outer_refresh && b[0x20d] != 0U) return 0;

    int circ_active = (b[0x1b8] == 1U) && has_wire;
    int cond_refresh = 0;
    int c = 0;
    if (!circ_active) {
        if (b[0x1f9] != 0U) return 0;
    } else {
        cond_refresh = outer_refresh || (b[0x1d9] != 0U);
        if (cond_refresh) {
            uint32_t id = cb_ins_ld_u32(b + 0x1bc);
            if ((uint16_t)id == 0U || (id & 0xff0000U) == 0x20000U) return 0;
            if (b[0x1c8] != 0U) return 0;
            uint8_t cmp_idx = b[0x1c4];
            if (cmp_idx >= 6U) return 0;
            int32_t x = 0;
            uint32_t key = (id << 8) | (uint32_t)b[0x1c0];
            if (!cb_ins_get_value(rnet, gnet, key, &x)) return 0;
            c = cb_ins_eval_cmp(cmp_op[cmp_idx], x, cb_ins_ld_i32(b + 0x1cc));
            if (c < 0) return 0;
        } else {
            c = (int)b[0x1d8];
            if ((unsigned)c > 1U) return 0;
        }
        if (b[0x1f9] != (uint8_t)(1 + c)) return 0;
    }

    if (outer_refresh && b[0x228] == 1U) {
        uint32_t sid = cb_ins_ld_u32(b + 0x22c);
        uint32_t skey = (sid << 8) | (uint32_t)b[0x230];
        int32_t sval = 0;
        if (!cb_ins_get_value(rnet, gnet, skey, &sval)) return 0;
        int clamped = (sval < 2) ? 1 : ((sval >= 255) ? 255 : sval);
        const uint8_t *ent = cb_ins_ld_ptr(b + 0x8);
        if (!ent || ent[0x219] != (uint8_t)clamped) return 0;
    }

    if (circ_active && cond_refresh) {
        b[0x1d8] = (uint8_t)c;
        b[0x1d9] = 0U;
    }
    return 1;
}

typedef struct __attribute__((aligned(64))) {
    uint64_t total_items;
    uint64_t ins_items;
    uint64_t other_goocb;
    uint64_t other_cb;
    uint64_t total_cyc;
    uint64_t ins_cyc;
    uint64_t ins_v1_cyc;
    uint64_t ins_ext_only_cyc;
    uint64_t ins_rej_cyc;
    uint64_t other_cyc;
    uint64_t v1_elig;
    uint64_t ext_elig;
    uint64_t rej_inactive;
    uint64_t rej_no_circ_en;
    uint64_t rej_logistics;
    uint64_t rej_reval;
    uint64_t rej_set_filters;
    uint64_t rej_hand_read;
    uint64_t rej_set_stack;
    uint64_t rej_out_vec;
    uint64_t rej_wire_both;
    uint64_t rej_wire_none;
    uint64_t rej_bad_bool;
    uint64_t rej_zero_id;
    uint64_t rej_virt_sig;
    uint64_t rej_rhs_sig;
    uint64_t rej_cmp_nz;
    uint64_t rej_vlen_gt9;
    uint64_t rej_state_trans;
    uint64_t rej_stk_chg;
    uint64_t elig_nocirc;
    uint64_t elig_stk;
    uint64_t wire_red;
    uint64_t wire_grn;
    uint64_t wire_both;
    uint64_t wire_none;
    uint64_t no_refresh;
    uint64_t ref_net_chg;
    uint64_t ref_tick;
    uint64_t ref_dirty;
    uint64_t cmp_hist[7];
    uint64_t vlen_hist[5];
    uint64_t batch_cnt;
    uint64_t batch_ins_sum;
    uint64_t batch_ext_bins[6];
    uint64_t run_bins[5];
    uint64_t shadow_checked;
    uint64_t shadow_mismatch;
    uint32_t first_mm_off;
    uint32_t first_mm_mt;
    uint32_t first_mm_flags;
} CbInsWorkerStats;

static CbInsWorkerStats cb_ins_wstats[64];

static inline uint64_t cb_ins_rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static inline void cb_ins_record_run(CbInsWorkerStats *ws, uint32_t run_len) {
    if (run_len == 0U) return;
    if (run_len == 1U) ws->run_bins[0]++;
    else if (run_len <= 3U) ws->run_bins[1]++;
    else if (run_len <= 7U) ws->run_bins[2]++;
    else if (run_len <= 15U) ws->run_bins[3]++;
    else ws->run_bins[4]++;
}

static int cb_ins_classify_ro(const uint8_t *b, uint64_t tick, const uint8_t cmp_op[6],
                               CbInsWorkerStats *ws, uint8_t *expected_snap,
                               int *out_v1, int *out_ext) {
    *out_v1 = 0;
    *out_ext = 0;
    if (b[0x11] != 1U) { ws->rej_inactive++; return 0; }
    if (b[0x1b8] > 1U) { ws->rej_no_circ_en++; return 0; }
    if (b[0x1f8] != 0U) { ws->rej_logistics++; return 0; }
    if (b[0x20c] != 0U) { ws->rej_reval++; return 0; }
    if (b[0x20e] != 0U) { ws->rej_hand_read++; return 0; }
    if (b[0x228] > 1U) { ws->rej_set_stack++; return 0; }
    if (b[0x29] > 1U || b[0x2a] > 1U) { ws->rej_wire_none++; return 0; }
    if (cb_ins_ld_u64(b + 0x148) != cb_ins_ld_u64(b + 0x150) ||
        cb_ins_ld_u64(b + 0x210) != cb_ins_ld_u64(b + 0x218)) {
        ws->rej_out_vec++;
        return 0;
    }

    int has_wire = (cb_ins_ld_u64(b + 0x98) != cb_ins_ld_u64(b + 0xa0)) ||
                   (cb_ins_ld_u64(b + 0x120) != cb_ins_ld_u64(b + 0x128));
    const uint8_t *rnet = (b[0x29] == 1U) ? cb_ins_ld_ptr(b + 0xb8) : NULL;
    const uint8_t *gnet = (b[0x2a] == 1U) ? cb_ins_ld_ptr(b + 0x140) : NULL;
    if (rnet && gnet) ws->wire_both++;
    else if (rnet) ws->wire_red++;
    else if (gnet) ws->wire_grn++;
    else ws->wire_none++;

    uint64_t last = cb_ins_ld_u64(b + 0x160);
    int r_net = has_wire && ((rnet && rnet[0x28] != 0U) || (gnet && gnet[0x28] != 0U));
    int r_tk  = has_wire && ((last == tick) || (last == tick - 1ULL));
    int outer_refresh = r_net || r_tk;
    if (outer_refresh && b[0x20d] != 0U) { ws->rej_set_filters++; return 0; }

    int circ_active = (b[0x1b8] == 1U) && has_wire;
    int r_dir = circ_active && (b[0x1d9] != 0U);
    int cond_refresh = outer_refresh || r_dir;
    if (!cond_refresh) {
        ws->no_refresh++;
    } else {
        if (r_net) ws->ref_net_chg++;
        if (r_tk)  ws->ref_tick++;
        if (r_dir) ws->ref_dirty++;
    }

    int c = 0;
    int vlen_ok_v1 = 1;
    int cmp_ok_v1 = 1;
    if (!circ_active) {
        if (b[0x1f9] != 0U) { ws->rej_state_trans++; return 0; }
    } else {
        if (cond_refresh) {
            uint32_t id = cb_ins_ld_u32(b + 0x1bc);
            if ((uint16_t)id == 0U) { ws->rej_zero_id++; return 0; }
            if ((id & 0xff0000U) == 0x20000U) { ws->rej_virt_sig++; return 0; }
            if (b[0x1c8] != 0U) { ws->rej_rhs_sig++; return 0; }
            uint8_t cmp_idx = b[0x1c4];
            ws->cmp_hist[(cmp_idx < 6U) ? cmp_idx : 6U]++;
            if (cmp_idx >= 6U) { ws->rej_cmp_nz++; return 0; }
            if (cmp_idx != 0U) cmp_ok_v1 = 0;

            size_t max_n = 0;
            if (rnet) {
                const uint8_t *a = cb_ins_ld_ptr(rnet + 0x10);
                const uint8_t *z = cb_ins_ld_ptr(rnet + 0x18);
                if (a != z) {
                    if ((uintptr_t)z < (uintptr_t)a || (((uintptr_t)z - (uintptr_t)a) & 7U) != 0U) return 0;
                    max_n = (size_t)(((uintptr_t)z - (uintptr_t)a) >> 3);
                }
            }
            if (max_n == 0U) ws->vlen_hist[0]++;
            else if (max_n <= 4U) ws->vlen_hist[1]++;
            else if (max_n <= 9U) ws->vlen_hist[2]++;
            else if (max_n <= 32U) ws->vlen_hist[3]++;
            else ws->vlen_hist[4]++;
            if (max_n > 9U) vlen_ok_v1 = 0;

            int32_t x = 0;
            uint32_t key = (id << 8) | (uint32_t)b[0x1c0];
            if (!cb_ins_get_value(rnet, gnet, key, &x)) return 0;
            c = cb_ins_eval_cmp(cmp_op[cmp_idx], x, cb_ins_ld_i32(b + 0x1cc));
            if (c < 0) return 0;
        } else {
            c = (int)b[0x1d8];
            if ((unsigned)c > 1U) { ws->rej_bad_bool++; return 0; }
        }
        if (b[0x1f9] != (uint8_t)(1 + c)) {
            ws->rej_state_trans++;
            return 0;
        }
    }

    if (outer_refresh && b[0x228] == 1U) {
        uint32_t sid = cb_ins_ld_u32(b + 0x22c);
        uint32_t skey = (sid << 8) | (uint32_t)b[0x230];
        int32_t sval = 0;
        if (!cb_ins_get_value(rnet, gnet, skey, &sval)) return 0;
        int clamped = (sval < 2) ? 1 : ((sval >= 255) ? 255 : sval);
        const uint8_t *ent = cb_ins_ld_ptr(b + 0x8);
        if (!ent || ent[0x219] != (uint8_t)clamped) {
            ws->rej_stk_chg++;
            return 0;
        }
    }

    *out_ext = 1;
    ws->ext_elig++;
    if (!circ_active) ws->elig_nocirc++;
    if (b[0x228] == 1U) ws->elig_stk++;
    if (circ_active && b[0x20d] == 0U && b[0x228] == 0U &&
        rnet && !gnet && (cb_ins_ld_u64(b + 0x98) != cb_ins_ld_u64(b + 0xa0)) &&
        cmp_ok_v1 && vlen_ok_v1) {
        *out_v1 = 1;
        ws->v1_elig++;
    }

    if (expected_snap) {
        memcpy(expected_snap, b, CB_INS_OBJ_SIZE);
        if (circ_active && cond_refresh) {
            expected_snap[0x1d8] = (uint8_t)c;
            expected_snap[0x1d9] = 0U;
        }
    }
    return 1;
}

static void fa_cb_ins_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    buf[0] = '\0';
    CbInsWorkerStats sum;
    memset(&sum, 0, sizeof(sum));
    uint64_t max_tot = 0, max_ins = 0, max_ext = 0;
    for (int i = 0; i < 64; i++) {
        const CbInsWorkerStats *w = &cb_ins_wstats[i];
        if (w->total_items == 0) continue;
        sum.total_items += w->total_items;
        sum.ins_items += w->ins_items;
        sum.other_goocb += w->other_goocb;
        sum.other_cb += w->other_cb;
        sum.total_cyc += w->total_cyc;
        sum.ins_cyc += w->ins_cyc;
        sum.ins_v1_cyc += w->ins_v1_cyc;
        sum.ins_ext_only_cyc += w->ins_ext_only_cyc;
        sum.ins_rej_cyc += w->ins_rej_cyc;
        sum.other_cyc += w->other_cyc;
        sum.v1_elig += w->v1_elig;
        sum.ext_elig += w->ext_elig;
        sum.rej_inactive += w->rej_inactive;
        sum.rej_no_circ_en += w->rej_no_circ_en;
        sum.rej_logistics += w->rej_logistics;
        sum.rej_reval += w->rej_reval;
        sum.rej_set_filters += w->rej_set_filters;
        sum.rej_hand_read += w->rej_hand_read;
        sum.rej_set_stack += w->rej_set_stack;
        sum.rej_out_vec += w->rej_out_vec;
        sum.rej_wire_both += w->rej_wire_both;
        sum.rej_wire_none += w->rej_wire_none;
        sum.rej_bad_bool += w->rej_bad_bool;
        sum.rej_zero_id += w->rej_zero_id;
        sum.rej_virt_sig += w->rej_virt_sig;
        sum.rej_rhs_sig += w->rej_rhs_sig;
        sum.rej_cmp_nz += w->rej_cmp_nz;
        sum.rej_vlen_gt9 += w->rej_vlen_gt9;
        sum.rej_state_trans += w->rej_state_trans;
        sum.rej_stk_chg += w->rej_stk_chg;
        sum.elig_nocirc += w->elig_nocirc;
        sum.elig_stk += w->elig_stk;
        sum.wire_red += w->wire_red;
        sum.wire_grn += w->wire_grn;
        sum.wire_both += w->wire_both;
        sum.wire_none += w->wire_none;
        sum.no_refresh += w->no_refresh;
        sum.ref_net_chg += w->ref_net_chg;
        sum.ref_tick += w->ref_tick;
        sum.ref_dirty += w->ref_dirty;
        for (int k = 0; k < 7; k++) sum.cmp_hist[k] += w->cmp_hist[k];
        for (int k = 0; k < 5; k++) sum.vlen_hist[k] += w->vlen_hist[k];
        sum.batch_cnt += w->batch_cnt;
        sum.batch_ins_sum += w->batch_ins_sum;
        for (int k = 0; k < 6; k++) sum.batch_ext_bins[k] += w->batch_ext_bins[k];
        for (int k = 0; k < 5; k++) sum.run_bins[k] += w->run_bins[k];
        sum.shadow_checked += w->shadow_checked;
        sum.shadow_mismatch += w->shadow_mismatch;
        if (w->shadow_mismatch && !sum.first_mm_flags) {
            sum.first_mm_off = w->first_mm_off;
            sum.first_mm_mt = w->first_mm_mt;
            sum.first_mm_flags = w->first_mm_flags;
        }
        if (w->total_cyc > max_tot) {
            max_tot = w->total_cyc;
            max_ins = w->ins_cyc;
            max_ext = w->ins_v1_cyc + w->ins_ext_only_cyc;
        }
    }
    double inv_tot = sum.total_items ? 100.0 / (double)sum.total_items : 0.0;
    double inv_ins = sum.ins_items ? 100.0 / (double)sum.ins_items : 0.0;
    double inv_cyc = sum.total_cyc ? 100.0 / (double)sum.total_cyc : 0.0;
    double inv_max = max_tot ? 100.0 / (double)max_tot : 0.0;
    int n = 0;
    n += snprintf(buf + n, cap - (size_t)n,
        "[FA CB INS] items=%lu ins=%lu(%.1f%%) other_g=%lu other=%lu | v1_elig=%lu(%.1f%%) ext_elig=%lu(%.1f%%) shadow=%lu mm=%lu(off=0x%x,mt=%u,f=%u)\n",
        (unsigned long)sum.total_items, (unsigned long)sum.ins_items, sum.ins_items * inv_tot,
        (unsigned long)sum.other_goocb, (unsigned long)sum.other_cb,
        (unsigned long)sum.v1_elig, sum.v1_elig * inv_ins,
        (unsigned long)sum.ext_elig, sum.ext_elig * inv_ins,
        (unsigned long)sum.shadow_checked, (unsigned long)sum.shadow_mismatch,
        sum.first_mm_off, sum.first_mm_mt, sum.first_mm_flags);
    if ((size_t)n < cap)
        n += snprintf(buf + n, cap - (size_t)n,
            "[FA CB INS CYC] sum_ins=%.1f%% v1=%.1f%% ext_only=%.1f%% rej=%.1f%% other=%.1f%% | maxw_ins=%.1f%% maxw_ext=%.1f%% | cyc/it: v1=%.0f ext_only=%.0f rej=%.0f other=%.0f\n",
            sum.ins_cyc * inv_cyc, sum.ins_v1_cyc * inv_cyc, sum.ins_ext_only_cyc * inv_cyc,
            sum.ins_rej_cyc * inv_cyc, sum.other_cyc * inv_cyc,
            max_ins * inv_max, max_ext * inv_max,
            sum.v1_elig ? (double)sum.ins_v1_cyc / (double)sum.v1_elig : 0.0,
            (sum.ext_elig > sum.v1_elig) ? (double)sum.ins_ext_only_cyc / (double)(sum.ext_elig - sum.v1_elig) : 0.0,
            (sum.ins_items > sum.ext_elig) ? (double)sum.ins_rej_cyc / (double)(sum.ins_items - sum.ext_elig) : 0.0,
            (sum.total_items > sum.ins_items) ? (double)sum.other_cyc / (double)(sum.total_items - sum.ins_items) : 0.0);
    if ((size_t)n < cap)
        n += snprintf(buf + n, cap - (size_t)n,
            "[FA CB INS REJ] inact=%lu nocirc=%lu logi=%lu reval=%lu filt=%lu hand=%lu stk=%lu stk_chg=%lu out=%lu wboth=%lu wnone=%lu bbool=%lu zid=%lu vsig=%lu rhss=%lu cmpnz=%lu vgt9=%lu trans=%lu | enocirc=%lu estk=%lu\n",
            (unsigned long)sum.rej_inactive, (unsigned long)sum.rej_no_circ_en,
            (unsigned long)sum.rej_logistics, (unsigned long)sum.rej_reval,
            (unsigned long)sum.rej_set_filters, (unsigned long)sum.rej_hand_read,
            (unsigned long)sum.rej_set_stack, (unsigned long)sum.rej_stk_chg,
            (unsigned long)sum.rej_out_vec,
            (unsigned long)sum.rej_wire_both, (unsigned long)sum.rej_wire_none,
            (unsigned long)sum.rej_bad_bool, (unsigned long)sum.rej_zero_id,
            (unsigned long)sum.rej_virt_sig, (unsigned long)sum.rej_rhs_sig,
            (unsigned long)sum.rej_cmp_nz, (unsigned long)sum.rej_vlen_gt9,
            (unsigned long)sum.rej_state_trans,
            (unsigned long)sum.elig_nocirc, (unsigned long)sum.elig_stk);
    if ((size_t)n < cap)
        n += snprintf(buf + n, cap - (size_t)n,
            "[FA CB INS DIST] wire=[r=%lu,g=%lu,rg=%lu,no=%lu] ref=[no=%lu,net=%lu,tk=%lu,dir=%lu] cmp=[%lu,%lu,%lu,%lu,%lu,%lu,%lu] vlen=[0:%lu,1-4:%lu,5-9:%lu,10-32:%lu,>32:%lu]\n",
            (unsigned long)sum.wire_red, (unsigned long)sum.wire_grn,
            (unsigned long)sum.wire_both, (unsigned long)sum.wire_none,
            (unsigned long)sum.no_refresh, (unsigned long)sum.ref_net_chg,
            (unsigned long)sum.ref_tick, (unsigned long)sum.ref_dirty,
            (unsigned long)sum.cmp_hist[0], (unsigned long)sum.cmp_hist[1],
            (unsigned long)sum.cmp_hist[2], (unsigned long)sum.cmp_hist[3],
            (unsigned long)sum.cmp_hist[4], (unsigned long)sum.cmp_hist[5],
            (unsigned long)sum.cmp_hist[6],
            (unsigned long)sum.vlen_hist[0], (unsigned long)sum.vlen_hist[1],
            (unsigned long)sum.vlen_hist[2], (unsigned long)sum.vlen_hist[3],
            (unsigned long)sum.vlen_hist[4]);
    if ((size_t)n < cap)
        n += snprintf(buf + n, cap - (size_t)n,
            "[FA CB INS BATCH] batches=%lu avg_ins=%.1f bins[0,1-25,26-50,51-75,76-99,100]=[%lu,%lu,%lu,%lu,%lu,%lu] runs[1,2-3,4-7,8-15,16+]=[%lu,%lu,%lu,%lu,%lu]\n",
            (unsigned long)sum.batch_cnt,
            sum.batch_cnt ? (double)sum.batch_ins_sum / (double)sum.batch_cnt : 0.0,
            (unsigned long)sum.batch_ext_bins[0], (unsigned long)sum.batch_ext_bins[1],
            (unsigned long)sum.batch_ext_bins[2], (unsigned long)sum.batch_ext_bins[3],
            (unsigned long)sum.batch_ext_bins[4], (unsigned long)sum.batch_ext_bins[5],
            (unsigned long)sum.run_bins[0], (unsigned long)sum.run_bins[1],
            (unsigned long)sum.run_bins[2], (unsigned long)sum.run_bins[3],
            (unsigned long)sum.run_bins[4]);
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

static inline void cb_dispatch_pending(CbPending pending, uint8_t flag,
                                       void *const *items, size_t k,
                                       const FaCbmInfo *layout, uint64_t map_tick,
                                       void *mt_out, int ins_mode,
                                       CbInsWorkerStats *ws,
                                       uint32_t *batch_ins, uint32_t *batch_ext,
                                       uint32_t *cur_run, uint32_t *consec_rej) {
    if (ins_mode == 0) {
        cb_run_pending(pending, items, k, layout->vt_idx, map_tick, mt_out);
        return;
    }
    if (ins_mode == 1) {
        if ((flag & 2U) != 0U && cb_ins_try_v1(pending.base, map_tick)) return;
        cb_run_pending(pending, items, k, layout->vt_idx, map_tick, mt_out);
        return;
    }
    if (ins_mode == 3) {
        if ((flag & 2U) != 0U && cb_ins_try_ext(pending.base, map_tick, layout->ins_cmp_op)) return;
        cb_run_pending(pending, items, k, layout->vt_idx, map_tick, mt_out);
        return;
    }
    if (ins_mode == 4) {
        if ((flag & 2U) != 0U && *consec_rej < 2U) {
            if (cb_ins_try_ext(pending.base, map_tick, layout->ins_cmp_op)) {
                *consec_rej = 0U;
                return;
            }
            (*consec_rej)++;
        }
        cb_run_pending(pending, items, k, layout->vt_idx, map_tick, mt_out);
        return;
    }
    // ins_mode == 2: diagnostic telemetry + 568-byte shadow exactness verifier
    ws->total_items++;
    if ((flag & 2U) == 0U) {
        if (flag & 1U) ws->other_goocb++;
        else ws->other_cb++;
        cb_ins_record_run(ws, *cur_run);
        *cur_run = 0U;
        uint64_t t0 = cb_ins_rdtsc();
        cb_run_pending(pending, items, k, layout->vt_idx, map_tick, mt_out);
        uint64_t dt = cb_ins_rdtsc() - t0;
        ws->total_cyc += dt;
        ws->other_cyc += dt;
        return;
    }
    ws->ins_items++;
    (*batch_ins)++;
    uint8_t snap[CB_INS_OBJ_SIZE];
    int pred_v1 = 0, pred_ext = 0;
    (void)cb_ins_classify_ro(pending.base, map_tick, layout->ins_cmp_op, ws, snap, &pred_v1, &pred_ext);
    const void *mt_end_before = *(const void *const *)((const uint8_t *)mt_out + 8);
    uint64_t t0 = cb_ins_rdtsc();
    cb_run_pending(pending, items, k, layout->vt_idx, map_tick, mt_out);
    uint64_t dt = cb_ins_rdtsc() - t0;
    ws->total_cyc += dt;
    ws->ins_cyc += dt;
    if (pred_ext) {
        (*batch_ext)++;
        (*cur_run)++;
        if (pred_v1) ws->ins_v1_cyc += dt;
        else ws->ins_ext_only_cyc += dt;
        ws->shadow_checked++;
        const void *mt_end_after = *(const void *const *)((const uint8_t *)mt_out + 8);
        int mt_diff = (mt_end_after != mt_end_before);
        if (mt_diff || memcmp(snap, pending.base, CB_INS_OBJ_SIZE) != 0) {
            if (ws->shadow_mismatch == 0U) {
                uint32_t off = CB_INS_OBJ_SIZE;
                for (uint32_t i = 0; i < CB_INS_OBJ_SIZE; i++) {
                    if (snap[i] != pending.base[i]) { off = i; break; }
                }
                ws->first_mm_off = off;
                ws->first_mm_mt = (uint32_t)mt_diff;
                ws->first_mm_flags = (uint32_t)(pred_v1 ? 1U : 2U);
            }
            ws->shadow_mismatch++;
        }
    } else {
        ws->ins_rej_cyc += dt;
        cb_ins_record_run(ws, *cur_run);
        *cur_run = 0U;
    }
}

// Each installed worker has one compile-time body profile.
// Keep the last vtable across batches, but only pending work needs ring slots.
static inline __attribute__((always_inline))
void cb_prefetch_batch_mode(void *const *items, size_t len, size_t d1, size_t d2, size_t d3,
                            CbVtEntry *last, const FaCbmInfo *layout, uint64_t map_tick,
                            void *mt_out, CbProfile profile, int write_state,
                            int ins_mode, CbInsWorkerStats *ws) {
    // Stage 1 writes k+d2 before dispatch reads k. Keep strictly more
    // than d2 slots, including for custom distances up to batch-1 (127).
    const size_t mask = d2 < 32 ? 31 : 127;
    CbPending ring[128];
    uint8_t flags[128];
    uint32_t batch_ins = 0U, batch_ext = 0U, cur_run = 0U, consec_rej = 0U;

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
        cb_dispatch_pending(ring[k & mask], flags[k & mask], items, k, layout, map_tick, mt_out,
                            ins_mode, ws, &batch_ins, &batch_ext, &cur_run, &consec_rej);
    }
    for (size_t k = steady_end; k < len; k++) {
        if (k + d2 < len)
            cb_stage1(items[k + d2], (k + d2) & mask, ring, flags, last, layout, profile, write_state);
        if (k + d3 < len) cb_stage2((k + d3) & mask, ring, flags, layout);
        cb_dispatch_pending(ring[k & mask], flags[k & mask], items, k, layout, map_tick, mt_out,
                            ins_mode, ws, &batch_ins, &batch_ext, &cur_run, &consec_rej);
    }
    if (ins_mode == 2 && ws && batch_ins > 0U) {
        cb_ins_record_run(ws, cur_run);
        ws->batch_cnt++;
        ws->batch_ins_sum += batch_ins;
        uint32_t pct = (batch_ext * 100U) / batch_ins;
        if (batch_ext == 0U) ws->batch_ext_bins[0]++;
        else if (pct <= 25U) ws->batch_ext_bins[1]++;
        else if (pct <= 50U) ws->batch_ext_bins[2]++;
        else if (pct <= 75U) ws->batch_ext_bins[3]++;
        else if (batch_ext < batch_ins) ws->batch_ext_bins[4]++;
        else ws->batch_ext_bins[5]++;
    }
}

static inline __attribute__((always_inline))
void cb_prefetch_batch(void *const *items, size_t len, size_t d1, size_t d2, size_t d3,
                       CbVtEntry *last, const FaCbmInfo *layout, uint64_t map_tick,
                       void *mt_out, CbProfile profile, int write_state) {
    cb_prefetch_batch_mode(items, len, d1, d2, d3, last, layout, map_tick, mt_out,
                           profile, write_state, 0, NULL);
}

static inline __attribute__((always_inline))
void fa_cbm_update_impl_mode(void *cbm_ptr, uint32_t worker_idx, CbProfile profile,
                             int write_state, int ins_mode) {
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

    CbVtEntry last = {0};
    CbInsWorkerStats *ws = (ins_mode == 2)
        ? &cb_ins_wstats[worker_idx < 64U ? worker_idx : 63U]
        : NULL;

    int skip_mode = cb_skip_active ? cb_skip.active_tick : 0;
    const int do_comb_drain = (skip_mode == 1 || skip_mode == 3) && (cb_skip.n_comb > 0U);
    if (__builtin_expect(skip_mode == 3, 0)) {
        begin = cb_skip.run_ptr;
        count = (size_t)cb_skip.n_run;
        skip_mode = 0;
    }

    if (__builtin_expect(skip_mode == 1, 0)) {
        const size_t n_alw = (size_t)cb_skip.n_always;
        const size_t n_wok = (size_t)cb_skip.n_woken;
        const size_t total = n_alw + n_wok;
        void *const *alw = cb_skip.always_items;
        void *const *wok = cb_skip.woken_items;
        for (;;) {
            size_t start = __atomic_fetch_add(atomic_idx, batch, __ATOMIC_RELAXED);
            if (start >= total) {
                finish_fn(mt_out, start);
                if (__builtin_expect(do_comb_drain, 0)) cb_skip_drain_combinators();
                return;
            }
            size_t len = total - start;
            if (len > batch) len = batch;
            if (start + len <= n_alw) {
                void *const *items = alw + start;
                if (profile == CB_BATCH_ONLY || len <= d1) {
                    for (size_t k = 0; k < len; k++) cb_dispatch(items[k], layout.vt_idx, map_tick, mt_out);
                } else {
                    cb_prefetch_batch_mode(items, len, d1, d2, d3, &last, &layout, map_tick, mt_out,
                                           profile, write_state, ins_mode, ws);
                }
            } else if (start >= n_alw) {
                void *const *items = wok + (start - n_alw);
                if (profile == CB_BATCH_ONLY || len <= d1) {
                    for (size_t k = 0; k < len; k++) cb_dispatch(items[k], layout.vt_idx, map_tick, mt_out);
                } else {
                    cb_prefetch_batch_mode(items, len, d1, d2, d3, &last, &layout, map_tick, mt_out,
                                           profile, write_state, ins_mode, ws);
                }
            } else {
                size_t len_a = n_alw - start;
                size_t len_w = len - len_a;
                void *const *items_a = alw + start;
                if (profile == CB_BATCH_ONLY || len_a <= d1) {
                    for (size_t k = 0; k < len_a; k++) cb_dispatch(items_a[k], layout.vt_idx, map_tick, mt_out);
                } else {
                    cb_prefetch_batch_mode(items_a, len_a, d1, d2, d3, &last, &layout, map_tick, mt_out,
                                           profile, write_state, ins_mode, ws);
                }
                if (profile == CB_BATCH_ONLY || len_w <= d1) {
                    for (size_t k = 0; k < len_w; k++) cb_dispatch(wok[k], layout.vt_idx, map_tick, mt_out);
                } else {
                    cb_prefetch_batch_mode(wok, len_w, d1, d2, d3, &last, &layout, map_tick, mt_out,
                                           profile, write_state, ins_mode, ws);
                }
            }
            finish_fn(mt_out, start);
        }
    }

    if (__builtin_expect(skip_mode == 2, 0)) {
        CbSkipWorkerStats *sks = &cb_skip_wstats[worker_idx < 64U ? worker_idx : 63U];
        const uint8_t *sf = cb_skip.skip_flags;
        const uint8_t *sk = cb_skip.skip_kind;
        for (;;) {
            size_t start = __atomic_fetch_add(atomic_idx, batch, __ATOMIC_RELAXED);
            if (start >= count) {
                finish_fn(mt_out, start);
                return;
            }
            size_t len = count - start;
            if (len > batch) len = batch;
            for (size_t k = 0; k < len; k++) {
                void *item = begin[start + k];
                uint8_t fl = sf ? sf[start + k] : 0U;
                if (fl == 1U) {
                    uint8_t kind = sk ? sk[start + k] : CB_KIND_INS;
                    const FaCbSkipClassInfo *ci = &fa_cb_skip.classes[kind];
                    uint32_t osz = ci->obj_size;
                    if (ci->valid && osz > 0U && osz <= 1024U) {
                        uint8_t *base = (uint8_t *)item + ci->delta;
                        uint8_t snap[1024];
                        memcpy(snap, base, osz);
                        double *eptr = NULL;
                        double exp_e = 0.0;
                        if ((kind == CB_KIND_DEC || kind == CB_KIND_ARI) && fa_cb_skip.es_valid) {
                            const uint8_t *ent = cb_ins_ld_ptr(base + 0x8);
                            if (ent) {
                                const uint8_t *proto = cb_ins_ld_ptr(ent + 0x48);
                                const uint8_t *es    = cb_ins_ld_ptr(ent + 0xb8);
                                if (proto && es && *(const uintptr_t *)es == fa_cb_skip.elec_es_vtable) {
                                    eptr = (double *)(uintptr_t)(es + 0x20);
                                    double usage = 0.0;
                                    memcpy(&usage, proto + 0x718, 8);
                                    double cur_e = *eptr;
                                    double next_e = cur_e - usage;
                                    exp_e = (next_e >= 0.0) ? next_e : cur_e;
                                }
                            }
                        }
                        const void *mt_end_before = *(const void *const *)((const uint8_t *)mt_out + 8);
                        uint64_t t0 = cb_ins_rdtsc();
                        cb_dispatch(item, layout.vt_idx, map_tick, mt_out);
                        sks->total_skipped_cyc += cb_ins_rdtsc() - t0;
                        const void *mt_end_after = *(const void *const *)((const uint8_t *)mt_out + 8);
                        sks->shadow_checked++;
                        int mt_diff = (mt_end_after != mt_end_before);
                        int es_diff = (eptr != NULL) && (memcmp(&exp_e, eptr, 8) != 0);
                        int obj_diff = (memcmp(snap, base, osz) != 0);
                        if (mt_diff || es_diff || obj_diff) {
                            if (sks->shadow_mismatch == 0U) {
                                uint32_t off = es_diff ? 0xeeeeU : osz;
                                if (!es_diff && obj_diff) {
                                    for (uint32_t j = 0; j < osz; j++) {
                                        if (snap[j] != base[j]) { off = j; break; }
                                    }
                                }
                                sks->first_mm_kind = kind;
                                sks->first_mm_off  = off;
                                sks->first_mm_mt   = (uint32_t)mt_diff;
                            }
                            sks->shadow_mismatch++;
                        }
                    } else {
                        cb_dispatch(item, layout.vt_idx, map_tick, mt_out);
                    }
                } else if (fl == 2U) {
                    uint64_t t0 = cb_ins_rdtsc();
                    cb_dispatch(item, layout.vt_idx, map_tick, mt_out);
                    sks->total_woken_cyc += cb_ins_rdtsc() - t0;
                } else {
                    const uintptr_t *vt = *(const uintptr_t *const *)item;
                    uintptr_t fn = vt[layout.vt_idx];
                    uint64_t t0 = cb_ins_rdtsc();
                    cb_dispatch(item, layout.vt_idx, map_tick, mt_out);
                    uint64_t dt = cb_ins_rdtsc() - t0;
                    sks->total_always_cyc += dt;
                    uint32_t j = 0;
                    for (; j < sks->cls_count; j++) {
                        if (sks->cls[j].fn_addr == fn) {
                            sks->cls[j].count++;
                            sks->cls[j].cyc += dt;
                            break;
                        }
                    }
                    if (j == sks->cls_count && sks->cls_count < FA_CB_SKIP_MAX_DIAG) {
                        sks->cls[sks->cls_count].fn_addr = fn;
                        sks->cls[sks->cls_count].count   = 1ULL;
                        sks->cls[sks->cls_count].cyc     = dt;
                        sks->cls_count++;
                    }
                }
            }
            finish_fn(mt_out, start);
        }
    }

    for (;;) {
        size_t start = __atomic_fetch_add(atomic_idx, batch, __ATOMIC_RELAXED);
        if (start >= count) {
            finish_fn(mt_out, start);
            if (__builtin_expect(do_comb_drain, 0)) cb_skip_drain_combinators();
            return;
        }
        size_t len = count - start;
        if (len > batch) len = batch;
        void *const *items = begin + start;

        if (profile == CB_BATCH_ONLY || len <= d1) {
            for (size_t k = 0; k < len; k++) cb_dispatch(items[k], layout.vt_idx, map_tick, mt_out);
        } else {
            cb_prefetch_batch_mode(items, len, d1, d2, d3, &last, &layout, map_tick, mt_out,
                                   profile, write_state, ins_mode, ws);
        }
        finish_fn(mt_out, start);
    }
}

// Only the selected entry is installed. Keep all profile decisions out of
// the worker loop, including the batch-only bypass.
#define CB_WORKER(name, profile, state, ins)                                   \
    static void fa_cbm_update_##name(void *cbm, uint32_t worker) {             \
        fa_cbm_update_impl_mode(cbm, worker, profile, state, ins);             \
    }
CB_WORKER(batch_only, CB_BATCH_ONLY, 0, 0)
CB_WORKER(full_t0, CB_FULL_T0, 0, 0)
CB_WORKER(full_nta, CB_FULL_NTA, 0, 0)
CB_WORKER(full_nta_write, CB_FULL_NTA, 1, 0)
CB_WORKER(full_t0_ins1, CB_FULL_T0, 0, 1)
CB_WORKER(full_t0_ins2, CB_FULL_T0, 0, 2)
CB_WORKER(full_t0_ins3, CB_FULL_T0, 0, 3)
CB_WORKER(full_t0_ins4, CB_FULL_T0, 0, 4)
CB_WORKER(full_nta_ins1, CB_FULL_NTA, 0, 1)
CB_WORKER(full_nta_ins2, CB_FULL_NTA, 0, 2)
CB_WORKER(full_nta_ins3, CB_FULL_NTA, 0, 3)
CB_WORKER(full_nta_ins4, CB_FULL_NTA, 0, 4)
CB_WORKER(full_nta_write_ins1, CB_FULL_NTA, 1, 1)
CB_WORKER(full_nta_write_ins2, CB_FULL_NTA, 1, 2)
CB_WORKER(full_nta_write_ins3, CB_FULL_NTA, 1, 3)
CB_WORKER(full_nta_write_ins4, CB_FULL_NTA, 1, 4)
#undef CB_WORKER

static cb_worker_fn cb_select_update(void) {
    if (cfg_cb_opt == 3) return fa_cbm_update_batch_only;
    int use_ins = (cfg_cb_ins >= 1 && cfg_cb_ins <= 4 && fa_cbm.ins_valid);
    if (cfg_cb_opt != 2) {
        if (!use_ins) return fa_cbm_update_full_t0;
        if (cfg_cb_ins == 1) return fa_cbm_update_full_t0_ins1;
        if (cfg_cb_ins == 2) return fa_cbm_update_full_t0_ins2;
        if (cfg_cb_ins == 3) return fa_cbm_update_full_t0_ins3;
        return fa_cbm_update_full_t0_ins4;
    }
    if (cfg_cb_prefetchw && cb_can_write_state(&fa_cbm, fa_has_prefetchw())) {
        if (!use_ins) return fa_cbm_update_full_nta_write;
        if (cfg_cb_ins == 1) return fa_cbm_update_full_nta_write_ins1;
        if (cfg_cb_ins == 2) return fa_cbm_update_full_nta_write_ins2;
        if (cfg_cb_ins == 3) return fa_cbm_update_full_nta_write_ins3;
        return fa_cbm_update_full_nta_write_ins4;
    }
    if (!use_ins) return fa_cbm_update_full_nta;
    if (cfg_cb_ins == 1) return fa_cbm_update_full_nta_ins1;
    if (cfg_cb_ins == 2) return fa_cbm_update_full_nta_ins2;
    if (cfg_cb_ins == 3) return fa_cbm_update_full_nta_ins3;
    return fa_cbm_update_full_nta_ins4;
}

static void install_cbm_detour(void) {
    if (!cfg_target_proc || cfg_cb_opt <= 0) return;
    if (!fa_cbm.valid || !fa_cbm.finish_addr) return;
    cb_worker_fn update = cb_select_update();
    if (install_detour_replace(fa_cbm.addr, fa_cbm.func_len, (void *)update)) {
        cb_write_active = (update == fa_cbm_update_full_nta_write ||
                           update == fa_cbm_update_full_nta_write_ins1 ||
                           update == fa_cbm_update_full_nta_write_ins2 ||
                           update == fa_cbm_update_full_nta_write_ins3 ||
                           update == fa_cbm_update_full_nta_write_ins4);
        cb_ins_active = (cfg_cb_ins > 0 && fa_cbm.ins_valid && cfg_cb_opt != 3);
        cb_detour_active = 1;
    } else if (cfg_stats) {
        static const char msg[] = "[FA] warn: cbm_update prologue rejected, detour skipped\n";
        fa_write_stderr(msg, sizeof(msg) - 1);
    }
}
