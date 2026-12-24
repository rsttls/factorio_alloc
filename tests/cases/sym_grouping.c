// Exercise enclosing-function grouping at real allocation entry points.
#include "common.h"

#include <limits.h>

void *sym_alloc_two(unsigned site, size_t size);
void *sym_alloc_other(size_t size);
void *sym_alloc_near(unsigned site, size_t size);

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
    // Two calls inside one 256-byte bucket
    ".balign 256\n"
    ".globl sym_alloc_near\n"
    ".type sym_alloc_near,@function\n"
    "sym_alloc_near:\n"
    "sub $8,%rsp\n"
    "test %edi,%edi\n"
    "mov %rsi,%rdi\n"
    "jnz 1f\n"
    "call malloc@PLT\n"
    "nop\n"
    "add $8,%rsp\n"
    "ret\n"
    "1:\n"
    "call malloc@PLT\n"
    "nop\n"
    "add $8,%rsp\n"
    "ret\n"
    ".size sym_alloc_near,.-sym_alloc_near\n"
    // Shorter symbols at the same address must not hide the function
    ".irp n,1,2,3,4,5,6\n"
    ".type sym_alias_\\n,@function\n"
    ".set sym_alias_\\n,sym_alloc_other\n"
    ".size sym_alias_\\n,\\n\n"
    ".endr\n"
    ".popsection\n");

enum { COUNT = 64, SITES = 7 };

static void *alloc_at(size_t site) {
    if (site >= 5) return sym_alloc_near(site == 6, 96);
    size_t size = site < 3 ? 96 : 192;
    return site == 2 ? sym_alloc_other(size) : sym_alloc_two(site % 3, size);
}

// Another thread uses the arenas that the sites already have
static void *other_thread(void *arg) {
    const int *aids = (const int *)arg;
    for (size_t site = 0; site < SITES; site++) {
        void *p = alloc_at(site);
        int aid = fa_test_arena_of(p);
        CHECK(aid == aids[site], "site %zu has arena %d, another thread uses %d", site, aids[site], aid);
        free(p);
    }
    return NULL;
}

// The allocator reads the executable while it starts
static void test_open_files(void) {
    char link[64], name[PATH_MAX], exe[PATH_MAX];
    ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    REQUIRE(len > 0, "cannot read /proc/self/exe");
    exe[len] = '\0';
    for (int fd = 0; fd < 64; fd++) {
        snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
        len = readlink(link, name, sizeof(name) - 1);
        name[len > 0 ? len : 0] = '\0';
        CHECK(strcmp(name, exe) != 0, "descriptor %d of the executable is still open", fd);
    }
}

int main(int argc, char **argv) {
    REQUIRE(argc == 2, "expected grouping mode argument");
    REQUIRE(has_test_hooks(), "needs the FA_TESTING build");
    int grouped = atoi(argv[1]);
    for (uint32_t n = 0; n <= 1000; n += n < 20 ? 1 : 49) {
        CHECK(fa_test_sort_errors(n) == 0, "%u symbols are not sorted", n);
    }
    test_open_files();
    int errors = fa_test_sym_errors();
    CHECK(errors == (grouped ? 0 : -1), "%d functions are not found by their address", errors);
    void *blocks[SITES][COUNT];
    for (size_t i = 0; i < COUNT; i++) {
        for (size_t site = 0; site < SITES; site++) blocks[site][i] = alloc_at(site);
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
    CHECK(aids[5] == aids[6] && aids[5] != aids[0] && aids[5] != aids[2], "nearby calls use arenas %d and %d", aids[5], aids[6]);
    CHECK(aids[0] != aids[3] && aids[0] != aids[4] &&
          aids[1] != aids[3] && aids[1] != aids[4], "different size classes share an arena");
    pthread_t t;
    REQUIRE(pthread_create(&t, NULL, other_thread, aids) == 0, "pthread_create");
    pthread_join(t, NULL);
    heap_check("allocated");
    for (size_t site = 0; site < SITES; site++) {
        for (size_t i = 0; i < COUNT; i++) free(blocks[site][i]);
    }
    heap_check("freed");
    return test_finish("sym_grouping");
}
