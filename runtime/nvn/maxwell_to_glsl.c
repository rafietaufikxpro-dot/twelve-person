/*
 * M10.3 / M15: Tegra X1 Maxwell (SM50) SASS -> GLSL 450 Translator
 *
 * Translates NVN Maxwell binary shaders (+0x30 SPH, +0x80 SASS) into GLSL 450
 * for compilation to Vulkan SPIR-V via ssbu_glslang.dll.
 * Supports Maxwell predicates (P[0..7]), forward BRA control flow (_pc),
 * LOP / ISETP / FSETP / KIL / LDC / ISCADD / SHL / F2I, and TEXS 2D & 2D_ARRAY.
 */

#include "maxwell_to_glsl.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
    int    overflow;
} StrBuf;

static void sb_append(StrBuf *sb, const char *fmt, ...) {
    if (sb->overflow) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(sb->buf + sb->len, sb->cap - sb->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sb->cap - sb->len) {
        sb->overflow = 1;
        return;
    }
    sb->len += (size_t)n;
}

static void fmt_r_get(char *out, size_t sz, uint32_t r) {
    if (r == 255) snprintf(out, sz, "0.0");
    else          snprintf(out, sz, "R[%u]", r);
}

static void fmt_r_u32(char *out, size_t sz, uint32_t r) {
    if (r == 255) snprintf(out, sz, "0u");
    else          snprintf(out, sz, "floatBitsToUint(R[%u])", r);
}

static void fmt_pred_cond(char *out, size_t sz, uint32_t pred) {
    if (pred == 7u)       snprintf(out, sz, "true");
    else if (pred == 15u) snprintf(out, sz, "false");
    else if (pred < 7u)   snprintf(out, sz, "P[%u]", pred);
    else                  snprintf(out, sz, "!P[%u]", pred - 8u);
}

static float decode_imm20_f32(uint64_t inst) {
    /* Maxwell 20-bit float immediate: bits 20..38 (19 bits) + sign bit 56 -> top 20 bits of IEEE-754 f32 */
    uint32_t sign = (uint32_t)((inst >> 56) & 1u);
    uint32_t body = (uint32_t)((inst >> 20) & 0x7ffffu);
    uint32_t bits = (sign << 31) | (body << 12);
    float f = 0.0f;
    memcpy(&f, &bits, 4);
    return f;
}

static int32_t decode_imm20_s32(uint64_t inst) {
    /* Maxwell 20-bit signed int immediate: bits 20..38 + sign bit 56 */
    uint32_t sign = (uint32_t)((inst >> 56) & 1u);
    uint32_t body = (uint32_t)((inst >> 20) & 0x7ffffu);
    uint32_t u = (sign ? 0xfff80000u : 0u) | body;
    return (int32_t)u;
}

static const char *cmp_op_str(uint32_t cmp) {
    switch (cmp & 7u) {
        case 1: return "<";
        case 2: return "==";
        case 3: return "<=";
        case 4: return ">";
        case 5: return "!=";
        case 6: return ">=";
        default: return NULL;
    }
}

int maxwell_to_glsl(const void *nvn_shader_data, size_t max_bytes,
                    int stage, char *out_glsl, size_t out_cap) {
    return maxwell_to_glsl_ex(nvn_shader_data, max_bytes, NULL, stage, out_glsl, out_cap);
}

int maxwell_to_glsl_ex(const void *nvn_shader_data, size_t max_bytes,
                       const void *nvn_shader_ctrl, int stage,
                       char *out_glsl, size_t out_cap) {
    if (!nvn_shader_data || max_bytes < 0xA0 || !out_glsl || out_cap < 512)
        return 0;

    const uint8_t *base = (const uint8_t *)nvn_shader_data;
    uint32_t magic = 0;
    memcpy(&magic, base, 4);
    size_t code_off = (magic == 0x12345678u) ? 0x80u : 0x50u;
    if (code_off + 32u > max_bytes) return 0;

    /* Pre-scan to detect forward BRA instructions, maximum branch target, c[1] usage, and nn::font SSBO glyph VS */
    int has_bra = 0;
    int has_ldg128 = 0;
    int has_ssbo_iadd = 0;
    int has_ssbo_stride96 = 0;
    int has_c1 = 0;
    size_t max_bra_target = 0;
    for (size_t off = code_off; off + 32u <= max_bytes && off < code_off + 8192u; off += 32u) {
        uint64_t qs[4];
        memcpy(qs, base + off, 32u);
        int stop = 0;
        for (int k = 1; k <= 3; k++) {
            uint64_t inst = qs[k];
            uint32_t pred = (uint32_t)((inst >> 16) & 0xfu);
            uint32_t op16 = (uint32_t)((inst >> 48) & 0xffffu);
            if (op16 == 0xeed6u) has_ldg128 = 1;
            if (op16 == 0x4c10u && (((inst >> 20) & 0xffu) == 68u)) has_ssbo_iadd = 1;
            if (op16 == 0x3600u && (((inst >> 20) & 0xffu) == 0x60u)) has_ssbo_stride96 = 1;
            if (pred != 0xfu) {
                int uses_cb = ((op16 & 0xff00u) == 0x4900u || (op16 & 0xff00u) == 0x5100u ||
                               (op16 & 0xff00u) == 0x4c00u || (op16 & 0xff00u) == 0x4b00u ||
                               (op16 & 0xff00u) == 0x4800u || (op16 & 0xfff8u) == 0xef90u);
                if (uses_cb) {
                    uint32_t cbs = ((op16 & 0xfff8u) == 0xef90u)
                                   ? (uint32_t)((inst >> 36) & 0x1fu)
                                   : (uint32_t)((inst >> 34) & 0x1fu);
                    if (cbs == 1u) has_c1 = 1;
                }
            }
            if ((op16 & 0xfff0u) == 0xe240u && pred != 15u) {
                int32_t rel = ((int32_t)((inst >> 20) & 0xffffffu) << 8) >> 8;
                size_t cur = off + (size_t)(k * 8);
                if (rel > 0 && cur + 8u + (size_t)rel < max_bytes) {
                    has_bra = 1;
                    size_t tgt = cur + 8u + (size_t)rel;
                    if (tgt > max_bra_target) max_bra_target = tgt;
                }
            }
            if ((op16 & 0xfff0u) == 0xe300u && pred == 7u && (off + (size_t)(k * 8)) >= max_bra_target) {
                stop = 1;
                break;
            }
        }
        if (stop) break;
    }

    /* M15: Fast-path for nn::font::DispStringBuffer instanced SSBO glyph vertex shader (prog=55) */
    if (stage == 0 && has_ldg128 && has_ssbo_iadd) {
        StrBuf sb = { out_glsl, out_cap, 0, 0 };
        sb_append(&sb, "#version 450\n");
        sb_append(&sb, "layout(std140, binding = 0) uniform UBO { vec4 uCB[2048]; };\n");
        sb_append(&sb, "layout(std430, binding = 2) readonly buffer SSBO { uint sData[]; };\n");
        sb_append(&sb, "float cb_load(uint idx) { vec4 q = uCB[idx >> 2]; uint c = idx & 3u; return (c==0u)?q.x:(c==1u)?q.y:(c==2u)?q.z:q.w; }\n");
        sb_append(&sb, "layout(location = 0) in vec4 inAttr0;\n");
        sb_append(&sb, "layout(location = 0) out vec4 outAttr0;\n");
        sb_append(&sb, "layout(location = 1) out vec4 outAttr1;\n");
        sb_append(&sb, "void main() {\n");
        sb_append(&sb, "  uint b = uint(gl_InstanceIndex) * %uu;\n", has_ssbo_stride96 ? 24u : 16u);
        sb_append(&sb, "  float sx = uintBitsToFloat(sData[b + 0u]);\n");
        sb_append(&sb, "  float sy = uintBitsToFloat(sData[b + 1u]);\n");
        sb_append(&sb, "  float px = uintBitsToFloat(sData[b + 2u]);\n");
        sb_append(&sb, "  float py = uintBitsToFloat(sData[b + 3u]);\n");
        sb_append(&sb, "  float u0 = uintBitsToFloat(sData[b + 4u]);\n");
        sb_append(&sb, "  float v0 = uintBitsToFloat(sData[b + 5u]);\n");
        sb_append(&sb, "  float u1 = uintBitsToFloat(sData[b + 6u]);\n");
        sb_append(&sb, "  float v1 = uintBitsToFloat(sData[b + 7u]);\n");
        sb_append(&sb, "  uint c_top = sData[b + 8u];\n");
        sb_append(&sb, "  uint c_bot = sData[b + 9u];\n");
        sb_append(&sb, "  float sheet = float(int(sData[b + 10u]));\n");
        sb_append(&sb, "  float xoff = uintBitsToFloat(sData[b + 12u]);\n");
        sb_append(&sb, "  float x = inAttr0.x * sx + px + xoff;\n");
        sb_append(&sb, "  float y = inAttr0.y * sy + py;\n");
        sb_append(&sb, "  vec4 vPos;\n");
        sb_append(&sb, "  vPos.x = x * cb_load(0u)  + y * cb_load(1u)  + cb_load(3u);\n");
        sb_append(&sb, "  vPos.y = x * cb_load(4u)  + y * cb_load(5u)  + cb_load(7u);\n");
        sb_append(&sb, "  vPos.z = x * cb_load(8u)  + y * cb_load(9u)  + cb_load(11u);\n");
        sb_append(&sb, "  vPos.w = x * cb_load(12u) + y * cb_load(13u) + cb_load(15u);\n");
        sb_append(&sb, "  uint col = (inAttr0.y < 0.0 || inAttr0.y > 0.5) ? c_bot : c_top;\n");
        sb_append(&sb, "  outAttr0 = vec4(float(col & 255u), float((col >> 8u) & 255u), float((col >> 16u) & 255u), float((col >> 24u) & 255u)) / 255.0;\n");
        sb_append(&sb, "  float u = (inAttr0.x > 0.5) ? u1 : u0;\n");
        sb_append(&sb, "  float v = (inAttr0.y > 0.5 || inAttr0.y < 0.0) ? v1 : v0;\n");
        sb_append(&sb, "  outAttr1 = vec4(u, v, abs(sheet), 0.0);\n");
        sb_append(&sb, "  gl_Position = vec4(vPos.x, vPos.y, vPos.z * 0.5 + vPos.w * 0.5, vPos.w);\n");
        sb_append(&sb, "}\n");
        return sb.overflow ? 0 : 1;
    }

    StrBuf sb = { out_glsl, out_cap, 0, 0 };
    sb_append(&sb, "#version 450\n");
    sb_append(&sb, "layout(std140, binding = 0) uniform UBO { vec4 uCB[2048]; };\n");
    int emitted_c1 = 0;
    if (has_c1 && nvn_shader_ctrl) {
        const uint8_t *ctrl = (const uint8_t *)nvn_shader_ctrl;
        uint32_t ctrl_magic = 0, c1_off = 0;
        memcpy(&ctrl_magic, ctrl, 4);
        if (ctrl_magic == 0x98761234u) {
            memcpy(&c1_off, ctrl + 0x700u, 4);
            if (c1_off > 0u && c1_off < 0x100000u) {
                const uint8_t *c1_ptr = base + c1_off;
                float c1v[64];
                memcpy(c1v, c1_ptr, sizeof(c1v));
                sb_append(&sb, "const float uC1[64] = float[64](");
                for (int i = 0; i < 64; i++) {
                    float v = isfinite(c1v[i]) ? c1v[i] : 0.0f;
                    sb_append(&sb, "%sfloat(%.9g)", i > 0 ? ", " : "", (double)v);
                }
                sb_append(&sb, ");\n");
                emitted_c1 = 1;
            }
        }
    }
    if (stage == 0) {
        if (emitted_c1)
            sb_append(&sb, "float cb_load(uint bank, uint idx) { if (bank == 1u) return uC1[idx & 63u]; uint b = (bank >= 3u) ? ((bank - 3u) & 15u) : 0u; uint v = (idx >> 2) & 63u; uint c = idx & 3u; vec4 q = uCB[b * 64u + v]; return (c==0u)?q.x:(c==1u)?q.y:(c==2u)?q.z:q.w; }\n");
        else
            sb_append(&sb, "float cb_load(uint bank, uint idx) { uint b = (bank >= 3u) ? ((bank - 3u) & 15u) : 0u; uint v = (idx >> 2) & 63u; uint c = idx & 3u; vec4 q = uCB[b * 64u + v]; return (c==0u)?q.x:(c==1u)?q.y:(c==2u)?q.z:q.w; }\n");
    } else {
        if (emitted_c1)
            sb_append(&sb, "float cb_load(uint bank, uint idx) { if (bank == 1u) return uC1[idx & 63u]; uint b = (bank >= 3u) ? ((bank - 3u) & 15u) : 0u; uint v = (idx >> 2) & 63u; uint c = idx & 3u; vec4 q = uCB[1024u + b * 64u + v]; return (c==0u)?q.x:(c==1u)?q.y:(c==2u)?q.z:q.w; }\n");
        else
            sb_append(&sb, "float cb_load(uint bank, uint idx) { uint b = (bank >= 3u) ? ((bank - 3u) & 15u) : 0u; uint v = (idx >> 2) & 63u; uint c = idx & 3u; vec4 q = uCB[1024u + b * 64u + v]; return (c==0u)?q.x:(c==1u)?q.y:(c==2u)?q.z:q.w; }\n");
    }

    if (stage == 0) {
        for (int i = 0; i < 8; i++)
            sb_append(&sb, "layout(location = %d) in vec4 inAttr%d;\n", i, i);
        for (int i = 0; i < 8; i++)
            sb_append(&sb, "layout(location = %d) out vec4 outAttr%d;\n", i, i);
    } else {
        for (int i = 0; i < 8; i++)
            sb_append(&sb, "layout(location = %d) in vec4 inAttr%d;\n", i, i);
        sb_append(&sb, "layout(binding = 1) uniform sampler2D uTex;\n");
        sb_append(&sb, "layout(binding = 3) uniform sampler2D uTex1;\n");
        sb_append(&sb, "layout(binding = 4) uniform sampler2D uTex2;\n");
        sb_append(&sb, "layout(binding = 5) uniform sampler2D uTex3;\n");
        sb_append(&sb, "layout(location = 0) out vec4 outColor;\n");
    }

    /* Pre-scan unique TEXS bindless handle offsets (bits 36..48) and sort ascending -> uTex, uTex1..3 */
    uint32_t tex_offs[4] = { 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu };
    int tex_off_cnt = 0;
    if (stage == 1) {
        for (size_t off = code_off; off + 32u <= max_bytes; off += 32u) {
            uint64_t qs[4];
            memcpy(qs, base + off, 32u);
            int stop_scan = 0;
            for (int slot = 0; slot < 3; slot++) {
                uint64_t inst = qs[slot + 1];
                uint32_t op16 = (uint32_t)((inst >> 48) & 0xffffu);
                if (op16 == 0xe300u) { stop_scan = 1; break; }
                if ((op16 & 0xf800u) == 0xd800u) {
                    uint32_t toff = (uint32_t)((inst >> 36) & 0x1fffu);
                    int dup = 0;
                    for (int k = 0; k < tex_off_cnt; k++) if (tex_offs[k] == toff) { dup = 1; break; }
                    if (!dup && tex_off_cnt < 4) tex_offs[tex_off_cnt++] = toff;
                }
            }
            if (stop_scan) break;
        }
        for (int i = 0; i < tex_off_cnt; i++) {
            for (int j = i + 1; j < tex_off_cnt; j++) {
                if (tex_offs[j] < tex_offs[i]) {
                    uint32_t tmp = tex_offs[i]; tex_offs[i] = tex_offs[j]; tex_offs[j] = tmp;
                }
            }
        }
    }

    sb_append(&sb, "void main() {\n");
    sb_append(&sb, "  float R[64];\n");
    sb_append(&sb, "  for (int i = 0; i < 64; i++) R[i] = 0.0;\n");
    sb_append(&sb, "  bool P[8];\n");
    sb_append(&sb, "  for (int i = 0; i < 7; i++) P[i] = false; P[7] = true;\n");
    if (has_bra) sb_append(&sb, "  uint _pc = 0u;\n");
    if (stage == 0) {
        sb_append(&sb, "  vec4 vPos = vec4(0.0, 0.0, 0.0, 1.0);\n");
        for (int i = 0; i < 8; i++)
            sb_append(&sb, "  outAttr%d = vec4(0.0);\n", i);
    }

    int saw_exit = 0;
    int translated = 0;
    int unknown = 0;
    int dump_hex = (getenv("DUMP_UI_GLSL") != NULL);
    uint32_t vpos_written = 0;

    for (size_t off = code_off; off + 32u <= max_bytes && !saw_exit && translated < 1024; off += 32u) {
        uint64_t qs[4];
        memcpy(qs, base + off, 32u);
        for (int k = 1; k <= 3 && !saw_exit; k++) {
            uint64_t inst = qs[k];
            size_t cur_off = off + (size_t)(k * 8);
            uint32_t pred = (uint32_t)((inst >> 16) & 0xfu);
            if (pred == 0xfu) continue; /* @!PT = never */

            uint32_t rd   = (uint32_t)(inst & 0xffu);
            uint32_t ra   = (uint32_t)((inst >> 8) & 0xffu);
            uint32_t rb   = (uint32_t)((inst >> 20) & 0xffu);
            uint32_t rc   = (uint32_t)((inst >> 39) & 0xffu);
            uint32_t op16 = (uint32_t)((inst >> 48) & 0xffffu);

            char sra[32], srb[32], src[32], scb[32], spred[32], guard[96];
            fmt_r_get(sra, sizeof(sra), ra < 64 ? ra : 255);
            fmt_r_get(srb, sizeof(srb), rb < 64 ? rb : 255);
            fmt_r_get(src, sizeof(src), rc < 64 ? rc : 255);
            uint32_t cb_slot = (uint32_t)((inst >> 34) & 0x1fu);
            uint32_t cb_off  = (uint32_t)((inst >> 20) & 0x3fffu) << 2;
            snprintf(scb, sizeof(scb), "cb_load(%uu, %uu)", cb_slot, (cb_off >> 2) & 0x3ffu);
            fmt_pred_cond(spred, sizeof(spred), pred);

            if (has_bra && pred != 7u)
                snprintf(guard, sizeof(guard), "  if (_pc <= %zuu && (%s)) ", cur_off, spred);
            else if (has_bra)
                snprintf(guard, sizeof(guard), "  if (_pc <= %zuu) ", cur_off);
            else if (pred != 7u)
                snprintf(guard, sizeof(guard), "  if (%s) ", spred);
            else
                snprintf(guard, sizeof(guard), "  ");

            /* EXIT (0xe300) */
            if ((op16 & 0xfff0u) == 0xe300u) {
                if (pred == 7u && cur_off >= max_bra_target) {
                    saw_exit = 1;
                    break;
                }
                if (stage == 0)
                    sb_append(&sb, "%s{ gl_Position = vec4(vPos.x, vPos.y, vPos.z * 0.5 + vPos.w * 0.5, vPos.w); return; }\n", guard);
                else
                    sb_append(&sb, "%s{ outColor = vec4(R[0], R[1], R[2], clamp(R[3], 0.0, 1.0)); return; }\n", guard);
                translated++;
                continue;
            }
            /* KIL (0xe330): Fragment discard */
            if ((op16 & 0xfff0u) == 0xe330u) {
                if (stage == 1) sb_append(&sb, "%s{ discard; }\n", guard);
                translated++;
                continue;
            }
            /* BRA (0xe240): forward branch (both unconditional and predicated) */
            if ((op16 & 0xfff0u) == 0xe240u) {
                int32_t rel = ((int32_t)((inst >> 20) & 0xffffffu) << 8) >> 8;
                if (rel > 0 && cur_off + 8u + (size_t)rel < max_bytes) {
                    size_t target = cur_off + 8u + (size_t)rel;
                    sb_append(&sb, "%s{ _pc = %zuu; }\n", guard, target);
                }
                translated++;
                continue;
            }
            /* NOP / SSY / SYNC */
            if ((op16 & 0xff00u) == 0x50b0u || (op16 & 0xfff0u) == 0xe290u ||
                (op16 & 0xfff0u) == 0xf0f0u || inst == 0) {
                continue;
            }
            if (dump_hex && stage == 1 && translated < 45) {
                sb_append(&sb, "  /* %02d: inst=0x%016llx op16=0x%04x rd=%u ra=%u rb=%u rc=%u */\n",
                          translated, (unsigned long long)inst, op16, rd, ra, rb, rc);
            }

            /* MOV_C (0x4c98) / MOV_R (0x5c98) */
            if (op16 == 0x4c98u) {
                if (rd < 64) sb_append(&sb, "%sR[%u] = %s;\n", guard, rd, scb);
                translated++;
                continue;
            }
            if (op16 == 0x5c98u) {
                if (rd < 64) sb_append(&sb, "%sR[%u] = %s;\n", guard, rd, srb);
                translated++;
                continue;
            }
            /* MOV32I (0x0100..0x010f) */
            if ((op16 & 0xfff0u) == 0x0100u) {
                uint32_t imm = (uint32_t)((inst >> 20) & 0xffffffffu);
                float f = 0.0f; memcpy(&f, &imm, 4);
                if (rd < 64) sb_append(&sb, "%sR[%u] = float(%.9g);\n", guard, rd, (double)f);
                translated++;
                continue;
            }

            /* LOP (0x5c40..0x5c47 reg, 0x4c40..0x4c47 cbuf, 0x3840..0x3847 imm20) */
            if ((op16 & 0xfff8u) == 0x5c40u || (op16 & 0xfff8u) == 0x4c40u || (op16 & 0xfff8u) == 0x3840u) {
                char ua[48], ub[48];
                fmt_r_u32(ua, sizeof(ua), ra < 64 ? ra : 255);
                if ((op16 & 0xfff8u) == 0x5c40u)
                    fmt_r_u32(ub, sizeof(ub), rb < 64 ? rb : 255);
                else if ((op16 & 0xfff8u) == 0x4c40u)
                    snprintf(ub, sizeof(ub), "floatBitsToUint(%s)", scb);
                else
                    snprintf(ub, sizeof(ub), "%uu", (uint32_t)decode_imm20_s32(inst));
                uint32_t lop_op  = (uint32_t)((inst >> 41) & 3u);
                uint32_t pred_op = (uint32_t)((inst >> 44) & 3u);
                uint32_t pd      = op16 & 7u;
                char expr[128];
                if (lop_op == 0u)      snprintf(expr, sizeof(expr), "(%s & %s)", ua, ub);
                else if (lop_op == 1u) snprintf(expr, sizeof(expr), "(%s | %s)", ua, ub);
                else if (lop_op == 2u) snprintf(expr, sizeof(expr), "(%s ^ %s)", ua, ub);
                else                   snprintf(expr, sizeof(expr), "%s", ub);
                sb_append(&sb, "%s{ uint _lr = %s;", guard, expr);
                if (rd < 64) sb_append(&sb, " R[%u] = uintBitsToFloat(_lr);", rd);
                if (pd < 7u) {
                    if (pred_op == 0u)      sb_append(&sb, " P[%u] = false;", pd);
                    else if (pred_op == 1u) sb_append(&sb, " P[%u] = true;", pd);
                    else if (pred_op == 2u) sb_append(&sb, " P[%u] = (_lr == 0u);", pd);
                    else                    sb_append(&sb, " P[%u] = (_lr != 0u);", pd);
                }
                sb_append(&sb, " }\n");
                translated++;
                continue;
            }

            /* ISETP (0x5b60..0x5b6f reg, 0x4b60..0x4b6f cbuf, 0x3660..0x366f imm20) */
            if ((op16 & 0xfff0u) == 0x5b60u || (op16 & 0xfff0u) == 0x4b60u || (op16 & 0xfff0u) == 0x3660u) {
                uint32_t cmp = (op16 >> 1) & 7u;
                uint32_t is_signed = op16 & 1u;
                uint32_t pd0 = (rd >> 3) & 7u;
                uint32_t pd1 = rd & 7u;
                const char *op = cmp_op_str(cmp);
                char ua[64], ub[64];
                fmt_r_u32(ua, sizeof(ua), ra < 64 ? ra : 255);
                if ((op16 & 0xfff0u) == 0x5b60u)
                    fmt_r_u32(ub, sizeof(ub), rb < 64 ? rb : 255);
                else if ((op16 & 0xfff0u) == 0x4b60u)
                    snprintf(ub, sizeof(ub), "floatBitsToUint(%s)", scb);
                else
                    snprintf(ub, sizeof(ub), "%uu", (uint32_t)decode_imm20_s32(inst));
                sb_append(&sb, "%s{ bool _pr = ", guard);
                if (!op) sb_append(&sb, "%s", (cmp == 7u) ? "true" : "false");
                else if (is_signed) sb_append(&sb, "(int(%s) %s int(%s))", ua, op, ub);
                else sb_append(&sb, "(%s %s %s)", ua, op, ub);
                sb_append(&sb, ";");
                if (pd0 < 7u) sb_append(&sb, " P[%u] = _pr;", pd0);
                if (pd1 < 7u) sb_append(&sb, " P[%u] = !_pr;", pd1);
                sb_append(&sb, " }\n");
                translated++;
                continue;
            }

            /* FSETP (0x5bb0..0x5bbf reg, 0x4bb0..0x4bbf cbuf, 0x36b0..0x36bf imm20) */
            if ((op16 & 0xfff0u) == 0x5bb0u || (op16 & 0xfff0u) == 0x4bb0u || (op16 & 0xfff0u) == 0x36b0u) {
                uint32_t cmp = op16 & 7u;
                uint32_t pd0 = (rd >> 3) & 7u;
                uint32_t pd1 = rd & 7u;
                const char *op = cmp_op_str(cmp);
                int neg_b = (int)((inst >> 6) & 1u);
                int abs_a = (int)((inst >> 7) & 1u);
                int neg_a = (int)((inst >> 43) & 1u);
                int abs_b = (int)((inst >> 44) & 1u);
                char ta[48], fa[64], tb[48], fb[64];
                if (abs_a) snprintf(ta, sizeof(ta), "abs(%s)", sra);
                else       snprintf(ta, sizeof(ta), "%s", sra);
                if (neg_a) snprintf(fa, sizeof(fa), "-%s", ta);
                else       snprintf(fa, sizeof(fa), "%s", ta);
                if ((op16 & 0xfff0u) == 0x5bb0u) {
                    if (abs_b) snprintf(tb, sizeof(tb), "abs(%s)", srb);
                    else       snprintf(tb, sizeof(tb), "%s", srb);
                    if (neg_b) snprintf(fb, sizeof(fb), "-%s", tb);
                    else       snprintf(fb, sizeof(fb), "%s", tb);
                } else if ((op16 & 0xfff0u) == 0x4bb0u) {
                    if (abs_b) snprintf(tb, sizeof(tb), "abs(%s)", scb);
                    else       snprintf(tb, sizeof(tb), "%s", scb);
                    if (neg_b) snprintf(fb, sizeof(fb), "-%s", tb);
                    else       snprintf(fb, sizeof(fb), "%s", tb);
                } else {
                    float fi = decode_imm20_f32(inst);
                    if (abs_b) fi = fabsf(fi);
                    if (neg_b) fi = -fi;
                    snprintf(fb, sizeof(fb), "float(%.9g)", (double)fi);
                }
                sb_append(&sb, "%s{ bool _pr = ", guard);
                if (!op) sb_append(&sb, "%s", (cmp == 7u) ? "true" : "false");
                else sb_append(&sb, "(%s %s %s)", fa, op, fb);
                sb_append(&sb, ";");
                if (pd0 < 7u) sb_append(&sb, " P[%u] = _pr;", pd0);
                if (pd1 < 7u) sb_append(&sb, " P[%u] = !_pr;", pd1);
                sb_append(&sb, " }\n");
                translated++;
                continue;
            }

            /* F2I (0x5cb0): float (rb) -> int32 stored as bits in R[rd] */
            if (op16 == 0x5cb0u) {
                if (rd < 64) sb_append(&sb, "%sR[%u] = uintBitsToFloat(uint(int(%s)));\n", guard, rd, srb);
                translated++;
                continue;
            }
            /* ISCADD (0x5c18): R[rd] = (R[ra] << sh) + R[rb] (integer) */
            if (op16 == 0x5c18u) {
                char ua[48], ub[48];
                fmt_r_u32(ua, sizeof(ua), ra < 64 ? ra : 255);
                fmt_r_u32(ub, sizeof(ub), rb < 64 ? rb : 255);
                uint32_t sh = (uint32_t)((inst >> 39) & 0x1fu);
                if (rd < 64) sb_append(&sb, "%sR[%u] = uintBitsToFloat((%s << %uu) + %s);\n", guard, rd, ua, sh, ub);
                translated++;
                continue;
            }
            /* SHL_I (0x3848): R[rd] = R[ra] << imm */
            if (op16 == 0x3848u) {
                char ua[48];
                fmt_r_u32(ua, sizeof(ua), ra < 64 ? ra : 255);
                uint32_t sh = (uint32_t)((inst >> 20) & 0x1fu);
                if (rd < 64) sb_append(&sb, "%sR[%u] = uintBitsToFloat(%s << %uu);\n", guard, rd, ua, sh);
                translated++;
                continue;
            }
            /* LDC (0xef90..0xef97): Indexed constant buffer load */
            if ((op16 & 0xfff8u) == 0xef90u) {
                uint32_t sz   = op16 & 7u; /* 4=32bit, 5=64bit */
                uint32_t bank = (uint32_t)((inst >> 36) & 0x1fu);
                int32_t  ioff = (int16_t)((inst >> 20) & 0xffffu);
                char ua[48];
                fmt_r_u32(ua, sizeof(ua), ra < 64 ? ra : 255);
                if (rd < 64) {
                    sb_append(&sb, "%s{ uint _lo = (%s + %uu) >> 2;", guard, ua, (uint32_t)ioff);
                    sb_append(&sb, " R[%u] = cb_load(%uu, _lo);", rd, bank);
                    if (sz == 5u && rd + 1 < 64)
                        sb_append(&sb, " R[%u] = cb_load(%uu, _lo + 1u);", rd + 1, bank);
                    sb_append(&sb, " }\n");
                }
                translated++;
                continue;
            }

            /* ALD (0xefd0..0xefdf): Vertex Attribute Load */
            if ((op16 & 0xfff0u) == 0xefd0u) {
                uint32_t aoff = (uint32_t)((inst >> 20) & 0x3ffu);
                uint32_t attr_idx = (aoff >= 0x80u) ? ((aoff - 0x80u) >> 4) : 0;
                uint32_t comp     = (aoff >> 2) & 3u;
                const char *cname = (comp==0)?"x":(comp==1)?"y":(comp==2)?"z":"w";
                if (rd < 64 && attr_idx < 8) {
                    sb_append(&sb, "%sR[%u] = inAttr%u.%s;\n", guard, rd, attr_idx, cname);
                }
                translated++;
                continue;
            }

            /* AST (0xeff0..0xefff): Vertex Attribute Store (source value is in rd, NOT ra!) */
            if ((op16 & 0xfff0u) == 0xeff0u) {
                uint32_t aoff = (uint32_t)((inst >> 20) & 0x3ffu);
                uint32_t comp = (aoff >> 2) & 3u;
                const char *cname = (comp==0)?"x":(comp==1)?"y":(comp==2)?"z":"w";
                char srd[32];
                fmt_r_get(srd, sizeof(srd), rd < 64 ? rd : 255);
                if (aoff >= 0x70u && aoff < 0x80u) {
                    if (pred == 7u && ra == 255u && !(vpos_written & (1u << comp))) {
                        sb_append(&sb, "%svPos.%s = %s;\n", guard, cname, srd);
                        vpos_written |= (1u << comp);
                    }
                } else if (aoff >= 0x80u && aoff < 0x100u) {
                    uint32_t out_idx = (aoff - 0x80u) >> 4;
                    sb_append(&sb, "%soutAttr%u.%s = %s;\n", guard, out_idx, cname, srd);
                }
                translated++;
                continue;
            }

            /* IPA (0xe000..0xe0ff): Fragment Interpolate */
            if ((op16 & 0xff00u) == 0xe000u) {
                uint32_t aoff = (uint32_t)((inst >> 28) & 0x3ffu);
                uint32_t comp = (aoff >> 2) & 3u;
                const char *cname = (comp==0)?"x":(comp==1)?"y":(comp==2)?"z":"w";
                if (rd < 64) {
                    if (aoff == 0x7cu) {
                        sb_append(&sb, "%sR[%u] = 1.0;\n", guard, rd);
                    } else if (aoff >= 0x80u && aoff < 0x100u) {
                        uint32_t in_idx = (aoff - 0x80u) >> 4;
                        sb_append(&sb, "%sR[%u] = inAttr%u.%s;\n", guard, rd, in_idx, cname);
                    }
                }
                translated++;
                continue;
            }

            /* FFMA_CR (0x4980): Ra * c[..] + Rc
               FFMA_RC (0x5180): Ra * Rc + c[..]
               FFMA_RR (0x5980): Ra * Rb + Rc
               FFMA_I  (0x3280): Ra * imm20 + Rc */
            if ((op16 & 0xff80u) == 0x5180u || (op16 & 0xff80u) == 0x4980u ||
                (op16 & 0xff80u) == 0x5980u || (op16 & 0xfe80u) == 0x3280u) {
                int neg_ab = (int)((inst >> 48) & 1u);
                int neg_c  = (int)((inst >> 49) & 1u);
                int sat    = (int)((inst >> 50) & 1u);
                const char *sab = neg_ab ? "-" : "";
                const char *sc  = neg_c  ? "-" : "+";
                const char *sp  = sat ? "clamp(" : "";
                const char *ss  = sat ? ", 0.0, 1.0)" : "";
                if (rd < 64) {
                    if ((op16 & 0xff80u) == 0x4980u) {
                        sb_append(&sb, "%sR[%u] = %s%s(%s * %s) %s %s%s;\n", guard, rd, sp, sab, sra, scb, sc, src, ss);
                    } else if ((op16 & 0xff80u) == 0x5180u) {
                        sb_append(&sb, "%sR[%u] = %s%s(%s * %s) %s %s%s;\n", guard, rd, sp, sab, sra, src, sc, scb, ss);
                    } else if ((op16 & 0xff80u) == 0x5980u) {
                        sb_append(&sb, "%sR[%u] = %s%s(%s * %s) %s %s%s;\n", guard, rd, sp, sab, sra, srb, sc, src, ss);
                    } else {
                        float fi = decode_imm20_f32(inst);
                        sb_append(&sb, "%sR[%u] = %s%s(%s * float(%.9g)) %s %s%s;\n", guard, rd, sp, sab, sra, (double)fi, sc, src, ss);
                    }
                }
                translated++;
                continue;
            }

            /* FMNMX (0x5c60 reg, 0x4c60 cbuf, 0x3860 imm): min/max */
            if ((op16 & 0xfff8u) == 0x5c60u || (op16 & 0xfff8u) == 0x4c60u || (op16 & 0xfff8u) == 0x3860u) {
                uint32_t ps = (uint32_t)((inst >> 39) & 0xfu);
                const char *fn = (ps == 15u) ? "max" : "min";
                if (rd < 64) {
                    if ((op16 & 0xfff8u) == 0x5c60u)
                        sb_append(&sb, "%sR[%u] = %s(%s, %s);\n", guard, rd, fn, sra, srb);
                    else if ((op16 & 0xfff8u) == 0x4c60u)
                        sb_append(&sb, "%sR[%u] = %s(%s, %s);\n", guard, rd, fn, sra, scb);
                    else {
                        float fi = decode_imm20_f32(inst);
                        sb_append(&sb, "%sR[%u] = %s(%s, float(%.9g));\n", guard, rd, fn, sra, (double)fi);
                    }
                }
                translated++;
                continue;
            }

            /* FMUL_R (0x5c68) / FMUL_C (0x4c68) / FMUL_I (0x3868, imm20 sign at bit 56) */
            if ((op16 & 0xfff8u) == 0x5c68u) {
                int neg = (int)((inst >> 48) & 1u);
                int sat = (int)((inst >> 50) & 1u);
                if (rd < 64) {
                    if (sat) sb_append(&sb, "%sR[%u] = clamp(%s(%s * %s), 0.0, 1.0);\n", guard, rd, neg ? "-" : "", sra, srb);
                    else     sb_append(&sb, "%sR[%u] = %s(%s * %s);\n", guard, rd, neg ? "-" : "", sra, srb);
                }
                translated++;
                continue;
            }
            if ((op16 & 0xfff8u) == 0x4c68u) {
                int neg = (int)((inst >> 48) & 1u);
                int sat = (int)((inst >> 50) & 1u);
                if (rd < 64) {
                    if (sat) sb_append(&sb, "%sR[%u] = clamp(%s(%s * %s), 0.0, 1.0);\n", guard, rd, neg ? "-" : "", sra, scb);
                    else     sb_append(&sb, "%sR[%u] = %s(%s * %s);\n", guard, rd, neg ? "-" : "", sra, scb);
                }
                translated++;
                continue;
            }
            if ((op16 & 0xfef8u) == 0x3868u) {
                float fi = decode_imm20_f32(inst);
                int neg = (int)((inst >> 48) & 1u);
                int sat = (int)((inst >> 50) & 1u);
                if (rd < 64) {
                    if (sat) sb_append(&sb, "%sR[%u] = clamp(%s(%s * float(%.9g)), 0.0, 1.0);\n", guard, rd, neg ? "-" : "", sra, (double)fi);
                    else     sb_append(&sb, "%sR[%u] = %s(%s * float(%.9g));\n", guard, rd, neg ? "-" : "", sra, (double)fi);
                }
                translated++;
                continue;
            }

            /* FADD_R (0x5c58) / FADD_C (0x4c58) / FADD_I (0x3858) */
            if ((op16 & 0xfff8u) == 0x5c58u || (op16 & 0xfff8u) == 0x4c58u || (op16 & 0xfef8u) == 0x3858u) {
                int neg_b = (int)((inst >> 45) & 1u);
                int abs_a = (int)((inst >> 46) & 1u);
                int neg_a = (int)((inst >> 48) & 1u);
                int abs_b = (int)((inst >> 49) & 1u);
                int sat   = (int)((inst >> 50) & 1u);
                char ta[48], fa[64], tb[48], fb[64];
                if (abs_a) snprintf(ta, sizeof(ta), "abs(%s)", sra);
                else       snprintf(ta, sizeof(ta), "%s", sra);
                if (neg_a) snprintf(fa, sizeof(fa), "-%s", ta);
                else       snprintf(fa, sizeof(fa), "%s", ta);
                if ((op16 & 0xfff8u) == 0x5c58u || (op16 & 0xfff8u) == 0x4c58u) {
                    const char *rhs = ((op16 & 0xfff8u) == 0x5c58u) ? srb : scb;
                    if (abs_b) snprintf(tb, sizeof(tb), "abs(%s)", rhs);
                    else       snprintf(tb, sizeof(tb), "%s", rhs);
                    if (neg_b) snprintf(fb, sizeof(fb), "-%s", tb);
                    else       snprintf(fb, sizeof(fb), "%s", tb);
                } else {
                    float fi = decode_imm20_f32(inst);
                    if (abs_b && fi < 0.0f) fi = -fi;
                    if (neg_b) fi = -fi;
                    snprintf(fb, sizeof(fb), "float(%.9g)", (double)fi);
                }
                if (rd < 64) {
                    if (sat) sb_append(&sb, "%sR[%u] = clamp((%s + %s), 0.0, 1.0);\n", guard, rd, fa, fb);
                    else     sb_append(&sb, "%sR[%u] = (%s + %s);\n", guard, rd, fa, fb);
                }
                translated++;
                continue;
            }

            /* FMUL32I (0x1e00..0x1eff) / FADD32I (0x0800..0x08ff) */
            if ((op16 & 0xff00u) == 0x1e00u || (op16 & 0xff00u) == 0x0800u) {
                uint32_t imm = (uint32_t)((inst >> 20) & 0xffffffffu);
                float fi = 0.0f; memcpy(&fi, &imm, 4);
                const char *op = ((op16 & 0xff00u) == 0x1e00u) ? "*" : "+";
                if (rd < 64) sb_append(&sb, "%sR[%u] = %s %s float(%.9g);\n", guard, rd, sra, op, (double)fi);
                translated++;
                continue;
            }

            /* FSET (0x5810..0x58ff reg, 0x4810..0x48ff cbuf, 0x3010..0x31ff imm20, .BF=1) */
            if ((op16 & 0xff10u) == 0x5810u || (op16 & 0xff10u) == 0x4810u || (op16 & 0xfe10u) == 0x3010u) {
                const char *op = cmp_op_str(op16 & 7u);
                int neg_a = (int)((inst >> 43) & 1u);
                int abs_b = (int)((inst >> 44) & 1u);
                int neg_b = (int)((inst >> 53) & 1u);
                int abs_a = (int)((inst >> 54) & 1u);
                char fa[64], fb[64], ta[48], tb[48];
                if (abs_a) snprintf(ta, sizeof(ta), "abs(%s)", sra);
                else       snprintf(ta, sizeof(ta), "%s", sra);
                if (neg_a) snprintf(fa, sizeof(fa), "-%s", ta);
                else       snprintf(fa, sizeof(fa), "%s", ta);
                if ((op16 & 0xff10u) == 0x5810u) {
                    if (abs_b) snprintf(tb, sizeof(tb), "abs(%s)", srb);
                    else       snprintf(tb, sizeof(tb), "%s", srb);
                    if (neg_b) snprintf(fb, sizeof(fb), "-%s", tb);
                    else       snprintf(fb, sizeof(fb), "%s", tb);
                } else if ((op16 & 0xff10u) == 0x4810u) {
                    if (abs_b) snprintf(tb, sizeof(tb), "abs(%s)", scb);
                    else       snprintf(tb, sizeof(tb), "%s", scb);
                    if (neg_b) snprintf(fb, sizeof(fb), "-%s", tb);
                    else       snprintf(fb, sizeof(fb), "%s", tb);
                } else {
                    float fi = decode_imm20_f32(inst);
                    if (abs_b) fi = fabsf(fi);
                    if (neg_b) fi = -fi;
                    snprintf(fb, sizeof(fb), "float(%.9g)", (double)fi);
                }
                if (rd < 64) {
                    if (op) sb_append(&sb, "%sR[%u] = ((%s %s %s) ? 1.0 : 0.0);\n", guard, rd, fa, op, fb);
                    else    sb_append(&sb, "%sR[%u] = %s;\n", guard, rd, ((op16 & 7u) == 7u) ? "1.0" : "0.0");
                }
                translated++;
                continue;
            }

            /* F2F (0x5c90): float -> float move/round/abs/neg/sat (ONLY clamp when .SAT bit 50 is set!) */
            if ((op16 & 0xfff8u) == 0x5c90u) {
                int neg_b    = (int)((inst >> 45) & 1u);
                int abs_b    = (int)((inst >> 49) & 1u);
                int sat      = (int)((inst >> 50) & 1u);
                int pass_int = (int)((inst >> 42) & 1u);
                uint32_t rnd = (uint32_t)((inst >> 39) & 3u);
                char tb[64], fb[80], rb_expr[96];
                if (abs_b) snprintf(tb, sizeof(tb), "abs(%s)", srb);
                else       snprintf(tb, sizeof(tb), "%s", srb);
                if (neg_b) snprintf(fb, sizeof(fb), "-%s", tb);
                else       snprintf(fb, sizeof(fb), "%s", tb);
                if (pass_int) {
                    const char *rfn = (rnd == 1u) ? "floor" : (rnd == 2u) ? "ceil" : (rnd == 3u) ? "trunc" : "roundEven";
                    snprintf(rb_expr, sizeof(rb_expr), "%s(%s)", rfn, fb);
                } else {
                    snprintf(rb_expr, sizeof(rb_expr), "%s", fb);
                }
                if (rd < 64) {
                    if (sat) sb_append(&sb, "%sR[%u] = clamp(%s, 0.0, 1.0);\n", guard, rd, rb_expr);
                    else     sb_append(&sb, "%sR[%u] = %s;\n", guard, rd, rb_expr);
                }
                translated++;
                continue;
            }

            /* MUFU (0x5080): COS=0, SIN=1, EX2=2, LG2=3, RCP=4, RSQ=5, SQRT=8 */
            if ((op16 & 0xfff8u) == 0x5080u) {
                uint32_t mufu_op = (uint32_t)((inst >> 20) & 0xfu);
                int abs_a = (int)((inst >> 46) & 1u);
                int neg_a = (int)((inst >> 48) & 1u);
                int sat   = (int)((inst >> 50) & 1u);
                char ta[48], xa[64], expr[128];
                if (abs_a) snprintf(ta, sizeof(ta), "abs(%s)", sra);
                else       snprintf(ta, sizeof(ta), "%s", sra);
                if (neg_a) snprintf(xa, sizeof(xa), "-(%s)", ta);
                else       snprintf(xa, sizeof(xa), "%s", ta);
                if (mufu_op == 0u)      snprintf(expr, sizeof(expr), "cos(%s)", xa);
                else if (mufu_op == 1u) snprintf(expr, sizeof(expr), "sin(%s)", xa);
                else if (mufu_op == 2u) snprintf(expr, sizeof(expr), "exp2(%s)", xa);
                else if (mufu_op == 3u) snprintf(expr, sizeof(expr), "log2(max(%s, 1e-30))", xa);
                else if (mufu_op == 4u) snprintf(expr, sizeof(expr), "((%s >= 0.0) ? (1.0 / max(%s, 1e-6)) : (-1.0 / max(-(%s), 1e-6)))", xa, xa, xa);
                else if (mufu_op == 5u) snprintf(expr, sizeof(expr), "inversesqrt(max(%s, 1e-6))", xa);
                else if (mufu_op == 8u) snprintf(expr, sizeof(expr), "sqrt(max(%s, 0.0))", xa);
                else                    snprintf(expr, sizeof(expr), "%s", xa);
                if (rd < 64) {
                    if (sat) sb_append(&sb, "%sR[%u] = clamp(%s, 0.0, 1.0);\n", guard, rd, expr);
                    else     sb_append(&sb, "%sR[%u] = %s;\n", guard, rd, expr);
                }
                translated++;
                continue;
            }

            /* TEXS (0xd800..0xdfff): Sample 2D / 2D_ARRAY Texture with Maxwell write-mask */
            if ((op16 & 0xf800u) == 0xd800u) {
                if (stage == 1 && rd < 64) {
                    uint32_t rd2 = (uint32_t)((inst >> 28) & 0xffu);
                    uint32_t swz = (uint32_t)((inst >> 50) & 0x7u);
                    uint32_t tex_tgt = (uint32_t)((inst >> 53) & 0x3fu);
                    char su[32];
                    if (tex_tgt >= 4u && tex_tgt <= 7u && ra + 1 < 64) /* 2D_ARRAY: R[ra]=layer, R[ra+1]=u, R[rb]=v */
                        fmt_r_get(su, sizeof(su), ra + 1);
                    else
                        snprintf(su, sizeof(su), "%s", sra);
                    uint32_t toff = (uint32_t)((inst >> 36) & 0x1fffu);
                    int tslot = 0;
                    for (int k = 0; k < tex_off_cnt; k++) {
                        if (tex_offs[k] == toff) { tslot = k; break; }
                    }
                    static const char *const k_tex_names[4] = { "uTex", "uTex1", "uTex2", "uTex3" };
                    sb_append(&sb, "%s{ /* tgt=0x%x tslot=%d */ vec4 _t = texture(%s, vec2(%s, %s)); ",
                              guard, tex_tgt, tslot, k_tex_names[tslot & 3], su, srb);
                    if (rd2 >= 64u) {
                        static const char *const k_c1[4] = { "x", "y", "z", "w" };
                        if (swz < 4u) {
                            sb_append(&sb, "R[%u]=_t.%s; }\n", rd, k_c1[swz]);
                        } else {
                            static const char *const k_c2a[4] = { "x", "x", "y", "z" };
                            static const char *const k_c2b[4] = { "y", "w", "w", "w" };
                            sb_append(&sb, "R[%u]=_t.%s; ", rd, k_c2a[swz - 4u]);
                            if (rd + 1 < 64) sb_append(&sb, "R[%u]=_t.%s; ", rd + 1, k_c2b[swz - 4u]);
                            sb_append(&sb, "}\n");
                        }
                    } else {
                        if (swz == 0u) {
                            sb_append(&sb, "R[%u]=_t.x; ", rd);
                            if (rd + 1 < 64) sb_append(&sb, "R[%u]=_t.y; ", rd + 1);
                            sb_append(&sb, "R[%u]=_t.z; }\n", rd2);
                        } else if (swz == 1u) {
                            sb_append(&sb, "R[%u]=_t.x; ", rd);
                            if (rd + 1 < 64) sb_append(&sb, "R[%u]=_t.y; ", rd + 1);
                            sb_append(&sb, "R[%u]=_t.w; }\n", rd2);
                        } else if (swz == 2u) {
                            sb_append(&sb, "R[%u]=_t.x; ", rd);
                            if (rd + 1 < 64) sb_append(&sb, "R[%u]=_t.z; ", rd + 1);
                            sb_append(&sb, "R[%u]=_t.w; }\n", rd2);
                        } else if (swz == 3u) {
                            sb_append(&sb, "R[%u]=_t.y; ", rd);
                            if (rd + 1 < 64) sb_append(&sb, "R[%u]=_t.z; ", rd + 1);
                            sb_append(&sb, "R[%u]=_t.w; }\n", rd2);
                        } else {
                            sb_append(&sb, "R[%u]=_t.x; ", rd);
                            if (rd + 1 < 64) sb_append(&sb, "R[%u]=_t.y; ", rd + 1);
                            sb_append(&sb, "R[%u]=_t.z; ", rd2);
                            if (rd2 + 1 < 64) sb_append(&sb, "R[%u]=_t.w; ", rd2 + 1);
                            sb_append(&sb, "}\n");
                        }
                    }
                }
                translated++;
                continue;
            }

            sb_append(&sb, "  // unk op16=0x%04x pred=%u rd=%u ra=%u rb=%u rc=%u inst=0x%016llx\n",
                      op16, pred, rd, ra, rb, rc, (unsigned long long)inst);
            unknown++;
        }
    }

    if (stage == 0) {
        sb_append(&sb, "  gl_Position = vec4(vPos.x, vPos.y, vPos.z * 0.5 + vPos.w * 0.5, vPos.w);\n");
    } else {
        sb_append(&sb, "  outColor = vec4(R[0], R[1], R[2], clamp(R[3], 0.0, 1.0));\n");
    }
    sb_append(&sb, "}\n");

    if (sb.overflow || !saw_exit || translated == 0 || unknown > translated)
        return 0;

    return 1;
}
