// ============================================================================
// Tick Thread and Prefetcher CPU Pinning (FA_PIN_THREADS)
// Pins the active tick thread to one chosen core, keeps all other game threads
// off it, and places FA_SCOUT prefetcher thread(s) on the last shared L3 CPU.
// ============================================================================

typedef int (*fa_pthread_create_fn)(pthread_t *, const pthread_attr_t *,
                                    void *(*)(void *), void *);
typedef uint64_t (*fa_pin_tick_fn)(void *);
typedef void (*fa_pin_eol_3arg_fn)(void *, int, void *);
typedef void (*fa_pin_eol_2arg_fn)(void *, void *);

typedef struct {
    void *(*fn)(void *);
    void   *arg;
} FaPinStart;

static fa_pthread_create_fn pin_real_pthread_create;
static int                  pin_lock;
static int                  pin_enabled;
static int                  pin_ready;
static int                  pin_hook_active;
static int                  pin_main_cpu = -1;
static int                  pin_other_count;
static pid_t                pin_tick_tid;
static pid_t                pin_scout_tids[2];
static cpu_set_t            pin_proc_allowed;
static cpu_set_t            pin_main_set;
static cpu_set_t            pin_other_set;
static cpu_set_t            pin_main_l3_mask;
static cpu_set_t            pin_main_sibs;
static void                *orig_pin_tick_raw;
static void                *orig_pin_eol_raw;
static unsigned long long   pin_stat_applies;
static unsigned long long   pin_stat_spawned;

static __thread __attribute__((tls_model("initial-exec"))) pid_t tls_pin_tid;

// Shared sysfs CPU topology helpers (also used by fa_scout.c)

static int fa_sysfs_read(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    return (int)n;
}

static size_t fa_parse_cache_size(const char *s) {
    size_t val = 0;
    while (*s >= '0' && *s <= '9') {
        val = val * 10ULL + (size_t)(*s - '0');
        s++;
    }
    if (*s == 'K' || *s == 'k') val <<= 10;
    else if (*s == 'M' || *s == 'm') val <<= 20;
    else if (*s == 'G' || *s == 'g') val <<= 30;
    return val;
}

static void fa_parse_cpulist(const char *s, cpu_set_t *out) {
    CPU_ZERO(out);
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == ',') s++;
        if (*s < '0' || *s > '9') break;
        int a = 0;
        while (*s >= '0' && *s <= '9') { a = a * 10 + (*s - '0'); s++; }
        int b = a;
        if (*s == '-') {
            s++;
            b = 0;
            while (*s >= '0' && *s <= '9') { b = b * 10 + (*s - '0'); s++; }
        }
        if (a < 0) a = 0;
        if (b >= CPU_SETSIZE) b = CPU_SETSIZE - 1;
        for (int c = a; c <= b; c++) CPU_SET(c, out);
    }
}

static void fa_topo_cache_info(int cpu, size_t *out_l2, size_t *out_l3,
                               cpu_set_t *out_l3_mask, const cpu_set_t *allowed) {
    char path[128], buf[128];
    *out_l2 = 512ULL << 10;
    *out_l3 = 16ULL << 20;
    *out_l3_mask = *allowed;

    int found_l3 = 0;
    for (int idx = 0; idx < 8; idx++) {
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cache/index%d/level", cpu, idx);
        if (fa_sysfs_read(path, buf, sizeof(buf)) <= 0) continue;
        int lvl = atoi(buf);
        if (lvl == 2) {
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cache/index%d/size", cpu, idx);
            if (fa_sysfs_read(path, buf, sizeof(buf)) > 0) {
                size_t sz = fa_parse_cache_size(buf);
                if (sz >= (64ULL << 10)) *out_l2 = sz;
            }
        } else if (lvl == 3) {
            found_l3 = 1;
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cache/index%d/size", cpu, idx);
            if (fa_sysfs_read(path, buf, sizeof(buf)) > 0) {
                size_t sz = fa_parse_cache_size(buf);
                if (sz >= (1ULL << 20)) *out_l3 = sz;
            }
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cache/index%d/shared_cpu_list", cpu, idx);
            if (fa_sysfs_read(path, buf, sizeof(buf)) > 0) {
                fa_parse_cpulist(buf, out_l3_mask);
            }
        }
    }
    if (!found_l3) {
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/core_siblings_list", cpu);
        if (fa_sysfs_read(path, buf, sizeof(buf)) > 0) {
            fa_parse_cpulist(buf, out_l3_mask);
        }
    }
}

static void fa_topo_siblings(int cpu, cpu_set_t *out) {
    char path[128], buf[128];
    CPU_ZERO(out);
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", cpu);
    if (fa_sysfs_read(path, buf, sizeof(buf)) > 0) {
        fa_parse_cpulist(buf, out);
    } else {
        CPU_SET(cpu, out);
    }
}

static int fa_topo_is_primary(int cpu) {
    cpu_set_t sibs;
    fa_topo_siblings(cpu, &sibs);
    for (int j = 0; j < cpu; j++) {
        if (CPU_ISSET(j, &sibs)) return 0;
    }
    return 1;
}

static int fa_topo_max_freq(int cpu) {
    char path[128], buf[64];
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", cpu);
    if (fa_sysfs_read(path, buf, sizeof(buf)) > 0) {
        return atoi(buf);
    }
    return 0;
}

static int fa_topo_pref_rank(int cpu) {
    char path[128], buf[64];
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/amd_pstate_prefcore_ranking", cpu);
    if (fa_sysfs_read(path, buf, sizeof(buf)) > 0) {
        int r = atoi(buf);
        if (r > 0) return r;
    }
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/acpi_cppc/highest_perf", cpu);
    if (fa_sysfs_read(path, buf, sizeof(buf)) > 0) {
        int r = atoi(buf);
        if (r > 0) return r;
    }
    return 0;
}

// Auto pick best tick core primary SMT, largest L3, highest CPPC/freq, avoid cpu0
static int fa_pin_select_main_cpu(const cpu_set_t *allowed) {
    int best = -1;
    int best_primary = -1;
    size_t best_l3 = 0;
    int best_pref = -1;
    int best_freq = -1;
    int best_non0 = -1;

    for (int c = 0; c < CPU_SETSIZE; c++) {
        if (!CPU_ISSET(c, allowed)) continue;
        int is_primary = fa_topo_is_primary(c);
        size_t l2 = 0, l3 = 0;
        cpu_set_t l3_mask;
        fa_topo_cache_info(c, &l2, &l3, &l3_mask, allowed);
        int pref = fa_topo_pref_rank(c);
        int freq = fa_topo_max_freq(c);
        int non0 = (c != 0) ? 1 : 0;

        int better = 0;
        if (best < 0) {
            better = 1;
        } else if (is_primary != best_primary) {
            better = (is_primary > best_primary);
        } else if (l3 != best_l3) {
            better = (l3 > best_l3);
        } else if (pref != best_pref) {
            better = (pref > best_pref);
        } else if (freq != best_freq) {
            better = (freq > best_freq);
        } else if (non0 != best_non0) {
            better = (non0 > best_non0);
        }
        if (better) {
            best = c;
            best_primary = is_primary;
            best_l3 = l3;
            best_pref = pref;
            best_freq = freq;
            best_non0 = non0;
        }
    }
    return best;
}

// Pick the highest numbered allowed CPU in shared_l3 outside excluded masks
static int fa_pin_pick_last_l3_cpu(const cpu_set_t *allowed,
                                   const cpu_set_t *shared_l3,
                                   const cpu_set_t *exclude_a,
                                   const cpu_set_t *exclude_b,
                                   cpu_set_t *out_sibs) {
    int best = -1;
    for (int c = CPU_SETSIZE - 1; c >= 0; c--) {
        if (!CPU_ISSET(c, allowed)) continue;
        if (!CPU_ISSET(c, shared_l3)) continue;
        if (exclude_a && CPU_ISSET(c, exclude_a)) continue;
        if (exclude_b && CPU_ISSET(c, exclude_b)) continue;
        best = c;
        break;
    }
    if (best >= 0 && out_sibs) {
        fa_topo_siblings(best, out_sibs);
    } else if (out_sibs) {
        CPU_ZERO(out_sibs);
    }
    return best;
}

static inline int fa_pin_is_enabled(void) {
    return __atomic_load_n(&pin_enabled, __ATOMIC_ACQUIRE);
}

static inline int fa_pin_main_cpu(void) {
    return __atomic_load_n(&pin_main_cpu, __ATOMIC_ACQUIRE);
}

static int fa_pin_get_allowed_mask(cpu_set_t *out) {
    if (fa_pin_is_enabled()) {
        *out = pin_proc_allowed;
        return 0;
    }
    return sched_getaffinity(0, sizeof(*out), out);
}

static void fa_pin_register_scout(int slot, pid_t tid, int cpu) {
    int saved_errno = errno;
    futex_lock(&pin_lock);
    if (cpu >= 0 && cpu < CPU_SETSIZE) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(cpu, &set);
        (void)sched_setaffinity(0, sizeof(set), &set);
    }
    if (slot >= 0 && slot < 2) {
        __atomic_store_n(&pin_scout_tids[slot], tid, __ATOMIC_RELEASE);
    }
    futex_unlock(&pin_lock);
    errno = saved_errno;
}

static inline void fa_pin_set_scout_tid(int slot, pid_t tid) {
    if (slot >= 0 && slot < 2) {
        __atomic_store_n(&pin_scout_tids[slot], tid, __ATOMIC_RELEASE);
    }
}

static fa_pthread_create_fn fa_pin_resolve_pthread_create(void) {
    fa_pthread_create_fn fn = __atomic_load_n(&pin_real_pthread_create, __ATOMIC_ACQUIRE);
    if (__builtin_expect(fn != NULL, 1)) return fn;
    fn = (fa_pthread_create_fn)(uintptr_t)dlsym(RTLD_NEXT, "pthread_create");
    if (fn) {
        __atomic_store_n(&pin_real_pthread_create, fn, __ATOMIC_RELEASE);
    }
    return fn;
}

static int fa_pin_real_pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                                      void *(*start_routine)(void *), void *arg) {
    fa_pthread_create_fn real_fn = fa_pin_resolve_pthread_create();
    if (!real_fn) return ENOSYS;
    return real_fn(thread, attr, start_routine, arg);
}

static void *fa_pin_thread_trampoline(void *p) {
    FaPinStart s = *(FaPinStart *)p;
    meta_free(p, sizeof(FaPinStart));
    if (__atomic_load_n(&pin_ready, __ATOMIC_ACQUIRE)) {
        int saved_errno = errno;
        if (sched_setaffinity(0, sizeof(pin_other_set), &pin_other_set) == 0) {
            __atomic_fetch_add(&pin_stat_spawned, 1ULL, __ATOMIC_RELAXED);
        }
        errno = saved_errno;
    }
    return s.fn(s.arg);
}

// Place newly created game threads on pin_other_set once pinning is active
int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*start_routine)(void *), void *arg) {
    fa_pthread_create_fn real_fn = fa_pin_resolve_pthread_create();
    if (!real_fn) return ENOSYS;
    if (__builtin_expect(!__atomic_load_n(&pin_enabled, __ATOMIC_ACQUIRE), 1)) {
        return real_fn(thread, attr, start_routine, arg);
    }
    FaPinStart *s = (FaPinStart *)meta_alloc(sizeof(FaPinStart), NULL);
    if (!s) return real_fn(thread, attr, start_routine, arg);
    s->fn = start_routine;
    s->arg = arg;
    int rc = real_fn(thread, attr, fa_pin_thread_trampoline, s);
    if (rc != 0) meta_free(s, sizeof(FaPinStart));
    return rc;
}

static int fa_pin_configure(const cpu_set_t *allowed, int mode, int req_main) {
    if (mode <= 0 || !allowed) return 0;
    int mcpu = -1;
    if (req_main >= 0) {
        if (req_main >= CPU_SETSIZE || !CPU_ISSET(req_main, allowed)) return 0;
        mcpu = req_main;
    } else {
        mcpu = fa_pin_select_main_cpu(allowed);
    }
    if (mcpu < 0 || mcpu >= CPU_SETSIZE || !CPU_ISSET(mcpu, allowed)) return 0;

    size_t l2 = 0, l3 = 0;
    cpu_set_t l3_mask, sibs, mset, oset;
    fa_topo_cache_info(mcpu, &l2, &l3, &l3_mask, allowed);
    fa_topo_siblings(mcpu, &sibs);

    CPU_ZERO(&mset);
    CPU_SET(mcpu, &mset);

    CPU_ZERO(&oset);
    if (mode >= 2) {
        CPU_AND(&oset, allowed, &l3_mask);
        CPU_CLR(mcpu, &oset);
        if (CPU_COUNT(&oset) == 0) {
            oset = *allowed;
            CPU_CLR(mcpu, &oset);
        }
    } else {
        oset = *allowed;
        CPU_CLR(mcpu, &oset);
    }
    int ocnt = CPU_COUNT(&oset);
    if (ocnt <= 0) return 0;

    pin_proc_allowed = *allowed;
    pin_main_l3_mask = l3_mask;
    pin_main_sibs    = sibs;
    pin_main_set     = mset;
    pin_other_set    = oset;
    pin_other_count  = ocnt;
    __atomic_store_n(&pin_main_cpu, mcpu, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_enabled, 1, __ATOMIC_RELEASE);
    return 1;
}

static void fa_pin_init(void) {
    (void)fa_pin_resolve_pthread_create();
    if (!cfg_target_proc || cfg_pin_threads <= 0) return;

    cpu_set_t allowed;
    CPU_ZERO(&allowed);
    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0) return;
    (void)fa_pin_configure(&allowed, cfg_pin_threads, cfg_main_cpu);
}

static pid_t fa_pin_parse_tid(const char *s, size_t max_len) {
    if (!s || max_len == 0 || s[0] < '1' || s[0] > '9') return 0;
    long v = 0;
    for (size_t i = 0; i < max_len && s[i] != '\0'; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        v = v * 10L + (long)(s[i] - '0');
        if (v > 0x7FFFFFFFL) return 0;
    }
    return (pid_t)v;
}

static void fa_pin_apply(pid_t tick_tid) {
    if (tick_tid <= 0 || !fa_pin_is_enabled()) return;

    int saved_errno = errno;
    futex_lock(&pin_lock);
    if (!fa_pin_is_enabled() ||
        __atomic_load_n(&pin_tick_tid, __ATOMIC_ACQUIRE) == tick_tid) {
        futex_unlock(&pin_lock);
        errno = saved_errno;
        return;
    }

    if (sched_setaffinity(tick_tid, sizeof(pin_main_set), &pin_main_set) != 0) {
        int aff_err = errno;
        if (aff_err == EINVAL || aff_err == EPERM) {
            __atomic_store_n(&pin_enabled, 0, __ATOMIC_RELEASE);
        }
        futex_unlock(&pin_lock);
        errno = saved_errno;
        return;
    }

    // Publish pin_ready before scanning tasks so new threads cannot escape
    __atomic_store_n(&pin_ready, 1, __ATOMIC_RELEASE);

    int dirfd = open("/proc/self/task", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirfd >= 0) {
        char buf[4096] __attribute__((aligned(8)));
        for (;;) {
            long nread = syscall(SYS_getdents64, dirfd, buf, sizeof(buf));
            if (nread <= 0) break;
            long bpos = 0;
            while (bpos + 19 <= nread) {
                uint16_t reclen = 0;
                memcpy(&reclen, buf + bpos + 16, sizeof(reclen));
                if (reclen < 20U || bpos + (long)reclen > nread) break;
                const char *dname = buf + bpos + 19;
                size_t name_cap = (size_t)reclen - 19U;
                pid_t t = fa_pin_parse_tid(dname, name_cap);
                pid_t s0 = __atomic_load_n(&pin_scout_tids[0], __ATOMIC_ACQUIRE);
                pid_t s2 = __atomic_load_n(&pin_scout_tids[1], __ATOMIC_ACQUIRE);
                if (t > 0 && t != tick_tid && t != s0 && t != s2) {
                    (void)sched_setaffinity(t, sizeof(pin_other_set), &pin_other_set);
                }
                bpos += (long)reclen;
            }
        }
        close(dirfd);
    }

    __atomic_store_n(&pin_tick_tid, tick_tid, __ATOMIC_RELEASE);
    __atomic_fetch_add(&pin_stat_applies, 1ULL, __ATOMIC_RELAXED);
    int mcpu = __atomic_load_n(&pin_main_cpu, __ATOMIC_RELAXED);
    int ocnt = pin_other_count;
    futex_unlock(&pin_lock);

    if (cfg_stats >= 1) {
        char msg[160];
        int n = snprintf(msg, sizeof(msg),
                         "[FA PIN] tick tid=%d on cpu %d, other threads on %d cpus\n",
                         (int)tick_tid, mcpu, ocnt);
        fa_write_stderr_sn(msg, sizeof(msg), n);
    }
    errno = saved_errno;
}

static inline pid_t fa_pin_self_tid(void) {
    pid_t t = tls_pin_tid;
    if (__builtin_expect(t == 0, 0)) {
        t = (pid_t)syscall(SYS_gettid);
        tls_pin_tid = t;
    }
    return t;
}

static inline void fa_pin_on_tick(void) {
    if (__builtin_expect(!__atomic_load_n(&pin_enabled, __ATOMIC_RELAXED), 1)) return;
    pid_t tid = fa_pin_self_tid();
    if (__builtin_expect(__atomic_load_n(&pin_tick_tid, __ATOMIC_RELAXED) != tid, 0)) {
        fa_pin_apply(tid);
    }
}

// One Scenario::updateStep trampoline serves both clients. Auto-PGSP can
// start and stop recording on successive map loads after installation.
static int pgsp_step_clock;
static void pgsp_advance_clock(void);
static void pgsp_record_eol_common(void *arr);

static uint64_t hook_pin_tick(void *this_ptr) {
    fa_pin_on_tick();
    if (pgsp_step_clock && __atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE)) {
        pgsp_advance_clock();
    }
    return ((fa_pin_tick_fn)orig_pin_tick_raw)(this_ptr);
}

static void hook_pin_eol_3arg(void *arr, int flag, void *iter) {
    fa_pin_on_tick();
    if (cfg_pgsp_auto > 0) pgsp_record_eol_common(arr);
    ((fa_pin_eol_3arg_fn)orig_pin_eol_raw)(arr, flag, iter);
}

static void hook_pin_eol_2arg(void *arr, void *iter) {
    fa_pin_on_tick();
    if (cfg_pgsp_auto > 0) pgsp_record_eol_common(arr);
    ((fa_pin_eol_2arg_fn)orig_pin_eol_raw)(arr, iter);
}

static void install_pin_hook(void) {
    int pin = fa_pin_is_enabled();
    int step = cfg_target_proc && (pgsp_rec_active || auto_pgsp_hook_active) &&
               !fa_tlm.is_v11 && env_flag("FA_PGSP_STEP", 0) == 1;
    if (!pin && !step) return;
    if (fa_tick.valid &&
        install_trampoline_auto(fa_tick.addr, fa_tick.func_len,
                                (void *)&hook_pin_tick, &orig_pin_tick_raw)) {
        pgsp_step_clock = step;
        if (pin) pin_hook_active = 1;
        return;
    }
    if (!pin) return;
    if (fa_eol.valid) {
        if (scout_detour_active || pgsp_eol_hook_active) {
            pin_hook_active = 2;
            return;
        }
        void *hook = fa_eol.has_flag ? (void *)&hook_pin_eol_3arg
                                     : (void *)&hook_pin_eol_2arg;
        if (install_trampoline_auto(fa_eol.addr, fa_eol.func_len,
                                    hook, &orig_pin_eol_raw)) {
            pin_hook_active = 2;
            return;
        }
    }
#ifndef FA_TESTING
    // No tick symbol hooked so disable pthread_create wrapping overhead
    __atomic_store_n(&pin_enabled, 0, __ATOMIC_RELEASE);
#endif
}

static void fa_pin_atfork_prepare(void) {
    futex_lock(&pin_lock);
}

static void fa_pin_atfork_parent(void) {
    futex_unlock(&pin_lock);
}

static void fa_pin_atfork_child(void) {
    __atomic_store_n(&pin_lock, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_tick_tid, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_scout_tids[0], 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_scout_tids[1], 0, __ATOMIC_RELEASE);
    tls_pin_tid = 0;
    if (fa_pin_is_enabled() && pin_other_count > 0) {
        int saved_errno = errno;
        (void)sched_setaffinity(0, sizeof(pin_other_set), &pin_other_set);
        errno = saved_errno;
    }
}

static void fa_pin_format_stats(char *buf, size_t cap) {
    if (cfg_pin_threads <= 0) {
        if (cap > 0) buf[0] = '\0';
        return;
    }
    const char *hname = (pin_hook_active == 1) ? "tick"
                      : (pin_hook_active == 2) ? "eol" : "none";
    (void)snprintf(buf, cap,
                   "[FA PIN] mode=%d on=%d hook=%s main_cpu=%d other_cpus=%d tick_tid=%d applies=%llu spawned=%llu\n",
                   cfg_pin_threads,
                   fa_pin_is_enabled(),
                   hname,
                   __atomic_load_n(&pin_main_cpu, __ATOMIC_RELAXED),
                   pin_other_count,
                   (int)__atomic_load_n(&pin_tick_tid, __ATOMIC_RELAXED),
                   __atomic_load_n(&pin_stat_applies, __ATOMIC_RELAXED),
                   __atomic_load_n(&pin_stat_spawned, __ATOMIC_RELAXED));
}
