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
    uint64_t num_classes;
    uint64_t os_count;
    uint64_t quarantined_slices;
} FaTestInfo;

FA_TEST_HOOK int  fa_test_check_heap(void);
FA_TEST_HOOK int  fa_test_check_heap_after_fork(void);
FA_TEST_HOOK int  fa_test_arena_of(const void *p);
FA_TEST_HOOK int  fa_test_arena_dedicated(int aid);
FA_TEST_HOOK int  fa_test_class_slots(uint32_t *out, int max);
FA_TEST_HOOK void fa_test_info(FaTestInfo *out);
FA_TEST_HOOK size_t fa_test_prologue_len(const uint8_t *code, size_t max_len);
FA_TEST_HOOK size_t fa_test_decode_insn_len(const uint8_t *code, size_t max_len);
FA_TEST_HOOK int    fa_test_parse_eol_sym(const char *mangled, uint32_t *out_count, int *out_has_flag);
FA_TEST_HOOK int    fa_test_decode_cbm(const uint8_t *code, size_t len, uint32_t *out_fields7);
FA_TEST_HOOK int    fa_test_decode_cbm_fin(const uint8_t *code, size_t len, uintptr_t finish_addr, uint32_t *out_fields7);
FA_TEST_HOOK int    fa_test_decode_goocb(const uint8_t *code, size_t len, int32_t delta, uint32_t *out_fields3);
FA_TEST_HOOK int    fa_test_decode_tlm2x_full(const uint8_t *code, size_t len, uintptr_t base_addr,
                                              uintptr_t tl_upd_addr, uintptr_t finish_addr,
                                              uint32_t *out_fields12, int32_t *out_node_delta,
                                              uintptr_t *out_ctx_vt);
FA_TEST_HOOK int    fa_test_decode_enm(const uint8_t *code, size_t len, int is_v11,
                                       uint32_t *out_fields9, int *out_mode);
FA_TEST_HOOK int    fa_test_decode_enm_mem(const uint8_t *code, size_t len, int is_v11,
                                           uint32_t *out_mem4);
FA_TEST_HOOK int    fa_test_decode_ffm(const uint8_t *code, size_t len, uintptr_t base_addr,
                                       uint32_t *out_fields5, int *out_pre_claimed);
FA_TEST_HOOK int    fa_test_calibrate_list(const void *head, const void *sent,
                                           int allow_same_arena_zero_off,
                                           uint16_t *out_node_off, uint16_t *out_body,
                                           uint8_t *out_nch, uint16_t *out_ch_offs,
                                           uint8_t *out_ch_sub);
FA_TEST_HOOK int    fa_test_calibrate_list_ext(const void *head, const void *sent,
                                               int allow_same_arena_zero_off,
                                               uint16_t *out_node_off, uint16_t *out_body,
                                               uint8_t *out_nch, uint16_t *out_ch_offs,
                                               uint8_t *out_ch_sub, uint16_t *out_ch_sub_off);
FA_TEST_HOOK int    fa_test_calibrate_ptr_array(void *const *ptrs, size_t count,
                                                int allow_same_arena_zero_off,
                                                uint16_t *out_body, uint8_t *out_nch,
                                                uint16_t *out_ch_offs, uint8_t *out_ch_sub,
                                                uint8_t *out_ch_sub2);
FA_TEST_HOOK int    fa_test_install_trampoline(uintptr_t target, size_t func_len, void *hook, void **out_orig);
FA_TEST_HOOK int    fa_test_install_detour(uintptr_t target, size_t func_len, void *hook);
FA_TEST_HOOK int32_t fa_test_cb_decode_thunk(const uint8_t *fn);
FA_TEST_HOOK int32_t fa_test_cb_decode_thunk_target(const uint8_t *fn, uintptr_t *out_target);
FA_TEST_HOOK int    fa_test_cb_vt_stress(void);
FA_TEST_HOOK int    fa_test_scout_lifecycle(void);
FA_TEST_HOOK size_t fa_test_remap_2m(uintptr_t start, uintptr_t end, int prot);
FA_TEST_HOOK int    fa_test_pgsp_e2e(const char *path);
FA_TEST_HOOK int    fa_test_pgsp_walk_enm_ffm(void *enm_ptr, int enm_mode, void *ffm_ptr,
                                              uint32_t seg_off);
FA_TEST_HOOK int    fa_test_scout_walk_enm_ffm(void *enm_ptr, int enm_mode, void *ffm_ptr,
                                               uint32_t seg_off, unsigned long long *out_objs);
FA_TEST_HOOK int    fa_test_tl_detour_run(int mode, int batch, int *out_visits, int *out_finishes);
FA_TEST_HOOK int    fa_test_scout_pick_second_cpu(int *out_cpu0, int *out_cpu2, int *out_reject_all);
FA_TEST_HOOK int    fa_test_scout_dual_ring(void *head, void *sent, unsigned long long *out_ents,
                                            unsigned long long *out_skips);
FA_TEST_HOOK int    fa_test_sym_info(uint32_t *out_sym_count, char *out_bid, size_t bid_cap,
                                     uintptr_t *out_x_start, uintptr_t *out_x_end);
FA_TEST_HOOK int    fa_test_sym_lookup(uintptr_t pc, uint64_t *out_start, uint64_t *out_end,
                                       char *out_name, size_t cap);
FA_TEST_HOOK uint8_t fa_test_sym_classify(const char *mangled, uint32_t slot_size);
FA_TEST_HOOK uint8_t fa_test_sym_tier_classify(const char *mangled, int tier_level, int target_proc);
FA_TEST_HOOK void   fa_test_sym_format(const char *mangled, char *out, size_t cap);
FA_TEST_HOOK void   fa_test_sym_parse_build_id(const uint8_t *note, size_t sz, char *out_bid, size_t cap);
FA_TEST_HOOK int    fa_test_func_arena_ops(void);
FA_TEST_HOOK int    fa_test_tier_alloc_check(void);
FA_TEST_HOOK int    fa_test_surf_shard(void);
FA_TEST_HOOK int    fa_test_surf_shard_fork_check(void);
FA_TEST_HOOK int    fa_test_unwrap_check(uintptr_t pc);
FA_TEST_HOOK int32_t fa_test_unwrap_decode_buf(const uint8_t *buf, size_t len, size_t pc_off);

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
FA_TEST_HOOK int    fa_test_decode_eol(const uint8_t *code, size_t len, uint32_t *out_stride, uint32_t *out_cnt);
FA_TEST_HOOK int    fa_test_decode_tlm11(const uint8_t *tlm_code, size_t tlm_len,
                                         const uint8_t *st_code, size_t st_len,
                                         uint32_t *out_fields4);
FA_TEST_HOOK int    fa_test_decode_en_cat(const uint8_t *code, size_t len, uint32_t *out5);
FA_TEST_HOOK int    fa_test_decode_hbm(const uint8_t *code, size_t len, int is_v11,
                                       const uint8_t *grp_code, size_t grp_len,
                                       uint32_t *out5);
FA_TEST_HOOK int    fa_test_safe_mem(const void *p, size_t sz);
FA_TEST_HOOK int    fa_test_resolve_live_slot(const void *p, uint32_t max_inner_off,
                                              uint16_t *out_aid, void **out_base,
                                              uint32_t *out_ssz, uint32_t *out_inner);
FA_TEST_HOOK const void *fa_test_rb_tree_next(const void *node, const void *hdr, int max_steps);
FA_TEST_HOOK int    fa_test_calibrate_list_uniform(const void *head, const void *sent,
                                                   int allow_same_arena_zero_off,
                                                   int *out_uniform, uint16_t *out_node_off,
                                                   uint16_t *out_body, uint8_t *out_nch);
FA_TEST_HOOK int    fa_test_bm_retire_safety(void);
FA_TEST_HOOK int    fa_test_page_live_bm_and_prefetch(void);
FA_TEST_HOOK int    fa_test_cb_vt_collision_stress(void);
FA_TEST_HOOK int    fa_test_cb_lookup_null_vt(void);
FA_TEST_HOOK int    fa_test_cb_read_masks(void);
FA_TEST_HOOK int    fa_test_cb_write_mask(int requested, int supported, uint32_t state_off);
FA_TEST_HOOK int    fa_test_cb_detour_run(int mode, int profile, int writes, int batch, int d1, int d2, int d3,
                                          int n_items, int n_workers,
                                          int *out_visits, int *out_finishes, int *out_errors);
FA_TEST_HOOK int    fa_test_tl_detour_mt(int mode, int batch, int n_groups, int n_workers,
                                         int inject_corrupt_child,
                                         int *out_visits, int *out_finishes,
                                         int *out_cal_state, int *out_errors);
FA_TEST_HOOK int    fa_test_pgsp_loaded_entries(void);
FA_TEST_HOOK int    fa_test_pgsp_header_sizes(size_t *out_hdr_sz, size_t *out_ent_sz,
                                              uint32_t *out_magic, uint32_t *out_ver);
FA_TEST_HOOK int    fa_test_pgsp_setup_bad_entries(void);
FA_TEST_HOOK int    fa_test_pgsp_tight(void);
FA_TEST_HOOK int    fa_test_pgsp_replay_full(const char *path);
FA_TEST_HOOK int    fa_test_pgsp_bfs_3hop(void);
FA_TEST_HOOK int    fa_test_pgsp_enm_ffm_and_retire(void);
FA_TEST_HOOK int    fa_test_pgsp_pipeline(int mode);
FA_TEST_HOOK int    fa_test_pgsp_clock(void);
FA_TEST_HOOK int    fa_test_pgsp_sampling(void);
FA_TEST_HOOK int    fa_test_pgsp_hardening(void);
FA_TEST_HOOK int    fa_test_pgsp_chunk_morton(void);
FA_TEST_HOOK int    fa_test_pgsp_priority_and_zones(void);
FA_TEST_HOOK void   fa_test_pgsp_zones(uint32_t *out_z1, uint32_t *out_z2);
FA_TEST_HOOK int    fa_test_pgsp_enm11_cat_and_hbm(void);
FA_TEST_HOOK int    fa_test_scout_walk_eol_full(void);
FA_TEST_HOOK int    fa_test_scout_pacing_and_ema(void);
FA_TEST_HOOK int    fa_test_scout_threads_and_dispatch(int thr, int cycles, int *out_s2_started);
FA_TEST_HOOK int    fa_test_scout_start_for_fork(int *out_s1, int *out_s2);
FA_TEST_HOOK int    fa_test_scout_check_after_fork(void);
FA_TEST_HOOK int    fa_test_scout_stop_after_fork(void);
FA_TEST_HOOK int    fa_test_scout2_epoch_exit(void);
FA_TEST_HOOK int    fa_test_scout_hardening(void);
FA_TEST_HOOK int    fa_test_pin_topology(void);
FA_TEST_HOOK int    fa_test_pin_with_scout(void);
FA_TEST_HOOK int    fa_test_pin_start_for_fork(void);
FA_TEST_HOOK int    fa_test_pin_check_after_fork(void);
FA_TEST_HOOK int    fa_test_pin_stop_after_fork(void);
FA_TEST_HOOK int    fa_test_pin_hardening(void);
FA_TEST_HOOK int    fa_test_scout_autotune(void);
FA_TEST_HOOK int    fa_test_scout_enm11_cat(void);

#ifdef __cplusplus
}
#endif

#endif
