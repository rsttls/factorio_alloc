// FA_EOL_OPT: an exception which leaves the update of an entity, for example the
// error of a script, has to pass the function of the game whose loop was replaced.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unwind.h>
#define FA_TEST_HOOK __attribute__((weak))
#include "fa_test_api.h"

// Functions with a loop in the registers of the three kinds, r15 is saved and not kept.
// The loop itself is never reached
#define GAME_LOOP(name, sentinel, count) \
    uint32_t name(void *sent, void **it); extern uint8_t name##_entry[], name##_exit[]; \
    __asm__(".text\n.type " #name ", @function\n" #name ":\n.cfi_startproc\n" \
            "push %rbx\n.cfi_adjust_cfa_offset 8\n.cfi_rel_offset rbx, 0\n" \
            "push %r12\n.cfi_adjust_cfa_offset 8\n.cfi_rel_offset r12, 0\n" \
            "push %r14\n.cfi_adjust_cfa_offset 8\n.cfi_rel_offset r14, 0\n" \
            "push %r15\n.cfi_adjust_cfa_offset 8\n.cfi_rel_offset r15, 0\n" \
            "push %rbp\n.cfi_adjust_cfa_offset 8\n.cfi_rel_offset rbp, 0\n" \
            "mov %rdi, %" sentinel "\nmov %rsi, %rbx\n" \
            #name "_entry: .fill 64, 1, 0xcc\n" #name "_exit: mov %" count ", %eax\n" \
            "pop %rbp\n.cfi_adjust_cfa_offset -8\npop %r15\n.cfi_adjust_cfa_offset -8\n" \
            "pop %r14\n.cfi_adjust_cfa_offset -8\npop %r12\n.cfi_adjust_cfa_offset -8\n" \
            "pop %rbx\n.cfi_adjust_cfa_offset -8\nret\n.cfi_endproc\n.size " #name ", .-" #name "\n")
GAME_LOOP(loop_std, "r14", "r15d");
GAME_LOOP(loop_lab, "r15", "r12d");
GAME_LOOP(loop_logi, "rcx", "r15d");

static const struct { uint32_t (*fn)(void *, void **); uint8_t *entry, *exit; } loops[3] = {
    { loop_std, loop_std_entry, loop_std_exit },
    { loop_lab, loop_lab_entry, loop_lab_exit },
    { loop_logi, loop_logi_entry, loop_logi_exit },
};
static void *seen_sent, **seen_it, *functions[32];
static int depth;
static int run_all(void);

static _Unwind_Reason_Code visit(struct _Unwind_Context *c, void *arg) {
    (void)arg;
    if (depth < 32) functions[depth++] = _Unwind_FindEnclosingFunction((void *)(_Unwind_GetIP(c) - 1));
    return _URC_NO_REASON;
}

static uint32_t c_loop(void *sent, void **it) {
    seen_sent = sent;
    seen_it = it;
    depth = 0;
    _Unwind_Backtrace(visit, NULL);
    return 1234;
}

__attribute__((noinline)) static int run_all(void) {
    uint8_t code[32];
    for (int kind = 0; kind < 3; kind++) {
        uintptr_t entry = (uintptr_t)loops[kind].entry, exit = (uintptr_t)loops[kind].exit;
        size_t len = fa_test_eol_bridge_code(kind, entry, exit, (uintptr_t)c_loop, code);
        if (!len || len > sizeof(code)) { printf("FAIL kind %d: no code\n", kind); return 1; }
        if (fa_test_eol_bridge_code(kind, entry, entry + len - 1, (uintptr_t)c_loop, code)) {
            printf("FAIL kind %d: written over the end of the loop\n", kind);
            return 1;
        }
        fa_test_eol_bridge_code(kind, entry, exit, (uintptr_t)c_loop, code);
        uintptr_t page = entry & ~4095UL;
        if (mprotect((void *)page, 8192, PROT_READ | PROT_WRITE | PROT_EXEC)) { perror("mprotect"); return 1; }
        memcpy((void *)entry, code, len);

        int sent;
        void *it;
        uint32_t n = loops[kind].fn(&sent, &it);
        int i = 0;
        while (i < depth && functions[i] != (void *)loops[kind].fn) i++;
        if (n != 1234 || seen_sent != &sent || seen_it != &it) { printf("FAIL kind %d: wrong registers\n", kind); return 1; }
        if (i + 1 >= depth || functions[i + 1] != (void *)run_all) {
            printf("FAIL kind %d: an exception cannot leave the loop, %d of %d frames\n", kind, i, depth);
            return 1;
        }
    }
    return 0;
}

int main(void) {
    if (!fa_test_eol_bridge_code) { puts("FAIL: fa_test_eol_bridge_code missing"); return 1; }
    if (run_all()) return 1;
    puts("eol_unwind: ok");
    return 0;
}
