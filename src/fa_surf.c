// ============================================================================
// Surface / SpacePlatform-Partitioned Arenas (FA_SURF_PART)
// Tags allocations inside Surface::load / Surface::update with a compact
// surface tag (1..31) so each surface's working set stays physically isolated.
// ============================================================================

#define SURF_MAP_SIZE 256U
#define SURF_MAX_TAGS 31U

typedef struct {
    uintptr_t surf_ptr;
    uint8_t   tag;
} SurfMapEntry;

typedef void (*surf_load_fn)(void *, void *, void *, uint32_t, void *);
typedef void (*surf_update_fn)(void *);

static SurfMapEntry   surf_map[SURF_MAP_SIZE];
static int            surf_map_lock;
static uint32_t       surf_next_tag;
static uint32_t       surf_stat_surfaces;
static uint64_t       surf_stat_load_calls;
static uint64_t       surf_stat_update_calls;

static __thread __attribute__((tls_model("initial-exec"))) uintptr_t tls_last_surf_ptr;
static __thread __attribute__((tls_model("initial-exec"))) uint8_t   tls_last_surf_tag;

static surf_load_fn   surf_orig_load;
static surf_update_fn surf_orig_update;

static uint8_t surf_tag_of(const void *surf) {
    uintptr_t sp = (uintptr_t)surf;
    if (!sp) return 0;
    if (__builtin_expect(tls_last_surf_ptr == sp, 1)) {
        return tls_last_surf_tag;
    }

    uint32_t h = (uint32_t)(hash64((uint64_t)sp) & (SURF_MAP_SIZE - 1U));
    futex_lock(&surf_map_lock);
    uint8_t tag = 0;
    for (uint32_t pr = 0; pr < SURF_MAP_SIZE; pr++) {
        uint32_t idx = (h + pr) & (SURF_MAP_SIZE - 1U);
        uintptr_t k = surf_map[idx].surf_ptr;
        if (k == sp) {
            tag = surf_map[idx].tag;
            break;
        }
        if (k == 0) {
            uint32_t t = (surf_next_tag++ % SURF_MAX_TAGS) + 1U;
            tag = (uint8_t)t;
            surf_map[idx].surf_ptr = sp;
            surf_map[idx].tag = tag;
            surf_stat_surfaces++;
            break;
        }
    }
    futex_unlock(&surf_map_lock);

    if (tag) {
        tls_last_surf_ptr = sp;
        tls_last_surf_tag = tag;
    }
    return tag;
}

static void fa_surf_load_wrapper(void *surf, void *des, void *a2, uint32_t a3, void *a4) {
    __atomic_fetch_add(&eol_trace_owner_gen, 1ULL, __ATOMIC_RELEASE);
    uint8_t prev = tls_surface_tag;
    tls_surface_tag = surf_tag_of(surf);
    if (__builtin_expect(cfg_stats >= 2, 0)) {
        __atomic_fetch_add(&surf_stat_load_calls, 1ULL, __ATOMIC_RELAXED);
    }
    surf_orig_load(surf, des, a2, a3, a4);
    tls_surface_tag = prev;
}

static void fa_surf_update_wrapper(void *surf) {
    uint8_t prev = tls_surface_tag;
    tls_surface_tag = surf_tag_of(surf);
    if (__builtin_expect(cfg_stats >= 2, 0)) {
        __atomic_fetch_add(&surf_stat_update_calls, 1ULL, __ATOMIC_RELAXED);
    }
    surf_orig_update(surf);
    tls_surface_tag = prev;
}

static void install_surf_detours(void) {
    if (!cfg_target_proc || cfg_surf_part <= 0) return;
    if (!fa_surf.load_valid) return;

    surf_orig_load = (surf_load_fn)fa_build_trampoline(fa_surf.load_addr, fa_surf.load_len);
    if (!surf_orig_load) return;
    if (!fa_patch_entry_jmp(fa_surf.load_addr, (void *)fa_surf_load_wrapper)) {
        if (cfg_stats) {
            static const char msg[] = "[FA] warn: surf load detour mprotect failed, skipped\n";
            fa_write_stderr(msg, sizeof(msg) - 1);
        }
        return;
    }
    surf_detour_active = 1;

    if (cfg_surf_part != 3 && fa_surf.update_valid) {
        surf_orig_update = (surf_update_fn)fa_build_trampoline(fa_surf.update_addr, fa_surf.update_len);
        if (surf_orig_update) {
            if (!fa_patch_entry_jmp(fa_surf.update_addr, (void *)fa_surf_update_wrapper)) {
                surf_orig_update = NULL;
            }
        }
    }
}
