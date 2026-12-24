// Randomized multi thread test against a shared shadow model
// Usage random_threads [seed] [rounds] [threads] [ops per thread per round]
// Blocks move between threads through a mailbox and threads are recreated
// every round, so most frees are remote and WTLS caches get flushed
#include "model.h"

#define MAILBOX     4096
#define LOCAL_CAP   (1U << 18)
#define MAX_THREADS 64

typedef struct {
    uintptr_t *owned;
    uint32_t   len;
    uint64_t   rng;
} Slot;

static BlockSet registry;
static pthread_mutex_t registry_lock = PTHREAD_MUTEX_INITIALIZER;
static uintptr_t mailbox[MAILBOX];
static Slot slots[MAX_THREADS];
static size_t live_bytes;
static size_t live_cap;
static long ops_per_round;

static size_t pick_size(uint64_t *rng) {
    uint64_t r = rng_below(rng, 1000);
    if (r < 20) return 0;
    if (r < 600) return 1 + rng_below(rng, 512);
    if (r < 850) return 513 + rng_below(rng, 8256 - 512);
    if (r < 950) return 8257 + rng_below(rng, 32832 - 8256);
    if (r < 995) return 32833 + rng_below(rng, 300000);
    return 300000 + rng_below(rng, 2U << 20);
}

// Returns 0 when the block overlaps a live one, the caller then leaks it
static uint32_t registry_add(void *p, size_t size, size_t align, uint32_t origin, uint64_t seed) {
    pthread_mutex_lock(&registry_lock);
    uint32_t id = model_insert(&registry, p, size, align, origin, seed);
    pthread_mutex_unlock(&registry_lock);
    if (!id) return 0;
    // No other thread knows the block yet, so it is filled outside the lock
    size_t extent = malloc_usable_size(p);
    fill_pattern(p, extent, seed);
    __atomic_add_fetch(&live_bytes, extent, __ATOMIC_RELAXED);
    return id;
}

static Block registry_take(uintptr_t addr) {
    Block b;
    memset(&b, 0, sizeof(b));
    pthread_mutex_lock(&registry_lock);
    uint32_t id = bs_find(&registry, addr);
    if (id) {
        b = *bs_get(&registry, id);
        bs_remove(&registry, id);
    }
    pthread_mutex_unlock(&registry_lock);
    CHECK(id != 0, "block %#lx missing from the registry", (unsigned long)addr);
    if (id) __atomic_sub_fetch(&live_bytes, b.extent, __ATOMIC_RELAXED);
    return b;
}

static Block registry_peek(uintptr_t addr) {
    Block b;
    memset(&b, 0, sizeof(b));
    pthread_mutex_lock(&registry_lock);
    uint32_t id = bs_find(&registry, addr);
    if (id) b = *bs_get(&registry, id);
    pthread_mutex_unlock(&registry_lock);
    CHECK(id != 0, "block %#lx missing from the registry", (unsigned long)addr);
    return b;
}

static void slot_push(Slot *s, uintptr_t addr) {
    if (s->len == LOCAL_CAP) {
        fprintf(stderr, "thread slot full\n");
        exit(2);
    }
    s->owned[s->len++] = addr;
}

static uintptr_t slot_pop_random(Slot *s) {
    if (!s->len) return 0;
    uint32_t i = (uint32_t)rng_below(&s->rng, s->len);
    uintptr_t a = s->owned[i];
    s->owned[i] = s->owned[--s->len];
    return a;
}

static void thread_alloc(Slot *s) {
    size_t size = pick_size(&s->rng);
    size_t align = malloc_align_for(size);
    uint32_t origin;
    void *p = NULL;
    int zeroed = 0;
    uint64_t r = rng_below(&s->rng, 100);
    if (r < 60) {
        origin = ORIGIN_MALLOC;
        p = malloc(size);
    } else if (r < 75) {
        origin = ORIGIN_CALLOC;
        p = calloc(1, size);
        zeroed = 1;
    } else if (r < 90) {
        origin = ORIGIN_POSIX_MEMALIGN;
        align = (size_t)8 << rng_below(&s->rng, 14);
        if (posix_memalign(&p, align, size) != 0) p = NULL;
    } else {
        origin = ORIGIN_REALLOC;
        p = realloc(NULL, size);
    }
    REQUIRE(p != NULL, "%s(%zu) returned NULL", origin_names[origin], size);
    if (zeroed) CHECK(is_zero(p, size), "calloc(%zu) dirty on a worker thread", size);
    if (registry_add(p, size, align, origin, rng_next(&s->rng))) slot_push(s, (uintptr_t)p);
}

static void thread_free(Slot *s) {
    uintptr_t a = slot_pop_random(s);
    if (!a) return;
    // Verified while still registered, so overlap checks keep covering it
    Block b = registry_peek(a);
    if (b.addr) {
        block_verify(&b, "worker free");
        registry_take(a);
    }
    free((void *)a);
}

static void thread_realloc(Slot *s) {
    uintptr_t a = slot_pop_random(s);
    if (!a) return;
    Block b = registry_peek(a);
    if (!b.addr) return;
    block_verify(&b, "worker realloc source");
    registry_take(a);
    size_t ns = rng_below(&s->rng, 2) ? b.size * 2 + 1 : pick_size(&s->rng);
    if (ns > (64U << 20)) ns = 64U << 20;
    if (ns == 0) ns = 1;
    void *q = realloc((void *)a, ns);
    REQUIRE(q != NULL, "worker realloc(%zu -> %zu)", b.size, ns);
    size_t keep = b.size < ns ? b.size : ns;
    CHECK(check_pattern(q, keep, b.seed) == SIZE_MAX, "worker realloc(%zu -> %zu) lost data", b.size, ns);
    if (registry_add(q, ns, malloc_align_for(ns), ORIGIN_REALLOC, rng_next(&s->rng))) slot_push(s, (uintptr_t)q);
}

// Hands one owned block to the mailbox and takes over whatever was there
static void thread_swap(Slot *s) {
    uintptr_t a = slot_pop_random(s);
    if (!a) return;
    uint32_t k = (uint32_t)rng_below(&s->rng, MAILBOX);
    uintptr_t got = __atomic_exchange_n(&mailbox[k], a, __ATOMIC_ACQ_REL);
    if (got) {
        Block b = registry_peek(got);
        if (b.addr) block_verify(&b, "received from another thread");
        slot_push(s, got);
    }
}

static void *worker(void *arg) {
    Slot *s = (Slot *)arg;
    for (long i = 0; i < ops_per_round && !__atomic_load_n(&test_failures, __ATOMIC_RELAXED); i++) {
        uint64_t r = rng_below(&s->rng, 100);
        int over = __atomic_load_n(&live_bytes, __ATOMIC_RELAXED) > live_cap;
        if (r < 38) {
            if (over) thread_free(s);
            else thread_alloc(s);
        } else if (r < 60) thread_swap(s);
        else if (r < 88) thread_free(s);
        else if (r < 97) thread_realloc(s);
        else if (s->len) {
            Block b = registry_peek(s->owned[rng_below(&s->rng, s->len)]);
            if (b.addr) block_verify(&b, "worker spot check");
        }
    }
    return NULL;
}

int main(int argc, char **argv) {
    uint64_t seed = argc > 1 ? strtoull(argv[1], NULL, 0) : 1;
    int rounds = argc > 2 ? atoi(argv[2]) : env_int("FA_TEST_ROUNDS", 12);
    int nthreads = argc > 3 ? atoi(argv[3]) : env_int("FA_TEST_THREADS", 8);
    ops_per_round = argc > 4 ? atol(argv[4]) : env_long("FA_TEST_OPS", 40000);
    live_cap = (size_t)env_long("FA_TEST_LIVE_MB", 256) << 20;
    test_allow_8b = env_int("FA_ALLOW_8B", 0) == 1;
    if (nthreads > MAX_THREADS) nthreads = MAX_THREADS;
    bs_init(&registry, 1U << 21);
    for (int t = 0; t < MAX_THREADS; t++) {
        slots[t].owned = (uintptr_t *)test_mmap(LOCAL_CAP * sizeof(uintptr_t));
        slots[t].rng = seed * 1000003ULL + (uint64_t)t;
    }

    uint64_t blocks = test_info().live_blocks;
    double t0 = now_sec();
    for (int round = 0; round < rounds && !test_failures; round++) {
        // Vary the thread count so the set of live WTLS caches changes
        int n = nthreads - (round % 3);
        if (n < 2) n = 2;
        pthread_t th[MAX_THREADS];
        for (int t = 0; t < n; t++) REQUIRE(pthread_create(&th[t], NULL, worker, &slots[t]) == 0, "pthread_create");
        for (int t = 0; t < n; t++) pthread_join(th[t], NULL);
        pthread_mutex_lock(&registry_lock);
        bs_verify_all(&registry, "after round");
        pthread_mutex_unlock(&registry_lock);
        heap_check("after round");
    }

    for (int t = 0; t < MAX_THREADS; t++) {
        while (slots[t].len) thread_free(&slots[t]);
    }
    for (int k = 0; k < MAILBOX; k++) {
        if (mailbox[k]) {
            Block b = registry_take(mailbox[k]);
            if (b.addr) block_verify(&b, "mailbox drain");
            free((void *)mailbox[k]);
            mailbox[k] = 0;
        }
    }
    CHECK(registry.len == 0, "%u blocks left in the registry", registry.len);
    heap_check("after drain");
    leak_check(blocks, MAX_THREADS); // glibc keeps one block for the stack of each finished thread
    printf("random_threads seed=%" PRIu64 " rounds=%d threads=%d ops=%ld time=%.1fs\n",
           seed, rounds, nthreads, ops_per_round, now_sec() - t0);
    if (test_failures) fprintf(stderr, "reproduce with: random_threads %" PRIu64 " %d %d %ld\n", seed, rounds, nthreads, ops_per_round);
    return test_finish("random_threads");
}
