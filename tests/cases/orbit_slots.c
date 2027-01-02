// Treat the underlying calculation as a black box. Mutate its inputs while
// preserving addresses, vector lengths and occasionally even the result.
#include <assert.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct { uint16_t item, quality; uint32_t quantity; } Record;
typedef uint32_t (*Count)(const uint8_t *, uintptr_t, uintptr_t);
static uint8_t point[0x1b0];
static Record records[641];
static unsigned calls, stack = 10;
static Count count;

static uint32_t native(const uint8_t *p, uintptr_t first, uintptr_t last) {
    ++calls;
    const Record *ranges[6];
    memcpy(ranges, p + 0x188, 16);
    memcpy(ranges + 2, p + 0x1a0, 16);
    ranges[4] = (Record *)first;
    ranges[5] = (Record *)last;
    uint32_t result = 0;
    for (unsigned i = 0; i < 6; i += 2)
        for (const Record *r = ranges[i]; r != ranges[i+1]; ++r)
            result += (r->quantity + stack - 1) / stack + r->item + r->quality;
    return result;
}

static void split(size_t a, size_t b) {
    Record *ranges[] = {records, records+a, records+a, records+b};
    memcpy(point + 0x188, ranges, 16);
    memcpy(point + 0x1a0, ranges+2, 16);
}

static void check(const Record *start, size_t n, unsigned expected_calls) {
    uintptr_t first = (uintptr_t)start, last = first + n * 8;
    uint32_t expected = native(point, first, last);
    calls = 0;
    assert(count(point, first, last) == expected);
    assert(calls == expected_calls);
}

int main(void) {
    void (*begin)(Count, int) = dlsym(RTLD_DEFAULT, "fa_test_orbit_begin");
    void (*end)(void) = dlsym(RTLD_DEFAULT, "fa_test_orbit_end");
    unsigned long (*mismatches)(void) = dlsym(RTLD_DEFAULT, "fa_test_orbit_mismatch");
    count = dlsym(RTLD_DEFAULT, "fa_test_orbit_count");
    assert(begin && end && count && mismatches);
    split(4, 8);
    begin(native, 1);
    check(NULL, 0, 1);
    check(NULL, 0, 0);
    check(records+8, 632, 1);
    check(records+8, 632, 0);
    check(records+8, 633, 1);
    check(records+8, 633, 1);
    for (unsigned i = 0; i < 640; ++i) {
        records[i].quantity = 10;
        check(records+8, 632, 1);
        records[i].quantity++;
        check(records+8, 632, 1);
        records[i].quality++;
        check(records+8, 632, 1);
        check(records+8, 632, 0);
    }
    split(3, 8); // Same concatenated bytes, new range boundaries.
    check(records+8, 632, 1);
    check(records+8, 632, 0);
    // A script error in an event of the update skips the end. The next update starts
    // over, and its end is the end
    stack = 15;
    begin(native, 1);
    check(records+8, 632, 1);
    check(records+8, 632, 0);
    end();
    check(records+8, 632, 1);
    check(records+8, 632, 1);
    stack = 20;
    check(records+8, 632, 1);
    begin(native, 2);
    check(records+8, 632, 1);
    check(records+8, 632, 1);
    assert(!mismatches());
    stack = 1; // Inject an impossible in-update prototype change to test shadow.
    check(records+8, 632, 1);
    assert(mismatches() == 1);
    end();
    begin(native, 1);
    check(records+8, 632, 1);
    check(records+8, 632, 0);
    split(0, 7);
    check(NULL, 0, 1);
    check(NULL, 0, 1);
    end();
    puts("PASS orbit_slots");
}
