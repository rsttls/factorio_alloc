// ============================================================================
// Global 64 KiB Free-Page Bitmap, Arena Min-Heap, Worker TLS, OS Fallback
// ============================================================================

static inline void page_bm_set_free(uint32_t p) {
    uint32_t w = p >> 6;
    uint32_t b = p & 63;
    page_bm_l2[w] |= (1ULL << b);
    page_bm_l1[w >> 6] |= (1ULL << (w & 63));
}

static inline void page_bm_clear_free(uint32_t p) {
    uint32_t w = p >> 6;
    uint32_t b = p & 63;
    uint64_t nw = (page_bm_l2[w] &= ~(1ULL << b));
    if (nw == 0) {
        page_bm_l1[w >> 6] &= ~(1ULL << (w & 63));
    }
}

static void page_bm_set_range(uint32_t p, uint32_t npages) {
    uint32_t end = p + npages;
    while (p < end) {
        uint32_t w = p >> 6;
        uint32_t b = p & 63U;
        uint32_t take = 64U - b;
        if (take > end - p) take = end - p;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        page_bm_l2[w] |= mask;
        page_bm_l1[w >> 6] |= (1ULL << (w & 63U));
        p += take;
    }
}

static void page_bm_clear_range(uint32_t p, uint32_t npages) {
    uint32_t end = p + npages;
    while (p < end) {
        uint32_t w = p >> 6;
        uint32_t b = p & 63U;
        uint32_t take = 64U - b;
        if (take > end - p) take = end - p;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        uint64_t nw = (page_bm_l2[w] &= ~mask);
        if (nw == 0) {
            page_bm_l1[w >> 6] &= ~(1ULL << (w & 63U));
        }
        p += take;
    }
}

// Materialize 1 GiB HugeTLB slices [s0 .. s1] outside pool_lock so other threads
// never stall on pool_lock while the kernel zeroes a 1 GiB page.
static int materialize_1g_slices(uint32_t s0, uint32_t s1) {
    int need_work = 0;
    for (uint32_t s = s0; s <= s1; s++) {
        int st = __atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE);
        if (st == 3) return -1;
        if (st != 2) need_work = 1;
    }
    if (!need_work) return 0;

    const size_t slice_1g = 1ULL << 30;
    int ok = 0;
    futex_lock(&huge_lock);
    for (uint32_t s = s0; s <= s1; s++) {
        int st = __atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE);
        if (st == 2) continue;
        if (st == 3) {
            ok = -1;
            break;
        }
        if (__atomic_load_n(&pool_huge_failed, __ATOMIC_RELAXED) ||
            ((size_t)s << 30) >= pool_huge_budget) {
            __atomic_store_n(&slice_state[s], 2, __ATOMIC_RELEASE);
            continue;
        }
        uint8_t *cur = pool_base + ((size_t)s << 30);
        void *hp = TEST_FAIL_HUGE ? MAP_FAILED :
                   mmap(cur, slice_1g, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | MAP_HUGE_1GB | MAP_POPULATE | MAP_FIXED,
                        -1, 0);
        if (hp == MAP_FAILED) {
            __atomic_store_n(&pool_huge_failed, 1, __ATOMIC_RELAXED);
            void *rp = TEST_FAIL_RESTORE ? MAP_FAILED :
                       mmap(cur, slice_1g, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
            if (rp != MAP_FAILED) {
                madvise(cur, slice_1g, MADV_HUGEPAGE);
                __atomic_store_n(&slice_state[s], 2, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&slice_state[s], 3, __ATOMIC_RELEASE);
                ok = -1;
                break;
            }
        } else {
            __atomic_store_n(&pool_is_1gb, 1, __ATOMIC_RELAXED);
            __atomic_fetch_add(&pool_huge_bytes, slice_1g, __ATOMIC_RELAXED);
            __atomic_store_n(&slice_state[s], 2, __ATOMIC_RELEASE);
        }
    }
    futex_unlock(&huge_lock);
    return ok;
}

// Allocate `npages` contiguous 64 KiB pages at the lowest available physical offset >= min_page
static int32_t pool_alloc_pages_from(uint32_t min_page, uint32_t npages, int *is_fresh) {
    if (npages == 0 || npages > pool_total_pages) return -1;
    uint32_t limit = pool_total_pages;
    if (min_page > limit - npages) min_page = 0;
    uint32_t alloc_p = 0;
    int fresh = 0;

    futex_lock(&pool_lock);

    for (int attempt = 0; attempt < 2; attempt++) {
        uint32_t start_p = (attempt == 0) ? min_page : 0U;
        if (attempt == 1 && min_page == 0) break;

        if (npages == 1 && (start_p & 4095U) == 0U) {
            uint32_t g0 = start_p >> 12;
            uint32_t l1_cnt = (limit + 4095U) >> 12;
            for (uint32_t g = g0; g < l1_cnt; g++) {
                uint64_t l1 = page_bm_l1[g];
                if (!l1) continue;
                uint32_t w = (g << 6) + (uint32_t)__builtin_ctzll(l1);
                uint32_t b = (uint32_t)__builtin_ctzll(page_bm_l2[w]);
                uint32_t p = (w << 6) + b;
                if (p >= limit) break;
                page_bm_clear_free(p);
                uint32_t eff_cold = cold_start_page ? cold_start_page : pgsp_cold_start_page;
                if (eff_cold == 0 || p + 1U <= eff_cold) {
                    uint32_t prev_hw = pool_hot_hw;
                    if (p + 1U > pool_hot_hw) pool_hot_hw = p + 1U;
                    if (p + 1U > pool_high_water) pool_high_water = p + 1U;
                    fresh = (p >= prev_hw);
                } else {
                    uint32_t prev_hw = (pool_high_water > eff_cold) ? pool_high_water : eff_cold;
                    if (p + 1U > pool_high_water) pool_high_water = p + 1U;
                    fresh = (p >= prev_hw);
                }
                pool_live_pages += 1U;
                if (pool_live_pages > pool_peak_pages) pool_peak_pages = pool_live_pages;
                alloc_p = p;
                futex_unlock(&pool_lock);
                goto got_pages;
            }
            continue;
        }

        uint32_t p = start_p;
        while (p <= limit - npages) {
            uint32_t g = p >> 12;
            if (page_bm_l1[g] == 0) {
                p = (g + 1U) << 12;
                continue;
            }
            uint32_t w = p >> 6;
            uint64_t word = page_bm_l2[w] >> (p & 63U);
            if (word == 0) {
                p = (w + 1U) << 6;
                continue;
            }
            p += (uint32_t)__builtin_ctzll(word);
            if (p > limit - npages) break;

            uint32_t rem = npages;
            uint32_t cur = p;
            int ok = 1;
            while (rem > 0) {
                uint32_t cw = cur >> 6;
                uint32_t cb = cur & 63U;
                uint32_t need = 64U - cb;
                if (need > rem) need = rem;
                uint64_t shifted = page_bm_l2[cw] >> cb;
                uint64_t mask = (need == 64U) ? ~0ULL : ((1ULL << need) - 1ULL);
                if ((shifted & mask) != mask) {
                    uint32_t fail_off = (uint32_t)__builtin_ctzll(~shifted);
                    p = cur + fail_off + 1U;
                    ok = 0;
                    break;
                }
                cur += need;
                rem -= need;
            }
            if (ok) {
                page_bm_clear_range(p, npages);
                uint32_t eff_cold = cold_start_page ? cold_start_page : pgsp_cold_start_page;
                if (eff_cold == 0 || p + npages <= eff_cold) {
                    uint32_t prev_hw = pool_hot_hw;
                    if (p + npages > pool_hot_hw) pool_hot_hw = p + npages;
                    if (p + npages > pool_high_water) pool_high_water = p + npages;
                    fresh = (p >= prev_hw);
                } else if (p >= eff_cold) {
                    uint32_t prev_hw = (pool_high_water > eff_cold) ? pool_high_water : eff_cold;
                    if (p + npages > pool_high_water) pool_high_water = p + npages;
                    fresh = (p >= prev_hw);
                } else {
                    pool_hot_hw = eff_cold;
                    if (p + npages > pool_high_water) pool_high_water = p + npages;
                    fresh = 0;
                }
                pool_live_pages += npages;
                if (pool_live_pages > pool_peak_pages) pool_peak_pages = pool_live_pages;
                alloc_p = p;
                futex_unlock(&pool_lock);
                goto got_pages;
            }
        }
    }

    futex_unlock(&pool_lock);
    return -1;

got_pages:;
    uint32_t s0 = alloc_p >> 14;
    uint32_t s1 = (alloc_p + npages - 1U) >> 14;
    if (__builtin_expect(materialize_1g_slices(s0, s1) != 0, 0)) {
        futex_lock(&pool_lock);
        for (uint32_t s = s0; s <= s1; s++) {
            uint32_t sb = s << 14;
            uint32_t se = sb + (1U << 14);
            if (se > pool_total_pages) se = pool_total_pages;
            if (__atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE) == 3) {
                if (se > sb) page_bm_clear_range(sb, se - sb);
            } else {
                uint32_t rb = (alloc_p > sb) ? alloc_p : sb;
                uint32_t re = (alloc_p + npages < se) ? (alloc_p + npages) : se;
                if (re > rb) page_bm_set_range(rb, re - rb);
            }
        }
        if (pool_live_pages >= npages) pool_live_pages -= npages;
        futex_unlock(&pool_lock);
        return -1;
    }
    if (is_fresh) *is_fresh = fresh;
    return (int32_t)alloc_p;
}

static inline int32_t pool_alloc_pages(uint32_t npages, int *is_fresh) {
    return pool_alloc_pages_from(pgsp_zone1_start_page, npages, is_fresh);
}

static void pool_free_pages(uint32_t start_page, uint32_t npages) {
    if (npages == 32U) pgsp_plan_release(start_page);
    futex_lock(&pool_lock);
    page_live_bm_clear_range(start_page, npages);
    for (uint32_t k = 0; k < npages; k++) {
        __atomic_store_n(&page_metas[start_page + k].kind, KIND_FREE, __ATOMIC_RELEASE);
    }
    page_bm_set_range(start_page, npages);
    if (pool_live_pages >= npages) pool_live_pages -= npages;
    futex_unlock(&pool_lock);
}

static void pool_free_large(uint32_t head) {
    futex_lock(&pool_lock);
    PageMeta *pm = &page_metas[head];
    if (__builtin_expect(pm->kind != KIND_LARGE_HEAD, 0)) {
        futex_unlock(&pool_lock);
        abort();
    }
    uint32_t npages = pm->free_count;
    page_live_bm_clear_range(head, npages);
    for (uint32_t k = 0; k < npages; k++) {
        __atomic_store_n(&page_metas[head + k].kind, KIND_FREE, __ATOMIC_RELEASE);
    }
    page_bm_set_range(head, npages);
    if (pool_live_pages >= npages) pool_live_pages -= npages;
    futex_unlock(&pool_lock);
}

static inline void arena_heap_push(Arena *a, uint32_t pidx) {
    if (a->avail_len >= a->avail_cap) {
        uint32_t old_cap = a->avail_cap;
        uint32_t *old_heap = a->avail_heap;
        uint32_t ncap = (old_cap == 0) ? 16U : (old_cap << 1);
        size_t got_bytes = 0;
        uint32_t *nh = (uint32_t *)meta_alloc((size_t)ncap * sizeof(uint32_t), &got_bytes);
        if (!nh) return;
        if (a->avail_len > 0) {
            memcpy(nh, old_heap, (size_t)a->avail_len * sizeof(uint32_t));
        }
        a->avail_heap = nh;
        a->avail_cap = (uint32_t)(got_bytes / sizeof(uint32_t));
        if (old_heap) {
            meta_free(old_heap, (size_t)old_cap * sizeof(uint32_t));
        }
    }
    uint32_t i = a->avail_len++;
    while (i > 0) {
        uint32_t parent = (i - 1U) >> 1;
        uint32_t pp = a->avail_heap[parent];
        if (pp <= pidx) break;
        a->avail_heap[i] = pp;
        page_metas[pp].heap_pos = i;
        i = parent;
    }
    a->avail_heap[i] = pidx;
    page_metas[pidx].heap_pos = i;
}

static inline void arena_heap_remove(Arena *a, uint32_t pidx) {
    uint32_t i = page_metas[pidx].heap_pos;
    if (i >= a->avail_len) return;
    page_metas[pidx].heap_pos = 0xFFFFFFFFU;
    uint32_t last = a->avail_heap[--a->avail_len];
    if (i == a->avail_len) return;

    while (i > 0) {
        uint32_t parent = (i - 1U) >> 1;
        uint32_t pp = a->avail_heap[parent];
        if (pp <= last) break;
        a->avail_heap[i] = pp;
        page_metas[pp].heap_pos = i;
        i = parent;
    }
    for (;;) {
        uint32_t l = (i << 1) + 1U;
        if (l >= a->avail_len) break;
        uint32_t r = l + 1U;
        uint32_t c = (r < a->avail_len && a->avail_heap[r] < a->avail_heap[l]) ? r : l;
        uint32_t cp = a->avail_heap[c];
        if (last <= cp) break;
        a->avail_heap[i] = cp;
        page_metas[cp].heap_pos = i;
        i = c;
    }
    a->avail_heap[i] = last;
    page_metas[last].heap_pos = i;
}

// Only before publishing a new arena. All live slabs share this stride.
static void arena_set_stride(Arena *a, uint32_t slot_size) {
    a->slot_size      = slot_size;
    a->magic_mul      = ((1ULL << 40) + slot_size - 1ULL) / slot_size;
    a->min_slab_pages = (slot_size <= 1024U) ? 1U : (uint8_t)MED_SLAB_PAGES;
}

static void init_arena(uint16_t aid, uint8_t bclass, uint32_t slot_size,
                       uintptr_t pc, uint8_t is_nursery) {
    Arena *a = &arenas[aid];
    a->lock           = 0;
    arena_set_stride(a, slot_size);
    a->avail_heap     = NULL;
    a->avail_len      = 0;
    a->avail_cap      = 0;
    a->live_pages     = 0;
    a->peak_pages     = 0;
    a->slabs_minted   = 0;
    a->color_seq      = (uint16_t)(aid * 17U);
    a->cur_pidx       = 0xFFFFFFFFU;
    a->cur_slot       = 0;
    a->caller_pc      = pc;
    a->base_class     = bclass;
    a->is_nursery     = is_nursery;
    a->no_color       = 0;
    arena_cat[aid]        = CAT_NONE;
    arena_tier[aid]       = TIER_HOT;
    arena_sym_off[aid]    = 0xFFFFFFFFU;
    arena_sym_start[aid]  = 0;
    arena_site_count[aid] = is_nursery ? 0U : 1U;
    arena_pgsp[aid]       = NULL;
    arena_pgsp_active[aid] = 0;
}

// Worker-thread per-arena TLS magazine
static WtlsCache *wtls_alloc_cache(void) {
    futex_lock(&meta_lock);
    WtlsCache *c = wtls_free_list;
    if (c) {
        wtls_free_list = c->next_free;
        futex_unlock(&meta_lock);
        c->next_free = NULL;
        return c;
    }
    size_t csz = (sizeof(WtlsCache) + 63ULL) & ~63ULL;
    if (meta_pool && meta_bump + csz <= META_POOL_BYTES) {
        c = (WtlsCache *)(meta_pool + meta_bump);
        __atomic_store_n(&meta_bump, meta_bump + csz, __ATOMIC_RELEASE);
        futex_unlock(&meta_lock);
        memset(c, 0, sizeof(WtlsCache));
        return c;
    }
    futex_unlock(&meta_lock);

    c = (WtlsCache *)mmap(NULL, csz, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (c == MAP_FAILED) ? NULL : c;
}

static void wtls_return_cache(WtlsCache *c) {
    if (!c) return;
    futex_lock(&meta_lock);
    c->next_free = wtls_free_list;
    wtls_free_list = c;
    futex_unlock(&meta_lock);
}

static void wtls_flush_thread(void *arg) {
    WtlsCache *c = (WtlsCache *)arg;
    if (!c || c == WTLS_EXITED) return;
    tls_wtls_ptr = WTLS_EXITED;
    uintptr_t pbase = (uintptr_t)pool_base;
    for (int i = 0; i < WTLS_BUCKETS; i++) {
        uint16_t cnt = c->b[i].count;
        c->b[i].count = 0;
        for (uint16_t j = 0; j < cnt; j++) {
            void *p = c->b[i].ptrs[j];
            uintptr_t off = (uintptr_t)p - pbase;
            uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
            uint32_t head = page_metas[pidx].head_page;
            arena_free_direct(off, pidx, head, &page_metas[head]);
        }
    }
    wtls_return_cache(c);
}

static WtlsCache *wtls_get_or_init(void) {
    WtlsCache *c = tls_wtls_ptr;
    if (__builtin_expect((uintptr_t)c > 1ULL, 1)) return c;
    if (c == WTLS_EXITED) return NULL;
    if (!__atomic_load_n(&wtls_key_ready, __ATOMIC_ACQUIRE)) return NULL;
    c = wtls_alloc_cache();
    if (!c) return NULL;
    tls_wtls_ptr = WTLS_EXITED;
    if (pthread_setspecific(wtls_key, c) != 0) {
        tls_wtls_ptr = NULL;
        wtls_return_cache(c);
        return NULL;
    }
    tls_wtls_ptr = c;
    return c;
}

// OS mmap fallback table & large multi-page span allocator
static int os_table_ensure_cap(void) {
    if (os_table && (os_used + 1U) * 2U <= os_cap) return 1;
    uint32_t ncap;
    if (!os_table) {
        ncap = OS_INIT_CAP;
    } else if (os_count * 4U < os_cap) {
        ncap = os_cap;
    } else {
        ncap = os_cap << 1;
        if (ncap <= os_cap) return 0;
    }
    size_t nbytes = (size_t)ncap * sizeof(OsAllocEntry);
    OsAllocEntry *nt = (OsAllocEntry *)mmap(NULL, nbytes, PROT_READ | PROT_WRITE,
                                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (nt == MAP_FAILED) return 0;

    if (os_table) {
        for (uint32_t i = 0; i < os_cap; i++) {
            void *up = os_table[i].user_ptr;
            if (up && up != OS_TOMBSTONE) {
                uint32_t start = (uint32_t)(hash64((uint64_t)(uintptr_t)up) & (ncap - 1U));
                for (uint32_t j = 0; j < ncap; j++) {
                    uint32_t idx = (start + j) & (ncap - 1U);
                    if (!nt[idx].user_ptr) {
                        nt[idx] = os_table[i];
                        break;
                    }
                }
            }
        }
        munmap(os_table, (size_t)os_cap * sizeof(OsAllocEntry));
    }
    os_table = nt;
    os_cap   = ncap;
    os_used  = os_count;
    return 1;
}

static void *os_fallback_alloc(size_t size, size_t align, int zero) {
    if (align < 4096ULL) align = 4096ULL;
    if (__builtin_expect(size > (1ULL << 46) || align > (1ULL << 30), 0)) {
        errno = ENOMEM;
        return NULL;
    }
    size_t total = size + align;
    void *raw = mmap(NULL, total, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) {
        errno = ENOMEM;
        return NULL;
    }
    uintptr_t up = ((uintptr_t)raw + align - 1ULL) & ~(align - 1ULL);
    size_t usable = total - (up - (uintptr_t)raw);

    futex_lock(&os_lock);
    if (!os_table_ensure_cap()) {
        futex_unlock(&os_lock);
        munmap(raw, total);
        errno = ENOMEM;
        return NULL;
    }
    uint32_t mask = os_cap - 1U;
    uint32_t start = (uint32_t)(hash64((uint64_t)up) & mask);
    uint32_t first_tomb = UINT32_MAX;
    uint32_t dst = UINT32_MAX;
    for (uint32_t i = 0; i < os_cap; i++) {
        uint32_t idx = (start + i) & mask;
        void *cur = os_table[idx].user_ptr;
        if (!cur) {
            dst = (first_tomb != UINT32_MAX) ? first_tomb : idx;
            break;
        }
        if (cur == OS_TOMBSTONE && first_tomb == UINT32_MAX) {
            first_tomb = idx;
        }
    }
    if (dst == UINT32_MAX) dst = first_tomb;
    if (dst == UINT32_MAX) {
        futex_unlock(&os_lock);
        munmap(raw, total);
        errno = ENOMEM;
        return NULL;
    }
    if (os_table[dst].user_ptr == NULL) os_used++;
    os_table[dst].base     = raw;
    os_table[dst].user_ptr = (void *)up;
    os_table[dst].map_size = total;
    os_table[dst].usable   = usable;
    __atomic_store_n(&os_count, os_count + 1U, __ATOMIC_RELEASE);
    futex_unlock(&os_lock);
    (void)zero;
    return (void *)up;
}

static int os_fallback_free(void *p) {
    if (__builtin_expect(p == OS_TOMBSTONE, 0)) return 0;
    if (__builtin_expect(__atomic_load_n(&os_count, __ATOMIC_ACQUIRE) == 0, 1)) return 0;
    futex_lock(&os_lock);
    if (!os_table || os_count == 0) {
        futex_unlock(&os_lock);
        return 0;
    }
    uint32_t mask = os_cap - 1U;
    uint32_t start = (uint32_t)(hash64((uint64_t)(uintptr_t)p) & mask);
    for (uint32_t i = 0; i < os_cap; i++) {
        uint32_t idx = (start + i) & mask;
        void *cur = os_table[idx].user_ptr;
        if (!cur) break;
        if (cur == p) {
            void *base = os_table[idx].base;
            size_t msz = os_table[idx].map_size;
            os_table[idx].user_ptr = OS_TOMBSTONE;
            os_table[idx].base     = NULL;
            __atomic_store_n(&os_count, os_count - 1U, __ATOMIC_RELEASE);
            futex_unlock(&os_lock);
            munmap(base, msz);
            return 1;
        }
    }
    futex_unlock(&os_lock);
    return 0;
}

static size_t os_fallback_usable(void *p) {
    if (__builtin_expect(p == OS_TOMBSTONE, 0)) return 0;
    if (__builtin_expect(__atomic_load_n(&os_count, __ATOMIC_ACQUIRE) == 0, 1)) return 0;
    futex_lock(&os_lock);
    if (!os_table || os_count == 0) {
        futex_unlock(&os_lock);
        return 0;
    }
    uint32_t mask = os_cap - 1U;
    uint32_t start = (uint32_t)(hash64((uint64_t)(uintptr_t)p) & mask);
    for (uint32_t i = 0; i < os_cap; i++) {
        uint32_t idx = (start + i) & mask;
        void *cur = os_table[idx].user_ptr;
        if (!cur) break;
        if (cur == p) {
            size_t u = os_table[idx].usable;
            futex_unlock(&os_lock);
            return u;
        }
    }
    futex_unlock(&os_lock);
    return 0;
}

static void *large_span_alloc(size_t size, size_t align, int zero, uintptr_t caller) {
    if (__builtin_expect(size > (1ULL << 46), 0)) {
        errno = ENOMEM;
        return NULL;
    }
    if (align > PAGE_SIZE) {
        return os_fallback_alloc(size, align, zero);
    }
    size_t aligned_req = (size + 63ULL) & ~63ULL;
    if (aligned_req == 0) aligned_req = 64ULL;
    size_t npages_sz = (aligned_req + PAGE_SIZE - 1ULL) >> PAGE_SHIFT;
    if (npages_sz == 0) npages_sz = 1ULL;
    if (npages_sz > (size_t)pool_total_pages) {
        return os_fallback_alloc(size, align, zero);
    }
    uint32_t npages = (uint32_t)npages_sz;

    uint32_t min_page = 0;
    if (cold_start_page > 0 && cfg_tier > 0 && cfg_sym && sym_count > 0 && caller != 0) {
        const SymEntry *se = sym_lookup(caller);
        if (se && sym_tier_classify(sym_name_at(se->name_off)) == TIER_COLD) {
            min_page = cold_start_page;
        }
    }
    int is_fresh = 0;
    int32_t start = pool_alloc_pages_from(min_page, npages, &is_fresh);
    if (__builtin_expect(start < 0, 0)) {
        return os_fallback_alloc(size, align, zero);
    }

    size_t span_bytes = (size_t)npages << PAGE_SHIFT;
    size_t slack = span_bytes - aligned_req;
    uint16_t bias = 0;
    if (cfg_slack_col && align <= 64ULL && slack >= 64ULL) {
        uint32_t max_lines = (uint32_t)(slack >> 6);
        if (max_lines > 255U) max_lines = 255U;
        uint32_t seq = __atomic_fetch_add(&large_color_seq, 1U, __ATOMIC_RELAXED);
        bias = (uint16_t)(((seq * 37U) % (max_lines + 1U)) << 6);
    }

    PageMeta *pm = &page_metas[start];
    pm->head_page    = (uint32_t)start;
    pm->free_count   = npages;
    pm->base_bias    = bias;
    for (uint32_t k = 1; k < npages; k++) {
        page_metas[start + (int32_t)k].head_page = (uint32_t)start;
        __atomic_store_n(&page_metas[start + (int32_t)k].kind, KIND_LARGE_TAIL, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&pm->kind, KIND_LARGE_HEAD, __ATOMIC_RELEASE);
    page_live_bm_set_range((uint32_t)start, npages);

    void *p = pool_base + ((size_t)(uint32_t)start << PAGE_SHIFT) + bias;
    if (zero && !is_fresh) memset(p, 0, size);
    return p;
}
