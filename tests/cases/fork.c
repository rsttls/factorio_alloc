// fork() while worker threads hammer the allocator, like a non-blocking save.
// Run as fork [forks]. Every child must finish its own allocations quickly.
// A child that hangs means a lock was inherited in the locked state.
#include "common.h"

#define WORKERS     6
#define MAIN_BLOCKS 256

static int stop_workers;
static void *main_blocks[MAIN_BLOCKS];
static size_t main_sizes[MAIN_BLOCKS];
static sigset_t main_mask;

// All signals are blocked while fork holds the locks
static int mask_changed(void) {
    sigset_t now;
    memset(&now, 0, sizeof(now));
    pthread_sigmask(SIG_SETMASK, NULL, &now);
    return memcmp(&now, &main_mask, sizeof(now)) != 0;
}

static void *worker(void *arg) {
    uint64_t rng = (uint64_t)(uintptr_t)arg;
    void *slots[128] = { 0 };
    while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
        int i = (int)rng_below(&rng, 128);
        if (slots[i]) {
            free(slots[i]);
            slots[i] = NULL;
        } else {
            uint64_t r = rng_below(&rng, 100);
            size_t n;
            if (r < 70) n = 1 + rng_below(&rng, 4096);
            else if (r < 90) n = 4096 + rng_below(&rng, 60000);
            else n = 65536 + rng_below(&rng, 400000);
            if (r % 7 == 0) {
                // Alignments above 64 KiB go through the OS fallback and its lock
                if (posix_memalign(&slots[i], (size_t)64 << rng_below(&rng, 15), n) != 0) slots[i] = NULL;
            } else {
                slots[i] = malloc(n);
            }
            if (slots[i]) memset(slots[i], 0x3C, n < 256 ? n : 256);
        }
    }
    for (int i = 0; i < 128; i++) free(slots[i]);
    return NULL;
}

// Without other threads fork takes no locks, but the mask has to stay there as well
static int fork_works(void) {
    int st = 0;
    sigaddset(&main_mask, SIGUSR1);
    pthread_sigmask(SIG_SETMASK, &main_mask, NULL);
    pid_t pid = fork();
    if (pid == 0) _exit(mask_changed() || !malloc(100));
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return pid > 0 && st == 0 && !mask_changed();
}

// Runs in the forked child, which has only the forking thread
static int child_work(uint64_t seed) {
    if (mask_changed()) return 13;
    for (int i = 0; i < MAIN_BLOCKS; i++) {
        if (check_pattern(main_blocks[i], main_sizes[i], (uint64_t)i + 1) != SIZE_MAX) return 10;
    }
    for (int i = 0; i < MAIN_BLOCKS; i += 2) {
        free(main_blocks[i]);
        main_blocks[i] = NULL;
    }
    void *v[512] = { 0 };
    uint64_t rng = seed;
    for (int round = 0; round < 4000; round++) {
        int i = (int)rng_below(&rng, 512);
        size_t n = 1 + rng_below(&rng, rng_below(&rng, 10) ? 2048 : 300000);
        uint64_t r = rng_below(&rng, 16);
        if (v[i] && r < 4) {
            void *q = realloc(v[i], n);
            if (!q) return 11;
            v[i] = q;
            memset(q, 0x77, n);
        } else if (v[i]) {
            free(v[i]);
            v[i] = NULL;
        } else {
            // 1 MiB alignment goes through the OS fallback and its lock
            if (r == 0) {
                if (posix_memalign(&v[i], (size_t)1 << 20, n) != 0) v[i] = NULL;
            } else if (r == 1) {
                v[i] = calloc(1, n);
            } else {
                v[i] = malloc(n);
            }
            if (!v[i]) return 11;
            memset(v[i], 0x77, n);
        }
    }
    for (int i = 0; i < 512; i++) free(v[i]);
    if (fa_test_check_heap_after_fork) {
        // Pages another thread was handing over at fork time are allowed to leak
        if (fa_test_check_heap_after_fork() != 0) return 12;
    }
    return fork_works() ? 0 : 14; // daemons fork twice
}

// Waits up to 5 s for a child, kills it and returns 0 when it hangs
static int wait_child(pid_t pid, int *st) {
    if (pid <= 0) return 0;
    for (int ms = 0; ms < 5000; ms++) {
        if (waitpid(pid, st, WNOHANG) == pid) return 1;
        usleep(1000);
    }
    kill(pid, SIGKILL);
    while (waitpid(pid, st, 0) < 0 && errno == EINTR) {}
    return 0;
}

#define CHILD_HUNG (-2)

static void *forker_thread(void *arg) {
    int *result = (int *)arg;
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_DUMPABLE, 0);
        _exit(child_work(99));
    }
    REQUIRE(pid > 0, "fork from a worker thread failed: %s", strerror(errno));
    CHECK(!mask_changed(), "fork from a worker thread changed the signal mask");
    int st = 0;
    if (!wait_child(pid, &st)) *result = CHILD_HUNG;
    else *result = WIFEXITED(st) ? WEXITSTATUS(st) : 100 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
    return NULL;
}

int main(int argc, char **argv) {
    int forks = argc > 1 ? atoi(argv[1]) : env_int("FA_TEST_FORKS", 300);
    sigaddset(&main_mask, SIGUSR2);
    pthread_sigmask(SIG_BLOCK, &main_mask, NULL);
    pthread_sigmask(SIG_SETMASK, NULL, &main_mask);
    CHECK(fork_works(), "fork of a single thread");
    for (int i = 0; i < MAIN_BLOCKS; i++) {
        main_sizes[i] = 1 + (size_t)i * 97;
        main_blocks[i] = malloc(main_sizes[i]);
        REQUIRE(main_blocks[i], "malloc(%zu)", main_sizes[i]);
        fill_pattern(main_blocks[i], main_sizes[i], (uint64_t)i + 1);
    }
    pthread_t th[WORKERS];
    for (int t = 0; t < WORKERS; t++) {
        REQUIRE(pthread_create(&th[t], NULL, worker, (void *)(uintptr_t)(t + 1)) == 0, "pthread_create");
    }

    int hung = 0, failed = 0, heap_bad = 0;
    double t0 = now_sec();
    for (int i = 0; i < forks; i++) {
        fflush(NULL);
        pid_t pid = fork();
        if (pid == 0) {
            prctl(PR_SET_DUMPABLE, 0);
            _exit(child_work((uint64_t)i + 1));
        }
        REQUIRE(pid > 0, "fork %d failed: %s", i, strerror(errno));
        CHECK(!mask_changed(), "fork %d changed the signal mask", i);
        int st = 0;
        if (!wait_child(pid, &st)) {
            hung++;
        } else if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            if (WIFEXITED(st) && WEXITSTATUS(st) == 12) heap_bad++;
            else failed++;
            if (failed + heap_bad <= 5) {
                fprintf(stderr, "child %d: %s %d\n", i, WIFEXITED(st) ? "exit" : "signal",
                        WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st));
            }
        }
    }
    // A few forks from a worker thread, so the child runs on a non main thread
    for (int i = 0; i < 20; i++) {
        pthread_t t;
        int result = -1;
        REQUIRE(pthread_create(&t, NULL, forker_thread, &result) == 0, "pthread_create");
        pthread_join(t, NULL);
        CHECK(result != CHILD_HUNG, "fork from a worker thread: child hung");
        CHECK(result == 0 || result == CHILD_HUNG, "fork from a worker thread: child result %d", result);
    }
    __atomic_store_n(&stop_workers, 1, __ATOMIC_RELEASE);
    for (int t = 0; t < WORKERS; t++) pthread_join(th[t], NULL);

    CHECK(hung == 0, "%d of %d forked children hung", hung, forks);
    CHECK(failed == 0, "%d of %d forked children failed", failed, forks);
    CHECK(heap_bad == 0, "%d of %d forked children had a broken heap", heap_bad, forks);
    for (int i = 0; i < MAIN_BLOCKS; i++) {
        CHECK(check_pattern(main_blocks[i], main_sizes[i], (uint64_t)i + 1) == SIZE_MAX, "parent block %d changed", i);
        free(main_blocks[i]);
    }
    heap_check("after forks");
    printf("fork forks=%d time=%.1fs\n", forks, now_sec() - t0);
    return test_finish("fork");
}
