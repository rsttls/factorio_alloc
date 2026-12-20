#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "fa_test_api.h"

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); \
        return 1; \
    } \
} while (0)

typedef struct ListNode {
    struct ListNode *next;
    struct ListNode *prev;
} ListNode;

typedef struct {
    void *data;
    uint64_t pad[3];
} SubLeaf;

typedef struct {
    SubLeaf *sub;
    uint64_t pad[7];
} ChildWithSub;

typedef struct {
    uint64_t pad[8];
} SimpleChild;

typedef struct {
    uint64_t head[4];
    ListNode node;          // offset 0x20
    uint64_t mid[4];
    ChildWithSub *ch1;      // offset 0x50
    SimpleChild  *ch2;      // offset 0x58
    SimpleChild  *hub;      // offset 0x60 (shared hub -> must be ignored)
    uint64_t vec_beg;       // std::vector<SimpleChild*> begin
    uint64_t vec_end;       // std::vector end (must be suppressed as tail)
    uint64_t vec_cap;       // std::vector cap (must be suppressed as tail)
    uint64_t tail[16];      // pad >= 192 B
} SynthEnt;

__attribute__((noinline, noipa, aligned(32)))
static int tramp_target(int x) {
    __asm__ volatile(
        "push %%rbp\n\t"
        "mov %%rsp, %%rbp\n\t"
        "push %%r15\n\t"
        "push %%r14\n\t"
        "push %%r13\n\t"
        "push %%r12\n\t"
        "pop %%r12\n\t"
        "pop %%r13\n\t"
        "pop %%r14\n\t"
        "pop %%r15\n\t"
        "pop %%rbp\n\t"
        : "+r"(x) :: "memory");
    return x + 10;
}

static int (*orig_tramp_target)(int);
static int tramp_hook_calls;
static int tramp_hook(int x) {
    tramp_hook_calls++;
    return orig_tramp_target(x) + 1;
}

__attribute__((noinline, noipa, aligned(32)))
static int detour_target(int x) {
    __asm__ volatile(
        "nop\nnop\nnop\nnop\nnop\nnop\nnop\nnop\n"
        "nop\nnop\nnop\nnop\nnop\nnop\nnop\nnop\n"
        "nop\nnop\nnop\nnop\nnop\nnop\nnop\nnop\n"
        : "+r"(x) :: "memory");
    return x * 2;
}

static int detour_hook_calls;
static int detour_hook(int x) {
    detour_hook_calls++;
    return x * 3;
}

int main(void) {
    size_t (*fn_prologue)(const uint8_t *, size_t) = dlsym(RTLD_DEFAULT, "fa_test_prologue_len");
    size_t (*fn_dec_len)(const uint8_t *, size_t) = dlsym(RTLD_DEFAULT, "fa_test_decode_insn_len");
    int (*fn_parse_eol)(const char *, uint32_t *, int *) = dlsym(RTLD_DEFAULT, "fa_test_parse_eol_sym");
    int (*fn_dec_cbm)(const uint8_t *, size_t, uint32_t *) = dlsym(RTLD_DEFAULT, "fa_test_decode_cbm");
    int (*fn_dec_cbm_fin)(const uint8_t *, size_t, uintptr_t, uint32_t *) = dlsym(RTLD_DEFAULT, "fa_test_decode_cbm_fin");
    int (*fn_dec_goocb)(const uint8_t *, size_t, int32_t, uint32_t *) = dlsym(RTLD_DEFAULT, "fa_test_decode_goocb");
    int (*fn_cal_list)(const void *, const void *, int, uint16_t *, uint16_t *, uint8_t *, uint16_t *, uint8_t *, uint16_t *) =
        dlsym(RTLD_DEFAULT, "fa_test_calibrate_list_ext");
    int (*fn_tramp)(uintptr_t, size_t, void *, void **) = dlsym(RTLD_DEFAULT, "fa_test_install_trampoline");
    int (*fn_detour)(uintptr_t, size_t, void *) = dlsym(RTLD_DEFAULT, "fa_test_install_detour");
    CHECK(fn_prologue && fn_dec_len && fn_parse_eol && fn_dec_cbm && fn_dec_cbm_fin &&
          fn_dec_goocb && fn_cal_list && fn_tramp && fn_detour,
          "test hooks missing (load libfa_test.so)");

    // 1. Prologue decoder tests (1.1.110, 2.0.77/2.1.28, endbr64, RIP-rel reject, branch reject)
    const uint8_t p11[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
        0x41, 0x55, 0x41, 0x54, 0x49, 0x89, 0xfc, 0x53
    };
    CHECK(fn_prologue(p11, sizeof(p11)) == 15, "1.1.110 prologue should decode to 15B");

    const uint8_t p2x[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
        0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x28
    };
    CHECK(fn_prologue(p2x, sizeof(p2x)) == 17, "2.x prologue should decode to 17B");

    const uint8_t pendbr[] = {
        0xf3, 0x0f, 0x1e, 0xfa, 0x55, 0x48, 0x89, 0xe5,
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54
    };
    CHECK(fn_prologue(pendbr, sizeof(pendbr)) == 14, "endbr64 prologue should decode to 14B");

    const uint8_t prip[] = {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x05, 0x00, 0x00, 0x00, 0x00,
        0x41, 0x57, 0x41, 0x56
    };
    CHECK(fn_prologue(prip, sizeof(prip)) == 0, "RIP-rel prologue must be rejected");

    const uint8_t pbr[] = {
        0x55, 0x48, 0x89, 0xe5, 0xe8, 0x01, 0x02, 0x03, 0x04,
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55
    };
    CHECK(fn_prologue(pbr, sizeof(pbr)) == 0, "branching prologue must be rejected");

    // 2. EntityOrderList::update symbol parser
    uint32_t cnt = 0;
    int has_flag = -1;
    CHECK(fn_parse_eol(
        "_ZN18EntityOrderHelpers15EntityOrderListIJ13LogisticRobot8InserterEE6updateERSt5arrayINS_19ActiveEntitiesEntryELm60EERN27IntrusiveListImplementationI15UpdatableEntityvLb0ELb0EE8IteratorE",
        &cnt, &has_flag) == 1 && cnt == 60 && has_flag == 0, "parse 1.1 EOL symbol");
    CHECK(fn_parse_eol(
        "_ZN18EntityOrderHelpers15EntityOrderListIJ13LogisticRobot8InserterEE6updateERSt5arrayINS_19ActiveEntitiesEntryELm68EEbRN27IntrusiveListImplementationI15UpdatableEntityvLb0ELb0EE8IteratorE",
        &cnt, &has_flag) == 1 && cnt == 68 && has_flag == 1, "parse 2.x EOL symbol");
    CHECK(fn_parse_eol(
        "_ZN18EntityOrderHelpers15EntityOrderListIJ13LogisticRobot8InserterEE6updateERSt5arrayINS_19ActiveEntitiesEntryELm74EEbRN27IntrusiveListImplementationI15UpdatableEntityvLb0ELb0EE8IteratorE",
        &cnt, &has_flag) == 1 && cnt == 74 && has_flag == 1, "parse synthetic 2.2 EOL symbol");
    CHECK(fn_parse_eol(
        "_ZN18EntityOrderHelpers15EntityOrderListIJ13LogisticRobot8InserterEE6updateERSt5arrayINS_19ActiveEntitiesEntryELm68EEbRN27IntrusiveListImplementationI15UpdatableEntityvLb0ELb0EE8IteratorE.cold",
        &cnt, &has_flag) == 0, "reject .cold clone");

    // 3. CBM decoder on real 2.0.77 and 2.1.28 machine code snippets
    const uint8_t cbm20[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x18,
        0x48, 0x89, 0xfb, 0x89, 0xf0, 0x4c, 0x6b, 0xf0, 0x38, 0x4c, 0x03, 0x77, 0x48,
        0x48, 0x8b, 0x47, 0x10, 0x4c, 0x8b, 0x7f, 0x38, 0x48, 0x2b, 0x47, 0x08,
        0xb9, 0x08, 0x00, 0x00, 0x00, 0xf0, 0x48, 0x0f, 0xc1, 0x4f, 0x40,
        0x4c, 0x89, 0xfe, 0x4c, 0x89, 0xf2, 0xff, 0x50, 0x10, 0xc3, 0x90
    };
    uint32_t f7[7] = {0};
    CHECK(fn_dec_cbm(cbm20, sizeof(cbm20), f7) == 1, "decode 2.0.77 CBM");
    CHECK(f7[0] == 0x08 && f7[1] == 0x10 && f7[2] == 0x38 && f7[3] == 0x48 &&
          f7[4] == 0x38 && f7[5] == 0x40 && f7[6] == 2, "2.0.77 CBM offsets exact");

    const uint8_t cbm21[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x18,
        0x89, 0xf0, 0x48, 0x6b, 0xd8, 0x38, 0x48, 0x03, 0x5f, 0x30,
        0x4c, 0x8b, 0x77, 0x28, 0x4c, 0x8b, 0x6f, 0x10, 0x48, 0x8b, 0x47, 0x18,
        0xb9, 0x08, 0x00, 0x00, 0x00, 0xf0, 0x48, 0x0f, 0xc1, 0x8f, 0x80, 0x00, 0x00, 0x00,
        0x4c, 0x29, 0xe8,
        0x4c, 0x89, 0xf6, 0x48, 0x89, 0xda, 0xff, 0x50, 0x08, 0xc3, 0x90
    };
    memset(f7, 0, sizeof(f7));
    CHECK(fn_dec_cbm(cbm21, sizeof(cbm21), f7) == 1, "decode 2.1.28 CBM");
    CHECK(f7[0] == 0x10 && f7[1] == 0x18 && f7[2] == 0x28 && f7[3] == 0x30 &&
          f7[4] == 0x38 && f7[5] == 0x80 && f7[6] == 1, "2.1.28 CBM offsets exact");
    CHECK(fn_dec_cbm_fin(cbm21, sizeof(cbm21), (uintptr_t)cbm21 + 0x1234, f7) == 0,
          "CBM with unmatched non-zero finish_addr must fail");

    // 4. GOOCB decoder on real 2.0.77 and 2.1.28 snippets
    const uint8_t goocb20[] = {
        0x48, 0x8b, 0x87, 0xc8, 0x00, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x06, 0x80, 0x78, 0x20, 0x00,
        0x75, 0x35,
        0x48, 0x8b, 0x87, 0x50, 0x01, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x06, 0x80, 0x78, 0x20, 0x00,
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
    };
    uint32_t rg[2] = {0};
    CHECK(fn_dec_goocb(goocb20, sizeof(goocb20), -528, rg) == 1 &&
          rg[0] == 0xc8 && rg[1] == 0x150, "2.0.77 GOOCB red/grn exact");
    const uint8_t goocb21[] = {
        0x48, 0x8b, 0x87, 0xd0, 0x00, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x06, 0x80, 0x78, 0x20, 0x00,
        0x75, 0x35,
        0x48, 0x8b, 0x87, 0x58, 0x01, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x06, 0x80, 0x78, 0x20, 0x00,
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
    };
    CHECK(fn_dec_goocb(goocb21, sizeof(goocb21), -528, rg) == 1 &&
          rg[0] == 0xd0 && rg[1] == 0x158, "2.1.28 GOOCB red/grn exact");
    CHECK(fn_dec_goocb(goocb21, sizeof(goocb21), -128, rg) == 0,
          "GOOCB out-of-range delta must fail");

    // 4b. x86-64 decoder regression tests (H3)
    const uint8_t palignr[] = { 0x66, 0x0f, 0x3a, 0x0f, 0xc1, 0x08 }; // palignr $8, %xmm1, %xmm0
    CHECK(fn_dec_len(palignr, sizeof(palignr)) == 6, "0x0f 0x3a palignr len=6");
    const uint8_t pinsrd[] = { 0x66, 0x0f, 0x3a, 0x22, 0x47, 0x10, 0x01 }; // pinsrd $1, 0x10(%rdi), %xmm0
    CHECK(fn_dec_len(pinsrd, sizeof(pinsrd)) == 7, "0x0f 0x3a pinsrd len=7");
    const uint8_t roundsd[] = { 0x66, 0x0f, 0x3a, 0x0b, 0xc1, 0x03 }; // roundsd $3, %xmm1, %xmm0
    CHECK(fn_dec_len(roundsd, sizeof(roundsd)) == 6, "0x0f 0x3a roundsd len=6");
    const uint8_t ptest_3a_disp[] = { 0x66, 0x0f, 0x38, 0x17, 0x47, 0x3a }; // ptest 0x3a(%rdi), %xmm0
    CHECK(fn_dec_len(ptest_3a_disp, sizeof(ptest_3a_disp)) == 6, "0x0f 0x38 with 0x3a disp len=6");
    for (uint8_t op = 0x91; op <= 0x97; op++) {
        CHECK(fn_dec_len(&op, 1) == 1, "xchg rAX,reg len=1");
    }
    const uint8_t enter_ins[] = { 0xc8, 0x10, 0x00, 0x01 };
    CHECK(fn_dec_len(enter_ins, sizeof(enter_ins)) == 4, "enter len=4");
    const uint8_t one_b[] = { 0x9b, 0x6c, 0x6d, 0x6e, 0x6f, 0xec, 0xed, 0xee, 0xef, 0xf1, 0xfa, 0xfb };
    for (size_t i = 0; i < sizeof(one_b); i++) {
        CHECK(fn_dec_len(&one_b[i], 1) == 1, "1-byte opcode len=1");
    }
    const uint8_t io_imm[] = { 0xe4, 0x80 };
    CHECK(fn_dec_len(io_imm, sizeof(io_imm)) == 2, "in al, imm8 len=2");
    const uint8_t vzeroupper[] = { 0xc5, 0xf8, 0x77 };
    CHECK(fn_dec_len(vzeroupper, sizeof(vzeroupper)) == 3, "vzeroupper len=3");
    const uint8_t evex[] = { 0x62, 0xf1, 0x7c, 0x48, 0x28, 0xc1 };
    CHECK(fn_dec_len(evex, sizeof(evex)) == 6, "EVEX 0x62 decoded cleanly len=6");
    const uint8_t ret_long[16] = { 0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0xc3 };
    CHECK(fn_dec_len(ret_long, sizeof(ret_long)) == 0, "over-15B ret rejected");

    // 4c. Real C function trampoline & detour tests
    CHECK(fn_tramp((uintptr_t)&tramp_target, 64, (void *)&tramp_hook, (void **)&orig_tramp_target) == 1,
          "install trampoline on C function");
    CHECK(tramp_target(5) == 16 && tramp_hook_calls == 1, "trampoline hook invoked cleanly");
    CHECK(fn_detour((uintptr_t)&detour_target, 64, (void *)&detour_hook) == 1,
          "install detour on C function");
    CHECK(detour_target(5) == 15 && detour_hook_calls == 1, "detour hook invoked cleanly");

    // 5. Synthetic object-graph auto-calibration (node_off, 1-hop, 2-hop, hub rejection)
    const int N = 32;
    SimpleChild *shared_hub = (SimpleChild *)calloc(1, sizeof(SimpleChild));
    SynthEnt *ents[N];
    ListNode sent = {NULL, NULL};
    ListNode *prev = &sent;
    for (int i = 0; i < N; i++) {
        ents[i] = (SynthEnt *)calloc(1, sizeof(SynthEnt));
        ents[i]->ch1 = (ChildWithSub *)calloc(1, sizeof(ChildWithSub));
        ents[i]->ch1->sub = (SubLeaf *)calloc(1, sizeof(SubLeaf));
        ents[i]->ch2 = (SimpleChild *)calloc(1, sizeof(SimpleChild));
        ents[i]->hub = shared_hub;
        void *vb = calloc(1, 64);
        ents[i]->vec_beg = (uintptr_t)vb;
        ents[i]->vec_end = (uintptr_t)vb + 32;
        ents[i]->vec_cap = (uintptr_t)vb + 64;
        prev->next = &ents[i]->node;
        ents[i]->node.prev = prev;
        prev = &ents[i]->node;
    }
    prev->next = &sent;
    sent.prev = prev;

    uint16_t node_off = 0, body = 0;
    uint8_t nch = 0, ch_sub[6] = {0};
    uint16_t ch_offs[6] = {0}, ch_sub_off[6] = {0};
    CHECK(sizeof(SynthEnt) >= 192, "SynthEnt >= 192B");
    CHECK(fn_cal_list(sent.next, &sent, 0, &node_off, &body, &nch, ch_offs, ch_sub, ch_sub_off) == 1,
          "calibrate synthetic list");
    CHECK(node_off == (uint16_t)__builtin_offsetof(SynthEnt, node), "exact node_off");
    CHECK(body >= 192, "calibrated body >= 192B");
    int found_ch1 = 0, found_ch2 = 0, found_hub = 0, found_vbeg = 0, found_vtail = 0;
    for (uint8_t i = 0; i < nch; i++) {
        if (ch_offs[i] == __builtin_offsetof(SynthEnt, ch1)) {
            found_ch1 = 1;
            CHECK(ch_sub[i] == 1 && ch_sub_off[i] == 0, "ch1 2-hop sub_off detected");
        }
        if (ch_offs[i] == __builtin_offsetof(SynthEnt, ch2)) found_ch2 = 1;
        if (ch_offs[i] == __builtin_offsetof(SynthEnt, hub)) found_hub = 1;
        if (ch_offs[i] == __builtin_offsetof(SynthEnt, vec_beg)) found_vbeg = 1;
        if (ch_offs[i] == __builtin_offsetof(SynthEnt, vec_end) ||
            ch_offs[i] == __builtin_offsetof(SynthEnt, vec_cap)) found_vtail = 1;
    }
    CHECK(found_ch1 && found_ch2 && found_vbeg && !found_hub && !found_vtail,
          "found ch1+ch2+vbeg and rejected shared hub & vector tail");

    for (int i = 0; i < N; i++) {
        free((void *)ents[i]->vec_beg);
        free(ents[i]->ch1->sub);
        free(ents[i]->ch1);
        free(ents[i]->ch2);
        free(ents[i]);
    }
    free(shared_hub);

    printf("universal: OK\n");
    return 0;
}
