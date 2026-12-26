#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    uintptr_t craft_addr;
    size_t    craft_len;
    uintptr_t speed_addr;
    size_t    speed_len;
    uintptr_t anim_addr;
    size_t    anim_len;
    uintptr_t jt_addr;
    uintptr_t electric_entry;
    uintptr_t ratio_addr;
    uintptr_t speed_call_addr;
    uintptr_t rejoin_after_anim;
    uintptr_t prod_addr;
    uintptr_t rejoin_after_prod;
    uintptr_t k_10000_addr;
    uintptr_t k_1_0_addr;
    uintptr_t k_60_0_addr;
    uintptr_t vptr_asm;
    uintptr_t vptr_fur;
    uintptr_t vptr_silo;
    uint32_t  es_off;
    uint32_t  es_type_off;
    uint32_t  es_owner_off;
    uint32_t  es_emiss_off;
    uint32_t  es_energy_off;
    uint32_t  proto_off;
    uint32_t  qual_off;
    uint32_t  proto_energy_off;
    uint32_t  proto_eq_flag_off;
    uint32_t  proto_eq_arr_off;
    uint32_t  proto_speed_off;
    uint32_t  proto_sq_arr_off;
    uint32_t  eff_cons_off;
    uint32_t  eff_spd_off;
    uint32_t  eff_prod_off;
    uint32_t  cached_prod_off;
    uint32_t  recipe_prod_cap_off;
    uint32_t  recipe_energy_off;
    uint32_t  recipe_id_off;
    uint32_t  chunk_off;
    uint32_t  chunk_surf_off;
    uint32_t  surf_poll_off;
    uint32_t  prog_off;
    uint32_t  vtbl_speed_off;
    uint32_t  vtbl_anim_off;
    int32_t   speed_slot;
    int32_t   prod_slot;
    uint8_t   valid;
    uint8_t   has_zero_emiss;
    uint8_t   fail_step;
} FaCraftInfo;

typedef struct {
    uint64_t total, v_asm, v_fur, v_silo, v_other, other_tid;
    uint64_t poll_zero, poll_nz_em0, poll_active, e_bad, s_bad;
    uint64_t full_pow, part_pow, zero_pow, mid_craft, start_craft, mid_nonfin;
    uint64_t qual_live, qual_live_em0, qual_full;
    uint64_t hit1_pair, hit1_full, hit4_full, rec_chg_on_hit, shadow_mismatch;
} FaCraftStats;

typedef int      (*install_fn)(FaCraftInfo *, int);
typedef void     (*reset_fn)(void);
typedef uint64_t (*get_proto_fn)(void);
typedef void     (*get_stats_fn)(FaCraftStats *);

static double g_anim_last;
static int    g_anim_calls;
static double g_fallback_hits;

static void fake_anim(void *cm, double spd) {
    (void)cm;
    g_anim_last = spd;
    g_anim_calls++;
}

static double fake_speed(void *cm) {
    uint8_t *e = (uint8_t *)cm;
    uint8_t *p = NULL;
    memcpy(&p, e + 0x48, 8);
    uint8_t q = e[0x91];
    double base = 0.0;
    memcpy(&base, p + 0x718, 8);
    const double *arr = NULL;
    memcpy(&arr, p + 0x1410, 8);
    base *= arr[q];
    int32_t eff = 0;
    memcpy(&eff, e + 0x21c, 4);
    return ((double)eff / 10000.0 + 1.0) * base;
}

static void fake_electric_fallback(void *cm, void *rec, void *es, double *out_speed, double *out_prod, double *out_step) {
    (void)rec;
    g_fallback_hits++;
    uint8_t *e = (uint8_t *)cm;
    uint8_t *p = NULL;
    memcpy(&p, e + 0x48, 8);
    uint8_t q = e[0x91];
    double pe = 0.0;
    memcpy(&pe, p + 0x710, 8);
    if (p[0x70b] == 1) {
        const double *eqa = NULL;
        memcpy(&eqa, p + 0x1450, 8);
        pe *= eqa[q];
    }
    int32_t ec = 0;
    memcpy(&ec, e + 0x218, 4);
    double E = ((double)ec / 10000.0 + 1.0) * pe;
    double buf = 0.0;
    memcpy(&buf, (uint8_t *)es + 0x20, 8);
    double diff = buf - E;
    double new_buf = (diff < 0.0) ? 0.0 : diff;
    double deliv = (diff < 0.0) ? buf : E;
    memcpy((uint8_t *)es + 0x20, &new_buf, 8);
    double S = fake_speed(cm);
    double ratio = deliv / E;
    double rs = S * ratio;
    *out_speed = rs;
    *out_step  = rs / 60.0;
    if (rs > 0.0) fake_anim(cm, rs);
    int32_t ep = 0, cp = 0, cap = 0;
    memcpy(&ep, e + 0x220, 4);
    memcpy(&cp, e + 0x294, 4);
    memcpy(&cap, (uint8_t *)rec + 0x288, 4);
    int64_t sum = (int64_t)ep + (int64_t)cp;
    if (sum < 0) sum = 0;
    if (sum > (int64_t)cap) sum = (int64_t)cap;
    *out_prod = (double)(int32_t)sum / 10000.0;
}

typedef struct {
    int    exit_kind; // 0=fallback, 1=rejoin_after_anim, 2=rejoin_after_prod
    double speed_slot;
    double prod_slot;
    double step_out;
    uint8_t r15_out;
    double buf_out;
    double anim_spd;
    int    anim_calls;
} RunResult;

static int32_t *g_jt;
static uint8_t *g_stub_page;

static void make_tramp_fn(uint8_t *buf, size_t off, void *c_fn) {
    // movabs rax, c_fn; jmp rax
    buf[off + 0] = 0x48; buf[off + 1] = 0xb8;
    uintptr_t a = (uintptr_t)c_fn;
    memcpy(buf + off + 2, &a, 8);
    buf[off + 10] = 0xff; buf[off + 11] = 0xe0;
}

int main(void) {
    install_fn   inst      = (install_fn)dlsym(RTLD_DEFAULT, "fa_test_craft_install_mode");
    reset_fn     reset_c   = (reset_fn)dlsym(RTLD_DEFAULT, "fa_test_craft_reset_cache");
    get_proto_fn get_proto = (get_proto_fn)dlsym(RTLD_DEFAULT, "fa_test_craft_get_cache_proto");
    get_stats_fn get_stats = (get_stats_fn)dlsym(RTLD_DEFAULT, "fa_test_craft_get_stats");
    if (!inst || !reset_c || !get_proto || !get_stats) {
        fprintf(stderr, "craft_opt: missing FA_TESTING hooks (run with LD_PRELOAD=libfa_test.so)\n");
        return 1;
    }

    // Allocate 2 contiguous pages: page 0 = synthetic code, page 1 = synthetic .rodata jt
    g_stub_page = mmap(NULL, 8192, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(g_stub_page != MAP_FAILED);
    g_jt = (int32_t *)(g_stub_page + 4096);

    // Layout inside g_stub_page:
    //   0x000: electric_entry stub -> calls fake_electric_fallback and returns 0
    //   0x080: rejoin_after_anim   -> saves speed_slot, returns 1
    //   0x100: rejoin_after_prod   -> saves prod_slot, xmm2, r15b, returns 2
    //   0x180: anim_addr           -> tramp to fake_anim
    //   0x1c0: speed_addr          -> tramp to fake_speed
    //   0x200: runner(entry, cm, rec, es, &out_speed, &out_prod, &out_step, &out_r15)
    make_tramp_fn(g_stub_page, 0x180, (void *)&fake_anim);
    make_tramp_fn(g_stub_page, 0x1c0, (void *)&fake_speed);

    // Layout: exit_kind at [rbp-0x60], done_ptr at [rbp-0x68], step at [rbp-0x70], r15 at [rbp-0x78],
    //         speed_slot at [rbp-0x40], prod_slot at [rbp-0x80].
    // electric_entry: mov dword ptr [rbp-0x60], 0; mov rax, [rbp-0x68]; jmp rax
    {
        uint8_t *p = g_stub_page + 0x000;
        memcpy(p, "\xc7\x45\xa0\x00\x00\x00\x00", 7); p += 7;
        memcpy(p, "\x48\x8b\x45\x98\xff\xe0", 6);
    }
    // rejoin_after_anim: mov dword ptr [rbp-0x60], 1; mov rax, [rbp-0x68]; jmp rax
    {
        uint8_t *p = g_stub_page + 0x080;
        memcpy(p, "\xc7\x45\xa0\x01\x00\x00\x00", 7); p += 7;
        memcpy(p, "\x48\x8b\x45\x98\xff\xe0", 6);
    }
    // rejoin_after_prod: mov dword ptr [rbp-0x60], 2; movsd [rbp-0x70], xmm2; mov [rbp-0x78], r15b; mov rax, [rbp-0x68]; jmp rax
    {
        uint8_t *p = g_stub_page + 0x100;
        memcpy(p, "\xc7\x45\xa0\x02\x00\x00\x00", 7); p += 7;
        memcpy(p, "\xf2\x0f\x11\x55\x90", 5); p += 5;
        memcpy(p, "\x44\x88\x7d\x88", 4); p += 4;
        memcpy(p, "\x48\x8b\x45\x98\xff\xe0", 6);
    }
    // Runner: void run(uintptr_t entry, void *cm, void *rec, void *es, RunResult *res)
    // rdi=entry, rsi=cm, rdx=rec, rcx=es, r8=res
    void (*run_stub)(uintptr_t, void *, void *, void *, RunResult *) = NULL;
    {
        uint8_t *p = g_stub_page + 0x200;
        run_stub = (void (*)(uintptr_t, void *, void *, void *, RunResult *))p;
        // push rbp; mov rbp, rsp; push rbx; push r12; push r13; push r14; push r15; sub rsp, 0x98
        memcpy(p, "\x55\x48\x89\xe5\x53\x41\x54\x41\x55\x41\x56\x41\x57\x48\x81\xec\x98\x00\x00\x00", 20); p += 20;
        // save r8 (res) in r12
        memcpy(p, "\x4d\x89\xc4", 3); p += 3;
        // mov rbx, rsi; mov r14, rdx; mov rax, rcx
        memcpy(p, "\x48\x89\xf3\x49\x89\xd6\x48\x89\xc8", 9); p += 9;
        // mov dword ptr [rbp-0x60], 99; xor r15d, r15d
        memcpy(p, "\xc7\x45\xa0\x63\x00\x00\x00\x45\x31\xff", 10); p += 10;
        // lea r10, [rip+done]; mov [rbp-0x68], r10
        memcpy(p, "\x4c\x8d\x15\x06\x00\x00\x00\x4c\x89\x55\x98", 11); p += 11;
        // jmp rdi
        memcpy(p, "\xff\xe7", 2); p += 2;
        // done: copy outputs to [r12]
        // res->exit_kind = [rbp-0x60]
        memcpy(p, "\x8b\x4d\xa0\x41\x89\x0c\x24", 7); p += 7;
        // res->speed_slot = [rbp-0x40] (offset 8)
        memcpy(p, "\xf2\x0f\x10\x45\xc0\xf2\x41\x0f\x11\x44\x24\x08", 12); p += 12;
        // res->prod_slot = [rbp-0x80] (offset 16)
        memcpy(p, "\xf2\x0f\x10\x45\x80\xf2\x41\x0f\x11\x44\x24\x10", 12); p += 12;
        // res->step_out = [rbp-0x70] (offset 24)
        memcpy(p, "\xf2\x0f\x10\x45\x90\xf2\x41\x0f\x11\x44\x24\x18", 12); p += 12;
        // res->r15_out = [rbp-0x78] (offset 32)
        memcpy(p, "\x0f\xb6\x4d\x88\x41\x88\x4c\x24\x20", 9); p += 9;
        // epilogue
        memcpy(p, "\x48\x81\xc4\x98\x00\x00\x00\x41\x5f\x41\x5e\x41\x5d\x41\x5c\x5b\x5d\xc3", 18);
    }

    static uint8_t vt_asm[0x1500], vt_fur[0x1500], vt_other[0x1500];
    static uint8_t proto[2][0x1500], rec[2][0x400], chunk[0x1500], surf[0x900];
    static double qm[5] = {1.0, 1.3, 1.6, 1.9, 2.5};
    static double sm[5] = {1.0, 1.3, 1.6, 1.9, 2.5};

    uintptr_t p_spd  = (uintptr_t)(g_stub_page + 0x1c0);
    uintptr_t p_anim = (uintptr_t)(g_stub_page + 0x180);
    memcpy(vt_asm + 0x1310, &p_spd, 8);
    memcpy(vt_asm + 0x13c0, &p_anim, 8);
    memcpy(vt_fur + 0x1310, &p_spd, 8);
    memcpy(vt_fur + 0x13c0, &p_anim, 8);
    memcpy(vt_other + 0x1310, &p_spd, 8);
    memcpy(vt_other + 0x13c0, &p_anim, 8);

    for (int i = 0; i < 2; i++) {
        proto[i][0x70b] = (uint8_t)i;
        double e = 1500.5 * (i + 1), s = 1.25 + 0.5 * i;
        double *eqp = qm, *sqp = sm;
        memcpy(proto[i] + 0x710, &e, 8);
        memcpy(proto[i] + 0x718, &s, 8);
        memcpy(proto[i] + 0x1450, &eqp, 8);
        memcpy(proto[i] + 0x1410, &sqp, 8);
        double re = 10.0;
        int32_t cap = 30000;
        memcpy(rec[i] + 0x278, &re, 8);
        memcpy(rec[i] + 0x288, &cap, 4);
    }
    void *surf_p = surf;
    memcpy(chunk + 0x1440, &surf_p, 8);

    FaCraftInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.craft_addr = (uintptr_t)g_stub_page;
    ci.craft_len  = 4096;
    ci.speed_addr = p_spd;
    ci.speed_len  = 64;
    ci.anim_addr  = p_anim;
    ci.anim_len   = 64;
    ci.jt_addr    = (uintptr_t)g_jt;
    ci.electric_entry    = (uintptr_t)(g_stub_page + 0x000);
    ci.rejoin_after_anim = (uintptr_t)(g_stub_page + 0x080);
    ci.rejoin_after_prod = (uintptr_t)(g_stub_page + 0x100);
    ci.vptr_asm = (uintptr_t)vt_asm;
    ci.vptr_fur = (uintptr_t)vt_fur;
    ci.es_off = 0x1f0; ci.es_type_off = 0x10; ci.es_owner_off = 0x11;
    ci.es_emiss_off = 0x14; ci.es_energy_off = 0x20;
    ci.proto_off = 0x48; ci.qual_off = 0x91;
    ci.proto_energy_off = 0x710; ci.proto_eq_flag_off = 0x70b; ci.proto_eq_arr_off = 0x1450;
    ci.proto_speed_off = 0x718; ci.proto_sq_arr_off = 0x1410;
    ci.eff_cons_off = 0x218; ci.eff_spd_off = 0x21c; ci.eff_prod_off = 0x220;
    ci.cached_prod_off = 0x294; ci.recipe_prod_cap_off = 0x288; ci.recipe_energy_off = 0x278; ci.recipe_id_off = 0x28c;
    ci.chunk_off = 0xc8; ci.chunk_surf_off = 0x1440; ci.surf_poll_off = 0x884;
    ci.prog_off = 0x248; ci.vtbl_speed_off = 0x1310; ci.vtbl_anim_off = 0x13c0;
    ci.speed_slot = -0x40; ci.prod_slot = -0x80;
    ci.has_zero_emiss = 1;
    ci.valid = 1;

    static const int modes[] = {1, 2, 3, 4};
    for (int mi = 0; mi < 4; mi++) {
        int mode = modes[mi];
        assert(inst(&ci, mode) == 1);
        uintptr_t entry = (uintptr_t)g_jt + (uintptr_t)(intptr_t)g_jt[1];

        for (int tc = 0; tc < 16; tc++) {
            uint8_t cm[896], es[64];
            memset(cm, 0, sizeof(cm));
            memset(es, 0, sizeof(es));
            uint8_t *vt = (tc == 14) ? vt_other : ((tc & 1) ? vt_fur : vt_asm);
            uint8_t *pr = proto[tc & 1];
            uint8_t *rc = rec[(tc >> 1) & 1];
            void *chp = chunk, *esp = es;
            memcpy(cm, &vt, 8);
            memcpy(cm + 0x48, &pr, 8);
            cm[0x91] = (uint8_t)(tc % 5);
            memcpy(cm + 0xc8, &chp, 8);
            memcpy(cm + 0x1f0, &esp, 8);
            es[0x10] = 1;
            es[0x11] = (tc == 12) ? 2 : 1;
            float emiss = (tc == 11) ? 0.0f : ((tc == 13) ? 1.5f : 0.0f);
            memcpy(es + 0x14, &emiss, 4);
            uint16_t poll = (tc >= 11 && tc <= 13) ? 1 : 0;
            memcpy(surf + 0x884, &poll, 2);

            int32_t ec = 2000 + tc * 150, espd = 5000 - tc * 100;
            int32_t ep = (tc == 8) ? INT32_MAX : 500 * tc;
            int32_t cp = (tc == 8) ? 100 : ((tc == 9) ? -999999 : 300);
            if (tc == 10) ec = -20000; // E <= 0 -> fallback
            memcpy(cm + 0x218, &ec, 4);
            memcpy(cm + 0x21c, &espd, 4);
            memcpy(cm + 0x220, &ep, 4);
            memcpy(cm + 0x294, &cp, 4);

            double prog = (tc == 5) ? 0.0 : ((tc == 6) ? -0.0 : 0.25);
            memcpy(cm + 0x248, &prog, 8);

            double buf = 1e6;
            if (tc == 2) buf = 10.0;      // partial power
            if (tc == 3) buf = 0.0;       // zero power
            if (tc == 4) buf = NAN;       // NaN buffer
            if (tc == 7) buf = INFINITY;  // Inf buffer with finite E
            memcpy(es + 0x20, &buf, 8);

            g_anim_calls = 0; g_anim_last = -1.0;
            RunResult res;
            memset(&res, 0, sizeof(res));
            run_stub(entry, cm, rc, es, &res);

            if (mode == 2) {
                assert(res.exit_kind == 0);
                continue;
            }
            int expect_fb = (tc == 2 || tc == 3 || tc == 4 || tc == 10 || tc == 12 || tc == 13 || tc == 14);
            if (expect_fb) {
                assert(res.exit_kind == 0);
                assert(g_anim_calls == 0);
            } else {
                int expect_exit2 = ((mode == 3 || mode == 4) && (tc != 5 && tc != 6));
                if (res.exit_kind != (expect_exit2 ? 2 : 1)) {
                    fprintf(stderr, "FAIL mode=%d tc=%d got exit=%d expect=%d\n", mode, tc, res.exit_kind, expect_exit2 ? 2 : 1);
                    abort();
                }
                assert(g_anim_calls == 1);
                if (expect_exit2) assert(res.r15_out == 1);
                double out_buf = 0.0;
                memcpy(&out_buf, es + 0x20, 8);
                assert(out_buf <= buf);
            }
        }
        if (mode == 2) {
            FaCraftStats st;
            get_stats(&st);
            assert(st.total == 16);
            assert(st.shadow_mismatch == 0);
            assert(st.other_tid == 0);
        }
        if (mode == 4) {
            // Verify fork() invalidates Mode 4 RW cache in child
            assert(get_proto() != 0);
            pid_t pid = fork();
            assert(pid >= 0);
            if (pid == 0) {
                _exit(get_proto() == 0 ? 0 : 1);
            }
            int status = 0;
            assert(waitpid(pid, &status, 0) == pid);
            assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
            reset_c();
            assert(get_proto() == 0);
        }
        printf("craft_opt mode %d: ok\n", mode);
    }

    printf("PASS craft_opt\n");
    return 0;
}
