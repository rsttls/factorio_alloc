#include "common.h"
#include "fa_test_api.h"
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>

static void put_rel32(uint8_t *buf, size_t pos, uintptr_t base, uintptr_t target) {
    int32_t rel = (int32_t)((intptr_t)target - (intptr_t)(base + pos + 4U));
    memcpy(buf + pos, &rel, 4);
}

int main(void) {
    // Part 1: Self-contained synthetic pattern verification (standard + Lab)
    uint8_t code[256];
    memset(code, 0x90, sizeof(code));
    uintptr_t base = 0x10000000ULL;
    uintptr_t fake_ins   = 0x10010000ULL;
    uintptr_t fake_lab_p = 0x10020000ULL;
    uintptr_t fake_deact = 0x10030000ULL;

    // Standard loop at offset 0x10:
    //   mov (%r14), %rdi; mov %rdi, (%rbx); xor %r15d, %r15d
    //   call fake_ins
    //   cmp %r14, %rdi; je 0x50
    //   ... at 0x50: call fake_ins
    size_t std_entry = 0x10;
    size_t std_exit  = 0x50;
    static const uint8_t std_pat[9] = { 0x49, 0x8b, 0x3e, 0x48, 0x89, 0x3b, 0x45, 0x31, 0xff };
    memcpy(code + std_entry, std_pat, 9);
    code[0x19] = 0xe8;
    put_rel32(code, 0x1a, base, fake_ins);
    memcpy(code + 0x1e, "\x4c\x39\xf7", 3); // cmp %r14, %rdi
    code[0x21] = 0x74;
    code[0x22] = (uint8_t)(std_exit - 0x23);
    code[std_exit] = 0xe8;
    put_rel32(code, std_exit + 1, base, fake_ins);

    // Lab loop at offset 0x70:
    //   mov (%r15), %r14; mov %r14, (%rbx); xor %r12d, %r12d
    //   cmp %r15, %r14; je +disp32 -> 0xd0
    //   call fake_lab_p; call fake_deact
    //   ... at 0xd0: call fake_ins
    size_t lab_entry = 0x70;
    size_t lab_exit  = 0xd0;
    static const uint8_t lab_pat[9] = { 0x4d, 0x8b, 0x37, 0x4c, 0x89, 0x33, 0x45, 0x31, 0xe4 };
    memcpy(code + lab_entry, lab_pat, 9);
    memcpy(code + 0x79, "\x4d\x39\xfe", 3); // cmp %r15, %r14
    code[0x7c] = 0x0f;
    code[0x7d] = 0x84;
    put_rel32(code, 0x7e, base, base + lab_exit);
    code[0x82] = 0xe8;
    put_rel32(code, 0x83, base, fake_lab_p);
    code[0x87] = 0xe8;
    put_rel32(code, 0x88, base, fake_deact);
    code[lab_exit] = 0xe8;
    put_rel32(code, lab_exit + 1, base, fake_ins);

    uintptr_t fake_syms[8] = {
        fake_ins, 0, fake_lab_p, fake_deact, 0, 0, 0, 0
    };
    uintptr_t ent[8] = {0}, ext[8] = {0};
    int n = fa_test_find_eol_bridges(code, sizeof(code), base, fake_syms, ent, ext);
    if (n != 2 ||
        ent[0] != base + std_entry || ext[0] != base + std_exit ||
        ent[3] != base + lab_entry || ext[3] != base + lab_exit) {
        fprintf(stderr, "FAIL synthetic eol_opt: n=%d ent0=%#lx ext0=%#lx ent3=%#lx ext3=%#lx\n",
                n, (unsigned long)ent[0], (unsigned long)ext[0],
                (unsigned long)ent[3], (unsigned long)ext[3]);
        return 1;
    }
    printf("PASS synthetic eol_opt (n=%d)\n", n);

    // Part 2: Optional offline verification against local Factorio 2.1.28 binary
    int efd = open("/home/rsttls/tmp/factorio_linux", O_RDONLY);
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
                    const uint8_t *eol_code = NULL;
                    size_t eol_sz = 0;
                    uintptr_t eol_base = 0;
                    uintptr_t syms8[8] = {0};
                    for (size_t i = 0; i < nsyms; i++) {
                        if (ELF64_ST_TYPE(syms[i].st_info) != STT_FUNC || syms[i].st_size < 14) continue;
                        const char *nm = strtab + syms[i].st_name;
                        const Elf64_Shdr *sec = &sh[syms[i].st_shndx];
                        if (syms[i].st_shndx >= eh->e_shnum || sec->sh_type != SHT_PROGBITS) continue;
                        const uint8_t *sc = img + sec->sh_offset + (syms[i].st_value - sec->sh_addr);
                        size_t sz = (size_t)syms[i].st_size;
                        if (strncmp(nm, "_ZN18EntityOrderHelpers15EntityOrderListIJ", 42) == 0 &&
                            strstr(nm, "EE6updateERSt5array") != NULL &&
                            !strstr(nm, ".cold")) {
                            eol_code = sc;
                            eol_sz = sz;
                            eol_base = (uintptr_t)syms[i].st_value;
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
                    int ok_bridges = 0;
                    if (eol_code) {
                        uintptr_t r_ent[8] = {0}, r_ext[8] = {0};
                        int nf = fa_test_find_eol_bridges(eol_code, eol_sz, eol_base, syms8, r_ent, r_ext);
                        static const uintptr_t exp_off[8] = {
                            0x3e2, 0x843, 0xcf0, 0x1fdf, 0x60c5, 0x4e35, 0x5f74, 0x5275
                        };
                        if (nf == 8) {
                            ok_bridges = 1;
                            for (int b = 0; b < 8; b++) {
                                if (r_ent[b] - eol_base != exp_off[b]) ok_bridges = 0;
                            }
                        }
                    }
                    if (!ok_bridges) {
                        fprintf(stderr, "FAIL real 2.1.28 offline decode (eol_bridges=%d)\n", ok_bridges);
                        munmap(img, (size_t)st.st_size);
                        close(efd);
                        return 1;
                    }
                    printf("PASS real 2.1.28 offline decode (eol_bridges=8)\n");
                }
                munmap(img, (size_t)st.st_size);
            }
        }
        close(efd);
    }
    return 0;
}
