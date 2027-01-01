// FA_HUB_COUNTS: totals taken from the requester of a platform hub equal a walk
// over its slots, and anything unusual goes to the native walk.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define FA_TEST_HOOK __attribute__((weak))
#include "fa_test_api.h"

typedef struct { uint16_t item; uint8_t quality, pad; uint32_t count; } Pair;
typedef struct { Pair *first, *last, *end; } Map;
typedef struct { uint32_t count; uint16_t item; uint8_t quality, pad; uint8_t rest[16]; } Slot;

static uint8_t hub[0x300], req[0x200], prototype[0x400];
static Slot main_slots[3000], trash[40];
static uintptr_t vtable[0x400 / 8];
static const uint8_t *reads[2];
static unsigned long natives;
static uint8_t item[0x408];
static const uint8_t *items[31];
static const uint8_t **item_list[] = { items, items + 31, items + 31 };

static uint32_t key(const Pair *p) { return (uint32_t)p->item << 8 | p->quality; }

static uint32_t *subscript(void *m, const void *k) {
    Map *map = m;
    Pair want = *(const Pair *)k;
    size_t n = (size_t)(map->last - map->first), i = 0;
    while (i < n && key(&map->first[i]) < key(&want)) i++;
    if (i < n && key(&map->first[i]) == key(&want)) return &map->first[i].count;
    if (map->last == map->end) {
        size_t cap = n ? n * 2 : 1;
        map->first = realloc(map->first, cap * sizeof(Pair));
        map->end = map->first + cap;
    }
    memmove(map->first + i + 1, map->first + i, (n - i) * sizeof(Pair));
    map->first[i] = (Pair){ want.item, want.quality, 0, 0 };
    map->last = map->first + n + 1;
    return &map->first[i].count;
}

static void sum_slots(const uint8_t *at, uint16_t n, void *map) {
    const Slot *s = (const Slot *)at;
    for (unsigned i = 0; i < n; i++) {
        if (s[i].item) *subscript(map, &(Pair){ s[i].item, s[i].quality, 0, 0 }) += s[i].count;
    }
}

static void native(const uint8_t *entity, void *map, uint32_t external) {
    natives++;
    for (unsigned at = 0xb8; at <= (external ? 0xe0U : 0xb8U); at += 0x28) {
        sum_slots(*(const uint8_t *const *)(entity + at + 8), *(const uint16_t *)(entity + at + 0x16), map);
    }
}

static void put_ptr(uint8_t *at, const void *p) { memcpy(at, &p, sizeof(p)); }

static void fail(const char *what) {
    printf("FAIL hub_counts: %s\n", what);
    exit(1);
}

static int same(const Map *a, const Map *b) {
    size_t n = (size_t)(a->last - a->first);
    if (n != (size_t)(b->last - b->first)) return 0;
    for (size_t i = 0; i < n; i++) {
        if (key(&a->first[i]) != key(&b->first[i]) || a->first[i].count != b->first[i].count) return 0;
    }
    return 1;
}

static int run(int mode, uint32_t external, Map *map) {
    return fa_test_hub_counts(mode, hub, map, external, 0x1234, item_list, native, sum_slots, subscript);
}

static void wrapped_count(Map *totals) {
    // Eight full stacks sum to 2^32. The native map retains that key, but
    // another quality that was removed from the inventory must stay absent.
    uint32_t limit = 1U << 29;
    uint16_t n = 8, t = 1;
    memcpy(item + 0x404, &limit, sizeof(limit));
    memcpy(hub + 0xb8 + 0x16, &n, sizeof(n));
    memcpy(hub + 0xe0 + 0x16, &t, sizeof(t));
    for (unsigned i = 0; i < n; i++) main_slots[i] = (Slot){ limit, 2, 1, 0, { 0 } };
    trash[0] = (Slot){ 7, 3, 0, 0, { 0 } };
    totals->last = totals->first;
    *subscript(totals, &(Pair){ 2, 0, 0, 0 }) = 0;
    *subscript(totals, &(Pair){ 2, 1, 0, 0 }) = 0;
    for (int mode = 1; mode <= 2; mode++) {
        for (unsigned external = 0; external <= 1; external++) {
            Map m = { 0, 0, 0 };
            natives = 0;
            int rc = run(mode, external, &m);
            if (m.last - m.first != 1 + external || key(m.first) != 0x201 || m.first->count ||
                (external && (key(m.first + 1) != 0x300 || m.first[1].count != 7)))
                fail("wrapped zero missing or stale quality retained");
            if (rc != 0 || natives != 1) fail("ambiguous zero must use native counts");
            free(m.first);
        }
    }
}

int main(void) {
    uint32_t limit = 200;
    memcpy(item + 0x404, &limit, sizeof(limit));
    for (size_t i = 1; i < 31; i++) items[i] = item;
    Map *totals = (Map *)(req + 0x1a0);
    vtable[0x350 / 8] = 0x1234;
    put_ptr(hub, vtable);
    put_ptr(hub + 0x48, prototype);
    prototype[0x329] = 0x20;
    put_ptr(hub + 0xb8 + 8, main_slots);
    put_ptr(hub + 0xe0 + 8, trash);
    put_ptr(hub + 0x1b8, req);
    put_ptr(req + 0x40, hub);
    put_ptr(req + 0x120, reads);
    put_ptr(req + 0x128, reads + 1);
    req[0x168] = 3;
    reads[0] = hub + 0xb8;
    srand(7);
    Map kept = { 0, 0, 0 };
    for (int round = 0; round < 2000; round++) {
        uint16_t n = (uint16_t)(rand() % 3000), t = (uint16_t)(round % 3 ? 0 : rand() % 40);
        memcpy(hub + 0xb8 + 0x16, &n, 2);
        memcpy(hub + 0xe0 + 0x16, &t, 2);
        int kinds = 1 + rand() % 30;
        for (unsigned i = 0; i < n + (unsigned)t; i++) {
            Slot *s = i < n ? &main_slots[i] : &trash[i - n];
            *s = (Slot){ 0 };
            if (rand() % 3) *s = (Slot){ 1U + (uint32_t)rand() % 200U, (uint16_t)(1 + rand() % kinds), (uint8_t)(rand() % 5), 0, { 0 } };
        }
        // Items seen before stay in the list of the requester with a count of zero
        for (Pair *p = totals->first; p != totals->last; p++) p->count = 0;
        sum_slots((const uint8_t *)main_slots, n, totals);
        for (uint32_t external = 0; external < 2; external++) {
            Map want = { 0, 0, 0 }, got = { 0, 0, 0 }, shadow = { 0, 0, 0 };
            native(hub, &want, external);
            natives = 0;
            kept.last = kept.first;
            if (run(1, external, &got) != 1 || run(1, external, &kept) != 1 || natives) fail("totals not used");
            if (!same(&want, &got) || !same(&want, &kept)) fail("totals differ from the slots");
            if (run(2, external, &shadow) != 1 || natives != 1 || !same(&want, &shadow)) fail("shadow");
            free(want.first); free(got.first); free(shadow.first);
        }
    }
    // Every reason to use the native walk
    struct { uint8_t *at; uint8_t value; const char *what; } odd[] = {
        { req + 0x168, 5, "mode" }, { hub + 0x6f, 0x40, "flag" }, { req + 0x40, 1, "owner" },
        { req + 0x138, 1, "cursor" }, { req + 0x128, 1, "inventories" }, { (uint8_t *)reads, 1, "inventory" },
        { (uint8_t *)&vtable[0x350 / 8], 1, "entity" }, { prototype + 0x329, 0, "deconstructable" },
    };
    for (size_t i = 0; i < sizeof(odd) / sizeof(odd[0]); i++) {
        Map m = { 0, 0, 0 };
        uint8_t old = *odd[i].at;
        *odd[i].at = odd[i].at == req + 0x128 ? (uint8_t)(old + 8) : odd[i].value;
        natives = 0;
        if (run(1, 0, &m) != 0 || natives != 1) fail(odd[i].what);
        *odd[i].at = old;
        free(m.first);
    }
    Map used = { 0, 0, 0 };
    *subscript(&used, &(Pair){ 9, 0, 0, 0 }) = 1;
    if (run(1, 0, &used) != 0) fail("list in use");
    put_ptr(hub + 0x1b8, NULL);
    used.last = used.first;
    if (run(1, 0, &used) != 0) fail("no requester");
    put_ptr(hub + 0x1b8, req);
    if (totals->first == totals->last) fail("nothing tested");
    totals->first->count++;
    used.last = used.first;
    if (run(2, 0, &used) != -1) fail("shadow misses a wrong total");
    // Missing prototype information cannot prove a zero is safe to omit.
    totals->first->count = 0;
    items[totals->first->item] = NULL;
    used.last = used.first;
    if (run(1, 0, &used) != 0) fail("missing item prototype");
    items[totals->first->item] = item;
    wrapped_count(totals);
    printf("hub_counts ok\n");
    return 0;
}
