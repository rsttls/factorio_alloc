#include "common.h"
#include "fa_test_api.h"

typedef struct {
    uintptr_t vptr;
    uint8_t  *data;
    uint16_t  size;
    uint16_t  cap;
    uint32_t  pad;
} FakeInv;

typedef struct {
    void    *next;
    void    *prev;
    uint64_t pad0;
    FakeInv  inv0;
    FakeInv  inv1;
    uint8_t  extra[128];
} FakeEntity;

static uintptr_t g_fake_vt = 0x12345678ULL;

static uint8_t *alloc_inv_buf(FakeInv *inv, uint16_t cap, uint32_t tag, void *item, void *owner) {
    size_t bytes = 8ULL + (size_t)cap * 24ULL;
    uint8_t *raw = (uint8_t *)malloc(bytes);
    memset(raw, 0, bytes);
    *(uint64_t *)raw = (uint64_t)cap;
    uint8_t *data = raw + 8;
    for (uint16_t j = 0; j < cap; j++) {
        uint8_t *stk = data + (size_t)j * 24ULL;
        *(uint32_t *)stk = tag + j;
        *(void **)(stk + 0x08) = (j == 0) ? item : NULL;
        *(void **)(stk + 0x10) = owner;
    }
    inv->vptr = g_fake_vt;
    inv->data = data;
    inv->size = cap;
    inv->cap  = cap;
    return data;
}

int main(void) {
    int mode = getenv("FA_REPACK") ? atoi(getenv("FA_REPACK")) : 1;
    fa_test_setup_fake_eol(2, 0x58, 0x50);
    fa_test_setup_fake_inv(g_fake_vt);

    uint8_t arr[2 * 0x58];
    memset(arr, 0, sizeof(arr));
    void **sent = (void **)arr;
    sent[0] = sent;
    sent[1] = sent;

    const int N = 64;
    FakeEntity *ents[64];
    uint8_t *orig0[64], *orig1[64];
    for (int i = 0; i < N; i++) {
        ents[i] = (FakeEntity *)calloc(1, sizeof(FakeEntity));
        void *item0  = (i < 4) ? (void *)0xdeadbeefULL : NULL;
        void *owner1 = (i >= 10 && i < 12) ? (void *)0xcafebabeULL : (void *)&ents[i]->inv1;
        orig0[i] = alloc_inv_buf(&ents[i]->inv0, 4, (uint32_t)(i * 100), item0, &ents[i]->inv0);
        orig1[i] = alloc_inv_buf(&ents[i]->inv1, 4, (uint32_t)(i * 100 + 50), NULL, owner1);
    }
    // Link in reverse order
    for (int i = 0; i < N; i++) {
        ents[i]->next = (i + 1 < N) ? (void *)ents[i + 1] : (void *)sent;
        ents[i]->prev = (i > 0) ? (void *)ents[i - 1] : (void *)sent;
    }
    sent[0] = ents[0];
    sent[1] = ents[N - 1];

    fa_test_repack_on_eol(arr);

    int moved0 = 0, moved1 = 0;
    for (int i = 0; i < N; i++) {
        // Non-null item (i < 4) must NOT move
        if (i < 4) {
            if (ents[i]->inv0.data != orig0[i]) {
                fprintf(stderr, "FAIL mode=%d entity %d with item != NULL was moved\n", mode, i);
                return 1;
            }
        } else if (ents[i]->inv0.data != orig0[i]) {
            moved0++;
        }
        // Bad owner (10 <= i < 12) must NOT move
        if (i >= 10 && i < 12) {
            if (ents[i]->inv1.data != orig1[i]) {
                fprintf(stderr, "FAIL mode=%d entity %d with bad owner was moved\n", mode, i);
                return 1;
            }
        } else if (ents[i]->inv1.data != orig1[i]) {
            moved1++;
        }
        // Verify cookies and data contents
        if (*(uint64_t *)(ents[i]->inv0.data - 8) != 4ULL ||
            *(uint32_t *)ents[i]->inv0.data != (uint32_t)(i * 100) ||
            *(uint64_t *)(ents[i]->inv1.data - 8) != 4ULL ||
            *(uint32_t *)ents[i]->inv1.data != (uint32_t)(i * 100 + 50)) {
            fprintf(stderr, "FAIL mode=%d data corruption on entity %d\n", mode, i);
            return 1;
        }
    }
    if (moved0 != N - 4 || moved1 != N - 2) {
        fprintf(stderr, "FAIL mode=%d moved0=%d (exp %d) moved1=%d (exp %d)\n",
                mode, moved0, N - 4, moved1, N - 2);
        return 1;
    }

    for (int i = 0; i < N; i++) {
        free(ents[i]->inv0.data - 8);
        free(ents[i]->inv1.data - 8);
        free(ents[i]);
    }
    if (fa_test_check_heap() != 0) {
        fprintf(stderr, "FAIL heap check\n");
        return 1;
    }
    printf("PASS repack_inv mode=%d (moved0=%d moved1=%d)\n", mode, moved0, moved1);
    return 0;
}
