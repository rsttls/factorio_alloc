// Tests for CB (fa_cb.c) detours, thunks, collisions, and MT stress
#include "common.h"
#include "factorio_image.h"

static void test_real_worker(void) {
    TestImage im;
    if (!load_factorio_image(&im)) return;
    const uint8_t *code = NULL;
    uintptr_t finish = 0;
    size_t len = 0;
    for (size_t i = 0; i < im.count; ++i) {
        const Elf64_Sym *sym = im.symbols + i;
        if (ELF64_ST_TYPE(sym->st_info) != STT_FUNC) continue;
        const char *name = im.names + sym->st_name;
        if (!strcmp(name, "_ZN20MultithreadingOutput6finishEm"))
            finish = (uintptr_t)im.image + sym->st_value;
        if (!strcmp(name, "_ZN22ControlBehaviorManager6updateEj")) {
            code = im.image + sym->st_value;
            len = sym->st_size;
        }
    }
    uint32_t fields[7];
    REQUIRE(code && finish && len && fa_test_decode_cbm(code, len, finish, fields),
            "unrecognized 2.1.28 control behavior worker");
    CHECK(!fa_test_decode_cbm(code, len, finish + 1, fields), "accepted wrong finish target");
    CHECK(!fa_test_decode_cbm(code, len - 1, finish, fields), "accepted truncated worker");
    unload_factorio_image(&im);
}

static void child_cb_null_vt(void) {
    CHECK(fa_test_cb_lookup_null_vt() == 0, "cb_lookup_vt returns 0 for NULL vt");
}

static void test_cb_thunks_and_collisions(void) {
    // NULL and non jmp rejected
    CHECK(fa_test_cb_decode_thunk(NULL) == 0, "cb thunk NULL returns 0");
    const uint8_t bad_nonjmp[] = { 0x48, 0x83, 0xef, 0x40, 0x90, 0xc3 };
    CHECK(fa_test_cb_decode_thunk(bad_nonjmp) == 0, "cb thunk non jmp rejected");

    // INT32_MIN sub rejected
    const uint8_t bad_imin[] = { 0x48, 0x81, 0xef, 0x00, 0x00, 0x00, 0x80, 0xe9, 0,0,0,0 };
    CHECK(fa_test_cb_decode_thunk(bad_imin) == 0, "cb thunk INT32_MIN rejected");

    // Valid add/sub imm8/imm32, endbr64, and indirect ff 20 jmp
    const uint8_t ok_add8[]   = { 0x48, 0x83, 0xc7, 0xc0, 0xeb, 0x00 };
    const uint8_t ok_sub8[]   = { 0xf3, 0x0f, 0x1e, 0xfa, 0x48, 0x83, 0xef, 0x40, 0xff, 0x20 };
    const uint8_t ok_add32[]  = { 0x48, 0x81, 0xc7, 0x00, 0xfe, 0xff, 0xff, 0xe9, 0,0,0,0 };
    const uint8_t ok_sub32[]  = { 0x48, 0x81, 0xef, 0x10, 0x02, 0x00, 0x00, 0xff, 0x25, 0,0,0,0 };
    CHECK(fa_test_cb_decode_thunk(ok_add8)  ==  -64, "cb thunk add imm8");
    CHECK(fa_test_cb_decode_thunk(ok_sub8)  ==  -64, "cb thunk endbr64 sub imm8 ff20");
    CHECK(fa_test_cb_decode_thunk(ok_add32) == -512, "cb thunk add imm32");
    CHECK(fa_test_cb_decode_thunk(ok_sub32) == -528, "cb thunk sub imm32 ff25");

    // Frame pointer thunk with pop rbp (0x5d) or leave (0xc9) before jmp
    const uint8_t fp_thunk[] = { 0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xef, 0x40, 0x5d, 0xe9, 0,0,0,0 };
    const uint8_t fp_leave[] = { 0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xef, 0x40, 0xc9, 0xe9, 0,0,0,0 };
    CHECK(fa_test_cb_decode_thunk(fp_thunk) == -64, "cb thunk frame pointer pop rbp");
    CHECK(fa_test_cb_decode_thunk(fp_leave) == -64, "cb thunk frame pointer leave");
    // The jump of a function that keeps its frame must not become a call target
    const uint8_t fp_kept[] = { 0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xc7, 0x40, 0xeb, 0x10 };
    uintptr_t kept_tgt = 0;
    CHECK(fa_test_cb_decode_thunk_target(fp_kept, &kept_tgt) == 0 && kept_tgt == 0,
          "function with a frame taken for a thunk");

    // Target resolution for jmp rel32 (0xe9), jmp rel8 (0xeb), and indirect (0xff 0x25)
    uintptr_t tgt = 0;
    const uint8_t ok_rel32_tgt[] = { 0x48, 0x81, 0xc7, 0x00, 0xfe, 0xff, 0xff, 0xe9, 0x20, 0x00, 0x00, 0x00 };
    CHECK(fa_test_cb_decode_thunk_target(ok_rel32_tgt, &tgt) == -512 &&
          tgt == (uintptr_t)ok_rel32_tgt + 12U + 0x20U, "cb thunk rel32 target");
    const uint8_t ok_rel8_tgt[] = { 0x48, 0x83, 0xef, 0x40, 0xeb, 0x0c };
    CHECK(fa_test_cb_decode_thunk_target(ok_rel8_tgt, &tgt) == -64 &&
          tgt == (uintptr_t)ok_rel8_tgt + 6U + 0x0cU, "cb thunk rel8 target");
    tgt = 0x1234;
    CHECK(fa_test_cb_decode_thunk_target(ok_sub32, &tgt) == -528 && tgt == 0,
          "cb thunk indirect ff25 target is NULL");

    // Forced exact hash slot collision across 8 worker threads
    CHECK(fa_test_cb_vt_collision_stress() == 0, "cb_lookup_vt exact hash collision stress");

    // NULL vtable lookup returns zero safely without dereferencing
    CHECK(run_in_child(child_cb_null_vt, 10) == CHILD_EXITED_OK,
          "cb_lookup_vt handles NULL vtable safely");
}

static void test_cb_detour_runtime(void) {
    int visits = 0, finishes = 0, errs = 0;

    // Boundary lengths 0, len < d1, len == d1, len == d1 + 1
    int lengths[] = { 0, 8, 16, 17 };
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
        int n = lengths[i];
        CHECK(fa_test_cb_detour_run(1, 0, 64, 16, 10, 4, n, 1, &visits, &finishes, &errs) == 0 &&
              visits == n && finishes >= 1 && errs == 0,
              "cb detour mode 1 n=%d visits=%d finishes=%d errs=%d", n, visits, finishes, errs);
    }

    // A write at k+D2 must not overwrite k, including when stage
    // distances coincide. The second batch ends mid-pipeline.
    const int distances[][3] = {
        {0, 0, 0}, {16, 10, 4}, {31, 31, 31}, {32, 32, 0},
        {64, 31, 7}, {64, 32, 32}, {127, 127, 126}, {128, 128, 128}
    };
    for (int mode = 1; mode <= 2; mode++) {
        for (size_t i = 0; i < sizeof(distances) / sizeof(distances[0]); i++) {
            const int *d = distances[i];
            CHECK(fa_test_cb_detour_run(mode, 0, 128, d[0], d[1], d[2], 203, 1,
                                        &visits, &finishes, &errs) == 0 &&
                  visits == 203 && finishes == 3 && errs == 0,
                  "cb ring mode %d distances %d/%d/%d", mode, d[0], d[1], d[2]);
        }
    }

    CHECK(fa_test_cb_write_gate() == 0, "CB state hint CPU, offset and wire guards");

    // Exercise both state hint settings, including a final eight-item tail.
    const int windows[][3] = { {16, 10, 4}, {16, 10, 6}, {20, 12, 6} };
    for (int batch = 64; batch <= 128; batch *= 2) {
        for (size_t i = 0; i < sizeof(windows) / sizeof(windows[0]); i++) {
            const int *d = windows[i];
            for (int write = 0; write <= 1; write++) {
                CHECK(fa_test_cb_detour_run(2, write, batch, d[0], d[1], d[2],
                                            264, 4, &visits, &finishes, &errs) == 0 &&
                      visits == 264 && finishes == 256 / batch + 1 + 4 && errs == 0,
                      "CB batch %d distances %d/%d/%d write %d",
                      batch, d[0], d[1], d[2], write);
            }
        }
    }

    // Full 512 item multi worker run across modes 1, 2 (NTA), and 3 (bypass)
    for (int mode = 1; mode <= 3; mode++) {
        CHECK(fa_test_cb_detour_run(mode, 1, 64, 16, 10, 4, 512, 4, &visits, &finishes, &errs) == 0 &&
              visits == 512 && finishes >= 8 && errs == 0,
              "cb detour mode %d 4 workers 512 items visits=%d finishes=%d errs=%d",
              mode, visits, finishes, errs);
    }
}

int main(void) {
    if (!has_test_hooks()) {
        printf("detours_cb: needs an FA_TESTING build, skipping\n");
        return test_finish("detours_cb");
    }

    test_real_worker();
    test_cb_thunks_and_collisions();
    test_cb_detour_runtime();

    heap_check("end");
    return test_finish("detours_cb");
}
