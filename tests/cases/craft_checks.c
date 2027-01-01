// FA_CRAFT_FLOW, FA_CRAFT_ITEMS and FA_CRAFT_STEP against plain references, with amounts, slots,
// progress and energy right at, below and above every limit.
#include "common.h"

static uint64_t seed = 88172645463325252ULL;
static uint32_t rnd(uint32_t n) {
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    return (uint32_t)(seed >> 32) % n;
}
#define PUT(p, off, type, v) do { type put_ = (type)(v); memcpy((uint8_t *)(p) + (off), &put_, sizeof(put_)); } while (0)
static double f64(const uint8_t *p, size_t off) { double v; memcpy(&v, p + off, 8); return v; }
// The next value away from zero or towards it
static double beside(double d, int up) { uint64_t v; memcpy(&v, &d, 8); v += d == 0 ? 0 : up ? 1 : -1ULL; memcpy(&d, &v, 8); return d; }
static uint64_t bits(double d) { uint64_t v; memcpy(&v, &d, 8); return v; }

// --- FlatMap of production counts -----------------------------------------------------------
typedef struct { uint16_t item; uint8_t quality, pad; uint32_t pad2; double value; } Pair;
typedef struct { Pair *first, *last, *end; } Map;
static uint8_t *map_native(Map *m, const uint8_t *key) {
    uint16_t item; memcpy(&item, key, 2);
    uint32_t want = (uint32_t)item << 8 | key[2];
    size_t n = (size_t)(m->last - m->first), i = 0;
    while (i < n && ((uint32_t)m->first[i].item << 8 | m->first[i].quality) < want) i++;
    if (i == n || m->first[i].item != item || m->first[i].quality != key[2]) {
        if (m->last == m->end) { // grows into new memory, the old one is gone
            size_t cap = n ? n * 2 : 1;
            Pair *grown = malloc(cap * sizeof(Pair));
            if (n) { memcpy(grown, m->first, n * sizeof(Pair)); memset(m->first, 0xa5, n * sizeof(Pair)); }
            free(m->first);
            *m = (Map){ grown, grown + n, grown + cap };
        }
        memmove(m->first + i + 1, m->first + i, (n - i) * sizeof(Pair));
        m->first[i] = (Pair){ item, key[2], (uint8_t)rnd(256), rnd(1000), 0.0 };
        m->last++;
    }
    return (uint8_t *)&m->first[i].value;
}

static void test_flow(void) {
    uint8_t *(*flow)(int, void *, const uint8_t *, void *, unsigned long *) = dlsym(RTLD_DEFAULT, "fa_test_craft_flow");
    unsigned long (*hits)(void) = dlsym(RTLD_DEFAULT, "fa_test_craft_flow_hits");
    REQUIRE(flow && hits, "missing test hooks");
    static Map maps[3];
    static double totals[3][40][5];
    unsigned long mism = 0;
    for (int t = 0; t < 400000; t++) {
        unsigned m = rnd(3), item = 1 + rnd(40), q = rnd(5);
        // The fourth byte of a key is padding, whatever is in there has no meaning
        uint8_t key[4] = { (uint8_t)item, 0, (uint8_t)q, (uint8_t)rnd(256) };
        double *v = (double *)(void *)flow((int)rnd(3), &maps[m], key, (void *)map_native, &mism);
        REQUIRE(v >= &maps[m].first->value && v < (double *)(void *)maps[m].last, "value outside of the map");
        Pair *p = (Pair *)(void *)((uint8_t *)v - 8);
        REQUIRE(p->item == item && p->quality == q, "wrong entry");
        *v += 1.0;
        totals[m][item - 1][q] += 1.0;
        if (rnd(5000) == 0) { // cleared, like a new game at the same address
            maps[m].last = maps[m].first;
            memset(totals[m], 0, sizeof(totals[m]));
        } else if (rnd(3000) == 0 && maps[m].last != maps[m].first) { // one entry erased
            Pair *gone = maps[m].first + rnd((uint32_t)(maps[m].last - maps[m].first));
            totals[m][gone->item - 1][gone->quality] = 0;
            memmove(gone, gone + 1, (size_t)(maps[m].last - gone - 1) * sizeof(Pair));
            maps[m].last--;
        }
    }
    for (int m = 0; m < 3; m++)
        for (Pair *p = maps[m].first; p != maps[m].last; p++)
            CHECK(p->value == totals[m][p->item - 1][p->quality], "total of item %u differs", p->item);
    CHECK(mism == 0, "%lu mismatches", mism);
    CHECK(hits() > 50000, "only %lu hits", hits());
}

// --- Ingredients and products ---------------------------------------------------------------
enum { NATIVE = 0, OK = 1, FULL = 6, MISSING = 8 };
static uint8_t stacks[8][24], ingredients[8][0x48], products[8][0x78], recipe[0x400], machine[0x400], inventory[0x20];
static uint8_t protos[4][0x500];
static const uint8_t *proto_list[4] = { protos[0], protos[1], protos[2], protos[3] };
static const void *item_list[2] = { proto_list, proto_list + 4 };

static uint32_t near(uint32_t v) { return v + rnd(3) - (v ? 1 : 0); } // v - 1, v or v + 1

static void range(uint8_t *p, size_t off, const void *first, size_t bytes) {
    PUT(p, off, const void *, first);
    PUT(p, off + 8, const void *, (const uint8_t *)first + bytes);
}

static void test_take(int (*take)(const uint8_t *, const void *, const uint8_t *, uint8_t)) {
    unsigned seen[16] = { 0 };
    for (int t = 0; t < 2000000; t++) {
        unsigned n = rnd(5), slots = rnd(4) ? n : rnd(6), fluids = rnd(8) == 0;
        uint8_t quality = (uint8_t)rnd(2);
        memset(recipe, 0, sizeof(recipe));
        memset(inventory, 0, sizeof(inventory));
        range(recipe, 0x1e8, ingredients, n * 0x48);
        range(recipe, 0x200, ingredients, fluids ? 0x30 : 0);
        PUT(recipe, 0x390, uint32_t, n);
        PUT(inventory, 8, const void *, stacks);
        PUT(inventory, 0x10, uint16_t, slots);
        PUT(inventory, 0x12, uint16_t, 0xffff); // not part of the size
        int want = fluids ? NATIVE : OK, open = !fluids;
        for (unsigned i = 0; i < n; i++) {
            uint16_t item = (uint16_t)(1 + rnd(3)), amount = (uint16_t)(rnd(20) ? rnd(6) : 65535);
            uint32_t count = near(amount);
            uint16_t has = rnd(12) ? item : (uint16_t)rnd(4);
            uint8_t q = rnd(12) ? quality : (uint8_t)rnd(3), change = rnd(30) == 0, lowest = rnd(30) == 0;
            memset(ingredients[i], 0xcc, 0x48);
            PUT(ingredients[i], 8, uint16_t, item);
            PUT(ingredients[i], 0x18, uint16_t, amount);
            PUT(ingredients[i], 0x40, uint8_t, change ? 255 : 0);
            PUT(ingredients[i], 0x20, uint8_t, lowest);
            memset(stacks[i], 0xcc, 24);
            PUT(stacks[i], 0, uint32_t, count);
            PUT(stacks[i], 4, uint16_t, has);
            PUT(stacks[i], 6, uint8_t, q);
            if (!open || i >= slots) continue;
            if (has != item || count < amount)   want = MISSING, open = 0;
            else if (change || lowest)           want = NATIVE, open = 0;
            else if (q != quality)               want = MISSING, open = 0;
        }
        if (fluids && n == 0) want = NATIVE;
        int got = take(inventory, recipe, recipe, quality);
        REQUIRE(got == want, "ingredients, case %d: %d instead of %d", t, got, want);
        seen[got]++;
        // Without fluid boxes the fluids of the recipe do not matter
        if (fluids && n == 0) CHECK(take(inventory, NULL, recipe, quality) == OK, "no fluid boxes");
    }
    CHECK(seen[OK] > 1000 && seen[MISSING] > 1000 && seen[NATIVE] > 1000, "a result never came up");
}

static void test_give(int (*give)(const uint8_t *, const uint8_t *, const uint8_t *, const void *)) {
    unsigned seen[16] = { 0 };
    static int data;
    for (int i = 0; i < 4; i++) PUT(protos[i], 0x404, uint32_t, i == 3 ? 1 : 10 * i);
    for (int t = 0; t < 2000000; t++) {
        unsigned n = rnd(5), slots = rnd(4) ? n : rnd(6), fluids = rnd(20) == 0;
        uint8_t params[2] = { (uint8_t)rnd(3), (uint8_t)rnd(3) };
        memset(recipe, 0, sizeof(recipe));
        memset(machine, 0, sizeof(machine));
        range(recipe, 0x230, products, n * 0x78);
        range(recipe, 0x248, products, fluids ? 0x70 : 0);
        PUT(recipe, 0x388, uint32_t, n);
        PUT(machine, 0x178, const void *, stacks);
        PUT(machine, 0x180, uint16_t, slots);
        PUT(machine, 0x182, uint16_t, 0xffff);
        PUT(protos[2], 0x408, uint64_t, rnd(20) ? 0 : 60); // spoils
        int want = fluids ? NATIVE : OK, open = !fluids;
        for (unsigned i = 0; i < n; i++) {
            uint16_t item = (uint16_t)(1 + rnd(3)), amount = (uint16_t)(rnd(20) ? rnd(14) : 65535);
            uint8_t fixed = (uint8_t)rnd(3), change = rnd(40) == 0, lowest = rnd(40) == 0;
            float extra = rnd(4) ? 0.0f : rnd(2) ? 0.5f : -0.0f;
            uint8_t quality = params[fixed == 1], own = rnd(8) ? 0xff : (uint8_t)(1 + rnd(20));
            uint32_t each = amount + (extra != 0.0f), limit = own == 0xff ? (item == 3 ? 1U : 10U * item) : own;
            uint32_t room = limit > each ? limit : each, count = rnd(30) ? near(room - each) : UINT32_MAX - rnd(3);
            uint16_t has = rnd(10) ? item : (uint16_t)rnd(4);
            uint8_t q = rnd(10) ? quality : (uint8_t)rnd(3), health = rnd(40) == 0;
            memset(products[i], 0xcc, 0x78);
            PUT(products[i], 0x28, uint16_t, item);
            PUT(products[i], 0x3a, uint16_t, amount);
            PUT(products[i], 0x40, float, extra);
            PUT(products[i], 0x50, uint8_t, lowest);
            PUT(products[i], 0x70, uint8_t, change);
            PUT(products[i], 0x71, uint8_t, fixed);
            memset(stacks[i], 0, 24);
            PUT(stacks[i], 0, uint32_t, count);
            PUT(stacks[i], 4, uint16_t, has);
            PUT(stacks[i], 6, uint8_t, q);
            PUT(stacks[i], 7, uint8_t, own);
            PUT(stacks[i], 8, const void *, health ? &data : NULL);
            if (!open || i >= slots || !has) continue;
            if (change || lowest || health || *(const uint64_t *)(const void *)(protos[item] + 0x408)) want = NATIVE, open = 0;
            else if (has != item || q != quality || count + each > room)                               want = FULL, open = 0;
        }
        int got = give(machine, recipe, params, item_list);
        REQUIRE(got == want, "products, case %d: %d instead of %d", t, got, want);
        seen[got]++;
    }
    CHECK(seen[OK] > 1000 && seen[FULL] > 1000 && seen[NATIVE] > 1000, "a result never came up");
}

// --- One step of a craft --------------------------------------------------------------------
static uint8_t source[0x40], prototype[0x1500], chunk[0x1500], surface[0x900], frame[0x100];
static double per_quality_speed[3] = { 1.0, 1.3, 1.6 }, per_quality_energy[3] = { 1.0, 0.9, 1.7 };
static unsigned tries, polls, anims;
static double polluted, animated;
static uint16_t try_result;
static uint16_t on_try(void *m, const void *r) { (void)m; (void)r; tries++; return try_result; }
static void on_poll(void *c, double amount, uint32_t id) { REQUIRE(c == chunk && id == 77, "pollution arguments"); polls++; polluted = amount; }
static void on_anim(void *m, double speed) { REQUIRE(m == machine, "animation arguments"); anims++; animated = speed; }

static void test_step(void) {
    uint64_t (*run)(uint8_t *, const uint8_t *, uint8_t *, int, double *, const void *, const void *, void *, void *, void *) =
        dlsym(RTLD_DEFAULT, "fa_test_craft_step");
    REQUIRE(run, "missing test hook");
    static int vt_asm, vt_fur, vt_other;
    unsigned fast = 0, due = 0, resumed = 0;
    for (int t = 0; t < 1000000; t++) {
        memset(machine, 0, sizeof(machine));
        memset(source, 0, sizeof(source));
        uint32_t q = rnd(3);
        double required = 0.5 * (1 + rnd(4)), base = 1000.0 * (1 + rnd(3)), speed = 0.25 * (1 + rnd(8));
        static const double edge[] = { -1e-3, -2e-6, -1e-6, -5e-7, 0.0, 1e-3 };
        double progress = rnd(3) ? required * 0.5 : required + edge[rnd(6)];
        double bonus = rnd(3) ? 0.1 : required + edge[rnd(6)];
        int32_t effect[4] = { (int32_t)rnd(30000) - 10000, (int32_t)rnd(30000) - 10000, (int32_t)rnd(60000) - 20000, (int32_t)rnd(30000) - 10000 };
        int32_t own = (int32_t)rnd(20000), cap = (int32_t)rnd(40000);
        if (rnd(50) == 0) { effect[2] = INT32_MAX - (int32_t)rnd(3); own = INT32_MAX; }
        if (rnd(50) == 0) { effect[2] = INT32_MIN + (int32_t)rnd(3); own = -5; }
        if (rnd(40) == 0) effect[0] = -10000; // no energy at all
        int scaled = (int)rnd(2), vt = (int)rnd(12), kind = rnd(20) ? 1 : (int)rnd(4), equipment = rnd(30) == 0;
        float emission = rnd(4) ? 0.001f * (float)(1 + rnd(5)) : 0.0f;
        uint16_t pollutant = (uint16_t)rnd(2);
        double multiplier = 0.5 * rnd(4);
        PUT(machine, 0, const void *, vt == 0 ? &vt_other : vt < 6 ? &vt_asm : &vt_fur);
        PUT(machine, 0x48, const void *, prototype);
        PUT(machine, 0x91, uint8_t, q);
        PUT(machine, 0xc8, const void *, chunk);
        PUT(machine, 0x1f0, const void *, source);
        PUT(machine, 0x1f8, double, bonus);
        for (int i = 0; i < 4; i++) PUT(machine, 0x218 + 4 * i, int32_t, effect[i]);
        PUT(machine, 0x248, double, progress);
        PUT(machine, 0x294, int32_t, own);
        PUT(recipe, 0x278, double, required);
        PUT(recipe, 0x280, double, multiplier);
        PUT(recipe, 0x288, int32_t, cap);
        PUT(prototype, 0x1c8, uint16_t, 77);
        PUT(prototype, 0x70b, uint8_t, scaled);
        PUT(prototype, 0x710, double, base);
        PUT(prototype, 0x718, double, speed);
        PUT(prototype, 0x1410, const void *, per_quality_speed);
        PUT(prototype, 0x1450, const void *, per_quality_energy);
        PUT(chunk, 0x1440, const void *, surface);
        PUT(surface, 0x884, uint16_t, pollutant);
        // Effects are energy, speed, productivity, pollution
        double cost = ((double)effect[0] / 10000.0 + 1.0) * (scaled ? base * per_quality_energy[q] : base);
        double pace = ((double)effect[1] / 10000.0 + 1.0) * (speed * per_quality_speed[q]);
        double energy = rnd(3) ? cost * 2 : rnd(3) ? cost : beside(cost, (int)rnd(2));
        PUT(source, 0x10, uint8_t, kind);
        PUT(source, 0x11, uint8_t, equipment ? 2 : 0);
        PUT(source, 0x14, float, emission);
        PUT(source, 0x20, double, energy);
        memset(frame, 0xcc, sizeof(frame));
        static uint8_t before[sizeof(machine)], source_before[sizeof(source)];
        memcpy(before, machine, sizeof(machine));
        memcpy(source_before, source, sizeof(source));
        tries = polls = anims = 0;
        try_result = (uint16_t)(rnd(2) << 8 | rnd(10));
        int mode = (int)rnd(2);
        double step = -1;
        uint64_t status = run(machine, recipe, frame + 0xc0, mode, &step, &vt_asm, &vt_fur, (void *)on_try, (void *)on_poll, (void *)on_anim);
        REQUIRE(!memcmp(before, machine, sizeof(machine)), "the machine itself changed");
        if (bonus + 1e-6 >= required || progress >= required) {
            due++;
            REQUIRE(tries == 1 && status == try_result && !polls && !anims, "case %d: finished products come first", t);
            REQUIRE(!memcmp(source_before, source, sizeof(source)), "energy taken before the products");
            continue;
        }
        REQUIRE(tries == 0, "case %d: nothing to produce yet", t);
        int can = vt && kind == 1 && !equipment && cost > 0 && pace > 0 && energy >= cost;
        if (!can) {
            resumed++;
            REQUIRE(status == 0x101 && !polls && !anims && !memcmp(source_before, source, sizeof(source)), "case %d: left to the game, status %lx", t, (unsigned long)status);
            continue;
        }
        fast++;
        long long points = (long long)effect[2] + own;
        points = points < 0 ? 0 : points;
        points = points > cap ? cap : points;
        double left = energy - cost;
        double amount = ((double)emission * cost) * (((double)effect[3] / 10000.0 + 1.0) * multiplier);
        REQUIRE(status == 0x10001 && anims == 1 && bits(animated) == bits(pace), "case %d: speed", t);
        REQUIRE(bits(f64(source, 0x20)) == bits(left + 0.0), "case %d: energy left", t);
        REQUIRE(bits(step) == bits(pace / 60.0), "case %d: step", t);
        REQUIRE(bits(f64(frame + 0xc0 - 0x80, 0)) == bits((double)points / 10000.0), "case %d: productivity %lld", t, points);
        REQUIRE(polls == (pollutant && emission != 0.0f), "case %d: pollution calls", t);
        if (polls) REQUIRE(bits(polluted) == bits(amount), "case %d: pollution", t);
    }
    CHECK(fast > 10000 && due > 10000 && resumed > 10000, "a path never ran, %u %u %u", fast, due, resumed);
}

int main(void) {
    int (*take)(const uint8_t *, const void *, const uint8_t *, uint8_t) = dlsym(RTLD_DEFAULT, "fa_test_craft_take");
    int (*give)(const uint8_t *, const uint8_t *, const uint8_t *, const void *) = dlsym(RTLD_DEFAULT, "fa_test_craft_give");
    REQUIRE(take && give, "missing test hooks");
    test_flow();
    test_take(take);
    test_give(give);
    test_step();
    return test_finish("craft_checks");
}
