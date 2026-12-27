#include "astc_decode.h"
#include <string.h>

static uint32_t get_bits(const uint8_t *b, int bit, int len) {
    uint32_t val = 0;
    for (int i = 0; i < len; i++) {
        int pos = bit + i;
        if ((unsigned)pos < 128u) {
            if ((b[pos >> 3] >> (pos & 7)) & 1u) val |= (1u << i);
        }
    }
    return val;
}

static uint32_t get_bits_rev(const uint8_t *b, int bit_from_msb, int len) {
    uint32_t val = 0;
    for (int i = 0; i < len; i++) {
        int pos = 127 - (bit_from_msb + i);
        if ((unsigned)pos < 128u) {
            if ((b[pos >> 3] >> (pos & 7)) & 1u) val |= (1u << i);
        }
    }
    return val;
}

typedef struct {
    int max_val;
    int trits;
    int quints;
    int bits;
} IseMode;

static const IseMode g_ise_modes[] = {
    {   1, 0, 0, 1 }, {   2, 1, 0, 0 }, {   3, 0, 0, 2 }, {   4, 0, 1, 0 },
    {   5, 1, 0, 1 }, {   7, 0, 0, 3 }, {   9, 0, 1, 1 }, {  11, 1, 0, 2 },
    {  15, 0, 0, 4 }, {  19, 0, 1, 2 }, {  23, 1, 0, 3 }, {  31, 0, 0, 5 },
    {  39, 0, 1, 3 }, {  47, 1, 0, 4 }, {  63, 0, 0, 6 }, {  79, 0, 1, 4 },
    {  95, 1, 0, 5 }, { 127, 0, 0, 7 }, { 159, 0, 1, 5 }, { 191, 1, 0, 6 },
    { 255, 0, 0, 8 }
};

static int ise_bit_count(int n, const IseMode *m) {
    int bits = n * m->bits;
    if (m->trits)  bits += (n * 8 + 4) / 5;
    if (m->quints) bits += (n * 7 + 2) / 3;
    return bits;
}

static void decode_5_trits(uint32_t T, int out[5]) {
    uint32_t c_val;
    int t4, t3, t2, t1, t0;
    if (((T >> 2) & 7u) == 7u) {
        c_val = (((T >> 5) & 7u) << 2) | (T & 3u);
        t4 = 2; t3 = 2;
    } else {
        c_val = T & 0x1Fu;
        uint32_t t65 = (T >> 5) & 3u;
        if (t65 == 3u) { t4 = 2; t3 = (int)((T >> 7) & 1u); }
        else           { t4 = (int)((T >> 7) & 1u); t3 = (int)t65; }
    }
    uint32_t c10 = c_val & 3u;
    uint32_t c32 = (c_val >> 2) & 3u;
    uint32_t c4  = (c_val >> 4) & 1u;
    if (c10 == 3u) {
        uint32_t c3 = (c_val >> 3) & 1u, c2 = (c_val >> 2) & 1u;
        t2 = 2; t1 = (int)c4; t0 = (int)((c3 << 1) | (c2 & (c3 ^ 1u)));
    } else if (c32 == 3u) {
        t2 = 2; t1 = 2; t0 = (int)c10;
    } else {
        uint32_t c1 = (c_val >> 1) & 1u, c0 = c_val & 1u;
        t2 = (int)c4; t1 = (int)c32; t0 = (int)((c1 << 1) | (c0 & (c1 ^ 1u)));
    }
    out[0] = t0; out[1] = t1; out[2] = t2; out[3] = t3; out[4] = t4;
}

static void decode_3_quints(uint32_t Q, int out[3]) {
    uint32_t q21 = (Q >> 1) & 3u;
    uint32_t q65 = (Q >> 5) & 3u;
    uint32_t c;
    int q0, q1, q2;
    if (q21 == 3u && q65 == 0u) {
        uint32_t b0 = Q & 1u, b3 = (Q >> 3) & 1u, b4 = (Q >> 4) & 1u;
        q2 = (int)(b0 | ((b4 & (b0 ^ 1u)) << 1) | ((b3 & (b0 ^ 1u)) << 2));
        q1 = 4; q0 = 4;
    } else {
        if (q21 == 3u) {
            q2 = 4;
            c = ((Q >> 3) & 3u) | (((~q65) & 3u) << 2) | ((Q & 1u) << 4);
        } else {
            q2 = (int)q65;
            c = Q & 0x1Fu;
        }
        if ((c & 7u) == 5u) {
            q1 = 4; q0 = (int)(c >> 3);
        } else {
            q1 = (int)(c >> 3); q0 = (int)(c & 7u);
        }
    }
    out[0] = q0; out[1] = q1; out[2] = q2;
}

typedef uint32_t (*BitReaderFn)(const uint8_t *, int, int);

static void decode_ise(const uint8_t *blk, int start_bit, int n, const IseMode *mode,
                       BitReaderFn reader, int *out_tq, int *out_m) {
    int p = start_bit;
    int b = mode->bits;
    if (mode->trits) {
        for (int i = 0; i < n; i += 5) {
            int rem = (n - i < 5) ? (n - i) : 5;
            uint32_t T = 0;
            uint32_t m[5] = {0};
            m[0] = reader(blk, p, b); p += b;
            T |= reader(blk, p, 2); p += 2;
            if (rem > 1) { m[1] = reader(blk, p, b); p += b; T |= reader(blk, p, 2) << 2; p += 2; }
            if (rem > 2) { m[2] = reader(blk, p, b); p += b; T |= reader(blk, p, 1) << 4; p += 1; }
            if (rem > 3) { m[3] = reader(blk, p, b); p += b; T |= reader(blk, p, 2) << 5; p += 2; }
            if (rem > 4) { m[4] = reader(blk, p, b); p += b; T |= reader(blk, p, 1) << 7; p += 1; }
            int t[5];
            decode_5_trits(T, t);
            for (int k = 0; k < rem; k++) { out_tq[i + k] = t[k]; out_m[i + k] = (int)m[k]; }
        }
    } else if (mode->quints) {
        for (int i = 0; i < n; i += 3) {
            int rem = (n - i < 3) ? (n - i) : 3;
            uint32_t Q = 0;
            uint32_t m[3] = {0};
            m[0] = reader(blk, p, b); p += b;
            Q |= reader(blk, p, 3); p += 3;
            if (rem > 1) { m[1] = reader(blk, p, b); p += b; Q |= reader(blk, p, 2) << 3; p += 2; }
            if (rem > 2) { m[2] = reader(blk, p, b); p += b; Q |= reader(blk, p, 2) << 5; p += 2; }
            int q[3];
            decode_3_quints(Q, q);
            for (int k = 0; k < rem; k++) { out_tq[i + k] = q[k]; out_m[i + k] = (int)m[k]; }
        }
    } else {
        for (int i = 0; i < n; i++) {
            out_tq[i] = 0;
            out_m[i] = (int)reader(blk, p, b);
            p += b;
        }
    }
}

static int unquantize_weight(int tq, int m, const IseMode *mode) {
    int t = 0;
    if (!mode->trits && !mode->quints) {
        int b = mode->bits;
        if      (b == 1) t = m ? 63 : 0;
        else if (b == 2) t = (m << 4) | (m << 2) | m;
        else if (b == 3) t = (m << 3) | m;
        else if (b == 4) t = (m << 2) | (m >> 2);
        else             t = (m << 1) | (m >> 4);
    } else if (mode->trits) {
        if (mode->bits == 0) {
            t = tq * 32;
        } else {
            int A = (m & 1) ? 0x7F : 0;
            int C = (mode->bits == 1) ? 50 : (mode->bits == 2) ? 23 : 11;
            int B = 0;
            if (mode->bits == 2) {
                int b1 = (m >> 1) & 1;
                B = b1 ? 0x45 : 0;
            } else if (mode->bits == 3) {
                int cb = (m >> 1) & 3;
                B = (cb << 5) | cb;
            }
            int tmp = (tq * C + B) ^ A;
            t = (A & 0x20) | (tmp >> 2);
        }
    } else {
        if (mode->bits == 0) {
            t = tq * 16;
        } else {
            int A = (m & 1) ? 0x7F : 0;
            int C = (mode->bits == 1) ? 28 : 13;
            int B = 0;
            if (mode->bits == 2) {
                int b1 = (m >> 1) & 1;
                B = b1 ? 0x42 : 0;
            }
            int tmp = (tq * C + B) ^ A;
            t = (A & 0x20) | (tmp >> 2);
        }
    }
    if (t > 32) t += 1;
    return t;
}

static int unquantize_color(int tq, int m, const IseMode *mode) {
    if (!mode->trits && !mode->quints) {
        int b = mode->bits;
        if      (b == 1) return m ? 255 : 0;
        else if (b == 2) return m * 85;
        else if (b == 3) return (m << 5) | (m << 2) | (m >> 1);
        else if (b == 4) return (m << 4) | m;
        else if (b == 5) return (m << 3) | (m >> 2);
        else if (b == 6) return (m << 2) | (m >> 4);
        else if (b == 7) return (m << 1) | (m >> 6);
        else             return m & 0xFF;
    }
    int b = mode->bits;
    int A = (m & 1) ? 0x1FF : 0;
    int up = m >> 1;
    int B = 0, C = 0;
    if (mode->trits) {
        if      (b == 0) { return tq == 0 ? 0 : (tq == 1 ? 128 : 255); }
        else if (b == 1) { C = 204; B = 0; }
        else if (b == 2) { C = 93;  B = (up & 1) ? 0x116 : 0; }
        else if (b == 3) { C = 44;  B = (up << 7) | (up << 2); }
        else if (b == 4) { C = 22;  B = (up << 6) | up; }
        else if (b == 5) { C = 11;  B = (up << 5) | (up >> 2); }
        else             { C = 5;   B = (up << 4) | (up >> 4); }
    } else {
        if      (b == 0) { return tq * 64 > 255 ? 255 : tq * 64; }
        else if (b == 1) { C = 113; B = 0; }
        else if (b == 2) { C = 54;  B = (up & 1) ? 0x10C : 0; }
        else if (b == 3) { C = 26;  B = (up << 7) | (up << 1); }
        else if (b == 4) { C = 13;  B = (up << 6) | (up >> 1); }
        else             { C = 6;   B = (up << 5) | (up >> 3); }
    }
    int tmp = (tq * C + B) ^ A;
    return (A & 0x80) | (tmp >> 2);
}

static uint32_t hash52(uint32_t p) {
    p ^= p >> 15;
    p -= p << 17;
    p += p << 7;
    p += p << 4;
    p ^= p >> 5;
    p += p << 16;
    p ^= p >> 7;
    p ^= p >> 3;
    p ^= p << 6;
    p ^= p >> 17;
    return p;
}

static int select_partition(int seed, int x, int y, int part_cnt, int small_blk) {
    if (small_blk) { x <<= 1; y <<= 1; }
    seed += (part_cnt - 1) * 1024;
    uint32_t rnum = hash52((uint32_t)seed);
    uint32_t s1 = rnum & 0xFu, s2 = (rnum >> 4) & 0xFu;
    uint32_t s3 = (rnum >> 8) & 0xFu, s4 = (rnum >> 12) & 0xFu;
    uint32_t s5 = (rnum >> 16) & 0xFu, s6 = (rnum >> 20) & 0xFu;
    uint32_t s7 = (rnum >> 24) & 0xFu, s8 = (rnum >> 28) & 0xFu;
    s1 *= s1; s2 *= s2; s3 *= s3; s4 *= s4;
    s5 *= s5; s6 *= s6; s7 *= s7; s8 *= s8;
    int sh1, sh2;
    if (seed & 1) {
        sh1 = (seed & 2) ? 4 : 5;
        sh2 = (part_cnt == 3) ? 6 : 5;
    } else {
        sh1 = (part_cnt == 3) ? 6 : 5;
        sh2 = (seed & 2) ? 4 : 5;
    }
    s1 >>= sh1; s2 >>= sh2; s3 >>= sh1; s4 >>= sh2;
    s5 >>= sh1; s6 >>= sh2; s7 >>= sh1; s8 >>= sh2;
    uint32_t a = (s1 * (uint32_t)x + s2 * (uint32_t)y + (rnum >> 14)) & 0x3Fu;
    uint32_t b = (s3 * (uint32_t)x + s4 * (uint32_t)y + (rnum >> 10)) & 0x3Fu;
    uint32_t c = (s5 * (uint32_t)x + s6 * (uint32_t)y + (rnum >>  6)) & 0x3Fu;
    uint32_t d = (s7 * (uint32_t)x + s8 * (uint32_t)y + (rnum >>  2)) & 0x3Fu;
    if (part_cnt < 4) d = 0;
    if (part_cnt < 3) c = 0;
    if (a >= b && a >= c && a >= d) return 0;
    if (b >= c && b >= d) return 1;
    if (c >= d) return 2;
    return 3;
}

static int clamp_u8(int v) { return (v < 0) ? 0 : (v > 255) ? 255 : v; }

static void bit_transfer_signed(int *a, int *b) {
    *b = (*b >> 1) | (*a & 0x80);
    *a = (*a >> 1) & 0x3F;
    if (*a & 0x20) *a -= 0x40;
}

static void blue_contract(int r, int g, int b, int a, int out[4]) {
    out[0] = (r + b) >> 1;
    out[1] = (g + b) >> 1;
    out[2] = b;
    out[3] = a;
}

static void decode_cem_endpoints(int cem, const int *v, int c0[4], int c1[4]) {
    int a0[4] = {0, 0, 0, 255}, a1[4] = {255, 255, 255, 255};
    switch (cem) {
        case 0: /* LDR Lum Direct */
            a0[0] = a0[1] = a0[2] = v[0];
            a1[0] = a1[1] = a1[2] = v[1];
            break;
        case 1: { /* LDR Lum Base+Offset */
            int l0 = (v[0] >> 2) | (v[1] & 0xC0);
            int l1 = clamp_u8(l0 + (v[1] & 0x3F));
            a0[0] = a0[1] = a0[2] = l0;
            a1[0] = a1[1] = a1[2] = l1;
            break;
        }
        case 4: /* LDR Lum+Alpha Direct */
            a0[0] = a0[1] = a0[2] = v[0]; a0[3] = v[2];
            a1[0] = a1[1] = a1[2] = v[1]; a1[3] = v[3];
            break;
        case 5: { /* LDR Lum+Alpha Base+Offset */
            int v0 = v[0], v1 = v[1], v2 = v[2], v3 = v[3];
            bit_transfer_signed(&v1, &v0);
            bit_transfer_signed(&v3, &v2);
            a0[0] = a0[1] = a0[2] = clamp_u8(v0);      a0[3] = clamp_u8(v2);
            a1[0] = a1[1] = a1[2] = clamp_u8(v0 + v1); a1[3] = clamp_u8(v2 + v3);
            break;
        }
        case 6: /* LDR RGB Base+Scale */
            a0[0] = (v[0] * v[3]) >> 8;
            a0[1] = (v[1] * v[3]) >> 8;
            a0[2] = (v[2] * v[3]) >> 8;
            a1[0] = v[0]; a1[1] = v[1]; a1[2] = v[2];
            break;
        case 8: { /* LDR RGB Direct */
            int s0 = v[0] + v[2] + v[4];
            int s1 = v[1] + v[3] + v[5];
            if (s1 >= s0) {
                a0[0] = v[0]; a0[1] = v[2]; a0[2] = v[4];
                a1[0] = v[1]; a1[1] = v[3]; a1[2] = v[5];
            } else {
                blue_contract(v[1], v[3], v[5], 255, a0);
                blue_contract(v[0], v[2], v[4], 255, a1);
            }
            break;
        }
        case 9: { /* LDR RGB Base+Offset */
            int v0 = v[0], v1 = v[1], v2 = v[2], v3 = v[3], v4 = v[4], v5 = v[5];
            bit_transfer_signed(&v1, &v0);
            bit_transfer_signed(&v3, &v2);
            bit_transfer_signed(&v5, &v4);
            if (v1 + v3 + v5 >= 0) {
                a0[0] = clamp_u8(v0);      a0[1] = clamp_u8(v2);      a0[2] = clamp_u8(v4);
                a1[0] = clamp_u8(v0 + v1); a1[1] = clamp_u8(v2 + v3); a1[2] = clamp_u8(v4 + v5);
            } else {
                blue_contract(v0 + v1, v2 + v3, v4 + v5, 255, a0);
                blue_contract(v0, v2, v4, 255, a1);
                for (int k = 0; k < 3; k++) { a0[k] = clamp_u8(a0[k]); a1[k] = clamp_u8(a1[k]); }
            }
            break;
        }
        case 10: /* LDR RGB Base+Scale + 2A */
            a0[0] = (v[0] * v[3]) >> 8;
            a0[1] = (v[1] * v[3]) >> 8;
            a0[2] = (v[2] * v[3]) >> 8;
            a0[3] = v[4];
            a1[0] = v[0]; a1[1] = v[1]; a1[2] = v[2]; a1[3] = v[5];
            break;
        case 12: { /* LDR RGBA Direct */
            int s0 = v[0] + v[2] + v[4];
            int s1 = v[1] + v[3] + v[5];
            if (s1 >= s0) {
                a0[0] = v[0]; a0[1] = v[2]; a0[2] = v[4]; a0[3] = v[6];
                a1[0] = v[1]; a1[1] = v[3]; a1[2] = v[5]; a1[3] = v[7];
            } else {
                blue_contract(v[1], v[3], v[5], v[7], a0);
                blue_contract(v[0], v[2], v[4], v[6], a1);
            }
            break;
        }
        case 13: { /* LDR RGBA Base+Offset */
            int v0 = v[0], v1 = v[1], v2 = v[2], v3 = v[3];
            int v4 = v[4], v5 = v[5], v6 = v[6], v7 = v[7];
            bit_transfer_signed(&v1, &v0);
            bit_transfer_signed(&v3, &v2);
            bit_transfer_signed(&v5, &v4);
            bit_transfer_signed(&v7, &v6);
            if (v1 + v3 + v5 >= 0) {
                a0[0] = clamp_u8(v0);      a0[1] = clamp_u8(v2);      a0[2] = clamp_u8(v4);      a0[3] = clamp_u8(v6);
                a1[0] = clamp_u8(v0 + v1); a1[1] = clamp_u8(v2 + v3); a1[2] = clamp_u8(v4 + v5); a1[3] = clamp_u8(v6 + v7);
            } else {
                blue_contract(v0 + v1, v2 + v3, v4 + v5, v6 + v7, a0);
                blue_contract(v0, v2, v4, v6, a1);
                for (int k = 0; k < 4; k++) { a0[k] = clamp_u8(a0[k]); a1[k] = clamp_u8(a1[k]); }
            }
            break;
        }
        default:
            a0[0] = a0[1] = a0[2] = 0; a0[3] = 255;
            a1[0] = a1[1] = a1[2] = 0; a1[3] = 255;
            break;
    }
    for (int k = 0; k < 4; k++) { c0[k] = a0[k]; c1[k] = a1[k]; }
}

static void decode_block(const uint8_t *blk, uint32_t blk_w, uint32_t blk_h,
                         uint8_t out_px[12 * 12 * 4]) {
    uint32_t bm = get_bits(blk, 0, 11);

    /* Void-extent block: bits[8:0] == 0x1FC */
    if ((bm & 0x1FFu) == 0x1FCu) {
        uint8_t r = blk[9], g = blk[11], b = blk[13], a = blk[15];
        for (uint32_t i = 0; i < blk_w * blk_h; i++) {
            out_px[i * 4 + 0] = r;
            out_px[i * 4 + 1] = g;
            out_px[i * 4 + 2] = b;
            out_px[i * 4 + 3] = a;
        }
        return;
    }

    int dual = (int)((bm >> 10) & 1u);
    int high = (int)((bm >> 9) & 1u);
    int r = 0, wt_w = 0, wt_h = 0;
    if ((bm & 3u) != 0u) {
        r = (int)(((bm & 3u) << 1) | ((bm >> 4) & 1u));
        int A = (int)((bm >> 5) & 3u);
        int B = (int)((bm >> 7) & 3u);
        switch ((bm >> 2) & 3u) {
            case 0: wt_w = B + 4; wt_h = A + 2; break;
            case 1: wt_w = B + 8; wt_h = A + 2; break;
            case 2: wt_w = A + 2; wt_h = B + 8; break;
            default:
                if ((bm & 0x100u) == 0u) { wt_w = A + 2; wt_h = ((int)((bm >> 7) & 1u)) + 6; }
                else                      { wt_w = ((int)((bm >> 7) & 1u)) + 2; wt_h = A + 2; }
                break;
        }
    } else {
        uint32_t r21 = (bm >> 2) & 3u;
        if (r21 == 0u) goto invalid_blk;
        r = (int)((r21 << 1) | ((bm >> 4) & 1u));
        int A = (int)((bm >> 5) & 3u);
        switch ((bm >> 7) & 3u) {
            case 0: wt_w = 12; wt_h = A + 2; break;
            case 1: wt_w = A + 2; wt_h = 12; break;
            case 2:
                dual = 0;
                high = 0;
                wt_w = A + 6;
                wt_h = (int)((bm >> 9) & 3u) + 6;
                break;
            case 3:
                if (A == 0)      { wt_w = 6; wt_h = 10; }
                else if (A == 1) { wt_w = 10; wt_h = 6; }
                else goto invalid_blk;
                break;
            default:
                goto invalid_blk;
        }
    }

    if (r < 2 || wt_w > (int)blk_w || wt_h > (int)blk_h) goto invalid_blk;

    int w_mode_idx = (high ? 6 : 0) + (r - 2);
    const IseMode *w_mode = &g_ise_modes[w_mode_idx];
    int n_grid = wt_w * wt_h;
    int n_weights = n_grid * (dual ? 2 : 1);
    int w_bits = ise_bit_count(n_weights, w_mode);
    if (n_weights > 64 || w_bits < 24 || w_bits > 96) goto invalid_blk;

    int part_cnt = (int)get_bits(blk, 11, 2) + 1;
    if (part_cnt == 4 && dual) goto invalid_blk;

    int cem[4] = {0};
    int seed = 0;
    int ep_start = 17;
    int extra_cem_bits = 0;
    if (part_cnt == 1) {
        cem[0] = (int)get_bits(blk, 13, 4);
        ep_start = 17;
    } else {
        seed = (int)get_bits(blk, 13, 10);
        uint32_t low2 = get_bits(blk, 23, 2);
        if (low2 == 0u) {
            uint32_t same = get_bits(blk, 25, 4);
            for (int p = 0; p < part_cnt; p++) cem[p] = (int)same;
            ep_start = 29;
        } else {
            int base_cls = (int)low2 - 1;
            extra_cem_bits = 3 * part_cnt - 4;
            uint32_t c4 = get_bits(blk, 25, 4);
            uint32_t ex = get_bits(blk, 128 - w_bits - extra_cem_bits, extra_cem_bits);
            uint32_t comb = c4 | (ex << 4);
            for (int p = 0; p < part_cnt; p++) {
                int c_bit = (int)((comb >> p) & 1u);
                int m_bit = (int)((comb >> (part_cnt + p * 2)) & 3u);
                cem[p] = ((base_cls + c_bit) << 2) | m_bit;
            }
            ep_start = 29;
        }
    }

    int ccs = 0;
    if (dual) {
        ccs = (int)get_bits(blk, 128 - w_bits - extra_cem_bits - 2, 2);
    }

    int ep_end = 128 - w_bits - extra_cem_bits - (dual ? 2 : 0);
    int ep_avail = ep_end - ep_start;
    if (ep_avail <= 0) goto invalid_blk;

    int ep_counts[4] = {0};
    int total_ep_vals = 0;
    for (int p = 0; p < part_cnt; p++) {
        ep_counts[p] = ((cem[p] >> 2) + 1) * 2;
        total_ep_vals += ep_counts[p];
    }
    if (total_ep_vals > 18 || total_ep_vals <= 0) goto invalid_blk;

    const IseMode *ep_mode = NULL;
    for (int mi = (int)(sizeof(g_ise_modes) / sizeof(g_ise_modes[0])) - 1; mi >= 4; mi--) {
        if (ise_bit_count(total_ep_vals, &g_ise_modes[mi]) <= ep_avail) {
            ep_mode = &g_ise_modes[mi];
            break;
        }
    }
    if (!ep_mode) goto invalid_blk;

    int ep_tq[18] = {0}, ep_m[18] = {0}, ep_vals[18] = {0};
    decode_ise(blk, ep_start, total_ep_vals, ep_mode, get_bits, ep_tq, ep_m);
    for (int i = 0; i < total_ep_vals; i++) {
        ep_vals[i] = unquantize_color(ep_tq[i], ep_m[i], ep_mode);
    }

    int c0[4][4], c1[4][4];
    int v_off = 0;
    for (int p = 0; p < part_cnt; p++) {
        decode_cem_endpoints(cem[p], &ep_vals[v_off], c0[p], c1[p]);
        v_off += ep_counts[p];
    }

    int wt_tq[64] = {0}, wt_m[64] = {0}, wt_grid[2][64] = {{0}};
    decode_ise(blk, 0, n_weights, w_mode, get_bits_rev, wt_tq, wt_m);
    if (!dual) {
        for (int i = 0; i < n_grid; i++) wt_grid[0][i] = unquantize_weight(wt_tq[i], wt_m[i], w_mode);
    } else {
        for (int i = 0; i < n_grid; i++) {
            wt_grid[0][i] = unquantize_weight(wt_tq[2 * i],     wt_m[2 * i],     w_mode);
            wt_grid[1][i] = unquantize_weight(wt_tq[2 * i + 1], wt_m[2 * i + 1], w_mode);
        }
    }

    int Ds = (blk_w > 1u) ? (int)((1024u + blk_w / 2u) / (blk_w - 1u)) : 0;
    int Dt = (blk_h > 1u) ? (int)((1024u + blk_h / 2u) / (blk_h - 1u)) : 0;
    int small_blk = ((blk_w * blk_h) < 31u) ? 1 : 0;

    for (uint32_t y = 0; y < blk_h; y++) {
        int ct = Dt * (int)y;
        int gt = (ct * (wt_h - 1) + 32) >> 6;
        int jt = gt >> 4, ft = gt & 0xF;
        int jt1 = (jt + 1 < wt_h) ? (jt + 1) : jt;
        for (uint32_t x = 0; x < blk_w; x++) {
            int cs = Ds * (int)x;
            int gs = (cs * (wt_w - 1) + 32) >> 6;
            int js = gs >> 4, fs = gs & 0xF;
            int js1 = (js + 1 < wt_w) ? (js + 1) : js;

            int w11 = (fs * ft + 8) >> 4;
            int w10 = ft - w11;
            int w01 = fs - w11;
            int w00 = 16 - fs - ft + w11;

            int i00 = jt * wt_w + js, i01 = jt * wt_w + js1;
            int i10 = jt1 * wt_w + js, i11 = jt1 * wt_w + js1;
            int pw0 = (wt_grid[0][i00] * w00 + wt_grid[0][i01] * w01 +
                       wt_grid[0][i10] * w10 + wt_grid[0][i11] * w11 + 8) >> 4;
            int pw1 = dual ? ((wt_grid[1][i00] * w00 + wt_grid[1][i01] * w01 +
                               wt_grid[1][i10] * w10 + wt_grid[1][i11] * w11 + 8) >> 4) : pw0;

            int part = (part_cnt == 1) ? 0 : select_partition(seed, (int)x, (int)y, part_cnt, small_blk);
            uint32_t pidx = (y * blk_w + x) * 4u;
            for (int ch = 0; ch < 4; ch++) {
                int w = (dual && ch == ccs) ? pw1 : pw0;
                int val = (c0[part][ch] * (64 - w) + c1[part][ch] * w + 32) >> 6;
                out_px[pidx + (uint32_t)ch] = (uint8_t)clamp_u8(val);
            }
        }
    }
    return;

invalid_blk:
    for (uint32_t i = 0; i < blk_w * blk_h; i++) {
        out_px[i * 4 + 0] = 255;
        out_px[i * 4 + 1] = 0;
        out_px[i * 4 + 2] = 255;
        out_px[i * 4 + 3] = 255;
    }
}

int astc_decode_image_rgba8(const uint8_t *src_blocks,
                            uint32_t width, uint32_t height,
                            uint32_t blk_w, uint32_t blk_h,
                            int is_srgb, uint8_t *dst_rgba) {
    (void)is_srgb;
    if (!src_blocks || !dst_rgba || width == 0 || height == 0 ||
        blk_w == 0 || blk_h == 0 || blk_w > 12 || blk_h > 12) {
        return 0;
    }
    uint32_t bw = (width + blk_w - 1u) / blk_w;
    uint32_t bh = (height + blk_h - 1u) / blk_h;
    uint8_t px[12 * 12 * 4];
    for (uint32_t by = 0; by < bh; by++) {
        for (uint32_t bx = 0; bx < bw; bx++) {
            const uint8_t *blk = src_blocks + ((size_t)by * bw + bx) * 16u;
            decode_block(blk, blk_w, blk_h, px);
            uint32_t base_x = bx * blk_w;
            uint32_t base_y = by * blk_h;
            uint32_t copy_w = (base_x + blk_w <= width) ? blk_w : (width - base_x);
            uint32_t copy_h = (base_y + blk_h <= height) ? blk_h : (height - base_y);
            for (uint32_t y = 0; y < copy_h; y++) {
                memcpy(dst_rgba + ((size_t)(base_y + y) * width + base_x) * 4u,
                       px + (size_t)y * blk_w * 4u,
                       copy_w * 4u);
            }
        }
    }
    return 1;
}
