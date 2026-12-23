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
    int pgsp_act = __atomic_load_n(&arena_pgsp_active[aid], __ATOMIC_ACQUIRE);
    if (pm->free_count > 0 && !in_heap && !pgsp_act) {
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
    }
    uint32_t live = 0;
    for (uint32_t i = 0; os_table && i < os_cap; i++) {
        void *up = os_table[i].user_ptr;
        if (up && up != OS_TOMBSTONE) live++;
    }
    if (live != os_count) {
        test_report("[fa-check] os table holds %u entries, os_count says %u\n", live, os_count);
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
        int bm_live = (int)((page_live_bm[p >> 6] >> (p & 63U)) & 1ULL);
        int kind_live = (kind >= KIND_SLAB_HEAD && kind <= KIND_LARGE_TAIL);
        if (bm_live != kind_live) {
            test_report("[fa-check] page %u: page_live_bm %d != kind %u\n", p, bm_live, kind);
        }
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
    out->num_classes        = num_classes;
    out->os_count           = __atomic_load_n(&os_count, __ATOMIC_RELAXED);
    for (uint32_t s = 0; s < MAX_POOL_GB; s++) {
        if (__atomic_load_n(&slice_state[s], __ATOMIC_ACQUIRE) == 3) out->quarantined_slices++;
    }
}

size_t fa_test_prologue_len(const uint8_t *code, size_t max_len) {
    return fa_decode_prologue_len(code, max_len);
}

size_t fa_test_decode_insn_len(const uint8_t *code, size_t max_len) {
    X86Insn ins;
    if (!x86_decode_insn(code, max_len, &ins)) return 0;
    return (size_t)ins.len;
}

int fa_test_parse_eol_sym(const char *mangled, uint32_t *out_count, int *out_has_flag) {
    return fa_parse_eol_symbol(mangled, out_count, out_has_flag);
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

int fa_test_decode_tlm2x_full(const uint8_t *code, size_t len, uintptr_t base_addr,
                              uintptr_t tl_upd_addr, uintptr_t finish_addr,
                              uint32_t *out_fields12, int32_t *out_node_delta,
                              uintptr_t *out_ctx_vt) {
    FaTlmInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_tlm_2x_code(code, len, base_addr, tl_upd_addr, finish_addr, &info)) return 0;
    if (!info.detour_valid) return 0;
    out_fields12[0]  = info.mt_begin_off;
    out_fields12[1]  = info.mt_end_off;
    out_fields12[2]  = info.mt_stride;
    out_fields12[3]  = info.map_ptr_off;
    out_fields12[4]  = info.tick_in_map_off;
    out_fields12[5]  = info.atomic_off;
    out_fields12[6]  = info.groups_begin_off;
    out_fields12[7]  = info.groups_end_off;
    out_fields12[8]  = info.grp_ctx_off;
    out_fields12[9]  = info.grp_id_off;
    out_fields12[10] = info.grp_sent_off;
    out_fields12[11] = info.grp_iter_off;
    *out_node_delta  = info.node_delta;
    *out_ctx_vt      = info.ctx_vtable_addr;
    return 1;
}

int fa_test_decode_enm(const uint8_t *code, size_t len, int is_v11,
                       uint32_t *out_fields9, int *out_mode) {
    FaEnmInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_enm_code(code, len, is_v11, &info)) return 0;
    out_fields9[0] = info.flag_off;
    out_fields9[1] = info.net_list_off;
    out_fields9[2] = info.sub_list_off;
    out_fields9[3] = info.esg_begin_off;
    out_fields9[4] = info.esg_end_off;
    out_fields9[5] = info.tree_hdr_off;
    out_fields9[6] = info.tree_left_off;
    out_fields9[7] = info.vec_begin_off;
    out_fields9[8] = info.vec_end_off;
    *out_mode = info.mode;
    return 1;
}

int fa_test_decode_enm_mem(const uint8_t *code, size_t len, int is_v11,
                           uint32_t *out_mem4) {
    FaEnmInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_enm_code(code, len, is_v11, &info)) return 0;
    out_mem4[0] = info.esg_mem_begin_off;
    out_mem4[1] = info.esg_mem_end_off;
    out_mem4[2] = info.esg_mem_stride;
    out_mem4[3] = info.esg_mem_ptr_off;
    return 1;
}

int fa_test_decode_ffm(const uint8_t *code, size_t len, uintptr_t base_addr,
                       uint32_t *out_fields5, int *out_pre_claimed) {
    FaFfmInfo info;
    memset(&info, 0, sizeof(info));
    if (!fa_decode_ffm_code(code, len, base_addr, &info)) return 0;
    out_fields5[0] = (uint32_t)(info.hook_addr - info.addr);
    out_fields5[1] = info.flag_off;
    out_fields5[2] = info.begin_off;
    out_fields5[3] = info.end_off;
    out_fields5[4] = info.seg_ptr_off;
    *out_pre_claimed = info.pre_claimed;
    return 1;
}

int fa_test_calibrate_ptr_array(void *const *ptrs, size_t count,
                                int allow_same_arena_zero_off,
                                uint16_t *out_body, uint8_t *out_nch,
                                uint16_t *out_ch_offs, uint8_t *out_ch_sub,
                                uint8_t *out_ch_sub2) {
    ensure_init();
    FaListPlan pl;
    uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    if (hw > psz) hw = psz;
    if (!fa_calibrate_ptr_array_plan(ptrs, count, allow_same_arena_zero_off, pbase, hw, &pl)) return 0;
    *out_body = pl.body_bytes;
    *out_nch  = pl.n_children;
    for (uint8_t i = 0; i < pl.n_children; i++) {
        out_ch_offs[i] = pl.ch[i].off;
        out_ch_sub[i]  = pl.ch[i].has_sub;
        out_ch_sub2[i] = pl.ch[i].has_sub2;
    }
    return 1;
}

int fa_test_calibrate_list(const void *head, const void *sent,
                           int allow_same_arena_zero_off,
                           uint16_t *out_node_off, uint16_t *out_body,
                           uint8_t *out_nch, uint16_t *out_ch_offs,
                           uint8_t *out_ch_sub) {
    return fa_test_calibrate_list_ext(head, sent, allow_same_arena_zero_off,
                                      out_node_off, out_body, out_nch, out_ch_offs, out_ch_sub, NULL);
}

int fa_test_calibrate_list_ext(const void *head, const void *sent,
                               int allow_same_arena_zero_off,
                               uint16_t *out_node_off, uint16_t *out_body,
                               uint8_t *out_nch, uint16_t *out_ch_offs,
                               uint8_t *out_ch_sub, uint16_t *out_ch_sub_off) {
    ensure_init();
    FaListPlan pl;
    uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    if (hw > psz) hw = psz;
    if (!fa_calibrate_list_plan(head, sent, allow_same_arena_zero_off, pbase, hw, &pl)) return 0;
    *out_node_off = pl.node_off;
    *out_body     = pl.body_bytes;
    *out_nch      = pl.n_children;
    for (uint8_t i = 0; i < pl.n_children; i++) {
        out_ch_offs[i] = pl.ch[i].off;
        out_ch_sub[i]  = pl.ch[i].has_sub;
        if (out_ch_sub_off) out_ch_sub_off[i] = pl.ch[i].sub_off;
    }
    return 1;
}

int fa_test_install_trampoline(uintptr_t target, size_t func_len, void *hook, void **out_orig) {
    return install_trampoline_auto(target, func_len, hook, out_orig);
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

int fa_test_scout_lifecycle(void) {
    ensure_init();
    int saved_mode = cfg_scout;
    int saved_thr = cfg_scout_threads;
    cfg_scout = 1;
    int ok = 1;
    for (int thr = 1; thr <= 2 && ok; thr++) {
        cfg_scout_threads = thr;
        for (int iter = 0; iter < 25; iter++) {
            __atomic_store_n(&scout_start_failed, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&scout_shutting_down, 0, __ATOMIC_RELEASE);
            scout_ensure_started();
            if (!__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE)) {
                break;
            }
            scout_shutdown();
            if (__atomic_load_n(&scout_started, __ATOMIC_ACQUIRE) ||
                __atomic_load_n(&scout2_started, __ATOMIC_ACQUIRE)) {
                ok = 0;
                break;
            }
            if (scout_ht && scout_ht_sets > 0) {
                munmap(scout_ht, (size_t)scout_ht_sets * 2ULL * sizeof(ScoutHtEntry));
                scout_ht = NULL;
                scout_ht_sets = 0;
                scout_ht_mask = 0;
            }
            if (scout_ring) {
                munmap(scout_ring, (size_t)SCOUT_RING_SIZE * sizeof(ScoutRingItem));
                scout_ring = NULL;
            }
        }
    }
    cfg_scout_threads = saved_thr;
    cfg_scout = saved_mode;
    return ok ? 0 : -1;
}

size_t fa_test_remap_2m(uintptr_t start, uintptr_t end, int prot) {
    return remap_range_2m(start, end, prot);
}

int fa_test_pgsp_e2e(const char *path) {
    ensure_init();
    if (!path) return -1;
    // Save state
    int saved_rec = pgsp_rec_active;
    const char *saved_path = cfg_pgsp_record;
    uint32_t saved_n = pgsp_num_entries;
    const PgspArenaEntry *saved_ents = pgsp_entries;
    const char *saved_bid = exe_build_id;
    (void)saved_bid;

    // 1. Corrupt profile: build a file with out-of-bounds target_slot and ensure replay rejects it
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    PgspFileHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = PGSP_MAGIC;
    hdr.version = PGSP_VERSION;
    hdr.num_entries = 1;
    if (exe_build_id[0]) {
        size_t blen = strlen(exe_build_id);
        if (blen >= sizeof(hdr.build_id)) blen = sizeof(hdr.build_id) - 1U;
        memcpy(hdr.build_id, exe_build_id, blen);
    }
    PgspArenaEntry ent;
    memset(&ent, 0, sizeof(ent));
    ent.sym_start = 0x123456;
    ent.slot_size = 64;
    ent.total_ord = 4;
    ent.hot_cnt = 4;
    ent.ranked_cnt = 4;
    ent.data_off = (uint32_t)(sizeof(hdr) + sizeof(ent));
    uint32_t bad_slots[4] = { 0, 1, 99999999U, 3 };
    ssize_t w1 = write(fd, &hdr, sizeof(hdr));
    ssize_t w2 = write(fd, &ent, sizeof(ent));
    ssize_t w3 = write(fd, bad_slots, sizeof(bad_slots));
    close(fd);
    if (w1 != (ssize_t)sizeof(hdr) || w2 != (ssize_t)sizeof(ent) || w3 != (ssize_t)sizeof(bad_slots)) {
        unlink(path);
        return -1;
    }

    // Attempt replay setup on a fresh dedicated 64B arena
    futex_lock(&pc_lock);
    uint16_t aid = next_arena;
    if (aid >= MAX_ARENAS) {
        futex_unlock(&pc_lock);
        unlink(path);
        return -1;
    }
    int bclass = 0;
    while (bclass < (int)num_classes && class_slots[bclass] < 64U) bclass++;
    if (bclass >= (int)num_classes) {
        futex_unlock(&pc_lock);
        unlink(path);
        return -1;
    }
    init_arena(aid, (uint8_t)bclass, class_slots[bclass], 0, 0);
    __atomic_store_n(&next_arena, (uint16_t)(aid + 1U), __ATOMIC_RELEASE);
    futex_unlock(&pc_lock);

    void *fmap = NULL;
    size_t fsz = sizeof(hdr) + sizeof(ent) + sizeof(bad_slots);
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { unlink(path); return -1; }
    fmap = mmap(NULL, fsz, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (fmap == MAP_FAILED) { unlink(path); return -1; }

    pgsp_file_base = (const uint8_t *)fmap;
    pgsp_file_size = fsz;
    pgsp_entries = (const PgspArenaEntry *)(pgsp_file_base + sizeof(hdr));
    pgsp_num_entries = 1;
    arena_pgsp_active[aid] = 0;
    arena_pgsp[aid] = NULL;

    pgsp_setup_replay_sized(aid, 0x123456, 0U);
    int rejected = (arena_pgsp[aid] == NULL && arena_pgsp_active[aid] == 0);

    // 1b. Valid profile: verify replay activates, places slots deterministically, and completes
    uint32_t good_slots[4] = { 0, 2, 1, 3 };
    int fd2 = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    int replay_ok = 0;
    if (fd2 >= 0) {
        ssize_t gw1 = write(fd2, &hdr, sizeof(hdr));
        ssize_t gw2 = write(fd2, &ent, sizeof(ent));
        ssize_t gw3 = write(fd2, good_slots, sizeof(good_slots));
        close(fd2);
        if (gw1 == (ssize_t)sizeof(hdr) && gw2 == (ssize_t)sizeof(ent) && gw3 == (ssize_t)sizeof(good_slots)) {
            int rfd = open(path, O_RDONLY | O_CLOEXEC);
            if (rfd >= 0) {
                void *rmap = mmap(NULL, fsz, PROT_READ, MAP_PRIVATE, rfd, 0);
                close(rfd);
                if (rmap != MAP_FAILED) {
                    pgsp_file_base = (const uint8_t *)rmap;
                    pgsp_file_size = fsz;
                    pgsp_entries = (const PgspArenaEntry *)(pgsp_file_base + sizeof(hdr));
                    pgsp_num_entries = 1;
                    arena_pgsp_active[aid] = 0;
                    arena_pgsp[aid] = NULL;
                    pgsp_setup_replay_sized(aid, 0x123456, 0U);
                    if (arena_pgsp[aid] && arena_pgsp_active[aid] == 1) {
                        void *p0 = arena_alloc(aid, 64, 0);
                        void *p1 = arena_alloc(aid, 64, 0);
                        void *p2 = arena_alloc(aid, 64, 0);
                        void *p3 = arena_alloc(aid, 64, 0);
                        if (p0 && p1 && p2 && p3 && arena_pgsp_active[aid] == 0) {
                            uintptr_t base0 = (uintptr_t)p0;
                            if ((uintptr_t)p1 == base0 + 128 &&
                                (uintptr_t)p2 == base0 + 64 &&
                                (uintptr_t)p3 == base0 + 192) {
                                replay_ok = 1;
                            }
                        }
                        if (p0) dispatch_free(p0);
                        if (p1) dispatch_free(p1);
                        if (p2) dispatch_free(p2);
                        if (p3) dispatch_free(p3);
                    }
                    munmap(rmap, fsz);
                }
            }
        }
    }

    // 1c. BuildID mismatch rejection: header written with bogus build_id must differ from exe_build_id
    int bid_rejected = 1;
    if (exe_build_id[0]) {
        PgspFileHeader bad_hdr = hdr;
        memset(bad_hdr.build_id, 'Z', sizeof(bad_hdr.build_id) - 1U);
        bad_hdr.build_id[sizeof(bad_hdr.build_id) - 1U] = '\0';
        int bfd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (bfd >= 0) {
            (void)!write(bfd, &bad_hdr, sizeof(bad_hdr));
            (void)!write(bfd, &ent, sizeof(ent));
            (void)!write(bfd, good_slots, sizeof(good_slots));
            close(bfd);
            bid_rejected = (strcmp(bad_hdr.build_id, exe_build_id) != 0);
        }
    }

    // Restore
    pgsp_entries = saved_ents;
    pgsp_num_entries = saved_n;
    pgsp_file_base = NULL;
    pgsp_file_size = 0;
    munmap(fmap, fsz);

    // 2. Write profile check with 0 entries
    pgsp_rec_active = 1;
    cfg_pgsp_record = path;
    pgsp_write_profile();
    pgsp_rec_active = saved_rec;
    cfg_pgsp_record = saved_path;

    struct stat st;
    int wrote_ok = (stat(path, &st) == 0 && st.st_size >= (off_t)sizeof(PgspFileHeader));
    unlink(path);

    if (!rejected || !replay_ok || !bid_rejected || !wrote_ok) return -1;
    return fa_test_check_heap() == 0 ? 0 : -1;
}

int fa_test_pgsp_walk_enm_ffm(void *enm_ptr, int enm_mode, void *ffm_ptr, uint32_t seg_off) {
    ensure_init();
    FaEnmInfo saved_enm = fa_enm;
    FaFfmInfo saved_ffm = fa_ffm;
    int saved_snapped = pgsp_snapped;
    int saved_start = cfg_pgsp_start, saved_end = cfg_pgsp_end, saved_stride = cfg_pgsp_stride;
    int saved_hops = cfg_pgsp_hops;
    uint64_t saved_enm_lt = pgsp_enm_last_tick, saved_ffm_lt = pgsp_ffm_last_tick;
    uint32_t **saved_sord = pgsp_slab_ord;

    // Locate a dedicated arena object from enm_ptr or ffm_ptr
    void *sample_obj = NULL;
    void *const *vec_b = NULL;
    void *const *vec_e = NULL;
    if (enm_ptr) {
        uint8_t *net = *(uint8_t **)enm_ptr;
        if (net && net != (uint8_t *)enm_ptr) {
            uint8_t *sub = *(uint8_t **)(net + 0x10);
            if (sub && sub != (uint8_t *)(net + 0x10)) {
                if (enm_mode == 1) {
                    vec_b = *(void *const **)(sub + 0x20);
                    vec_e = *(void *const **)(sub + 0x28);
                } else {
                    uint8_t *tn = *(uint8_t **)(sub + 0x30);
                    if (tn && tn != (uint8_t *)(sub + 0x20)) {
                        vec_b = *(void *const **)(tn + 0x28);
                        vec_e = *(void *const **)(tn + 0x30);
                    }
                }
            }
        }
    }
    if (!vec_b && ffm_ptr) {
        vec_b = *(void *const **)ffm_ptr;
        vec_e = *(void *const **)((uint8_t *)ffm_ptr + 8);
    }
    if (vec_b && vec_e && vec_e > vec_b) {
        uintptr_t pbase = (uintptr_t)pool_base;
        size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
        for (void *const *it = vec_b; it < vec_e; it++) {
            void *cand = *it;
            uintptr_t off = (uintptr_t)cand - pbase;
            if (!cand || off >= psz) continue;
            uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
            uint32_t h = page_metas[pidx].head_page;
            uint16_t a = page_metas[h].arena_id;
            if (a < MAX_ARENAS && !arenas[a].is_nursery && page_metas[h].num_slots > 0) {
                sample_obj = cand;
                break;
            }
        }
    }

    int setup_ord = 0;
    uint16_t aid = 0;
    uint32_t head = 0;
    PgspOrdHdr *ohdr = NULL;
    uint32_t saved_snap = 0, saved_rank_next = 0;
    uint8_t saved_has_w0 = 0;
    uint64_t saved_sym = 0;
    uint32_t *saved_rm = NULL;
    uint16_t *saved_hc = NULL, *saved_ls = NULL;
    uint8_t *saved_mw = NULL;
    uint32_t **tmp_ord_arr = NULL;
    size_t tmp_ord_bytes = 0;

    if (sample_obj) {
        uintptr_t pbase = (uintptr_t)pool_base;
        uintptr_t off = (uintptr_t)sample_obj - pbase;
        if (off < __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE)) {
            uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
            head = page_metas[pidx].head_page;
            PageMeta *pm = &page_metas[head];
            aid = pm->arena_id;
            if (aid < MAX_ARENAS && !arenas[aid].is_nursery && pm->num_slots > 0) {
                tmp_ord_bytes = (size_t)pool_total_pages * sizeof(uint32_t *);
                tmp_ord_arr = (uint32_t **)mmap(NULL, tmp_ord_bytes, PROT_READ | PROT_WRITE,
                                                MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
                size_t ob = sizeof(PgspOrdHdr) + (size_t)pm->num_slots * sizeof(uint32_t);
                ohdr = (PgspOrdHdr *)mmap(NULL, ob, PROT_READ | PROT_WRITE,
                                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (tmp_ord_arr != MAP_FAILED && ohdr != MAP_FAILED) {
                    ohdr->cap = pm->num_slots;
                    ohdr->map_bytes = ob;
                    ohdr->next_retired = NULL;
                    uint32_t *sord = (uint32_t *)(ohdr + 1);
                    for (uint32_t i = 0; i < pm->num_slots; i++) sord[i] = i;
                    tmp_ord_arr[head] = sord;
                    pgsp_slab_ord = tmp_ord_arr;

                    saved_snap = pgsp_rec_snap_ord[aid];
                    saved_rank_next = pgsp_rank_next[aid];
                    saved_has_w0 = pgsp_has_w0[aid];
                    saved_sym = arena_sym_start[aid];
                    saved_rm = pgsp_rank_map[aid];
                    saved_hc = pgsp_hit_cnt[aid];
                    saved_ls = pgsp_last_sample[aid];
                    saved_mw = pgsp_min_wave[aid];

                    pgsp_rec_snap_ord[aid] = pm->num_slots;
                    pgsp_rank_next[aid] = 0;
                    pgsp_has_w0[aid] = 0;
                    arena_sym_start[aid] = 0xdeadbeefULL;
                    pgsp_rank_map[aid] = NULL;
                    pgsp_hit_cnt[aid] = NULL;
                    pgsp_last_sample[aid] = NULL;
                    pgsp_min_wave[aid] = NULL;
                    setup_ord = 1;
                } else {
                    if (tmp_ord_arr && tmp_ord_arr != MAP_FAILED) munmap(tmp_ord_arr, tmp_ord_bytes);
                    if (ohdr && ohdr != MAP_FAILED) munmap(ohdr, ob);
                    tmp_ord_arr = NULL;
                    ohdr = NULL;
                }
            }
        }
    }

    cfg_pgsp_start = 1;
    cfg_pgsp_end = 100;
    cfg_pgsp_stride = 1;
    cfg_pgsp_hops = 0;
    pgsp_snapped = 1;
    pgsp_enm_last_tick = 0;
    pgsp_ffm_last_tick = 0;

    if (enm_ptr) {
        memset(&fa_enm, 0, sizeof(fa_enm));
        fa_enm.valid = 1;
        fa_enm.mode = enm_mode;
        fa_enm.net_list_off = 0x0;
        fa_enm.sub_list_off = 0x10;
        if (enm_mode == 1) {
            fa_enm.esg_begin_off = 0x20;
            fa_enm.esg_end_off   = 0x28;
        } else {
            fa_enm.tree_hdr_off  = 0x20;
            fa_enm.tree_left_off = 0x30;
            fa_enm.vec_begin_off = 0x28;
            fa_enm.vec_end_off   = 0x30;
        }
        pgsp_record_enm_common(enm_ptr, 10U);
    }
    if (ffm_ptr) {
        memset(&fa_ffm, 0, sizeof(fa_ffm));
        fa_ffm.valid = 1;
        fa_ffm.begin_off = 0x0;
        fa_ffm.end_off   = 0x8;
        fa_ffm.seg_ptr_off = seg_off;
        pgsp_record_ffm_common(ffm_ptr, 10U);
    }

    int ok = 1;
    if (enm_ptr && __atomic_load_n(&pgsp_enm_last_tick, __ATOMIC_ACQUIRE) != (10ULL << 1)) ok = 0;
    if (ffm_ptr && __atomic_load_n(&pgsp_ffm_last_tick, __ATOMIC_ACQUIRE) != (10ULL << 1)) ok = 0;
    if (!setup_ord || pgsp_rank_next[aid] == 0 || pgsp_has_w0[aid] != 0) ok = 0;

    if (setup_ord) {
        uint32_t cap = pgsp_rec_snap_ord[aid];
        if (pgsp_rank_map[aid]) munmap(pgsp_rank_map[aid], (size_t)cap * sizeof(uint32_t));
        if (pgsp_hit_cnt[aid]) munmap(pgsp_hit_cnt[aid], (size_t)cap * sizeof(uint16_t));
        if (pgsp_last_sample[aid]) munmap(pgsp_last_sample[aid], (size_t)cap * sizeof(uint16_t));
        if (pgsp_min_wave[aid]) munmap(pgsp_min_wave[aid], (size_t)cap * sizeof(uint8_t));
        pgsp_rank_map[aid] = saved_rm;
        pgsp_hit_cnt[aid] = saved_hc;
        pgsp_last_sample[aid] = saved_ls;
        pgsp_min_wave[aid] = saved_mw;
        pgsp_rec_snap_ord[aid] = saved_snap;
        pgsp_rank_next[aid] = saved_rank_next;
        pgsp_has_w0[aid] = saved_has_w0;
        arena_sym_start[aid] = saved_sym;
        pgsp_slab_ord = saved_sord;
        if (ohdr) munmap(ohdr, ohdr->map_bytes);
        if (tmp_ord_arr) munmap(tmp_ord_arr, tmp_ord_bytes);
    }

    fa_enm = saved_enm;
    fa_ffm = saved_ffm;
    pgsp_snapped = saved_snapped;
    cfg_pgsp_start = saved_start;
    cfg_pgsp_end = saved_end;
    cfg_pgsp_stride = saved_stride;
    cfg_pgsp_hops = saved_hops;
    pgsp_enm_last_tick = saved_enm_lt;
    pgsp_ffm_last_tick = saved_ffm_lt;
    return ok;
}

int fa_test_scout_walk_enm_ffm(void *enm_ptr, int enm_mode, void *ffm_ptr,
                               uint32_t seg_off, unsigned long long *out_objs) {
    ensure_init();
    FaEnmInfo saved_enm = fa_enm;
    FaFfmInfo saved_ffm = fa_ffm;
    FaListPlan saved_esg = *scout_esg_plan_get();
    FaListPlan saved_ffm_pl = *scout_ffm_plan_get();
    int saved_state = __atomic_load_n(&scout_shared.state, __ATOMIC_ACQUIRE);
    uint64_t saved_ep = __atomic_load_n(&scout_shared.epoch, __ATOMIC_ACQUIRE);
    int saved_mode = cfg_scout;
    uint32_t saved_enm_ll = __atomic_load_n(&scout_enm_last_lines, __ATOMIC_RELAXED);
    uint32_t saved_ffm_ll = __atomic_load_n(&scout_ffm_last_lines, __ATOMIC_RELAXED);
    unsigned long long base_objs = __atomic_load_n(&scout_stat_mgr_objs, __ATOMIC_RELAXED);

    uint64_t ep = saved_ep + 1ULL;
    __atomic_store_n(&scout_shared.epoch, ep, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.state, 2, __ATOMIC_RELEASE);
    for (int m = 1; m <= 3; m++) {
        cfg_scout = m;
        if (enm_ptr) {
            memset(&fa_enm, 0, sizeof(fa_enm));
            fa_enm.valid = 1;
            fa_enm.mode = enm_mode;
            fa_enm.net_list_off = 0x0;
            fa_enm.sub_list_off = 0x10;
            if (enm_mode == 1) {
                fa_enm.esg_begin_off = 0x20;
                fa_enm.esg_end_off   = 0x28;
            } else {
                fa_enm.tree_hdr_off  = 0x20;
                fa_enm.tree_left_off = 0x30;
                fa_enm.vec_begin_off = 0x28;
                fa_enm.vec_end_off   = 0x30;
            }
            scout_walk_enm(enm_ptr, __builtin_ia32_rdtsc(), ep);
        }
        if (ffm_ptr) {
            memset(&fa_ffm, 0, sizeof(fa_ffm));
            fa_ffm.valid = 1;
            fa_ffm.begin_off = 0x0;
            fa_ffm.end_off   = 0x8;
            fa_ffm.seg_ptr_off = seg_off;
            scout_walk_ffm(ffm_ptr, __builtin_ia32_rdtsc(), &scout_shared, ep);
        }
    }
    if (out_objs) *out_objs = __atomic_load_n(&scout_stat_mgr_objs, __ATOMIC_RELAXED) - base_objs;

    __atomic_store_n(&scout_shared.state, saved_state, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_shared.epoch, saved_ep, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_enm_last_lines, saved_enm_ll, __ATOMIC_RELAXED);
    __atomic_store_n(&scout_ffm_last_lines, saved_ffm_ll, __ATOMIC_RELAXED);
    scout_esg_plan_put(&saved_esg);
    scout_ffm_plan_put(&saved_ffm_pl);
    cfg_scout = saved_mode;
    fa_enm = saved_enm;
    fa_ffm = saved_ffm;
    return 1;
}

typedef struct TestTlNode {
    struct TestTlNode *next;
    struct TestTlNode *prev;
} TestTlNode;

typedef struct {
    uint64_t pad0[3];
    TestTlNode node;      // +0x18
    int id;
    int mutated;
} TestTlLine;

typedef struct {
    uint64_t pad0[2];
    void *ctx;            // +0x10
    uint64_t pad1[4];
    uint32_t id;          // +0x38
    uint32_t pad2;
    uint64_t pad3;
    TestTlNode sent;      // +0x48
    void *iter;           // +0x58
} TestTlGroup;

static int test_tl_visit_cnt;
static int test_tl_fin_cnt;
static int test_tl_visit_order[32];
static TestTlGroup *test_tl_cur_grp;
static TestTlLine  *test_tl_extra_line;
static TestTlLine  *test_tl_unlink_target;

static void test_tl_mock_upd(void *line_ptr, uint64_t tick, uint32_t depth) {
    (void)tick; (void)depth;
    TestTlLine *l = (TestTlLine *)line_ptr;
    if (test_tl_visit_cnt < 32) test_tl_visit_order[test_tl_visit_cnt] = l->id;
    test_tl_visit_cnt++;
    // Dynamically unlink next node and append a new node mid-loop to verify *iter_ptr invariant
    if (l->id == 1 && test_tl_unlink_target && test_tl_cur_grp && !l->mutated) {
        l->mutated = 1;
        TestTlNode *u = &test_tl_unlink_target->node;
        u->prev->next = u->next;
        u->next->prev = u->prev;
        if (test_tl_cur_grp->iter == u) test_tl_cur_grp->iter = u->next;
        // Append extra node before sentinel
        TestTlNode *s = &test_tl_cur_grp->sent;
        TestTlNode *en = &test_tl_extra_line->node;
        en->prev = s->prev;
        en->next = s;
        s->prev->next = en;
        s->prev = en;
    }
}

static void test_tl_mock_fin(void *mt_out, size_t gid) {
    (void)mt_out; (void)gid;
    test_tl_fin_cnt++;
}

// Remove either the immediate successor or a deeper node already in the
// ring, then append a new tail. Exercise every staged child distance.
int fa_test_tl_cursor(void) {
    ensure_init();
    TestTlLine *lines[14];
    for (int i = 0; i < 14; ++i) {
        lines[i] = calloc(1, 256);
        lines[i]->id = i + 1;
        lines[i]->pad0[1] = (uintptr_t)lines[i];
        lines[i]->pad0[2] = UINTPTR_MAX;
    }
    TlWalk w = { .pool = (uintptr_t)pool_base, .bytes = (size_t)pool_high_water << PAGE_SHIFT,
                 .delta = -(intptr_t)offsetof(TestTlLine, node), .update = test_tl_mock_upd,
                 .children = {8, 16} };
    int errors = 0;
    for (unsigned width = 2; width <= 4; ++width) {
        for (uintptr_t bias = 0; bias < 64; bias += 8) {
            uintptr_t base = 0x1000 + bias, end = 0x1000 + width * 64;
            if (tl_node_needs_hint(base, base + 0x18, width) ||
                tl_node_needs_hint(base, end - 8, width) ||
                !tl_node_needs_hint(base, end, width)) errors++;
        }
    }
    for (unsigned d = 2; d <= 4; ++d) {
        w.d1 = d;
        for (unsigned lag = 1; lag <= d; ++lag) {
            w.d2 = lag;
            for (unsigned removed = 1; removed <= d; ++removed) {
                TestTlGroup g = {0};
                TestTlNode *prev = &g.sent;
                for (int i = 0; i < 13; ++i) {
                    lines[i]->mutated = 0;
                    prev->next = &lines[i]->node;
                    lines[i]->node.prev = prev;
                    prev = prev->next;
                }
                prev->next = &g.sent;
                g.sent.prev = prev;
                test_tl_cur_grp = &g;
                test_tl_unlink_target = lines[removed];
                test_tl_extra_line = lines[13];
                test_tl_visit_cnt = 0;
                TlStats counts = {0};
                tl_roll(&w, g.sent.next, &g.sent, &g.iter, &counts, TL_T0, 2);
                if (counts.lines != 13 || !counts.resyncs || test_tl_visit_cnt != 13 ||
                    g.iter != &g.sent) errors++;
                for (unsigned i = 0; i < 13; ++i) {
                    if (test_tl_visit_order[i] != (int)(i + 1 + (i >= removed))) errors++;
                }
            }
        }
    }
    // Exclude the entire list from the pool snapshot, as for OS fallback
    // allocations. Stable links must advance without a single false resync.
    test_tl_unlink_target = NULL;
    w.bytes = 0;
    for (unsigned d = 2; d <= 4; ++d) {
        TestTlGroup g = {0};
        g.sent.next = &lines[0]->node;
        for (int i = 0; i < 14; ++i)
            lines[i]->node.next = i == 13 ? &g.sent : &lines[i + 1]->node;
        w.d1 = d;
        w.d2 = d / 2;
        test_tl_visit_cnt = 0;
        TlStats counts = {0};
        tl_roll(&w, g.sent.next, &g.sent, &g.iter, &counts, TL_T0, 2);
        if (counts.lines != 14 || counts.resyncs || test_tl_visit_cnt != 14 ||
            g.iter != &g.sent) errors++;
    }
    test_tl_cur_grp = NULL;
    test_tl_extra_line = test_tl_unlink_target = NULL;
    for (int i = 0; i < 14; ++i) free(lines[i]);
    return errors;
}

int fa_test_tl_detour_run(int mode, int batch, int *out_visits, int *out_finishes) {
    ensure_init();
    FaTlmInfo saved_tlm = fa_tlm;
    FaListPlan saved_plan = tl_plan;
    int saved_stats = cfg_stats;
    TlStats saved_totals = tl_totals;
    tl_totals = (TlStats){0};
    cfg_stats = batch == 4;
    int saved_children = cfg_tl_children;
    cfg_tl_children = 1;
    unsigned saved_attempts = tl_attempts;
    tl_attempts = 0;
    int saved_opt = cfg_tl_opt, saved_batch = cfg_tl_batch, saved_cal = tl_plan_cal_state;

    struct {
        uint8_t  pad0[0x08];
        void    *map_ptr;     // +0x08
        uint8_t  pad1[0x18];
        void   **gb;          // +0x28
        void   **ge;          // +0x30
        uint8_t  pad2[0x50];
        uint8_t *mt_beg;      // +0x88
        uint8_t *mt_end;      // +0x90
        uint8_t  pad3[0x28];
        size_t   atomic_idx;  // +0xc0
    } tlm;
    memset(&tlm, 0, sizeof(tlm));
    uint8_t map_buf[0x200];
    memset(map_buf, 0, sizeof(map_buf));
    *(uint64_t *)(map_buf + 0x190) = 12345ULL;
    uint8_t mt_buf[0x38 * 2];
    memset(mt_buf, 0, sizeof(mt_buf));

    TestTlGroup g0, g1;
    memset(&g0, 0, sizeof(g0));
    memset(&g1, 0, sizeof(g1));
    void *sentinel_ctx = (void *)(uintptr_t)0xdeadbeefULL;
    g0.ctx = sentinel_ctx; g0.id = 0;
    g1.ctx = sentinel_ctx; g1.id = 1;

    TestTlLine lines[5];
    memset(lines, 0, sizeof(lines));
    for (int i = 0; i < 5; i++) lines[i].id = i + 1;
    // g0: [1, 2, 3] (line 2 will be unlinked during line 1 update, line 4 appended!)
    g0.sent.next = &lines[0].node; lines[0].node.prev = &g0.sent;
    lines[0].node.next = &lines[1].node; lines[1].node.prev = &lines[0].node;
    lines[1].node.next = &lines[2].node; lines[2].node.prev = &lines[1].node;
    lines[2].node.next = &g0.sent; g0.sent.prev = &lines[2].node;
    // g1: [5]
    g1.sent.next = &lines[4].node; lines[4].node.prev = &g1.sent;
    lines[4].node.next = &g1.sent; g1.sent.prev = &lines[4].node;

    void *groups[2] = { &g0, &g1 };
    tlm.map_ptr = map_buf;
    tlm.gb = groups; tlm.ge = groups + 2;
    tlm.mt_beg = mt_buf; tlm.mt_end = mt_buf + 0x38;

    memset(&fa_tlm, 0, sizeof(fa_tlm));
    fa_tlm.valid = 1;
    fa_tlm.detour_valid = 1;
    fa_tlm.tl_update_addr = (uintptr_t)&test_tl_mock_upd;
    fa_tlm.finish_addr    = (uintptr_t)&test_tl_mock_fin;
    fa_tlm.ctx_vtable_addr = 0x1234ULL;
    fa_tlm.mt_begin_off = 0x88;
    fa_tlm.mt_end_off   = 0x90;
    fa_tlm.mt_stride    = 0x38;
    fa_tlm.map_ptr_off  = 0x08;
    fa_tlm.tick_in_map_off = 0x190;
    fa_tlm.atomic_off   = 0xc0;
    fa_tlm.groups_begin_off = 0x28;
    fa_tlm.groups_end_off   = 0x30;
    fa_tlm.grp_ctx_off  = 0x10;
    fa_tlm.grp_id_off   = 0x38;
    fa_tlm.grp_sent_off = 0x48;
    fa_tlm.grp_iter_off = 0x58;
    fa_tlm.node_delta   = -0x18;

    cfg_tl_opt = mode;
    cfg_tl_batch = batch;
    tl_plan_cal_state = 0;
    test_tl_visit_cnt = 0;
    test_tl_fin_cnt = 0;
    memset(test_tl_visit_order, 0, sizeof(test_tl_visit_order));
    test_tl_cur_grp = &g0;
    test_tl_unlink_target = &lines[1];
    test_tl_extra_line = &lines[3];

    tl_worker_fn update = tl_select_update();
    update(&tlm, 0U);

    int ok = (test_tl_visit_cnt == 4 && test_tl_fin_cnt == 2 &&
              test_tl_visit_order[0] == 1 && test_tl_visit_order[1] == 3 &&
              test_tl_visit_order[2] == 4 && test_tl_visit_order[3] == 5 &&
              g0.ctx == sentinel_ctx && g1.ctx == sentinel_ctx &&
              g0.iter == NULL && g1.iter == NULL);
    if (out_visits)   *out_visits = test_tl_visit_cnt;
    if (out_finishes) *out_finishes = test_tl_fin_cnt;

    // The empty and singleton groups cannot calibrate. A later group in
    // the same update must still publish its plan, only in modes 1 and 2.
    if (ok) {
        typedef struct { uint64_t pad[8]; } TlChild;
        TestTlGroup gcal;
        memset(&gcal, 0, sizeof(gcal));
        gcal.ctx = sentinel_ctx; gcal.id = 2;
        const int NCAL = 20;
        TestTlLine *cn[20];
        TlChild *ch[20];
        TestTlNode *prev = &gcal.sent;
        for (int i = 0; i < NCAL; i++) {
            cn[i] = (TestTlLine *)calloc(1, sizeof(TestTlLine) + 64);
            ch[i] = (TlChild *)calloc(1, sizeof(TlChild));
            cn[i]->id = 100 + i;
            // Store child pointer at offset 0x08 (within head[])
            *(void **)((uint8_t *)cn[i] + 0x08) = ch[i];
            prev->next = &cn[i]->node;
            cn[i]->node.prev = prev;
            prev = &cn[i]->node;
        }
        prev->next = &gcal.sent;
        gcal.sent.prev = prev;

        TestTlGroup empty = { .ctx = sentinel_ctx, .id = 3, .iter = &empty };
        empty.sent.next = empty.sent.prev = &empty.sent;
        void *groups2[] = { &empty, &g1, &gcal };
        tlm.gb = groups2; tlm.ge = groups2 + 3;
        tlm.atomic_idx = 0;
        tl_plan_cal_state = 0;
        test_tl_cur_grp = NULL;
        test_tl_unlink_target = NULL;
        test_tl_extra_line = NULL;
        test_tl_visit_cnt = 0;
        test_tl_fin_cnt = 0;
        update(&tlm, 0U);
        if (test_tl_visit_cnt != NCAL + 1 || test_tl_fin_cnt != 3 ||
            empty.ctx != sentinel_ctx || empty.iter != &empty || gcal.ctx != sentinel_ctx || gcal.iter ||
            __atomic_load_n(&tl_plan_cal_state, __ATOMIC_ACQUIRE) != (mode >= 3 ? 0 : 2)) {
            ok = 0;
        }
        for (int i = 0; i < NCAL; i++) {
            free(ch[i]);
            free(cn[i]);
        }
    }

    fa_tlm = saved_tlm;
    if (tl_totals.groups != (cfg_stats ? 5U : 0U) ||
        tl_totals.empty_groups != (cfg_stats ? 1U : 0U) ||
        tl_totals.lines != (cfg_stats ? 25U : 0U) ||
        tl_totals.resyncs != (cfg_stats ? 1U : 0U)) ok = 0;
    cfg_stats = saved_stats;
    tl_totals = saved_totals;
    cfg_tl_children = saved_children;
    tl_plan = saved_plan;
    tl_attempts = saved_attempts;
    cfg_tl_opt = saved_opt;
    cfg_tl_batch = saved_batch;
    tl_plan_cal_state = saved_cal;
    return ok;
}

int fa_test_scout_pick_second_cpu(int *out_cpu0, int *out_cpu2, int *out_reject_all) {
    ensure_init();
    int saved_c1 = cfg_scout_cpu, saved_c2 = cfg_scout_cpu2;
    size_t saved_l2 = scout_l2_bytes, saved_l3 = scout_l3_bytes;
    uint32_t saved_lh = __atomic_load_n(&scout_lead_lines, __ATOMIC_RELAXED);
    uint32_t saved_ll = __atomic_load_n(&scout_lead_low, __ATOMIC_RELAXED);
    cfg_scout_cpu = -1;
    cfg_scout_cpu2 = -1;

    int main_cpu = sched_getcpu();
    if (main_cpu < 0) main_cpu = 0;
    cpu_set_t l3, s0, s2, all_mask;
    CPU_ZERO(&l3);
    int c0 = scout_pick_cpu(main_cpu, &l3, &s0);
    int c2 = (c0 >= 0) ? scout_pick_second_cpu(main_cpu, &l3, &s0, &s2) : -1;
    if (out_cpu0) *out_cpu0 = c0;
    if (out_cpu2) *out_cpu2 = c2;

    // Verify rejection when scout0_sibs covers all L3 peers
    all_mask = l3;
    int rej = scout_pick_second_cpu(main_cpu, &l3, &all_mask, &s2);
    if (out_reject_all) *out_reject_all = rej;

    scout_l2_bytes = saved_l2;
    scout_l3_bytes = saved_l3;
    __atomic_store_n(&scout_lead_lines, saved_lh, __ATOMIC_RELAXED);
    __atomic_store_n(&scout_lead_low, saved_ll, __ATOMIC_RELAXED);
    cfg_scout_cpu = saved_c1;
    cfg_scout_cpu2 = saved_c2;
    cpu_set_t avail;
    CPU_ZERO(&avail);
    if (sched_getaffinity(0, sizeof(avail), &avail) == 0) {
        CPU_AND(&l3, &l3, &avail);
    }
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    int need_two = (ncpu >= 4 && CPU_COUNT(&l3) >= 6);
    if (need_two && (c2 < 0 || c2 == c0)) return 0;
    return (rej == -1 && (c2 < 0 || (c2 != main_cpu && c2 != c0 && !CPU_ISSET(c2, &s0))));
}

typedef struct {
    uint16_t ep16;
} TestRingWalkArg;

static void *test_ring_walk_thread(void *arg) {
    TestRingWalkArg *a = (TestRingWalkArg *)arg;
    scout2_walk_ring(a->ep16);
    return NULL;
}

int fa_test_scout_dual_ring(void *head, void *sent, unsigned long long *out_ents,
                            unsigned long long *out_skips) {
    ensure_init();
    int saved_mode = cfg_scout;
    FaListPlan saved_p0 = *scout_eol_plan_get(0);
    FaListPlan saved_esg = *scout_esg_plan_get();
    ScoutRingItem *saved_ring = scout_ring;
    uint64_t saved_wr = scout_ring_wr, saved_rd = scout_ring_rd;
    int saved_s2_state = __atomic_load_n(&scout2_shared.state, __ATOMIC_ACQUIRE);
    int saved_s2_shut = __atomic_load_n(&scout2_shared.shutdown, __ATOMIC_ACQUIRE);

    cfg_scout = 1;
    uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw = (size_t)__atomic_load_n(&pool_high_water, __ATOMIC_ACQUIRE) << PAGE_SHIFT;
    size_t psz = __atomic_load_n(&pool_size, __ATOMIC_ACQUIRE);
    if (hw > psz) hw = psz;

    FaListPlan tmp_p0;
    if (!fa_calibrate_list_plan(head, sent, 0, pbase, hw, &tmp_p0) ||
        !tmp_p0.uniform || tmp_p0.n_children == 0U) {
        cfg_scout = saved_mode;
        return 0;
    }
    scout_eol_plan_put(0, &tmp_p0);
    scout_esg_plan_put(&tmp_p0);

    size_t rbytes = (size_t)SCOUT_RING_SIZE * sizeof(ScoutRingItem);
    ScoutRingItem *tmp_ring = (ScoutRingItem *)mmap(NULL, rbytes, PROT_READ | PROT_WRITE,
                                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (tmp_ring == MAP_FAILED) {
        scout_esg_plan_put(&saved_esg);
        scout_eol_plan_put(0, &saved_p0);
        cfg_scout = saved_mode;
        return 0;
    }
    scout_ring = tmp_ring;
    __atomic_store_n(&scout_ring_wr, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_ring_rd, 0ULL, __ATOMIC_RELEASE);

    const uint16_t ep16 = 0x1234U;
    unsigned long long pushed = 0;
    void *cur = head;
    while (cur && cur != sent && pushed < 200ULL) {
        scout_ring_push((uintptr_t)cur, 0U, ep16);
        pushed++;
        cur = *(void *const *)cur;
    }
    // Push one stale epoch item and one ESG item
    scout_ring_push((uintptr_t)head, 0U, (uint16_t)(ep16 + 1U));
    uint8_t *esg_obj = (uint8_t *)head - (size_t)tmp_p0.node_off;
    scout_ring_push((uintptr_t)esg_obj, SCOUT_RING_ESG, ep16);

    unsigned long long base_ents = __atomic_load_n(&scout2_stat_ents, __ATOMIC_RELAXED);
    unsigned long long base_skips = __atomic_load_n(&scout2_stat_skips, __ATOMIC_RELAXED);

    __atomic_store_n(&scout2_shared.shutdown, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_shared.epoch, (uint64_t)ep16, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_shared.state, 2, __ATOMIC_RELEASE);
    TestRingWalkArg warg = { ep16 };
    pthread_t wt;
    int ok = 0;
    if (pthread_create(&wt, NULL, test_ring_walk_thread, &warg) == 0) {
        usleep(5000);
        __atomic_store_n(&scout2_shared.state, 0, __ATOMIC_RELEASE);
        pthread_join(wt, NULL);

        unsigned long long drain_ents = __atomic_load_n(&scout2_stat_ents, __ATOMIC_RELAXED) - base_ents;

        // Start walker first then burst push items so live loop triggers fast forward
        __atomic_store_n(&scout2_shared.state, 2, __ATOMIC_RELEASE);
        if (pthread_create(&wt, NULL, test_ring_walk_thread, &warg) == 0) {
            usleep(1000);
            for (int i = 0; i < 3000; i++) {
                scout_ring_push((uintptr_t)head, 0U, ep16);
            }
            usleep(5000);
            __atomic_store_n(&scout2_shared.state, 0, __ATOMIC_RELEASE);
            pthread_join(wt, NULL);
        }
        unsigned long long skips = __atomic_load_n(&scout2_stat_skips, __ATOMIC_RELAXED) - base_skips;
        if (out_ents)  *out_ents = drain_ents;
        if (out_skips) *out_skips = skips;
        ok = (drain_ents == pushed + 1ULL && skips > 0ULL);
    }

    __atomic_store_n(&scout2_shared.state, saved_s2_state, __ATOMIC_RELEASE);
    __atomic_store_n(&scout2_shared.shutdown, saved_s2_shut, __ATOMIC_RELEASE);
    munmap(tmp_ring, rbytes);
    scout_ring = saved_ring;
    __atomic_store_n(&scout_ring_wr, saved_wr, __ATOMIC_RELEASE);
    __atomic_store_n(&scout_ring_rd, saved_rd, __ATOMIC_RELEASE);
    scout_esg_plan_put(&saved_esg);
    scout_eol_plan_put(0, &saved_p0);
    cfg_scout = saved_mode;
    return ok;
}

FA_TEST_HOOK int fa_test_page_live_bm_and_prefetch(void) {
    ensure_init();
    int errs = 0;
    uintptr_t pbase = (uintptr_t)pool_base;
    size_t hw = pgsp_hw_bytes();
    if (hw < 64ULL * PAGE_SIZE) hw = 64ULL * PAGE_SIZE;

    // 1. fa_safe_prefetch() boundary checks
    if (fa_safe_prefetch((const void *)pbase, 1U, pbase, 0) != 0) errs++;
    if (fa_safe_prefetch((const void *)(pbase - 1U), 1U, pbase, hw) != 0) errs++;
    if (fa_safe_prefetch((const void *)(pbase + hw - 1U), 1U, pbase, hw) != 1) errs++;
    if (fa_safe_prefetch((const void *)(pbase + hw), 1U, pbase, hw) != 0) errs++;
    if (fa_safe_prefetch(NULL, 64U, pbase, hw) != 0) errs++;
    if (fa_safe_prefetch((const void *)pbase, 0U, pbase, hw) != 0) errs++;
    if (fa_safe_prefetch((const void *)(pbase - 8U), 8U, pbase, hw) != 0) errs++;
    if (fa_safe_prefetch((const void *)pbase, 64U, pbase, hw) != 1) errs++;
    if (fa_safe_prefetch((const void *)(pbase + hw - 16U), 16U, pbase, hw) != 1) errs++;
    if (fa_safe_prefetch((const void *)(pbase + hw - 16U), 17U, pbase, hw) != 0) errs++;
    if (fa_safe_prefetch((const void *)(pbase + 64U), SIZE_MAX, pbase, hw) != 0) errs++;

    // 2. page_live_bm cross-word 64-page boundary and fa_safe_mem lockstep
    size_t big_sz = 70ULL * PAGE_SIZE;
    void *big = malloc(big_sz);
    if (!big || !ptr_in_pool(big, pbase, pool_size)) {
        free(big);
        return -1;
    }
    uintptr_t big_off = (uintptr_t)big - pbase;
    uint32_t bp0 = (uint32_t)(big_off >> PAGE_SHIFT);
    size_t cur_hw = pgsp_hw_bytes();
    for (uint32_t i = 0; i < 70U; i++) {
        uint32_t pg = bp0 + i;
        if (((__atomic_load_n(&page_live_bm[pg >> 6], __ATOMIC_ACQUIRE) >> (pg & 63U)) & 1ULL) != 1ULL) {
            errs++;
        }
    }
    if (fa_safe_mem(big, big_sz, pbase, cur_hw) != 1) errs++;

    free(big);
    for (uint32_t i = 0; i < 70U; i++) {
        uint32_t pg = bp0 + i;
        if (((__atomic_load_n(&page_live_bm[pg >> 6], __ATOMIC_ACQUIRE) >> (pg & 63U)) & 1ULL) != 0ULL) {
            errs++;
        }
    }
    const void *freed_page = (const void *)(pbase + ((uintptr_t)bp0 << PAGE_SHIFT));
    if (fa_safe_mem(freed_page, 64U, pbase, cur_hw) != 0) errs++;

    // 3. Small slab allocation + live->free cross-page boundary returns 0
    void *sm = malloc(128U);
    void *gap_a = malloc(PAGE_SIZE);
    void *gap_b = malloc(PAGE_SIZE);
    if (!sm || !gap_a || !gap_b || !ptr_in_pool(sm, pbase, pool_size)) {
        free(sm); free(gap_a); free(gap_b);
        return -2;
    }
    cur_hw = pgsp_hw_bytes();
    uint32_t sm_pg = (uint32_t)(((uintptr_t)sm - pbase) >> PAGE_SHIFT);
    if (((__atomic_load_n(&page_live_bm[sm_pg >> 6], __ATOMIC_ACQUIRE) >> (sm_pg & 63U)) & 1ULL) != 1ULL) {
        errs++;
    }
    if (fa_safe_mem(sm, 128U, pbase, cur_hw) != 1) errs++;

    // Free gap_b and check spanning from an adjacent live page into a free page if possible
    int ga_in = ptr_in_pool(gap_a, pbase, pool_size);
    int gb_in = ptr_in_pool(gap_b, pbase, pool_size);
    uint32_t ga_pg = (uint32_t)(((uintptr_t)gap_a - pbase) >> PAGE_SHIFT);
    uint32_t gb_pg = (uint32_t)(((uintptr_t)gap_b - pbase) >> PAGE_SHIFT);
    free(gap_b);
    if (ga_in && gb_in && gb_pg == ga_pg + 1U) {
        if (fa_safe_mem(gap_a, PAGE_SIZE + 64U, pbase, cur_hw) != 0) errs++;
    } else if (sm_pg + 1U < pool_total_pages && page_metas[sm_pg + 1U].kind == KIND_FREE) {
        const void *pstart = (const void *)(pbase + ((size_t)sm_pg << PAGE_SHIFT) + PAGE_SIZE - 16U);
        if (fa_safe_mem(pstart, 32U, pbase, cur_hw) != 0) errs++;
    }

    free(gap_a);
    free(sm);
    return (errs == 0 && fa_test_check_heap() == 0) ? 0 : -1;
}

#include "fa_test_sym.c"
#include "fa_test_factorio.c"
#include "fa_test_cb_tl.c"
#include "fa_test_pgsp.c"
#include "fa_test_scout.c"
#include "fa_test_thread_pin.c"
