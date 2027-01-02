#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define FA_TEST_HOOK __attribute__((weak))
#include "fa_test_api.h"

enum {
    LAB_SIZE     = 0x200,
    OFF_DRAIN    = 0xe8,
    OFF_SD_BEG   = 0x108,
    OFF_SD_END   = 0x110,
    ING_STRIDE   = 0x18,
    STACK_STRIDE = 0x10
};

typedef struct {
    uint16_t id;
    uint8_t  pad0[14];
    uint16_t count;
    uint8_t  pad1[6];
} FakeIng;

typedef struct {
    uint16_t id;
    uint8_t  quality;
    uint8_t  pad[5];
    double   dur;
} FakeStack;

static inline uint64_t f64_bits(double v) {
    uint64_t b;
    memcpy(&b, &v, sizeof(b));
    return b;
}

static void init_lab(uint8_t lab[LAB_SIZE], double drain_pct, FakeStack *sd, size_t n_sd) {
    memset(lab, 0, LAB_SIZE);
    memcpy(lab + OFF_DRAIN, &drain_pct, sizeof(drain_pct));
    uintptr_t beg = (uintptr_t)sd;
    uintptr_t end = (uintptr_t)(sd + n_sd);
    memcpy(lab + OFF_SD_BEG, &beg, sizeof(beg));
    memcpy(lab + OFF_SD_END, &end, sizeof(end));
}

static double ref_p1(uint8_t *lab, const uint8_t *ing_beg, const uint8_t *ing_end,
                     double d_base, int *returned_early) {
    *returned_early = 0;
    double drain_pct;
    memcpy(&drain_pct, lab + OFF_DRAIN, sizeof(drain_pct));
    const FakeStack *sd_beg, *sd_end;
    memcpy(&sd_beg, lab + OFF_SD_BEG, sizeof(sd_beg));
    memcpy(&sd_end, lab + OFF_SD_END, sizeof(sd_end));
    double d_cur = d_base;
    for (const uint8_t *ip = ing_beg; ip < ing_end; ip += ING_STRIDE) {
        uint16_t id, cnt;
        memcpy(&id, ip, sizeof(id));
        memcpy(&cnt, ip + 0x10, sizeof(cnt));
        const FakeStack *found = NULL;
        for (const FakeStack *sp = sd_beg; sp < sd_end; sp++) {
            if (sp->id == id) {
                found = sp;
                break;
            }
        }
        if (!found) {
            *returned_early = 1;
            return 0.0;
        }
        double drain = (double)(uint32_t)cnt * drain_pct;
        double need = d_cur * drain;
        if (!(found->dur >= need)) {
            double lim = found->dur / drain;
            if (lim <= d_cur) d_cur = lim;
        }
    }
    return d_cur;
}

static void ref_p2(uint8_t *lab, const uint8_t *ing_beg, const uint8_t *ing_end,
                   double consume_amount) {
    double drain_pct;
    memcpy(&drain_pct, lab + OFF_DRAIN, sizeof(drain_pct));
    FakeStack *sd_beg, *sd_end;
    memcpy(&sd_beg, lab + OFF_SD_BEG, sizeof(sd_beg));
    memcpy(&sd_end, lab + OFF_SD_END, sizeof(sd_end));
    static const double thresh = -1e-6;
    for (const uint8_t *ip = ing_beg; ip < ing_end; ip += ING_STRIDE) {
        uint16_t id, cnt;
        memcpy(&id, ip, sizeof(id));
        memcpy(&cnt, ip + 0x10, sizeof(cnt));
        FakeStack *found = NULL;
        for (FakeStack *sp = sd_beg; sp < sd_end; sp++) {
            if (sp->id == id) {
                found = sp;
                break;
            }
        }
        assert(found != NULL);
        double drain = (double)(uint32_t)cnt * drain_pct;
        double delta = drain * consume_amount;
        double rem = found->dur - delta;
        found->dur = rem;
        if (rem < thresh) {
            found->dur += 1.0; // simulate refill
            found->quality = 99;
        }
    }
}

static double faulty_p1_wrong_d(uint8_t *lab, const uint8_t *ing_beg, const uint8_t *ing_end,
                                double d_base, int *returned_early) {
    (void)lab; (void)ing_beg; (void)ing_end;
    *returned_early = 0;
    return d_base * 0.5;
}

static double faulty_p1_early(uint8_t *lab, const uint8_t *ing_beg, const uint8_t *ing_end,
                              double d_base, int *returned_early) {
    (void)lab; (void)ing_beg; (void)ing_end; (void)d_base;
    *returned_early = 1;
    return 0.0;
}

static void faulty_p2_wrong_dur(uint8_t *lab, const uint8_t *ing_beg, const uint8_t *ing_end,
                                double consume_amount) {
    ref_p2(lab, ing_beg, ing_end, consume_amount);
    FakeStack *sd_beg;
    memcpy(&sd_beg, lab + OFF_SD_BEG, sizeof(sd_beg));
    sd_beg[0].dur += 0.125;
}

static void test_basic_layouts(void) {
    fa_test_lab_slots_reset();
    // 8M-ammo style: slots 0,1,2,3,5,6 in a 7-slot lab
    FakeIng ings[6] = {
        { .id = 10, .count = 1 },
        { .id = 20, .count = 2 },
        { .id = 30, .count = 1 },
        { .id = 40, .count = 3 },
        { .id = 50, .count = 1 },
        { .id = 60, .count = 4 },
    };
    FakeStack sd_live[7] = {
        { .id = 10, .quality = 0, .dur = 1.0 },
        { .id = 20, .quality = 0, .dur = 1.0 },
        { .id = 30, .quality = 0, .dur = 1.0 },
        { .id = 40, .quality = 0, .dur = 1.0 },
        { .id = 99, .quality = 0, .dur = 0.2 }, // unused slot 4
        { .id = 50, .quality = 0, .dur = 1.0 },
        { .id = 60, .quality = 0, .dur = 1.0 },
    };
    FakeStack sd_ref[7];
    memcpy(sd_ref, sd_live, sizeof(sd_live));
    uint8_t lab_live[LAB_SIZE], lab_ref[LAB_SIZE];
    init_lab(lab_live, 0.5, sd_live, 7);
    init_lab(lab_ref, 0.5, sd_ref, 7);

    double d_base = 0.05;
    int rc = fa_test_lab_slots_p1(1, lab_live, (const uint8_t *)ings, (const uint8_t *)(ings + 6),
                                  d_base, NULL, NULL, NULL);
    assert(rc == 1);

    unsigned long checks = 0, mism = 0;
    rc = fa_test_lab_slots_p1(2, lab_ref, (const uint8_t *)ings, (const uint8_t *)(ings + 6),
                              d_base, ref_p1, &checks, &mism);
    assert(rc == 1 && checks == 1 && mism == 0);

    rc = fa_test_lab_slots_p2(1, lab_live, (const uint8_t *)ings, (const uint8_t *)(ings + 6),
                              d_base, NULL, NULL, NULL);
    assert(rc == 1);
    rc = fa_test_lab_slots_p2(2, lab_ref, (const uint8_t *)ings, (const uint8_t *)(ings + 6),
                              d_base, ref_p2, &checks, &mism);
    assert(rc == 1 && checks == 1 && mism == 0);

    for (size_t j = 0; j < 7; j++) {
        assert(sd_live[j].id == sd_ref[j].id);
        assert(sd_live[j].quality == sd_ref[j].quality);
        assert(f64_bits(sd_live[j].dur) == f64_bits(sd_ref[j].dur));
    }

    unsigned long st[15];
    fa_test_lab_slots_stats(st);
    assert(st[14] == 1); // 1 cache build
    assert(st[12] >= 3); // subsequent hits in entry 0
}

static void test_first_match_and_duplicates(void) {
    fa_test_lab_slots_reset();
    // Duplicate itemID in stackData: must always pick FIRST match (slot 0)
    FakeIng ings[2] = { { .id = 10, .count = 1 }, { .id = 20, .count = 1 } };
    FakeStack sd[3] = {
        { .id = 10, .quality = 0, .dur = 1.0 },
        { .id = 20, .quality = 0, .dur = 1.0 },
        { .id = 10, .quality = 2, .dur = 5.0 },
    };
    uint8_t lab[LAB_SIZE];
    init_lab(lab, 1.0, sd, 3);
    assert(fa_test_lab_slots_p1(1, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 2),
                                0.25, NULL, NULL, NULL) == 1);
    assert(fa_test_lab_slots_p2(1, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 2),
                                0.25, NULL, NULL, NULL) == 1);
    assert(f64_bits(sd[0].dur) == f64_bits(0.75));
    assert(f64_bits(sd[1].dur) == f64_bits(0.75));
    assert(f64_bits(sd[2].dur) == f64_bits(5.0)); // untouched

    // Duplicate ingredient IDs: must fall back with zero writes
    FakeIng dup_ing[2] = { { .id = 10, .count = 1 }, { .id = 10, .count = 1 } };
    double orig0 = sd[0].dur;
    assert(fa_test_lab_slots_p1(1, lab, (const uint8_t *)dup_ing, (const uint8_t *)(dup_ing + 2),
                                0.1, NULL, NULL, NULL) == 0);
    assert(fa_test_lab_slots_p2(1, lab, (const uint8_t *)dup_ing, (const uint8_t *)(dup_ing + 2),
                                0.1, NULL, NULL, NULL) == 0);
    assert(f64_bits(sd[0].dur) == f64_bits(orig0));
}

static void test_atomicity_and_edges(void) {
    fa_test_lab_slots_reset();
    FakeIng ings[3] = {
        { .id = 1, .count = 1 },
        { .id = 2, .count = 1 },
        { .id = 3, .count = 1 },
    };
    FakeStack sd[3] = {
        { .id = 1, .quality = 0, .dur = 1.0 },
        { .id = 2, .quality = 0, .dur = 1.0 },
        { .id = 3, .quality = 0, .dur = 0.05 }, // will trigger refill on ing 2
    };
    uint8_t lab[LAB_SIZE];
    init_lab(lab, 1.0, sd, 3);
    assert(fa_test_lab_slots_p2(1, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 3),
                                0.1, NULL, NULL, NULL) == 0);
    assert(f64_bits(sd[0].dur) == f64_bits(1.0));
    assert(f64_bits(sd[1].dur) == f64_bits(1.0));
    assert(f64_bits(sd[2].dur) == f64_bits(0.05));

    // Exact -1e-6 threshold succeeds (use exact binary power 0.5 to avoid rounding 0.1)
    sd[2].dur = 0.5 - 1e-6;
    assert(fa_test_lab_slots_p2(1, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 3),
                                0.5, NULL, NULL, NULL) == 1);

    // NaN durability falls back cleanly
    sd[0].dur = NAN;
    assert(fa_test_lab_slots_p1(1, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 3),
                                0.1, NULL, NULL, NULL) == 0);
    assert(fa_test_lab_slots_p2(1, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 3),
                                0.1, NULL, NULL, NULL) == 0);

    // Missing pack falls back cleanly
    sd[0].dur = 1.0;
    sd[1].id = 777;
    assert(fa_test_lab_slots_p1(1, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 3),
                                0.1, NULL, NULL, NULL) == 0);

    // Oversized stackData (> 32) falls back cleanly
    FakeStack big[33];
    for (int i = 0; i < 33; i++) { big[i].id = (uint16_t)(i + 1); big[i].dur = 1.0; }
    init_lab(lab, 1.0, big, 33);
    assert(fa_test_lab_slots_p1(1, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 3),
                                0.1, NULL, NULL, NULL) == 0);
}

static void test_mru_and_shadow_mism(void) {
    fa_test_lab_slots_reset();
    FakeIng ings[2] = { { .id = 10, .count = 1 }, { .id = 20, .count = 1 } };
    uint8_t lab[LAB_SIZE];
    // Cycle 12 distinct stack layouts (> LS_CACHE_CAP=8)
    for (int k = 0; k < 12; k++) {
        FakeStack sd[4] = {
            { .id = (uint16_t)(100 + k), .dur = 1.0 },
            { .id = 10, .dur = 1.0 },
            { .id = (uint16_t)(200 + k), .dur = 1.0 },
            { .id = 20, .dur = 1.0 },
        };
        init_lab(lab, 1.0, sd, 4);
        assert(fa_test_lab_slots_p1(1, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 2),
                                    0.1, NULL, NULL, NULL) == 1);
    }
    unsigned long st[15];
    fa_test_lab_slots_stats(st);
    assert(st[14] == 12);

    // Faulty native callbacks trigger shadow mismatch detection
    FakeStack sd[2] = {
        { .id = 10, .quality = 0, .dur = 1.0 },
        { .id = 20, .quality = 0, .dur = 1.0 },
    };
    init_lab(lab, 1.0, sd, 2);
    unsigned long checks = 0, mism = 0;
    assert(fa_test_lab_slots_p1(2, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 2),
                                0.1, faulty_p1_wrong_d, &checks, &mism) == 1);
    assert(checks == 1 && mism == 1);
    assert(fa_test_lab_slots_p1(2, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 2),
                                0.1, faulty_p1_early, &checks, &mism) == 1);
    assert(checks == 1 && mism == 1);
    assert(fa_test_lab_slots_p2(2, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 2),
                                0.1, faulty_p2_wrong_dur, &checks, &mism) == 1);
    assert(checks == 1 && mism == 1);
}

static uint64_t rng_next(uint64_t *s) {
    uint64_t x = *s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static void test_fuzz_diff(void) {
    fa_test_lab_slots_reset();
    uint64_t rng = 0x123456789abcdef0ULL;
    for (int t = 0; t < 2000; t++) {
        size_t n_sd = 1 + (size_t)(rng_next(&rng) % 12);
        size_t n_ing = 1 + (size_t)(rng_next(&rng) % n_sd);
        if (n_ing > 8) n_ing = 8;
        FakeStack sd_live[12], sd_ref[12];
        FakeIng ings[8];
        for (size_t j = 0; j < n_sd; j++) {
            sd_live[j].id = (uint16_t)(1 + (rng_next(&rng) % 10));
            sd_live[j].quality = (uint8_t)(rng_next(&rng) % 5);
            sd_live[j].dur = (double)(rng_next(&rng) % 1000) / 500.0;
        }
        memcpy(sd_ref, sd_live, sizeof(sd_live));
        for (size_t i = 0; i < n_ing; i++) {
            ings[i].id = sd_live[rng_next(&rng) % n_sd].id;
            ings[i].count = (uint16_t)(1 + (rng_next(&rng) % 3));
        }
        double drain = 0.25 + (double)(rng_next(&rng) % 4) * 0.25;
        double d_base = (double)(rng_next(&rng) % 200) / 1000.0;
        uint8_t lab_live[LAB_SIZE], lab_ref[LAB_SIZE];
        init_lab(lab_live, drain, sd_live, n_sd);
        init_lab(lab_ref, drain, sd_ref, n_sd);

        unsigned long checks = 0, mism = 0;
        int rc1 = fa_test_lab_slots_p1(2, lab_ref, (const uint8_t *)ings,
                                       (const uint8_t *)(ings + n_ing), d_base,
                                       ref_p1, &checks, &mism);
        assert(mism == 0);
        int rc2 = fa_test_lab_slots_p1(1, lab_live, (const uint8_t *)ings,
                                       (const uint8_t *)(ings + n_ing), d_base,
                                       NULL, NULL, NULL);
        assert(rc1 == rc2);
        if (rc1) {
            int p2_sh = fa_test_lab_slots_p2(2, lab_ref, (const uint8_t *)ings,
                                             (const uint8_t *)(ings + n_ing), d_base,
                                             ref_p2, &checks, &mism);
            assert(mism == 0);
            int p2_lv = fa_test_lab_slots_p2(1, lab_live, (const uint8_t *)ings,
                                             (const uint8_t *)(ings + n_ing), d_base,
                                             NULL, NULL, NULL);
            assert(p2_sh == p2_lv);
            if (p2_lv) {
                for (size_t j = 0; j < n_sd; j++) {
                    assert(sd_live[j].id == sd_ref[j].id);
                    assert(sd_live[j].quality == sd_ref[j].quality);
                    assert(f64_bits(sd_live[j].dur) == f64_bits(sd_ref[j].dur));
                }
            }
        }
    }
}

static void *worker_fn(void *arg) {
    (void)arg;
    FakeIng ings[4] = { { .id = 1, .count = 1 }, { .id = 2, .count = 1 },
                        { .id = 3, .count = 1 }, { .id = 4, .count = 1 } };
    for (int i = 0; i < 200; i++) {
        FakeStack sd[4] = {
            { .id = 1, .dur = 2.0 }, { .id = 2, .dur = 2.0 },
            { .id = 3, .dur = 2.0 }, { .id = 4, .dur = 2.0 },
        };
        uint8_t lab[LAB_SIZE];
        init_lab(lab, 1.0, sd, 4);
        assert(fa_test_lab_slots_p1(1, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 4),
                                    0.1, NULL, NULL, NULL) == 1);
        assert(fa_test_lab_slots_p2(1, lab, (const uint8_t *)ings, (const uint8_t *)(ings + 4),
                                    0.1, NULL, NULL, NULL) == 1);
    }
    return NULL;
}

static void test_threads(void) {
    pthread_t th[4];
    for (int i = 0; i < 4; i++) assert(pthread_create(&th[i], NULL, worker_fn, NULL) == 0);
    for (int i = 0; i < 4; i++) assert(pthread_join(th[i], NULL) == 0);
}

int main(void) {
    assert(fa_test_lab_slots_reset != NULL);
    test_basic_layouts();
    test_first_match_and_duplicates();
    test_atomicity_and_edges();
    test_mru_and_shadow_mism();
    test_fuzz_diff();
    test_threads();
    puts("lab_slots ok");
    return 0;
}
