// Exercise the real CB symbol discovery and constructor detour in a release build.
#include "common.h"

// A harmless native entry followed by a synthetic 2.1 decoder fixture.
// The unpatched entry returns immediately. The patched entry uses the actual
// replacement worker and must find the finish symbol and the decoded layout.
void cb_fixture(void *manager, uint32_t worker) __asm__("_ZN22ControlBehaviorManager6updateEj");
void cb_finish(void *out, size_t start) __asm__("_ZN20MultithreadingOutput6finishEm");

__asm__(
    ".pushsection .text\n"
    ".balign 32\n"
    ".globl _ZN22ControlBehaviorManager6updateEj\n"
    ".type _ZN22ControlBehaviorManager6updateEj,@function\n"
    "_ZN22ControlBehaviorManager6updateEj:\n"
    ".rept 16\n nop\n .endr\n"
    "ret\n"
    "mov %rdi, %rbx\n"
    "mov %esi, %eax\n"
    "imul $56, %rax, %r14\n"
    "add 0x30(%rbx), %r14\n"
    "mov 0x28(%rbx), %r12\n"
    "mov 0x18(%rbx), %rax\n"
    "sub 0x10(%rbx), %rax\n"
    "lock xadd %rcx, 0x80(%rbx)\n"
    "mov %r12, %rsi\n"
    "mov %r14, %rdx\n"
    "call *8(%rax)\n"
    "call _ZN20MultithreadingOutput6finishEm\n"
    "ret\n"
    ".size _ZN22ControlBehaviorManager6updateEj, .-_ZN22ControlBehaviorManager6updateEj\n"
    ".popsection\n");

typedef struct {
    size_t finishes;
    size_t last_start;
    size_t visits;
    unsigned char padding[32];
} Output;

typedef struct {
    unsigned char pad0[16];
    void **begin;
    void **end;
    unsigned char pad1[8];
    uint64_t tick;
    Output *output;
    unsigned char pad2[72];
    size_t next;
} Manager;

typedef struct {
    void **vt;
    unsigned visits;
} Behavior;

_Static_assert(sizeof(Output) == 56, "worker output stride");
_Static_assert(offsetof(Manager, begin) == 0x10 && offsetof(Manager, end) == 0x18 &&
               offsetof(Manager, tick) == 0x28 && offsetof(Manager, output) == 0x30 &&
               offsetof(Manager, next) == 0x80, "decoder fixture layout");

void cb_finish(void *out, size_t start) {
    Output *output = out;
    output->finishes++;
    output->last_start = start;
}

static void update(void *ptr, uint64_t tick, void *out) {
    Behavior *behavior = ptr;
    Output *output = out;
    if (tick == 42) {
        behavior->visits++;
        output->visits++;
    }
}

int main(int argc, char **argv) {
    REQUIRE(argc == 2, "expected detour state argument");
    int enabled = atoi(argv[1]);
    enum { COUNT = 70 };
    void *vt[] = { NULL, (void *)update };
    Behavior objects[COUNT];
    void *items[COUNT];
    for (size_t i = 0; i < COUNT; i++) {
        objects[i] = (Behavior){ .vt = vt };
        items[i] = &objects[i];
    }
    Output output = {0};
    Manager manager = { .begin = items, .end = items + COUNT, .tick = 42, .output = &output };
    cb_fixture(&manager, 0);

    CHECK(output.visits == (enabled ? COUNT : 0), "constructor CB detour visits %zu", output.visits);
    CHECK(output.finishes == (enabled ? 3U : 0U), "finish calls %zu", output.finishes);
    CHECK(manager.next == (enabled ? 192U : 0U), "atomic index %zu", manager.next);
    if (enabled) CHECK(output.last_start == 128, "terminal batch finish %zu", output.last_start);
    for (size_t i = 0; i < COUNT; i++) {
        CHECK(objects[i].visits == (unsigned)enabled, "behavior %zu visits %u", i, objects[i].visits);
    }
    return test_finish("cb_startup");
}
