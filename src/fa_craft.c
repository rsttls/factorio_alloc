// ============================================================================
// CraftingMachine Electric Full-Power Fast Path & 1-Entry Setup Cache
// (FA_CRAFT_OPT)
//
// Modes:
//   0 = off
//   1 = live full (uncached SSE2 cvtdq2pd/divpd/addpd/mulpd, Exit 1)
//   2 = diagnostic telemetry + bitwise shadow verifier (read-only, native path)
//   3 = live full fused (Mode 1 + fused prod/step divpd on Exit 2 when prog != 0)
//   4 = checked full (1-entry 64B cache in Page 1 RW, 0 divisions on hit)
//
// Patches only the 4-byte int32_t jump-table entry jt[1] in .rodata before
// remap_exe_huge_segments() runs. Page 0 is sealed RX; Page 1 is RW (never X)
// to avoid x86-64 self-modifying-code (SMC) snooping flushes.
// ============================================================================

#if defined(__x86_64__)
#include <emmintrin.h>

typedef struct {
    uint64_t proto;         // +0
    uint64_t eff_cons_spd;  // +8  (packed int32 cons, int32 spd)
    uint32_t qual;          // +16 (zero-extended uint8)
    int32_t  eff_prod;      // +20
    int32_t  cached_prod;   // +24
    int32_t  recipe_cap;    // +28
    double   energy;        // +32
    double   speed;         // +40
    double   step;          // +48 (speed / 60.0)
    double   prod;          // +56 (clamped_prod / 10000.0)
} FaCraftCache;

_Static_assert(sizeof(FaCraftCache) == 64, "FaCraftCache must be 64 bytes");

typedef struct {
    uint64_t total;
    uint64_t v_asm;
    uint64_t v_fur;
    uint64_t v_silo;
    uint64_t v_other;
    uint64_t other_tid;
    uint64_t poll_zero;
    uint64_t poll_nz_em0;
    uint64_t poll_active;
    uint64_t e_bad;
    uint64_t s_bad;
    uint64_t full_pow;
    uint64_t part_pow;
    uint64_t zero_pow;
    uint64_t mid_craft;
    uint64_t start_craft;
    uint64_t mid_nonfin;
    uint64_t qual_live;
    uint64_t qual_live_em0;
    uint64_t qual_full;
    uint64_t hit1_pair;
    uint64_t hit1_full;
    uint64_t hit4_full;
    uint64_t rec_chg_on_hit;
    uint64_t shadow_mismatch;
} FaCraftStats;

static uint8_t      *craft_stub_base; // 2 contiguous pages: Page 0 = RX, Page 1 = RW
static FaCraftCache *craft_cache_rw;  // Page 1
static FaCraftStats  craft_stats;
static uint64_t      craft_diag_tid;
static FaCraftCache  craft_diag_ring[4];
static uint32_t      craft_diag_ring_pos;
static uint16_t      craft_diag_last_rec;

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   pos;
    int      oom;
} FaEmit;

static inline void em_u8(FaEmit *e, uint8_t b) {
    if (e->pos + 1U > e->cap) { e->oom = 1; return; }
    e->buf[e->pos++] = b;
}

static inline void em_u32(FaEmit *e, uint32_t v) {
    if (e->pos + 4U > e->cap) { e->oom = 1; return; }
    memcpy(e->buf + e->pos, &v, 4);
    e->pos += 4U;
}

static inline void em_u64(FaEmit *e, uint64_t v) {
    if (e->pos + 8U > e->cap) { e->oom = 1; return; }
    memcpy(e->buf + e->pos, &v, 8);
    e->pos += 8U;
}

static inline void em_bytes(FaEmit *e, const void *src, size_t n) {
    if (e->pos + n > e->cap) { e->oom = 1; return; }
    memcpy(e->buf + e->pos, src, n);
    e->pos += n;
}

static inline size_t em_here(const FaEmit *e) { return e->pos; }
static inline uintptr_t em_pc(const FaEmit *e) { return (uintptr_t)(e->buf + e->pos); }

static inline void em_align(FaEmit *e, size_t a) {
    while (e->pos & (a - 1U)) em_u8(e, 0x90);
}

static inline size_t em_jcc_rel32(FaEmit *e, uint8_t cc) {
    em_u8(e, 0x0f); em_u8(e, cc);
    size_t fix = e->pos;
    em_u32(e, 0);
    return fix;
}

static inline size_t em_jmp_rel32(FaEmit *e) {
    em_u8(e, 0xe9);
    size_t fix = e->pos;
    em_u32(e, 0);
    return fix;
}

static inline void em_patch_rel32(FaEmit *e, size_t fix, size_t target_pos) {
    if (e->oom) return;
    int64_t rel = (int64_t)target_pos - (int64_t)(fix + 4U);
    if (rel < INT32_MIN || rel > INT32_MAX) { e->oom = 1; return; }
    int32_t r = (int32_t)rel;
    memcpy(e->buf + fix, &r, 4);
}

static inline void em_abs_jmp_or_call_rel32(FaEmit *e, uint8_t op, uintptr_t target) {
    int64_t rel = (int64_t)target - (int64_t)(em_pc(e) + 5U);
    if (rel < INT32_MIN || rel > INT32_MAX) { e->oom = 1; return; }
    em_u8(e, op);
    em_u32(e, (uint32_t)(int32_t)rel);
}

static inline void em_rip_op(FaEmit *e, uint8_t p0, uint8_t p1, uint8_t p2, uint8_t modrm, uintptr_t target) {
    int64_t rel = (int64_t)target - (int64_t)(em_pc(e) + 8U);
    if (rel < INT32_MIN || rel > INT32_MAX) { e->oom = 1; return; }
    em_u8(e, p0); em_u8(e, p1); em_u8(e, p2); em_u8(e, modrm);
    em_u32(e, (uint32_t)(int32_t)rel);
}

static inline void em_rip_mov_r64(FaEmit *e, uint8_t rex, uint8_t modrm, uintptr_t target) {
    int64_t rel = (int64_t)target - (int64_t)(em_pc(e) + 7U);
    if (rel < INT32_MIN || rel > INT32_MAX) { e->oom = 1; return; }
    em_u8(e, rex); em_u8(e, 0x8b); em_u8(e, modrm);
    em_u32(e, (uint32_t)(int32_t)rel);
}

static inline void em_rip_cmp_mem(FaEmit *e, uint8_t rex, uint8_t modrm, uintptr_t target) {
    int64_t rel = (int64_t)target - (int64_t)(em_pc(e) + 7U);
    if (rel < INT32_MIN || rel > INT32_MAX) { e->oom = 1; return; }
    em_u8(e, rex); em_u8(e, 0x3b); em_u8(e, modrm);
    em_u32(e, (uint32_t)(int32_t)rel);
}

static inline void em_rip_movsd_st(FaEmit *e, uint8_t modrm, uintptr_t target) {
    int64_t rel = (int64_t)target - (int64_t)(em_pc(e) + 8U);
    if (rel < INT32_MIN || rel > INT32_MAX) { e->oom = 1; return; }
    em_u8(e, 0xf2); em_u8(e, 0x0f); em_u8(e, 0x11); em_u8(e, modrm);
    em_u32(e, (uint32_t)(int32_t)rel);
}

static inline void em_rip_movsd_ld(FaEmit *e, uint8_t modrm, uintptr_t target) {
    int64_t rel = (int64_t)target - (int64_t)(em_pc(e) + 8U);
    if (rel < INT32_MIN || rel > INT32_MAX) { e->oom = 1; return; }
    em_u8(e, 0xf2); em_u8(e, 0x0f); em_u8(e, 0x10); em_u8(e, modrm);
    em_u32(e, (uint32_t)(int32_t)rel);
}

static inline void em_movsd_rbp_st(FaEmit *e, uint8_t reg_idx, int32_t disp) {
    em_u8(e, 0xf2); em_u8(e, 0x0f); em_u8(e, 0x11);
    if (disp >= -128 && disp <= 127) {
        em_u8(e, (uint8_t)(0x45U | (reg_idx << 3)));
        em_u8(e, (uint8_t)(int8_t)disp);
    } else {
        em_u8(e, (uint8_t)(0x85U | (reg_idx << 3)));
        em_u32(e, (uint32_t)disp);
    }
}

static inline int fa_craft_in_rel32(uintptr_t a, uintptr_t b) {
    int64_t d = (int64_t)a - (int64_t)b;
    return d >= -0x70000000LL && d <= 0x70000000LL;
}

static uint8_t *fa_craft_alloc_near_pages(uintptr_t jt_addr, uintptr_t craft_addr) {
    static const int64_t step = 0x200000LL; // 2 MiB
    uintptr_t hints[4];
    int nh = 0;
    if (exe_x_end[0] && fa_craft_in_rel32(exe_x_end[0], jt_addr)) {
        hints[nh++] = (exe_x_end[0] + 0x1000000ULL) & ~0xfffULL;
    }
    hints[nh++] = (jt_addr & ~0xfffULL) + 0x04000000ULL;
    if (jt_addr > 0x04000000ULL) {
        hints[nh++] = (jt_addr & ~0xfffULL) - 0x04000000ULL;
    }
    hints[nh++] = (craft_addr & ~0xfffULL) + 0x08000000ULL;

    for (int h = 0; h < nh; h++) {
        for (int k = 0; k < 128; k++) {
            int64_t off = (k & 1) ? -((int64_t)((k >> 1) + 1) * step) : ((int64_t)(k >> 1) * step);
            int64_t addr = (int64_t)hints[h] + off;
            if (addr <= 0x10000LL) continue;
            if (!fa_craft_in_rel32((uintptr_t)addr, jt_addr) ||
                !fa_craft_in_rel32((uintptr_t)addr, craft_addr)) {
                continue;
            }
            void *p = mmap((void *)(uintptr_t)addr, 8192U, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (p != MAP_FAILED) {
                uintptr_t got = (uintptr_t)p;
                if (fa_craft_in_rel32(got, jt_addr) && fa_craft_in_rel32(got, craft_addr)) {
                    return (uint8_t *)p;
                }
                munmap(p, 8192U);
            }
        }
    }
    return NULL;
}

static inline uint64_t fa_craft_f64_bits(double v) {
    uint64_t b = 0;
    memcpy(&b, &v, sizeof(b));
    return b;
}

static inline uint32_t fa_craft_f32_bits(float v) {
    uint32_t b = 0;
    memcpy(&b, &v, sizeof(b));
    return b;
}

// Mode 2 diagnostic & bitwise shadow verifier (read-only, never mutates game state).
static void fa_craft_diag_probe(void *cm_ptr, void *recipe_ptr, void *es_ptr) {
    const FaCraftInfo *ci = &fa_craft;
    uint8_t *cm  = (uint8_t *)cm_ptr;
    uint8_t *rec = (uint8_t *)recipe_ptr;
    uint8_t *es  = (uint8_t *)es_ptr;
    uint64_t tid = (uint64_t)(uintptr_t)pthread_self();

    if (craft_stats.total == 0) {
        craft_diag_tid = tid;
    } else if (tid != craft_diag_tid) {
        craft_stats.other_tid++;
    }
    craft_stats.total++;

    uintptr_t vptr = 0;
    memcpy(&vptr, cm, 8);
    int v_ok = 0;
    if (vptr == ci->vptr_asm)       { craft_stats.v_asm++; v_ok = 1; }
    else if (vptr == ci->vptr_fur)  { craft_stats.v_fur++; v_ok = 1; }
    else if (ci->vptr_silo && vptr == ci->vptr_silo) { craft_stats.v_silo++; v_ok = 1; }
    else                            { craft_stats.v_other++; }

    uint8_t *chunk = NULL;
    uint8_t *surf  = NULL;
    uint16_t poll  = 1;
    memcpy(&chunk, cm + ci->chunk_off, 8);
    if (chunk) memcpy(&surf, chunk + ci->chunk_surf_off, 8);
    if (surf)  memcpy(&poll, surf + ci->surf_poll_off, 2);

    int poll_ok = 0;
    int poll_em0 = 0;
    if (poll == 0) {
        craft_stats.poll_zero++;
        poll_ok = 1;
    } else if (ci->has_zero_emiss) {
        uint8_t owner = es[ci->es_owner_off];
        float emiss = 1.0f;
        memcpy(&emiss, es + ci->es_emiss_off, 4);
        if (owner != 2U && (fa_craft_f32_bits(emiss) & 0x7fffffffU) == 0U) {
            craft_stats.poll_nz_em0++;
            poll_ok = 1;
            poll_em0 = 1;
        } else {
            craft_stats.poll_active++;
        }
    } else {
        craft_stats.poll_active++;
    }

    uint8_t *proto = NULL;
    memcpy(&proto, cm + ci->proto_off, 8);
    uint8_t qual = cm[ci->qual_off];
    int32_t eff_cons = 0, eff_spd = 0, eff_prod = 0, cached_prod = 0, rcap = 0;
    memcpy(&eff_cons, cm + ci->eff_cons_off, 4);
    memcpy(&eff_spd, cm + ci->eff_spd_off, 4);
    memcpy(&eff_prod, cm + ci->eff_prod_off, 4);
    memcpy(&cached_prod, cm + ci->cached_prod_off, 4);
    memcpy(&rcap, rec + ci->recipe_prod_cap_off, 4);

    // Scalar native Energy
    double pe = 0.0;
    memcpy(&pe, proto + ci->proto_energy_off, 8);
    if (proto[ci->proto_eq_flag_off] == 1U) {
        const double *eqa = NULL;
        memcpy(&eqa, proto + ci->proto_eq_arr_off, 8);
        pe *= eqa[qual];
    }
    double e_nat = ((double)eff_cons / 10000.0 + 1.0) * pe;

    // Scalar native Speed
    double ps = 0.0;
    memcpy(&ps, proto + ci->proto_speed_off, 8);
    const double *sqa = NULL;
    memcpy(&sqa, proto + ci->proto_sq_arr_off, 8);
    ps *= sqa[qual];
    double s_nat = ((double)eff_spd / 10000.0 + 1.0) * ps;

    // SSE2 paired {E, S}
    __m128d v_base = _mm_set_pd(ps, pe);
    __m128i v_eff  = _mm_set_epi32(0, 0, eff_spd, eff_cons);
    __m128d v_es   = _mm_cvtepi32_pd(v_eff);
    v_es = _mm_div_pd(v_es, _mm_set1_pd(10000.0));
    v_es = _mm_add_pd(v_es, _mm_set1_pd(1.0));
    v_es = _mm_mul_pd(v_es, v_base);
    double e_vec = _mm_cvtsd_f64(v_es);
    double s_vec = _mm_cvtsd_f64(_mm_unpackhi_pd(v_es, v_es));

    if (fa_craft_f64_bits(e_vec) != fa_craft_f64_bits(e_nat) ||
        fa_craft_f64_bits(s_vec) != fa_craft_f64_bits(s_nat)) {
        craft_stats.shadow_mismatch++;
    }

    double buf = 0.0;
    memcpy(&buf, es + ci->es_energy_off, 8);
    double diff = buf - e_nat;
    double new_buf_fast = (diff > 0.0) ? diff : 0.0;
    double new_buf_nat  = (diff < 0.0) ? 0.0 : diff;
    if (diff >= 0.0 && fa_craft_f64_bits(new_buf_fast) != fa_craft_f64_bits(new_buf_nat)) {
        craft_stats.shadow_mismatch++;
    }

    int e_ok = (e_nat > 0.0);
    int s_ok = (s_nat > 0.0);
    if (!e_ok) craft_stats.e_bad++;
    if (!s_ok) craft_stats.s_bad++;

    int full_ok = 0;
    if (e_ok && s_ok) {
        if (diff >= 0.0)      { craft_stats.full_pow++; full_ok = 1; }
        else if (buf > 0.0)   { craft_stats.part_pow++; }
        else                  { craft_stats.zero_pow++; }
    }

    double prog = 0.0, reng = 0.0;
    memcpy(&prog, cm + ci->prog_off, 8);
    memcpy(&reng, rec + ci->recipe_energy_off, 8);
    int mid = (prog != 0.0);
    if (mid) craft_stats.mid_craft++;
    else     craft_stats.start_craft++;

    if (mid) {
        // Check fused prod/step divpd against scalar native
        int64_t sum = (int64_t)eff_prod + (int64_t)cached_prod;
        if (sum < 0) sum = 0;
        if (sum > (int64_t)rcap) sum = (int64_t)rcap;
        double prod_nat = (double)(int32_t)sum / 10000.0;
        double step_nat = s_nat / 60.0;
        __m128d v_ps = _mm_div_pd(_mm_set_pd(s_nat, (double)(int32_t)sum), _mm_set_pd(60.0, 10000.0));
        double prod_vec = _mm_cvtsd_f64(v_ps);
        double step_vec = _mm_cvtsd_f64(_mm_unpackhi_pd(v_ps, v_ps));
        if (fa_craft_f64_bits(prod_vec) != fa_craft_f64_bits(prod_nat) ||
            fa_craft_f64_bits(step_vec) != fa_craft_f64_bits(step_nat)) {
            craft_stats.shadow_mismatch++;
        }
        if (reng - prog > step_nat) craft_stats.mid_nonfin++;
    }

    if (v_ok && poll_ok && full_ok) {
        craft_stats.qual_live++;
        if (poll_em0) craft_stats.qual_live_em0++;
        if (mid) craft_stats.qual_full++;

        uint64_t packed = 0;
        memcpy(&packed, cm + ci->eff_cons_off, 8);
        uint16_t rec_id = 0;
        if (ci->recipe_id_off) memcpy(&rec_id, cm + ci->recipe_id_off, 2);

        FaCraftCache *c0 = &craft_diag_ring[(craft_diag_ring_pos + 3U) & 3U];
        int pair_hit = (c0->proto == (uint64_t)(uintptr_t)proto &&
                        c0->eff_cons_spd == packed &&
                        c0->qual == (uint32_t)qual);
        int full_hit = pair_hit &&
                       (c0->eff_prod == eff_prod &&
                        c0->cached_prod == cached_prod &&
                        c0->recipe_cap == rcap);
        if (pair_hit) {
            craft_stats.hit1_pair++;
            if (rec_id != craft_diag_last_rec) craft_stats.rec_chg_on_hit++;
        }
        if (full_hit) craft_stats.hit1_full++;
        for (int k = 0; k < 4; k++) {
            FaCraftCache *ck = &craft_diag_ring[k];
            if (ck->proto == (uint64_t)(uintptr_t)proto &&
                ck->eff_cons_spd == packed &&
                ck->qual == (uint32_t)qual &&
                ck->eff_prod == eff_prod &&
                ck->cached_prod == cached_prod &&
                ck->recipe_cap == rcap) {
                craft_stats.hit4_full++;
                break;
            }
        }
        FaCraftCache *dst = &craft_diag_ring[craft_diag_ring_pos & 3U];
        dst->proto = (uint64_t)(uintptr_t)proto;
        dst->eff_cons_spd = packed;
        dst->qual = (uint32_t)qual;
        dst->eff_prod = eff_prod;
        dst->cached_prod = cached_prod;
        dst->recipe_cap = rcap;
        craft_diag_ring_pos++;
        craft_diag_last_rec = rec_id;
    }
}

static uintptr_t fa_craft_emit_mode2_diag(FaEmit *e, const FaCraftInfo *ci) {
    // Emit RO probe pointer before stub entry
    em_align(e, 16);
    uintptr_t probe_slot = em_pc(e);
    em_u64(e, (uint64_t)(uintptr_t)&fa_craft_diag_probe);

    uintptr_t entry = em_pc(e);
    // Preserve all caller-saved GPRs (9 regs = 72B) + xmm0..xmm7 (128B) + 8B pad = 208B (16B aligned)
    em_bytes(e, "\x50\x51\x52\x56\x57\x41\x50\x41\x51\x41\x52\x41\x53", 13); // 11 regs = 88B
    em_bytes(e, "\x48\x81\xec\x88\x00\x00\x00", 7); // sub rsp, 0x88 (88 + 136 = 224B, 16B aligned)
    for (int i = 0; i < 8; i++) {
        // movdqu [rsp + i*16], xmm{i}: f3 0f 7f (44|i<<3) 24 (i*16)
        em_u8(e, 0xf3); em_u8(e, 0x0f); em_u8(e, 0x7f);
        em_u8(e, (uint8_t)(0x44U | (i << 3)));
        em_u8(e, 0x24);
        em_u8(e, (uint8_t)(i * 16));
    }
    // rdi = rbx (cm), rsi = r14 (recipe), rdx = rax (es)
    em_bytes(e, "\x48\x89\xdf\x4c\x89\xf6\x48\x89\xc2", 9);
    // call [rip + probe_slot]
    int64_t prel = (int64_t)probe_slot - (int64_t)(em_pc(e) + 6U);
    if (prel < INT32_MIN || prel > INT32_MAX) { e->oom = 1; return 0; }
    em_u8(e, 0xff); em_u8(e, 0x15); em_u32(e, (uint32_t)(int32_t)prel);

    for (int i = 0; i < 8; i++) {
        // movdqu xmm{i}, [rsp + i*16]: f3 0f 6f (44|i<<3) 24 (i*16)
        em_u8(e, 0xf3); em_u8(e, 0x0f); em_u8(e, 0x6f);
        em_u8(e, (uint8_t)(0x44U | (i << 3)));
        em_u8(e, 0x24);
        em_u8(e, (uint8_t)(i * 16));
    }
    em_bytes(e, "\x48\x81\xc4\x88\x00\x00\x00", 7); // add rsp, 0x88
    em_bytes(e, "\x41\x5b\x41\x5a\x41\x59\x41\x58\x5f\x5e\x5a\x59\x58", 13); // pop r11..rax
    em_abs_jmp_or_call_rel32(e, 0xe9, ci->electric_entry);
    return entry;
}

// Emits vtable check + pollution check (preserving rax = es).
// Returns jump fixups to cold fallback (electric_entry) via *fb_list / *fb_n.
static void em_add_fb(size_t *fb, int *nfb, size_t fix) {
    if (*nfb < 16) fb[(*nfb)++] = fix;
}

static uintptr_t fa_craft_emit_fast(FaEmit *e, const FaCraftInfo *ci, int mode) {
    // mode: 1=live_full, 3=live_full_fused, 4=checked_full
    em_align(e, 16);
    uintptr_t c_10k = em_pc(e);
    em_u64(e, fa_craft_f64_bits(10000.0));
    em_u64(e, fa_craft_f64_bits(10000.0));
    uintptr_t c_1 = em_pc(e);
    em_u64(e, fa_craft_f64_bits(1.0));
    em_u64(e, fa_craft_f64_bits(1.0));
    uintptr_t c_div2 = em_pc(e);
    em_u64(e, fa_craft_f64_bits(10000.0));
    em_u64(e, fa_craft_f64_bits(60.0));
    uintptr_t c_v_asm = em_pc(e);
    em_u64(e, ci->vptr_asm);
    uintptr_t c_v_fur = em_pc(e);
    em_u64(e, ci->vptr_fur);
    uintptr_t c_v_silo = em_pc(e);
    em_u64(e, ci->vptr_silo);

    uintptr_t entry = em_pc(e);
    size_t fb[16];
    int nfb = 0;

    // 1. Vtable guard: rdi = [rbx]
    em_bytes(e, "\x48\x8b\x3b", 3); // mov rdi, [rbx]
    em_rip_cmp_mem(e, 0x48, 0x3d, c_v_asm); // cmp rdi, [c_v_asm]
    size_t j_vok1 = em_jcc_rel32(e, 0x84);
    em_rip_cmp_mem(e, 0x48, 0x3d, c_v_fur); // cmp rdi, [c_v_fur]
    size_t j_vok2 = em_jcc_rel32(e, 0x84);
    size_t j_vok3 = 0;
    if (ci->vptr_silo) {
        em_rip_cmp_mem(e, 0x48, 0x3d, c_v_silo);
        j_vok3 = em_jcc_rel32(e, 0x84);
    }
    em_add_fb(fb, &nfb, em_jmp_rel32(e));

    size_t lbl_vok = em_here(e);
    em_patch_rel32(e, j_vok1, lbl_vok);
    em_patch_rel32(e, j_vok2, lbl_vok);
    if (j_vok3) em_patch_rel32(e, j_vok3, lbl_vok);

    // 2. Pollution guard: [chunk + chunk_surf_off] -> word [surf + surf_poll_off] == 0
    em_bytes(e, "\x48\x8b\xbb", 3); em_u32(e, ci->chunk_off);       // mov rdi, [rbx+chunk_off]
    em_bytes(e, "\x48\x8b\xbf", 3); em_u32(e, ci->chunk_surf_off);  // mov rdi, [rdi+chunk_surf_off]
    em_bytes(e, "\x66\x83\xbf", 3); em_u32(e, ci->surf_poll_off); em_u8(e, 0); // cmp word [rdi+surf_poll_off], 0
    size_t j_poll_cold = em_jcc_rel32(e, 0x85);
    size_t lbl_poll_ok = em_here(e);

    // Load proto, eff_cons_spd, qual (rax = es preserved!)
    em_bytes(e, "\x48\x8b\x4b", 3); em_u8(e, (uint8_t)ci->proto_off);          // mov rcx, [rbx+proto_off]
    em_bytes(e, "\x0f\xb6\xb3", 3); em_u32(e, ci->qual_off);                   // movzx esi, byte [rbx+qual_off]

    size_t j_cache_miss = 0;
    size_t j_cache_hit_done = 0;
    uintptr_t cache_base = (uintptr_t)craft_cache_rw;

    if (mode == 4) {
        // Key check against FaCraftCache at Page 1 RW
        em_bytes(e, "\x48\x8b\x93", 3); em_u32(e, ci->eff_cons_off);           // mov rdx, [rbx+eff_cons_off]
        em_bytes(e, "\x44\x8b\x83", 3); em_u32(e, ci->eff_prod_off);           // mov r8d, [rbx+eff_prod_off]
        em_bytes(e, "\x44\x8b\x8b", 3); em_u32(e, ci->cached_prod_off);        // mov r9d, [rbx+cached_prod_off]
        em_bytes(e, "\x45\x8b\x96", 3); em_u32(e, ci->recipe_prod_cap_off);    // mov r10d, [r14+recipe_prod_cap_off]

        em_rip_cmp_mem(e, 0x48, 0x0d, cache_base + 0);   // cmp rcx, [cache+0]
        size_t m1 = em_jcc_rel32(e, 0x85);
        em_rip_cmp_mem(e, 0x48, 0x15, cache_base + 8);   // cmp rdx, [cache+8]
        size_t m2 = em_jcc_rel32(e, 0x85);
        em_rip_cmp_mem(e, 0x40, 0x35, cache_base + 16);  // cmp esi, [cache+16] (wait: rex not needed)
        size_t m3 = em_jcc_rel32(e, 0x85);
        em_rip_cmp_mem(e, 0x44, 0x05, cache_base + 20);  // cmp r8d, [cache+20]
        size_t m4 = em_jcc_rel32(e, 0x85);
        em_rip_cmp_mem(e, 0x44, 0x0d, cache_base + 24);  // cmp r9d, [cache+24]
        size_t m5 = em_jcc_rel32(e, 0x85);
        em_rip_cmp_mem(e, 0x44, 0x15, cache_base + 28);  // cmp r10d, [cache+28]
        size_t m6 = em_jcc_rel32(e, 0x85);

        // Cache hit: load xmm2 = E, xmm3 = S, xmm4 = step, xmm5 = prod
        em_rip_movsd_ld(e, 0x15, cache_base + 32); // movsd xmm2, [cache+32] (E)
        em_rip_movsd_ld(e, 0x1d, cache_base + 40); // movsd xmm3, [cache+40] (S)
        em_rip_movsd_ld(e, 0x25, cache_base + 48); // movsd xmm4, [cache+48] (step)
        em_rip_movsd_ld(e, 0x2d, cache_base + 56); // movsd xmm5, [cache+56] (prod)
        j_cache_hit_done = em_jmp_rel32(e);

        j_cache_miss = em_here(e);
        em_patch_rel32(e, m1, j_cache_miss);
        em_patch_rel32(e, m2, j_cache_miss);
        em_patch_rel32(e, m3, j_cache_miss);
        em_patch_rel32(e, m4, j_cache_miss);
        em_patch_rel32(e, m5, j_cache_miss);
        em_patch_rel32(e, m6, j_cache_miss);
    }

    // Compute {E, S} in xmm2 using SSE2 cvtdq2pd + divpd + addpd + mulpd
    // movsd xmm1, [rcx + proto_energy_off]
    em_bytes(e, "\xf2\x0f\x10\x89", 4); em_u32(e, ci->proto_energy_off);
    // cmp byte [rcx + proto_eq_flag_off], 1; jne +12
    em_bytes(e, "\x80\xb9", 2); em_u32(e, ci->proto_eq_flag_off); em_u8(e, 1);
    em_bytes(e, "\x75\x0c", 2);
    // mov rdi, [rcx + proto_eq_arr_off] (7B); mulsd xmm1, [rdi + rsi*8] (5B)
    em_bytes(e, "\x48\x8b\xb9", 3); em_u32(e, ci->proto_eq_arr_off);
    em_bytes(e, "\xf2\x0f\x59\x0c\xf7", 5);
    // movsd xmm0, [rcx + proto_speed_off]
    em_bytes(e, "\xf2\x0f\x10\x81", 4); em_u32(e, ci->proto_speed_off);
    // mov rdi, [rcx + proto_sq_arr_off]; mulsd xmm0, [rdi + rsi*8]
    em_bytes(e, "\x48\x8b\xb9", 3); em_u32(e, ci->proto_sq_arr_off);
    em_bytes(e, "\xf2\x0f\x59\x04\xf7", 5);
    // unpcklpd xmm1, xmm0  (xmm1 = {base_E, base_S})
    em_bytes(e, "\x66\x0f\x14\xc8", 4);
    // cvtdq2pd xmm2, [rbx + eff_cons_off]
    em_bytes(e, "\xf3\x0f\xe6\x93", 4); em_u32(e, ci->eff_cons_off);
    // divpd xmm2, [c_10k]
    em_rip_op(e, 0x66, 0x0f, 0x5e, 0x15, c_10k);
    // addpd xmm2, [c_1]
    em_rip_op(e, 0x66, 0x0f, 0x58, 0x15, c_1);
    // mulpd xmm2, xmm1  (xmm2 = {E, S})
    em_bytes(e, "\x66\x0f\x59\xd1", 4);
    // movapd xmm3, xmm2; shufpd xmm3, xmm3, 1  (xmm3 = S)
    em_bytes(e, "\x66\x0f\x28\xda\x66\x0f\xc6\xdb\x01", 9);

    // Positive/finite guard: E > 0.0 and S > 0.0 (rejects <= 0 and NaN)
    em_bytes(e, "\x66\x0f\x57\xc0", 4); // xorpd xmm0, xmm0
    em_bytes(e, "\x66\x0f\x2e\xd0", 4); // ucomisd xmm2, xmm0
    em_add_fb(fb, &nfb, em_jcc_rel32(e, 0x86)); // jbe fallback
    em_bytes(e, "\x66\x0f\x2e\xd8", 4); // ucomisd xmm3, xmm0
    em_add_fb(fb, &nfb, em_jcc_rel32(e, 0x86)); // jbe fallback

    // Energy buffer check: diff = buf - E; ucomisd diff, 0.0; jb fallback
    em_bytes(e, "\xf2\x0f\x10\x48", 4); em_u8(e, (uint8_t)ci->es_energy_off); // movsd xmm1, [rax+es_energy_off]
    em_bytes(e, "\xf2\x0f\x5c\xca", 4); // subsd xmm1, xmm2
    em_bytes(e, "\x66\x0f\x2e\xc8", 4); // ucomisd xmm1, xmm0
    em_add_fb(fb, &nfb, em_jcc_rel32(e, 0x82)); // jb fallback

    if (mode == 3 || mode == 4) {
        if (mode == 3) {
            em_bytes(e, "\x44\x8b\x83", 3); em_u32(e, ci->eff_prod_off);        // mov r8d, [rbx+eff_prod_off]
            em_bytes(e, "\x44\x8b\x8b", 3); em_u32(e, ci->cached_prod_off);     // mov r9d, [rbx+cached_prod_off]
            em_bytes(e, "\x45\x8b\x96", 3); em_u32(e, ci->recipe_prod_cap_off); // mov r10d, [r14+recipe_prod_cap_off]
        }
        // Compute clamped productivity in r11d using 64-bit arithmetic (no overflow)
        // movsxd rdi, r8d; movsxd r11, r9d; add r11, rdi; xor edi, edi; test r11, r11; cmovl r11, rdi
        em_bytes(e, "\x49\x63\xf8\x4d\x63\xd9\x49\x01\xfb\x31\xff\x4d\x85\xdb\x4c\x0f\x4c\xdf", 18);
        // movsxd rdi, r10d; cmp r11, rdi; cmovg r11, rdi
        em_bytes(e, "\x49\x63\xfa\x49\x39\xfb\x4c\x0f\x4f\xdf", 10);
        // cvtsi2sd xmm5, r11d; unpcklpd xmm5, xmm3; divpd xmm5, [c_div2]
        // xmm5 = {prod, step}
        em_bytes(e, "\xf2\x41\x0f\x2a\xeb\x66\x0f\x14\xeb", 9);
        em_rip_op(e, 0x66, 0x0f, 0x5e, 0x2d, c_div2);
        // xmm4 = step = high lane of xmm5
        em_bytes(e, "\x66\x0f\x28\xe5\x66\x0f\xc6\xe4\x01", 9);

        if (mode == 4) {
            // Store validated entry to Page 1 RW cache (64B)
            // mov [cache+0], rcx; [cache+8], rdx; [cache+16], esi; [cache+20], r8d; [cache+24], r9d; [cache+28], r10d
            int64_t r;
            r = (int64_t)(cache_base + 0)  - (int64_t)(em_pc(e) + 7U); em_bytes(e, "\x48\x89\x0d", 3); em_u32(e, (uint32_t)(int32_t)r);
            r = (int64_t)(cache_base + 8)  - (int64_t)(em_pc(e) + 7U); em_bytes(e, "\x48\x89\x15", 3); em_u32(e, (uint32_t)(int32_t)r);
            r = (int64_t)(cache_base + 16) - (int64_t)(em_pc(e) + 6U); em_bytes(e, "\x89\x35", 2);     em_u32(e, (uint32_t)(int32_t)r);
            r = (int64_t)(cache_base + 20) - (int64_t)(em_pc(e) + 7U); em_bytes(e, "\x44\x89\x05", 3); em_u32(e, (uint32_t)(int32_t)r);
            r = (int64_t)(cache_base + 24) - (int64_t)(em_pc(e) + 7U); em_bytes(e, "\x44\x89\x0d", 3); em_u32(e, (uint32_t)(int32_t)r);
            r = (int64_t)(cache_base + 28) - (int64_t)(em_pc(e) + 7U); em_bytes(e, "\x44\x89\x15", 3); em_u32(e, (uint32_t)(int32_t)r);
            em_rip_movsd_st(e, 0x15, cache_base + 32); // E
            em_rip_movsd_st(e, 0x1d, cache_base + 40); // S
            em_rip_movsd_st(e, 0x25, cache_base + 48); // step
            em_rip_movsd_st(e, 0x2d, cache_base + 56); // prod
            size_t j_after_miss = em_jmp_rel32(e);

            // Hit path checks buffer >= E (xmm2 = E, xmm3 = S, xmm4 = step, xmm5 = prod)
            em_patch_rel32(e, j_cache_hit_done, em_here(e));
            em_bytes(e, "\x66\x0f\x57\xc0", 4); // xorpd xmm0, xmm0
            em_bytes(e, "\xf2\x0f\x10\x48", 4); em_u8(e, (uint8_t)ci->es_energy_off); // movsd xmm1, [rax+es_energy_off]
            em_bytes(e, "\xf2\x0f\x5c\xca", 4); // subsd xmm1, xmm2
            em_bytes(e, "\x66\x0f\x2e\xc8", 4); // ucomisd xmm1, xmm0
            em_add_fb(fb, &nfb, em_jcc_rel32(e, 0x82)); // jb fallback

            em_patch_rel32(e, j_after_miss, em_here(e));
        }

        // COMMIT energy: maxsd xmm0, xmm1; movsd [rax+es_energy_off], xmm0
        em_bytes(e, "\xf2\x0f\x5f\xc1", 4);
        em_bytes(e, "\xf2\x0f\x11\x40", 4); em_u8(e, (uint8_t)ci->es_energy_off);

        // Save speed, step, prod to stack slots before calling updateAnimationState
        em_movsd_rbp_st(e, 3, ci->speed_slot); // [rbp+speed_slot] = S
        em_movsd_rbp_st(e, 5, ci->prod_slot);  // [rbp+prod_slot]  = prod
        // Save step (xmm4) in [rbp-0x50] (scratch slot inside craftWithCurrentRecipe frame)
        em_movsd_rbp_st(e, 4, -0x50);

        // updateAnimationState(rbx, S)
        em_bytes(e, "\x66\x0f\x28\xc3", 4); // movapd xmm0, xmm3
        em_bytes(e, "\x48\x89\xdf", 3);     // mov rdi, rbx
        em_abs_jmp_or_call_rel32(e, 0xe8, ci->anim_addr);

        // Check craftingProgress != 0.0 (including -0.0 and NaN)
        em_bytes(e, "\xf2\x0f\x10\x83", 4); em_u32(e, ci->prog_off); // movsd xmm0, [rbx+prog_off]
        em_bytes(e, "\x66\x0f\x57\xc9", 4);                          // xorpd xmm1, xmm1
        em_bytes(e, "\x66\x0f\x2e\xc1", 4);                          // ucomisd xmm0, xmm1
        size_t j_mid1 = em_jcc_rel32(e, 0x85);                       // jne mid
        size_t j_mid2 = em_jcc_rel32(e, 0x8a);                       // jp mid
        // Exit 1: craftingProgress == 0.0
        em_abs_jmp_or_call_rel32(e, 0xe9, ci->rejoin_after_anim);

        // Exit 2: craftingProgress != 0.0
        size_t lbl_mid = em_here(e);
        em_patch_rel32(e, j_mid1, lbl_mid);
        em_patch_rel32(e, j_mid2, lbl_mid);
        em_bytes(e, "\x41\xb7\x01", 3);                             // mov r15b, 1
        em_bytes(e, "\xf2\x0f\x10\x55\xb0", 5);                     // movsd xmm2, [rbp-0x50] (step)
        em_abs_jmp_or_call_rel32(e, 0xe9, ci->rejoin_after_prod);
    } else {
        // Mode 1: live_full -> Exit 1 (rejoin_after_anim)
        em_bytes(e, "\xf2\x0f\x5f\xc1", 4); // maxsd xmm0, xmm1
        em_bytes(e, "\xf2\x0f\x11\x40", 4); em_u8(e, (uint8_t)ci->es_energy_off);
        em_movsd_rbp_st(e, 3, ci->speed_slot); // [rbp+speed_slot] = S
        em_bytes(e, "\x66\x0f\x28\xc3", 4);    // movapd xmm0, xmm3
        em_bytes(e, "\x48\x89\xdf", 3);        // mov rdi, rbx
        em_abs_jmp_or_call_rel32(e, 0xe8, ci->anim_addr);
        em_abs_jmp_or_call_rel32(e, 0xe9, ci->rejoin_after_anim);
    }

    // Cold pollution check (out of line)
    em_patch_rel32(e, j_poll_cold, em_here(e));
    if (ci->has_zero_emiss) {
        // cmp byte [rax+es_owner_off], 2; je fallback
        em_bytes(e, "\x80\x78", 2); em_u8(e, (uint8_t)ci->es_owner_off); em_u8(e, 2);
        em_add_fb(fb, &nfb, em_jcc_rel32(e, 0x84));
        // mov edi, [rax+es_emiss_off]; test edi, 0x7fffffff; je lbl_poll_ok
        em_bytes(e, "\x8b\x78", 2); em_u8(e, (uint8_t)ci->es_emiss_off);
        em_bytes(e, "\xf7\xc7\xff\xff\xff\x7f", 6);
        size_t j_back = em_jcc_rel32(e, 0x84);
        em_patch_rel32(e, j_back, lbl_poll_ok);
    }
    // Cold fallback target
    size_t lbl_fb = em_here(e);
    for (int i = 0; i < nfb; i++) {
        em_patch_rel32(e, fb[i], lbl_fb);
    }
    em_abs_jmp_or_call_rel32(e, 0xe9, ci->electric_entry);
    return entry;
}

static int fa_craft_patch_jt(uintptr_t jt_addr, uintptr_t stub_entry) {
    int64_t rel = (int64_t)stub_entry - (int64_t)jt_addr;
    if (rel < INT32_MIN || rel > INT32_MAX) return 0;
    uintptr_t slot = jt_addr + 4U;
    uintptr_t pg   = slot & ~4095ULL;
    size_t    plen = ((slot + 4U) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    fa_hook_expect(slot, 4U, FA_HOOK_PATCH);
    if (!fa_hook_unprotect(slot, (void *)pg, plen, PROT_READ | PROT_WRITE)) return 0;
    int32_t new_jt1 = (int32_t)rel;
    memcpy((void *)slot, &new_jt1, 4);
    (void)mprotect((void *)pg, plen, PROT_READ);
    return 1;
}

static int fa_craft_install_mode_impl(FaCraftInfo *ci, int mode) {
    if (!ci || !ci->valid || mode <= 0 || mode > 4) return 0;
    uint8_t *pages = fa_craft_alloc_near_pages(ci->jt_addr, ci->craft_addr);
    if (!pages) return 0;
    craft_stub_base = pages;
    craft_cache_rw  = (FaCraftCache *)(pages + 4096U);
    memset(craft_cache_rw, 0, sizeof(FaCraftCache));
    memset(&craft_stats, 0, sizeof(craft_stats));
    memset(craft_diag_ring, 0, sizeof(craft_diag_ring));
    craft_diag_ring_pos = 0;
    craft_diag_last_rec = 0;

    FaEmit e;
    e.buf = pages;
    e.cap = 4096U;
    e.pos = 0;
    e.oom = 0;

    uintptr_t entry = (mode == 2) ? fa_craft_emit_mode2_diag(&e, ci)
                                  : fa_craft_emit_fast(&e, ci, mode);
    if (e.oom || !entry) {
        munmap(pages, 8192U);
        craft_stub_base = NULL;
        craft_cache_rw  = NULL;
        return 0;
    }
    if (mprotect(pages, 4096U, PROT_READ | PROT_EXEC) != 0) {
        munmap(pages, 8192U);
        craft_stub_base = NULL;
        craft_cache_rw  = NULL;
        return 0;
    }
    __builtin___clear_cache((char *)pages, (char *)(pages + e.pos));
    if (!fa_craft_patch_jt(ci->jt_addr, entry)) {
        munmap(pages, 8192U);
        craft_stub_base = NULL;
        craft_cache_rw  = NULL;
        return 0;
    }
    return 1;
}

static void install_craft_detour(void) {
    if (!cfg_target_proc || cfg_craft_opt <= 0 || !fa_craft.valid) return;
    if (fa_craft_install_mode_impl(&fa_craft, cfg_craft_opt)) {
        craft_opt_active = 1;
    }
}

static void fa_craft_atfork_child(void) {
    if (craft_cache_rw) {
        memset(craft_cache_rw, 0, sizeof(FaCraftCache));
    }
}

static void fa_craft_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    const FaCraftStats *s = &craft_stats;
    double q = s->qual_live ? (double)s->qual_live : 1.0;
    snprintf(buf, cap,
             "[FA CRAFT] total=%lu v=%lu/%lu/%lu/%lu other_tid=%lu "
             "poll0=%lu poll_em0=%lu poll_act=%lu bad=%lu/%lu "
             "pow=%lu/%lu/%lu mid=%lu start=%lu nonfin=%lu "
             "qual_live=%lu qual_em0=%lu qual_full=%lu "
             "hit1_pair=%.1f%% hit1_full=%.1f%% hit4_full=%.1f%% rec_chg=%lu "
             "shadow_mismatch=%lu\n",
             (unsigned long)s->total,
             (unsigned long)s->v_asm, (unsigned long)s->v_fur,
             (unsigned long)s->v_silo, (unsigned long)s->v_other,
             (unsigned long)s->other_tid,
             (unsigned long)s->poll_zero, (unsigned long)s->poll_nz_em0,
             (unsigned long)s->poll_active,
             (unsigned long)s->e_bad, (unsigned long)s->s_bad,
             (unsigned long)s->full_pow, (unsigned long)s->part_pow, (unsigned long)s->zero_pow,
             (unsigned long)s->mid_craft, (unsigned long)s->start_craft,
             (unsigned long)s->mid_nonfin,
             (unsigned long)s->qual_live, (unsigned long)s->qual_live_em0,
             (unsigned long)s->qual_full,
             100.0 * (double)s->hit1_pair / q,
             100.0 * (double)s->hit1_full / q,
             100.0 * (double)s->hit4_full / q,
             (unsigned long)s->rec_chg_on_hit,
             (unsigned long)s->shadow_mismatch);
}

#ifdef FA_TESTING
int fa_test_craft_decode(FaCraftInfo *ci) {
    return fa_craft_decode_binary(ci);
}

int fa_test_craft_install_mode(FaCraftInfo *ci, int mode) {
    fa_craft = *ci;
    return fa_craft_install_mode_impl(&fa_craft, mode);
}

void fa_test_craft_reset_cache(void) {
    fa_craft_atfork_child();
}

uint64_t fa_test_craft_get_cache_proto(void) {
    return craft_cache_rw ? craft_cache_rw->proto : 0ULL;
}

void fa_test_craft_get_stats(FaCraftStats *out) {
    if (out) *out = craft_stats;
}
#endif

#else
static void install_craft_detour(void) {}
static void fa_craft_atfork_child(void) {}
static void fa_craft_format_stats(char *buf, size_t cap) { if (buf && cap) buf[0] = '\0'; }
#endif
