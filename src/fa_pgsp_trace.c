// Manual two-pass recording only. All writes to the trace are serialized by
// pgsp_rec_lock. Keep visit order even when PGSP already ranked the ordinal.
#define PGSP_TRACE_CAP (1U << 24)
enum { TRACE_CBM = FA_MAX_EOL_LISTS, TRACE_TLM, TRACE_ENM, TRACE_FFM, TRACE_HBM };

typedef struct {
    uint32_t ord, position; // EOL position associates a child with its parent
    uint16_t entry, consumer; // entry is a temporary arena ID until emission
    uint8_t surface, sample, wave, min_wave;
} PgspVisit;

_Static_assert(sizeof(PgspVisit) == 16, "PGT1 event");
static struct {
    PgspVisit *events;
    uint32_t count, position, sample_start;
    uint16_t consumer, surface;
    uint8_t sample, active, limit, full;
} pgsp_trace;

// IEEE CRC-32, also used by the offline tools via zlib.crc32. This checks
// accidental file mix-ups. All indexes still require independent validation.
static uint32_t pgsp_crc32(const void *data, size_t bytes) {
    uint32_t table[256];
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int j = 0; j < 8; j++) c = (c >> 1) ^ ((c & 1U) ? 0xedb88320U : 0U);
        table[i] = c;
    }
    const uint8_t *p = data;
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < bytes; i++) crc = (crc >> 8) ^ table[(crc ^ p[i]) & 255U];
    return ~crc;
}

static void pgsp_trace_begin(uint32_t tick, uint16_t consumer) {
    pgsp_trace.active = 0;
    if (!pgsp_trace.limit || pgsp_trace.full || tick < (uint32_t)cfg_pgsp_start) return;
    uint32_t sample = 1U + (tick - (uint32_t)cfg_pgsp_start) / (uint32_t)cfg_pgsp_stride;
    if (sample > pgsp_trace.limit || sample < pgsp_trace.sample) return;
    if (!pgsp_trace.events) {
        void *mem = mmap(NULL, PGSP_TRACE_CAP * sizeof(PgspVisit), PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (mem == MAP_FAILED) {
            pgsp_trace.limit = 0;
            return;
        }
        pgsp_trace.events = mem;
    }
    if (sample != pgsp_trace.sample) {
        pgsp_trace.sample = (uint8_t)sample;
        pgsp_trace.sample_start = pgsp_trace.count;
        pgsp_trace.surface = 0;
    }
    if (consumer < FA_MAX_EOL_LISTS) {
        if (pgsp_trace.surface >= 255U) return;
        pgsp_trace.surface++;
    }
    pgsp_trace.position = 0;
    pgsp_trace.consumer = consumer;
    pgsp_trace.active = 1;
}

static inline void pgsp_trace_add(uint16_t aid, uint32_t ord, uint8_t wave) {
    if (!pgsp_trace.active) return;
    if (pgsp_trace.count == PGSP_TRACE_CAP) {
        pgsp_trace.active = 0;
        pgsp_trace.full = 1;
        pgsp_trace.count = pgsp_trace.sample_start; // discard incomplete sample
        return;
    }
    uint8_t surface = pgsp_trace.consumer < FA_MAX_EOL_LISTS ? (uint8_t)pgsp_trace.surface : 0;
    pgsp_trace.events[pgsp_trace.count++] = (PgspVisit){
        ord, pgsp_trace.position, aid, pgsp_trace.consumer, surface, pgsp_trace.sample, wave, 0
    };
}

static int write_all(int fd, const void *buf, size_t len);

static int pgsp_trace_write(const uint8_t *emit, uint32_t profile_crc) {
    uint16_t index[MAX_ARENAS], next = 0;
    uint16_t na = __atomic_load_n(&next_arena, __ATOMIC_ACQUIRE);
    for (uint16_t a = 0; a < na; a++) {
        index[a] = emit[a] ? next++ : UINT16_MAX;
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < pgsp_trace.count; i++) {
        PgspVisit v = pgsp_trace.events[i];
        if (v.entry != UINT16_MAX) {
            uint16_t aid = v.entry;
            if (aid >= na || index[aid] == UINT16_MAX || pgsp_arena_is_chunk[aid]) continue;
            v.min_wave = pgsp_min_wave[aid][v.ord];
            v.entry = index[aid];
        }
        pgsp_trace.events[n++] = v;
    }
    if (!n) return 0;
    char path[sizeof(cfg_pgsp_record_buf) + 8], tmp[sizeof(path) + 32];
    int len = snprintf(path, sizeof(path), "%s.trace", cfg_pgsp_record);
    if (len <= 0 || (size_t)len >= sizeof(path)) return 0;
    len = snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
    if (len <= 0 || (size_t)len >= sizeof(tmp)) return 0;
    size_t bytes = n * sizeof(PgspVisit);
    uint32_t header[] = { 0x31544750U, profile_crc, n, pgsp_crc32(pgsp_trace.events, bytes) }; // PGT1
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return 0;
    int ok = !write_all(fd, header, sizeof(header)) && !write_all(fd, pgsp_trace.events, bytes);
    if (close(fd) != 0 || !ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return 0;
    }
    if (cfg_stats) {
        char msg[128];
        int m = snprintf(msg, sizeof(msg), "[FA PGSP] trace events=%u capped=%u profile_crc=%08x\n",
                         n, pgsp_trace.full, profile_crc);
        fa_write_stderr_sn(msg, sizeof(msg), m);
    }
    return 1;
}

static void pgsp_trace_reset(void) {
    if (pgsp_trace.events) munmap(pgsp_trace.events, PGSP_TRACE_CAP * sizeof(PgspVisit));
    memset(&pgsp_trace, 0, sizeof(pgsp_trace));
}
