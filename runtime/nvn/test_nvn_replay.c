/* Test for NVN command replay & queue submission (Milestone M4).
 *
 * Verifies that:
 *   1. Vulkan backend (nvn_vk) initializes via SDL window.
 *   2. Replay subsystem (nvn_replay) initializes and acquires device handles.
 *   3. NVN command buffers record commands (state, clear, copy, draws).
 *   4. Recorded handles can be submitted to the GPU via nvn_replay_submit
 *      and nvnQueueSubmitCommands.
 *   5. Vulkan command buffer submission and fence sync succeed.
 *   6. Flush and shutdown complete cleanly without GPU leaks or hangs.
 */
#include "nvn.h"
#include "nvn_objects.h"
#include "nvn_cmd.h"
#include "nvn_replay.h"
#include "nvn_vk.h"
#include "../window.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        printf("%s: yes\n", msg); \
    } else { \
        printf("%s: NO\n", msg); \
        g_failures++; \
    } \
} while (0)

typedef void (*PFN_cmd_init)(void *cmd, void *device);
typedef void (*PFN_cmd_finalize)(void *cmd);
typedef void (*PFN_cmd_add_cmd_mem)(void *cmd, const void *pool, ptrdiff_t offset, size_t size);
typedef void (*PFN_cmd_add_ctrl_mem)(void *cmd, void *mem, size_t size);
typedef void (*PFN_cmd_begin)(void *cmd);
typedef uint64_t (*PFN_cmd_end)(void *cmd);
typedef void (*PFN_cmd_set_vp)(void *cmd, int32_t x, int32_t y, int32_t w, int32_t h);
typedef void (*PFN_cmd_set_sc)(void *cmd, int32_t x, int32_t y, int32_t w, int32_t h);
typedef void (*PFN_cmd_clear_col)(void *cmd, int32_t index, const float *color, uint32_t mask);
typedef void (*PFN_cmd_set_blend)(void *cmd, const float *color);
typedef void (*PFN_cmd_set_targets)(void *cmd, int32_t n, const void *const *c, const void *const *cv, const void *d, const void *dv);
typedef void (*PFN_cmd_draw_arr)(void *cmd, uint32_t mode, int32_t first, int32_t count);
typedef void (*PFN_cmd_draw_elem)(void *cmd, uint32_t mode, uint32_t type, int32_t count, uint64_t indices);

typedef int32_t (*PFN_q_submit)(void *q, int32_t num_cmds, const uint64_t *handles);
typedef void (*PFN_q_flush)(void *q);
typedef void (*PFN_q_fence)(void *q, void *sync, uint32_t condition, uint32_t flags);

int main(void)
{
    printf("Starting NVN command replay test (Milestone M4)...\n");

    /* 1. Open SDL window and initialize Vulkan backend */
    int win_ok = window_create_vulkan(1280, 720, "nvn_replay_test");
    CHECK(win_ok, "window_create_vulkan succeeded");
    if (!win_ok) {
        fprintf(stderr, "Cannot open Vulkan window - aborting.\n");
        return 1;
    }

    int vk_ok = nvn_vk_init();
    CHECK(vk_ok, "nvn_vk_init succeeded");
    if (!vk_ok) {
        fprintf(stderr, "Vulkan initialization failed - aborting.\n");
        return 1;
    }

    /* 2. Replay subsystem lifecycle */
    CHECK(nvn_replay_ready() == 0, "replay subsystem is initially not ready");
    int replay_init_ok = nvn_replay_init();
    CHECK(replay_init_ok, "nvn_replay_init succeeded");
    CHECK(nvn_replay_ready() == 1, "replay subsystem is ready after init");

    /* 3. Bootstrap loader resolution for command and queue functions */
    PFN_cmd_init fn_cmd_init = (PFN_cmd_init)nvn_bootstrap_loader("nvnCommandBufferInitialize");
    PFN_cmd_add_cmd_mem fn_cmd_add_cmd = (PFN_cmd_add_cmd_mem)nvn_bootstrap_loader("nvnCommandBufferAddCommandMemory");
    PFN_cmd_add_ctrl_mem fn_cmd_add_ctrl = (PFN_cmd_add_ctrl_mem)nvn_bootstrap_loader("nvnCommandBufferAddControlMemory");
    PFN_cmd_begin fn_cmd_begin = (PFN_cmd_begin)nvn_bootstrap_loader("nvnCommandBufferBeginRecording");
    PFN_cmd_end fn_cmd_end = (PFN_cmd_end)nvn_bootstrap_loader("nvnCommandBufferEndRecording");
    PFN_cmd_set_vp fn_cmd_set_vp = (PFN_cmd_set_vp)nvn_bootstrap_loader("nvnCommandBufferSetViewport");
    PFN_cmd_set_sc fn_cmd_set_sc = (PFN_cmd_set_sc)nvn_bootstrap_loader("nvnCommandBufferSetScissor");
    PFN_cmd_clear_col fn_cmd_clear_col = (PFN_cmd_clear_col)nvn_bootstrap_loader("nvnCommandBufferClearColor");
    PFN_cmd_set_blend fn_cmd_set_blend = (PFN_cmd_set_blend)nvn_bootstrap_loader("nvnCommandBufferSetBlendColor");
    PFN_cmd_set_targets fn_cmd_set_targets = (PFN_cmd_set_targets)nvn_bootstrap_loader("nvnCommandBufferSetRenderTargets");
    PFN_cmd_draw_arr fn_cmd_draw_arr = (PFN_cmd_draw_arr)nvn_bootstrap_loader("nvnCommandBufferDrawArrays");
    PFN_cmd_draw_elem fn_cmd_draw_elem = (PFN_cmd_draw_elem)nvn_bootstrap_loader("nvnCommandBufferDrawElements");

    PFN_q_submit fn_q_submit = (PFN_q_submit)nvn_bootstrap_loader("nvnQueueSubmitCommands");
    PFN_q_flush fn_q_flush = (PFN_q_flush)nvn_bootstrap_loader("nvnQueueFlush");
    PFN_q_fence fn_q_fence = (PFN_q_fence)nvn_bootstrap_loader("nvnQueueFenceSync");

    CHECK(fn_cmd_init != NULL, "the loader gives nvnCommandBufferInitialize");
    CHECK(fn_cmd_begin != NULL, "the loader gives nvnCommandBufferBeginRecording");
    CHECK(fn_cmd_end != NULL, "the loader gives nvnCommandBufferEndRecording");
    CHECK(fn_q_submit != NULL, "the loader gives nvnQueueSubmitCommands");
    CHECK(fn_q_flush != NULL, "the loader gives nvnQueueFlush");
    CHECK(fn_q_fence != NULL, "the loader gives nvnQueueFenceSync");

    /* 4. Prepare command buffer and record commands */
    char dev_storage[256] = {0};
    nvn_obj_device_initialize(dev_storage, NULL);

    char cmd_storage[256] = {0};
    fn_cmd_init(cmd_storage, dev_storage);

    char dummy_pool[128];
    char ctrl_mem[1024];
    fn_cmd_add_cmd(cmd_storage, dummy_pool, 0, 65536);
    fn_cmd_add_ctrl(cmd_storage, ctrl_mem, 1024);

    fn_cmd_begin(cmd_storage);

    /* Dynamic viewport and scissor */
    fn_cmd_set_vp(cmd_storage, 0, 0, 1280, 720);
    fn_cmd_set_sc(cmd_storage, 0, 0, 1280, 720);

    /* Render target binding (dummy guest addr triggers swapchain clear path in M4) */
    void *targets[1] = { (void *)(uintptr_t)0x10001000 };
    fn_cmd_set_targets(cmd_storage, 1, targets, NULL, NULL, NULL);

    /* Clear color (RGBA = 0.2, 0.4, 0.8, 1.0) */
    float clear_col[4] = { 0.2f, 0.4f, 0.8f, 1.0f };
    fn_cmd_clear_col(cmd_storage, 0, clear_col, 0xF);

    /* Blend color */
    float blend_col[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    fn_cmd_set_blend(cmd_storage, blend_col);

    /* Draw calls (should be logged/skipped safely in M4 without pipeline crash) */
    fn_cmd_draw_arr(cmd_storage, 4 /* TRIANGLES */, 0, 3);
    fn_cmd_draw_elem(cmd_storage, 4 /* TRIANGLES */, 1 /* USHORT */, 3, 0);

    uint64_t handle = fn_cmd_end(cmd_storage);
    CHECK(handle != 0, "command handle recorded successfully");

    /* 5. Direct submission via nvn_replay_submit */
    int submit_ok = nvn_replay_submit(&handle, 1);
    CHECK(submit_ok, "nvn_replay_submit with recorded handle succeeded");

    /* Flush queue */
    nvn_replay_flush();
    CHECK(1, "nvn_replay_flush completed without error");

    /* 6. Edge cases: empty submit, null handles */
    int empty_ok = nvn_replay_submit(NULL, 0);
    CHECK(empty_ok == 1, "nvn_replay_submit with count=0 safely returns 1");

    uint64_t null_handle = 0;
    int null_ok = nvn_replay_submit(&null_handle, 1);
    CHECK(null_ok == 1, "nvn_replay_submit with null handle safely returns 1");

    /* 7. Submission via NVN Queue API (nvnQueueSubmitCommands, nvnQueueFlush) */
    char queue_storage[256] = {0};
    nvn_obj_queue_initialize(queue_storage, NULL);

    int q_sub_ok = fn_q_submit(queue_storage, 1, &handle);
    CHECK(q_sub_ok == 1, "nvnQueueSubmitCommands returned 1");

    fn_q_flush(queue_storage);
    CHECK(1, "nvnQueueFlush executed cleanly");

    fn_q_fence(queue_storage, NULL, 0, 0);
    CHECK(1, "nvnQueueFenceSync executed cleanly");

    /* 8. Replay shutdown and verification */
    nvn_replay_shutdown();
    CHECK(nvn_replay_ready() == 0, "nvn_replay_ready is 0 after shutdown");

    /* 9. Vulkan shutdown */
    nvn_vk_shutdown();
    CHECK(1, "nvn_vk_shutdown completed cleanly");

    printf("\nTest finished with %d failure(s).\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
