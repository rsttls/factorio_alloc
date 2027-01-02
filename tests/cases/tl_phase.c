#define _GNU_SOURCE
#include <malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FA_TEST_HOOK __attribute__((weak))
#include "fa_test_api.h"

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static int cmp_uintptr(const void *a, const void *b) {
    uintptr_t x = *(const uintptr_t *)a;
    uintptr_t y = *(const uintptr_t *)b;
    return (x > y) - (x < y);
}

static __thread volatile int tl_site_tag;

static void * __attribute__((noinline, aligned(512))) tl_site_1(size_t sz) {
    tl_site_tag = 1;
    void *p = malloc(sz);
    tl_site_tag += 1;
    __asm__ volatile("" : "+r"(p));
    return p;
}

static void * __attribute__((noinline, aligned(512))) tl_site_2(size_t sz) {
    tl_site_tag = 2;
    void *p = malloc(sz);
    tl_site_tag += 1;
    __asm__ volatile("" : "+r"(p));
    return p;
}

static void * __attribute__((noinline, aligned(512))) other_site_312(size_t sz) {
    tl_site_tag = 3;
    void *p = malloc(sz);
    tl_site_tag += 1;
    __asm__ volatile("" : "+r"(p));
    return p;
}

static uintptr_t capture_site_pc(void *(*fn)(size_t)) {
    void *last = NULL;
    for (int i = 0; i < 40; i++) {
        void *p = fn(312);
        CHECK(p != NULL);
        if (last) free(last);
        last = p;
    }
    int aid = fa_test_arena_of(last);
    CHECK(aid >= 0 && fa_test_arena_dedicated(aid));
    uintptr_t pc = fa_test_arena_caller_pc(aid);
    free(last);
    return pc;
}

static void test_decoder(void) {
    const uintptr_t base = 0x1957e50ULL;
    const uintptr_t znwm = 0x13999b0ULL;
    const uintptr_t ctor = 0x1959f70ULL;
    uintptr_t out[8];

    // Exact Factorio 2.1.28 TransportLine::unmergeTransportLine bytes (0x1957e5c..0x1957e78)
    static const uint8_t unmerge_code[] = {
        0xbf, 0x38, 0x01, 0x00, 0x00,       // mov $0x138, %edi
        0xe8, 0x4a, 0x1b, 0xa4, 0xff,       // call _Znwm (ret = base+0x16 = 0x1957e66)
        0x49, 0x89, 0xc4,                   // mov %rax, %r12
        0x49, 0x8b, 0x57, 0x28,             // mov 0x28(%r15), %rdx
        0x48, 0x89, 0xc7,                   // mov %rax, %rdi
        0x4c, 0x89, 0xf6,                   // mov %r14, %rsi
        0xe8, 0xf8, 0x20, 0x00, 0x00,       // call TransportLine::TransportLine
    };
    memset(out, 0, sizeof(out));
    uint32_t n = fa_test_decode_tl_new_sites(unmerge_code, sizeof(unmerge_code),
                                             0x1957e5cULL, znwm, ctor, out, 8);
    CHECK(n == 1U && out[0] == 0x1957e66ULL);

    // Exact Factorio 2.1.28 TransportBeltConnectable loading ctor (2 sites: 0x326daed, 0x326db53)
    static const uint8_t tbc_two_sites[] = {
        0xbf, 0x38, 0x01, 0x00, 0x00,       // mov $0x138, %edi
        0xe8, 0xc3, 0xbe, 0x12, 0xfe,       // call _Znwm (0x326daed)
        0x49, 0x89, 0xc7,                   // mov %rax, %r15
        0x48, 0x89, 0xc7,                   // mov %rax, %rdi
        0x48, 0x8d, 0xb3, 0xd8, 0x00, 0x00, 0x00, // lea 0xd8(%rbx), %rsi
        0x31, 0xd2,                         // xor %edx, %edx
        0xe8, 0x6f, 0xc4, 0x6e, 0xfe,       // call TransportLine::TransportLine
        0xbf, 0x38, 0x01, 0x00, 0x00,       // mov $0x138, %edi
        0xe8, 0xa5, 0xbe, 0x12, 0xfe,       // call _Znwm (0x326db0b)
        0x49, 0x89, 0xc7,                   // mov %rax, %r15
        0x48, 0x89, 0xc7,                   // mov %rax, %rdi
        0x48, 0x8d, 0xb3, 0x00, 0x01, 0x00, 0x00, // lea 0x100(%rbx), %rsi
        0x31, 0xd2,                         // xor %edx, %edx
        0xe8, 0x51, 0xc4, 0x6e, 0xfe,       // call TransportLine::TransportLine
    };
    n = fa_test_decode_tl_new_sites(tbc_two_sites, sizeof(tbc_two_sites),
                                    0x326dae3ULL, znwm, ctor, out, 8);
    CHECK(n == 2U && out[0] == 0x326daedULL && out[1] == 0x326db0bULL);

    // max_sites cap
    n = fa_test_decode_tl_new_sites(tbc_two_sites, sizeof(tbc_two_sites),
                                    0x326dae3ULL, znwm, ctor, out, 1);
    CHECK(n == 1U && out[0] == 0x326daedULL);

    // Negative: wrong size (0x140 instead of 0x138)
    uint8_t wrong_sz[sizeof(unmerge_code)];
    memcpy(wrong_sz, unmerge_code, sizeof(unmerge_code));
    wrong_sz[1] = 0x40;
    CHECK(fa_test_decode_tl_new_sites(wrong_sz, sizeof(wrong_sz), 0x1957e5cULL, znwm, ctor, out, 8) == 0U);

    // Negative: wrong _Znwm target
    CHECK(fa_test_decode_tl_new_sites(unmerge_code, sizeof(unmerge_code), 0x1957e5cULL, znwm + 1, ctor, out, 8) == 0U);

    // Negative: wrong ctor target (e.g. TransportLineRecord without ctor call)
    CHECK(fa_test_decode_tl_new_sites(unmerge_code, sizeof(unmerge_code), 0x1957e5cULL, znwm, ctor + 1, out, 8) == 0U);

    // Negative: truncated before ctor call
    CHECK(fa_test_decode_tl_new_sites(unmerge_code, 16, 0x1957e5cULL, znwm, ctor, out, 8) == 0U);

    // Negative: inlined record init (no call to TransportLine::TransportLine)
    static const uint8_t record_code[] = {
        0xbf, 0x38, 0x01, 0x00, 0x00,
        0xe8, 0x4a, 0x1b, 0xa4, 0xff,
        0x49, 0x89, 0xc4,
        0x48, 0x83, 0xc0, 0x08,
        0x49, 0x89, 0x44, 0x24, 0x08,
        0xc3,
    };
    CHECK(fa_test_decode_tl_new_sites(record_code, sizeof(record_code), 0x1957e5cULL, znwm, ctor, out, 8) == 0U);
    (void)base;
}

typedef struct {
    int aid;
    int expected_phase;
    int errors;
} WorkerArg;

static void *worker_fn(void *arg) {
    WorkerArg *wa = (WorkerArg *)arg;
    enum { N = 512 };
    void *ptrs[N];
    for (int i = 0; i < N; i++) {
        ptrs[i] = (i & 1) ? tl_site_2(312) : tl_site_1(312);
        if (!ptrs[i] ||
            fa_test_arena_of(ptrs[i]) != wa->aid ||
            ((uintptr_t)ptrs[i] & 63U) != (uintptr_t)wa->expected_phase ||
            malloc_usable_size(ptrs[i]) != 320U) {
            wa->errors++;
            return NULL;
        }
        memset(ptrs[i], 0x3C ^ (i & 0xFF), 312);
    }
    for (int i = 0; i < N; i++) {
        uint8_t want = (uint8_t)(0x3C ^ (i & 0xFF));
        const uint8_t *b = (const uint8_t *)ptrs[i];
        if (b[0] != want || b[155] != want || b[311] != want) {
            wa->errors++;
            return NULL;
        }
        free(ptrs[i]);
    }
    return NULL;
}

static void test_phase_mode(const uintptr_t pcs[2], int flag, int expected_phase) {
    int aid = fa_test_setup_tl_phase(pcs, 2, flag);
    CHECK(aid >= 0);
    CHECK(fa_test_arena_phase(aid) == expected_phase);

    enum { N = 4000 };
    uintptr_t *ptrs = (uintptr_t *)calloc(N, sizeof(uintptr_t));
    uintptr_t *sorted = (uintptr_t *)calloc(N, sizeof(uintptr_t));
    CHECK(ptrs != NULL && sorted != NULL);

    for (int i = 0; i < N; i++) {
        void *p = (i & 1) ? tl_site_2(312) : tl_site_1(312);
        CHECK(p != NULL);
        CHECK(fa_test_arena_of(p) == aid);
        CHECK(((uintptr_t)p & 63U) == (uintptr_t)expected_phase);
        CHECK(malloc_usable_size(p) == 320U);
        memset(p, (uint8_t)(i & 0xFF), 312);
        ptrs[i] = (uintptr_t)p;
    }

    memcpy(sorted, ptrs, N * sizeof(uintptr_t));
    qsort(sorted, N, sizeof(uintptr_t), cmp_uintptr);
    for (int i = 1; i < N; i++) {
        CHECK(sorted[i] - sorted[i - 1] >= 320U);
    }
    for (int i = 0; i < N; i++) {
        uint8_t want = (uint8_t)(i & 0xFF);
        const uint8_t *b = (const uint8_t *)ptrs[i];
        CHECK(b[0] == want && b[248] == want && b[256] == want && b[311] == want);
    }

    // Exclusions: other caller PC, wrong sizes, stronger alignment
    void *other = other_site_312(312);
    CHECK(other != NULL && fa_test_arena_of(other) != aid);
    free(other);

    void *s304 = tl_site_1(304);
    void *s320 = tl_site_1(320);
    CHECK(s304 != NULL && fa_test_arena_of(s304) != aid);
    CHECK(s320 != NULL && fa_test_arena_of(s320) != aid);
    free(s304);
    free(s320);

    void *a32 = NULL, *a64 = NULL;
    CHECK(posix_memalign(&a32, 32, 312) == 0 && ((uintptr_t)a32 & 31U) == 0 && fa_test_arena_of(a32) != aid);
    CHECK(posix_memalign(&a64, 64, 312) == 0 && ((uintptr_t)a64 & 63U) == 0 && fa_test_arena_of(a64) != aid);
    free(a32);
    free(a64);

    // Realloc round-trip from phased allocation
    void *r = tl_site_1(312);
    CHECK(r != NULL && fa_test_arena_of(r) == aid);
    memset(r, 0xA5, 312);
    r = realloc(r, 312);
    CHECK(r != NULL && ((uint8_t *)r)[0] == 0xA5 && ((uint8_t *)r)[311] == 0xA5);
    r = realloc(r, 256);
    CHECK(r != NULL && ((uint8_t *)r)[255] == 0xA5);
    r = realloc(r, 128);
    CHECK(r != NULL && ((uint8_t *)r)[127] == 0xA5);
    r = realloc(r, 1024);
    CHECK(r != NULL && ((uint8_t *)r)[127] == 0xA5);
    free(r);

    for (int i = 0; i < N; i++) {
        free((void *)ptrs[i]);
    }
    free(ptrs);
    free(sorted);
    CHECK(fa_test_check_heap() == 0);
}

int main(void) {
    CHECK(fa_test_decode_tl_new_sites != NULL);
    CHECK(fa_test_setup_tl_phase != NULL);
    CHECK(fa_test_reset_tl_phase != NULL);
    CHECK(fa_test_arena_caller_pc != NULL);

    test_decoder();

    uintptr_t pcs[2];
    pcs[0] = capture_site_pc(tl_site_1);
    pcs[1] = capture_site_pc(tl_site_2);
    CHECK(pcs[0] != 0 && pcs[1] != 0 && pcs[0] != pcs[1]);

    // Invalid flags
    CHECK(fa_test_setup_tl_phase(pcs, 2, 0) == -1);
    CHECK(fa_test_setup_tl_phase(pcs, 2, -1) == -1);
    CHECK(fa_test_setup_tl_phase(pcs, 2, 3) == -1);
    CHECK(fa_test_setup_tl_phase(pcs, 2, 64) == -1);

    test_phase_mode(pcs, 2, 0);
    test_phase_mode(pcs, 16, 16);
    test_phase_mode(pcs, 32, 32);
    test_phase_mode(pcs, 1, 48);
    test_phase_mode(pcs, 48, 48);

    // Multi-threaded stress at phase 48
    int aid = fa_test_setup_tl_phase(pcs, 2, 1);
    CHECK(aid >= 0 && fa_test_arena_phase(aid) == 48);
    pthread_t th[4];
    WorkerArg wa[4];
    for (int i = 0; i < 4; i++) {
        wa[i].aid = aid;
        wa[i].expected_phase = 48;
        wa[i].errors = 0;
        CHECK(pthread_create(&th[i], NULL, worker_fn, &wa[i]) == 0);
    }
    for (int i = 0; i < 4; i++) {
        pthread_join(th[i], NULL);
        CHECK(wa[i].errors == 0);
    }

    fa_test_reset_tl_phase();
    CHECK(fa_test_check_heap() == 0);
    printf("PASS tl_phase\n");
    return 0;
}
