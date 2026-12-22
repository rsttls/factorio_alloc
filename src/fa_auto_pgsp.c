// ============================================================================
// Auto-PGSP: Opt-in modular Map::loadData record/replay layer (FA_PGSP_AUTO=1)
// Default is FA_PGSP_AUTO=0 so Map::loadData is never patched unless requested.
// Zero malloc/qsort/fopen/opendir calls; uses raw syscalls only.
// ============================================================================

typedef void (*fa_map_load_fn)(void *, void *, const void *, void *);

static void *orig_map_load_raw;

struct fa_linux_dirent64 {
    uint64_t d_ino;
    int64_t  d_off;
    uint16_t d_reclen;
    uint8_t  d_type;
    char     d_name[];
};

static int auto_pgsp_ends_with_ci(const char *s, size_t len, const char *suf, size_t slen) {
    if (len < slen) return 0;
    const char *p = s + (len - slen);
    for (size_t i = 0; i < slen; i++) {
        unsigned char a = (unsigned char)p[i];
        unsigned char b = (unsigned char)suf[i];
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + ('a' - 'A'));
        if (a != b) return 0;
    }
    return 1;
}

static void auto_pgsp_sanitize_stem(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!raw || !raw[0]) {
        snprintf(out, cap, "default");
        return;
    }
    const char *base = raw;
    for (const char *p = raw; *p; p++) {
        if (*p == '/') base = p + 1;
    }
    size_t blen = strlen(base);
    if (auto_pgsp_ends_with_ci(base, blen, ".zip", 4)) {
        blen -= 4;
    } else if (auto_pgsp_ends_with_ci(base, blen, ".tmp", 4)) {
        blen -= 4;
    }
    while (blen > 0 && base[0] == '.') {
        base++;
        blen--;
    }
    size_t max_stem = (cap > 1) ? (cap - 1) : 0;
    if (max_stem > 96) max_stem = 96;
    size_t oi = 0;
    for (size_t i = 0; i < blen && oi < max_stem; i++) {
        unsigned char c = (unsigned char)base[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        out[oi++] = ok ? (char)c : '_';
    }
    while (oi > 0 && (out[oi - 1] == '_' || out[oi - 1] == '.')) {
        oi--;
    }
    out[oi] = '\0';
    if (oi == 0) {
        snprintf(out, cap, "default");
    }
}

static void auto_pgsp_resolve_dir(char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (cfg_pgsp_auto_dir && cfg_pgsp_auto_dir[0]) {
        snprintf(out, cap, "%s", cfg_pgsp_auto_dir);
        return;
    }
    const char *home = getenv("HOME");
    if (home && home[0] == '/') {
        int n = snprintf(out, cap, "%s/.local/factorio_alloc", home);
        if (n > 0 && (size_t)n < cap) return;
    }
    snprintf(out, cap, "/tmp/factorio_alloc");
}

static int auto_pgsp_ensure_dir(const char *dir) {
    if (!dir || !dir[0]) return -1;
    char tmp[2048];
    int n = snprintf(tmp, sizeof(tmp), "%s", dir);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return -1;
    size_t len = (size_t)n;
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';
    for (size_t i = 1; i < len; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                tmp[i] = '/';
                return -1;
            }
            tmp[i] = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    struct stat st;
    if (stat(tmp, &st) != 0 || !S_ISDIR(st.st_mode)) return -1;
    return 0;
}

static void auto_pgsp_build_path(const char *dir, const char *stem, const char *bid,
                                 char *out, size_t cap) {
    if (!out || cap == 0) return;
    char clean[128];
    auto_pgsp_sanitize_stem(stem, clean, sizeof(clean));
    char bid8[9];
    memset(bid8, 0, sizeof(bid8));
    if (bid && bid[0]) {
        size_t i = 0;
        for (; i < 8 && bid[i]; i++) {
            unsigned char c = (unsigned char)bid[i];
            int hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
            bid8[i] = hex ? (char)c : '0';
        }
        bid8[i] = '\0';
    } else {
        memcpy(bid8, "nobuild0", 8);
    }
    snprintf(out, cap, "%s/%s_%s.pgsp", dir, clean, bid8);
}

static int auto_pgsp_is_non_save_zip(const char *path) {
    if (!path) return 1;
    return (strstr(path, "/mods/") != NULL ||
            strstr(path, "/data/") != NULL ||
            strstr(path, "/base/") != NULL ||
            strstr(path, "/core/") != NULL);
}

// /proc/self/cmdline is a sequence of NUL-terminated arguments. A short
// read can end mid-argument, so only consider complete paths.
static int auto_pgsp_cmdline_stem(const char *args, size_t len, char *out, size_t cap) {
    while (len) {
        const char *end = memchr(args, 0, len);
        if (!end) break;
        size_t n = (size_t)(end - args);
        if (auto_pgsp_ends_with_ci(args, n, ".zip", 4)) {
            auto_pgsp_sanitize_stem(args, out, cap);
            return 1;
        }
        args = end + 1;
        len -= n + 1;
    }
    return 0;
}

static void auto_pgsp_detect_save_stem(char *out, size_t cap) {
    if (!out || cap == 0) return;
    char best[1024];
    best[0] = '\0';
    int best_is_save = 0;

    int dfd = open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {
        char dbuf[4096];
        for (;;) {
            long nread = syscall(SYS_getdents64, dfd, dbuf, sizeof(dbuf));
            if (nread <= 0) break;
            for (long pos = 0; pos < nread;) {
                const struct fa_linux_dirent64 *d = (const struct fa_linux_dirent64 *)(dbuf + pos);
                pos += d->d_reclen;
                if (d->d_name[0] < '0' || d->d_name[0] > '9') continue;
                char lbuf[1024];
                ssize_t ll = readlinkat(dfd, d->d_name, lbuf, sizeof(lbuf) - 1);
                if (ll <= 0) continue;
                lbuf[ll] = '\0';
                if (!auto_pgsp_ends_with_ci(lbuf, (size_t)ll, ".zip", 4)) continue;
                int is_save = !auto_pgsp_is_non_save_zip(lbuf);
                if (!best[0] || (is_save && !best_is_save)) {
                    snprintf(best, sizeof(best), "%s", lbuf);
                    best_is_save = is_save;
                }
            }
        }
        close(dfd);
    }

    if (!best[0]) {
        int cfd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
        if (cfd >= 0) {
            char cbuf[4096];
            ssize_t nr = read(cfd, cbuf, sizeof(cbuf));
            close(cfd);
            if (nr > 0 && auto_pgsp_cmdline_stem(cbuf, (size_t)nr, out, cap)) return;
        }
    }

    if (best[0]) {
        auto_pgsp_sanitize_stem(best, out, cap);
    } else {
        snprintf(out, cap, "default");
    }
}

static int auto_pgsp_load_replay_file(const char *path) {
    if (!path || !path[0]) return 0;
    int pfd = open(path, O_RDONLY | O_CLOEXEC);
    if (pfd < 0) return 0;
    int ok = 0;
    struct stat pst;
    if (fstat(pfd, &pst) == 0 && pst.st_size >= (off_t)sizeof(PgspFileHeader)) {
        size_t fsz = (size_t)pst.st_size;
        void *pmap = mmap(NULL, fsz, PROT_READ, MAP_PRIVATE, pfd, 0);
        if (pmap != MAP_FAILED) {
            const PgspFileHeader *hdr = (const PgspFileHeader *)pmap;
            if (hdr->magic == PGSP_MAGIC && hdr->version == PGSP_VERSION &&
                hdr->num_entries > 0 &&
                exe_build_id[0] != '\0' &&
                strncmp(hdr->build_id, exe_build_id, 64) == 0 &&
                sizeof(PgspFileHeader) + (size_t)hdr->num_entries * sizeof(PgspArenaEntry) <= fsz) {
                pgsp_file_base   = (const uint8_t *)pmap;
                pgsp_file_size   = fsz;
                pgsp_entries     = (const PgspArenaEntry *)((const uint8_t *)pmap + sizeof(PgspFileHeader));
                pgsp_num_entries = hdr->num_entries;
                ok = 1;
            } else {
                munmap(pmap, fsz);
            }
        }
    }
    close(pfd);
    return ok;
}

static void auto_pgsp_try_attach_existing_arenas(void) {
    if (!pgsp_entries) return;
    uint16_t na = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);
    for (uint16_t a = 0; a < na; a++) {
        if (arenas[a].is_nursery || arena_sym_start[a] == 0) continue;
        if (__atomic_load_n(&arena_pgsp_active[a], __ATOMIC_ACQUIRE)) continue;
        futex_lock(&arenas[a].lock);
        if (!__atomic_load_n(&arena_pgsp_active[a], __ATOMIC_ACQUIRE) &&
            arenas[a].live_pages == 0U) {
            pgsp_setup_replay_arena(a, arena_sym_start[a]);
        }
        futex_unlock(&arenas[a].lock);
    }
}

static void hook_map_load_data(void *map_ptr, void *deser, const void *gms, void *observer) {
    // Tear down any state from a previously loaded map
    if (__atomic_load_n(&pgsp_rec_active, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&pgsp_rec_active, 0, __ATOMIC_RELEASE);
    }
    pgsp_teardown_replay_all();

    char dir[2048];
    auto_pgsp_resolve_dir(dir, sizeof(dir));
    if (auto_pgsp_ensure_dir(dir) != 0) {
        snprintf(dir, sizeof(dir), "/tmp/factorio_alloc");
        (void)auto_pgsp_ensure_dir(dir);
    }

    char stem[128];
    auto_pgsp_detect_save_stem(stem, sizeof(stem));

    char path[4096];
    auto_pgsp_build_path(dir, stem, exe_build_id, path, sizeof(path));

    if (auto_pgsp_load_replay_file(path)) {
        snprintf(cfg_pgsp_replay_buf, sizeof(cfg_pgsp_replay_buf), "%s", path);
        cfg_pgsp_replay = cfg_pgsp_replay_buf;
        cfg_pgsp_record = NULL;
        auto_pgsp_try_attach_existing_arenas();
        if (cfg_stats) {
            char msg[512];
            int n = snprintf(msg, sizeof(msg),
                "[FA AUTO-PGSP] replay hit (%u arenas) <- %s\n",
                pgsp_num_entries, path);
            fa_write_stderr_sn(msg, sizeof(msg), n);
        }
    } else {
        snprintf(cfg_pgsp_record_buf, sizeof(cfg_pgsp_record_buf), "%s", path);
        cfg_pgsp_record = cfg_pgsp_record_buf;
        cfg_pgsp_replay = NULL;
        if (!pgsp_slab_ord) {
            void *tab = mmap(NULL, (size_t)MAX_PAGES * sizeof(uint32_t *),
                             PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            if (tab != MAP_FAILED) {
                __atomic_store_n(&pgsp_slab_ord, (uint32_t **)tab, __ATOMIC_RELEASE);
            }
        }
        if (pgsp_slab_ord) {
            futex_lock(&pgsp_rec_lock);
            pgsp_reset_record_state_locked();
            futex_unlock(&pgsp_rec_lock);
            __atomic_store_n(&pgsp_rec_active, 1, __ATOMIC_RELEASE);
            install_pgsp_hooks();
            if (cfg_stats) {
                char msg[512];
                int n = snprintf(msg, sizeof(msg),
                    "[FA AUTO-PGSP] miss -> recording (ticks %d..%d stride %d) -> %s\n",
                    cfg_pgsp_start, cfg_pgsp_end, cfg_pgsp_stride, path);
                fa_write_stderr_sn(msg, sizeof(msg), n);
            }
        }
    }

    ((fa_map_load_fn)orig_map_load_raw)(map_ptr, deser, gms, observer);
}

static void install_auto_pgsp_hook(void) {
    if (!cfg_target_proc || cfg_pgsp_auto <= 0 || cfg_pgsp_record || cfg_pgsp_replay) return;
    if (!fa_map_load.valid) {
        if (cfg_stats) {
            static const char msg[] = "[FA AUTO-PGSP] warn: Map::loadData not discovered, auto-pgsp disabled\n";
            fa_write_stderr(msg, sizeof(msg) - 1);
        }
        return;
    }
    if (install_trampoline_auto(fa_map_load.addr, fa_map_load.func_len,
                                (void *)&hook_map_load_data, &orig_map_load_raw)) {
        auto_pgsp_hook_active = 1;
        if (cfg_stats) {
            static const char msg[] = "[FA AUTO-PGSP] Map::loadData hook active (opt-in FA_PGSP_AUTO=1)\n";
            fa_write_stderr(msg, sizeof(msg) - 1);
        }
    } else if (cfg_stats) {
        static const char msg[] = "[FA AUTO-PGSP] warn: Map::loadData prologue rejected, hook skipped\n";
        fa_write_stderr(msg, sizeof(msg) - 1);
    }
}
