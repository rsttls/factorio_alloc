// Feed independent Surface::chunks fixtures through the exact live helper.
#include <assert.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

static void (*step)(void *, uint8_t *, uint64_t, uint8_t *, uint64_t *);
static uint8_t surfaces[9][0x28], cols[3][16], node[0x1440];
static uint8_t *cells[3][3];
static uint64_t out[11];

static void put32(void *p, uint32_t v) { memcpy(p, &v, 4); }
static void ptr(void *p, void *v) { memcpy(p, &v, 8); }
static uint8_t *area(size_t n) {
    void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    assert(p != MAP_FAILED);
    return p;
}

int main(void) {
    size_t (*size)(void) = dlsym(RTLD_DEFAULT, "fa_test_poll_size");
    step = dlsym(RTLD_DEFAULT, "fa_test_poll_step");
    assert(size && step);
    size_t bytes = size();
    void *h = area(bytes);
    uint8_t *surf = surfaces[0], *old = area(65536);
    ptr(surf + 24, cols);
    put32(surf + 32, -2);
    put32(surf + 36, 1);
    for (int i = 0; i < 3; ++i) {
        ptr(cols[i], cells[i]);
        put32(cols[i] + 8, -2);
        put32(cols[i] + 12, 1);
        for (int j = 0; j < 3; ++j) cells[i][j] = old + 8192 + (3*i + j)*4096;
    }
    put32(old + 0x1438, -1);
    put32(old + 0x143c, -1);
    for (int i = 0; i < 20; ++i) step(h, surf, UINT64_MAX - 63, old, out);
    assert(out[0] == 20 && !out[1] && !out[4]);
    assert(out[7] == (uintptr_t)cells[1][2] && out[8] == (uintptr_t)cells[1][0]);
    assert(out[9] == (uintptr_t)cells[2][1] && out[10] == (uintptr_t)cells[0][1]);

    // Tick wrap, deleted chunks and an entirely different list. Every
    // previously recorded address is inaccessible during the next pass.
    assert(!mprotect(old, 65536, PROT_NONE));
    memset(cells, 0, sizeof(cells));
    for (int i = 0; i < 15; ++i) step(h, surf, 0, node, out);
    assert(out[0] == 15 && out[1] == 20 && out[2] == 35 && !out[3] && out[4] == 8);
    assert(!(out[7] | out[8] | out[9] | out[10]));
    step(h, surf, 1, node, out);
    assert(!out[1]);
    step(h, surf, 64, node, out);
    assert(out[1] == 15 && out[3] == 1 && out[4] == 9);
    step(h, surfaces[1], 64, node, out);
    assert(!out[1]);
    step(h, surf, 64, node, out);
    assert(out[0] == 2 && out[3] == 2 && out[4] == 10);
    step(h, surf, 192, node, out);
    assert(out[0] == 1 && !out[1] && out[4] == 10);

    // Every phase has a separate bound. Filling a ninth surface evicts
    // the oldest slot without exposing any of its rows to the new owner.
    for (int i = 2; i < 9; ++i) step(h, surfaces[i], 192, node, out);
    assert(out[6] == 1 && !out[1]);
    for (int i = 0; i < 2050; ++i) step(h, surf, 256, node, out);
    assert(out[0] == 2048 && !out[1] && out[5] == 2 && out[6] == 2);
    for (int i = 0; i < 2048; ++i) step(h, surf, 320, node, out);
    assert(out[1] == 2048 && out[3] == 2050 && out[4] == 10 + 2048 - 12);
    assert(!munmap(old, 65536));
    assert(!munmap(h, bytes));
    puts("PASS pollution_prefetch, protected stale hints, wrap, bounds and surface isolation");
}
