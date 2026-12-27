#include <dlfcn.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

typedef uint64_t (*morton_key_fn)(int32_t, int32_t);
typedef uint8_t  (*radar_bp_fn)(const uint64_t *, const uint64_t *, int32_t, int32_t);
typedef size_t   (*copy_stub_fn)(void *, size_t);
typedef int      (*decode_bp_fn)(const uint8_t *, size_t, uintptr_t);

static uint64_t ref_morton_key(int32_t x, int32_t y) {
    uint32_t ux = (uint32_t)x;
    uint32_t uy = (uint32_t)y;
    uint32_t zx = (ux << 1) ^ (0u - (ux >> 31));
    uint32_t zy = (uy << 1) ^ (0u - (uy >> 31));
    uint64_t key = 0;
    for (int b = 0; b < 32; b++) {
        if (zx & (1u << b)) key |= 1ULL << (2 * b);
        if (zy & (1u << b)) key |= 1ULL << (2 * b + 1);
    }
    return key;
}

static uint8_t ref_being_processed(const uint64_t *begin, const uint64_t *end,
                                   int32_t x, int32_t y) {
    if (begin == end) return 0;
    uint64_t key = ref_morton_key(x, y);
    uint64_t idx = key >> 6;
    uint64_t nwords = (uint64_t)(((intptr_t)end - (intptr_t)begin) >> 3);
    if (idx >= nwords) return 0;
    return (uint8_t)((begin[idx] >> (key & 63U)) & 1ULL);
}

static uint64_t xorshift64(uint64_t *s) {
    uint64_t x = *s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static uint8_t call_stub_dirty_hi(const void *stub, const uint64_t *beg,
                                  const uint64_t *end, int32_t x, int32_t y) {
    uint64_t dx = 0xdeadbeef00000000ULL | (uint32_t)x;
    uint64_t cx = 0xcafebabe00000000ULL | (uint32_t)y;
    uint8_t ret;
    __asm__ volatile (
        "call *%[fn]"
        : "=a"(ret), "+D"(beg), "+S"(end), "+d"(dx), "+c"(cx)
        : [fn]"r"(stub)
        : "r8", "r9", "r10", "r11", "cc", "memory"
    );
    return ret;
}

int main(void) {
    morton_key_fn key_fn = (morton_key_fn)dlsym(RTLD_DEFAULT, "fa_test_radar_morton_key");
    radar_bp_fn   bp_fn  = (radar_bp_fn)dlsym(RTLD_DEFAULT, "fa_test_radar_being_processed");
    copy_stub_fn  cp_fn  = (copy_stub_fn)dlsym(RTLD_DEFAULT, "fa_test_radar_copy_inplace_stub");
    decode_bp_fn  dc_fn  = (decode_bp_fn)dlsym(RTLD_DEFAULT, "fa_test_decode_chart_being_processed");
    if (!key_fn || !bp_fn || !cp_fn || !dc_fn) {
        fprintf(stderr, "FAIL radar_opt: missing test symbols\n");
        return 1;
    }

    // 1. Copy and map the in-place BMI2 stub
    void *stub = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stub == MAP_FAILED) {
        fprintf(stderr, "FAIL radar_opt: mmap failed\n");
        return 1;
    }
    size_t stub_len = cp_fn(stub, 4096);
    if (stub_len == 0 || stub_len > 186) {
        fprintf(stderr, "FAIL radar_opt: bad stub_len=%zu\n", stub_len);
        return 1;
    }
    __builtin___clear_cache((char *)stub, (char *)stub + stub_len);

    // 2. Morton key tests: [-150, 150]^2 + signed extrema + 1M random
    for (int32_t x = -150; x <= 150; x++) {
        for (int32_t y = -150; y <= 150; y++) {
            uint64_t got = key_fn(x, y);
            uint64_t exp = ref_morton_key(x, y);
            if (got != exp) {
                fprintf(stderr, "FAIL key (%d,%d): got=%#llx exp=%#llx\n",
                        x, y, (unsigned long long)got, (unsigned long long)exp);
                return 1;
            }
        }
    }
    const int32_t extrema[] = {INT_MIN, INT_MIN + 1, -1, 0, 1, INT_MAX - 1, INT_MAX};
    const int nextr = (int)(sizeof(extrema) / sizeof(extrema[0]));
    for (int i = 0; i < nextr; i++) {
        for (int j = 0; j < nextr; j++) {
            uint64_t got = key_fn(extrema[i], extrema[j]);
            uint64_t exp = ref_morton_key(extrema[i], extrema[j]);
            if (got != exp) {
                fprintf(stderr, "FAIL extrema key (%d,%d): got=%#llx exp=%#llx\n",
                        extrema[i], extrema[j], (unsigned long long)got, (unsigned long long)exp);
                return 1;
            }
        }
    }

    uint64_t rng = 0x123456789abcdef0ULL;
    for (int i = 0; i < 1000000; i++) {
        uint64_t r = xorshift64(&rng);
        int32_t x = (int32_t)(uint32_t)r;
        int32_t y = (int32_t)(uint32_t)(r >> 32);
        if (key_fn(x, y) != ref_morton_key(x, y)) {
            fprintf(stderr, "FAIL random key (%d,%d)\n", x, y);
            return 1;
        }
    }

    // 3. Empty vector (NULL and non-NULL)
    uint64_t dummy = ~0ULL;
    if (bp_fn(NULL, NULL, 0, 0) != 0 || call_stub_dirty_hi(stub, NULL, NULL, 0, 0) != 0 ||
        bp_fn(&dummy, &dummy, 0, 0) != 0 || call_stub_dirty_hi(stub, &dummy, &dummy, 0, 0) != 0) {
        fprintf(stderr, "FAIL empty vector\n");
        return 1;
    }

    // 4. Lookup equivalence across word counts with dirty upper 32 bits on stub
    const size_t nwords_list[] = {1, 2, 4, 8, 64, 1024};
    uint64_t *buf = (uint64_t *)malloc(1024 * sizeof(uint64_t));
    if (!buf) return 1;
    for (size_t k = 0; k < 1024; k++) buf[k] = xorshift64(&rng);
    buf[0] |= 1ULL;
    buf[0] |= (1ULL << 63);
    buf[1] |= 1ULL;
    buf[1] |= (1ULL << 63);
    buf[1023] |= (1ULL << 63);

    for (size_t ni = 0; ni < sizeof(nwords_list) / sizeof(nwords_list[0]); ni++) {
        size_t nw = nwords_list[ni];
        for (int32_t x = -64; x <= 64; x++) {
            for (int32_t y = -64; y <= 64; y++) {
                uint8_t exp = ref_being_processed(buf, buf + nw, x, y);
                uint8_t g_c = bp_fn(buf, buf + nw, x, y);
                uint8_t g_s = call_stub_dirty_hi(stub, buf, buf + nw, x, y);
                if (g_c != exp || g_s != exp) {
                    fprintf(stderr, "FAIL lookup nw=%zu (%d,%d): exp=%u c=%u stub=%u\n",
                            nw, x, y, exp, g_c, g_s);
                    free(buf);
                    return 1;
                }
            }
        }
    }
    for (int i = 0; i < 200000; i++) {
        uint64_t r = xorshift64(&rng);
        int32_t x = (int32_t)((int32_t)(r & 0x3ff) - 512);
        int32_t y = (int32_t)((int32_t)((r >> 16) & 0x3ff) - 512);
        uint8_t exp = ref_being_processed(buf, buf + 1024, x, y);
        uint8_t g_c = bp_fn(buf, buf + 1024, x, y);
        uint8_t g_s = call_stub_dirty_hi(stub, buf, buf + 1024, x, y);
        if (g_c != exp || g_s != exp) {
            fprintf(stderr, "FAIL rand lookup (%d,%d): exp=%u c=%u stub=%u\n", x, y, exp, g_c, g_s);
            free(buf);
            return 1;
        }
    }
    free(buf);

    // 5. Decoder negative checks
    uint8_t bad[128];
    memset(bad, 0x90, sizeof(bad));
    if (dc_fn(bad, 32, 0x1000) != 0 || dc_fn(bad, sizeof(bad), 0x1000) != 0) {
        fprintf(stderr, "FAIL decoder negative check\n");
        return 1;
    }

    munmap(stub, 4096);
    printf("PASS radar_opt (stub_len=%zu)\n", stub_len);
    return 0;
}
