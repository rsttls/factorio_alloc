// Slot sizes per flag set. Run as size_classes SIZE=SLOT... with the slot that a
// request of SIZE bytes must get. Also checks that no request gets a smaller slot.
#include "common.h"

int main(int argc, char **argv) {
    test_allow_8b = env_int("FA_ALLOW_8B", 0) == 1;
    for (size_t n = 1; n <= 32832; n++) {
        void *p = malloc(n);
        REQUIRE(p, "malloc(%zu)", n);
        size_t slot = malloc_usable_size(p);
        CHECK(slot >= n, "malloc(%zu) got %zu bytes", n, slot);
        CHECK(((uintptr_t)p & (malloc_align_for(n) - 1)) == 0, "malloc(%zu) returned %p", n, p);
        free(p);
    }
    for (int i = 1; i < argc; i++) {
        size_t size = 0, want = 0;
        REQUIRE(sscanf(argv[i], "%zu=%zu", &size, &want) == 2, "bad argument %s", argv[i]);
        void *p = malloc(size);
        REQUIRE(p, "malloc(%zu)", size);
        size_t slot = malloc_usable_size(p);
        CHECK(slot == want, "%zu bytes use a slot of %zu, expected %zu", size, slot, want);
        free(p);
    }
    return test_finish("size_classes");
}
