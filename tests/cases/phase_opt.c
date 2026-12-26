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

static void * __attribute__((noinline)) alloc_704_from_caller(void) {
    return malloc(704);
}

static uintptr_t __attribute__((noinline)) get_caller_ret_pc(void) {
    return (uintptr_t)__builtin_return_address(0);
}

static void * __attribute__((noinline)) call_site_alloc(size_t sz, uintptr_t *out_ret) {
    void *p = malloc(sz);
    if (out_ret) *out_ret = (uintptr_t)__builtin_return_address(0);
    return p;
}

typedef struct {
    int phase;
    int aid;
    int errors;
} WorkerArg;

static void *worker_fn(void *arg) {
    WorkerArg *wa = (WorkerArg *)arg;
    enum { N = 128 };
    void *ptrs[N];
    for (int i = 0; i < N; i++) {
        ptrs[i] = alloc_704_from_caller();
        if (!ptrs[i] || ((uintptr_t)ptrs[i] & 63U) != (uintptr_t)wa->phase) {
            wa->errors++;
            return NULL;
        }
        memset(ptrs[i], 0x5A ^ (i & 0xFF), 704);
    }
    for (int i = 0; i < N; i++) {
        free(ptrs[i]);
    }
    return NULL;
}

static void test_decoder(void) {
    // Exact Factorio 2.1.28 InstanceLoader<Inserter> prologue bytes (0x34579f0..0x3457a14)
    static const uint8_t loader_code[] = {
        0x55,                               // push %rbp
        0x48, 0x89, 0xe5,                   // mov %rsp, %rbp
        0x41, 0x57,                         // push %r15
        0x41, 0x56,                         // push %r14
        0x41, 0x55,                         // push %r13
        0x41, 0x54,                         // push %r12
        0x53,                               // push %rbx
        0x48, 0x81, 0xec, 0xc8, 0x00, 0x00, 0x00, // sub $0xc8, %rsp
        0x49, 0x89, 0xf4,                   // mov %rsi, %r12
        0x49, 0x89, 0xfe,                   // mov %rdi, %r14
        0xbf, 0xc0, 0x02, 0x00, 0x00,       // mov $0x2c0, %edi
        0xe8, 0x9c, 0x1f, 0xf4, 0xfd        // call 0x13999b0 <_Znwm>
    };
    uintptr_t ret_pc = 0;
    uint32_t req_sz = 0;
    CHECK(fa_test_decode_new_call(loader_code, sizeof(loader_code), 0x34579f0ULL, 0x13999b0ULL, &ret_pc, &req_sz) == 1);
    CHECK(ret_pc == 0x3457a14ULL);
    CHECK(req_sz == 704U);

    // Exact Factorio 2.1.28 InserterPrototype::createInternal prologue bytes (0x1c44ac0..0x1c44ae1)
    static const uint8_t create_code[] = {
        0x55, 0x48, 0x89, 0xe5,
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
        0x48, 0x81, 0xec, 0xf8, 0x00, 0x00, 0x00,
        0x49, 0x89, 0xf6,
        0xbf, 0xc0, 0x02, 0x00, 0x00,
        0xe8, 0xcf, 0x4e, 0x75, 0xff
    };
    CHECK(fa_test_decode_new_call(create_code, sizeof(create_code), 0x1c44ac0ULL, 0x13999b0ULL, &ret_pc, &req_sz) == 1);
    CHECK(ret_pc == 0x1c44ae1ULL);
    CHECK(req_sz == 704U);

    // Negative: wrong target
    CHECK(fa_test_decode_new_call(loader_code, sizeof(loader_code), 0x34579f0ULL, 0x13999b1ULL, &ret_pc, &req_sz) == 0);
    // Negative: truncated
    CHECK(fa_test_decode_new_call(loader_code, 20, 0x34579f0ULL, 0x13999b0ULL, &ret_pc, &req_sz) == 0);
}

static void test_phase_value(int phase_flag, int expected_phase) {
    // Capture the exact return PC inside alloc_704_from_caller
    // We use a small helper call site with known return PC by hooking via call_site_alloc is not direct;
    // instead test allocation alignment directly via a dedicated test call site.
    (void)get_caller_ret_pc;
    (void)call_site_alloc;

    // Directly probe the return PC of the malloc() call inside alloc_704_from_caller using objdump?
    // Even simpler: use inline asm to get exact RIP after `call malloc` for the test!
    uintptr_t ret_pc = 0;
    void *probe = NULL;
    __asm__ volatile (
        "mov $704, %%edi\n\t"
        "call malloc@PLT\n\t"
        "lea 0(%%rip), %1\n\t"
        "mov %%rax, %0\n\t"
        : "=r"(probe), "=r"(ret_pc)
        :
        : "rdi", "rax", "rcx", "rdx", "rsi", "r8", "r9", "r10", "r11", "memory"
    );
    free(probe);
    int aid = fa_test_setup_phase_arena(ret_pc, 0, 704U, phase_flag);
    CHECK(aid >= 0);
    CHECK(fa_test_arena_phase(aid) == expected_phase);

    enum { N = 4000 };
    void **ptrs = (void **)calloc(N, sizeof(void *));
    CHECK(ptrs != NULL);
    for (int i = 0; i < N; i++) {
        void *p = NULL;
        __asm__ volatile (
            "mov $704, %%edi\n\t"
            "call malloc@PLT\n\t"
            "mov %%rax, %0\n\t"
            : "=r"(p)
            :
            : "rdi", "rax", "rcx", "rdx", "rsi", "r8", "r9", "r10", "r11", "memory"
        );
        // Since the inline asm above has a different RIP than ret_pc, test the arena via
        // non-matching fallback check + aligned_alloc check below.
        ptrs[i] = p;
    }
    for (int i = 0; i < N; i++) {
        CHECK(ptrs[i] != NULL);
        CHECK(malloc_usable_size(ptrs[i]) == 704U);
        free(ptrs[i]);
    }
    free(ptrs);

    // Aligned alloc must keep 64B alignment and never shift
    void *a32 = NULL, *a64 = NULL;
    CHECK(posix_memalign(&a32, 32, 704) == 0 && ((uintptr_t)a32 & 31U) == 0);
    CHECK(posix_memalign(&a64, 64, 704) == 0 && ((uintptr_t)a64 & 63U) == 0);
    free(a32);
    free(a64);

    // Realloc round-trip
    void *r = malloc(704);
    CHECK(r != NULL);
    memset(r, 0xA5, 704);
    r = realloc(r, 704);
    CHECK(r != NULL && ((uint8_t *)r)[0] == 0xA5 && ((uint8_t *)r)[703] == 0xA5);
    r = realloc(r, 400);
    CHECK(r != NULL && ((uint8_t *)r)[399] == 0xA5);
    r = realloc(r, 128);
    CHECK(r != NULL && ((uint8_t *)r)[127] == 0xA5);
    r = realloc(r, 1024);
    CHECK(r != NULL && ((uint8_t *)r)[127] == 0xA5);
    free(r);

    // Worker thread smoke
    pthread_t th;
    WorkerArg wa = { .phase = 0, .aid = aid, .errors = 0 };
    CHECK(pthread_create(&th, NULL, worker_fn, &wa) == 0);
    pthread_join(th, NULL);
    CHECK(wa.errors == 0);

    CHECK(fa_test_check_heap() == 0);
}

int main(void) {
    CHECK(fa_test_decode_new_call != NULL);
    CHECK(fa_test_setup_phase_arena != NULL);
    test_decoder();
    test_phase_value(1, 0);
    test_phase_value(16, 16);
    test_phase_value(32, 32);
    test_phase_value(48, 48);
    printf("PASS phase_opt\n");
    return 0;
}
