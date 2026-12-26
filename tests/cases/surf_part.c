#include "common.h"
#include "fa_test_api.h"

__attribute__((noinline))
static void *alloc_batch(size_t sz, int n, void **out) {
    for (int i = 0; i < n; i++) out[i] = malloc(sz);
    return out[n - 1];
}

int main(void) {
    int mode = getenv("FA_SURF_PART") ? atoi(getenv("FA_SURF_PART")) : 0;
    const int N = 64;
    void *a32[64], *b32[64];
    void *a128[64], *b128[64];
    void *a512[64], *b512[64];

    fa_test_set_surface_tag(1);
    alloc_batch(32, N, a32);
    alloc_batch(128, N, a128);
    alloc_batch(512, N, a512);

    fa_test_set_surface_tag(2);
    alloc_batch(32, N, b32);
    alloc_batch(128, N, b128);
    alloc_batch(512, N, b512);
    fa_test_set_surface_tag(0);

    int aid_a32  = fa_test_arena_of(a32[N - 1]);
    int aid_b32  = fa_test_arena_of(b32[N - 1]);
    int aid_a128 = fa_test_arena_of(a128[N - 1]);
    int aid_b128 = fa_test_arena_of(b128[N - 1]);
    int aid_a512 = fa_test_arena_of(a512[N - 1]);
    int aid_b512 = fa_test_arena_of(b512[N - 1]);

    if (mode == 0) {
        if (aid_a128 != aid_b128 || aid_a512 != aid_b512) {
            fprintf(stderr, "FAIL mode=0 expected shared arenas: 128(%d,%d) 512(%d,%d)\n",
                    aid_a128, aid_b128, aid_a512, aid_b512);
            return 1;
        }
    } else if (mode == 1) {
        if (aid_a32 != aid_b32) {
            fprintf(stderr, "FAIL mode=1 expected 32B shared: %d vs %d\n", aid_a32, aid_b32);
            return 1;
        }
        if (aid_a128 == aid_b128 || aid_a512 == aid_b512) {
            fprintf(stderr, "FAIL mode=1 expected distinct arenas: 128(%d,%d) 512(%d,%d)\n",
                    aid_a128, aid_b128, aid_a512, aid_b512);
            return 1;
        }
    } else if (mode == 2) {
        if (aid_a128 != aid_b128) {
            fprintf(stderr, "FAIL mode=2 expected 128B shared: %d vs %d\n", aid_a128, aid_b128);
            return 1;
        }
        if (aid_a512 == aid_b512) {
            fprintf(stderr, "FAIL mode=2 expected 512B distinct: %d vs %d\n", aid_a512, aid_b512);
            return 1;
        }
    }

    for (int i = 0; i < N; i++) {
        free(a32[i]);  free(b32[i]);
        free(a128[i]); free(b128[i]);
        free(a512[i]); free(b512[i]);
    }
    if (fa_test_check_heap() != 0) {
        fprintf(stderr, "FAIL heap check\n");
        return 1;
    }
    printf("PASS surf_part mode=%d (32:%d/%d 128:%d/%d 512:%d/%d)\n",
           mode, aid_a32, aid_b32, aid_a128, aid_b128, aid_a512, aid_b512);
    return 0;
}
