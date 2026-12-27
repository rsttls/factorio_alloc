#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint64_t pad[4];
    double energy, cap;
    uint64_t tail[2];
} Source;
static uint32_t state = 0x78a21;
static double sample(void) {
    state = state * 1664525u + 1013904223u;
    return (double)(state >> 8) / 16777216.0;
}

int main(int argc, char **argv) {
    int window = argc == 2 ? argv[1][0] - '0' : 0;
    double (*run)(void *, size_t, double, double, double, int, int, int, int) =
        dlsym(RTLD_DEFAULT, "fa_test_mapping");
    if (!run) return 2;
    Source a[1024] = {0}, b[1024];
    for (int pass = 0; pass < 6144; ++pass) {
        size_t n = pass < 64 ? (size_t)pass : (size_t)(sample() * 1024);
        int use = pass >= 4096 ? 2 : (pass >> 1) & 1, limited = pass & 1;
        double param = use != 2 && (pass & 4) ? sample() : 1, limit = sample() * 256;
        double sum = use ? 0 : sample() * 1e10;
        double expected = sum;
        for (size_t i = 0; i < n; ++i) {
            double cap = sample() * 1000;
            a[i].cap = cap;
            a[i].energy = pass & 8 && i % 47 ? cap : sample() * cap;
            if (i == 5) a[i].energy = -0.0;
        }
        memcpy(b, a, sizeof(a));
        for (size_t i = 0; i < n; ++i) {
            double old = b[i].energy, cap = b[i].cap;
            if (use == 2) {
                double v = limited ? old + limit : cap;
                b[i].energy = cap < v ? cap : v;
            } else if (use) {
                double d = cap - old;
                if (limited && limit < d) d = limit;
                volatile double product = d * param;
                double v = product + old;
                b[i].energy = cap < v ? cap : v;
                expected += b[i].energy - old;
            } else {
                double v = old - param;
                b[i].energy = v < 0 ? 0 : v;
                double d = cap - b[i].energy;
                expected += limited && !(d < limit) ? limit : d;
            }
        }
        double actual = run(a, n, sum, param, limit, use, limited, 1 + pass % 3, window);
        if (memcmp(&actual, &expected, sizeof(double)) || memcmp(a, b, sizeof(a))) {
            fprintf(stderr, "mapping pass %d count %zu: %a expected %a\n", pass, n, actual, expected);
            return 1;
        }
    }
    puts("PASS mapping demand and distribution, 6144 randomized arrays");
    return 0;
}
