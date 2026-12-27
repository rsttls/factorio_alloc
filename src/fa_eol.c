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

// Match the iterator, count, update call and back edges as one loop. A call
// to the right method alone does not establish the node offset or semantics.
static int eol_rel32_to(const uint8_t *disp, uintptr_t next, uintptr_t target) {
    int32_t rel;
    memcpy(&rel, disp, sizeof(rel));
    return target && next + (uintptr_t)(intptr_t)rel == target;
}

static int eol_decode_loop(const uint8_t *p, size_t len, uintptr_t addr,
                           const FaEolSyms *syms, size_t *exit_off) {
    if (len < 48 || p[9] != 0xeb || p[10] > 127) return -1;
    int lab = memcmp(p, "\x4d\x8b\x37\x4c\x89\x33\x45\x31\xe4", 9) == 0;
    if (!lab && memcmp(p, "\x49\x8b\x3e\x48\x89\x3b\x45\x31\xff", 9)) return -1;

    // Entry jumps directly to the sentinel test. The loop reloads the
    // iterator after every call, since an update may remove the next node.
    size_t cmp = 11U + p[10];
    if (cmp < 17 || cmp + 20U > len) return -1;
    if (memcmp(p + cmp - 6, lab ? "\x4c\x8b\x33\x41\xff\xc4\x4d\x39\xfe"
                                : "\x48\x8b\x3b\x41\xff\xc7\x4c\x39\xf7", 9)) return -1;
    size_t next = cmp + 3;
    if (p[next] == 0x74) {
        *exit_off = next + 2U + (int8_t)p[next + 1];
        next += 2;
    } else if (p[next] == 0x0f && p[next + 1] == 0x84) {
        int32_t rel;
        memcpy(&rel, p + next + 2, 4);
        *exit_off = next + 6U + rel;
        next += 6;
    } else return -1;
    if (*exit_off <= next + 11U || *exit_off > len - 5U || p[*exit_off] != 0xe8) return -1;
    if (memcmp(p + next, lab ? "\x49\x8b\x06\x48\x89\x03\x4c\x39\xf8\x74"
                             : "\x48\x8b\x07\x48\x89\x03\x4c\x39\xf0\x74", 10)) return -1;
    size_t body = next + 11U + (int8_t)p[next + 10];
    if (body >= *exit_off) return -1;
    size_t pf = next + 11U;
    size_t end = *exit_off;
    int idx = -1;
    int32_t node = 0xb8;

    if (!lab) {
        if (body < 11) return -1;
        if (body + 18 != cmp) {
            // Assembling machines dispatch through the entity vtable.
            if (body + 26 != cmp ||
                memcmp(p + body, "\x48\x8b\x87\x48\xff\xff\xff", 7) ||
                memcmp(p + body + 14, "\xff\x90\xd8\x12\x00\x00", 6)) return -1;
            idx = EOL_IDX_ASSEMBLER;
        } else {
            if (p[body + 7] != 0xe8) return -1;
            const uintptr_t targets[EOL_NUM_BRIDGES] = {
                syms->inserter_upd, 0, syms->crafting_upd, 0, syms->asteroid_upd,
                syms->projectile_upd, syms->acoll_upd, syms->radar_upd
            };
            for (int i = 0; i < EOL_NUM_BRIDGES; ++i) {
                if (eol_rel32_to(p + body + 8, addr + body + 12, targets[i])) idx = i;
            }
            if (idx < 0) return -1;
            if (idx == EOL_IDX_PROJECTILE) node = 0x88;
        }
        size_t adjust = body + (idx == EOL_IDX_ASSEMBLER ? 7U : 0U);
        int32_t delta;
        memcpy(&delta, p + adjust + 3, 4);
        if (memcmp(p + adjust, "\x48\x81\xc7", 3) || delta != -node) return -1;
        if (p[end - 2] == 0xeb && end + (int8_t)p[end - 1] == body) end -= 2;
        else if (p[end - 5] == 0xe9 && eol_rel32_to(p + end - 4, addr + end, addr + body)) end -= 5;
        else return -1;
    } else {
        // Lab inlines its state write, conditional deactivation and energy
        // source update. Reject changes to any operation or either back edge.
        if (body <= pf || body + 80 != end) return -1;
        const uint8_t *b = p + body;
        uintptr_t loop = addr + cmp - 6;
        if (memcmp(b, "\x4d\x8d\xae\x48\xff\xff\xff\x4c\x89\xef\xe8", 11) ||
            !eol_rel32_to(b + 11, addr + body + 15, syms->lab_perf) ||
            memcmp(b + 15, "\x41\x88\x46\x4c\x3c\x02\x72\x0c\x49\x8d\x7e\xf8\x4c\x89\xee\xe8", 16) ||
            !eol_rel32_to(b + 31, addr + body + 35, syms->ent_deact) ||
            memcmp(b + 35, "\x49\x8b\xbe\xe8\x00\x00\x00\x0f\xb6\x47\x10\xa8\xfb\x0f\x85", 15) ||
            !eol_rel32_to(b + 50, addr + body + 54, loop) ||
            memcmp(b + 54, "\x49\x8b\x76\xc0\x48\x8b\x07\x4c\x89\xea\xb9\x01\x00\x00\x00\x45\x31\xc0\xff\x50\x78\xe9", 22) ||
            !eol_rel32_to(b + 76, addr + end, loop)) return -1;
        idx = EOL_IDX_LAB;
        end = body;
    }

    // Only skip native prefetch hints, never an additional side effect.
    int lines = 0;
    while (pf < end) {
        X86Insn ins;
        if (!x86_decode_insn(p + pf, end - pf, &ins) || ins.op_class != 2 ||
            ins.op != 0x18 || ins.reg != 1 || ins.mem_base != 0 ||
            ins.has_sib || ins.disp != lines * 64 - node) return -1;
        pf += ins.len;
        lines++;
    }
    // Distinguish Furnace from the other direct CraftingMachine call and
    // require the known entity layout before reading child pointers.
    static const int expected_lines[] = {11, 13, 13, 10, 4, 9, 8, 6};
    return pf == end && lines == expected_lines[idx] ? idx : -1;
}

static int fa_eol_find_bridges(const uint8_t *code, size_t len, uintptr_t base,
                               const FaEolSyms *syms, FaEolBridge out[EOL_NUM_BRIDGES]) {
    memset(out, 0, sizeof(FaEolBridge) * EOL_NUM_BRIDGES);
    if (!code || len < 48U || !syms) return 0;
    unsigned seen = 0;
    int count = 0;
    for (size_t off = 0; off <= len - 48; ++off) {
        size_t exit_off;
        int idx = eol_decode_loop(code + off, len - off, base + off, syms, &exit_off);
        if (idx < 0) continue;
        if (seen & (1U << idx)) {
            count -= out[idx].valid;
            out[idx].valid = 0;
            continue;
        }
        seen |= 1U << idx;
        out[idx] = (FaEolBridge){base + off, base + off + exit_off, 1, idx == EOL_IDX_LAB};
        count++;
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

static void build_eol_bridge(uint8_t *br, const FaEolBridge *b, void *c_loop_fn) {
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
}

// Some compilers keep the iterator in a stack slot or split the loop across
// basic blocks. Leave dispatch, counters and iterator mutation entirely native.
// Only replace an uninterrupted run of next-entity prefetch hints. The caller
// has loaded next into RAX and tested it against the list sentinel.
static int eol_hint_patch(FaCodePatch *p, const uint8_t *hints, size_t avail,
                          int sentinel, int reg, int deep) {
    size_t n = 0;
    while (n < 16 && n < avail) {
        X86Insn ins;
        if (!x86_decode_insn(hints + n, avail - n, &ins) || ins.op_class != 2 || ins.op != 0x18 ||
            ins.reg != 1 || ins.mem_base != reg || ins.has_sib)
            return 0;
        n += ins.len;
    }
    if (n < 16) return 0;
    // Keep RAX intact. In deep mode never follow a link past the sentinel.
    *p = (FaCodePatch){(uintptr_t)hints, n, {0}};
    memset(p->bytes, 0x90, n);
    if (deep) {
        memcpy(p->bytes,
               "\x50\x48\x8b\x00\x49\x39\xc5\x74\x06"
               "\x48\x8b\x00\x0f\x18\x08\x58",
               16);
        p->bytes[3] += reg;
        if (sentinel < 8) p->bytes[4] = 0x48;
        p->bytes[6] = 0xc0 + (sentinel & 7);
    } else {
        // Hint the next node, then the node two links ahead and its body.
        memcpy(p->bytes,
               "\x50\x0f\x18\x08\x48\x8b\x00\x0f\x18\x08"
               "\x0f\x18\x48\xc0\x58",
               15);
        p->bytes[3] += reg;
        p->bytes[6] += reg;
    }
    return 1;
}

// Some builds use a register iterator but a different entity layout. Keep
// their update calls (including Lab deactivation) entirely native. Identify
// each list by its node adjustment, dispatch and sentinel-guarded hint run.
static int eol_register_hint(FaLoopText t, size_t pf, const FaEolSyms *s, FaCodePatch *patch) {
    if (pf < 26 || t.len - pf < 20) return -1;
    const uint8_t *p = t.code + pf;
    int sentinel = 15, reg = 0, node = 0xb8, lab = 0;
    int early = !memcmp(p - 16, "\x48\x8b\x07\x41\x83\xc5\x01\x49\x89\x04\x24\x4c\x39\xf8\x74", 15);
    int virt = !memcmp(p - 16, "\x48\x8b\x02\x41\x83\xc5\x01\x49\x89\x04\x24\x4c\x39\xf8\x74", 15);
    int via_rdx = !memcmp(p - 15, "\x48\x8b\x02\x41\x83\xc5\x01\x48\x89\x03\x4c\x39\xf8\x74", 14);
    if (!memcmp(p - 15, "\x48\x8b\x10\x41\x83\xc5\x01\x48\x89\x13\x4c\x39\xfa\x74", 14)) reg = 2;
    int forward = early || virt || via_rdx || reg;
    if (!forward) {
        if (!memcmp(p - 26,
                    "\x4d\x8b\x3e\x41\xff\xc5\x49\x39\xdf\x0f\x84\x95\0\0\0\x49\x8b\x07\x49\x89\x06\x48\x39"
                    "\xd8\x74\x3a",
                    26)) {
            sentinel = 3;
            lab = 1;
        } else if (!memcmp(p - 26,
                           "\x4c\x8b\x33\x41\xff\xc4\x4d\x39\xfe\x0f\x84\x95\0\0\0\x49\x8b\x06\x48\x89\x03"
                           "\x4c\x39\xf8\x74\x3a",
                           26)) {
            lab = 1;
        } else {
            if (pf < 42) return -1;
            if (!memcmp(p - 22, "\x49\x8b\x3e\x41\xff\xc4\x48\x39\xdf\x74", 10) &&
                !memcmp(p - 11, "\x48\x8b\x07\x49\x89\x06\x48\x39\xd8\x74", 10))
                sentinel = 3;
            else if (!memcmp(p - 22, "\x48\x8b\x3b\x41\xff\xc7\x4c\x39\xf7\x74", 10) &&
                     !memcmp(p - 11, "\x48\x8b\x07\x48\x89\x03\x4c\x39\xf0\x74", 10))
                sentinel = 14;
            else if (memcmp(p - 22, "\x48\x8b\x3b\x41\xff\xc6\x4c\x39\xff\x74", 10) ||
                     memcmp(p - 11, "\x48\x8b\x07\x48\x89\x03\x4c\x39\xf8\x74", 10))
                return -1;
        }
        if (lab || sentinel != 15) node = 0xb0;
    }

    size_t body = pf + (int8_t)p[-1];
    if (body > t.len - 20 || ((forward || lab) ? body <= pf : body >= pf)) return -1;
    const uint8_t *b = t.code + body;
    int idx = -1;
    if (lab) {
        const char *args = sentinel == 3 ? "\x4d\x8d\xa7\x50\xff\xff\xff\x4c\x89\xe7\xe8"
                                         : "\x4d\x8d\xae\x50\xff\xff\xff\x4c\x89\xef\xe8";
        if (memcmp(b, args, 11) || !eol_rel32_to(b + 11, (uintptr_t)b + 15, s->lab_perf)) return -1;
        idx = EOL_IDX_LAB;
    } else if (virt || (via_rdx && !memcmp(b, "\x48\x8b\x82", 3))) {
        if (memcmp(b, "\x48\x8b\x82\x48\xff\xff\xff\x48\x8d\xba\x48\xff\xff\xff\xff\x90", 16) ||
            fa_rscan_read_i32(b + 16) != (virt ? 0x11f0 : 0x1220))
            return -1;
        idx = EOL_IDX_ASSEMBLER;
    } else if (!forward && pf - body == 42) {
        if (memcmp(b, "\x48\x8b\x87", 3) || fa_rscan_read_i32(b + 3) != -node ||
            memcmp(b + 7, "\x48\x81\xc7", 3) || fa_rscan_read_i32(b + 10) != -node ||
            memcmp(b + 14, "\xff\x90", 2) || fa_rscan_read_i32(b + 16) != (node == 0xb8 ? 0x1278 : 0x12d0))
            return -1;
        idx = EOL_IDX_ASSEMBLER;
    } else {
        const char *adj = early     ? "\x48\x81\xef"
                          : via_rdx ? "\x48\x8d\xba"
                          : reg     ? "\x48\x8d\xb8"
                                    : "\x48\x81\xc7";
        if ((!forward && pf - body != 34) || memcmp(b, adj, 3) || b[7] != 0xe8) return -1;
        uintptr_t targets[] = {
            s->inserter_upd, 0,           s->crafting_upd, s->lab_update, s->asteroid_upd, s->projectile_upd,
            s->acoll_upd,    s->radar_upd};
        for (int k = 0; k < EOL_NUM_BRIDGES; ++k)
            if (eol_rel32_to(b + 8, (uintptr_t)b + 12, targets[k])) idx = k;
        if (idx < 0) return -1;
        if (idx == EOL_IDX_PROJECTILE) node -= 0x28;
        if (fa_rscan_read_i32(b + 3) != (early ? node : -node)) return -1;
    }

    // Validate the entire run and its back edge. Towers share the Furnace
    // update symbol but have more prefetch instructions.
    size_t j = pf;
    int count = 0;
    while (j < t.len) {
        X86Insn ins;
        if (!x86_decode_insn(t.code + j, t.len - j, &ins) || ins.op_class != 2 || ins.op != 0x18 ||
            ins.reg != 1 || ins.mem_base != reg || ins.has_sib)
            break;
        if (++count > 16) return -1;
        j += ins.len;
    }
    if (idx == EOL_IDX_FURNACE && count != (forward ? 10 : node == 0xb8 ? 11 : 12)) return -1;
    if (forward) {
        size_t after = body + (idx == EOL_IDX_ASSEMBLER ? 20 : 12);
        size_t len = early || virt ? 9 : 8;
        const char *reload = early  ? "\x49\x8b\x3c\x24\x4c\x39\xff\x75"
                             : virt ? "\x49\x8b\x14\x24\x4c\x39\xfa\x75"
                             : reg  ? "\x48\x8b\x03\x4c\x39\xf8\x75"
                                    : "\x48\x8b\x13\x4c\x39\xfa\x75";
        if (j != body || after + len > t.len || memcmp(t.code + after, reload, len - 1) ||
            after + len + (int8_t)t.code[after + len - 1] != pf - (len + 7))
            return -1;
    } else if (lab) {
        if (j != body) return -1;
    } else if (j + 2 > t.len || t.code[j] != 0xeb || j + 2 + (int8_t)t.code[j + 1] != body ||
               pf - 11 + p[-12] != j + 2)
        return -1;
    if (!eol_hint_patch(patch, p, j - pf, sentinel, reg, cfg_eol_opt >= 3) ||
        !fa_loop_boundaries(t, pf, pf + patch->len, patch->len))
        return -1;
    return idx;
}

static int eol_collect_hints(FaLoopText t, const FaEolSyms *s, int mask, FaCodePatch *patches) {
    int seen = 0;
    for (size_t i = 26; i + 20 <= t.len; ++i) {
        if (t.code[i] != 0x0f || t.code[i + 1] != 0x18 || t.code[i - 2] != 0x74) continue;
        FaCodePatch patch;
        int idx = eol_register_hint(t, i, s, &patch);
        if (idx < 0 || !(mask & (1 << idx))) continue;
        if (seen & (1 << idx)) return -1;
        seen |= 1 << idx;
        patches[idx] = patch;
    }
    return seen;
}

static int eol_hint_target(const uint8_t *b, const FaEolSyms *syms, int split, int *node) {
    *node = split ? 0xb0 : 0xb8;
    if (split
            ? !memcmp(b, "\x48\x8b\x82\x50\xff\xff\xff\x48\x8d\xba\x50\xff\xff\xff\xff\x90\x20\x0b\0\0", 20)
            : !memcmp(b, "\x48\x8b\x87\x48\xff\xff\xff\x48\x81\xc7\x48\xff\xff\xff\xff\x90\xa0\x12\0\0", 20))
        return EOL_IDX_ASSEMBLER;
    if (memcmp(b, split ? "\x48\x81\xef" : "\x48\x81\xc7", 3) || b[7] != 0xe8) return -1;
    const uintptr_t targets[] = {syms->inserter_upd,
                                 0,
                                 split ? syms->crafting_clone : syms->crafting_upd,
                                 syms->lab_update,
                                 syms->asteroid_upd,
                                 syms->projectile_upd,
                                 syms->acoll_upd,
                                 syms->radar_upd};
    for (int i = 0; i < EOL_NUM_BRIDGES; i++) {
        if (!eol_rel32_to(b + 8, (uintptr_t)b + 12, targets[i])) continue;
        if (i == EOL_IDX_PROJECTILE) *node = 0x90;
        if (fa_rscan_read_i32(b + 3) != (split ? *node : -*node)) return -1;
        return i;
    }
    return -1;
}

static int eol_find_hints(const uint8_t *code, size_t len, int mask,
                          const FaEolSyms *syms, FaCodePatch patches[EOL_NUM_BRIDGES]) {
    unsigned seen = 0;
    int count = 0;
    for (size_t i = 0; i + 48 <= len; ++i) {
        const uint8_t *b = code + i;
        size_t body, pf;
        int split = 0, sentinel = 15;
        if (i >= 44 && !memcmp(b, "\x48\x8b\x07\x48\x8b\x4d\xd0\x48\x89\x01\x4c\x39\xf8\x74", 14)) {
            pf = i + 15;
            body = pf + (int8_t)b[14];
            if (body >= i || (i - body != 27 && i - body != 35) ||
                memcmp(b - 15, "\x48\x8b\x45\xd0\x48\x8b\x38\x41\xff\xc6\x4c\x39\xff\x74", 14)) continue;
        } else if (!memcmp(b, "\x48\x8b", 2) && (b[2] == 7 || b[2] == 2) &&
                   !memcmp(b + 3, "\x41\x83\xc6\x01\x48\x89\x03\x49\x39\xc5\x0f\x85", 12)) {
            sentinel = 13;
            split = 1;
            body = i + 19;
            pf = body + (intptr_t)fa_rscan_read_i32(b + 15);
        } else if (!memcmp(b, "\x48\x8b\x07\x41\x83\xc5\x01\x48\x89\x03\x49\x39\xc7\x74", 14)) {
            split = 1;
            pf = i + 15;
            body = pf + (int8_t)b[14];
        } else continue;
        if (pf >= len || body > len - 20) continue;
        int node;
        int idx = eol_hint_target(code + body, syms, split, &node);
        if (idx < 0 || !(mask & (1 << idx))) continue;
        // An agricultural tower also calls CraftingMachine::update. Only
        // Furnace has eleven hints followed by a jump to this exact body.
        if (!split && idx == EOL_IDX_FURNACE) {
            size_t j = pf;
            for (int k = 0; k < 11 && j < len; ++k) {
                X86Insn ins;
                if (!x86_decode_insn(code + j, len - j, &ins) || ins.op_class != 2 ||
                    ins.op != 0x18 || ins.reg != 1 || ins.mem_base != 0 ||
                    ins.has_sib || ins.disp != k * 64 - node) { j = len; break; }
                j += ins.len;
            }
            if (j + 2 > len || code[j] != 0xeb || j + 2 + (int8_t)code[j+1] != body) continue;
        }
        if (!eol_hint_patch(&patches[count], code + pf, len - pf, sentinel, 0, cfg_eol_opt >= 3)) continue;
        size_t width = patches[count].len;
        if (!fa_loop_boundaries((FaLoopText){code,len}, pf, pf+width, width)) continue;
        // The fallthrough and split paths must describe the same entity.
        if (split && sentinel == 13 && (b[2] == 2) != (idx == EOL_IDX_ASSEMBLER)) continue;
        if (!split && ((i - body == 35) != (idx == EOL_IDX_ASSEMBLER))) continue;
        if (seen & (1U << idx)) return 0;
        seen |= 1U << idx;
        if (++count == EOL_NUM_BRIDGES) break;
    }
    return count;
}

// Clang sometimes outlines every list as a separate template instance.
// Consider only direct calls from this EntityOrderList::update.
static int eol_register_lists(FaLoopText t, int mask, FaCodePatch *patches) {
    int seen = eol_collect_hints(t, &fa_eol_syms, mask, patches);
    if (!seen && t.len < 4096) {
        FaImage image = fa_main_image();
        for (uint32_t i = 0; i < sym_count; ++i) {
            const SymEntry *sym = sym_table + i;
            const char *name = sym_name_at(sym->name_off);
            if (!name || strncmp(name, "_ZN18EntityOrderHelpers15EntityOrderListIJ", 42) ||
                !strstr(name, "EE6updateIS") || sym->end <= sym->start || sym->end - sym->start > 4096)
                continue;
            uintptr_t pc = exe_load_bias + sym->start;
            size_t len = sym->end - sym->start;
            if (!fa_image_contains(image, pc, len, PF_R | PF_X)) continue;
            for (size_t j = 0; j + 5 <= t.len;) {
                X86Insn ins;
                if (!x86_decode_insn(t.code + j, t.len - j, &ins)) return 0;
                j += ins.len;
                if (ins.len != 5 || t.code[j - 5] != 0xe8 ||
                    !eol_rel32_to(t.code + j - 4, (uintptr_t)t.code + j, pc))
                    continue;
                int bits =
                    eol_collect_hints((FaLoopText){(const uint8_t *)pc, len}, &fa_eol_syms, mask, patches);
                if (bits < 0 || (seen & bits)) return 0;
                seen |= bits;
                break;
            }
        }
    }
    if (seen <= 0) return 0;
    int n = 0;
    for (int i=0;i<EOL_NUM_BRIDGES;++i)
        if (seen & (1 << i)) patches[n++] = patches[i];
    return n;
}

static void install_eol_opt_detours(void) {
    if (!cfg_target_proc || cfg_eol_opt <= 0 || !fa_eol.valid || !fa_eol.addr) return;
    FaEolBridge br[EOL_NUM_BRIDGES];
    int mask = (cfg_eol_mask > 0) ? cfg_eol_mask : ((cfg_eol_opt == 1) ? 0x3f : 0xff);
    int bridges = fa_eol_find_bridges((const uint8_t *)fa_eol.addr, fa_eol.func_len,
                                      fa_eol.addr, &fa_eol_syms, br);
    // Projectile uses the same node offset and nine hints on both layouts.
    // Its match alone cannot identify the full bridge family.
    if (bridges == br[EOL_IDX_PROJECTILE].valid) {
        FaCodePatch patches[EOL_NUM_BRIDGES];
        int n =
            eol_register_lists((FaLoopText){(const uint8_t *)fa_eol.addr, fa_eol.func_len}, mask, patches);
        if (n) {
            if (fa_apply_patches(patches, n)) eol_opt_count = n;
            return;
        }
    }
    if (!bridges) {
        FaCodePatch hints[EOL_NUM_BRIDGES];
        int n = eol_find_hints((const uint8_t *)fa_eol.addr, fa_eol.func_len, mask, &fa_eol_syms, hints);
        if (n && fa_apply_patches(hints, n)) eol_opt_count = n;
        return;
    }
    int deep = (cfg_eol_opt >= 3);
    void *fns_d2[EOL_NUM_BRIDGES] = {(void *)&fa_eol_inserter_d2, (void *)&fa_eol_assembler_d2,
                                     (void *)&fa_eol_furnace_d2,  (void *)&fa_eol_lab_d2,
                                     (void *)&fa_eol_asteroid_d2, (void *)&fa_eol_projectile_d2,
                                     (void *)&fa_eol_acoll_d2,    (void *)&fa_eol_radar_d2};
    void *fns_d3[EOL_NUM_BRIDGES] = {(void *)&fa_eol_inserter_d3, (void *)&fa_eol_assembler_d3,
                                     (void *)&fa_eol_furnace_d3,  (void *)&fa_eol_lab_d3,
                                     (void *)&fa_eol_asteroid_d3, (void *)&fa_eol_projectile_d3,
                                     (void *)&fa_eol_acoll_d3,    (void *)&fa_eol_radar_d3};
    uint8_t *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) return;
    FaCodePatch patches[EOL_NUM_BRIDGES];
    int n = 0;
    for (int i = 0; i < EOL_NUM_BRIDGES; i++) {
        if ((mask & (1 << i)) && br[i].valid) {
            uint8_t *stub = page + i * 64;
            build_eol_bridge(stub, &br[i], deep ? fns_d3[i] : fns_d2[i]);
            patches[n++] = fa_entry_patch(br[i].entry_addr, stub);
        }
    }
    if (!n || mprotect(page, 4096, PROT_READ | PROT_EXEC) != 0 ||
        !fa_apply_patches(patches, (size_t)n)) {
        munmap(page, 4096);
        return;
    }
    eol_opt_count = n;
}

#ifdef FA_TESTING
int fa_test_find_eol_bridges(const uint8_t *code, size_t len, uintptr_t base,
                             const uintptr_t syms8[8],
                             uintptr_t out_entries[8], uintptr_t out_exits[8]) {
    FaEolSyms syms = {0};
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
