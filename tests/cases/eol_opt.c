#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <elf.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

typedef int (*fa_test_find_eol_bridges_fn)(const uint8_t *code, size_t len, uintptr_t base,
                                            const uintptr_t syms21[21],
                                            uintptr_t out_entries[19], uintptr_t out_exits[19],
                                            uint32_t *out_lrobot_flag_off);

static int test_offline_2128(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "SKIP offline 2.1.28 test (%s not found)\n", path);
        return 0;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(Elf64_Ehdr)) {
        close(fd);
        return 1;
    }
    size_t fsz = (size_t)st.st_size;
    uint8_t *buf = (uint8_t *)malloc(fsz);
    if (!buf) { close(fd); return 1; }
    size_t got = 0;
    while (got < fsz) {
        ssize_t r = read(fd, buf + got, fsz - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (got != fsz) { free(buf); return 1; }

    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)buf;
    const Elf64_Shdr *sh = (const Elf64_Shdr *)(buf + eh->e_shoff);
    const Elf64_Shdr *symtab_sh = NULL, *strtab_sh = NULL, *text_sh = NULL;
    const char *shstr = (const char *)(buf + sh[eh->e_shstrndx].sh_offset);
    for (int i = 0; i < eh->e_shnum; i++) {
        const char *name = shstr + sh[i].sh_name;
        if (sh[i].sh_type == SHT_SYMTAB) {
            symtab_sh = &sh[i];
            strtab_sh = &sh[sh[i].sh_link];
        } else if (strcmp(name, ".text") == 0) {
            text_sh = &sh[i];
        }
    }
    if (!symtab_sh || !strtab_sh || !text_sh) { free(buf); return 1; }

    static const char *const kNames[21] = {
        "_ZN8Inserter6updateEv",
        "_ZN15CraftingMachine6updateEv",
        "_ZN3Lab15performResearchEv",
        "_ZN15UpdatableEntity10deactivateER6Entity",
        "_ZN8Asteroid6updateEv",
        "_ZN10Projectile6updateEv",
        "_ZN17AsteroidCollector6updateEv",
        "_ZN5Radar6updateEv",
        "_ZN11MiningDrill6updateEv",
        "_ZN17ConstructionRobot6updateEv",
        "_ZN8Roboport6updateEv",
        "_ZN6Loader6updateEv",
        "_ZN8Thruster6updateEv",
        "_ZN10RocketSilo6updateEv",
        "_ZN11FluidTurret6updateEv",
        "_ZN4Pump6updateEv",
        "_ZN17AgriculturalTower6updateEv",
        "_ZN26RobotWithLogisticInterface14updateMovementEv",
        "_ZN13LogisticRobot20updateLogisticOrdersEv",
        "_ZN13LogisticRobot11processWorkEv",
        "_ZN26RobotWithLogisticInterface27handleChargingAndStationingEv"
    };

    uintptr_t syms21[21] = {0};
    uintptr_t eol_addr = 0;
    size_t eol_len = 0;
    const Elf64_Sym *syms = (const Elf64_Sym *)(buf + symtab_sh->sh_offset);
    size_t nsym = symtab_sh->sh_size / sizeof(Elf64_Sym);
    const char *strtab = (const char *)(buf + strtab_sh->sh_offset);
    for (size_t i = 0; i < nsym; i++) {
        const char *nm = strtab + syms[i].st_name;
        if (!nm[0]) continue;
        if (!eol_addr && strncmp(nm, "_ZN18EntityOrderHelpers15EntityOrderListIJ", 42) == 0 &&
            strstr(nm, "EE6updateERSt5arrayINS_19ActiveEntitiesEntryELm") != NULL) {
            eol_addr = (uintptr_t)syms[i].st_value;
            eol_len  = (size_t)syms[i].st_size;
        }
        for (int j = 0; j < 21; j++) {
            if (!syms21[j] && strcmp(nm, kNames[j]) == 0) {
                syms21[j] = (uintptr_t)syms[i].st_value;
            }
        }
    }
    if (!eol_addr || !eol_len) {
        fprintf(stderr, "FAIL: EntityOrderList::update not found\n");
        free(buf);
        return 1;
    }

    size_t file_off = text_sh->sh_offset + (eol_addr - text_sh->sh_addr);
    uintptr_t entries[19] = {0}, exits[19] = {0};
    uint32_t lrobot_flag_off = 0;
    fa_test_find_eol_bridges_fn find_fn =
        (fa_test_find_eol_bridges_fn)dlsym(RTLD_DEFAULT, "fa_test_find_eol_bridges");
    if (!find_fn) {
        fprintf(stderr, "FAIL: missing fa_test_find_eol_bridges hook\n");
        free(buf);
        return 1;
    }
    int n = find_fn(buf + file_off, eol_len, eol_addr, syms21,
                    entries, exits, &lrobot_flag_off);
    free(buf);

    static const char *const kBNames[19] = {
        "Inserter", "Assembler", "Furnace", "Lab", "Asteroid", "Projectile", "AColl", "Radar",
        "MiningDrill", "ConstructionRobot", "Roboport", "Loader", "Thruster", "RocketSilo",
        "FluidTurret", "Pump", "Turret", "LogisticRobot", "AgriculturalTower"
    };
    int fail = 0;
    if (n != 19) {
        fprintf(stderr, "FAIL: expected 19 bridges, got %d\n", n);
        for (int i = 0; i < 19; i++) {
            fprintf(stderr, "  [%2d] %-20s entry=0x%lx exit=0x%lx\n",
                    i, kBNames[i], (unsigned long)entries[i], (unsigned long)exits[i]);
        }
        fail = 1;
    }
    static const uintptr_t expected[8] = {0x3e2, 0x843, 0xcf0, 0x1fdf, 0x60c5, 0x4e35, 0x5f74, 0x5275};
    for (int i = 0; i < 8; i++) {
        if (entries[i] - eol_addr != expected[i]) {
            fprintf(stderr, "FAIL: %s at 0x%lx expected 0x%lx\n", kBNames[i],
                    (unsigned long)(entries[i] - eol_addr), (unsigned long)expected[i]);
            fail = 1;
        }
    }
    if (entries[11] != 0x292f109UL) {
        fprintf(stderr, "FAIL: Loader entry=0x%lx expected 0x292f109\n", (unsigned long)entries[11]);
        fail = 1;
    }
    if (entries[16] != 0x293483eUL) {
        fprintf(stderr, "FAIL: Turret entry=0x%lx expected 0x293483e\n", (unsigned long)entries[16]);
        fail = 1;
    }
    if (entries[2] != 0x292f720UL) {
        fprintf(stderr, "FAIL: Furnace entry=0x%lx expected 0x292f720\n", (unsigned long)entries[2]);
        fail = 1;
    }
    if (entries[17] != 0x292eabaUL || exits[17] != 0x292eb8fUL || lrobot_flag_off != 0xd9U) {
        fprintf(stderr, "FAIL: LogisticRobot entry=0x%lx exit=0x%lx flag=0x%x\n",
                (unsigned long)entries[17], (unsigned long)exits[17], (unsigned)lrobot_flag_off);
        fail = 1;
    }
    if (!fail) {
        printf("PASS real 2.1.28 offline decode (eol_bridges=%d, lrobot_flag=0x%x)\n",
               n, (unsigned)lrobot_flag_off);
    }
    return fail;
}

int main(void) {
    const char *path = getenv("FA_TEST_FACTORIO");
    if (!path) {
        printf("PASS (set FA_TEST_FACTORIO to the 2.1.28 headless binary for the offline decode)\n");
        return 0;
    }
    return test_offline_2128(path);
}
