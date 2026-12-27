// InfiniteVector charts have a signed origin and size instead of a begin/end
// pointer pair. The pending-bit lookup is inline in Radar::update. Restrict
// the change to that method, even when Morton indexing has a shared symbol.
typedef struct {
    FaLoopText text;
    size_t anchor; // instruction after ForceData::getChartSafe
    int separate;
    uintptr_t morton, table;
} FaVectorRadar;
static FaVectorRadar vector_radar;

// Offsets in a template are local to the matched basic blocks. Remove address
// operands before comparing instruction streams. Check the targets separately.
static int vector_match(const uint8_t *p, size_t a, size_t b, uint64_t expected,
                        const uint16_t *ends, size_t n) {
    uint8_t buf[768];
    if (b <= a || b-a > sizeof(buf)) return 0;
    memcpy(buf,p+a,b-a);
    for (size_t i = 0; i < n; ++i) {
        if (ends[i] < a+4 || ends[i] > b) return 0;
        memset(buf + ends[i]-a-4,0,4);
    }
    return fa_loop_signature(buf,b-a) == expected;
}

static uintptr_t vector_rel(const uint8_t *next) {
    return (uintptr_t)next + (intptr_t)fa_rscan_read_i32(next-4);
}

static int vector_table_valid(uintptr_t addr) {
    FaImage image = fa_main_image();
    if (addr < image.bias || (addr & 7)) return 0;
    // The game fills this table in BSS after our constructor runs.
    for (size_t i = 0; i < image.count; ++i) {
        const Elf64_Phdr *ph = image.phdr + i;
        if (ph->p_type != PT_LOAD || !(ph->p_flags & PF_R) || ph->p_memsz < 2048) continue;
        uintptr_t va = addr - image.bias;
        if (va >= ph->p_vaddr && va - ph->p_vaddr <= ph->p_memsz - 2048) return 1;
    }
    return 0;
}

static int vector_morton_match(FaVectorRadar *r) {
    const uint8_t *base = r->text.code;
    size_t i = r->anchor;
    if (r->separate) {
        if (i < 0x163 || r->text.len-i < 0x4d4 - 0x163) return 0;
        const uint8_t *p = base + (i-0x163);
        FaLoopText m = fa_loop_symbol("_ZN4Util11mortonIndexEii");
        const uint16_t offsets[] = {0x20,0x2b,0x38,0x4d,0x58,0x73,0x88,0x93};
        if (m.len != 0xa2 || !vector_match(m.code,0,m.len,0x019ff4b7939674a9ULL,offsets,8) ||
            !vector_match(p,0x2e6,0x346,0x8ab54d8ba9b56667ULL,(uint16_t[]){0x2f1},1) ||
            !vector_match(p,0x47c,0x4d4,0xe2a30e959ed69481ULL,(uint16_t[]){0x494},1) ||
            vector_rel(p+0x2f1) != (uintptr_t)m.code || vector_rel(p+0x494) != (uintptr_t)m.code)
            return 0;
        r->morton = (uintptr_t)m.code;
        r->table = (uint32_t)fa_rscan_read_i32(m.code + offsets[0]-4);
        for (size_t j = 1; j < 8; ++j)
            if ((uint32_t)fa_rscan_read_i32(m.code+offsets[j]-4) != r->table) return 0;
    } else {
        if (i < 0x1f5 || r->text.len-i < 0x3e7 - 0x1f5) return 0;
        const uint8_t *p = base + (i-0x1f5);
        if (!vector_match(p,0x346,0x3e7,0xca90c2bd46f1209fULL,(uint16_t[]){0x36b},1)) return 0;
        r->table = vector_rel(p+0x36b);
    }
    return vector_table_valid(r->table);
}

static int vector_discover(FaVectorRadar *out) {
    FaLoopText t = fa_loop_symbol("_ZN5Radar6updateEv");
    FaLoopText chart = fa_loop_symbol("_ZN9ForceData12getChartSafeE12SurfaceIndex");
    if (!chart.code || !t.code) return 0;
    int found = 0;
    for (size_t i = 5; i + 4 < t.len; ++i) {
        if (t.code[i-5] != 0xe8 || vector_rel(t.code+i) != (uintptr_t)chart.code) continue;
        FaVectorRadar r = {t,i,t.code[i] == 0xf3,0,0};
        if (!vector_morton_match(&r)) continue;
        if (found) return 0;
        *out = r;
        found = 1;
    }
    return found;
}

extern const uint8_t fa_vector_leaf[], fa_vector_end[], fa_vector_inline[];
__asm__(
    ".pushsection .text.fa_vector,\"ax\",@progbits\n"
    ".hidden fa_vector_leaf,fa_vector_inline,fa_vector_end\n"
    ".globl fa_vector_leaf,fa_vector_inline,fa_vector_end\n"
    "fa_vector_leaf:\n"
    " movl %edi,%edx\n sarl $31,%edx\n addl %edi,%edi\n xorl %edi,%edx\n"
    " movl %esi,%ecx\n sarl $31,%ecx\n addl %esi,%esi\n xorl %esi,%ecx\n"
    " movabsq $0x5555555555555555,%rdi\n pdepq %rdi,%rdx,%rax\n"
    " addq %rdi,%rdi\n pdepq %rdi,%rcx,%rcx\n orq %rcx,%rax\n ret\n"
    "fa_vector_inline:\n"
    // EBX/ECX are already zigzagged. The inline lookup uses three bytes
    // per axis. The continuation shifts RCX by six and tests bit RAX & 63.
    " movabsq $0x555555555555,%r11\n pdepq %r11,%rbx,%rax\n"
    " addq %r11,%r11\n pdepq %r11,%rcx,%rcx\n orq %rax,%rcx\n movq %rcx,%rax\n"
    "fa_vector_end:\n .popsection\n"
);

__attribute__((target("bmi2")))
static void vector_key(FaLoopFrame *f) {
    uint64_t z;
    if (vector_radar.separate) {
        z = fa_radar_morton_key_bmi2((int32_t)f->rdi,(int32_t)f->rsi);
    } else {
        z = _pdep_u64(f->rbx,0x555555555555ULL) | _pdep_u64(f->rcx,0xaaaaaaaaaaaaULL);
    }
    if (cfg_radar_opt == 2) {
        uint64_t ref = 0;
        if (vector_radar.separate) {
            ref = ((uint64_t (*)(int32_t,int32_t))vector_radar.morton)((int32_t)f->rdi,(int32_t)f->rsi);
        } else {
            const uint64_t *table = (const uint64_t *)vector_radar.table;
            for (int i = 0; i < 3; ++i) {
                uint64_t x = table[(f->rbx >> (8*i)) & 255];
                uint64_t y = table[(f->rcx >> (8*i)) & 255];
                ref |= (x | (y << 1)) << (16*i);
            }
        }
        __atomic_fetch_add(&radar_stat_calls,1,__ATOMIC_RELAXED);
        if (ref != z) __atomic_fetch_add(&radar_stat_mismatch,1,__ATOMIC_RELAXED);
        z = ref;
    }
    f->rax = z;
    if (!vector_radar.separate) f->rcx = z;
}

static int vector_install_key(FaVectorRadar *r) {
    FaLoopText t = r->text;
    if (!r->separate) {
        size_t off = r->anchor + (0x35e - 0x1f5);
        size_t end = off + (0x3ba - 0x35e);
        if (!fa_loop_boundaries(t,off,end,end-off)) return 0;
        FaCodePatch patch = fa_loop_call(t.code+off, vector_key, t.code+end);
        if (cfg_radar_opt == 1) {
            size_t n = (uintptr_t)fa_vector_end - (uintptr_t)fa_vector_inline;
            if (n > end-off || end-off > sizeof(patch.bytes)) return 0;
            patch.len = end-off;
            memset(patch.bytes,0x90,patch.len);
            memcpy(patch.bytes,fa_vector_inline,n);
        }
        return fa_apply_patches(&patch,1);
    }
    uint8_t *page = fa_rscan_alloc_near((uintptr_t)t.code);
    if (!page) return 0;
    if (cfg_radar_opt == 1) {
        memcpy(page,fa_vector_leaf,(uintptr_t)fa_vector_inline-(uintptr_t)fa_vector_leaf);
    } else {
        FaCodePatch call = fa_loop_header(page,vector_key);
        memcpy(page,call.bytes,call.len);
        page[call.len] = 0xc3;
    }
    FaCodePatch patches[2];
    for (int i = 0; i < 2; ++i) {
        size_t off = r->anchor + ((i ? 0x48f : 0x2ec)-0x163);
        if (!fa_loop_boundaries(t,off,off+5,5) ||
            !fa_rscan_patch_site(&patches[i],(uintptr_t)t.code+off,5,(uintptr_t)page)) goto fail;
        patches[i].bytes[0] = 0xe8;
    }
    if (mprotect(page,4096,PROT_READ|PROT_EXEC) == 0 && fa_apply_patches(patches,2)) return 1;
fail:
    munmap(page,4096);
    return 0;
}

static void install_vector_radar(void) {
    if (!cfg_radar_opt || fa_radar.valid || !sym_table || !sym_strtab || !fa_has_bmi2() ||
        !vector_discover(&vector_radar)) return;
    fa_radar.valid = 1;
    fa_radar.func_len = vector_radar.text.len;
    fa_radar.table_addr = vector_radar.table;
    radar_opt_active = vector_install_key(&vector_radar);
}
