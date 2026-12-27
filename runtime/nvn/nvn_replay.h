/* NVN command replay: translates an NVN command token stream (produced by M3)
 * into real Vulkan commands and submits them to the GPU (Milestone M4).
 *
 * Public API:
 *   nvn_replay_init()          — once after nvn_vk_init()
 *   nvn_replay_submit(handles, count)  — replay N command list handles
 *   nvn_replay_flush()         — flush pending work (vkDeviceWaitIdle-lite)
 *   nvn_replay_shutdown()      — free all resources
 *
 * Design:
 *   - Borrowing the VkDevice / VkQueue / command pool from nvn_vk.c via
 *     nvn_vk_get_device_state().
 *   - Per submit we record into a fresh VkCommandBuffer from a secondary pool
 *     dedicated to replay (not the present pool from M1).
 *   - Supported M4 ops (others are silently skipped for now — they will be
 *     wired up incrementally in M5+):
 *       SET_VIEWPORT, SET_SCISSOR, SET_DEPTH_RANGE, SET_BLEND_COLOR
 *       CLEAR_COLOR (via vkCmdClearColorImage on the current render target)
 *       CLEAR_DEPTH_STENCIL, BARRIER, COPY_BUFFER_TO_BUFFER
 *       SET_RENDER_TARGETS, DRAW_ARRAYS, DRAW_ARRAYS_INSTANCED,
 *       DRAW_ELEMENTS, DRAW_ELEMENTS_BASE_VERTEX, DRAW_ELEMENTS_INSTANCED
 *       CALL_COMMANDS / COPY_COMMANDS (recursive replay)
 */
#ifndef NVN_REPLAY_H
#define NVN_REPLAY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialise the replay subsystem.  Must be called after nvn_vk_init().
   Returns 1 on success, 0 on error. */
int  nvn_replay_init(void);

/* Replay a list of NVNcommandHandle values in order.
   Returns 1 on success, 0 on error. */
int  nvn_replay_submit(const uint64_t *handles, int count);

/* Wait for the GPU to finish all pending replay work. */
void nvn_replay_flush(void);

/* Release all replay resources (call before nvn_vk_shutdown). */
void nvn_replay_shutdown(void);

/* Whether the replay subsystem is ready. */
int  nvn_replay_ready(void);
void nvn_replay_set_uititle_active(int active);

#ifdef __cplusplus
}
#endif

#endif /* NVN_REPLAY_H */
