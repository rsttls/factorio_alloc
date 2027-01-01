#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <elf.h>
#include "fa_test_api.h"

typedef struct Node {
    struct Node *next;
    struct Node *prev;
} Node;

typedef struct {
    uint8_t  pad_pos[0x50];
    int32_t  px;
    int32_t  py;
    uint8_t  pad_un[0xa0 - 0x58];
    uint64_t unit_num;
    uint8_t  pad_hook[0xb8 - 0xa8];
    Node     hook;
    uint8_t  pad_tgt[0x198 - 0xc8];
    void    *pickup;
    uint8_t  pad_drop[0x1d0 - 0x1a0];
    void    *drop;
} FakeEnt;

static int verify_ring(Node *sent, size_t expected_n) {
    Node *prev = sent;
    Node *cur = sent->next;
    size_t n = 0;
    while (cur != sent) {
        if (!cur || cur->prev != prev || n > expected_n + 1) return 0;
        prev = cur;
        cur = cur->next;
        n++;
    }
    return (sent->prev == prev && n == expected_n);
}

static void build_scrambled_ring(Node *sent, FakeEnt *ents, size_t n) {
    sent->next = sent;
    sent->prev = sent;
    size_t *idx = malloc(n * sizeof(size_t));
    assert(idx);
    for (size_t i = 0; i < n; i++) idx[i] = i;
    uint32_t rng = 0x12345678U;
    for (size_t i = n - 1; i > 0; i--) {
        rng = rng * 1664525U + 1013904223U;
        size_t j = rng % (i + 1);
        size_t t = idx[i]; idx[i] = idx[j]; idx[j] = t;
    }
    Node *p = sent;
    for (size_t i = 0; i < n; i++) {
        Node *nd = &ents[idx[i]].hook;
        p->next = nd;
        nd->prev = p;
        p = nd;
    }
    p->next = sent;
    sent->prev = p;
    free(idx);
}

static void test_decoder_synthetic(void) {
    int (*dec)(const uint8_t *, size_t, uint32_t *, uint32_t *, uint32_t *) =
        dlsym(RTLD_DEFAULT, "fa_test_decode_entity_pos");
    int (*dec_un)(const uint8_t *, size_t, uint32_t *) =
        dlsym(RTLD_DEFAULT, "fa_test_decode_unit_num_off");
    assert(dec != NULL && dec_un != NULL);

    uint8_t valid[] = {
        0x55, 0x48, 0x89, 0xe5,
        0x48, 0x8b, 0x5f, 0x18,
        0x48, 0x85, 0xdb, 0x74, 0x20,
        0x8b, 0x4e, 0x50,
        0x8b, 0x46, 0x54,
        0xc1, 0xf9, 0x0d,
        0xc1, 0xf8, 0x0d,
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    };
    uint32_t px = 0, py = 0, chk = 0;
    assert(dec(valid, sizeof(valid), &px, &py, &chk) == 1);
    assert(px == 0x50U && py == 0x54U && chk == 0x10U);

    uint8_t bad_sar[sizeof(valid)];
    memcpy(bad_sar, valid, sizeof(valid));
    bad_sar[21] = 0x0c;
    assert(dec(bad_sar, sizeof(bad_sar), &px, &py, &chk) == 0);

    uint8_t bad_adj[sizeof(valid)];
    memcpy(bad_adj, valid, sizeof(valid));
    bad_adj[18] = 0x58;
    assert(dec(bad_adj, sizeof(bad_adj), &px, &py, &chk) == 0);

    uint8_t bad_chk[sizeof(valid)];
    memcpy(bad_chk, valid, sizeof(valid));
    bad_chk[5] = 0x90; bad_chk[6] = 0x90; bad_chk[7] = 0x90;
    assert(dec(bad_chk, sizeof(bad_chk), &px, &py, &chk) == 0);

    // CraftingMachine::getUnitNumber() synthetic
    uint8_t un_valid[] = {
        0x55, 0x48, 0x89, 0xe5,
        0x48, 0x8b, 0x87, 0xa0, 0x00, 0x00, 0x00,
        0x5d, 0xc3
    };
    uint32_t un_off = 0;
    assert(dec_un(un_valid, sizeof(un_valid), &un_off) == 1 && un_off == 0xa0U);

    uint8_t un_bad[] = { 0x55, 0x48, 0x89, 0xe5, 0x5d, 0xc3 };
    assert(dec_un(un_bad, sizeof(un_bad), &un_off) == 0);
}

static void test_decoder_real_factorio(void) {
    const char *path = getenv("FA_TEST_FACTORIO");
    if (!path || !*path) return;
    int (*dec)(const uint8_t *, size_t, uint32_t *, uint32_t *, uint32_t *) =
        dlsym(RTLD_DEFAULT, "fa_test_decode_entity_pos");
    int (*dec_un)(const uint8_t *, size_t, uint32_t *) =
        dlsym(RTLD_DEFAULT, "fa_test_decode_unit_num_off");
    assert(dec != NULL && dec_un != NULL);

    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);

    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)buf;
    const Elf64_Shdr *sh = (const Elf64_Shdr *)(buf + eh->e_shoff);
    const uint8_t *fn_pos = NULL, *fn_un = NULL;
    size_t len_pos = 0, len_un = 0;
    for (int i = 0; i < eh->e_shnum; i++) {
        if (sh[i].sh_type != SHT_SYMTAB) continue;
        const Elf64_Sym *syms = (const Elf64_Sym *)(buf + sh[i].sh_offset);
        size_t nsyms = sh[i].sh_size / sizeof(Elf64_Sym);
        const char *strtab = (const char *)(buf + sh[sh[i].sh_link].sh_offset);
        for (size_t j = 0; j < nsyms; j++) {
            const char *nm = strtab + syms[j].st_name;
            if (strcmp(nm, "_ZN15UpdatableEntity20updatableUpdateChunkER6Entity") == 0) {
                const Elf64_Shdr *tsh = &sh[syms[j].st_shndx];
                fn_pos = buf + tsh->sh_offset + (syms[j].st_value - tsh->sh_addr);
                len_pos = syms[j].st_size;
            } else if (strcmp(nm, "_ZNK15CraftingMachine13getUnitNumberEv") == 0) {
                const Elf64_Shdr *tsh = &sh[syms[j].st_shndx];
                fn_un = buf + tsh->sh_offset + (syms[j].st_value - tsh->sh_addr);
                len_un = syms[j].st_size;
            }
        }
    }
    assert(fn_pos != NULL && len_pos > 0);
    assert(fn_un  != NULL && len_un  > 0);
    uint32_t px = 0, py = 0, chk = 0, un = 0;
    assert(dec(fn_pos, len_pos, &px, &py, &chk) == 1);
    assert(px == 0x50U && py == 0x54U && chk == 0x10U);
    assert(dec_un(fn_un, len_un, &un) == 1 && un == 0xa0U);
    free(buf);
    printf("PASS real 2.1.28 eol_sort offline decode\n");
}

static void test_sort_modes(void) {
    int (*sort_fn)(void *, int, uint32_t, int, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                   uint64_t *, uint64_t *, uint64_t *) =
        dlsym(RTLD_DEFAULT, "fa_test_eol_sort_list");
    assert(sort_fn != NULL);

    const size_t N = 512;
    FakeEnt *ents = calloc(N, sizeof(FakeEnt));
    uint8_t dummy_tgts[8][64];
    memset(dummy_tgts, 0, sizeof(dummy_tgts));
    for (size_t i = 0; i < N; i++) {
        ents[i].px = (int32_t)((i * 37U) % 200U) * 256 - 25600;
        ents[i].py = (int32_t)((i * 91U) % 200U) * 256 - 25600;
        ents[i].unit_num = 10000ULL + (uint64_t)((i * 73U) % N);
        ents[i].pickup = &dummy_tgts[i % 8];
        ents[i].drop   = &dummy_tgts[(i + 1) % 8];
    }

    Node sent;
    uint64_t ab = 0, sk = 0, alr = 0;

    // Mode 2: address sort
    build_scrambled_ring(&sent, ents, N);
    assert(sort_fn(&sent, 0, 0xb8U, 2, 0x50U, 0x54U, 0xa0U, 0x198U, 0x1d0U, &ab, &sk, &alr) == 1);
    assert(ab == 0 && sk == 0 && alr == 0 && verify_ring(&sent, N));
    for (Node *c = sent.next; c->next != &sent; c = c->next) {
        assert((uintptr_t)c < (uintptr_t)c->next);
    }
    assert(sort_fn(&sent, 0, 0xb8U, 2, 0x50U, 0x54U, 0xa0U, 0x198U, 0x1d0U, &ab, &sk, &alr) == 0);
    assert(alr == 1);

    // Modes 3, 4, 5, 7, 8, 9
    for (int m = 3; m <= 9; m++) {
        if (m == 6) continue;
        build_scrambled_ring(&sent, ents, N);
        assert(sort_fn(&sent, 0, 0xb8U, m, 0x50U, 0x54U, 0xa0U, 0x198U, 0x1d0U, &ab, &sk, &alr) == 1);
        assert(ab == 0 && verify_ring(&sent, N));
        if (m == 8) {
            for (Node *c = sent.next; c->next != &sent; c = c->next) {
                const FakeEnt *a = (const FakeEnt *)((const uint8_t *)c - 0xb8U);
                const FakeEnt *b = (const FakeEnt *)((const uint8_t *)c->next - 0xb8U);
                assert(a->unit_num <= b->unit_num);
            }
        }
    }

    // Mode 7 on Asteroid (idx=4, must not read unit_num_off)
    build_scrambled_ring(&sent, ents, N);
    assert(sort_fn(&sent, 4, 0xb8U, 7, 0x50U, 0x54U, 0xa0U, 0x198U, 0x1d0U, &ab, &sk, &alr) == 1);
    assert(ab == 0 && verify_ring(&sent, N));

    // Small list skip (n < 64)
    build_scrambled_ring(&sent, ents, 32);
    assert(sort_fn(&sent, 0, 0xb8U, 2, 0x50U, 0x54U, 0xa0U, 0x198U, 0x1d0U, &ab, &sk, &alr) == 0);
    assert(sk == 1 && verify_ring(&sent, 32));

    // Broken prev pointer abort safeguard
    build_scrambled_ring(&sent, ents, N);
    Node *first = sent.next;
    Node *saved_next = first->next;
    first->next->prev = NULL;
    assert(sort_fn(&sent, 0, 0xb8U, 2, 0x50U, 0x54U, 0xa0U, 0x198U, 0x1d0U, &ab, &sk, &alr) == -1);
    assert(ab == 1 && sent.next == first && first->next == saved_next);
    first->next->prev = first;
    assert(verify_ring(&sent, N));

    free(ents);
}

// Mode 10: the order of loading, then entities without a rank by unit number
static void test_load_order(void) {
    int (*sort_fn)(void *, int, uint32_t, int, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                   uint64_t *, uint64_t *, uint64_t *) = dlsym(RTLD_DEFAULT, "fa_test_eol_sort_list");
    int (*reset)(void) = dlsym(RTLD_DEFAULT, "fa_test_eol_rank_reset");
    void (*add)(uint64_t) = dlsym(RTLD_DEFAULT, "fa_test_eol_rank_add");
    assert(sort_fn && reset && add && reset());
    enum { N = 512, RANKED = 400 };
    const uint64_t base = UINT64_C(17000000000);    // above 32 bits, as in real saves
    FakeEnt *ents = calloc(N, sizeof(*ents));
    assert(ents);
    uint64_t ab, sk, alr;
    Node sent;
    for (int map = 0; map < 2; map++) {
        const size_t step = map ? 7U : 3U;
        for (size_t i = 0; i < N; i++) ents[i].unit_num = base + i;
        for (size_t i = 0; i < RANKED; i++) add(base + i * step % RANKED);
        build_scrambled_ring(&sent, ents, N);
        assert(sort_fn(&sent, 0, 0xb8U, 10, 0x50U, 0x54U, 0xa0U, 0, 0, &ab, &sk, &alr) == 1);
        assert(!ab && verify_ring(&sent, N));
        size_t i = 0;
        for (Node *c = sent.next; c != &sent; c = c->next, i++) {
            const FakeEnt *e = (const FakeEnt *)((const uint8_t *)c - 0xb8U);
            assert(e->unit_num == base + (i < RANKED ? i * step % RANKED : i));
        }
        assert(sort_fn(&sent, 0, 0xb8U, 10, 0x50U, 0x54U, 0xa0U, 0, 0, &ab, &sk, &alr) == 0 && alr == 1);
        assert(reset());
    }
    // More entities than ranks: no endless search, and the rest sorts by unit number
    for (uint64_t u = 1; u <= UINT64_C(1100000); u++) add(u);
    for (size_t i = 0; i < N; i++) ents[i].unit_num = UINT64_C(1099000) + i;
    build_scrambled_ring(&sent, ents, N);
    assert(sort_fn(&sent, 0, 0xb8U, 10, 0x50U, 0x54U, 0xa0U, 0, 0, &ab, &sk, &alr) == 1);
    for (Node *c = sent.next; c->next != &sent; c = c->next) assert(c < c->next);
    assert(reset());
    free(ents);
}

// The schedule of FA_EOL_SORT may depend on nothing but the tick, the number of
// the surface and the type of the list. In particular not on the address of a
// list, on its history, or on what this process played before.
typedef struct { uint8_t bytes[0x200]; } Blob;
typedef struct { Blob surface; Node *sent; FakeEnt *ents; } World;
enum { LIST_N = 80, PERIOD = 64, TYPES = 7 };
static Blob game;

static World *new_world(uint32_t index) {
    World *w = calloc(1, sizeof(*w));
    assert(w && (w->ents = calloc(LIST_N, sizeof(FakeEnt))) && (w->sent = malloc(sizeof(Node))));
    memcpy(w->surface.bytes + 0x28, &index, 4);
    void *map = &game;
    memcpy(w->surface.bytes + 0xd0, &map, 8);
    for (size_t i = 0; i < LIST_N; i++) {
        void *surface = &w->surface;
        memcpy((uint8_t *)&w->ents[i] + 0x70, &surface, 8);
        w->ents[i].unit_num = i + 1;
    }
    build_scrambled_ring(w->sent, w->ents, LIST_N);
    return w;
}

static void free_world(World *w) {
    free(w->ents);
    free(w->sent);
    free(w);
}

static int update(World *w, uint64_t tick, int type) {
    int (*fn)(void *, int) = dlsym(RTLD_DEFAULT, "fa_test_eol_sort_update");
    assert(fn);
    memcpy(game.bytes + 0x190, &tick, 8);
    return fn(w->sent, type);
}

// Bit per tick in which the list was sorted
static uint64_t sorted_ticks(World *w, uint64_t from, int type) {
    uint64_t bits = 0;
    for (uint64_t t = from; t < from + PERIOD; t++) bits |= (uint64_t)update(w, t, type) << (t % PERIOD);
    return bits;
}

static void test_schedule(void) {
    uint64_t want[4][TYPES], used = 0;
    for (uint32_t s = 0; s < 4; s++) {
        World *w = new_world(s);
        for (int t = 0; t < TYPES; t++) {
            if (t == 5) continue;       // projectiles are not sorted
            want[s][t] = sorted_ticks(w, 1000000, t);
            assert(want[s][t] && !(want[s][t] & (want[s][t] - 1)));     // once per period
            assert(!(used & want[s][t]));                               // and not all at once
            used |= want[s][t];
        }
        free_world(w);
    }
    // Later in the game, after other surfaces were created and deleted, and at other addresses
    World *kept[600];
    for (uint32_t i = 0; i < 600; i++) {
        kept[i] = new_world(1000 + i);
        update(kept[i], 2000000 + i, 0);
    }
    for (int round = 0; round < 3; round++) {
        uint32_t s = (uint32_t)round + 1;
        World *w = new_world(s);
        for (int t = 0; t < TYPES; t++)
            if (t != 5) assert(sorted_ticks(w, 3000000 + 777 * s, t) == want[s][t]);
        // The next surface gets the list of the deleted one
        memcpy(w->surface.bytes + 0x28, &(uint32_t){0}, 4);
        for (int t = 0; t < TYPES; t++)
            if (t != 5) assert(sorted_ticks(w, 4000000, t) == want[0][t]);
        free_world(w);
    }
    for (uint32_t i = 0; i < 600; i++) free_world(kept[i]);
    // Nothing to sort, and no entity to ask for the tick
    Node empty = { &empty, &empty };
    int (*fn)(void *, int) = dlsym(RTLD_DEFAULT, "fa_test_eol_sort_update");
    for (int i = 0; i < 2 * PERIOD; i++) assert(!fn(&empty, 0));
}

// Ranks belong to one map: loading another one or starting a new game drops them
static void test_ranks_per_map(void) {
    int (*reset)(void) = dlsym(RTLD_DEFAULT, "fa_test_eol_rank_reset");
    void (*add)(uint64_t) = dlsym(RTLD_DEFAULT, "fa_test_eol_rank_add");
    uint32_t (*count)(void) = dlsym(RTLD_DEFAULT, "fa_test_eol_rank_count");
    void (*load)(const uint8_t *) = dlsym(RTLD_DEFAULT, "fa_test_eol_load_note");
    assert(reset && add && count && load && reset());
    static const uint8_t entity[256];
    World *w = new_world(0);
    load(entity);
    add(1);
    load(entity);               // more entities of the same map
    add(2);
    assert(count() == 2);
    for (uint64_t t = 5000; t < 5100; t++) update(w, t, 0);
    assert(count() == 2);
    load(entity);               // an older save
    assert(count() == 0);
    add(3);
    for (uint64_t t = 400; t < 500; t++) update(w, t, 0);
    assert(count() == 1);
    update(w, 1, 0);            // a new game, nothing was loaded
    assert(count() == 0);
    free_world(w);
}

int main(void) {
    test_decoder_synthetic();
    test_decoder_real_factorio();
    test_sort_modes();
    test_load_order();
    test_schedule();
    test_ranks_per_map();
    printf("PASS eol_sort\n");
    return 0;
}
