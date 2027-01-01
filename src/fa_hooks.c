// ============================================================================
// Registry of hooks and patches in the game's code (FA_STATS=2)
// ============================================================================
// Every function which writes to the game's code first calls fa_hook_expect, so a
// new feature is counted without further work if it is installed with FA_INSTALL.
// Whether a site is installed is read from the code itself: a patch which was
// refused, never reached or rolled back leaves the original bytes.

#define FA_HOOK_MAX      1024U
#define FA_HOOK_FEATURES 64U
#define FA_HOOK_BYTES    16U

#define FA_HOOK_NOT_REACHED "not reached, an earlier step failed"
#define FA_HOOK_MPROTECT    "the code is not writable (mprotect failed)"

enum { FA_HOOK_ENTRY = 0, FA_HOOK_PATCH = 1 };

typedef struct {
    uintptr_t   addr;
    const char *why;
    const char *what;       // instead of an address, see fa_hook_absent
    uint8_t     orig[FA_HOOK_BYTES];
    uint8_t     len;
    uint8_t     kind;
    uint8_t     feature;
    uint8_t     installed;
    uint8_t     name;       // 1 + index into fa_hook_names if it is missing
#ifdef FA_TESTING
    uint32_t    size;       // all replaced bytes, len is at most FA_HOOK_BYTES
    uint32_t    skipped;    // the game continues behind these bytes, see fa_hook_skips
#endif
} FaHookSite;

typedef struct {
    const char *name;
    const int  *active;
    uint8_t     independent;
} FaHookFeature;

static FaHookSite    fa_hook_sites[FA_HOOK_MAX];
static uint32_t      fa_hook_count;
#define FA_HOOK_NAMES 32U
static char          fa_hook_names[FA_HOOK_NAMES][112];
static uint32_t      fa_hook_lost;      // sites which did not fit
static FaHookFeature fa_hook_features[FA_HOOK_FEATURES];
static uint32_t      fa_hook_nfeatures;
static uint32_t      fa_hook_current;   // 0 is for code outside of FA_INSTALL

// Start counting for a feature, returns the previous one for fa_hook_end
static uint32_t fa_hook_begin(const char *name, const int *active) {
    uint32_t before = fa_hook_current;
    if (fa_hook_nfeatures == 0U) fa_hook_features[fa_hook_nfeatures++].name = "OTHER";
    if (fa_hook_nfeatures >= FA_HOOK_FEATURES) { fa_hook_current = 0U; return before; }
    fa_hook_current = fa_hook_nfeatures++;
    fa_hook_features[fa_hook_current] = (FaHookFeature){ name, active, 0 };
    return before;
}
static void fa_hook_end(uint32_t before) { fa_hook_current = before; }

// For a feature whose sites do not depend on each other, so it may stay on without some
static void fa_hook_independent(void) {
    if (fa_hook_current) fa_hook_features[fa_hook_current].independent = 1U;
}

#define FA_INSTALL(name, active, statement) do { \
    uint32_t fa_before = fa_hook_begin(name, active); \
    statement; \
    fa_hook_end(fa_before); \
} while (0)

static FaHookSite *fa_hook_find(uintptr_t addr) {
    for (uint32_t i = 0; i < fa_hook_count; i++) {
        if (fa_hook_sites[i].addr == addr && fa_hook_sites[i].feature == fa_hook_current) return &fa_hook_sites[i];
    }
    return NULL;
}

// Call before the first write to a site. Calling it again changes nothing.
static void fa_hook_expect(uintptr_t addr, size_t len, int kind) {
    if (cfg_stats < 2 || !addr || fa_hook_find(addr)) return;
    if (fa_hook_count >= FA_HOOK_MAX) { fa_hook_lost++; return; }
    FaHookSite *s = &fa_hook_sites[fa_hook_count++];
    s->addr    = addr;
    s->why     = FA_HOOK_NOT_REACHED;
    s->len     = (uint8_t)(len < FA_HOOK_BYTES ? len : FA_HOOK_BYTES);
    s->kind    = (uint8_t)kind;
    s->feature = (uint8_t)fa_hook_current;
#ifdef FA_TESTING
    s->size    = (uint32_t)len;
#endif
    memcpy(s->orig, (const void *)addr, s->len);
}

// The code in [addr, addr + len) runs elsewhere or not at all once the site is patched, so
// tests/hook_targets.py may ignore jumps inside it
static void fa_hook_skips(uintptr_t addr, size_t len) {
#ifdef FA_TESTING
    FaHookSite *s = cfg_stats >= 2 ? fa_hook_find(addr) : NULL;
    if (s) s->skipped = (uint32_t)len;
#else
    (void)addr; (void)len;
#endif
}

// Why a site could not be patched. Returns 0, so it can end a function.
static int fa_hook_fail(uintptr_t addr, const char *why) {
    FaHookSite *s = cfg_stats >= 2 ? fa_hook_find(addr) : NULL;
    if (s) s->why = why;
    return 0;
}

// For a part of a feature whose code was not found, so there is no address to record
static void fa_hook_absent(const char *what, const char *why) {
    if (cfg_stats < 2) return;
    if (fa_hook_count >= FA_HOOK_MAX) { fa_hook_lost++; return; }
    FaHookSite *s = &fa_hook_sites[fa_hook_count++];
    s->what    = what;
    s->why     = why;
    s->kind    = FA_HOOK_PATCH;
    s->feature = (uint8_t)fa_hook_current;
}

#ifdef FA_TESTING
static int fa_hook_fail_nth(void) {
    static int count, nth = -1;
    if (nth < 0) nth = env_flag("FA_TEST_FAIL_HOOK", 0);
    return ++count == nth;
}
#else
#define fa_hook_fail_nth() 0
#endif

// Makes the code around a site writable, returns 0 if that is refused
static int fa_hook_unprotect(uintptr_t site, void *page, size_t len, int prot) {
    if (!fa_hook_fail_nth() && mprotect(page, len, prot) == 0) return 1;
    return fa_hook_fail(site, FA_HOOK_MPROTECT);
}

static void fa_hook_site_name(uintptr_t addr, char *buf, size_t cap) {
    const SymEntry *best = NULL;
    uint64_t rel = (uint64_t)(addr - exe_load_bias);
    for (uint32_t i = 0; i < sym_count; i++) {
        if (rel >= sym_table[i].start && rel < sym_table[i].end) { best = &sym_table[i]; break; }
    }
    const char *name = best ? sym_name_at(best->name_off) : NULL;
    if (name) snprintf(buf, cap, "%.90s+0x%lx", name, (unsigned long)(rel - best->start));
    else      snprintf(buf, cap, "0x%lx", (unsigned long)rel);
}

// Call once after the last feature, while the symbol table is still there
static void fa_hook_finish(void) {
    uint32_t names = 0;
    for (uint32_t i = 0; i < fa_hook_count; i++) {
        FaHookSite *s = &fa_hook_sites[i];
        if (!s->addr) continue;
        s->installed = memcmp((const void *)s->addr, s->orig, s->len) != 0;
#ifdef FA_TESTING
        if (s->installed && env_flag("FA_TEST_HOOK_SITES", 0)) {    // for tests/hook_targets.py
            char line[128];
            int n = snprintf(line, sizeof(line), "[FA HOOK SITE] 0x%lx %u %u %s\n", (unsigned long)(s->addr - exe_load_bias),
                             s->size, s->skipped, fa_hook_features[s->feature].name);
            fa_write_stderr_sn(line, sizeof(line), n);
        }
#endif
        if (s->installed || names >= FA_HOOK_NAMES) continue;
        fa_hook_site_name(s->addr, fa_hook_names[names], sizeof(fa_hook_names[0]));
        s->name = (uint8_t)++names;
    }
}

static void fa_hook_write_stats(void) {
    uint32_t total[2] = {0}, total_ok[2] = {0};
    char line[256];
    for (uint32_t f = 0; f < fa_hook_nfeatures; f++) {
        const FaHookFeature *ft = &fa_hook_features[f];
        uint32_t want[2] = {0}, ok[2] = {0};
        for (uint32_t i = 0; i < fa_hook_count; i++) {
            const FaHookSite *s = &fa_hook_sites[i];
            if (s->feature != f) continue;
            want[s->kind]++;
            ok[s->kind] += s->installed;
        }
        uint32_t all = want[0] + want[1];
        int on = ft->active ? *ft->active != 0 : 1;
        for (int k = 0; k < 2; k++) { total[k] += want[k]; total_ok[k] += ok[k]; }
        if (all == 0U && (f == 0U || on)) continue; // patches nothing itself
        const char *state = on ? (ok[0] + ok[1] == all ? "on" : ft->independent ? "on, works without the missing ones"
                                                                     : "ON WITH MISSING HOOKS")
                               : (all ? "switched itself off" : "off, the game's code was not recognized");
        int n = snprintf(line, sizeof(line), "[FA HOOKS] %s hooks %u/%u patches %u/%u %s\n",
                         ft->name, ok[0], want[0], ok[1], want[1], state);
        fa_write_stderr_sn(line, sizeof(line), n);
        uint32_t shown = 0;
        for (uint32_t i = 0; i < fa_hook_count; i++) {
            const FaHookSite *s = &fa_hook_sites[i];
            if (s->feature != f || s->installed) continue;
            if (shown == 8U) {
                n = snprintf(line, sizeof(line), "[FA HOOKS]   and %u more\n", all - ok[0] - ok[1] - shown);
                fa_write_stderr_sn(line, sizeof(line), n);
                break;
            }
            shown++;
            n = snprintf(line, sizeof(line), "[FA HOOKS]   missing %s: %s\n", s->what ? s->what : s->name ? fa_hook_names[s->name - 1U] : "(one more)", s->why);
            fa_write_stderr_sn(line, sizeof(line), n);
        }
    }
    int n = snprintf(line, sizeof(line), "[FA HOOKS] total hooks %u/%u patches %u/%u%s\n",
                     total_ok[0], total[0], total_ok[1], total[1], fa_hook_lost ? " (registry full)" : "");
    fa_write_stderr_sn(line, sizeof(line), n);
}

#ifdef FA_TESTING
// The report for a made-up feature with the given functions, see tests/cases/hook_report.c
int fa_test_hook_entry(void *fn, size_t len, void *target) {
    fa_hook_expect((uintptr_t)fn, 14U, FA_HOOK_ENTRY);
    if (len < 14U) return fa_hook_fail((uintptr_t)fn, "the function is too short to hook");
    uintptr_t page = (uintptr_t)fn & ~4095ULL;
    if (!fa_hook_unprotect((uintptr_t)fn, (void *)page, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
    memcpy(fn, &target, sizeof(target));
    return 1;
}
uint32_t fa_test_hook_begin(const char *name, const int *active) { return fa_hook_begin(name, active); }
void fa_test_hook_end(uint32_t before)                            { fa_hook_end(before); }
void fa_test_hook_absent(const char *what, const char *why)       { fa_hook_absent(what, why); }
void fa_test_hook_patch(uintptr_t addr, size_t len)               { fa_hook_expect(addr, len, FA_HOOK_PATCH); }
void fa_test_hook_independent(void)                               { fa_hook_independent(); }
void fa_test_hook_report(void)                                    { fa_hook_finish(); fa_hook_write_stats(); }
#endif
