// Introspection test hooks for src/fa_thread_pin.c (tick and scout thread pinning)

typedef struct {
    int        enabled;
    int        ready;
    int        hook_active;
    int        main_cpu;
    int        other_count;
    pid_t      tick_tid;
    pid_t      scout_tids[2];
    cpu_set_t  proc_allowed;
    cpu_set_t  main_set;
    cpu_set_t  other_set;
    cpu_set_t  main_l3_mask;
    cpu_set_t  main_sibs;
    int        cfg_pin_threads_val;
    int        cfg_main_cpu_val;
} FaTestPinSaved;

static void fa_test_pin_save(FaTestPinSaved *s) {
    s->enabled             = __atomic_load_n(&pin_enabled, __ATOMIC_ACQUIRE);
    s->ready               = __atomic_load_n(&pin_ready, __ATOMIC_ACQUIRE);
    s->hook_active         = pin_hook_active;
    s->main_cpu            = __atomic_load_n(&pin_main_cpu, __ATOMIC_ACQUIRE);
    s->other_count         = pin_other_count;
    s->tick_tid            = __atomic_load_n(&pin_tick_tid, __ATOMIC_ACQUIRE);
    s->scout_tids[0]       = __atomic_load_n(&pin_scout_tids[0], __ATOMIC_ACQUIRE);
    s->scout_tids[1]       = __atomic_load_n(&pin_scout_tids[1], __ATOMIC_ACQUIRE);
    s->proc_allowed        = pin_proc_allowed;
    s->main_set            = pin_main_set;
    s->other_set           = pin_other_set;
    s->main_l3_mask        = pin_main_l3_mask;
    s->main_sibs           = pin_main_sibs;
    s->cfg_pin_threads_val = cfg_pin_threads;
    s->cfg_main_cpu_val    = cfg_main_cpu;
}

static void fa_test_pin_restore(const FaTestPinSaved *s) {
    __atomic_store_n(&pin_enabled, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_ready, 0, __ATOMIC_RELEASE);
    pin_hook_active  = s->hook_active;
    pin_other_count  = s->other_count;
    pin_proc_allowed = s->proc_allowed;
    pin_main_set     = s->main_set;
    pin_other_set    = s->other_set;
    pin_main_l3_mask = s->main_l3_mask;
    pin_main_sibs    = s->main_sibs;
    cfg_pin_threads  = s->cfg_pin_threads_val;
    cfg_main_cpu     = s->cfg_main_cpu_val;
    __atomic_store_n(&pin_main_cpu, s->main_cpu, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_tick_tid, s->tick_tid, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_scout_tids[0], s->scout_tids[0], __ATOMIC_RELEASE);
    __atomic_store_n(&pin_scout_tids[1], s->scout_tids[1], __ATOMIC_RELEASE);
    __atomic_store_n(&pin_ready, s->ready, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_enabled, s->enabled, __ATOMIC_RELEASE);
}

int fa_test_pin_topology(void) {
    int err = 0;

    // 1. fa_pin_parse_tid validation
    if (fa_pin_parse_tid("12345", 6) != 12345) err |= 1;
    if (fa_pin_parse_tid(".", 2) != 0) err |= 2;
    if (fa_pin_parse_tid("..", 3) != 0) err |= 4;
    if (fa_pin_parse_tid("0", 2) != 0) err |= 8;
    if (fa_pin_parse_tid("12a", 4) != 0) err |= 16;
    if (fa_pin_parse_tid("", 1) != 0) err |= 32;
    if (fa_pin_parse_tid("999999999999", 13) != 0) err |= 64;

    cpu_set_t orig;
    CPU_ZERO(&orig);
    if (sched_getaffinity(0, sizeof(orig), &orig) != 0) return -1;

    FaTestPinSaved saved;
    fa_test_pin_save(&saved);

    // 2. Single CPU allowed mask must refuse pinning cleanly
    int first_cpu = -1;
    for (int c = 0; c < CPU_SETSIZE; c++) {
        if (CPU_ISSET(c, &orig)) { first_cpu = c; break; }
    }
    if (first_cpu < 0) {
        fa_test_pin_restore(&saved);
        return -2;
    }
    cpu_set_t single;
    CPU_ZERO(&single);
    CPU_SET(first_cpu, &single);
    __atomic_store_n(&pin_enabled, 0, __ATOMIC_RELEASE);
    if (fa_pin_configure(&single, 1, -1) != 0) err |= 128;
    if (fa_pin_is_enabled() != 0) err |= 256;

    // 3. Explicit req_main outside allowed or out of range must fail
    if (fa_pin_configure(&orig, 1, CPU_SETSIZE + 5) != 0) err |= 512;
    int absent = -1;
    for (int c = 0; c < CPU_SETSIZE; c++) {
        if (!CPU_ISSET(c, &orig)) { absent = c; break; }
    }
    if (absent >= 0 && fa_pin_configure(&orig, 1, absent) != 0) err |= 1024;

    // 4. Multi CPU allowed mask in mode 1 and mode 2
    if (CPU_COUNT(&orig) >= 2) {
        __atomic_store_n(&pin_enabled, 0, __ATOMIC_RELEASE);
        if (fa_pin_configure(&orig, 1, -1) != 1) {
            err |= 2048;
        } else {
            int mc = fa_pin_main_cpu();
            if (mc < 0 || !CPU_ISSET(mc, &orig)) err |= 4096;
            if (CPU_ISSET(mc, &pin_other_set)) err |= 8192;
            if (pin_other_count != CPU_COUNT(&orig) - 1) err |= 16384;
            if (CPU_COUNT(&pin_main_set) != 1 || !CPU_ISSET(mc, &pin_main_set)) err |= 32768;

            // Last L3 CPU picker must exclude main_sibs and pick highest L3 peer
            cpu_set_t s0_sibs;
            int s0 = fa_pin_pick_last_l3_cpu(&orig, &pin_main_l3_mask, &pin_main_sibs, NULL, &s0_sibs);
            int expect_s0 = -1;
            for (int c = CPU_SETSIZE - 1; c >= 0; c--) {
                if (CPU_ISSET(c, &orig) && CPU_ISSET(c, &pin_main_l3_mask) && !CPU_ISSET(c, &pin_main_sibs)) {
                    expect_s0 = c;
                    break;
                }
            }
            if (s0 != expect_s0) err |= 65536;

            // Restricted to main_sibs only must fail selection
            if (fa_pin_pick_last_l3_cpu(&pin_main_sibs, &pin_main_l3_mask, &pin_main_sibs, NULL, NULL) != -1) {
                err |= 131072;
            }
        }

        // Mode 2 confines other_set to allowed & main_l3_mask when non empty
        __atomic_store_n(&pin_enabled, 0, __ATOMIC_RELEASE);
        if (fa_pin_configure(&orig, 2, -1) != 1) {
            err |= 262144;
        } else {
            int mc = fa_pin_main_cpu();
            cpu_set_t l3_other;
            CPU_AND(&l3_other, &orig, &pin_main_l3_mask);
            CPU_CLR(mc, &l3_other);
            if (CPU_COUNT(&l3_other) > 0 && !CPU_EQUAL(&pin_other_set, &l3_other)) {
                err |= 524288;
            }
        }
    }

    fa_test_pin_restore(&saved);
    return err;
}

typedef struct {
    int       ready;
    int       stop;
    int       recheck;
    int       rechecked;
    pid_t     tid;
    cpu_set_t initial_mask;
    cpu_set_t after_mask;
} FaPinWorkerArg;

static void *fa_test_pin_worker_fn(void *arg) {
    FaPinWorkerArg *w = (FaPinWorkerArg *)arg;
    w->tid = (pid_t)syscall(SYS_gettid);
    CPU_ZERO(&w->initial_mask);
    (void)sched_getaffinity(0, sizeof(w->initial_mask), &w->initial_mask);
    __atomic_store_n(&w->ready, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&w->stop, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&w->recheck, __ATOMIC_ACQUIRE)) {
            CPU_ZERO(&w->after_mask);
            (void)sched_getaffinity(0, sizeof(w->after_mask), &w->after_mask);
            __atomic_store_n(&w->rechecked, 1, __ATOMIC_RELEASE);
            __atomic_store_n(&w->recheck, 0, __ATOMIC_RELEASE);
        }
        usleep(1000);
    }
    return NULL;
}

int fa_test_pin_with_scout(void) {
    cpu_set_t orig;
    CPU_ZERO(&orig);
    if (sched_getaffinity(0, sizeof(orig), &orig) != 0) return -1;
    if (CPU_COUNT(&orig) < 2) return 1;

    FaTestPinSaved saved;
    fa_test_pin_save(&saved);
    int saved_scout = cfg_scout;
    int saved_thr = cfg_scout_threads;
    int saved_scpu = cfg_scout_cpu;
    int saved_scpu2 = cfg_scout_cpu2;

    int err = 0;
    scout_shutdown();
    __atomic_store_n(&scout_shutting_down, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_start_failed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_enabled, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_tick_tid, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_scout_tids[0], 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_scout_tids[1], 0, __ATOMIC_RELEASE);

    cfg_pin_threads = 1;
    cfg_main_cpu = -1;
    cfg_scout = 1;
    cfg_scout_threads = 2;
    cfg_scout_cpu = -1;
    cfg_scout_cpu2 = -1;

    if (!fa_pin_configure(&orig, 1, -1)) {
        err = 1;
        goto cleanup;
    }

    int mcpu = fa_pin_main_cpu();
    cpu_set_t s0_sibs;
    int expect_s0 = fa_pin_pick_last_l3_cpu(&orig, &pin_main_l3_mask, &pin_main_sibs, NULL, &s0_sibs);
    int expect_s2 = (expect_s0 >= 0)
                        ? fa_pin_pick_last_l3_cpu(&orig, &pin_main_l3_mask, &pin_main_sibs, &s0_sibs, NULL)
                        : -1;

    // 1. Spawn a pre existing worker before fa_pin_apply
    FaPinWorkerArg pre_w;
    memset(&pre_w, 0, sizeof(pre_w));
    pthread_t pre_t;
    if (pthread_create(&pre_t, NULL, fa_test_pin_worker_fn, &pre_w) != 0) {
        err = 2;
        goto cleanup;
    }
    while (!__atomic_load_n(&pre_w.ready, __ATOMIC_ACQUIRE)) usleep(1000);

    // 2. Pin self as tick thread first so calling thread has 1 CPU mask
    pid_t self_tid = (pid_t)syscall(SYS_gettid);
    fa_pin_apply(self_tid);

    cpu_set_t cur_mask;
    CPU_ZERO(&cur_mask);
    (void)sched_getaffinity(0, sizeof(cur_mask), &cur_mask);
    if (!CPU_EQUAL(&cur_mask, &pin_main_set)) err |= 4;

    __atomic_store_n(&pre_w.recheck, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&pre_w.rechecked, __ATOMIC_ACQUIRE)) usleep(1000);
    if (!CPU_EQUAL(&pre_w.after_mask, &pin_other_set)) err |= 8;

    // 3. Spawn a post worker from the pinned tick thread must receive other_set
    FaPinWorkerArg post_w;
    memset(&post_w, 0, sizeof(post_w));
    pthread_t post_t;
    if (pthread_create(&post_t, NULL, fa_test_pin_worker_fn, &post_w) != 0) {
        err |= 16;
    } else {
        while (!__atomic_load_n(&post_w.ready, __ATOMIC_ACQUIRE)) usleep(1000);
        if (!CPU_EQUAL(&post_w.initial_mask, &pin_other_set)) err |= 32;
    }

    // 4. Start scout after tick thread is pinned to 1 CPU must still pick last L3 CPU
    scout_ensure_started();
    if (expect_s0 >= 0) {
        if (!__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) err |= 64;
        if (__atomic_load_n(&scout_pinned_cpu, __ATOMIC_ACQUIRE) != expect_s0) err |= 128;

        for (int tries = 0; tries < 200; tries++) {
            if (__atomic_load_n(&pin_scout_tids[0], __ATOMIC_ACQUIRE) > 0) break;
            usleep(1000);
        }
        pid_t s0_tid = __atomic_load_n(&pin_scout_tids[0], __ATOMIC_ACQUIRE);
        if (s0_tid <= 0) {
            err |= 256;
        } else {
            // Wait until scout_apply_affinity has taken effect
            cpu_set_t s0_exp, s0_got;
            CPU_ZERO(&s0_exp);
            CPU_SET(expect_s0, &s0_exp);
            int matched = 0;
            for (int tries = 0; tries < 200; tries++) {
                CPU_ZERO(&s0_got);
                if (sched_getaffinity(s0_tid, sizeof(s0_got), &s0_got) == 0 &&
                    CPU_EQUAL(&s0_got, &s0_exp)) {
                    matched = 1;
                    break;
                }
                usleep(1000);
            }
            if (!matched) err |= 512;
        }

        if (expect_s2 >= 0) {
            if (!__atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE)) err |= 1024;
            if (__atomic_load_n(&scout2_pinned_cpu, __ATOMIC_ACQUIRE) != expect_s2) err |= 2048;
            for (int tries = 0; tries < 200; tries++) {
                if (__atomic_load_n(&pin_scout_tids[1], __ATOMIC_ACQUIRE) > 0) break;
                usleep(1000);
            }
            pid_t s2_tid = __atomic_load_n(&pin_scout_tids[1], __ATOMIC_ACQUIRE);
            if (s2_tid <= 0) {
                err |= 4096;
            } else {
                cpu_set_t s2_exp, s2_got;
                CPU_ZERO(&s2_exp);
                CPU_SET(expect_s2, &s2_exp);
                int matched = 0;
                for (int tries = 0; tries < 200; tries++) {
                    CPU_ZERO(&s2_got);
                    if (sched_getaffinity(s2_tid, sizeof(s2_got), &s2_got) == 0 &&
                        CPU_EQUAL(&s2_got, &s2_exp)) {
                        matched = 1;
                        break;
                    }
                    usleep(1000);
                }
                if (!matched) err |= 8192;
            }
        }
    }

    // 5. Simulate tick thread change to pre_w must move self to other_set and keep scouts intact
    fa_pin_apply(pre_w.tid);

    CPU_ZERO(&cur_mask);
    (void)sched_getaffinity(0, sizeof(cur_mask), &cur_mask);
    if (!CPU_EQUAL(&cur_mask, &pin_other_set)) err |= 16384;

    __atomic_store_n(&pre_w.rechecked, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pre_w.recheck, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&pre_w.rechecked, __ATOMIC_ACQUIRE)) usleep(1000);
    if (!CPU_EQUAL(&pre_w.after_mask, &pin_main_set)) err |= 32768;

    if (expect_s0 >= 0) {
        pid_t s0_tid = __atomic_load_n(&pin_scout_tids[0], __ATOMIC_ACQUIRE);
        cpu_set_t s0_exp, s0_got;
        CPU_ZERO(&s0_exp);
        CPU_SET(expect_s0, &s0_exp);
        CPU_ZERO(&s0_got);
        if (s0_tid <= 0 || sched_getaffinity(s0_tid, sizeof(s0_got), &s0_got) != 0 ||
            !CPU_EQUAL(&s0_got, &s0_exp)) {
            err |= 65536;
        }
    }
    if (expect_s2 >= 0) {
        pid_t s2_tid = __atomic_load_n(&pin_scout_tids[1], __ATOMIC_ACQUIRE);
        cpu_set_t s2_exp, s2_got;
        CPU_ZERO(&s2_exp);
        CPU_SET(expect_s2, &s2_exp);
        CPU_ZERO(&s2_got);
        if (s2_tid <= 0 || sched_getaffinity(s2_tid, sizeof(s2_got), &s2_got) != 0 ||
            !CPU_EQUAL(&s2_got, &s2_exp)) {
            err |= 131072;
        }
    }

    (void)mcpu;
    __atomic_store_n(&pre_w.stop, 1, __ATOMIC_RELEASE);
    pthread_join(pre_t, NULL);
    if ((err & 16) == 0) {
        __atomic_store_n(&post_w.stop, 1, __ATOMIC_RELEASE);
        pthread_join(post_t, NULL);
    }

cleanup:
    scout_shutdown();
    __atomic_store_n(&scout_shutting_down, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_start_failed, 0, __ATOMIC_RELEASE);
    cfg_scout = saved_scout;
    cfg_scout_threads = saved_thr;
    cfg_scout_cpu = saved_scpu;
    cfg_scout_cpu2 = saved_scpu2;
    fa_test_pin_restore(&saved);
    (void)sched_setaffinity(0, sizeof(orig), &orig);
    return err;
}

static FaTestPinSaved fork_pin_saved;
static cpu_set_t      fork_orig_mask;
static int            fork_pin_active;

int fa_test_pin_start_for_fork(void) {
    CPU_ZERO(&fork_orig_mask);
    if (sched_getaffinity(0, sizeof(fork_orig_mask), &fork_orig_mask) != 0) return -1;
    if (CPU_COUNT(&fork_orig_mask) < 2) return 1;
    fa_test_pin_save(&fork_pin_saved);
    __atomic_store_n(&pin_enabled, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_tick_tid, 0, __ATOMIC_RELEASE);
    if (!fa_pin_configure(&fork_orig_mask, 1, -1)) {
        fa_test_pin_restore(&fork_pin_saved);
        return -2;
    }
    fa_pin_apply((pid_t)syscall(SYS_gettid));
    fork_pin_active = 1;
    return 0;
}

static void *fa_test_child_worker_fn(void *arg) {
    cpu_set_t *out = (cpu_set_t *)arg;
    CPU_ZERO(out);
    (void)sched_getaffinity(0, sizeof(*out), out);
    return NULL;
}

int fa_test_pin_check_after_fork(void) {
    if (__atomic_load_n(&pin_lock, __ATOMIC_ACQUIRE) != 0) return 1;
    if (__atomic_load_n(&pin_ready, __ATOMIC_ACQUIRE) != 0) return 2;
    if (__atomic_load_n(&pin_tick_tid, __ATOMIC_ACQUIRE) != 0) return 3;
    if (__atomic_load_n(&pin_scout_tids[0], __ATOMIC_ACQUIRE) != 0) return 4;
    if (__atomic_load_n(&pin_scout_tids[1], __ATOMIC_ACQUIRE) != 0) return 5;
    if (tls_pin_tid != 0) return 6;
    // Child forked from pinned tick thread must already be moved to other_set
    cpu_set_t cmask;
    CPU_ZERO(&cmask);
    if (sched_getaffinity(0, sizeof(cmask), &cmask) != 0) return 7;
    if (!CPU_EQUAL(&cmask, &pin_other_set)) return 8;
    if (CPU_ISSET(fa_pin_main_cpu(), &cmask)) return 9;
    // Worker spawned by child must also stay off parent tick core
    cpu_set_t wmask;
    pthread_t wt;
    if (pthread_create(&wt, NULL, fa_test_child_worker_fn, &wmask) != 0) return 10;
    pthread_join(wt, NULL);
    if (!CPU_EQUAL(&wmask, &pin_other_set)) return 11;
    // Re pin inside child still works if child enters tick loop
    fa_pin_on_tick();
    pid_t child_tid = (pid_t)syscall(SYS_gettid);
    if (__atomic_load_n(&pin_tick_tid, __ATOMIC_ACQUIRE) != child_tid) return 12;
    return fa_test_check_heap_after_fork();
}

int fa_test_pin_stop_after_fork(void) {
    if (!fork_pin_active) return 0;
    fork_pin_active = 0;
    fa_test_pin_restore(&fork_pin_saved);
    (void)sched_setaffinity(0, sizeof(fork_orig_mask), &fork_orig_mask);
    return fa_test_check_heap();
}

typedef struct {
    int   stop;
    pid_t tid_a;
    pid_t tid_b;
} FaPinRaceArg;

static void *fa_test_pin_hammer_fn(void *arg) {
    FaPinRaceArg *r = (FaPinRaceArg *)arg;
    int flip = 0;
    while (!__atomic_load_n(&r->stop, __ATOMIC_ACQUIRE)) {
        fa_pin_apply(flip ? r->tid_b : r->tid_a);
        flip ^= 1;
        usleep(50);
    }
    return NULL;
}

static void *fa_test_errno_worker_fn(void *arg) {
    *(int *)arg = errno;
    return NULL;
}

int fa_test_pin_hardening(void) {
    cpu_set_t orig;
    CPU_ZERO(&orig);
    if (sched_getaffinity(0, sizeof(orig), &orig) != 0) return -1;
    if (CPU_COUNT(&orig) < 2) return 1;

    FaTestPinSaved saved;
    fa_test_pin_save(&saved);
    int saved_scout = cfg_scout;
    int saved_thr = cfg_scout_threads;
    int saved_scpu = cfg_scout_cpu;
    int saved_scpu2 = cfg_scout_cpu2;
    FaTickInfo saved_tick = fa_tick;
    FaEolInfo saved_eol = fa_eol;
    int saved_sdet = scout_detour_active;
    int saved_prec = pgsp_rec_active;
    int saved_peol = pgsp_eol_hook_active;

    int err = 0;

    // 1. PGSP hook fallback must require pgsp_eol_hook_active not pgsp_rec_active
    __atomic_store_n(&pin_enabled, 1, __ATOMIC_RELEASE);
    fa_tick.valid = 0;
    fa_eol.valid = 1;
    fa_eol.addr = 0;
    fa_eol.func_len = 0;
    scout_detour_active = 0;
    pgsp_rec_active = 1;
    pgsp_eol_hook_active = 0;
    pin_hook_active = 0;
    install_pin_hook();
    if (pin_hook_active != 0) err |= 1;

    pgsp_eol_hook_active = 1;
    install_pin_hook();
    if (pin_hook_active != 2) err |= 2;

    fa_tick = saved_tick;
    fa_eol = saved_eol;
    scout_detour_active = saved_sdet;
    pgsp_rec_active = saved_prec;
    pgsp_eol_hook_active = saved_peol;

    // 2. Failed sched_setaffinity in fa_pin_apply must not set pin_ready or tick_tid
    __atomic_store_n(&pin_enabled, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_tick_tid, 0, __ATOMIC_RELEASE);
    CPU_ZERO(&pin_main_set);
    errno = 0;
    fa_pin_apply((pid_t)syscall(SYS_gettid));
    if (__atomic_load_n(&pin_ready, __ATOMIC_ACQUIRE) != 0) err |= 4;
    if (__atomic_load_n(&pin_tick_tid, __ATOMIC_ACQUIRE) != 0) err |= 8;
    if (fa_pin_is_enabled() != 0) err |= 16;
    if (errno != 0) err |= 32;

    // 3. Failed sched_setaffinity in fa_pin_thread_trampoline must preserve errno
    __atomic_store_n(&pin_enabled, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_ready, 1, __ATOMIC_RELEASE);
    CPU_ZERO(&pin_other_set);
    int child_errno = -1;
    pthread_t et;
    if (pthread_create(&et, NULL, fa_test_errno_worker_fn, &child_errno) == 0) {
        pthread_join(et, NULL);
        if (child_errno != 0) err |= 64;
    } else {
        err |= 128;
    }

    // 4. Concurrent fa_pin_apply and scout startup must never clobber scout affinity
    scout_shutdown();
    __atomic_store_n(&scout_shutting_down, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_start_failed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_enabled, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_tick_tid, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_scout_tids[0], 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pin_scout_tids[1], 0, __ATOMIC_RELEASE);
    cfg_pin_threads = 1;
    cfg_main_cpu = -1;
    cfg_scout = 1;
    cfg_scout_threads = 2;
    cfg_scout_cpu = -1;
    cfg_scout_cpu2 = -1;

    if (fa_pin_configure(&orig, 1, -1)) {
        cpu_set_t s0_sibs;
        int expect_s0 = fa_pin_pick_last_l3_cpu(&orig, &pin_main_l3_mask, &pin_main_sibs, NULL, &s0_sibs);
        if (expect_s0 >= 0) {
            FaPinWorkerArg peer;
            memset(&peer, 0, sizeof(peer));
            pthread_t pt;
            if (pthread_create(&pt, NULL, fa_test_pin_worker_fn, &peer) == 0) {
                while (!__atomic_load_n(&peer.ready, __ATOMIC_ACQUIRE)) usleep(1000);
                FaPinRaceArg race = { 0, (pid_t)syscall(SYS_gettid), peer.tid };
                pthread_t ht;
                if (fa_pin_real_pthread_create(&ht, NULL, fa_test_pin_hammer_fn, &race) == 0) {
                    cpu_set_t s0_exp;
                    CPU_ZERO(&s0_exp);
                    CPU_SET(expect_s0, &s0_exp);
                    for (int iter = 0; iter < 15 && (err & (256 | 512 | 1024)) == 0; iter++) {
                        __atomic_store_n(&scout_shutting_down, 0, __ATOMIC_RELEASE);
                        __atomic_store_n(&scout_start_failed, 0, __ATOMIC_RELEASE);
                        scout_ensure_started();
                        for (int t = 0; t < 2000; t++) {
                            if (__atomic_load_n(&pin_scout_tids[0], __ATOMIC_ACQUIRE) > 0) break;
                            usleep(1000);
                        }
                        usleep(1500);
                        pid_t s0_tid = __atomic_load_n(&pin_scout_tids[0], __ATOMIC_ACQUIRE);
                        cpu_set_t got;
                        CPU_ZERO(&got);
                        if (s0_tid <= 0) {
                            err |= 256;
                        } else if (sched_getaffinity(s0_tid, sizeof(got), &got) != 0) {
                            err |= 512;
                        } else if (!CPU_EQUAL(&got, &s0_exp)) {
                            err |= 1024;
                        }
                        scout_shutdown();
                    }
                    __atomic_store_n(&race.stop, 1, __ATOMIC_RELEASE);
                    pthread_join(ht, NULL);
                }
                __atomic_store_n(&peer.stop, 1, __ATOMIC_RELEASE);
                pthread_join(pt, NULL);
            }
        }
    }

    scout_shutdown();
    __atomic_store_n(&scout_shutting_down, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_start_failed, 0, __ATOMIC_RELEASE);
    cfg_scout = saved_scout;
    cfg_scout_threads = saved_thr;
    cfg_scout_cpu = saved_scpu;
    cfg_scout_cpu2 = saved_scpu2;
    fa_test_pin_restore(&saved);
    (void)sched_setaffinity(0, sizeof(orig), &orig);
    return err;
}
