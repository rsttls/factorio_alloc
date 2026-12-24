// fork() next to a library that has its own fork handlers and locks, and next to
// threads that use streams. Every scenario runs in its own process group and is
// killed when it hangs. Also covers a first malloc that comes from setenv,
// fork() in a signal handler, signals during fork() and a child without its heap.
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

// Status of a child that ends at once
static int fork_once(void) {
    int st = 0;
    pid_t pid = fork();
    if (pid == 0) _exit(0);
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return pid > 0 ? st : -1;
}

static volatile sig_atomic_t handled;

static void fork_in_handler(int sig) {
    (void)sig;
    int saved_errno = errno;
    handled = fork_once() == 0 ? 1 : -1;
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

static pthread_t start_alloc_worker(void) {
    pthread_t th;
    REQUIRE(pthread_create(&th, NULL, alloc_worker, (void *)1) == 0, "pthread_create");
    return th;
}

static void stop_alloc_worker(pthread_t th) {
    __atomic_store_n(&stop_workers, 1, __ATOMIC_RELEASE);
    pthread_join(th, NULL);
}

static void allocate_in_handler(int sig) {
    int saved_errno = errno;
    void *p = malloc(1000);
    free(p);
    if (sig == SIGSEGV) _exit(3);
    handled++;
    errno = saved_errno;
}

// Most signals arrive inside fork, where the thread holds all locks of the allocator.
// glibc can hang here as well.
static void signal_during_fork(void) {
    if (!malloc_library()) return;
    struct itimerval tick = { { 0, 200 }, { 0, 200 } }, off = { { 0, 0 }, { 0, 0 } };
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGALRM);
    signal(SIGALRM, allocate_in_handler);
    pthread_sigmask(SIG_BLOCK, &set, NULL);
    pthread_t th = start_alloc_worker();
    pthread_sigmask(SIG_UNBLOCK, &set, NULL);
    setitimer(ITIMER_REAL, &tick, NULL);
    for (int i = 0; i < FORKS; i++) CHECK(fork_once() == 0, "fork %d failed", i);
    setitimer(ITIMER_REAL, &off, NULL);
    CHECK(handled > 0, "no signal arrived");
    stop_alloc_worker(th);
    heap_check("after signals during fork");
}

static int stopped, stop_round, stop_collector;

static void stop_here(int sig) {
    (void)sig;
    int saved_errno = errno;
    int round = __atomic_load_n(&stop_round, __ATOMIC_ACQUIRE);
    __atomic_add_fetch(&stopped, 1, __ATOMIC_ACQ_REL);
    while (__atomic_load_n(&stop_round, __ATOMIC_ACQUIRE) == round) usleep(20);
    __atomic_sub_fetch(&stopped, 1, __ATOMIC_ACQ_REL);
    errno = saved_errno;
}

// When both signals are pending the handler of the higher number runs first, so the
// thread in fork stops before it allocates. glibc can hang with the allocating handler.
static void *collector(void *arg) {
    const pthread_t *th = (const pthread_t *)arg;
    int allocate = malloc_library() != NULL;
    while (!__atomic_load_n(&stop_collector, __ATOMIC_ACQUIRE)) {
        if (allocate) pthread_kill(th[0], SIGALRM);
        for (int t = 0; t < WORKERS; t++) pthread_kill(th[t], SIGURG);
        while (__atomic_load_n(&stopped, __ATOMIC_ACQUIRE) < WORKERS) usleep(20);
        __atomic_add_fetch(&stop_round, 1, __ATOMIC_ACQ_REL);
        while (__atomic_load_n(&stopped, __ATOMIC_ACQUIRE) > 0) usleep(20);
    }
    return NULL;
}

// A garbage collector stops all threads with a signal. One of them can own a lock that
// fork waits for, and the collector waits until the thread in fork has stopped as well.
static void stopped_threads(void) {
    pthread_t gc, th[WORKERS] = { pthread_self() };
    signal(SIGALRM, allocate_in_handler);
    signal(SIGURG, stop_here);
    for (int t = 1; t < WORKERS; t++) {
        void *(*worker)(void *) = t == 1 ? stream_worker : alloc_worker;
        REQUIRE(pthread_create(&th[t], NULL, worker, (void *)(uintptr_t)t) == 0, "pthread_create");
    }
    REQUIRE(pthread_create(&gc, NULL, collector, th) == 0, "pthread_create");
    for (int i = 0; i < FORKS * 2; i++) CHECK(fork_once() == 0, "fork %d failed", i);
    __atomic_store_n(&stop_collector, 1, __ATOMIC_RELEASE);
    pthread_join(gc, NULL);
    __atomic_store_n(&stop_workers, 1, __ATOMIC_RELEASE);
    for (int t = 1; t < WORKERS; t++) pthread_join(th[t], NULL);
    heap_check("after forks next to stopped threads");
}

// Linux 6.17 to 7.3.4 can lose private 1 GiB pages in the child, which reads zeros then.
// glibc uses its streams in fork before it runs any handler and crashes. The game
// allocates in its crash handler, and that must not keep the child alive forever.
static void child_without_heap(void) {
    FILE *f = fopen("/dev/null", "r");
    REQUIRE(f, "fopen: %s", strerror(errno));
    void *page = (void *)((uintptr_t)&f->_lock & ~(uintptr_t)4095);
    REQUIRE(madvise(page, 4096, MADV_WIPEONFORK) == 0, "madvise: %s", strerror(errno));
    signal(SIGSEGV, allocate_in_handler);
    pthread_t th = start_alloc_worker();
    for (int i = 0; i < 20; i++) CHECK(fork_once() > 0, "child %d used a stream without its memory", i);
    stop_alloc_worker(th);
    heap_check("after children without a heap");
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
    scenario("signal during fork", signal_during_fork);
    scenario("threads stopped during fork", stopped_threads);
    scenario("child without its heap", child_without_heap);
    return test_finish("fork_handlers");
}
