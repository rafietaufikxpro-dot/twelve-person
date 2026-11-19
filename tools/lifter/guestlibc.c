/* The C library of the guest, for the imports the bridge answers with the host's
   own C library.

   The guest's pointers are not the host's: the guest's memory lives at an offset
   from the addresses its code uses. A call to the host's memcpy with a guest
   address would read the wrong place, so the generated bridge translates the
   pointers of the calls it knows (imports.c). This file holds the parts that need
   more than a translation: the printf family reads its arguments from the guest's
   registers, and a few functions give back a pointer into the host's own memory,
   which has to be copied into the guest's.

   The formatter is written here rather than handed to the host's printf because
   the two calling conventions differ: the guest keeps its floats in v0..v7 and its
   integers in x0..x7, so a format string has to be walked to know which register
   each argument is in. */

#include "runtime.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- where the arguments of a guest call are ---- */

void guest_args_direct(GuestArgs *a, Ctx *c, int first_gp)
{
    a->c = c;
    a->gp = first_gp;
    a->fp = 0;
    a->stack = c->sp;
    a->is_va = 0;
    a->va_stack = 0;
    a->va_gr_top = 0;
    a->va_vr_top = 0;
    a->va_gr_offs = 0;
    a->va_vr_offs = 0;
}

/* A va_list of AAPCS64: { stack, gr_top, vr_top, gr_offs, vr_offs }. The offsets
   are negative while the saved registers last, then the arguments are on the
   stack. */
void guest_args_va(GuestArgs *a, Ctx *c, uint64_t va_address)
{
    const uint64_t *va = (const uint64_t *)guest_ptr(va_address);
    a->c = c;
    a->gp = 0;
    a->fp = 0;
    a->stack = 0;
    a->is_va = 1;
    a->va_stack = va[0];
    a->va_gr_top = va[1];
    a->va_vr_top = va[2];
    a->va_gr_offs = (int)(int32_t)(uint32_t)va[3];
    a->va_vr_offs = (int)(int32_t)(uint32_t)(va[3] >> 32);
}

static uint64_t next_int(GuestArgs *a)
{
    if (a->is_va) {
        if (a->va_gr_offs < 0) {
            uint64_t at = a->va_gr_top + (uint64_t)(int64_t)a->va_gr_offs;
            a->va_gr_offs += 8;
            return *(const uint64_t *)guest_ptr(at);
        }
        uint64_t value = *(const uint64_t *)guest_ptr(a->va_stack);
        a->va_stack += 8;
        return value;
    }
    if (a->gp < 8)
        return a->c->x[a->gp++];
    uint64_t value = *(const uint64_t *)guest_ptr(a->stack);
    a->stack += 8;
    return value;
}

static double next_double(GuestArgs *a)
{
    if (a->is_va) {
        if (a->va_vr_offs < 0) {
            uint64_t at = a->va_vr_top + (uint64_t)(int64_t)a->va_vr_offs;
            a->va_vr_offs += 16;
            return fp_d(*(const uint64_t *)guest_ptr(at));
        }
        double value = fp_d(*(const uint64_t *)guest_ptr(a->va_stack));
        a->va_stack += 8;
        return value;
    }
    if (a->fp < 8)
        return fp_d(a->c->v[a->fp++]);
    double value = fp_d(*(const uint64_t *)guest_ptr(a->stack));
    a->stack += 8;
    return value;
}

/* ---- a place in the guest's memory for strings of the host ---- */

/* The modules end below 0xe000000 and the guest's stack starts at 0x1ff00000, so
   this page is free. The copies live as long as the program, like the strings of
   the host they came from. */
#define SCRATCH_BASE 0x0e000000ull
#define SCRATCH_SIZE 0x00100000ull

static uint64_t g_scratch;

uint64_t guest_copy(const void *data, size_t size)
{
    if (size == 0)
        size = 1;
    size_t rounded = (size + 7) & ~(size_t)7;
    if (g_scratch == 0)
        g_scratch = SCRATCH_BASE;
    if (g_scratch + rounded > SCRATCH_BASE + SCRATCH_SIZE)
        return 0;
    uint64_t at = g_scratch;
    g_scratch += rounded;
    memcpy(guest_ptr(at), data, size);
    if (rounded > size)
        memset((char *)guest_ptr(at) + size, 0, rounded - size);
    return at;
}

uint64_t guest_copy_string(const char *text)
{
    if (!text)
        return 0;
    return guest_copy(text, strlen(text) + 1);
}

/* ---- the printf of the guest ---- */

enum {
    LEN_NONE, LEN_HH, LEN_H, LEN_L, LEN_LL, LEN_J, LEN_Z, LEN_T, LEN_BIGL
};

static int read_length(const char **pp)
{
    const char *p = *pp;
    int len = LEN_NONE;
    if (*p == 'h') {
        p++;
        if (*p == 'h') {
            p++;
            len = LEN_HH;
        } else {
            len = LEN_H;
        }
    } else if (*p == 'l') {
        p++;
        if (*p == 'l') {
            p++;
            len = LEN_LL;
        } else {
            len = LEN_L;
        }
    } else if (*p == 'j') {
        p++;
        len = LEN_J;
    } else if (*p == 'z') {
        p++;
        len = LEN_Z;
    } else if (*p == 't') {
        p++;
        len = LEN_T;
    } else if (*p == 'L') {
        p++;
        len = LEN_BIGL;
    }
    *pp = p;
    return len;
}

static void make_spec(char *spec, size_t size, const char *flags,
                      const char *width, const char *precision,
                      const char *length, char conversion)
{
    snprintf(spec, size, "%%%s%s%s%s%c", flags, width, precision, length,
             conversion);
}

static void put_char(char *out, size_t size, size_t *used, int ch)
{
    if (*used + 1 < size)
        out[*used] = (char)ch;
    (*used)++;
}

static void put_text(char *out, size_t size, size_t *used, const char *text, int n)
{
    for (int i = 0; i < n; i++)
        put_char(out, size, used, (unsigned char)text[i]);
}

int guest_format(char *out, size_t size, const char *format, GuestArgs *a)
{
    size_t used = 0;
    const char *p = format;
    char tmp[4096];
    char spec[64];

    while (*p) {
        if (*p != '%') {
            put_char(out, size, &used, (unsigned char)*p++);
            continue;
        }
        p++;
        if (*p == '%') {
            put_char(out, size, &used, '%');
            p++;
            continue;
        }

        char flags[8];
        size_t nf = 0;
        while (*p && strchr("-+ #0'", *p) && nf + 1 < sizeof flags)
            flags[nf++] = *p++;
        flags[nf] = 0;

        char width[24];
        size_t nw = 0;
        if (*p == '*') {
            int w = (int)next_int(a);
            nw = (size_t)snprintf(width, sizeof width, "%d", w);
            p++;
        } else {
            while (isdigit((unsigned char)*p) && nw + 1 < sizeof width)
                width[nw++] = *p++;
        }
        width[nw] = 0;

        char precision[24];
        size_t np = 0;
        if (*p == '.') {
            p++;
            precision[np++] = '.';
            if (*p == '*') {
                int pr = (int)next_int(a);
                np += (size_t)snprintf(precision + np, sizeof precision - np,
                                       "%d", pr);
                p++;
            } else {
                while (isdigit((unsigned char)*p) && np + 1 < sizeof precision)
                    precision[np++] = *p++;
            }
        }
        precision[np] = 0;

        int len = read_length(&p);
        char conversion = *p ? *p++ : 0;
        if (!conversion) {
            put_char(out, size, &used, '%');
            break;
        }

        if (conversion == 'n') {
            uint64_t at = next_int(a);
            switch (len) {
            case LEN_HH:
                *(int8_t *)guest_ptr(at) = (int8_t)used;
                break;
            case LEN_H:
                *(int16_t *)guest_ptr(at) = (int16_t)used;
                break;
            case LEN_L:
            case LEN_LL:
            case LEN_J:
            case LEN_Z:
            case LEN_T:
                *(int64_t *)guest_ptr(at) = (int64_t)used;
                break;
            default:
                *(int32_t *)guest_ptr(at) = (int32_t)used;
                break;
            }
            continue;
        }

        int n = 0;
        if (conversion == 's') {
            const char *s = (const char *)guest_ptr(next_int(a));
            if (!s)
                s = "(null)";
            make_spec(spec, sizeof spec, flags, width, precision, "", 's');
            n = snprintf(tmp, sizeof tmp, spec, s);
        } else if (conversion == 'c') {
            int ch = (int)next_int(a);
            make_spec(spec, sizeof spec, flags, width, "", "", 'c');
            n = snprintf(tmp, sizeof tmp, spec, ch);
        } else if (conversion == 'p') {
            char pflags[16];
            snprintf(pflags, sizeof pflags, "%s#", flags);
            make_spec(spec, sizeof spec, pflags, width, precision, "ll", 'x');
            n = snprintf(tmp, sizeof tmp, spec,
                         (unsigned long long)next_int(a));
        } else if (strchr("di", conversion)) {
            uint64_t raw = next_int(a);
            long long value;
            switch (len) {
            case LEN_HH:
                value = (signed char)raw;
                break;
            case LEN_H:
                value = (short)raw;
                break;
            case LEN_NONE:
                value = (int)raw;
                break;
            default:
                value = (long long)raw;
                break;
            }
            make_spec(spec, sizeof spec, flags, width, precision, "ll", conversion);
            n = snprintf(tmp, sizeof tmp, spec, value);
        } else if (strchr("ouxX", conversion)) {
            uint64_t raw = next_int(a);
            unsigned long long value;
            switch (len) {
            case LEN_HH:
                value = (unsigned char)raw;
                break;
            case LEN_H:
                value = (unsigned short)raw;
                break;
            case LEN_NONE:
                value = (unsigned int)raw;
                break;
            default:
                value = (unsigned long long)raw;
                break;
            }
            make_spec(spec, sizeof spec, flags, width, precision, "ll", conversion);
            n = snprintf(tmp, sizeof tmp, spec, value);
        } else if (strchr("aAeEfFgG", conversion)) {
            double value = next_double(a);
            make_spec(spec, sizeof spec, flags, width, precision, "", conversion);
            n = snprintf(tmp, sizeof tmp, spec, value);
        } else {
            /* a conversion this formatter does not know: show it as written */
            put_char(out, size, &used, '%');
            put_char(out, size, &used, conversion);
            continue;
        }
        if (n > (int)sizeof tmp - 1)
            n = (int)sizeof tmp - 1;    /* snprintf says how much it would have written */
        if (n > 0)
            put_text(out, size, &used, tmp, n);
    }

    if (size)
        out[used < size ? used : size - 1] = 0;
    return (int)used;
}

/* ---- the scanf of the guest ---- */

static void write_signed(uint64_t at, int len, long long value)
{
    switch (len) {
    case LEN_HH:
        *(int8_t *)guest_ptr(at) = (int8_t)value;
        break;
    case LEN_H:
        *(int16_t *)guest_ptr(at) = (int16_t)value;
        break;
    case LEN_L:
    case LEN_LL:
    case LEN_J:
    case LEN_Z:
    case LEN_T:
        *(int64_t *)guest_ptr(at) = (int64_t)value;
        break;
    default:
        *(int32_t *)guest_ptr(at) = (int32_t)value;
        break;
    }
}

static void write_unsigned(uint64_t at, int len, unsigned long long value)
{
    switch (len) {
    case LEN_HH:
        *(uint8_t *)guest_ptr(at) = (uint8_t)value;
        break;
    case LEN_H:
        *(uint16_t *)guest_ptr(at) = (uint16_t)value;
        break;
    case LEN_L:
    case LEN_LL:
    case LEN_J:
    case LEN_Z:
    case LEN_T:
        *(uint64_t *)guest_ptr(at) = value;
        break;
    default:
        *(uint32_t *)guest_ptr(at) = (uint32_t)value;
        break;
    }
}

int guest_scan(const char *input, const char *format, GuestArgs *a)
{
    int assigned = 0;
    const char *p = format;
    const char *start = input;
    char tmp[512];

    while (*p) {
        if (isspace((unsigned char)*p)) {
            while (isspace((unsigned char)*p))
                p++;
            while (isspace((unsigned char)*input))
                input++;
            continue;
        }
        if (*p != '%') {
            if (*input != *p)
                break;
            input++;
            p++;
            continue;
        }
        p++;
        if (*p == '%') {
            if (*input != '%')
                break;
            input++;
            p++;
            continue;
        }

        int suppress = 0;
        if (*p == '*') {
            suppress = 1;
            p++;
        }
        int width = 0, have_width = 0;
        while (isdigit((unsigned char)*p)) {
            width = width * 10 + (*p - '0');
            if (width > 100000)
                width = 100000;
            p++;
            have_width = 1;
        }
        int len = read_length(&p);
        char conversion = *p ? *p++ : 0;
        if (!conversion)
            break;

        if (conversion == 'n') {
            if (!suppress)
                write_signed(next_int(a), len, (long long)(input - start));
            continue;
        }
        if (conversion != 'c')
            while (isspace((unsigned char)*input))
                input++;

        if (conversion == 's') {
            size_t n = 0;
            while (*input && !isspace((unsigned char)*input) &&
                   (!have_width || n < (size_t)width) && n + 1 < sizeof tmp)
                tmp[n++] = *input++;
            tmp[n] = 0;
            if (!suppress) {
                uint64_t at = next_int(a);
                memcpy(guest_ptr(at), tmp, n + 1);
                assigned++;
            }
            continue;
        }

        if (conversion == 'c') {
            size_t n = have_width ? (size_t)width : 1;
            if (strlen(input) < n)
                break;
            if (!suppress) {
                uint64_t at = next_int(a);
                memcpy(guest_ptr(at), input, n);
                assigned++;
            }
            input += n;
            continue;
        }

        int base = 10;
        if (conversion == 'i')
            base = 0;
        else if (conversion == 'o')
            base = 8;
        else if (conversion == 'x' || conversion == 'X' || conversion == 'p')
            base = 16;

        if (!*input)
            break;
        char *end = NULL;
        if (strchr("aAeEfFgG", conversion)) {
            double value;
            if (have_width) {
                size_t k = 0;
                while (k < (size_t)width && input[k] && k + 1 < sizeof tmp) {
                    tmp[k] = input[k];
                    k++;
                }
                tmp[k] = 0;
                value = strtod(tmp, &end);
                if (end == tmp)
                    break;
                input += (end - tmp);
            } else {
                value = strtod(input, &end);
                if (end == input)
                    break;
                input = end;
            }
            if (!suppress) {
                uint64_t at = next_int(a);
                if (len == LEN_L || len == LEN_LL || len == LEN_J ||
                    len == LEN_Z || len == LEN_T)
                    *(double *)guest_ptr(at) = value;
                else
                    *(float *)guest_ptr(at) = (float)value;
                assigned++;
            }
        } else {
            unsigned long long value;
            if (have_width) {
                size_t k = 0;
                while (k < (size_t)width && input[k] && k + 1 < sizeof tmp) {
                    tmp[k] = input[k];
                    k++;
                }
                tmp[k] = 0;
                value = strtoull(tmp, &end, base);
                if (end == tmp)
                    break;
                input += (end - tmp);
            } else {
                value = strtoull(input, &end, base);
                if (end == input)
                    break;
                input = end;
            }
            if (!suppress) {
                uint64_t at = next_int(a);
                if (conversion == 'd' || conversion == 'i')
                    write_signed(at, len, (long long)value);
                else
                    write_unsigned(at, len, value);
                assigned++;
            }
        }
    }
    return assigned;
}
