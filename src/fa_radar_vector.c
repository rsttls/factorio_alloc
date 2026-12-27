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
static int vector_match(const uint8_t *p, size_t a, size_t b, uint64_t expected, const uint16_t *ends,
                        size_t n) {
    uint8_t buf[768];
    if (b <= a || b - a > sizeof(buf)) return 0;
    memcpy(buf, p + a, b - a);
    for (size_t i = 0; i < n; ++i) {
        if (ends[i] < a + 4 || ends[i] > b) return 0;
        memset(buf + ends[i] - a - 4, 0, 4);
    }
    return fa_loop_signature(buf, b - a) == expected;
}

static uintptr_t vector_rel(const uint8_t *next) {
    return (uintptr_t)next + (intptr_t)fa_rscan_read_i32(next - 4);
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
        if (i < 0x163 || r->text.len - i < 0x4d4 - 0x163) return 0;
        const uint8_t *p = base + (i - 0x163);
        FaLoopText m = fa_loop_symbol("_ZN4Util11mortonIndexEii");
        const uint16_t offsets[] = {0x20, 0x2b, 0x38, 0x4d, 0x58, 0x73, 0x88, 0x93};
        if (m.len != 0xa2 || !vector_match(m.code, 0, m.len, 0x019ff4b7939674a9ULL, offsets, 8) ||
            !vector_match(p, 0x2e6, 0x346, 0x8ab54d8ba9b56667ULL, (uint16_t[]){0x2f1}, 1) ||
            !vector_match(p, 0x47c, 0x4d4, 0xe2a30e959ed69481ULL, (uint16_t[]){0x494}, 1) ||
            vector_rel(p + 0x2f1) != (uintptr_t)m.code || vector_rel(p + 0x494) != (uintptr_t)m.code)
            return 0;
        r->morton = (uintptr_t)m.code;
        r->table = (uint32_t)fa_rscan_read_i32(m.code + offsets[0] - 4);
        for (size_t j = 1; j < 8; ++j)
            if ((uint32_t)fa_rscan_read_i32(m.code + offsets[j] - 4) != r->table) return 0;
    } else {
        if (i < 0x1f5 || r->text.len - i < 0x3e7 - 0x1f5) return 0;
        const uint8_t *p = base + (i - 0x1f5);
        if (!vector_match(p, 0x346, 0x3e7, 0xca90c2bd46f1209fULL, (uint16_t[]){0x36b}, 1)) return 0;
        r->table = vector_rel(p + 0x36b);
    }
    return vector_table_valid(r->table);
}

static int vector_discover(FaVectorRadar *out) {
    FaLoopText t = fa_loop_symbol("_ZN5Radar6updateEv");
    FaLoopText chart = fa_loop_symbol("_ZN9ForceData12getChartSafeE12SurfaceIndex");
    if (!chart.code || !t.code) return 0;
    int found = 0;
    for (size_t i = 5; i + 4 < t.len; ++i) {
        if (t.code[i - 5] != 0xe8 || vector_rel(t.code + i) != (uintptr_t)chart.code) continue;
        FaVectorRadar r = {t, i, t.code[i] == 0xf3, 0, 0};
        if (!vector_morton_match(&r)) continue;
        if (found) return 0;
        *out = r;
        found = 1;
    }
    return found;
}

extern const uint8_t fa_vector_leaf[], fa_vector_end[], fa_vector_inline[];
__asm__(".pushsection .text.fa_vector,\"ax\",@progbits\n"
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
        "fa_vector_end:\n .popsection\n");

__attribute__((target("bmi2"))) static void vector_key(FaLoopFrame *f) {
    uint64_t z;
    if (vector_radar.separate) {
        z = fa_radar_morton_key_bmi2((int32_t)f->rdi, (int32_t)f->rsi);
    } else {
        z = _pdep_u64(f->rbx, 0x555555555555ULL) | _pdep_u64(f->rcx, 0xaaaaaaaaaaaaULL);
    }
    if (cfg_radar_opt == 2) {
        uint64_t ref = 0;
        if (vector_radar.separate) {
            ref = ((uint64_t (*)(int32_t, int32_t))vector_radar.morton)((int32_t)f->rdi, (int32_t)f->rsi);
        } else {
            const uint64_t *table = (const uint64_t *)vector_radar.table;
            for (int i = 0; i < 3; ++i) {
                uint64_t x = table[(f->rbx >> (8 * i)) & 255];
                uint64_t y = table[(f->rcx >> (8 * i)) & 255];
                ref |= (x | (y << 1)) << (16 * i);
            }
        }
        __atomic_fetch_add(&radar_stat_calls, 1, __ATOMIC_RELAXED);
        if (ref != z) __atomic_fetch_add(&radar_stat_mismatch, 1, __ATOMIC_RELAXED);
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
        if (!fa_loop_boundaries(t, off, end, end - off)) return 0;
        FaCodePatch patch = fa_loop_call(t.code + off, vector_key, t.code + end);
        if (cfg_radar_opt == 1) {
            size_t n = (uintptr_t)fa_vector_end - (uintptr_t)fa_vector_inline;
            if (n > end - off || end - off > sizeof(patch.bytes)) return 0;
            patch.len = end - off;
            memset(patch.bytes, 0x90, patch.len);
            memcpy(patch.bytes, fa_vector_inline, n);
        }
        return fa_apply_patches(&patch, 1);
    }
    uint8_t *page = fa_rscan_alloc_near((uintptr_t)t.code);
    if (!page) return 0;
    if (cfg_radar_opt == 1) {
        memcpy(page, fa_vector_leaf, (uintptr_t)fa_vector_inline - (uintptr_t)fa_vector_leaf);
    } else {
        FaCodePatch call = fa_loop_header(page, vector_key);
        memcpy(page, call.bytes, call.len);
        page[call.len] = 0xc3;
    }
    FaCodePatch patches[2];
    for (int i = 0; i < 2; ++i) {
        size_t off = r->anchor + ((i ? 0x48f : 0x2ec) - 0x163);
        if (!fa_loop_boundaries(t, off, off + 5, 5) ||
            !fa_rscan_patch_site(&patches[i], (uintptr_t)t.code + off, 5, (uintptr_t)page))
            goto fail;
        patches[i].bytes[0] = 0xe8;
    }
    if (mprotect(page, 4096, PROT_READ | PROT_EXEC) == 0 && fa_apply_patches(patches, 2)) return 1;
fail:
    munmap(page, 4096);
    return 0;
}

typedef struct {
    const uint8_t *base;
    int32_t size;
    int32_t offset;
} FaInfiniteVector;

static int vector_index(const FaInfiniteVector *v, int32_t key, size_t *i) {
    int64_t index = (int64_t)key + v->offset;
    if (index < 0 || index >= v->size || !v->base) return 0;
    *i = (size_t)index;
    return 1;
}

// A missing column or entry is a candidate, not an automatic fallback. The
// native ring stops on the first non-pending hole. For a column pass keep the
// earliest ring rank even when several columns have holes or equal timestamps.
__attribute__((target("bmi2"))) static FaRadarScanResult
vector_select(const uint8_t *chart, const uint8_t *settings, uint64_t center, int r, int old, int mode) {
    FaRadarScanResult fallback = {0, 2};
    if (!chart || !settings || r < 0 || r > FA_RSCAN_M) return fallback;
    int32_t cx = (int32_t)center, cy = (int32_t)(center >> 32);
    uint32_t w = fa_rscan_read_u32_at(settings, old ? 0xa0 : 0x98);
    uint32_t h = fa_rscan_read_u32_at(settings, old ? 0xa4 : 0x9c);
    // GCC treats a zero dimension as unbounded. Clang still checks it.
    int64_t x0 = (int64_t)cx - r, x1 = (int64_t)cx + r;
    int64_t y0 = (int64_t)cy - r, y1 = (int64_t)cy + r;
    if (x0 < -67108864 || x1 > 67108863 || y0 < -67108864 || y1 > 67108863 ||
        ((!old || w) && (x0 * 32 + 31 < -(int64_t)(w >> 1) || x1 * 32 > (w >> 1))) ||
        ((!old || h) && (y0 * 32 + 31 < -(int64_t)(h >> 1) || y1 * 32 > (h >> 1))))
        return fallback;

    FaInfiniteVector columns, pending, col[FA_RSCAN_D];
    memcpy(&columns, chart + 0x18, sizeof(columns));
    memcpy(&pending, chart + 0x58, sizeof(pending));
    if (columns.size < 0 || pending.size < 0 || (columns.size && !columns.base) ||
        (pending.size && !pending.base))
        return fallback;
    int lo = FA_RSCAN_M - r, hi = FA_RSCAN_M + r, side = 2 * r + 1;
    uint64_t ax[FA_RSCAN_D], ay[FA_RSCAN_D];
    fa_rscan_fill_axes(cx, cy, lo, hi, ax, ay);
    for (int i = lo; i <= hi; ++i) {
        size_t k;
        col[i] = (FaInfiniteVector){0};
        if (!vector_index(&columns, cx + i - FA_RSCAN_M, &k)) continue;
        memcpy(col + i, columns.base + k * sizeof(*col), sizeof(*col));
        if (col[i].size < 0 || (col[i].size && !col[i].base)) return fallback;
    }

    int by_column = mode >= 4;
    uint64_t best = old ? UINT32_MAX : UINT64_MAX;
    unsigned best_rank = 0;
    FaRadarScanResult result = {center, 0};
    for (int k = 0; k < side * side; ++k) {
        unsigned step = rscan_path_u16[k];
        int i = by_column ? lo + k / side : (int)(step & 255);
        int j = by_column ? lo + k % side : (int)(step >> 8);
        unsigned rank = by_column ? rscan_rank[i][j] : (unsigned)k;
        if (result.kind && rank >= best_rank) continue;
        int32_t x = cx + i - FA_RSCAN_M, y = cy + j - FA_RSCAN_M;
        uint64_t z = ax[i] | ay[j];
        size_t idx;
        if (vector_index(&pending, (int32_t)(z >> 6), &idx)) {
            uint64_t word;
            memcpy(&word, pending.base + idx * 8, 8);
            if ((word >> (z & 63)) & 1) continue;
        }
        const uint8_t *chunk = NULL;
        if (vector_index(col + i, y, &idx)) {
            if ((mode == 3 || mode == 5) && idx + 8 < (size_t)col[i].size)
                __builtin_prefetch(col[i].base + (idx + 8) * 8);
            memcpy(&chunk, col[i].base + idx * 8, 8);
        }
        if (!chunk) {
            result = (FaRadarScanResult){fa_rscan_pack_pos(x, y), 1};
            if (!by_column) return result;
            best_rank = rank;
        } else if (!result.kind) {
            uint64_t tick = 0;
            memcpy(&tick, chunk, old ? 4 : 8);
            if (tick < best || (tick == best && rank < best_rank)) {
                best = tick;
                best_rank = rank;
                result.pos = fa_rscan_pack_pos(x, y);
            }
        }
    }
    return result;
}

static uintptr_t vector_resume, vector_selected, vector_hole;
static void vector_scan(FaLoopFrame *f) {
    int old = vector_radar.separate;
    const uint8_t *chart = (const uint8_t *)(old ? f->r12 : f->rdi);
    const uint8_t *radar = (const uint8_t *)(old ? f->rbx : f->r13);
    const uint8_t *surf = fa_rscan_read_ptr_at(radar, 0x78);
    const uint8_t *settings = fa_rscan_read_ptr_at(surf, old ? 0x48 : 0xd8);
    int radius = (int32_t)(old ? f->rcx : f->r10);
    uint8_t *bp = (uint8_t *)f->rbp;
    uint64_t center;
    if (old)
        memcpy(&center, bp - 0x130, 8);
    else
        center = f->rbx;
    FaRadarScanResult res = vector_select(chart, settings, center, radius, old, cfg_radar_scan);
    if (cfg_radar_scan == 2) {
        __atomic_fetch_add(&rscan_stats.total, 1, __ATOMIC_RELAXED);
        tls_rscan_shadow.active = res.kind != 2;
        if (tls_rscan_shadow.active) {
            tls_rscan_shadow.ord_res = res;
            tls_rscan_shadow.col_res = vector_select(chart, settings, center, radius, old, 4);
            __atomic_fetch_add(&rscan_stats.eligible, 1, __ATOMIC_RELAXED);
        }
        return;
    }
    f->r11 = vector_resume;
    if (res.kind == 2) return;
    if (old) {
        memcpy(bp - (res.kind ? 0x130 : 0x138), &res.pos, 8);
    } else {
        memcpy(bp - 0x60, &f->rdi, 8);
        memcpy(bp - (res.kind ? 0x80 : 0x40), &res.pos, 8);
        if (res.kind) {
            f->r12 = (uint32_t)res.pos;
            f->r15 = res.pos >> 32;
            f->rdx = res.pos;
        }
    }
    f->r11 = res.kind ? vector_hole : vector_selected;
}

static void vector_verify(FaLoopFrame *f, int hole) {
    if (!tls_rscan_shadow.active) return;
    tls_rscan_shadow.active = 0;
    __atomic_fetch_add(&rscan_stats.vector_checked, 1, __ATOMIC_RELAXED);
    if (hole) __atomic_fetch_add(&rscan_stats.holes, 1, __ATOMIC_RELAXED);
    int slot = vector_radar.separate ? (hole ? 0x130 : 0x138) : (hole ? 0x80 : 0x40);
    uint64_t pos;
    memcpy(&pos, (uint8_t *)f->rbp - slot, 8);
    FaRadarScanResult ord = tls_rscan_shadow.ord_res, col = tls_rscan_shadow.col_res;
    if (ord.pos != pos || ord.kind != (unsigned)hole)
        __atomic_fetch_add(&rscan_stats.ord_mismatch, 1, __ATOMIC_RELAXED);
    if (col.pos != pos || col.kind != (unsigned)hole)
        __atomic_fetch_add(&rscan_stats.col_mismatch, 1, __ATOMIC_RELAXED);
}
static void vector_verify_selected(FaLoopFrame *f) {
    vector_verify(f, 0);
}
static void vector_verify_hole(FaLoopFrame *f) {
    vector_verify(f, 1);
}

static int vector_constant(uintptr_t addr, const int32_t *expected, size_t n) {
    return fa_image_contains(fa_main_image(), addr, n * 4, PF_R) && !memcmp((void *)addr, expected, n * 4);
}

static int vector_scan_match(const FaVectorRadar *r, size_t sites[3]) {
    const int32_t dirs[] = {1, 0, 0, 1, -1, 0, 0, -1};
    size_t off = r->anchor - (r->separate ? 0x163 : 0x1f5);
    const uint8_t *p = r->text.code + off;
    size_t len = r->text.len - off;
    FaLoopText request = fa_loop_symbol(
        r->separate ? "_ZN5Chart19requestToChartChunkERK13ChunkPositionNS_8PriorityE.constprop.0"
                    : "_ZN5Chart19requestToChartChunkERK13ChunkPositionNS_8PriorityE");
    if (!request.code) return 0;
    // Match the complete ring walk, pending-bit indexing, timestamp width,
    // map checks, frame slots and both request paths, not just the key lookup.
    if (r->separate) {
        if (len < 0x7ac ||
            !vector_match(p, 0x163, 0x388, 0x1a6c348a564a0478ULL, (uint16_t[]){0x181, 0x1b8, 0x2f1, 0x364},
                          4) ||
            !vector_match(p, 0x3f0, 0x657, 0x9a23c8af229dfff9ULL, (uint16_t[]){0x494, 0x4e8}, 2) ||
            !vector_match(p, 0x6c8, 0x761, 0xdbaa1df51afe8953ULL, (uint16_t[]){0x6e0, 0x730}, 2) ||
            !vector_match(p, 0x66a, 0x67c, 0x25c633c4db413c86ULL, (uint16_t[]){0x67c}, 1) ||
            !vector_match(p, 0x772, 0x788, 0x8928db634ffda1fdULL, (uint16_t[]){0x788}, 1) ||
            vector_rel(p + 0x67c) != (uintptr_t)request.code ||
            vector_rel(p + 0x788) != (uintptr_t)request.code ||
            !vector_constant(vector_rel(p + 0x181), (int32_t[]){0, 3}, 2) ||
            !vector_constant(vector_rel(p + 0x1b8), (int32_t[]){0, INT32_MIN}, 2) ||
            !vector_constant(vector_rel(p + 0x6e0), (int32_t[]){-1, -1}, 2) ||
            vector_rel(p + 0x6e0) != vector_rel(p + 0x730) ||
            !vector_constant((uint32_t)fa_rscan_read_i32(p + 0x360), dirs, 8) ||
            fa_rscan_read_i32(p + 0x360) != fa_rscan_read_i32(p + 0x4e4))
            return 0;
        sites[0] = off + 0x1a8;
        sites[1] = off + 0x772;
        sites[2] = off + 0x66a;
    } else {
        if (len < 0x569 ||
            !vector_match(p, 0x1f5, 0x4c4, 0xf518e0db0be4b4c4ULL,
                          (uint16_t[]){0x210, 0x2b4, 0x36b, 0x3f9, 0x40b}, 5) ||
            !vector_match(p, 0x4e3, 0x4fb, 0x906979ea821e2953ULL, (uint16_t[]){0x4f0}, 1) ||
            !vector_match(p, 0x547, 0x569, 0x7b1379807ee23155ULL, (uint16_t[]){0x569}, 1) ||
            vector_rel(p + 0x4f0) != (uintptr_t)request.code ||
            vector_rel(p + 0x569) != (uintptr_t)request.code ||
            !vector_constant(vector_rel(p + 0x2b4), dirs, 8) ||
            vector_rel(p + 0x2b4) != vector_rel(p + 0x3f9) || vector_rel(p + 0x2b4) != vector_rel(p + 0x40b))
            return 0;
        sites[0] = off + 0x22d;
        sites[1] = off + 0x547;
        sites[2] = off + 0x4e3;
    }
    return 1;
}

static int vector_install_scan(const FaVectorRadar *r) {
    size_t sites[3];
    if (!vector_scan_match(r, sites)) return 0;
    const size_t widths[] = {8, r->separate ? 7 : 11, r->separate ? 7 : 8};
    for (int i = 0; i < 3; ++i)
        if (!fa_loop_boundaries(r->text, sites[i], sites[i] + widths[i], widths[i])) return 0;
    fa_rscan_init_tables();
    uintptr_t base = (uintptr_t)r->text.code;
    uint8_t *page = fa_rscan_alloc_near(base);
    if (!page) return 0;
    FaRsEmit e = {page, 4096, 0, 0};
    FaLoopFn fns[] = {vector_scan, vector_verify_selected, vector_verify_hole};
    FaCodePatch patches[3];
    int n = cfg_radar_scan == 2 ? 3 : 1;
    vector_selected = base + sites[1];
    vector_hole = base + sites[2];
    for (int i = 0; i < n; ++i) {
        uintptr_t pc = base + sites[i];
        rs_align16(&e);
        if (!fa_rscan_patch_site(patches + i, pc, widths[i], rs_pc(&e))) goto fail;
        FaCodePatch call = fa_loop_header((const uint8_t *)pc, fns[i]);
        rs_bytes(&e, call.bytes, call.len);
        if (n == 1) {
            // R11 is dead at this point on both verified layouts.
            rs_bytes(&e, "\x41\xff\xe3", 3);
            vector_resume = rs_pc(&e);
        }
        // Every displaced instruction is a register move or non-RIP load/store.
        rs_bytes(&e, (const void *)pc, widths[i]);
        rs_jmp_abs(&e, pc + widths[i]);
    }
    if (!e.oom && !mprotect(page, 4096, PROT_READ | PROT_EXEC) && fa_apply_patches(patches, n)) return 1;
fail:
    munmap(page, 4096);
    return 0;
}

static void install_vector_radar(void) {
    if ((!cfg_radar_opt && !cfg_radar_scan) || fa_radar.valid || fa_radar_scan.valid || !sym_table ||
        !sym_strtab || !fa_has_bmi2() || !vector_discover(&vector_radar))
        return;
    radar_vector_layout = 1;
    fa_radar.func_len = vector_radar.text.len;
    fa_radar.table_addr = vector_radar.table;
    if (cfg_radar_scan) {
        radar_scan_active = vector_install_scan(&vector_radar);
        fa_radar_scan.upd_len = vector_radar.text.len;
    }
    if (cfg_radar_opt) radar_opt_active = vector_install_key(&vector_radar);
}
