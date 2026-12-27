// Optional offline checks use a private, non-executable image. Keep PT_LOAD
// spacing so that RIP-relative references have the same meaning as at startup.
#ifndef FA_TEST_FACTORIO_IMAGE_H
#define FA_TEST_FACTORIO_IMAGE_H

#include <elf.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    uint8_t *image;
    size_t size;
    const uint8_t *file;
    size_t file_size;
    const Elf64_Sym *symbols;
    size_t count;
    const char *names;
} TestImage;

static int load_factorio_image(TestImage *out) {
    const char *path = getenv("FA_TEST_FACTORIO");
    if (!path || !*path) return 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0) { perror(path); exit(1); }
    struct stat st;
    if (fstat(fd, &st) || st.st_size < (off_t)sizeof(Elf64_Ehdr)) goto invalid;
    size_t size = (size_t)st.st_size;
    const uint8_t *file = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (file == MAP_FAILED) { perror("mmap"); exit(1); }
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)file;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS64 ||
        eh->e_machine != EM_X86_64 || eh->e_shentsize != sizeof(Elf64_Shdr) ||
        eh->e_phentsize != sizeof(Elf64_Phdr) ||
        eh->e_phoff > size || eh->e_phnum > (size - eh->e_phoff) / sizeof(Elf64_Phdr) ||
        eh->e_shoff > size || eh->e_shnum > (size - eh->e_shoff) / sizeof(Elf64_Shdr)) goto invalid;
    const Elf64_Shdr *sh = (const Elf64_Shdr *)(file + eh->e_shoff);
    const Elf64_Shdr *sym = NULL;
    for (uint16_t i = 0; i < eh->e_shnum; i++) {
        if (sh[i].sh_type == SHT_SYMTAB) { sym = &sh[i]; break; }
    }
    if (!sym || sym->sh_link >= eh->e_shnum || sym->sh_entsize != sizeof(Elf64_Sym) ||
        sym->sh_offset > size || sym->sh_size > size - sym->sh_offset) goto invalid;
    const Elf64_Shdr *str = &sh[sym->sh_link];
    if (str->sh_type != SHT_STRTAB || !str->sh_size || str->sh_offset > size ||
        str->sh_size > size - str->sh_offset || file[str->sh_offset + str->sh_size - 1]) goto invalid;

    const Elf64_Phdr *ph = (const Elf64_Phdr *)(file + eh->e_phoff);
    size_t span = 0;
    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        if (ph[i].p_offset > size || ph[i].p_filesz > size - ph[i].p_offset ||
            ph[i].p_vaddr > size || ph[i].p_filesz > size - ph[i].p_vaddr) goto invalid;
        size_t end = ph[i].p_vaddr + ph[i].p_filesz;
        if (end > span) span = end;
    }
    if (!span) goto invalid;
    uint8_t *image = mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (image == MAP_FAILED) { perror("mmap"); exit(1); }
    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_LOAD && ph[i].p_filesz) {
            memcpy(image + ph[i].p_vaddr, file + ph[i].p_offset, ph[i].p_filesz);
        }
    }
    *out = (TestImage){image, span, file, size, (const Elf64_Sym *)(file + sym->sh_offset),
                       sym->sh_size / sizeof(Elf64_Sym), (const char *)(file + str->sh_offset)};
    for (size_t i = 0; i < out->count; i++) {
        const Elf64_Sym *s = &out->symbols[i];
        if (s->st_name >= str->sh_size) goto invalid;
        if (ELF64_ST_TYPE(s->st_info) == STT_FUNC &&
            (s->st_value > span || s->st_size > span - s->st_value)) goto invalid;
    }
    return 1;

invalid:
    fprintf(stderr, "Invalid Factorio 2.1.28 ELF or missing symbols in %s\n", path);
    exit(1);
}

static void unload_factorio_image(TestImage *im) {
    munmap(im->image, im->size);
    munmap((void *)im->file, im->file_size);
}
#endif
