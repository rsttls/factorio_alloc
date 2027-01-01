// FA_EOL_PRED: the predicted walk must visit exactly what the native loop
// visits, whatever the updates do to the list, and must stay synchronized.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define FA_TEST_HOOK __attribute__((weak))
#include "../lib/fa_test_api.h"

#define NODE_OFF 0xb8U
#define ENT_SZ   0x300U
#define MAX_N    6000
#define LISTS    1200 // more than the predictor has slots

typedef struct Node { struct Node *next, *prev; } Node;
typedef struct {
    uint8_t *ent[MAX_N];
    Node     sent;
    Node    *iter;
    int      visited[2 * MAX_N], n;
} World;

static World w[2]; // 0 = native loop, 1 = predictor
static World *cur_w;
static uint64_t tick, churn;

static Node *node(World *x, int id) { return (Node *)(x->ent[id] + NODE_OFF); }

static void unlink_id(World *x, int id) {
    Node *n = node(x, id);
    if (!n->next) return;
    if (x->iter == n) x->iter = n->next;
    n->prev->next = n->next;
    n->next->prev = n->prev;
    n->next = n->prev = NULL;
}

static void link_front(World *x, int id) {
    Node *n = node(x, id);
    if (n->next) return;
    n->next = x->sent.next;
    n->prev = &x->sent;
    n->next->prev = n;
    x->sent.next = n;
}

static uint64_t mix(uint64_t a) {
    a = (a ^ (a >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    a = (a ^ (a >> 27)) * UINT64_C(0x94d049bb133111eb);
    return a ^ (a >> 31);
}

// Depends on tick and entity only, so both worlds change in the same way
static void upd(void *ent) {
    World *x = cur_w;
    int id = (int)*(uint32_t *)ent;
    if (x->n >= 2 * MAX_N) { fprintf(stderr, "FAIL endless walk\n"); exit(1); }
    x->visited[x->n++] = id;
    uint64_t r = mix(tick * 1000003U + (uint64_t)id);
    if (r % 1000U >= churn) return;
    int other = (int)((r >> 20) % MAX_N);
    switch ((r >> 12) & 3U) {
    case 0: unlink_id(x, id); break;
    case 1: unlink_id(x, other); break;
    case 2: link_front(x, other); break;
    default: if (node(x, id)->next != &x->sent) unlink_id(x, (int)*(uint32_t *)((uint8_t *)node(x, id)->next - NODE_OFF)); break;
    }
}

static void native_walk(World *x) {
    Node *c = x->sent.next;
    x->iter = c;
    while (c != &x->sent) {
        x->iter = c->next;
        upd((uint8_t *)c - NODE_OFF);
        c = x->iter;
    }
}

static void reset(int n) {
    for (int k = 0; k < 2; k++) {
        w[k].sent.next = w[k].sent.prev = &w[k].sent;
        for (int i = 0; i < MAX_N; i++) node(&w[k], i)->next = node(&w[k], i)->prev = NULL;
        // Not in address order
        for (int i = 0; i < n; i++) link_front(&w[k], (int)((uint64_t)i * 2654435761U % MAX_N));
    }
}

static int compare(const char *what) {
    for (int k = 0; k < 2; k++) { cur_w = &w[k]; w[k].n = 0; if (!k) native_walk(&w[k]); else {
        uint32_t c = fa_test_eol_pred_walk(&w[k].sent, (void **)&w[k].iter, upd);
        if ((int)c != w[k].n) { fprintf(stderr, "FAIL %s: count %u visited %d\n", what, c, w[k].n); return 0; }
    } }
    if (w[0].n != w[1].n || memcmp(w[0].visited, w[1].visited, (size_t)w[0].n * sizeof(int))) {
        fprintf(stderr, "FAIL %s: tick %llu order differs, %d and %d visits\n", what, (unsigned long long)tick, w[0].n, w[1].n);
        return 0;
    }
    return 1;
}

static uint8_t research(void *ent) {
    upd(ent);
    return 0;
}

static int lab_schedule(void) {
    static uint8_t energy[128] = { [0x10] = 1 }; // no energy update
    static uint8_t progress[64];
    static uint8_t surface[256], map[512];       // a game in tick 0
    *(uint8_t **)(surface + 0xd0) = map;
    static const int sizes[] = { 0, 1, 15, 20, 20, 1, 20, 20 };
    World *x = &w[1];
    cur_w = x;
    for (size_t t = 0; t < sizeof(sizes) / sizeof(sizes[0]); t++) {
        reset(sizes[t]);
        for (Node *p = x->sent.next; p != &x->sent; p = p->next) {
            uint8_t *ent = (uint8_t *)p - NODE_OFF;
            *(uint8_t **)(ent + 0x70) = surface;
            *(uint8_t **)(ent + 0x1a0) = energy;
            *(uint8_t **)(ent + 0x108) = progress;
            *(uint8_t **)(ent + 0x110) = progress + sizeof(progress);
        }
        x->n = 0;
        uint64_t lists;
        uint32_t n = fa_test_eol_pred_lab(&x->sent, (void **)&x->iter, research, &lists);
        if (lists != (sizes[t] > 0) || n != (uint32_t)sizes[t] || x->n != sizes[t]) {
            fprintf(stderr, "FAIL lab pass %zu, lists sorted %lu, visits %u/%d\n", t + 1, (unsigned long)lists, n, x->n);
            return 0;
        }
    }
    return 1;
}

int main(void) {
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < MAX_N; i++) {
            if (!(w[k].ent[i] = calloc(1, ENT_SZ))) return 1;
            *(uint32_t *)w[k].ent[i] = (uint32_t)i;
        }

    if (!lab_schedule()) return 1;
    static const int sizes[] = { 0, 1, 2, 15, 16, 17, 64, 2047, 2048, 2049, MAX_N };
    static const int churns[] = { 0, 5, 50, 400 };
    for (size_t c = 0; c < sizeof(churns) / sizeof(churns[0]); c++) {
        churn = (uint64_t)churns[c];
        for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
            reset(sizes[s]);
            for (int t = 0; t < 40; t++, tick++) if (!compare("churn")) return 1;
        }
    }

    // With little churn nearly every visit must be predicted
    churn = 2;
    reset(MAX_N);
    for (int t = 0; t < 3; t++, tick++) if (!compare("warm up")) return 1;
    uint64_t v0, h0, v1, h1;
    fa_test_eol_pred_counts(&v0, &h0);
    for (int t = 0; t < 50; t++, tick++) if (!compare("sync")) return 1;
    fa_test_eol_pred_counts(&v1, &h1);
    if (v1 - v0 < 100000U || (h1 - h0) * 100U < (v1 - v0) * 95U) {
        fprintf(stderr, "FAIL only %llu of %llu visits synchronized\n",
                (unsigned long long)(h1 - h0), (unsigned long long)(v1 - v0));
        return 1;
    }

    // More lists than slots, the rest must still be walked
    churn = 0;
    static Node sents[LISTS];
    for (int l = 0; l < LISTS; l++) {
        World *x = &w[1];
        for (int i = 0; i < 20; i++) node(x, i)->next = NULL;
        for (int i = 0; i < 20; i++) {
            Node *n = node(x, i);
            n->next = i < 19 ? node(x, i + 1) : &sents[l];
            n->prev = i ? node(x, i - 1) : &sents[l];
        }
        sents[l].next = node(x, 0);
        sents[l].prev = node(x, 19);
        cur_w = x;
        for (int t = 0; t < 3; t++) {
            x->n = 0;
            if (fa_test_eol_pred_walk(&sents[l], (void **)&x->iter, upd) != 20U) { fprintf(stderr, "FAIL list %d\n", l); return 1; }
            for (int i = 0; i < 20; i++) if (x->visited[i] != i) { fprintf(stderr, "FAIL list %d order\n", l); return 1; }
        }
    }
    printf("eol_pred ok, %llu of %llu synchronized\n", (unsigned long long)(h1 - h0), (unsigned long long)(v1 - v0));
    return 0;
}
