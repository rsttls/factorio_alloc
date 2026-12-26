// ============================================================================
// Auto-Scanned Synchronous Main-Thread EOL Inner-Loop Prefetcher (FA_EOL_OPT)
// Modes:
//   0 = off
//   1 = classic 6-list AMAC bridges (Inserter, Assembler, Furnace, Lab, Asteroid, Projectile)
//   2 = 8-list AMAC bridges (+ AsteroidCollector, Radar)
//   3 = 8-list AMAC bridges with deeper lookahead (children at n2, body at n3, node at n4)
// FA_EOL_MASK = optional bitmask override (bits 0..7)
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
    EOL_NUM_BRIDGES    = 8
};

typedef struct {
    uintptr_t entry_addr;
    uintptr_t exit_addr;
    uint8_t   valid;
    uint8_t   is_lab;
} FaEolBridge;

typedef void    (*eol_ent_upd_fn)(void *);
typedef uint8_t (*eol_lab_perf_fn)(void *);
typedef void    (*eol_ent_deact_fn)(void *, void *);
typedef void    (*eol_es_upd_fn)(void *, void *, void *, int, int);

static uint8_t *eol_opt_tramp_page;
static size_t   eol_opt_tramp_off;

static inline int eol_insn_len(const uint8_t *code, size_t max_len) {
    X86Insn ins;
    return x86_decode_insn(code, max_len, &ins) ? (int)ins.len : 0;
}

static int fa_eol_find_bridges(const uint8_t *code, size_t len, uintptr_t base,
                               const FaEolSyms *syms, FaEolBridge out[EOL_NUM_BRIDGES]) {
    memset(out, 0, sizeof(FaEolBridge) * EOL_NUM_BRIDGES);
    if (!code || len < 48U || !syms) return 0;

    static const uint8_t std_pat[9] = { 0x49, 0x8b, 0x3e, 0x48, 0x89, 0x3b, 0x45, 0x31, 0xff };
    static const uint8_t lab_pat[9] = { 0x4d, 0x8b, 0x37, 0x4c, 0x89, 0x33, 0x45, 0x31, 0xe4 };

    for (size_t off = 0; off + 48U <= len; off++) {
        if (memcmp(code + off, std_pat, 9) == 0) {
            size_t p = off;
            size_t end = (off + 96U < len) ? (off + 96U) : len;
            uintptr_t call_target = 0;
            int is_asm_vcall = 0;
            uintptr_t exit_addr = 0;
            while (p < end) {
                int il = eol_insn_len(code + p, len - p);
                if (il <= 0) break;
                if (!call_target && !is_asm_vcall) {
                    if (il == 5 && code[p] == 0xe8) {
                        int32_t rel = 0;
                        memcpy(&rel, code + p + 1, 4);
                        call_target = base + p + 5U + (uintptr_t)(intptr_t)rel;
                    } else if (il == 6 && memcmp(code + p, "\xff\x90\xd8\x12\x00\x00", 6) == 0) {
                        is_asm_vcall = 1;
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
                if (exit_addr && (call_target || is_asm_vcall)) break;
                p += (size_t)il;
            }
            if (!exit_addr || exit_addr <= base + off + 32U) continue;
            size_t exit_off = (size_t)(exit_addr - base);
            if (exit_off + 5U > len || code[exit_off] != 0xe8) continue;

            int idx = -1;
            if (is_asm_vcall)                                              idx = EOL_IDX_ASSEMBLER;
            else if (syms->inserter_upd   && call_target == syms->inserter_upd)   idx = EOL_IDX_INSERTER;
            else if (syms->crafting_upd   && call_target == syms->crafting_upd)   idx = EOL_IDX_FURNACE;
            else if (syms->asteroid_upd   && call_target == syms->asteroid_upd)   idx = EOL_IDX_ASTEROID;
            else if (syms->projectile_upd && call_target == syms->projectile_upd) idx = EOL_IDX_PROJECTILE;
            else if (syms->acoll_upd      && call_target == syms->acoll_upd)      idx = EOL_IDX_ACOLL;
            else if (syms->radar_upd      && call_target == syms->radar_upd)      idx = EOL_IDX_RADAR;

            if (idx >= 0) {
                out[idx].entry_addr = base + off;
                out[idx].exit_addr  = exit_addr;
                out[idx].valid      = 1U;
                out[idx].is_lab     = 0U;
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
                out[EOL_IDX_LAB].valid      = 1U;
                out[EOL_IDX_LAB].is_lab     = 1U;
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

// ----------------------------------------------------------------------------
// 1. Inserter (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_inserter_impl(void *sent, void **iter_ptr, int deep) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.inserter_upd;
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
                    __builtin_prefetch(e2 + 0x180, 0, 3);
                    __builtin_prefetch(e2 + 0x1c0, 0, 3);
                    __builtin_prefetch(e2 + 0x240, 0, 3);
                    __builtin_prefetch(e2 + 0x280, 0, 3);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) __builtin_prefetch(n3, 0, 3);
                } else {
                    __builtin_prefetch(e1 + 0x040, 0, 3);
                    __builtin_prefetch(e1 + 0x180, 0, 3);
                    __builtin_prefetch(e1 + 0x240, 0, 3);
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
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_inserter_d2(void *s, void **it) { return eol_inserter_impl(s, it, 0); }
static uint32_t fa_eol_inserter_d3(void *s, void **it) { return eol_inserter_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 2. AssemblingMachine (node_off = 0xb8, vcall vt[0x12d8 / 8])
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_assembler_impl(void *sent, void **iter_ptr, int deep) {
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
                    __builtin_prefetch(e2 + 0x1c0, 0, 3);
                    __builtin_prefetch(e2 + 0x200, 0, 3);
                    __builtin_prefetch(e2 + 0x240, 0, 3);
                    __builtin_prefetch(e2 + 0x280, 0, 3);
                    __builtin_prefetch(e2 + 0x2c0, 0, 3);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) __builtin_prefetch(n3, 0, 3);
                } else {
                    __builtin_prefetch(e1 + 0x000, 0, 3);
                    __builtin_prefetch(e1 + 0x140, 0, 3);
                    __builtin_prefetch(e1 + 0x240, 0, 3);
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
        const uintptr_t *vt = *(const uintptr_t *const *)ent;
        ((eol_ent_upd_fn)vt[0x12d8 / 8])(ent);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_assembler_d2(void *s, void **it) { return eol_assembler_impl(s, it, 0); }
static uint32_t fa_eol_assembler_d3(void *s, void **it) { return eol_assembler_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 3. Furnace (node_off = 0xb8, CraftingMachine::update)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_furnace_impl(void *sent, void **iter_ptr, int deep) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.crafting_upd;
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
                    __builtin_prefetch(e2 + 0x1c0, 0, 3);
                    __builtin_prefetch(e2 + 0x200, 0, 3);
                    __builtin_prefetch(e2 + 0x240, 0, 3);
                    __builtin_prefetch(e2 + 0x280, 0, 3);
                    __builtin_prefetch(e2 + 0x2c0, 0, 3);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) __builtin_prefetch(n3, 0, 3);
                } else {
                    __builtin_prefetch(e1 + 0x000, 0, 3);
                    __builtin_prefetch(e1 + 0x140, 0, 3);
                    __builtin_prefetch(e1 + 0x240, 0, 3);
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
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_furnace_d2(void *s, void **it) { return eol_furnace_impl(s, it, 0); }
static uint32_t fa_eol_furnace_d3(void *s, void **it) { return eol_furnace_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 4. Lab (node_off = 0xb8, Lab::performResearch + conditional deactivate + ES update)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_lab_impl(void *sent, void **iter_ptr, int deep) {
    eol_lab_perf_fn  perf  = (eol_lab_perf_fn)fa_eol_syms.lab_perf;
    eol_ent_deact_fn deact = (eol_ent_deact_fn)fa_eol_syms.ent_deact;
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
                    __builtin_prefetch(e2 + 0x100, 0, 3);
                    __builtin_prefetch(e2 + 0x140, 0, 3);
                    __builtin_prefetch(e2 + 0x180, 0, 3);
                    __builtin_prefetch(e2 + 0x1c0, 0, 3);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) __builtin_prefetch(n3, 0, 3);
                } else {
                    __builtin_prefetch(e1 + 0x0c0, 0, 3);
                    __builtin_prefetch(e1 + 0x100, 0, 3);
                    __builtin_prefetch(e1 + 0x180, 0, 3);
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
        uint8_t *ent = (uint8_t *)cur - 0xb8;
        uint8_t st = perf(ent);
        ((uint8_t *)cur)[0x4c] = st;
        if (st >= 2U) deact((uint8_t *)cur - 8, ent);
        uint8_t *es = *(uint8_t *const *)((uint8_t *)cur + 0xe8);
        if ((es[0x10] & 0xfbU) == 0U) {
            void *surf = *(void *const *)((uint8_t *)cur - 0x40);
            const uintptr_t *vt = *(const uintptr_t *const *)es;
            ((eol_es_upd_fn)vt[0x78 / 8])(es, surf, ent, 1, 0);
        }
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_lab_d2(void *s, void **it) { return eol_lab_impl(s, it, 0); }
static uint32_t fa_eol_lab_d3(void *s, void **it) { return eol_lab_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 5. Asteroid (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_asteroid_impl(void *sent, void **iter_ptr, int deep) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.asteroid_upd;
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
                    __builtin_prefetch(e2 + 0x040, 0, 3);
                    __builtin_prefetch(e2 + 0x080, 0, 3);
                    __builtin_prefetch(e2 + 0x0c0, 0, 3);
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
                __builtin_prefetch(e1 + 0x040, 0, 3);
                __builtin_prefetch(e1 + 0x0c0, 0, 3);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_asteroid_d2(void *s, void **it) { return eol_asteroid_impl(s, it, 0); }
static uint32_t fa_eol_asteroid_d3(void *s, void **it) { return eol_asteroid_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 6. Projectile (node_off = 0x88, NOT 0xb8!)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_projectile_impl(void *sent, void **iter_ptr, int deep) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.projectile_upd;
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
                    __builtin_prefetch(e2 + 0x040, 0, 3);
                    __builtin_prefetch(e2 + 0x140, 0, 3);
                    __builtin_prefetch(e2 + 0x1c0, 0, 3);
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
                __builtin_prefetch(e1 + 0x040, 0, 3);
                __builtin_prefetch(e1 + 0x140, 0, 3);
                __builtin_prefetch(e1 + 0x1c0, 0, 3);
            }
        }
        upd((uint8_t *)cur - 0x88);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_projectile_d2(void *s, void **it) { return eol_projectile_impl(s, it, 0); }
static uint32_t fa_eol_projectile_d3(void *s, void **it) { return eol_projectile_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 7. AsteroidCollector (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_acoll_impl(void *sent, void **iter_ptr, int deep) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.acoll_upd;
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
                    __builtin_prefetch(e2 + 0x140, 0, 3);
                    __builtin_prefetch(e2 + 0x180, 0, 3);
                    __builtin_prefetch(e2 + 0x1c0, 0, 3);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) __builtin_prefetch(n3, 0, 3);
                } else {
                    __builtin_prefetch(e1 + 0x040, 0, 3);
                    __builtin_prefetch(e1 + 0x140, 0, 3);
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

static uint32_t fa_eol_acoll_d2(void *s, void **it) { return eol_acoll_impl(s, it, 0); }
static uint32_t fa_eol_acoll_d3(void *s, void **it) { return eol_acoll_impl(s, it, 1); }

// ----------------------------------------------------------------------------
// 8. Radar (node_off = 0xb8)
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t eol_radar_impl(void *sent, void **iter_ptr, int deep) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.radar_upd;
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
                    __builtin_prefetch(e2 + 0x0c0, 0, 3);
                    __builtin_prefetch(e2 + 0x100, 0, 3);
                    __builtin_prefetch(e2 + 0x140, 0, 3);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) __builtin_prefetch(n3, 0, 3);
                } else {
                    __builtin_prefetch(e1 + 0x040, 0, 3);
                    __builtin_prefetch(e1 + 0x0c0, 0, 3);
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

static uint32_t fa_eol_radar_d2(void *s, void **it) { return eol_radar_impl(s, it, 0); }
static uint32_t fa_eol_radar_d3(void *s, void **it) { return eol_radar_impl(s, it, 1); }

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
    if (b->is_lab) {
        // mov %r15,%rdi; mov %rbx,%rsi; movabs fn,%rax; call *%rax; mov %eax,%r12d; jmp exit
        br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xff;
        br[o++] = 0x48; br[o++] = 0x89; br[o++] = 0xde;
        br[o++] = 0x48; br[o++] = 0xb8;
        uintptr_t fn = (uintptr_t)c_loop_fn;
        memcpy(br + o, &fn, 8); o += 8;
        br[o++] = 0xff; br[o++] = 0xd0;
        br[o++] = 0x41; br[o++] = 0x89; br[o++] = 0xc4;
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
    if (mprotect((void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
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
    int mask = (cfg_eol_mask > 0) ? cfg_eol_mask : ((cfg_eol_opt == 1) ? 0x3f : 0xff);
    int deep = (cfg_eol_opt >= 3);
    void *fns_d2[EOL_NUM_BRIDGES] = {
        (void *)&fa_eol_inserter_d2,
        (void *)&fa_eol_assembler_d2,
        (void *)&fa_eol_furnace_d2,
        (void *)&fa_eol_lab_d2,
        (void *)&fa_eol_asteroid_d2,
        (void *)&fa_eol_projectile_d2,
        (void *)&fa_eol_acoll_d2,
        (void *)&fa_eol_radar_d2
    };
    void *fns_d3[EOL_NUM_BRIDGES] = {
        (void *)&fa_eol_inserter_d3,
        (void *)&fa_eol_assembler_d3,
        (void *)&fa_eol_furnace_d3,
        (void *)&fa_eol_lab_d3,
        (void *)&fa_eol_asteroid_d3,
        (void *)&fa_eol_projectile_d3,
        (void *)&fa_eol_acoll_d3,
        (void *)&fa_eol_radar_d3
    };
    int ok = 0;
    for (int i = 0; i < EOL_NUM_BRIDGES; i++) {
        if ((mask & (1 << i)) && br[i].valid) {
            ok += install_eol_one_bridge(&br[i], deep ? fns_d3[i] : fns_d2[i]);
        }
    }
    eol_opt_count = ok;
}

#ifdef FA_TESTING
int fa_test_find_eol_bridges(const uint8_t *code, size_t len, uintptr_t base,
                             const uintptr_t syms8[8],
                             uintptr_t out_entries[8], uintptr_t out_exits[8]) {
    FaEolSyms syms;
    syms.inserter_upd   = syms8[0];
    syms.crafting_upd   = syms8[1];
    syms.lab_perf       = syms8[2];
    syms.ent_deact      = syms8[3];
    syms.asteroid_upd   = syms8[4];
    syms.projectile_upd = syms8[5];
    syms.acoll_upd      = syms8[6];
    syms.radar_upd      = syms8[7];
    FaEolBridge br[EOL_NUM_BRIDGES];
    int n = fa_eol_find_bridges(code, len, base, &syms, br);
    for (int i = 0; i < EOL_NUM_BRIDGES; i++) {
        out_entries[i] = br[i].valid ? br[i].entry_addr : 0;
        out_exits[i]   = br[i].valid ? br[i].exit_addr  : 0;
    }
    return n;
}
#endif
