// FA_CRAFT_STEP, Linux 2.1.28. Specialize the *first* tryToProduceAndEject
// call inside craftWithCurrentRecipe. The second call, at the end of each
// completed craft, always runs through the original inventory / event loop.
static int cfg_craft_step, craft_step_active;
static struct {
    unsigned long visits, due, skipped, fast, crossing, poll, checks, mism;
    unsigned bad;
} cstep_stats;
#define CSTEP_INC(k) __atomic_fetch_add(&cstep_stats.k, 1UL, __ATOMIC_RELAXED)

typedef uint16_t (*CraftTryFn)(void *, const void *);
typedef void (*CraftPollFn)(void *, double, uint32_t);
static CraftTryFn cstep_try;
static CraftPollFn cstep_poll;

// SysV returns status in RAX, step in XMM0. Native statuses occupy AX only.
// 0x101 = Success and continue. The private bit selects the post-setup join.
enum { CSTEP_CONTINUE = 0x101, CSTEP_ADVANCE = 0x10001 };
typedef struct { uint64_t status; double step; } CraftStepResult;
typedef struct { double left, speed, step, rate; uint64_t poll; } CraftStepPrediction;
_Static_assert(sizeof(CraftStepPrediction) == 40, "unused InventoryBuffer slot");
#define CSTEP_NO_POLL UINT64_C(0x7ff8000000000000)

static inline void cstep_mismatch(unsigned mask) {
    CSTEP_INC(mism);
    __atomic_fetch_or(&cstep_stats.bad, mask, __ATOMIC_RELAXED);
}

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#else
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif

static inline __attribute__((always_inline)) CraftStepResult cstep_run(
        uint8_t *m, const uint8_t *rec, uint8_t *frame, int shadow, int stats) {
    if (stats) CSTEP_INC(visits);
    const double progress = cmid_ld_f64(m + 0x248);
    const double required = cmid_ld_f64(rec + 0x278);
    // The caller already tested progress != 0. Native tests the bonus
    // FIRST, with an absolute epsilon. Equality on either side is due.
    if (!(cmid_ld_f64(m + 0x1f8) + 1e-6 < required && progress < required)) {
        if (stats) CSTEP_INC(due);
        return (CraftStepResult){ cstep_try(m, rec), 0 };
    }
    if (stats) CSTEP_INC(skipped);
    if (shadow) {
        uint16_t rc = cstep_try(m, rec);
        if (rc != CSTEP_CONTINUE) {
            cstep_mismatch(1);
            return (CraftStepResult){ rc, 0 };
        }
    }

    // From here the initial output probe was a no-op. On any miss resume
    // the original energy dispatch without touching the machine.
    const CraftStepResult resume = { CSTEP_CONTINUE, 0 };
    uintptr_t vt = cmid_ld_ptr(m);
    if (vt != fa_craft.vptr_asm && vt != fa_craft.vptr_fur) return resume;
    uint8_t *es = (uint8_t *)cmid_ld_ptr(m + 0x1f0);
    if (es[0x10] != 1 || es[0x11] == 2) return resume; // equipment has its own emissions
    const uint8_t *proto = (const uint8_t *)cmid_ld_ptr(m + 0x48);
    unsigned q = m[0x91];
    // Same quality vectors and index as the electric arm and getCraftingSpeed.
    double base = cmid_ld_f64(proto + 0x710);
    if (proto[0x70b] == 1)
        base *= cmid_ld_f64((const uint8_t *)cmid_ld_ptr(proto + 0x1450) + q * 8U);
    double base_speed = cmid_ld_f64(proto + 0x718) *
        cmid_ld_f64((const uint8_t *)cmid_ld_ptr(proto + 0x1410) + q * 8U);
    __m128i effects = _mm_loadl_epi64((const __m128i *)(m + 0x218));
    __m128d factors = _mm_add_pd(_mm_div_pd(_mm_cvtepi32_pd(effects), _mm_set1_pd(10000.0)),
                                 _mm_set1_pd(1.0));
    __m128d both = _mm_mul_pd(factors, _mm_set_pd(base_speed, base));
    double cost = _mm_cvtsd_f64(both);
    double speed = _mm_cvtsd_f64(_mm_unpackhi_pd(both, both));
    double left = cmid_ld_f64(es + 0x20) - cost;
    if (!(left >= 0.0 && cost > 0.0 && speed > 0.0) ||
        !cmid_f64_finite(left) || !cmid_f64_finite(cost) || !cmid_f64_finite(speed))
        return resume;
    // At full power the native extraction ratio is exactly 1. MAXSD takes
    // the second operand on ties, including a negative zero remainder.
    left = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(left)));

    uint8_t *chunk = (uint8_t *)cmid_ld_ptr(m + 0xc8);
    const uint8_t *surface = (const uint8_t *)cmid_ld_ptr(chunk + 0x1440);
    double emiss = cmid_ld_f32(es + 0x14);
    int emit = cmid_ld_u16(surface + 0x884) != 0 && emiss != 0.0;
    double amount = 0;
    if (emit) {
        double mul = ((double)cmid_ld_i32(m + 0x224) / 10000.0 + 1.0) * cmid_ld_f64(rec + 0x280);
        amount = (emiss * cost) * mul;
        if (!cmid_f64_finite(amount)) return resume;
        if (stats) CSTEP_INC(poll);
    }
    if (!shadow) {
        // Commit once. No path after this store may restart extraction.
        cmid_st_f64(es + 0x20, left);
        if (emit) cstep_poll(chunk, amount, cmid_ld_u16(proto + 0x1c8));
        ((fa_cmid_anim_fn)fa_craft.anim_addr)(m, speed);
    }

    // Signed saturating add, lower bound 0, then the signed recipe cap.
    // The final cap is int32_t, so the wide sum covers saturation too.
    int64_t points = (int64_t)cmid_ld_i32(m + 0x220) + cmid_ld_i32(m + 0x294);
    int32_t cap = cmid_ld_i32(rec + 0x288);
    if (points < 0) points = 0;
    if (points > cap) points = cap;
    __m128d pair = _mm_div_pd(_mm_set_pd(speed, (double)(int32_t)points),
                              _mm_set_pd(60.0, 10000.0));
    double rate = _mm_cvtsd_f64(pair);
    double step = _mm_cvtsd_f64(_mm_unpackhi_pd(pair, pair));
    if (stats) {
        CSTEP_INC(fast);
        if (required - progress <= step) CSTEP_INC(crossing);
    }
    if (shadow) {
        // Nonzero progress leaves InventoryBuffer dead until the first
        // completion. The native loop consumes this record before that point.
        CraftStepPrediction p = { left, speed, step, rate,
                                  emit ? cmid_f64_bits(amount) : CSTEP_NO_POLL };
        memcpy(frame - 0x78, &p, sizeof(p));
        uint64_t absent = CSTEP_NO_POLL;
        memcpy(frame - 0x88, &absent, 8);
        frame[-0x30] = 1;
        return resume;
    }
    cmid_st_f64(frame - 0x80, rate);
    return (CraftStepResult){ CSTEP_ADVANCE, step };
}

static CraftStepResult cstep_live(uint8_t *m, const uint8_t *rec, uint8_t *frame) {
    return cstep_run(m, rec, frame, 0, 0);
}
static CraftStepResult cstep_count(uint8_t *m, const uint8_t *rec, uint8_t *frame) {
    return cstep_run(m, rec, frame, 0, 1);
}
static CraftStepResult cstep_shadow(uint8_t *m, const uint8_t *rec, uint8_t *frame) {
    return cstep_run(m, rec, frame, 1, 1);
}

#ifdef __clang__
#pragma STDC FP_CONTRACT DEFAULT
#else
#pragma GCC pop_options
#endif

static void cstep_check(const uint8_t *m, uint8_t *frame) {
    CraftStepPrediction p;
    memcpy(&p, frame - 0x78, sizeof(p));
    frame[-0x30] = 0;
    const uint8_t *es = (const uint8_t *)cmid_ld_ptr(m + 0x1f0);
    unsigned bad = 0;
    if (cmid_f64_bits(p.left)  != cmid_ld_u64(es + 0x20))    bad |= 2;
    if (p.poll                 != cmid_ld_u64(frame - 0x88)) bad |= 4;
    if (cmid_f64_bits(p.speed) != cmid_ld_u64(frame - 0x40)) bad |= 8;
    if (cmid_f64_bits(p.step)  != cmid_ld_u64(frame - 0x50)) bad |= 16;
    if (cmid_f64_bits(p.rate)  != cmid_ld_u64(frame - 0x80)) bad |= 32;
    CSTEP_INC(checks);
    if (bad) cstep_mismatch(bad);
}
#undef CSTEP_INC

static void fa_craft_step_report(void) {
    char buf[320];
#define CSTEP_GET(f) __atomic_load_n(&cstep_stats.f, __ATOMIC_RELAXED)
    int n = snprintf(buf, sizeof(buf),
        "[FA CRAFT_STEP] mode=%d on=%d visits=%lu due=%lu skipped=%lu fast=%lu "
        "crossing=%lu poll=%lu checks=%lu mism=%lu bad=0x%x\n",
        cfg_craft_step, craft_step_active, CSTEP_GET(visits), CSTEP_GET(due),
        CSTEP_GET(skipped), CSTEP_GET(fast), CSTEP_GET(crossing), CSTEP_GET(poll),
        CSTEP_GET(checks), CSTEP_GET(mism), CSTEP_GET(bad));
#undef CSTEP_GET
    fa_write_stderr_sn(buf, sizeof(buf), n);
}

// No continuation is shared with another build unless the whole method,
// its callees and the native arithmetic constants have been identified.
static int cstep_verify(void) {
    FaBuild2128 b = fa_build_id_2128(exe_build_id, exe_build_id_valid);
    const FaCraftInfo *c = &fa_craft;
    if (!b || !c->valid || c->craft_len != 0xc77 || c->anim_len != 0x15f ||
        c->speed_len != 0x41 || c->electric_entry != c->craft_addr + 0x575 ||
        c->rejoin_after_prod != c->craft_addr + 0x9ef || c->prod_slot != -0x80 ||
        c->speed_slot != -0x40) return 0;
    uintptr_t probe = fa_symbol_at_size(
        "_ZN15CraftingMachine20tryToProduceAndEjectERK15RecipePrototype", 0x1d0);
    uintptr_t poll = fa_symbol_at_size("_ZN5Chunk7polluteEd2IDI15EntityPrototypetE", 0x2c4);
    const uint8_t *p = (const uint8_t *)c->craft_addr;
    const uint8_t *t = (const uint8_t *)probe;
    if (!probe || !poll || !fa_call_matches(p + 0x49, probe) ||
        !fa_call_matches(p + 0x78e, poll) || !fa_call_matches(p + 0xa54, probe) ||
        !fa_code_matches_2128(b, p, c->craft_len,
            0x530a2ce35c8ede04, 0x935659e3641c80a3, 0xf025fcf1530e343c) ||
        !fa_code_matches_2128(b, t, 0x1d0,
            0x754d7ea72e8610ce, 0x87a7be1039ab786b, 0x63cfdd5bf0ab293f) ||
        !fa_code_matches_2128(b, (const uint8_t *)poll, 0x2c4,
            0xa414d93a6764b740, 0x5938e574dac638cb, 0xaa11ed4e97feac1d) ||
        !fa_code_matches_2128(b, (const uint8_t *)c->speed_addr, c->speed_len,
            0x5e191cf7c4fe8008, 0xebf2c4f15eb7a3db, 0x91c4f2803e01316e) ||
        !fa_code_matches_2128(b, (const uint8_t *)c->anim_addr, c->anim_len,
            0x9a77019f561f59c3, 0x3c3cfc90b30175cc, 0xceab4a2bed362f3d) ||
        fa_craft_read_f64(fa_ins_rel32_target(t, probe, 0x51, 0x55)) != 1e-6)
        return 0;
    cstep_try = (CraftTryFn)probe;
    cstep_poll = (CraftPollFn)poll;
    return 1;
}

// Emit the cold path first so all local branches have a known destination.
static void cstep_branch(FaRsEmit *e, uint8_t op, uintptr_t target) {
    int64_t delta = (int64_t)target - (int64_t)(rs_pc(e) + 2);
    if (delta < INT8_MIN || delta > INT8_MAX) { e->oom = 1; return; }
    rs_u8(e, op);
    rs_u8(e, (uint8_t)delta);
}

static int fa_craft_step_install(void) {
#ifdef __FAST_MATH__
    return 0;
#endif
    if (cfg_craft_opt || cfg_craft_mid || !cstep_verify()) return 0;
    uintptr_t fn = fa_craft.craft_addr;
    uint8_t *page = fa_rscan_alloc_near(fn);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch sites[4];
    size_t n = 0;
    int shadow = cfg_craft_step == 2;

    // Keep an actual CALL at the native call site. The relay passes the
    // caller's frame in RDX and tail-jumps, so exceptions from any native
    // routine unwind directly through Factorio's original return address.
    sites[n++] = (FaRsPatch){ fn + 0x49, rs_pc(&e), 5 };
    rs_bytes(&e, "\x48\x89\xea", 3); // mov rdx,rbp
    rs_jmp_abs(&e, (uintptr_t)(shadow ? cstep_shadow : cfg_stats >= 2 ? cstep_count : cstep_live));

    if (!shadow) {
        uintptr_t resume = rs_pc(&e);
        rs_bytes(&e, (const void *)(fn + 0x4e), 7); // mov r15d,eax / cmp r15b,1
        rs_jmp_abs(&e, fn + 0x55);
        rs_align16(&e);
        sites[n++] = (FaRsPatch){ fn + 0x4e, rs_pc(&e), 7 };
        rs_u8(&e, 0x3d); rs_u32(&e, CSTEP_ADVANCE); // cmp eax,advance
        cstep_branch(&e, 0x75, resume);
        rs_bytes(&e, "\x41\xb7\x01\x66\x0f\x28\xd0", 7); // r15b=Success, xmm2=step
        // Native code initializes xmm3, reloads progress and computes
        // required - progress. Preserve its exact comparison and all loops.
        rs_jmp_abs(&e, fa_craft.rejoin_after_prod);
    } else {
        // Frame is 0x90 bytes below RBP. The flag at -0x30 is separate
        // from the native byte at -0x29 and the saved XMM at -0x40.
        sites[n++] = (FaRsPatch){ fn + 0x2f, rs_pc(&e), 8 };
        rs_bytes(&e, "\xc6\x45\xd0\x00", 4); // no prediction, even when starting a recipe
        rs_bytes(&e, (const void *)(fn + 0x2f), 8);
        rs_jmp_abs(&e, fn + 0x37);

        sites[n++] = (FaRsPatch){ fn + 0x783, rs_pc(&e), 5 };
        rs_bytes(&e, "\xf2\x0f\x11\x85\x78\xff\xff\xff", 8); // actual poll argument at -0x88
        rs_bytes(&e, (const void *)(fn + 0x783), 5);
        rs_jmp_abs(&e, fn + 0x788);

        uintptr_t replay = rs_pc(&e);
        rs_bytes(&e, (const void *)(fn + 0x9f7), 8);
        rs_jmp_abs(&e, fn + 0x9ff);
        sites[n++] = (FaRsPatch){ fn + 0x9f7, rs_pc(&e), 8 };
        rs_bytes(&e, "\x80\x7d\xd0\x00", 4);
        cstep_branch(&e, 0x74, replay);
        // Only XMM2 (step) and XMM3 (zero) are live across the check.
        // -0x50 becomes the remaining-energy spill later, at +0xa44.
        rs_bytes(&e, "\xf2\x0f\x11\x55\xb0", 5);
        rs_bytes(&e, "\x48\x89\xdf\x48\x89\xee", 6); // rdi=rbx, rsi=rbp
        rs_call_fn(&e, (uintptr_t)cstep_check);
        rs_bytes(&e, "\xf2\x0f\x10\x55\xb0\x66\x0f\x57\xdb", 9);
        rs_jmp_abs(&e, replay);
    }
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) ||
        !fa_patch_branches(sites, n, 1)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
