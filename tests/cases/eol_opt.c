#include "common.h"
#include "factorio_image.h"

// A Lab update can deactivate an entity and change the iterator. Both
// prefetch depths must use the live iterator after the callback returns.
static _Alignas(8) uint8_t lab_data[3][0x240], energy[3][0x80];
static void *cursor;
static int visits, deactivations, updates;

static uint8_t perform_research(void *lab) {
    REQUIRE(visits < 2 && lab == lab_data[visits * 2], "unexpected Lab order");
    return visits++ == 0 ? 2 : 1;
}

static void deactivate(void *node, void *lab) {
    REQUIRE(lab == lab_data[0] && node == lab_data[0] + 0xb0, "deactivation arguments");
    REQUIRE(lab_data[0][0x104] == 2 && cursor == lab_data[1] + 0xb8, "deactivation state");
    cursor = lab_data[2] + 0xb8;
    deactivations++;
}

static void update_energy(void *source, void *surface, void *entity, int a, int b) {
    REQUIRE(source == energy[0] && surface == lab_data && entity == lab_data[0] &&
            a == 1 && b == 0 && deactivations == 1, "energy update arguments or order");
    updates++;
}

static void test_lab(int deep) {
    uintptr_t vtable[16] = {[15] = (uintptr_t)update_energy};
    void *first = lab_data[0] + 0xb8;
    memset(lab_data, 0, sizeof(lab_data));
    visits = deactivations = updates = 0;
    for (int i = 0; i < 3; ++i) {
        *(void **)(lab_data[i] + 0xb8) = i == 2 ? (void *)&first : lab_data[i+1] + 0xb8;
        *(void **)(lab_data[i] + 0x78) = lab_data;
        *(void **)(lab_data[i] + 0x1a0) = energy[i];
        *(uintptr_t **)energy[i] = vtable;
        energy[i][0x10] = i == 0 ? 4 : 1;
    }
    REQUIRE(fa_test_eol_lab(&first, &cursor, deep, perform_research, deactivate) == 2,
            "wrong Lab count");
    REQUIRE(visits == 2 && deactivations == 1 && updates == 1 && cursor == &first &&
            lab_data[1][0x104] == 0 && lab_data[2][0x104] == 1, "Lab state after update");
}

static void test_real_loops(void) {
    TestImage im;
    if (!load_factorio_image(&im)) return;
    static const char *const names[10] = {
        "_ZN8Inserter6updateEv", "_ZN15CraftingMachine6updateEv",
        "_ZN3Lab15performResearchEv", "_ZN15UpdatableEntity10deactivateER6Entity",
        "_ZN8Asteroid6updateEv", "_ZN10Projectile6updateEv",
        "_ZN17AsteroidCollector6updateEv", "_ZN5Radar6updateEv",
        "_ZN3Lab6updateEv", "_ZN15CraftingMachine6updateEv.constprop.0"
    };
    uintptr_t syms[10] = {0}, ent[8], ext[8];
    uint8_t *code = NULL;
    size_t len = 0;
    for (size_t i = 0; i < im.count; ++i) {
        const Elf64_Sym *s = &im.symbols[i];
        if (ELF64_ST_TYPE(s->st_info) != STT_FUNC || s->st_size < 14) continue;
        const char *name = im.names + s->st_name;
        if (!strncmp(name, "_ZN18EntityOrderHelpers15EntityOrderListIJ", 42) &&
            strstr(name, "EE6updateERSt5array") && !strstr(name, ".cold")) {
            code = im.image + s->st_value;
            len = s->st_size;
        }
        for (int j = 0; j < 10; ++j) {
            if (!strcmp(name, names[j])) syms[j] = (uintptr_t)im.image + s->st_value;
        }
    }
    int (*find)(const uint8_t *,size_t,const uintptr_t *,uintptr_t *) =
        dlsym(RTLD_DEFAULT,"fa_test_find_eol_hints");
    REQUIRE(code && find, "missing entity list or decoder");
    int bridges = fa_test_find_eol_bridges(code,len,(uintptr_t)code,syms,ent,ext);
    // Projectile alone (mask bit 5) also matches on the earlier inlined layout.
    if (!bridges || (bridges == 1 && ent[5])) {
        int total = 0;
        for (size_t j = 0; j < im.count; ++j) {
            const Elf64_Sym *s = im.symbols + j;
            if (ELF64_ST_TYPE(s->st_info) != STT_FUNC || s->st_size < 14) continue;
            const char *name = im.names + s->st_name;
            uint8_t *part = im.image + s->st_value;
            if (len < 4096) {
                if (strncmp(name, "_ZN18EntityOrderHelpers15EntityOrderListIJ", 42) ||
                    !strstr(name, "EE6updateIS") || strstr(name, ".cold")) continue;
            } else if (part != code) continue;
            int n = find(part,s->st_size,syms,ent);
            REQUIRE(n >= 0, "ambiguous entity hints");
            total += n;
            for (int i = 0; i < n; ++i) {
                uint8_t *hint = (uint8_t *)ent[i];
                uintptr_t tmp[8];
                hint[2] ^= 8;
                REQUIRE(find(part,s->st_size,syms,tmp) == n-1, "accepted changed hint %d",i);
                hint[2] ^= 8;
            }
        }
        REQUIRE(total == (syms[4] ? 8 : 6), "wrong number of entity hints: %d",total);
        unload_factorio_image(&im);
        return;
    }
    uintptr_t base = (uintptr_t)code;
    REQUIRE(code && fa_test_find_eol_bridges(code, len, base, syms, ent, ext) == 8,
            "expected all 8 Factorio 2.1.28 bridges");
    static const size_t offsets[8] = {0x3e2, 0x843, 0xcf0, 0x1fdf, 0x60c5, 0x4e35, 0x5f74, 0x5275};
    for (int i = 0; i < 8; i++) REQUIRE(ent[i] - base == offsets[i], "bridge %d", i);

    // Keep both Lab calls but change the status comparison in the private copy.
    code[ext[3] - base - 60] ^= 1;
    REQUIRE(fa_test_find_eol_bridges(code, len, base, syms, ent, ext) == 7 && !ent[3],
            "accepted a changed Lab update");
    unload_factorio_image(&im);
    puts("PASS real 2.1.28 offline decode");
}

int main(void) {
    test_lab(0);
    test_lab(1);
    // Synthetic asteroid loop, including a reload of the mutable iterator.
    uint8_t code[] = {
        0x49,0x8b,0x3e, 0x48,0x89,0x3b, 0x45,0x31,0xff, 0xeb,18,
        0x48,0x81,0xc7,0x48,0xff,0xff,0xff, 0xe8,0,0,0,0,
        0x48,0x8b,0x3b, 0x41,0xff,0xc7, 0x4c,0x39,0xf7, 0x74,32,
        0x48,0x8b,0x07, 0x48,0x89,0x03, 0x4c,0x39,0xf0, 0x74,0xde,
        0x0f,0x18,0x88,0x48,0xff,0xff,0xff, 0x0f,0x18,0x48,0x88,
        0x0f,0x18,0x48,0xc8, 0x0f,0x18,0x48,0x08, 0xeb,0xc9,
        0xe8,0,0,0,0
    };
    uintptr_t base = (uintptr_t)code;
    uintptr_t syms[8] = {[4] = base + 23}, ent[8], ext[8];
    REQUIRE(fa_test_find_eol_bridges(code, sizeof(code), base, syms, ent, ext) == 1 &&
            ent[4] == base && ext[4] == base + 66, "synthetic asteroid");
    for (size_t len = 0; len < sizeof(code); ++len) {
        REQUIRE(!fa_test_find_eol_bridges(code, len, base, syms, ent, ext), "truncated loop");
    }
    const int changed[] = {14, 19, 25, 28, 33, 39, 44, 46, 65};
    for (size_t i = 0; i < sizeof(changed)/sizeof(changed[0]); ++i) {
        code[changed[i]] ^= 1;
        REQUIRE(!fa_test_find_eol_bridges(code, sizeof(code), base, syms, ent, ext),
                "accepted mutation at %d", changed[i]);
        code[changed[i]] ^= 1;
    }
    test_real_loops();
    puts("PASS eol_opt");
    return 0;
}
