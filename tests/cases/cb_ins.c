// Tests for FA_CB_INS (InserterControlBehavior single-eval shortcut)
#include "common.h"

enum {
    CB_CMP_GT = 1,
    CB_CMP_LT = 2,
    CB_CMP_EQ = 3,
    CB_CMP_GE = 4,
    CB_CMP_LE = 5,
    CB_CMP_NE = 6
};

static uint32_t rng_state = 0x20261226U;
static uint32_t xrnd(void) {
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static int ref_eval_cmp(uint8_t op, int32_t a, int32_t b) {
    switch (op) {
    case CB_CMP_GT: return a > b;
    case CB_CMP_LT: return a < b;
    case CB_CMP_EQ: return a == b;
    case CB_CMP_GE: return a >= b;
    case CB_CMP_LE: return a <= b;
    case CB_CMP_NE: return a != b;
    default: return -1;
    }
}

static void test_cb_ins_random_exact(void) {
    static const uint8_t cmp_op[6] = {
        CB_CMP_GT, CB_CMP_LT, CB_CMP_EQ, CB_CMP_GE, CB_CMP_LE, CB_CMP_NE
    };
    const uint64_t ticks[4] = { 0ULL, 1ULL, 100ULL, UINT64_MAX };
    int v1_ok = 0, ext_ok = 0;

    for (int i = 0; i < 50000; i++) {
        uint8_t b[576], ref[576], net[512];
        memset(b, 0, sizeof(b));
        memset(net, 0, sizeof(net));

        uint64_t tick = ticks[xrnd() & 3U];
        int use_grn = (xrnd() & 3U) == 0U;
        b[0x11] = 1U;
        b[0x1b8] = 1U;
        if (!use_grn) {
            b[0x29] = 1U;
            uintptr_t dummy = (uintptr_t)(b + 16);
            memcpy(b + 0xa0, &dummy, 8);
            uintptr_t np = (uintptr_t)net;
            memcpy(b + 0xb8, &np, 8);
        } else {
            b[0x2a] = 1U;
            uintptr_t dummy = (uintptr_t)(b + 16);
            memcpy(b + 0x128, &dummy, 8);
            uintptr_t np = (uintptr_t)net;
            memcpy(b + 0x140, &np, 8);
        }

        net[0x28] = (uint8_t)(xrnd() & 1U);
        uint64_t last = tick - (uint64_t)(xrnd() % 5U);
        memcpy(b + 0x160, &last, 8);
        b[0x1d9] = (uint8_t)(xrnd() & 1U);
        b[0x1d8] = (uint8_t)(xrnd() & 1U);

        uint32_t vlen = xrnd() % 33U;
        uint8_t *sigs = net + 128;
        int32_t target_val = 0;
        uint32_t target_sig = (xrnd() % (vlen + 4U)) + 1U;
        uint8_t target_q = (uint8_t)(xrnd() & 3U);
        uint32_t target_key = (target_sig << 8) | target_q;
        for (uint32_t j = 0; j < vlen; j++) {
            uint32_t k = ((j + 1U) << 8) | target_q;
            int32_t v = (int32_t)xrnd();
            memcpy(sigs + j * 8, &k, 4);
            memcpy(sigs + j * 8 + 4, &v, 4);
            if (k == target_key) target_val = v;
        }
        uint8_t *endp = sigs + vlen * 8U;
        if (vlen == 0U && (xrnd() & 1U)) {
            sigs = NULL;
            endp = NULL;
        }
        memcpy(net + 0x10, &sigs, 8);
        memcpy(net + 0x18, &endp, 8);

        memcpy(b + 0x1bc, &target_sig, 4);
        b[0x1c0] = target_q;
        uint8_t cidx = (uint8_t)(xrnd() % 6U);
        b[0x1c4] = cidx;
        int32_t rhs = (int32_t)xrnd();
        memcpy(b + 0x1cc, &rhs, 4);

        int refresh = (net[0x28] != 0U) || (last == tick) || (last == tick - 1ULL) || (b[0x1d9] != 0U);
        int c = refresh ? ref_eval_cmp(cmp_op[cidx], target_val, rhs) : (int)b[0x1d8];
        b[0x1f9] = (uint8_t)(1 + c);

        // Build expected state
        memcpy(ref, b, 576);
        if (refresh) {
            ref[0x1d8] = (uint8_t)c;
            ref[0x1d9] = 0U;
        }

        // Test ext (mode 3)
        uint8_t b3[576];
        memcpy(b3, b, 576);
        int r3 = fa_test_cb_ins_try(b3, tick, 3, cmp_op);
        CHECK(r3 == 1 && memcmp(b3, ref, 568) == 0,
              "cb_ins ext exact i=%d vlen=%u cmp=%u grn=%d", i, vlen, cidx, use_grn);
        if (r3) ext_ok++;

        // Test v1 (mode 1)
        uint8_t b1[576];
        memcpy(b1, b, 576);
        int exp_v1 = (!use_grn && (!refresh || (cidx == 0U && vlen <= 9U)));
        int r1 = fa_test_cb_ins_try(b1, tick, 1, cmp_op);
        CHECK(r1 == exp_v1, "cb_ins v1 eligibility i=%d got=%d exp=%d", i, r1, exp_v1);
        if (r1) {
            CHECK(memcmp(b1, ref, 568) == 0, "cb_ins v1 exact i=%d", i);
            v1_ok++;
        } else {
            CHECK(memcmp(b1, b, 568) == 0, "cb_ins v1 untouched on reject i=%d", i);
        }

        // Invert state -> must reject BEFORE any write
        uint8_t bi[576];
        memcpy(bi, b, 576);
        bi[0x1f9] = (uint8_t)(3 - bi[0x1f9]);
        uint8_t bi_orig[576];
        memcpy(bi_orig, bi, 576);
        CHECK(fa_test_cb_ins_try(bi, tick, 1, cmp_op) == 0 && memcmp(bi, bi_orig, 568) == 0,
              "cb_ins v1 rejects transition cleanly i=%d", i);
        CHECK(fa_test_cb_ins_try(bi, tick, 3, cmp_op) == 0 && memcmp(bi, bi_orig, 568) == 0,
              "cb_ins ext rejects transition cleanly i=%d", i);
    }

    CHECK(v1_ok > 5000 && ext_ok == 50000, "cb_ins coverage v1=%d ext=%d", v1_ok, ext_ok);
}

static void test_cb_ins_guards(void) {
    static const uint8_t cmp_op[6] = {
        CB_CMP_GT, CB_CMP_LT, CB_CMP_EQ, CB_CMP_GE, CB_CMP_LE, CB_CMP_NE
    };
    uint8_t base[576], net[192], buf[576];
    memset(base, 0, sizeof(base));
    memset(net, 0, sizeof(net));
    base[0x11] = 1U;
    base[0x1b8] = 1U;
    base[0x29] = 1U;
    uintptr_t dummy = (uintptr_t)(base + 16);
    memcpy(base + 0xa0, &dummy, 8);
    uintptr_t np = (uintptr_t)net;
    memcpy(base + 0xb8, &np, 8);
    net[0x28] = 1U;
    uint32_t sig = 1U;
    memcpy(base + 0x1bc, &sig, 4);
    base[0x1d8] = 0U;
    base[0x1f9] = 1U;

    // Baseline passes both
    memcpy(buf, base, 576);
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 1, cmp_op) == 1, "cb_ins base v1 passes");
    memcpy(buf, base, 576);
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 3, cmp_op) == 1, "cb_ins base ext passes");

    // Each guard must reject
    static const size_t nz_guards[] = { 0x1f8, 0x20c, 0x20d, 0x20e, 0x228, 0x1c8 };
    for (size_t i = 0; i < sizeof(nz_guards) / sizeof(nz_guards[0]); i++) {
        memcpy(buf, base, 576);
        buf[nz_guards[i]] = 1U;
        CHECK(fa_test_cb_ins_try(buf, 100ULL, 1, cmp_op) == 0, "cb_ins v1 guard 0x%zx", nz_guards[i]);
        if (nz_guards[i] != 0x228) {
            CHECK(fa_test_cb_ins_try(buf, 100ULL, 3, cmp_op) == 0, "cb_ins ext guard 0x%zx", nz_guards[i]);
        }
    }
    // Factorio 2.1 default: both b[0x29] and b[0x2a] set to 1 with only red net connected
    memcpy(buf, base, 576);
    buf[0x2a] = 1U;
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 1, cmp_op) == 1, "cb_ins v1 accepts default flags with red-only net");
    memcpy(buf, base, 576);
    buf[0x2a] = 1U;
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 3, cmp_op) == 1, "cb_ins ext accepts default flags with red-only net");
    // Dual connected networks: v1 rejects, ext sums (with 32-bit wrap)
    {
        uint8_t gnet[192], gsigs[16];
        memset(gnet, 0, sizeof(gnet));
        uint32_t k = 1U << 8;
        int32_t v = 5;
        memcpy(gsigs, &k, 4);
        memcpy(gsigs + 4, &v, 4);
        uint8_t *gptr = gsigs, *gend = gsigs + 8;
        memcpy(gnet + 0x10, &gptr, 8);
        memcpy(gnet + 0x18, &gend, 8);
        uintptr_t gnp = (uintptr_t)gnet;
        memcpy(buf, base, 576);
        buf[0x2a] = 1U;
        memcpy(buf + 0x140, &gnp, 8);
        buf[0x1f9] = 2U; // 5 > 0 -> c=1 -> state=2
        CHECK(fa_test_cb_ins_try(buf, 100ULL, 1, cmp_op) == 0, "cb_ins v1 rejects dual connected nets");
        CHECK(fa_test_cb_ins_try(buf, 100ULL, 3, cmp_op) == 1, "cb_ins ext handles dual connected nets");
    }
    // nocirc (b[0x1b8]==0): state 0 eligible, state 1 rejected
    memcpy(buf, base, 576);
    buf[0x1b8] = 0U;
    buf[0x1f9] = 0U;
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 1, cmp_op) == 0, "cb_ins v1 rejects nocirc");
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 3, cmp_op) == 1, "cb_ins ext accepts nocirc state 0");
    buf[0x1f9] = 1U;
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 3, cmp_op) == 0, "cb_ins ext rejects nocirc state 1");
    // stack-size (b[0x228]==1): quiet passes; active passes iff ent[0x219] == clamped
    {
        uint8_t ent[0x240];
        memset(ent, 0, sizeof(ent));
        ent[0x219] = 1U;
        uintptr_t ep = (uintptr_t)ent;
        memcpy(buf, base, 576);
        buf[0x228] = 1U;
        memcpy(buf + 0x8, &ep, 8);
        CHECK(fa_test_cb_ins_try(buf, 100ULL, 3, cmp_op) == 1, "cb_ins ext accepts active unchanged stk=1");
        ent[0x219] = 2U;
        CHECK(fa_test_cb_ins_try(buf, 100ULL, 3, cmp_op) == 0, "cb_ins ext rejects active changed stk");
        net[0x28] = 0U;
        CHECK(fa_test_cb_ins_try(buf, 100ULL, 3, cmp_op) == 1, "cb_ins ext accepts quiet stk");
        net[0x28] = 1U;
    }
    // quiet filter (b[0x20d]==1): quiet passes, active rejected
    memcpy(buf, base, 576);
    buf[0x20d] = 1U;
    net[0x28] = 0U;
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 3, cmp_op) == 1, "cb_ins ext accepts quiet filt");
    net[0x28] = 1U;
    // Special virtual signal (kind 2)
    memcpy(buf, base, 576);
    uint32_t vsig = 0x20001U;
    memcpy(buf + 0x1bc, &vsig, 4);
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 1, cmp_op) == 0, "cb_ins v1 rejects virtual signal");
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 3, cmp_op) == 0, "cb_ins ext rejects virtual signal");
    // Invalid cached bool when !refresh
    memcpy(buf, base, 576);
    net[0x28] = 0U;
    buf[0x1d8] = 2U;
    buf[0x1f9] = 3U;
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 1, cmp_op) == 0, "cb_ins v1 rejects bad bool");
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 3, cmp_op) == 0, "cb_ins ext rejects bad bool");
    net[0x28] = 1U;
    // Non-empty output vector
    memcpy(buf, base, 576);
    uint64_t one = 8ULL;
    memcpy(buf + 0x150, &one, 8);
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 1, cmp_op) == 0, "cb_ins v1 rejects out1 vec");
    CHECK(fa_test_cb_ins_try(buf, 100ULL, 3, cmp_op) == 0, "cb_ins ext rejects out1 vec");
}

static void test_cb_ins_batches(void) {
    int nat = 0, errs = 0;
    uint64_t checked = 0, mm = 0;
    const int n_items = 256;

    // Mode 0: all 256 go native
    CHECK(fa_test_cb_ins_batch_run(1, 0, n_items, 2, &nat, &errs, &checked, &mm) == 0 &&
          nat == n_items && errs == 0, "cb_ins batch mode 0 native=%d errs=%d", nat, errs);
    // Mode 1: v1 skips 2/5 (104/256)
    CHECK(fa_test_cb_ins_batch_run(1, 1, n_items, 2, &nat, &errs, &checked, &mm) == 0 &&
          nat < n_items && nat > 0 && errs == 0, "cb_ins batch mode 1 native=%d errs=%d", nat, errs);
    // Mode 2: diag + shadow runs all native, zero mismatches
    CHECK(fa_test_cb_ins_batch_run(1, 2, n_items, 2, &nat, &errs, &checked, &mm) == 0 &&
          nat == n_items && errs == 0 && checked > 100 && mm == 0,
          "cb_ins batch mode 2 checked=%lu mm=%lu errs=%d",
          (unsigned long)checked, (unsigned long)mm, errs);
    // Mode 3 & 4: ext skips 3/5 (154/256)
    CHECK(fa_test_cb_ins_batch_run(1, 3, n_items, 2, &nat, &errs, &checked, &mm) == 0 &&
          nat < n_items && errs == 0, "cb_ins batch mode 3 native=%d errs=%d", nat, errs);
    CHECK(fa_test_cb_ins_batch_run(2, 4, n_items, 2, &nat, &errs, &checked, &mm) == 0 &&
          nat < n_items && errs == 0, "cb_ins batch mode 4 native=%d errs=%d", nat, errs);
}

int main(void) {
    if (!has_test_hooks()) {
        printf("cb_ins: needs an FA_TESTING build, skipping\n");
        return test_finish("cb_ins");
    }
    test_cb_ins_random_exact();
    test_cb_ins_guards();
    test_cb_ins_batches();
    heap_check("end");
    return test_finish("cb_ins");
}
