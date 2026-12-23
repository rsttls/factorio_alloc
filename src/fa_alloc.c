// ============================================================================
// Initialization, Lifecycle, Allocation Dispatch & Exported C/C++ Entry Points
// ============================================================================

static void ensure_init(void) {
    if (__atomic_load_n(&init_state, __ATOMIC_ACQUIRE) == 2) return;
    int expected = 0;
    if (__atomic_compare_exchange_n(&init_state, &expected, 1, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        tls_is_main = 1;
        int target_proc    = is_target_process();
        cfg_pool_gb        = env_flag("FA_POOL_GB",        0);
        cfg_lazy           = env_flag("FA_LAZY",           1);
        cfg_unwrap         = env_flag("FA_UNWRAP",         1);
        cfg_promote        = env_flag("FA_PROMOTE",        32);
        cfg_pc_shift       = env_flag("FA_PC_SHIFT",       8);
        cfg_geom_slab      = env_flag("FA_GEOM_SLAB",      2);
        cfg_full_recycle   = env_flag("FA_FULL_RECYCLE",   1);
        cfg_recycle_hyst   = env_flag("FA_RECYCLE_HYST",   1);
        cfg_wtls           = env_flag("FA_WTLS",           1);
        cfg_color          = env_flag("FA_COLOR",          1);
        cfg_odd64          = env_flag("FA_ODD64",          1);
        cfg_align64        = env_flag("FA_ALIGN64",        1);
        cfg_slack_col      = env_flag("FA_SLACK_COLOR",    1);
        cfg_color_kb       = env_flag("FA_COLOR_KB",       4);
        cfg_even_color     = env_flag("FA_EVEN_COLOR",     1);
        cfg_a48            = env_flag("FA_A48",            0);
        cfg_a600           = env_flag("FA_A600",           1);
        cfg_allow_8b       = env_flag("FA_ALLOW_8B",       0);
        cfg_tight_big      = env_flag("FA_TIGHT",          0);
        cfg_next_fit       = env_flag("FA_NEXT_FIT",       1);
        cfg_sym            = env_flag("FA_SYM",            1);
        cfg_sym_cat        = env_flag("FA_SYM_CAT",        0);
        cfg_surf_shard     = env_flag("FA_SURF_SHARD",     0);
        cfg_tier           = env_flag("FA_TIER",           0);
        cfg_huge_text      = env_flag("FA_HUGE_TEXT",      0);
        cfg_cb_opt         = env_flag("FA_CB_OPT",         0);
        cfg_cb_prefetchw   = env_flag("FA_CB_PREFETCHW",   1) == 1;
        cfg_cb_batch       = env_flag("FA_CB_BATCH",       64);
        cfg_cb_d1          = env_flag("FA_CB_D1",          16);
        cfg_cb_d2          = env_flag("FA_CB_D2",          10);
        cfg_cb_d3          = env_flag("FA_CB_D3",          4);
        cfg_tl_opt         = env_flag("FA_TL_OPT",         0);
        cfg_tl_batch       = env_flag("FA_TL_BATCH",       1);
        cfg_tl_prefetchw   = env_flag("FA_TL_PREFETCHW",   0) == 1;
        cfg_tl_children    = env_flag("FA_TL_CHILDREN",    0);
        if (cfg_tl_children < 0 || cfg_tl_children > 2) cfg_tl_children = 0;
        cfg_tl_d1          = env_flag("FA_TL_D1",          2);
        if (cfg_tl_d1 < 2) cfg_tl_d1 = 2;
        if (cfg_tl_d1 > 4) cfg_tl_d1 = 4;
        cfg_tl_d2          = env_flag("FA_TL_D2",          cfg_tl_d1 / 2);
        if (cfg_tl_d2 < 1) cfg_tl_d2 = 1;
        if (cfg_tl_d2 > cfg_tl_d1) cfg_tl_d2 = cfg_tl_d1;
        cfg_tl_lines       = env_flag("FA_TL_LINES",       2);
        if (cfg_tl_lines < 2 || cfg_tl_lines > 4) cfg_tl_lines = 2;
        if (cfg_tl_opt < 0) cfg_tl_opt = 0;
        if (cfg_tl_opt > 4) cfg_tl_opt = 4;
        if (cfg_tl_batch < 1) cfg_tl_batch = 1;
        if (cfg_tl_batch > 16) cfg_tl_batch = 16;
        cfg_scout          = env_flag("FA_SCOUT",          0);
        cfg_scout_pipe     = env_flag("FA_SCOUT_PIPE",     0);
        cfg_fb_budget      = env_flag("FA_FB_BUDGET",      0);
        cfg_scout_wait     = env_flag("FA_SCOUT_WAIT",     0) == 1;
        cfg_keepalive      = env_flag("FA_KEEPALIVE",      0) == 1;
        if (cfg_fb_budget < 0 || cfg_fb_budget > 2) cfg_fb_budget = 0;
        if (cfg_scout_pipe < 0 || cfg_scout_pipe > 2) cfg_scout_pipe = 0;
        cfg_scout_lead_kb  = env_flag("FA_SCOUT_LEAD_KB",  0);
        cfg_scout_children = env_flag("FA_SCOUT_CHILDREN", 1);
        cfg_scout_cpu      = env_flag("FA_SCOUT_CPU",      -1);
        cfg_scout_mgr      = env_flag("FA_SCOUT_MGR",      0);
        cfg_scout_threads  = env_flag("FA_SCOUT_THREADS",  1);
        cfg_scout_cpu2     = env_flag("FA_SCOUT_CPU2",     -1);
        cfg_pin_threads    = env_flag("FA_PIN_THREADS",    0);
        cfg_main_cpu       = env_flag("FA_MAIN_CPU",       -1);
        cfg_scout_auto     = env_flag("FA_SCOUT_AUTO",     1);
        if (cfg_scout_mgr < 0) cfg_scout_mgr = 0;
        if (cfg_scout_mgr > 3) cfg_scout_mgr = 3;
        if (cfg_scout_threads < 1) cfg_scout_threads = 1;
        if (cfg_scout_threads > 2) cfg_scout_threads = 2;
        if (cfg_pin_threads < 0) cfg_pin_threads = 0;
        if (cfg_pin_threads > 2) cfg_pin_threads = 2;
        cfg_pgsp_start     = env_flag("FA_PGSP_START",     50);
        cfg_pgsp_end       = env_flag("FA_PGSP_END",       1050);
        cfg_pgsp_stride    = env_flag("FA_PGSP_STRIDE",    10);
        cfg_pgsp_rotate    = env_flag("FA_PGSP_ROTATE",     0) > 0;
        cfg_pgsp_children  = env_flag("FA_PGSP_CHILDREN",  1);
        cfg_pgsp_ext       = env_flag("FA_PGSP_EXT",       0);
        cfg_pgsp_cold_tier = env_flag("FA_PGSP_COLD_TIER", 0);
        cfg_pgsp_hot_slice = env_flag("FA_PGSP_HOT_SLICE", 0);
        cfg_pgsp_hops      = env_flag("FA_PGSP_HOPS",      0);
        cfg_pgsp_chunk     = env_flag("FA_PGSP_CHUNK",     0);
        cfg_pgsp_hub_cap   = env_flag("FA_PGSP_HUB_CAP",   32);
        cfg_pgsp_inner_max = env_flag("FA_PGSP_INNER_MAX", 0);
        cfg_pgsp_scan_max  = env_flag("FA_PGSP_SCAN_MAX",  4096);

        if (cfg_pgsp_start < 1) cfg_pgsp_start = 1;
        if (cfg_pgsp_end < cfg_pgsp_start) cfg_pgsp_end = cfg_pgsp_start;
        if (cfg_pgsp_stride < 1) cfg_pgsp_stride = 1;
        if (cfg_pgsp_hops < 0) cfg_pgsp_hops = 0;
        if (cfg_pgsp_hops > 6) cfg_pgsp_hops = 6;
        if (cfg_pgsp_hub_cap < 0) cfg_pgsp_hub_cap = 0;
        if (cfg_pgsp_inner_max < 0) cfg_pgsp_inner_max = 0;
        if (cfg_pgsp_scan_max < 64) cfg_pgsp_scan_max = 64;
        if (cfg_pgsp_scan_max > 65528) cfg_pgsp_scan_max = 65528;
        if (cfg_scout < 0) cfg_scout = 0;
        if (cfg_scout > 3) cfg_scout = 3;

        if (target_proc) {
            const char *pr = getenv("FA_PGSP_RECORD");
            const char *pp = getenv("FA_PGSP_REPLAY");
            if (pr && pr[0]) {
                snprintf(cfg_pgsp_record_buf, sizeof(cfg_pgsp_record_buf), "%s", pr);
                cfg_pgsp_record = cfg_pgsp_record_buf;
                int samples = env_flag("FA_PGSP_TRACE", 0);
                if (samples > 0 && samples <= 8 && cfg_pgsp_hops == 0) {
                    pgsp_trace.limit = (uint8_t)samples;
                }
            }
            if (pp && pp[0] && !cfg_pgsp_record) {
                snprintf(cfg_pgsp_replay_buf, sizeof(cfg_pgsp_replay_buf), "%s", pp);
                cfg_pgsp_replay = cfg_pgsp_replay_buf;
                int tight = env_flag("FA_PGSP_TIGHT", 0);
                if (tight == 16 || tight == 32) cfg_pgsp_tight = tight;
            }
        }
        if (cfg_cb_batch < 8) cfg_cb_batch = 8;
        if (cfg_cb_batch > 128) cfg_cb_batch = 128;
        if (cfg_cb_d1 < 0) cfg_cb_d1 = 0;
        if (cfg_cb_d2 < 0) cfg_cb_d2 = 0;
        if (cfg_cb_d3 < 0) cfg_cb_d3 = 0;
        if (cfg_cb_d2 > cfg_cb_d1) cfg_cb_d2 = cfg_cb_d1;
        if (cfg_cb_d3 > cfg_cb_d2) cfg_cb_d3 = cfg_cb_d2;
        cfg_target_proc  = target_proc;
        cfg_stats        = target_proc ? env_flag("FA_STATS", 0) : 0;

        for (int c = 0; c < CAT_COUNT; c++) {
            for (int k = 0; k < MAX_CLASSES; k++) cat_arena[c][k] = 0xFFFFU;
        }

        if (cfg_pc_shift < 0) cfg_pc_shift = 0;
        if (cfg_pc_shift > 16) cfg_pc_shift = 16;
        if (cfg_color_kb < 0) cfg_color_kb = 0;
        if (cfg_color_kb > 60) cfg_color_kb = 60;

        if (cfg_pool_gb < 0) {
            cfg_pool_gb = 0;
        } else if (cfg_pool_gb == 0) {
            cfg_pool_gb = target_proc ? detect_free_1gb_hugepages() : 0;
        }
        if ((uint64_t)cfg_pool_gb > MAX_POOL_GB) cfg_pool_gb = (int)MAX_POOL_GB;

        meta_pool = (uint8_t *)mmap_2m_aligned(META_POOL_BYTES, target_proc);
        pc_table  = (PcSite *)mmap_2m_aligned(PC_TABLE_SIZE * sizeof(PcSite), target_proc);
        if (cfg_sym) {
            func_arena_table = (FuncArenaEntry *)mmap_2m_aligned(FUNC_ARENA_SIZE * sizeof(FuncArenaEntry), target_proc);
        }
        if (!pc_table) cfg_promote = 0;

        const Elf64_Phdr *phdr = (const Elf64_Phdr *)getauxval(AT_PHDR);
        unsigned long phnum = getauxval(AT_PHNUM);
        if (phdr && phnum > 0) {
            int found_bias = 0;
            for (unsigned long i = 0; i < phnum; i++) {
                if (phdr[i].p_type == PT_PHDR) {
                    exe_load_bias = (uintptr_t)phdr - (uintptr_t)phdr[i].p_vaddr;
                    found_bias = 1;
                    break;
                }
            }
            if (found_bias) {
                for (unsigned long i = 0; i < phnum; i++) {
                    if (phdr[i].p_type == PT_LOAD && (phdr[i].p_flags & PF_X) != 0 &&
                        exe_x_count < 4) {
                        exe_x_start[exe_x_count] = exe_load_bias + (uintptr_t)phdr[i].p_vaddr;
                        exe_x_end[exe_x_count]   = exe_x_start[exe_x_count] + (uintptr_t)phdr[i].p_memsz;
                        exe_x_count++;
                    }
                }
            }
        }
        sym_init();

        if (cfg_pgsp_record) {
            void *tab = mmap(NULL, (size_t)MAX_PAGES * sizeof(uint32_t *),
                             PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            if (tab != MAP_FAILED) {
                pgsp_slab_ord = (uint32_t **)tab;
                pgsp_rec_active = 1;
            }
        } else if (cfg_pgsp_replay) {
            int pfd = open(cfg_pgsp_replay, O_RDONLY | O_CLOEXEC);
            if (pfd >= 0) {
                struct stat pst;
                if (fstat(pfd, &pst) == 0 && pst.st_size >= (off_t)sizeof(PgspFileHeader)) {
                    size_t fsz = (size_t)pst.st_size;
                    void *pmap = mmap(NULL, fsz, PROT_READ, MAP_PRIVATE, pfd, 0);
                    if (pmap != MAP_FAILED) {
                        const PgspFileHeader *hdr = (const PgspFileHeader *)pmap;
                        if (hdr->magic == PGSP_MAGIC && hdr->version == PGSP_VERSION &&
                            hdr->num_entries > 0 &&
                            (exe_build_id[0] != '\0' && strncmp(hdr->build_id, exe_build_id, 64) == 0) &&
                            sizeof(PgspFileHeader) + (size_t)hdr->num_entries * sizeof(PgspArenaEntry) <= fsz) {
                            pgsp_file_base   = (const uint8_t *)pmap;
                            pgsp_file_size   = fsz;
                            pgsp_entries     = (const PgspArenaEntry *)((const uint8_t *)pmap + sizeof(PgspFileHeader));
                            pgsp_num_entries = hdr->num_entries;
                        } else {
                            munmap(pmap, fsz);
                        }
                    }
                }
                close(pfd);
            }
        }

        size_t test_pool_bytes = 0;
#ifdef FA_TESTING
        test_fail_huge = env_flag("FA_TEST_FAIL_HUGE", 0);
        int test_pool_mb = env_flag("FA_TEST_POOL_MB", 0);
        if (test_pool_mb > (int)(MAX_POOL_GB << 10)) test_pool_mb = (int)(MAX_POOL_GB << 10);
        if (test_pool_mb > 0) test_pool_bytes = (size_t)test_pool_mb << 20;
#endif

        uint8_t *base = NULL;
        size_t mapped_sz = 0;
        if (target_proc) {
            static const uint64_t try_gb[] = { MAX_POOL_GB, 64ULL, 32ULL, 16ULL, 8ULL, 4ULL, 1ULL };
            size_t align_1g = 1ULL << 30;
            for (size_t i = 0; i < sizeof(try_gb) / sizeof(try_gb[0]); i++) {
                size_t total_sz = test_pool_bytes ? test_pool_bytes : (size_t)try_gb[i] << 30;
                void *raw = mmap(NULL, total_sz + align_1g, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
                if (raw != MAP_FAILED) {
                    uintptr_t raw_addr = (uintptr_t)raw;
                    uintptr_t aligned  = (raw_addr + align_1g - 1ULL) & ~(align_1g - 1ULL);
                    size_t lead_trim   = aligned - raw_addr;
                    size_t trail_trim  = align_1g - lead_trim;
                    if (lead_trim > 0)  munmap((void *)raw_addr, lead_trim);
                    if (trail_trim > 0) munmap((void *)(aligned + total_sz), trail_trim);
                    base = (uint8_t *)aligned;
                    mapped_sz = total_sz;
                    madvise(base, mapped_sz, MADV_HUGEPAGE);
                    break;
                }
            }
        }
        if (!base) {
            static const size_t try_sz[] = { 4ULL << 30, 1ULL << 30, 256ULL << 20, 64ULL << 20 };
            for (size_t i = 0; i < sizeof(try_sz) / sizeof(try_sz[0]); i++) {
                void *p = mmap_2m_aligned(try_sz[i], target_proc);
                if (p) {
                    base = (uint8_t *)p;
                    mapped_sz = try_sz[i];
                    break;
                }
            }
            cfg_pool_gb = 0;
        }

        if (base) {
            size_t pm_bytes = (mapped_sz >> PAGE_SHIFT) * sizeof(PageMeta);
            page_metas = (PageMeta *)mmap_2m_aligned(pm_bytes, target_proc);
            if (!page_metas) {
                munmap(base, mapped_sz);
                base = NULL;
                mapped_sz = 0;
            }
        }
        uint32_t mapped_gb = (uint32_t)(mapped_sz >> 30);
        if ((uint32_t)cfg_pool_gb > mapped_gb) cfg_pool_gb = (int)mapped_gb;

        for (uint32_t s = 0; s < MAX_POOL_GB; s++) {
            slice_state[s] = (s < (uint32_t)cfg_pool_gb) ? 0 : 2;
        }
        pool_huge_budget = (size_t)cfg_pool_gb << 30;
        pool_huge_failed = (cfg_pool_gb <= 0) ? 1 : 0;

        for (uint32_t i = 0; i < 9; i++) {
            aligned_arena_id[i] = 0xFFFFU;
        }

        pool_total_pages = (uint32_t)(mapped_sz >> PAGE_SHIFT);
        pgsp_plan_configure();
        cold_start_page = 0;
        pgsp_cold_start_page = 0;
        pool_hot_hw = 0;
        if (cfg_tier > 0 && target_proc) {
            if (cfg_pool_gb > 0) {
                uint32_t hot_gb = (uint32_t)cfg_pool_gb;
                uint32_t cp = hot_gb << 14;
                if (cp < pool_total_pages) cold_start_page = cp;
            } else if (pool_total_pages >= (32U << 14)) {
                cold_start_page = 16U << 14;
            }
        }
        if (cfg_pgsp_cold_tier > 0 && target_proc && cfg_pool_gb > 0) {
            uint32_t hot_gb = (uint32_t)cfg_pool_gb;
            uint32_t cp = hot_gb << 14;
            if (cp < pool_total_pages) pgsp_cold_start_page = cp;
        }
        pgsp_zone1_start_page = 0;
        pgsp_zone2_start_page = 0;
        if (cfg_pgsp_hot_slice > 0 && pgsp_entries && pgsp_num_entries > 0 && target_proc) {
            uint64_t tot_hot_p = 0, tot_cold_p = 0;
            const size_t slab_bytes = 32ULL << PAGE_SHIFT; // 2 MiB
            for (uint32_t i = 0; i < pgsp_num_entries; i++) {
                const PgspArenaEntry *ent = &pgsp_entries[i];
                if (ent->slot_size == 0U || ent->total_ord == 0U) continue;
                size_t min_slack = (cfg_color_kb > 0) ? ((size_t)cfg_color_kb << 10) : 0ULL;
                if (cfg_even_color) {
                    uint32_t s = ent->slot_size;
                    if (s >= 192U && (s & 63U) == 0 && (((s >> 6) & 1U) == 1U)) min_slack = 0ULL;
                }
                size_t max_slack = (slab_bytes >> 4) & ~63ULL;
                if (min_slack > max_slack) min_slack = max_slack;
                uint32_t nslots = (uint32_t)((slab_bytes - min_slack) / ent->slot_size);
                if (nslots == 0U) continue;
                uint64_t nslabs = ((uint64_t)ent->total_ord + (uint64_t)nslots - 1ULL) / (uint64_t)nslots;
                uint64_t hslabs = ((uint64_t)ent->ranked_cnt + (uint64_t)nslots - 1ULL) / (uint64_t)nslots;
                if (hslabs > nslabs) hslabs = nslabs;
                tot_hot_p  += hslabs * 32ULL;
                tot_cold_p += (nslabs - hslabs) * 32ULL;
            }
            if (tot_hot_p > 0ULL && tot_hot_p + 512ULL < (uint64_t)(pool_total_pages >> 1)) {
                pgsp_zone1_start_page = (uint32_t)((tot_hot_p + 256ULL + 255ULL) & ~255ULL);
            }
            if (cfg_pgsp_cold_tier > 0 && pgsp_cold_start_page > 0U) {
                pgsp_zone2_start_page = pgsp_cold_start_page;
            } else if (cfg_pgsp_hot_slice == 1 && pgsp_zone1_start_page > 0U) {
                // Gap-free 2-zone hot-first packing: hot PGSP slabs pack densely in [0..zone1)
                // and all remaining slabs (Zone 1 unprofiled + cold PGSP) start contiguously
                // immediately at zone1 with zero virtual gap and zero extra 1 GiB slices.
                pgsp_zone2_start_page = pgsp_zone1_start_page;
            } else if (tot_cold_p > 0ULL && pgsp_zone1_start_page > 0U) {
                if (cfg_pool_gb > 0) {
                    uint32_t huge_p = (uint32_t)cfg_pool_gb << 14;
                    if ((uint64_t)pgsp_zone1_start_page + tot_cold_p + (2ULL << 14) <= (uint64_t)huge_p) {
                        pgsp_zone2_start_page = (uint32_t)(((uint64_t)huge_p - tot_cold_p) & ~31ULL);
                    } else {
                        uint32_t z2 = pgsp_zone1_start_page + (2U << 14);
                        if (huge_p > (1U << 14) && z2 < huge_p - (1U << 14)) {
                            z2 = huge_p - (1U << 14);
                        }
                        if (z2 < pool_total_pages) pgsp_zone2_start_page = z2 & ~31U;
                    }
                } else {
                    uint32_t z2 = pgsp_zone1_start_page + (4U << 14);
                    if (z2 < pool_total_pages) pgsp_zone2_start_page = z2 & ~31U;
                }
            }
        }
        page_bm_set_range(0, pool_total_pages);

        if (base && !cfg_lazy && cfg_pool_gb > 0) {
            pool_base = base;
            uint32_t max_s = (uint32_t)cfg_pool_gb - 1U;
            if (materialize_1g_slices(0, max_s) != 0) {
                for (uint32_t s = 0; s <= max_s; s++) {
                    if (__atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE) == 3) {
                        uint32_t sb = s << 14;
                        uint32_t se = sb + (1U << 14);
                        if (se > pool_total_pages) se = pool_total_pages;
                        if (se > sb) page_bm_clear_range(sb, se - sb);
                    }
                }
            }
        }

        uint32_t raw_slots[] = {
            16,
            32,
            cfg_a48 ? 64 : 48,
            64,
            80,
            96,
            112,
            128,
            144,
            160,
            176,
            192,
            208,
            224,
            240,
            256,
            288,
            304,
            320,
            336,
            352,
            384,
            416,
            448,
            480,
            496,
            cfg_color ? 576 : 512,
            cfg_a600 ? 640 : 608,
            640,
            704,
            768,
            896,
            cfg_color ? 1088 : 1024,
            1216,
            1280,
            cfg_odd64 ? 1472 : 1280,
            1536,
            cfg_odd64 ? 1728 : 1536,
            1792,
            1920,
            cfg_color ? 2112 : 2048,
            cfg_tight_big ? 2128 : (cfg_color ? 2240 : 2176),
            2432,
            cfg_color ? 2624 : 2560,
            2880,
            3136,
            cfg_color ? 3648 : 3584,
            cfg_color ? 4160 : 4096,
            cfg_tight_big ? 4640 : 4672,
            4864,
            cfg_color ? 5184 : 5120,
            5696,
            6208,
            cfg_color ? 8256 : 8192,
            9792,
            12352,
            cfg_color ? 16448 : 16384,
            19520,
            24640,
            32832
        };

        uint32_t nraw = (uint32_t)(sizeof(raw_slots) / sizeof(raw_slots[0]));
        num_classes = 0;

        if (cfg_allow_8b) {
            class_8b = 0;
            class_slots[num_classes++] = 8;
        }

        for (uint32_t i = 0; i < nraw; i++) {
            uint32_t s = raw_slots[i];
            if (cfg_align64 >= 2 && s >= 192U && (s & 63U) != 0) {
                s = (s + 63U) & ~63U;
            } else if (cfg_align64 >= 1 && s >= 240U && (s & 63U) != 0) {
                s = (s + 63U) & ~63U;
            }
            if (cfg_color && (s == 512U || s == 1024U || s == 2048U || s == 4096U)) {
                s += 64U;
            }
            if (cfg_odd64 >= 2 && s >= 256U && (s & 63U) == 0 && ((s >> 6) & 1U) == 0) {
                s += 64U;
            } else if (cfg_odd64 >= 1 && s >= 512U && (s & 63U) == 0 && ((s >> 6) & 1U) == 0) {
                s += 64U;
            }
            if (num_classes > 0 && s <= class_slots[num_classes - 1]) continue;
            class_slots[num_classes++] = s;
        }

        for (uint32_t c = 0; c < num_classes; c++) {
            nursery_arena[c] = (uint16_t)c;
            init_arena((uint16_t)c, (uint8_t)c, class_slots[c], 0, 1);
        }
        next_arena = (uint16_t)num_classes;

        uint32_t cur_c = (class_8b == 0) ? 1U : 0U;
        size_lut[0] = (uint8_t)cur_c;
        for (uint32_t q = 1; q <= MAX_LUT_IDX; q++) {
            uint32_t max_req = q << 4;
            while (cur_c < num_classes && class_slots[cur_c] < max_req) {
                cur_c++;
            }
            size_lut[q] = (cur_c < num_classes) ? (uint8_t)cur_c : 0xFF;
        }

        pool_base = base;
        __atomic_store_n(&pool_size, mapped_sz, __ATOMIC_RELEASE);
        int cfg_inherit       = env_flag("FA_INHERIT",       0);
        int cfg_inherit_stats = env_flag("FA_INHERIT_STATS", 0);
        if (target_proc) {
            if (!cfg_inherit)       unsetenv("LD_PRELOAD");
            if (!cfg_inherit_stats) unsetenv("FA_STATS");
        }
        __atomic_store_n(&init_state, 2, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&init_state, __ATOMIC_ACQUIRE) != 2) {
            __builtin_ia32_pause();
        }
    }
}

static void atfork_prepare(void) {
    futex_lock(&pgsp_rec_lock);
    futex_lock(&scout_init_lock);
    fa_pin_atfork_prepare();
    futex_lock(&pc_lock);
    uint16_t n = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);
    atfork_arena_count = n;
    for (uint16_t i = 0; i < n; i++) {
        futex_lock(&arenas[i].lock);
    }
    futex_lock(&huge_lock);
    futex_lock(&pool_lock);
    futex_lock(&meta_lock);
    futex_lock(&os_lock);
}

static void atfork_parent(void) {
    futex_unlock(&os_lock);
    futex_unlock(&meta_lock);
    futex_unlock(&pool_lock);
    futex_unlock(&huge_lock);
    for (uint16_t i = atfork_arena_count; i > 0; i--) {
        futex_unlock(&arenas[i - 1U].lock);
    }
    futex_unlock(&pc_lock);
    fa_pin_atfork_parent();
    futex_unlock(&scout_init_lock);
    futex_unlock(&pgsp_rec_lock);
}

static void atfork_child(void) {
    __atomic_store_n(&os_lock, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&meta_lock, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pool_lock, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&huge_lock, 0, __ATOMIC_RELEASE);
    for (uint16_t i = atfork_arena_count; i > 0; i--) {
        __atomic_store_n(&arenas[i - 1U].lock, 0, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&pc_lock, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_init_lock, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pgsp_rec_lock, 0, __ATOMIC_RELEASE);
    fa_pin_atfork_child();
    tls_surf_shard = 0U;
    scout_atfork_child();
}

__attribute__((constructor))
static void on_load(void) {
    tls_is_main = 1;
    ensure_init();
    fa_pin_init();
    if (cfg_target_proc && (pgsp_rec_active || cfg_cb_opt > 0 || cfg_tl_opt > 0 || cfg_scout > 0 || cfg_pin_threads > 0)) {
        fa_factorio_discover();
    }
    // When installed, worker zero in the replacement owns CBM recording.
    // Otherwise install_pgsp_hooks can still wrap the original update.
    install_cbm_detour();
    if (pgsp_rec_active) {
        install_pgsp_hooks();
    } else {
        install_tl_detour();
        install_scout_hook();
    }
    install_pin_hook();
    remap_exe_huge_segments();
    if (cfg_wtls && pthread_key_create(&wtls_key, wtls_flush_thread) == 0) {
        __atomic_store_n(&wtls_key_ready, 1, __ATOMIC_RELEASE);
    }
    pthread_atfork(atfork_prepare, atfork_parent, atfork_child);
}

__attribute__((destructor))
static void on_exit_stats(void) {
    scout_shutdown();
    if ((uintptr_t)tls_wtls_ptr > 1ULL) {
        if (__atomic_load_n(&wtls_key_ready, __ATOMIC_ACQUIRE)) {
            pthread_setspecific(wtls_key, NULL);
        }
        wtls_flush_thread(tls_wtls_ptr);
    }
    if (pgsp_rec_active) {
        pgsp_write_profile();
    }
    if (!cfg_stats) return;
    if (pgsp_entries) {
        char pbuf[160];
        int pn = snprintf(pbuf, sizeof(pbuf),
            "[FA PGSP] replayed %u/%u arenas (completed=%u)\n",
            __atomic_load_n(&pgsp_replay_matched, __ATOMIC_RELAXED),
            pgsp_num_entries,
            __atomic_load_n(&pgsp_replay_done, __ATOMIC_RELAXED));
        fa_write_stderr_sn(pbuf, sizeof(pbuf), pn);
        if (cfg_pgsp_tight) {
            uint16_t count = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);
            for (uint16_t i = 0; i < count; ++i) {
                if (!pgsp_tight_expected[i]) continue;
                pn = snprintf(pbuf, sizeof(pbuf),
                    "[FA PGSP TIGHT] sym=0x%llx stride=%u->%u placed=%u/%u skipped=%u\n",
                    (unsigned long long)arena_sym_start[i], class_slots[arenas[i].base_class],
                    arenas[i].slot_size, __atomic_load_n(&pgsp_tight_placed[i], __ATOMIC_RELAXED),
                    pgsp_tight_expected[i], __atomic_load_n(&pgsp_tight_skipped[i], __ATOMIC_RELAXED));
                fa_write_stderr_sn(pbuf, sizeof(pbuf), pn);
            }
        }
    }
    char dbuf[512];
    fa_discover_format_stats(dbuf, sizeof(dbuf));
    if (dbuf[0]) fa_write_stderr(dbuf, strlen(dbuf));
    if (tl_detour_active) tl_print_stats();
    char sbuf[1024];
    scout_format_stats(sbuf, sizeof(sbuf));
    if (sbuf[0]) fa_write_stderr(sbuf, strlen(sbuf));
    char pinbuf[192];
    fa_pin_format_stats(pinbuf, sizeof(pinbuf));
    if (pinbuf[0]) fa_write_stderr(pinbuf, strlen(pinbuf));

    int is_1gb = __atomic_load_n(&pool_is_1gb, __ATOMIC_RELAXED);
    size_t hbytes = __atomic_load_n(&pool_huge_bytes, __ATOMIC_RELAXED);
    size_t psize = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    uint32_t ppeak = __atomic_load_n(&pool_peak_pages, __ATOMIC_RELAXED);
    uint32_t phw = __atomic_load_n(&pool_high_water, __ATOMIC_RELAXED);
    uint32_t phot = __atomic_load_n(&pool_hot_hw, __ATOMIC_RELAXED);
    uint32_t eff_cold = cold_start_page ? cold_start_page : pgsp_cold_start_page;
    uint32_t pcold = (eff_cold > 0 && phw > eff_cold) ? (phw - eff_cold) : 0U;
    size_t mbump = __atomic_load_n(&meta_bump, __ATOMIC_ACQUIRE);
    uint16_t na = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);

    char buf[2560];
    int pos = snprintf(buf, sizeof(buf),
        "\n[FA] huge: %.1f GiB (%s) / %.1f GiB virtual | peak-live: %.1f MiB | hot-hw: %.1f MiB | cold-hw: %.1f MiB | high-water: %.1f MiB | meta: %.1f MiB | arenas: %u/%u | wrap-misses: %u | "
        "flags: lazy=%d a64=%d odd64=%d pcsh=%d ckb=%d ecol=%d hyst=%d wtls=%d nf=%d sym=%d(%u funcs) symcat=%d sshard=%d tier=%d htext=%d(%.0fM) cb=%d(b=%d,%d/%d/%d,on=%d) cbw=%d(state=0x%x) tl=%d(b=%d,on=%d) scout=%d(on=%d,mgr=%d,thr=%d) pin=%d(on=%d,cpu=%d) pghops=%d pgext=%d pgchk=%d pgcold=%d pghs=%d build=%s\n",
        (double)(is_1gb ? hbytes : psize) / (1024.0 * 1024.0 * 1024.0),
        is_1gb ? "1GiB hugetlb" : "2MiB THP",
        (double)psize / (1024.0 * 1024.0 * 1024.0),
        (double)ppeak * 0.0625,
        (double)phot * 0.0625,
        (double)pcold * 0.0625,
        (double)phw * 0.0625,
        (double)mbump / (1024.0 * 1024.0),
        na, MAX_ARENAS,
        __atomic_load_n(&stat_wrap_misses, __ATOMIC_RELAXED),
        cfg_lazy, cfg_align64, cfg_odd64, cfg_pc_shift, cfg_color_kb,
        cfg_even_color, cfg_recycle_hyst, cfg_wtls, cfg_next_fit,
        cfg_sym, sym_count, cfg_sym_cat, cfg_surf_shard, cfg_tier,
        cfg_huge_text, (double)huge_text_bytes / (1024.0 * 1024.0),
        cfg_cb_opt, cfg_cb_batch, cfg_cb_d1, cfg_cb_d2, cfg_cb_d3, cb_detour_active,
        cb_write_active, fa_cbm.goocb_state_off,
        cfg_tl_opt, cfg_tl_batch, tl_detour_active,
        cfg_scout, scout_detour_active, cfg_scout_mgr, cfg_scout_threads,
        cfg_pin_threads, fa_pin_is_enabled(), fa_pin_main_cpu(),
        cfg_pgsp_hops, cfg_pgsp_ext, cfg_pgsp_chunk, cfg_pgsp_cold_tier, cfg_pgsp_hot_slice,
        exe_build_id[0] ? exe_build_id : "none");
    fa_write_stderr_sn(buf, sizeof(buf), pos);

    if (cfg_sym && sym_count > 0) {
        uint32_t cat_arenas[CAT_COUNT] = {0};
        uint32_t cat_sites[CAT_COUNT]  = {0};
        uint64_t cat_pk[CAT_COUNT]     = {0};
        uint64_t cat_lv[CAT_COUNT]     = {0};
        for (uint16_t a = 0; a < na; a++) {
            uint32_t pk = __atomic_load_n(&arenas[a].peak_pages, __ATOMIC_RELAXED);
            if (pk == 0) continue;
            uint8_t c = arena_cat[a];
            if (c >= CAT_COUNT) c = CAT_NONE;
            cat_arenas[c]++;
            cat_sites[c] += arena_site_count[a];
            cat_pk[c]    += pk;
            cat_lv[c]    += __atomic_load_n(&arenas[a].live_pages, __ATOMIC_RELAXED);
        }
        int printed_hdr = 0;
        for (int c = 1; c < CAT_COUNT; c++) {
            if (cat_pk[c] == 0) continue;
            if (!printed_hdr) {
                const char *hdr = "  [FA categories]\n";
                fa_write_stderr(hdr, strlen(hdr));
                printed_hdr = 1;
            }
            int n = snprintf(buf, sizeof(buf),
                "    %-18s | arenas=%3u sites=%3u | peak=%6.1f MiB (end=%5.1f MiB)\n",
                cat_names[c], cat_arenas[c], cat_sites[c],
                (double)cat_pk[c] * 0.0625, (double)cat_lv[c] * 0.0625);
            fa_write_stderr_sn(buf, sizeof(buf), n);
        }
    }

    int max_show = (cfg_stats >= 2) ? 128 : 25;
    uint16_t top[128];
    int top_n = 0;
    for (uint16_t a = 0; a < na; a++) {
        uint32_t pk_pages = __atomic_load_n(&arenas[a].peak_pages, __ATOMIC_RELAXED);
        if (pk_pages == 0) continue;
        if (cfg_stats >= 2 && pk_pages < 4U) continue;
        int ins;
        if (top_n == max_show) {
            if (pk_pages <= __atomic_load_n(&arenas[top[max_show - 1]].peak_pages, __ATOMIC_RELAXED)) continue;
            ins = max_show - 1;
        } else {
            ins = top_n++;
        }
        while (ins > 0 && pk_pages > __atomic_load_n(&arenas[top[ins - 1]].peak_pages, __ATOMIC_RELAXED)) {
            top[ins] = top[ins - 1];
            ins--;
        }
        top[ins] = a;
    }
    for (int i = 0; i < top_n; i++) {
        Arena *a = &arenas[top[i]];
        double pk_mib   = (double)__atomic_load_n(&a->peak_pages, __ATOMIC_RELAXED) * 0.0625;
        double live_mib = (double)__atomic_load_n(&a->live_pages, __ATOMIC_RELAXED) * 0.0625;
        uintptr_t rel_pc = a->caller_pc;
        if (exe_load_bias && rel_pc >= exe_load_bias && rel_pc < exe_load_bias + (256ULL << 20)) {
            rel_pc -= exe_load_bias;
        }
        uint8_t c = arena_cat[top[i]];
        if (c >= CAT_COUNT) c = CAT_NONE;
        char sym_buf[96];
        sym_buf[0] = '\0';
        const char *sname = sym_name_at(arena_sym_off[top[i]]);
        if (sname) format_sym_name(sname, sym_buf, sizeof(sym_buf));
        int n = snprintf(buf, sizeof(buf),
            "  #%2d slot=%5u B | peak=%6.1f MiB (end=%5.1f MiB) | %s sites=%3u [%c %-14s] pc=0x%lx%s%s\n",
            i + 1, a->slot_size, pk_mib, live_mib,
            a->is_nursery ? "nursery" : "dedic  ",
            arena_site_count[top[i]],
            (arena_tier[top[i]] == TIER_COLD) ? 'C' : 'H',
            cat_names[c], (unsigned long)rel_pc,
            sym_buf[0] ? " " : "", sym_buf);
        fa_write_stderr_sn(buf, sizeof(buf), n);
    }
}

static inline uint16_t lookup_or_promote_arena(int bclass, uintptr_t caller, uint32_t request) {
    if (cfg_promote <= 0 || !pc_table) return nursery_arena[bclass];

    int use_sym = (cfg_sym && sym_count > 0);
    uintptr_t bucket_pc = use_sym ? caller : (cfg_pc_shift ? (caller >> cfg_pc_shift) : caller);
    uint64_t shard_tag = (__builtin_expect(cfg_surf_shard > 0 && tls_surf_shard != 0U, 0))
                             ? (uint64_t)tls_surf_shard
                             : 0ULL;
    uint64_t key = (((uint64_t)(uint32_t)(bclass + 1)) << 48) |
                   ((shard_tag << 44) ^ ((uint64_t)bucket_pc & 0x0000FFFFFFFFFFFFULL));
    uint64_t h64 = hash64(key);
    uint32_t tidx = (uint32_t)(h64 & (TLS_PC_CACHE_SIZE - 1));
    if (__builtin_expect(tls_pc_cache[tidx].key == key, 1)) {
        return tls_pc_cache[tidx].arena_id;
    }

    uint32_t thresh = (class_slots[bclass] > 1024U)
                        ? ((uint32_t)cfg_promote >> 2)
                        : (uint32_t)cfg_promote;
    if (thresh < 2U) thresh = 2U;

    uint32_t idx = (uint32_t)(h64 & (PC_TABLE_SIZE - 1));
    int hit_counted = 0;

    for (uint32_t pr = 0; pr < 16; pr++) {
        uint64_t k = __atomic_load_n(&pc_table[idx].key, __ATOMIC_ACQUIRE);
        if (__builtin_expect(k == key, 1)) {
            uint16_t aid = __atomic_load_n(&pc_table[idx].arena_id, __ATOMIC_ACQUIRE);
            if (__builtin_expect(aid != 0xFFFFU, 1)) {
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = aid;
                return aid;
            }
            uint32_t h = __atomic_add_fetch(&pc_table[idx].hits, 1U, __ATOMIC_RELAXED);
            hit_counted = 1;
            if (__builtin_expect(h < thresh, 1)) return nursery_arena[bclass];
            break;
        }
        if (k == 0) break;
        idx = (idx + 1U) & (PC_TABLE_SIZE - 1);
    }

    futex_lock(&pc_lock);
    idx = (uint32_t)(h64 & (PC_TABLE_SIZE - 1));
    for (uint32_t pr = 0; pr < 64; pr++) {
        uint64_t k = pc_table[idx].key;
        if (k == key) {
            if (pc_table[idx].arena_id != 0xFFFFU) {
                uint16_t aid = pc_table[idx].arena_id;
                futex_unlock(&pc_lock);
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = aid;
                return aid;
            }
            uint32_t h = hit_counted
                             ? __atomic_load_n(&pc_table[idx].hits, __ATOMIC_RELAXED)
                             : __atomic_add_fetch(&pc_table[idx].hits, 1U, __ATOMIC_RELAXED);
            if (h >= thresh) {
                uint16_t aid = 0xFFFFU;
                const SymEntry *se = use_sym ? sym_lookup(caller) : NULL;
                uint8_t disp_cat = CAT_NONE;
                uint8_t cat = CAT_NONE;
                uint8_t tier = TIER_HOT;
                uint64_t fkey = 0;

                if (se) {
                    const char *mangled = sym_name_at(se->name_off);
                    if (cfg_target_proc && mangled) {
                        disp_cat = sym_classify(mangled, class_slots[bclass]);
                        tier = sym_tier_classify(mangled);
                        if (cfg_sym_cat) cat = disp_cat;
                    }
                    if (cat != CAT_NONE) {
                        aid = cat_arena[cat][bclass];
                    } else {
                        fkey = (((uint64_t)(uint32_t)(bclass + 1)) << 48) |
                               (se->start & 0x0000FFFFFFFFFFFFULL);
                        if (shard_tag != 0ULL && next_arena < 6144U &&
                            !(pgsp_entries && pgsp_find_entry(se->start, class_slots[bclass]) != NULL)) {
                            fkey ^= (shard_tag << 44);
                        }
                        aid = func_arena_find(fkey);
                    }
                }

                if (aid != 0xFFFFU) {
                    arena_site_count[aid]++;
                    __atomic_store_n(&pc_table[idx].arena_id, aid, __ATOMIC_RELEASE);
                    futex_unlock(&pc_lock);
                    tls_pc_cache[tidx].key = key;
                    tls_pc_cache[tidx].arena_id = aid;
                    return aid;
                }

                if (next_arena < MAX_ARENAS) {
                    aid = next_arena;
                    init_arena(aid, (uint8_t)bclass, class_slots[bclass], caller, 0);
                    if (se) {
                        arena_cat[aid]       = disp_cat;
                        arena_tier[aid]      = tier;
                        arena_sym_off[aid]   = se->name_off;
                        arena_sym_start[aid] = se->start;
                        if (cat != CAT_NONE) {
                            cat_arena[cat][bclass] = aid;
                        } else if (fkey != 0) {
                            func_arena_insert(fkey, aid);
                            if (pgsp_entries) {
                                pgsp_setup_replay_sized(aid, se->start, request);
                            }
                        }
                    }
                    __atomic_store_n(&next_arena, (uint16_t)(aid + 1U), __ATOMIC_RELEASE);
                    __atomic_store_n(&pc_table[idx].arena_id, aid, __ATOMIC_RELEASE);
                    futex_unlock(&pc_lock);
                    tls_pc_cache[tidx].key = key;
                    tls_pc_cache[tidx].arena_id = aid;
                    return aid;
                }
            }
            if (next_arena >= MAX_ARENAS) {
                __atomic_store_n(&pc_table[idx].arena_id, nursery_arena[bclass], __ATOMIC_RELEASE);
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = nursery_arena[bclass];
            }
            futex_unlock(&pc_lock);
            return nursery_arena[bclass];
        }
        if (k == 0) {
            pc_table[idx].hits = 1U;
            pc_table[idx].arena_id = 0xFFFFU;
            __atomic_store_n(&pc_table[idx].key, key, __ATOMIC_RELEASE);
            futex_unlock(&pc_lock);
            return nursery_arena[bclass];
        }
        idx = (idx + 1U) & (PC_TABLE_SIZE - 1);
    }
    futex_unlock(&pc_lock);
    return nursery_arena[bclass];
}

static uint16_t get_or_init_aligned_arena(uint32_t ai) {
    uint16_t aid = __atomic_load_n(&aligned_arena_id[ai], __ATOMIC_ACQUIRE);
    if (__builtin_expect(aid != 0xFFFFU, 1)) return aid;

    futex_lock(&pc_lock);
    aid = aligned_arena_id[ai];
    if (aid == 0xFFFFU && next_arena < MAX_ARENAS) {
        aid = next_arena;
        init_arena(aid, 0xFF, 128U << ai, 0, 1);
        arenas[aid].min_slab_pages = 1U;
        arenas[aid].no_color = 1U;
        __atomic_store_n(&next_arena, (uint16_t)(aid + 1U), __ATOMIC_RELEASE);
        __atomic_store_n(&aligned_arena_id[ai], aid, __ATOMIC_RELEASE);
    }
    futex_unlock(&pc_lock);
    return aid;
}

static void *arena_alloc_aligned(uint16_t aid, size_t req_size, int zero, size_t align) {
    // Check before WTLS too. The PC cache still names the original class
    // even after replay ends and the packed arena becomes a regular arena.
    if (__builtin_expect(cfg_pgsp_tight != 0, 0)) {
        Arena *packed = &arenas[aid];
        if (req_size > packed->slot_size ||
            (align > 16 && (packed->slot_size & (align - 1U)))) {
            if (__atomic_load_n(&arena_pgsp_active[aid], __ATOMIC_ACQUIRE)) {
                futex_lock(&packed->lock);
                PgspReplay *rs = arena_pgsp[aid];
                if (rs) {
                    // Leave this slot free but consume its ordinal so all
                    // subsequent requests retain their profiled positions.
                    uint32_t ts = rs->target_slot[rs->cur_ord++];
                    rs->slab_pending[ts / rs->slots_per_slab]--;
                    __atomic_store_n(&pgsp_tight_skipped[aid], pgsp_tight_skipped[aid] + 1U,
                                     __ATOMIC_RELAXED);
                    if (rs->cur_ord == rs->total_ord) pgsp_replay_finish(packed, aid);
                }
                futex_unlock(&packed->lock);
            }
            aid = nursery_arena[packed->base_class];
        }
    }
    if (__builtin_expect(cfg_wtls && !tls_is_main &&
                         !__atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE) &&
                         !__atomic_load_n(&arena_pgsp_active[aid], __ATOMIC_ACQUIRE), 0)) {
        WtlsCache *wc = tls_wtls_ptr;
        if ((uintptr_t)wc > 1ULL) {
            WtlsBucket *bk = &wc->b[aid & (WTLS_BUCKETS - 1)];
            if (__builtin_expect(bk->count > 0 && bk->arena_id == aid, 1)) {
                void *p = bk->ptrs[--bk->count];
                if (zero) memset(p, 0, req_size);
                return p;
            }
        }
    }

    Arena *a = &arenas[aid];
    futex_lock(&a->lock);

    if (__builtin_expect(arena_pgsp_active[aid], 0)) {
        PgspReplay *rs = arena_pgsp[aid];
        uint32_t ord = rs->cur_ord;
        uint32_t tslot = rs->target_slot[ord];
        uint32_t si = tslot / rs->slots_per_slab;
        uint32_t sl = tslot % rs->slots_per_slab;
        if (__builtin_expect(si >= rs->nslabs || sl >= rs->slots_per_slab, 0)) {
            futex_unlock(&a->lock);
            abort();
        }
        uint32_t spidx = rs->slab_pidx[si];
        if (__builtin_expect(spidx == PGSP_NO_SLAB, 0)) {
            spidx = pgsp_replay_mint(a, aid, rs, si);
        }
        if (__builtin_expect(spidx == PGSP_NO_SLAB, 0)) {
            pgsp_replay_finish(a, aid);
        } else {
            rs->cur_ord = ord + 1U;
            if (cfg_pgsp_tight && pgsp_tight_expected[aid]) {
                __atomic_store_n(&pgsp_tight_placed[aid], rs->cur_ord - pgsp_tight_skipped[aid],
                                 __ATOMIC_RELAXED);
            }
            rs->slab_pending[si]--;
            PageMeta *spm = &page_metas[spidx];
            uint64_t smask = 1ULL << (sl & 63U);
            if (__builtin_expect((spm->bm[sl >> 6] & smask) == 0ULL, 0)) {
                futex_unlock(&a->lock);
                abort();
            }
            spm->bm[sl >> 6] &= ~smask;
            spm->free_count--;
            size_t ssz = a->slot_size;
            size_t bias = spm->base_bias;
            if (rs->cur_ord == rs->total_ord) pgsp_replay_finish(a, aid);
            futex_unlock(&a->lock);
            void *p = pool_base + ((size_t)spidx << PAGE_SHIFT) + bias + (size_t)sl * ssz;
            if (zero) memset(p, 0, req_size);
            return p;
        }
    }

    uint32_t pidx;
    if (__builtin_expect(a->avail_len == 0, 0)) {
        uint32_t spages = a->min_slab_pages;
        if (cfg_geom_slab > 0 && !a->is_nursery) {
            uint32_t max_p = (cfg_geom_slab >= 2) ? 32U : 16U;
            uint32_t shift = (a->slabs_minted < 5U) ? a->slabs_minted : 5U;
            spages <<= shift;
            if (spages > max_p) spages = max_p;
        }
        uint32_t min_p = (arena_tier[aid] == TIER_COLD && cold_start_page > 0U)
                             ? cold_start_page
                             : pgsp_zone1_start_page;
        int32_t np = pool_alloc_pages_from(min_p, spages, NULL);
        if (__builtin_expect(np < 0 && spages > a->min_slab_pages, 0)) {
            spages = a->min_slab_pages;
            np = pool_alloc_pages_from(min_p, spages, NULL);
        }
        if (__builtin_expect(np < 0, 0)) {
            futex_unlock(&a->lock);
            return os_fallback_alloc(req_size, align, zero);
        }
        pidx = (uint32_t)np;
        size_t slab_bytes = (size_t)spages << PAGE_SHIFT;
        int want_ckb = (!a->no_color && cfg_color_kb > 0 && spages >= 8U);
        if (want_ckb && cfg_even_color) {
            uint32_t s = a->slot_size;
            int is_odd64 = (s >= 192U) && ((s & 63U) == 0) && (((s >> 6) & 1U) == 1U);
            if (is_odd64) want_ckb = 0;
        }
        size_t min_slack = want_ckb ? ((size_t)cfg_color_kb << 10) : 0ULL;
        size_t max_slack = (slab_bytes >> 4) & ~63ULL;
        if (min_slack > max_slack) min_slack = max_slack;

        uint32_t nslots = (uint32_t)((slab_bytes - min_slack) / a->slot_size);
        if (nslots == 0U) nslots = 1U;
        size_t tail_slack = slab_bytes - (size_t)nslots * a->slot_size;

        uint16_t bias = 0;
        if (!a->no_color && cfg_slack_col && tail_slack >= 64ULL) {
            uint32_t max_lines = (uint32_t)(tail_slack >> 6);
            if (max_lines > 1023U) max_lines = 1023U;
            uint32_t seq = a->color_seq++;
            bias = (uint16_t)(((seq * 29U) % (max_lines + 1U)) << 6);
        }

        uint32_t full_w = nslots >> 6;
        uint32_t rem_b  = nslots & 63U;
        uint32_t nwords = full_w + (rem_b ? 1U : 0U);

        PageMeta *pm = &page_metas[pidx];
        uint64_t *cur_bm = pm->bm;
        uint64_t bm_cap = cur_bm ? cur_bm[-1] : 0ULL;
        if (!cur_bm || bm_cap < nwords) {
            uint64_t *new_bm = bm_alloc_words(nwords);
            if (__builtin_expect(!new_bm, 0)) {
                futex_unlock(&a->lock);
                pool_free_pages(pidx, spages);
                return os_fallback_alloc(req_size, align, zero);
            }
            for (uint32_t i = 0; i < full_w; i++) new_bm[i] = ~0ULL;
            if (rem_b) new_bm[full_w] = (1ULL << rem_b) - 1ULL;
            __atomic_store_n(&pm->bm, new_bm, __ATOMIC_RELEASE);
            if (cur_bm) bm_retire(cur_bm);
        } else {
            for (uint32_t i = 0; i < full_w; i++) cur_bm[i] = ~0ULL;
            if (rem_b) cur_bm[full_w] = (1ULL << rem_b) - 1ULL;
        }

        pm->head_page  = pidx;
        pm->num_slots  = nslots;
        pm->free_count = nslots;
        pm->heap_pos   = 0xFFFFFFFFU;
        pm->base_bias  = bias;
        pm->hint_word  = 0;
        pm->arena_id   = aid;
        pm->slab_pages = (uint8_t)spages;

        for (uint32_t k = 1; k < spages; k++) {
            page_metas[pidx + k].head_page = pidx;
            __atomic_store_n(&page_metas[pidx + k].kind, KIND_SLAB_TAIL, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&pm->kind, KIND_SLAB_HEAD, __ATOMIC_RELEASE);
        page_live_bm_set_range(pidx, spages);

        arena_heap_push(a, pidx);
        if (a->slabs_minted < 5U) a->slabs_minted++;
        a->live_pages += spages;
        if (a->live_pages > a->peak_pages) a->peak_pages = a->live_pages;
        if (__builtin_expect(pgsp_rec_active && !a->is_nursery && pgsp_slab_ord != NULL, 0)) {
            uint32_t *old_sord = pgsp_slab_ord[pidx];
            if (old_sord && (((const PgspOrdHdr *)old_sord) - 1)->cap >= nslots) {
                memset(old_sord, 0xFF, (size_t)nslots * sizeof(uint32_t));
            } else {
                size_t new_bytes = sizeof(PgspOrdHdr) + (size_t)nslots * sizeof(uint32_t);
                uint8_t *nraw = (uint8_t *)mmap(NULL, new_bytes,
                                                PROT_READ | PROT_WRITE,
                                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (nraw != MAP_FAILED) {
                    PgspOrdHdr *nhdr = (PgspOrdHdr *)nraw;
                    nhdr->next_retired = NULL;
                    nhdr->map_bytes    = new_bytes;
                    nhdr->cap          = nslots;
                    nhdr->pad          = 0U;
                    uint32_t *nords = (uint32_t *)(nhdr + 1);
                    memset(nords, 0xFF, (size_t)nslots * sizeof(uint32_t));
                    __atomic_store_n(&pgsp_slab_ord[pidx], nords, __ATOMIC_RELEASE);
                    if (old_sord) pgsp_retire_sord(old_sord);
                } else {
                    __atomic_store_n(&pgsp_slab_ord[pidx], NULL, __ATOMIC_RELEASE);
                    if (old_sord) pgsp_retire_sord(old_sord);
                }
            }
        }
    } else {
        pidx = a->avail_heap[0];
        if (cfg_next_fit && a->cur_pidx != 0xFFFFFFFFU) {
            PageMeta *cm = &page_metas[a->cur_pidx];
            if (cm->free_count > 0U) pidx = a->cur_pidx;
        }
    }

    PageMeta *pm = &page_metas[pidx];
    uint64_t *bm = pm->bm;
    uint32_t nw = (pm->num_slots + 63U) >> 6;
    uint32_t w, b;
    if (cfg_next_fit && pidx == a->cur_pidx) {
        uint32_t s0 = a->cur_slot + 1U;
        if (s0 >= pm->num_slots) s0 = 0;
        w = s0 >> 6;
        uint64_t bits = bm[w] & (~0ULL << (s0 & 63U));
        uint32_t steps = 0;
        while (!bits) {
            if (__builtin_expect(++steps > nw, 0)) {
                futex_unlock(&a->lock);
                abort();
            }
            if (++w >= nw) w = 0;
            bits = bm[w];
        }
        b = (uint32_t)__builtin_ctzll(bits);
        bm[w] &= ~(1ULL << b);
        if (w == pm->hint_word && bm[w] == 0) pm->hint_word = (uint16_t)(w + 1U);
    } else {
        w = pm->hint_word;
        while (w < nw && bm[w] == 0) w++;
        if (__builtin_expect(w >= nw, 0)) {
            futex_unlock(&a->lock);
            abort();
        }
        uint64_t bits = bm[w];
        b = (uint32_t)__builtin_ctzll(bits);
        bm[w] = bits & (bits - 1ULL);
        pm->hint_word = (uint16_t)(bm[w] ? w : (w + 1U));
    }
    a->cur_pidx = pidx;
    a->cur_slot = (w << 6) + b;
    if (--pm->free_count == 0) {
        arena_heap_remove(a, pidx);
    }

    size_t ssz = a->slot_size;
    size_t bias = pm->base_bias;
    uint32_t slot = (w << 6) + b;
    if (__builtin_expect(pgsp_rec_active && !a->is_nursery && pgsp_slab_ord != NULL, 0)) {
        uint32_t *sord = pgsp_slab_ord[pidx];
        if (sord && slot < (((const PgspOrdHdr *)sord) - 1)->cap) {
            uint32_t ord = pgsp_rec_ord[aid]++;
            sord[slot] = ord;
        }
    }
    futex_unlock(&a->lock);

    void *p = pool_base + ((size_t)pidx << PAGE_SHIFT) + bias + (size_t)slot * ssz;
    if (zero) memset(p, 0, req_size);
    return p;
}

static inline void *arena_alloc(uint16_t aid, size_t req_size, int zero) {
    return arena_alloc_aligned(aid, req_size, zero, 16);
}

static inline int pick_base_class(size_t size) {
    if (__builtin_expect(size <= 32832ULL, 1)) {
        if (class_8b == 0 && size <= 8ULL) return 0;
        uint8_t c = size_lut[(size + 15ULL) >> 4];
        return (c == 0xFF) ? -1 : (int)c;
    }
    return -1;
}

static inline void *dispatch_alloc(size_t size, int zero, uintptr_t caller) {
    ensure_init();
    if (__builtin_expect(size > (1ULL << 46), 0)) { errno = ENOMEM; return NULL; }
    if (__builtin_expect(size == 0, 0)) size = 1;
    int bclass = pick_base_class(size);
    if (__builtin_expect(bclass < 0, 0)) {
        return large_span_alloc(size, 16, zero, caller);
    }
    uint16_t aid = lookup_or_promote_arena(bclass, caller, (uint32_t)size);
    return arena_alloc(aid, size, zero);
}

static inline void *dispatch_aligned_alloc(size_t align, size_t size, uintptr_t caller) {
    ensure_init();
    if (__builtin_expect(align == 0 || (align & (align - 1ULL)) != 0 || align > (1ULL << 30), 0)) {
        errno = EINVAL;
        return NULL;
    }
    if (__builtin_expect(size > (1ULL << 46), 0)) { errno = ENOMEM; return NULL; }
    if (__builtin_expect(size == 0, 0)) size = 1;
    if (align <= 16ULL) {
        if (align > 8ULL && size <= 8ULL) size = 16ULL;
        return dispatch_alloc(size, 0, caller);
    }
    if (align <= 64ULL && size <= 32832ULL) {
        size_t rsz = (size + align - 1ULL) & ~(align - 1ULL);
        int bclass = pick_base_class(rsz);
        while (bclass >= 0 && (uint32_t)bclass < num_classes) {
            if ((class_slots[bclass] & (align - 1ULL)) == 0) {
                uint16_t aid = lookup_or_promote_arena(bclass, caller, 0U);
                return arena_alloc_aligned(aid, size, 0, align);
            }
            bclass++;
        }
    }
    if (align > 64ULL && align <= 32768ULL && size <= 32768ULL) {
        size_t req = (size > align) ? size : align;
        if (req < 128ULL) req = 128ULL;
        uint32_t lg = 64U - (uint32_t)__builtin_clzll(req - 1ULL);
        uint32_t ai = (lg <= 7U) ? 0U : (lg - 7U);
        if (ai <= 8U) {
            uint16_t aid = get_or_init_aligned_arena(ai);
            if (aid != 0xFFFFU) {
                return arena_alloc_aligned(aid, size, 0, align);
            }
        }
    }
    return large_span_alloc(size, align, 0, caller);
}

static void arena_free_direct(uintptr_t off, uint32_t pidx, uint32_t head, PageMeta *pm) {
    uint16_t aid = __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE);
    if (__builtin_expect(aid >= MAX_ARENAS, 0)) abort();
    Arena *a = &arenas[aid];
    int recycle = 0;
    uint32_t spages = 0;

    futex_lock(&a->lock);
    uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
    if (__builtin_expect((pkind != KIND_SLAB_HEAD && pkind != KIND_SLAB_TAIL) ||
                         page_metas[pidx].head_page != head ||
                         __atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD ||
                         pm->arena_id != aid, 0)) {
        futex_unlock(&a->lock);
        abort();
    }
    spages = pm->slab_pages;
    uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
    if (__builtin_expect(off < slab_data_off, 0)) {
        futex_unlock(&a->lock);
        abort();
    }
    uintptr_t coff = off - slab_data_off;
    uint32_t slot = (uint32_t)(((uint64_t)coff * a->magic_mul) >> 40);
    if (__builtin_expect(slot >= pm->num_slots || (size_t)slot * a->slot_size != coff, 0)) {
        futex_unlock(&a->lock);
        abort();
    }
    uint32_t w = slot >> 6;
    uint32_t b = slot & 63U;
    uint64_t mask = 1ULL << b;
    if (__builtin_expect((pm->bm[w] & mask) != 0, 0)) {
        futex_unlock(&a->lock);
        abort();
    }
    pm->bm[w] |= mask;
    if (w < pm->hint_word) pm->hint_word = (uint16_t)w;
    uint32_t fc = ++pm->free_count;
    int pgsp_act = __atomic_load_n(&arena_pgsp_active[aid], __ATOMIC_RELAXED);
    if (pgsp_act) {
        if (fc == pm->num_slots) recycle = pgsp_replay_release(a, arena_pgsp[aid], head);
    } else {
        if (fc == 1U) {
            arena_heap_push(a, head);
        }
        if (fc == pm->num_slots && a->cur_pidx == head) a->cur_pidx = 0xFFFFFFFFU;
        int can_recycle_last = cfg_full_recycle && !a->is_nursery && pm->num_slots >= 32U &&
                               (!cfg_recycle_hyst || a->peak_pages > a->min_slab_pages);
        if (fc == pm->num_slots && (a->avail_len > 1U || can_recycle_last)) {
            arena_heap_remove(a, head);
            a->live_pages -= spages;
            if (a->live_pages == 0) a->slabs_minted = 0;
            page_live_bm_clear_range(head, spages);
            for (uint32_t k = 0; k < spages; k++) {
                __atomic_store_n(&page_metas[head + k].kind, KIND_FREE, __ATOMIC_RELEASE);
            }
            recycle = 1;
        }
    }
    futex_unlock(&a->lock);

    if (recycle) {
        pool_free_pages(head, spages);
    }
}

static inline void dispatch_free(void *p) {
    if (!p) return;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (__builtin_expect(off < psz, 1)) {
        uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
        uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
        if (__builtin_expect(pkind == KIND_SLAB_HEAD || pkind == KIND_SLAB_TAIL, 1)) {
            uint32_t head = page_metas[pidx].head_page;
            PageMeta *pm  = &page_metas[head];
            if (__builtin_expect(cfg_wtls && !tls_is_main, 0)) {
                if (__builtin_expect(__atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD, 0)) {
                    abort();
                }
                uint16_t aid = __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE);
                if (__builtin_expect(aid >= MAX_ARENAS, 0)) abort();
                if (__builtin_expect(!__atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE) &&
                                     !__atomic_load_n(&arena_pgsp_active[aid], __ATOMIC_ACQUIRE), 1)) {
                uint32_t ssz = arenas[aid].slot_size;
                if (ssz <= 8256U) {
                    WtlsCache *wc = wtls_get_or_init();
                    if (__builtin_expect(wc != NULL, 1)) {
                        uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
                        if (__builtin_expect(off < slab_data_off, 0)) {
                            abort();
                        }
                        uintptr_t coff = off - slab_data_off;
                        uint32_t slot = (uint32_t)(((uint64_t)coff * arenas[aid].magic_mul) >> 40);
                        if (__builtin_expect(slot >= pm->num_slots || (size_t)slot * ssz != coff, 0)) {
                            abort();
                        }
                        WtlsBucket *bk = &wc->b[aid & (WTLS_BUCKETS - 1)];
                        if (bk->count == 0) {
                            bk->arena_id = aid;
                            bk->ptrs[0] = p;
                            bk->count = 1;
                            return;
                        }
                        if (bk->arena_id == aid) {
                            for (uint16_t j = 0; j < bk->count; j++) {
                                if (__builtin_expect(bk->ptrs[j] == p, 0)) abort();
                            }
                            if (bk->count < WTLS_DEPTH) {
                                bk->ptrs[bk->count++] = p;
                                return;
                            }
                        }
                    }
                }
                }
            }
            arena_free_direct(off, pidx, head, pm);
            return;
        }

        if (pkind == KIND_LARGE_HEAD) {
            PageMeta *pm = &page_metas[pidx];
            uintptr_t expected_off = ((uintptr_t)pidx << PAGE_SHIFT) + pm->base_bias;
            if (__builtin_expect(off != expected_off, 0)) abort();
            pool_free_large(pidx);
            return;
        }
        abort();
    }
    (void)os_fallback_free(p);
}

static inline size_t query_usable_size(void *p) {
    if (!p) return 0;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (__builtin_expect(off < psz, 1)) {
        uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
        uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
        if (pkind == KIND_SLAB_HEAD || pkind == KIND_SLAB_TAIL) {
            uint32_t head = page_metas[pidx].head_page;
            PageMeta *pm  = &page_metas[head];
            if (__atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD) return 0;
            uint16_t aid = __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE);
            if (aid >= MAX_ARENAS) return 0;
            uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
            if (off < slab_data_off) return 0;
            uintptr_t coff = off - slab_data_off;
            Arena *a = &arenas[aid];
            uint32_t slot = (uint32_t)(((uint64_t)coff * a->magic_mul) >> 40);
            if (slot >= pm->num_slots || (size_t)slot * a->slot_size != coff) return 0;
            if (pm->bm && (__atomic_load_n(&pm->bm[slot >> 6], __ATOMIC_ACQUIRE) & (1ULL << (slot & 63U))) != 0) {
                return 0;
            }
            return a->slot_size;
        }
        if (pkind == KIND_LARGE_HEAD) {
            PageMeta *pm = &page_metas[pidx];
            uintptr_t expected_off = ((uintptr_t)pidx << PAGE_SHIFT) + pm->base_bias;
            if (off != expected_off) return 0;
            return ((size_t)pm->free_count << PAGE_SHIFT) - pm->base_bias;
        }
        return 0;
    }
    return os_fallback_usable(p);
}

// ============================================================================
// Exported C & C++ (Itanium ABI) Allocation Entry Points
// ============================================================================
FA_ENTRY_ATTR
void *malloc(size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_alloc(size, 0, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *calloc(size_t n, size_t size) {
    size_t total;
    if (__builtin_mul_overflow(n, size, &total)) {
        errno = ENOMEM;
        return NULL;
    }
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_alloc(total, 1, resolve_caller(fp));
}

void free(void *p) {
    dispatch_free(p);
}

void cfree(void *p) {
    dispatch_free(p);
}

size_t malloc_usable_size(void *p) {
    return query_usable_size(p);
}

int malloc_trim(size_t pad) {
    (void)pad;
    return 0;
}

int mallopt(int param, int value) {
    (void)param;
    (void)value;
    return 1;
}

__attribute__((noinline))
static void *realloc_impl(void *p, size_t size, uintptr_t caller) {
    if (!p) return dispatch_alloc(size, 0, caller);
    size_t cap = query_usable_size(p);
    if (__builtin_expect(cap == 0, 0)) abort();
    if (size == 0) {
        dispatch_free(p);
        return NULL;
    }
    if (size <= cap) return p;
    void *np = dispatch_alloc(size, 0, caller);
    if (np) {
        memcpy(np, p, cap);
        dispatch_free(p);
    }
    return np;
}

FA_ENTRY_ATTR
void *realloc(void *p, size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return realloc_impl(p, size, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *reallocarray(void *p, size_t n, size_t size) {
    size_t total;
    if (__builtin_mul_overflow(n, size, &total)) {
        errno = ENOMEM;
        return NULL;
    }
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return realloc_impl(p, total, resolve_caller(fp));
}

FA_ENTRY_ATTR
int posix_memalign(void **memptr, size_t align, size_t size) {
    if (align < sizeof(void *) || (align & (align - 1ULL)) != 0 || align > (1ULL << 30)) {
        return EINVAL;
    }
    int saved_errno = errno;
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    void *p = dispatch_aligned_alloc(align, size, resolve_caller(fp));
    errno = saved_errno;
    if (!p) return ENOMEM;
    *memptr = p;
    return 0;
}

FA_ENTRY_ATTR
void *aligned_alloc(size_t align, size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_aligned_alloc(align, size, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *memalign(size_t align, size_t size) {
    if (align < 1ULL) align = 1ULL;
    if ((align & (align - 1ULL)) != 0) {
        if (align > (1ULL << 30)) {
            errno = ENOMEM;
            return NULL;
        }
        align = 1ULL << (64U - (uint32_t)__builtin_clzll(align - 1ULL));
        if (align > (1ULL << 30)) {
            errno = ENOMEM;
            return NULL;
        }
    }
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_aligned_alloc(align, size, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *valloc(size_t size) {
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    return dispatch_aligned_alloc(4096ULL, size, resolve_caller(fp));
}

FA_ENTRY_ATTR
void *pvalloc(size_t size) {
    if (__builtin_expect(size > SIZE_MAX - 4095ULL, 0)) {
        errno = ENOMEM;
        return NULL;
    }
    uintptr_t *fp = (uintptr_t *)__builtin_frame_address(0);
    size_t rsz = (size + 4095ULL) & ~4095ULL;
    return dispatch_aligned_alloc(4096ULL, rsz ? rsz : 4096ULL, resolve_caller(fp));
}

typedef void (*fa_new_handler_t)(void);
extern fa_new_handler_t _ZSt15get_new_handlerv(void) __attribute__((weak));
extern void _ZSt17__throw_bad_allocv(void) __attribute__((weak));

static void *cpp_new_alloc(size_t s, int has_align, size_t align, uintptr_t caller) {
    if (has_align && (align == 0 || (align & (align - 1ULL)) != 0 || align > (1ULL << 30))) {
        if (_ZSt17__throw_bad_allocv) _ZSt17__throw_bad_allocv();
        abort();
    }
    int saved_errno = errno;
    for (;;) {
        void *p = has_align ? dispatch_aligned_alloc(align, s, caller)
                            : dispatch_alloc(s, 0, caller);
        if (__builtin_expect(p != NULL, 1)) {
            errno = saved_errno;
            return p;
        }
        fa_new_handler_t nh = _ZSt15get_new_handlerv ? _ZSt15get_new_handlerv() : NULL;
        if (!nh) {
            if (_ZSt17__throw_bad_allocv) _ZSt17__throw_bad_allocv();
            abort();
        }
        nh();
    }
}

void *_Znwm(size_t s) {
    return cpp_new_alloc(s, 0, 0, (uintptr_t)__builtin_return_address(0));
}
void *_Znam(size_t s) {
    return cpp_new_alloc(s, 0, 0, (uintptr_t)__builtin_return_address(0));
}
void *_ZnwmRKSt9nothrow_t(size_t s, void *nt) {
    (void)nt;
    return dispatch_alloc(s, 0, (uintptr_t)__builtin_return_address(0));
}
void *_ZnamRKSt9nothrow_t(size_t s, void *nt) {
    (void)nt;
    return dispatch_alloc(s, 0, (uintptr_t)__builtin_return_address(0));
}
void *_ZnwmSt11align_val_t(size_t s, size_t a) {
    return cpp_new_alloc(s, 1, a, (uintptr_t)__builtin_return_address(0));
}
void *_ZnamSt11align_val_t(size_t s, size_t a) {
    return cpp_new_alloc(s, 1, a, (uintptr_t)__builtin_return_address(0));
}
void *_ZnwmSt11align_val_tRKSt9nothrow_t(size_t s, size_t a, void *nt) {
    (void)nt;
    return dispatch_aligned_alloc(a, s, (uintptr_t)__builtin_return_address(0));
}
void *_ZnamSt11align_val_tRKSt9nothrow_t(size_t s, size_t a, void *nt) {
    (void)nt;
    return dispatch_aligned_alloc(a, s, (uintptr_t)__builtin_return_address(0));
}

void _ZdlPv(void *p)                                       { dispatch_free(p); }
void _ZdaPv(void *p)                                       { dispatch_free(p); }
void _ZdlPvm(void *p, size_t s)                            { (void)s; dispatch_free(p); }
void _ZdaPvm(void *p, size_t s)                            { (void)s; dispatch_free(p); }
void _ZdlPvRKSt9nothrow_t(void *p, void *nt)               { (void)nt; dispatch_free(p); }
void _ZdaPvRKSt9nothrow_t(void *p, void *nt)               { (void)nt; dispatch_free(p); }
void _ZdlPvSt11align_val_t(void *p, size_t a)              { (void)a; dispatch_free(p); }
void _ZdaPvSt11align_val_t(void *p, size_t a)              { (void)a; dispatch_free(p); }
void _ZdlPvmSt11align_val_t(void *p, size_t s, size_t a)   { (void)s; (void)a; dispatch_free(p); }
void _ZdaPvmSt11align_val_t(void *p, size_t s, size_t a)   { (void)s; (void)a; dispatch_free(p); }
void _ZdlPvSt11align_val_tRKSt9nothrow_t(void *p, size_t a, void *nt) { (void)a; (void)nt; dispatch_free(p); }
void _ZdaPvSt11align_val_tRKSt9nothrow_t(void *p, size_t a, void *nt) { (void)a; (void)nt; dispatch_free(p); }
