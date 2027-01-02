// ============================================================================
// Dedicated Phased TransportLine Arena (FA_TL_PHASE)
// Isolates 312-byte TransportLine heap allocations (320-byte slots) from the
// 9 known constructor/loader/unmerge call-site functions into a dedicated arena
// with a selectable intra-cache-line phase shift (0, 16, 32, or 48 B).
// At phase 48, inputLines bounds (+0xf8/+0x100) and inline inputs share one
// cache line, and direct connection (+0x68) + splitter (+0x88) share one line.
// ============================================================================

static inline int fa_tl_phase_decode_flag(int flag) {
    if (flag == 1 || flag == 48) return 48;
    if (flag == 2) return 0;
    if (flag == 16) return 16;
    if (flag == 32) return 32;
    return -1;
}

static uint32_t fa_decode_tl_new_sites(const uint8_t *code, size_t len, uintptr_t base,
                                       uintptr_t znwm_addr, uintptr_t tl_ctor_addr,
                                       uintptr_t *out_sites, uint32_t max_sites) {
    if (!code || len == 0 || !znwm_addr || !tl_ctor_addr || !out_sites || max_sites == 0U) {
        return 0U;
    }
    uint32_t found = 0U;
    size_t off = 0;
    uint32_t last_rdi_imm = 0U;
    int have_rdi = 0;
    int rdi_age = 0;

    while (off < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + off, len - off, &ins) || ins.len == 0) {
            // Skip undecodable byte conservatively and clear pending size imm
            have_rdi = 0;
            rdi_age = 0;
            off += 1U;
            continue;
        }

        if (ins.len == 5 && code[off] == 0xbf) {
            memcpy(&last_rdi_imm, code + off + 1, 4);
            have_rdi = 1;
            rdi_age = 0;
        } else if (ins.len == 7 && code[off] == 0x48 && code[off + 1] == 0xc7 &&
                   code[off + 2] == 0xc7) {
            memcpy(&last_rdi_imm, code + off + 3, 4);
            have_rdi = 1;
            rdi_age = 0;
        } else if (ins.len == 5 && code[off] == 0xe8) {
            int32_t rel = 0;
            memcpy(&rel, code + off + 1, 4);
            uintptr_t target = base + off + 5U + (uintptr_t)(intptr_t)rel;
            if (target == znwm_addr && have_rdi && last_rdi_imm == FA_TL_REQ_SIZE) {
                size_t scan = off + 5U;
                size_t scan_end = scan + 32U;
                if (scan_end > len) scan_end = len;
                int matched = 0;
                for (int steps = 0; steps < 8 && scan < scan_end; steps++) {
                    X86Insn s;
                    if (!x86_decode_insn(code + scan, len - scan, &s) || s.len == 0) break;
                    if (s.is_ret || (s.is_branch && s.op != 0xe8)) break;
                    if (s.len == 5 && code[scan] == 0xe8) {
                        int32_t crel = 0;
                        memcpy(&crel, code + scan + 1, 4);
                        uintptr_t ctarget = base + scan + 5U + (uintptr_t)(intptr_t)crel;
                        if (ctarget == tl_ctor_addr) {
                            matched = 1;
                        }
                        break;
                    }
                    scan += s.len;
                }
                if (matched && found < max_sites) {
                    uintptr_t ret_pc = base + off + 5U;
                    int dup = 0;
                    for (uint32_t k = 0; k < found; k++) {
                        if (out_sites[k] == ret_pc) {
                            dup = 1;
                            break;
                        }
                    }
                    if (!dup) out_sites[found++] = ret_pc;
                }
            }
            have_rdi = 0;
            rdi_age = 0;
        } else if (ins.is_ret || ins.is_branch) {
            have_rdi = 0;
            rdi_age = 0;
        } else if (have_rdi) {
            if (++rdi_age > 3) {
                have_rdi = 0;
                rdi_age = 0;
            }
        }

        off += ins.len;
    }
    return found;
}

static void fa_tl_phase_discover(void) {
    memset(&fa_tl_phase, 0, sizeof(fa_tl_phase));
    const SymEntry *s_znwm = fa_sym_find_exact("_Znwm");
    const SymEntry *s_ctor = fa_sym_find_exact(
        "_ZN13TransportLineC2ER22TransportLineConnectorP18TransportLineGroup");
    if (!s_znwm || !s_ctor) return;

    uintptr_t znwm_addr = exe_load_bias + (uintptr_t)s_znwm->start;
    uintptr_t ctor_addr = exe_load_bias + (uintptr_t)s_ctor->start;

    static const char *const kTlAllocFuncs[9] = {
        "_ZN13TransportLine20unmergeTransportLineEjb",
        "_ZN24TransportBeltConnectableC2ERK24EntityCreationParameters",
        "_ZN24TransportBeltConnectableC2ERK23EntityLoadingParametersR15MapDeserialiserP15UpdatableEntity",
        "_ZZN14InstanceLoaderI2IDI15EntityPrototypetEE14registerLoaderI15UndergroundBeltJEEEbRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE13IfNoPrototypeDpOT0_ENUlRKT_R15MapDeserialiserE_8__invokeI23EntityLoadingParametersEEP6EntitySK_SM_",
        "_ZNK24UndergroundBeltPrototype14createInternalERK24EntityCreationParameters",
        "_ZZN14InstanceLoaderI2IDI15EntityPrototypetEE14registerLoaderI8SplitterJEEEbRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE13IfNoPrototypeDpOT0_ENUlRKT_R15MapDeserialiserE_8__invokeI23EntityLoadingParametersEEP6EntitySK_SM_",
        "_ZNK17SplitterPrototype14createInternalERK24EntityCreationParameters",
        "_ZZN14InstanceLoaderI2IDI15EntityPrototypetEE14registerLoaderI12LaneSplitterJEEEbRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE13IfNoPrototypeDpOT0_ENUlRKT_R15MapDeserialiserE_8__invokeI23EntityLoadingParametersEEP6EntitySK_SM_",
        "_ZNK21LaneSplitterPrototype14createInternalERK24EntityCreationParameters",
    };

    for (size_t i = 0; i < sizeof(kTlAllocFuncs) / sizeof(kTlAllocFuncs[0]); i++) {
        const SymEntry *sym = fa_sym_find_exact(kTlAllocFuncs[i]);
        if (!sym || sym->end <= sym->start) continue;
        fa_tl_phase.func_found++;
        uintptr_t addr = exe_load_bias + (uintptr_t)sym->start;
        size_t len = (size_t)(sym->end - sym->start);
        uint32_t rem = FA_TL_MAX_SITES - fa_tl_phase.site_count;
        if (rem == 0U) break;
        uint32_t n = fa_decode_tl_new_sites((const uint8_t *)addr, len, addr,
                                            znwm_addr, ctor_addr,
                                            &fa_tl_phase.sites[fa_tl_phase.site_count], rem);
        fa_tl_phase.site_count += n;
    }

    fa_tl_phase.valid = (fa_tl_phase.site_count > 0U);
}

static void fa_tl_phase_build_ht(void) {
    memset(tl_phase_pc_ht, 0, sizeof(tl_phase_pc_ht));
    for (uint32_t i = 0; i < fa_tl_phase.site_count; i++) {
        uint64_t pc = (uint64_t)fa_tl_phase.sites[i];
        if (!pc) continue;
        uint32_t idx = (uint32_t)(hash64(pc) & (FA_TL_HT_SIZE - 1U));
        for (uint32_t pr = 0; pr < FA_TL_HT_SIZE; pr++) {
            uint32_t slot = (idx + pr) & (FA_TL_HT_SIZE - 1U);
            if (tl_phase_pc_ht[slot] == 0ULL || tl_phase_pc_ht[slot] == pc) {
                tl_phase_pc_ht[slot] = pc;
                break;
            }
        }
    }
}

static inline int fa_tl_phase_match_caller(uintptr_t caller) {
    uint64_t pc = (uint64_t)caller;
    uint32_t idx = (uint32_t)(hash64(pc) & (FA_TL_HT_SIZE - 1U));
    for (uint32_t pr = 0; pr < FA_TL_HT_SIZE; pr++) {
        uint64_t k = tl_phase_pc_ht[(idx + pr) & (FA_TL_HT_SIZE - 1U)];
        if (k == pc) return 1;
        if (k == 0ULL) return 0;
    }
    return 0;
}

static void install_tl_phase(void) {
    if (!cfg_target_proc || cfg_tl_phase <= 0 || !cfg_unwrap) return;
    int ph = fa_tl_phase_decode_flag(cfg_tl_phase);
    if (ph < 0) return;

    if (!fa_tl_phase.valid) {
        fa_tl_phase_discover();
    }
    if (!fa_tl_phase.valid || fa_tl_phase.site_count == 0U) return;

    int bclass = pick_base_class(FA_TL_REQ_SIZE);
    if (bclass < 0 || class_slots[bclass] != FA_TL_SLOT_SIZE) return;

    futex_lock(&pc_lock);
    if (next_arena >= MAX_ARENAS) {
        futex_unlock(&pc_lock);
        return;
    }
    uint16_t aid = next_arena;
    init_arena(aid, (uint8_t)bclass, FA_TL_SLOT_SIZE, fa_tl_phase.sites[0], 0);
    arenas[aid].slot_phase = (uint8_t)ph;
    __atomic_store_n(&next_arena, (uint16_t)(aid + 1U), __ATOMIC_RELEASE);
    futex_unlock(&pc_lock);

    fa_tl_phase_build_ht();
    tl_phase_bytes = (uint8_t)ph;
    tl_phase_active = 1;
    __atomic_store_n(&tl_phase_arena, aid, __ATOMIC_RELEASE);
}

static void fa_tl_phase_format_stats(char *buf, size_t cap) {
    if (cap == 0) return;
    int n = snprintf(buf, cap,
        "[FA TL_PHASE] on=%d ph=%u aid=%u sites=%u funcs=%u/9 allocs=%lu mod64=[%lu,%lu,%lu,%lu,%lu]\n",
        tl_phase_active, (unsigned)tl_phase_bytes,
        (unsigned)tl_phase_arena,
        (unsigned)fa_tl_phase.site_count,
        (unsigned)fa_tl_phase.func_found,
        (unsigned long)__atomic_load_n(&tl_phase_stat_allocs, __ATOMIC_RELAXED),
        (unsigned long)__atomic_load_n(&tl_phase_stat_mod64[0], __ATOMIC_RELAXED),
        (unsigned long)__atomic_load_n(&tl_phase_stat_mod64[1], __ATOMIC_RELAXED),
        (unsigned long)__atomic_load_n(&tl_phase_stat_mod64[2], __ATOMIC_RELAXED),
        (unsigned long)__atomic_load_n(&tl_phase_stat_mod64[3], __ATOMIC_RELAXED),
        (unsigned long)__atomic_load_n(&tl_phase_stat_mod64[4], __ATOMIC_RELAXED));
    if (n < 0) buf[0] = '\0';
}
