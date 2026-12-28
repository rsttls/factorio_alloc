#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int (*decode_fn_t)(const uint8_t *, size_t, const uint8_t *, size_t,
                           const uint8_t *, size_t, uintptr_t, uint32_t[7]);
typedef int (*table_fn_t)(void);

static int fail(const char *msg, int got) {
    fprintf(stderr, "FAIL eol_dyn: %s (got=%d)\n", msg, got);
    return 1;
}

int main(void) {
    decode_fn_t fn_decode = (decode_fn_t)dlsym(RTLD_DEFAULT, "fa_test_decode_eol_dyn");
    table_fn_t  fn_table  = (table_fn_t)dlsym(RTLD_DEFAULT, "fa_test_eol_dyn_table");
    if (!fn_decode || !fn_table) return fail("missing test hooks", 0);
    // 1. Valid synthetic TransportBeltConnectable::getTransportLine(uint8_t)
    uint8_t belt_fn[] = {
        0x55, 0x48, 0x89, 0xe5,
        0xb8, 0xd8, 0x00, 0x00, 0x00,       // mov $0xd8, %eax
        0x83, 0xfe, 0x01,                   // cmp $1, %esi
        0x74, 0x0a,                         // je +10
        0x83, 0xfe, 0x02,                   // cmp $2, %esi
        0x75, 0x16,                         // jne +22
        0xb8, 0x00, 0x01, 0x00, 0x00,       // mov $0x100, %eax
        0x48, 0x01, 0xc7,
        0x48, 0x89, 0xf8,
        0x5d, 0xc3
    };

    // 2. Valid synthetic ContainerEntity::getInventory(uint8_t)
    uint8_t cont_fn[] = {
        0x55, 0x48, 0x89, 0xe5,
        0x83, 0xfe, 0x01,                   // cmp $1, %esi
        0x75, 0x09,                         // jne +9
        0x48, 0x8b, 0x87, 0xe8, 0x00, 0x00, 0x00, // mov 0xe8(%rdi), %rax
        0x5d, 0xc3
    };

    // 3. Valid synthetic CraftingMachine::getInventory(uint8_t) + embedded jump table
    uint8_t craft_fn[96];
    memset(craft_fn, 0x90, sizeof(craft_fn));
    // Prologue + switch dispatch
    uint8_t disp[] = {
        0x55, 0x48, 0x89, 0xe5,
        0x8d, 0x46, 0xfe,                   // lea -2(%rsi), %eax
        0x83, 0xf8, 0x06,                   // cmp $6, %eax
        0x77, 0x37,                         // ja default
        0x48, 0x8d, 0x0d, 0x00, 0x00, 0x00, 0x00, // lea jt(%rip), %rcx (jt at offset 64)
        0x48, 0x63, 0x04, 0x81,
        0x48, 0x01, 0xc8,
        0xff, 0xe0
    };
    memcpy(craft_fn, disp, sizeof(disp));
    int32_t jt_rel = (int32_t)(64 - 19);
    memcpy(craft_fn + 15, &jt_rel, 4);

    // 4 cases: src=0x148 (at 28), res=0x170 (at 36), mod=0x198 (at 44), trash=0x1c8 (at 52)
    uint32_t exp_offs[4] = { 0x148U, 0x170U, 0x198U, 0x1c8U };
    int case_pos[4] = { 28, 36, 44, 52 };
    int jt_idx[4] = { 0, 1, 2, 6 };
    for (int k = 0; k < 4; k++) {
        craft_fn[case_pos[k] + 0] = 0x48;
        craft_fn[case_pos[k] + 1] = 0x81;
        craft_fn[case_pos[k] + 2] = 0xc7;
        memcpy(craft_fn + case_pos[k] + 3, &exp_offs[k], 4);
        int32_t off = (int32_t)(case_pos[k] - 64);
        memcpy(craft_fn + 64 + jt_idx[k] * 4, &off, 4);
    }

    uint32_t out[7] = { 0 };
    int r = fn_decode(belt_fn, sizeof(belt_fn), cont_fn, sizeof(cont_fn),
                                   craft_fn, sizeof(craft_fn), (uintptr_t)craft_fn, out);
    if (r != 1) return fail("valid decode failed", r);
    if (out[0] != 0xd8U || out[1] != 0x100U) return fail("belt offsets mismatch", (int)out[0]);
    if (out[2] != 0xe8U) return fail("container offset mismatch", (int)out[2]);
    if (out[3] != 0x148U || out[4] != 0x170U || out[5] != 0x198U || out[6] != 0x1c8U) {
        return fail("craft offsets mismatch", (int)out[3]);
    }

    // 4. Malformed inputs rejected cleanly
    uint8_t bad[32];
    memset(bad, 0xcc, sizeof(bad));
    if (fn_decode(bad, sizeof(bad), cont_fn, sizeof(cont_fn),
                               craft_fn, sizeof(craft_fn), (uintptr_t)craft_fn, out) >= 0) {
        return fail("malformed belt accepted", 0);
    }
    if (fn_decode(belt_fn, sizeof(belt_fn), bad, sizeof(bad),
                               craft_fn, sizeof(craft_fn), (uintptr_t)craft_fn, out) >= 0) {
        return fail("malformed cont accepted", 0);
    }
    if (fn_decode(belt_fn, sizeof(belt_fn), cont_fn, sizeof(cont_fn),
                               bad, sizeof(bad), (uintptr_t)bad, out) >= 0) {
        return fail("malformed craft accepted", 0);
    }

    // 5. 2-way table insert/lookup/miss
    if (!fn_table()) return fail("table test failed", 0);

    printf("PASS eol_dyn\n");
    return 0;
}
