#include "common.h"
#include "fa_test_api.h"
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>

typedef struct {
    uintptr_t vptr;
    uint8_t  *data;
    uint16_t  size;
    uint16_t  cap;
    uint32_t  pad;
} FakeInv;

typedef struct {
    void    *next;
    void    *prev;
    uint64_t pad0;
    FakeInv  inv0;
    FakeInv  inv1;
    uint8_t  extra[128];
} FakeEntity;

static uintptr_t g_fake_vt = 0x12345678ULL;

static uint8_t *alloc_inv_buf(FakeInv *inv, uint16_t cap, uint32_t tag, void *item, void *owner) {
    size_t bytes = 8ULL + (size_t)cap * 24ULL;
    uint8_t *raw = (uint8_t *)malloc(bytes);
    memset(raw, 0, bytes);
    *(uint64_t *)raw = (uint64_t)cap;
    uint8_t *data = raw + 8;
    for (uint16_t j = 0; j < cap; j++) {
        uint8_t *stk = data + (size_t)j * 24ULL;
        *(uint32_t *)stk = tag + j;
        *(void **)(stk + 0x08) = (j == 0) ? item : NULL;
        *(void **)(stk + 0x10) = owner;
    }
    inv->vptr = g_fake_vt;
    inv->data = data;
    inv->size = cap;
    inv->cap  = cap;
    return data;
}

typedef int (*fa_test_find_eol_bridges_fn)(const uint8_t *code, size_t len, uintptr_t base,
                                            const uintptr_t syms8[8],
                                            uintptr_t out_entries[8], uintptr_t out_exits[8]);

int main(void) {
    int mode = getenv("FA_REPACK") ? atoi(getenv("FA_REPACK")) : 1;
    fa_test_setup_fake_eol(2, 0x58, 0x50);
    fa_test_setup_fake_inv(g_fake_vt);

    uint8_t arr[2 * 0x58];
    memset(arr, 0, sizeof(arr));
    void **sent = (void **)arr;
    sent[0] = sent;
    sent[1] = sent;

    const int N = 64;
    FakeEntity *ents[64];
    uint8_t *orig0[64], *orig1[64];
    for (int i = 0; i < N; i++) {
        ents[i] = (FakeEntity *)calloc(1, sizeof(FakeEntity));
        void *item0  = (i < 4) ? (void *)0xdeadbeefULL : NULL;
        void *owner1 = (i >= 10 && i < 12) ? (void *)0xcafebabeULL : (void *)&ents[i]->inv1;
        orig0[i] = alloc_inv_buf(&ents[i]->inv0, 4, (uint32_t)(i * 100), item0, &ents[i]->inv0);
        orig1[i] = alloc_inv_buf(&ents[i]->inv1, 4, (uint32_t)(i * 100 + 50), NULL, owner1);
    }
    // Link in reverse order
    for (int i = 0; i < N; i++) {
        ents[i]->next = (i + 1 < N) ? (void *)ents[i + 1] : (void *)sent;
        ents[i]->prev = (i > 0) ? (void *)ents[i - 1] : (void *)sent;
    }
    sent[0] = ents[0];
    sent[1] = ents[N - 1];

    fa_test_repack_on_eol(arr);

    int moved0 = 0, moved1 = 0;
    for (int i = 0; i < N; i++) {
        // Non-null item (i < 4) must NOT move
        if (i < 4) {
            if (ents[i]->inv0.data != orig0[i]) {
                fprintf(stderr, "FAIL mode=%d entity %d with item != NULL was moved\n", mode, i);
                return 1;
            }
        } else if (ents[i]->inv0.data != orig0[i]) {
            moved0++;
        }
        // Bad owner (10 <= i < 12) must NOT move
        if (i >= 10 && i < 12) {
            if (ents[i]->inv1.data != orig1[i]) {
                fprintf(stderr, "FAIL mode=%d entity %d with bad owner was moved\n", mode, i);
                return 1;
            }
        } else if (ents[i]->inv1.data != orig1[i]) {
            moved1++;
        }
        // Verify cookies and data contents
        if (*(uint64_t *)(ents[i]->inv0.data - 8) != 4ULL ||
            *(uint32_t *)ents[i]->inv0.data != (uint32_t)(i * 100) ||
            *(uint64_t *)(ents[i]->inv1.data - 8) != 4ULL ||
            *(uint32_t *)ents[i]->inv1.data != (uint32_t)(i * 100 + 50)) {
            fprintf(stderr, "FAIL mode=%d data corruption on entity %d\n", mode, i);
            return 1;
        }
    }
    if (moved0 != N - 4 || moved1 != N - 2) {
        fprintf(stderr, "FAIL mode=%d moved0=%d (exp %d) moved1=%d (exp %d)\n",
                mode, moved0, N - 4, moved1, N - 2);
        return 1;
    }

    for (int i = 0; i < N; i++) {
        free(ents[i]->inv0.data - 8);
        free(ents[i]->inv1.data - 8);
        free(ents[i]);
    }
    if (fa_test_check_heap() != 0) {
        fprintf(stderr, "FAIL heap check\n");
        return 1;
    }
    printf("PASS repack_inv mode=%d (moved0=%d moved1=%d)\n", mode, moved0, moved1);

    // Offline verification against local Factorio 2.1.28 binary (read-only, optional)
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
                    int ok_inv = 0, ok_eol = 0, ok_sld = 0, ok_sup = 0, ok_bridges = 0;
                    const uint8_t *eol_code = NULL;
                    size_t eol_sz = 0;
                    uintptr_t eol_base = 0;
                    uintptr_t syms8[8] = {0};
                    for (size_t i = 0; i < nsyms; i++) {
                        if (ELF64_ST_TYPE(syms[i].st_info) != STT_FUNC || syms[i].st_size < 14) continue;
                        const char *nm = strtab + syms[i].st_name;
                        const Elf64_Shdr *sec = &sh[syms[i].st_shndx];
                        if (syms[i].st_shndx >= eh->e_shnum || sec->sh_type != SHT_PROGBITS) continue;
                        const uint8_t *code = img + sec->sh_offset + (syms[i].st_value - sec->sh_addr);
                        size_t sz = (size_t)syms[i].st_size;
                        if (strcmp(nm, "_ZN9Inventory10resizeDataEt") == 0) {
                            uint32_t f[5] = {0};
                            if (fa_test_decode_inv_resize(code, sz, f) &&
                                f[0] == 0x08 && f[1] == 0x10 && f[2] == 0x12 && f[3] == 24 && f[4] == 8) {
                                ok_inv = 1;
                            }
                        } else if (strncmp(nm, "_ZN18EntityOrderHelpers15EntityOrderListIJ", 42) == 0 &&
                                   strstr(nm, "EE6updateERSt5array") != NULL &&
                                   !strstr(nm, ".cold")) {
                            uint32_t str = 0, cnt = 0;
                            if (fa_test_decode_eol(code, sz, &str, &cnt) &&
                                str == 0x58 && cnt == 0x50 &&
                                fa_test_prologue_len(code, sz) >= 14) {
                                ok_eol = 1;
                                eol_code = code;
                                eol_sz = sz;
                                eol_base = (uintptr_t)syms[i].st_value;
                            }
                        } else if (strcmp(nm, "_ZN7Surface4loadER15MapDeserialiserPjjP16ProgressObserver") == 0) {
                            if (fa_test_prologue_len(code, sz) >= 14) ok_sld = 1;
                        } else if (strcmp(nm, "_ZN7Surface6updateEv") == 0) {
                            if (fa_test_prologue_len(code, sz) >= 14) ok_sup = 1;
                        } else if (strcmp(nm, "_ZN8Inserter6updateEv") == 0) {
                            syms8[0] = (uintptr_t)syms[i].st_value;
                        } else if (strcmp(nm, "_ZN15CraftingMachine6updateEv") == 0) {
                            syms8[1] = (uintptr_t)syms[i].st_value;
                        } else if (strcmp(nm, "_ZN3Lab15performResearchEv") == 0) {
                            syms8[2] = (uintptr_t)syms[i].st_value;
                        } else if (strcmp(nm, "_ZN15UpdatableEntity10deactivateER6Entity") == 0) {
                            syms8[3] = (uintptr_t)syms[i].st_value;
                        } else if (strcmp(nm, "_ZN8Asteroid6updateEv") == 0) {
                            syms8[4] = (uintptr_t)syms[i].st_value;
                        } else if (strcmp(nm, "_ZN10Projectile6updateEv") == 0) {
                            syms8[5] = (uintptr_t)syms[i].st_value;
                        } else if (strcmp(nm, "_ZN17AsteroidCollector6updateEv") == 0) {
                            syms8[6] = (uintptr_t)syms[i].st_value;
                        } else if (strcmp(nm, "_ZN5Radar6updateEv") == 0) {
                            syms8[7] = (uintptr_t)syms[i].st_value;
                        }
                    }
                    if (eol_code) {
                        fa_test_find_eol_bridges_fn find_fn =
                            (fa_test_find_eol_bridges_fn)dlsym(RTLD_DEFAULT, "fa_test_find_eol_bridges");
                        uintptr_t ent[8] = {0}, ext[8] = {0};
                        int nf = find_fn ? find_fn(eol_code, eol_sz, eol_base, syms8, ent, ext) : 0;
                        static const uintptr_t exp_off[8] = {
                            0x3e2, 0x843, 0xcf0, 0x1fdf, 0x60c5, 0x4e35, 0x5f74, 0x5275
                        };
                        if (nf == 8) {
                            ok_bridges = 1;
                            for (int b = 0; b < 8; b++) {
                                if (ent[b] - eol_base != exp_off[b]) ok_bridges = 0;
                            }
                        }
                    }
                    if (!ok_inv || !ok_eol || !ok_sld || !ok_sup || !ok_bridges) {
                        fprintf(stderr, "FAIL real 2.1.28 decode: inv=%d eol=%d surf_ld=%d surf_up=%d eol_bridges=%d\n",
                                ok_inv, ok_eol, ok_sld, ok_sup, ok_bridges);
                        munmap(img, (size_t)st.st_size);
                        close(efd);
                        return 1;
                    }
                    printf("PASS real 2.1.28 offline decode (inv=%d eol=%d surf_ld=%d surf_up=%d eol_bridges=8)\n",
                           ok_inv, ok_eol, ok_sld, ok_sup);
                }
                munmap(img, (size_t)st.st_size);
            }
        }
        close(efd);
    }
    return 0;
}
