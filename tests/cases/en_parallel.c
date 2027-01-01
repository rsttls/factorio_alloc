// The whole electric update with FA_EN_SPARSE, FA_EN_WINDOW and FA_EN_LAZY against a plain
// scalar reference, bit for bit. Several threads call the update each tick and one of them
// runs it, as in the game. Networks, groups, brownouts and edits are random.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <float.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { NETS = 5, SUBS = 3, GROUPS = 40, MAX_SRC = 1200, THREADS = 4, PROTOS = 8, BEACON = 1 };

typedef struct { uint8_t pad[0x20]; double buf, size; } Src;
typedef struct { uint8_t b[0xa0]; }  Group;
typedef struct { uint8_t b[0x60]; }  Sub;
typedef struct { uint8_t b[0x100]; } Net;
typedef struct { uint8_t b[0xa0]; }  Mgr;
#define AT(obj, off, T) (*(T *)((obj)->b + (off)))

static void     (*setup)(void (*)(void *, uint32_t), int, int, int);
static void     (*update)(void *, uint32_t);
static double   (*gd)(void *);
static void     (*ud)(void *, double, void *);
static uint64_t (*windows)(void);
static void     (*lazy_setup)(int, int, int, uintptr_t);
static void     (*lazy_beacon)(uintptr_t, uintptr_t);
static void     (*lazy_flush)(void *);
static uint64_t (*lazy_hits)(void);

static Mgr     mgr;
static Net     nets[NETS];
static Sub     subs[NETS][SUBS];
static Group   groups[GROUPS];
static Group  *lists[NETS][SUBS][GROUPS];
static int     nlist[NETS][SUBS];
static Sub    *memb[GROUPS][2];
static Src     src[GROUPS][MAX_SRC];
static double  ref[GROUPS][MAX_SRC], ref_demand[GROUPS];
static uint8_t ref_drained[GROUPS];
static float   stat[PROTOS], ref_stat[PROTOS];
static double  factors[NETS];
static int     runs, fail;

static uint64_t rng = 88172645463325252ULL;
static uint32_t rnd(uint32_t n) {
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return (uint32_t)((rng >> 11) % n);
}

static float *flatmap(void *s, const void *eid) { return (float *)s + *(const uint16_t *)eid; }
static int    nsrc(const Group *g) { return (int)(AT(g, 0x30, Src *) - AT(g, 0x28, Src *)); }
static int    same(double a, double b) { return memcmp(&a, &b, 8) == 0; }

// As in ElectricSourceGroup::getDemand and useDemand
static double ref_gd(int i) {
    Group *g = &groups[i];
    double drain = ref_drained[i] ? 0.0 : AT(g, 0x58, double), limit = AT(g, 0x48, double), sum = 0.0;
    for (int k = 0; k < nsrc(g); k++) {
        double left = ref[i][k] - drain, need;
        left = left > 0.0 ? left : 0.0;
        need = src[i][k].size - left;
        if (limit != DBL_MAX) need = need < limit ? need : limit;
        sum += need;
    }
    return ref_demand[i] = sum;
}

static void ref_ud(int i, double factor) {
    Group *g = &groups[i];
    if (factor <= 1e-9) return;
    double drain = ref_drained[i] ? 0.0 : AT(g, 0x58, double), limit = AT(g, 0x48, double);
    for (int k = 0; k < nsrc(g); k++) {
        double left = ref[i][k] - drain, need, size = src[i][k].size;
        left = left > 0.0 ? left : 0.0;
        need = size - left;
        if (limit != DBL_MAX) need = limit < need ? limit : need;
        need = limit != DBL_MAX && factor == 1.0 ? left + limit : need * factor + left;
        if (limit == DBL_MAX && factor == 1.0) need = size;
        ref[i][k] = size < need ? size : need;
    }
    ref_drained[i] = 1;
    ref_stat[AT(g, 0x08, uint16_t)] += (float)(ref_demand[i] * factor);
}

static int visited(const Group *g, const Sub *s) {
    for (Sub **m = AT(g, 0x10, Sub **); m < AT(g, 0x18, Sub **); m++) {
        if (*m == s) return 1;
        if (AT(*m, 0x38, Net *) == AT(s, 0x38, Net *)) return 0;
    }
    return 0;
}

// As in ElectricNetworkManager::update
static void game_update(void *m, uint32_t tick) {
    (void)tick;
    if (__atomic_exchange_n((uint8_t *)m + 0x90, 1, __ATOMIC_SEQ_CST)) return;
    __atomic_fetch_add(&runs, 1, __ATOMIC_RELAXED);
    for (int i = 0; i < GROUPS; i++) { AT(&groups[i], 0x90, uint8_t) = 0; ref_drained[i] = 0; }
    for (int n = 0; n < NETS; n++) {
        for (int pass = 0; pass < 2; pass++) {
            for (int s = 0; s < SUBS; s++) for (int k = 0; k < nlist[n][s]; k++) {
                Group *g = lists[n][s][k];
                int i = (int)(g - groups);
                if (!visited(g, &subs[n][s])) continue;
                if (pass == 0) {
                    double want = ref_gd(i), got = gd(g);
                    if (!same(want, got) && fail++ < 5) {
                        fprintf(stderr, "FAIL tick %u group %d of %d: demand %.17g, expected %.17g\n",
                                tick, i, nsrc(g), got, want);
                    }
                } else {
                    ud(g, factors[n], stat);
                    ref_ud(i, factors[n]);
                }
            }
        }
    }
}

static void fill(int i) {
    Group *g = &groups[i];
    static const int sizes[] = { 1, 3, 4, 5, 63, 64, 67, 256, 700, MAX_SRC };
    int n = rnd(3) ? (int)rnd(MAX_SRC) + 1 : sizes[rnd(10)];
    AT(g, 0x28, Src *) = src[i];
    AT(g, 0x30, Src *) = src[i] + n;
    for (int k = 0; k < n; k++) {
        src[i][k].size = 1000.0 / 3.0 * (1 + AT(g, 0x08, uint16_t));
        src[i][k].buf = ref[i][k] = rnd(4) ? src[i][k].size : src[i][k].size * rnd(1000) / 999.0;
    }
}

static void build(void) {
    memset(nlist, 0, sizeof(nlist));
    AT(&mgr, 0x28, void *) = nets[0].b;
    for (int n = 0; n < NETS; n++) {
        AT(&nets[n], 0, void *) = n + 1 < NETS ? nets[n + 1].b : mgr.b + 0x28;
        AT(&nets[n], 0x10, void *) = subs[n][0].b + 0x18;
        for (int s = 0; s < SUBS; s++) {
            AT(&subs[n][s], 0x18, void *) = s + 1 < SUBS ? subs[n][s + 1].b + 0x18 : nets[n].b + 0x10;
            AT(&subs[n][s], 0x38, void *) = &nets[n];
            AT(&subs[n][s], 0x50, void *) = lists[n][s];
        }
    }
    for (int i = 0; i < GROUPS; i++) {
        Group *g = &groups[i];
        memset(g, 0, sizeof(*g));
        uint16_t id = (uint16_t)rnd(PROTOS);
        AT(g, 0x08, uint16_t) = id;
        AT(g, 0x48, double) = id % 3 == 2 ? 90.0 / 7.0 : DBL_MAX;
        AT(g, 0x58, double) = id == 5 ? 0.0 : 8.0 / 3.0 * (1 + id);
        AT(g, 0x60, uint8_t) = (uint8_t)rnd(2);
        int joined = 1 + (rnd(6) == 0);
        for (int j = 0; j < joined; j++) {
            int n = (int)rnd(NETS), s = (int)rnd(SUBS);
            if (j && memb[i][0] == &subs[n][s]) { joined = 1; break; }
            memb[i][j] = &subs[n][s];
            lists[n][s][nlist[n][s]++] = g;
        }
        AT(g, 0x10, Sub **) = memb[i];
        AT(g, 0x18, Sub **) = memb[i] + joined;
        fill(i);
    }
    for (int n = 0; n < NETS; n++) for (int s = 0; s < SUBS; s++) {
        AT(&subs[n][s], 0x58, void *) = lists[n][s] + nlist[n][s];
    }
}

static uint32_t go, left;
static int      stop;

static void *worker(void *arg) {
    (void)arg;
    for (uint32_t seen = 0;;) {
        uint32_t t, n = 0;
        while ((t = __atomic_load_n(&go, __ATOMIC_ACQUIRE)) == seen) if (++n > 20000) { sched_yield(); n = 0; }
        seen = t;
        if (stop) return NULL;
        update(&mgr, t);
        __atomic_fetch_sub(&left, 1, __ATOMIC_RELEASE);
    }
}

int main(int argc, char **argv) {
    int ticks = argc > 1 ? atoi(argv[1]) : 3000;
    if (!__builtin_cpu_supports("avx2")) { puts("SKIP en_parallel needs AVX2"); return 0; }
#define LOAD(p, name) if (!(*(void **)&p = dlsym(RTLD_DEFAULT, name))) { fprintf(stderr, "FAIL no %s\n", name); return 1; }
    LOAD(setup, "fa_test_enm_setup") LOAD(update, "fa_test_enm_update") LOAD(gd, "fa_test_enm_gd")
    LOAD(ud, "fa_test_enm_ud") LOAD(windows, "fa_test_enm_windows") LOAD(lazy_setup, "fa_test_en_lazy_setup")
    LOAD(lazy_beacon, "fa_test_en_lazy_set_beacon") LOAD(lazy_flush, "fa_test_en_lazy_flush_group")
    LOAD(lazy_hits, "fa_test_en_lazy_hits")

    static uintptr_t beacon = 0x1234, other = 0x5678, protos[PROTOS], vec[2];
    for (int i = 0; i < PROTOS; i++) protos[i] = (uintptr_t)(i % 2 == BEACON ? &beacon : &other);
    vec[0] = (uintptr_t)protos;
    vec[1] = (uintptr_t)(protos + PROTOS);

    pthread_t th[THREADS];
    for (int i = 0; i < THREADS; i++) if (pthread_create(&th[i], NULL, worker, NULL) != 0) return 1;

    uint32_t tick = 0;
    for (int mode = 0; mode < 4 && !fail; mode++) {
        int window = mode & 1, lazy = mode >> 1;
        uint64_t windows0 = windows();
        lazy_setup(3, 16, 64, (uintptr_t)flatmap);
        lazy_beacon((uintptr_t)vec, beacon);
        setup(game_update, window, 1024, lazy);
        build();
        for (int t = 0; t < ticks && !fail; t++) {
            tick++;
            for (int n = 0; n < NETS; n++) {
                uint32_t r = rnd(40);
                factors[n] = r == 0 ? 0.0 : r == 1 ? 1e-9 : r < 6 ? (1 + rnd(999)) / 1000.0 : 1.0;
            }
            for (int i = 0; i < GROUPS; i++) {
                Group *g = &groups[i];
                int is_beacon = AT(g, 0x08, uint16_t) % 2 == BEACON;
                if (rnd(200) == 0) {
                    lazy_flush(g);
                    fill(i);
                } else if (!is_beacon || rnd(300) == 0) {
                    if (is_beacon) lazy_flush(g);
                    for (int k = (int)rnd(8); k < nsrc(g); k += 1 + (int)rnd(40)) {
                        src[i][k].buf = ref[i][k] = ref[i][k] * rnd(1000) / 999.0;
                    }
                }
            }
            memset(stat, 0, sizeof(stat));
            memset(ref_stat, 0, sizeof(ref_stat));
            AT(&mgr, 0x40, uint64_t) = tick;
            runs = 0;
            __atomic_store_n(&mgr.b[0x90], 0, __ATOMIC_RELEASE);
            __atomic_store_n(&left, THREADS, __ATOMIC_RELAXED);
            __atomic_store_n(&go, tick, __ATOMIC_RELEASE);
            while (__atomic_load_n(&left, __ATOMIC_ACQUIRE)) sched_yield();
            if (runs != 1 && fail++ < 5) fprintf(stderr, "FAIL tick %u ran %d times\n", tick, runs);
            if (memcmp(stat, ref_stat, sizeof(stat)) != 0 && fail++ < 5) fprintf(stderr, "FAIL tick %u: statistics\n", tick);
            for (int i = 0; i < GROUPS; i++) for (int k = 0; k < nsrc(&groups[i]); k++) {
                if (!same(src[i][k].buf, ref[i][k])) {
                    if (fail++ < 5) fprintf(stderr, "FAIL tick %u group %d source %d: %.17g, expected %.17g\n",
                                            tick, i, k, src[i][k].buf, ref[i][k]);
                    break;
                }
            }
        }
        printf("window %d lazy %d: %d ticks, %lu windows, %lu beacon groups skipped\n", window, lazy, ticks,
               (unsigned long)(windows() - windows0), (unsigned long)lazy_hits());
        if (!fail && window && windows() == windows0) { fprintf(stderr, "FAIL no window was used\n"); fail = 1; }
        if (!fail && lazy && !lazy_hits()) { fprintf(stderr, "FAIL no beacon group was skipped\n"); fail = 1; }
    }
    stop = 1;
    __atomic_store_n(&go, tick + 1, __ATOMIC_RELEASE);
    for (int i = 0; i < THREADS; i++) pthread_join(th[i], NULL);
    if (fail) return 1;
    puts("OK en_parallel");
    return 0;
}
