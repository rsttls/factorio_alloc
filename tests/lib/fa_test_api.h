// Introspection hooks exported by fa_testing.c
// Test programs define FA_TEST_HOOK as weak before including this header
#ifndef FA_TEST_API_H
#define FA_TEST_API_H

#include <stddef.h>
#include <stdint.h>

#ifndef FA_TEST_HOOK
#define FA_TEST_HOOK
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t pool_base;
    uint64_t pool_size;
    uint64_t pool_total_pages;
    uint64_t pool_live_pages;
    uint64_t pool_high_water;
    uint64_t pool_is_1gb;
    uint64_t pool_huge_bytes;
    uint64_t meta_bump;
    uint64_t next_arena;
    uint64_t promotion_refusals;
    uint64_t empty_slabs;
    uint64_t empty_pages;
    uint64_t num_classes;
    uint64_t os_count;
    uint64_t os_used; // entries of the fallback table with freed ones
    uint64_t os_cap;
    uint64_t quarantined_slices;
    uint64_t live_blocks; // includes blocks in the cache of a running worker thread
} FaTestInfo;

FA_TEST_HOOK int  fa_test_check_heap(void);
FA_TEST_HOOK int  fa_test_check_heap_after_fork(void);
FA_TEST_HOOK int  fa_test_arena_of(const void *p);
FA_TEST_HOOK int  fa_test_arena_dedicated(int aid);
FA_TEST_HOOK int  fa_test_slab_pages(const void *p);
FA_TEST_HOOK int  fa_test_class_slots(uint32_t *out, int max);
FA_TEST_HOOK void fa_test_info(FaTestInfo *out);
FA_TEST_HOOK size_t fa_test_prologue_len(const uint8_t *code, size_t max_len);
FA_TEST_HOOK int fa_test_note_build_id(const uint8_t *notes, size_t len, uint8_t out[20]);
FA_TEST_HOOK int fa_test_build_fingerprint(const uint8_t bid[20], int valid, uint8_t sample);
FA_TEST_HOOK size_t fa_test_decode_insn_len(const uint8_t *code, size_t max_len);
FA_TEST_HOOK int    fa_test_decode_cbm(const uint8_t *code, size_t len, uint32_t *out_fields7);
FA_TEST_HOOK int    fa_test_decode_cbm_fin(const uint8_t *code, size_t len, uintptr_t finish_addr, uint32_t *out_fields7);
FA_TEST_HOOK int    fa_test_decode_goocb(const uint8_t *code, size_t len, int32_t delta, uint32_t *out_fields3);
FA_TEST_HOOK int    fa_test_install_detour(uintptr_t target, size_t func_len, void *hook);
FA_TEST_HOOK int32_t fa_test_cb_decode_thunk(const uint8_t *fn);
FA_TEST_HOOK int32_t fa_test_cb_decode_thunk_target(const uint8_t *fn, uintptr_t *out_target);
FA_TEST_HOOK int    fa_test_cb_vt_stress(void);
FA_TEST_HOOK size_t fa_test_remap_2m(uintptr_t start, uintptr_t end, int prot);
FA_TEST_HOOK int    fa_test_exe_segments(uintptr_t *out_x_start, uintptr_t *out_x_end);
FA_TEST_HOOK int    fa_test_unwrap_check(uintptr_t pc);
FA_TEST_HOOK int32_t fa_test_unwrap_decode_buf(const uint8_t *buf, size_t len, size_t pc_off);
FA_TEST_HOOK int    fa_test_sort_errors(uint32_t n);
FA_TEST_HOOK int    fa_test_sym_errors(void);

typedef struct {
    uint8_t len;
    uint8_t op_class;
    uint8_t op;
    uint8_t has_modrm;
    uint8_t has_sib;
    uint8_t sib_scale;
    uint8_t sib_index;
    uint8_t sib_base;
    int8_t  mem_base;
    uint8_t is_rip_rel;
    uint8_t has_disp;
    uint8_t has_imm;
    uint8_t is_branch;
    uint8_t is_ret;
    int32_t disp;
    int64_t imm;
} FaTestInsn;

FA_TEST_HOOK int    fa_test_decode_insn(const uint8_t *code, size_t max_len, FaTestInsn *out);
FA_TEST_HOOK int    fa_test_prologue_internal_target(const uint8_t *code, size_t n, size_t func_len);
FA_TEST_HOOK int    fa_test_cb_vt_collision_stress(void);
FA_TEST_HOOK int    fa_test_cb_lookup_null_vt(void);
FA_TEST_HOOK int    fa_test_cb_write_gate(void);
FA_TEST_HOOK int    fa_test_cb_detour_run(int mode, int writes, int batch, int d1, int d2, int d3,
                                          int n_items, int n_workers,
                                          int *out_visits, int *out_finishes, int *out_errors);
FA_TEST_HOOK int    fa_test_cb_ins_try(void *b, uint64_t tick, int mode, const uint8_t cmp_op[6]);
FA_TEST_HOOK int    fa_test_cb_ins_batch_run(int cb_mode, int ins_mode, int n_items, int n_workers,
                                             int *out_native, int *out_errs,
                                             uint64_t *out_checked, uint64_t *out_mismatches);
FA_TEST_HOOK void    fa_test_set_surface_tag(uint8_t tag);
FA_TEST_HOOK uint8_t fa_test_get_surface_tag(void);
FA_TEST_HOOK uint32_t fa_test_page_of(const void *p);
FA_TEST_HOOK uint32_t fa_test_zone1_start_page(void);
FA_TEST_HOOK void     fa_test_mark_arena_churn(int aid);
FA_TEST_HOOK void     fa_test_setup_fake_eol(uint32_t list_count, uint32_t entry_stride, uint32_t count_off);
FA_TEST_HOOK void     fa_test_setup_fake_inv(uintptr_t fake_vptr);
FA_TEST_HOOK void     fa_test_repack_on_eol(void *arr);
FA_TEST_HOOK int      fa_test_parse_eol_symbol(const char *mangled, uint32_t *out_cnt, int *out_flag,
                                               uint64_t *out_hot_lo, uint64_t *out_hot_hi);
FA_TEST_HOOK void     fa_test_scout_begin_eol(void *arr, void *iter);
FA_TEST_HOOK void     fa_test_scout_end_eol(void);
FA_TEST_HOOK int      fa_test_decode_eol(const uint8_t *code, size_t len, uint32_t *out_stride, uint32_t *out_cnt_off);
FA_TEST_HOOK int      fa_test_decode_inv_resize(const uint8_t *code, size_t len, uint32_t *out_fields5);
FA_TEST_HOOK int      fa_test_decode_new_call(const uint8_t *code, size_t len, uintptr_t base,
                                              uintptr_t znwm_addr, uintptr_t *out_ret_pc, uint32_t *out_size);
FA_TEST_HOOK void     fa_test_eol_trace_reset(void);
FA_TEST_HOOK uint32_t fa_test_eol_trace_run(void *sent, void **iter_ptr, void (*upd_fn)(void *), int mode, int diag);
FA_TEST_HOOK void     fa_test_eol_trace_bump_gen(void);
FA_TEST_HOOK int      fa_test_eol_trace_validate_off(uint64_t off, uint32_t span);
FA_TEST_HOOK void     fa_test_eol_trace_get_stats(uint64_t out[20]);
FA_TEST_HOOK int      fa_test_decode_eol_dyn(const uint8_t *belt_fn, size_t belt_len,
                                             const uint8_t *cont_fn, size_t cont_len,
                                             const uint8_t *craft_fn, size_t craft_len,
                                             uintptr_t craft_addr, uint32_t out_offs[7]);
FA_TEST_HOOK int      fa_test_eol_dyn_table(void);
FA_TEST_HOOK int      fa_test_decode_ins_state(const uint8_t *code, size_t len,
                                               uint32_t out7[7], uint8_t *out_fail_step);
FA_TEST_HOOK size_t   fa_test_eol_bridge_code(int kind, uintptr_t entry, uintptr_t exit, uintptr_t loop,
                                              uint8_t code[32]);
FA_TEST_HOOK uint32_t fa_test_eol_win_walk(int mode, void *sent, void **iter_ptr,
                                           void (*upd_fn)(void *));
FA_TEST_HOOK uint32_t fa_test_eol_pred_walk(void *sent, void **iter_ptr, void (*upd_fn)(void *));
FA_TEST_HOOK uint32_t fa_test_eol_pred_lab(void *sent, void **iter_ptr, uint8_t (*perf)(void *), uint64_t *lists);
FA_TEST_HOOK void     fa_test_eol_pred_counts(uint64_t *visits, uint64_t *synced);
// regs: position, tile and previous position, in 1/256 tiles except the tile
typedef struct { double pos[2]; int32_t regs[6]; uint8_t *cur; uint64_t idx; } FaSpcTestOut;
FA_TEST_HOOK int      fa_test_ac_spawn_run(const uint8_t *platform, uint8_t *chunk, const uint8_t *const *qualities,
                                           const void *(*next)(const void *),
                                           void (*offer)(const uint8_t *, uint8_t *, uint64_t));
FA_TEST_HOOK void     fa_test_ac_spawn_changed(void);
FA_TEST_HOOK int      fa_test_hub_counts(int mode, const uint8_t *entity, void *map, uint32_t external, uintptr_t get_inventory,
                                         const void *item_list,
                                         void (*native)(const uint8_t *, void *, uint32_t), void (*slots)(const uint8_t *, uint16_t, void *),
                                         uint32_t *(*subscript)(void *, const void *));
FA_TEST_HOOK int64_t  fa_test_ins_stacks_skip(const uint8_t *stack, int64_t left, const uint8_t **last, const uint8_t *inserter);
FA_TEST_HOOK void     fa_test_flow_fanout(int is_key3, int mode, uint8_t *fs, uint64_t tick,
                                          void (*prec_fn)(uint8_t *, uint64_t, const uint8_t *, const uint8_t *, const void *),
                                          void *emplace_fn, unsigned long *fast, unsigned long *fb,
                                          unsigned long *checks, unsigned long *mism);
FA_TEST_HOOK int      fa_test_poll_quad(int mode, uint8_t *node, const uint8_t *settings,
                                        void (*native_fn)(uint8_t *, const uint8_t *),
                                        unsigned long *checks, unsigned long *mism);
FA_TEST_HOOK void     fa_test_lab_slots_reset(void);
FA_TEST_HOOK int      fa_test_lab_slots_p1(int mode, uint8_t *lab,
                                           const uint8_t *ing_beg, const uint8_t *ing_end,
                                           double d_base,
                                           double (*native_p1)(uint8_t *, const uint8_t *, const uint8_t *, double, int *),
                                           unsigned long *checks, unsigned long *mism);
FA_TEST_HOOK int      fa_test_lab_slots_p2(int mode, uint8_t *lab,
                                           const uint8_t *ing_beg, const uint8_t *ing_end,
                                           double consume_amount,
                                           void (*native_p2)(uint8_t *, const uint8_t *, const uint8_t *, double),
                                           unsigned long *checks, unsigned long *mism);
FA_TEST_HOOK void     fa_test_lab_slots_stats(unsigned long out[15]);

FA_TEST_HOOK void     fa_test_tt_view_reset(void);
FA_TEST_HOOK void     fa_test_tt_view_prepare(void);
FA_TEST_HOOK void     fa_test_tt_view_finish(void);
FA_TEST_HOOK int      fa_test_tt_view_lookup(int mode, void *sentinel, void *head,
                                             uintptr_t *out_ents, size_t max_ents);
FA_TEST_HOOK void     fa_test_tt_view_stats(unsigned long out[16]);

FA_TEST_HOOK void     fa_test_tl_front_reset(void);
FA_TEST_HOOK uintptr_t fa_test_tl_front_eval(const uint8_t *src, const uint8_t *down,
                                              uint64_t tick, uint32_t depth,
                                              int do_prefetch, int record_stats);
FA_TEST_HOOK void     fa_test_tl_front_stats(unsigned long out[11]);
FA_TEST_HOOK int      fa_test_sp_chunks_run(uint8_t *cur, uint8_t *end, uint64_t idx, const uint8_t *frame,
                                            uint8_t *platform, uint16_t empty_tile, FaSpcTestOut *out);
FA_TEST_HOOK int      fa_test_decode_entity_pos(const uint8_t *code, size_t len,
                                                uint32_t *out_px, uint32_t *out_py, uint32_t *out_chk);
FA_TEST_HOOK int      fa_test_decode_unit_num_off(const uint8_t *code, size_t len, uint32_t *out_off);
FA_TEST_HOOK uint32_t fa_test_eol_sort_schedule(void *sent, uint32_t *calls);
FA_TEST_HOOK int      fa_test_eol_rank_reset(void);
FA_TEST_HOOK void     fa_test_eol_rank_add(uint64_t unit);
FA_TEST_HOOK void     fa_test_eol_load_note(const uint8_t *entity);
FA_TEST_HOOK int      fa_test_eol_sort_list(void *sent, int eol_idx, uint32_t node_off, int mode,
                                            uint32_t px_off, uint32_t py_off, uint32_t unit_num_off,
                                            uint32_t pickup_off, uint32_t drop_off,
                                            uint64_t *out_aborts, uint64_t *out_skips, uint64_t *out_already);
FA_TEST_HOOK int      fa_test_setup_phase_arena(uintptr_t loader_ret_pc, uintptr_t create_ret_pc,
                                                uint32_t req_size, int phase_flag);
FA_TEST_HOOK int      fa_test_arena_phase(int aid);
FA_TEST_HOOK uintptr_t fa_test_arena_caller_pc(int aid);
FA_TEST_HOOK uint32_t fa_test_decode_tl_new_sites(const uint8_t *code, size_t len, uintptr_t base,
                                                  uintptr_t znwm_addr, uintptr_t tl_ctor_addr,
                                                  uintptr_t *out_sites, uint32_t max_sites);
FA_TEST_HOOK int      fa_test_setup_tl_phase(const uintptr_t *sites, uint32_t count, int flag);
FA_TEST_HOOK void     fa_test_reset_tl_phase(void);
FA_TEST_HOOK uint16_t fa_test_slab_bias(const void *p);
#ifdef __cplusplus
}
#endif

#endif
