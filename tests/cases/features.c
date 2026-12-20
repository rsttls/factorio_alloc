// Core feature tests using weak typed hooks from common.h
#include "common.h"

int main(void) {
    if (!has_test_hooks()) {
        printf("features: needs an FA_TESTING build, skipping\n");
        return test_finish("features");
    }

    // Thunk delta hardening checks
    CHECK(fa_test_cb_decode_thunk(NULL) == 0, "NULL thunk returns 0");
    const uint8_t th_ok[] = { 0x48, 0x81, 0xef, 0x00, 0x02, 0x00, 0x00, 0xe9, 0x00, 0x00, 0x00, 0x00 };
    CHECK(fa_test_cb_decode_thunk(th_ok) == -512, "sub rdi 512 + jmp");
    const uint8_t th_endbr[] = { 0xf3, 0x0f, 0x1e, 0xfa, 0x48, 0x83, 0xef, 0x10, 0xe9, 0x00, 0x00, 0x00, 0x00 };
    CHECK(fa_test_cb_decode_thunk(th_endbr) == -16, "endbr64 + sub rdi 16 + jmp");
    const uint8_t th_nojmp[] = { 0x48, 0x83, 0xef, 0x10, 0xc3 };
    CHECK(fa_test_cb_decode_thunk(th_nojmp) == 0, "non jmp thunk rejected");
    const uint8_t th_intmin[] = { 0x48, 0x81, 0xef, 0x00, 0x00, 0x00, 0x80, 0xe9, 0x00, 0x00, 0x00, 0x00 };
    CHECK(fa_test_cb_decode_thunk(th_intmin) == 0, "INT32_MIN thunk rejected");

    // Multi worker cb_vt_cache collision stress
    CHECK(fa_test_cb_vt_stress() == 0, "cb_vt_cache multi worker stress");

    // Repeated scout start and shutdown lifecycle stress
    CHECK(fa_test_scout_lifecycle() == 0, "scout lifecycle stress");

    // Anonymous 2 MiB remap preserves all bytes and returns 0 or 2 MiB
    void *mem = mmap(NULL, 4UL << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(mem != MAP_FAILED, "mmap 4 MiB");
    uintptr_t s = ((uintptr_t)mem + (2UL << 20) - 1UL) & ~((2UL << 20) - 1UL);
    memset((void *)s, 0x42, 2UL << 20);
    size_t remapped = fa_test_remap_2m(s, s + (2UL << 20), PROT_READ | PROT_WRITE);
    CHECK(remapped == 0 || remapped == (2UL << 20), "remap_range_2m return %zu", remapped);
    int intact = 1;
    const uint8_t *bp = (const uint8_t *)s;
    for (size_t off = 0; off < (2UL << 20); off += 4096) {
        if (bp[off] != 0x42 || bp[off + 4095] != 0x42) {
            intact = 0;
            break;
        }
    }
    CHECK(intact, "remap_range_2m preserves full 2 MiB");
    munmap(mem, 4UL << 20);

    // PGSP corrupt profile rejection and replay check
    char tmpl[] = "/tmp/fa_pgsp_test_XXXXXX";
    int fd = mkstemp(tmpl);
    REQUIRE(fd >= 0, "mkstemp");
    close(fd);
    CHECK(fa_test_pgsp_e2e(tmpl) == 0, "PGSP E2E check");

    heap_check("end");
    return test_finish("features");
}
