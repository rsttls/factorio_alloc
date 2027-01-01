// ============================================================================
// Map loading, for FA_EOL_SORT
//
// The sort schedule counts the calls of every entity list and numbers the lists
// in the order of their first call. Both must start over with every map, or a
// second map in the same process is sorted at other ticks than in a fresh one.
//
// Surface::load adds every loaded entity to its surface with one call, which
// goes through eol_load_note, also to rank it for mode 10. The first entity after a sort belongs to a new map.
// ============================================================================

static unsigned long eol_load_maps;

static __attribute__((noinline)) void eol_load_note(const void *surface, const uint8_t *entity) {
    (void)surface;
    if (__atomic_load_n(&eol_sort_used, __ATOMIC_RELAXED)) {
        memset(eol_sort_slots, 0, sizeof(eol_sort_slots));
        eol_sort_next_id = 0;
        eol_rank_clear();
        eol_load_maps++;
        __atomic_store_n(&eol_sort_used, 0, __ATOMIC_RELEASE);
    }
    if (cfg_eol_sort == 10) eol_rank_note(entity);
}

static int eol_load_install(void) {
    if (!sym_table || !fa_build_id_2128(exe_build_id, exe_build_id_valid)) return 0;
    uintptr_t add = fa_symbol_at_size("_ZN7Surface25addEntityWithoutSetupSafeEP6Entity", 0x1a2);
    const SymEntry *load = fa_sym_find_exact("_ZN7Surface4loadER15MapDeserialiserPjjP16ProgressObserver");
    if (!add || !load) return 0;
    const uint8_t *code = (const uint8_t *)(exe_load_bias + load->start);
    uintptr_t site = 0;
    for (size_t i = 3; i + 5 <= load->end - load->start; i++) {
        // mov r14, rsi; call addEntityWithoutSetupSafe
        if (code[i] != 0xe8 || memcmp(code + i - 3, "\x4c\x89\xf6", 3) ||
            fa_ins_rel32_target(code, (uintptr_t)code, i + 1, i + 5) != add) continue;
        if (site) return 0;
        site = (uintptr_t)code + i;
    }
    if (!site) return 0;

    uint8_t *page = fa_rscan_alloc_near(site);
    if (!page) return 0;
    FaRsEmit e = { page, 4096, 0, 0 };
    FaRsPatch patch = { site, rs_pc(&e), 5 };
    rs_bytes(&e, "\x57\x56\x48\x83\xec\x08", 6);     // push rdi; push rsi; sub $8, rsp
    rs_call_fn(&e, (uintptr_t)&eol_load_note);
    rs_bytes(&e, "\x48\x83\xc4\x08\x5e\x5f", 6);     // add $8, rsp; pop rsi; pop rdi
    rs_jmp_abs(&e, add);
    if (e.oom || mprotect(page, 4096, PROT_READ | PROT_EXEC) || !fa_patch_branches(&patch, 1, 1)) {
        munmap(page, 4096);
        return 0;
    }
    return 1;
}
