typedef void (*eol_ent_update_fn)(void *);

static uint32_t fa_eol_inserter_loop(void *sent, void **iter_ptr) {
    eol_ent_update_fn upd = (eol_ent_update_fn)(exe_load_bias + 0x1c5b7b0ULL);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    const int is_nta = (cfg_eol_opt == 2);
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            const uint8_t *es1 = *(const uint8_t *const *)(e1 + 0x258);
            if (es1) {
                __builtin_prefetch(es1 + 0x00, 0, 3);
                __builtin_prefetch(es1 + 0x40, 0, 3);
            }
            const uint8_t *cb1 = *(const uint8_t *const *)(e1 + 0x260);
            if (cb1) __builtin_prefetch(cb1 + 0x1c0, 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x1d0), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x198), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x1f8), 0, 3);
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                if (is_nta) {
                    __builtin_prefetch(e2 + 0x040, 0, 0);
                    __builtin_prefetch(e2 + 0x140, 0, 0);
                    __builtin_prefetch(e2 + 0x180, 0, 0);
                    __builtin_prefetch(e2 + 0x1c0, 0, 0);
                    __builtin_prefetch(e2 + 0x240, 0, 0);
                    __builtin_prefetch(e2 + 0x280, 0, 0);
                } else {
                    __builtin_prefetch(e2 + 0x040, 0, 3);
                    __builtin_prefetch(e2 + 0x140, 0, 3);
                    __builtin_prefetch(e2 + 0x180, 0, 3);
                    __builtin_prefetch(e2 + 0x1c0, 0, 3);
                    __builtin_prefetch(e2 + 0x240, 0, 3);
                    __builtin_prefetch(e2 + 0x280, 0, 3);
                }
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x040, 0, 3);
                __builtin_prefetch(e1 + 0x180, 0, 3);
                __builtin_prefetch(e1 + 0x240, 0, 3);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_assembler_loop(void *sent, void **iter_ptr) {
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            const uint8_t *es1 = *(const uint8_t *const *)(e1 + 0x1f0);
            if (es1) {
                __builtin_prefetch(es1 + 0x00, 0, 3);
                __builtin_prefetch(es1 + 0x40, 0, 3);
            }
            __builtin_prefetch(*(const void *const *)(e1 + 0x150), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x178), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x2f0), 0, 3);
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x000, 0, 3);
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                __builtin_prefetch(e2 + 0x200, 0, 3);
                __builtin_prefetch(e2 + 0x240, 0, 3);
                __builtin_prefetch(e2 + 0x280, 0, 3);
                __builtin_prefetch(e2 + 0x2c0, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x000, 0, 3);
                __builtin_prefetch(e1 + 0x140, 0, 3);
                __builtin_prefetch(e1 + 0x240, 0, 3);
            }
        }
        uint8_t *ent = (uint8_t *)cur - 0xb8;
        const uintptr_t *vt = *(const uintptr_t *const *)ent;
        ((eol_ent_update_fn)vt[0x12d8 / 8])(ent);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_furnace_loop(void *sent, void **iter_ptr) {
    eol_ent_update_fn upd = (eol_ent_update_fn)(exe_load_bias + 0x25fd5b0ULL);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            const uint8_t *es1 = *(const uint8_t *const *)(e1 + 0x1f0);
            if (es1) {
                __builtin_prefetch(es1 + 0x00, 0, 3);
                __builtin_prefetch(es1 + 0x40, 0, 3);
            }
            __builtin_prefetch(*(const void *const *)(e1 + 0x150), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x178), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x2f0), 0, 3);
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x000, 0, 3);
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                __builtin_prefetch(e2 + 0x200, 0, 3);
                __builtin_prefetch(e2 + 0x240, 0, 3);
                __builtin_prefetch(e2 + 0x280, 0, 3);
                __builtin_prefetch(e2 + 0x2c0, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x000, 0, 3);
                __builtin_prefetch(e1 + 0x140, 0, 3);
                __builtin_prefetch(e1 + 0x240, 0, 3);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_lab_loop(void *sent, void **iter_ptr) {
    typedef uint8_t (*lab_perf_fn)(void *);
    typedef void (*upd_deact_fn)(void *, void *);
    typedef void (*es_upd_fn)(void *, void *, void *, int, int);
    lab_perf_fn perf = (lab_perf_fn)(exe_load_bias + 0x2640390ULL);
    upd_deact_fn deact = (upd_deact_fn)(exe_load_bias + 0x1722c30ULL);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            const uint8_t *es1 = *(const uint8_t *const *)(e1 + 0x1a0);
            if (es1) {
                __builtin_prefetch(es1 + 0x00, 0, 3);
                __builtin_prefetch(es1 + 0x40, 0, 3);
            }
            __builtin_prefetch(*(const void *const *)(e1 + 0x108), 0, 3);
            __builtin_prefetch(*(const void *const *)(e1 + 0x128), 0, 3);
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                __builtin_prefetch(e2 + 0x100, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x180, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(e1 + 0x0c0, 0, 3);
                __builtin_prefetch(e1 + 0x100, 0, 3);
                __builtin_prefetch(e1 + 0x180, 0, 3);
            }
        }
        uint8_t *ent = (uint8_t *)cur - 0xb8;
        uint8_t st = perf(ent);
        ((uint8_t *)cur)[0x4c] = st;
        if (st >= 2U) deact((uint8_t *)cur - 8, ent);
        uint8_t *es = *(uint8_t *const *)((uint8_t *)cur + 0xe8);
        if ((es[0x10] & 0xfbU) == 0U) {
            void *surf = *(void *const *)((uint8_t *)cur - 0x40);
            const uintptr_t *vt = *(const uintptr_t *const *)es;
            ((es_upd_fn)vt[0x78 / 8])(es, surf, ent, 1, 0);
        }
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_asteroid_loop(void *sent, void **iter_ptr) {
    eol_ent_update_fn upd = (eol_ent_update_fn)(exe_load_bias + 0x29421d0ULL);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x080, 0, 3);
                __builtin_prefetch(e2 + 0x0c0, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) {
                    const uint8_t *e3 = (const uint8_t *)n3 - 0xb8;
                    __builtin_prefetch(n3, 0, 3);
                    __builtin_prefetch(e3 + 0x040, 0, 3);
                    __builtin_prefetch(e3 + 0x0c0, 0, 3);
                    void *n4 = *(void *const *)n3;
                    if (n4 != sent) __builtin_prefetch(n4, 0, 3);
                }
            } else {
                const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
                __builtin_prefetch(e1 + 0x040, 0, 3);
                __builtin_prefetch(e1 + 0x0c0, 0, 3);
            }
        }
        upd((uint8_t *)cur - 0xb8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t fa_eol_projectile_loop(void *sent, void **iter_ptr) {
    eol_ent_update_fn upd = (eol_ent_update_fn)(exe_load_bias + 0x295ed60ULL);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                // Projectile intrusive list node is at +0x88 (NOT +0xb8)
                const uint8_t *e2 = (const uint8_t *)n2 - 0x88;
                __builtin_prefetch(e2 + 0x040, 0, 3);
                __builtin_prefetch(e2 + 0x140, 0, 3);
                __builtin_prefetch(e2 + 0x1c0, 0, 3);
                __builtin_prefetch(e2 + 0x200, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                const uint8_t *e1 = (const uint8_t *)n1 - 0x88;
                __builtin_prefetch(e1 + 0x040, 0, 3);
                __builtin_prefetch(e1 + 0x1c0, 0, 3);
            }
        }
        upd((uint8_t *)cur - 0x88);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static int install_eol_loop_bridge(uintptr_t entry_addr, uintptr_t exit_addr, void *c_loop_fn) {
    static const uint8_t expected[9] = {0x49, 0x8b, 0x3e, 0x48, 0x89, 0x3b, 0x45, 0x31, 0xff};
    uint8_t *target = (uint8_t *)entry_addr;
    if (memcmp(target, expected, sizeof(expected)) != 0) return 0;
    if (!pgsp_tramp_page) {
        void *tp = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tp == MAP_FAILED) return 0;
        pgsp_tramp_page = (uint8_t *)tp;
        pgsp_tramp_off = 0;
    }
    if (pgsp_tramp_off + 64U > 4096U) return 0;
    uint8_t *br = pgsp_tramp_page + pgsp_tramp_off;
    pgsp_tramp_off += 64U;

    // mov %r14, %rdi; mov %rbx, %rsi; movabs $c_loop_fn, %rax; call *%rax; mov %eax, %r15d; jmp *0(%rip); .quad exit_addr
    size_t o = 0;
    br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xf7;
    br[o++] = 0x48; br[o++] = 0x89; br[o++] = 0xde;
    br[o++] = 0x48; br[o++] = 0xb8;
    uintptr_t fn = (uintptr_t)c_loop_fn;
    memcpy(br + o, &fn, 8); o += 8;
    br[o++] = 0xff; br[o++] = 0xd0;
    br[o++] = 0x41; br[o++] = 0x89; br[o++] = 0xc7;
    uint8_t back[14] = {0xff, 0x25, 0, 0, 0, 0};
    memcpy(back + 6, &exit_addr, 8);
    memcpy(br + o, back, 14); o += 14;
    __builtin___clear_cache((char *)br, (char *)(br + o));

    uintptr_t pg = entry_addr & ~4095ULL;
    size_t mlen = ((entry_addr + 14ULL) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    if (mprotect((void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    uint8_t stub[14] = {0xff, 0x25, 0, 0, 0, 0};
    uintptr_t dst = (uintptr_t)br;
    memcpy(stub + 6, &dst, 8);
    memcpy(target, stub, 14);
    __builtin___clear_cache((char *)target, (char *)(target + 14));
    mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
    return 1;
}

static int install_eol_lab_bridge(uintptr_t entry_addr, uintptr_t exit_addr, void *c_loop_fn) {
    // mov (%r15),%r14; mov %r14,(%rbx); xor %r12d,%r12d
    static const uint8_t expected[9] = {0x4d, 0x8b, 0x37, 0x4c, 0x89, 0x33, 0x45, 0x31, 0xe4};
    uint8_t *target = (uint8_t *)entry_addr;
    if (memcmp(target, expected, sizeof(expected)) != 0) return 0;
    if (!pgsp_tramp_page) {
        void *tp = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tp == MAP_FAILED) return 0;
        pgsp_tramp_page = (uint8_t *)tp;
        pgsp_tramp_off = 0;
    }
    if (pgsp_tramp_off + 64U > 4096U) return 0;
    uint8_t *br = pgsp_tramp_page + pgsp_tramp_off;
    pgsp_tramp_off += 64U;

    // mov %r15, %rdi; mov %rbx, %rsi; movabs $c_loop_fn, %rax; call *%rax; mov %eax, %r12d; jmp *0(%rip); .quad exit_addr
    size_t o = 0;
    br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xff;
    br[o++] = 0x48; br[o++] = 0x89; br[o++] = 0xde;
    br[o++] = 0x48; br[o++] = 0xb8;
    uintptr_t fn = (uintptr_t)c_loop_fn;
    memcpy(br + o, &fn, 8); o += 8;
    br[o++] = 0xff; br[o++] = 0xd0;
    br[o++] = 0x41; br[o++] = 0x89; br[o++] = 0xc4;
    uint8_t back[14] = {0xff, 0x25, 0, 0, 0, 0};
    memcpy(back + 6, &exit_addr, 8);
    memcpy(br + o, back, 14); o += 14;
    __builtin___clear_cache((char *)br, (char *)(br + o));

    uintptr_t pg = entry_addr & ~4095ULL;
    size_t mlen = ((entry_addr + 14ULL) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    if (mprotect((void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    uint8_t stub[14] = {0xff, 0x25, 0, 0, 0, 0};
    uintptr_t dst = (uintptr_t)br;
    memcpy(stub + 6, &dst, 8);
    memcpy(target, stub, 14);
    __builtin___clear_cache((char *)target, (char *)(target + 14));
    mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
    return 1;
}

static void install_eol_detours(void) {
    if (pgsp_rec_active || !cfg_target_proc || cfg_eol_opt <= 0) return;
    if (strcmp(exe_build_id, "8e96f86fca72e243949cba5b637b309aee0c84dd") != 0) return;
    int mask = (cfg_eol_mask > 0) ? cfg_eol_mask : 0x01;
    int ok = 0;
    if (mask & 0x01) {
        ok += install_eol_loop_bridge(exe_load_bias + 0x292ee12ULL, exe_load_bias + 0x292ee85ULL,
                                      (void *)&fa_eol_inserter_loop);
    }
    if (mask & 0x02) {
        ok += install_eol_loop_bridge(exe_load_bias + 0x292f273ULL, exe_load_bias + 0x292f2fbULL,
                                      (void *)&fa_eol_assembler_loop);
    }
    if (mask & 0x04) {
        ok += install_eol_loop_bridge(exe_load_bias + 0x292f720ULL, exe_load_bias + 0x292f7a3ULL,
                                      (void *)&fa_eol_furnace_loop);
    }
    if (mask & 0x08) {
        ok += install_eol_lab_bridge(exe_load_bias + 0x2930a0fULL, exe_load_bias + 0x2930ac4ULL,
                                     (void *)&fa_eol_lab_loop);
    }
    if (mask & 0x10) {
        ok += install_eol_loop_bridge(exe_load_bias + 0x2934af5ULL, exe_load_bias + 0x2934b37ULL,
                                      (void *)&fa_eol_asteroid_loop);
    }
    if (mask & 0x20) {
        ok += install_eol_loop_bridge(exe_load_bias + 0x2933865ULL, exe_load_bias + 0x29338c7ULL,
                                      (void *)&fa_eol_projectile_loop);
    }
    eol_detour_count = ok;
}

typedef void (*tl_upd_fn)(void *, uint64_t, uint32_t);

static void fa_tl_group_loop(void *sent, void **iter_ptr, uint64_t map_tick) {
    tl_upd_fn tl_upd = (tl_upd_fn)(exe_load_bias + 0x26a7d50ULL);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            const uint8_t *l1 = (const uint8_t *)n1 - 0x18;
            const uint8_t *deq1 = *(const uint8_t *const *)(l1 + 0x50);
            uint32_t cap1 = *(const uint32_t *)(l1 + 0x58);
            if (deq1 && cap1 > 0U) {
                uint32_t fidx1 = *(const uint32_t *)(l1 + 0x5c);
                __builtin_prefetch(deq1 + ((size_t)fidx1 << 5), 0, 3);
                uint32_t gidx1 = *(const uint32_t *)(l1 + 0x44);
                if (gidx1 != 0xFFFFFFFFU) {
                    uint32_t idx = fidx1 + gidx1;
                    if (idx >= cap1) idx -= cap1;
                    __builtin_prefetch(deq1 + ((size_t)idx << 5), 0, 3);
                }
            }
            __builtin_prefetch(*(const void *const *)(l1 + 0x68), 0, 3);
            __builtin_prefetch(*(const void *const *)(l1 + 0x70), 0, 3);
            __builtin_prefetch(*(const void *const *)(l1 + 0x88), 0, 3);
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                const uint8_t *l2 = (const uint8_t *)n2 - 0x18;
                __builtin_prefetch(l2 + 0x00, 0, 3);
                __builtin_prefetch(l2 + 0x40, 0, 3);
                __builtin_prefetch(l2 + 0x80, 0, 3);
                __builtin_prefetch(l2 + 0xc0, 0, 3);
                __builtin_prefetch(l2 + 0x100, 0, 3);
                void *n3 = *(void *const *)n2;
                if (n3 != sent) __builtin_prefetch(n3, 0, 3);
            } else {
                __builtin_prefetch(l1 + 0x00, 0, 3);
                __builtin_prefetch(l1 + 0x40, 0, 3);
                __builtin_prefetch(l1 + 0x80, 0, 3);
            }
        }
        tl_upd((uint8_t *)cur - 0x18, map_tick, 0U);
        cur = *iter_ptr;
    }
}

static void install_tl_detour(void) {
    if (pgsp_rec_active || !cfg_target_proc || cfg_tl_opt <= 0) return;
    if (strcmp(exe_build_id, "8e96f86fca72e243949cba5b637b309aee0c84dd") != 0) return;
    static const uint8_t expected[14] = {
        0x49, 0x89, 0x45, 0x58, 0xeb, 0x12, 0x0f, 0x1f,
        0x40, 0x00, 0x48, 0x83, 0xc7, 0xe8
    };
    uintptr_t entry_addr = exe_load_bias + 0x26a7be6ULL;
    uintptr_t exit_addr  = exe_load_bias + 0x26a7b90ULL;
    uint8_t *target = (uint8_t *)entry_addr;
    if (memcmp(target, expected, sizeof(expected)) != 0) return;
    if (!pgsp_tramp_page) {
        void *tp = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tp == MAP_FAILED) return;
        pgsp_tramp_page = (uint8_t *)tp;
        pgsp_tramp_off = 0;
    }
    if (pgsp_tramp_off + 64U > 4096U) return;
    uint8_t *br = pgsp_tramp_page + pgsp_tramp_off;
    pgsp_tramp_off += 64U;

    // mov %r14,%rdi; lea 0x58(%r13),%rsi; mov %r15,%rdx; movabs $fa_tl_group_loop,%rax; call *%rax; jmp *0(%rip); .quad exit_addr
    size_t o = 0;
    br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xf7;
    br[o++] = 0x49; br[o++] = 0x8d; br[o++] = 0x75; br[o++] = 0x58;
    br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xfa;
    br[o++] = 0x48; br[o++] = 0xb8;
    uintptr_t fn = (uintptr_t)&fa_tl_group_loop;
    memcpy(br + o, &fn, 8); o += 8;
    br[o++] = 0xff; br[o++] = 0xd0;
    uint8_t back[14] = {0xff, 0x25, 0, 0, 0, 0};
    memcpy(back + 6, &exit_addr, 8);
    memcpy(br + o, back, 14); o += 14;
    __builtin___clear_cache((char *)br, (char *)(br + o));

    uintptr_t pg = entry_addr & ~4095ULL;
    size_t mlen = ((entry_addr + 14ULL) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    if (mprotect((void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return;
    uint8_t stub[14] = {0xff, 0x25, 0, 0, 0, 0};
    uintptr_t dst = (uintptr_t)br;
    memcpy(stub + 6, &dst, 8);
    memcpy(target, stub, 14);
    __builtin___clear_cache((char *)target, (char *)(target + 14));
    mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
    tl_detour_active = 1;
}
