// ============================================================================
// ELF .symtab Symbol Resolver, Semantic Categorizer, Huge Text Remap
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

static void sym_parse_build_id(const uint8_t *base, size_t off, size_t sz) {
    size_t pos = 0;
    while (pos + sizeof(Elf64_Nhdr) <= sz) {
        const Elf64_Nhdr *nh = (const Elf64_Nhdr *)(base + off + pos);
        size_t name_off = pos + sizeof(Elf64_Nhdr);
        size_t name_aln = ((size_t)nh->n_namesz + 3ULL) & ~3ULL;
        size_t desc_off = name_off + name_aln;
        size_t desc_aln = ((size_t)nh->n_descsz + 3ULL) & ~3ULL;
        if (desc_off > sz || desc_aln > sz - desc_off) break;
        if (nh->n_type == NT_GNU_BUILD_ID && nh->n_namesz == 4 &&
            memcmp(base + off + name_off, "GNU", 4) == 0 && nh->n_descsz > 0) {
            static const char hex[] = "0123456789abcdef";
            size_t n = nh->n_descsz;
            if (n > 32U) n = 32U;
            const uint8_t *d = base + off + desc_off;
            for (size_t i = 0; i < n; i++) {
                exe_build_id[i * 2U]     = hex[d[i] >> 4];
                exe_build_id[i * 2U + 1] = hex[d[i] & 0xFU];
            }
            exe_build_id[n * 2U] = '\0';
            return;
        }
        pos = desc_off + desc_aln;
    }
}

static void sym_init(void) {
    if (!cfg_sym || exe_x_count == 0) return;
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
        if (shdr[i].sh_type == SHT_NOTE && exe_build_id[0] == '\0' &&
            shdr[i].sh_offset <= fsz && shdr[i].sh_size <= fsz - shdr[i].sh_offset) {
            sym_parse_build_id(base, (size_t)shdr[i].sh_offset, (size_t)shdr[i].sh_size);
        } else if (shdr[i].sh_type == SHT_SYMTAB && !sym_sh) {
            sym_sh = &shdr[i];
        }
    }
    if (exe_build_id[0] == '\0') {
        snprintf(exe_build_id, sizeof(exe_build_id), "nobid-%016llx-%016llx",
                 (unsigned long long)eh->e_entry, (unsigned long long)fsz);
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
    for (size_t i = 0; i < nsyms; i++) {
        if (ELF64_ST_TYPE(syms[i].st_info) == STT_FUNC &&
            syms[i].st_size > 0 && syms[i].st_value != 0 &&
            syms[i].st_name < str_sh->sh_size) {
            nvalid++;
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

static uint8_t sym_classify(const char *mangled, uint32_t slot_size) {
    if (!mangled) return CAT_NONE;
    if (strstr(mangled, "25TransportLineDeserialiser")) {
        return CAT_DESERIALISER_TMP;
    }
    if (slot_size == 320U) {
        if (strstr(mangled, "24TransportBeltConnectableC") ||
            strstr(mangled, "15UndergroundBelt") ||
            strstr(mangled, "24UndergroundBeltPrototype") ||
            strstr(mangled, "8Splitter") ||
            strstr(mangled, "17SplitterPrototype") ||
            strstr(mangled, "12LaneSplitter") ||
            strstr(mangled, "21LaneSplitterPrototype") ||
            strstr(mangled, "13TransportLine20unmergeTransportLine")) {
            return CAT_TRANSPORT_LINE;
        }
        if (strstr(mangled, "registerLoaderI13TransportBelt") ||
            strstr(mangled, "22TransportBeltPrototype14createInternal")) {
            return CAT_TRANSPORT_BELT;
        }
    }
    if (slot_size >= 384U &&
        (strstr(mangled, "registerLoaderI15UndergroundBelt") ||
         strstr(mangled, "24UndergroundBeltPrototype14createInternal"))) {
        return CAT_UNDERGROUND_BELT;
    }
    if (slot_size >= 704U &&
        (strstr(mangled, "registerLoaderI8Splitter") ||
         strstr(mangled, "17SplitterPrototype14createInternal"))) {
        return CAT_SPLITTER;
    }
    if (slot_size >= 576U &&
        (strstr(mangled, "registerLoaderI6Loader") ||
         strstr(mangled, "15LoaderPrototype14createInternal"))) {
        return CAT_LOADER;
    }
    if (slot_size >= 320U &&
        (strstr(mangled, "registerLoaderI10LinkedBelt") ||
         strstr(mangled, "19LinkedBeltPrototype14createInternal"))) {
        return CAT_LINKED_BELT;
    }
    if (slot_size >= 448U &&
        (strstr(mangled, "registerLoaderI12LaneSplitter") ||
         strstr(mangled, "21LaneSplitterPrototype14createInternal"))) {
        return CAT_LANE_SPLITTER;
    }
    if (strstr(mangled, "CompactDequeI19ItemOnTransportLine")) {
        return CAT_BELT_ITEMS;
    }
    if (slot_size >= 576U &&
        (strstr(mangled, "registerLoaderI8Inserter") ||
         strstr(mangled, "17InserterPrototype14createInternal"))) {
        return CAT_INSERTER;
    }
    if (slot_size >= 576U &&
        (strstr(mangled, "registerLoaderI17AssemblingMachine") ||
         strstr(mangled, "26AssemblingMachinePrototype14createInternal"))) {
        return CAT_ASSEMBLER;
    }
    if (slot_size >= 320U &&
        (strstr(mangled, "registerLoaderI12ElectricPole") ||
         strstr(mangled, "21ElectricPolePrototype14createInternal"))) {
        return CAT_ELECTRIC_POLE;
    }
    if (slot_size >= 320U &&
        (strstr(mangled, "registerLoaderI4Pipe") ||
         strstr(mangled, "13PipePrototype14createInternal") ||
         strstr(mangled, "registerLoaderI12PipeToGround") ||
         strstr(mangled, "21PipeToGroundPrototype14createInternal"))) {
        return CAT_PIPE;
    }
    if (strstr(mangled, "8FluidBox")) {
        return CAT_FLUID_BOX;
    }
    if (slot_size >= 4096U && strstr(mangled, "5Chunk")) {
        return CAT_CHUNK;
    }
    if (strstr(mangled, "luaM_realloc_") || strstr(mangled, "luaD_") ||
        strstr(mangled, "luaH_") || strstr(mangled, "luaS_")) {
        return CAT_LUA;
    }
    if (strstr(mangled, "6Sprite") || strstr(mangled, "13RotatedSprite")) {
        return CAT_SPRITE_COLD;
    }
    if (strncmp(mangled, "_ZN12PropertyTree", 17) == 0 ||
        strncmp(mangled, "_ZNK12PropertyTree", 18) == 0 ||
        strstr(mangled, "St6vectorI12PropertyTree") != NULL) {
        return CAT_PROPTREE_COLD;
    }
    return CAT_NONE;
}

static uint8_t sym_tier_classify(const char *mangled) {
    if (!mangled || cfg_tier <= 0 || !cfg_target_proc) return TIER_HOT;
    if (strstr(mangled, "14MapSetupHelper") != NULL ||
        strstr(mangled, "25TransportLineDeserialiser") != NULL ||
        strncmp(mangled, "_ZN12PropertyTree", 17) == 0 ||
        strncmp(mangled, "_ZNK12PropertyTree", 18) == 0 ||
        strstr(mangled, "St6vectorI12PropertyTree") != NULL) {
        return TIER_COLD;
    }
    if (cfg_tier < 2) return TIER_HOT;
    if (strstr(mangled, "St6vectorI6Sprite") != NULL ||
        strstr(mangled, "13RotatedSprite") != NULL ||
        strstr(mangled, "St6vectorI9Animation") != NULL ||
        strncmp(mangled, "_ZN15PrototypeLoader", 20) == 0 ||
        strstr(mangled, "registerLoaderI14ResourceEntityJ") != NULL ||
        strstr(mangled, "registerLoaderI10SolarPanelJ") != NULL ||
        strstr(mangled, "registerLoaderI4RailJ") != NULL ||
        strstr(mangled, "registerLoaderI11RailSupportJ") != NULL ||
        strstr(mangled, "registerLoaderI12RailRemnantsJ") != NULL ||
        strstr(mangled, "registerLoaderI5CliffJ") != NULL ||
        strstr(mangled, "registerLoaderI4TreeJ") != NULL ||
        strstr(mangled, "registerLoaderI5PlantJ") != NULL ||
        strstr(mangled, "registerLoaderI12SimpleEntityJ") != NULL ||
        strstr(mangled, "20loadCompactDequeDataIfE") != NULL ||
        strstr(mangled, "I13ChunkPositionSt4pairIKS0_St5arrayIS3_I2IDI13TilePrototypet") != NULL) {
        return TIER_COLD;
    }
    if (cfg_tier >= 3 && strncmp(mangled, "_ZN9ForceDataC", 14) == 0) {
        return TIER_COLD;
    }
    return TIER_HOT;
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

static void format_sym_name(const char *mangled, char *out, size_t cap) {
    if (!mangled || !*mangled || cap < 4) {
        if (cap > 0) out[0] = '\0';
        return;
    }
    const char *p = mangled;
    size_t pos = 0;
    if (p[0] == '_' && p[1] == 'Z') {
        p += 2;
        if (*p == 'N') {
            p++;
            while (*p >= '0' && *p <= '9') {
                size_t len = 0;
                while (*p >= '0' && *p <= '9') {
                    len = len * 10U + (size_t)(*p - '0');
                    p++;
                }
                if (len == 0 || strlen(p) < len) break;
                if (pos > 0 && pos + 2 < cap) {
                    out[pos++] = ':';
                    out[pos++] = ':';
                }
                size_t copy = len;
                if (pos + copy >= cap) copy = cap - pos - 1U;
                memcpy(out + pos, p, copy);
                pos += copy;
                p += len;
                if (pos + 1 >= cap) break;
                if (*p == 'C' || *p == 'D') {
                    if (pos + 5 < cap) {
                        memcpy(out + pos, "::", 2); pos += 2;
                        if (*p == 'D') out[pos++] = '~';
                        out[pos++] = 'c'; out[pos++] = 't';
                    }
                    break;
                }
                if (*p == 'I') {
                    break;
                }
            }
        }
    }
    if (pos == 0) {
        snprintf(out, cap, "%s", mangled);
    } else {
        out[pos] = '\0';
    }
}

static int is_target_process(void) {
    if (env_flag("FA_FORCE_INIT", 0)) return 1;
    const char *prog = program_invocation_short_name;
    if (!prog) return 0;
    return strncmp(prog, "factorio", 8) == 0;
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
