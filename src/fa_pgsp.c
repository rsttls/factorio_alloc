// ============================================================================
// PGSP Pass-1 Observers & Profile Writer (Zero-malloc)
// ============================================================================
typedef void (*eol_update_fn)(void *, int, void *);
typedef void (*mgr_update_fn)(void *, uint32_t);

static eol_update_fn orig_eol_update;
static mgr_update_fn orig_cbm_update;
static mgr_update_fn orig_tlm_update;
static inline int pgsp_sample_active_tick(uint32_t t) {
    return t >= (uint32_t)cfg_pgsp_start && t <= (uint32_t)cfg_pgsp_end &&
           ((t - (uint32_t)cfg_pgsp_start) % (uint32_t)cfg_pgsp_stride == 0U);
}

static inline void pgsp_retire_sord(uint32_t *old_sord) {
    if (!old_sord) return;
    PgspOrdHdr *hdr = ((PgspOrdHdr *)old_sord) - 1;
    PgspOrdHdr *cur = __atomic_load_n(&pgsp_ord_retired_head, __ATOMIC_RELAXED);
    do {
        hdr->next_retired = cur;
    } while (!__atomic_compare_exchange_n(&pgsp_ord_retired_head, &cur, hdr, 0,
                                          __ATOMIC_RELEASE, __ATOMIC_RELAXED));
}

static void pgsp_flush_retired_sord(void) {
    PgspOrdHdr *cur = __atomic_exchange_n(&pgsp_ord_retired_head, NULL, __ATOMIC_ACQ_REL);
    while (cur) {
        PgspOrdHdr *next = cur->next_retired;
        munmap(cur, cur->map_bytes);
        cur = next;
    }
}

static void pgsp_record_ptr(const void *p, uint16_t sample_id) {
    if (!p || !pgsp_slab_ord) return;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (off >= psz) return;
    uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
    uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
    if (pkind != KIND_SLAB_HEAD && pkind != KIND_SLAB_TAIL) return;
    uint32_t head = page_metas[pidx].head_page;
    PageMeta *pm = &page_metas[head];
    uint16_t aid = pm->arena_id;
    if (aid >= MAX_ARENAS || arenas[aid].is_nursery || arena_sym_start[aid] == 0) return;
    uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
    if (off < slab_data_off) return;
    uintptr_t coff = off - slab_data_off;
    uint32_t ssz = arenas[aid].slot_size;
    uint32_t slot = (uint32_t)(((uint64_t)coff * arenas[aid].magic_mul) >> 40);
    while (slot > 0 && (size_t)slot * ssz > coff) slot--;
    if (slot >= pm->num_slots) return;
    uint32_t *sord = __atomic_load_n(&pgsp_slab_ord[head], __ATOMIC_ACQUIRE);
    if (!sord || slot >= (((const PgspOrdHdr *)sord) - 1)->cap) return;
    uint32_t ord = sord[slot];
    uint32_t cap = pgsp_rec_snap_ord[aid];
    if (ord == 0xFFFFFFFFU || ord >= cap) return;

    if (!pgsp_rank_map[aid]) {
        uint32_t *rm = (uint32_t *)mmap(NULL, (size_t)cap * sizeof(uint32_t),
                                        PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        uint16_t *hc = (uint16_t *)mmap(NULL, (size_t)cap * sizeof(uint16_t),
                                        PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        uint16_t *ls = (uint16_t *)mmap(NULL, (size_t)cap * sizeof(uint16_t),
                                        PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (rm == MAP_FAILED || hc == MAP_FAILED || ls == MAP_FAILED) {
            if (rm != MAP_FAILED) munmap(rm, (size_t)cap * sizeof(uint32_t));
            if (hc != MAP_FAILED) munmap(hc, (size_t)cap * sizeof(uint16_t));
            if (ls != MAP_FAILED) munmap(ls, (size_t)cap * sizeof(uint16_t));
            return;
        }
        memset(rm, 0xFF, (size_t)cap * sizeof(uint32_t));
        pgsp_rank_map[aid]    = rm;
        pgsp_hit_cnt[aid]     = hc;
        pgsp_last_sample[aid] = ls;
    }
    if (pgsp_rank_map[aid][ord] == 0xFFFFFFFFU) {
        pgsp_rank_map[aid][ord] = pgsp_rank_next[aid]++;
    }
    if (pgsp_last_sample[aid][ord] != sample_id) {
        pgsp_last_sample[aid][ord] = sample_id;
        uint16_t h = pgsp_hit_cnt[aid][ord];
        if (h < 65535U) h++;
        pgsp_hit_cnt[aid][ord] = h;
        if (h > pgsp_max_hits[aid]) pgsp_max_hits[aid] = h;
    }
}

static void hook_eol_update(void *arr, int flag, void *iter) {
    uint32_t t = __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) && pgsp_sample_active_tick(t)) {
        uint16_t sid = (uint16_t)(((t - (uint32_t)cfg_pgsp_start) / (uint32_t)cfg_pgsp_stride) + 1U);
        size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
        uintptr_t pbase = (uintptr_t)pool_base;
        const int do_ch = cfg_pgsp_children;
        futex_lock(&pgsp_rec_lock);
        // Pass 1: record primary active entity lists in exact traversal order
        for (size_t k = 0; k < 68U; k++) {
            uint8_t *sent = (uint8_t *)arr + k * 0x58ULL;
            void *node = *(void *const *)sent;
            size_t steps = 0;
            while (node && node != sent && steps < 4000000ULL) {
                if (!ptr_in_pool(node, pbase, psz)) break;
                pgsp_record_ptr(node, sid);
                node = *(void *const *)node;
                steps++;
            }
        }
        // Pass 2: record owned subobjects and passive targets without scrambling primary order
        if (do_ch) {
            static const uint8_t ch_kinds[] = { 2U, 5U, 8U, 20U, 54U, 63U };
            for (size_t ci = 0; ci < sizeof(ch_kinds) / sizeof(ch_kinds[0]); ci++) {
                size_t k = ch_kinds[ci];
                uint8_t *sent = (uint8_t *)arr + k * 0x58ULL;
                void *node = *(void *const *)sent;
                size_t steps = 0;
                while (node && node != sent && steps < 4000000ULL) {
                    if (!ptr_in_pool(node, pbase, psz)) break;
                    const uint8_t *ent = (const uint8_t *)node - 0xb8;
                    if (ptr_in_pool(ent, pbase, psz)) {
                        if (k == 2U) {
                            const void *es  = *(const void *const *)(ent + 0x258);
                            const void *cb  = *(const void *const *)(ent + 0x260);
                            const void *dt  = *(const void *const *)(ent + 0x1d0);
                            const void *pt  = *(const void *const *)(ent + 0x198);
                            const void *dtl = *(const void *const *)(ent + 0x1f8);
                            if (ptr_in_pool(es,  pbase, psz)) pgsp_record_ptr(es,  sid);
                            if (ptr_in_pool(cb,  pbase, psz)) pgsp_record_ptr(cb,  sid);
                            if (ptr_in_pool(dt,  pbase, psz)) pgsp_record_ptr(dt,  sid);
                            if (ptr_in_pool(pt,  pbase, psz)) pgsp_record_ptr(pt,  sid);
                            if (ptr_in_pool(dtl, pbase, psz)) pgsp_record_ptr(dtl, sid);
                        } else if (k == 5U || k == 8U) {
                            const void *es  = *(const void *const *)(ent + 0x1f0);
                            const void *ii  = *(const void *const *)(ent + 0x150);
                            const void *oi  = *(const void *const *)(ent + 0x178);
                            const void *dt  = *(const void *const *)(ent + 0x280);
                            const void *fb  = *(const void *const *)(ent + 0x2f0);
                            if (ptr_in_pool(es, pbase, psz)) pgsp_record_ptr(es, sid);
                            if (ptr_in_pool(ii, pbase, psz)) pgsp_record_ptr(ii, sid);
                            if (ptr_in_pool(oi, pbase, psz)) pgsp_record_ptr(oi, sid);
                            if (ptr_in_pool(dt, pbase, psz)) pgsp_record_ptr(dt, sid);
                            if (ptr_in_pool(fb, pbase, psz)) {
                                pgsp_record_ptr(fb, sid);
                                const void *fb_arr = *(const void *const *)fb;
                                if (ptr_in_pool(fb_arr, pbase, psz)) pgsp_record_ptr(fb_arr, sid);
                            }
                        } else if (k == 20U) {
                            const void *es = *(const void *const *)(ent + 0x1a0);
                            const void *sp = *(const void *const *)(ent + 0x108);
                            const void *ii = *(const void *const *)(ent + 0x128);
                            if (ptr_in_pool(es, pbase, psz)) pgsp_record_ptr(es, sid);
                            if (ptr_in_pool(sp, pbase, psz)) pgsp_record_ptr(sp, sid);
                            if (ptr_in_pool(ii, pbase, psz)) pgsp_record_ptr(ii, sid);
                        } else if (k == 54U) {
                            const void *es = *(const void *const *)(ent + 0xd8);
                            const void *cb = *(const void *const *)(ent + 0x150);
                            if (ptr_in_pool(es, pbase, psz)) pgsp_record_ptr(es, sid);
                            if (ptr_in_pool(cb, pbase, psz)) pgsp_record_ptr(cb, sid);
                        } else if (k == 63U) {
                            const void *es = *(const void *const *)(ent + 0x140);
                            if (ptr_in_pool(es, pbase, psz)) pgsp_record_ptr(es, sid);
                        }
                    }
                    node = *(void *const *)node;
                    steps++;
                }
            }
        }
        futex_unlock(&pgsp_rec_lock);
    }
    orig_eol_update(arr, flag, iter);
}

static void hook_cbm_record(void *cbm_ptr, uint32_t worker_idx) {
    if (worker_idx == 0U) {
        uint32_t t = __atomic_add_fetch(&pgsp_tick, 1U, __ATOMIC_RELEASE);
        if (!__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) && t >= (uint32_t)cfg_pgsp_start) {
            futex_lock(&pgsp_rec_lock);
            if (!pgsp_snapped) {
                uint16_t na = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);
                for (uint16_t a = 0; a < na; a++) {
                    pgsp_rec_snap_ord[a] = __atomic_load_n(&pgsp_rec_ord[a], __ATOMIC_ACQUIRE);
                }
                __atomic_store_n(&pgsp_snapped, 1, __ATOMIC_RELEASE);
            }
            futex_unlock(&pgsp_rec_lock);
        }
        if (__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) && pgsp_sample_active_tick(t)) {
            uint16_t sid = (uint16_t)(((t - (uint32_t)cfg_pgsp_start) / (uint32_t)cfg_pgsp_stride) + 1U);
            uint8_t *cbm = (uint8_t *)cbm_ptr;
            void *const *begin = *(void *const *const *)(cbm + 0x10);
            void *const *end   = *(void *const *const *)(cbm + 0x18);
            size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
            uintptr_t pbase = (uintptr_t)pool_base;
            const int do_ch = cfg_pgsp_children;
            futex_lock(&pgsp_rec_lock);
            for (void *const *p = begin; p < end; p++) {
                void *obj = *p;
                if (!ptr_in_pool(obj, pbase, psz)) continue;
                pgsp_record_ptr(obj, sid);
                if (do_ch) {
                    uintptr_t vt = *(const uintptr_t *)obj;
                    int32_t delta = 0;
                    uint32_t is_goocb = 0;
                    cb_lookup_vt(cb_vt_cache, vt, &delta, &is_goocb);
                    if (is_goocb) {
                        const uint8_t *cb = (const uint8_t *)obj - 512;
                        if (ptr_in_pool(cb, pbase, psz)) {
                            const uint8_t *red = *(const uint8_t *const *)(cb + 0xb8);
                            if (ptr_in_pool(red, pbase, psz)) {
                                pgsp_record_ptr(red, sid);
                                const void *rsig = *(const void *const *)(red + 0x10);
                                if (ptr_in_pool(rsig, pbase, psz)) pgsp_record_ptr(rsig, sid);
                            }
                            const uint8_t *grn = *(const uint8_t *const *)(cb + 0x140);
                            if (ptr_in_pool(grn, pbase, psz)) {
                                pgsp_record_ptr(grn, sid);
                                const void *gsig = *(const void *const *)(grn + 0x10);
                                if (ptr_in_pool(gsig, pbase, psz)) pgsp_record_ptr(gsig, sid);
                            }
                        }
                    }
                }
            }
            futex_unlock(&pgsp_rec_lock);
        }
    }
    orig_cbm_update(cbm_ptr, worker_idx);
}

static void hook_tlm_record(void *tlm_ptr, uint32_t worker_idx) {
    if (worker_idx == 0U) {
        uint32_t t = __atomic_load_n(&pgsp_tick, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&pgsp_snapped, __ATOMIC_ACQUIRE) && pgsp_sample_active_tick(t)) {
            uint16_t sid = (uint16_t)(((t - (uint32_t)cfg_pgsp_start) / (uint32_t)cfg_pgsp_stride) + 1U);
            uint8_t *tlm = (uint8_t *)tlm_ptr;
            void *const *gb = *(void *const *const *)(tlm + 0x28);
            void *const *ge = *(void *const *const *)(tlm + 0x30);
            size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
            uintptr_t pbase = (uintptr_t)pool_base;
            const int do_ch = cfg_pgsp_children;
            futex_lock(&pgsp_rec_lock);
            // Pass 1: record primary active TransportLine list order
            for (void *const *gp = gb; gp < ge; gp++) {
                uint8_t *grp = (uint8_t *)(*gp);
                if (!ptr_in_pool(grp, pbase, psz)) continue;
                uint8_t *sent = grp + 0x48;
                void *node = *(void *const *)sent;
                size_t steps = 0;
                while (node && node != sent && steps < 4000000ULL) {
                    if (!ptr_in_pool(node, pbase, psz)) break;
                    pgsp_record_ptr(node, sid);
                    node = *(void *const *)node;
                    steps++;
                }
            }
            // Pass 2: record owned CompactDeque, splitters, and passive neighbor lines
            if (do_ch) {
                for (void *const *gp = gb; gp < ge; gp++) {
                    uint8_t *grp = (uint8_t *)(*gp);
                    if (!ptr_in_pool(grp, pbase, psz)) continue;
                    uint8_t *sent = grp + 0x48;
                    void *node = *(void *const *)sent;
                    size_t steps = 0;
                    while (node && node != sent && steps < 4000000ULL) {
                        if (!ptr_in_pool(node, pbase, psz)) break;
                        const uint8_t *line = (const uint8_t *)node - 0x18;
                        if (ptr_in_pool(line, pbase, psz)) {
                            const void *deq  = *(const void *const *)(line + 0x50);
                            const void *outl = *(const void *const *)(line + 0x68);
                            const void *inl  = *(const void *const *)(line + 0x70);
                            const void *ospl = *(const void *const *)(line + 0x88);
                            const void *ispl = *(const void *const *)(line + 0x90);
                            if (ptr_in_pool(deq,  pbase, psz)) pgsp_record_ptr(deq,  sid);
                            if (ptr_in_pool(outl, pbase, psz)) pgsp_record_ptr(outl, sid);
                            if (ptr_in_pool(inl,  pbase, psz)) pgsp_record_ptr(inl,  sid);
                            if (ptr_in_pool(ospl, pbase, psz)) pgsp_record_ptr(ospl, sid);
                            if (ptr_in_pool(ispl, pbase, psz)) pgsp_record_ptr(ispl, sid);
                        }
                        node = *(void *const *)node;
                        steps++;
                    }
                }
            }
            futex_unlock(&pgsp_rec_lock);
        }
    }
    orig_tlm_update(tlm_ptr, worker_idx);
}

static int install_trampoline_17(uintptr_t target_addr, const uint8_t expected[17],
                                 void *hook_fn, void **out_orig) {
    uint8_t *target = (uint8_t *)target_addr;
    if (memcmp(target, expected, 17) != 0) return 0;
    if (!pgsp_tramp_page) {
        void *tp = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tp == MAP_FAILED) return 0;
        pgsp_tramp_page = (uint8_t *)tp;
        pgsp_tramp_off = 0;
    }
    if (pgsp_tramp_off + 64U > 4096U) return 0;
    uint8_t *tr = pgsp_tramp_page + pgsp_tramp_off;
    pgsp_tramp_off += 64U;

    memcpy(tr, target, 17);
    uint8_t back[14] = {0xff, 0x25, 0, 0, 0, 0};
    uintptr_t cont = target_addr + 17ULL;
    memcpy(back + 6, &cont, 8);
    memcpy(tr + 17, back, 14);
    __builtin___clear_cache((char *)tr, (char *)(tr + 31));

    uintptr_t pg = target_addr & ~4095ULL;
    size_t mlen = ((target_addr + 14ULL) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    if (mprotect((void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    uint8_t stub[14] = {0xff, 0x25, 0, 0, 0, 0};
    uintptr_t dst = (uintptr_t)hook_fn;
    memcpy(stub + 6, &dst, 8);
    memcpy(target, stub, 14);
    __builtin___clear_cache((char *)target, (char *)(target + 14));
    mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
    *out_orig = (void *)tr;
    return 1;
}

static void install_pgsp_hooks(void) {
    if (!pgsp_rec_active || !cfg_target_proc) return;
    if (strcmp(exe_build_id, "8e96f86fca72e243949cba5b637b309aee0c84dd") != 0) return;

    static const uint8_t exp_eol[17] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
        0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x28
    };
    static const uint8_t exp_mgr[17] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
        0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x18
    };
    int ok_eol = install_trampoline_17(exe_load_bias + 0x292ea30ULL, exp_eol,
                                       (void *)&hook_eol_update, (void **)&orig_eol_update);
    int ok_cbm = install_trampoline_17(exe_load_bias + 0x26a5aa0ULL, exp_mgr,
                                       (void *)&hook_cbm_record, (void **)&orig_cbm_update);
    int ok_tlm = install_trampoline_17(exe_load_bias + 0x26a7b00ULL, exp_mgr,
                                       (void *)&hook_tlm_record, (void **)&orig_tlm_update);
    if (cfg_stats) {
        char msg[128];
        int n = snprintf(msg, sizeof(msg), "[FA PGSP] hooks installed: eol=%d cbm=%d tlm=%d\n",
                         ok_eol, ok_cbm, ok_tlm);
        if (n > 0) fa_write_stderr(msg, (size_t)n);
    }
}

static int write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t w = write(fd, p, len);
        if (w <= 0) return -1;
        p += (size_t)w;
        len -= (size_t)w;
    }
    return 0;
}

// Caller holds pgsp_rec_lock
static void pgsp_write_profile_locked(void) {
    uint16_t na = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);

    uint32_t nent = 0;
    for (uint16_t a = 0; a < na; a++) {
        uint32_t rcnt = pgsp_rank_next[a];
        uint32_t snap = pgsp_rec_snap_ord[a];
        if (rcnt >= 64U && snap >= rcnt && pgsp_rank_map[a] && arena_sym_start[a] != 0) {
            nent++;
        }
    }

    char tmp_path[sizeof(cfg_pgsp_record_buf) + 32];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%d", cfg_pgsp_record, (int)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) return;
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;

    PgspFileHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = PGSP_MAGIC;
    hdr.version = PGSP_VERSION;
    hdr.num_entries = nent;
    hdr.reserved = 0;
    if (exe_build_id[0]) {
        size_t blen = strlen(exe_build_id);
        if (blen >= sizeof(hdr.build_id)) blen = sizeof(hdr.build_id) - 1U;
        memcpy(hdr.build_id, exe_build_id, blen);
    }

    size_t entries_bytes = (size_t)nent * sizeof(PgspArenaEntry);
    PgspArenaEntry *ents = NULL;
    if (nent > 0) {
        ents = (PgspArenaEntry *)mmap(NULL, entries_bytes, PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (ents == MAP_FAILED) {
            close(fd);
            unlink(tmp_path);
            return;
        }
    }

    uint32_t cur_off = (uint32_t)(sizeof(PgspFileHeader) + entries_bytes);
    uint32_t ei = 0;
    unsigned long long tot_hot = 0, tot_ranked = 0, tot_ords = 0;
    for (uint16_t a = 0; a < na; a++) {
        uint32_t rcnt = pgsp_rank_next[a];
        uint32_t snap = pgsp_rec_snap_ord[a];
        if (!(rcnt >= 64U && snap >= rcnt && pgsp_rank_map[a] && pgsp_hit_cnt[a] && arena_sym_start[a] != 0)) continue;
        uint16_t hot_thresh = (pgsp_max_hits[a] >= 2U) ? (uint16_t)(pgsp_max_hits[a] >> 1) : 1U;
        uint32_t hcnt = 0;
        const uint32_t *rm = pgsp_rank_map[a];
        const uint16_t *hc = pgsp_hit_cnt[a];
        for (uint32_t ord = 0; ord < snap; ord++) {
            if (rm[ord] != 0xFFFFFFFFU && hc[ord] >= hot_thresh) hcnt++;
        }
        ents[ei].sym_start  = arena_sym_start[a];
        ents[ei].slot_size  = arenas[a].slot_size;
        ents[ei].total_ord  = snap;
        ents[ei].hot_cnt    = hcnt;
        ents[ei].ranked_cnt = rcnt;
        ents[ei].data_off   = cur_off;
        cur_off += snap * (uint32_t)sizeof(uint32_t);
        tot_hot    += hcnt;
        tot_ranked += rcnt;
        tot_ords   += snap;
        ei++;
    }

    int write_err = 0;
    if (write_all(fd, &hdr, sizeof(hdr)) != 0) write_err = 1;
    if (!write_err && nent > 0) {
        if (write_all(fd, ents, entries_bytes) != 0) write_err = 1;
        for (uint16_t a = 0; !write_err && a < na; a++) {
            uint32_t rcnt = pgsp_rank_next[a];
            uint32_t snap = pgsp_rec_snap_ord[a];
            if (!(rcnt >= 64U && snap >= rcnt && pgsp_rank_map[a] && pgsp_hit_cnt[a] && arena_sym_start[a] != 0)) continue;
            uint16_t hot_thresh = (pgsp_max_hits[a] >= 2U) ? (uint16_t)(pgsp_max_hits[a] >> 1) : 1U;
            size_t tbytes = (size_t)snap * sizeof(uint32_t);
            size_t rbytes = (size_t)rcnt * sizeof(uint32_t);
            uint32_t *tmap = (uint32_t *)mmap(NULL, tbytes, PROT_READ | PROT_WRITE,
                                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            uint32_t *r2o  = (uint32_t *)mmap(NULL, rbytes, PROT_READ | PROT_WRITE,
                                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (tmap == MAP_FAILED || r2o == MAP_FAILED) {
                write_err = 1;
            } else {
                const uint32_t *rm = pgsp_rank_map[a];
                const uint16_t *hc = pgsp_hit_cnt[a];
                for (uint32_t ord = 0; ord < snap; ord++) {
                    uint32_t r = rm[ord];
                    if (r != 0xFFFFFFFFU && r < rcnt) r2o[r] = ord;
                }
                uint32_t slot = 0;
                for (uint32_t r = 0; r < rcnt; r++) {
                    uint32_t ord = r2o[r];
                    if (hc[ord] >= hot_thresh) tmap[ord] = slot++;
                }
                for (uint32_t r = 0; r < rcnt; r++) {
                    uint32_t ord = r2o[r];
                    if (hc[ord] < hot_thresh) tmap[ord] = slot++;
                }
                for (uint32_t ord = 0; ord < snap; ord++) {
                    if (rm[ord] == 0xFFFFFFFFU) tmap[ord] = slot++;
                }
                if (write_all(fd, tmap, tbytes) != 0) write_err = 1;
            }
            if (tmap != MAP_FAILED) munmap(tmap, tbytes);
            if (r2o != MAP_FAILED) munmap(r2o, rbytes);
        }
    }
    if (ents) munmap(ents, entries_bytes);
    if (close(fd) != 0) write_err = 1;
    if (write_err) {
        unlink(tmp_path);
        return;
    }
    if (rename(tmp_path, cfg_pgsp_record) != 0) {
        unlink(tmp_path);
        return;
    }

    char msg[320];
    int n = snprintf(msg, sizeof(msg),
        "[FA PGSP] recorded %u arenas (ticks %d..%d stride %d ch=%d), %llu hot / %llu active / %llu total objects -> %s\n",
        nent, cfg_pgsp_start, cfg_pgsp_end, cfg_pgsp_stride, cfg_pgsp_children,
        tot_hot, tot_ranked, tot_ords, cfg_pgsp_record);
    if (n > 0) fa_write_stderr(msg, (size_t)n);
}

static void pgsp_write_profile(void) {
    if (!pgsp_rec_active || !cfg_pgsp_record) return;
    futex_lock(&pgsp_rec_lock);
    pgsp_write_profile_locked();
    __atomic_store_n(&pgsp_rec_active, 0, __ATOMIC_RELEASE);
    pgsp_flush_retired_sord();
    futex_unlock(&pgsp_rec_lock);
}

static const PgspArenaEntry *pgsp_find_entry(uint64_t sym_start, uint32_t slot_size) {
    if (!pgsp_entries || sym_start == 0) return NULL;
    for (uint32_t i = 0; i < pgsp_num_entries; i++) {
        if (pgsp_entries[i].sym_start == sym_start &&
            pgsp_entries[i].slot_size == slot_size) {
            return &pgsp_entries[i];
        }
    }
    return NULL;
}

static inline uint32_t pgsp_map_hash(const PgspReplay *rs, uint32_t pidx) {
    return (pidx * 0x9E3779B1U) >> rs->map_shift;
}

static uint32_t pgsp_replay_slab_of(const PgspReplay *rs, uint32_t pidx) {
    uint32_t mask = (1U << (32U - rs->map_shift)) - 1U;
    for (uint32_t h = pgsp_map_hash(rs, pidx);; h = (h + 1U) & mask) {
        uint32_t k = rs->map_page[h];
        if (k == pidx) return rs->map_slab[h];
        if (k == PGSP_NO_SLAB) return PGSP_NO_SLAB;
    }
}

// Caller holds the arena lock
static uint32_t pgsp_replay_mint(Arena *a, uint16_t aid, PgspReplay *rs, uint32_t si) {
    const uint32_t spages = 32U;
    uint32_t nslots = rs->slots_per_slab;
    uint32_t min_p = (cfg_pgsp_cold_tier > 0 && pgsp_cold_start_page > 0 && si >= rs->hot_slabs)
                         ? pgsp_cold_start_page
                         : 0U;
    int32_t np = pool_alloc_pages_from(min_p, spages, NULL);
    if (np < 0) return PGSP_NO_SLAB;
    uint32_t pidx = (uint32_t)np;
    uint32_t full_w = nslots >> 6;
    uint32_t rem_b  = nslots & 63U;
    uint32_t nwords = full_w + (rem_b ? 1U : 0U);
    PageMeta *pm = &page_metas[pidx];
    uint64_t bm_cap = pm->bm ? pm->bm[-1] : 0ULL;
    if (!pm->bm || bm_cap < nwords) {
        uint64_t *old_raw = pm->bm ? (pm->bm - 1) : NULL;
        size_t bm_got = 0;
        uint64_t *raw = (uint64_t *)meta_alloc((size_t)(nwords + 1U) * sizeof(uint64_t), &bm_got);
        if (!raw) {
            pool_free_pages(pidx, spages);
            return PGSP_NO_SLAB;
        }
        raw[0] = (bm_got / sizeof(uint64_t)) - 1ULL;
        pm->bm = raw + 1;
        if (old_raw) meta_free(old_raw, (size_t)(bm_cap + 1ULL) * sizeof(uint64_t));
    }
    for (uint32_t w = 0; w < full_w; w++) pm->bm[w] = ~0ULL;
    if (rem_b) pm->bm[full_w] = (1ULL << rem_b) - 1ULL;

    uint16_t bias = 0;
    if (!a->no_color && cfg_slack_col && rs->tail_slack >= 64U) {
        uint32_t max_lines = rs->tail_slack >> 6;
        if (max_lines > 1023U) max_lines = 1023U;
        uint32_t seq = a->color_seq++;
        bias = (uint16_t)(((seq * 29U) % (max_lines + 1U)) << 6);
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

    uint32_t mask = (1U << (32U - rs->map_shift)) - 1U;
    uint32_t h = pgsp_map_hash(rs, pidx);
    while (rs->map_page[h] != PGSP_NO_SLAB && rs->map_page[h] != pidx) h = (h + 1U) & mask;
    rs->map_page[h] = pidx;
    rs->map_slab[h] = (uint16_t)si;
    rs->slab_pidx[si] = pidx;

    a->live_pages += spages;
    if (a->live_pages > a->peak_pages) a->peak_pages = a->live_pages;
    return pidx;
}

// Caller holds the arena lock. Drops a fully free slab that no pending ord targets
static int pgsp_replay_release(Arena *a, PgspReplay *rs, uint32_t head) {
    uint32_t si = pgsp_replay_slab_of(rs, head);
    if (si == PGSP_NO_SLAB || rs->slab_pending[si] != 0U) return 0;
    rs->slab_pidx[si] = PGSP_NO_SLAB;
    uint32_t spg = page_metas[head].slab_pages;
    a->live_pages -= spg;
    for (uint32_t k = 0; k < spg; k++) {
        __atomic_store_n(&page_metas[head + k].kind, KIND_FREE, __ATOMIC_RELEASE);
    }
    return 1;
}

// Caller holds the arena lock. Hands the minted slabs over to the regular path
static void pgsp_replay_finish(Arena *a, uint16_t aid) {
    PgspReplay *rs = arena_pgsp[aid];
    for (uint32_t i = 0; i < rs->nslabs; i++) {
        uint32_t hp = rs->slab_pidx[i];
        if (hp == PGSP_NO_SLAB) continue;
        PageMeta *hpm = &page_metas[hp];
        if (hpm->free_count > 0U && hpm->free_count < hpm->num_slots) {
            arena_heap_push(a, hp);
        }
    }
    for (uint32_t i = 0; i < rs->nslabs; i++) {
        uint32_t hp = rs->slab_pidx[i];
        if (hp == PGSP_NO_SLAB) continue;
        PageMeta *hpm = &page_metas[hp];
        if (hpm->free_count == hpm->num_slots) {
            int can_recycle_last = cfg_full_recycle && !a->is_nursery && hpm->num_slots >= 32U &&
                                   (!cfg_recycle_hyst || a->peak_pages > a->min_slab_pages);
            if (a->avail_len > 0U || can_recycle_last) {
                uint32_t spg = hpm->slab_pages;
                a->live_pages -= spg;
                for (uint32_t k = 0; k < spg; k++) {
                    __atomic_store_n(&page_metas[hp + k].kind, KIND_FREE, __ATOMIC_RELEASE);
                }
                pool_free_pages(hp, spg);
            } else {
                arena_heap_push(a, hp);
            }
        }
    }
    if (a->live_pages == 0U) a->slabs_minted = 0U;
    __atomic_store_n(&arena_pgsp_active[aid], 0U, __ATOMIC_RELEASE);
    arena_pgsp[aid] = NULL;
    meta_free(rs, rs->meta_bytes);
    __atomic_fetch_add(&pgsp_replay_done, 1U, __ATOMIC_RELAXED);
}

static void pgsp_setup_replay_arena(uint16_t aid, uint64_t sym_start) {
    if (!pgsp_entries || sym_start == 0) return;
    Arena *a = &arenas[aid];
    const PgspArenaEntry *ent = pgsp_find_entry(sym_start, a->slot_size);
    if (!ent || ent->total_ord == 0) return;
    if (ent->data_off < sizeof(PgspFileHeader) || (ent->data_off & 3U) != 0U ||
        ent->data_off > pgsp_file_size) return;
    if ((size_t)ent->total_ord > (pgsp_file_size - (size_t)ent->data_off) / sizeof(uint32_t)) return;

    const uint32_t spages = 32U;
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
    if (nslots == 0U) return;
    size_t tail_slack = slab_bytes - (size_t)nslots * a->slot_size;

    uint32_t nslabs = (ent->total_ord + nslots - 1U) / nslots;
    if (nslabs == 0U || nslabs > 2048U) return;

    const uint32_t *tslots = (const uint32_t *)(pgsp_file_base + ent->data_off);
    uint64_t max_slots = (uint64_t)nslabs * (uint64_t)nslots;
    size_t seen_bytes = (size_t)((max_slots + 63U) >> 6) * sizeof(uint64_t);
    uint64_t *seen = (uint64_t *)mmap(NULL, seen_bytes, PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (seen == MAP_FAILED) return;
    int bad = 0;
    for (uint32_t i = 0; i < ent->total_ord; i++) {
        uint32_t t = tslots[i];
        uint64_t bit = 1ULL << (t & 63U);
        if ((uint64_t)t >= max_slots || (seen[t >> 6] & bit)) {
            bad = 1;
            break;
        }
        seen[t >> 6] |= bit;
    }
    munmap(seen, seen_bytes);
    if (bad) return;

    uint32_t map_bits = 1U;
    while ((1U << map_bits) < nslabs * 2U) map_bits++;
    uint32_t map_size = 1U << map_bits;
    size_t got = 0;
    size_t need = sizeof(PgspReplay) + (size_t)nslabs * 2U * sizeof(uint32_t) +
                  (size_t)map_size * (sizeof(uint32_t) + sizeof(uint16_t));
    PgspReplay *rs = (PgspReplay *)meta_alloc(need, &got);
    if (!rs) return;
    rs->slab_pidx    = (uint32_t *)(rs + 1);
    rs->slab_pending = rs->slab_pidx + nslabs;
    rs->map_page     = rs->slab_pending + nslabs;
    rs->map_slab     = (uint16_t *)(rs->map_page + map_size);
    rs->meta_bytes   = got;
    rs->map_shift    = 32U - map_bits;
    memset(rs->slab_pidx, 0xFF, (size_t)nslabs * sizeof(uint32_t));
    memset(rs->slab_pending, 0, (size_t)nslabs * sizeof(uint32_t));
    memset(rs->map_page, 0xFF, (size_t)map_size * sizeof(uint32_t));
    for (uint32_t i = 0; i < ent->total_ord; i++) rs->slab_pending[tslots[i] / nslots]++;

    rs->target_slot    = tslots;
    rs->nslabs         = nslabs;
    rs->slots_per_slab = nslots;
    rs->total_ord      = ent->total_ord;
    rs->cur_ord        = 0;
    rs->hot_slabs      = (ent->ranked_cnt + nslots - 1U) / nslots;
    rs->tail_slack     = (uint32_t)tail_slack;
    a->slabs_minted    = 5U;
    arena_pgsp[aid]    = rs;
    __atomic_store_n(&arena_pgsp_active[aid], 1U, __ATOMIC_RELEASE);
    __atomic_fetch_add(&pgsp_replay_matched, 1U, __ATOMIC_RELAXED);
}

