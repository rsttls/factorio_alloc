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
    void *leaf;
    uint64_t pad[3];
} Sub2Leaf;

typedef struct {
    Sub2Leaf *sub2;
    uint64_t pad[7];
} SubLeaf;

typedef struct {
    SubLeaf *sub;
    uint64_t pad[15];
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
    int (*fn_dec_tlm_full)(const uint8_t *, size_t, uintptr_t, uintptr_t, uintptr_t,
                           uint32_t *, int32_t *, uintptr_t *) =
        dlsym(RTLD_DEFAULT, "fa_test_decode_tlm2x_full");
    int (*fn_dec_enm)(const uint8_t *, size_t, int, uint32_t *, int *) =
        dlsym(RTLD_DEFAULT, "fa_test_decode_enm");
    int (*fn_dec_ffm)(const uint8_t *, size_t, uintptr_t, uint32_t *, int *) =
        dlsym(RTLD_DEFAULT, "fa_test_decode_ffm");
    int (*fn_cal_list)(const void *, const void *, int, uint16_t *, uint16_t *, uint8_t *, uint16_t *, uint8_t *, uint16_t *) =
        dlsym(RTLD_DEFAULT, "fa_test_calibrate_list_ext");
    int (*fn_cal_arr)(void *const *, size_t, int, uint16_t *, uint8_t *, uint16_t *, uint8_t *, uint8_t *) =
        dlsym(RTLD_DEFAULT, "fa_test_calibrate_ptr_array");
    int (*fn_tramp)(uintptr_t, size_t, void *, void **) = dlsym(RTLD_DEFAULT, "fa_test_install_trampoline");
    int (*fn_detour)(uintptr_t, size_t, void *) = dlsym(RTLD_DEFAULT, "fa_test_install_detour");
    CHECK(fn_prologue && fn_dec_len && fn_parse_eol && fn_dec_cbm && fn_dec_cbm_fin &&
          fn_dec_goocb && fn_dec_tlm_full && fn_dec_enm && fn_dec_ffm &&
          fn_cal_list && fn_cal_arr && fn_tramp && fn_detour,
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

    // 5. Synthetic object-graph auto-calibration (node_off, 1-hop, 2-hop, 3-hop, hub rejection)
    const int N = 32;
    SimpleChild *shared_hub = (SimpleChild *)calloc(1, sizeof(SimpleChild));
    SynthEnt *ents[N];
    ListNode sent = {NULL, NULL};
    ListNode *prev = &sent;
    for (int i = 0; i < N; i++) {
        ents[i] = (SynthEnt *)calloc(1, sizeof(SynthEnt));
        ents[i]->ch1 = (ChildWithSub *)calloc(1, sizeof(ChildWithSub));
        ents[i]->ch1->sub = (SubLeaf *)calloc(1, sizeof(SubLeaf));
        ents[i]->ch1->sub->sub2 = (Sub2Leaf *)calloc(1, sizeof(Sub2Leaf));
        ents[i]->ch1->sub->sub2->leaf = ents[i]; // unique non-null leaf so Sub2Leaf isn't identical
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
    uint8_t nch = 0, ch_sub[6] = {0}, ch_sub2[6] = {0};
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

    // 6. Pointer-array auto-calibration + 3-hop detection
    void **ent_ptrs = (void **)malloc((size_t)N * sizeof(void *));
    CHECK(ent_ptrs != NULL, "malloc ent_ptrs");
    for (int i = 0; i < N; i++) ent_ptrs[i] = ents[i];
    memset(ch_offs, 0, sizeof(ch_offs));
    memset(ch_sub, 0, sizeof(ch_sub));
    memset(ch_sub2, 0, sizeof(ch_sub2));
    CHECK(fn_cal_arr(ent_ptrs, N, 0, &body, &nch, ch_offs, ch_sub, ch_sub2) == 1,
          "calibrate synthetic pointer array");
    free(ent_ptrs);
    int arr_ch1 = 0, arr_sub2 = 0, arr_hub = 0;
    for (uint8_t i = 0; i < nch; i++) {
        if (ch_offs[i] == __builtin_offsetof(SynthEnt, ch1)) {
            arr_ch1 = 1;
            if (ch_sub[i] == 1 && ch_sub2[i] == 1) arr_sub2 = 1;
        }
        if (ch_offs[i] == __builtin_offsetof(SynthEnt, hub)) arr_hub = 1;
    }
    CHECK(arr_ch1 && arr_sub2 && !arr_hub, "ptr-array 3-hop detected and hub rejected");

    // 7. ENM 2.1.28 (Mode 1), 2.0.77 (Mode 2), and 1.1.110 (Mode 2) decoder tests
    const uint8_t enm21[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
        0x48, 0x81, 0xec, 0x48, 0x01, 0x00, 0x00,
        0xb0, 0x01, 0x86, 0x87, 0x90, 0x00, 0x00, 0x00,
        0x49, 0x89, 0xfc,
        0x49, 0x8d, 0x44, 0x24, 0x28,
        0x49, 0x8b, 0x4c, 0x24, 0x28,
        0x48, 0x8d, 0x41, 0x10,
        0x4c, 0x8b, 0x71, 0x10,
        0x4d, 0x8b, 0x6e, 0x38,
        0x49, 0x8b, 0x46, 0x40,
        0x49, 0x8b, 0x7d, 0x00,       // mov 0x0(%r13), %rdi
        0x48, 0x8b, 0x47, 0x28,       // mov 0x28(%rdi), %rax
        0x48, 0x8b, 0x4f, 0x30,       // mov 0x30(%rdi), %rcx
        0x48, 0x83, 0xc0, 0x30,       // add $0x30, %rax
        0x48, 0x8b, 0x50, 0x08,       // mov 0x08(%rax), %rdx
        0x90, 0x90, 0x90, 0x90
    };
    uint32_t ef[9] = {0};
    int emode = 0;
    CHECK(fn_dec_enm(enm21, sizeof(enm21), 0, ef, &emode) == 1 && emode == 1 &&
          ef[0] == 0x90 && ef[1] == 0x28 && ef[2] == 0x10 && ef[3] == 0x38 && ef[4] == 0x40,
          "decode 2.1.28 ENM Mode 1");
    int (*fn_dec_enm_mem)(const uint8_t *, size_t, int, uint32_t *) =
        dlsym(RTLD_DEFAULT, "fa_test_decode_enm_mem");
    CHECK(fn_dec_enm_mem != NULL, "fa_test_decode_enm_mem missing");
    uint32_t em[4] = {0};
    CHECK(fn_dec_enm_mem(enm21, sizeof(enm21), 0, em) == 1 &&
          em[0] == 0x28 && em[1] == 0x30 && em[2] == 0x30 && em[3] == 0x08,
          "decode 2.1.28 ENM ESG members vector");

    const uint8_t enm20[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
        0x48, 0x83, 0xec, 0x28,
        0xb0, 0x01, 0x86, 0x47, 0x60,
        0x48, 0x89, 0xfb,
        0x4c, 0x8d, 0x73, 0x10,
        0x48, 0x8b, 0x4b, 0x10,
        0x4c, 0x8d, 0x69, 0x10,
        0x4c, 0x8b, 0x71, 0x10,
        0x49, 0x8b, 0x86, 0x70, 0x01, 0x00, 0x00,
        0x4d, 0x8d, 0xbe, 0x60, 0x01, 0x00, 0x00,
        0xe8, 0x00, 0x00, 0x00, 0x00,
        0x48, 0x8b, 0x48, 0x28,
        0x48, 0x8b, 0x50, 0x30,
        0x90, 0x90, 0x90, 0x90, 0x90
    };
    memset(ef, 0, sizeof(ef)); emode = 0;
    CHECK(fn_dec_enm(enm20, sizeof(enm20), 0, ef, &emode) == 1 && emode == 2 &&
          ef[0] == 0x60 && ef[1] == 0x10 && ef[2] == 0x10 &&
          ef[5] == 0x160 && ef[6] == 0x170 && ef[7] == 0x28 && ef[8] == 0x30,
          "decode 2.0.77 ENM Mode 2");

    const uint8_t enm11[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
        0x48, 0x89, 0xfb, 0x48, 0x83, 0xec, 0x38,
        0x4c, 0x8b, 0x3b,
        0x4d, 0x8b, 0x67, 0x10,
        0x4d, 0x8d, 0x6f, 0x10,
        0x49, 0x8b, 0x84, 0x24, 0x70, 0x01, 0x00, 0x00,
        0x49, 0x8d, 0x9c, 0x24, 0x60, 0x01, 0x00, 0x00,
        0x48, 0x8b, 0x78, 0x30,
        0x48, 0x8b, 0x50, 0x28,
        0xe8, 0x00, 0x00, 0x00, 0x00,
        0x90, 0x90, 0x90, 0x90
    };
    memset(ef, 0, sizeof(ef)); emode = 0;
    CHECK(fn_dec_enm(enm11, sizeof(enm11), 1, ef, &emode) == 1 && emode == 2 &&
          ef[0] == 0 && ef[1] == 0 && ef[2] == 0x10 &&
          ef[5] == 0x160 && ef[6] == 0x170 && ef[7] == 0x28 && ef[8] == 0x30,
          "decode 1.1.110 ENM Mode 2");

    // 8. FFM 2.1.28 shrink-wrapped & 2.0.77 clean prologue decoder tests
    const uint8_t ffm21[] = {
        0xb0, 0x01, 0x86, 0x47, 0x18, 0xa8, 0x01, 0x0f, 0x85, 0x2f, 0x00, 0x00, 0x00,
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
        0x48, 0x83, 0xec, 0x38,
        0x48, 0x89, 0xfb,
        0x48, 0x8b, 0x53, 0x28,
        0x48, 0x8b, 0x43, 0x20,
        0x48, 0x8b, 0x1c, 0xf0,
        0x48, 0x8b, 0x83, 0xa8, 0x00, 0x00, 0x00,
        0x48, 0x85, 0xc0,
        0x4c, 0x0f, 0x44, 0xf1,
        0x90, 0xc3, 0x90, 0x90, 0x90
    };
    uint32_t ff[5] = {0};
    int pre_cl = -1;
    CHECK(fn_dec_ffm(ffm21, sizeof(ffm21), 0x100000ULL, ff, &pre_cl) == 1 && pre_cl == 1 &&
          ff[0] == 0x0d && ff[1] == 0x18 && ff[2] == 0x20 && ff[3] == 0x28 && ff[4] == 0xa8,
          "decode 2.1.28 shrink-wrapped FFM");

    const uint8_t ffm20[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
        0x48, 0x83, 0xec, 0x18,
        0xb0, 0x01, 0x86, 0x47, 0x18,
        0x49, 0x89, 0xfd,
        0x49, 0x8b, 0x75, 0x28,
        0x49, 0x8b, 0x45, 0x20,
        0x4c, 0x8b, 0x24, 0xd8,
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
    };
    memset(ff, 0, sizeof(ff)); pre_cl = -1;
    CHECK(fn_dec_ffm(ffm20, sizeof(ffm20), 0x200000ULL, ff, &pre_cl) == 1 && pre_cl == 0 &&
          ff[0] == 0x00 && ff[1] == 0x18 && ff[2] == 0x20 && ff[3] == 0x28 && ff[4] == 0x00,
          "decode 2.0.77 FFM");

    // 9. TLM 2.1.28 full detour decoder test (epilogue before grp_reg load, matching real binary)
    const uint8_t tlm21[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
        0x48, 0x83, 0xec, 0x18,
        0x48, 0x8b, 0x9f, 0x88, 0x00, 0x00, 0x00,
        0x48, 0x8b, 0x8f, 0x90, 0x00, 0x00, 0x00,
        0x48, 0x29, 0xd9,
        0x48, 0x8b, 0x4f, 0x08,
        0x4c, 0x8b, 0xb9, 0x90, 0x01, 0x00, 0x00,
        0x48, 0x6b, 0xc0, 0x38,
        0x48, 0x8d, 0x05, 0x00, 0x10, 0x00, 0x00, // lea 0x1000(%rip), %rax
        0xb8, 0x01, 0x00, 0x00, 0x00,
        0xf0, 0x48, 0x0f, 0xc1, 0x87, 0xc0, 0x00, 0x00, 0x00,
        0x48, 0x8b, 0x4f, 0x28,
        0x48, 0x8b, 0x57, 0x30,
        0x48, 0x29, 0xca,
        0x48, 0xc1, 0xfa, 0x03,
        0x49, 0xc7, 0x45, 0x58, 0x00, 0x00, 0x00, 0x00, // epilogue before grp_reg load
        0x4d, 0x89, 0x65, 0x10,
        0x41, 0x8b, 0x75, 0x38,
        0xe8, 0x00, 0x01, 0x00, 0x00, // call finish
        0x4c, 0x8b, 0x2c, 0xc1,       // mov (%rcx,%rax,8), %r13 (grp_reg)
        0x4d, 0x8d, 0x75, 0x48,
        0x48, 0x83, 0xc7, 0xe8,
        0xe8, 0x00, 0x02, 0x00, 0x00, // call tl_upd
        0xc3
    };
    uint32_t tf[12] = {0};
    int32_t nd = 0;
    uintptr_t cvt = 0;
    uintptr_t tbase = 0x400000ULL;
    size_t off_fin = 0, off_upd = 0, off_lea = 0;
    for (size_t i = 0; i + 5 <= sizeof(tlm21); i++) {
        if (tlm21[i] == 0x48 && tlm21[i+1] == 0x8d && tlm21[i+2] == 0x05) off_lea = i;
        if (tlm21[i] == 0xe8 && tlm21[i+2] == 0x01) off_fin = i;
        if (tlm21[i] == 0xe8 && tlm21[i+2] == 0x02) off_upd = i;
    }
    CHECK(fn_dec_tlm_full(tlm21, sizeof(tlm21), tbase,
                          tbase + off_upd + 5 + 0x200, tbase + off_fin + 5 + 0x100,
                          tf, &nd, &cvt) == 1 &&
          tf[0] == 0x88 && tf[1] == 0x90 && tf[2] == 0x38 &&
          tf[3] == 0x08 && tf[4] == 0x190 && tf[5] == 0xc0 &&
          tf[6] == 0x28 && tf[7] == 0x30 && tf[8] == 0x10 &&
          tf[9] == 0x38 && tf[10] == 0x48 && tf[11] == 0x58 &&
          nd == -0x18 && cvt == tbase + off_lea + 7 + 0x1000,
          "decode 2.1.28 full TLM detour");

    // 9b. TLM H9 regression: earlier store to grp_iter_off (0x30) must NOT alias grp_ctx_off;
    //     offset-0 mov %r12, (%r13) must be decoded as grp_ctx_off == 0.
    const uint8_t tlm_alias[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
        0x48, 0x83, 0xec, 0x18,
        0x48, 0x8b, 0x9f, 0x88, 0x00, 0x00, 0x00,
        0x48, 0x8b, 0x8f, 0x90, 0x00, 0x00, 0x00,
        0x48, 0x29, 0xd9,
        0x48, 0x8b, 0x4f, 0x08,
        0x4c, 0x8b, 0xb9, 0x90, 0x01, 0x00, 0x00,
        0x48, 0x6b, 0xc0, 0x38,
        0x48, 0x8d, 0x05, 0x00, 0x10, 0x00, 0x00,
        0xb8, 0x01, 0x00, 0x00, 0x00,
        0xf0, 0x48, 0x0f, 0xc1, 0x87, 0xc0, 0x00, 0x00, 0x00,
        0x48, 0x8b, 0x4f, 0x28,
        0x48, 0x8b, 0x57, 0x30,
        0x48, 0x29, 0xca,
        0x48, 0xc1, 0xfa, 0x03,
        0x49, 0x89, 0x65, 0x30,                   // decoy store to grp_iter_off (0x30) BEFORE movq $0
        0x49, 0xc7, 0x45, 0x30, 0x00, 0x00, 0x00, 0x00, // movq $0, 0x30(%r13) -> grp_iter_off=0x30
        0x4d, 0x89, 0x65, 0x00,                   // mov %r12, 0x00(%r13) -> grp_ctx_off=0
        0x41, 0x8b, 0x75, 0x38,
        0xe8, 0x00, 0x01, 0x00, 0x00,
        0x4c, 0x8b, 0x2c, 0xc1,
        0x4d, 0x8d, 0x75, 0x48,
        0x48, 0x83, 0xc7, 0xe8,
        0xe8, 0x00, 0x02, 0x00, 0x00,
        0xc3
    };
    memset(tf, 0, sizeof(tf));
    for (size_t i = 0; i + 5 <= sizeof(tlm_alias); i++) {
        if (tlm_alias[i] == 0xe8 && tlm_alias[i+2] == 0x01) off_fin = i;
        if (tlm_alias[i] == 0xe8 && tlm_alias[i+2] == 0x02) off_upd = i;
    }
    CHECK(fn_dec_tlm_full(tlm_alias, sizeof(tlm_alias), tbase,
                          tbase + off_upd + 5 + 0x200, tbase + off_fin + 5 + 0x100,
                          tf, &nd, &cvt) == 1 &&
          tf[8] == 0x00 && tf[11] == 0x30 && tf[8] != tf[11],
          "TLM H9: grp_ctx_off=0 does not alias grp_iter_off=0x30");

    // 10. PGSP Wave-0 ENM (Mode 1 & Mode 2) + FFM walker safety test
    int (*fn_pgsp_walk)(void *, int, void *, uint32_t) =
        dlsym(RTLD_DEFAULT, "fa_test_pgsp_walk_enm_ffm");
    CHECK(fn_pgsp_walk != NULL, "fa_test_pgsp_walk_enm_ffm missing");
    {
        typedef struct { void *next; void *prev; } SNode;
        // Mode 1: ENM -> Net -> Sub -> ESG** vector
        typedef struct {
            SNode node;            // +0x00
            SNode dummy;           // +0x10
            void **esg_b;          // +0x20
            void **esg_e;          // +0x28
        } SSub1;
        typedef struct { SNode node; SNode sub_hdr; } SNet;
        SNet *net1 = (SNet *)calloc(1, sizeof(SNet));
        SSub1 *sub1 = (SSub1 *)calloc(1, sizeof(SSub1));
        void **esg_vec = (void **)calloc(N, sizeof(void *));
        for (int i = 0; i < N; i++) esg_vec[i] = ents[i];
        sub1->esg_b = esg_vec; sub1->esg_e = esg_vec + N;
        sub1->node.next = &net1->sub_hdr; sub1->node.prev = &net1->sub_hdr;
        net1->sub_hdr.next = &sub1->node; net1->sub_hdr.prev = &sub1->node;
        SNode *enm1_hdr = (SNode *)calloc(1, sizeof(SNode));
        enm1_hdr->next = &net1->node; enm1_hdr->prev = &net1->node;
        net1->node.next = enm1_hdr; net1->node.prev = enm1_hdr;

        // FFM: { FluidBox **b, **e }
        struct { void **b; void **e; } ffm = { esg_vec, esg_vec + N };
        CHECK(fn_pgsp_walk(enm1_hdr, 1, &ffm, 0x50) == 1, "PGSP ENM Mode 1 + FFM walk");

        // Mode 2: ENM -> Net -> Sub -> balanced 7-node _Rb_tree -> vector<EES*>
        typedef struct {
            uint64_t color; void *parent; void *left; void *right;
            void *pad; void **vb; void **ve;
        } STrNode;
        typedef struct {
            SNode node; SNode dummy;
            uint64_t hdr_color; void *hdr_parent; void *hdr_left; void *hdr_right;
        } SSub2;
        SSub2 *sub2 = (SSub2 *)calloc(1, sizeof(SSub2));
        STrNode *tn[7];
        for (int ti = 0; ti < 7; ti++) {
            tn[ti] = (STrNode *)calloc(1, sizeof(STrNode));
            tn[ti]->vb = esg_vec; tn[ti]->ve = esg_vec + N;
        }
        // Perfect binary tree: root=3, left=1(0,2), right=5(4,6)
        tn[3]->parent = &sub2->hdr_color; tn[3]->left = tn[1]; tn[3]->right = tn[5];
        tn[1]->parent = tn[3]; tn[1]->left = tn[0]; tn[1]->right = tn[2];
        tn[5]->parent = tn[3]; tn[5]->left = tn[4]; tn[5]->right = tn[6];
        tn[0]->parent = tn[1]; tn[2]->parent = tn[1];
        tn[4]->parent = tn[5]; tn[6]->parent = tn[5];
        sub2->hdr_parent = tn[3]; sub2->hdr_left = tn[0]; sub2->hdr_right = tn[6];
        sub2->node.next = &net1->sub_hdr; sub2->node.prev = &net1->sub_hdr;
        net1->sub_hdr.next = &sub2->node; net1->sub_hdr.prev = &sub2->node;
        CHECK(fn_pgsp_walk(enm1_hdr, 2, NULL, 0) == 1, "PGSP ENM Mode 2 _Rb_tree walk");

        // 11. FA_SCOUT ENM (Mode 1 & Mode 2) + FFM walker safety test
        int (*fn_scout_walk)(void *, int, void *, uint32_t, unsigned long long *) =
            dlsym(RTLD_DEFAULT, "fa_test_scout_walk_enm_ffm");
        CHECK(fn_scout_walk != NULL, "fa_test_scout_walk_enm_ffm missing");
        unsigned long long s_objs = 0;
        CHECK(fn_scout_walk(enm1_hdr, 2, &ffm, 0x50, &s_objs) == 1 &&
              s_objs >= (unsigned long long)(3 * (N * 7 + N)),
              "SCOUT ENM Mode 2 (7-node RB-tree) + FFM walk (modes 1/2/3)");
        sub1->node.next = &net1->sub_hdr; sub1->node.prev = &net1->sub_hdr;
        net1->sub_hdr.next = &sub1->node; net1->sub_hdr.prev = &sub1->node;
        s_objs = 0;
        CHECK(fn_scout_walk(enm1_hdr, 1, NULL, 0, &s_objs) == 1 &&
              s_objs >= (unsigned long long)(3 * N),
              "SCOUT ENM Mode 1 walk (modes 1/2/3)");

        // Large-span (> 64 KiB -> KIND_LARGE_HEAD) pointer array test for FFM/ENM
        void **big_vec = (void **)calloc(10000, sizeof(void *));
        for (int i = 0; i < 10000; i++) big_vec[i] = ents[i % N];
        struct { void **b; void **e; } big_ffm = { big_vec, big_vec + 10000 };
        s_objs = 0;
        CHECK(fn_scout_walk(NULL, 1, &big_ffm, 0x50, &s_objs) == 1 && s_objs == 30000ULL,
              "SCOUT FFM large-span vector walk (modes 1/2/3)");
        free(big_vec);

        for (int ti = 0; ti < 7; ti++) free(tn[ti]);
        free(enm1_hdr); free(sub2); free(esg_vec); free(sub1); free(net1);
    }

    // 12. FA_TL_OPT detour test (live *iter_ptr mutation + batching across modes 1, 2, 3)
    int (*fn_tl_run)(int, int, int *, int *) = dlsym(RTLD_DEFAULT, "fa_test_tl_detour_run");
    CHECK(fn_tl_run != NULL, "fa_test_tl_detour_run missing");
    for (int m = 1; m <= 3; m++) {
        for (int b = 1; b <= 4; b += 3) {
            int vis = 0, fin = 0;
            CHECK(fn_tl_run(m, b, &vis, &fin) == 1 && vis == 4 && fin == 2,
                  "FA_TL_OPT live-iterator mutation & ctx restore");
        }
    }

    // 13. Dual-scout topology selection & SPSC ring 3-hop child chasing test
    int (*fn_pick2)(int *, int *, int *) = dlsym(RTLD_DEFAULT, "fa_test_scout_pick_second_cpu");
    CHECK(fn_pick2 != NULL, "fa_test_scout_pick_second_cpu missing");
    int c0 = -9, c2 = -9, rej = -9;
    CHECK(fn_pick2(&c0, &c2, &rej) == 1 && rej == -1, "scout_pick_second_cpu distinct/reject check");

    int (*fn_dual_ring)(void *, void *, unsigned long long *, unsigned long long *) =
        dlsym(RTLD_DEFAULT, "fa_test_scout_dual_ring");
    CHECK(fn_dual_ring != NULL, "fa_test_scout_dual_ring missing");
    unsigned long long d_ents = 0, d_skips = 0;
    CHECK(fn_dual_ring(sent.next, &sent, &d_ents, &d_skips) == 1 && d_ents == (unsigned long long)(N + 1) && d_skips > 0ULL,
          "dual-scout SPSC ring 3-hop chase & fast-forward skip");

    for (int i = 0; i < N; i++) {
        free((void *)ents[i]->vec_beg);
        free(ents[i]->ch1->sub->sub2);
        free(ents[i]->ch1->sub);
        free(ents[i]->ch1);
        free(ents[i]->ch2);
        free(ents[i]);
    }
    free(shared_hub);

    printf("universal: OK\n");
    return 0;
}
