// ============================================================================
// Per-batch flat target-list cache for TargetingLogic::findNearestEnemy
// (FA_TT_VIEW)
//
// Linux 2.1.28: During a single TurretTargetManager batch, Map::updateEntities
// runs only TurretTargetManager:
//   1. TurretTargetManager::prepare(MapTick, unsigned int) on the main thread
//   2. TurretTargetManager::update(unsigned int) across worker threads
//      (strictly read-only on Chunk::militaryTargets and entities)
//   3. ThreadPool::synchronize()
//   4. TurretTargetManager::finish() on the main thread
//
// Between the end of prepare() and the entry of finish(), membership and order
// of every Chunk::militaryTargets[force_idx] intrusive linked list are stable.
// We cache repeated dense lists (len >= 2) as compact, ordered arrays of
// EntityWithOwner* pointers in per-worker bump arenas indexed by a lock-free
// open-addressed hash table keyed on the list sentinel pointer. The cache is
// cleared at finish() and gated on tt_batch_active so calls outside a batch
// (e.g., Turret::update) fall straight through to the native linked list.
//
// Modes: 0 = off, 1 = live, 2 = shadow (build/verify against live list)
// ============================================================================

enum {
    TT_PREPARE_SIZE  = 0x14f,
    TT_FINISH_SIZE   = 0x134,
    TT_FIND_SIZE     = 0x16c3,

    TT_TABLE_BITS    = 13,
    TT_TABLE_SIZE    = (1U << TT_TABLE_BITS),
    TT_TABLE_MASK    = (TT_TABLE_SIZE - 1U),
    TT_MAX_PROBE     = 16,

    TT_VIEW_MAX_LIST = 4096,
    TT_ARENA_WORDS   = 65536, // 512 KB per worker bump arena (pages fault on use)

    TT_VAL_INPROG    = 0,
    TT_VAL_SKIP      = 1
};

#define TT_HASH_MUL 0x9e3779b97f4a7c15ULL

typedef struct {
    uintptr_t key;
    uintptr_t val; // 0 = in-progress, 1 = skip/uncacheable, >=4 = aligned FaTtView*
} FaTtSlot;

typedef struct {
    uintptr_t end_tagged; // (uintptr_t)&items[n] | 1ULL
    uintptr_t items[];
} FaTtView;

typedef struct FaTtWorker {
    struct FaTtWorker *next;
    uint32_t dirty_count;
    uint32_t arena_used;
    uint16_t dirty_slots[TT_TABLE_SIZE];
    uintptr_t arena[TT_ARENA_WORDS];
} FaTtWorker;

typedef struct {
    unsigned long batches;
    unsigned long outside;
    unsigned long singleton;
    unsigned long builds;
    unsigned long build_ents;
    unsigned long hits;
    unsigned long hit_ents;
    unsigned long in_prog;
    unsigned long skip_cap;
    unsigned long probe_extra;
    unsigned long probe_full;
    unsigned long len2_3;
    unsigned long len4_15;
    unsigned long len16p;
    unsigned long checked;
    unsigned long mism;
} FaTtViewStats;

static int cfg_tt_view, tt_view_active;
static uint8_t tt_batch_active;
static FaTtSlot *g_tt_table;
static FaTtWorker *g_tt_workers_head;
static __thread FaTtWorker *tls_tt_worker;
static FaTtViewStats tt_stats;

static inline uintptr_t tt_ld_ptr(const void *p) {
    uintptr_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline size_t tt_hash(uintptr_t sentinel) {
    return (size_t)(((sentinel >> 4) * TT_HASH_MUL) >> (64 - TT_TABLE_BITS));
}

static int tt_ensure_table(void) {
    FaTtSlot *t = __atomic_load_n(&g_tt_table, __ATOMIC_ACQUIRE);
    if (t) return 1;
    size_t sz = TT_TABLE_SIZE * sizeof(FaTtSlot);
    void *p = mmap(NULL, sz, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return 0;
    FaTtSlot *expected = NULL;
    if (__atomic_compare_exchange_n(&g_tt_table, &expected, (FaTtSlot *)p, 0,
                                    __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
        return 1;
    }
    munmap(p, sz);
    return expected != NULL;
}

static FaTtWorker *tt_get_worker(void) {
    FaTtWorker *w = tls_tt_worker;
    if (w) return w;
    size_t sz = (sizeof(FaTtWorker) + 4095U) & ~(size_t)4095U;
    void *p = mmap(NULL, sz, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return NULL;
    w = (FaTtWorker *)p;
    FaTtWorker *old = __atomic_load_n(&g_tt_workers_head, __ATOMIC_ACQUIRE);
    for (;;) {
        w->next = old;
        if (__atomic_compare_exchange_n(&g_tt_workers_head, &old, w, 0,
                                        __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            break;
        }
    }
    tls_tt_worker = w;
    return w;
}

static void tt_view_reset_batch(void) {
    FaTtSlot *table = __atomic_load_n(&g_tt_table, __ATOMIC_ACQUIRE);
    if (!table) return;
    FaTtWorker *w = __atomic_load_n(&g_tt_workers_head, __ATOMIC_ACQUIRE);
    while (w) {
        uint32_t dc = w->dirty_count;
        for (uint32_t i = 0; i < dc; i++) {
            uint16_t slot = w->dirty_slots[i];
            __atomic_store_n(&table[slot].val, 0ULL, __ATOMIC_RELAXED);
            __atomic_store_n(&table[slot].key, 0ULL, __ATOMIC_RELAXED);
        }
        w->dirty_count = 0;
        w->arena_used = 0;
        w = w->next;
    }
}

static void fa_tt_view_on_prepare(void) {
    if (__atomic_load_n(&tt_batch_active, __ATOMIC_ACQUIRE)) {
        tt_view_reset_batch();
    }
    __atomic_store_n(&tt_batch_active, 1, __ATOMIC_RELEASE);
    if (cfg_stats >= 2 || cfg_tt_view == 2) {
        __atomic_fetch_add(&tt_stats.batches, 1UL, __ATOMIC_RELAXED);
    }
}

static void fa_tt_view_on_finish(void) {
    __atomic_store_n(&tt_batch_active, 0, __ATOMIC_RELEASE);
    tt_view_reset_batch();
}

static inline void tt_record_len(size_t n) {
    if (n <= 3)       __atomic_fetch_add(&tt_stats.len2_3, 1UL, __ATOMIC_RELAXED);
    else if (n <= 15) __atomic_fetch_add(&tt_stats.len4_15, 1UL, __ATOMIC_RELAXED);
    else              __atomic_fetch_add(&tt_stats.len16p, 1UL, __ATOMIC_RELAXED);
}

static inline FaTtView *tt_view_handle_hit(uintptr_t v, size_t probe,
                                           int record_stats, int shadow_verify,
                                           const uintptr_t *live_ents,
                                           size_t live_n, int live_overflow) {
    if (v < 4) {
        if (record_stats) {
            if (v == TT_VAL_INPROG)
                __atomic_fetch_add(&tt_stats.in_prog, 1UL, __ATOMIC_RELAXED);
            else
                __atomic_fetch_add(&tt_stats.skip_cap, 1UL, __ATOMIC_RELAXED);
        }
        return NULL;
    }
    FaTtView *view = (FaTtView *)v;
    size_t vlen = ((size_t)(view->end_tagged & ~(uintptr_t)1ULL) - (size_t)view->items) /
                  sizeof(uintptr_t);
    if (record_stats) {
        __atomic_fetch_add(&tt_stats.hits, 1UL, __ATOMIC_RELAXED);
        __atomic_fetch_add(&tt_stats.hit_ents, (unsigned long)vlen, __ATOMIC_RELAXED);
        if (probe > 0)
            __atomic_fetch_add(&tt_stats.probe_extra, 1UL, __ATOMIC_RELAXED);
        tt_record_len(vlen);
    }
    if (shadow_verify) {
        __atomic_fetch_add(&tt_stats.checked, 1UL, __ATOMIC_RELAXED);
        if (live_overflow || live_n != vlen ||
            memcmp(view->items, live_ents, vlen * sizeof(uintptr_t)) != 0) {
            __atomic_fetch_add(&tt_stats.mism, 1UL, __ATOMIC_RELAXED);
            return NULL;
        }
    }
    return view;
}

static inline FaTtView *tt_view_lookup_or_build(void *sentinel_ptr, void *head_ptr,
                                                int record_stats, int shadow_verify) {
    if (!__atomic_load_n(&tt_batch_active, __ATOMIC_ACQUIRE)) {
        if (record_stats)
            __atomic_fetch_add(&tt_stats.outside, 1UL, __ATOMIC_RELAXED);
        return NULL;
    }
    if (head_ptr == sentinel_ptr) return NULL;
    void *next1 = (void *)tt_ld_ptr(head_ptr);
    if (next1 == sentinel_ptr) {
        if (record_stats)
            __atomic_fetch_add(&tt_stats.singleton, 1UL, __ATOMIC_RELAXED);
        return NULL;
    }

    FaTtSlot *table = g_tt_table;
    if (!table) return NULL;

    uintptr_t live_ents[TT_VIEW_MAX_LIST];
    size_t live_n = 0;
    int live_overflow = 0;
    if (shadow_verify) {
        const uint8_t *cur = (const uint8_t *)head_ptr;
        while (cur != (const uint8_t *)sentinel_ptr) {
            if (live_n >= TT_VIEW_MAX_LIST) {
                live_overflow = 1;
                break;
            }
            live_ents[live_n++] = tt_ld_ptr(cur + 0x10);
            cur = (const uint8_t *)tt_ld_ptr(cur);
        }
    }

    uintptr_t sentinel = (uintptr_t)sentinel_ptr;
    size_t h = tt_hash(sentinel);

    for (size_t p = 0; p < TT_MAX_PROBE; p++) {
        size_t idx = (h + p) & TT_TABLE_MASK;
        uintptr_t k = __atomic_load_n(&table[idx].key, __ATOMIC_ACQUIRE);
        if (k == sentinel) {
            uintptr_t v = __atomic_load_n(&table[idx].val, __ATOMIC_ACQUIRE);
            return tt_view_handle_hit(v, p, record_stats, shadow_verify,
                                      live_ents, live_n, live_overflow);
        }
        if (k == 0) {
            FaTtWorker *w = tt_get_worker();
            if (!w || w->dirty_count >= TT_TABLE_SIZE) {
                if (record_stats)
                    __atomic_fetch_add(&tt_stats.skip_cap, 1UL, __ATOMIC_RELAXED);
                return NULL;
            }
            uintptr_t zero = 0;
            if (__atomic_compare_exchange_n(&table[idx].key, &zero, sentinel, 0,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                w->dirty_slots[w->dirty_count++] = (uint16_t)idx;
                size_t avail = TT_ARENA_WORDS - w->arena_used;
                uintptr_t *dst = &w->arena[w->arena_used];
                size_t n = 0;
                const uint8_t *cur = (const uint8_t *)head_ptr;
                int aborted = 0;
                while (cur != (const uint8_t *)sentinel_ptr) {
                    if (n >= TT_VIEW_MAX_LIST || 1U + n >= avail) {
                        aborted = 1;
                        break;
                    }
                    dst[1U + n] = tt_ld_ptr(cur + 0x10);
                    n++;
                    cur = (const uint8_t *)tt_ld_ptr(cur);
                }
                if (aborted || n < 2) {
                    __atomic_store_n(&table[idx].val, (uintptr_t)TT_VAL_SKIP, __ATOMIC_RELEASE);
                    if (record_stats)
                        __atomic_fetch_add(&tt_stats.skip_cap, 1UL, __ATOMIC_RELAXED);
                    return NULL;
                }
                dst[0] = (uintptr_t)&dst[1U + n] | 1ULL;
                w->arena_used += (uint32_t)(1U + n);
                __atomic_store_n(&table[idx].val, (uintptr_t)dst, __ATOMIC_RELEASE);
                if (record_stats) {
                    __atomic_fetch_add(&tt_stats.builds, 1UL, __ATOMIC_RELAXED);
                    __atomic_fetch_add(&tt_stats.build_ents, (unsigned long)n, __ATOMIC_RELAXED);
                    if (p > 0)
                        __atomic_fetch_add(&tt_stats.probe_extra, 1UL, __ATOMIC_RELAXED);
                    tt_record_len(n);
                }
                if (shadow_verify) {
                    if (live_overflow || n != live_n ||
                        memcmp(&dst[1], live_ents, n * sizeof(uintptr_t)) != 0) {
                        __atomic_fetch_add(&tt_stats.mism, 1UL, __ATOMIC_RELAXED);
                        return NULL;
                    }
                }
                return (FaTtView *)dst;
            }
            if (zero == sentinel) {
                uintptr_t v = __atomic_load_n(&table[idx].val, __ATOMIC_ACQUIRE);
                return tt_view_handle_hit(v, p, record_stats, shadow_verify,
                                          live_ents, live_n, live_overflow);
            }
        }
    }

    if (record_stats)
        __atomic_fetch_add(&tt_stats.probe_full, 1UL, __ATOMIC_RELAXED);
    return NULL;
}

static FaTtView *fa_tt_view_get_live(void *sentinel_ptr, void *head_ptr) {
    return tt_view_lookup_or_build(sentinel_ptr, head_ptr, 0, 0);
}

static FaTtView *fa_tt_view_get_count(void *sentinel_ptr, void *head_ptr) {
    return tt_view_lookup_or_build(sentinel_ptr, head_ptr, 1, 0);
}

static FaTtView *fa_tt_view_get_shadow(void *sentinel_ptr, void *head_ptr) {
    return tt_view_lookup_or_build(sentinel_ptr, head_ptr, 1, 1);
}

static void fa_tt_view_report(void) {
    char buf[512];
    int n = snprintf(buf, sizeof(buf),
        "[FA TT_VIEW] mode=%d batches=%lu outside=%lu singleton=%lu "
        "builds=%lu build_ents=%lu hits=%lu hit_ents=%lu in_prog=%lu "
        "skip_cap=%lu probe_extra=%lu probe_full=%lu "
        "len2_3=%lu len4_15=%lu len16p=%lu checked=%lu mism=%lu\n",
        cfg_tt_view,
        __atomic_load_n(&tt_stats.batches, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.outside, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.singleton, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.builds, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.build_ents, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.hits, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.hit_ents, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.in_prog, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.skip_cap, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.probe_extra, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.probe_full, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.len2_3, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.len4_15, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.len16p, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.checked, __ATOMIC_RELAXED),
        __atomic_load_n(&tt_stats.mism, __ATOMIC_RELAXED));
    if (n > 0) fa_write_stderr(buf, (size_t)n);
}

static int fa_tt_view_install(void) {
    if (!fa_build_id_2128(exe_build_id, exe_build_id_valid)) return 0;

    uintptr_t prepare_base = fa_symbol_at_size(
        "_ZN19TurretTargetManager7prepareE7MapTickj", TT_PREPARE_SIZE);
    uintptr_t finish_base = fa_symbol_at_size(
        "_ZN19TurretTargetManager6finishEv", TT_FINISH_SIZE);
    uintptr_t find_base = fa_symbol_at_size(
        "_ZN14TargetingLogic16findNearestEnemyER6Turret", TT_FIND_SIZE);
    if (!prepare_base || !finish_base || !find_base) return 0;

    static const uint8_t fp_prepare[6] = {
        0x31, 0xc0, 0x48, 0x87, 0x43, 0x40
    };
    static const uint8_t fp_finish[6] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57
    };
    static const uint8_t fp_enter[10] = {
        0x49, 0x8b, 0x1e, 0x4c, 0x39, 0xf3, 0x75, 0x1b, 0xeb, 0xa1
    };
    static const uint8_t fp_next1[8] = {
        0x48, 0x8b, 0x1b, 0x4c, 0x39, 0xf3, 0x74, 0x88
    };
    static const uint8_t fp_next2[17] = {
        0x48, 0x8b, 0x1b, 0x4c, 0x39, 0xf3,
        0x0f, 0x85, 0x67, 0xfc, 0xff, 0xff,
        0xe9, 0xea, 0xfb, 0xff, 0xff
    };

    uintptr_t s_prepare = prepare_base + 0x13a;
    uintptr_t s_finish  = finish_base + 0x000;
    uintptr_t s_enter   = find_base + 0x5b5;
    uintptr_t s_next1   = find_base + 0x5d0;
    uintptr_t s_next2   = find_base + 0x965;

    if (memcmp((const void *)s_prepare, fp_prepare, sizeof(fp_prepare)) != 0 ||
        memcmp((const void *)s_finish,  fp_finish,  sizeof(fp_finish))  != 0 ||
        memcmp((const void *)s_enter,   fp_enter,   sizeof(fp_enter))   != 0 ||
        memcmp((const void *)s_next1,   fp_next1,   sizeof(fp_next1))   != 0 ||
        memcmp((const void *)s_next2,   fp_next2,   sizeof(fp_next2))   != 0) {
        return 0;
    }

    if (!tt_ensure_table()) return 0;

    uint8_t *page = fa_rscan_alloc_near(find_base);
    if (!page) return 0;

    FaRsEmit e = { page, 4096U, 0, 0 };
    FaRsPatch patches[5];

    uintptr_t find_done   = find_base + 0x560;
    uintptr_t find_native = find_base + 0x5d8;
    uintptr_t find_body   = find_base + 0x5dc;

    // 1. TurretTargetManager::prepare +0x13a (6B)
    patches[0] = (FaRsPatch){ s_prepare, rs_pc(&e), sizeof(fp_prepare) };
    rs_bytes(&e, fp_prepare, sizeof(fp_prepare));
    rs_call_fn(&e, (uintptr_t)fa_tt_view_on_prepare);
    rs_jmp_abs(&e, s_prepare + sizeof(fp_prepare));

    // 2. TurretTargetManager::finish +0x000 (6B)
    rs_align16(&e);
    patches[1] = (FaRsPatch){ s_finish, rs_pc(&e), sizeof(fp_finish) };
    rs_u8(&e, 0x57); // push %rdi
    rs_call_fn(&e, (uintptr_t)fa_tt_view_on_finish);
    rs_u8(&e, 0x5f); // pop %rdi
    rs_bytes(&e, fp_finish, sizeof(fp_finish));
    rs_jmp_abs(&e, s_finish + sizeof(fp_finish));

    // 3. TargetingLogic::findNearestEnemy +0x5b5 (10B)
    rs_align16(&e);
    patches[2] = (FaRsPatch){ s_enter, rs_pc(&e), sizeof(fp_enter) };
    rs_bytes(&e, "\x49\x8b\x1e", 3); // mov (%r14), %rbx
    rs_bytes(&e, "\x4c\x39\xf3", 3); // cmp %r14, %rbx
    rs_bytes(&e, "\x0f\x84", 2);     // je L_empty
    size_t j_empty = e.pos;
    rs_u32(&e, 0);

    size_t j_native_batch = 0;
    size_t j_native_jb = 0;
    size_t j_native_single = 0;
    size_t j_fast_hit = 0;
    int inline_fast = (cfg_tt_view == 1 && cfg_stats < 2);
    if (inline_fast) {
        rs_bytes(&e, "\x48\xb8", 2); // movabs $&tt_batch_active, %rax
        rs_u64(&e, (uint64_t)(uintptr_t)&tt_batch_active);
        rs_bytes(&e, "\x80\x38\x00", 3); // cmpb $0, (%rax)
        rs_bytes(&e, "\x0f\x84", 2);     // je L_native
        j_native_batch = e.pos;
        rs_u32(&e, 0);

        rs_bytes(&e, "\x4c\x89\xf0", 3); // mov %r14, %rax
        rs_bytes(&e, "\x48\xb9", 2);     // movabs $TT_HASH_MUL, %rcx
        rs_u64(&e, TT_HASH_MUL);
        rs_bytes(&e, "\x48\xc1\xe8\x04", 4); // shr $4, %rax
        rs_bytes(&e, "\x48\x0f\xaf\xc1", 4); // imul %rcx, %rax
        rs_bytes(&e, "\x48\xc1\xe8\x33", 4); // shr $51, %rax
        rs_bytes(&e, "\x48\xc1\xe0\x04", 4); // shl $4, %rax
        rs_bytes(&e, "\x48\xb9", 2);         // movabs $g_tt_table, %rcx
        rs_u64(&e, (uint64_t)(uintptr_t)g_tt_table);
        rs_bytes(&e, "\x48\x01\xc8", 3);     // add %rcx, %rax
        rs_bytes(&e, "\x4c\x39\x30", 3);     // cmp %r14, (%rax)
        rs_bytes(&e, "\x0f\x85", 2);         // jne L_miss_or_coll
        size_t j_miss = e.pos;
        rs_u32(&e, 0);

        rs_bytes(&e, "\x48\x8b\x40\x08", 4); // mov 8(%rax), %rax
        rs_bytes(&e, "\x48\x83\xf8\x04", 4); // cmp $4, %rax
        rs_bytes(&e, "\x0f\x82", 2);         // jb L_native
        j_native_jb = e.pos;
        rs_u32(&e, 0);

        rs_u8(&e, 0xe9); // jmp L_view_hit
        j_fast_hit = e.pos;
        rs_u32(&e, 0);

        size_t lbl_miss = e.pos;
        int32_t d_miss = (int32_t)(lbl_miss - (j_miss + 4U));
        memcpy(e.buf + j_miss, &d_miss, 4);

        rs_bytes(&e, "\x4c\x39\x33", 3); // cmp %r14, (%rbx)
        rs_bytes(&e, "\x0f\x84", 2);     // je L_native (singleton)
        j_native_single = e.pos;
        rs_u32(&e, 0);
    }

    uintptr_t helper_fn = (cfg_tt_view == 2) ? (uintptr_t)fa_tt_view_get_shadow
                        : (cfg_stats >= 2)   ? (uintptr_t)fa_tt_view_get_count
                                             : (uintptr_t)fa_tt_view_get_live;
    rs_bytes(&e, "\x4c\x89\xf7", 3); // mov %r14, %rdi
    rs_bytes(&e, "\x48\x89\xde", 3); // mov %rbx, %rsi
    rs_call_fn(&e, helper_fn);
    rs_bytes(&e, "\xf2\x44\x0f\x10\x55\xc8", 6); // movsd -0x38(%rbp), %xmm10
    rs_bytes(&e, "\x45\x0f\x57\xdb", 4);         // xorps %xmm11, %xmm11
    rs_bytes(&e, "\x48\x85\xc0", 3);             // test %rax, %rax
    rs_bytes(&e, "\x0f\x84", 2);                 // jz L_native
    size_t j_native_null = e.pos;
    rs_u32(&e, 0);

    size_t lbl_view_hit = e.pos;
    rs_bytes(&e, "\x4c\x8b\x30", 3);     // mov (%rax), %r14   (end_tagged)
    rs_bytes(&e, "\x48\x8d\x58\x09", 4); // lea 9(%rax), %rbx  (&items[0] | 1)
    rs_bytes(&e, "\x4c\x8b\x60\x08", 4); // mov 8(%rax), %r12  (items[0])
    rs_jmp_abs(&e, find_body);

    size_t lbl_empty = e.pos;
    rs_jmp_abs(&e, find_done);

    size_t lbl_native = e.pos;
    rs_jmp_abs(&e, find_native);

    int32_t d_empty = (int32_t)(lbl_empty - (j_empty + 4U));
    int32_t d_null  = (int32_t)(lbl_native - (j_native_null + 4U));
    memcpy(e.buf + j_empty, &d_empty, 4);
    memcpy(e.buf + j_native_null, &d_null, 4);
    if (inline_fast) {
        int32_t d_nb = (int32_t)(lbl_native - (j_native_batch + 4U));
        int32_t d_nj = (int32_t)(lbl_native - (j_native_jb + 4U));
        int32_t d_ns = (int32_t)(lbl_native - (j_native_single + 4U));
        int32_t d_fh = (int32_t)(lbl_view_hit - (j_fast_hit + 4U));
        memcpy(e.buf + j_native_batch, &d_nb, 4);
        memcpy(e.buf + j_native_jb, &d_nj, 4);
        memcpy(e.buf + j_native_single, &d_ns, 4);
        memcpy(e.buf + j_fast_hit, &d_fh, 4);
    }

    // 4. Shared next-step stub for +0x5d0 (8B) and +0x965 (6B)
    rs_align16(&e);
    uintptr_t next_stub = rs_pc(&e);
    patches[3] = (FaRsPatch){ s_next1, next_stub, sizeof(fp_next1) };
    patches[4] = (FaRsPatch){ s_next2, next_stub, 6 };
    rs_bytes(&e, "\xf6\xc3\x01", 3); // test $1, %bl
    rs_bytes(&e, "\x0f\x84", 2);     // jz L_native_next
    size_t j_nat_next = e.pos;
    rs_u32(&e, 0);
    rs_bytes(&e, "\x48\x83\xc3\x08", 4); // add $8, %rbx
    rs_bytes(&e, "\x4c\x39\xf3", 3);     // cmp %r14, %rbx
    rs_bytes(&e, "\x0f\x84", 2);         // je L_next_done
    size_t j_next_done1 = e.pos;
    rs_u32(&e, 0);
    rs_bytes(&e, "\x4c\x8b\x63\xff", 4); // mov -1(%rbx), %r12
    rs_jmp_abs(&e, find_body);

    size_t lbl_nat_next = e.pos;
    rs_bytes(&e, "\x48\x8b\x1b", 3); // mov (%rbx), %rbx
    rs_bytes(&e, "\x4c\x39\xf3", 3); // cmp %r14, %rbx
    rs_bytes(&e, "\x0f\x84", 2);     // je L_next_done
    size_t j_next_done2 = e.pos;
    rs_u32(&e, 0);
    rs_jmp_abs(&e, find_native);

    size_t lbl_next_done = e.pos;
    rs_jmp_abs(&e, find_done);

    int32_t d_nn  = (int32_t)(lbl_nat_next - (j_nat_next + 4U));
    int32_t d_nd1 = (int32_t)(lbl_next_done - (j_next_done1 + 4U));
    int32_t d_nd2 = (int32_t)(lbl_next_done - (j_next_done2 + 4U));
    memcpy(e.buf + j_nat_next, &d_nn, 4);
    memcpy(e.buf + j_next_done1, &d_nd1, 4);
    memcpy(e.buf + j_next_done2, &d_nd2, 4);

    if (e.oom || mprotect(page, 4096U, PROT_READ | PROT_EXEC) != 0) {
        munmap(page, 4096U);
        return 0;
    }

    return fa_patch_branches(patches, 5, 0);
}
