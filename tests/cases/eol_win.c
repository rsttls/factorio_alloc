#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int (*decode_ins_fn)(const uint8_t *code, size_t len, uint32_t out7[7], uint8_t *out_fail);
typedef uint32_t (*win_walk_fn)(int mode, void *sent, void **iter_ptr, void (*upd_fn)(void *));

#define NODE_OFF 0xb8U
#define ENT_SZ   704U
#define MAX_N    32

typedef struct {
    void *next;
    void *prev;
} Node;

static uint8_t ents[MAX_N][ENT_SZ] __attribute__((aligned(64)));
static Node sent;
static void *g_iter;
static int visited[MAX_N];
static int n_visited;
static int g_scenario;

static int id_of(const uint8_t *e) {
    uintptr_t a = (uintptr_t)e;
    uintptr_t b = (uintptr_t)ents;
    if (a < b || a >= b + sizeof(ents)) return -1;
    return (int)((a - b) / ENT_SZ);
}

static void list_reset(int count) {
    memset(ents, 0, sizeof(ents));
    memset(visited, 0, sizeof(visited));
    n_visited = 0;
    sent.next = (count > 0) ? (void *)(ents[0] + NODE_OFF) : (void *)&sent;
    sent.prev = (count > 0) ? (void *)(ents[count - 1] + NODE_OFF) : (void *)&sent;
    for (int i = 0; i < count; i++) {
        Node *n = (Node *)(ents[i] + NODE_OFF);
        n->next = (i + 1 < count) ? (void *)(ents[i + 1] + NODE_OFF) : (void *)&sent;
        n->prev = (i > 0) ? (void *)(ents[i - 1] + NODE_OFF) : (void *)&sent;
        // Set flags so state-gated paths exercise both pickup and drop
        *(uint16_t *)(ents[i] + 0x1c4U) = (i & 1) ? 0x04U : 0x00U;
        *(uint32_t *)(ents[i] + 0x150U) = 0U;
        *(uint8_t  *)(ents[i] + 0x21aU) = 1U;
    }
}

static void unlink_node(Node *n) {
    Node *p = (Node *)n->prev;
    Node *nx = (Node *)n->next;
    if (p) p->next = nx;
    if (nx) nx->prev = p;
    if (g_iter == n) g_iter = nx;
    n->next = NULL;
    n->prev = NULL;
}

static void mock_upd(void *ent) {
    int id = id_of((const uint8_t *)ent);
    if (id < 0 || n_visited >= MAX_N) {
        fprintf(stderr, "FAIL bad entity pointer or overflow in mock_upd (id=%d)\n", id);
        exit(1);
    }
    visited[n_visited++] = id;
    if (g_scenario == 1 && id == 3) {
        unlink_node((Node *)(ents[3] + NODE_OFF));
    } else if (g_scenario == 2 && id == 2) {
        unlink_node((Node *)(ents[3] + NODE_OFF));
    } else if (g_scenario == 3 && id == 1) {
        unlink_node((Node *)(ents[4] + NODE_OFF));
    } else if (g_scenario == 4 && id == 13) {
        // Append node 16 at tail before sent
        Node *tail = (Node *)sent.prev;
        Node *x = (Node *)(ents[16] + NODE_OFF);
        x->prev = tail;
        x->next = &sent;
        tail->next = x;
        sent.prev = x;
    }
}

static void check_decode(decode_ins_fn fn) {
    uint8_t fake[0x200];
    memset(fake, 0x90, sizeof(fake));
    // f6 87 c4 01 00 00 40
    size_t p = 0x17;
    uint32_t d;
    fake[p++] = 0xf6; fake[p++] = 0x87; d = 0x1c4U; memcpy(fake + p, &d, 4); p += 4; fake[p++] = 0x40;
    // drop: 48 8b 83 d0 01 00 00
    p = 0x7a;
    fake[p++] = 0x48; fake[p++] = 0x8b; fake[p++] = 0x83; d = 0x1d0U; memcpy(fake + p, &d, 4); p += 4;
    // movzwl 0x1c4(%rbx), %eax; test $0x4, %al; movzbl 0x21a(%rbx), %ecx; cmp %ecx, 0x150(%rbx); mov 0x260(%rbx), %rcx
    p = 0x90;
    fake[p++] = 0x0f; fake[p++] = 0xb7; fake[p++] = 0x83; d = 0x1c4U; memcpy(fake + p, &d, 4); p += 4;
    fake[p++] = 0xa8; fake[p++] = 0x04;
    fake[p++] = 0x0f; fake[p++] = 0xb6; fake[p++] = 0x8b; d = 0x21aU; memcpy(fake + p, &d, 4); p += 4;
    fake[p++] = 0x39; fake[p++] = 0x8b; d = 0x150U; memcpy(fake + p, &d, 4); p += 4;
    fake[p++] = 0x48; fake[p++] = 0x8b; fake[p++] = 0x8b; d = 0x260U; memcpy(fake + p, &d, 4); p += 4;
    // es: 4c 8b b3 58 02 00 00
    p = 0x120;
    fake[p++] = 0x4c; fake[p++] = 0x8b; fake[p++] = 0xb3; d = 0x258U; memcpy(fake + p, &d, 4); p += 4;
    // pickup: 48 83 bb 98 01 00 00 00
    p = 0x150;
    fake[p++] = 0x48; fake[p++] = 0x83; fake[p++] = 0xbb; d = 0x198U; memcpy(fake + p, &d, 4); p += 4; fake[p++] = 0x00;

    uint32_t out7[7] = {0};
    uint8_t fail = 99;
    if (!fn(fake, sizeof(fake), out7, &fail) || fail != 0) {
        fprintf(stderr, "FAIL decode synthetic fail=%u\n", (unsigned)fail);
        exit(1);
    }
    if (out7[0] != 0x1c4U || out7[1] != 0x150U || out7[2] != 0x21aU ||
        out7[3] != 0x198U || out7[4] != 0x1d0U || out7[5] != 0x258U || out7[6] != 0x260U) {
        fprintf(stderr, "FAIL decode synthetic offsets mismatch\n");
        exit(1);
    }
    // Truncated must fail
    if (fn(fake, 0x40U, out7, &fail) != 0 || fail == 0) {
        fprintf(stderr, "FAIL decode truncated should fail\n");
        exit(1);
    }
}

int main(void) {
    decode_ins_fn dec = (decode_ins_fn)dlsym(RTLD_DEFAULT, "fa_test_decode_ins_state");
    win_walk_fn walk  = (win_walk_fn)dlsym(RTLD_DEFAULT, "fa_test_eol_win_walk");
    if (!dec || !walk) {
        fprintf(stderr, "FAIL missing test hooks (dec=%p walk=%p)\n", (void *)dec, (void *)walk);
        return 1;
    }

    check_decode(dec);

    int modes[5] = { 1, 2, 3, 4, 7 };
    for (int mi = 0; mi < 5; mi++) {
        int m = modes[mi];
        // Normal 16-node walk
        g_scenario = 0;
        list_reset(16);
        uint32_t c = walk(m, &sent, &g_iter, mock_upd);
        if (c != 16U || n_visited != 16) {
            fprintf(stderr, "FAIL mode %d normal count=%u n_visited=%d\n", m, c, n_visited);
            return 1;
        }
        for (int i = 0; i < 16; i++) {
            if (visited[i] != i) {
                fprintf(stderr, "FAIL mode %d normal order at %d got %d\n", m, i, visited[i]);
                return 1;
            }
        }
        // Self unlink (node 3)
        g_scenario = 1;
        list_reset(16);
        c = walk(m, &sent, &g_iter, mock_upd);
        if (c != 16U) { fprintf(stderr, "FAIL mode %d self-unlink c=%u\n", m, c); return 1; }
        // Lookahead n1 unlink (node 3 unlinked during node 2)
        g_scenario = 2;
        list_reset(16);
        c = walk(m, &sent, &g_iter, mock_upd);
        if (c != 15U) { fprintf(stderr, "FAIL mode %d n1-unlink c=%u\n", m, c); return 1; }
        // Lookahead n3 unlink (node 4 unlinked during node 1)
        g_scenario = 3;
        list_reset(16);
        c = walk(m, &sent, &g_iter, mock_upd);
        if (c != 15U) { fprintf(stderr, "FAIL mode %d n3-unlink c=%u\n", m, c); return 1; }
        // Tail append (node 16 appended during node 13)
        g_scenario = 4;
        list_reset(16);
        c = walk(m, &sent, &g_iter, mock_upd);
        if (c != 17U || visited[16] != 16) {
            fprintf(stderr, "FAIL mode %d tail-append c=%u last=%d\n", m, c, visited[16]);
            return 1;
        }
    }

    printf("PASS eol_win\n");
    return 0;
}
