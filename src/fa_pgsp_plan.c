// PGH1 is a read-only reverse index into a bounded Scout hint stream.
// Only manual replay owns these mappings. They live for the process lifetime.
#define PGSP_PLAN_SURFACES 64U
#define PGSP_PLAN_HINTS (1U << 22)

typedef struct {
    uint32_t magic, profile_crc, surfaces, hints, body_crc;
} PgspPlanHeader;

typedef struct {
    uint32_t end, counts[FA_MAX_EOL_LISTS];
} PgspPlanSurface;

typedef struct {
    uint32_t entry, slot, dest;
} PgspPlanRef;

typedef struct {
    uint32_t begin, end;
} PgspPlanSpan;

_Static_assert(sizeof(PgspPlanHeader) == 20 && sizeof(PgspPlanSurface) == 1028 &&
               sizeof(PgspPlanRef) == 12, "PGH1 layout");

static struct {
    const PgspPlanHeader *header;
    const PgspPlanSurface *surfaces;
    const PgspPlanRef *refs;
    PgspPlanSpan *slabs;   // indexed by slab head, owned by allocating arena
    uint32_t *lines;       // pool-relative cache line + 1, zero means unavailable
    uint64_t duration[PGSP_PLAN_SURFACES];
    unsigned long long issued, missing, unmatched;
} pgsp_plan;

static int pgsp_plan_validate(const PgspPlanHeader *h, size_t bytes) {
    if (bytes < sizeof(*h) || h->magic != 0x31484750U ||
        !h->surfaces || h->surfaces > PGSP_PLAN_SURFACES ||
        !h->hints || h->hints > PGSP_PLAN_HINTS ||
        bytes != sizeof(*h) + h->surfaces * sizeof(PgspPlanSurface) + h->hints * sizeof(PgspPlanRef) ||
        !pgsp_entries || pgsp_num_entries > MAX_ARENAS ||
        pgsp_crc32(h + 1, bytes - sizeof(*h)) != h->body_crc ||
        pgsp_crc32(pgsp_file_base, pgsp_file_size) != h->profile_crc) return 0;
    const PgspPlanSurface *s = (const PgspPlanSurface *)(h + 1);
    uint32_t prev = 0;
    for (uint32_t i = 0; i < h->surfaces; i++) {
        if (s[i].end <= prev || s[i].end > h->hints) return 0;
        prev = s[i].end;
        uint64_t total = 0;
        for (size_t j = 0; j < FA_MAX_EOL_LISTS; j++) total += s[i].counts[j];
        if (total < 128) return 0;
    }
    if (prev != h->hints) return 0;

    const PgspPlanRef *r = (const PgspPlanRef *)(s + h->surfaces);
    uint8_t *seen = mmap(NULL, h->hints, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (seen == MAP_FAILED) return 0;
    int ok = 1;
    for (uint32_t i = 0; i < h->hints; i++) {
        if (r[i].entry >= pgsp_num_entries ||
            r[i].slot >= pgsp_entries[r[i].entry].ranked_cnt ||
            r[i].slot >= pgsp_entries[r[i].entry].total_ord ||
            r[i].dest >= h->hints || seen[r[i].dest] ||
            (i && (r[i].entry < r[i-1].entry ||
                   (r[i].entry == r[i-1].entry && r[i].slot < r[i-1].slot)))) {
            ok = 0;
            break;
        }
        seen[r[i].dest] = 1;
    }
    munmap(seen, h->hints);
    return ok;
}

static int pgsp_plan_load(const char *path) {
    if (!pgsp_entries || !pool_total_pages || pgsp_plan.header) return 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return 0;
    struct stat st;
    size_t max = sizeof(PgspPlanHeader) + PGSP_PLAN_SURFACES * sizeof(PgspPlanSurface) +
                 PGSP_PLAN_HINTS * sizeof(PgspPlanRef);
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || (size_t)st.st_size > max) {
        close(fd);
        return 0;
    }
    size_t bytes = (size_t)st.st_size;
    // Snapshot the input. Concurrent file writes cannot alter validated indexes.
    PgspPlanHeader *h = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (h == MAP_FAILED) {
        close(fd);
        return 0;
    }
    size_t done = 0;
    while (done < bytes) {
        ssize_t n = read(fd, (uint8_t *)h + done, bytes - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += (size_t)n;
    }
    close(fd);
    if (done != bytes || !pgsp_plan_validate(h, bytes) || mprotect(h, bytes, PROT_READ)) {
        munmap(h, bytes);
        return 0;
    }
    size_t spans = (size_t)pool_total_pages * sizeof(PgspPlanSpan);
    size_t lines = (size_t)h->hints * sizeof(uint32_t);
    void *m = mmap(NULL, spans + lines, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) {
        munmap(h, bytes);
        return 0;
    }
    pgsp_plan.surfaces = (const PgspPlanSurface *)(h + 1);
    pgsp_plan.refs = (const PgspPlanRef *)(pgsp_plan.surfaces + h->surfaces);
    pgsp_plan.slabs = m;
    pgsp_plan.lines = (uint32_t *)((uint8_t *)m + spans);
    pgsp_plan.header = h;
    return 1;
}

static void pgsp_plan_configure(void) {
    if (!cfg_target_proc || !cfg_scout) return;
    const char *path = getenv("FA_SCOUT_PLAN");
    if (!path || !*path) return;
    // A requested plan must never silently select the live pointer walker.
    if (!cfg_pgsp_replay || cfg_scout > 2 || cfg_scout_threads != 1 || cfg_scout_mgr ||
        cfg_scout_pipe || cfg_keepalive || cfg_fb_budget || !pgsp_plan_load(path)) {
        cfg_scout = 0;
        if (cfg_stats) {
            static const char warn[] = "[FA SCOUT PLAN] rejected file or settings, Scout disabled\n";
            fa_write_stderr(warn, sizeof(warn) - 1);
        }
    }
}

// One binary search per minted slab, no extra per-allocation work. Use the
// actual stride and color. The allocator never reads a slot from the plan.
static void pgsp_plan_mint(uint32_t entry, uint32_t first, uint32_t count,
                           uint32_t head, uint32_t bias, uint32_t stride) {
    const PgspPlanRef *refs = pgsp_plan.refs;
    uint32_t lo = 0, hi = pgsp_plan.header->hints;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (refs[mid].entry < entry || (refs[mid].entry == entry && refs[mid].slot < first)) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    const size_t base = ((size_t)head << PAGE_SHIFT) + bias;
    uint32_t i = lo;
    for (; i < pgsp_plan.header->hints && refs[i].entry == entry && refs[i].slot - first < count; i++) {
        size_t off = base + (size_t)(refs[i].slot - first) * stride;
        __atomic_store_n(&pgsp_plan.lines[refs[i].dest], (uint32_t)(off >> 6) + 1U, __ATOMIC_RELEASE);
    }
    if (i > lo) pgsp_plan.slabs[head] = (PgspPlanSpan){lo, i};
}

// Called before returning pages to the pool, including ordinary post-replay
// slab recycling. A concurrent reader can only issue a non-faulting hint.
static void pgsp_plan_release(uint32_t head) {
    if (!pgsp_plan.header) return;
    PgspPlanSpan span = pgsp_plan.slabs[head];
    if (span.end) {
        for (uint32_t i = span.begin; i < span.end; i++) {
            __atomic_store_n(&pgsp_plan.lines[pgsp_plan.refs[i].dest], 0U, __ATOMIC_RELEASE);
        }
        pgsp_plan.slabs[head] = (PgspPlanSpan){0, 0};
    }
}
