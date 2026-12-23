// ============================================================================
// Universal Factorio Binary Discovery, x86-64 Instruction Decoder,
// Safe Auto-Trampolines, and Struct-Offset-Free Object-Graph Auto-Calibrator
// ============================================================================

typedef struct {
    uint8_t  len;
    uint8_t  rex;
    uint8_t  has_lock;
    uint8_t  pfx66;
    uint8_t  pfx_rep;   // 0, 0xf2, or 0xf3
    uint8_t  op_class;  // 1=1-byte, 2=0x0f, 3=0x0f38, 4=0x0f3a, 5=VEX, 6=EVEX
    uint8_t  op;
    uint8_t  has_modrm;
    uint8_t  mod;
    uint8_t  reg;       // 0..15
    uint8_t  rm;        // 0..15
    uint8_t  has_sib;
    uint8_t  sib_scale; // 1,2,4,8
    uint8_t  sib_index; // 0..15
    uint8_t  sib_base;  // 0..15
    int8_t   mem_base;  // 0..15 or -1 (RIP-rel / disp32-only / scaled index)
    uint8_t  is_rip_rel;
    uint8_t  has_disp;
    uint8_t  has_imm;
    uint8_t  is_branch;
    uint8_t  is_ret;
    int32_t  disp;
    int64_t  imm;
} X86Insn;

static inline int x86_read_i8(const uint8_t *p, size_t max_len, size_t *pos, int8_t *out) {
    if (*pos + 1U > max_len) return 0;
    *out = (int8_t)p[*pos];
    *pos += 1U;
    return 1;
}

static inline int x86_read_i16(const uint8_t *p, size_t max_len, size_t *pos, int16_t *out) {
    if (*pos + 2U > max_len) return 0;
    uint16_t v;
    memcpy(&v, p + *pos, 2);
    *out = (int16_t)v;
    *pos += 2U;
    return 1;
}

static inline int x86_read_i32(const uint8_t *p, size_t max_len, size_t *pos, int32_t *out) {
    if (*pos + 4U > max_len) return 0;
    uint32_t v;
    memcpy(&v, p + *pos, 4);
    *out = (int32_t)v;
    *pos += 4U;
    return 1;
}

static inline int x86_read_i64(const uint8_t *p, size_t max_len, size_t *pos, int64_t *out) {
    if (*pos + 8U > max_len) return 0;
    uint64_t v;
    memcpy(&v, p + *pos, 8);
    *out = (int64_t)v;
    *pos += 8U;
    return 1;
}

static int x86_decode_insn(const uint8_t *code, size_t max_len, X86Insn *out) {
    memset(out, 0, sizeof(*out));
    out->mem_base = -1;
    if (!code || max_len == 0) return 0;

    size_t pos = 0;
    int pfx67 = 0;
    // Legacy prefixes
    while (pos < max_len && pos < 15U) {
        uint8_t b = code[pos];
        if (b == 0xf0) { out->has_lock = 1; pos++; }
        else if (b == 0xf2 || b == 0xf3) { out->pfx_rep = b; pos++; }
        else if (b == 0x66) { out->pfx66 = 1; pos++; }
        else if (b == 0x67) { pfx67 = 1; pos++; }
        else if (b == 0x26 || b == 0x2e || b == 0x36 || b == 0x3e || b == 0x64 || b == 0x65) { pos++; }
        else break;
    }
    if (pos >= max_len) return 0;

    uint8_t b = code[pos];
    uint8_t vex_map = 0;
    // VEX prefixes (2-byte 0xc5, 3-byte 0xc4)
    if (b == 0xc4 || b == 0xc5) {
        out->op_class = 5;
        if (b == 0xc5) {
            if (pos + 3U > max_len) return 0;
            uint8_t vex1 = code[pos + 1U];
            vex_map = 1U;
            out->rex = (uint8_t)((~vex1 >> 5) & 4U);
            pos += 2U;
            out->op = code[pos++];
        } else {
            if (pos + 4U > max_len) return 0;
            uint8_t vex1 = code[pos + 1U];
            uint8_t vex2 = code[pos + 2U];
            vex_map = (uint8_t)(vex1 & 0x1fU);
            if (vex_map < 1U || vex_map > 3U) return 0;
            out->rex = (uint8_t)(((~vex1 >> 5) & 7U) | ((vex2 & 0x80U) ? 8U : 0U));
            pos += 3U;
            out->op = code[pos++];
        }
        if (vex_map == 1U && out->op == 0x77U) {
            // vzeroupper / vzeroall have no ModRM
            out->len = (uint8_t)pos;
            return (pos <= 15U);
        }
        out->has_modrm = 1;
        goto decode_modrm;
    }
    // EVEX prefix (0x62)
    if (b == 0x62) {
        if (pos + 5U > max_len) return 0;
        uint8_t p0 = code[pos + 1U];
        uint8_t p1 = code[pos + 2U];
        if ((p0 & 0x0cU) != 0U || (p1 & 0x04U) == 0U) return 0;
        vex_map = (uint8_t)(p0 & 0x03U);
        if (vex_map < 1U || vex_map > 3U) return 0;
        out->op_class = 6;
        out->rex = (uint8_t)(((~p0 >> 5) & 7U) | ((p1 & 0x80U) ? 8U : 0U));
        pos += 4U;
        out->op = code[pos++];
        out->has_modrm = 1;
        goto decode_modrm;
    }

    // REX prefix
    if (b >= 0x40 && b <= 0x4f) {
        out->rex = (uint8_t)(b & 0x0fU);
        pos++;
        if (pos >= max_len) return 0;
        b = code[pos];
    }

    // Opcode
    if (b == 0x0f) {
        pos++;
        if (pos >= max_len) return 0;
        uint8_t op2 = code[pos++];
        if (op2 == 0x38 || op2 == 0x3a) {
            if (pos >= max_len) return 0;
            out->op_class = (op2 == 0x3a) ? 4 : 3;
            out->op = code[pos++];
            out->has_modrm = 1;
            goto decode_modrm;
        }
        out->op_class = 2;
        out->op = op2;
        // 0f 80..8f: Jcc rel32
        if (op2 >= 0x80 && op2 <= 0x8f) {
            int32_t rel = 0;
            if (!x86_read_i32(code, max_len, &pos, &rel)) return 0;
            out->is_branch = 1;
            out->has_imm = 1;
            out->imm = rel;
            out->len = (uint8_t)pos;
            return (pos <= 15U);
        }
        // 0f 05 (syscall), 0f 0b (ud2), 0f 31 (rdtsc), 0f a2 (cpuid), 0f 77 (emms), 0f 08/09, 0f c8..cf (bswap)
        if (op2 == 0x05 || op2 == 0x0b || op2 == 0x31 || op2 == 0x77 || op2 == 0xa2 ||
            op2 == 0x08 || op2 == 0x09 || op2 == 0xae || (op2 >= 0xc8 && op2 <= 0xcf) ||
            op2 == 0xa0 || op2 == 0xa1 || op2 == 0xa8 || op2 == 0xa9 || op2 == 0x34 || op2 == 0x35) {
            if (op2 == 0xae) { out->has_modrm = 1; goto decode_modrm; }
            out->len = (uint8_t)pos;
            return (pos <= 15U);
        }
        // 0f 1e fa (endbr64) / 0f 1f (multi-byte nop) / 0f 18 (prefetch) / most 0f xx have modrm
        out->has_modrm = 1;
        goto decode_modrm;
    }

    // 1-byte opcode
    out->op_class = 1;
    out->op = b;
    pos++;

    // Classify 1-byte opcodes
    if (b == 0xc3 || b == 0xcb) {
        out->is_ret = 1;
        out->is_branch = 1;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    if (b == 0xc2 || b == 0xca) {
        int16_t imm = 0;
        if (!x86_read_i16(code, max_len, &pos, &imm)) return 0;
        out->is_ret = 1;
        out->is_branch = 1;
        out->has_imm = 1;
        out->imm = imm;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    if (b == 0xc8) {
        // enter imm16, imm8
        int16_t imm16 = 0;
        int8_t  imm8  = 0;
        if (!x86_read_i16(code, max_len, &pos, &imm16)) return 0;
        if (!x86_read_i8(code, max_len, &pos, &imm8)) return 0;
        out->has_imm = 1;
        out->imm = (uint16_t)imm16;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    if (b == 0x90 || (b >= 0x91 && b <= 0x97) || b == 0x9b || b == 0xcc || b == 0xc9 ||
        b == 0x98 || b == 0x99 || b == 0x9c || b == 0x9d || b == 0x9e || b == 0x9f ||
        b == 0xf1 || b == 0xf4 || b == 0xf5 || b == 0xf8 || b == 0xf9 || b == 0xfa ||
        b == 0xfb || b == 0xfc || b == 0xfd || (b >= 0x50 && b <= 0x5f) ||
        (b >= 0x6c && b <= 0x6f) || (b >= 0xec && b <= 0xef) ||
        b == 0xa4 || b == 0xa5 || b == 0xa6 || b == 0xa7 ||
        b == 0xaa || b == 0xab || b == 0xac || b == 0xad || b == 0xae || b == 0xaf || b == 0xd7) {
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // Jcc rel8, loop*, jrcxz, jmp rel8
    if ((b >= 0x70 && b <= 0x7f) || (b >= 0xe0 && b <= 0xe3) || b == 0xeb) {
        int8_t rel = 0;
        if (!x86_read_i8(code, max_len, &pos, &rel)) return 0;
        out->is_branch = 1;
        out->has_imm = 1;
        out->imm = rel;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // call rel32 / jmp rel32
    if (b == 0xe8 || b == 0xe9) {
        int32_t rel = 0;
        if (!x86_read_i32(code, max_len, &pos, &rel)) return 0;
        out->is_branch = 1;
        out->has_imm = 1;
        out->imm = rel;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // mov r8, imm8
    if (b >= 0xb0 && b <= 0xb7) {
        int8_t imm = 0;
        if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
        out->has_imm = 1;
        out->imm = (uint8_t)imm;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // mov r16/32/64, imm16/32/64
    if (b >= 0xb8 && b <= 0xbf) {
        if (out->rex & 8U) {
            int64_t imm = 0;
            if (!x86_read_i64(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = imm;
        } else if (out->pfx66) {
            int16_t imm = 0;
            if (!x86_read_i16(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = (uint16_t)imm;
        } else {
            int32_t imm = 0;
            if (!x86_read_i32(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = (uint32_t)imm;
        }
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // ALU AL, imm8 / in/out imm8
    if (b == 0x04 || b == 0x0c || b == 0x14 || b == 0x1c || b == 0x24 || b == 0x2c ||
        b == 0x34 || b == 0x3c || b == 0xa8 || b == 0xcd || b == 0x6a ||
        (b >= 0xe4 && b <= 0xe7)) {
        int8_t imm = 0;
        if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
        out->has_imm = 1;
        out->imm = imm;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // ALU rAX, imm16/32
    if (b == 0x05 || b == 0x0d || b == 0x15 || b == 0x1d || b == 0x25 || b == 0x2d ||
        b == 0x35 || b == 0x3d || b == 0xa9 || b == 0x68) {
        if (out->pfx66 && !(out->rex & 8U)) {
            int16_t imm = 0;
            if (!x86_read_i16(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = imm;
        } else {
            int32_t imm = 0;
            if (!x86_read_i32(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = imm;
        }
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // moffs mov (a0..a3)
    if (b >= 0xa0 && b <= 0xa3) {
        size_t msz = pfx67 ? 4U : 8U;
        if (pos + msz > max_len) return 0;
        pos += msz;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // Reject unknown/rare legacy 1-byte opcodes cleanly
    if (b == 0x06 || b == 0x07 || b == 0x0e || b == 0x16 || b == 0x17 || b == 0x1e || b == 0x1f ||
        b == 0x27 || b == 0x2f || b == 0x37 || b == 0x3f || b == 0x60 || b == 0x61 || b == 0x9a ||
        b == 0xea || b == 0xce) {
        return 0;
    }

    // All remaining 1-byte opcodes use ModRM
    out->has_modrm = 1;

decode_modrm:
    if (pos >= max_len) return 0;
    uint8_t modrm = code[pos++];
    uint8_t mod = (uint8_t)(modrm >> 6);
    uint8_t reg_raw = (uint8_t)((modrm >> 3) & 7U);
    uint8_t rm_raw  = (uint8_t)(modrm & 7U);
    out->mod = mod;
    out->reg = (uint8_t)(reg_raw | ((out->rex & 4U) ? 8U : 0U));
    out->rm  = (uint8_t)(rm_raw  | ((out->rex & 1U) ? 8U : 0U));

    if (mod != 3U) {
        if (rm_raw == 4U) {
            if (pos >= max_len) return 0;
            uint8_t sib = code[pos++];
            uint8_t idx_raw  = (uint8_t)((sib >> 3) & 7U);
            uint8_t base_raw = (uint8_t)(sib & 7U);
            out->has_sib   = 1;
            out->sib_scale = (uint8_t)(1U << (sib >> 6));
            out->sib_index = (uint8_t)(idx_raw  | ((out->rex & 2U) ? 8U : 0U));
            out->sib_base  = (uint8_t)(base_raw | ((out->rex & 1U) ? 8U : 0U));
            if (mod == 0U && base_raw == 5U) {
                int32_t d = 0;
                if (!x86_read_i32(code, max_len, &pos, &d)) return 0;
                out->has_disp = 1;
                out->disp = d;
                out->mem_base = -1;
            } else {
                // Note: %r12 (base_raw==4, rex.B==1) ALWAYS uses SIB byte 0x24 with idx_raw==4, rex.X==0
                out->mem_base = (out->sib_index == 4U) ? (int8_t)out->sib_base : -1;
            }
        } else if (mod == 0U && rm_raw == 5U) {
            int32_t d = 0;
            if (!x86_read_i32(code, max_len, &pos, &d)) return 0;
            out->has_disp = 1;
            out->disp = d;
            out->is_rip_rel = 1;
            out->mem_base = -1;
        } else {
            out->mem_base = (int8_t)out->rm;
        }

        if (mod == 1U) {
            int8_t d = 0;
            if (!x86_read_i8(code, max_len, &pos, &d)) return 0;
            out->has_disp = 1;
            out->disp = d;
        } else if (mod == 2U) {
            int32_t d = 0;
            if (!x86_read_i32(code, max_len, &pos, &d)) return 0;
            out->has_disp = 1;
            out->disp = d;
        }
    }

    // Immediate operands for ModRM instructions
    if (out->op_class == 1) {
        if (b == 0x80 || b == 0x82 || b == 0x83 || b == 0xc0 || b == 0xc1 || b == 0xc6 || b == 0x6b) {
            int8_t imm = 0;
            if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = imm;
        } else if (b == 0x81 || b == 0xc7 || b == 0x69) {
            if (out->pfx66 && !(out->rex & 8U)) {
                int16_t imm = 0;
                if (!x86_read_i16(code, max_len, &pos, &imm)) return 0;
                out->has_imm = 1;
                out->imm = imm;
            } else {
                int32_t imm = 0;
                if (!x86_read_i32(code, max_len, &pos, &imm)) return 0;
                out->has_imm = 1;
                out->imm = imm;
            }
        } else if (b == 0xf6 && (reg_raw == 0U || reg_raw == 1U)) {
            int8_t imm = 0;
            if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = (uint8_t)imm;
        } else if (b == 0xf7 && (reg_raw == 0U || reg_raw == 1U)) {
            if (out->pfx66 && !(out->rex & 8U)) {
                int16_t imm = 0;
                if (!x86_read_i16(code, max_len, &pos, &imm)) return 0;
                out->has_imm = 1;
                out->imm = imm;
            } else {
                int32_t imm = 0;
                if (!x86_read_i32(code, max_len, &pos, &imm)) return 0;
                out->has_imm = 1;
                out->imm = imm;
            }
        } else if (b == 0xff && (reg_raw == 2U || reg_raw == 4U)) {
            out->is_branch = 1;
        }
    } else if (out->op_class == 2) {
        uint8_t op2 = out->op;
        if (op2 == 0x70 || op2 == 0x71 || op2 == 0x72 || op2 == 0x73 ||
            op2 == 0xa4 || op2 == 0xac || op2 == 0xba || op2 == 0xc2 ||
            op2 == 0xc4 || op2 == 0xc5 || op2 == 0xc6) {
            int8_t imm = 0;
            if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = imm;
        }
    } else if (out->op_class == 4) {
        // 0f 3a instructions always carry imm8
        int8_t imm = 0;
        if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
        out->has_imm = 1;
        out->imm = imm;
    } else if (out->op_class == 5 || out->op_class == 6) {
        uint8_t vop = out->op;
        if (vex_map == 3U ||
            (vex_map == 1U && (vop == 0x70 || vop == 0x71 || vop == 0x72 || vop == 0x73 ||
                               vop == 0xc2 || vop == 0xc4 || vop == 0xc5 || vop == 0xc6))) {
            int8_t imm = 0;
            if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = imm;
        }
    }

    if (pos == 0 || pos > 15U) return 0;
    out->len = (uint8_t)pos;
    return 1;
}

static size_t fa_decode_prologue_len(const uint8_t *code, size_t max_len) {
    if (!code || max_len < 14U) return 0;
    if (max_len > 64U) max_len = 64U;
    size_t pos = 0;
    while (pos < 14U) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, max_len - pos, &ins)) return 0;
        if (ins.op_class >= 5 || ins.is_rip_rel || ins.is_branch || ins.is_ret ||
            (ins.op_class == 1 && ins.op == 0xcc)) {
            return 0;
        }
        pos += ins.len;
        if (pos > 32U) return 0;
    }
    return pos;
}

static int fa_prologue_has_internal_target(const uint8_t *code, size_t n, size_t func_len) {
    if (!code || func_len <= n) return 0;
    size_t pos = n;
    while (pos < func_len) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, func_len - pos, &ins)) {
            pos++;
            continue;
        }
        if (ins.is_branch && ins.has_imm && !ins.is_ret) {
            int is_rel = (ins.op_class == 1 &&
                          ((ins.op >= 0x70 && ins.op <= 0x7f) ||
                           (ins.op >= 0xe0 && ins.op <= 0xe3) ||
                           ins.op == 0xeb || ins.op == 0xe8 || ins.op == 0xe9)) ||
                         (ins.op_class == 2 && ins.op >= 0x80 && ins.op <= 0x8f);
            if (is_rel) {
                int64_t tgt = (int64_t)(pos + ins.len) + ins.imm;
                if (tgt >= 1 && (size_t)tgt < n) return 1;
            }
        }
        pos += ins.len;
    }
    return 0;
}

static int install_trampoline_auto(uintptr_t target_addr, size_t func_len,
                                   void *hook_fn, void **out_orig) {
    if (!target_addr || !hook_fn || !out_orig) return 0;
    size_t max_p = (func_len > 0 && func_len < 64U) ? func_len : 64U;
    uint8_t *target = (uint8_t *)target_addr;
    size_t n = fa_decode_prologue_len(target, max_p);
    if (n < 14U || n > 32U) return 0;
    if (fa_prologue_has_internal_target(target, n, func_len)) return 0;

    if (!fa_tramp_page) {
        void *tp = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tp == MAP_FAILED) return 0;
        fa_tramp_page = (uint8_t *)tp;
        fa_tramp_off = 0;
    }
    if (fa_tramp_off + 64U > 4096U) return 0;
    if (fa_tramp_off > 0U &&
        mprotect(fa_tramp_page, 4096, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        return 0;
    }
    uint8_t *tr = fa_tramp_page + fa_tramp_off;

    memcpy(tr, target, n);
    uint8_t back[14] = {0xff, 0x25, 0, 0, 0, 0};
    uintptr_t cont = target_addr + n;
    memcpy(back + 6, &cont, 8);
    memcpy(tr + n, back, 14);
    __builtin___clear_cache((char *)tr, (char *)(tr + n + 14U));
    if (mprotect(fa_tramp_page, 4096, PROT_READ | PROT_EXEC) != 0) return 0;

    uintptr_t pg = target_addr & ~4095ULL;
    size_t mlen = ((target_addr + n) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    if (mprotect((void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    *out_orig = (void *)tr;
    fa_tramp_off += 64U;
    uint8_t stub[32];
    stub[0] = 0xff; stub[1] = 0x25;
    stub[2] = 0; stub[3] = 0; stub[4] = 0; stub[5] = 0;
    uintptr_t dst = (uintptr_t)hook_fn;
    memcpy(stub + 6, &dst, 8);
    for (size_t i = 14U; i < n; i++) stub[i] = 0x90;
    memcpy(target, stub, n);
    __builtin___clear_cache((char *)target, (char *)(target + n));
    (void)mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
    return 1;
}

static int install_detour_replace(uintptr_t target_addr, size_t func_len, void *hook_fn) {
    if (!target_addr || !hook_fn) return 0;
    size_t max_p = (func_len > 0 && func_len < 64U) ? func_len : 64U;
    uint8_t *target = (uint8_t *)target_addr;
    size_t n = fa_decode_prologue_len(target, max_p);
    if (n < 14U || n > 32U) return 0;
    if (fa_prologue_has_internal_target(target, n, func_len)) return 0;

    uintptr_t pg = target_addr & ~4095ULL;
    size_t mlen = ((target_addr + n) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    if (mprotect((void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    uint8_t stub[14] = {0xff, 0x25, 0, 0, 0, 0};
    uintptr_t dst = (uintptr_t)hook_fn;
    memcpy(stub + 6, &dst, 8);
    memcpy(target, stub, 14);
    __builtin___clear_cache((char *)target, (char *)(target + 14U));
    (void)mprotect((void *)pg, mlen, PROT_READ | PROT_EXEC);
    return 1;
}

// ============================================================================
// EntityOrderList::update Symbol & Machine-Code Decoder
// ============================================================================

static int fa_parse_eol_symbol(const char *mangled, uint32_t *out_count, int *out_has_flag) {
    if (!mangled) return 0;
    static const char pfx[] = "_ZN18EntityOrderHelpers15EntityOrderListIJ";
    static const char mid[] = "EE6updateERSt5arrayINS_19ActiveEntitiesEntryELm";
    if (strncmp(mangled, pfx, sizeof(pfx) - 1U) != 0) return 0;
    if (sym_ends_with(mangled, ".cold")) return 0;
    const char *m = strstr(mangled, mid);
    if (!m) return 0;
    const char *p = m + sizeof(mid) - 1U;
    uint32_t cnt = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9') {
        cnt = cnt * 10U + (uint32_t)(*p - '0');
        p++;
        digits++;
        if (cnt > 256U) return 0;
    }
    if (digits == 0 || cnt < 16U || cnt > FA_MAX_EOL_LISTS) return 0;
    int has_flag = -1;
    if (strncmp(p, "EEbRN27", 7) == 0) has_flag = 1;
    else if (strncmp(p, "EERN27", 6) == 0) has_flag = 0;
    else return 0;

    if (out_count) *out_count = cnt;
    if (out_has_flag) *out_has_flag = has_flag;
    return 1;
}

static void fa_push_u32_uniq(uint32_t *arr, int *n, int cap, uint32_t v) {
    for (int i = 0; i < *n; i++) {
        if (arr[i] == v) return;
    }
    if (*n < cap) arr[(*n)++] = v;
}

static int fa_has_u32(const uint32_t *arr, int n, uint32_t v) {
    for (int i = 0; i < n; i++) {
        if (arr[i] == v) return 1;
    }
    return 0;
}

static int fa_decode_eol_code(const uint8_t *code, size_t len, FaEolInfo *out) {
    if (!code || len < 64U || !out) return 0;
    size_t scan = (len < 2560U) ? len : 2560U;

    uint32_t arr_mask = (1U << 7); // %rdi
    uint32_t lea_disps[64];
    uint32_t zero32_disps[64];
    uint32_t store32_disps[64];
    int n_lea = 0, n_zero = 0, n_store = 0;

    size_t pos = 0;
    while (pos < scan) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, scan - pos, &ins)) {
            pos++;
            continue;
        }
        // Track early mov %rdi, %rX alias (first 48 bytes)
        if (pos < 48U && ins.op_class == 1 && ins.op == 0x89 && ins.mod == 3 &&
            (ins.rex & 8U) && ins.reg == 7 && ins.rm < 16U) {
            arr_mask |= (1U << ins.rm);
        }
        if (ins.mem_base >= 0 && ins.mem_base < 16 &&
            ((arr_mask >> ins.mem_base) & 1U) != 0U &&
            ins.has_disp && ins.disp > 0 && ins.disp < 512) {
            uint32_t d = (uint32_t)ins.disp;
            if (ins.op_class == 1 && ins.op == 0x8d && (ins.rex & 8U)) {
                fa_push_u32_uniq(lea_disps, &n_lea, 64, d);
            } else if (ins.op_class == 1 && ins.op == 0xc7 && (ins.reg & 7U) == 0U &&
                       !(ins.rex & 8U) && !ins.pfx66 && ins.has_imm && ins.imm == 0) {
                fa_push_u32_uniq(zero32_disps, &n_zero, 64, d);
            } else if (ins.op_class == 1 && ins.op == 0x89 && ins.mod != 3 &&
                       !(ins.rex & 8U) && !ins.pfx66) {
                fa_push_u32_uniq(store32_disps, &n_store, 64, d);
            }
        }
        pos += ins.len;
    }

    uint32_t best_stride = 0, best_cnt = 0;
    int best_exact = 0;
    for (int i = 0; i < n_zero; i++) {
        uint32_t c = zero32_disps[i];
        if (c < 16U || c >= 256U || (c & 3U) != 0U) continue;
        if (!fa_has_u32(store32_disps, n_store, c)) continue;
        for (int j = 0; j < n_lea; j++) {
            uint32_t s = lea_disps[j];
            if (s <= c || s > 256U || (s & 7U) != 0U) continue;
            if (!fa_has_u32(lea_disps, n_lea, s * 2U)) continue;
            if (!fa_has_u32(zero32_disps, n_zero, s + c)) continue;
            int exact = (c + 8U == s) ? 1 : 0;
            if (best_stride == 0 ||
                (exact && !best_exact) ||
                (exact == best_exact && s < best_stride)) {
                best_stride = s;
                best_cnt    = c;
                best_exact  = exact;
            }
        }
    }

    if (best_stride == 0) return 0;
    out->entry_stride = best_stride;
    out->count_off    = best_cnt;
    out->valid        = 1;
    return 1;
}

// ============================================================================
// ControlBehaviorManager::update & GenericOnOffControlBehavior Decoder
// ============================================================================

static inline int x86_written_gpr(const X86Insn *ins) {
    if (ins->op_class == 1) {
        uint8_t op = ins->op;
        if (op == 0x8b || op == 0x8d || op == 0x6b || op == 0x69 ||
            op == 0x03 || op == 0x2b || op == 0x33) {
            return (int)ins->reg;
        }
        if ((op == 0x89 || op == 0x01 || op == 0x29 || op == 0x31) && ins->mod == 3) {
            return (int)ins->rm;
        }
        if (op >= 0xb8 && op <= 0xbf) {
            return (int)((op - 0xb8) | ((ins->rex & 1U) ? 8U : 0U));
        }
        if (op >= 0x58 && op <= 0x5f) {
            return (int)((op - 0x58) | ((ins->rex & 1U) ? 8U : 0U));
        }
        if (op == 0xc7 && ins->mod == 3 && (ins->reg & 7U) == 0U) {
            return (int)ins->rm;
        }
        if ((op == 0x81 || op == 0x83) && ins->mod == 3 && (ins->reg & 7U) != 7U) {
            return (int)ins->rm;
        }
    }
    return -1;
}

static int fa_decode_cbm_code(const uint8_t *code, size_t len, uintptr_t base_addr,
                              uintptr_t finish_addr, FaCbmInfo *out) {
    if (!code || len < 64U || !out) return 0;
    size_t scan = (len < 512U) ? len : 512U;

    uint32_t cbm_mask = (1U << 7); // %rdi
    int32_t  reg_off[16];
    for (int i = 0; i < 16; i++) reg_off[i] = -1;

    int mt_reg = -1;
    int last_rsi_src = -1;
    int last_rdx_src = -1;
    int saw_finish = 0;
    int got_begin = 0, got_tick = 0, got_mt = 0, got_stride = 0, got_atomic = 0, got_vt = 0;

    size_t pos = 0;
    while (pos < scan) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, scan - pos, &ins)) {
            pos++;
            continue;
        }
        int32_t disp = ins.has_disp ? ins.disp : 0;
        int matched_load = 0;
        int matched_alias = 0;
        int matched_stride = 0;
        // Alias %rdi -> %rX in first 48B
        if (pos < 48U && ins.op_class == 1 && ins.op == 0x89 && ins.mod == 3 &&
            (ins.rex & 8U) && ins.reg == 7 && ins.rm < 16U) {
            cbm_mask |= (1U << ins.rm);
            matched_alias = 1;
        }
        // Track mov disp(cbm_reg), %rX (including offset 0)
        if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
            !ins.is_rip_rel && ins.mem_base >= 0 && ((cbm_mask >> ins.mem_base) & 1U) &&
            disp >= 0 && disp < 512) {
            reg_off[ins.reg] = disp;
            matched_load = 1;
        }
        // imul $imm8/$imm32, %rax, %rX
        if (!got_stride && ins.op_class == 1 && (ins.op == 0x6b || ins.op == 0x69) && ins.mod == 3 &&
            (ins.rex & 8U) && ins.rm == 0 && ins.has_imm &&
            ins.imm >= 16 && ins.imm <= 256 && (ins.imm & 7) == 0) {
            out->mt_stride = (uint32_t)ins.imm;
            mt_reg = ins.reg;
            got_stride = 1;
            matched_stride = 1;
        }
        // add disp(cbm_reg), %mt_reg
        if (got_stride && !got_mt && ins.op_class == 1 && ins.op == 0x03 && ins.mod != 3 &&
            (ins.rex & 8U) && ins.reg == mt_reg && !ins.is_rip_rel &&
            ins.mem_base >= 0 && ((cbm_mask >> ins.mem_base) & 1U) &&
            disp >= 0 && disp < 512) {
            out->mt_out_off = (uint32_t)disp;
            got_mt = 1;
        }
        // lock xadd %rX, disp(cbm_reg)
        if (!got_atomic && ins.has_lock && ins.op_class == 2 && ins.op == 0xc1 &&
            !ins.is_rip_rel && ins.mem_base >= 0 && ((cbm_mask >> ins.mem_base) & 1U) &&
            disp >= 0 && disp < 512) {
            out->atomic_off = (uint32_t)disp;
            got_atomic = 1;
        }
        // sub disp(cbm_reg), %rax OR sub %rSrc, %rax
        if (!got_begin && ins.op_class == 1 && (ins.rex & 8U) && reg_off[0] >= 0) {
            int32_t b_off = -1;
            if (ins.op == 0x2b && ins.mod != 3 && ins.reg == 0 && !ins.is_rip_rel &&
                ins.mem_base >= 0 && ((cbm_mask >> ins.mem_base) & 1U)) {
                b_off = disp;
            } else if (ins.op == 0x29 && ins.mod == 3 && ins.rm == 0 && reg_off[ins.reg] >= 0) {
                b_off = reg_off[ins.reg];
            }
            if (b_off >= 0 && reg_off[0] == b_off + 8) {
                out->begin_off = (uint32_t)b_off;
                out->end_off   = (uint32_t)reg_off[0];
                got_begin = 1;
            }
        }
        // Track mov %rSrc, %rsi / %rdx for virtual call arguments
        if (ins.op_class == 1 && ins.op == 0x89 && ins.mod == 3 && (ins.rex & 8U)) {
            if (ins.rm == 6) last_rsi_src = ins.reg;
            else if (ins.rm == 2) last_rdx_src = ins.reg;
        }
        // call *disp(%rax) (including offset 0)
        if (!got_vt && ins.op_class == 1 && ins.op == 0xff && (ins.reg & 7U) == 2U &&
            ins.mod != 3 && !ins.is_rip_rel && ins.mem_base == 0 &&
            disp >= 0 && disp <= 64 && (disp & 7) == 0) {
            if (last_rsi_src >= 0 && reg_off[last_rsi_src] >= 0 && last_rdx_src == mt_reg) {
                out->vt_idx   = (uint32_t)(disp >> 3);
                out->tick_off = (uint32_t)reg_off[last_rsi_src];
                got_vt = 1;
                got_tick = 1;
            }
        }
        // Check call/jmp rel32 to MultithreadingOutput::finish
        if (finish_addr != 0 && ins.op_class == 1 && (ins.op == 0xe8 || ins.op == 0xe9) && ins.has_imm) {
            uintptr_t tgt = base_addr + pos + ins.len + (uintptr_t)ins.imm;
            if (tgt == finish_addr) saw_finish = 1;
        }
        // Invalidate tracked registers on unrelated overwrites
        int dst = x86_written_gpr(&ins);
        if (dst >= 0 && dst < 16) {
            if (!matched_load) reg_off[dst] = -1;
            if (!matched_alias) cbm_mask &= ~(1U << dst);
            if (!matched_stride && dst == mt_reg && !got_mt) { /* allow add to mt_reg */ }
        }
        pos += ins.len;
    }

    if (got_begin && got_tick && got_mt && got_stride && got_atomic && got_vt &&
        (finish_addr == 0 || saw_finish)) {
        out->finish_addr = finish_addr;
        out->valid = 1;
        return 1;
    }
    return 0;
}

// After evaluating the circuit condition, computeOnOffState restores this
// into rdi, stores AL and clears the adjacent byte. Use this pair only as
// an optional write-prefetch hint. Wire discovery is independent of it.
static uint32_t fa_decode_goocb_state(const uint8_t *code, size_t len,
                                      uint32_t after_wires, uint32_t subobject) {
    for (size_t pos = 0; pos < len; ) {
        X86Insn restore, store, clear;
        if (!x86_decode_insn(code + pos, len - pos, &restore)) break;
        pos += restore.len;
        if (restore.op_class != 1 || restore.op != 0x89 || !(restore.rex & 8U) ||
            restore.mod != 3 || restore.rm != 7) continue;
        if (!x86_decode_insn(code + pos, len - pos, &store) ||
            store.op_class != 1 || store.op != 0x88 || store.reg != 0 ||
            store.mem_base != restore.reg || store.disp < (int32_t)after_wires ||
            (uint32_t)store.disp + 2U > subobject) continue;
        size_t next = pos + store.len;
        if (x86_decode_insn(code + next, len - next, &clear) &&
            clear.op_class == 1 && clear.op == 0xc6 && clear.reg == 0 &&
            clear.mem_base == store.mem_base && clear.disp == store.disp + 1 &&
            clear.has_imm && clear.imm == 0) return (uint32_t)store.disp;
    }
    return 0;
}

static int fa_decode_goocb_code(const uint8_t *code, size_t len, int32_t delta, FaCbmInfo *out) {
    if (!code || len < 64U || !out || delta >= 0 || delta == INT32_MIN) return 0;
    size_t scan = (len < 512U) ? len : 512U;
    uint32_t found[2] = {0, 0};
    int nf = 0;

    size_t pos = 0;
    while (pos < scan && nf < 2) {
        X86Insn i0;
        if (!x86_decode_insn(code + pos, scan - pos, &i0)) {
            pos++;
            continue;
        }
        // mov disp(%rdi), %rax
        if (i0.op_class == 1 && i0.op == 0x8b && i0.mod != 3 && (i0.rex & 8U) &&
            i0.reg == 0 && i0.mem_base == 7 && i0.has_disp &&
            i0.disp >= 0x40 && i0.disp <= 0x200) {
            size_t p1 = pos + i0.len;
            X86Insn i1, i2, i3;
            if (x86_decode_insn(code + p1, scan - p1, &i1) &&
                i1.op_class == 1 && i1.op == 0x85 && i1.mod == 3 && i1.reg == 0 && i1.rm == 0) {
                size_t p2 = p1 + i1.len;
                if (x86_decode_insn(code + p2, scan - p2, &i2) &&
                    i2.op_class == 1 && i2.op == 0x74) {
                    size_t p3 = p2 + i2.len;
                    if (x86_decode_insn(code + p3, scan - p3, &i3) &&
                        i3.op_class == 1 && i3.op == 0x80 && (i3.reg & 7U) == 7U &&
                        i3.mem_base == 0 && i3.has_imm && i3.imm == 0) {
                        found[nf++] = (uint32_t)i0.disp;
                        pos = p3 + i3.len;
                        continue;
                    }
                }
            }
        }
        pos += i0.len;
    }

    if (nf == 2 && found[1] > found[0] && (uint64_t)found[1] + 8ULL <= (uint64_t)(-(int64_t)delta)) {
        out->goocb_delta   = delta;
        out->goocb_red_off = found[0];
        out->goocb_grn_off = found[1];
        out->goocb_state_off = fa_decode_goocb_state(code + pos, scan - pos, found[1] + 8U,
                                                      (uint32_t)-delta);
        out->goocb_valid   = 1;
        return 1;
    }
    return 0;
}

// ============================================================================
// TransportLineManager::update Decoder (2.0/2.1+ and 1.1)
// ============================================================================

static int fa_decode_tlm_2x_code(const uint8_t *code, size_t len, uintptr_t base_addr,
                                 uintptr_t tl_upd_addr, uintptr_t finish_addr, FaTlmInfo *out) {
    if (!code || len < 64U || !out) return 0;
    size_t scan = (len < 512U) ? len : 512U;

    int saw_xadd = 0;
    int32_t reg_off[16];
    for (int i = 0; i < 16; i++) reg_off[i] = -1;
    int beg_reg = -1, grp_reg = -1, found_grp_reg = -1;
    int got_groups = 0, got_sent = 0;

    // Extended detour fields
    int mt_stride_val = 0;
    int map_ptr_off = -1, tick_in_map = -1;
    int atomic_off = -1;
    uintptr_t ctx_vt = 0;
    int grp_ctx_off = -1, grp_id_off = -1, grp_iter_off = -1;
    int32_t node_delta = 0;
    int got_tl_upd = 0, got_finish = 0;
    int last_xadd_off = -1;
    int got_mt_beg = 0, got_mt_end = 0;
    int got_ctx_vt = 0, got_grp_ctx = 0, got_grp_id = 0, got_grp_iter = 0, got_node_delta = 0;
    uint32_t tlm_mask = (1U << 7); // %rdi
    size_t xadd_pos = 0;

    // Pass 1: decode pre-xadd fields, atomic_off, groups_begin/end, grp_reg, and call targets
    size_t pos = 0;
    while (pos < scan) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, scan - pos, &ins)) {
            pos++;
            continue;
        }
        // Track early mov %rdi, %rX (first 48B)
        int pre_tracked = 0;
        if (!saw_xadd && pos < 48U && ins.op_class == 1 && ins.op == 0x89 && ins.mod == 3 &&
            (ins.rex & 8U) && ins.reg == 7 && ins.rm < 16U) {
            tlm_mask |= (1U << ins.rm);
            pre_tracked = 1;
        }
        // sub %rBeg, %rEnd -> mt_begin / mt_end pair
        if (!saw_xadd && !got_mt_beg && ins.op_class == 1 && ins.op == 0x29 && ins.mod == 3 &&
            (ins.rex & 8U) && reg_off[ins.reg] >= 0 && reg_off[ins.rm] == reg_off[ins.reg] + 8) {
            out->mt_begin_off = (uint32_t)reg_off[ins.reg];
            out->mt_end_off   = (uint32_t)reg_off[ins.rm];
            got_mt_beg = 1;
            got_mt_end = 1;
        }
        // mov disp(%rBase), %rDst where rBase came from mov disp(tlm), %rBase -> map_ptr_off & tick_in_map_off
        if (!saw_xadd && tick_in_map < 0 && ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 &&
            (ins.rex & 8U) && ins.mem_base >= 0 && !((tlm_mask >> ins.mem_base) & 1U) &&
            reg_off[ins.mem_base] >= 0 && ins.has_disp && ins.disp >= 0x40 && ins.disp < 0x800) {
            map_ptr_off = reg_off[ins.mem_base];
            tick_in_map = ins.disp;
            out->map_ptr_off     = (uint32_t)map_ptr_off;
            out->tick_in_map_off = (uint32_t)tick_in_map;
        }
        // Track mov disp(%rdi), %rX before lock xadd (mt_begin/mt_end/map_ptr)
        if (!saw_xadd && ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
            !ins.is_rip_rel && ins.mem_base >= 0 && ((tlm_mask >> ins.mem_base) & 1U)) {
            int32_t disp = ins.has_disp ? ins.disp : 0;
            if (disp >= 0 && disp < 512) {
                reg_off[ins.reg] = disp;
                pre_tracked = 1;
            }
        }
        // imul $imm8/$imm32, %rax, %rax -> mt_stride
        if (!saw_xadd && mt_stride_val == 0 && ins.op_class == 1 &&
            (ins.op == 0x6b || ins.op == 0x69) &&
            ins.mod == 3 && (ins.rex & 8U) && ins.has_imm &&
            ins.imm >= 16 && ins.imm <= 256 && (ins.imm & 7) == 0) {
            mt_stride_val = (int)ins.imm;
            out->mt_stride = (uint32_t)mt_stride_val;
        }
        // lea disp(%rip), %rax -> ctx_vtable_addr (before lock xadd)
        if (!saw_xadd && !got_ctx_vt && ins.op_class == 1 && ins.op == 0x8d && ins.is_rip_rel &&
            (ins.rex & 8U) && ins.has_disp && base_addr != 0) {
            ctx_vt = base_addr + pos + ins.len + (uintptr_t)(int64_t)ins.disp;
            out->ctx_vtable_addr = ctx_vt;
            got_ctx_vt = 1;
        }
        // lock xadd %rax, disp(%rdi) -> atomic_off
        if (ins.has_lock && ins.op_class == 2 && ins.op == 0xc1 &&
            ins.mem_base >= 0 && ((tlm_mask >> ins.mem_base) & 1U) &&
            ins.has_disp && ins.disp >= 0 && ins.disp < 512) {
            if (!saw_xadd) {
                atomic_off = ins.disp;
                out->atomic_off = (uint32_t)atomic_off;
                saw_xadd = 1;
                xadd_pos = pos + ins.len;
                for (int i = 0; i < 16; i++) reg_off[i] = -1;
            }
            last_xadd_off = ins.disp;
            pos += ins.len;
            continue;
        }
        if (!saw_xadd && !pre_tracked) {
            int w = x86_written_gpr(&ins);
            if (w >= 0 && w < 16) {
                reg_off[w] = -1;
                tlm_mask &= ~(1U << w);
            }
        }
        if (saw_xadd) {
            int tracked = 0;
            // mov disp(%rdi), %rX
            if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
                !ins.is_rip_rel && ins.mem_base >= 0 && ((tlm_mask >> ins.mem_base) & 1U)) {
                int32_t disp = ins.has_disp ? ins.disp : 0;
                if (disp >= 0 && disp < 512) {
                    reg_off[ins.reg] = disp;
                    tracked = 1;
                }
            }
            // sub %rB, %rE (followed by sar $3, %rE)
            if (!got_groups && ins.op_class == 1 && ins.op == 0x29 && ins.mod == 3 && (ins.rex & 8U)) {
                int rB = ins.reg, rE = ins.rm;
                if (reg_off[rB] >= 0 && reg_off[rE] == reg_off[rB] + 8) {
                    X86Insn nxt;
                    if (x86_decode_insn(code + pos + ins.len, scan - (pos + ins.len), &nxt) &&
                        nxt.op_class == 1 && nxt.op == 0xc1 && (nxt.reg & 7U) == 7U &&
                        nxt.mod == 3 && nxt.rm == rE && nxt.has_imm && nxt.imm == 3) {
                        out->groups_begin_off = (uint32_t)reg_off[rB];
                        out->groups_end_off   = (uint32_t)reg_off[rE];
                        beg_reg = rB;
                        got_groups = 1;
                    }
                }
            }
            // mov (%rBeg, %rIdx, 8), %rGrp
            if (got_groups && found_grp_reg < 0 && ins.op_class == 1 && ins.op == 0x8b &&
                ins.mod == 0 && (ins.rex & 8U) && ins.has_sib && ins.sib_scale == 8U &&
                ins.sib_base == (uint8_t)beg_reg) {
                grp_reg = ins.reg;
                found_grp_reg = ins.reg;
                tracked = 1;
            }
            // Check call rel32 targets (MultithreadingOutput::finish & TransportLine::update)
            if (ins.op_class == 1 && ins.op == 0xe8 && ins.has_imm && base_addr != 0) {
                uintptr_t tgt = base_addr + pos + ins.len + (uintptr_t)(int64_t)ins.imm;
                if (finish_addr != 0 && tgt == finish_addr) got_finish = 1;
                if (tl_upd_addr != 0 && tgt == tl_upd_addr) got_tl_upd = 1;
            }
            if (!tracked) {
                int w = x86_written_gpr(&ins);
                if (w >= 0 && w < 16) {
                    reg_off[w] = -1;
                    if (w == beg_reg) beg_reg = -1;
                    if (w == grp_reg) grp_reg = -1;
                }
            }
        }
        pos += ins.len;
    }

    // Pass 2: knowing grp_reg, scan [xadd_pos, scan) so epilogue blocks placed before grp_reg load are decoded
    if (got_groups && found_grp_reg >= 0) {
        grp_reg = found_grp_reg;
        int32_t grp_ctx_cands[8];
        int n_grp_ctx_cands = 0;
        pos = xadd_pos;
        while (pos < scan) {
            X86Insn ins;
            if (!x86_decode_insn(code + pos, scan - pos, &ins)) {
                pos++;
                continue;
            }
            // movq $0, disp(%rGrp) -> grp_iter_off (before finish)
            if (!got_grp_iter && ins.op_class == 1 && ins.op == 0xc7 && (ins.reg & 7U) == 0U &&
                (ins.rex & 8U) && !ins.is_rip_rel && ins.mem_base == grp_reg &&
                ins.has_imm && ins.imm == 0) {
                int32_t disp = ins.has_disp ? ins.disp : 0;
                if (disp >= 0x10 && disp <= 0x100) {
                    grp_iter_off = disp;
                    out->grp_iter_off = (uint32_t)grp_iter_off;
                    got_grp_iter = 1;
                }
            }
            // mov %r12, disp(%rGrp) (restore saved ctx) -> collect candidates, filter after pass
            if (n_grp_ctx_cands < 8 && ins.op_class == 1 && ins.op == 0x89 && ins.mod != 3 &&
                (ins.rex & 8U) && !ins.is_rip_rel && ins.mem_base == grp_reg) {
                int32_t disp = ins.has_disp ? ins.disp : 0;
                if (disp >= 0 && disp <= 0x40) {
                    grp_ctx_cands[n_grp_ctx_cands++] = disp;
                }
            }
            // mov disp(%rGrp), %esi (32-bit group id before finish call)
            if (!got_grp_id && ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 &&
                !(ins.rex & 8U) && !ins.pfx66 && ins.reg == 6 &&
                !ins.is_rip_rel && ins.mem_base == grp_reg) {
                int32_t disp = ins.has_disp ? ins.disp : 0;
                if (disp >= 0x10 && disp <= 0x80) {
                    grp_id_off = disp;
                    out->grp_id_off = (uint32_t)grp_id_off;
                    got_grp_id = 1;
                }
            }
            // lea disp(%rGrp), %rSent
            if (!got_sent && ins.op_class == 1 && ins.op == 0x8d &&
                ins.mod != 3 && (ins.rex & 8U) && !ins.is_rip_rel && ins.mem_base == grp_reg) {
                int32_t disp = ins.has_disp ? ins.disp : 0;
                if (disp >= 0x10 && disp <= 0x100) {
                    out->grp_sent_off = (uint32_t)disp;
                    got_sent = 1;
                }
            }
            // add $imm8/$imm32, %rdi right before call TransportLine::update -> node_delta
            if (!got_node_delta && ins.op_class == 1 && (ins.op == 0x83 || ins.op == 0x81) &&
                (ins.reg & 7U) == 0U && ins.mod == 3 && ins.rm == 7 && (ins.rex & 8U) &&
                ins.has_imm && ins.imm < 0 && ins.imm >= -1024) {
                node_delta = (int32_t)ins.imm;
                out->node_delta = node_delta;
                got_node_delta = 1;
            }
            pos += ins.len;
        }
        for (int i = 0; i < n_grp_ctx_cands; i++) {
            int32_t d = grp_ctx_cands[i];
            if (d != grp_iter_off && d != grp_id_off && (uint32_t)d != out->grp_sent_off) {
                grp_ctx_off = d;
                out->grp_ctx_off = (uint32_t)grp_ctx_off;
                got_grp_ctx = 1;
                break;
            }
        }
    }

    if (got_groups && got_sent) {
        out->state_ptr_off = 0;
        out->is_v11 = 0;
        out->valid  = 1;
        if (got_mt_beg && got_mt_end && mt_stride_val > 0 && map_ptr_off >= 0 && tick_in_map >= 0 &&
            atomic_off >= 0 && last_xadd_off == atomic_off && got_ctx_vt &&
            got_grp_ctx && got_grp_id && got_grp_iter && got_node_delta &&
            grp_ctx_off != grp_iter_off && grp_ctx_off != grp_id_off &&
            (uint32_t)grp_ctx_off != out->grp_sent_off && grp_iter_off != grp_id_off &&
            tl_upd_addr != 0 && finish_addr != 0 && got_tl_upd && got_finish) {
            out->tl_update_addr = tl_upd_addr;
            out->finish_addr    = finish_addr;
            out->detour_valid   = 1;
        }
        return 1;
    }
    return 0;
}

static int fa_decode_tlm_11_code(const uint8_t *tlm_code, size_t tlm_len,
                                 const uint8_t *st_code, size_t st_len, FaTlmInfo *out) {
    if (!tlm_code || tlm_len < 64U || !st_code || st_len < 64U || !out) return 0;

    // Step 1: decode grp_sent_off & groups_begin/end from TransportLineUpdateState::update()
    size_t scan_st = (st_len < 384U) ? st_len : 384U;
    int32_t reg_off[16];
    for (int i = 0; i < 16; i++) reg_off[i] = -1;
    int state_reg_mask = (1 << 7); // %rdi
    int beg_reg = -1, grp_reg = -1;
    int got_groups = 0, got_sent = 0;

    size_t pos = 0;
    while (pos < scan_st) {
        X86Insn ins;
        if (!x86_decode_insn(st_code + pos, scan_st - pos, &ins)) {
            pos++;
            continue;
        }
        int tracked = 0;
        if (ins.op_class == 1 && ins.op == 0x89 && ins.mod == 3 && (ins.rex & 8U) &&
            ins.reg == 7 && ins.rm < 16U) {
            state_reg_mask |= (1 << ins.rm);
            tracked = 1;
        }
        // Track mov (%rState), %rPtr (e.g. mov (%r14), %rax)
        if (ins.op_class == 1 && ins.op == 0x8b && ins.mod == 0 && (ins.rex & 8U) &&
            !ins.is_rip_rel && ins.mem_base >= 0 && ((state_reg_mask >> ins.mem_base) & 1) && !ins.has_sib) {
            state_reg_mask |= (1 << ins.reg);
            pos += ins.len;
            continue;
        }
        if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
            !ins.is_rip_rel && ins.mem_base >= 0 && ((state_reg_mask >> ins.mem_base) & 1)) {
            int32_t disp = ins.has_disp ? ins.disp : 0;
            if (disp >= 0 && disp < 256) {
                reg_off[ins.reg] = disp;
                tracked = 1;
            }
        }
        // mov (%rBeg, %rIdx, 8), %rGrp
        if (ins.op_class == 1 && ins.op == 0x8b && ins.mod == 0 && (ins.rex & 8U) &&
            ins.has_sib && ins.sib_scale == 8U && reg_off[ins.sib_base] >= 0) {
            beg_reg = ins.sib_base;
            grp_reg = ins.reg;
            out->groups_begin_off = (uint32_t)reg_off[beg_reg];
            out->groups_end_off   = (uint32_t)reg_off[beg_reg] + 8U;
            got_groups = 1;
            tracked = 1;
        }
        if (grp_reg >= 0 && !got_sent && ins.op_class == 1 && ins.op == 0x8d &&
            ins.mod != 3 && (ins.rex & 8U) && !ins.is_rip_rel && ins.mem_base == grp_reg) {
            int32_t disp = ins.has_disp ? ins.disp : 0;
            if (disp >= 0x10 && disp <= 0x100) {
                out->grp_sent_off = (uint32_t)disp;
                got_sent = 1;
                break;
            }
        }
        if (!tracked) {
            int w = x86_written_gpr(&ins);
            if (w >= 0 && w < 16) {
                state_reg_mask &= ~(1 << w);
                reg_off[w] = -1;
                if (w == grp_reg) grp_reg = -1;
            }
        }
        pos += ins.len;
    }
    if (!got_groups || !got_sent) return 0;

    // Step 2: decode state_ptr_off from TransportLineManager::update(MapTick, ThreadPool&)
    size_t scan_tlm = (tlm_len < 3072U) ? tlm_len : 3072U;
    uint32_t tlm_mask = (1U << 7);
    int32_t tlm_off[16];
    for (int i = 0; i < 16; i++) tlm_off[i] = -1;
    int got_state_ptr = 0;

    pos = 0;
    while (pos < scan_tlm) {
        X86Insn ins;
        if (!x86_decode_insn(tlm_code + pos, scan_tlm - pos, &ins)) {
            pos++;
            continue;
        }
        int tracked = 0;
        if (pos < 32U && ins.op_class == 1 && ins.op == 0x89 && ins.mod == 3 && (ins.rex & 8U) &&
            ins.reg == 7 && ins.rm < 16U) {
            tlm_mask |= (1U << ins.rm);
            tracked = 1;
        }
        if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
            !ins.is_rip_rel && ins.mem_base >= 0 && ((tlm_mask >> ins.mem_base) & 1U)) {
            int32_t disp = ins.has_disp ? ins.disp : 0;
            if (disp >= 0x10 && disp < 256) {
                tlm_off[ins.reg] = disp;
                tracked = 1;
            }
        }
        // mov end_off(%rState), %rY followed by sub beg_off(%rState), %rY
        if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
            !ins.is_rip_rel && ins.mem_base >= 0 && tlm_off[ins.mem_base] >= 0) {
            int32_t disp = ins.has_disp ? ins.disp : 0;
            if (disp >= 0 && (uint32_t)disp == out->groups_end_off) {
                int rState = ins.mem_base;
                int rY = ins.reg;
                X86Insn nxt;
                if (x86_decode_insn(tlm_code + pos + ins.len, scan_tlm - (pos + ins.len), &nxt) &&
                    nxt.op_class == 1 && nxt.op == 0x2b && nxt.mod != 3 && (nxt.rex & 8U) &&
                    !nxt.is_rip_rel && nxt.reg == rY && nxt.mem_base == rState) {
                    int32_t ndisp = nxt.has_disp ? nxt.disp : 0;
                    if (ndisp >= 0 && (uint32_t)ndisp == out->groups_begin_off) {
                        out->state_ptr_off = (uint32_t)tlm_off[rState];
                        got_state_ptr = 1;
                        break;
                    }
                }
            }
        }
        if (!tracked) {
            int w = x86_written_gpr(&ins);
            if (w >= 0 && w < 16) {
                tlm_mask &= ~(1U << w);
                tlm_off[w] = -1;
            }
        }
        pos += ins.len;
    }

    if (!got_state_ptr) return 0;
    out->is_v11 = 1;
    out->valid  = 1;
    return 1;
}

// ============================================================================
// ElectricNetworkManager::update Decoder (1.1, 2.0, and 2.1+)
// ============================================================================

static int fa_decode_enm_code(const uint8_t *code, size_t len, int is_v11, FaEnmInfo *out) {
    if (!code || len < 64U || !out) return 0;
    size_t scan = (len < 2048U) ? len : 2048U;

    uint32_t enm_mask = (1U << 7); // %rdi
    int32_t  flag_off = -1;
    int32_t  net_list_off = is_v11 ? 0 : -1;
    int32_t  sub_list_off = -1;
    int32_t  esg_beg = -1, esg_end = -1;
    int32_t  esg_vec_reg = -1;
    int32_t  esg_ptr_reg = -1;
    int32_t  esg_mem_beg = -1, esg_mem_end = -1, esg_mem_ptr_off = -1;
    uint32_t esg_mem_stride = 0;
    int32_t  mem_reg = -1;
    int32_t  tree_hdr = -1, tree_left = -1;
    int32_t  vec_beg = -1, vec_end = -1;

    int32_t  lea_off[16];
    int32_t  mov_off[16];
    int32_t  esg_mov_off[16];
    int32_t  net_reg = -1;
    int32_t  sub_reg = -1;
    int32_t  node_reg = -1;
    int32_t  node_mov_off[16];
    for (int i = 0; i < 16; i++) {
        lea_off[i] = -1;
        mov_off[i] = -1;
        esg_mov_off[i] = -1;
        node_mov_off[i] = -1;
    }
    int saw_tree_inc = 0;
    int got_net_list = is_v11 ? 1 : 0;
    int got_sub_list = 0;
    int sub_saw_lea = 0;

    size_t pos = 0;
    while (pos < scan) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, scan - pos, &ins)) {
            pos++;
            continue;
        }
        int tracked = 0;
        // Alias %rdi -> %rX in first 48B
        if (pos < 48U && ins.op_class == 1 && ins.op == 0x89 && ins.mod == 3 &&
            (ins.rex & 8U) && ins.reg == 7 && ins.rm < 16U) {
            enm_mask |= (1U << ins.rm);
            tracked = 1;
        }
        // xchg %al, disp(%rdi) -> flag_off (2.0/2.1+)
        if (!is_v11 && flag_off < 0 && ins.op_class == 1 && ins.op == 0x86 &&
            ins.mod != 3 && !ins.is_rip_rel && ins.mem_base >= 0 && ((enm_mask >> ins.mem_base) & 1U) &&
            ins.has_disp && ins.disp >= 0x10 && ins.disp < 0x200) {
            flag_off = ins.disp;
        }
        // lea disp(enm), %rX -> candidate net_list_off (2.0/2.1+)
        if (!is_v11 && !got_net_list && ins.op_class == 1 && ins.op == 0x8d &&
            ins.mod != 3 && (ins.rex & 8U) && !ins.is_rip_rel && ins.mem_base >= 0 &&
            ((enm_mask >> ins.mem_base) & 1U)) {
            int32_t d = ins.has_disp ? ins.disp : 0;
            if (d >= 0 && d < 0x100) {
                lea_off[ins.reg] = d;
                tracked = 1;
                if (mov_off[ins.reg] == d) {
                    net_list_off = d;
                    net_reg = ins.reg;
                    got_net_list = 1;
                }
            }
        }
        // mov disp(enm), %rX -> pair with lea disp(enm) (2.0/2.1+) or head of list (1.1)
        if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
            !ins.is_rip_rel && ins.mem_base >= 0 && ((enm_mask >> ins.mem_base) & 1U)) {
            int32_t d = ins.has_disp ? ins.disp : 0;
            if (!got_net_list && d >= 0 && d < 0x100) {
                mov_off[ins.reg] = d;
                tracked = 1;
                for (int r = 0; r < 16; r++) {
                    if (lea_off[r] == d) {
                        net_list_off = d;
                        net_reg = ins.reg;
                        got_net_list = 1;
                        break;
                    }
                }
            } else if (is_v11 && net_reg < 0 && d == 0 && !ins.has_sib) {
                net_reg = ins.reg;
                tracked = 1;
            }
        }
        // On 2.x, handle mov disp(enm) before lea disp(enm)
        if (!is_v11 && !got_net_list && ins.op_class == 1 && ins.op == 0x8d &&
            ins.mod != 3 && (ins.rex & 8U) && !ins.is_rip_rel && ins.mem_base >= 0 &&
            ((enm_mask >> ins.mem_base) & 1U)) {
            int32_t d = ins.has_disp ? ins.disp : 0;
            if (d >= 0 && d < 0x100) {
                for (int r = 0; r < 16; r++) {
                    if (mov_off[r] == d) {
                        net_list_off = d;
                        net_reg = r;
                        got_net_list = 1;
                        break;
                    }
                }
            }
        }
        // Detect sub_list_off from net_reg: pair of lea/mov at same disp (0x08..0x40), in either order
        if (got_net_list && !got_sub_list && net_reg >= 0 && ins.mem_base == net_reg &&
            ins.has_disp && ins.disp >= 0x08 && ins.disp <= 0x40 && (ins.rex & 8U)) {
            if (ins.op_class == 1 && ins.op == 0x8d) {
                if (sub_list_off == ins.disp && sub_reg >= 0) {
                    got_sub_list = 1;
                } else {
                    sub_list_off = ins.disp;
                    sub_saw_lea = 1;
                }
            } else if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3) {
                if (sub_saw_lea && sub_list_off == ins.disp) {
                    sub_reg = ins.reg;
                    got_sub_list = 1;
                } else {
                    sub_list_off = ins.disp;
                    sub_reg = ins.reg;
                    sub_saw_lea = 0;
                }
            }
        }
        // Inside sub_reg: distinguish Mode 1 (ESG ptr vector, 2.1+) vs Mode 2 (_Rb_tree, 1.1/2.0)
        if (got_sub_list && sub_reg >= 0) {
            if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
                ins.mem_base == sub_reg && ins.has_disp && ins.disp >= 0x20 && ins.disp <= 0x200) {
                int32_t d = ins.disp;
                if (d >= 0x100 && tree_left < 0) {
                    tree_left = d;
                    node_reg = ins.reg;
                } else if (d >= 0x20 && d < 0x100) {
                    if (esg_beg < 0) {
                        esg_beg = d;
                        esg_vec_reg = ins.reg;
                    } else if (esg_end < 0 && d == esg_beg + 8) {
                        esg_end = d;
                    } else if (esg_end < 0 && esg_beg == d + 8) {
                        esg_end = esg_beg;
                        esg_beg = d;
                        esg_vec_reg = ins.reg;
                    }
                }
            }
            if (ins.op_class == 1 && ins.op == 0x8d && ins.mod != 3 && (ins.rex & 8U) &&
                ins.mem_base == sub_reg && ins.has_disp && ins.disp >= 0x100 && ins.disp <= 0x200) {
                if (tree_hdr < 0) tree_hdr = ins.disp;
            }
            // Look for mov 0x28(%node), %r / mov 0x30(%node), %r in Mode 2
            if (tree_left >= 0 && tree_hdr >= 0 && node_reg >= 0 &&
                ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
                ins.mem_base == node_reg && ins.has_disp && ins.disp >= 0x18 && ins.disp <= 0x60) {
                node_mov_off[ins.reg] = ins.disp;
                tracked = 1;
                int32_t d = ins.disp;
                for (int r = 0; r < 16; r++) {
                    if (node_mov_off[r] == d + 8) {
                        vec_beg = d;
                        vec_end = d + 8;
                        break;
                    } else if (node_mov_off[r] == d - 8) {
                        vec_beg = d - 8;
                        vec_end = d;
                        break;
                    }
                }
            }
            if (tree_left >= 0 && tree_hdr >= 0 && ins.op_class == 1 && ins.op == 0xe8) {
                saw_tree_inc = 1;
            }
            if (saw_tree_inc && vec_beg >= 0 && vec_end >= 0) {
                break;
            }
            // Mode 1 (2.1+): decode ESG::members vector (0x28/0x30), stride (0x30), and Entity* offset (0x08)
            if (esg_beg >= 0 && esg_end == esg_beg + 8 && tree_left < 0) {
                if (esg_ptr_reg < 0 && esg_vec_reg >= 0 &&
                    ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
                    !ins.has_sib && ins.mem_base == esg_vec_reg && (!ins.has_disp || ins.disp == 0)) {
                    esg_ptr_reg = ins.reg;
                } else if (esg_ptr_reg >= 0) {
                    if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
                        ins.mem_base == esg_ptr_reg && ins.has_disp && ins.disp >= 0x10 && ins.disp <= 0x90) {
                        esg_mov_off[ins.reg] = ins.disp;
                    } else if (esg_mem_stride == 0 && ins.op_class == 1 && (ins.op == 0x83 || ins.op == 0x81) &&
                               (ins.reg & 7U) == 0U && ins.mod == 3 && (ins.rex & 8U) &&
                               ins.has_imm && ins.imm >= 16 && ins.imm <= 512 &&
                               esg_mov_off[ins.rm] >= 0) {
                        int32_t d = esg_mov_off[ins.rm];
                        for (int r = 0; r < 16; r++) {
                            if (esg_mov_off[r] == d + 8) {
                                esg_mem_beg = d;
                                esg_mem_end = d + 8;
                                esg_mem_stride = (uint32_t)ins.imm;
                                mem_reg = ins.rm;
                                break;
                            }
                        }
                    } else if (esg_mem_stride > 0 && esg_mem_ptr_off < 0 && mem_reg >= 0 &&
                               ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
                               ins.mem_base == mem_reg &&
                               (!ins.has_disp || (ins.disp >= 0 && ins.disp < (int32_t)esg_mem_stride &&
                                                  (ins.disp & 7) == 0))) {
                        esg_mem_ptr_off = ins.has_disp ? ins.disp : 0;
                        break;
                    }
                }
            }
        }
        if (!tracked) {
            int w = x86_written_gpr(&ins);
            if (w >= 0 && w < 16) {
                enm_mask &= ~(1U << w);
                lea_off[w] = -1;
                mov_off[w] = -1;
                node_mov_off[w] = -1;
            }
        }
        pos += ins.len;
    }

    if (!got_net_list || !got_sub_list) return 0;
    if (!is_v11 && flag_off < 0) return 0;

    if (tree_hdr >= 0 && tree_left >= 0 && tree_left == tree_hdr + 0x10 &&
        vec_beg >= 0 && vec_end == vec_beg + 8 && saw_tree_inc) {
        out->flag_off      = (uint32_t)(is_v11 ? 0 : flag_off);
        out->net_list_off  = (uint32_t)net_list_off;
        out->sub_list_off  = (uint32_t)sub_list_off;
        out->tree_hdr_off  = (uint32_t)tree_hdr;
        out->tree_left_off = (uint32_t)tree_left;
        out->vec_begin_off = (uint32_t)vec_beg;
        out->vec_end_off   = (uint32_t)vec_end;
        out->mode          = 2;
        out->is_v11        = is_v11;
        out->valid         = 1;
        return 1;
    }
    if (esg_beg >= 0 && esg_end == esg_beg + 8 && !is_v11) {
        out->flag_off          = (uint32_t)flag_off;
        out->net_list_off      = (uint32_t)net_list_off;
        out->sub_list_off      = (uint32_t)sub_list_off;
        out->esg_begin_off     = (uint32_t)esg_beg;
        out->esg_end_off       = (uint32_t)esg_end;
        out->esg_mem_begin_off = (esg_mem_stride > 0) ? (uint32_t)esg_mem_beg : 0U;
        out->esg_mem_end_off   = (esg_mem_stride > 0) ? (uint32_t)esg_mem_end : 0U;
        out->esg_mem_stride    = esg_mem_stride;
        out->esg_mem_ptr_off   = (esg_mem_stride > 0 && esg_mem_ptr_off >= 0) ? (uint32_t)esg_mem_ptr_off : 0U;
        out->mode              = 1;
        out->is_v11            = 0;
        out->valid             = 1;
        return 1;
    }
    return 0;
}

// ============================================================================
// FluidFlowManager::update Decoder (2.0 & 2.1+, including shrink-wrapped 2.1)
// ============================================================================

static int fa_decode_ffm_code(const uint8_t *code, size_t len, uintptr_t base_addr, FaFfmInfo *out) {
    if (!code || len < 64U || !out) return 0;
    size_t scan = (len < 320U) ? len : 320U;

    size_t hook_off = 0;
    int pre_claimed = 0;
    int32_t flag_off = -1;

    // Detect 2.1.28 shrink-wrapped fast-return guard:
    //   mov $1, %al; xchg %al, disp(%rdi); test $1, %al; jne <ret>
    X86Insn g0, g1, g2, g3;
    size_t p = 0;
    if (x86_decode_insn(code + p, scan - p, &g0) &&
        g0.op_class == 1 && g0.op == 0xb0 && g0.has_imm && g0.imm == 1) {
        size_t p1 = p + g0.len;
        if (x86_decode_insn(code + p1, scan - p1, &g1) &&
            g1.op_class == 1 && g1.op == 0x86 && g1.mod != 3 && g1.mem_base == 7 &&
            g1.has_disp && g1.disp >= 0x08 && g1.disp < 0x100) {
            size_t p2 = p1 + g1.len;
            if (x86_decode_insn(code + p2, scan - p2, &g2) &&
                g2.op_class == 1 && g2.op == 0xa8 && g2.has_imm && g2.imm == 1) {
                size_t p3 = p2 + g2.len;
                if (x86_decode_insn(code + p3, scan - p3, &g3) &&
                    g3.is_branch && ((g3.op_class == 1 && g3.op == 0x75) ||
                                     (g3.op_class == 2 && g3.op == 0x85))) {
                    int64_t tgt_off = (int64_t)(p3 + g3.len) + g3.imm;
                    if (tgt_off > 0 && (size_t)tgt_off < len && code[tgt_off] == 0xc3) {
                        size_t candidate = p3 + g3.len;
                        if (fa_decode_prologue_len(code + candidate, len - candidate) >= 14U) {
                            hook_off    = candidate;
                            pre_claimed = 1;
                            flag_off    = g1.disp;
                        }
                    }
                }
            }
        }
    }

    if (!pre_claimed) {
        if (fa_decode_prologue_len(code, len) < 14U) return 0;
    }

    uint32_t ffm_mask = (1U << 7); // %rdi
    int32_t  ffm_mov[16];
    for (int i = 0; i < 16; i++) ffm_mov[i] = -1;
    int32_t  begin_off = -1, end_off = -1;
    int32_t  seg_ptr_off = 0;
    int      fb_reg = -1;
    int      last_seg_cand = -1;
    int      saw_test_rax = 0;

    size_t pos = hook_off;
    while (pos < scan) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, scan - pos, &ins)) {
            pos++;
            continue;
        }
        int tracked = 0;
        if (pos < hook_off + 48U && ins.op_class == 1 && ins.op == 0x89 && ins.mod == 3 &&
            (ins.rex & 8U) && ins.reg == 7 && ins.rm < 16U) {
            ffm_mask |= (1U << ins.rm);
            tracked = 1;
        }
        if (!pre_claimed && flag_off < 0 && ins.op_class == 1 && ins.op == 0x86 &&
            ins.mod != 3 && !ins.is_rip_rel && ins.mem_base >= 0 && ((ffm_mask >> ins.mem_base) & 1U) &&
            ins.has_disp && ins.disp >= 0x08 && ins.disp < 0x100) {
            flag_off = ins.disp;
        }
        if (begin_off < 0 && ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
            !ins.is_rip_rel && ins.mem_base >= 0 && ((ffm_mask >> ins.mem_base) & 1U) &&
            ins.has_disp && ins.disp >= 0x10 && ins.disp < 0x100) {
            ffm_mov[ins.reg] = ins.disp;
            tracked = 1;
            for (int r = 0; r < 16; r++) {
                if (ffm_mov[r] == ins.disp + 8) {
                    begin_off = ins.disp;
                    end_off   = ins.disp + 8;
                    break;
                } else if (ffm_mov[r] == ins.disp - 8) {
                    begin_off = ins.disp - 8;
                    end_off   = ins.disp;
                    break;
                }
            }
        }
        // Track load of FluidBox* from begin vector: mov (%rVec, %rIdx, 8), %rFb
        if (begin_off >= 0 && fb_reg < 0 && ins.op_class == 1 && ins.op == 0x8b &&
            ins.mod == 0 && (ins.rex & 8U) && ins.has_sib && ins.sib_scale == 8U &&
            ins.sib_index != 4U) {
            fb_reg = ins.reg;
        }
        // Detect optional seg_ptr_off (2.1+): mov disp(%rFb), %rax; ... test %rax,%rax; cmove
        if (fb_reg >= 0 && seg_ptr_off == 0) {
            if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
                ins.reg == 0 && ins.mem_base == fb_reg && ins.has_disp &&
                ins.disp >= 0x40 && ins.disp < 0x200) {
                last_seg_cand = ins.disp;
                saw_test_rax = 0;
            } else if (last_seg_cand > 0 && ins.op_class == 1 && ins.op == 0x85 &&
                       ins.mod == 3 && (ins.rex & 8U) && ins.reg == 0 && ins.rm == 0) {
                saw_test_rax = 1;
            } else if (saw_test_rax && ins.op_class == 2 && ins.op == 0x44) {
                seg_ptr_off = last_seg_cand;
                break;
            }
        }
        if (!tracked) {
            int w = x86_written_gpr(&ins);
            if (w >= 0 && w < 16) {
                ffm_mask &= ~(1U << w);
                ffm_mov[w] = -1;
            }
        }
        pos += ins.len;
    }

    if (flag_off < 0 || begin_off < 0 || end_off != begin_off + 8) return 0;
    out->addr        = base_addr;
    out->hook_addr   = base_addr + hook_off;
    out->func_len    = len;
    out->flag_off    = (uint32_t)flag_off;
    out->begin_off   = (uint32_t)begin_off;
    out->end_off     = (uint32_t)end_off;
    out->seg_ptr_off = (uint32_t)seg_ptr_off;
    out->pre_claimed = pre_claimed;
    out->valid       = 1;
    return 1;
}

static int fa_decode_en_cat_code(const uint8_t *code, size_t len, FaEnmInfo *out) {
    if (!code || len < 32U || !out) return 0;
    size_t scan = (len < 1536U) ? len : 1536U;
    struct {
        int32_t  beg_reg;
        int32_t  outer_disp;
        int32_t  inner_disp;
        uint32_t cat_stride;
    } cands[16];
    int nc = 0;
    int32_t last_base[16], last_disp[16];
    for (int r = 0; r < 16; r++) { last_base[r] = -1; last_disp[r] = -1; }

    size_t pos = 0;
    while (pos < scan) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, scan - pos, &ins)) {
            pos++;
            continue;
        }
        if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
            !ins.is_rip_rel && ins.mem_base >= 0 && ins.has_disp) {
            // Check inner load pair for any tracked outer candidate
            if (ins.disp >= 0x00 && ins.disp <= 0x40) {
                for (int c = 0; c < nc; c++) {
                    if (cands[c].beg_reg == ins.mem_base && cands[c].inner_disp < 0) {
                        for (int r = 0; r < 16; r++) {
                            if (last_base[r] == ins.mem_base && last_disp[r] + 8 == ins.disp) {
                                cands[c].inner_disp = last_disp[r];
                                break;
                            } else if (last_base[r] == ins.mem_base && last_disp[r] - 8 == ins.disp) {
                                cands[c].inner_disp = ins.disp;
                                break;
                            }
                        }
                    }
                }
            }
            // Record new outer vector candidate pairs (disp in 0x40..0x200)
            if (ins.disp >= 0x40 && ins.disp <= 0x200 && nc < 16) {
                for (int r = 0; r < 16; r++) {
                    if (last_base[r] == ins.mem_base && last_disp[r] + 8 == ins.disp) {
                        for (int c = 0; c < nc; c++) {
                            if (cands[c].beg_reg == r &&
                                (cands[c].inner_disp < 0 || cands[c].cat_stride == 0U)) {
                                cands[c].beg_reg = -1;
                            }
                        }
                        cands[nc].beg_reg    = r;
                        cands[nc].outer_disp = last_disp[r];
                        cands[nc].inner_disp = -1;
                        cands[nc].cat_stride = 0U;
                        nc++;
                        break;
                    } else if (last_base[r] == ins.mem_base && last_disp[r] - 8 == ins.disp) {
                        for (int c = 0; c < nc; c++) {
                            if (cands[c].beg_reg == (int32_t)ins.reg &&
                                (cands[c].inner_disp < 0 || cands[c].cat_stride == 0U)) {
                                cands[c].beg_reg = -1;
                            }
                        }
                        cands[nc].beg_reg    = ins.reg;
                        cands[nc].outer_disp = ins.disp;
                        cands[nc].inner_disp = -1;
                        cands[nc].cat_stride = 0U;
                        nc++;
                        break;
                    }
                }
            }
            if (ins.reg < 16U) {
                for (int c = 0; c < nc; c++) {
                    if (cands[c].beg_reg == (int32_t)ins.reg &&
                        (cands[c].inner_disp < 0 || cands[c].cat_stride == 0U)) {
                        cands[c].beg_reg = -1;
                    }
                }
                last_base[ins.reg] = ins.mem_base;
                last_disp[ins.reg] = ins.disp;
            }
        } else if (ins.op_class == 1 && (ins.op == 0x83 || ins.op == 0x81) &&
                   ins.mod == 3 && (ins.rex & 8U) && ins.has_imm) {
            int64_t step = (ins.reg == 0U) ? ins.imm : (ins.reg == 5U ? -ins.imm : 0);
            if (step >= 0x20 && step <= 0x80 && (step & 7) == 0) {
                for (int c = 0; c < nc; c++) {
                    if (cands[c].beg_reg == (int32_t)ins.rm && cands[c].cat_stride == 0U) {
                        cands[c].cat_stride = (uint32_t)step;
                        if (cands[c].inner_disp >= 0) {
                            out->cat_begin_off = (uint32_t)cands[c].outer_disp;
                            out->cat_end_off   = (uint32_t)(cands[c].outer_disp + 8);
                            out->cat_stride    = cands[c].cat_stride;
                            out->src_begin_off = (uint32_t)cands[c].inner_disp;
                            out->src_end_off   = (uint32_t)(cands[c].inner_disp + 8);
                            out->has_cat_loop  = 1;
                            return 1;
                        }
                    }
                }
            }
        } else {
            int w = x86_written_gpr(&ins);
            if (w >= 0 && w < 16) {
                for (int c = 0; c < nc; c++) {
                    if (cands[c].beg_reg == w &&
                        (cands[c].inner_disp < 0 || cands[c].cat_stride == 0U)) {
                        cands[c].beg_reg = -1;
                    }
                }
                last_base[w] = -1;
                last_disp[w] = -1;
            }
        }
        pos += ins.len;
    }

    for (int c = 0; c < nc; c++) {
        if (cands[c].inner_disp >= 0 && cands[c].cat_stride > 0U) {
            out->cat_begin_off = (uint32_t)cands[c].outer_disp;
            out->cat_end_off   = (uint32_t)(cands[c].outer_disp + 8);
            out->cat_stride    = cands[c].cat_stride;
            out->src_begin_off = (uint32_t)cands[c].inner_disp;
            out->src_end_off   = (uint32_t)(cands[c].inner_disp + 8);
            out->has_cat_loop  = 1;
            return 1;
        }
    }
    return 0;
}

static int fa_decode_hbm_code(const uint8_t *code, size_t len, uintptr_t base_addr,
                              int is_v11, const uint8_t *grp_code, size_t grp_len,
                              FaHbmInfo *out) {
    if (!code || len < 32U || !out) return 0;
    if (fa_decode_prologue_len(code, len) < 14U) return 0;
    size_t scan = (len < 768U) ? len : 768U;

    uint32_t this_mask = (1U << 7); // %rdi
    int32_t mov_disp[16];
    for (int i = 0; i < 16; i++) mov_disp[i] = -1;
    int32_t vec_beg = -1, vec_end = -1;
    int32_t net_beg = -1, net_end = -1;
    uint32_t buf_stride = 0U;

    size_t pos = 0;
    while (pos < scan) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, scan - pos, &ins)) {
            pos++;
            continue;
        }
        int tracked = 0;
        if (pos < 64U && ins.op_class == 1 && ins.op == 0x89 && ins.mod == 3 &&
            (ins.rex & 8U) && ins.reg == 7 && ins.rm < 16U) {
            this_mask |= (1U << ins.rm);
            tracked = 1;
        }
        if (vec_beg < 0 && ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 &&
            (ins.rex & 8U) && !ins.is_rip_rel && ins.mem_base >= 0 &&
            ((this_mask >> ins.mem_base) & 1U) && ins.has_disp &&
            ins.disp >= 0x20 && ins.disp < 0x100) {
            mov_disp[ins.reg] = ins.disp;
            tracked = 1;
            for (int r = 0; r < 16; r++) {
                if (mov_disp[r] == ins.disp + 8) {
                    vec_beg = ins.disp;
                    vec_end = ins.disp + 8;
                    break;
                } else if (mov_disp[r] == ins.disp - 8) {
                    vec_beg = ins.disp - 8;
                    vec_end = ins.disp;
                    break;
                }
            }
        }
        // Fallback for sub disp(%rdi), %rax paired with prior mov disp+8(%rdi), %rax (2.0.77)
        if (vec_beg < 0 && ins.op_class == 1 && ins.op == 0x2b && ins.mod != 3 &&
            (ins.rex & 8U) && !ins.is_rip_rel && ins.mem_base >= 0 &&
            ((this_mask >> ins.mem_base) & 1U) && ins.has_disp &&
            ins.disp >= 0x20 && ins.disp < 0x100 && ins.reg < 16U &&
            mov_disp[ins.reg] == ins.disp + 8) {
            vec_beg = ins.disp;
            vec_end = ins.disp + 8;
        }
        if (vec_beg >= 0 && buf_stride == 0U && ins.op_class == 1 &&
            (ins.op == 0x83 || ins.op == 0x81) && ins.mod == 3 && (ins.rex & 8U) &&
            ins.has_imm) {
            int64_t step = (ins.reg == 0U) ? ins.imm : (ins.reg == 5U ? -ins.imm : 0);
            if (step == 0x80) buf_stride = 0x80U;
        }
        if (!tracked) {
            int w = x86_written_gpr(&ins);
            if (w >= 0 && w < 16) {
                this_mask &= ~(1U << w);
                mov_disp[w] = -1;
            }
        }
        pos += ins.len;
    }

    if (vec_beg < 0 || vec_end != vec_beg + 8) return 0;

    // Detect HeatNetwork buffer begin/end (0x00/0x08) and stride in main or updateGroupInThread
    const uint8_t *icode = (grp_code && grp_len >= 32U) ? grp_code : code;
    size_t ilen = (grp_code && grp_len >= 32U) ? grp_len : len;
    if (ilen > 768U) ilen = 768U;
    int32_t last_mb[16];
    int32_t last_md[16];
    for (int i = 0; i < 16; i++) { last_mb[i] = -1; last_md[i] = -1; }
    pos = 0;
    while (pos < ilen) {
        X86Insn ins;
        if (!x86_decode_insn(icode + pos, ilen - pos, &ins)) {
            pos++;
            continue;
        }
        if (net_beg < 0 && ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 &&
            (ins.rex & 8U) && !ins.is_rip_rel && ins.mem_base >= 0 &&
            (ins.disp == 0x00 || ins.disp == 0x08)) {
            for (int r = 0; r < 16; r++) {
                if (last_mb[r] == ins.mem_base &&
                    ((last_md[r] == 0x00 && ins.disp == 0x08) ||
                     (last_md[r] == 0x08 && ins.disp == 0x00))) {
                    net_beg = 0;
                    net_end = 8;
                    break;
                }
            }
            if (ins.reg < 16U) {
                last_mb[ins.reg] = ins.mem_base;
                last_md[ins.reg] = ins.disp;
            }
        } else if (net_beg < 0 && ins.op_class == 1 && ins.op == 0x39 && ins.mod != 3 &&
                   (ins.rex & 8U) && !ins.is_rip_rel && ins.mem_base >= 0 &&
                   ins.disp == 0x08 && ins.reg < 16U &&
                   last_mb[ins.reg] == ins.mem_base && last_md[ins.reg] == 0x00) {
            net_beg = 0;
            net_end = 8;
        }
        if (buf_stride == 0U && ins.op_class == 1 && (ins.op == 0x83 || ins.op == 0x81) &&
            ins.mod == 3 && (ins.rex & 8U) && ins.has_imm) {
            int64_t step = (ins.reg == 0U) ? ins.imm : (ins.reg == 5U ? -ins.imm : 0);
            if (step == 0x80) buf_stride = 0x80U;
        }
        if (net_beg >= 0 && buf_stride > 0U) break;
        pos += ins.len;
    }

    if (net_beg < 0) return 0;
    out->addr              = base_addr;
    out->func_len          = len;
    out->vec_begin_off     = (uint32_t)vec_beg;
    out->vec_end_off       = (uint32_t)vec_end;
    out->net_buf_begin_off = (uint32_t)net_beg;
    out->net_buf_end_off   = (uint32_t)net_end;
    out->buf_stride        = buf_stride;
    out->is_v11            = is_v11;
    out->valid             = 1;
    return 1;
}

// ============================================================================
// Startup Symbol Discovery Driver
// ============================================================================

static void fa_factorio_discover(void) {
    memset(&fa_eol, 0, sizeof(fa_eol));
    memset(&fa_cbm, 0, sizeof(fa_cbm));
    memset(&fa_tlm, 0, sizeof(fa_tlm));
    memset(&fa_enm, 0, sizeof(fa_enm));
    memset(&fa_ffm, 0, sizeof(fa_ffm));
    memset(&fa_tick, 0, sizeof(fa_tick));
    memset(&fa_hbm, 0, sizeof(fa_hbm));
    memset(&fa_map_load, 0, sizeof(fa_map_load));

    if (!sym_table || sym_count == 0 || !sym_strtab) return;

    const SymEntry *s_eol = NULL;
    const SymEntry *s_cbm = NULL;
    const SymEntry *s_fin = NULL;
    const SymEntry *s_goocb_cmp = NULL;
    const SymEntry *s_goocb_thn = NULL;
    const SymEntry *s_tlm_2x = NULL;
    const SymEntry *s_tlm_11 = NULL;
    const SymEntry *s_tl_state = NULL;
    const SymEntry *s_tl_upd = NULL;
    const SymEntry *s_enm_2x = NULL;
    const SymEntry *s_enm_11 = NULL;
    const SymEntry *s_en_upd = NULL;
    const SymEntry *s_ffm = NULL;
    const SymEntry *s_tick = NULL;
    const SymEntry *s_hbm_2x = NULL;
    const SymEntry *s_hbm_11 = NULL;
    const SymEntry *s_hbm_grp = NULL;
    const SymEntry *s_chunk_c2 = NULL;
    const SymEntry *s_chunk_c1 = NULL;
    const SymEntry *s_map_load = NULL;
    uint32_t eol_cnt = 0;
    int eol_flag = 0;

    for (uint32_t i = 0; i < sym_count; i++) {
        const char *name = sym_name_at(sym_table[i].name_off);
        if (!name || sym_ends_with(name, ".cold")) continue;

        if (!s_eol && fa_parse_eol_symbol(name, &eol_cnt, &eol_flag)) {
            s_eol = &sym_table[i];
        } else if (!s_cbm && strcmp(name, "_ZN22ControlBehaviorManager6updateEj") == 0) {
            s_cbm = &sym_table[i];
        } else if (!s_fin && strcmp(name, "_ZN20MultithreadingOutput6finishEm") == 0) {
            s_fin = &sym_table[i];
        } else if (!s_goocb_cmp && strcmp(name, "_ZN27GenericOnOffControlBehavior17computeOnOffStateE7MapTick") == 0) {
            s_goocb_cmp = &sym_table[i];
        } else if (!s_goocb_thn && strncmp(name, "_ZThn", 5) == 0 &&
                   strstr(name, "_N23InserterControlBehavior") != NULL &&
                   strstr(name, "MultithreadingOutput") != NULL) {
            s_goocb_thn = &sym_table[i];
        } else if (!s_tlm_2x && strcmp(name, "_ZN20TransportLineManager6updateEj") == 0) {
            s_tlm_2x = &sym_table[i];
        } else if (!s_tlm_11 && strcmp(name, "_ZN20TransportLineManager6updateE11MapTickTypeR10ThreadPool") == 0) {
            s_tlm_11 = &sym_table[i];
        } else if (!s_tl_state && strcmp(name, "_ZN24TransportLineUpdateState6updateEv") == 0) {
            s_tl_state = &sym_table[i];
        } else if (!s_tl_upd && strcmp(name, "_ZN13TransportLine6updateE7MapTickj") == 0) {
            s_tl_upd = &sym_table[i];
        } else if (!s_enm_2x && strcmp(name, "_ZN22ElectricNetworkManager6updateEj") == 0) {
            s_enm_2x = &sym_table[i];
        } else if (!s_enm_11 && strcmp(name, "_ZN22ElectricNetworkManager6updateE11MapTickType") == 0) {
            s_enm_11 = &sym_table[i];
        } else if (!s_en_upd && strncmp(name, "_ZN15ElectricNetwork6updateE", 28) == 0 &&
                   !strstr(name, ".clone") && !strstr(name, ".isra") && !strstr(name, ".part")) {
            s_en_upd = &sym_table[i];
        } else if (!s_ffm && strcmp(name, "_ZN16FluidFlowManager6updateEj") == 0) {
            s_ffm = &sym_table[i];
        } else if (!s_tick && strcmp(name, "_ZN8Scenario10updateStepEv") == 0) {
            s_tick = &sym_table[i];
        } else if (!s_hbm_2x && strcmp(name, "_ZN17HeatBufferManager6updateEj") == 0) {
            s_hbm_2x = &sym_table[i];
        } else if (!s_hbm_11 && strcmp(name, "_ZN17HeatBufferManager6updateE11MapTickType") == 0) {
            s_hbm_11 = &sym_table[i];
        } else if (!s_hbm_grp && strcmp(name, "_ZN17HeatBufferManager19updateGroupInThreadEm") == 0) {
            s_hbm_grp = &sym_table[i];
        } else if (!s_chunk_c2 &&
                   strncmp(name, "_ZN5ChunkC2ER7SurfaceRK13ChunkPosition", 38) == 0 &&
                   !strstr(name, ".clone") && !strstr(name, ".isra") && !strstr(name, ".part")) {
            s_chunk_c2 = &sym_table[i];
        } else if (!s_chunk_c1 &&
                   strncmp(name, "_ZN5ChunkC1ER7SurfaceRK13ChunkPosition", 38) == 0 &&
                   !strstr(name, ".clone") && !strstr(name, ".isra") && !strstr(name, ".part")) {
            s_chunk_c1 = &sym_table[i];
        } else if (!s_map_load &&
                   strncmp(name, "_ZN3Map8loadDataER15MapDeserialiser", 35) == 0 &&
                   !strstr(name, ".clone") && !strstr(name, ".isra") && !strstr(name, ".part")) {
            s_map_load = &sym_table[i];
        }
    }

    if (s_eol) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_eol->start;
        size_t flen = (size_t)(s_eol->end - s_eol->start);
        fa_eol.addr       = addr;
        fa_eol.func_len   = flen;
        fa_eol.list_count = eol_cnt;
        fa_eol.has_flag   = eol_flag;
        (void)fa_decode_eol_code((const uint8_t *)addr, flen, &fa_eol);
    }

    if (s_cbm) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_cbm->start;
        size_t flen = (size_t)(s_cbm->end - s_cbm->start);
        uintptr_t fin_addr = s_fin ? (exe_load_bias + (uintptr_t)s_fin->start) : 0;
        fa_cbm.addr     = addr;
        fa_cbm.func_len = flen;
        if (fa_decode_cbm_code((const uint8_t *)addr, flen, addr, fin_addr, &fa_cbm) &&
            s_goocb_cmp && s_goocb_thn) {
            const char *tname = sym_name_at(s_goocb_thn->name_off);
            const char *p = tname + 5;
            int32_t d = 0;
            while (*p >= '0' && *p <= '9') {
                d = d * 10 + (*p - '0');
                p++;
            }
            if (d > 0 && d <= 4096) {
                uintptr_t gaddr = exe_load_bias + (uintptr_t)s_goocb_cmp->start;
                size_t glen = (size_t)(s_goocb_cmp->end - s_goocb_cmp->start);
                (void)fa_decode_goocb_code((const uint8_t *)gaddr, glen, -d, &fa_cbm);
            }
        }
    }

    if (s_tlm_2x) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_tlm_2x->start;
        size_t flen = (size_t)(s_tlm_2x->end - s_tlm_2x->start);
        uintptr_t tl_upd_addr = s_tl_upd ? (exe_load_bias + (uintptr_t)s_tl_upd->start) : 0;
        uintptr_t fin_addr    = s_fin ? (exe_load_bias + (uintptr_t)s_fin->start) : 0;
        fa_tlm.addr     = addr;
        fa_tlm.func_len = flen;
        (void)fa_decode_tlm_2x_code((const uint8_t *)addr, flen, addr,
                                    tl_upd_addr, fin_addr, &fa_tlm);
    } else if (s_tlm_11 && s_tl_state) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_tlm_11->start;
        size_t flen = (size_t)(s_tlm_11->end - s_tlm_11->start);
        uintptr_t saddr = exe_load_bias + (uintptr_t)s_tl_state->start;
        size_t sflen = (size_t)(s_tl_state->end - s_tl_state->start);
        fa_tlm.addr     = addr;
        fa_tlm.func_len = flen;
        (void)fa_decode_tlm_11_code((const uint8_t *)addr, flen,
                                    (const uint8_t *)saddr, sflen, &fa_tlm);
    }

    if (s_enm_2x) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_enm_2x->start;
        size_t flen = (size_t)(s_enm_2x->end - s_enm_2x->start);
        fa_enm.addr     = addr;
        fa_enm.func_len = flen;
        (void)fa_decode_enm_code((const uint8_t *)addr, flen, 0, &fa_enm);
    } else if (s_enm_11) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_enm_11->start;
        size_t flen = (size_t)(s_enm_11->end - s_enm_11->start);
        fa_enm.addr     = addr;
        fa_enm.func_len = flen;
        (void)fa_decode_enm_code((const uint8_t *)addr, flen, 1, &fa_enm);
    }

    if (fa_enm.valid && fa_enm.mode == 2 && s_en_upd) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_en_upd->start;
        size_t flen = (size_t)(s_en_upd->end - s_en_upd->start);
        (void)fa_decode_en_cat_code((const uint8_t *)addr, flen, &fa_enm);
    }

    if (s_ffm) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_ffm->start;
        size_t flen = (size_t)(s_ffm->end - s_ffm->start);
        (void)fa_decode_ffm_code((const uint8_t *)addr, flen, addr, &fa_ffm);
    }

    if (s_tick) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_tick->start;
        size_t flen = (size_t)(s_tick->end - s_tick->start);
        fa_tick.addr     = addr;
        fa_tick.func_len = flen;
        fa_tick.valid    = (flen >= 14U) ? 1 : 0;
    }

    if (s_hbm_2x || s_hbm_11) {
        const SymEntry *sh = s_hbm_2x ? s_hbm_2x : s_hbm_11;
        uintptr_t addr = exe_load_bias + (uintptr_t)sh->start;
        size_t flen = (size_t)(sh->end - sh->start);
        const uint8_t *gaddr = s_hbm_grp ? (const uint8_t *)(exe_load_bias + (uintptr_t)s_hbm_grp->start) : NULL;
        size_t glen = s_hbm_grp ? (size_t)(s_hbm_grp->end - s_hbm_grp->start) : 0U;
        (void)fa_decode_hbm_code((const uint8_t *)addr, flen, addr,
                                 s_hbm_2x ? 0 : 1, gaddr, glen, &fa_hbm);
    }

    const SymEntry *s_chunk = s_chunk_c2 ? s_chunk_c2 : s_chunk_c1;
    if (s_chunk) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_chunk->start;
        size_t flen = (size_t)(s_chunk->end - s_chunk->start);
        if (flen >= 32U && fa_decode_prologue_len((const uint8_t *)addr, flen) >= 14U) {
            fa_chunk.addr     = addr;
            fa_chunk.func_len = flen;
            fa_chunk.valid    = 1;
        }
    }

    if (s_map_load) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_map_load->start;
        size_t flen = (size_t)(s_map_load->end - s_map_load->start);
        if (flen >= 32U && fa_decode_prologue_len((const uint8_t *)addr, flen) >= 14U) {
            fa_map_load.addr     = addr;
            fa_map_load.func_len = flen;
            fa_map_load.valid    = 1;
        }
    }
}

static void fa_discover_format_stats(char *buf, size_t cap) {
    if (cap == 0) return;
    if (!cfg_target_proc ||
        (!cb_detour_active && !tl_detour_active && !scout_detour_active &&
         !scout_enm_detour_active && !scout_ffm_detour_active &&
         !cfg_pgsp_record && !fa_tick.valid)) {
        buf[0] = '\0';
        return;
    }
    int pos = snprintf(buf, cap, "[FA DISCOVER] ");
    if (pos < 0 || (size_t)pos >= cap) { buf[0] = '\0'; return; }

    if (fa_eol.valid) {
        pos += snprintf(buf + pos, cap - (size_t)pos,
                        "eol:N=%u,stride=0x%x,cnt=0x%x,%darg | ",
                        fa_eol.list_count, fa_eol.entry_stride, fa_eol.count_off,
                        fa_eol.has_flag ? 3 : 2);
    } else {
        pos += snprintf(buf + pos, cap - (size_t)pos, "eol:off | ");
    }
    if ((size_t)pos < cap) {
        if (fa_cbm.valid) {
            pos += snprintf(buf + pos, cap - (size_t)pos,
                            "cbm:beg=0x%x,end=0x%x,tk=0x%x,mt=0x%x/0x%x,atm=0x%x,vt=%u,goocb=%d(0x%x/0x%x) | ",
                            fa_cbm.begin_off, fa_cbm.end_off, fa_cbm.tick_off,
                            fa_cbm.mt_out_off, fa_cbm.mt_stride, fa_cbm.atomic_off,
                            fa_cbm.vt_idx, fa_cbm.goocb_valid ? fa_cbm.goocb_delta : 0,
                            fa_cbm.goocb_red_off, fa_cbm.goocb_grn_off);
        } else {
            pos += snprintf(buf + pos, cap - (size_t)pos, "cbm:off | ");
        }
    }
    if ((size_t)pos < cap) {
        if (fa_tlm.valid) {
            if (fa_tlm.is_v11) {
                pos += snprintf(buf + pos, cap - (size_t)pos,
                                "tlm:v11,st=0x%x,beg=0x%x,end=0x%x,sent=0x%x | ",
                                fa_tlm.state_ptr_off, fa_tlm.groups_begin_off,
                                fa_tlm.groups_end_off, fa_tlm.grp_sent_off);
            } else {
                pos += snprintf(buf + pos, cap - (size_t)pos,
                                "tlm:beg=0x%x,end=0x%x,sent=0x%x(det=%d) | ",
                                fa_tlm.groups_begin_off, fa_tlm.groups_end_off,
                                fa_tlm.grp_sent_off, fa_tlm.detour_valid);
            }
        } else {
            pos += snprintf(buf + pos, cap - (size_t)pos, "tlm:off | ");
        }
    }
    if ((size_t)pos < cap) {
        if (fa_enm.valid) {
            if (fa_enm.mode == 1) {
                if (fa_enm.esg_mem_stride > 0U) {
                    pos += snprintf(buf + pos, cap - (size_t)pos,
                                    "enm:m1,fl=0x%x,nl=0x%x,sl=0x%x,esg=0x%x/0x%x,mem=0x%x/0x%x(s=0x%x) | ",
                                    fa_enm.flag_off, fa_enm.net_list_off, fa_enm.sub_list_off,
                                    fa_enm.esg_begin_off, fa_enm.esg_end_off,
                                    fa_enm.esg_mem_begin_off, fa_enm.esg_mem_end_off,
                                    fa_enm.esg_mem_stride);
                } else {
                    pos += snprintf(buf + pos, cap - (size_t)pos,
                                    "enm:m1,fl=0x%x,nl=0x%x,sl=0x%x,esg=0x%x/0x%x | ",
                                    fa_enm.flag_off, fa_enm.net_list_off, fa_enm.sub_list_off,
                                    fa_enm.esg_begin_off, fa_enm.esg_end_off);
                }
            } else {
                if (fa_enm.has_cat_loop) {
                    pos += snprintf(buf + pos, cap - (size_t)pos,
                                    "enm:m2%s,fl=0x%x,nl=0x%x,sl=0x%x,tr=0x%x/0x%x,v=0x%x/0x%x,cat=0x%x/0x%x(s=0x%x,v=0x%x/0x%x) | ",
                                    fa_enm.is_v11 ? "(v11)" : "",
                                    fa_enm.flag_off, fa_enm.net_list_off, fa_enm.sub_list_off,
                                    fa_enm.tree_hdr_off, fa_enm.tree_left_off,
                                    fa_enm.vec_begin_off, fa_enm.vec_end_off,
                                    fa_enm.cat_begin_off, fa_enm.cat_end_off,
                                    fa_enm.cat_stride, fa_enm.src_begin_off, fa_enm.src_end_off);
                } else {
                    pos += snprintf(buf + pos, cap - (size_t)pos,
                                    "enm:m2%s,fl=0x%x,nl=0x%x,sl=0x%x,tr=0x%x/0x%x,v=0x%x/0x%x | ",
                                    fa_enm.is_v11 ? "(v11)" : "",
                                    fa_enm.flag_off, fa_enm.net_list_off, fa_enm.sub_list_off,
                                    fa_enm.tree_hdr_off, fa_enm.tree_left_off,
                                    fa_enm.vec_begin_off, fa_enm.vec_end_off);
                }
            }
        } else {
            pos += snprintf(buf + pos, cap - (size_t)pos, "enm:off | ");
        }
    }
    if ((size_t)pos < cap) {
        if (fa_ffm.valid) {
            pos += snprintf(buf + pos, cap - (size_t)pos,
                            "ffm:fl=0x%x,b=0x%x/0x%x,seg=0x%x,pre=%d | ",
                            fa_ffm.flag_off, fa_ffm.begin_off, fa_ffm.end_off,
                            fa_ffm.seg_ptr_off, fa_ffm.pre_claimed);
        } else {
            pos += snprintf(buf + pos, cap - (size_t)pos, "ffm:off | ");
        }
    }
    if ((size_t)pos < cap) {
        if (fa_hbm.valid) {
            snprintf(buf + pos, cap - (size_t)pos,
                     "hbm:v=0x%x/0x%x,nb=0x%x/0x%x(s=0x%x) | chunk:%s | mapload:%s%s\n",
                     fa_hbm.vec_begin_off, fa_hbm.vec_end_off,
                     fa_hbm.net_buf_begin_off, fa_hbm.net_buf_end_off,
                     fa_hbm.buf_stride, fa_chunk.valid ? "on" : "off",
                     fa_map_load.valid ? "on" : "off",
                     fa_tick.valid ? " | tick:ok" : "");
        } else {
            snprintf(buf + pos, cap - (size_t)pos,
                     "hbm:off | chunk:%s | mapload:%s%s\n",
                     fa_chunk.valid ? "on" : "off",
                     fa_map_load.valid ? "on" : "off",
                     fa_tick.valid ? " | tick:ok" : "");
        }
    }
}

// ============================================================================
// Shared Struct-Offset-Free Object-Graph Auto-Calibrator
// ============================================================================

static int fa_resolve_live_slot_info(const void *p, uintptr_t pbase, size_t hw_bytes,
                                     uint32_t max_inner_off,
                                     uint16_t *out_aid, uint8_t **out_base,
                                     uint32_t *out_ssz, uint32_t *out_inner) {
    if (!p || (((uintptr_t)p & 7ULL) != 0ULL)) return 0;
    uintptr_t off = (uintptr_t)p - pbase;
    if (off >= hw_bytes) return 0;
    uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
    if (pidx >= pool_total_pages) return 0;
    uint8_t pkind = __atomic_load_n(&page_metas[pidx].kind, __ATOMIC_ACQUIRE);
    if (pkind != KIND_SLAB_HEAD && pkind != KIND_SLAB_TAIL) return 0;
    uint32_t head = __atomic_load_n(&page_metas[pidx].head_page, __ATOMIC_ACQUIRE);
    if (head >= pool_total_pages) return 0;
    PageMeta *pm = &page_metas[head];
    if (__atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD) return 0;
    uint8_t spages = __atomic_load_n(&pm->slab_pages, __ATOMIC_ACQUIRE);
    if (spages == 0U || head + (uint32_t)spages > pool_total_pages) return 0;
    uint16_t aid = __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE);
    uint16_t bias = __atomic_load_n(&pm->base_bias, __ATOMIC_ACQUIRE);
    uint32_t nslots = __atomic_load_n(&pm->num_slots, __ATOMIC_ACQUIRE);
    if (aid >= MAX_ARENAS || nslots == 0U) return 0;
    uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + bias;
    if (off < slab_data_off) return 0;
    uintptr_t coff = off - slab_data_off;
    if (coff >= ((uintptr_t)spages << PAGE_SHIFT)) return 0;
    uint32_t ssz = arenas[aid].slot_size;
    if (ssz == 0U) return 0;
    uint32_t slot = (uint32_t)(((uint64_t)coff * arenas[aid].magic_mul) >> 40);
    while (slot > 0 && (size_t)slot * ssz > coff) slot--;
    if (slot >= nslots) return 0;
    uintptr_t inner_off = coff - (size_t)slot * ssz;
    if (inner_off > (uintptr_t)max_inner_off) return 0;
    uint64_t *bm = __atomic_load_n(&pm->bm, __ATOMIC_ACQUIRE);
    if (!bm || (slot >> 6) >= bm[-1]) return 0;
    // Free bitmap convention: bit 1 = free, bit 0 = live
    if ((__atomic_load_n(&bm[slot >> 6], __ATOMIC_ACQUIRE) & (1ULL << (slot & 63U))) != 0ULL) {
        return 0;
    }
    if (__atomic_load_n(&pm->kind, __ATOMIC_ACQUIRE) != KIND_SLAB_HEAD ||
        __atomic_load_n(&pm->arena_id, __ATOMIC_ACQUIRE) != aid ||
        __atomic_load_n(&pm->base_bias, __ATOMIC_ACQUIRE) != bias) {
        return 0;
    }
    if (out_aid)   *out_aid   = aid;
    if (out_base)  *out_base  = (uint8_t *)(pbase + slab_data_off + (size_t)slot * ssz);
    if (out_ssz)   *out_ssz   = ssz;
    if (out_inner) *out_inner = (uint32_t)inner_off;
    return 1;
}

typedef struct {
    uint16_t off;
    uint32_t score;
    uint32_t avg_ssz;
    uint8_t  n_ch;
    uint8_t  ch_base_idx;
} FaCalCand;

__attribute__((unused))
static const void *fa_rb_tree_next(const void *node, const void *hdr,
                                   uintptr_t pbase, size_t hw_bytes, int max_steps) {
    if (!node || node == hdr) return hdr;
    const uint8_t *cur = (const uint8_t *)node;
    if (!fa_safe_mem(cur, 0x20, pbase, hw_bytes)) return hdr;

    const uint8_t *right = *(const uint8_t *const *)(cur + 0x18);
    if (right) {
        cur = right;
        for (int s = 0; s < max_steps; s++) {
            if (!fa_safe_mem(cur, 0x20, pbase, hw_bytes)) return hdr;
            const uint8_t *left = *(const uint8_t *const *)(cur + 0x10);
            if (!left) return cur;
            cur = left;
        }
        return hdr;
    }

    const uint8_t *parent = *(const uint8_t *const *)(cur + 0x08);
    for (int s = 0; s < max_steps; s++) {
        if (!parent || parent == (const uint8_t *)hdr) return hdr;
        if (!fa_safe_mem(parent, 0x20, pbase, hw_bytes)) return hdr;
        const uint8_t *pright = *(const uint8_t *const *)(parent + 0x18);
        if (cur != pright) return parent;
        cur = parent;
        parent = *(const uint8_t *const *)(parent + 0x08);
    }
    return hdr;
}

static int fa_calibrate_samples(uint8_t *const *objs, const uint16_t *aids,
                                const uint32_t *sszs, const uint32_t *inners,
                                int n, int allow_same_arena_zero_off, int is_list,
                                uintptr_t pbase, size_t hw_bytes, FaListPlan *plan,
                                void (*on_hub)(uintptr_t), int ranked_offsets_only) {
    if (n < 8 || n > 128) return 0;

    // Find mode (node_off, slot_size) so multi-constructor types (e.g. TransportLine)
    // calibrate uniformly even when split across multiple arenas of the same slot size.
    uint32_t mode_inner = inners[0];
    uint32_t mode_ssz = sszs[0];
    int best_cnt = 0;
    for (int i = 0; i < n; i++) {
        int c = 0;
        for (int j = 0; j < n; j++) {
            if (inners[j] == inners[i] && sszs[j] == sszs[i]) c++;
        }
        if (c > best_cnt) {
            best_cnt = c;
            mode_inner = inners[i];
            mode_ssz = sszs[i];
        }
    }

    uint16_t mode_aid = aids[0];
    int best_aid_cnt = 0;
    for (int i = 0; i < n; i++) {
        if (inners[i] != mode_inner || sszs[i] != mode_ssz) continue;
        int c = 0;
        for (int j = 0; j < n; j++) {
            if (inners[j] == mode_inner && sszs[j] == mode_ssz && aids[j] == aids[i]) c++;
        }
        if (c > best_aid_cnt) {
            best_aid_cnt = c;
            mode_aid = aids[i];
        }
    }
    uint32_t min_ssz = mode_ssz;

    plan->node_off    = (uint16_t)mode_inner;
    plan->primary_aid = mode_aid;
    if (best_cnt * 10 < n * 9 || min_ssz < 64U) {
        plan->body_bytes = (uint16_t)((min_ssz > 1024U) ? 1024U : min_ssz);
        plan->uniform = 0;
        plan->state = 1;
        return 1;
    }

    plan->uniform    = 1;
    plan->body_bytes = (uint16_t)((min_ssz > 896U) ? 896U : min_ssz);
    uint32_t scan_lim = plan->body_bytes & ~7U;

    // Save prev-offset candidate info for std::vector (begin, end, cap) detection
    uintptr_t prev_cand[128];
    uint32_t  prev_tssz[128];
    memset(prev_cand, 0, sizeof(prev_cand));
    memset(prev_tssz, 0, sizeof(prev_tssz));

    FaCalCand cands[16];
    int n_cands = 0;

    // Keep compact sample of child pointers per accepted candidate for 2-hop probing
    uint8_t *cand_ptrs[16][32];
    uint16_t cand_aids[16][32];
    uint32_t cand_sszs[16][32];

    for (uint32_t off = 8U; off + 8U <= scan_lim; off += 8U) {
        if (is_list && (off == mode_inner || off == mode_inner + 8U)) {
            memset(prev_cand, 0, sizeof(prev_cand));
            memset(prev_tssz, 0, sizeof(prev_tssz));
            continue;
        }
        int valid_cnt = 0, vec_tail_cnt = 0, distinct_cnt = 0, invalid_nonzero_cnt = 0;
        uint64_t sum_tssz = 0;
        uintptr_t seen[128];
        uint8_t refs[128];
        uint8_t  *tmp_ptrs[32];
        uint16_t  tmp_aids[32];
        uint32_t  tmp_sszs[32];
        int tmp_n = 0;

        for (int i = 0; i < n; i++) {
            if (inners[i] != mode_inner || sszs[i] != mode_ssz) continue;
            if (!fa_safe_mem(objs[i] + off, 8, pbase, hw_bytes)) {
                prev_cand[i] = 0;
                prev_tssz[i] = 0;
                continue;
            }
            uintptr_t raw = *(const uintptr_t *)(objs[i] + off);
            if (raw == 0ULL) {
                prev_cand[i] = 0;
                prev_tssz[i] = 0;
                continue;
            }
            if ((raw & 7ULL) != 0ULL || (raw - pbase) >= hw_bytes) {
                invalid_nonzero_cnt++;
                prev_cand[i] = 0;
                prev_tssz[i] = 0;
                continue;
            }
            if (prev_cand[i] != 0 && raw >= prev_cand[i] &&
                ((raw - prev_cand[i]) < (uintptr_t)prev_tssz[i] ||
                 ((raw - prev_cand[i]) == (uintptr_t)prev_tssz[i] &&
                  off + 16U <= scan_lim &&
                  fa_safe_mem(objs[i] + off + 8U, 8, pbase, hw_bytes) &&
                  *(const uintptr_t *)(objs[i] + off + 8U) == raw))) {
                vec_tail_cnt++;
                prev_cand[i] = raw;
                continue;
            }
            uint16_t taid = 0;
            uint8_t *tbase = NULL;
            uint32_t tssz = 0, tinner = 0;
            if (!fa_resolve_live_slot_info((const void *)raw, pbase, hw_bytes, 64U,
                                           &taid, &tbase, &tssz, &tinner)) {
                invalid_nonzero_cnt++;
                prev_cand[i] = 0;
                prev_tssz[i] = 0;
                continue;
            }
            if (tssz >= 4096U) {
                prev_cand[i] = 0;
                prev_tssz[i] = 0;
                continue;
            }
            if (tbase == objs[i] ||
                (taid == aids[i] && (tinner > 0U || !allow_same_arena_zero_off))) {
                prev_cand[i] = 0;
                prev_tssz[i] = 0;
                continue;
            }
            prev_cand[i] = raw;
            prev_tssz[i] = tssz;

            // Count shared headers separately from the high-cardinality
            // children below. Only Scout EOL calibration supplies a callback.
            int d = 0;
            while (d < distinct_cnt && seen[d] != (uintptr_t)tbase) d++;
            if (d == distinct_cnt) {
                seen[distinct_cnt++] = (uintptr_t)tbase;
                refs[d] = 1;
            } else if (on_hub && ++refs[d] == 8) {
                on_hub(seen[d]);
            }

            sum_tssz += tssz;
            valid_cnt++;
            if (tmp_n < 32 && tinner == 0U && tssz <= 512U) {
                tmp_ptrs[tmp_n] = tbase;
                tmp_aids[tmp_n] = taid;
                tmp_sszs[tmp_n] = tssz;
                tmp_n++;
            }
        }

        if (valid_cnt >= 4 &&
            vec_tail_cnt * 2 < valid_cnt &&
            distinct_cnt * 4 >= valid_cnt &&
            (valid_cnt * 4 >= best_cnt || invalid_nonzero_cnt == 0)) {
            uint32_t avg_tssz = (uint32_t)(sum_tssz / (uint64_t)valid_cnt);
            uint32_t score = (uint32_t)(valid_cnt * 2 + distinct_cnt + ((avg_tssz >= 64U) ? 8 : 0));

            int slot = -1;
            if (n_cands < 16) {
                slot = n_cands++;
            } else {
                int worst = 0;
                for (int k = 1; k < 16; k++) {
                    if (cands[k].score < cands[worst].score) worst = k;
                }
                if (score > cands[worst].score) slot = worst;
            }
            if (slot >= 0) {
                cands[slot].off         = (uint16_t)off;
                cands[slot].score       = score;
                cands[slot].avg_ssz     = avg_tssz;
                cands[slot].n_ch        = (uint8_t)tmp_n;
                cands[slot].ch_base_idx = (uint8_t)slot;
                if (tmp_n > 0) {
                    memcpy(cand_ptrs[slot], tmp_ptrs, (size_t)tmp_n * sizeof(uint8_t *));
                    memcpy(cand_aids[slot], tmp_aids, (size_t)tmp_n * sizeof(uint16_t));
                    memcpy(cand_sszs[slot], tmp_sszs, (size_t)tmp_n * sizeof(uint32_t));
                }
            }
        }
    }

    // Select top FA_MAX_CHILDREN by score
    int pick_idx[FA_MAX_CHILDREN];
    int n_pick = 0;
    uint8_t used[16];
    memset(used, 0, sizeof(used));
    while (n_pick < FA_MAX_CHILDREN && n_pick < n_cands) {
        int best = -1;
        for (int k = 0; k < n_cands; k++) {
            if (used[k]) continue;
            if (best < 0 || cands[k].score > cands[best].score) best = k;
        }
        if (best < 0) break;
        used[best] = 1;
        pick_idx[n_pick++] = best;
    }

    // TL only consumes first-hop offsets in descending score order.
    // Leave the offset sort and deeper probes to the other consumers.
    if (ranked_offsets_only) {
        plan->n_children = (uint8_t)n_pick;
        for (int i = 0; i < n_pick; ++i) plan->ch[i].off = cands[pick_idx[i]].off;
        plan->state = 1;
        return 1;
    }

    // Sort selected children by offset ascending
    for (int i = 1; i < n_pick; i++) {
        int tmp = pick_idx[i];
        int j = i - 1;
        while (j >= 0 && cands[pick_idx[j]].off > cands[tmp].off) {
            pick_idx[j + 1] = pick_idx[j];
            j--;
        }
        pick_idx[j + 1] = tmp;
    }

    plan->n_children = (uint8_t)n_pick;
    for (int i = 0; i < n_pick; i++) {
        const FaCalCand *cc = &cands[pick_idx[i]];
        FaChildSpec *cs = &plan->ch[i];
        cs->off = cc->off;
        if (cc->avg_ssz <= 64U) cs->lines = 1U;
        else if (cc->avg_ssz <= 192U) cs->lines = 2U;
        else if (cc->avg_ssz <= 384U) cs->lines = 3U;
        else cs->lines = 2U;

        cs->tail_line = (cc->avg_ssz >= 512U && cc->avg_ssz <= 768U)
                            ? (uint8_t)((cc->avg_ssz - 128U) >> 6)
                            : 0U;

        // 2-hop probe on sampled child targets
        int nc = cc->n_ch;
        if (nc >= 4 && cc->avg_ssz <= 512U) {
            int cbi = cc->ch_base_idx;
            uint32_t slim2 = (cc->avg_ssz > 128U) ? 128U : (cc->avg_ssz & ~7U);
            uint32_t best_sc2 = 0, best_off2 = 0, best_ssz2 = 0;
            for (uint32_t off2 = 0U; off2 + 8U <= slim2; off2 += 8U) {
                int v2 = 0, d2 = 0;
                uint64_t sum2 = 0;
                uintptr_t seen2[32];
                for (int t = 0; t < nc; t++) {
                    if (off2 + 8U > cand_sszs[cbi][t]) continue;
                    if (!fa_safe_mem(cand_ptrs[cbi][t] + off2, 8, pbase, hw_bytes)) continue;
                    uintptr_t r2 = *(const uintptr_t *)(cand_ptrs[cbi][t] + off2);
                    if ((r2 & 7ULL) != 0ULL || (r2 - pbase) >= hw_bytes) continue;
                    uint16_t a2 = 0;
                    uint8_t *b2 = NULL;
                    uint32_t s2 = 0, in2 = 0;
                    if (!fa_resolve_live_slot_info((const void *)r2, pbase, hw_bytes, 0U,
                                                   &a2, &b2, &s2, &in2)) continue;
                    if (s2 >= 4096U || a2 == mode_aid || a2 == cand_aids[cbi][t]) continue;
                    int dup2 = 0;
                    for (int dd = 0; dd < d2; dd++) {
                        if (seen2[dd] == (uintptr_t)b2) { dup2 = 1; break; }
                    }
                    if (!dup2 && d2 < 32) seen2[d2++] = (uintptr_t)b2;
                    sum2 += s2;
                    v2++;
                }
                if (v2 >= 4 && v2 * 4 >= nc && d2 * 4 >= v2) {
                    uint32_t sc2 = (uint32_t)(v2 * 2 + d2);
                    if (sc2 > best_sc2) {
                        best_sc2  = sc2;
                        best_off2 = off2;
                        best_ssz2 = (uint32_t)(sum2 / (uint64_t)v2);
                    }
                }
            }
            if (best_sc2 > 0) {
                cs->has_sub   = 1U;
                cs->sub_off   = (uint16_t)best_off2;
                cs->sub_lines = (best_ssz2 <= 64U) ? 1U : 2U;

                // 3-hop probe on sampled 2-hop targets
                uint8_t  *sub2_ptrs[16];
                uint16_t  sub2_aids[16];
                uint32_t  sub2_sszs[16];
                int ns2 = 0;
                for (int t = 0; t < nc && ns2 < 16; t++) {
                    if (best_off2 + 8U > cand_sszs[cbi][t]) continue;
                    uintptr_t r2 = *(const uintptr_t *)(cand_ptrs[cbi][t] + best_off2);
                    if ((r2 & 7ULL) != 0ULL || (r2 - pbase) >= hw_bytes) continue;
                    uint16_t a2 = 0;
                    uint8_t *b2 = NULL;
                    uint32_t s2 = 0, in2 = 0;
                    if (!fa_resolve_live_slot_info((const void *)r2, pbase, hw_bytes, 0U,
                                                   &a2, &b2, &s2, &in2)) continue;
                    if (s2 >= 4096U || s2 < 16U || a2 == mode_aid || a2 == cand_aids[cbi][t]) continue;
                    sub2_ptrs[ns2] = b2;
                    sub2_aids[ns2] = a2;
                    sub2_sszs[ns2] = s2;
                    ns2++;
                }
                if (ns2 >= 4) {
                    uint32_t slim3 = (best_ssz2 > 128U) ? 128U : (best_ssz2 & ~7U);
                    uint32_t best_sc3 = 0, best_off3 = 0, best_ssz3 = 0;
                    for (uint32_t off3 = 0U; off3 + 8U <= slim3; off3 += 8U) {
                        int v3 = 0, d3 = 0;
                        uint64_t sum3 = 0;
                        uintptr_t seen3[16];
                        for (int t = 0; t < ns2; t++) {
                            if (off3 + 8U > sub2_sszs[t]) continue;
                            uintptr_t r3 = *(const uintptr_t *)(sub2_ptrs[t] + off3);
                            if ((r3 & 7ULL) != 0ULL || (r3 - pbase) >= hw_bytes) continue;
                            uint16_t a3 = 0;
                            uint8_t *b3 = NULL;
                            uint32_t s3 = 0, in3 = 0;
                            if (!fa_resolve_live_slot_info((const void *)r3, pbase, hw_bytes, 0U,
                                                           &a3, &b3, &s3, &in3)) continue;
                            if (s3 >= 4096U || a3 == mode_aid || a3 == sub2_aids[t]) continue;
                            int dup3 = 0;
                            for (int dd = 0; dd < d3; dd++) {
                                if (seen3[dd] == (uintptr_t)b3) { dup3 = 1; break; }
                            }
                            if (!dup3 && d3 < 16) seen3[d3++] = (uintptr_t)b3;
                            sum3 += s3;
                            v3++;
                        }
                        if (v3 >= 4 && v3 * 4 >= ns2 && d3 * 4 >= v3) {
                            uint32_t sc3 = (uint32_t)(v3 * 2 + d3);
                            if (sc3 > best_sc3) {
                                best_sc3  = sc3;
                                best_off3 = off3;
                                best_ssz3 = (uint32_t)(sum3 / (uint64_t)v3);
                            }
                        }
                    }
                    if (best_sc3 > 0) {
                        cs->has_sub2   = 1U;
                        cs->sub2_off   = (uint16_t)best_off3;
                        cs->sub2_lines = (best_ssz3 <= 64U) ? 1U : 2U;
                    }
                }
            }
        }
    }

    plan->state = 1;
    return 1;
}

static int fa_calibrate_list_with_hubs(const void *head, const void *sent,
                                       int allow_same_arena_zero_off,
                                       uintptr_t pbase, size_t hw_bytes,
                                       FaListPlan *plan, void (*on_hub)(uintptr_t), int ranked_offsets_only) {
    memset(plan, 0, sizeof(*plan));
    if (!head || head == sent) return 0;

    uint8_t  *objs[128];
    uint16_t  aids[128];
    uint32_t  sszs[128];
    uint32_t  inners[128];
    int n = 0;

    const void *cur = head;
    size_t walked = 0;
    while (cur && cur != sent && n < 128 && walked < 1024ULL) {
        if (walked < 32ULL || ((walked & 3ULL) == 0ULL)) {
            uint16_t aid = 0;
            uint8_t *base = NULL;
            uint32_t ssz = 0, inner = 0;
            if (!fa_resolve_live_slot_info(cur, pbase, hw_bytes, 1024U, &aid, &base, &ssz, &inner)) {
                break;
            }
            objs[n]   = base;
            aids[n]   = aid;
            sszs[n]   = ssz;
            inners[n] = inner;
            n++;
        }
        cur = *(const void *const *)cur;
        walked++;
    }

    return fa_calibrate_samples(objs, aids, sszs, inners, n,
                                allow_same_arena_zero_off, 1, pbase, hw_bytes, plan, on_hub, ranked_offsets_only);
}

static int fa_calibrate_list_plan(const void *head, const void *sent,
                                  int allow_same_arena_zero_off,
                                  uintptr_t pbase, size_t hw_bytes,
                                  FaListPlan *plan) {
    return fa_calibrate_list_with_hubs(head, sent, allow_same_arena_zero_off,
                                       pbase, hw_bytes, plan, NULL, 0);
}

__attribute__((unused))
static int fa_calibrate_ptr_array_plan(void *const *ptrs, size_t count,
                                       int allow_same_arena_zero_off,
                                       uintptr_t pbase, size_t hw_bytes,
                                       FaListPlan *plan) {
    memset(plan, 0, sizeof(*plan));
    if (!ptrs || count < 8U) return 0;

    uint8_t  *objs[128];
    uint16_t  aids[128];
    uint32_t  sszs[128];
    uint32_t  inners[128];
    int n = 0;

    size_t step = (count > 128U) ? (count / 128U) : 1U;
    for (size_t i = 0; i < count && n < 128; i += step) {
        if (!fa_safe_mem(&ptrs[i], 8, pbase, hw_bytes)) continue;
        uint16_t aid = 0;
        uint8_t *base = NULL;
        uint32_t ssz = 0, inner = 0;
        if (!fa_resolve_live_slot_info(ptrs[i], pbase, hw_bytes, 0U, &aid, &base, &ssz, &inner)) {
            continue;
        }
        objs[n]   = base;
        aids[n]   = aid;
        sszs[n]   = ssz;
        inners[n] = inner;
        n++;
    }

    return fa_calibrate_samples(objs, aids, sszs, inners, n,
                                allow_same_arena_zero_off, 0, pbase, hw_bytes, plan, NULL, 0);
}
