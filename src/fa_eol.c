// ============================================================================
// Auto-Scanned Synchronous Main-Thread EOL Inner-Loop Prefetcher (FA_EOL_OPT)
// Modes:
//   0 = off
//   1 = classic 6-list AMAC bridges (Inserter, Assembler, Furnace, Lab, Asteroid, Projectile)
//   2 = 8-list AMAC bridges (+ AsteroidCollector, Radar)
//   3 = 8-list AMAC bridges with deeper lookahead (children at n2, body at n3, node at n4)
//   4 = 16-list AMAC bridges (+ MiningDrill, ConstructionRobot, Roboport, Loader,
//                                Thruster, RocketSilo, FluidTurret, Pump)
//   5 = 19-list AMAC bridges (+ Turret, LogisticRobot, AgriculturalTower)
//   6 = 19-list AMAC bridges + CPUID-gated PREFETCHW on verified dirty lines
// FA_EOL_MASK = optional bitmask override (decimal or 0x hex, bits 0..18)
// ============================================================================

enum {
    EOL_IDX_INSERTER   = 0,
    EOL_IDX_ASSEMBLER  = 1,
    EOL_IDX_FURNACE    = 2,
    EOL_IDX_LAB        = 3,
    EOL_IDX_ASTEROID   = 4,
    EOL_IDX_PROJECTILE = 5,
    EOL_IDX_ACOLL      = 6,
    EOL_IDX_RADAR      = 7,
    EOL_IDX_MINING     = 8,
    EOL_IDX_CROBOT     = 9,
    EOL_IDX_ROBOPORT   = 10,
    EOL_IDX_LOADER     = 11,
    EOL_IDX_THRUSTER   = 12,
    EOL_IDX_SILO       = 13,
    EOL_IDX_FTURRET    = 14,
    EOL_IDX_PUMP       = 15,
    EOL_IDX_TURRET     = 16,
    EOL_IDX_LROBOT     = 17,
    EOL_IDX_AGRITOWER  = 18,
    EOL_NUM_BRIDGES    = 19
};

enum {
    EOL_KIND_STD  = 0,
    EOL_KIND_LAB  = 1,
    EOL_KIND_LOGI = 2
};

typedef struct {
    uintptr_t entry_addr;
    uintptr_t exit_addr;
    uint32_t  flag_off;
    uint8_t   valid;
    uint8_t   kind;
} FaEolBridge;

typedef void    (*eol_ent_upd_fn)(void *);
typedef uint8_t (*eol_lab_perf_fn)(void *);
typedef uint8_t (*eol_lrobot_orders_fn)(void *);
typedef void    (*eol_ent_deact_fn)(void *, void *);
typedef void    (*eol_es_upd_fn)(void *, void *, void *, int, int);

static uint8_t *eol_opt_tramp_page;
static size_t   eol_opt_tramp_off;
static uint32_t eol_lrobot_flag_off = 0xd9U;

static inline int eol_insn_len(const uint8_t *code, size_t max_len) {
    X86Insn ins;
    return x86_decode_insn(code, max_len, &ins) ? (int)ins.len : 0;
}

static int fa_eol_find_bridges(const uint8_t *code, size_t len, uintptr_t base,
                               const FaEolSyms *syms, FaEolBridge out[EOL_NUM_BRIDGES]) {
    memset(out, 0, sizeof(FaEolBridge) * EOL_NUM_BRIDGES);
    if (!code || len < 48U || !syms) return 0;

    static const uint8_t std_pat[9]  = { 0x49, 0x8b, 0x3e, 0x48, 0x89, 0x3b, 0x45, 0x31, 0xff };
    static const uint8_t lab_pat[9]  = { 0x4d, 0x8b, 0x37, 0x4c, 0x89, 0x33, 0x45, 0x31, 0xe4 };
    static const uint8_t logi_pat[12] = { 0x4c, 0x8b, 0x31, 0x4c, 0x89, 0x33, 0x45, 0x31, 0xff, 0x49, 0x39, 0xce };
    static const uint8_t loader_sub[7] = { 0x48, 0x81, 0xc7, 0xc8, 0xfe, 0xff, 0xff }; // add $-0x138, %rdi

    int vcall_1290_seen = 0;

    for (size_t off = 0; off + 48U <= len; off++) {
        if (memcmp(code + off, std_pat, 9) == 0) {
            size_t p = off;
            size_t end = (off + 96U < len) ? (off + 96U) : len;
            uintptr_t call_target = 0;
            int is_asm_vcall = 0;
            int is_turret_vcall = 0;
            int has_loader_sub = 0;
            uintptr_t exit_addr = 0;
            while (p < end) {
                int il = eol_insn_len(code + p, len - p);
                if (il <= 0) break;
                if (il == 7 && memcmp(code + p, loader_sub, 7) == 0) {
                    has_loader_sub = 1;
                }
                if (!call_target && !is_asm_vcall && !is_turret_vcall) {
                    if (il == 5 && code[p] == 0xe8) {
                        int32_t rel = 0;
                        memcpy(&rel, code + p + 1, 4);
                        call_target = base + p + 5U + (uintptr_t)(intptr_t)rel;
                    } else if (il == 6 && memcmp(code + p, "\xff\x90\xd8\x12\x00\x00", 6) == 0) {
                        is_asm_vcall = 1;
                    } else if (il == 6 && memcmp(code + p, "\xff\x90\x90\x12\x00\x00", 6) == 0) {
                        is_turret_vcall = 1;
                    }
                }
                if (!exit_addr && il == 3 && memcmp(code + p, "\x4c\x39\xf7", 3) == 0) {
                    size_t q = p + 3U;
                    if (q + 2U <= len && code[q] == 0x74) {
                        int8_t d8 = (int8_t)code[q + 1U];
                        exit_addr = base + q + 2U + (uintptr_t)(intptr_t)d8;
                    } else if (q + 6U <= len && code[q] == 0x0f && code[q + 1U] == 0x84) {
                        int32_t d32 = 0;
                        memcpy(&d32, code + q + 2U, 4);
                        exit_addr = base + q + 6U + (uintptr_t)(intptr_t)d32;
                    }
                }
                if (exit_addr && (call_target || is_asm_vcall || is_turret_vcall)) break;
                p += (size_t)il;
            }
            if (!exit_addr || exit_addr <= base + off + 32U) continue;
            size_t exit_off = (size_t)(exit_addr - base);
            if (exit_off + 5U > len || code[exit_off] != 0xe8) continue;

            int idx = -1;
            if (is_asm_vcall)                                                     idx = EOL_IDX_ASSEMBLER;
            else if (is_turret_vcall) {
                vcall_1290_seen++;
                if (vcall_1290_seen >= 2)                                         idx = EOL_IDX_TURRET;
            }
            else if (syms->inserter_upd   && call_target == syms->inserter_upd)   idx = EOL_IDX_INSERTER;
            else if (syms->crafting_upd   && call_target == syms->crafting_upd)   idx = EOL_IDX_FURNACE;
            else if (syms->asteroid_upd   && call_target == syms->asteroid_upd)   idx = EOL_IDX_ASTEROID;
            else if (syms->projectile_upd && call_target == syms->projectile_upd) idx = EOL_IDX_PROJECTILE;
            else if (syms->acoll_upd      && call_target == syms->acoll_upd)      idx = EOL_IDX_ACOLL;
            else if (syms->radar_upd      && call_target == syms->radar_upd)      idx = EOL_IDX_RADAR;
            else if (syms->mining_upd     && call_target == syms->mining_upd)     idx = EOL_IDX_MINING;
            else if (syms->crobot_upd     && call_target == syms->crobot_upd)     idx = EOL_IDX_CROBOT;
            else if (syms->roboport_upd   && call_target == syms->roboport_upd)   idx = EOL_IDX_ROBOPORT;
            else if (syms->loader_upd     && call_target == syms->loader_upd) {
                if (has_loader_sub)                                               idx = EOL_IDX_LOADER;
            }
            else if (syms->thruster_upd   && call_target == syms->thruster_upd)   idx = EOL_IDX_THRUSTER;
            else if (syms->silo_upd       && call_target == syms->silo_upd)       idx = EOL_IDX_SILO;
            else if (syms->fturret_upd    && call_target == syms->fturret_upd)    idx = EOL_IDX_FTURRET;
            else if (syms->pump_upd       && call_target == syms->pump_upd)       idx = EOL_IDX_PUMP;
            else if (syms->agritower_upd  && call_target == syms->agritower_upd)  idx = EOL_IDX_AGRITOWER;

            if (idx >= 0) {
                out[idx].entry_addr = base + off;
                out[idx].exit_addr  = exit_addr;
                out[idx].flag_off   = 0U;
                out[idx].valid      = 1U;
                out[idx].kind       = EOL_KIND_STD;
            }
        } else if (memcmp(code + off, lab_pat, 9) == 0) {
            size_t p = off;
            size_t end = (off + 96U < len) ? (off + 96U) : len;
            uintptr_t exit_addr = 0;
            while (p < end) {
                int il = eol_insn_len(code + p, len - p);
                if (il <= 0) break;
                if (il == 3 && memcmp(code + p, "\x4d\x39\xfe", 3) == 0) {
                    size_t q = p + 3U;
                    if (q + 6U <= len && code[q] == 0x0f && code[q + 1U] == 0x84) {
                        int32_t d32 = 0;
                        memcpy(&d32, code + q + 2U, 4);
                        exit_addr = base + q + 6U + (uintptr_t)(intptr_t)d32;
                        break;
                    }
                }
                p += (size_t)il;
            }
            if (!exit_addr || exit_addr <= base + off + 64U) continue;
            size_t exit_off = (size_t)(exit_addr - base);
            if (exit_off + 5U > len || code[exit_off] != 0xe8) continue;

            int saw_perf = 0, saw_deact = 0;
            size_t q = off;
            while (q < exit_off) {
                int il = eol_insn_len(code + q, len - q);
                if (il <= 0) break;
                if (il == 5 && code[q] == 0xe8) {
                    int32_t rel = 0;
                    memcpy(&rel, code + q + 1, 4);
                    uintptr_t tgt = base + q + 5U + (uintptr_t)(intptr_t)rel;
                    if (syms->lab_perf  && tgt == syms->lab_perf)  saw_perf = 1;
                    if (syms->ent_deact && tgt == syms->ent_deact) saw_deact = 1;
                }
                q += (size_t)il;
            }
            if (saw_perf && saw_deact) {
                out[EOL_IDX_LAB].entry_addr = base + off;
                out[EOL_IDX_LAB].exit_addr  = exit_addr;
                out[EOL_IDX_LAB].flag_off   = 0U;
                out[EOL_IDX_LAB].valid      = 1U;
                out[EOL_IDX_LAB].kind       = EOL_KIND_LAB;
            }
        } else if (memcmp(code + off, logi_pat, 12) == 0 &&
                   off + 18U <= len &&
                   code[off + 12U] == 0x0f && code[off + 13U] == 0x84) {
            int32_t d32 = 0;
            memcpy(&d32, code + off + 14U, 4);
            uintptr_t exit_addr = base + off + 18U + (uintptr_t)(intptr_t)d32;
            if (exit_addr <= base + off + 96U) continue;
            size_t exit_off = (size_t)(exit_addr - base);
            if (exit_off + 5U > len) continue;
            int exit_ok = (code[exit_off] == 0xe8) ||
                          (exit_off + 9U <= len &&
                           memcmp(code + exit_off, "\x4c\x8b\x6d\xd0", 4) == 0 &&
                           code[exit_off + 4U] == 0xe8);
            if (!exit_ok) continue;

            int saw_move = 0, saw_orders = 0, saw_work = 0, saw_charge = 0;
            int saw_flag1 = 0, saw_flag0 = 0;
            uint32_t flag1_off = 0, flag0_off = 0;
            size_t q = off + 18U;
            while (q < exit_off) {
                int il = eol_insn_len(code + q, len - q);
                if (il <= 0) break;
                if (il == 5 && code[q] == 0xe8) {
                    int32_t rel = 0;
                    memcpy(&rel, code + q + 1, 4);
                    uintptr_t tgt = base + q + 5U + (uintptr_t)(intptr_t)rel;
                    if (syms->robot_move    && tgt == syms->robot_move)    saw_move = 1;
                    if (syms->lrobot_orders && tgt == syms->lrobot_orders) saw_orders = 1;
                    if (syms->lrobot_work   && tgt == syms->lrobot_work)   saw_work = 1;
                    if (syms->robot_charge  && tgt == syms->robot_charge)  saw_charge = 1;
                } else if (il == 8 && code[q] == 0x41 && code[q + 1U] == 0xc6 && code[q + 2U] == 0x86) {
                    uint32_t foff = 0;
                    memcpy(&foff, code + q + 3U, 4);
                    if (foff > 0U && foff < 0x400U) {
                        if (code[q + 7U] == 0x01) { saw_flag1 = 1; flag1_off = foff; }
                        else if (code[q + 7U] == 0x00) { saw_flag0 = 1; flag0_off = foff; }
                    }
                }
                q += (size_t)il;
            }
            if (saw_move && saw_orders && saw_work && saw_charge &&
                saw_flag1 && saw_flag0 && flag1_off == flag0_off) {
                out[EOL_IDX_LROBOT].entry_addr = base + off;
                out[EOL_IDX_LROBOT].exit_addr  = exit_addr;
                out[EOL_IDX_LROBOT].flag_off   = flag1_off;
                out[EOL_IDX_LROBOT].valid      = 1U;
                out[EOL_IDX_LROBOT].kind       = EOL_KIND_LOGI;
            }
        }
    }

    int count = 0;
    for (int i = 0; i < EOL_NUM_BRIDGES; i++) {
        if (out[i].valid) count++;
    }
    return count;
}

static inline __attribute__((always_inline)) void eol_pf_es(const uint8_t *es) {
    if (es) {
        __builtin_prefetch(es + 0x00, 0, 3);
        __builtin_prefetch(es + 0x40, 0, 3);
    }
}

static inline __attribute__((always_inline)) void eol_pf_cb(const uint8_t *cb) {
    if (cb) __builtin_prefetch(cb + 0x1c0, 0, 3);
}

static inline __attribute__((always_inline)) void eol_pf_w(const void *p, int use_w) {
    if (use_w) fa_prefetch_write(p);
    else __builtin_prefetch(p, 0, 3);
}

// ----------------------------------------------------------------------------
// 1. Inserter (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_inserter_impl(void *sent, void **iter_ptr, int deep, int use_w, int pf_2a0, int diag) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.inserter_upd;
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_INSERTER, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            if (!deep) {
                eol_pf_es(*(const uint8_t *const *)(e1 + 0x258));
                eol_pf_cb(*(const uint8_t *const *)(e1 + 0x260));
                __builtin_prefetch(*(const void *const *)(e1 + 0x1d0), 0, 3);
                __builtin_prefetch(*(const void *const *)(e1 + 0x198), 0, 3);
                __builtin_prefetch(*(const void *const *)(e1 + 0x1f8), 0, 3);
                if (n2 != sent) {
                    const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                    __builtin_prefetch(e2 + 0x040, 0, 3);
                    __builtin_prefetch(e2 + 0x140, 0, 3);
                    eol_pf_w(e2 + 0x180, use_w);
                    eol_pf_w(e2 + 0x1c0, use_w);
                    eol_pf_w(e2 + 0x240, use_w);
                    __builtin_prefetch(e2 + 0x280, 0, 3);
                    if (pf_2a0) __builtin_prefetch(e2 + 0x2a0, 0, 3);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) __builtin_prefetch(n3, 0, 3);
                } else {
                    __builtin_prefetch(e1 + 0x040, 0, 3);
                    eol_pf_w(e1 + 0x180, use_w);
                    eol_pf_w(e1 + 0x240, use_w);
                }
            } else {
                const uint8_t *ec = (n2 != sent) ? ((const uint8_t *)n2 - 0xb8) : e1;
                eol_pf_es(*(const uint8_t *const *)(ec + 0x258));
                eol_pf_cb(*(const uint8_t *const *)(ec + 0x260));
                __builtin_prefetch(*(const void *const *)(ec + 0x1d0), 0, 3);
                __builtin_prefetch(*(const void *const *)(ec + 0x198), 0, 3);
                __builtin_prefetch(*(const void *const *)(ec + 0x1f8), 0, 3);
                if (n2 != sent) {
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) {
                        const uint8_t *e3 = (const uint8_t *)n3 - 0xb8;
                        __builtin_prefetch(e3 + 0x040, 0, 3);
                        __builtin_prefetch(e3 + 0x140, 0, 3);
                        __builtin_prefetch(e3 + 0x180, 0, 3);
                        __builtin_prefetch(e3 + 0x1c0, 0, 3);
                        __builtin_prefetch(e3 + 0x240, 0, 3);
                        __builtin_prefetch(e3 + 0x280, 0, 3);
                        void *n4 = *(void *const *)n3;
                        if (n4 != sent) __builtin_prefetch(n4, 0, 3);
                    }
                }
            }
        }
        if (diag) {
            const uint8_t *ent = (const uint8_t *)cur - 0xb8;
            phase_diag_visits++;
            phase_diag_mod64[fa_phase_mod64_bucket((uintptr_t)ent)]++;
            uintptr_t off = (uintptr_t)ent - (uintptr_t)pool_base;
            size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
            if (off < psz && phase_inserter_arena != 0xFFFFU) {
                uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
                uint8_t pkind = page_metas[pidx].kind;
                if (pkind == KIND_SLAB_HEAD || pkind == KIND_SLAB_TAIL) {
                    uint32_t head = page_metas[pidx].head_page;
                    if (page_metas[head].arena_id == phase_inserter_arena) {
                        phase_diag_in_arena++;
                    }
                }
            }
            if (n1 != sent) {
                uintptr_t a = (uintptr_t)cur;
                uintptr_t b = (uintptr_t)n1;
                uintptr_t d = (a > b) ? (a - b) : (b - a);
                if (d == 704U) phase_diag_dist_stride++;
                else if (d <= (64ULL << 10)) phase_diag_dist_64k++;
                else if (d <= (2ULL << 20)) phase_diag_dist_2m++;
                else phase_diag_dist_far++;
            }
            uint16_t flg = *(const uint16_t *)(ent + 0x1c4);
            if (!(flg & 0x40U) && (flg & 0x04U)) phase_diag_moving_flag++;
            const uint8_t *es = *(const uint8_t *const *)(ent + 0x258);
            if (es) {
                uint8_t et = *(es + 0x10);
                phase_diag_es_type[(et <= 4U) ? et : 5U]++;
            } else {
                phase_diag_es_type[5]++;
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_inserter_d2(void *s, void **it)          { return eol_inserter_impl(s, it, 0, 0, 0, 0); }
static uint32_t fa_eol_inserter_d2_2a0(void *s, void **it)      { return eol_inserter_impl(s, it, 0, 0, 1, 0); }
static uint32_t fa_eol_inserter_d2_diag(void *s, void **it)     { return eol_inserter_impl(s, it, 0, 0, 0, 1); }
static uint32_t fa_eol_inserter_d2_2a0_diag(void *s, void **it) { return eol_inserter_impl(s, it, 0, 0, 1, 1); }
static uint32_t fa_eol_inserter_d2w(void *s, void **it)         { return eol_inserter_impl(s, it, 0, 1, 0, 0); }
static uint32_t fa_eol_inserter_d3(void *s, void **it)          { return eol_inserter_impl(s, it, 1, 0, 0, 0); }

// ----------------------------------------------------------------------------
// 2. AssemblingMachine (node_off = 0xb8, vcall vt[0x12d8 / 8])
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void eol_asm_vcall(void *m) {
    const uintptr_t *vt = *(const uintptr_t *const *)m;
    ((eol_ent_upd_fn)vt[0x12d8 / 8])(m);
}

static inline __attribute__((always_inline)) uint32_t eol_assembler_impl(
    void *sent, void **iter_ptr, int deep, int use_w, int mid_pol, int mid_stats) {
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_ASSEMBLER, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            if (!deep) {
                eol_pf_es(*(const uint8_t *const *)(e1 + 0x1f0));
                __builtin_prefetch(*(const void *const *)(e1 + 0x150), 0, 3);
                __builtin_prefetch(*(const void *const *)(e1 + 0x178), 0, 3);
                __builtin_prefetch(*(const void *const *)(e1 + 0x2f0), 0, 3);
                if (n2 != sent) {
                    const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                    __builtin_prefetch(e2 + 0x000, 0, 3);
                    __builtin_prefetch(e2 + 0x040, 0, 3);
                    __builtin_prefetch(e2 + 0x0c0, 0, 3);
                    __builtin_prefetch(e2 + 0x140, 0, 3);
                    eol_pf_w(e2 + 0x1c0, use_w);
                    eol_pf_w(e2 + 0x200, use_w);
                    eol_pf_w(e2 + 0x240, use_w);
                    eol_pf_w(e2 + 0x280, use_w);
                    __builtin_prefetch(e2 + 0x2c0, 0, 3);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) __builtin_prefetch(n3, 0, 3);
                } else {
                    __builtin_prefetch(e1 + 0x000, 0, 3);
                    __builtin_prefetch(e1 + 0x140, 0, 3);
                    eol_pf_w(e1 + 0x240, use_w);
                }
            } else {
                const uint8_t *ec = (n2 != sent) ? ((const uint8_t *)n2 - 0xb8) : e1;
                eol_pf_es(*(const uint8_t *const *)(ec + 0x1f0));
                __builtin_prefetch(*(const void *const *)(ec + 0x150), 0, 3);
                __builtin_prefetch(*(const void *const *)(ec + 0x178), 0, 3);
                __builtin_prefetch(*(const void *const *)(ec + 0x2f0), 0, 3);
                if (n2 != sent) {
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) {
                        const uint8_t *e3 = (const uint8_t *)n3 - 0xb8;
                        __builtin_prefetch(e3 + 0x000, 0, 3);
                        __builtin_prefetch(e3 + 0x040, 0, 3);
                        __builtin_prefetch(e3 + 0x0c0, 0, 3);
                        __builtin_prefetch(e3 + 0x140, 0, 3);
                        __builtin_prefetch(e3 + 0x1c0, 0, 3);
                        __builtin_prefetch(e3 + 0x200, 0, 3);
                        __builtin_prefetch(e3 + 0x240, 0, 3);
                        __builtin_prefetch(e3 + 0x280, 0, 3);
                        __builtin_prefetch(e3 + 0x2c0, 0, 3);
                        void *n4 = *(void *const *)n3;
                        if (n4 != sent) __builtin_prefetch(n4, 0, 3);
                    }
                }
            }
        }
        uint8_t *ent = (uint8_t *)cur - 0xb8;
        if (mid_pol == CMID_POL_OFF || mid_pol == CMID_POL_WRAP) {
            eol_asm_vcall(ent);
        } else {
            FaCraftMidDecision d;
            fa_craft_mid_inspect(&fa_craft_mid, ent, CMID_CLS_ASM, &d);
            if (mid_pol == CMID_POL_LIVE) {
                if (d.accepted) {
                    if (mid_stats) { cmid_record_stats_base(&cmid_stats[CMID_CLS_ASM], &d); cmid_stats[CMID_CLS_ASM].committed++; }
                    fa_craft_mid_commit(&fa_craft_mid, ent, &d, CMID_CLS_ASM, mid_stats);
                } else {
                    if (mid_stats) { cmid_record_stats_base(&cmid_stats[CMID_CLS_ASM], &d); cmid_stats[CMID_CLS_ASM].original++; }
                    eol_asm_vcall(ent);
                }
            } else if (mid_pol == CMID_POL_SHADOW) {
                fa_craft_mid_shadow_once(&fa_craft_mid, cur, iter_ptr, ent, CMID_CLS_ASM, eol_asm_vcall, &d);
            } else if (mid_pol == CMID_POL_COUNT) {
                if (mid_stats) { cmid_record_stats_base(&cmid_stats[CMID_CLS_ASM], &d); cmid_stats[CMID_CLS_ASM].original++; }
                eol_asm_vcall(ent);
            } else { /* CMID_POL_DISCARD */
                volatile uint8_t sink = d.accepted;
                (void)sink;
                eol_asm_vcall(ent);
            }
        }
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_assembler_d2(void *s, void **it)  { return eol_assembler_impl(s, it, 0, 0, CMID_POL_OFF, 0); }
static uint32_t fa_eol_assembler_d2w(void *s, void **it) { return eol_assembler_impl(s, it, 0, 1, CMID_POL_OFF, 0); }
static uint32_t fa_eol_assembler_d3(void *s, void **it)  { return eol_assembler_impl(s, it, 1, 0, CMID_POL_OFF, 0); }

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif
static uint32_t fa_eol_assembler_d2_cmid_live(void *s, void **it)    { return eol_assembler_impl(s, it, 0, 0, CMID_POL_LIVE, 0); }
static uint32_t fa_eol_assembler_d2_cmid_live_st(void *s, void **it) { return eol_assembler_impl(s, it, 0, 0, CMID_POL_LIVE, 1); }
static uint32_t fa_eol_assembler_d2_cmid_shadow(void *s, void **it)  { return eol_assembler_impl(s, it, 0, 0, CMID_POL_SHADOW, 1); }
static uint32_t fa_eol_assembler_d2_cmid_count(void *s, void **it)   { return eol_assembler_impl(s, it, 0, 0, CMID_POL_COUNT, 1); }
static uint32_t fa_eol_assembler_d2_cmid_wrap(void *s, void **it)    { return eol_assembler_impl(s, it, 0, 0, CMID_POL_WRAP, 0); }
static uint32_t fa_eol_assembler_d2_cmid_disc(void *s, void **it)    { return eol_assembler_impl(s, it, 0, 0, CMID_POL_DISCARD, 0); }
#if defined(__clang__)
#pragma STDC FP_CONTRACT DEFAULT
#elif defined(__GNUC__)
#pragma GCC pop_options
#endif

// ----------------------------------------------------------------------------
// 3. Furnace (node_off = 0xb8, CraftingMachine::update)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_furnace_impl(
    void *sent, void **iter_ptr, int deep, int use_w, int mid_pol, int mid_stats) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.crafting_upd;
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_FURNACE, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            if (!deep) {
                eol_pf_es(*(const uint8_t *const *)(e1 + 0x1f0));
                __builtin_prefetch(*(const void *const *)(e1 + 0x150), 0, 3);
                __builtin_prefetch(*(const void *const *)(e1 + 0x178), 0, 3);
                __builtin_prefetch(*(const void *const *)(e1 + 0x2f0), 0, 3);
                if (n2 != sent) {
                    const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                    __builtin_prefetch(e2 + 0x000, 0, 3);
                    __builtin_prefetch(e2 + 0x040, 0, 3);
                    __builtin_prefetch(e2 + 0x0c0, 0, 3);
                    __builtin_prefetch(e2 + 0x140, 0, 3);
                    eol_pf_w(e2 + 0x1c0, use_w);
                    eol_pf_w(e2 + 0x200, use_w);
                    eol_pf_w(e2 + 0x240, use_w);
                    eol_pf_w(e2 + 0x280, use_w);
                    __builtin_prefetch(e2 + 0x2c0, 0, 3);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) __builtin_prefetch(n3, 0, 3);
                } else {
                    __builtin_prefetch(e1 + 0x000, 0, 3);
                    __builtin_prefetch(e1 + 0x140, 0, 3);
                    eol_pf_w(e1 + 0x240, use_w);
                }
            } else {
                const uint8_t *ec = (n2 != sent) ? ((const uint8_t *)n2 - 0xb8) : e1;
                eol_pf_es(*(const uint8_t *const *)(ec + 0x1f0));
                __builtin_prefetch(*(const void *const *)(ec + 0x150), 0, 3);
                __builtin_prefetch(*(const void *const *)(ec + 0x178), 0, 3);
                __builtin_prefetch(*(const void *const *)(ec + 0x2f0), 0, 3);
                if (n2 != sent) {
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) {
                        const uint8_t *e3 = (const uint8_t *)n3 - 0xb8;
                        __builtin_prefetch(e3 + 0x000, 0, 3);
                        __builtin_prefetch(e3 + 0x040, 0, 3);
                        __builtin_prefetch(e3 + 0x0c0, 0, 3);
                        __builtin_prefetch(e3 + 0x140, 0, 3);
                        __builtin_prefetch(e3 + 0x1c0, 0, 3);
                        __builtin_prefetch(e3 + 0x200, 0, 3);
                        __builtin_prefetch(e3 + 0x240, 0, 3);
                        __builtin_prefetch(e3 + 0x280, 0, 3);
                        __builtin_prefetch(e3 + 0x2c0, 0, 3);
                        void *n4 = *(void *const *)n3;
                        if (n4 != sent) __builtin_prefetch(n4, 0, 3);
                    }
                }
            }
        }
        uint8_t *ent = (uint8_t *)cur - 0xb8;
        if (mid_pol == CMID_POL_OFF || mid_pol == CMID_POL_WRAP) {
            upd(ent);
        } else {
            FaCraftMidDecision d;
            fa_craft_mid_inspect(&fa_craft_mid, ent, CMID_CLS_FUR, &d);
            if (mid_pol == CMID_POL_LIVE) {
                if (d.accepted) {
                    if (mid_stats) { cmid_record_stats_base(&cmid_stats[CMID_CLS_FUR], &d); cmid_stats[CMID_CLS_FUR].committed++; }
                    fa_craft_mid_commit(&fa_craft_mid, ent, &d, CMID_CLS_FUR, mid_stats);
                } else {
                    if (mid_stats) { cmid_record_stats_base(&cmid_stats[CMID_CLS_FUR], &d); cmid_stats[CMID_CLS_FUR].original++; }
                    upd(ent);
                }
            } else if (mid_pol == CMID_POL_SHADOW) {
                fa_craft_mid_shadow_once(&fa_craft_mid, cur, iter_ptr, ent, CMID_CLS_FUR, upd, &d);
            } else if (mid_pol == CMID_POL_COUNT) {
                if (mid_stats) { cmid_record_stats_base(&cmid_stats[CMID_CLS_FUR], &d); cmid_stats[CMID_CLS_FUR].original++; }
                upd(ent);
            } else { /* CMID_POL_DISCARD */
                volatile uint8_t sink = d.accepted;
                (void)sink;
                upd(ent);
            }
        }
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_furnace_d2(void *s, void **it)  { return eol_furnace_impl(s, it, 0, 0, CMID_POL_OFF, 0); }
static uint32_t fa_eol_furnace_d2w(void *s, void **it) { return eol_furnace_impl(s, it, 0, 1, CMID_POL_OFF, 0); }
static uint32_t fa_eol_furnace_d3(void *s, void **it)  { return eol_furnace_impl(s, it, 1, 0, CMID_POL_OFF, 0); }

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif
static uint32_t fa_eol_furnace_d2_cmid_live(void *s, void **it)    { return eol_furnace_impl(s, it, 0, 0, CMID_POL_LIVE, 0); }
static uint32_t fa_eol_furnace_d2_cmid_live_st(void *s, void **it) { return eol_furnace_impl(s, it, 0, 0, CMID_POL_LIVE, 1); }
static uint32_t fa_eol_furnace_d2_cmid_shadow(void *s, void **it)  { return eol_furnace_impl(s, it, 0, 0, CMID_POL_SHADOW, 1); }
static uint32_t fa_eol_furnace_d2_cmid_count(void *s, void **it)   { return eol_furnace_impl(s, it, 0, 0, CMID_POL_COUNT, 1); }
static uint32_t fa_eol_furnace_d2_cmid_wrap(void *s, void **it)    { return eol_furnace_impl(s, it, 0, 0, CMID_POL_WRAP, 0); }
static uint32_t fa_eol_furnace_d2_cmid_disc(void *s, void **it)    { return eol_furnace_impl(s, it, 0, 0, CMID_POL_DISCARD, 0); }
#if defined(__clang__)
#pragma STDC FP_CONTRACT DEFAULT
#elif defined(__GNUC__)
#pragma GCC pop_options
#endif

// ----------------------------------------------------------------------------
// 4. Lab (node_off = 0xb8, Lab::performResearch + conditional deactivate + ES update)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void eol_lab_update(void *cur) {
    uint8_t *ent = (uint8_t *)cur - 0xb8;
    uint8_t st = ((eol_lab_perf_fn)fa_eol_syms.lab_perf)(ent);
    ((uint8_t *)cur)[0x4c] = st;
    if (st >= 2U) ((eol_ent_deact_fn)fa_eol_syms.ent_deact)((uint8_t *)cur - 8, ent);
    uint8_t *es = *(uint8_t *const *)((uint8_t *)cur + 0xe8);
    if ((es[0x10] & 0xfbU) == 0U) {
        void *surf = *(void *const *)((uint8_t *)cur - 0x40);
        const uintptr_t *vt = *(const uintptr_t *const *)es;
        ((eol_es_upd_fn)vt[0x78 / 8])(es, surf, ent, 1, 0);
    }
}

static inline __attribute__((always_inline)) uint32_t eol_lab_impl(void *sent, void **iter_ptr, int deep, int use_w) {
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_LAB, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            if (!deep) {
                eol_pf_es(*(const uint8_t *const *)(e1 + 0x1a0));
                __builtin_prefetch(*(const void *const *)(e1 + 0x108), 0, 3);
                __builtin_prefetch(*(const void *const *)(e1 + 0x128), 0, 3);
                if (n2 != sent) {
                    const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                    __builtin_prefetch(e2 + 0x0c0, 0, 3);
                    eol_pf_w(e2 + 0x100, use_w);
                    __builtin_prefetch(e2 + 0x140, 0, 3);
                    eol_pf_w(e2 + 0x180, use_w);
                    __builtin_prefetch(e2 + 0x1c0, 0, 3);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) __builtin_prefetch(n3, 0, 3);
                } else {
                    __builtin_prefetch(e1 + 0x0c0, 0, 3);
                    eol_pf_w(e1 + 0x100, use_w);
                    eol_pf_w(e1 + 0x180, use_w);
                }
            } else {
                const uint8_t *ec = (n2 != sent) ? ((const uint8_t *)n2 - 0xb8) : e1;
                eol_pf_es(*(const uint8_t *const *)(ec + 0x1a0));
                __builtin_prefetch(*(const void *const *)(ec + 0x108), 0, 3);
                __builtin_prefetch(*(const void *const *)(ec + 0x128), 0, 3);
                if (n2 != sent) {
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) {
                        const uint8_t *e3 = (const uint8_t *)n3 - 0xb8;
                        __builtin_prefetch(e3 + 0x0c0, 0, 3);
                        __builtin_prefetch(e3 + 0x100, 0, 3);
                        __builtin_prefetch(e3 + 0x140, 0, 3);
                        __builtin_prefetch(e3 + 0x180, 0, 3);
                        __builtin_prefetch(e3 + 0x1c0, 0, 3);
                        void *n4 = *(void *const *)n3;
                        if (n4 != sent) __builtin_prefetch(n4, 0, 3);
                    }
                }
            }
        }
        eol_lab_update(cur);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_lab_d2(void *s, void **it)  { return eol_lab_impl(s, it, 0, 0); }
static uint32_t fa_eol_lab_d2w(void *s, void **it) { return eol_lab_impl(s, it, 0, 1); }
static uint32_t fa_eol_lab_d3(void *s, void **it)  { return eol_lab_impl(s, it, 1, 0); }

// ----------------------------------------------------------------------------
// 5. Asteroid (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_asteroid_impl(void *sent, void **iter_ptr, int deep, int use_w) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.asteroid_upd;
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_ASTEROID, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                void *n3 = *(void *const *)n2;
                if (!deep) {
                    const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                    eol_pf_w(e2 + 0x040, use_w);
                    __builtin_prefetch(e2 + 0x080, 0, 3);
                    eol_pf_w(e2 + 0x0c0, use_w);
                    if (n3 != sent) {
                        const uint8_t *e3 = (const uint8_t *)n3 - 0xb8;
                        __builtin_prefetch(n3, 0, 3);
                        __builtin_prefetch(e3 + 0x040, 0, 3);
                        __builtin_prefetch(e3 + 0x0c0, 0, 3);
                        void *n4 = *(void *const *)n3;
                        if (n4 != sent) __builtin_prefetch(n4, 0, 3);
                    }
                } else if (n3 != sent) {
                    const uint8_t *e3 = (const uint8_t *)n3 - 0xb8;
                    __builtin_prefetch(e3 + 0x040, 0, 3);
                    __builtin_prefetch(e3 + 0x080, 0, 3);
                    __builtin_prefetch(e3 + 0x0c0, 0, 3);
                    void *n4 = *(void *const *)n3;
                    if (n4 != sent) {
                        const uint8_t *e4 = (const uint8_t *)n4 - 0xb8;
                        __builtin_prefetch(n4, 0, 3);
                        __builtin_prefetch(e4 + 0x040, 0, 3);
                        __builtin_prefetch(e4 + 0x0c0, 0, 3);
                        void *n5 = *(void *const *)n4;
                        if (n5 != sent) __builtin_prefetch(n5, 0, 3);
                    }
                }
            } else {
                const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
                eol_pf_w(e1 + 0x040, use_w);
                eol_pf_w(e1 + 0x0c0, use_w);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_asteroid_d2(void *s, void **it)  { return eol_asteroid_impl(s, it, 0, 0); }
static uint32_t fa_eol_asteroid_d2w(void *s, void **it) { return eol_asteroid_impl(s, it, 0, 1); }
static uint32_t fa_eol_asteroid_d3(void *s, void **it)  { return eol_asteroid_impl(s, it, 1, 0); }

// ----------------------------------------------------------------------------
// 6. Projectile (node_off = 0x88, NOT 0xb8!)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_projectile_impl(void *sent, void **iter_ptr, int deep, int use_w) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.projectile_upd;
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_PROJECTILE, 0x88U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                void *n3 = *(void *const *)n2;
                if (!deep) {
                    const uint8_t *e2 = (const uint8_t *)n2 - 0x88;
                    eol_pf_w(e2 + 0x040, use_w);
                    eol_pf_w(e2 + 0x140, use_w);
                    eol_pf_w(e2 + 0x1c0, use_w);
                    __builtin_prefetch(e2 + 0x200, 0, 3);
                    if (n3 != sent) __builtin_prefetch(n3, 0, 3);
                } else if (n3 != sent) {
                    const uint8_t *e3 = (const uint8_t *)n3 - 0x88;
                    __builtin_prefetch(e3 + 0x040, 0, 3);
                    __builtin_prefetch(e3 + 0x140, 0, 3);
                    __builtin_prefetch(e3 + 0x1c0, 0, 3);
                    __builtin_prefetch(e3 + 0x200, 0, 3);
                    void *n4 = *(void *const *)n3;
                    if (n4 != sent) __builtin_prefetch(n4, 0, 3);
                }
            } else {
                const uint8_t *e1 = (const uint8_t *)n1 - 0x88;
                eol_pf_w(e1 + 0x040, use_w);
                eol_pf_w(e1 + 0x140, use_w);
                eol_pf_w(e1 + 0x1c0, use_w);
            }
        }
        upd((uint8_t *)cur - 0x88);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_projectile_d2(void *s, void **it)  { return eol_projectile_impl(s, it, 0, 0); }
static uint32_t fa_eol_projectile_d2w(void *s, void **it) { return eol_projectile_impl(s, it, 0, 1); }
static uint32_t fa_eol_projectile_d3(void *s, void **it)  { return eol_projectile_impl(s, it, 1, 0); }

// ----------------------------------------------------------------------------
// 7. AsteroidCollector (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_acoll_impl(void *sent, void **iter_ptr, int deep, int use_w) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.acoll_upd;
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_ACOLL, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            if (!deep) {
                eol_pf_es(*(const uint8_t *const *)(e1 + 0x140));
                __builtin_prefetch(*(const void *const *)(e1 + 0x128), 0, 3);
                __builtin_prefetch(*(const void *const *)(e1 + 0x148), 0, 3);
                eol_pf_cb(*(const uint8_t *const *)(e1 + 0x160));
                __builtin_prefetch(*(const void *const *)(e1 + 0x168), 0, 3);
                __builtin_prefetch(*(const void *const *)(e1 + 0x198), 0, 3);
                if (n2 != sent) {
                    const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                    __builtin_prefetch(e2 + 0x040, 0, 3);
                    __builtin_prefetch(e2 + 0x080, 0, 3);
                    __builtin_prefetch(e2 + 0x0c0, 0, 3);
                    __builtin_prefetch(e2 + 0x100, 0, 3);
                    eol_pf_w(e2 + 0x140, use_w);
                    eol_pf_w(e2 + 0x180, use_w);
                    __builtin_prefetch(e2 + 0x1c0, 0, 3);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) __builtin_prefetch(n3, 0, 3);
                } else {
                    __builtin_prefetch(e1 + 0x040, 0, 3);
                    eol_pf_w(e1 + 0x140, use_w);
                }
            } else {
                const uint8_t *ec = (n2 != sent) ? ((const uint8_t *)n2 - 0xb8) : e1;
                eol_pf_es(*(const uint8_t *const *)(ec + 0x140));
                __builtin_prefetch(*(const void *const *)(ec + 0x128), 0, 3);
                __builtin_prefetch(*(const void *const *)(ec + 0x148), 0, 3);
                eol_pf_cb(*(const uint8_t *const *)(ec + 0x160));
                __builtin_prefetch(*(const void *const *)(ec + 0x168), 0, 3);
                __builtin_prefetch(*(const void *const *)(ec + 0x198), 0, 3);
                if (n2 != sent) {
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) {
                        const uint8_t *e3 = (const uint8_t *)n3 - 0xb8;
                        __builtin_prefetch(e3 + 0x040, 0, 3);
                        __builtin_prefetch(e3 + 0x080, 0, 3);
                        __builtin_prefetch(e3 + 0x0c0, 0, 3);
                        __builtin_prefetch(e3 + 0x100, 0, 3);
                        __builtin_prefetch(e3 + 0x140, 0, 3);
                        __builtin_prefetch(e3 + 0x180, 0, 3);
                        __builtin_prefetch(e3 + 0x1c0, 0, 3);
                        void *n4 = *(void *const *)n3;
                        if (n4 != sent) __builtin_prefetch(n4, 0, 3);
                    }
                }
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_acoll_d2(void *s, void **it)  { return eol_acoll_impl(s, it, 0, 0); }
static uint32_t fa_eol_acoll_d2w(void *s, void **it) { return eol_acoll_impl(s, it, 0, 1); }
static uint32_t fa_eol_acoll_d3(void *s, void **it)  { return eol_acoll_impl(s, it, 1, 0); }

// ----------------------------------------------------------------------------
// 8. Radar (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_radar_impl(void *sent, void **iter_ptr, int deep, int use_w) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.radar_upd;
    if (__builtin_expect(cfg_eol_sort > 0, 0)) eol_sort_maybe(sent, EOL_IDX_RADAR, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            if (!deep) {
                eol_pf_es(*(const uint8_t *const *)(e1 + 0xd8));
                eol_pf_cb(*(const uint8_t *const *)(e1 + 0x150));
                if (n2 != sent) {
                    const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                    __builtin_prefetch(e2 + 0x040, 0, 3);
                    eol_pf_w(e2 + 0x0c0, use_w);
                    __builtin_prefetch(e2 + 0x100, 0, 3);
                    eol_pf_w(e2 + 0x140, use_w);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) __builtin_prefetch(n3, 0, 3);
                } else {
                    __builtin_prefetch(e1 + 0x040, 0, 3);
                    eol_pf_w(e1 + 0x0c0, use_w);
                }
            } else {
                const uint8_t *ec = (n2 != sent) ? ((const uint8_t *)n2 - 0xb8) : e1;
                eol_pf_es(*(const uint8_t *const *)(ec + 0xd8));
                eol_pf_cb(*(const uint8_t *const *)(ec + 0x150));
                if (n2 != sent) {
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) {
                        const uint8_t *e3 = (const uint8_t *)n3 - 0xb8;
                        __builtin_prefetch(e3 + 0x040, 0, 3);
                        __builtin_prefetch(e3 + 0x0c0, 0, 3);
                        __builtin_prefetch(e3 + 0x100, 0, 3);
                        __builtin_prefetch(e3 + 0x140, 0, 3);
                        void *n4 = *(void *const *)n3;
                        if (n4 != sent) __builtin_prefetch(n4, 0, 3);
                    }
                }
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_radar_d2(void *s, void **it)  { return eol_radar_impl(s, it, 0, 0); }
static uint32_t fa_eol_radar_d2w(void *s, void **it) { return eol_radar_impl(s, it, 0, 1); }
static uint32_t fa_eol_radar_d3(void *s, void **it)  { return eol_radar_impl(s, it, 1, 0); }

// ----------------------------------------------------------------------------
// 9. MiningDrill (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_mining_impl(void *sent, void **iter_ptr, int use_w) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.mining_upd;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x2e0));
            __builtin_prefetch(*(const void *const *)(e1 + 0x190), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x1e0), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x3e0), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x168), 0, 3);
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x080, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x180, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                eol_pf_w(e2 + 0x240, use_w);
                __builtin_prefetch(e2 + 0x2c0, 0, 3);
                __builtin_prefetch(e2 + 0x340, 0, 3);
                __builtin_prefetch(e2 + 0x3c0, 0, 3);
                __builtin_prefetch(e2 + 0x440, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                eol_pf_w(e1 + 0x240, use_w);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_mining_d2(void *s, void **it)  { return eol_mining_impl(s, it, 0); }
static uint32_t fa_eol_mining_d2w(void *s, void **it) { return eol_mining_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 10. ConstructionRobot (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_crobot_impl(void *sent, void **iter_ptr, int use_w) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.crobot_upd;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            __builtin_prefetch(*(const void *const *)(e1 + 0x198), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x1c8), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x340), 0, 3);
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                eol_pf_w(e2 + 0x180, use_w);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                eol_pf_w(e2 + 0x200, use_w);
                __builtin_prefetch(e2 + 0x340, 0, 3);
                __builtin_prefetch(e2 + 0x3c0, 0, 3);
                __builtin_prefetch(e2 + 0x400, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                eol_pf_w(e1 + 0x180, use_w);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_crobot_d2(void *s, void **it)  { return eol_crobot_impl(s, it, 0); }
static uint32_t fa_eol_crobot_d2w(void *s, void **it) { return eol_crobot_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 11. Roboport (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_roboport_impl(void *sent, void **iter_ptr, int use_w) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.roboport_upd;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x0d8));
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x1e0));
            __builtin_prefetch(*(const void *const *)(e1 + 0x378), 0, 3);
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x000, 0, 3);
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x080, 0, 3);
                eol_pf_w(e2 + 0x0c0, use_w);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                __builtin_prefetch(e2 + 0x200, 0, 3);
                __builtin_prefetch(e2 + 0x340, 0, 3);
                eol_pf_w(e2 + 0x380, use_w);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                eol_pf_w(e1 + 0x0c0, use_w);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_roboport_d2(void *s, void **it)  { return eol_roboport_impl(s, it, 0); }
static uint32_t fa_eol_roboport_d2w(void *s, void **it) { return eol_roboport_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 12. Loader (node_off = 0x138, NOT 0xb8!)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_loader_impl(void *sent, void **iter_ptr, int use_w) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.loader_upd;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0x138;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x1d8));
            __builtin_prefetch(*(const void *const *)(e1 + 0x200), 0, 3);
            const uint8_t *cb = *(const uint8_t *const *)(e1 + 0x248);
            if (cb) {
                __builtin_prefetch(cb + 0x080, 0, 3);
                __builtin_prefetch(cb + 0x1c0, 0, 3);
                __builtin_prefetch(cb + 0x200, 0, 3);
            }
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0x138;
                __builtin_prefetch(e2 + 0x000, 0, 3);
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x100, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x180, 0, 3);
                eol_pf_w(e2 + 0x1c0, use_w);
                __builtin_prefetch(e2 + 0x200, 0, 3);
                __builtin_prefetch(e2 + 0x240, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                eol_pf_w(e1 + 0x1c0, use_w);
            }
        }
        upd((uint8_t *)cur - 0x138);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_loader_d2(void *s, void **it)  { return eol_loader_impl(s, it, 0); }
static uint32_t fa_eol_loader_d2w(void *s, void **it) { return eol_loader_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 13. Thruster (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_thruster_impl(void *sent, void **iter_ptr, int use_w) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.thruster_upd;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            __builtin_prefetch(*(const void *const *)(e1 + 0x180), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x288), 0, 3);
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x180, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                __builtin_prefetch(e2 + 0x280, 0, 3);
                eol_pf_w(e2 + 0x2c0, use_w);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                eol_pf_w(e1 + 0x2c0, use_w);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_thruster_d2(void *s, void **it)  { return eol_thruster_impl(s, it, 0); }
static uint32_t fa_eol_thruster_d2w(void *s, void **it) { return eol_thruster_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 14. RocketSilo (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_silo_impl(void *sent, void **iter_ptr, int use_w) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.silo_upd;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x1f0));
            __builtin_prefetch(*(const void *const *)(e1 + 0x150), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x178), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x2b8), 0, 3);
            const uint8_t *r = *(const uint8_t *const *)(e1 + 0x350);
            if (r) {
                __builtin_prefetch(r + 0x00, 0, 3);
                __builtin_prefetch(r + 0xc0, 0, 3);
            }
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x000, 0, 3);
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                __builtin_prefetch(e2 + 0x280, 0, 3);
                eol_pf_w(e2 + 0x300, use_w);
                __builtin_prefetch(e2 + 0x340, 0, 3);
                eol_pf_w(e2 + 0x4c0, use_w);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                eol_pf_w(e1 + 0x300, use_w);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_silo_d2(void *s, void **it)  { return eol_silo_impl(s, it, 0); }
static uint32_t fa_eol_silo_d2w(void *s, void **it) { return eol_silo_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 15. FluidTurret (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_fturret_impl(void *sent, void **iter_ptr, int use_w) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.fturret_upd;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            __builtin_prefetch(*(const void *const *)(e1 + 0x2b0), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x188), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x1b8), 0, 3);
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x080, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x180, 0, 3);
                __builtin_prefetch(e2 + 0x280, 0, 3);
                eol_pf_w(e2 + 0x300, use_w);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                eol_pf_w(e1 + 0x300, use_w);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_fturret_d2(void *s, void **it)  { return eol_fturret_impl(s, it, 0); }
static uint32_t fa_eol_fturret_d2w(void *s, void **it) { return eol_fturret_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 16. Pump (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_pump_impl(void *sent, void **iter_ptr, int use_w) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.pump_upd;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x1f8));
            eol_pf_cb(*(const uint8_t *const *)(e1 + 0x208));
            __builtin_prefetch(*(const void *const *)(e1 + 0x198), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x258), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x308), 0, 3);
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x080, 0, 3);
                __builtin_prefetch(e2 + 0x180, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                __builtin_prefetch(e2 + 0x200, 0, 3);
                __builtin_prefetch(e2 + 0x240, 0, 3);
                __builtin_prefetch(e2 + 0x2c0, 0, 3);
                __builtin_prefetch(e2 + 0x300, 0, 3);
                eol_pf_w(e2 + 0x340, use_w);
                eol_pf_w(e2 + 0x380, use_w);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                eol_pf_w(e1 + 0x340, use_w);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_pump_d2(void *s, void **it)  { return eol_pump_impl(s, it, 0); }
static uint32_t fa_eol_pump_d2w(void *s, void **it) { return eol_pump_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 17. Turret (node_off = 0xb8, vcall vt[0x1290 / 8], body strictly < 0x240)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_turret_impl(void *sent, void **iter_ptr, int use_w) {
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            const uint8_t *t = *(const uint8_t *const *)(e1 + 0x188);
            if (t) {
                __builtin_prefetch(t + 0x00, 0, 3);
                __builtin_prefetch(t + 0x40, 0, 3);
            }
            __builtin_prefetch(*(const void *const *)(e1 + 0x1b8), 0, 3);
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x000, 0, 3);
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x080, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                eol_pf_w(e2 + 0x180, use_w);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                eol_pf_w(e1 + 0x180, use_w);
            }
        }
        uint8_t *ent = (uint8_t *)cur - 0xb8;
        const uintptr_t *vt = *(const uintptr_t *const *)ent;
        ((eol_ent_upd_fn)vt[0x1290 / 8])(ent);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_turret_d2(void *s, void **it)  { return eol_turret_impl(s, it, 0); }
static uint32_t fa_eol_turret_d2w(void *s, void **it) { return eol_turret_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 18. LogisticRobot (node_off = 0xb8, EOL_KIND_LOGI, 4 calls + flag_off byte)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_lrobot_impl(void *sent, void **iter_ptr, int use_w) {
    eol_ent_upd_fn       move   = (eol_ent_upd_fn)fa_eol_syms.robot_move;
    eol_lrobot_orders_fn orders = (eol_lrobot_orders_fn)fa_eol_syms.lrobot_orders;
    eol_ent_upd_fn       work   = (eol_ent_upd_fn)fa_eol_syms.lrobot_work;
    eol_ent_upd_fn       charge = (eol_ent_upd_fn)fa_eol_syms.robot_charge;
    uint32_t foff = eol_lrobot_flag_off;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            __builtin_prefetch(*(const void *const *)(e1 + 0x198), 0, 3);
            const uint8_t *st = *(const uint8_t *const *)(e1 + 0x1c8);
            if (st) {
                __builtin_prefetch(st + 0x00, 0, 3);
                __builtin_prefetch(st + 0x40, 0, 3);
            }
            __builtin_prefetch(*(const void *const *)(e1 + 0x340), 0, 3);
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x000, 0, 3);
                __builtin_prefetch(e2 + 0x040, 0, 3);
                eol_pf_w(e2 + 0x0c0, use_w);
                eol_pf_w(e2 + 0x180, use_w);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                __builtin_prefetch(e2 + 0x200, 0, 3);
                __builtin_prefetch(e2 + 0x340, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                eol_pf_w(e1 + 0x180, use_w);
            }
        }
        uint8_t *ent = (uint8_t *)cur - 0xb8;
        ((uint8_t *)cur)[foff] = 1U;
        move(ent);
        if (orders(ent)) work(ent);
        charge(ent);
        ((uint8_t *)cur)[foff] = 0U;
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_lrobot_d2(void *s, void **it)  { return eol_lrobot_impl(s, it, 0); }
static uint32_t fa_eol_lrobot_d2w(void *s, void **it) { return eol_lrobot_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 19. AgriculturalTower (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_agritower_impl(void *sent, void **iter_ptr, int use_w) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.agritower_upd;
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            eol_pf_es(*(const uint8_t *const *)(e1 + 0x0e0));
            __builtin_prefetch(*(const void *const *)(e1 + 0x248), 0, 3);
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x000, 0, 3);
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x100, 0, 3);
                __builtin_prefetch(e2 + 0x240, 0, 3);
                eol_pf_w(e2 + 0x280, use_w);
                eol_pf_w(e2 + 0x300, use_w);
                eol_pf_w(e2 + 0x340, use_w);
                eol_pf_w(e2 + 0x380, use_w);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                eol_pf_w(e1 + 0x280, use_w);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_agritower_d2(void *s, void **it)  { return eol_agritower_impl(s, it, 0); }
static uint32_t fa_eol_agritower_d2w(void *s, void **it) { return eol_agritower_impl(s, it, 1); }

static int install_eol_one_bridge(const FaEolBridge *b, void *c_loop_fn) {
    if (!b || !b->valid || !c_loop_fn) return 0;
    if (!eol_opt_tramp_page) {
        void *tp = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tp == MAP_FAILED) return 0;
        eol_opt_tramp_page = (uint8_t *)tp;
        eol_opt_tramp_off = 0;
    }
    if (eol_opt_tramp_off + 64U > 4096U) return 0;
    uint8_t *br = eol_opt_tramp_page + eol_opt_tramp_off;
    eol_opt_tramp_off += 64U;

    size_t o = 0;
    if (b->kind == EOL_KIND_LAB) {
        // mov %r15,%rdi; mov %rbx,%rsi; movabs fn,%rax; call *%rax; mov %eax,%r12d; jmp exit
        br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xff;
        br[o++] = 0x48; br[o++] = 0x89; br[o++] = 0xde;
        br[o++] = 0x48; br[o++] = 0xb8;
        uintptr_t fn = (uintptr_t)c_loop_fn;
        memcpy(br + o, &fn, 8); o += 8;
        br[o++] = 0xff; br[o++] = 0xd0;
        br[o++] = 0x41; br[o++] = 0x89; br[o++] = 0xc4;
    } else if (b->kind == EOL_KIND_LOGI) {
        // mov %rcx,%rdi; mov %rbx,%rsi; movabs fn,%rax; call *%rax; mov %eax,%r15d; jmp exit
        br[o++] = 0x48; br[o++] = 0x89; br[o++] = 0xcf;
        br[o++] = 0x48; br[o++] = 0x89; br[o++] = 0xde;
        br[o++] = 0x48; br[o++] = 0xb8;
        uintptr_t fn = (uintptr_t)c_loop_fn;
        memcpy(br + o, &fn, 8); o += 8;
        br[o++] = 0xff; br[o++] = 0xd0;
        br[o++] = 0x41; br[o++] = 0x89; br[o++] = 0xc7;
    } else {
        // mov %r14,%rdi; mov %rbx,%rsi; movabs fn,%rax; call *%rax; mov %eax,%r15d; jmp exit
        br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xf7;
        br[o++] = 0x48; br[o++] = 0x89; br[o++] = 0xde;
        br[o++] = 0x48; br[o++] = 0xb8;
        uintptr_t fn = (uintptr_t)c_loop_fn;
        memcpy(br + o, &fn, 8); o += 8;
        br[o++] = 0xff; br[o++] = 0xd0;
        br[o++] = 0x41; br[o++] = 0x89; br[o++] = 0xc7;
    }
    uint8_t back[14] = { 0xff, 0x25, 0, 0, 0, 0 };
    memcpy(back + 6, &b->exit_addr, 8);
    memcpy(br + o, back, 14); o += 14;
    __builtin___clear_cache((char *)br, (char *)(br + o));

    uintptr_t entry = b->entry_addr;
    uintptr_t pg = entry & ~4095ULL;
    size_t mlen = ((entry + 14ULL) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    fa_hook_expect(entry, 14U, FA_HOOK_PATCH);
    if (b->exit_addr > entry) fa_hook_skips(entry, b->exit_addr - entry);
    if (!fa_hook_unprotect(entry, (void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
    uint8_t stub[14] = { 0xff, 0x25, 0, 0, 0, 0 };
    uintptr_t dst = (uintptr_t)br;
    memcpy(stub + 6, &dst, 8);
    memcpy((void *)entry, stub, 14);
    __builtin___clear_cache((char *)entry, (char *)(entry + 14));
    mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
    return 1;
}

static void install_eol_opt_detours(void) {
    if (!cfg_target_proc || cfg_eol_opt <= 0 || !fa_eol.valid || !fa_eol.addr) return;
    FaEolBridge br[EOL_NUM_BRIDGES];
    if (fa_eol_find_bridges((const uint8_t *)fa_eol.addr, fa_eol.func_len,
                            fa_eol.addr, &fa_eol_syms, br) <= 0) {
        return;
    }
    if (br[EOL_IDX_LROBOT].valid && br[EOL_IDX_LROBOT].flag_off != 0U) {
        eol_lrobot_flag_off = br[EOL_IDX_LROBOT].flag_off;
    }
    uint32_t def_mask = 0x000ffU;
    if (cfg_eol_opt == 1)      def_mask = 0x0003fU;
    else if (cfg_eol_opt == 4) def_mask = 0x0ffffU;
    else if (cfg_eol_opt >= 5) def_mask = 0x7ffffU;
    uint32_t mask = (cfg_eol_mask > 0U) ? cfg_eol_mask : def_mask;
    const uint32_t pred_mask = eol_pred_mask();
    mask |= pred_mask;
    int deep  = (cfg_eol_opt == 3);
    int use_w = (cfg_eol_opt == 6 && fa_has_prefetchw()) ? 1 : 0;

    void *fns_d2[EOL_NUM_BRIDGES] = {
        (void *)&fa_eol_inserter_d2,
        (void *)&fa_eol_assembler_d2,
        (void *)&fa_eol_furnace_d2,
        (void *)&fa_eol_lab_d2,
        (void *)&fa_eol_asteroid_d2,
        (void *)&fa_eol_projectile_d2,
        (void *)&fa_eol_acoll_d2,
        (void *)&fa_eol_radar_d2,
        (void *)&fa_eol_mining_d2,
        (void *)&fa_eol_crobot_d2,
        (void *)&fa_eol_roboport_d2,
        (void *)&fa_eol_loader_d2,
        (void *)&fa_eol_thruster_d2,
        (void *)&fa_eol_silo_d2,
        (void *)&fa_eol_fturret_d2,
        (void *)&fa_eol_pump_d2,
        (void *)&fa_eol_turret_d2,
        (void *)&fa_eol_lrobot_d2,
        (void *)&fa_eol_agritower_d2
    };
    void *fns_d2w[EOL_NUM_BRIDGES] = {
        (void *)&fa_eol_inserter_d2w,
        (void *)&fa_eol_assembler_d2w,
        (void *)&fa_eol_furnace_d2w,
        (void *)&fa_eol_lab_d2w,
        (void *)&fa_eol_asteroid_d2w,
        (void *)&fa_eol_projectile_d2w,
        (void *)&fa_eol_acoll_d2w,
        (void *)&fa_eol_radar_d2w,
        (void *)&fa_eol_mining_d2w,
        (void *)&fa_eol_crobot_d2w,
        (void *)&fa_eol_roboport_d2w,
        (void *)&fa_eol_loader_d2w,
        (void *)&fa_eol_thruster_d2w,
        (void *)&fa_eol_silo_d2w,
        (void *)&fa_eol_fturret_d2w,
        (void *)&fa_eol_pump_d2w,
        (void *)&fa_eol_turret_d2w,
        (void *)&fa_eol_lrobot_d2w,
        (void *)&fa_eol_agritower_d2w
    };
    void *fns_d3[EOL_NUM_BRIDGES] = {
        (void *)&fa_eol_inserter_d3,
        (void *)&fa_eol_assembler_d3,
        (void *)&fa_eol_furnace_d3,
        (void *)&fa_eol_lab_d3,
        (void *)&fa_eol_asteroid_d3,
        (void *)&fa_eol_projectile_d3,
        (void *)&fa_eol_acoll_d3,
        (void *)&fa_eol_radar_d3,
        (void *)&fa_eol_mining_d2,
        (void *)&fa_eol_crobot_d2,
        (void *)&fa_eol_roboport_d2,
        (void *)&fa_eol_loader_d2,
        (void *)&fa_eol_thruster_d2,
        (void *)&fa_eol_silo_d2,
        (void *)&fa_eol_fturret_d2,
        (void *)&fa_eol_pump_d2,
        (void *)&fa_eol_turret_d2,
        (void *)&fa_eol_lrobot_d2,
        (void *)&fa_eol_agritower_d2
    };
    int ok = 0;
    fa_hook_independent(); // one loop per entity type
    for (int i = 0; i < EOL_NUM_BRIDGES; i++) {
        if ((mask & (1U << i)) && !br[i].valid) {
            fa_hook_absent("one of the entity loops", "its code was not recognized");
        } else if (mask & (1U << i)) {
            void *fn = deep ? fns_d3[i] : (use_w ? fns_d2w[i] : fns_d2[i]);
            int try_insm = 0;
            if (i == EOL_IDX_INSERTER && !deep && !use_w) {
                if (cfg_eol_dyn > 0 && eol_dyn_init()) {
                    void *dfn = eol_dyn_pick_fn(i);
                    if (dfn) fn = dfn;
                    if (cfg_ins_motion > 0) ins_motion_inactive_reason = 3U;
                } else if (cfg_eol_win > 0) {
                    void *imfn = (cfg_ins_motion > 0) ? eol_win_pick_ins_motion_fn() : NULL;
                    if (imfn) {
                        fn = imfn;
                        eol_win_active = 1;
                        try_insm = 1;
                    } else if (ins_lab_valid && !cfg_ins_motion && cfg_eol_opt == 2 &&
                               (cfg_eol_win == 4 || cfg_eol_win == 5)) {
                        fn = (void *)&fa_eol_inserter_win_lab;
                        eol_win_active = 1;
                    } else {
                        void *wfn = eol_win_pick_fn(i);
                        if (wfn) { fn = wfn; eol_win_active = 1; }
                    }
                } else if (cfg_eol_trace > 0 && eol_trace_init()) {
                    void *tfn = eol_trace_pick_fn(cfg_stats >= 2);
                    if (tfn) fn = tfn;
                    if (cfg_ins_motion > 0) ins_motion_inactive_reason = 3U;
                } else if (cfg_phase_eol_pf && cfg_phase_diag) fn = (void *)&fa_eol_inserter_d2_2a0_diag;
                else if (cfg_phase_eol_pf)              fn = (void *)&fa_eol_inserter_d2_2a0;
                else if (cfg_phase_diag)                fn = (void *)&fa_eol_inserter_d2_diag;
            } else if (!deep && !use_w && cfg_eol_dyn == 5 && eol_dyn_init()) {
                void *dfn = eol_dyn_pick_fn(i);
                if (dfn) fn = dfn;
            } else if (!deep && !use_w && cfg_eol_win > 0 && cfg_eol_dyn == 0) {
                void *wfn = eol_win_pick_fn(i);
                if (wfn) { fn = wfn; eol_win_active = 1; }
            }
            int try_pred = 0;
            if (pred_mask & (1U << i)) {
                void *pfn = eol_pred_pick_fn(i);
                if (pfn) { fn = pfn; try_pred = 1; }
            }
            int try_cmid_cls = -1;
            if ((i == EOL_IDX_ASSEMBLER || i == EOL_IDX_FURNACE) && cfg_craft_mid > 0) {
                int cls = (i == EOL_IDX_ASSEMBLER) ? CMID_CLS_ASM : CMID_CLS_FUR;
                void *expect_d2 = (cls == CMID_CLS_ASM) ? (void *)&fa_eol_assembler_d2
                                                        : (void *)&fa_eol_furnace_d2;
                if (cfg_craft_opt != 0) {
                    craft_mid_inactive_reason = 6U;
                } else if (cfg_craft_mid_mask == 0U) {
                    craft_mid_inactive_reason = 5U;
                } else if (!fa_craft_mid.valid) {
                    craft_mid_inactive_reason = 1U;
                } else if (cfg_eol_opt != 2 || cfg_eol_dyn != 0 ||
                           (cfg_eol_win != 0 && cfg_eol_win != 4) || fn != expect_d2) {
                    craft_mid_inactive_reason = 3U;
                } else if (cfg_craft_mid_mask & (1U << cls)) {
                    const int st = (cfg_stats >= 2);
                    if (cls == CMID_CLS_ASM) {
                        switch (cfg_craft_mid) {
                            case CMID_POL_LIVE:    fn = st ? (void *)&fa_eol_assembler_d2_cmid_live_st : (void *)&fa_eol_assembler_d2_cmid_live; break;
                            case CMID_POL_SHADOW:  fn = (void *)&fa_eol_assembler_d2_cmid_shadow; break;
                            case CMID_POL_COUNT:   fn = (void *)&fa_eol_assembler_d2_cmid_count; break;
                            case CMID_POL_WRAP:    fn = (void *)&fa_eol_assembler_d2_cmid_wrap; break;
                            case CMID_POL_DISCARD: fn = (void *)&fa_eol_assembler_d2_cmid_disc; break;
                            default: break;
                        }
                    } else {
                        switch (cfg_craft_mid) {
                            case CMID_POL_LIVE:    fn = st ? (void *)&fa_eol_furnace_d2_cmid_live_st : (void *)&fa_eol_furnace_d2_cmid_live; break;
                            case CMID_POL_SHADOW:  fn = (void *)&fa_eol_furnace_d2_cmid_shadow; break;
                            case CMID_POL_COUNT:   fn = (void *)&fa_eol_furnace_d2_cmid_count; break;
                            case CMID_POL_WRAP:    fn = (void *)&fa_eol_furnace_d2_cmid_wrap; break;
                            case CMID_POL_DISCARD: fn = (void *)&fa_eol_furnace_d2_cmid_disc; break;
                            default: break;
                        }
                    }
                    if (fn != expect_d2) try_cmid_cls = cls;
                }
            }
            int installed = install_eol_one_bridge(&br[i], fn);
            if (installed && fn == (void *)&fa_eol_inserter_win_lab) ins_lab_active = 1;
            if (try_insm) {
                if (installed) ins_motion_active = 1;
                else           ins_motion_inactive_reason = 4U;
            }
            if (try_cmid_cls >= 0) {
                if (installed) craft_mid_active_mask |= (1U << try_cmid_cls);
                else           craft_mid_inactive_reason = 4U;
            }
            if (try_pred && installed) eol_pred_active++;
            ok += installed;
        }
    }
    eol_opt_count = ok;
}

#ifdef FA_TESTING
int fa_test_find_eol_bridges(const uint8_t *code, size_t len, uintptr_t base,
                             const uintptr_t syms21[21],
                             uintptr_t out_entries[19], uintptr_t out_exits[19],
                             uint32_t *out_lrobot_flag_off) {
    FaEolSyms syms;
    memset(&syms, 0, sizeof(syms));
    syms.inserter_upd   = syms21[0];
    syms.crafting_upd   = syms21[1];
    syms.lab_perf       = syms21[2];
    syms.ent_deact      = syms21[3];
    syms.asteroid_upd   = syms21[4];
    syms.projectile_upd = syms21[5];
    syms.acoll_upd      = syms21[6];
    syms.radar_upd      = syms21[7];
    syms.mining_upd     = syms21[8];
    syms.crobot_upd     = syms21[9];
    syms.roboport_upd   = syms21[10];
    syms.loader_upd     = syms21[11];
    syms.thruster_upd   = syms21[12];
    syms.silo_upd       = syms21[13];
    syms.fturret_upd    = syms21[14];
    syms.pump_upd       = syms21[15];
    syms.agritower_upd  = syms21[16];
    syms.robot_move     = syms21[17];
    syms.lrobot_orders  = syms21[18];
    syms.lrobot_work    = syms21[19];
    syms.robot_charge   = syms21[20];
    FaEolBridge br[EOL_NUM_BRIDGES];
    int n = fa_eol_find_bridges(code, len, base, &syms, br);
    for (int i = 0; i < EOL_NUM_BRIDGES; i++) {
        out_entries[i] = br[i].valid ? br[i].entry_addr : 0;
        out_exits[i]   = br[i].valid ? br[i].exit_addr  : 0;
    }
    if (out_lrobot_flag_off) {
        *out_lrobot_flag_off = br[EOL_IDX_LROBOT].valid ? br[EOL_IDX_LROBOT].flag_off : 0U;
    }
    return n;
}
#endif
