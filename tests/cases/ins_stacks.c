// FA_INS_STACKS: the native stack loop of an inserter, modelled one stack at a
// time, must take up the same stacks in the same order when isk_skip passes
// over the others.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define FA_TEST_HOOK __attribute__((weak))
#include "../lib/fa_test_api.h"

#define MAX_N 400
typedef struct { uint32_t count; uint16_t id; uint8_t quality, size; const int *data; uint64_t rest; } Stack;
_Static_assert(sizeof(Stack) == 24, "ItemStack");

static int data[4] = { 0, 1, 1, 2 }; // items with data are equal when these are
static uint32_t rng = 4711;
static uint32_t rnd(uint32_t n) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng % n; }

// The loop of Inserter::update. Returns how many stacks were taken up
static size_t walk(const Stack *v, size_t n, uint16_t hand, uint8_t hand_quality, int fast, const Stack **taken) {
    uint8_t ins[0x200] = { 0 };
    memcpy(ins + 0x154, &hand, 2);
    ins[0x156] = hand_quality;
    const Stack *last = NULL, *s = v + n - 1;
    int64_t left = -(int64_t)(n * sizeof(Stack));
    size_t k = 0;
    for (;;) {
        if (fast) {
            const uint8_t *l = (const uint8_t *)last;
            int64_t now = fa_test_ins_stacks_skip((const uint8_t *)s, left, &l, ins);
            s -= (now - left) / (int64_t)sizeof(Stack);
            left = now;
            last = (const Stack *)(const void *)l;
            if (!left) return k;
        }
        if (s->id) {
            int same = last && last->id == s->id && last->quality == s->quality &&
                       (last->data ? s->data && *last->data == *s->data : !s->data);
            if (!same) {
                last = s;
                if (!hand || (hand == s->id && hand_quality == s->quality)) taken[k++] = s; // and rejected
            }
        }
        s--;
        left += (int64_t)sizeof(Stack);
        if (!left) return k;
    }
}

int main(void) {
    static Stack v[MAX_N];
    static const Stack *a[MAX_N], *b[MAX_N];
    size_t total = 0;
    for (int round = 0; round < 200000; round++) {
        size_t n = 1 + rnd(round % 3 ? 20 : MAX_N);
        uint32_t empty = rnd(101), run = 1 + rnd(12), kinds = 1 + rnd(4), with_data = rnd(4) ? 0 : 30;
        Stack cur = { 0 };
        for (size_t i = 0; i < n; i++) {
            if (!rnd(run)) {
                memset(&cur, 0, sizeof(cur));
                cur.quality = (uint8_t)rnd(2); // may be left over in an empty stack
                if (rnd(100) >= empty) cur.id = (uint16_t)(1 + rnd(kinds));
                if (cur.id && rnd(100) < with_data) cur.data = &data[rnd(4)];
            }
            v[i] = cur;
            v[i].count = rnd(200);
            v[i].size = (uint8_t)rnd(256);
            v[i].rest = rnd(1000);
        }
        uint16_t hand = (uint16_t)(rnd(2) ? 1 + rnd(kinds) : 0);
        uint8_t quality = (uint8_t)rnd(2);
        size_t na = walk(v, n, hand, quality, 0, a), nb = walk(v, n, hand, quality, 1, b);
        if (na != nb || memcmp(a, b, na * sizeof(a[0]))) {
            fprintf(stderr, "FAIL round %d: %zu stacks taken up, %zu expected\n", round, nb, na);
            return 1;
        }
        total += na;
    }
    if (total < 100000) { fprintf(stderr, "FAIL only %zu stacks\n", total); return 1; }
    printf("ins_stacks ok, %zu stacks\n", total);
    return 0;
}
