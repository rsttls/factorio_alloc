// The 5-byte hooks which tell FA_CB_SKIP about edits, and the rule which selects them.
// A hooked function must behave as before for every kind of entry, keep its argument
// registers and set the flag. An entry which can't be moved must stay untouched.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

typedef int (*hook_fn)(void *, size_t, const uint8_t *);
typedef int (*rule_fn)(const char *);
// Returns rax, passes six integer arguments
typedef uint64_t (*code_fn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

typedef struct {
    const char *name;
    uint8_t code[56];
    uint8_t len;
    uint8_t ok;
} Entry;

// Each computes something from its arguments, so that a lost register or flag shows
static const Entry entries[] = {
    { "push mov push, sum of all arguments",
      { 0x55, 0x48,0x89,0xe5, 0x41,0x56, 0x48,0x8d,0x04,0x37, 0x48,0x01,0xd0, 0x48,0x01,0xc8,
        0x4c,0x01,0xc0, 0x4c,0x01,0xc8, 0x41,0x5e, 0x5d, 0xc3 }, 26, 1 },
    // cmp $1,%esi; jne +6; mov $7,%eax; ret; mov $9,%eax; ret
    { "compare and short jump",
      { 0x83,0xfe,0x01, 0x75,0x06, 0xb8,7,0,0,0, 0xc3, 0xb8,9,0,0,0, 0xc3 }, 17, 1 },
    // cmp $1,%sil; ja long
    { "compare and long jump",
      { 0x40,0x80,0xfe,0x01, 0x0f,0x87,0x06,0,0,0, 0xb8,7,0,0,0, 0xc3, 0xb8,9,0,0,0, 0xc3 }, 22, 1 },
    // test %esi,%esi; je +1; ret; mov $9,%eax; ret   (rax is set by the caller's stub)
    { "return inside the replaced bytes",
      { 0x85,0xf6, 0x74,0x01, 0xc3, 0xb8,9,0,0,0, 0xc3 }, 11, 1 },
    // lea 1(%rip),%rax; ret: the address must not move
    { "address relative to the code",
      { 0x48,0x8d,0x05,0x01,0,0,0, 0xc3, 0x90 }, 9, 1 },
    // test %esi,%esi; je back to the start
    { "jump into the replaced bytes", { 0x85,0xf6, 0x74,0xfc, 0x90,0x90, 0xc3 }, 7, 0 },
    // test %esi,%esi; je +1; ret; lea (%rdi,%rdx),%rax; cmp $300,%edx; je back to the ret; mov $9,%eax; ret
    // (GenericOnOffControlBehavior::setCircuitModeOfOperation does this)
    { "jump back to a moved return",
      { 0x85,0xf6, 0x74,0x01, 0xc3, 0x48,0x8d,0x04,0x17, 0x81,0xfa,0x2c,0x01,0,0, 0x74,0xf3,
        0xb8,9,0,0,0, 0xc3 }, 23, 1 },
    // xor %eax,%eax; add %rdx,%rax; dec %esi; jns back to the add; ret
    { "loop back into the replaced bytes",
      { 0x31,0xc0, 0x48,0x01,0xd0, 0xff,0xce, 0x79,0xf9, 0xc3 }, 10, 1 },
    // the same loop, but the jump is too far away to move everything up to it
    { "long loop back into the replaced bytes",
      { 0x31,0xc0, 0x48,0x01,0xd0, 0x48,0xb9,1,2,3,4,5,6,7,8, 0x48,0xb9,1,2,3,4,5,6,7,8,
        0x48,0xb9,1,2,3,4,5,6,7,8, 0x48,0xb9,1,2,3,4,5,6,7,8, 0xff,0xce, 0x79,0xd1, 0xc3 }, 50, 0 },
    // xor %eax,%eax; lea 1(%rax),%rax; dec %esi; jns into the middle of the lea; ret
    { "jump into the middle of an instruction",
      { 0x31,0xc0, 0x48,0x8d,0x40,0x01, 0xff,0xce, 0x79,0xf9, 0xc3 }, 11, 0 },
    { "call in the first bytes", { 0xe8,0,0,0,0, 0x58, 0xc3 }, 7, 0 },
    { "too short", { 0x31,0xc0, 0xc3 }, 3, 0 },
};
#define N (sizeof(entries) / sizeof(entries[0]))

int main(void) {
    hook_fn hook = (hook_fn)dlsym(RTLD_DEFAULT, "fa_test_mark_hook");
    rule_fn rule = (rule_fn)dlsym(RTLD_DEFAULT, "fa_test_cb_skip_is_setter");
    CHECK(hook && rule);

    for (size_t i = 0; i < N; i++) {
        uint8_t *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        CHECK(m != MAP_FAILED);
        memcpy(m, entries[i].code, sizeof(entries[i].code));
        code_fn fn;
        memcpy(&fn, &m, sizeof(fn));
        uint64_t want[3] = {0};
        // rax holds garbage in the early return, only its path is checked there
        int has_result = strncmp(entries[i].name, "return inside", 13) != 0 &&
                         strncmp(entries[i].name, "jump back to a moved return", 27) != 0;
        if (entries[i].ok) {
            for (uint64_t a = 0; a < 3; a++) want[a] = fn(1000, a, 300, 40, 5, 600000);
        }
        uint8_t flag[3] = { 0xaa, 0, 0xaa };
        int ok = hook(m, entries[i].len, &flag[1]);
        if (ok != entries[i].ok) {
            fprintf(stderr, "FAIL %s: hook returned %d\n", entries[i].name, ok);
            return 1;
        }
        if (!ok) {
            CHECK(memcmp(m, entries[i].code, sizeof(entries[i].code)) == 0);
            continue;
        }
        CHECK(m[0] == 0xe9 && memcmp(m + 7, entries[i].code + 7, sizeof(entries[i].code) - 7) == 0);
        CHECK(mprotect(m, 4096, PROT_READ | PROT_EXEC) == 0);
        for (uint64_t a = 0; a < 3; a++) {
            flag[1] = 0;
            uint64_t got = fn(1000, a, 300, 40, 5, 600000);
            if ((has_result || a == 0) && got != want[a]) {
                fprintf(stderr, "FAIL %s: got %lu instead of %lu\n", entries[i].name, got, want[a]);
                return 1;
            }
            CHECK(flag[0] == 0xaa && flag[1] == 1 && flag[2] == 0xaa);
        }
    }

    // Setters which the first, hand-written list had missed
    static const char *const yes[] = {
        "_ZN32DeciderCombinatorControlBehavior19onParametersChangedEv",
        "_ZN38LuaArithmeticCombinatorControlBehavior18luaWriteParametersEP9lua_State",
        "_ZN35LuaDeciderCombinatorControlBehavior12luaSetOutputEP9lua_State",
        "_ZN18LuaControlBehavior21luaWriteInputNetworksEP9lua_State",
        "_ZN27DisplayPanelControlBehavior13setParametersE22DisplayPanelParameters",
        "_ZN19LampControlBehavior16setCircuitSignalEhRK8SignalID",
        "_ZN25CombinatorControlBehavior23onDeconstructionOrderedEv",
        "_ZThn24_N26MiningDrillControlBehavior15onNetworkChangeEb",
        "_ZN18InputActionHandler36changeArithmeticCombinatorParametersERK11InputActionR10Controller",
        "_ZN18InputActionHandler31setControlBehaviorInputNetworksERK11InputActionR10Controller",
        "_ZN22ControlBehaviorManager4loadER15MapDeserialiser",
    };
    // The visit itself, other classes, reading, and names which only look similar
    static const char *const no[] = {
        "_ZN23InserterControlBehavior6updateE7MapTickR20MultithreadingOutput",
        "_ZN29RailSignalBaseControlBehavior15onNetworkChangeEb",
        "_ZNK23InserterControlBehavior10shouldCopyEv",
        "_ZN26LuaInserterControlBehavior30luaReadCircuitReadHandContentsEP9lua_State",
        "_ZN18InputActionHandler12startWalkingERK11InputActionR10Controller",
        "_ZN19LampControlBehavior16setCircuitSignalEhRK8SignalID.cold",
        "_ZN999LampControlBehavior", "_ZN19Lamp", "_ZN", "_ZThn", "_ZThn8_", "", "main",
    };
    for (size_t i = 0; i < sizeof(yes) / sizeof(yes[0]); i++) {
        if (!rule(yes[i])) { fprintf(stderr, "FAIL not selected: %s\n", yes[i]); return 1; }
    }
    for (size_t i = 0; i < sizeof(no) / sizeof(no[0]); i++) {
        if (rule(no[i])) { fprintf(stderr, "FAIL selected: %s\n", no[i]); return 1; }
    }
    printf("OK mark_hook, %zu entries\n", N);
    return 0;
}
