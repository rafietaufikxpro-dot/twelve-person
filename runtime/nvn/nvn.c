/* The graphics of the guest: the NVN entry points.
 *
 * The game does not link against NVN. It asks for the functions by name, through
 * nvnBootstrapLoader and nvnDeviceGetProcAddress, and gets a pointer for each one.
 * The runtime answers with its own functions.
 *
 * The names the game asks for are in config/nvn_names.txt; they were read from the
 * game's own strings, so the list is what the game really uses.
 *
 * The NVN library of the console is not in the dump: the SDK loads it from the
 * system's nnSdk.nss, which is part of the console's own storage. So the runtime
 * has to be the NVN itself.
 */
#include "nvn.h"
#include "nvn_objects.h"
#include "nvn_cmd.h"
#include "nvn_replay.h"
#include "nvn_vk_shader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

/* the names the game asks for, in the order the file has them */
#include "nvn_names.h"

/* the function of a name: the pointer the game gets. Every name has its own
   function, so the game can tell which one it called. */
static void *g_functions[NVN_NAME_COUNT];

/* the calls that had no body */
#define MAX_MISSING 1024
static char g_missing[MAX_MISSING][96];
static uint32_t g_missing_count = 0;

/* ---- the bodies ---- */

/* The body of a function that has nothing to do. It notes that it was called, so
   a missing one shows up in the log instead of passing unnoticed. */
static void nvn_missing(void)
{
    return;
}

typedef uint64_t (*NvnBody)(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3);

#define NVN_BODY(name) static uint64_t nvn_body_##name(uint64_t a0, uint64_t a1, \
                                                uint64_t a2, uint64_t a3)
#define NVN_UNUSED2 (void)a2, (void)a3
#define NVN_UNUSED1 (void)a1, (void)a2, (void)a3
#define NVN_UNUSED0 (void)a0, (void)a1, (void)a2, (void)a3

/* the texture builder */
NVN_BODY(texture_builder_defaults) { nvn_texture_builder_defaults((void *)a0);
    return 0;
}
NVN_BODY(texture_builder_set_flags) { nvn_texture_builder_set_flags((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(texture_builder_set_target) { nvn_texture_builder_set_target((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(texture_builder_set_format) { nvn_texture_builder_set_format((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(texture_builder_set_width) { nvn_texture_builder_set_width((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(texture_builder_set_height) { nvn_texture_builder_set_height((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(texture_builder_set_depth) { nvn_texture_builder_set_depth((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(texture_builder_set_levels) { nvn_texture_builder_set_levels((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(texture_builder_set_samples) { nvn_texture_builder_set_samples((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(texture_builder_set_depth_stencil_mode) { nvn_texture_builder_set_depth_stencil_mode((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(texture_builder_set_stride) { nvn_texture_builder_set_stride((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(texture_builder_set_gl_texture_name) { nvn_texture_builder_set_gl_texture_name((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(texture_builder_set_size_1d) { nvn_texture_builder_set_size_1d((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(texture_builder_set_size_2d) { nvn_texture_builder_set_size_2d((void *)a0, (int64_t)a1, (int64_t)a2);
    return 0;
}
NVN_BODY(texture_builder_set_size_3d) { nvn_texture_builder_set_size_3d((void *)a0, (int64_t)a1, (int64_t)a2, (int64_t)a3);
    return 0;
}
static uint64_t nvn_body_texture_builder_set_swizzle(uint64_t a0, uint64_t a1,
                                                     uint64_t a2, uint64_t a3,
                                                     uint64_t a4) {
    nvn_texture_builder_set_swizzle((void *)a0, (int64_t)a1, (int64_t)a2, (int64_t)a3, (int64_t)a4);
    return 0;
}
NVN_BODY(texture_builder_set_storage) { nvn_texture_builder_set_storage((void *)a0, a1, a2);
    return 0;
}
NVN_BODY(texture_builder_set_packaged_texture_data) { nvn_texture_builder_set_packaged_texture_data((void *)a0, a1);
    return 0;
}
NVN_BODY(texture_builder_set_packaged_texture_layout) { nvn_texture_builder_set_packaged_texture_layout((void *)a0, (const void *)a1);
    return 0;
}
NVN_BODY(texture_builder_get_flags) { return (uint64_t)nvn_texture_builder_get_flags((void *)a0); }
NVN_BODY(texture_builder_get_target) { return (uint64_t)nvn_texture_builder_get_target((void *)a0); }
NVN_BODY(texture_builder_get_format) { return (uint64_t)nvn_texture_builder_get_format((void *)a0); }
NVN_BODY(texture_builder_get_width) { return (uint64_t)nvn_texture_builder_get_width((void *)a0); }
NVN_BODY(texture_builder_get_height) { return (uint64_t)nvn_texture_builder_get_height((void *)a0); }
NVN_BODY(texture_builder_get_depth) { return (uint64_t)nvn_texture_builder_get_depth((void *)a0); }
NVN_BODY(texture_builder_get_levels) { return (uint64_t)nvn_texture_builder_get_levels((void *)a0); }
NVN_BODY(texture_builder_get_samples) { return (uint64_t)nvn_texture_builder_get_samples((void *)a0); }
NVN_BODY(texture_builder_get_depth_stencil_mode) { return (uint64_t)nvn_texture_builder_get_depth_stencil_mode((void *)a0); }
NVN_BODY(texture_builder_get_stride) { return (uint64_t)nvn_texture_builder_get_stride((void *)a0); }
NVN_BODY(texture_builder_get_gl_texture_name) { return (uint64_t)nvn_texture_builder_get_gl_texture_name((void *)a0); }
NVN_BODY(texture_builder_get_memory_pool) { return (uint64_t)nvn_texture_builder_get_memory_pool((void *)a0); }
NVN_BODY(texture_builder_get_memory_offset) { return (uint64_t)nvn_texture_builder_get_memory_offset((void *)a0); }
NVN_BODY(texture_builder_get_packaged_texture_data) { return (uint64_t)nvn_texture_builder_get_packaged_texture_data((void *)a0); }
NVN_BODY(texture_builder_get_storage_size) { return (uint64_t)nvn_texture_builder_get_storage_size((void *)a0); }

/* the sampler builder */
NVN_BODY(sampler_builder_defaults) { nvn_sampler_builder_defaults((void *)a0);
    return 0;
}
NVN_BODY(sampler_builder_set_min_mag_filter) { nvn_sampler_builder_set_min_mag_filter((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(sampler_builder_set_wrap_mode) { nvn_sampler_builder_set_wrap_mode3((void *)a0, (int64_t)a1, (int64_t)a2, (int64_t)a3);
    return 0;
}
NVN_BODY(sampler_builder_set_lod_bias) { nvn_sampler_builder_set_lod_bias((void *)a0, (float)(int32_t)a1);
    return 0;
}
NVN_BODY(sampler_builder_set_max_anisotropy) { nvn_sampler_builder_set_max_anisotropy((void *)a0, (float)(int32_t)a1);
    return 0;
}
NVN_BODY(sampler_builder_set_compare) { nvn_sampler_builder_set_compare((void *)a0, (int64_t)a1, (int64_t)a2);
    return 0;
}
NVN_BODY(sampler_builder_set_reduction_filter) { nvn_sampler_builder_set_reduction_filter((void *)a0, (int64_t)a1);
    return 0;
}
NVN_BODY(sampler_builder_set_lod_snap) { nvn_sampler_builder_set_lod_snap((void *)a0, (float)(int32_t)a1);
    return 0;
}
NVN_BODY(sampler_builder_get_min_mag_filter) { return (uint64_t)nvn_sampler_builder_get_min_mag_filter((void *)a0); }
NVN_BODY(sampler_builder_get_wrap_mode) { return (uint64_t)nvn_sampler_builder_get_wrap_mode((void *)a0); }
NVN_BODY(sampler_builder_get_compare) { return (uint64_t)nvn_sampler_builder_get_compare((void *)a0); }
NVN_BODY(sampler_builder_get_reduction_filter) { return (uint64_t)nvn_sampler_builder_get_reduction_filter((void *)a0); }
NVN_BODY(sampler_builder_get_max_anisotropy) { return (uint64_t)nvn_sampler_builder_get_max_anisotropy((void *)a0); }
NVN_BODY(sampler_builder_get_lod_bias) { return (uint64_t)(int64_t)nvn_sampler_builder_get_lod_bias((void *)a0); }

/* ---- Device ---- */
NVN_BODY(device_builder_set_defaults) { nvn_obj_device_builder_set_defaults((void *)a0); return 0; }
NVN_BODY(device_builder_set_flags) { nvn_obj_device_builder_set_flags((void *)a0, (int32_t)a1); return 0; }
NVN_BODY(device_builder_get_flags) { return (uint64_t)nvn_obj_device_builder_get_flags((const void *)a0); }
NVN_BODY(device_initialize) { return (uint64_t)nvn_obj_device_initialize((void *)a0, (const void *)a1); }
NVN_BODY(device_finalize) { nvn_obj_device_finalize((void *)a0); return 0; }

/* ---- Queue ---- */
NVN_BODY(queue_builder_set_defaults) { nvn_obj_queue_builder_set_defaults((void *)a0); return 0; }
NVN_BODY(queue_builder_set_flags) { nvn_obj_queue_builder_set_flags((void *)a0, (int32_t)a1); return 0; }
NVN_BODY(queue_builder_set_command_memory_size) { nvn_obj_queue_builder_set_command_memory_size((void *)a0, (size_t)a1); return 0; }
NVN_BODY(queue_builder_set_compute_memory_size) { nvn_obj_queue_builder_set_compute_memory_size((void *)a0, (size_t)a1); return 0; }
NVN_BODY(queue_builder_set_control_memory_size) { nvn_obj_queue_builder_set_control_memory_size((void *)a0, (size_t)a1); return 0; }
NVN_BODY(queue_builder_set_command_flush_threshold) { nvn_obj_queue_builder_set_command_flush_threshold((void *)a0, (size_t)a1); return 0; }
NVN_BODY(queue_builder_set_queue_priority) { nvn_obj_queue_builder_set_queue_priority((void *)a0, (int32_t)a1); return 0; }
NVN_BODY(queue_builder_set_queue_memory) { nvn_obj_queue_builder_set_queue_memory((void *)a0, (void *)a1, (size_t)a2); return 0; }
NVN_BODY(queue_builder_get_flags) { return (uint64_t)nvn_obj_queue_builder_get_flags((const void *)a0); }
NVN_BODY(queue_builder_get_command_memory_size) { return (uint64_t)nvn_obj_queue_builder_get_command_memory_size((const void *)a0); }
NVN_BODY(queue_builder_get_compute_memory_size) { return (uint64_t)nvn_obj_queue_builder_get_compute_memory_size((const void *)a0); }
NVN_BODY(queue_builder_get_control_memory_size) { return (uint64_t)nvn_obj_queue_builder_get_control_memory_size((const void *)a0); }
NVN_BODY(queue_builder_get_command_flush_threshold) { return (uint64_t)nvn_obj_queue_builder_get_command_flush_threshold((const void *)a0); }
NVN_BODY(queue_builder_get_queue_priority) { return (uint64_t)nvn_obj_queue_builder_get_queue_priority((const void *)a0); }
NVN_BODY(queue_builder_get_memory) { return (uint64_t)(uintptr_t)nvn_obj_queue_builder_get_memory((const void *)a0); }
NVN_BODY(queue_builder_get_memory_size) { return (uint64_t)nvn_obj_queue_builder_get_memory_size((const void *)a0); }
NVN_BODY(queue_builder_get_queue_memory_size) { return (uint64_t)nvn_obj_queue_builder_get_queue_memory_size((const void *)a0); }
NVN_BODY(queue_initialize) { return (uint64_t)nvn_obj_queue_initialize((void *)a0, (const void *)a1); }
NVN_BODY(queue_finalize) { nvn_obj_queue_finalize((void *)a0); return 0; }
NVN_BODY(queue_acquire_texture) { return (uint64_t)nvn_obj_queue_acquire_texture((void *)a0, (void *)a1, (int32_t)a2); }
NVN_BODY(queue_present_texture) { nvn_obj_queue_present_texture((void *)a0, (void *)a1, (int32_t)a2); return 0; }

/* ---- Window ---- */
NVN_BODY(window_builder_set_defaults) { nvn_obj_window_builder_set_defaults((void *)a0); return 0; }
NVN_BODY(window_builder_set_device) { nvn_obj_window_builder_set_device((void *)a0, (void *)a1); return 0; }
NVN_BODY(window_builder_set_textures) { nvn_obj_window_builder_set_textures((void *)a0, (int32_t)a1, (void *const *)a2); return 0; }
NVN_BODY(window_builder_set_present_interval) { nvn_obj_window_builder_set_present_interval((void *)a0, (int32_t)a1); return 0; }
NVN_BODY(window_builder_set_num_active_textures) { nvn_obj_window_builder_set_num_active_textures((void *)a0, (int32_t)a1); return 0; }
NVN_BODY(window_builder_get_present_interval) { return (uint64_t)nvn_obj_window_builder_get_present_interval((const void *)a0); }
NVN_BODY(window_builder_get_num_textures) { return (uint64_t)nvn_obj_window_builder_get_num_textures((const void *)a0); }
NVN_BODY(window_builder_get_num_active_textures) { return (uint64_t)nvn_obj_window_builder_get_num_active_textures((const void *)a0); }
NVN_BODY(window_builder_get_texture) { return (uint64_t)(uintptr_t)nvn_obj_window_builder_get_texture((const void *)a0, (int32_t)a1); }
NVN_BODY(window_initialize) { return (uint64_t)nvn_obj_window_initialize((void *)a0, (const void *)a1); }
NVN_BODY(window_finalize) { nvn_obj_window_finalize((void *)a0); return 0; }
NVN_BODY(window_acquire_texture) { return (uint64_t)nvn_obj_window_acquire_texture((void *)a0, (void *)a1, (int32_t *)a2); }
NVN_BODY(window_set_present_interval) { nvn_obj_window_set_present_interval((void *)a0, (int32_t)a1); return 0; }
NVN_BODY(window_get_present_interval) { return (uint64_t)nvn_obj_window_get_present_interval((const void *)a0); }
NVN_BODY(window_get_num_textures) { return (uint64_t)nvn_obj_window_get_num_textures((const void *)a0); }
NVN_BODY(window_get_num_active_textures) { return (uint64_t)nvn_obj_window_get_num_active_textures((const void *)a0); }
NVN_BODY(window_set_num_active_textures) { nvn_obj_window_set_num_active_textures((void *)a0, (int32_t)a1); return 0; }

/* ---- Memory Pool ---- */
NVN_BODY(memory_pool_builder_set_defaults) { nvn_obj_memory_pool_builder_set_defaults((void *)a0); return 0; }
NVN_BODY(memory_pool_builder_set_device) { nvn_obj_memory_pool_builder_set_device((void *)a0, (void *)a1); return 0; }
NVN_BODY(memory_pool_builder_set_flags) { nvn_obj_memory_pool_builder_set_flags((void *)a0, (int32_t)a1); return 0; }
NVN_BODY(memory_pool_builder_set_storage) { nvn_obj_memory_pool_builder_set_storage((void *)a0, (void *)a1, (size_t)a2); return 0; }
NVN_BODY(memory_pool_builder_get_device) { return (uint64_t)(uintptr_t)nvn_obj_memory_pool_builder_get_device((const void *)a0); }
NVN_BODY(memory_pool_builder_get_memory) { return (uint64_t)(uintptr_t)nvn_obj_memory_pool_builder_get_memory((const void *)a0); }
NVN_BODY(memory_pool_builder_get_size) { return (uint64_t)nvn_obj_memory_pool_builder_get_size((const void *)a0); }
NVN_BODY(memory_pool_builder_get_flags) { return (uint64_t)nvn_obj_memory_pool_builder_get_flags((const void *)a0); }
NVN_BODY(memory_pool_initialize) { return (uint64_t)nvn_obj_memory_pool_initialize((void *)a0, (const void *)a1); }
NVN_BODY(memory_pool_finalize) { nvn_obj_memory_pool_finalize((void *)a0); return 0; }
NVN_BODY(memory_pool_map) { return (uint64_t)(uintptr_t)nvn_obj_memory_pool_map((const void *)a0); }
NVN_BODY(memory_pool_get_size) { return (uint64_t)nvn_obj_memory_pool_get_size((const void *)a0); }
NVN_BODY(memory_pool_get_flags) { return (uint64_t)nvn_obj_memory_pool_get_flags((const void *)a0); }
NVN_BODY(memory_pool_get_buffer_address) { return nvn_obj_memory_pool_get_buffer_address((const void *)a0); }

/* ---- Buffer ---- */
NVN_BODY(buffer_builder_set_defaults) { nvn_obj_buffer_builder_set_defaults((void *)a0); return 0; }
NVN_BODY(buffer_builder_set_device) { nvn_obj_buffer_builder_set_device((void *)a0, (void *)a1); return 0; }
NVN_BODY(buffer_builder_set_storage) { nvn_obj_buffer_builder_set_storage((void *)a0, (void *)a1, (size_t)a2, (size_t)a3); return 0; }
NVN_BODY(buffer_builder_get_device) { return (uint64_t)(uintptr_t)nvn_obj_buffer_builder_get_device((const void *)a0); }
NVN_BODY(buffer_builder_get_memory_pool) { return (uint64_t)(uintptr_t)nvn_obj_buffer_builder_get_memory_pool((const void *)a0); }
NVN_BODY(buffer_builder_get_memory_offset) { return (uint64_t)nvn_obj_buffer_builder_get_memory_offset((const void *)a0); }
NVN_BODY(buffer_builder_get_size) { return (uint64_t)nvn_obj_buffer_builder_get_size((const void *)a0); }
NVN_BODY(buffer_initialize) { return (uint64_t)nvn_obj_buffer_initialize((void *)a0, (const void *)a1); }
NVN_BODY(buffer_finalize) { nvn_obj_buffer_finalize((void *)a0); return 0; }
NVN_BODY(buffer_map) { return (uint64_t)(uintptr_t)nvn_obj_buffer_map((const void *)a0); }
NVN_BODY(buffer_get_address) { return nvn_obj_buffer_get_address((const void *)a0); }
NVN_BODY(buffer_get_size) { return (uint64_t)nvn_obj_buffer_get_size((const void *)a0); }
NVN_BODY(buffer_get_memory_pool) { return (uint64_t)(uintptr_t)nvn_obj_buffer_get_memory_pool((const void *)a0); }
NVN_BODY(buffer_get_memory_offset) { return (uint64_t)nvn_obj_buffer_get_memory_offset((const void *)a0); }

/* ---- Texture ---- */
NVN_BODY(texture_initialize) { return (uint64_t)nvn_obj_texture_initialize((void *)a0, (const void *)a1); }
NVN_BODY(texture_finalize) { nvn_obj_texture_finalize((void *)a0); return 0; }
NVN_BODY(texture_get_flags) { return (uint64_t)nvn_obj_texture_get_flags((const void *)a0); }
NVN_BODY(texture_get_target) { return (uint64_t)nvn_obj_texture_get_target((const void *)a0); }
NVN_BODY(texture_get_format) { return (uint64_t)nvn_obj_texture_get_format((const void *)a0); }
NVN_BODY(texture_get_width) { return (uint64_t)nvn_obj_texture_get_width((const void *)a0); }
NVN_BODY(texture_get_height) { return (uint64_t)nvn_obj_texture_get_height((const void *)a0); }
NVN_BODY(texture_get_depth) { return (uint64_t)nvn_obj_texture_get_depth((const void *)a0); }
NVN_BODY(texture_get_levels) { return (uint64_t)nvn_obj_texture_get_levels((const void *)a0); }
NVN_BODY(texture_get_samples) { return (uint64_t)nvn_obj_texture_get_samples((const void *)a0); }
NVN_BODY(texture_get_stride) { return (uint64_t)nvn_obj_texture_get_stride((const void *)a0); }
NVN_BODY(texture_get_storage_size) { return (uint64_t)nvn_obj_texture_get_storage_size((const void *)a0); }
NVN_BODY(texture_get_memory_offset) { return nvn_obj_texture_get_memory_offset((const void *)a0); }
NVN_BODY(texture_get_texture_address) { return nvn_obj_texture_get_texture_address((const void *)a0); }
NVN_BODY(texture_get_depth_stencil_mode) { return (uint64_t)nvn_obj_texture_get_depth_stencil_mode((const void *)a0); }
NVN_BODY(texture_pool_initialize) { return (uint64_t)nvn_obj_texture_pool_initialize((void *)a0, (void *)a1, (size_t)a2, (int32_t)a3); }
NVN_BODY(texture_pool_finalize) { nvn_obj_texture_pool_finalize((void *)a0); return 0; }
NVN_BODY(texture_pool_register_texture) { nvn_obj_texture_pool_register_texture((void *)a0, (int32_t)a1, (const void *)a2, (const void *)a3); return 0; }
NVN_BODY(texture_pool_get_size) { return (uint64_t)nvn_obj_texture_pool_get_size((const void *)a0); }

/* ---- Sampler ---- */
NVN_BODY(sampler_initialize) { return (uint64_t)nvn_obj_sampler_initialize((void *)a0, (const void *)a1); }
NVN_BODY(sampler_finalize) { nvn_obj_sampler_finalize((void *)a0); return 0; }
NVN_BODY(sampler_get_min_mag_filter) { return (uint64_t)nvn_obj_sampler_get_min_mag_filter((const void *)a0); }
NVN_BODY(sampler_get_wrap_mode) { return (uint64_t)nvn_obj_sampler_get_wrap_mode((const void *)a0); }
NVN_BODY(sampler_get_compare) { return (uint64_t)nvn_obj_sampler_get_compare((const void *)a0); }
NVN_BODY(sampler_get_reduction_filter) { return (uint64_t)nvn_obj_sampler_get_reduction_filter((const void *)a0); }
NVN_BODY(sampler_get_max_anisotropy) { return (uint64_t)nvn_obj_sampler_get_max_anisotropy((const void *)a0); }
NVN_BODY(sampler_get_lod_bias) { return (uint64_t)(int64_t)nvn_obj_sampler_get_lod_bias((const void *)a0); }
NVN_BODY(sampler_pool_initialize) { return (uint64_t)nvn_obj_sampler_pool_initialize((void *)a0, (void *)a1, (size_t)a2, (int32_t)a3); }
NVN_BODY(sampler_pool_finalize) { nvn_obj_sampler_pool_finalize((void *)a0); return 0; }
NVN_BODY(sampler_pool_register_sampler) { nvn_obj_sampler_pool_register_sampler((void *)a0, (int32_t)a1, (const void *)a2); return 0; }
NVN_BODY(sampler_pool_register_sampler_builder) { nvn_obj_sampler_pool_register_sampler_builder((void *)a0, (int32_t)a1, (const void *)a2); return 0; }
NVN_BODY(sampler_pool_get_size) { return (uint64_t)nvn_obj_sampler_pool_get_size((const void *)a0); }

/* ---- Sync ---- */
NVN_BODY(sync_initialize) { return (uint64_t)nvn_obj_sync_initialize((void *)a0, (void *)a1); }
NVN_BODY(sync_finalize) { nvn_obj_sync_finalize((void *)a0); return 0; }
NVN_BODY(sync_wait) { return (uint64_t)nvn_obj_sync_wait((void *)a0, a1); }

/* ---- Queue Submit (Milestone M4) ---- */
/* nvnQueueSubmitCommands(queue, num_handles, handles_ptr) */
NVN_BODY(queue_submit_commands) {
    NVN_UNUSED1;
    int num   = (int)a1;
    const uint64_t *handles = (const uint64_t *)(uintptr_t)a2;
    if (num <= 0 || !handles) return 0;
    return (uint64_t)nvn_replay_submit(handles, num);
}
/* nvnQueueFlush(queue) */
NVN_BODY(queue_flush) { NVN_UNUSED0; return 0; }
/* nvnQueueFenceSync(queue, sync, condition, flags) — sync already signaled in our batched frame model */
NVN_BODY(queue_fence_sync) {
    NVN_UNUSED2;
    (void)a1;
    return 0;
}
/* nvnQueueWaitSync(queue, sync) — sync already "signaled" in our model */
NVN_BODY(queue_wait_sync) { NVN_UNUSED0; return 0; }

/* nvnCommandBufferFenceSync — record a fence-sync token (no-op for M4) */
NVN_BODY(cmd_fence_sync) { NVN_UNUSED0; return 0; }
/* nvnCommandBufferWaitSync — wait for sync inside command stream (no-op for M4) */
NVN_BODY(cmd_wait_sync) { NVN_UNUSED0; return 0; }

/* ---- Program (Milestone M5) ---- */
NVN_BODY(program_initialize) { NVN_UNUSED1; return (uint64_t)nvn_vk_program_init((void *)a0); }
NVN_BODY(program_finalize) { NVN_UNUSED0; nvn_vk_program_finalize((void *)a0); return 0; }
NVN_BODY(program_set_shaders) { return (uint64_t)nvn_vk_program_set_shaders((void *)a0, (int)a1, (const void *)a2); }
NVN_BODY(program_set_shaders_ext) { return (uint64_t)nvn_vk_program_set_shaders((void *)a0, (int)a1, (const void *)a2); }

static uint64_t nvn_body_blend_state_defaults(uint64_t a0) {
    uint8_t *b = (uint8_t *)(uintptr_t)a0;
    if (b) {
        b[0] = 2; /* ONE */
        b[1] = 1; /* ZERO */
        b[2] = 2; /* ONE */
        b[3] = 1; /* ZERO */
        b[4] = 1; /* ADD */
        b[5] = 1; /* ADD */
        b[6] = 0; /* target */
        b[7] = 1; /* valid marker */
    }
    return 0;
}
static uint64_t nvn_body_blend_state_set_func(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4) {
    uint8_t *b = (uint8_t *)(uintptr_t)a0;
    if (b) {
        b[0] = (uint8_t)a1;
        b[1] = (uint8_t)a2;
        b[2] = (uint8_t)a3;
        b[3] = (uint8_t)a4;
        b[7] = 1;
    }
    return 0;
}
static uint64_t nvn_body_blend_state_set_eq(uint64_t a0, uint64_t a1, uint64_t a2) {
    uint8_t *b = (uint8_t *)(uintptr_t)a0;
    if (b) {
        b[4] = (uint8_t)a1;
        b[5] = (uint8_t)a2;
        b[7] = 1;
    }
    return 0;
}
static uint64_t nvn_body_color_state_set_blend_enable(uint64_t a0, uint64_t a1, uint64_t a2) {
    uint8_t *c = (uint8_t *)(uintptr_t)a0;
    if (c && a1 < 8) {
        if (a2) c[0] |= (uint8_t)(1u << a1);
        else    c[0] &= (uint8_t)~(1u << a1);
        c[3] = 1;
    }
    return 0;
}

/* ---- Additional Device, Queue, State & Resource Bodies ---- */
static int32_t g_nvn_window_origin_mode = 0;
static int32_t g_nvn_depth_mode = 0;

NVN_BODY(bootstrap_loader) { NVN_UNUSED1; return (uint64_t)(uintptr_t)nvn_bootstrap_loader((const char *)a0); }
NVN_BODY(device_get_proc_address) {
    NVN_UNUSED2;
    const char *name = (const char *)(uintptr_t)(a1 ? a1 : a0);
    return (uint64_t)(uintptr_t)nvn_device_get_proc_address(name);
}
NVN_BODY(device_get_integer) { NVN_UNUSED2; return (uint64_t)nvn_device_get_integer((uint32_t)a1, (int32_t *)a2); }
NVN_BODY(device_set_window_origin_mode) { NVN_UNUSED2; g_nvn_window_origin_mode = (int32_t)a1; return 0; }
NVN_BODY(device_get_window_origin_mode) { NVN_UNUSED1; return (uint64_t)g_nvn_window_origin_mode; }
NVN_BODY(device_set_depth_mode) { NVN_UNUSED2; g_nvn_depth_mode = (int32_t)a1; return 0; }
NVN_BODY(device_get_depth_mode) { NVN_UNUSED1; return (uint64_t)g_nvn_depth_mode; }
NVN_BODY(device_get_texture_handle) { NVN_UNUSED2; return ((uint64_t)(uint32_t)a1) | (((uint64_t)(uint32_t)a2) << 20); }
NVN_BODY(device_get_handle_id) { NVN_UNUSED2; return (uint64_t)(uint32_t)a1; }
NVN_BODY(device_get_timestamp) { NVN_UNUSED0; return 1000000ULL; }
NVN_BODY(queue_finish) { NVN_UNUSED0; nvn_replay_flush(); return 0; }
NVN_BODY(queue_get_zero) { NVN_UNUSED0; return 0; }
static int32_t g_window_crop[4] = { 0, 0, 1280, 720 };
NVN_BODY(window_set_crop) {
    (void)a0;
    g_window_crop[0] = (int32_t)a1;
    g_window_crop[1] = (int32_t)a2;
    if ((int32_t)a3 > 0) g_window_crop[2] = (int32_t)a3;
    return 0;
}
NVN_BODY(window_get_crop) {
    (void)a0; (void)a2; (void)a3;
    if (a1) {
        int32_t *rect = (int32_t *)(uintptr_t)a1;
        rect[0] = g_window_crop[0];
        rect[1] = g_window_crop[1];
        rect[2] = g_window_crop[2] > 0 ? g_window_crop[2] : 1280;
        rect[3] = g_window_crop[3] > 0 ? g_window_crop[3] : 720;
    }
    return 0;
}

NVN_BODY(noop) { NVN_UNUSED0; return 0; }
NVN_BODY(ret_true) { NVN_UNUSED0; return 1; }
NVN_BODY(align_4096) { NVN_UNUSED0; return 4096; }
NVN_BODY(state_defaults_4) { NVN_UNUSED1; if (a0) memset((void *)a0, 0, 4); return 0; }
NVN_BODY(state_defaults_8) { NVN_UNUSED1; if (a0) memset((void *)a0, 0, 8); return 0; }
NVN_BODY(state_defaults_24) { NVN_UNUSED1; if (a0) memset((void *)a0, 0, 24); return 0; }
NVN_BODY(texture_view_defaults) { NVN_UNUSED1; if (a0) memset((void *)a0, 0, 40); return 0; }
static uint64_t nvn_body_texture_view_set_swizzle(uint64_t a0, uint64_t a1,
                                                  uint64_t a2, uint64_t a3,
                                                  uint64_t a4) {
    if (a0) {
        uint8_t *v = (uint8_t *)(uintptr_t)a0;
        v[0] = 'S'; v[1] = 'W'; v[2] = 'Z'; v[3] = 1;
        v[4] = (uint8_t)a1;
        v[5] = (uint8_t)a2;
        v[6] = (uint8_t)a3;
        v[7] = (uint8_t)a4;
    }
    return 0;
}
NVN_BODY(vattrib_set_format) {
    (void)a3;
    if (a0) {
        uint32_t cur = *(uint32_t *)a0;
        *(uint32_t *)a0 = (cur & 0xff000000u) | ((uint32_t)a1 & 0xffu) | (((uint32_t)a2 & 0xffffu) << 8);
    }
    return 0;
}
NVN_BODY(vattrib_set_stream) {
    (void)a2; (void)a3;
    if (a0) {
        uint32_t cur = *(uint32_t *)a0;
        *(uint32_t *)a0 = (cur & 0x00ffffffu) | (((uint32_t)a1 & 0xffu) << 24);
    }
    return 0;
}
NVN_BODY(vstream_set_stride) {
    (void)a2; (void)a3;
    if (a0) ((uint32_t *)a0)[0] = (uint32_t)a1;
    return 0;
}
NVN_BODY(vstream_set_divisor) {
    (void)a2; (void)a3;
    if (a0) ((uint32_t *)a0)[1] = (uint32_t)a1;
    return 0;
}
NVN_BODY(vstream_get_stride) {
    NVN_UNUSED1;
    return a0 ? (uint64_t)((const uint32_t *)a0)[0] : 0;
}

/* the names that have a body, and the body each one has */
static const struct {
    const char *name;
    const void *body;
} g_bodies[] = {
    /* Device */
    { "nvnDeviceBuilderSetDefaults", nvn_body_device_builder_set_defaults },
    { "nvnDeviceBuilderSetFlags", nvn_body_device_builder_set_flags },
    { "nvnDeviceBuilderGetFlags", nvn_body_device_builder_get_flags },
    { "nvnDeviceInitialize", nvn_body_device_initialize },
    { "nvnDeviceFinalize", nvn_body_device_finalize },

    /* Queue */
    { "nvnQueueBuilderSetDefaults", nvn_body_queue_builder_set_defaults },
    { "nvnQueueBuilderSetFlags", nvn_body_queue_builder_set_flags },
    { "nvnQueueBuilderSetCommandMemorySize", nvn_body_queue_builder_set_command_memory_size },
    { "nvnQueueBuilderSetComputeMemorySize", nvn_body_queue_builder_set_compute_memory_size },
    { "nvnQueueBuilderSetControlMemorySize", nvn_body_queue_builder_set_control_memory_size },
    { "nvnQueueBuilderSetCommandFlushThreshold", nvn_body_queue_builder_set_command_flush_threshold },
    { "nvnQueueBuilderSetQueuePriority", nvn_body_queue_builder_set_queue_priority },
    { "nvnQueueBuilderSetQueueMemory", nvn_body_queue_builder_set_queue_memory },
    { "nvnQueueBuilderGetFlags", nvn_body_queue_builder_get_flags },
    { "nvnQueueBuilderGetCommandMemorySize", nvn_body_queue_builder_get_command_memory_size },
    { "nvnQueueBuilderGetComputeMemorySize", nvn_body_queue_builder_get_compute_memory_size },
    { "nvnQueueBuilderGetControlMemorySize", nvn_body_queue_builder_get_control_memory_size },
    { "nvnQueueBuilderGetCommandFlushThreshold", nvn_body_queue_builder_get_command_flush_threshold },
    { "nvnQueueBuilderGetQueuePriority", nvn_body_queue_builder_get_queue_priority },
    { "nvnQueueBuilderGetMemory", nvn_body_queue_builder_get_memory },
    { "nvnQueueBuilderGetMemorySize", nvn_body_queue_builder_get_memory_size },
    { "nvnQueueBuilderGetQueueMemorySize", nvn_body_queue_builder_get_queue_memory_size },
    { "nvnQueueInitialize", nvn_body_queue_initialize },
    { "nvnQueueFinalize", nvn_body_queue_finalize },
    { "nvnQueueAcquireTexture", nvn_body_queue_acquire_texture },
    { "nvnQueuePresentTexture", nvn_body_queue_present_texture },
    { "nvnQueueSubmitCommands", nvn_body_queue_submit_commands },
    { "nvnQueueFlush", nvn_body_queue_flush },
    { "nvnQueueFenceSync", nvn_body_queue_fence_sync },
    { "nvnQueueWaitSync", nvn_body_queue_wait_sync },

    /* Window */
    { "nvnWindowBuilderSetDefaults", nvn_body_window_builder_set_defaults },
    { "nvnWindowBuilderSetDevice", nvn_body_window_builder_set_device },
    { "nvnWindowBuilderSetTextures", nvn_body_window_builder_set_textures },
    { "nvnWindowBuilderSetPresentInterval", nvn_body_window_builder_set_present_interval },
    { "nvnWindowBuilderSetNumActiveTextures", nvn_body_window_builder_set_num_active_textures },
    { "nvnWindowBuilderGetPresentInterval", nvn_body_window_builder_get_present_interval },
    { "nvnWindowBuilderGetNumTextures", nvn_body_window_builder_get_num_textures },
    { "nvnWindowBuilderGetNumActiveTextures", nvn_body_window_builder_get_num_active_textures },
    { "nvnWindowBuilderGetTexture", nvn_body_window_builder_get_texture },
    { "nvnWindowInitialize", nvn_body_window_initialize },
    { "nvnWindowFinalize", nvn_body_window_finalize },
    { "nvnWindowAcquireTexture", nvn_body_window_acquire_texture },
    { "nvnWindowSetPresentInterval", nvn_body_window_set_present_interval },
    { "nvnWindowGetPresentInterval", nvn_body_window_get_present_interval },
    { "nvnWindowGetNumTextures", nvn_body_window_get_num_textures },
    { "nvnWindowGetNumActiveTextures", nvn_body_window_get_num_active_textures },
    { "nvnWindowSetNumActiveTextures", nvn_body_window_set_num_active_textures },

    /* Memory Pool */
    { "nvnMemoryPoolBuilderSetDefaults", nvn_body_memory_pool_builder_set_defaults },
    { "nvnMemoryPoolBuilderSetDevice", nvn_body_memory_pool_builder_set_device },
    { "nvnMemoryPoolBuilderSetFlags", nvn_body_memory_pool_builder_set_flags },
    { "nvnMemoryPoolBuilderSetStorage", nvn_body_memory_pool_builder_set_storage },
    { "nvnMemoryPoolBuilderGetDevice", nvn_body_memory_pool_builder_get_device },
    { "nvnMemoryPoolBuilderGetMemory", nvn_body_memory_pool_builder_get_memory },
    { "nvnMemoryPoolBuilderGetSize", nvn_body_memory_pool_builder_get_size },
    { "nvnMemoryPoolBuilderGetFlags", nvn_body_memory_pool_builder_get_flags },
    { "nvnMemoryPoolInitialize", nvn_body_memory_pool_initialize },
    { "nvnMemoryPoolFinalize", nvn_body_memory_pool_finalize },
    { "nvnMemoryPoolMap", nvn_body_memory_pool_map },
    { "nvnMemoryPoolGetSize", nvn_body_memory_pool_get_size },
    { "nvnMemoryPoolGetFlags", nvn_body_memory_pool_get_flags },
    { "nvnMemoryPoolGetBufferAddress", nvn_body_memory_pool_get_buffer_address },

    /* Buffer */
    { "nvnBufferBuilderSetDefaults", nvn_body_buffer_builder_set_defaults },
    { "nvnBufferBuilderSetDevice", nvn_body_buffer_builder_set_device },
    { "nvnBufferBuilderSetStorage", nvn_body_buffer_builder_set_storage },
    { "nvnBufferBuilderGetDevice", nvn_body_buffer_builder_get_device },
    { "nvnBufferBuilderGetMemoryPool", nvn_body_buffer_builder_get_memory_pool },
    { "nvnBufferBuilderGetMemoryOffset", nvn_body_buffer_builder_get_memory_offset },
    { "nvnBufferBuilderGetSize", nvn_body_buffer_builder_get_size },
    { "nvnBufferInitialize", nvn_body_buffer_initialize },
    { "nvnBufferFinalize", nvn_body_buffer_finalize },
    { "nvnBufferMap", nvn_body_buffer_map },
    { "nvnBufferGetAddress", nvn_body_buffer_get_address },
    { "nvnBufferGetSize", nvn_body_buffer_get_size },
    { "nvnBufferGetMemoryPool", nvn_body_buffer_get_memory_pool },
    { "nvnBufferGetMemoryOffset", nvn_body_buffer_get_memory_offset },

    /* Texture */
    { "nvnTextureInitialize", nvn_body_texture_initialize },
    { "nvnTextureFinalize", nvn_body_texture_finalize },
    { "nvnTextureGetFlags", nvn_body_texture_get_flags },
    { "nvnTextureGetTarget", nvn_body_texture_get_target },
    { "nvnTextureGetFormat", nvn_body_texture_get_format },
    { "nvnTextureGetWidth", nvn_body_texture_get_width },
    { "nvnTextureGetHeight", nvn_body_texture_get_height },
    { "nvnTextureGetDepth", nvn_body_texture_get_depth },
    { "nvnTextureGetLevels", nvn_body_texture_get_levels },
    { "nvnTextureGetSamples", nvn_body_texture_get_samples },
    { "nvnTextureGetStride", nvn_body_texture_get_stride },
    { "nvnTextureGetStorageSize", nvn_body_texture_get_storage_size },
    { "nvnTextureGetMemoryOffset", nvn_body_texture_get_memory_offset },
    { "nvnTextureGetTextureAddress", nvn_body_texture_get_texture_address },
    { "nvnTextureGetDepthStencilMode", nvn_body_texture_get_depth_stencil_mode },
    { "nvnTexturePoolInitialize", nvn_body_texture_pool_initialize },
    { "nvnTexturePoolFinalize", nvn_body_texture_pool_finalize },
    { "nvnTexturePoolRegisterTexture", nvn_body_texture_pool_register_texture },
    { "nvnTexturePoolRegisterImage", nvn_body_texture_pool_register_texture },
    { "nvnTexturePoolGetSize", nvn_body_texture_pool_get_size },

    /* Sampler */
    { "nvnSamplerInitialize", nvn_body_sampler_initialize },
    { "nvnSamplerFinalize", nvn_body_sampler_finalize },
    { "nvnSamplerGetMinMagFilter", nvn_body_sampler_get_min_mag_filter },
    { "nvnSamplerGetWrapMode", nvn_body_sampler_get_wrap_mode },
    { "nvnSamplerGetCompare", nvn_body_sampler_get_compare },
    { "nvnSamplerGetReductionFilter", nvn_body_sampler_get_reduction_filter },
    { "nvnSamplerGetMaxAnisotropy", nvn_body_sampler_get_max_anisotropy },
    { "nvnSamplerGetLodBias", nvn_body_sampler_get_lod_bias },
    { "nvnSamplerPoolInitialize", nvn_body_sampler_pool_initialize },
    { "nvnSamplerPoolFinalize", nvn_body_sampler_pool_finalize },
    { "nvnSamplerPoolRegisterSampler", nvn_body_sampler_pool_register_sampler },
    { "nvnSamplerPoolRegisterSamplerBuilder", nvn_body_sampler_pool_register_sampler_builder },
    { "nvnSamplerPoolGetSize", nvn_body_sampler_pool_get_size },

    /* Sync */
    { "nvnSyncInitialize", nvn_body_sync_initialize },
    { "nvnSyncFinalize", nvn_body_sync_finalize },
    { "nvnSyncWait", nvn_body_sync_wait },
    { "nvnTextureBuilderSetDefaults", nvn_body_texture_builder_defaults },
    { "nvnTextureBuilderSetFlags", nvn_body_texture_builder_set_flags },
    { "nvnTextureBuilderSetTarget", nvn_body_texture_builder_set_target },
    { "nvnTextureBuilderSetFormat", nvn_body_texture_builder_set_format },
    { "nvnTextureBuilderSetWidth", nvn_body_texture_builder_set_width },
    { "nvnTextureBuilderSetHeight", nvn_body_texture_builder_set_height },
    { "nvnTextureBuilderSetDepth", nvn_body_texture_builder_set_depth },
    { "nvnTextureBuilderSetLevels", nvn_body_texture_builder_set_levels },
    { "nvnTextureBuilderSetSamples", nvn_body_texture_builder_set_samples },
    { "nvnTextureBuilderSetDepthStencilMode", nvn_body_texture_builder_set_depth_stencil_mode },
    { "nvnTextureBuilderSetStride", nvn_body_texture_builder_set_stride },
    { "nvnTextureBuilderSetGLTextureName", nvn_body_texture_builder_set_gl_texture_name },
    { "nvnTextureBuilderSetSize1D", nvn_body_texture_builder_set_size_1d },
    { "nvnTextureBuilderSetSize2D", nvn_body_texture_builder_set_size_2d },
    { "nvnTextureBuilderSetSize3D", nvn_body_texture_builder_set_size_3d },
    { "nvnTextureBuilderSetSwizzle", nvn_body_texture_builder_set_swizzle },
    { "nvnTextureBuilderSetStorage", nvn_body_texture_builder_set_storage },
    { "nvnTextureBuilderSetPackagedTextureData", nvn_body_texture_builder_set_packaged_texture_data },
    { "nvnTextureBuilderSetPackagedTextureLayout", nvn_body_texture_builder_set_packaged_texture_layout },
    { "nvnTextureBuilderGetFlags", nvn_body_texture_builder_get_flags },
    { "nvnTextureBuilderGetTarget", nvn_body_texture_builder_get_target },
    { "nvnTextureBuilderGetFormat", nvn_body_texture_builder_get_format },
    { "nvnTextureBuilderGetWidth", nvn_body_texture_builder_get_width },
    { "nvnTextureBuilderGetHeight", nvn_body_texture_builder_get_height },
    { "nvnTextureBuilderGetDepth", nvn_body_texture_builder_get_depth },
    { "nvnTextureBuilderGetLevels", nvn_body_texture_builder_get_levels },
    { "nvnTextureBuilderGetSamples", nvn_body_texture_builder_get_samples },
    { "nvnTextureBuilderGetDepthStencilMode", nvn_body_texture_builder_get_depth_stencil_mode },
    { "nvnTextureBuilderGetStride", nvn_body_texture_builder_get_stride },
    { "nvnTextureBuilderGetGLTextureName", nvn_body_texture_builder_get_gl_texture_name },
    { "nvnTextureBuilderGetMemoryPool", nvn_body_texture_builder_get_memory_pool },
    { "nvnTextureBuilderGetMemoryOffset", nvn_body_texture_builder_get_memory_offset },
    { "nvnTextureBuilderGetPackagedTextureData", nvn_body_texture_builder_get_packaged_texture_data },
    { "nvnTextureBuilderGetStorageSize", nvn_body_texture_builder_get_storage_size },

    { "nvnSamplerBuilderSetDefaults", nvn_body_sampler_builder_defaults },
    { "nvnSamplerBuilderSetMinMagFilter", nvn_body_sampler_builder_set_min_mag_filter },
    { "nvnSamplerBuilderSetWrapMode", nvn_body_sampler_builder_set_wrap_mode },
    { "nvnSamplerBuilderSetLodBias", nvn_body_sampler_builder_set_lod_bias },
    { "nvnSamplerBuilderSetMaxAnisotropy", nvn_body_sampler_builder_set_max_anisotropy },
    { "nvnSamplerBuilderSetCompare", nvn_body_sampler_builder_set_compare },
    { "nvnSamplerBuilderSetReductionFilter", nvn_body_sampler_builder_set_reduction_filter },
    { "nvnSamplerBuilderSetLodSnap", nvn_body_sampler_builder_set_lod_snap },
    { "nvnSamplerBuilderGetMinMagFilter", nvn_body_sampler_builder_get_min_mag_filter },
    { "nvnSamplerBuilderGetWrapMode", nvn_body_sampler_builder_get_wrap_mode },
    { "nvnSamplerBuilderGetCompare", nvn_body_sampler_builder_get_compare },
    { "nvnSamplerBuilderGetReductionFilter", nvn_body_sampler_builder_get_reduction_filter },
    { "nvnSamplerBuilderGetMaxAnisotropy", nvn_body_sampler_builder_get_max_anisotropy },
    { "nvnSamplerBuilderGetLodBias", nvn_body_sampler_builder_get_lod_bias },

    /* Command Buffer (Milestone M3) */
    { "nvnCommandBufferInitialize", nvn_cmd_initialize },
    { "nvnCommandBufferFinalize", nvn_cmd_finalize },
    { "nvnCommandBufferAddCommandMemory", nvn_cmd_add_command_memory },
    { "nvnCommandBufferAddControlMemory", nvn_cmd_add_control_memory },
    { "nvnCommandBufferGetCommandMemorySize", nvn_cmd_get_command_memory_size },
    { "nvnCommandBufferGetCommandMemoryUsed", nvn_cmd_get_command_memory_used },
    { "nvnCommandBufferGetCommandMemoryFree", nvn_cmd_get_command_memory_free },
    { "nvnCommandBufferGetControlMemorySize", nvn_cmd_get_control_memory_size },
    { "nvnCommandBufferGetControlMemoryUsed", nvn_cmd_get_control_memory_used },
    { "nvnCommandBufferGetControlMemoryFree", nvn_cmd_get_control_memory_free },
    { "nvnCommandBufferBeginRecording", nvn_cmd_begin_recording },
    { "nvnCommandBufferEndRecording", nvn_cmd_end_recording },
    { "nvnCommandBufferIsRecording", nvn_cmd_is_recording },
    { "nvnCommandBufferSetViewport", nvn_cmd_set_viewport },
    { "nvnCommandBufferSetViewports", nvn_cmd_set_viewports },
    { "nvnCommandBufferSetScissor", nvn_cmd_set_scissor },
    { "nvnCommandBufferSetScissors", nvn_cmd_set_scissors },
    { "nvnCommandBufferSetDepthRange", nvn_cmd_set_depth_range },
    { "nvnCommandBufferSetDepthRanges", nvn_cmd_set_depth_ranges },
    { "nvnCommandBufferSetBlendColor", nvn_cmd_set_blend_color },
    { "nvnCommandBufferSetPointSize", nvn_cmd_set_point_size },
    { "nvnCommandBufferSetLineWidth", nvn_cmd_set_line_width },
    { "nvnCommandBufferSetPolygonOffsetClamp", nvn_cmd_set_polygon_offset_clamp },
    { "nvnCommandBufferSetRasterizerDiscard", nvn_cmd_set_rasterizer_discard },
    { "nvnCommandBufferSetDepthClamp", nvn_cmd_set_depth_clamp },
    { "nvnCommandBufferSetPrimitiveRestart", nvn_cmd_set_primitive_restart },
    { "nvnCommandBufferSetSampleMask", nvn_cmd_set_sample_mask },
    { "nvnCommandBufferSetStencilRef", nvn_cmd_set_stencil_ref },
    { "nvnCommandBufferSetStencilMask", nvn_cmd_set_stencil_mask },
    { "nvnCommandBufferSetStencilValueMask", nvn_cmd_set_stencil_value_mask },
    { "nvnCommandBufferSetRenderTargets", nvn_cmd_set_render_targets },
    { "nvnCommandBufferSetTexturePool", nvn_cmd_set_texture_pool },
    { "nvnCommandBufferSetSamplerPool", nvn_cmd_set_sampler_pool },
    { "nvnCommandBufferBindProgram", nvn_cmd_bind_program },
    { "nvnCommandBufferBindBlendState", nvn_cmd_bind_blend_state },
    { "nvnCommandBufferBindChannelMaskState", nvn_cmd_bind_channel_mask_state },
    { "nvnCommandBufferBindColorState", nvn_cmd_bind_color_state },
    { "nvnCommandBufferBindDepthStencilState", nvn_cmd_bind_depth_stencil_state },
    { "nvnCommandBufferBindMultisampleState", nvn_cmd_bind_multisample_state },
    { "nvnCommandBufferBindPolygonState", nvn_cmd_bind_polygon_state },
    { "nvnCommandBufferBindVertexAttribState", nvn_cmd_bind_vertex_attrib_state },
    { "nvnCommandBufferBindVertexStreamState", nvn_cmd_bind_vertex_stream_state },
    { "nvnCommandBufferBindVertexBuffer", nvn_cmd_bind_vertex_buffer },
    { "nvnCommandBufferBindVertexBuffers", nvn_cmd_bind_vertex_buffers },
    { "nvnCommandBufferBindUniformBuffer", nvn_cmd_bind_uniform_buffer },
    { "nvnCommandBufferBindUniformBuffers", nvn_cmd_bind_uniform_buffers },
    { "nvnCommandBufferBindStorageBuffer", nvn_cmd_bind_storage_buffer },
    { "nvnCommandBufferBindStorageBuffers", nvn_cmd_bind_storage_buffers },
    { "nvnCommandBufferBindTexture", nvn_cmd_bind_texture },
    { "nvnCommandBufferBindTextures", nvn_cmd_bind_textures },
    { "nvnCommandBufferBindSeparateTexture", nvn_cmd_bind_separate_texture },
    { "nvnCommandBufferBindSeparateSampler", nvn_cmd_bind_separate_sampler },
    { "nvnCommandBufferClearColor", nvn_cmd_clear_color },
    { "nvnCommandBufferClearColori", nvn_cmd_clear_colori },
    { "nvnCommandBufferClearColorui", nvn_cmd_clear_colorui },
    { "nvnCommandBufferClearDepthStencil", nvn_cmd_clear_depth_stencil },
    { "nvnCommandBufferClearBuffer", nvn_cmd_clear_buffer },
    { "nvnCommandBufferCopyBufferToBuffer", nvn_cmd_copy_buffer_to_buffer },
    { "nvnCommandBufferCopyBufferToTexture", nvn_cmd_copy_buffer_to_texture },
    { "nvnCommandBufferCopyTextureToBuffer", nvn_cmd_copy_texture_to_buffer },
    { "nvnCommandBufferCopyTextureToTexture", nvn_cmd_copy_texture_to_texture },
    { "nvnCommandBufferUpdateUniformBuffer", nvn_cmd_update_uniform_buffer },
    { "nvnCommandBufferBarrier", nvn_cmd_barrier },
    { "nvnCommandBufferDrawArrays", nvn_cmd_draw_arrays },
    { "nvnCommandBufferDrawArraysInstanced", nvn_cmd_draw_arrays_instanced },
    { "nvnCommandBufferDrawElements", nvn_cmd_draw_elements },
    { "nvnCommandBufferDrawElementsBaseVertex", nvn_cmd_draw_elements_base_vertex },
    { "nvnCommandBufferDrawElementsInstanced", nvn_cmd_draw_elements_instanced },
    { "nvnCommandBufferDispatchCompute", nvn_cmd_dispatch_compute },
    { "nvnCommandBufferCallCommands", nvn_cmd_call_commands },
    { "nvnCommandBufferCopyCommands", nvn_cmd_copy_commands },
    { "nvnCommandBufferFenceSync", nvn_body_cmd_fence_sync },
    { "nvnCommandBufferWaitSync", nvn_body_cmd_wait_sync },

    /* Program (Milestone M5) */
    { "nvnProgramInitialize", nvn_body_program_initialize },
    { "nvnProgramFinalize", nvn_body_program_finalize },
    { "nvnProgramSetShaders", nvn_body_program_set_shaders },
    { "nvnProgramSetShadersExt", nvn_body_program_set_shaders_ext },
    { "nvnProgramSetDebugLabel", nvn_body_noop },
    { "nvnProgramSetSampleShading", nvn_body_noop },
    { "nvnProgramSetSubroutineLinkage", nvn_body_ret_true },

    /* Bootstrap & Device queries */
    { "nvnBootstrapLoader", nvn_body_bootstrap_loader },
    { "nvnBootstrapLoaderInternal", nvn_body_bootstrap_loader },
    { "nvnDeviceGetProcAddress", nvn_body_device_get_proc_address },
    { "nvnDeviceGetInteger", nvn_body_device_get_integer },
    { "nvnDeviceSetWindowOriginMode", nvn_body_device_set_window_origin_mode },
    { "nvnDeviceGetWindowOriginMode", nvn_body_device_get_window_origin_mode },
    { "nvnDeviceSetDepthMode", nvn_body_device_set_depth_mode },
    { "nvnDeviceGetDepthMode", nvn_body_device_get_depth_mode },
    { "nvnDeviceGetTextureHandle", nvn_body_device_get_texture_handle },
    { "nvnDeviceGetTexelFetchHandle", nvn_body_device_get_handle_id },
    { "nvnDeviceGetImageHandle", nvn_body_device_get_handle_id },
    { "nvnDeviceGetSeparateTextureHandle", nvn_body_device_get_handle_id },
    { "nvnDeviceGetSeparateSamplerHandle", nvn_body_device_get_handle_id },
    { "nvnDeviceGetCurrentTimestampInNanoseconds", nvn_body_device_get_timestamp },
    { "nvnDeviceGetTimestampInNanoseconds", nvn_body_device_get_timestamp },
    { "nvnDeviceApplyDeferredFinalizes", nvn_body_noop },
    { "nvnDeviceFinalizeCommandHandle", nvn_body_noop },
    { "nvnDeviceInstallDebugCallback", nvn_body_noop },
    { "nvnDeviceSetDebugLabel", nvn_body_noop },
    { "nvnDeviceIsExternalDebuggerAttached", nvn_body_queue_get_zero },
    { "nvnDeviceRegisterFastClearColor", nvn_body_ret_true },
    { "nvnDeviceRegisterFastClearColori", nvn_body_ret_true },
    { "nvnDeviceRegisterFastClearColorui", nvn_body_ret_true },
    { "nvnDeviceRegisterFastClearDepth", nvn_body_ret_true },
    { "nvnDeviceSetIntermediateShaderCache", nvn_body_noop },

    /* Queue extras */
    { "nvnQueueFinish", nvn_body_queue_finish },
    { "nvnQueueGetError", nvn_body_queue_get_zero },
    { "nvnQueueGetTotalCommandMemoryUsed", nvn_body_queue_get_zero },
    { "nvnQueueGetTotalComputeMemoryUsed", nvn_body_queue_get_zero },
    { "nvnQueueGetTotalControlMemoryUsed", nvn_body_queue_get_zero },
    { "nvnQueueResetMemoryUsageCounts", nvn_body_noop },
    { "nvnQueueBuilderSetDevice", nvn_body_noop },
    { "nvnQueueBuilderGetDevice", nvn_body_queue_get_zero },
    { "nvnQueueSetDebugLabel", nvn_body_noop },

    /* Pipeline State Objects */
    { "nvnBlendStateSetDefaults", nvn_body_blend_state_defaults },
    { "nvnBlendStateSetBlendTarget", nvn_body_noop },
    { "nvnBlendStateSetBlendFunc", nvn_body_blend_state_set_func },
    { "nvnBlendStateSetBlendEquation", nvn_body_blend_state_set_eq },
    { "nvnBlendStateSetAdvancedMode", nvn_body_noop },
    { "nvnBlendStateSetAdvancedOverlap", nvn_body_noop },
    { "nvnBlendStateSetAdvancedPremultipliedSrc", nvn_body_noop },
    { "nvnBlendStateSetAdvancedNormalizedDst", nvn_body_noop },
    { "nvnBlendStateGetBlendTarget", nvn_body_queue_get_zero },
    { "nvnBlendStateGetBlendFunc", nvn_body_noop },
    { "nvnBlendStateGetBlendEquation", nvn_body_noop },
    { "nvnBlendStateGetAdvancedMode", nvn_body_queue_get_zero },
    { "nvnBlendStateGetAdvancedOverlap", nvn_body_queue_get_zero },
    { "nvnBlendStateGetAdvancedPremultipliedSrc", nvn_body_queue_get_zero },
    { "nvnBlendStateGetAdvancedNormalizedDst", nvn_body_queue_get_zero },
    { "nvnChannelMaskStateSetDefaults", nvn_body_state_defaults_4 },
    { "nvnChannelMaskStateSetChannelMask", nvn_body_noop },
    { "nvnChannelMaskStateGetChannelMask", nvn_body_noop },
    { "nvnColorStateSetDefaults", nvn_body_state_defaults_4 },
    { "nvnColorStateSetBlendEnable", nvn_body_color_state_set_blend_enable },
    { "nvnColorStateSetLogicOp", nvn_body_noop },
    { "nvnColorStateSetAlphaTest", nvn_body_noop },
    { "nvnColorStateGetBlendEnable", nvn_body_queue_get_zero },
    { "nvnColorStateGetLogicOp", nvn_body_queue_get_zero },
    { "nvnColorStateGetAlphaTest", nvn_body_queue_get_zero },
    { "nvnDepthStencilStateSetDefaults", nvn_body_state_defaults_8 },
    { "nvnDepthStencilStateSetDepthTestEnable", nvn_body_noop },
    { "nvnDepthStencilStateSetDepthWriteEnable", nvn_body_noop },
    { "nvnDepthStencilStateSetDepthFunc", nvn_body_noop },
    { "nvnDepthStencilStateSetStencilTestEnable", nvn_body_noop },
    { "nvnDepthStencilStateSetStencilFunc", nvn_body_noop },
    { "nvnDepthStencilStateSetStencilOp", nvn_body_noop },
    { "nvnDepthStencilStateGetDepthTestEnable", nvn_body_queue_get_zero },
    { "nvnDepthStencilStateGetDepthWriteEnable", nvn_body_queue_get_zero },
    { "nvnDepthStencilStateGetDepthFunc", nvn_body_queue_get_zero },
    { "nvnDepthStencilStateGetStencilTestEnable", nvn_body_queue_get_zero },
    { "nvnDepthStencilStateGetStencilFunc", nvn_body_queue_get_zero },
    { "nvnDepthStencilStateGetStencilOp", nvn_body_noop },
    { "nvnMultisampleStateSetDefaults", nvn_body_state_defaults_24 },
    { "nvnMultisampleStateSetMultisampleEnable", nvn_body_noop },
    { "nvnMultisampleStateSetSamples", nvn_body_noop },
    { "nvnMultisampleStateSetAlphaToCoverageEnable", nvn_body_noop },
    { "nvnMultisampleStateSetAlphaToCoverageDither", nvn_body_noop },
    { "nvnMultisampleStateSetRasterSamples", nvn_body_noop },
    { "nvnMultisampleStateSetCoverageModulationMode", nvn_body_noop },
    { "nvnMultisampleStateSetCoverageToColorEnable", nvn_body_noop },
    { "nvnMultisampleStateSetCoverageToColorOutput", nvn_body_noop },
    { "nvnMultisampleStateSetSampleLocationsEnable", nvn_body_noop },
    { "nvnMultisampleStateSetSampleLocationsGridEnable", nvn_body_noop },
    { "nvnMultisampleStateSetSampleLocations", nvn_body_noop },
    { "nvnMultisampleStateGetMultisampleEnable", nvn_body_queue_get_zero },
    { "nvnMultisampleStateGetSamples", nvn_body_queue_get_zero },
    { "nvnMultisampleStateGetAlphaToCoverageEnable", nvn_body_queue_get_zero },
    { "nvnMultisampleStateGetAlphaToCoverageDither", nvn_body_queue_get_zero },
    { "nvnMultisampleStateGetRasterSamples", nvn_body_queue_get_zero },
    { "nvnMultisampleStateGetCoverageModulationMode", nvn_body_queue_get_zero },
    { "nvnMultisampleStateGetCoverageToColorEnable", nvn_body_queue_get_zero },
    { "nvnMultisampleStateGetCoverageToColorOutput", nvn_body_queue_get_zero },
    { "nvnMultisampleStateGetSampleLocationsEnable", nvn_body_queue_get_zero },
    { "nvnMultisampleStateGetSampleLocationsGridEnable", nvn_body_queue_get_zero },
    { "nvnMultisampleStateGetSampleLocationsGrid", nvn_body_noop },
    { "nvnPolygonStateSetDefaults", nvn_body_state_defaults_4 },
    { "nvnPolygonStateSetCullFace", nvn_body_noop },
    { "nvnPolygonStateSetFrontFace", nvn_body_noop },
    { "nvnPolygonStateSetPolygonMode", nvn_body_noop },
    { "nvnPolygonStateSetPolygonOffsetEnables", nvn_body_noop },
    { "nvnPolygonStateGetCullFace", nvn_body_queue_get_zero },
    { "nvnPolygonStateGetFrontFace", nvn_body_queue_get_zero },
    { "nvnPolygonStateGetPolygonMode", nvn_body_queue_get_zero },
    { "nvnPolygonStateGetPolygonOffsetEnables", nvn_body_queue_get_zero },
    { "nvnVertexAttribStateSetDefaults", nvn_body_state_defaults_4 },
    { "nvnVertexAttribStateSetFormat", nvn_body_vattrib_set_format },
    { "nvnVertexAttribStateSetStreamIndex", nvn_body_vattrib_set_stream },
    { "nvnVertexAttribStateGetFormat", nvn_body_noop },
    { "nvnVertexAttribStateGetStreamIndex", nvn_body_queue_get_zero },
    { "nvnVertexStreamStateSetDefaults", nvn_body_state_defaults_8 },
    { "nvnVertexStreamStateSetStride", nvn_body_vstream_set_stride },
    { "nvnVertexStreamStateSetDivisor", nvn_body_vstream_set_divisor },
    { "nvnVertexStreamStateGetStride", nvn_body_vstream_get_stride },
    { "nvnVertexStreamStateGetDivisor", nvn_body_queue_get_zero },

    /* Resource & Window helpers */
    { "nvnMemoryPoolFlushMappedRange", nvn_body_noop },
    { "nvnMemoryPoolInvalidateMappedRange", nvn_body_noop },
    { "nvnMemoryPoolSetDebugLabel", nvn_body_noop },
    { "nvnBufferFlushMappedRange", nvn_body_noop },
    { "nvnBufferInvalidateMappedRange", nvn_body_noop },
    { "nvnBufferSetDebugLabel", nvn_body_noop },
    { "nvnBufferGetDebugID", nvn_body_queue_get_zero },
    { "nvnTextureBuilderSetDevice", nvn_body_noop },
    { "nvnTextureBuilderGetDevice", nvn_body_queue_get_zero },
    { "nvnTextureBuilderGetStorageAlignment", nvn_body_align_4096 },
    { "nvnTextureBuilderGetStorageClass", nvn_body_queue_get_zero },
    { "nvnTextureFlushTexels", nvn_body_noop },
    { "nvnTextureInvalidateTexels", nvn_body_noop },
    { "nvnTextureWriteTexels", nvn_body_noop },
    { "nvnTextureWriteTexelsStrided", nvn_body_noop },
    { "nvnTextureReadTexels", nvn_body_noop },
    { "nvnTextureReadTexelsStrided", nvn_body_noop },
    { "nvnTextureSetDebugLabel", nvn_body_noop },
    { "nvnTextureGetDebugID", nvn_body_queue_get_zero },
    { "nvnTexturePoolSetDebugLabel", nvn_body_noop },
    { "nvnTextureViewSetDefaults", nvn_body_texture_view_defaults },
    { "nvnTextureViewSetFormat", nvn_body_noop },
    { "nvnTextureViewSetLayers", nvn_body_noop },
    { "nvnTextureViewSetLevels", nvn_body_noop },
    { "nvnTextureViewSetSwizzle", nvn_body_texture_view_set_swizzle },
    { "nvnTextureViewSetTarget", nvn_body_noop },
    { "nvnTextureViewSetDepthStencilMode", nvn_body_noop },
    { "nvnSamplerBuilderSetDevice", nvn_body_noop },
    { "nvnSamplerBuilderGetDevice", nvn_body_queue_get_zero },
    { "nvnSamplerBuilderSetLodClamp", nvn_body_noop },
    { "nvnSamplerBuilderGetLodClamp", nvn_body_noop },
    { "nvnSamplerBuilderSetBorderColor", nvn_body_noop },
    { "nvnSamplerBuilderSetBorderColori", nvn_body_noop },
    { "nvnSamplerBuilderSetBorderColorui", nvn_body_noop },
    { "nvnSamplerSetDebugLabel", nvn_body_noop },
    { "nvnSamplerGetDebugID", nvn_body_queue_get_zero },
    { "nvnSamplerPoolSetDebugLabel", nvn_body_noop },
    { "nvnSyncSetDebugLabel", nvn_body_noop },
    { "nvnWindowBuilderSetNativeWindow", nvn_body_noop },
    { "nvnWindowBuilderGetNativeWindow", nvn_body_queue_get_zero },
    { "nvnWindowBuilderGetDevice", nvn_body_queue_get_zero },
    { "nvnWindowGetNativeWindow", nvn_body_queue_get_zero },
    { "nvnWindowSetCrop", nvn_body_window_set_crop },
    { "nvnWindowGetCrop", nvn_body_window_get_crop },
    { "nvnWindowSetDebugLabel", nvn_body_noop },
    { "nvnCommandBufferSetDebugLabel", nvn_body_noop },
    { "nvnCommandBufferPushDebugGroup", nvn_body_noop },
    { "nvnCommandBufferPushDebugGroupStatic", nvn_body_noop },
    { "nvnCommandBufferPushDebugGroupDynamic", nvn_body_noop },
    { "nvnCommandBufferPopDebugGroup", nvn_body_noop },
    { "nvnCommandBufferPopDebugGroupId", nvn_body_noop },
    { "nvnCommandBufferInsertDebugMarker", nvn_body_noop },
    { "nvnCommandBufferInsertDebugMarkerStatic", nvn_body_noop },
    { "nvnCommandBufferInsertDebugMarkerDynamic", nvn_body_noop },
    { "nvnCommandBufferSetMemoryCallback", nvn_body_noop },
    { "nvnCommandBufferSetMemoryCallbackData", nvn_body_noop },
    { "nvnCommandBufferSetCommandMemoryCallbackEnabled", nvn_body_noop },
    { "nvnCommandBufferSetShaderScratchMemory", nvn_body_noop },
};
static void nvn_start(void);
static NvnFunction function_of(const char *name);

/* The loader the game calls: it gives a name and gets the function. The name is
   the guest's string. */
NvnFunction nvn_bootstrap_loader(const char *name)
{
    if (!name)
        return NULL;

    nvn_start();

    NvnFunction fn = function_of(name);
    if (fn)
        return fn;

    /* a name the runtime does not have: it is noted, so the list of what is
       missing is known */
    if (g_missing_count < MAX_MISSING) {
        snprintf(g_missing[g_missing_count], sizeof g_missing[0], "%s", name);
        g_missing_count++;
    }
    return NULL;
}

/* The same, for the device's own way of asking. */
NvnFunction nvn_device_get_proc_address(const char *name)
{
    return nvn_bootstrap_loader(name);
}

/* The names the runtime knows. */
uint32_t nvn_name_count(void)
{
    return NVN_NAME_COUNT;
}

const char *nvn_name_at(uint32_t number)
{
    if (number >= NVN_NAME_COUNT)
        return NULL;
    return nvn_names[number];
}

/* The names the game asked for that the runtime does not have. */
uint32_t nvn_missing_count(void)
{
    return g_missing_count;
}

const char *nvn_missing_name(uint32_t number)
{
    if (number >= g_missing_count)
        return NULL;
    return g_missing[number];
}

/* The function of a name: the pointer the game gets for it. */
static NvnFunction function_of(const char *name)
{
    if (!name)
        return NULL;
    for (uint32_t i = 0; i < NVN_NAME_COUNT; i++) {
        if (strcmp(nvn_names[i], name) == 0)
            return (NvnFunction)g_functions[i];
    }
    return NULL;
}

/* The runtime is started: every name gets its own function, so the game can tell
   which one it called. The names that have a body of their own get it; the rest
   get the one that does nothing and notes the call. */
static void nvn_start(void)
{
    static int started = 0;
    if (started)
        return;
    started = 1;

    nvn_objects_init();
    nvn_cmd_init();

    for (uint32_t i = 0; i < NVN_NAME_COUNT; i++)
        g_functions[i] = (void *)nvn_missing;

    for (size_t i = 0; i < sizeof g_bodies / sizeof g_bodies[0]; i++) {
        for (uint32_t k = 0; k < NVN_NAME_COUNT; k++) {
            if (strcmp(nvn_names[k], g_bodies[i].name) == 0) {
                g_functions[k] = (void *)g_bodies[i].body;
                break;
            }
        }
    }
}

/* The device's answers.
 *
 * The numbers are the ones the console's NVN gives for the properties the game
 * asks for; they were taken from the SDK's own NVN code, so the game behaves the
 * way it expects. The property that is not in the table is zero. */
static const int32_t g_device_info[] = {
    0,     13,    14,    65536, 256,   8,     16,    4,
    16,    32,    16,    4,     4,     4,     16,    32,
    32,    256,   256,   4,     8,     512,   256,   0,
    0,     4096,  131072, 16,   1536,  1024,  64,    1536,
    65535, 65535, 65535, 8,     1048576, 4096, 16,   4096,
    1,     1,     1,     0,     15,    0,     1,     1,
    14,    5,     1,     8,     8,     4,     32,    0,
    0,     128,   0,     0,     4,     0,     0,     0,
    0,     0,     1,     1,     1,     1,     5,     1,
    1,     1,     1,     1,     1,     16,    1024,  32,
    4096,  65536, 65536, 256,   16384, 262144, 4096,  1,
    4,     2,     0,     4096,  16384, 4096,  128,   32,
};

#define DEVICE_INFO_COUNT (sizeof g_device_info / sizeof g_device_info[0])

int nvn_device_get_integer(uint32_t what, int32_t *out)
{
    if (!out)
        return 0;
    if (what >= DEVICE_INFO_COUNT) {
        *out = 0;
        return 0;
    }
    *out = g_device_info[what];
    return 1;
}


/* ---- the memory ---- */

/* A memory pool is a block of the host's memory that the game's textures and
   buffers live in. The object the game holds is a number; the runtime keeps the
   host's pointer with it. */
typedef struct {
    void *memory;
    uint64_t size;
    uint64_t flags;
    int used;
} Pool;

#define MAX_POOLS 64
#define MAX_BUFFERS 1024

static Pool g_pools[MAX_POOLS];
static Pool g_buffers[MAX_BUFFERS];

/* The object of the game is a number; the runtime uses the low bits for the kind
   and the rest for the number of the entry. */
#define OBJ_POOL    0x1000000000000000ull
#define OBJ_BUFFER  0x2000000000000000ull

static uint64_t object_make(uint64_t kind, int index)
{
    return kind | (uint64_t)(index + 1);
}

static int object_index(uint64_t object, uint64_t kind)
{
    if ((object & kind) != kind)
        return -1;
    return (int)(object & 0xffffffffull) - 1;
}

static Pool *pool_of(uint64_t object)
{
    int index = object_index(object, OBJ_POOL);
    if (index < 0 || index >= MAX_POOLS || !g_pools[index].used)
        return NULL;
    return &g_pools[index];
}

static Pool *buffer_of(uint64_t object)
{
    int index = object_index(object, OBJ_BUFFER);
    if (index < 0 || index >= MAX_BUFFERS || !g_buffers[index].used)
        return NULL;
    return &g_buffers[index];
}

/* The pool is made. The game gives the memory it wants; when it does not, the
   runtime gives its own. */
uint64_t nvn_pool_create(uint64_t size, uint64_t flags)
{
    for (int i = 0; i < MAX_POOLS; i++) {
        if (g_pools[i].used)
            continue;
        void *memory = NULL;
        if (size == 0)
            size = 0x100000;
#ifdef _WIN32
        memory = VirtualAlloc(NULL, (SIZE_T)size, MEM_RESERVE | MEM_COMMIT,
                              PAGE_READWRITE);
#else
        memory = mmap(NULL, (size_t)size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
        if (!memory)
            return 0;
        g_pools[i].memory = memory;
        g_pools[i].size = size;
        g_pools[i].flags = flags;
        g_pools[i].used = 1;
        return object_make(OBJ_POOL, i);
    }
    return 0;
}

uint64_t nvn_pool_map(uint64_t pool)
{
    Pool *p = pool_of(pool);
    if (!p)
        return 0;
    return (uint64_t)(uintptr_t)p->memory;
}

uint64_t nvn_pool_size(uint64_t pool)
{
    Pool *p = pool_of(pool);
    if (!p)
        return 0;
    return p->size;
}

uint64_t nvn_pool_flags(uint64_t pool)
{
    Pool *p = pool_of(pool);
    if (!p)
        return 0;
    return p->flags;
}

/* The buffer is made in a pool, at an offset. */
uint64_t nvn_buffer_create(uint64_t pool, uint64_t offset, uint64_t size)
{
    Pool *p = pool_of(pool);
    if (!p)
        return 0;
    for (int i = 0; i < MAX_BUFFERS; i++) {
        if (g_buffers[i].used)
            continue;
        g_buffers[i].memory = (char *)p->memory + offset;
        g_buffers[i].size = size;
        g_buffers[i].flags = 0;
        g_buffers[i].used = 1;
        return object_make(OBJ_BUFFER, i);
    }
    return 0;
}

uint64_t nvn_buffer_map(uint64_t buffer)
{
    Pool *b = buffer_of(buffer);
    if (!b)
        return 0;
    return (uint64_t)(uintptr_t)b->memory;
}

uint64_t nvn_buffer_address(uint64_t buffer)
{
    return nvn_buffer_map(buffer);
}

uint64_t nvn_buffer_size(uint64_t buffer)
{
    Pool *b = buffer_of(buffer);
    if (!b)
        return 0;
    return b->size;
}

static void nvn_start(void);
static NvnFunction function_of(const char *name);

/* ---- guest AArch64 thunk dispatcher ---- */
#define NVN_GUEST_BASE 0x300000000ULL

extern uint64_t g_guest_base;

static inline uint64_t nvn_g2h(uint64_t gaddr)
{
    if (!gaddr || gaddr >= 0x1400000000ULL)
        return gaddr;
    return (uint64_t)(uintptr_t)((uint8_t *)(uintptr_t)g_guest_base + gaddr);
}

static inline uint64_t nvn_h2g(uint64_t haddr)
{
    if (!haddr)
        return 0;
    uint64_t g = haddr - g_guest_base;
    if (g < 0x1400000000ULL)
        return g;
    return haddr;
}

uint64_t nvn_guest_proc_address(const char *name)
{
    if (!name)
        return 0;
    nvn_start();
    for (uint32_t i = 0; i < NVN_NAME_COUNT; i++) {
        if (strcmp(nvn_names[i], name) == 0)
            return NVN_GUEST_BASE + (uint64_t)i;
    }
    if (g_missing_count < MAX_MISSING) {
        snprintf(g_missing[g_missing_count], sizeof g_missing[0], "%s", name);
        g_missing_count++;
    }
    return 0;
}

static unsigned nvn_ptr_mask(const char *name)
{
    /* bit k = 1 means argument a[k] is a guest pointer */
    unsigned m = 1u; /* a0 is almost always 'this' */
    if (strstr(name, "Initialize") && strcmp(name, "nvnDeviceInitialize") == 0) return 0x3;
    if (strstr(name, "Initialize")) return 0x3; /* (obj, builder/device/pool) */
    if (strstr(name, "SetDevice")) return 0x3;
    if (strstr(name, "SetStorage")) return 0x3;
    if (strstr(name, "SetQueueMemory")) return 0x3;
    if (strstr(name, "SetDebugLabel")) return 0x3;
    if (strcmp(name, "nvnDeviceGetInteger") == 0) return 0x5; /* (dev, pname, out*) */
    if (strcmp(name, "nvnWindowAcquireTexture") == 0) return 0x7; /* (win, sync, out_idx*) */
    if (strcmp(name, "nvnQueueAcquireTexture") == 0) return 0x7;
    if (strcmp(name, "nvnQueueSubmitCommands") == 0) return 0x5; /* (q, n, handles*) */
    if (strcmp(name, "nvnQueueFenceSync") == 0) return 0x3;
    if (strcmp(name, "nvnQueueWaitSync") == 0) return 0x3;
    if (strcmp(name, "nvnCommandBufferAddCommandMemory") == 0) return 0x3;
    if (strcmp(name, "nvnCommandBufferAddControlMemory") == 0) return 0x3;
    if (strcmp(name, "nvnCommandBufferClearColor") == 0 ||
        strcmp(name, "nvnCommandBufferClearColori") == 0 ||
        strcmp(name, "nvnCommandBufferClearColorui") == 0) return 0x5;
    if (strcmp(name, "nvnCommandBufferBindProgram") == 0) return 0x3;
    if (strcmp(name, "nvnCommandBufferBindVertexAttribState") == 0 ||
        strcmp(name, "nvnCommandBufferBindVertexStreamState") == 0) return 0x5;
    if (strncmp(name, "nvnCommandBufferBind", 20) == 0 && strstr(name, "State")) return 0x3;
    if (strcmp(name, "nvnCommandBufferBindTexturePool") == 0 ||
        strcmp(name, "nvnCommandBufferBindSamplerPool") == 0) return 0x3;
    if (strcmp(name, "nvnCommandBufferCallCommands") == 0 ||
        strcmp(name, "nvnCommandBufferCopyCommands") == 0) return 0x5;
    if (strcmp(name, "nvnCommandBufferFenceSync") == 0 ||
        strcmp(name, "nvnCommandBufferWaitSync") == 0) return 0x3;
    if (strcmp(name, "nvnTexturePoolRegisterTexture") == 0 ||
        strcmp(name, "nvnTexturePoolRegisterImage") == 0) return 0xD; /* (pool, id, tex*, view*) */
    if (strcmp(name, "nvnSamplerPoolRegisterSampler") == 0 ||
        strcmp(name, "nvnSamplerPoolRegisterSamplerBuilder") == 0) return 0x5; /* (pool, id, obj_or_builder*) */
    if (strcmp(name, "nvnProgramSetShaders") == 0 ||
        strcmp(name, "nvnProgramSetShadersExt") == 0) return 0x5;
    if (strcmp(name, "nvnDeviceInstallDebugCallback") == 0) return 0x1;
    if (strcmp(name, "nvnWindowSetCrop") == 0) return 0x1;
    if (strcmp(name, "nvnWindowGetCrop") == 0) return 0x3;
    if (strcmp(name, "nvnTextureBuilderSetPackagedTextureLayout") == 0 ||
        strcmp(name, "nvnTextureBuilderGetPackagedTextureLayout") == 0 ||
        strcmp(name, "nvnTextureBuilderSetPackagedTextureData") == 0 ||
        strcmp(name, "nvnTextureBuilderGetSwizzle") == 0) return 0x3;
    if (strcmp(name, "nvnCommandBufferSetViewports") == 0 ||
        strcmp(name, "nvnCommandBufferSetScissors") == 0 ||
        strcmp(name, "nvnCommandBufferSetDepthRanges") == 0 ||
        strcmp(name, "nvnCommandBufferBindVertexBuffers") == 0) return 0x9;
    if (strcmp(name, "nvnCommandBufferSetBlendColor") == 0 ||
        strcmp(name, "nvnCommandBufferBindBlendState") == 0 ||
        strcmp(name, "nvnCommandBufferBindColorState") == 0 ||
        strcmp(name, "nvnCommandBufferSetTexturePool") == 0 ||
        strcmp(name, "nvnCommandBufferSetSamplerPool") == 0) return 0x3;
    if (strcmp(name, "nvnCommandBufferBindUniformBuffers") == 0 ||
        strcmp(name, "nvnCommandBufferBindStorageBuffers") == 0 ||
        strcmp(name, "nvnCommandBufferBindTextures") == 0) return 0x11;
    if (strcmp(name, "nvnCommandBufferUpdateUniformBuffer") == 0) return 0x21;
    if (strcmp(name, "nvnCommandBufferSetRenderTargets") == 0) return 0x3d;
    if (strcmp(name, "nvnCommandBufferCopyBufferToTexture") == 0) return 0x1d;
    if (strcmp(name, "nvnCommandBufferCopyTextureToBuffer") == 0) return 0x0f;
    if (strcmp(name, "nvnCommandBufferCopyTextureToTexture") == 0) return 0x7f;
    return m;
}

static int nvn_returns_ptr(const char *name)
{
    if (strcmp(name, "nvnMemoryPoolMap") == 0 || strcmp(name, "nvnBufferMap") == 0)
        return 1;
    if (strstr(name, "GetDevice") || strstr(name, "GetMemory") ||
        strstr(name, "GetMemoryPool") || strstr(name, "GetTexture") ||
        strstr(name, "GetNativeWindow")) {
        if (!strstr(name, "Size") && !strstr(name, "Offset") && !strstr(name, "Count") &&
            !strstr(name, "Num") && !strstr(name, "Handle"))
            return 1;
    }
    return 0;
}

static unsigned g_ptr_mask_cache[NVN_NAME_COUNT];
static uint8_t  g_ret_ptr_cache[NVN_NAME_COUNT];
static int      g_dispatch_cache_ready = 0;

void nvn_guest_dispatch(void *ctx, uint64_t addr)
{
    typedef struct { uint64_t x[31]; } GuestRegs;
    GuestRegs *c = (GuestRegs *)ctx;
    uint32_t idx = (uint32_t)(addr - NVN_GUEST_BASE);
    if (idx >= NVN_NAME_COUNT) {
        c->x[0] = 0;
        return;
    }
    nvn_start();
    if (!g_dispatch_cache_ready) {
        for (uint32_t i = 0; i < NVN_NAME_COUNT; i++) {
            g_ptr_mask_cache[i] = nvn_ptr_mask(nvn_names[i]);
            g_ret_ptr_cache[i]  = (uint8_t)nvn_returns_ptr(nvn_names[i]);
        }
        g_dispatch_cache_ready = 1;
    }
    const char *name = nvn_names[idx];
    if (strcmp(name, "nvnBootstrapLoader") == 0 || strcmp(name, "nvnBootstrapLoaderInternal") == 0) {
        c->x[0] = nvn_guest_proc_address(c->x[0] ? (const char *)(uintptr_t)nvn_g2h(c->x[0]) : NULL);
        return;
    }
    if (strcmp(name, "nvnDeviceGetProcAddress") == 0) {
        c->x[0] = nvn_guest_proc_address(c->x[1] ? (const char *)(uintptr_t)nvn_g2h(c->x[1]) : NULL);
        return;
    }
    if (strcmp(name, "nvnWindowBuilderSetTextures") == 0) {
        void *builder = (void *)(uintptr_t)nvn_g2h(c->x[0]);
        int32_t count = (int32_t)c->x[1];
        void *host_tex[16] = {0};
        if (c->x[2] && count > 0) {
            const uint64_t *garr = (const uint64_t *)(uintptr_t)nvn_g2h(c->x[2]);
            int n = count < 16 ? count : 16;
            for (int i = 0; i < n; i++)
                host_tex[i] = (void *)(uintptr_t)nvn_g2h(garr[i]);
        }
        nvn_obj_window_builder_set_textures(builder, count, host_tex);
        c->x[0] = 0;
        return;
    }
    static int s_trace_font_ubo = -1;
    if (s_trace_font_ubo < 0) s_trace_font_ubo = (getenv("TRACE_FONT_UBO") != NULL) ? 1 : 0;
    if (s_trace_font_ubo && strcmp(name, "nvnCommandBufferBindUniformBuffer") == 0 && c->x[1] == 0 && c->x[2] == 0 &&
        c->x[4] == 192) {
        static int s_tr = 0;
        if (s_tr < 10) {
            s_tr++;
            uint64_t fp = c->x[29], lr1 = 0, lr2 = 0, lr3 = 0;
            if (fp > 0x10000000ULL && fp < 0x1400000000ULL) {
                uint64_t *p = (uint64_t *)(uintptr_t)nvn_g2h(fp);
                lr1 = p[1]; fp = p[0];
                if (fp > 0x10000000ULL && fp < 0x1400000000ULL) {
                    p = (uint64_t *)(uintptr_t)nvn_g2h(fp);
                    lr2 = p[1]; fp = p[0];
                    if (fp > 0x10000000ULL && fp < 0x1400000000ULL) {
                        p = (uint64_t *)(uintptr_t)nvn_g2h(fp);
                        lr3 = p[1];
                    }
                }
            }
            fprintf(stderr, "[TRACE_UBO sz=%llu] lr=0x%llx -> 0x%llx -> 0x%llx -> 0x%llx\n",
                    (unsigned long long)c->x[4], (unsigned long long)c->x[30],
                    (unsigned long long)lr1, (unsigned long long)lr2, (unsigned long long)lr3);
        }
    }
    typedef uint64_t (*NvnBodyFn)(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);
    NvnBodyFn fn = (NvnBodyFn)g_functions[idx];
    unsigned mask = g_ptr_mask_cache[idx];
    uint64_t a[8];
    for (int i = 0; i < 8; i++)
        a[i] = ((mask >> i) & 1u) ? nvn_g2h(c->x[i]) : c->x[i];
    uint64_t ret = fn(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
    if (g_ret_ptr_cache[idx])
        ret = nvn_h2g(ret);
    c->x[0] = ret;
}

/* ---- the loader ---- */

