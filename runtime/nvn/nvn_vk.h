/* NVN backend: Vulkan.
 *
 * Milestone M1: instance, device, swapchain, clear + present.
 * The game's NVN command buffers and programs are not yet replayed; this
 * milestone only proves the pipeline can open a Vulkan window, clear each
 * frame with a solid colour, present it at 60 Hz and shut down cleanly.
 *
 * Calls nvn_vk_init() once (lazy, on first present), then nvn_vk_present()
 * per frame, then nvn_vk_shutdown() on exit.
 *
 * Environment:
 *   NVN_VK_SELFTEST=<n>   present n cleared frames then exit 0 (exit 1 on
 *                         Vulkan error). Used by test_nvn_vk.py.
 *   NVN_VK_VALIDATE=1     enable VK_LAYER_KHRONOS_validation.
 *   NVN_VK_DEVICE=<i>     pick physical device i from the printed list.
 */
#ifndef NVN_VK_H
#define NVN_VK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialise the Vulkan backend. Called automatically on the first present.
   Returns 1 on success, 0 on error (error printed to stderr). */
int  nvn_vk_init(void);

/* Present one frame. Acquires the next swapchain image, clears it, presents.
   Must be called after nvn_vk_init() succeeded.
   Returns 1 on success, 0 when the swapchain must be rebuilt or on error. */
int  nvn_vk_present(void);

/* Rebuild the swapchain after a resize. Called by nvn_vk_present() when
   needed; exposed so the window resize path can call it too. */
int  nvn_vk_rebuild_swapchain(void);

/* Clean shutdown: device idle, destroy swapchain, surface, device, instance. */
void nvn_vk_shutdown(void);

/* The number of Vulkan frames presented so far. */
uint64_t nvn_vk_frame_count(void);

#ifdef __cplusplus
}
#endif

#endif /* NVN_VK_H */
