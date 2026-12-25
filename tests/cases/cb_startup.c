// Exercise the real CB symbol discovery and constructor detour in a release build.
#include "common.h"
#include "update_loop.h"

// The original claims 8 behaviors at a time, the replacement 64, so the finish calls show
// which one ran.
void cb_fixture(void *manager, uint32_t worker) __asm__("_ZN22ControlBehaviorManager6updateEj");
void cb_finish(void *out, size_t start) __asm__("_ZN20MultithreadingOutput6finishEm");

__asm__(
    ".pushsection .text\n"
    ".balign 32\n"
    ".globl _ZN22ControlBehaviorManager6updateEj\n"
    ".type _ZN22ControlBehaviorManager6updateEj,@function\n"
    "_ZN22ControlBehaviorManager6updateEj:\n"
    UPDATE_LOOP("_ZN20MultithreadingOutput6finishEm", "", "", "", "")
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

    CHECK(output.visits == COUNT, "visits %zu", output.visits);
    CHECK(output.finishes == (enabled ? 3U : 9U), "finish calls %zu", output.finishes);
    CHECK(manager.next == (enabled ? 192U : 72U), "atomic index %zu", manager.next);
    CHECK(output.last_start == (enabled ? 128U : 64U), "last finish %zu", output.last_start);
    for (size_t i = 0; i < COUNT; i++) {
        CHECK(objects[i].visits == 1, "behavior %zu visits %u", i, objects[i].visits);
    }
    return test_finish("cb_startup");
}
