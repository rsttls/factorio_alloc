// ============================================================================
// ELF .symtab Resolver, Function Arena Grouping and Huge Text Remap
// ============================================================================

static void sym_sort(SymEntry *arr, uint32_t n) {
    if (n < 2U) return;
    for (uint32_t start = n >> 1; start > 0; ) {
        start--;
        uint32_t root = start;
        for (;;) {
            uint32_t child = (root << 1) + 1U;
            if (child >= n) break;
            if (child + 1U < n && arr[child].start < arr[child + 1U].start) {
                child++;
            }
            if (arr[root].start >= arr[child].start) break;
            SymEntry tmp = arr[root];
            arr[root] = arr[child];
            arr[child] = tmp;
            root = child;
        }
    }
    for (uint32_t end = n; end > 1U; ) {
        end--;
        SymEntry tmp = arr[end];
        arr[end] = arr[0];
        arr[0] = tmp;
        uint32_t root = 0;
        for (;;) {
            uint32_t child = (root << 1) + 1U;
            if (child >= end) break;
            if (child + 1U < end && arr[child].start < arr[child + 1U].start) {
                child++;
            }
            if (arr[root].start >= arr[child].start) break;
            SymEntry t2 = arr[root];
            arr[root] = arr[child];
            arr[child] = t2;
            root = child;
        }
    }
}

static void sym_init(void) {
    if (exe_x_count == 0) return;
    int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(Elf64_Ehdr)) {
        close(fd);
        return;
    }
    size_t fsz = (size_t)st.st_size;
    void *fmap = mmap(NULL, fsz, PROT_READ, MAP_PRIVATE, fd, 0);
    if (fmap == MAP_FAILED) {
        close(fd);
        return;
    }
    const uint8_t *base = (const uint8_t *)fmap;
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)base;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 ||
        eh->e_ident[EI_CLASS] != ELFCLASS64 ||
        eh->e_shoff == 0 ||
        eh->e_shentsize != sizeof(Elf64_Shdr) ||
        eh->e_shnum == 0 ||
        eh->e_shoff > fsz ||
        (size_t)eh->e_shnum * sizeof(Elf64_Shdr) > fsz - eh->e_shoff) {
        munmap(fmap, fsz);
        close(fd);
        return;
    }

    const Elf64_Shdr *shdr = (const Elf64_Shdr *)(base + eh->e_shoff);
    const Elf64_Shdr *sym_sh = NULL;
    for (uint16_t i = 0; i < eh->e_shnum; i++) {
        if (shdr[i].sh_type == SHT_SYMTAB && !sym_sh) {
            sym_sh = &shdr[i];
        }
    }
    if (!sym_sh || sym_sh->sh_entsize != sizeof(Elf64_Sym) ||
        sym_sh->sh_link >= eh->e_shnum ||
        sym_sh->sh_offset > fsz || sym_sh->sh_size > fsz - sym_sh->sh_offset) {
        munmap(fmap, fsz);
        close(fd);
        return;
    }

    const Elf64_Shdr *str_sh = &shdr[sym_sh->sh_link];
    if (str_sh->sh_type != SHT_STRTAB ||
        str_sh->sh_offset > fsz || str_sh->sh_size > fsz - str_sh->sh_offset ||
        str_sh->sh_size == 0 ||
        base[str_sh->sh_offset + str_sh->sh_size - 1U] != '\0') {
        munmap(fmap, fsz);
        close(fd);
        return;
    }

    const Elf64_Sym *syms = (const Elf64_Sym *)(base + sym_sh->sh_offset);
    size_t nsyms = (size_t)(sym_sh->sh_size / sizeof(Elf64_Sym));
    uint32_t nvalid = 0;
    fa_inv.nvtable = 0;
    fa_craft_ztv_asm = 0;
    fa_craft_ztv_fur = 0;
    fa_craft_ztv_silo = 0;
    fa_craft_ztv_asm_size = 0;
    fa_craft_ztv_fur_size = 0;
    fa_elec_es_ztv_size = 0;
    fa_recipe_list_obj_addr = 0;
    fa_recipe_list_obj_size = 0;
    fa_tl_mgr_ztv_addr = 0;
    fa_tl_mgr_ztv_size = 0;
    fa_tl_ctx_ztv_addr = 0;
    fa_tl_ctx_ztv_size = 0;
    ins_lab_vtable = fa_item_list_obj_addr = 0;
    eol_rank_vt_inserter = eol_rank_vt_acoll = 0;
    fa_dyn.vt_tbelt = 0;
    fa_dyn.vt_ubelt = 0;
    fa_dyn.vt_splitter = 0;
    fa_dyn.vt_tline = 0;
    fa_dyn.vt_container = 0;
    fa_dyn.vt_logi_container = 0;
    fa_dyn.vt_asm = 0;
    fa_dyn.vt_fur = 0;
    fa_dyn.vt_silo = 0;
    memset(fa_cb_skip.classes, 0, sizeof(fa_cb_skip.classes));
    fa_cb_skip.elec_es_vtable = 0;
    fa_cb_skip.void_es_vtable = 0;
    fa_cb_skip.es_valid = 0;
    fa_en_lazy.beacon_vtable = 0;
    for (size_t i = 0; i < nsyms; i++) {
        uint8_t st_type = ELF64_ST_TYPE(syms[i].st_info);
        if (st_type == STT_FUNC &&
            syms[i].st_size > 0 && syms[i].st_value != 0 &&
            syms[i].st_name < str_sh->sh_size) {
            nvalid++;
        } else if (st_type == STT_OBJECT && syms[i].st_value != 0 &&
                   syms[i].st_name < str_sh->sh_size) {
            const char *oname = (const char *)(base + str_sh->sh_offset + syms[i].st_name);
            if (strcmp(oname, "_ZTV23InserterControlBehavior") == 0 && syms[i].st_size >= 32U) {
                fa_cbm_ins_ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_cbm_ins_ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV32DeciderCombinatorControlBehavior") == 0 && syms[i].st_size >= 32U) {
                fa_cb_skip.classes[CB_KIND_DEC].ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_cb_skip.classes[CB_KIND_DEC].ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV35ArithmeticCombinatorControlBehavior") == 0 && syms[i].st_size >= 32U) {
                fa_cb_skip.classes[CB_KIND_ARI].ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_cb_skip.classes[CB_KIND_ARI].ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV32AssemblingMachineControlBehavior") == 0 && syms[i].st_size >= 32U) {
                fa_cb_skip.classes[CB_KIND_ASM].ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_cb_skip.classes[CB_KIND_ASM].ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV32AgriculturalTowerControlBehavior") == 0 && syms[i].st_size >= 32U) {
                fa_cb_skip.classes[CB_KIND_AGT].ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_cb_skip.classes[CB_KIND_AGT].ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV28TransportBeltControlBehavior") == 0 && syms[i].st_size >= 32U) {
                fa_cb_skip.classes[CB_KIND_BELT].ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_cb_skip.classes[CB_KIND_BELT].ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV22FurnaceControlBehavior") == 0 && syms[i].st_size >= 32U) {
                fa_cb_skip.classes[CB_KIND_FUR].ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_cb_skip.classes[CB_KIND_FUR].ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV32AsteroidCollectorControlBehavior") == 0 && syms[i].st_size >= 32U) {
                fa_cb_skip.classes[CB_KIND_AC].ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_cb_skip.classes[CB_KIND_AC].ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV19LampControlBehavior") == 0 && syms[i].st_size >= 32U) {
                fa_cb_skip.classes[CB_KIND_LAMP].ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_cb_skip.classes[CB_KIND_LAMP].ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV26MiningDrillControlBehavior") == 0 && syms[i].st_size >= 32U) {
                fa_cb_skip.classes[CB_KIND_DRILL].ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_cb_skip.classes[CB_KIND_DRILL].ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV27DisplayPanelControlBehavior") == 0 && syms[i].st_size >= 32U) {
                fa_cb_skip.classes[CB_KIND_DISP].ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_cb_skip.classes[CB_KIND_DISP].ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV32LogisticContainerControlBehavior") == 0 && syms[i].st_size >= 32U) {
                fa_cb_skip.classes[CB_KIND_LOGI].ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_cb_skip.classes[CB_KIND_LOGI].ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV20ElectricEnergySource") == 0 && syms[i].st_size >= 32U) {
                fa_cb_skip.elec_es_vtable = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
                fa_elec_es_ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV16VoidEnergySource") == 0 && syms[i].st_size >= 32U) {
                fa_cb_skip.void_es_vtable = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
            } else if (strcmp(oname, "_ZTV17AssemblingMachine") == 0 && syms[i].st_size >= 32U) {
                fa_craft_ztv_asm = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
                fa_craft_ztv_asm_size = (size_t)syms[i].st_size;
                fa_dyn.vt_asm = fa_craft_ztv_asm;
            } else if (strcmp(oname, "_ZTV7Furnace") == 0 && syms[i].st_size >= 32U) {
                fa_craft_ztv_fur = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
                fa_craft_ztv_fur_size = (size_t)syms[i].st_size;
                fa_dyn.vt_fur = fa_craft_ztv_fur;
            } else if (strcmp(oname, "_ZN13PrototypeListI15RecipePrototypeE16indexToPrototypeE") == 0 && syms[i].st_size == 24U) {
                fa_recipe_list_obj_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_recipe_list_obj_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV10RocketSilo") == 0 && syms[i].st_size >= 32U) {
                fa_craft_ztv_silo = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
                fa_dyn.vt_silo = fa_craft_ztv_silo;
            } else if (strcmp(oname, "_ZTV8Inserter") == 0 && syms[i].st_size >= 32U) {
                eol_rank_vt_inserter = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
            } else if (strcmp(oname, "_ZTV17AsteroidCollector") == 0 && syms[i].st_size >= 32U) {
                eol_rank_vt_acoll = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
            } else if (strcmp(oname, "_ZTV3Lab") == 0 && syms[i].st_size >= 0x1190U) {
                ins_lab_vtable = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
            } else if (strcmp(oname, "_ZN13PrototypeListI13ItemPrototypeE16indexToPrototypeE") == 0 && syms[i].st_size == 24U) {
                fa_item_list_obj_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
            } else if (strcmp(oname, "_ZTV13TransportBelt") == 0 && syms[i].st_size >= 32U) {
                fa_dyn.vt_tbelt = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
            } else if (strcmp(oname, "_ZTV15UndergroundBelt") == 0 && syms[i].st_size >= 32U) {
                fa_dyn.vt_ubelt = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
            } else if (strcmp(oname, "_ZTV8Splitter") == 0 && syms[i].st_size >= 32U) {
                fa_dyn.vt_splitter = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
            } else if (strcmp(oname, "_ZTV13TransportLine") == 0 && syms[i].st_size >= 32U) {
                fa_dyn.vt_tline = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
            } else if (strcmp(oname, "_ZTV15ContainerEntity") == 0 && syms[i].st_size >= 32U) {
                fa_dyn.vt_container = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
            } else if (strcmp(oname, "_ZTV17LogisticContainer") == 0 && syms[i].st_size >= 32U) {
                fa_dyn.vt_logi_container = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
            } else if (strcmp(oname, "_ZTV15BeaconPrototype") == 0 && syms[i].st_size >= 24U) {
                fa_en_lazy.beacon_vtable = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
            } else if (strcmp(oname, "_ZTV20TransportLineManager") == 0 && syms[i].st_size >= 40U) {
                fa_tl_mgr_ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_tl_mgr_ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTVZN20TransportLineManager6updateEjE13ThreadContext") == 0 && syms[i].st_size >= 64U) {
                fa_tl_ctx_ztv_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_tl_ctx_ztv_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV5Plant") == 0 && syms[i].st_size >= 0xca8U) {
                fa_agt_ztv_plant_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_agt_ztv_plant_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZTV4Tree") == 0 && syms[i].st_size >= 0xca8U) {
                fa_agt_ztv_tree_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_agt_ztv_tree_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZN13PrototypeListI15EntityPrototypeE16indexToPrototypeE") == 0 && syms[i].st_size == 24U) {
                fa_agt_ent_proto_list_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_agt_ent_proto_list_size = (size_t)syms[i].st_size;
            } else if (strcmp(oname, "_ZN18CollisionMaskIndex20indexToCollisionMaskE") == 0 && syms[i].st_size == 24U) {
                fa_agt_cmask_list_addr = exe_load_bias + (uintptr_t)syms[i].st_value;
                fa_agt_cmask_list_size = (size_t)syms[i].st_size;
            }
            if (fa_inv.nvtable < 16U &&
                (strcmp(oname, "_ZTV9Inventory") == 0 ||
                 strcmp(oname, "_ZTV16InventoryWithBar") == 0 ||
                 strcmp(oname, "_ZTV20InventoryWithFilters") == 0 ||
                 strcmp(oname, "_ZTV23InventoryWithStackLimit") == 0 ||
                 strcmp(oname, "_ZTV24InventoryWithWeightLimit") == 0 ||
                 strcmp(oname, "_ZTV26InventoryWithFiltersAndBar") == 0 ||
                 strcmp(oname, "_ZTV28InventoryWithCustomStackSize") == 0 ||
                 strcmp(oname, "_ZTV15LinkedInventory") == 0)) {
                fa_inv.vtables[fa_inv.nvtable++] = exe_load_bias + (uintptr_t)syms[i].st_value + 0x10U;
            }
        }
    }
    if (nvalid == 0) {
        munmap(fmap, fsz);
        close(fd);
        return;
    }

    size_t tab_bytes = (size_t)nvalid * sizeof(SymEntry);
    SymEntry *tab = (SymEntry *)mmap(NULL, tab_bytes, PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (tab == MAP_FAILED) {
        munmap(fmap, fsz);
        close(fd);
        return;
    }

    uint32_t out_i = 0;
    for (size_t i = 0; i < nsyms; i++) {
        if (ELF64_ST_TYPE(syms[i].st_info) == STT_FUNC &&
            syms[i].st_size > 0 && syms[i].st_value != 0 &&
            syms[i].st_name < str_sh->sh_size) {
            tab[out_i].start    = syms[i].st_value;
            tab[out_i].end      = syms[i].st_value + syms[i].st_size;
            tab[out_i].name_off = syms[i].st_name;
            out_i++;
        }
    }

    size_t pg = 4096ULL;
    size_t str_off = (size_t)str_sh->sh_offset;
    size_t str_sz  = (size_t)str_sh->sh_size;
    size_t map_off = str_off & ~(pg - 1ULL);
    size_t delta   = str_off - map_off;
    void *smap = mmap(NULL, delta + str_sz, PROT_READ, MAP_PRIVATE, fd, (off_t)map_off);
    munmap(fmap, fsz);
    close(fd);
    if (smap == MAP_FAILED) {
        munmap(tab, tab_bytes);
        return;
    }

    sym_sort(tab, nvalid);
    sym_strtab      = (const char *)smap + delta;
    sym_strtab_size = str_sz;
    sym_table       = tab;
    sym_count       = nvalid;
}

// Release the symbol mappings after startup when grouping is disabled or unavailable.
static void sym_release(void) {
    if (!sym_table) return;
    munmap(sym_table, (size_t)sym_count * sizeof(*sym_table));
    uintptr_t str_base = (uintptr_t)sym_strtab & ~4095ULL;
    size_t str_bytes = (uintptr_t)sym_strtab - str_base + sym_strtab_size;
    munmap((void *)str_base, str_bytes);
    sym_table = NULL;
    sym_count = 0;
    sym_strtab = NULL;
    sym_strtab_size = 0;
}

static inline const SymEntry *sym_lookup(uintptr_t caller) {
    if (!sym_table || sym_count == 0) return NULL;
    int in_exe = 0;
    for (int i = 0; i < exe_x_count; i++) {
        if (caller >= exe_x_start[i] && caller < exe_x_end[i]) {
            in_exe = 1;
            break;
        }
    }
    if (!in_exe) return NULL;
    uint64_t rel = (uint64_t)(caller - exe_load_bias);
    uint32_t lo = 0, hi = sym_count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (sym_table[mid].start <= rel) lo = mid + 1U;
        else hi = mid;
    }
    if (lo == 0) return NULL;
    uint32_t idx = lo - 1U;
    if (rel < sym_table[idx].end) return &sym_table[idx];
    // Handle duplicate/overlapping outer symbol sharing an earlier start
    while (idx > 0 && sym_table[idx - 1U].start == sym_table[lo - 1U].start) {
        idx--;
        if (rel < sym_table[idx].end) return &sym_table[idx];
    }
    return NULL;
}

static inline const char *sym_name_at(uint32_t off) {
    if (!sym_strtab || off >= sym_strtab_size) return NULL;
    return sym_strtab + off;
}

static inline int sym_ends_with(const char *s, const char *suf) {
    if (!s || !suf) return 0;
    size_t sl = strlen(s);
    size_t fl = strlen(suf);
    if (sl < fl) return 0;
    return memcmp(s + sl - fl, suf, fl) == 0;
}

static uint16_t func_arena_find(uint64_t fkey) {
    if (!func_arena_table) return 0xFFFFU;
    uint32_t idx = (uint32_t)(hash64(fkey) & (FUNC_ARENA_SIZE - 1U));
    for (uint32_t pr = 0; pr < 256U; pr++) {
        uint64_t k = func_arena_table[idx].key;
        if (k == fkey) return func_arena_table[idx].arena_id;
        if (k == 0) return 0xFFFFU;
        idx = (idx + 1U) & (FUNC_ARENA_SIZE - 1U);
    }
    return 0xFFFFU;
}

static void func_arena_insert(uint64_t fkey, uint16_t aid) {
    if (!func_arena_table) return;
    uint32_t idx = (uint32_t)(hash64(fkey) & (FUNC_ARENA_SIZE - 1U));
    for (uint32_t pr = 0; pr < 256U; pr++) {
        uint64_t k = func_arena_table[idx].key;
        if (k == 0 || k == fkey) {
            func_arena_table[idx].key      = fkey;
            func_arena_table[idx].arena_id = aid;
            return;
        }
        idx = (idx + 1U) & (FUNC_ARENA_SIZE - 1U);
    }
}

static int is_factorio_process(void) {
    const char *prog = program_invocation_short_name;
    if (!prog) return 0;
    return strncmp(prog, "factorio", 8) == 0;
}

static int is_target_process(void) {
    if (env_flag("FA_FORCE_INIT", 0)) return 1;
    return is_factorio_process();
}

static int detect_free_1gb_hugepages(void) {
    int fd = open("/sys/kernel/mm/hugepages/hugepages-1048576kB/free_hugepages", O_RDONLY);
    if (fd < 0) return 0;
    char buf[32];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';
    return atoi(buf);
}

static size_t remap_range_2m(uintptr_t seg_start, uintptr_t seg_end, int prot) {
    const uintptr_t align_2m = 2ULL << 20;
    uintptr_t a_start = (seg_start + align_2m - 1ULL) & ~(align_2m - 1ULL);
    uintptr_t a_end   = seg_end & ~(align_2m - 1ULL);
    if (a_end <= a_start) return 0;

    uintptr_t self_pc = (uintptr_t)&remap_range_2m;
    if (self_pc >= a_start && self_pc < a_end) return 0;

    size_t len = (size_t)(a_end - a_start);
    void *tmp = mmap_2m_aligned(len, 1);
    if (!tmp) return 0;

    memcpy(tmp, (const void *)a_start, len);
    if (madvise(tmp, len, MADV_COLLAPSE) != 0) {
        if (cfg_stats) {
            static const char msg[] = "[FA] warn: MADV_COLLAPSE failed, keeping original segment mapping\n";
            fa_write_stderr(msg, sizeof(msg) - 1);
        }
        munmap(tmp, len);
        return 0;
    }
    if (mprotect(tmp, len, prot) != 0) {
        munmap(tmp, len);
        return 0;
    }
    void *m = mremap(tmp, len, len, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)a_start);
    if (m == MAP_FAILED) {
        munmap(tmp, len);
        return 0;
    }
    return len;
}

static void remap_exe_huge_segments(void) {
    if (!cfg_target_proc || cfg_huge_text <= 0) return;
    const Elf64_Phdr *phdr = (const Elf64_Phdr *)getauxval(AT_PHDR);
    unsigned long phnum = getauxval(AT_PHNUM);
    if (!phdr || phnum == 0) return;

    int found_bias = 0;
    for (unsigned long i = 0; i < phnum; i++) {
        if (phdr[i].p_type == PT_PHDR) {
            found_bias = 1;
            break;
        }
    }
    if (!found_bias) return;

    size_t total = 0;
    for (unsigned long i = 0; i < phnum; i++) {
        uintptr_t s = exe_load_bias + (uintptr_t)phdr[i].p_vaddr;
        uintptr_t e = s + (uintptr_t)phdr[i].p_memsz;
        if (phdr[i].p_type == PT_LOAD && (phdr[i].p_flags & (PF_R | PF_X)) == (PF_R | PF_X)) {
            int prot = PROT_READ | PROT_EXEC | ((phdr[i].p_flags & PF_W) ? PROT_WRITE : 0);
            total += remap_range_2m(s, e, prot);
        } else if (cfg_huge_text >= 2) {
            if (phdr[i].p_type == PT_LOAD && phdr[i].p_flags == PF_R) {
                total += remap_range_2m(s, e, PROT_READ);
            } else if (phdr[i].p_type == PT_GNU_RELRO) {
                total += remap_range_2m(s, e, PROT_READ);
            }
        }
    }
    huge_text_bytes = total;
}
