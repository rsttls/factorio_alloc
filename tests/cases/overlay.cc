// Overlays and other preloaded libraries replace functions that the allocator calls.
// The replacements sit in this program, it comes before every preloaded library.
#include "common.h"

#include <cstdarg>
#include <new>
#include <sys/syscall.h>

// MangoHud calls the real dlsym from its library. RTLD_NEXT then finds the functions
// of the allocator again, which must not end in a loop.
static int dlsym_calls;

extern "C" void *dlsym(void *handle, const char *name) noexcept {
    typedef void *(*Real)(void *, const char *);
    static Real real = (Real)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
    void *p = real(handle, name);
    __atomic_add_fetch(&dlsym_calls, 1, __ATOMIC_RELAXED); // no tail call
    return p;
}

// The allocator opens files while it starts, so these blocks come in the middle of that
static char *early[3];
static int early_zeroed;

extern "C" int open(const char *path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    int mode = (flags & O_CREAT) ? va_arg(ap, int) : 0;
    va_end(ap);
    if (!early[0]) {
        early[0] = (char *)malloc(1000);
        early[1] = (char *)calloc(10, 100);
        early[2] = (char *)aligned_alloc(256, 1024);
        early_zeroed = 1;
        for (int i = 0; i < 1000; i++) early_zeroed &= early[1][i] == 0;
        for (int k = 0; k < 3; k++) fill_pattern(early[k], 1000, (uint64_t)k);
    }
    free(realloc(malloc(10), 100000));
    return (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode);
}

static void early_blocks() {
    CHECK(early[0] != nullptr || !malloc_library(), "the allocator opened no file before main");
    int fd = open("/dev/null", O_RDONLY);
    CHECK(fd >= 0, "open failed");
    close(fd);
    CHECK(early_zeroed, "calloc returned dirty memory");
    CHECK(((uintptr_t)early[2] & 255) == 0, "aligned block at %p", (void *)early[2]);
    for (int k = 0; k < 3; k++) {
        CHECK(malloc_usable_size(early[k]) >= 1000, "usable size of block %d is %zu", k, malloc_usable_size(early[k]));
    }
    early[0] = (char *)realloc(early[0], 200000);
    REQUIRE(early[0] != nullptr, "growing realloc failed");
    for (int k = 0; k < 3; k++) {
        CHECK(check_pattern(early[k], 1000, (uint64_t)k) == SIZE_MAX, "block %d corrupted", k);
    }
    early[1] = (char *)realloc(early[1], 10);
    for (char *p : early) free(p);
}

static int prepared, in_parent, in_child;
static void on_prepare() { prepared++; }
static void on_parent() { in_parent++; }
static void on_child() { in_child++; }

static void fork_handlers() {
    int rc = pthread_atfork(on_prepare, on_parent, on_child);
    REQUIRE(rc == 0, "pthread_atfork returned %d", rc);
    pid_t pid = fork();
    REQUIRE(pid >= 0, "fork failed");
    if (pid == 0) _exit(prepared == 1 && in_parent == 0 && in_child == 1 ? 0 : 1);
    int status = -1;
    waitpid(pid, &status, 0);
    CHECK(status == 0, "handlers did not run in the child, status 0x%x", status);
    CHECK(prepared == 1 && in_parent == 1 && in_child == 0, "handlers ran %d %d %d times", prepared, in_parent, in_child);
}

static int handler_calls;

static void handler_gives_up() {
    if (++handler_calls == 3) std::set_new_handler(nullptr);
}

static volatile size_t huge_size = (size_t)1 << 50;

static void nothrow_new() {
    for (int form = 0; form < 4; form++) {
        handler_calls = 0;
        std::set_new_handler(handler_gives_up);
        void *p = &handler_calls;
        switch (form) {
        case 0: p = ::operator new(huge_size, std::nothrow); break;
        case 1: p = ::operator new[](huge_size, std::nothrow); break;
        case 2: p = ::operator new(huge_size, std::align_val_t(256), std::nothrow); break;
        case 3: p = ::operator new[](huge_size, std::align_val_t(256), std::nothrow); break;
        }
        std::set_new_handler(nullptr);
        CHECK(p == nullptr && handler_calls == 3, "new form %d returned %p after %d handler calls", form, p, handler_calls);
    }
}

int main() {
    early_blocks();
    // The next malloc behind the hook is the one in use
    void *next = dlsym(RTLD_NEXT, "malloc");
    CHECK(next == (void *)&malloc && dlsym(RTLD_DEFAULT, "dlsym") == (void *)&dlsym, "the dlsym hook has no effect");
    fork_handlers();
    nothrow_new();
    heap_check("overlay end");
    return test_finish("overlay");
}
