// ============================================================================
// Surplus-Power Multi-Tick Lazy ElectricSourceGroup &
// Vanilla-Exact Beacon Steady Fast-Path (FA_EN_LAZY)
// ============================================================================

#if defined(__x86_64__)
#include <immintrin.h>

// Mode 1 multiplies and adds in plain C. Fused, its results would depend on compiler and CPU.
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#else
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif

#define EN_LAZY_CAP          8192U
#define EN_LAZY_MASK         (EN_LAZY_CAP - 1U)
#define EN_LAZY_MAX_USE      4096U
#define EN_LAZY_NET_CAP      256U
#define EN_LAZY_NET_MASK     (EN_LAZY_NET_CAP - 1U)
#define EN_LAZY_LOG_CAP      524288U // 2 MiB
#define EN_LAZY_TOMBSTONE    ((void *)1)
#define EN_LAZY_DIAG_PROTOS  32U

enum {
    EN_LAZY_NORMAL        = 0,
    EN_LAZY_PREFUNDED     = 1,
    EN_LAZY_BEACON_STEADY = 2
};

typedef struct {
    void     *group;
    void     *net;
    uint8_t  *beg;
    uint8_t  *end;
    double    limit;
    double    drain;
    double    est_demand;
    double    over_credit;
    double    pending_credit;
    double    pending_avg;
    double    pending_report;
    double    steady_demand;
    double    last_gd_sum;
    uint64_t  last_settle_tick;
    uint32_t  phase;
    uint32_t  nsrc;
    uint8_t   state;
    uint8_t   is_beacon;
    uint8_t   funded_mult;
    uint8_t   ticks_elapsed;
    uint8_t   settle_pending;
    uint8_t   skip_this_tick;
    uint8_t   pad[2];
} EnLazyEntry;

typedef struct {
    void     *net;
    uint64_t  gd_tick;
    uint64_t  ud_tick;
    uint8_t   prev_surplus;
    uint8_t   cur_surplus;
    uint8_t   valid;
    uint8_t   pad[5];
} EnLazyNetRec;

typedef struct {
    uint32_t  entity_id;
    uint8_t   is_beacon;
    uint8_t   is_dbl_max;
    uint8_t   pad[2];
    uint64_t  calls;
    uint64_t  nsrc_sum;
    uint64_t  gd_cyc;
    uint64_t  ud_cyc;
    double    drain_sum;
    double    max_ext_ratio;
    uint64_t  ext_gt_bsz_cnt;
} EnLazyDiagProto;

typedef struct {
    EnLazyEntry     entries[EN_LAZY_CAP];
    EnLazyNetRec    nets[EN_LAZY_NET_CAP];
    uint32_t       *settle_log;
    uint32_t        settle_log_cap;
    uint32_t        used;
    uint32_t        live;
    uint32_t        active_entries;
    uint32_t        prefunded_count;
    int             lock;
    int             in_enm;
    uint64_t        cur_tick;
    uint32_t        cur_net_ord;
    uint32_t        cur_grp_ord;
    void           *last_net;
    // Stats (mode 1/2/3 when cfg_stats >= 2)
    uint64_t        st_beacon_hits;
    uint64_t        st_beacon_entries;
    uint64_t        st_beacon_chk;
    uint64_t        st_beacon_mm;
    uint64_t        st_beacon_ud_mm;
    uint64_t        st_pf_entries;
    uint64_t        st_pf_skips;
    uint64_t        st_pf_settles;
    uint64_t        st_pf_sparse_refill;
    uint64_t        st_pf_dense_refill;
    uint64_t        st_pf_emerg_flush;
    uint64_t        st_hk_load;
    uint64_t        st_hk_insert;
    uint64_t        st_hk_remove;
    uint64_t        st_hk_rnet;
    uint64_t        st_hk_dtor;
    uint64_t        st_hk_bsz;
    uint64_t        st_hk_avail;
    uint64_t        st_hk_topo;
    uint64_t        st_hk_save;
    uint64_t        st_surplus_ok;
    uint64_t        st_surplus_no;
    EnLazyDiagProto diag_protos[EN_LAZY_DIAG_PROTOS];
    uint32_t        diag_proto_cnt;
} EnLazyState;

static EnLazyState *en_lazy_st;

typedef void (*en_lazy_load_fn)(void *, void *);
typedef void (*en_lazy_ins_fn)(void *, void *, void *);
typedef void (*en_lazy_rem_fn)(void *, void *, void *, void *);
typedef void (*en_lazy_rnet_fn)(void *, void *);
typedef void (*en_lazy_dtor_fn)(void *);
typedef void (*en_lazy_dbl_fn)(void *, double);
typedef void (*en_lazy_ptr_fn)(void *, void *);
typedef void (*en_lazy_save_fn)(const void *, void *, void *);
typedef float *(*en_lazy_flatmap_fn)(void *, const void *);

static en_lazy_load_fn orig_enl_load;
static en_lazy_ins_fn  orig_enl_insert;
static en_lazy_rem_fn  orig_enl_remove;
static en_lazy_rnet_fn orig_enl_rnet;
static en_lazy_dtor_fn orig_enl_dtor;
static en_lazy_dbl_fn  orig_enl_set_bsz;
static en_lazy_dbl_fn  orig_enl_set_avail;
static en_lazy_ptr_fn  orig_enl_merge;
static en_lazy_ptr_fn  orig_enl_add_conn;
static en_lazy_ptr_fn  orig_enl_rem_conn;
static en_lazy_save_fn orig_enl_save;

static inline uint32_t en_lazy_hash(const void *p) {
    uintptr_t v = (uintptr_t)p;
    return (uint32_t)((v >> 6) ^ (v >> 18)) & EN_LAZY_MASK;
}

static inline uint32_t en_lazy_net_hash(const void *p) {
    uintptr_t v = (uintptr_t)p;
    return (uint32_t)((v >> 6) ^ (v >> 16)) & EN_LAZY_NET_MASK;
}

static EnLazyState *en_lazy_ensure_state(void) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (__builtin_expect(st != NULL, 1)) return st;
    void *mem = mmap(NULL, sizeof(EnLazyState), PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return NULL;
    st = (EnLazyState *)mem;
    void *lbuf = mmap(NULL, (size_t)EN_LAZY_LOG_CAP * sizeof(uint32_t),
                      PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (lbuf == MAP_FAILED) {
        munmap(mem, sizeof(EnLazyState));
        return NULL;
    }
    st->settle_log = (uint32_t *)lbuf;
    st->settle_log_cap = EN_LAZY_LOG_CAP;
    __atomic_store_n(&en_lazy_st, st, __ATOMIC_RELEASE);
    return st;
}

static EnLazyEntry *en_lazy_find(EnLazyState *st, const void *g) {
    if (!st || st->live == 0U) return NULL;
    uint32_t h = en_lazy_hash(g);
    for (uint32_t i = 0U; i < EN_LAZY_CAP; i++) {
        uint32_t idx = (h + i) & EN_LAZY_MASK;
        EnLazyEntry *e = &st->entries[idx];
        if (!e->group) return NULL;
        if (e->group == g) return e;
    }
    return NULL;
}

static EnLazyEntry *en_lazy_find_or_insert(EnLazyState *st, void *g) {
    if (!st) return NULL;
    uint32_t h = en_lazy_hash(g);
    uint32_t first_free = EN_LAZY_CAP;
    for (uint32_t i = 0U; i < EN_LAZY_CAP; i++) {
        uint32_t idx = (h + i) & EN_LAZY_MASK;
        EnLazyEntry *e = &st->entries[idx];
        if (!e->group) {
            if (first_free == EN_LAZY_CAP) first_free = idx;
            break;
        }
        if (e->group == g) return e;
        if (e->group == EN_LAZY_TOMBSTONE && first_free == EN_LAZY_CAP) {
            first_free = idx;
        }
    }
    if (first_free == EN_LAZY_CAP || st->used >= EN_LAZY_MAX_USE) return NULL;
    EnLazyEntry *e = &st->entries[first_free];
    int was_empty = (e->group == NULL);
    memset(e, 0, sizeof(*e));
    e->group = g;
    st->live++;
    if (was_empty) st->used++;
    return e;
}

static void *en_lazy_unique_net(const void *g_ptr) {
    const uint8_t *g = (const uint8_t *)g_ptr;
    const uint8_t *const *sbeg = *(const uint8_t *const *const *)(g + fa_en.grp_subs_beg_off);
    const uint8_t *const *send = *(const uint8_t *const *const *)(g + fa_en.grp_subs_end_off);
    if (sbeg >= send) return NULL;
    void *net0 = NULL;
    for (const uint8_t *const *sp = sbeg; sp < send; sp++) {
        const uint8_t *sn = *sp;
        if (!sn) return NULL;
        void *np = *(void *const *)(sn + fa_en.sub_parent_off);
        if (!np) return NULL;
        if (!net0) net0 = np;
        else if (np != net0) return NULL;
    }
    return net0;
}

static int en_lazy_is_beacon(const void *g_ptr) {
    if (!fa_en_lazy.beacon_valid || !fa_en_lazy.entity_proto_vec_addr) return 0;
    const uint8_t *g = (const uint8_t *)g_ptr;
    uint16_t eid = *(const uint16_t *)(g + fa_en.entity_id_off);
    const uintptr_t *vec = (const uintptr_t *)fa_en_lazy.entity_proto_vec_addr;
    const uintptr_t *beg = (const uintptr_t *)vec[0];
    const uintptr_t *end = (const uintptr_t *)vec[1];
    if (!beg || end <= beg) return 0;
    size_t n = (size_t)(end - beg);
    if ((size_t)eid >= n) return 0;
    const uintptr_t *proto = (const uintptr_t *)beg[eid];
    if (!proto) return 0;
    return (*proto == fa_en_lazy.beacon_vtable);
}

static int en_lazy_eval_net_surplus(const void *net_ptr, int period_k) {
    if (!net_ptr) return 0;
    const uint8_t *in = (const uint8_t *)net_ptr + fa_en_lazy.net_input_off;
    const uint8_t *us = (const uint8_t *)net_ptr + fa_en_lazy.net_usage_off;
    double prim_dem_fac = *(const double *)(us + fa_en_lazy.us_prim_dem_off);
    double sec_dem_fac  = *(const double *)(us + fa_en_lazy.us_sec_dem_off);
    double tert_pro_fac = *(const double *)(us + fa_en_lazy.us_tert_prod_off);
    if (prim_dem_fac != 1.0 || sec_dem_fac != 1.0 || !(tert_pro_fac < 0.75)) return 0;

    double prim_dem   = *(const double *)(in + fa_en_lazy.in_prim_dem_off);
    double sec_dem    = *(const double *)(in + fa_en_lazy.in_sec_dem_off);
    double total_dem  = prim_dem + sec_dem;
    if (total_dem <= 0.0) return 1;

    double solar_prod = *(const double *)(in + fa_en_lazy.in_solar_prod_off);
    double prim_prod  = *(const double *)(in + fa_en_lazy.in_prim_prod_off);
    double sec_prod   = *(const double *)(in + fa_en_lazy.in_sec_prod_off);
    double tert_prod  = *(const double *)(in + fa_en_lazy.in_tert_prod_off);
    double acc_energy = *(const double *)(in + fa_en_lazy.in_acc_energy_off);

    double non_acc = (solar_prod + prim_prod) + sec_prod;
    if (non_acc >= 1.15 * total_dem) return 1;
    double total_prod = non_acc + tert_prod;
    if (total_prod >= 1.25 * total_dem && acc_energy >= (double)(period_k + 8) * total_dem) {
        return 1;
    }
    return 0;
}

static EnLazyNetRec *en_lazy_get_net_rec(EnLazyState *st, void *net) {
    uint32_t h = en_lazy_net_hash(net);
    for (uint32_t i = 0U; i < EN_LAZY_NET_CAP; i++) {
        uint32_t idx = (h + i) & EN_LAZY_NET_MASK;
        EnLazyNetRec *r = &st->nets[idx];
        if (!r->valid || r->net == net) {
            if (!r->valid) {
                r->net = net;
                r->gd_tick = 0xFFFFFFFFFFFFFFFFULL;
                r->ud_tick = 0xFFFFFFFFFFFFFFFFULL;
                r->prev_surplus = 0U;
                r->cur_surplus = 0U;
                r->valid = 1U;
            }
            return r;
        }
    }
    return NULL;
}

static int en_lazy_net_prev_surplus(EnLazyState *st, void *net) {
    EnLazyNetRec *r = en_lazy_get_net_rec(st, net);
    if (!r) return 0;
    if (r->gd_tick != st->cur_tick) {
        r->prev_surplus = (uint8_t)en_lazy_eval_net_surplus(net, cfg_en_lazy_period);
        r->gd_tick = st->cur_tick;
    }
    return (int)r->prev_surplus;
}

static int en_lazy_net_cur_surplus(EnLazyState *st, void *net) {
    EnLazyNetRec *r = en_lazy_get_net_rec(st, net);
    if (!r) return 0;
    if (r->ud_tick != st->cur_tick) {
        int ok = en_lazy_eval_net_surplus(net, cfg_en_lazy_period);
        r->cur_surplus = (uint8_t)ok;
        r->ud_tick = st->cur_tick;
        if (__builtin_expect(cfg_stats >= 2, 0)) {
            if (ok) st->st_surplus_ok++;
            else st->st_surplus_no++;
        }
    }
    return (int)r->cur_surplus;
}

__attribute__((target("avx2")))
static void en_lazy_clamp_sources_avx2(uint8_t *beg, uint8_t *end, uint32_t buf_off) {
    const __m256d vzero = _mm256_setzero_pd();
    uint8_t *p = beg;
    while (p + 192 <= end) {
        __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
        __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
        __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
        __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
        __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
        __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
        __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
        __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
        __m256d vnew = _mm256_max_pd(vzero, _mm256_min_pd(vbuf, vbsz));
        __m256i eq = _mm256_cmpeq_epi64(_mm256_castpd_si256(vnew), _mm256_castpd_si256(vbuf));
        int mask = _mm256_movemask_pd(_mm256_castsi256_pd(eq));
        if (mask != 0xF) {
            double nb[4];
            _mm256_storeu_pd(nb, vnew);
            if (!(mask & 1)) *(double *)(p + buf_off)       = nb[0];
            if (!(mask & 2)) *(double *)(p + 48 + buf_off)  = nb[1];
            if (!(mask & 4)) *(double *)(p + 96 + buf_off)  = nb[2];
            if (!(mask & 8)) *(double *)(p + 144 + buf_off) = nb[3];
        }
        p += 192;
    }
    while (p < end) {
        double b = *(const double *)(p + buf_off);
        double s = *(const double *)(p + buf_off + 8U);
        double nb = (b < 0.0) ? 0.0 : ((b > s) ? s : b);
        if (memcmp(&b, &nb, 8) != 0) *(double *)(p + buf_off) = nb;
        p += 48;
    }
}

__attribute__((target("avx2")))
static void en_lazy_prefund_sources_avx2(uint8_t *beg, uint8_t *end, uint32_t buf_off, double mult) {
    const __m256d vm = _mm256_set1_pd(mult);
    uint8_t *p = beg;
    while (p + 192 <= end) {
        __m256d vbsz = _mm256_setr_pd(
            *(const double *)(p + buf_off + 8U),
            *(const double *)(p + 48 + buf_off + 8U),
            *(const double *)(p + 96 + buf_off + 8U),
            *(const double *)(p + 144 + buf_off + 8U));
        __m256d vtgt = _mm256_mul_pd(vm, vbsz);
        double nb[4];
        _mm256_storeu_pd(nb, vtgt);
        *(double *)(p + buf_off)       = nb[0];
        *(double *)(p + 48 + buf_off)  = nb[1];
        *(double *)(p + 96 + buf_off)  = nb[2];
        *(double *)(p + 144 + buf_off) = nb[3];
        p += 192;
    }
    while (p < end) {
        double s = *(const double *)(p + buf_off + 8U);
        *(double *)(p + buf_off) = mult * s;
        p += 48;
    }
}

__attribute__((target("avx2")))
static void en_lazy_refill_dense_avx2(uint8_t *beg, uint8_t *end, uint32_t buf_off, double mult) {
    const __m256d vm = _mm256_set1_pd(mult);
    uint8_t *p = beg;
    while (p + 192 <= end) {
        __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
        __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
        __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
        __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
        __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
        __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
        __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
        __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
        __m256d vtgt = _mm256_mul_pd(vm, vbsz);
        __m256i eq = _mm256_cmpeq_epi64(_mm256_castpd_si256(vtgt), _mm256_castpd_si256(vbuf));
        int mask = _mm256_movemask_pd(_mm256_castsi256_pd(eq));
        if (mask != 0xF) {
            double nb[4];
            _mm256_storeu_pd(nb, vtgt);
            if (!(mask & 1)) *(double *)(p + buf_off)       = nb[0];
            if (!(mask & 2)) *(double *)(p + 48 + buf_off)  = nb[1];
            if (!(mask & 4)) *(double *)(p + 96 + buf_off)  = nb[2];
            if (!(mask & 8)) *(double *)(p + 144 + buf_off) = nb[3];
        }
        p += 192;
    }
    while (p < end) {
        double s = *(const double *)(p + buf_off + 8U);
        *(double *)(p + buf_off) = mult * s;
        p += 48;
    }
}

__attribute__((target("avx2")))
static void en_lazy_refill_sparse(uint8_t *beg, uint8_t *end, uint32_t buf_off,
                                  double mult, const uint32_t *log, uint32_t nch) {
    for (uint32_t j = 0U; j < nch; j++) {
        if (j + 16U < nch) {
            __builtin_prefetch(beg + (size_t)(log[j + 16U] >> 4) * 192U + buf_off, 1, 3);
        }
        uint32_t rec = log[j];
        uint8_t *bp = beg + (size_t)(rec >> 4) * 192U;
        uint32_t mask = rec & 0xFU;
        while (mask) {
            uint32_t lane = (uint32_t)__builtin_ctz(mask);
            uint8_t *sp = bp + (size_t)lane * 48U;
            double s = *(const double *)(sp + buf_off + 8U);
            *(double *)(sp + buf_off) = mult * s;
            mask &= mask - 1U;
        }
    }
    size_t nblocks = (size_t)(end - beg) / 192U;
    uint8_t *p = beg + nblocks * 192U;
    while (p < end) {
        double s = *(const double *)(p + buf_off + 8U);
        *(double *)(p + buf_off) = mult * s;
        p += 48;
    }
}

static void en_lazy_flush_entry_locked(EnLazyState *st, EnLazyEntry *e) {
    if (!e || e->state == EN_LAZY_NORMAL) return;
    if (e->state == EN_LAZY_PREFUNDED) {
        en_lazy_clamp_sources_avx2(e->beg, e->end, fa_en.src_buf_off);
        if (st->prefunded_count > 0U) st->prefunded_count--;
    }
    e->state = EN_LAZY_NORMAL;
    e->ticks_elapsed = 0U;
    e->funded_mult = 0U;
    e->settle_pending = 0U;
    e->skip_this_tick = 0U;
    e->over_credit = 0.0;
    if (st->active_entries > 0U) {
        __atomic_fetch_sub(&st->active_entries, 1U, __ATOMIC_RELAXED);
    }
}

static void en_lazy_flush_group(void *g) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (!st || __atomic_load_n(&st->active_entries, __ATOMIC_RELAXED) == 0U) return;
    futex_lock(&st->lock);
    EnLazyEntry *e = en_lazy_find(st, g);
    if (e && e->state != EN_LAZY_NORMAL) {
        en_lazy_flush_entry_locked(st, e);
    }
    futex_unlock(&st->lock);
}

static void en_lazy_flush_all(void) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (!st || __atomic_load_n(&st->active_entries, __ATOMIC_RELAXED) == 0U) return;
    futex_lock(&st->lock);
    for (uint32_t i = 0U; i < EN_LAZY_CAP; i++) {
        EnLazyEntry *e = &st->entries[i];
        if (e->group && e->group != EN_LAZY_TOMBSTONE && e->state != EN_LAZY_NORMAL) {
            en_lazy_flush_entry_locked(st, e);
        }
    }
    futex_unlock(&st->lock);
}

static void en_lazy_epilogue(uint8_t *g, double report, double factor, void *stats) {
    *(g + fa_en.drain_applied_off) = 1U;
    float total_f = (float)(report * factor);
    float *slot = ((en_lazy_flatmap_fn)fa_en.flatmap_sub_fn)(stats, g + fa_en.entity_id_off);
    *slot += total_f;
    *(double *)(g + fa_en.demand_total_off) = -1.0;
}

static void fa_en_lazy_begin_enm(void *mgr) {
    EnLazyState *st = en_lazy_ensure_state();
    if (!st || !mgr) return;
    st->cur_tick = *(const uint64_t *)((const uint8_t *)mgr + fa_en_lazy.mgr_tick_off);
    st->cur_net_ord = 0U;
    st->cur_grp_ord = 0U;
    st->last_net = NULL;
    st->in_enm = 1;
}

static void fa_en_lazy_end_enm(void *mgr) {
    (void)mgr;
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (!st) return;
    st->in_enm = 0;
}

static int fa_en_lazy_is_handled_for_window(void *g) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (!st || !st->in_enm || __atomic_load_n(&st->active_entries, __ATOMIC_RELAXED) == 0U) return 0;
    EnLazyEntry *e = en_lazy_find(st, g);
    return (e && e->state != EN_LAZY_NORMAL) ? 1 : 0;
}

static EnLazyDiagProto *en_lazy_get_diag_proto(EnLazyState *st, uint32_t eid, uint8_t is_b, uint8_t is_dm) {
    for (uint32_t i = 0U; i < st->diag_proto_cnt; i++) {
        if (st->diag_protos[i].entity_id == eid && st->diag_protos[i].is_dbl_max == is_dm) {
            return &st->diag_protos[i];
        }
    }
    if (st->diag_proto_cnt >= EN_LAZY_DIAG_PROTOS) return NULL;
    EnLazyDiagProto *dp = &st->diag_protos[st->diag_proto_cnt++];
    memset(dp, 0, sizeof(*dp));
    dp->entity_id = eid;
    dp->is_beacon = is_b;
    dp->is_dbl_max = is_dm;
    return dp;
}

__attribute__((target("avx2")))
static double en_lazy_scan_beacon_check_avx2(uint8_t *beg, uint8_t *end, uint32_t buf_off,
                                             double drain, double limit, int *out_all_at_bsz) {
    const __m256d vdrain = _mm256_set1_pd(drain);
    const __m256d vzero  = _mm256_setzero_pd();
    const __m256d vlimit = _mm256_set1_pd(limit);
    const int is_dm = (limit == DBL_MAX);
    int all_eq = 1;
    double sum = 0.0;
    uint8_t *p = beg;
    while (p + 192 <= end) {
        __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
        __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
        __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
        __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
        __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
        __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
        __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
        __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
        __m256i eq = _mm256_cmpeq_epi64(_mm256_castpd_si256(vbuf), _mm256_castpd_si256(vbsz));
        if (_mm256_movemask_pd(_mm256_castsi256_pd(eq)) != 0xF) all_eq = 0;
        __m256d vt2 = _mm256_max_pd(vzero, _mm256_sub_pd(vbuf, vdrain));
        __m256d vd = is_dm ? _mm256_sub_pd(vbsz, vt2) : _mm256_min_pd(_mm256_sub_pd(vbsz, vt2), vlimit);
        double d[4];
        _mm256_storeu_pd(d, vd);
        sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
        p += 192;
    }
    while (p < end) {
        double b = *(const double *)(p + buf_off);
        double s = *(const double *)(p + buf_off + 8U);
        if (memcmp(&b, &s, 8) != 0) all_eq = 0;
        double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(b - drain)));
        double d = is_dm ? (s - t2) : _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(s - t2), _mm_set_sd(limit)));
        sum += d;
        p += 48;
    }
    *out_all_at_bsz = all_eq;
    return sum;
}

__attribute__((target("avx2")))
static double en_lazy_settle_scan_avx2(EnLazyState *st, uint8_t *beg, uint8_t *end,
                                       uint32_t buf_off, double mult, double drain,
                                       double dt, uint32_t *out_nch, int *out_can_sparse) {
    const __m256d vm     = _mm256_set1_pd(mult);
    const __m256d vzero  = _mm256_setzero_pd();
    const __m256d vdrain = _mm256_set1_pd(drain);
    const __m256d vdt    = _mm256_set1_pd(dt);
    size_t nblocks = (size_t)(end - beg) / 192U;
    int can_log = (st->settle_log != NULL && nblocks <= st->settle_log_cap);
    uint32_t *log = st->settle_log;
    uint32_t nch = 0U, blk = 0U;
    double sum = 0.0;
    uint8_t *p = beg;
    while (p + 192 <= end) {
        __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
        __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
        __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
        __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
        __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
        __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
        __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
        __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
        __m256d vtgt = _mm256_mul_pd(vm, vbsz);
        __m256i eq   = _mm256_cmpeq_epi64(_mm256_castpd_si256(vbuf), _mm256_castpd_si256(vtgt));
        uint32_t ch  = ((uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(eq))) ^ 0xFU;
        if (can_log && ch != 0U) log[nch++] = (blk << 4) | ch;
        blk++;
        __m256d vext = _mm256_max_pd(vzero, _mm256_sub_pd(vtgt, vbuf));
        __m256d vdr  = _mm256_mul_pd(_mm256_min_pd(vbsz, vdrain), vdt);
        __m256d vuse = _mm256_add_pd(vext, vdr);
        if (!_mm256_testz_si256(_mm256_castpd_si256(vuse), _mm256_castpd_si256(vuse))) {
            double d[4];
            _mm256_storeu_pd(d, vuse);
            sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
        }
        p += 192;
    }
    while (p < end) {
        double b = *(const double *)(p + buf_off);
        double s = *(const double *)(p + buf_off + 8U);
        double tgt = mult * s;
        double ext = (tgt > b) ? (tgt - b) : 0.0;
        double dr  = ((s < drain) ? s : drain) * dt;
        sum += (ext + dr);
        p += 48;
    }
    *out_nch = nch;
    *out_can_sparse = (can_log && ((uint64_t)nch * 100ULL <= (uint64_t)nblocks * (uint64_t)cfg_en_sparse_thresh));
    return sum;
}

__attribute__((target("avx2")))
static int fa_en_lazy_gd_impl(void *g_ptr, double *out_sum) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (!st || !st->in_enm) return 0;

    uint8_t *g = (uint8_t *)g_ptr;
    if (*(g + fa_en.drain_applied_off) != 0U) return 0;
    if (*(g + fa_en.var_buf_off) == 1U) return 0;

    uint8_t *beg = *(uint8_t **)(g + fa_en.sources_beg_off);
    uint8_t *end = *(uint8_t **)(g + fa_en.sources_end_off);
    if (end <= beg) return 0;
    size_t span = (size_t)(end - beg);
    if ((span % 48U) != 0U) return 0;
    uint32_t nsrc = (uint32_t)(span / 48U);
    if (nsrc < (uint32_t)cfg_en_lazy_min) return 0;

    double limit = *(const double *)(g + fa_en.limit_off);
    double drain = *(const double *)(g + fa_en.drain_off);
    int is_dm = (limit == DBL_MAX);

    EnLazyEntry *e = en_lazy_find(st, g_ptr);
    if (e && e->state != EN_LAZY_NORMAL) {
        if (e->beg != beg || e->end != end ||
            memcmp(&e->limit, &limit, 8) != 0 ||
            memcmp(&e->drain, &drain, 8) != 0) {
            futex_lock(&st->lock);
            en_lazy_flush_entry_locked(st, e);
            futex_unlock(&st->lock);
            return 0;
        }
        if (e->state == EN_LAZY_BEACON_STEADY) {
            if (cfg_en_lazy == 2) {
                int all_eq = 0;
                double ref = en_lazy_scan_beacon_check_avx2(beg, end, fa_en.src_buf_off, drain, limit, &all_eq);
                st->st_beacon_chk++;
                if (!all_eq || memcmp(&ref, &e->steady_demand, 8) != 0) {
                    st->st_beacon_mm++;
                    e->state = EN_LAZY_NORMAL;
                    if (st->active_entries > 0U) __atomic_fetch_sub(&st->active_entries, 1U, __ATOMIC_RELAXED);
                    return 0;
                }
            }
            if (__builtin_expect(cfg_stats >= 2, 0)) st->st_beacon_hits++;
            *(double *)(g + fa_en.demand_total_off) = e->steady_demand;
            *out_sum = e->steady_demand;
            return 1;
        }
        // EN_LAZY_PREFUNDED (mode 1)
        uint32_t K = (uint32_t)cfg_en_lazy_period;
        int prev_ok = en_lazy_net_prev_surplus(st, e->net);
        int do_settle = (((st->cur_tick + e->phase) % K) == 0ULL) ||
                        ((uint32_t)e->ticks_elapsed + 1U >= K) ||
                        !prev_ok;
        if (!do_settle) {
            e->skip_this_tick = 1U;
            if (__builtin_expect(cfg_stats >= 2, 0)) st->st_pf_skips++;
            *(double *)(g + fa_en.demand_total_off) = e->est_demand;
            *out_sum = e->est_demand;
            return 1;
        }
        uint32_t dt_u = (uint32_t)e->ticks_elapsed + 1U;
        uint32_t nch = 0U;
        int can_sp = 0;
        double total_used = en_lazy_settle_scan_avx2(st, beg, end, fa_en.src_buf_off,
                                                     (double)e->funded_mult, drain,
                                                     (double)dt_u, &nch, &can_sp);
        double avg = total_used / (double)dt_u;
        double eff_total = total_used - e->over_credit;
        double prev_reported = (double)(dt_u - 1U) * e->est_demand;
        double reconcile = eff_total - prev_reported;
        double report = 0.0, next_credit = 0.0;
        if (reconcile >= 0.0) {
            report = reconcile;
            next_credit = 0.0;
        } else {
            report = 0.0;
            next_credit = -reconcile;
        }
        e->pending_avg = avg;
        e->pending_report = report;
        e->pending_credit = next_credit;
        e->settle_pending = 1U;
        e->skip_this_tick = (uint8_t)(can_sp ? 2U : 1U);
        e->nsrc = nch; // stash nchanged for useDemand sparse refill
        *(double *)(g + fa_en.demand_total_off) = report;
        *out_sum = report;
        return 1;
    }

    // NORMAL state: check eligibility for Beacon steady or mode 1 entry / mode 2 diag
    void *net = en_lazy_unique_net(g_ptr);
    if (!net) return 0;
    if (net != st->last_net) {
        st->last_net = net;
        st->cur_net_ord++;
        st->cur_grp_ord = 0U;
    } else {
        st->cur_grp_ord++;
    }
    int is_b = en_lazy_is_beacon(g_ptr);

    if (cfg_en_lazy == 2) {
        uint16_t eid = *(const uint16_t *)(g + fa_en.entity_id_off);
        EnLazyDiagProto *dp = en_lazy_get_diag_proto(st, eid, (uint8_t)is_b, (uint8_t)is_dm);
        if (dp) {
            dp->calls++;
            dp->nsrc_sum += nsrc;
            dp->drain_sum += drain;
        }
    }

    if (is_b && drain > 0.0 && (is_dm || limit >= drain)) {
        int all_eq = 0;
        double sum = en_lazy_scan_beacon_check_avx2(beg, end, fa_en.src_buf_off, drain, limit, &all_eq);
        if (all_eq) {
            EnLazyEntry *ne = en_lazy_find_or_insert(st, g_ptr);
            if (ne) {
                ne->net = net;
                ne->beg = beg;
                ne->end = end;
                ne->limit = limit;
                ne->drain = drain;
                ne->steady_demand = sum;
                ne->is_beacon = 1U;
                ne->last_gd_sum = sum;
                ne->state = EN_LAZY_NORMAL; // promote in useDemand when factor == 1.0
                ne->settle_pending = 2U;    // flag: candidate for BEACON_STEADY
            }
        }
        *(double *)(g + fa_en.demand_total_off) = sum;
        *out_sum = sum;
        return 1;
    }

    if (cfg_en_lazy == 1 && !is_b && is_dm && drain >= 0.0) {
        if (!en_lazy_net_prev_surplus(st, net)) return 0;
        EnLazyEntry *ne = en_lazy_find_or_insert(st, g_ptr);
        if (ne) {
            uint16_t eid = *(const uint16_t *)(g + fa_en.entity_id_off);
            ne->net = net;
            ne->beg = beg;
            ne->end = end;
            ne->limit = limit;
            ne->drain = drain;
            ne->is_beacon = 0U;
            ne->phase = ((uint32_t)eid * 2654435761U ^ st->cur_net_ord * 40503U ^ st->cur_grp_ord) %
                        (uint32_t)cfg_en_lazy_period;
            ne->state = EN_LAZY_NORMAL;
            ne->settle_pending = 3U; // flag: candidate for PREFUNDED entry in useDemand
        }
    }
    return 0;
}

static int fa_en_lazy_gd(void *g, double *out_sum) {
    return fa_en_lazy_gd_impl(g, out_sum);
}

__attribute__((target("avx2")))
static int fa_en_lazy_ud_impl(void *g_ptr, double factor, void *stats) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (!st || !st->in_enm) return 0;
    EnLazyEntry *e = en_lazy_find(st, g_ptr);
    if (!e) return 0;

    uint8_t *g = (uint8_t *)g_ptr;
    if (e->state == EN_LAZY_BEACON_STEADY) {
        if (factor == 1.0) {
            en_lazy_epilogue(g, e->steady_demand, 1.0, stats);
            return 1;
        }
        e->state = EN_LAZY_NORMAL;
        if (st->active_entries > 0U) __atomic_fetch_sub(&st->active_entries, 1U, __ATOMIC_RELAXED);
        return 0;
    }

    if (e->state == EN_LAZY_PREFUNDED) {
        if (!(factor > 1e-9)) {
            if (__builtin_expect(cfg_stats >= 2, 0)) st->st_pf_emerg_flush++;
            futex_lock(&st->lock);
            en_lazy_flush_entry_locked(st, e);
            futex_unlock(&st->lock);
            return 0;
        }
        int surplus_ok = (factor == 1.0) && en_lazy_net_cur_surplus(st, e->net);
        if (!e->settle_pending) {
            if (surplus_ok) {
                e->ticks_elapsed++;
                e->skip_this_tick = 0U;
                en_lazy_epilogue(g, e->est_demand, 1.0, stats);
                return 1;
            }
            if (__builtin_expect(cfg_stats >= 2, 0)) st->st_pf_emerg_flush++;
            futex_lock(&st->lock);
            en_lazy_flush_entry_locked(st, e);
            futex_unlock(&st->lock);
            en_lazy_epilogue(g, e->est_demand, factor, stats);
            return 1;
        }
        // Settle tick
        e->settle_pending = 0U;
        if (surplus_ok) {
            if (e->skip_this_tick == 2U) {
                en_lazy_refill_sparse(e->beg, e->end, fa_en.src_buf_off,
                                      (double)e->funded_mult, st->settle_log, e->nsrc);
                if (__builtin_expect(cfg_stats >= 2, 0)) st->st_pf_sparse_refill++;
            } else {
                en_lazy_refill_dense_avx2(e->beg, e->end, fa_en.src_buf_off, (double)e->funded_mult);
                if (__builtin_expect(cfg_stats >= 2, 0)) st->st_pf_dense_refill++;
            }
            e->est_demand = e->pending_avg;
            e->over_credit = e->pending_credit;
            e->ticks_elapsed = 0U;
            e->last_settle_tick = st->cur_tick;
            if (__builtin_expect(cfg_stats >= 2, 0)) st->st_pf_settles++;
            en_lazy_epilogue(g, e->pending_report, 1.0, stats);
            return 1;
        }
        // Exit lazy mode cleanly
        if (__builtin_expect(cfg_stats >= 2, 0)) st->st_pf_emerg_flush++;
        en_lazy_refill_dense_avx2(e->beg, e->end, fa_en.src_buf_off, 1.0);
        e->state = EN_LAZY_NORMAL;
        e->ticks_elapsed = 0U;
        e->funded_mult = 0U;
        e->over_credit = 0.0;
        if (st->prefunded_count > 0U) st->prefunded_count--;
        if (st->active_entries > 0U) __atomic_fetch_sub(&st->active_entries, 1U, __ATOMIC_RELAXED);
        en_lazy_epilogue(g, e->pending_report, factor, stats);
        return 1;
    }

    // Promotion from NORMAL
    if (e->settle_pending == 2U) {
        e->settle_pending = 0U;
        if (factor == 1.0) {
            e->state = EN_LAZY_BEACON_STEADY;
            __atomic_fetch_add(&st->active_entries, 1U, __ATOMIC_RELAXED);
            if (__builtin_expect(cfg_stats >= 2, 0)) st->st_beacon_entries++;
            en_lazy_epilogue(g, e->steady_demand, 1.0, stats);
            return 1;
        }
        return 0;
    }
    if (e->settle_pending == 3U) {
        e->settle_pending = 0U;
        if (cfg_en_lazy == 1 && factor == 1.0 && en_lazy_net_cur_surplus(st, e->net)) {
            uint32_t M = (uint32_t)cfg_en_lazy_period + 1U;
            double gd_sum = *(const double *)(g + fa_en.demand_total_off);
            en_lazy_prefund_sources_avx2(e->beg, e->end, fa_en.src_buf_off, (double)M);
            e->state = EN_LAZY_PREFUNDED;
            e->funded_mult = (uint8_t)M;
            e->est_demand = (gd_sum >= 0.0) ? gd_sum : 0.0;
            e->over_credit = 0.0;
            e->ticks_elapsed = 0U;
            e->last_settle_tick = st->cur_tick;
            st->prefunded_count++;
            __atomic_fetch_add(&st->active_entries, 1U, __ATOMIC_RELAXED);
            if (__builtin_expect(cfg_stats >= 2, 0)) st->st_pf_entries++;
            en_lazy_epilogue(g, e->est_demand, 1.0, stats);
            return 1;
        }
        return 0;
    }
    return 0;
}

static int fa_en_lazy_ud(void *g, double factor, void *stats) {
    return fa_en_lazy_ud_impl(g, factor, stats);
}

// Invalidation hooks (fast-path zero overhead when active_entries == 0)
static void enl_hook_load(void *mgr, void *deser) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (st && __builtin_expect(cfg_stats >= 2, 0)) st->st_hk_load++;
    en_lazy_flush_all();
    orig_enl_load(mgr, deser);
}

static void enl_hook_insert(void *g, void *es, void *ent) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (st && __atomic_load_n(&st->active_entries, __ATOMIC_RELAXED) != 0U) {
        if (__builtin_expect(cfg_stats >= 2, 0)) st->st_hk_insert++;
        en_lazy_flush_group(g);
        void *old_g = *(void *const *)((const uint8_t *)es + fa_en_lazy.es_grp_off);
        if (old_g && old_g != g) en_lazy_flush_group(old_g);
    }
    orig_enl_insert(g, es, ent);
}

static void enl_hook_remove(void *g, void *es, void *ent, void *out) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (st && __atomic_load_n(&st->active_entries, __ATOMIC_RELAXED) != 0U) {
        if (__builtin_expect(cfg_stats >= 2, 0)) st->st_hk_remove++;
        en_lazy_flush_group(g);
    }
    orig_enl_remove(g, es, ent, out);
}

static void enl_hook_rnet(void *g, void *sn) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (st && __atomic_load_n(&st->active_entries, __ATOMIC_RELAXED) != 0U) {
        if (__builtin_expect(cfg_stats >= 2, 0)) st->st_hk_rnet++;
        en_lazy_flush_group(g);
    }
    orig_enl_rnet(g, sn);
}

static void enl_hook_dtor(void *g) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (st && __atomic_load_n(&st->active_entries, __ATOMIC_RELAXED) != 0U) {
        if (__builtin_expect(cfg_stats >= 2, 0)) st->st_hk_dtor++;
        en_lazy_flush_group(g);
    }
    orig_enl_dtor(g);
}

static void enl_hook_set_bsz(void *es, double bsz) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (st && __atomic_load_n(&st->active_entries, __ATOMIC_RELAXED) != 0U) {
        void *g = *(void *const *)((const uint8_t *)es + fa_en_lazy.es_grp_off);
        if (g) {
            if (__builtin_expect(cfg_stats >= 2, 0)) st->st_hk_bsz++;
            en_lazy_flush_group(g);
        }
    }
    orig_enl_set_bsz(es, bsz);
}

static void enl_hook_set_avail(void *es, double e) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (st && __atomic_load_n(&st->active_entries, __ATOMIC_RELAXED) != 0U) {
        void *g = *(void *const *)((const uint8_t *)es + fa_en_lazy.es_grp_off);
        if (g) {
            if (__builtin_expect(cfg_stats >= 2, 0)) st->st_hk_avail++;
            en_lazy_flush_group(g);
        }
    }
    orig_enl_set_avail(es, e);
}

static void enl_hook_merge(void *a, void *b) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (st && __atomic_load_n(&st->active_entries, __ATOMIC_RELAXED) != 0U) {
        if (__builtin_expect(cfg_stats >= 2, 0)) st->st_hk_topo++;
        en_lazy_flush_all();
    }
    orig_enl_merge(a, b);
}

static void enl_hook_add_conn(void *a, void *b) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (st && __atomic_load_n(&st->active_entries, __ATOMIC_RELAXED) != 0U) {
        if (__builtin_expect(cfg_stats >= 2, 0)) st->st_hk_topo++;
        en_lazy_flush_all();
    }
    orig_enl_add_conn(a, b);
}

static void enl_hook_rem_conn(void *a, void *b) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (st && __atomic_load_n(&st->active_entries, __ATOMIC_RELAXED) != 0U) {
        if (__builtin_expect(cfg_stats >= 2, 0)) st->st_hk_topo++;
        en_lazy_flush_all();
    }
    orig_enl_rem_conn(a, b);
}

static void enl_hook_save(const void *map, void *ser, void *obs) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (st && __atomic_load_n(&st->active_entries, __ATOMIC_RELAXED) != 0U) {
        if (__builtin_expect(cfg_stats >= 2, 0)) st->st_hk_save++;
        en_lazy_flush_all();
    }
    orig_enl_save(map, ser, obs);
}

#define EN_LAZY_PATCH(target, orig_var, detour_fn) do { \
    void *tr = fa_build_trampoline((target).addr, (target).len); \
    if (tr && fa_patch_entry_jmp((target).addr, (void *)(detour_fn))) { \
        *(void **)&(orig_var) = tr; \
        fa_en_lazy.hooks_installed++; \
    } else { \
        fa_en_lazy.hooks_failed++; \
    } \
} while (0)

static void fa_en_lazy_install_hooks(void) {
    if (!cfg_target_proc || cfg_en_lazy <= 0 || !fa_en_lazy.valid || !fa_has_avx2()) return;
    fa_en_lazy.hooks_installed = 0U;
    fa_en_lazy.hooks_failed = 0U;
    EN_LAZY_PATCH(fa_en_lazy.enm_load,      orig_enl_load,      enl_hook_load);
    EN_LAZY_PATCH(fa_en_lazy.esg_insert,    orig_enl_insert,    enl_hook_insert);
    EN_LAZY_PATCH(fa_en_lazy.esg_remove,    orig_enl_remove,    enl_hook_remove);
    EN_LAZY_PATCH(fa_en_lazy.esg_rem_net,   orig_enl_rnet,      enl_hook_rnet);
    EN_LAZY_PATCH(fa_en_lazy.esg_dtor,      orig_enl_dtor,      enl_hook_dtor);
    EN_LAZY_PATCH(fa_en_lazy.es_set_bsz,    orig_enl_set_bsz,   enl_hook_set_bsz);
    EN_LAZY_PATCH(fa_en_lazy.es_set_avail,  orig_enl_set_avail, enl_hook_set_avail);
    EN_LAZY_PATCH(fa_en_lazy.enet_merge,    orig_enl_merge,     enl_hook_merge);
    EN_LAZY_PATCH(fa_en_lazy.esub_add_conn, orig_enl_add_conn,  enl_hook_add_conn);
    EN_LAZY_PATCH(fa_en_lazy.esub_rem_conn, orig_enl_rem_conn,  enl_hook_rem_conn);
    EN_LAZY_PATCH(fa_en_lazy.map_save,      orig_enl_save,      enl_hook_save);
    if (fa_en_lazy.hooks_failed == 0U && en_lazy_ensure_state() != NULL) {
        en_lazy_active = 1;
    }
}

static void fa_en_lazy_atfork_child(void) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (!st) return;
    st->lock = 0;
    st->in_enm = 0;
}

static void fa_en_lazy_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    buf[0] = '\0';
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    if (!st) {
        snprintf(buf, cap,
            "[FA EN LAZY] mode=%d v=%d bcn_v=%d on=%d err=%d hk=%u(fail=%u) K=%d min=%d\n",
            cfg_en_lazy, fa_en_lazy.valid, fa_en_lazy.beacon_valid, en_lazy_active,
            fa_en_lazy.fail_step, fa_en_lazy.hooks_installed, fa_en_lazy.hooks_failed,
            cfg_en_lazy_period, cfg_en_lazy_min);
        return;
    }
    snprintf(buf, cap,
        "[FA EN LAZY] mode=%d v=%d bcn_v=%d on=%d hk=%u(fail=%u) K=%d min=%d "
        "bcn=[ent=%lu,hit=%lu,chk=%lu,mm=%lu,ud_mm=%lu] "
        "pf=[ent=%lu,skip=%lu,settle=%lu(sp=%lu,dn=%lu),flush=%lu] "
        "hk_cnt=[ld=%lu,ins=%lu,rem=%lu,rn=%lu,dt=%lu,bsz=%lu,av=%lu,tp=%lu,sv=%lu]\n",
        cfg_en_lazy, fa_en_lazy.valid, fa_en_lazy.beacon_valid, en_lazy_active,
        fa_en_lazy.hooks_installed, fa_en_lazy.hooks_failed,
        cfg_en_lazy_period, cfg_en_lazy_min,
        (unsigned long)st->st_beacon_entries, (unsigned long)st->st_beacon_hits,
        (unsigned long)st->st_beacon_chk, (unsigned long)st->st_beacon_mm,
        (unsigned long)st->st_beacon_ud_mm,
        (unsigned long)st->st_pf_entries, (unsigned long)st->st_pf_skips,
        (unsigned long)st->st_pf_settles, (unsigned long)st->st_pf_sparse_refill,
        (unsigned long)st->st_pf_dense_refill, (unsigned long)st->st_pf_emerg_flush,
        (unsigned long)st->st_hk_load, (unsigned long)st->st_hk_insert,
        (unsigned long)st->st_hk_remove, (unsigned long)st->st_hk_rnet,
        (unsigned long)st->st_hk_dtor, (unsigned long)st->st_hk_bsz,
        (unsigned long)st->st_hk_avail, (unsigned long)st->st_hk_topo,
        (unsigned long)st->st_hk_save);
}

#ifdef FA_TESTING
void fa_test_en_lazy_setup(int mode, int period, int min_nsrc, uintptr_t flatmap_fn) {
    cfg_en_lazy = mode;
    cfg_en_lazy_period = period;
    cfg_en_lazy_min = min_nsrc;
    fa_en.drain_applied_off = 0x90U;
    fa_en.drain_off         = 0x58U;
    fa_en.var_buf_off       = 0x61U;
    fa_en.limit_off         = 0x48U;
    fa_en.sources_beg_off   = 0x28U;
    fa_en.sources_end_off   = 0x30U;
    fa_en.demand_total_off  = 0x88U;
    fa_en.src_buf_off       = 0x20U;
    fa_en.entity_id_off     = 0x08U;
    fa_en.grp_subs_beg_off  = 0x10U;
    fa_en.grp_subs_end_off  = 0x18U;
    fa_en.sub_parent_off    = 0x38U;
    fa_en.flatmap_sub_fn    = flatmap_fn;
    fa_en_lazy.mgr_tick_off      = 0x40U;
    fa_en_lazy.es_grp_off        = 0x18U;
    fa_en_lazy.net_input_off     = 0x20U;
    fa_en_lazy.net_usage_off     = 0x68U;
    fa_en_lazy.in_acc_energy_off = 0x00U;
    fa_en_lazy.in_prim_prod_off  = 0x10U;
    fa_en_lazy.in_sec_prod_off   = 0x18U;
    fa_en_lazy.in_tert_prod_off  = 0x20U;
    fa_en_lazy.in_solar_prod_off = 0x28U;
    fa_en_lazy.in_prim_dem_off   = 0x30U;
    fa_en_lazy.in_sec_dem_off    = 0x38U;
    fa_en_lazy.us_tert_prod_off  = 0x40U;
    fa_en_lazy.us_prim_dem_off   = 0x50U;
    fa_en_lazy.us_sec_dem_off    = 0x58U;
    cfg_en_sparse_thresh = 25;
    EnLazyState *st = en_lazy_ensure_state();
    if (st) {
        uint32_t *lb = st->settle_log;
        uint32_t lcap = st->settle_log_cap;
        memset(st, 0, sizeof(*st));
        st->settle_log = lb;
        st->settle_log_cap = lcap;
    }
    en_lazy_active = 1;
}
void fa_test_en_lazy_set_beacon(uintptr_t vec_addr, uintptr_t bcn_vt) {
    fa_en_lazy.entity_proto_vec_addr = vec_addr;
    fa_en_lazy.beacon_vtable = bcn_vt;
    fa_en_lazy.beacon_valid = 1;
}
void fa_test_en_lazy_begin(void *mgr) { fa_en_lazy_begin_enm(mgr); }
void fa_test_en_lazy_end(void *mgr)   { fa_en_lazy_end_enm(mgr); }
int  fa_test_en_lazy_gd(void *g, double *out_sum) { return fa_en_lazy_gd(g, out_sum); }
int  fa_test_en_lazy_ud(void *g, double f, void *stats) { return fa_en_lazy_ud(g, f, stats); }
uint64_t fa_test_en_lazy_hits(void) { return en_lazy_st ? en_lazy_st->st_beacon_hits : 0U; }
void fa_test_en_lazy_flush_group(void *g) { en_lazy_flush_group(g); }
void fa_test_en_lazy_flush_all(void) { en_lazy_flush_all(); }
uint32_t fa_test_en_lazy_active_entries(void) {
    EnLazyState *st = __atomic_load_n(&en_lazy_st, __ATOMIC_ACQUIRE);
    return st ? st->active_entries : 0U;
}
#endif

#ifdef __clang__
#pragma STDC FP_CONTRACT DEFAULT
#else
#pragma GCC pop_options
#endif
#else
static void fa_en_lazy_install_hooks(void) {}
static void fa_en_lazy_format_stats(char *buf, size_t cap) { if (buf && cap) buf[0] = '\0'; }
static void fa_en_lazy_atfork_child(void) {}
static void fa_en_lazy_begin_enm(void *mgr) { (void)mgr; }
static void fa_en_lazy_end_enm(void *mgr) { (void)mgr; }
static int  fa_en_lazy_is_handled_for_window(void *g) { (void)g; return 0; }
static int  fa_en_lazy_gd(void *g, double *out_sum) { (void)g; (void)out_sum; return 0; }
static int  fa_en_lazy_ud(void *g, double factor, void *stats) { (void)g; (void)factor; (void)stats; return 0; }
#endif
