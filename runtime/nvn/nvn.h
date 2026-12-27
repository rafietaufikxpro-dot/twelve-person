/* The graphics of the guest: the NVN entry points.
 *
 * The game does not link against NVN. It asks for the functions by name, through
 * nvnBootstrapLoader and nvnDeviceGetProcAddress, and gets a pointer for each one.
 * The runtime answers with its own functions.
 *
 * The names the game asks for are in config/nvn_names.txt; they were read from the
 * game's own strings, so the list is what the game really uses.
 *
 * The functions come in groups: the device, the memory pools and buffers, the
 * textures, the samplers, the programs, the command buffers, the queues and the
 * window. The ones the runtime implements for real are the device, the memory and
 * the queue; the rest are answered and noted, so a missing one is seen instead of
 * ignored.
 */
#ifndef NVN_H
#define NVN_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The loader the game calls: it gives a name and gets the function. The name is
   the guest's string. */
typedef void (*NvnFunction)(void);

/* The function of a name, or NULL when the runtime has none. */
NvnFunction nvn_bootstrap_loader(const char *name);

/* The same, for the device's own way of asking. */
NvnFunction nvn_device_get_proc_address(const char *name);

/* The number of names the runtime knows. */
uint32_t nvn_name_count(void);

/* The name of the number'th name. */
const char *nvn_name_at(uint32_t number);

/* The number of calls that were answered with the body that does nothing. */
uint32_t nvn_missing_count(void);

/* The name of the function that was called the number'th time. */
const char *nvn_missing_name(uint32_t number);

/* The device's answers: nvnDeviceGetInteger(device, what, int *out). The numbers
   are the ones the game asks for; the rest is zero. */
int nvn_device_get_integer(uint32_t what, int32_t *out);

/* The memory pools and the buffers are the game's own memory on the host, so a
   texture can be read from them directly. */
uint64_t nvn_pool_create(uint64_t size, uint64_t flags);
uint64_t nvn_pool_flags(uint64_t pool);
uint64_t nvn_buffer_create(uint64_t pool, uint64_t offset, uint64_t size);
uint64_t nvn_pool_map(uint64_t pool);
uint64_t nvn_pool_size(uint64_t pool);
uint64_t nvn_buffer_map(uint64_t buffer);
uint64_t nvn_buffer_address(uint64_t buffer);
uint64_t nvn_buffer_size(uint64_t buffer);

/* ---- the builders ---- */
void nvn_texture_builder_defaults(void *builder);
void nvn_texture_builder_set_flags(void *builder, int64_t value);
void nvn_texture_builder_set_target(void *builder, int64_t value);
void nvn_texture_builder_set_format(void *builder, int64_t value);
void nvn_texture_builder_set_width(void *builder, int64_t value);
void nvn_texture_builder_set_height(void *builder, int64_t value);
void nvn_texture_builder_set_depth(void *builder, int64_t value);
void nvn_texture_builder_set_levels(void *builder, int64_t value);
void nvn_texture_builder_set_samples(void *builder, int64_t value);
void nvn_texture_builder_set_depth_stencil_mode(void *builder, int64_t value);
void nvn_texture_builder_set_stride(void *builder, int64_t value);
void nvn_texture_builder_set_gl_texture_name(void *builder, int64_t value);
void nvn_texture_builder_set_size_1d(void *builder, int64_t width);
void nvn_texture_builder_set_size_2d(void *builder, int64_t width, int64_t height);
void nvn_texture_builder_set_size_3d(void *builder, int64_t width, int64_t height,
                                     int64_t depth);
void nvn_texture_builder_set_swizzle(void *builder, int64_t x, int64_t y,
                                     int64_t z, int64_t w);
void nvn_texture_builder_set_storage(void *builder, uint64_t pool, uint64_t offset);
void nvn_texture_builder_set_packaged_texture_data(void *builder, uint64_t packaged);
void nvn_texture_builder_set_packaged_texture_layout(void *builder, const void *layout);
int64_t nvn_texture_builder_get_flags(void *builder);
int64_t nvn_texture_builder_get_target(void *builder);
int64_t nvn_texture_builder_get_format(void *builder);
int64_t nvn_texture_builder_get_width(void *builder);
int64_t nvn_texture_builder_get_height(void *builder);
int64_t nvn_texture_builder_get_depth(void *builder);
int64_t nvn_texture_builder_get_levels(void *builder);
int64_t nvn_texture_builder_get_samples(void *builder);
int64_t nvn_texture_builder_get_depth_stencil_mode(void *builder);
int64_t nvn_texture_builder_get_stride(void *builder);
int64_t nvn_texture_builder_get_gl_texture_name(void *builder);
uint64_t nvn_texture_builder_get_memory_pool(void *builder);
uint64_t nvn_texture_builder_get_memory_offset(void *builder);
uint64_t nvn_texture_builder_get_packaged_texture_data(void *builder);
int64_t nvn_texture_builder_get_storage_size(void *builder);
void nvn_texture_builder_get_swizzle(void *builder, uint8_t *out);
void nvn_texture_builder_get_packaged_texture_layout(void *builder, uint8_t *out);
int32_t nvn_texture_builder_has_packaged_layout(void *builder);

void nvn_sampler_builder_defaults(void *builder);
void nvn_sampler_builder_set_min_mag_filter(void *builder, int64_t value);
void nvn_sampler_builder_set_wrap_mode(void *builder, int64_t value);
void nvn_sampler_builder_set_wrap_mode3(void *builder, int64_t s, int64_t t, int64_t r);
void nvn_sampler_builder_set_lod_bias(void *builder, float value);
void nvn_sampler_builder_set_max_anisotropy(void *builder, float value);
void nvn_sampler_builder_set_compare(void *builder, int64_t mode, int64_t function);
void nvn_sampler_builder_set_reduction_filter(void *builder, int64_t value);
void nvn_sampler_builder_set_lod_snap(void *builder, float value);
int64_t nvn_sampler_builder_get_min_mag_filter(void *builder);
int64_t nvn_sampler_builder_get_wrap_mode(void *builder);
int64_t nvn_sampler_builder_get_wrap_mode_t(void *builder);
int64_t nvn_sampler_builder_get_compare(void *builder);
int64_t nvn_sampler_builder_get_reduction_filter(void *builder);
int64_t nvn_sampler_builder_get_max_anisotropy(void *builder);
float nvn_sampler_builder_get_lod_bias(void *builder);

#ifdef __cplusplus
}
#endif

#endif /* NVN_H */
