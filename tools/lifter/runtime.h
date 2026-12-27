/* The runtime header the lifted code compiles against: the guest register context.

   The guest's registers live in one struct, so a lifted function reads and writes them
   through the pointer it is given. The flags sit next to them, in the order the ARM
   condition codes use them. The vector registers follow, as raw bits: the float
   helpers below read and write them by size. */
#ifndef RUNTIME_H
#define RUNTIME_H

#include <stdint.h>
#include <string.h>
#include <math.h>

typedef struct Ctx {
    uint64_t x[31];      /* x0..x30; x31 is the stack pointer */
    uint64_t sp;         /* the guest's stack pointer */
    uint64_t pc;         /* the guest's program counter */
    uint64_t nzcv;       /* the condition flags: N Z C V, from bit 63 down */
    /* The vector registers, as raw bits: v[n] is the low 64 bits of register n and
       vh[n] the high ones, so the pair is the whole 128-bit register. The scalar
       float helpers read and write the low half; the lane helpers at the end of
       this header take both halves and the size of a lane. */
    uint64_t v[32];
    uint64_t vh[32];
} Ctx;

/* the bits of nzcv, as the ARM condition codes read them */
#define FLAG_N (1ULL << 63)
#define FLAG_Z (1ULL << 62)
#define FLAG_C (1ULL << 61)
#define FLAG_V (1ULL << 60)

/* ---- the flags ---- */

/* The flags of a 32-bit or 64-bit compare, in the N Z C V order the condition codes
   read them. The comparison is unsigned for C and V, as the hardware does. */
static inline uint64_t flags_set_32(uint32_t a, uint32_t b)
{
    uint64_t f = 0;
    uint32_t r = a - b;
    if (r & 0x80000000u) f |= FLAG_N;
    if (r == 0)          f |= FLAG_Z;
    if (a >= b)          f |= FLAG_C;
    if (((a ^ b) & (a ^ r)) & 0x80000000u) f |= FLAG_V;
    return f;
}

static inline uint64_t flags_set_64(uint64_t a, uint64_t b)
{
    uint64_t f = 0;
    uint64_t r = a - b;
    if (r & (1ULL << 63)) f |= FLAG_N;
    if (r == 0)           f |= FLAG_Z;
    if (a >= b)           f |= FLAG_C;
    if (((a ^ b) & (a ^ r)) & (1ULL << 63)) f |= FLAG_V;
    return f;
}

/* The flags of a 32-bit or 64-bit addition (adds, cmn, ccmn). */
static inline uint64_t flags_add_32(uint32_t a, uint32_t b)
{
    uint64_t f = 0;
    uint32_t r = a + b;
    if (r & 0x80000000u) f |= FLAG_N;
    if (r == 0)          f |= FLAG_Z;
    if (r < a)           f |= FLAG_C;
    if (((~(a ^ b)) & (a ^ r)) & 0x80000000u) f |= FLAG_V;
    return f;
}

static inline uint64_t flags_add_64(uint64_t a, uint64_t b)
{
    uint64_t f = 0;
    uint64_t r = a + b;
    if (r & (1ULL << 63)) f |= FLAG_N;
    if (r == 0)           f |= FLAG_Z;
    if (r < a)            f |= FLAG_C;
    if (((~(a ^ b)) & (a ^ r)) & (1ULL << 63)) f |= FLAG_V;
    return f;
}

/* The flags of a test: the value is tested against zero, so the flags are the ones
   of a compare against zero. C has no overloading, so the names differ. */
static inline uint64_t flags_test_32(uint32_t a)
{
    return flags_set_32(a, 0);
}

static inline uint64_t flags_test_64(uint64_t a)
{
    return flags_set_64(a, 0);
}

/* The add and subtract with carry (adcs, sbcs, ngcs). Subtract with borrow is add
   with carry of the bitwise complement, as the hardware defines it. */
static inline uint32_t adc_flags_32(uint32_t a, uint32_t b, uint64_t *nzcv)
{
    uint64_t f = 0;
    uint32_t c = (*nzcv & FLAG_C) ? 1u : 0u;
    uint32_t r = a + b + c;
    if (r & 0x80000000u)        f |= FLAG_N;
    if (r == 0)                 f |= FLAG_Z;
    if (c ? (r <= a) : (r < a)) f |= FLAG_C;
    if (((~(a ^ b)) & (a ^ r)) & 0x80000000u) f |= FLAG_V;
    *nzcv = f;
    return r;
}

static inline uint64_t adc_flags_64(uint64_t a, uint64_t b, uint64_t *nzcv)
{
    uint64_t f = 0;
    uint64_t c = (*nzcv & FLAG_C) ? 1ULL : 0ULL;
    uint64_t r = a + b + c;
    if (r & (1ULL << 63))       f |= FLAG_N;
    if (r == 0)                 f |= FLAG_Z;
    if (c ? (r <= a) : (r < a)) f |= FLAG_C;
    if (((~(a ^ b)) & (a ^ r)) & (1ULL << 63)) f |= FLAG_V;
    *nzcv = f;
    return r;
}

static inline uint32_t sbc_flags_32(uint32_t a, uint32_t b, uint64_t *nzcv)
{
    return adc_flags_32(a, ~b, nzcv);
}

static inline uint64_t sbc_flags_64(uint64_t a, uint64_t b, uint64_t *nzcv)
{
    return adc_flags_64(a, ~b, nzcv);
}

/* The flags of a float compare (ARMv8 FCMP):
   a == b -> Z=1, C=1
   a <  b -> N=1
   a >  b -> C=1
   NaN    -> C=1, V=1 */
static inline uint64_t flags_set_float(double a, double b)
{
    uint64_t f = 0;
    if (a != a || b != b) {          /* NaN: unordered */
        f |= FLAG_C | FLAG_V;
    } else if (a < b) {
        f |= FLAG_N;
    } else if (a == b) {
        f |= FLAG_Z | FLAG_C;
    } else {                         /* a > b */
        f |= FLAG_C;
    }
    return f;
}

/* ---- the float helpers ---- */

/* read a vector register as a float of the given size */
static inline double fp_d(uint64_t bits) { double d; memcpy(&d, &bits, sizeof d); return d; }
static inline float  fp_s(uint64_t bits) { float  f; memcpy(&f, &bits, sizeof f); return f; }

/* write a float into a vector register */
static inline uint64_t fp_to_d(double d) { uint64_t b; memcpy(&b, &d, sizeof b); return b; }
static inline uint64_t fp_to_s(float f)  { uint64_t b = 0; memcpy(&b, &f, sizeof f); return b; }

/* ---- the float arithmetic, in the sizes the instructions use ---- */

#define FP_BIN(name, op)                                                        \
    static inline uint64_t fp_##name##_d(uint64_t a, uint64_t b)              \
    { return fp_to_d(fp_d(a) op fp_d(b)); }                                    \
    static inline uint64_t fp_##name##_s(uint64_t a, uint64_t b)              \
    { return fp_to_s(fp_s(a) op fp_s(b)); }

FP_BIN(fadd, +)
FP_BIN(fsub, -)
FP_BIN(fmul, *)
FP_BIN(fdiv, /)

#undef FP_BIN

static inline uint64_t fp_fneg_d(uint64_t a) { return fp_to_d(-fp_d(a)); }
static inline uint64_t fp_fneg_s(uint64_t a) { return fp_to_s(-fp_s(a)); }
static inline uint64_t fp_fabs_d(uint64_t a) { return fp_to_d(fp_d(a) < 0 ? -fp_d(a) : fp_d(a)); }
static inline uint64_t fp_fabs_s(uint64_t a) { return fp_to_s(fp_s(a) < 0 ? -fp_s(a) : fp_s(a)); }
static inline uint64_t fp_fsqrt_d(uint64_t a) { return fp_to_d(__builtin_sqrt(fp_d(a))); }
static inline uint64_t fp_fsqrt_s(uint64_t a) { return fp_to_s(__builtin_sqrtf(fp_s(a))); }

static inline uint64_t fp_frintm_d(uint64_t a) { return fp_to_d(__builtin_floor(fp_d(a))); }
static inline uint64_t fp_frintm_s(uint64_t a) { return fp_to_s(__builtin_floorf(fp_s(a))); }
static inline uint64_t fp_frintn_d(uint64_t a) { return fp_to_d(__builtin_round(fp_d(a))); }
static inline uint64_t fp_frintn_s(uint64_t a) { return fp_to_s(__builtin_roundf(fp_s(a))); }
static inline uint64_t fp_frintp_d(uint64_t a) { return fp_to_d(__builtin_ceil(fp_d(a))); }
static inline uint64_t fp_frintp_s(uint64_t a) { return fp_to_s(__builtin_ceilf(fp_s(a))); }
static inline uint64_t fp_frintz_d(uint64_t a) { return fp_to_d(__builtin_trunc(fp_d(a))); }
static inline uint64_t fp_frintz_s(uint64_t a) { return fp_to_s(__builtin_truncf(fp_s(a))); }
static inline uint64_t fp_frinta_d(uint64_t a) { return fp_to_d(__builtin_round(fp_d(a))); }
static inline uint64_t fp_frinta_s(uint64_t a) { return fp_to_s(__builtin_roundf(fp_s(a))); }
/* frintx: round to an integer exactly, which is the even rounding rint does */
static inline uint64_t fp_frintx_d(uint64_t a) { return fp_to_d(rint(fp_d(a))); }
static inline uint64_t fp_frintx_s(uint64_t a) { return fp_to_s(rintf(fp_s(a))); }
/* frinti: the same round to an integer, in the mode the flags name */
static inline uint64_t fp_frinti_d(uint64_t a) { return fp_to_d(rint(fp_d(a))); }
static inline uint64_t fp_frinti_s(uint64_t a) { return fp_to_s(rintf(fp_s(a))); }

/* the float minimum and maximum, in the sizes the instructions use */
#define FP_MINMAX(name, test, pick)                                            \
    static inline uint64_t fp_##name##_d(uint64_t a, uint64_t b)              \
    { double x = fp_d(a), y = fp_d(b);                                        \
      return fp_to_d(test ? pick : y); }                                       \
    static inline uint64_t fp_##name##_s(uint64_t a, uint64_t b)              \
    { float x = fp_s(a), y = fp_s(b);                                          \
      return fp_to_s(test ? pick : y); }

FP_MINMAX(fmin,  x < y,  x)
FP_MINMAX(fmax,  x > y,  x)
FP_MINMAX(fminnm, x != y && x < y, x)
FP_MINMAX(fmaxnm, x != y && x > y, x)
FP_MINMAX(fminp, x < y,  x)
FP_MINMAX(fmaxp, x > y,  x)

#undef FP_MINMAX

/* the pairwise forms: the same arithmetic, on the pairs of the registers */
static inline uint64_t fp_faddp_d(uint64_t a, uint64_t b) { return fp_to_d(fp_d(a) + fp_d(b)); }
static inline uint64_t fp_faddp_s(uint64_t a, uint64_t b) { return fp_to_s(fp_s(a) + fp_s(b)); }
static inline uint64_t fp_fmulp_d(uint64_t a, uint64_t b) { return fp_to_d(fp_d(a) * fp_d(b)); }
static inline uint64_t fp_fmulp_s(uint64_t a, uint64_t b) { return fp_to_s(fp_s(a) * fp_s(b)); }
static inline uint64_t fp_fsubp_d(uint64_t a, uint64_t b) { return fp_to_d(fp_d(a) - fp_d(b)); }
static inline uint64_t fp_fsubp_s(uint64_t a, uint64_t b) { return fp_to_s(fp_s(a) - fp_s(b)); }
static inline uint64_t fp_fdivp_d(uint64_t a, uint64_t b) { return fp_to_d(fp_d(a) / fp_d(b)); }
static inline uint64_t fp_fdivp_s(uint64_t a, uint64_t b) { return fp_to_s(fp_s(a) / fp_s(b)); }

/* a convert between the float sizes */
static inline uint64_t fp_convert_d_s(uint64_t a) { return fp_to_d((double)fp_s(a)); }
static inline uint64_t fp_convert_s_d(uint64_t a) { return fp_to_s((float)fp_d(a)); }

/* ---- the vector forms that are not float arithmetic ---- */

/* The compare forms: every lane gets 1 when the comparison holds, 0 otherwise. */
#define VEC_CMP(name, test)                                                     \
    static inline uint64_t vec_##name(uint64_t a, uint64_t b)                 \
    { uint64_t r = 0;                                                           \
      for (int i = 0; i < 64; i += 16) {                                        \
        float x, y;                                                             \
        memcpy(&x, (const char *)&a + i, 4);                                   \
        memcpy(&y, (const char *)&b + i, 4);                                   \
        uint32_t lane = (test) ? 0xffffffffu : 0u;                             \
        memcpy((char *)&r + i, &lane, 4);                                      \
      }                                                                         \
      return r; }

VEC_CMP(cmeq, x == y)
VEC_CMP(cmgt, x > y)
VEC_CMP(cmge, x >= y)
VEC_CMP(cmhi, x > y)
VEC_CMP(cmhs, x >= y)
VEC_CMP(cmlo, x < y)
VEC_CMP(cmlt, x < y)

#undef VEC_CMP

/* a lane copied into every lane */
/* A lane copied into every lane: dup v0.2s, v1.s[0] and dup v0.2s, v1.s.
   The first is the lane that is named, the second is the whole register; both take
   the lane 0 of the source, which is what the game's code uses. */


/* a lane of a vector register written from a general purpose register */
static inline uint64_t vec_ins_lane_d(uint64_t v, uint64_t x, int lane)
{
    ((uint64_t *)&v)[lane & 1] = x;
    return v;
}

static inline uint64_t vec_ins_lane_s(uint64_t v, uint64_t x, int lane)
{
    ((uint32_t *)&v)[lane & 3] = (uint32_t)x;
    return v;
}

/* ---- the guest's memory ---- */

/* The guest's memory lives at the addresses its own code uses, but the host cannot
   always give out those addresses: Windows keeps the first page, and the host's own
   code sits in the low range. So the guest's memory is placed somewhere free and
   the guest's addresses are translated by an offset.

   A guest address becomes a host pointer by adding the offset; the offset is set
   when the module is loaded and is the same for the whole program. */

void *guest_map(uint64_t base, uint64_t size);
void guest_unmap(void *address, uint64_t size);
int guest_commit(uint64_t addr, uint64_t size);
int guest_decommit(uint64_t addr, uint64_t size);

/* The offset between the guest's addresses and the host's. */
extern uint64_t g_guest_base;

/* The host address of a guest address. */
#ifndef GUEST_PTR_DEFINED
#define GUEST_PTR_DEFINED
/* The guest's address 0 is a real address: the first segment of the module starts
   there, so this must not turn it into a null pointer. */
static inline void *guest_ptr(uint64_t address)
{
    return (void *)(uintptr_t)(address + g_guest_base);
}
#endif

/* A host pointer back into the guest's own address space: when a host function
   gives the guest a pointer to its memory, the guest has to see its own address,
   not the host's. A null pointer stays null. */
#ifndef GUEST_ADDR_DEFINED
#define GUEST_ADDR_DEFINED
static inline uint64_t guest_addr(void *pointer)
{
    if (!pointer)
        return 0;
    return (uint64_t)(uintptr_t)pointer - g_guest_base;
}
#endif

/* ---- the C library of the guest ----

   The guest imports the C library of its platform, and the runtime answers those
   imports with the host's own C library. The guest's pointers are not the host's,
   so a call has to translate them, and the printf family has to read its arguments
   from the guest's registers. guestlibc.c does both; these are the parts the
   generated bridge uses. */

/* Where the arguments of a guest call are. AAPCS64 keeps integers and floats in
   separate register files, so the two are counted separately; after the eighth of
   each kind the arguments are on the guest's stack. A call that takes a va_list
   reads the caller's saved registers instead. */
typedef struct GuestArgs {
    Ctx *c;
    int gp;                 /* the next integer register of a direct call */
    int fp;                 /* the next vector register of a direct call */
    uint64_t stack;         /* the guest address of the next stack argument */
    int is_va;              /* the arguments come from a va_list */
    uint64_t va_stack;
    uint64_t va_gr_top;
    uint64_t va_vr_top;
    int va_gr_offs;
    int va_vr_offs;
} GuestArgs;

void guest_args_direct(GuestArgs *a, Ctx *c, int first_gp);
void guest_args_va(GuestArgs *a, Ctx *c, uint64_t va_address);

/* The printf and scanf of the guest, with the guest's pointers and arguments. */
int guest_format(char *out, size_t size, const char *format, GuestArgs *a);
int guest_scan(const char *input, const char *format, GuestArgs *a);

/* A copy of a host string in the guest's memory, for a function that gives back a
   string of the host (getenv, strerror, gmtime). The copies are never freed. */
uint64_t guest_copy(const void *data, size_t size);
uint64_t guest_copy_string(const char *text);

/* The rotate: C has no operator for it. */
static inline uint64_t rotate_64(uint64_t value, uint64_t amount)
{
    amount &= 63;
    if (!amount)
        return value;
    return (value >> amount) | (value << (64 - amount));
}

static inline uint32_t rotate_32(uint32_t value, uint64_t amount)
{
    amount &= 31;
    if (!amount)
        return value;
    return (value >> amount) | (value << (32 - amount));
}

/* The high half of a multiply: the product of two 64-bit values is 128 bits, and
   these give the upper half of it. */
static inline uint64_t mul_high_signed(uint64_t a, uint64_t b)
{
    return (uint64_t)((( __int128)(int64_t)a * (__int128)(int64_t)b) >> 64);
}

static inline uint64_t mul_high_unsigned(uint64_t a, uint64_t b)
{
    return (uint64_t)(((unsigned __int128)a * (unsigned __int128)b) >> 64);
}

/* ---- the vector forms that work on a whole 128-bit register ---- */

/* A vector register holds 128 bits, but the context keeps it in one 64-bit word, so
   the forms that need the whole register are reported as unsupported by the lifter
   unless the helper below can do them. The helpers that take a 'v' work on the
   low half, which is what most of the game code uses. */

static inline uint64_t fp_to_v(double d) { return fp_to_d(d); }
static inline uint64_t fp_fmul_v(uint64_t a, uint64_t b) { return fp_fmul_d(a, b); }
static inline uint64_t fp_fadd_v(uint64_t a, uint64_t b) { return fp_fadd_d(a, b); }
static inline uint64_t fp_fsub_v(uint64_t a, uint64_t b) { return fp_fsub_d(a, b); }
static inline uint64_t fp_fdiv_v(uint64_t a, uint64_t b) { return fp_fdiv_d(a, b); }
static inline uint64_t fp_fsqrt_v(uint64_t a) { return fp_fsqrt_d(a); }
static inline uint64_t fp_convert_d_d(uint64_t a) { return a; }
static inline uint64_t fp_convert_s_s(uint64_t a) { return a; }

/* The move of a constant into a vector register. */
static inline uint64_t vec_movi(uint64_t a) { return a; }

/* A lane of a vector register written from a general purpose register, on the
   vector register. */
static inline uint64_t vec_ins_lane_v(uint64_t v, uint64_t x, int lane)
{
    return vec_ins_lane_d(v, x, lane);
}
static inline uint64_t vec_ins_v(uint64_t a, uint64_t b) { return a; }

/* The float operations on a whole vector: 2x single-precision lanes in low 64 bits. */
#define FP_VEC1(name, op)                                                      \
    static inline uint64_t fp_##name##_v(uint64_t a)                           \
    { uint32_t lanes[2], out[2];                                               \
      memcpy(lanes, &a, 8);                                                    \
      for (int i = 0; i < 2; i++) { float fv; memcpy(&fv, &lanes[i], 4);       \
        fv = op; memcpy(&out[i], &fv, 4); }                                    \
      uint64_t r = 0; memcpy(&r, out, 8); return r; }

#define FP_VEC2(name, op)                                                     \
    static inline uint64_t fp_##name##_v(uint64_t a, uint64_t b)              \
    { uint32_t la[2], lb[2], out[2];                                          \
      memcpy(la, &a, 8); memcpy(lb, &b, 8);                                   \
      for (int i = 0; i < 2; i++) { float fu, fv;                             \
        memcpy(&fu, &la[i], 4); memcpy(&fv, &lb[i], 4);                       \
        fu = op; memcpy(&out[i], &fu, 4); }                                   \
      uint64_t r = 0; memcpy(&r, out, 8); return r; }

/* ---- the vector operations that the game uses ----
   The vector registers are held as raw bits: the low half is the lower 64 bits and
   the high half the upper 64 bits. A lane of a single-precision vector is 32 bits,
   of a double-precision one 64 bits.

   ARM64's vector instructions have one, two or three operands, so each helper has
   one function per number of operands; the lifter picks the one that fits. */

/* The lanes of a vector: 2x 32-bit lanes in low 64 bits. */
#define VEC_LANES_S(v, out, count)                                             \
    for (int i = 0; i < count && i < 2; i++) out[i] = ((uint32_t *)&(v))[i];

#define VEC_PAIR_S(a, b, xa, xb, count)                                        \
    for (int i = 0; i < count && i < 2; i++) { xa[i] = ((uint32_t *)&(a))[i];  \
                                               xb[i] = ((uint32_t *)&(b))[i]; }

/* The comparison of two vectors against a third: the result is all ones where the
   test holds. The kinds are the ones the instructions use. */
static inline uint64_t vec_cmp_s3(uint64_t a, uint64_t b, uint64_t c, int kind)
{
    (void)a;
    uint32_t y[2], z[2], out[2] = {0, 0};
    memcpy(y, &b, 8);
    memcpy(z, &c, 8);
    for (int i = 0; i < 2; i++) {
        int yes = 0;
        float fy, fz;
        memcpy(&fy, &y[i], 4);
        memcpy(&fz, &z[i], 4);
        switch (kind) {
        case 0: yes = (fy == fz); break;      /* cmeq */
        case 1: yes = (fy > fz); break;       /* cmgt */
        case 2: yes = (fy >= fz); break;      /* cmge */
        case 3: yes = (y[i] > z[i]); break;   /* cmhi */
        case 4: yes = (y[i] >= z[i]); break;  /* cmhs */
        case 5: yes = (fy < fz); break;       /* cmlt */
        case 6: yes = (fy <= fz); break;      /* cmle */
        default: yes = 0; break;
        }
        if (yes) out[i] = 0xffffffffu;
    }
    uint64_t r = 0;
    memcpy(&r, out, 8);
    return r;
}

/* The comparison against zero: cmeq v0.2s, v1.2s, #0 */
static inline uint64_t vec_cmp_zero(uint64_t a, uint64_t b, int kind)
{
    (void)a;
    uint32_t y[2], out[2] = {0, 0};
    memcpy(y, &b, 8);
    for (int i = 0; i < 2; i++) {
        float fy;
        memcpy(&fy, &y[i], 4);
        int yes = 0;
        switch (kind) {
        case 0: yes = (fy == 0.0f); break;
        case 1: yes = (fy > 0.0f); break;
        case 2: yes = (fy >= 0.0f); break;
        case 3: yes = (y[i] > 0u); break;
        case 4: yes = (y[i] >= 0u); break;
        case 5: yes = (fy < 0.0f); break;
        case 6: yes = (fy <= 0.0f); break;
        default: yes = 0; break;
        }
        if (yes) out[i] = 0xffffffffu;
    }
    uint64_t r = 0;
    memcpy(&r, out, 8);
    return r;
}

/* The comparison, with one function per number of operands. */
#define VEC_CMP(name, kind)                                                    \
    static inline uint64_t vec_##name##3(uint64_t a, uint64_t b, uint64_t c)   \
    { return vec_cmp_s3(a, b, c, kind); }                                      \
    static inline uint64_t vec_##name##2(uint64_t a, uint64_t b)               \
    { return vec_cmp_zero(a, b, kind); }                                       \
    static inline uint64_t vec_##name##1(uint64_t a)                           \
    { return vec_cmp_zero(a, a, kind); }

VEC_CMP(cmeq, 0)
VEC_CMP(cmgt, 1)
VEC_CMP(cmge, 2)
VEC_CMP(cmhi, 3)
VEC_CMP(cmhs, 4)
VEC_CMP(cmlt, 5)
VEC_CMP(cmle, 6)
VEC_CMP(fcmeq, 0)
VEC_CMP(fcmgt, 1)
VEC_CMP(fcmge, 2)
VEC_CMP(fcmlt, 5)
VEC_CMP(fcmle, 6)

/* Vector bitwise NOT and NEG */
static inline uint64_t vec_mvn2(uint64_t a, uint64_t b) { (void)a; return ~b; }
static inline uint64_t vec_mvn1(uint64_t a) { return ~a; }
static inline uint64_t vec_neg1(uint64_t a)
{
    uint32_t x[2], out[2];
    memcpy(x, &a, 8);
    for (int i = 0; i < 2; i++) {
        float f;
        memcpy(&f, &x[i], 4);
        float v = -f;
        memcpy(&out[i], &v, 4);
    }
    uint64_t r = 0;
    memcpy(&r, out, 8);
    return r;
}
static inline uint64_t vec_neg2(uint64_t a, uint64_t b) { (void)a; return vec_neg1(b); }

static inline uint64_t vec_sshll(uint64_t src, int shift)
{
    int32_t s0 = ((int32_t *)&src)[0];
    int64_t d0 = (int64_t)s0 << shift;
    return (uint64_t)d0;
}
static inline uint64_t vec_ushll(uint64_t src, int shift)
{
    uint32_t s0 = ((uint32_t *)&src)[0];
    uint64_t d0 = (uint64_t)s0 << shift;
    return d0;
}

/* Bitwise Select (bsl): Vd = (Vd & Vn) | (~Vd & Vm) */
static inline uint64_t vec_bsl3(uint64_t a, uint64_t b, uint64_t c)
{
    return (a & b) | ((~a) & c);
}
static inline uint64_t vec_bsl2(uint64_t a, uint64_t b) { return a & b; }
static inline uint64_t vec_bsl1(uint64_t a) { return a; }

/* Reciprocal square root estimate (frsqrte): 2x f32 lanes in low 64 bits */
static inline uint64_t vec_frsqrte1(uint64_t a)
{
    uint32_t x[2];
    memcpy(x, &a, 8);
    uint32_t out[2];
    for (int i = 0; i < 2; i++) {
        float f;
        memcpy(&f, &x[i], 4);
        float v = (f > 0.0f) ? (1.0f / sqrtf(f)) : 0.0f;
        memcpy(&out[i], &v, 4);
    }
    uint64_t r = 0;
    memcpy(&r, out, 8);
    return r;
}
static inline uint64_t vec_frsqrte2(uint64_t a, uint64_t b)
{
    (void)a;
    return vec_frsqrte1(b);
}

/* Reciprocal square root step (frsqrts): (3.0 - b * c) * 0.5 */
static inline uint64_t vec_frsqrts3(uint64_t a, uint64_t b, uint64_t c)
{
    (void)a;
    uint32_t x[2], y[2], out[2];
    memcpy(x, &b, 8);
    memcpy(y, &c, 8);
    for (int i = 0; i < 2; i++) {
        float fb, fc;
        memcpy(&fb, &x[i], 4);
        memcpy(&fc, &y[i], 4);
        float v = (3.0f - fb * fc) * 0.5f;
        memcpy(&out[i], &v, 4);
    }
    uint64_t r = 0;
    memcpy(&r, out, 8);
    return r;
}
static inline uint64_t vec_frsqrts2(uint64_t a, uint64_t b) { return vec_frsqrts3(a, a, b); }
static inline uint64_t vec_frsqrts1(uint64_t a) { return vec_frsqrts3(a, a, a); }

/* Vector zip interleaving (zip1, zip2) */
static inline uint64_t vec_zip1_3(uint64_t a, uint64_t b, uint64_t c)
{
    (void)a;
    uint32_t vb[2], vc[2];
    memcpy(vb, &b, 8);
    memcpy(vc, &c, 8);
    uint32_t r[2] = { vb[0], vc[0] };
    uint64_t res;
    memcpy(&res, r, 8);
    return res;
}
static inline uint64_t vec_zip2_3(uint64_t a, uint64_t b, uint64_t c)
{
    (void)a;
    uint32_t vb[2], vc[2];
    memcpy(vb, &b, 8);
    memcpy(vc, &c, 8);
    uint32_t r[2] = { vb[1], vc[1] };
    uint64_t res;
    memcpy(&res, r, 8);
    return res;
}
#define vec_zip13 vec_zip1_3
#define vec_zip12(a, b) vec_zip1_3(a, a, b)
#define vec_zip11(a) (a)
#define vec_zip23 vec_zip2_3
#define vec_zip22(a, b) vec_zip2_3(a, a, b)
#define vec_zip21(a) (a)

/* The fused multiply and add: the destination is the first argument. */
static inline uint64_t vec_fmla1(uint64_t a) { return a; }
static inline uint64_t vec_fmla2(uint64_t a, uint64_t b) { (void)a; (void)b; return a; }
static inline uint64_t vec_fmla3(uint64_t a, uint64_t b, uint64_t c)
{
    uint32_t x[2], y[2], z[2], out[2];
    memcpy(x, &a, 8); memcpy(y, &b, 8); memcpy(z, &c, 8);
    for (int i = 0; i < 2; i++) {
        float fa, fb, fc;
        memcpy(&fa, &x[i], 4); memcpy(&fb, &y[i], 4); memcpy(&fc, &z[i], 4);
        float v = fa + fb * fc;
        memcpy(&out[i], &v, 4);
    }
    uint64_t r = 0;
    memcpy(&r, out, 8);
    return r;
}

static inline uint64_t vec_fmls1(uint64_t a) { return a; }
static inline uint64_t vec_fmls2(uint64_t a, uint64_t b) { (void)a; (void)b; return a; }
static inline uint64_t vec_fmls3(uint64_t a, uint64_t b, uint64_t c)
{
    uint32_t x[2], y[2], z[2], out[2];
    memcpy(x, &a, 8); memcpy(y, &b, 8); memcpy(z, &c, 8);
    for (int i = 0; i < 2; i++) {
        float fa, fb, fc;
        memcpy(&fa, &x[i], 4); memcpy(&fb, &y[i], 4); memcpy(&fc, &z[i], 4);
        float v = fa - fb * fc;
        memcpy(&out[i], &v, 4);
    }
    uint64_t r = 0;
    memcpy(&r, out, 8);
    return r;
}

/* Reciprocal step (frecps): 2.0 - b * c */
static inline uint64_t vec_frecps1(uint64_t a) { return a; }
static inline uint64_t vec_frecps3(uint64_t a, uint64_t b, uint64_t c)
{
    (void)a;
    uint32_t x[2], y[2], out[2];
    memcpy(x, &b, 8); memcpy(y, &c, 8);
    for (int i = 0; i < 2; i++) {
        float fb, fc;
        memcpy(&fb, &x[i], 4); memcpy(&fc, &y[i], 4);
        float v = 2.0f - fb * fc;
        memcpy(&out[i], &v, 4);
    }
    uint64_t r = 0;
    memcpy(&r, out, 8);
    return r;
}
static inline uint64_t vec_frecps2(uint64_t a, uint64_t b) { return vec_frecps3(a, a, b); }

/* Reciprocal estimate (frecpe): 1.0 / b */
static inline uint64_t vec_frecpe1(uint64_t a)
{
    uint32_t x[2], out[2];
    memcpy(x, &a, 8);
    for (int i = 0; i < 2; i++) {
        float f;
        memcpy(&f, &x[i], 4);
        float v = (f != 0.0f) ? (1.0f / f) : 0.0f;
        memcpy(&out[i], &v, 4);
    }
    uint64_t r = 0;
    memcpy(&r, out, 8);
    return r;
}
static inline uint64_t vec_frecpe2(uint64_t a, uint64_t b) { (void)a; return vec_frecpe1(b); }

/* The table lookup: the bytes of the source registers are gathered by the indices
   of the last register. */
static inline uint64_t vec_tbl3(uint64_t a, uint64_t b, uint64_t c)
{
    uint8_t table[16];
    memcpy(table, &a, 8);
    memcpy(table + 8, &b, 8);
    uint8_t index[4];
    memcpy(index, &c, 4);
    uint64_t r = 0;
    for (int i = 0; i < 4; i++) {
        uint8_t v = (index[i] < 16) ? table[index[i]] : 0;
        memcpy((uint8_t *)&r + i, &v, 1);
    }
    return r;
}
static inline uint64_t vec_tbl4(uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    uint8_t table[16];
    memcpy(table, &a, 8);
    memcpy(table + 8, &b, 8);
    uint8_t index[4];
    memcpy(index, &d, 4);
    uint64_t r = 0;
    for (int i = 0; i < 4; i++) {
        uint8_t v = (index[i] < 16) ? table[index[i]] : 0;
        memcpy((uint8_t *)&r + i, &v, 1);
    }
    return r;
}

/* A vector of a constant: the value is already in the register. */
static inline uint64_t vec_movi1(uint64_t a) { return a; }
static inline uint64_t vec_mvni1(uint64_t a) { return a; }

/* A lane copied into every lane: dup v0.2s, v1.s[0] and dup v0.2s, v1.s. */
static inline uint64_t vec_dup_s2(uint64_t dst, uint64_t src)
{
    (void)dst;
    float x;
    memcpy(&x, &src, 4);
    uint64_t r = 0;
    for (int i = 0; i < 8; i += 4) memcpy((char *)&r + i, &x, 4);
    return r;
}
static inline uint64_t vec_dup_s1(uint64_t a) { return a; }

static inline uint64_t vec_dup_v2(uint64_t dst, uint64_t src)
{
    (void)dst;
    uint64_t r = 0;
    memcpy(&r, &src, 8);
    return r;
}
static inline uint64_t vec_dup_v1(uint64_t a) { return a; }

/* A value from a general purpose register put into every lane. */
static inline uint64_t vec_dup_gp1(uint64_t dst, uint64_t value)
{
    (void)dst;
    uint64_t r = 0;
    for (int i = 0; i < 8; i += 4) memcpy((char *)&r + i, &value, 4);
    return r;
}

static inline uint64_t vec_dup_gp2(uint64_t dst, uint64_t value)
{
    (void)dst;
    uint64_t r = 0;
    for (int i = 0; i < 8; i += 4) memcpy((char *)&r + i, &value, 4);
    return r;
}

/* A lane written into a vector register. */
static inline uint64_t vec_ins_v2(uint64_t a, uint64_t b) { (void)b; return a; }
static inline uint64_t vec_ins_v1(uint64_t a) { return a; }
static inline uint64_t vec_ins_s2(uint64_t a, uint64_t b) { (void)b; return a; }
static inline uint64_t vec_ins_s1(uint64_t a) { return a; }

/* A vector read as a float of the given size. */
static inline uint64_t fp_v(uint64_t a) { return a; }

FP_VEC1(fneg, -fv)
FP_VEC1(fabs, fv < 0 ? -fv : fv)
FP_VEC1(frintz, __builtin_truncf(fv))
FP_VEC2(fminp, fu < fv ? fu : fv)
FP_VEC2(fmaxp, fu > fv ? fu : fv)

/* The fused multiply and add of three single-precision values. */
static inline uint64_t fp_fmadd_s(uint64_t a, uint64_t b, uint64_t c)
{
    float v = fp_s(a) * fp_s(b) + fp_s(c);
    return fp_to_s(v);
}

static inline uint64_t fp_fmsub_s(uint64_t a, uint64_t b, uint64_t c)
{
    /* AArch64 fmsub Sd, Sn, Sm, Sa => Sa - (Sn * Sm) */
    float v = fp_s(c) - fp_s(a) * fp_s(b);
    return fp_to_s(v);
}

static inline uint64_t fp_fmadd_d(uint64_t a, uint64_t b, uint64_t c)
{
    double v = fp_d(a) * fp_d(b) + fp_d(c);
    return fp_to_d(v);
}

static inline uint64_t fp_fmsub_d(uint64_t a, uint64_t b, uint64_t c)
{
    /* AArch64 fmsub Dd, Dn, Dm, Da => Da - (Dn * Dm) */
    double v = fp_d(c) - fp_d(a) * fp_d(b);
    return fp_to_d(v);
}

/* The negated fused forms: FNMSUB is (Rn*Rm - Ra), FNMADD is -(Ra + Rn*Rm). */
static inline uint64_t fp_fnmsub_s(uint64_t a, uint64_t b, uint64_t c)
{
    float v = fp_s(a) * fp_s(b) - fp_s(c);
    return fp_to_s(v);
}

static inline uint64_t fp_fnmadd_s(uint64_t a, uint64_t b, uint64_t c)
{
    float v = fp_s(a) * fp_s(b) + fp_s(c);
    return fp_to_s(-v);
}

static inline uint64_t fp_fnmsub_d(uint64_t a, uint64_t b, uint64_t c)
{
    double v = fp_d(a) * fp_d(b) - fp_d(c);
    return fp_to_d(v);
}

static inline uint64_t fp_fnmadd_d(uint64_t a, uint64_t b, uint64_t c)
{
    double v = fp_d(a) * fp_d(b) + fp_d(c);
    return fp_to_d(-v);
}

/* The pairwise forms, on the 2x32-bit float vector register (faddp vD.2s, vN.2s, vM.2s). */
static inline uint64_t fp_faddp_v(uint64_t a, uint64_t b)
{
    float fa[2], fb[2], out[2];
    memcpy(fa, &a, 8);
    memcpy(fb, &b, 8);
    out[0] = fa[0] + fa[1];
    out[1] = fb[0] + fb[1];
    uint64_t r = 0;
    memcpy(&r, out, 8);
    return r;
}
static inline uint64_t fp_fmulp_v(uint64_t a, uint64_t b)
{
    float fa[2], fb[2], out[2];
    memcpy(fa, &a, 8);
    memcpy(fb, &b, 8);
    out[0] = fa[0] * fa[1];
    out[1] = fb[0] * fb[1];
    uint64_t r = 0;
    memcpy(&r, out, 8);
    return r;
}
static inline uint64_t fp_fsubp_v(uint64_t a, uint64_t b)
{
    float fa[2], fb[2], out[2];
    memcpy(fa, &a, 8);
    memcpy(fb, &b, 8);
    out[0] = fa[0] - fa[1];
    out[1] = fb[0] - fb[1];
    uint64_t r = 0;
    memcpy(&r, out, 8);
    return r;
}
static inline uint64_t fp_fdivp_v(uint64_t a, uint64_t b)
{
    float fa[2], fb[2], out[2];
    memcpy(fa, &a, 8);
    memcpy(fb, &b, 8);
    out[0] = fa[0] / fa[1];
    out[1] = fb[0] / fb[1];
    uint64_t r = 0;
    memcpy(&r, out, 8);
    return r;
}

static inline uint64_t fp_faddp_pair_s(uint64_t a)
{
    float v0, v1;
    memcpy(&v0, (char *)&a, 4);
    memcpy(&v1, (char *)&a + 4, 4);
    return fp_to_s(v0 + v1);
}
static inline uint64_t fp_fminp_pair_s(uint64_t a)
{
    float v0, v1;
    memcpy(&v0, (char *)&a, 4);
    memcpy(&v1, (char *)&a + 4, 4);
    return fp_to_s(v0 < v1 ? v0 : v1);
}
static inline uint64_t fp_fmaxp_pair_s(uint64_t a)
{
    float v0, v1;
    memcpy(&v0, (char *)&a, 4);
    memcpy(&v1, (char *)&a + 4, 4);
    return fp_to_s(v0 > v1 ? v0 : v1);
}

/* The minimum and the maximum, on the vector register. */
static inline uint64_t fp_fmin_v(uint64_t a, uint64_t b) { return fp_fmin_d(a, b); }
static inline uint64_t fp_fmax_v(uint64_t a, uint64_t b) { return fp_fmax_d(a, b); }
static inline uint64_t fp_fminnm_v(uint64_t a, uint64_t b) { return fp_fminnm_d(a, b); }
static inline uint64_t fp_fmaxnm_v(uint64_t a, uint64_t b) { return fp_fmaxnm_d(a, b); }

/* Negated multiply and absolute difference */
static inline uint64_t fp_fnmul_s(uint64_t a, uint64_t b) { return fp_to_s(-(fp_s(a) * fp_s(b))); }
static inline uint64_t fp_fnmul_d(uint64_t a, uint64_t b) { return fp_to_d(-(fp_d(a) * fp_d(b))); }
static inline uint64_t fp_fnmul_v(uint64_t a, uint64_t b) { return fp_fnmul_d(a, b); }

static inline uint64_t fp_fabd_s(uint64_t a, uint64_t b) { float d = fp_s(a) - fp_s(b); return fp_to_s(d < 0 ? -d : d); }
static inline uint64_t fp_fabd_d(uint64_t a, uint64_t b) { double d = fp_d(a) - fp_d(b); return fp_to_d(d < 0 ? -d : d); }
static inline uint64_t fp_fabd_v(uint64_t a, uint64_t b) { return fp_fabd_d(a, b); }

static inline uint64_t fp_frsqrte_s(uint64_t a) { float f = fp_s(a); return fp_to_s(f > 0.0f ? (1.0f / sqrtf(f)) : 0.0f); }
static inline uint64_t fp_frsqrte_d(uint64_t a) { double d = fp_d(a); return fp_to_d(d > 0.0 ? (1.0 / sqrt(d)) : 0.0); }
static inline uint64_t fp_frsqrts_s(uint64_t a, uint64_t b) { return fp_to_s((3.0f - fp_s(a) * fp_s(b)) * 0.5f); }
static inline uint64_t fp_frsqrts_d(uint64_t a, uint64_t b) { return fp_to_d((3.0 - fp_d(a) * fp_d(b)) * 0.5); }

/* Floating-point convert with round to -inf (floor) */
static inline uint64_t fp_fcvtms_s(uint64_t a) { return (int64_t)floorf(fp_s(a)); }
static inline uint64_t fp_fcvtms_d(uint64_t a) { return (int64_t)floor(fp_d(a)); }
static inline uint64_t fp_fcvtmu_s(uint64_t a) { return (uint64_t)floorf(fp_s(a)); }
static inline uint64_t fp_fcvtmu_d(uint64_t a) { return (uint64_t)floor(fp_d(a)); }

/* Floating-point convert with round to +inf (ceil) */
static inline uint64_t fp_fcvtpu_s(uint64_t a) { return (uint32_t)ceilf(fp_s(a)); }
static inline uint64_t fp_fcvtpu_d(uint64_t a) { return (uint64_t)ceil(fp_d(a)); }
static inline uint64_t fp_fcvtps_s(uint64_t a) { return (int32_t)ceilf(fp_s(a)); }
static inline uint64_t fp_fcvtps_d(uint64_t a) { return (int64_t)ceil(fp_d(a)); }

/* ---- the whole 128-bit vector register ----

   A vector register is 128 bits: c->v[n] holds the low 64 and c->vh[n] the high 64.
   The helpers below take both halves through pointers, the size of one lane in bits
   (es: 8, 16, 32 or 64), the number of lanes the instruction names (count) and an
   operation number, so a form that names .4s or .16b works on every lane of the
   register and not on the first two. A form that names a 64-bit register (v0.2s)
   writes its count lanes and clears the rest, which is what the hardware does.

   The 64-bit forms that have a value helper above keep using it: for them the low
   half is the whole register. */

/* the size of one lane, in bits, and how many of them a register holds */
static inline int vecq_lanes(int es) { return 128 / es; }

static inline void vecq_in(const uint64_t *lo, const uint64_t *hi, uint8_t b[16])
{
    memcpy(b, lo, 8);
    memcpy(b + 8, hi, 8);
}

static inline void vecq_out(uint64_t *lo, uint64_t *hi, const uint8_t b[16])
{
    memcpy(lo, b, 8);
    memcpy(hi, b + 8, 8);
}

/* one lane of a register, as the bits the lane holds */
static inline uint64_t vecq_u(const uint8_t *b, int es, int lane)
{
    uint64_t v = 0;
    memcpy(&v, b + (lane * es) / 8, es / 8);
    return v;
}

static inline int64_t vecq_s(const uint8_t *b, int es, int lane)
{
    uint64_t v = vecq_u(b, es, lane);
    switch (es) {
    case 8:  return (int8_t)v;
    case 16: return (int16_t)v;
    case 32: return (int32_t)v;
    default: return (int64_t)v;
    }
}

static inline void vecq_put(uint8_t *b, int es, int lane, uint64_t v)
{
    memcpy(b + (lane * es) / 8, &v, es / 8);
}

/* the mask of a lane, so a shift or an add does not carry into the next lane */
static inline uint64_t vecq_mask(int es)
{
    return es == 64 ? ~0ULL : ((1ULL << es) - 1);
}

/* the bytes a register form writes: a 64-bit form clears what it does not write */
static inline void vecq_tail(uint8_t *b, int es, int count)
{
    int bytes = (count * es) / 8;
    if (bytes < 16)
        memset(b + bytes, 0, 16 - bytes);
}

static inline float vecq_f32(const uint8_t *b, int lane)
{
    float f;
    memcpy(&f, b + lane * 4, 4);
    return f;
}

static inline void vecq_pf32(uint8_t *b, int lane, float f)
{
    memcpy(b + lane * 4, &f, 4);
}

static inline double vecq_f64(const uint8_t *b, int lane)
{
    double d;
    memcpy(&d, b + lane * 8, 8);
    return d;
}

static inline void vecq_pf64(uint8_t *b, int lane, double d)
{
    memcpy(b + lane * 8, &d, 8);
}

/* the operations, as numbers the lifter picks */
enum { VQ_FMLA = 1, VQ_FMLS, VQ_FADD, VQ_FSUB, VQ_FMUL, VQ_FDIV,
       VQ_FMAX, VQ_FMIN, VQ_FMAXNM, VQ_FMINNM, VQ_FABD, VQ_FRSQRTS, VQ_FRECPS };
enum { VQ_FNEG = 1, VQ_FABS, VQ_FSQRT, VQ_FRINTM, VQ_FRINTN, VQ_FRINTP,
       VQ_FRINTZ, VQ_FRINTA, VQ_FRINTX, VQ_FRINTI, VQ_FRSQRTE, VQ_FRECPE,
       VQ_SCVTF, VQ_UCVTF, VQ_FCVTZS, VQ_FCVTZU, VQ_FCVTAS, VQ_FCVTAU,
       VQ_FCVTMS, VQ_FCVTMU, VQ_FCVTPS, VQ_FCVTPU, VQ_FCVTNS, VQ_FCVTNU };
enum { VQ_AND = 1, VQ_ORR, VQ_EOR, VQ_ORN, VQ_EON, VQ_BSL, VQ_BIT, VQ_BIF,
       VQ_NOT, VQ_NEG, VQ_ADD, VQ_SUB, VQ_SMAX, VQ_SMIN, VQ_UMAX, VQ_UMIN };
enum { VQ_CMEQ = 1, VQ_CMGT, VQ_CMGE, VQ_CMHI, VQ_CMHS, VQ_CMLO, VQ_CMLT, VQ_CMLE,
       VQ_CMTST, VQ_FCMEQ, VQ_FCMGT, VQ_FCMGE, VQ_FCMLT, VQ_FCMLE };
enum { VQ_ZIP1 = 1, VQ_ZIP2, VQ_UZP1, VQ_UZP2, VQ_TRN1, VQ_TRN2, VQ_EXT,
       VQ_REV64, VQ_REV32, VQ_REV16 };
enum { VQ_SHL = 1, VQ_SSHR, VQ_USHR, VQ_USHL };
enum { VQ_ADDP = 1, VQ_ADDV, VQ_CNT, VQ_SMAXV, VQ_UMAXV, VQ_SMINV, VQ_UMINV,
       VQ_SADDLV, VQ_UADDLV };

/* a fused multiply and add: d = addend + a * b, with either side negatable */
static inline void vecq_fma4(uint64_t *d, uint64_t *dh,
                             const uint64_t *a, const uint64_t *ah,
                             const uint64_t *b, const uint64_t *bh,
                             const uint64_t *c, const uint64_t *ch,
                             int es, int count, int neg_addend, int neg_product)
{
    uint8_t da[16], db[16], dc[16], out[16];
    vecq_in(a, ah, da);
    vecq_in(b, bh, db);
    vecq_in(c, ch, dc);
    vecq_in(d, dh, out);
    for (int i = 0; i < count; i++) {
        if (es == 32) {
            float x = vecq_f32(da, i), y = vecq_f32(db, i), z = vecq_f32(dc, i);
            if (neg_product) y = -y;
            if (neg_addend) z = -z;
            vecq_pf32(out, i, z + x * y);
        } else {
            double x = vecq_f64(da, i), y = vecq_f64(db, i), z = vecq_f64(dc, i);
            if (neg_product) y = -y;
            if (neg_addend) z = -z;
            vecq_pf64(out, i, z + x * y);
        }
    }
    vecq_tail(out, es, count);
    vecq_out(d, dh, out);
}

/* two sources and the destination, which is also an input for the fused forms */
#define VECQ_FP3(T, get, put)                                                  \
    for (int i = 0; i < count; i++) {                                          \
        T x = get(da, i), y = get(db, i), z = get(out, i), r;                  \
        switch (op) {                                                          \
        case VQ_FMLA:   r = z + x * y; break;                                  \
        case VQ_FMLS:   r = z - x * y; break;                                  \
        case VQ_FADD:   r = x + y; break;                                      \
        case VQ_FSUB:   r = x - y; break;                                      \
        case VQ_FMUL:   r = x * y; break;                                      \
        case VQ_FDIV:   r = x / y; break;                                      \
        case VQ_FMAX:   r = x > y ? x : y; break;                              \
        case VQ_FMIN:   r = x < y ? x : y; break;                              \
        case VQ_FMAXNM: r = (x != x) ? y : ((y != y) ? x : (x > y ? x : y));    \
                        break;                                                 \
        case VQ_FMINNM: r = (x != x) ? y : ((y != y) ? x : (x < y ? x : y));    \
                        break;                                                 \
        case VQ_FRSQRTS: r = (T)(((T)3.0 - x * y) * (T)0.5); break;            \
        case VQ_FRECPS:  r = (T)((T)2.0 - x * y); break;                       \
        default:        r = x > y ? (x - y) : (y - x); break;   /* fabd */     \
        }                                                                      \
        put(out, i, r);                                                        \
    }

static inline void vecq_tbl1(uint64_t *d, uint64_t *dh,
                             const uint64_t *t0, const uint64_t *t0h,
                             const uint64_t *idx, const uint64_t *idxh,
                             int nbytes)
{
    uint8_t tbl[16], id[16], out[16];
    memset(out, 0, 16);
    vecq_in(t0, t0h, tbl);
    vecq_in(idx, idxh, id);
    for (int i = 0; i < nbytes && i < 16; i++)
        out[i] = (id[i] < 16) ? tbl[id[i]] : 0;
    vecq_out(d, dh, out);
}

static inline void vecq_tbl2(uint64_t *d, uint64_t *dh,
                             const uint64_t *t0, const uint64_t *t0h,
                             const uint64_t *t1, const uint64_t *t1h,
                             const uint64_t *idx, const uint64_t *idxh,
                             int nbytes)
{
    uint8_t tbl[32], id[16], out[16];
    memset(out, 0, 16);
    vecq_in(t0, t0h, tbl);
    vecq_in(t1, t1h, tbl + 16);
    vecq_in(idx, idxh, id);
    for (int i = 0; i < nbytes && i < 16; i++)
        out[i] = (id[i] < 32) ? tbl[id[i]] : 0;
    vecq_out(d, dh, out);
}

static inline void vecq_fp3(uint64_t *d, uint64_t *dh,
                            const uint64_t *a, const uint64_t *ah,
                            const uint64_t *b, const uint64_t *bh,
                            int es, int count, int op)
{
    uint8_t da[16], db[16], out[16];
    vecq_in(a, ah, da);
    vecq_in(b, bh, db);
    vecq_in(d, dh, out);
    if (es == 32) {
        VECQ_FP3(float, vecq_f32, vecq_pf32)
    } else {
        VECQ_FP3(double, vecq_f64, vecq_pf64)
    }
    vecq_tail(out, es, count);
    vecq_out(d, dh, out);
}

#undef VECQ_FP3

/* one source: the negate, the square root, the roundings */
static inline void vecq_fp2(uint64_t *d, uint64_t *dh,
                            const uint64_t *a, const uint64_t *ah,
                            int es, int count, int op)
{
    uint8_t da[16], out[16];
    vecq_in(a, ah, da);
    for (int i = 0; i < count; i++) {
        if (es == 32) {
            if (op == VQ_SCVTF || op == VQ_UCVTF) {
                uint32_t u = (uint32_t)vecq_u(da, 32, i);
                float r = (op == VQ_SCVTF) ? (float)(int32_t)u : (float)u;
                vecq_pf32(out, i, r);
            } else if (op >= VQ_FCVTZS && op <= VQ_FCVTNU) {
                float x = vecq_f32(da, i);
                uint32_t u = 0;
                switch (op) {
                case VQ_FCVTZS: u = (uint32_t)(int32_t)x; break;
                case VQ_FCVTZU: u = (uint32_t)(x < 0.0f ? 0.0f : x); break;
                case VQ_FCVTAS: u = (uint32_t)(int32_t)roundf(x); break;
                case VQ_FCVTAU: u = (uint32_t)(x < 0.0f ? 0.0f : roundf(x)); break;
                case VQ_FCVTMS: u = (uint32_t)(int32_t)floorf(x); break;
                case VQ_FCVTMU: u = (uint32_t)(x < 0.0f ? 0.0f : floorf(x)); break;
                case VQ_FCVTPS: u = (uint32_t)(int32_t)ceilf(x); break;
                case VQ_FCVTPU: u = (uint32_t)(x < 0.0f ? 0.0f : ceilf(x)); break;
                case VQ_FCVTNS: u = (uint32_t)(int32_t)nearbyintf(x); break;
                default:        u = (uint32_t)(x < 0.0f ? 0.0f : nearbyintf(x)); break;
                }
                vecq_put(out, 32, i, u);
            } else {
                float x = vecq_f32(da, i), r;
                switch (op) {
                case VQ_FNEG:   r = -x; break;
                case VQ_FABS:   r = x < 0 ? -x : x; break;
                case VQ_FSQRT:  r = sqrtf(x); break;
                case VQ_FRINTM: r = floorf(x); break;
                case VQ_FRINTN: r = nearbyintf(x); break;
                case VQ_FRINTP: r = ceilf(x); break;
                case VQ_FRINTZ: r = truncf(x); break;
                case VQ_FRINTX: r = rintf(x); break;
                case VQ_FRINTI: r = rintf(x); break;
                case VQ_FRSQRTE: r = (x > 0.0f) ? (1.0f / sqrtf(x)) : 0.0f; break;
                case VQ_FRECPE:  r = (x != 0.0f) ? (1.0f / x) : 0.0f; break;
                default:        r = roundf(x); break;
                }
                vecq_pf32(out, i, r);
            }
        } else {
            if (op == VQ_SCVTF || op == VQ_UCVTF) {
                uint64_t u = vecq_u(da, 64, i);
                double r = (op == VQ_SCVTF) ? (double)(int64_t)u : (double)u;
                vecq_pf64(out, i, r);
            } else if (op >= VQ_FCVTZS && op <= VQ_FCVTNU) {
                double x = vecq_f64(da, i);
                uint64_t u = 0;
                switch (op) {
                case VQ_FCVTZS: u = (uint64_t)(int64_t)x; break;
                case VQ_FCVTZU: u = (uint64_t)(x < 0.0 ? 0.0 : x); break;
                case VQ_FCVTAS: u = (uint64_t)(int64_t)round(x); break;
                case VQ_FCVTAU: u = (uint64_t)(x < 0.0 ? 0.0 : round(x)); break;
                case VQ_FCVTMS: u = (uint64_t)(int64_t)floor(x); break;
                case VQ_FCVTMU: u = (uint64_t)(x < 0.0 ? 0.0 : floor(x)); break;
                case VQ_FCVTPS: u = (uint64_t)(int64_t)ceil(x); break;
                case VQ_FCVTPU: u = (uint64_t)(x < 0.0 ? 0.0 : ceil(x)); break;
                case VQ_FCVTNS: u = (uint64_t)(int64_t)nearbyint(x); break;
                default:        u = (uint64_t)(x < 0.0 ? 0.0 : nearbyint(x)); break;
                }
                vecq_put(out, 64, i, u);
            } else {
                double x = vecq_f64(da, i), r;
                switch (op) {
                case VQ_FNEG:   r = -x; break;
                case VQ_FABS:   r = x < 0 ? -x : x; break;
                case VQ_FSQRT:  r = sqrt(x); break;
                case VQ_FRINTM: r = floor(x); break;
                case VQ_FRINTN: r = nearbyint(x); break;
                case VQ_FRINTP: r = ceil(x); break;
                case VQ_FRINTZ: r = trunc(x); break;
                case VQ_FRINTX: r = rint(x); break;
                case VQ_FRINTI: r = rint(x); break;
                case VQ_FRSQRTE: r = (x > 0.0) ? (1.0 / sqrt(x)) : 0.0; break;
                case VQ_FRECPE:  r = (x != 0.0) ? (1.0 / x) : 0.0; break;
                default:        r = round(x); break;
                }
                vecq_pf64(out, i, r);
            }
        }
    }
    vecq_tail(out, es, count);
    vecq_out(d, dh, out);
}

/* the bitwise forms and the integer arithmetic, lane by lane */
static inline void vecq_int3(uint64_t *d, uint64_t *dh,
                             const uint64_t *a, const uint64_t *ah,
                             const uint64_t *b, const uint64_t *bh,
                             int es, int count, int op)
{
    uint8_t da[16], db[16], out[16];
    uint64_t mask = vecq_mask(es);
    vecq_in(a, ah, da);
    vecq_in(b, bh, db);
    vecq_in(d, dh, out);
    for (int i = 0; i < count; i++) {
        uint64_t x = vecq_u(da, es, i), y = vecq_u(db, es, i);
        uint64_t z = vecq_u(out, es, i), r;
        switch (op) {
        case VQ_AND:  r = x & y; break;
        case VQ_ORR:  r = x | y; break;
        case VQ_EOR:  r = x ^ y; break;
        case VQ_ORN:  r = x | ~y; break;
        case VQ_EON:  r = x ^ ~y; break;
        case VQ_BSL:  r = (z & x) | (~z & y); break;
        case VQ_BIT:  r = (z & ~y) | (x & y); break;
        case VQ_BIF:  r = (z & y) | (x & ~y); break;
        case VQ_NOT:  r = ~x; break;
        case VQ_NEG:  r = (uint64_t)(0 - x); break;
        case VQ_ADD:  r = x + y; break;
        case VQ_SUB:  r = x - y; break;
        case VQ_SMAX: r = (int64_t)x > (int64_t)y ? x : y; break;
        case VQ_SMIN: r = (int64_t)x < (int64_t)y ? x : y; break;
        case VQ_UMAX: r = x > y ? x : y; break;
        default:      r = x < y ? x : y; break;
        }
        vecq_put(out, es, i, r & mask);
    }
    vecq_tail(out, es, count);
    vecq_out(d, dh, out);
}

/* the comparison of two registers, or of one against zero when b is NULL: every lane
   of the result is all ones where the test holds, zero where it does not */
static inline void vecq_cmp(uint64_t *d, uint64_t *dh,
                            const uint64_t *a, const uint64_t *ah,
                            const uint64_t *b, const uint64_t *bh,
                            int es, int count, int op)
{
    uint8_t da[16], db[16], out[16];
    vecq_in(a, ah, da);
    memset(db, 0, sizeof db);
    if (b)
        vecq_in(b, bh, db);
    memset(out, 0, sizeof out);
    for (int i = 0; i < count; i++) {
        int yes = 0;
        if (op >= VQ_FCMEQ) {
            double x = (es == 32) ? vecq_f32(da, i) : vecq_f64(da, i);
            double y = (es == 32) ? vecq_f32(db, i) : vecq_f64(db, i);
            switch (op) {
            case VQ_FCMEQ: yes = (x == y); break;
            case VQ_FCMGT: yes = (x > y); break;
            case VQ_FCMGE: yes = (x >= y); break;
            case VQ_FCMLT: yes = (x < y); break;
            default:       yes = (x <= y); break;      /* fcmle */
            }
        } else {
            uint64_t x = vecq_u(da, es, i), y = vecq_u(db, es, i);
            int64_t sx = vecq_s(da, es, i), sy = vecq_s(db, es, i);
            switch (op) {
            case VQ_CMEQ: yes = (x == y); break;
            case VQ_CMGT: yes = (sx > sy); break;
            case VQ_CMGE: yes = (sx >= sy); break;
            case VQ_CMHI: yes = (x > y); break;
            case VQ_CMHS: yes = (x >= y); break;
            case VQ_CMLO: yes = (x < y); break;
            case VQ_CMTST: yes = ((x & y) != 0); break;
            case VQ_CMLT: yes = (sx < sy); break;
            default:      yes = (sx <= sy); break;      /* cmle */
            }
        }
        if (yes)
            vecq_put(out, es, i, vecq_mask(es));
    }
    vecq_out(d, dh, out);
}

/* the lane shuffles: zip/uzp/trn take the lanes by their place, ext takes bytes,
   rev turns the lanes of every 64/32/16-bit group around */
static inline void vecq_perm(uint64_t *d, uint64_t *dh,
                             const uint64_t *a, const uint64_t *ah,
                             const uint64_t *b, const uint64_t *bh,
                             int es, int count, int op, int imm)
{
    uint8_t da[16], db[16], out[16];
    int half = count / 2;
    if (half < 1)
        half = 1;
    vecq_in(a, ah, da);
    vecq_in(b, bh, db);
    memset(out, 0, sizeof out);
    switch (op) {
    case VQ_EXT: {
        int n = (count == 8) ? 8 : 16;
        uint8_t both[32];
        memcpy(both, da, (size_t)n);
        memcpy(both + n, db, (size_t)n);
        memcpy(out, both + (imm & (n - 1)), (size_t)n);
        break;
    }
    case VQ_ZIP1:
        for (int i = 0; i < half; i++) {
            vecq_put(out, es, 2 * i, vecq_u(da, es, i));
            vecq_put(out, es, 2 * i + 1, vecq_u(db, es, i));
        }
        break;
    case VQ_ZIP2:
        for (int i = 0; i < half; i++) {
            vecq_put(out, es, 2 * i, vecq_u(da, es, half + i));
            vecq_put(out, es, 2 * i + 1, vecq_u(db, es, half + i));
        }
        break;
    case VQ_UZP1:
        for (int i = 0; i < half; i++) {
            vecq_put(out, es, i, vecq_u(da, es, 2 * i));
            vecq_put(out, es, half + i, vecq_u(db, es, 2 * i));
        }
        break;
    case VQ_UZP2:
        for (int i = 0; i < half; i++) {
            vecq_put(out, es, i, vecq_u(da, es, 2 * i + 1));
            vecq_put(out, es, half + i, vecq_u(db, es, 2 * i + 1));
        }
        break;
    case VQ_TRN1:
        for (int i = 0; i < half; i++) {
            vecq_put(out, es, 2 * i, vecq_u(da, es, 2 * i));
            vecq_put(out, es, 2 * i + 1, vecq_u(db, es, 2 * i));
        }
        break;
    case VQ_TRN2:
        for (int i = 0; i < half; i++) {
            vecq_put(out, es, 2 * i, vecq_u(da, es, 2 * i + 1));
            vecq_put(out, es, 2 * i + 1, vecq_u(db, es, 2 * i + 1));
        }
        break;
    default: {
        /* rev64/rev32/rev16: the lanes of every group turned around */
        int group = op == VQ_REV64 ? 64 : (op == VQ_REV32 ? 32 : 16);
        int per = group / es;
        if (per < 1)
            per = 1;
        for (int g = 0; g * per < count; g++)
            for (int i = 0; i < per; i++)
                vecq_put(out, es, g * per + i,
                         vecq_u(da, es, g * per + (per - 1 - i)));
        break;
    }
    }
    vecq_tail(out, es, count);
    vecq_out(d, dh, out);
}

/* xtn/xtn2: the lanes of the source narrowed to half their width. es is the size of
   the source lane and count the number of them; xtn writes the low half of the
   destination and clears the rest, xtn2 keeps the low half and writes the high. */
static inline void vecq_narrow(uint64_t *d, uint64_t *dh,
                               const uint64_t *a, const uint64_t *ah,
                               int es, int count, int high)
{
    uint8_t da[16], out[16];
    int des = es / 2;
    vecq_in(a, ah, da);
    if (high)
        vecq_in(d, dh, out);
    else
        memset(out, 0, sizeof out);
    for (int i = 0; i < count; i++)
        vecq_put(out, des, (high ? count : 0) + i, vecq_u(da, es, i));
    if (high)
        vecq_tail(out, des, 2 * count);
    vecq_out(d, dh, out);
}

/* sshll/ushll: the lanes widened to twice their width, then shifted left */
static inline void vecq_widen(uint64_t *d, uint64_t *dh,
                              const uint64_t *a, const uint64_t *ah,
                              int es, int count, int shift, int sign, int high)
{
    uint8_t da[16], out[16];
    int des = es * 2, base = high ? count : 0;
    vecq_in(a, ah, da);
    memset(out, 0, sizeof out);
    for (int i = 0; i < count; i++) {
        uint64_t r = sign ? (uint64_t)(vecq_s(da, es, base + i) << shift)
                          : (vecq_u(da, es, base + i) << shift);
        vecq_put(out, des, i, r & vecq_mask(des));
    }
    vecq_out(d, dh, out);
}

/* shl/sshr/ushr take their amount from the instruction (imm); ushl takes one per
   lane from the second register, and a negative amount shifts the other way */
static inline void vecq_shift(uint64_t *d, uint64_t *dh,
                              const uint64_t *a, const uint64_t *ah,
                              const uint64_t *b, const uint64_t *bh,
                              int es, int count, int op, int imm)
{
    uint8_t da[16], db[16], out[16];
    uint64_t mask = vecq_mask(es);
    vecq_in(a, ah, da);
    memset(db, 0, sizeof db);
    if (b)
        vecq_in(b, bh, db);
    memset(out, 0, sizeof out);
    for (int i = 0; i < count; i++) {
        int amount = imm;
        if (op == VQ_USHL)
            amount = (int)vecq_s(db, es, i);
        uint64_t x = vecq_u(da, es, i), r = 0;
        if (op == VQ_SHL) {
            r = (amount >= es || amount < 0) ? 0 : ((x << amount) & mask);
        } else if (op == VQ_SSHR) {
            int64_t sx = vecq_s(da, es, i);
            if (amount >= es)
                r = (uint64_t)(sx < 0 ? -1 : 0);
            else if (amount >= 0)
                r = (uint64_t)(sx >> amount);
            r &= mask;
        } else if (amount > 0 && op == VQ_USHL) {
            r = (amount >= es) ? 0 : ((x << amount) & mask);
        } else {
            int right = (op == VQ_USHR) ? amount : -amount;
            r = (right <= 0) ? x : (right >= es ? 0 : (x >> right));
            r &= mask;
        }
        vecq_put(out, es, i, r);
    }
    vecq_tail(out, es, count);
    vecq_out(d, dh, out);
}

/* addp: the neighbouring lanes added in pairs; addv: all the lanes added into lane 0;
   cnt: the number of set bits of every byte */
static inline void vecq_reduce(uint64_t *d, uint64_t *dh,
                               const uint64_t *a, const uint64_t *ah,
                               const uint64_t *b, const uint64_t *bh,
                               int es, int count, int op)
{
    uint8_t da[16], db[16], out[16];
    int half = count / 2;
    uint64_t mask = vecq_mask(es);
    vecq_in(a, ah, da);
    if (b)
        vecq_in(b, bh, db);
    else
        memcpy(db, da, 16);
    memset(out, 0, sizeof out);
    if (op == VQ_CNT) {
        for (int i = 0; i < count; i++)
            out[i] = (uint8_t)__builtin_popcount(da[i]);
    } else if (op == VQ_ADDV) {
        uint64_t sum = 0;
        for (int i = 0; i < count; i++)
            sum += vecq_u(da, es, i);
        vecq_put(out, es, 0, sum & mask);
    } else if (op == VQ_SADDLV || op == VQ_UADDLV) {
        /* the sum of the lanes, in a lane of twice the width */
        __int128 sum = 0;
        for (int i = 0; i < count; i++)
            sum += (op == VQ_SADDLV) ? (__int128)vecq_s(da, es, i)
                                     : (__int128)vecq_u(da, es, i);
        memcpy(out, &sum, 2 * es / 8);
    } else if (op >= VQ_SMAXV && op <= VQ_UMINV) {
        /* the largest or the smallest of the lanes, in lane 0 */
        int64_t sr = vecq_s(da, es, 0);
        uint64_t ur = vecq_u(da, es, 0);
        for (int i = 1; i < count; i++) {
            int64_t s = vecq_s(da, es, i);
            uint64_t u = vecq_u(da, es, i);
            switch (op) {
            case VQ_SMAXV: if (s > sr) sr = s; break;
            case VQ_SMINV: if (s < sr) sr = s; break;
            case VQ_UMAXV: if (u > ur) ur = u; break;
            default:       if (u < ur) ur = u; break;
            }
        }
        vecq_put(out, es, 0,
                 (op == VQ_SMAXV || op == VQ_SMINV) ? (uint64_t)sr & mask : ur & mask);
    } else {
        for (int i = 0; i < half; i++) {
            vecq_put(out, es, i,
                     (vecq_u(da, es, 2 * i) + vecq_u(da, es, 2 * i + 1)) & mask);
            vecq_put(out, es, half + i,
                     (vecq_u(db, es, 2 * i) + vecq_u(db, es, 2 * i + 1)) & mask);
        }
    }
    vecq_tail(out, es, count);
    vecq_out(d, dh, out);
}

/* one lane copied into every lane */
static inline void vecq_dup_lane(uint64_t *d, uint64_t *dh,
                                 const uint64_t *a, const uint64_t *ah,
                                 int es, int count, int lane)
{
    uint8_t da[16];
    vecq_in(a, ah, da);
    uint64_t v = vecq_u(da, es, lane % vecq_lanes(es));
    memset(da, 0, sizeof da);
    for (int i = 0; i < count; i++)
        vecq_put(da, es, i, v);
    vecq_out(d, dh, da);
}

static inline void vecq_dup_gp(uint64_t *d, uint64_t *dh, uint64_t value, int es, int count)
{
    uint8_t out[16];
    memset(out, 0, sizeof out);
    for (int i = 0; i < count; i++)
        vecq_put(out, es, i, value);
    vecq_out(d, dh, out);
}

static inline void vecq_ins_lane(uint64_t *d, uint64_t *dh, uint64_t value, int es, int lane)
{
    uint8_t out[16];
    vecq_in(d, dh, out);
    vecq_put(out, es, lane % vecq_lanes(es), value);
    vecq_out(d, dh, out);
}

static inline uint64_t vecq_get_lane(const uint64_t *a, const uint64_t *ah, int es, int lane)
{
    uint8_t da[16];
    vecq_in(a, ah, da);
    return vecq_u(da, es, lane % vecq_lanes(es));
}

/* ---- the saturating forms ----

   sqadd/uqadd/sqsub/uqsub clip the result to the range of the lane instead of
   wrapping around it. The signed and the unsigned forms differ only in that range. */
enum { VQ_SQADD = 1, VQ_UQADD, VQ_SQSUB, VQ_UQSUB };

static inline void vecq_sat3(uint64_t *d, uint64_t *dh,
                             const uint64_t *a, const uint64_t *ah,
                             const uint64_t *b, const uint64_t *bh,
                             int es, int count, int op)
{
    uint8_t da[16], db[16], out[16];
    int sign = (op == VQ_SQADD || op == VQ_SQSUB);
    int sub = (op == VQ_SQSUB || op == VQ_UQSUB);
    __int128 lo, hi;
    vecq_in(a, ah, da);
    vecq_in(b, bh, db);
    vecq_in(d, dh, out);
    if (sign) {
        lo = -((__int128)1 << (es - 1));
        hi = ((__int128)1 << (es - 1)) - 1;
    } else {
        lo = 0;
        hi = ((__int128)1 << es) - 1;
    }
    for (int i = 0; i < count; i++) {
        __int128 x = sign ? (__int128)vecq_s(da, es, i) : (__int128)vecq_u(da, es, i);
        __int128 y = sign ? (__int128)vecq_s(db, es, i) : (__int128)vecq_u(db, es, i);
        __int128 r = sub ? x - y : x + y;
        if (r < lo)
            r = lo;
        if (r > hi)
            r = hi;
        vecq_put(out, es, i, (uint64_t)r & vecq_mask(es));
    }
    vecq_tail(out, es, count);
    vecq_out(d, dh, out);
}

/* the absolute difference of two registers: uabd and sabd */
enum { VQ_UABD = 1, VQ_SABD };

static inline void vecq_abd3(uint64_t *d, uint64_t *dh,
                             const uint64_t *a, const uint64_t *ah,
                             const uint64_t *b, const uint64_t *bh,
                             int es, int count, int op)
{
    uint8_t da[16], db[16], out[16];
    vecq_in(a, ah, da);
    vecq_in(b, bh, db);
    vecq_in(d, dh, out);
    for (int i = 0; i < count; i++) {
        uint64_t r;
        if (op == VQ_SABD) {
            int64_t x = vecq_s(da, es, i), y = vecq_s(db, es, i);
            r = (uint64_t)(x > y ? x - y : y - x);
        } else {
            uint64_t x = vecq_u(da, es, i), y = vecq_u(db, es, i);
            r = x > y ? x - y : y - x;
        }
        vecq_put(out, es, i, r & vecq_mask(es));
    }
    vecq_tail(out, es, count);
    vecq_out(d, dh, out);
}

/* usra/ssra: the shifted source added into the destination, lane by lane */
enum { VQ_USRA = 1, VQ_SSRA };

static inline void vecq_sra(uint64_t *d, uint64_t *dh,
                            const uint64_t *a, const uint64_t *ah,
                            int es, int count, int op, int imm)
{
    uint8_t da[16], out[16];
    uint64_t mask = vecq_mask(es);
    vecq_in(a, ah, da);
    vecq_in(d, dh, out);
    for (int i = 0; i < count; i++) {
        uint64_t x = vecq_u(da, es, i), r;
        if (op == VQ_SSRA) {
            int64_t sx = vecq_s(da, es, i);
            r = (uint64_t)(imm >= es ? (sx < 0 ? -1 : 0) : (sx >> imm));
        } else {
            r = imm >= es ? 0 : (x >> imm);
        }
        r = (r + vecq_u(out, es, i)) & mask;
        vecq_put(out, es, i, r);
    }
    vecq_tail(out, es, count);
    vecq_out(d, dh, out);
}

/* sqrshrn and the forms around it: shift right, round, narrow to half the width and
   clip to the narrower range. The "2" forms write the upper half of the destination. */
enum { VQ_SQRSHRN = 1, VQ_SQRSHRN2, VQ_UQRSHRN, VQ_UQRSHRN2,
       VQ_SQSHRN, VQ_SQSHRN2, VQ_UQSHRN, VQ_UQSHRN2,
       VQ_SHRN, VQ_SHRN2, VQ_RSHRN, VQ_RSHRN2 };

static inline void vecq_shrn(uint64_t *d, uint64_t *dh,
                             const uint64_t *a, const uint64_t *ah,
                             int es, int count, int op, int imm)
{
    uint8_t da[16], out[16];
    int high = op == VQ_SQRSHRN2 || op == VQ_UQRSHRN2 || op == VQ_SQSHRN2 ||
               op == VQ_UQSHRN2 || op == VQ_SHRN2 || op == VQ_RSHRN2;
    int sign = op == VQ_SQRSHRN || op == VQ_SQRSHRN2 || op == VQ_SQSHRN ||
               op == VQ_SQSHRN2 || op == VQ_SHRN || op == VQ_SHRN2 ||
               op == VQ_RSHRN || op == VQ_RSHRN2;
    int round = op == VQ_SQRSHRN || op == VQ_SQRSHRN2 || op == VQ_UQRSHRN ||
                op == VQ_UQRSHRN2 || op == VQ_RSHRN || op == VQ_RSHRN2;
    int sat = op == VQ_SQRSHRN || op == VQ_SQRSHRN2 || op == VQ_UQRSHRN ||
              op == VQ_UQRSHRN2 || op == VQ_SQSHRN || op == VQ_SQSHRN2 ||
              op == VQ_UQSHRN || op == VQ_UQSHRN2;
    int des = es / 2, byte = (high ? count : 0);
    vecq_in(a, ah, da);
    if (high)
        vecq_in(d, dh, out);
    else
        memset(out, 0, sizeof out);
    for (int i = 0; i < count; i++) {
        __int128 v = sign ? (__int128)vecq_s(da, es, i) : (__int128)vecq_u(da, es, i);
        if (round && imm > 0)
            v += (__int128)1 << (imm - 1);
        v >>= imm;
        if (sat) {
            __int128 lo = sign ? -((__int128)1 << (des - 1)) : 0;
            __int128 hi = sign ? (((__int128)1 << (des - 1)) - 1)
                              : (((__int128)1 << des) - 1);
            if (v < lo)
                v = lo;
            if (v > hi)
                v = hi;
        }
        memcpy(out + (byte + i) * (des / 8), &v, des / 8);
    }
    if (high)
        vecq_tail(out, des, 2 * count);
    vecq_out(d, dh, out);
}

/* smull/umull and their "2" forms: the product of two lanes of half the width, in a
   lane of the destination. The "2" forms read the upper half of the sources. */
enum { VQ_SMULL = 1, VQ_UMULL };

static inline void vecq_mull(uint64_t *d, uint64_t *dh,
                             const uint64_t *a, const uint64_t *ah,
                             const uint64_t *b, const uint64_t *bh,
                             int es, int count, int op, int high)
{
    uint8_t da[16], db[16], out[16];
    int des = es * 2, base = high ? count : 0;
    vecq_in(a, ah, da);
    vecq_in(b, bh, db);
    memset(out, 0, sizeof out);
    for (int i = 0; i < count; i++) {
        __int128 r;
        if (op == VQ_SMULL)
            r = (__int128)vecq_s(da, es, base + i) *
                (__int128)vecq_s(db, es, base + i);
        else
            r = (__int128)vecq_u(da, es, base + i) *
                (__int128)vecq_u(db, es, base + i);
        memcpy(out + i * (des / 8), &r, des / 8);
    }
    vecq_out(d, dh, out);
}

/* pmull: the carryless product of two lanes, used by the checksums. */
static inline void vecq_pmull(uint64_t *d, uint64_t *dh,
                              const uint64_t *a, const uint64_t *ah,
                              const uint64_t *b, const uint64_t *bh,
                              int es, int count, int high)
{
    uint8_t da[16], db[16], out[16];
    int des = es * 2, base = high ? count : 0;
    vecq_in(a, ah, da);
    vecq_in(b, bh, db);
    memset(out, 0, sizeof out);
    for (int i = 0; i < count; i++) {
        uint64_t x = vecq_u(da, es, base + i), y = vecq_u(db, es, base + i);
        unsigned __int128 r = 0;
        for (int bit = 0; bit < es; bit++)
            if ((y >> bit) & 1)
                r ^= (unsigned __int128)x << bit;
        memcpy(out + i * (des / 8), &r, des / 8);
    }
    vecq_out(d, dh, out);
}

/* fcvtn: the double-precision lanes narrowed to single precision */
static inline void vecq_fcvtn(uint64_t *d, uint64_t *dh,
                               const uint64_t *a, const uint64_t *ah, int count)
{
    uint8_t da[16], out[16];
    vecq_in(a, ah, da);
    memset(out, 0, sizeof out);
    for (int i = 0; i < count; i++)
        vecq_pf32(out, i, (float)vecq_f64(da, i));
    vecq_out(d, dh, out);
}

/* fcvtl: the floating point lanes widened to the next size. Only single to double is
   supported; half precision is not a type this runtime has. */
static inline void vecq_fcvtl(uint64_t *d, uint64_t *dh,
                              const uint64_t *a, const uint64_t *ah,
                              int es, int count, int high)
{
    uint8_t da[16], out[16];
    int base = high ? count : 0;
    vecq_in(a, ah, da);
    memset(out, 0, sizeof out);
    for (int i = 0; i < count; i++)
        vecq_pf64(out, i, (double)vecq_f32(da, base + i));
    vecq_out(d, dh, out);
}

/* uaddl/saddl: the lanes widened and added. The sources' lanes are half as wide. */
static inline void vecq_addl(uint64_t *d, uint64_t *dh,
                             const uint64_t *a, const uint64_t *ah,
                             const uint64_t *b, const uint64_t *bh,
                             int es, int count, int sign, int high)
{
    uint8_t da[16], db[16], out[16];
    int des = es * 2, base = high ? count : 0;
    vecq_in(a, ah, da);
    vecq_in(b, bh, db);
    memset(out, 0, sizeof out);
    for (int i = 0; i < count; i++) {
        __int128 x = sign ? (__int128)vecq_s(da, es, base + i)
                          : (__int128)vecq_u(da, es, base + i);
        __int128 y = sign ? (__int128)vecq_s(db, es, base + i)
                          : (__int128)vecq_u(db, es, base + i);
        __int128 r = x + y;
        memcpy(out + i * (des / 8), &r, des / 8);
    }
    vecq_out(d, dh, out);
}

/* uabdl/sabdl: the absolute difference of the lanes, widened */
static inline void vecq_abdl(uint64_t *d, uint64_t *dh,
                             const uint64_t *a, const uint64_t *ah,
                             const uint64_t *b, const uint64_t *bh,
                             int es, int count, int sign, int high)
{
    uint8_t da[16], db[16], out[16];
    int des = es * 2, base = high ? count : 0;
    vecq_in(a, ah, da);
    vecq_in(b, bh, db);
    memset(out, 0, sizeof out);
    for (int i = 0; i < count; i++) {
        __int128 x = sign ? (__int128)vecq_s(da, es, base + i)
                          : (__int128)vecq_u(da, es, base + i);
        __int128 y = sign ? (__int128)vecq_s(db, es, base + i)
                          : (__int128)vecq_u(db, es, base + i);
        __int128 r = x > y ? x - y : y - x;
        memcpy(out + i * (des / 8), &r, des / 8);
    }
    vecq_out(d, dh, out);
}

/* smlal/umlal: the product of the lanes added into the wider destination */
static inline void vecq_mlal(uint64_t *d, uint64_t *dh,
                             const uint64_t *a, const uint64_t *ah,
                             const uint64_t *b, const uint64_t *bh,
                             int es, int count, int sign, int high)
{
    uint8_t da[16], db[16], out[16];
    int des = es * 2, base = high ? count : 0;
    vecq_in(a, ah, da);
    vecq_in(b, bh, db);
    vecq_in(d, dh, out);
    for (int i = 0; i < count; i++) {
        __int128 x = sign ? (__int128)vecq_s(da, es, base + i)
                          : (__int128)vecq_u(da, es, base + i);
        __int128 y = sign ? (__int128)vecq_s(db, es, base + i)
                          : (__int128)vecq_u(db, es, base + i);
        __int128 acc;
        memcpy(&acc, out + i * (des / 8), des / 8);
        acc += x * y;
        memcpy(out + i * (des / 8), &acc, des / 8);
    }
    vecq_out(d, dh, out);
}

/* uhadd/shadd: the mean of the two lanes, rounded half up when asked */
static inline void vecq_hadd(uint64_t *d, uint64_t *dh,
                             const uint64_t *a, const uint64_t *ah,
                             const uint64_t *b, const uint64_t *bh,
                             int es, int count, int round)
{
    uint8_t da[16], db[16], out[16];
    uint64_t mask = vecq_mask(es);
    vecq_in(a, ah, da);
    vecq_in(b, bh, db);
    vecq_in(d, dh, out);
    for (int i = 0; i < count; i++) {
        uint64_t x = vecq_u(da, es, i), y = vecq_u(db, es, i);
        vecq_put(out, es, i, ((x + y + (round ? 1 : 0)) >> 1) & mask);
    }
    vecq_tail(out, es, count);
    vecq_out(d, dh, out);
}

/* crc32 and crc32c: the checksum of the bytes of the value. poly_c picks the
   Castagnoli polynomial, which the "c" forms use. */
static inline uint32_t vecq_crc32(uint32_t crc, uint64_t data, int bits, int poly_c)
{
    uint32_t poly = poly_c ? 0x82f63b78u : 0xedb88320u;
    for (int i = 0; i < bits / 8; i++) {
        crc ^= (uint8_t)(data >> (8 * i));
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (poly & (0u - (crc & 1)));
    }
    return crc;
}

/* the bitwise forms with a constant: the value of the constant sits in every lane */
enum { VQ_IMM_AND = 1, VQ_IMM_ORR, VQ_IMM_EOR, VQ_IMM_BIC };

static inline void vecq_int_imm(uint64_t *d, uint64_t *dh,
                                const uint64_t *a, const uint64_t *ah,
                                uint64_t value, int es, int count, int op)
{
    uint8_t da[16], out[16];
    uint64_t mask = vecq_mask(es), c = value & mask;
    vecq_in(a, ah, da);
    memset(out, 0, sizeof out);
    for (int i = 0; i < count; i++) {
        uint64_t x = vecq_u(da, es, i), r;
        switch (op) {
        case VQ_IMM_AND: r = x & c; break;
        case VQ_IMM_ORR: r = x | c; break;
        case VQ_IMM_EOR: r = x ^ c; break;
        default:         r = x & ~c; break;      /* bic */
        }
        vecq_put(out, es, i, r & mask);
    }
    vecq_tail(out, es, count);
    vecq_out(d, dh, out);
}

/* ---- the crypto extensions ----

   The AES rounds work on the 16 bytes of the register in the order the algorithm
   names them: byte 0 is the top left of the state. The S-box is computed from the
   inverse in the field rather than kept in a table, and the inverse S-box undoes the
   affine step and then inverts. */

static inline uint8_t vecq_gf_mul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1)
            r ^= a;
        b >>= 1;
        a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1b : 0));
    }
    return r;
}

static inline uint8_t vecq_rotl8(uint8_t x, int n)
{
    return (uint8_t)((x << n) | (x >> (8 - n)));
}

static inline uint8_t vecq_sbox(uint8_t x)
{
    uint8_t inv, r;
    if (x == 0) {
        inv = 0;
    } else {
        /* x^254, the inverse in the field */
        uint8_t p = x, e = 254, acc = 1;
        while (e) {
            if (e & 1)
                acc = vecq_gf_mul(acc, p);
            p = vecq_gf_mul(p, p);
            e >>= 1;
        }
        inv = acc;
    }
    r = (uint8_t)(inv ^ vecq_rotl8(inv, 1) ^ vecq_rotl8(inv, 2) ^
                  vecq_rotl8(inv, 3) ^ vecq_rotl8(inv, 4));
    return (uint8_t)(r ^ 0x63);
}

static inline uint8_t vecq_isbox(uint8_t y)
{
    /* undo the affine step: b = rotl(y,1) ^ rotl(y,3) ^ rotl(y,6) ^ 0x05 */
    uint8_t b = (uint8_t)(vecq_rotl8(y, 1) ^ vecq_rotl8(y, 3) ^
                          vecq_rotl8(y, 6) ^ 0x05);
    if (b == 0)
        return 0;
    uint8_t p = b, e = 254, acc = 1;
    while (e) {
        if (e & 1)
            acc = vecq_gf_mul(acc, p);
        p = vecq_gf_mul(p, p);
        e >>= 1;
    }
    return acc;
}

static inline void vecq_aes_mix(uint8_t *b, int inverse)
{
    for (int c = 0; c < 4; c++) {
        uint8_t a0 = b[4 * c], a1 = b[4 * c + 1], a2 = b[4 * c + 2], a3 = b[4 * c + 3];
        if (!inverse) {
            b[4 * c]     = (uint8_t)(vecq_gf_mul(a0, 2) ^ vecq_gf_mul(a1, 3) ^ a2 ^ a3);
            b[4 * c + 1] = (uint8_t)(a0 ^ vecq_gf_mul(a1, 2) ^ vecq_gf_mul(a2, 3) ^ a3);
            b[4 * c + 2] = (uint8_t)(a0 ^ a1 ^ vecq_gf_mul(a2, 2) ^ vecq_gf_mul(a3, 3));
            b[4 * c + 3] = (uint8_t)(vecq_gf_mul(a0, 3) ^ a1 ^ a2 ^ vecq_gf_mul(a3, 2));
        } else {
            b[4 * c]     = (uint8_t)(vecq_gf_mul(a0, 14) ^ vecq_gf_mul(a1, 11) ^
                                     vecq_gf_mul(a2, 13) ^ vecq_gf_mul(a3, 9));
            b[4 * c + 1] = (uint8_t)(vecq_gf_mul(a0, 9) ^ vecq_gf_mul(a1, 14) ^
                                     vecq_gf_mul(a2, 11) ^ vecq_gf_mul(a3, 13));
            b[4 * c + 2] = (uint8_t)(vecq_gf_mul(a0, 13) ^ vecq_gf_mul(a1, 9) ^
                                     vecq_gf_mul(a2, 14) ^ vecq_gf_mul(a3, 11));
            b[4 * c + 3] = (uint8_t)(vecq_gf_mul(a0, 11) ^ vecq_gf_mul(a1, 13) ^
                                     vecq_gf_mul(a2, 9) ^ vecq_gf_mul(a3, 14));
        }
    }
}

static inline void vecq_aes_rows(uint8_t *b, int inverse)
{
    uint8_t t[16];
    memcpy(t, b, 16);
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            int k = inverse ? (c - r + 4) % 4 : (c + r) % 4;
            b[4 * c + r] = t[4 * k + r];
        }
}

static inline void vecq_aes_bytes(uint8_t *b, int inverse)
{
    for (int i = 0; i < 16; i++)
        b[i] = inverse ? vecq_isbox(b[i]) : vecq_sbox(b[i]);
}

/* aese/aesd: the state xor the key, then the round. aesmc/aesimc: the mixing alone. */
static inline void vecq_aes(uint64_t *d, uint64_t *dh,
                            const uint64_t *a, const uint64_t *ah,
                            const uint64_t *b, const uint64_t *bh,
                            int inverse, int add_key)
{
    uint8_t da[16], db[16], out[16];
    /* aese/aesd read the state from the destination, which is also written */
    if (a)
        vecq_in(a, ah, da);
    else
        vecq_in(d, dh, da);
    memset(db, 0, sizeof db);
    if (b)
        vecq_in(b, bh, db);
    if (add_key) {
        for (int i = 0; i < 16; i++)
            da[i] ^= db[i];
        vecq_aes_bytes(da, inverse);
        vecq_aes_rows(da, inverse);
    } else {
        vecq_aes_mix(da, inverse);
    }
    memcpy(out, da, 16);
    vecq_out(d, dh, out);
}

/* the SHA-1 and SHA-256 rounds, over the four 32-bit words of the register */
static inline uint32_t vecq_ror32(uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

static inline uint32_t vecq_rol32(uint32_t x, int n)
{
    return (x << n) | (x >> (32 - n));
}

static inline uint32_t vecq_w(const uint8_t *b, int i)
{
    uint32_t v;
    memcpy(&v, b + 4 * i, 4);
    return v;
}

static inline void vecq_pw(uint8_t *b, int i, uint32_t v)
{
    memcpy(b + 4 * i, &v, 4);
}

static inline uint32_t vecq_sha_ch(uint32_t x, uint32_t y, uint32_t z)
{
    return (x & (y ^ z)) ^ z;
}

static inline uint32_t vecq_sha_maj(uint32_t x, uint32_t y, uint32_t z)
{
    return (x & y) | ((x | y) & z);
}

/* sha1h: the 32-bit value rotated, the rest of the register cleared */
static inline void vecq_sha1h(uint64_t *d, uint64_t *dh, const uint64_t *a, const uint64_t *ah)
{
    uint8_t da[16], out[16];
    vecq_in(a, ah, da);
    memset(out, 0, sizeof out);
    vecq_pw(out, 0, vecq_ror32(vecq_w(da, 0), 2));
    vecq_out(d, dh, out);
}

/* sha1c/sha1p/sha1m: the round of SHA-1 with one of the three functions; the second
   register supplies one word, the third the four message words. op 1 is c, 2 p, 3 m */
static inline void vecq_sha1x(uint64_t *d, uint64_t *dh,
                              const uint64_t *n, const uint64_t *nh,
                              const uint64_t *m, const uint64_t *mh, int op)
{
    uint8_t dd[16], dn[16], dm[16], out[16];
    vecq_in(d, dh, dd);
    vecq_in(n, nh, dn);
    vecq_in(m, mh, dm);
    for (int i = 0; i < 4; i++) {
        uint32_t d0 = vecq_w(dd, 0), d1 = vecq_w(dd, 1), d2 = vecq_w(dd, 2), d3 = vecq_w(dd, 3);
        uint32_t n0 = vecq_w(dn, 0), t;
        if (op == 1)
            t = vecq_sha_ch(d1, d2, d3);
        else if (op == 2)
            t = d1 ^ d2 ^ d3;
        else
            t = vecq_sha_maj(d1, d2, d3);
        t += vecq_rol32(d0, 5) + n0 + vecq_w(dm, i);
        vecq_pw(dn, 0, d3);
        vecq_pw(dd, 3, d2);
        vecq_pw(dd, 2, vecq_ror32(d1, 2));
        vecq_pw(dd, 1, d0);
        vecq_pw(dd, 0, t);
    }
    memcpy(out, dd, 16);
    vecq_out(d, dh, out);
}

static inline void vecq_sha1su0(uint64_t *d, uint64_t *dh,
                                const uint64_t *n, const uint64_t *nh,
                                const uint64_t *m, const uint64_t *mh)
{
    uint8_t dd[16], dn[16], dm[16], out[16];
    uint32_t d0, d1;
    vecq_in(d, dh, dd);
    vecq_in(n, nh, dn);
    vecq_in(m, mh, dm);
    d0 = vecq_w(dd, 1) ^ vecq_w(dd, 0) ^ vecq_w(dm, 0);
    d1 = vecq_w(dn, 0) ^ vecq_w(dd, 1) ^ vecq_w(dm, 1);
    memcpy(out, dd, 16);
    vecq_pw(out, 0, d0);
    vecq_pw(out, 1, d1);
    vecq_out(d, dh, out);
}

static inline void vecq_sha1su1(uint64_t *d, uint64_t *dh, const uint64_t *m, const uint64_t *mh)
{
    uint8_t dd[16], dm[16], out[16];
    uint32_t w0, w1, w2, w3;
    vecq_in(d, dh, dd);
    vecq_in(m, mh, dm);
    w0 = vecq_rol32(vecq_w(dd, 0) ^ vecq_w(dm, 1), 1);
    w1 = vecq_rol32(vecq_w(dd, 1) ^ vecq_w(dm, 2), 1);
    w2 = vecq_rol32(vecq_w(dd, 2) ^ vecq_w(dm, 3), 1);
    w3 = vecq_rol32(vecq_w(dd, 3) ^ w0, 1);
    memcpy(out, dd, 16);
    vecq_pw(out, 0, w0);
    vecq_pw(out, 1, w1);
    vecq_pw(out, 2, w2);
    vecq_pw(out, 3, w3);
    vecq_out(d, dh, out);
}

static inline uint32_t vecq_sha256_s0(uint32_t x)
{
    return vecq_ror32(x, 2) ^ vecq_ror32(x, 13) ^ vecq_ror32(x, 22);
}

static inline uint32_t vecq_sha256_s1(uint32_t x)
{
    return vecq_ror32(x, 6) ^ vecq_ror32(x, 11) ^ vecq_ror32(x, 25);
}

static inline uint32_t vecq_sha256_t0(uint32_t x)
{
    return vecq_ror32(x, 7) ^ vecq_ror32(x, 18) ^ (x >> 3);
}

static inline uint32_t vecq_sha256_t1(uint32_t x)
{
    return vecq_ror32(x, 17) ^ vecq_ror32(x, 19) ^ (x >> 10);
}

/* sha256h: the round over the hash in d and the second half in n */
static inline void vecq_sha256h(uint64_t *d, uint64_t *dh,
                                const uint64_t *n, const uint64_t *nh,
                                const uint64_t *m, const uint64_t *mh, int second)
{
    uint8_t dd[16], dn[16], dm[16], out[16];
    uint32_t h[4], k[4];
    vecq_in(d, dh, dd);
    vecq_in(n, nh, dn);
    vecq_in(m, mh, dm);
    for (int i = 0; i < 4; i++) {
        h[i] = vecq_w(dd, i);
        k[i] = vecq_w(dn, i);
    }
    for (int i = 0; i < 4; i++) {
        uint32_t t;
        if (!second) {
            t = vecq_sha_ch(k[0], k[1], k[2]) + k[3] + vecq_sha256_s1(k[0]) +
                vecq_w(dm, i);
            k[3] = k[2];
            k[2] = k[1];
            k[1] = k[0];
            k[0] = h[3] + t;
            t += vecq_sha_maj(h[0], h[1], h[2]) + vecq_sha256_s0(h[0]);
            h[3] = h[2];
            h[2] = h[1];
            h[1] = h[0];
            h[0] = t;
        } else {
            t = vecq_sha_ch(h[0], h[1], h[2]) + h[3] + vecq_sha256_s1(h[0]) +
                vecq_w(dm, i);
            h[3] = h[2];
            h[2] = h[1];
            h[1] = h[0];
            h[0] = k[3 - i] + t;
        }
    }
    memcpy(out, dd, 16);
    for (int i = 0; i < 4; i++)
        vecq_pw(out, i, h[i]);
    vecq_out(d, dh, out);
}

static inline void vecq_sha256su0(uint64_t *d, uint64_t *dh, const uint64_t *m, const uint64_t *mh)
{
    uint8_t dd[16], dm[16], out[16];
    uint32_t w[4];
    vecq_in(d, dh, dd);
    vecq_in(m, mh, dm);
    for (int i = 0; i < 4; i++)
        w[i] = vecq_w(dd, i);
    w[0] += vecq_sha256_t0(w[1]);
    w[1] += vecq_sha256_t0(w[2]);
    w[2] += vecq_sha256_t0(w[3]);
    w[3] += vecq_sha256_t0(vecq_w(dm, 0));
    memcpy(out, dd, 16);
    for (int i = 0; i < 4; i++)
        vecq_pw(out, i, w[i]);
    vecq_out(d, dh, out);
}

static inline void vecq_sha256su1(uint64_t *d, uint64_t *dh,
                                  const uint64_t *n, const uint64_t *nh,
                                  const uint64_t *m, const uint64_t *mh)
{
    uint8_t dd[16], dn[16], dm[16], out[16];
    uint32_t w[4];
    vecq_in(d, dh, dd);
    vecq_in(n, nh, dn);
    vecq_in(m, mh, dm);
    for (int i = 0; i < 4; i++)
        w[i] = vecq_w(dd, i);
    w[0] += vecq_sha256_t1(vecq_w(dm, 2)) + vecq_w(dn, 1);
    w[1] += vecq_sha256_t1(vecq_w(dm, 3)) + vecq_w(dn, 2);
    w[2] += vecq_sha256_t1(w[0]) + vecq_w(dn, 3);
    w[3] += vecq_sha256_t1(w[1]) + vecq_w(dm, 0);
    memcpy(out, dd, 16);
    for (int i = 0; i < 4; i++)
        vecq_pw(out, i, w[i]);
    vecq_out(d, dh, out);
}

/* the system calls of the guest. The number says which one it is; the runtime
   answers each in its own way, and an unknown one is reported. */
void guest_svc(Ctx *c, uint64_t number);

/* The address of the thread's own block, which the guest reads from tpidrro_el0 and
   reaches its thread-local data through. The runtime gives one out, zeroed, the first
   time it is asked for. */
uint64_t guest_thread_pointer(void);
void guest_set_thread_pointer(uint64_t address);
void guest_set_tpidrro(uint64_t address);

/* Per-thread exclusive monitor for AArch64 ldaxr/ldxr -> stlxr/stxr CAS loops. */
static _Thread_local uint64_t g_excl_val;
static inline uint8_t  excl_ld8 (const void *p) { uint8_t  v = __atomic_load_n((const uint8_t  *)p, __ATOMIC_ACQUIRE); g_excl_val = v; return v; }
static inline uint16_t excl_ld16(const void *p) { uint16_t v = __atomic_load_n((const uint16_t *)p, __ATOMIC_ACQUIRE); g_excl_val = v; return v; }
static inline uint32_t excl_ld32(const void *p) { uint32_t v = __atomic_load_n((const uint32_t *)p, __ATOMIC_ACQUIRE); g_excl_val = v; return v; }
static inline uint64_t excl_ld64(const void *p) { uint64_t v = __atomic_load_n((const uint64_t *)p, __ATOMIC_ACQUIRE); g_excl_val = v; return v; }
static inline uint32_t excl_st8 (void *p, uint8_t  v) { uint8_t  e = (uint8_t )g_excl_val; return __atomic_compare_exchange_n((uint8_t  *)p, &e, v, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED) ? 0u : 1u; }
static inline uint32_t excl_st16(void *p, uint16_t v) { uint16_t e = (uint16_t)g_excl_val; return __atomic_compare_exchange_n((uint16_t *)p, &e, v, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED) ? 0u : 1u; }
static inline uint32_t excl_st32(void *p, uint32_t v) { uint32_t e = (uint32_t)g_excl_val; return __atomic_compare_exchange_n((uint32_t *)p, &e, v, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED) ? 0u : 1u; }
static inline uint32_t excl_st64(void *p, uint64_t v) { uint64_t e = (uint64_t)g_excl_val; return __atomic_compare_exchange_n((uint64_t *)p, &e, v, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED) ? 0u : 1u; }
/* the system counter at 19.2 MHz, as cntpct_el0 and svcGetSystemTick give it */
uint64_t guest_tick(void);
/* the floating-point control and status registers */
uint64_t guest_get_fpcr(void);
void guest_set_fpcr(uint64_t value);
uint64_t guest_get_fpsr(void);
void guest_set_fpsr(uint64_t value);

/* ---- the calls the lifted code makes ---- */

/* The functions of the guest program, by the address they live at.

   The runtime keeps a table of them, so a call through a function pointer and a
   branch to an address the compiler turned into a jump table both work. The table
   is filled when the module is loaded; see dispatch_register. */
typedef void (*GuestFn)(Ctx *c);

void dispatch_register(uint64_t address, GuestFn fn);
void dispatch_unregister_module(uint64_t module_base);

/* A function entered at any address inside it, not only at its start.

   The guest is free to jump to any instruction address it likes: a shared epilogue
   block or a case block the compiler placed inside another function has no entry of
   its own. Each lifted function has a second form that takes the address to enter
   at, and dispatch_register_entry says which range it covers. */
typedef void (*GuestEntryFn)(Ctx *c, uint64_t at);

void dispatch_register_entry(uint64_t low, uint64_t high, GuestEntryFn fn);
GuestEntryFn dispatch_entry_find(uint64_t address);

/* An indirect call: the target comes from a register at run time. */
void call_indirect(void *ctx, uint64_t target);

/* A branch to an address the runtime knows about. */
void call_at(void *ctx, uint64_t address);

/* A jump through a register: the function it goes to returns to the caller of the
   function that jumped, so the link register is not touched. */
void jump_indirect(void *ctx, uint64_t target);

/* Called when the guest jumps to an address that has no function; the runtime
   reports it and stops, because there is nothing sensible to do. */
void guest_bad_call(uint64_t address);

/* The function at an address, or NULL when there is none. */
GuestFn dispatch_find(uint64_t address);

/* How many functions are registered. */
size_t dispatch_count(void);

#endif /* RUNTIME_H */
