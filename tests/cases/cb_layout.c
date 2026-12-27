#include "common.h"
#include "factorio_image.h"

int main(void) {
    int (*claim_worker)(void) = dlsym(RTLD_DEFAULT, "fa_test_cb_claim");
    int (*match)(const uint8_t *, size_t, uintptr_t, int) = dlsym(RTLD_DEFAULT, "fa_test_cb_layout");
    REQUIRE(claim_worker && claim_worker(), "incorrect output slot, batch count or final claim");
    REQUIRE(match, "missing behavior decoder");
    TestImage im;
    if (!load_factorio_image(&im)) return test_finish("cb_layout");
    uint8_t *code = NULL;
    uintptr_t finish = 0;
    size_t len = 0;
    int claim = 0;
    for (size_t i = 0; i < im.count; ++i) {
        const Elf64_Sym *sym = im.symbols + i;
        if (ELF64_ST_TYPE(sym->st_info) != STT_FUNC) continue;
        const char *name = im.names + sym->st_name;
        if (!strcmp(name, "_ZN20MultithreadingOutput6finishEm"))
            finish = (uintptr_t)im.image + sym->st_value;
        if (!strcmp(name, "_ZN22ControlBehaviorManager6updateEj") ||
            !strcmp(name, "_ZN22ControlBehaviorManager6updateEv")) {
            claim = name[strlen(name)-1] == 'v';
            code = im.image + sym->st_value;
            len = sym->st_size;
        }
    }
    // Both symbols are absent on 1.1.
    if (code || finish) {
        REQUIRE(code && finish && match(code, len, finish, claim), "unrecognized worker");
        CHECK(!match(code, len, finish + 1, claim), "accepted wrong finish target");
        CHECK(!match(code, len-1, finish, claim), "accepted truncated worker");
        CHECK(!match(code, len, finish, !claim), "accepted wrong worker ABI");
        if (claim) {
            code[0x1e] ^= 8;
            CHECK(!match(code, len, finish, claim), "accepted changed worker index offset");
        }
    }
    unload_factorio_image(&im);
    return test_finish("cb_layout");
}
