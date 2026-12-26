// ============================================================================
// Dedicated Phased Inserter Arena (FA_PHASE_OPT)
// Isolates 704-byte Inserter allocations into a dedicated arena with a
// selectable intra-cache-line phase shift (0, 16, 32, or 48 B) to eliminate
// split stores at +0x1bc..+0x1c3 and pack movement fields into one line.
// ============================================================================

static inline int fa_phase_decode_flag(int flag) {
    if (flag == 1) return 0;
    if (flag == 2 || flag == 16) return 16;
    if (flag == 3 || flag == 32) return 32;
    if (flag == 4 || flag == 48) return 48;
    return -1;
}

static inline unsigned fa_phase_mod64_bucket(uintptr_t addr) {
    uintptr_t m = addr & 63U;
    if (m == 0U)  return 0U;
    if (m == 16U) return 1U;
    if (m == 32U) return 2U;
    if (m == 48U) return 3U;
    return 4U;
}

static void install_phase_opt(void) {
    if (!cfg_target_proc || cfg_phase_opt <= 0 || !cfg_unwrap || !fa_phase.valid) return;
    int ph = fa_phase_decode_flag(cfg_phase_opt);
    if (ph < 0) return;
    if (fa_phase.req_size < 256U || fa_phase.req_size > 4096U || (fa_phase.req_size & 63U) != 0U) {
        return;
    }
    int bclass = pick_base_class(fa_phase.req_size);
    if (bclass < 0 || class_slots[bclass] != fa_phase.req_size) return;

    futex_lock(&pc_lock);
    if (next_arena >= MAX_ARENAS) {
        futex_unlock(&pc_lock);
        return;
    }
    uint16_t aid = next_arena;
    init_arena(aid, (uint8_t)bclass, fa_phase.req_size, fa_phase.loader_ret_pc, 0);
    arenas[aid].slot_phase = (uint8_t)ph;
    __atomic_store_n(&next_arena, (uint16_t)(aid + 1U), __ATOMIC_RELEASE);
    futex_unlock(&pc_lock);

    phase_opt_bytes = (uint8_t)ph;
    phase_opt_active = 1;
    __atomic_store_n(&phase_inserter_arena, aid, __ATOMIC_RELEASE);
}

static void fa_phase_format_stats(char *buf, size_t cap) {
    if (cap == 0) return;
    int n = 0;
    if (phase_opt_active) {
        n += snprintf(buf + n, cap - (size_t)n,
            "[FA PHASE] on=%d ph=%u aid=%u sz=%u loader=%lu create=%lu mod64=[%lu,%lu,%lu,%lu,%lu]\n",
            phase_opt_active, (unsigned)phase_opt_bytes,
            (unsigned)phase_inserter_arena, (unsigned)fa_phase.req_size,
            (unsigned long)phase_stat_loader_allocs,
            (unsigned long)phase_stat_create_allocs,
            (unsigned long)phase_stat_alloc_mod64[0],
            (unsigned long)phase_stat_alloc_mod64[1],
            (unsigned long)phase_stat_alloc_mod64[2],
            (unsigned long)phase_stat_alloc_mod64[3],
            (unsigned long)phase_stat_alloc_mod64[4]);
    }
    if (phase_diag_visits > 0 && (size_t)n < cap) {
        n += snprintf(buf + n, cap - (size_t)n,
            "[FA PHASE DIAG] visits=%lu in_arena=%lu mod64=[%lu,%lu,%lu,%lu,%lu] dist=[str=%lu,64k=%lu,2m=%lu,far=%lu] moving=%lu es=[%lu,%lu,%lu,%lu,%lu,%lu]\n",
            (unsigned long)phase_diag_visits,
            (unsigned long)phase_diag_in_arena,
            (unsigned long)phase_diag_mod64[0],
            (unsigned long)phase_diag_mod64[1],
            (unsigned long)phase_diag_mod64[2],
            (unsigned long)phase_diag_mod64[3],
            (unsigned long)phase_diag_mod64[4],
            (unsigned long)phase_diag_dist_stride,
            (unsigned long)phase_diag_dist_64k,
            (unsigned long)phase_diag_dist_2m,
            (unsigned long)phase_diag_dist_far,
            (unsigned long)phase_diag_moving_flag,
            (unsigned long)phase_diag_es_type[0],
            (unsigned long)phase_diag_es_type[1],
            (unsigned long)phase_diag_es_type[2],
            (unsigned long)phase_diag_es_type[3],
            (unsigned long)phase_diag_es_type[4],
            (unsigned long)phase_diag_es_type[5]);
    }
    if (n == 0) buf[0] = '\0';
}
