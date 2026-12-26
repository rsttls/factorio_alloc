#include "common.h"
#include "fa_test_api.h"

__attribute__((noinline))
void *alloc_normal(size_t sz, int n, void **out) {
    for (int i = 0; i < n; i++) out[i] = malloc(sz);
    return out[n - 1];
}

// Symbol name matches is_antialias_256_sym() and is_churn_sym()
__attribute__((noinline))
void *_ZN8Asteroid_test_allocEv(size_t sz, int n, void **out) {
    for (int i = 0; i < n; i++) out[i] = malloc(sz);
    return out[n - 1];
}

int main(void) {
    int p21   = getenv("FA_PACK_21")   ? atoi(getenv("FA_PACK_21"))   : 0;
    int churn = getenv("FA_CHURN_ISO") ? atoi(getenv("FA_CHURN_ISO")) : 0;

    void *p464 = malloc(464);
    void *p616 = malloc(616);
    void *p704 = malloc(704);
    size_t u464 = malloc_usable_size(p464);
    size_t u616 = malloc_usable_size(p616);
    size_t u704 = malloc_usable_size(p704);
    if (p21 == 1 || p21 == 3) {
        if (u464 != 464 || u616 != 624 || u704 != 704) {
            fprintf(stderr, "FAIL p21=%d sizes: 464->%zu 616->%zu 704->%zu\n",
                    p21, u464, u616, u704);
            return 1;
        }
    } else {
        if (u464 < 464 || u616 < 616 || u704 < 704) return 1;
    }
    free(p464); free(p616); free(p704);

    void *norm[64], *ast[64];
    alloc_normal(256, 64, norm);
    _ZN8Asteroid_test_allocEv(256, 64, ast);

    size_t ast_u = malloc_usable_size(ast[63]);
    if (p21 >= 2 && ast_u != 320) {
        fprintf(stderr, "FAIL p21=%d expected 256->320 for Asteroid sym, got %zu\n", p21, ast_u);
        return 1;
    }
    if (p21 < 2 && ast_u != 256) {
        fprintf(stderr, "FAIL p21=%d expected 256 for Asteroid sym, got %zu\n", p21, ast_u);
        return 1;
    }

    uint32_t z1 = fa_test_zone1_start_page();
    if (churn > 0) {
        uint32_t np = fa_test_page_of(norm[63]);
        uint32_t ap = fa_test_page_of(ast[63]);
        if (z1 == 0 || np >= z1 || ap < z1) {
            fprintf(stderr, "FAIL churn=%d zone isolation: norm_pg=%u ast_pg=%u z1=%u\n",
                    churn, np, ap, z1);
            return 1;
        }
    }

    for (int i = 0; i < 64; i++) {
        free(norm[i]);
        free(ast[i]);
    }
    if (fa_test_check_heap() != 0) {
        fprintf(stderr, "FAIL heap check\n");
        return 1;
    }
    printf("PASS pack_churn p21=%d churn=%d (464->%zu 616->%zu ast256->%zu z1=%u)\n",
           p21, churn, u464, u616, ast_u, z1);
    return 0;
}
