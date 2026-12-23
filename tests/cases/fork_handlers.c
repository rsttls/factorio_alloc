// fork() next to a library that has its own fork handlers and locks, and next to
// threads that use streams. Every scenario runs in its own process group and is
// killed when it hangs. Also covers a first malloc that comes from setenv and
// fork() in a signal handler.
#include "common.h"
#include "early_lib.h"

#include <sys/time.h>

#define WORKERS     4
#define FORKS       300
#define LIMIT_SEC   30

static int stop_workers;
static FILE *stream;

static void *alloc_worker(void *arg) {
    uint64_t rng = (uint64_t)(uintptr_t)arg;
    while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
        void *p = malloc(1 + rng_below(&rng, 200000));
        free(p);
    }
    return NULL;
}

static void *lib_worker(void *arg) {
    (void)arg;
    while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) early_work();
    return NULL;
}

// Half of the threads read lines from one stream, the other half flush all streams.
// getline allocates while it owns the stream, fflush waits for it with the list locked.
static void *stream_worker(void *arg) {
    uintptr_t id = (uintptr_t)arg;
    while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
        if (id & 1) {
            fflush(NULL);
            continue;
        }
        char *line = NULL;
        size_t cap = 0;
        if (getline(&line, &cap, stream) < 0) rewind(stream);
        free(line);
    }
    return NULL;
}

static void fork_loop(void *(*worker)(void *)) {
    pthread_t th[WORKERS];
    for (int t = 0; t < WORKERS; t++) {
        REQUIRE(pthread_create(&th[t], NULL, worker, (void *)(uintptr_t)(t + 1)) == 0, "pthread_create");
    }
    for (int i = 0; i < FORKS; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            void *p = malloc(100);
            void *q = malloc(300000);
            _exit(p && q ? 0 : 1);
        }
        REQUIRE(pid > 0, "fork %d failed: %s", i, strerror(errno));
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "child %d ended with status 0x%x", i, st);
    }
    __atomic_store_n(&stop_workers, 1, __ATOMIC_RELEASE);
    for (int t = 0; t < WORKERS; t++) pthread_join(th[t], NULL);
    heap_check("after forks");
}

static void handlers_allocate(void) {
    early_set_fork_mode(EARLY_ALLOCATE);
    fork_loop(alloc_worker);
}

static void handlers_lock(void) {
    early_set_fork_mode(EARLY_LOCK);
    fork_loop(lib_worker);
}

static void streams(void) {
    stream = tmpfile();
    REQUIRE(stream, "tmpfile: %s", strerror(errno));
    for (int i = 0; i < 200; i++) {
        for (int k = 0; k < 50 + i * 20; k++) fputc('a' + k % 26, stream);
        fputc('\n', stream);
    }
    rewind(stream);
    fork_loop(stream_worker);
}

static volatile sig_atomic_t handled;

static void fork_in_handler(int sig) {
    (void)sig;
    int saved_errno = errno, st = 0;
    pid_t pid = fork();
    if (pid == 0) _exit(0);
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    handled = pid > 0 && st == 0 ? 1 : -1;
    errno = saved_errno;
}

// The signal often interrupts malloc and free while they hold a lock.
// glibc allows this in a process with a single thread.
static void signal_handlers(void) {
    uint64_t rng = 1;
    void *slots[64] = { NULL };
    signal(SIGALRM, fork_in_handler);
    for (int i = 0; i < FORKS * 4; i++) {
        struct itimerval once = { { 0, 0 }, { 0, 20 + (int)rng_below(&rng, 200) } };
        handled = 0;
        REQUIRE(setitimer(ITIMER_REAL, &once, NULL) == 0, "setitimer");
        while (!handled) {
            int k = (int)rng_below(&rng, 64);
            free(slots[k]);
            slots[k] = malloc(1 + rng_below(&rng, rng_below(&rng, 8) ? 4000 : 200000));
        }
        CHECK(handled == 1, "fork %d in a signal handler failed", i);
    }
    for (int k = 0; k < 64; k++) free(slots[k]);
    heap_check("after forks in a signal handler");
}

static void first_malloc_in_setenv(void) {
    // The allocator removes itself from the environment of a target process
    const char *lib = malloc_library();
    if (lib) setenv("LD_PRELOAD", lib, 1);
    setenv("FA_TEST_EARLY_SETENV", "1", 1);
    execl("/proc/self/exe", "fork_handlers", "--started", (char *)NULL);
    CHECK(0, "exec failed: %s", strerror(errno));
}

static void scenario(const char *name, void (*fn)(void)) {
    fflush(NULL);
    pid_t pid = fork();
    REQUIRE(pid >= 0, "fork failed: %s", strerror(errno));
    if (pid == 0) {
        prctl(PR_SET_DUMPABLE, 0);
        setpgid(0, 0);
        test_failures = 0;
        fn();
        _exit(test_failures ? 1 : 0);
    }
    int st = 0, done = 0;
    double t0 = now_sec();
    while (!(done = waitpid(pid, &st, WNOHANG) == pid) && now_sec() - t0 < LIMIT_SEC) usleep(2000);
    // Children of a scenario that hangs are in its group as well
    kill(-pid, SIGKILL);
    if (!done) {
        kill(pid, SIGKILL);
        waitpid(pid, &st, 0);
    }
    CHECK(done, "%s: hung", name);
    CHECK(!done || (WIFEXITED(st) && WEXITSTATUS(st) == 0), "%s: status 0x%x", name, st);
    printf("%s: %.1fs\n", name, now_sec() - t0);
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--started") == 0) return 0;
    scenario("first malloc in setenv", first_malloc_in_setenv);
    scenario("fork handlers that allocate", handlers_allocate);
    scenario("fork handlers that lock", handlers_lock);
    scenario("fork while streams are in use", streams);
    scenario("fork in a signal handler", signal_handlers);
    return test_finish("fork_handlers");
}
