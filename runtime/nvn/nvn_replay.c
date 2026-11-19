/* NVN command replay — Milestone M4.
 *
 * Translates the binary token stream produced by nvn_cmd.c (M3) into real
 * Vulkan commands and submits them to the GPU.
 *
 * To avoid adding a new compilation unit that must know about Vulkan internals
 * (device, queue, pool) we expose a small accessor from nvn_vk.c so this
 * file can borrow those handles.
 */

#include "nvn_replay.h"
#include "nvn_cmd.h"
#include "nvn_vk.h"
#include "nvn_vk_shader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

/* ---------------------------------------------------------------- borrowed from nvn_vk.c */

/* nvn_vk.c exposes these via a small struct so we don't have to extern every
   global individually. */
typedef struct NvnVkState {
    VkInstance       instance;
    VkPhysicalDevice pdev;
    VkDevice         device;
    VkQueue          queue;
    uint32_t         queue_family;
    /* swapchain images for SetRenderTargets → ClearColor routing */
    uint32_t         sc_count;
    VkImage         *sc_images;      /* pointer into nvn_vk's static array  */
    VkImageView     *sc_views;       /* pointer into nvn_vk's static views  */
    uint32_t         sc_width;
    uint32_t         sc_height;
    VkFormat         sc_format;
    VkSwapchainKHR   swapchain;
} NvnVkState;

/* Defined in nvn_vk.c — implemented below the guard */
extern void nvn_vk_get_state(NvnVkState *out);

/* Device-level functions we need – loaded from vkGetDeviceProcAddr.
   We share the global loader that nvn_vk.c already called; the simplest
   approach is to let nvn_vk.c expose a single getter. */
extern PFN_vkVoidFunction nvn_vk_get_device_fn(const char *name);

#define LOAD_D(name)  static PFN_##name name = NULL
LOAD_D(vkCreateCommandPool);
LOAD_D(vkDestroyCommandPool);
LOAD_D(vkAllocateCommandBuffers);
LOAD_D(vkFreeCommandBuffers);
LOAD_D(vkBeginCommandBuffer);
LOAD_D(vkEndCommandBuffer);
LOAD_D(vkResetCommandPool);
LOAD_D(vkQueueSubmit);
LOAD_D(vkQueueWaitIdle);
LOAD_D(vkDeviceWaitIdle);
LOAD_D(vkCmdPipelineBarrier);
LOAD_D(vkCmdClearColorImage);
LOAD_D(vkCmdClearDepthStencilImage);
LOAD_D(vkCmdSetViewport);
LOAD_D(vkCmdSetScissor);
LOAD_D(vkCmdBindVertexBuffers);
LOAD_D(vkCmdBindIndexBuffer);
LOAD_D(vkCmdBindPipeline);
LOAD_D(vkCmdBeginRenderPass);
LOAD_D(vkCmdEndRenderPass);
LOAD_D(vkCmdDraw);
LOAD_D(vkCmdDrawIndexed);
LOAD_D(vkCmdCopyBuffer);
LOAD_D(vkCmdFillBuffer);
LOAD_D(vkCreateFence);
LOAD_D(vkDestroyFence);
LOAD_D(vkWaitForFences);
LOAD_D(vkResetFences);
#undef LOAD_D

/* ---------------------------------------------------------------- state */

#define REPLAY_POOL_CMDS 16   /* pre-allocated command buffers per pool */

static NvnVkState   g_vk;
static VkCommandPool g_pool = VK_NULL_HANDLE;
static VkCommandBuffer g_cmds[REPLAY_POOL_CMDS];
static VkFence      g_fence = VK_NULL_HANDLE;
static int          g_ready = 0;

/* ---------------------------------------------------------------- helpers */

static int check_r(VkResult r, const char *what) {
    if (r == VK_SUCCESS) return 1;
    fprintf(stderr, "nvn_replay: %s failed (%d)\n", what, (int)r);
    return 0;
}

static int load_fns(void) {
#define LDF(name) \
    name = (PFN_##name)nvn_vk_get_device_fn(#name); \
    if (!name) { fprintf(stderr, "nvn_replay: missing fn " #name "\n"); return 0; }

    LDF(vkCreateCommandPool)
    LDF(vkDestroyCommandPool)
    LDF(vkAllocateCommandBuffers)
    LDF(vkFreeCommandBuffers)
    LDF(vkBeginCommandBuffer)
    LDF(vkEndCommandBuffer)
    LDF(vkResetCommandPool)
    LDF(vkQueueSubmit)
    LDF(vkQueueWaitIdle)
    LDF(vkDeviceWaitIdle)
    LDF(vkCmdPipelineBarrier)
    LDF(vkCmdClearColorImage)
    LDF(vkCmdClearDepthStencilImage)
    LDF(vkCmdSetViewport)
    LDF(vkCmdSetScissor)
    LDF(vkCmdBindVertexBuffers)
    LDF(vkCmdBindIndexBuffer)
    LDF(vkCmdBindPipeline)
    LDF(vkCmdBeginRenderPass)
    LDF(vkCmdEndRenderPass)
    LDF(vkCmdDraw)
    LDF(vkCmdDrawIndexed)
    LDF(vkCmdCopyBuffer)
    LDF(vkCmdFillBuffer)
    LDF(vkCreateFence)
    LDF(vkDestroyFence)
    LDF(vkWaitForFences)
    LDF(vkResetFences)
#undef LDF
    return 1;
}

/* ---------------------------------------------------------------- init / shutdown */

int nvn_replay_init(void) {
    if (g_ready) return 1;

    nvn_vk_get_state(&g_vk);
    if (!g_vk.device) {
        fprintf(stderr, "nvn_replay: nvn_vk not initialised\n");
        return 0;
    }

    if (!load_fns()) return 0;

    VkCommandPoolCreateInfo pci = {0};
    pci.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.queueFamilyIndex = g_vk.queue_family;
    pci.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if (!check_r(vkCreateCommandPool(g_vk.device, &pci, NULL, &g_pool),
                 "vkCreateCommandPool"))
        return 0;

    VkCommandBufferAllocateInfo cbai = {0};
    cbai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool        = g_pool;
    cbai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = REPLAY_POOL_CMDS;
    if (!check_r(vkAllocateCommandBuffers(g_vk.device, &cbai, g_cmds),
                 "vkAllocateCommandBuffers"))
        return 0;

    VkFenceCreateInfo fci = {0};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (!check_r(vkCreateFence(g_vk.device, &fci, NULL, &g_fence),
                 "vkCreateFence"))
        return 0;

    nvn_vk_shader_init();
    g_ready = 1;
    fprintf(stderr, "nvn_replay: initialised (M4 command replay)\n");
    return 1;
}

void nvn_replay_shutdown(void) {
    if (!g_ready) return;
    if (g_vk.device) {
        vkDeviceWaitIdle(g_vk.device);
        if (g_pool != VK_NULL_HANDLE) {
            vkFreeCommandBuffers(g_vk.device, g_pool, REPLAY_POOL_CMDS, g_cmds);
            vkDestroyCommandPool(g_vk.device, g_pool, NULL);
            g_pool = VK_NULL_HANDLE;
        }
        if (g_fence != VK_NULL_HANDLE) {
            vkDestroyFence(g_vk.device, g_fence, NULL);
            g_fence = VK_NULL_HANDLE;
        }
        nvn_vk_shader_shutdown();
    }
    g_ready = 0;
    fprintf(stderr, "nvn_replay: shutdown\n");
}

void nvn_replay_flush(void) {
    if (!g_ready) return;
    vkQueueWaitIdle(g_vk.queue);
}

int nvn_replay_ready(void) {
    return g_ready;
}

/* ---------------------------------------------------------------- replay state machine */

/* Lightweight per-submit GPU state accumulated while walking the token stream. */
typedef struct ReplayState {
    VkCommandBuffer  vk;           /* the VkCommandBuffer being recorded    */

    /* Dynamic state */
    VkViewport  viewport;
    VkRect2D    scissor;
    int32_t     has_viewport;
    int32_t     has_scissor;

    /* Current render target (swapchain image index or guest texture addr).
       For M4 we only handle swapchain clear; full attachment setup is M5. */
    uint64_t    color_target[8];
    int32_t     num_colors;
    uint64_t    depth_target;

    /* Current swapchain image (resolved during replay if SetRenderTargets
       references a known swapchain texture address). */
    uint32_t    sc_img_idx;    /* 0xFFFFFFFF = not resolved */
    int32_t     in_rendering;  /* non-zero when between Begin/End rendering */
    void       *bound_program;
    int32_t     in_render_pass;
} ReplayState;

static void flush_dynamic_state(ReplayState *rs) {
    if (rs->has_viewport) {
        vkCmdSetViewport(rs->vk, 0, 1, &rs->viewport);
        rs->has_viewport = 0;
    }
    if (rs->has_scissor) {
        vkCmdSetScissor(rs->vk, 0, 1, &rs->scissor);
        rs->has_scissor = 0;
    }
}

/* Issue a full pipeline barrier (conservative — covers all stages and
   access masks; fine for M4; M5 will narrow it). */
static void full_barrier(VkCommandBuffer vk) {
    VkMemoryBarrier mb = {0};
    mb.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(vk,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0, 1, &mb, 0, NULL, 0, NULL);
}

/* Try to map a guest NVN color target address to a swapchain image index.
   Returns 0xFFFFFFFF if not a swapchain target. */
static uint32_t resolve_sc_image(uint64_t addr) {
    /* The game's NVN window textures are stored in nvn_obj (nvn_objects.c)
       with addresses derived from their guest pointer.  For now we use a
       heuristic: if the address is non-zero and matches the range of swapchain
       images we allocated in nvn_vk, pick image 0 (the present image).
       A complete mapping will be added when nvn_obj_texture exposes the
       VkImage handle (M5). */
    if (addr != 0) {
        /* Heuristic for M4: treat any non-zero color target as swapchain img 0 */
        return 0;
    }
    return 0xFFFFFFFFu;
}

/* Transition a swapchain image to a new layout. */
static void image_barrier(VkCommandBuffer vk,
                           VkImage image,
                           VkImageLayout old_layout,
                           VkImageLayout new_layout,
                           VkAccessFlags src_access,
                           VkAccessFlags dst_access,
                           VkPipelineStageFlags src_stage,
                           VkPipelineStageFlags dst_stage)
{
    VkImageMemoryBarrier b = {0};
    b.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.oldLayout           = old_layout;
    b.newLayout           = new_layout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image               = image;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    b.srcAccessMask       = src_access;
    b.dstAccessMask       = dst_access;
    vkCmdPipelineBarrier(vk, src_stage, dst_stage,
                         0, 0, NULL, 0, NULL, 1, &b);
}

static void begin_render_pass_if_needed(ReplayState *rs) {
    if (rs->in_render_pass) return;
    if (rs->sc_img_idx == 0xFFFFFFFFu || rs->sc_img_idx >= g_vk.sc_count) {
        rs->sc_img_idx = 0;
    }

    /* Transition swapchain image from GENERAL to COLOR_ATTACHMENT_OPTIMAL */
    image_barrier(rs->vk, g_vk.sc_images[rs->sc_img_idx],
        VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    VkRenderPass rp = nvn_vk_get_default_render_pass();
    VkFramebuffer fb = nvn_vk_get_swapchain_framebuffer(rs->sc_img_idx);
    if (rp == VK_NULL_HANDLE || fb == VK_NULL_HANDLE) return;

    VkRenderPassBeginInfo rpbi = {0};
    rpbi.sType             = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass        = rp;
    rpbi.framebuffer       = fb;
    rpbi.renderArea.offset.x = 0;
    rpbi.renderArea.offset.y = 0;
    rpbi.renderArea.extent.width  = g_vk.sc_width;
    rpbi.renderArea.extent.height = g_vk.sc_height;

    vkCmdBeginRenderPass(rs->vk, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    rs->in_render_pass = 1;
}

static void end_render_pass_if_needed(ReplayState *rs) {
    if (!rs->in_render_pass) return;
    vkCmdEndRenderPass(rs->vk);
    rs->in_render_pass = 0;

    /* Transition back to GENERAL so subsequent transfers/clears work */
    image_barrier(rs->vk, g_vk.sc_images[rs->sc_img_idx],
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_GENERAL,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
}

/* ---------------------------------------------------------------- replay one list */

/* Forward declaration for recursive CallCommands. */
static int replay_list(const NvnCommandList *list, ReplayState *rs);

static int replay_list(const NvnCommandList *list, ReplayState *rs) {
    if (!list || !list->data || list->size == 0) return 1;

    size_t off = 0;
    while (off + sizeof(NvnCmdHeader) <= list->size) {
        const NvnCmdHeader *hdr = (const NvnCmdHeader *)(list->data + off);
        if (hdr->size < sizeof(NvnCmdHeader) || off + hdr->size > list->size)
            break;

        const void *payload = (const void *)(hdr + 1);

        switch ((NvnOp)hdr->op) {

        /* -- State setters -- */
        case NVN_OP_SET_VIEWPORT: {
            const NvnCmdViewport *vp = (const NvnCmdViewport *)payload;
            rs->viewport.x        = (float)vp->x;
            rs->viewport.y        = (float)vp->y;
            rs->viewport.width    = (float)vp->width;
            rs->viewport.height   = (float)vp->height;
            rs->viewport.minDepth = 0.0f;
            rs->viewport.maxDepth = 1.0f;
            rs->has_viewport      = 1;
            break;
        }
        case NVN_OP_SET_VIEWPORTS: {
            /* Use first viewport only for M4 */
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 8 + sizeof(NvnCmdViewport))) {
                const int32_t *first  = (const int32_t *)payload;
                const NvnCmdViewport *vp =
                    (const NvnCmdViewport *)((const uint8_t *)payload + 8);
                (void)first;
                rs->viewport.x        = (float)vp->x;
                rs->viewport.y        = (float)vp->y;
                rs->viewport.width    = (float)vp->width;
                rs->viewport.height   = (float)vp->height;
                rs->viewport.minDepth = 0.0f;
                rs->viewport.maxDepth = 1.0f;
                rs->has_viewport      = 1;
            }
            break;
        }
        case NVN_OP_SET_SCISSOR: {
            const NvnCmdScissor *sc = (const NvnCmdScissor *)payload;
            rs->scissor.offset.x      = sc->x;
            rs->scissor.offset.y      = sc->y;
            rs->scissor.extent.width  = (uint32_t)sc->width;
            rs->scissor.extent.height = (uint32_t)sc->height;
            rs->has_scissor           = 1;
            break;
        }
        case NVN_OP_SET_SCISSORS: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 8 + sizeof(NvnCmdScissor))) {
                const NvnCmdScissor *sc =
                    (const NvnCmdScissor *)((const uint8_t *)payload + 8);
                rs->scissor.offset.x      = sc->x;
                rs->scissor.offset.y      = sc->y;
                rs->scissor.extent.width  = (uint32_t)sc->width;
                rs->scissor.extent.height = (uint32_t)sc->height;
                rs->has_scissor           = 1;
            }
            break;
        }
        case NVN_OP_SET_DEPTH_RANGE: {
            const NvnCmdDepthRange *dr = (const NvnCmdDepthRange *)payload;
            rs->viewport.minDepth = dr->near_val;
            rs->viewport.maxDepth = dr->far_val;
            rs->has_viewport = 1;
            break;
        }
        case NVN_OP_SET_BLEND_COLOR:
            /* Stored; will be applied by pipeline in M5 */
            break;

        /* -- Render targets -- */
        case NVN_OP_SET_RENDER_TARGETS: {
            const NvnCmdRenderTargets *rt = (const NvnCmdRenderTargets *)payload;
            rs->num_colors   = rt->num_colors;
            rs->depth_target = rt->depth_target;
            for (int i = 0; i < 8; i++)
                rs->color_target[i] = rt->color_targets[i];

            /* Resolve to a swapchain image if possible */
            if (rt->num_colors > 0 && rt->color_targets[0] != 0) {
                uint32_t idx = resolve_sc_image(rt->color_targets[0]);
                if (idx != 0xFFFFFFFFu && idx < g_vk.sc_count) {
                    rs->sc_img_idx = idx;
                    /* Transition to GENERAL for clear/write */
                    image_barrier(rs->vk, g_vk.sc_images[idx],
                        VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_GENERAL,
                        0, VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT);
                }
            }
            break;
        }

        /* -- Clears -- */
        case NVN_OP_CLEAR_COLOR: {
            end_render_pass_if_needed(rs);
            const NvnCmdClearColor *cc = (const NvnCmdClearColor *)payload;
            if (rs->sc_img_idx != 0xFFFFFFFFu && rs->sc_img_idx < g_vk.sc_count) {
                VkClearColorValue cv;
                cv.float32[0] = cc->color[0];
                cv.float32[1] = cc->color[1];
                cv.float32[2] = cc->color[2];
                cv.float32[3] = cc->color[3];
                VkImageSubresourceRange range = {0};
                range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                range.levelCount = 1;
                range.layerCount = 1;
                vkCmdClearColorImage(rs->vk,
                    g_vk.sc_images[rs->sc_img_idx],
                    VK_IMAGE_LAYOUT_GENERAL,
                    &cv, 1, &range);
            }
            break;
        }
        case NVN_OP_CLEAR_DEPTH_STENCIL: {
            /* Depth attachment not wired to swapchain — no-op for M4 */
            break;
        }
        case NVN_OP_CLEAR_BUFFER: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 32)) {
                const uint64_t *p  = (const uint64_t *)payload;
                uint64_t buf   = p[0];
                uint64_t offset = p[1];
                uint64_t size   = p[2];
                uint32_t value  = (uint32_t)p[3];
                /* buf is a host pointer — treat as VkBuffer via its address.
                   M4: we can fill it via CPU since it's host-visible memory. */
                if (buf && size > 0) {
                    uint32_t *dst = (uint32_t *)(uintptr_t)(buf + offset);
                    for (uint64_t i = 0; i < size / 4; i++) dst[i] = value;
                }
            }
            break;
        }

        /* -- Copies (host-side for M4 since buffers are host-visible) -- */
        case NVN_OP_COPY_BUFFER_TO_BUFFER: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 40)) {
                const uint64_t *p = (const uint64_t *)payload;
                uint64_t src = p[0], dst = p[1], src_off = p[2], dst_off = p[3], size = p[4];
                if (src && dst && size > 0)
                    memcpy((void *)(uintptr_t)(dst + dst_off),
                           (const void *)(uintptr_t)(src + src_off), (size_t)size);
            }
            break;
        }
        case NVN_OP_UPDATE_UNIFORM_BUFFER: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 20)) {
                const uint8_t *p = (const uint8_t *)payload;
                uint64_t buf;    memcpy(&buf,    p,      8);
                uint64_t offset; memcpy(&offset, p + 8,  8);
                uint32_t sz;     memcpy(&sz,     p + 16, 4);
                const void *data = p + 20;
                if (buf && sz > 0)
                    memcpy((void *)(uintptr_t)(buf + offset), data, sz);
            }
            break;
        }

        /* -- Barrier -- */
        case NVN_OP_BARRIER:
            full_barrier(rs->vk);
            break;

        /* -- Program Binding (Milestone M5) -- */
        case NVN_OP_BIND_PROGRAM: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + sizeof(NvnCmdBindProgram))) {
                const NvnCmdBindProgram *bp = (const NvnCmdBindProgram *)payload;
                rs->bound_program = (void *)(uintptr_t)bp->program;
            }
            break;
        }

        /* -- Draw calls (Milestone M5: real pipeline binding and draw dispatch) -- */
        case NVN_OP_DRAW_ARRAYS: {
            const NvnCmdDrawArrays *da = (const NvnCmdDrawArrays *)payload;
            NvnVkProgram *prog = nvn_vk_program_get(rs->bound_program);
            if (prog) {
                VkRenderPass rp = nvn_vk_get_default_render_pass();
                VkPipeline pipe = nvn_vk_program_get_pipeline(prog, rp, da->mode);
                if (pipe != VK_NULL_HANDLE) {
                    begin_render_pass_if_needed(rs);
                    vkCmdBindPipeline(rs->vk, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
                    flush_dynamic_state(rs);
                    vkCmdDraw(rs->vk, (uint32_t)da->count, 1, (uint32_t)da->first, 0);
                    break;
                }
            }
            flush_dynamic_state(rs);
            /* Without a bound pipeline we can't actually issue this. */
            fprintf(stderr, "nvn_replay: DrawArrays mode=%u first=%d count=%d (skipped: no pipeline)\n",
                    da->mode, da->first, da->count);
            break;
        }
        case NVN_OP_DRAW_ARRAYS_INSTANCED: {
            const NvnCmdDrawArrays *da = (const NvnCmdDrawArrays *)payload;
            flush_dynamic_state(rs);
            fprintf(stderr, "nvn_replay: DrawArraysInstanced mode=%u count=%d inst=%d (skipped: no pipeline)\n",
                    da->mode, da->count, da->instance_count);
            break;
        }
        case NVN_OP_DRAW_ELEMENTS: {
            const NvnCmdDrawElements *de = (const NvnCmdDrawElements *)payload;
            NvnVkProgram *prog = nvn_vk_program_get(rs->bound_program);
            if (prog) {
                VkRenderPass rp = nvn_vk_get_default_render_pass();
                VkPipeline pipe = nvn_vk_program_get_pipeline(prog, rp, de->mode);
                if (pipe != VK_NULL_HANDLE) {
                    begin_render_pass_if_needed(rs);
                    vkCmdBindPipeline(rs->vk, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
                    flush_dynamic_state(rs);
                    vkCmdDraw(rs->vk, (uint32_t)de->count, 1, 0, 0);
                    break;
                }
            }
            flush_dynamic_state(rs);
            fprintf(stderr, "nvn_replay: DrawElements mode=%u count=%d (skipped: no pipeline)\n",
                    de->mode, de->count);
            break;
        }
        case NVN_OP_DRAW_ELEMENTS_BASE_VERTEX:
        case NVN_OP_DRAW_ELEMENTS_INSTANCED:
            flush_dynamic_state(rs);
            fprintf(stderr, "nvn_replay: DrawElements* (skipped: no pipeline)\n");
            break;
        case NVN_OP_DISPATCH_COMPUTE:
            fprintf(stderr, "nvn_replay: DispatchCompute (skipped: no pipeline)\n");
            break;

        /* -- Recursive call -- */
        case NVN_OP_CALL_COMMANDS:
        case NVN_OP_COPY_COMMANDS: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 4)) {
                const int32_t *cnt_p = (const int32_t *)payload;
                int32_t cnt = *cnt_p;
                const uint64_t *handles = (const uint64_t *)((const uint8_t *)payload + 4);
                for (int32_t i = 0; i < cnt; i++) {
                    const NvnCommandList *sub = nvn_cmd_get_list(handles[i]);
                    if (sub) replay_list(sub, rs);
                }
            }
            break;
        }

        /* -- Silently skipped for M4 (Bind*, SetPool, SetProgram, etc.) -- */
        default:
            break;
        }

        off += hdr->size;
    }
    return 1;
}

/* ---------------------------------------------------------------- public submit */

int nvn_replay_submit(const uint64_t *handles, int count) {
    if (!g_ready) {
        if (!nvn_replay_init()) return 0;
    }

    if (count <= 0 || !handles) return 1;

    /* Reset pool to reclaim all previously allocated command buffers */
    vkResetCommandPool(g_vk.device, g_pool, 0);

    int batch_idx = 0;
    int result = 1;

    for (int i = 0; i < count && batch_idx < REPLAY_POOL_CMDS; i++) {
        const NvnCommandList *list = nvn_cmd_get_list(handles[i]);
        if (!list) continue;

        VkCommandBuffer vk = g_cmds[batch_idx];

        VkCommandBufferBeginInfo bi = {0};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (!check_r(vkBeginCommandBuffer(vk, &bi), "vkBeginCommandBuffer")) {
            result = 0;
            break;
        }

        ReplayState rs = {0};
        rs.vk        = vk;
        rs.sc_img_idx = 0xFFFFFFFFu;
        /* Default viewport/scissor to full swapchain extent */
        rs.viewport.width    = (float)g_vk.sc_width;
        rs.viewport.height   = (float)g_vk.sc_height;
        rs.viewport.maxDepth = 1.0f;
        rs.scissor.extent.width  = g_vk.sc_width;
        rs.scissor.extent.height = g_vk.sc_height;

        replay_list(list, &rs);
        end_render_pass_if_needed(&rs);

        /* If we wrote to a swapchain image, transition back to PRESENT_SRC */
        if (rs.sc_img_idx != 0xFFFFFFFFu && rs.sc_img_idx < g_vk.sc_count) {
            image_barrier(vk, g_vk.sc_images[rs.sc_img_idx],
                VK_IMAGE_LAYOUT_GENERAL,
                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        }

        if (!check_r(vkEndCommandBuffer(vk), "vkEndCommandBuffer")) {
            result = 0;
            break;
        }

        batch_idx++;
    }

    if (batch_idx == 0) return result;

    /* Submit all recorded command buffers in one batch */
    vkResetFences(g_vk.device, 1, &g_fence);

    VkSubmitInfo si = {0};
    si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = (uint32_t)batch_idx;
    si.pCommandBuffers    = g_cmds;
    if (!check_r(vkQueueSubmit(g_vk.queue, 1, &si, g_fence), "vkQueueSubmit")) {
        return 0;
    }

    /* Wait synchronously for now — M5 can overlap with present */
    vkWaitForFences(g_vk.device, 1, &g_fence, VK_TRUE, UINT64_MAX);

    return result;
}
