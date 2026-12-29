#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uintptr_t upd_addr;
    size_t    upd_len;
    uintptr_t asm_use_addr;
    size_t    asm_use_len;
    uintptr_t fur_use_addr;
    size_t    fur_use_len;
    uintptr_t try_prod_addr;
    size_t    try_prod_len;
    uintptr_t es_extract_addr;
    size_t    es_extract_len;
    uintptr_t chunk_pollute_addr;
    uintptr_t anim_addr;
    uintptr_t speed_addr;
    uintptr_t vptr_asm;
    uintptr_t vptr_fur;
    uintptr_t vptr_silo;
    uintptr_t elec_es_vtable;
    uintptr_t recipe_vec_addr;
    uint32_t  entity_word_off;
    uint32_t  proto_off;
    uint32_t  entity_deleted_off;
    uint8_t   entity_deleted_mask;
    uint32_t  map_off;
    uint32_t  qual_off;
    uint32_t  unit_num_off;
    uint32_t  chunk_off;
    uint32_t  entity_mirror_src_off;
    uint32_t  es_off;
    uint32_t  bonus_off;
    uint32_t  eff_cons_off;
    uint32_t  eff_spd_off;
    uint32_t  eff_prod_off;
    uint32_t  eff_poll_off;
    uint32_t  prog_off;
    uint32_t  drop_target_off;
    uint32_t  cm_flags_off;
    uint32_t  sleep_reason_off;
    uint32_t  recipe_id_off;
    uint32_t  recipe_qual_off;
    uint32_t  products_fin_off;
    uint32_t  cached_prod_off;
    uint32_t  anim_tick_off;
    uint32_t  map_tick_off;
    uint32_t  proto_entity_id_off;
    uint32_t  proto_eq_flag_off;
    uint32_t  proto_energy_off;
    uint32_t  proto_speed_off;
    uint32_t  proto_health_prod_off;
    uint32_t  proto_sq_vec_off;
    uint32_t  proto_eq_vec_off;
    uint32_t  recipe_is_param_off;
    uint32_t  recipe_id_field_off;
    uint32_t  recipe_energy_off;
    uint32_t  recipe_emiss_mul_off;
    uint32_t  recipe_prod_cap_off;
    uint32_t  recipe_fluid_prod_off;
    uint32_t  recipe_item_ing_off;
    uint32_t  es_owner_ptr_off;
    uint32_t  es_type_off;
    uint32_t  es_owner_off;
    uint32_t  es_emiss_off;
    uint32_t  es_energy_off;
    uint32_t  chunk_surf_off;
    uint32_t  chunk_poll_off;
    uint32_t  surf_poll_off;
    double    bonus_eps;
    uint8_t   valid;
    uint8_t   build_id_ok;
    uint8_t   fail_step;
} FaCraftMidInfo;

typedef int (*ic_fn)(const FaCraftMidInfo *, uint8_t *, int, int, uint8_t *, uint8_t *, double[6]);
typedef uint32_t (*walk_fn)(const FaCraftMidInfo *, int, int, void *, void **, void (*)(void *), uint64_t[8]);

typedef struct { void *next; void *prev; } Node;

static int g_es_calls = 0;
static int g_anim_calls = 0;
static int g_orig_calls = 0;
static double g_last_cost = 0.0;
static double g_last_poll_mul = 0.0;
static double g_last_anim_spd = 0.0;
static uint32_t g_last_eid = 0;
static uint32_t g_last_allow = 0;

static void put_u16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static void put_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put_i32(uint8_t *p, int32_t v)  { memcpy(p, &v, 4); }
static void put_u64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static void put_ptr(uint8_t *p, const void *v) { uintptr_t a = (uintptr_t)v; memcpy(p, &a, 8); }
static void put_f32(uint8_t *p, float v)    { memcpy(p, &v, 4); }
static void put_f64(uint8_t *p, double v)   { memcpy(p, &v, 8); }

static uint32_t get_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static double   get_f64(const uint8_t *p) { double v;   memcpy(&v, p, 8); return v; }
static uint64_t f64_bits(double v) { uint64_t b; memcpy(&b, &v, 8); return b; }

static double fake_es_extract(void *es, double cost, void *chunk,
                              uint32_t entity_id, double poll_mul, uint32_t allow_poll) {
    g_es_calls++;
    g_last_cost = cost;
    g_last_poll_mul = poll_mul;
    g_last_eid = entity_id;
    g_last_allow = allow_poll;
    uint8_t *e = (uint8_t *)es;
    double buf = get_f64(e + 0x20);
    double diff = buf - cost;
    double new_buf = (diff > 0.0) ? diff : 0.0;
    double ext = (diff < 0.0) ? buf : cost;
    put_f64(e + 0x20, new_buf);
    if (allow_poll && ext > 0.0) {
        uint8_t *ch = (uint8_t *)chunk;
        uint8_t *sf = NULL; memcpy(&sf, ch + 0x1440, 8);
        uint16_t sel = 0; memcpy(&sel, sf + 0x884, 2);
        float em = 0.0f; memcpy(&em, e + 0x14, 4);
        if (sel != 0 && em != 0.0f) {
            double cp = get_f64(ch + 0x14a8);
            double amt = ((double)em * ext) * poll_mul;
            double np = cp + amt;
            put_f64(ch + 0x14a8, np > 0.0 ? np : 0.0);
        }
    }
    return ext;
}

static void fake_anim(void *m, double speed) {
    g_anim_calls++;
    g_last_anim_spd = speed;
    uint8_t *e = (uint8_t *)m;
    uint8_t *map = NULL; memcpy(&map, e + 0x78, 8);
    uint64_t tick = 0; memcpy(&tick, map + 0x190, 8);
    put_u64(e + 0x2a8, tick);
    e[0x28a] |= 0x08U;
}

static uint8_t *g_rvec_storage[4];
static uint8_t *g_rvec_obj[3];
static double g_sq_arr[4] = { 1.0, 1.3, 1.6, 2.0 };
static double g_eq_arr[4] = { 1.0, 0.9, 0.8, 0.7 };
static uint8_t g_proto[0x1500];
static uint8_t g_rec1[0x400];
static uint8_t g_map[0x200];
static uint8_t g_surf[0x900];
static uint8_t g_chunk[0x1500];
static uintptr_t g_vt_asm[0x1400 / 8];
static uintptr_t g_vt_fur[0x1400 / 8];
static uintptr_t g_vt_es[0x100 / 8];

static void fake_orig_upd(void *m) {
    g_orig_calls++;
    uint8_t *e = (uint8_t *)m;
    uint8_t *es = NULL; memcpy(&es, e + 0x1f0, 8);
    uint8_t *p = NULL; memcpy(&p, e + 0x48, 8);
    uint8_t q = e[0x91];
    int32_t ec = 0, esp = 0, ep = 0, epo = 0, cp = 0;
    memcpy(&ec, e + 0x218, 4); memcpy(&esp, e + 0x21c, 4);
    memcpy(&ep, e + 0x220, 4); memcpy(&epo, e + 0x224, 4);
    memcpy(&cp, e + 0x294, 4);
    double pe = get_f64(p + 0x710);
    if (p[0x70b] == 1) pe *= g_eq_arr[q];
    double cost = ((double)ec / 10000.0 + 1.0) * pe;
    double ps = get_f64(p + 0x718) * g_sq_arr[q];
    double spd = ((double)esp / 10000.0 + 1.0) * ps;
    double step = spd / 60.0;
    uint16_t rid = 0; memcpy(&rid, e + 0x28c, 2);
    uint8_t *rec = g_rvec_storage[rid];
    double r_em = get_f64(rec + 0x280);
    double pm = ((double)epo / 10000.0 + 1.0) * r_em;
    uint16_t eid = 0; memcpy(&eid, p + 0x1c8, 2);
    uint8_t *ch = NULL; memcpy(&ch, e + 0xc8, 8);
    fake_es_extract(es, cost, ch, eid, pm, 1U);
    fake_anim(m, spd);
    int64_t sum = (int64_t)ep + (int64_t)cp;
    if (sum > INT32_MAX) sum = INT32_MAX;
    if (sum < INT32_MIN) sum = INT32_MIN;
    int32_t pts = (int32_t)sum;
    if (pts < 0) pts = 0;
    int32_t cap = 0; memcpy(&cap, rec + 0x288, 4);
    if (pts > cap) pts = cap;
    double rate = (double)pts / 10000.0;
    put_f64(e + 0x248, get_f64(e + 0x248) + step);
    put_f64(e + 0x1f8, (rate * step) + get_f64(e + 0x1f8));
    uint32_t w = get_u32(e + 0x14);
    w = (w & ~4U) | (((uint32_t)e[0xd0] & 1U) << 2);
    put_u32(e + 0x14, w);
}

static void init_info(FaCraftMidInfo *info) {
    memset(info, 0, sizeof(*info));
    info->es_extract_addr = (uintptr_t)&fake_es_extract;
    info->anim_addr = (uintptr_t)&fake_anim;
    info->vptr_asm = (uintptr_t)g_vt_asm;
    info->vptr_fur = (uintptr_t)g_vt_fur;
    info->elec_es_vtable = (uintptr_t)g_vt_es;
    info->recipe_vec_addr = (uintptr_t)g_rvec_obj;
    info->entity_word_off = 0x14;
    info->proto_off = 0x48;
    info->entity_deleted_off = 0x6e;
    info->entity_deleted_mask = 0x10;
    info->map_off = 0x78;
    info->qual_off = 0x91;
    info->unit_num_off = 0xa0;
    info->chunk_off = 0xc8;
    info->entity_mirror_src_off = 0xd0;
    info->es_off = 0x1f0;
    info->bonus_off = 0x1f8;
    info->eff_cons_off = 0x218;
    info->eff_spd_off = 0x21c;
    info->eff_prod_off = 0x220;
    info->eff_poll_off = 0x224;
    info->prog_off = 0x248;
    info->drop_target_off = 0x280;
    info->cm_flags_off = 0x28a;
    info->sleep_reason_off = 0x28b;
    info->recipe_id_off = 0x28c;
    info->recipe_qual_off = 0x28e;
    info->products_fin_off = 0x290;
    info->cached_prod_off = 0x294;
    info->anim_tick_off = 0x2a8;
    info->map_tick_off = 0x190;
    info->proto_entity_id_off = 0x1c8;
    info->proto_eq_flag_off = 0x70b;
    info->proto_energy_off = 0x710;
    info->proto_speed_off = 0x718;
    info->proto_health_prod_off = 0x13f8;
    info->proto_sq_vec_off = 0x1410;
    info->proto_eq_vec_off = 0x1450;
    info->recipe_is_param_off = 0x19a;
    info->recipe_id_field_off = 0x1c8;
    info->recipe_energy_off = 0x278;
    info->recipe_emiss_mul_off = 0x280;
    info->recipe_prod_cap_off = 0x288;
    info->recipe_fluid_prod_off = 0x384;
    info->recipe_item_ing_off = 0x390;
    info->es_owner_ptr_off = 0x08;
    info->es_type_off = 0x10;
    info->es_owner_off = 0x11;
    info->es_emiss_off = 0x14;
    info->es_energy_off = 0x20;
    info->chunk_surf_off = 0x1440;
    info->chunk_poll_off = 0x14a8;
    info->surf_poll_off = 0x884;
    info->bonus_eps = 1e-6;
    info->valid = 1;
    info->build_id_ok = 1;
}

static void init_fixture(uint8_t m[0x300], uint8_t es[0x40], int is_asm) {
    memset(g_proto, 0, sizeof(g_proto));
    memset(g_rec1, 0, sizeof(g_rec1));
    memset(g_map, 0, sizeof(g_map));
    memset(g_surf, 0, sizeof(g_surf));
    memset(g_chunk, 0, sizeof(g_chunk));
    memset(m, 0, 0x300);
    memset(es, 0, 0x40);

    g_vt_asm[0x12d8 / 8] = (uintptr_t)&fake_orig_upd;
    g_vt_fur[0x12d8 / 8] = (uintptr_t)&fake_orig_upd;
    g_rvec_storage[0] = NULL;
    g_rvec_storage[1] = g_rec1;
    g_rvec_obj[0] = (uint8_t *)g_rvec_storage;
    g_rvec_obj[1] = (uint8_t *)(g_rvec_storage + 2);
    g_rvec_obj[2] = (uint8_t *)(g_rvec_storage + 4);

    put_u64(g_map + 0x190, 12345ULL);
    put_u16(g_surf + 0x884, 1U);
    put_ptr(g_chunk + 0x1440, g_surf);
    put_f64(g_chunk + 0x14a8, 10.0);

    put_u16(g_proto + 0x1c8, 42U);
    g_proto[0x70b] = 1U;
    put_f64(g_proto + 0x710, 100.0);
    put_f64(g_proto + 0x718, 1.5);
    put_f32(g_proto + 0x13f8, 0.0f);
    put_ptr(g_proto + 0x1410, g_sq_arr);
    put_ptr(g_proto + 0x1418, g_sq_arr + 4);
    put_ptr(g_proto + 0x1450, g_eq_arr);
    put_ptr(g_proto + 0x1458, g_eq_arr + 4);

    g_rec1[0x19a] = 0U;
    put_u16(g_rec1 + 0x1c8, 1U);
    put_f64(g_rec1 + 0x278, 1.0);
    put_f64(g_rec1 + 0x280, 1.0);
    put_i32(g_rec1 + 0x288, 30000);
    put_u32(g_rec1 + 0x384, 0U);
    put_u16(g_rec1 + 0x390, 2U);

    put_ptr(es + 0x00, g_vt_es);
    put_ptr(es + 0x08, m);
    es[0x10] = 1U;
    es[0x11] = 1U;
    put_f32(es + 0x14, 2.0f);
    put_f64(es + 0x20, 500.0);

    put_ptr(m + 0x00, is_asm ? g_vt_asm : g_vt_fur);
    put_u32(m + 0x14, 0x12345678U);
    put_ptr(m + 0x48, g_proto);
    put_ptr(m + 0x78, g_map);
    m[0x91] = 1U;
    put_u64(m + 0xa0, 999ULL);
    put_ptr(m + 0xc8, g_chunk);
    m[0xd0] = 1U;
    put_ptr(m + 0x1f0, es);
    put_f64(m + 0x1f8, 0.2);
    put_i32(m + 0x218, 1000); // +10% consumption
    put_i32(m + 0x21c, 2000); // +20% speed
    put_i32(m + 0x220, 2500); // +25% prod
    put_i32(m + 0x224, 500);  // +5% poll
    put_f64(m + 0x248, 0.25); // progress
    put_u16(m + 0x28c, 1U);
    m[0x28e] = 3U; // distinct recipe quality
    put_i32(m + 0x294, 500);  // cached recipe prod bonus
}

int main(void) {
    ic_fn ic = (ic_fn)dlsym(RTLD_DEFAULT, "fa_test_craft_mid_inspect_commit");
    walk_fn wk = (walk_fn)dlsym(RTLD_DEFAULT, "fa_test_craft_mid_walk");
    assert(ic && wk);

    FaCraftMidInfo info;
    init_info(&info);
    uint8_t m[0x300], es[0x40];
    uint8_t acc = 0, rej = 0;
    double vals[6];

    // 1. Live hit & ABI check
    init_fixture(m, es, 1);
    g_es_calls = g_anim_calls = 0;
    assert(ic(&info, m, 0, 1, &acc, &rej, vals) == 1 && acc == 1 && rej == 0);
    assert(g_es_calls == 1 && g_anim_calls == 1 && g_last_eid == 42U && g_last_allow == 1U);
    assert((get_u32(m + 0x14) & ~4U) == (0x12345678U & ~4U));
    assert((get_u32(m + 0x14) & 4U) == 4U);

    // 2. Entity bit mirror 1->0
    init_fixture(m, es, 1);
    m[0xd0] = 0U;
    put_u32(m + 0x14, 0x00000005U);
    assert(ic(&info, m, 0, 1, &acc, &rej, vals) == 1);
    assert(get_u32(m + 0x14) == 0x00000001U);

    // 3. Rejections: deleted, dropTarget, param, start, ord_due, neg_bonus, bonus_due, health, overload, mixed, owner, qual, partial, finishing
    init_fixture(m, es, 1); m[0x6e] = 0x10; assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 1);
    init_fixture(m, es, 1); put_ptr(m + 0x280, g_chunk); assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 2);
    init_fixture(m, es, 1); g_rec1[0x19a] = 1; assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 4);
    init_fixture(m, es, 1); put_f64(m + 0x248, 0.0); assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 5);
    init_fixture(m, es, 1); put_f64(m + 0x248, 1.0); assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 6);
    init_fixture(m, es, 1); put_f64(m + 0x1f8, -1e-9); assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 7);
    init_fixture(m, es, 1); put_f64(m + 0x1f8, 1.0 - 1e-6); assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 8);
    init_fixture(m, es, 1); put_f32(g_proto + 0x13f8, 1.0f); assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 9);
    init_fixture(m, es, 1); m[0x28a] = 0x01; assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 10);
    init_fixture(m, es, 1); put_u32(g_rec1 + 0x384, 1U); assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 11);
    init_fixture(m, es, 1); put_ptr(es + 0x08, g_chunk); assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 12);
    init_fixture(m, es, 1); m[0x91] = 4U; assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 13);
    init_fixture(m, es, 1); put_f64(es + 0x20, 1.0); assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 15);
    init_fixture(m, es, 1); put_f64(m + 0x248, 0.99); assert(ic(&info, m, 0, 0, &acc, &rej, vals) == 0 && rej == 16);

    // 4. Rounding edge: R=1.0, P=nextafter(1.0, 0.0), step=2^-54 -> R-P > step, P+step rounds to 1.0
    init_fixture(m, es, 1);
    put_f64(g_rec1 + 0x278, 1.0);
    {
        uint64_t p_prev = 0x3fefffffffffffffULL;
        double p_val = 0.0;
        memcpy(&p_val, &p_prev, 8);
        put_f64(m + 0x248, p_val);
    }
    put_f64(g_proto + 0x718, 60.0 * 0x1p-54);
    m[0x91] = 0U;
    put_i32(m + 0x21c, 0);
    assert(ic(&info, m, 0, 1, &acc, &rej, vals) == 1);
    assert(f64_bits(get_f64(m + 0x248)) == f64_bits(1.0));

    // 5. Saturated int32 productivity overflow
    init_fixture(m, es, 1);
    put_i32(m + 0x220, INT32_MAX);
    put_i32(m + 0x294, 100);
    assert(ic(&info, m, 0, 1, &acc, &rej, vals) == 1);

    // 6. Quiet pollution skips poll_mul compute
    init_fixture(m, es, 1);
    put_u16(g_surf + 0x884, 0U);
    assert(ic(&info, m, 0, 1, &acc, &rej, vals) == 1 && g_last_poll_mul == 0.0);

    // 7. EOL walk: shadow & live for both Assembler and Furnace
    for (int cls = 0; cls < 2; cls++) {
        uint8_t m2[0x300], es2[0x40];
        init_fixture(m2, es2, cls == 0);
        Node sent;
        Node *n = (Node *)(m2 + 0xb8);
        n->next = &sent; n->prev = &sent;
        sent.next = n; sent.prev = n;
        void *iter = NULL;
        uint64_t cnt[8];

        // Shadow: visits==1, orig==1, acc==1, com==0, ver==1, mis==0, unv==0
        g_orig_calls = 0;
        assert(wk(&info, cls, 2, &sent, &iter, fake_orig_upd, cnt) == 1);
        assert(cnt[0] == 1 && cnt[1] == 1 && cnt[2] == 1 && cnt[3] == 0 &&
               cnt[4] == 1 && cnt[5] == 0 && cnt[6] == 0 && cnt[7] == 0);
        assert(g_orig_calls == 1);

        // Live: visits==1, orig==0, acc==1, com==1
        g_orig_calls = 0;
        assert(wk(&info, cls, 1, &sent, &iter, fake_orig_upd, cnt) == 1);
        assert(cnt[0] == 1 && cnt[1] == 0 && cnt[2] == 1 && cnt[3] == 1 && cnt[7] == 0);
        assert(g_orig_calls == 0);
    }

    printf("craft_mid: PASS\n");
    return 0;
}
