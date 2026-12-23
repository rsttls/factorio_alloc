// Test hooks for PGSP record, BFS, replay, WTLS bypass, cold tier, and error validation

static uint16_t pgsp_test_make_arena(uint32_t min_sz, uint64_t sym_start) {
    futex_lock(&pc_lock);
    uint16_t aid = next_arena;
    if (aid >= MAX_ARENAS) {
        futex_unlock(&pc_lock);
        return 0xFFFFU;
    }
    int bclass = 0;
    while (bclass < (int)num_classes && class_slots[bclass] < min_sz) bclass++;
    if (bclass >= (int)num_classes) {
        futex_unlock(&pc_lock);
        return 0xFFFFU;
    }
    init_arena(aid, (uint8_t)bclass, class_slots[bclass], 0, 0);
    arena_sym_start[aid] = sym_start;
    __atomic_store_n(&next_arena, (uint16_t)(aid + 1U), __ATOMIC_RELEASE);
    futex_unlock(&pc_lock);
    return aid;
}

static void pgsp_test_cleanup_arena_rec(uint16_t aid, uint32_t cap) {
    if (pgsp_rank_map[aid])    { munmap(pgsp_rank_map[aid], (size_t)cap * sizeof(uint32_t)); pgsp_rank_map[aid] = NULL; }
    if (pgsp_hit_cnt[aid])     { munmap(pgsp_hit_cnt[aid], (size_t)cap * sizeof(uint16_t)); pgsp_hit_cnt[aid] = NULL; }
    if (pgsp_last_sample[aid]) { munmap(pgsp_last_sample[aid], (size_t)cap * sizeof(uint16_t)); pgsp_last_sample[aid] = NULL; }
    if (pgsp_min_wave[aid])    { munmap(pgsp_min_wave[aid], (size_t)cap * sizeof(uint8_t)); pgsp_min_wave[aid] = NULL; }
    if (pgsp_fanin[aid])       { munmap(pgsp_fanin[aid], (size_t)cap * sizeof(uint16_t)); pgsp_fanin[aid] = NULL; }
    if (pgsp_fanin_sid[aid])   { munmap(pgsp_fanin_sid[aid], (size_t)cap * sizeof(uint16_t)); pgsp_fanin_sid[aid] = NULL; }
    if (pgsp_bfs_seen_sid[aid]){ munmap(pgsp_bfs_seen_sid[aid], (size_t)cap * sizeof(uint16_t)); pgsp_bfs_seen_sid[aid] = NULL; }
    pgsp_rec_map_cap[aid] = 0;
    pgsp_rank_next[aid] = 0;
    pgsp_rec_snap_ord[aid] = 0;
    pgsp_max_hits[aid] = 0;
    pgsp_has_w0[aid] = 0;
}

static int pgsp_test_bind_slab_ord(uint32_t **ord_tab, PgspOrdHdr **hdr_list, int *nhdrs,
                                   int max_hdrs, void *p, uint32_t ord) {
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
    uint32_t head = page_metas[pidx].head_page;
    PageMeta *pm = &page_metas[head];
    uint32_t ssz = arenas[pm->arena_id].slot_size;
    uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
    uint32_t slot = (uint32_t)((off - slab_data_off) / ssz);
    if (!ord_tab[head]) {
        if (*nhdrs >= max_hdrs) return 0;
        size_t ob = sizeof(PgspOrdHdr) + (size_t)pm->num_slots * sizeof(uint32_t);
        PgspOrdHdr *h = (PgspOrdHdr *)mmap(NULL, ob, PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (h == MAP_FAILED) return 0;
        h->cap = pm->num_slots;
        h->map_bytes = ob;
        h->next_retired = NULL;
        uint32_t *sord = (uint32_t *)(h + 1);
        memset(sord, 0xFF, (size_t)pm->num_slots * sizeof(uint32_t));
        ord_tab[head] = sord;
        hdr_list[(*nhdrs)++] = h;
    }
    ord_tab[head][slot] = ord;
    return 1;
}

int fa_test_pgsp_loaded_entries(void) {
    ensure_init();
    return (int)pgsp_num_entries;
}

int fa_test_pgsp_header_sizes(size_t *out_hdr_sz, size_t *out_ent_sz,
                              uint32_t *out_magic, uint32_t *out_ver) {
    if (out_hdr_sz) *out_hdr_sz = sizeof(PgspFileHeader);
    if (out_ent_sz) *out_ent_sz = sizeof(PgspArenaEntry);
    if (out_magic)  *out_magic  = PGSP_MAGIC;
    if (out_ver)    *out_ver    = PGSP_VERSION;
    return 0;
}

int fa_test_pgsp_tight(void) {
    ensure_init();
    enum { N = 32768 };
    uint16_t aid = pgsp_test_make_arena(576, 0x882000ULL);
    if (aid == 0xFFFFU) return -1;
    uint32_t orig = arenas[aid].slot_size;
    PgspArenaEntry ent = { arena_sym_start[aid], orig, N, N, N, sizeof(PgspFileHeader) + sizeof(PgspArenaEntry) };
    size_t bytes = ent.data_off + N * sizeof(uint32_t);
    uint8_t *buf = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (buf == MAP_FAILED) return -1;
    uint32_t *slots = (uint32_t *)(buf + ent.data_off);
    for (uint32_t i = 0; i < N; i++) slots[i] = i;
    int saved = cfg_pgsp_tight, errs = 0;
    const uint8_t *base = pgsp_file_base;
    size_t sz = pgsp_file_size;
    const PgspArenaEntry *entries = pgsp_entries;
    uint32_t count = pgsp_num_entries;
    pgsp_entries = &ent;
    pgsp_num_entries = 1;
    pgsp_file_base = buf;
    pgsp_file_size = bytes;
    cfg_pgsp_tight = 0;
    if (pgsp_replay_stride(&ent, 512) != orig) errs++;
    cfg_pgsp_tight = 32;
    if (pgsp_replay_stride(&ent, 512) != 544 || pgsp_replay_stride(&ent, 0) != orig) errs++;
    ent.ranked_cnt = 64;
    if (pgsp_replay_stride(&ent, 512) != orig) errs++;
    ent.ranked_cnt = N;
    cfg_pgsp_tight = 16;
    slots[1] = 0;
    pgsp_setup_replay_sized(aid, ent.sym_start, 512);
    if (arena_pgsp_active[aid] || arenas[aid].slot_size != orig) errs++;
    slots[1] = 1;
    pgsp_setup_replay_sized(aid, ent.sym_start, 512);
    if (!arena_pgsp_active[aid] || arenas[aid].slot_size != 528) {
        errs++;
    } else {
        uint8_t *p = arena_alloc(aid, 512, 0);
        void *big = arena_alloc(aid, 576, 1);
        void *aligned = arena_alloc_aligned(aid, 512, 0, 64);
        uint8_t *q = arena_alloc(aid, 520, 0);
        if (!p || !q || query_usable_size(p) != 528 || q != p + 3 * 528 ||
            query_usable_size(big) < 576 || !aligned || ((uintptr_t)aligned & 63U)) errs++;
        if (p) memset(p, 0xAB, 528);
        if (big && ((uint8_t *)big)[575]) errs++;
        for (int i = 4; i < N; i++) {
            void *v = arena_alloc(aid, 528, 0);
            if (!v || query_usable_size(v) != 528) errs++;
            dispatch_free(v);
        }
        if (arena_pgsp_active[aid] || pgsp_tight_placed[aid] != N - 2 ||
            pgsp_tight_skipped[aid] != 2) errs++;
        void *late = arena_alloc(aid, 560, 0);
        if (query_usable_size(late) < 560) errs++;
        dispatch_free(late);
        dispatch_free(big);
        dispatch_free(aligned);
        dispatch_free(q);
        if (p) {
            void *grown = realloc_impl(p, 576, 0);
            if (!grown || ((uint8_t *)grown)[527] != 0xAB) errs++;
            dispatch_free(grown ? grown : p);
        }
    }
    if (arena_pgsp_active[aid]) pgsp_replay_finish(&arenas[aid], aid);
    cfg_pgsp_tight = saved;
    pgsp_entries = entries;
    pgsp_num_entries = count;
    pgsp_file_base = base;
    pgsp_file_size = sz;
    munmap(buf, bytes);
    return errs;
}

int fa_test_pgsp_setup_bad_entries(void) {
    ensure_init();
    uint16_t aid = pgsp_test_make_arena(64, 0x881000ULL);
    if (aid == 0xFFFFU) return -1;

    const uint8_t *s_base = pgsp_file_base;
    size_t s_fsz = pgsp_file_size;
    const PgspArenaEntry *s_ents = pgsp_entries;
    uint32_t s_num = pgsp_num_entries;

    uint8_t buf[640] __attribute__((aligned(8)));
    memset(buf, 0, sizeof(buf));
    uint32_t ssz = arenas[aid].slot_size;

    enum { CASES = 11 };
    PgspArenaEntry bad[CASES];
    memset(bad, 0, sizeof(bad));
    for (int i = 0; i < CASES; i++) {
        bad[i].sym_start = 0x881000ULL + (uint64_t)i;
        bad[i].slot_size = ssz;
        bad[i].total_ord = 4;
        bad[i].hot_cnt = 4;
        bad[i].ranked_cnt = 4;
        bad[i].data_off = (uint32_t)sizeof(PgspFileHeader) + (uint32_t)sizeof(bad);
    }
    // Case 0 total_ord == 0
    bad[0].total_ord = 0;
    // Case 1 data_off < sizeof(PgspFileHeader)
    bad[1].data_off = 16;
    // Case 2 misaligned data_off
    bad[2].data_off = (uint32_t)sizeof(PgspFileHeader) + 1U;
    // Case 3 data_off > pgsp_file_size
    bad[3].data_off = (uint32_t)sizeof(buf) + 64U;
    // Case 4 total_ord overflows file size
    bad[4].total_ord = 100000U;
    // Case 5 OOB target_slot >= max_slots
    uint32_t oob_off = (uint32_t)sizeof(PgspFileHeader) + (uint32_t)sizeof(bad);
    bad[5].data_off = oob_off;
    uint32_t oob_slots[4] = { 0, 1, 9999999U, 3 };
    memcpy(buf + oob_off, oob_slots, sizeof(oob_slots));
    // Case 6 duplicate target_slot must be rejected to prevent heap aliasing
    uint32_t dup_off = oob_off + 16U;
    bad[6].data_off = dup_off;
    uint32_t dup_slots[4] = { 0, 1, 1, 2 };
    memcpy(buf + dup_off, dup_slots, sizeof(dup_slots));

    // A unique slot in the last slab's unused capacity is still invalid.
    uint32_t padded[4] = { 0, 1, 2, 4 }, valid[4] = { 0, 1, 2, 3 };
    bad[7].data_off = dup_off + sizeof(dup_slots);
    memcpy(buf + bad[7].data_off, padded, sizeof(padded));
    // Otherwise plausible maps with bad tier bounds or an offset inside the table.
    bad[8].hot_cnt = 5;
    bad[9].ranked_cnt = 5;
    bad[8].data_off = bad[9].data_off = bad[7].data_off + sizeof(padded);
    bad[10].data_off = sizeof(PgspFileHeader);
    memcpy(buf + bad[8].data_off, valid, sizeof(valid));
    memcpy(buf + bad[10].data_off, valid, sizeof(valid));

    pgsp_file_base = buf;
    pgsp_file_size = sizeof(buf);
    pgsp_entries = bad;
    pgsp_num_entries = CASES;

    int errs = 0;
    for (int i = 0; i < CASES; i++) {
        arena_pgsp_active[aid] = 0;
        arena_pgsp[aid] = NULL;
        pgsp_setup_replay_arena(aid, bad[i].sym_start);
        if (arena_pgsp_active[aid] != 0 || arena_pgsp[aid] != NULL) errs++;
    }

    pgsp_file_base = s_base;
    pgsp_file_size = s_fsz;
    pgsp_entries = s_ents;
    pgsp_num_entries = s_num;
    return errs;
}

typedef struct {
    uint16_t aid;
    uint32_t ssz;
    void    *out_ptrs[4];
    int      errs;
} PgspWtlsArg;

static void *pgsp_wtls_worker(void *arg) {
    PgspWtlsArg *wa = (PgspWtlsArg *)arg;
    // Prime WTLS on this worker then allocate from the replaying arena
    void *tmp = malloc(wa->ssz);
    free(tmp);
    for (int i = 0; i < 4; i++) {
        wa->out_ptrs[i] = arena_alloc(wa->aid, wa->ssz, 0);
        if (!wa->out_ptrs[i]) wa->errs++;
    }
    return NULL;
}

int fa_test_pgsp_replay_full(const char *path) {
    ensure_init();
    if (!path) return -1;

    // Create 3 recording arenas Wave0 hot, Wave1 hot, Wave1 sparse filtered
    uint16_t a_w0 = pgsp_test_make_arena(128, 0x910000ULL);
    uint16_t a_w1 = pgsp_test_make_arena(128, 0x920000ULL);
    uint16_t a_sp = pgsp_test_make_arena(128, 0x930000ULL);
    if (a_w0 == 0xFFFFU || a_w1 == 0xFFFFU || a_sp == 0xFFFFU) return -1;

    int s_hops = cfg_pgsp_hops;
    int s_rec = pgsp_rec_active;
    const char *s_path = cfg_pgsp_record;
    uint32_t s_cold_p = pgsp_cold_start_page;
    int s_cold_t = cfg_pgsp_cold_tier;
    const uint8_t *s_fbase = pgsp_file_base;
    size_t s_fsz = pgsp_file_size;
    const PgspArenaEntry *s_ents = pgsp_entries;
    uint32_t s_num = pgsp_num_entries;

    cfg_pgsp_hops = 1;
    const uint32_t N0 = 160;
    const uint32_t N1 = 100;
    const uint32_t NSP = 100;

    pgsp_rec_snap_ord[a_w0] = N0;
    pgsp_rec_snap_ord[a_w1] = N1;
    pgsp_rec_snap_ord[a_sp] = NSP;

    // Wave0 arena 64 hot (2 hits, reverse order) + 16 warm (1 hit) + 80 cold (unrecorded)
    for (uint32_t i = 0; i < 64; i++) {
        uint32_t ord = 159U - i;
        pgsp_record_slot(a_w0, ord, 1, 0);
        pgsp_record_slot(a_w0, ord, 2, 0);
    }
    for (uint32_t i = 64; i < 80; i++) {
        pgsp_record_slot(a_w0, 159U - i, 1, 0);
    }
    // Wave1 hot arena 70 hot objects (emitted)
    for (uint32_t i = 0; i < 70; i++) {
        pgsp_record_slot(a_w1, i, 1, 1);
        pgsp_record_slot(a_w1, i, 2, 1);
    }
    // Wave1 sparse arena 64 recorded but only 10 hot (< 64 hcnt, filtered out)
    for (uint32_t i = 0; i < 64; i++) {
        pgsp_record_slot(a_sp, i, 1, 1);
        if (i < 10) {
            pgsp_record_slot(a_sp, i, 2, 1);
            pgsp_record_slot(a_sp, i, 3, 1);
            pgsp_record_slot(a_sp, i, 4, 1);
        }
    }

    int errs = 0;
    if (pgsp_arena_should_emit(a_w0, pgsp_rank_next[a_w0], N0, 64) != 1) errs++;
    if (pgsp_arena_should_emit(a_w1, pgsp_rank_next[a_w1], N1, 70) != 1) errs++;
    if (pgsp_arena_should_emit(a_sp, pgsp_rank_next[a_sp], NSP, 10) != 0) errs++;

    // A trace retains revisits but must drop the filtered arena and map
    // the two retained IDs to the profile table. Positions pair the passes.
    if (pgsp_crc32("123456789", 9) != 0xcbf43926U) errs++;
    pgsp_trace.limit = 1;
    pgsp_trace_begin((uint32_t)cfg_pgsp_start, 0);
    pgsp_trace_add(UINT16_MAX, 64, 0);
    pgsp_trace.position = 7;
    pgsp_record_slot(a_w0, 159, 2, 0);
    pgsp_record_slot(a_sp, 0, 4, 1);
    pgsp_record_slot(a_w1, 0, 2, 1);
    pgsp_trace_begin((uint32_t)cfg_pgsp_start, TRACE_TLM);
    pgsp_record_slot(a_w0, 159, 2, 2);
    pgsp_trace_begin((uint32_t)(cfg_pgsp_start + cfg_pgsp_stride), 0);
    if (pgsp_trace.active || pgsp_trace.count != 5) errs++;
    pgsp_rec_active = 1;
    cfg_pgsp_record = path;
    pgsp_write_profile();
    if (pgsp_trace.events || pgsp_trace.limit) errs++;
    char trace_path[256];
    snprintf(trace_path, sizeof(trace_path), "%s.trace", path);
    int tf = open(trace_path, O_RDONLY | O_CLOEXEC);
    uint32_t header[4] = {0};
    PgspVisit v[4];
    if (tf < 0 || read(tf, header, sizeof(header)) != sizeof(header) ||
        read(tf, v, sizeof(v)) != sizeof(v) || header[0] != 0x31544750U ||
        header[2] != 4 || header[3] != pgsp_crc32(v, sizeof(v)) ||
        v[0].entry != UINT16_MAX || v[0].ord != 64 || v[0].surface != 1 ||
        v[1].entry != 0 || v[1].ord != 159 || v[1].position != 7 ||
        v[2].entry != 1 || v[2].position != 7 || v[2].min_wave != 1 ||
        v[3].consumer != TRACE_TLM || v[3].wave != 2 || v[3].min_wave != 0) errs++;
    if (tf >= 0) close(tf);
    unlink(trace_path);

    pgsp_test_cleanup_arena_rec(a_w0, N0);
    pgsp_test_cleanup_arena_rec(a_w1, N1);
    pgsp_test_cleanup_arena_rec(a_sp, NSP);

    // Load generated profile and verify nent == 2
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) errs++;
    struct stat st;
    if (fd >= 0 && fstat(fd, &st) == 0 && st.st_size >= (off_t)sizeof(PgspFileHeader)) {
        size_t fsz = (size_t)st.st_size;
        void *rmap = mmap(NULL, fsz, PROT_READ, MAP_PRIVATE, fd, 0);
        close(fd);
        if (rmap != MAP_FAILED) {
            const PgspFileHeader *hdr = (const PgspFileHeader *)rmap;
            if (header[1] != pgsp_crc32(rmap, fsz) || hdr->magic != PGSP_MAGIC ||
                hdr->version != PGSP_VERSION || hdr->num_entries != 2U) {
                errs++;
            } else {
                pgsp_file_base = (const uint8_t *)rmap;
                pgsp_file_size = fsz;
                pgsp_entries = (const PgspArenaEntry *)((const uint8_t *)rmap + sizeof(PgspFileHeader));
                pgsp_num_entries = hdr->num_entries;

                // Replay a_w0 on a fresh dedicated arena
                uint16_t r_w0 = pgsp_test_make_arena(128, 0x910000ULL);
                if (r_w0 == 0xFFFFU) {
                    errs++;
                } else {
                    uint32_t done_before = __atomic_load_n(&pgsp_replay_done, __ATOMIC_RELAXED);
                    pgsp_setup_replay_arena(r_w0, 0x910000ULL);
                    if (!arena_pgsp[r_w0] || arena_pgsp_active[r_w0] != 1U) {
                        errs++;
                    } else {
                        void *ptrs[160];
                        uint32_t ssz = arenas[r_w0].slot_size;
                        // Allocate first 80 on main thread and check heap mid replay
                        for (uint32_t i = 0; i < 80; i++) {
                            ptrs[i] = arena_alloc(r_w0, ssz, 0);
                            if (!ptrs[i]) errs++;
                        }
                        if (fa_test_check_heap() != 0) errs++;

                        // Allocate 4 via a worker thread to verify WTLS bypass during replay
                        pthread_t wth;
                        PgspWtlsArg wa;
                        memset(&wa, 0, sizeof(wa));
                        wa.aid = r_w0;
                        wa.ssz = ssz;
                        pthread_create(&wth, NULL, pgsp_wtls_worker, &wa);
                        pthread_join(wth, NULL);
                        if (wa.errs != 0) errs++;
                        for (int i = 0; i < 4; i++) ptrs[80 + i] = wa.out_ptrs[i];

                        // Allocate remaining 76 on main thread to complete replay
                        for (uint32_t i = 84; i < 160; i++) {
                            ptrs[i] = arena_alloc(r_w0, ssz, 0);
                            if (!ptrs[i]) errs++;
                        }
                        if (arena_pgsp_active[r_w0] != 0U) errs++;
                        if (__atomic_load_n(&pgsp_replay_done, __ATOMIC_RELAXED) != done_before + 1U) errs++;
                        // Ordinal 159 was ranked first (slot 0) so ptrs[159] < ptrs[158] < ptrs[0]
                        if (!((uintptr_t)ptrs[159] < (uintptr_t)ptrs[158] &&
                              (uintptr_t)ptrs[158] < (uintptr_t)ptrs[0])) {
                            errs++;
                        }
                        if (fa_test_check_heap() != 0) errs++;
                        for (uint32_t i = 0; i < 160; i++) {
                            if (ptrs[i]) dispatch_free(ptrs[i]);
                        }
                    }
                }

                // Multi slab replay with cold tier + empty slab recycling on completion
                uint16_t r_cold = pgsp_test_make_arena(2048, 0x940000ULL);
                if (r_cold != 0xFFFFU && pool_total_pages >= 4096U) {
                    uint32_t split = (pool_total_pages >> 1) & ~4095U;
                    // 2048 B slots on 32 pages (2 MiB) give <= 1024 slots/slab, so 1200 ords spans 2 slabs
                    uint32_t tot = 1200;
                    size_t mb = sizeof(PgspFileHeader) + sizeof(PgspArenaEntry) + (size_t)tot * sizeof(uint32_t);
                    uint8_t *cbuf = (uint8_t *)mmap(NULL, mb, PROT_READ | PROT_WRITE,
                                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                    if (cbuf != MAP_FAILED) {
                        PgspFileHeader ch;
                        memset(&ch, 0, sizeof(ch));
                        ch.magic = PGSP_MAGIC;
                        ch.version = PGSP_VERSION;
                        ch.num_entries = 1;
                        PgspArenaEntry ce;
                        ce.sym_start = 0x940000ULL;
                        ce.slot_size = arenas[r_cold].slot_size;
                        ce.total_ord = tot;
                        ce.hot_cnt = 100;
                        ce.ranked_cnt = 100;
                        ce.data_off = (uint32_t)(sizeof(ch) + sizeof(ce));
                        memcpy(cbuf, &ch, sizeof(ch));
                        memcpy(cbuf + sizeof(ch), &ce, sizeof(ce));
                        uint32_t *cslots = (uint32_t *)(cbuf + ce.data_off);
                        for (uint32_t i = 0; i < tot; i++) cslots[i] = i;

                        pgsp_file_base = cbuf;
                        pgsp_file_size = mb;
                        pgsp_entries = (const PgspArenaEntry *)(cbuf + sizeof(ch));
                        pgsp_num_entries = 1;
                        cfg_pgsp_cold_tier = 1;
                        pgsp_cold_start_page = split;

                        pgsp_setup_replay_arena(r_cold, 0x940000ULL);
                        if (!arena_pgsp[r_cold] || arena_pgsp[r_cold]->nslabs < 2U) {
                            errs++;
                        } else {
                            // Verify slab 1 (cold) was allocated at >= split
                            uint32_t cold_pidx = arena_pgsp[r_cold]->slab_pidx[1];
                            if (cold_pidx < split) errs++;
                            // Allocate all and immediately free slab 0 entries before final ord
                            // so slab 0 becomes empty and is recycled on replay completion
                            uint32_t sps = arena_pgsp[r_cold]->slots_per_slab;
                            void **cptrs = (void **)calloc(tot, sizeof(void *));
                            for (uint32_t i = 0; i < tot; i++) {
                                cptrs[i] = arena_alloc(r_cold, arenas[r_cold].slot_size, 0);
                                if (i < sps && cptrs[i]) {
                                    dispatch_free(cptrs[i]);
                                    cptrs[i] = NULL;
                                }
                            }
                            if (arena_pgsp_active[r_cold] != 0U) errs++;
                            if (fa_test_check_heap() != 0) errs++;
                            for (uint32_t i = 0; i < tot; i++) {
                                if (cptrs[i]) dispatch_free(cptrs[i]);
                            }
                            free(cptrs);
                        }
                        munmap(cbuf, mb);
                    }
                }
            }
            munmap(rmap, fsz);
        }
    } else if (fd >= 0) {
        close(fd);
    }

    unlink(path);
    cfg_pgsp_hops = s_hops;
    pgsp_rec_active = s_rec;
    cfg_pgsp_record = s_path;
    pgsp_cold_start_page = s_cold_p;
    cfg_pgsp_cold_tier = s_cold_t;
    pgsp_file_base = s_fbase;
    pgsp_file_size = s_fsz;
    pgsp_entries = s_ents;
    pgsp_num_entries = s_num;

    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}

int fa_test_pgsp_bfs_3hop(void) {
    ensure_init();
    uint16_t a_w0   = pgsp_test_make_arena(128, 0x950000ULL);
    uint16_t a_w1   = pgsp_test_make_arena(128, 0x951000ULL);
    uint16_t a_w2   = pgsp_test_make_arena(128, 0x952000ULL);
    uint16_t a_w3   = pgsp_test_make_arena(128, 0x953000ULL);
    uint16_t a_hub  = pgsp_test_make_arena(128, 0x954000ULL);
    uint16_t a_hch  = pgsp_test_make_arena(128, 0x955000ULL);
    uint16_t a_vec  = pgsp_test_make_arena(128, 0x956000ULL);
    uint16_t a_inok = pgsp_test_make_arena(256, 0x957000ULL);
    uint16_t a_inno = pgsp_test_make_arena(256, 0x958000ULL);
    if (a_w0 == 0xFFFFU || a_inno == 0xFFFFU) return -1;

    uint32_t **s_sord = pgsp_slab_ord;
    int s_hops = cfg_pgsp_hops, s_hcap = cfg_pgsp_hub_cap;
    int s_imax = cfg_pgsp_inner_max, s_smax = cfg_pgsp_scan_max;
    unsigned long long s_hub_skips = pgsp_bfs_hub_skips;

    size_t ot_bytes = (size_t)pool_total_pages * sizeof(uint32_t *);
    uint32_t **ord_tab = (uint32_t **)mmap(NULL, ot_bytes, PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (ord_tab == MAP_FAILED) return -2;

    PgspOrdHdr *hdrs[32];
    int nhdrs = 0;

    void *w0[12], *w1[2], *w2[2], *w3[2], *hub, *hch, *vec_buf, *in_ok, *in_no;
    for (int i = 0; i < 12; i++) {
        w0[i] = arena_alloc(a_w0, 128, 1);
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, w0[i], (uint32_t)i);
    }
    for (int i = 0; i < 2; i++) {
        w1[i] = arena_alloc(a_w1, 128, 1);
        w2[i] = arena_alloc(a_w2, 128, 1);
        w3[i] = arena_alloc(a_w3, 128, 1);
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, w1[i], (uint32_t)i);
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, w2[i], (uint32_t)i);
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, w3[i], (uint32_t)i);
    }
    hub     = arena_alloc(a_hub, 128, 1);
    hch     = arena_alloc(a_hch, 128, 1);
    vec_buf = arena_alloc(a_vec, 128, 1);
    in_ok   = arena_alloc(a_inok, 256, 1);
    in_no   = arena_alloc(a_inno, 256, 1);
    pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, hub, 0);
    pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, hch, 0);
    pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, vec_buf, 0);
    pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, in_ok, 0);
    pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, in_no, 0);

    // Build 3 hop chain w0[0] to w1[0] to w2[0] to w3[0]
    uintptr_t *p0 = (uintptr_t *)w0[0];
    p0[0] = (uintptr_t)w1[0];
    // std vector triple (begin, end, cap) inside w0[0]
    p0[2] = (uintptr_t)vec_buf;
    p0[3] = (uintptr_t)vec_buf + 64;
    p0[4] = (uintptr_t)vec_buf + 128;
    // Interior pointers within inner_max (32) vs above inner_max (128)
    p0[6] = (uintptr_t)in_ok + 32;
    p0[7] = (uintptr_t)in_no + 128;

    ((uintptr_t *)w1[0])[0] = (uintptr_t)w2[0];
    ((uintptr_t *)w2[0])[0] = (uintptr_t)w3[0];

    // High fan in hub referenced by all 12 Wave0 nodes (> hub_cap 4)
    for (int i = 0; i < 12; i++) ((uintptr_t *)w0[i])[1] = (uintptr_t)hub;
    ((uintptr_t *)hub)[0] = (uintptr_t)hch;

    pgsp_rec_snap_ord[a_w0] = 12;
    pgsp_rec_snap_ord[a_w1] = 2;
    pgsp_rec_snap_ord[a_w2] = 2;
    pgsp_rec_snap_ord[a_w3] = 2;
    pgsp_rec_snap_ord[a_hub] = 1;
    pgsp_rec_snap_ord[a_hch] = 1;
    pgsp_rec_snap_ord[a_vec] = 1;
    pgsp_rec_snap_ord[a_inok] = 1;
    pgsp_rec_snap_ord[a_inno] = 1;

    pgsp_slab_ord = ord_tab;
    cfg_pgsp_hops = 3;
    cfg_pgsp_hub_cap = 4;
    cfg_pgsp_inner_max = 64;
    cfg_pgsp_scan_max = 512;
    pgsp_bfs_hub_skips = 0;
    pgsp_w0_len = 0;

    uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw_bytes = pgsp_hw_bytes();
    for (int i = 0; i < 12; i++) {
        pgsp_enqueue_w0(w0[i], pbase, hw_bytes, 1, 100);
    }
    pgsp_flush_bfs();

    int errs = 0;
    if (!pgsp_min_wave[a_w0] || pgsp_min_wave[a_w0][0] != 0) errs++;
    if (!pgsp_min_wave[a_w1] || pgsp_min_wave[a_w1][0] != 1) errs++;
    if (!pgsp_min_wave[a_w2] || pgsp_min_wave[a_w2][0] != 2) errs++;
    if (!pgsp_min_wave[a_w3] || pgsp_min_wave[a_w3][0] != 3) errs++;
    if (!pgsp_min_wave[a_vec] || pgsp_min_wave[a_vec][0] != 1) errs++;
    if (!pgsp_min_wave[a_inok] || pgsp_min_wave[a_inok][0] != 1) errs++;
    if (pgsp_min_wave[a_inno] != NULL) errs++;
    if (!pgsp_fanin[a_hub] || pgsp_fanin[a_hub][0] <= 4U) errs++;
    if (pgsp_bfs_hub_skips == 0) errs++;
    if (pgsp_min_wave[a_hch] != NULL) errs++;

    pgsp_test_cleanup_arena_rec(a_w0, 12);
    pgsp_test_cleanup_arena_rec(a_w1, 2);
    pgsp_test_cleanup_arena_rec(a_w2, 2);
    pgsp_test_cleanup_arena_rec(a_w3, 2);
    pgsp_test_cleanup_arena_rec(a_hub, 1);
    pgsp_test_cleanup_arena_rec(a_hch, 1);
    pgsp_test_cleanup_arena_rec(a_vec, 1);
    pgsp_test_cleanup_arena_rec(a_inok, 1);
    pgsp_test_cleanup_arena_rec(a_inno, 1);

    for (int i = 0; i < 12; i++) dispatch_free(w0[i]);
    for (int i = 0; i < 2; i++) { dispatch_free(w1[i]); dispatch_free(w2[i]); dispatch_free(w3[i]); }
    dispatch_free(hub); dispatch_free(hch); dispatch_free(vec_buf);
    dispatch_free(in_ok); dispatch_free(in_no);

    for (int i = 0; i < nhdrs; i++) munmap(hdrs[i], hdrs[i]->map_bytes);
    munmap(ord_tab, ot_bytes);

    pgsp_slab_ord = s_sord;
    cfg_pgsp_hops = s_hops;
    cfg_pgsp_hub_cap = s_hcap;
    cfg_pgsp_inner_max = s_imax;
    cfg_pgsp_scan_max = s_smax;
    pgsp_bfs_hub_skips = s_hub_skips;
    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}

typedef struct {
    uint64_t *state;
    uint32_t  tick;
    int      *winners;
    int      *barrier;
} ClaimArg;

static void *claim_worker(void *arg) {
    ClaimArg *ca = (ClaimArg *)arg;
    __atomic_add_fetch(ca->barrier, 1, __ATOMIC_ACQ_REL);
    while (__atomic_load_n(ca->barrier, __ATOMIC_ACQUIRE) < 4) {}
    if (pgsp_claim_tick(ca->state, ca->tick)) {
        __atomic_add_fetch(ca->winners, 1, __ATOMIC_RELAXED);
        struct timespec ts = { 0, 100000 };
        nanosleep(&ts, NULL);
        pgsp_finish_tick(ca->state, ca->tick);
    }
    return NULL;
}

typedef struct {
    uint64_t *state;
    int      *t10_done;
    int      *t11_saw_done;
    int      *ready;
} CrossTickArg;

static void *cross_tick_t11_worker(void *arg) {
    CrossTickArg *ca = (CrossTickArg *)arg;
    __atomic_store_n(ca->ready, 1, __ATOMIC_RELEASE);
    int ok = pgsp_claim_tick(ca->state, 11);
    if (ok) {
        int done = __atomic_load_n(ca->t10_done, __ATOMIC_ACQUIRE);
        __atomic_store_n(ca->t11_saw_done, done, __ATOMIC_RELEASE);
        pgsp_finish_tick(ca->state, 11);
    }
    return NULL;
}

int fa_test_pgsp_enm_ffm_and_retire(void) {
    ensure_init();
    int errs = 0;

    // 1. Test pgsp_retire_sord and pgsp_flush_retired_sord
    for (int i = 0; i < 4; i++) {
        size_t mb = sizeof(PgspOrdHdr) + 64 * sizeof(uint32_t);
        PgspOrdHdr *h = (PgspOrdHdr *)mmap(NULL, mb, PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (h == MAP_FAILED) { errs++; break; }
        h->cap = 64;
        h->map_bytes = mb;
        h->next_retired = NULL;
        pgsp_retire_sord((uint32_t *)(h + 1));
    }
    pgsp_retire_sord(NULL);
    pgsp_flush_retired_sord();
    if (__atomic_load_n(&pgsp_ord_retired_head, __ATOMIC_ACQUIRE) != NULL) errs++;

    // 2. Concurrent pgsp_claim_tick for same tick must yield exactly 1 winner
    uint64_t tstate = 0;
    int winners = 0, barrier = 0;
    pthread_t th[4];
    ClaimArg args[4];
    for (int i = 0; i < 4; i++) {
        args[i].state = &tstate;
        args[i].tick = 77;
        args[i].winners = &winners;
        args[i].barrier = &barrier;
        pthread_create(&th[i], NULL, claim_worker, &args[i]);
    }
    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
    if (winners != 1 || tstate != (77ULL << 1)) errs++;

    // Verify cross tick claim waits for prior busy tick to finish and rejects stale tick
    uint64_t ct_state = 0;
    if (!pgsp_claim_tick(&ct_state, 10)) errs++;
    int t10_done = 0, t11_saw_done = 0, ready = 0;
    CrossTickArg ca = { &ct_state, &t10_done, &t11_saw_done, &ready };
    pthread_t cth;
    pthread_create(&cth, NULL, cross_tick_t11_worker, &ca);
    while (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE)) {}
    struct timespec cts = { 0, 500000 };
    nanosleep(&cts, NULL);
    __atomic_store_n(&t10_done, 1, __ATOMIC_RELEASE);
    pgsp_finish_tick(&ct_state, 10);
    pthread_join(cth, NULL);
    if (t11_saw_done != 1 || ct_state != (11ULL << 1)) errs++;
    if (pgsp_claim_tick(&ct_state, 10) != 0) errs++;

    // 3. ENM Mode 1 (with esg_mem_stride > 0) and FFM (with seg_ptr_off > 0) on dedicated arenas
    uint16_t a_esg = pgsp_test_make_arena(128, 0x960000ULL);
    uint16_t a_mem = pgsp_test_make_arena(128, 0x961000ULL);
    uint16_t a_fb  = pgsp_test_make_arena(128, 0x962000ULL);
    uint16_t a_seg = pgsp_test_make_arena(128, 0x963000ULL);
    if (a_esg == 0xFFFFU || a_seg == 0xFFFFU) return -1;

    uint32_t **s_sord = pgsp_slab_ord;
    FaEnmInfo s_enm = fa_enm;
    FaFfmInfo s_ffm = fa_ffm;
    int s_sn = pgsp_snapped, s_st = cfg_pgsp_start, s_en = cfg_pgsp_end;
    int s_str = cfg_pgsp_stride, s_hops = cfg_pgsp_hops, s_ch = cfg_pgsp_children;
    uint64_t s_elt = pgsp_enm_last_tick, s_flt = pgsp_ffm_last_tick;

    size_t ot_bytes = (size_t)pool_total_pages * sizeof(uint32_t *);
    uint32_t **ord_tab = (uint32_t **)mmap(NULL, ot_bytes, PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    PgspOrdHdr *hdrs[16];
    int nhdrs = 0;

    uint8_t *esg = (uint8_t *)arena_alloc(a_esg, 128, 1);
    uint8_t *mem = (uint8_t *)arena_alloc(a_mem, 128, 1);
    uint8_t *fb  = (uint8_t *)arena_alloc(a_fb, 128, 1);
    uint8_t *seg = (uint8_t *)arena_alloc(a_seg, 128, 1);
    pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, esg, 0);
    pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, mem, 0);
    pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, fb, 0);
    pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, seg, 0);

    *(uint8_t **)(esg + 0x28) = mem;
    *(uint8_t **)(esg + 0x30) = mem + 48;
    *(uint8_t **)(fb + 0x48)  = seg;

    void **esg_vec = (void **)calloc(2, sizeof(void *));
    esg_vec[0] = esg;
    uint8_t *sub = (uint8_t *)calloc(1, 128);
    uint8_t *net = (uint8_t *)calloc(1, 128);
    uint8_t *enm = (uint8_t *)calloc(1, 128);
    *(void **)(sub + 0x20) = esg_vec;
    *(void **)(sub + 0x28) = esg_vec + 1;
    *(void **)(sub + 0x00) = net + 0x10;
    *(void **)(net + 0x10) = sub;
    *(void **)(net + 0x00) = enm;
    *(void **)(enm + 0x00) = net;

    void **fb_vec = (void **)calloc(2, sizeof(void *));
    fb_vec[0] = fb;
    uint8_t *ffm = (uint8_t *)calloc(1, 64);
    *(void **)(ffm + 0x00) = fb_vec;
    *(void **)(ffm + 0x08) = fb_vec + 1;

    pgsp_rec_snap_ord[a_esg] = 1;
    pgsp_rec_snap_ord[a_mem] = 1;
    pgsp_rec_snap_ord[a_fb]  = 1;
    pgsp_rec_snap_ord[a_seg] = 1;
    pgsp_slab_ord = ord_tab;
    pgsp_snapped = 1;
    cfg_pgsp_start = 1;
    cfg_pgsp_end = 100;
    cfg_pgsp_stride = 1;
    cfg_pgsp_hops = 0;
    cfg_pgsp_children = 1;
    pgsp_enm_last_tick = 0;
    pgsp_ffm_last_tick = 0;

    memset(&fa_enm, 0, sizeof(fa_enm));
    fa_enm.valid = 1;
    fa_enm.mode = 1;
    fa_enm.net_list_off = 0x00;
    fa_enm.sub_list_off = 0x10;
    fa_enm.esg_begin_off = 0x20;
    fa_enm.esg_end_off = 0x28;
    fa_enm.esg_mem_begin_off = 0x28;
    fa_enm.esg_mem_end_off = 0x30;
    fa_enm.esg_mem_stride = 48;
    fa_enm.esg_mem_ptr_off = 0x08;

    memset(&fa_ffm, 0, sizeof(fa_ffm));
    fa_ffm.valid = 1;
    fa_ffm.begin_off = 0x00;
    fa_ffm.end_off = 0x08;
    fa_ffm.seg_ptr_off = 0x48;

    pgsp_record_enm_common(enm, 5);
    pgsp_record_ffm_common(ffm, 5);

    if (pgsp_rank_next[a_esg] != 1U) errs++;
    if (pgsp_rank_next[a_mem] != 1U) errs++;
    if (pgsp_rank_next[a_fb]  != 1U) errs++;
    if (pgsp_rank_next[a_seg] != 1U) errs++;

    pgsp_test_cleanup_arena_rec(a_esg, 1);
    pgsp_test_cleanup_arena_rec(a_mem, 1);
    pgsp_test_cleanup_arena_rec(a_fb, 1);
    pgsp_test_cleanup_arena_rec(a_seg, 1);

    free(ffm); free(fb_vec); free(enm); free(net); free(sub); free(esg_vec);
    dispatch_free(esg); dispatch_free(mem); dispatch_free(fb); dispatch_free(seg);
    for (int i = 0; i < nhdrs; i++) munmap(hdrs[i], hdrs[i]->map_bytes);
    munmap(ord_tab, ot_bytes);

    pgsp_slab_ord = s_sord;
    fa_enm = s_enm;
    fa_ffm = s_ffm;
    pgsp_snapped = s_sn;
    cfg_pgsp_start = s_st;
    cfg_pgsp_end = s_en;
    cfg_pgsp_stride = s_str;
    cfg_pgsp_hops = s_hops;
    cfg_pgsp_children = s_ch;
    pgsp_enm_last_tick = s_elt;
    pgsp_ffm_last_tick = s_flt;

    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}

int fa_test_pgsp_sampling(void) {
    ensure_init();
    const int start = cfg_pgsp_start, end = cfg_pgsp_end;
    const int stride = cfg_pgsp_stride, rotate = cfg_pgsp_rotate;
    int errs = 0;
    cfg_pgsp_start = 50;
    cfg_pgsp_end = 1050;
    cfg_pgsp_stride = 10;
    for (int mode = 0; mode <= 1; mode++) {
        cfg_pgsp_rotate = mode;
        uint32_t count = 0, phases = 0;
        for (uint32_t t = 0; t <= 1060U; t++) {
            if (!pgsp_sample_active_tick(t)) continue;
            uint32_t expected = 50U + 10U * count + (mode ? (3U * count) % 10U : 0U);
            if (t != expected || pgsp_sample_id_for_tick(t) != count + 1U) errs++;
            phases |= 1U << (t % 10U);
            count++;
        }
        if (count != 101U || phases != (mode ? 0x3ffU : 1U)) errs++;
    }

    // One complete phase cycle, followed by every possible partial bucket.
    cfg_pgsp_rotate = 1;
    for (uint32_t s = 1; s <= 16U; s++) {
        cfg_pgsp_stride = (int)s;
        for (uint32_t tail = 0; tail < s; tail++) {
            cfg_pgsp_end = (int)(50U + (s + 1U) * s + tail);
            uint32_t count = 0, phases = 0;
            for (uint32_t t = 49; t <= (uint32_t)cfg_pgsp_end + s; t++) {
                if (!pgsp_sample_active_tick(t)) continue;
                if (t > (uint32_t)cfg_pgsp_end || pgsp_sample_id_for_tick(t) != count + 1U) errs++;
                if (count < s) phases |= 1U << ((t - 50U) % s);
                count++;
            }
            if (count != s + 2U || phases != (1U << s) - 1U) errs++;
        }
    }
    cfg_pgsp_start = start;
    cfg_pgsp_end = end;
    cfg_pgsp_stride = stride;
    cfg_pgsp_rotate = rotate;
    return errs ? -1 : 0;
}

int fa_test_pgsp_hardening(void) {
    ensure_init();
    int errs = 0;

    // 1. Sample id wraparound never returns 0
    int s_st = cfg_pgsp_start, s_str = cfg_pgsp_stride;
    cfg_pgsp_start = 10;
    cfg_pgsp_stride = 1;
    if (pgsp_sample_id_for_tick(10U + 65535U) == 0U) errs++;
    if (pgsp_sample_id_for_tick(10U + 65536U) == 0U) errs++;
    cfg_pgsp_start = s_st;
    cfg_pgsp_stride = s_str;

    // 2. Long profile path in pgsp_write_profile clamps stderr write to < 384 bytes
    char long_path[600];
    snprintf(long_path, sizeof(long_path), "/tmp/fa_pgsp_long_");
    size_t lp = strlen(long_path);
    while (lp + 5 < sizeof(long_path)) long_path[lp++] = 'x';
    long_path[lp] = '\0';
    // Use nonexistent parent dir? No, write to /tmp with 200 char name would be < 384;
    // instead test fa_write_stderr_sn directly via a pipe on a 600 byte formatted string
    int pfd[2] = {-1, -1};
    if (pipe(pfd) == 0) {
        int saved_err = dup(2);
        dup2(pfd[1], 2);
        close(pfd[1]);
        char small[384];
        int n = snprintf(small, sizeof(small), "[FA PGSP] %s\n", long_path);
        fa_write_stderr_sn(small, sizeof(small), n);
        dup2(saved_err, 2);
        close(saved_err);
        char rbuf[1024];
        ssize_t got = read(pfd[0], rbuf, sizeof(rbuf));
        close(pfd[0]);
        if (got <= 0 || (size_t)got >= sizeof(small)) errs++;
    } else {
        errs++;
    }

    return errs;
}

static void mock_chunk_ctor(void *self, void *surf, const int32_t *pos, void *a4, void *a5, void *a6) {
    (void)surf; (void)pos; (void)a4; (void)a5; (void)a6;
    uint8_t *b = (uint8_t *)self;
    // Place two adjacent intrusive list nodes at 0x20 and 0x30, plus a decoy at 0x400
    *(uintptr_t *)(b + 0x20) = (uintptr_t)(b + 0x20);
    *(uintptr_t *)(b + 0x28) = (uintptr_t)(b + 0x20);
    *(uintptr_t *)(b + 0x30) = (uintptr_t)(b + 0x30);
    *(uintptr_t *)(b + 0x38) = (uintptr_t)(b + 0x30);
    *(uintptr_t *)(b + 0x400) = (uintptr_t)(b + 0x400);
    *(uintptr_t *)(b + 0x408) = (uintptr_t)(b + 0x400);
}

FA_TEST_HOOK int fa_test_pgsp_chunk_morton(void) {
    int errs = 0;

    // 1. Morton Z-order sanity (including negative coordinates with 0x80000000 bias)
    uint64_t m00 = pgsp_morton2d_u32(0, 0);
    uint64_t m10 = pgsp_morton2d_u32(1, 0);
    uint64_t m01 = pgsp_morton2d_u32(0, 1);
    uint64_t m11 = pgsp_morton2d_u32(1, 1);
    uint64_t m20 = pgsp_morton2d_u32(2, 0);
    if (!(m00 < m10 && m10 < m01 && m01 < m11 && m11 < m20)) errs++;
    uint64_t mn1 = pgsp_morton2d_u32((uint32_t)(-2) + 0x80000000U, (uint32_t)(-2) + 0x80000000U);
    uint64_t mn2 = pgsp_morton2d_u32((uint32_t)(-1) + 0x80000000U, (uint32_t)(-2) + 0x80000000U);
    uint64_t mp0 = pgsp_morton2d_u32(0U + 0x80000000U, 0U + 0x80000000U);
    if (!(mn1 < mn2 && mn2 < mp0)) errs++;

    // 2. Test pgsp_build_chunk_tmap: 2 surfaces, hot + 1-ring neighbor + cold
    PgspChunkRec *saved_chunks = pgsp_chunks;
    uint32_t saved_cnt = pgsp_chunk_cnt;
    uint8_t saved_is_chunk = pgsp_arena_is_chunk[0];
    uint8_t saved_nc = pgsp_chunk_node_cnt;
    uint8_t saved_ncal = pgsp_chunk_nodes_cal;
    uint16_t saved_noff0 = pgsp_chunk_node_offs[0];
    uint16_t saved_noff1 = pgsp_chunk_node_offs[1];

    PgspChunkRec recs[8];
    memset(recs, 0, sizeof(recs));
    // Surface 0 (lower hotness): 1 hot, 1 cold
    recs[0] = (PgspChunkRec){ .ord = 0, .x = 0, .y = 0, .aid = 0, .surf_id = 0, .active_hits = 10 };
    recs[1] = (PgspChunkRec){ .ord = 1, .x = 20, .y = 20, .aid = 0, .surf_id = 0, .active_hits = 0 };
    // Surface 1 (higher hotness): 2 hot adjacent, 1 zero-hit 1-ring neighbor, 1 warm, 2 cold
    recs[2] = (PgspChunkRec){ .ord = 2, .x = 10, .y = 10, .aid = 0, .surf_id = 1, .active_hits = 10 };
    recs[3] = (PgspChunkRec){ .ord = 3, .x = 11, .y = 10, .aid = 0, .surf_id = 1, .active_hits = 8 };
    recs[4] = (PgspChunkRec){ .ord = 4, .x = 10, .y = 11, .aid = 0, .surf_id = 1, .active_hits = 0 }; // 1-ring!
    recs[5] = (PgspChunkRec){ .ord = 5, .x = 50, .y = 50, .aid = 0, .surf_id = 1, .active_hits = 2 }; // warm
    recs[6] = (PgspChunkRec){ .ord = 6, .x = 100, .y = 100, .aid = 0, .surf_id = 1, .active_hits = 0 }; // cold
    recs[7] = (PgspChunkRec){ .ord = 7, .x = -5, .y = -5, .aid = 0, .surf_id = 1, .active_hits = 0 }; // cold

    pgsp_chunks = recs;
    pgsp_chunk_cnt = 8;
    uint32_t tmap[8];
    memset(tmap, 0xFF, sizeof(tmap));
    uint32_t n_hot = 0, n_warm = 0, n_cold = 0, n_rec = 0, n_surfs = 0;
    if (!pgsp_build_chunk_tmap(0, 8, tmap, &n_hot, &n_warm, &n_cold, &n_rec, &n_surfs)) {
        errs++;
    } else {
        if (n_hot != 3 || n_warm != 2 || n_cold != 3 || n_rec != 8 || n_surfs != 2) errs++;
        // Bijection check
        uint32_t seen = 0;
        for (int i = 0; i < 8; i++) {
            if (tmap[i] >= 8U || (seen & (1U << tmap[i]))) errs++;
            seen |= (1U << tmap[i]);
        }
        // Surface 1 (2 hot) must precede Surface 0 (1 hot) in Tier 0
        if (!(tmap[2] < tmap[3] && tmap[3] < tmap[0])) errs++;
        // Tier 0 (0,2,3) < Tier 1 (4,5) < Tier 2 (1,6,7)
        if (!(tmap[0] < tmap[4] && tmap[0] < tmap[5])) errs++;
        if (!(tmap[4] < tmap[1] && tmap[5] < tmap[1])) errs++;
        if (!(tmap[4] < tmap[6] && tmap[4] < tmap[7])) errs++;
    }

    // 2b. Orphaned ordinals (snap=10, 8 recorded) stay in cold tier and form a 0..9 bijection
    uint32_t tmap10[10];
    memset(tmap10, 0xFF, sizeof(tmap10));
    if (!pgsp_build_chunk_tmap(0, 10, tmap10, &n_hot, &n_warm, &n_cold, &n_rec, &n_surfs)) {
        errs++;
    } else {
        uint32_t seen10 = 0;
        for (int i = 0; i < 10; i++) {
            if (tmap10[i] >= 10U || (seen10 & (1U << tmap10[i]))) errs++;
            seen10 |= (1U << tmap10[i]);
        }
        if (!(tmap10[8] >= 5U && tmap10[9] >= 5U)) errs++;
    }

    // 3. Test hook_chunk_ctor self-pointer node calibration
    void *saved_orig = orig_chunk_ctor;
    uint32_t **saved_sord = pgsp_slab_ord;
    int saved_rec = pgsp_rec_active;
    int saved_snap = pgsp_snapped;
    uint32_t saved_scnt = pgsp_chunk_surf_cnt;

    size_t ot_bytes = (size_t)MAX_PAGES * sizeof(uint32_t *);
    uint32_t **ord_tab = (uint32_t **)mmap(NULL, ot_bytes, PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    PgspOrdHdr *hdrs[8];
    int nhdrs = 0;
    uint16_t a_chk = pgsp_test_make_arena(2048, 0x777000ULL);
    void *obj = arena_alloc(a_chk, 2048, 1);
    if (ord_tab != MAP_FAILED && obj) {
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, obj, 0);
        pgsp_slab_ord = ord_tab;
        orig_chunk_ctor = (void *)&mock_chunk_ctor;
        pgsp_chunks = recs;
        pgsp_chunk_cnt = 0;
        pgsp_chunk_node_cnt = 0;
        pgsp_chunk_nodes_cal = 0;
        pgsp_chunk_node_offs[0] = 0;
        pgsp_chunk_node_offs[1] = 0;
        pgsp_chunk_surf_cnt = 0;
        pgsp_rec_active = 1;
        pgsp_snapped = 0;
        int32_t pos[2] = { 3, -7 };
        int dummy_surf = 0;
        hook_chunk_ctor(obj, &dummy_surf, pos, NULL, NULL, NULL);
        if (pgsp_chunk_node_cnt != 2 || pgsp_chunk_node_offs[0] != 0x20 || pgsp_chunk_node_offs[1] != 0x30) errs++;
        if (pgsp_chunk_cnt != 1 || recs[0].x != 3 || recs[0].y != -7 || recs[0].aid != a_chk) errs++;

        // 4. pgsp_poll_chunks_locked: idle self-ptr vs active non-self ptr + same-sid dedup
        void *obj2 = arena_alloc(a_chk, 2048, 1);
        if (obj2) {
            pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, obj2, 1);
            uint16_t saved_lps = pgsp_chunk_last_poll_sid;
            uint32_t saved_snap_ord = pgsp_rec_snap_ord[a_chk];
            pgsp_rec_snap_ord[a_chk] = 64U;
            pgsp_chunk_node_cnt = 1;
            pgsp_chunk_node_offs[0] = 0x20;
            memset(recs, 0, sizeof(PgspChunkRec) * 2U);
            recs[0].ptr = (uint8_t *)obj;  recs[0].aid = a_chk; recs[0].ord = 0; recs[0].x = 0; recs[0].y = 0;
            recs[1].ptr = (uint8_t *)obj2; recs[1].aid = a_chk; recs[1].ord = 1; recs[1].x = 1; recs[1].y = 0;
            // obj has self-ptr (idle); obj2 has non-self ptr (active)
            *(uintptr_t *)((uint8_t *)obj  + 0x20) = (uintptr_t)((uint8_t *)obj  + 0x20);
            *(uintptr_t *)((uint8_t *)obj2 + 0x20) = (uintptr_t)0x12345678ULL;
            pgsp_chunks = recs;
            pgsp_chunk_cnt = 2U;
            pgsp_chunk_last_poll_sid = 0U;
            pgsp_poll_chunks_locked(1U);
            pgsp_poll_chunks_locked(1U); // same sid must be deduped
            pgsp_poll_chunks_locked(2U);
            if (recs[0].active_hits != 0U || recs[1].active_hits != 2U) errs++;

            // 5. pgsp_write_profile on a chunk arena writes bijection and updated hot/ranked counts
            const char *saved_rec_p = cfg_pgsp_record;
            int saved_auto = cfg_pgsp_auto;
            char ch_path[128];
            snprintf(ch_path, sizeof(ch_path), "/tmp/fa_pgsp_chunk_%d.bin", (int)getpid());
            cfg_pgsp_record = ch_path;
            cfg_pgsp_auto = 0;
            pgsp_arena_is_chunk[a_chk] = 1U;
            pgsp_has_w0[a_chk] = 1U;
            for (uint32_t i = 0; i < 64U; i++) pgsp_record_slot(a_chk, i, 1U, 0U);
            // pgsp_write_profile unmaps pgsp_chunks, so give it an mmap'd buffer
            PgspChunkRec *mbuf = (PgspChunkRec *)mmap(NULL, (size_t)PGSP_CHUNK_MAX * sizeof(PgspChunkRec),
                                                      PROT_READ | PROT_WRITE,
                                                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mbuf != MAP_FAILED) {
                memcpy(mbuf, recs, sizeof(PgspChunkRec) * 2U);
                pgsp_chunks = mbuf;
                pgsp_chunk_cnt = 2U;
                int output[2];
                int saved_stderr = dup(STDERR_FILENO);
                if (saved_stderr >= 0 && pipe(output) == 0) {
                    if (dup2(output[1], STDERR_FILENO) >= 0) {
                        close(output[1]);
                        pgsp_write_profile();
                        if (dup2(saved_stderr, STDERR_FILENO) >= 0) {
                            char log[1024] = {0};
                            ssize_t count = read(output[0], log, sizeof(log) - 1U);
                            if (count < 0 || !strstr(log, "1 hot / 2 active / 64 total objects")) errs++;
                        } else {
                            errs++;
                        }
                    } else {
                        close(output[1]);
                        errs++;
                        pgsp_write_profile();
                    }
                    close(output[0]);
                } else {
                    errs++;
                    pgsp_write_profile();
                }
                if (saved_stderr >= 0) close(saved_stderr);
                int rfd = open(ch_path, O_RDONLY);
                if (rfd >= 0) {
                    PgspFileHeader hdr;
                    PgspArenaEntry ent;
                    uint32_t ftmap[64];
                    if (read(rfd, &hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr) &&
                        read(rfd, &ent, sizeof(ent)) == (ssize_t)sizeof(ent) &&
                        read(rfd, ftmap, sizeof(ftmap)) == (ssize_t)sizeof(ftmap)) {
                        if (hdr.num_entries != 1U || ent.hot_cnt != 1U || ent.ranked_cnt != 2U) errs++;
                        uint64_t seen64 = 0;
                        for (uint32_t i = 0; i < 64U; i++) {
                            if (ftmap[i] >= 64U || (seen64 & (1ULL << ftmap[i]))) errs++;
                            else seen64 |= (1ULL << ftmap[i]);
                        }
                    } else {
                        errs++;
                    }
                    close(rfd);
                } else {
                    errs++;
                }
                unlink(ch_path);
            } else {
                errs++;
            }
            pgsp_arena_is_chunk[a_chk] = 0U;
            pgsp_test_cleanup_arena_rec(a_chk, 64U);
            pgsp_rec_snap_ord[a_chk] = saved_snap_ord;
            pgsp_chunk_last_poll_sid = saved_lps;
            cfg_pgsp_record = saved_rec_p;
            cfg_pgsp_auto = saved_auto;
            dispatch_free(obj2);
        } else {
            errs++;
        }

        dispatch_free(obj);
        for (int i = 0; i < nhdrs; i++) munmap(hdrs[i], hdrs[i]->map_bytes);
        munmap(ord_tab, ot_bytes);
    } else {
        errs++;
    }

    orig_chunk_ctor = saved_orig;
    pgsp_slab_ord = saved_sord;
    pgsp_rec_active = saved_rec;
    pgsp_snapped = saved_snap;
    pgsp_chunk_surf_cnt = saved_scnt;
    pgsp_chunks = saved_chunks;
    pgsp_chunk_cnt = saved_cnt;
    pgsp_arena_is_chunk[0] = saved_is_chunk;
    pgsp_chunk_node_cnt = saved_nc;
    pgsp_chunk_nodes_cal = saved_ncal;
    pgsp_chunk_node_offs[0] = saved_noff0;
    pgsp_chunk_node_offs[1] = saved_noff1;
    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}

FA_TEST_HOOK int fa_test_pgsp_priority_and_zones(void) {
    int errs = 0;

    // 1. Critical-path priority override: wave 4 overridden by wave 0 makes pgsp_rank_next > snap
    int saved_hops = cfg_pgsp_hops;
    cfg_pgsp_hops = 0;
    uint16_t a = pgsp_test_make_arena(128, 0x888000ULL);
    pgsp_rec_snap_ord[a] = 80;
    pgsp_rank_next[a] = 0;
    pgsp_max_hits[a] = 0;
    pgsp_has_w0[a] = 0;
    for (uint32_t i = 0; i < 80; i++) {
        // First seen by ENM (wave 4), then half overridden by EOL (wave 0)
        pgsp_record_slot(a, i, 1, 4U);
        if (i < 40) pgsp_record_slot(a, i, 1, 0U);
    }
    if (pgsp_rank_next[a] != 120U) errs++; // 80 + 40 overrides > snap(80)
    if (!pgsp_has_w0[a]) errs++;
    for (uint32_t i = 0; i < 40; i++) {
        if (pgsp_min_wave[a][i] != 0U) errs++;
    }
    for (uint32_t i = 40; i < 80; i++) {
        if (pgsp_min_wave[a][i] != 4U) errs++;
    }
    // Verify unique ranked count is 80 and r2o skips superseded entries cleanly
    uint32_t uniq = 0;
    for (uint32_t ord = 0; ord < 80; ord++) {
        if (pgsp_rank_map[a][ord] != 0xFFFFFFFFU) uniq++;
    }
    if (uniq != 80U) errs++;
    if (!pgsp_arena_should_emit(a, uniq, 80U, 80U)) errs++;

    // 1b. pgsp_write_profile with overridden ranks (rank_next > snap) + w0/w1 hot/warm/unranked order
    {
        const char *saved_rec_p = cfg_pgsp_record;
        int saved_auto = cfg_pgsp_auto;
        char pr_path[128];
        snprintf(pr_path, sizeof(pr_path), "/tmp/fa_pgsp_prio_%d.bin", (int)getpid());
        pgsp_test_cleanup_arena_rec(a, 80U);
        const uint32_t snap1b = 128U;
        pgsp_rec_snap_ord[a] = snap1b;
        pgsp_rank_next[a] = 0U;
        pgsp_max_hits[a] = 0U;
        pgsp_has_w0[a] = 1U;
        // [0..39]: w4 overridden by w0 hot (5 hits total)
        // [40..59]: w1 hot (4 hits)
        // [60..79]: w0 warm (1 hit)
        // [80..99]: w1 warm (1 hit)
        // [100..127]: unranked
        // 100 unique slots + 40 wave overrides = 140 > snap(128)
        for (uint32_t i = 0; i < 40U; i++) {
            pgsp_record_slot(a, i, 1U, 4U);
            for (uint16_t s = 2; s <= 5; s++) pgsp_record_slot(a, i, s, 0U);
        }
        for (uint32_t i = 40U; i < 60U; i++) {
            for (uint16_t s = 1; s <= 4; s++) pgsp_record_slot(a, i, s, 1U);
        }
        for (uint32_t i = 60U; i < 80U; i++) pgsp_record_slot(a, i, 1U, 0U);
        for (uint32_t i = 80U; i < 100U; i++) pgsp_record_slot(a, i, 1U, 1U);
        if (pgsp_rank_next[a] != 140U) errs++;
        int saved_rec = pgsp_rec_active;
        cfg_pgsp_record = pr_path;
        cfg_pgsp_auto = 0;
        pgsp_rec_active = 1;
        pgsp_write_profile();
        pgsp_rec_active = saved_rec;
        int rfd = open(pr_path, O_RDONLY);
        if (rfd >= 0) {
            PgspFileHeader hdr;
            PgspArenaEntry ent;
            uint32_t ftmap[128];
            if (read(rfd, &hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr) &&
                read(rfd, &ent, sizeof(ent)) == (ssize_t)sizeof(ent) &&
                read(rfd, ftmap, sizeof(ftmap)) == (ssize_t)sizeof(ftmap)) {
                uint8_t seen[128] = {0};
                for (uint32_t i = 0; i < snap1b; i++) {
                    if (ftmap[i] >= snap1b || seen[ftmap[i]]) errs++;
                    else seen[ftmap[i]] = 1;
                }
                for (uint32_t i = 0; i < 40U; i++) {
                    if (ftmap[i] >= 40U) errs++;
                }
                for (uint32_t i = 40U; i < 60U; i++) {
                    if (ftmap[i] < 40U || ftmap[i] >= 60U) errs++;
                }
                for (uint32_t i = 60U; i < 80U; i++) {
                    if (ftmap[i] < 60U || ftmap[i] >= 80U) errs++;
                }
                for (uint32_t i = 80U; i < 100U; i++) {
                    if (ftmap[i] < 80U || ftmap[i] >= 100U) errs++;
                }
                for (uint32_t i = 100U; i < snap1b; i++) {
                    if (ftmap[i] < 100U) errs++;
                }
            } else {
                errs++;
            }
            close(rfd);
        } else {
            errs++;
        }
        unlink(pr_path);
        pgsp_test_cleanup_arena_rec(a, snap1b);
        cfg_pgsp_record = saved_rec_p;
        cfg_pgsp_auto = saved_auto;
    }

    cfg_pgsp_hops = saved_hops;

    // 2. 3-zone placement: Zone 1 >= pgsp_zone1_start_page, Zone 2 >= pgsp_zone2_start_page
    uint32_t sz1 = pgsp_zone1_start_page;
    uint32_t sz2 = pgsp_zone2_start_page;
    if (pool_total_pages > 2048U) {
        pgsp_zone1_start_page = 256U;
        pgsp_zone2_start_page = 512U;
        int32_t p_z1 = pool_alloc_pages(1U, NULL);
        int32_t p_z2 = pool_alloc_pages_from(pgsp_zone2_start_page, 1U, NULL);
        int32_t p_z0 = pool_alloc_pages_from(0U, 1U, NULL);
        if (p_z1 < 0 || (uint32_t)p_z1 < 256U) errs++;
        if (p_z2 < 0 || (uint32_t)p_z2 < 512U) errs++;
        if (p_z0 < 0 || (uint32_t)p_z0 >= 256U) errs++;
        if (p_z0 >= 0) pool_free_pages((uint32_t)p_z0, 1U);
        if (p_z1 >= 0) pool_free_pages((uint32_t)p_z1, 1U);
        if (p_z2 >= 0) pool_free_pages((uint32_t)p_z2, 1U);
    }
    pgsp_zone1_start_page = sz1;
    pgsp_zone2_start_page = sz2;

    // 3. Multi-surface plan merge preserves existing children and adds newly discovered offsets
    FaListPlan p_small, p_large;
    memset(&p_small, 0, sizeof(p_small));
    memset(&p_large, 0, sizeof(p_large));
    p_small.uniform = 1; p_small.state = 1; p_small.node_off = 0x20; p_small.body_bytes = 256;
    p_small.n_children = 1; p_small.ch[0].off = 0x40; p_small.ch[0].lines = 2;
    p_large.uniform = 1; p_large.state = 1; p_large.node_off = 0x20; p_large.body_bytes = 320;
    p_large.n_children = 2;
    p_large.ch[0].off = 0x40; p_large.ch[0].lines = 2; p_large.ch[0].has_sub = 1; p_large.ch[0].sub_off = 0x10;
    p_large.ch[1].off = 0x88; p_large.ch[1].lines = 1;
    pgsp_merge_list_plan(&p_small, &p_large);
    if (p_small.n_children != 2 || p_small.body_bytes != 320 ||
        p_small.ch[0].has_sub != 1 || p_small.ch[1].off != 0x88) errs++;

    // 3b. pgsp_merge_list_plan edge cases: non-uniform ignored, node_off mismatch, sub2 upgrade, cap
    FaListPlan p_nonuni;
    memset(&p_nonuni, 0, sizeof(p_nonuni));
    p_nonuni.uniform = 0; p_nonuni.n_children = 3;
    pgsp_merge_list_plan(&p_small, &p_nonuni);
    if (p_small.n_children != 2) errs++;

    FaListPlan p_diff_sm, p_diff_lg;
    memset(&p_diff_sm, 0, sizeof(p_diff_sm));
    memset(&p_diff_lg, 0, sizeof(p_diff_lg));
    p_diff_sm.uniform = 1; p_diff_sm.state = 1; p_diff_sm.node_off = 0x30; p_diff_sm.n_children = 1;
    pgsp_merge_list_plan(&p_small, &p_diff_sm);
    if (p_small.node_off != 0x20 || p_small.n_children != 2) errs++;
    p_diff_lg.uniform = 1; p_diff_lg.state = 1; p_diff_lg.node_off = 0x30; p_diff_lg.n_children = 3;
    pgsp_merge_list_plan(&p_small, &p_diff_lg);
    if (p_small.node_off != 0x30 || p_small.n_children != 3) errs++;

    // sub2 upgrade and FA_MAX_CHILDREN cap
    FaListPlan p_cap;
    memset(&p_cap, 0, sizeof(p_cap));
    p_cap.uniform = 1; p_cap.state = 1; p_cap.node_off = 0x20; p_cap.n_children = 1;
    p_cap.ch[0].off = 0x40;
    FaListPlan p_fill;
    memset(&p_fill, 0, sizeof(p_fill));
    p_fill.uniform = 1; p_fill.state = 1; p_fill.node_off = 0x20;
    p_fill.n_children = FA_MAX_CHILDREN;
    p_fill.ch[0].off = 0x40; p_fill.ch[0].has_sub2 = 1; p_fill.ch[0].sub2_off = 0x18;
    for (uint8_t i = 1; i < FA_MAX_CHILDREN; i++) {
        p_fill.ch[i].off = (uint16_t)(0x50 + i * 8);
    }
    pgsp_merge_list_plan(&p_cap, &p_fill);
    if (p_cap.n_children != FA_MAX_CHILDREN || !p_cap.ch[0].has_sub2 || p_cap.ch[0].sub2_off != 0x18) errs++;
    FaListPlan p_extra;
    memset(&p_extra, 0, sizeof(p_extra));
    p_extra.uniform = 1; p_extra.state = 1; p_extra.node_off = 0x20; p_extra.n_children = 1;
    p_extra.ch[0].off = 0x180;
    pgsp_merge_list_plan(&p_cap, &p_extra);
    if (p_cap.n_children != FA_MAX_CHILDREN) errs++;

    // 4. 3-hop pgsp_record_plan_children() records hop1, hop2, hop3 with child_wave
    {
        uint32_t **saved_sord = pgsp_slab_ord;
        size_t ot_bytes = (size_t)MAX_PAGES * sizeof(uint32_t *);
        uint32_t **ord_tab = (uint32_t **)mmap(NULL, ot_bytes, PROT_READ | PROT_WRITE,
                                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        PgspOrdHdr *hdrs[8];
        int nhdrs = 0;
        uint16_t ah = pgsp_test_make_arena(128, 0x889000ULL);
        uint8_t *root = (uint8_t *)arena_alloc(ah, 128, 1);
        uint8_t *hop1 = (uint8_t *)arena_alloc(ah, 128, 1);
        uint8_t *hop2 = (uint8_t *)arena_alloc(ah, 128, 1);
        uint8_t *hop3 = (uint8_t *)arena_alloc(ah, 128, 1);
        if (ord_tab != MAP_FAILED && root && hop1 && hop2 && hop3) {
            pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, root, 0);
            pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, hop1, 1);
            pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, hop2, 2);
            pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 32, hop3, 3);
            pgsp_slab_ord = ord_tab;
            pgsp_rec_snap_ord[ah] = 64U;
            *(void **)(root + 0x40) = hop1;
            *(void **)(hop1 + 0x10) = hop2;
            *(void **)(hop2 + 0x18) = hop3;
            FaListPlan pl3;
            memset(&pl3, 0, sizeof(pl3));
            pl3.uniform = 1; pl3.state = 1; pl3.node_off = 0x20; pl3.body_bytes = 96;
            pl3.n_children = 1;
            pl3.ch[0].off = 0x40;
            pl3.ch[0].has_sub = 1; pl3.ch[0].sub_off = 0x10;
            pl3.ch[0].has_sub2 = 1; pl3.ch[0].sub2_off = 0x18;
            pgsp_record_plan_children(&pl3, root + 0x20, 1U, (uintptr_t)pool_base, pgsp_hw_bytes(), 1U);
            if (!pgsp_rank_map[ah] || !pgsp_min_wave[ah]) {
                errs++;
            } else {
                for (uint32_t ord = 1; ord <= 3; ord++) {
                    if (pgsp_rank_map[ah][ord] == 0xFFFFFFFFU || pgsp_min_wave[ah][ord] != 1U) errs++;
                }
            }
            pgsp_test_cleanup_arena_rec(ah, 64U);
        } else {
            errs++;
        }
        if (hop3) dispatch_free(hop3);
        if (hop2) dispatch_free(hop2);
        if (hop1) dispatch_free(hop1);
        if (root) dispatch_free(root);
        for (int i = 0; i < nhdrs; i++) munmap(hdrs[i], hdrs[i]->map_bytes);
        if (ord_tab != MAP_FAILED) munmap(ord_tab, ot_bytes);
        pgsp_slab_ord = saved_sord;
    }

    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}

__attribute__((visibility("default")))
void fa_test_pgsp_zones(uint32_t *out_z1, uint32_t *out_z2) {
    ensure_init();
    if (out_z1) *out_z1 = pgsp_zone1_start_page;
    if (out_z2) *out_z2 = pgsp_zone2_start_page;
}

__attribute__((visibility("default")))
int fa_test_auto_pgsp(void) {
    int errs = 0;

    // 1. Opt-in safety: default FA_PGSP_AUTO=0 never activates Map::loadData hook
    if (cfg_pgsp_auto != 0 || auto_pgsp_hook_active != 0) errs++;

    // 2. Sanitize stem edge cases
    char buf[128];
    auto_pgsp_sanitize_stem("/home/user/saves/My Base!.ZIP", buf, sizeof(buf));
    if (strcmp(buf, "My_Base") != 0) errs++;
    auto_pgsp_sanitize_stem("...hidden_save.zip", buf, sizeof(buf));
    if (strcmp(buf, "hidden_save") != 0) errs++;
    auto_pgsp_sanitize_stem("", buf, sizeof(buf));
    if (strcmp(buf, "default") != 0) errs++;
    auto_pgsp_sanitize_stem("/tmp/!!!.zip", buf, sizeof(buf));
    if (strcmp(buf, "default") != 0) errs++;

    // 3. Build path formatting
    char pbuf[512];
    auto_pgsp_build_path("/tmp/fa_test_dir", "/saves/ammo.zip", "abcdef0123456789", pbuf, sizeof(pbuf));
    if (strcmp(pbuf, "/tmp/fa_test_dir/ammo_abcdef01.pgsp") != 0) errs++;
    auto_pgsp_build_path("/tmp/fa_test_dir", "map.zip", "", pbuf, sizeof(pbuf));
    if (strcmp(pbuf, "/tmp/fa_test_dir/map_nobuild0.pgsp") != 0) errs++;

    // 4. Nested directory creation
    char base_dir[256], nested_dir[320];
    snprintf(base_dir, sizeof(base_dir), "/tmp/fa_auto_unit_%d", (int)getpid());
    snprintf(nested_dir, sizeof(nested_dir), "%s/sub/dir", base_dir);
    if (auto_pgsp_ensure_dir(nested_dir) != 0) errs++;

    // 5. Miss -> empty auto profile guard (no 0-entry file created)
    char saved_bid[65];
    memcpy(saved_bid, exe_build_id, sizeof(saved_bid));
    int saved_auto = cfg_pgsp_auto;
    int saved_end = cfg_pgsp_end;
    int saved_rec = pgsp_rec_active;
    const char *saved_rec_path = cfg_pgsp_record;

    snprintf(exe_build_id, sizeof(exe_build_id), "%s", "0123456789abcdef0123456789abcdef");
    cfg_pgsp_auto = 1;
    cfg_pgsp_end = 10;
    auto_pgsp_done_write = 0;

    char empty_path[512];
    auto_pgsp_build_path(nested_dir, "empty.zip", exe_build_id, empty_path, sizeof(empty_path));
    unlink(empty_path);
    snprintf(cfg_pgsp_record_buf, sizeof(cfg_pgsp_record_buf), "%s", empty_path);
    cfg_pgsp_record = cfg_pgsp_record_buf;
    pgsp_rec_active = 1;
    pgsp_maybe_finish_auto_record(11U);
    if (access(empty_path, F_OK) == 0) errs++;
    if (pgsp_rec_active != 0) errs++;

    // 6. Miss -> record -> finish write -> load replay hit -> teardown & reset
    char prof_path[512];
    auto_pgsp_build_path(nested_dir, "ammo.zip", exe_build_id, prof_path, sizeof(prof_path));
    unlink(prof_path);
    if (auto_pgsp_load_replay_file(prof_path) != 0) errs++;

    uint16_t a = next_arena;
    if (a < MAX_ARENAS) {
        init_arena(a, 0, 64, 0x20000ULL, 0);
        arena_sym_start[a] = 0x20000ULL;
        __atomic_store_n(&next_arena, (uint16_t)(a + 1U), __ATOMIC_RELEASE);
        pgsp_rec_snap_ord[a] = 80U;
        pgsp_has_w0[a] = 1U;
        for (uint32_t i = 0; i < 80U; i++) {
            pgsp_record_slot(a, i, 1U, 0U);
        }
        snprintf(cfg_pgsp_record_buf, sizeof(cfg_pgsp_record_buf), "%s", prof_path);
        cfg_pgsp_record = cfg_pgsp_record_buf;
        auto_pgsp_done_write = 0;
        pgsp_rec_active = 1;
        pgsp_maybe_finish_auto_record(11U);

        if (access(prof_path, R_OK) != 0) errs++;
        if (auto_pgsp_load_replay_file(prof_path) != 1) errs++;
        if (pgsp_num_entries != 1U) errs++;

        pgsp_teardown_replay_all();
        if (pgsp_entries != NULL || pgsp_num_entries != 0U) errs++;

        futex_lock(&pgsp_rec_lock);
        pgsp_reset_record_state_locked();
        futex_unlock(&pgsp_rec_lock);
        if (pgsp_rec_map_cap[a] != 0U || pgsp_rank_map[a] != NULL) errs++;

        arena_sym_start[a] = 0;
    }

    // Restore globals and clean up temp dir
    cfg_pgsp_auto = saved_auto;
    cfg_pgsp_end = saved_end;
    pgsp_rec_active = saved_rec;
    cfg_pgsp_record = saved_rec_path;
    auto_pgsp_done_write = 0;
    memcpy(exe_build_id, saved_bid, sizeof(exe_build_id));

    unlink(prof_path);
    unlink(empty_path);
    rmdir(nested_dir);
    char sub_dir[300];
    snprintf(sub_dir, sizeof(sub_dir), "%s/sub", base_dir);
    rmdir(sub_dir);
    rmdir(base_dir);

    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}

static int   g_ap_mock_calls;
static void *g_ap_mock_a1, *g_ap_mock_a2, *g_ap_mock_a4;
static const void *g_ap_mock_a3;

static void mock_map_load_data(void *map_ptr, void *deser, const void *gms, void *observer) {
    g_ap_mock_a1 = map_ptr;
    g_ap_mock_a2 = deser;
    g_ap_mock_a3 = gms;
    g_ap_mock_a4 = observer;
    g_ap_mock_calls++;
}

__attribute__((visibility("default")))
int fa_test_auto_pgsp_e2e(void) {
    ensure_init();
    int errs = 0;

    // 1. Extra auto_pgsp_sanitize_stem() edge cases
    char sbuf[128];
    auto_pgsp_sanitize_stem("save_name.TMP", sbuf, sizeof(sbuf));
    if (strcmp(sbuf, "save_name") != 0) errs++;
    char long_in[160];
    memset(long_in, 'a', 140);
    memcpy(long_in + 140, ".zip", 4);
    long_in[144] = '\0';
    auto_pgsp_sanitize_stem(long_in, sbuf, sizeof(sbuf));
    if (strlen(sbuf) != 96U) errs++;
    auto_pgsp_sanitize_stem("abc___...zip", sbuf, sizeof(sbuf));
    if (strcmp(sbuf, "abc") != 0) errs++;
    auto_pgsp_sanitize_stem("x.zip", NULL, 0);
    auto_pgsp_sanitize_stem("x.zip", sbuf, 0);

    // A long directory prefix must not displace the save name. Ignore
    // incomplete arguments even when the last bytes happen to be ".zip".
    char args[1400];
    const char prefix[] = "factorio\0--benchmark";
    const char suffix[] = "/My Base.ZIP";
    memcpy(args, prefix, sizeof(prefix));
    memset(args + sizeof(prefix), 'a', sizeof(args) - sizeof(prefix) - sizeof(suffix));
    memcpy(args + sizeof(args) - sizeof(suffix), suffix, sizeof(suffix));
    if (auto_pgsp_cmdline_stem(args, sizeof(args) - 1, sbuf, sizeof(sbuf))) errs++;
    if (!auto_pgsp_cmdline_stem(args, sizeof(args), sbuf, sizeof(sbuf)) ||
        strcmp(sbuf, "My_Base") != 0) errs++;

    // 2. auto_pgsp_resolve_dir() custom vs default
    const char *saved_auto_dir = cfg_pgsp_auto_dir;
    char dbuf[512];
    cfg_pgsp_auto_dir = "/custom/fa_pgsp_dir";
    auto_pgsp_resolve_dir(dbuf, sizeof(dbuf));
    if (strcmp(dbuf, "/custom/fa_pgsp_dir") != 0) errs++;
    cfg_pgsp_auto_dir = NULL;
    auto_pgsp_resolve_dir(dbuf, sizeof(dbuf));
    if (dbuf[0] != '/' || strstr(dbuf, "factorio_alloc") == NULL) errs++;
    cfg_pgsp_auto_dir = saved_auto_dir;

    // 3. auto_pgsp_detect_save_stem() prefers real save over /mods/ zip
    char st_base[128], st_mods[160], st_saves[160], st_mod_zip[220], st_save_zip[220];
    snprintf(st_base, sizeof(st_base), "/tmp/fa_autostem_%d", (int)getpid());
    snprintf(st_mods, sizeof(st_mods), "%s/mods", st_base);
    snprintf(st_saves, sizeof(st_saves), "%s/saves", st_base);
    snprintf(st_mod_zip, sizeof(st_mod_zip), "%s/space_mod.zip", st_mods);
    snprintf(st_save_zip, sizeof(st_save_zip), "%s/My_Mega_Base.zip", st_saves);
    if (auto_pgsp_ensure_dir(st_mods) == 0 && auto_pgsp_ensure_dir(st_saves) == 0) {
        int mfd = open(st_mod_zip, O_RDWR | O_CREAT | O_TRUNC, 0644);
        int sfd = open(st_save_zip, O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (mfd >= 0 && sfd >= 0) {
            auto_pgsp_detect_save_stem(sbuf, sizeof(sbuf));
            if (strcmp(sbuf, "My_Mega_Base") != 0) errs++;
            close(sfd);
            auto_pgsp_detect_save_stem(sbuf, sizeof(sbuf));
            if (strcmp(sbuf, "space_mod") != 0) errs++;
            close(mfd);
        } else {
            if (mfd >= 0) close(mfd);
            if (sfd >= 0) close(sfd);
            errs++;
        }
        unlink(st_save_zip);
        unlink(st_mod_zip);
        rmdir(st_saves);
        rmdir(st_mods);
        rmdir(st_base);
    } else {
        errs++;
    }

    // 4. auto_pgsp_load_replay_file() rejects malformed files
    char bad_path[192];
    snprintf(bad_path, sizeof(bad_path), "/tmp/fa_auto_bad_%d.pgsp", (int)getpid());
    char saved_bid[65];
    memcpy(saved_bid, exe_build_id, sizeof(saved_bid));
    memcpy(exe_build_id, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
           sizeof(exe_build_id));

    struct {
        PgspFileHeader hdr;
        PgspArenaEntry ent;
    } bad_f;
    memset(&bad_f, 0, sizeof(bad_f));
    bad_f.hdr.magic = PGSP_MAGIC;
    bad_f.hdr.version = PGSP_VERSION;
    bad_f.hdr.num_entries = 1U;
    memcpy(bad_f.hdr.build_id, exe_build_id, sizeof(bad_f.hdr.build_id));

    for (int tc = 0; tc < 6; tc++) {
        size_t wsz = sizeof(bad_f);
        PgspFileHeader saved_h = bad_f.hdr;
        if (tc == 0) bad_f.hdr.magic = 0x12345678U;
        else if (tc == 1) bad_f.hdr.version = PGSP_VERSION + 1U;
        else if (tc == 2) bad_f.hdr.num_entries = 0U;
        else if (tc == 3) wsz = sizeof(PgspFileHeader) - 4U;
        else if (tc == 4) snprintf(bad_f.hdr.build_id, sizeof(bad_f.hdr.build_id), "%s", "deadbeef");
        else if (tc == 5) bad_f.hdr.build_id[sizeof(bad_f.hdr.build_id) - 1U] = '0';
        int bfd = open(bad_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (bfd >= 0) {
            ssize_t wr = write(bfd, &bad_f, wsz);
            close(bfd);
            if (wr != (ssize_t)wsz) errs++;
        } else {
            errs++;
        }
        if (auto_pgsp_load_replay_file(bad_path) != 0 || pgsp_entries != NULL) errs++;
        bad_f.hdr = saved_h;
    }
    unlink(bad_path);

    // 5. Full hook_map_load_data() 2-load E2E cycle + attach + active-replay teardown
    void *saved_orig_ml = orig_map_load_raw;
    int saved_auto = cfg_pgsp_auto;
    int saved_end = cfg_pgsp_end;
    int saved_rec = pgsp_rec_active;
    const char *saved_rec_p = cfg_pgsp_record;
    const char *saved_rep_p = cfg_pgsp_replay;
    int saved_done = auto_pgsp_done_write;
    int saved_hook_act = auto_pgsp_hook_active;
    saved_auto_dir = cfg_pgsp_auto_dir;

    char e2e_dir[160], e2e_zip[220];
    snprintf(e2e_dir, sizeof(e2e_dir), "/tmp/fa_autoe2e_%d", (int)getpid());
    snprintf(e2e_zip, sizeof(e2e_zip), "%s/e2e_save.zip", e2e_dir);
    if (auto_pgsp_ensure_dir(e2e_dir) != 0) {
        memcpy(exe_build_id, saved_bid, sizeof(exe_build_id));
        return -1;
    }
    int zfd = open(e2e_zip, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (zfd < 0) {
        rmdir(e2e_dir);
        memcpy(exe_build_id, saved_bid, sizeof(exe_build_id));
        return -1;
    }

    // 6. install_auto_pgsp_hook() precedence when manual record path is set
    cfg_pgsp_auto = 1;
    cfg_pgsp_record = "/tmp/manual_rec.bin";
    cfg_pgsp_replay = NULL;
    auto_pgsp_hook_active = 0;
    install_auto_pgsp_hook();
    if (auto_pgsp_hook_active != 0) errs++;

    cfg_pgsp_record = NULL;
    cfg_pgsp_replay = NULL;
    cfg_pgsp_auto_dir = e2e_dir;
    cfg_pgsp_end = 10;
    auto_pgsp_done_write = 0;
    orig_map_load_raw = (void *)&mock_map_load_data;
    g_ap_mock_calls = 0;

    void *s1 = (void *)(uintptr_t)0x1111;
    void *s2 = (void *)(uintptr_t)0x2222;
    const void *s3 = (const void *)(uintptr_t)0x3333;
    void *s4 = (void *)(uintptr_t)0x4444;

    // 1st load: miss -> recording starts
    hook_map_load_data(s1, s2, s3, s4);
    if (g_ap_mock_calls != 1 || g_ap_mock_a1 != s1 || g_ap_mock_a2 != s2 ||
        g_ap_mock_a3 != s3 || g_ap_mock_a4 != s4) errs++;
    if (__atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE) != 1 ||
        cfg_pgsp_replay != NULL || cfg_pgsp_record == NULL) errs++;

    char rec_path[512];
    snprintf(rec_path, sizeof(rec_path), "%s", cfg_pgsp_record ? cfg_pgsp_record : "");

    // Create two arenas: a_empty (live_pages == 0) and a_busy (live_pages > 0)
    uint16_t a_empty = pgsp_test_make_arena(64, 0x310000ULL);
    uint16_t a_busy  = pgsp_test_make_arena(64, 0x320000ULL);
    void *busy_obj = arena_alloc(a_busy, 64, 0);
    if (!busy_obj) errs++;
    pgsp_rec_snap_ord[a_empty] = 80U;
    pgsp_rec_snap_ord[a_busy]  = 80U;
    pgsp_has_w0[a_empty] = 1U;
    pgsp_has_w0[a_busy]  = 1U;
    for (uint32_t i = 0; i < 80U; i++) {
        pgsp_record_slot(a_empty, i, 1U, 0U);
        pgsp_record_slot(a_busy,  i, 1U, 0U);
    }
    // Without CBM or 1.1 TLM, a repeated surface advances the fallback clock.
    // Finish only after every surface on the last sampled tick had its turn.
    int saved_tick_hook = pgsp_clock, saved_start = cfg_pgsp_start;
    FaEolInfo saved_eol = fa_eol;
    pgsp_clock = 0;
    cfg_pgsp_start = cfg_pgsp_end;
    pgsp_tick = (uint32_t)cfg_pgsp_end - 1U;
    pgsp_snapped = 1; // Synthetic ordinal snapshot above.
    fa_eol.list_count = 1;
    struct EmptyList { void *node; uint32_t count; };
    struct EmptyList first = { &first, 0 }, second = { &second, 0 };
    fa_eol.entry_stride = sizeof(first);
    fa_eol.count_off = offsetof(struct EmptyList, count);
    pgsp_record_eol_common(&first);
    pgsp_record_eol_common(&second);
    if (pgsp_tick != 10U || !pgsp_rec_active || auto_pgsp_done_write) errs++;
    pgsp_record_eol_common(&first);
    if (pgsp_tick != 11U || pgsp_rec_active || !auto_pgsp_done_write) errs++;
    fa_eol = saved_eol;
    cfg_pgsp_start = saved_start;
    pgsp_clock = saved_tick_hook;

    // 2nd load: hit -> loads 2 entries, attaches a_empty, skips a_busy
    hook_map_load_data(s1, s2, s3, s4);
    if (g_ap_mock_calls != 2) errs++;
    if (!cfg_pgsp_replay || cfg_pgsp_record != NULL || pgsp_num_entries != 2U) errs++;
    if (!__atomic_load_n(&arena_pgsp_active[a_empty], __ATOMIC_ACQUIRE)) errs++;
    if (__atomic_load_n(&arena_pgsp_active[a_busy], __ATOMIC_ACQUIRE)) errs++;

    // Allocate 16 objects from active replay arena, free 8, teardown while 8 remain live
    void *live[16];
    for (int i = 0; i < 16; i++) {
        live[i] = arena_alloc(a_empty, 64, 0);
        if (!live[i]) errs++;
    }
    for (int i = 0; i < 8; i++) {
        if (live[i]) dispatch_free(live[i]);
    }
    pgsp_teardown_replay_all();
    if (__atomic_load_n(&arena_pgsp_active[a_empty], __ATOMIC_ACQUIRE) != 0 ||
        pgsp_entries != NULL) errs++;
    for (int i = 8; i < 16; i++) {
        if (live[i]) dispatch_free(live[i]);
    }
    if (busy_obj) dispatch_free(busy_obj);

    futex_lock(&pgsp_rec_lock);
    pgsp_reset_record_state_locked();
    futex_unlock(&pgsp_rec_lock);
    arena_sym_start[a_empty] = 0;
    arena_sym_start[a_busy]  = 0;

    close(zfd);
    if (rec_path[0]) unlink(rec_path);
    unlink(e2e_zip);
    rmdir(e2e_dir);

    // Restore globals
    orig_map_load_raw = saved_orig_ml;
    cfg_pgsp_auto = saved_auto;
    cfg_pgsp_auto_dir = saved_auto_dir;
    cfg_pgsp_end = saved_end;
    pgsp_rec_active = saved_rec;
    cfg_pgsp_record = saved_rec_p;
    cfg_pgsp_replay = saved_rep_p;
    auto_pgsp_done_write = saved_done;
    auto_pgsp_hook_active = saved_hook_act;
    memcpy(exe_build_id, saved_bid, sizeof(exe_build_id));

    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}

__attribute__((visibility("default")))
int fa_test_pgsp_enm11_cat_and_hbm(void) {
    ensure_init();
    int errs = 0;

    uint32_t **s_sord = pgsp_slab_ord;
    FaEnmInfo s_enm = fa_enm;
    FaHbmInfo s_hbm = fa_hbm;
    int s_sn = pgsp_snapped;
    int s_st = cfg_pgsp_start, s_en = cfg_pgsp_end, s_str = cfg_pgsp_stride;
    int s_hops = cfg_pgsp_hops;
    uint64_t s_enm_lt = pgsp_enm_last_tick;
    uint64_t s_hbm_lt = pgsp_hbm_last_tick;

    size_t ot_bytes = (size_t)MAX_PAGES * sizeof(uint32_t *);
    uint32_t **ord_tab = (uint32_t **)mmap(NULL, ot_bytes, PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (ord_tab == MAP_FAILED) return -1;
    PgspOrdHdr *hdrs[16];
    int nhdrs = 0;

    pgsp_slab_ord = ord_tab;
    pgsp_snapped = 1;
    cfg_pgsp_start = 0;
    cfg_pgsp_end = 100;
    cfg_pgsp_stride = 1;
    cfg_pgsp_hops = 0;
    pgsp_enm_last_tick = 0ULL;
    pgsp_hbm_last_tick = 0ULL;

    // 1. v1.1 ENM category vector walk (mode=2, has_cat_loop=1)
    uint16_t a_sub = pgsp_test_make_arena(256, 0x910000ULL);
    uint16_t a_es  = pgsp_test_make_arena(128, 0x911000ULL);
    uint16_t a_buf = pgsp_test_make_arena(128, 0x912000ULL);
    uint8_t *sub = (uint8_t *)arena_alloc(a_sub, 256, 1);
    uint8_t *cat_arr = (uint8_t *)arena_alloc(a_buf, 128, 1);
    void **es_vec0 = (void **)arena_alloc(a_buf, 128, 1);
    void **es_vec1 = (void **)arena_alloc(a_buf, 128, 1);
    uint8_t *es0 = (uint8_t *)arena_alloc(a_es, 128, 1);
    uint8_t *es1 = (uint8_t *)arena_alloc(a_es, 128, 1);
    uint8_t *es2 = (uint8_t *)arena_alloc(a_es, 128, 1);
    uint8_t *net = (uint8_t *)arena_alloc(a_buf, 128, 1);
    uint8_t *enm = (uint8_t *)calloc(1, 256);

    if (sub && cat_arr && es_vec0 && es_vec1 && es0 && es1 && es2 && net && enm) {
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, sub, 0);
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, es0, 0);
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, es1, 1);
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, es2, 2);
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, es_vec0, 0);
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, es_vec1, 1);

        pgsp_rec_snap_ord[a_sub] = 16U;
        pgsp_rec_snap_ord[a_es]  = 16U;
        pgsp_rec_snap_ord[a_buf] = 16U;

        // Category 0: es0, corrupt ptr, es1
        es_vec0[0] = es0;
        es_vec0[1] = (void *)(uintptr_t)0xdeadbeef0000ULL;
        es_vec0[2] = es1;
        // Category 1: es2
        es_vec1[0] = es2;

        *(void **)(cat_arr + 0x10) = es_vec0;
        *(void **)(cat_arr + 0x18) = es_vec0 + 3;
        *(void **)(cat_arr + 0x40 + 0x10) = es_vec1;
        *(void **)(cat_arr + 0x40 + 0x18) = es_vec1 + 1;

        // Circular lists: enm+0x10 -> net -> enm+0x10, net+0x20 -> sub -> net+0x20
        *(void **)(enm + 0x10) = net;
        *(void **)(net + 0x00) = enm + 0x10;
        *(void **)(net + 0x20) = sub;
        *(void **)(sub + 0x00) = net + 0x20;
        *(void **)(sub + 0xc8) = cat_arr;
        *(void **)(sub + 0xd0) = cat_arr + 0x80;
        *(void **)(sub + 0x40) = sub + 0x30; // empty Rb_tree

        memset(&fa_enm, 0, sizeof(fa_enm));
        fa_enm.valid = 1;
        fa_enm.mode = 2;
        fa_enm.net_list_off = 0x10;
        fa_enm.sub_list_off = 0x20;
        fa_enm.vec_begin_off = 0x10;
        fa_enm.vec_end_off = 0x18;
        fa_enm.has_cat_loop = 1;
        fa_enm.cat_begin_off = 0xc8;
        fa_enm.cat_end_off = 0xd0;
        fa_enm.cat_stride = 0x40;
        fa_enm.src_begin_off = 0x10;
        fa_enm.src_end_off = 0x18;
        fa_enm.tree_hdr_off = 0x30;
        fa_enm.tree_left_off = 0x40;

        pgsp_record_enm_common(enm, 10U);
        if (!pgsp_rank_map[a_es] ||
            pgsp_rank_map[a_es][0] == 0xFFFFFFFFU ||
            pgsp_rank_map[a_es][1] == 0xFFFFFFFFU ||
            pgsp_rank_map[a_es][2] == 0xFFFFFFFFU) {
            errs++;
        }
        if (!pgsp_rank_map[a_buf] ||
            pgsp_rank_map[a_buf][0] == 0xFFFFFFFFU ||
            pgsp_rank_map[a_buf][1] == 0xFFFFFFFFU) {
            errs++;
        }
        pgsp_test_cleanup_arena_rec(a_sub, 16U);
        pgsp_test_cleanup_arena_rec(a_es,  16U);
        pgsp_test_cleanup_arena_rec(a_buf, 16U);
    } else {
        errs++;
    }

    // 2. HeatBufferManager walk (pgsp_record_hbm_common) with corrupt pointer
    uint16_t a_hn   = pgsp_test_make_arena(128, 0x913000ULL);
    uint16_t a_hbuf = pgsp_test_make_arena(128, 0x914000ULL);
    uint8_t *hn0 = (uint8_t *)arena_alloc(a_hn, 128, 1);
    uint8_t *hn1 = (uint8_t *)arena_alloc(a_hn, 128, 1);
    uint8_t *hb0 = (uint8_t *)arena_alloc(a_hbuf, 128, 1);
    uint8_t *hb1 = (uint8_t *)arena_alloc(a_hbuf, 128, 1);
    void **hvec = (void **)arena_alloc(a_hbuf, 128, 1);
    uint8_t *hbm = (uint8_t *)calloc(1, 256);

    if (hn0 && hn1 && hb0 && hb1 && hvec && hbm) {
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, hn0, 0);
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, hn1, 1);
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, hb0, 0);
        pgsp_test_bind_slab_ord(ord_tab, hdrs, &nhdrs, 16, hb1, 1);
        pgsp_rec_snap_ord[a_hn]   = 16U;
        pgsp_rec_snap_ord[a_hbuf] = 16U;

        *(void **)(hn0 + 0x20) = hb0;
        *(void **)(hn0 + 0x28) = hb0 + 64;
        *(void **)(hn1 + 0x20) = hb1;
        *(void **)(hn1 + 0x28) = hb1 + 64;
        hvec[0] = hn0;
        hvec[1] = (void *)(uintptr_t)0xbadc0de0000ULL;
        hvec[2] = hn1;
        *(void **)(hbm + 0x50) = hvec;
        *(void **)(hbm + 0x58) = hvec + 3;

        memset(&fa_hbm, 0, sizeof(fa_hbm));
        fa_hbm.valid = 1;
        fa_hbm.vec_begin_off = 0x50;
        fa_hbm.vec_end_off = 0x58;
        fa_hbm.net_buf_begin_off = 0x20;
        fa_hbm.net_buf_end_off = 0x28;

        pgsp_record_hbm_common(hbm, 12U);
        if (!pgsp_rank_map[a_hn] ||
            pgsp_rank_map[a_hn][0] == 0xFFFFFFFFU ||
            pgsp_rank_map[a_hn][1] == 0xFFFFFFFFU) {
            errs++;
        }
        if (!pgsp_rank_map[a_hbuf] ||
            pgsp_rank_map[a_hbuf][0] == 0xFFFFFFFFU ||
            pgsp_rank_map[a_hbuf][1] == 0xFFFFFFFFU) {
            errs++;
        }
        pgsp_test_cleanup_arena_rec(a_hn,   16U);
        pgsp_test_cleanup_arena_rec(a_hbuf, 16U);
    } else {
        errs++;
    }

    free(hbm); free(enm);
    if (hvec) dispatch_free(hvec);
    if (hb1) dispatch_free(hb1);
    if (hb0) dispatch_free(hb0);
    if (hn1) dispatch_free(hn1);
    if (hn0) dispatch_free(hn0);
    if (net) dispatch_free(net);
    if (es2) dispatch_free(es2);
    if (es1) dispatch_free(es1);
    if (es0) dispatch_free(es0);
    if (es_vec1) dispatch_free(es_vec1);
    if (es_vec0) dispatch_free(es_vec0);
    if (cat_arr) dispatch_free(cat_arr);
    if (sub) dispatch_free(sub);
    for (int i = 0; i < nhdrs; i++) munmap(hdrs[i], hdrs[i]->map_bytes);
    munmap(ord_tab, ot_bytes);

    pgsp_slab_ord = s_sord;
    fa_enm = s_enm;
    fa_hbm = s_hbm;
    pgsp_snapped = s_sn;
    cfg_pgsp_start = s_st;
    cfg_pgsp_end = s_en;
    cfg_pgsp_stride = s_str;
    cfg_pgsp_hops = s_hops;
    pgsp_enm_last_tick = s_enm_lt;
    pgsp_hbm_last_tick = s_hbm_lt;

    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}

static uint64_t pgsp_test_step(void *counter) {
    return ++*(uint32_t *)counter;
}

static void pgsp_test_eol2(void *arr, void *iter) {
    if (arr) ++*(int *)iter;
}

static void pgsp_test_eol3(void *arr, int flag, void *iter) {
    if (arr) *(int *)iter += flag;
}

int fa_test_pgsp_clock(void) {
    int active = pgsp_rec_active, step = pgsp_step_clock, clock = pgsp_clock;
    int start = cfg_pgsp_start, snap = pgsp_snapped, errs = 0;
    uint32_t tick = pgsp_tick, count = 0, other = 0;
    void *orig = orig_pin_tick_raw;
    orig_pin_tick_raw = (void *)&pgsp_test_step;
    cfg_pgsp_start = 10;
    pgsp_snapped = 0;
    pgsp_tick = pgsp_tick_arr_cnt = 0;
    pgsp_rec_active = 1;
    pgsp_clock = PGSP_CLOCK_UNSET;
    pgsp_step_clock = 0;
    pgsp_record_eol_common(&count);
    pgsp_record_eol_common(&other);
    pgsp_record_eol_common(&count);
    pgsp_record_cbm_common(NULL);
    if (pgsp_tick != 2 || pgsp_clock != PGSP_CLOCK_EOL) errs++;
    pgsp_clock = PGSP_CLOCK_UNSET;
    pgsp_record_cbm_common(NULL);
    pgsp_record_eol_common(&other);
    if (pgsp_tick != 3 || pgsp_clock != PGSP_CLOCK_CBM) errs++;
    pgsp_step_clock = 1;
    if (hook_pin_tick(&count) != 1) errs++;
    pgsp_record_cbm_common(NULL);
    pgsp_record_cbm_common(NULL);
    pgsp_record_eol_common(&count);
    if (hook_pin_tick(&count) != 2 || pgsp_tick != 5) errs++;
    pgsp_rec_active = 0;
    if (hook_pin_tick(&count) != 3 || pgsp_tick != 5) errs++;
    // Simulate an Auto-PGSP miss with the pin fallback already installed.
    void *eol = orig_pin_eol_raw;
    int auto_mode = cfg_pgsp_auto, called = 0;
    cfg_pgsp_auto = 1;
    pgsp_step_clock = 0;
    pgsp_rec_active = 1;
    pgsp_record_cbm_common(NULL);
    orig_pin_eol_raw = (void *)&pgsp_test_eol2;
    hook_pin_eol_2arg(&count, &called);
    hook_pin_eol_2arg(&other, &called);
    if (called != 2 || pgsp_tick != 6 || pgsp_clock != PGSP_CLOCK_CBM) errs++;
    orig_pin_eol_raw = (void *)&pgsp_test_eol3;
    hook_pin_eol_3arg(&count, 7, &called);
    pgsp_record_cbm_common(NULL);
    if (called != 9 || pgsp_tick != 7 || pgsp_clock != PGSP_CLOCK_EOL) errs++;
    pgsp_rec_active = 0;
    hook_pin_eol_3arg(&count, 4, &called);
    if (called != 13 || pgsp_tick != 7) errs++;
    orig_pin_eol_raw = eol;
    cfg_pgsp_auto = auto_mode;
    pgsp_last_cbm_tick = 0;
    orig_pin_tick_raw = orig;
    cfg_pgsp_start = start;
    pgsp_tick_arr_cnt = 0;
    pgsp_rec_active = active;
    pgsp_step_clock = step;
    pgsp_clock = clock;
    pgsp_tick = tick;
    pgsp_snapped = snap;
    return errs;
}

static void pgsp_test_control(void *obj, uint64_t tick, void *out) {
    (void)obj;
    (void)tick;
    ++*(unsigned *)out;
}

static void pgsp_test_finish(void *out, size_t start) {
    (void)out;
    (void)start;
}

// Driven by tests/pgsp_pipeline.py in separate record and replay processes.
// Exercise the real environment loader, recorder, mint, handoff and release.
int fa_test_pgsp_pipeline(int mode) {
    ensure_init();
    if (mode == 2) return !pgsp_entries || pgsp_plan.header || cfg_scout;
    enum { N = 256, SIZE = 16384 };
    struct List { void *node; uint32_t count; } list = {NULL, N};
    fa_eol.list_count = 1;
    fa_eol.entry_stride = sizeof(list);
    fa_eol.count_off = offsetof(struct List, count);
    uint16_t aid = pgsp_test_make_arena(SIZE, 0x970000ULL);
    if (aid >= MAX_ARENAS) return 2;
    if (mode) {
        if (!pgsp_plan.header || pgsp_plan.header->hints != N || !cfg_scout) return 3;
        pgsp_setup_replay_arena(aid, arena_sym_start[aid]);
        if (!arena_pgsp_active[aid] || arena_pgsp[aid]->nslabs < 2) return 4;
    }
    void *obj[N];
    if (!mode) {
        if (!orig_pgsp_map_load || !pgsp_waiting_for_map) return 17;
        list.node = &list;
        pgsp_record_eol_common(&list);
        pgsp_record_cbm_common(NULL);
        pgsp_advance_clock();
        if (pgsp_tick || pgsp_snapped || pgsp_clock) return 18;
        // A menu map can itself load and exhaust the entire window.
        pgsp_map_load_fn load = (pgsp_map_load_fn)fa_map_load.addr;
        unsigned calls = 0;
        load(&calls, &calls, &calls, &calls);
        obj[0] = arena_alloc(aid, SIZE, 0);
        if (!obj[0]) return 19;
        list.node = obj[0];
        *(void **)obj[0] = &list;
        for (int i = 0; i <= cfg_pgsp_end; i++) pgsp_record_eol_common(&list);
        if (!pgsp_trace.count || !pgsp_rank_map[aid] || pgsp_rec_snap_ord[aid] != 1) return 20;
        load(&calls, &calls, &calls, &calls);
        if (calls != 2 || pgsp_waiting_for_map || pgsp_clock || pgsp_tick || pgsp_snapped ||
            pgsp_tick_arr_cnt || pgsp_trace.count || pgsp_rank_map[aid] ||
            pgsp_rec_snap_ord[aid] || pgsp_rec_ord[aid] != 1) return 21;
    }
    for (unsigned i = mode ? 0 : 1; i < N; i++) {
        obj[i] = arena_alloc(aid, SIZE, 0);
        if (!obj[i]) return 5;
    }
    if (!mode) {
        if (!pgsp_rec_active || !pgsp_trace.limit) return 6;
        void **tail = &list.node;
        for (unsigned i = 0; i < N; i++) {
            *tail = obj[(73 * i) % N];
            tail = *tail;
        }
        *tail = &list;
        // Put a control subobject after each list link. The detour should
        // record the vector once even when both workers enter the update.
        uintptr_t vt[] = { (uintptr_t)pgsp_test_control };
        void *controls[N];
        for (unsigned i = 0; i < N; i++) {
            controls[i] = (uint8_t *)obj[i] + sizeof(void *);
            *(uintptr_t **)controls[i] = vt;
        }
        unsigned visits[2] = {0};
        struct Manager {
            void **begin, **end;
            uint64_t tick;
            unsigned *out;
            size_t next;
        } manager = {controls, controls + N, 0, visits, 0};
        fa_cbm = (FaCbmInfo){
            .begin_off = offsetof(struct Manager, begin), .end_off = offsetof(struct Manager, end),
            .tick_off = offsetof(struct Manager, tick), .mt_out_off = offsetof(struct Manager, out),
            .atomic_off = offsetof(struct Manager, next), .mt_stride = sizeof(unsigned),
            .finish_addr = (uintptr_t)pgsp_test_finish
        };
        for (unsigned i = 0; i < 3; i++) {
            pgsp_record_eol_common(&list);
            uint32_t first = pgsp_trace.count;
            manager.next = 0;
            manager.tick++;
            fa_cbm_update(&manager, 0);
            fa_cbm_update(&manager, 1);
            if (pgsp_trace.count != first + N || visits[0] != (i + 1) * N || visits[1]) return 15;
            for (unsigned j = 0; j < N; j++) {
                PgspVisit v = pgsp_trace.events[first + j];
                if (v.consumer != TRACE_CBM || v.wave != 2 || v.ord != j || v.entry != aid) return 16;
            }
        }
        pgsp_write_profile();
    } else {
        if (arena_pgsp_active[aid] || scout_plan_match((uint8_t *)&list) != 0) return 7;
        list.count = 900;
        if (scout_plan_match((uint8_t *)&list) >= 0) return 8;
        for (unsigned i = 0; i < N; i++) {
            size_t off = (uintptr_t)obj[(73 * i) % N] - (uintptr_t)pool_base;
            if (pgsp_plan.lines[i] != (off >> 6) + 1U) return 9;
        }
        scout_shared.epoch = 9;
        scout_shared.state = 2;
        scout_set_lead(32);
        scout_walk_plan(0, 0, 8);
        if (pgsp_plan.issued) return 10;
        scout_walk_plan(0, 0, 9);
        if (pgsp_plan.issued != 32) return 11;
        pgsp_plan.duration[0] = 10000;
        scout_walk_plan(0, 0, 9);
        if (pgsp_plan.issued != 32 + N) return 12;
    }
    for (unsigned i = 0; i < N; i++) dispatch_free(obj[i]);
    if (mode) {
        if (arenas[aid].live_pages) return 13;
        scout_walk_plan(0, 0, 9);
        if (pgsp_plan.missing != N || pgsp_plan.issued != 32 + N) return 14;
        scout_shared.state = 0;
    }
    return 0;
}
