/* NVN object and resource lifecycle management (Milestone M2).
 *
 * Implements guest object lifecycle and tracking for:
 *   - Device & Queue
 *   - Window & Presentation (linked to Vulkan swapchain via nvn_vk_present)
 *   - Memory Pools & Buffers
 *   - Textures & Samplers (+ Pools)
 *   - Sync primitives
 */
#ifndef NVN_OBJECTS_H
#define NVN_OBJECTS_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize the NVN object tracking subsystem */
void nvn_objects_init(void);

/* ---- Device ---- */
void nvn_obj_device_builder_set_defaults(void *builder);
void nvn_obj_device_builder_set_flags(void *builder, int32_t flags);
int32_t nvn_obj_device_builder_get_flags(const void *builder);
int32_t nvn_obj_device_initialize(void *device, const void *builder);
void nvn_obj_device_finalize(void *device);

/* ---- Queue ---- */
void nvn_obj_queue_builder_set_defaults(void *builder);
void nvn_obj_queue_builder_set_flags(void *builder, int32_t flags);
void nvn_obj_queue_builder_set_command_memory_size(void *builder, size_t size);
void nvn_obj_queue_builder_set_compute_memory_size(void *builder, size_t size);
void nvn_obj_queue_builder_set_control_memory_size(void *builder, size_t size);
void nvn_obj_queue_builder_set_command_flush_threshold(void *builder, size_t size);
void nvn_obj_queue_builder_set_queue_priority(void *builder, int32_t priority);
void nvn_obj_queue_builder_set_queue_memory(void *builder, void *memory, size_t size);
int32_t nvn_obj_queue_builder_get_flags(const void *builder);
size_t nvn_obj_queue_builder_get_command_memory_size(const void *builder);
size_t nvn_obj_queue_builder_get_compute_memory_size(const void *builder);
size_t nvn_obj_queue_builder_get_control_memory_size(const void *builder);
size_t nvn_obj_queue_builder_get_command_flush_threshold(const void *builder);
int32_t nvn_obj_queue_builder_get_queue_priority(const void *builder);
void *nvn_obj_queue_builder_get_memory(const void *builder);
size_t nvn_obj_queue_builder_get_memory_size(const void *builder);
size_t nvn_obj_queue_builder_get_queue_memory_size(const void *builder);
int32_t nvn_obj_queue_initialize(void *queue, const void *builder);
void nvn_obj_queue_finalize(void *queue);
int32_t nvn_obj_queue_acquire_texture(void *queue, void *window, int32_t texture_idx);
void nvn_obj_queue_present_texture(void *queue, void *window, int32_t texture_idx);

/* ---- Window ---- */
void nvn_obj_window_builder_set_defaults(void *builder);
void nvn_obj_window_builder_set_device(void *builder, void *device);
void nvn_obj_window_builder_set_textures(void *builder, int32_t count, void *const *textures);
void nvn_obj_window_builder_set_present_interval(void *builder, int32_t interval);
void nvn_obj_window_builder_set_num_active_textures(void *builder, int32_t count);
int32_t nvn_obj_window_builder_get_present_interval(const void *builder);
int32_t nvn_obj_window_builder_get_num_textures(const void *builder);
int32_t nvn_obj_window_builder_get_num_active_textures(const void *builder);
void *nvn_obj_window_builder_get_texture(const void *builder, int32_t index);
int32_t nvn_obj_window_initialize(void *window, const void *builder);
void nvn_obj_window_finalize(void *window);
int32_t nvn_obj_window_acquire_texture(void *window, void *sync, int32_t *out_idx);
void nvn_obj_window_set_present_interval(void *window, int32_t interval);
int32_t nvn_obj_window_get_present_interval(const void *window);
int32_t nvn_obj_window_get_num_textures(const void *window);
int32_t nvn_obj_window_get_num_active_textures(const void *window);
void nvn_obj_window_set_num_active_textures(void *window, int32_t count);
int nvn_obj_is_window_texture(const void *tex);
void *nvn_obj_get_texture_ptr_by_id(int32_t tex_id);

/* ---- Memory Pool ---- */
void nvn_obj_memory_pool_builder_set_defaults(void *builder);
void nvn_obj_memory_pool_builder_set_device(void *builder, void *device);
void nvn_obj_memory_pool_builder_set_flags(void *builder, int32_t flags);
void nvn_obj_memory_pool_builder_set_storage(void *builder, void *memory, size_t size);
void *nvn_obj_memory_pool_builder_get_device(const void *builder);
void *nvn_obj_memory_pool_builder_get_memory(const void *builder);
size_t nvn_obj_memory_pool_builder_get_size(const void *builder);
int32_t nvn_obj_memory_pool_builder_get_flags(const void *builder);
int32_t nvn_obj_memory_pool_initialize(void *pool, const void *builder);
void nvn_obj_memory_pool_finalize(void *pool);
void *nvn_obj_memory_pool_map(const void *pool);
size_t nvn_obj_memory_pool_get_size(const void *pool);
int32_t nvn_obj_memory_pool_get_flags(const void *pool);
uint64_t nvn_obj_memory_pool_get_buffer_address(const void *pool);

/* ---- Buffer ---- */
void nvn_obj_buffer_builder_set_defaults(void *builder);
void nvn_obj_buffer_builder_set_device(void *builder, void *device);
void nvn_obj_buffer_builder_set_storage(void *builder, void *pool, size_t offset, size_t size);
void *nvn_obj_buffer_builder_get_device(const void *builder);
void *nvn_obj_buffer_builder_get_memory_pool(const void *builder);
size_t nvn_obj_buffer_builder_get_memory_offset(const void *builder);
size_t nvn_obj_buffer_builder_get_size(const void *builder);
int32_t nvn_obj_buffer_initialize(void *buffer, const void *builder);
void nvn_obj_buffer_finalize(void *buffer);
void *nvn_obj_buffer_map(const void *buffer);
uint64_t nvn_obj_buffer_get_address(const void *buffer);
size_t nvn_obj_buffer_get_size(const void *buffer);
void *nvn_obj_buffer_get_memory_pool(const void *buffer);
size_t nvn_obj_buffer_get_memory_offset(const void *buffer);

/* ---- Texture ---- */
int32_t nvn_obj_texture_initialize(void *texture, const void *builder);
void nvn_obj_texture_finalize(void *texture);
int64_t nvn_obj_texture_get_flags(const void *texture);
int64_t nvn_obj_texture_get_target(const void *texture);
int64_t nvn_obj_texture_get_format(const void *texture);
int64_t nvn_obj_texture_get_width(const void *texture);
int64_t nvn_obj_texture_get_height(const void *texture);
int64_t nvn_obj_texture_get_depth(const void *texture);
int64_t nvn_obj_texture_get_levels(const void *texture);
int64_t nvn_obj_texture_get_samples(const void *texture);
int64_t nvn_obj_texture_get_stride(const void *texture);
int64_t nvn_obj_texture_get_storage_size(const void *texture);
uint64_t nvn_obj_texture_get_memory_offset(const void *texture);
uint64_t nvn_obj_texture_get_texture_address(const void *texture);
int64_t nvn_obj_texture_get_depth_stencil_mode(const void *texture);

int32_t nvn_obj_texture_pool_initialize(void *pool, void *memory_pool, size_t offset, int32_t count);
void nvn_obj_texture_pool_finalize(void *pool);
void nvn_obj_texture_pool_register_texture(void *pool, int32_t id, const void *texture, const void *view);
int32_t nvn_obj_texture_pool_get_size(const void *pool);
int nvn_obj_get_texture_meta_by_id(int32_t tex_id, uint8_t out_swizzle[4], uint8_t out_layout[8], int32_t *out_has_layout);
int nvn_obj_texture_has_explicit_swizzle(int32_t tex_id);

/* ---- Sampler ---- */
int32_t nvn_obj_sampler_initialize(void *sampler, const void *builder);
void nvn_obj_sampler_finalize(void *sampler);
int64_t nvn_obj_sampler_get_min_mag_filter(const void *sampler);
int64_t nvn_obj_sampler_get_wrap_mode(const void *sampler);
int64_t nvn_obj_sampler_get_compare(const void *sampler);
int64_t nvn_obj_sampler_get_reduction_filter(const void *sampler);
int64_t nvn_obj_sampler_get_max_anisotropy(const void *sampler);
float nvn_obj_sampler_get_lod_bias(const void *sampler);

int32_t nvn_obj_sampler_pool_initialize(void *pool, void *memory_pool, size_t offset, int32_t count);
void nvn_obj_sampler_pool_finalize(void *pool);
void nvn_obj_sampler_pool_register_sampler(void *pool, int32_t id, const void *sampler);
void nvn_obj_sampler_pool_register_sampler_builder(void *pool, int32_t id, const void *builder);
int32_t nvn_obj_sampler_pool_get_size(const void *pool);
int nvn_obj_get_sampler_wrap_by_id(int32_t smp_id, int32_t *out_s, int32_t *out_t);

/* ---- Sync ---- */
int32_t nvn_obj_sync_initialize(void *sync, void *device);
void nvn_obj_sync_finalize(void *sync);
int32_t nvn_obj_sync_wait(void *sync, uint64_t timeout_ns);

#ifdef __cplusplus
}
#endif

#endif /* NVN_OBJECTS_H */
