#include "common.h"
#include "fa_test_api.h"
#include <elf.h>
#include <fcntl.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <sys/mman.h>
#include <sys/stat.h>

typedef struct { uint32_t key; int32_t val; } SigPair;
typedef struct { SigPair *beg, *end, *cap; } SigMap;

typedef int (*sp_find_fn)(const uint8_t *, size_t, uintptr_t, uintptr_t *, uintptr_t *, uintptr_t *);
typedef uint8_t *(*sp_chunk_fn)(uint8_t *, uint8_t *, uint32_t *, const double *, uint8_t *);
typedef void (*cn_set_orig_fn)(void (*)(SigMap *, const SigMap *));
typedef void (*cn_sm_add_fn)(SigMap *, const SigMap *);
typedef void (*cn_nt_fn)(uint8_t *, uint64_t);
typedef void *(*cn_rz_fn)(void *, void *);
typedef int (*cn_eq_fn)(const void *, const void *);
typedef void (*en_setup_prod_fn)(uintptr_t);
typedef void (*en_useprod_fn)(void *, double, void *);
typedef uint8_t (*ln_area_fn)(const uint8_t *, uint64_t);

static float g_fake_stat_slot;
static float *fake_flatmap_sub(void *stats, const void *eid) {
    (void)stats; (void)eid;
    return &g_fake_stat_slot;
}

static int g_orig_sm_calls;
static void fake_orig_sm_add(SigMap *dst, const SigMap *src) {
    g_orig_sm_calls++;
    for (const SigPair *s = src->beg; s < src->end; s++) {
        if (s->val == 0) continue;
        SigPair *p = dst->beg;
        while (p < dst->end && p->key < s->key) p++;
        if (p < dst->end && p->key == s->key) {
            p->val = (int32_t)((uint32_t)p->val + (uint32_t)s->val);
        } else {
            size_t tail = (size_t)(dst->end - p);
            memmove(p + 1, p, tail * sizeof(SigPair));
            *p = *s;
            dst->end++;
        }
    }
}

static int test_sp(sp_chunk_fn fn) {
    uint8_t buf[6 * 0x40];
    memset(buf, 0, sizeof(buf));
    double xmm5_6[4] = { 0.0, 0.05, 256.0, 256.0 };
    uint8_t out_regs[64];
    uint32_t idx = 0;

    // 6 chunks: 0,1 stay; 2 crosses tile boundary; 3,4,5 stay
    for (int i = 0; i < 6; i++) {
        double *pos = (double *)(buf + i * 0x40 + 0x20);
        double *vel = (double *)(buf + i * 0x40 + 0x30);
        pos[0] = (double)(i * 2) + 0.1;
        pos[1] = (i == 2) ? 0.98 : 0.2;
        vel[0] = 0.01;
        vel[1] = 0.01;
    }
    uint8_t *r = fn(buf, buf + sizeof(buf), &idx, xmm5_6, out_regs);
    if (r != buf + 2 * 0x40 || idx != 2) {
        fprintf(stderr, "FAIL sp stop on chunk 2: r_off=%td idx=%u\n", r - buf, idx);
        return 1;
    }
    double *p0 = (double *)(buf + 0x20);
    double *p2 = (double *)(buf + 2 * 0x40 + 0x20);
    double *p3 = (double *)(buf + 3 * 0x40 + 0x20);
    if (p0[0] != (0.01 + 0.0) + 0.1 || p2[1] != (0.01 + 0.05) + 0.98 || p3[0] != 6.1) {
        fprintf(stderr, "FAIL sp math or chunk3 prematurely written\n");
        return 1;
    }
    // Now test chunk 1 crossing (idx=0, chunk 0 stays, chunk 1 crosses)
    memset(buf, 0, sizeof(buf));
    ((double *)(buf + 0x20))[0] = 0.1; ((double *)(buf + 0x20))[1] = 0.1;
    ((double *)(buf + 0x60))[0] = 0.1; ((double *)(buf + 0x60))[1] = 0.98;
    idx = 0;
    r = fn(buf, buf + 2 * 0x40, &idx, xmm5_6, out_regs);
    if (r != buf + 0x40 || idx != 1) {
        fprintf(stderr, "FAIL sp stop on chunk 1: r_off=%td idx=%u\n", r - buf, idx);
        return 1;
    }
    // All stay
    memset(buf, 0, sizeof(buf));
    idx = 0;
    r = fn(buf, buf + 5 * 0x40, &idx, xmm5_6, out_regs);
    if (r != buf + 5 * 0x40 || idx != 5) {
        fprintf(stderr, "FAIL sp all stay: r_off=%td idx=%u\n", r - buf, idx);
        return 1;
    }
    printf("PASS sp_opt\n");
    return 0;
}

static int test_cn(cn_set_orig_fn set_orig, cn_sm_add_fn sm_add, cn_nt_fn nt, cn_rz_fn rz, cn_eq_fn eq) {
    set_orig(fake_orig_sm_add);
    SigPair dbuf[32], sbuf[32], dbuf2[32];
    SigMap d = { dbuf, dbuf + 6, dbuf + 32 };
    SigMap s = { sbuf, sbuf + 6, sbuf + 32 };
    for (int i = 0; i < 6; i++) {
        dbuf[i].key = (uint32_t)(i * 10 + 1); dbuf[i].val = i + 1;
        sbuf[i].key = (uint32_t)(i * 10 + 1); sbuf[i].val = 100;
    }
    g_orig_sm_calls = 0;
    sm_add(&d, &s);
    if (g_orig_sm_calls != 0) { fprintf(stderr, "FAIL cn same-key hit orig\n"); return 1; }
    for (int i = 0; i < 6; i++) {
        if (dbuf[i].val != i + 101) { fprintf(stderr, "FAIL cn val[%d]=%d\n", i, dbuf[i].val); return 1; }
    }
    // Remove zeros
    dbuf[1].val = 0; dbuf[4].val = 0;
    d.end = (SigPair *)rz(d.beg, d.end);
    if (d.end - d.beg != 4) { fprintf(stderr, "FAIL cn remove_zeros len=%td\n", d.end - d.beg); return 1; }
    // Equal check
    memcpy(dbuf2, dbuf, 4 * sizeof(SigPair));
    SigMap d2 = { dbuf2, dbuf2 + 4, dbuf2 + 32 };
    if (!eq(&d, &d2)) { fprintf(stderr, "FAIL cn equal true\n"); return 1; }
    dbuf2[2].val ^= 1;
    if (eq(&d, &d2)) { fprintf(stderr, "FAIL cn equal false\n"); return 1; }

    // Missing key falls back to orig
    sbuf[0].key = 999; sbuf[0].val = 7; s.end = sbuf + 1;
    sm_add(&d, &s);
    if (g_orig_sm_calls != 1 || d.end - d.beg != 5) {
        fprintf(stderr, "FAIL cn miss fallback calls=%d len=%td\n", g_orig_sm_calls, d.end - d.beg);
        return 1;
    }

    // CircuitNetwork::nextTick delta mode
    uint8_t cn[128];
    memset(cn, 0, sizeof(cn));
    cn[0x50] = 1; // deltasAreValid
    dbuf[0] = (SigPair){1, 5}; dbuf[1] = (SigPair){2, 10};
    sbuf[0] = (SigPair){1, -5}; sbuf[1] = (SigPair){2, 3};
    *(SigMap *)(cn + 0x10) = (SigMap){ dbuf, dbuf + 2, dbuf + 32 };
    *(SigMap *)(cn + 0x58) = (SigMap){ sbuf, sbuf + 2, sbuf + 32 };
    nt(cn, 12345ULL);
    SigMap *v = (SigMap *)(cn + 0x10);
    if (v->end - v->beg != 1 || v->beg[0].key != 2 || v->beg[0].val != 13 ||
        *(uint64_t *)(cn + 0x30) != 12345ULL) {
        fprintf(stderr, "FAIL cn nextTick delta mode\n");
        return 1;
    }
    printf("PASS cn_opt\n");
    return 0;
}

static int test_en_prod(en_setup_prod_fn setup, en_useprod_fn fn) {
    setup((uintptr_t)&fake_flatmap_sub);
    uint8_t g[0x100];
    uint8_t srcs[6 * 48];
    uint8_t stats[64];
    memset(g, 0, sizeof(g));
    memset(srcs, 0, sizeof(srcs));
    memset(stats, 0, sizeof(stats));
    *(uint8_t **)(g + 0x28) = srcs;
    *(uint8_t **)(g + 0x30) = srcs + sizeof(srcs);
    *(double *)(g + 0x50)   = DBL_MAX;
    *(double *)(g + 0x80)   = 10.0;
    for (int i = 0; i < 6; i++) *(double *)(srcs + i * 48 + 0x20) = (double)(i + 1) * 2.0;

    g_fake_stat_slot = 1.0f;
    fn(g, 0.25, stats);
    for (int i = 0; i < 6; i++) {
        double exp = (double)(i + 1) * 2.0 * 0.75;
        double got = *(double *)(srcs + i * 48 + 0x20);
        if (got != exp) { fprintf(stderr, "FAIL en_prod DBL_MAX i=%d got=%f exp=%f\n", i, got, exp); return 1; }
    }
    if (g_fake_stat_slot != 3.5f || *(double *)(g + 0x80) != -1.0) {
        fprintf(stderr, "FAIL en_prod epilogue slot=%f pt=%f\n", g_fake_stat_slot, *(double *)(g + 0x80));
        return 1;
    }
    printf("PASS en_prod\n");
    return 0;
}

static int test_ln(ln_area_fn fn) {
    uint8_t ln[0x100];
    memset(ln, 0, sizeof(ln));
    int32_t boxes[5 * 4] = {
        0, 0, 100, 100,
        200, 200, 200, 200, // degenerate
        -50, -50, -10, -10,
        INT32_MIN, INT32_MIN, INT32_MIN + 10, INT32_MIN + 10,
        500, 500, 600, 600
    };
    *(int32_t **)(ln + 0xa0) = boxes;
    *(int32_t **)(ln + 0xa8) = boxes + 20;
    uint64_t p_in   = (uint64_t)(uint32_t)50 | ((uint64_t)(uint32_t)50 << 32);
    uint64_t p_deg  = (uint64_t)(uint32_t)200 | ((uint64_t)(uint32_t)200 << 32);
    uint64_t p_out  = (uint64_t)(uint32_t)150 | ((uint64_t)(uint32_t)150 << 32);
    uint64_t p_tail = (uint64_t)(uint32_t)550 | ((uint64_t)(uint32_t)550 << 32);
    if (!fn(ln, p_in) || fn(ln, p_deg) || fn(ln, p_out) || !fn(ln, p_tail)) {
        fprintf(stderr, "FAIL ln_opt\n");
        return 1;
    }
    printf("PASS ln_opt\n");
    return 0;
}

int main(void) {
    sp_find_fn       sp_find = (sp_find_fn)dlsym(RTLD_DEFAULT, "fa_test_sp_find");
    sp_chunk_fn      sp_chk  = (sp_chunk_fn)dlsym(RTLD_DEFAULT, "fa_test_sp_chunk_avx2");
    cn_set_orig_fn   cn_so   = (cn_set_orig_fn)dlsym(RTLD_DEFAULT, "fa_test_cn_set_orig");
    cn_sm_add_fn     cn_add  = (cn_sm_add_fn)dlsym(RTLD_DEFAULT, "fa_test_sm_add_assign");
    cn_nt_fn         cn_nt   = (cn_nt_fn)dlsym(RTLD_DEFAULT, "fa_test_cn_next_tick");
    cn_rz_fn         cn_rz   = (cn_rz_fn)dlsym(RTLD_DEFAULT, "fa_test_sm_remove_zeros");
    cn_eq_fn         cn_eq   = (cn_eq_fn)dlsym(RTLD_DEFAULT, "fa_test_sm_equal");
    en_setup_prod_fn en_sp   = (en_setup_prod_fn)dlsym(RTLD_DEFAULT, "fa_test_en_setup_prod");
    en_useprod_fn    en_up   = (en_useprod_fn)dlsym(RTLD_DEFAULT, "fa_test_esg_useprod");
    ln_area_fn       ln_a    = (ln_area_fn)dlsym(RTLD_DEFAULT, "fa_test_ln_is_in_area");

    if (!sp_find || !sp_chk || !cn_so || !cn_add || !cn_nt || !cn_rz || !cn_eq || !en_sp || !en_up || !ln_a) {
        fprintf(stderr, "FAIL missing test hooks\n");
        return 1;
    }
    if (test_sp(sp_chk) || test_cn(cn_so, cn_add, cn_nt, cn_rz, cn_eq) ||
        test_en_prod(en_sp, en_up) || test_ln(ln_a)) {
        return 1;
    }

    const char *path = getenv("FA_TEST_FACTORIO");
    int efd = path && *path ? open(path, O_RDONLY) : -1;
    if (path && *path && efd < 0) { fprintf(stderr, "FAIL cannot read %s\n", path); return 1; }
    if (efd >= 0) {
        struct stat st;
        if (fstat(efd, &st) == 0 && st.st_size > (off_t)sizeof(Elf64_Ehdr)) {
            uint8_t *img = (uint8_t *)mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, efd, 0);
            if (img != MAP_FAILED) {
                const Elf64_Ehdr *eh = (const Elf64_Ehdr *)img;
                const Elf64_Shdr *sh = (const Elf64_Shdr *)(img + eh->e_shoff);
                const Elf64_Shdr *sym_sh = NULL;
                for (uint16_t i = 0; i < eh->e_shnum; i++) {
                    if (sh[i].sh_type == SHT_SYMTAB) { sym_sh = &sh[i]; break; }
                }
                if (sym_sh) {
                    const Elf64_Sym *syms = (const Elf64_Sym *)(img + sym_sh->sh_offset);
                    const char *strtab = (const char *)(img + sh[sym_sh->sh_link].sh_offset);
                    size_t nsyms = sym_sh->sh_size / sizeof(Elf64_Sym);
                    int ok_sp = 0, ok_cn_nt = 0, ok_cn_sm = 0, ok_en_up = 0, ok_ln = 0;
                    for (size_t i = 0; i < nsyms; i++) {
                        if (ELF64_ST_TYPE(syms[i].st_info) != STT_FUNC || syms[i].st_size < 17) continue;
                        const char *nm = strtab + syms[i].st_name;
                        const Elf64_Shdr *sec = &sh[syms[i].st_shndx];
                        if (syms[i].st_shndx >= eh->e_shnum || sec->sh_type != SHT_PROGBITS) continue;
                        const uint8_t *code = img + sec->sh_offset + (syms[i].st_value - sec->sh_addr);
                        size_t sz = (size_t)syms[i].st_size;
                        if (strcmp(nm, "_ZN13SpacePlatform6updateEv") == 0) {
                            uintptr_t e = 0, s = 0, x = 0;
                            if (sp_find(code, sz, (uintptr_t)syms[i].st_value, &e, &s, &x)) {
                                ok_sp = 1;
                                printf("  sp: entry=0x%lx slow=0x%lx exit=0x%lx\n",
                                       (unsigned long)e, (unsigned long)s, (unsigned long)x);
                            }
                        } else if (strcmp(nm, "_ZN14CircuitNetwork8nextTickE7MapTick") == 0) {
                            ok_cn_nt = (sz >= 64U);
                        } else if (strcmp(nm, "_ZN13SignalMappingpLERKS_") == 0) {
                            ok_cn_sm = (fa_test_prologue_len(code, sz) >= 14U);
                        } else if (strcmp(nm, "_ZN19ElectricSourceGroup13useProductionEdR31ElectricNetworkStatisticsBuffer") == 0) {
                            ok_en_up = (sz >= 64U);
                        } else if (strcmp(nm, "_ZNK15LogisticNetwork15isInNetworkAreaE11MapPosition") == 0) {
                            ok_ln = (fa_test_prologue_len(code, sz) >= 14U);
                        }
                    }
                    if (!ok_sp || !ok_cn_nt || !ok_cn_sm || !ok_en_up || !ok_ln) {
                        fprintf(stderr, "FAIL offline 2.1.28: sp=%d cn_nt=%d cn_sm=%d en_up=%d ln=%d\n",
                                ok_sp, ok_cn_nt, ok_cn_sm, ok_en_up, ok_ln);
                        munmap(img, (size_t)st.st_size);
                        close(efd);
                        return 1;
                    }
                    printf("PASS offline 2.1.28 (sp=1 cn=1 en_up=1 ln=1)\n");
                }
                munmap(img, (size_t)st.st_size);
            }
        }
        close(efd);
    }
    return 0;
}
