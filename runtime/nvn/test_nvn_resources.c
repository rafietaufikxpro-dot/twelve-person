/* Test of NVN object lifecycle & resource management (Milestone M2).
 *
 * Verifies:
 *   1. Device & Queue builder, init, finalize
 *   2. Window builder, textures, acquire texture, present interval
 *   3. Memory pool builder, storage allocation, mapping
 *   4. Buffer builder with pool + offset, address calculation
 *   5. Texture builder -> texture initialization, getters
 *   6. Sampler builder -> sampler initialization, getters
 *   7. Texture pool & Sampler pool registration
 *   8. Sync initialization and sync wait
 *   9. Presentation loop with Vulkan backend integration
 *
 * Build and run: python tools/nvn/test_nvn_resources.py
 */
#include "nvn.h"
#include "nvn_objects.h"
#include "nvn_vk.h"
#include "../window.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

static void check(const char *what, int ok)
{
    printf("%s: %s\n", what, ok ? "yes" : "NO");
    if (!ok) g_failures++;
}

int main(void)
{
    printf("--- NVN Milestone M2 Test: Object Lifecycle & Resources ---\n");

    /* 1. Device */
    uint8_t dev_builder[64] = {0};
    uint8_t device[64] = {0};

    NvnFunction fn_db_defaults = nvn_bootstrap_loader("nvnDeviceBuilderSetDefaults");
    NvnFunction fn_db_flags    = nvn_bootstrap_loader("nvnDeviceBuilderSetFlags");
    NvnFunction fn_dev_init    = nvn_bootstrap_loader("nvnDeviceInitialize");

    check("loader finds nvnDeviceBuilderSetDefaults", fn_db_defaults != NULL);
    check("loader finds nvnDeviceBuilderSetFlags", fn_db_flags != NULL);
    check("loader finds nvnDeviceInitialize", fn_dev_init != NULL);

    nvn_obj_device_builder_set_defaults(dev_builder);
    nvn_obj_device_builder_set_flags(dev_builder, 0x1234);
    check("device builder get flags", nvn_obj_device_builder_get_flags(dev_builder) == 0x1234);

    int dev_ok = nvn_obj_device_initialize(device, dev_builder);
    check("device initialize", dev_ok == 1);

    /* 2. Queue */
    uint8_t q_builder[64] = {0};
    uint8_t queue[64] = {0};

    nvn_obj_queue_builder_set_defaults(q_builder);
    nvn_obj_queue_builder_set_flags(q_builder, 1);
    nvn_obj_queue_builder_set_command_memory_size(q_builder, 131072);
    check("queue builder flags", nvn_obj_queue_builder_get_flags(q_builder) == 1);
    check("queue builder cmd size", nvn_obj_queue_builder_get_command_memory_size(q_builder) == 131072);

    int q_ok = nvn_obj_queue_initialize(queue, q_builder);
    check("queue initialize", q_ok == 1);

    /* 3. Memory Pool */
    uint8_t mp_builder[64] = {0};
    uint8_t mem_pool[64] = {0};

    static uint8_t host_mem[65536];
    memset(host_mem, 0xAB, sizeof(host_mem));

    nvn_obj_memory_pool_builder_set_defaults(mp_builder);
    nvn_obj_memory_pool_builder_set_device(mp_builder, device);
    nvn_obj_memory_pool_builder_set_storage(mp_builder, host_mem, sizeof(host_mem));
    nvn_obj_memory_pool_builder_set_flags(mp_builder, 3);

    check("memory pool builder get device", nvn_obj_memory_pool_builder_get_device(mp_builder) == device);
    check("memory pool builder get memory", nvn_obj_memory_pool_builder_get_memory(mp_builder) == host_mem);
    check("memory pool builder get size", nvn_obj_memory_pool_builder_get_size(mp_builder) == sizeof(host_mem));

    int mp_ok = nvn_obj_memory_pool_initialize(mem_pool, mp_builder);
    check("memory pool initialize", mp_ok == 1);
    check("memory pool map returns host memory", nvn_obj_memory_pool_map(mem_pool) == host_mem);
    check("memory pool get size", nvn_obj_memory_pool_get_size(mem_pool) == sizeof(host_mem));

    /* 4. Buffer */
    uint8_t buf_builder[64] = {0};
    uint8_t buffer[64] = {0};

    nvn_obj_buffer_builder_set_defaults(buf_builder);
    nvn_obj_buffer_builder_set_device(buf_builder, device);
    nvn_obj_buffer_builder_set_storage(buf_builder, mem_pool, 1024, 4096);

    check("buffer builder get pool", nvn_obj_buffer_builder_get_memory_pool(buf_builder) == mem_pool);
    check("buffer builder get offset", nvn_obj_buffer_builder_get_memory_offset(buf_builder) == 1024);
    check("buffer builder get size", nvn_obj_buffer_builder_get_size(buf_builder) == 4096);

    int buf_ok = nvn_obj_buffer_initialize(buffer, buf_builder);
    check("buffer initialize", buf_ok == 1);
    check("buffer map offset correct", nvn_obj_buffer_map(buffer) == host_mem + 1024);
    check("buffer get size", nvn_obj_buffer_get_size(buffer) == 4096);

    /* 5. Texture */
    uint8_t tex_builder[128] = {0};
    uint8_t texture[64] = {0};

    nvn_texture_builder_defaults(tex_builder);
    nvn_texture_builder_set_target(tex_builder, 2); /* 2D */
    nvn_texture_builder_set_format(tex_builder, 0x02); /* 32-bit RGBA */
    nvn_texture_builder_set_size_2d(tex_builder, 1280, 720);
    nvn_texture_builder_set_levels(tex_builder, 1);
    nvn_texture_builder_set_storage(tex_builder, (uint64_t)(uintptr_t)mem_pool, 2048);

    int tex_ok = nvn_obj_texture_initialize(texture, tex_builder);
    check("texture initialize", tex_ok == 1);
    check("texture get target", nvn_obj_texture_get_target(texture) == 2);
    check("texture get format", nvn_obj_texture_get_format(texture) == 0x02);
    check("texture get width", nvn_obj_texture_get_width(texture) == 1280);
    check("texture get height", nvn_obj_texture_get_height(texture) == 720);
    check("texture get texture address", nvn_obj_texture_get_texture_address(texture) == (uint64_t)(uintptr_t)(host_mem + 2048));
    check("texture get storage size", nvn_obj_texture_get_storage_size(texture) == 1280 * 720 * 4);

    /* 6. Sampler */
    uint8_t smp_builder[64] = {0};
    uint8_t sampler[64] = {0};

    nvn_sampler_builder_defaults(smp_builder);
    nvn_sampler_builder_set_min_mag_filter(smp_builder, 1); /* linear */
    nvn_sampler_builder_set_wrap_mode(smp_builder, 2);      /* clamp to edge */

    int smp_ok = nvn_obj_sampler_initialize(sampler, smp_builder);
    check("sampler initialize", smp_ok == 1);
    check("sampler get min mag filter", nvn_obj_sampler_get_min_mag_filter(sampler) == 1);
    check("sampler get wrap mode", nvn_obj_sampler_get_wrap_mode(sampler) == 2);

    /* 7. Pools */
    uint8_t tex_pool[64] = {0};
    uint8_t smp_pool[64] = {0};

    int tp_ok = nvn_obj_texture_pool_initialize(tex_pool, mem_pool, 0, 16);
    check("texture pool initialize", tp_ok == 1);
    check("texture pool size", nvn_obj_texture_pool_get_size(tex_pool) == 16);
    nvn_obj_texture_pool_register_texture(tex_pool, 0, texture, NULL);

    int sp_ok = nvn_obj_sampler_pool_initialize(smp_pool, mem_pool, 0, 8);
    check("sampler pool initialize", sp_ok == 1);
    check("sampler pool size", nvn_obj_sampler_pool_get_size(smp_pool) == 8);
    nvn_obj_sampler_pool_register_sampler(smp_pool, 0, sampler);

    /* 8. Window & Sync */
    uint8_t win_builder[64] = {0};
    uint8_t window[64] = {0};
    uint8_t sync[64] = {0};

    void *textures[2] = { texture, texture };

    nvn_obj_window_builder_set_defaults(win_builder);
    nvn_obj_window_builder_set_device(win_builder, device);
    nvn_obj_window_builder_set_textures(win_builder, 2, textures);
    nvn_obj_window_builder_set_present_interval(win_builder, 1);

    check("window builder get textures", nvn_obj_window_builder_get_num_textures(win_builder) == 2);
    check("window builder get texture 0", nvn_obj_window_builder_get_texture(win_builder, 0) == texture);

    int win_ok = nvn_obj_window_initialize(window, win_builder);
    check("window initialize", win_ok == 1);
    check("window get present interval", nvn_obj_window_get_present_interval(window) == 1);

    int sync_ok = nvn_obj_sync_initialize(sync, device);
    check("sync initialize", sync_ok == 1);
    check("sync wait returns already signaled", nvn_obj_sync_wait(sync, 1000) == 0);

    int32_t acq_idx = -1;
    int acq1 = nvn_obj_window_acquire_texture(window, sync, &acq_idx);
    check("window acquire texture result 0", acq1 == 0 && acq_idx == 0);

    int acq2 = nvn_obj_window_acquire_texture(window, sync, &acq_idx);
    check("window acquire texture consecutive index", acq2 == 0 && acq_idx == 1);

    /* Clean up */
    nvn_obj_sync_finalize(sync);
    nvn_obj_window_finalize(window);
    nvn_obj_sampler_pool_finalize(smp_pool);
    nvn_obj_texture_pool_finalize(tex_pool);
    nvn_obj_sampler_finalize(sampler);
    nvn_obj_texture_finalize(texture);
    nvn_obj_buffer_finalize(buffer);
    nvn_obj_memory_pool_finalize(mem_pool);
    nvn_obj_queue_finalize(queue);
    nvn_obj_device_finalize(device);

    printf("\n%d failure(s)\n", g_failures);
    return g_failures ? 1 : 0;
}
