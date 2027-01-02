// FA_FLOW_FANOUT: single-lookup 8-precision FlowStatistics fanout matches
// eight independent native Precision::onNextTick calls across 3B (IDWithQuality)
// and 2B (ID) keys, sparse deltas, new insertions, reactivations, mismatched
// layouts, float-rounding edge cases, and interval rollovers.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define FA_TEST_HOOK __attribute__((weak))
#include "fa_test_api.h"

enum {
    NPREC       = 8,
    PREC_STRIDE = 0x80,
    ROW_SIZE    = 0x40,
    SAMPLE_POS  = 0x400,
    SAMPLE_NEG  = 0x418,
    PREC_IN_MAP = 0x08,
    PREC_OUT_MAP= 0x20,
    PREC_IN_LST = 0x50,
    PREC_OUT_LST= 0x60,
    PREC_STG_LST= 0x70,
    ROW_HOOK    = 0x08,
    ROW_CB_DATA = 0x18,
    ROW_CB_CAP  = 0x20,
    ROW_CB_HEAD = 0x24,
    ROW_CB_SIZE = 0x28,
    ROW_CB_MAX  = 0x2c,
    ROW_CUR     = 0x30,
    ROW_ZERO    = 0x38,
    ROW_INT     = 0x3c
};

typedef struct {
    _Alignas(128) uint8_t fs[0x460];
} FakeFS;

static int g_is_key3;

static uint16_t ld_u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t ld_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static double   ld_f64(const uint8_t *p) { double v;   memcpy(&v, p, 8); return v; }
static uintptr_t ld_ptr(const uint8_t *p) { uintptr_t v; memcpy(&v, p, 8); return v; }
static void st_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void st_f64(uint8_t *p, double v)   { memcpy(p, &v, 8); }
static void st_ptr(uint8_t *p, uintptr_t v){ memcpy(p, &v, 8); }

static uint32_t key_ord(const uint8_t *p, int is_k3) {
    return is_k3 ? (((uint32_t)ld_u16(p) << 8) | p[2]) : (uint32_t)ld_u16(p);
}

static void fail(const char *msg) {
    printf("FAIL flow_fanout: %s\n", msg);
    exit(1);
}

static void list_init(uint8_t *head) {
    st_ptr(head, (uintptr_t)head);
    st_ptr(head + 8, (uintptr_t)head);
}

static void list_push_back(uint8_t *head, uint8_t *row) {
    uintptr_t h = (uintptr_t)head;
    uintptr_t n = (uintptr_t)(row + ROW_HOOK);
    uintptr_t prev = ld_ptr(head + 8);
    st_ptr(row + ROW_HOOK, h);
    st_ptr(row + ROW_HOOK + 8, prev);
    st_ptr((uint8_t *)prev, n);
    st_ptr(head + 8, n);
}

static void list_unlink(uint8_t *row) {
    uintptr_t n = (uintptr_t)(row + ROW_HOOK);
    uintptr_t next = ld_ptr(row + ROW_HOOK);
    uintptr_t prev = ld_ptr(row + ROW_HOOK + 8);
    if (next == n) return;
    st_ptr((uint8_t *)prev, next);
    st_ptr((uint8_t *)next + 8, prev);
    st_ptr(row + ROW_HOOK, n);
    st_ptr(row + ROW_HOOK + 8, n);
}

// Rebase intrusive list pointers inside map after realloc.
static void fix_links_after_realloc(uint8_t *list_head, uint8_t *old_b, uint8_t *new_b, size_t n) {
    uintptr_t old_lo = (uintptr_t)old_b;
    uintptr_t old_hi = old_lo + n * ROW_SIZE;
    uintptr_t delta  = (uintptr_t)new_b - old_lo;
    if (!old_b || !delta) return;
    for (size_t i = 0; i < n; i++) {
        uint8_t *row = new_b + i * ROW_SIZE;
        uintptr_t old_hook = old_lo + i * ROW_SIZE + ROW_HOOK;
        uintptr_t next = ld_ptr(row + ROW_HOOK);
        uintptr_t prev = ld_ptr(row + ROW_HOOK + 8);
        if (next == old_hook) {
            st_ptr(row + ROW_HOOK, old_hook + delta);
            st_ptr(row + ROW_HOOK + 8, old_hook + delta);
        } else {
            if (next >= old_lo && next < old_hi) st_ptr(row + ROW_HOOK, next + delta);
            if (prev >= old_lo && prev < old_hi) st_ptr(row + ROW_HOOK + 8, prev + delta);
        }
    }
    uintptr_t hnext = ld_ptr(list_head);
    uintptr_t hprev = ld_ptr(list_head + 8);
    if (hnext >= old_lo && hnext < old_hi) st_ptr(list_head, hnext + delta);
    if (hprev >= old_lo && hprev < old_hi) st_ptr(list_head + 8, hprev + delta);
}

static uint8_t *ref_emplace_impl(uint8_t *map, const uint8_t *key_bytes, int is_k3, uint32_t interval) {
    uint8_t *b = (uint8_t *)ld_ptr(map);
    uint8_t *e = (uint8_t *)ld_ptr(map + 8);
    uint8_t *cap_end = (uint8_t *)ld_ptr(map + 16);
    size_t n = (size_t)(e - b) / ROW_SIZE;
    uint32_t ko = key_ord(key_bytes, is_k3);
    size_t i = 0;
    while (i < n && key_ord(b + i * ROW_SIZE, is_k3) < ko) i++;
    if (i < n && key_ord(b + i * ROW_SIZE, is_k3) == ko) return b + i * ROW_SIZE;

    // Need to insert at index i.
    size_t cap = (size_t)(cap_end - b) / ROW_SIZE;
    uint8_t *list_head = map + 0x48; // input map +0x08 -> +0x50, output map +0x20 -> +0x60 (diff=0x40)
    if ((((uintptr_t)map) & 0x7fU) == PREC_OUT_MAP) list_head = map + 0x40;
    // Actually compute list_head reliably from offset inside FakeFS:
    (void)list_head;
    if (n == cap) {
        size_t ncap = cap ? cap * 2 : 4;
        uint8_t *nb = calloc(ncap, ROW_SIZE);
        if (b && n) memcpy(nb, b, n * ROW_SIZE);
        uint8_t *lh = map + ((((uintptr_t)map) & 0x7fU) == PREC_IN_MAP ? 0x48U : 0x40U);
        // Caller-safe: fix links via offset check below (using known map_off in test)
        fix_links_after_realloc(lh, b, nb, n);
        free(b);
        b = nb;
        cap_end = b + ncap * ROW_SIZE;
        st_ptr(map, (uintptr_t)b);
        st_ptr(map + 16, (uintptr_t)cap_end);
    }
    if (i < n) {
        uint8_t *lh = map + ((((uintptr_t)map) & 0x7fU) == PREC_IN_MAP ? 0x48U : 0x40U);
        // Shift elements [i..n) right by 1 and update their intrusive links.
        for (size_t j = n; j > i; j--) {
            uint8_t *src = b + (j - 1) * ROW_SIZE;
            uint8_t *dst = b + j * ROW_SIZE;
            memcpy(dst, src, ROW_SIZE);
            uintptr_t sh = (uintptr_t)(src + ROW_HOOK);
            uintptr_t dh = (uintptr_t)(dst + ROW_HOOK);
            uintptr_t next = ld_ptr(dst + ROW_HOOK);
            uintptr_t prev = ld_ptr(dst + ROW_HOOK + 8);
            if (next == sh) {
                st_ptr(dst + ROW_HOOK, dh);
                st_ptr(dst + ROW_HOOK + 8, dh);
            } else {
                st_ptr((uint8_t *)prev, dh);
                st_ptr((uint8_t *)next + 8, dh);
            }
        }
        (void)lh;
    }
    uint8_t *row = b + i * ROW_SIZE;
    memset(row, 0, ROW_SIZE);
    memcpy(row, key_bytes, is_k3 ? 3 : 2);
    st_ptr(row + ROW_HOOK, (uintptr_t)(row + ROW_HOOK));
    st_ptr(row + ROW_HOOK + 8, (uintptr_t)(row + ROW_HOOK));
    st_u32(row + ROW_CB_MAX, 8);
    st_u32(row + ROW_INT, interval);
    st_ptr(map + 8, (uintptr_t)(b + (n + 1) * ROW_SIZE));
    return row;
}

static uint8_t *emp3_cb(uint8_t *map, uint8_t *hint, const uint8_t *key, uint32_t interval) {
    (void)hint;
    return ref_emplace_impl(map, key, 1, interval);
}

static uint8_t *emp2_cb(uint8_t *map, uint8_t *hint, uint32_t key_u16, uint32_t interval) {
    (void)hint;
    uint8_t kb[2];
    memcpy(kb, &key_u16, 2);
    return ref_emplace_impl(map, kb, 0, interval);
}

static void cb_push_back(uint8_t *row, float v) {
    float *data = (float *)ld_ptr(row + ROW_CB_DATA);
    uint32_t cap = ld_u32(row + ROW_CB_CAP);
    uint32_t head = ld_u32(row + ROW_CB_HEAD);
    uint32_t size = ld_u32(row + ROW_CB_SIZE);
    uint32_t max_sz = ld_u32(row + ROW_CB_MAX);
    if (max_sz == 0) max_sz = 8;
    if (size == max_sz) {
        head = (head + 1U) % cap;
        size--;
    }
    if (size == cap) {
        uint32_t ncap = cap ? cap * 2U : 4U;
        float *nd = calloc(ncap, sizeof(float));
        for (uint32_t i = 0; i < size; i++) nd[i] = data[(head + i) % cap];
        free(data);
        data = nd;
        cap = ncap;
        head = 0;
        st_ptr(row + ROW_CB_DATA, (uintptr_t)data);
        st_u32(row + ROW_CB_CAP, cap);
    }
    data[(head + size) % cap] = v;
    size++;
    st_u32(row + ROW_CB_HEAD, head);
    st_u32(row + ROW_CB_SIZE, size);
}

static void ref_rollover_list(uint8_t *list_head) {
    uintptr_t h = (uintptr_t)list_head;
    uintptr_t cur = ld_ptr(list_head);
    while (cur != h) {
        uintptr_t next = ld_ptr((uint8_t *)cur);
        uint8_t *row = (uint8_t *)(cur - ROW_HOOK);
        double d = ld_f64(row + ROW_CUR);
        if (d == 0.0) {
            if (ld_u32(row + ROW_CB_SIZE) == 0) {
                list_unlink(row);
                cur = next;
                continue;
            }
            uint32_t z = ld_u32(row + ROW_ZERO) + 1U;
            st_u32(row + ROW_ZERO, z);
            if (z > ld_u32(row + ROW_CB_MAX)) {
                list_unlink(row);
                cur = next;
                continue;
            }
        } else {
            st_u32(row + ROW_ZERO, 0);
        }
        cb_push_back(row, (float)d);
        st_f64(row + ROW_CUR, 0.0);
        cur = next;
    }
}

static void ref_prec_on_next_tick(uint8_t *prec, uint64_t tick, const uint8_t *pos_beg,
                                  const uint8_t *pos_end, const void *neg_map_v) {
    const uint8_t *neg_map = (const uint8_t *)neg_map_v;
    uint32_t interval = ld_u32(prec);
    for (const uint8_t *cur = pos_beg; cur < pos_end; cur += 16) {
        double d = ld_f64(cur + 8);
        if (!(d != 0.0)) continue;
        uint8_t *row = ref_emplace_impl(prec + PREC_IN_MAP, cur, g_is_key3, interval);
        double rd = (double)(float)d;
        st_f64(row + ROW_CUR, ld_f64(row + ROW_CUR) + rd);
        if (ld_ptr(row + ROW_HOOK) == (uintptr_t)(row + ROW_HOOK)) list_push_back(prec + PREC_IN_LST, row);
    }
    const uint8_t *nb = (const uint8_t *)ld_ptr(neg_map);
    const uint8_t *ne = (const uint8_t *)ld_ptr(neg_map + 8);
    for (const uint8_t *cur = nb; cur < ne; cur += 16) {
        double d = ld_f64(cur + 8);
        if (!(d != 0.0)) continue;
        uint8_t *row = ref_emplace_impl(prec + PREC_OUT_MAP, cur, g_is_key3, interval);
        double rd = (double)(float)d;
        st_f64(row + ROW_CUR, ld_f64(row + ROW_CUR) + rd);
        if (ld_ptr(row + ROW_HOOK) == (uintptr_t)(row + ROW_HOOK)) list_push_back(prec + PREC_OUT_LST, row);
    }
    if (interval == 0 || (tick % interval) == 0) {
        ref_rollover_list(prec + PREC_IN_LST);
        ref_rollover_list(prec + PREC_OUT_LST);
        ref_rollover_list(prec + PREC_STG_LST);
    }
}

static void fs_init(FakeFS *f, const uint32_t intervals[NPREC]) {
    memset(f, 0, sizeof(*f));
    for (int p = 0; p < NPREC; p++) {
        uint8_t *prec = f->fs + p * PREC_STRIDE;
        st_u32(prec, intervals[p]);
        list_init(prec + PREC_IN_LST);
        list_init(prec + PREC_OUT_LST);
        list_init(prec + PREC_STG_LST);
    }
}

static void fs_free_map(uint8_t *map) {
    uint8_t *b = (uint8_t *)ld_ptr(map);
    uint8_t *e = (uint8_t *)ld_ptr(map + 8);
    size_t n = (size_t)(e - b) / ROW_SIZE;
    for (size_t i = 0; i < n; i++) free((void *)ld_ptr(b + i * ROW_SIZE + ROW_CB_DATA));
    free(b);
}

static void fs_free(FakeFS *f) {
    for (int p = 0; p < NPREC; p++) {
        uint8_t *prec = f->fs + p * PREC_STRIDE;
        fs_free_map(prec + PREC_IN_MAP);
        fs_free_map(prec + PREC_OUT_MAP);
    }
    free((void *)ld_ptr(f->fs + SAMPLE_POS));
    free((void *)ld_ptr(f->fs + SAMPLE_NEG));
}

static void assert_same_fs(const FakeFS *a, const FakeFS *b, int is_k3, const char *ctx) {
    for (int p = 0; p < NPREC; p++) {
        for (int s = 0; s < 2; s++) {
            size_t moff = s ? PREC_OUT_MAP : PREC_IN_MAP;
            size_t loff = s ? PREC_OUT_LST : PREC_IN_LST;
            const uint8_t *ma = a->fs + p * PREC_STRIDE + moff;
            const uint8_t *mb = b->fs + p * PREC_STRIDE + moff;
            const uint8_t *ba = (const uint8_t *)ld_ptr(ma);
            const uint8_t *bb = (const uint8_t *)ld_ptr(mb);
            size_t na = (size_t)((const uint8_t *)ld_ptr(ma + 8) - ba) / ROW_SIZE;
            size_t nb = (size_t)((const uint8_t *)ld_ptr(mb + 8) - bb) / ROW_SIZE;
            if (na != nb) fail(ctx);
            for (size_t i = 0; i < na; i++) {
                const uint8_t *ra = ba + i * ROW_SIZE;
                const uint8_t *rb = bb + i * ROW_SIZE;
                if (memcmp(ra, rb, is_k3 ? 3 : 2) != 0) fail("key mismatch");
                if (memcmp(ra + ROW_CUR, rb + ROW_CUR, 8) != 0) fail("currentSample mismatch");
                if (ld_u32(ra + ROW_ZERO) != ld_u32(rb + ROW_ZERO)) fail("zeroCounter mismatch");
                uint32_t ca = ld_u32(ra + ROW_CB_CAP), cb = ld_u32(rb + ROW_CB_CAP);
                uint32_t ha = ld_u32(ra + ROW_CB_HEAD), hb = ld_u32(rb + ROW_CB_HEAD);
                uint32_t sa = ld_u32(ra + ROW_CB_SIZE), sb = ld_u32(rb + ROW_CB_SIZE);
                if (sa != sb) fail("cb size mismatch");
                const float *da = (const float *)ld_ptr(ra + ROW_CB_DATA);
                const float *db = (const float *)ld_ptr(rb + ROW_CB_DATA);
                for (uint32_t k = 0; k < sa; k++) {
                    if (memcmp(&da[(ha + k) % ca], &db[(hb + k) % cb], 4) != 0)
                        fail("cb history mismatch");
                }
                int la = ld_ptr(ra + ROW_HOOK) != (uintptr_t)(ra + ROW_HOOK);
                int lb = ld_ptr(rb + ROW_HOOK) != (uintptr_t)(rb + ROW_HOOK);
                if (la != lb) fail("link state mismatch");
            }
            // Also verify intrusive list count matches.
            size_t ca_l = 0, cb_l = 0;
            uintptr_t ha_l = (uintptr_t)(a->fs + p * PREC_STRIDE + loff);
            uintptr_t hb_l = (uintptr_t)(b->fs + p * PREC_STRIDE + loff);
            for (uintptr_t c = ld_ptr((const uint8_t *)ha_l); c != ha_l; c = ld_ptr((const uint8_t *)c)) ca_l++;
            for (uintptr_t c = ld_ptr((const uint8_t *)hb_l); c != hb_l; c = ld_ptr((const uint8_t *)c)) cb_l++;
            if (ca_l != cb_l) fail("list len mismatch");
        }
    }
}

static void set_samples(FakeFS *f, size_t off, const uint8_t *buf, size_t n) {
    uint8_t *old = (uint8_t *)ld_ptr(f->fs + off);
    free(old);
    uint8_t *nb = n ? malloc(n * 16) : NULL;
    if (n) memcpy(nb, buf, n * 16);
    st_ptr(f->fs + off, (uintptr_t)nb);
    st_ptr(f->fs + off + 8, (uintptr_t)(nb + n * 16));
    st_ptr(f->fs + off + 16, (uintptr_t)(nb + n * 16));
}

static void run_suite(int is_k3) {
    static const uint32_t intervals[NPREC] = { 1, 2, 3, 5, 7, 11, 13, 17 };
    FakeFS ref, got, shd;
    fs_init(&ref, intervals);
    fs_init(&got, intervals);
    fs_init(&shd, intervals);
    g_is_key3 = is_k3;

    // Craft sorted key universe with multi-quality entries sharing the same ID.
    uint8_t keys[16][4];
    int nkeys = 16;
    for (int i = 0; i < nkeys; i++) {
        memset(keys[i], 0, 4);
        if (is_k3) {
            uint16_t id = (uint16_t)(1 + i / 3);
            uint8_t q = (uint8_t)(i % 3);
            memcpy(keys[i], &id, 2);
            keys[i][2] = q;
        } else {
            uint16_t id = (uint16_t)(1 + i * 2);
            memcpy(keys[i], &id, 2);
        }
    }

    srand(is_k3 ? 42 : 99);
    for (uint64_t tick = 1; tick <= 80; tick++) {
        uint8_t pos[16 * 16], neg[16 * 16];
        size_t npos = 0, nneg = 0;
        for (int i = 0; i < nkeys; i++) {
            double d = (rand() % 3 == 0) ? 0.0 :
                       (rand() % 11 == 0) ? -0.0 :
                       (rand() % 7 == 0) ? (1e7 + 0.5) :
                       (double)(1 + rand() % 50) * (is_k3 ? 1.0 : 0.25);
            if (tick > 5 && rand() % 4 == 0) continue; // skip key to create sparse sample map
            memcpy(pos + npos * 16, keys[i], 4);
            st_f64(pos + npos * 16 + 8, d);
            npos++;
        }
        for (int i = 0; i < nkeys; i++) {
            if (rand() % 2 == 0) continue;
            double d = (rand() % 4 == 0) ? 0.0 : (double)(1 + rand() % 20) * 0.5;
            memcpy(neg + nneg * 16, keys[i], 4);
            st_f64(neg + nneg * 16 + 8, d);
            nneg++;
        }
        set_samples(&ref, SAMPLE_POS, pos, npos);
        set_samples(&ref, SAMPLE_NEG, neg, nneg);
        set_samples(&got, SAMPLE_POS, pos, npos);
        set_samples(&got, SAMPLE_NEG, neg, nneg);
        set_samples(&shd, SAMPLE_POS, pos, npos);
        set_samples(&shd, SAMPLE_NEG, neg, nneg);

        for (int p = 0; p < NPREC; p++) {
            ref_prec_on_next_tick(ref.fs + p * PREC_STRIDE, tick,
                                  (const uint8_t *)ld_ptr(ref.fs + SAMPLE_POS),
                                  (const uint8_t *)ld_ptr(ref.fs + SAMPLE_POS + 8),
                                  ref.fs + SAMPLE_NEG);
        }
        void *emp = is_k3 ? (void *)emp3_cb : (void *)emp2_cb;
        unsigned long fast = 0, fb = 0, checks = 0, mism = 0;
        fa_test_flow_fanout(is_k3, 1, got.fs, tick, ref_prec_on_next_tick, emp, &fast, &fb, &checks, &mism);
        assert_same_fs(&ref, &got, is_k3, is_k3 ? "live k3" : "live k2");

        fa_test_flow_fanout(is_k3, 2, shd.fs, tick, ref_prec_on_next_tick, emp, &fast, &fb, &checks, &mism);
        if (mism != 0) fail(is_k3 ? "shadow mism k3" : "shadow mism k2");
        assert_same_fs(&ref, &shd, is_k3, is_k3 ? "shadow k3" : "shadow k2");
    }

    fs_free(&ref);
    fs_free(&got);
    fs_free(&shd);
}

int main(void) {
    run_suite(1);
    run_suite(0);
    printf("PASS flow_fanout\n");
    return 0;
}
