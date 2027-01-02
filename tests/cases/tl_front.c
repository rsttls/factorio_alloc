#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FA_TEST_HOOK __attribute__((weak))
#include "fa_test_api.h"

#define LINE_SZ 320
#define ITEM_CAP 16
#define ITEM_STRIDE 32

static void put_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, sizeof(v)); }
static void put_i32(uint8_t *p, int32_t v)  { memcpy(p, &v, sizeof(v)); }
static void put_u64(uint8_t *p, uint64_t v) { memcpy(p, &v, sizeof(v)); }
static void put_ptr(uint8_t *p, const void *v) {
    uintptr_t u = (uintptr_t)v;
    memcpy(p, &u, sizeof(u));
}

static void init_line(uint8_t *line, const uint8_t *items, uint32_t cap,
                      uint32_t head, uint32_t size, int32_t first,
                      int32_t back, int32_t speed, uint64_t tick,
                      int32_t out_dist) {
    memset(line, 0, LINE_SZ);
    put_u64(line + 0x30, tick);
    put_i32(line + 0x38, first);
    put_i32(line + 0x3c, back);
    put_i32(line + 0x40, speed);
    put_ptr(line + 0x50, items);
    put_u32(line + 0x58, cap);
    put_u32(line + 0x5c, head);
    put_u32(line + 0x60, size);
    put_i32(line + 0x78, out_dist);
}

static void check(int cond, const char *msg) {
    if (!cond) {
        fprintf(stderr, "tl_front FAIL: %s\n", msg);
        exit(1);
    }
}

typedef struct {
    const uint8_t *src;
    const uint8_t *down;
    int do_prefetch;
    int iters;
} WorkerArg;

static void *worker_fn(void *arg) {
    const WorkerArg *wa = (const WorkerArg *)arg;
    for (int i = 0; i < wa->iters; i++) {
        uintptr_t p = fa_test_tl_front_eval(wa->src, wa->down, 100ULL, 1U,
                                            wa->do_prefetch, 1);
        if (p == 0) {
            fprintf(stderr, "tl_front FAIL: worker got NULL\n");
            exit(1);
        }
    }
    return NULL;
}

int main(void) {
    uint8_t items[ITEM_CAP * ITEM_STRIDE];
    uint8_t items_snap[ITEM_CAP * ITEM_STRIDE];
    uint8_t src[LINE_SZ], src_snap[LINE_SZ];
    uint8_t down[LINE_SZ], down_snap[LINE_SZ];
    unsigned long st[11];

    for (size_t i = 0; i < sizeof(items); i++) items[i] = (uint8_t)(i * 37U + 13U);
    memcpy(items_snap, items, sizeof(items));

    fa_test_tl_front_reset();

    // 1. Empty line
    init_line(src, items, ITEM_CAP, 0, 0, 0, 0, 16, 50, 0);
    init_line(down, items, ITEM_CAP, 0, 1, 0, 32, 16, 49, 0);
    check(fa_test_tl_front_eval(src, down, 50, 1, 1, 1) == 0, "empty returns 0");
    fa_test_tl_front_stats(st);
    check(st[0] == 1 && st[1] == 1 && st[4] == 0, "empty stats");

    // 2. Front gap >= speed
    init_line(src, items, ITEM_CAP, 0, 1, 16, 0, 16, 50, 0);
    check(fa_test_tl_front_eval(src, down, 50, 1, 1, 1) == 0, "first==speed returns 0");
    init_line(src, items, ITEM_CAP, 0, 1, 20, 0, 16, 50, 0);
    check(fa_test_tl_front_eval(src, down, 50, 1, 0, 1) == 0, "first>speed returns 0");
    fa_test_tl_front_stats(st);
    check(st[0] == 3 && st[2] == 2 && st[4] == 0, "gap_ge stats");

    // 3. Qualifying lines at head = 0, 5, cap-1 in live (prefetch=1) and shadow (prefetch=0)
    uint32_t heads[3] = { 0, 5, ITEM_CAP - 1 };
    for (int i = 0; i < 3; i++) {
        init_line(src, items, ITEM_CAP, heads[i], 3, 4, 0, 16, 50, 0);
        init_line(down, items, ITEM_CAP, 0, 1, 0, 64, 16, 49, 0);
        memcpy(src_snap, src, LINE_SZ);
        memcpy(down_snap, down, LINE_SZ);
        uintptr_t expect = (uintptr_t)(items + (size_t)heads[i] * ITEM_STRIDE);

        uintptr_t got1 = fa_test_tl_front_eval(src, down, 50, 1, 1, 1);
        uintptr_t got2 = fa_test_tl_front_eval(src, down, 50, 1, 0, 1);
        check(got1 == expect && got2 == expect, "target addr mismatch");
        check(memcmp(src, src_snap, LINE_SZ) == 0, "src mutated");
        check(memcmp(down, down_snap, LINE_SZ) == 0, "down mutated");
        check(memcmp(items, items_snap, sizeof(items)) == 0, "items mutated");
    }

    // 4. Invalid states -> bad_state
    fa_test_tl_front_reset();
    init_line(src, NULL, ITEM_CAP, 0, 1, 0, 0, 16, 50, 0);
    check(fa_test_tl_front_eval(src, down, 50, 1, 1, 1) == 0, "null data");
    init_line(src, items, 0, 0, 1, 0, 0, 16, 50, 0);
    check(fa_test_tl_front_eval(src, down, 50, 1, 1, 1) == 0, "zero cap");
    init_line(src, items, ITEM_CAP, ITEM_CAP, 1, 0, 0, 16, 50, 0);
    check(fa_test_tl_front_eval(src, down, 50, 1, 1, 1) == 0, "head>=cap");
    init_line(src, items, ITEM_CAP, 0, ITEM_CAP + 1, 0, 0, 16, 50, 0);
    check(fa_test_tl_front_eval(src, down, 50, 1, 1, 1) == 0, "size>cap");
    fa_test_tl_front_stats(st);
    check(st[0] == 4 && st[3] == 4 && st[4] == 0, "bad_state stats");

    // 5. Telemetry breakdown
    fa_test_tl_front_reset();
    init_line(src, items, ITEM_CAP, 2, 1, 10, 0, 16, 77, 0);
    // down_already + depth_cap + down_speed0 + down_blocked_pre (10+54==64)
    init_line(down, items, ITEM_CAP, 0, 1, 0, 54, 0, 77, 0);
    check(fa_test_tl_front_eval(src, down, 77, 0x3e8U, 0, 1) != 0, "telemetry 1");
    // boundary: 10+55==65 (not blocked), different tick, speed>0, depth<=0x3e7
    init_line(down, items, ITEM_CAP, 0, 1, 0, 55, 16, 76, 0);
    check(fa_test_tl_front_eval(src, down, 77, 0x3e7U, 0, 1) != 0, "telemetry 2");
    // side_conn (out_dist != 0) does not count down_blocked_pre
    init_line(src, items, ITEM_CAP, 2, 1, 10, 0, 16, 77, 1);
    init_line(down, items, ITEM_CAP, 0, 1, 0, 10, 16, 76, 0);
    check(fa_test_tl_front_eval(src, down, 77, 1U, 0, 1) != 0, "telemetry 3");
    // same_line
    init_line(src, items, ITEM_CAP, 2, 1, 10, 0, 16, 77, 0);
    check(fa_test_tl_front_eval(src, src, 77, 1U, 0, 1) != 0, "telemetry 4");
    fa_test_tl_front_stats(st);
    check(st[0] == 4 && st[4] == 4, "tel calls/prefetched");
    check(st[5] == 2, "down_already");
    check(st[6] == 1, "depth_cap");
    check(st[7] == 1, "down_speed0");
    check(st[8] == 2, "down_blocked_pre");
    check(st[9] == 1, "side_conn");
    check(st[10] == 1, "same_line");

    // 6. Multi-threaded TSan test (4 threads x 10,000)
    fa_test_tl_front_reset();
    init_line(src, items, ITEM_CAP, 3, 2, 2, 0, 16, 100, 0);
    init_line(down, items, ITEM_CAP, 0, 1, 0, 80, 16, 99, 0);
    WorkerArg wa = { src, down, 1, 10000 };
    pthread_t th[4];
    for (int i = 0; i < 4; i++)
        check(pthread_create(&th[i], NULL, worker_fn, &wa) == 0, "pthread_create");
    for (int i = 0; i < 4; i++)
        check(pthread_join(th[i], NULL) == 0, "pthread_join");
    fa_test_tl_front_stats(st);
    check(st[0] == 40000 && st[4] == 40000 && st[3] == 0, "mt stats exact");

    printf("tl_front ok\n");
    return 0;
}
