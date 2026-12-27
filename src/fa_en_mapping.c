// EnergySourceMapping predates ElectricSourceGroup. Each group has a contiguous
// array of 64-byte sources followed by a list shared with other networks. Only
// intercept the first loop. Keep the game's quality scaling, shared-source
// ownership, priority order and statistics code, including its incoming sum.
typedef struct {
    uint8_t pad[32];
    double energy, capacity;
    uint8_t tail[16];
} __attribute__((may_alias)) EnMappingSource;
_Static_assert(sizeof(EnMappingSource) == 64, "mapping source stride");

enum { MAP_DEMAND, MAP_DISTRIBUTE, MAP_FILL };

typedef struct {
    EnMappingSource *p;
    size_t count;
    double param, limit; // drain for demand, power fraction for distribution
    int use, limited;
} EnMapping;

typedef struct {
    double energy, delta;
} EnMappingResult;

// The two compilers place different operands second in MINSD. Preserve
// that distinction even for signed zero and unordered comparisons.
static EnMappingResult en_mapping_one(const EnMapping *m, const EnMappingSource *s) {
    double b = s->energy, cap = s->capacity;
    if (!m->use) {
        double v = b - m->param;
        if (v < 0) v = 0;
        double d = cap - v;
        if (m->limited && !(d < m->limit)) d = m->limit;
        return (EnMappingResult){v, d};
    }
    // At full power newer mappings copy capacity, or add the limit directly.
    // Reconstructing capacity by subtracting and adding loses low bits.
    if (m->use == MAP_FILL) {
        double v = m->limited ? b + m->limit : cap;
        return (EnMappingResult){cap < v ? cap : v, 0};
    }
    double d = cap - b;
    if (m->limited && m->limit < d) d = m->limit;
    double v = d * m->param + b;
    if (cap < v) v = cap;
    return (EnMappingResult){v, v - b};
}

__attribute__((target("avx2"))) static double en_mapping_run(const EnMapping *m, double sum,
                                                             EnMappingResult *out) {
    __m256d param = _mm256_set1_pd(m->param), lim = _mm256_set1_pd(m->limit);
    size_t i = 0, skip = 0;
    for (; i + 4 <= m->count; i += 4) {
        EnMappingSource *s = m->p + i;
        if (cfg_en_opt == 2 && i + 12 < m->count) __builtin_prefetch(s + 12);
        __m256d even = _mm256_loadu2_m128d(&s[2].energy, &s[0].energy);
        __m256d odd = _mm256_loadu2_m128d(&s[3].energy, &s[1].energy);
        __m256d b = _mm256_unpacklo_pd(even, odd);
        __m256d cap = _mm256_unpackhi_pd(even, odd);
        __m256d v, d;
        if (m->use == MAP_FILL) {
            v = m->limited ? _mm256_min_pd(cap, _mm256_add_pd(b, lim)) : cap;
            d = _mm256_setzero_pd();
        } else if (m->use) {
            d = _mm256_sub_pd(cap, b);
            if (m->limited) d = _mm256_min_pd(lim, d);
            v = _mm256_min_pd(cap, _mm256_add_pd(_mm256_mul_pd(d, param), b));
            d = _mm256_sub_pd(v, b);
        } else {
            v = _mm256_max_pd(_mm256_setzero_pd(), _mm256_sub_pd(b, param));
            d = _mm256_sub_pd(cap, v);
            if (m->limited) d = _mm256_min_pd(d, lim);
        }
        double values[4], deltas[4];
        _mm256_storeu_pd(values, v);
        _mm256_storeu_pd(deltas, d);
        if (out) {
            for (int j = 0; j < 4; ++j) out[i + j] = (EnMappingResult){values[j], deltas[j]};
            continue;
        }
        __m256i diff = _mm256_xor_si256(_mm256_castpd_si256(b), _mm256_castpd_si256(v));
        if (!_mm256_testz_si256(diff, diff))
            for (int j = 0; j < 4; ++j) s[j].energy = values[j];
        __m256i bits = _mm256_castpd_si256(d);
        if (cfg_en_opt != 3 && _mm256_testz_si256(bits, bits) && sum > 0) {
            skip++;
            continue;
        }
        for (int j = 0; j < 4; ++j) sum += deltas[j];
    }
    if (!out && cfg_stats >= 2) {
        __atomic_fetch_add(m->use ? &en_stat_ud_blocks : &en_stat_gd_blocks, i / 4, __ATOMIC_RELAXED);
        __atomic_fetch_add(m->use ? &en_stat_ud_skip_blocks : &en_stat_gd_zero_blocks, skip,
                           __ATOMIC_RELAXED);
    }
    for (; i < m->count; ++i) {
        EnMappingResult r = en_mapping_one(m, m->p + i);
        if (out)
            out[i] = r;
        else {
            m->p[i].energy = r.energy;
            sum += r.delta;
        }
    }
    return sum;
}

// A mapping can be visited by several networks between demand and use.
// Rebuild a bounded mask at distribution time instead of trusting a previous
// group's identity. A full, finite, positive buffer contributes exactly +0
// at unit power. Keep signed zero, non-finite and partial-power cases dense.
static double en_mapping_sparse(const EnMapping *m) {
    if (!en_sparse_active || m->param != 1 || (m->limited && !(m->limit > 0)))
        return en_mapping_run(m, 0, NULL);
    double sum = 0;
    for (size_t base = 0; base < m->count; base += 256) {
        size_t n = m->count - base;
        if (n > 256) n = 256;
        uint64_t mask = 0;
        size_t blocks = (n + 3) / 4;
        for (size_t i = 0; i < n; ++i) {
            EnMappingSource *p = m->p + base + i;
            if (cfg_en_sparse == 1 && i + 12 < n) __builtin_prefetch(p + 12);
            if (!(p->capacity > 0 && p->capacity <= DBL_MAX && p->energy == p->capacity))
                mask |= 1ULL << (i / 4);
        }
        unsigned changed = __builtin_popcountll(mask);
        int dense = changed * 100U > blocks * (unsigned)cfg_en_sparse_thresh;
        if (cfg_en_sparse == 2) {
            int mismatch = 0;
            for (size_t i = 0; i < n; ++i) {
                if (mask & (1ULL << (i / 4))) continue;
                EnMappingSource *p = m->p + base + i;
                EnMappingResult r = en_mapping_one(m, p);
                if (memcmp(&r.energy, &p->energy, 8) || r.delta != 0) mismatch = 1;
            }
            __atomic_fetch_add(&en_sp_stat_verify_mismatch, mismatch, __ATOMIC_RELAXED);
            __atomic_fetch_add(&en_sp_stat_diag_groups, 1, __ATOMIC_RELAXED);
            __atomic_fetch_add(&en_sp_stat_diag_blocks, blocks, __ATOMIC_RELAXED);
            __atomic_fetch_add(&en_sp_stat_diag_ch_blocks, changed, __ATOMIC_RELAXED);
            dense = 1;
        } else if (cfg_stats >= 2) {
            if (dense)
                __atomic_fetch_add(&en_sp_stat_too_dense, 1, __ATOMIC_RELAXED);
            else {
                __atomic_fetch_add(&en_sp_stat_replay_groups, 1, __ATOMIC_RELAXED);
                __atomic_fetch_add(&en_sp_stat_replay_blocks, blocks, __ATOMIC_RELAXED);
                __atomic_fetch_add(&en_sp_stat_replay_ch_blocks, changed, __ATOMIC_RELAXED);
            }
        }
        EnMapping slice = *m;
        if (dense) {
            slice.p += base;
            slice.count = n;
            sum = en_mapping_run(&slice, sum, NULL);
        } else {
            while (mask) {
                size_t i = 4U * __builtin_ctzll(mask);
                mask &= mask - 1;
                slice.p = m->p + base + i;
                slice.count = n - i < 4 ? n - i : 4;
                sum = en_mapping_run(&slice, sum, NULL);
            }
        }
    }
    return sum;
}

// Mapping.getDemand has one running scalar sum across groups. Split a single
// contiguous range instead of speculating across shared-source visits. Each
// worker returns lane values, never partial sums. Only the owner writes back.
typedef struct {
    EnMapping part;
    EnMappingResult *out;
} EnMappingTask;

static void en_mapping_worker(void *tasks, unsigned idx) {
    EnMappingTask *t = (EnMappingTask *)tasks + idx;
    en_mapping_run(&t->part, 0, t->out);
}

static double en_mapping_demand(const EnMapping *m, double sum) {
    if (en_window_diag_active) {
        __atomic_fetch_add(&mapping_observed, 1, __ATOMIC_RELAXED);
        if (m->count >= (size_t)cfg_en_window_min) __atomic_fetch_add(&mapping_eligible, 1, __ATOMIC_RELAXED);
    }
    const size_t max_count = EN_WIN_LOG_CAP * sizeof(uint32_t) / sizeof(EnMappingResult);
    if (!en_window_par_active || m->count < (size_t)cfg_en_window_min || m->count > max_count ||
        __atomic_test_and_set(&en_win_owned, __ATOMIC_ACQUIRE))
        return en_mapping_run(m, sum, NULL);

    EnWinPool *p = en_win_ensure_pool(en_win_mode_helpers(cfg_en_window));
    if (!p) {
        __atomic_clear(&en_win_owned, __ATOMIC_RELEASE);
        return en_mapping_run(m, sum, NULL);
    }
    EnMappingTask tasks[EN_WIN_MAX_HELPERS + 1];
    EnMappingResult *out = (EnMappingResult *)p->owner_log_buf;
    unsigned nw = (unsigned)p->n_helpers + 1;
    for (unsigned w = 0; w < nw; ++w) {
        size_t first = m->count * w / nw;
        size_t last = m->count * (w + 1) / nw;
        tasks[w] = (EnMappingTask){*m, out + first};
        tasks[w].part.p += first;
        tasks[w].part.count = last - first;
        if (w) p->helpers[w - 1].n_assign = 1;
    }
    p->mapping_tasks = tasks;
    p->job_mxcsr = _mm_getcsr();
    __atomic_store_n(&p->phase_active, 1, __ATOMIC_RELEASE);
    en_win_dispatch(p);
    en_mapping_worker(tasks, 0);
    en_win_join(p);
    p->mapping_tasks = NULL;
    __atomic_store_n(&p->phase_active, 0, __ATOMIC_RELEASE);
    par_stat_dispatches++;
    par_stat_grps++;
    par_stat_srcs += m->count;

    if (cfg_en_window == 3) {
        par_stat_shadow_checked++;
        for (size_t i = 0; i < m->count; ++i) {
            EnMappingResult expected = en_mapping_one(m, m->p + i);
            if (memcmp(&expected, out + i, sizeof(expected))) {
                par_stat_shadow_mismatch++;
                p->disabled = 1;
                __atomic_clear(&en_win_owned, __ATOMIC_RELEASE);
                return en_mapping_run(m, sum, NULL);
            }
        }
    }
    for (size_t i = 0; i < m->count; ++i) {
        m->p[i].energy = out[i].energy;
        sum += out[i].delta;
    }
    __atomic_clear(&en_win_owned, __ATOMIC_RELEASE);
    return sum;
}

enum { MAP_CLANG, MAP_GCC, MAP_QUALITY, MAP_SPAN, MAP_PAIR, MAP_COUNT };

static void en_mapping_call(FaLoopFrame *f, int layout, int use, int limited) {
    // At the loop head the game has already checked for empty ranges, zero
    // limits and the unlimited sentinel. All four exits reload the shared list.
    uintptr_t begin, end;
    int acc, limit, param;
    if (layout >= MAP_SPAN) {
        begin = f->r8;
        end = f->r9;
        acc = 3;
        param = 4;
        limit = 5;
    } else if (layout == MAP_QUALITY) {
        begin = use && limited ? f->rcx : f->rax;
        end = use && limited ? f->rsi : f->rdx;
        acc = 1;
        param = use ? 2 : 8;
        limit = use ? 6 : 3;
    } else if (layout == MAP_GCC) {
        begin = use && limited ? f->rsi : f->rax;
        end = use && limited ? f->rdi : f->rdx;
        acc = use ? 1 : 2;
        param = use ? 2 : 3;
        limit = use ? 7 : 5;
    } else {
        begin = use ? f->rax : f->r8;
        end = use ? f->rcx : f->r9;
        acc = use ? 6 : 0;
        param = use ? 0 : 3;
        limit = use ? 1 : 2;
    }
    EnMapping m = {(EnMappingSource *)begin,
                   (end - begin) / sizeof(EnMappingSource),
                   f->xmm[param][0],
                   limited ? f->xmm[limit][0] : 0,
                   use,
                   limited};
    f->xmm[acc][0] = use ? en_mapping_sparse(&m) : en_mapping_demand(&m, f->xmm[acc][0]);
}

#define EN_MAPPING_CALL(name, old, use, limited)                                                             \
    static void name(FaLoopFrame *f) { en_mapping_call(f, old, use, limited); }
EN_MAPPING_CALL(en_gd_gcc, 1, 0, 0)
EN_MAPPING_CALL(en_gdl_gcc, 1, 0, 1)
EN_MAPPING_CALL(en_ud_gcc, 1, 1, 0)
EN_MAPPING_CALL(en_udl_gcc, 1, 1, 1)
EN_MAPPING_CALL(en_gd_clang, 0, 0, 0)
EN_MAPPING_CALL(en_gdl_clang, 0, 0, 1)
EN_MAPPING_CALL(en_ud_clang, 0, 1, 0)
EN_MAPPING_CALL(en_udl_clang, 0, 1, 1)
EN_MAPPING_CALL(en_gd_quality, MAP_QUALITY, 0, 0)
EN_MAPPING_CALL(en_gdl_quality, MAP_QUALITY, 0, 1)
EN_MAPPING_CALL(en_ud_quality, MAP_QUALITY, 1, 0)
EN_MAPPING_CALL(en_udl_quality, MAP_QUALITY, 1, 1)
EN_MAPPING_CALL(en_gd_span, MAP_SPAN, 0, 0)
EN_MAPPING_CALL(en_gdl_span, MAP_SPAN, 0, 1)
#undef EN_MAPPING_CALL

// The 88-byte mappings record total demand before distribution. The game
// handles statistics and sources with individual quality in other blocks.
// Unlimited distribution has separate shared-list exits for the two power
// cases. Return to the copy exit only when the original UCOMISD was equal.
static void en_span_use(FaLoopFrame *f, int layout, int limited, int fill) {
    uintptr_t begin, end;
    if (!limited) {
        memcpy(&begin, (void *)(f->r15 + 0x28), 8);
        memcpy(&end, (void *)(f->r15 + 0x30), 8);
        fill = f->xmm[0][0] == f->xmm[9][0];
        if (fill) f->pc += (layout == MAP_SPAN ? 0x103 : 0x113) - 6;
    } else {
        begin = layout == MAP_SPAN ? f->rcx : f->rax;
        end = layout == MAP_SPAN ? f->rax : f->rcx;
    }
    EnMapping m = {(EnMappingSource *)begin,
                   (end - begin) / sizeof(EnMappingSource),
                   f->xmm[0][0],
                   f->xmm[6][0],
                   fill ? MAP_FILL : MAP_DISTRIBUTE,
                   limited};
    (void)en_mapping_sparse(&m);
}

static void en_ud_span(FaLoopFrame *f) { en_span_use(f, MAP_SPAN, 0, 0); }
static void en_udl_span(FaLoopFrame *f) { en_span_use(f, MAP_SPAN, 1, 0); }
static void en_fill_span(FaLoopFrame *f) { en_span_use(f, MAP_SPAN, 1, 1); }
static void en_ud_pair(FaLoopFrame *f) { en_span_use(f, MAP_PAIR, 0, 0); }
static void en_udl_pair(FaLoopFrame *f) { en_span_use(f, MAP_PAIR, 1, 0); }
static void en_fill_pair(FaLoopFrame *f) { en_span_use(f, MAP_PAIR, 1, 1); }

// Match a complete arithmetic loop, including stride, operand order, branch
// targets and register allocation. All loops must agree on one ABI.
// The next two loads must be the shared-list bounds, never another operation.
typedef struct {
    uint32_t first;
    uint32_t len;
    uint64_t signature;
    FaLoopFn handler;
} EnMappingLoop;
static const EnMappingLoop en_mapping_loops[][5] = {
    {
        {0x100f41f2, 47, 0x6b0e14adafd25df4ULL, en_gd_clang},
        {0x100f41f2, 51, 0x05b0bccae41689bfULL, en_gdl_clang},
        {0x48100ff2, 52, 0x27a765e71aa46331ULL, en_ud_clang},
        {0x50100ff2, 60, 0x835babadeb53beccULL, en_udl_clang},
    },
    {
        {0x40100ff2, 46, 0xb2d341d4b7344cb9ULL, en_gd_gcc},
        {0x40100ff2, 50, 0x77b8e41f61f69c6eULL, en_gdl_gcc},
        {0x70100ff2, 65, 0x7d815f998fc74e2cULL, en_ud_gcc},
        {0xc0578d48, 445, 0x0123970fffa03c0dULL, en_udl_gcc},
    },
    {
        {0x40100ff2, 47, 0x450bf2e43606094bULL, en_gd_quality},
        {0x40100ff2, 51, 0x33d079b43e3d298aULL, en_gdl_quality},
        {0x70100ff2, 65, 0xba9cbfce0d534484ULL, en_ud_quality},
        {0xc0568d48, 436, 0x9de41cd0619e5fd8ULL, en_udl_quality},
    },
    {
        {0x100f41f2, 47, 0xce062b28f6cd3c66ULL, en_gd_span},
        {0x100f41f2, 54, 0x9ab4e88f23b7c264ULL, en_gdl_span},
        {0x2e0f4166, 204, 0x2daef2e9dd07cbe7ULL, en_ud_span},
        {0x48c28948, 219, 0xf41422ed83286d08ULL, en_udl_span},
        {0x49100ff2, 32, 0x7d0cb69ed03a2abaULL, en_fill_span},
    },
    {
        {0x100f41f2, 47, 0xce062b28f6cd3c66ULL, en_gd_span},
        {0x100f41f2, 54, 0x9ab4e88f23b7c264ULL, en_gdl_span},
        {0x2e0f4166, 220, 0x433a00fd94b27ddeULL, en_ud_pair},
        {0x48ca8948, 203, 0x217b4b521a4632c5ULL, en_udl_pair},
        {0x48100ff2, 32, 0x19a8102f006beddfULL, en_fill_pair},
    },
};

static int en_mapping_find(FaLoopText t, int layout, int k, FaCodePatch *patch) {
    static const char *const exits[][2] = {
        {"\x4c\x8b\x46\x30\x4c\x8b\x4e\x38", "\x49\x8b\x47\x30\x49\x8b\x4f\x38"},
        {"\x4d\x8b\x50\x28\x49\x8b\x58\x30", "\x4d\x8b\x60\x28\x4d\x8b\x70\x30"},
        {"\x4c\x8b\x5f\x30\x4c\x8b\x67\x38", "\x49\x8b\x7d\x30\x4d\x8b\x4d\x38"},
        {"\x4c\x8b\x40\x40\x4c\x8b\x48\x48", "\x49\x8b\x47\x40\x49\x8b\x4f\x48"},
        {"\x4c\x8b\x46\x40\x4c\x8b\x4e\x48", "\x49\x8b\x47\x40\x49\x8b\x4f\x48"},
    };
    if ((unsigned)layout >= MAP_COUNT || (unsigned)k >= (layout >= MAP_SPAN ? 5U : 4U)) return 0;
    const EnMappingLoop *loop = &en_mapping_loops[layout][k];
    const char *exit = exits[layout][k >= 2];
    int found = 0;
    for (size_t i = 0; i + loop->len + 8 <= t.len; ++i) {
        const uint8_t *p = t.code + i;
        if ((uint32_t)fa_rscan_read_i32(p) != loop->first || memcmp(p + loop->len, exit, 8) ||
            fa_loop_signature(p, loop->len) != loop->signature)
            continue;
        if (found || !fa_loop_boundaries(t, i, i + loop->len, 29)) return 0;
        // GCC outlines the saturated store and the short scalar tail.
        if (layout == MAP_GCC && k == 2 &&
            (t.len - i < 281 || fa_loop_signature(p + 256, 25) != 0xa1302654fa2acbaaULL))
            return 0;
        if (layout == MAP_GCC && k == 3 &&
            (t.len - i < 667 || fa_loop_signature(p + 657, 10) != 0xdca6faa2d755a8beULL))
            return 0;
        if (layout == MAP_QUALITY && k == 2 &&
            (t.len - i < 308 || fa_loop_signature(p + 280, 28) != 0x45d40393670812adULL))
            return 0;
        if (layout == MAP_QUALITY && k == 3 &&
            (t.len - i < 726 || fa_loop_signature(p + 716, 10) != 0xa9b6fd9e98df7aa2ULL))
            return 0;
        if (layout >= MAP_SPAN && k == 2) {
            size_t resume = loop->len + 55;
            uint64_t sig = layout == MAP_SPAN ? 0xb930062a1bb4a61aULL : 0x5334dc009a4db5a4ULL;
            if (t.len - i < resume + 8 || memcmp(p + resume, exit, 8) ||
                fa_loop_signature(p + resume - 19, 19) != sig || !fa_loop_boundaries(t, i, i + resume, 29))
                return 0;
        }
        *patch = fa_loop_call(p, loop->handler, p + loop->len);
        found = 1;
    }
    return found;
}

static void en_mapping_install(void) {
    if ((!cfg_en_opt && !cfg_en_sparse && !cfg_en_window) || !sym_table || !sym_strtab) return;
    FaLoopText gd = fa_loop_symbol("_ZN18ElectricSubNetwork9getDemandERNS_19EnergySourceMappingE");
    if (!gd.code) return;
    FaCodePatch patches[5];
    for (int layout = 0; layout < MAP_COUNT; ++layout) {
        if (!en_mapping_find(gd, layout, 0, patches) || !en_mapping_find(gd, layout, 1, patches + 1))
            continue;
        FaLoopText ud = fa_loop_symbol(
            layout == MAP_GCC
                ? "_ZN15ElectricNetwork9useDemandEdM18ElectricSubNetworkNS0_"
                  "19EnergySourceMappingERSt6vectorIfSaIfEE.part.0"
                : "_ZN18ElectricSubNetwork9useDemandEdRNS_"
                  "19EnergySourceMappingER7FlatMapI13IDWithQualityI2IDI15EntityPrototypetEEfSt4lessIvEE");
        if (!en_mapping_find(ud, layout, 2, patches + 2) || !en_mapping_find(ud, layout, 3, patches + 3))
            continue;
        if (layout >= MAP_SPAN && !en_mapping_find(ud, layout, 4, patches + 4)) continue;
        if (fa_apply_patches(patches, layout >= MAP_SPAN ? 5 : 4)) {
            en_detour_active = 1;
            en_sparse_active = cfg_en_sparse != 0;
            en_window_active = cfg_en_window != 0;
            en_window_diag_active = cfg_en_window == 2;
            en_window_par_active = en_window_active && !en_window_diag_active;
            en_mapping_active = 1;
        }
        return;
    }
}
