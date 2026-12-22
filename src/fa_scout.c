// ============================================================================
// Dedicated Self-Calibrating Scout / Helper Prefetch Thread (FA_SCOUT)
// Replaces FA_EOL_OPT. Kept alongside FA_CB_OPT.
// Universal across Factorio 1.1, 2.0, 2.1+ and arbitrary Linux x86-64 CPUs.
// ============================================================================

#include <cpuid.h>
#include <stddef.h>
#include <x86intrin.h>

enum {
    SCOUT_JOB_EOL = 1,
    SCOUT_JOB_ENM = 2,
    SCOUT_JOB_FFM = 3
};

enum {
    SCOUT2_JOB_RING = 1,
    SCOUT2_JOB_FFM  = 2
};

#define SCOUT_RING_SIZE 4096U
#define SCOUT_RING_MASK (SCOUT_RING_SIZE - 1U)
#define SCOUT_RING_ESG  0xFFFEU

typedef struct {
    uintptr_t node;
    uint16_t  plan_idx;
    uint16_t  epoch16;
    uint32_t  pad;
} ScoutRingItem;

typedef struct __attribute__((aligned(64))) {
    void     *arr;
    void    **iter_ptr;
    void     *mgr_ptr;
    uint64_t  mgr_start_tsc;
    uint64_t  epoch;
    int       job_kind;
    int       state;      // 0=IDLE, 1=PREPARING, 2=ACTIVE
    int       futex_word;
    int       shutdown;
    int       repin_cpu;
    uint16_t  ring_ep16;
    uint32_t  last_waits;
    uint32_t  last_resyncs;
    uint32_t  plan_surface;
} ScoutShared;

typedef struct __attribute__((aligned(64))) {
    void     *mgr_ptr;
    uint64_t  mgr_start_tsc;
    uint64_t  epoch;
    int       job_kind;
    int       state;      // 0=IDLE, 1=PREPARING, 2=ACTIVE
    int       futex_word;
    int       shutdown;
    int       repin_cpu;
} Scout2Shared;

typedef struct {
    uintptr_t node;
    uint32_t  seq;
    uint32_t  epoch;
} ScoutHtEntry;

#define SCOUT_MAX_SURFACES 64

typedef struct {
    void    *arr;
    uint8_t  skip_cnt;
    uint8_t  is_tiny;
    uint8_t  lag_streak;
    uint8_t  lag_skip;
    uint8_t  lag_cnt;
} ScoutSurfaceHint;

typedef void (*eol_update_3arg_fn)(void *, int, void *);
typedef void (*eol_update_2arg_fn)(void *, void *);
typedef void (*scout_mgr_update_fn)(void *, uint32_t);

static ScoutShared          scout_shared;
static ScoutShared          scout2_shared;
static ScoutRingItem       *scout_ring;
static uint64_t             scout_ring_wr __attribute__((aligned(64)));
static uint64_t             scout_ring_rd __attribute__((aligned(64)));
static ScoutHtEntry        *scout_ht;
static uint32_t             scout_ht_sets;
static uint32_t             scout_ht_mask;
static ScoutSurfaceHint     scout_surfaces[SCOUT_MAX_SURFACES];
static uint32_t             scout_surface_evict;
static FaListPlan           scout_plans_buf[2][FA_MAX_EOL_LISTS];
static uint8_t              scout_plans_idx[FA_MAX_EOL_LISTS];
static uint32_t             scout_plans_runs[FA_MAX_EOL_LISTS];
static FaListPlan           scout_esg_plans[2];
static uint8_t              scout_esg_plan_idx;
static uint32_t             scout_esg_runs;

static inline const FaListPlan *scout_eol_plan_get(size_t k) {
    uint8_t idx = __atomic_load_n(&scout_plans_idx[k], __ATOMIC_ACQUIRE) & 1U;
    return &scout_plans_buf[idx][k];
}

static inline void scout_eol_plan_put(size_t k, const FaListPlan *pl) {
    uint8_t next = (__atomic_load_n(&scout_plans_idx[k], __ATOMIC_RELAXED) ^ 1U) & 1U;
    scout_plans_buf[next][k] = *pl;
    __atomic_store_n(&scout_plans_idx[k], next, __ATOMIC_RELEASE);
}

static inline const FaListPlan *scout_esg_plan_get(void) {
    uint8_t idx = __atomic_load_n(&scout_esg_plan_idx, __ATOMIC_ACQUIRE) & 1U;
    return &scout_esg_plans[idx];
}

static inline void scout_esg_plan_put(const FaListPlan *pl) {
    uint8_t next = (__atomic_load_n(&scout_esg_plan_idx, __ATOMIC_RELAXED) ^ 1U) & 1U;
    scout_esg_plans[next] = *pl;
    __atomic_store_n(&scout_esg_plan_idx, next, __ATOMIC_RELEASE);
}

static FaListPlan           scout_ffm_plans[2];
static uint8_t              scout_ffm_plan_idx;
static uint32_t             scout_ffm_runs;
static int                  scout_ffm_cal_lock;

static inline const FaListPlan *scout_ffm_plan_get(void) {
    uint8_t idx = __atomic_load_n(&scout_ffm_plan_idx, __ATOMIC_ACQUIRE) & 1U;
    return &scout_ffm_plans[idx];
}

static inline void scout_ffm_plan_put(const FaListPlan *pl) {
    uint8_t next = (__atomic_load_n(&scout_ffm_plan_idx, __ATOMIC_RELAXED) ^ 1U) & 1U;
    scout_ffm_plans[next] = *pl;
    __atomic_store_n(&scout_ffm_plan_idx, next, __ATOMIC_RELEASE);
}

static inline uint16_t scout_ep16(uint64_t ep) {
    uint16_t v = (uint16_t)(ep & 0xFFFFU);
    return v ? v : 1U;
}

static pthread_t            scout_thread;
static pthread_t            scout2_thread;
static int                  scout_init_lock;
static int                  scout_started;
static int                  scout_shutting_down;
static int                  scout_start_failed;
static int                  scout_topology_ok;
static int                  scout_pinned_cpu = -1;
static int                  scout2_started;
static int                  scout2_topology_ok;
static int                  scout2_pinned_cpu = -1;
static int                  scout_eol_owns_s2;
static int                  scout_enm_owns_s0;
static int                  scout_ffm_owns_s0;
static int                  scout_ffm_owns_s2;
static cpu_set_t            scout_main_l3_mask;
static cpu_set_t            scout_core_siblings;
static cpu_set_t            scout2_core_siblings;
static uint32_t             scout_mig_check_cnt;
static size_t               scout_l2_bytes;
static size_t               scout_l3_bytes;
static uint32_t             scout_lead_lines;
static uint32_t             scout_lead_low;
static void                *orig_scout_eol_raw;
static void                *orig_scout_enm_raw;
static void                *orig_scout_ffm_raw;
static int                  scout_enm_inflight;
static int                  scout_ffm_inflight;

// Main-thread online A/B auto-tuner state (cfg_scout_auto && cfg_scout_lead_kb == 0)
#define SCOUT_TICK_ARRS 256U
static void                *scout_tick_arrs[SCOUT_TICK_ARRS];
static uint32_t             scout_tick_arr_cnt;
static uint32_t             scout_tune_tick;
static uint32_t             scout_tune_next_rearm = 16384U;
static int                  scout_tune_active;
static int                  scout_tune_arm = -1; // -1=done/idle, 0=OFF, 1=L3/32, 2=L3/16, 3=L3/8
static int                  scout_auto_paused;
static int                  scout_auto_choice = -1; // -1=unsettled, 0=off, 1..3=lead arm
static uint64_t             scout_tune_cycles[4];
static uint32_t             scout_tune_ticks[4];
static uint32_t             scout_tune_enter_arm_valid;
static uint64_t             scout_tune_t0;
static uint64_t             scout_enm_enter_tsc;
static uint64_t             scout_ffm_enter_tsc;
static uint64_t             scout_enm_last_tsc;
static uint32_t             scout_enm_last_lines;
static uint64_t             scout_ffm_last_tsc;
static uint32_t             scout_ffm_last_lines;

// Telemetry counters (printed in FA_STATS=1/2)
static unsigned long long   scout_stat_runs;
static unsigned long long   scout_stat_ents;
static unsigned long long   scout_stat_waits;
static unsigned long long   scout_stat_resyncs;
static unsigned long long   scout_stat_repins;
static unsigned long long   scout_stat_mgr_runs;
static unsigned long long   scout_stat_mgr_objs;
static unsigned long long   scout2_stat_ents;
static unsigned long long   scout2_stat_skips;

static inline uint32_t scout_arm_lead_lines(int arm) {
    size_t l3 = scout_l3_bytes;
    if (l3 == 0ULL) l3 = 16ULL << 20;
    size_t lead_b;
    size_t min_b;
    if (arm == 1)      { lead_b = l3 >> 5; min_b = 128ULL << 10; }
    else if (arm == 3) { lead_b = l3 >> 3; min_b = 512ULL << 10; }
    else               { lead_b = l3 >> 4; min_b = 256ULL << 10; }
    if (lead_b < min_b) lead_b = min_b;
    if (lead_b > (4096ULL << 10)) lead_b = (4096ULL << 10);
    return (uint32_t)(lead_b >> 6);
}

static inline void scout_set_lead(uint32_t lines) {
    __atomic_store_n(&scout_lead_lines, lines, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_lead_low, (lines * 3U) >> 2, __ATOMIC_RELEASE);
}

static void scout_refresh_lead(void) {
    if (cfg_scout_lead_kb > 0) {
        uint32_t kb = (uint32_t)cfg_scout_lead_kb;
        if (kb < 256U) kb = 256U;
        if (kb > 4096U) kb = 4096U;
        scout_set_lead(kb << 4);
        return;
    }
    // A repin can change the L3 size. Keep the current trial or winning
    // fraction of that cache instead of reverting to the warmup distance.
    int arm = scout_tune_active ? scout_tune_arm : scout_auto_choice;
    if (!cfg_scout_auto || cfg_scout_lead_kb != 0 || arm <= 0) arm = 2;
    scout_set_lead(scout_arm_lead_lines(arm));
}

static int scout_pick_cpu(int main_cpu, cpu_set_t *out_l3_mask, cpu_set_t *out_scout_sibs) {
    if (main_cpu < 0) main_cpu = 0;

    cpu_set_t allowed, shared_l3, main_sibs;
    CPU_ZERO(&allowed);
    if (fa_pin_get_allowed_mask(&allowed) != 0) return -1;

    fa_topo_cache_info(main_cpu, &scout_l2_bytes, &scout_l3_bytes, &shared_l3, &allowed);
    fa_topo_siblings(main_cpu, &main_sibs);

    scout_refresh_lead();

    if (out_l3_mask) *out_l3_mask = shared_l3;

    if (cfg_scout_cpu >= 0 && cfg_scout_cpu < CPU_SETSIZE) {
        if (out_scout_sibs) fa_topo_siblings(cfg_scout_cpu, out_scout_sibs);
        return cfg_scout_cpu;
    }

    if (fa_pin_is_enabled()) {
        return fa_pin_pick_last_l3_cpu(&allowed, &shared_l3, &main_sibs, NULL, out_scout_sibs);
    }

    // Strict L3 peer and non sibling selection, prefer highest max freq and primary thread
    int best = -1;
    int best_freq = -1;
    int best_primary = -1;
    for (int c = CPU_SETSIZE - 1; c >= 0; c--) {
        if (!CPU_ISSET(c, &allowed)) continue;
        if (!CPU_ISSET(c, &shared_l3)) continue;
        if (CPU_ISSET(c, &main_sibs)) continue;

        int is_primary = fa_topo_is_primary(c);
        int freq = fa_topo_max_freq(c);
        if (best < 0 ||
            freq > best_freq ||
            (freq == best_freq && is_primary > best_primary)) {
            best = c;
            best_freq = freq;
            best_primary = is_primary;
        }
    }

    if (best >= 0 && out_scout_sibs) {
        fa_topo_siblings(best, out_scout_sibs);
    } else if (out_scout_sibs) {
        CPU_ZERO(out_scout_sibs);
    }
    return best;
}

static int scout_pick_second_cpu(int main_cpu, const cpu_set_t *shared_l3,
                                 const cpu_set_t *scout0_sibs,
                                 cpu_set_t *out_scout2_sibs) {
    if (cfg_scout_cpu2 >= 0 && cfg_scout_cpu2 < CPU_SETSIZE) {
        if (out_scout2_sibs) fa_topo_siblings(cfg_scout_cpu2, out_scout2_sibs);
        return cfg_scout_cpu2;
    }
    if (main_cpu < 0) main_cpu = 0;

    cpu_set_t allowed, main_sibs;
    CPU_ZERO(&allowed);
    if (fa_pin_get_allowed_mask(&allowed) != 0) {
        if (out_scout2_sibs) CPU_ZERO(out_scout2_sibs);
        return -1;
    }
    fa_topo_siblings(main_cpu, &main_sibs);

    if (fa_pin_is_enabled()) {
        return fa_pin_pick_last_l3_cpu(&allowed, shared_l3, &main_sibs, scout0_sibs, out_scout2_sibs);
    }

    int best = -1;
    int best_freq = -1;
    int best_primary = -1;
    for (int c = CPU_SETSIZE - 1; c >= 0; c--) {
        if (!CPU_ISSET(c, &allowed)) continue;
        if (!CPU_ISSET(c, shared_l3)) continue;
        if (CPU_ISSET(c, &main_sibs)) continue;
        if (CPU_ISSET(c, scout0_sibs)) continue;

        int is_primary = fa_topo_is_primary(c);
        int freq = fa_topo_max_freq(c);
        if (best < 0 ||
            freq > best_freq ||
            (freq == best_freq && is_primary > best_primary)) {
            best = c;
            best_freq = freq;
            best_primary = is_primary;
        }
    }

    if (best >= 0 && out_scout2_sibs) {
        fa_topo_siblings(best, out_scout2_sibs);
    } else if (out_scout2_sibs) {
        CPU_ZERO(out_scout2_sibs);
    }
    return best;
}

static uint64_t scout_calibrate_grace_tsc(void) {
    struct timespec t0, t1;
    uint64_t c0 = __builtin_ia32_rdtsc();
    clock_gettime(CLOCK_MONOTONIC, &t0);
    // Busy-wait ~200 us to measure TSC ticks per microsecond
    for (;;) {
        for (int i = 0; i < 64; i++) __builtin_ia32_pause();
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long long dns = (long long)(t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec);
        if (dns >= 200000LL) {
            uint64_t c1 = __builtin_ia32_rdtsc();
            uint64_t dcyc = c1 - c0;
            uint64_t target = (dcyc * 30000ULL) / (uint64_t)dns; // ~30 us
            if (target < 30000ULL) target = 30000ULL;
            if (target > 300000ULL) target = 300000ULL;
            return target;
        }
    }
}

enum { SCOUT_PAUSE, SCOUT_UMWAIT, SCOUT_MWAITX };

typedef struct {
    int mode;
    unsigned long long waits;
} ScoutIdle;

// Each worker publishes its counters on exit, before the stats thread joins it.
static ScoutIdle scout_idle[2];

static int scout_idle_mode(void) {
    if (!cfg_scout_wait) return SCOUT_PAUSE;
    unsigned a, b, c, d;
    if (__get_cpuid_count(7, 0, &a, &b, &c, &d) && (c & (1U << 5)))
        return SCOUT_UMWAIT; // WAITPKG
    if (__get_cpuid(0x80000001U, &a, &b, &c, &d) && (c & (1U << 29)))
        return SCOUT_MWAITX; // MONITORX
    return SCOUT_PAUSE;
}

static inline int scout_pending(ScoutShared *sh, uint64_t seen) {
    return __atomic_load_n(&sh->epoch, __ATOMIC_ACQUIRE) != seen ||
           __atomic_load_n(&sh->shutdown, __ATOMIC_ACQUIRE);
}

// Arm before checking for work, so a concurrent publication either prevents
// the wait or breaks it. Both epoch and shutdown live on the monitored line.
_Static_assert(offsetof(ScoutShared, shutdown) < 64, "Scout wake fields must share a line");

__attribute__((target("waitpkg")))
static int scout_umwait(ScoutShared *sh, uint64_t seen, uint64_t deadline) {
    _umonitor(&sh->epoch);
    if (scout_pending(sh, seen)) return 0;
    _umwait(0, deadline); // C0.2, subject to the kernel's time and state limits
    return 1;
}

__attribute__((target("mwaitx")))
static int scout_mwaitx(ScoutShared *sh, uint64_t seen, uint64_t deadline) {
    _mm_monitorx(&sh->epoch, 0, 0);
    if (scout_pending(sh, seen)) return 0;
    uint64_t now = __builtin_ia32_rdtsc();
    if (now >= deadline) return 0;
    _mm_mwaitx(2, 0, (uint32_t)(deadline - now)); // enable relative timer
    return 1;
}

static int scout_grace_wait(ScoutShared *sh, uint64_t seen, uint64_t grace, ScoutIdle *idle) {
    uint64_t deadline = __builtin_ia32_rdtsc() + grace;
    for (int i = 0; i < 4096; ++i) {
        if (idle->mode == SCOUT_UMWAIT)
            idle->waits += scout_umwait(sh, seen, deadline);
        else if (idle->mode == SCOUT_MWAITX)
            idle->waits += scout_mwaitx(sh, seen, deadline);
        else
            __builtin_ia32_pause();
        if (scout_pending(sh, seen)) return 1;
        if (__builtin_ia32_rdtsc() >= deadline) break;
    }
    return 0;
}

// Scout0 owns this state until shutdown joins it. The budget limits software
// hints over one estimated miss latency. Hardware occupancy is not observable.
typedef struct {
    uint32_t knee, latency, burst, groups, next;
    uint64_t expires[16];
    unsigned long long issued, nominal, throttled;
} ScoutFb;

static ScoutFb scout_fb;

static int scout_fb_mode(void) {
    return cfg_scout_threads == 1 && !cfg_scout_pipe && (cfg_scout == 1 || cfg_scout == 2)
           ? cfg_fb_budget : 0;
}

static inline uint64_t scout_fb_clock(void) {
    __builtin_ia32_lfence();
    uint64_t t = __builtin_ia32_rdtsc();
    __builtin_ia32_lfence();
    return t;
}

#define SCOUT_FB_REPS 9
static uint32_t scout_fb_median(uint32_t samples[SCOUT_FB_REPS]) {
    for (int i = 1; i < SCOUT_FB_REPS; i++) {
        uint32_t v = samples[i];
        int j = i;
        while (j && samples[j - 1] > v) {
            samples[j] = samples[j - 1];
            j--;
        }
        samples[j] = v;
    }
    return samples[SCOUT_FB_REPS / 2];
}

// Require a sustained cold-vs-hot issue penalty. A flat or noisy ramp
// leaves the walker uncapped. The first slow burst exceeds capacity.
static void scout_fb_classify(ScoutFb *fb, const uint32_t penalty[33], uint32_t latency) {
    if (latency < 80 || latency > 2000) return;
    fb->latency = latency;
    unsigned run = 0;
    for (uint32_t n = 1; n <= 32; ++n) {
        run = penalty[n] > latency / 3U ? run + 1U : 0U;
        if (run < 3) continue;
        uint32_t knee = n - 3U;
        if (knee < 7U) return;
        fb->knee = knee;
        fb->burst = knee >= 11U ? 3U : 2U;
        fb->groups = (knee - 5U) / fb->burst;
        return;
    }
}

static uint32_t scout_fb_time_hints(uint8_t *const *lines, unsigned n, int mode) {
    uint64_t start = scout_fb_clock();
    for (unsigned i = 0; i < n; ++i) {
        if (mode == 2) __builtin_prefetch(lines[i], 0, 1);
        else __builtin_prefetch(lines[i], 0, 3);
    }
    return (uint32_t)(scout_fb_clock() - start);
}

static void scout_fb_start(void) {
    memset(&scout_fb, 0, sizeof(scout_fb));
    int policy = scout_fb_mode();
    if (!policy) return;
    if (policy == 2) {
        scout_fb.burst = 3;
        scout_fb.groups = 2;
        scout_fb.latency = 256;
        return;
    }
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d) || !(d & (1U << 19))) return; // CLFLUSH
    // Private, faulted-in scratch lines in shuffled order. Never flush game data.
    uint8_t scratch[32 * 512];
    uint8_t *lines[32];
    for (unsigned i = 0; i < 32; ++i) {
        lines[i] = scratch + ((i * 13U + i * i * 2U) & 31U) * 512U + (i & 7U) * 64U;
        *(volatile uint8_t *)lines[i] = 1;
    }
    uint32_t misses[SCOUT_FB_REPS], samples[SCOUT_FB_REPS], penalty[33] = {0};
    for (unsigned r = 0; r < SCOUT_FB_REPS; ++r) {
        __builtin_ia32_clflush(lines[r]);
        __builtin_ia32_mfence();
        uint64_t start = scout_fb_clock();
        (void)*(volatile uint8_t *)lines[r];
        misses[r] = (uint32_t)(scout_fb_clock() - start);
    }
    for (unsigned n = 1; n <= 32; ++n) {
        for (unsigned r = 0; r < SCOUT_FB_REPS; ++r) {
            for (unsigned i = 0; i < n; ++i) (void)*(volatile uint8_t *)lines[i];
            uint32_t hot = scout_fb_time_hints(lines, n, cfg_scout);
            for (unsigned i = 0; i < n; ++i) __builtin_ia32_clflush(lines[i]);
            __builtin_ia32_mfence();
            uint32_t cold = scout_fb_time_hints(lines, n, cfg_scout);
            samples[r] = cold > hot ? cold - hot : 0U;
        }
        penalty[n] = scout_fb_median(samples);
    }
    scout_fb_classify(&scout_fb, penalty, scout_fb_median(misses));
}

// Reserve a whole burst, even for short objects. Drop excess hints instead
// of spinning behind a full window. Expiry order follows reservation order.
static inline uint32_t scout_fb_reserve(ScoutFb *fb, uint64_t now) {
    if (now < fb->expires[fb->next]) {
        fb->throttled++;
        return 0;
    }
    fb->expires[fb->next] = now + fb->latency;
    if (++fb->next == fb->groups) fb->next = 0;
    return fb->burst;
}

static inline int scout_safe_mem(const void *p, size_t need_bytes, uintptr_t pbase, size_t hw_bytes) {
    if (!p || need_bytes == 0ULL) return 0;
    uintptr_t off = (uintptr_t)p - pbase;
    if (off >= hw_bytes || need_bytes > hw_bytes - off) return 0;
    uint32_t p0 = (uint32_t)(off >> PAGE_SHIFT);
    uint32_t p1 = (need_bytes > 1ULL) ? (uint32_t)((off + need_bytes - 1ULL) >> PAGE_SHIFT) : p0;
    for (uint32_t pg = p0; pg <= p1; pg++) {
        if (((__atomic_load_n(&page_live_bm[pg >> 6], __ATOMIC_RELAXED) >> (pg & 63U)) & 1ULL) == 0ULL) {
            return 0;
        }
    }
    return 1;
}

static inline int scout_safe_ptr(const void *p, size_t need_bytes, uintptr_t pbase, size_t hw_bytes) {
    if (!p) return 0;
    uintptr_t off = (uintptr_t)p - pbase;
    if (off >= hw_bytes || need_bytes > hw_bytes - off) return 0;
    uint32_t p0 = (uint32_t)(off >> PAGE_SHIFT);
    uint8_t k0 = __atomic_load_n(&page_metas[p0].kind, __ATOMIC_RELAXED);
    if (k0 != KIND_SLAB_HEAD && k0 != KIND_SLAB_TAIL) return 0;
    if (need_bytes > 1ULL) {
        uint32_t p1 = (uint32_t)((off + need_bytes - 1ULL) >> PAGE_SHIFT);
        if (p1 != p0) {
            uint8_t k1 = __atomic_load_n(&page_metas[p1].kind, __ATOMIC_RELAXED);
            if (k1 != KIND_SLAB_HEAD && k1 != KIND_SLAB_TAIL) return 0;
        }
    }
    return 1;
}

static inline uint16_t scout_arena_of(const void *p, uintptr_t pbase, size_t hw_bytes) {
    if (!p) return 0xFFFFU;
    uintptr_t off = (uintptr_t)p - pbase;
    if (off >= hw_bytes) return 0xFFFFU;
    uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
    uint8_t kind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_RELAXED);
    if (kind != KIND_SLAB_HEAD && kind != KIND_SLAB_TAIL) return 0xFFFFU;
    uint32_t head = __atomic_load_n(&page_metas[pidx].head_page, __ATOMIC_RELAXED);
    if (head >= pool_total_pages) return 0xFFFFU;
    return __atomic_load_n(&page_metas[head].arena_id, __ATOMIC_RELAXED);
}

static inline void scout_touch(const void *addr, int mode, uintptr_t pbase, size_t hw_bytes, uint64_t *sink) {
    if (mode == 3) {
        if (scout_safe_mem(addr, 8ULL, pbase, hw_bytes)) {
            *sink ^= *(const uint64_t *)addr;
        }
    } else if (fa_safe_prefetch(addr, 64ULL, pbase, hw_bytes)) {
        if (mode == 2) {
            __builtin_prefetch(addr, 0, 1);
        } else {
            __builtin_prefetch(addr, 0, 3);
        }
    }
}

// Return the number of hints allowed, while callers still charge the
// original validated line count against the main-thread lead.
static inline uint32_t scout_take_lines(uint32_t *left, uint32_t lines) {
    if (!left) return lines;
    if (lines > *left) lines = *left;
    *left -= lines;
    return lines;
}

static inline void scout_touch_child(const void *ptr, size_t lines, int mode,
                                     uintptr_t pbase, size_t hw_bytes,
                                     uint32_t *out_lines, uint64_t *sink, uint32_t *left) {
    int ok = (mode == 3) ? scout_safe_mem(ptr, lines << 6, pbase, hw_bytes)
                         : fa_safe_prefetch(ptr, lines << 6, pbase, hw_bytes);
    if (!ok) return;
    const uint8_t *b = (const uint8_t *)ptr;
    uint32_t issue = scout_take_lines(left, (uint32_t)lines);
    for (size_t i = 0; i < issue; i++) {
        scout_touch(b + (i << 6), mode, pbase, hw_bytes, sink);
    }
    *out_lines += (uint32_t)lines;
}

static inline uint32_t scout_plan_ch_lines(const FaListPlan *plan) {
    if (!plan || !plan->uniform || plan->n_children == 0U) return 0U;
    uint32_t tot = 0U;
    for (uint8_t c = 0; c < plan->n_children; c++) {
        const FaChildSpec *cs = &plan->ch[c];
        tot += cs->lines;
        if (cs->tail_line) tot += 1U;
        if (cs->has_sub) tot += cs->sub_lines;
        if (cs->has_sub2) tot += cs->sub2_lines;
    }
    return tot;
}

static inline void scout_chase_children(const FaListPlan *plan, const uint8_t *obj,
                                        int mode, uintptr_t pbase, size_t hw_bytes,
                                        uint32_t *out_lines, uint64_t *sink, uint32_t *left) {
    if (!plan || !fa_safe_mem(obj, plan->body_bytes, pbase, hw_bytes)) return;
    for (uint8_t c = 0; c < plan->n_children; c++) {
        const FaChildSpec *cs = &plan->ch[c];
        const void *cp = *(const void *const *)(obj + cs->off);
        if (!cp) continue;
        if (cs->has_sub) {
            size_t need = (size_t)cs->lines << 6;
            if (scout_safe_mem(cp, need, pbase, hw_bytes)) {
                const uint8_t *cb = (const uint8_t *)cp;
                uint32_t issue = scout_take_lines(left, cs->lines);
                for (size_t i = 0; i < issue; i++) {
                    scout_touch(cb + (i << 6), mode, pbase, hw_bytes, sink);
                }
                *out_lines += cs->lines;
                if (cs->tail_line) {
                    const void *tp = cb + ((size_t)cs->tail_line << 6);
                    int tp_ok = (mode == 3) ? scout_safe_mem(tp, 64ULL, pbase, hw_bytes)
                                            : fa_safe_prefetch(tp, 64ULL, pbase, hw_bytes);
                    if (tp_ok) {
                        if (scout_take_lines(left, 1)) scout_touch(tp, mode, pbase, hw_bytes, sink);
                        (*out_lines)++;
                    }
                }
                if ((size_t)cs->sub_off + 8ULL <= need) {
                    const uint8_t *sub = *(const uint8_t *const *)(cb + cs->sub_off);
                    if (sub && scout_safe_mem(sub, (size_t)cs->sub_lines << 6, pbase, hw_bytes)) {
                        issue = scout_take_lines(left, cs->sub_lines);
                        for (size_t i = 0; i < issue; i++) {
                            scout_touch(sub + (i << 6), mode, pbase, hw_bytes, sink);
                        }
                        *out_lines += cs->sub_lines;
                        if (cs->has_sub2 &&
                            scout_safe_mem(sub, (size_t)cs->sub2_off + 8ULL, pbase, hw_bytes)) {
                            const void *sub2 = *(const void *const *)(sub + cs->sub2_off);
                            if (sub2) {
                                scout_touch_child(sub2, cs->sub2_lines, mode, pbase, hw_bytes, out_lines, sink, left);
                            }
                        }
                    }
                }
            }
        } else {
            scout_touch_child(cp, cs->lines, mode, pbase, hw_bytes, out_lines, sink, left);
            if (cs->tail_line) {
                const void *tp = (const uint8_t *)cp + ((size_t)cs->tail_line << 6);
                int tp_ok = (mode == 3) ? scout_safe_mem(tp, 64ULL, pbase, hw_bytes)
                                        : fa_safe_prefetch(tp, 64ULL, pbase, hw_bytes);
                if (tp_ok) {
                    if (scout_take_lines(left, 1)) scout_touch(tp, mode, pbase, hw_bytes, sink);
                    (*out_lines)++;
                }
            }
        }
    }
}

static inline void scout_ring_push(uintptr_t node, uint16_t plan_idx, uint16_t ep16) {
    uint64_t wr = scout_ring_wr;
    ScoutRingItem *slot = &scout_ring[wr & SCOUT_RING_MASK];
    slot->node     = node;
    slot->plan_idx = plan_idx;
    slot->epoch16  = ep16;
    __atomic_store_n(&scout_ring_wr, wr + 1ULL, __ATOMIC_RELEASE);
}

static inline uint32_t scout_full_body(const FaListPlan *plan, const uint8_t *obj,
                                        int mode, uintptr_t base, size_t hw, uint64_t *sink,
                                        uint32_t *left) {
    uint32_t skip_line = (uint32_t)plan->node_off & ~63U;
    uint32_t lines = ((plan->body_bytes + 63U) >> 6) - (skip_line < plan->body_bytes);
    uint32_t issue = scout_take_lines(left, lines);
    for (uint32_t o = 0; issue; o += 64U) {
        if (o == skip_line) continue;
        scout_touch(obj + o, mode, base, hw, sink);
        issue--;
    }
    return lines;
}

static inline uint32_t scout_prefetch_plan(const FaListPlan *plan, const void *node,
                                           int mode, int do_ch,
                                           uintptr_t pbase, size_t hw_bytes, uint64_t *sink,
                                           uint32_t *left) {
    uint32_t lines = 0;
    if (plan && plan->uniform) {
        const uint8_t *e = (const uint8_t *)node - (size_t)plan->node_off;
        size_t bbytes = (size_t)plan->body_bytes;
        if (scout_safe_ptr(e, bbytes, pbase, hw_bytes)) {
            // Reserve one hint for the first valid child when possible.
            int reserve = left && *left && do_ch && plan->n_children;
            if (reserve) --*left;
            lines = scout_full_body(plan, e, mode, pbase, hw_bytes, sink, left);
            if (reserve) ++*left;
            if (do_ch) {
                scout_chase_children(plan, e, mode, pbase, hw_bytes, &lines, sink, left);
            }
            return lines;
        }
    }

    // Generic fallback for heterogeneous lists or uncalibrated nodes
    uint16_t aid = 0;
    uint8_t *obj = NULL;
    uint32_t ssz = 0, inner = 0;
    if (!fa_resolve_live_slot_info(node, pbase, hw_bytes, UINT32_MAX, &aid, &obj, &ssz, &inner)) {
        return 0U;
    }
    uint32_t touch_bytes = (ssz > 1024U) ? 1024U : ssz;
    if (!fa_safe_mem(obj, touch_bytes, pbase, hw_bytes)) return 0U;
    lines = (touch_bytes + 63U) >> 6;
    uint32_t issue = scout_take_lines(left, lines);
    for (uint32_t i = 0; i < issue; i++) {
        scout_touch(obj + (i << 6), mode, pbase, hw_bytes, sink);
    }
    return lines;
}

// Delay child loads until the parent hints have had time to reach cache.
// A queue belongs to one list and one walk. Never carry it across a resync.
#define SCOUT_PIPE_DEPTH 8U
typedef struct {
    const uint8_t *objects[SCOUT_PIPE_DEPTH];
    uint32_t rd, wr;
} ScoutPipe;

static inline int scout_pipe_mode(void) {
    return cfg_scout_threads == 1 && (cfg_scout == 1 || cfg_scout == 2) &&
           cfg_scout_children ? cfg_scout_pipe : 0;
}

static inline uint32_t scout_sparse_body(const FaListPlan *plan, const uint8_t *obj,
                                         int mode, uintptr_t base, size_t hw, uint64_t *sink) {
    // Calibration sorts child fields by offset. Compare actual lines since
    // slot bases need not be cache-line aligned.
    uintptr_t node_line = ((uintptr_t)obj + plan->node_off) >> 6;
    uintptr_t prev = (uintptr_t)obj >> 6;
    uint32_t hints = 0;
    if (prev != node_line) {
        scout_touch(obj, mode, base, hw, sink);
        hints++;
    }
    for (uint8_t c = 0; c < plan->n_children; c++) {
        uint32_t off = plan->ch[c].off;
        if (off + sizeof(void *) > plan->body_bytes) continue;
        uintptr_t line = (uintptr_t)(obj + off) >> 6;
        if (line == prev || line == node_line) continue;
        scout_touch(obj + off, mode, base, hw, sink);
        prev = line;
        hints++;
    }
    return hints;
}

static inline uint32_t scout_sparse_children(const FaListPlan *plan, const uint8_t *obj,
                                             int mode, uintptr_t base, size_t hw, uint64_t *sink) {
    if (!fa_safe_mem(obj, plan->body_bytes, base, hw)) return 0;
    uintptr_t seen[FA_MAX_CHILDREN];
    uint32_t count = 0;
    for (uint8_t c = 0; c < plan->n_children; c++) {
        uint32_t off = plan->ch[c].off;
        if (off + sizeof(void *) > plan->body_bytes) continue;
        const void *child;
        memcpy(&child, obj + off, sizeof(child));
        if (!fa_safe_prefetch(child, 64U, base, hw)) continue;
        uintptr_t line = (uintptr_t)child >> 6;
        uint32_t i = 0;
        while (i < count && seen[i] != line) i++;
        if (i != count) continue;
        seen[count++] = line;
        scout_touch(child, mode, base, hw, sink);
    }
    return count;
}

static inline uint32_t scout_pipe_pop(ScoutPipe *q, const FaListPlan *plan, int sparse,
                                      int mode, uintptr_t base, size_t hw, uint64_t *sink) {
    const uint8_t *obj = q->objects[q->rd++ % SCOUT_PIPE_DEPTH];
    if (sparse) return scout_sparse_children(plan, obj, mode, base, hw, sink);
    uint32_t lines = 0;
    scout_chase_children(plan, obj, mode, base, hw, &lines, sink, NULL);
    return lines;
}

static inline int scout_ht_lookup(uintptr_t node, uint32_t epoch, uint32_t *out_seq) {
    uint32_t base = (uint32_t)(hash64((uint64_t)node) & scout_ht_mask) << 1;
    if (scout_ht[base].epoch == epoch && scout_ht[base].node == node) {
        *out_seq = scout_ht[base].seq;
        return 1;
    }
    if (scout_ht[base + 1U].epoch == epoch && scout_ht[base + 1U].node == node) {
        *out_seq = scout_ht[base + 1U].seq;
        return 1;
    }
    return 0;
}

static inline int scout_ht_insert(uintptr_t node, uint32_t seq, uint32_t epoch) {
    uint32_t base = (uint32_t)(hash64((uint64_t)node) & scout_ht_mask) << 1;
    if ((scout_ht[base].epoch == epoch && scout_ht[base].node == node) ||
        (scout_ht[base + 1U].epoch == epoch && scout_ht[base + 1U].node == node)) {
        return 0; // cycle detected
    }
    uint32_t slot = (scout_ht[base].epoch != epoch) ? base :
                    (scout_ht[base + 1U].epoch != epoch) ? (base + 1U) :
                    ((scout_ht[base].seq <= scout_ht[base + 1U].seq) ? base : (base + 1U));
    scout_ht[slot].node  = node;
    scout_ht[slot].seq   = seq;
    scout_ht[slot].epoch = epoch;
    return 1;
}

// Scout0 owns this table. At most 128 KiB of distinct cache lines, with
// linear deduplication confined to the two calibration passes per list.
#define SCOUT_KEEP_LINES 2048U
#define SCOUT_KEEP_BURST 16U
#define SCOUT_KEEP_INTERVAL (4U * 1024U * 1024U / 64U)
typedef struct {
    uintptr_t lines[SCOUT_KEEP_LINES];
    uint32_t count, cursor;
    unsigned long long hints, skipped;
} ScoutKeep;

static ScoutKeep scout_keep;

static inline int scout_keep_enabled(void) {
    return cfg_keepalive && cfg_scout_threads == 1 && cfg_scout_children &&
           (cfg_scout == 1 || cfg_scout == 2) && !cfg_scout_pipe && !cfg_fb_budget;
}

static void scout_keep_add(uintptr_t target) {
    uintptr_t line = target & ~(uintptr_t)63;
    if (scout_keep.count == SCOUT_KEEP_LINES) return;
    for (uint32_t i = 0; i < scout_keep.count; ++i)
        if (scout_keep.lines[i] == line) return;
    scout_keep.lines[scout_keep.count++] = line;
}

static void scout_keep_refresh(uintptr_t base, size_t hw) {
    uint32_t n = scout_keep.count;
    if (n > SCOUT_KEEP_BURST) n = SCOUT_KEEP_BURST;
    for (uint32_t i = 0; i < n; ++i) {
        const void *line = (const void *)scout_keep.lines[scout_keep.cursor++];
        if (scout_keep.cursor == scout_keep.count) scout_keep.cursor = 0;
        // A stored address can outlive its allocation. Only issue a
        // non-faulting hint on a live pool page, never load from the target.
        if (fa_safe_mem(line, 64, base, hw)) {
            __builtin_prefetch(line, 0, 1); // PREFETCHT2
            scout_keep.hints++;
        } else {
            scout_keep.skipped++;
        }
    }
}

static void scout_walk_eol(void *arr_ptr, void **iter_ptr, uint64_t my_epoch) {
    const uint32_t epoch    = (uint32_t)(my_epoch & 0xFFFFFFFFU);
    const size_t list_count = (size_t)fa_eol.list_count;
    const size_t stride     = (size_t)fa_eol.entry_stride;
    uint8_t *arr = (uint8_t *)arr_ptr;
    const uintptr_t arr_begin = (uintptr_t)arr;
    const uintptr_t arr_end   = arr_begin + list_count * stride;
    const uintptr_t pbase = (uintptr_t)pool_base;
    const int mode  = cfg_scout;
    const int do_ch = cfg_scout_children;
    const int pipe_mode = scout_pipe_mode();
    const int keep = scout_keep_enabled();
    uint32_t keep_mark = 0;
    const uint32_t ring_ep16 = __atomic_load_n(&scout_shared.ring_ep16, __ATOMIC_ACQUIRE);
    const int offload_ch = (do_ch &&
                            ring_ep16 != 0U &&
                            __atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE) &&
                            __atomic_load_n(&scout2_topology_ok, __ATOMIC_ACQUIRE) &&
                            scout_ring != NULL);
    const uint32_t lead_hi = __atomic_load_n(&scout_lead_lines, __ATOMIC_ACQUIRE);
    const uint32_t lead_lo = __atomic_load_n(&scout_lead_low, __ATOMIC_ACQUIRE);

    uint32_t scout_lines = 0;
    uint32_t main_lines  = 0;
    uint32_t ents = 0;
    uint64_t sink = 0;
    unsigned long long waits = 0, resyncs = 0;

    for (size_t k = 0; k < list_count; k++) {
        if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
            __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) break;
        size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
        size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
        if (hw_bytes > psz) hw_bytes = psz;

        uint8_t *sent = arr + k * stride;
        void *node = *(void *const *)sent;
        if (!node || node == sent) continue;
        if (!fa_safe_mem(node, 8ULL, pbase, hw_bytes)) continue;

        const FaListPlan *plan = scout_eol_plan_get(k);
        if (plan->state == 0U || (plan->state == 1U && scout_plans_runs[k] >= 16U)) {
            uint8_t next_st = (plan->state == 0U) ? 1U : 2U;
            FaListPlan tmp;
            if (fa_calibrate_list_with_hubs(node, sent, 0, pbase, hw_bytes, &tmp,
                                            keep ? scout_keep_add : NULL)) {
                tmp.state = next_st;
                scout_eol_plan_put(k, &tmp);
                plan = scout_eol_plan_get(k);
            }
        } else if (plan->state == 1U) {
            scout_plans_runs[k]++;
        }

        if (keep && !keep_mark && scout_keep.count) {
            scout_keep_refresh(pbase, hw_bytes);
            keep_mark = scout_lines + SCOUT_KEEP_INTERVAL;
        }
        const int list_offload = (offload_ch && plan->uniform && plan->n_children > 0U);
        const int piped = pipe_mode && plan->uniform && !list_offload &&
                          (pipe_mode == 2 || plan->n_children);
        const uint32_t list_ch_lines = (list_offload || piped) ? scout_plan_ch_lines(plan) : 0U;
        // Both pipelines pay the same nominal full-plan cost per entity.
        // Fewer hints must not accidentally move the sparse walker farther ahead.
        const uint32_t body_lines = (plan->body_bytes + 63U) >> 6;
        const uint32_t weight = body_lines - ((plan->node_off >> 6) < body_lines) + list_ch_lines;
        ScoutPipe q;
        q.rd = q.wr = 0;
        uint16_t cur_list_aid = scout_arena_of(node, pbase, hw_bytes);
        size_t steps = 0;
        while (node && node != sent && steps < 4000000ULL) {
            if (!fa_safe_mem(node, 8ULL, pbase, hw_bytes)) break;
            if (!scout_ht_insert((uintptr_t)node, scout_lines, epoch)) break;

            if (piped) {
                const uint8_t *obj = (const uint8_t *)((uintptr_t)node - plan->node_off);
                if (scout_safe_ptr(obj, plan->body_bytes, pbase, hw_bytes)) {
                    if (pipe_mode == 2) {
                        scout_sparse_body(plan, obj, mode, pbase, hw_bytes, &sink);
                    } else {
                        scout_full_body(plan, obj, mode, pbase, hw_bytes, &sink, NULL);
                    }
                    if (plan->n_children) {
                        if (q.wr - q.rd == SCOUT_PIPE_DEPTH)
                            scout_pipe_pop(&q, plan, pipe_mode == 2, mode, pbase, hw_bytes, &sink);
                        q.objects[q.wr++ % SCOUT_PIPE_DEPTH] = obj;
                    }
                }
                scout_lines += weight ? weight : 1U;
            } else if (__builtin_expect(scout_fb.burst != 0, 0)) {
                uint32_t allowed = scout_fb_reserve(&scout_fb, __builtin_ia32_rdtsc());
                uint32_t left = allowed;
                uint32_t cost = scout_prefetch_plan(plan, node, mode, do_ch, pbase, hw_bytes, &sink, &left);
                scout_lines += cost;
                scout_fb.nominal += cost;
                scout_fb.issued += allowed - left;
            } else {
                scout_lines += scout_prefetch_plan(plan, node, mode,
                                                   list_offload ? 0 : do_ch,
                                                   pbase, hw_bytes, &sink, NULL);
            }
            if (list_offload) {
                scout_ring_push((uintptr_t)node, (uint16_t)k, ring_ep16);
                scout_lines += list_ch_lines;
            }
            void *next = *(void *const *)node;
            ents++;
            steps++;

            if ((steps & 63U) == 0U || (scout_lines - main_lines) >= lead_hi) {
                if (keep && keep_mark && scout_lines >= keep_mark) {
                    scout_keep_refresh(pbase, hw_bytes);
                    keep_mark = scout_lines + SCOUT_KEEP_INTERVAL;
                }
                for (;;) {
                    if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
                        __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) {
                        goto done_walk;
                    }
                    void *m = __atomic_load_n(iter_ptr, __ATOMIC_RELAXED);
                    if (m) {
                        uintptr_t mu = (uintptr_t)m;
                        if (mu >= arr_begin && mu < arr_end) {
                            size_t j = (size_t)((mu - arr_begin) / stride);
                            if (j > k) {
                                k = j - 1U;
                                goto next_list;
                            }
                        } else {
                            uint32_t mseq = 0;
                            if (scout_ht_lookup(mu, epoch, &mseq)) {
                                main_lines = mseq;
                            } else if (scout_safe_ptr(m, 8ULL, pbase, hw_bytes)) {
                                uint16_t maid = scout_arena_of(m, pbase, hw_bytes);
                                if (maid == cur_list_aid && maid != 0xFFFFU) {
                                    resyncs++;
                                    void *warp = m;
                                    for (int w = 0; w < 32; w++) {
                                        if (!warp || warp == sent || !scout_safe_ptr(warp, 8ULL, pbase, hw_bytes)) break;
                                        warp = *(void *const *)warp;
                                    }
                                    if (warp && warp != sent && scout_safe_ptr(warp, 8ULL, pbase, hw_bytes)) {
                                        next = warp;
                                        q.rd = q.wr;
                                        main_lines = scout_lines;
                                    }
                                    break;
                                } else if (maid != 0xFFFFU) {
                                    for (size_t j = k + 1U; j < list_count; j++) {
                                        uint8_t *js = arr + j * stride;
                                        void *jh = *(void *const *)js;
                                        if (jh && jh != js && scout_safe_ptr(jh, 8ULL, pbase, hw_bytes) &&
                                            scout_arena_of(jh, pbase, hw_bytes) == maid) {
                                            resyncs++;
                                            k = j - 1U;
                                            goto next_list;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    if ((scout_lines - main_lines) < lead_hi) break;
                    waits++;
                    int miss_waits = 0;
                    while ((scout_lines - main_lines) > lead_lo) {
                        for (int p = 0; p < 64; p++) __builtin_ia32_pause();
                        if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
                            __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) {
                            goto done_walk;
                        }
                        void *m2 = __atomic_load_n(iter_ptr, __ATOMIC_RELAXED);
                        if (m2) {
                            uintptr_t m2u = (uintptr_t)m2;
                            uint32_t mseq2 = 0;
                            if (scout_ht_lookup(m2u, epoch, &mseq2)) {
                                main_lines = mseq2;
                                miss_waits = 0;
                            } else if (m2u >= arr_begin && m2u < arr_end) {
                                size_t j = (size_t)((m2u - arr_begin) / stride);
                                if (j > k) {
                                    k = j - 1U;
                                    goto next_list;
                                }
                                if (++miss_waits >= 32) {
                                    main_lines = (scout_lines > lead_lo) ? (scout_lines - lead_lo) : 0U;
                                    break;
                                }
                            } else if (scout_safe_ptr(m2, 8ULL, pbase, hw_bytes)) {
                                uint16_t maid2 = scout_arena_of(m2, pbase, hw_bytes);
                                if (maid2 == cur_list_aid && maid2 != 0xFFFFU) {
                                    break;
                                }
                                if (++miss_waits >= 32) {
                                    main_lines = (scout_lines > lead_lo) ? (scout_lines - lead_lo) : 0U;
                                    break;
                                }
                            } else {
                                if (++miss_waits >= 32) {
                                    main_lines = (scout_lines > lead_lo) ? (scout_lines - lead_lo) : 0U;
                                    break;
                                }
                            }
                        } else if (++miss_waits >= 32) {
                            main_lines = (scout_lines > lead_lo) ? (scout_lines - lead_lo) : 0U;
                            break;
                        }
                    }
                    break;
                }
            }
            node = next;
        }
        while (q.rd != q.wr && node == sent) {
            if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
                __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch)
                goto done_walk;
            scout_pipe_pop(&q, plan, pipe_mode == 2, mode, pbase, hw_bytes, &sink);
        }
next_list:;
    }

done_walk:;
    (void)sink;
    __atomic_store_n(&scout_shared.last_waits, (uint32_t)waits, __ATOMIC_RELAXED);
    __atomic_store_n(&scout_shared.last_resyncs, (uint32_t)resyncs, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_runs, 1ULL, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_ents, ents, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_waits, waits, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_resyncs, resyncs, __ATOMIC_RELAXED);
}

static inline void scout_pace_time(uint64_t start_tsc, uint64_t last_dur,
                                   uint32_t last_lines, uint32_t cur_lines,
                                   uint32_t lead_hi, uint32_t lead_lo,
                                   const ScoutShared *sh,
                                   uint64_t my_epoch,
                                   unsigned long long *waits) {
    if (last_dur == 0ULL || last_lines == 0U || cur_lines <= lead_hi) return;
    uint64_t now = __builtin_ia32_rdtsc();
    uint64_t elapsed = (now > start_tsc) ? (now - start_tsc) : 0ULL;
    uint32_t est_main = (uint32_t)(((unsigned __int128)elapsed * (unsigned __int128)last_lines) / last_dur);
    if (cur_lines <= est_main + lead_hi) return;
    for (;;) {
        if (__atomic_load_n(&sh->state, __ATOMIC_ACQUIRE) != 2 ||
            __atomic_load_n(&sh->epoch, __ATOMIC_ACQUIRE) != my_epoch) return;
        now = __builtin_ia32_rdtsc();
        elapsed = (now > start_tsc) ? (now - start_tsc) : 0ULL;
        est_main = (uint32_t)(((unsigned __int128)elapsed * (unsigned __int128)last_lines) / last_dur);
        if (cur_lines <= est_main + lead_lo) return;
        if (waits) (*waits)++;
        for (int p = 0; p < 64; p++) __builtin_ia32_pause();
        if (elapsed >= last_dur) return;
    }
}

static inline void scout_mgr_update_ema(uint64_t *last_tsc, uint64_t dur) {
    if (dur < 5000ULL || dur > 500000000ULL) return;
    uint64_t prev = __atomic_load_n(last_tsc, __ATOMIC_RELAXED);
    uint64_t next = (prev == 0ULL) ? dur : ((prev * 3ULL + dur) >> 2);
    __atomic_store_n(last_tsc, next, __ATOMIC_RELAXED);
}

// Run on the EOL owner before the original function. Identify a surface
// only by the shape of the decoded list counts. Reject ambiguous matches.
static int scout_plan_match(const uint8_t *arr) {
    if (fa_eol.list_count > FA_MAX_EOL_LISTS || fa_eol.entry_stride < 4U ||
        fa_eol.count_off > fa_eol.entry_stride - 4U) return -1;
    uint32_t counts[FA_MAX_EOL_LISTS] = {0};
    uint64_t total = 0;
    for (size_t j = 0; j < fa_eol.list_count; j++) {
        memcpy(&counts[j], arr + j * fa_eol.entry_stride + fa_eol.count_off, sizeof(uint32_t));
        total += counts[j];
    }
    if (total < 128) return -1;
    int match = -1;
    for (uint32_t i = 0; i < pgsp_plan.header->surfaces; i++) {
        uint64_t diff = 0;
        for (size_t j = 0; j < FA_MAX_EOL_LISTS; j++) {
            uint32_t n = pgsp_plan.surfaces[i].counts[j];
            diff += counts[j] > n ? counts[j] - n : n - counts[j];
        }
        if (diff * 4 > total) continue;
        if (match >= 0) return -1;
        match = (int)i;
    }
    return match;
}

// The helper never loads from a predicted address, EOL node or live iterator.
// The first walk has no duration estimate yet, so limit it to one lead window.
static void scout_walk_plan(uint32_t surface, uint64_t start, uint64_t epoch) {
    if (surface >= pgsp_plan.header->surfaces) return;
    uint32_t begin = surface ? pgsp_plan.surfaces[surface - 1].end : 0U;
    uint32_t len = pgsp_plan.surfaces[surface].end - begin;
    uint64_t dur = __atomic_load_n(&pgsp_plan.duration[surface], __ATOMIC_RELAXED);
    uint32_t hi = __atomic_load_n(&scout_lead_lines, __ATOMIC_ACQUIRE);
    uint32_t lo = __atomic_load_n(&scout_lead_low, __ATOMIC_ACQUIRE);
    if (!dur && len > hi) len = hi;
    unsigned long long waits = 0, issued = 0, missing = 0;
    size_t hw = pgsp_hw_bytes();
    for (uint32_t i = 0; i < len; i++) {
        if ((i & 15U) == 0) {
            scout_pace_time(start, dur, len, i, hi, lo, &scout_shared, epoch, &waits);
            if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
                __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != epoch) break;
        }
        uint32_t line = __atomic_load_n(&pgsp_plan.lines[begin + i], __ATOMIC_ACQUIRE);
        size_t off = (size_t)(line - 1U) << 6;
        if (!line || off >= hw || hw - off < 64U) {
            missing++;
            continue;
        }
        if (cfg_scout == 2) __builtin_prefetch(pool_base + off, 0, 1);
        else __builtin_prefetch(pool_base + off, 0, 3);
        issued++;
    }
    __atomic_fetch_add(&pgsp_plan.issued, issued, __ATOMIC_RELAXED);
    __atomic_fetch_add(&pgsp_plan.missing, missing, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_runs, 1ULL, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_waits, waits, __ATOMIC_RELAXED);
}

static uint64_t scout2_wake(int job_kind, void *mgr_ptr, uint64_t start_tsc, int *out_won);

static void scout_walk_enm(void *enm_ptr, uint64_t start_tsc, uint64_t my_epoch) {
    if (!enm_ptr || !fa_enm.valid) return;
    const uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    if (hw_bytes > psz) hw_bytes = psz;

    const int mode = cfg_scout;
    const int do_ch = cfg_scout_children;
    const uint32_t lead_hi = __atomic_load_n(&scout_lead_lines, __ATOMIC_ACQUIRE);
    const uint32_t lead_lo = __atomic_load_n(&scout_lead_low, __ATOMIC_ACQUIRE);
    const uint64_t last_dur = __atomic_load_n(&scout_enm_last_tsc, __ATOMIC_RELAXED);
    const uint32_t last_lines = __atomic_load_n(&scout_enm_last_lines, __ATOMIC_RELAXED);

    int esg_s2_won = 0;
    uint64_t esg_s2_ep = 0;
    uint16_t esg_ep16 = 0;
    if (fa_enm.mode == 1 && do_ch &&
        __atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&scout2_topology_ok, __ATOMIC_ACQUIRE) &&
        !scout_ffm_detour_active && scout_ring != NULL) {
        esg_s2_ep = scout2_wake(SCOUT2_JOB_RING, NULL, 0, &esg_s2_won);
        esg_ep16 = esg_s2_won ? scout_ep16(esg_s2_ep) : 0U;
    }

    uint32_t lines = 0, objs = 0;
    uint64_t sink = 0;
    unsigned long long waits = 0;
    int completed = 1;

    const uint8_t *enm = (const uint8_t *)enm_ptr;
    const uint8_t *net_hdr = enm + fa_enm.net_list_off;
    if (!fa_safe_mem(net_hdr, 8ULL, pbase, hw_bytes)) {
        goto done_enm;
    }
    const uint8_t *net = *(const uint8_t *const *)net_hdr;
    size_t net_steps = 0;
    while (net && net != net_hdr && net_steps < 65536ULL) {
        if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
            __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) { completed = 0; goto done_enm; }
        if (!fa_safe_mem(net, fa_enm.sub_list_off + 8ULL, pbase, hw_bytes)) break;

        const uint8_t *sub_hdr = net + fa_enm.sub_list_off;
        const uint8_t *sub = *(const uint8_t *const *)sub_hdr;
        size_t sub_steps = 0;
        while (sub && sub != sub_hdr && sub_steps < 65536ULL) {
            if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
                __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) { completed = 0; goto done_enm; }
            if (fa_enm.mode == 1) {
                if (!fa_safe_mem(sub, fa_enm.esg_end_off + 8ULL, pbase, hw_bytes)) break;
                void *const *gb = *(void *const *const *)(sub + fa_enm.esg_begin_off);
                void *const *ge = *(void *const *const *)(sub + fa_enm.esg_end_off);
                if (gb && ge && ge > gb && fa_safe_mem(gb, 8ULL, pbase, hw_bytes)) {
                    size_t cnt = (size_t)(ge - gb);
                    if (cnt > 1000000ULL) cnt = 1000000ULL;
                    const FaListPlan *esg_pl = scout_esg_plan_get();
                    if (do_ch && (esg_pl->state == 0U ||
                                  (esg_pl->state == 1U && scout_esg_runs >= 16U)) &&
                        cnt >= 16U) {
                        uint8_t next_st = (esg_pl->state == 0U) ? 1U : 2U;
                        FaListPlan tmp;
                        if (fa_calibrate_ptr_array_plan(gb, cnt, 0, pbase, hw_bytes, &tmp)) {
                            tmp.state = next_st;
                            scout_esg_plan_put(&tmp);
                            esg_pl = scout_esg_plan_get();
                        }
                    } else if (esg_pl->state == 1U) {
                        scout_esg_runs++;
                    }
                    const int esg_offload = (esg_s2_won && esg_pl->uniform && esg_pl->n_children > 0U);
                    const uint32_t esg_ch_lines = esg_offload ? scout_plan_ch_lines(esg_pl) : 0U;
                    for (size_t i = 0; i < cnt; i++) {
                        if ((i & 63U) == 0U) {
                            if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
                                __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) { completed = 0; goto done_enm; }
                            scout_pace_time(start_tsc, last_dur, last_lines, lines, lead_hi, lead_lo, &scout_shared, my_epoch, &waits);
                        }
                        if (!fa_safe_mem(&gb[i], 8ULL, pbase, hw_bytes)) break;
                        const uint8_t *esg = (const uint8_t *)gb[i];
                        size_t need = 192ULL;
                        if (esg_pl->body_bytes > need) need = esg_pl->body_bytes;
                        if (fa_enm.esg_mem_stride > 0U && (size_t)fa_enm.esg_mem_end_off + 8ULL > need) {
                            need = (size_t)fa_enm.esg_mem_end_off + 8ULL;
                        }
                        if (!fa_safe_mem(esg, need, pbase, hw_bytes)) continue;
                        scout_touch(esg + 0x00, mode, pbase, hw_bytes, &sink);
                        scout_touch(esg + 0x40, mode, pbase, hw_bytes, &sink);
                        scout_touch(esg + 0x80, mode, pbase, hw_bytes, &sink);
                        lines += 3U;
                        objs++;
                        if (fa_enm.esg_mem_stride > 0U &&
                            fa_safe_mem(esg, (size_t)fa_enm.esg_mem_end_off + 8ULL, pbase, hw_bytes)) {
                            const uint8_t *mb = *(const uint8_t *const *)(esg + fa_enm.esg_mem_begin_off);
                            const uint8_t *me = *(const uint8_t *const *)(esg + fa_enm.esg_mem_end_off);
                            if (mb && me > mb) {
                                size_t mbytes = (size_t)(me - mb);
                                if (mbytes > 262144ULL) mbytes = 262144ULL;
                                if (fa_safe_mem(mb, mbytes, pbase, hw_bytes)) {
                                    uint32_t mstep = 0U;
                                    for (size_t mo = 0; mo < mbytes; mo += 64ULL) {
                                        scout_touch(mb + mo, mode, pbase, hw_bytes, &sink);
                                        lines++;
                                        if ((++mstep & 63U) == 0U) {
                                            if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
                                                __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) {
                                                completed = 0;
                                                goto done_enm;
                                            }
                                            scout_pace_time(start_tsc, last_dur, last_lines, lines, lead_hi, lead_lo, &scout_shared, my_epoch, &waits);
                                        }
                                    }
                                    objs += (uint32_t)(mbytes / fa_enm.esg_mem_stride);
                                }
                            }
                        }
                        if (esg_offload) {
                            scout_ring_push((uintptr_t)esg, SCOUT_RING_ESG, esg_ep16);
                            lines += esg_ch_lines;
                        } else if (do_ch && esg_pl->uniform && esg_pl->n_children > 0U) {
                            scout_chase_children(esg_pl, esg, mode, pbase, hw_bytes, &lines, &sink, NULL);
                        }
                    }
                }
            } else if (fa_enm.mode == 2) {
                if (fa_enm.has_cat_loop &&
                    fa_safe_mem(sub, (size_t)fa_enm.cat_end_off + 8ULL, pbase, hw_bytes)) {
                    const uint8_t *cb = *(const uint8_t *const *)(sub + fa_enm.cat_begin_off);
                    const uint8_t *ce = *(const uint8_t *const *)(sub + fa_enm.cat_end_off);
                    size_t stride = (size_t)fa_enm.cat_stride;
                    if (cb && ce && ce > cb && stride >= 0x20U &&
                        fa_safe_mem(cb, stride, pbase, hw_bytes)) {
                        size_t ncats = (size_t)(ce - cb) / stride;
                        if (ncats > 256ULL) ncats = 256ULL;
                        for (size_t ci = 0; ci < ncats; ci++) {
                            const uint8_t *cat = cb + ci * stride;
                            if (!fa_safe_mem(cat, (size_t)fa_enm.src_end_off + 8ULL, pbase, hw_bytes)) break;
                            void *const *sb = *(void *const *const *)(cat + fa_enm.src_begin_off);
                            void *const *se = *(void *const *const *)(cat + fa_enm.src_end_off);
                            if (!sb || !se || se <= sb || !fa_safe_mem(sb, 8ULL, pbase, hw_bytes)) continue;
                            size_t scnt = (size_t)(se - sb);
                            if (scnt > 1000000ULL) scnt = 1000000ULL;
                            for (size_t i = 0; i < scnt; i++) {
                                if ((i & 63U) == 0U) {
                                    if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
                                        __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) { completed = 0; goto done_enm; }
                                    scout_pace_time(start_tsc, last_dur, last_lines, lines, lead_hi, lead_lo, &scout_shared, my_epoch, &waits);
                                }
                                if (!fa_safe_mem(&sb[i], 8ULL, pbase, hw_bytes)) break;
                                const uint8_t *ees = (const uint8_t *)sb[i];
                                if (!fa_safe_mem(ees, 128ULL, pbase, hw_bytes)) continue;
                                scout_touch(ees + 0x00, mode, pbase, hw_bytes, &sink);
                                scout_touch(ees + 0x40, mode, pbase, hw_bytes, &sink);
                                lines += 2U;
                                objs++;
                            }
                        }
                    }
                }
                if (!fa_safe_mem(sub, fa_enm.tree_left_off + 8ULL, pbase, hw_bytes)) break;
                const uint8_t *tr_hdr = sub + fa_enm.tree_hdr_off;
                const uint8_t *tn = *(const uint8_t *const *)(sub + fa_enm.tree_left_off);
                size_t tr_steps = 0;
                while (tn && tn != tr_hdr && tr_steps < 131072ULL) {
                    if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
                        __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) { completed = 0; goto done_enm; }
                    if (!fa_safe_mem(tn, fa_enm.vec_end_off + 8ULL, pbase, hw_bytes)) break;
                    void *const *vb = *(void *const *const *)(tn + fa_enm.vec_begin_off);
                    void *const *ve = *(void *const *const *)(tn + fa_enm.vec_end_off);
                    if (vb && ve && ve > vb && fa_safe_mem(vb, 8ULL, pbase, hw_bytes)) {
                        size_t cnt = (size_t)(ve - vb);
                        if (cnt > 1000000ULL) cnt = 1000000ULL;
                        for (size_t i = 0; i < cnt; i++) {
                            if ((i & 63U) == 0U) {
                                if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) != 2 ||
                                    __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) != my_epoch) { completed = 0; goto done_enm; }
                                scout_pace_time(start_tsc, last_dur, last_lines, lines, lead_hi, lead_lo, &scout_shared, my_epoch, &waits);
                            }
                            if (!fa_safe_mem(&vb[i], 8ULL, pbase, hw_bytes)) break;
                            const uint8_t *ees = (const uint8_t *)vb[i];
                            if (!fa_safe_mem(ees, 128ULL, pbase, hw_bytes)) continue;
                            scout_touch(ees + 0x00, mode, pbase, hw_bytes, &sink);
                            scout_touch(ees + 0x40, mode, pbase, hw_bytes, &sink);
                            lines += 2U;
                            objs++;
                        }
                    }
                    tn = (const uint8_t *)fa_rb_tree_next(tn, tr_hdr, pbase, hw_bytes, 64);
                    tr_steps++;
                }
            }
            sub = *(const uint8_t *const *)sub;
            sub_steps++;
        }
        net = *(const uint8_t *const *)net;
        net_steps++;
    }

done_enm:;
    (void)sink;
    if (esg_s2_won && __atomic_load_n(&scout2_shared.epoch, __ATOMIC_ACQUIRE) == esg_s2_ep) {
        __atomic_store_n(&scout2_shared.state, 0, __ATOMIC_RELEASE);
    }
    if (completed && lines > 0U) __atomic_store_n(&scout_enm_last_lines, lines, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_mgr_runs, 1ULL, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_mgr_objs, objs, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_waits, waits, __ATOMIC_RELAXED);
}

static void scout_walk_ffm(void *ffm_ptr, uint64_t start_tsc, const ScoutShared *sh, uint64_t my_epoch) {
    if (!ffm_ptr || !fa_ffm.valid) return;
    const uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    if (hw_bytes > psz) hw_bytes = psz;

    const int mode = cfg_scout;
    const int do_ch = cfg_scout_children;
    const uint32_t seg_off = fa_ffm.seg_ptr_off;
    const uint32_t lead_hi = __atomic_load_n(&scout_lead_lines, __ATOMIC_ACQUIRE);
    const uint32_t lead_lo = __atomic_load_n(&scout_lead_low, __ATOMIC_ACQUIRE);
    const uint64_t last_dur = __atomic_load_n(&scout_ffm_last_tsc, __ATOMIC_RELAXED);
    const uint32_t last_lines = __atomic_load_n(&scout_ffm_last_lines, __ATOMIC_RELAXED);

    uint32_t lines = 0, objs = 0;
    uint64_t sink = 0;
    unsigned long long waits = 0;
    int completed = 1;

    if (__atomic_load_n(&sh->state, __ATOMIC_ACQUIRE) != 2 ||
        __atomic_load_n(&sh->epoch, __ATOMIC_ACQUIRE) != my_epoch) return;
    const uint8_t *ffm = (const uint8_t *)ffm_ptr;
    size_t ffm_need = (size_t)((fa_ffm.end_off > fa_ffm.begin_off ? fa_ffm.end_off : fa_ffm.begin_off) + 8U);
    if (!fa_safe_mem(ffm, ffm_need, pbase, hw_bytes)) return;
    void *const *fb = *(void *const *const *)(ffm + fa_ffm.begin_off);
    void *const *fe = *(void *const *const *)(ffm + fa_ffm.end_off);
    if (!fb || !fe || fe <= fb || !fa_safe_mem(fb, 8ULL, pbase, hw_bytes)) return;
    size_t cnt = (size_t)(fe - fb);
    if (cnt > 2000000ULL) cnt = 2000000ULL;

    const FaListPlan *ffm_pl = scout_ffm_plan_get();
    if (do_ch && (ffm_pl->state == 0U ||
                  (ffm_pl->state == 1U && __atomic_load_n(&scout_ffm_runs, __ATOMIC_RELAXED) >= 16U)) &&
        cnt >= 16U) {
        if (__atomic_exchange_n(&scout_ffm_cal_lock, 1, __ATOMIC_ACQ_REL) == 0) {
            ffm_pl = scout_ffm_plan_get();
            if (ffm_pl->state == 0U ||
                (ffm_pl->state == 1U && __atomic_load_n(&scout_ffm_runs, __ATOMIC_RELAXED) >= 16U)) {
                uint8_t next_st = (ffm_pl->state == 0U) ? 1U : 2U;
                FaListPlan tmp;
                if (fa_calibrate_ptr_array_plan(fb, cnt, 0, pbase, hw_bytes, &tmp)) {
                    tmp.state = next_st;
                    scout_ffm_plan_put(&tmp);
                }
            }
            __atomic_store_n(&scout_ffm_cal_lock, 0, __ATOMIC_RELEASE);
            ffm_pl = scout_ffm_plan_get();
        }
    } else if (ffm_pl->state == 1U) {
        __atomic_fetch_add(&scout_ffm_runs, 1U, __ATOMIC_RELAXED);
    }

    for (size_t i = 0; i < cnt; i++) {
        if ((i & 63U) == 0U) {
            if (__atomic_load_n(&sh->state, __ATOMIC_ACQUIRE) != 2 ||
                __atomic_load_n(&sh->epoch, __ATOMIC_ACQUIRE) != my_epoch) { completed = 0; goto done_ffm; }
            scout_pace_time(start_tsc, last_dur, last_lines, lines, lead_hi, lead_lo, sh, my_epoch, &waits);
        }
        if (!fa_safe_mem(&fb[i], 8ULL, pbase, hw_bytes)) break;
        const uint8_t *box = (const uint8_t *)fb[i];
        size_t need = 192ULL;
        if (seg_off > 0U && (size_t)seg_off + 8ULL > need) need = (size_t)seg_off + 8ULL;
        if (ffm_pl->body_bytes > need) need = ffm_pl->body_bytes;
        if (!fa_safe_mem(box, need, pbase, hw_bytes)) continue;
        scout_touch(box + 0x00, mode, pbase, hw_bytes, &sink);
        scout_touch(box + 0x40, mode, pbase, hw_bytes, &sink);
        scout_touch(box + 0x80, mode, pbase, hw_bytes, &sink);
        lines += 3U;
        objs++;
        if (do_ch) {
            if (seg_off > 0U) {
                const void *seg = *(const void *const *)(box + seg_off);
                if (seg) scout_touch_child(seg, 1U, mode, pbase, hw_bytes, &lines, &sink, NULL);
            }
            if (ffm_pl->uniform && ffm_pl->n_children > 0U) {
                scout_chase_children(ffm_pl, box, mode, pbase, hw_bytes, &lines, &sink, NULL);
            }
        }
    }

done_ffm:;
    (void)sink;
    if (completed && lines > 0U) __atomic_store_n(&scout_ffm_last_lines, lines, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_mgr_runs, 1ULL, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_mgr_objs, objs, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout_stat_waits, waits, __ATOMIC_RELAXED);
}

static void scout2_process_ring_item(const ScoutRingItem *it, uint16_t cur_ep16,
                                     int mode, uintptr_t pbase, size_t hw_bytes,
                                     uint32_t *out_lines, uint64_t *sink,
                                     unsigned long long *out_ents) {
    if (it->epoch16 != cur_ep16) return;
    const FaListPlan *pl = NULL;
    const uint8_t *obj = NULL;
    if (it->plan_idx == SCOUT_RING_ESG) {
        pl = scout_esg_plan_get();
        obj = (const uint8_t *)it->node;
    } else if (it->plan_idx < FA_MAX_EOL_LISTS) {
        pl = scout_eol_plan_get(it->plan_idx);
        obj = (const uint8_t *)it->node - (size_t)pl->node_off;
    }
    if (!pl || !pl->uniform || pl->n_children == 0U) return;
    if (!scout_safe_ptr(obj, pl->body_bytes, pbase, hw_bytes)) return;
    scout_chase_children(pl, obj, mode, pbase, hw_bytes, out_lines, sink, NULL);
    (*out_ents)++;
}

static void scout2_walk_ring(uint64_t my_epoch) {
    if (!scout_ring) return;
    const uint16_t cur_ep16 = scout_ep16(my_epoch);
    const uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    if (hw_bytes > psz) hw_bytes = psz;
    const int mode = cfg_scout;

    uint64_t rd = __atomic_load_n(&scout_ring_rd, __ATOMIC_RELAXED);
    uint64_t wr = __atomic_load_n(&scout_ring_wr, __ATOMIC_ACQUIRE);
    if (rd > wr || (wr - rd) > 512ULL) {
        rd = (wr > 64ULL) ? (wr - 64ULL) : 0ULL;
    }

    uint32_t lines = 0;
    uint64_t sink = 0;
    unsigned long long ents = 0, skips = 0;

    while (__atomic_load_n(&scout2_shared.state, __ATOMIC_ACQUIRE) == 2 &&
           __atomic_load_n(&scout2_shared.epoch, __ATOMIC_ACQUIRE) == my_epoch &&
           !__atomic_load_n(&scout2_shared.shutdown, __ATOMIC_ACQUIRE)) {
        wr = __atomic_load_n(&scout_ring_wr, __ATOMIC_ACQUIRE);
        if (wr <= rd) {
            for (int p = 0; p < 16; p++) __builtin_ia32_pause();
            continue;
        }
        if ((wr - rd) > 512ULL) {
            uint64_t target = wr - 64ULL;
            skips += (target - rd);
            rd = target;
        } else if ((wr - rd) < 16ULL) {
            for (int p = 0; p < 8; p++) __builtin_ia32_pause();
            uint64_t wr2 = __atomic_load_n(&scout_ring_wr, __ATOMIC_ACQUIRE);
            if (wr2 > wr) continue;
        }

        ScoutRingItem it = scout_ring[rd & SCOUT_RING_MASK];
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint64_t wr_chk = __atomic_load_n(&scout_ring_wr, __ATOMIC_ACQUIRE);
        if ((wr_chk - rd) >= (SCOUT_RING_SIZE - 256U)) {
            uint64_t target = wr_chk - 64ULL;
            skips += (target - rd);
            rd = target;
            continue;
        }
        rd++;
        scout2_process_ring_item(&it, cur_ep16, mode, pbase, hw_bytes, &lines, &sink, &ents);
    }
    (void)sink;
    (void)lines;
    __atomic_store_n(&scout_ring_rd, rd, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout2_stat_ents, ents, __ATOMIC_RELAXED);
    __atomic_fetch_add(&scout2_stat_skips, skips, __ATOMIC_RELAXED);
}
static void scout_apply_affinity(int cpu) {
    if (cpu >= 0 && cpu < CPU_SETSIZE) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(cpu, &set);
        (void)pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    }
}

static void *scout_thread_fn(void *arg) {
    (void)arg;
    fa_pin_register_scout(0, (pid_t)syscall(SYS_gettid),
                          __atomic_load_n(&scout_pinned_cpu, __ATOMIC_ACQUIRE));
    const uint64_t grace = scout_calibrate_grace_tsc();
    ScoutIdle idle = { .mode = scout_idle_mode() };
    scout_fb_start();

    uint64_t seen_epoch = 0;
    for (;;) {
        if (__atomic_load_n(&scout_shared.shutdown, __ATOMIC_SEQ_CST)) break;

        int repin = __atomic_exchange_n(&scout_shared.repin_cpu, -1, __ATOMIC_ACQ_REL);
        if (repin >= 0 && repin < CPU_SETSIZE) {
            scout_apply_affinity(repin);
            __atomic_store_n(&scout_pinned_cpu, repin, __ATOMIC_RELEASE);
            __atomic_fetch_add(&scout_stat_repins, 1ULL, __ATOMIC_RELAXED);
        }

        uint64_t ep = __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE);
        if (ep != seen_epoch) {
            int st = __atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE);
            if (st == 1) {
                __builtin_ia32_pause();
                continue;
            }
            seen_epoch = ep;
            if (st == 2) {
                int job = __atomic_load_n(&scout_shared.job_kind, __ATOMIC_RELAXED);
                void *mgr = __atomic_load_n(&scout_shared.mgr_ptr, __ATOMIC_RELAXED);
                uint64_t mtsc = __atomic_load_n(&scout_shared.mgr_start_tsc, __ATOMIC_RELAXED);
                uint32_t surface = __atomic_load_n(&scout_shared.plan_surface, __ATOMIC_RELAXED);
                void *arr = __atomic_load_n(&scout_shared.arr, __ATOMIC_RELAXED);
                void **iter = __atomic_load_n(&scout_shared.iter_ptr, __ATOMIC_RELAXED);
                __atomic_thread_fence(__ATOMIC_ACQUIRE);
                if (__atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE) == 2 &&
                    __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) == ep) {
                    if (job == SCOUT_JOB_ENM) {
                        if (mgr) scout_walk_enm(mgr, mtsc, ep);
                    } else if (job == SCOUT_JOB_FFM) {
                        if (mgr) scout_walk_ffm(mgr, mtsc, &scout_shared, ep);
                    } else if (pgsp_plan.header) {
                        scout_walk_plan(surface, mtsc, ep);
                    } else if (arr && iter) {
                        scout_walk_eol(arr, iter, ep);
                    }
                }
            }
            continue;
        }

        if (scout_grace_wait(&scout_shared, seen_epoch, grace, &idle)) continue;

        (void)__atomic_exchange_n(&scout_shared.futex_word, 0, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&scout_shared.epoch, __ATOMIC_SEQ_CST) != seen_epoch ||
            __atomic_load_n(&scout_shared.shutdown, __ATOMIC_SEQ_CST)) {
            __atomic_store_n(&scout_shared.futex_word, 1, __ATOMIC_SEQ_CST);
            continue;
        }
        syscall(SYS_futex, &scout_shared.futex_word, FUTEX_WAIT_PRIVATE, 0, NULL, NULL, 0);
    }
    scout_idle[0] = idle;
    fa_pin_set_scout_tid(0, 0);
    return NULL;
}

static void *scout2_thread_fn(void *arg) {
    (void)arg;
    fa_pin_register_scout(1, (pid_t)syscall(SYS_gettid),
                          __atomic_load_n(&scout2_pinned_cpu, __ATOMIC_ACQUIRE));
    const uint64_t grace = scout_calibrate_grace_tsc();
    ScoutIdle idle = { .mode = scout_idle_mode() };

    uint64_t seen_epoch = 0;
    for (;;) {
        if (__atomic_load_n(&scout2_shared.shutdown, __ATOMIC_SEQ_CST)) break;

        int repin = __atomic_exchange_n(&scout2_shared.repin_cpu, -1, __ATOMIC_ACQ_REL);
        if (repin >= 0 && repin < CPU_SETSIZE) {
            scout_apply_affinity(repin);
            __atomic_store_n(&scout2_pinned_cpu, repin, __ATOMIC_RELEASE);
            __atomic_fetch_add(&scout_stat_repins, 1ULL, __ATOMIC_RELAXED);
        }

        uint64_t ep = __atomic_load_n(&scout2_shared.epoch, __ATOMIC_ACQUIRE);
        if (ep != seen_epoch) {
            int st = __atomic_load_n(&scout2_shared.state, __ATOMIC_ACQUIRE);
            if (st == 1) {
                __builtin_ia32_pause();
                continue;
            }
            seen_epoch = ep;
            if (st == 2) {
                int job = __atomic_load_n(&scout2_shared.job_kind, __ATOMIC_RELAXED);
                void *mgr = __atomic_load_n(&scout2_shared.mgr_ptr, __ATOMIC_RELAXED);
                uint64_t mtsc = __atomic_load_n(&scout2_shared.mgr_start_tsc, __ATOMIC_RELAXED);
                __atomic_thread_fence(__ATOMIC_ACQUIRE);
                if (__atomic_load_n(&scout2_shared.state, __ATOMIC_ACQUIRE) == 2 &&
                    __atomic_load_n(&scout2_shared.epoch, __ATOMIC_ACQUIRE) == ep) {
                    if (job == SCOUT2_JOB_FFM) {
                        if (mgr) scout_walk_ffm(mgr, mtsc, &scout2_shared, ep);
                    } else {
                        scout2_walk_ring(ep);
                    }
                }
            }
            continue;
        }

        if (scout_grace_wait(&scout2_shared, seen_epoch, grace, &idle)) continue;

        (void)__atomic_exchange_n(&scout2_shared.futex_word, 0, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&scout2_shared.epoch, __ATOMIC_SEQ_CST) != seen_epoch ||
            __atomic_load_n(&scout2_shared.shutdown, __ATOMIC_SEQ_CST)) {
            __atomic_store_n(&scout2_shared.futex_word, 1, __ATOMIC_SEQ_CST);
            continue;
        }
        syscall(SYS_futex, &scout2_shared.futex_word, FUTEX_WAIT_PRIVATE, 0, NULL, NULL, 0);
    }
    scout_idle[1] = idle;
    fa_pin_set_scout_tid(1, 0);
    return NULL;
}

static void scout_ensure_started(void) {
    if (__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) return;
    if (__atomic_load_n(&scout_start_failed, __ATOMIC_ACQUIRE)) return;
    if (__atomic_load_n(&scout_shutting_down, __ATOMIC_ACQUIRE)) return;

    futex_lock(&scout_init_lock);
    if (__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&scout_start_failed, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&scout_shutting_down, __ATOMIC_ACQUIRE)) {
        futex_unlock(&scout_init_lock);
        return;
    }

    int main_cpu = fa_pin_is_enabled() ? fa_pin_main_cpu() : sched_getcpu();
    int pinned = scout_pick_cpu(main_cpu, &scout_main_l3_mask, &scout_core_siblings);
    __atomic_store_n(&scout_pinned_cpu, pinned, __ATOMIC_RELEASE);
    if (pinned < 0) {
        // No distinct non-sibling physical core sharing L3 (e.g. 1-core VM / taskset)
        __atomic_store_n(&scout_topology_ok, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&scout_start_failed, 1, __ATOMIC_RELEASE);
        futex_unlock(&scout_init_lock);
        return;
    }
    __atomic_store_n(&scout_topology_ok, 1, __ATOMIC_RELEASE);

    // Size scout_ht dynamically to fit <= L2 / 2 while covering lead window
    size_t l2_cap_sets = (scout_l2_bytes >> 1) / (2ULL * sizeof(ScoutHtEntry));
    uint32_t target_sets = 2048U;
    while (target_sets < 32768U && (target_sets << 1) <= l2_cap_sets) {
        target_sets <<= 1;
    }
    // Don't exceed what the lead window needs (lead_lines * 2 is plenty)
    uint32_t lead_lines = __atomic_load_n(&scout_lead_lines, __ATOMIC_ACQUIRE);
    uint32_t lead_sets = 2048U;
    while (lead_sets < target_sets && lead_sets < (lead_lines >> 1)) {
        lead_sets <<= 1;
    }
    // Minimum 8192 sets when L2 allows (>= 512 KiB L2)
    if (target_sets >= 8192U && lead_sets < 8192U) lead_sets = 8192U;
    scout_ht_sets = lead_sets;
    scout_ht_mask = scout_ht_sets - 1U;

    size_t ht_bytes = (size_t)scout_ht_sets * 2ULL * sizeof(ScoutHtEntry);
    void *hm = mmap(NULL, ht_bytes, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (hm == MAP_FAILED) {
        __atomic_store_n(&scout_topology_ok, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&scout_start_failed, 1, __ATOMIC_RELEASE);
        futex_unlock(&scout_init_lock);
        return;
    }
    scout_ht = (ScoutHtEntry *)hm;

    __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.futex_word, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&scout_shared.shutdown, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&scout_shared.repin_cpu, -1, __ATOMIC_RELEASE);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256ULL << 10);

    sigset_t all_sigs, old_sigs;
    sigfillset(&all_sigs);
    (void)pthread_sigmask(SIG_SETMASK, &all_sigs, &old_sigs);
    int rc = fa_pin_real_pthread_create(&scout_thread, &attr, scout_thread_fn, NULL);
    (void)pthread_sigmask(SIG_SETMASK, &old_sigs, NULL);
    pthread_attr_destroy(&attr);

    if (rc != 0) {
        munmap(scout_ht, ht_bytes);
        scout_ht = NULL;
        scout_ht_sets = 0;
        scout_ht_mask = 0;
        __atomic_store_n(&scout_topology_ok, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&scout_start_failed, 1, __ATOMIC_RELEASE);
        futex_unlock(&scout_init_lock);
        return;
    }
    // Optional second scout thread for dual-scout split pipeline (FA_SCOUT_THREADS=2)
    if (cfg_scout_threads >= 2) {
        int c2 = scout_pick_second_cpu(main_cpu, &scout_main_l3_mask,
                                       &scout_core_siblings, &scout2_core_siblings);
        if (c2 >= 0) {
            size_t rbytes = (size_t)SCOUT_RING_SIZE * sizeof(ScoutRingItem);
            void *rm = mmap(NULL, rbytes, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (rm != MAP_FAILED) {
                scout_ring = (ScoutRingItem *)rm;
                __atomic_store_n(&scout2_pinned_cpu, c2, __ATOMIC_RELEASE);
                __atomic_store_n(&scout2_topology_ok, 1, __ATOMIC_RELEASE);
                __atomic_store_n(&scout_ring_wr, 0ULL, __ATOMIC_RELEASE);
                __atomic_store_n(&scout_ring_rd, 0ULL, __ATOMIC_RELEASE);
                __atomic_store_n(&scout2_shared.state, 0, __ATOMIC_RELEASE);
                __atomic_store_n(&scout2_shared.futex_word, 1, __ATOMIC_SEQ_CST);
                __atomic_store_n(&scout2_shared.shutdown, 0, __ATOMIC_SEQ_CST);
                __atomic_store_n(&scout2_shared.repin_cpu, -1, __ATOMIC_RELEASE);

                pthread_attr_t attr2;
                pthread_attr_init(&attr2);
                pthread_attr_setstacksize(&attr2, 256ULL << 10);
                (void)pthread_sigmask(SIG_SETMASK, &all_sigs, &old_sigs);
                int rc2 = fa_pin_real_pthread_create(&scout2_thread, &attr2, scout2_thread_fn, NULL);
                (void)pthread_sigmask(SIG_SETMASK, &old_sigs, NULL);
                pthread_attr_destroy(&attr2);
                if (rc2 == 0) {
                    __atomic_store_n(&scout2_started, 1, __ATOMIC_RELEASE);
                } else {
                    munmap(scout_ring, rbytes);
                    scout_ring = NULL;
                    __atomic_store_n(&scout2_pinned_cpu, -1, __ATOMIC_RELEASE);
                    __atomic_store_n(&scout2_topology_ok, 0, __ATOMIC_RELEASE);
                }
            }
        }
    }
    __atomic_store_n(&scout_started, 1, __ATOMIC_RELEASE);
    futex_unlock(&scout_init_lock);
}

static void scout_tune_apply_decision(void) {
    uint64_t avg[4] = {0, 0, 0, 0};
    for (int a = 0; a < 4; a++) {
        if (scout_tune_ticks[a] == 0U || scout_tune_cycles[a] == 0ULL) {
            scout_tune_active = 0;
            scout_tune_arm = -1;
            return;
        }
        avg[a] = scout_tune_cycles[a] / (uint64_t)scout_tune_ticks[a];
    }
    int best_on = 1;
    if (avg[2] < avg[best_on]) best_on = 2;
    if (avg[3] < avg[best_on]) best_on = 3;
    if (avg[best_on] * 200ULL < avg[0] * 199ULL) {
        scout_set_lead(scout_arm_lead_lines(best_on));
        scout_auto_paused = 0;
        scout_auto_choice = best_on;
    } else {
        scout_auto_paused = 1;
        scout_auto_choice = 0;
    }
    scout_tune_active = 0;
    scout_tune_arm = -1;
    scout_tune_next_rearm = scout_tune_tick + 16384U;
}

static inline void scout_tune_on_enter(void *arr) {
    scout_tune_enter_arm_valid = 0U;
    if (!cfg_scout_auto || cfg_scout_lead_kb != 0 || !__atomic_load_n(&scout_topology_ok, __ATOMIC_ACQUIRE)) {
        return;
    }
    int fresh = (scout_tick_arr_cnt == 0U);
    for (uint32_t i = 0; i < scout_tick_arr_cnt && !fresh; i++) {
        if (scout_tick_arrs[i] == arr) fresh = 1;
    }
    if (fresh) {
        scout_tick_arr_cnt = 0U;
        uint32_t t = ++scout_tune_tick;
        if (t == 32U || (t >= scout_tune_next_rearm && !scout_tune_active)) {
            memset(scout_tune_cycles, 0, sizeof(scout_tune_cycles));
            memset(scout_tune_ticks, 0, sizeof(scout_tune_ticks));
            scout_tune_active = 1;
            scout_tune_arm = 0;
        }
        if (scout_tune_active) {
            uint32_t rel = (t < scout_tune_next_rearm) ? (t - 32U) : (t - scout_tune_next_rearm);
            if (rel >= 128U) {
                scout_tune_apply_decision();
            } else {
                int arm = (int)((rel >> 4) & 3U);
                scout_tune_arm = arm;
                scout_tune_ticks[arm]++;
                if (arm >= 1) {
                    scout_set_lead(scout_arm_lead_lines(arm));
                }
            }
        }
    }
    if (scout_tick_arr_cnt < SCOUT_TICK_ARRS) scout_tick_arrs[scout_tick_arr_cnt++] = arr;
    if (scout_tune_active && scout_tune_arm >= 0 && scout_tune_arm < 4) {
        scout_tune_t0 = __builtin_ia32_rdtsc();
        scout_tune_enter_arm_valid = 1U;
    }
}

static inline void scout_tune_on_exit(void) {
    if (scout_tune_enter_arm_valid && scout_tune_active && scout_tune_arm >= 0 && scout_tune_arm < 4) {
        uint64_t now = __builtin_ia32_rdtsc();
        if (now > scout_tune_t0) {
            scout_tune_cycles[scout_tune_arm] += (now - scout_tune_t0);
        }
    }
    scout_tune_enter_arm_valid = 0U;
}

static ScoutSurfaceHint *scout_surface_hint(void *arr) {
    int empty = -1;
    for (int i = 0; i < SCOUT_MAX_SURFACES; i++) {
        if (scout_surfaces[i].arr == arr) return &scout_surfaces[i];
        if (empty < 0 && scout_surfaces[i].arr == NULL) empty = i;
    }
    if (empty < 0) {
        empty = (int)(scout_surface_evict++ % SCOUT_MAX_SURFACES);
    }
    scout_surfaces[empty].arr = arr;
    scout_surfaces[empty].skip_cnt = 0;
    scout_surfaces[empty].is_tiny = 0;
    scout_surfaces[empty].lag_streak = 0;
    scout_surfaces[empty].lag_skip = 0;
    scout_surfaces[empty].lag_cnt = 0;
    return &scout_surfaces[empty];
}

static inline void scout_check_migration(void) {
    if (cfg_scout_cpu >= 0 && cfg_scout_cpu2 >= 0) return;
    if ((++scout_mig_check_cnt & 63U) != 0U) return;
    int cur_cpu = fa_pin_is_enabled() ? fa_pin_main_cpu() : sched_getcpu();
    if (cur_cpu < 0 || cur_cpu >= CPU_SETSIZE) return;
    int bad0 = (cfg_scout_cpu < 0) &&
               (!CPU_ISSET(cur_cpu, &scout_main_l3_mask) ||
                CPU_ISSET(cur_cpu, &scout_core_siblings));
    int bad2 = (__atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE) &&
                cfg_scout_cpu2 < 0 &&
                (!CPU_ISSET(cur_cpu, &scout_main_l3_mask) ||
                 CPU_ISSET(cur_cpu, &scout2_core_siblings)));
    if (bad0 || bad2) {
        cpu_set_t new_l3, new_sibs;
        int ncpu = scout_pick_cpu(cur_cpu, &new_l3, &new_sibs);
        if (ncpu >= 0) {
            scout_main_l3_mask = new_l3;
            scout_core_siblings = new_sibs;
            __atomic_store_n(&scout_topology_ok, 1, __ATOMIC_RELEASE);
            if (cfg_scout_cpu < 0 && ncpu != __atomic_load_n(&scout_pinned_cpu, __ATOMIC_RELAXED)) {
                __atomic_store_n(&scout_shared.repin_cpu, ncpu, __ATOMIC_RELEASE);
            }
            if (__atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE)) {
                cpu_set_t new_sibs2;
                int ncpu2 = scout_pick_second_cpu(cur_cpu, &new_l3, &new_sibs, &new_sibs2);
                if (ncpu2 >= 0) {
                    scout2_core_siblings = new_sibs2;
                    __atomic_store_n(&scout2_topology_ok, 1, __ATOMIC_RELEASE);
                    if (cfg_scout_cpu2 < 0 && ncpu2 != __atomic_load_n(&scout2_pinned_cpu, __ATOMIC_RELAXED)) {
                        __atomic_store_n(&scout2_shared.repin_cpu, ncpu2, __ATOMIC_RELEASE);
                    }
                } else {
                    __atomic_store_n(&scout2_topology_ok, 0, __ATOMIC_RELEASE);
                }
            }
        } else {
            __atomic_store_n(&scout_topology_ok, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&scout2_topology_ok, 0, __ATOMIC_RELEASE);
        }
    }
}

static uint64_t scout2_wake(int job_kind, void *mgr_ptr, uint64_t start_tsc, int *out_won) {
    if (out_won) *out_won = 0;
    if (!__atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&scout2_topology_ok, __ATOMIC_ACQUIRE)) return 0ULL;
    int expected = 0;
    if (!__atomic_compare_exchange_n(&scout2_shared.state, &expected, 1, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        return 0ULL;
    }
    scout2_shared.mgr_ptr       = mgr_ptr;
    scout2_shared.mgr_start_tsc = start_tsc;
    __atomic_store_n(&scout2_shared.job_kind, job_kind, __ATOMIC_RELAXED);
    uint64_t ep = __atomic_add_fetch(&scout2_shared.epoch, 1ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_shared.state, 2, __ATOMIC_RELEASE);
    if (__atomic_load_n(&scout2_shared.futex_word, __ATOMIC_SEQ_CST) == 0) {
        __atomic_store_n(&scout2_shared.futex_word, 1, __ATOMIC_SEQ_CST);
        syscall(SYS_futex, &scout2_shared.futex_word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
    }
    if (out_won) *out_won = 1;
    return ep;
}

static inline void scout_call_enter(void *arr, void *iter, ScoutSurfaceHint **out_sh, int *out_skip,
                                    uint64_t *out_epoch) {
    fa_pin_on_tick();
    if (__builtin_expect(!__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE), 0)) {
        scout_ensure_started();
    } else if (__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) {
        scout_check_migration();
    }
    ScoutSurfaceHint *sh = scout_surface_hint(arr);
    scout_tune_on_enter(arr);
    int skip = !__atomic_load_n(&scout_topology_ok, __ATOMIC_ACQUIRE);
    if (!skip && scout_tune_active && scout_tune_arm == 0) {
        skip = 1;
    } else if (!skip && !scout_tune_active && scout_auto_paused) {
        skip = 1;
    }
    if (!skip && sh && sh->is_tiny) {
        if (++sh->skip_cnt < 64U) {
            skip = 1;
        } else {
            sh->skip_cnt = 0;
        }
    }
    if (!skip && sh && !scout_tune_active && sh->lag_skip) {
        if (++sh->lag_cnt < 32U) {
            skip = 1;
        } else {
            sh->lag_cnt = 0;
        }
    }
    int surface = -1;
    if (!skip) {
        size_t hw_bytes = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
        size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
        if (hw_bytes > psz) hw_bytes = psz;
        size_t arr_bytes = (size_t)fa_eol.list_count * (size_t)fa_eol.entry_stride;
        if (!fa_safe_mem(arr, arr_bytes, (uintptr_t)pool_base, hw_bytes)) skip = 1;
        if (!skip && pgsp_plan.header) {
            surface = scout_plan_match(arr);
            if (surface < 0) {
                __atomic_fetch_add(&pgsp_plan.unmatched, 1ULL, __ATOMIC_RELAXED);
                skip = 1;
            }
        }
    }
    uint64_t ep = 0;
    if (!skip && __atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) {
        int expected = 0;
        if (__atomic_compare_exchange_n(&scout_shared.state, &expected, 1, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            int s2_won = 0;
            uint16_t ep16 = 0;
            if (cfg_scout_children && __atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE) &&
                __atomic_load_n(&scout2_topology_ok, __ATOMIC_ACQUIRE) && scout_ring != NULL) {
                uint64_t s2_ep = scout2_wake(SCOUT2_JOB_RING, NULL, 0, &s2_won);
                ep16 = s2_won ? scout_ep16(s2_ep) : 0U;
            }
            scout_eol_owns_s2 = s2_won;
            __atomic_store_n(&scout_shared.ring_ep16, ep16, __ATOMIC_RELEASE);
            if (pgsp_plan.header) {
                __atomic_store_n(&scout_shared.plan_surface, (uint32_t)surface, __ATOMIC_RELAXED);
                __atomic_store_n(&scout_shared.mgr_start_tsc, __builtin_ia32_rdtsc(), __ATOMIC_RELAXED);
            } else {
                __atomic_store_n(&scout_shared.arr, arr, __ATOMIC_RELAXED);
                __atomic_store_n(&scout_shared.iter_ptr, (void **)iter, __ATOMIC_RELAXED);
            }
            __atomic_store_n(&scout_shared.job_kind, SCOUT_JOB_EOL, __ATOMIC_RELAXED);
            ep = __atomic_add_fetch(&scout_shared.epoch, 1ULL, __ATOMIC_RELEASE);
            __atomic_store_n(&scout_shared.state, 2, __ATOMIC_RELEASE);
            if (__atomic_load_n(&scout_shared.futex_word, __ATOMIC_SEQ_CST) == 0) {
                __atomic_store_n(&scout_shared.futex_word, 1, __ATOMIC_SEQ_CST);
                syscall(SYS_futex, &scout_shared.futex_word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
            }
        } else {
            skip = 1;
        }
    }
    *out_sh = sh;
    *out_skip = skip;
    *out_epoch = ep;
}

static inline void scout_call_exit(void *arr, ScoutSurfaceHint *sh, int skip, uint64_t my_epoch) {
    scout_tune_on_exit();
    if (!skip) {
        if (__atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) == my_epoch) {
            if (pgsp_plan.header) {
                uint32_t surface = __atomic_load_n(&scout_shared.plan_surface, __ATOMIC_RELAXED);
                uint64_t start = __atomic_load_n(&scout_shared.mgr_start_tsc, __ATOMIC_RELAXED);
                if (surface < pgsp_plan.header->surfaces) {
                    scout_mgr_update_ema(&pgsp_plan.duration[surface], __builtin_ia32_rdtsc() - start);
                }
            }
            __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
        }
        if (pgsp_plan.header) return;
        if (scout_eol_owns_s2) {
            __atomic_store_n(&scout2_shared.state, 0, __ATOMIC_RELEASE);
            scout_eol_owns_s2 = 0;
        }
        if (sh) {
            uint32_t lw = __atomic_load_n(&scout_shared.last_waits, __ATOMIC_RELAXED);
            uint32_t lr = __atomic_load_n(&scout_shared.last_resyncs, __ATOMIC_RELAXED);
            if (!scout_tune_active || scout_tune_arm != 0) {
                if (lw == 0U && lr >= 4U) {
                    if (sh->lag_streak < 255U) sh->lag_streak++;
                    if (sh->lag_streak >= 4U) {
                        sh->lag_skip = 1U;
                        sh->lag_cnt = 0U;
                    }
                } else if (lw > 0U || lr < 2U) {
                    sh->lag_streak = 0U;
                    sh->lag_skip = 0U;
                }
            }
            uint32_t tot = 0;
            const uint8_t *base = (const uint8_t *)arr;
            const size_t lc = (size_t)fa_eol.list_count;
            const size_t st = (size_t)fa_eol.entry_stride;
            const size_t co = (size_t)fa_eol.count_off;
            for (size_t k = 0; k < lc; k++) {
                tot += *(const uint32_t *)(base + k * st + co);
            }
            sh->is_tiny = (tot < 128U) ? 1U : 0U;
        }
    }
}

static void hook_eol_scout_3arg(void *arr, int flag, void *iter) {
    ScoutSurfaceHint *sh = NULL;
    int skip = 1;
    uint64_t ep = 0;
    int rec = __atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE);
    if (__builtin_expect(cfg_pgsp_auto > 0 && rec, 0)) pgsp_record_eol_common(arr);
    int set_sh = (cfg_surf_shard > 0 && !rec);
    if (set_sh) tls_surf_shard = ((uint32_t)(hash64((uintptr_t)arr) & 7U)) + 1U;
    scout_call_enter(arr, iter, &sh, &skip, &ep);
    ((eol_update_3arg_fn)orig_scout_eol_raw)(arr, flag, iter);
    scout_call_exit(arr, sh, skip, ep);
    if (set_sh) tls_surf_shard = 0U;
}

static void hook_eol_scout_2arg(void *arr, void *iter) {
    ScoutSurfaceHint *sh = NULL;
    int skip = 1;
    uint64_t ep = 0;
    int rec = __atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE);
    if (__builtin_expect(cfg_pgsp_auto > 0 && rec, 0)) pgsp_record_eol_common(arr);
    int set_sh = (cfg_surf_shard > 0 && !rec);
    if (set_sh) tls_surf_shard = ((uint32_t)(hash64((uintptr_t)arr) & 7U)) + 1U;
    scout_call_enter(arr, iter, &sh, &skip, &ep);
    ((eol_update_2arg_fn)orig_scout_eol_raw)(arr, iter);
    scout_call_exit(arr, sh, skip, ep);
    if (set_sh) tls_surf_shard = 0U;
}

static inline uint64_t scout_mgr_wake(int job_kind, void *mgr_ptr, uint64_t start_tsc) {
    if (__builtin_expect(!__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE), 0)) {
        scout_ensure_started();
    }
    if (!__atomic_load_n(&scout_topology_ok, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) return 0ULL;
    int expected = 0;
    if (!__atomic_compare_exchange_n(&scout_shared.state, &expected, 1, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        return 0ULL;
    }
    scout_shared.mgr_ptr       = mgr_ptr;
    scout_shared.mgr_start_tsc = start_tsc;
    __atomic_store_n(&scout_shared.job_kind, job_kind, __ATOMIC_RELAXED);
    uint64_t ep = __atomic_add_fetch(&scout_shared.epoch, 1ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.state, 2, __ATOMIC_RELEASE);
    if (__atomic_load_n(&scout_shared.futex_word, __ATOMIC_SEQ_CST) == 0) {
        __atomic_store_n(&scout_shared.futex_word, 1, __ATOMIC_SEQ_CST);
        syscall(SYS_futex, &scout_shared.futex_word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
    }
    return ep;
}

static void hook_enm_scout_2x(void *enm_ptr, uint32_t worker_idx) {
    if (__builtin_expect(cfg_pgsp_auto > 0 && cfg_pgsp_ext > 0 &&
                         __atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE), 0)) {
        pgsp_record_enm_common(enm_ptr, __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE));
    }
    int entered = 0;
    if (!__atomic_load_n((const uint8_t *)enm_ptr + fa_enm.flag_off, __ATOMIC_ACQUIRE)) {
        int prev_in = __atomic_fetch_add(&scout_enm_inflight, 1, __ATOMIC_ACQ_REL);
        if (!__atomic_load_n((const uint8_t *)enm_ptr + fa_enm.flag_off, __ATOMIC_ACQUIRE)) {
            entered = 1;
            if (prev_in == 0) {
                uint64_t t0 = __builtin_ia32_rdtsc();
                __atomic_store_n(&scout_enm_enter_tsc, t0, __ATOMIC_RELAXED);
                uint64_t ep = scout_mgr_wake(SCOUT_JOB_ENM, enm_ptr, t0);
                __atomic_store_n(&scout_enm_owns_s0, ep ? 1 : 0, __ATOMIC_RELEASE);
            }
        } else {
            __atomic_sub_fetch(&scout_enm_inflight, 1, __ATOMIC_ACQ_REL);
        }
    }
    ((scout_mgr_update_fn)orig_scout_enm_raw)(enm_ptr, worker_idx);
    if (entered) {
        if (__atomic_sub_fetch(&scout_enm_inflight, 1, __ATOMIC_ACQ_REL) == 0) {
            if (__atomic_exchange_n(&scout_enm_owns_s0, 0, __ATOMIC_ACQ_REL)) {
                __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
            }
            uint64_t t0 = __atomic_load_n(&scout_enm_enter_tsc, __ATOMIC_RELAXED);
            uint64_t now = __builtin_ia32_rdtsc();
            if (now > t0) scout_mgr_update_ema(&scout_enm_last_tsc, now - t0);
        }
    }
}

static void hook_enm_scout_11(void *enm_ptr, uint32_t map_tick) {
    if (__builtin_expect(cfg_pgsp_auto > 0 && cfg_pgsp_ext > 0 &&
                         __atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE), 0)) {
        pgsp_record_enm_common(enm_ptr, __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE));
    }
    uint64_t t0 = __builtin_ia32_rdtsc();
    uint64_t my_ep = scout_mgr_wake(SCOUT_JOB_ENM, enm_ptr, t0);
    ((scout_mgr_update_fn)orig_scout_enm_raw)(enm_ptr, map_tick);
    if (my_ep != 0ULL && __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) == my_ep) {
        __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
    }
    uint64_t now = __builtin_ia32_rdtsc();
    if (now > t0) scout_mgr_update_ema(&scout_enm_last_tsc, now - t0);
}

static void hook_ffm_scout(void *ffm_ptr, uint32_t worker_idx) {
    if (__builtin_expect(cfg_pgsp_auto > 0 && cfg_pgsp_ext > 0 &&
                         __atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE), 0)) {
        pgsp_record_ffm_common(ffm_ptr, __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE));
    }
    if (__builtin_expect(!__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE), 0)) {
        scout_ensure_started();
    }
    const int use_s2 = (__atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE) &&
                        __atomic_load_n(&scout2_topology_ok, __ATOMIC_ACQUIRE));
    if (fa_ffm.pre_claimed) {
        uint64_t t0 = __builtin_ia32_rdtsc();
        int won = 0;
        uint64_t my_ep = 0;
        if (use_s2) {
            my_ep = scout2_wake(SCOUT2_JOB_FFM, ffm_ptr, t0, &won);
        } else {
            my_ep = scout_mgr_wake(SCOUT_JOB_FFM, ffm_ptr, t0);
            won = (my_ep != 0ULL);
        }
        ((scout_mgr_update_fn)orig_scout_ffm_raw)(ffm_ptr, worker_idx);
        if (won) {
            if (use_s2) {
                if (__atomic_load_n(&scout2_shared.epoch, __ATOMIC_ACQUIRE) == my_ep) {
                    __atomic_store_n(&scout2_shared.state, 0, __ATOMIC_RELEASE);
                }
            } else {
                if (__atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE) == my_ep) {
                    __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
                }
            }
            uint64_t now = __builtin_ia32_rdtsc();
            if (now > t0) scout_mgr_update_ema(&scout_ffm_last_tsc, now - t0);
        }
        return;
    }
    int entered = 0;
    if (!__atomic_load_n((const uint8_t *)ffm_ptr + fa_ffm.flag_off, __ATOMIC_ACQUIRE)) {
        int prev_in = __atomic_fetch_add(&scout_ffm_inflight, 1, __ATOMIC_ACQ_REL);
        if (!__atomic_load_n((const uint8_t *)ffm_ptr + fa_ffm.flag_off, __ATOMIC_ACQUIRE)) {
            entered = 1;
            if (prev_in == 0) {
                uint64_t t0 = __builtin_ia32_rdtsc();
                __atomic_store_n(&scout_ffm_enter_tsc, t0, __ATOMIC_RELAXED);
                if (use_s2) {
                    int w2 = 0;
                    (void)scout2_wake(SCOUT2_JOB_FFM, ffm_ptr, t0, &w2);
                    __atomic_store_n(&scout_ffm_owns_s2, w2, __ATOMIC_RELEASE);
                } else {
                    uint64_t ep = scout_mgr_wake(SCOUT_JOB_FFM, ffm_ptr, t0);
                    __atomic_store_n(&scout_ffm_owns_s0, ep ? 1 : 0, __ATOMIC_RELEASE);
                }
            }
        } else {
            __atomic_sub_fetch(&scout_ffm_inflight, 1, __ATOMIC_ACQ_REL);
        }
    }
    ((scout_mgr_update_fn)orig_scout_ffm_raw)(ffm_ptr, worker_idx);
    if (entered) {
        if (__atomic_sub_fetch(&scout_ffm_inflight, 1, __ATOMIC_ACQ_REL) == 0) {
            if (__atomic_exchange_n(&scout_ffm_owns_s2, 0, __ATOMIC_ACQ_REL)) {
                __atomic_store_n(&scout2_shared.state, 0, __ATOMIC_RELEASE);
            }
            if (__atomic_exchange_n(&scout_ffm_owns_s0, 0, __ATOMIC_ACQ_REL)) {
                __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
            }
            uint64_t t0 = __atomic_load_n(&scout_ffm_enter_tsc, __ATOMIC_RELAXED);
            uint64_t now = __builtin_ia32_rdtsc();
            if (now > t0) scout_mgr_update_ema(&scout_ffm_last_tsc, now - t0);
        }
    }
}

static void install_scout_hook(void) {
    if (pgsp_rec_active || !cfg_target_proc || cfg_scout <= 0) return;
    if (fa_eol.valid) {
        void *hook = fa_eol.has_flag ? (void *)&hook_eol_scout_3arg : (void *)&hook_eol_scout_2arg;
        if (install_trampoline_auto(fa_eol.addr, fa_eol.func_len, hook, &orig_scout_eol_raw)) {
            scout_detour_active = 1;
        }
    }
    if ((cfg_scout_mgr & 1) && fa_enm.valid) {
        void *eh = fa_enm.is_v11 ? (void *)&hook_enm_scout_11 : (void *)&hook_enm_scout_2x;
        if (install_trampoline_auto(fa_enm.addr, fa_enm.func_len, eh, &orig_scout_enm_raw)) {
            scout_enm_detour_active = 1;
        }
    }
    if ((cfg_scout_mgr & 2) && fa_ffm.valid) {
        size_t flen = fa_ffm.func_len - (fa_ffm.hook_addr - fa_ffm.addr);
        if (install_trampoline_auto(fa_ffm.hook_addr, flen, (void *)&hook_ffm_scout, &orig_scout_ffm_raw)) {
            scout_ffm_detour_active = 1;
        }
    }
}

static void scout_atfork_child(void) {
    if (scout_keep_enabled()) {
        memset(&scout_keep, 0, sizeof(scout_keep));
        // The child's first walk must be able to rediscover its own targets.
        memset(scout_plans_buf, 0, sizeof(scout_plans_buf));
        memset(scout_plans_runs, 0, sizeof(scout_plans_runs));
    }
    memset(scout_idle, 0, sizeof(scout_idle));
    memset(&scout_fb, 0, sizeof(scout_fb));
    if (scout_ht && scout_ht_sets > 0) {
        size_t ht_bytes = (size_t)scout_ht_sets * 2ULL * sizeof(ScoutHtEntry);
        munmap(scout_ht, ht_bytes);
    }
    scout_ht = NULL;
    scout_ht_sets = 0;
    scout_ht_mask = 0;
    if (scout_ring) {
        munmap(scout_ring, (size_t)SCOUT_RING_SIZE * sizeof(ScoutRingItem));
        scout_ring = NULL;
    }
    __atomic_store_n(&scout_ring_wr, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_ring_rd, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_init_lock, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_started, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shutting_down, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_started, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_ffm_cal_lock, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_ffm_plan_idx, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_ffm_runs, 0U, __ATOMIC_RELEASE);
    memset(scout_ffm_plans, 0, sizeof(scout_ffm_plans));
    __atomic_store_n(&scout_start_failed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_topology_ok, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_topology_ok, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_pinned_cpu, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_pinned_cpu, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.epoch, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.futex_word, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.shutdown, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.repin_cpu, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_shared.state, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_shared.epoch, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_shared.futex_word, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_shared.shutdown, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_shared.repin_cpu, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_enm_inflight, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_ffm_inflight, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_enm_owns_s0, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_ffm_owns_s0, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_ffm_owns_s2, 0, __ATOMIC_RELEASE);
    scout_eol_owns_s2 = 0;
    scout_tick_arr_cnt = 0U;
    scout_tune_tick = 0U;
    scout_tune_next_rearm = 16384U;
    scout_tune_active = 0;
    scout_tune_arm = -1;
    scout_auto_paused = 0;
    scout_auto_choice = -1;
    scout_tune_enter_arm_valid = 0U;
    memset(scout_tune_cycles, 0, sizeof(scout_tune_cycles));
    memset(scout_tune_ticks, 0, sizeof(scout_tune_ticks));
}

static void scout_shutdown(void) {
    __atomic_store_n(&scout_shutting_down, 1, __ATOMIC_RELEASE);
    futex_lock(&scout_init_lock);
    // Stop and join scout0 FIRST so it cannot wake scout2 during teardown (M5)
    if (__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&scout_shared.shutdown, 1, __ATOMIC_SEQ_CST);
        __atomic_store_n(&scout_shared.state, 0, __ATOMIC_RELEASE);
        (void)__atomic_exchange_n(&scout_shared.futex_word, 1, __ATOMIC_SEQ_CST);
        syscall(SYS_futex, &scout_shared.futex_word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
        (void)pthread_join(scout_thread, NULL);
        __atomic_store_n(&scout_started, 0, __ATOMIC_RELEASE);
    }
    if (__atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&scout2_shared.shutdown, 1, __ATOMIC_SEQ_CST);
        __atomic_store_n(&scout2_shared.state, 0, __ATOMIC_RELEASE);
        (void)__atomic_exchange_n(&scout2_shared.futex_word, 1, __ATOMIC_SEQ_CST);
        syscall(SYS_futex, &scout2_shared.futex_word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
        (void)pthread_join(scout2_thread, NULL);
        __atomic_store_n(&scout2_started, 0, __ATOMIC_RELEASE);
    }
    futex_unlock(&scout_init_lock);
}

static void scout_format_stats(char *buf, size_t cap) {
    if (!scout_detour_active && !scout_enm_detour_active && !scout_ffm_detour_active) {
        if (cap > 0) buf[0] = '\0';
        return;
    }
    uint32_t cal_cnt = 0;
    for (uint32_t k = 0; k < fa_eol.list_count && k < FA_MAX_EOL_LISTS; k++) {
        if (scout_eol_plan_get(k)->state > 0) cal_cnt++;
    }
    const char *auto_str = (!cfg_scout_auto || cfg_scout_lead_kb != 0) ? "manual" :
                           scout_tune_active ? "tuning" :
                           (scout_auto_choice == 0) ? "off" :
                           (scout_auto_choice == 1) ? "L3/32" :
                           (scout_auto_choice == 2) ? "L3/16" :
                           (scout_auto_choice == 3) ? "L3/8" : "warmup";
    int pos = snprintf(buf, cap,
             "[FA SCOUT] mode=%d thr=%d cpu=%d cpu2=%d l2=%.0fK l3=%.0fM ht=%uK lead=%uK auto=%s ch=%d pipe=%d cal=%u runs=%llu ents=%llu ch2=%llu sk2=%llu waits=%llu resyncs=%llu repins=%llu enm=%d ffm=%d mgr_runs=%llu mgr_objs=%llu\n",
             cfg_scout, cfg_scout_threads,
             __atomic_load_n(&scout_pinned_cpu, __ATOMIC_RELAXED),
             __atomic_load_n(&scout2_pinned_cpu, __ATOMIC_RELAXED),
             (double)scout_l2_bytes / 1024.0,
             (double)scout_l3_bytes / (1024.0 * 1024.0),
             (uint32_t)((scout_ht_sets * 2U * sizeof(ScoutHtEntry)) >> 10),
             (__atomic_load_n(&scout_lead_lines, __ATOMIC_RELAXED) << 6) >> 10, auto_str, cfg_scout_children, scout_pipe_mode(), cal_cnt,
             __atomic_load_n(&scout_stat_runs, __ATOMIC_RELAXED),
             __atomic_load_n(&scout_stat_ents, __ATOMIC_RELAXED),
             __atomic_load_n(&scout2_stat_ents, __ATOMIC_RELAXED),
             __atomic_load_n(&scout2_stat_skips, __ATOMIC_RELAXED),
             __atomic_load_n(&scout_stat_waits, __ATOMIC_RELAXED),
             __atomic_load_n(&scout_stat_resyncs, __ATOMIC_RELAXED),
             __atomic_load_n(&scout_stat_repins, __ATOMIC_RELAXED),
             scout_enm_detour_active, scout_ffm_detour_active,
             __atomic_load_n(&scout_stat_mgr_runs, __ATOMIC_RELAXED),
             __atomic_load_n(&scout_stat_mgr_objs, __ATOMIC_RELAXED));
    if (pgsp_plan.header && pos > 0 && (size_t)pos < cap) {
        pos += snprintf(buf + pos, cap - (size_t)pos,
                        "[FA SCOUT PLAN] surfaces=%u hints=%u issued=%llu missing=%llu unmatched=%llu\n",
                        pgsp_plan.header->surfaces, pgsp_plan.header->hints,
                        __atomic_load_n(&pgsp_plan.issued, __ATOMIC_RELAXED),
                        __atomic_load_n(&pgsp_plan.missing, __ATOMIC_RELAXED),
                        __atomic_load_n(&pgsp_plan.unmatched, __ATOMIC_RELAXED));
    }
    if (cfg_fb_budget && pos > 0 && (size_t)pos < cap) {
        pos += snprintf(buf + pos, cap - (size_t)pos,
                        "[FA SCOUT FB] mode=%d knee=%u latency_tsc=%u burst=%u window=%u hints=%llu/%llu throttled=%llu\n",
                        scout_fb_mode(), scout_fb.knee, scout_fb.latency, scout_fb.burst,
                        scout_fb.groups * scout_fb.burst, scout_fb.issued, scout_fb.nominal,
                        scout_fb.throttled);
    }
    if (cfg_keepalive && pos > 0 && (size_t)pos < cap) {
        pos += snprintf(buf + pos, cap - (size_t)pos,
                        "[FA SCOUT KEEP] active=%d lines=%u hints=%llu skipped=%llu\n",
                        scout_keep_enabled(), scout_keep.count, scout_keep.hints, scout_keep.skipped);
    }
    if (cfg_scout_wait && pos > 0 && (size_t)pos < cap) {
        static const char *const names[] = { "pause", "umwait", "mwaitx" };
        pos += snprintf(buf + pos, cap - (size_t)pos,
                        "[FA SCOUT WAIT] mode=%s waits=%llu mode2=%s waits2=%llu\n",
                        names[scout_idle[0].mode], scout_idle[0].waits,
                        names[scout_idle[1].mode], scout_idle[1].waits);
    }
    if (cfg_stats >= 2 && pos > 0 && (size_t)pos < cap) {
        char line[192];
        for (uint32_t k = 0; k < fa_eol.list_count && k < FA_MAX_EOL_LISTS; k++) {
            const FaListPlan *pl = scout_eol_plan_get(k);
            if (pl->state == 0U) continue;
            int ln = snprintf(line, sizeof(line),
                              "  [scout k=%2u] u=%u node=+0x%x body=%u ch=%u:",
                              k, pl->uniform, pl->node_off, pl->body_bytes, pl->n_children);
            for (uint8_t c = 0; c < pl->n_children && ln > 0 && (size_t)ln < sizeof(line); c++) {
                ln += snprintf(line + ln, sizeof(line) - (size_t)ln, " 0x%x(%u%s)",
                               pl->ch[c].off, pl->ch[c].lines,
                               pl->ch[c].has_sub ? "+2" : "");
            }
            if (ln > 0 && (size_t)ln < sizeof(line) - 1) {
                line[ln++] = '\n';
                line[ln] = '\0';
                fa_write_stderr(line, (size_t)ln);
            }
        }
    }
}
