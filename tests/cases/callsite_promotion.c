// Exercise two distinct size classes at each of 10000 call sites to fill
// the arena table without doubling the number of generated functions.
#include "common.h"
#include "sites.h"

FA_D1000(FA_SITE_MALLOC_DEF, 1) FA_D1000(FA_SITE_MALLOC_DEF, 2) FA_D1000(FA_SITE_MALLOC_DEF, 3)
FA_D1000(FA_SITE_MALLOC_DEF, 4) FA_D1000(FA_SITE_MALLOC_DEF, 5) FA_D1000(FA_SITE_MALLOC_DEF, 6)
FA_D1000(FA_SITE_MALLOC_DEF, 7) FA_D1000(FA_SITE_MALLOC_DEF, 8) FA_D1000(FA_SITE_MALLOC_DEF, 9)
FA_D1000(FA_SITE_MALLOC_DEF, 10)

static site_fn const sites[] = {
    FA_D1000(FA_SITE_MALLOC_PTR, 1) FA_D1000(FA_SITE_MALLOC_PTR, 2) FA_D1000(FA_SITE_MALLOC_PTR, 3)
    FA_D1000(FA_SITE_MALLOC_PTR, 4) FA_D1000(FA_SITE_MALLOC_PTR, 5) FA_D1000(FA_SITE_MALLOC_PTR, 6)
    FA_D1000(FA_SITE_MALLOC_PTR, 7) FA_D1000(FA_SITE_MALLOC_PTR, 8) FA_D1000(FA_SITE_MALLOC_PTR, 9)
    FA_D1000(FA_SITE_MALLOC_PTR, 10)
};
#define NSITES ((int)(sizeof(sites) / sizeof(sites[0])))
#define NKEYS (2 * NSITES)
#define PER_SITE 40

static size_t site_size(int s) {
    return s < NSITES ? 48 + (size_t)(s % 4) * 16 : 256;
}

int main(void) {
    size_t total = (size_t)NKEYS * PER_SITE;
    uintptr_t *ptrs = (uintptr_t *)test_mmap(total * sizeof(uintptr_t));
    uintptr_t *sorted = (uintptr_t *)test_mmap(total * sizeof(uintptr_t));
    int promote = env_int("FA_PROMOTE", 32);
    int unwrap_sites_distinct = env_int("FA_PC_SHIFT", 8) <= 8;

    double t0 = now_sec();
    // Interleave sites so promotion happens while other sites are still in the nursery
    for (int k = 0; k < PER_SITE; k++) {
        for (int s = 0; s < NKEYS; s++) {
            size_t n = site_size(s);
            void *p = sites[s % NSITES](n);
            REQUIRE(p, "site %d alloc %d", s, k);
            memset(p, (int)(s & 0xFF), n);
            ptrs[(size_t)s * PER_SITE + (size_t)k] = (uintptr_t)p;
        }
    }
    memcpy(sorted, ptrs, total * sizeof(uintptr_t));
    qsort(sorted, total, sizeof(uintptr_t), cmp_uintptr);
    int overlaps = 0;
    for (size_t i = 1; i < total; i++) {
        if (sorted[i] - sorted[i - 1] < malloc_usable_size((void *)sorted[i - 1])) overlaps++;
    }
    CHECK(overlaps == 0, "%d overlapping blocks", overlaps);
    int corrupt = 0;
    for (int s = 0; s < NKEYS; s++) {
        for (int k = 0; k < PER_SITE; k++) {
            const unsigned char *b = (const unsigned char *)ptrs[(size_t)s * PER_SITE + (size_t)k];
            for (size_t i = 0; i < site_size(s); i++) {
                if (b[i] != (unsigned char)(s & 0xFF)) {
                    corrupt++;
                    break;
                }
            }
        }
    }
    CHECK(corrupt == 0, "%d corrupted blocks", corrupt);

    if (has_test_hooks()) {
        FaTestInfo info = test_info();
        printf("callsite_promotion: %d keys, %lu arenas in use\n", NKEYS, (unsigned long)info.next_arena);
        if (promote > 0 && promote < PER_SITE && unwrap_sites_distinct) {
            CHECK(info.next_arena == 16384, "expected all 16384 arenas used, got %lu", (unsigned long)info.next_arena);
            // Early keys keep their dedicated arenas, even above the former 8192 limit.
            int dedicated = 0, shared = 0;
            for (int s = 0; s < 16000; s++) {
                int a = fa_test_arena_of((void *)ptrs[(size_t)s * PER_SITE + PER_SITE - 1]);
                int b = fa_test_arena_of((void *)ptrs[(size_t)(s + 4) * PER_SITE + PER_SITE - 1]);
                if (fa_test_arena_dedicated(a)) dedicated++;
                if (a == b) shared++;
            }
            CHECK(dedicated == 16000, "only %d of 16000 hot keys were promoted", dedicated);
            CHECK(shared == 0, "%d site pairs share an arena", shared);
            // Late keys of the same size class must stay in their original nursery.
            int nursery = fa_test_arena_of((void *)ptrs[(size_t)NSITES * PER_SITE]);
            CHECK(nursery >= 0 && !fa_test_arena_dedicated(nursery), "missing 256-byte nursery");
            int late = 0;
            for (int s = 16384; s < NKEYS; s++) {
                if (fa_test_arena_of((void *)ptrs[(size_t)s * PER_SITE + PER_SITE - 1]) != nursery) late++;
            }
            CHECK(late == 0, "%d late keys escaped the nursery", late);
            // Count all keys still in the nursery, including those just before
            // index 16384 (some IDs belong to reserved arenas). Repeated hits
            // on a refused key must not increase the count.
            int refused = 0;
            for (int s = 16000; s < NKEYS; s++) {
                if (fa_test_arena_of((void *)ptrs[(size_t)s * PER_SITE + PER_SITE - 1]) == nursery) refused++;
            }
            CHECK(info.promotion_refusals == (uint64_t)refused,
                  "expected %d refused promotions, got %lu", refused, (unsigned long)info.promotion_refusals);
        }
        // Aligned requests must not fall back to whole pages once the ids are used up
        for (size_t align = 128; align <= 32768; align *= 2) {
            void *p = aligned_alloc(align, align);
            REQUIRE(p, "aligned_alloc(%zu)", align);
            CHECK(((uintptr_t)p & (align - 1)) == 0, "aligned_alloc(%zu) returned %p", align, p);
            CHECK(malloc_usable_size(p) == align, "aligned_alloc(%zu) uses %zu bytes", align, malloc_usable_size(p));
            CHECK(fa_test_arena_of(p) >= 0, "aligned_alloc(%zu) is not in an arena", align);
            free(p);
        }
        if (promote <= 0) {
            CHECK(info.promotion_refusals == 0, "promotion disabled but counted refusals");
            CHECK(info.next_arena <= info.num_classes + 9, "promotion disabled but %lu arenas exist",
                  (unsigned long)info.next_arena);
        }
    }
    heap_check("all sites allocated");

    // Free in an order unrelated to allocation, then allocate everything again
    for (size_t i = 0; i < total; i++) free((void *)sorted[i]);
    heap_check("all sites freed");
    for (int s = NSITES - 1; s >= 0; s--) {
        for (int k = 0; k < 8; k++) {
            void *p = sites[s](64);
            REQUIRE(p, "realloc round site %d", s);
            memset(p, 0x5A, 64);
            ptrs[(size_t)s * 8 + (size_t)k] = (uintptr_t)p;
        }
    }
    for (size_t i = 0; i < (size_t)NSITES * 8; i++) free((void *)ptrs[i]);
    heap_check("second round freed");
    printf("callsite_promotion time=%.1fs\n", now_sec() - t0);
    return test_finish("callsite_promotion");
}
