// Linux 2.1.28 headless. Only substitute the interior point and derivative
// loops in AngularUniformSegmentedLine::fromNURBS. Sampling stays adaptive.
#include <math.h>
#include <stddef.h>

typedef struct { double x, y; } AcnPoint;
typedef struct {
    int degree;
    uint32_t flags;
    uintptr_t points, points_end, points_cap;
    uintptr_t knots, knots_end;
} AcnInput;
_Static_assert(offsetof(AcnInput, knots) == 0x20, "NURBS vector offsets");

static struct {
    unsigned long curves, rejected, fallback, live, checks, mismatch;
} acn_stats;
#define ACN_INC(field) __atomic_fetch_add(&acn_stats.field, 1UL, __ATOMIC_RELAXED)

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#else
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif

// The two vectors are constant throughout a conversion. Keep only the
// validated count in the conversion's own frame. No state survives return.
static int fa_acn_prepare(const AcnInput *in) {
    if (in->degree != 2 || !in->points || !in->knots ||
        in->points % _Alignof(AcnPoint) || in->knots % _Alignof(float) ||
        in->points_end <= in->points || in->knots_end <= in->knots ||
        _MM_GET_ROUNDING_MODE() != _MM_ROUND_NEAREST) return -1;
    size_t bytes = in->points_end - in->points, n = bytes / sizeof(AcnPoint);
    if (bytes % sizeof(AcnPoint) || n < 3 || n > 64 ||
        in->knots_end - in->knots != (n + 3) * sizeof(float)) return -1;
    const AcnPoint *p = (const AcnPoint *)in->points;
    const float *k = (const float *)in->knots;
    if (k[0] != 0 || k[1] != 0 || k[2] != 0 ||
        k[n] != 1 || k[n+1] != 1 || k[n+2] != 1) return -1;
    for (size_t i = 0; i < n; ++i) {
        if (!(fabs(p[i].x) <= 1e9 && fabs(p[i].y) <= 1e9)) return -1;
        if (i >= 2 && !(k[i+1] - k[i] >= 1e-12f)) return -1;
    }
    return (int)n;
}

// For k[j] <= t < k[j+1] only three quadratic basis functions and two
// linear ones have support. The native recurrence uses a float division
// for its leading term but a rounded reciprocal and double intermediates
// for the other terms. In particular lo and lead need not be equal.
static int fa_acn_sample(const AcnPoint *points, const float *k, int n, float t,
                         AcnPoint *pt, AcnPoint *dv) {
    if (n < 3 || !(t > 0 && t < 1)) return 0;
    int j = 2;
    while (j < n && k[j+1] <= t) ++j;
    if (j == n) return 0;
    const float l = k[j-1], a = k[j], b = k[j+1], r = k[j+2];

    const float inv = (float)(1.0 / ((double)b - a));
    const float hi = (float)(((double)b - t) * inv);
    const float lo = (float)(((double)t - a) * inv);
    const float lead = (t - a) / (b - a);
    const float u = (float)(((double)b - t) * (float)(hi / ((double)b - l)));
    const float mid = (double)hi < 1e-6 ? 0.0f : (hi * (t - l)) / (b - l);
    const float v = (float)((double)mid + ((double)r - t) * (float)(lo / ((double)r - a)));
    const float w = (double)lead < 1e-6 ? 0.0f : (lead * (t - a)) / (r - a);
    const float left = 2.0f / (b - l), right = 2.0f / (r - a);

    const AcnPoint p = points[j-2], q = points[j-1], z = points[j];
    pt->x = 0.0 + p.x * u + q.x * v + z.x * w;
    pt->y = 0.0 + p.y * u + q.y * v + z.y * w;
    dv->x = 0.0 + (q.x - p.x) * left * hi + (z.x - q.x) * right * lead;
    dv->y = 0.0 + (q.y - p.y) * left * hi + (z.y - q.y) * right * lead;
    return 1;
}

#ifdef __clang__
#pragma STDC FP_CONTRACT DEFAULT
#else
#pragma GCC pop_options
#endif

// Called before the native loops in live mode, after both stores in shadow.
// Shadow compares raw bits, including the sign of zero, without writing results.
static int fa_acn_eval(uint8_t *frame, const void *curve, int shadow) {
    AcnInput in;
    int n;
    float t;
    memcpy(&in, curve, sizeof(in));
    memcpy(&n, frame - 0x30, sizeof(n));
    memcpy(&t, frame - 0x2c, sizeof(t));
    if (!n) {
        n = fa_acn_prepare(&in);
        memcpy(frame - 0x30, &n, sizeof(n));
        if (cfg_stats >= 2) {
            ACN_INC(curves);
            if (n < 0) ACN_INC(rejected);
        }
    }
    AcnPoint pt, dv;
    if (!fa_acn_sample((const AcnPoint *)in.points, (const float *)in.knots, n, t, &pt, &dv)) {
        if (cfg_stats >= 2) ACN_INC(fallback);
        return 0;
    }
    if (shadow) {
        ACN_INC(checks);
        if (memcmp(frame - 0x50, &pt, sizeof(pt)) || memcmp(frame - 0x68, &dv, sizeof(dv)))
            ACN_INC(mismatch);
        return 0;
    }
    memcpy(frame - 0x50, &pt, sizeof(pt));
    memcpy(frame - 0x68, &dv, sizeof(dv));
    if (cfg_stats >= 2) ACN_INC(live);
    return 1;
}
#undef ACN_INC

static void fa_acn_report(void) {
    char buf[320];
#define ACN_GET(field) __atomic_load_n(&acn_stats.field, __ATOMIC_RELAXED)
    snprintf(buf, sizeof(buf),
        "[FA AC_NURBS] mode=%d on=%d curves=%lu rejected=%lu fallback=%lu live=%lu checks=%lu mism=%lu\n",
        cfg_ac_nurbs, ac_nurbs_active, ACN_GET(curves), ACN_GET(rejected),
        ACN_GET(fallback), ACN_GET(live), ACN_GET(checks), ACN_GET(mismatch));
#undef ACN_GET
    fa_write_stderr(buf, strlen(buf));
}

// Check every instruction, including frame usage, branches and relative
// calls, against the three symbols from build 88205 before changing any.
static int fa_acn_install(uintptr_t target, int mode) {
#ifdef __FAST_MATH__
    return 0;
#endif
    FaBuild2128 build = fa_build_id_2128(exe_build_id, exe_build_id_valid);
    const uint8_t *p = (const uint8_t *)target;
    if (!p || (mode != 1 && mode != 2) ||
        !fa_code_matches_2128(build, p, 0x64b,
                              UINT64_C(0x4662c4556f735bb0), UINT64_C(0xda1a4e30875e1a1b), UINT64_C(0x14eb82d2e11e63cf)) ||
        !fa_code_matches_2128(build, p + 0x11b0, 0x2d5,
                              UINT64_C(0x77ae81718df1ecd8), UINT64_C(0x0661739fca6ac032), UINT64_C(0x7f01c0cd4dd69f31)) ||
        !fa_code_matches_2128(build, p + 0x1490, 0x22c,
                              UINT64_C(0xd80318d4cb3fc326), UINT64_C(0xe751cb2b8f30778c), UINT64_C(0x80213566f5711202))) return 0;

    uint8_t *page = fa_rscan_alloc_near(target);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    // First t store before entering the loop. The adjacent four padding
    // bytes at rbp-0x30 are unused for the entire lifetime of this frame.
    FaRsPatch init = { target + 0x241, rs_pc(&e), 5 };
    rs_bytes(&e, (const void *)init.site, init.len);
    rs_bytes(&e, "\xc7\x45\xd0\0\0\0\0", 7);
    rs_jmp_abs(&e, init.site + init.len);

    rs_align16(&e);
    int shadow = mode == 2;
    uintptr_t resume = target + 0x44f;
    FaRsPatch sample = { shadow ? resume : target + 0x307, rs_pc(&e), shadow ? 5U : 8U };
    // SysV stack aligned. R15 holds the curve. The previous direction is
    // already spilled at -0xd0. In live mode XMM2 holds the previous point.
    if (!shadow) rs_bytes(&e, "\x0f\x29\x95\x40\xff\xff\xff", 7); // [rbp-0xc0] = xmm2
    rs_bytes(&e, "\x48\x89\xef\x4c\x89\xfe", 6); // rdi = rbp, rsi = r15
    rs_u8(&e, 0xba);
    rs_u32(&e, shadow);
    rs_call_fn(&e, (uintptr_t)fa_acn_eval);
    if (!shadow) {
        rs_bytes(&e, "\x85\xc0\x0f\x85", 4); // success skips both native loops
        rs_u32(&e, (uint32_t)(resume - (rs_pc(&e) + 4)));
        rs_bytes(&e, "\x0f\x28\x95\x40\xff\xff\xff", 7); // restore xmm2 on fallback
    }
    rs_bytes(&e, (const void *)sample.site, sample.len);
    rs_jmp_abs(&e, sample.site + sample.len);
    FaRsPatch sites[] = { init, sample };
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) ||
        !fa_rscan_patch_all(sites, 2)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
