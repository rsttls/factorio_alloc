// ============================================================================
// Universal Factorio Binary Discovery, x86-64 Instruction Decoder,
// ControlBehaviorManager Layout Discovery and Replacement Patching
// ============================================================================

typedef struct {
    uint8_t  len;
    uint8_t  rex;
    uint8_t  has_lock;
    uint8_t  pfx66;
    uint8_t  pfx_rep;   // 0, 0xf2, or 0xf3
    uint8_t  pfx_other; // segment or address size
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
        else if (b == 0x67) { pfx67 = 1; out->pfx_other = 1; pos++; }
        else if (b == 0x26 || b == 0x2e || b == 0x36 || b == 0x3e || b == 0x64 || b == 0x65) { out->pfx_other = 1; pos++; }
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
            if (out->pfx66) return 0; // rel16 on AMD, rel32 on Intel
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
        // Reject privileged opcodes without ModRM, 3DNow, and SSE4a with two immediates
        if (op2 == 0x06 || op2 == 0x07 || op2 == 0x0e || op2 == 0x0f || op2 == 0x30 || op2 == 0x32 ||
            op2 == 0x33 || op2 == 0x37 || op2 == 0xaa || (op2 == 0x78 && (out->pfx66 || out->pfx_rep))) {
            return 0;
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
        if (out->pfx66 && !(out->rex & 8U)) return 0;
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
        b == 0xea || b == 0xce || b == 0xcf || (b >= 0xd4 && b <= 0xd6)) {
        return 0;
    }
    // A REX only counts right before the opcode, reject one before another prefix
    if ((b & 0xf0) == 0x40 || (b & 0xe7) == 0x26 || (b >= 0x64 && b <= 0x67) || b == 0x62 ||
        b == 0xc4 || b == 0xc5 || b == 0xf0 || b == 0xf2 || b == 0xf3) {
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
    if (out->op_class == 1 && b == 0x8f && reg_raw != 0U) return 0; // XOP prefix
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
// ControlBehaviorManager::update & GenericOnOffControlBehavior Decoder
// ============================================================================

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R11 = 11 };

// Before the original is replaced it runs in this interpreter with made up lists. It has
// to make the same calls as the replacement and do nothing else, otherwise a game update
// could change its work without a notice. The top byte of a made up address is its kind.
enum { CBM_MANAGER = 1, CBM_LIST, CBM_BEHAVIOR, CBM_VTABLE, CBM_METHOD, CBM_OUTPUT, CBM_STACK };
#define CBM_PTR(kind) (((uint64_t)(kind) << 56) + 0x5a5a5000U)
#define CBM_APART     4096U // distance of two behaviors
#define CBM_SLOTS     64U
#define CBM_TOP       (CBM_PTR(CBM_STACK) + CBM_SLOTS * 8U) // first %rsp

enum { CBM_REFUSE, CBM_NEXT, CBM_RETURN };
enum { CBM_REACHED = 1, CBM_TAKEN = 2, CBM_PASSED = 4 };
enum { CBM_ADD = 0, CBM_SUB = 5, CBM_CMP = 7, CBM_TEST }; // x86 numbers, except for test

typedef struct {
    uint64_t v;
    int      known; // 0 for what the caller or a call left behind
} CbmValue;

typedef struct {
    const uint8_t   *code;
    size_t           len, pos;
    uintptr_t        addr;
    const FaCbmInfo *cbm;
    uint8_t         *seen;            // what the runs did at each instruction
    CbmValue         reg[16], stack[CBM_SLOTS], mem;
    int              flags, zf, cf;   // flags is 0 for none, 1 for only zf, 2 for both
    uint64_t         tick, output, count, next;
    uint32_t         worker;
    int              claimed_worker;
    uint64_t         others;          // what other workers claim after each batch
    uint64_t         start, cur, end; // the claimed batch
    int              batches, open;   // an open batch waits for finish
    int              looping, stored; // after an update, after a change of the stack
    int              result;          // %rax holds something that nothing used
} CbmRun;

static int x86_is_nop(const X86Insn *ins) {
    if (ins->has_lock) return 0;
    if (ins->op_class == 1) return ins->op == 0x90 && !(ins->rex & 1U) && !ins->pfx_rep;
    const int endbr64 = ins->op == 0x1e && ins->pfx_rep == 0xf3 && ins->mod == 3 && ins->reg == 7 && ins->rm == 2;
    return ins->op_class == 2 && (ins->op == 0x1f || endbr64);
}

// Number of the condition of a jump or cmov, -1 for anything else
static int x86_condition(const X86Insn *ins) {
    const uint32_t row = ins->op & 0xf0U;
    if (ins->op_class == 1 ? row != 0x70U : ins->op_class != 2 || (row != 0x80U && row != 0x40U)) return -1;
    return ins->op & 15;
}

static int cbm_is(const CbmRun *r, int reg, uint64_t v) {
    return r->reg[reg].known && r->reg[reg].v == v;
}

static int cbm_address(const CbmRun *r, const X86Insn *ins, uint64_t *addr) {
    const int base = ins->has_sib ? ins->sib_base : ins->rm;
    if (ins->mod == 0 && (base & 7) == 5) {
        // GCC scales an index with LEA using a SIB without a base.
        if (!r->cbm->gcc_batches || !ins->has_sib || ins->op_class != 1 || ins->op != 0x8d)
            return 0;
        *addr = (uint64_t)(int64_t)ins->disp;
    } else {
        if (!r->reg[base].known) return 0;
        *addr = r->reg[base].v + (uint64_t)(int64_t)ins->disp;
    }
    if (!ins->has_sib || ins->sib_index == RSP) return 1; // no index
    *addr += r->reg[ins->sib_index].v * ins->sib_scale;
    return r->reg[ins->sib_index].known;
}

// Only the stack can be written, NULL for memory that the original should not touch
static CbmValue *cbm_memory(CbmRun *r, uint64_t addr) {
    const FaCbmInfo *c = r->cbm;
    const uint64_t off = addr - CBM_PTR(addr >> 56);
    r->mem = (CbmValue){ 0, 1 };
    switch (addr >> 56) {
    case CBM_STACK:
        return addr >= r->reg[RSP].v && off < CBM_SLOTS * 8U && !(off & 7U) ? &r->stack[off / 8U] : NULL;
    case CBM_MANAGER:
        if (off == c->atomic_off)      break;
        else if (off == c->begin_off)  r->mem.v = CBM_PTR(CBM_LIST);
        else if (off == c->end_off)    r->mem.v = CBM_PTR(CBM_LIST) + r->count * 8U;
        else if (off == c->tick_off)   r->mem.v = r->tick;
        else if (off == c->mt_out_off) r->mem.v = CBM_PTR(CBM_OUTPUT);
        break;
    case CBM_LIST:
        if (off / 8U < r->count && !(off & 7U)) r->mem.v = CBM_PTR(CBM_BEHAVIOR) + off / 8U * CBM_APART;
        break;
    case CBM_BEHAVIOR:
        if (off == r->cur * CBM_APART) r->mem.v = CBM_PTR(CBM_VTABLE);
        break;
    case CBM_VTABLE:
        if (off == c->vt_idx * 8U) r->mem.v = CBM_PTR(CBM_METHOD);
        break;
    }
    return r->mem.v ? &r->mem : NULL;
}

static int cbm_set(CbmRun *r, CbmValue *dst, uint64_t v) {
    if (!dst || dst == &r->mem) return CBM_REFUSE;
    if (dst >= r->stack && dst < r->stack + CBM_SLOTS) r->stored = 1;
    if (dst == &r->reg[RAX]) r->result = 1;
    *dst = (CbmValue){ v, 1 };
    return CBM_NEXT;
}

static int cbm_alu(CbmRun *r, uint32_t op, CbmValue *dst, const CbmValue *src) {
    const uint64_t a = dst->v, b = src->v;
    const uint64_t v = op == CBM_ADD ? a + b : op == CBM_TEST ? a & b : a - b;
    if (!dst->known || !src->known || (op != CBM_ADD && op < CBM_SUB) || op == 6) return CBM_REFUSE;
    r->flags = 2;
    r->zf = v == 0;
    r->cf = op == CBM_ADD ? v < a : op != CBM_TEST && a < b;
    if (op == CBM_ADD || op == CBM_SUB) return cbm_set(r, dst, v);
    if (dst == &r->reg[RAX] || src == &r->reg[RAX]) r->result = 0;
    return CBM_NEXT;
}

static int cbm_end_call(CbmRun *r) {
    for (int i = RAX; i <= R11; i++) {
        if (i != RBX && i != RSP && i != RBP) r->reg[i].known = 0;
    }
    r->flags = r->stored = r->result = 0;
    return CBM_NEXT;
}

static int cbm_visit(CbmRun *r) {
    if (!r->open || r->cur >= r->end || !cbm_is(r, RDI, CBM_PTR(CBM_BEHAVIOR) + r->cur * CBM_APART) ||
        !cbm_is(r, RSI, r->tick) || !cbm_is(r, RDX, r->output)) return CBM_REFUSE;
    // Between two updates only one more argument sets these
    if (r->looping && (r->stored || r->reg[RCX].known || r->reg[R8].known || r->reg[R9].known)) return CBM_REFUSE;
    r->cur++;
    r->looping = 1;
    return cbm_end_call(r);
}

static int cbm_finish(CbmRun *r) {
    if (!r->open || r->cur != r->end || !cbm_is(r, RDI, r->output) || !cbm_is(r, RSI, r->start)) return CBM_REFUSE;
    r->open = 0;
    return cbm_end_call(r);
}

static int cbm_claim(CbmRun *r, CbmValue *step) {
    if (r->open || !step->known || step->v == 0 || step->v > 1024U) return CBM_REFUSE;
    r->start = r->cur = r->end = r->next;
    if (r->start < r->count) r->end += r->count - r->start < step->v ? r->count - r->start : step->v;
    r->next += step->v + r->others;
    r->batches++;
    r->open = 1;
    r->flags = r->looping = 0;
    return cbm_set(r, step, r->start);
}

static int cbm_jump(CbmRun *r, int64_t rel) {
    const uint64_t target = r->pos + (uint64_t)rel;
    if (target < r->len) {
        r->pos = target;
        return CBM_NEXT;
    }
    if (r->addr + target != r->cbm->finish_addr || !cbm_finish(r)) return CBM_REFUSE;
    return r->reg[RSP].v == CBM_TOP ? CBM_RETURN : CBM_REFUSE;
}

static int cbm_step(CbmRun *r) {
    const size_t at = r->pos;
    X86Insn ins;
    if (!x86_decode_insn(r->code + at, r->len - at, &ins)) return CBM_REFUSE;
    r->seen[at] |= CBM_REACHED;
    r->pos += ins.len;
    if (x86_is_nop(&ins)) return CBM_NEXT;
    if (ins.pfx66 || ins.pfx_rep || ins.pfx_other) return CBM_REFUSE;

    const uint32_t op = ins.op, ext = ins.reg & 7U;
    const int w64 = (ins.rex & 8U) != 0;
    const CbmValue imm = { (uint64_t)ins.imm, 1 }, one = { 1, 1 };
    CbmValue *reg = &r->reg[ins.reg], *rm = &r->reg[ins.rm], *rsp = &r->reg[RSP];
    CbmValue *low = &r->reg[(op & 7U) | ((ins.rex & 1U) << 3)]; // register in the opcode
    uint64_t addr = 0;
    if (ins.has_modrm && ins.mod != 3) {
        if (!cbm_address(r, &ins, &addr)) return CBM_REFUSE;
        rm = cbm_memory(r, addr);
    }

    const int cc = x86_condition(&ins);
    if (cc >= 0) {
        // jb, je, jbe and their opposites
        if (cc < 2 || cc > 7 || r->flags < (cc & 2 ? 2 : 1)) return CBM_REFUSE;
        const int taken = (((cc & 4) && r->zf) || ((cc & 2) && r->cf)) != (cc & 1);
        r->seen[at] |= taken ? CBM_TAKEN : CBM_PASSED;
        if (ins.has_modrm && (!w64 || !rm || !rm->known)) return CBM_REFUSE;
        if (!taken) return CBM_NEXT;
        return ins.has_modrm ? cbm_set(r, reg, rm->v) : cbm_jump(r, ins.imm);
    }
    if (r->cbm->gcc_batches && ins.op_class == 2 && op == 0x92) {
        // setb dl; mov %rax,-0x40(%rbp); movzbl %dl,%edx. Evaluate the
        // complete sequence so no other use of the partial register passes.
        if (r->flags != 2 || r->len - at < 10 || !r->reg[RBP].known || !r->reg[RAX].known ||
            memcmp(r->code + at, "\x0f\x92\xc2\x48\x89\x45\xc0\x0f\xb6\xd2", 10)) return CBM_REFUSE;
        if (!cbm_set(r, cbm_memory(r, r->reg[RBP].v - 0x40), r->reg[RAX].v)) return CBM_REFUSE;
        r->seen[at + 3] |= CBM_REACHED;
        r->seen[at + 7] |= CBM_REACHED;
        r->pos = at + 10;
        return cbm_set(r, &r->reg[RDX], r->cf);
    }
    if (ins.op_class == 2 && op == 0xc1 && ins.has_lock && w64) { // xadd
        if (r->cbm->worker_off && addr == CBM_PTR(CBM_MANAGER) + r->cbm->worker_off) {
            if (r->claimed_worker || r->batches || !reg->known || reg->v != 1) return CBM_REFUSE;
            r->claimed_worker = 1;
            r->flags = 0;
            return cbm_set(r, reg, r->worker);
        }
        return addr == CBM_PTR(CBM_MANAGER) + r->cbm->atomic_off ? cbm_claim(r, reg) : CBM_REFUSE;
    }
    if (ins.op_class != 1 || ins.has_lock) return CBM_REFUSE;

    switch (op) {
    case 0x50 ... 0x57: // push, also of registers that belong to the caller
        rsp->v -= 8U;
        rm = cbm_memory(r, rsp->v);
        if (!rm || low == rsp) return CBM_REFUSE;
        r->stored = 1;
        *rm = *low;
        return CBM_NEXT;
    case 0x58 ... 0x5f: // pop
        rm = cbm_memory(r, rsp->v);
        if (!rm || low == rsp) return CBM_REFUSE;
        rsp->v += 8U;
        *low = *rm;
        return CBM_NEXT;
    case 0xb8 ... 0xbf:
        return cbm_set(r, low, imm.v);
    case 0xc3:
        // The replacement returns nothing
        return rsp->v == CBM_TOP && !r->result ? CBM_RETURN : CBM_REFUSE;
    case 0xe8:
        return r->addr + r->pos + imm.v == r->cbm->finish_addr ? cbm_finish(r) : CBM_REFUSE;
    case 0xe9:
    case 0xeb:
        return cbm_jump(r, ins.imm);
    case 0x8d: // lea
        return w64 && ins.mod != 3 ? cbm_set(r, reg, addr) : CBM_REFUSE;
    }
    if (!rm) return CBM_REFUSE;
    if (op == 0xff && ext == 2U) {
        // A vtable in RCX is the base of this call, not a fourth argument.
        if (r->cbm->gcc_batches && ins.mem_base == RCX && cbm_is(r, RCX, CBM_PTR(CBM_VTABLE)))
            r->reg[RCX].known = 0;
        return rm->known && rm->v == CBM_PTR(CBM_METHOD) ? cbm_visit(r) : CBM_REFUSE;
    }
    if (!w64) {
        // The number of the worker has 32 bits
        return op == 0x89 && ins.mod == 3 && reg->known ? cbm_set(r, rm, (uint32_t)reg->v) : CBM_REFUSE;
    }
    switch (op) {
    case 0x89:
        return reg->known ? cbm_set(r, rm, reg->v) : CBM_REFUSE;
    case 0x8b:
        return rm->known ? cbm_set(r, reg, rm->v) : CBM_REFUSE;
    case 0x01:
    case 0x29:
    case 0x39:
        return cbm_alu(r, op >> 3, rm, reg);
    case 0x03:
    case 0x2b:
    case 0x3b:
        return cbm_alu(r, op >> 3, reg, rm);
    case 0x81:
    case 0x83:
        return cbm_alu(r, ext, rm, &imm);
    case 0x85:
        return cbm_alu(r, CBM_TEST, rm, reg);
    case 0xff: // inc and dec keep the carry flag
        if (ext > 1U || !cbm_alu(r, ext ? CBM_SUB : CBM_ADD, rm, &one)) return CBM_REFUSE;
        r->flags = 1;
        return CBM_NEXT;
    case 0x69: // imul
    case 0x6b:
        r->flags = 0;
        return rm->known ? cbm_set(r, reg, rm->v * imm.v) : CBM_REFUSE;
    case 0xc1: // shr and sar
        r->flags = 0;
        if (r->cbm->gcc_batches && ext == 4U && rm->known && imm.v == 3)
            return cbm_set(r, rm, rm->v << 3);
        if (!rm->known || (ext != 5U && ext != 7U)) return CBM_REFUSE;
        return cbm_set(r, rm, ext == 5U ? rm->v >> (imm.v & 63U) : (uint64_t)((int64_t)rm->v >> (imm.v & 63U)));
    }
    return CBM_REFUSE;
}

// True when the original claims batches until the end of the list, updates their behaviors
// in order, finishes each batch and does nothing else
static int fa_cbm_same_work(const uint8_t *code, size_t len, uintptr_t base_addr, const FaCbmInfo *cbm) {
    uint8_t seen[4096] = {0};
    for (uint32_t i = 0; i < 84U; i++) {
        // Lists of 0 to 39 behaviors, one that needs all 64 bits of an index and one
        // where the end of the first batch overflows
        uint64_t count = i / 2U, next = 0;
        if (count == 40U) { next = 1ULL << 40; count += next; }
        if (count == 41U) next = -4ULL;
        const uint32_t worker = (i & 1U) * 5U;
        CbmRun r = {
            .code = code, .len = len, .addr = base_addr, .cbm = cbm, .seen = seen,
            .tick = i & 1U ? 0xfedcba9876543210ULL : 0x0123456789abcdefULL,
            .output = CBM_PTR(CBM_OUTPUT) + (uint64_t)worker * cbm->mt_stride,
            .worker = worker, .count = count, .next = next, .others = (i & 1U) * 8U,
        };
        r.reg[RDI] = (CbmValue){ CBM_PTR(CBM_MANAGER), 1 };
        if (!cbm->worker_off) r.reg[RSI] = (CbmValue){ 0x5a5a5a5a00000000ULL | worker, 1 };
        r.reg[RSP] = (CbmValue){ CBM_TOP, 1 };
        int state = CBM_NEXT;
        for (int steps = 0; state == CBM_NEXT && steps < 10000; steps++) state = cbm_step(&r);
        if (cbm->worker_off && !r.claimed_worker) return 0;
        if (state != CBM_RETURN || !r.batches || r.open || (r.next < r.count && r.start < r.count)) return 0;
    }
    // An instruction or a condition that no run needed could do anything
    for (size_t pos = 0; pos < len;) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) return 0;
        const uint8_t all = x86_condition(&ins) >= 0 ? CBM_REACHED | CBM_TAKEN | CBM_PASSED : CBM_REACHED;
        if (seen[pos] != all && !x86_is_nop(&ins)) return 0;
        pos += ins.len;
    }
    return 1;
}

// GCC computes the 56-byte output stride as (8 * worker - worker) * 8.
// The older overload takes no worker argument. It claims an output slot
// before the first batch. Require the complete interpreter check in both cases.
static int fa_decode_gcc_cbm(const uint8_t *code, size_t len, uintptr_t base, uintptr_t finish,
                             int claim, FaCbmInfo *out) {
    if (!code || !finish || len < 64 || len > 4096) return 0;
    if (claim ? memcmp(code + 0x19, "\xf0\x48\x0f\xc1\x57\x48", 6)
              : memcmp(code + 3, "\x48\x8d\x14\xc5\0\0\0\0\x48\x29\xc2", 11)) return 0;
    FaCbmInfo layout = {
        .addr = base, .func_len = len, .finish_addr = finish,
        .begin_off = 8, .end_off = 16, .tick_off = 0x38, .atomic_off = 0x40, .vt_idx = 2,
        .mt_out_off = claim ? 0x50 : 0x48, .mt_stride = 56, .worker_off = claim ? 0x48 : 0,
        .gcc_batches = 1
    };
    if (!fa_cbm_same_work(code, len, base, &layout)) return 0;
    layout.valid = 1;
    *out = layout;
    return 1;
}

// Finds the fields that the replacement needs. fa_cbm_same_work refuses a wrong guess,
// so a register that gets another value later does not matter here.
static int fa_decode_cbm_code(const uint8_t *code, size_t len, uintptr_t base_addr,
                              uintptr_t finish_addr, FaCbmInfo *out) {
    if (!code || len < 64U || len > 4096U || !finish_addr || !out) return 0;

    uint32_t cbm_mask = (1U << RDI);
    int32_t  reg_off[16];
    for (int i = 0; i < 16; i++) reg_off[i] = -1;

    int mt_reg = -1;
    int last_rsi_src = -1;
    int got_begin = 0, got_mt = 0, got_stride = 0, got_atomic = 0, got_vt = 0;

    for (size_t pos = 0; pos < len;) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) return 0;
        int w64_op = (ins.op_class == 1 && (ins.rex & 8U)) ? ins.op : -1;
        int32_t disp = ins.has_disp ? ins.disp : 0;
        int field = ins.mod != 3 && !ins.is_rip_rel && ins.mem_base >= 0 &&
                    ((cbm_mask >> ins.mem_base) & 1U) && disp >= 0 && disp < 512 && (disp & 7) == 0;
        // Alias %rdi -> %rX in first 48B
        if (pos < 48U && w64_op == 0x89 && ins.mod == 3 && ins.reg == RDI) {
            cbm_mask |= (1U << ins.rm);
        }
        // Track mov disp(cbm_reg), %rX (including offset 0)
        if (w64_op == 0x8b && field) {
            reg_off[ins.reg] = disp;
        }
        // imul $imm8/$imm32, %rax, %rX
        if (!got_stride && (w64_op == 0x6b || w64_op == 0x69) && ins.mod == 3 && ins.rm == RAX &&
            ins.imm >= 16 && ins.imm <= 256 && (ins.imm & 7) == 0) {
            out->mt_stride = (uint32_t)ins.imm;
            mt_reg = ins.reg;
            got_stride = 1;
        }
        // add disp(cbm_reg), %mt_reg
        if (got_stride && !got_mt && w64_op == 0x03 && ins.reg == mt_reg && field) {
            out->mt_out_off = (uint32_t)disp;
            got_mt = 1;
        }
        // lock xadd %rX, disp(cbm_reg)
        if (!got_atomic && ins.has_lock && ins.op_class == 2 && ins.op == 0xc1 && field) {
            out->atomic_off = (uint32_t)disp;
            got_atomic = 1;
        }
        // sub disp(cbm_reg), %rax OR sub %rSrc, %rax
        if (!got_begin && reg_off[RAX] >= 0) {
            int32_t b_off = -1;
            if (w64_op == 0x2b && ins.reg == RAX && field) {
                b_off = disp;
            } else if (w64_op == 0x29 && ins.mod == 3 && ins.rm == RAX) {
                b_off = reg_off[ins.reg];
            }
            if (b_off >= 0 && reg_off[RAX] == b_off + 8) {
                out->begin_off = (uint32_t)b_off;
                out->end_off   = (uint32_t)reg_off[RAX];
                got_begin = 1;
            }
        }
        // Track mov %rSrc, %rsi for the tick of the virtual call
        if (w64_op == 0x89 && ins.mod == 3 && ins.rm == RSI) last_rsi_src = ins.reg;
        // call *disp(%rax) (including offset 0)
        if (!got_vt && ins.op_class == 1 && ins.op == 0xff && (ins.reg & 7U) == 2U && ins.mod != 3 &&
            ins.mem_base == RAX && disp >= 0 && disp <= 64 && (disp & 7) == 0 &&
            last_rsi_src >= 0 && reg_off[last_rsi_src] >= 0) {
            out->vt_idx   = (uint32_t)(disp >> 3);
            out->tick_off = (uint32_t)reg_off[last_rsi_src];
            got_vt = 1;
        }
        pos += ins.len;
    }

    if (!got_begin || !got_mt || !got_stride || !got_atomic || !got_vt) return 0;
    out->finish_addr = finish_addr;
    out->valid = fa_cbm_same_work(code, len, base_addr, out);
    return out->valid;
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
    // GCC saves this in RBX and clears the dirty flag before storing AL.
    // Require both guarded wire loads and bound the state within the object.
    if (out->gcc_batches && len >= 0xc3 && !memcmp(code+9,"\x48\x89\xfb",3) &&
        !memcmp(code+0x76,"\x48\x8b\x83\xc8\0\0\0\x48\x85\xc0\x74\x06\x80\x78\x20\0\x75\x1e"
                          "\x48\x8b\x83\x50\x01\0\0\x48\x85\xc0\x74\x06\x80\x78\x20\0\x75\x0c",36) &&
        code[0xb1] == 0xe8 && !memcmp(code+0xb6,"\xc6\x83",2) &&
        !memcmp(code+0xbc,"\0\x88\x83",3)) {
        uint32_t state, dirty;
        memcpy(&dirty,code+0xb8,4);
        memcpy(&state,code+0xbf,4);
        if (state < 0x158 || (uint64_t)state + 2 > (uint32_t)(-delta) || dirty != state + 1)
            return 0;
        out->goocb_delta = delta;
        out->goocb_red_off = 0xc8;
        out->goocb_grn_off = 0x150;
        out->goocb_state_off = state;
        out->goocb_valid = 1;
        return 1;
    }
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

// Startup only. Obtain write access to every site before changing any code.
// A rejected second or third site must leave the entire native path intact.
typedef struct {
    uintptr_t addr;
    size_t len;
    uint8_t bytes[128]; // Also fits the in-place Chart::beingProcessed body.
} FaCodePatch;

static FaCodePatch fa_entry_patch(uintptr_t addr, void *target) {
    FaCodePatch patch = {addr, 14U, {0xff, 0x25}};
    memcpy(patch.bytes + 6, &target, sizeof(target));
    return patch;
}

static int fa_patch_protect(const FaCodePatch *p, int prot) {
    uintptr_t page = p->addr & ~4095ULL;
    return mprotect((void *)page, p->addr - page + p->len, prot);
}

static int fa_apply_patches(const FaCodePatch *patches, size_t count) {
    size_t ready = 0;
    for (; ready < count; ++ready) {
        const FaCodePatch *p = &patches[ready];
        if (!p->addr || !p->len || p->len > sizeof(p->bytes) ||
            fa_patch_protect(p, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) break;
    }
    if (ready == count) {
        for (size_t i = 0; i < count; ++i) {
            const FaCodePatch *p = &patches[i];
            memcpy((void *)p->addr, p->bytes, p->len);
            __builtin___clear_cache((char *)p->addr, (char *)(p->addr + p->len));
        }
    }
    for (size_t i = 0; i < ready; ++i) {
        if (fa_patch_protect(&patches[i], PROT_READ | PROT_EXEC) != 0) {
            static const char msg[] = "[FA] warn: could not restore text permissions\n";
            fa_write_stderr(msg, sizeof(msg) - 1);
        }
    }
    return ready == count;
}

static void *fa_build_trampoline(uintptr_t addr, size_t func_len) {
    if (!addr || func_len < 14U) return NULL;
    const uint8_t *code = (const uint8_t *)addr;
    size_t steal = 0;
    int has_rip = 0;
    struct { size_t off; uint8_t len; uint64_t target; } rips[8];
    int nrip = 0;

    while (steal < 14U) {
        X86Insn ins;
        if (steal >= func_len || steal >= 48U) return NULL;
        if (!x86_decode_insn(code + steal, func_len - steal, &ins)) return NULL;
        if (ins.is_branch || ins.is_ret) return NULL;
        if (ins.is_rip_rel) {
            if (!ins.has_disp || ins.has_imm || nrip >= 8) return NULL;
            has_rip = 1;
            rips[nrip].off = steal;
            rips[nrip].len = ins.len;
            rips[nrip].target = (uint64_t)(addr + steal + ins.len + (intptr_t)ins.disp);
            nrip++;
        }
        steal += ins.len;
    }

    if (fa_prologue_has_internal_target(code, steal, func_len)) return NULL;
    uint8_t *tr = NULL;
    if (!has_rip) {
        void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) return NULL;
        tr = (uint8_t *)m;
    } else {
        uintptr_t base = addr & ~0x1FFFFFULL;
        for (int step = 1; step <= 512 && !tr; step++) {
            for (int dir = -1; dir <= 1 && !tr; dir += 2) {
                int64_t cand = (int64_t)base + (int64_t)dir * (int64_t)step * 0x200000LL;
                if (cand <= 0x10000LL) continue;
                void *m = mmap((void *)(uintptr_t)cand, 4096,
                               PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (m == MAP_FAILED) continue;
                int64_t diff = (int64_t)(uintptr_t)m - (int64_t)addr;
                if (diff < 0) diff = -diff;
                if (diff < 0x70000000LL) {
                    tr = (uint8_t *)m;
                } else {
                    munmap(m, 4096);
                }
            }
        }
        if (!tr) return NULL;
    }

    memcpy(tr, code, steal);
    for (int i = 0; i < nrip; i++) {
        uintptr_t end_pc = (uintptr_t)tr + rips[i].off + rips[i].len;
        int64_t rel = (int64_t)rips[i].target - (int64_t)end_pc;
        if (rel < INT32_MIN || rel > INT32_MAX) {
            munmap(tr, 4096);
            return NULL;
        }
        int32_t d32 = (int32_t)rel;
        memcpy(tr + rips[i].off + rips[i].len - 4, &d32, 4);
    }
    tr[steal]     = 0xff;
    tr[steal + 1] = 0x25;
    tr[steal + 2] = 0;
    tr[steal + 3] = 0;
    tr[steal + 4] = 0;
    tr[steal + 5] = 0;
    uint64_t ret_addr = (uint64_t)(addr + steal);
    memcpy(tr + steal + 6, &ret_addr, 8);
    __builtin___clear_cache((char *)tr, (char *)(tr + steal + 14U));
    if (mprotect(tr, 4096, PROT_READ | PROT_EXEC) != 0) {
        munmap(tr, 4096);
        return NULL;
    }
    return tr;
}

static int fa_decode_esg_getdemand(const uint8_t *code, size_t len, uintptr_t addr, FaEnInfo *out) {
    if (!code || len < 64U || !out) return 0;
    int have_da = 0, have_dr = 0, have_vb = 0;
    uint32_t da_off = 0, dr_off = 0, vb_off = 0;
    size_t norm_pos = 0;

    size_t pos = 0;
    size_t scan = (len < 64U) ? len : 64U;
    while (pos < scan && !norm_pos) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) break;
        if (!have_da && ins.op_class == 1 && ins.op == 0x80 && (ins.reg & 7U) == 7U &&
            ins.mem_base == 7 && ins.has_disp && ins.has_imm && ins.imm == 0) {
            have_da = 1;
            da_off = (uint32_t)ins.disp;
        } else if (!have_dr && ins.pfx_rep == 0xf2 && ins.op_class == 2 && ins.op == 0x10 &&
                   ins.reg == 1U && ins.mem_base == 7 && ins.has_disp) {
            have_dr = 1;
            dr_off = (uint32_t)ins.disp;
        } else if (!have_vb && ins.op_class == 1 && ins.op == 0x80 && (ins.reg & 7U) == 7U &&
                   ins.mem_base == 7 && ins.has_disp && ins.has_imm && ins.imm == 1) {
            have_vb = 1;
            vb_off = (uint32_t)ins.disp;
        } else if (have_vb && ((ins.op_class == 2 && ins.op == 0x85) ||
                               (ins.op_class == 1 && ins.op == 0x75)) && ins.has_imm) {
            int64_t tgt = (int64_t)pos + ins.len + ins.imm;
            if (tgt > 0 && (size_t)tgt < len) {
                norm_pos = (size_t)tgt;
            }
            break;
        }
        pos += ins.len;
    }
    if (!have_da || !have_dr || !have_vb || !norm_pos) return 0;

    int have_lim = 0, n_src = 0, have_buf = 0, have_bsz = 0, have_str = 0;
    uint32_t lim_off = 0, sb_off = 0, se_off = 0, buf_off = 0, bsz_off = 0, stride = 0;
    int buf_reg = -1;

    pos = norm_pos;
    size_t norm_end = norm_pos + 160U;
    if (norm_end > len) norm_end = len;
    while (pos < norm_end) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) break;
        if (!have_lim && ins.pfx_rep == 0xf2 && ins.op_class == 2 && ins.op == 0x10 &&
            ins.mem_base == 7 && ins.has_disp) {
            have_lim = 1;
            lim_off = (uint32_t)ins.disp;
        } else if (n_src < 2 && ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) &&
                   ins.mem_base == 7 && !ins.has_sib && ins.has_disp) {
            if (n_src == 0) sb_off = (uint32_t)ins.disp;
            else se_off = (uint32_t)ins.disp;
            n_src++;
        } else if (n_src == 2 && !have_buf && ins.pfx_rep == 0xf2 && ins.op_class == 2 &&
                   ins.op == 0x10 && ins.mem_base >= 0 && ins.mem_base != 7 && ins.has_disp) {
            have_buf = 1;
            buf_off = (uint32_t)ins.disp;
            buf_reg = ins.mem_base;
        } else if (have_buf && !have_bsz && ins.pfx_rep == 0xf2 && ins.op_class == 2 &&
                   ins.op == 0x10 && ins.mem_base == buf_reg && ins.has_disp) {
            have_bsz = 1;
            bsz_off = (uint32_t)ins.disp;
        } else if (have_bsz && !have_str && ins.op_class == 1 && ins.op == 0x83 &&
                   (ins.reg & 7U) == 0U && (ins.rex & 8U) && (ins.rm & 15U) == (uint8_t)buf_reg &&
                   ins.has_imm && ins.imm >= 16 && ins.imm <= 128) {
            have_str = 1;
            stride = (uint32_t)ins.imm;
            break;
        }
        pos += ins.len;
    }
    if (!have_lim || n_src != 2 || !have_buf || !have_bsz || !have_str) return 0;
    if (sb_off > 4096 || se_off != sb_off + 8U || stride != 48U ||
        buf_off > stride - 16U || bsz_off != buf_off + 8U ||
        da_off > 4096 || dr_off > 4096 || vb_off > 4096 || lim_off > 4096) return 0;

    int have_dt = 0;
    uint32_t dt_off = 0;
    pos = len > 48U ? len - 48U : 0;
    while (pos < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) { pos++; continue; }
        if (ins.pfx_rep == 0xf2 && ins.op_class == 2 && ins.op == 0x11 &&
            ins.reg == 0U && ins.mem_base == 7 && ins.has_disp) {
            have_dt = 1;
            dt_off = (uint32_t)ins.disp;
        }
        pos += ins.len;
    }
    if (!have_dt || dt_off > 4096 || ((sb_off | dr_off | lim_off | dt_off | buf_off) & 7U)) return 0;

    out->gd_addr           = addr;
    out->gd_len            = len;
    out->sources_beg_off   = sb_off;
    out->sources_end_off   = se_off;
    out->limit_off         = lim_off;
    out->drain_off         = dr_off;
    out->var_buf_off       = vb_off;
    out->demand_total_off  = dt_off;
    out->drain_applied_off = da_off;
    out->src_stride        = stride;
    out->src_buf_off       = buf_off;
    out->src_bsz_off       = bsz_off;
    out->gd_valid          = 1;
    return 1;
}

static int fa_decode_esg_usedemand(const uint8_t *code, size_t len, uintptr_t addr,
                                   uintptr_t flatmap_fn, FaEnInfo *out) {
    if (!code || len < 64U || !out || !out->gd_valid || !flatmap_fn) return 0;
    int saw_da = 0, saw_dr = 0, saw_vb = 0, saw_lim = 0, saw_call = 0;
    uint32_t eid_off = 0;
    int have_eid = 0;
    uint32_t last_lea_disp = 0;
    int have_last_lea = 0;

    size_t pos = 0;
    while (pos < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) { pos++; continue; }
        if (ins.op_class == 1 && ins.op == 0x80 && (ins.reg & 7U) == 7U &&
            ins.mem_base == 7 && ins.has_disp) {
            if ((uint32_t)ins.disp == out->drain_applied_off) saw_da = 1;
            if ((uint32_t)ins.disp == out->var_buf_off) saw_vb = 1;
        } else if (ins.pfx_rep == 0xf2 && ins.op_class == 2 && ins.op == 0x10 &&
                   ins.mem_base == 7 && ins.has_disp) {
            if ((uint32_t)ins.disp == out->drain_off) saw_dr = 1;
            if ((uint32_t)ins.disp == out->limit_off) saw_lim = 1;
        } else if (ins.op_class == 1 && ins.op == 0x8d && (ins.rex & 8U) &&
                   ins.mem_base == 7 && ins.has_disp && ins.disp >= 0 && ins.disp < 0x40) {
            last_lea_disp = (uint32_t)ins.disp;
            have_last_lea = 1;
        } else if (ins.op_class == 1 && ins.op == 0xe8 && ins.has_imm) {
            uintptr_t tgt = addr + pos + ins.len + (uintptr_t)(intptr_t)(int32_t)ins.imm;
            if (tgt == flatmap_fn && have_last_lea) {
                saw_call = 1;
                eid_off = last_lea_disp;
                have_eid = 1;
            }
        }
        pos += ins.len;
    }
    if (!saw_da || !saw_dr || !saw_vb || !saw_lim || !saw_call || !have_eid) return 0;

    out->ud_addr        = addr;
    out->ud_len         = len;
    out->flatmap_sub_fn = flatmap_fn;
    out->entity_id_off  = eid_off;
    out->ud_valid       = 1;
    return 1;
}

// ============================================================================
// ElectricNetworkManager::update Window & Priority-Table Decoder (FA_EN_WINDOW)
// ============================================================================

// A decoded RIP displacement is only a candidate, even if the surrounding
// instructions match. Validate the entire table before dereferencing it.
typedef struct {
    uintptr_t bias;
    const Elf64_Phdr *phdr;
    size_t count;
} FaImage;

static FaImage fa_main_image(void) {
    return (FaImage){exe_load_bias, (const Elf64_Phdr *)getauxval(AT_PHDR), getauxval(AT_PHNUM)};
}

static int fa_image_contains(FaImage image, uintptr_t addr, size_t len, unsigned flags) {
    if (!image.phdr || addr < image.bias) return 0;
    uintptr_t va = addr - image.bias;
    for (size_t i = 0; i < image.count; ++i) {
        const Elf64_Phdr *ph = image.phdr + i;
        if (ph->p_type != PT_LOAD || (ph->p_flags & flags) != flags || va < ph->p_vaddr) continue;
        if (len <= ph->p_filesz && va - ph->p_vaddr <= ph->p_filesz - len) return 1;
    }
    return 0;
}

static int fa_enm_check_nocall_handler(const uint8_t *code, size_t len, uintptr_t base_addr,
                                       uintptr_t start_addr, uintptr_t loop_next_addr) {
    if (start_addr < base_addr || start_addr >= base_addr + len) return 0;
    uintptr_t queue[32];
    uintptr_t seen[64];
    int qh = 0, qt = 0, ns = 0;
    queue[qt++] = start_addr;
    seen[ns++] = start_addr;
    int total_insns = 0;

    while (qh < qt) {
        uintptr_t pc = queue[qh++];
        while (total_insns < 512) {
            if (pc == loop_next_addr) break;
            if (pc < base_addr || pc >= base_addr + len) return 0;
            size_t off = (size_t)(pc - base_addr);
            X86Insn ins;
            if (!x86_decode_insn(code + off, len - off, &ins)) return 0;
            total_insns++;

            if (ins.is_ret) return 0;
            if (ins.op_class == 1 && ins.op == 0xe8) return 0;
            if (ins.op_class == 1 && ins.op == 0xff && (ins.reg & 7U) == 2U) return 0;
            if (ins.op_class == 1 && ins.op == 0xff && (ins.reg & 7U) == 4U) return 0;

            uintptr_t next_pc = pc + ins.len;
            int is_uncond_jmp = (ins.op_class == 1 && (ins.op == 0xe9 || ins.op == 0xeb));
            int is_cond_jcc = (ins.op_class == 1 && ins.op >= 0x70 && ins.op <= 0x7f) ||
                              (ins.op_class == 2 && ins.op >= 0x80 && ins.op <= 0x8f);

            if ((is_uncond_jmp || is_cond_jcc) && ins.has_imm) {
                uintptr_t tgt = (uintptr_t)((intptr_t)next_pc + (intptr_t)ins.imm);
                if (tgt != loop_next_addr) {
                    if (tgt < base_addr || tgt >= base_addr + len) return 0;
                    int dup = 0;
                    for (int i = 0; i < ns; i++) {
                        if (seen[i] == tgt) { dup = 1; break; }
                    }
                    if (!dup) {
                        if (qt >= 32 || ns >= 64) return 0;
                        queue[qt++] = tgt;
                        seen[ns++] = tgt;
                    }
                }
                if (is_uncond_jmp) break;
            }
            pc = next_pc;
        }
        if (total_insns >= 512) return 0;
    }
    return 1;
}

static int fa_decode_enm_window(const uint8_t *code, size_t len, uintptr_t base_addr,
                                uintptr_t gd_addr, FaImage image, FaEnInfo *out) {
    if (!code || len < 0x350U || !gd_addr || !out) return 0;
    size_t scan = (len < 0x450U) ? len : 0x450U;

    int have_busy = 0, have_mgr = 0, have_nets = 0, have_subs = 0;
    int have_sub_grps = 0, have_delta = 0, have_grp_subs = 0, have_parent = 0;
    int have_prio = 0, have_pmax = 0, have_jt = 0, have_loop_next = 0;

    uint32_t busy_off = 0, nets_off = 0, subs_off = 0;
    uint32_t sgb_off = 0, sge_off = 0, sp_off = 0, np_off = 0;
    uint32_t gsb_off = 0, gse_off = 0, prio_off = 0, pmax = 0;
    int32_t  node_delta = 0;
    int mgr_reg = -1, net_reg = -1, sub_node_reg = -1, grp_vec_reg = -1;
    uintptr_t jt_addr = 0, loop_next_addr = 0;
    int have_dispatch = 0;

    int pend_lea_nets_dist = 0; uint32_t pend_lea_nets_off = 0;
    int pend_lea_subs_dist = 0; uint32_t pend_lea_subs_off = 0;
    int pend_sgb_dist = 0;      uint32_t pend_sgb_off = 0; int pend_sgb_reg = -1;
    int saw_grp_rdi_load = 0;
    int pend_gsb_dist = 0;      uint32_t pend_gsb_off = 0;
    int pend_sp_dist = 0;       uint32_t pend_sp_off = 0; int pend_sp_reg = -1;
    int pend_prio_dist = 0, pend_pmax_dist = 0, pend_jt_dist = 0;

    size_t pos = 0;
    while (pos < scan) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, scan - pos, &ins)) break;
        size_t next = pos + ins.len;

        if (pend_lea_nets_dist > 0) pend_lea_nets_dist--;
        if (pend_lea_subs_dist > 0) pend_lea_subs_dist--;
        if (pend_sgb_dist > 0) pend_sgb_dist--;
        if (pend_gsb_dist > 0) pend_gsb_dist--;
        if (pend_sp_dist > 0) pend_sp_dist--;
        if (pend_prio_dist > 0) pend_prio_dist--;
        if (pend_pmax_dist > 0) pend_pmax_dist--;
        if (pend_jt_dist > 0) pend_jt_dist--;

        if (!have_busy && ins.op_class == 1 && ins.op == 0x86 && ins.mem_base == 7 &&
            ins.has_disp && ins.disp > 0 && ins.disp < 512) {
            busy_off = (uint32_t)ins.disp;
            have_busy = 1;
        }
        if (!have_mgr && pos < 64U && ins.op_class == 1 && ins.op == 0x89 &&
            (ins.rex & 8U) && ins.mod == 3 && ins.reg == 7 && ins.rm < 16U) {
            mgr_reg = (int)ins.rm;
            have_mgr = 1;
        }
        if (have_mgr && !have_nets) {
            if (ins.op_class == 1 && ins.op == 0x8d && (ins.rex & 8U) &&
                ins.mem_base == mgr_reg && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
                pend_lea_nets_off = (uint32_t)ins.disp;
                pend_lea_nets_dist = 4;
            } else if (pend_lea_nets_dist > 0 && ins.op_class == 1 && ins.op == 0x8b &&
                       (ins.rex & 8U) && ins.mem_base == mgr_reg && ins.has_disp &&
                       (uint32_t)ins.disp == pend_lea_nets_off) {
                nets_off = pend_lea_nets_off;
                net_reg = (int)ins.reg;
                have_nets = 1;
            }
        }
        if (have_nets && !have_subs) {
            if (ins.op_class == 1 && ins.op == 0x8d && (ins.rex & 8U) &&
                ins.mem_base == net_reg && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
                pend_lea_subs_off = (uint32_t)ins.disp;
                pend_lea_subs_dist = 4;
            } else if (pend_lea_subs_dist > 0 && ins.op_class == 1 && ins.op == 0x8b &&
                       (ins.rex & 8U) && ins.mem_base == net_reg && ins.has_disp &&
                       (uint32_t)ins.disp == pend_lea_subs_off) {
                subs_off = pend_lea_subs_off;
                sub_node_reg = (int)ins.reg;
                have_subs = 1;
            }
        }
        if (have_subs && !have_sub_grps && pos >= 0x200U) {
            if (ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) &&
                ins.mem_base == sub_node_reg && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
                if (pend_sgb_dist > 0 && (uint32_t)ins.disp == pend_sgb_off + 8U) {
                    sgb_off = pend_sgb_off;
                    sge_off = (uint32_t)ins.disp;
                    grp_vec_reg = pend_sgb_reg;
                    have_sub_grps = 1;
                } else {
                    pend_sgb_off = (uint32_t)ins.disp;
                    pend_sgb_reg = (int)ins.reg;
                    pend_sgb_dist = 3;
                }
            }
        }
        if (have_sub_grps && !have_delta) {
            if (ins.op_class == 1 && ins.op == 0x8d && (ins.rex & 8U) &&
                ins.mem_base == sub_node_reg && ins.has_disp && ins.disp < 0 && ins.disp >= -128) {
                node_delta = ins.disp;
                have_delta = 1;
            }
        }
        if (have_sub_grps && !saw_grp_rdi_load) {
            if (ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) &&
                ins.reg == 7 && ins.mem_base == grp_vec_reg && (!ins.has_disp || ins.disp == 0)) {
                saw_grp_rdi_load = 1;
            }
        } else if (saw_grp_rdi_load && !have_grp_subs) {
            if (ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) &&
                ins.mem_base == 7 && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
                if (pend_gsb_dist > 0 && (uint32_t)ins.disp == pend_gsb_off + 8U) {
                    gsb_off = pend_gsb_off;
                    gse_off = (uint32_t)ins.disp;
                    have_grp_subs = 1;
                } else {
                    pend_gsb_off = (uint32_t)ins.disp;
                    pend_gsb_dist = 3;
                }
            }
        }
        if (have_delta && have_grp_subs && !have_parent) {
            if (ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) &&
                ins.mem_base == (int8_t)ins.reg && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
                pend_sp_off = (uint32_t)ins.disp;
                pend_sp_reg = (int)ins.reg;
                pend_sp_dist = 2;
            } else if (pend_sp_dist > 0 && ins.op_class == 1 && ins.op == 0x3b &&
                       (ins.rex & 8U) && ins.reg == (uint8_t)pend_sp_reg &&
                       ins.mem_base == sub_node_reg && ins.has_disp &&
                       ins.disp >= 0 && ins.disp < 256 &&
                       (int32_t)pend_sp_off + node_delta == ins.disp) {
                sp_off = pend_sp_off;
                np_off = (uint32_t)ins.disp;
                have_parent = 1;
            }
        }
        if (have_parent && !have_jt) {
            if (ins.op_class == 2 && ins.op == 0xb6 && ins.mem_base == 7 &&
                ins.has_disp && ins.disp > 0 && ins.disp < 256) {
                prio_off = (uint32_t)ins.disp;
                have_prio = 1;
                pend_prio_dist = 3;
            } else if (have_prio && pend_prio_dist > 0 && ins.op_class == 1 && ins.op == 0x83 &&
                       ins.mod == 3 && (ins.reg & 7U) == 7U && ins.rm == 0 &&
                       ins.has_imm && ins.imm >= 1 && ins.imm <= 15) {
                pmax = (uint32_t)ins.imm;
                have_pmax = 1;
                pend_pmax_dist = 4;
            } else if (have_pmax && pend_pmax_dist > 0 && !have_loop_next &&
                       ins.has_imm && ((ins.op_class == 1 && ins.op == 0x77) ||
                                       (ins.op_class == 2 && ins.op == 0x87))) {
                loop_next_addr = base_addr + (uintptr_t)((intptr_t)next + (intptr_t)ins.imm);
                have_loop_next = 1;
            } else if (have_pmax && pend_pmax_dist > 0 && ins.op_class == 1 && ins.op == 0x8d &&
                       ins.is_rip_rel && ins.has_disp) {
                jt_addr = base_addr + next + (uintptr_t)(intptr_t)ins.disp;
                have_jt = 1;
                pend_jt_dist = 5;
            }
        } else if (have_jt && pend_jt_dist > 0) {
            if (ins.op_class == 1 && ins.op == 0xff && ins.mod == 3 && (ins.reg & 7U) == 4U) {
                have_dispatch = 1;
                break;
            }
        }
        pos = next;
    }

    if (!have_busy || !have_mgr || !have_nets || !have_subs || !have_sub_grps ||
        !have_delta || !have_grp_subs || !have_parent || !have_prio || !have_pmax ||
        !have_jt || !have_dispatch || !have_loop_next) {
        return 0;
    }
    if (loop_next_addr < base_addr || loop_next_addr >= base_addr + len) return 0;

    if (!fa_image_contains(image, jt_addr, (pmax + 1U) * sizeof(int32_t), PF_R)) return 0;
    uint32_t gd_mask = 0U, nc_mask = 0U;
    for (uint32_t p = 0U; p <= pmax; p++) {
        int32_t rel = 0;
        memcpy(&rel, (const uint8_t *)jt_addr + (size_t)p * 4U, 4);
        uintptr_t tgt = (uintptr_t)((intptr_t)jt_addr + (intptr_t)rel);
        if (tgt < base_addr || tgt >= base_addr + len) return 0;

        X86Insn first;
        size_t toff = (size_t)(tgt - base_addr);
        if (!x86_decode_insn(code + toff, len - toff, &first)) return 0;
        if (first.op_class == 1 && first.op == 0xe8 && first.has_imm) {
            uintptr_t ctgt = (uintptr_t)((intptr_t)(tgt + first.len) + (intptr_t)first.imm);
            if (ctgt == gd_addr) {
                gd_mask |= (1U << p);
            }
            continue;
        }
        if (fa_enm_check_nocall_handler(code, len, base_addr, tgt, loop_next_addr)) {
            nc_mask |= (1U << p);
        }
    }

    if (gd_mask == 0U || (gd_mask & nc_mask) != 0U) return 0;

    out->mgr_busy_off     = busy_off;
    out->mgr_nets_off     = nets_off;
    out->net_subs_off     = subs_off;
    out->sub_node_delta   = node_delta;
    out->sub_grps_beg_off = sgb_off;
    out->sub_grps_end_off = sge_off;
    out->sub_parent_off   = sp_off;
    out->node_parent_off  = np_off;
    out->grp_subs_beg_off = gsb_off;
    out->grp_subs_end_off = gse_off;
    out->grp_prio_off     = prio_off;
    out->prio_max         = pmax;
    out->prio_gd_mask     = gd_mask;
    out->prio_nocall_mask = nc_mask;
    out->win_valid        = 1;
    return 1;
}


static int fa_decode_chart_being_processed(const uint8_t *code, size_t len,
                                           uintptr_t addr, FaRadarInfo *out) {
    if (!code || !out || len < 80U || len > 512U) return 0;
    size_t prol_len = fa_decode_prologue_len(code, len);
    if (prol_len < 14U || fa_prologue_has_internal_target(code, prol_len, len)) return 0;

    int saw_ret = 0;
    int got_sar_x = 0, got_sar_y = 0;
    int got_table = 0, tbl_reg = -1;
    int morton_loads = 0;
    int got_shr6 = 0, got_sub_vec = 0, got_sar3 = 0;
    int got_word_load = 0, got_bt = 0, got_setb = 0;
    uintptr_t table_addr = 0;

    size_t pos = 0;
    while (pos < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || ins.len == 0) return 0;
        if (ins.op_class == 1 && ins.op == 0xcc && saw_ret) break;
        if (ins.op_class == 1 && ins.op == 0xe8) return 0;
        if (ins.op_class == 1 && ins.op == 0xff && (ins.reg == 2 || ins.reg == 4)) return 0;
        if (ins.is_branch && !ins.is_ret) {
            int64_t tgt = (int64_t)(pos + ins.len) + ins.imm;
            if (tgt < 0 || (size_t)tgt >= len) return 0;
        }
        if (ins.is_ret) saw_ret = 1;

        if (!got_sar_x && ins.op_class == 1 && ins.op == 0xc1 && ins.mod == 3 &&
            ins.reg == 7 && ins.rm == 2 && ins.has_imm && ins.imm == 0x1f) {
            got_sar_x = 1;
        } else if (!got_sar_y && ins.op_class == 1 && ins.op == 0xc1 && ins.mod == 3 &&
                   ins.reg == 7 && ins.rm == 1 && ins.has_imm && ins.imm == 0x1f) {
            got_sar_y = 1;
        } else if (!got_table && ins.op_class == 1 && ins.op == 0x8d &&
                   ins.is_rip_rel && ins.has_disp) {
            got_table = 1;
            tbl_reg = ins.reg;
            table_addr = addr + pos + ins.len + (uintptr_t)(intptr_t)ins.disp;
        } else if (got_table && ins.op_class == 1 && (ins.rex & 8U) &&
                   (ins.op == 0x8b || ins.op == 0x0b) && ins.has_sib &&
                   (ins.sib_base == tbl_reg || (ins.sib_scale == 1 && ins.sib_index == tbl_reg))) {
            morton_loads++;
        } else if (!got_shr6 && ins.op_class == 1 && (ins.rex & 8U) && ins.op == 0xc1 &&
                   ins.mod == 3 && ins.reg == 5 && ins.has_imm && ins.imm == 6) {
            got_shr6 = 1;
        } else if (!got_sub_vec && ins.op_class == 1 && (ins.rex & 8U) && ins.op == 0x29 &&
                   ins.mod == 3 && ins.reg == 7 && ins.rm == 6) {
            got_sub_vec = 1;
        } else if (!got_sar3 && ins.op_class == 1 && (ins.rex & 8U) && ins.op == 0xc1 &&
                   ins.mod == 3 && ins.reg == 7 && ins.rm == 6 && ins.has_imm && ins.imm == 3) {
            got_sar3 = 1;
        } else if (!got_word_load && ins.op_class == 1 && (ins.rex & 8U) && ins.op == 0x8b &&
                   ins.has_sib && ins.sib_base == 7 && ins.sib_scale == 8) {
            got_word_load = 1;
        } else if (!got_bt && ins.op_class == 2 && (ins.rex & 8U) && ins.op == 0xa3 &&
                   ins.mod == 3) {
            got_bt = 1;
        } else if (!got_setb && ins.op_class == 2 && ins.op == 0x92 &&
                   ins.mod == 3 && ins.rm == 0) {
            got_setb = 1;
        }
        pos += ins.len;
    }

    if (!saw_ret || !got_sar_x || !got_sar_y || !got_table || morton_loads != 8 ||
        !got_shr6 || !got_sub_vec || !got_sar3 || !got_word_load || !got_bt || !got_setb) {
        return 0;
    }
    out->addr       = addr;
    out->func_len   = len;
    out->table_addr = table_addr;
    out->valid      = 1;
    return 1;
}


static inline int32_t fa_rscan_read_i32(const uint8_t *p) {
    int32_t v = 0;
    memcpy(&v, p, 4);
    return v;
}

static inline int8_t fa_rscan_read_i8(const uint8_t *p) {
    return (int8_t)*p;
}

static int fa_rscan_branch_target(const uint8_t *p, size_t max_len, uintptr_t pc,
                                  uintptr_t *out_tgt) {
    if (max_len >= 2U && (p[0] == 0xeb || (p[0] >= 0x70 && p[0] <= 0x7f))) {
        *out_tgt = pc + 2U + (uintptr_t)(intptr_t)(int8_t)p[1];
        return 1;
    }
    if (max_len >= 5U && (p[0] == 0xe9 || p[0] == 0xe8)) {
        int32_t rel = fa_rscan_read_i32(p + 1);
        *out_tgt = pc + 5U + (uintptr_t)(intptr_t)rel;
        return 1;
    }
    if (max_len >= 6U && p[0] == 0x0f && p[1] >= 0x80 && p[1] <= 0x8f) {
        int32_t rel = fa_rscan_read_i32(p + 2);
        *out_tgt = pc + 6U + (uintptr_t)(intptr_t)rel;
        return 1;
    }
    return 0;
}

static int fa_rscan_interior_hit(uintptr_t tgt, uintptr_t start, size_t len) {
    return (tgt > start && tgt < start + len);
}

static int fa_decode_radar_scan(const uint8_t *code, size_t len, uintptr_t base,
                                uintptr_t get_chart_addr, uintptr_t bp_addr,
                                uintptr_t req_addr, FaRadarScanInfo *out) {
    if (!code || !out || len < 128U || !get_chart_addr || !bp_addr || !req_addr) {
        if (out) { out->valid = 0; out->fail_step = 1; }
        return 0;
    }
    memset(out, 0, sizeof(*out));
    out->upd_addr = base;
    out->upd_len  = len;

    // 1. Verify prologue: push %rbp; mov %rsp, %rbp; callee-saved pushes; sub $imm, %rsp
    size_t pos = 0;
    if (len < 16U || code[0] != 0x55 || code[1] != 0x48 || code[2] != 0x89 || code[3] != 0xe5) {
        out->fail_step = 2;
        return 0;
    }
    pos = 4;
    uint32_t npushes = 0;
    while (pos < len && npushes < 8U) {
        if (code[pos] == 0x41 && pos + 1U < len && code[pos + 1] >= 0x54 && code[pos + 1] <= 0x57) {
            pos += 2;
            npushes++;
        } else if (code[pos] >= 0x53 && code[pos] <= 0x57) {
            pos += 1;
            npushes++;
        } else {
            break;
        }
    }
    uint32_t sub_imm = 0;
    if (pos + 7U <= len && code[pos] == 0x48 && code[pos + 1] == 0x81 && code[pos + 2] == 0xec) {
        sub_imm = (uint32_t)fa_rscan_read_i32(code + pos + 3);
        pos += 7;
    } else if (pos + 4U <= len && code[pos] == 0x48 && code[pos + 1] == 0x83 && code[pos + 2] == 0xec) {
        sub_imm = (uint32_t)code[pos + 3];
        pos += 4;
    } else {
        out->fail_step = 3;
        return 0;
    }
    if (sub_imm > 65536U || ((16U + 8U * npushes + sub_imm) & 15U) != 0U) {
        out->fail_step = 4;
        return 0;
    }

    // 2. Scan for unique calls to getChartSafe and Chart::beingProcessed
    int n_get_chart = 0, n_bp = 0;
    size_t get_chart_off = 0, bp_off = 0;
    size_t prev_off = pos;
    uint32_t surf_idx_off = 0;
    int got_surf_idx = 0;
    while (pos < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || ins.len == 0) {
            // Stop scanning if we hit embedded data/padding after the main body
            break;
        }
        if (ins.len == 5U && code[pos] == 0xe8) {
            int32_t rel = fa_rscan_read_i32(code + pos + 1);
            uintptr_t tgt = base + pos + 5U + (uintptr_t)(intptr_t)rel;
            if (tgt == get_chart_addr) {
                n_get_chart++;
                get_chart_off = pos;
                // mov disp8(%rcx), %esi = 8b 71 disp8
                if (pos - prev_off == 3U && code[prev_off] == 0x8b && code[prev_off + 1] == 0x71) {
                    surf_idx_off = (uint32_t)code[prev_off + 2];
                    got_surf_idx = 1;
                }
            } else if (tgt == bp_addr) {
                n_bp++;
                bp_off = pos;
            }
        }
        prev_off = pos;
        pos += ins.len;
    }
    if (n_get_chart != 1 || n_bp != 1 || !got_surf_idx || bp_off <= get_chart_off) {
        out->fail_step = 5;
        return 0;
    }
    out->surf_idx_off = surf_idx_off;

    // 3. Locate hook_addr: js rel32 after getChartSafe, preceded by movq %xmm0, %r12 and mov %r14, radar_slot(%rbp)
    size_t scan = get_chart_off + 5U;
    size_t hook_off = 0;
    int got_radar_slot = 0;
    while (scan < bp_off) {
        // movq %xmm0, %r12: 66 49 0f 7e c4
        // mov %r14, disp32(%rbp): 4c 89 b5 disp32
        // js rel32: 0f 88 rel32
        if (scan + 18U <= bp_off &&
            code[scan] == 0x66 && code[scan + 1] == 0x49 && code[scan + 2] == 0x0f &&
            code[scan + 3] == 0x7e && code[scan + 4] == 0xc4 &&
            code[scan + 5] == 0x4c && code[scan + 6] == 0x89 && code[scan + 7] == 0xb5 &&
            code[scan + 12] == 0x0f && code[scan + 13] == 0x88) {
            out->radar_slot = fa_rscan_read_i32(code + scan + 8);
            got_radar_slot = 1;
            hook_off = scan + 18U;
            break;
        }
        X86Insn ins;
        if (!x86_decode_insn(code + scan, bp_off - scan, &ins) || ins.len == 0) {
            out->fail_step = 6;
            return 0;
        }
        scan += ins.len;
    }
    if (!got_radar_slot || hook_off + 8U > bp_off || out->radar_slot >= 0) {
        out->fail_step = 7;
        return 0;
    }

    // 4. Verify the 8 bytes at hook_addr:
    //    mov %r12, sel_slot(%rbp)   (4c 89 65 disp8)
    //    mov ent_pos_off(%r14), %r12d (45 8b 66 disp8)
    if (code[hook_off] != 0x4c || code[hook_off + 1] != 0x89 || code[hook_off + 2] != 0x65 ||
        code[hook_off + 4] != 0x45 || code[hook_off + 5] != 0x8b || code[hook_off + 6] != 0x66) {
        out->fail_step = 8;
        return 0;
    }
    out->sel_slot    = (int32_t)fa_rscan_read_i8(code + hook_off + 3);
    out->ent_pos_off = (uint32_t)code[hook_off + 7];
    if (out->sel_slot >= 0) {
        out->fail_step = 9;
        return 0;
    }
    out->hook_addr   = base + hook_off;
    out->hook_len    = 8;
    out->resume_addr = out->hook_addr + 8U;
    memcpy(out->hook_orig, code + hook_off, 8);

    // 5. Decode setup between hook_addr+8 and bp_off
    int got_sar_y = 0, got_sar_x = 0, got_surf = 0, got_mgs = 0;
    int got_w = 0, got_h = 0, got_req_beg = 0, got_req_end = 0;
    int got_xlo = 0, got_xhi = 0, got_chart_slot = 0, got_cols = 0;
    int got_radius_slot = 0, got_sel_exit = 0, got_miss_slot = 0;
    int32_t req_beg_slot = 0, req_end_slot = 0;

    pos = hook_off + 8U;
    while (pos < bp_off) {
        const uint8_t *p = code + pos;
        size_t rem = bp_off - pos;
        // mov ent_pos_off+4(%r14), %r14d: 45 8b 76 disp8
        if (rem >= 4U && p[0] == 0x45 && p[1] == 0x8b && p[2] == 0x76 &&
            p[3] == (uint8_t)(out->ent_pos_off + 4U)) {
            pos += 4; continue;
        }
        // sar $0xd, %r14d: 41 c1 fe 0d
        if (!got_sar_y && rem >= 4U && p[0] == 0x41 && p[1] == 0xc1 && p[2] == 0xfe && p[3] == 0x0d) {
            got_sar_y = 1; pos += 4; continue;
        }
        // sar $0xd, %r12d: 41 c1 fc 0d
        if (!got_sar_x && rem >= 4U && p[0] == 0x41 && p[1] == 0xc1 && p[2] == 0xfc && p[3] == 0x0d) {
            got_sar_x = 1; pos += 4; continue;
        }
        // mov disp8(%rax), %rax -> ent_surf_off (first)
        if (!got_surf && rem >= 4U && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x40) {
            out->ent_surf_off = (uint32_t)p[3];
            got_surf = 1; pos += 4; continue;
        }
        // mov disp32(%rax), %rax -> surf_mgs_off
        if (got_surf && !got_mgs && rem >= 7U && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x80) {
            out->surf_mgs_off = (uint32_t)fa_rscan_read_i32(p + 3);
            got_mgs = 1; pos += 7; continue;
        }
        // mov disp32(%rax), %r13d -> mgs_w_off: 44 8b a8 disp32
        if (got_mgs && !got_w && rem >= 7U && p[0] == 0x44 && p[1] == 0x8b && p[2] == 0xa8) {
            out->mgs_w_off = (uint32_t)fa_rscan_read_i32(p + 3);
            got_w = 1; pos += 7; continue;
        }
        // mov disp32(%rax), %eax -> mgs_h_off: 8b 80 disp32
        if (got_w && !got_h && rem >= 6U && p[0] == 0x8b && p[1] == 0x80) {
            out->mgs_h_off = (uint32_t)fa_rscan_read_i32(p + 2);
            got_h = 1; pos += 6; continue;
        }
        // mov disp8(%rdi), %rax; mov %rax, disp32(%rbp)
        if (!got_req_beg && rem >= 11U &&
            p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x47 &&
            p[4] == 0x48 && p[5] == 0x89 && p[6] == 0x85) {
            out->chart_req_beg_off = (uint32_t)p[3];
            req_beg_slot = fa_rscan_read_i32(p + 7);
            got_req_beg = 1; pos += 11; continue;
        }
        if (got_req_beg && !got_req_end && rem >= 11U &&
            p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x47 &&
            p[4] == 0x48 && p[5] == 0x89 && p[6] == 0x85) {
            out->chart_req_end_off = (uint32_t)p[3];
            req_end_slot = fa_rscan_read_i32(p + 7);
            got_req_end = 1; pos += 11; continue;
        }
        // movslq disp8(%rdi), %rax -> chart_xlo_off: 48 63 47 disp8
        if (got_req_end && !got_xlo && rem >= 4U && p[0] == 0x48 && p[1] == 0x63 && p[2] == 0x47) {
            out->chart_xlo_off = (uint32_t)p[3];
            got_xlo = 1; pos += 4; continue;
        }
        // mov disp8(%rdi), %eax -> chart_xhi_off: 8b 47 disp8
        if (got_xlo && !got_xhi && rem >= 3U && p[0] == 0x8b && p[1] == 0x47) {
            out->chart_xhi_off = (uint32_t)p[2];
            got_xhi = 1; pos += 3; continue;
        }
        // mov %rdi, chart_slot(%rbp): 48 89 bd disp32
        if (got_xhi && !got_chart_slot && rem >= 7U && p[0] == 0x48 && p[1] == 0x89 && p[2] == 0xbd) {
            out->chart_slot = fa_rscan_read_i32(p + 3);
            got_chart_slot = 1; pos += 7; continue;
        }
        // mov chart_cols_off(%rdi), %rax: 48 8b 47 disp8
        if (got_chart_slot && !got_cols && rem >= 4U && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x47) {
            out->chart_cols_off = (uint32_t)p[3];
            got_cols = 1; pos += 4; continue;
        }
        // cmp radius_slot(%rbp), %r15d; jg selected_exit: 44 3b bd disp32  0f 8f rel32
        if (got_cols && !got_sel_exit && rem >= 13U &&
            p[0] == 0x44 && p[1] == 0x3b && p[2] == 0xbd &&
            p[7] == 0x0f && p[8] == 0x8f) {
            out->radius_slot = fa_rscan_read_i32(p + 3);
            got_radius_slot = 1;
            int32_t rel = fa_rscan_read_i32(p + 9);
            out->selected_exit = base + pos + 13U + (uintptr_t)(intptr_t)rel;
            got_sel_exit = 1;
            pos += 13; continue;
        }
        // mov %rbx, miss_slot(%rbp): 48 89 5d disp8
        if (got_sel_exit && !got_miss_slot && rem >= 4U &&
            p[0] == 0x48 && p[1] == 0x89 && p[2] == 0x5d) {
            out->miss_slot = (int32_t)fa_rscan_read_i8(p + 3);
            got_miss_slot = 1; pos += 4; continue;
        }
        X86Insn ins;
        if (!x86_decode_insn(p, rem, &ins) || ins.len == 0) {
            out->fail_step = 10;
            return 0;
        }
        pos += ins.len;
    }

    if (!got_sar_y || !got_sar_x || !got_surf || !got_mgs || !got_w || !got_h ||
        !got_req_beg || !got_req_end || !got_xlo || !got_xhi || !got_chart_slot ||
        !got_cols || !got_radius_slot || !got_sel_exit || !got_miss_slot ||
        out->chart_slot >= 0 || out->miss_slot >= 0) {
        out->fail_step = 11;
        return 0;
    }

    // All scratch slots used by the stubs must be inside the allocated frame.
    int32_t slots[] = {out->chart_slot, out->radar_slot, out->sel_slot, out->miss_slot,
                       req_beg_slot, req_end_slot, out->radius_slot};
    int32_t saved = (int32_t)npushes * 8;
    for (size_t i = 0; i < sizeof(slots) / sizeof(slots[0]); ++i) {
        int32_t size = (i == 6) ? 4 : 8;
        if (slots[i] < -saved - (int32_t)sub_imm || slots[i] > -saved - size ||
            (slots[i] & (size - 1))) {
            out->fail_step = 11;
            return 0;
        }
        for (size_t j = 0; j < i; ++j) {
            if (slots[i] < slots[j] + 8 && slots[i] + size > slots[j]) {
                out->fail_step = 11;
                return 0;
            }
        }
    }
    if (out->ent_surf_off >= 128 || out->surf_idx_off >= 128 ||
        out->surf_mgs_off > 65536 || out->mgs_w_off > 65536 ||
        out->mgs_h_off != out->mgs_w_off + 4 || out->chart_cols_off >= 128 ||
        out->chart_xlo_off != out->chart_cols_off + 8 || out->chart_xhi_off != out->chart_xlo_off + 4 ||
        out->chart_req_end_off >= 128 || out->chart_req_end_off != out->chart_req_beg_off + 8) {
        out->fail_step = 11;
        return 0;
    }

    // Verify bp_call argument setup immediately before call bp_addr:
    // mov req_beg_slot(%rbp), %rdi (7B)
    // mov req_end_slot(%rbp), %rsi (7B)
    // mov %r12d, %edx (3B)
    // mov %r14d, %ecx (3B)
    if (bp_off < 20U ||
        code[bp_off - 20] != 0x48 || code[bp_off - 19] != 0x8b || code[bp_off - 18] != 0xbd ||
        fa_rscan_read_i32(code + bp_off - 17) != req_beg_slot ||
        code[bp_off - 13] != 0x48 || code[bp_off - 12] != 0x8b || code[bp_off - 11] != 0xb5 ||
        fa_rscan_read_i32(code + bp_off - 10) != req_end_slot ||
        code[bp_off - 6] != 0x44 || code[bp_off - 5] != 0x89 || code[bp_off - 4] != 0xe2 ||
        code[bp_off - 3] != 0x44 || code[bp_off - 2] != 0x89 || code[bp_off - 1] != 0xf1) {
        out->fail_step = 12;
        return 0;
    }

    // 6. Verify loop body after bp_call: col stride (shl $4), missing_exit, directions table
    int got_shl4 = 0, got_dirs = 0, got_cmovb = 0;
    uintptr_t miss_exit = 0;
    size_t body_end = (bp_off + 256U < len) ? (bp_off + 256U) : len;
    pos = bp_off + 5U;
    if (pos + 2U > body_end || code[pos] != 0x84 || code[pos + 1] != 0xc0) {
        out->fail_step = 13;
        return 0;
    }
    pos += 2;
    while (pos < body_end) {
        const uint8_t *p = code + pos;
        size_t rem = body_end - pos;
        if (rem >= 4U && p[0] == 0x48 && p[1] == 0xc1 && p[2] == 0xe1 && p[3] == 0x04) {
            got_shl4 = 1; pos += 4; continue;
        }
        // cmovb %rbx, %rsi: 48 0f 42 f3
        if (rem >= 4U && p[0] == 0x48 && p[1] == 0x0f && p[2] == 0x42 && p[3] == 0xf3) {
            got_cmovb = 1; pos += 4; continue;
        }
        // Missing-chunk branches: jl/jge/je rel32 or je rel8 -> must all agree
        if (rem >= 6U && p[0] == 0x0f && (p[1] == 0x8c || p[1] == 0x8d || p[1] == 0x84)) {
            uintptr_t tgt = base + pos + 6U + (uintptr_t)(intptr_t)fa_rscan_read_i32(p + 2);
            if (!miss_exit) miss_exit = tgt;
            else if (tgt != miss_exit) { out->fail_step = 14; return 0; }
            pos += 6; continue;
        }
        // lea rel32(%rip), %rdx: 48 8d 15 rel32
        if (!got_dirs && rem >= 7U && p[0] == 0x48 && p[1] == 0x8d && p[2] == 0x15) {
            uintptr_t daddr = base + pos + 7U + (uintptr_t)(intptr_t)fa_rscan_read_i32(p + 3);
            static const int32_t expected_dirs[8] = {1, 0, 0, 1, -1, 0, 0, -1};
            if (!fa_image_contains(fa_main_image(), daddr, sizeof(expected_dirs), PF_R) ||
                memcmp((const void *)daddr, expected_dirs, sizeof(expected_dirs)) != 0) {
                out->fail_step = 15;
                return 0;
            }
            got_dirs = 1;
            break;
        }
        X86Insn ins;
        if (!x86_decode_insn(p, rem, &ins) || ins.len == 0) {
            out->fail_step = 16;
            return 0;
        }
        pos += ins.len;
    }
    if (!got_shl4 || !got_cmovb || !got_dirs || !miss_exit ||
        miss_exit <= base || miss_exit + 19U > base + len) {
        out->fail_step = 17;
        return 0;
    }
    out->missing_exit = miss_exit;

    // 7. Verify missing_exit bytes:
    //    lea miss_slot(%rbp), %rsi (48 8d 75 disp8) [4B]
    //    mov %rdi, %rbx            (48 89 fb)       [3B]
    //    mov chart_slot(%rbp), %rdi (48 8b bd disp32) [7B]
    //    call req_addr             (e8 rel32)       [5B]
    size_t miss_off = (size_t)(out->missing_exit - base);
    const uint8_t *mp = code + miss_off;
    if (mp[0] != 0x48 || mp[1] != 0x8d || mp[2] != 0x75 ||
        (int32_t)fa_rscan_read_i8(mp + 3) != out->miss_slot ||
        mp[4] != 0x48 || mp[5] != 0x89 || mp[6] != 0xfb ||
        mp[7] != 0x48 || mp[8] != 0x8b || mp[9] != 0xbd ||
        fa_rscan_read_i32(mp + 10) != out->chart_slot ||
        mp[14] != 0xe8 ||
        (out->missing_exit + 19U + (uintptr_t)(intptr_t)fa_rscan_read_i32(mp + 15)) != req_addr) {
        out->fail_step = 18;
        return 0;
    }
    out->miss_len    = 7;
    out->miss_resume = out->missing_exit + 7U;
    memcpy(out->miss_orig, mp, 7);

    // 8. Verify selected_exit bytes:
    //    mov sel_slot(%rbp), %r12   (4c 8b 65 disp8) [4B]
    //    mov %r12, disp32(%rbp)     (4c 89 a5 disp32) [7B]
    if (out->selected_exit <= base || out->selected_exit + 44U > base + len) {
        out->fail_step = 19;
        return 0;
    }
    size_t sel_off = (size_t)(out->selected_exit - base);
    const uint8_t *sp = code + sel_off;
    if (sp[0] != 0x4c || sp[1] != 0x8b || sp[2] != 0x65 ||
        (int32_t)fa_rscan_read_i8(sp + 3) != out->sel_slot ||
        sp[4] != 0x4c || sp[5] != 0x89 || sp[6] != 0xa5) {
        out->fail_step = 20;
        return 0;
    }
    int got_sel_req = 0;
    for (size_t k = 11U; k + 12U <= 44U; k++) {
        if (sp[k] == 0x48 && sp[k + 1] == 0x8b && sp[k + 2] == 0xbd &&
            fa_rscan_read_i32(sp + k + 3) == out->chart_slot) {
            // Expect call req_addr within next 16B
            for (size_t j = k + 7U; j + 5U <= 44U; j++) {
                if (sp[j] == 0xe8 &&
                    (out->selected_exit + j + 5U + (uintptr_t)(intptr_t)fa_rscan_read_i32(sp + j + 1)) == req_addr) {
                    got_sel_req = 1;
                    break;
                }
            }
            break;
        }
    }
    if (!got_sel_req) {
        out->fail_step = 21;
        return 0;
    }
    out->sel_len    = 11;
    out->sel_resume = out->selected_exit + 11U;
    memcpy(out->sel_orig, sp, 11);

    // 9. Verify no relative branch targets the interior of any patched site
    pos = 0;
    while (pos < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || ins.len == 0) break;
        uintptr_t tgt = 0;
        if (fa_rscan_branch_target(code + pos, ins.len, base + pos, &tgt)) {
            if (fa_rscan_interior_hit(tgt, out->hook_addr, out->hook_len) ||
                fa_rscan_interior_hit(tgt, out->missing_exit, out->miss_len) ||
                fa_rscan_interior_hit(tgt, out->selected_exit, out->sel_len)) {
                out->fail_step = 22;
                return 0;
            }
        }
        pos += ins.len;
    }

    out->valid = 1;
    out->fail_step = 0;
    return 1;
}


// ============================================================================
// Startup Factorio Symbol Discovery
// ============================================================================

static void fa_factorio_discover(void) {
    memset(&fa_cbm, 0, sizeof(fa_cbm));
    memset(&fa_en, 0, sizeof(fa_en));
    memset(&fa_eol, 0, sizeof(fa_eol));
    memset(&fa_eol_syms, 0, sizeof(fa_eol_syms));
    memset(&fa_radar, 0, sizeof(fa_radar));
    memset(&fa_radar_scan, 0, sizeof(fa_radar_scan));
    if (!sym_table || sym_count == 0 || !sym_strtab) return;

    FaImage image = fa_main_image();
    const SymEntry *s_cbm = NULL, *s_claim = NULL;
    const SymEntry *s_fin = NULL;
    const SymEntry *s_goocb_cmp = NULL;
    const SymEntry *s_goocb_thn = NULL;
    const SymEntry *s_gd = NULL;
    const SymEntry *s_ud = NULL;
    const SymEntry *s_fm = NULL;
    const SymEntry *s_enm_upd = NULL;
    const SymEntry *s_eol = NULL;
    const SymEntry *s_radar_bp = NULL;
    const SymEntry *s_radar_upd = NULL;
    const SymEntry *s_get_chart = NULL;
    const SymEntry *s_chart_req = NULL;

    for (uint32_t i = 0; i < sym_count; i++) {
        const char *name = sym_name_at(sym_table[i].name_off);
        if (!name || sym_ends_with(name, ".cold")) continue;

        if (sym_table[i].end <= sym_table[i].start ||
            !fa_image_contains(image, exe_load_bias + sym_table[i].start,
                               sym_table[i].end - sym_table[i].start, PF_R | PF_X)) continue;
        if (!s_cbm && strcmp(name, "_ZN22ControlBehaviorManager6updateEj") == 0) {
            s_cbm = &sym_table[i];
        } else if (!s_claim && strcmp(name, "_ZN22ControlBehaviorManager6updateEv") == 0) {
            s_claim = &sym_table[i];
        } else if (!s_fin && strcmp(name, "_ZN20MultithreadingOutput6finishEm") == 0) {
            s_fin = &sym_table[i];
        } else if (!s_goocb_cmp && strcmp(name, "_ZN27GenericOnOffControlBehavior17computeOnOffStateE7MapTick") == 0) {
            s_goocb_cmp = &sym_table[i];
        } else if (!s_goocb_thn && strncmp(name, "_ZThn", 5) == 0 &&
                   strstr(name, "_N23InserterControlBehavior") != NULL &&
                   strstr(name, "MultithreadingOutput") != NULL) {
            s_goocb_thn = &sym_table[i];
        } else if (!s_gd && strcmp(name, "_ZN19ElectricSourceGroup9getDemandEv") == 0) {
            s_gd = &sym_table[i];
        } else if (!s_ud && strcmp(name, "_ZN19ElectricSourceGroup9useDemandEdR31ElectricNetworkStatisticsBuffer") == 0) {
            s_ud = &sym_table[i];
        } else if (!s_fm && strcmp(name, "_ZN7FlatMapI13IDWithQualityI2IDI15EntityPrototypetEEfSt4lessIvEE17private_subscriptERKS4_") == 0) {
            s_fm = &sym_table[i];
        } else if (!s_enm_upd && strcmp(name, "_ZN22ElectricNetworkManager6updateEj") == 0) {
            s_enm_upd = &sym_table[i];
        } else if (!s_eol && cfg_eol_opt &&
                   strncmp(name, "_ZN18EntityOrderHelpers15EntityOrderListIJ", 42) == 0 &&
                   strstr(name, "EE6updateERSt5array") != NULL) {
            s_eol = &sym_table[i];
        } else if (!s_radar_bp && strcmp(name, "_ZNK5Chart14beingProcessedERK13ChunkPosition") == 0) {
            s_radar_bp = &sym_table[i];
        } else if (!s_get_chart && strcmp(name, "_ZN9ForceData12getChartSafeE12SurfaceIndex") == 0) {
            s_get_chart = &sym_table[i];
        } else if (!s_chart_req && strcmp(name, "_ZN5Chart19requestToChartChunkERK13ChunkPositionNS_8PriorityE") == 0) {
            s_chart_req = &sym_table[i];
        } else if (!fa_eol_syms.inserter_upd && strcmp(name, "_ZN8Inserter6updateEv") == 0) {
            fa_eol_syms.inserter_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.crafting_upd && strcmp(name, "_ZN15CraftingMachine6updateEv") == 0) {
            fa_eol_syms.crafting_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!strcmp(name, "_ZN3Lab6updateEv")) {
            fa_eol_syms.lab_update = exe_load_bias + sym_table[i].start;
        } else if (!strcmp(name, "_ZN15CraftingMachine6updateEv.constprop.0")) {
            fa_eol_syms.crafting_clone = exe_load_bias + sym_table[i].start;
        } else if (!fa_eol_syms.lab_perf && strcmp(name, "_ZN3Lab15performResearchEv") == 0) {
            fa_eol_syms.lab_perf = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.ent_deact && strcmp(name, "_ZN15UpdatableEntity10deactivateER6Entity") == 0) {
            fa_eol_syms.ent_deact = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.asteroid_upd && strcmp(name, "_ZN8Asteroid6updateEv") == 0) {
            fa_eol_syms.asteroid_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.projectile_upd && strcmp(name, "_ZN10Projectile6updateEv") == 0) {
            fa_eol_syms.projectile_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.acoll_upd && strcmp(name, "_ZN17AsteroidCollector6updateEv") == 0) {
            fa_eol_syms.acoll_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.radar_upd && strcmp(name, "_ZN5Radar6updateEv") == 0) {
            fa_eol_syms.radar_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
            s_radar_upd = &sym_table[i];
        }
    }

    if (!s_cbm) s_cbm = s_claim;
    if (s_cbm && s_fin) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_cbm->start;
        size_t flen = (size_t)(s_cbm->end - s_cbm->start);
        uintptr_t fin_addr = exe_load_bias + (uintptr_t)s_fin->start;
        fa_cbm.addr     = addr;
        fa_cbm.func_len = flen;
        if (s_cbm == s_claim || !fa_decode_cbm_code((const uint8_t *)addr, flen, addr, fin_addr, &fa_cbm))
            (void)fa_decode_gcc_cbm((const uint8_t *)addr, flen, addr, fin_addr, s_cbm == s_claim, &fa_cbm);
        if (fa_cbm.valid && s_goocb_cmp && s_goocb_thn) {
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

    if ((cfg_en_opt || cfg_en_sparse || cfg_en_window) && s_gd && s_ud && s_fm) {
        uintptr_t gd_addr = exe_load_bias + (uintptr_t)s_gd->start;
        size_t    gd_len  = (size_t)(s_gd->end - s_gd->start);
        uintptr_t ud_addr = exe_load_bias + (uintptr_t)s_ud->start;
        size_t    ud_len  = (size_t)(s_ud->end - s_ud->start);
        uintptr_t fm_addr = exe_load_bias + (uintptr_t)s_fm->start;
        if (fa_decode_esg_getdemand((const uint8_t *)gd_addr, gd_len, gd_addr, &fa_en)) {
            fa_en.gd_addr = gd_addr;
            fa_en.gd_len  = gd_len;
            if (fa_decode_esg_usedemand((const uint8_t *)ud_addr, ud_len, ud_addr, fm_addr, &fa_en)) {
                fa_en.ud_addr = ud_addr;
                fa_en.ud_len  = ud_len;
            }
        }
        if (s_enm_upd && fa_en.gd_valid) {
            uintptr_t eaddr = exe_load_bias + (uintptr_t)s_enm_upd->start;
            size_t    elen  = (size_t)(s_enm_upd->end - s_enm_upd->start);
            if (elen >= 64U) {
                fa_en.enm_upd_addr  = eaddr;
                fa_en.enm_upd_len   = elen;
                fa_en.enm_upd_valid = 1;
                if (cfg_en_window) {
                    (void)fa_decode_enm_window((const uint8_t *)eaddr, elen, eaddr,
                                               fa_en.gd_addr, image, &fa_en);
                }
            }
        }
    }

    if (s_eol) {
        uintptr_t eaddr = exe_load_bias + (uintptr_t)s_eol->start;
        size_t    elen  = (size_t)(s_eol->end - s_eol->start);
        if (elen >= 64U) {
            fa_eol.addr     = eaddr;
            fa_eol.func_len = elen;
            fa_eol.valid    = 1;
        }
    }

    if ((cfg_radar_opt || cfg_radar_scan) && s_radar_bp) {
        uintptr_t raddr = exe_load_bias + (uintptr_t)s_radar_bp->start;
        size_t    rlen  = (size_t)(s_radar_bp->end - s_radar_bp->start);
        (void)fa_decode_chart_being_processed((const uint8_t *)raddr, rlen, raddr, &fa_radar);
    }

    if (cfg_radar_scan > 0 && s_radar_upd && s_get_chart && fa_radar.valid && s_chart_req) {
        uintptr_t uaddr  = exe_load_bias + (uintptr_t)s_radar_upd->start;
        size_t    ulen   = (size_t)(s_radar_upd->end - s_radar_upd->start);
        uintptr_t gaddr  = exe_load_bias + (uintptr_t)s_get_chart->start;
        uintptr_t bpaddr = exe_load_bias + (uintptr_t)s_radar_bp->start;
        uintptr_t rqaddr = exe_load_bias + (uintptr_t)s_chart_req->start;
        (void)fa_decode_radar_scan((const uint8_t *)uaddr, ulen, uaddr,
                                   gaddr, bpaddr, rqaddr, &fa_radar_scan);
    }
}

static void fa_discover_format_stats(char *buf, size_t cap) {
    if (cap == 0) return;
    if (!cfg_target_proc || (cfg_cb_opt == 0 && cfg_en_opt == 0 && cfg_en_sparse == 0 &&
                             cfg_en_window == 0 && cfg_eol_opt == 0 &&
                             cfg_radar_opt == 0 && cfg_radar_scan == 0)) {
        buf[0] = '\0';
        return;
    }
    int n = 0;
    if (cfg_cb_opt > 0) {
        if (!fa_cbm.valid) {
            n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] cbm:off\n");
        } else {
            n += snprintf(buf + n, cap - (size_t)n,
                          "[FA DISCOVER] cbm:beg=0x%x,end=0x%x,tk=0x%x,mt=0x%x/0x%x,atm=0x%x,vt=%u,goocb=%d(0x%x/0x%x)\n",
                          fa_cbm.begin_off, fa_cbm.end_off, fa_cbm.tick_off,
                          fa_cbm.mt_out_off, fa_cbm.mt_stride, fa_cbm.atomic_off,
                          fa_cbm.vt_idx, fa_cbm.goocb_valid ? fa_cbm.goocb_delta : 0,
                          fa_cbm.goocb_red_off, fa_cbm.goocb_grn_off);
        }
    }
    if (en_mapping_active && (size_t)n < cap) {
        n += snprintf(buf + n, cap - (size_t)n,
                      "[FA DISCOVER] en:layout=mapping,gd=1,ud=1,enm=0,win=%d\n",
                      en_window_active);
    } else if ((cfg_en_opt > 0 || cfg_en_sparse > 0 || cfg_en_window > 0) && (size_t)n < cap) {
        n += snprintf(buf + n, cap - (size_t)n,
                      "[FA DISCOVER] en:gd=%d,ud=%d,enm=%d\n",
                      fa_en.gd_valid, fa_en.ud_valid, fa_en.enm_upd_valid);
    }
    if (cfg_en_window > 0 && !en_mapping_active && (size_t)n < cap) {
        n += snprintf(buf + n, cap - (size_t)n,
                      "[FA DISCOVER] enw:win=%d,gd_m=0x%x,nc_m=0x%x\n",
                      fa_en.win_valid,
                      fa_en.prio_gd_mask, fa_en.prio_nocall_mask);
    }
    if (cfg_eol_opt > 0 && (size_t)n < cap) {
        n += snprintf(buf + n, cap - (size_t)n,
                      "[FA DISCOVER] eol:valid=%d,len=%zu,bridges=%d\n",
                      fa_eol.valid, fa_eol.func_len, eol_opt_count);
    }
    if (radar_vector_layout && (size_t)n < cap) {
        n += snprintf(buf + n, cap - (size_t)n,
                      "[FA DISCOVER] radar:layout=vector,len=%zu,key=%d,scan=%d\n",
                      fa_radar.func_len, radar_opt_active, radar_scan_active);
    } else if (cfg_radar_opt > 0 && (size_t)n < cap) {
        n += snprintf(buf + n, cap - (size_t)n,
                      "[FA DISCOVER] radar:valid=%d,len=%zu,tbl=0x%lx\n",
                      fa_radar.valid, fa_radar.func_len, (unsigned long)fa_radar.table_addr);
    }
    if (cfg_radar_scan > 0 && !radar_vector_layout && (size_t)n < cap) {
        n += snprintf(buf + n, cap - (size_t)n,
                      "[FA DISCOVER] rscan:valid=%d,fail=%u,len=%zu\n",
                      fa_radar_scan.valid, (unsigned)fa_radar_scan.fail_step, fa_radar_scan.upd_len);
    }
    if ((size_t)n >= cap) buf[cap - 1U] = '\0';
}
