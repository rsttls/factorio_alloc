// Exercise enclosing-function grouping at real allocation entry points.
#include "common.h"

void *sym_alloc_two(unsigned site, size_t size);
void *sym_alloc_other(size_t size);

// Two calls in one function occupy separate 256-byte PC buckets. The nop after
// malloc keeps the allocator's wrapper unwinder from mistaking either site for
// a C++ allocation wrapper.
__asm__(
    ".pushsection .text\n"
    ".balign 256\n"
    ".globl sym_alloc_two\n"
    ".type sym_alloc_two,@function\n"
    "sym_alloc_two:\n"
    "sub $8,%rsp\n"
    "test %edi,%edi\n"
    "mov %rsi,%rdi\n"
    "jnz 1f\n"
    "call malloc@PLT\n"
    "nop\n"
    "add $8,%rsp\n"
    "ret\n"
    ".balign 256\n"
    "1:\n"
    "call malloc@PLT\n"
    "nop\n"
    "add $8,%rsp\n"
    "ret\n"
    ".size sym_alloc_two,.-sym_alloc_two\n"
    ".balign 256\n"
    ".globl sym_alloc_other\n"
    ".type sym_alloc_other,@function\n"
    "sym_alloc_other:\n"
    "sub $8,%rsp\n"
    "call malloc@PLT\n"
    "nop\n"
    "add $8,%rsp\n"
    "ret\n"
    ".size sym_alloc_other,.-sym_alloc_other\n"
    ".popsection\n");

int main(int argc, char **argv) {
    REQUIRE(argc == 2, "expected grouping mode argument");
    REQUIRE(has_test_hooks(), "needs the FA_TESTING build");
    int grouped = atoi(argv[1]);
    enum { COUNT = 64, SITES = 5 };
    void *blocks[SITES][COUNT];
    for (size_t i = 0; i < COUNT; i++) {
        blocks[0][i] = sym_alloc_two(0, 96);
        blocks[1][i] = sym_alloc_two(1, 96);
        blocks[2][i] = sym_alloc_other(96);
        blocks[3][i] = sym_alloc_two(0, 192);
        blocks[4][i] = sym_alloc_two(1, 192);
    }

    int aids[SITES];
    for (size_t site = 0; site < SITES; site++) {
        for (size_t i = 0; i < COUNT; i++) {
            REQUIRE(blocks[site][i] != NULL, "site %zu allocation %zu", site, i);
        }
        aids[site] = fa_test_arena_of(blocks[site][COUNT - 1]);
        CHECK(fa_test_arena_dedicated(aids[site]), "site %zu promoted to arena %d", site, aids[site]);
    }

    CHECK((aids[0] == aids[1]) == grouped, "same function and size: arenas %d and %d", aids[0], aids[1]);
    CHECK((aids[3] == aids[4]) == grouped, "same function and larger size: arenas %d and %d", aids[3], aids[4]);
    CHECK(aids[0] != aids[2] && aids[1] != aids[2], "different functions share an arena");
    CHECK(aids[0] != aids[3] && aids[0] != aids[4] &&
          aids[1] != aids[3] && aids[1] != aids[4], "different size classes share an arena");
    heap_check("allocated");
    for (size_t site = 0; site < SITES; site++) {
        for (size_t i = 0; i < COUNT; i++) free(blocks[site][i]);
    }
    heap_check("freed");
    return test_finish("sym_grouping");
}
