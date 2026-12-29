// Inserter::update, Linux headless 2.1.28. Only replace the walk to the
// first candidate (or the position of an already selected item). The game
// still checks the upper bound, ranks items, filters and takes the stack.
// Never retain a deque pointer or a position across calls into the game.

enum { TL_BURN_A, TL_BURN_B, TL_PICK_A, TL_PICK_B, TL_POSITION, TL_SITES };
enum { TL_NATIVE, TL_PACKED, TL_PAST, TL_FORWARD, TL_REVERSE, TL_PATHS };

typedef struct {
    uint32_t index, pos, reads, path;
} FaTlSeek;

static inline uint32_t fa_tl_word(const uint8_t *p) {
    uint32_t u;
    memcpy(&u, p, sizeof(u));
    return u;
}

static inline uint32_t fa_tl_gap(const uint8_t *items, uint32_t cap, uint32_t head, uint32_t i) {
    uint32_t slot = head + i;
    if (slot >= cap) slot -= cap;
    return fa_tl_word(items + (size_t)slot * 32);
}

// TransportLine::checkConsistency defines the first gap as the first
// distance > 64, first squashed as the first < 64. Both are logical
// indices, UINT32_MAX if absent. Boundary m itself can be irregular,
// so the known positions include item m but not item m+1.
static inline __attribute__((always_inline))
FaTlSeek fa_tl_seek(const uint8_t *line, int32_t query, int by_index) {
    uint32_t first = fa_tl_word(line + 0x38), after = fa_tl_word(line + 0x3c);
    uint32_t gap = fa_tl_word(line + 0x44), squash = fa_tl_word(line + 0x48);
    uint32_t length = fa_tl_word(line + 0x4c);
    const uint8_t *items;
    memcpy(&items, line + 0x50, sizeof(items));
    uint32_t cap = fa_tl_word(line + 0x58), head = fa_tl_word(line + 0x5c);
    uint32_t n = fa_tl_word(line + 0x60);
    FaTlSeek native = { UINT32_MAX, first, 0, TL_NATIVE };
    if (!n || !items || n > cap || cap > INT32_MAX || head >= cap ||
        !after || length > INT32_MAX || length < after || first > length - after ||
        (by_index && (uint32_t)query >= n)) return native;

    uint32_t end = n - 1, last = length - after;
    if ((gap != UINT32_MAX && (gap >= end || gap == squash)) ||
        (squash != UINT32_MAX && squash >= end)) return native;
    uint32_t m = gap < squash ? gap : squash;
    if (m == UINT32_MAX) m = end;
    uint64_t bound = first + 64ULL * m;
    if (bound > last || (m == end && bound != last)) return native;
    uint32_t prefix = (uint32_t)bound;
    uint32_t x = (uint32_t)query;
    if (!by_index) {
        if (query <= (int32_t)first) return (FaTlSeek){ 0, first, 0, TL_PACKED };
        if (x > last) return (FaTlSeek){ n, last, 0, TL_PAST };
    }
    if (by_index ? x <= m : x <= prefix) {
        uint32_t i = by_index ? x : (x - first + 63) >> 6;
        return (FaTlSeek){ i, first + i * 64, 0, TL_PACKED };
    }

    // Work from the nearer endpoint of the remaining interval. Physical
    // distance is only a heuristic for the number of items on gappy belts.
    if (by_index ? x - m <= end - x : x - prefix <= last - x) {
        uint32_t i = m, pos = prefix;
        while (by_index ? i < x : pos < x) {
            if (i == end) return native;
            uint32_t step = fa_tl_gap(items, cap, head, i);
            if (step > last - pos) return native;
            pos += step;
            ++i;
        }
        return (FaTlSeek){ i, pos, i - m, TL_FORWARD };
    }
    uint32_t i = end, pos = last, reads = 0;
    // The test is inclusive. Walk through equal positions to the first
    // match, including runs of zero distances at the very end.
    while (by_index ? i > x : i > m + 1) {
        uint32_t step = fa_tl_gap(items, cap, head, i - 1);
        ++reads;
        if (step > pos - prefix) return native;
        if (!by_index && pos - step < x) break;
        pos -= step;
        --i;
    }
    return (FaTlSeek){ i, pos, reads, TL_REVERSE };
}

static struct {
    unsigned long sites[TL_SITES], paths[TL_PATHS], native_reads, reads, checks, mism;
} tl_seek_stats;

// Independent forward walk for shadow mode. Ignore both hints and the
// recorded length. Always resume the original instructions in this mode.
static int fa_tl_seek_matches(const uint8_t *line, int32_t query, int by_index, FaTlSeek r) {
    const uint8_t *items;
    memcpy(&items, line + 0x50, sizeof(items));
    uint32_t cap = fa_tl_word(line + 0x58), slot = fa_tl_word(line + 0x5c);
    uint32_t n = fa_tl_word(line + 0x60), pos = fa_tl_word(line + 0x38), i = 0;
    while (i < n && (by_index ? i < (uint32_t)query : (int32_t)pos < query)) {
        pos += fa_tl_word(items + (size_t)slot * 32);
        if (++slot == cap) slot = 0;
        ++i;
    }
    return r.index == i && r.pos == pos;
}

// SysV returns index in RAX, position in RDX. UINT32_MAX with the original
// first position requests a replay of the unmodified native loop.
typedef struct { uint64_t index, pos; } FaTlSeekRegs;

// Select the specialized live helpers at install time. Neither needs to
// maintain a read count or test the mode inside the item loop.
static FaTlSeekRegs fa_tl_seek_lower(const uint8_t *line, int32_t lo) {
    FaTlSeek r = fa_tl_seek(line, lo, 0);
    return (FaTlSeekRegs){ r.index, r.pos };
}

static FaTlSeekRegs fa_tl_seek_position(const uint8_t *line, int32_t index) {
    FaTlSeek r = fa_tl_seek(line, index, 1);
    return (FaTlSeekRegs){ r.index, r.pos };
}

static FaTlSeekRegs fa_tl_seek_diagnostic(const uint8_t *line, int32_t query, unsigned site) {
    FaTlSeek r = fa_tl_seek(line, query, site == TL_POSITION);
#define TLS_ADD(field, value) __atomic_fetch_add(&tl_seek_stats.field, (value), __ATOMIC_RELAXED)
    TLS_ADD(sites[site], 1);
    TLS_ADD(paths[r.path], 1);
    if (r.path != TL_NATIVE) {
        TLS_ADD(native_reads, r.index);
        TLS_ADD(reads, r.reads);
        if (cfg_tl_seek == 2) {
            TLS_ADD(checks, 1);
            if (!fa_tl_seek_matches(line, query, site == TL_POSITION, r)) TLS_ADD(mism, 1);
            return (FaTlSeekRegs){ UINT32_MAX, fa_tl_word(line + 0x38) };
        }
    }
#undef TLS_ADD
    return (FaTlSeekRegs){ r.index, r.pos };
}

static void fa_tl_seek_report(void) {
    char buf[512];
#define TLS_GET(field) __atomic_load_n(&tl_seek_stats.field, __ATOMIC_RELAXED)
    snprintf(buf, sizeof(buf),
        "[FA TL_SEEK] mode=%d on=%d pickup=%lu/%lu burner=%lu/%lu position=%lu "
        "packed=%lu past=%lu forward=%lu reverse=%lu fallback=%lu "
        "reads=%lu native_reads=%lu checks=%lu mism=%lu\n",
        cfg_tl_seek, tl_seek_active, TLS_GET(sites[TL_PICK_A]), TLS_GET(sites[TL_PICK_B]),
        TLS_GET(sites[TL_BURN_A]), TLS_GET(sites[TL_BURN_B]), TLS_GET(sites[TL_POSITION]),
        TLS_GET(paths[TL_PACKED]), TLS_GET(paths[TL_PAST]), TLS_GET(paths[TL_FORWARD]),
        TLS_GET(paths[TL_REVERSE]), TLS_GET(paths[TL_NATIVE]), TLS_GET(reads),
        TLS_GET(native_reads), TLS_GET(checks), TLS_GET(mism));
#undef TLS_GET
    fa_write_stderr(buf, strlen(buf));
}

// Offsets from Inserter::update, after the game's lane wakeup and empty
// checks. Resume at the *upper* bound test, or getPosition for TL_POSITION.
static const struct { unsigned start, resume, len; } tl_seek_sites[TL_SITES] = {
    [TL_BURN_A]   = { 0x1cd5, 0x1d1c, 7 },
    [TL_BURN_B]   = { 0x1e90, 0x1ed7, 7 },
    [TL_PICK_A]   = { 0x2103, 0x2253, 8 },
    [TL_PICK_B]   = { 0x21f5, 0x22d2, 8 },
    [TL_POSITION] = { 0x2027, 0x252d, 8 },
};

static int fa_tl_seek_validate(const uint8_t *p) {
    // Build ID and function size checked at discovery. Verify the frame,
    // input registers, displaced loads and destinations before any writes.
    if (!p || memcmp(p, "\x55\x48\x89\xe5", 4) ||
        memcmp(p + 13, "\x48\x81\xec\x78\x01\0\0", 7)) return 0;
    for (unsigned i = TL_BURN_A; i <= TL_BURN_B; ++i) {
        const uint8_t *q = p + tl_seek_sites[i].start;
        if (memcmp(q - 16, "\x49\x8b\x40\x18\x8b\x4a\x38\x44\x8b\x7a\x60\x45\x85\xff\x74\x3f", 16) ||
            memcmp(q, "\x48\x8b\x72\x50\x8b\x7a\x5c\x44\x8b\x42\x58", 11) ||
            memcmp(p + tl_seek_sites[i].resume, "\x4d\x89\xe8\x45\x39\xfe\x73\x4b", 8)) return 0;
    }
    for (unsigned i = TL_PICK_A; i <= TL_PICK_B; ++i) {
        const uint8_t *q = p + tl_seek_sites[i].start;
        if (memcmp(q - (i == TL_PICK_A ? 16 : 12), "\x49\x8b\x4f\x18\x8b\x56\x38\x45\x85\xf6", 10) ||
            memcmp(q, "\x4c\x8b\x46\x50\x44\x8b\x4e\x5c\x44\x8b\x56\x58", 12)) return 0;
    }
    return !memcmp(p + 0x211f, "\x44\x8b\xa5\x60\xff\xff\xff\x39\xca", 9) &&
           !memcmp(p + 0x2253, "\x48\xc7\x45\xb0\0\0\0\0\x44\x39\xf7", 11) &&
           !memcmp(p + 0x22d2, "\x44\x39\xf7\x0f\x83\x93\x07\0\0", 9) &&
           !memcmp(p + 0x2014, "\x44\x8b\x8b\xbc\x01\0\0\x8b\x51\x38", 10) &&
           !memcmp(p + 0x201e, "\x45\x85\xc9\x0f\x84\x06\x05\0\0", 9) &&
           !memcmp(p + 0x2027, "\x48\x8b\x41\x50\x44\x8b\x41\x5c\x8b\x79\x58", 11) &&
           !memcmp(p + 0x252a, "\x03\x14\x30\x49\x8b\x45\0\x4c\x89\xef\x4c\x89\xe6", 13);
}

static void fa_tl_seek_jcc(FaRsEmit *e, uint8_t op, uintptr_t target) {
    int64_t rel = (int64_t)target - (int64_t)(rs_pc(e) + 2);
    if (rel < INT8_MIN || rel > INT8_MAX) { e->oom = 1; return; }
    rs_u8(e, op);
    rs_u8(e, (uint8_t)rel);
}

static void fa_tl_seek_emit(FaRsEmit *e, uintptr_t base, unsigned i, FaRsPatch *patch) {
    uintptr_t site = base + tl_seek_sites[i].start;
    uintptr_t replay = rs_pc(e);
    size_t len = tl_seek_sites[i].len;
    rs_bytes(e, (const void *)site, len);
    rs_jmp_abs(e, site + len);
    *patch = (FaRsPatch){ site, rs_pc(e), len };

    // No live vector state after the preceding virtual calls. The stack is
    // aligned for SysV calls. Save two registers including the packed range
    // (upper half is still needed). Keep short and front hits entirely native.
    int burner = i == TL_BURN_A || i == TL_BURN_B;
    if (burner) {
        rs_bytes(e, "\x41\x83\xff\x08", 4);     // cmp r15d,8 (count)
        fa_tl_seek_jcc(e, 0x72, replay);
        rs_bytes(e, "\x39\xc1", 2);             // cmp ecx,eax (first,lo)
        fa_tl_seek_jcc(e, 0x7d, replay);
        rs_bytes(e, "\x52\x50\x48\x89\xd7\x89\xc6", 7); // save rdx,rax; args rdx,eax
    } else if (i == TL_POSITION) {
        rs_bytes(e, "\x41\x83\xf9\x08", 4);     // cmp r9d,8 (selected index)
        fa_tl_seek_jcc(e, 0x72, replay);
        rs_bytes(e, "\x51\x41\x51\x48\x89\xcf\x44\x89\xce", 9); // save rcx,r9; args rcx,r9d
    } else {
        rs_bytes(e, "\x41\x83\xfe\x08", 4);     // cmp r14d,8 (count)
        fa_tl_seek_jcc(e, 0x72, replay);
        rs_bytes(e, "\x39\xca", 2);             // cmp edx,ecx (first,lo)
        fa_tl_seek_jcc(e, 0x7d, replay);
        rs_bytes(e, "\x56\x51\x48\x89\xf7\x89\xce", 7); // save rsi,rcx; args rsi,ecx
    }
    if (cfg_stats >= 2 || cfg_tl_seek == 2) {
        rs_u8(e, 0xba); rs_u32(e, i);           // edx = site number
        rs_call_fn(e, (uintptr_t)fa_tl_seek_diagnostic);
    } else {
        rs_call_fn(e, (uintptr_t)(i == TL_POSITION ? fa_tl_seek_position : fa_tl_seek_lower));
    }
    if (burner) {
        rs_bytes(e, "\x41\x89\xc6\x89\xd1", 5); // r14d = index, ecx = position
        rs_bytes(e, "\x58\x5a\x45\x85\xf6", 5); // restore rax,rdx; test r14d
    } else {
        if (i == TL_POSITION) rs_bytes(e, "\x41\x59\x59", 3); // restore r9,rcx
        else rs_bytes(e, "\x59\x5e\x89\xc7", 4); // restore rcx,rsi; edi = index
        rs_bytes(e, "\x85\xc0", 2);              // test eax; edx already holds position
    }
    fa_tl_seek_jcc(e, 0x78, replay);             // js (native or shadow)
    if (i == TL_PICK_A) {
        // The skipped setup also reloads the second lane and clears a
        // candidate slot. The resume point repeats the clear itself.
        rs_bytes(e, (const void *)(base + 0x211f), 7);
    }
    rs_jmp_abs(e, base + tl_seek_sites[i].resume);
}

static int fa_tl_seek_install(uintptr_t target) {
    if (!fa_tl_seek_validate((const uint8_t *)target)) return 0;
    uint8_t *page = fa_rscan_alloc_near(target);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patches[TL_SITES];
    for (unsigned i = 0; i < TL_SITES; ++i)
        fa_tl_seek_emit(&e, target, i, &patches[i]);
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) ||
        !fa_rscan_patch_all(patches, TL_SITES)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
