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
    fa_hook_expect(target_addr, 14U, FA_HOOK_ENTRY);
    size_t max_p = (func_len > 0 && func_len < 64U) ? func_len : 64U;
    uint8_t *target = (uint8_t *)target_addr;
    size_t n = fa_decode_prologue_len(target, max_p);
    if (n < 14U || n > 32U) return fa_hook_fail(target_addr, "unknown code at the function entry");
    if (fa_prologue_has_internal_target(target, n, func_len)) {
        return fa_hook_fail(target_addr, "a jump leads into the function entry");
    }

    uintptr_t pg = target_addr & ~4095ULL;
    size_t mlen = ((target_addr + n) > pg + 4096ULL) ? 8192ULL : 4096ULL;
    if (!fa_hook_unprotect(target_addr, (void *)pg, mlen, PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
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

// The replacement only runs the updates and finish. Refuse a function with any
// other call, jump or memory access, its work would be lost without a notice.
static int fa_cbm_has_other_work(const uint8_t *code, size_t len, uintptr_t base_addr,
                                 uintptr_t finish_addr, const FaCbmInfo *cbm) {
    uint32_t manager = 1U << 7; // registers that hold the manager, first %rdi
    uint32_t frame   = 1U << 4; // %rsp and later %rbp

    size_t pos = 0;
    while (pos < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) return 1;
        pos += ins.len;
        if (ins.is_ret) continue;
        int op  = (ins.op_class == 1) ? ins.op : -1;
        int w64 = (ins.rex & 8U) != 0;
        int32_t disp = ins.has_disp ? ins.disp : 0;

        if (ins.is_branch && ins.has_imm) {
            size_t target = pos + (size_t)ins.imm;
            if ((op == 0xe8 || target >= len) && base_addr + target != finish_addr) return 1;
            continue;
        }
        // String instructions and absolute addresses have no ModRM
        if (op >= 0xa0 && op <= 0xaf && op != 0xa8 && op != 0xa9) return 1;
        // A null check of the behavior
        if (op == 0x85 && ins.mod == 3 && ins.rm == 7) return 1;

        if (op == 0xff && (ins.reg & 7U) >= 2U && (ins.reg & 7U) <= 5U) {
            if ((ins.reg & 7U) != 2U || ins.mod == 3 || ins.mem_base != 0 ||
                disp != (int32_t)cbm->vt_idx * 8) return 1;
        } else if (ins.has_modrm && ins.mod != 3 && op != 0x8d &&
                   !(ins.op_class == 2 && ins.op == 0x1f) &&
                   !(ins.mem_base >= 0 && ((frame >> ins.mem_base) & 1U))) {
            uint32_t off = (uint32_t)disp;
            int field = w64 && (op == 0x8b || op == 0x03 || op == 0x2b) &&
                        ins.mem_base >= 0 && ((manager >> ins.mem_base) & 1U) &&
                        (off == cbm->begin_off || off == cbm->end_off ||
                         off == cbm->tick_off || off == cbm->mt_out_off);
            int behavior = w64 && op == 0x8b && ins.reg == 7 && ins.sib_scale == 8 && disp == 0;
            int vtable   = w64 && op == 0x8b && ins.reg == 0 && ins.mem_base == 7 && disp == 0;
            int claim    = w64 && ins.op_class == 2 && ins.op == 0xc1 && ins.has_lock &&
                           off == cbm->atomic_off;
            if (!field && !behavior && !vtable && !claim) return 1;
        }

        if (op == 0x89 && ins.mod == 3 && w64) {
            if (ins.reg == 4 && ins.rm == 5) frame |= 1U << 5;
            if (ins.reg == 7 && ((manager >> 7) & 1U)) {
                manager |= 1U << ins.rm;
                continue;
            }
        }
        // Code after an epilogue still has the registers from before it
        int dst = x86_written_gpr(&ins);
        if (dst >= 0 && !(op >= 0x58 && op <= 0x5f)) manager &= ~(1U << dst);
    }
    return 0;
}

static int fa_decode_cbm_code(const uint8_t *code, size_t len, uintptr_t base_addr,
                              uintptr_t finish_addr, FaCbmInfo *out) {
    if (!code || len < 64U || len > 4096U || !out) return 0;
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
        (finish_addr == 0 || saw_finish) &&
        !fa_cbm_has_other_work(code, len, base_addr, finish_addr, out)) {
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

static uint8_t fa_cb_ins_map_setcc(uint8_t op2) {
    switch (op2) {
    case 0x9f: return CB_CMP_GT;
    case 0x9c: return CB_CMP_LT;
    case 0x94: return CB_CMP_EQ;
    case 0x9d: return CB_CMP_GE;
    case 0x9e: return CB_CMP_LE;
    case 0x95: return CB_CMP_NE;
    default:   return CB_CMP_NONE;
    }
}

static int fa_decode_cb_ins(uintptr_t thn_addr, uintptr_t upd_addr, size_t upd_len,
                            uintptr_t cmp_addr, size_t cmp_len,
                            uintptr_t fulf_addr, size_t fulf_len,
                            uintptr_t getval_addr, size_t getval_len,
                            uintptr_t ztv_addr, size_t ztv_size,
                            FaCbmInfo *out) {
    if (!out || !out->valid || !out->goocb_valid) return 0;
    if (out->goocb_delta != -512 || out->goocb_red_off != 0xb8U ||
        out->goocb_grn_off != 0x140U || out->goocb_state_off != 0x1d8U) {
        return 0;
    }
    if (!thn_addr || !upd_addr || upd_len < 128U ||
        !cmp_addr || cmp_len < 128U ||
        !fulf_addr || fulf_len < 128U ||
        !getval_addr || getval_len < 128U ||
        !ztv_addr || ztv_size < 32U) {
        return 0;
    }

    uintptr_t target = 0;
    int32_t delta = cb_decode_thunk((const uint8_t *)thn_addr, &target);
    if (delta != -512 || target != upd_addr) return 0;

    // Locate the unique secondary vtable address point for offset -512 whose
    // slot [out->vt_idx] equals thn_addr.
    uintptr_t found_vt = 0;
    size_t slot_off = (size_t)out->vt_idx * 8U;
    int matches = 0;
    for (size_t k = 16U; k + slot_off + 8U <= ztv_size; k += 8U) {
        int64_t off_to_top = 0;
        uintptr_t slot_fn = 0;
        memcpy(&off_to_top, (const void *)(ztv_addr + k - 16U), 8);
        memcpy(&slot_fn, (const void *)(ztv_addr + k + slot_off), 8);
        if (off_to_top == -512 && slot_fn == thn_addr) {
            found_vt = ztv_addr + k;
            matches++;
        }
    }
    if (matches != 1 || !found_vt) return 0;

    // 1. Verify GenericOnOffControlBehavior::computeOnOffState
    {
        const uint8_t *code = (const uint8_t *)cmp_addr;
        int got_11 = 0, got_1b8 = 0, got_1f8 = 0, got_29 = 0, got_2a = 0;
        int got_net28 = 0, got_160 = 0, got_lea20 = 0, got_lea1bc = 0;
        int got_call = 0, got_1d8w = 0, got_1d9w = 0, got_1d9c = 0;
        uint32_t wire_mask = 0;
        for (size_t pos = 0; pos < cmp_len; ) {
            X86Insn ins;
            if (!x86_decode_insn(code + pos, cmp_len - pos, &ins) || ins.len == 0) {
                pos++;
                continue;
            }
            if (ins.op_class == 1 && ins.op == 0x80 && (ins.reg & 7U) == 7U &&
                ins.mem_base == 7 && ins.has_disp && ins.has_imm) {
                if (ins.disp == 0x11 && ins.imm == 1) got_11 = 1;
                else if (ins.disp == 0x1b8 && ins.imm == 1) got_1b8 = 1;
                else if (ins.disp == 0x29 && ins.imm == 1) got_29 = 1;
                else if (ins.disp == 0x2a && ins.imm == 1) got_2a = 1;
                else if (ins.disp == 0x1d9 && ins.imm == 0) got_1d9c = 1;
            } else if (ins.op_class == 1 && ins.op == 0x80 && (ins.reg & 7U) == 7U &&
                       ins.mem_base == 0 && ins.has_disp && ins.disp == 0x28 &&
                       ins.has_imm && ins.imm == 0) {
                got_net28++;
            } else if (ins.op_class == 1 && (ins.rex & 8U) &&
                       (ins.op == 0x8b || ins.op == 0x33) && ins.mem_base == 7 && ins.has_disp) {
                if (ins.disp == 0x98)  wire_mask |= 1U;
                else if (ins.disp == 0xa0)  wire_mask |= 2U;
                else if (ins.disp == 0x120) wire_mask |= 4U;
                else if (ins.disp == 0x128) wire_mask |= 8U;
                else if (ins.op == 0x8b && ins.reg == 0 && ins.disp == 0x160) got_160 = 1;
            } else if (ins.op_class == 2 && ins.op == 0xb6 && ins.mem_base == 7 &&
                       ins.has_disp && ins.disp == 0x1f8) {
                got_1f8 = 1;
            } else if (ins.op_class == 1 && ins.op == 0x8d && (ins.rex & 8U) &&
                       ins.mem_base == 7 && ins.has_disp) {
                if (ins.reg == 6 && ins.disp == 0x20) got_lea20 = 1;
                else if (ins.reg == 0 && ins.disp == 0x1bc) got_lea1bc = 1;
            } else if (ins.op_class == 1 && ins.op == 0xe8 && ins.has_imm) {
                uintptr_t tgt = cmp_addr + pos + ins.len + (uintptr_t)(intptr_t)(int32_t)ins.imm;
                if (tgt == fulf_addr) got_call = 1;
            } else if (ins.op_class == 1 && ins.op == 0x88 && ins.reg == 0 &&
                       ins.has_disp && ins.disp == 0x1d8) {
                got_1d8w = 1;
            } else if (ins.op_class == 1 && ins.op == 0xc6 && (ins.reg & 7U) == 0U &&
                       ins.has_disp && ins.disp == 0x1d9 && ins.has_imm && ins.imm == 0) {
                got_1d9w = 1;
            }
            pos += ins.len;
        }
        if (!got_11 || !got_1b8 || wire_mask != 0x0fU || !got_1f8 ||
            !got_29 || !got_2a || got_net28 < 2 || !got_160 ||
            !got_lea20 || !got_lea1bc || !got_call ||
            !got_1d8w || !got_1d9w || !got_1d9c) {
            return 0;
        }
    }

    // 2. Verify InserterControlBehavior::update
    {
        const uint8_t *code = (const uint8_t *)upd_addr;
        int got_call = 0, got_1f9 = 0, got_20e = 0, got_20c = 0, got_20d = 0, got_228 = 0;
        int got_29 = 0, got_2a = 0, got_160 = 0;
        int got_22c = 0, got_getval_call = 0, got_ent8 = 0, got_ent219 = 0;
        uint32_t out_mask = 0;
        for (size_t pos = 0; pos < upd_len; ) {
            X86Insn ins;
            if (!x86_decode_insn(code + pos, upd_len - pos, &ins) || ins.len == 0) {
                pos++;
                continue;
            }
            if (ins.op_class == 1 && ins.op == 0xe8 && ins.has_imm) {
                uintptr_t tgt = upd_addr + pos + ins.len + (uintptr_t)(intptr_t)(int32_t)ins.imm;
                if (tgt == cmp_addr) got_call = 1;
                else if (tgt == getval_addr) got_getval_call = 1;
            } else if (ins.op_class == 1 && ins.op == 0x38 && ins.reg == 0 &&
                       ins.mem_base == 14 && ins.has_disp && ins.disp == 0x1f9) {
                got_1f9 = 1;
            } else if (ins.op_class == 1 && ins.op == 0x38 && ins.reg == 0 &&
                       ins.mem_base == 1 && ins.has_disp && ins.disp == 0x219) {
                got_ent219 = 1;
            } else if (ins.op_class == 1 && ins.op == 0x80 && (ins.reg & 7U) == 7U &&
                       ins.mem_base == 14 && ins.has_disp && ins.has_imm) {
                if (ins.disp == 0x20e && ins.imm == 1) got_20e = 1;
                else if (ins.disp == 0x20c && ins.imm == 0) got_20c = 1;
                else if (ins.disp == 0x20d && ins.imm == 1) got_20d = 1;
                else if (ins.disp == 0x228 && ins.imm == 1) got_228 = 1;
                else if (ins.disp == 0x29 && ins.imm == 1) got_29 = 1;
                else if (ins.disp == 0x2a && ins.imm == 1) got_2a = 1;
            } else if (ins.op_class == 1 && (ins.rex & 8U) && ins.op == 0x8b &&
                       ins.mem_base == 14 && ins.has_disp) {
                if (ins.disp == 0x148) out_mask |= 1U;
                else if (ins.disp == 0x150) out_mask |= 2U;
                else if (ins.disp == 0x210) out_mask |= 4U;
                else if (ins.disp == 0x218) out_mask |= 8U;
                else if (ins.reg == 0 && ins.disp == 0x160) got_160 = 1;
                else if (ins.reg == 0 && ins.disp == 0x22c) got_22c = 1;
                else if (ins.reg == 1 && ins.disp == 0x8) got_ent8 = 1;
            }
            pos += ins.len;
        }
        if (!got_call || !got_1f9 || !got_20e || !got_20c || !got_20d || !got_228 ||
            out_mask != 0x0fU || !got_29 || !got_2a || !got_160 ||
            !got_22c || !got_getval_call || !got_ent8 || !got_ent219) {
            return 0;
        }
    }

    // 3. Verify CircuitCondition::fulfilled and decode comparator jump table
    uint8_t cmp_map[6] = {0, 0, 0, 0, 0, 0};
    {
        const uint8_t *code = (const uint8_t *)fulf_addr;
        int got_mask16 = 0, got_rhs_sel = 0, got_rhs_const = 0;
        int got_kind_mask = 0, got_kind_cmp = 0, got_getval = 0;
        int got_cmp_load = 0, got_cmp5 = 0;
        uintptr_t tbl_addr = 0;
        for (size_t pos = 0; pos < fulf_len; ) {
            X86Insn ins;
            if (!x86_decode_insn(code + pos, fulf_len - pos, &ins) || ins.len == 0) {
                pos++;
                continue;
            }
            if (ins.op_class == 1 && ins.op == 0x81 && (ins.reg & 7U) == 4U &&
                ins.mod == 3 && ins.has_imm) {
                if ((uint32_t)ins.imm == 0xffffU) got_mask16 = 1;
                else if ((uint32_t)ins.imm == 0xff0000U) got_kind_mask = 1;
            } else if (ins.op_class == 1 && ins.op == 0x81 && (ins.reg & 7U) == 7U &&
                       ins.mod == 3 && ins.has_imm && (uint32_t)ins.imm == 0x20000U) {
                got_kind_cmp = 1;
            } else if (ins.op_class == 1 && ins.op == 0x80 && (ins.reg & 7U) == 7U &&
                       ins.mem_base == 14 && ins.has_disp && ins.disp == 0xc &&
                       ins.has_imm && ins.imm == 0) {
                got_rhs_sel = 1;
            } else if (ins.op_class == 1 && ins.op == 0x8b && ins.reg == 3 &&
                       ins.mem_base == 14 && ins.has_disp && ins.disp == 0x10) {
                got_rhs_const = 1;
            } else if (ins.op_class == 1 && ins.op == 0xe8 && ins.has_imm) {
                uintptr_t tgt = fulf_addr + pos + ins.len + (uintptr_t)(intptr_t)(int32_t)ins.imm;
                if (tgt == getval_addr) got_getval = 1;
            } else if (ins.op_class == 2 && ins.op == 0xb6 && ins.mem_base == 14 &&
                       ins.has_disp && ins.disp == 0x8) {
                got_cmp_load = 1;
            } else if (got_cmp_load && ins.op_class == 1 && ins.op == 0x83 &&
                       (ins.reg & 7U) == 7U && ins.mod == 3 && ins.rm == 1 &&
                       ins.has_imm && ins.imm == 5) {
                got_cmp5 = 1;
            } else if (got_cmp5 && !tbl_addr && ins.op_class == 1 && ins.op == 0x8d &&
                       ins.is_rip_rel && ins.reg == 2 && ins.has_disp) {
                tbl_addr = fulf_addr + pos + ins.len + (uintptr_t)(intptr_t)ins.disp;
            }
            pos += ins.len;
        }
        if (!got_mask16 || !got_rhs_sel || !got_rhs_const ||
            !got_kind_mask || !got_kind_cmp || !got_getval ||
            !got_cmp_load || !got_cmp5 || !tbl_addr) {
            return 0;
        }
        for (int i = 0; i < 6; i++) {
            int32_t rel = 0;
            memcpy(&rel, (const void *)(tbl_addr + (size_t)i * 4U), 4);
            uintptr_t tgt = tbl_addr + (uintptr_t)(intptr_t)rel;
            if (tgt < fulf_addr || tgt + 5U > fulf_addr + fulf_len) return 0;
            const uint8_t *arm = (const uint8_t *)tgt;
            if (arm[0] != 0x39 || arm[1] != 0xd8 || arm[2] != 0x0f || arm[4] != 0xc0) return 0;
            uint8_t op = fa_cb_ins_map_setcc(arm[3]);
            if (op == CB_CMP_NONE) return 0;
            cmp_map[i] = op;
        }
        if (cmp_map[0] != CB_CMP_GT) return 0;
    }

    // 4. Verify CircuitConnector::getValue
    {
        const uint8_t *code = (const uint8_t *)getval_addr;
        int got_grn_net = 0, got_grn_en = 0, got_red_net = 0, got_red_en = 0;
        int got_vec_beg = 0, got_vec_end = 0, got_sar3 = 0, got_cmp10 = 0;
        int got_key_cmp = 0, got_val_load = 0, got_add_sum = 0;
        for (size_t pos = 0; pos < getval_len; ) {
            X86Insn ins;
            if (!x86_decode_insn(code + pos, getval_len - pos, &ins) || ins.len == 0) {
                pos++;
                continue;
            }
            if (ins.op_class == 1 && (ins.rex & 8U) && ins.op == 0x8b &&
                ins.mem_base == 7 && ins.has_disp) {
                if (ins.disp == 0x120) got_grn_net = 1;
                else if (ins.disp == 0x98) got_red_net = 1;
            } else if (ins.op_class == 1 && ins.op == 0x80 && (ins.reg & 7U) == 7U &&
                       ins.mem_base == 7 && ins.has_disp && ins.has_imm && ins.imm == 0) {
                if (ins.disp == 0xa) got_grn_en = 1;
                else if (ins.disp == 0x9) got_red_en = 1;
            } else if (ins.op_class == 1 && (ins.rex & 8U) && ins.op == 0x8b &&
                       ins.has_disp && (ins.disp == 0x10 || ins.disp == 0x18)) {
                if (ins.disp == 0x10) got_vec_beg = 1;
                else got_vec_end = 1;
            } else if (ins.op_class == 1 && (ins.rex & 8U) && ins.op == 0xc1 &&
                       (ins.reg & 7U) == 7U && ins.mod == 3 && ins.has_imm && ins.imm == 3) {
                got_sar3 = 1;
            } else if (ins.op_class == 1 && (ins.rex & 8U) && ins.op == 0x83 &&
                       (ins.reg & 7U) == 7U && ins.mod == 3 && ins.has_imm && ins.imm == 10) {
                got_cmp10 = 1;
            } else if (ins.op_class == 1 && ins.op == 0x39 && ins.reg == 6 &&
                       ins.mem_base == 2 && !ins.has_disp) {
                got_key_cmp = 1;
            } else if (ins.op_class == 1 && ins.op == 0x8b && ins.reg == 0 &&
                       ins.mem_base == 2 && ins.has_disp && ins.disp == 4) {
                got_val_load = 1;
            } else if (ins.op_class == 1 && ins.op == 0x01 && ins.mod == 3 &&
                       ins.reg == 7 && ins.rm == 0) {
                got_add_sum = 1;
            }
            pos += ins.len;
        }
        if (!got_grn_net || !got_grn_en || !got_red_net || !got_red_en ||
            !got_vec_beg || !got_vec_end || !got_sar3 || !got_cmp10 ||
            !got_key_cmp || !got_val_load || !got_add_sum) {
            return 0;
        }
    }

    out->ins_vtable   = found_vt;
    out->ins_upd_addr = upd_addr;
    out->ins_delta    = delta;
    memcpy(out->ins_cmp_op, cmp_map, sizeof(cmp_map));
    out->ins_valid    = 1;
    return 1;
}

static int fa_decode_cb_prepare(const uint8_t *code, size_t len, const FaCbmInfo *cbm) {
    if (!code || len < 16U || !cbm || !cbm->valid) return 0;
    int got_tick = 0, got_xchg = 0;
    for (size_t pos = 0; pos < len; ) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || ins.len == 0) {
            pos++;
            continue;
        }
        if (ins.op_class == 1 && (ins.rex & 8U) && ins.op == 0x89 &&
            ins.reg == 6 && ins.mem_base == 7 && ins.has_disp &&
            (uint32_t)ins.disp == cbm->tick_off) {
            got_tick = 1;
        } else if (ins.op_class == 1 && (ins.rex & 8U) && ins.op == 0x87 &&
                   ins.reg == 0 && ins.mem_base == 7 && ins.has_disp &&
                   (uint32_t)ins.disp == cbm->atomic_off) {
            got_xchg = 1;
        }
        pos += ins.len;
    }
    return got_tick && got_xchg;
}

// Functions which change what a quiet behavior would do on its next visit. They are
// selected by name, because a hand-written list of setters was incomplete: a missed
// setter means that an edit is ignored while the circuit is quiet.
// The game's own GameNotifications::queue sees most edits, but it belongs to the
// GameView and does not run on a server without a GUI.
static const char *const fa_cb_skip_exact[] = {
    "_ZN22ControlBehaviorManager14registerActiveEP24UpdatableControlBehavior",
    "_ZN22ControlBehaviorManager4loadER15MapDeserialiser",
    "_ZN16CircuitConnector25onNetworkConnectionChangeEb",
    "_ZN14CircuitNetwork12registerNodeERK20CircuitWireConnector",
    "_ZN14CircuitNetwork14unregisterNodeERK20CircuitWireConnector",
    "_ZN21CircuitNetworkManager19removeEmptyNetworksEv",
    "_ZN10Combinator23setElectricEnergySourceEP20ElectricEnergySource",
    "_ZN10Combinator9setFrozenEb",
    "_ZN12DisplayPanel7setTextERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE",
    "_ZN12DisplayPanel24applyBlueprintParametersERK26BlueprintParametersApplier",
    "_ZN9LuaEntity24luaWriteDisplayPanelTextEP9lua_State",
    "_ZN9LuaEntity24luaWriteDisplayPanelIconEP9lua_State",
};
#define FA_CB_SKIP_N_EXACT (sizeof(fa_cb_skip_exact) / sizeof(fa_cb_skip_exact[0]))

static const char *const fa_cb_skip_owners[] = {
    "Base", "Updatable", "GenericOnOff", "Combinator", "DeciderCombinator",
    "ArithmeticCombinator", "Inserter", "AssemblingMachine", "AgriculturalTower",
    "TransportBelt", "Furnace", "AsteroidCollector", "Lamp", "MiningDrill",
    "DisplayPanel", "LogisticContainer", "",
};
#define FA_CB_SKIP_N_OWNERS (sizeof(fa_cb_skip_owners) / sizeof(fa_cb_skip_owners[0]))

static const char *const fa_cb_skip_methods[] = {
    "set", "copySettings", "load", "apply", "update", "reInit", "checkActivate",
    "onParametersChanged", "onDeconstruction", "onForceChanged", "onChangePosition",
    "onNetworkChange", "onDestroy", "onStorageContentSorted",
};
static const char *const fa_cb_skip_lua_methods[] = {
    "luaWrite", "luaSet", "luaAdd", "luaRemove", "luaMove",
};
static const char *const fa_cb_skip_actions[] = {
    "setCircuitCondition", "setCircuitModeOfOperation", "setSignal", "setBehaviorMode",
    "setControlBehavior", "switchConnectToLogisticNetwork", "editDisplayPanel",
    "changeArithmeticCombinator", "dragDeciderCombinator", "addDeciderCombinator",
    "modifyDeciderCombinator", "removeDeciderCombinator",
};

// Reads one <length><identifier> of a mangled name
static const char *fa_mangled_ident(const char *p, const char **id, size_t *len) {
    size_t n = 0;
    if (*p < '1' || *p > '9') return NULL;
    while (*p >= '0' && *p <= '9' && n < 4096U) n = n * 10U + (size_t)(*p++ - '0');
    if (strnlen(p, n) < n) return NULL;
    *id = p;
    *len = n;
    return p + n;
}

static int fa_cb_skip_has_prefix(const char *id, size_t len, const char *const *list, size_t n) {
    for (size_t i = 0; i < n; i++) {
        size_t l = strlen(list[i]);
        if (len >= l && memcmp(id, list[i], l) == 0) return 1;
    }
    return 0;
}

static int fa_cb_skip_owner(const char *id, size_t len) {
    static const char suffix[] = "ControlBehavior", wired[] = "ControlBehaviorWithCircuitConnector";
    const size_t sl = sizeof(suffix) - 1U;
    if (len == sizeof(wired) - 1U && memcmp(id, wired, len) == 0) return 1;
    if (len < sl || memcmp(id + len - sl, suffix, sl) != 0) return 0;
    for (size_t i = 0; i < FA_CB_SKIP_N_OWNERS; i++) {
        if (strlen(fa_cb_skip_owners[i]) == len - sl && memcmp(id, fa_cb_skip_owners[i], len - sl) == 0) return 1;
    }
    return 0;
}

// Returns 0 or the kind of the function: 1 exact, 2 member, 3 Lua, 4 player action
static int fa_cb_skip_is_setter(const char *name) {
#define FA_CB_IN(list) fa_cb_skip_has_prefix(method, ml, list, sizeof(list) / sizeof((list)[0]))
    const char *cls, *method, *p = name;
    size_t cl, ml;
    if (strncmp(p, "_ZThn", 5) == 0) {
        p += 5;
        while (*p >= '0' && *p <= '9') p++;
        if (strncmp(p, "_N", 2) != 0) return 0;
        p += 2;
    } else if (strncmp(p, "_ZN", 3) == 0) {
        p += 3;
    } else {
        return 0;
    }
    p = fa_mangled_ident(p, &cls, &cl);
    if (p) p = fa_mangled_ident(p, &method, &ml);
    if (!p || *p != 'E' || sym_ends_with(name, ".cold")) return 0;
    for (size_t i = 0; i < FA_CB_SKIP_N_EXACT; i++) {
        if (strcmp(name, fa_cb_skip_exact[i]) == 0) return 1;
    }
    // The visit itself is not a change
    if (ml == 6U && memcmp(method, "update", 6) == 0) return 0;
    if (fa_cb_skip_owner(cls, cl)) return FA_CB_IN(fa_cb_skip_methods) ? 2 : 0;
    if (cl > 3U && memcmp(cls, "Lua", 3) == 0 && fa_cb_skip_owner(cls + 3, cl - 3U)) {
        return FA_CB_IN(fa_cb_skip_lua_methods) ? 3 : 0;
    }
    if (cl == 18U && memcmp(cls, "InputActionHandler", 18) == 0) return FA_CB_IN(fa_cb_skip_actions) ? 4 : 0;
    return 0;
#undef FA_CB_IN
}

static const SymEntry *fa_sym_find_exact(const char *name) {
    for (uint32_t i = 0; i < sym_count; i++) {
        if (strcmp(sym_name_at(sym_table[i].name_off), name) == 0) {
            return &sym_table[i];
        }
    }
    return NULL;
}

static uint64_t fa_code_fingerprint(const uint8_t *p, size_t n) {
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * UINT64_C(1099511628211);
    return h;
}

static uintptr_t fa_symbol_at_size(const char *name, size_t length) {
    const SymEntry *sym = fa_sym_find_exact(name);
    if (!sym || sym->end - sym->start != length) return 0;
    return exe_load_bias + sym->start;
}

static int fa_call_matches(const uint8_t *p, uintptr_t target) {
    int32_t disp;
    memcpy(&disp, p + 1, 4);
    return p[0] == 0xe8 && (uintptr_t)(p + 5) + (intptr_t)disp == target;
}

static uintptr_t fa_find_sec_vtable(uintptr_t ztv_addr, size_t ztv_size,
                                    int64_t expected_delta, uintptr_t expected_thn,
                                    uint32_t vt_idx) {
    if (!ztv_addr || ztv_size < 32U || !expected_thn) return 0;
    uintptr_t found_vt = 0;
    size_t slot_off = (size_t)vt_idx * 8U;
    int matches = 0;
    for (size_t k = 16U; k + slot_off + 8U <= ztv_size; k += 8U) {
        int64_t off_to_top = 0;
        uintptr_t slot_fn = 0;
        memcpy(&off_to_top, (const void *)(ztv_addr + k - 16U), 8);
        memcpy(&slot_fn, (const void *)(ztv_addr + k + slot_off), 8);
        if (off_to_top == expected_delta && slot_fn == expected_thn) {
            found_vt = ztv_addr + k;
            matches++;
        }
    }
    return (matches == 1) ? found_vt : 0;
}

static int fa_decode_es_extract(void) {
    if (!fa_cb_skip.elec_es_vtable || !fa_cb_skip.void_es_vtable) return 0;
    const SymEntry *s_el = fa_sym_find_exact("_ZN20ElectricEnergySource24extractEnergyIfAvailableEd");
    const SymEntry *s_vd = fa_sym_find_exact("_ZN16VoidEnergySource24extractEnergyIfAvailableEd");
    if (!s_el || !s_vd || s_el->end <= s_el->start || s_vd->end <= s_vd->start) return 0;
    size_t el_len = (size_t)(s_el->end - s_el->start);
    size_t vd_len = (size_t)(s_vd->end - s_vd->start);
    if (el_len > 64U || vd_len > 16U) return 0;

    const uint8_t *el = (const uint8_t *)(exe_load_bias + (uintptr_t)s_el->start);
    const uint8_t *vd = (const uint8_t *)(exe_load_bias + (uintptr_t)s_vd->start);

    // ElectricEnergySource::extractEnergyIfAvailable: no calls, touches disp 0x20
    int got_20 = 0;
    for (size_t pos = 0; pos < el_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(el + pos, el_len - pos, &ins) || ins.len == 0) { pos++; continue; }
        if (ins.op_class == 1 && (ins.op == 0xe8 || ins.op == 0xe9)) return 0;
        if (ins.has_disp && ins.disp == 0x20) got_20 = 1;
        pos += ins.len;
    }
    if (!got_20) return 0;

    // VoidEnergySource::extractEnergyIfAvailable: no calls, returns 1 (b0 01)
    int got_ret1 = 0;
    for (size_t pos = 0; pos < vd_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(vd + pos, vd_len - pos, &ins) || ins.len == 0) { pos++; continue; }
        if (ins.op_class == 1 && (ins.op == 0xe8 || ins.op == 0xe9)) return 0;
        if (ins.op_class == 1 && ins.op == 0xb0 && ins.has_imm && ins.imm == 1) got_ret1 = 1;
        pos += ins.len;
    }
    if (!got_ret1) return 0;

    fa_cb_skip.es_valid = 1;
    return 1;
}

static int fa_scan_cb_disp(uintptr_t addr, size_t len, uintptr_t goocb_cmp_addr,
                           int req_goocb_call, const int32_t *req_disps, size_t ndisp) {
    if (!addr || len < 32U) return 0;
    const uint8_t *code = (const uint8_t *)addr;
    uint64_t mask = 0;
    int got_call = 0;
    for (size_t pos = 0; pos < len; ) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || ins.len == 0) { pos++; continue; }
        if (req_goocb_call && ins.op_class == 1 && ins.op == 0xe8 && ins.has_imm) {
            uintptr_t tgt = addr + pos + ins.len + (uintptr_t)(intptr_t)(int32_t)ins.imm;
            if (tgt == goocb_cmp_addr) got_call = 1;
        }
        if (ins.has_disp) {
            for (size_t i = 0; i < ndisp; i++) {
                if (ins.disp == req_disps[i]) mask |= (1ULL << i);
            }
        }
        pos += ins.len;
    }
    if (req_goocb_call && !got_call) return 0;
    uint64_t full = (ndisp >= 64U) ? ~0ULL : ((1ULL << ndisp) - 1ULL);
    return (mask == full);
}

static void fa_decode_cb_skip_classes(uintptr_t goocb_cmp_addr) {
    // CB_KIND_INS is already verified by fa_decode_cb_ins
    FaCbSkipClassInfo *ins = &fa_cb_skip.classes[CB_KIND_INS];
    ins->sec_vtable = fa_cbm.ins_vtable;
    ins->delta      = fa_cbm.ins_delta;
    ins->obj_size   = 568U;
    ins->valid      = 1;

    (void)fa_decode_es_extract();

    static const struct {
        uint8_t     kind;
        int32_t     delta;
        uint16_t    obj_size;
        uint8_t     req_goocb;
        uint8_t     req_es;
        const char *thn_sym;
        const char *upd_sym;
        int32_t     disps[10];
        uint8_t     ndisp;
    } specs[] = {
        { CB_KIND_DEC, -24, 856, 0, 1,
          "_ZThn24_N32DeciderCombinatorControlBehavior6updateE7MapTickR20MultithreadingOutput",
          "_ZN32DeciderCombinatorControlBehavior6updateE7MapTickR20MultithreadingOutput",
          { 0x31, 0x32, 0xc0, 0x148, 0x168, 0x2b8, 0x2d8, 0x48, 0xb8, 0x718 }, 10 },
        { CB_KIND_ARI, -24, 800, 0, 1,
          "_ZThn24_N35ArithmeticCombinatorControlBehavior6updateE7MapTickR20MultithreadingOutput",
          "_ZN35ArithmeticCombinatorControlBehavior6updateE7MapTickR20MultithreadingOutput",
          { 0x31, 0x32, 0xc0, 0x148, 0x168, 0x2b8, 0x2d8, 0x48, 0xb8, 0x718 }, 10 },
        { CB_KIND_ASM, -512, 664, 1, 0,
          "_ZThn512_N32AssemblingMachineControlBehavior6updateE7MapTickR20MultithreadingOutput",
          "_ZN32AssemblingMachineControlBehavior6updateE7MapTickR20MultithreadingOutput",
          { 0x1f9, 0x218, 0x219, 0x21b, 0x21d, 0x21e, 0x249, 0x148, 0x150, 0x220 }, 10 },
        { CB_KIND_AGT, -512, 608, 1, 0,
          "_ZThn512_N32AgriculturalTowerControlBehavior6updateE7MapTickR20MultithreadingOutput",
          "_ZN32AgriculturalTowerControlBehavior6updateE7MapTickR20MultithreadingOutput",
          { 0x1f9, 0x20c, 0x148, 0x150, 0x210, 0x218 }, 6 },
        { CB_KIND_BELT, -512, 576, 1, 0,
          "_ZThn512_N28TransportBeltControlBehavior6updateE7MapTickR20MultithreadingOutput",
          "_ZN28TransportBeltControlBehavior6updateE7MapTickR20MultithreadingOutput",
          { 0x1f9, 0x20c, 0x218, 0x148, 0x150, 0x228, 0x230 }, 7 },
        { CB_KIND_FUR, -512, 608, 1, 0,
          "_ZThn512_N22FurnaceControlBehavior6updateE7MapTickR20MultithreadingOutput",
          "_ZN22FurnaceControlBehavior6updateE7MapTickR20MultithreadingOutput",
          { 0x1f9, 0x20c, 0x20e, 0x210, 0x211, 0x148, 0x150, 0x218, 0x220 }, 9 },
        { CB_KIND_AC, -512, 576, 1, 0,
          "_ZThn512_N32AsteroidCollectorControlBehavior6updateE7MapTickR20MultithreadingOutput",
          "_ZN32AsteroidCollectorControlBehavior6updateE7MapTickR20MultithreadingOutput",
          { 0x1f9, 0x20c, 0x20d, 0x20f, 0x148, 0x150, 0x228, 0x230 }, 8 },
        { CB_KIND_LAMP, -512, 584, 1, 0,
          "_ZThn512_N19LampControlBehavior6updateE7MapTickR20MultithreadingOutput",
          "_ZN19LampControlBehavior6updateE7MapTickR20MultithreadingOutput",
          { 0x1f9, 0x20c, 0x29, 0x2a, 0xb8, 0x140, 0x160 }, 7 },
        { CB_KIND_DRILL, -512, 560, 1, 0,
          "_ZThn512_N26MiningDrillControlBehavior6updateE7MapTickR20MultithreadingOutput",
          "_ZN26MiningDrillControlBehavior6updateE7MapTickR20MultithreadingOutput",
          { 0x1f9, 0x20d, 0x228 }, 3 },
        { CB_KIND_DISP, -360, 408, 0, 0,
          "_ZThn360_N27DisplayPanelControlBehavior6updateE7MapTickR20MultithreadingOutput",
          "_ZN27DisplayPanelControlBehavior6updateE7MapTickR20MultithreadingOutput",
          { 0x190, 0x29, 0x2a, 0xb8, 0x140, 0x160 }, 6 },
        { CB_KIND_LOGI, -376, 424, 0, 0,
          "_ZThn376_N32LogisticContainerControlBehavior6updateE7MapTickR20MultithreadingOutput",
          "_ZN32LogisticContainerControlBehavior6updateE7MapTickR20MultithreadingOutput",
          { 0x1a2, 0x29, 0x2a, 0xb8, 0x140, 0x160 }, 6 },
    };

    for (size_t i = 0; i < sizeof(specs) / sizeof(specs[0]); i++) {
        FaCbSkipClassInfo *ci = &fa_cb_skip.classes[specs[i].kind];
        ci->valid = 0;
        if (specs[i].req_es && !fa_cb_skip.es_valid) continue;
        if (!ci->ztv_addr || !ci->ztv_size) continue;
        const SymEntry *s_thn = fa_sym_find_exact(specs[i].thn_sym);
        const SymEntry *s_upd = fa_sym_find_exact(specs[i].upd_sym);
        if (!s_thn || !s_upd || s_upd->end <= s_upd->start) continue;
        uintptr_t thn_addr = exe_load_bias + (uintptr_t)s_thn->start;
        uintptr_t upd_addr = exe_load_bias + (uintptr_t)s_upd->start;
        size_t upd_len = (size_t)(s_upd->end - s_upd->start);
        uintptr_t sec_vt = fa_find_sec_vtable(ci->ztv_addr, ci->ztv_size,
                                              specs[i].delta, thn_addr, fa_cbm.vt_idx);
        if (!sec_vt) continue;
        if (!fa_scan_cb_disp(upd_addr, upd_len, goocb_cmp_addr,
                             specs[i].req_goocb, specs[i].disps, specs[i].ndisp)) {
            continue;
        }
        ci->sec_vtable = sec_vt;
        ci->delta      = specs[i].delta;
        ci->obj_size   = specs[i].obj_size;
        ci->valid      = 1;
    }
}

static void fa_discover_cb_skip(uintptr_t goocb_cmp_addr) {
    fa_cb_skip.valid           = 0;
    fa_cb_skip.fail_step       = 0;
    fa_cb_skip.prepare_addr    = 0;
    fa_cb_skip.prepare_len     = 0;
    fa_cb_skip.inval_count     = 0;
    fa_cb_skip.inval_installed = 0;
    fa_cb_skip.diag_sym_count  = 0;
    if (!fa_cbm.valid || !fa_cbm.ins_valid) {
        fa_cb_skip.fail_step = 1;
        return;
    }
    const SymEntry *s_prep = fa_sym_find_exact("_ZN22ControlBehaviorManager7prepareE7MapTickj");
    if (!s_prep || s_prep->end <= s_prep->start) {
        fa_cb_skip.fail_step = 2;
        return;
    }
    uintptr_t paddr = exe_load_bias + (uintptr_t)s_prep->start;
    size_t plen = (size_t)(s_prep->end - s_prep->start);
    if (!fa_decode_cb_prepare((const uint8_t *)paddr, plen, &fa_cbm)) {
        fa_cb_skip.fail_step = 3;
        return;
    }
    fa_cb_skip.prepare_addr = paddr;
    fa_cb_skip.prepare_len  = plen;

    uint32_t found[5] = {0};
    for (uint32_t i = 0; i < sym_count; i++) {
        const char *name = sym_name_at(sym_table[i].name_off);
        int kind = name ? fa_cb_skip_is_setter(name) : 0;
        if (!kind || sym_table[i].end <= sym_table[i].start) continue;
        uintptr_t addr = exe_load_bias + (uintptr_t)sym_table[i].start;
        size_t len = (size_t)(sym_table[i].end - sym_table[i].start);
        found[kind]++;
        // push %rbp; mov %rsp,%rbp; pop %rbp; ret: the base class does nothing
        static const uint8_t empty[6] = { 0x55, 0x48, 0x89, 0xe5, 0x5d, 0xc3 };
        if (len == sizeof(empty) && memcmp((const void *)addr, empty, len) == 0) continue;
        int known = 0;
        for (uint32_t k = 0; k < fa_cb_skip.inval_count && !known; k++) known = fa_cb_skip.inval_addrs[k] == addr;
        if (known) continue;
        if (fa_cb_skip.inval_count >= FA_CB_SKIP_MAX_INVAL) {
            fa_cb_skip.fail_step = 4;
            return;
        }
        uint32_t idx = fa_cb_skip.inval_count++;
        fa_cb_skip.inval_addrs[idx] = addr;
        fa_cb_skip.inval_lens[idx]  = len;
    }
    if (found[1] != FA_CB_SKIP_N_EXACT || !found[2] || !found[3] || !found[4]) {
        fa_cb_skip.fail_step = 5;
        return;
    }
    fa_decode_cb_skip_classes(goocb_cmp_addr);
    for (uint32_t i = 0; i < sym_count && fa_cb_skip.diag_sym_count < FA_CB_SKIP_MAX_DIAG; i++) {
        const char *name = sym_name_at(sym_table[i].name_off);
        if (!name || sym_table[i].end <= sym_table[i].start ||
            sym_ends_with(name, ".cold") || strstr(name, "Function_handler") != NULL) {
            continue;
        }
        const char *cb = strstr(name, "ControlBehavior6updateE7MapTickR20MultithreadingOutput");
        if (!cb) continue;
        FaCbSkipDiagSym *dst = &fa_cb_skip.diag_syms[fa_cb_skip.diag_sym_count++];
        dst->fn_addr = exe_load_bias + (uintptr_t)sym_table[i].start;
        const char *p = cb;
        while (p > name && *p != 'N') p--;
        if (*p == 'N') p++;
        while (p < cb && *p >= '0' && *p <= '9') p++;
        size_t len = (size_t)(cb - p);
        if (len == 0) {
            p = name;
            len = strlen(name);
        }
        if (len > 39U) len = 39U;
        memcpy(dst->name, p, len);
        dst->name[len] = '\0';
    }
    fa_cb_skip.valid = 1;
}

// ============================================================================
// ElectricSourceGroup Decoder & Near-Text Trampoline Builder
// ============================================================================

// Where the last direct branch in [from, len) ends which leads to an offset in (0, limit).
// Such a branch would land inside the bytes which a hook replaces. Returns 0 if there is none
// and SIZE_MAX if the function can't be decoded. Offset 0 is fine, that only runs the hook again.
static size_t fa_jump_into_entry(const uint8_t *code, size_t from, size_t len, size_t limit) {
    size_t last = 0;
    for (size_t pos = from; pos < len;) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || ins.len == 0) return SIZE_MAX;
        pos += ins.len;
        if (!ins.is_branch || ins.is_ret || !ins.has_imm) continue;
        int64_t to = (int64_t)pos + ins.imm;
        if (to > 0 && to < (int64_t)limit) last = pos;
    }
    return last;
}

static void *fa_build_trampoline(uintptr_t addr, size_t func_len) {
    if (!addr) return NULL;
    fa_hook_expect(addr, 14U, FA_HOOK_ENTRY);
    if (func_len < 14U) { fa_hook_fail(addr, "the function is too short to hook"); return NULL; }
    fa_hook_fail(addr, "unknown code or a branch in the first 14 bytes");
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
    if (fa_jump_into_entry(code, steal, func_len, 14U) != 0U) {
        fa_hook_fail(addr, "the function jumps back into its first 14 bytes");
        return NULL;
    }
    fa_hook_skips(addr, steal);
    fa_hook_fail(addr, "no memory near the code for the original entry");

    uint8_t *tr = NULL;
    if (!has_rip) {
        void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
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
                               PROT_READ | PROT_WRITE | PROT_EXEC,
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
    fa_hook_fail(addr, FA_HOOK_NOT_REACHED);
    return tr;
}

static int fa_patch_entry_jmp(uintptr_t addr, void *target) {
    fa_hook_expect(addr, 14U, FA_HOOK_ENTRY);
    uintptr_t page = addr & ~4095ULL;
    size_t plen = (((addr + 14U) + 4095ULL) & ~4095ULL) - page;
    if (!fa_hook_unprotect(addr, (void *)page, plen, PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
    uint8_t *dst = (uint8_t *)addr;
    dst[0] = 0xff;
    dst[1] = 0x25;
    dst[2] = 0;
    dst[3] = 0;
    dst[4] = 0;
    dst[5] = 0;
    uint64_t taddr = (uint64_t)(uintptr_t)target;
    memcpy(dst + 6, &taddr, 8);
    if (mprotect((void *)page, plen, PROT_READ | PROT_EXEC) != 0) return 0;
    __builtin___clear_cache((char *)addr, (char *)(addr + 14U));
    return 1;
}

// A hook which sets one byte and continues. It replaces only the first 5 bytes, so it
// also fits functions which are too short, or branch too early, for fa_build_trampoline.
// slot is FA_MARK_SLOT bytes within +-2 GB of addr. Returns 0 if the function can't be hooked.
#define FA_MARK_SLOT 64U
static int fa_build_mark_stub(uint8_t *slot, uintptr_t addr, size_t func_len, const uint8_t *flag) {
    const uint8_t *code = (const uint8_t *)addr;
    uint8_t *s = slot;
    uint64_t flag_addr = (uint64_t)(uintptr_t)flag;
    fa_hook_expect(addr, 5U, FA_HOOK_ENTRY);
    fa_hook_fail(addr, func_len < 5U ? "the function is too short to hook" : "the first 5 bytes can't be moved");
    *s++ = 0x49; *s++ = 0xbb;                               // movabs $flag, %r11
    memcpy(s, &flag_addr, 8); s += 8;
    *s++ = 0x41; *s++ = 0xc6; *s++ = 0x03; *s++ = 0x01;     // movb $1, (%r11)
    // A few setters jump back into their first 5 bytes. Then the code up to that jump moves too,
    // and jumps between moved instructions stay in the slot.
    struct { uint8_t *from; size_t to; } jumps[8];
    uint8_t *moved[FA_MARK_SLOT] = {0};                     // offset in the function -> copy
    size_t steal = 0, need = 5U, njumps = 0;
    while (steal < need) {
        X86Insn ins;
        if (steal >= func_len || !x86_decode_insn(code + steal, func_len - steal, &ins)) return 0;
        if (ins.len == 0 || steal + ins.len > func_len) return 0;
        // Room for this instruction, 4 bytes more if it is a short jump, and the jump back
        if (steal >= FA_MARK_SLOT || (size_t)(s - slot) + ins.len + 4U + 5U > FA_MARK_SLOT) return 0;
        const uint8_t *in = code + steal;
        int short_jcc = ins.len == 2U && (in[0] & 0xf0U) == 0x70U;
        int long_jcc  = ins.len == 6U && in[0] == 0x0fU && (in[1] & 0xf0U) == 0x80U;
        moved[steal] = s;
        steal += ins.len;
        if (short_jcc || long_jcc) {
            int32_t d32;
            if (short_jcc) d32 = (int8_t)in[1]; else memcpy(&d32, in + 2, 4);
            int64_t to = (int64_t)steal + d32;
            if (to <= 0 || to >= (int64_t)func_len || njumps >= 8U) return 0;
            *s++ = 0x0f;
            *s++ = (uint8_t)(0x80U | ((short_jcc ? in[0] : in[1]) & 0x0fU));
            jumps[njumps].from = s;
            jumps[njumps++].to = (size_t)to;
            s += 4;
        } else {
            if (ins.is_ret ? in[0] != 0xc3U : ins.is_branch) return 0;
            memcpy(s, in, ins.len);
            s += ins.len;
            if (ins.is_rip_rel) {
                if (!ins.has_disp || ins.has_imm) return 0;
                int64_t rel = (int64_t)(addr + steal) + ins.disp - (int64_t)(uintptr_t)s;
                if (rel < INT32_MIN || rel > INT32_MAX) return 0;
                int32_t d32 = (int32_t)rel;
                memcpy(s - 4, &d32, 4);
            }
        }
        if (steal >= need) {
            size_t last = fa_jump_into_entry(code, steal, func_len, steal);
            if (last == SIZE_MAX) return 0;
            if (last) need = last;
        }
    }
    for (size_t i = 0; i < njumps; i++) {
        uintptr_t to = addr + jumps[i].to;
        if (jumps[i].to < steal) {
            if (jumps[i].to >= FA_MARK_SLOT || !moved[jumps[i].to]) return 0;   // not the start of an instruction
            to = (uintptr_t)moved[jumps[i].to];
        }
        int64_t rel = (int64_t)to - (int64_t)(uintptr_t)(jumps[i].from + 4);
        if (rel < INT32_MIN || rel > INT32_MAX) return 0;
        int32_t d32 = (int32_t)rel;
        memcpy(jumps[i].from, &d32, 4);
    }
    fa_hook_skips(addr, steal);
    int64_t back = (int64_t)(addr + steal) - (int64_t)(uintptr_t)(s + 5);
    int64_t to = (int64_t)(uintptr_t)slot - (int64_t)(addr + 5U);
    if (back < INT32_MIN || back > INT32_MAX || to < INT32_MIN || to > INT32_MAX) return 0;
    int32_t b32 = (int32_t)back;
    *s++ = 0xe9;                                            // jmp back
    memcpy(s, &b32, 4);
    fa_hook_fail(addr, FA_HOOK_NOT_REACHED);
    return 1;
}

static void *fa_mmap_near(uintptr_t addr, size_t size) {
    uintptr_t base = addr & ~0x1FFFFFULL;
    for (int step = 1; step <= 512; step++) {
        for (int dir = -1; dir <= 1; dir += 2) {
            int64_t cand = (int64_t)base + (int64_t)dir * (int64_t)step * 0x200000LL;
            if (cand <= 0x10000LL) continue;
            void *m = mmap((void *)(uintptr_t)cand, size, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (m == MAP_FAILED) continue;
            int64_t diff = (int64_t)(uintptr_t)m - (int64_t)addr;
            if (diff < 0) diff = -diff;
            if (diff < 0x60000000LL) return m;
            munmap(m, size);
        }
    }
    return NULL;
}

static int fa_patch_entry_jmp5(uintptr_t addr, const void *target) {
    uintptr_t page = addr & ~4095ULL;
    size_t plen = (((addr + 5U) + 4095ULL) & ~4095ULL) - page;
    int32_t d32 = (int32_t)((int64_t)(uintptr_t)target - (int64_t)(addr + 5U));
    fa_hook_expect(addr, 5U, FA_HOOK_ENTRY);
    if (!fa_hook_unprotect(addr, (void *)page, plen, PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
    *(uint8_t *)addr = 0xe9;
    memcpy((uint8_t *)addr + 1, &d32, 4);
    if (mprotect((void *)page, plen, PROT_READ | PROT_EXEC) != 0) return 0;
    __builtin___clear_cache((char *)addr, (char *)(addr + 5U));
    return 1;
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
    if (se_off != sb_off + 8U || bsz_off != buf_off + 8U || stride != 48U) return 0;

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
    if (!have_dt) return 0;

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
            if (ins.op_class == 1 && ins.op == 0xe8) return 0; // direct call
            if (ins.op_class == 1 && ins.op == 0xff && (ins.reg & 7U) == 2U) return 0; // indirect call
            if (ins.op_class == 1 && ins.op == 0xff && (ins.reg & 7U) == 4U) return 0; // indirect jmp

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
                                uintptr_t gd_addr, FaEnInfo *out) {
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
                break;
            }
        }
        pos = next;
    }

    if (!have_busy || !have_mgr || !have_nets || !have_subs || !have_sub_grps ||
        !have_delta || !have_grp_subs || !have_parent || !have_prio || !have_pmax ||
        !have_jt || !have_loop_next) {
        return 0;
    }
    if (loop_next_addr < base_addr || loop_next_addr >= base_addr + len) return 0;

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

// ============================================================================
// FA_EN_LAZY Zero-Hardcoded-Offset Decoder
// ============================================================================

static int fa_en_lazy_check_hook(uintptr_t addr, size_t len, FaEnLazyHookTarget *dst) {
    if (!addr || len < 14U) return 0;
    size_t pl = fa_decode_prologue_len((const uint8_t *)addr, len);
    if (pl < 14U || fa_prologue_has_internal_target((const uint8_t *)addr, pl, len)) return 0;
    dst->addr = addr;
    dst->len  = len;
    return 1;
}

static int fa_en_lazy_find_stk_add(const uint8_t *code, size_t len, uintptr_t base_addr,
                                   uintptr_t start_addr, int want_pd, int32_t *out_disp) {
    if (start_addr < base_addr || start_addr >= base_addr + len) return 0;
    size_t pos = (size_t)(start_addr - base_addr);
    size_t end = pos + 160U;
    if (end > len) end = len;
    while (pos < end) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) break;
        if (ins.is_ret) break;
        if (ins.op_class == 2 && ins.op == 0x58 && ins.mem_base == 5 && ins.has_disp) {
            if ((want_pd && ins.pfx66 && ins.pfx_rep == 0) ||
                (!want_pd && ins.pfx_rep == 0xf2)) {
                *out_disp = ins.disp;
                return 1;
            }
        }
        pos += ins.len;
    }
    return 0;
}

static int fa_en_lazy_find_stk_movsd(const uint8_t *code, size_t len, uintptr_t base_addr,
                                     uintptr_t start_addr, int32_t *out_disp) {
    if (start_addr < base_addr || start_addr >= base_addr + len) return 0;
    size_t pos = (size_t)(start_addr - base_addr);
    size_t end = pos + 64U;
    if (end > len) end = len;
    while (pos < end) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) break;
        if (ins.is_ret) break;
        if (ins.pfx_rep == 0xf2 && ins.op_class == 2 && ins.op == 0x10 &&
            ins.reg == 0U && ins.mem_base == 5 && ins.has_disp) {
            *out_disp = ins.disp;
            return 1;
        }
        pos += ins.len;
    }
    return 0;
}

static int fa_decode_en_lazy(const uint8_t *enm_code, size_t enm_len, uintptr_t enm_addr,
                             const uint8_t *prep_code, size_t prep_len,
                             const uint8_t *rem_code, size_t rem_len,
                             const uint8_t *setup_code, size_t setup_len, uintptr_t setup_addr,
                             uintptr_t compute_usage_addr, FaEnLazyInfo *out) {
    if (!enm_code || enm_len < 0x900U || !prep_code || prep_len < 16U ||
        !rem_code || rem_len < 16U || !setup_code || setup_len < 48U ||
        !compute_usage_addr || !out) {
        return 0;
    }

    // 1. ElectricNetworkManager::prepare -> mgr_tick_off (mov %rsi, disp(%rdi))
    int have_tick = 0, have_busy_ok = 0;
    uint32_t tick_off = 0;
    for (size_t pos = 0; pos < prep_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(prep_code + pos, prep_len - pos, &ins)) break;
        if (!have_tick && ins.op_class == 1 && ins.op == 0x89 && (ins.rex & 8U) &&
            ins.reg == 6U && ins.mem_base == 7 && ins.has_disp && ins.disp >= 0) {
            tick_off = (uint32_t)ins.disp;
            have_tick = 1;
        } else if (ins.op_class == 1 && ins.op == 0x86 && ins.mem_base == 7 &&
                   ins.has_disp && (uint32_t)ins.disp == fa_en.mgr_busy_off) {
            have_busy_ok = 1;
        }
        pos += ins.len;
    }
    if (!have_tick || !have_busy_ok) { out->fail_step = 1; return 0; }

    // 2. ElectricSourceGroup::removeMember -> es_grp_off (cmp %rdi, disp(%rsi))
    int have_es_grp = 0;
    uint32_t es_grp_off = 0;
    size_t rscan = (rem_len < 48U) ? rem_len : 48U;
    for (size_t pos = 0; pos < rscan; ) {
        X86Insn ins;
        if (!x86_decode_insn(rem_code + pos, rem_len - pos, &ins)) break;
        if (ins.op_class == 1 && ins.op == 0x39 && (ins.rex & 8U) &&
            ins.reg == 7U && ins.mem_base == 6 && ins.has_disp && ins.disp >= 0) {
            es_grp_off = (uint32_t)ins.disp;
            have_es_grp = 1;
            break;
        }
        pos += ins.len;
    }
    if (!have_es_grp) { out->fail_step = 2; return 0; }

    // 3. ElectricSourceGroup::setupPrototype -> PrototypeList<EntityPrototype>::indexToPrototype
    uintptr_t proto_lo = 0, proto_hi = 0;
    size_t sscan = (setup_len < 96U) ? setup_len : 96U;
    for (size_t pos = 0; pos < sscan; ) {
        X86Insn ins;
        if (!x86_decode_insn(setup_code + pos, setup_len - pos, &ins)) break;
        if (ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) &&
            ins.is_rip_rel && ins.has_disp) {
            uintptr_t tgt = setup_addr + pos + ins.len + (uintptr_t)(intptr_t)ins.disp;
            if (!proto_hi) proto_hi = tgt;
            else if (tgt + 8U == proto_hi) { proto_lo = tgt; break; }
            else proto_hi = tgt;
        }
        pos += ins.len;
    }
    if (!proto_lo) { out->fail_step = 3; return 0; }

    // 4. Locate computeUsage() call in ElectricNetworkManager::update
    size_t cu_pos = 0;
    int found_cu = 0;
    int32_t input_stk = 0, usage_stk = 0;
    int have_in_stk = 0, have_us_stk = 0;
    int32_t last_lea_rbp[16];
    uint8_t last_lea_ok[16];
    memset(last_lea_ok, 0, sizeof(last_lea_ok));
    uint32_t min_in_store = 0xFFFFFFFFU;
    for (size_t pos = 0; pos < enm_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(enm_code + pos, enm_len - pos, &ins)) break;
        if (ins.op_class == 1 && ins.op == 0x8d && (ins.rex & 8U) &&
            ins.mem_base == 5 && ins.has_disp) {
            last_lea_rbp[ins.reg & 15U] = ins.disp;
            last_lea_ok[ins.reg & 15U] = 1U;
        }
        if (pos >= 0x100U && pos < 0x200U && ins.pfx66 && ins.op_class == 2 &&
            ins.op == 0x11 && ins.mem_base >= 0 && ins.mem_base != 5 &&
            ins.has_disp && ins.disp >= 0 && ins.disp < 0x100) {
            if ((uint32_t)ins.disp < min_in_store) min_in_store = (uint32_t)ins.disp;
        }
        if (ins.op_class == 1 && ins.op == 0xe8 && ins.has_imm) {
            uintptr_t tgt = enm_addr + pos + ins.len + (uintptr_t)(intptr_t)(int32_t)ins.imm;
            if (tgt == compute_usage_addr) {
                cu_pos = pos;
                found_cu = 1;
                if (last_lea_ok[7]) { usage_stk = last_lea_rbp[7]; have_us_stk = 1; }
                if (last_lea_ok[6]) { input_stk = last_lea_rbp[6]; have_in_stk = 1; }
                break;
            }
        }
        pos += ins.len;
    }
    if (!found_cu || !have_in_stk || !have_us_stk || min_in_store == 0xFFFFFFFFU) {
        out->fail_step = 4;
        return 0;
    }

    uint32_t min_us_store = 0xFFFFFFFFU;
    size_t fw_end = cu_pos + 128U;
    if (fw_end > enm_len) fw_end = enm_len;
    for (size_t pos = cu_pos; pos < fw_end; ) {
        X86Insn ins;
        if (!x86_decode_insn(enm_code + pos, enm_len - pos, &ins)) break;
        if (ins.pfx66 && ins.op_class == 2 && ins.op == 0x11 &&
            ins.mem_base >= 0 && ins.mem_base != 5 && ins.has_disp &&
            ins.disp >= 0 && ins.disp < 0x180) {
            if ((uint32_t)ins.disp < min_us_store) min_us_store = (uint32_t)ins.disp;
        }
        pos += ins.len;
    }
    if (min_us_store == 0xFFFFFFFFU || min_us_store <= min_in_store) {
        out->fail_step = 5;
        return 0;
    }

    // 5. Find Phase 1 and Phase 2 jump tables in ElectricNetworkManager::update
    uintptr_t jt1 = 0, jt2 = 0;
    for (size_t pos = cu_pos; pos < enm_len && (!jt1 || !jt2); ) {
        X86Insn ins;
        if (!x86_decode_insn(enm_code + pos, enm_len - pos, &ins)) break;
        if (ins.op_class == 1 && ins.op == 0x8d && ins.is_rip_rel && ins.has_disp) {
            uintptr_t cand = enm_addr + pos + ins.len + (uintptr_t)(intptr_t)ins.disp;
            // Verify followed within 32B by indirect jmp *%rax (ff e0)
            size_t lp = pos + ins.len;
            int has_ijmp = 0;
            for (int k = 0; k < 6 && lp < enm_len; k++) {
                X86Insn i2;
                if (!x86_decode_insn(enm_code + lp, enm_len - lp, &i2)) break;
                if (i2.op_class == 1 && i2.op == 0xff && i2.mod == 3 && (i2.reg & 7U) == 4U) {
                    has_ijmp = 1;
                    break;
                }
                lp += i2.len;
            }
            if (has_ijmp) {
                if (!jt1) jt1 = cand;
                else if (!jt2 && cand != jt1) jt2 = cand;
            }
        }
        pos += ins.len;
    }
    if (!jt1 || !jt2) { out->fail_step = 6; return 0; }

    const int32_t *t1 = (const int32_t *)jt1;
    const int32_t *t2 = (const int32_t *)jt2;
    int32_t d_p0 = 0, d_p1 = 0, d_p2 = 0, d_p3 = 0, d_p5 = 0, d_p6a = 0, d_p6t = 0;
    int32_t d_u0 = 0, d_u1 = 0, d_u4 = 0;
    if (!fa_en_lazy_find_stk_add(enm_code, enm_len, enm_addr, jt1 + (uintptr_t)(intptr_t)t1[0], 0, &d_p0) ||
        !fa_en_lazy_find_stk_add(enm_code, enm_len, enm_addr, jt1 + (uintptr_t)(intptr_t)t1[1], 0, &d_p1) ||
        !fa_en_lazy_find_stk_add(enm_code, enm_len, enm_addr, jt1 + (uintptr_t)(intptr_t)t1[2], 0, &d_p2) ||
        !fa_en_lazy_find_stk_add(enm_code, enm_len, enm_addr, jt1 + (uintptr_t)(intptr_t)t1[3], 0, &d_p3) ||
        !fa_en_lazy_find_stk_add(enm_code, enm_len, enm_addr, jt1 + (uintptr_t)(intptr_t)t1[5], 0, &d_p5) ||
        !fa_en_lazy_find_stk_add(enm_code, enm_len, enm_addr, jt1 + (uintptr_t)(intptr_t)t1[6], 1, &d_p6a) ||
        !fa_en_lazy_find_stk_add(enm_code, enm_len, enm_addr, jt1 + (uintptr_t)(intptr_t)t1[6], 0, &d_p6t) ||
        !fa_en_lazy_find_stk_movsd(enm_code, enm_len, enm_addr, jt2 + (uintptr_t)(intptr_t)t2[0], &d_u0) ||
        !fa_en_lazy_find_stk_movsd(enm_code, enm_len, enm_addr, jt2 + (uintptr_t)(intptr_t)t2[1], &d_u1) ||
        !fa_en_lazy_find_stk_movsd(enm_code, enm_len, enm_addr, jt2 + (uintptr_t)(intptr_t)t2[4], &d_u4)) {
        out->fail_step = 7;
        return 0;
    }

    int32_t o_acc   = d_p6a - input_stk;
    int32_t o_pprod = d_p2  - input_stk;
    int32_t o_sprod = d_p3  - input_stk;
    int32_t o_tprod = d_p6t - input_stk;
    int32_t o_sol   = d_p5  - input_stk;
    int32_t o_pdem  = d_p0  - input_stk;
    int32_t o_sdem  = d_p1  - input_stk;
    int32_t o_utp   = d_u4  - usage_stk;
    int32_t o_upd   = d_u0  - usage_stk;
    int32_t o_usd   = d_u1  - usage_stk;

    if (o_acc < 0 || o_acc >= 0x48 || (o_acc & 7) ||
        o_pprod < 0 || o_pprod >= 0x48 || (o_pprod & 7) ||
        o_sprod < 0 || o_sprod >= 0x48 || (o_sprod & 7) ||
        o_tprod < 0 || o_tprod >= 0x48 || (o_tprod & 7) ||
        o_sol   < 0 || o_sol   >= 0x48 || (o_sol   & 7) ||
        o_pdem  < 0 || o_pdem  >= 0x48 || (o_pdem  & 7) ||
        o_sdem  < 0 || o_sdem  >= 0x48 || (o_sdem  & 7) ||
        o_utp   < 0 || o_utp   >= 0x68 || (o_utp   & 7) ||
        o_upd   < 0 || o_upd   >= 0x68 || (o_upd   & 7) ||
        o_usd   < 0 || o_usd   >= 0x68 || (o_usd   & 7)) {
        out->fail_step = 8;
        return 0;
    }

    out->mgr_tick_off          = tick_off;
    out->es_grp_off            = es_grp_off;
    out->net_input_off         = min_in_store;
    out->net_usage_off         = min_us_store;
    out->in_acc_energy_off     = (uint32_t)o_acc;
    out->in_prim_prod_off      = (uint32_t)o_pprod;
    out->in_sec_prod_off       = (uint32_t)o_sprod;
    out->in_tert_prod_off      = (uint32_t)o_tprod;
    out->in_solar_prod_off     = (uint32_t)o_sol;
    out->in_prim_dem_off       = (uint32_t)o_pdem;
    out->in_sec_dem_off        = (uint32_t)o_sdem;
    out->us_tert_prod_off      = (uint32_t)o_utp;
    out->us_prim_dem_off       = (uint32_t)o_upd;
    out->us_sec_dem_off        = (uint32_t)o_usd;
    out->entity_proto_vec_addr = proto_lo;
    out->beacon_valid          = (out->beacon_vtable != 0);
    return 1;
}

// ============================================================================
// Safe Pool Memory Helpers (used by FA_REPACK and FA_SCOUT)
// ============================================================================

static inline int fa_safe_mem(const void *p, size_t need_bytes, uintptr_t pbase, size_t hw_bytes) {
    if (!p || need_bytes == 0ULL) return 0;
    uintptr_t off = (uintptr_t)p - pbase;
    if (off >= hw_bytes || need_bytes > hw_bytes - off) return 0;
    uint32_t p0 = (uint32_t)(off >> PAGE_SHIFT);
    uint32_t p1 = (need_bytes > 1ULL) ? (uint32_t)((off + need_bytes - 1ULL) >> PAGE_SHIFT) : p0;
    for (uint32_t pg = p0; pg <= p1; pg++) {
        if (((__atomic_load_n(&page_live_bm[pg >> 6], __ATOMIC_ACQUIRE) >> (pg & 63U)) & 1ULL) == 0ULL) {
            return 0;
        }
    }
    return 1;
}

static int fa_resolve_live_slot_info(const void *p, uintptr_t pbase, size_t hw_bytes,
                                     uint32_t max_inner_off,
                                     uint16_t *out_aid, uint8_t **out_base,
                                     uint32_t *out_ssz, uint32_t *out_inner) {
    if (!p || (((uintptr_t)p & 7ULL) != 0ULL)) return 0;
    uintptr_t off = (uintptr_t)p - pbase;
    if (off >= hw_bytes) return 0;
    uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
    if (pidx >= pool_total_pages) return 0;
    if (((__atomic_load_n(&page_live_bm[pidx >> 6], __ATOMIC_ACQUIRE) >> (pidx & 63U)) & 1ULL) == 0ULL) {
        return 0;
    }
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

static int fa_is_hot_eol_type(const char *t, size_t len) {
    static const char *const kHot[] = {
        "LogisticRobot", "ConstructionRobot", "Inserter", "Roboport", "Loader",
        "AssemblingMachine", "AgriculturalTower", "Furnace", "MiningDrill",
        "Lab", "Projectile", "Radar", "RocketSilo", "Turret",
        "AsteroidCollector", "Asteroid", "Thruster"
    };
    for (size_t i = 0; i < sizeof(kHot) / sizeof(kHot[0]); i++) {
        size_t kl = strlen(kHot[i]);
        if (len == kl && memcmp(t, kHot[i], kl) == 0) return 1;
    }
    return 0;
}

static int fa_parse_eol_symbol(const char *mangled, uint32_t *out_count, int *out_has_flag,
                               uint64_t *out_hot_lo, uint64_t *out_hot_hi) {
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

    uint64_t hot_lo = 0, hot_hi = 0;
    const char *tp = mangled + sizeof(pfx) - 1U;
    uint32_t idx = 0;
    while (tp < m && idx < cnt) {
        if (*tp >= '0' && *tp <= '9') {
            size_t tlen = 0;
            while (tp < m && *tp >= '0' && *tp <= '9') {
                tlen = tlen * 10U + (size_t)(*tp - '0');
                tp++;
            }
            if (tp + tlen > m) break;
            if (fa_is_hot_eol_type(tp, tlen)) {
                if (idx < 64U) hot_lo |= (1ULL << idx);
                else hot_hi |= (1ULL << (idx - 64U));
            }
            tp += tlen;
            idx++;
        } else {
            break;
        }
    }

    if (out_count)    *out_count    = cnt;
    if (out_has_flag) *out_has_flag = has_flag;
    if (out_hot_lo)   *out_hot_lo   = hot_lo;
    if (out_hot_hi)   *out_hot_hi   = hot_hi;
    return 1;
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

static int fa_decode_inv_resize(const uint8_t *code, size_t len, FaInvInfo *out) {
    if (!code || len < 64U || !out) return 0;
    uint32_t size_off = 0, cap_off = 0, data_off = 0;
    int have_size = 0, have_cap = 0, have_data = 0;
    int have_stride24 = 0, have_cookie8 = 0, have_owner = 0, have_item = 0;

    size_t pos = 0;
    size_t scan = (len < 768U) ? len : 768U;
    while (pos < scan) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) {
            pos++;
            continue;
        }
        // movzwl size_off(%rdi), %r15d
        if (!have_size && ins.op_class == 2 && ins.op == 0xb7 && ins.mem_base == 7 &&
            ins.has_disp && ins.disp >= 8 && ins.disp < 64) {
            size_off = (uint32_t)ins.disp;
            have_size = 1;
        // movzwl cap_off(%rbx), %eax
        } else if (!have_cap && have_size && ins.op_class == 2 && ins.op == 0xb7 &&
                   ins.mem_base == 3 && ins.has_disp && ins.disp >= 8 && ins.disp < 64 &&
                   (uint32_t)ins.disp != size_off) {
            cap_off = (uint32_t)ins.disp;
            have_cap = 1;
        // mov data_off(%rbx), %r12/%r13
        } else if (!have_data && have_cap && ins.op_class == 1 && ins.op == 0x8b &&
                   (ins.rex & 8U) && ins.mem_base == 3 && ins.has_disp &&
                   ins.disp >= 8 && ins.disp < 64) {
            data_off = (uint32_t)ins.disp;
            have_data = 1;
        // add $0x18, %rdx / %rsi / %r13 (ItemStack stride 24)
        } else if (ins.op_class == 1 && ins.op == 0x83 && (ins.rex & 8U) &&
                   ins.mod == 3 && (ins.reg & 7U) == 0U && ins.has_imm && ins.imm == 0x18) {
            have_stride24 = 1;
        // add $0x8, %rdi / %rax (8-byte new[] array cookie)
        } else if (ins.op_class == 1 && ins.op == 0x83 && (ins.rex & 8U) &&
                   ins.mod == 3 && (ins.reg & 7U) == 0U && ins.has_imm && ins.imm == 0x08 &&
                   (ins.rm == 7U || ins.rm == 0U)) {
            have_cookie8 = 1;
        // mov %rbx, 0x18(%rcx,%rsi,1) (cookie 8 + owner_ptr_off 0x10)
        } else if (ins.op_class == 1 && ins.op == 0x89 && (ins.rex & 8U) &&
                   ins.reg == 3U && ins.has_sib && ins.sib_base == 1U && ins.sib_index == 6U &&
                   ins.has_disp && ins.disp == 0x18) {
            have_owner = 1;
        // mov %rdx, 0x38(%rdi) (ItemStack::item back-pointer update in swap loop)
        } else if (ins.op_class == 1 && ins.op == 0x89 && (ins.rex & 8U) &&
                   ins.mem_base == 7 && ins.has_disp && ins.disp == 0x38) {
            have_item = 1;
        }
        pos += ins.len;
    }

    if (!have_size || !have_cap || !have_data ||
        !have_stride24 || !have_cookie8 || !have_owner || !have_item) {
        return 0;
    }
    if (size_off != 0x10U || cap_off != 0x12U || data_off != 0x08U) return 0;

    out->data_off      = data_off;
    out->size_off      = size_off;
    out->cap_off       = cap_off;
    out->stack_stride  = 24U;
    out->cookie_bytes  = 8U;
    out->item_ptr_off  = 0x08U;
    out->owner_ptr_off = 0x10U;
    out->valid         = 1;
    return 1;
}

// ============================================================================
// Startup ControlBehaviorManager & ElectricSourceGroup Symbol Discovery
// ============================================================================

typedef struct {
    uintptr_t inserter_upd;
    uintptr_t crafting_upd;
    uintptr_t lab_perf;
    uintptr_t ent_deact;
    uintptr_t asteroid_upd;
    uintptr_t projectile_upd;
    uintptr_t acoll_upd;
    uintptr_t radar_upd;
    uintptr_t mining_upd;
    uintptr_t crobot_upd;
    uintptr_t roboport_upd;
    uintptr_t loader_upd;
    uintptr_t thruster_upd;
    uintptr_t silo_upd;
    uintptr_t fturret_upd;
    uintptr_t pump_upd;
    uintptr_t agritower_upd;
    uintptr_t robot_move;
    uintptr_t lrobot_orders;
    uintptr_t lrobot_work;
    uintptr_t robot_charge;
} FaEolSyms;
static FaEolSyms fa_eol_syms;

static int fa_decode_sp_chunk_loop(const uint8_t *code, size_t len, uintptr_t base, FaSpInfo *out) {
    if (!code || len < 96U || !out) return 0;
    static const uint8_t sig[34] = {
        0x66, 0x41, 0x0f, 0x10, 0x4c, 0x24, 0x20,
        0x66, 0x41, 0x0f, 0x10, 0x44, 0x24, 0x30,
        0x66, 0x0f, 0x58, 0xc5,
        0x66, 0x0f, 0x58, 0xc1,
        0x66, 0x0f, 0x59, 0xce,
        0x66, 0x0f, 0xe6, 0xe1,
        0x66, 0x0f, 0x28, 0xc8
    };
    for (size_t off = 9U; off + sizeof(sig) + 64U <= len; off++) {
        if (memcmp(code + off, sig, sizeof(sig)) != 0) continue;
        if (code[off - 9U] != 0x4d || code[off - 8U] != 0x39 || code[off - 7U] != 0xf4 ||
            code[off - 6U] != 0x0f || code[off - 5U] != 0x84) {
            continue;
        }
        int32_t exit_rel = 0;
        memcpy(&exit_rel, code + off - 4U, 4);
        uintptr_t exit_addr = base + off + (uintptr_t)(intptr_t)exit_rel;
        if (exit_addr <= base + off + 64U) continue;

        size_t pos = off + sizeof(sig);
        size_t lim = (off + 112U < len) ? (off + 112U) : len;
        uintptr_t slow_addr = 0;
        while (pos + 5U <= lim) {
            X86Insn ins;
            if (!x86_decode_insn(code + pos, len - pos, &ins)) break;
            if (code[pos] == 0x83 && code[pos + 1U] == 0xf8 && code[pos + 2U] == 0x03 &&
                code[pos + 3U] == 0x74) {
                slow_addr = base + pos + 5U;
                break;
            }
            pos += ins.len;
        }
        if (slow_addr <= base + off + 64U) continue;
        out->func_addr  = base;
        out->func_len   = len;
        out->entry_addr = base + off;
        out->slow_addr  = slow_addr;
        out->exit_addr  = exit_addr;
        out->valid      = 1;
        return 1;
    }
    return 0;
}

static int fa_decode_esg_useprod(const uint8_t *code, size_t len, uintptr_t addr,
                                 uintptr_t flatmap_fn, FaEnInfo *out) {
    if (!code || len < 64U || !out || !out->gd_valid || !out->ud_valid || !flatmap_fn) return 0;
    int saw_out_lim = 0, saw_stats_off = 0, saw_ptot = 0, saw_call = 0;
    size_t pos = 0;
    while (pos < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) { pos++; continue; }
        if (ins.pfx_rep == 0xf2 && ins.op_class == 2 && ins.op == 0x10 &&
            ins.mem_base == 7 && ins.has_disp && ins.disp == 0x50) {
            saw_out_lim = 1;
        } else if (ins.pfx_rep == 0xf2 && ins.op_class == 2 && ins.op == 0x59 &&
                   ins.mem_base == 7 && ins.has_disp && ins.disp == 0x80) {
            saw_ptot = 1;
        } else if (ins.op_class == 1 && ins.op == 0x83 && (ins.reg & 7U) == 0U &&
                   ins.mem_base == 6 && ins.has_imm && ins.imm == 0x18) {
            saw_stats_off = 1;
        } else if (ins.op_class == 1 && ins.op == 0xe8 && ins.has_imm) {
            uintptr_t tgt = addr + pos + ins.len + (uintptr_t)(intptr_t)(int32_t)ins.imm;
            if (tgt == flatmap_fn) saw_call = 1;
        }
        pos += ins.len;
    }
    if (!saw_out_lim || !saw_stats_off || !saw_ptot || !saw_call) return 0;
    out->up_addr        = addr;
    out->up_len         = len;
    out->out_limit_off  = 0x50U;
    out->prod_total_off = 0x80U;
    out->stats_prod_off = 0x18U;
    out->up_valid       = 1;
    return 1;
}

// ============================================================================
// SpacePlatform::prospectChunksToCollector Auto-Discovery (FA_AC_OPT)
// ============================================================================

// ============================================================================
// AsteroidCollector Target Selection Discovery & Counter Decoder (FA_AC_RELAXED)
// ============================================================================

static int fa_ac_rel_no_interior_branch(const uint8_t *code, size_t len,
                                        uintptr_t base, uintptr_t site_start,
                                        uintptr_t site_end) {
    for (size_t pos = 0; pos < len;) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) return 0;
        if (ins.is_branch && !ins.is_ret && ins.has_imm) {
            int is_rel = (ins.op_class == 1 &&
                          ((ins.op >= 0x70 && ins.op <= 0x7f) ||
                           (ins.op >= 0xe0 && ins.op <= 0xe3) ||
                           ins.op == 0xeb || ins.op == 0xe8 || ins.op == 0xe9)) ||
                         (ins.op_class == 2 && ins.op >= 0x80 && ins.op <= 0x8f);
            if (is_rel) {
                uintptr_t tgt = base + pos + ins.len + (intptr_t)ins.imm;
                if (tgt > site_start && tgt < site_end) return 0;
            }
        }
        pos += ins.len;
    }
    return 1;
}

static int fa_ac_rel_entry_safe(const uint8_t *code, size_t len, uintptr_t base) {
    if (!code || len < 32U) return 0;
    size_t steal = 0;
    while (steal < 14U) {
        X86Insn ins;
        if (steal >= len || steal >= 48U) return 0;
        if (!x86_decode_insn(code + steal, len - steal, &ins)) return 0;
        if (ins.is_branch || ins.is_ret) return 0;
        if (ins.is_rip_rel && (!ins.has_disp || ins.has_imm)) return 0;
        steal += ins.len;
    }
    for (size_t pos = 0; pos < len;) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) return 0;
        if (ins.is_branch && !ins.is_ret && ins.has_imm) {
            int is_rel = (ins.op_class == 1 &&
                          ((ins.op >= 0x70 && ins.op <= 0x7f) ||
                           (ins.op >= 0xe0 && ins.op <= 0xe3) ||
                           ins.op == 0xeb || ins.op == 0xe8 || ins.op == 0xe9)) ||
                         (ins.op_class == 2 && ins.op >= 0x80 && ins.op <= 0x8f);
            if (is_rel) {
                uintptr_t tgt = base + pos + ins.len + (intptr_t)ins.imm;
                if (tgt > base && tgt < base + steal) return 0;
            }
        }
        pos += ins.len;
    }
    return 1;
}

static int fa_ac_rel_decode_blend(const uint8_t *blend_code, size_t blend_len,
                                  uintptr_t blend_addr, FaAcRelaxedInfo *out) {
    out->blend_valid = 0;
    out->blend_fail_step = 0;
    if (!blend_code || blend_len < 0x80 || blend_len > 4096U || !blend_addr) {
        out->blend_fail_step = 1U;
        return 0;
    }
    if (!fa_ac_rel_entry_safe(blend_code, blend_len, blend_addr)) {
        out->blend_fail_step = 2U;
        return 0;
    }
    int found = 0;
    for (size_t p = 0; p + 31U <= blend_len && p < 0x60U; p++) {
        // 48 8b 4f <to_end>   mov rcx, [rdi+to_end]
        // 48 8b 57 <fr_end>   mov rdx, [rdi+fr_end]
        // 48 2b 57 <fr_beg>   sub rdx, [rdi+fr_beg]
        // 48 c1 fa 02         sar rdx, 2
        // 48 2b 4f <to_beg>   sub rcx, [rdi+to_beg]
        // 48 c1 f9 02         sar rcx, 2
        // 48 39 ca            cmp rdx, rcx
        // 48 0f 47 ca         cmova rcx, rdx
        if (blend_code[p] == 0x48 && blend_code[p+1] == 0x8b && blend_code[p+2] == 0x4f &&
            blend_code[p+4] == 0x48 && blend_code[p+5] == 0x8b && blend_code[p+6] == 0x57 &&
            blend_code[p+8] == 0x48 && blend_code[p+9] == 0x2b && blend_code[p+10] == 0x57 &&
            blend_code[p+12] == 0x48 && blend_code[p+13] == 0xc1 && blend_code[p+14] == 0xfa && blend_code[p+15] == 0x02 &&
            blend_code[p+16] == 0x48 && blend_code[p+17] == 0x2b && blend_code[p+18] == 0x4f &&
            blend_code[p+20] == 0x48 && blend_code[p+21] == 0xc1 && blend_code[p+22] == 0xf9 && blend_code[p+23] == 0x02 &&
            blend_code[p+24] == 0x48 && blend_code[p+25] == 0x39 && blend_code[p+26] == 0xca &&
            blend_code[p+27] == 0x48 && blend_code[p+28] == 0x0f && blend_code[p+29] == 0x47 && blend_code[p+30] == 0xca) {
            out->blend_to_end_off   = blend_code[p+3];
            out->blend_from_end_off = blend_code[p+7];
            out->blend_from_beg_off = blend_code[p+11];
            out->blend_to_beg_off   = blend_code[p+19];
            found = 1;
            break;
        }
    }
    if (!found) {
        out->blend_fail_step = 3U;
        return 0;
    }
    out->blend_addr = blend_addr;
    out->blend_len  = blend_len;
    out->blend_valid = 1U;
    return 1;
}

static uintptr_t fa_ac_rel_find_single_call(const uint8_t *code, size_t len,
                                            uintptr_t base, uintptr_t target) {
    if (!code || !len || !target) return 0;
    uintptr_t found = 0;
    for (size_t pos = 0; pos + 5U <= len;) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) break;
        if (code[pos] == 0xe8 && ins.len == 5U && ins.has_imm) {
            uintptr_t tgt = base + pos + 5U + (intptr_t)ins.imm;
            if (tgt == target) {
                if (found) return 0;
                found = base + pos + 5U;
            }
        }
        pos += ins.len;
    }
    return found;
}

static int fa_decode_ac_relaxed(const uint8_t *upd_code, size_t upd_len, uintptr_t upd_addr,
                                const uint8_t *mtv_code, size_t mtv_len, uintptr_t mtv_addr,
                                const uint8_t *harv_code, size_t harv_len, uintptr_t harv_addr,
                                const uint8_t *settgt_code, size_t settgt_len, uintptr_t settgt_addr,
                                const uint8_t *blend_code, size_t blend_len, uintptr_t blend_addr,
                                const uint8_t *lose_code, size_t lose_len, uintptr_t lose_addr,
                                const FaAcInfo *ac_corrob,
                                FaAcRelaxedInfo *out) {
    memset(out, 0, sizeof(*out));
    if (!upd_code || upd_len < 0x1000U || upd_len > 0x4000U || !upd_addr ||
        !mtv_code || mtv_len < 0x180U || mtv_len > 0x1000U || !mtv_addr ||
        !harv_code || harv_len < 0x40U || harv_len > 0x1000U || !harv_addr ||
        !settgt_code || settgt_len < 0x80U || settgt_len > 0x8000U || !settgt_addr) {
        out->fail_step = 1U;
        return 0;
    }
    if (!ac_corrob || !ac_corrob->valid ||
        ac_corrob->chunk_spd_off != ac_corrob->chunk_pos_off + 16U ||
        ac_corrob->chunk_pos_off + 32U > 64U) {
        out->fail_step = 2U;
        return 0;
    }
    if (!fa_ac_rel_entry_safe(upd_code, upd_len, upd_addr) ||
        !fa_ac_rel_entry_safe(mtv_code, mtv_len, mtv_addr) ||
        !fa_ac_rel_entry_safe(harv_code, harv_len, harv_addr) ||
        !fa_ac_rel_entry_safe(settgt_code, settgt_len, settgt_addr)) {
        out->fail_step = 3U;
        return 0;
    }

    // --- Decode moveToValid ---
    uint32_t prosp_beg = 0, prosp_end = 0, filters_beg = 0, filters_end = 0;
    uint32_t cb_off = 0, cb_sf_off = 0, c1a = 0, c1b = 0, c2a = 0, c2b = 0;
    uint32_t ck_res_off = 0, ck_proto_off = 0;
    int have_magic40 = 0, have_pbeg = 0, have_pend = 0, have_res = 0, have_proto = 0;
    int have_fbeg = 0, have_fend = 0, have_cb = 0, have_cbsf = 0, have_c1 = 0, have_c2 = 0;

    for (size_t p = 0; p + 12U <= mtv_len; p++) {
        // mov rsi, [rdi+disp32]
        if (!have_pbeg && mtv_code[p] == 0x48 && mtv_code[p+1] == 0x8b && mtv_code[p+2] == 0xb7) {
            memcpy(&prosp_beg, mtv_code + p + 3, 4);
            have_pbeg = 1;
        }
        // mov rax, [rdi+disp32]
        if (!have_pend && have_pbeg && mtv_code[p] == 0x48 && mtv_code[p+1] == 0x8b && mtv_code[p+2] == 0x87) {
            memcpy(&prosp_end, mtv_code + p + 3, 4);
            have_pend = 1;
        }
        // movabs r15, 0xcccccccccccccccd
        if (!have_magic40 && mtv_code[p] == 0x49 && mtv_code[p+1] == 0xbf) {
            uint64_t m = 0;
            memcpy(&m, mtv_code + p + 2, 8);
            if (m == 0xcccccccccccccccdULL) have_magic40 = 1;
        }
        // test byte ptr [rsi+disp8], 1
        if (!have_res && mtv_code[p] == 0xf6 && mtv_code[p+1] == 0x46 && mtv_code[p+3] == 0x01) {
            ck_res_off = mtv_code[p+2];
            have_res = 1;
        }
        // mov r8, [r14+disp32] (filters_beg)
        if (!have_fbeg && have_res && mtv_code[p] == 0x4d && mtv_code[p+1] == 0x8b && mtv_code[p+2] == 0x86) {
            memcpy(&filters_beg, mtv_code + p + 3, 4);
            have_fbeg = 1;
        }
        // mov rdi, [r14+disp32] (filters_end)
        if (!have_fend && have_fbeg && mtv_code[p] == 0x49 && mtv_code[p+1] == 0x8b && mtv_code[p+2] == 0xbe) {
            memcpy(&filters_end, mtv_code + p + 3, 4);
            have_fend = 1;
        }
        // movzx r9d, word ptr [rsi+disp8] (chunk proto id)
        if (!have_proto && have_fend && mtv_code[p] == 0x44 && mtv_code[p+1] == 0x0f &&
            mtv_code[p+2] == 0xb7 && mtv_code[p+3] == 0x4e) {
            ck_proto_off = mtv_code[p+4];
            have_proto = 1;
        }
        // mov rdi, [r14+disp32] (cb_off, after proto)
        if (!have_cb && have_proto && mtv_code[p] == 0x49 && mtv_code[p+1] == 0x8b && mtv_code[p+2] == 0xbe) {
            memcpy(&cb_off, mtv_code + p + 3, 4);
            have_cb = 1;
        }
        // cmp byte ptr [rdi+disp32], 1 (cb_set_filters_off)
        if (!have_cbsf && have_cb && mtv_code[p] == 0x80 && mtv_code[p+1] == 0xbf && mtv_code[p+6] == 0x01) {
            memcpy(&cb_sf_off, mtv_code + p + 2, 4);
            have_cbsf = 1;
        }
        // mov r8, [rdi+c1b]; cmp r8, [rdi+c1a]
        if (!have_c1 && have_cbsf && p + 14U <= mtv_len &&
            mtv_code[p] == 0x4c && mtv_code[p+1] == 0x8b && mtv_code[p+2] == 0x87 &&
            mtv_code[p+7] == 0x4c && mtv_code[p+8] == 0x3b && mtv_code[p+9] == 0x87) {
            memcpy(&c1b, mtv_code + p + 3, 4);
            memcpy(&c1a, mtv_code + p + 10, 4);
            have_c1 = 1;
        }
        // mov r8, [rdi+c2a]; cmp [rdi+c2b], r8
        if (!have_c2 && have_c1 && p + 14U <= mtv_len &&
            mtv_code[p] == 0x4c && mtv_code[p+1] == 0x8b && mtv_code[p+2] == 0x87 &&
            mtv_code[p+7] == 0x4c && mtv_code[p+8] == 0x39 && mtv_code[p+9] == 0x87) {
            memcpy(&c2a, mtv_code + p + 3, 4);
            memcpy(&c2b, mtv_code + p + 10, 4);
            have_c2 = 1;
        }
    }
    if (!have_pbeg || !have_pend || !have_magic40 || !have_res || !have_proto ||
        !have_fbeg || !have_fend || !have_cb || !have_cbsf || !have_c1 || !have_c2) {
        out->fail_step = 4U;
        return 0;
    }
    if (prosp_end != prosp_beg + 8U || filters_end != filters_beg + 8U ||
        cb_off != ac_corrob->cb_off || cb_sf_off != ac_corrob->cb_set_filters_off ||
        filters_beg != ac_corrob->filters_beg_off || filters_end != ac_corrob->filters_end_off) {
        out->fail_step = 5U;
        return 0;
    }

    // --- Scan calls in AsteroidCollector::update() ---
    uintptr_t mtv_calls[8], harv_calls[4], settgt_calls[4], blend_calls[4];
    int n_mtv = 0, n_harv = 0, n_settgt = 0, n_blend = 0;
    for (size_t pos = 0; pos + 5U <= upd_len;) {
        X86Insn ins;
        if (!x86_decode_insn(upd_code + pos, upd_len - pos, &ins)) {
            out->fail_step = 6U;
            return 0;
        }
        if (upd_code[pos] == 0xe8 && ins.len == 5U && ins.has_imm) {
            uintptr_t tgt = upd_addr + pos + 5U + (intptr_t)ins.imm;
            uintptr_t site = upd_addr + pos;
            if (tgt == mtv_addr && n_mtv < 8) mtv_calls[n_mtv++] = site;
            else if (tgt == harv_addr && n_harv < 4) harv_calls[n_harv++] = site;
            else if (tgt == settgt_addr && n_settgt < 4) settgt_calls[n_settgt++] = site;
            else if (tgt == blend_addr && n_blend < 4) blend_calls[n_blend++] = site;
        }
        pos += ins.len;
    }
    if (n_mtv != 6 || n_harv != 2 || n_settgt != 2 || n_blend != 2) {
        out->fail_step = 7U;
        return 0;
    }
    uintptr_t mtv_init = mtv_calls[2];
    uintptr_t mtv_loop = mtv_calls[3];
    uintptr_t mtv_c0   = mtv_calls[4];
    uintptr_t mtv_cn   = mtv_calls[5];
    if (!(mtv_init < mtv_loop && mtv_loop < settgt_calls[0] &&
          settgt_calls[0] < mtv_c0 && mtv_c0 < mtv_cn &&
          mtv_cn < settgt_calls[1] &&
          harv_calls[0] > mtv_loop && harv_calls[1] > harv_calls[0] &&
          harv_calls[1] < settgt_calls[0] &&
          blend_calls[0] < mtv_init && blend_calls[1] > mtv_cn)) {
        out->fail_step = 8U;
        return 0;
    }

    // --- Find start_addr between mtv_init and mtv_loop ---
    uintptr_t start_addr = 0, visit_addr = 0;
    int32_t slot_best_idx = 0, slot_head = 0;
    for (uintptr_t a = mtv_init + 5U; a + 24U < mtv_loop; a++) {
        size_t off = (size_t)(a - upd_addr);
        // 48 c7 85 <disp32> ff ff ff ff  (mov qword [rbp+slot_best_idx], -1)
        // 45 31 ff                        (xor r15d, r15d)
        // 45 31 ed                        (xor r13d, r13d)
        // 66 0f 29 65 <disp8>             (movapd [rbp+slot_head], xmm4)
        // eb <rel8>                       (jmp visit_addr)
        if (upd_code[off] == 0x48 && upd_code[off+1] == 0xc7 && upd_code[off+2] == 0x85 &&
            upd_code[off+7] == 0xff && upd_code[off+8] == 0xff && upd_code[off+9] == 0xff && upd_code[off+10] == 0xff &&
            upd_code[off+11] == 0x45 && upd_code[off+12] == 0x31 && upd_code[off+13] == 0xff &&
            upd_code[off+14] == 0x45 && upd_code[off+15] == 0x31 && upd_code[off+16] == 0xed &&
            upd_code[off+17] == 0x66 && upd_code[off+18] == 0x0f && upd_code[off+19] == 0x29 && upd_code[off+20] == 0x65 &&
            upd_code[off+22] == 0xeb) {
            memcpy(&slot_best_idx, upd_code + off + 3, 4);
            slot_head = (int8_t)upd_code[off+21];
            start_addr = a;
            visit_addr = a + 24U + (int8_t)upd_code[off+23];
            break;
        }
    }
    if (!start_addr || visit_addr <= mtv_loop + 5U || visit_addr >= harv_calls[0]) {
        out->fail_step = 9U;
        return 0;
    }

    // --- Verify loop_inc_addr and decode exit_addr after mtv_loop ---
    uintptr_t loop_inc_addr = mtv_loop - 9U;
    size_t lio = (size_t)(loop_inc_addr - upd_addr);
    if (upd_code[lio] != 0x49 || upd_code[lio+1] != 0xff || upd_code[lio+2] != 0xc7 ||
        upd_code[lio+3] != 0x4c || upd_code[lio+4] != 0x89 || upd_code[lio+5] != 0xd7 ||
        upd_code[lio+6] != 0x4c || upd_code[lio+7] != 0x89 || upd_code[lio+8] != 0xfe) {
        out->fail_step = 10U;
        return 0;
    }
    int32_t slot_col = 0;
    uintptr_t exit_addr = 0;
    {
        size_t p = (size_t)(mtv_loop + 5U - upd_addr);
        if (upd_code[p] != 0x4c || upd_code[p+1] != 0x8b || upd_code[p+2] != 0x55) {
            out->fail_step = 11U;
            return 0;
        }
        slot_col = (int8_t)upd_code[p+3];
        // Expect jae exit_addr immediately before visit_addr
        size_t vo = (size_t)(visit_addr - upd_addr);
        if (vo < 6U || upd_code[vo-6] != 0x0f || upd_code[vo-5] != 0x83) {
            out->fail_step = 12U;
            return 0;
        }
        int32_t jrel = 0;
        memcpy(&jrel, upd_code + vo - 4, 4);
        exit_addr = visit_addr + (intptr_t)jrel;
    }
    if (exit_addr <= harv_calls[1] || exit_addr >= settgt_calls[0]) {
        out->fail_step = 13U;
        return 0;
    }

    // --- Verify 14-byte visit_addr triple ---
    {
        size_t vo = (size_t)(visit_addr - upd_addr);
        if (upd_code[vo+0] != 0x4b || upd_code[vo+1] != 0x8d || upd_code[vo+2] != 0x34 || upd_code[vo+3] != 0xbf ||
            upd_code[vo+4] != 0x48 || upd_code[vo+5] != 0x8b || upd_code[vo+6] != 0x5c || upd_code[vo+7] != 0xf1 || upd_code[vo+8] != 0x08 ||
            upd_code[vo+9] != 0x66 || upd_code[vo+10] != 0x0f || upd_code[vo+11] != 0x10 || upd_code[vo+12] != 0x4b ||
            upd_code[vo+13] != (uint8_t)ac_corrob->chunk_pos_off ||
            upd_code[vo+14] != 0x66 || upd_code[vo+15] != 0x0f || upd_code[vo+16] != 0x10 || upd_code[vo+17] != 0x53 ||
            upd_code[vo+18] != (uint8_t)ac_corrob->chunk_spd_off) {
            out->fail_step = 14U;
            return 0;
        }
    }

    // --- Verify exit_addr (9 bytes: test r13, r13; je exit_zero) ---
    uintptr_t exit_zero = 0;
    {
        size_t eo = (size_t)(exit_addr - upd_addr);
        if (upd_code[eo+0] != 0x4d || upd_code[eo+1] != 0x85 || upd_code[eo+2] != 0xed ||
            upd_code[eo+3] != 0x0f || upd_code[eo+4] != 0x84) {
            out->fail_step = 15U;
            return 0;
        }
        int32_t jrel = 0;
        memcpy(&jrel, upd_code + eo + 5, 4);
        exit_zero = exit_addr + 9U + (intptr_t)jrel;
    }

    // --- Decode remaining frame slots between visit_resume and exit_addr ---
    int32_t slot_min_dist = 0, slot_speed = 0, slot_lo = 0, slot_hi = 0, slot_best_score = 0;
    int32_t slot_best_xy = 0;
    uint32_t plat_speed_off = 0, center_off = 0;
    int have_md = 0, have_ps = 0, have_sp = 0, have_lo = 0, have_hi = 0, have_ct = 0, have_bs = 0;
    int have_hi_cmp = 0, have_out_cmp = 0, have_in_cmp = 0, have_id_cmp = 0;
    for (size_t p = (size_t)(visit_addr + 14U - upd_addr); p + 8U <= (size_t)(exit_addr - upd_addr); p++) {
        if (!have_md && upd_code[p] == 0xf2 && upd_code[p+1] == 0x0f && upd_code[p+2] == 0x5f && upd_code[p+3] == 0x5d) {
            slot_min_dist = (int8_t)upd_code[p+4];
            have_md = 1;
        }
        if (!have_ps && upd_code[p] == 0x66 && upd_code[p+1] == 0x41 && upd_code[p+2] == 0x0f &&
            upd_code[p+3] == 0x16 && upd_code[p+4] == 0x84 && upd_code[p+5] == 0x24) {
            memcpy(&plat_speed_off, upd_code + p + 6, 4);
            have_ps = 1;
        }
        if (!have_sp && upd_code[p] == 0xf2 && upd_code[p+1] == 0x0f && upd_code[p+2] == 0x5e && upd_code[p+3] == 0x9d) {
            memcpy(&slot_speed, upd_code + p + 4, 4);
            have_sp = 1;
        }
        if (!have_lo && upd_code[p] == 0x66 && upd_code[p+1] == 0x0f && upd_code[p+2] == 0xc2 && upd_code[p+3] == 0x8d && upd_code[p+8] == 0x05) {
            memcpy(&slot_lo, upd_code + p + 4, 4);
            have_lo = 1;
        }
        if (!have_hi && upd_code[p] == 0x66 && upd_code[p+1] == 0x0f && upd_code[p+2] == 0x28 && upd_code[p+3] == 0x95) {
            memcpy(&slot_hi, upd_code + p + 4, 4);
            have_hi = 1;
            if (p + 13U <= (size_t)(exit_addr - upd_addr) &&
                upd_code[p+8] == 0x66 && upd_code[p+9] == 0x0f && upd_code[p+10] == 0xc2 &&
                upd_code[p+11] == 0xd3 && upd_code[p+12] == 0x05) {
                have_hi_cmp = 1;
            }
        }
        if (!have_ct && upd_code[p] == 0x66 && upd_code[p+1] == 0x41 && upd_code[p+2] == 0x0f && upd_code[p+3] == 0x10 && upd_code[p+4] == 0x8a) {
            memcpy(&center_off, upd_code + p + 5, 4);
            have_ct = 1;
        }
        if (!have_out_cmp && have_ct && upd_code[p] == 0x66 && upd_code[p+1] == 0x0f &&
            upd_code[p+2] == 0x2e && upd_code[p+3] == 0xc1 && upd_code[p+4] == 0x73) {
            have_out_cmp = 1;
        }
        if (!have_bs && upd_code[p] == 0xf2 && upd_code[p+1] == 0x0f && upd_code[p+2] == 0x10 && upd_code[p+3] == 0x85) {
            memcpy(&slot_best_score, upd_code + p + 4, 4);
            have_bs = 1;
            if (p + 14U <= (size_t)(exit_addr - upd_addr) &&
                upd_code[p+8] == 0x66 && upd_code[p+9] == 0x0f && upd_code[p+10] == 0x2e &&
                upd_code[p+11] == 0xc1 && upd_code[p+12] == 0x0f && upd_code[p+13] == 0x86) {
                have_in_cmp = 1;
            }
        }
        if (!have_id_cmp && have_in_cmp && upd_code[p] == 0x66 && upd_code[p+1] == 0x41 &&
            upd_code[p+2] == 0x39 && upd_code[p+3] == 0x45 && upd_code[p+4] == (uint8_t)ck_proto_off) {
            have_id_cmp = 1;
        }
    }
    if (!have_md || !have_ps || !have_sp || !have_lo || !have_hi || !have_ct || !have_bs) {
        out->fail_step = 16U;
        return 0;
    }
    if (plat_speed_off != ac_corrob->plat_speed_off || center_off != ac_corrob->center_off) {
        out->fail_step = 17U;
        return 0;
    }
    if (!have_hi_cmp || !have_out_cmp || !have_in_cmp || !have_id_cmp) {
        out->fail_step = 20U;
        return 0;
    }
    // Decode and validate exact 4-instruction Mode 4 winner-store block before loop_inc_addr:
    //   movsd %xmm1, slot_best_score(%rbp)   (f2 0f 11 8d <disp32>)
    //   mov   %rbx, %r13                     (49 89 dd)
    //   mov   %r15, slot_best_idx(%rbp)      (4c 89 bd <disp32>)
    //   movapd %xmm3, slot_best_xy(%rbp)     (66 0f 29 9d <disp32>)
    int have_bxy = 0;
    for (size_t p = (size_t)(start_addr - upd_addr); p + 26U <= lio; p++) {
        if (upd_code[p] == 0xf2 && upd_code[p+1] == 0x0f && upd_code[p+2] == 0x11 && upd_code[p+3] == 0x8d &&
            upd_code[p+8] == 0x49 && upd_code[p+9] == 0x89 && upd_code[p+10] == 0xdd &&
            upd_code[p+11] == 0x4c && upd_code[p+12] == 0x89 && upd_code[p+13] == 0xbd &&
            upd_code[p+18] == 0x66 && upd_code[p+19] == 0x0f && upd_code[p+20] == 0x29 && upd_code[p+21] == 0x9d) {
            int32_t d_bs = 0, d_bi = 0, d_bxy = 0;
            memcpy(&d_bs,  upd_code + p + 4,  4);
            memcpy(&d_bi,  upd_code + p + 14, 4);
            memcpy(&d_bxy, upd_code + p + 22, 4);
            if (d_bs == slot_best_score && d_bi == slot_best_idx && d_bxy != 0) {
                slot_best_xy = d_bxy;
                have_bxy = 1;
                break;
            }
        }
    }
    if (!have_bxy || slot_best_xy == 0) {
        out->fail_step = 19U;
        return 0;
    }
    // Decode arm stride from `add r14, imm32` before blend_calls[0]
    uint32_t arm_stride = 0x210U;
    for (size_t p = (size_t)(blend_calls[0] - upd_addr) - 0x80U; p + 7U < (size_t)(blend_calls[0] - upd_addr); p++) {
        if (upd_code[p] == 0x49 && upd_code[p+1] == 0x81 && upd_code[p+2] == 0xc6) {
            memcpy(&arm_stride, upd_code + p + 3, 4);
            break;
        }
    }

    // --- Interior branch safety checks on all 3 mid-function sites ---
    if (!fa_ac_rel_no_interior_branch(upd_code, upd_len, upd_addr, start_addr, start_addr + 11U) ||
        !fa_ac_rel_no_interior_branch(upd_code, upd_len, upd_addr, visit_addr, visit_addr + 14U) ||
        !fa_ac_rel_no_interior_branch(upd_code, upd_len, upd_addr, exit_addr, exit_addr + 9U)) {
        out->fail_step = 18U;
        return 0;
    }

    out->upd_addr     = upd_addr;     out->upd_len     = upd_len;
    out->mtv_addr     = mtv_addr;     out->mtv_len     = mtv_len;
    out->harv_addr    = harv_addr;    out->harv_len    = harv_len;
    out->set_tgt_addr = settgt_addr;  out->set_tgt_len = settgt_len;

    out->start_addr   = start_addr;   out->start_resume = start_addr + 11U; out->start_len = 11U;
    memcpy(out->start_orig, upd_code + (start_addr - upd_addr), 11U);
    out->visit_addr   = visit_addr;   out->visit_resume = visit_addr + 14U; out->visit_len = 14U;
    memcpy(out->visit_orig, upd_code + (visit_addr - upd_addr), 14U);
    out->exit_addr    = exit_addr;    out->exit_nonzero = exit_addr + 9U;   out->exit_zero = exit_zero; out->exit_len = 9U;
    memcpy(out->exit_orig, upd_code + (exit_addr - upd_addr), 9U);
    out->loop_inc_addr = loop_inc_addr;

    out->mtv_ret_early0  = mtv_calls[0] + 5U;
    out->mtv_ret_earlyN  = mtv_calls[1] + 5U;
    out->mtv_ret_init    = mtv_init + 5U;
    out->mtv_ret_loop    = mtv_loop + 5U;
    out->mtv_ret_clean0  = mtv_c0 + 5U;
    out->mtv_ret_cleanN  = mtv_cn + 5U;
    out->harv_ret1       = harv_calls[0] + 5U;
    out->harv_ret2       = harv_calls[1] + 5U;
    out->set_tgt_ret_sel   = settgt_calls[0] + 5U;
    out->set_tgt_ret_retgt = settgt_calls[1] + 5U;
    out->blend_ret_search  = blend_calls[0] + 5U;
    out->blend_ret_pass2   = blend_calls[1] + 5U;
    out->blend_ret_focus   = lose_code ? fa_ac_rel_find_single_call(lose_code, lose_len, lose_addr, blend_addr) : 0;
    out->blend_ret_setup   = fa_ac_rel_find_single_call(settgt_code, settgt_len, settgt_addr, blend_addr);

    out->slot_col        = slot_col;
    out->slot_head       = slot_head;
    out->slot_min_dist   = slot_min_dist;
    out->slot_best_score = slot_best_score;
    out->slot_best_idx   = slot_best_idx;
    out->slot_speed      = slot_speed;
    out->slot_best_xy    = slot_best_xy;
    out->slot_lo         = slot_lo;
    out->slot_hi         = slot_hi;

    out->arms_beg_off        = 0x128U;
    out->arms_end_off        = 0x130U;
    out->arm_stride          = arm_stride;
    out->prosp_beg_off       = prosp_beg;
    out->prosp_end_off       = prosp_end;
    out->prosp_cap_off       = prosp_end + 8U;
    out->prosp_slot_stride   = 40U;
    out->prosp_target_off    = 8U;
    out->prosp_owner_off     = 0x20U;
    out->filters_beg_off     = filters_beg;
    out->filters_end_off     = filters_end;
    out->cb_off              = cb_off;
    out->cb_set_filters_off  = cb_sf_off;
    out->conn1_a             = c1a;
    out->conn1_b             = c1b;
    out->conn2_a             = c2a;
    out->conn2_b             = c2b;
    out->center_off          = center_off;
    out->plat_chunks_beg_off = ac_corrob->chunks_beg_off;
    out->plat_chunks_end_off = ac_corrob->chunks_end_off;
    out->plat_speed_off      = plat_speed_off;
    out->chunk_proto_off     = ck_proto_off;
    out->chunk_reserved_off  = ck_res_off;
    out->chunk_pos_off       = ac_corrob->chunk_pos_off;
    out->chunk_spd_off       = ac_corrob->chunk_spd_off;

    (void)fa_ac_rel_decode_blend(blend_code, blend_len, blend_addr, out);
    out->valid = 1U;
    return 1;
}

static int fa_decode_ac_prospect(const uint8_t *code, size_t len, uintptr_t addr,
                                 uintptr_t add_fn, FaAcInfo *out) {
    if (!code || len < 0x180 || len > 4096U || !add_fn || !out) return 0;

    // Verify no internal branch jumps into [addr, addr + 14) so a direct entry jump is safe.
    for (size_t pos = 0; pos < len;) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) return 0;
        if (ins.is_branch && !ins.is_ret && ins.has_imm) {
            if ((ins.op_class == 1 && (ins.op == 0xeb || ins.op == 0xe9 || (ins.op >= 0x70 && ins.op <= 0x7f))) ||
                (ins.op_class == 2 && ins.op >= 0x80 && ins.op <= 0x8f)) {
                uintptr_t tgt = addr + pos + ins.len + (uintptr_t)(intptr_t)ins.imm;
                if (tgt >= addr && tgt < addr + 14U) return 0;
            }
        }
        pos += ins.len;
    }

    int got_flags = 0, got_cb = 0, got_cb_filt = 0, got_c1 = 0, got_c2 = 0, got_fvec = 0;
    int got_needs = 0, got_pmap = 0, got_interval = 0, got_mtick = 0, got_ntick = 0;
    int got_chunks = 0, got_sar6 = 0, got_proto = 0, got_qual = 0, got_psub = 0;
    int got_prad = 0, got_qtbl = 0, got_qrad = 0, got_center = 0, got_sqrt2 = 0;
    int got_add_call = 0, got_cpos = 0, got_cspd = 0, got_pspd = 0;

    uint32_t conn_offs[4] = {0, 0, 0, 0};
    int nconn = 0;
    uint32_t fvec_offs[2] = {0, 0};
    int nfvec = 0;
    uint32_t chunk_r14_offs[2] = {0, 0};
    int nchunk_r14 = 0;
    uint32_t r14_off_seen = 0;
    int saw_mov_rsi_rbx = 0;
    int saw_r15_sub_rax = 0;

    for (size_t pos = 0; pos < len;) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins)) return 0;
        int32_t d = ins.has_disp ? ins.disp : 0;

        // testb $imm8, disp(%rsi)
        if (!got_flags && pos < 16U && ins.op_class == 1 && ins.op == 0xf6 && (ins.reg & 7U) == 0U &&
            ins.mod != 3 && ins.mem_base == 6 && ins.has_disp && ins.has_imm) {
            out->flags_off  = (uint32_t)d;
            out->flags_mask = (uint8_t)ins.imm;
            got_flags = 1;
        }
        // mov disp(%rsi), %rax (cb_off)
        else if (!got_cb && got_flags && !saw_mov_rsi_rbx && ins.op_class == 1 && (ins.rex & 8U) &&
                 ins.op == 0x8b && ins.mod != 3 && ins.reg == 0 && ins.mem_base == 6 && ins.has_disp && d >= 0x80) {
            out->cb_off = (uint32_t)d;
            got_cb = 1;
            saw_mov_rsi_rbx = 1;
        }
        // cmpb $1, disp(%rax)
        else if (!got_cb_filt && got_cb && ins.op_class == 1 && ins.op == 0x80 && (ins.reg & 7U) == 7U &&
                 ins.mod != 3 && ins.mem_base == 0 && ins.has_disp && ins.has_imm && ins.imm == 1) {
            out->cb_set_filters_off = (uint32_t)d;
            got_cb_filt = 1;
        }
        // 4 wire vector pointer offsets on %rax (two adjacent pairs)
        else if (got_cb_filt && nconn < 4 && ins.op_class == 1 && (ins.rex & 8U) &&
                 (ins.op == 0x8b || ins.op == 0x3b || ins.op == 0x39) && ins.mod != 3 &&
                 ins.mem_base == 0 && ins.has_disp && d >= 0x40 && d < 0x200) {
            conn_offs[nconn++] = (uint32_t)d;
        }
        // 2 filter vector pointer offsets on %rbx
        else if (nconn == 4 && nfvec < 2 && ins.op_class == 1 && (ins.rex & 8U) &&
                 (ins.op == 0x8b || ins.op == 0x3b) && ins.mod != 3 &&
                 ins.mem_base == 3 && ins.has_disp && d >= 0x80 && d < 0x200) {
            fvec_offs[nfvec++] = (uint32_t)d;
        }
        // movb $0, disp(%rbx)
        else if (!got_needs && nfvec == 2 && ins.op_class == 1 && ins.op == 0xc6 && (ins.reg & 7U) == 0U &&
                 ins.mod != 3 && ins.mem_base == 3 && ins.has_disp && ins.has_imm && ins.imm == 0) {
            out->needs_prospect_off = (uint32_t)d;
            got_needs = 1;
        }
        // mov disp(%r14), %rax (plat_map_off)
        else if (!got_pmap && got_needs && ins.op_class == 1 && (ins.rex & 8U) &&
                 ins.op == 0x8b && ins.mod != 3 && ins.reg == 0 && ins.mem_base == 14 && ins.has_disp) {
            out->plat_map_off = (uint32_t)d;
            got_pmap = 1;
        }
        // mov $imm32, %ecx (prospect_interval)
        else if (!got_interval && got_pmap && ins.op_class == 1 && ins.op == 0xb9 && ins.has_imm && ins.imm > 0) {
            out->prospect_interval = (uint32_t)ins.imm;
            got_interval = 1;
        }
        // add disp(%rax), %rcx (map_tick_off)
        else if (!got_mtick && got_interval && ins.op_class == 1 && (ins.rex & 8U) &&
                 ins.op == 0x03 && ins.mod != 3 && ins.reg == 1 && ins.mem_base == 0 && ins.has_disp) {
            out->map_tick_off = (uint32_t)d;
            got_mtick = 1;
        }
        // mov %rcx, disp(%rbx) (next_tick_off)
        else if (!got_ntick && got_mtick && ins.op_class == 1 && (ins.rex & 8U) &&
                 ins.op == 0x89 && ins.mod != 3 && ins.reg == 1 && ins.mem_base == 3 && ins.has_disp) {
            out->next_tick_off = (uint32_t)d;
            got_ntick = 1;
        }
        // mov disp(%r14), %r15 / %rax (chunks_end_off / chunks_beg_off)
        else if (!got_chunks && got_ntick && nchunk_r14 < 2 && ins.op_class == 1 && (ins.rex & 8U) &&
                 ins.op == 0x8b && ins.mod != 3 && ins.mem_base == 14 && ins.has_disp &&
                 (ins.reg == 15 || ins.reg == 0)) {
            chunk_r14_offs[nchunk_r14++] = (uint32_t)d;
        }
        // sub %rax, %r15
        else if (!saw_r15_sub_rax && nchunk_r14 == 2 && ins.op_class == 1 && (ins.rex & 8U) &&
                 ins.op == 0x29 && ins.mod == 3 && ins.reg == 0 && ins.rm == 15) {
            saw_r15_sub_rax = 1;
            if (chunk_r14_offs[0] == chunk_r14_offs[1] + 8U) {
                out->chunks_beg_off = chunk_r14_offs[1];
                out->chunks_end_off = chunk_r14_offs[0];
                got_chunks = 1;
            }
        }
        // sar $6, %r15
        else if (!got_sar6 && got_chunks && ins.op_class == 1 && (ins.rex & 8U) &&
                 ins.op == 0xc1 && (ins.reg & 7U) == 7U && ins.rm == 15 && ins.has_imm && ins.imm == 6) {
            got_sar6 = 1;
        }
        // mov disp(%rbx), %rax (ent_proto_off)
        else if (!got_proto && got_sar6 && ins.op_class == 1 && (ins.rex & 8U) &&
                 ins.op == 0x8b && ins.mod != 3 && ins.reg == 0 && ins.mem_base == 3 && ins.has_disp) {
            out->ent_proto_off = (uint32_t)d;
            got_proto = 1;
        }
        // movzbl disp(%rbx), %ecx (ent_qual_off)
        else if (!got_qual && got_proto && ins.op_class == 2 && ins.op == 0xb6 &&
                 ins.mod != 3 && ins.mem_base == 3 && ins.has_disp) {
            out->ent_qual_off = (uint32_t)d;
            got_qual = 1;
        }
        // mov disp(%rax), %rax (proto_sub_off)
        else if (!got_psub && got_qual && ins.op_class == 1 && (ins.rex & 8U) &&
                 ins.op == 0x8b && ins.mod != 3 && ins.reg == 0 && ins.mem_base == 0 && ins.has_disp) {
            out->proto_sub_off = (uint32_t)d;
            got_psub = 1;
        }
        // movsd disp(%rax), %xmm5 (proto_radius_off)
        else if (!got_prad && got_psub && ins.pfx_rep == 0xf2 && ins.op_class == 2 && ins.op == 0x10 &&
                 ins.mod != 3 && ins.mem_base == 0 && ins.has_disp) {
            out->proto_radius_off = (uint32_t)d;
            got_prad = 1;
        }
        // mov qual_table(%rip), %rax
        else if (!got_qtbl && got_prad && ins.op_class == 1 && (ins.rex & 8U) &&
                 ins.op == 0x8b && ins.is_rip_rel && ins.has_disp) {
            out->qual_table_addr = addr + pos + ins.len + (uintptr_t)(intptr_t)ins.disp;
            got_qtbl = 1;
        }
        // addsd disp(%rax), %xmm5 (qual_radius_off)
        else if (!got_qrad && got_qtbl && ins.pfx_rep == 0xf2 && ins.op_class == 2 && ins.op == 0x58 &&
                 ins.mod != 3 && ins.mem_base == 0 && ins.has_disp) {
            out->qual_radius_off = (uint32_t)d;
            got_qrad = 1;
        }
        // movupd disp(%rbx), %xmm6 (center_off)
        else if (!got_center && got_qrad && ins.pfx66 && ins.op_class == 2 && ins.op == 0x10 &&
                 ins.mod != 3 && ins.mem_base == 3 && ins.has_disp) {
            out->center_off = (uint32_t)d;
            got_center = 1;
        }
        // mulsd sqrt2(%rip), %xmm5
        else if (!got_sqrt2 && got_center && ins.pfx_rep == 0xf2 && ins.op_class == 2 && ins.op == 0x59 &&
                 ins.is_rip_rel && ins.has_disp) {
            uintptr_t caddr = addr + pos + ins.len + (uintptr_t)(intptr_t)ins.disp;
            uint64_t bits = 0;
            memcpy(&bits, (const void *)caddr, 8);
            if (bits == 0x3ff6a09e667f3bcdULL) got_sqrt2 = 1;
        }
        // call addProspectiveChunk
        else if (!got_add_call && got_sqrt2 && ins.op_class == 1 && ins.op == 0xe8 && ins.has_imm) {
            uintptr_t tgt = addr + pos + ins.len + (uintptr_t)(intptr_t)ins.imm;
            if (tgt == add_fn) {
                out->add_fn = tgt;
                got_add_call = 1;
            }
        }
        // movupd disp(%rsi,%r12,1), %xmm* (chunk_pos_off, chunk_spd_off)
        else if (got_add_call && ins.pfx66 && ins.op_class == 2 && ins.op == 0x10 &&
                 ins.has_sib && ins.sib_base == 6 && ins.sib_index == 12 && ins.sib_scale == 1 && ins.has_disp) {
            if (!got_cpos) {
                out->chunk_pos_off = (uint32_t)d;
                got_cpos = 1;
            } else if (!got_cspd) {
                out->chunk_spd_off = (uint32_t)d;
                got_cspd = 1;
            }
        }
        // movhpd disp(%r14), %xmm2 (plat_speed_off)
        else if (!got_pspd && got_cspd && ins.pfx66 && ins.op_class == 2 && ins.op == 0x16 &&
                 ins.mod != 3 && ins.mem_base == 14 && ins.has_disp) {
            out->plat_speed_off = (uint32_t)d;
            got_pspd = 1;
        }
        (void)r14_off_seen;
        pos += ins.len;
    }

    if (nconn == 4) {
        if (conn_offs[1] + 8U == conn_offs[0]) { out->conn1_a = conn_offs[1]; out->conn1_b = conn_offs[0]; got_c1 = 1; }
        else if (conn_offs[0] + 8U == conn_offs[1]) { out->conn1_a = conn_offs[0]; out->conn1_b = conn_offs[1]; got_c1 = 1; }
        if (conn_offs[2] + 8U == conn_offs[3]) { out->conn2_a = conn_offs[2]; out->conn2_b = conn_offs[3]; got_c2 = 1; }
        else if (conn_offs[3] + 8U == conn_offs[2]) { out->conn2_a = conn_offs[3]; out->conn2_b = conn_offs[2]; got_c2 = 1; }
    }
    if (nfvec == 2) {
        if (fvec_offs[0] + 8U == fvec_offs[1]) { out->filters_beg_off = fvec_offs[0]; out->filters_end_off = fvec_offs[1]; got_fvec = 1; }
        else if (fvec_offs[1] + 8U == fvec_offs[0]) { out->filters_beg_off = fvec_offs[1]; out->filters_end_off = fvec_offs[0]; got_fvec = 1; }
    }

    if (!got_flags || !got_cb || !got_cb_filt || !got_c1 || !got_c2 || !got_fvec ||
        !got_needs || !got_pmap || !got_interval || !got_mtick || !got_ntick ||
        !got_chunks || !got_sar6 || !got_proto || !got_qual || !got_psub ||
        !got_prad || !got_qtbl || !got_qrad || !got_center || !got_sqrt2 ||
        !got_add_call || !got_cpos || !got_cspd || !got_pspd) {
        return 0;
    }

    out->addr     = addr;
    out->func_len = len;
    out->valid    = 1;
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

static int fa_decode_new_call(const uint8_t *code, size_t len, uintptr_t base,
                              uintptr_t znwm_addr, uintptr_t *out_ret_pc,
                              uint32_t *out_size) {
    if (!code || len == 0 || !znwm_addr) return 0;
    size_t limit = (len < 96U) ? len : 96U;
    size_t off = 0;
    uint32_t last_rdi_imm = 0;
    int have_rdi = 0;
    while (off < limit) {
        X86Insn ins;
        if (!x86_decode_insn(code + off, len - off, &ins) || ins.len == 0) return 0;
        if (ins.is_ret) return 0;
        if (ins.is_branch && ins.op != 0xe8) return 0;

        if (ins.len == 5 && code[off] == 0xbf) {
            memcpy(&last_rdi_imm, code + off + 1, 4);
            have_rdi = 1;
        } else if (ins.len == 7 && code[off] == 0x48 && code[off + 1] == 0xc7 &&
                   code[off + 2] == 0xc7) {
            memcpy(&last_rdi_imm, code + off + 3, 4);
            have_rdi = 1;
        } else if (ins.len == 5 && code[off] == 0xe8) {
            int32_t rel = 0;
            memcpy(&rel, code + off + 1, 4);
            uintptr_t target = base + off + 5U + (uintptr_t)(intptr_t)rel;
            if (target == znwm_addr && have_rdi &&
                last_rdi_imm >= 256U && last_rdi_imm <= 4096U &&
                (last_rdi_imm & 63U) == 0U) {
                if (out_ret_pc) *out_ret_pc = base + off + 5U;
                if (out_size)   *out_size   = last_rdi_imm;
                return 1;
            }
            return 0;
        }
        off += ins.len;
    }
    return 0;
}

// ============================================================================
// Radar::update Sector Search Geometry Decoder (FA_RADAR_SCAN)
// ============================================================================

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
    if (((16U + 8U * npushes + sub_imm) & 15U) != 0U) {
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
            if (memcmp((const void *)daddr, expected_dirs, sizeof(expected_dirs)) != 0) {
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
// CraftingMachine::craftWithCurrentRecipe Electric Path Decoder (FA_CRAFT_OPT)
// ============================================================================

static inline double fa_craft_read_f64(uintptr_t addr) {
    double v = 0.0;
    memcpy(&v, (const void *)addr, sizeof(v));
    return v;
}

static inline int32_t fa_craft_read_i32(uintptr_t addr) {
    int32_t v = 0;
    memcpy(&v, (const void *)addr, sizeof(v));
    return v;
}

static inline uintptr_t fa_craft_read_ptr(uintptr_t addr) {
    uintptr_t v = 0;
    memcpy(&v, (const void *)addr, sizeof(v));
    return v;
}

static int fa_craft_decode_rel32_branch(const uint8_t *code, size_t max_len,
                                        uintptr_t pc, uint8_t op, uintptr_t *out_tgt) {
    if (op == 0xe9 || op == 0xe8) {
        if (max_len < 5U || code[0] != op) return 0;
        int32_t rel = 0;
        memcpy(&rel, code + 1, 4);
        *out_tgt = pc + 5U + (uintptr_t)(intptr_t)rel;
        return 5;
    }
    if (op == 0xeb) {
        if (max_len < 2U || code[0] != 0xeb) return 0;
        *out_tgt = pc + 2U + (uintptr_t)(intptr_t)(int8_t)code[1];
        return 2;
    }
    return 0;
}

// Decodes RIP-relative `movsd xmm, [rip+disp32]` (f2 0f 10 modrm disp32) or
// `divsd xmm, [rip+disp32]` (f2 0f 5e modrm disp32) or `addsd` (f2 0f 58).
static int fa_craft_match_sd_rip(const uint8_t *p, size_t len, uint8_t op2,
                                 uintptr_t pc, uintptr_t *out_addr) {
    if (len < 8U || p[0] != 0xf2 || p[1] != 0x0f || p[2] != op2) return 0;
    if ((p[3] & 0xc7) != 0x05) return 0;
    int32_t disp = 0;
    memcpy(&disp, p + 4, 4);
    *out_addr = pc + 8U + (uintptr_t)(intptr_t)disp;
    return 8;
}

static int fa_craft_match_rbp_sd(const uint8_t *p, size_t len, uint8_t op2,
                                 int32_t *out_disp, int *out_len) {
    if (len < 5U || p[0] != 0xf2 || p[1] != 0x0f || p[2] != op2) return 0;
    uint8_t mod = (p[3] >> 6) & 3U;
    uint8_t rm  = p[3] & 7U;
    if (rm != 5U) return 0;
    if (mod == 1U) {
        *out_disp = (int32_t)(int8_t)p[4];
        *out_len = 5;
        return 1;
    }
    if (mod == 2U && len >= 8U) {
        int32_t d = 0;
        memcpy(&d, p + 4, 4);
        *out_disp = d;
        *out_len = 8;
        return 1;
    }
    return 0;
}

static int fa_craft_decode_binary(FaCraftInfo *out) {
    if (!out || !out->craft_addr || out->craft_len < 0x900U ||
        !out->speed_addr || out->speed_len < 0x30U ||
        !out->anim_addr || out->anim_len < 0x10U) {
        if (out) out->fail_step = 1U;
        return 0;
    }
    const uint8_t *code = (const uint8_t *)out->craft_addr;
    size_t clen = out->craft_len;
    uintptr_t base = out->craft_addr;

    // 0. Decode recipe_id_off from `movzx eax, word ptr [rdi+disp32]` (0f b7 87 disp32) near entry
    for (size_t i = 0; i + 7U <= 32U && i + 7U <= clen; i++) {
        if (code[i] == 0x0f && code[i + 1] == 0xb7 && code[i + 2] == 0x87) {
            memcpy(&out->recipe_id_off, code + i + 3U, 4);
            break;
        }
    }

    // 1. Find 5-entry EnergySourceType switch dispatch:
    //    mov rax, [rbx+es_off]
    //    movzx ecx, byte ptr [rax+es_type_off]
    //    cmp rcx, 4
    //    ja ...
    //    lea rdx, [rip+disp32]
    //    movsxd rcx, dword ptr [rdx+rcx*4]
    //    add rcx, rdx
    //    jmp rcx
    uintptr_t jt_addr = 0;
    uint32_t es_off = 0, es_type_off = 0;
    for (size_t i = 0; i + 32U <= clen; i++) {
        // cmp rcx, 4: 48 83 f9 04
        if (code[i] != 0x48 || code[i + 1] != 0x83 || code[i + 2] != 0xf9 || code[i + 3] != 0x04)
            continue;
        size_t p = i + 4U;
        // ja rel32 (0f 87) or ja rel8 (77)
        if (p + 6U <= clen && code[p] == 0x0f && code[p + 1] == 0x87) p += 6U;
        else if (p + 2U <= clen && code[p] == 0x77) p += 2U;
        else continue;
        // lea rdx, [rip+disp32]: 48 8d 15 disp32
        if (p + 7U > clen || code[p] != 0x48 || code[p + 1] != 0x8d || code[p + 2] != 0x15)
            continue;
        int32_t jt_disp = 0;
        memcpy(&jt_disp, code + p + 3U, 4);
        uintptr_t cand_jt = base + p + 7U + (uintptr_t)(intptr_t)jt_disp;
        p += 7U;
        // movsxd rcx, [rdx+rcx*4]: 48 63 0c 8a
        // add rcx, rdx: 48 01 d1
        // jmp rcx: ff e1
        if (p + 9U > clen ||
            memcmp(code + p, "\x48\x63\x0c\x8a\x48\x01\xd1\xff\xe1", 9) != 0)
            continue;
        // Back up for mov rax, [rbx+es_off] (48 8b 83 disp32) and movzx ecx, byte [rax+es_type_off] (0f b6 48 disp8)
        if (i >= 11U &&
            code[i - 11] == 0x48 && code[i - 10] == 0x8b && code[i - 9] == 0x83 &&
            code[i - 4] == 0x0f && code[i - 3] == 0xb6 && code[i - 2] == 0x48) {
            memcpy(&es_off, code + i - 8, 4);
            es_type_off = (uint32_t)code[i - 1];
            jt_addr = cand_jt;
            break;
        }
    }
    if (!jt_addr) { out->fail_step = 2U; return 0; }

    int32_t jt1 = fa_craft_read_i32(jt_addr + 4U);
    uintptr_t elec = jt_addr + (uintptr_t)(intptr_t)jt1;
    if (elec < base || elec >= base + clen) { out->fail_step = 2U; return 0; }
    out->jt_addr        = jt_addr;
    out->electric_entry = elec;
    out->es_off         = es_off;
    out->es_type_off    = es_type_off;

    // 2. Walk from electric_entry to extract offsets and constants.
    size_t pos = (size_t)(elec - base);
    size_t scan_end = (pos + 0x160U < clen) ? (pos + 0x160U) : clen;
    int got_proto = 0, got_pe = 0, got_eqf = 0, got_qual = 0, got_eqa = 0;
    int got_ec = 0, got_k10k = 0, got_k1 = 0, got_chunk = 0, got_ebuf_ld = 0, got_ebuf_st = 0;
    int got_surf = 0, got_poll = 0, got_ratio = 0;
    uintptr_t poll_je_end = 0;

    while (pos < scan_end && !got_ratio) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, clen - pos, &ins) || ins.len == 0) break;
        const uint8_t *p = code + pos;
        uintptr_t pc = base + pos;

        if (!got_proto && ins.len == 4 && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x4b) {
            out->proto_off = (uint32_t)p[3]; got_proto = 1;
        } else if (got_proto && !got_pe && ins.len == 8 && p[0] == 0xf2 && p[1] == 0x0f && p[2] == 0x10 && p[3] == 0x81) {
            memcpy(&out->proto_energy_off, p + 4, 4); got_pe = 1;
        } else if (got_pe && !got_eqf && ins.len == 7 && p[0] == 0x80 && p[1] == 0xb9 && p[6] == 0x01) {
            memcpy(&out->proto_eq_flag_off, p + 2, 4); got_eqf = 1;
        } else if (got_eqf && !got_qual && ins.len == 7 && p[0] == 0x0f && p[1] == 0xb6 && p[2] == 0x93) {
            memcpy(&out->qual_off, p + 3, 4); got_qual = 1;
        } else if (got_qual && !got_eqa && ins.len == 7 && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0xb1) {
            memcpy(&out->proto_eq_arr_off, p + 3, 4); got_eqa = 1;
        } else if (got_eqa && !got_ec && ins.len == 9 && p[0] == 0xf2 && p[1] == 0x44 && p[2] == 0x0f && p[3] == 0x2a && p[4] == 0x83) {
            memcpy(&out->eff_cons_off, p + 5, 4); got_ec = 1;
        } else if (got_ec && !got_k10k) {
            uintptr_t ka = 0;
            if (fa_craft_match_sd_rip(p, ins.len, 0x10, pc, &ka)) {
                if (fa_craft_read_f64(ka) != 10000.0) return 0;
                out->k_10000_addr = ka; got_k10k = 1;
            }
        } else if (got_k10k && !got_k1) {
            uintptr_t ka = 0;
            if (fa_craft_match_sd_rip(p, ins.len, 0x10, pc, &ka)) {
                if (fa_craft_read_f64(ka) != 1.0) return 0;
                out->k_1_0_addr = ka; got_k1 = 1;
            }
        } else if (got_k1 && !got_chunk && ins.len == 7 && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0xbb) {
            memcpy(&out->chunk_off, p + 3, 4); got_chunk = 1;
        } else if (got_chunk && !got_ebuf_ld && ins.len == 5 && p[0] == 0xf2 && p[1] == 0x0f && p[2] == 0x10 && p[3] == 0x40) {
            out->es_energy_off = (uint32_t)p[4]; got_ebuf_ld = 1;
        } else if (got_ebuf_ld && !got_ebuf_st && ins.len == 5 && p[0] == 0xf2 && p[1] == 0x0f && p[2] == 0x11 && p[3] == 0x70) {
            if ((uint32_t)p[4] != out->es_energy_off) return 0;
            got_ebuf_st = 1;
        } else if (got_ebuf_st && !got_surf && ins.len == 7 && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x8f) {
            memcpy(&out->chunk_surf_off, p + 3, 4); got_surf = 1;
        } else if (got_surf && !got_poll && ins.len == 7 && p[0] == 0x0f && p[1] == 0xb7 && p[2] == 0x89) {
            memcpy(&out->surf_poll_off, p + 3, 4); got_poll = 1;
        } else if (got_poll && !got_ratio && ins.len == 6 && p[0] == 0x0f && p[1] == 0x84) {
            int32_t rel = 0;
            memcpy(&rel, p + 2, 4);
            out->ratio_addr = pc + 6U + (uintptr_t)(intptr_t)rel;
            poll_je_end = pc + 6U;
            got_ratio = 1;
        }
        pos += ins.len;
    }
    if (!got_ratio || out->ratio_addr < base || out->ratio_addr >= base + clen) { out->fail_step = 3U; return 0; }

    // Optional zero-emission check right after `je ratio_addr`:
    //   cmp byte ptr [rax+es_owner_off], 2; jne @non_equip
    //   ...
    //   @non_equip: movss xmm0, [rax+es_emiss_off]
    if (poll_je_end) {
        size_t ep = (size_t)(poll_je_end - base);
        if (ep + 10U <= clen &&
            code[ep] == 0x80 && code[ep + 1] == 0x78 && code[ep + 3] == 0x02 &&
            code[ep + 4] == 0x0f && code[ep + 5] == 0x85) {
            int32_t rel = 0;
            memcpy(&rel, code + ep + 6U, 4);
            uintptr_t ne = poll_je_end + 10U + (uintptr_t)(intptr_t)rel;
            if (ne >= base && ne + 5U <= base + clen) {
                const uint8_t *q = (const uint8_t *)ne;
                if (q[0] == 0xf3 && q[1] == 0x0f && q[2] == 0x10 && q[3] == 0x40) {
                    out->es_owner_off   = (uint32_t)code[ep + 2];
                    out->es_emiss_off   = (uint32_t)q[4];
                    out->has_zero_emiss = 1U;
                }
            }
        }
    }

    // 3. Follow ratio_addr -> jmp speed_call_addr -> call [rax+vtbl_speed_off] ->
    //    mulsd xmm0, [rbp+speed_slot] -> ... -> call [rax+vtbl_anim_off] -> rejoin_after_anim
    size_t rpos = (size_t)(out->ratio_addr - base);
    size_t rend = (rpos + 0x90U < clen) ? (rpos + 0x90U) : clen;
    uintptr_t speed_call_addr = 0;
    while (rpos < rend) {
        uintptr_t tgt = 0;
        int bl = fa_craft_decode_rel32_branch(code + rpos, clen - rpos, base + rpos, 0xe9, &tgt);
        if (!bl) bl = fa_craft_decode_rel32_branch(code + rpos, clen - rpos, base + rpos, 0xeb, &tgt);
        if (bl && tgt >= base && tgt < base + clen) {
            speed_call_addr = tgt;
            break;
        }
        X86Insn ins;
        if (!x86_decode_insn(code + rpos, clen - rpos, &ins) || ins.len == 0) break;
        rpos += ins.len;
    }
    if (!speed_call_addr) { out->fail_step = 4U; return 0; }
    out->speed_call_addr = speed_call_addr;

    size_t spos = (size_t)(speed_call_addr - base);
    size_t send = (spos + 0x60U < clen) ? (spos + 0x60U) : clen;
    int got_vspd = 0, got_sslot = 0, got_vanim = 0;
    while (spos < send && !got_vanim) {
        X86Insn ins;
        if (!x86_decode_insn(code + spos, clen - spos, &ins) || ins.len == 0) break;
        const uint8_t *p = code + spos;
        if (!got_vspd && ins.len == 6 && p[0] == 0xff && p[1] == 0x90) {
            memcpy(&out->vtbl_speed_off, p + 2, 4); got_vspd = 1;
        } else if (got_vspd && !got_sslot) {
            int ml = 0;
            if (fa_craft_match_rbp_sd(p, ins.len, 0x59, &out->speed_slot, &ml)) {
                got_sslot = 1;
            }
        } else if (got_sslot && !got_vanim && ins.len == 6 && p[0] == 0xff && p[1] == 0x90) {
            memcpy(&out->vtbl_anim_off, p + 2, 4);
            out->rejoin_after_anim = base + spos + ins.len;
            got_vanim = 1;
        }
        spos += ins.len;
    }
    if (!got_vanim || out->rejoin_after_anim >= base + clen) { out->fail_step = 5U; return 0; }

    // 4. Decode rejoin_after_anim: movsd xmm2, [rbp+speed_slot]; movsd xmm0, [rbx+prog_off];
    //    mov r15b, 1; ... jne prod_addr; jp prod_addr
    size_t apos = (size_t)(out->rejoin_after_anim - base);
    size_t aend = (apos + 0x40U < clen) ? (apos + 0x40U) : clen;
    int got_prog = 0;
    uintptr_t prod_addr = 0;
    while (apos < aend && !prod_addr) {
        X86Insn ins;
        if (!x86_decode_insn(code + apos, clen - apos, &ins) || ins.len == 0) break;
        const uint8_t *p = code + apos;
        uintptr_t pc = base + apos;
        if (!got_prog && ins.len == 8 && p[0] == 0xf2 && p[1] == 0x0f && p[2] == 0x10 && p[3] == 0x83) {
            memcpy(&out->prog_off, p + 4, 4); got_prog = 1;
        } else if (got_prog && ins.len == 6 && p[0] == 0x0f && p[1] == 0x85) {
            int32_t rel = 0;
            memcpy(&rel, p + 2, 4);
            prod_addr = pc + 6U + (uintptr_t)(intptr_t)rel;
        }
        apos += ins.len;
    }
    if (!prod_addr || prod_addr < base || prod_addr >= base + clen) { out->fail_step = 6U; return 0; }
    out->prod_addr = prod_addr;

    // 5. Decode prod_addr -> eff_prod_off, cached_prod_off, recipe_prod_cap_off, prod_slot, k_60_0_addr, rejoin_after_prod
    size_t ppos = (size_t)(prod_addr - base);
    size_t pend = (ppos + 0x80U < clen) ? (ppos + 0x80U) : clen;
    int got_ep = 0, got_cp = 0, got_cap = 0, got_pslot = 0, got_k60 = 0;
    while (ppos < pend && !got_k60) {
        X86Insn ins;
        if (!x86_decode_insn(code + ppos, clen - ppos, &ins) || ins.len == 0) break;
        const uint8_t *p = code + ppos;
        uintptr_t pc = base + ppos;
        if (!got_ep && ins.len == 6 && p[0] == 0x8b && p[1] == 0x83) {
            memcpy(&out->eff_prod_off, p + 2, 4); got_ep = 1;
        } else if (got_ep && !got_cp && ins.len == 6 && p[0] == 0x8b && p[1] == 0x8b) {
            memcpy(&out->cached_prod_off, p + 2, 4); got_cp = 1;
        } else if (got_cp && !got_cap && ins.len == 7 && p[0] == 0x41 && p[1] == 0x8b && p[2] == 0x8e) {
            memcpy(&out->recipe_prod_cap_off, p + 3, 4); got_cap = 1;
        } else if (got_cap && !got_pslot) {
            int ml = 0;
            if (fa_craft_match_rbp_sd(p, ins.len, 0x11, &out->prod_slot, &ml)) {
                got_pslot = 1;
            }
        } else if (got_pslot && !got_k60) {
            uintptr_t ka = 0;
            if (fa_craft_match_sd_rip(p, ins.len, 0x5e, pc, &ka)) {
                if (fa_craft_read_f64(ka) != 60.0) return 0;
                out->k_60_0_addr = ka;
                out->rejoin_after_prod = pc + ins.len;
                got_k60 = 1;
            }
        }
        ppos += ins.len;
    }
    if (!got_k60 || out->rejoin_after_prod >= base + clen) { out->fail_step = 7U; return 0; }

    // Extract recipe_energy_off from `movsd xmm1, [r14+disp32]` shortly after rejoin_after_prod
    size_t repos = (size_t)(out->rejoin_after_prod - base);
    size_t reend = (repos + 0x30U < clen) ? (repos + 0x30U) : clen;
    while (repos < reend) {
        X86Insn ins;
        if (!x86_decode_insn(code + repos, clen - repos, &ins) || ins.len == 0) break;
        const uint8_t *p = code + repos;
        if (ins.len == 9 && p[0] == 0xf2 && p[1] == 0x41 && p[2] == 0x0f && p[3] == 0x10 && p[4] == 0x8e) {
            memcpy(&out->recipe_energy_off, p + 5, 4);
            break;
        }
        repos += ins.len;
    }

    // 6. Decode CraftingMachine::getCraftingSpeed() const
    const uint8_t *sc = (const uint8_t *)out->speed_addr;
    size_t slen = out->speed_len;
    size_t sp = 0;
    int got_sp_proto = 0, got_sp_off = 0, got_sqa = 0, got_espd = 0;
    while (sp < slen) {
        X86Insn ins;
        if (!x86_decode_insn(sc + sp, slen - sp, &ins) || ins.len == 0) break;
        const uint8_t *p = sc + sp;
        if (!got_sp_proto && ins.len == 4 && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x47) {
            if ((uint32_t)p[3] != out->proto_off) return 0;
            got_sp_proto = 1;
        } else if (got_sp_proto && !got_sp_off && ins.len == 8 && p[0] == 0xf2 && p[1] == 0x0f && p[2] == 0x10 && p[3] == 0x88) {
            memcpy(&out->proto_speed_off, p + 4, 4); got_sp_off = 1;
        } else if (got_sp_off && !got_sqa && ins.len == 7 && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x80) {
            memcpy(&out->proto_sq_arr_off, p + 3, 4); got_sqa = 1;
        } else if (got_sqa && !got_espd && ins.len == 8 && p[0] == 0xf2 && p[1] == 0x0f && p[2] == 0x2a && p[3] == 0x87) {
            memcpy(&out->eff_spd_off, p + 4, 4); got_espd = 1;
        }
        sp += ins.len;
    }
    if (!got_espd || out->eff_spd_off != out->eff_cons_off + 4U) { out->fail_step = 8U; return 0; }

    // Bounds-check 8-bit displacement fields used by the machine-code emitter.
    if (out->proto_off > 0x7fU || out->es_energy_off > 0x7fU ||
        (out->has_zero_emiss && (out->es_owner_off > 0x7fU || out->es_emiss_off > 0x7fU))) {
        out->fail_step = 8U;
        return 0;
    }

    // 7. Verify candidate vtables match speed_addr and anim_addr.
    if (out->vptr_asm) {
        if (fa_craft_read_ptr(out->vptr_asm + out->vtbl_speed_off) != out->speed_addr ||
            fa_craft_read_ptr(out->vptr_asm + out->vtbl_anim_off)  != out->anim_addr) {
            out->vptr_asm = 0;
        }
    }
    if (out->vptr_fur) {
        if (fa_craft_read_ptr(out->vptr_fur + out->vtbl_speed_off) != out->speed_addr ||
            fa_craft_read_ptr(out->vptr_fur + out->vtbl_anim_off)  != out->anim_addr) {
            out->vptr_fur = 0;
        }
    }
    if (out->vptr_silo) {
        if (fa_craft_read_ptr(out->vptr_silo + out->vtbl_speed_off) != out->speed_addr ||
            fa_craft_read_ptr(out->vptr_silo + out->vtbl_anim_off)  != out->anim_addr) {
            out->vptr_silo = 0;
        }
    }
    if (!out->vptr_asm || !out->vptr_fur) { out->fail_step = 8U; return 0; }

    out->fail_step = 0U;
    out->valid = 1U;
    return 1;
}

typedef struct {
    uintptr_t start;
    uintptr_t end;
} FaCraftMidReadRange;

static int fa_cmid_addr_readable(const FaCraftMidReadRange *rr, int nrr, uintptr_t addr, size_t len) {
    if (len == 0U || addr + len < addr) return 0;
    for (int i = 0; i < nrr; i++) {
        if (addr >= rr[i].start && addr + len <= rr[i].end) return 1;
    }
    return 0;
}

static int fa_decode_craft_mid(
    const FaCraftInfo *craft,
    int build_id_ok,
    const uint8_t *upd_code, size_t upd_len, uintptr_t upd_addr,
    const uint8_t *asm_use_code, size_t asm_use_len, uintptr_t asm_use_addr,
    const uint8_t *fur_use_code, size_t fur_use_len, uintptr_t fur_use_addr,
    const uint8_t *try_prod_code, size_t try_prod_len, uintptr_t try_prod_addr,
    const uint8_t *es_ext_code, size_t es_ext_len, uintptr_t es_ext_addr,
    const uint8_t *chunk_poll_code, size_t chunk_poll_len, uintptr_t chunk_poll_addr,
    uintptr_t vptr_asm, size_t ztv_asm_size,
    uintptr_t vptr_fur, size_t ztv_fur_size,
    uintptr_t elec_es_vtable, size_t elec_es_ztv_size,
    uintptr_t recipe_list_obj_addr, size_t recipe_list_obj_size,
    const FaCraftMidReadRange *rr, int nrr,
    FaCraftMidInfo *out) {
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    out->build_id_ok = build_id_ok ? 1U : 0U;

    // Step 1: basic preconditions & extents
    if (!craft || !build_id_ok || !craft->valid || !craft->has_zero_emiss ||
        !craft->recipe_id_off || !craft->recipe_energy_off ||
        !upd_code || upd_len < 0x490U || !upd_addr ||
        !asm_use_code || asm_use_len < 0x18U || !asm_use_addr ||
        !fur_use_code || fur_use_len < 0x38U || !fur_use_addr ||
        !try_prod_code || try_prod_len < 0x180U || !try_prod_addr ||
        !es_ext_code || es_ext_len < 0xc0U || !es_ext_addr ||
        !chunk_poll_code || chunk_poll_len < 0x60U || !chunk_poll_addr ||
        !vptr_asm || !vptr_fur || !elec_es_vtable ||
        ztv_asm_size < (0x10U + 0x13c8U + 8U) ||
        ztv_fur_size < (0x10U + 0x13c8U + 8U) ||
        elec_es_ztv_size < (0x10U + 0x48U + 8U) ||
        !rr || nrr <= 0) {
        out->fail_step = 1U;
        return 0;
    }

    if (!fa_cmid_addr_readable(rr, nrr, vptr_asm + 0x12d8U, 8U) ||
        !fa_cmid_addr_readable(rr, nrr, vptr_asm + 0x1310U, 8U) ||
        !fa_cmid_addr_readable(rr, nrr, vptr_asm + 0x1388U, 8U) ||
        !fa_cmid_addr_readable(rr, nrr, vptr_asm + 0x13c0U, 8U) ||
        !fa_cmid_addr_readable(rr, nrr, vptr_fur + 0x12d8U, 8U) ||
        !fa_cmid_addr_readable(rr, nrr, vptr_fur + 0x1310U, 8U) ||
        !fa_cmid_addr_readable(rr, nrr, vptr_fur + 0x1388U, 8U) ||
        !fa_cmid_addr_readable(rr, nrr, vptr_fur + 0x13c0U, 8U) ||
        !fa_cmid_addr_readable(rr, nrr, elec_es_vtable + 0x48U, 8U)) {
        out->fail_step = 1U;
        return 0;
    }

    // Step 2: exact vtable slot verification (reject RocketSilo/derived classes)
    if (vptr_asm == vptr_fur ||
        (craft->vptr_silo && (vptr_asm == craft->vptr_silo || vptr_fur == craft->vptr_silo))) {
        out->fail_step = 2U;
        return 0;
    }
    if (fa_craft_read_ptr(vptr_asm + 0x12d8U) != upd_addr ||
        fa_craft_read_ptr(vptr_asm + 0x1310U) != craft->speed_addr ||
        fa_craft_read_ptr(vptr_asm + 0x1388U) != asm_use_addr ||
        fa_craft_read_ptr(vptr_asm + 0x13c0U) != craft->anim_addr ||
        fa_craft_read_ptr(vptr_fur + 0x12d8U) != upd_addr ||
        fa_craft_read_ptr(vptr_fur + 0x1310U) != craft->speed_addr ||
        fa_craft_read_ptr(vptr_fur + 0x1388U) != fur_use_addr ||
        fa_craft_read_ptr(vptr_fur + 0x13c0U) != craft->anim_addr ||
        fa_craft_read_ptr(elec_es_vtable + 0x48U) != es_ext_addr) {
        out->fail_step = 2U;
        return 0;
    }

    // Step 3: validate AssemblingMachine & Furnace useRecipeOnSource wrappers
    int asm_es_ok = 0, asm_jmp_ok = 0;
    for (size_t pos = 0; pos < asm_use_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(asm_use_code + pos, asm_use_len - pos, &ins) || ins.len == 0) break;
        const uint8_t *p = asm_use_code + pos;
        uintptr_t pc = asm_use_addr + pos;
        if (!asm_es_ok && ins.len == 7 && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x87) {
            uint32_t d = 0; memcpy(&d, p + 3, 4);
            if (d == craft->es_off) asm_es_ok = 1;
        } else if (ins.len == 5 && p[0] == 0xe9) {
            uintptr_t tgt = pc + 5U + (uintptr_t)(intptr_t)(int32_t)ins.imm;
            if (tgt == craft->craft_addr) asm_jmp_ok = 1;
        }
        pos += ins.len;
    }
    int fur_rid_ok = 0, fur_es_ok = 0, fur_jmp_ok = 0;
    for (size_t pos = 0; pos < fur_use_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(fur_use_code + pos, fur_use_len - pos, &ins) || ins.len == 0) break;
        const uint8_t *p = fur_use_code + pos;
        uintptr_t pc = fur_use_addr + pos;
        if (!fur_rid_ok && ins.len == 8 && p[0] == 0x66 && p[1] == 0x83 && p[2] == 0xbf && p[7] == 0x00) {
            uint32_t d = 0; memcpy(&d, p + 3, 4);
            if (d == craft->recipe_id_off) fur_rid_ok = 1;
        } else if (fur_rid_ok && !fur_es_ok && ins.len == 7 && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x87) {
            uint32_t d = 0; memcpy(&d, p + 3, 4);
            if (d == craft->es_off) fur_es_ok = 1;
        } else if (fur_es_ok && ins.len == 5 && p[0] == 0xe9) {
            uintptr_t tgt = pc + 5U + (uintptr_t)(intptr_t)(int32_t)ins.imm;
            if (tgt == craft->craft_addr) fur_jmp_ok = 1;
        }
        pos += ins.len;
    }
    if (!asm_es_ok || !asm_jmp_ok || !fur_rid_ok || !fur_es_ok || !fur_jmp_ok) {
        out->fail_step = 3U;
        return 0;
    }

    // Step 4: decode CraftingMachine::update()
    int got_drop = 0, got_cmf = 0, got_hprod = 0, got_rvec_tail = 0;
    int got_param = 0, got_item_ing = 0, got_fluid_prod = 0, got_es_skip = 0;
    int got_mirror_src = 0, got_ent_word = 0, got_sleep = 0;
    uintptr_t recipe_vec_tail = 0;
    uint32_t drop_target_off = 0, cm_flags_off = 0, proto_health_prod_off = 0;
    uint32_t recipe_is_param_off = 0, recipe_item_ing_off = 0, recipe_fluid_prod_off = 0;
    uint32_t entity_mirror_src_off = 0, entity_word_off = 0, sleep_reason_off = 0;

    for (size_t pos = 0; pos < upd_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(upd_code + pos, upd_len - pos, &ins) || ins.len == 0) break;
        const uint8_t *p = upd_code + pos;
        uintptr_t pc = upd_addr + pos;
        // mov 0x280(%rdi), %r14 : 4c 8b b7 disp32
        if (!got_drop && ins.len == 7 && p[0] == 0x4c && p[1] == 0x8b && p[2] == 0xb7) {
            memcpy(&drop_target_off, p + 3, 4);
            got_drop = 1;
        }
        // testb $0x40, 0x28a(%rbx) : f6 83 disp32 40
        else if (got_drop && !got_cmf && ins.len == 7 && p[0] == 0xf6 && p[1] == 0x83 && p[6] == 0x40) {
            memcpy(&cm_flags_off, p + 2, 4);
            got_cmf = 1;
        }
        // movss 0x13f8(%r13), %xmm1 : f3 41 0f 10 8d disp32
        else if (got_cmf && !got_hprod && ins.len == 9 &&
                 p[0] == 0xf3 && p[1] == 0x41 && p[2] == 0x0f && p[3] == 0x10 && p[4] == 0x8d) {
            memcpy(&proto_health_prod_off, p + 5, 4);
            got_hprod = 1;
        }
        // mov rip(%rip), %rcx : 48 8b 0d disp32 (after recipe_id load at 0x25fd865)
        else if (got_hprod && !got_rvec_tail && ins.len == 7 &&
                 p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x0d && pos >= 0x2a0U && pos <= 0x320U) {
            int32_t d = 0; memcpy(&d, p + 3, 4);
            recipe_vec_tail = pc + 7U + (uintptr_t)(intptr_t)d;
            got_rvec_tail = 1;
        }
        // cmpb $0, 0x19a(%r13) : 41 80 bd disp32 00
        else if (got_rvec_tail && !got_param && ins.len == 8 &&
                 p[0] == 0x41 && p[1] == 0x80 && p[2] == 0xbd && p[7] == 0x00) {
            memcpy(&recipe_is_param_off, p + 3, 4);
            got_param = 1;
        }
        // cmpw $0, 0x390(%r13) : 66 41 83 bd disp32 00
        else if (got_param && !got_item_ing && ins.len == 9 &&
                 p[0] == 0x66 && p[1] == 0x41 && p[2] == 0x83 && p[3] == 0xbd && p[8] == 0x00) {
            memcpy(&recipe_item_ing_off, p + 4, 4);
            got_item_ing = 1;
        }
        // cmpl $0, 0x384(%r13) : 41 83 bd disp32 00
        else if (got_item_ing && !got_fluid_prod && ins.len == 8 &&
                 p[0] == 0x41 && p[1] == 0x83 && p[2] == 0xbd && p[7] == 0x00) {
            memcpy(&recipe_fluid_prod_off, p + 3, 4);
            got_fluid_prod = 1;
        }
        // movb $0xb, 0x28b(%rbx) : c6 83 disp32 0b
        else if (got_fluid_prod && !got_sleep && ins.len == 7 &&
                 p[0] == 0xc6 && p[1] == 0x83 && p[6] == 0x0b) {
            memcpy(&sleep_reason_off, p + 2, 4);
            got_sleep = 1;
        }
        // test $0xfb, %al : a8 fb (source update skip)
        else if (got_fluid_prod && !got_es_skip && ins.len == 2 && p[0] == 0xa8 && p[1] == 0xfb) {
            got_es_skip = 1;
        }
        // testb $0x1, 0xd0(%rbx) : f6 83 disp32 01
        else if (got_es_skip && !got_mirror_src && ins.len == 7 &&
                 p[0] == 0xf6 && p[1] == 0x83 && p[6] == 0x01) {
            memcpy(&entity_mirror_src_off, p + 2, 4);
            got_mirror_src = 1;
        }
        // mov 0x14(%rbx), %eax : 8b 43 disp8
        else if (got_mirror_src && !got_ent_word && ins.len == 3 && p[0] == 0x8b && p[1] == 0x43) {
            entity_word_off = (uint32_t)p[2];
            got_ent_word = 1;
        }
        pos += ins.len;
    }
    if (!got_drop || !got_cmf || !got_hprod || !got_rvec_tail || !got_param ||
        !got_item_ing || !got_fluid_prod || !got_es_skip || !got_mirror_src || !got_ent_word) {
        out->fail_step = 4U;
        return 0;
    }

    // Step 5: validate craftWithCurrentRecipe()
    const uint8_t *cc = (const uint8_t *)craft->craft_addr;
    size_t clen = craft->craft_len;
    uintptr_t cbase = craft->craft_addr;
    uintptr_t recipe_vec_craft = 0;
    int got_try_call = 0, got_rqual = 0, got_emiss_mul = 0, got_eff_poll = 0, got_eid = 0;
    int got_cpoll_call = 0, got_sat_add = 0, got_bonus_st = 0;
    uint32_t recipe_emiss_mul_off = 0, eff_poll_off = 0, proto_entity_id_off = 0;
    uint32_t bonus_off = 0, recipe_qual_off = 0;

    // Already-patched guard on electric jump-table entry
    if (!fa_cmid_addr_readable(rr, nrr, craft->jt_addr + 4U, 4U)) {
        out->fail_step = 5U;
        return 0;
    }
    int32_t jt1 = fa_craft_read_i32(craft->jt_addr + 4U);
    if (craft->jt_addr + (uintptr_t)(intptr_t)jt1 != craft->electric_entry) {
        out->fail_step = 5U;
        return 0;
    }

    for (size_t pos = 0; pos < clen; ) {
        X86Insn ins;
        if (!x86_decode_insn(cc + pos, clen - pos, &ins) || ins.len == 0) break;
        const uint8_t *p = cc + pos;
        uintptr_t pc = cbase + pos;
        if (!recipe_vec_craft && ins.len == 7 && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x0d && pos < 0x40U) {
            int32_t d = 0; memcpy(&d, p + 3, 4);
            recipe_vec_craft = pc + 7U + (uintptr_t)(intptr_t)d;
        }
        if (ins.len == 5 && p[0] == 0xe8) {
            uintptr_t tgt = pc + 5U + (uintptr_t)(intptr_t)(int32_t)ins.imm;
            if (tgt == try_prod_addr) got_try_call = 1;
            if (tgt == chunk_poll_addr) got_cpoll_call = 1;
        }
        // cmp %r12b, 0x28e(%rbx) : 44 38 a3 disp32
        if (!got_rqual && ins.len == 7 && p[0] == 0x44 && p[1] == 0x38 && p[2] == 0xa3) {
            memcpy(&recipe_qual_off, p + 3, 4);
            got_rqual = 1;
        }
        // movsd 0x280(%rdx), %xmm3 : f2 0f 10 9a disp32 (in electric arm)
        if (!got_emiss_mul && pc >= craft->electric_entry && ins.len == 8 &&
            p[0] == 0xf2 && p[1] == 0x0f && p[2] == 0x10 && p[3] == 0x9a) {
            memcpy(&recipe_emiss_mul_off, p + 4, 4);
            got_emiss_mul = 1;
        }
        // cvtsi2sdl 0x224(%rbx), %xmm4 : f2 0f 2a a3 disp32 (in electric arm)
        if (got_emiss_mul && !got_eff_poll && ins.len == 8 &&
            p[0] == 0xf2 && p[1] == 0x0f && p[2] == 0x2a && p[3] == 0xa3) {
            memcpy(&eff_poll_off, p + 4, 4);
            got_eff_poll = 1;
        }
        // movzwl 0x1c8(%rcx), %esi : 0f b7 b1 disp32 (in electric arm)
        if (got_eff_poll && !got_eid && ins.len == 7 &&
            p[0] == 0x0f && p[1] == 0xb7 && p[2] == 0xb1) {
            memcpy(&proto_entity_id_off, p + 3, 4);
            got_eid = 1;
        }
        // cmovo %edx, %eax : 0f 40 c2
        if (!got_sat_add && ins.len == 3 && p[0] == 0x0f && p[1] == 0x40 && p[2] == 0xc2) {
            got_sat_add = 1;
        }
        // movsd %xmm0, 0x1f8(%rbx) : f2 0f 11 83 disp32 (after sat_add, nonfinishing arm)
        if (got_sat_add && !got_bonus_st && ins.len == 8 &&
            p[0] == 0xf2 && p[1] == 0x0f && p[2] == 0x11 && p[3] == 0x83) {
            memcpy(&bonus_off, p + 4, 4);
            got_bonus_st = 1;
        }
        pos += ins.len;
    }
    if (!recipe_vec_craft || recipe_vec_craft != recipe_vec_tail ||
        (recipe_list_obj_addr && (recipe_vec_craft != recipe_list_obj_addr || recipe_list_obj_size != 24U)) ||
        !got_try_call || !got_emiss_mul || !got_eff_poll || !got_eid ||
        !got_cpoll_call || !got_sat_add || !got_bonus_st) {
        out->fail_step = 5U;
        return 0;
    }

    // Step 6: validate tryToProduceAndEject() (bonus epsilon 1e-6, deleted flag, recipe ID field)
    int got_eps = 0, got_del = 0, got_rid_field = 0, got_prog_cmp = 0;
    double bonus_eps = 0.0;
    uint32_t entity_deleted_off = 0, recipe_id_field_off = 0;
    uint8_t entity_deleted_mask = 0;
    for (size_t pos = 0; pos < try_prod_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(try_prod_code + pos, try_prod_len - pos, &ins) || ins.len == 0) break;
        const uint8_t *p = try_prod_code + pos;
        uintptr_t pc = try_prod_addr + pos;
        uintptr_t ka = 0;
        if (!got_eps && fa_craft_match_sd_rip(p, ins.len, 0x58, pc, &ka)) {
            if (fa_cmid_addr_readable(rr, nrr, ka, 8U)) {
                double v = fa_craft_read_f64(ka);
                uint64_t vb = 0; memcpy(&vb, &v, 8);
                if (vb == 0x3eb0c6f7a0b5ed8dULL) { // exact 1e-6
                    bonus_eps = v;
                    got_eps = 1;
                }
            }
        }
        // testb $0x10, 0x6e(%r14) : 41 f6 46 disp8 mask
        if (!got_del && ins.len == 5 && p[0] == 0x41 && p[1] == 0xf6 && p[2] == 0x46 && p[4] == 0x10) {
            entity_deleted_off = (uint32_t)p[3];
            entity_deleted_mask = p[4];
            got_del = 1;
        }
        // cmp 0x1c8(%r15), %ax : 66 41 3b 87 disp32
        if (!got_rid_field && ins.len == 8 &&
            p[0] == 0x66 && p[1] == 0x41 && p[2] == 0x3b && p[3] == 0x87) {
            memcpy(&recipe_id_field_off, p + 4, 4);
            got_rid_field = 1;
        }
        // mov $0x100, %r13w : 66 41 bd 00 01
        if (!got_prog_cmp && ins.len == 5 &&
            p[0] == 0x66 && p[1] == 0x41 && p[2] == 0xbd && p[3] == 0x00 && p[4] == 0x01) {
            got_prog_cmp = 1;
        }
        pos += ins.len;
    }
    if (!got_eps || !got_del || !got_rid_field || !got_prog_cmp) {
        out->fail_step = 6U;
        return 0;
    }

    // Step 7: validate ElectricEnergySource::extractEnergyAndPollute()
    int got_es_ld = 0, got_es_st = 0, got_es_owner = 0, got_es_emiss = 0, got_es_call = 0;
    uint32_t es_owner_ptr_off = 0;
    for (size_t pos = 0; pos < es_ext_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(es_ext_code + pos, es_ext_len - pos, &ins) || ins.len == 0) break;
        const uint8_t *p = es_ext_code + pos;
        uintptr_t pc = es_ext_addr + pos;
        if (!got_es_ld && ins.len == 5 && p[0] == 0xf2 && p[1] == 0x0f && p[2] == 0x10 && p[3] == 0x5f) {
            if ((uint32_t)p[4] == craft->es_energy_off) got_es_ld = 1;
        }
        if (got_es_ld && !got_es_st && ins.len == 5 && p[0] == 0xf2 && p[1] == 0x0f && p[2] == 0x11 && p[3] == 0x67) {
            if ((uint32_t)p[4] == craft->es_energy_off) got_es_st = 1;
        }
        if (got_es_st && !got_es_owner && ins.len == 4 && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x4f) {
            es_owner_ptr_off = (uint32_t)p[3];
            got_es_owner = 1;
        }
        if (got_es_st && !got_es_emiss && ins.len == 5 && p[0] == 0xf3 && p[1] == 0x0f && p[2] == 0x10 && p[3] == 0x47) {
            if ((uint32_t)p[4] == craft->es_emiss_off) got_es_emiss = 1;
        }
        if (ins.len == 5 && p[0] == 0xe8) {
            uintptr_t tgt = pc + 5U + (uintptr_t)(intptr_t)(int32_t)ins.imm;
            if (tgt == chunk_poll_addr) got_es_call = 1;
        }
        pos += ins.len;
    }
    if (!got_es_ld || !got_es_st || !got_es_owner || !got_es_emiss || !got_es_call) {
        out->fail_step = 7U;
        return 0;
    }

    // Step 8: validate updateAnimationState() & Chunk::pollute()
    uint32_t map_off = 0, map_tick_off = 0, anim_tick_off = 0, chunk_poll_off = 0;
    int got_map = 0, got_mtick = 0, got_atick = 0, got_cp_off = 0;
    const uint8_t *ac = (const uint8_t *)craft->anim_addr;
    size_t alen = craft->anim_len;
    for (size_t pos = 0; pos < alen; ) {
        X86Insn ins;
        if (!x86_decode_insn(ac + pos, alen - pos, &ins) || ins.len == 0) break;
        const uint8_t *p = ac + pos;
        if (!got_map && ins.len == 4 && p[0] == 0x48 && p[1] == 0x8b && p[2] == 0x4f) {
            map_off = (uint32_t)p[3];
            got_map = 1;
        } else if (got_map && !got_mtick && ins.len == 7 && p[0] == 0x4c && p[1] == 0x8b && p[2] == 0xb1) {
            memcpy(&map_tick_off, p + 3, 4);
            got_mtick = 1;
        } else if (got_mtick && !got_atick && ins.len == 7 && p[0] == 0x4c && p[1] == 0x89 && p[2] == 0xb3) {
            memcpy(&anim_tick_off, p + 3, 4);
            got_atick = 1;
        }
        pos += ins.len;
    }
    for (size_t pos = 0; pos < chunk_poll_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(chunk_poll_code + pos, chunk_poll_len - pos, &ins) || ins.len == 0) break;
        const uint8_t *p = chunk_poll_code + pos;
        if (!got_cp_off && ins.len == 8 && p[0] == 0xf2 && p[1] == 0x0f && p[2] == 0x10 && p[3] == 0x8b) {
            memcpy(&chunk_poll_off, p + 4, 4);
            got_cp_off = 1;
        }
        pos += ins.len;
    }
    if (!got_map || !got_mtick || !got_atick || !got_cp_off) {
        out->fail_step = 8U;
        return 0;
    }

    out->upd_addr              = upd_addr;
    out->upd_len               = upd_len;
    out->asm_use_addr          = asm_use_addr;
    out->asm_use_len           = asm_use_len;
    out->fur_use_addr          = fur_use_addr;
    out->fur_use_len           = fur_use_len;
    out->try_prod_addr         = try_prod_addr;
    out->try_prod_len          = try_prod_len;
    out->es_extract_addr       = es_ext_addr;
    out->es_extract_len        = es_ext_len;
    out->chunk_pollute_addr    = chunk_poll_addr;
    out->anim_addr             = craft->anim_addr;
    out->speed_addr            = craft->speed_addr;
    out->vptr_asm              = vptr_asm;
    out->vptr_fur              = vptr_fur;
    out->vptr_silo             = craft->vptr_silo;
    out->elec_es_vtable        = elec_es_vtable;
    out->recipe_vec_addr       = recipe_vec_craft;
    out->entity_word_off       = entity_word_off;
    out->proto_off             = craft->proto_off;
    out->entity_deleted_off    = entity_deleted_off;
    out->entity_deleted_mask   = entity_deleted_mask;
    out->map_off               = map_off;
    out->qual_off              = craft->qual_off;
    out->unit_num_off          = 0xa0U;
    out->chunk_off             = craft->chunk_off;
    out->entity_mirror_src_off = entity_mirror_src_off;
    out->es_off                = craft->es_off;
    out->bonus_off             = bonus_off;
    out->eff_cons_off          = craft->eff_cons_off;
    out->eff_spd_off           = craft->eff_spd_off;
    out->eff_prod_off          = craft->eff_prod_off;
    out->eff_poll_off          = eff_poll_off;
    out->prog_off              = craft->prog_off;
    out->drop_target_off       = drop_target_off;
    out->cm_flags_off          = cm_flags_off;
    out->sleep_reason_off      = got_sleep ? sleep_reason_off : 0x28bU;
    out->recipe_id_off         = craft->recipe_id_off;
    out->recipe_qual_off       = got_rqual ? recipe_qual_off : 0x28eU;
    out->products_fin_off      = 0x290U;
    out->cached_prod_off       = craft->cached_prod_off;
    out->anim_tick_off         = anim_tick_off;
    out->map_tick_off          = map_tick_off;
    out->proto_entity_id_off   = proto_entity_id_off;
    out->proto_eq_flag_off     = craft->proto_eq_flag_off;
    out->proto_energy_off      = craft->proto_energy_off;
    out->proto_speed_off       = craft->proto_speed_off;
    out->proto_health_prod_off = proto_health_prod_off;
    out->proto_sq_vec_off      = craft->proto_sq_arr_off;
    out->proto_eq_vec_off      = craft->proto_eq_arr_off;
    out->recipe_is_param_off   = recipe_is_param_off;
    out->recipe_id_field_off   = recipe_id_field_off;
    out->recipe_energy_off     = craft->recipe_energy_off;
    out->recipe_emiss_mul_off  = recipe_emiss_mul_off;
    out->recipe_prod_cap_off   = craft->recipe_prod_cap_off;
    out->recipe_fluid_prod_off = recipe_fluid_prod_off;
    out->recipe_item_ing_off   = recipe_item_ing_off;
    out->es_owner_ptr_off      = es_owner_ptr_off;
    out->es_type_off           = craft->es_type_off;
    out->es_owner_off          = craft->es_owner_off;
    out->es_emiss_off          = craft->es_emiss_off;
    out->es_energy_off         = craft->es_energy_off;
    out->chunk_surf_off        = craft->chunk_surf_off;
    out->chunk_poll_off        = chunk_poll_off;
    out->surf_poll_off         = craft->surf_poll_off;
    out->bonus_eps             = bonus_eps;
    out->valid                 = 1U;
    out->fail_step             = 0U;
    return 1;
}

static int fa_decode_entity_pos(const uint8_t *code, size_t len, FaEolPosInfo *out) {
    memset(out, 0, sizeof(*out));
    if (!code || len < 0x30U) { out->fail_step = 1U; return 0; }
    size_t scan = (len < 0x80U) ? len : 0x80U;

    uint32_t ue_chunk_off = 0;
    uint32_t pos_offs[2] = { 0, 0 };
    uint8_t  pos_regs[2] = { 0, 0 };
    int pos_cnt = 0;
    int sar_ok[2] = { 0, 0 };

    size_t off = 0;
    while (off < scan) {
        X86Insn ins;
        if (!x86_decode_insn(code + off, len - off, &ins) || ins.len == 0) {
            off++;
            continue;
        }
        const uint8_t *p = code + off;
        // Skip optional REX prefix to locate opcode
        size_t op_i = 0;
        uint8_t rex = 0;
        while (op_i < ins.len && (p[op_i] == 0x66 || p[op_i] == 0xf2 || p[op_i] == 0xf3)) op_i++;
        if (op_i < ins.len && (p[op_i] & 0xf0U) == 0x40U) { rex = p[op_i++]; }

        // mov disp(%rdi), %r64  -> 8b (mod 1|2, rm 7) with REX.W=1
        if (!ue_chunk_off && op_i + 2 <= ins.len && p[op_i] == 0x8b && (rex & 0x08U) != 0U) {
            uint8_t modrm = p[op_i + 1];
            uint8_t mod = (modrm >> 6) & 3U;
            uint8_t rm  = modrm & 7U;
            if ((mod == 1U || mod == 2U) && rm == 7U && (rex & 0x01U) == 0U) {
                int32_t disp = 0;
                if (mod == 1U && op_i + 3 <= ins.len) disp = (int8_t)p[op_i + 2];
                else if (mod == 2U && op_i + 6 <= ins.len) memcpy(&disp, p + op_i + 2, 4);
                if (disp >= 8 && disp <= 0x40 && (disp & 7) == 0) {
                    ue_chunk_off = (uint32_t)disp;
                }
            }
        }
        // mov disp(%rsi), %r32  -> 8b (mod 1|2, rm 6) with REX.W=0
        if (ue_chunk_off && pos_cnt < 2 && op_i + 2 <= ins.len && p[op_i] == 0x8b && (rex & 0x08U) == 0U) {
            uint8_t modrm = p[op_i + 1];
            uint8_t mod = (modrm >> 6) & 3U;
            uint8_t reg = ((modrm >> 3) & 7U) | ((rex & 0x04U) ? 8U : 0U);
            uint8_t rm  = modrm & 7U;
            if ((mod == 1U || mod == 2U) && rm == 6U && (rex & 0x01U) == 0U) {
                int32_t disp = 0;
                if (mod == 1U && op_i + 3 <= ins.len) disp = (int8_t)p[op_i + 2];
                else if (mod == 2U && op_i + 6 <= ins.len) memcpy(&disp, p + op_i + 2, 4);
                if (disp >= 8 && disp <= 0x100 && (disp & 3) == 0) {
                    pos_offs[pos_cnt] = (uint32_t)disp;
                    pos_regs[pos_cnt] = reg;
                    pos_cnt++;
                }
            }
        }
        // sar $0xd, %r32 -> c1 (mod=3, reg=7, rm=target_reg) 0d
        if (pos_cnt > 0 && op_i + 3 <= ins.len && p[op_i] == 0xc1 && p[op_i + 2] == 0x0d && (rex & 0x08U) == 0U) {
            uint8_t modrm = p[op_i + 1];
            uint8_t mod = (modrm >> 6) & 3U;
            uint8_t reg = (modrm >> 3) & 7U;
            uint8_t rm  = (modrm & 7U) | ((rex & 0x01U) ? 8U : 0U);
            if (mod == 3U && reg == 7U) {
                for (int k = 0; k < pos_cnt; k++) {
                    if (pos_regs[k] == rm) sar_ok[k] = 1;
                }
            }
        }
        off += ins.len;
    }

    if (!ue_chunk_off) { out->fail_step = 2U; return 0; }
    if (pos_cnt < 2)   { out->fail_step = 3U; return 0; }
    if (pos_offs[1] != pos_offs[0] + 4U) { out->fail_step = 4U; return 0; }
    if (!sar_ok[0] || !sar_ok[1]) { out->fail_step = 5U; return 0; }

    out->hook_chunk_off = ue_chunk_off - 8U;
    out->pos_x_off      = pos_offs[0];
    out->pos_y_off      = pos_offs[1];
    out->valid          = 1U;
    return 1;
}

static int fa_decode_unit_num_off(const uint8_t *code, size_t len, uint32_t *out_off) {
    if (out_off) *out_off = 0U;
    if (!code || len < 4U) return 0;
    size_t scan = (len < 0x20U) ? len : 0x20U;
    size_t off = 0;
    while (off < scan) {
        X86Insn ins;
        if (!x86_decode_insn(code + off, len - off, &ins) || ins.len == 0) {
            off++;
            continue;
        }
        const uint8_t *p = code + off;
        size_t op_i = 0;
        uint8_t rex = 0;
        while (op_i < ins.len && (p[op_i] == 0x66 || p[op_i] == 0xf2 || p[op_i] == 0xf3)) op_i++;
        if (op_i < ins.len && (p[op_i] & 0xf0U) == 0x40U) rex = p[op_i++];
        // mov disp(%rdi), %rax -> 48 8b (mod 1|2, reg 0, rm 7)
        if (op_i + 2 <= ins.len && p[op_i] == 0x8b &&
            (rex & 0x08U) != 0U && (rex & 0x05U) == 0U) {
            uint8_t modrm = p[op_i + 1];
            uint8_t mod = (modrm >> 6) & 3U;
            uint8_t reg = (modrm >> 3) & 7U;
            uint8_t rm  = modrm & 7U;
            if ((mod == 1U || mod == 2U) && reg == 0U && rm == 7U) {
                int32_t disp = 0;
                if (mod == 1U && op_i + 3 <= ins.len) disp = (int8_t)p[op_i + 2];
                else if (mod == 2U && op_i + 6 <= ins.len) memcpy(&disp, p + op_i + 2, 4);
                if (disp >= 0x20 && disp <= 0x200 && (disp & 7) == 0) {
                    if (out_off) *out_off = (uint32_t)disp;
                    return 1;
                }
            }
        }
        off += ins.len;
    }
    return 0;
}

static int fa_decode_eol_dyn(const uint8_t *belt_fn, size_t belt_len,
                             const uint8_t *cont_fn, size_t cont_len,
                             const uint8_t *craft_fn, size_t craft_len,
                             uintptr_t craft_addr, FaDynInfo *out) {
    out->valid = 0U;
    out->fail_step = 0U;
    out->belt_left_off = 0U;
    out->belt_right_off = 0U;
    out->cont_inv_off = 0U;
    out->craft_src_inv_off = 0U;
    out->craft_res_inv_off = 0U;
    out->craft_mod_inv_off = 0U;
    out->craft_trash_inv_off = 0U;

    // 1. TransportBeltConnectable::getTransportLine(uint8_t)
    //    mov $left_off, %eax; cmp $1, %esi; je ...; cmp $2, %esi; jne ...; mov $right_off, %eax
    if (!belt_fn || belt_len < 28U) { out->fail_step = 1U; return 0; }
    {
        size_t p = 0;
        if (belt_fn[p] == 0xf3 && belt_fn[p + 1] == 0x0f && belt_fn[p + 2] == 0x1e && belt_fn[p + 3] == 0xfa) p += 4;
        uint32_t left = 0, right = 0;
        int found_l = 0, found_r = 0;
        for (size_t i = p; i + 6U <= belt_len && i < p + 64U; i++) {
            if (!found_l && belt_fn[i] == 0xb8 &&
                i + 8U <= belt_len && belt_fn[i + 5] == 0x83 && belt_fn[i + 6] == 0xfe && belt_fn[i + 7] == 0x01) {
                memcpy(&left, belt_fn + i + 1, 4);
                found_l = 1;
            } else if (found_l && !found_r && belt_fn[i] == 0x83 && belt_fn[i + 1] == 0xfe && belt_fn[i + 2] == 0x02 &&
                       i + 10U <= belt_len && belt_fn[i + 5] == 0xb8) {
                memcpy(&right, belt_fn + i + 6, 4);
                found_r = 1;
                break;
            }
        }
        if (!found_l || !found_r || left == 0U || left >= 0x400U || right == 0U || right >= 0x400U || left == right) {
            out->fail_step = 2U;
            return 0;
        }
        out->belt_left_off = left;
        out->belt_right_off = right;
    }

    // 2. ContainerEntity::getInventory(uint8_t)
    //    cmp $1, %esi; jne ...; mov disp32(%rdi), %rax
    if (!cont_fn || cont_len < 16U) { out->fail_step = 3U; return 0; }
    {
        uint32_t inv_off = 0;
        int found = 0;
        for (size_t i = 0; i + 12U <= cont_len && i < 48U; i++) {
            if (cont_fn[i] == 0x83 && cont_fn[i + 1] == 0xfe && cont_fn[i + 2] == 0x01 &&
                cont_fn[i + 3] == 0x75 && cont_fn[i + 5] == 0x48 && cont_fn[i + 6] == 0x8b && cont_fn[i + 7] == 0x87) {
                memcpy(&inv_off, cont_fn + i + 8, 4);
                found = 1;
                break;
            }
        }
        if (!found || inv_off == 0U || inv_off >= 0x400U) {
            out->fail_step = 4U;
            return 0;
        }
        out->cont_inv_off = inv_off;
    }

    // 3. CraftingMachine::getInventory(uint8_t)
    //    lea -2(%rsi), %eax; cmp $6, %eax; ja ...; lea jt(%rip), %rcx; movslq (%rcx,%rax,4), %rax; add %rcx, %rax; jmp *%rax
    if (!craft_fn || craft_len < 48U) { out->fail_step = 5U; return 0; }
    {
        uintptr_t jt_addr = 0;
        for (size_t i = 0; i + 18U <= craft_len && i < 64U; i++) {
            if (craft_fn[i] == 0x8d && craft_fn[i + 1] == 0x46 && craft_fn[i + 2] == 0xfe &&
                craft_fn[i + 3] == 0x83 && craft_fn[i + 4] == 0xf8 && craft_fn[i + 5] == 0x06) {
                for (size_t j = i + 6U; j + 7U <= craft_len && j < i + 20U; j++) {
                    if (craft_fn[j] == 0x48 && craft_fn[j + 1] == 0x8d && craft_fn[j + 2] == 0x0d) {
                        int32_t rel = 0;
                        memcpy(&rel, craft_fn + j + 3, 4);
                        jt_addr = craft_addr + j + 7U + (intptr_t)rel;
                        break;
                    }
                }
                break;
            }
        }
        if (!jt_addr) { out->fail_step = 6U; return 0; }
        const int32_t *jt = (const int32_t *)jt_addr;
        // Inventory IDs relative to 2: src=2 (0), res=3 (1), mod=4 (2), trash=8 (6)
        int idxs[4] = { 0, 1, 2, 6 };
        uint32_t offs[4] = { 0, 0, 0, 0 };
        for (int k = 0; k < 4; k++) {
            uintptr_t tgt = jt_addr + (intptr_t)jt[idxs[k]];
            if (tgt < craft_addr || tgt + 7U > craft_addr + craft_len) { out->fail_step = 7U; return 0; }
            const uint8_t *cp = (const uint8_t *)tgt;
            if (cp[0] != 0x48 || cp[1] != 0x81 || cp[2] != 0xc7) { out->fail_step = 8U; return 0; }
            memcpy(&offs[k], cp + 3, 4);
            if (offs[k] == 0U || offs[k] >= 0x400U) { out->fail_step = 9U; return 0; }
        }
        out->craft_src_inv_off   = offs[0];
        out->craft_res_inv_off   = offs[1];
        out->craft_mod_inv_off   = offs[2];
        out->craft_trash_inv_off = offs[3];
    }

    out->valid = 1U;
    return 1;
}

static int fa_decode_ins_state(const uint8_t *code, size_t len, FaInsStateInfo *out) {
    memset(out, 0, sizeof(*out));
    if (!code || len < 0x140U) { out->fail_step = 1U; return 0; }
    size_t scan = (len < 0x380U) ? len : 0x380U;

    uint32_t flags_off = 0, drop_off = 0, live_sz_off = 0, held_cnt_off = 0;
    uint32_t cb_off = 0, es_off = 0, pickup_off = 0;

    // 1. testb $0x40, disp32(%rdi): f6 87 <d32> 40 -> flags_off
    size_t flags_pos = 0;
    for (size_t i = 0; i + 7U <= scan && i < 0x40U; i++) {
        if (code[i] == 0xf6 && code[i + 1] == 0x87 && code[i + 6] == 0x40) {
            memcpy(&flags_off, code + i + 2, 4);
            flags_pos = i + 7U;
            break;
        }
    }
    if (!flags_off || flags_off >= 0x300U) { out->fail_step = 2U; return 0; }

    // 2. mov disp32(%rbx), %rax -> drop_off (after flags check, before movzwl)
    //    movzwl disp32(%rbx), %eax (matching flags_off)
    //    test $0x4, %al -> movzbl disp32(%rbx), %ecx -> cmp %ecx, disp32(%rbx) -> mov disp32(%rbx), %rcx
    size_t movzwl_pos = 0;
    for (size_t i = flags_pos; i + 7U <= scan; i++) {
        if (!drop_off && code[i] == 0x48 && code[i + 1] == 0x8b && code[i + 2] == 0x83) {
            uint32_t d = 0;
            memcpy(&d, code + i + 3, 4);
            if (d > 0U && d < 0x300U) drop_off = d;
        }
        if (code[i] == 0x0f && code[i + 1] == 0xb7 && code[i + 2] == 0x83) {
            uint32_t d = 0;
            memcpy(&d, code + i + 3, 4);
            if (d == flags_off) {
                movzwl_pos = i + 7U;
                break;
            }
        }
    }
    if (!drop_off || !movzwl_pos) { out->fail_step = 3U; return 0; }

    for (size_t i = movzwl_pos; i + 2U <= scan && i < movzwl_pos + 16U; i++) {
        if (code[i] == 0xa8 && code[i + 1] == 0x04) {
            size_t j = i + 2U;
            for (; j + 7U <= scan && j < i + 20U; j++) {
                if (code[j] == 0x0f && code[j + 1] == 0xb6 && code[j + 2] == 0x8b) {
                    memcpy(&live_sz_off, code + j + 3, 4);
                    j += 7U;
                    break;
                }
            }
            if (!live_sz_off) { out->fail_step = 4U; return 0; }
            for (size_t k = j; k + 6U <= scan && k < j + 16U; k++) {
                if (code[k] == 0x39 && code[k + 1] == 0x8b) {
                    memcpy(&held_cnt_off, code + k + 2, 4);
                    k += 6U;
                    for (size_t m = k; m + 7U <= scan && m < k + 20U; m++) {
                        if (code[m] == 0x48 && code[m + 1] == 0x8b && code[m + 2] == 0x8b) {
                            memcpy(&cb_off, code + m + 3, 4);
                            break;
                        }
                    }
                    break;
                }
            }
            break;
        }
    }
    if (!live_sz_off || live_sz_off >= 0x300U ||
        !held_cnt_off || held_cnt_off >= 0x300U ||
        !cb_off || cb_off >= 0x300U) {
        out->fail_step = 5U;
        return 0;
    }

    // 3. mov disp32(%rbx), %r14: 4c 8b b3 <d32> -> es_off
    // 4. cmpq $0x0, disp32(%rbx): 48 83 bb <d32> 00 -> pickup_off
    for (size_t i = movzwl_pos; i + 8U <= scan; i++) {
        if (!es_off && code[i] == 0x4c && code[i + 1] == 0x8b && code[i + 2] == 0xb3) {
            uint32_t d = 0;
            memcpy(&d, code + i + 3, 4);
            if (d > 0U && d < 0x300U) es_off = d;
        }
        if (!pickup_off && code[i] == 0x48 && code[i + 1] == 0x83 && code[i + 2] == 0xbb && code[i + 7] == 0x00) {
            uint32_t d = 0;
            memcpy(&d, code + i + 3, 4);
            if (d > 0U && d < 0x300U) pickup_off = d;
        }
        if (es_off && pickup_off) break;
    }
    if (!es_off || !pickup_off) { out->fail_step = 6U; return 0; }

    out->flags_off    = flags_off;
    out->held_cnt_off = held_cnt_off;
    out->live_sz_off  = live_sz_off;
    out->pickup_off   = pickup_off;
    out->drop_off     = drop_off;
    out->es_off       = es_off;
    out->cb_off       = cb_off;
    out->valid        = 1U;
    return 1;
}

typedef struct {
    uintptr_t start;
    uintptr_t end;
} FaInsReadRange;

static int fa_ins_read_ok(const FaInsReadRange *rr, int nrr, uintptr_t addr, size_t n) {
    if (!rr || nrr <= 0) return 0;
    for (int i = 0; i < nrr; i++) {
        if (addr >= rr[i].start && n <= rr[i].end - addr) return 1;
    }
    return 0;
}

static int fa_ins_motion_read_u64(const FaInsReadRange *rr, int nrr, uintptr_t addr, uint64_t *out) {
    if (!fa_ins_read_ok(rr, nrr, addr, 8U)) return 0;
    memcpy(out, (const void *)addr, 8U);
    return 1;
}

static int fa_ins_motion_read_u32(const FaInsReadRange *rr, int nrr, uintptr_t addr, uint32_t *out) {
    if (!fa_ins_read_ok(rr, nrr, addr, 4U)) return 0;
    memcpy(out, (const void *)addr, 4U);
    return 1;
}

// All three x86-64 releases report 88205. Keep separate code identities
// even when a decoder accepts the same instruction layout across builds.
typedef enum { FA_BUILD_UNKNOWN, FA_BUILD_HEADLESS, FA_BUILD_STEAM, FA_BUILD_FULL } FaBuild2128;

static FaBuild2128 fa_build_id_2128(const uint8_t bid[20], int bid_valid) {
    static const uint8_t headless[20] = {
        0x8e, 0x96, 0xf8, 0x6f, 0xca, 0x72, 0xe2, 0x43, 0x94, 0x9c,
        0xba, 0x5b, 0x63, 0x7b, 0x30, 0x9a, 0xee, 0x0c, 0x84, 0xdd
    };
    static const uint8_t steam[20] = {
        0x27, 0x26, 0x45, 0xc6, 0x32, 0xd5, 0x58, 0x85, 0x40, 0x2e,
        0xc8, 0xb7, 0x04, 0x74, 0x3b, 0x1c, 0x69, 0xdf, 0xe6, 0xc0
    };
    // Factorio calls the standalone graphical Linux edition "full".
    static const uint8_t full[20] = {
        0x84, 0xdf, 0x54, 0xbc, 0x49, 0xb3, 0x4f, 0x00, 0x27, 0xa3,
        0x1b, 0x8d, 0x2f, 0x29, 0x06, 0xe8, 0xe2, 0xc1, 0x83, 0xa7
    };
    if (!bid_valid || !bid) return FA_BUILD_UNKNOWN;
    if (!memcmp(bid, headless, sizeof(headless))) return FA_BUILD_HEADLESS;
    if (!memcmp(bid, steam, sizeof(steam))) return FA_BUILD_STEAM;
    if (!memcmp(bid, full, sizeof(full))) return FA_BUILD_FULL;
    return FA_BUILD_UNKNOWN;
}

// Relative addresses are part of the full-function fingerprint. Accept only
// the expected bytes for the executable identified above.
static int fa_code_matches_2128(FaBuild2128 build, const uint8_t *code, size_t len,
                                uint64_t headless, uint64_t steam, uint64_t full) {
    switch (build) {
    case FA_BUILD_HEADLESS: return fa_code_fingerprint(code, len) == headless;
    case FA_BUILD_STEAM:    return fa_code_fingerprint(code, len) == steam;
    case FA_BUILD_FULL:     return fa_code_fingerprint(code, len) == full;
    default:                return 0;
    }
}

static uintptr_t fa_ins_rel32_target(const uint8_t *code, uintptr_t base, size_t disp_off, size_t next_off) {
    int32_t rel = 0;
    memcpy(&rel, code + disp_off, 4U);
    return (uintptr_t)((intptr_t)(base + next_off) + (intptr_t)rel);
}

static size_t fa_ins_rel32_off(const uint8_t *code, size_t len, size_t disp_off, size_t next_off, int *ok) {
    int32_t rel = 0;
    if (disp_off + 4U > len || next_off > len) { *ok = 0; return 0; }
    memcpy(&rel, code + disp_off, 4U);
    intptr_t tgt = (intptr_t)next_off + (intptr_t)rel;
    if (tgt < 0 || (size_t)tgt >= len) { *ok = 0; return 0; }
    *ok = 1;
    return (size_t)tgt;
}

static size_t fa_ins_rel8_off(const uint8_t *code, size_t len, size_t disp_off, size_t next_off, int *ok) {
    if (disp_off + 1U > len || next_off > len) { *ok = 0; return 0; }
    int8_t rel = (int8_t)code[disp_off];
    intptr_t tgt = (intptr_t)next_off + (intptr_t)rel;
    if (tgt < 0 || (size_t)tgt >= len) { *ok = 0; return 0; }
    *ok = 1;
    return (size_t)tgt;
}

static int fa_ins_match_rip_u64(const uint8_t *code, size_t len, uintptr_t base, size_t p,
                                const uint8_t *pfx, size_t pfx_len,
                                const FaInsReadRange *rr, int nrr, uint64_t want) {
    if (p + pfx_len + 4U > len) return 0;
    if (memcmp(code + p, pfx, pfx_len) != 0) return 0;
    uintptr_t addr = fa_ins_rel32_target(code, base, p + pfx_len, p + pfx_len + 4U);
    uint64_t got = 0;
    return fa_ins_motion_read_u64(rr, nrr, addr, &got) && got == want;
}

static int fa_ins_match_rip_u32(const uint8_t *code, size_t len, uintptr_t base, size_t p,
                                const uint8_t *pfx, size_t pfx_len,
                                const FaInsReadRange *rr, int nrr, uint32_t want) {
    if (p + pfx_len + 4U > len) return 0;
    if (memcmp(code + p, pfx, pfx_len) != 0) return 0;
    uintptr_t addr = fa_ins_rel32_target(code, base, p + pfx_len, p + pfx_len + 4U);
    uint32_t got = 0;
    return fa_ins_motion_read_u32(rr, nrr, addr, &got) && got == want;
}

static int fa_ins_match_rip_u64x2(const uint8_t *code, size_t len, uintptr_t base, size_t p,
                                  const uint8_t *pfx, size_t pfx_len,
                                  const FaInsReadRange *rr, int nrr, uint64_t w0, uint64_t w1) {
    if (p + pfx_len + 4U > len) return 0;
    if (memcmp(code + p, pfx, pfx_len) != 0) return 0;
    uintptr_t addr = fa_ins_rel32_target(code, base, p + pfx_len, p + pfx_len + 4U);
    uint64_t g0 = 0, g1 = 0;
    return fa_ins_motion_read_u64(rr, nrr, addr, &g0) &&
           fa_ins_motion_read_u64(rr, nrr, addr + 8U, &g1) &&
           g0 == w0 && g1 == w1;
}

static int fa_ins_u32_eq(const uint8_t *code, size_t len, size_t off, uint32_t want) {
    if (off + 4U > len) return 0;
    uint32_t got = 0;
    memcpy(&got, code + off, 4U);
    return got == want;
}

static int fa_decode_ins_motion(const uint8_t *upd_code, size_t upd_len, uintptr_t upd_addr,
                                const uint8_t *move_code, size_t move_len, uintptr_t move_addr,
                                const uint8_t *tf_code, size_t tf_len, uintptr_t tf_addr,
                                const FaInsStateInfo *ins_st, uintptr_t elec_es_vtable,
                                const FaInsReadRange *rr, int nrr, int build_id_ok,
                                FaInsMotionInfo *out) {
    memset(out, 0, sizeof(*out));
    out->build_id_ok = (uint8_t)(build_id_ok ? 1U : 0U);
    if (!build_id_ok) { out->fail_step = 1U; return 0; }
    if (!ins_st || !ins_st->valid || !elec_es_vtable) { out->fail_step = 2U; return 0; }
    if (!upd_code || upd_len < 0x480U || !move_code || move_len < 0x700U || !tf_code || tf_len < 10U) {
        out->fail_step = 3U;
        return 0;
    }

    // 1. DropTarget::tryFindTarget fast early-return: cmpq $0, 8(%rdi); je <rel8>; xor %eax,%eax; ret
    if (!(tf_code[0] == 0x48 && tf_code[1] == 0x83 && tf_code[2] == 0x7f &&
          tf_code[3] == 0x08 && tf_code[4] == 0x00 && tf_code[5] == 0x74 &&
          tf_code[7] == 0x31 && tf_code[8] == 0xc0 && tf_code[9] == 0xc3)) {
        out->fail_step = 4U;
        return 0;
    }

    // 2. Inserter::update entry guards: testb $0x40, flags_off(%rdi); jne ...
    size_t p = 0x17U;
    if (!(upd_code[p] == 0xf6 && upd_code[p + 1] == 0x87 &&
          fa_ins_u32_eq(upd_code, upd_len, p + 2U, ins_st->flags_off) &&
          upd_code[p + 6] == 0x40 && upd_code[p + 7] == 0x0f && upd_code[p + 8] == 0x85)) {
        out->fail_step = 5U;
        return 0;
    }

    // call DropTarget::tryFindTarget at 0x71
    size_t tf_call_p = 0x71U;
    uint32_t drop_obj_off = ins_st->drop_off - 8U;
    if (!(upd_code[0x52U] == 0x48 && upd_code[0x53U] == 0x8d && upd_code[0x54U] == 0xbb &&
          fa_ins_u32_eq(upd_code, upd_len, 0x55U, drop_obj_off) &&
          upd_code[tf_call_p] == 0xe8 &&
          fa_ins_rel32_target(upd_code, upd_addr, tf_call_p + 1U, tf_call_p + 5U) == tf_addr)) {
        out->fail_step = 6U;
        return 0;
    }

    // Pickup/drop split at 0x90: movzwl flags; test $4; je drop_pc; movzbl live_sz; cmp held_cnt; jae drop_pc
    size_t sp = 0x90U;
    int ok1 = 0, ok2 = 0;
    if (!(upd_code[sp] == 0x0f && upd_code[sp + 1] == 0xb7 && upd_code[sp + 2] == 0x83 &&
          fa_ins_u32_eq(upd_code, upd_len, sp + 3U, ins_st->flags_off) &&
          upd_code[sp + 7] == 0xa8 && upd_code[sp + 8] == 0x04 &&
          upd_code[sp + 9] == 0x0f && upd_code[sp + 10] == 0x84 &&
          upd_code[sp + 15] == 0x0f && upd_code[sp + 16] == 0xb6 && upd_code[sp + 17] == 0x8b &&
          fa_ins_u32_eq(upd_code, upd_len, sp + 18U, ins_st->live_sz_off) &&
          upd_code[sp + 22] == 0x39 && upd_code[sp + 23] == 0x8b &&
          fa_ins_u32_eq(upd_code, upd_len, sp + 24U, ins_st->held_cnt_off) &&
          upd_code[sp + 28] == 0x0f && upd_code[sp + 29] == 0x83)) {
        out->fail_step = 7U;
        return 0;
    }
    size_t drop_pc  = fa_ins_rel32_off(upd_code, upd_len, sp + 11U, sp + 15U, &ok1);
    size_t drop_pc2 = fa_ins_rel32_off(upd_code, upd_len, sp + 30U, sp + 34U, &ok2);
    if (!ok1 || !ok2 || drop_pc != drop_pc2) { out->fail_step = 8U; return 0; }

    // 3. Inserter::moveHandTo dispatch + electric arm
    static const uint8_t jt_pfx[9] = { 0x48, 0x83, 0xf8, 0x04, 0x0f, 0x87, 0, 0, 0 };
    (void)jt_pfx;
    size_t mp = 0x11U;
    if (!(move_code[mp] == 0x48 && move_code[mp + 1] == 0x8b && move_code[mp + 2] == 0x8f &&
          fa_ins_u32_eq(move_code, move_len, mp + 3U, ins_st->es_off) &&
          move_code[mp + 7] == 0x0f && move_code[mp + 8] == 0xb6 && move_code[mp + 9] == 0x41 &&
          move_code[mp + 10] == 0x10 &&
          move_code[mp + 11] == 0x48 && move_code[mp + 12] == 0x83 && move_code[mp + 13] == 0xf8 &&
          move_code[mp + 14] == 0x04 &&
          move_code[mp + 15] == 0x0f && move_code[mp + 16] == 0x87 &&
          move_code[mp + 21] == 0x48 && move_code[mp + 22] == 0x8d && move_code[mp + 23] == 0x15 &&
          move_code[mp + 28] == 0x48 && move_code[mp + 29] == 0x63 && move_code[mp + 30] == 0x04 &&
          move_code[mp + 31] == 0x82 && move_code[mp + 32] == 0x48 && move_code[mp + 33] == 0x01 &&
          move_code[mp + 34] == 0xd0 && move_code[mp + 35] == 0xff && move_code[mp + 36] == 0xe0)) {
        out->fail_step = 9U;
        return 0;
    }
    uintptr_t jt_addr = fa_ins_rel32_target(move_code, move_addr, mp + 24U, mp + 28U);
    if (!fa_ins_read_ok(rr, nrr, jt_addr, 20U)) { out->fail_step = 10U; return 0; }
    int32_t jt[5];
    memcpy(jt, (const void *)jt_addr, 20U);
    for (int i = 0; i < 5; i++) {
        uintptr_t tgt = (uintptr_t)((intptr_t)jt_addr + (intptr_t)jt[i]);
        if (tgt < move_addr || tgt >= move_addr + move_len) { out->fail_step = 11U; return 0; }
    }
    uintptr_t elec_addr = (uintptr_t)((intptr_t)jt_addr + (intptr_t)jt[1]);
    size_t ep = (size_t)(elec_addr - move_addr);
    if (ep + 0x50U > move_len) { out->fail_step = 12U; return 0; }

    // Electric power threshold check: movsd 0x20(%rcx), %xmm4; movsd 1e-5(%rip), %xmm0; ucomisd; ja ret_false
    static const uint8_t movsd_rip[4] = { 0xf2, 0x0f, 0x10, 0x05 };
    if (!(move_code[ep] == 0xf2 && move_code[ep + 1] == 0x0f && move_code[ep + 2] == 0x10 &&
          move_code[ep + 3] == 0x61 && move_code[ep + 4] == 0x20 &&
          fa_ins_match_rip_u64(move_code, move_len, move_addr, ep + 5U, movsd_rip, 4U, rr, nrr, 0x3ee4f8b588e368f1ULL) &&
          move_code[ep + 13U] == 0x66 && move_code[ep + 14U] == 0x0f &&
          move_code[ep + 15U] == 0x2e && move_code[ep + 16U] == 0xc4 &&
          move_code[ep + 17U] == 0x0f && move_code[ep + 18U] == 0x87)) {
        out->fail_step = 13U;
        return 0;
    }
    size_t ret_false_pc = fa_ins_rel32_off(move_code, move_len, ep + 19U, ep + 23U, &ok1);
    if (!ok1 || ret_false_pc + 2U > move_len ||
        move_code[ret_false_pc] != 0x31 || move_code[ret_false_pc + 1U] != 0xc0) {
        out->fail_step = 14U;
        return 0;
    }
    // Distance equality check -> body_pc
    if (!(move_code[ep + 23U] == 0xf2 && move_code[ep + 24U] == 0x0f &&
          move_code[ep + 25U] == 0x10 && move_code[ep + 26U] == 0x8f &&
          fa_ins_u32_eq(move_code, move_len, ep + 27U, 0x250U) &&
          move_code[ep + 31U] == 0xf2 && move_code[ep + 32U] == 0x0f &&
          move_code[ep + 33U] == 0x10 && move_code[ep + 34U] == 0x06 &&
          move_code[ep + 35U] == 0x66 && move_code[ep + 36U] == 0x0f &&
          move_code[ep + 37U] == 0x2e && move_code[ep + 38U] == 0xc8 &&
          move_code[ep + 39U] == 0x0f && move_code[ep + 40U] == 0x85 &&
          move_code[ep + 45U] == 0x0f && move_code[ep + 46U] == 0x8a)) {
        out->fail_step = 15U;
        return 0;
    }
    size_t body_pc  = fa_ins_rel32_off(move_code, move_len, ep + 41U, ep + 45U, &ok1);
    size_t body_pc2 = fa_ins_rel32_off(move_code, move_len, ep + 47U, ep + 51U, &ok2);
    if (!ok1 || !ok2 || body_pc != body_pc2 || body_pc + 0x200U > move_len) {
        out->fail_step = 16U;
        return 0;
    }

    // Body: ext_spd (0x238), ori (0x248), sign_d, rot_spd (0x240), e_move (0x228), abs_d, 2^-32 f64
    static const uint8_t movapd_xmm5_rip[4] = { 0x66, 0x0f, 0x28, 0x2d };
    static const uint8_t mulsd_xmm6_rip[4]  = { 0xf2, 0x0f, 0x59, 0x35 };
    static const uint8_t mulss_xmm3_rip[4]  = { 0xf3, 0x0f, 0x59, 0x1d };
    static const uint8_t andps_xmm5_rip[3]  = { 0x0f, 0x54, 0x2d };
    static const uint8_t movss_xmm4_rip[4]  = { 0xf3, 0x0f, 0x10, 0x25 };
    static const uint8_t addss_xmm5_rip[4]  = { 0xf3, 0x0f, 0x58, 0x2d };
    static const uint8_t minss_xmm5_rip[4]  = { 0xf3, 0x0f, 0x5d, 0x2d };
    size_t bp = body_pc;
    if (!(move_code[bp + 0x03U] == 0x8b && move_code[bp + 0x04U] == 0x56 && move_code[bp + 0x05U] == 0x08 &&
          move_code[bp + 0x06U] == 0x44 && move_code[bp + 0x07U] == 0x8b && move_code[bp + 0x08U] == 0x87 &&
          fa_ins_u32_eq(move_code, move_len, bp + 0x09U, 0x248U) &&
          move_code[bp + 0x15U] == 0xf2 && move_code[bp + 0x16U] == 0x0f &&
          move_code[bp + 0x17U] == 0x10 && move_code[bp + 0x18U] == 0x97 &&
          fa_ins_u32_eq(move_code, move_len, bp + 0x19U, 0x238U) &&
          fa_ins_match_rip_u64(move_code, move_len, move_addr, bp + 0x1dU, movapd_xmm5_rip, 4U, rr, nrr, 0x8000000000000000ULL))) {
        out->fail_step = 17U;
        return 0;
    }
    // CW/CCW flags & rot_spd (0x240)
    if (!(move_code[bp + 0x37U] == 0x0f && move_code[bp + 0x38U] == 0xb7 && move_code[bp + 0x39U] == 0x87 &&
          fa_ins_u32_eq(move_code, move_len, bp + 0x3aU, ins_st->flags_off) &&
          move_code[bp + 0x40U] == 0xa9 && move_code[bp + 0x41U] == 0x00 && move_code[bp + 0x42U] == 0x04 &&
          move_code[bp + 0x56U] == 0x0f && move_code[bp + 0x57U] == 0x85 &&
          move_code[bp + 0x5cU] == 0x0d && move_code[bp + 0x5dU] == 0x00 && move_code[bp + 0x5eU] == 0x04 &&
          move_code[bp + 0x61U] == 0x66 && move_code[bp + 0x62U] == 0x89 && move_code[bp + 0x63U] == 0x87 &&
          fa_ins_u32_eq(move_code, move_len, bp + 0x64U, ins_st->flags_off) &&
          move_code[bp + 0x68U] == 0x8b && move_code[bp + 0x69U] == 0x87 &&
          fa_ins_u32_eq(move_code, move_len, bp + 0x6aU, 0x240U))) {
        out->fail_step = 18U;
        return 0;
    }
    size_t ccw_pc = fa_ins_rel32_off(move_code, move_len, bp + 0x58U, bp + 0x5cU, &ok1);
    if (!ok1 || ccw_pc + 0x16U > move_len ||
        !(move_code[ccw_pc] == 0x25 && move_code[ccw_pc + 1U] == 0xff && move_code[ccw_pc + 2U] == 0xfb &&
          move_code[ccw_pc + 5U] == 0x66 && move_code[ccw_pc + 6U] == 0x89 && move_code[ccw_pc + 7U] == 0x87 &&
          fa_ins_u32_eq(move_code, move_len, ccw_pc + 8U, ins_st->flags_off) &&
          move_code[ccw_pc + 12U] == 0x8b && move_code[ccw_pc + 13U] == 0x87 &&
          fa_ins_u32_eq(move_code, move_len, ccw_pc + 14U, 0x240U))) {
        out->fail_step = 19U;
        return 0;
    }
    // Cost + energy store + branch to store_pc
    size_t cp = bp + 0x7bU;
    if (!(fa_ins_match_rip_u64(move_code, move_len, move_addr, cp, movapd_xmm5_rip, 4U, rr, nrr, 0x7fffffffffffffffULL) &&
          fa_ins_match_rip_u64(move_code, move_len, move_addr, cp + 0x18U, mulsd_xmm6_rip, 4U, rr, nrr, 0x3df0000000000000ULL) &&
          move_code[cp + 0x28U] == 0x66 && move_code[cp + 0x29U] == 0x0f &&
          move_code[cp + 0x2aU] == 0x10 && move_code[cp + 0x2bU] == 0xbf &&
          fa_ins_u32_eq(move_code, move_len, cp + 0x2cU, 0x228U) &&
          move_code[cp + 0x6bU] == 0xf2 && move_code[cp + 0x6cU] == 0x44 &&
          move_code[cp + 0x6dU] == 0x0f && move_code[cp + 0x6eU] == 0x11 &&
          move_code[cp + 0x6fU] == 0x41 && move_code[cp + 0x70U] == 0x20 &&
          move_code[cp + 0x75U] == 0x76)) {
        out->fail_step = 20U;
        return 0;
    }
    size_t stp = fa_ins_rel8_off(move_code, move_len, cp + 0x76U, cp + 0x77U, &ok1);
    if (!ok1 || stp + 0xc0U > move_len) { out->fail_step = 21U; return 0; }
    // Store dist (0x250), ori (0x248), height (0x24c) + height constants + arrival check
    if (!(move_code[stp + 0x04U] == 0xf2 && move_code[stp + 0x05U] == 0x0f &&
          move_code[stp + 0x06U] == 0x11 && move_code[stp + 0x07U] == 0x8f &&
          fa_ins_u32_eq(move_code, move_len, stp + 0x08U, 0x250U) &&
          move_code[stp + 0x18U] == 0x44 && move_code[stp + 0x19U] == 0x89 &&
          move_code[stp + 0x1aU] == 0x87 &&
          fa_ins_u32_eq(move_code, move_len, stp + 0x1bU, 0x248U) &&
          fa_ins_match_rip_u32(move_code, move_len, move_addr, stp + 0x30U, movss_xmm4_rip, 4U, rr, nrr, 0x2f800000U) &&
          fa_ins_match_rip_u32(move_code, move_len, move_addr, stp + 0x3cU, mulss_xmm3_rip, 4U, rr, nrr, 0x41a00000U) &&
          fa_ins_match_rip_u32(move_code, move_len, move_addr, stp + 0x64U, andps_xmm5_rip, 3U, rr, nrr, 0x7fffffffU) &&
          fa_ins_match_rip_u32(move_code, move_len, move_addr, stp + 0x6bU, movss_xmm4_rip, 4U, rr, nrr, 0x3f800000U) &&
          fa_ins_match_rip_u32(move_code, move_len, move_addr, stp + 0x7bU, addss_xmm5_rip, 4U, rr, nrr, 0xbe800000U) &&
          fa_ins_match_rip_u32(move_code, move_len, move_addr, stp + 0x96U, minss_xmm5_rip, 4U, rr, nrr, 0x3f400000U) &&
          move_code[stp + 0x9eU] == 0xf3 && move_code[stp + 0x9fU] == 0x0f &&
          move_code[stp + 0xa0U] == 0x11 && move_code[stp + 0xa1U] == 0xaf &&
          fa_ins_u32_eq(move_code, move_len, stp + 0xa2U, 0x24cU) &&
          move_code[stp + 0xb5U] == 0x39 && move_code[stp + 0xb6U] == 0xc1 &&
          move_code[stp + 0xb7U] == 0x0f && move_code[stp + 0xb8U] == 0x82 &&
          move_code[stp + 0xbdU] == 0xe9 &&
          fa_ins_rel32_off(move_code, move_len, stp + 0xbeU, stp + 0xc2U, &ok2) == ret_false_pc && ok2)) {
        out->fail_step = 22U;
        return 0;
    }

    // Common fields verified
    out->upd_addr        = upd_addr;
    out->upd_len         = upd_len;
    out->move_addr       = move_addr;
    out->move_len        = move_len;
    out->tryfind_addr    = tf_addr;
    out->tryfind_len     = tf_len;
    out->elec_es_vtable  = elec_es_vtable;
    out->jt_addr         = jt_addr;
    out->move_elec_addr  = elec_addr;
    out->pos_x_off       = 0x50U;
    out->pos_y_off       = 0x54U;
    out->active_bit_off  = 0xd0U;
    out->held_cnt_off    = ins_st->held_cnt_off;
    out->pickup_off      = ins_st->pickup_off;
    out->belt_byte_off   = 0x1b9U;
    out->belt_qword_off  = 0x1bcU;
    out->flags_off       = ins_st->flags_off;
    out->drop_tgt_obj_off = drop_obj_off;
    out->drop_off        = ins_st->drop_off;
    out->live_sz_off     = ins_st->live_sz_off;
    out->e_move_off      = 0x228U;
    out->e_rot_off       = 0x230U;
    out->ext_spd_off     = 0x238U;
    out->rot_spd_off     = 0x240U;
    out->ori_off         = 0x248U;
    out->height_off      = 0x24cU;
    out->dist_off        = 0x250U;
    out->es_off          = ins_st->es_off;
    out->cb_off          = ins_st->cb_off;
    out->pickup_vec_off  = 0x290U;
    out->drop_hand_off   = 0x2a0U;
    out->pickup_hand_off = 0x2b0U;
    out->es_type_off     = 0x10U;
    out->es_energy_off   = 0x20U;
    out->cb_disable_off  = 0x1f9U;
    out->drop_flags_mask = 0xff73U;
    out->cw_flag_bit     = 0x0400U;
    out->min_energy      = 1e-5;
    out->height_scale    = 20.0f;
    out->height_bias     = -0.25f;
    out->height_max      = 0.75f;
    out->pickup_half_box = 0x99;
    out->valid_common    = 1U;

    // 4. Drop leg validation at drop_pc
    size_t dp = drop_pc;
    if (dp + 0x34U > upd_len ||
        !(upd_code[dp + 0x00U] == 0x25 && upd_code[dp + 0x01U] == 0x73 && upd_code[dp + 0x02U] == 0xff &&
          upd_code[dp + 0x03U] == 0x00 && upd_code[dp + 0x04U] == 0x00 &&
          upd_code[dp + 0x05U] == 0x66 && upd_code[dp + 0x06U] == 0x89 && upd_code[dp + 0x07U] == 0x83 &&
          fa_ins_u32_eq(upd_code, upd_len, dp + 0x08U, ins_st->flags_off) &&
          upd_code[dp + 0x0cU] == 0xc6 && upd_code[dp + 0x0dU] == 0x83 &&
          fa_ins_u32_eq(upd_code, upd_len, dp + 0x0eU, 0x1b9U) && upd_code[dp + 0x12U] == 0x00 &&
          upd_code[dp + 0x13U] == 0xb8 && upd_code[dp + 0x14U] == 0xff && upd_code[dp + 0x15U] == 0xff &&
          upd_code[dp + 0x16U] == 0xff && upd_code[dp + 0x17U] == 0xff &&
          upd_code[dp + 0x18U] == 0x48 && upd_code[dp + 0x19U] == 0x89 && upd_code[dp + 0x1aU] == 0x83 &&
          fa_ins_u32_eq(upd_code, upd_len, dp + 0x1bU, 0x1bcU) &&
          upd_code[dp + 0x1fU] == 0x48 && upd_code[dp + 0x20U] == 0x8d && upd_code[dp + 0x21U] == 0xb3 &&
          fa_ins_u32_eq(upd_code, upd_len, dp + 0x22U, 0x2a0U) &&
          upd_code[dp + 0x26U] == 0x48 && upd_code[dp + 0x27U] == 0x89 && upd_code[dp + 0x28U] == 0xdf &&
          upd_code[dp + 0x29U] == 0xe8 &&
          fa_ins_rel32_target(upd_code, upd_addr, dp + 0x2aU, dp + 0x2eU) == move_addr &&
          upd_code[dp + 0x2eU] == 0x84 && upd_code[dp + 0x2fU] == 0xc0 && upd_code[dp + 0x30U] == 0x74)) {
        out->fail_step = 23U;
        return 0;
    }
    size_t epi_pc = fa_ins_rel8_off(upd_code, upd_len, dp + 0x31U, dp + 0x32U, &ok1);
    if (!ok1 || epi_pc + 0x18U > upd_len ||
        !(upd_code[epi_pc + 0x00U] == 0xf6 && upd_code[epi_pc + 0x01U] == 0x83 &&
          fa_ins_u32_eq(upd_code, upd_len, epi_pc + 0x02U, 0xd0U) && upd_code[epi_pc + 0x06U] == 0x01 &&
          upd_code[epi_pc + 0x07U] == 0x74 &&
          upd_code[epi_pc + 0x09U] == 0x48 && upd_code[epi_pc + 0x0aU] == 0x8b && upd_code[epi_pc + 0x0bU] == 0xbb &&
          fa_ins_u32_eq(upd_code, upd_len, epi_pc + 0x0cU, ins_st->es_off) &&
          upd_code[epi_pc + 0x10U] == 0x0f && upd_code[epi_pc + 0x11U] == 0xb6 &&
          upd_code[epi_pc + 0x12U] == 0x47 && upd_code[epi_pc + 0x13U] == 0x10 &&
          upd_code[epi_pc + 0x14U] == 0x24 && upd_code[epi_pc + 0x15U] == 0xfb &&
          upd_code[epi_pc + 0x16U] == 0x75)) {
        out->fail_step = 24U;
        return 0;
    }
    size_t ret_pc  = fa_ins_rel8_off(upd_code, upd_len, epi_pc + 0x08U, epi_pc + 0x09U, &ok1);
    size_t ret_pc2 = fa_ins_rel8_off(upd_code, upd_len, epi_pc + 0x17U, epi_pc + 0x18U, &ok2);
    if (!ok1 || !ok2 || ret_pc != ret_pc2 || ret_pc + 0x12U > upd_len || upd_code[ret_pc + 0x11U] != 0xc3) {
        out->fail_step = 25U;
        return 0;
    }
    out->valid_drop = 1U;

    // 5. Pickup leg validation (separate stage: failure leaves valid_drop intact)
    size_t cbp = sp + 34U;
    if (!(upd_code[cbp] == 0x48 && upd_code[cbp + 1U] == 0x8b && upd_code[cbp + 2U] == 0x8b &&
          fa_ins_u32_eq(upd_code, upd_len, cbp + 3U, ins_st->cb_off) &&
          upd_code[cbp + 7U] == 0x48 && upd_code[cbp + 8U] == 0x85 && upd_code[cbp + 9U] == 0xc9 &&
          upd_code[cbp + 10U] == 0x0f && upd_code[cbp + 11U] == 0x84 &&
          upd_code[cbp + 16U] == 0x80 && upd_code[cbp + 17U] == 0xb9 &&
          fa_ins_u32_eq(upd_code, upd_len, cbp + 18U, 0x1f9U) && upd_code[cbp + 22U] == 0x01 &&
          upd_code[cbp + 23U] == 0x0f && upd_code[cbp + 24U] == 0x85)) {
        out->pickup_fail_step = 1U;
        return 1;
    }
    size_t pu_pc  = fa_ins_rel32_off(upd_code, upd_len, cbp + 12U, cbp + 16U, &ok1);
    size_t pu_pc2 = fa_ins_rel32_off(upd_code, upd_len, cbp + 25U, cbp + 29U, &ok2);
    if (!ok1 || !ok2 || pu_pc != pu_pc2 || pu_pc + 0x130U > upd_len) {
        out->pickup_fail_step = 2U;
        return 1;
    }
    if (!(upd_code[pu_pc + 0x0bU] == 0x48 && upd_code[pu_pc + 0x0cU] == 0x83 && upd_code[pu_pc + 0x0dU] == 0xbb &&
          fa_ins_u32_eq(upd_code, upd_len, pu_pc + 0x0eU, ins_st->pickup_off) && upd_code[pu_pc + 0x12U] == 0x00 &&
          upd_code[pu_pc + 0x1dU] == 0x0f && upd_code[pu_pc + 0x1eU] == 0xb7 && upd_code[pu_pc + 0x1fU] == 0x83 &&
          fa_ins_u32_eq(upd_code, upd_len, pu_pc + 0x20U, ins_st->flags_off) &&
          upd_code[pu_pc + 0x24U] == 0x84 && upd_code[pu_pc + 0x25U] == 0xc0 &&
          upd_code[pu_pc + 0x26U] == 0x0f && upd_code[pu_pc + 0x27U] == 0x88)) {
        out->pickup_fail_step = 3U;
        return 1;
    }
    // Pickup polynomial constants & lane checks
    static const uint8_t movsd_xmm4_rip[4] = { 0xf2, 0x0f, 0x10, 0x25 };
    static const uint8_t mulss_xmm0_rip[4] = { 0xf3, 0x0f, 0x59, 0x05 };
    static const uint8_t movsd_xmm1_rip[4] = { 0xf2, 0x0f, 0x10, 0x0d };
    static const uint8_t andpd_xmm1_rip[4] = { 0x66, 0x0f, 0x54, 0x0d };
    static const uint8_t movapd_xmm2_rip[4] = { 0x66, 0x0f, 0x28, 0x15 };
    static const uint8_t movapd_xmm3_rip[4] = { 0x66, 0x0f, 0x28, 0x1d };
    static const uint8_t addpd_xmm3_rip[4] = { 0x66, 0x0f, 0x58, 0x1d };
    static const uint8_t mulpd_xmm1_rip[4] = { 0x66, 0x0f, 0x59, 0x0d };
    static const uint8_t addpd_xmm1_rip[4] = { 0x66, 0x0f, 0x58, 0x0d };
    static const uint8_t mulpd_xmm0_rip[4] = { 0x66, 0x0f, 0x59, 0x05 };
    size_t gp = pu_pc + 0x2cU;
    if (!(upd_code[gp] == 0xf2 && upd_code[gp + 1U] == 0x0f && upd_code[gp + 2U] == 0x10 && upd_code[gp + 3U] == 0x83 &&
          fa_ins_u32_eq(upd_code, upd_len, gp + 4U, 0x290U) &&
          fa_ins_match_rip_u64(upd_code, upd_len, upd_addr, gp + 0x08U, movsd_xmm4_rip, 4U, rr, nrr, 0x4070000000000000ULL) &&
          fa_ins_match_rip_u32(upd_code, upd_len, upd_addr, gp + 0x29U, mulss_xmm0_rip, 4U, rr, nrr, 0x2f800000U) &&
          fa_ins_match_rip_u64(upd_code, upd_len, upd_addr, gp + 0x3cU, movsd_xmm1_rip, 4U, rr, nrr, 0xbfd0000000000000ULL) &&
          fa_ins_match_rip_u64x2(upd_code, upd_len, upd_addr, gp + 0x5cU, andpd_xmm1_rip, 4U, rr, nrr, 0x7fffffffffffffffULL, 0x7fffffffffffffffULL) &&
          fa_ins_match_rip_u64x2(upd_code, upd_len, upd_addr, gp + 0x64U, movapd_xmm2_rip, 4U, rr, nrr, 0x3fd0000000000000ULL, 0x3fd0000000000000ULL) &&
          fa_ins_match_rip_u64x2(upd_code, upd_len, upd_addr, gp + 0x80U, movapd_xmm3_rip, 4U, rr, nrr, 0xc05324687a27a35eULL, 0xc05324687a27a35eULL) &&
          fa_ins_match_rip_u64x2(upd_code, upd_len, upd_addr, gp + 0x8cU, addpd_xmm3_rip, 4U, rr, nrr, 0x405466876b29f494ULL, 0x405466876b29f494ULL) &&
          fa_ins_match_rip_u64x2(upd_code, upd_len, upd_addr, gp + 0x94U, mulpd_xmm1_rip, 4U, rr, nrr, 0xc044abbc02329376ULL, 0xc044abbc02329376ULL) &&
          fa_ins_match_rip_u64x2(upd_code, upd_len, upd_addr, gp + 0x9cU, addpd_xmm1_rip, 4U, rr, nrr, 0x401921fb51bf1614ULL, 0x401921fb51bf1614ULL) &&
          fa_ins_match_rip_u64x2(upd_code, upd_len, upd_addr, gp + 0xb0U, mulpd_xmm0_rip, 4U, rr, nrr, 0x4043d4243780214bULL, 0x4043d4243780214bULL))) {
        out->pickup_fail_step = 4U;
        return 1;
    }
    size_t pm_pc = gp + 0xe1U;
    if (!(upd_code[pm_pc + 0x00U] == 0x48 && upd_code[pm_pc + 0x01U] == 0x8d && upd_code[pm_pc + 0x02U] == 0xb3 &&
          fa_ins_u32_eq(upd_code, upd_len, pm_pc + 0x03U, 0x2b0U) &&
          upd_code[pm_pc + 0x07U] == 0x48 && upd_code[pm_pc + 0x08U] == 0x89 && upd_code[pm_pc + 0x09U] == 0xdf &&
          upd_code[pm_pc + 0x0aU] == 0xe8 &&
          fa_ins_rel32_target(upd_code, upd_addr, pm_pc + 0x0bU, pm_pc + 0x0fU) == move_addr &&
          upd_code[pm_pc + 0x0fU] == 0x84 && upd_code[pm_pc + 0x10U] == 0xc0 &&
          upd_code[pm_pc + 0x11U] == 0x0f && upd_code[pm_pc + 0x12U] == 0x84 &&
          fa_ins_rel32_off(upd_code, upd_len, pm_pc + 0x13U, pm_pc + 0x17U, &ok1) == epi_pc && ok1)) {
        out->pickup_fail_step = 5U;
        return 1;
    }
    out->valid_pickup = 1U;
    return 1;
}

// ============================================================================
// Transport-line group scheduling decoder (FA_TL_SCHEDULE)
// Zero-hardcoded-VA validation for Factorio 2.1.28 Linux ELF.
// ============================================================================

static int fa_tl_is_in_ranges(uintptr_t addr, size_t need,
                              const uintptr_t *starts, const uintptr_t *ends, int count) {
    if (!addr || count <= 0) return 0;
    for (int i = 0; i < count; i++) {
        if (addr >= starts[i] && addr < ends[i] && need <= (size_t)(ends[i] - addr)) {
            return 1;
        }
    }
    return 0;
}

static size_t fa_tl_prologue_steal(const uint8_t *code, size_t len) {
    size_t pos = 0;
    while (pos < 14U && pos < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || ins.len == 0) return 0;
        if (ins.is_rip_rel) return 0;
        // Reject relative branches/calls in stolen prologue
        if (ins.op_class == 1 && (ins.op == 0xe8 || ins.op == 0xe9 || ins.op == 0xeb ||
            (ins.op >= 0x70 && ins.op <= 0x7f))) return 0;
        if (ins.op_class == 2 && (ins.op >= 0x80 && ins.op <= 0x8f)) return 0;
        pos += ins.len;
    }
    return (pos >= 14U && pos <= 24U) ? pos : 0;
}

static int fa_decode_tl_schedule_buf(
    int build_id_ok,
    const uint8_t *prep_code, size_t prep_len, uintptr_t prep_addr,
    const uint8_t *upd_code,  size_t upd_len,  uintptr_t upd_addr,
    const uint8_t *fin_code,  size_t fin_len,  uintptr_t fin_addr,
    const uint8_t *ofin_code, size_t ofin_len, uintptr_t ofin_addr,
    const uint8_t *disp_code, size_t disp_len, uintptr_t disp_addr,
    const uint8_t *resz_code, size_t resz_len, uintptr_t resz_addr,
    const uint8_t *mtr_code,  size_t mtr_len,  uintptr_t mtr_addr,
    const uint8_t *mtt_code,  size_t mtt_len,  uintptr_t mtt_addr,
    const uint8_t *str_code,  size_t str_len,  uintptr_t str_addr,
    uintptr_t mgr_ztv_addr, size_t mgr_ztv_size,
    uintptr_t ctx_ztv_addr, size_t ctx_ztv_size,
    const uintptr_t *r_starts, const uintptr_t *r_ends, int r_count,
    const uintptr_t *x_starts, const uintptr_t *x_ends, int x_count,
    FaTlScheduleInfo *out)
{
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    out->build_id_ok = (uint8_t)(build_id_ok ? 1U : 0U);

    // Step 1: Validate symbols, build ID, and vtables
    if (!build_id_ok) { out->fail_step = 1U; return 0; }
    if (!prep_code || prep_len < 64U || !prep_addr ||
        !upd_code  || upd_len  < 0x100U || !upd_addr ||
        !fin_code  || fin_len  < 32U || !fin_addr ||
        !ofin_code || ofin_len < 32U || !ofin_addr ||
        !disp_code || disp_len < 64U || !disp_addr ||
        !resz_code || resz_len < 16U || !resz_addr ||
        !mtr_code  || mtr_len  < 64U || !mtr_addr ||
        !mtt_code  || mtt_len  < 32U || !mtt_addr ||
        !str_code  || str_len  < 32U || !str_addr) {
        out->fail_step = 1U;
        return 0;
    }
    if (!mgr_ztv_addr || mgr_ztv_size < 40U || !ctx_ztv_addr || ctx_ztv_size < 64U) {
        out->fail_step = 1U;
        return 0;
    }
    if (!fa_tl_is_in_ranges(mgr_ztv_addr, 40U, r_starts, r_ends, r_count) ||
        !fa_tl_is_in_ranges(ctx_ztv_addr, 64U, r_starts, r_ends, r_count)) {
        out->fail_step = 1U;
        return 0;
    }

    uintptr_t slot_prep = 0, slot_upd = 0, slot_fin = 0;
    memcpy(&slot_prep, (const void *)(mgr_ztv_addr + 0x10U), 8);
    memcpy(&slot_upd,  (const void *)(mgr_ztv_addr + 0x18U), 8);
    memcpy(&slot_fin,  (const void *)(mgr_ztv_addr + 0x20U), 8);
    if (slot_prep != prep_addr || slot_upd != upd_addr || slot_fin != fin_addr) {
        out->fail_step = 2U;
        return 0;
    }
    for (size_t off = 0x10U; off <= 0x28U; off += 8U) {
        uintptr_t fn = 0;
        memcpy(&fn, (const void *)(ctx_ztv_addr + off), 8);
        if (!fa_tl_is_in_ranges(fn, 1U, x_starts, x_ends, x_count)) {
            out->fail_step = 2U;
            return 0;
        }
    }

    out->prep_addr = prep_addr; out->prep_len = prep_len;
    out->upd_addr  = upd_addr;  out->upd_len  = upd_len;
    out->fin_addr  = fin_addr;  out->fin_len  = fin_len;
    out->out_fin_addr = ofin_addr; out->out_fin_len = ofin_len;
    out->dispatch_addr = disp_addr; out->dispatch_len = disp_len;
    out->vec_resize_addr = resz_addr; out->vec_resize_len = resz_len;
    out->mt_runner_addr = mtr_addr; out->mt_runner_len = mtr_len;
    out->mt_task_addr = mtt_addr; out->mt_task_len = mtt_len;
    out->st_runner_addr = str_addr; out->st_runner_len = str_len;
    out->vptr_mgr = mgr_ztv_addr + 0x10U;
    out->vptr_ctx = ctx_ztv_addr + 0x10U;

    // Step 2: Validate prologues
    out->prep_steal = (uint8_t)fa_tl_prologue_steal(prep_code, prep_len);
    out->upd_steal  = (uint8_t)fa_tl_prologue_steal(upd_code, upd_len);
    out->fin_steal  = (uint8_t)fa_tl_prologue_steal(fin_code, fin_len);
    if (out->prep_steal < 14U || out->upd_steal < 14U || out->fin_steal < 14U) {
        out->fail_step = 3U;
        return 0;
    }

    // Step 3: Validate TransportLineManager::prepare W dataflow
    // Expect mov %edx, -0xb4(%rbp) (89 95 4c ff ff ff) near entry, and ONLY one
    // reference to -0xb4(%rbp) later: mov -0xb4(%rbp), %esi (8b b5 4c ff ff ff)
    // right before cmp %rsi, %rcx / lea 0x88(%rbx), %rdi / call resize.
    int32_t w_slot = 0;
    size_t w_store_pos = 0;
    int w_load_count = 0;
    int found_xchg = 0, found_resize_call = 0, found_upd_flag = 0;
    for (size_t pos = 0; pos < prep_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(prep_code + pos, prep_len - pos, &ins) || ins.len == 0) break;
        if (w_store_pos == 0 && pos < 48U && ins.len == 6U &&
            prep_code[pos] == 0x89 && prep_code[pos + 1] == 0x95) {
            memcpy(&w_slot, prep_code + pos + 2, 4);
            w_store_pos = pos + ins.len;
        } else if (w_store_pos != 0 && ins.mem_base == 5 && ins.has_disp && ins.disp == w_slot) {
            // Must be mov w_slot(%rbp), %esi (8b b5 disp32)
            if (ins.len == 6U && prep_code[pos] == 0x8b && prep_code[pos + 1] == 0xb5) {
                w_load_count++;
                // Verify call to vector<MultithreadingOutput>::resize within next 24 bytes
                for (size_t k = pos + ins.len; k < prep_len && k < pos + 32U; ) {
                    X86Insn ki;
                    if (!x86_decode_insn(prep_code + k, prep_len - k, &ki) || ki.len == 0) break;
                    if (ki.op_class == 1 && ki.op == 0xe8) {
                        uintptr_t target = (uintptr_t)((int64_t)(prep_addr + k + ki.len) + (int64_t)ki.imm);
                        if (target == resz_addr) found_resize_call = 1;
                        break;
                    }
                    k += ki.len;
                }
            } else {
                // Unexpected extra read or write of W slot
                out->fail_step = 4U;
                return 0;
            }
        }
        // xchg %rax, 0xc0(%rbx) => 48 87 83 c0 00 00 00
        if (ins.len == 7U && prep_code[pos] == 0x48 && prep_code[pos + 1] == 0x87 &&
            prep_code[pos + 2] == 0x83) {
            uint32_t disp = 0;
            memcpy(&disp, prep_code + pos + 3, 4);
            if (disp == 0xc0U) found_xchg = 1;
        }
        // movb $0x1, 0x85(%rbx) => c6 83 85 00 00 00 01
        if (ins.len == 7U && prep_code[pos] == 0xc6 && prep_code[pos + 1] == 0x83 &&
            prep_code[pos + 6] == 0x01) {
            uint32_t disp = 0;
            memcpy(&disp, prep_code + pos + 2, 4);
            if (disp == 0x85U) found_upd_flag = 1;
        }
        pos += ins.len;
    }
    if (w_store_pos == 0 || w_load_count != 1 || !found_resize_call || !found_xchg || !found_upd_flag) {
        out->fail_step = 4U;
        return 0;
    }

    // Step 4: Validate TransportLineManager::update interior sites & both lock xadd claims
    int xadd_count = 0;
    uintptr_t first_xadd_jmp = 0;
    uintptr_t repeat_xadd_addr = 0;
    uintptr_t post_site_addr = 0;
    uintptr_t select_site_addr = 0;
    for (size_t pos = 0; pos < upd_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(upd_code + pos, upd_len - pos, &ins) || ins.len == 0) break;
        // lock xadd %rax, 0xc0(%rdi) => f0 48 0f c1 87 c0 00 00 00
        if (ins.len == 9U &&
            upd_code[pos] == 0xf0 && upd_code[pos + 1] == 0x48 &&
            upd_code[pos + 2] == 0x0f && upd_code[pos + 3] == 0xc1 &&
            upd_code[pos + 4] == 0x87) {
            uint32_t disp = 0;
            memcpy(&disp, upd_code + pos + 5, 4);
            if (disp == 0xc0U) {
                xadd_count++;
                if (xadd_count == 2) repeat_xadd_addr = upd_addr + pos;
            }
        }
        // call MultithreadingOutput::finish
        if (ins.op_class == 1 && ins.op == 0xe8) {
            uintptr_t target = (uintptr_t)((int64_t)(upd_addr + pos + ins.len) + (int64_t)ins.imm);
            if (target == ofin_addr) {
                post_site_addr = upd_addr + pos + ins.len;
            }
        }
        // First claim path ends with: mov %rdi, -0x30(%rbp); jmp rel8 -> select_site
        if (xadd_count == 1 && first_xadd_jmp == 0 &&
            ins.len == 2U && upd_code[pos] == 0xeb) {
            first_xadd_jmp = (uintptr_t)((int64_t)(upd_addr + pos + 2U) + (int64_t)(int8_t)upd_code[pos + 1]);
        }
        // Common pre-group 16-byte site:
        //   4c 8b 2c c1       mov (%rcx,%rax,8), %r13
        //   4d 8b 65 10       mov 0x10(%r13), %r12
        //   49 8b 45 48       mov 0x48(%r13), %rax
        //   48 8d 4d c0       lea -0x40(%rbp), %rcx
        if (xadd_count == 2 && select_site_addr == 0 && pos + 16U <= upd_len &&
            memcmp(upd_code + pos,
                   "\x4c\x8b\x2c\xc1\x4d\x8b\x65\x10\x49\x8b\x45\x48\x48\x8d\x4d\xc0", 16) == 0) {
            select_site_addr = upd_addr + pos;
            memcpy(out->select_orig, upd_code + pos, 16);
            out->select_len = 16U;
            out->select_addr = select_site_addr;
            out->select_resume = select_site_addr + 16U;
        }
        pos += ins.len;
    }
    if (xadd_count != 2 || !select_site_addr || first_xadd_jmp != select_site_addr ||
        !post_site_addr || !repeat_xadd_addr || repeat_xadd_addr != post_site_addr + 9U) {
        out->fail_step = 5U;
        return 0;
    }
    size_t post_off = (size_t)(post_site_addr - upd_addr);
    if (post_off + 9U > upd_len ||
        memcmp(upd_code + post_off, "\xb8\x01\x00\x00\x00\x48\x8b\x7d\xd0", 9) != 0) {
        out->fail_step = 5U;
        return 0;
    }
    out->post_addr = post_site_addr;
    out->post_resume = post_site_addr + 9U;
    out->post_len = 9U;
    memcpy(out->post_orig, upd_code + post_off, 9);

    // No-interior-target check across the entire update function
    for (size_t pos = 0; pos < upd_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(upd_code + pos, upd_len - pos, &ins) || ins.len == 0) break;
        int is_br = 0;
        if (ins.op_class == 1 && (ins.op == 0xe8 || ins.op == 0xe9 || ins.op == 0xeb ||
            (ins.op >= 0x70 && ins.op <= 0x7f))) is_br = 1;
        if (ins.op_class == 2 && (ins.op >= 0x80 && ins.op <= 0x8f)) is_br = 1;
        if (is_br) {
            uintptr_t target = (uintptr_t)((int64_t)(upd_addr + pos + ins.len) + (int64_t)ins.imm);
            if (target > out->select_addr && target < out->select_resume) {
                out->fail_step = 6U;
                return 0;
            }
            if (target >= out->post_addr && target < out->post_resume) {
                out->fail_step = 6U;
                return 0;
            }
        }
        pos += ins.len;
    }

    // Step 5: Validate finish, MultithreadingOutput::finish, dispatchActions
    int fin_clears_flag = 0, fin_calls_disp = 0;
    for (size_t pos = 0; pos < fin_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(fin_code + pos, fin_len - pos, &ins) || ins.len == 0) break;
        if (ins.len == 7U && memcmp(fin_code + pos, "\xc6\x87\x85\x00\x00\x00\x00", 7) == 0) {
            fin_clears_flag = 1;
        }
        if (ins.op_class == 1 && ins.op == 0xe8) {
            uintptr_t target = (uintptr_t)((int64_t)(fin_addr + pos + ins.len) + (int64_t)ins.imm);
            if (target == disp_addr) fin_calls_disp = 1;
        }
        pos += ins.len;
    }
    if (!fin_clears_flag || !fin_calls_disp) {
        out->fail_step = 7U;
        return 0;
    }

    // dispatchActions min-heap comparison check: cmp %rax, 0x20(%rbx,%rsi,8); jbe ...
    int disp_min_heap_ok = 0;
    for (size_t pos = 0; pos + 11U <= disp_len; pos++) {
        if (memcmp(disp_code + pos, "\x48\x39\x44\xf3\x20\x0f\x86", 7) == 0) {
            disp_min_heap_ok = 1;
            break;
        }
    }
    if (!disp_min_heap_ok) {
        out->fail_step = 7U;
        return 0;
    }

    // Step 6: Validate MT runner prepare call return PC
    uintptr_t mt_prep_ret = 0;
    for (size_t pos = 0; pos + 2U <= mtr_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(mtr_code + pos, mtr_len - pos, &ins) || ins.len == 0) break;
        if (ins.len == 2U && mtr_code[pos] == 0xff && mtr_code[pos + 1] == 0x10) {
            mt_prep_ret = mtr_addr + pos + 2U;
            break;
        }
        pos += ins.len;
    }
    if (!mt_prep_ret) {
        out->fail_step = 8U;
        return 0;
    }
    out->mt_runner_prep_ret = mt_prep_ret;

    // Verified Linux 2.1.28 struct offsets
    out->mgr_map_off         = 0x8U;
    out->mgr_all_cnt_off     = 0x10U;
    out->mgr_act_beg_off     = 0x28U;
    out->mgr_act_end_off     = 0x30U;
    out->mgr_act_cap_off     = 0x38U;
    out->mgr_common_ctx_off  = 0x40U;
    out->mgr_req_cnt_off     = 0x78U;
    out->mgr_remerge_off     = 0x84U;
    out->mgr_upd_in_prog_off = 0x85U;
    out->mgr_out_beg_off     = 0x88U;
    out->mgr_out_end_off     = 0x90U;
    out->mgr_out_cap_off     = 0x98U;
    out->mgr_claim_off       = 0xc0U;
    out->map_tick_off        = 0x190U;
    out->grp_ctx_off         = 0x10U;
    out->grp_mgr_off         = 0x18U;
    out->grp_all_cnt_off     = 0x20U;
    out->grp_all_sent_off    = 0x28U;
    out->grp_order_off       = 0x38U;
    out->grp_dirty_off       = 0x3cU;
    out->grp_act_cnt_off     = 0x40U;
    out->grp_act_sent_off    = 0x48U;
    out->grp_cursor_off      = 0x58U;
    out->line_all_hook_off   = 0x8U;
    out->line_act_hook_off   = 0x18U;
    out->line_grp_off        = 0x28U;
    out->line_out_conn_off   = 0x68U;
    out->line_in_conn_off    = 0x70U;
    out->line_out_split_off  = 0x88U;
    out->line_in_split_off   = 0x90U;
    out->line_side_beg_off   = 0xf8U;
    out->line_side_end_off   = 0x100U;
    out->out_stride          = 0x38U;
    out->out_act_beg_off     = 0x0U;
    out->out_act_end_off     = 0x8U;
    out->out_fin_cnt_off     = 0x18U;
    out->out_pair_beg_off    = 0x20U;
    out->out_pair_end_off    = 0x28U;
    out->action_stride       = 0x20U;
    out->pair_stride         = 0x10U;
    out->slot_ctx_vptr       = -0x40;
    out->slot_out_ptr        = -0x38;
    out->slot_mgr_ptr        = -0x30;
    out->valid               = 1U;
    out->fail_step           = 0U;
    return 1;
}

static int fa_decode_tl_schedule(void) {
    int bid_ok = fa_build_id_2128(exe_build_id, exe_build_id_valid) != FA_BUILD_UNKNOWN;
    const SymEntry *s_prep = fa_sym_find_exact("_ZN20TransportLineManager7prepareE7MapTickj");
    const SymEntry *s_upd  = fa_sym_find_exact("_ZN20TransportLineManager6updateEj");
    const SymEntry *s_fin  = fa_sym_find_exact("_ZN20TransportLineManager6finishEv");
    const SymEntry *s_ofin = fa_sym_find_exact("_ZN20MultithreadingOutput6finishEm");
    const SymEntry *s_disp = fa_sym_find_exact("_ZN20MultithreadingOutput15dispatchActionsESt4spanIS_Lm18446744073709551615EE");
    const SymEntry *s_resz = fa_sym_find_exact("_ZNSt6vectorI20MultithreadingOutputSaIS0_EE6resizeEm");
    const SymEntry *s_mtr  = fa_sym_find_exact("_ZNSt17_Function_handlerIFvSt16initializer_listIP22MultithreadedUpdatableEEZN3Map31createMultiThreadedUpdateRunnerEjE3$_0E9_M_invokeERKSt9_Any_dataOS3_");
    const SymEntry *s_mtt  = fa_sym_find_exact("_ZNSt17_Function_handlerIFvvEZZN3Map31createMultiThreadedUpdateRunnerEjENK3$_0clESt16initializer_listIP22MultithreadedUpdatableEEUlvE_E9_M_invokeERKSt9_Any_data");
    const SymEntry *s_str  = fa_sym_find_exact("_ZNSt17_Function_handlerIFvSt16initializer_listIP22MultithreadedUpdatableEEZN3Map32createSingleThreadedUpdateRunnerEvE3$_0E9_M_invokeERKSt9_Any_dataOS3_");
    if (!s_prep || !s_upd || !s_fin || !s_ofin || !s_disp || !s_resz || !s_mtr || !s_mtt || !s_str) {
        memset(&fa_tl_sched, 0, sizeof(fa_tl_sched));
        fa_tl_sched.build_id_ok = (uint8_t)bid_ok;
        fa_tl_sched.fail_step = 1U;
        return 0;
    }
    return fa_decode_tl_schedule_buf(
        bid_ok,
        (const uint8_t *)(exe_load_bias + s_prep->start), (size_t)(s_prep->end - s_prep->start), exe_load_bias + s_prep->start,
        (const uint8_t *)(exe_load_bias + s_upd->start),  (size_t)(s_upd->end  - s_upd->start),  exe_load_bias + s_upd->start,
        (const uint8_t *)(exe_load_bias + s_fin->start),  (size_t)(s_fin->end  - s_fin->start),  exe_load_bias + s_fin->start,
        (const uint8_t *)(exe_load_bias + s_ofin->start), (size_t)(s_ofin->end - s_ofin->start), exe_load_bias + s_ofin->start,
        (const uint8_t *)(exe_load_bias + s_disp->start), (size_t)(s_disp->end - s_disp->start), exe_load_bias + s_disp->start,
        (const uint8_t *)(exe_load_bias + s_resz->start), (size_t)(s_resz->end - s_resz->start), exe_load_bias + s_resz->start,
        (const uint8_t *)(exe_load_bias + s_mtr->start),  (size_t)(s_mtr->end  - s_mtr->start),  exe_load_bias + s_mtr->start,
        (const uint8_t *)(exe_load_bias + s_mtt->start),  (size_t)(s_mtt->end  - s_mtt->start),  exe_load_bias + s_mtt->start,
        (const uint8_t *)(exe_load_bias + s_str->start),  (size_t)(s_str->end  - s_str->start),  exe_load_bias + s_str->start,
        fa_tl_mgr_ztv_addr, fa_tl_mgr_ztv_size,
        fa_tl_ctx_ztv_addr, fa_tl_ctx_ztv_size,
        exe_r_start, exe_r_end, exe_r_count,
        exe_x_start, exe_x_end, exe_x_count,
        &fa_tl_sched);
}

// ============================================================================
// FA_AGT_IDLE: Agricultural tower idle search zero-hardcoded-VA decoder
// ============================================================================

static int fa_agt_decode_buf(
    int build_id_ok,
    const uint8_t *upd_code,  size_t upd_len,  uintptr_t upd_addr,
    const uint8_t *try_code,  size_t try_len,  uintptr_t try_addr,
    const uint8_t *can_code,  size_t can_len,  uintptr_t can_addr,
    const uint8_t *surf_code, size_t surf_len, uintptr_t surf_addr,
    const uint8_t *tile_code, size_t tile_len, uintptr_t tile_addr,
    const uint8_t *ecol_code, size_t ecol_len, uintptr_t ecol_addr,
    const uint8_t *ghst_code, size_t ghst_len, uintptr_t ghst_addr,
    const uint8_t *aabb_code, size_t aabb_len, uintptr_t aabb_addr,
    uintptr_t dtor_addr,
    uintptr_t ztv_plant_addr, size_t ztv_plant_size,
    uintptr_t ztv_tree_addr,  size_t ztv_tree_size,
    uintptr_t ent_proto_vec,  size_t ent_proto_size,
    uintptr_t cmask_vec,      size_t cmask_size,
    const uintptr_t *r_start, const uintptr_t *r_end, int r_count,
    FaAgtIdleInfo *out)
{
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    out->build_id_ok = (uint8_t)(build_id_ok ? 1U : 0U);
    if (!build_id_ok) { out->fail_step = 2U; return 0; }
    if (!upd_code || upd_len < 0x360U || !try_code || try_len < 0x800U ||
        !can_code || can_len < 0x160U || !surf_code || surf_len < 0x140U ||
        !tile_code || tile_len < 0x190U || !ecol_code || ecol_len < 0x60U ||
        !ghst_code || ghst_len < 8U || !aabb_code || aabb_len < 0x35U ||
        !dtor_addr) {
        out->fail_step = 3U; return 0;
    }

    // 1. Validate vtables and vector objects
    if (!ztv_plant_addr || ztv_plant_size < 0xca8U ||
        !ztv_tree_addr  || ztv_tree_size  < 0xca8U ||
        !ent_proto_vec  || ent_proto_size != 24U ||
        !cmask_vec      || cmask_size     != 24U) {
        out->fail_step = 4U; return 0;
    }
    if (!fa_tl_is_in_ranges(ztv_plant_addr, 0xca8U, r_start, r_end, r_count) ||
        !fa_tl_is_in_ranges(ztv_tree_addr,  0xca8U, r_start, r_end, r_count)) {
        out->fail_step = 5U; return 0;
    }
    uintptr_t vptr_plant = ztv_plant_addr + 0x10U;
    uintptr_t vptr_tree  = ztv_tree_addr  + 0x10U;
    uintptr_t p_col = 0, p_gh = 0, t_col = 0, t_gh = 0;
    memcpy(&p_col, (const void *)(vptr_plant + 0x248U), 8);
    memcpy(&p_gh,  (const void *)(vptr_plant + 0xc90U), 8);
    memcpy(&t_col, (const void *)(vptr_tree  + 0x248U), 8);
    memcpy(&t_gh,  (const void *)(vptr_tree  + 0xc90U), 8);
    if (p_col != ecol_addr || t_col != ecol_addr ||
        p_gh  != ghst_addr || t_gh  != ghst_addr) {
        out->fail_step = 6U; return 0;
    }

    // 2. Verify Entity::asEntityGhost const returns NULL (push rbp; mov rsp,rbp; xor eax,eax; pop rbp; ret)
    static const uint8_t k_ghst_ret[8] = { 0x55, 0x48, 0x89, 0xe5, 0x31, 0xc0, 0x5d, 0xc3 };
    if (memcmp(ghst_code, k_ghst_ret, 8) != 0) {
        out->fail_step = 7U; return 0;
    }

    // 3. Verify AgriculturalTower::update prologue and both tryObtainingTask CALL sites
    static const uint8_t k_upd_pro[6] = { 0x55, 0x48, 0x89, 0xe5, 0x41, 0x57 };
    if (memcmp(upd_code, k_upd_pro, 6) != 0) {
        out->fail_step = 8U; return 0;
    }
    uintptr_t upd_phase_call = 0, upd_done_call = 0;
    size_t uoff = 0;
    while (uoff < upd_len) {
        X86Insn ins;
        if (!x86_decode_insn(upd_code + uoff, upd_len - uoff, &ins) || ins.len == 0) break;
        if (ins.op == 0xe8 && ins.has_imm) {
            uintptr_t tgt = upd_addr + uoff + ins.len + (uintptr_t)(intptr_t)ins.imm;
            if (tgt == try_addr) {
                if (!upd_phase_call) upd_phase_call = upd_addr + uoff;
                else if (!upd_done_call) upd_done_call = upd_addr + uoff;
            }
        }
        uoff += ins.len;
    }
    if (!upd_phase_call || !upd_done_call) {
        out->fail_step = 9U; return 0;
    }

    // 4. Verify tryObtainingTask preheader, loop head, cand CALL, exhaustion, Task::~Task CALL
    static const uint8_t k_pre[11] = {
        0x48, 0x8b, 0x45, 0xc8,             // mov -0x38(%rbp), %rax
        0x41, 0x89, 0xc5,                   // mov %eax, %r13d
        0x0f, 0x1f, 0x40, 0x00              // nopl 0x0(%rax)
    };
    uintptr_t pre_addr = 0;
    size_t pre_off = 0;
    for (size_t i = 0; i + sizeof(k_pre) <= try_len; i++) {
        if (memcmp(try_code + i, k_pre, sizeof(k_pre)) == 0) {
            // Verify loop head immediately follows: mov -0x38(%rbp), %rax; cmp %eax, %r15d
            if (i + sizeof(k_pre) + 7 <= try_len &&
                try_code[i + 11] == 0x48 && try_code[i + 12] == 0x8b &&
                try_code[i + 13] == 0x45 && try_code[i + 14] == 0xc8 &&
                try_code[i + 15] == 0x41 && try_code[i + 16] == 0x39 &&
                try_code[i + 17] == 0xc7) {
                pre_addr = try_addr + i;
                pre_off = i;
                break;
            }
        }
    }
    if (!pre_addr) {
        out->fail_step = 10U; return 0;
    }
    uintptr_t loop_head = pre_addr + 11U;

    // Scan loop body for cand CALL -> can_addr, backedge -> loop_head, exhaust jmp
    uintptr_t cand_call = 0, exhaust_addr = 0;
    size_t loff = pre_off + 11U;
    size_t lmax = (loff + 0x90U < try_len) ? (loff + 0x90U) : try_len;
    while (loff < lmax) {
        X86Insn ins;
        if (!x86_decode_insn(try_code + loff, try_len - loff, &ins) || ins.len == 0) break;
        if (ins.op == 0xe8 && ins.has_imm && !cand_call) {
            uintptr_t tgt = try_addr + loff + ins.len + (uintptr_t)(intptr_t)ins.imm;
            if (tgt == can_addr) cand_call = try_addr + loff;
        }
        if (cand_call && (ins.op == 0xe9 || ins.op == 0xeb) && ins.has_imm && !exhaust_addr) {
            uintptr_t tgt = try_addr + loff + ins.len + (uintptr_t)(intptr_t)ins.imm;
            if (tgt >= try_addr && tgt < pre_addr) exhaust_addr = tgt;
        }
        loff += ins.len;
    }
    if (!cand_call || !exhaust_addr) {
        out->fail_step = 11U; return 0;
    }

    // Verify Task::~Task CALL at exhaust_addr + 7
    uintptr_t dtor_call_addr = 0;
    size_t ex_off = (size_t)(exhaust_addr - try_addr);
    for (size_t i = ex_off; i < ex_off + 16U && i < try_len; ) {
        X86Insn ins;
        if (!x86_decode_insn(try_code + i, try_len - i, &ins) || ins.len == 0) break;
        if (ins.op == 0xe8 && ins.has_imm) {
            uintptr_t tgt = try_addr + i + ins.len + (uintptr_t)(intptr_t)ins.imm;
            if (tgt == dtor_addr) { dtor_call_addr = try_addr + i; break; }
        }
        i += ins.len;
    }
    if (!dtor_call_addr) {
        out->fail_step = 12U; return 0;
    }

    // No-interior-target check across tryObtainingTask for (pre_addr, loop_head)
    size_t toff = 0;
    while (toff < try_len) {
        X86Insn ins;
        if (!x86_decode_insn(try_code + toff, try_len - toff, &ins) || ins.len == 0) break;
        if (ins.is_branch && ins.has_imm) {
            uintptr_t tgt = try_addr + toff + ins.len + (uintptr_t)(intptr_t)ins.imm;
            if (tgt > pre_addr && tgt < loop_head) {
                out->fail_step = 13U; return 0;
            }
        }
        toff += ins.len;
    }

    // 5. Verify canExecutePlantTask: RIP-rel EntityPrototype vector + first collision CALL
    uintptr_t first_coll_call = 0;
    int saw_proto_vec = 0;
    size_t coff = 0;
    while (coff < can_len) {
        X86Insn ins;
        if (!x86_decode_insn(can_code + coff, can_len - coff, &ins) || ins.len == 0) break;
        if (can_code[coff] == 0x48 && coff + 7 <= can_len &&
            can_code[coff + 1] == 0x8b && (can_code[coff + 2] & 0xc7) == 0x05) {
            int32_t disp32 = 0;
            memcpy(&disp32, can_code + coff + 3, 4);
            uintptr_t ref = can_addr + coff + 7U + (uintptr_t)(intptr_t)disp32;
            if (ref == ent_proto_vec) saw_proto_vec = 1;
        }
        if (ins.op == 0xe8 && ins.has_imm && !first_coll_call) {
            uintptr_t tgt = can_addr + coff + ins.len + (uintptr_t)(intptr_t)ins.imm;
            if (tgt == surf_addr) { first_coll_call = can_addr + coff; break; }
        }
        coff += ins.len;
    }
    if (!saw_proto_vec || !first_coll_call) {
        out->fail_step = 14U; return 0;
    }

    // 6. Verify Surface::collideWithEntityPredicate calls getAABB and advancedTileCollidePredicate
    int saw_aabb = 0, saw_tile = 0;
    size_t soff = 0;
    while (soff < surf_len) {
        X86Insn ins;
        if (!x86_decode_insn(surf_code + soff, surf_len - soff, &ins) || ins.len == 0) break;
        if (ins.op == 0xe8 && ins.has_imm) {
            uintptr_t tgt = surf_addr + soff + ins.len + (uintptr_t)(intptr_t)ins.imm;
            if (tgt == aabb_addr) saw_aabb = 1;
            if (tgt == tile_addr) saw_tile = 1;
        }
        soff += ins.len;
    }
    if (!saw_aabb || !saw_tile) {
        out->fail_step = 15U; return 0;
    }

    // 7. Verify advancedTileCollidePredicate references CollisionMaskIndex::indexToCollisionMask
    int saw_cmask = 0;
    size_t tioff = 0;
    while (tioff < tile_len) {
        X86Insn ins;
        if (!x86_decode_insn(tile_code + tioff, tile_len - tioff, &ins) || ins.len == 0) break;
        if (tile_code[tioff] == 0x48 && tioff + 7 <= tile_len &&
            tile_code[tioff + 1] == 0x8b && (tile_code[tioff + 2] & 0xc7) == 0x05) {
            int32_t disp32 = 0;
            memcpy(&disp32, tile_code + tioff + 3, 4);
            uintptr_t ref = tile_addr + tioff + 7U + (uintptr_t)(intptr_t)disp32;
            if (ref == cmask_vec) { saw_cmask = 1; break; }
        }
        tioff += ins.len;
    }
    if (!saw_cmask) {
        out->fail_step = 16U; return 0;
    }

    out->upd_addr             = upd_addr;
    out->upd_len              = upd_len;
    out->upd_steal            = 6U;
    out->upd_phase_call_addr  = upd_phase_call;
    out->upd_done_call_addr   = upd_done_call;
    out->try_addr             = try_addr;
    out->try_len              = try_len;
    out->pre_addr             = pre_addr;
    out->loop_head_addr       = loop_head;
    out->cand_call_addr       = cand_call;
    out->exhaust_addr         = exhaust_addr;
    out->task_dtor_call_addr  = dtor_call_addr;
    out->task_dtor_addr       = dtor_addr;
    out->pre_len              = 7U;
    memcpy(out->pre_orig, k_pre, 7U);
    out->can_addr             = can_addr;
    out->can_len              = can_len;
    out->first_coll_call_addr = first_coll_call;
    out->surf_coll_addr       = surf_addr;
    out->surf_coll_len        = surf_len;
    out->tile_coll_addr       = tile_addr;
    out->tile_coll_len        = tile_len;
    out->ent_collide_addr     = ecol_addr;
    out->ent_collide_len      = ecol_len;
    out->as_ghost_addr        = ghst_addr;
    out->as_ghost_len         = ghst_len;
    out->get_aabb_addr        = aabb_addr;
    out->get_aabb_len         = aabb_len;
    out->vptr_plant           = vptr_plant;
    out->vptr_tree            = vptr_tree;
    out->ent_proto_vec        = ent_proto_vec;
    out->cmask_vec            = cmask_vec;
    out->valid                = 1U;
    out->fail_step            = 0U;
    return 1;
}

static int fa_decode_agt_idle(void) {
    int bid_ok = fa_build_id_2128(exe_build_id, exe_build_id_valid) != FA_BUILD_UNKNOWN;
    const SymEntry *s_upd  = fa_sym_find_exact("_ZN17AgriculturalTower6updateEv");
    const SymEntry *s_try  = fa_sym_find_exact("_ZN17AgriculturalTower16tryObtainingTaskEv");
    const SymEntry *s_can  = fa_sym_find_exact("_ZNK17AgriculturalTower19canExecutePlantTaskERKNS_4TaskE");
    const SymEntry *s_surf = fa_sym_find_exact("_ZNK7Surface26collideWithEntityPredicateERK11BoundingBoxRK13CollisionMaskRKSt8functionIFbPK6EntityEESD_");
    const SymEntry *s_tile = fa_sym_find_exact("_Z28advancedTileCollidePredicateIK6EntityEPT_PK12AdvancedTileRK11BoundingBoxRK13CollisionMaskRKSt8functionIFbS3_EESH_");
    const SymEntry *s_ecol = fa_sym_find_exact("_ZNK6Entity7collideERK11BoundingBox");
    const SymEntry *s_ghst = fa_sym_find_exact("_ZNK6Entity13asEntityGhostEv");
    const SymEntry *s_aabb = fa_sym_find_exact("_ZNK11BoundingBox7getAABBEv");
    const SymEntry *s_dtor = fa_sym_find_exact("_ZN17AgriculturalTower4TaskD2Ev");
    if (!s_upd || !s_try || !s_can || !s_surf || !s_tile ||
        !s_ecol || !s_ghst || !s_aabb || !s_dtor) {
        memset(&fa_agt_idle, 0, sizeof(fa_agt_idle));
        fa_agt_idle.build_id_ok = (uint8_t)(bid_ok ? 1U : 0U);
        fa_agt_idle.fail_step = 1U;
        return 0;
    }
    return fa_agt_decode_buf(
        bid_ok,
        (const uint8_t *)(exe_load_bias + s_upd->start),  (size_t)(s_upd->end  - s_upd->start),  exe_load_bias + s_upd->start,
        (const uint8_t *)(exe_load_bias + s_try->start),  (size_t)(s_try->end  - s_try->start),  exe_load_bias + s_try->start,
        (const uint8_t *)(exe_load_bias + s_can->start),  (size_t)(s_can->end  - s_can->start),  exe_load_bias + s_can->start,
        (const uint8_t *)(exe_load_bias + s_surf->start), (size_t)(s_surf->end - s_surf->start), exe_load_bias + s_surf->start,
        (const uint8_t *)(exe_load_bias + s_tile->start), (size_t)(s_tile->end - s_tile->start), exe_load_bias + s_tile->start,
        (const uint8_t *)(exe_load_bias + s_ecol->start), (size_t)(s_ecol->end - s_ecol->start), exe_load_bias + s_ecol->start,
        (const uint8_t *)(exe_load_bias + s_ghst->start), (size_t)(s_ghst->end - s_ghst->start), exe_load_bias + s_ghst->start,
        (const uint8_t *)(exe_load_bias + s_aabb->start), (size_t)(s_aabb->end - s_aabb->start), exe_load_bias + s_aabb->start,
        exe_load_bias + s_dtor->start,
        fa_agt_ztv_plant_addr, fa_agt_ztv_plant_size,
        fa_agt_ztv_tree_addr,  fa_agt_ztv_tree_size,
        fa_agt_ent_proto_list_addr, fa_agt_ent_proto_list_size,
        fa_agt_cmask_list_addr, fa_agt_cmask_list_size,
        exe_r_start, exe_r_end, exe_r_count,
        &fa_agt_idle);
}

static int fa_sphase_no_interior_branch(const uint8_t *code, size_t len, uintptr_t base,
                                        uintptr_t range_lo, uintptr_t range_hi) {
    size_t off = 0U;
    while (off < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + off, len - off, &ins) || ins.len == 0U) return 0;
        if (ins.is_branch && ins.has_imm) {
            uintptr_t ip = base + off;
            uintptr_t tgt = (uintptr_t)((intptr_t)(ip + ins.len) + (intptr_t)ins.imm);
            if ((ip < range_lo || ip >= range_hi) && (tgt > range_lo && tgt < range_hi)) {
                return 0;
            }
        }
        off += ins.len;
    }
    return 1;
}

static int fa_decode_surface_phase(void) {
    memset(&fa_surface_phase, 0, sizeof(fa_surface_phase));
    int bid_ok = fa_build_id_2128(exe_build_id, exe_build_id_valid) != FA_BUILD_UNKNOWN;
    fa_surface_phase.build_id_ok = (uint8_t)(bid_ok ? 1U : 0U);
    if (!bid_ok) { fa_surface_phase.fail_step = 1U; return 0; }

    const SymEntry *s_map  = fa_sym_find_exact("_ZN3Map14updateEntitiesEb");
    const SymEntry *s_surf = fa_sym_find_exact("_ZN7Surface6updateEv");
    const SymEntry *s_ac   = fa_sym_find_exact("_ZN17AsteroidCollector6updateEv");
    const SymEntry *s_ast  = fa_sym_find_exact("_ZN8Asteroid6updateEv");
    const SymEntry *s_thr  = fa_sym_find_exact("_ZN8Thruster6updateEv");
    const SymEntry *s_prsp = fa_sym_find_exact("_ZN13SpacePlatform25prospectChunksToCollectorER17AsteroidCollector");
    const SymEntry *s_es   = fa_sym_find_exact("_ZN20ElectricEnergySource23extractEnergyAndPolluteEdR5Chunk2IDI15EntityPrototypetEdb");
    if (!s_map || !s_surf || !s_ac || !s_ast || !s_thr || !s_prsp || !s_es ||
        !fa_eol.valid || !fa_eol.addr || fa_eol.func_len == 0U ||
        !fa_cb_skip.elec_es_vtable || !fa_cb_skip.void_es_vtable) {
        fa_surface_phase.fail_step = 2U;
        return 0;
    }

    uintptr_t map_addr  = exe_load_bias + (uintptr_t)s_map->start;
    size_t    map_len   = (size_t)(s_map->end - s_map->start);
    uintptr_t surf_addr = exe_load_bias + (uintptr_t)s_surf->start;
    uintptr_t ac_addr   = exe_load_bias + (uintptr_t)s_ac->start;
    size_t    ac_len    = (size_t)(s_ac->end - s_ac->start);
    uintptr_t ast_addr  = exe_load_bias + (uintptr_t)s_ast->start;
    uintptr_t thr_addr  = exe_load_bias + (uintptr_t)s_thr->start;
    uintptr_t prsp_addr = exe_load_bias + (uintptr_t)s_prsp->start;
    uintptr_t es_addr   = exe_load_bias + (uintptr_t)s_es->start;
    size_t    es_len    = (size_t)(s_es->end - s_es->start);

    // 1. Decode Map::updateEntities surface loop around call Surface::update()
    const uint8_t *mc = (const uint8_t *)map_addr;
    uintptr_t map_call = 0, map_loop = 0, map_exit = 0;
    uint32_t beg_off = 0, end_off = 0;
    for (size_t off = 0; off + 5U <= map_len; off++) {
        if (mc[off] == 0xe8) {
            int32_t rel = 0;
            memcpy(&rel, mc + off + 1U, 4);
            uintptr_t tgt = (uintptr_t)((intptr_t)(map_addr + off + 5U) + (intptr_t)rel);
            if (tgt == surf_addr) {
                map_call = map_addr + off;
                break;
            }
        }
    }
    if (!map_call || map_call < map_addr + 0x48U || map_call + 7U > map_addr + map_len) {
        fa_surface_phase.fail_step = 3U;
        return 0;
    }
    // Look backwards for: mov disp32(%rcx), %rbx (48 8b 99 disp32); mov disp32(%rcx), %rax (48 8b 81 disp32)
    for (uintptr_t p = map_call - 14U; p >= map_addr && map_call - p <= 0x60U; p--) {
        const uint8_t *q = (const uint8_t *)p;
        if (q[0] == 0x48 && q[1] == 0x8b && q[2] == 0x99 &&
            q[7] == 0x48 && q[8] == 0x8b && q[9] == 0x81) {
            memcpy(&end_off, q + 3U, 4);
            memcpy(&beg_off, q + 10U, 4);
            if (end_off == beg_off + 8U) {
                map_loop = p;
                break;
            }
        }
    }
    // Expect jmp rel8 right after call Surface::update() (eb dd)
    if (!map_loop || ((const uint8_t *)map_call)[5] != 0xeb) {
        fa_surface_phase.fail_step = 4U;
        return 0;
    }
    map_exit = map_call + 7U;
    if (!fa_sphase_no_interior_branch(mc, map_len, map_addr, map_loop, map_exit)) {
        fa_surface_phase.fail_step = 5U;
        return 0;
    }

    // 2. Decode EntityOrderList::update slots 63 (AsteroidCollector), 64 (Asteroid), 65 (Thruster)
    const uint8_t *ec = (const uint8_t *)fa_eol.addr;
    size_t elen = fa_eol.func_len;
    uintptr_t ac_call = 0, ast_call = 0, thr_call = 0;
    for (size_t off = 0; off + 5U <= elen; off++) {
        if (ec[off] == 0xe8) {
            int32_t rel = 0;
            memcpy(&rel, ec + off + 1U, 4);
            uintptr_t tgt = (uintptr_t)((intptr_t)(fa_eol.addr + off + 5U) + (intptr_t)rel);
            if (tgt == ac_addr && !ac_call) ac_call = fa_eol.addr + off;
            else if (tgt == ast_addr && !ast_call) ast_call = fa_eol.addr + off;
            else if (tgt == thr_addr && !thr_call) thr_call = fa_eol.addr + off;
        }
    }
    if (!ac_call || !ast_call || !thr_call || !(ac_call < ast_call && ast_call < thr_call)) {
        fa_surface_phase.fail_step = 6U;
        return 0;
    }
    // Scan backward from ac_call for slot 63 header: lea disp32(%r12), %r14 (4d 8d b4 24 disp32)
    uintptr_t s63_addr = 0, cb_addr = 0;
    uint32_t s63_off = 0, s64_off = 0, s65_off = 0;
    for (uintptr_t p = ac_call - 0x40U; p >= fa_eol.addr && ac_call - p <= 0x100U; p--) {
        const uint8_t *q = (const uint8_t *)p;
        if (q[0] == 0x4d && q[1] == 0x8d && q[2] == 0xb4 && q[3] == 0x24 &&
            q[8] == 0x49 && q[9] == 0x8d && q[10] == 0xbc && q[11] == 0x24 &&
            q[24] == 0xe8) {
            memcpy(&s63_off, q + 4U, 4);
            int32_t rel = 0;
            memcpy(&rel, q + 25U, 4);
            cb_addr = (uintptr_t)((intptr_t)(p + 29U) + (intptr_t)rel);
            s63_addr = p;
            break;
        }
    }
    // Scan forward from ac_call to find slot 64 (s64_off), slot 65 (s65_off), slot 66 (s66_off)
    uintptr_t s64_addr = 0, s66_addr = 0;
    if (s63_addr) {
        for (uintptr_t p = ac_call; p + 8U < ast_call; p++) {
            const uint8_t *q = (const uint8_t *)p;
            if (q[0] == 0x4d && q[1] == 0x8d && q[2] == 0xb4 && q[3] == 0x24) {
                uint32_t offv = 0;
                memcpy(&offv, q + 4U, 4);
                if (offv == s63_off + 0x58U) { s64_addr = p; s64_off = offv; break; }
            }
        }
        for (uintptr_t p = ast_call; p + 8U < thr_call; p++) {
            const uint8_t *q = (const uint8_t *)p;
            if (q[0] == 0x4d && q[1] == 0x8d && q[2] == 0xb4 && q[3] == 0x24) {
                uint32_t offv = 0;
                memcpy(&offv, q + 4U, 4);
                if (offv == s63_off + 0xb0U) { s65_off = offv; break; }
            }
        }
        for (uintptr_t p = thr_call; p + 8U < fa_eol.addr + elen && p - thr_call <= 0x160U; p++) {
            const uint8_t *q = (const uint8_t *)p;
            if (q[0] == 0x4d && q[1] == 0x8d && q[2] == 0xb4 && q[3] == 0x24) {
                uint32_t offv = 0;
                memcpy(&offv, q + 4U, 4);
                if (offv == s63_off + 0x108U) { s66_addr = p; break; }
            }
        }
    }
    if (!s63_addr || !s64_addr || !s65_off || !s66_addr || !cb_addr) {
        fa_surface_phase.fail_step = 7U;
        return 0;
    }
    if (!fa_sphase_no_interior_branch(ec, elen, fa_eol.addr, s63_addr, s63_addr + 8U)) {
        fa_surface_phase.fail_step = 8U;
        return 0;
    }

    // 3. Decode AsteroidCollector::update prologue, Phase 2 split (0x2946d5d), epilogue, surf_plat_off
    const uint8_t *acc = (const uint8_t *)ac_addr;
    static const uint8_t k_ac_pro[16] = {
        0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x81,0xec
    };
    if (ac_len < 0x1500U || memcmp(acc, k_ac_pro, 16) != 0) {
        fa_surface_phase.fail_step = 9U;
        return 0;
    }
    uint32_t ac_frame = 0;
    memcpy(&ac_frame, acc + 16U, 4);
    uintptr_t ac_p2 = 0, ac_epi = 0;
    uint32_t surf_plat_off = 0;
    for (size_t off = 0; off + 24U <= ac_len; off++) {
        // mov 0x128(%r10),%r14; mov 0x130(%r10),%r13; cmp %r13,%r14; je rel32
        if (!ac_p2 &&
            acc[off] == 0x4d && acc[off+1] == 0x8b && acc[off+2] == 0xb2 &&
            acc[off+7] == 0x4d && acc[off+8] == 0x8b && acc[off+9] == 0xaa &&
            acc[off+14] == 0x4d && acc[off+15] == 0x39 && acc[off+16] == 0xee &&
            acc[off+17] == 0x0f && acc[off+18] == 0x84) {
            int32_t rel = 0;
            memcpy(&rel, acc + off + 19U, 4);
            uintptr_t tgt = (uintptr_t)((intptr_t)(ac_addr + off + 23U) + (intptr_t)rel);
            if (tgt > ac_addr && tgt + 18U <= ac_addr + ac_len) {
                const uint8_t *ep = (const uint8_t *)tgt;
                uint32_t ef = 0;
                memcpy(&ef, ep + 3U, 4);
                if (ep[0] == 0x48 && ep[1] == 0x81 && ep[2] == 0xc4 && ef == ac_frame && ep[17] == 0xc3) {
                    ac_p2 = ac_addr + off;
                    ac_epi = tgt;
                }
            }
        }
        // call prospectChunksToCollector preamble: mov 0x70(%r10),%rax; mov disp8(%rax),%rdi
        if (!surf_plat_off && acc[off] == 0xe8) {
            int32_t rel = 0;
            memcpy(&rel, acc + off + 1U, 4);
            uintptr_t tgt = (uintptr_t)((intptr_t)(ac_addr + off + 5U) + (intptr_t)rel);
            if (tgt == prsp_addr && off >= 16U) {
                for (size_t back = 4U; back <= 16U; back++) {
                    if (acc[off - back] == 0x48 && acc[off - back + 1] == 0x8b && acc[off - back + 2] == 0x78) {
                        surf_plat_off = (uint32_t)acc[off - back + 3];
                        break;
                    }
                }
            }
        }
    }
    if (!ac_p2 || !ac_epi || !surf_plat_off) {
        fa_surface_phase.fail_step = 10U;
        return 0;
    }
    if (!fa_sphase_no_interior_branch(acc, ac_len, ac_addr, ac_p2, ac_p2 + 7U)) {
        fa_surface_phase.fail_step = 11U;
        return 0;
    }

    // 4. Decode surf_poll_off from ElectricEnergySource::extractEnergyAndPollute
    const uint8_t *esc = (const uint8_t *)es_addr;
    uint32_t surf_poll_off = 0;
    for (size_t off = 0; off + 14U <= es_len; off++) {
        // mov 0x1440(%rsi),%rax (48 8b 86 40 14 00 00); movzwl disp32(%rax),%eax (0f b7 80 disp32)
        if (esc[off] == 0x48 && esc[off+1] == 0x8b && esc[off+2] == 0x86 &&
            esc[off+7] == 0x0f && esc[off+8] == 0xb7 && esc[off+9] == 0x80) {
            memcpy(&surf_poll_off, esc + off + 10U, 4);
            break;
        }
    }
    if (!surf_poll_off) {
        fa_surface_phase.fail_step = 12U;
        return 0;
    }

    fa_surface_phase.map_upd_addr         = map_addr;
    fa_surface_phase.map_upd_len          = map_len;
    fa_surface_phase.map_loop_addr        = map_loop;
    fa_surface_phase.map_loop_exit_addr   = map_exit;
    fa_surface_phase.map_surfaces_beg_off = beg_off;
    fa_surface_phase.map_surfaces_end_off = end_off;
    fa_surface_phase.surf_upd_addr        = surf_addr;
    fa_surface_phase.map_loop_len         = 7U;
    memcpy(fa_surface_phase.map_loop_orig, (const void *)map_loop, 7U);

    fa_surface_phase.eol_slot63_addr      = s63_addr;
    fa_surface_phase.eol_slot64_addr      = s64_addr;
    fa_surface_phase.eol_slot66_addr      = s66_addr;
    fa_surface_phase.eol_slot63_off       = s63_off;
    fa_surface_phase.eol_slot64_off       = s64_off;
    fa_surface_phase.eol_slot65_off       = s65_off;
    fa_surface_phase.eol_node_off         = 0xb8U;
    fa_surface_phase.cb_emplace_back_addr = cb_addr;
    fa_surface_phase.eol_slot63_len       = 8U;
    memcpy(fa_surface_phase.eol_slot63_orig, (const void *)s63_addr, 8U);

    fa_surface_phase.ac_upd_addr          = ac_addr;
    fa_surface_phase.ac_upd_len           = ac_len;
    fa_surface_phase.ac_p2_addr           = ac_p2;
    fa_surface_phase.ac_p2_next_addr      = ac_p2 + 7U;
    fa_surface_phase.ac_epilogue_addr     = ac_epi;
    fa_surface_phase.ac_frame_size        = ac_frame;
    memcpy(fa_surface_phase.ac_prologue_bytes, acc, 20U);
    fa_surface_phase.ac_p2_len            = 7U;
    memcpy(fa_surface_phase.ac_p2_orig, (const void *)ac_p2, 7U);

    fa_surface_phase.asteroid_upd_addr    = ast_addr;
    fa_surface_phase.thruster_upd_addr    = thr_addr;
    fa_surface_phase.surf_plat_off        = surf_plat_off;
    fa_surface_phase.surf_poll_off        = surf_poll_off;
    fa_surface_phase.vptr_elec_es         = fa_cb_skip.elec_es_vtable;
    fa_surface_phase.vptr_void_es         = fa_cb_skip.void_es_vtable;
    fa_surface_phase.valid                = 1U;
    fa_surface_phase.fail_step            = 0U;
    return 1;
}

static void fa_factorio_discover(void) {
    memset(&fa_cbm, 0, sizeof(fa_cbm));
    memset(&fa_ac, 0, sizeof(fa_ac));
    memset(&fa_coloc, 0, sizeof(fa_coloc));
    memset(&fa_en, 0, sizeof(fa_en));
    memset(&fa_surf, 0, sizeof(fa_surf));
    memset(&fa_eol, 0, sizeof(fa_eol));
    memset(&fa_eol_syms, 0, sizeof(fa_eol_syms));
    memset(&fa_sp, 0, sizeof(fa_sp));
    memset(&fa_cn, 0, sizeof(fa_cn));
    memset(&fa_ln, 0, sizeof(fa_ln));
    memset(&fa_radar, 0, sizeof(fa_radar));
    memset(&fa_phase, 0, sizeof(fa_phase));
    memset(&fa_craft, 0, sizeof(fa_craft));
    memset(&fa_ins_st, 0, sizeof(fa_ins_st));
    memset(&fa_ins_motion, 0, sizeof(fa_ins_motion));
    fa_inv.resize_addr = 0;
    fa_inv.resize_len  = 0;
    fa_inv.valid       = 0;
    if (!sym_table || sym_count == 0 || !sym_strtab) return;

    const SymEntry *s_cbm = NULL;
    const SymEntry *s_fin = NULL;
    const SymEntry *s_goocb_cmp = NULL;
    const SymEntry *s_goocb_thn = NULL;
    const SymEntry *s_ins_upd = NULL;
    const SymEntry *s_cc_fulf = NULL;
    const SymEntry *s_cc_getval = NULL;
    const SymEntry *s_gd = NULL;
    const SymEntry *s_ud = NULL;
    const SymEntry *s_up = NULL;
    const SymEntry *s_fm = NULL;
    const SymEntry *s_enm_upd = NULL;
    const SymEntry *s_surf_ld = NULL;
    const SymEntry *s_surf_up = NULL;
    const SymEntry *s_eol = NULL;
    const SymEntry *s_inv_rs = NULL;
    const SymEntry *s_sp_upd = NULL;
    const SymEntry *s_cn_nt = NULL;
    const SymEntry *s_cn_sm = NULL;
    static const char *const coloc_loader_syms[COLOC_NUM_STREAMS] = {
        "_ZZN14InstanceLoaderI2IDI15EntityPrototypetEE14registerLoaderI17AssemblingMachineJEEEbRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE13IfNoPrototypeDpOT0_ENUlRKT_R15MapDeserialiserE_8__invokeI23EntityLoadingParametersEEP6EntitySK_SM_",
        "_ZZN14InstanceLoaderI2IDI15EntityPrototypetEE14registerLoaderI7FurnaceJEEEbRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE13IfNoPrototypeDpOT0_ENUlRKT_R15MapDeserialiserE_8__invokeI23EntityLoadingParametersEEP6EntitySK_SM_",
        "_ZZN14InstanceLoaderI2IDI15EntityPrototypetEE14registerLoaderI3LabJEEEbRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE13IfNoPrototypeDpOT0_ENUlRKT_R15MapDeserialiserE_8__invokeI23EntityLoadingParametersEEP6EntitySK_SM_",
        "_ZZN14InstanceLoaderI2IDI15EntityPrototypetEE14registerLoaderI8InserterJEEEbRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE13IfNoPrototypeDpOT0_ENUlRKT_R15MapDeserialiserE_8__invokeI23EntityLoadingParametersEEP6EntitySK_SM_",
        "_ZZN14InstanceLoaderI2IDI15EntityPrototypetEE14registerLoaderI17AsteroidCollectorJEEEbRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE13IfNoPrototypeDpOT0_ENUlRKT_R15MapDeserialiserE_8__invokeI23EntityLoadingParametersEEP6EntitySK_SM_"
    };
    static const char *const coloc_child_syms[COLOC_NUM_CHILD] = {
        "_ZN9Inventory10resizeDataEt",
        "_ZNK29ElectricEnergySourcePrototype14createInternalER3MapP6EntityP9EquipmentR15MapDeserialiser",
        "_ZN21EnergySourcePrototype12loadInstanceEPKS_R3MapP6EntityP9EquipmentR15MapDeserialiser"
    };

    const SymEntry *s_ln_area = NULL;
    const SymEntry *s_radar_bp = NULL;
    const SymEntry *s_radar_upd = NULL;
    const SymEntry *s_get_chart = NULL;
    const SymEntry *s_chart_req = NULL;
    const SymEntry *s_craft_cur = NULL;
    const SymEntry *s_craft_spd = NULL;
    const SymEntry *s_craft_anim = NULL;
    const SymEntry *s_dyn_belt = NULL;
    const SymEntry *s_dyn_cont = NULL;
    const SymEntry *s_dyn_craft = NULL;
    const SymEntry *s_znwm = NULL;
    const SymEntry *s_ins_loader = NULL;
    const SymEntry *s_ins_create = NULL;
    const SymEntry *s_acol_upd = NULL;
    const SymEntry *s_ac_mtv = NULL;
    const SymEntry *s_ac_harv = NULL;
    const SymEntry *s_ac_settgt = NULL;
    const SymEntry *s_ac_blend = NULL;
    const SymEntry *s_nurbs = NULL, *s_derivative = NULL, *s_weight = NULL;
    const SymEntry *s_ac_lose_focus = NULL;
    const SymEntry *s_ac = NULL;
    const SymEntry *s_ac_add = NULL;
    const SymEntry *s_enl_prep = NULL, *s_enl_cu = NULL, *s_enl_setup = NULL;
    const SymEntry *s_enl_load = NULL, *s_enl_ins = NULL, *s_enl_rem = NULL;
    const SymEntry *s_enl_rnet = NULL, *s_enl_dtor = NULL, *s_enl_bsz = NULL;
    const SymEntry *s_enl_avail = NULL, *s_enl_merge = NULL, *s_enl_aconn = NULL;
    const SymEntry *s_enl_rconn = NULL, *s_enl_save = NULL;
    uint32_t eol_cnt = 0;
    int eol_flag = 0;
    uint64_t eol_hot_lo = 0, eol_hot_hi = 0;
    size_t ins_upd_len = 0;
    uintptr_t ue_chunk_addr = 0;
    size_t ue_chunk_len = 0;
    uintptr_t cm_unit_addr = 0;
    size_t cm_unit_len = 0;
    for (uint32_t i = 0; i < sym_count; i++) {
        const char *name = sym_name_at(sym_table[i].name_off);
        if (!name || sym_ends_with(name, ".cold")) continue;

        if (!s_cbm && strcmp(name, "_ZN22ControlBehaviorManager6updateEj") == 0) {
            s_cbm = &sym_table[i];
        } else if (!s_fin && strcmp(name, "_ZN20MultithreadingOutput6finishEm") == 0) {
            s_fin = &sym_table[i];
        } else if (!s_goocb_cmp && strcmp(name, "_ZN27GenericOnOffControlBehavior17computeOnOffStateE7MapTick") == 0) {
            s_goocb_cmp = &sym_table[i];
        } else if (!s_goocb_thn && strncmp(name, "_ZThn", 5) == 0 &&
                   strstr(name, "_N23InserterControlBehavior") != NULL &&
                   strstr(name, "MultithreadingOutput") != NULL) {
            s_goocb_thn = &sym_table[i];
        } else if (!s_ins_upd && strcmp(name, "_ZN23InserterControlBehavior6updateE7MapTickR20MultithreadingOutput") == 0) {
            s_ins_upd = &sym_table[i];
        } else if (!s_cc_fulf && strcmp(name, "_ZNK16CircuitCondition9fulfilledEPK16CircuitConnector") == 0) {
            s_cc_fulf = &sym_table[i];
        } else if (!s_cc_getval && strcmp(name, "_ZNK16CircuitConnector8getValueE17OptimizedSignalID") == 0) {
            s_cc_getval = &sym_table[i];
        } else if (!s_gd && strcmp(name, "_ZN19ElectricSourceGroup9getDemandEv") == 0) {
            s_gd = &sym_table[i];
        } else if (!s_ud && strcmp(name, "_ZN19ElectricSourceGroup9useDemandEdR31ElectricNetworkStatisticsBuffer") == 0) {
            s_ud = &sym_table[i];
        } else if (!s_up && strcmp(name, "_ZN19ElectricSourceGroup13useProductionEdR31ElectricNetworkStatisticsBuffer") == 0) {
            s_up = &sym_table[i];
        } else if (!s_fm && strcmp(name, "_ZN7FlatMapI13IDWithQualityI2IDI15EntityPrototypetEEfSt4lessIvEE17private_subscriptERKS4_") == 0) {
            s_fm = &sym_table[i];
        } else if (!s_enm_upd && strcmp(name, "_ZN22ElectricNetworkManager6updateEj") == 0) {
            s_enm_upd = &sym_table[i];
        } else if (!s_enl_prep && strcmp(name, "_ZN22ElectricNetworkManager7prepareE7MapTickj") == 0) {
            s_enl_prep = &sym_table[i];
        } else if (!s_enl_cu && strcmp(name, "_ZNK26ElectricNetworkInputValues12computeUsageEv") == 0) {
            s_enl_cu = &sym_table[i];
        } else if (!s_enl_setup && strcmp(name, "_ZN19ElectricSourceGroup14setupPrototypeEv") == 0) {
            s_enl_setup = &sym_table[i];
        } else if (!s_enl_load && strcmp(name, "_ZN22ElectricNetworkManager4loadER15MapDeserialiser") == 0) {
            s_enl_load = &sym_table[i];
        } else if (!s_enl_ins && strcmp(name, "_ZN19ElectricSourceGroup12insertMemberEP20ElectricEnergySourceR6Entity") == 0) {
            s_enl_ins = &sym_table[i];
        } else if (!s_enl_rem && strcmp(name, "_ZN19ElectricSourceGroup12removeMemberEP20ElectricEnergySourceR6EntityPS1_") == 0) {
            s_enl_rem = &sym_table[i];
        } else if (!s_enl_rnet && strcmp(name, "_ZN19ElectricSourceGroup13removeNetworkEP18ElectricSubNetwork") == 0) {
            s_enl_rnet = &sym_table[i];
        } else if (!s_enl_dtor && strcmp(name, "_ZN19ElectricSourceGroupD2Ev") == 0) {
            s_enl_dtor = &sym_table[i];
        } else if (!s_enl_bsz && strcmp(name, "_ZN20ElectricEnergySource13setBufferSizeEd") == 0) {
            s_enl_bsz = &sym_table[i];
        } else if (!s_enl_avail && strcmp(name, "_ZN20ElectricEnergySource18setAvailableEnergyEd") == 0) {
            s_enl_avail = &sym_table[i];
        } else if (!s_enl_merge && strcmp(name, "_ZN15ElectricNetwork7mergeToEPS_") == 0) {
            s_enl_merge = &sym_table[i];
        } else if (!s_enl_aconn && strcmp(name, "_ZN18ElectricSubNetwork13addConnectionEPS_") == 0) {
            s_enl_aconn = &sym_table[i];
        } else if (!s_enl_rconn && strcmp(name, "_ZN18ElectricSubNetwork16removeConnectionEPS_") == 0) {
            s_enl_rconn = &sym_table[i];
        } else if (!s_enl_save && strcmp(name, "_ZNK3Map4saveER13MapSerialiserP16ProgressObserver") == 0) {
            s_enl_save = &sym_table[i];
        } else if (!s_surf_ld && strcmp(name, "_ZN7Surface4loadER15MapDeserialiserPjjP16ProgressObserver") == 0) {
            s_surf_ld = &sym_table[i];
        } else if (!s_surf_up && strcmp(name, "_ZN7Surface6updateEv") == 0) {
            s_surf_up = &sym_table[i];
        } else if (!s_eol && fa_parse_eol_symbol(name, &eol_cnt, &eol_flag, &eol_hot_lo, &eol_hot_hi)) {
            s_eol = &sym_table[i];
        } else if (!s_inv_rs && strcmp(name, "_ZN9Inventory10resizeDataEt") == 0) {
            s_inv_rs = &sym_table[i];
        } else if (!s_sp_upd && strcmp(name, "_ZN13SpacePlatform6updateEv") == 0) {
            s_sp_upd = &sym_table[i];
        } else if (!s_cn_nt && strcmp(name, "_ZN14CircuitNetwork8nextTickE7MapTick") == 0) {
            s_cn_nt = &sym_table[i];
        } else if (!s_cn_sm && strcmp(name, "_ZN13SignalMappingpLERKS_") == 0) {
            s_cn_sm = &sym_table[i];
        } else if (!s_ln_area && strcmp(name, "_ZNK15LogisticNetwork15isInNetworkAreaE11MapPosition") == 0) {
            s_ln_area = &sym_table[i];
        } else if (!s_radar_bp && strcmp(name, "_ZNK5Chart14beingProcessedERK13ChunkPosition") == 0) {
            s_radar_bp = &sym_table[i];
        } else if (!s_get_chart && strcmp(name, "_ZN9ForceData12getChartSafeE12SurfaceIndex") == 0) {
            s_get_chart = &sym_table[i];
        } else if (!s_chart_req && strcmp(name, "_ZN5Chart19requestToChartChunkERK13ChunkPositionNS_8PriorityE") == 0) {
            s_chart_req = &sym_table[i];
        } else if (!s_craft_cur && strcmp(name, "_ZN15CraftingMachine22craftWithCurrentRecipeEv") == 0) {
            s_craft_cur = &sym_table[i];
        } else if (!s_craft_spd && strcmp(name, "_ZNK15CraftingMachine16getCraftingSpeedEv") == 0) {
            s_craft_spd = &sym_table[i];
        } else if (!s_craft_anim && strcmp(name, "_ZN15CraftingMachine20updateAnimationStateEd") == 0) {
            s_craft_anim = &sym_table[i];
        } else if (!s_dyn_belt && strcmp(name, "_ZN24TransportBeltConnectable16getTransportLineEh") == 0) {
            s_dyn_belt = &sym_table[i];
        } else if (!s_dyn_cont && strcmp(name, "_ZN15ContainerEntity12getInventoryEh") == 0) {
            s_dyn_cont = &sym_table[i];
        } else if (!s_dyn_craft && strcmp(name, "_ZN15CraftingMachine12getInventoryEh") == 0) {
            s_dyn_craft = &sym_table[i];
        } else if (!s_znwm && strcmp(name, "_Znwm") == 0) {
            s_znwm = &sym_table[i];
        } else if (!s_ins_loader && strcmp(name, coloc_loader_syms[COLOC_INSERTER]) == 0) {
            s_ins_loader = &sym_table[i];
        } else if (!s_ins_create && strcmp(name, "_ZNK17InserterPrototype14createInternalERK24EntityCreationParameters") == 0) {
            s_ins_create = &sym_table[i];
        } else if (!s_ac && strcmp(name, "_ZN13SpacePlatform25prospectChunksToCollectorER17AsteroidCollector") == 0) {
            s_ac = &sym_table[i];
        } else if (!s_ac_add && strcmp(name, "_ZN17AsteroidCollector19addProspectiveChunkER13AsteroidChunk7MapTick") == 0) {
            s_ac_add = &sym_table[i];
        } else if (!fa_eol_syms.inserter_upd && strcmp(name, "_ZN8Inserter6updateEv") == 0) {
            fa_eol_syms.inserter_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
            ins_upd_len = (size_t)(sym_table[i].end - sym_table[i].start);
        } else if (!fa_eol_syms.crafting_upd && strcmp(name, "_ZN15CraftingMachine6updateEv") == 0) {
            fa_eol_syms.crafting_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.lab_perf && strcmp(name, "_ZN3Lab15performResearchEv") == 0) {
            fa_eol_syms.lab_perf = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.ent_deact && strcmp(name, "_ZN15UpdatableEntity10deactivateER6Entity") == 0) {
            fa_eol_syms.ent_deact = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!ue_chunk_addr && strcmp(name, "_ZN15UpdatableEntity20updatableUpdateChunkER6Entity") == 0) {
            ue_chunk_addr = exe_load_bias + (uintptr_t)sym_table[i].start;
            ue_chunk_len = (size_t)(sym_table[i].end - sym_table[i].start);
        } else if (!cm_unit_addr && strcmp(name, "_ZNK15CraftingMachine13getUnitNumberEv") == 0) {
            cm_unit_addr = exe_load_bias + (uintptr_t)sym_table[i].start;
            cm_unit_len = (size_t)(sym_table[i].end - sym_table[i].start);
        } else if (!fa_eol_syms.asteroid_upd && strcmp(name, "_ZN8Asteroid6updateEv") == 0) {
            fa_eol_syms.asteroid_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.projectile_upd && strcmp(name, "_ZN10Projectile6updateEv") == 0) {
            fa_eol_syms.projectile_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.acoll_upd && strcmp(name, "_ZN17AsteroidCollector6updateEv") == 0) {
            fa_eol_syms.acoll_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
            s_acol_upd = &sym_table[i];
        } else if (!s_ac_mtv && strcmp(name, "_ZN32ProspectiveAsteroidChunkIterator11moveToValidEv") == 0) {
            s_ac_mtv = &sym_table[i];
        } else if (!s_ac_harv && strcmp(name, "_ZNK20AsteroidCollectorArm23canHarvestAsteroidChunkERK22AsteroidChunkPrototype") == 0) {
            s_ac_harv = &sym_table[i];
        } else if (!s_ac_settgt && strcmp(name, "_ZN20AsteroidCollectorArm22setAsteroidChunkTargetEP13AsteroidChunk11MapPosition17SimpleBoundingBox") == 0) {
            s_ac_settgt = &sym_table[i];
        } else if (cfg_ac_nurbs && !strcmp(name, "_ZN27AngularUniformSegmentedLine9fromNURBSERK5NURBSf")) {
            s_nurbs = &sym_table[i];
        } else if (cfg_ac_nurbs && !strcmp(name, "_ZNK5NURBS10derivativeEf")) {
            s_derivative = &sym_table[i];
        } else if (cfg_ac_nurbs && !strcmp(name, "_ZNK5NURBS15calcPointWeightESt4spanIfLm18446744073709551615EEiif")) {
            s_weight = &sym_table[i];
        } else if (!s_ac_blend && strcmp(name, "_ZNK13AUSLBlendData10applyBlendER27AngularUniformSegmentedLine") == 0) {
            s_ac_blend = &sym_table[i];
        } else if (!s_ac_lose_focus && strcmp(name, "_ZN20AsteroidCollectorArm22loseFocusWithoutChecksEv") == 0) {
            s_ac_lose_focus = &sym_table[i];
        } else if (!fa_eol_syms.radar_upd && strcmp(name, "_ZN5Radar6updateEv") == 0) {
            fa_eol_syms.radar_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
            s_radar_upd = &sym_table[i];
        } else if (!fa_eol_syms.mining_upd && strcmp(name, "_ZN11MiningDrill6updateEv") == 0) {
            fa_eol_syms.mining_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.crobot_upd && strcmp(name, "_ZN17ConstructionRobot6updateEv") == 0) {
            fa_eol_syms.crobot_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.roboport_upd && strcmp(name, "_ZN8Roboport6updateEv") == 0) {
            fa_eol_syms.roboport_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.loader_upd && strcmp(name, "_ZN6Loader6updateEv") == 0) {
            fa_eol_syms.loader_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.thruster_upd && strcmp(name, "_ZN8Thruster6updateEv") == 0) {
            fa_eol_syms.thruster_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.silo_upd && strcmp(name, "_ZN10RocketSilo6updateEv") == 0) {
            fa_eol_syms.silo_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.fturret_upd && strcmp(name, "_ZN11FluidTurret6updateEv") == 0) {
            fa_eol_syms.fturret_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.pump_upd && strcmp(name, "_ZN4Pump6updateEv") == 0) {
            fa_eol_syms.pump_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.agritower_upd && strcmp(name, "_ZN17AgriculturalTower6updateEv") == 0) {
            fa_eol_syms.agritower_upd = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.robot_move && strcmp(name, "_ZN26RobotWithLogisticInterface14updateMovementEv") == 0) {
            fa_eol_syms.robot_move = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.lrobot_orders && strcmp(name, "_ZN13LogisticRobot20updateLogisticOrdersEv") == 0) {
            fa_eol_syms.lrobot_orders = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.lrobot_work && strcmp(name, "_ZN13LogisticRobot11processWorkEv") == 0) {
            fa_eol_syms.lrobot_work = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (!fa_eol_syms.robot_charge && strcmp(name, "_ZN26RobotWithLogisticInterface27handleChargingAndStationingEv") == 0) {
            fa_eol_syms.robot_charge = exe_load_bias + (uintptr_t)sym_table[i].start;
        } else if (cfg_coloc_opt > 0) {
            for (int k = 0; k < COLOC_NUM_STREAMS; k++) {
                if (!fa_coloc.loader_valid[k] && strcmp(name, coloc_loader_syms[k]) == 0) {
                    fa_coloc.loader[k].start = exe_load_bias + (uintptr_t)sym_table[i].start;
                    fa_coloc.loader[k].end   = exe_load_bias + (uintptr_t)sym_table[i].end;
                    fa_coloc.loader_valid[k] = 1U;
                    break;
                }
            }
            for (int k = 1; k < COLOC_NUM_CHILD; k++) {
                if (!fa_coloc.child_valid[k] && strcmp(name, coloc_child_syms[k]) == 0) {
                    fa_coloc.child[k].start = exe_load_bias + (uintptr_t)sym_table[i].start;
                    fa_coloc.child[k].end   = exe_load_bias + (uintptr_t)sym_table[i].end;
                    fa_coloc.child_valid[k] = 1U;
                    break;
                }
            }
        }
    }

    if (s_cbm && s_fin) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_cbm->start;
        size_t flen = (size_t)(s_cbm->end - s_cbm->start);
        uintptr_t fin_addr = exe_load_bias + (uintptr_t)s_fin->start;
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
                if (fa_decode_goocb_code((const uint8_t *)gaddr, glen, -d, &fa_cbm) &&
                    (cfg_cb_ins > 0 || cfg_cb_skip > 0) && s_ins_upd && s_cc_fulf && s_cc_getval && fa_cbm_ins_ztv_addr) {
                    uintptr_t thn_addr = exe_load_bias + (uintptr_t)s_goocb_thn->start;
                    uintptr_t upd_addr = exe_load_bias + (uintptr_t)s_ins_upd->start;
                    size_t upd_len = (size_t)(s_ins_upd->end - s_ins_upd->start);
                    uintptr_t fulf_addr = exe_load_bias + (uintptr_t)s_cc_fulf->start;
                    size_t fulf_len = (size_t)(s_cc_fulf->end - s_cc_fulf->start);
                    uintptr_t getval_addr = exe_load_bias + (uintptr_t)s_cc_getval->start;
                    size_t getval_len = (size_t)(s_cc_getval->end - s_cc_getval->start);
                    (void)fa_decode_cb_ins(thn_addr, upd_addr, upd_len,
                                           gaddr, glen,
                                           fulf_addr, fulf_len,
                                           getval_addr, getval_len,
                                           fa_cbm_ins_ztv_addr, fa_cbm_ins_ztv_size,
                                           &fa_cbm);
                }
            }
        }
        if (cfg_cb_skip > 0) {
            uintptr_t gaddr_skip = s_goocb_cmp ? (exe_load_bias + (uintptr_t)s_goocb_cmp->start) : 0;
            fa_discover_cb_skip(gaddr_skip);
        }
    }

    if (s_gd && s_ud && s_fm) {
        uintptr_t gd_addr = exe_load_bias + (uintptr_t)s_gd->start;
        size_t gd_len = (size_t)(s_gd->end - s_gd->start);
        uintptr_t ud_addr = exe_load_bias + (uintptr_t)s_ud->start;
        size_t ud_len = (size_t)(s_ud->end - s_ud->start);
        uintptr_t fm_addr = exe_load_bias + (uintptr_t)s_fm->start;
        if (fa_decode_esg_getdemand((const uint8_t *)gd_addr, gd_len, gd_addr, &fa_en) &&
            fa_decode_esg_usedemand((const uint8_t *)ud_addr, ud_len, ud_addr, fm_addr, &fa_en) &&
            s_up) {
            uintptr_t up_addr = exe_load_bias + (uintptr_t)s_up->start;
            size_t up_len = (size_t)(s_up->end - s_up->start);
            (void)fa_decode_esg_useprod((const uint8_t *)up_addr, up_len, up_addr, fm_addr, &fa_en);
        }
        if (s_enm_upd) {
            uintptr_t enm_addr = exe_load_bias + (uintptr_t)s_enm_upd->start;
            size_t enm_len = (size_t)(s_enm_upd->end - s_enm_upd->start);
            size_t pl = (enm_len >= 64U) ? fa_decode_prologue_len((const uint8_t *)enm_addr, enm_len) : 0U;
            if (enm_len >= 64U && pl >= 14U &&
                !fa_prologue_has_internal_target((const uint8_t *)enm_addr, pl, enm_len)) {
                fa_en.enm_upd_addr  = enm_addr;
                fa_en.enm_upd_len   = enm_len;
                fa_en.enm_upd_valid = 1;
                if ((cfg_en_window > 0 || cfg_en_lazy > 0) && fa_en.gd_valid) {
                    (void)fa_decode_enm_window((const uint8_t *)enm_addr, enm_len,
                                               enm_addr, fa_en.gd_addr, &fa_en);
                }
                if (cfg_en_lazy > 0 && fa_en.gd_valid && fa_en.ud_valid && fa_en.win_valid &&
                    s_enl_prep && s_enl_cu && s_enl_setup && s_enl_rem &&
                    s_enl_load && s_enl_ins && s_enl_rnet && s_enl_dtor &&
                    s_enl_bsz && s_enl_avail && s_enl_merge && s_enl_aconn &&
                    s_enl_rconn && s_enl_save) {
                    uintptr_t prep_a = exe_load_bias + (uintptr_t)s_enl_prep->start;
                    size_t prep_l = (size_t)(s_enl_prep->end - s_enl_prep->start);
                    uintptr_t rem_a = exe_load_bias + (uintptr_t)s_enl_rem->start;
                    size_t rem_l = (size_t)(s_enl_rem->end - s_enl_rem->start);
                    uintptr_t setup_a = exe_load_bias + (uintptr_t)s_enl_setup->start;
                    size_t setup_l = (size_t)(s_enl_setup->end - s_enl_setup->start);
                    uintptr_t cu_a = exe_load_bias + (uintptr_t)s_enl_cu->start;
                    if (fa_decode_en_lazy((const uint8_t *)enm_addr, enm_len, enm_addr,
                                          (const uint8_t *)prep_a, prep_l,
                                          (const uint8_t *)rem_a, rem_l,
                                          (const uint8_t *)setup_a, setup_l, setup_a,
                                          cu_a, &fa_en_lazy)) {
                        int ok = 1;
                        ok &= fa_en_lazy_check_hook(exe_load_bias + (uintptr_t)s_enl_load->start,
                                                    (size_t)(s_enl_load->end - s_enl_load->start), &fa_en_lazy.enm_load);
                        ok &= fa_en_lazy_check_hook(exe_load_bias + (uintptr_t)s_enl_ins->start,
                                                    (size_t)(s_enl_ins->end - s_enl_ins->start), &fa_en_lazy.esg_insert);
                        ok &= fa_en_lazy_check_hook(rem_a, rem_l, &fa_en_lazy.esg_remove);
                        ok &= fa_en_lazy_check_hook(exe_load_bias + (uintptr_t)s_enl_rnet->start,
                                                    (size_t)(s_enl_rnet->end - s_enl_rnet->start), &fa_en_lazy.esg_rem_net);
                        ok &= fa_en_lazy_check_hook(exe_load_bias + (uintptr_t)s_enl_dtor->start,
                                                    (size_t)(s_enl_dtor->end - s_enl_dtor->start), &fa_en_lazy.esg_dtor);
                        ok &= fa_en_lazy_check_hook(exe_load_bias + (uintptr_t)s_enl_bsz->start,
                                                    (size_t)(s_enl_bsz->end - s_enl_bsz->start), &fa_en_lazy.es_set_bsz);
                        ok &= fa_en_lazy_check_hook(exe_load_bias + (uintptr_t)s_enl_avail->start,
                                                    (size_t)(s_enl_avail->end - s_enl_avail->start), &fa_en_lazy.es_set_avail);
                        ok &= fa_en_lazy_check_hook(exe_load_bias + (uintptr_t)s_enl_merge->start,
                                                    (size_t)(s_enl_merge->end - s_enl_merge->start), &fa_en_lazy.enet_merge);
                        ok &= fa_en_lazy_check_hook(exe_load_bias + (uintptr_t)s_enl_aconn->start,
                                                    (size_t)(s_enl_aconn->end - s_enl_aconn->start), &fa_en_lazy.esub_add_conn);
                        ok &= fa_en_lazy_check_hook(exe_load_bias + (uintptr_t)s_enl_rconn->start,
                                                    (size_t)(s_enl_rconn->end - s_enl_rconn->start), &fa_en_lazy.esub_rem_conn);
                        ok &= fa_en_lazy_check_hook(exe_load_bias + (uintptr_t)s_enl_save->start,
                                                    (size_t)(s_enl_save->end - s_enl_save->start), &fa_en_lazy.map_save);
                        if (ok) fa_en_lazy.valid = 1;
                        else fa_en_lazy.fail_step = 9;
                    }
                }
            }
        }
    }

    if (s_surf_ld) {
        fa_surf.load_addr  = exe_load_bias + (uintptr_t)s_surf_ld->start;
        fa_surf.load_len   = (size_t)(s_surf_ld->end - s_surf_ld->start);
        fa_surf.load_valid = (fa_surf.load_len >= 14U);
    }
    if (s_surf_up) {
        fa_surf.update_addr  = exe_load_bias + (uintptr_t)s_surf_up->start;
        fa_surf.update_len   = (size_t)(s_surf_up->end - s_surf_up->start);
        fa_surf.update_valid = (fa_surf.update_len >= 14U);
    }
    if (s_eol) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_eol->start;
        size_t flen = (size_t)(s_eol->end - s_eol->start);
        fa_eol.addr             = addr;
        fa_eol.func_len         = flen;
        fa_eol.list_count       = eol_cnt;
        fa_eol.has_flag         = eol_flag;
        fa_eol.hot_list_mask    = eol_hot_lo;
        fa_eol.hot_list_mask_hi = eol_hot_hi;
        (void)fa_decode_eol_code((const uint8_t *)addr, flen, &fa_eol);
    }
    if (s_inv_rs) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_inv_rs->start;
        size_t flen = (size_t)(s_inv_rs->end - s_inv_rs->start);
        fa_inv.resize_addr = addr;
        fa_inv.resize_len  = flen;
        (void)fa_decode_inv_resize((const uint8_t *)addr, flen, &fa_inv);
    }
    if (s_sp_upd) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_sp_upd->start;
        size_t flen = (size_t)(s_sp_upd->end - s_sp_upd->start);
        (void)fa_decode_sp_chunk_loop((const uint8_t *)addr, flen, addr, &fa_sp);
    }
    if (s_cn_nt && s_cn_sm) {
        uintptr_t nt_addr = exe_load_bias + (uintptr_t)s_cn_nt->start;
        size_t nt_len = (size_t)(s_cn_nt->end - s_cn_nt->start);
        uintptr_t sm_addr = exe_load_bias + (uintptr_t)s_cn_sm->start;
        size_t sm_len = (size_t)(s_cn_sm->end - s_cn_sm->start);
        size_t pl = (sm_len >= 14U) ? fa_decode_prologue_len((const uint8_t *)sm_addr, sm_len) : 0U;
        if (nt_len >= 64U && sm_len >= 17U && pl >= 14U &&
            !fa_prologue_has_internal_target((const uint8_t *)sm_addr, pl, sm_len)) {
            fa_cn.nt_addr = nt_addr;
            fa_cn.nt_len  = nt_len;
            fa_cn.sm_addr = sm_addr;
            fa_cn.sm_len  = sm_len;
            fa_cn.valid   = 1;
        }
    }
    if (s_ln_area) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_ln_area->start;
        size_t flen = (size_t)(s_ln_area->end - s_ln_area->start);
        size_t pl = (flen >= 14U) ? fa_decode_prologue_len((const uint8_t *)addr, flen) : 0U;
        if (flen >= 64U && pl >= 14U &&
            !fa_prologue_has_internal_target((const uint8_t *)addr, pl, flen)) {
            fa_ln.area_addr = addr;
            fa_ln.area_len  = flen;
            fa_ln.valid     = 1;
        }
    }
    if (s_radar_bp) {
        uintptr_t addr = exe_load_bias + (uintptr_t)s_radar_bp->start;
        size_t flen = (size_t)(s_radar_bp->end - s_radar_bp->start);
        (void)fa_decode_chart_being_processed((const uint8_t *)addr, flen, addr, &fa_radar);
    }
    if (cfg_radar_scan > 0 && s_radar_upd && s_get_chart && s_radar_bp && s_chart_req) {
        uintptr_t u_addr = exe_load_bias + (uintptr_t)s_radar_upd->start;
        size_t u_len = (size_t)(s_radar_upd->end - s_radar_upd->start);
        uintptr_t gc_addr = exe_load_bias + (uintptr_t)s_get_chart->start;
        uintptr_t bp_addr = exe_load_bias + (uintptr_t)s_radar_bp->start;
        uintptr_t rq_addr = exe_load_bias + (uintptr_t)s_chart_req->start;
        (void)fa_decode_radar_scan((const uint8_t *)u_addr, u_len, u_addr,
                                   gc_addr, bp_addr, rq_addr, &fa_radar_scan);
    }
    if (s_craft_cur && s_craft_spd && s_craft_anim && fa_craft_ztv_asm && fa_craft_ztv_fur) {
        fa_craft.craft_addr = exe_load_bias + (uintptr_t)s_craft_cur->start;
        fa_craft.craft_len  = (size_t)(s_craft_cur->end - s_craft_cur->start);
        fa_craft.speed_addr = exe_load_bias + (uintptr_t)s_craft_spd->start;
        fa_craft.speed_len  = (size_t)(s_craft_spd->end - s_craft_spd->start);
        fa_craft.anim_addr  = exe_load_bias + (uintptr_t)s_craft_anim->start;
        fa_craft.anim_len   = (size_t)(s_craft_anim->end - s_craft_anim->start);
        fa_craft.vptr_asm   = fa_craft_ztv_asm;
        fa_craft.vptr_fur   = fa_craft_ztv_fur;
        fa_craft.vptr_silo  = fa_craft_ztv_silo;
        (void)fa_craft_decode_binary(&fa_craft);
    }
    memset(&fa_craft_mid, 0, sizeof(fa_craft_mid));
    if (cfg_craft_mid > 0) {
        if (cfg_craft_opt != 0) {
            craft_mid_inactive_reason = 6U;
        } else {
            const SymEntry *s_cm_asm_use  = fa_sym_find_exact("_ZN15CraftingMachine17useRecipeOnSourceEv");
            const SymEntry *s_cm_fur_use  = fa_sym_find_exact("_ZN7Furnace17useRecipeOnSourceEv");
            const SymEntry *s_cm_try_prod = fa_sym_find_exact("_ZN15CraftingMachine20tryToProduceAndEjectERK15RecipePrototype");
            const SymEntry *s_es_extract  = fa_sym_find_exact("_ZN20ElectricEnergySource23extractEnergyAndPolluteEdR5Chunk2IDI15EntityPrototypetEdb");
            const SymEntry *s_chunk_poll  = fa_sym_find_exact("_ZN5Chunk7polluteEd2IDI15EntityPrototypetE");
            const SymEntry *s_cm_upd      = fa_sym_find_exact("_ZN15CraftingMachine6updateEv");
            if (fa_craft.valid && s_cm_upd && s_cm_asm_use && s_cm_fur_use &&
                s_cm_try_prod && s_es_extract && s_chunk_poll && fa_cb_skip.elec_es_vtable) {
                FaCraftMidReadRange rr[8];
                for (int i = 0; i < exe_r_count && i < 8; i++) {
                    rr[i].start = exe_r_start[i];
                    rr[i].end   = exe_r_end[i];
                }
                int bid_ok = fa_build_id_2128(exe_build_id, exe_build_id_valid) != FA_BUILD_UNKNOWN;
                uintptr_t ua = exe_load_bias + (uintptr_t)s_cm_upd->start;
                size_t    ul = (size_t)(s_cm_upd->end - s_cm_upd->start);
                uintptr_t aa = exe_load_bias + (uintptr_t)s_cm_asm_use->start;
                size_t    al = (size_t)(s_cm_asm_use->end - s_cm_asm_use->start);
                uintptr_t fa = exe_load_bias + (uintptr_t)s_cm_fur_use->start;
                size_t    fl = (size_t)(s_cm_fur_use->end - s_cm_fur_use->start);
                uintptr_t ta = exe_load_bias + (uintptr_t)s_cm_try_prod->start;
                size_t    tl = (size_t)(s_cm_try_prod->end - s_cm_try_prod->start);
                uintptr_t ea = exe_load_bias + (uintptr_t)s_es_extract->start;
                size_t    el = (size_t)(s_es_extract->end - s_es_extract->start);
                uintptr_t pa = exe_load_bias + (uintptr_t)s_chunk_poll->start;
                size_t    pl = (size_t)(s_chunk_poll->end - s_chunk_poll->start);
                (void)fa_decode_craft_mid(&fa_craft, bid_ok,
                                          (const uint8_t *)ua, ul, ua,
                                          (const uint8_t *)aa, al, aa,
                                          (const uint8_t *)fa, fl, fa,
                                          (const uint8_t *)ta, tl, ta,
                                          (const uint8_t *)ea, el, ea,
                                          (const uint8_t *)pa, pl, pa,
                                          fa_craft_ztv_asm, fa_craft_ztv_asm_size,
                                          fa_craft_ztv_fur, fa_craft_ztv_fur_size,
                                          fa_cb_skip.elec_es_vtable, fa_elec_es_ztv_size,
                                          fa_recipe_list_obj_addr, fa_recipe_list_obj_size,
                                          rr, exe_r_count < 8 ? exe_r_count : 8,
                                          &fa_craft_mid);
            } else {
                fa_craft_mid.fail_step = 1U;
            }
        }
    }
    fa_dyn.valid = 0U;
    fa_dyn.fail_step = 0U;
    if ((cfg_eol_dyn > 0 || cfg_eol_win > 0) && s_dyn_belt && s_dyn_cont && s_dyn_craft) {
        uintptr_t b_addr = exe_load_bias + (uintptr_t)s_dyn_belt->start;
        size_t    b_len  = (size_t)(s_dyn_belt->end - s_dyn_belt->start);
        uintptr_t c_addr = exe_load_bias + (uintptr_t)s_dyn_cont->start;
        size_t    c_len  = (size_t)(s_dyn_cont->end - s_dyn_cont->start);
        uintptr_t m_addr = exe_load_bias + (uintptr_t)s_dyn_craft->start;
        size_t    m_len  = (size_t)(s_dyn_craft->end - s_dyn_craft->start);
        fa_dyn.belt_fn_addr  = b_addr;
        fa_dyn.belt_fn_len   = b_len;
        fa_dyn.cont_fn_addr  = c_addr;
        fa_dyn.cont_fn_len   = c_len;
        fa_dyn.craft_fn_addr = m_addr;
        fa_dyn.craft_fn_len  = m_len;
        (void)fa_decode_eol_dyn((const uint8_t *)b_addr, b_len,
                                (const uint8_t *)c_addr, c_len,
                                (const uint8_t *)m_addr, m_len,
                                m_addr, &fa_dyn);
    }
    if (cfg_eol_win > 0 && fa_eol_syms.inserter_upd && ins_upd_len > 0U) {
        (void)fa_decode_ins_state((const uint8_t *)fa_eol_syms.inserter_upd, ins_upd_len, &fa_ins_st);
    }
    ins_lab_valid = cfg_ins_lab && fa_ins_lab_verify();
    if (cfg_tl_seek && ins_upd_len == 0x2f66 && fa_build_id_2128(exe_build_id, exe_build_id_valid))
        tl_seek_target = fa_eol_syms.inserter_upd;
    if (cfg_tl_schedule > 0) {
        (void)fa_decode_tl_schedule();
    }
    if (cfg_agt_idle > 0) {
        (void)fa_decode_agt_idle();
    }
    if (cfg_surface_phase > 0) {
        (void)fa_decode_surface_phase();
    }
    if (cfg_ins_motion > 0) {
        if (!fa_ins_st.valid && fa_eol_syms.inserter_upd && ins_upd_len > 0U) {
            (void)fa_decode_ins_state((const uint8_t *)fa_eol_syms.inserter_upd, ins_upd_len, &fa_ins_st);
        }
        const SymEntry *s_move = fa_sym_find_exact("_ZN8Inserter10moveHandToERK18InserterHandTarget");
        const SymEntry *s_tf   = fa_sym_find_exact("_ZN10DropTarget13tryFindTargetER15EntityWithOwnerRK11MapPosition");
        if (fa_ins_st.valid && fa_eol_syms.inserter_upd && ins_upd_len > 0U && s_move && s_tf) {
            uintptr_t mv_addr = exe_load_bias + (uintptr_t)s_move->start;
            size_t    mv_len  = (size_t)(s_move->end - s_move->start);
            uintptr_t tf_addr = exe_load_bias + (uintptr_t)s_tf->start;
            size_t    tf_len  = (size_t)(s_tf->end - s_tf->start);
            FaInsReadRange rr[8];
            for (int i = 0; i < exe_r_count && i < 8; i++) {
                rr[i].start = exe_r_start[i];
                rr[i].end   = exe_r_end[i];
            }
            int bid_ok = fa_build_id_2128(exe_build_id, exe_build_id_valid) != FA_BUILD_UNKNOWN;
            (void)fa_decode_ins_motion((const uint8_t *)fa_eol_syms.inserter_upd, ins_upd_len, fa_eol_syms.inserter_upd,
                                       (const uint8_t *)mv_addr, mv_len, mv_addr,
                                       (const uint8_t *)tf_addr, tf_len, tf_addr,
                                       &fa_ins_st, fa_cb_skip.elec_es_vtable,
                                       rr, exe_r_count, bid_ok, &fa_ins_motion);
        } else {
            fa_ins_motion.fail_step = 99U;
        }
    }
    if (cfg_eol_sort > 0) {
        if (ue_chunk_addr && ue_chunk_len > 0U) {
            (void)fa_decode_entity_pos((const uint8_t *)ue_chunk_addr, ue_chunk_len, &fa_eol_pos);
        }
        if (cm_unit_addr && cm_unit_len > 0U) {
            (void)fa_decode_unit_num_off((const uint8_t *)cm_unit_addr, cm_unit_len, &fa_eol_pos.unit_num_off);
        }
        if (!fa_ins_st.valid && fa_eol_syms.inserter_upd && ins_upd_len > 0U) {
            (void)fa_decode_ins_state((const uint8_t *)fa_eol_syms.inserter_upd, ins_upd_len, &fa_ins_st);
        }
    }
    if (s_znwm && s_ins_loader) {
        uintptr_t znwm_addr = exe_load_bias + (uintptr_t)s_znwm->start;
        uintptr_t ld_addr = exe_load_bias + (uintptr_t)s_ins_loader->start;
        size_t ld_len = (size_t)(s_ins_loader->end - s_ins_loader->start);
        uintptr_t ret_pc = 0;
        uint32_t req_sz = 0;
        if (fa_decode_new_call((const uint8_t *)ld_addr, ld_len, ld_addr, znwm_addr, &ret_pc, &req_sz)) {
            fa_phase.loader_ret_pc = ret_pc;
            fa_phase.req_size      = req_sz;
            fa_phase.valid         = 1;
            if (s_ins_create) {
                uintptr_t cr_addr = exe_load_bias + (uintptr_t)s_ins_create->start;
                size_t cr_len = (size_t)(s_ins_create->end - s_ins_create->start);
                uintptr_t cr_ret = 0;
                uint32_t cr_sz = 0;
                if (fa_decode_new_call((const uint8_t *)cr_addr, cr_len, cr_addr, znwm_addr, &cr_ret, &cr_sz) &&
                    cr_sz == req_sz) {
                    fa_phase.create_ret_pc = cr_ret;
                }
            }
        }
    }
    if (s_ac && s_ac_add) {
        uintptr_t ac_addr = exe_load_bias + (uintptr_t)s_ac->start;
        size_t ac_len = (size_t)(s_ac->end - s_ac->start);
        uintptr_t add_addr = exe_load_bias + (uintptr_t)s_ac_add->start;
        (void)fa_decode_ac_prospect((const uint8_t *)ac_addr, ac_len, ac_addr, add_addr, &fa_ac);
    }
    if (s_nurbs && s_derivative && s_weight && fa_build_id_2128(exe_build_id, exe_build_id_valid) &&
        s_nurbs->end - s_nurbs->start == 0x64b &&
        s_derivative->start == s_nurbs->start + 0x11b0 && s_derivative->end - s_derivative->start == 0x2d5 &&
        s_weight->start == s_nurbs->start + 0x1490 && s_weight->end - s_weight->start == 0x22c)
        ac_nurbs_target = exe_load_bias + (uintptr_t)s_nurbs->start;
    if (cfg_ac_blend && s_ac_settgt && fa_build_id_2128(exe_build_id, exe_build_id_valid) &&
        s_ac_settgt->end - s_ac_settgt->start == 0x4accU)
        ac_blend_target = exe_load_bias + (uintptr_t)s_ac_settgt->start;
    if (cfg_ac_relaxed > 0) {
        memset(&fa_ac_relaxed, 0, sizeof(fa_ac_relaxed));
        if (s_acol_upd && s_ac_mtv && s_ac_harv && s_ac_settgt && s_ac_blend && fa_ac.valid) {
            uintptr_t ua = exe_load_bias + (uintptr_t)s_acol_upd->start;
            size_t    ul = (size_t)(s_acol_upd->end - s_acol_upd->start);
            uintptr_t ma = exe_load_bias + (uintptr_t)s_ac_mtv->start;
            size_t    ml = (size_t)(s_ac_mtv->end - s_ac_mtv->start);
            uintptr_t ha = exe_load_bias + (uintptr_t)s_ac_harv->start;
            size_t    hl = (size_t)(s_ac_harv->end - s_ac_harv->start);
            uintptr_t sa = exe_load_bias + (uintptr_t)s_ac_settgt->start;
            size_t    sl = (size_t)(s_ac_settgt->end - s_ac_settgt->start);
            uintptr_t ba = exe_load_bias + (uintptr_t)s_ac_blend->start;
            size_t    bl = (size_t)(s_ac_blend->end - s_ac_blend->start);
            uintptr_t la = s_ac_lose_focus ? (exe_load_bias + (uintptr_t)s_ac_lose_focus->start) : 0;
            size_t    ll = s_ac_lose_focus ? (size_t)(s_ac_lose_focus->end - s_ac_lose_focus->start) : 0;
            (void)fa_decode_ac_relaxed((const uint8_t *)ua, ul, ua,
                                       (const uint8_t *)ma, ml, ma,
                                       (const uint8_t *)ha, hl, ha,
                                       (const uint8_t *)sa, sl, sa,
                                       (const uint8_t *)ba, bl, ba,
                                       la ? (const uint8_t *)la : NULL, ll, la,
                                       &fa_ac, &fa_ac_relaxed);
        } else {
            fa_ac_relaxed.fail_step = 99U;
        }
    }
    if (cfg_coloc_opt > 0) {
        if (s_ins_loader && !fa_coloc.loader_valid[COLOC_INSERTER]) {
            fa_coloc.loader[COLOC_INSERTER].start = exe_load_bias + (uintptr_t)s_ins_loader->start;
            fa_coloc.loader[COLOC_INSERTER].end   = exe_load_bias + (uintptr_t)s_ins_loader->end;
            fa_coloc.loader_valid[COLOC_INSERTER] = 1U;
        }
        if (s_inv_rs && !fa_coloc.child_valid[0]) {
            fa_coloc.child[0].start = exe_load_bias + (uintptr_t)s_inv_rs->start;
            fa_coloc.child[0].end   = exe_load_bias + (uintptr_t)s_inv_rs->end;
            fa_coloc.child_valid[0] = 1U;
        }
        int any_l = 0, any_c = 0;
        for (int k = 0; k < COLOC_NUM_STREAMS; k++) any_l |= fa_coloc.loader_valid[k];
        for (int k = 0; k < COLOC_NUM_CHILD; k++) any_c |= fa_coloc.child_valid[k];
        fa_coloc.valid = (any_l && any_c);
    }
}

static void fa_discover_format_stats(char *buf, size_t cap) {
    if (cap == 0) return;
    if (!cfg_target_proc ||
        (cfg_cb_opt == 0 && cfg_en_opt == 0 && cfg_en_sparse == 0 && cfg_en_window == 0 && cfg_surf_part == 0 &&
         cfg_repack == 0 && cfg_scout == 0 && cfg_eol_opt == 0 &&
         cfg_sp_opt == 0 && cfg_cn_opt == 0 && cfg_ln_opt == 0 &&
         cfg_ac_opt == 0 && cfg_coloc_opt == 0 && cfg_radar_opt == 0 &&
         cfg_radar_scan == 0 &&
         cfg_phase_opt == 0 && cfg_phase_diag == 0 && cfg_eol_trace == 0 &&
         cfg_eol_dyn == 0 && cfg_eol_win == 0 && cfg_ins_motion == 0 &&
         cfg_ac_relaxed == 0)) {
        buf[0] = '\0';
        return;
    }
    int n = 0;
    if (cfg_cb_opt > 0) {
        if (!fa_cbm.valid) {
            n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] cbm:off");
        } else {
            n += snprintf(buf + n, cap - (size_t)n,
                          "[FA DISCOVER] cbm:beg=0x%x,end=0x%x,tk=0x%x,mt=0x%x/0x%x,atm=0x%x,vt=%u,goocb=%d(0x%x/0x%x)",
                          fa_cbm.begin_off, fa_cbm.end_off, fa_cbm.tick_off,
                          fa_cbm.mt_out_off, fa_cbm.mt_stride, fa_cbm.atomic_off,
                          fa_cbm.vt_idx, fa_cbm.goocb_valid ? fa_cbm.goocb_delta : 0,
                          fa_cbm.goocb_red_off, fa_cbm.goocb_grn_off);
        }
    }
    if ((cfg_en_opt > 0 || cfg_en_sparse > 0) && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "en:gd=%d,ud=%d,up=%d,enm=%d(src=0x%x/0x%x,str=%u,buf=0x%x,lim=0x%x,dr=0x%x,vb=0x%x,dt=0x%x,da=0x%x,eid=0x%x)",
                      fa_en.gd_valid, fa_en.ud_valid, fa_en.up_valid, fa_en.enm_upd_valid,
                      fa_en.sources_beg_off, fa_en.sources_end_off, fa_en.src_stride,
                      fa_en.src_buf_off, fa_en.limit_off, fa_en.drain_off,
                      fa_en.var_buf_off, fa_en.demand_total_off, fa_en.drain_applied_off,
                      fa_en.entity_id_off);
    }
    if (cfg_surf_part > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "surf:ld=%d,up=%d", fa_surf.load_valid, fa_surf.update_valid);
    }
    if ((cfg_repack > 0 || cfg_scout > 0 || cfg_eol_opt > 0) && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "eol:v=%d(N=%u,s=0x%x,c=0x%x) inv:v=%d(vt=%u)",
                      fa_eol.valid, fa_eol.list_count, fa_eol.entry_stride,
                      fa_eol.count_off, fa_inv.valid, fa_inv.nvtable);
    }
    if ((cfg_sp_opt > 0 || cfg_cn_opt > 0 || cfg_ln_opt > 0) && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "sp:v=%d cn:v=%d ln:v=%d",
                      fa_sp.valid, fa_cn.valid, fa_ln.valid);
    }
    if (cfg_ac_opt > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "ac:on=%d(v=%d,mode=%d,flg=0x%x,cb=0x%x,ch=0x%x/0x%x,pos=0x%x,spd=0x%x,pspd=0x%x,ctr=0x%x)",
                      ac_detour_active, fa_ac.valid, cfg_ac_opt,
                      fa_ac.flags_off, fa_ac.cb_off,
                      fa_ac.chunks_beg_off, fa_ac.chunks_end_off,
                      fa_ac.chunk_pos_off, fa_ac.chunk_spd_off,
                      fa_ac.plat_speed_off, fa_ac.center_off);
    }
    if (cfg_coloc_opt > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "coloc:on=%d(mode=%d,mask=0x%x,l=%d%d%d%d%d,c=%d%d%d)",
                      coloc_detour_active, cfg_coloc_opt, fa_coloc.active_mask,
                      fa_coloc.loader_valid[0], fa_coloc.loader_valid[1],
                      fa_coloc.loader_valid[2], fa_coloc.loader_valid[3],
                      fa_coloc.loader_valid[4],
                      fa_coloc.child_valid[0], fa_coloc.child_valid[1],
                      fa_coloc.child_valid[2]);
    }
    if (cfg_radar_opt > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "radar:v=%d(on=%d,mode=%d,len=%zu)",
                      fa_radar.valid, radar_opt_active, cfg_radar_opt, fa_radar.func_len);
    }
    if (cfg_radar_scan > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "rscan:v=%d(on=%d,mode=%d,err=%u)",
                      fa_radar_scan.valid, radar_scan_active, cfg_radar_scan,
                      (unsigned)fa_radar_scan.fail_step);
    }
    if ((cfg_phase_opt > 0 || cfg_phase_diag > 0) && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "phase:v=%d(on=%d,ph=%u,sz=%u,aid=%u,cr=%d)",
                      fa_phase.valid, phase_opt_active, (unsigned)phase_opt_bytes,
                      fa_phase.req_size, (unsigned)phase_inserter_arena,
                      fa_phase.create_ret_pc != 0);
    }
    if (cfg_cb_ins > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "cb_ins:req=%d,v=%d,on=%d",
                      cfg_cb_ins, fa_cbm.ins_valid, cb_ins_active);
    }
    if (cfg_cb_skip > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "cb_skip:req=%d,v=%d,on=%d,inv=%u/%u,err=%d",
                      cfg_cb_skip, fa_cb_skip.valid, cb_skip_active,
                      fa_cb_skip.inval_installed, fa_cb_skip.inval_count,
                      fa_cb_skip.fail_step);
    }
    if (cfg_eol_trace > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "eol_tr:req=%d,on=%d,ld=%d",
                      cfg_eol_trace, eol_trace_active, eol_trace_load_hook_ok);
    }
    if (cfg_eol_dyn > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "dyn:v=%d(on=%d,m=%d,p=%d,err=%u,bl=0x%x/0x%x,tl=0x%x,ci=0x%x,cm=0x%x/0x%x)",
                      fa_dyn.valid, eol_dyn_active, cfg_eol_dyn, cfg_eol_dyn_period,
                      (unsigned)fa_dyn.fail_step, fa_dyn.belt_left_off, fa_dyn.belt_right_off,
                      fa_dyn.belt_tl_off, fa_dyn.cont_inv_off,
                      fa_dyn.craft_src_inv_off, fa_dyn.craft_res_inv_off);
    }
    if (cfg_eol_win > 0) {
        eol_win_format_stats(buf, cap, &n);
    }
    if (cfg_ins_motion > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "insm:req=%d,on=%d(reason=%u,bid=%u,vc=%u,vd=%u,vp=%u,err=%u,perr=%u)",
                      cfg_ins_motion, ins_motion_active,
                      (unsigned)ins_motion_inactive_reason,
                      (unsigned)fa_ins_motion.build_id_ok,
                      (unsigned)fa_ins_motion.valid_common,
                      (unsigned)fa_ins_motion.valid_drop,
                      (unsigned)fa_ins_motion.valid_pickup,
                      (unsigned)fa_ins_motion.fail_step,
                      (unsigned)fa_ins_motion.pickup_fail_step);
    }
    if (cfg_ac_relaxed > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "ac_rel:req=%d,on=%d(reason=%u,v=%d,err=%u,bv=%d,berr=%u)",
                      cfg_ac_relaxed, ac_relaxed_active,
                      (unsigned)ac_relaxed_inactive_reason,
                      (int)fa_ac_relaxed.valid,
                      (unsigned)fa_ac_relaxed.fail_step,
                      (int)fa_ac_relaxed.blend_valid,
                      (unsigned)fa_ac_relaxed.blend_fail_step);
    }
    if (cfg_eol_sort > 0) {
        eol_sort_format_stats(buf, cap, &n);
    }
    if (cfg_en_window > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "en_win:req=%d,v=%d,on=%d(gd=0x%x,nc=0x%x,nets=0x%x,subs=0x%x,grps=0x%x,d=%d,p=0x%x)",
                      cfg_en_window, fa_en.win_valid, en_window_active,
                      fa_en.prio_gd_mask, fa_en.prio_nocall_mask,
                      fa_en.mgr_nets_off, fa_en.net_subs_off, fa_en.sub_grps_beg_off,
                      fa_en.sub_node_delta, fa_en.grp_prio_off);
    }
    if (cfg_craft_opt > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "craft:v=%d(on=%d,mode=%d,err=%u,em0=%d,silo=%d)",
                      fa_craft.valid, craft_opt_active, cfg_craft_opt,
                      (unsigned)fa_craft.fail_step,
                      fa_craft.has_zero_emiss, fa_craft.vptr_silo != 0);
    }
    if (cfg_craft_mid > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "cmid:req=%d,mask=0x%x,on=0x%x(reason=%u,v=%u,err=%u)",
                      cfg_craft_mid, (unsigned)cfg_craft_mid_mask,
                      (unsigned)craft_mid_active_mask,
                      (unsigned)craft_mid_inactive_reason,
                      (unsigned)fa_craft_mid.valid,
                      (unsigned)fa_craft_mid.fail_step);
    }
    if (cfg_tl_schedule > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "tl_sched:req=%d,on=%d(reason=%u,v=%u,bid=%u,err=%u)",
                      cfg_tl_schedule, tl_schedule_active,
                      (unsigned)tl_schedule_inactive_reason,
                      (unsigned)fa_tl_sched.valid,
                      (unsigned)fa_tl_sched.build_id_ok,
                      (unsigned)fa_tl_sched.fail_step);
    }
    if (cfg_agt_idle > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "agt_idle:req=%d,on=%d(reason=%u,v=%u,bid=%u,err=%u)",
                      cfg_agt_idle, agt_idle_active,
                      (unsigned)agt_idle_inactive_reason,
                      (unsigned)fa_agt_idle.valid,
                      (unsigned)fa_agt_idle.build_id_ok,
                      (unsigned)fa_agt_idle.fail_step);
    }
    if (cfg_surface_phase > 0 && (size_t)n < cap) {
        if (n > 0) n += snprintf(buf + n, cap - (size_t)n, " ");
        else n += snprintf(buf + n, cap - (size_t)n, "[FA DISCOVER] ");
        n += snprintf(buf + n, cap - (size_t)n,
                      "sphase:req=%d,on=%d(reason=%u,v=%u,bid=%u,err=%u)",
                      cfg_surface_phase, surface_phase_active,
                      (unsigned)surface_phase_inactive_reason,
                      (unsigned)fa_surface_phase.valid,
                      (unsigned)fa_surface_phase.build_id_ok,
                      (unsigned)fa_surface_phase.fail_step);
    }
    if ((size_t)n < cap - 1U) {
        buf[n++] = '\n';
        buf[n] = '\0';
    }
}
