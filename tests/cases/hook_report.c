// The hook counter of FA_STATS=2: installed, refused, rolled back, not found, and off.
// Needs FA_STATS=2. With FA_STATS=1 nothing may be counted or printed.
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define GET(type, name) type name = (type)dlsym(RTLD_DEFAULT, "fa_test_hook_" #name); \
    if (!name) { fprintf(stderr, "FAIL no fa_test_hook_" #name "\n"); return 1; }

typedef uint32_t (*begin_fn)(const char *, const int *);
typedef void (*end_fn)(uint32_t);
typedef int (*entry_fn)(void *, size_t, void *);
typedef void (*absent_fn)(const char *, const char *);
typedef void (*patch_fn)(uintptr_t, size_t);
typedef void (*void_fn)(void);

static char out[16384];

int main(int argc, char **argv) {
    GET(begin_fn, begin) GET(end_fn, end) GET(entry_fn, entry) GET(absent_fn, absent)
    GET(patch_fn, patch) GET(void_fn, independent) GET(void_fn, report)
    int want_output = argc > 1 && atoi(argv[1]) == 1;
    uint8_t *code = mmap(NULL, 4096 * 2, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED) return 1;
    memset(code, 0x90, 4096 * 2);
    int on = 1, off = 0;

    // All installed, one of them patched twice: it still counts once
    uint32_t b = begin("GOOD", &on);
    entry(code, 64, code);
    entry(code + 64, 64, code);
    entry(code + 64, 64, code + 8);
    patch((uintptr_t)code + 128, 5);
    code[128] = 0xe9;
    // A feature within a feature keeps its own numbers
    uint32_t c = begin("INNER", &on);
    entry(code + 192, 64, code);
    end(c);
    entry(code + 256, 64, code);
    end(b);

    // Stays on although a function was too short
    b = begin("BROKEN", &on);
    entry(code + 320, 64, code);
    entry(code + 384, 9, code);
    end(b);

    // Written and rolled back
    b = begin("ROLLED_BACK", &off);
    uint8_t orig[16];
    memcpy(orig, code + 448, 16);
    entry(code + 448, 64, code);
    memcpy(code + 448, orig, 16);
    end(b);

    b = begin("UNKNOWN", &off);
    end(b);
    b = begin("NO_SITES", &on);
    end(b);

    b = begin("LOOPS", &on);
    independent();
    entry(code + 512, 64, code);
    absent("one of the loops", "its code was not recognized");
    end(b);

    b = begin("MANY", &off);
    for (int i = 0; i < 20; i++) patch((uintptr_t)code + 4096 + (uintptr_t)i * 16U, 5);
    end(b);

    int p[2];
    if (pipe(p) != 0) return 1;
    int err = dup(2);
    dup2(p[1], 2);
    report();
    dup2(err, 2);
    close(p[1]);
    size_t n = 0;
    ssize_t r;
    while (n < sizeof(out) - 1 && (r = read(p[0], out + n, sizeof(out) - 1 - n)) > 0) n += (size_t)r;

    static const char *const expect[] = {
        "[FA HOOKS] GOOD hooks 3/3 patches 1/1 on\n",
        "[FA HOOKS] INNER hooks 1/1 patches 0/0 on\n",
        "[FA HOOKS] BROKEN hooks 1/2 patches 0/0 ON WITH MISSING HOOKS\n[FA HOOKS]   missing ",
        ": the function is too short to hook\n",
        "[FA HOOKS] ROLLED_BACK hooks 0/1 patches 0/0 switched itself off\n",
        "[FA HOOKS] UNKNOWN hooks 0/0 patches 0/0 off, the game's code was not recognized\n",
        "[FA HOOKS] LOOPS hooks 1/1 patches 0/1 on, works without the missing ones\n"
        "[FA HOOKS]   missing one of the loops: its code was not recognized\n",
        "[FA HOOKS] MANY hooks 0/0 patches 0/20 switched itself off\n",
        "[FA HOOKS]   and 12 more\n",
        "[FA HOOKS] total hooks 6/8 patches 1/22\n",
    };
    int fail = 0;
    for (size_t i = 0; want_output && i < sizeof(expect) / sizeof(expect[0]); i++) {
        if (!strstr(out, expect[i])) { fprintf(stderr, "FAIL missing in the report: %s", expect[i]); fail = 1; }
    }
    if (strstr(out, "NO_SITES")) { fprintf(stderr, "FAIL NO_SITES should not be listed\n"); fail = 1; }
    if (!want_output && strstr(out, "missing")) { fprintf(stderr, "FAIL counted without FA_STATS=2\n"); fail = 1; }
    if (fail) { fprintf(stderr, "--- report\n%s", out); return 1; }
    printf("OK hook_report\n");
    return 0;
}
