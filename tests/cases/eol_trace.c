#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FA_TEST_HOOK __attribute__((weak))
#include "fa_test_api.h"

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

typedef struct Node {
    struct Node *next;
    struct Node *prev;
} Node;

static inline uint8_t *node_to_ent(Node *n) {
    return (uint8_t *)n - 0xb8;
}

static inline Node *ent_to_node(uint8_t *e) {
    return (Node *)(e + 0xb8);
}

static uint32_t g_visit_count;
static uint32_t g_visit_ids[4096];
static Node    *g_sent;
static void   **g_iter_ptr;
static int      g_remove_next2;
static int      g_append_tail;
static uint8_t *g_tail_ent;
static int      g_recurse_once;
static uint32_t g_inner_count;

static void noop_upd(void *ent_p) {
    uint8_t *e = (uint8_t *)ent_p;
    uint32_t id = *(uint32_t *)(e + 0x248);
    if (g_visit_count < 4096U) g_visit_ids[g_visit_count] = id;
    g_visit_count++;

    if (g_remove_next2 && id == 2U) {
        g_remove_next2 = 0;
        Node *n1 = (Node *)(*g_iter_ptr);
        if (n1 != g_sent) {
            Node *n2 = n1->next;
            if (n2 != g_sent) {
                Node *n3 = n2->next;
                *g_iter_ptr = n3;
                free(node_to_ent(n1));
                free(node_to_ent(n2));
            }
        }
    }

    if (g_append_tail && id == 3U && g_tail_ent) {
        g_append_tail = 0;
        Node *tn = ent_to_node(g_tail_ent);
        Node *cur_tail = g_sent->prev;
        tn->next = g_sent;
        tn->prev = cur_tail;
        cur_tail->next = tn;
        g_sent->prev = tn;
        if (*g_iter_ptr == g_sent) *g_iter_ptr = tn;
    }

    if (g_recurse_once && id == 1U) {
        g_recurse_once = 0;
        Node isent;
        isent.next = &isent;
        isent.prev = &isent;
        void *iiter = NULL;
        uint8_t *ie = (uint8_t *)calloc(1, 0x2c0);
        Node *in = ent_to_node(ie);
        in->next = &isent;
        in->prev = &isent;
        isent.next = in;
        isent.prev = in;
        g_inner_count = fa_test_eol_trace_run(&isent, &iiter, noop_upd, 1, 1);
        free(ie);
    }
}

static uint8_t **make_list(Node *sent, int n, uint8_t **out_es, int external_es) {
    sent->next = sent;
    sent->prev = sent;
    uint8_t **ents = (uint8_t **)calloc((size_t)(n ? n : 1), sizeof(uint8_t *));
    CHECK(ents != NULL);
    for (int i = 0; i < n; i++) {
        uint8_t *e = (uint8_t *)calloc(1, 0x2c0);
        CHECK(e != NULL);
        *(uint32_t *)(e + 0x248) = (uint32_t)i;
        uint8_t *es = out_es ? out_es[i] : NULL;
        if (es) *(uint8_t **)(e + 0x258) = es;
        else if (external_es) *(uint8_t **)(e + 0x258) = (uint8_t *)0x12345678ULL;
        ents[i] = e;
        Node *nd = ent_to_node(e);
        Node *tail = sent->prev;
        nd->next = sent;
        nd->prev = tail;
        tail->next = nd;
        sent->prev = nd;
    }
    return ents;
}

static void free_list_ents(uint8_t **ents, int n) {
    for (int i = 0; i < n; i++) free(ents[i]);
    free(ents);
}

static void test_empty_and_tiny(void) {
    fa_test_eol_trace_reset();
    Node sent;
    sent.next = &sent;
    sent.prev = &sent;
    void *iter = NULL;
    g_visit_count = 0;
    CHECK(fa_test_eol_trace_run(&sent, &iter, noop_upd, 1, 1) == 0U);
    CHECK(iter == &sent);
    CHECK(g_visit_count == 0U);

    uint8_t **ents = make_list(&sent, 4, NULL, 0);
    g_visit_count = 0;
    CHECK(fa_test_eol_trace_run(&sent, &iter, noop_upd, 1, 1) == 4U);
    CHECK(g_visit_count == 4U);
    g_visit_count = 0;
    CHECK(fa_test_eol_trace_run(&sent, &iter, noop_upd, 1, 1) == 4U);
    CHECK(g_visit_count == 4U);
    free_list_ents(ents, 4);
}

static void test_stable_modes(void) {
    enum { N = 256 };
    Node sent;
    uint8_t **es = (uint8_t **)calloc(N, sizeof(uint8_t *));
    for (int i = 0; i < N; i++) es[i] = (uint8_t *)calloc(1, 0x30);
    uint8_t **ents = make_list(&sent, N, es, 0);

    for (int mode = 1; mode <= 5; mode++) {
        fa_test_eol_trace_reset();
        void *iter = NULL;
        // Pass 1 records
        g_visit_count = 0;
        CHECK(fa_test_eol_trace_run(&sent, &iter, noop_upd, mode, 1) == N);
        CHECK(g_visit_count == N);
        // Pass 2 hits exact
        g_visit_count = 0;
        CHECK(fa_test_eol_trace_run(&sent, &iter, noop_upd, mode, 1) == N);
        CHECK(g_visit_count == N);
        for (uint32_t i = 0; i < N; i++) CHECK(g_visit_ids[i] == i);

        uint64_t st[20];
        fa_test_eol_trace_get_stats(st);
        CHECK(st[6] == N); // hit_exact == N
        CHECK(st[2] == 0); // reverted == 0
        if (mode != 2) {
            CHECK(st[11] > 0); // pf_body > 0
            CHECK(st[12] > 0); // pf_es > 0
        }
    }

    free_list_ents(ents, N);
    for (int i = 0; i < N; i++) free(es[i]);
    free(es);
}

static void test_callbacks_and_mutations(void) {
    // Callback removes next two nodes
    fa_test_eol_trace_reset();
    Node sent;
    uint8_t **ents = make_list(&sent, 16, NULL, 0);
    void *iter = NULL;
    CHECK(fa_test_eol_trace_run(&sent, &iter, noop_upd, 1, 1) == 16U);

    g_sent = &sent;
    g_iter_ptr = &iter;
    g_remove_next2 = 1;
    g_visit_count = 0;
    CHECK(fa_test_eol_trace_run(&sent, &iter, noop_upd, 1, 1) == 14U);
    CHECK(g_visit_count == 14U);
    CHECK(g_visit_ids[2] == 2U && g_visit_ids[3] == 5U);
    // Free remaining 14 nodes
    for (int i = 0; i < 16; i++) {
        if (i != 3 && i != 4) free(ents[i]);
    }
    free(ents);

    // Callback appends new node at tail mid-pass
    fa_test_eol_trace_reset();
    ents = make_list(&sent, 6, NULL, 0);
    g_tail_ent = (uint8_t *)calloc(1, 0x2c0);
    *(uint32_t *)(g_tail_ent + 0x248) = 99U;
    g_sent = &sent;
    g_iter_ptr = &iter;
    g_append_tail = 1;
    g_visit_count = 0;
    CHECK(fa_test_eol_trace_run(&sent, &iter, noop_upd, 1, 1) == 7U);
    CHECK(g_visit_ids[6] == 99U);
    free(g_tail_ent);
    g_tail_ent = NULL;
    free_list_ents(ents, 6);
}

static void test_churn_and_cooldown(void) {
    enum { N = 128 };
    Node sent;
    uint8_t **ents = make_list(&sent, N, NULL, 0);
    void *iter = NULL;

    fa_test_eol_trace_reset();
    CHECK(fa_test_eol_trace_run(&sent, &iter, noop_upd, 5, 1) == N);

    // Reverse the entire list order to force guard revert
    for (int pass = 0; pass < 3; pass++) {
        sent.next = sent.prev = &sent;
        for (int i = 0; i < N; i++) {
            int idx = (pass & 1) ? i : (N - 1 - i);
            Node *nd = ent_to_node(ents[idx]);
            Node *tail = sent.prev;
            nd->next = &sent;
            nd->prev = tail;
            tail->next = nd;
            sent.prev = nd;
        }
        CHECK(fa_test_eol_trace_run(&sent, &iter, noop_upd, 5, 1) == N);
    }

    uint64_t st[20];
    fa_test_eol_trace_get_stats(st);
    CHECK(st[2] >= 2U); // reverted_passes >= 2
    CHECK(st[3] >= 1U); // cool_passes >= 1
    free_list_ents(ents, N);
}

static void test_invalidations_and_overflow(void) {
    FaTestInfo info;
    fa_test_info(&info);
    // Bounds & overflow validation checks
    CHECK(fa_test_eol_trace_validate_off(UINT64_MAX, 0x2c0U) == 0);
    CHECK(fa_test_eol_trace_validate_off(info.pool_size, 0x2c0U) == 0);
    CHECK(fa_test_eol_trace_validate_off(info.pool_size - 0x100U, 0x2c0U) == 0);

    // Identity change, owner gen bump, skipped epoch, reentrancy
    fa_test_eol_trace_reset();
    Node sentA, sentB;
    uint8_t **entsA = make_list(&sentA, 16, NULL, 1);
    uint8_t **entsB = make_list(&sentB, 16, NULL, 0);
    void *iter1 = NULL, *iter2 = NULL;
    CHECK(fa_test_eol_trace_run(&sentA, &iter1, noop_upd, 1, 1) == 16U);
    CHECK(fa_test_eol_trace_run(&sentB, &iter2, noop_upd, 1, 1) == 16U);
    // Identity change on A
    CHECK(fa_test_eol_trace_run(&sentA, &iter2, noop_upd, 1, 1) == 16U);
    // Reentrancy test
    g_recurse_once = 1;
    g_inner_count = 0;
    CHECK(fa_test_eol_trace_run(&sentA, &iter2, noop_upd, 1, 1) == 17U || g_inner_count == 1U);
    CHECK(g_inner_count == 1U);
    // Bump gen
    fa_test_eol_trace_bump_gen();
    CHECK(fa_test_eol_trace_run(&sentB, &iter2, noop_upd, 1, 1) == 16U);

    uint64_t st[20];
    fa_test_eol_trace_get_stats(st);
    CHECK(st[14] > 0U); // ext_es > 0
    CHECK(st[16] >= 1U); // inval_gen >= 1
    CHECK(st[17] >= 1U); // inval_ident >= 1
    CHECK(st[19] >= 1U); // reentrant >= 1

    free_list_ents(entsA, 16);
    free_list_ents(entsB, 16);

    // Overflow & growth (3000 > EOL_TRACE_INIT_CAP = 2048)
    fa_test_eol_trace_reset();
    Node sentO;
    uint8_t **entsO = make_list(&sentO, 3000, NULL, 0);
    void *iterO = NULL;
    CHECK(fa_test_eol_trace_run(&sentO, &iterO, noop_upd, 1, 1) == 3000U); // ovf + grow to 4096
    CHECK(fa_test_eol_trace_run(&sentO, &iterO, noop_upd, 1, 1) == 3000U); // record 3000
    CHECK(fa_test_eol_trace_run(&sentO, &iterO, noop_upd, 1, 1) == 3000U); // hit 3000
    fa_test_eol_trace_get_stats(st);
    CHECK(st[15] >= 1U); // overflows >= 1
    CHECK(st[6] == 3000U); // hit_exact == 3000
    free_list_ents(entsO, 3000);
}

int main(void) {
    CHECK(fa_test_eol_trace_run != NULL);
    test_empty_and_tiny();
    test_stable_modes();
    test_callbacks_and_mutations();
    test_churn_and_cooldown();
    test_invalidations_and_overflow();
    CHECK(fa_test_check_heap() == 0);
    printf("PASS eol_trace\n");
    return 0;
}
