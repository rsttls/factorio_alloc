#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "fa_test_api.h"

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); \
        return 1; \
    } \
} while (0)

int main(void) {
    int32_t (*fn_cb_thunk)(const uint8_t *) = dlsym(RTLD_DEFAULT, "fa_test_cb_decode_thunk");
    int (*fn_cb_stress)(void) = dlsym(RTLD_DEFAULT, "fa_test_cb_vt_stress");
    int (*fn_scout_life)(void) = dlsym(RTLD_DEFAULT, "fa_test_scout_lifecycle");
    size_t (*fn_remap_2m)(uintptr_t, uintptr_t, int) = dlsym(RTLD_DEFAULT, "fa_test_remap_2m");
    int (*fn_pgsp_e2e)(const char *) = dlsym(RTLD_DEFAULT, "fa_test_pgsp_e2e");
    int (*fn_check)(void) = dlsym(RTLD_DEFAULT, "fa_test_check_heap");
    CHECK(fn_cb_thunk && fn_cb_stress && fn_scout_life && fn_remap_2m && fn_pgsp_e2e && fn_check,
          "feature test hooks missing");

    // 1. cb_decode_thunk_delta hardening (M6)
    CHECK(fn_cb_thunk(NULL) == 0, "NULL thunk returns 0");
    const uint8_t th_ok[] = { 0x48, 0x81, 0xef, 0x00, 0x02, 0x00, 0x00, 0xe9, 0x00, 0x00, 0x00, 0x00 };
    CHECK(fn_cb_thunk(th_ok) == -512, "sub rdi, 512 + jmp");
    const uint8_t th_endbr[] = { 0xf3, 0x0f, 0x1e, 0xfa, 0x48, 0x83, 0xef, 0x10, 0xe9, 0x00, 0x00, 0x00, 0x00 };
    CHECK(fn_cb_thunk(th_endbr) == -16, "endbr64 + sub rdi, 16 + jmp");
    const uint8_t th_nojmp[] = { 0x48, 0x83, 0xef, 0x10, 0xc3 };
    CHECK(fn_cb_thunk(th_nojmp) == 0, "non-jmp thunk rejected");
    const uint8_t th_intmin[] = { 0x48, 0x81, 0xef, 0x00, 0x00, 0x00, 0x80, 0xe9, 0x00, 0x00, 0x00, 0x00 };
    CHECK(fn_cb_thunk(th_intmin) == 0, "INT32_MIN thunk rejected");

    // 2. Multi-worker cb_vt_cache collision test (H2)
    CHECK(fn_cb_stress() == 0, "cb_vt_cache multi-worker stress");

    // 3. FA_SCOUT repeated start/shutdown lifecycle stress (H1 Dekker deadlock)
    CHECK(fn_scout_life() == 0, "scout lifecycle stress");

    // 4. remap_range_2m check on anonymous 2 MiB region
    void *mem = mmap(NULL, 4UL << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(mem != MAP_FAILED, "mmap 4MiB");
    uintptr_t s = ((uintptr_t)mem + (2UL << 20) - 1UL) & ~((2UL << 20) - 1UL);
    memset((void *)s, 0x42, 2UL << 20);
    (void)fn_remap_2m(s, s + (2UL << 20), PROT_READ | PROT_WRITE);
    CHECK(*(volatile uint8_t *)s == 0x42, "remap_range_2m preserves data");
    munmap(mem, 4UL << 20);

    // 5. PGSP corrupt profile rejection + write_profile + heap check (H4/H5/H6)
    char tmpl[] = "/tmp/fa_pgsp_test_XXXXXX";
    int fd = mkstemp(tmpl);
    CHECK(fd >= 0, "mkstemp");
    close(fd);
    CHECK(fn_pgsp_e2e(tmpl) == 0, "PGSP E2E check");

    CHECK(fn_check() == 0, "final heap check");
    printf("features: OK\n");
    return 0;
}
