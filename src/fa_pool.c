// ============================================================================
// Pool page bitmaps, slabs, TLS caches, and OS fallback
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

static void page_live_bm_set_range(uint32_t p, uint32_t npages) {
    uint32_t end = p + npages;
    while (p < end) {
        uint32_t w = p >> 6;
        uint32_t b = p & 63U;
        uint32_t take = 64U - b;
        if (take > end - p) take = end - p;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        __atomic_or_fetch(&page_live_bm[w], mask, __ATOMIC_RELEASE);
        p += take;
    }
}

static void page_live_bm_clear_range(uint32_t p, uint32_t npages) {
    uint32_t end = p + npages;
    while (p < end) {
        uint32_t w = p >> 6;
        uint32_t b = p & 63U;
        uint32_t take = 64U - b;
        if (take > end - p) take = end - p;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        __atomic_and_fetch(&page_live_bm[w], ~mask, __ATOMIC_RELEASE);
        p += take;
    }
}

// True when the kernel can reserve a 1 GiB page. A failed MAP_FIXED call leaves a hole
// in the pool, another thread can map into it and would lose that memory.
static int huge_1g_available(void) {
    void *p = mmap(NULL, 1ULL << 30, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | MAP_HUGE_1GB, -1, 0);
    if (p == MAP_FAILED) return 0;
    munmap(p, 1ULL << 30);
    return 1;
}

// A slice can be mapped without a page, every access raises SIGBUS or reads zeros then
static int huge_1g_present(uint8_t *slice) {
    unsigned char state = 1;
    return mincore(slice, 4096, &state) != 0 || (state & 1);
}

// Opens the 1 GiB slices [s0 .. s1] for use, backed by a HugeTLB page where possible.
// Runs outside pool_lock so other threads never stall on it while the kernel zeroes
// a 1 GiB page. A slice stays closed when the kernel refuses more memory.
static int materialize_1g_slices(uint32_t s0, uint32_t s1) {
    int need_work = 0;
    for (uint32_t s = s0; s <= s1; s++) {
        int st = __atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE);
        if (st == 3) return -1;
        if (st != 2) need_work = 1;
    }
    if (!need_work) return 0;

    const size_t slice_1g = 1ULL << 30;
    const size_t pool_bytes = (size_t)pool_total_pages << PAGE_SHIFT;
    int saved_errno = errno;
    int ok = 0;
    futex_lock(&huge_lock);
    for (uint32_t s = s0; s <= s1; s++) {
        int st = __atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE);
        if (st == 2) continue;
        if (st == 3) {
            ok = -1;
            break;
        }
        size_t off = (size_t)s << 30;
        uint8_t *cur = pool_base + off;
        if (!__atomic_load_n(&pool_huge_failed, __ATOMIC_RELAXED) && off < pool_huge_budget) {
            void *hp = (TEST_FAIL_HUGE || !huge_1g_available()) ? MAP_FAILED :
                       mmap(cur, slice_1g, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | MAP_HUGE_1GB | MAP_POPULATE | MAP_FIXED,
                            -1, 0);
            if (hp != MAP_FAILED && huge_1g_present(cur)) {
                __atomic_store_n(&pool_is_1gb, 1, __ATOMIC_RELAXED);
                __atomic_fetch_add(&pool_huge_bytes, slice_1g, __ATOMIC_RELAXED);
                slice_hugetlb[s] = 1;
                __atomic_store_n(&slice_state[s], 2, __ATOMIC_RELEASE);
                continue;
            }
            // Another process can take the page in between and a cgroup limit applies
            // only after the mapping succeeded, so restore the reservation
            __atomic_store_n(&pool_huge_failed, 1, __ATOMIC_RELAXED);
            void *rp = TEST_FAIL_RESTORE ? MAP_FAILED :
                       mmap(cur, slice_1g, PROT_NONE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
            if (rp == MAP_FAILED) {
                __atomic_store_n(&slice_state[s], 3, __ATOMIC_RELEASE);
                ok = -1;
                break;
            }
            madvise(cur, slice_1g, MADV_HUGEPAGE);
        }
        size_t bytes = pool_bytes - off;
        if (bytes > slice_1g) bytes = slice_1g;
        if (mprotect(cur, bytes, PROT_READ | PROT_WRITE) != 0) {
            ok = -1;
            break;
        }
        __atomic_store_n(&slice_state[s], 2, __ATOMIC_RELEASE);
    }
    futex_unlock(&huge_lock);
    errno = saved_errno;
    return ok;
}

// Allocate `npages` contiguous 64 KiB pages at the lowest available offset >= min_page
// (falls back to [0 .. min_page) if the tail region is full).
static int32_t pool_alloc_pages_from(uint32_t npages, uint32_t min_page, int *is_fresh) {
    if (npages == 0 || npages > pool_total_pages) return -1;
    if (min_page >= pool_total_pages || min_page > pool_total_pages - npages) min_page = 0;
    uint32_t alloc_p = 0;
    int fresh = 0;

    futex_lock(&pool_lock);

    for (int pass = 0; pass < (min_page > 0 ? 2 : 1); pass++) {
        uint32_t start = (pass == 0) ? min_page : 0;
        uint32_t end   = (pass == 0) ? pool_total_pages : (min_page + npages - 1U);
        if (end > pool_total_pages) end = pool_total_pages;
        if (end < npages) continue;

        if (npages == 1) {
            uint32_t p = start;
            while (p < end) {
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
                if (p >= end) break;
                uint32_t prev_hw = pool_high_water;
                page_bm_clear_free(p);
                if (p + 1 > pool_high_water) pool_high_water = p + 1;
                pool_live_pages += 1U;
                if (pool_live_pages > pool_peak_pages) pool_peak_pages = pool_live_pages;
                alloc_p = p;
                fresh = (p >= prev_hw);
                futex_unlock(&pool_lock);
                goto got_pages;
            }
            continue;
        }

        // Multi-page contiguous scan using L1 summary words and word-at-a-time run checks
        uint32_t p = start;
        while (p <= end - npages) {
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
            if (p > end - npages) break;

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
                uint32_t prev_hw = pool_high_water;
                page_bm_clear_range(p, npages);
                if (p + npages > pool_high_water) pool_high_water = p + npages;
                pool_live_pages += npages;
                if (pool_live_pages > pool_peak_pages) pool_peak_pages = pool_live_pages;
                alloc_p = p;
                fresh = (p >= prev_hw);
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
    page_live_bm_set_range(alloc_p, npages);
    if (is_fresh) *is_fresh = fresh;
    return (int32_t)alloc_p;
}

static inline int32_t pool_alloc_pages(uint32_t npages, int *is_fresh) {
    return pool_alloc_pages_from(npages, 0, is_fresh);
}

static void pool_free_pages(uint32_t start_page, uint32_t npages) {
    page_live_bm_clear_range(start_page, npages);
    futex_lock(&pool_lock);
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

// Returns the unused tail pages of a large span to the pool
static void pool_shrink_large(uint32_t head, size_t size) {
    futex_lock(&pool_lock);
    PageMeta *pm = &page_metas[head];
    if (__builtin_expect(pm->kind != KIND_LARGE_HEAD, 0)) {
        futex_unlock(&pool_lock);
        abort();
    }
    uint32_t keep = (uint32_t)((pm->base_bias + size + PAGE_SIZE - 1ULL) >> PAGE_SHIFT);
    if (keep < pm->free_count) {
        uint32_t drop = pm->free_count - keep;
        page_live_bm_clear_range(head + keep, drop);
        for (uint32_t k = 0; k < drop; k++) {
            __atomic_store_n(&page_metas[head + keep + k].kind, KIND_FREE, __ATOMIC_RELEASE);
        }
        pm->free_count = keep;
        page_bm_set_range(head + keep, drop);
        if (pool_live_pages >= drop) pool_live_pages -= drop;
    }
    futex_unlock(&pool_lock);
}

// True for a free 2 MiB range outside of the 1 GiB HugeTLB pages
static inline int pool_range_idle(uint32_t p) {
    uint32_t s = p >> 14;
    return (uint32_t)(page_bm_l2[p >> 6] >> (p & 63U)) == 0xFFFFFFFFU &&
           __atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE) == 2 && !slice_hugetlb[s];
}

// Returns free 2 MiB ranges to the kernel, at most 16 MiB per lock hold
static int pool_trim(void) {
    const uint32_t step = 32U, window = 256U;
    int saved_errno = errno;
    int released = 0;
    uint32_t p = 0;
    for (;;) {
        futex_lock(&pool_lock);
        uint32_t end = (pool_high_water + step - 1U) & ~(step - 1U);
        if (end > pool_total_pages) end = pool_total_pages & ~(step - 1U);
        while (p < end && !pool_range_idle(p)) p += step;
        if (p >= end) break;
        uint32_t stop = (p & ~(window - 1U)) + window;
        if (stop > end) stop = end;
        uint32_t q = p + step;
        while (q < stop && pool_range_idle(q)) q += step;
        if (madvise(pool_base + ((size_t)p << PAGE_SHIFT), (size_t)(q - p) << PAGE_SHIFT,
                    MADV_DONTNEED) == 0) {
            released = 1;
        }
        futex_unlock(&pool_lock);
        p = q;
    }
    futex_unlock(&pool_lock);
    errno = saved_errno;
    return released;
}

// ============================================================================
// Exact Per-Arena Binary Min-Heap of Partially-Free Slabs
// ============================================================================
static inline void arena_heap_push(Arena *a, uint32_t pidx) {
    if (a->avail_len >= a->avail_cap) {
        uint32_t old_cap = a->avail_cap;
        uint32_t *old_heap = a->avail_heap;
        uint32_t ncap = (old_cap == 0) ? 16U : (old_cap << 1);
        size_t got_bytes = 0;
        int saved_errno = errno;
        uint32_t *nh = (uint32_t *)meta_alloc((size_t)ncap * sizeof(uint32_t), &got_bytes);
        errno = saved_errno;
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

    // Sift up or down as needed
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

// ============================================================================
// Initialization & Size-Class Table Construction
// ============================================================================
static void init_arena(uint16_t aid, uint8_t bclass, uint32_t slot_size,
                       uintptr_t pc, uint8_t is_nursery) {
    Arena *a = &arenas[aid];
    a->lock           = 0;
    a->slot_size      = slot_size;
    a->magic_mul      = ((1ULL << 40) + slot_size - 1ULL) / slot_size;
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
    a->min_slab_pages = (slot_size <= 1024U) ? 1U : (uint8_t)MED_SLAB_PAGES;
    a->is_nursery     = is_nursery;
    a->no_color       = 0;
    a->slot_phase     = 0;
}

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
    int saved_errno = errno;
    c = wtls_alloc_cache();
    if (c) {
        tls_wtls_ptr = WTLS_EXITED;
        if (pthread_setspecific(wtls_key, c) == 0) {
            tls_wtls_ptr = c;
        } else {
            tls_wtls_ptr = NULL;
            wtls_return_cache(c);
            c = NULL;
        }
    }
    errno = saved_errno;
    return c;
}

static int os_table_ensure_cap(void) {
    if (os_table && (os_used + 1U) * 2U <= os_cap) return 1;
    uint32_t ncap;
    if (!os_table) {
        ncap = OS_INIT_CAP;
    } else if (os_count * 4U < os_cap) {
        ncap = os_cap; // purge tombstones without doubling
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
        unmap_or_drop(os_table, (size_t)os_cap * sizeof(OsAllocEntry));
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
    (void)zero; // fresh anonymous mmap is already zero-filled
    return (void *)up;
}

// Called under os_lock
static OsAllocEntry *os_table_find(const void *p) {
    if (!os_table || os_count == 0) return NULL;
    uint32_t mask = os_cap - 1U;
    uint32_t start = (uint32_t)(hash64((uint64_t)(uintptr_t)p) & mask);
    for (uint32_t i = 0; i < os_cap; i++) {
        OsAllocEntry *e = &os_table[(start + i) & mask];
        if (!e->user_ptr) return NULL;
        if (e->user_ptr == p) return e;
    }
    return NULL;
}

static int os_fallback_free(void *p) {
    if (__builtin_expect(p == OS_TOMBSTONE, 0)) return 0;
    if (__builtin_expect(__atomic_load_n(&os_count, __ATOMIC_ACQUIRE) == 0, 1)) return 0;
    futex_lock(&os_lock);
    OsAllocEntry *e = os_table_find(p);
    if (!e) {
        futex_unlock(&os_lock);
        return 0;
    }
    void *base = e->base;
    size_t msz = e->map_size;
    e->user_ptr = OS_TOMBSTONE;
    e->base     = NULL;
    __atomic_store_n(&os_count, os_count - 1U, __ATOMIC_RELEASE);
    futex_unlock(&os_lock);
    unmap_or_drop(base, msz);
    return 1;
}

static size_t os_fallback_usable(void *p) {
    if (__builtin_expect(p == OS_TOMBSTONE, 0)) return 0;
    if (__builtin_expect(__atomic_load_n(&os_count, __ATOMIC_ACQUIRE) == 0, 1)) return 0;
    futex_lock(&os_lock);
    OsAllocEntry *e = os_table_find(p);
    size_t u = e ? e->usable : 0;
    futex_unlock(&os_lock);
    return u;
}

// Unmaps the unused tail pages of a fallback mapping
static void os_fallback_shrink(void *p, size_t size) {
    int saved_errno = errno;
    futex_lock(&os_lock);
    OsAllocEntry *e = os_table_find(p);
    if (e) {
        uintptr_t keep = ((uintptr_t)p + size + 4095ULL) & ~4095ULL;
        uintptr_t end  = (uintptr_t)e->base + e->map_size;
        if (keep < end) {
            if (munmap((void *)keep, end - keep) == 0) {
                e->map_size -= end - keep;
                e->usable   -= end - keep;
            } else {
                madvise((void *)keep, end - keep, MADV_DONTNEED);
            }
        }
    }
    futex_unlock(&os_lock);
    errno = saved_errno;
}

static void *large_span_alloc(size_t size, size_t align, int zero) {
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

    int is_fresh = 0;
    int32_t start = pool_alloc_pages(npages, &is_fresh);
    if (__builtin_expect(start < 0, 0)) {
        return os_fallback_alloc(size, align, zero);
    }

    size_t span_bytes = (size_t)npages << PAGE_SHIFT;
    size_t slack = span_bytes - aligned_req;
    uint16_t bias = 0;
    // Color large arrays (e.g. 117.8 KiB FlowStatistics, 77.8 KiB std::vector<FluidBox>)
    // within free trailing page slack so element[0] spreads across all L1d/L2 sets!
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

    void *p = pool_base + ((size_t)(uint32_t)start << PAGE_SHIFT) + bias;
    if (zero && !is_fresh) memset(p, 0, size);
    return p;
}
