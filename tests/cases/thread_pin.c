// Tests for FA_PIN_THREADS tick thread and prefetcher CPU pinning
#include "common.h"

#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>

// Real .symtab symbol matching Factorio Scenario updateStep with safe prologue
extern void fake_scenario_update_step(void *this_ptr) __asm__("_ZN8Scenario10updateStepEv");
__asm__(
    ".text\n"
    ".globl _ZN8Scenario10updateStepEv\n"
    ".type _ZN8Scenario10updateStepEv, @function\n"
    "_ZN8Scenario10updateStepEv:\n"
    "    push %rbp\n"
    "    mov %rsp, %rbp\n"
    "    push %rbx\n"
    "    push %r12\n"
    "    push %r13\n"
    "    push %r14\n"
    "    push %r15\n"
    "    sub $16, %rsp\n"
    "    test %rdi, %rdi\n"
    "    jz 1f\n"
    "    addq $1, (%rdi)\n"
    "1:\n"
    "    add $16, %rsp\n"
    "    pop %r15\n"
    "    pop %r14\n"
    "    pop %r13\n"
    "    pop %r12\n"
    "    pop %rbx\n"
    "    pop %rbp\n"
    "    ret\n"
    ".size _ZN8Scenario10updateStepEv, . - _ZN8Scenario10updateStepEv\n"
);

typedef struct {
    int       ready;
    int       stop;
    int       do_tick;
    int       tick_done;
    int       recheck;
    int       rechecked;
    uint64_t *counter;
    cpu_set_t mask;
    cpu_set_t after_mask;
} E2eThreadArg;

static void *e2e_worker_fn(void *p) {
    E2eThreadArg *a = (E2eThreadArg *)p;
    CPU_ZERO(&a->mask);
    (void)sched_getaffinity(0, sizeof(a->mask), &a->mask);
    __atomic_store_n(&a->ready, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&a->stop, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&a->do_tick, __ATOMIC_ACQUIRE)) {
            fake_scenario_update_step(a->counter);
            CPU_ZERO(&a->after_mask);
            (void)sched_getaffinity(0, sizeof(a->after_mask), &a->after_mask);
            __atomic_store_n(&a->tick_done, 1, __ATOMIC_RELEASE);
            __atomic_store_n(&a->do_tick, 0, __ATOMIC_RELEASE);
        }
        if (__atomic_load_n(&a->recheck, __ATOMIC_ACQUIRE)) {
            CPU_ZERO(&a->after_mask);
            (void)sched_getaffinity(0, sizeof(a->after_mask), &a->after_mask);
            __atomic_store_n(&a->rechecked, 1, __ATOMIC_RELEASE);
            __atomic_store_n(&a->recheck, 0, __ATOMIC_RELEASE);
        }
        usleep(1000);
    }
    return NULL;
}

static int run_e2e_child_mode(int want_pin_active, int want_main_cpu) {
    cpu_set_t orig;
    CPU_ZERO(&orig);
    if (sched_getaffinity(0, sizeof(orig), &orig) != 0) return 10;
    if (CPU_COUNT(&orig) < 2) return 0;

    uint64_t ticks = 0;

    E2eThreadArg pre;
    memset(&pre, 0, sizeof(pre));
    pre.counter = &ticks;
    pthread_t pre_t;
    if (pthread_create(&pre_t, NULL, e2e_worker_fn, &pre) != 0) return 11;
    while (!__atomic_load_n(&pre.ready, __ATOMIC_ACQUIRE)) usleep(1000);

    // First tick on main thread triggers trampoline hook
    fake_scenario_update_step(&ticks);
    if (ticks != 1) return 12;

    cpu_set_t main_mask;
    CPU_ZERO(&main_mask);
    (void)sched_getaffinity(0, sizeof(main_mask), &main_mask);

    if (!want_pin_active) {
        if (!CPU_EQUAL(&main_mask, &orig)) return 13;
        __atomic_store_n(&pre.stop, 1, __ATOMIC_RELEASE);
        pthread_join(pre_t, NULL);
        return 0;
    }

    if (CPU_COUNT(&main_mask) != 1) return 14;
    int pinned_cpu = -1;
    for (int c = 0; c < CPU_SETSIZE; c++) {
        if (CPU_ISSET(c, &main_mask)) { pinned_cpu = c; break; }
    }
    if (pinned_cpu < 0) return 15;
    if (want_main_cpu >= 0 && pinned_cpu != want_main_cpu) return 16;

    // Pre existing worker must have been moved off pinned_cpu
    __atomic_store_n(&pre.recheck, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&pre.rechecked, __ATOMIC_ACQUIRE)) usleep(1000);
    if (CPU_ISSET(pinned_cpu, &pre.after_mask)) return 17;
    if (CPU_COUNT(&pre.after_mask) < 1) return 18;

    // Newly spawned thread from pinned tick thread must also be off pinned_cpu
    E2eThreadArg post;
    memset(&post, 0, sizeof(post));
    post.counter = &ticks;
    pthread_t post_t;
    if (pthread_create(&post_t, NULL, e2e_worker_fn, &post) != 0) return 19;
    while (!__atomic_load_n(&post.ready, __ATOMIC_ACQUIRE)) usleep(1000);
    if (CPU_ISSET(pinned_cpu, &post.mask)) return 20;
    if (CPU_COUNT(&post.mask) < 1) return 21;

    // Migrate tick thread to pre worker like Main Menu to GameUpdate transition
    __atomic_store_n(&pre.do_tick, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&pre.tick_done, __ATOMIC_ACQUIRE)) usleep(1000);
    if (ticks != 2) return 22;

    if (CPU_COUNT(&pre.after_mask) != 1 || !CPU_ISSET(pinned_cpu, &pre.after_mask)) return 23;
    CPU_ZERO(&main_mask);
    (void)sched_getaffinity(0, sizeof(main_mask), &main_mask);
    if (CPU_ISSET(pinned_cpu, &main_mask)) return 24;

    __atomic_store_n(&pre.stop, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&post.stop, 1, __ATOMIC_RELEASE);
    pthread_join(pre_t, NULL);
    pthread_join(post_t, NULL);
    return 0;
}

static int run_self_subprocess(const char *self_path, const char *mode_arg,
                               const char *fa_pin_threads, const char *fa_main_cpu,
                               const char *fa_stats, char *errbuf, size_t errcap) {
    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], 2);
        close(pfd[1]);
        setenv("FA_FORCE_INIT", "1", 1);
        if (fa_pin_threads) setenv("FA_PIN_THREADS", fa_pin_threads, 1); else unsetenv("FA_PIN_THREADS");
        if (fa_main_cpu) setenv("FA_MAIN_CPU", fa_main_cpu, 1); else unsetenv("FA_MAIN_CPU");
        if (fa_stats) setenv("FA_STATS", fa_stats, 1); else unsetenv("FA_STATS");
        char *argv_child[] = { (char *)self_path, (char *)mode_arg, NULL };
        execv(self_path, argv_child);
        _exit(127);
    }
    close(pfd[1]);
    size_t pos = 0;
    while (pos + 1 < errcap) {
        ssize_t n = read(pfd[0], errbuf + pos, errcap - 1 - pos);
        if (n <= 0) break;
        pos += (size_t)n;
    }
    errbuf[pos] = '\0';
    close(pfd[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return (WIFEXITED(st)) ? WEXITSTATUS(st) : -2;
}

static void test_live_fork_with_pin(void) {
    int rc = fa_test_pin_start_for_fork();
    if (rc == 1) {
        printf("  note: live fork pin test skipped (single cpu)\n");
        return;
    }
    REQUIRE(rc == 0, "pin started before fork (rc=%d)", rc);

    fflush(NULL);
    pid_t pid = fork();
    REQUIRE(pid >= 0, "fork while pinned");
    if (pid == 0) {
        int crc = fa_test_pin_check_after_fork();
        _exit(crc == 0 ? 0 : crc);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "child after pinned fork exited cleanly (st=%d)", WEXITSTATUS(st));
    CHECK(fa_test_pin_stop_after_fork() == 0, "parent pin restore and heap check clean");
}

int main(int argc, char **argv) {
    if (argc >= 2) {
        if (strcmp(argv[1], "--e2e-off") == 0) return run_e2e_child_mode(0, -1);
        if (strcmp(argv[1], "--e2e-auto") == 0) return run_e2e_child_mode(1, -1);
        if (strcmp(argv[1], "--e2e-cpu") == 0) {
            const char *m = getenv("FA_MAIN_CPU");
            return run_e2e_child_mode(1, m ? atoi(m) : -1);
        }
    }

    // Subprocess E2E tests work under both libfa_test.so and libfa_release.so
    char self_path[512];
    ssize_t slen = readlink("/proc/self/exe", self_path, sizeof(self_path) - 1);
    if (slen > 0) {
        self_path[slen] = '\0';
        char errbuf[4096];

        // Need FA_INHERIT=1 only if LD_PRELOAD was cleared, find lib from /proc/self/maps
        const char *lp = getenv("LD_PRELOAD");
        char detected_lib[512];
        detected_lib[0] = '\0';
        if (!lp || !lp[0]) {
            FILE *mf = fopen("/proc/self/maps", "r");
            if (mf) {
                char line[1024];
                while (fgets(line, sizeof(line), mf)) {
                    char *p = strstr(line, "libfa_");
                    if (!p) p = strstr(line, "libfactorio_alloc");
                    if (p) {
                        char *start = p;
                        while (start > line && *(start - 1) != ' ') start--;
                        char *nl = strchr(start, '\n');
                        if (nl) *nl = '\0';
                        snprintf(detected_lib, sizeof(detected_lib), "%s", start);
                        break;
                    }
                }
                fclose(mf);
            }
            if (detected_lib[0]) setenv("LD_PRELOAD", detected_lib, 1);
        }

        if (getenv("LD_PRELOAD") && getenv("LD_PRELOAD")[0]) {
            int rc0 = run_self_subprocess(self_path, "--e2e-off", "0", NULL, "0", errbuf, sizeof(errbuf));
            CHECK(rc0 == 0, "E2E FA_PIN_THREADS=0 leaves affinities untouched (rc=%d)", rc0);

            int rc1 = run_self_subprocess(self_path, "--e2e-auto", "1", NULL, "1", errbuf, sizeof(errbuf));
            CHECK(rc1 == 0, "E2E FA_PIN_THREADS=1 auto trampoline hook, worker pin, and tick migration (rc=%d)", rc1);
            CHECK(strstr(errbuf, "[FA PIN]") != NULL, "E2E FA_PIN_THREADS=1 FA_STATS=1 prints [FA PIN] stats");
            CHECK(strstr(errbuf, "tick:ok") != NULL, "E2E FA_PIN_THREADS=1 discovers Scenario::updateStep");

            cpu_set_t avail;
            CPU_ZERO(&avail);
            if (sched_getaffinity(0, sizeof(avail), &avail) == 0 && CPU_COUNT(&avail) >= 2) {
                int pick = -1;
                for (int c = CPU_SETSIZE - 1; c >= 0; c--) {
                    if (CPU_ISSET(c, &avail)) { pick = c; break; }
                }
                char cbuf[16];
                snprintf(cbuf, sizeof(cbuf), "%d", pick);
                int rc2 = run_self_subprocess(self_path, "--e2e-cpu", "2", cbuf, "1", errbuf, sizeof(errbuf));
                CHECK(rc2 == 0, "E2E FA_PIN_THREADS=2 FA_MAIN_CPU=%d explicit pin (rc=%d)", pick, rc2);
                CHECK(strstr(errbuf, "mode=2 on=1 hook=tick") != NULL, "E2E FA_PIN_THREADS=2 reports mode=2 on=1 hook=tick");
            }
        }
    }

    if (!has_test_hooks()) {
        printf("thread_pin: release build E2E checks done, skipping internal hook tests\n");
        return test_finish("thread_pin");
    }

    CHECK(fa_test_pin_topology() == 0, "pin topology selection, edge masks, mode 1 and mode 2");
    int rsc = fa_test_pin_with_scout();
    CHECK(rsc == 0 || rsc == 1, "pin + FA_SCOUT dual thread integration and tick migration (rc=%d)", rsc);
    test_live_fork_with_pin();
    int rh = fa_test_pin_hardening();
    CHECK(rh == 0 || rh == 1, "pin scout race, PGSP fallback flag, and affinity error/errno hardening (rc=%d)", rh);

    heap_check("end");
    return test_finish("thread_pin");
}
