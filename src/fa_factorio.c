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
        out->goocb_valid   = 1;
        return 1;
    }
    return 0;
}

// ============================================================================
// TransportLineManager::update Decoder (2.0/2.1+ and 1.1)
// ============================================================================

static int fa_decode_tlm_2x_code(const uint8_t *code, size_t len, FaTlmInfo *out) {
    if (!code || len < 64U || !out) return 0;
    size_t scan = (len < 512U) ? len : 512U;

    int saw_xadd = 0;
    int32_t reg_off[16];
    for (int i = 0; i < 16; i++) reg_off[i] = -1;
    int beg_reg = -1, grp_reg = -1;
    int got_groups = 0, got_sent = 0;

    size_t pos = 0;
    while (pos < scan) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, scan - pos, &ins)) {
            pos++;
            continue;
        }
        if (ins.has_lock && ins.op_class == 2 && ins.op == 0xc1 && ins.mem_base == 7) {
            saw_xadd = 1;
            for (int i = 0; i < 16; i++) reg_off[i] = -1;
            pos += ins.len;
            continue;
        }
        if (saw_xadd) {
            // mov disp(%rdi), %rX
            if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
                ins.mem_base == 7 && ins.has_disp && ins.disp >= 0 && ins.disp < 512) {
                reg_off[ins.reg] = ins.disp;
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
            if (got_groups && grp_reg < 0 && ins.op_class == 1 && ins.op == 0x8b &&
                ins.mod == 0 && (ins.rex & 8U) && ins.has_sib && ins.sib_scale == 8U &&
                ins.sib_base == (uint8_t)beg_reg) {
                grp_reg = ins.reg;
            }
            // lea disp(%rGrp), %rSent
            if (grp_reg >= 0 && !got_sent && ins.op_class == 1 && ins.op == 0x8d &&
                ins.mod != 3 && (ins.rex & 8U) && ins.mem_base == grp_reg &&
                ins.has_disp && ins.disp >= 0x10 && ins.disp <= 0x100) {
                out->grp_sent_off = (uint32_t)ins.disp;
                got_sent = 1;
                break;
            }
        }
        pos += ins.len;
    }

    if (got_groups && got_sent) {
        out->state_ptr_off = 0;
        out->is_v11 = 0;
        out->valid  = 1;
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
        if (ins.op_class == 1 && ins.op == 0x89 && ins.mod == 3 && (ins.rex & 8U) &&
            ins.reg == 7 && ins.rm < 16U) {
            state_reg_mask |= (1 << ins.rm);
        }
        // Track mov (%rState), %rPtr (e.g. mov (%r14), %rax)
        if (ins.op_class == 1 && ins.op == 0x8b && ins.mod == 0 && (ins.rex & 8U) &&
            ins.mem_base >= 0 && ((state_reg_mask >> ins.mem_base) & 1) && !ins.has_sib) {
            state_reg_mask |= (1 << ins.reg);
            pos += ins.len;
            continue;
        }
        if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
            ins.mem_base >= 0 && ((state_reg_mask >> ins.mem_base) & 1) &&
            ins.has_disp && ins.disp >= 0 && ins.disp < 256) {
            reg_off[ins.reg] = ins.disp;
        }
        // mov (%rBeg, %rIdx, 8), %rGrp
        if (ins.op_class == 1 && ins.op == 0x8b && ins.mod == 0 && (ins.rex & 8U) &&
            ins.has_sib && ins.sib_scale == 8U && reg_off[ins.sib_base] >= 0) {
            beg_reg = ins.sib_base;
            grp_reg = ins.reg;
            out->groups_begin_off = (uint32_t)reg_off[beg_reg];
            out->groups_end_off   = (uint32_t)reg_off[beg_reg] + 8U;
            got_groups = 1;
        }
        if (grp_reg >= 0 && !got_sent && ins.op_class == 1 && ins.op == 0x8d &&
            ins.mod != 3 && (ins.rex & 8U) && ins.mem_base == grp_reg &&
            ins.has_disp && ins.disp >= 0x10 && ins.disp <= 0x100) {
            out->grp_sent_off = (uint32_t)ins.disp;
            got_sent = 1;
            break;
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
        if (pos < 32U && ins.op_class == 1 && ins.op == 0x89 && ins.mod == 3 && (ins.rex & 8U) &&
            ins.reg == 7 && ins.rm < 16U) {
            tlm_mask |= (1U << ins.rm);
        }
        if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
            ins.mem_base >= 0 && ((tlm_mask >> ins.mem_base) & 1U) &&
            ins.has_disp && ins.disp >= 0x10 && ins.disp < 256) {
            tlm_off[ins.reg] = ins.disp;
        }
        // mov end_off(%rState), %rY followed by sub beg_off(%rState), %rY
        if (ins.op_class == 1 && ins.op == 0x8b && ins.mod != 3 && (ins.rex & 8U) &&
            ins.mem_base >= 0 && tlm_off[ins.mem_base] >= 0 &&
            ins.has_disp && (uint32_t)ins.disp == out->groups_end_off) {
            int rState = ins.mem_base;
            int rY = ins.reg;
            X86Insn nxt;
            if (x86_decode_insn(tlm_code + pos + ins.len, scan_tlm - (pos + ins.len), &nxt) &&
                nxt.op_class == 1 && nxt.op == 0x2b && nxt.mod != 3 && (nxt.rex & 8U) &&
                nxt.reg == rY && nxt.mem_base == rState && nxt.has_disp &&
                (uint32_t)nxt.disp == out->groups_begin_off) {
                out->state_ptr_off = (uint32_t)tlm_off[rState];
                got_state_ptr = 1;
                break;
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
// Startup Symbol Discovery Driver
// ============================================================================

static void fa_factorio_discover(void) {
    memset(&fa_eol, 0, sizeof(fa_eol));
    memset(&fa_cbm, 0, sizeof(fa_cbm));
    memset(&fa_tlm, 0, sizeof(fa_tlm));

    if (!sym_table || sym_count == 0 || !sym_strtab) return;

    const SymEntry *s_eol = NULL;
    const SymEntry *s_cbm = NULL;
    const SymEntry *s_fin = NULL;
    const SymEntry *s_goocb_cmp = NULL;
    const SymEntry *s_goocb_thn = NULL;
    const SymEntry *s_tlm_2x = NULL;
    const SymEntry *s_tlm_11 = NULL;
    const SymEntry *s_tl_state = NULL;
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
        fa_tlm.addr     = addr;
        fa_tlm.func_len = flen;
        (void)fa_decode_tlm_2x_code((const uint8_t *)addr, flen, &fa_tlm);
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
}

static void fa_discover_format_stats(char *buf, size_t cap) {
    if (cap == 0) return;
    if (!cfg_target_proc || (!cb_detour_active && !pgsp_rec_active)) {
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
                                "tlm:v11,st=0x%x,beg=0x%x,end=0x%x,sent=0x%x\n",
                                fa_tlm.state_ptr_off, fa_tlm.groups_begin_off,
                                fa_tlm.groups_end_off, fa_tlm.grp_sent_off);
            } else {
                pos += snprintf(buf + pos, cap - (size_t)pos,
                                "tlm:beg=0x%x,end=0x%x,sent=0x%x\n",
                                fa_tlm.groups_begin_off, fa_tlm.groups_end_off,
                                fa_tlm.grp_sent_off);
            }
        } else {
            pos += snprintf(buf + pos, cap - (size_t)pos, "tlm:off\n");
        }
    }
}

