// ============================================================================
// Transport-line group scheduling (FA_TL_SCHEDULE)
//
// Modes:
//   0 = off (no patch, no overhead)
//   1 = live bounded suffix promotion (two-bank ordered output streams)
//   2 = shadow + sampled per-group traces + independence/output audit + replay
//   3 = Pass A census (boundaries only, W outputs, native order)
//   4 = two-bank identity control (same live stub & 2W outputs, H forced to 0)
//
// Scalar x86-64 only. Zero heap allocations or logging on worker hot paths.
// ============================================================================

#if defined(__x86_64__)
#include <stddef.h>
#include <time.h>

#define FA_TL_MAX_W 64U
#define FA_TL_MAX_WIN 256U
#define FA_TL_SAMPLE_MAX_N 65536U
#define FA_TL_AUDIT_SAMPLE_LIMIT 8U
#define FA_TL_HASH_CAP (1U << 19) // 524,288 entries (8 MiB, allocated only in mode 2)

enum {
    FA_TL_PLAN_OK           = 0,
    FA_TL_PLAN_BAD_W        = 1,
    FA_TL_PLAN_TOO_SMALL    = 2,
    FA_TL_PLAN_NO_HEAVY     = 3,
    FA_TL_PLAN_TOO_MANY     = 4,
    FA_TL_PLAN_INVALID_GRP  = 5
};

typedef struct __attribute__((aligned(64))) {
    uintptr_t published_owner; // offset 0
    uint32_t  H;               // offset 8
    uint32_t  P;               // offset 12
    uint32_t  S;               // offset 16
    uint32_t  W;               // offset 20
    uintptr_t bank_boundary;   // offset 24 (out_beg + 56 * W)
    uint64_t  bank_stride;     // offset 32 (56 * W)
    uint32_t  promoted[FA_TL_MAX_WIN]; // offset 40
    uint32_t  rest[FA_TL_MAX_WIN];     // offset 40 + 1024 = 1064
} FaTlLivePlan;

static FaTlLivePlan fa_tl_live_plan;
static uint32_t     tl_slot_state = 0U; // 0=IDLE, 1=PREPARING, 2=PUBLISHED, 3=FINISHING
static uintptr_t    tl_slot_owner = 0U;
static uint32_t     tl_slot_real_w = 0U;
static int          tl_slot_two_bank = 0;

// ============================================================================
// Pure Bounded Planner & Selector (shared by live modes, shadow, and tests)
// ============================================================================

static int fa_tl_build_plan_pure(
    uintptr_t mgr,
    const uint8_t *const *active_groups,
    uint64_t N,
    uint32_t W,
    uint32_t win_cap,
    uint32_t thresh,
    const FaTlScheduleInfo *info,
    FaTlLivePlan *out_plan,
    uint32_t *out_reason)
{
    if (out_reason) *out_reason = FA_TL_PLAN_BAD_W;
    if (!out_plan) return 0;
    out_plan->H = 0U;
    out_plan->P = 0U;
    out_plan->S = 0U;
    out_plan->W = W;
    if (W < 2U || W > FA_TL_MAX_W) return 0;
    if (!active_groups || !info) {
        if (out_reason) *out_reason = FA_TL_PLAN_INVALID_GRP;
        return 0;
    }
    if (N < 4ULL * (uint64_t)W || N >= 0xffffffffULL) {
        if (out_reason) *out_reason = FA_TL_PLAN_TOO_SMALL;
        return 0;
    }
    if (win_cap == 0U || win_cap > FA_TL_MAX_WIN) win_cap = FA_TL_MAX_WIN;
    uint64_t half = N >> 1;
    uint32_t S = (half < (uint64_t)win_cap) ? (uint32_t)half : win_cap;
    uint32_t P = (uint32_t)(N - (uint64_t)S);
    uintptr_t expected_ctx = mgr + info->mgr_common_ctx_off;
    uint32_t H = 0U, R = 0U;

    for (uint32_t i = P; i < (uint32_t)N; i++) {
        const uint8_t *g = active_groups[i];
        if (!g || ((uintptr_t)g & 7U) != 0U) {
            if (out_reason) *out_reason = FA_TL_PLAN_INVALID_GRP;
            return 0;
        }
        uintptr_t g_mgr = 0, g_ctx = 0, g_cur = 0, s_next = 0, s_prev = 0;
        uint64_t g_all = 0, g_act = 0;
        uint32_t g_ord = 0;
        memcpy(&g_ctx,  g + info->grp_ctx_off,      8);
        memcpy(&g_mgr,  g + info->grp_mgr_off,      8);
        memcpy(&g_all,  g + info->grp_all_cnt_off,  8);
        memcpy(&g_ord,  g + info->grp_order_off,    4);
        memcpy(&g_act,  g + info->grp_act_cnt_off,  8);
        memcpy(&s_next, g + info->grp_act_sent_off, 8);
        memcpy(&s_prev, g + info->grp_act_sent_off + 8U, 8);
        memcpy(&g_cur,  g + info->grp_cursor_off,   8);
        uintptr_t sent_addr = (uintptr_t)(g + info->grp_act_sent_off);
        if (g_mgr != mgr || g_ctx != expected_ctx || g_ord != i || g_cur != 0U ||
            g_act == 0ULL || g_act > g_all ||
            s_next == sent_addr || s_prev == sent_addr || s_next == 0U || s_prev == 0U) {
            if (out_reason) *out_reason = FA_TL_PLAN_INVALID_GRP;
            return 0;
        }
        if (g_act >= (uint64_t)thresh) {
            if (H >= W) {
                if (out_reason) *out_reason = FA_TL_PLAN_TOO_MANY;
                return 0;
            }
            out_plan->promoted[H++] = i;
        } else {
            out_plan->rest[R++] = i;
        }
    }

    if (H == 0U) {
        if (out_reason) *out_reason = FA_TL_PLAN_NO_HEAVY;
        return 0;
    }
    out_plan->H = H;
    out_plan->P = P;
    out_plan->S = S;
    out_plan->W = W;
    if (out_reason) *out_reason = FA_TL_PLAN_OK;
    return 1;
}

static inline void fa_tl_select_pure(const FaTlLivePlan *p, uint64_t q, uint32_t w,
                                     uint32_t *out_idx, uint32_t *out_bank) {
    if (!p || p->H == 0U) {
        if (out_idx)  *out_idx  = (uint32_t)q;
        if (out_bank) *out_bank = w;
        return;
    }
    if (q < (uint64_t)p->H) {
        if (out_idx)  *out_idx  = p->promoted[q];
        if (out_bank) *out_bank = w;
        return;
    }
    uint64_t j = q - (uint64_t)p->H;
    if (j < (uint64_t)p->P) {
        if (out_idx)  *out_idx  = (uint32_t)j;
        if (out_bank) *out_bank = p->W + w;
        return;
    }
    if (out_idx)  *out_idx  = p->rest[j - (uint64_t)p->P];
    if (out_bank) *out_bank = p->W + w;
}

// ============================================================================
// Trampoline & Patching State
// ============================================================================

typedef void (*FaTlPrepFn)(void *mgr, uint64_t tick, uint32_t w);
typedef void (*FaTlUpdFn)(void *mgr, uint32_t w);
typedef void (*FaTlFinFn)(void *mgr);

static FaTlPrepFn tl_orig_prep = NULL;
static FaTlUpdFn  tl_orig_upd  = NULL;
static FaTlFinFn  tl_orig_fin  = NULL;
static uint8_t   *tl_stub_page = NULL;

typedef struct __attribute__((aligned(64))) {
    uint64_t t_in;
    uint64_t t_out;
    uint32_t entered;
    uint32_t groups;
    uint64_t actions;
    uint8_t  pad[32];
} FaTlWorkerRec;

typedef struct {
    uintptr_t line;
    uint32_t  grp;
    uint32_t  gen;
} FaTlHashEnt;

typedef struct {
    uint32_t q;
    uint32_t orig_idx;
    uint32_t worker;
    uint32_t act_cnt;
    uint64_t active_cnt;
    uint64_t total_cnt;
    uint64_t t_start;
    uint64_t t_end;
} FaTlGrpTrace;

typedef struct {
    uint64_t phases;
    uint64_t phases_w1;
    uint64_t phases_mt;
    uint64_t phases_promoted;
    uint64_t phases_no_move;
    uint64_t w_hist[65];
    uint64_t n_sum;
    uint64_t n_max;
    uint64_t req_sum;
    uint64_t plan_reason[6];
    uint64_t plan_h_sum;
    uint64_t plan_ns_sum;
    uint64_t prep_ns_sum;
    uint64_t submit_ns_sum;
    uint64_t span_ns_sum;
    uint64_t join_ns_sum;
    uint64_t fin_ns_sum;
    uint64_t startup_spread_ns_sum;
    uint64_t exit_spread_ns_sum;
    uint64_t idle_area_ns_sum;
    uint64_t idle_div_w_ns_sum;
    uint64_t busy_workers_sum;
    uint64_t empty_workers_sum;
    uint64_t total_actions;
    uint64_t total_pairs;
    uint64_t nonempty_outputs;
    // Checks & audits
    uint64_t chk_phases_out;
    uint64_t chk_phases_vec;
    uint64_t chk_bad_ticket;
    uint64_t chk_bad_order;
    uint64_t chk_bad_action;
    uint64_t chk_bad_ctx_cur;
    uint64_t chk_bad_perm;
    uint64_t chk_indep_phases;
    uint64_t chk_indep_lines;
    uint64_t chk_indep_links;
    uint64_t chk_cross_direct;
    uint64_t chk_cross_side;
    uint64_t chk_cross_split;
    uint64_t chk_shadow_merges;
    uint64_t chk_shadow_mm;
    uint64_t chk_dropped_traces;
    // Offline replay (mode 2)
    uint64_t rep_phases;
    uint64_t rep_obs_span_sum;
    uint64_t rep_nat_span_sum;
    uint64_t rep_nat_sim_sum;
    uint64_t rep_b256_64_sum;
    uint64_t rep_b256_64_hits;
    uint64_t rep_b512_32_sum;
    uint64_t rep_b512_32_hits;
    uint64_t rep_part64_sum;
    uint64_t rep_lpt_sum;
    uint64_t rep_floor_sum;
    uint64_t rep_last_in_half2;
    uint64_t rep_last_in_s256;
    uint64_t rep_last_act_sum;
} FaTlStats;

static FaTlStats     tl_stats;
static FaTlWorkerRec tl_workers[FA_TL_MAX_W];
static uint64_t      tl_cur_t_prep_in = 0, tl_cur_t_prep_out = 0;
static uint64_t      tl_cur_t_fin_in = 0, tl_cur_t_fin_out = 0;
static uint32_t      tl_cur_w = 0;
static uint64_t      tl_cur_n = 0;
static uintptr_t     tl_cur_mgr = 0;
static int           tl_cur_sampled = 0;
static int           tl_cur_trace_overflow = 0;
static uint32_t      tl_cur_trace_n = 0;
static FaTlGrpTrace *tl_trace_buf = NULL;
static FaTlHashEnt  *tl_audit_ht = NULL;
static uint32_t      tl_audit_gen = 0U;

static __thread int      tls_tl_worker_idx = -1;
static __thread uint32_t tls_tl_last_q = 0U;
static __thread uint64_t tls_tl_last_act = 0ULL;
static __thread uint64_t tls_tl_last_tot = 0ULL;
static __thread uint64_t tls_tl_last_t0 = 0ULL;
static __thread uint64_t tls_tl_last_a0 = 0ULL;

static inline uint64_t fa_tl_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void fa_tl_schedule_atfork_child(void) {
    __atomic_store_n(&fa_tl_live_plan.published_owner, 0ULL, __ATOMIC_RELEASE);
    fa_tl_live_plan.H = 0U;
    __atomic_store_n(&tl_slot_state, 0U, __ATOMIC_RELEASE);
    tl_slot_owner = 0U;
    tl_slot_real_w = 0U;
    tl_slot_two_bank = 0;
    tls_tl_worker_idx = -1;
    tl_cur_sampled = 0;
    tl_cur_trace_n = 0U;
}

// ============================================================================
// Minimal x86-64 Code Emitter & Checked Patch/Rollback Helpers
// ============================================================================

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   pos;
    int      oom;
} FaTlEmit;

static inline void tl_u8(FaTlEmit *e, uint8_t b) {
    if (e->pos + 1U > e->cap) { e->oom = 1; return; }
    e->buf[e->pos++] = b;
}

static inline void tl_u32(FaTlEmit *e, uint32_t v) {
    if (e->pos + 4U > e->cap) { e->oom = 1; return; }
    memcpy(e->buf + e->pos, &v, 4);
    e->pos += 4U;
}

static inline void tl_u64(FaTlEmit *e, uint64_t v) {
    if (e->pos + 8U > e->cap) { e->oom = 1; return; }
    memcpy(e->buf + e->pos, &v, 8);
    e->pos += 8U;
}

static inline void tl_bytes(FaTlEmit *e, const void *src, size_t n) {
    if (e->pos + n > e->cap) { e->oom = 1; return; }
    memcpy(e->buf + e->pos, src, n);
    e->pos += n;
}

static inline void tl_align16(FaTlEmit *e) {
    while (e->pos & 15U) tl_u8(e, 0x90);
}

static inline uintptr_t tl_pc(const FaTlEmit *e) {
    return (uintptr_t)(e->buf + e->pos);
}

static void tl_jmp_abs(FaTlEmit *e, uintptr_t target) {
    tl_u8(e, 0xff); tl_u8(e, 0x25); tl_u32(e, 0U);
    tl_u64(e, (uint64_t)target);
}

static void tl_call_fn(FaTlEmit *e, uintptr_t fn) {
    tl_u8(e, 0x48); tl_u8(e, 0xb8); tl_u64(e, (uint64_t)fn); // movabs rax, fn
    tl_u8(e, 0xff); tl_u8(e, 0xd0);                           // call rax
}

static void tl_patch_rel8(FaTlEmit *e, size_t jcc_disp_off, size_t target_pos) {
    intptr_t d = (intptr_t)target_pos - (intptr_t)(jcc_disp_off + 1U);
    if (d < -128 || d > 127) { e->oom = 1; return; }
    e->buf[jcc_disp_off] = (uint8_t)(int8_t)d;
}

static uintptr_t fa_tl_emit_live_stub(
    FaTlEmit *e,
    const FaTlLivePlan *plan,
    const uint8_t *select_orig,
    size_t select_len,
    uintptr_t select_resume)
{
    tl_align16(e);
    uintptr_t stub = tl_pc(e);

    // movabs r8, plan
    tl_u8(e, 0x49); tl_u8(e, 0xb8); tl_u64(e, (uint64_t)(uintptr_t)plan);
    // mov r9, [r8 + OFF_OWNER]
    tl_bytes(e, "\x4d\x8b\x08", 3);
    // cmp r9, [rbp - 0x30]
    tl_bytes(e, "\x4c\x3b\x4d\xd0", 4);
    // jne .replay
    tl_u8(e, 0x75); size_t j_re1 = e->pos; tl_u8(e, 0);

    // mov r9d, [r8 + OFF_H]
    tl_bytes(e, "\x45\x8b\x48", 3); tl_u8(e, (uint8_t)offsetof(FaTlLivePlan, H));
    // test r9d, r9d
    tl_bytes(e, "\x45\x85\xc9", 3);
    // jz .replay
    tl_u8(e, 0x74); size_t j_re2 = e->pos; tl_u8(e, 0);

    // cmp rax, r9
    tl_bytes(e, "\x4c\x39\xc8", 3);
    // jae .ordinary
    tl_u8(e, 0x73); size_t j_ord = e->pos; tl_u8(e, 0);

    // Promoted path: eax = plan->promoted[rax]
    tl_bytes(e, "\x41\x8b\x84\x80", 4); tl_u32(e, (uint32_t)offsetof(FaTlLivePlan, promoted));
    // jmp .replay
    tl_u8(e, 0xeb); size_t j_re3 = e->pos; tl_u8(e, 0);

    // .ordinary:
    size_t lbl_ord = e->pos;
    // cmp rbx, [r8 + OFF_BANK_BOUNDARY]
    tl_bytes(e, "\x49\x3b\x58", 3); tl_u8(e, (uint8_t)offsetof(FaTlLivePlan, bank_boundary));
    // jae .bank_ok
    tl_u8(e, 0x73); size_t j_bok = e->pos; tl_u8(e, 0);
    // add rbx, [r8 + OFF_BANK_STRIDE]
    tl_bytes(e, "\x49\x03\x58", 3); tl_u8(e, (uint8_t)offsetof(FaTlLivePlan, bank_stride));
    // mov [rbp - 0x38], rbx
    tl_bytes(e, "\x48\x89\x5d\xc8", 4);

    // .bank_ok:
    size_t lbl_bok = e->pos;
    // sub rax, r9
    tl_bytes(e, "\x4c\x29\xc8", 3);
    // mov r10d, [r8 + OFF_P]
    tl_bytes(e, "\x45\x8b\x50", 3); tl_u8(e, (uint8_t)offsetof(FaTlLivePlan, P));
    // cmp rax, r10
    tl_bytes(e, "\x4c\x39\xd0", 3);
    // jb .replay
    tl_u8(e, 0x72); size_t j_re4 = e->pos; tl_u8(e, 0);
    // sub rax, r10
    tl_bytes(e, "\x4c\x29\xd0", 3);
    // mov eax, [r8 + OFF_REST + rax*4]
    tl_bytes(e, "\x41\x8b\x84\x80", 4); tl_u32(e, (uint32_t)offsetof(FaTlLivePlan, rest));

    // .replay:
    size_t lbl_re = e->pos;
    tl_patch_rel8(e, j_re1, lbl_re);
    tl_patch_rel8(e, j_re2, lbl_re);
    tl_patch_rel8(e, j_re3, lbl_re);
    tl_patch_rel8(e, j_re4, lbl_re);
    tl_patch_rel8(e, j_ord, lbl_ord);
    tl_patch_rel8(e, j_bok, lbl_bok);

    tl_bytes(e, select_orig, select_len);
    tl_jmp_abs(e, select_resume);
    return stub;
}

static uint8_t *fa_tl_alloc_near(uintptr_t anchor) {
    const uintptr_t step = 16ULL << 20;
    const uintptr_t max_off = 1792ULL << 20;
    for (uintptr_t off = step; off <= max_off; off += step) {
        uintptr_t cand[2] = { anchor + off, (anchor > off) ? (anchor - off) : 0ULL };
        for (int i = 0; i < 2; i++) {
            if (cand[i] < 0x10000ULL) continue;
            void *p = mmap((void *)(cand[i] & ~4095ULL), 4096U,
                           PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (p != MAP_FAILED) return (uint8_t *)p;
        }
    }
    return NULL;
}

static int fa_tl_patch_bytes_checked(uintptr_t addr, const uint8_t *bytes, size_t len, int *did_write) {
    if (did_write) *did_write = 0;
    uintptr_t pg = addr & ~4095ULL;
    size_t plen = (((addr + len) + 4095ULL) & ~4095ULL) - pg;
    fa_hook_expect(addr, len, FA_HOOK_PATCH);
    if (!fa_hook_unprotect(addr, (void *)pg, plen, PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
    memcpy((void *)addr, bytes, len);
    if (did_write) *did_write = 1;
    int prot_ok = (mprotect((void *)pg, plen, PROT_READ | PROT_EXEC) == 0);
    __builtin___clear_cache((char *)addr, (char *)(addr + len));
    return prot_ok;
}

static int fa_tl_patch_rel32_jmp(uintptr_t addr, size_t site_len, uintptr_t target, int *did_write) {
    if (did_write) *did_write = 0;
    if (site_len < 5U || site_len > 24U) return 0;
    int64_t rel = (int64_t)target - (int64_t)(addr + 5U);
    if (rel < INT32_MIN || rel > INT32_MAX) return 0;
    uint8_t patch[24];
    patch[0] = 0xe9;
    int32_t r32 = (int32_t)rel;
    memcpy(patch + 1, &r32, 4);
    for (size_t i = 5U; i < site_len; i++) patch[i] = 0x90;
    return fa_tl_patch_bytes_checked(addr, patch, site_len, did_write);
}

static int fa_tl_patch_abs_jmp_checked(uintptr_t addr, void *target, int *did_write) {
    uint8_t patch[14];
    patch[0] = 0xff; patch[1] = 0x25;
    memset(patch + 2, 0, 4);
    uint64_t taddr = (uint64_t)(uintptr_t)target;
    memcpy(patch + 6, &taddr, 8);
    fa_hook_expect(addr, 14U, FA_HOOK_ENTRY);
    return fa_tl_patch_bytes_checked(addr, patch, 14U, did_write);
}

// ============================================================================
// Mode 2 Diagnostic Callbacks, Independence Audit & Offline Replay
// ============================================================================

static void fa_tl_diag_pre_group(uintptr_t mgr, uint64_t q, const uint8_t *const *A,
                                 uint64_t N, const uint8_t *O) {
    (void)mgr;
    if (!tl_cur_sampled) return;
    int w = tls_tl_worker_idx;
    if (w < 0 || (uint32_t)w >= FA_TL_MAX_W || !A || q >= N) return;
    const uint8_t *g = A[q];
    if (!g) return;
    uint64_t act = 0, tot = 0, a0 = 0;
    memcpy(&act, g + fa_tl_sched.grp_act_cnt_off, 8);
    memcpy(&tot, g + fa_tl_sched.grp_all_cnt_off, 8);
    if (O) memcpy(&a0, O + fa_tl_sched.out_fin_cnt_off, 8);
    tls_tl_last_q = (uint32_t)q;
    tls_tl_last_act = act;
    tls_tl_last_tot = tot;
    tls_tl_last_a0 = a0;
    tls_tl_last_t0 = fa_tl_now_ns();
}

static void fa_tl_diag_post_group(uintptr_t mgr, const uint8_t *g, const uint8_t *O) {
    (void)mgr;
    if (!tl_cur_sampled || !tl_trace_buf) return;
    int w = tls_tl_worker_idx;
    if (w < 0 || (uint32_t)w >= FA_TL_MAX_W || !g) return;
    uint64_t t1 = fa_tl_now_ns();
    uint64_t a1 = 0;
    uint32_t ord = 0;
    if (O) memcpy(&a1, O + fa_tl_sched.out_fin_cnt_off, 8);
    memcpy(&ord, g + fa_tl_sched.grp_order_off, 4);
    uint32_t idx = __atomic_fetch_add(&tl_cur_trace_n, 1U, __ATOMIC_RELAXED);
    if (idx < FA_TL_SAMPLE_MAX_N) {
        FaTlGrpTrace *tr = &tl_trace_buf[idx];
        tr->q = tls_tl_last_q;
        tr->orig_idx = ord;
        tr->worker = (uint32_t)w;
        tr->act_cnt = (a1 >= tls_tl_last_a0) ? (uint32_t)(a1 - tls_tl_last_a0) : 0U;
        tr->active_cnt = tls_tl_last_act;
        tr->total_cnt = tls_tl_last_tot;
        tr->t_start = tls_tl_last_t0;
        tr->t_end = t1;
    } else {
        tl_cur_trace_overflow = 1;
    }
    tl_workers[w].groups++;
    if (a1 >= tls_tl_last_a0) tl_workers[w].actions += (a1 - tls_tl_last_a0);
}

static inline uint32_t fa_tl_hash_ptr(uintptr_t p) {
    uint64_t x = (uint64_t)p;
    x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27; x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return (uint32_t)x & (FA_TL_HASH_CAP - 1U);
}

static int fa_tl_ht_put(uintptr_t line, uint32_t grp) {
    if (!tl_audit_ht || !line) return 0;
    uint32_t idx = fa_tl_hash_ptr(line);
    for (uint32_t p = 0; p < 64U; p++) {
        FaTlHashEnt *he = &tl_audit_ht[idx];
        if (he->gen != tl_audit_gen) {
            he->line = line; he->grp = grp; he->gen = tl_audit_gen;
            return 1;
        }
        if (he->line == line) return (he->grp == grp);
        idx = (idx + 1U) & (FA_TL_HASH_CAP - 1U);
    }
    return 0;
}

static int fa_tl_ht_get(uintptr_t line, uint32_t *out_grp) {
    if (!tl_audit_ht || !line) return 0;
    uint32_t idx = fa_tl_hash_ptr(line);
    for (uint32_t p = 0; p < 64U; p++) {
        const FaTlHashEnt *he = &tl_audit_ht[idx];
        if (he->gen != tl_audit_gen) return 0;
        if (he->line == line) { *out_grp = he->grp; return 1; }
        idx = (idx + 1U) & (FA_TL_HASH_CAP - 1U);
    }
    return 0;
}

static void fa_tl_run_independence_audit(const uint8_t *const *A, uint64_t N) {
    if (!tl_audit_ht || N == 0ULL || N > FA_TL_SAMPLE_MAX_N) return;
    tl_audit_gen++;
    if (tl_audit_gen == 0U) {
        memset(tl_audit_ht, 0, FA_TL_HASH_CAP * sizeof(FaTlHashEnt));
        tl_audit_gen = 1U;
    }
    const FaTlScheduleInfo *in = &fa_tl_sched;
    uint64_t lines_seen = 0, links_seen = 0;

    // Pass 1: map every line in each group's all-lines list to group index
    for (uint32_t i = 0; i < (uint32_t)N; i++) {
        const uint8_t *g = A[i];
        if (!g) continue;
        uintptr_t sent = (uintptr_t)(g + in->grp_all_sent_off);
        uintptr_t cur = 0;
        memcpy(&cur, (const void *)sent, 8);
        uint32_t steps = 0;
        while (cur && cur != sent && steps < 200000U) {
            uintptr_t line = cur - in->line_all_hook_off;
            fa_tl_ht_put(line, i);
            lines_seen++;
            memcpy(&cur, (const void *)cur, 8);
            steps++;
        }
    }

    // Pass 2: verify direct connections, side inputs, and splitter pointers stay inside group
    for (uint32_t i = 0; i < (uint32_t)N; i++) {
        const uint8_t *g = A[i];
        if (!g) continue;
        uintptr_t sent = (uintptr_t)(g + in->grp_all_sent_off);
        uintptr_t cur = 0;
        memcpy(&cur, (const void *)sent, 8);
        uint32_t steps = 0;
        while (cur && cur != sent && steps < 200000U) {
            const uint8_t *line = (const uint8_t *)(cur - in->line_all_hook_off);
            uintptr_t oc = 0, ic = 0, sb = 0, se = 0;
            uint32_t og = 0;
            memcpy(&oc, line + in->line_out_conn_off, 8);
            memcpy(&ic, line + in->line_in_conn_off, 8);
            if (oc) {
                links_seen++;
                if (fa_tl_ht_get(oc, &og) && og != i) tl_stats.chk_cross_direct++;
            }
            if (ic) {
                links_seen++;
                if (fa_tl_ht_get(ic, &og) && og != i) tl_stats.chk_cross_direct++;
            }
            memcpy(&sb, line + in->line_side_beg_off, 8);
            memcpy(&se, line + in->line_side_end_off, 8);
            if (sb && se >= sb && (se - sb) <= 4096U && ((se - sb) & 7U) == 0U) {
                size_t sc = (se - sb) >> 3;
                for (size_t k = 0; k < sc; k++) {
                    uintptr_t sl = 0;
                    memcpy(&sl, (const void *)(sb + k * 8U), 8);
                    if (sl) {
                        links_seen++;
                        if (fa_tl_ht_get(sl, &og) && og != i) tl_stats.chk_cross_side++;
                    }
                }
            }
            memcpy(&cur, (const void *)cur, 8);
            steps++;
        }
    }
    tl_stats.chk_indep_phases++;
    tl_stats.chk_indep_lines += lines_seen;
    tl_stats.chk_indep_links += links_seen;
}

static uint64_t fa_tl_sim_span(const uint64_t *d, const uint32_t *order, uint32_t n,
                               uint32_t W, const uint64_t *init_t) {
    if (n == 0U || W == 0U) return 0ULL;
    uint64_t wt[FA_TL_MAX_W];
    if (W > FA_TL_MAX_W) W = FA_TL_MAX_W;
    for (uint32_t w = 0; w < W; w++) wt[w] = init_t ? init_t[w] : 0ULL;
    for (uint32_t k = 0; k < n; k++) {
        uint32_t best_w = 0U;
        uint64_t best_t = wt[0];
        for (uint32_t w = 1U; w < W; w++) {
            if (wt[w] < best_t) { best_t = wt[w]; best_w = w; }
        }
        uint32_t idx = order ? order[k] : k;
        wt[best_w] += d[idx];
    }
    uint64_t mx = 0ULL;
    for (uint32_t w = 0; w < W; w++) if (wt[w] > mx) mx = wt[w];
    return mx;
}

static uint64_t fa_tl_sim_suffix(const uint64_t *d, const uint64_t *act, uint32_t n, uint32_t W,
                                 uint32_t win_cap, uint32_t thresh, uint32_t max_h, int *out_hit) {
    if (out_hit) *out_hit = 0;
    if (n < 4U * W || W < 2U) return fa_tl_sim_span(d, NULL, n, W, NULL);
    uint32_t S = n >> 1;
    if (S > win_cap) S = win_cap;
    uint32_t P = n - S;
    uint32_t H = 0U;
    for (uint32_t i = P; i < n; i++) if (act[i] >= thresh) H++;
    if (H == 0U || H > max_h) return fa_tl_sim_span(d, NULL, n, W, NULL);
    if (out_hit) *out_hit = 1;
    // Simulate directly without allocating giant array
    uint64_t wt[FA_TL_MAX_W];
    for (uint32_t w = 0; w < W; w++) wt[w] = 0ULL;
    for (uint32_t i = P; i < n; i++) {
        if (act[i] >= thresh) {
            uint32_t bw = 0; for (uint32_t w = 1; w < W; w++) if (wt[w] < wt[bw]) bw = w;
            wt[bw] += d[i];
        }
    }
    for (uint32_t i = 0; i < P; i++) {
        uint32_t bw = 0; for (uint32_t w = 1; w < W; w++) if (wt[w] < wt[bw]) bw = w;
        wt[bw] += d[i];
    }
    for (uint32_t i = P; i < n; i++) {
        if (act[i] < thresh) {
            uint32_t bw = 0; for (uint32_t w = 1; w < W; w++) if (wt[w] < wt[bw]) bw = w;
            wt[bw] += d[i];
        }
    }
    uint64_t mx = 0ULL;
    for (uint32_t w = 0; w < W; w++) if (wt[w] > mx) mx = wt[w];
    return mx;
}

static void fa_tl_sort_desc(uint64_t *a, uint32_t n) {
    if (n < 2U) return;
    for (uint32_t start = n >> 1; start > 0; ) {
        start--;
        uint32_t root = start;
        for (;;) {
            uint32_t child = (root << 1) + 1U;
            if (child >= n) break;
            if (child + 1U < n && a[child] > a[child + 1U]) child++;
            if (a[root] <= a[child]) break;
            uint64_t t = a[root]; a[root] = a[child]; a[child] = t;
            root = child;
        }
    }
    for (uint32_t end = n; end > 1U; ) {
        end--;
        uint64_t t = a[end]; a[end] = a[0]; a[0] = t;
        uint32_t root = 0;
        for (;;) {
            uint32_t child = (root << 1) + 1U;
            if (child >= end) break;
            if (child + 1U < end && a[child] > a[child + 1U]) child++;
            if (a[root] <= a[child]) break;
            uint64_t t2 = a[root]; a[root] = a[child]; a[child] = t2;
            root = child;
        }
    }
}

static void fa_tl_run_offline_replay(uint32_t W, uint64_t obs_span) {
    uint32_t tn = __atomic_load_n(&tl_cur_trace_n, __ATOMIC_ACQUIRE);
    if (tl_cur_trace_overflow || tn == 0U || tn != tl_cur_n || tn > FA_TL_SAMPLE_MAX_N || W < 2U || W > FA_TL_MAX_W) {
        if (tl_cur_trace_overflow) tl_stats.chk_dropped_traces++;
        return;
    }
    static uint64_t d_arr[FA_TL_SAMPLE_MAX_N];
    static uint64_t a_arr[FA_TL_SAMPLE_MAX_N];
    static uint64_t s_arr[FA_TL_SAMPLE_MAX_N];
    uint64_t t0_min = UINT64_MAX;
    for (uint32_t w = 0; w < W; w++) {
        if (tl_workers[w].entered && tl_workers[w].t_in < t0_min) t0_min = tl_workers[w].t_in;
    }
    if (t0_min == UINT64_MAX) return;
    uint64_t init_t[FA_TL_MAX_W];
    for (uint32_t w = 0; w < W; w++) {
        init_t[w] = tl_workers[w].entered ? (tl_workers[w].t_in - t0_min) : 0ULL;
    }
    uint64_t d_sum = 0, d_max = 0, last_end = 0;
    uint32_t last_idx = 0;
    uint64_t last_act = 0;
    memset(d_arr, 0, tn * sizeof(uint64_t));
    memset(a_arr, 0, tn * sizeof(uint64_t));
    for (uint32_t i = 0; i < tn; i++) {
        const FaTlGrpTrace *tr = &tl_trace_buf[i];
        if (tr->orig_idx >= tn) { tl_stats.chk_bad_ticket++; return; }
        uint64_t dur = (tr->t_end >= tr->t_start) ? (tr->t_end - tr->t_start) : 0ULL;
        d_arr[tr->orig_idx] = dur;
        a_arr[tr->orig_idx] = tr->active_cnt;
        s_arr[tr->orig_idx] = dur;
        d_sum += dur;
        if (dur > d_max) d_max = dur;
        if (tr->t_end > last_end) {
            last_end = tr->t_end;
            last_idx = tr->orig_idx;
            last_act = tr->active_cnt;
        }
    }
    tl_stats.rep_phases++;
    tl_stats.rep_obs_span_sum += obs_span;
    tl_stats.rep_nat_span_sum += fa_tl_sim_span(d_arr, NULL, tn, W, init_t);
    tl_stats.rep_nat_sim_sum  += fa_tl_sim_span(d_arr, NULL, tn, W, NULL);
    int h1 = 0, h2 = 0;
    tl_stats.rep_b256_64_sum  += fa_tl_sim_suffix(d_arr, a_arr, tn, W, 256U, 64U, W, &h1);
    tl_stats.rep_b512_32_sum  += fa_tl_sim_suffix(d_arr, a_arr, tn, W, 512U, 32U, W, &h2);
    tl_stats.rep_b256_64_hits += (uint64_t)h1;
    tl_stats.rep_b512_32_hits += (uint64_t)h2;
    int h3 = 0;
    tl_stats.rep_part64_sum   += fa_tl_sim_suffix(d_arr, a_arr, tn, W, tn, 64U, tn, &h3);
    fa_tl_sort_desc(s_arr, tn);
    tl_stats.rep_lpt_sum      += fa_tl_sim_span(s_arr, NULL, tn, W, NULL);
    uint64_t fl = d_sum / W;
    if (d_max > fl) fl = d_max;
    tl_stats.rep_floor_sum    += fl;
    if (last_idx >= (tn >> 1)) tl_stats.rep_last_in_half2++;
    if (tn > 256U && last_idx >= tn - 256U) tl_stats.rep_last_in_s256++;
    tl_stats.rep_last_act_sum += last_act;
}

static void fa_tl_audit_outputs(const uint8_t *M) {
    const FaTlScheduleInfo *in = &fa_tl_sched;
    uintptr_t obeg = 0, oend = 0;
    memcpy(&obeg, M + in->mgr_out_beg_off, 8);
    memcpy(&oend, M + in->mgr_out_end_off, 8);
    if (!obeg || oend < obeg) return;
    size_t n_out = (oend - obeg) / in->out_stride;
    tl_stats.chk_phases_out++;
    for (size_t w = 0; w < n_out; w++) {
        const uint8_t *o = (const uint8_t *)(obeg + w * in->out_stride);
        uintptr_t ab = 0, ae = 0, pb = 0, pe = 0;
        uint64_t fin_cnt = 0;
        memcpy(&ab, o + in->out_act_beg_off, 8);
        memcpy(&ae, o + in->out_act_end_off, 8);
        memcpy(&fin_cnt, o + in->out_fin_cnt_off, 8);
        memcpy(&pb, o + in->out_pair_beg_off, 8);
        memcpy(&pe, o + in->out_pair_end_off, 8);
        size_t n_act = (ae >= ab) ? ((ae - ab) / in->action_stride) : 0U;
        size_t n_pair = (pe >= pb) ? ((pe - pb) / in->pair_stride) : 0U;
        if (n_act != fin_cnt) tl_stats.chk_bad_action++;
        if (n_pair > 0U) tl_stats.nonempty_outputs++;
        tl_stats.total_actions += n_act;
        tl_stats.total_pairs += n_pair;
        uint64_t prev_key = 0, sum_cnt = 0;
        for (size_t k = 0; k < n_pair; k++) {
            uint64_t key = 0, cnt = 0;
            memcpy(&key, (const void *)(pb + k * in->pair_stride), 8);
            memcpy(&cnt, (const void *)(pb + k * in->pair_stride + 8U), 8);
            if (cnt == 0ULL) tl_stats.chk_bad_action++;
            if (k > 0U && key <= prev_key) tl_stats.chk_bad_order++;
            prev_key = key;
            sum_cnt += cnt;
        }
        if (sum_cnt != fin_cnt) tl_stats.chk_bad_action++;
    }
}

// ============================================================================
// Wrapped Manager Entry Points
// ============================================================================

static void fa_tl_wrap_prepare(void *M_ptr, uint64_t tick, uint32_t W) {
    uint8_t *M = (uint8_t *)M_ptr;
    const FaTlScheduleInfo *in = &fa_tl_sched;

    // Modes 1 & 4: two-bank live / identity control
    if (cfg_tl_schedule == 1 || cfg_tl_schedule == 4) {
        int is_mt = (__builtin_return_address(0) == (void *)in->mt_runner_prep_ret);
        uintptr_t vptr = 0;
        memcpy(&vptr, M, 8);
        uint32_t expected = 0U;
        if (is_mt && W >= 2U && W <= FA_TL_MAX_W && vptr == in->vptr_mgr &&
            __atomic_compare_exchange_n(&tl_slot_state, &expected, 1U, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            tl_slot_owner = (uintptr_t)M;
            tl_slot_real_w = W;
            tl_slot_two_bank = 1;
            tl_orig_prep(M_ptr, tick, 2U * W);

            uintptr_t pv = 0, map = 0, obeg = 0, oend = 0, abeg = 0, aend = 0;
            uint64_t claim = 0, mtick = 0;
            uint8_t rem = 0, uip = 0;
            memcpy(&pv,   M, 8);
            memcpy(&map,  M + in->mgr_map_off, 8);
            if (map) memcpy(&mtick, (const uint8_t *)map + in->map_tick_off, 8);
            memcpy(&abeg, M + in->mgr_act_beg_off, 8);
            memcpy(&aend, M + in->mgr_act_end_off, 8);
            memcpy(&rem,  M + in->mgr_remerge_off, 1);
            memcpy(&uip,  M + in->mgr_upd_in_prog_off, 1);
            memcpy(&obeg, M + in->mgr_out_beg_off, 8);
            memcpy(&oend, M + in->mgr_out_end_off, 8);
            memcpy(&claim, M + in->mgr_claim_off, 8);

            int ok = (pv == in->vptr_mgr && map != 0 && mtick == tick &&
                      uip == 1U && rem == 0U && claim == 0ULL &&
                      abeg && aend >= abeg && ((aend - abeg) & 7U) == 0U &&
                      obeg && oend >= obeg && ((oend - obeg) == (size_t)(2U * W) * in->out_stride));
            if (ok) {
                uint64_t N = (aend - abeg) >> 3;
                uint32_t reason = 0U;
                int built = fa_tl_build_plan_pure((uintptr_t)M, (const uint8_t *const *)abeg,
                                                  N, W, cfg_tl_sched_win, cfg_tl_sched_thresh,
                                                  in, &fa_tl_live_plan, &reason);
                if (built) {
                    fa_tl_live_plan.bank_stride = (uint64_t)W * (uint64_t)in->out_stride;
                    fa_tl_live_plan.bank_boundary = obeg + fa_tl_live_plan.bank_stride;
                    if (cfg_tl_schedule == 4) {
                        // Two-bank identity control: force H = 0
                        fa_tl_live_plan.H = 0U;
                    }
                    __atomic_store_n(&fa_tl_live_plan.published_owner, (uintptr_t)M, __ATOMIC_RELEASE);
                    if (cfg_stats >= 2) {
                        tl_stats.phases++;
                        tl_stats.phases_mt++;
                        tl_stats.plan_h_sum += fa_tl_live_plan.H;
                        if (fa_tl_live_plan.H > 0U) tl_stats.phases_promoted++;
                        else tl_stats.phases_no_move++;
                        tl_stats.plan_reason[reason < 6U ? reason : 0U]++;
                    }
                } else {
                    fa_tl_live_plan.H = 0U;
                    __atomic_store_n(&fa_tl_live_plan.published_owner, 0ULL, __ATOMIC_RELEASE);
                    if (cfg_stats >= 2) {
                        tl_stats.phases++;
                        tl_stats.phases_mt++;
                        tl_stats.phases_no_move++;
                        tl_stats.plan_reason[reason < 6U ? reason : 0U]++;
                    }
                }
            } else {
                fa_tl_live_plan.H = 0U;
                __atomic_store_n(&fa_tl_live_plan.published_owner, 0ULL, __ATOMIC_RELEASE);
            }
            __atomic_store_n(&tl_slot_state, 2U, __ATOMIC_RELEASE);
            return;
        }
        tl_orig_prep(M_ptr, tick, W);
        return;
    }

    // Modes 2 & 3: census / shadow
    uint64_t t0 = fa_tl_now_ns();
    tl_orig_prep(M_ptr, tick, W);
    uint64_t t1 = fa_tl_now_ns();

    tl_cur_mgr = (uintptr_t)M;
    tl_cur_w = W;
    tl_cur_t_prep_in = t0;
    tl_cur_t_prep_out = t1;
    tl_stats.phases++;
    tl_stats.prep_ns_sum += (t1 >= t0) ? (t1 - t0) : 0ULL;
    if (W <= 64U) tl_stats.w_hist[W]++;
    if (W <= 1U) tl_stats.phases_w1++;
    else tl_stats.phases_mt++;

    uintptr_t abeg = 0, aend = 0;
    uint64_t req = 0;
    memcpy(&abeg, M + in->mgr_act_beg_off, 8);
    memcpy(&aend, M + in->mgr_act_end_off, 8);
    memcpy(&req,  M + in->mgr_req_cnt_off, 8);
    uint64_t N = (abeg && aend >= abeg) ? ((aend - abeg) >> 3) : 0ULL;
    tl_cur_n = N;
    tl_stats.n_sum += N;
    if (N > tl_stats.n_max) tl_stats.n_max = N;
    tl_stats.req_sum += req;
    memset(tl_workers, 0, sizeof(tl_workers));

    tl_cur_sampled = 0;
    tl_cur_trace_overflow = 0;
    __atomic_store_n(&tl_cur_trace_n, 0U, __ATOMIC_RELEASE);

    if (cfg_tl_schedule == 2 && W >= 2U && W <= FA_TL_MAX_W && N > 0ULL && abeg) {
        uint64_t p0 = fa_tl_now_ns();
        FaTlLivePlan tmp;
        uint32_t reason = 0U;
        int built = fa_tl_build_plan_pure((uintptr_t)M, (const uint8_t *const *)abeg,
                                          N, W, cfg_tl_sched_win, cfg_tl_sched_thresh,
                                          in, &tmp, &reason);
        uint64_t p1 = fa_tl_now_ns();
        tl_stats.plan_ns_sum += (p1 >= p0) ? (p1 - p0) : 0ULL;
        tl_stats.plan_reason[reason < 6U ? reason : 0U]++;
        if (built) {
            tl_stats.phases_promoted++;
            tl_stats.plan_h_sum += tmp.H;
        } else {
            tl_stats.phases_no_move++;
        }

        if ((tl_stats.phases & 63ULL) == 1ULL && N <= FA_TL_SAMPLE_MAX_N) {
            tl_cur_sampled = 1;
            if (tl_stats.chk_indep_phases < FA_TL_AUDIT_SAMPLE_LIMIT) {
                fa_tl_run_independence_audit((const uint8_t *const *)abeg, N);
            }
        }
    }
}

static void fa_tl_wrap_update(void *M_ptr, uint32_t w) {
    if (w < FA_TL_MAX_W) {
        tl_workers[w].t_in = fa_tl_now_ns();
        tl_workers[w].entered = 1U;
    }
    int prev = tls_tl_worker_idx;
    if (cfg_tl_schedule == 2) tls_tl_worker_idx = (int)w;
    tl_orig_upd(M_ptr, w);
    if (cfg_tl_schedule == 2) tls_tl_worker_idx = prev;
    if (w < FA_TL_MAX_W) {
        tl_workers[w].t_out = fa_tl_now_ns();
    }
}

static void fa_tl_wrap_finish(void *M_ptr) {
    uint8_t *M = (uint8_t *)M_ptr;
    const int is_live = (cfg_tl_schedule == 1 || cfg_tl_schedule == 4);
    int own_slot = 0;
    if (is_live && __atomic_load_n(&tl_slot_state, __ATOMIC_ACQUIRE) == 2U &&
        tl_slot_owner == (uintptr_t)M) {
        __atomic_store_n(&fa_tl_live_plan.published_owner, 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&tl_slot_state, 3U, __ATOMIC_RELEASE);
        own_slot = 1;
    }

    if (is_live) {
        tl_orig_fin(M_ptr);
        if (own_slot) {
            tl_slot_owner = 0U;
            tl_slot_two_bank = 0;
            __atomic_store_n(&tl_slot_state, 0U, __ATOMIC_RELEASE);
        }
        return;
    }

    // Modes 2 & 3
    tl_cur_t_fin_in = fa_tl_now_ns();
    uint32_t W = tl_cur_w;
    if (W > FA_TL_MAX_W) W = FA_TL_MAX_W;
    uint64_t t_first_in = UINT64_MAX, t_last_in = 0;
    uint64_t t_first_out = UINT64_MAX, t_last_out = 0;
    uint64_t busy = 0, empty = 0;
    for (uint32_t w = 0; w < W; w++) {
        if (!tl_workers[w].entered) continue;
        if (tl_workers[w].t_in < t_first_in) t_first_in = tl_workers[w].t_in;
        if (tl_workers[w].t_in > t_last_in)  t_last_in  = tl_workers[w].t_in;
        if (tl_workers[w].t_out < t_first_out) t_first_out = tl_workers[w].t_out;
        if (tl_workers[w].t_out > t_last_out)  t_last_out  = tl_workers[w].t_out;
        if (cfg_tl_schedule == 2) {
            if (tl_workers[w].groups > 0U) busy++;
            else empty++;
        }
    }
    uint64_t obs_span = 0ULL;
    if (W >= 2U && t_first_in != UINT64_MAX && t_last_out >= t_first_in) {
        obs_span = t_last_out - t_first_in;
        tl_stats.submit_ns_sum += (t_first_in >= tl_cur_t_prep_out) ? (t_first_in - tl_cur_t_prep_out) : 0ULL;
        tl_stats.span_ns_sum   += obs_span;
        tl_stats.join_ns_sum   += (tl_cur_t_fin_in >= t_last_out) ? (tl_cur_t_fin_in - t_last_out) : 0ULL;
        tl_stats.startup_spread_ns_sum += (t_last_in >= t_first_in) ? (t_last_in - t_first_in) : 0ULL;
        tl_stats.exit_spread_ns_sum    += (t_last_out >= t_first_out) ? (t_last_out - t_first_out) : 0ULL;
        uint64_t idle_area = 0ULL;
        for (uint32_t w = 0; w < W; w++) {
            if (tl_workers[w].entered && t_last_out >= tl_workers[w].t_out) {
                idle_area += (t_last_out - tl_workers[w].t_out);
            }
        }
        tl_stats.idle_area_ns_sum += idle_area;
        tl_stats.idle_div_w_ns_sum += idle_area / W;
        tl_stats.busy_workers_sum += busy;
        tl_stats.empty_workers_sum += empty;
    }

    fa_tl_audit_outputs(M);
    if (cfg_tl_schedule == 2 && tl_cur_sampled) {
        fa_tl_run_offline_replay(W, obs_span);
        tl_cur_sampled = 0;
    }

    tl_orig_fin(M_ptr);
    tl_cur_t_fin_out = fa_tl_now_ns();
    tl_stats.fin_ns_sum += (tl_cur_t_fin_out >= tl_cur_t_fin_in) ? (tl_cur_t_fin_out - tl_cur_t_fin_in) : 0ULL;
}

// ============================================================================
// Installer (with rollback verification)
// ============================================================================

static void install_tl_schedule_detour(void) {
    const FaTlScheduleInfo *in = &fa_tl_sched;
    if (cfg_tl_schedule < 1 || cfg_tl_schedule > 4) {
        tl_schedule_inactive_reason = 1U;
        return;
    }
    if (!in->valid) {
        tl_schedule_inactive_reason = 2U;
        return;
    }
    memset(&tl_stats, 0, sizeof(tl_stats));
    memset(&fa_tl_live_plan, 0, sizeof(fa_tl_live_plan));
    tl_slot_state = 0U;
    tl_slot_owner = 0U;

    const int is_live = (cfg_tl_schedule == 1 || cfg_tl_schedule == 4);
    const int is_diag = (cfg_tl_schedule == 2);

    if (is_diag) {
        tl_trace_buf = (FaTlGrpTrace *)mmap(NULL, FA_TL_SAMPLE_MAX_N * sizeof(FaTlGrpTrace),
                                            PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        tl_audit_ht  = (FaTlHashEnt *)mmap(NULL, FA_TL_HASH_CAP * sizeof(FaTlHashEnt),
                                           PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tl_trace_buf == MAP_FAILED) tl_trace_buf = NULL;
        if (tl_audit_ht == MAP_FAILED)  tl_audit_ht  = NULL;
    }

    uint8_t *page = NULL;
    uintptr_t live_stub = 0, pre_stub = 0, post_stub = 0;
    if (is_live || is_diag) {
        page = fa_tl_alloc_near(in->select_addr);
        if (!page) {
            tl_schedule_inactive_reason = 3U;
            return;
        }
        memset(page, 0xcc, 4096U);
        FaTlEmit e = { page, 4096U, 0, 0 };
        if (is_live) {
            live_stub = fa_tl_emit_live_stub(&e, &fa_tl_live_plan,
                                             in->select_orig, in->select_len, in->select_resume);
        } else {
            // Mode 2 pre-group stub: save caller-saved regs, call fa_tl_diag_pre_group(M, q, A, N, O)
            tl_align16(&e);
            pre_stub = tl_pc(&e);
            tl_bytes(&e, "\x50\x51\x52\x56\x57\x41\x50\x41\x51\x41\x52\x41\x53", 13);
            tl_bytes(&e, "\x48\x8b\x7d\xd0", 4);     // mov rdi, [rbp-0x30] (M)
            tl_bytes(&e, "\x48\x89\xc6", 3);         // mov rsi, rax (q)
            tl_bytes(&e, "\x48\x89\xca", 3);         // mov rdx, rcx (A) -- wait: rdx is N, rcx is A!
            // Re-order cleanly: r8=rbx(O), rcx=rdx(N), rdx=rcx(A), rsi=rax(q), rdi=[rbp-0x30]
            e.pos -= 3U;
            tl_bytes(&e, "\x49\x89\xd8", 3);         // mov r8, rbx (O)
            tl_bytes(&e, "\x48\x87\xca", 3);         // xchg rcx, rdx -> rdx=A, rcx=N
            tl_call_fn(&e, (uintptr_t)&fa_tl_diag_pre_group);
            tl_bytes(&e, "\x41\x5b\x41\x5a\x41\x59\x41\x58\x5f\x5e\x5a\x59\x58", 13);
            tl_bytes(&e, in->select_orig, in->select_len);
            tl_jmp_abs(&e, in->select_resume);

            // Mode 2 post-group stub: save caller-saved regs, call fa_tl_diag_post_group(M, G, O)
            tl_align16(&e);
            post_stub = tl_pc(&e);
            tl_bytes(&e, "\x50\x51\x52\x56\x57\x41\x50\x41\x51\x41\x52\x41\x53", 13);
            tl_bytes(&e, "\x48\x8b\x7d\xd0", 4);     // mov rdi, [rbp-0x30] (M)
            tl_bytes(&e, "\x4c\x89\xee", 3);         // mov rsi, r13 (G)
            tl_bytes(&e, "\x48\x89\xda", 3);         // mov rdx, rbx (O)
            tl_call_fn(&e, (uintptr_t)&fa_tl_diag_post_group);
            tl_bytes(&e, "\x41\x5b\x41\x5a\x41\x59\x41\x58\x5f\x5e\x5a\x59\x58", 13);
            tl_bytes(&e, in->post_orig, in->post_len);
            tl_jmp_abs(&e, in->post_resume);
        }
        if (e.oom || mprotect(page, 4096U, PROT_READ | PROT_EXEC) != 0) {
            munmap(page, 4096U);
            tl_schedule_inactive_reason = 3U;
            return;
        }
        __builtin___clear_cache((char *)page, (char *)(page + e.pos));
    }

    uint8_t orig_prep[14], orig_upd[14], orig_fin[14];
    memcpy(orig_prep, (const void *)in->prep_addr, 14);
    memcpy(orig_upd,  (const void *)in->upd_addr,  14);
    memcpy(orig_fin,  (const void *)in->fin_addr,  14);

    tl_orig_prep = (FaTlPrepFn)fa_build_trampoline(in->prep_addr, in->prep_len);
    tl_orig_fin  = (FaTlFinFn)fa_build_trampoline(in->fin_addr,   in->fin_len);
    if (!is_live) {
        tl_orig_upd = (FaTlUpdFn)fa_build_trampoline(in->upd_addr, in->upd_len);
    }
    if (!tl_orig_prep || !tl_orig_fin || (!is_live && !tl_orig_upd)) {
        if (page) munmap(page, 4096U);
        tl_schedule_inactive_reason = 3U;
        return;
    }

    int w_prep = 0, w_upd = 0, w_fin = 0, w_sel = 0, w_post = 0;
    int ok = 1;
    ok = ok && fa_tl_patch_abs_jmp_checked(in->prep_addr, (void *)&fa_tl_wrap_prepare, &w_prep);
    if (!is_live) {
        ok = ok && fa_tl_patch_abs_jmp_checked(in->upd_addr, (void *)&fa_tl_wrap_update, &w_upd);
    }
    ok = ok && fa_tl_patch_abs_jmp_checked(in->fin_addr, (void *)&fa_tl_wrap_finish, &w_fin);
    if (is_live) {
        ok = ok && fa_tl_patch_rel32_jmp(in->select_addr, in->select_len, live_stub, &w_sel);
    } else if (is_diag) {
        ok = ok && fa_tl_patch_rel32_jmp(in->select_addr, in->select_len, pre_stub, &w_sel);
        ok = ok && fa_tl_patch_rel32_jmp(in->post_addr,   in->post_len,   post_stub, &w_post);
    }

    if (ok) {
        tl_stub_page = page;
        tl_schedule_active = 1;
        return;
    }

    int dummy = 0;
    if (w_post) fa_tl_patch_bytes_checked(in->post_addr,   in->post_orig,   in->post_len,   &dummy);
    if (w_sel)  fa_tl_patch_bytes_checked(in->select_addr, in->select_orig, in->select_len, &dummy);
    if (w_fin)  fa_tl_patch_bytes_checked(in->fin_addr,    orig_fin,        14U,            &dummy);
    if (w_upd)  fa_tl_patch_bytes_checked(in->upd_addr,    orig_upd,        14U,            &dummy);
    if (w_prep) fa_tl_patch_bytes_checked(in->prep_addr,   orig_prep,       14U,            &dummy);
    if (page) munmap(page, 4096U);
    tl_schedule_inactive_reason = 3U;
}

static void fa_tl_schedule_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    if (!tl_schedule_active) {
        snprintf(buf, cap, "[FA TL] inactive req=%d reason=%u valid=%u bid=%u err=%u\n",
                 cfg_tl_schedule, (unsigned)tl_schedule_inactive_reason,
                 (unsigned)fa_tl_sched.valid, (unsigned)fa_tl_sched.build_id_ok,
                 (unsigned)fa_tl_sched.fail_step);
        return;
    }
    const FaTlStats *s = &tl_stats;
    double np = s->phases ? (double)s->phases : 1.0;
    double nmt = s->phases_mt ? (double)s->phases_mt : 1.0;
    double nrep = s->rep_phases ? (double)s->rep_phases : 1.0;
    int n = snprintf(buf, cap,
        "[FA TL] mode=%d phases=%lu(mt=%lu,w1=%lu) avg_N=%.1f max_N=%lu avg_req=%.2f promoted=%lu no_move=%lu avg_H=%.2f actions=%lu pairs=%lu ne_out=%lu\n"
        "[FA TL WORK] prep=%.1fus submit=%.1fus span=%.1fus join=%.1fus fin=%.1fus serial=%.1fus startup_spr=%.1fus exit_spr=%.1fus idle_div_w=%.1fus busy_w=%.2f empty_w=%.2f\n"
        "[FA TL PLAN] ok=%lu bad_w=%lu small=%lu no_heavy=%lu too_many=%lu invalid=%lu avg_plan=%.2fus\n"
        "[FA TL CHECK] out_ph=%lu bad_tkt=%lu bad_ord=%lu bad_act=%lu indep_ph=%lu lines=%lu links=%lu cross_dir=%lu cross_side=%lu cross_spl=%lu drop_tr=%lu\n",
        cfg_tl_schedule, (unsigned long)s->phases, (unsigned long)s->phases_mt, (unsigned long)s->phases_w1,
        (double)s->n_sum / np, (unsigned long)s->n_max, (double)s->req_sum / np,
        (unsigned long)s->phases_promoted, (unsigned long)s->phases_no_move,
        s->phases_promoted ? ((double)s->plan_h_sum / (double)s->phases_promoted) : 0.0,
        (unsigned long)s->total_actions, (unsigned long)s->total_pairs, (unsigned long)s->nonempty_outputs,
        (double)s->prep_ns_sum / (np * 1000.0),
        (double)s->submit_ns_sum / (nmt * 1000.0),
        (double)s->span_ns_sum / (nmt * 1000.0),
        (double)s->join_ns_sum / (nmt * 1000.0),
        (double)s->fin_ns_sum / (np * 1000.0),
        (double)(s->prep_ns_sum + s->fin_ns_sum) / (np * 1000.0),
        (double)s->startup_spread_ns_sum / (nmt * 1000.0),
        (double)s->exit_spread_ns_sum / (nmt * 1000.0),
        (double)s->idle_div_w_ns_sum / (nmt * 1000.0),
        (double)s->busy_workers_sum / nmt,
        (double)s->empty_workers_sum / nmt,
        (unsigned long)s->plan_reason[0], (unsigned long)s->plan_reason[1],
        (unsigned long)s->plan_reason[2], (unsigned long)s->plan_reason[3],
        (unsigned long)s->plan_reason[4], (unsigned long)s->plan_reason[5],
        (double)s->plan_ns_sum / (np * 1000.0),
        (unsigned long)s->chk_phases_out, (unsigned long)s->chk_bad_ticket,
        (unsigned long)s->chk_bad_order, (unsigned long)s->chk_bad_action,
        (unsigned long)s->chk_indep_phases, (unsigned long)s->chk_indep_lines,
        (unsigned long)s->chk_indep_links, (unsigned long)s->chk_cross_direct,
        (unsigned long)s->chk_cross_side, (unsigned long)s->chk_cross_split,
        (unsigned long)s->chk_dropped_traces);
    if (cfg_tl_schedule == 2 && s->rep_phases > 0 && n > 0 && (size_t)n < cap) {
        n += snprintf(buf + n, cap - (size_t)n,
            "[FA TL REPLAY] n=%lu obs=%.1fus nat_init=%.1fus nat_sim=%.1fus b256_64=%.1fus(h=%lu) b512_32=%.1fus(h=%lu) part64=%.1fus lpt=%.1fus floor=%.1fus last_h2=%lu last_s256=%lu last_act=%.1f\n",
            (unsigned long)s->rep_phases,
            (double)s->rep_obs_span_sum / (nrep * 1000.0),
            (double)s->rep_nat_span_sum / (nrep * 1000.0),
            (double)s->rep_nat_sim_sum / (nrep * 1000.0),
            (double)s->rep_b256_64_sum / (nrep * 1000.0), (unsigned long)s->rep_b256_64_hits,
            (double)s->rep_b512_32_sum / (nrep * 1000.0), (unsigned long)s->rep_b512_32_hits,
            (double)s->rep_part64_sum / (nrep * 1000.0),
            (double)s->rep_lpt_sum / (nrep * 1000.0),
            (double)s->rep_floor_sum / (nrep * 1000.0),
            (unsigned long)s->rep_last_in_half2,
            (unsigned long)s->rep_last_in_s256,
            (double)s->rep_last_act_sum / nrep);
    }
    if (n > 0 && (size_t)n >= cap) buf[cap - 1U] = '\0';
}

#ifdef FA_TESTING
int fa_test_tl_build_plan(uintptr_t mgr, const uint8_t *const *active_groups,
                          uint64_t N, uint32_t W, uint32_t win_cap, uint32_t thresh,
                          const FaTlScheduleInfo *info, FaTlLivePlan *out_plan,
                          uint32_t *out_reason) {
    return fa_tl_build_plan_pure(mgr, active_groups, N, W, win_cap, thresh, info, out_plan, out_reason);
}

void fa_test_tl_select(const FaTlLivePlan *p, uint64_t q, uint32_t w,
                       uint32_t *out_idx, uint32_t *out_bank) {
    fa_tl_select_pure(p, q, w, out_idx, out_bank);
}

uintptr_t fa_test_tl_emit_live_stub(uint8_t *buf, size_t cap,
                                    const FaTlLivePlan *plan,
                                    const uint8_t *select_orig, size_t select_len,
                                    uintptr_t select_resume) {
    FaTlEmit e = { buf, cap, 0, 0 };
    uintptr_t stub = fa_tl_emit_live_stub(&e, plan, select_orig, select_len, select_resume);
    return e.oom ? 0ULL : stub;
}
#endif

#else
static void fa_tl_schedule_atfork_child(void) {}
static void install_tl_schedule_detour(void) {}
static void fa_tl_schedule_format_stats(char *buf, size_t cap) {
    if (buf && cap) buf[0] = '\0';
}
#endif
