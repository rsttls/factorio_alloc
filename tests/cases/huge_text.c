// FA_HUGE_TEXT at startup. The code, constants and RELRO data below are 5 MiB each,
// so every segment has a whole 2 MiB range to remap. Each mode runs in a fresh
// process that compares its memory with the file and looks at the mappings.
#include "common.h"
#include "fail_syscall.h"

#include <elf.h>
#include <sys/auxv.h>

#define ADDS  1310720
#define WORDS 655360
#define HUGE  ((uintptr_t)2 << 20)

// Every instruction adds 1 to rax, so the result shows that all of them ran
extern uint64_t big_code(void);
__asm__(".pushsection .text\n"
        ".balign 64\n.type big_code,@function\nbig_code:\nxor %eax, %eax\n"
        ".fill 1310720, 4, 0x01c08348\nret\n.size big_code,.-big_code\n.popsection\n");

extern const uint64_t big_const[WORDS];
__asm__(".pushsection .rodata\n"
        ".balign 64\nbig_const:\n.set n, 0\n.rept 655360\n.quad n * 2654435761\n.set n, n + 1\n.endr\n.popsection\n");

// The pointer at the end needs a relocation, the rest is constant
typedef struct {
    uint64_t words[WORDS];
    uint64_t (*fn)(void);
} BigRelro;
extern const BigRelro big_relro;
__asm__(".pushsection .data.rel.ro.big, \"aw\", @progbits\n"
        ".balign 64\nbig_relro:\n.set n, 0\n.rept 655360\n.quad n * 40503\n.set n, n + 1\n.endr\n"
        ".quad big_code\n.popsection\n");

enum { NO_HUGE_PAGE = 3 };

typedef struct {
    char perms[5];
    unsigned long inode;
    long huge_kb;
} Mapping;

static Mapping mapping_of(uintptr_t addr) {
    Mapping m;
    memset(&m, 0, sizeof(m));
    FILE *f = fopen("/proc/self/smaps", "r");
    REQUIRE(f, "cannot open /proc/self/smaps");
    char line[512];
    int inside = 0;
    while (fgets(line, sizeof(line), f)) {
        unsigned long s = 0, e = 0, inode = 0;
        char perms[5];
        long kb = 0;
        if (sscanf(line, "%lx-%lx %4s %*s %*s %lu", &s, &e, perms, &inode) == 4) {
            inside = addr >= s && addr < e;
            if (inside) {
                memcpy(m.perms, perms, sizeof(perms));
                m.inode = inode;
            }
        } else if (inside && sscanf(line, "AnonHugePages: %ld kB", &kb) == 1) {
            m.huge_kb = kb;
        }
    }
    fclose(f);
    return m;
}

static uintptr_t load_bias(const Elf64_Phdr *ph) {
    for (unsigned long i = 0; i < getauxval(AT_PHNUM); i++) {
        if (ph[i].p_type == PT_PHDR) return (uintptr_t)ph - ph[i].p_vaddr;
    }
    return 0;
}

static int in_code_segment(const void *p) {
    const Elf64_Phdr *ph = (const Elf64_Phdr *)getauxval(AT_PHDR);
    uintptr_t addr = (uintptr_t)p - load_bias(ph);
    for (unsigned long i = 0; i < getauxval(AT_PHNUM); i++) {
        if (ph[i].p_type == PT_LOAD && (ph[i].p_flags & PF_X) && addr - ph[i].p_vaddr < ph[i].p_memsz) return 1;
    }
    return 0;
}

// Segments that are never written must still match the file byte for byte
static void check_segments(void) {
    int fd = open("/proc/self/exe", O_RDONLY);
    off_t size = lseek(fd, 0, SEEK_END);
    REQUIRE(fd >= 0 && size > 0, "cannot open /proc/self/exe");
    const uint8_t *file = (const uint8_t *)mmap(NULL, (size_t)size, PROT_READ, MAP_PRIVATE, fd, 0);
    REQUIRE(file != MAP_FAILED, "cannot map /proc/self/exe");
    const Elf64_Phdr *ph = (const Elf64_Phdr *)getauxval(AT_PHDR);
    uintptr_t bias = load_bias(ph);
    int checked = 0;
    for (unsigned long i = 0; i < getauxval(AT_PHNUM); i++) {
        if (ph[i].p_type != PT_LOAD || (ph[i].p_flags & PF_W)) continue;
        CHECK(memcmp((const void *)(bias + ph[i].p_vaddr), file + ph[i].p_offset, ph[i].p_filesz) == 0,
              "segment %lu differs from the file", i);
        checked++;
    }
    CHECK(checked >= 1, "no read only segment found");
    munmap((void *)(uintptr_t)file, (size_t)size);
    close(fd);
}

static void check_contents(const char *where) {
    CHECK(big_code() == ADDS, "%s: big_code returned %lu", where, (unsigned long)big_code());
    CHECK(big_relro.fn == big_code, "%s: relocated pointer is wrong", where);
    size_t bad = 0;
    for (size_t i = 0; i < WORDS; i++) {
        bad += big_const[i] != i * 2654435761U;
        bad += big_relro.words[i] != i * 40503U;
    }
    CHECK(bad == 0, "%s: %zu wrong words", where, bad);
}

// With refused set the kernel turns the remap down, then every mapping has to stay
static int check_mode(int mode, int refused) {
    // Some linkers put the constants next to the code
    int mixed = in_code_segment(big_const);
    const struct {
        const char *name;
        const void *start;
        const char *perms;
        int from_mode;
    } parts[] = {
        { "code",      (const void *)(uintptr_t)&big_code, "r-xp", 1 },
        { "constants", big_const,                          mixed ? "r-xp" : "r--p", mixed ? 1 : 2 },
        { "RELRO",     &big_relro,                         "r--p", 2 },
    };
    int missing = 0;
    for (int i = 0; i < 3; i++) {
        Mapping m = mapping_of(((uintptr_t)parts[i].start + HUGE - 1) & ~(HUGE - 1));
        printf("huge_text: mode %d %-9s %s %s, %ld KiB in huge pages\n", mode, parts[i].name, m.perms,
               m.inode ? "file" : "anonymous", m.huge_kb);
        CHECK(!strcmp(m.perms, parts[i].perms), "%s is mapped %s", parts[i].name, m.perms);
        if (refused || mode < parts[i].from_mode) {
            CHECK(m.inode != 0, "FA_HUGE_TEXT=%d remapped %s", mode, parts[i].name);
        } else if (m.inode != 0) {
            missing = 1;
        } else {
            CHECK(m.huge_kb >= 2048, "remapped %s has %ld KiB in huge pages", parts[i].name, m.huge_kb);
        }
    }
    check_contents("at startup");
    check_segments();
    fflush(stdout);
    pid_t pid = fork();
    REQUIRE(pid >= 0, "fork");
    if (pid == 0) {
        check_contents("after fork");
        _exit(test_failures ? 1 : 0);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "child ended with status %#x", st);
    heap_check("huge_text");
    if (test_failures) return 1;
    return missing ? NO_HUGE_PAGE : 0;
}

enum { ALLOWED, NO_COLLAPSE, NO_MREMAP };

static int run_mode(const char *self, const char *lib, int mode, int refuse) {
    char arg[16];
    snprintf(arg, sizeof(arg), "%d", mode);
    fflush(stdout);
    pid_t pid = fork();
    REQUIRE(pid >= 0, "fork");
    if (pid == 0) {
        setenv("LD_PRELOAD", lib, 1);
        setenv("FA_FORCE_INIT", "1", 1);
        setenv("FA_HUGE_TEXT", arg, 1);
        if (refuse == NO_COLLAPSE && !fail_syscall(__NR_madvise, MADV_COLLAPSE)) _exit(0);
        if (refuse == NO_MREMAP && !fail_syscall(__NR_mremap, -1)) _exit(0);
        execl(self, self, arg, refuse ? "refused" : (char *)NULL, (char *)NULL);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    CHECK(WIFEXITED(st), "mode %d was killed by signal %d", mode, WTERMSIG(st));
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

int main(int argc, char **argv) {
    if (argc > 1) return check_mode(atoi(argv[1]), argc > 2);
    const char *lib = malloc_library();
    if (!lib) {
        printf("huge_text: needs the allocator in LD_PRELOAD, skipping\n");
        return test_finish("huge_text");
    }
    for (int mode = 0; mode <= 2; mode++) {
        int r = NO_HUGE_PAGE, works = 1;
        // The allocator asks once, the kernel can be short of free 2 MiB pages just then
        for (int i = 0; i < 10 && r == NO_HUGE_PAGE && works; i++) {
            r = run_mode(argv[0], lib, mode, ALLOWED);
            if (r == NO_HUGE_PAGE) works = thp_collapse_works();
        }
        if (r == NO_HUGE_PAGE && !works) printf("huge_text: no 2 MiB pages from this kernel, mode %d not checked\n", mode);
        else CHECK(r == 0, "FA_HUGE_TEXT=%d exited with %d", mode, r);
    }
    printf("huge_text: without MADV_COLLAPSE\n");
    CHECK(run_mode(argv[0], lib, 2, NO_COLLAPSE) == 0, "segments changed without MADV_COLLAPSE");
    printf("huge_text: without mremap\n");
    CHECK(run_mode(argv[0], lib, 2, NO_MREMAP) == 0, "segments changed without mremap");
    return test_finish("huge_text");
}
