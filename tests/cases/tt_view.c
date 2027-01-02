#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FA_TEST_HOOK __attribute__((weak))
#include "fa_test_api.h"

typedef struct TtNode {
    struct TtNode *next;
    struct TtNode *prev;
    uintptr_t entity;
    uintptr_t pad;
} TtNode;

typedef struct {
    TtNode sentinel;
    TtNode *nodes;
    size_t len;
} TtList;

static void list_init(TtList *l, size_t len, uintptr_t seed) {
    l->len = len;
    l->nodes = len ? calloc(len, sizeof(TtNode)) : NULL;
    if (len == 0) {
        l->sentinel.next = &l->sentinel;
        l->sentinel.prev = &l->sentinel;
        return;
    }
    l->sentinel.next = &l->nodes[0];
    l->sentinel.prev = &l->nodes[len - 1];
    for (size_t i = 0; i < len; i++) {
        l->nodes[i].prev = (i == 0) ? &l->sentinel : &l->nodes[i - 1];
        l->nodes[i].next = (i + 1 == len) ? &l->sentinel : &l->nodes[i + 1];
        l->nodes[i].entity = seed + i * 0x100ULL;
    }
}

static void list_free(TtList *l) {
    free(l->nodes);
    l->nodes = NULL;
    l->len = 0;
}

static void check_ents(const TtList *l, const uintptr_t *got, size_t n) {
    assert(n == l->len);
    for (size_t i = 0; i < n; i++) {
        assert(got[i] == l->nodes[i].entity);
    }
}

static void test_basic_and_edges(void) {
    unsigned long st[16];
    uintptr_t buf[4100];
    TtList empty, single, l2, l3, l4, l15, l16, l100, l4096, l4097;

    list_init(&empty, 0, 0x1000);
    list_init(&single, 1, 0x2000);
    list_init(&l2, 2, 0x3000);
    list_init(&l3, 3, 0x4000);
    list_init(&l4, 4, 0x5000);
    list_init(&l15, 15, 0x6000);
    list_init(&l16, 16, 0x7000);
    list_init(&l100, 100, 0x8000);
    list_init(&l4096, 4096, 0x9000);
    list_init(&l4097, 4097, 0xa000);

    fa_test_tt_view_reset();

    // Outside batch -> fallback
    int n = fa_test_tt_view_lookup(3, &l2.sentinel, l2.sentinel.next, buf, 4100);
    assert(n == -1);
    fa_test_tt_view_stats(st);
    assert(st[1] == 1); // outside

    fa_test_tt_view_prepare();

    // Empty and singleton -> fallback
    assert(fa_test_tt_view_lookup(3, &empty.sentinel, empty.sentinel.next, buf, 4100) == -1);
    assert(fa_test_tt_view_lookup(3, &single.sentinel, single.sentinel.next, buf, 4100) == -1);
    fa_test_tt_view_stats(st);
    assert(st[2] == 1); // singleton
    assert(st[3] == 0); // builds

    // Multi-element lists: first builds, second hits with identical order
    TtList *lists[] = { &l2, &l3, &l4, &l15, &l16, &l100, &l4096 };
    for (size_t i = 0; i < sizeof(lists) / sizeof(lists[0]); i++) {
        TtList *l = lists[i];
        n = fa_test_tt_view_lookup(3, &l->sentinel, l->sentinel.next, buf, 4100);
        assert(n == (int)l->len);
        check_ents(l, buf, (size_t)n);

        memset(buf, 0, l->len * sizeof(uintptr_t));
        n = fa_test_tt_view_lookup(2, &l->sentinel, l->sentinel.next, buf, 4100);
        assert(n == (int)l->len);
        check_ents(l, buf, (size_t)n);
    }

    // Over cap (4097) -> fallback and marked skip
    assert(fa_test_tt_view_lookup(3, &l4097.sentinel, l4097.sentinel.next, buf, 4100) == -1);
    assert(fa_test_tt_view_lookup(3, &l4097.sentinel, l4097.sentinel.next, buf, 4100) == -1);

    fa_test_tt_view_stats(st);
    assert(st[3] == 7);  // builds
    assert(st[5] == 7);  // hits
    assert(st[8] == 2);  // skip_cap (build abort + hit skip)
    assert(st[14] == 7); // checked
    assert(st[15] == 0); // mism

    // Deliberate mid-batch mutation (testing shadow mismatch detection only)
    l3.nodes[1].entity ^= 0xdeadbeefULL;
    assert(fa_test_tt_view_lookup(2, &l3.sentinel, l3.sentinel.next, buf, 4100) == -1);
    fa_test_tt_view_stats(st);
    assert(st[15] == 1); // mism incremented

    // finish() discards cache; next batch sees new list state with mism unchanged
    fa_test_tt_view_finish();
    fa_test_tt_view_prepare();
    n = fa_test_tt_view_lookup(2, &l3.sentinel, l3.sentinel.next, buf, 4100);
    assert(n == 3);
    check_ents(&l3, buf, 3);
    fa_test_tt_view_stats(st);
    assert(st[15] == 1); // still 1 (no new mismatch)

    fa_test_tt_view_finish();

    // After finish, calls are outside batch again
    assert(fa_test_tt_view_lookup(1, &l2.sentinel, l2.sentinel.next, buf, 4100) == -1);

    list_free(&empty);
    list_free(&single);
    list_free(&l2);
    list_free(&l3);
    list_free(&l4);
    list_free(&l15);
    list_free(&l16);
    list_free(&l100);
    list_free(&l4096);
    list_free(&l4097);
}

typedef struct {
    int tid;
    int n_threads;
    int n_batches;
    TtList *pool;
    size_t pool_len;
    pthread_barrier_t *bar;
} ThreadCtx;

static void *worker_fn(void *arg) {
    ThreadCtx *ctx = (ThreadCtx *)arg;
    uintptr_t buf[64];
    for (int b = 0; b < ctx->n_batches; b++) {
        if (ctx->tid == 0) fa_test_tt_view_prepare();
        pthread_barrier_wait(ctx->bar);

        unsigned rng = (unsigned)(ctx->tid * 2654435761u + (unsigned)b * 40503u + 1u);
        for (int q = 0; q < 64; q++) {
            rng = rng * 1664525u + 1013904223u;
            size_t idx = (rng >> 8) % ctx->pool_len;
            TtList *l = &ctx->pool[idx];
            int mode = ((b & 1) == 0) ? 2 : 1;
            int n = fa_test_tt_view_lookup(mode, &l->sentinel, l->sentinel.next, buf, 64);
            if (n >= 0) check_ents(l, buf, (size_t)n);
        }

        pthread_barrier_wait(ctx->bar);
        if (ctx->tid == 0) fa_test_tt_view_finish();
        pthread_barrier_wait(ctx->bar);
    }
    return NULL;
}

static void test_multithreaded(void) {
    enum { N_THREADS = 4, N_BATCHES = 100, POOL_LEN = 64 };
    TtList pool[POOL_LEN];
    for (size_t i = 0; i < POOL_LEN; i++) {
        size_t len = (i % 16) + 2;
        list_init(&pool[i], len, 0x100000ULL + i * 0x10000ULL);
    }

    fa_test_tt_view_reset();
    pthread_barrier_t bar;
    pthread_barrier_init(&bar, NULL, N_THREADS);
    pthread_t th[N_THREADS];
    ThreadCtx ctx[N_THREADS];
    for (int i = 0; i < N_THREADS; i++) {
        ctx[i] = (ThreadCtx){ i, N_THREADS, N_BATCHES, pool, POOL_LEN, &bar };
        assert(pthread_create(&th[i], NULL, worker_fn, &ctx[i]) == 0);
    }
    for (int i = 0; i < N_THREADS; i++) pthread_join(th[i], NULL);
    pthread_barrier_destroy(&bar);

    unsigned long st[16];
    fa_test_tt_view_stats(st);
    assert(st[5] > 0);   // hits > 0
    assert(st[14] > 0);  // checked > 0
    assert(st[15] == 0); // mism == 0

    for (size_t i = 0; i < POOL_LEN; i++) list_free(&pool[i]);
}

int main(void) {
    if (!fa_test_tt_view_reset) {
        fprintf(stderr, "tt_view: test hooks missing\n");
        return 1;
    }
    test_basic_and_edges();
    test_multithreaded();
    printf("tt_view ok\n");
    return 0;
}
