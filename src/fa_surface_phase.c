// ============================================================================
// SpacePlatform tail phase scheduler (FA_SURFACE_PHASE — Stage A,
//                                     FA_SURFACE_AC    — Stage B)
//
// Lifts AsteroidCollector, Asteroid, and Thruster updates out of
// Surface::update() into explicit cross-surface phases right after the
// Map::surfaces loop.
//
// Stage A (FA_SURFACE_PHASE):
//   0 = off (default, never enabled by FA_ALL_OPT or FA_RELAXED)
//   1 = defer platform tail + split AsteroidCollector (Phase 1 then Phase 2)
//   2 = defer platform tail + unsplit AsteroidCollector (control vs mode 1)
//   3 = inline split AsteroidCollector (no deferral, control vs base)
//
// Stage B (FA_SURFACE_AC):
//   0 = off (default, never enabled by FA_ALL_OPT or FA_RELAXED)
//   1 = parallel per-platform AsteroidCollector Phase 1 using a persistent
//       worker pool with topology-aware CPU pinning. Phase 2 and Phase 3
//       remain serial in deterministic surface-index order.
// ============================================================================

#if defined(__x86_64__)
#include <limits.h>
#include <sched.h>
#include <stddef.h>
#include <time.h>
#include <xmmintrin.h>

#define FA_SPH_MAX_DEFERRED 128U
#define FA_SPH_MAX_PLAT_LOG 16U
#define FA_SPH_MAX_THREADS  8U
#define FA_SPH_MAX_WORKERS  (FA_SPH_MAX_THREADS - 1U)

typedef void (*FaSphEntFn)(void *);
typedef void (*FaSphSurfFn)(void *);
typedef void (*FaSphCbEmplaceFn)(void *, double *);
typedef void (*FaSphTaskFn)(void *ctx, uint32_t task_idx, uint32_t worker_id);

typedef struct {
    uint8_t  *surf;
    uint32_t  surf_idx;
    uint8_t  *ael;
    uint8_t   is_periodic;
    void    **map_iter_ptr;
} FaSphDeferred;

typedef struct {
    uint32_t surf_idx;
    uint64_t ticks;
    uint64_t ac_count;
    uint64_t ast_count;
    uint64_t thr_count;
    uint64_t p1_ns;
    uint64_t p2_ns;
    uint64_t ast_ns;
    uint64_t thr_ns;
} FaSphPlatStat;

typedef struct {
    uint32_t cnt;
    uint64_t p1_cpu_ns;
    uint64_t es_elec;
    uint64_t es_void;
    uint64_t es_other;
} FaSphTaskRes;

typedef struct {
    FaSphDeferred *deferred;
    uint32_t      *order;
    FaSphTaskRes  *res;
    uint32_t       slot63_off;
    uint32_t       node_off;
    FaSphEntFn     ac_fn;
    int            do_stats;
} FaSphAcBatch;

typedef struct FaSphPool FaSphPool;

typedef struct {
    FaSphPool *pool;
    uint32_t   wid; // 1..n_workers
    int        assigned_cpu;
} FaSphWorkerArg;

struct FaSphPool {
    // Cache-line separated atomics for low-latency dispatch & barrier
    __attribute__((aligned(64))) uint32_t epoch;
    __attribute__((aligned(64))) uint32_t shutdown;
    __attribute__((aligned(64))) uint32_t sleepers;
    __attribute__((aligned(64))) uint32_t next_task;
    __attribute__((aligned(64))) uint32_t n_tasks;
    __attribute__((aligned(64))) uint32_t active_workers;
    __attribute__((aligned(64))) uint32_t main_waiting;
    __attribute__((aligned(64))) uint32_t job_mxcsr;
    FaSphTaskFn                           job_fn;
    void                                 *job_ctx;

    uint32_t       n_workers;
    uint32_t       total_threads;
    int            main_cpu;
    int            worker_cpus[FA_SPH_MAX_WORKERS];
    uint8_t        started[FA_SPH_MAX_WORKERS];
    pthread_t      tids[FA_SPH_MAX_WORKERS];
    FaSphWorkerArg args[FA_SPH_MAX_WORKERS];
};

static FaSphDeferred sph_deferred[FA_SPH_MAX_DEFERRED];
static uint32_t      sph_deferred_count = 0U;
static uint8_t       sph_defer_on = 0U;
static __attribute__((aligned(64))) volatile uint8_t sph_ac_p1_only = 0U;
static uint8_t      *sph_cur_surf = NULL;
static uint32_t      sph_cur_surf_idx = 0U;

static FaSphEntFn    sph_ac_p2_fn = NULL;
static uint8_t      *sph_stubs_page = NULL;
static FaSphPool    *sph_pool = NULL;
static uint32_t      sph_auto_threads_cached = 0U;

// Stats (FA_STATS=2)
static uint64_t      sph_stat_ticks = 0ULL;
static uint64_t      sph_stat_defer_events = 0ULL;
static uint64_t      sph_stat_par_ticks = 0ULL;
static uint64_t      sph_stat_ser_ticks = 0ULL;
static uint64_t      sph_stat_unsafe_ticks = 0ULL;
static uint64_t      sph_stat_pass1_ns = 0ULL;
static uint64_t      sph_stat_p1_ns = 0ULL;
static uint64_t      sph_stat_p1_cpu_ns = 0ULL;
static uint64_t      sph_stat_p2_ns = 0ULL;
static uint64_t      sph_stat_ast_ns = 0ULL;
static uint64_t      sph_stat_thr_ns = 0ULL;
static uint64_t      sph_stat_wake_ns = 0ULL;
static uint64_t      sph_stat_wait_ns = 0ULL;
static uint64_t      sph_stat_ac_ents = 0ULL;
static uint64_t      sph_stat_ast_ents = 0ULL;
static uint64_t      sph_stat_thr_ents = 0ULL;
static uint64_t      sph_stat_es_elec = 0ULL;
static uint64_t      sph_stat_es_void = 0ULL;
static uint64_t      sph_stat_es_other = 0ULL;
static uint32_t      sph_stat_plats_n = 0U;
static FaSphPlatStat sph_stat_plats[FA_SPH_MAX_PLAT_LOG];
static int           sph_stat_last_main_cpu = -1;
static int           sph_stat_last_wcpus[FA_SPH_MAX_WORKERS] = { -1, -1, -1, -1, -1, -1, -1 };
static uint32_t      sph_stat_last_nw = 0U;

static inline uint64_t fa_sphase_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static FaSphPlatStat *fa_sphase_plat_slot(uint32_t surf_idx) {
    for (uint32_t i = 0; i < sph_stat_plats_n; i++) {
        if (sph_stat_plats[i].surf_idx == surf_idx) return &sph_stat_plats[i];
    }
    if (sph_stat_plats_n < FA_SPH_MAX_PLAT_LOG) {
        FaSphPlatStat *ps = &sph_stat_plats[sph_stat_plats_n++];
        memset(ps, 0, sizeof(*ps));
        ps->surf_idx = surf_idx;
        return ps;
    }
    return NULL;
}

// ============================================================================
// Pure helpers (shared by live execution and unit tests)
// ============================================================================

static int fa_sphase_surface_eligible(const uint8_t *surf, uint32_t plat_off, uint32_t poll_off) {
    if (!surf) return 0;
    const void *plat = *(const void *const *)(surf + plat_off);
    if (!plat) return 0;
    uint16_t poll = *(const uint16_t *)(surf + poll_off);
    return (poll == 0U) ? 1 : 0;
}

static void fa_sphase_slot_prepare(uint8_t *entry, uint8_t is_periodic, FaSphCbEmplaceFn cb_emplace) {
    if (cb_emplace) {
        cb_emplace(entry + 0x10U, (double *)(entry + 0x28U));
    }
    *(uint64_t *)(entry + 0x28U) = 0ULL; // lastTime = 0.0
    *(uint32_t *)(entry + 0x50U) = 0U;   // count = 0
    if (is_periodic) {
        double cmax = *(const double *)(entry + 0x38U);
        double cmin = *(const double *)(entry + 0x48U);
        *(double *)(entry + 0x30U) = cmax;
        *(uint64_t *)(entry + 0x38U) = 0ULL;
        *(double *)(entry + 0x40U) = cmin;
        *(uint64_t *)(entry + 0x48U) = 0ULL;
    }
}

static void fa_sphase_slot_finish(uint8_t *entry, uint64_t elapsed_ns, uint32_t count) {
    double ms = (double)elapsed_ns / 1000000.0;
    *(double *)(entry + 0x28U) = ms;
    double cmax = *(const double *)(entry + 0x38U);
    if (ms > cmax) {
        *(double *)(entry + 0x38U) = ms;
    }
    double cmin = *(const double *)(entry + 0x48U);
    if (cmin == 0.0 || ms < cmin) {
        *(double *)(entry + 0x48U) = ms;
    }
    *(uint32_t *)(entry + 0x50U) = count;
}

// Deterministic descending count sort, tie-breaking ascending by surf_idx.
static void fa_sphase_sort_order(const uint32_t *counts, const uint32_t *surf_idxs,
                                 uint32_t n, uint32_t *out_order) {
    for (uint32_t i = 0; i < n; i++) out_order[i] = i;
    for (uint32_t i = 1; i < n; i++) {
        uint32_t key = out_order[i];
        uint32_t kc = counts[key];
        uint32_t ks = surf_idxs[key];
        uint32_t j = i;
        while (j > 0U) {
            uint32_t prev = out_order[j - 1U];
            uint32_t pc = counts[prev];
            uint32_t ps = surf_idxs[prev];
            if (pc > kc || (pc == kc && ps <= ks)) break;
            out_order[j] = prev;
            j--;
        }
        out_order[j] = key;
    }
}

static inline void fa_sphase_count_es_local(const uint8_t *col,
                                            uint64_t *elec, uint64_t *void_c, uint64_t *other) {
    const uint8_t *es = *(const uint8_t *const *)(col + 0x140U);
    if (!es) { (*other)++; return; }
    uintptr_t vt = *(const uintptr_t *)es;
    if (vt == fa_surface_phase.vptr_elec_es) (*elec)++;
    else if (vt == fa_surface_phase.vptr_void_es) (*void_c)++;
    else (*other)++;
}

static inline void fa_sphase_count_es(const uint8_t *col) {
    if (__builtin_expect(cfg_stats < 2, 1)) return;
    fa_sphase_count_es_local(col, &sph_stat_es_elec, &sph_stat_es_void, &sph_stat_es_other);
}

// ============================================================================
// Topology-aware CPU pinning & persistent worker pool (Stage B)
// ============================================================================

static int fa_sphase_parse_cpu_list(const char *path, cpu_set_t *out) {
    CPU_ZERO(out);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[512];
    ssize_t n = read(fd, buf, sizeof(buf) - 1U);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    const char *p = buf;
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == '\n' || *p == '\t') p++;
        if (*p < '0' || *p > '9') break;
        int a = 0;
        while (*p >= '0' && *p <= '9') { a = a * 10 + (*p - '0'); p++; }
        int b = a;
        if (*p == '-') {
            p++;
            b = 0;
            while (*p >= '0' && *p <= '9') { b = b * 10 + (*p - '0'); p++; }
        }
        if (a >= 0 && b >= a && b < CPU_SETSIZE) {
            for (int c = a; c <= b; c++) CPU_SET(c, out);
        }
    }
    return 0;
}

static uint32_t fa_sphase_pick_worker_cpus(int main_cpu, uint32_t max_w,
                                           int *out_cpus, uint32_t *out_same_l3_phys) {
    for (uint32_t i = 0; i < max_w; i++) out_cpus[i] = -1;
    if (out_same_l3_phys) *out_same_l3_phys = 0U;
    if (max_w == 0U) return 0U;

    cpu_set_t allowed, main_sibs, shared_l3, used_cores, picked;
    CPU_ZERO(&allowed);
    CPU_ZERO(&main_sibs);
    CPU_ZERO(&shared_l3);
    CPU_ZERO(&used_cores);
    CPU_ZERO(&picked);

    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0) return 0U;
    if (main_cpu >= 0 && main_cpu < CPU_SETSIZE) {
        char path[128];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", main_cpu);
        if (fa_sphase_parse_cpu_list(path, &main_sibs) != 0) CPU_ZERO(&main_sibs);
        CPU_SET(main_cpu, &main_sibs);

        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cache/index3/shared_cpu_list", main_cpu);
        if (fa_sphase_parse_cpu_list(path, &shared_l3) != 0) CPU_ZERO(&shared_l3);
    }

    uint32_t n = 0U;
    uint32_t l3_phys = 0U;

    // Pass 1: distinct physical cores in same L3, excluding main_cpu & its HT siblings
    for (int c = 0; c < CPU_SETSIZE && n < max_w; c++) {
        if (!CPU_ISSET(c, &allowed) || CPU_ISSET(c, &main_sibs) || CPU_ISSET(c, &used_cores)) continue;
        if (CPU_COUNT(&shared_l3) > 0 && !CPU_ISSET(c, &shared_l3)) continue;
        out_cpus[n++] = c;
        l3_phys++;
        CPU_SET(c, &picked);
        cpu_set_t sibs;
        char path[128];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", c);
        if (fa_sphase_parse_cpu_list(path, &sibs) == 0) {
            CPU_OR(&used_cores, &used_cores, &sibs);
        } else {
            CPU_SET(c, &used_cores);
        }
    }
    if (out_same_l3_phys) *out_same_l3_phys = l3_phys;

    // Pass 2: distinct physical cores outside main L3 (other CCDs/sockets)
    for (int c = 0; c < CPU_SETSIZE && n < max_w; c++) {
        if (!CPU_ISSET(c, &allowed) || CPU_ISSET(c, &main_sibs) || CPU_ISSET(c, &used_cores)) continue;
        out_cpus[n++] = c;
        CPU_SET(c, &picked);
        cpu_set_t sibs;
        char path[128];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", c);
        if (fa_sphase_parse_cpu_list(path, &sibs) == 0) {
            CPU_OR(&used_cores, &used_cores, &sibs);
        } else {
            CPU_SET(c, &used_cores);
        }
    }

    // Pass 3: remaining HT siblings (excluding main_cpu's core) if user asks for more threads
    for (int c = 0; c < CPU_SETSIZE && n < max_w; c++) {
        if (!CPU_ISSET(c, &allowed) || CPU_ISSET(c, &main_sibs) || CPU_ISSET(c, &picked)) continue;
        out_cpus[n++] = c;
        CPU_SET(c, &picked);
    }

    return n;
}

static uint32_t fa_sphase_effective_threads(void) {
    if (cfg_surface_threads > 0) return (uint32_t)cfg_surface_threads;
    if (sph_auto_threads_cached > 0U) return sph_auto_threads_cached;
    int tmp[FA_SPH_MAX_WORKERS];
    uint32_t l3_phys = 0U;
    uint32_t picked = fa_sphase_pick_worker_cpus(sched_getcpu(), FA_SPH_MAX_WORKERS, tmp, &l3_phys);
    uint32_t w = l3_phys ? l3_phys : picked;
    if (w > 3U) w = 3U;
    sph_auto_threads_cached = 1U + w;
    return sph_auto_threads_cached;
}

static void fa_sphase_drain_tasks(FaSphPool *p, uint32_t wid) {
    uint32_t nt = __atomic_load_n(&p->n_tasks, __ATOMIC_ACQUIRE);
    FaSphTaskFn fn = p->job_fn;
    void *ctx = p->job_ctx;
    for (;;) {
        uint32_t idx = __atomic_fetch_add(&p->next_task, 1U, __ATOMIC_ACQ_REL);
        if (idx >= nt) break;
        fn(ctx, idx, wid);
    }
}

static void *fa_sphase_worker_main(void *arg) {
    FaSphWorkerArg *wa = (FaSphWorkerArg *)arg;
    FaSphPool *p = wa->pool;
    uint32_t wid = wa->wid;
    if (wa->assigned_cpu >= 0 && wa->assigned_cpu < CPU_SETSIZE) {
        cpu_set_t cs;
        CPU_ZERO(&cs);
        CPU_SET(wa->assigned_cpu, &cs);
        (void)pthread_setaffinity_np(pthread_self(), sizeof(cs), &cs);
    }

    uint32_t last_epoch = 0U;
    uint32_t spins = 0U;
    uint32_t my_mxcsr = _mm_getcsr();

    for (;;) {
        uint32_t ep;
        while ((ep = __atomic_load_n(&p->epoch, __ATOMIC_ACQUIRE)) == last_epoch) {
            if (__atomic_load_n(&p->shutdown, __ATOMIC_ACQUIRE)) return NULL;
            if (spins >= 4096U) {
                __atomic_fetch_add(&p->sleepers, 1U, __ATOMIC_SEQ_CST);
                if (__atomic_load_n(&p->epoch, __ATOMIC_SEQ_CST) == last_epoch &&
                    !__atomic_load_n(&p->shutdown, __ATOMIC_SEQ_CST)) {
                    (void)syscall(SYS_futex, &p->epoch, FUTEX_WAIT_PRIVATE, (int)last_epoch, NULL, NULL, 0);
                }
                __atomic_fetch_sub(&p->sleepers, 1U, __ATOMIC_RELAXED);
                spins = 0U;
            } else {
                __builtin_ia32_pause();
                spins++;
            }
        }
        if (__atomic_load_n(&p->shutdown, __ATOMIC_ACQUIRE)) return NULL;

        uint32_t jmx = __atomic_load_n(&p->job_mxcsr, __ATOMIC_ACQUIRE);
        if (jmx != my_mxcsr) {
            _mm_setcsr(jmx);
            my_mxcsr = jmx;
        }

        fa_sphase_drain_tasks(p, wid);
        last_epoch = ep;
        spins = 0U;

        uint32_t prev = __atomic_fetch_sub(&p->active_workers, 1U, __ATOMIC_ACQ_REL);
        if (prev == 1U && __atomic_load_n(&p->main_waiting, __ATOMIC_SEQ_CST)) {
            (void)syscall(SYS_futex, &p->active_workers, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
        }
    }
}

static void fa_surface_phase_shutdown(void) {
    FaSphPool *p = sph_pool;
    if (!p) return;
    __atomic_store_n(&p->shutdown, 1U, __ATOMIC_SEQ_CST);
    __atomic_fetch_add(&p->epoch, 1U, __ATOMIC_SEQ_CST);
    (void)syscall(SYS_futex, &p->epoch, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
    for (uint32_t i = 0; i < p->n_workers; i++) {
        if (p->started[i]) {
            (void)pthread_join(p->tids[i], NULL);
            p->started[i] = 0U;
        }
    }
    munmap(p, sizeof(FaSphPool));
    sph_pool = NULL;
}

static FaSphPool *fa_sphase_ensure_pool(uint32_t total_threads) {
    if (total_threads <= 1U) return NULL;
    if (total_threads > FA_SPH_MAX_THREADS) total_threads = FA_SPH_MAX_THREADS;
    if (sph_pool && sph_pool->total_threads == total_threads) return sph_pool;
    if (sph_pool) fa_surface_phase_shutdown();

    void *mem = mmap(NULL, sizeof(FaSphPool), PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return NULL;
    FaSphPool *p = (FaSphPool *)mem;
    p->total_threads = total_threads;
    p->n_workers = total_threads - 1U;
    p->main_cpu = sched_getcpu();
    uint32_t l3_phys = 0U;
    (void)fa_sphase_pick_worker_cpus(p->main_cpu, p->n_workers, p->worker_cpus, &l3_phys);

    sph_stat_last_main_cpu = p->main_cpu;
    sph_stat_last_nw = p->n_workers;
    for (uint32_t i = 0; i < p->n_workers; i++) {
        sph_stat_last_wcpus[i] = p->worker_cpus[i];
    }

    int failed = 0;
    for (uint32_t i = 0; i < p->n_workers; i++) {
        p->args[i].pool = p;
        p->args[i].wid = i + 1U;
        p->args[i].assigned_cpu = p->worker_cpus[i];
        if (pthread_create(&p->tids[i], NULL, fa_sphase_worker_main, &p->args[i]) != 0) {
            failed = 1;
            break;
        }
        p->started[i] = 1U;
    }
    sph_pool = p;
    if (failed) {
        fa_surface_phase_shutdown();
        return NULL;
    }
    return p;
}

static void fa_sphase_pool_dispatch(FaSphPool *p, uint32_t n_tasks,
                                    FaSphTaskFn fn, void *ctx, int do_stats) {
    if (!p || p->n_workers == 0U || n_tasks <= 1U) {
        for (uint32_t i = 0; i < n_tasks; i++) fn(ctx, i, 0U);
        return;
    }
    uint64_t tw0 = do_stats ? fa_sphase_now_ns() : 0ULL;
    p->job_fn = fn;
    p->job_ctx = ctx;
    __atomic_store_n(&p->n_tasks, n_tasks, __ATOMIC_RELEASE);
    __atomic_store_n(&p->next_task, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&p->job_mxcsr, _mm_getcsr(), __ATOMIC_RELEASE);
    __atomic_store_n(&p->active_workers, p->n_workers, __ATOMIC_RELEASE);
    __atomic_fetch_add(&p->epoch, 1U, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&p->sleepers, __ATOMIC_SEQ_CST) > 0U) {
        (void)syscall(SYS_futex, &p->epoch, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
    }
    if (do_stats) sph_stat_wake_ns += fa_sphase_now_ns() - tw0;

    fa_sphase_drain_tasks(p, 0U);

    uint64_t tb0 = do_stats ? fa_sphase_now_ns() : 0ULL;
    uint32_t spins = 0U;
    uint32_t aw;
    while ((aw = __atomic_load_n(&p->active_workers, __ATOMIC_ACQUIRE)) != 0U) {
        if (spins >= 65536U) {
            __atomic_store_n(&p->main_waiting, 1U, __ATOMIC_SEQ_CST);
            aw = __atomic_load_n(&p->active_workers, __ATOMIC_SEQ_CST);
            if (aw != 0U) {
                (void)syscall(SYS_futex, &p->active_workers, FUTEX_WAIT_PRIVATE, (int)aw, NULL, NULL, 0);
            }
            __atomic_store_n(&p->main_waiting, 0U, __ATOMIC_RELAXED);
            spins = 0U;
        } else {
            __builtin_ia32_pause();
            spins++;
        }
    }
    if (do_stats) sph_stat_wait_ns += fa_sphase_now_ns() - tb0;
}

// ============================================================================
// Stub emitters (PIC-clean absolute jumps, zero TLS relocations)
// ============================================================================

static size_t fa_sphase_emit_ac_p1_hook(uint8_t *buf, size_t cap,
                                        volatile uint8_t *flag_ptr,
                                        const uint8_t *orig_bytes, uint8_t orig_len,
                                        uintptr_t cont_addr, uintptr_t epilogue_addr) {
    size_t need = 10U + 3U + 6U + (size_t)orig_len + 14U + 14U;
    if (!buf || !flag_ptr || !orig_bytes || orig_len == 0U || cap < need) return 0U;
    size_t o = 0U;
    // movabs flag_ptr, %rax
    buf[o++] = 0x48; buf[o++] = 0xb8;
    uintptr_t fp = (uintptr_t)flag_ptr;
    memcpy(buf + o, &fp, 8); o += 8;
    // cmpb $0, (%rax)
    buf[o++] = 0x80; buf[o++] = 0x38; buf[o++] = 0x00;
    // je .run_orig
    buf[o++] = 0x74;
    size_t je_off = o++;
    // jmp *(%rip) -> epilogue_addr
    buf[o++] = 0xff; buf[o++] = 0x25;
    buf[o++] = 0; buf[o++] = 0; buf[o++] = 0; buf[o++] = 0;
    memcpy(buf + o, &epilogue_addr, 8); o += 8;
    // .run_orig:
    buf[je_off] = (uint8_t)(o - (je_off + 1U));
    memcpy(buf + o, orig_bytes, orig_len); o += orig_len;
    // jmp *(%rip) -> cont_addr
    buf[o++] = 0xff; buf[o++] = 0x25;
    buf[o++] = 0; buf[o++] = 0; buf[o++] = 0; buf[o++] = 0;
    memcpy(buf + o, &cont_addr, 8); o += 8;
    return o;
}

static size_t fa_sphase_emit_ac_p2_stub(uint8_t *buf, size_t cap,
                                        uint32_t frame_size,
                                        const uint8_t *orig_bytes, uint8_t orig_len,
                                        uintptr_t cont_addr) {
    size_t need = 20U + 3U + (size_t)orig_len + 12U;
    if (!buf || !orig_bytes || orig_len == 0U || cap < need) return 0U;
    size_t o = 0U;
    static const uint8_t pro[16] = {
        0x55,                         // push %rbp
        0x48, 0x89, 0xe5,             // mov  %rsp, %rbp
        0x41, 0x57,                   // push %r15
        0x41, 0x56,                   // push %r14
        0x41, 0x55,                   // push %r13
        0x41, 0x54,                   // push %r12
        0x53,                         // push %rbx
        0x48, 0x81, 0xec              // sub  $imm32, %rsp
    };
    memcpy(buf + o, pro, 16); o += 16;
    memcpy(buf + o, &frame_size, 4); o += 4;
    // mov %rdi, %r10
    buf[o++] = 0x49; buf[o++] = 0x89; buf[o++] = 0xfa;
    // Replayed instruction(s) at ac_p2_addr
    memcpy(buf + o, orig_bytes, orig_len); o += orig_len;
    // movabs cont_addr, %rax; jmp *%rax
    buf[o++] = 0x48; buf[o++] = 0xb8;
    memcpy(buf + o, &cont_addr, 8); o += 8;
    buf[o++] = 0xff; buf[o++] = 0xe0;
    return o;
}

static size_t fa_sphase_emit_map_loop_stub(uint8_t *buf, size_t cap,
                                           uintptr_t run_fn, uintptr_t exit_addr) {
    if (!buf || !run_fn || !exit_addr || cap < 32U) return 0U;
    size_t o = 0U;
    buf[o++] = 0x48; buf[o++] = 0x89; buf[o++] = 0xcf; // mov %rcx, %rdi
    buf[o++] = 0x48; buf[o++] = 0xb8;
    memcpy(buf + o, &run_fn, 8); o += 8;
    buf[o++] = 0xff; buf[o++] = 0xd0;                  // call *%rax
    buf[o++] = 0xff; buf[o++] = 0x25;
    buf[o++] = 0; buf[o++] = 0; buf[o++] = 0; buf[o++] = 0;
    memcpy(buf + o, &exit_addr, 8); o += 8;
    return o;
}

static size_t fa_sphase_emit_slot63_stub(uint8_t *buf, size_t cap,
                                         volatile uint8_t *defer_flag,
                                         const uint8_t *orig_bytes, uint8_t orig_len,
                                         uintptr_t cont_addr, uintptr_t on_slot63_fn) {
    size_t need = 10U + 3U + 2U + 12U + 12U + 2U + (size_t)orig_len + 14U;
    if (!buf || !defer_flag || !orig_bytes || orig_len == 0U || cap < need) return 0U;
    size_t o = 0U;
    buf[o++] = 0x48; buf[o++] = 0xb8;
    uintptr_t df = (uintptr_t)defer_flag;
    memcpy(buf + o, &df, 8); o += 8;
    buf[o++] = 0x80; buf[o++] = 0x38; buf[o++] = 0x00;
    buf[o++] = 0x74;
    size_t je_off = o++;
    buf[o++] = 0x4c; buf[o++] = 0x89; buf[o++] = 0xe7; // mov %r12, %rdi
    buf[o++] = 0x44; buf[o++] = 0x89; buf[o++] = 0xee; // mov %r13d, %esi
    buf[o++] = 0x48; buf[o++] = 0x89; buf[o++] = 0xda; // mov %rbx, %rdx
    buf[o++] = 0x48; buf[o++] = 0xb8;
    memcpy(buf + o, &on_slot63_fn, 8); o += 8;
    buf[o++] = 0xff; buf[o++] = 0xd0;                  // call *%rax
    buf[o++] = 0xff; buf[o++] = 0xe0;                  // jmp *%rax
    buf[je_off] = (uint8_t)(o - (je_off + 1U));
    memcpy(buf + o, orig_bytes, orig_len); o += orig_len;
    buf[o++] = 0xff; buf[o++] = 0x25;
    buf[o++] = 0; buf[o++] = 0; buf[o++] = 0; buf[o++] = 0;
    memcpy(buf + o, &cont_addr, 8); o += 8;
    return o;
}

// ============================================================================
// Prefetched entity list walkers (no eol_sort_maybe — 100% thread-safe & exact)
// ============================================================================

static inline void fa_sphase_pf_acoll(uint8_t *n1, uint8_t *sent, uint32_t node_off) {
    uint8_t *n2 = *(uint8_t *const *)n1;
    const uint8_t *e1 = n1 - node_off;
    const uint8_t *es = *(const uint8_t *const *)(e1 + 0x140);
    if (es) {
        __builtin_prefetch(es + 0x00, 0, 3);
        __builtin_prefetch(es + 0x40, 0, 3);
    }
    __builtin_prefetch(*(const void *const *)(e1 + 0x128), 0, 3);
    __builtin_prefetch(*(const void *const *)(e1 + 0x148), 0, 3);
    const uint8_t *cb = *(const uint8_t *const *)(e1 + 0x160);
    if (cb) __builtin_prefetch(cb + 0x1c0, 0, 3);
    __builtin_prefetch(*(const void *const *)(e1 + 0x168), 0, 3);
    __builtin_prefetch(*(const void *const *)(e1 + 0x198), 0, 3);
    if (n2 != sent) {
        const uint8_t *e2 = n2 - node_off;
        __builtin_prefetch(e2 + 0x040, 0, 3);
        __builtin_prefetch(e2 + 0x080, 0, 3);
        __builtin_prefetch(e2 + 0x0c0, 0, 3);
        __builtin_prefetch(e2 + 0x100, 0, 3);
        __builtin_prefetch(e2 + 0x140, 0, 3);
        __builtin_prefetch(e2 + 0x180, 0, 3);
        __builtin_prefetch(e2 + 0x1c0, 0, 3);
        uint8_t *n3 = *(uint8_t *const *)n2;
        if (n3 != sent) __builtin_prefetch(n3, 0, 3);
    } else {
        __builtin_prefetch(e1 + 0x040, 0, 3);
        __builtin_prefetch(e1 + 0x140, 0, 3);
    }
}

// Worker-safe AsteroidCollector Phase 1 walker: NEVER touches *map_iter_ptr (Map+0x80).
static uint32_t fa_sphase_walk_ac_p1_local(uint8_t *sent, uint32_t node_off, FaSphEntFn fn,
                                           int do_stats, uint64_t *out_elec,
                                           uint64_t *out_void, uint64_t *out_other) {
    uint8_t *cur = *(uint8_t *const *)sent;
    if (cur == sent) return 0U;
    uint32_t count = 0U;
    uint64_t elec = 0ULL, void_c = 0ULL, other = 0ULL;
    while (cur != sent) {
        uint8_t *n1 = *(uint8_t *const *)cur;
        if (n1 != sent) fa_sphase_pf_acoll(n1, sent, node_off);
        uint8_t *ent = cur - node_off;
        if (do_stats) fa_sphase_count_es_local(ent, &elec, &void_c, &other);
        fn(ent);
        cur = n1;
        count++;
    }
    if (do_stats) {
        *out_elec += elec;
        *out_void += void_c;
        *out_other += other;
    }
    return count;
}

static uint32_t fa_sphase_walk_ac_p2(uint8_t *sent, void **map_iter_ptr,
                                     uint32_t node_off, FaSphEntFn fn) {
    uint8_t *cur = *(uint8_t *const *)sent;
    if (cur == sent) return 0U;
    *map_iter_ptr = cur;
    uint32_t count = 0U;
    while (cur != sent) {
        uint8_t *n1 = *(uint8_t *const *)cur;
        *map_iter_ptr = n1;
        if (n1 != sent) fa_sphase_pf_acoll(n1, sent, node_off);
        fn(cur - node_off);
        cur = (uint8_t *)*map_iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_sphase_walk_asteroid(uint8_t *sent, void **map_iter_ptr,
                                        uint32_t node_off, FaSphEntFn fn) {
    uint8_t *cur = *(uint8_t *const *)sent;
    if (cur == sent) return 0U;
    *map_iter_ptr = cur;
    uint32_t count = 0U;
    while (cur != sent) {
        uint8_t *n1 = *(uint8_t *const *)cur;
        *map_iter_ptr = n1;
        if (n1 != sent) {
            uint8_t *n2 = *(uint8_t *const *)n1;
            if (n2 != sent) {
                uint8_t *n3 = *(uint8_t *const *)n2;
                const uint8_t *e2 = n2 - node_off;
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x080, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                if (n3 != sent) {
                    const uint8_t *e3 = n3 - node_off;
                    __builtin_prefetch(n3, 0, 3);
                    __builtin_prefetch(e3 + 0x040, 0, 3);
                    __builtin_prefetch(e3 + 0x0c0, 0, 3);
                    uint8_t *n4 = *(uint8_t *const *)n3;
                    if (n4 != sent) __builtin_prefetch(n4, 0, 3);
                }
            } else {
                const uint8_t *e1 = n1 - node_off;
                __builtin_prefetch(e1 + 0x040, 0, 3);
                __builtin_prefetch(e1 + 0x0c0, 0, 3);
            }
        }
        fn(cur - node_off);
        cur = (uint8_t *)*map_iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_sphase_walk_list(uint8_t *sent, void **map_iter_ptr,
                                    uint32_t node_off, FaSphEntFn fn,
                                    int count_es) {
    uint8_t *node = *(uint8_t **)sent;
    if (node == sent) return 0U;
    *map_iter_ptr = node;
    uint32_t count = 0U;
    while (node != sent) {
        uint8_t *next = *(uint8_t **)node;
        *map_iter_ptr = next;
        if (next != sent) __builtin_prefetch(next - node_off + 0x40, 0, 3);
        uint8_t *ent = node - node_off;
        if (count_es) fa_sphase_count_es(ent);
        fn(ent);
        node = (uint8_t *)*map_iter_ptr;
        count++;
    }
    return count;
}

static void fa_sphase_ac_p1_task(void *ctx, uint32_t task_idx, uint32_t worker_id) {
    (void)worker_id;
    FaSphAcBatch *b = (FaSphAcBatch *)ctx;
    uint32_t k = b->order[task_idx];
    FaSphDeferred *d = &b->deferred[k];
    uint8_t *e63 = d->ael + b->slot63_off;
    FaSphTaskRes *r = &b->res[k];
    uint64_t t0 = b->do_stats ? fa_sphase_now_ns() : 0ULL;
    uint32_t cnt = fa_sphase_walk_ac_p1_local(e63, b->node_off, b->ac_fn,
                                              b->do_stats, &r->es_elec,
                                              &r->es_void, &r->es_other);
    r->cnt = cnt;
    if (b->do_stats) r->p1_cpu_ns = fa_sphase_now_ns() - t0;
}

// ============================================================================
// Runtime Phase Execution
// ============================================================================

static uintptr_t fa_sphase_on_slot63(uint8_t *ael, uint32_t is_periodic, void **map_iter_ptr) {
    uint8_t *surf = sph_cur_surf;
    if (!fa_sphase_surface_eligible(surf, fa_surface_phase.surf_plat_off, fa_surface_phase.surf_poll_off)) {
        sph_defer_on = 0U;
        uint8_t *e63 = ael + fa_surface_phase.eol_slot63_off;
        FaSphCbEmplaceFn cb = (FaSphCbEmplaceFn)fa_surface_phase.cb_emplace_back_addr;
        fa_sphase_slot_prepare(e63, (uint8_t)(is_periodic & 1U), cb);
        if (*(uint8_t **)e63 != e63) {
            uint64_t t0 = fa_sphase_now_ns();
            uint32_t n = fa_sphase_walk_list(e63, map_iter_ptr, fa_surface_phase.eol_node_off,
                                             (FaSphEntFn)fa_surface_phase.ac_upd_addr, 0);
            if (n) fa_sphase_slot_finish(e63, fa_sphase_now_ns() - t0, n);
        }
        sph_defer_on = 1U;
        return fa_surface_phase.eol_slot64_addr;
    }

    if (cfg_surface_phase == 3) {
        uint8_t *e63 = ael + fa_surface_phase.eol_slot63_off;
        FaSphCbEmplaceFn cb = (FaSphCbEmplaceFn)fa_surface_phase.cb_emplace_back_addr;
        fa_sphase_slot_prepare(e63, (uint8_t)(is_periodic & 1U), cb);
        uint8_t *node = *(uint8_t **)e63;
        if (node != e63) {
            uint64_t t0 = fa_sphase_now_ns();
            uint32_t n = 0U;
            *map_iter_ptr = node;
            FaSphEntFn p1_fn = (FaSphEntFn)fa_surface_phase.ac_upd_addr;
            while (node != e63) {
                uint8_t *next = *(uint8_t **)node;
                *map_iter_ptr = next;
                uint8_t *ent = node - fa_surface_phase.eol_node_off;
                fa_sphase_count_es(ent);
                sph_ac_p1_only = 1U;
                p1_fn(ent);
                sph_ac_p1_only = 0U;
                sph_ac_p2_fn(ent);
                node = (uint8_t *)*map_iter_ptr;
                n++;
            }
            fa_sphase_slot_finish(e63, fa_sphase_now_ns() - t0, n);
        }
        return fa_surface_phase.eol_slot64_addr;
    }

    if (sph_deferred_count < FA_SPH_MAX_DEFERRED) {
        FaSphDeferred *d = &sph_deferred[sph_deferred_count++];
        d->surf = surf;
        d->surf_idx = sph_cur_surf_idx;
        d->ael = ael;
        d->is_periodic = (uint8_t)(is_periodic & 1U);
        d->map_iter_ptr = map_iter_ptr;
        sph_stat_defer_events++;
        return fa_surface_phase.eol_slot66_addr;
    }

    return fa_surface_phase.eol_slot64_addr;
}

static void fa_sphase_run_surfaces(uint8_t *map) {
    uint8_t **beg = *(uint8_t ***)(map + fa_surface_phase.map_surfaces_beg_off);
    uint8_t **end = *(uint8_t ***)(map + fa_surface_phase.map_surfaces_end_off);
    size_t n_surf = (size_t)(end - beg);
    FaSphSurfFn surf_upd = (FaSphSurfFn)fa_surface_phase.surf_upd_addr;
    FaSphCbEmplaceFn cb = (FaSphCbEmplaceFn)fa_surface_phase.cb_emplace_back_addr;
    FaSphEntFn ac_fn = (FaSphEntFn)fa_surface_phase.ac_upd_addr;
    FaSphEntFn ast_fn = (FaSphEntFn)fa_surface_phase.asteroid_upd_addr;
    FaSphEntFn thr_fn = (FaSphEntFn)fa_surface_phase.thruster_upd_addr;
    uint32_t node_off = fa_surface_phase.eol_node_off;
    uint32_t s63_off = fa_surface_phase.eol_slot63_off;
    int do_stats = (cfg_stats >= 2);

    sph_deferred_count = 0U;
    sph_stat_ticks++;

    // Pass 1: all surfaces 0..N-1
    uint64_t tp0 = do_stats ? fa_sphase_now_ns() : 0ULL;
    sph_defer_on = 1U;
    for (size_t i = 0; i < n_surf; i++) {
        uint8_t *s = *(uint8_t **)((*(uint8_t **)(map + fa_surface_phase.map_surfaces_beg_off)) + i * 8U);
        if (!s) continue;
        sph_cur_surf = s;
        sph_cur_surf_idx = (uint32_t)i;
        surf_upd(s);
    }
    sph_defer_on = 0U;
    sph_cur_surf = NULL;
    if (do_stats) sph_stat_pass1_ns += fa_sphase_now_ns() - tp0;

    uint32_t nd = sph_deferred_count;
    if (nd == 0U) return;

    uint64_t p1_ns_arr[FA_SPH_MAX_DEFERRED];
    uint32_t ac_cnt_arr[FA_SPH_MAX_DEFERRED];
    uint8_t  valid_mask[FA_SPH_MAX_DEFERRED];
    memset(p1_ns_arr, 0, nd * sizeof(uint64_t));
    memset(ac_cnt_arr, 0, nd * sizeof(uint32_t));
    memset(valid_mask, 0, nd);

    uint8_t **cur_beg = *(uint8_t ***)(map + fa_surface_phase.map_surfaces_beg_off);
    uint8_t **cur_end = *(uint8_t ***)(map + fa_surface_phase.map_surfaces_end_off);
    size_t cur_n = (size_t)(cur_end - cur_beg);

    if (cfg_surface_phase == 1) {
        uint32_t active_k[FA_SPH_MAX_DEFERRED];
        uint32_t active_cnt[FA_SPH_MAX_DEFERRED];
        uint32_t active_sidx[FA_SPH_MAX_DEFERRED];
        uint32_t active_plats = 0U;
        uint32_t total_ac = 0U;
        int all_safe = 1;
        uintptr_t vt_elec = fa_surface_phase.vptr_elec_es;
        uintptr_t vt_void = fa_surface_phase.vptr_void_es;

        // Deterministic preparation & energy-source safety pre-scan
        for (uint32_t k = 0; k < nd; k++) {
            FaSphDeferred *d = &sph_deferred[k];
            if (d->surf_idx >= cur_n || cur_beg[d->surf_idx] != d->surf) continue;
            valid_mask[k] = 1U;
            uint8_t *e63 = d->ael + s63_off;
            fa_sphase_slot_prepare(e63, d->is_periodic, cb);
            if (!surface_ac_active) continue;
            uint8_t *node = *(uint8_t *const *)e63;
            uint32_t c = 0U;
            while (node != e63) {
                const uint8_t *ent = node - node_off;
                const uint8_t *es = *(const uint8_t *const *)(ent + 0x140U);
                if (!es) {
                    all_safe = 0;
                } else {
                    uintptr_t vt = *(const uintptr_t *)es;
                    if (vt != vt_elec && vt != vt_void) all_safe = 0;
                }
                c++;
                node = *(uint8_t *const *)node;
            }
            if (c > 0U) {
                active_k[active_plats] = k;
                active_cnt[active_plats] = c;
                active_sidx[active_plats] = d->surf_idx;
                active_plats++;
                total_ac += c;
            }
        }

        uint32_t n_thr = surface_ac_active ? fa_sphase_effective_threads() : 1U;
        int do_par = surface_ac_active && all_safe &&
                     active_plats >= 2U &&
                     total_ac >= (uint32_t)cfg_surface_ac_min_ents &&
                     n_thr > 1U;
        if (surface_ac_active && !all_safe) sph_stat_unsafe_ticks++;

        FaSphPool *pool = do_par ? fa_sphase_ensure_pool(n_thr) : NULL;
        if (pool) {
            sph_stat_par_ticks++;
            uint32_t local_order[FA_SPH_MAX_DEFERRED];
            uint32_t task_to_k[FA_SPH_MAX_DEFERRED];
            fa_sphase_sort_order(active_cnt, active_sidx, active_plats, local_order);
            for (uint32_t i = 0; i < active_plats; i++) {
                task_to_k[i] = active_k[local_order[i]];
            }

            FaSphTaskRes res[FA_SPH_MAX_DEFERRED];
            memset(res, 0, nd * sizeof(FaSphTaskRes));
            FaSphAcBatch batch;
            batch.deferred = sph_deferred;
            batch.order = task_to_k;
            batch.res = res;
            batch.slot63_off = s63_off;
            batch.node_off = node_off;
            batch.ac_fn = ac_fn;
            batch.do_stats = do_stats;

            uint64_t t_wall0 = fa_sphase_now_ns();
            __atomic_store_n(&sph_ac_p1_only, 1U, __ATOMIC_RELEASE);
            fa_sphase_pool_dispatch(pool, active_plats, fa_sphase_ac_p1_task, &batch, do_stats);
            __atomic_store_n(&sph_ac_p1_only, 0U, __ATOMIC_RELEASE);
            uint64_t wall_ns = fa_sphase_now_ns() - t_wall0;

            if (do_stats) sph_stat_p1_ns += wall_ns;
            // Deterministic reduction in k = 0..nd-1 order
            for (uint32_t k = 0; k < nd; k++) {
                if (!valid_mask[k]) continue;
                uint32_t cnt = res[k].cnt;
                ac_cnt_arr[k] = cnt;
                if (cnt > 0U && total_ac > 0U) {
                    p1_ns_arr[k] = (wall_ns * (uint64_t)cnt) / (uint64_t)total_ac;
                }
                if (do_stats && cnt > 0U) {
                    sph_stat_p1_cpu_ns += res[k].p1_cpu_ns;
                    sph_stat_ac_ents += cnt;
                    sph_stat_es_elec += res[k].es_elec;
                    sph_stat_es_void += res[k].es_void;
                    sph_stat_es_other += res[k].es_other;
                    FaSphPlatStat *ps = fa_sphase_plat_slot(sph_deferred[k].surf_idx);
                    if (ps) { ps->ticks++; ps->ac_count += cnt; ps->p1_ns += res[k].p1_cpu_ns; }
                }
            }
        } else {
            // Serial Phase 2a (surface-index order)
            sph_stat_ser_ticks++;
            __atomic_store_n(&sph_ac_p1_only, 1U, __ATOMIC_RELEASE);
            for (uint32_t k = 0; k < nd; k++) {
                if (!valid_mask[k]) continue;
                FaSphDeferred *d = &sph_deferred[k];
                uint8_t *e63 = d->ael + s63_off;
                if (*(uint8_t *const *)e63 == e63) continue;
                uint64_t t0 = fa_sphase_now_ns();
                uint32_t cnt;
                if (all_safe) {
                    cnt = fa_sphase_walk_ac_p1_local(e63, node_off, ac_fn, do_stats,
                                                     &sph_stat_es_elec, &sph_stat_es_void,
                                                     &sph_stat_es_other);
                } else {
                    cnt = fa_sphase_walk_list(e63, d->map_iter_ptr, node_off, ac_fn, 1);
                }
                uint64_t dt = fa_sphase_now_ns() - t0;
                p1_ns_arr[k] = dt;
                ac_cnt_arr[k] = cnt;
                if (do_stats) {
                    sph_stat_p1_ns += dt;
                    sph_stat_p1_cpu_ns += dt;
                    sph_stat_ac_ents += cnt;
                    FaSphPlatStat *ps = fa_sphase_plat_slot(d->surf_idx);
                    if (ps) { ps->ticks++; ps->ac_count += cnt; ps->p1_ns += dt; }
                }
            }
            __atomic_store_n(&sph_ac_p1_only, 0U, __ATOMIC_RELEASE);
        }

        // Phase 2b: AsteroidCollector Phase 2 (serial, surface-index order)
        for (uint32_t k = 0; k < nd; k++) {
            if (!valid_mask[k]) continue;
            FaSphDeferred *d = &sph_deferred[k];
            uint8_t *e63 = d->ael + s63_off;
            if (*(uint8_t *const *)e63 == e63) continue;
            uint64_t t0 = fa_sphase_now_ns();
            uint32_t cnt = fa_sphase_walk_ac_p2(e63, d->map_iter_ptr, node_off, sph_ac_p2_fn);
            uint64_t dt = fa_sphase_now_ns() - t0;
            uint32_t tot_cnt = ac_cnt_arr[k] ? ac_cnt_arr[k] : cnt;
            if (tot_cnt > 0U) {
                fa_sphase_slot_finish(e63, p1_ns_arr[k] + dt, tot_cnt);
            }
            if (do_stats) {
                sph_stat_p2_ns += dt;
                FaSphPlatStat *ps = fa_sphase_plat_slot(d->surf_idx);
                if (ps) ps->p2_ns += dt;
            }
        }
    } else if (cfg_surface_phase == 2) {
        for (uint32_t k = 0; k < nd; k++) {
            FaSphDeferred *d = &sph_deferred[k];
            if (d->surf_idx >= cur_n || cur_beg[d->surf_idx] != d->surf) continue;
            valid_mask[k] = 1U;
            uint8_t *e63 = d->ael + s63_off;
            fa_sphase_slot_prepare(e63, d->is_periodic, cb);
            if (*(uint8_t *const *)e63 == e63) continue;
            uint64_t t0 = fa_sphase_now_ns();
            uint32_t cnt = fa_sphase_walk_list(e63, d->map_iter_ptr, node_off, ac_fn, 1);
            uint64_t dt = fa_sphase_now_ns() - t0;
            if (cnt > 0U) fa_sphase_slot_finish(e63, dt, cnt);
            if (do_stats) {
                sph_stat_p1_ns += dt;
                sph_stat_p1_cpu_ns += dt;
                sph_stat_ac_ents += cnt;
                FaSphPlatStat *ps = fa_sphase_plat_slot(d->surf_idx);
                if (ps) { ps->ticks++; ps->ac_count += cnt; ps->p1_ns += dt; }
            }
        }
    }

    // Phase 3: Asteroid (slot 64) + Thruster (slot 65) in surface-index order
    for (uint32_t k = 0; k < nd; k++) {
        if (!valid_mask[k]) continue;
        FaSphDeferred *d = &sph_deferred[k];
        // Slot 64: Asteroid (depth-2 AMAC prefetch matching fa_eol_asteroid_d2)
        uint8_t *e64 = d->ael + fa_surface_phase.eol_slot64_off;
        fa_sphase_slot_prepare(e64, d->is_periodic, cb);
        uint32_t na = 0U;
        uint64_t dta = 0ULL;
        if (*(uint8_t *const *)e64 != e64) {
            uint64_t t0 = fa_sphase_now_ns();
            na = fa_sphase_walk_asteroid(e64, d->map_iter_ptr, node_off, ast_fn);
            dta = fa_sphase_now_ns() - t0;
            if (na > 0U) fa_sphase_slot_finish(e64, dta, na);
        }
        // Slot 65: Thruster
        uint8_t *e65 = d->ael + fa_surface_phase.eol_slot65_off;
        fa_sphase_slot_prepare(e65, d->is_periodic, cb);
        uint32_t nt = 0U;
        uint64_t dtt = 0ULL;
        if (*(uint8_t *const *)e65 != e65) {
            uint64_t t0 = fa_sphase_now_ns();
            nt = fa_sphase_walk_list(e65, d->map_iter_ptr, node_off, thr_fn, 0);
            dtt = fa_sphase_now_ns() - t0;
            if (nt > 0U) fa_sphase_slot_finish(e65, dtt, nt);
        }
        if (do_stats) {
            sph_stat_ast_ns += dta;
            sph_stat_thr_ns += dtt;
            sph_stat_ast_ents += na;
            sph_stat_thr_ents += nt;
            FaSphPlatStat *ps = fa_sphase_plat_slot(d->surf_idx);
            if (ps) {
                ps->ast_count += na; ps->ast_ns += dta;
                ps->thr_count += nt; ps->thr_ns += dtt;
            }
        }
    }
    sph_deferred_count = 0U;
}

// ============================================================================
// Patching & rollback
// ============================================================================

static int fa_sphase_write_jmp5(uintptr_t site, uint8_t site_len, uintptr_t dst) {
    if (site_len < 5U) return 0;
    intptr_t rel = (intptr_t)dst - (intptr_t)(site + 5U);
    if (rel < INT32_MIN || rel > INT32_MAX) return 0;
    uintptr_t pg = site & ~4095ULL;
    size_t mlen = ((site + site_len) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    fa_hook_expect(site, site_len, FA_HOOK_PATCH);
    if (!fa_hook_unprotect(site, (void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
    uint8_t patch[16];
    memset(patch, 0x90, site_len);
    patch[0] = 0xe9;
    int32_t r32 = (int32_t)rel;
    memcpy(patch + 1, &r32, 4);
    memcpy((void *)site, patch, site_len);
    __builtin___clear_cache((char *)site, (char *)(site + site_len));
    mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
    return 1;
}

static void fa_sphase_restore(uintptr_t site, const uint8_t *orig, uint8_t len) {
    if (!site || !orig || len == 0U) return;
    uintptr_t pg = site & ~4095ULL;
    size_t mlen = ((site + len) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    if (mprotect((void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return;
    memcpy((void *)site, orig, len);
    __builtin___clear_cache((char *)site, (char *)(site + len));
    mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
}

static void install_surface_phase_detour(void) {
    if (!cfg_target_proc || cfg_surface_phase <= 0) return;
    if (cfg_surface_phase < 1 || cfg_surface_phase > 3) {
        surface_phase_inactive_reason = 1U;
        return;
    }
    if (!fa_surface_phase.valid) {
        surface_phase_inactive_reason = 2U;
        return;
    }
    uint8_t *page = (uint8_t *)fa_tl_alloc_near(fa_surface_phase.eol_slot63_addr);
    if (!page) {
        surface_phase_inactive_reason = 3U;
        return;
    }
    size_t off = 0U;
    uint8_t *map_stub = page + off;
    size_t map_sz = fa_sphase_emit_map_loop_stub(map_stub, 256U,
                                                 (uintptr_t)fa_sphase_run_surfaces,
                                                 fa_surface_phase.map_loop_exit_addr);
    if (!map_sz) { surface_phase_inactive_reason = 3U; return; }
    off += (map_sz + 15U) & ~15U;

    uint8_t *s63_stub = page + off;
    size_t s63_sz = fa_sphase_emit_slot63_stub(s63_stub, 256U,
                                               &sph_defer_on,
                                               fa_surface_phase.eol_slot63_orig,
                                               fa_surface_phase.eol_slot63_len,
                                               fa_surface_phase.eol_slot63_addr + fa_surface_phase.eol_slot63_len,
                                               (uintptr_t)fa_sphase_on_slot63);
    if (!s63_sz) { surface_phase_inactive_reason = 3U; return; }
    off += (s63_sz + 15U) & ~15U;

    uint8_t *p1_stub = NULL;
    uint8_t *p2_stub = NULL;
    if (cfg_surface_phase == 1 || cfg_surface_phase == 3) {
        p1_stub = page + off;
        size_t p1_sz = fa_sphase_emit_ac_p1_hook(p1_stub, 256U,
                                                 &sph_ac_p1_only,
                                                 fa_surface_phase.ac_p2_orig,
                                                 fa_surface_phase.ac_p2_len,
                                                 fa_surface_phase.ac_p2_next_addr,
                                                 fa_surface_phase.ac_epilogue_addr);
        if (!p1_sz) { surface_phase_inactive_reason = 3U; return; }
        off += (p1_sz + 15U) & ~15U;

        p2_stub = page + off;
        size_t p2_sz = fa_sphase_emit_ac_p2_stub(p2_stub, 256U,
                                                 fa_surface_phase.ac_frame_size,
                                                 fa_surface_phase.ac_p2_orig,
                                                 fa_surface_phase.ac_p2_len,
                                                 fa_surface_phase.ac_p2_next_addr);
        if (!p2_sz) { surface_phase_inactive_reason = 3U; return; }
        off += (p2_sz + 15U) & ~15U;
        sph_ac_p2_fn = (FaSphEntFn)p2_stub;
    }

    __builtin___clear_cache((char *)page, (char *)(page + off));
    if (mprotect(page, 4096U, PROT_READ | PROT_EXEC) != 0) {
        surface_phase_inactive_reason = 3U;
        return;
    }
    sph_stubs_page = page;

    int ok_map = 0, ok_s63 = 0, ok_p2 = 0;
    ok_map = fa_sphase_write_jmp5(fa_surface_phase.map_loop_addr, fa_surface_phase.map_loop_len, (uintptr_t)map_stub);
    if (ok_map) {
        ok_s63 = fa_sphase_write_jmp5(fa_surface_phase.eol_slot63_addr, fa_surface_phase.eol_slot63_len, (uintptr_t)s63_stub);
    }
    if (ok_map && ok_s63 && (cfg_surface_phase == 1 || cfg_surface_phase == 3)) {
        ok_p2 = fa_sphase_write_jmp5(fa_surface_phase.ac_p2_addr, fa_surface_phase.ac_p2_len, (uintptr_t)p1_stub);
    }
    int need_p2 = (cfg_surface_phase == 1 || cfg_surface_phase == 3);
    if (!ok_map || !ok_s63 || (need_p2 && !ok_p2)) {
        if (ok_p2)  fa_sphase_restore(fa_surface_phase.ac_p2_addr, fa_surface_phase.ac_p2_orig, fa_surface_phase.ac_p2_len);
        if (ok_s63) fa_sphase_restore(fa_surface_phase.eol_slot63_addr, fa_surface_phase.eol_slot63_orig, fa_surface_phase.eol_slot63_len);
        if (ok_map) fa_sphase_restore(fa_surface_phase.map_loop_addr, fa_surface_phase.map_loop_orig, fa_surface_phase.map_loop_len);
        sph_ac_p2_fn = NULL;
        surface_phase_inactive_reason = 3U;
        return;
    }

    surface_phase_active = 1;
    surface_phase_inactive_reason = 0U;
    if (cfg_surface_ac == 1 && cfg_surface_phase == 1 && cfg_ac_relaxed == 0) {
        surface_ac_active = 1;
    }
}

static void fa_surface_phase_atfork_child(void) {
    sph_pool = NULL; // Do not join parent's dead worker threads in child
    sph_deferred_count = 0U;
    sph_defer_on = 0U;
    sph_ac_p1_only = 0U;
    sph_cur_surf = NULL;
    sph_cur_surf_idx = 0U;
    sph_stat_ticks = 0ULL;
    sph_stat_defer_events = 0ULL;
    sph_stat_par_ticks = 0ULL;
    sph_stat_ser_ticks = 0ULL;
    sph_stat_unsafe_ticks = 0ULL;
    sph_stat_pass1_ns = 0ULL;
    sph_stat_p1_ns = 0ULL;
    sph_stat_p1_cpu_ns = 0ULL;
    sph_stat_p2_ns = 0ULL;
    sph_stat_ast_ns = 0ULL;
    sph_stat_thr_ns = 0ULL;
    sph_stat_wake_ns = 0ULL;
    sph_stat_wait_ns = 0ULL;
    sph_stat_ac_ents = 0ULL;
    sph_stat_ast_ents = 0ULL;
    sph_stat_thr_ents = 0ULL;
    sph_stat_es_elec = 0ULL;
    sph_stat_es_void = 0ULL;
    sph_stat_es_other = 0ULL;
    sph_stat_plats_n = 0U;
    sph_stat_last_nw = 0U;
}

static void fa_surface_phase_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0U) return;
    double p1_ms = (double)sph_stat_p1_ns / 1000000.0;
    double p1_cpu_ms = (double)sph_stat_p1_cpu_ns / 1000000.0;
    double p2_ms = (double)sph_stat_p2_ns / 1000000.0;
    double ac_tot = p1_ms + p2_ms;
    double p1_pct = (ac_tot > 0.0) ? (100.0 * p1_ms / ac_tot) : 0.0;
    double ast_ms = (double)sph_stat_ast_ns / 1000000.0;
    double thr_ms = (double)sph_stat_thr_ns / 1000000.0;
    double pass1_ms = (double)sph_stat_pass1_ns / 1000000.0;
    double wake_ms = (double)sph_stat_wake_ns / 1000000.0;
    double wait_ms = (double)sph_stat_wait_ns / 1000000.0;
    int n = snprintf(buf, cap,
        "[FA SPH] mode=%d on=%d reason=%u ac=%d(on=%d,thr=%d,min=%d) ticks=%lu def=%lu par=%lu ser=%lu unsafe=%lu pass1_ms=%.2f ac_p1_wall_ms=%.2f ac_p1_cpu_ms=%.2f ac_p2_ms=%.2f p1_pct=%.1f%% wake_ms=%.2f wait_ms=%.2f ast_ms=%.2f thr_ms=%.2f ents(ac=%lu,ast=%lu,thr=%lu) es(elec=%lu,void=%lu,other=%lu)\n",
        cfg_surface_phase, surface_phase_active, (unsigned)surface_phase_inactive_reason,
        cfg_surface_ac, surface_ac_active, cfg_surface_threads, cfg_surface_ac_min_ents,
        (unsigned long)sph_stat_ticks, (unsigned long)sph_stat_defer_events,
        (unsigned long)sph_stat_par_ticks, (unsigned long)sph_stat_ser_ticks,
        (unsigned long)sph_stat_unsafe_ticks,
        pass1_ms, p1_ms, p1_cpu_ms, p2_ms, p1_pct, wake_ms, wait_ms, ast_ms, thr_ms,
        (unsigned long)sph_stat_ac_ents, (unsigned long)sph_stat_ast_ents,
        (unsigned long)sph_stat_thr_ents,
        (unsigned long)sph_stat_es_elec, (unsigned long)sph_stat_es_void,
        (unsigned long)sph_stat_es_other);
    if (sph_stat_last_nw > 0U && (size_t)n < cap) {
        n += snprintf(buf + n, cap - (size_t)n,
            "  [SPH pool] main_cpu=%d workers=%u cpus=[",
            sph_stat_last_main_cpu, sph_stat_last_nw);
        for (uint32_t i = 0; i < sph_stat_last_nw && (size_t)n < cap; i++) {
            n += snprintf(buf + n, cap - (size_t)n, "%s%d", i ? "," : "", sph_stat_last_wcpus[i]);
        }
        if ((size_t)n < cap) n += snprintf(buf + n, cap - (size_t)n, "]\n");
    }
    for (uint32_t i = 0; i < sph_stat_plats_n && (size_t)n < cap; i++) {
        const FaSphPlatStat *ps = &sph_stat_plats[i];
        double pp1 = (double)ps->p1_ns / 1000000.0;
        double pp2 = (double)ps->p2_ns / 1000000.0;
        double pt = pp1 + pp2;
        double pct = (pt > 0.0) ? (100.0 * pp1 / pt) : 0.0;
        double ac_avg = ps->ticks ? (double)ps->ac_count / (double)ps->ticks : 0.0;
        n += snprintf(buf + n, cap - (size_t)n,
            "  [SPH plat idx=%u] ticks=%lu ac/t=%.1f p1_ms=%.2f p2_ms=%.2f p1_pct=%.1f%% ast_ms=%.2f thr_ms=%.2f\n",
            ps->surf_idx, (unsigned long)ps->ticks, ac_avg, pp1, pp2, pct,
            (double)ps->ast_ns / 1000000.0, (double)ps->thr_ns / 1000000.0);
    }
    if ((size_t)n >= cap) buf[cap - 1U] = '\0';
}

#else
static void fa_surface_phase_atfork_child(void) {}
static void fa_surface_phase_shutdown(void) {}
static void install_surface_phase_detour(void) {}
static void fa_surface_phase_format_stats(char *buf, size_t cap) { if (buf && cap) buf[0] = '\0'; }
#endif
