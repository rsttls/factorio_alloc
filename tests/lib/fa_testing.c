// Unity build of the allocator with test introspection, it sees every static
// in factorio_alloc.c
#define FA_TESTING
#include "../../factorio_alloc.c"

#include <stdarg.h>

#include "fa_test_api.h"

static int test_errors;

static void test_report(const char *fmt, ...) {
    test_errors++;
    if (test_errors > 20) return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if ((size_t)n >= sizeof(buf)) n = (int)sizeof(buf) - 1;
    (void)!write(2, buf, (size_t)n);
}

static int test_page_bm_free(uint32_t p) {
    return (int)((page_bm_l2[p >> 6] >> (p & 63U)) & 1ULL);
}

static int test_page_quarantined(uint32_t p) {
    return __atomic_load_n(&slice_state[p >> 14], __ATOMIC_ACQUIRE) == 3;
}

static uint32_t test_arena_pages[MAX_ARENAS];

static void test_check_tails(uint32_t head, uint32_t npages, uint8_t tail_kind) {
    for (uint32_t k = 1; k < npages; k++) {
        PageMeta *tm = &page_metas[head + k];
        if (tm->kind != tail_kind || tm->head_page != head) {
            test_report("[fa-check] page %u: bad tail of %u (kind %u head %u)\n",
                        head + k, head, tm->kind, tm->head_page);
        }
        if (test_page_bm_free(head + k)) {
            test_report("[fa-check] page %u: tail of %u marked free in page bitmap\n", head + k, head);
        }
    }
}

static void test_check_slab(uint32_t p, uint32_t spages) {
    PageMeta *pm = &page_metas[p];
    uint16_t aid = pm->arena_id;
    if (aid >= next_arena || aid >= MAX_ARENAS) {
        test_report("[fa-check] slab %u: arena id %u out of range\n", p, aid);
        return;
    }
    Arena *a = &arenas[aid];
    test_arena_pages[aid] += spages;
    size_t data_bytes = (size_t)pm->num_slots * a->slot_size + pm->base_bias;
    if (pm->num_slots == 0 || data_bytes > ((size_t)spages << PAGE_SHIFT)) {
        test_report("[fa-check] slab %u: %u slots of %u B with bias %u overflow %u pages\n",
                    p, pm->num_slots, a->slot_size, pm->base_bias, spages);
        return;
    }
    if (!pm->bm) {
        test_report("[fa-check] slab %u: missing bitmap\n", p);
        return;
    }
    uint32_t nw = (pm->num_slots + 63U) >> 6;
    if (pm->bm[-1] < nw) {
        test_report("[fa-check] slab %u: bitmap capacity %lu below %u words\n",
                    p, (unsigned long)pm->bm[-1], nw);
        return;
    }
    uint32_t free_bits = 0;
    for (uint32_t w = 0; w < nw; w++) {
        uint64_t word = pm->bm[w];
        uint32_t rem = pm->num_slots & 63U;
        if (w == nw - 1U && rem != 0U && (word & ~((1ULL << rem) - 1ULL)) != 0) {
            test_report("[fa-check] slab %u: free bits beyond num_slots\n", p);
        }
        if (w < pm->hint_word && word != 0) {
            test_report("[fa-check] slab %u: free bit in word %u below hint %u\n", p, w, pm->hint_word);
        }
        free_bits += (uint32_t)__builtin_popcountll(word);
    }
    if (free_bits != pm->free_count) {
        test_report("[fa-check] slab %u: bitmap has %u free slots, free_count says %u\n",
                    p, free_bits, pm->free_count);
    }
    if (pm->free_count > pm->num_slots) {
        test_report("[fa-check] slab %u: free_count %u above num_slots %u\n", p, pm->free_count, pm->num_slots);
    }
    int in_heap = pm->heap_pos < a->avail_len && a->avail_heap[pm->heap_pos] == p;
    if (pm->free_count > 0 && !in_heap) {
        test_report("[fa-check] slab %u: has free slots but is not in the arena heap\n", p);
    }
    if (pm->free_count == 0 && in_heap) {
        test_report("[fa-check] slab %u: full but still in the arena heap\n", p);
    }
}

static void test_check_arenas(void) {
    uint32_t count = next_arena;
    if (count > MAX_ARENAS) {
        test_report("[fa-check] next_arena %u above MAX_ARENAS %u\n", count, (uint32_t)MAX_ARENAS);
        count = MAX_ARENAS;
    }
    for (uint32_t aid = 0; aid < count; aid++) {
        Arena *a = &arenas[aid];
        if (a->live_pages != test_arena_pages[aid]) {
            test_report("[fa-check] arena %u: live_pages %u but slabs cover %u pages\n",
                        aid, a->live_pages, test_arena_pages[aid]);
        }
        if (a->cur_pidx != 0xFFFFFFFFU) {
            PageMeta *cm = a->cur_pidx < pool_total_pages ? &page_metas[a->cur_pidx] : NULL;
            if (!cm || cm->kind != KIND_SLAB_HEAD || cm->arena_id != aid || a->cur_slot >= cm->num_slots) {
                test_report("[fa-check] arena %u: next fit cursor %u slot %u is not a slab of this arena\n",
                            aid, a->cur_pidx, a->cur_slot);
            }
        }
        for (uint32_t i = 0; i < a->avail_len; i++) {
            uint32_t pidx = a->avail_heap[i];
            if (pidx >= pool_total_pages) {
                test_report("[fa-check] arena %u: heap entry %u out of range\n", aid, pidx);
                continue;
            }
            PageMeta *pm = &page_metas[pidx];
            if (pm->kind != KIND_SLAB_HEAD || pm->arena_id != aid || pm->heap_pos != i || pm->free_count == 0) {
                test_report("[fa-check] arena %u: bad heap entry %u at %u\n", aid, pidx, i);
            }
            if (i > 0 && a->avail_heap[(i - 1U) >> 1] > pidx) {
                test_report("[fa-check] arena %u: heap order broken at %u\n", aid, i);
            }
        }
    }
}

static void test_check_lists(void) {
    for (int bk = 0; bk < META_BUCKETS; bk++) {
        uint32_t n = 0;
        for (void *it = meta_freelists[bk]; it; it = *(void **)it) {
            if (++n > (1U << 24)) {
                test_report("[fa-check] meta free list %d looks cyclic\n", bk);
                break;
            }
        }
    }
    uint32_t n = 0;
    for (WtlsCache *c = wtls_free_list; c; c = c->next_free) {
        if (++n > (1U << 24)) {
            test_report("[fa-check] WtlsCache free list looks cyclic\n");
            break;
        }
        for (int i = 0; i < WTLS_BUCKETS; i++) {
            if (c->b[i].count != 0) test_report("[fa-check] a WtlsCache without a thread holds %u blocks\n", c->b[i].count);
        }
    }
    uint32_t live = 0, used = 0;
    for (uint32_t i = 0; os_table && i < os_cap; i++) {
        void *up = os_table[i].user_ptr;
        if (up) used++;
        if (!up || up == OS_TOMBSTONE) continue;
        live++;
        if (os_table_find(up) != &os_table[i]) test_report("[fa-check] os table entry %u is not found\n", i);
    }
    if (live != os_count || used != os_used) {
        test_report("[fa-check] os table holds %u entries and uses %u, os_count says %u, os_used %u\n",
                    live, used, os_count, os_used);
    }
}

// Returns the number of broken invariants, call only while no other thread
// allocates. allow_fork_leaks accepts ownerless pages left by a fork.
static int test_check_heap(int allow_fork_leaks) {
    ensure_init();
    atfork_prepare();
    test_errors = 0;
    memset(test_arena_pages, 0, sizeof(test_arena_pages));

    uint32_t live = 0;
    uint32_t leaked = 0;
    uint32_t used_end = 0;
    for (uint32_t p = 0; p < pool_total_pages;) {
        PageMeta *pm = &page_metas[p];
        uint8_t kind = pm->kind;
        if (test_page_quarantined(p)) {
            if (kind != KIND_FREE || test_page_bm_free(p)) {
                test_report("[fa-check] page %u: quarantined but kind %u bitmap free %d\n",
                            p, kind, test_page_bm_free(p));
            }
            p++;
            continue;
        }
        if (kind == KIND_FREE || (allow_fork_leaks && kind == KIND_LARGE_TAIL && pm->head_page < pool_total_pages &&
                                  page_metas[pm->head_page].kind == KIND_FREE)) {
            if (!test_page_bm_free(p)) {
                if (allow_fork_leaks) leaked++;
                else test_report("[fa-check] page %u: kind FREE but allocated in page bitmap\n", p);
            }
            p++;
            continue;
        }
        if (test_page_bm_free(p)) {
            test_report("[fa-check] page %u: kind %u but free in page bitmap\n", p, kind);
        }
        uint32_t npages;
        if (kind == KIND_SLAB_HEAD) {
            npages = pm->slab_pages;
        } else if (kind == KIND_LARGE_HEAD) {
            npages = pm->free_count;
        } else {
            test_report("[fa-check] page %u: orphan tail kind %u head %u\n", p, kind, pm->head_page);
            p++;
            continue;
        }
        if (npages == 0 || npages > pool_total_pages - p || pm->head_page != p) {
            test_report("[fa-check] page %u: bad head (kind %u pages %u head %u)\n",
                        p, kind, npages, pm->head_page);
            p++;
            continue;
        }
        if (kind == KIND_SLAB_HEAD) {
            test_check_tails(p, npages, KIND_SLAB_TAIL);
            test_check_slab(p, npages);
        } else {
            test_check_tails(p, npages, KIND_LARGE_TAIL);
            if (((size_t)pm->base_bias) >= ((size_t)npages << PAGE_SHIFT)) {
                test_report("[fa-check] span %u: bias %u beyond %u pages\n", p, pm->base_bias, npages);
            }
        }
        live += npages;
        used_end = p + npages;
        p += npages;
    }
    if (live + leaked != pool_live_pages) {
        test_report("[fa-check] %u pages in use and %u leaked, pool_live_pages says %u\n",
                    live, leaked, pool_live_pages);
    }
    if (used_end > pool_high_water) {
        test_report("[fa-check] page %u in use above high water %u\n", used_end, pool_high_water);
    }
    for (uint32_t w = 0; w < (pool_total_pages + 63U) >> 6; w++) {
        int l1 = (int)((page_bm_l1[w >> 6] >> (w & 63U)) & 1ULL);
        if ((page_bm_l2[w] != 0) != l1) {
            test_report("[fa-check] page bitmap summary wrong for word %u\n", w);
        }
    }
    if (pool_total_pages & 63U) {
        uint64_t past = page_bm_l2[pool_total_pages >> 6] & (~0ULL << (pool_total_pages & 63U));
        if (past) test_report("[fa-check] pages past the pool end are free in the page bitmap\n");
    }
    test_check_arenas();
    test_check_lists();

    int errs = test_errors;
    atfork_parent();
    return errs;
}

int fa_test_check_heap(void) {
    return test_check_heap(0);
}

int fa_test_check_heap_after_fork(void) {
    return test_check_heap(1);
}

int fa_test_arena_of(const void *p) {
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (!pool_base || off >= __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE)) return -1;
    uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
    uint8_t kind = page_metas[pidx].kind;
    if (kind != KIND_SLAB_HEAD && kind != KIND_SLAB_TAIL) return -1;
    return page_metas[page_metas[pidx].head_page].arena_id;
}

int fa_test_arena_dedicated(int aid) {
    if (aid < 0 || aid >= (int)next_arena) return 0;
    return !arenas[aid].is_nursery;
}

// Pages of the slab that holds the block p
int fa_test_slab_pages(const void *p) {
    uint32_t pidx = (uint32_t)(((uintptr_t)p - (uintptr_t)pool_base) >> PAGE_SHIFT);
    return fa_test_arena_of(p) < 0 ? 0 : page_metas[page_metas[pidx].head_page].slab_pages;
}

int fa_test_class_slots(uint32_t *out, int max) {
    ensure_init();
    int n = (int)num_classes;
    for (int i = 0; i < n && i < max; i++) out[i] = class_slots[i];
    return n;
}

void fa_test_info(FaTestInfo *out) {
    ensure_init();
    memset(out, 0, sizeof(*out));
    out->pool_base          = (uint64_t)(uintptr_t)pool_base;
    out->pool_size          = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    out->pool_total_pages   = pool_total_pages;
    out->pool_live_pages    = __atomic_load_n(&pool_live_pages, __ATOMIC_RELAXED);
    out->pool_high_water    = __atomic_load_n(&pool_high_water, __ATOMIC_RELAXED);
    out->pool_is_1gb        = (uint64_t)__atomic_load_n(&pool_is_1gb, __ATOMIC_RELAXED);
    out->pool_huge_bytes    = __atomic_load_n(&pool_huge_bytes, __ATOMIC_RELAXED);
    out->meta_bump          = __atomic_load_n(&meta_bump, __ATOMIC_RELAXED);
    out->next_arena         = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);
    ArenaStats ast = arena_stats_snapshot((uint16_t)out->next_arena);
    out->promotion_refusals = ast.refused;
    out->empty_slabs        = ast.empty_slabs;
    out->empty_pages        = ast.empty_pages;
    out->num_classes        = num_classes;
    out->os_count           = __atomic_load_n(&os_count, __ATOMIC_RELAXED);
    out->os_used            = os_used;
    out->os_cap             = os_cap;
    for (uint32_t s = 0; s < MAX_POOL_GB; s++) {
        if (__atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE) == 3) out->quarantined_slices++;
    }
    out->live_blocks = out->os_count;
    for (uint32_t p = 0; p < out->pool_high_water; p++) {
        const PageMeta *pm = &page_metas[p];
        if (pm->kind == KIND_LARGE_HEAD) out->live_blocks++;
        if (pm->kind == KIND_SLAB_HEAD) out->live_blocks += pm->num_slots - pm->free_count;
    }
}

size_t fa_test_prologue_len(const uint8_t *code, size_t max_len) {
    return fa_decode_prologue_len(code, max_len);
}

int fa_test_note_build_id(const uint8_t *notes, size_t len, uint8_t out[20]) {
    return fa_note_build_id(notes, len, out);
}

int fa_test_build_fingerprint(const uint8_t bid[20], int valid, uint8_t sample) {
    // Synthetic one-byte functions. Each build must reject all other samples.
    const uint8_t headless = 1, steam = 2, full = 3;
    return fa_code_matches_2128(fa_build_id_2128(bid, valid), &sample, 1,
                                 fa_code_fingerprint(&headless, 1), fa_code_fingerprint(&steam, 1),
                                 fa_code_fingerprint(&full, 1));
}

size_t fa_test_decode_insn_len(const uint8_t *code, size_t max_len) {
    X86Insn ins;
    if (!x86_decode_insn(code, max_len, &ins)) return 0;
    return (size_t)ins.len;
}

int fa_test_decode_cbm(const uint8_t *code, size_t len, uint32_t *out_fields7) {
    return fa_test_decode_cbm_fin(code, len, 0, out_fields7);
}

int fa_test_decode_cbm_fin(const uint8_t *code, size_t len, uintptr_t finish_addr, uint32_t *out_fields7) {
    FaCbmInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_cbm_code(code, len, (uintptr_t)code, finish_addr, &info)) return 0;
    out_fields7[0] = info.begin_off;
    out_fields7[1] = info.end_off;
    out_fields7[2] = info.tick_off;
    out_fields7[3] = info.mt_out_off;
    out_fields7[4] = info.mt_stride;
    out_fields7[5] = info.atomic_off;
    out_fields7[6] = info.vt_idx;
    return 1;
}

int fa_test_decode_goocb(const uint8_t *code, size_t len, int32_t delta, uint32_t *out_fields3) {
    FaCbmInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_goocb_code(code, len, delta, &info)) return 0;
    out_fields3[0] = info.goocb_red_off;
    out_fields3[1] = info.goocb_grn_off;
    out_fields3[2] = info.goocb_state_off;
    return 1;
}

int fa_test_install_detour(uintptr_t target, size_t func_len, void *hook) {
    return install_detour_replace(target, func_len, hook);
}

int32_t fa_test_cb_decode_thunk(const uint8_t *fn) {
    return cb_decode_thunk_delta(fn);
}

static void *cb_stress_worker(void *arg) {
    int tid = (int)(uintptr_t)arg;
    // Two thunks with distinct deltas placed on colliding cache slots
    static const uint8_t thunk_a[] = { 0x48, 0x81, 0xef, 0x00, 0x02, 0x00, 0x00, 0xe9, 0x00, 0x00, 0x00, 0x00 };
    static const uint8_t thunk_b[] = { 0xf3, 0x0f, 0x1e, 0xfa, 0x48, 0x83, 0xef, 0x20, 0xe9, 0x00, 0x00, 0x00, 0x00 };
    void *vts[256][4];
    memset(vts, 0, sizeof(vts));
    for (int i = 0; i < 256; i++) {
        vts[i][1] = (i & 1) ? (void *)thunk_a : (void *)thunk_b;
    }
    for (int iter = 0; iter < 64; iter++) {
        for (int i = 0; i < 256; i++) {
            int idx = (i + tid) & 255;
            int32_t d = cb_lookup_vt((uintptr_t)vts[idx], &fa_cbm).delta;
            int32_t expect = (idx & 1) ? -512 : -32;
            if (d != expect) return (void *)1;
        }
    }
    return NULL;
}

int fa_test_cb_vt_stress(void) {
    uint32_t saved_vt = fa_cbm.vt_idx;
    fa_cbm.vt_idx = 1;
    pthread_t th[4];
    int created = 0;
    for (int i = 0; i < 4; i++) {
        if (pthread_create(&th[i], NULL, cb_stress_worker, (void *)(uintptr_t)i) != 0) break;
        created++;
    }
    int bad = (created != 4);
    for (int i = 0; i < created; i++) {
        void *ret = NULL;
        pthread_join(th[i], &ret);
        if (ret != NULL) bad++;
    }
    fa_cbm.vt_idx = saved_vt;
    return bad ? -1 : 0;
}

size_t fa_test_remap_2m(uintptr_t start, uintptr_t end, int prot) {
    return remap_range_2m(start, end, prot);
}

void fa_test_set_surface_tag(uint8_t tag) {
    tls_surface_tag = tag;
}

uint8_t fa_test_get_surface_tag(void) {
    return tls_surface_tag;
}

uint32_t fa_test_page_of(const void *p) {
    if (!pool_base || !p) return 0;
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (off >= __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE)) return 0;
    return (uint32_t)(off >> PAGE_SHIFT);
}

uint32_t fa_test_zone1_start_page(void) {
    return zone1_start_page;
}

void fa_test_mark_arena_churn(int aid) {
    if (aid >= 0 && aid < MAX_ARENAS) {
        arena_is_churn[aid] = 1;
    }
}

void fa_test_setup_fake_eol(uint32_t list_count, uint32_t entry_stride, uint32_t count_off) {
    memset(&fa_eol, 0, sizeof(fa_eol));
    fa_eol.list_count   = list_count;
    fa_eol.entry_stride = entry_stride;
    fa_eol.count_off    = count_off;
    fa_eol.has_flag     = 1;
    fa_eol.valid        = 1;
}

void fa_test_setup_fake_inv(uintptr_t fake_vptr) {
    memset(&fa_inv, 0, sizeof(fa_inv));
    fa_inv.data_off      = 0x08U;
    fa_inv.size_off      = 0x10U;
    fa_inv.cap_off       = 0x12U;
    fa_inv.stack_stride  = 24U;
    fa_inv.cookie_bytes  = 8U;
    fa_inv.item_ptr_off  = 0x08U;
    fa_inv.owner_ptr_off = 0x10U;
    fa_inv.vtables[0]    = fake_vptr;
    fa_inv.nvtable       = 1U;
    fa_inv.valid         = 1;
}

void fa_test_repack_on_eol(void *arr) {
    repack_done_cnt = 0;
    fa_repack_on_eol(arr);
}

int fa_test_parse_eol_symbol(const char *mangled, uint32_t *out_cnt, int *out_flag,
                             uint64_t *out_hot_lo, uint64_t *out_hot_hi) {
    return fa_parse_eol_symbol(mangled, out_cnt, out_flag, out_hot_lo, out_hot_hi);
}

void fa_test_scout_begin_eol(void *arr, void *iter) {
    fa_scout_begin_eol(arr, iter);
}

void fa_test_scout_end_eol(void) {
    fa_scout_end_eol();
}

int fa_test_decode_eol(const uint8_t *code, size_t len, uint32_t *out_stride, uint32_t *out_cnt_off) {
    FaEolInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_eol_code(code, len, &info)) return 0;
    if (out_stride)  *out_stride  = info.entry_stride;
    if (out_cnt_off) *out_cnt_off = info.count_off;
    return 1;
}

int fa_test_decode_inv_resize(const uint8_t *code, size_t len, uint32_t *out_fields5) {
    FaInvInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_inv_resize(code, len, &info)) return 0;
    if (out_fields5) {
        out_fields5[0] = info.data_off;
        out_fields5[1] = info.size_off;
        out_fields5[2] = info.cap_off;
        out_fields5[3] = info.stack_stride;
        out_fields5[4] = info.cookie_bytes;
    }
    return 1;
}

int fa_test_decode_new_call(const uint8_t *code, size_t len, uintptr_t base,
                            uintptr_t znwm_addr, uintptr_t *out_ret_pc, uint32_t *out_size) {
    return fa_decode_new_call(code, len, base, znwm_addr, out_ret_pc, out_size);
}

FA_TEST_HOOK void fa_test_eol_trace_reset(void) {
    fa_eol_trace_test_reset();
}

FA_TEST_HOOK uint32_t fa_test_eol_trace_run(void *sent, void **iter_ptr, void (*upd_fn)(void *), int mode, int diag) {
    return fa_eol_trace_test_run(sent, iter_ptr, upd_fn, mode, diag);
}

FA_TEST_HOOK void fa_test_eol_trace_bump_gen(void) {
    fa_eol_trace_test_bump_gen();
}

FA_TEST_HOOK int fa_test_eol_trace_validate_off(uint64_t off, uint32_t span) {
    return fa_eol_trace_test_validate_off(off, span);
}

FA_TEST_HOOK void fa_test_eol_trace_get_stats(uint64_t out[20]) {
    fa_eol_trace_test_get_stats(out);
}

FA_TEST_HOOK int fa_test_setup_phase_arena(uintptr_t loader_ret_pc, uintptr_t create_ret_pc,
                              uint32_t req_size, int phase_flag) {
    ensure_init();
    int prev_target = cfg_target_proc;
    int prev_unwrap = cfg_unwrap;
    int prev_phase  = cfg_phase_opt;
    FaPhaseInfo prev_info = fa_phase;
    cfg_target_proc = 1;
    cfg_unwrap = 1;
    cfg_phase_opt = phase_flag;
    fa_phase.loader_ret_pc = loader_ret_pc;
    fa_phase.create_ret_pc = create_ret_pc;
    fa_phase.req_size = req_size;
    fa_phase.valid = 1;
    install_phase_opt();
    int aid = (phase_inserter_arena != 0xFFFFU) ? (int)phase_inserter_arena : -1;
    cfg_target_proc = prev_target;
    cfg_unwrap = prev_unwrap;
    cfg_phase_opt = prev_phase;
    if (aid < 0) fa_phase = prev_info;
    return aid;
}

int fa_test_arena_phase(int aid) {
    if (aid < 0 || aid >= (int)MAX_ARENAS) return -1;
    return (int)arenas[aid].slot_phase;
}

FA_TEST_HOOK uintptr_t fa_test_arena_caller_pc(int aid) {
    if (aid < 0 || aid >= (int)MAX_ARENAS) return 0;
    return arenas[aid].caller_pc;
}

FA_TEST_HOOK uint32_t fa_test_decode_tl_new_sites(const uint8_t *code, size_t len, uintptr_t base,
                                                  uintptr_t znwm_addr, uintptr_t tl_ctor_addr,
                                                  uintptr_t *out_sites, uint32_t max_sites) {
    return fa_decode_tl_new_sites(code, len, base, znwm_addr, tl_ctor_addr, out_sites, max_sites);
}

FA_TEST_HOOK void fa_test_reset_tl_phase(void) {
    __atomic_store_n(&tl_phase_arena, 0xFFFFU, __ATOMIC_RELEASE);
    tl_phase_active = 0;
    tl_phase_bytes = 0;
    memset(&fa_tl_phase, 0, sizeof(fa_tl_phase));
    memset(tl_phase_pc_ht, 0, sizeof(tl_phase_pc_ht));
    __atomic_store_n(&tl_phase_stat_allocs, 0ULL, __ATOMIC_RELAXED);
    for (int i = 0; i < 5; i++) {
        __atomic_store_n(&tl_phase_stat_mod64[i], 0ULL, __ATOMIC_RELAXED);
    }
}

FA_TEST_HOOK int fa_test_setup_tl_phase(const uintptr_t *sites, uint32_t count, int flag) {
    ensure_init();
    fa_test_reset_tl_phase();
    if (!sites || count == 0U || count > FA_TL_MAX_SITES) return -1;
    if (fa_tl_phase_decode_flag(flag) < 0) return -1;

    int prev_target = cfg_target_proc;
    int prev_unwrap = cfg_unwrap;
    int prev_tl     = cfg_tl_phase;

    cfg_target_proc = 1;
    cfg_unwrap = 1;
    cfg_tl_phase = flag;
    for (uint32_t i = 0; i < count; i++) {
        fa_tl_phase.sites[i] = sites[i];
    }
    fa_tl_phase.site_count = count;
    fa_tl_phase.func_found = 1U;
    fa_tl_phase.valid = 1;

    install_tl_phase();
    int aid = (tl_phase_arena != 0xFFFFU) ? (int)tl_phase_arena : -1;

    cfg_target_proc = prev_target;
    cfg_unwrap = prev_unwrap;
    cfg_tl_phase = prev_tl;
    if (aid < 0) fa_test_reset_tl_phase();
    return aid;
}

uint16_t fa_test_slab_bias(const void *p) {
    if (!p) return 0;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (off >= psz) return 0;
    uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
    uint32_t head = page_metas[pidx].head_page;
    return page_metas[head].base_bias;
}


#include "fa_test_layout.c"
#include "fa_test_factorio.c"
#include "fa_test_cb.c"

int fa_test_decode_eol_dyn(const uint8_t *belt_fn, size_t belt_len,
                           const uint8_t *cont_fn, size_t cont_len,
                           const uint8_t *craft_fn, size_t craft_len,
                           uintptr_t craft_addr, uint32_t out_offs[7]) {
    FaDynInfo info;
    memset(&info, 0, sizeof(info));
    int ok = fa_decode_eol_dyn(belt_fn, belt_len, cont_fn, cont_len, craft_fn, craft_len, craft_addr, &info);
    if (out_offs) {
        out_offs[0] = info.belt_left_off;
        out_offs[1] = info.belt_right_off;
        out_offs[2] = info.cont_inv_off;
        out_offs[3] = info.craft_src_inv_off;
        out_offs[4] = info.craft_res_inv_off;
        out_offs[5] = info.craft_mod_inv_off;
        out_offs[6] = info.craft_trash_inv_off;
    }
    return ok ? 1 : -(int)info.fail_step;
}

int fa_test_eol_dyn_table(void) {
    static EolDynEntry tab[64 * 2];
    memset(tab, 0, sizeof(tab));
    uint64_t coll = 0;
    uint32_t p1[3] = { 10U, 20U, 30U };
    uint32_t p2[3] = { 40U, 50U, 60U };
    eol_dyn_insert_entry(tab, 6U, 63U, 0x101U, p1, &coll);
    eol_dyn_insert_entry(tab, 6U, 63U, 0x102U, p2, &coll);
    const EolDynEntry *h1 = eol_dyn_lookup(tab, 6U, 63U, 0x101U);
    const EolDynEntry *h2 = eol_dyn_lookup(tab, 6U, 63U, 0x102U);
    const EolDynEntry *hm = eol_dyn_lookup(tab, 6U, 63U, 0x999U);
    if (!h1 || h1->pf[0] != 10U || h1->pf[2] != 30U) return 0;
    if (!h2 || h2->pf[1] != 50U) return 0;
    if (hm != NULL) return 0;
    return 1;
}

int fa_test_decode_ins_state(const uint8_t *code, size_t len,
                             uint32_t out7[7], uint8_t *out_fail_step) {
    FaInsStateInfo info;
    int ok = fa_decode_ins_state(code, len, &info);
    if (out_fail_step) *out_fail_step = info.fail_step;
    if (out7) {
        out7[0] = info.flags_off;
        out7[1] = info.held_cnt_off;
        out7[2] = info.live_sz_off;
        out7[3] = info.pickup_off;
        out7[4] = info.drop_off;
        out7[5] = info.es_off;
        out7[6] = info.cb_off;
    }
    return ok;
}

uint32_t fa_test_eol_pred_walk(void *sent, void **iter_ptr, void (*upd_fn)(void *)) {
    uintptr_t saved_upd = fa_eol_syms.thruster_upd;
    fa_eol_syms.thruster_upd = (uintptr_t)upd_fn;
    uint32_t n = fa_eol_thruster_pred_st(sent, iter_ptr);
    fa_eol_syms.thruster_upd = saved_upd;
    return n;
}

uint32_t fa_test_eol_pred_lab(void *sent, void **iter_ptr, uint8_t (*perf)(void *), uint64_t *lists) {
    uintptr_t saved_perf = fa_eol_syms.lab_perf;
    int saved_sort = cfg_eol_sort;
    fa_eol_syms.lab_perf = (uintptr_t)perf;
    cfg_eol_sort = 7;
    cfg_eol_sort_period = 1;
    uint64_t before = sort_stat_sorts + sort_stat_already + sort_stat_skips;
    uint32_t n = fa_eol_lab_pred(sent, iter_ptr);
    *lists = sort_stat_sorts + sort_stat_already + sort_stat_skips - before;
    cfg_eol_sort_period = 64;
    cfg_eol_sort = saved_sort;
    fa_eol_syms.lab_perf = saved_perf;
    return n;
}

void fa_test_eol_pred_counts(uint64_t *visits, uint64_t *synced) {
    *visits = eol_pred_visits[EOL_IDX_THRUSTER];
    *synced = eol_pred_hits[EOL_IDX_THRUSTER];
}

int fa_test_ac_spawn_run(const uint8_t *platform, uint8_t *chunk, const uint8_t *const *qualities,
                         const void *(*next)(const void *), void (*offer)(const uint8_t *, uint8_t *, uint64_t)) {
    static const double factor = 1.4142135623730951, limit = 18446744073709551616.0;
    static const uint8_t *const *list;
    list          = qualities;
    spn_qualities = &list;
    spn_range_k   = &factor;
    spn_limit     = &limit;
    spn_increment = (const SpnNode *(*)(const SpnNode *))next;
    spn_offer     = offer;
    return spn_run(platform, chunk);
}

void fa_test_ac_spawn_changed(void) { spn_epoch++; }

// 1 when the totals of the requester were used, -1 when shadow mode found a difference
int fa_test_hub_counts(int mode, const uint8_t *entity, void *map, uint32_t external, uintptr_t get_inventory,
                       const void *item_list,
                       void (*native)(const uint8_t *, void *, uint32_t), void (*slots)(const uint8_t *, uint16_t, void *),
                       uint32_t *(*subscript)(void *, const void *)) {
    cfg_hub_counts    = mode;
    hbc_get_inventory = get_inventory;
    hbc_native        = (FaHbcSum)native;
    hbc_sum_slots     = (void (*)(const uint8_t *, uint16_t, FaHbcMap *))slots;
    hbc_subscript     = (uint32_t *(*)(FaHbcMap *, const FaHbcPair *))subscript;
    unsigned long hubs = hbc_stats.hubs, mism = hbc_stats.mism;
    uintptr_t saved_items = fa_item_list_obj_addr;
    fa_item_list_obj_addr = (uintptr_t)item_list;
    hub_counts_sum(entity, map, external);
    fa_item_list_obj_addr = saved_items;
    return hbc_stats.mism != mism ? -1 : (int)(hbc_stats.hubs - hubs);
}

int64_t fa_test_ins_stacks_skip(const uint8_t *stack, int64_t left, const uint8_t **last, const uint8_t *inserter) {
    FaIskPos p = isk_skip(stack, left, *last, inserter);
    *last = p.last;
    return p.left;
}

void fa_test_flow_fanout(int is_key3, int mode, uint8_t *fs, uint64_t tick,
                         void (*prec_fn)(uint8_t *, uint64_t, const uint8_t *, const uint8_t *, const void *),
                         void *emplace_fn, unsigned long *fast, unsigned long *fb,
                         unsigned long *checks, unsigned long *mism) {
    int sid = is_key3 ? FF_SITE_ITEMS : FF_SITE_FLUIDS;
    ff_sites[sid] = (FaFlowSite){ prec_fn, emplace_fn, (uint8_t)(is_key3 ? 1 : 0) };
    memset(&ff_stats[sid], 0, sizeof(ff_stats[sid]));
    if (mode == 2) ff_run_shadow(sid, fs, tick);
    else           ff_run_live(sid, fs, tick, 1);
    if (fast)   *fast   = ff_stats[sid].fast;
    if (fb)     *fb     = ff_stats[sid].fb;
    if (checks) *checks = ff_stats[sid].checks;
    if (mism)   *mism   = ff_stats[sid].mism;
}

int fa_test_poll_quad(int mode, uint8_t *node, const uint8_t *settings,
                      void (*native_fn)(uint8_t *, const uint8_t *),
                      unsigned long *checks, unsigned long *mism) {
    if (mode == 2) {
        __atomic_store_n(&pq_stats.checks, 0UL, __ATOMIC_RELAXED);
        __atomic_store_n(&pq_stats.mism, 0UL, __ATOMIC_RELAXED);
        int rc = fa_poll_quad_shadow_enter(node, settings);
        if (native_fn) native_fn(node, settings);
        fa_poll_quad_shadow_verify();
        if (checks) *checks = __atomic_load_n(&pq_stats.checks, __ATOMIC_RELAXED);
        if (mism)   *mism   = __atomic_load_n(&pq_stats.mism, __ATOMIC_RELAXED);
        return rc;
    }
    return fa_poll_quad_live(node, settings);
}

void fa_test_lab_slots_reset(void) {
    memset(&tls_ls_cache, 0, sizeof(tls_ls_cache));
    memset(&tls_ls_shadow, 0, sizeof(tls_ls_shadow));
    memset(&ls_stats, 0, sizeof(ls_stats));
}

int fa_test_lab_slots_p1(int mode, uint8_t *lab,
                         const uint8_t *ing_beg, const uint8_t *ing_end,
                         double d_base,
                         double (*native_p1)(uint8_t *, const uint8_t *, const uint8_t *, double, int *),
                         unsigned long *checks, unsigned long *mism) {
    if (mode == 2) {
        __atomic_store_n(&ls_stats.p1_checks, 0UL, __ATOMIC_RELAXED);
        __atomic_store_n(&ls_stats.p1_mism, 0UL, __ATOMIC_RELAXED);
        int rc = fa_lab_slots_p1_shadow_enter(lab, ing_beg, ing_end, d_base);
        int returned_early = 0;
        double native_d = native_p1 ? native_p1(lab, ing_beg, ing_end, d_base, &returned_early) : d_base;
        if (returned_early) fa_lab_slots_shadow_epilogue();
        else                fa_lab_slots_p1_shadow_verify(d_base, native_d);
        if (checks) *checks = __atomic_load_n(&ls_stats.p1_checks, __ATOMIC_RELAXED);
        if (mism)   *mism   = __atomic_load_n(&ls_stats.p1_mism, __ATOMIC_RELAXED);
        return rc;
    }
    return fa_lab_slots_p1_count(lab, ing_beg, ing_end, d_base);
}

int fa_test_lab_slots_p2(int mode, uint8_t *lab,
                         const uint8_t *ing_beg, const uint8_t *ing_end,
                         double consume_amount,
                         void (*native_p2)(uint8_t *, const uint8_t *, const uint8_t *, double),
                         unsigned long *checks, unsigned long *mism) {
    if (mode == 2) {
        __atomic_store_n(&ls_stats.p2_checks, 0UL, __ATOMIC_RELAXED);
        __atomic_store_n(&ls_stats.p2_mism, 0UL, __ATOMIC_RELAXED);
        int rc = fa_lab_slots_p2_shadow_enter(lab, ing_beg, ing_end, consume_amount);
        if (native_p2) native_p2(lab, ing_beg, ing_end, consume_amount);
        fa_lab_slots_p2_shadow_verify(lab);
        if (checks) *checks = __atomic_load_n(&ls_stats.p2_checks, __ATOMIC_RELAXED);
        if (mism)   *mism   = __atomic_load_n(&ls_stats.p2_mism, __ATOMIC_RELAXED);
        return rc;
    }
    return fa_lab_slots_p2_count(lab, ing_beg, ing_end, consume_amount);
}

void fa_test_lab_slots_stats(unsigned long out[15]) {
    out[0]  = __atomic_load_n(&ls_stats.p1_fast, __ATOMIC_RELAXED);
    out[1]  = __atomic_load_n(&ls_stats.p1_fb_dur, __ATOMIC_RELAXED);
    out[2]  = __atomic_load_n(&ls_stats.p1_fb_miss, __ATOMIC_RELAXED);
    out[3]  = __atomic_load_n(&ls_stats.p1_fb_cap, __ATOMIC_RELAXED);
    out[4]  = __atomic_load_n(&ls_stats.p1_checks, __ATOMIC_RELAXED);
    out[5]  = __atomic_load_n(&ls_stats.p1_mism, __ATOMIC_RELAXED);
    out[6]  = __atomic_load_n(&ls_stats.p2_fast, __ATOMIC_RELAXED);
    out[7]  = __atomic_load_n(&ls_stats.p2_fb_refill, __ATOMIC_RELAXED);
    out[8]  = __atomic_load_n(&ls_stats.p2_fb_miss, __ATOMIC_RELAXED);
    out[9]  = __atomic_load_n(&ls_stats.p2_fb_cap, __ATOMIC_RELAXED);
    out[10] = __atomic_load_n(&ls_stats.p2_checks, __ATOMIC_RELAXED);
    out[11] = __atomic_load_n(&ls_stats.p2_mism, __ATOMIC_RELAXED);
    out[12] = __atomic_load_n(&ls_stats.cache_hit0, __ATOMIC_RELAXED);
    out[13] = __atomic_load_n(&ls_stats.cache_hitn, __ATOMIC_RELAXED);
    out[14] = __atomic_load_n(&ls_stats.cache_build, __ATOMIC_RELAXED);
}

void fa_test_tt_view_reset(void) {
    __atomic_store_n(&tt_batch_active, 0, __ATOMIC_RELEASE);
    tt_ensure_table();
    tt_view_reset_batch();
    memset(&tt_stats, 0, sizeof(tt_stats));
}

void fa_test_tt_view_prepare(void) {
    fa_tt_view_on_prepare();
}

void fa_test_tt_view_finish(void) {
    fa_tt_view_on_finish();
}

int fa_test_tt_view_lookup(int mode, void *sentinel, void *head,
                           uintptr_t *out_ents, size_t max_ents) {
    FaTtView *v = NULL;
    if (mode == 1)      v = fa_tt_view_get_live(sentinel, head);
    else if (mode == 2) v = fa_tt_view_get_shadow(sentinel, head);
    else                v = fa_tt_view_get_count(sentinel, head);
    if (!v) return -1;

    uintptr_t end_tagged = v->end_tagged;
    if ((end_tagged & 1ULL) == 0) return -2;
    uintptr_t r14 = end_tagged;
    uintptr_t rbx = (uintptr_t)v->items | 1ULL;
    size_t n = 0;
    while (rbx != r14) {
        uintptr_t ent = *(const uintptr_t *)(rbx - 1U);
        if (out_ents && n < max_ents) out_ents[n] = ent;
        n++;
        rbx += 8U;
    }
    return (int)n;
}

void fa_test_tt_view_stats(unsigned long out[16]) {
    out[0]  = __atomic_load_n(&tt_stats.batches, __ATOMIC_RELAXED);
    out[1]  = __atomic_load_n(&tt_stats.outside, __ATOMIC_RELAXED);
    out[2]  = __atomic_load_n(&tt_stats.singleton, __ATOMIC_RELAXED);
    out[3]  = __atomic_load_n(&tt_stats.builds, __ATOMIC_RELAXED);
    out[4]  = __atomic_load_n(&tt_stats.build_ents, __ATOMIC_RELAXED);
    out[5]  = __atomic_load_n(&tt_stats.hits, __ATOMIC_RELAXED);
    out[6]  = __atomic_load_n(&tt_stats.hit_ents, __ATOMIC_RELAXED);
    out[7]  = __atomic_load_n(&tt_stats.in_prog, __ATOMIC_RELAXED);
    out[8]  = __atomic_load_n(&tt_stats.skip_cap, __ATOMIC_RELAXED);
    out[9]  = __atomic_load_n(&tt_stats.probe_extra, __ATOMIC_RELAXED);
    out[10] = __atomic_load_n(&tt_stats.probe_full, __ATOMIC_RELAXED);
    out[11] = __atomic_load_n(&tt_stats.len2_3, __ATOMIC_RELAXED);
    out[12] = __atomic_load_n(&tt_stats.len4_15, __ATOMIC_RELAXED);
    out[13] = __atomic_load_n(&tt_stats.len16p, __ATOMIC_RELAXED);
    out[14] = __atomic_load_n(&tt_stats.checked, __ATOMIC_RELAXED);
    out[15] = __atomic_load_n(&tt_stats.mism, __ATOMIC_RELAXED);
}

void fa_test_tl_front_reset(void) {
    memset(&tl_front_stats, 0, sizeof(tl_front_stats));
}

uintptr_t fa_test_tl_front_eval(const uint8_t *src, const uint8_t *down,
                                uint64_t tick, uint32_t depth,
                                int do_prefetch, int record_stats) {
    return fa_tl_front_eval(src, down, tick, depth, do_prefetch, record_stats);
}

void fa_test_tl_front_stats(unsigned long out[11]) {
    out[0]  = __atomic_load_n(&tl_front_stats.calls, __ATOMIC_RELAXED);
    out[1]  = __atomic_load_n(&tl_front_stats.empty, __ATOMIC_RELAXED);
    out[2]  = __atomic_load_n(&tl_front_stats.gap_ge, __ATOMIC_RELAXED);
    out[3]  = __atomic_load_n(&tl_front_stats.bad_state, __ATOMIC_RELAXED);
    out[4]  = __atomic_load_n(&tl_front_stats.prefetched, __ATOMIC_RELAXED);
    out[5]  = __atomic_load_n(&tl_front_stats.down_already, __ATOMIC_RELAXED);
    out[6]  = __atomic_load_n(&tl_front_stats.depth_cap, __ATOMIC_RELAXED);
    out[7]  = __atomic_load_n(&tl_front_stats.down_speed0, __ATOMIC_RELAXED);
    out[8]  = __atomic_load_n(&tl_front_stats.down_blocked_pre, __ATOMIC_RELAXED);
    out[9]  = __atomic_load_n(&tl_front_stats.side_conn, __ATOMIC_RELAXED);
    out[10] = __atomic_load_n(&tl_front_stats.same_line, __ATOMIC_RELAXED);
}

int fa_test_sp_chunks_run(uint8_t *cur, uint8_t *end, uint64_t idx, const uint8_t *frame,
                          uint8_t *platform, uint16_t empty_tile, FaSpcTestOut *out) {
    static uint16_t empty;
    FaSpcOut o;
    memset(&o, 0, sizeof(o));
    empty = empty_tile;
    spc_empty_tile = &empty;
    int r = spc_run(cur, end, idx, frame, platform, &o);
    _mm_storeu_pd(out->pos, o.pos);
    _mm_storel_epi64((__m128i *)(void *)&out->regs[0], o.now);
    _mm_storel_epi64((__m128i *)(void *)&out->regs[2], o.tile);
    _mm_storel_epi64((__m128i *)(void *)&out->regs[4], o.was);
    out->cur = o.cur;
    out->idx = o.idx;
    return r;
}

size_t fa_test_eol_bridge_code(int kind, uintptr_t entry, uintptr_t exit, uintptr_t loop, uint8_t code[32]) {
    FaEolBridge b = { entry, exit, 0, 1, (uint8_t)kind };
    return eol_bridge_code(&b, loop, code);
}

uint32_t fa_test_eol_win_walk(int mode, void *sent, void **iter_ptr, void (*upd_fn)(void *)) {
    FaEolSyms saved_syms = fa_eol_syms;
    FaInsStateInfo saved_st = fa_ins_st;
    FaDynInfo saved_dyn = fa_dyn;

    fa_eol_syms.inserter_upd = fa_eol_syms.crafting_upd = fa_eol_syms.asteroid_upd = (uintptr_t)upd_fn;
    fa_eol_syms.acoll_upd    = fa_eol_syms.radar_upd    = (uintptr_t)upd_fn;
    memset(&fa_ins_st, 0, sizeof(fa_ins_st));
    fa_ins_st.flags_off    = 0x1c4U;
    fa_ins_st.held_cnt_off = 0x150U;
    fa_ins_st.live_sz_off  = 0x21aU;
    fa_ins_st.pickup_off   = 0x198U;
    fa_ins_st.drop_off     = 0x1d0U;
    fa_ins_st.es_off       = 0x258U;
    fa_ins_st.cb_off       = 0x260U;
    fa_ins_st.valid        = 1U;
    memset(&fa_dyn, 0, sizeof(fa_dyn));

    uint32_t n = 0;
    if (mode == 1)      n = fa_eol_inserter_win_k4(sent, iter_ptr);
    else if (mode == 2) n = fa_eol_inserter_win_k6(sent, iter_ptr);
    else if (mode == 3) n = fa_eol_inserter_win_state(sent, iter_ptr);
    else if (mode == 4) n = fa_eol_inserter_win_2hop(sent, iter_ptr);
    else if (mode == 7) n = fa_eol_inserter_win_diag(sent, iter_ptr);
    else if (mode == 11) n = fa_eol_assembler_win_k4(sent, iter_ptr); // calls the vtable
    else if (mode == 12) n = fa_eol_furnace_win_k4(sent, iter_ptr);
    else if (mode == 13) n = fa_eol_asteroid_win_k4(sent, iter_ptr);
    else if (mode == 14) n = fa_eol_acoll_win_k4(sent, iter_ptr);
    else if (mode == 15) n = fa_eol_radar_win_k4(sent, iter_ptr);

    fa_eol_syms = saved_syms;
    fa_ins_st = saved_st;
    fa_dyn = saved_dyn;
    return n;
}

FA_TEST_HOOK int fa_test_decode_entity_pos(const uint8_t *code, size_t len,
                                           uint32_t *out_px, uint32_t *out_py, uint32_t *out_chk) {
    FaEolPosInfo info;
    int ok = fa_decode_entity_pos(code, len, &info);
    if (out_px)  *out_px  = info.pos_x_off;
    if (out_py)  *out_py  = info.pos_y_off;
    if (out_chk) *out_chk = info.hook_chunk_off;
    return ok;
}

FA_TEST_HOOK int fa_test_decode_unit_num_off(const uint8_t *code, size_t len, uint32_t *out_off) {
    return fa_decode_unit_num_off(code, len, out_off);
}

FA_TEST_HOOK int fa_test_eol_sort_list(void *sent, int eol_idx, uint32_t node_off, int mode,
                                       uint32_t px_off, uint32_t py_off, uint32_t unit_num_off,
                                       uint32_t pickup_off, uint32_t drop_off,
                                       uint64_t *out_aborts, uint64_t *out_skips, uint64_t *out_already) {
    FaEolPosInfo saved_pos = fa_eol_pos;
    FaInsStateInfo saved_ins = fa_ins_st;
    fa_eol_pos.valid        = (px_off || py_off) ? 1U : 0U;
    fa_eol_pos.pos_x_off    = px_off;
    fa_eol_pos.pos_y_off    = py_off;
    fa_eol_pos.unit_num_off = unit_num_off;
    fa_ins_st.valid      = (pickup_off || drop_off) ? 1U : 0U;
    fa_ins_st.pickup_off = pickup_off;
    fa_ins_st.drop_off   = drop_off;
    sort_stat_aborts = 0;
    sort_stat_skips  = 0;
    sort_stat_already = 0;
    int rc = eol_sort_list_impl(sent, eol_idx, node_off, mode);
    if (out_aborts)  *out_aborts  = sort_stat_aborts;
    if (out_skips)   *out_skips   = sort_stat_skips;
    if (out_already) *out_already = sort_stat_already;
    fa_eol_pos = saved_pos;
    fa_ins_st  = saved_ins;
    return rc;
}

// One update of a list as the game makes it. Returns whether it was sorted
FA_TEST_HOOK int fa_test_eol_sort_update(void *sent, int eol_idx) {
    int mode = cfg_eol_sort;
    uint32_t unit_num_off = fa_eol_pos.unit_num_off;
    uint64_t before = sort_stat_sorts + sort_stat_already + sort_stat_skips;
    fa_eol_pos.unit_num_off = 0xa0U;
    cfg_eol_sort = 8;
    eol_sort_maybe(sent, eol_idx, 0xb8U);
    cfg_eol_sort = mode;
    fa_eol_pos.unit_num_off = unit_num_off;
    return sort_stat_sorts + sort_stat_already + sort_stat_skips != before;
}

FA_TEST_HOOK uint32_t fa_test_eol_rank_count(void) { return eol_rank_n; }

// Starts an empty table, as for a new map
FA_TEST_HOOK int fa_test_eol_rank_reset(void) {
    if (!eol_rank_table && !eol_rank_init()) return 0;
    eol_rank_clear();
    return 1;
}

FA_TEST_HOOK void fa_test_eol_rank_add(uint64_t unit) { eol_rank_add(unit); }

FA_TEST_HOOK void fa_test_eol_load_note(const uint8_t *entity) { eol_load_note(NULL, entity); }

FA_TEST_HOOK int fa_test_ins_motion_pickup_oracle(int32_t pos_x, int32_t pos_y,
                                                  uint32_t cur_ori, double hand_dist,
                                                  double pvx, double pvy) {
    return insm_pickup_outside_oracle(pos_x, pos_y, cur_ori, hand_dist, pvx, pvy);
}

FA_TEST_HOOK int fa_test_ins_motion_predict(const uint8_t *e, int policy,
                                            uintptr_t elec_es_vtable,
                                            int valid_drop, int valid_pickup,
                                            uint8_t *out_leg, uint8_t *out_rej,
                                            uint16_t *out_flags_mid, uint16_t *out_flags1,
                                            uint32_t *out_ori1, float *out_height1,
                                            double *out_dist1, double *out_energy1) {
    FaInsMotionInfo saved = fa_ins_motion;
    memset(&fa_ins_motion, 0, sizeof(fa_ins_motion));
    fa_ins_motion.elec_es_vtable = elec_es_vtable;
    fa_ins_motion.valid_common   = 1U;
    fa_ins_motion.valid_drop     = (uint8_t)(valid_drop ? 1U : 0U);
    fa_ins_motion.valid_pickup   = (uint8_t)(valid_pickup ? 1U : 0U);
    FaInsMotionPred mp;
    memset(&mp, 0, sizeof(mp));
    int v = fa_ins_motion_predict(e, policy, &mp);
    if (out_leg)       *out_leg       = mp.leg;
    if (out_rej)       *out_rej       = mp.rej;
    if (out_flags_mid) *out_flags_mid = mp.flags_mid;
    if (out_flags1)    *out_flags1    = mp.flags1;
    if (out_ori1)      *out_ori1      = mp.ori1;
    if (out_height1)   *out_height1   = mp.height1;
    if (out_dist1)     *out_dist1     = mp.dist1;
    if (out_energy1)   *out_energy1   = mp.energy1;
    fa_ins_motion = saved;
    return v;
}

FA_TEST_HOOK int fa_test_ins_motion_predict_commit(uint8_t *e, uint8_t *es_ptr, int policy,
                                                   uintptr_t elec_es_vtable,
                                                   int valid_drop, int valid_pickup,
                                                   uint8_t *out_leg, uint8_t *out_rej) {
    FaInsMotionInfo saved = fa_ins_motion;
    memset(&fa_ins_motion, 0, sizeof(fa_ins_motion));
    fa_ins_motion.elec_es_vtable = elec_es_vtable;
    fa_ins_motion.valid_common   = 1U;
    fa_ins_motion.valid_drop     = (uint8_t)(valid_drop ? 1U : 0U);
    fa_ins_motion.valid_pickup   = (uint8_t)(valid_pickup ? 1U : 0U);
    FaInsMotionPred mp;
    memset(&mp, 0, sizeof(mp));
    int v = fa_ins_motion_predict(e, policy, &mp);
    if (out_leg) *out_leg = mp.leg;
    if (out_rej) *out_rej = mp.rej;
    if (v == INSM_DROP_HIT || v == INSM_PICKUP_HIT) {
        fa_ins_motion_commit(e, es_ptr ? es_ptr : mp.es, &mp);
    }
    fa_ins_motion = saved;
    return v;
}

FA_TEST_HOOK uint32_t fa_test_ins_motion_walk(int policy, uintptr_t elec_es_vtable,
                                              int valid_drop, int valid_pickup,
                                              void *sent, void **iter_ptr,
                                              void (*upd_fn)(void *),
                                              uint64_t out_counts[8]) {
    uintptr_t saved_upd = fa_eol_syms.inserter_upd;
    FaInsStateInfo saved_st = fa_ins_st;
    FaDynInfo saved_dyn = fa_dyn;
    FaInsMotionInfo saved_im = fa_ins_motion;
    memset(&insm_stats, 0, sizeof(insm_stats));

    fa_eol_syms.inserter_upd = (uintptr_t)upd_fn;
    memset(&fa_ins_st, 0, sizeof(fa_ins_st));
    fa_ins_st.flags_off    = 0x1c4U;
    fa_ins_st.held_cnt_off = 0x150U;
    fa_ins_st.live_sz_off  = 0x21aU;
    fa_ins_st.pickup_off   = 0x198U;
    fa_ins_st.drop_off     = 0x1d0U;
    fa_ins_st.es_off       = 0x258U;
    fa_ins_st.cb_off       = 0x260U;
    fa_ins_st.valid        = 1U;
    memset(&fa_dyn, 0, sizeof(fa_dyn));
    memset(&fa_ins_motion, 0, sizeof(fa_ins_motion));
    fa_ins_motion.elec_es_vtable = elec_es_vtable;
    fa_ins_motion.valid_common   = 1U;
    fa_ins_motion.valid_drop     = (uint8_t)(valid_drop ? 1U : 0U);
    fa_ins_motion.valid_pickup   = (uint8_t)(valid_pickup ? 1U : 0U);

    uint32_t n = 0;
    if (policy == INSM_POL_BOTH)        n = fa_eol_inserter_win_2hop_insm_both_st(sent, iter_ptr);
    else if (policy == INSM_POL_DROP)   n = fa_eol_inserter_win_2hop_insm_drop_st(sent, iter_ptr);
    else if (policy == INSM_POL_PICKUP) n = fa_eol_inserter_win_2hop_insm_pickup_st(sent, iter_ptr);
    else if (policy == INSM_POL_SHADOW) n = fa_eol_inserter_win_2hop_insm_shadow(sent, iter_ptr);
    else                                n = fa_eol_inserter_win_2hop(sent, iter_ptr);

    if (out_counts) {
        out_counts[0] = insm_stats.visits;
        out_counts[1] = insm_stats.native_calls;
        out_counts[2] = insm_stats.hits[0];
        out_counts[3] = insm_stats.hits[1];
        out_counts[4] = insm_stats.verified[0];
        out_counts[5] = insm_stats.verified[1];
        out_counts[6] = insm_stats.unverified[0] + insm_stats.unverified[1];
        out_counts[7] = insm_stats.mismatches[0] + insm_stats.mismatches[1];
    }

    fa_eol_syms.inserter_upd = saved_upd;
    fa_ins_st = saved_st;
    fa_dyn = saved_dyn;
    fa_ins_motion = saved_im;
    return n;
}

FA_TEST_HOOK int fa_test_craft_mid_inspect_commit(
    const FaCraftMidInfo *info, uint8_t *m, int cls, int do_commit,
    uint8_t *out_acc, uint8_t *out_rej, double out_vals[6]) {
    if (!info || !m) return 0;
    FaCraftMidDecision d;
    fa_craft_mid_inspect(info, m, cls, &d);
    if (out_acc) *out_acc = d.accepted;
    if (out_rej) *out_rej = d.rej;
    if (out_vals) {
        out_vals[0] = d.cost;
        out_vals[1] = d.speed;
        out_vals[2] = d.step;
        out_vals[3] = d.newP;
        out_vals[4] = d.newB;
        out_vals[5] = d.expected_energy;
    }
    if (do_commit && d.accepted) {
        fa_craft_mid_commit(info, m, &d, cls, 0);
    }
    return (int)d.accepted;
}

FA_TEST_HOOK uint32_t fa_test_craft_mid_walk(
    const FaCraftMidInfo *info, int cls, int policy,
    void *sent, void **iter_ptr, void (*fur_upd)(void *),
    uint64_t out_counts[8]) {
    FaCraftMidInfo saved = fa_craft_mid;
    uintptr_t saved_fur = fa_eol_syms.crafting_upd;
    memset(&cmid_stats[cls], 0, sizeof(cmid_stats[cls]));
    cmid_tid = 0;
    tls_cmid_in_visit = 0;
    fa_craft_mid = *info;
    fa_eol_syms.crafting_upd = (uintptr_t)fur_upd;

    uint32_t n = 0;
    if (cls == CMID_CLS_ASM) {
        if (policy == CMID_POL_LIVE)        n = fa_eol_assembler_d2_cmid_live_st(sent, iter_ptr);
        else if (policy == CMID_POL_SHADOW) n = fa_eol_assembler_d2_cmid_shadow(sent, iter_ptr);
        else if (policy == CMID_POL_COUNT)  n = fa_eol_assembler_d2_cmid_count(sent, iter_ptr);
        else if (policy == CMID_POL_WRAP)   n = fa_eol_assembler_d2_cmid_wrap(sent, iter_ptr);
        else                                n = fa_eol_assembler_d2(sent, iter_ptr);
    } else {
        if (policy == CMID_POL_LIVE)        n = fa_eol_furnace_d2_cmid_live_st(sent, iter_ptr);
        else if (policy == CMID_POL_SHADOW) n = fa_eol_furnace_d2_cmid_shadow(sent, iter_ptr);
        else if (policy == CMID_POL_COUNT)  n = fa_eol_furnace_d2_cmid_count(sent, iter_ptr);
        else if (policy == CMID_POL_WRAP)   n = fa_eol_furnace_d2_cmid_wrap(sent, iter_ptr);
        else                                n = fa_eol_furnace_d2(sent, iter_ptr);
    }

    if (out_counts) {
        const FaCraftMidClassStats *s = &cmid_stats[cls];
        out_counts[0] = s->visits;
        out_counts[1] = s->original;
        out_counts[2] = s->accepted;
        out_counts[3] = s->committed;
        out_counts[4] = s->verified;
        out_counts[5] = s->mismatches;
        out_counts[6] = s->unverified;
        uint64_t rsum = 0;
        for (int i = 1; i < CMID_REJ_COUNT; i++) rsum += s->rej[i];
        out_counts[7] = rsum;
    }
    fa_craft_mid = saved;
    fa_eol_syms.crafting_upd = saved_fur;
    return n;
}

#if defined(__x86_64__)
__attribute__((visibility("default")))
int fa_test_agt_decode_radius(uint64_t bits, int32_t *out_r) {
    return fa_agt_decode_radius_i32(bits, out_r);
}

__attribute__((visibility("default")))
int fa_test_agt_mask_matches(const uint8_t *xm, const uint8_t *ym) {
    return fa_agt_mask_matches(xm, ym);
}

__attribute__((visibility("default")))
void fa_test_agt_probe(
    const uint8_t *E, const uint8_t *T, uint64_t N64, uint32_t start32,
    const FaAgtIdleInfo *info, uint64_t *out_k, uint64_t *out_last_center,
    uint8_t *out_stop_reason)
{
    FaAgtProbeDiag d;
    FaAgtProbeRet r = fa_agt_probe_pure(E, T, N64, start32, info, &d);
    if (out_k) *out_k = r.k;
    if (out_last_center) *out_last_center = r.last_center;
    if (out_stop_reason) *out_stop_reason = d.stop_reason;
}

__attribute__((visibility("default")))
uintptr_t fa_test_agt_emit_preheader_stub(
    uint8_t *buf, size_t cap,
    uintptr_t helper_fn,
    uintptr_t loop_head,
    uintptr_t exhaust_addr)
{
    return fa_agt_emit_preheader_stub(buf, cap, helper_fn, loop_head, exhaust_addr);
}

__attribute__((visibility("default")))
int fa_test_sphase_eligible(const uint8_t *surf, uint32_t plat_off, uint32_t poll_off) {
    return fa_sphase_surface_eligible(surf, plat_off, poll_off);
}

__attribute__((visibility("default")))
void fa_test_sphase_slot_prepare(uint8_t *entry, uint8_t is_periodic, FaSphCbEmplaceFn cb) {
    fa_sphase_slot_prepare(entry, is_periodic, cb);
}

__attribute__((visibility("default")))
void fa_test_sphase_slot_finish(uint8_t *entry, uint64_t elapsed_ns, uint32_t count) {
    fa_sphase_slot_finish(entry, elapsed_ns, count);
}

__attribute__((visibility("default")))
size_t fa_test_sphase_emit_ac_p1_hook(uint8_t *buf, size_t cap, volatile uint8_t *flag_ptr,
                                      const uint8_t *orig_bytes, uint8_t orig_len,
                                      uintptr_t cont_addr, uintptr_t epilogue_addr) {
    return fa_sphase_emit_ac_p1_hook(buf, cap, flag_ptr, orig_bytes, orig_len, cont_addr, epilogue_addr);
}

__attribute__((visibility("default")))
size_t fa_test_sphase_emit_ac_p2_stub(uint8_t *buf, size_t cap, uint32_t frame_size,
                                      const uint8_t *orig_bytes, uint8_t orig_len,
                                      uintptr_t cont_addr) {
    return fa_sphase_emit_ac_p2_stub(buf, cap, frame_size, orig_bytes, orig_len, cont_addr);
}

__attribute__((visibility("default")))
void fa_test_sphase_sort_order(const uint32_t *counts, const uint32_t *surf_idxs,
                               uint32_t n, uint32_t *out_order) {
    fa_sphase_sort_order(counts, surf_idxs, n, out_order);
}

__attribute__((visibility("default")))
uint32_t fa_test_sphase_pick_cpus(int main_cpu, uint32_t max_w,
                                  int *out_cpus, uint32_t *out_same_l3_phys) {
    return fa_sphase_pick_worker_cpus(main_cpu, max_w, out_cpus, out_same_l3_phys);
}

__attribute__((visibility("default")))
int fa_test_sphase_pool_run(uint32_t n_threads, uint32_t n_tasks,
                            FaSphTaskFn fn, void *ctx) {
    if (n_threads <= 1U) {
        for (uint32_t i = 0; i < n_tasks; i++) fn(ctx, i, 0U);
        return 1;
    }
    FaSphPool *p = fa_sphase_ensure_pool(n_threads);
    if (!p) return 0;
    fa_sphase_pool_dispatch(p, n_tasks, fn, ctx, 0);
    return 1;
}

__attribute__((visibility("default")))
void fa_test_sphase_pool_shutdown(void) {
    fa_surface_phase_shutdown();
}
#endif

// Exercise the real trampoline emitter against synthetic code. The store
// takes (old tick address, synthetic Map) and must preserve normal writes.
FA_TEST_HOOK int fa_test_rq_probes(void) {
    uint8_t *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) return 0;
    int ok = 0;
    const uint8_t entry[] = {
        0x55,0x48,0x89,0xe5,0x41,0x57, 0x41,0x5f,0x5d,0xc3
    };
    const uint8_t store[] = {
        0x41,0x56,0x49,0x89,0xfe,0x48,0x89,0xf0,0x48,0x81,0xec,0x98,0,0,0,
        0x48,0x8b,0x80,0x90,1,0,0,0x49,0x89,0x06,
        0x48,0x81,0xc4,0x98,0,0,0,0x41,0x5e,0xc3
    };
    memcpy(page, entry, sizeof(entry));
    memcpy(page + 32, store, sizeof(store));
    FaRsEmit e = {page + 128, 4096 - 128, 0, 0};
    FaRsPatch patches[2];
    if (rq_emit_probe(&e, patches, (uintptr_t)page, 1) ||
        !rq_emit_probe(&e, patches, (uintptr_t)page, 0) ||
        !rq_emit_probe(&e, patches + 1, (uintptr_t)page + 32 + 15, 1)) goto done;
    // Bad second patch must leave the first one untouched.
    patches[1].len = 4;
    if (fa_rscan_patch_all(patches, 2) || memcmp(page, entry, sizeof(entry))) goto done;
    patches[1].len = 10;
    if (!fa_rscan_patch_all(patches, 2)) goto done;
    uint64_t gen = __atomic_load_n(&rq_generation, __ATOMIC_RELAXED);
    ((void (*)(void))page)();
    if (__atomic_load_n(&rq_generation, __ATOMIC_RELAXED) != gen + 1) goto done;
    uint64_t cell = 0, map[51] = {0};
    void (*write_tick)(uint64_t *, uint64_t *) = (void *)(page + 32);
    map[50] = UINT64_MAX;
    write_tick(&cell, map);
    write_tick(&cell, map);
    if (cell != UINT64_MAX || __atomic_load_n(&rq_generation, __ATOMIC_RELAXED) != gen + 1) goto done;
    map[50] = 3;
    write_tick(&cell, map);
    ok = cell == 3 && __atomic_load_n(&rq_generation, __ATOMIC_RELAXED) == gen + 2;
done:
    munmap(page, 4096);
    return ok;
}

FA_TEST_HOOK void fa_test_rq_invalidate(void) {
    __atomic_add_fetch(&rq_generation, 1, __ATOMIC_RELAXED);
}

FA_TEST_HOOK int fa_test_rq_coverage(void) {
    return rq_stats.builds && rq_stats.hits && rq_stats.evictions && rq_stats.holes &&
           rq_stats.refreshes && rq_stats.parked && rq_stats.restored && rq_stats.checks &&
           rq_stats.rejected && !rq_stats.mismatches && !rq_stats.unexpected && !rq_disabled;
}

FA_TEST_HOOK int fa_test_acn_eval(uint8_t *frame, const void *curve, int shadow) {
    unsigned long mism = acn_stats.mismatch, checks = acn_stats.checks;
    int live = fa_acn_eval(frame, curve, shadow);
    if (!shadow) return live;
    return acn_stats.mismatch != mism ? -1 : (acn_stats.checks != checks);
}

FA_TEST_HOOK size_t fa_test_acb_limit(const uint8_t *frame, size_t n, size_t minimum,
                                      size_t k, size_t winner, int mode, int *shadow) {
    unsigned long checks = acb_stats.checks, mism = acb_stats.mismatch;
    size_t result = fa_acb_limit(frame, n, minimum, k, winner, mode);
    *shadow = (acb_stats.mismatch != mism) ? -1 : (acb_stats.checks != checks);
    return result;
}

FA_TEST_HOOK int fa_test_tl_seek(const uint8_t *line, int32_t query, int by_index,
                                uint32_t *index, uint32_t *pos, uint32_t *reads) {
    FaTlSeek r = fa_tl_seek(line, query, by_index);
    FaTlSeekRegs live = by_index ? fa_tl_seek_position(line, query) : fa_tl_seek_lower(line, query);
    if (live.index != r.index || live.pos != r.pos) return -1;
    *index = r.index;
    *pos = r.pos;
    *reads = r.reads;
    if (r.path != TL_NATIVE && !fa_tl_seek_matches(line, query, by_index, r)) return -1;
    return (int)r.path;
}

FA_TEST_HOOK int fa_test_chart_submit(uint8_t *chart, uint64_t pos) {
    FaChartPtr hint = NULL;
    int mismatch = 0;
    return chart_submit_one(chart, (const uint8_t *)&pos, &hint, 0, &mismatch);
}

FA_TEST_HOOK uint32_t fa_test_chart_drain(uint8_t *chart, uint8_t *surf, uint8_t *node,
                                          uint64_t now, int predict) {
    FaChartPrediction p;
    return chart_clean_prefix(chart, surf, node, now, predict ? &p : NULL);
}

FA_TEST_HOOK size_t fa_test_poll_size(void) { return sizeof(FaPollHistory); }

FA_TEST_HOOK void fa_test_poll_step(FaPollHistory *h, uint8_t *surface, uint64_t tick,
                                    uint8_t *node, uint64_t out[11]) {
    fa_poll_step(h, surface, tick, node, 1);
    FaPollSlot *s = h->last;
    out[0] = s->used;
    out[1] = s->previous;
    out[2] = h->visits;
    out[3] = h->matched;
    out[4] = h->issued;
    out[5] = h->capped;
    out[6] = h->evictions;
    memcpy(out + 7, s->rows[s->used - 1].neighbor, 4 * sizeof(uintptr_t));
}

FA_TEST_HOOK void fa_test_orbit_begin(OrbitCount native, int mode) {
    orbit_native = native;
    cfg_orbit_slots = mode;
    orbit_enter();
}

FA_TEST_HOOK void fa_test_orbit_end(void) {
    orbit_leave();
}

FA_TEST_HOOK uint32_t fa_test_orbit_count(const uint8_t *point, uintptr_t first, uintptr_t last) {
    return orbit_count(point, first, last);
}

FA_TEST_HOOK unsigned long fa_test_orbit_mismatch(void) {
    return orbit_stats.mismatch;
}

static uint8_t *fa_test_acf_next(uint8_t *node) {
    return acf_ptr(node); // Synthetic in-order successor at +0.
}

FA_TEST_HOOK int fa_test_acf_spawn(uint8_t *platform, uint8_t *chunk, uint8_t *frame,
                                    uint8_t *offset, uint8_t ***qualities, ac_add_chunk_fn add) {
    acf_quality_table = qualities;
    acf_next = fa_test_acf_next;
    acf_add = add;
    cfg_ac_fanout = 1;
    int live = acf_spawn(platform, chunk, frame, offset);
    acf_finish(frame, offset);
    return live;
}

// FA_CRAFT_FLOW, FA_CRAFT_ITEMS and FA_CRAFT_STEP without the game, see tests/cases/craft_checks.c
FA_TEST_HOOK void *fa_test_craft_flow(int mode, void *map, const uint8_t *key, void *native, unsigned long *mism) {
    cflow_native = (CraftFlowLookup)native;
    void *value = mode == 2 ? cflow_shadow(map, key) : mode ? cflow_count(map, key) : cflow_live(map, key);
    *mism = cflow_stats.mism;
    return value;
}
FA_TEST_HOOK unsigned long fa_test_craft_flow_hits(void) { return cflow_stats.hits; }
FA_TEST_HOOK int fa_test_craft_take(const uint8_t *inv, const void *fluids, const uint8_t *rec, uint8_t quality) {
    return ci_take(inv, fluids, rec, quality);
}
FA_TEST_HOOK int fa_test_craft_give(const uint8_t *m, const uint8_t *rec, const uint8_t *params, const void *item_list) {
    uintptr_t saved = fa_item_list_obj_addr;
    fa_item_list_obj_addr = (uintptr_t)item_list;
    int answer = ci_give(m, rec, params);
    fa_item_list_obj_addr = saved;
    return answer;
}
FA_TEST_HOOK uint64_t fa_test_craft_step(uint8_t *m, const uint8_t *rec, uint8_t *frame, int mode, double *step,
                                         const void *vt_asm, const void *vt_fur, void *try_fn, void *poll_fn, void *anim_fn) {
    FaCraftInfo saved = fa_craft;
    fa_craft.vptr_asm  = (uintptr_t)vt_asm;
    fa_craft.vptr_fur  = (uintptr_t)vt_fur;
    fa_craft.anim_addr = (uintptr_t)anim_fn;
    cstep_try  = (CraftTryFn)try_fn;
    cstep_poll = (CraftPollFn)poll_fn;
    CraftStepResult r = mode == 2 ? cstep_shadow(m, rec, frame) : mode ? cstep_count(m, rec, frame) : cstep_live(m, rec, frame);
    fa_craft = saved;
    *step = r.step;
    return r.status;
}
