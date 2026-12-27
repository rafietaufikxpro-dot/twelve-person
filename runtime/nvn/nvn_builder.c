/* The builders of NVN: the objects the game fills in before it makes a texture, a
 * sampler, a queue or a window.
 *
 * A builder is a piece of the guest's own memory: the game makes one on its stack,
 * fills it in, and hands it over. So the runtime writes straight into the guest's
 * memory, at the offsets the SDK has.
 *
 * The layouts are the ones the SDK has:
 *
 *   NVNtextureBuilder (0x80 bytes)
 *     int32  flags, target, format, width, height, depth, levels, samples,
 *            depth-stencil mode, whether there is a layout
 *     uint8  swizzle[4], layout[8]
 *     uint64 memory pool, offset, the packaged texture
 *     int64  stride
 *     uint32 the name of the OpenGL texture
 *
 *   NVNsampler (0x30 bytes)
 *     uint8  min filter, mag filter, wrap in s, wrap in t, wrap in r, compare
 *            mode, compare function, reduction filter
 *     float  minimum and maximum level of detail, bias, anisotropy, border[4]
 *     uint8  the kind of the border, then three bytes of padding
 *     float  the level of detail it snaps to
 */
#include "nvn.h"

#include <stdint.h>
#include <string.h>

/* ---- the texture builder ---- */

typedef struct {
    int32_t flags;
    int32_t target;
    int32_t format;
    int32_t width;
    int32_t height;
    int32_t depth;
    int32_t levels;
    int32_t samples;
    int32_t depth_stencil_mode;
    int32_t has_layout;
    uint8_t swizzle[4];
    uint8_t layout[8];
    uint64_t pool;
    uint64_t offset;
    uint64_t packaged;
    int64_t stride;
    uint32_t gl_name;
} NvnTexBuilder;

/* the offsets of the fields, so the runtime can write them without the whole
   structure */
#define TB_FLAGS 0
#define TB_TARGET 4
#define TB_FORMAT 8
#define TB_WIDTH 12
#define TB_HEIGHT 16
#define TB_DEPTH 20
#define TB_LEVELS 24
#define TB_SAMPLES 28
#define TB_DSMODE 32
#define TB_HAS_LAYOUT 36
#define TB_SWIZZLE 40
#define TB_LAYOUT 44
#define TB_POOL 52
#define TB_OFFSET 60
#define TB_PACKAGED 68
#define TB_STRIDE 76
#define TB_GLNAME 84

static void tb_set(void *builder, int offset, int64_t value)
{
    if (!builder)
        return;
    *(int32_t *)((char *)builder + offset) = (int32_t)value;
}

static void tb_set64(void *builder, int offset, uint64_t value)
{
    if (!builder)
        return;
    *(uint64_t *)((char *)builder + offset) = value;
}

static int64_t tb_get(void *builder, int offset)
{
    if (!builder)
        return 0;
    return *(int32_t *)((char *)builder + offset);
}

/* The defaults the SDK gives a builder: the target is 1, there is one level, the
   size is zero and the swizzle is the identity. */
void nvn_texture_builder_defaults(void *builder)
{
    if (!builder)
        return;
    memset(builder, 0, 0x80);
    tb_set(builder, TB_TARGET, 1);
    tb_set(builder, TB_LEVELS, 1);
    uint8_t *swizzle = (uint8_t *)((char *)builder + TB_SWIZZLE);
    swizzle[0] = 2;
    swizzle[1] = 3;
    swizzle[2] = 4;
    swizzle[3] = 5;
}

void nvn_texture_builder_set_flags(void *builder, int64_t value)
{ tb_set(builder, TB_FLAGS, value); }
void nvn_texture_builder_set_target(void *builder, int64_t value)
{ tb_set(builder, TB_TARGET, value); }
void nvn_texture_builder_set_format(void *builder, int64_t value)
{ tb_set(builder, TB_FORMAT, value); }
void nvn_texture_builder_set_width(void *builder, int64_t value)
{ tb_set(builder, TB_WIDTH, value); }
void nvn_texture_builder_set_height(void *builder, int64_t value)
{ tb_set(builder, TB_HEIGHT, value); }
void nvn_texture_builder_set_depth(void *builder, int64_t value)
{ tb_set(builder, TB_DEPTH, value); }
void nvn_texture_builder_set_levels(void *builder, int64_t value)
{ tb_set(builder, TB_LEVELS, value); }
void nvn_texture_builder_set_samples(void *builder, int64_t value)
{ tb_set(builder, TB_SAMPLES, value); }
void nvn_texture_builder_set_depth_stencil_mode(void *builder, int64_t value)
{ tb_set(builder, TB_DSMODE, value); }
void nvn_texture_builder_set_stride(void *builder, int64_t value)
{ tb_set64(builder, TB_STRIDE, (uint64_t)value); }
void nvn_texture_builder_set_gl_texture_name(void *builder, int64_t value)
{ tb_set(builder, TB_GLNAME, value); }

void nvn_texture_builder_set_size_1d(void *builder, int64_t width)
{
    tb_set(builder, TB_WIDTH, width);
    tb_set(builder, TB_HEIGHT, 1);
    tb_set(builder, TB_DEPTH, 1);
}

void nvn_texture_builder_set_size_2d(void *builder, int64_t width, int64_t height)
{
    tb_set(builder, TB_WIDTH, width);
    tb_set(builder, TB_HEIGHT, height);
    tb_set(builder, TB_DEPTH, 1);
}

void nvn_texture_builder_set_size_3d(void *builder, int64_t width, int64_t height,
                                     int64_t depth)
{
    tb_set(builder, TB_WIDTH, width);
    tb_set(builder, TB_HEIGHT, height);
    tb_set(builder, TB_DEPTH, depth);
}

/* The swizzle is four bytes, one for each component. */
void nvn_texture_builder_set_swizzle(void *builder, int64_t x, int64_t y,
                                     int64_t z, int64_t w)
{
    if (!builder)
        return;
    uint8_t *swizzle = (uint8_t *)((char *)builder + TB_SWIZZLE);
    swizzle[0] = (uint8_t)x;
    swizzle[1] = (uint8_t)y;
    swizzle[2] = (uint8_t)z;
    swizzle[3] = (uint8_t)w;
}

/* The place the texture lives: the pool and the offset in it. */
void nvn_texture_builder_set_storage(void *builder, uint64_t pool, uint64_t offset)
{
    if (!builder)
        return;
    tb_set64(builder, TB_POOL, pool);
    tb_set64(builder, TB_OFFSET, offset);
}

void nvn_texture_builder_set_packaged_texture_data(void *builder, uint64_t packaged)
{
    if (!builder)
        return;
    tb_set64(builder, TB_PACKAGED, packaged);
}

/* The layout of a packaged texture: eight bytes that are copied over. */
void nvn_texture_builder_set_packaged_texture_layout(void *builder, const void *layout)
{
    if (!builder || !layout)
        return;
    memcpy((char *)builder + TB_LAYOUT, layout, 8);
    tb_set(builder, TB_HAS_LAYOUT, 1);
}

int64_t nvn_texture_builder_get_flags(void *builder) { return tb_get(builder, TB_FLAGS); }
int64_t nvn_texture_builder_get_target(void *builder) { return tb_get(builder, TB_TARGET); }
int64_t nvn_texture_builder_get_format(void *builder) { return tb_get(builder, TB_FORMAT); }
int64_t nvn_texture_builder_get_width(void *builder) { return tb_get(builder, TB_WIDTH); }
int64_t nvn_texture_builder_get_height(void *builder) { return tb_get(builder, TB_HEIGHT); }
int64_t nvn_texture_builder_get_depth(void *builder) { return tb_get(builder, TB_DEPTH); }
int64_t nvn_texture_builder_get_levels(void *builder) { return tb_get(builder, TB_LEVELS); }
int64_t nvn_texture_builder_get_samples(void *builder) { return tb_get(builder, TB_SAMPLES); }
int64_t nvn_texture_builder_get_depth_stencil_mode(void *builder) { return tb_get(builder, TB_DSMODE); }
int64_t nvn_texture_builder_get_stride(void *builder)
{
    if (!builder)
        return 0;
    return *(int64_t *)((char *)builder + TB_STRIDE);
}
int64_t nvn_texture_builder_get_gl_texture_name(void *builder) { return tb_get(builder, TB_GLNAME); }
uint64_t nvn_texture_builder_get_memory_pool(void *builder)
{
    if (!builder)
        return 0;
    return *(uint64_t *)((char *)builder + TB_POOL);
}
uint64_t nvn_texture_builder_get_memory_offset(void *builder)
{
    if (!builder)
        return 0;
    return *(uint64_t *)((char *)builder + TB_OFFSET);
}
uint64_t nvn_texture_builder_get_packaged_texture_data(void *builder)
{
    if (!builder)
        return 0;
    return *(uint64_t *)((char *)builder + TB_PACKAGED);
}

void nvn_texture_builder_get_swizzle(void *builder, uint8_t *out)
{
    if (!builder || !out)
        return;
    memcpy(out, (char *)builder + TB_SWIZZLE, 4);
}

void nvn_texture_builder_get_packaged_texture_layout(void *builder, uint8_t *out)
{
    if (!builder || !out)
        return;
    memcpy(out, (char *)builder + TB_LAYOUT, 8);
}

int32_t nvn_texture_builder_has_packaged_layout(void *builder)
{
    return (int32_t)tb_get(builder, TB_HAS_LAYOUT);
}

/* The size the texture takes in the pool: the width, the height and the depth,
   times the size of a texel, times the number of the levels. */
int64_t nvn_texture_builder_get_storage_size(void *builder)
{
    if (!builder)
        return 0;
    int64_t width = tb_get(builder, TB_WIDTH);
    int64_t height = tb_get(builder, TB_HEIGHT);
    int64_t depth = tb_get(builder, TB_DEPTH);
    int64_t levels = tb_get(builder, TB_LEVELS);
    int64_t format = tb_get(builder, TB_FORMAT);

    /* the size of a texel, from the format: the SDK's formats are listed from the
       least to the most common, and the ones the game uses are 8, 16 and 32 bits */
    int64_t texel = 4;
    switch (format) {
    case 0x00: texel = 1; break;     /* 8 bits */
    case 0x01: texel = 2; break;     /* 16 bits */
    case 0x02: texel = 4; break;     /* 32 bits */
    case 0x03: texel = 8; break;     /* 64 bits */
    default: texel = 4; break;
    }
    if (width < 0 || height < 0 || depth < 0 || levels < 0)
        return 0;
    return width * height * depth * texel * levels;
}

/* ---- the sampler builder ---- */

typedef struct {
    uint8_t min_filter;
    uint8_t mag_filter;
    uint8_t wrap_s;
    uint8_t wrap_t;
    uint8_t wrap_r;
    uint8_t compare_mode;
    uint8_t compare_function;
    uint8_t reduction_filter;
    float lod_min;
    float lod_max;
    float bias;
    float anisotropy;
    float border[4];
    uint8_t border_kind;
    uint8_t pad[3];
    float lod_snap;
} NvnSamplerBuilder;

#define SP_MIN 0
#define SP_MAG 1
#define SP_WRAP_S 2
#define SP_WRAP_T 3
#define SP_WRAP_R 4
#define SP_CMPMODE 5
#define SP_CMPFUNC 6
#define SP_REDUCTION 7
#define SP_LODMIN 8
#define SP_LODMAX 12
#define SP_BIAS 16
#define SP_ANISO 20
#define SP_BORDER 24
#define SP_BORDER_KIND 40
#define SP_LODSNAP 44

static void sp_set(void *builder, int offset, uint8_t value)
{
    if (!builder)
        return;
    *(uint8_t *)((char *)builder + offset) = value;
}

static void sp_set_float(void *builder, int offset, float value)
{
    if (!builder)
        return;
    *(float *)((char *)builder + offset) = value;
}

static int64_t sp_get(void *builder, int offset)
{
    if (!builder)
        return 0;
    return *(uint8_t *)((char *)builder + offset);
}

static float sp_get_float(void *builder, int offset)
{
    if (!builder)
        return 0;
    return *(float *)((char *)builder + offset);
}

void nvn_sampler_builder_defaults(void *builder)
{
    if (!builder)
        return;
    memset(builder, 0, 0x30);
    sp_set(builder, SP_MIN, 0);       /* nearest */
    sp_set(builder, SP_MAG, 0);       /* nearest */
    sp_set(builder, SP_WRAP_S, 0);    /* repeat */
    sp_set(builder, SP_WRAP_T, 0);
    sp_set(builder, SP_WRAP_R, 0);
    sp_set(builder, SP_REDUCTION, 0);
    sp_set_float(builder, SP_LODMAX, 1000.0f);
    sp_set_float(builder, SP_ANISO, 1.0f);
}

void nvn_sampler_builder_set_min_mag_filter(void *builder, int64_t value)
{ sp_set(builder, SP_MIN, (uint8_t)value); }
void nvn_sampler_builder_set_wrap_mode3(void *builder, int64_t s, int64_t t, int64_t r)
{
    sp_set(builder, SP_WRAP_S, (uint8_t)s);
    sp_set(builder, SP_WRAP_T, (uint8_t)t);
    sp_set(builder, SP_WRAP_R, (uint8_t)r);
}

void nvn_sampler_builder_set_wrap_mode(void *builder, int64_t value)
{
    nvn_sampler_builder_set_wrap_mode3(builder, value, value, value);
}
void nvn_sampler_builder_set_lod_clamp(void *builder, float min, float max)
{
    sp_set_float(builder, SP_LODMIN, min);
    sp_set_float(builder, SP_LODMAX, max);
}
void nvn_sampler_builder_set_lod_bias(void *builder, float value)
{ sp_set_float(builder, SP_BIAS, value); }
void nvn_sampler_builder_set_max_anisotropy(void *builder, float value)
{ sp_set_float(builder, SP_ANISO, value); }
void nvn_sampler_builder_set_compare(void *builder, int64_t mode, int64_t function)
{
    sp_set(builder, SP_CMPMODE, (uint8_t)mode);
    sp_set(builder, SP_CMPFUNC, (uint8_t)function);
}
void nvn_sampler_builder_set_reduction_filter(void *builder, int64_t value)
{ sp_set(builder, SP_REDUCTION, (uint8_t)value); }
void nvn_sampler_builder_set_lod_snap(void *builder, float value)
{ sp_set_float(builder, SP_LODSNAP, value); }

void nvn_sampler_builder_set_border_color(void *builder, float r, float g,
                                          float b, float a)
{
    if (!builder)
        return;
    float *border = (float *)((char *)builder + SP_BORDER);
    border[0] = r;
    border[1] = g;
    border[2] = b;
    border[3] = a;
}

int64_t nvn_sampler_builder_get_min_mag_filter(void *builder) { return sp_get(builder, SP_MIN); }
int64_t nvn_sampler_builder_get_wrap_mode(void *builder) { return sp_get(builder, SP_WRAP_S); }
int64_t nvn_sampler_builder_get_wrap_mode_t(void *builder) { return sp_get(builder, SP_WRAP_T); }
int64_t nvn_sampler_builder_get_compare(void *builder) { return sp_get(builder, SP_CMPMODE); }
int64_t nvn_sampler_builder_get_reduction_filter(void *builder) { return sp_get(builder, SP_REDUCTION); }
int64_t nvn_sampler_builder_get_max_anisotropy(void *builder) { return (int64_t)sp_get_float(builder, SP_ANISO); }
float nvn_sampler_builder_get_lod_bias(void *builder) { return sp_get_float(builder, SP_BIAS); }
