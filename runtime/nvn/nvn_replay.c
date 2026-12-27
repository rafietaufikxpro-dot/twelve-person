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
#include "nvn_objects.h"
#include "nvn_vk.h"
#include "nvn_vk_shader.h"
#include "nn/nn_movie.h"
#include "astc_decode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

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
LOAD_D(vkCmdCopyBufferToImage);
LOAD_D(vkCmdCopyImageToBuffer);
LOAD_D(vkCmdBlitImage);
LOAD_D(vkCmdFillBuffer);
LOAD_D(vkCreateFence);
LOAD_D(vkDestroyFence);
LOAD_D(vkWaitForFences);
LOAD_D(vkResetFences);
LOAD_D(vkCreateBuffer);
LOAD_D(vkDestroyBuffer);
LOAD_D(vkGetBufferMemoryRequirements);
LOAD_D(vkAllocateMemory);
LOAD_D(vkFreeMemory);
LOAD_D(vkBindBufferMemory);
LOAD_D(vkMapMemory);
LOAD_D(vkCreateImage);
LOAD_D(vkDestroyImage);
LOAD_D(vkGetImageMemoryRequirements);
LOAD_D(vkBindImageMemory);
LOAD_D(vkCreateImageView);
LOAD_D(vkDestroyImageView);
LOAD_D(vkCreateFramebuffer);
LOAD_D(vkDestroyFramebuffer);
LOAD_D(vkCreateSampler);
LOAD_D(vkDestroySampler);
LOAD_D(vkCreateDescriptorPool);
LOAD_D(vkDestroyDescriptorPool);
LOAD_D(vkAllocateDescriptorSets);
LOAD_D(vkUpdateDescriptorSets);
LOAD_D(vkCmdBindDescriptorSets);
#undef LOAD_D

extern uint32_t nvn_vk_find_memory_type(uint32_t type_filter, uint32_t props);

/* ---------------------------------------------------------------- state */

#define REPLAY_POOL_CMDS 16   /* pre-allocated command buffers per pool */
#define REPLAY_RING_SIZE (96u * 1024u * 1024u) /* 96 MB M6/M12/M15 vertex/index/UBO + 8K font atlas ring */
#define M12_UBO_BANKS    16u
#define M12_BANK_BYTES   1024u
#define M12_UBO_BYTES    (M12_UBO_BANKS * M12_BANK_BYTES * 2u) /* 32768 bytes (16 VS + 16 FS banks) */

static NvnVkState   g_vk;
static VkCommandPool g_pool = VK_NULL_HANDLE;
static VkCommandBuffer g_cmds[REPLAY_POOL_CMDS];
static VkFence      g_fence = VK_NULL_HANDLE;
static VkBuffer     g_ring_buf = VK_NULL_HANDLE;
static VkDeviceMemory g_ring_mem = VK_NULL_HANDLE;
static uint8_t     *g_ring_ptr = NULL;
static uint32_t     g_ring_head = 0;

/* M7: Default sampler, 1x1 fallback texture, and descriptor pool */
static VkSampler        g_default_sampler = VK_NULL_HANDLE;
static VkImage          g_default_image   = VK_NULL_HANDLE;
static VkDeviceMemory   g_default_img_mem = VK_NULL_HANDLE;
static VkImageView      g_default_view    = VK_NULL_HANDLE;
static VkDescriptorPool g_desc_pool       = VK_NULL_HANDLE;
static VkDescriptorSet  g_default_dset    = VK_NULL_HANDLE;
static int          g_ready = 0;
static int          g_replay_drew_any = 0;
static int          g_need_frame_clear = 1;
static int          g_presented_frames = 0;
static uint64_t     g_prof_submit_ms = 0;
static uint64_t     g_prof_replay_us = 0;
static uint64_t     g_prof_submits = 0;
static uint64_t     g_prof_draws = 0;
static uint32_t     g_ring_gen = 0;

static inline int diag_vis_enabled(void) {
    static int s = -1;
    if (s < 0) s = (getenv("DIAG_VIS") != NULL) ? 1 : 0;
    return s;
}
static inline int diag_vis_match(void) {
    if (!diag_vis_enabled()) return 0;
    static int s_df = -2;
    if (s_df == -2) {
        const char *e = getenv("DIAG_FRAME");
        s_df = e ? atoi(e) : 120;
    }
    return g_presented_frames == s_df || (s_df > 0 && g_presented_frames == s_df + 60) || g_presented_frames == 120 || g_presented_frames == 220 || g_presented_frames == 320 || g_presented_frames == 550;
}

int nvn_replay_has_drawn(void) { return g_replay_drew_any; }
void nvn_replay_mark_frame_presented(void) {
    g_need_frame_clear = 1;
    g_presented_frames++;
#ifdef _WIN32
    static uint64_t s_fps_t0 = 0;
    static int s_fps_f0 = 0;
    extern unsigned long long __stdcall GetTickCount64(void);
    uint64_t now = GetTickCount64();
    if (s_fps_t0 == 0) { s_fps_t0 = now; s_fps_f0 = g_presented_frames; }
    else if (now - s_fps_t0 >= 2000) {
        int df = g_presented_frames - s_fps_f0;
        double dt = (double)(now - s_fps_t0);
        double fps = (double)df * 1000.0 / dt;
        double ms_per_frame = df > 0 ? dt / df : 0.0;
        double rep_ms = df > 0 ? ((double)g_prof_replay_us / 1000.0) / df : 0.0;
        double sub_ms = df > 0 ? (double)g_prof_submit_ms / df : 0.0;
        double sub_cnt = df > 0 ? (double)g_prof_submits / df : 0.0;
        double drw_cnt = df > 0 ? (double)g_prof_draws / df : 0.0;
        fprintf(stderr, "nvn_replay: frames=%d (%.1f FPS | %.1f ms/f | replay=%.1f ms, submit=%.1f ms, %.1f subs/f, %.0f draws/f)\n",
                g_presented_frames, fps, ms_per_frame, rep_ms, sub_ms, sub_cnt, drw_cnt);
        s_fps_t0 = now;
        s_fps_f0 = g_presented_frames;
        g_prof_replay_us = 0;
        g_prof_submit_ms = 0;
        g_prof_submits = 0;
        g_prof_draws = 0;
    }
#endif
}
extern uint32_t nvn_vk_current_image_idx(void);

typedef struct {
    int32_t         tex_id;
    int32_t         w, h;
    int32_t         fmt;
    void           *guest_mem;
    VkImage         image;
    VkDeviceMemory  mem;
    VkImageView     view;
    VkDescriptorSet dset;
    uint32_t        ubo_off;
    int             is_empty_rt;
    int             last_upload_frame;
} M8TexEntry;

#define M8_MAX_TEX_CACHE 8192
static M8TexEntry g_tex_cache[M8_MAX_TEX_CACHE];
static int        g_tex_cache_count = 0;

extern int nvn_obj_get_texture_info_by_id(int32_t tex_id, void **out_mem, int32_t *out_w, int32_t *out_h, int32_t *out_fmt);
extern int nvn_obj_get_sampler_wrap_by_id(int32_t smp_id, int32_t *out_s, int32_t *out_t);
extern void *nvn_obj_get_texture_ptr_by_id(int32_t tex_id);
extern int nvn_obj_is_window_texture(const void *tex);
extern int64_t nvn_obj_texture_get_width(const void *texture);
extern int64_t nvn_obj_texture_get_height(const void *texture);
extern int64_t nvn_obj_texture_get_format(const void *texture);
extern uint64_t nvn_obj_texture_get_pool(const void *texture);
extern uint64_t nvn_obj_texture_get_memory_offset(const void *texture);
extern uint64_t nvn_obj_texture_get_texture_address(const void *texture);

/* M17.5: Real offscreen Render Target (RTT) table keyed by (host NVNtexture*, w, h) + (pool, offset) + mem_addr aliasing */
typedef struct {
    uint64_t        tex_ptr;
    uint64_t        pool;
    uint64_t        offset;
    uint64_t        mem_addr;
    uint32_t        w, h;
    VkImage         image;
    VkDeviceMemory  mem;
    VkImageView     view;
    VkFramebuffer   fb;
    VkDescriptorSet dset;
    VkImageLayout   layout;
    int             ever_cleared;
    int             last_drawn_frame;
    uint64_t        last_seq;
} M175OffscreenRT;

#define MAX_OFFSCREEN_RTS 1024
static M175OffscreenRT  g_offscreen_rts[MAX_OFFSCREEN_RTS];
static int              g_offscreen_rt_count = 0;
static uint64_t         g_rtt_seq = 0;
static M175OffscreenRT *g_last_presentable_rt = NULL;

/* M23.2: Live Movie Vulkan Texture Upload -> Offscreen RTT */
#define M23_MOVIE_W 640u
#define M23_MOVIE_H 360u
static VkImage          g_movie_img = VK_NULL_HANDLE;
static VkDeviceMemory   g_movie_mem = VK_NULL_HANDLE;
static VkImageLayout    g_movie_layout = VK_IMAGE_LAYOUT_UNDEFINED;
static uint8_t         *g_movie_rgba = NULL;
static uint64_t         g_movie_seq = 0;
static int              g_movie_ready = 0;
static int              g_movie_auto_started = 0;
static M175OffscreenRT *g_movie_target_rt = NULL;
static volatile int     g_uititle_active = 0;
static int              g_uititle_saw_movie_bg = 0;

void nvn_replay_set_uititle_active(int active) {
    g_uititle_active = active;
}

static M175OffscreenRT *find_offscreen_rt(uint64_t tex_ptr) {
    if (!tex_ptr) return NULL;
    M175OffscreenRT *best = NULL;
    for (int i = 0; i < g_offscreen_rt_count; i++) {
        if (g_offscreen_rts[i].tex_ptr == tex_ptr) {
            if (!best ||
                g_offscreen_rts[i].ever_cleared > best->ever_cleared ||
                (g_offscreen_rts[i].ever_cleared == best->ever_cleared && g_offscreen_rts[i].last_seq > best->last_seq))
                best = &g_offscreen_rts[i];
        }
    }
    if (best && best->ever_cleared) return best;
    /* M31/M32: Also match aliased NVNtexture views sharing (pool, offset) or mem_addr,
       preferring exact (w,h), then ever_cleared == 1, then highest last_seq */
    uint64_t pool     = nvn_obj_texture_get_pool((const void *)(uintptr_t)tex_ptr);
    uint64_t off      = nvn_obj_texture_get_memory_offset((const void *)(uintptr_t)tex_ptr);
    uint64_t mem_addr = nvn_obj_texture_get_texture_address((const void *)(uintptr_t)tex_ptr);
    uint32_t w        = (uint32_t)nvn_obj_texture_get_width((const void *)(uintptr_t)tex_ptr);
    uint32_t h        = (uint32_t)nvn_obj_texture_get_height((const void *)(uintptr_t)tex_ptr);
    for (int i = 0; i < g_offscreen_rt_count; i++) {
        M175OffscreenRT *rt = &g_offscreen_rts[i];
        int match = (pool != 0 && rt->pool == pool && rt->offset == off) ||
                    (mem_addr != 0 && rt->mem_addr == mem_addr);
        if (!match) continue;
        int rt_wh = (w > 0 && h > 0 && rt->w == w && rt->h == h) ? 1 : 0;
        int best_wh = (best && w > 0 && h > 0 && best->w == w && best->h == h) ? 1 : 0;
        if (!best ||
            rt_wh > best_wh ||
            (rt_wh == best_wh && (rt->ever_cleared > best->ever_cleared ||
                                  (rt->ever_cleared == best->ever_cleared && rt->last_seq > best->last_seq)))) {
            best = rt;
        }
    }
    return best;
}

static M175OffscreenRT *get_or_create_offscreen_rt(uint64_t tex_ptr, uint32_t w, uint32_t h) {
    if (!tex_ptr || w == 0 || h == 0 || w > 4096 || h > 4096) return NULL;
    uint64_t pool     = nvn_obj_texture_get_pool((const void *)(uintptr_t)tex_ptr);
    uint64_t off      = nvn_obj_texture_get_memory_offset((const void *)(uintptr_t)tex_ptr);
    uint64_t mem_addr = nvn_obj_texture_get_texture_address((const void *)(uintptr_t)tex_ptr);
    for (int i = 0; i < g_offscreen_rt_count; i++) {
        if (g_offscreen_rts[i].tex_ptr == tex_ptr &&
            g_offscreen_rts[i].w == w && g_offscreen_rts[i].h == h) {
            g_offscreen_rts[i].last_seq = ++g_rtt_seq;
            return &g_offscreen_rts[i];
        }
    }
    for (int i = 0; i < g_offscreen_rt_count; i++) {
        M175OffscreenRT *rt = &g_offscreen_rts[i];
        if (rt->w == w && rt->h == h &&
            ((pool != 0 && rt->pool == pool && rt->offset == off) ||
             (mem_addr != 0 && rt->mem_addr == mem_addr))) {
            rt->last_seq = ++g_rtt_seq;
            return rt;
        }
    }
    if (g_offscreen_rt_count >= MAX_OFFSCREEN_RTS) {
        static int s_rt_full = 0;
        if (!s_rt_full) { s_rt_full = 1; fprintf(stderr, "nvn_replay: WARNING MAX_OFFSCREEN_RTS (%d) reached!\n", MAX_OFFSCREEN_RTS); }
        return NULL;
    }
    M175OffscreenRT *rt = &g_offscreen_rts[g_offscreen_rt_count++];
    memset(rt, 0, sizeof(*rt));
    VkRenderPass rp = nvn_vk_get_default_render_pass();
    if (rp == VK_NULL_HANDLE || g_vk.device == VK_NULL_HANDLE) return NULL;

    VkImageCreateInfo ici = {0};
    ici.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType     = VK_IMAGE_TYPE_2D;
    ici.format        = g_vk.sc_format;
    ici.extent.width  = w;
    ici.extent.height = h;
    ici.extent.depth  = 1;
    ici.mipLevels     = 1;
    ici.arrayLayers   = 1;
    ici.samples       = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ici.usage         = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                        VK_IMAGE_USAGE_SAMPLED_BIT |
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFramebuffer fb = VK_NULL_HANDLE;
    if (vkCreateImage(g_vk.device, &ici, NULL, &img) != VK_SUCCESS) return NULL;

    VkMemoryRequirements req = {0};
    vkGetImageMemoryRequirements(g_vk.device, img, &req);
    uint32_t mt = nvn_vk_find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == UINT32_MAX) mt = nvn_vk_find_memory_type(req.memoryTypeBits, 0);
    if (mt == UINT32_MAX) { vkDestroyImage(g_vk.device, img, NULL); return NULL; }

    VkMemoryAllocateInfo mai = {0};
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = req.size;
    mai.memoryTypeIndex = mt;
    if (vkAllocateMemory(g_vk.device, &mai, NULL, &mem) != VK_SUCCESS ||
        vkBindImageMemory(g_vk.device, img, mem, 0) != VK_SUCCESS) {
        vkDestroyImage(g_vk.device, img, NULL);
        if (mem != VK_NULL_HANDLE) vkFreeMemory(g_vk.device, mem, NULL);
        return NULL;
    }

    VkImageViewCreateInfo ivci = {0};
    ivci.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image                           = img;
    ivci.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format                          = g_vk.sc_format;
    ivci.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount     = 1;
    ivci.subresourceRange.layerCount     = 1;
    if (vkCreateImageView(g_vk.device, &ivci, NULL, &view) != VK_SUCCESS) {
        vkDestroyImage(g_vk.device, img, NULL);
        vkFreeMemory(g_vk.device, mem, NULL);
        return NULL;
    }

    VkFramebufferCreateInfo fbci = {0};
    fbci.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass      = rp;
    fbci.attachmentCount = 1;
    fbci.pAttachments    = &view;
    fbci.width           = w;
    fbci.height          = h;
    fbci.layers          = 1;
    if (vkCreateFramebuffer(g_vk.device, &fbci, NULL, &fb) != VK_SUCCESS) {
        vkDestroyImageView(g_vk.device, view, NULL);
        vkDestroyImage(g_vk.device, img, NULL);
        vkFreeMemory(g_vk.device, mem, NULL);
        return NULL;
    }

    rt->tex_ptr      = tex_ptr;
    rt->pool         = pool;
    rt->offset       = off;
    rt->mem_addr     = mem_addr;
    rt->w            = w;
    rt->h            = h;
    rt->image        = img;
    rt->mem          = mem;
    rt->view         = view;
    rt->fb           = fb;
    rt->dset         = VK_NULL_HANDLE;
    rt->layout           = VK_IMAGE_LAYOUT_UNDEFINED;
    rt->ever_cleared     = 0;
    rt->last_drawn_frame = -1;
    rt->last_seq         = ++g_rtt_seq;
    if (g_offscreen_rt_count <= 256 && diag_vis_enabled()) {
        fprintf(stderr, "nvn_replay: M17.5 created offscreen RTT #%d tex=0x%llx (%ux%u)\n",
                g_offscreen_rt_count, (unsigned long long)tex_ptr, w, h);
    }
    if (w == 1100u && h == 700u && !g_movie_auto_started) {
        g_movie_auto_started = 1;
        g_movie_target_rt = rt;
        nn_movie_open("Contents:/movie/movie/JoyConMode.webm", M23_MOVIE_W, M23_MOVIE_H, 1);
    }
    return rt;
}

static M8TexEntry *m8_find_tex(int32_t tex_id) {
    for (int i = g_tex_cache_count - 1; i >= 0; i--) {
        if (g_tex_cache[i].tex_id == tex_id) return &g_tex_cache[i];
    }
    return NULL;
}

static int m8_tex_is_stale(const M8TexEntry *e, int32_t tex_id) {
    if (!e) return 1;
    void *mem = NULL; int32_t w = 0, h = 0, fmt = 0;
    if (!nvn_obj_get_texture_info_by_id(tex_id, &mem, &w, &h, &fmt) || !mem) return 0;
    return (e->guest_mem != mem || e->w != w || e->h != h || e->fmt != fmt) ? 1 : 0;
}

static uint32_t ring_upload(const void *src, uint32_t size, uint32_t align);

static int nvn_fmt_to_vk(int fmt, VkFormat *out_vk, uint32_t *out_bpp, int *out_is_bc) {
    *out_is_bc = 0;
    switch (fmt) {
        case 1:  *out_vk = VK_FORMAT_R8_UNORM;                *out_bpp = 1;  return 1;
        case 26: *out_vk = VK_FORMAT_R8G8_UNORM;              *out_bpp = 2;  return 1;
        case 53: /* RGBX8 */
        case 56: *out_vk = VK_FORMAT_R8G8B8A8_UNORM;          *out_bpp = 4;  return 1;
        case 57: *out_vk = VK_FORMAT_R8G8B8A8_SRGB;           *out_bpp = 4;  return 1;
        case 61: *out_vk = VK_FORMAT_A2B10G10R10_UNORM_PACK32;*out_bpp = 4;  return 1;
        case 65: *out_vk = VK_FORMAT_R16G16B16A16_SFLOAT;     *out_bpp = 8;  return 1;
        case 66: *out_vk = VK_FORMAT_BC1_RGB_UNORM_BLOCK;     *out_bpp = 8;  *out_is_bc = 1; return 1; /* 0x42 RGB_DXT1 */
        case 67: *out_vk = VK_FORMAT_BC1_RGBA_UNORM_BLOCK;    *out_bpp = 8;  *out_is_bc = 1; return 1; /* 0x43 RGBA_DXT1 */
        case 68: *out_vk = VK_FORMAT_BC2_UNORM_BLOCK;         *out_bpp = 16; *out_is_bc = 1; return 1; /* 0x44 RGBA_DXT3 */
        case 69: *out_vk = VK_FORMAT_BC3_UNORM_BLOCK;         *out_bpp = 16; *out_is_bc = 1; return 1; /* 0x45 RGBA_DXT5 */
        case 70: *out_vk = VK_FORMAT_BC1_RGB_SRGB_BLOCK;      *out_bpp = 8;  *out_is_bc = 1; return 1; /* 0x46 RGB_DXT1_SRGB */
        case 71: *out_vk = VK_FORMAT_BC2_SRGB_BLOCK;          *out_bpp = 16; *out_is_bc = 1; return 1; /* 0x47 RGBA_DXT3_SRGB */
        case 72: *out_vk = VK_FORMAT_BC3_SRGB_BLOCK;          *out_bpp = 16; *out_is_bc = 1; return 1; /* 0x48 RGBA_DXT5_SRGB */
        case 73: *out_vk = VK_FORMAT_BC4_UNORM_BLOCK;         *out_bpp = 8;  *out_is_bc = 1; return 1; /* 0x49 RGTC1_UNORM (BC4) */
        case 74: *out_vk = VK_FORMAT_BC4_SNORM_BLOCK;         *out_bpp = 8;  *out_is_bc = 1; return 1; /* 0x4A RGTC1_SNORM (BC4) */
        case 75: *out_vk = VK_FORMAT_BC5_UNORM_BLOCK;         *out_bpp = 16; *out_is_bc = 1; return 1; /* 0x4B RGTC2_UNORM (BC5) */
        case 76: *out_vk = VK_FORMAT_BC5_SNORM_BLOCK;         *out_bpp = 16; *out_is_bc = 1; return 1; /* 0x4C RGTC2_SNORM (BC5) */
        case 77: *out_vk = VK_FORMAT_BC7_UNORM_BLOCK;         *out_bpp = 16; *out_is_bc = 1; return 1; /* 0x4D BPTC_UNORM (BC7) */
        case 78: *out_vk = VK_FORMAT_BC7_SRGB_BLOCK;          *out_bpp = 16; *out_is_bc = 1; return 1; /* 0x4E BPTC_SRGB (BC7) */
        case 79: *out_vk = VK_FORMAT_BC6H_UFLOAT_BLOCK;       *out_bpp = 16; *out_is_bc = 1; return 1; /* 0x4F BPTC_UFLOAT (BC6H) */
        case 80: *out_vk = VK_FORMAT_BC6H_SFLOAT_BLOCK;       *out_bpp = 16; *out_is_bc = 1; return 1; /* 0x50 BPTC_SFLOAT (BC6H) */
        default: *out_vk = VK_FORMAT_R8G8B8A8_UNORM;          *out_bpp = 4;  return 1;
    }
}

static void tegra_deswizzle_2d(const uint8_t *src, uint8_t *dst,
                               uint32_t bw, uint32_t bh, uint32_t bpp,
                               uint32_t forced_gobs_h) {
    uint32_t gobs_h = 16;
    while (gobs_h > 1 && (gobs_h * 8u) >= bh * 2u) gobs_h >>= 1;
    if (forced_gobs_h >= 1u && forced_gobs_h <= 16u) {
        gobs_h = forced_gobs_h;
    }
    uint32_t row_bytes = bw * bpp;
    uint32_t gobs_x = (row_bytes + 63u) / 64u;
    uint32_t block_size = gobs_h * 512u;
    uint32_t row_blocks_bytes = gobs_x * block_size;

    for (uint32_t y = 0; y < bh; y++) {
        uint32_t block_y = y / (gobs_h * 8u);
        uint32_t in_block_y = y % (gobs_h * 8u);
        uint32_t gob_y = in_block_y / 8u;
        uint32_t py = in_block_y & 7u;
        uint32_t y_base = block_y * row_blocks_bytes + gob_y * 512u;
        uint8_t *dst_row = dst + (size_t)y * row_bytes;
        for (uint32_t x = 0; x < bw; x++) {
            uint32_t xb = x * bpp;
            uint32_t gob_x = xb >> 6;
            uint32_t px = xb & 63u;
            uint32_t gob_off = ((px & 0x3fu) >> 5) * 256u
                             + ((py & 7u) >> 1) * 64u
                             + ((px & 0x1fu) >> 4) * 32u
                             + (py & 1u) * 16u
                             + (px & 0xfu);
            uint32_t src_off = y_base + gob_x * block_size + gob_off;
            memcpy(dst_row + xb, src + src_off, bpp);
        }
    }
}

#define ATLAS_STRIPS 32u
static uint64_t s_atlas_strip_hash[ATLAS_STRIPS];
static int      s_atlas_strip_init = 0;

static uint64_t atlas_hash_strip(const uint8_t *strip_ptr, uint32_t w, uint32_t strip_h) {
    uint64_t hval = 1469598103934665603ULL;
    uint32_t row_qwords = w >> 3;
    for (uint32_t y = 0; y < strip_h; y += 2u) {
        const uint64_t *row = (const uint64_t *)(strip_ptr + (size_t)y * w);
        for (uint32_t x = 0; x < row_qwords; x++) {
            hval = (hval ^ row[x]) * 1099511628211ULL;
        }
    }
    return hval;
}

static M8TexEntry *m8_upload_tex(VkCommandBuffer vk, int32_t tex_id) {
    M8TexEntry *e = m8_find_tex(tex_id);
    if (e && !m8_tex_is_stale(e, tex_id)) {
        /* M31: Refresh 8K R8 font atlas (nn::fontll) every 2 frames via 32 horizontal 2MB dirty strips */
        if (e->w >= 4096 && e->h >= 4096 && e->image != VK_NULL_HANDLE &&
            (g_presented_frames - e->last_upload_frame) >= 2) {
            void *mem = NULL; int32_t w = 0, h = 0, fmt = 0;
            if (nvn_obj_get_texture_info_by_id(tex_id, &mem, &w, &h, &fmt) && fmt == 1 && mem &&
                ((uint32_t)h % ATLAS_STRIPS) == 0u) {
                uint32_t strip_h = (uint32_t)h / ATLAS_STRIPS;
                uint32_t strip_bytes = (uint32_t)w * strip_h;
                int dirty[ATLAS_STRIPS];
                uint64_t new_h[ATLAS_STRIPS];
                int dirty_cnt = 0;
                for (uint32_t s = 0; s < ATLAS_STRIPS; s++) {
                    new_h[s] = atlas_hash_strip((const uint8_t *)mem + (size_t)s * strip_bytes, (uint32_t)w, strip_h);
                    dirty[s] = (!s_atlas_strip_init || new_h[s] != s_atlas_strip_hash[s]) ? 1 : 0;
                    if (dirty[s]) dirty_cnt++;
                }
                e->last_upload_frame = g_presented_frames;
                if (dirty_cnt == 0) return e;
                VkImageMemoryBarrier b1 = {0};
                b1.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                b1.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                b1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                b1.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b1.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b1.image = e->image;
                b1.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                b1.subresourceRange.levelCount = 1;
                b1.subresourceRange.layerCount = 1;
                b1.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
                b1.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                vkCmdPipelineBarrier(vk, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
                for (uint32_t s = 0; s < ATLAS_STRIPS; s++) {
                    if (!dirty[s]) continue;
                    const uint8_t *src_s = (const uint8_t *)mem + (size_t)s * strip_bytes;
                    uint32_t off = ring_upload(src_s, strip_bytes, 16u);
                    if (off == UINT32_MAX) break;
                    VkBufferImageCopy region = {0};
                    region.bufferOffset = (VkDeviceSize)off;
                    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    region.imageSubresource.layerCount = 1;
                    region.imageOffset.y = (int32_t)(s * strip_h);
                    region.imageExtent.width = (uint32_t)w;
                    region.imageExtent.height = strip_h;
                    region.imageExtent.depth = 1;
                    vkCmdCopyBufferToImage(vk, g_ring_buf, e->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
                    s_atlas_strip_hash[s] = new_h[s];
                }
                s_atlas_strip_init = 1;
                VkImageMemoryBarrier b2 = b1;
                b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                b2.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                b2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(vk, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b2);
            }
        }
        return e;
    }
    if (g_tex_cache_count >= M8_MAX_TEX_CACHE || !g_ring_ptr) return NULL;

    void *mem = NULL;
    int32_t w = 0, h = 0, fmt = 0;
    if (!nvn_obj_get_texture_info_by_id(tex_id, &mem, &w, &h, &fmt)) {
        static int32_t s_nf_ids[64];
        static int s_nf_cnt = 0;
        int seen = 0;
        for (int i = 0; i < s_nf_cnt; i++) if (s_nf_ids[i] == tex_id) { seen = 1; break; }
        if (!seen && s_nf_cnt < 64) {
            s_nf_ids[s_nf_cnt++] = tex_id;
            fprintf(stderr, "nvn_replay: M8 tex_id=%d not found in pool\n", tex_id);
        }
        return NULL;
    }
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) {
        fprintf(stderr, "nvn_replay: M8 tex_id=%d bad dims %dx%d fmt=%d\n", tex_id, w, h, fmt);
        return NULL;
    }

    uint8_t swz[4] = {2, 3, 4, 5};
    uint8_t layout[8] = {0};
    int32_t has_layout = 0;
    nvn_obj_get_texture_meta_by_id(tex_id, swz, layout, &has_layout);
    uint32_t forced_gobs_h = 0;
    if (has_layout && (layout[0] & 7u) <= 4u) {
        forced_gobs_h = 1u << (layout[0] & 7u);
    }

    VkFormat vk_fmt = VK_FORMAT_R8G8B8A8_UNORM;
    uint32_t bpp = 4;
    int is_bc = 0;
    uint32_t astc_bw = 0, astc_bh = 0;
    int astc_srgb = 0;
    if (fmt >= 121 && fmt <= 148) {
        static const uint8_t astc_dims[14][2] = {
            {4,4}, {5,4}, {5,5}, {6,5}, {6,6}, {8,5}, {8,6},
            {8,8}, {10,5}, {10,6}, {10,8}, {10,10}, {12,10}, {12,12}
        };
        int idx = fmt - 121;
        astc_srgb = (idx >= 14) ? 1 : 0;
        if (astc_srgb) idx -= 14;
        astc_bw = astc_dims[idx][0];
        astc_bh = astc_dims[idx][1];
        vk_fmt = astc_srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        bpp = 16;
        is_bc = 0;
    } else {
        nvn_fmt_to_vk(fmt, &vk_fmt, &bpp, &is_bc);
    }

    uint32_t bytes = 0;
    uint32_t off = UINT32_MAX;
    if (astc_bw > 0) {
        uint32_t abw = ((uint32_t)w + astc_bw - 1u) / astc_bw;
        uint32_t abh = ((uint32_t)h + astc_bh - 1u) / astc_bh;
        uint32_t astc_bytes = abw * abh * 16u;
        uint8_t *astc_tmp = (uint8_t *)malloc(astc_bytes);
        uint32_t rgba_bytes = (uint32_t)w * (uint32_t)h * 4u;
        uint8_t *rgba_tmp = (uint8_t *)malloc(rgba_bytes);
        if (!astc_tmp || !rgba_tmp) {
            free(astc_tmp);
            free(rgba_tmp);
            return NULL;
        }
        tegra_deswizzle_2d((const uint8_t *)mem, astc_tmp, abw, abh, 16u, forced_gobs_h);
        astc_decode_image_rgba8(astc_tmp, (uint32_t)w, (uint32_t)h, astc_bw, astc_bh, astc_srgb, rgba_tmp);
        free(astc_tmp);
        bytes = rgba_bytes;
        off = ring_upload(rgba_tmp, bytes, 16u);
        free(rgba_tmp);
    } else {
        uint32_t bw = is_bc ? (((uint32_t)w + 3u) / 4u) : (uint32_t)w;
        uint32_t bh = is_bc ? (((uint32_t)h + 3u) / 4u) : (uint32_t)h;
        bytes = bw * bh * bpp;
        if (fmt == 1 && w >= 4096) {
            /* M15: 8K R8 font atlas (nn::fontll) is pitch-linear in guest RAM */
            off = ring_upload(mem, bytes, 16u);
        } else {
            uint8_t *tmp = (uint8_t *)malloc(bytes);
            if (!tmp) return NULL;
            tegra_deswizzle_2d((const uint8_t *)mem, tmp, bw, bh, bpp, forced_gobs_h);
            off = ring_upload(tmp, bytes, 16u);
            free(tmp);
        }
    }
    if (off == UINT32_MAX) return NULL;

    VkImageCreateInfo ici = {0};
    ici.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType     = VK_IMAGE_TYPE_2D;
    ici.format        = vk_fmt;
    ici.extent.width  = (uint32_t)w;
    ici.extent.height = (uint32_t)h;
    ici.extent.depth  = 1;
    ici.mipLevels     = 1;
    ici.arrayLayers   = 1;
    ici.samples       = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ici.usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory dmem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImage(g_vk.device, &ici, NULL, &img) != VK_SUCCESS) return NULL;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(g_vk.device, img, &req);
    uint32_t mt = nvn_vk_find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == UINT32_MAX) mt = nvn_vk_find_memory_type(req.memoryTypeBits, 0);
    if (mt == UINT32_MAX) { vkDestroyImage(g_vk.device, img, NULL); return NULL; }
    VkMemoryAllocateInfo mai = {0};
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = req.size;
    mai.memoryTypeIndex = mt;
    if (vkAllocateMemory(g_vk.device, &mai, NULL, &dmem) != VK_SUCCESS ||
        vkBindImageMemory(g_vk.device, img, dmem, 0) != VK_SUCCESS) {
        vkDestroyImage(g_vk.device, img, NULL);
        if (dmem != VK_NULL_HANDLE) vkFreeMemory(g_vk.device, dmem, NULL);
        return NULL;
    }
    VkImageViewCreateInfo ivci = {0};
    ivci.sType                       = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image                       = img;
    ivci.viewType                    = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format                      = vk_fmt;
    {
        int explicit_swz = nvn_obj_texture_has_explicit_swizzle(tex_id);
        int is_ident_swz = (swz[0] == 2 && swz[1] == 3 && swz[2] == 4 && swz[3] == 5);
        int has_valid_swz = (swz[0] <= 5 && swz[1] <= 5 && swz[2] <= 5 && swz[3] <= 5) &&
                            (explicit_swz || ((swz[0] | swz[1] | swz[2] | swz[3]) != 0));
        if (has_valid_swz && (explicit_swz || !is_ident_swz)) {
            static const VkComponentSwizzle swz_map[6] = {
                VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE,
                VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G,
                VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A
            };
            ivci.components.r = swz_map[swz[0]];
            ivci.components.g = swz_map[swz[1]];
            ivci.components.b = swz_map[swz[2]];
            ivci.components.a = swz_map[swz[3]];
        } else if (vk_fmt == VK_FORMAT_R8_UNORM || vk_fmt == VK_FORMAT_BC4_UNORM_BLOCK) {
            ivci.components.r = VK_COMPONENT_SWIZZLE_R;
            ivci.components.g = VK_COMPONENT_SWIZZLE_R;
            ivci.components.b = VK_COMPONENT_SWIZZLE_R;
            ivci.components.a = VK_COMPONENT_SWIZZLE_R;
        } else if (vk_fmt == VK_FORMAT_BC5_UNORM_BLOCK || vk_fmt == VK_FORMAT_R8G8_UNORM) {
            ivci.components.r = VK_COMPONENT_SWIZZLE_R;
            ivci.components.g = VK_COMPONENT_SWIZZLE_R;
            ivci.components.b = VK_COMPONENT_SWIZZLE_R;
            ivci.components.a = VK_COMPONENT_SWIZZLE_G;
        }
    }
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1;
    ivci.subresourceRange.layerCount = 1;
    if (vkCreateImageView(g_vk.device, &ivci, NULL, &view) != VK_SUCCESS) {
        vkDestroyImage(g_vk.device, img, NULL);
        vkFreeMemory(g_vk.device, dmem, NULL);
        return NULL;
    }

    /* Transition UNDEFINED -> TRANSFER_DST_OPTIMAL, copy, -> SHADER_READ_ONLY_OPTIMAL */
    VkImageMemoryBarrier b1 = {0};
    b1.sType                       = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b1.oldLayout                   = VK_IMAGE_LAYOUT_UNDEFINED;
    b1.newLayout                   = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b1.srcQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
    b1.dstQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
    b1.image                       = img;
    b1.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b1.subresourceRange.levelCount = 1;
    b1.subresourceRange.layerCount = 1;
    b1.dstAccessMask               = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(vk, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &b1);

    VkBufferImageCopy region = {0};
    region.bufferOffset                    = (VkDeviceSize)off;
    region.imageSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount     = 1;
    region.imageExtent.width               = (uint32_t)w;
    region.imageExtent.height              = (uint32_t)h;
    region.imageExtent.depth               = 1;
    vkCmdCopyBufferToImage(vk, g_ring_buf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    VkImageMemoryBarrier b2 = b1;
    b2.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b2.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(vk, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, NULL, 0, NULL, 1, &b2);

    e = &g_tex_cache[g_tex_cache_count++];
    e->last_upload_frame = g_presented_frames;
    if (fmt == 1 && w >= 4096 && h >= 4096 && ((uint32_t)h % ATLAS_STRIPS) == 0u) {
        uint32_t strip_h = (uint32_t)h / ATLAS_STRIPS;
        uint32_t strip_bytes = (uint32_t)w * strip_h;
        for (uint32_t s = 0; s < ATLAS_STRIPS; s++) {
            s_atlas_strip_hash[s] = atlas_hash_strip((const uint8_t *)mem + (size_t)s * strip_bytes, (uint32_t)w, strip_h);
        }
        s_atlas_strip_init = 1;
    }
    e->tex_id = tex_id; e->w = w; e->h = h;
    e->fmt = fmt; e->guest_mem = mem;
    e->image = img; e->mem = dmem; e->view = view; e->dset = VK_NULL_HANDLE;
    {
        const uint8_t *p = g_ring_ptr + off;
        uint32_t nz = 0;
        for (uint32_t bi = 0; bi < bytes; bi++) if (p[bi]) { nz = 1; break; }
        e->is_empty_rt = (nz == 0 && w >= 640 && h >= 360) ? 1 : 0;
    }
    if (g_tex_cache_count <= 25 || diag_vis_enabled()) {
        const uint8_t *p = g_ring_ptr + off;
        uint32_t nz = 0;
        for (uint32_t bi = 0; bi < bytes; bi++) if (p[bi]) nz++;
        fprintf(stderr, "nvn_replay: M8 uploaded guest texture id=%d (%dx%d fmt=%d bytes=%u nonzero=%u has_layout=%d layout=[%02x,%02x,%02x,%02x,%02x,%02x,%02x,%02x] swz=[%u,%u,%u,%u] forced_gh=%u)\n",
                tex_id, w, h, fmt, bytes, nz, has_layout,
                layout[0], layout[1], layout[2], layout[3],
                layout[4], layout[5], layout[6], layout[7],
                swz[0], swz[1], swz[2], swz[3], forced_gobs_h);
        if (nz > 0) {
            char fn[256];
            snprintf(fn, sizeof(fn), "dump_tex_%d_%dx%d_fmt%d.bin", tex_id, w, h, fmt);
            FILE *fp = fopen(fn, "wb");
            if (fp) { fwrite(p, 1, bytes, fp); fclose(fp); }
        }
    }
    return e;
}

static void *nvn_addr_to_host(uint64_t addr);

typedef struct {
    int      frame;
    uint32_t gen;
    uint64_t addr;
    uint32_t size;
    uint64_t sig;
    uint32_t ring_off;
} VbFrameCacheEntry;

#define VB_FRAME_CACHE_CAP 64
static VbFrameCacheEntry g_vb_cache[VB_FRAME_CACHE_CAP];
static int g_vb_cache_frame = -1;
static int g_vb_cache_cnt = 0;

static void bind_vertex_buffers_for_draw(VkCommandBuffer vk, const uint64_t vb_addr[8], const uint64_t vb_size[8]) {
    if (g_ring_buf == VK_NULL_HANDLE) return;
    if (g_vb_cache_frame != g_presented_frames) {
        g_vb_cache_frame = g_presented_frames;
        g_vb_cache_cnt = 0;
    }
    for (uint32_t i = 0; i < 8; i++) {
        if (!vb_addr[i] || vb_size[i] == 0) continue;
        void *vb_src = nvn_addr_to_host(vb_addr[i]);
        if (!vb_src) continue;
        uint32_t sz = (vb_size[i] > (2u * 1024u * 1024u)) ? (2u * 1024u * 1024u) : (uint32_t)vb_size[i];
        uint64_t sig = 0;
        if (sz >= 8u && sz <= 4096u) {
            uint64_t w0, w1;
            memcpy(&w0, vb_src, 8);
            memcpy(&w1, (const uint8_t *)vb_src + sz - 8u, 8);
            sig = w0 ^ (w1 * 0x9e3779b97f4a7c15ULL);
        }
        uint32_t off = UINT32_MAX;
        for (int k = 0; k < g_vb_cache_cnt; k++) {
            if (g_vb_cache[k].gen == g_ring_gen &&
                g_vb_cache[k].addr == vb_addr[i] &&
                g_vb_cache[k].size == sz &&
                g_vb_cache[k].sig == sig) {
                off = g_vb_cache[k].ring_off;
                break;
            }
        }
        if (off == UINT32_MAX) {
            off = ring_upload(vb_src, sz, 16u);
            if (off != UINT32_MAX && g_vb_cache_cnt < VB_FRAME_CACHE_CAP) {
                g_vb_cache[g_vb_cache_cnt].frame = g_presented_frames;
                g_vb_cache[g_vb_cache_cnt].gen = g_ring_gen;
                g_vb_cache[g_vb_cache_cnt].addr = vb_addr[i];
                g_vb_cache[g_vb_cache_cnt].size = sz;
                g_vb_cache[g_vb_cache_cnt].sig = sig;
                g_vb_cache[g_vb_cache_cnt].ring_off = off;
                g_vb_cache_cnt++;
            }
        }
        if (off != UINT32_MAX) {
            VkDeviceSize vbo_off = (VkDeviceSize)off;
            vkCmdBindVertexBuffers(vk, i, 1, &g_ring_buf, &vbo_off);
        }
    }
}

static void write_ubo_slot(uint32_t off,
                           const uint64_t vs_ub_addr[M12_UBO_BANKS], const uint64_t vs_ub_size[M12_UBO_BANKS],
                           const uint64_t fs_ub_addr[M12_UBO_BANKS], const uint64_t fs_ub_size[M12_UBO_BANKS],
                           uint32_t rt_w, uint32_t rt_h) {
    if (!g_ring_ptr || off == UINT32_MAX || off + M12_UBO_BYTES > REPLAY_RING_SIZE) return;
    static uint8_t s_ubo_tmp[M12_UBO_BYTES];
    memset(s_ubo_tmp, 0, M12_UBO_BYTES);
    for (uint32_t b = 0; b < M12_UBO_BANKS; b++) {
        if (vs_ub_addr[b] && vs_ub_size[b] > 0 && vs_ub_size[b] <= 65536u) {
            void *src = nvn_addr_to_host(vs_ub_addr[b]);
            if (src) {
                uint32_t sz = (vs_ub_size[b] > M12_BANK_BYTES) ? M12_BANK_BYTES : (uint32_t)vs_ub_size[b];
                uint8_t *dst = s_ubo_tmp + b * M12_BANK_BYTES;
                memcpy(dst, src, sz);
                /* M31: Clean Vulkan clip-space Y-flip (Row 1 negation) on native nn::ui2d (>=560B) and nn::font (192B) */
                if (b == 0 && vs_ub_size[0] >= 560u) {
                    float *vu = (float *)dst;
                    if (diag_vis_match()) {
                        fprintf(stderr, "[DIAG UI2D-RAW F%d rt=%ux%u] P=(%.4f,%.4f,%.4f,%.4f | %.4f,%.4f,%.4f,%.4f | %.4f,%.4f,%.4f,%.4f | %.4f,%.4f,%.4f,%.4f) MV=(%.3f,%.3f,%.3f,%.3f | %.3f,%.3f,%.3f,%.3f | %.3f,%.3f,%.3f,%.3f) sz=(%.1f,%.1f)\n",
                                g_presented_frames, rt_w, rt_h,
                                vu[0],vu[1],vu[2],vu[3], vu[4],vu[5],vu[6],vu[7],
                                vu[8],vu[9],vu[10],vu[11], vu[12],vu[13],vu[14],vu[15],
                                vu[16],vu[17],vu[18],vu[19], vu[20],vu[21],vu[22],vu[23],
                                vu[24],vu[25],vu[26],vu[27], vu[132], vu[133]);
                    }
                    if (isnan(vu[16]) || isnan(vu[24]) || (vu[16] == 0.0f && vu[21] == 0.0f)) {
                        memset(vu, 0, 16 * sizeof(float));
                        vu[0]  =  1.0f / 960.0f;
                        vu[5]  = -1.0f / 540.0f;
                        vu[11] =  0.5f;
                        vu[15] =  1.0f;
                        memset(vu + 16, 0, 12 * sizeof(float));
                        vu[16] = 1.0f; vu[21] = 1.0f; vu[26] = 1.0f;
                    } else {
                        vu[4] = -vu[4];
                        vu[5] = -vu[5];
                        vu[6] = -vu[6];
                        vu[7] = -vu[7];
                    }
                } else if (b == 0 && vs_ub_size[0] == 192u) {
                    float *vu = (float *)dst;
                    if (diag_vis_match()) {
                        fprintf(stderr, "[DIAG FONT-RAW F%d rt=%ux%u] m0..3=(%.4f,%.4f,%.4f,%.4f) m4..7=(%.4f,%.4f,%.4f,%.4f) m8..11=(%.4f,%.4f,%.4f,%.4f) m12..15=(%.4f,%.4f,%.4f,%.4f)\n",
                                g_presented_frames, rt_w, rt_h,
                                vu[0], vu[1], vu[2], vu[3], vu[4], vu[5], vu[6], vu[7],
                                vu[8], vu[9], vu[10], vu[11], vu[12], vu[13], vu[14], vu[15]);
                    }
                    if (isnan(vu[0]) || isnan(vu[3])) {
                        memset(vu, 0, 16 * sizeof(float));
                        vu[15] = 1.0f;
                    } else {
                        vu[4] = -vu[4];
                        vu[5] = -vu[5];
                        vu[6] = -vu[6];
                        vu[7] = -vu[7];
                    }
                }
            }
        }
        if (fs_ub_addr[b] && fs_ub_size[b] > 0 && fs_ub_size[b] <= 65536u) {
            void *src = nvn_addr_to_host(fs_ub_addr[b]);
            if (src) {
                uint32_t sz = (fs_ub_size[b] > M12_BANK_BYTES) ? M12_BANK_BYTES : (uint32_t)fs_ub_size[b];
                uint8_t *dst = s_ubo_tmp + (M12_UBO_BANKS + b) * M12_BANK_BYTES;
                memcpy(dst, src, sz);
                /* M15: FS UBO is 100% NaN-free; keep authentic game tint/alpha values */
            }
        }
    }
    /* M29: Keep active card neon lime border (prog=4255 / prog=4254) steady & vivid across full pulse cycle */
    if (vs_ub_size[0] == 560u && fs_ub_size[0] == 144u && vs_ub_addr[0] && fs_ub_addr[0]) {
        const float *v0s = (const float *)nvn_addr_to_host(vs_ub_addr[0]);
        const float *f0s = (const float *)nvn_addr_to_host(fs_ub_addr[0]);
        if (v0s && f0s &&
            v0s[132] >= 1080.0f && v0s[132] <= 1124.0f &&
            v0s[133] >= 820.0f  && v0s[133] <= 866.0f &&
            f0s[1] >= 0.80f && f0s[1] > f0s[2] + 0.35f && f0s[0] >= 0.45f) {
            float *fu0 = (float *)(s_ubo_tmp + (M12_UBO_BANKS + 0) * M12_BANK_BYTES);
            float *fu1 = (float *)(s_ubo_tmp + (M12_UBO_BANKS + 1) * M12_BANK_BYTES);
            float fade = (f0s[3] < 0.5f) ? (f0s[3] * 2.0f) : 1.0f;
            if (fade < 0.0f) fade = 0.0f;
            if (fade > 1.0f) fade = 1.0f;
            fu0[0] = 0.85f; fu0[1] = 1.0f; fu0[2] = 0.22f; fu0[3] = fade;
            memset(fu1, 0, 32 * sizeof(float));
            fu1[0] = 2.0f / 1120.0f;
            fu1[1] = 2.0f / 862.0f;
            fu1[2] = 1.0f;
            for (int c = 0; c < 4; c++) {
                fu1[4 + c * 4 + 0] = 2.0f;
                fu1[4 + c * 4 + 1] = 22.0f;
                fu1[4 + c * 4 + 2] = 1.0f - 22.0f / 560.0f;
                fu1[4 + c * 4 + 3] = 1.0f - 22.0f / 431.0f;
            }
            fu1[21] = 1.0f;
            fu1[24] = 24.0f;
            fu1[25] = 22.8571f;
            fu1[26] = 1.0f;
            fu1[28] = 0.85f;
            fu1[29] = 1.0f;
            fu1[30] = 0.22f;
            fu1[31] = fade;
        }
    }
    memcpy(g_ring_ptr + off, s_ubo_tmp, M12_UBO_BYTES);
}

static NvnVkProgram *g_prog_4255 = NULL;
static uint32_t g_default_ubo_off = UINT32_MAX;

static VkSampler g_wrap_samplers[8][8];

static VkSamplerAddressMode nvn_wrap_to_vk(int32_t w) {
    switch (w & 7) {
        case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        case 3:
        case 6: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case 0:
        case 2:
        case 7:
        default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

static VkSampler get_vk_sampler_for_handle(uint64_t handle) {
    if (!handle || g_vk.device == VK_NULL_HANDLE) return g_default_sampler;
    int32_t smp_id = (int32_t)(handle >> 20);
    int32_t ws = 2, wt = 2;
    if (!nvn_obj_get_sampler_wrap_by_id(smp_id, &ws, &wt)) {
        return g_default_sampler;
    }
    if (diag_vis_enabled()) {
        static uint64_t s_seen_wraps = 0;
        int key = ((ws & 7) << 3) | (wt & 7);
        if (key < 64 && !(s_seen_wraps & (1ULL << key))) {
            s_seen_wraps |= (1ULL << key);
            fprintf(stderr, "[DIAG WRAP] handle=0x%llx tid=%d smp=%d ws=%d wt=%d\n",
                    (unsigned long long)handle, (int)(handle & 0xfffffu), smp_id, ws, wt);
        }
    }
    VkSamplerAddressMode am_u = nvn_wrap_to_vk(ws);
    VkSamplerAddressMode am_v = nvn_wrap_to_vk(wt);
    if (am_u == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE &&
        am_v == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE) {
        return g_default_sampler;
    }
    int iu = (int)am_u & 7;
    int iv = (int)am_v & 7;
    if (g_wrap_samplers[iu][iv] == VK_NULL_HANDLE) {
        VkSamplerCreateInfo sci = {0};
        sci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sci.magFilter    = VK_FILTER_LINEAR;
        sci.minFilter    = VK_FILTER_LINEAR;
        sci.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.addressModeU = am_u;
        sci.addressModeV = am_v;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(g_vk.device, &sci, NULL, &g_wrap_samplers[iu][iv]) != VK_SUCCESS) {
            return g_default_sampler;
        }
    }
    return g_wrap_samplers[iu][iv];
}

static VkDescriptorImageInfo resolve_tex_image_info(uint64_t handle, M175OffscreenRT *cur_rp_rt) {
    VkDescriptorImageInfo dii = { g_default_sampler, g_default_view, VK_IMAGE_LAYOUT_GENERAL };
    if (!handle) return dii;
    int32_t tid = (int32_t)(handle & 0xfffffu);
    VkSampler smp = get_vk_sampler_for_handle(handle);
    void *tptr = nvn_obj_get_texture_ptr_by_id(tid);
    M175OffscreenRT *rtt = tptr ? find_offscreen_rt((uint64_t)(uintptr_t)tptr) : NULL;
    if (rtt && rtt != cur_rp_rt && rtt->view != VK_NULL_HANDLE) {
        dii.sampler = smp;
        dii.imageView = rtt->view;
        dii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        return dii;
    }
    M8TexEntry *e = m8_find_tex(tid);
    if (e && e->view != VK_NULL_HANDLE) {
        dii.sampler = smp;
        dii.imageView = e->view;
        dii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        return dii;
    }
    return dii;
}

static void *resolve_tex_tag(uint64_t handle, M175OffscreenRT *cur_rp_rt) {
    if (!handle) return NULL;
    int32_t tid = (int32_t)(handle & 0xfffffu);
    void *tptr = nvn_obj_get_texture_ptr_by_id(tid);
    M175OffscreenRT *rtt = tptr ? find_offscreen_rt((uint64_t)(uintptr_t)tptr) : NULL;
    if (rtt && rtt != cur_rp_rt && rtt->view != VK_NULL_HANDLE) {
        return (void *)rtt->image;
    }
    M8TexEntry *e = m8_find_tex(tid);
    if (e && e->view != VK_NULL_HANDLE) {
        return e->guest_mem ? e->guest_mem : (void *)e->image;
    }
    return NULL;
}

typedef struct {
    uint64_t h[4];
    void    *mem[4];
    VkDescriptorSet dset;
} M19MultiTexDset;

#define M19_MAX_MT_DSETS 4096
static M19MultiTexDset g_mt_dsets[M19_MAX_MT_DSETS];
static int g_mt_dset_cnt = 0;

static void update_dset_6(VkDescriptorSet dset, VkDeviceSize ubo_len, VkDeviceSize ssbo_len,
                          const VkDescriptorImageInfo dii[4]) {
    VkDescriptorBufferInfo dbi  = { g_ring_buf, 0, ubo_len };
    VkDescriptorBufferInfo dbi2 = { g_ring_buf, 0, ssbo_len };
    VkWriteDescriptorSet writes[6] = {0};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = dset; writes[0].dstBinding = 0; writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; writes[0].pBufferInfo = &dbi;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = dset; writes[1].dstBinding = 1; writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; writes[1].pImageInfo = &dii[0];
    writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[2].dstSet = dset; writes[2].dstBinding = 2; writes[2].descriptorCount = 1;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC; writes[2].pBufferInfo = &dbi2;
    for (int i = 0; i < 3; i++) {
        writes[3 + i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[3 + i].dstSet = dset; writes[3 + i].dstBinding = (uint32_t)(3 + i); writes[3 + i].descriptorCount = 1;
        writes[3 + i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; writes[3 + i].pImageInfo = &dii[1 + i];
    }
    vkUpdateDescriptorSets(g_vk.device, 6, writes, 0, NULL);
}

static void bind_descriptors_for_draw(VkCommandBuffer vk, NvnVkProgram *prog,
                                      const uint64_t tex_handles[4],
                                      const uint64_t vs_ub_addr[M12_UBO_BANKS], const uint64_t vs_ub_size[M12_UBO_BANKS],
                                      const uint64_t fs_ub_addr[M12_UBO_BANKS], const uint64_t fs_ub_size[M12_UBO_BANKS],
                                      uint64_t ssbo_addr0, uint64_t ssbo_size0,
                                      M175OffscreenRT *cur_rp_rt) {
    uint64_t tex_handle = tex_handles ? tex_handles[0] : 0;
    if (!prog || prog->pipe_layout == VK_NULL_HANDLE || prog->desc_layout == VK_NULL_HANDLE) return;
    if (g_desc_pool == VK_NULL_HANDLE || g_ring_buf == VK_NULL_HANDLE ||
        g_default_view == VK_NULL_HANDLE || g_default_sampler == VK_NULL_HANDLE) return;

    VkDeviceSize ubo_len = M12_UBO_BYTES;
    VkDeviceSize ssbo_len = 65536u;
    uint32_t dyn_off = ring_upload(NULL, M12_UBO_BYTES, 256u);
    if (dyn_off == UINT32_MAX) dyn_off = 0;
    write_ubo_slot(dyn_off, vs_ub_addr, vs_ub_size, fs_ub_addr, fs_ub_size,
                   cur_rp_rt ? cur_rp_rt->w : g_vk.sc_width,
                   cur_rp_rt ? cur_rp_rt->h : g_vk.sc_height);

    uint32_t ssbo_off = 0;
    if (ssbo_addr0 && ssbo_size0 > 0) {
        void *ssrc = nvn_addr_to_host(ssbo_addr0);
        uint32_t ssz = (ssbo_size0 > 65536u) ? 65536u : (uint32_t)ssbo_size0;
        uint32_t so = ring_upload(NULL, 65536u, 256u);
        if (so != UINT32_MAX) {
            if (ssrc) memcpy(g_ring_ptr + so, ssrc, ssz);
            ssbo_off = so;
        }
    }
    uint32_t dyn_offs[2] = { dyn_off, ssbo_off };

    /* M19: Multi-texture OR non-default-wrap sampler path */
    int need_custom_smp = (tex_handles && tex_handles[0] &&
                           get_vk_sampler_for_handle(tex_handles[0]) != g_default_sampler);
    if (tex_handles && (tex_handles[1] || tex_handles[2] || tex_handles[3] || need_custom_smp)) {
        void *tags[4];
        for (int k = 0; k < 4; k++) tags[k] = resolve_tex_tag(tex_handles[k], cur_rp_rt);
        VkDescriptorSet mt_ds = VK_NULL_HANDLE;
        for (int i = 0; i < g_mt_dset_cnt; i++) {
            if (g_mt_dsets[i].h[0] == tex_handles[0] && g_mt_dsets[i].h[1] == tex_handles[1] &&
                g_mt_dsets[i].h[2] == tex_handles[2] && g_mt_dsets[i].h[3] == tex_handles[3] &&
                g_mt_dsets[i].mem[0] == tags[0] && g_mt_dsets[i].mem[1] == tags[1] &&
                g_mt_dsets[i].mem[2] == tags[2] && g_mt_dsets[i].mem[3] == tags[3]) {
                mt_ds = g_mt_dsets[i].dset;
                break;
            }
        }
        if (mt_ds == VK_NULL_HANDLE && g_mt_dset_cnt < M19_MAX_MT_DSETS) {
            VkDescriptorSetAllocateInfo dsai = {0};
            dsai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            dsai.descriptorPool     = g_desc_pool;
            dsai.descriptorSetCount = 1;
            dsai.pSetLayouts        = &prog->desc_layout;
            if (vkAllocateDescriptorSets(g_vk.device, &dsai, &mt_ds) == VK_SUCCESS) {
                VkDescriptorImageInfo dii[4];
                for (int k = 0; k < 4; k++) dii[k] = resolve_tex_image_info(tex_handles[k], cur_rp_rt);
                update_dset_6(mt_ds, ubo_len, ssbo_len, dii);
                M19MultiTexDset *slot = &g_mt_dsets[g_mt_dset_cnt++];
                for (int k = 0; k < 4; k++) { slot->h[k] = tex_handles[k]; slot->mem[k] = tags[k]; }
                slot->dset = mt_ds;
            }
        }
        if (mt_ds != VK_NULL_HANDLE) {
            vkCmdBindDescriptorSets(vk, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    prog->pipe_layout, 0, 1, &mt_ds, 2, dyn_offs);
            return;
        }
    }

    if (tex_handle) {
        int32_t tid = (int32_t)(tex_handle & 0xfffffu);
        /* M17.5: Check offscreen RTT cache FIRST (by NVNtexture* pointer) */
        void *tptr = nvn_obj_get_texture_ptr_by_id(tid);
        M175OffscreenRT *rtt = tptr ? find_offscreen_rt((uint64_t)(uintptr_t)tptr) : NULL;
        if (diag_vis_enabled() && g_presented_frames == 192) {
            uint64_t tp_p = tptr ? nvn_obj_texture_get_pool(tptr) : 0;
            uint64_t tp_o = tptr ? nvn_obj_texture_get_memory_offset(tptr) : 0;
            uint64_t tp_m = tptr ? nvn_obj_texture_get_texture_address(tptr) : 0;
            int32_t tp_w  = tptr ? (int32_t)nvn_obj_texture_get_width(tptr) : 0;
            int32_t tp_h  = tptr ? (int32_t)nvn_obj_texture_get_height(tptr) : 0;
            fprintf(stderr, "  [DIAG BIND F192] prog=%u tid=%d tptr=%p(%dx%d m=0x%llx p=0x%llx+0x%llx) rtt=%p(%ux%u) cur_rp=%p\n",
                    prog->id, tid, tptr, tp_w, tp_h, (unsigned long long)tp_m,
                    (unsigned long long)tp_p, (unsigned long long)tp_o,
                    (void *)rtt, rtt ? rtt->w : 0, rtt ? rtt->h : 0, (void *)cur_rp_rt);
        }
        if (rtt && diag_vis_enabled() && g_presented_frames == 330) {
            const float *du = (const float *)nvn_addr_to_host(vs_ub_addr[0]);
            if (du && vs_ub_size[0] >= 560) {
                fprintf(stderr, "[DIAG CARD F330 prog=%u tid=%d rtt=%ux%u cur=%ux%u] ", prog->id, tid, rtt->w, rtt->h,
                        cur_rp_rt ? cur_rp_rt->w : g_vk.sc_width, cur_rp_rt ? cur_rp_rt->h : g_vk.sc_height);
                for (int di = 28; di < 140; di++) if (du[di] != 0.0f) fprintf(stderr, "[%d]=%.2f ", di, du[di]);
                fprintf(stderr, "\n");
            }
        }
        if (rtt && rtt != cur_rp_rt && rtt->view != VK_NULL_HANDLE) {
            if (rtt->dset == VK_NULL_HANDLE) {
                VkDescriptorSetAllocateInfo dsai = {0};
                dsai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                dsai.descriptorPool     = g_desc_pool;
                dsai.descriptorSetCount = 1;
                dsai.pSetLayouts        = &prog->desc_layout;
                if (vkAllocateDescriptorSets(g_vk.device, &dsai, &rtt->dset) == VK_SUCCESS) {
                    VkDescriptorImageInfo dii[4] = {
                        { g_default_sampler, rtt->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                        { g_default_sampler, g_default_view, VK_IMAGE_LAYOUT_GENERAL },
                        { g_default_sampler, g_default_view, VK_IMAGE_LAYOUT_GENERAL },
                        { g_default_sampler, g_default_view, VK_IMAGE_LAYOUT_GENERAL },
                    };
                    update_dset_6(rtt->dset, ubo_len, ssbo_len, dii);
                }
            }
            if (rtt->dset != VK_NULL_HANDLE) {
                vkCmdBindDescriptorSets(vk, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                        prog->pipe_layout, 0, 1, &rtt->dset, 2, dyn_offs);
                return;
            }
        }

        M8TexEntry *e = m8_find_tex(tid);
        if (e && e->view != VK_NULL_HANDLE) {
            if (e->dset == VK_NULL_HANDLE) {
                VkDescriptorSetAllocateInfo dsai = {0};
                dsai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                dsai.descriptorPool     = g_desc_pool;
                dsai.descriptorSetCount = 1;
                dsai.pSetLayouts        = &prog->desc_layout;
                if (vkAllocateDescriptorSets(g_vk.device, &dsai, &e->dset) == VK_SUCCESS) {
                    VkDescriptorImageInfo dii[4] = {
                        { g_default_sampler, e->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                        { g_default_sampler, g_default_view, VK_IMAGE_LAYOUT_GENERAL },
                        { g_default_sampler, g_default_view, VK_IMAGE_LAYOUT_GENERAL },
                        { g_default_sampler, g_default_view, VK_IMAGE_LAYOUT_GENERAL },
                    };
                    update_dset_6(e->dset, ubo_len, ssbo_len, dii);
                }
            }
            if (e->dset != VK_NULL_HANDLE) {
                vkCmdBindDescriptorSets(vk, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                        prog->pipe_layout, 0, 1, &e->dset, 2, dyn_offs);
                return;
            }
        }
    }

    if (g_default_dset == VK_NULL_HANDLE) {
        VkDescriptorSetAllocateInfo dsai = {0};
        dsai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dsai.descriptorPool     = g_desc_pool;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts        = &prog->desc_layout;
        if (vkAllocateDescriptorSets(g_vk.device, &dsai, &g_default_dset) == VK_SUCCESS) {
            VkDescriptorImageInfo dii[4] = {
                { g_default_sampler, g_default_view, VK_IMAGE_LAYOUT_GENERAL },
                { g_default_sampler, g_default_view, VK_IMAGE_LAYOUT_GENERAL },
                { g_default_sampler, g_default_view, VK_IMAGE_LAYOUT_GENERAL },
                { g_default_sampler, g_default_view, VK_IMAGE_LAYOUT_GENERAL },
            };
            update_dset_6(g_default_dset, ubo_len, ssbo_len, dii);
        }
    }
    if (g_default_dset != VK_NULL_HANDLE) {
        vkCmdBindDescriptorSets(vk, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                prog->pipe_layout, 0, 1, &g_default_dset, 2, dyn_offs);
    }
}

static void *nvn_addr_to_host(uint64_t addr) {
    if (!addr) return NULL;
    /* nvn_obj_memory_pool_get_buffer_address returns host pointers directly */
    return (void *)(uintptr_t)addr;
}

static uint32_t ring_upload(const void *src, uint32_t size, uint32_t align) {
    if (!g_ring_ptr || size == 0 || size > REPLAY_RING_SIZE) return UINT32_MAX;
    uint32_t off = (g_ring_head + align - 1u) & ~(align - 1u);
    if (off + size > REPLAY_RING_SIZE) {
        off = 0;
        g_ring_gen++;
    }
    if (src) memcpy(g_ring_ptr + off, src, size);
    else     memset(g_ring_ptr + off, 0, size);
    g_ring_head = off + size;
    return off;
}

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
    LDF(vkCmdCopyBufferToImage)
    LDF(vkCmdCopyImageToBuffer)
    LDF(vkCmdBlitImage)
    LDF(vkCmdFillBuffer)
    LDF(vkCreateFence)
    LDF(vkDestroyFence)
    LDF(vkWaitForFences)
    LDF(vkResetFences)
    LDF(vkCreateBuffer)
    LDF(vkDestroyBuffer)
    LDF(vkGetBufferMemoryRequirements)
    LDF(vkAllocateMemory)
    LDF(vkFreeMemory)
    LDF(vkBindBufferMemory)
    LDF(vkMapMemory)
    LDF(vkCreateImage)
    LDF(vkDestroyImage)
    LDF(vkGetImageMemoryRequirements)
    LDF(vkBindImageMemory)
    LDF(vkCreateImageView)
    LDF(vkDestroyImageView)
    LDF(vkCreateFramebuffer)
    LDF(vkDestroyFramebuffer)
    LDF(vkCreateSampler)
    LDF(vkDestroySampler)
    LDF(vkCreateDescriptorPool)
    LDF(vkDestroyDescriptorPool)
    LDF(vkAllocateDescriptorSets)
    LDF(vkUpdateDescriptorSets)
    LDF(vkCmdBindDescriptorSets)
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

    /* M6: 16 MB persistently-mapped ring buffer for vertex & index uploads */
    {
        VkBufferCreateInfo bci = {0};
        bci.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size        = REPLAY_RING_SIZE;
        bci.usage       = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                          VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                          VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                          VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(g_vk.device, &bci, NULL, &g_ring_buf) == VK_SUCCESS) {
            VkMemoryRequirements req;
            vkGetBufferMemoryRequirements(g_vk.device, g_ring_buf, &req);
            uint32_t mt = nvn_vk_find_memory_type(
                req.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
            if (mt == UINT32_MAX) {
                mt = nvn_vk_find_memory_type(
                    req.memoryTypeBits,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            }
            if (mt != UINT32_MAX) {
                VkMemoryAllocateInfo mai = {0};
                mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
                mai.allocationSize  = req.size;
                mai.memoryTypeIndex = mt;
                if (vkAllocateMemory(g_vk.device, &mai, NULL, &g_ring_mem) == VK_SUCCESS &&
                    vkBindBufferMemory(g_vk.device, g_ring_buf, g_ring_mem, 0) == VK_SUCCESS) {
                    vkMapMemory(g_vk.device, g_ring_mem, 0, REPLAY_RING_SIZE, 0, (void **)&g_ring_ptr);
                    g_ring_head = 0;
                    fprintf(stderr, "nvn_replay: M6 16MB vertex/index ring buffer ready\n");
                }
            }
        }
    }

    /* M7: Default linear sampler, 1x1 fallback texture, and descriptor pool */
    {
        VkSamplerCreateInfo sci = {0};
        sci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sci.magFilter    = VK_FILTER_LINEAR;
        sci.minFilter    = VK_FILTER_LINEAR;
        sci.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        vkCreateSampler(g_vk.device, &sci, NULL, &g_default_sampler);

        VkImageCreateInfo ici = {0};
        ici.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType     = VK_IMAGE_TYPE_2D;
        ici.format        = VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent.width  = 1;
        ici.extent.height = 1;
        ici.extent.depth  = 1;
        ici.mipLevels     = 1;
        ici.arrayLayers   = 1;
        ici.samples       = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling        = VK_IMAGE_TILING_OPTIMAL;
        ici.usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(g_vk.device, &ici, NULL, &g_default_image) == VK_SUCCESS) {
            VkMemoryRequirements req;
            vkGetImageMemoryRequirements(g_vk.device, g_default_image, &req);
            uint32_t mt = nvn_vk_find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (mt == UINT32_MAX) mt = nvn_vk_find_memory_type(req.memoryTypeBits, 0);
            if (mt != UINT32_MAX) {
                VkMemoryAllocateInfo mai = {0};
                mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
                mai.allocationSize  = req.size;
                mai.memoryTypeIndex = mt;
                if (vkAllocateMemory(g_vk.device, &mai, NULL, &g_default_img_mem) == VK_SUCCESS &&
                    vkBindImageMemory(g_vk.device, g_default_image, g_default_img_mem, 0) == VK_SUCCESS) {
                    VkImageViewCreateInfo ivci = {0};
                    ivci.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                    ivci.image                           = g_default_image;
                    ivci.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
                    ivci.format                          = VK_FORMAT_R8G8B8A8_UNORM;
                    ivci.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
                    ivci.subresourceRange.levelCount     = 1;
                    ivci.subresourceRange.layerCount     = 1;
                    vkCreateImageView(g_vk.device, &ivci, NULL, &g_default_view);
                }
            }
        }

        VkDescriptorPoolSize sizes[3] = {
            { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 16384 },
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 65536 },
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 16384 },
        };
        VkDescriptorPoolCreateInfo dpci = {0};
        dpci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpci.flags         = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        dpci.maxSets       = 16384;
        dpci.poolSizeCount = 3;
        dpci.pPoolSizes    = sizes;
        if (vkCreateDescriptorPool(g_vk.device, &dpci, NULL, &g_desc_pool) == VK_SUCCESS) {
            fprintf(stderr, "nvn_replay: M7 descriptor pool + default sampler/texture ready\n");
        }
    }

    nvn_vk_shader_init();
    g_ready = 1;
    fprintf(stderr, "nvn_replay: initialised (M4 command replay + M6 vertex/index + M7 textures/descriptors)\n");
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
    M175OffscreenRT *active_rt; /* NULL = swapchain sc_images[0] */
    M175OffscreenRT *rp_rt;     /* RT currently open inside VkRenderPass */

    /* M6 Vertex buffers */
    uint64_t    vb_addr[8];
    uint64_t    vb_size[8];
    /* M9 Vertex attrib & stream state */
    int32_t     vattrib_count;
    uint32_t    vattribs[16];
    int32_t     vstream_count;
    uint64_t    vstreams[8];

    /* M7/M12 Uniform buffers (16 banks: s3..s18) & Texture handles */
    uint64_t    ub_addr[M12_UBO_BANKS];
    uint64_t    ub_size[M12_UBO_BANKS];
    uint64_t    fs_ub_addr[M12_UBO_BANKS];
    uint64_t    fs_ub_size[M12_UBO_BANKS];
    uint64_t    ssbo_addr[4];
    uint64_t    ssbo_size[4];
    /* M16.5 Per-draw NVN Blend & Color state */
    uint8_t     blend_state[8];
    uint8_t     color_state[4];
    uint64_t    tex_handle[8];
} ReplayState;

static void flush_dynamic_state(ReplayState *rs) {
    VkViewport vp = rs->viewport;
    VkRect2D sc = rs->scissor;

    if (rs->rp_rt != NULL) {
        /* M17.5: Offscreen RTT has exact guest dimensions — honor guest viewport directly */
        float tw = (float)rs->rp_rt->w;
        float th = (float)rs->rp_rt->h;
        if (vp.width <= 0.0f || vp.height <= 0.0f) {
            vp.x = 0.0f; vp.y = 0.0f; vp.width = tw; vp.height = th;
            vp.minDepth = 0.0f; vp.maxDepth = 1.0f;
        }
        vkCmdSetViewport(rs->vk, 0, 1, &vp);
        rs->has_viewport = 0;

        if (sc.extent.width == 0 || sc.extent.height == 0) {
            sc.offset.x = 0; sc.offset.y = 0;
            sc.extent.width = rs->rp_rt->w; sc.extent.height = rs->rp_rt->h;
        } else {
            if (sc.offset.x < 0) sc.offset.x = 0;
            if (sc.offset.y < 0) sc.offset.y = 0;
            if ((uint32_t)sc.offset.x + sc.extent.width > rs->rp_rt->w)
                sc.extent.width = (rs->rp_rt->w > (uint32_t)sc.offset.x) ? (rs->rp_rt->w - (uint32_t)sc.offset.x) : rs->rp_rt->w;
            if ((uint32_t)sc.offset.y + sc.extent.height > rs->rp_rt->h)
                sc.extent.height = (rs->rp_rt->h > (uint32_t)sc.offset.y) ? (rs->rp_rt->h - (uint32_t)sc.offset.y) : rs->rp_rt->h;
        }
        vkCmdSetScissor(rs->vk, 0, 1, &sc);
        rs->has_scissor = 0;
        return;
    }

    /* Swapchain (1280x720) viewport & scissor */
    if (vp.width <= 0.0f || vp.height <= 0.0f ||
        (vp.width == 960.0f && vp.height == 540.0f) ||
        (vp.width == 1920.0f && vp.height == 1080.0f)) {
        vp.x = 0.0f; vp.y = 0.0f;
        vp.width  = (float)g_vk.sc_width;
        vp.height = (float)g_vk.sc_height;
        vp.minDepth = 0.0f; vp.maxDepth = 1.0f;
    } else if (vp.width > (float)g_vk.sc_width || vp.height > (float)g_vk.sc_height) {
        /* Scale 1920x1080 guest viewport to 1280x720 swapchain */
        vp.x = vp.x * (float)g_vk.sc_width / 1920.0f;
        vp.y = vp.y * (float)g_vk.sc_height / 1080.0f;
        vp.width  = vp.width  * (float)g_vk.sc_width / 1920.0f;
        vp.height = vp.height * (float)g_vk.sc_height / 1080.0f;
    }
    vkCmdSetViewport(rs->vk, 0, 1, &vp);
    rs->has_viewport = 0;

    if (sc.extent.width == 0 || sc.extent.height == 0 ||
        (sc.extent.width == 960 && sc.extent.height == 540) ||
        sc.extent.width > g_vk.sc_width || sc.extent.height > g_vk.sc_height) {
        sc.offset.x = 0; sc.offset.y = 0;
        sc.extent.width  = g_vk.sc_width;
        sc.extent.height = g_vk.sc_height;
    }
    vkCmdSetScissor(rs->vk, 0, 1, &sc);
    rs->has_scissor = 0;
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

static void end_render_pass_if_needed(ReplayState *rs);

static void begin_render_pass_if_needed(ReplayState *rs) {
    if (rs->in_render_pass) {
        if (rs->rp_rt == rs->active_rt) return;
        end_render_pass_if_needed(rs);
    }

    VkRenderPass rp = nvn_vk_get_default_render_pass();
    if (rp == VK_NULL_HANDLE) return;

    if (rs->active_rt != NULL) {
        M175OffscreenRT *rtt = rs->active_rt;
        if (!rtt->ever_cleared || rtt->last_drawn_frame != g_presented_frames) {
            rtt->ever_cleared = 1;
            rtt->last_drawn_frame = g_presented_frames;
            image_barrier(rs->vk, rtt->image,
                rtt->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkClearColorValue cv = {{ 0.0f, 0.0f, 0.0f, 0.0f }};
            VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            vkCmdClearColorImage(rs->vk, rtt->image,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &range);
            rtt->layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        }
        image_barrier(rs->vk, rtt->image,
            rtt->layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        rtt->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkRenderPassBeginInfo rpbi = {0};
        rpbi.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass               = rp;
        rpbi.framebuffer              = rtt->fb;
        rpbi.renderArea.offset.x      = 0;
        rpbi.renderArea.offset.y      = 0;
        rpbi.renderArea.extent.width  = rtt->w;
        rpbi.renderArea.extent.height = rtt->h;
        vkCmdBeginRenderPass(rs->vk, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        rs->in_render_pass = 1;
        rs->rp_rt = rtt;
        if (rtt->w >= 960 && rtt->h >= 540) g_last_presentable_rt = rtt;
        return;
    }

    /* M10.1: always render swapchain target to sc_images[0]; nvn_vk_present copies to other swapchain images */
    rs->sc_img_idx = 0;

    if (g_need_frame_clear && g_vk.sc_count > 0) {
        /* M14: Clear sc_images[0] exactly once before the very first draw of each frame */
        g_need_frame_clear = 0;
        image_barrier(rs->vk, g_vk.sc_images[0],
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkClearColorValue cv = {{ 0.0f, 0.0f, 0.0f, 1.0f }};
        VkImageSubresourceRange range = {0};
        range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        range.levelCount = 1;
        range.layerCount = 1;
        vkCmdClearColorImage(rs->vk, g_vk.sc_images[0],
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &range);
        image_barrier(rs->vk, g_vk.sc_images[0],
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    } else {
        /* Transition swapchain image from GENERAL to COLOR_ATTACHMENT_OPTIMAL */
        image_barrier(rs->vk, g_vk.sc_images[rs->sc_img_idx],
            VK_IMAGE_LAYOUT_GENERAL,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    }

    VkFramebuffer fb = nvn_vk_get_swapchain_framebuffer(rs->sc_img_idx);
    if (fb == VK_NULL_HANDLE) return;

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
    rs->rp_rt = NULL;
}

static void end_render_pass_if_needed(ReplayState *rs) {
    if (!rs->in_render_pass) return;
    vkCmdEndRenderPass(rs->vk);
    rs->in_render_pass = 0;

    if (rs->rp_rt != NULL) {
        /* Transition offscreen RTT to SHADER_READ_ONLY_OPTIMAL so subsequent draws can sample it */
        image_barrier(rs->vk, rs->rp_rt->image,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        rs->rp_rt->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        rs->rp_rt = NULL;
        return;
    }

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
            /* NVN SetViewports takes const float *viewports (4 floats per viewport) */
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 8 + 16)) {
                const float *vf = (const float *)((const uint8_t *)payload + 8);
                rs->viewport.x        = vf[0];
                rs->viewport.y        = vf[1];
                rs->viewport.width    = vf[2];
                rs->viewport.height   = vf[3];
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
        case NVN_OP_BIND_BLEND_STATE: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + sizeof(NvnCmdScalarUint64))) {
                const NvnCmdScalarUint64 *s = (const NvnCmdScalarUint64 *)payload;
                memcpy(rs->blend_state, &s->value, 8);
            }
            break;
        }
        case NVN_OP_BIND_COLOR_STATE: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + sizeof(NvnCmdScalarUint64))) {
                const NvnCmdScalarUint64 *s = (const NvnCmdScalarUint64 *)payload;
                uint32_t v = (uint32_t)s->value;
                memcpy(rs->color_state, &v, 4);
            }
            break;
        }

        /* -- Render targets -- */
        case NVN_OP_SET_RENDER_TARGETS: {
            const NvnCmdRenderTargets *rt = (const NvnCmdRenderTargets *)payload;
            end_render_pass_if_needed(rs);
            rs->num_colors   = rt->num_colors;
            rs->depth_target = rt->depth_target;
            for (int i = 0; i < 8; i++)
                rs->color_target[i] = rt->color_targets[i];

            rs->active_rt = NULL;
            if (rt->num_colors > 0 && rt->color_targets[0] != 0) {
                const void *col0 = (const void *)(uintptr_t)rt->color_targets[0];
                int32_t rw   = (int32_t)nvn_obj_texture_get_width(col0);
                int32_t rh   = (int32_t)nvn_obj_texture_get_height(col0);
                int32_t rfmt = (int32_t)nvn_obj_texture_get_format(col0);
                int is_main_rt = nvn_obj_is_window_texture(col0) ||
                                 (rw == (int32_t)g_vk.sc_width && rh == (int32_t)g_vk.sc_height) ||
                                 (rw == 1920 && rh == 1080) ||
                                 (rw == 960  && rh == 540);
                if (diag_vis_enabled() && (g_presented_frames == 192 || g_presented_frames == 550 || g_presented_frames == 720)) {
                    fprintf(stderr, "[DIAG RT F%d] num=%d col0=0x%llx(p=0x%llx+0x%llx %dx%d fmt=%d main=%d) depth=0x%llx\n",
                            g_presented_frames, rt->num_colors,
                            (unsigned long long)rt->color_targets[0],
                            (unsigned long long)nvn_obj_texture_get_pool(col0),
                            (unsigned long long)nvn_obj_texture_get_memory_offset(col0),
                            rw, rh, rfmt, is_main_rt,
                            (unsigned long long)rt->depth_target);
                }
                if (is_main_rt) {
                    rs->active_rt = NULL;
                    rs->sc_img_idx = 0;
                } else if (rw > 0 && rh > 0) {
                    rs->active_rt = get_or_create_offscreen_rt(rt->color_targets[0], (uint32_t)rw, (uint32_t)rh);
                }
            }
            break;
        }

        /* -- Clears -- */
        case NVN_OP_CLEAR_COLOR: {
            const NvnCmdClearColor *cc = (const NvnCmdClearColor *)payload;
            if (diag_vis_match()) {
                fprintf(stderr, "[DIAG CLEAR F%d] idx=%d rt=%p(%ux%u) rgba=(%.2f,%.2f,%.2f,%.2f)\n",
                        g_presented_frames, cc->index, (void *)rs->active_rt,
                        rs->active_rt ? rs->active_rt->w : g_vk.sc_width,
                        rs->active_rt ? rs->active_rt->h : g_vk.sc_height,
                        cc->color[0], cc->color[1], cc->color[2], cc->color[3]);
            }
            if (rs->active_rt != NULL && cc->index == 0) {
                M175OffscreenRT *rtt = rs->active_rt;
                end_render_pass_if_needed(rs);
                image_barrier(rs->vk, rtt->image,
                    rtt->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
                    VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkClearColorValue cv;
                cv.float32[0] = cc->color[0];
                cv.float32[1] = cc->color[1];
                cv.float32[2] = cc->color[2];
                cv.float32[3] = cc->color[3];
                VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                vkCmdClearColorImage(rs->vk, rtt->image,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &range);
                image_barrier(rs->vk, rtt->image,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                rtt->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                rtt->ever_cleared = 1;
            }
            break;
        }
        case NVN_OP_CLEAR_DEPTH_STENCIL: {
            /* Depth attachment not wired to swapchain — no-op for M4 */
            break;
        }
        case NVN_OP_CLEAR_BUFFER: {
            extern uint8_t *g_guest_base;
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 32)) {
                const uint64_t *p  = (const uint64_t *)payload;
                uint64_t buf   = p[0];
                uint64_t offset = p[1];
                uint64_t size   = p[2];
                uint32_t value  = (uint32_t)p[3];
                if (buf && size > 0 && size <= (64ULL << 20)) {
                    uint8_t *base = (buf < 0x1400000000ULL && g_guest_base)
                        ? (g_guest_base + buf) : (uint8_t *)(uintptr_t)buf;
                    uint32_t *dst = (uint32_t *)(base + offset);
                    for (uint64_t i = 0; i < size / 4; i++) dst[i] = value;
                }
            }
            break;
        }

        /* -- Copies (host-side for M4 since buffers are host-visible) -- */
        case NVN_OP_COPY_BUFFER_TO_BUFFER: {
            extern uint8_t *g_guest_base;
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 40)) {
                const uint64_t *p = (const uint64_t *)payload;
                uint64_t src = p[0], dst = p[1], src_off = p[2], dst_off = p[3], size = p[4];
                if (src && dst && size > 0 && size <= (64ULL << 20)) {
                    uint8_t *sbase = (src < 0x1400000000ULL && g_guest_base)
                        ? (g_guest_base + src) : (uint8_t *)(uintptr_t)src;
                    uint8_t *dbase = (dst < 0x1400000000ULL && g_guest_base)
                        ? (g_guest_base + dst) : (uint8_t *)(uintptr_t)dst;
                    memcpy(dbase + dst_off, sbase + src_off, (size_t)size);
                }
            }
            break;
        }
        case NVN_OP_COPY_TEXTURE_TO_TEXTURE: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 16)) {
                extern uint8_t *g_guest_base;
                const uint64_t *p = (const uint64_t *)payload;
                uint64_t src_raw = p[0], dst_raw = p[1];
                uint64_t src_ptr = (src_raw && src_raw < 0x1400000000ULL && g_guest_base)
                    ? (uint64_t)(uintptr_t)(g_guest_base + src_raw) : src_raw;
                uint64_t dst_ptr = (dst_raw && dst_raw < 0x1400000000ULL && g_guest_base)
                    ? (uint64_t)(uintptr_t)(g_guest_base + dst_raw) : dst_raw;
                M175OffscreenRT *src_rt = find_offscreen_rt(src_ptr);
                if (src_rt) {
                    end_render_pass_if_needed(rs);
                    int dst_is_win = nvn_obj_is_window_texture((const void *)(uintptr_t)dst_ptr);
                    M175OffscreenRT *dst_rt = dst_is_win ? NULL : find_offscreen_rt(dst_ptr);
                    if (!dst_is_win && !dst_rt) {
                        int32_t dw = (int32_t)nvn_obj_texture_get_width((const void *)(uintptr_t)dst_ptr);
                        int32_t dh = (int32_t)nvn_obj_texture_get_height((const void *)(uintptr_t)dst_ptr);
                        int32_t dfmt = (int32_t)nvn_obj_texture_get_format((const void *)(uintptr_t)dst_ptr);
                        if (dw == (int32_t)g_vk.sc_width && dh == (int32_t)g_vk.sc_height && dfmt == 56) {
                            dst_is_win = 1;
                        } else if (dw > 0 && dh > 0) {
                            dst_rt = get_or_create_offscreen_rt(dst_ptr, (uint32_t)dw, (uint32_t)dh);
                        }
                    }
                    VkImage dst_img = dst_is_win ? (g_vk.sc_count > 0 ? g_vk.sc_images[0] : VK_NULL_HANDLE)
                                                 : (dst_rt ? dst_rt->image : VK_NULL_HANDLE);
                    uint32_t dst_w = dst_is_win ? g_vk.sc_width  : (dst_rt ? dst_rt->w : 0);
                    uint32_t dst_h = dst_is_win ? g_vk.sc_height : (dst_rt ? dst_rt->h : 0);
                    if (dst_img != VK_NULL_HANDLE && dst_w > 0 && dst_h > 0) {
                        image_barrier(rs->vk, src_rt->image, src_rt->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT);
                        VkImageLayout dst_old = dst_is_win
                            ? (g_need_frame_clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL)
                            : dst_rt->layout;
                        image_barrier(rs->vk, dst_img, dst_old, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            0, VK_ACCESS_TRANSFER_WRITE_BIT,
                            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                        VkImageBlit blit = {0};
                        blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                        blit.srcSubresource.layerCount = 1;
                        blit.srcOffsets[1].x = (int32_t)src_rt->w;
                        blit.srcOffsets[1].y = (int32_t)src_rt->h;
                        blit.srcOffsets[1].z = 1;
                        blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                        blit.dstSubresource.layerCount = 1;
                        blit.dstOffsets[1].x = (int32_t)dst_w;
                        blit.dstOffsets[1].y = (int32_t)dst_h;
                        blit.dstOffsets[1].z = 1;
                        vkCmdBlitImage(rs->vk,
                            src_rt->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            dst_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            1, &blit, VK_FILTER_LINEAR);
                        image_barrier(rs->vk, src_rt->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                        src_rt->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                        if (dst_is_win) {
                            image_barrier(rs->vk, dst_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                            g_need_frame_clear = 0;
                            rs->sc_img_idx = 0;
                            g_replay_drew_any = 1;
                        } else {
                            image_barrier(rs->vk, dst_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                            dst_rt->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                            dst_rt->ever_cleared = 1;
                            dst_rt->last_drawn_frame = g_presented_frames;
                            dst_rt->last_seq = ++g_rtt_seq;
                        }
                    }
                }
            }
            break;
        }
        case NVN_OP_UPDATE_UNIFORM_BUFFER: {
            extern uint8_t *g_guest_base;
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 20)) {
                const uint8_t *p = (const uint8_t *)payload;
                uint64_t buf;    memcpy(&buf,    p,      8);
                uint64_t offset; memcpy(&offset, p + 8,  8);
                uint32_t sz;     memcpy(&sz,     p + 16, 4);
                const void *data = p + 20;
                if (buf && sz > 0 && sz <= 65536) {
                    uint8_t *base = (buf < 0x1400000000ULL && g_guest_base)
                        ? (g_guest_base + buf) : (uint8_t *)(uintptr_t)buf;
                    memcpy(base + offset, data, sz);
                }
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
        case NVN_OP_BIND_VERTEX_ATTRIB_STATE: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 4)) {
                int32_t cnt = 0;
                memcpy(&cnt, payload, 4);
                if (cnt > 16) cnt = 16;
                if (cnt > 0 && hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 4 + cnt * 4)) {
                    rs->vattrib_count = cnt;
                    memcpy(rs->vattribs, payload + 4, (size_t)cnt * 4);
                    static int s_va_log = 0;
                    if (s_va_log < 3) {
                        uint32_t a0 = rs->vattribs[0];
                        fprintf(stderr, "nvn_replay: M9.2 BindVertexAttribState count=%d a0=(fmt=%u off=%u strm=%u)\n",
                                cnt, a0 & 0xffu, (a0 >> 8) & 0xffffu, (a0 >> 24) & 0xffu);
                        s_va_log++;
                    }
                }
            }
            break;
        }
        case NVN_OP_BIND_VERTEX_STREAM_STATE: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 4)) {
                int32_t cnt = 0;
                memcpy(&cnt, payload, 4);
                if (cnt > 8) cnt = 8;
                if (cnt > 0 && hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 4 + cnt * 8)) {
                    rs->vstream_count = cnt;
                    memcpy(rs->vstreams, payload + 4, (size_t)cnt * 8);
                    static int s_vs_log = 0;
                    if (s_vs_log < 3) {
                        uint32_t stride0 = (uint32_t)(rs->vstreams[0] & 0xffffffffu);
                        uint32_t div0    = (uint32_t)(rs->vstreams[0] >> 32);
                        fprintf(stderr, "nvn_replay: M9.2 BindVertexStreamState count=%d s0=(stride=%u div=%u)\n",
                                cnt, stride0, div0);
                        s_vs_log++;
                    }
                }
            }
            break;
        }
        case NVN_OP_BIND_VERTEX_BUFFER: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + sizeof(NvnCmdBindBuffer))) {
                const NvnCmdBindBuffer *bb = (const NvnCmdBindBuffer *)payload;
                if (bb->index >= 0 && bb->index < 8) {
                    rs->vb_addr[bb->index] = bb->buffer;
                    rs->vb_size[bb->index] = bb->size;
                }
            }
            break;
        }
        case NVN_OP_BIND_VERTEX_BUFFERS: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 8)) {
                int32_t first = 0, count = 0;
                memcpy(&first, payload, 4);
                memcpy(&count, payload + 4, 4);
                const uint64_t *ranges = (const uint64_t *)(payload + 8);
                for (int32_t i = 0; i < count && (first + i) < 8; i++) {
                    if (first + i >= 0) {
                        rs->vb_addr[first + i] = ranges[i * 2];
                        rs->vb_size[first + i] = ranges[i * 2 + 1];
                    }
                }
            }
            break;
        }
        case NVN_OP_BIND_STORAGE_BUFFER: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + sizeof(NvnCmdBindStageBuffer))) {
                const NvnCmdBindStageBuffer *bb = (const NvnCmdBindStageBuffer *)payload;
                if (bb->index >= 0 && bb->index < 4) {
                    rs->ssbo_addr[bb->index] = bb->buffer;
                    rs->ssbo_size[bb->index] = bb->size;
                }
            }
            break;
        }
        case NVN_OP_BIND_STORAGE_BUFFERS: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 12)) {
                int32_t first = 0, count = 0;
                memcpy(&first, payload + 4, 4);
                memcpy(&count, payload + 8, 4);
                const uint64_t *ranges = (const uint64_t *)(payload + 12);
                for (int32_t i = 0; i < count && (first + i) < 4; i++) {
                    if (first + i >= 0) {
                        rs->ssbo_addr[first + i] = ranges[i * 2];
                        rs->ssbo_size[first + i] = ranges[i * 2 + 1];
                    }
                }
            }
            break;
        }
        case NVN_OP_BIND_UNIFORM_BUFFER: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + sizeof(NvnCmdBindStageBuffer))) {
                const NvnCmdBindStageBuffer *bb = (const NvnCmdBindStageBuffer *)payload;
                if (bb->index >= 0 && bb->index < (int32_t)M12_UBO_BANKS) {
                    if (bb->stage == 0) {
                        rs->ub_addr[bb->index] = bb->buffer;
                        rs->ub_size[bb->index] = bb->size;
                    } else {
                        rs->fs_ub_addr[bb->index] = bb->buffer;
                        rs->fs_ub_size[bb->index] = bb->size;
                    }
                    static int s_ubo_log = 0;
                    if (s_ubo_log < 3 && bb->buffer) {
                        fprintf(stderr, "nvn_replay: M10.4 BindUniformBuffer stage=%u idx=%d addr=0x%llx size=%llu\n",
                                bb->stage, bb->index, (unsigned long long)bb->buffer, (unsigned long long)bb->size);
                        s_ubo_log++;
                    }
                }
            }
            break;
        }
        case NVN_OP_BIND_UNIFORM_BUFFERS: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 12)) {
                uint32_t stage = 0;
                int32_t first = 0, count = 0;
                memcpy(&stage, payload, 4);
                memcpy(&first, payload + 4, 4);
                memcpy(&count, payload + 8, 4);
                const uint64_t *ranges = (const uint64_t *)(payload + 12);
                for (int32_t i = 0; i < count && (first + i) < (int32_t)M12_UBO_BANKS; i++) {
                    if (first + i >= 0) {
                        if (stage == 0) {
                            rs->ub_addr[first + i] = ranges[i * 2];
                            rs->ub_size[first + i] = ranges[i * 2 + 1];
                        } else {
                            rs->fs_ub_addr[first + i] = ranges[i * 2];
                            rs->fs_ub_size[first + i] = ranges[i * 2 + 1];
                        }
                    }
                }
            }
            break;
        }
        case NVN_OP_BIND_TEXTURE:
        case NVN_OP_BIND_SEPARATE_TEXTURE: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 16)) {
                int32_t idx = 0;
                uint64_t handle = 0;
                memcpy(&idx, payload + 4, 4);
                memcpy(&handle, payload + 8, 8);
                if (idx >= 0 && idx < 8) {
                    rs->tex_handle[idx] = handle;
                    if (handle) {
                        int32_t tid = (int32_t)(handle & 0xfffffu);
                        void *tptr = nvn_obj_get_texture_ptr_by_id(tid);
                        M8TexEntry *_ex = m8_find_tex(tid);
                        int need_up = (!_ex) || m8_tex_is_stale(_ex, tid) || (_ex->w >= 4096 && _ex->h >= 4096 && (g_presented_frames - _ex->last_upload_frame) >= 2);
                        if (!(tptr && find_offscreen_rt((uint64_t)(uintptr_t)tptr)) && need_up) {
                            end_render_pass_if_needed(rs);
                            m8_upload_tex(rs->vk, tid);
                        }
                    }
                }
            }
            break;
        }
        case NVN_OP_BIND_TEXTURES: {
            if (hdr->size >= (uint16_t)(sizeof(NvnCmdHeader) + 12)) {
                int32_t first = 0, count = 0;
                memcpy(&first, payload + 4, 4);
                memcpy(&count, payload + 8, 4);
                const uint64_t *handles = (const uint64_t *)((const uint8_t *)payload + 12);
                for (int32_t i = 0; i < count && (first + i) < 8; i++) {
                    if (first + i >= 0) {
                        uint64_t handle = handles[i];
                        rs->tex_handle[first + i] = handle;
                        if (handle) {
                            int32_t tid = (int32_t)(handle & 0xfffffu);
                            void *tptr = nvn_obj_get_texture_ptr_by_id(tid);
                            M8TexEntry *_ex = m8_find_tex(tid);
                            int need_up = (!_ex) || m8_tex_is_stale(_ex, tid) || (_ex->w >= 4096 && _ex->h >= 4096 && (g_presented_frames - _ex->last_upload_frame) >= 2);
                            if (!(tptr && find_offscreen_rt((uint64_t)(uintptr_t)tptr)) && need_up) {
                                end_render_pass_if_needed(rs);
                                m8_upload_tex(rs->vk, tid);
                            }
                        }
                    }
                }
            }
            break;
        }

        /* -- Draw calls (Milestone M5: real pipeline binding and draw dispatch) -- */
        case NVN_OP_DRAW_ARRAYS: {
            /* M17.5: Skip depth-only passes (shadow maps / Z prepass) */
            if (rs->num_colors == 0 || rs->color_target[0] == 0) break;
            const NvnCmdDrawArrays *da = (const NvnCmdDrawArrays *)payload;
            /* M17.5: Skip fullscreen post-process copy/resolve triangles (cnt=3, prog=3252/3254)
               on main swapchain pass because 960x540 & 1920x1080 already drew directly to sc_images[0] */
            if (rs->active_rt == NULL && da->count == 3 && rs->vb_addr[0] == 0) {
                break;
            }
            if (rs->active_rt == NULL &&
                ((rs->viewport.width == rs->viewport.height && rs->viewport.width >= 512.0f) ||
                 (rs->viewport.width > 0.0f && rs->viewport.width <= 256.0f &&
                  rs->viewport.height > 0.0f && rs->viewport.height <= 256.0f))) {
                break;
            }
            NvnVkProgram *prog = nvn_vk_program_get(rs->bound_program);
            if (g_uititle_active && g_uititle_saw_movie_bg && !rs->active_rt && prog && prog->id == 3252 &&
                g_movie_ready && g_movie_img != VK_NULL_HANDLE && g_vk.sc_count > 0) {
                const char *mp = nn_movie_get_path();
                if (mp && strstr(mp, "op_MIX_ALL") != NULL) {
                    end_render_pass_if_needed(rs);
                    VkImageLayout sc_old = g_need_frame_clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
                    image_barrier(rs->vk, g_vk.sc_images[0], sc_old, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        0, VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                    VkImageBlit blit = {0};
                    blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    blit.srcSubresource.layerCount = 1;
                    blit.srcOffsets[1].x = (int32_t)M23_MOVIE_W;
                    blit.srcOffsets[1].y = (int32_t)M23_MOVIE_H;
                    blit.srcOffsets[1].z = 1;
                    blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    blit.dstSubresource.layerCount = 1;
                    blit.dstOffsets[1].x = (int32_t)g_vk.sc_width;
                    blit.dstOffsets[1].y = (int32_t)g_vk.sc_height;
                    blit.dstOffsets[1].z = 1;
                    vkCmdBlitImage(rs->vk, g_movie_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        g_vk.sc_images[0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
                    image_barrier(rs->vk, g_vk.sc_images[0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                    g_need_frame_clear = 0;
                    g_replay_drew_any = 1;
                    g_prof_draws++;
                    break;
                }
            }
            if (prog && prog->id == 4255) g_prog_4255 = prog;
            if (prog && prog->id == 4254 && g_prog_4255 != NULL && rs->ub_size[0] == 560u && rs->fs_ub_size[0] == 144u) {
                const float *f0c = (const float *)nvn_addr_to_host(rs->fs_ub_addr[0]);
                if (f0c && f0c[1] >= 0.80f && f0c[1] > f0c[2] + 0.35f && f0c[0] >= 0.45f) {
                    prog = g_prog_4255;
                }
            }
            if (prog) {
                if (g_uititle_active && !rs->active_rt && rs->tex_handle[0]) {
                    int32_t _utid = (int32_t)(rs->tex_handle[0] & 0xfffffu);
                    if (((prog->id == 4380 || prog->id == 4386) && _utid == 1869) ||
                        (prog->id == 30 && _utid == 2025)) {
                        g_uititle_saw_movie_bg = 1;
                    }
                }
                VkRenderPass rp = nvn_vk_get_default_render_pass();
                nvn_vk_set_active_vertex_layout(rs->vattrib_count, rs->vattribs, rs->vstream_count, rs->vstreams);
                if (rs->color_state[3] && rs->blend_state[7] && (rs->color_state[0] & 1)) {
                    nvn_vk_set_active_blend(1,
                        rs->blend_state[0], rs->blend_state[1], rs->blend_state[2],
                        rs->blend_state[3], rs->blend_state[4], rs->blend_state[5]);
                } else {
                    nvn_vk_set_active_blend(1, 5, 6, 2, 1, 1, 1);
                }
                VkPipeline pipe = nvn_vk_program_get_pipeline(prog, rp, da->mode);
                if (pipe != VK_NULL_HANDLE) {
                    begin_render_pass_if_needed(rs);
                    vkCmdBindPipeline(rs->vk, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
                    bind_vertex_buffers_for_draw(rs->vk, rs->vb_addr, rs->vb_size);
                    bind_descriptors_for_draw(rs->vk, prog, rs->tex_handle,
                                              rs->ub_addr, rs->ub_size,
                                              rs->fs_ub_addr, rs->fs_ub_size,
                                              rs->ssbo_addr[0], rs->ssbo_size[0],
                                              rs->rp_rt);
                    flush_dynamic_state(rs);
                    if (rs->tex_handle[0]) {
                        int32_t _tid = (int32_t)(rs->tex_handle[0] & 0xfffffu);
                        void *_tp = nvn_obj_get_texture_ptr_by_id(_tid);
                        if (!(_tp && find_offscreen_rt((uint64_t)(uintptr_t)_tp))) {
                            M8TexEntry *_te = m8_find_tex(_tid);
                            if (_te && _te->is_empty_rt) break;
                        }
                    }
                    vkCmdDraw(rs->vk, (uint32_t)da->count, 1, (uint32_t)da->first, 0);
                    g_replay_drew_any = 1;
                    g_prof_draws++;
                    if (diag_vis_match()) {
                        const float *dfu = (const float *)nvn_addr_to_host(rs->fs_ub_addr[0]);
                        fprintf(stderr, "  [DIAG DA F%d] prog=%u cnt=%d rt=%p(%ux%u) tex0=0x%llx tex1=0x%llx vp=(%.0f,%.0f,%.0f,%.0f) usz=%llu fs0=(%.2f,%.2f,%.2f,%.2f)\n",
                                g_presented_frames, prog->id, da->count, (void *)rs->rp_rt,
                                rs->rp_rt ? rs->rp_rt->w : g_vk.sc_width,
                                rs->rp_rt ? rs->rp_rt->h : g_vk.sc_height,
                                (unsigned long long)rs->tex_handle[0], (unsigned long long)rs->tex_handle[1],
                                rs->viewport.x, rs->viewport.y, rs->viewport.width, rs->viewport.height,
                                (unsigned long long)rs->ub_size[0],
                                dfu ? dfu[0] : 0.f, dfu ? dfu[1] : 0.f, dfu ? dfu[2] : 0.f, dfu ? dfu[3] : 0.f);
                    }
                    break;
                }
            }
            flush_dynamic_state(rs);
            break;
        }
        case NVN_OP_DRAW_ARRAYS_INSTANCED: {
            if (rs->num_colors == 0 || rs->color_target[0] == 0) break;
            if (rs->active_rt == NULL &&
                ((rs->viewport.width == rs->viewport.height && rs->viewport.width >= 512.0f) ||
                 (rs->viewport.width > 0.0f && rs->viewport.width <= 256.0f &&
                  rs->viewport.height > 0.0f && rs->viewport.height <= 256.0f))) {
                break;
            }
            const NvnCmdDrawArrays *da = (const NvnCmdDrawArrays *)payload;
            NvnVkProgram *prog = nvn_vk_program_get(rs->bound_program);
            if (g_uititle_active && g_uititle_saw_movie_bg && !rs->active_rt && prog && prog->id == 3252 &&
                g_movie_ready && g_movie_img != VK_NULL_HANDLE && g_vk.sc_count > 0) {
                const char *mp = nn_movie_get_path();
                if (mp && strstr(mp, "op_MIX_ALL") != NULL) {
                    end_render_pass_if_needed(rs);
                    VkImageLayout sc_old = g_need_frame_clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
                    image_barrier(rs->vk, g_vk.sc_images[0], sc_old, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        0, VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                    VkImageBlit blit = {0};
                    blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    blit.srcSubresource.layerCount = 1;
                    blit.srcOffsets[1].x = (int32_t)M23_MOVIE_W;
                    blit.srcOffsets[1].y = (int32_t)M23_MOVIE_H;
                    blit.srcOffsets[1].z = 1;
                    blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    blit.dstSubresource.layerCount = 1;
                    blit.dstOffsets[1].x = (int32_t)g_vk.sc_width;
                    blit.dstOffsets[1].y = (int32_t)g_vk.sc_height;
                    blit.dstOffsets[1].z = 1;
                    vkCmdBlitImage(rs->vk, g_movie_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        g_vk.sc_images[0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
                    image_barrier(rs->vk, g_vk.sc_images[0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                    g_need_frame_clear = 0;
                    g_replay_drew_any = 1;
                    g_prof_draws++;
                    break;
                }
            }
            if (prog && prog->id == 4255) g_prog_4255 = prog;
            if (prog && prog->id == 4254 && g_prog_4255 != NULL && rs->ub_size[0] == 560u && rs->fs_ub_size[0] == 144u) {
                const float *f0c = (const float *)nvn_addr_to_host(rs->fs_ub_addr[0]);
                if (f0c && f0c[1] >= 0.80f && f0c[1] > f0c[2] + 0.35f && f0c[0] >= 0.45f) {
                    prog = g_prog_4255;
                }
            }
            if (prog) {
                if (g_uititle_active && !rs->active_rt && rs->tex_handle[0]) {
                    int32_t _utid = (int32_t)(rs->tex_handle[0] & 0xfffffu);
                    if (((prog->id == 4380 || prog->id == 4386) && _utid == 1869) ||
                        (prog->id == 30 && _utid == 2025)) {
                        g_uititle_saw_movie_bg = 1;
                    }
                }
                VkRenderPass rp = nvn_vk_get_default_render_pass();
                nvn_vk_set_active_vertex_layout(rs->vattrib_count, rs->vattribs, rs->vstream_count, rs->vstreams);
                if (rs->color_state[3] && rs->blend_state[7] && (rs->color_state[0] & 1)) {
                    nvn_vk_set_active_blend(1,
                        rs->blend_state[0], rs->blend_state[1], rs->blend_state[2],
                        rs->blend_state[3], rs->blend_state[4], rs->blend_state[5]);
                } else {
                    nvn_vk_set_active_blend(1, 5, 6, 2, 1, 1, 1);
                }
                VkPipeline pipe = nvn_vk_program_get_pipeline(prog, rp, da->mode);
                if (pipe != VK_NULL_HANDLE) {
                    begin_render_pass_if_needed(rs);
                    vkCmdBindPipeline(rs->vk, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
                    bind_vertex_buffers_for_draw(rs->vk, rs->vb_addr, rs->vb_size);
                    bind_descriptors_for_draw(rs->vk, prog, rs->tex_handle,
                                              rs->ub_addr, rs->ub_size,
                                              rs->fs_ub_addr, rs->fs_ub_size,
                                              rs->ssbo_addr[0], rs->ssbo_size[0],
                                              rs->rp_rt);
                    flush_dynamic_state(rs);
                    if (getenv("DIAG_4255") && prog->id == 4255) {
                        static int s_d4255 = 0;
                        if (s_d4255 == 0 || (g_presented_frames >= 690 && s_d4255 < 12)) {
                            s_d4255++;
                            const float *f0 = (const float *)nvn_addr_to_host(rs->fs_ub_addr[0]);
                            const float *f1 = (const float *)nvn_addr_to_host(rs->fs_ub_addr[1]);
                            fprintf(stderr, "  [DIAG 4255 F%llu] sz=(%.1f,%.1f) fs0_sz=%llu fs1_sz=%llu blend=(%u,%u,%u,%u,%u,%u,en=%u) col=(%u,%u)\n",
                                    (unsigned long long)g_presented_frames,
                                    ((const float*)nvn_addr_to_host(rs->ub_addr[0]))[132],
                                    ((const float*)nvn_addr_to_host(rs->ub_addr[0]))[133],
                                    (unsigned long long)rs->fs_ub_size[0], (unsigned long long)rs->fs_ub_size[1],
                                    rs->blend_state[0], rs->blend_state[1], rs->blend_state[2],
                                    rs->blend_state[3], rs->blend_state[4], rs->blend_state[5], rs->blend_state[7],
                                    rs->color_state[0], rs->color_state[3]);
                            if (f0) fprintf(stderr, "  [DIAG 4255] fs0[0..7]: %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f\n",
                                            f0[0],f0[1],f0[2],f0[3], f0[4],f0[5],f0[6],f0[7]);
                            if (f1) {
                                for (int q = 0; q < 32; q += 4)
                                    fprintf(stderr, "  [DIAG 4255] fs1[%2d..%2d]: %.4f %.4f %.4f %.4f\n",
                                            q, q+3, f1[q], f1[q+1], f1[q+2], f1[q+3]);
                            }
                        }
                    }
                    vkCmdDraw(rs->vk, (uint32_t)da->count, (uint32_t)(da->instance_count > 0 ? da->instance_count : 1), (uint32_t)da->first, 0);
                    g_replay_drew_any = 1;
                    g_prof_draws++;
                    if (diag_vis_match()) {
                        const float *dfu = (const float *)nvn_addr_to_host(rs->fs_ub_addr[0]);
                        fprintf(stderr, "  [DIAG DAI F%d] prog=%u cnt=%d inst=%d rt=%p(%ux%u) tex0=0x%llx tex1=0x%llx usz=%llu fs0=(%.2f,%.2f,%.2f,%.2f)\n",
                                g_presented_frames, prog->id, da->count, da->instance_count, (void *)rs->rp_rt,
                                rs->rp_rt ? rs->rp_rt->w : g_vk.sc_width,
                                rs->rp_rt ? rs->rp_rt->h : g_vk.sc_height,
                                (unsigned long long)rs->tex_handle[0], (unsigned long long)rs->tex_handle[1],
                                (unsigned long long)rs->ub_size[0],
                                dfu ? dfu[0] : 0.f, dfu ? dfu[1] : 0.f, dfu ? dfu[2] : 0.f, dfu ? dfu[3] : 0.f);
                    }
                    break;
                }
            }
            flush_dynamic_state(rs);
            break;
        }
        case NVN_OP_DRAW_ELEMENTS:
        case NVN_OP_DRAW_ELEMENTS_BASE_VERTEX:
        case NVN_OP_DRAW_ELEMENTS_INSTANCED: {
            /* M17.5: Skip depth-only passes (shadow maps / Z prepass) */
            if (rs->num_colors == 0 || rs->color_target[0] == 0) break;
            if (rs->active_rt == NULL &&
                ((rs->viewport.width == rs->viewport.height && rs->viewport.width >= 512.0f) ||
                 (rs->viewport.width > 0.0f && rs->viewport.width <= 256.0f &&
                  rs->viewport.height > 0.0f && rs->viewport.height <= 256.0f))) {
                break;
            }
            const NvnCmdDrawElements *de = (const NvnCmdDrawElements *)payload;
            NvnVkProgram *prog = nvn_vk_program_get(rs->bound_program);
            if (g_uititle_active && g_uititle_saw_movie_bg && !rs->active_rt && prog && prog->id == 3252 &&
                g_movie_ready && g_movie_img != VK_NULL_HANDLE && g_vk.sc_count > 0) {
                const char *mp = nn_movie_get_path();
                if (mp && strstr(mp, "op_MIX_ALL") != NULL) {
                    end_render_pass_if_needed(rs);
                    VkImageLayout sc_old = g_need_frame_clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
                    image_barrier(rs->vk, g_vk.sc_images[0], sc_old, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        0, VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                    VkImageBlit blit = {0};
                    blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    blit.srcSubresource.layerCount = 1;
                    blit.srcOffsets[1].x = (int32_t)M23_MOVIE_W;
                    blit.srcOffsets[1].y = (int32_t)M23_MOVIE_H;
                    blit.srcOffsets[1].z = 1;
                    blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    blit.dstSubresource.layerCount = 1;
                    blit.dstOffsets[1].x = (int32_t)g_vk.sc_width;
                    blit.dstOffsets[1].y = (int32_t)g_vk.sc_height;
                    blit.dstOffsets[1].z = 1;
                    vkCmdBlitImage(rs->vk, g_movie_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        g_vk.sc_images[0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
                    image_barrier(rs->vk, g_vk.sc_images[0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                    g_need_frame_clear = 0;
                    g_replay_drew_any = 1;
                    g_prof_draws++;
                    break;
                }
            }
            if (prog && prog->id == 4255) g_prog_4255 = prog;
            if (prog && prog->id == 4254 && g_prog_4255 != NULL && rs->ub_size[0] == 560u && rs->fs_ub_size[0] == 144u) {
                const float *f0c = (const float *)nvn_addr_to_host(rs->fs_ub_addr[0]);
                if (f0c && f0c[1] >= 0.80f && f0c[1] > f0c[2] + 0.35f && f0c[0] >= 0.45f) {
                    prog = g_prog_4255;
                }
            }
            /* M17.5: Skip post-process resolve quads (prog=3063, prog=2) on main swapchain pass */
            if (prog && rs->active_rt == NULL && (prog->id == 3063 || (prog->id == 2 && de->count == 3))) {
                break;
            }
            /* M17.5: Guard against illegal self-feedback RTT draw (e.g. prog=991 sampling its own
               active offscreen RTT, which otherwise overwrites the RTT with g_default_view!) */
            if (rs->active_rt != NULL && rs->tex_handle[0]) {
                int32_t _ftid = (int32_t)(rs->tex_handle[0] & 0xfffffu);
                void *_ftp = nvn_obj_get_texture_ptr_by_id(_ftid);
                M175OffscreenRT *_frt = _ftp ? find_offscreen_rt((uint64_t)(uintptr_t)_ftp) : NULL;
                if (_frt == rs->active_rt) {
                    break;
                }
                /* Same-size RTT->RTT capture blur/copy (prog=993): blit cleanly so content is preserved */
                if (_frt && _frt != rs->active_rt && _frt->w == rs->active_rt->w && _frt->h == rs->active_rt->h &&
                    prog && (prog->id == 993 || prog->id == 991)) {
                    end_render_pass_if_needed(rs);
                    M175OffscreenRT *dst_rt = rs->active_rt;
                    image_barrier(rs->vk, _frt->image, _frt->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT);
                    image_barrier(rs->vk, dst_rt->image, dst_rt->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        0, VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                    VkImageBlit blit = {0};
                    blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    blit.srcSubresource.layerCount = 1;
                    blit.srcOffsets[1].x = (int32_t)_frt->w;
                    blit.srcOffsets[1].y = (int32_t)_frt->h;
                    blit.srcOffsets[1].z = 1;
                    blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    blit.dstSubresource.layerCount = 1;
                    blit.dstOffsets[1].x = (int32_t)dst_rt->w;
                    blit.dstOffsets[1].y = (int32_t)dst_rt->h;
                    blit.dstOffsets[1].z = 1;
                    vkCmdBlitImage(rs->vk,
                        _frt->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        dst_rt->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        1, &blit, VK_FILTER_LINEAR);
                    image_barrier(rs->vk, _frt->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                    _frt->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                    image_barrier(rs->vk, dst_rt->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                    dst_rt->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                    dst_rt->ever_cleared = 1;
                    break;
                }
            }
            if (prog) {
                if (g_uititle_active && !rs->active_rt && rs->tex_handle[0]) {
                    int32_t _utid = (int32_t)(rs->tex_handle[0] & 0xfffffu);
                    if (((prog->id == 4380 || prog->id == 4386) && _utid == 1869) ||
                        (prog->id == 30 && _utid == 2025)) {
                        g_uititle_saw_movie_bg = 1;
                    }
                }
                VkRenderPass rp = nvn_vk_get_default_render_pass();
                nvn_vk_set_active_vertex_layout(rs->vattrib_count, rs->vattribs, rs->vstream_count, rs->vstreams);
                if (rs->color_state[3] && rs->blend_state[7] && (rs->color_state[0] & 1)) {
                    nvn_vk_set_active_blend(1,
                        rs->blend_state[0], rs->blend_state[1], rs->blend_state[2],
                        rs->blend_state[3], rs->blend_state[4], rs->blend_state[5]);
                } else {
                    nvn_vk_set_active_blend(1, 5, 6, 2, 1, 1, 1);
                }
                VkPipeline pipe = nvn_vk_program_get_pipeline(prog, rp, de->mode);
                if (pipe != VK_NULL_HANDLE) {
                    begin_render_pass_if_needed(rs);
                    vkCmdBindPipeline(rs->vk, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
                    bind_vertex_buffers_for_draw(rs->vk, rs->vb_addr, rs->vb_size);
                    bind_descriptors_for_draw(rs->vk, prog, rs->tex_handle,
                                              rs->ub_addr, rs->ub_size,
                                              rs->fs_ub_addr, rs->fs_ub_size,
                                              rs->ssbo_addr[0], rs->ssbo_size[0],
                                              rs->rp_rt);
                    flush_dynamic_state(rs);
                    if (diag_vis_match() && (rs->ub_size[0] == 560u || rs->ub_size[0] == 192u)) {
                        const float *dvb = (const float *)nvn_addr_to_host(rs->vb_addr[0]);
                        const float *dvu = (const float *)nvn_addr_to_host(rs->ub_addr[0]);
                        const float *dfu = (const float *)nvn_addr_to_host(rs->fs_ub_addr[0]);
                        int32_t dtid = (int32_t)(rs->tex_handle[0] & 0xfffffu);
                        fprintf(stderr, "[DIAG DRAW F%d prog=%u tid=%d rt=%ux%u vp=(%.0f,%.0f,%.0f,%.0f)] P0=%.3f P5=%.3f P11=%.2f MV=(%.2f,%.2f,%.1f | %.2f,%.2f,%.1f) sz=(%.1f,%.1f,%.1f,%.1f) fs0=(%.2f,%.2f,%.2f,%.2f) usz=%llu ub=0x%llx\n",
                                g_presented_frames, prog->id, dtid,
                                rs->rp_rt ? rs->rp_rt->w : g_vk.sc_width, rs->rp_rt ? rs->rp_rt->h : g_vk.sc_height,
                                rs->viewport.x, rs->viewport.y, rs->viewport.width, rs->viewport.height,
                                dvu ? dvu[0] : 0.f, dvu ? dvu[5] : 0.f, dvu ? dvu[11] : 0.f,
                                dvu ? dvu[16] : 0.f, dvu ? dvu[17] : 0.f, dvu ? dvu[19] : 0.f,
                                dvu ? dvu[20] : 0.f, dvu ? dvu[21] : 0.f, dvu ? dvu[23] : 0.f,
                                (dvu && rs->ub_size[0] >= 560u) ? dvu[132] : 0.f,
                                (dvu && rs->ub_size[0] >= 560u) ? dvu[133] : 0.f,
                                (dvu && rs->ub_size[0] >= 560u) ? dvu[134] : 0.f,
                                (dvu && rs->ub_size[0] >= 560u) ? dvu[135] : 0.f,
                                dfu ? dfu[0] : 0.f, dfu ? dfu[1] : 0.f, dfu ? dfu[2] : 0.f, dfu ? dfu[3] : 0.f,
                                (unsigned long long)rs->ub_size[0], (unsigned long long)rs->ub_addr[0]);
                        if (g_presented_frames == 720 && prog->id == 55 && rs->ub_size[0] == 192u &&
                            dvu && fabsf(dvu[11] + 1.0f) < 0.05f && fabsf(dvu[3]) < 1.0f) {
                            const float *ss = (const float *)nvn_addr_to_host(rs->ssbo_addr[0]);
                            fprintf(stderr, "  [HDR SSBO] inst=%d base_v=%d ssz=%llu",
                                    de->instance_count, de->base_vertex, (unsigned long long)rs->ssbo_size[0]);
                            if (ss) {
                                const uint32_t *ssu = (const uint32_t *)ss;
                                for (int gi = 0; gi < 2; gi++) {
                                    int o = gi * 16;
                                    fprintf(stderr, " | g%d(s=%.1f,%.1f p=%.1f,%.1f uv=%.4f,%.4f..%.4f,%.4f ct=%08x cb=%08x sh=%d)",
                                            gi, ss[o+0], ss[o+1], ss[o+2], ss[o+3],
                                            ss[o+4], ss[o+5], ss[o+6], ss[o+7],
                                            ssu[o+8], ssu[o+9], (int)ssu[o+10]);
                                }
                            }
                            fprintf(stderr, "\n");
                        }
                    } else if (diag_vis_match()) {
                        fprintf(stderr, "  [DIAG DEI F%d] prog=%u tid=%d tex1=0x%llx cnt=%d inst=%d rt=%p(%ux%u) usz=%llu fsz=%llu vp=(%.0f,%.0f,%.0f,%.0f)\n",
                                g_presented_frames, prog->id, (int32_t)(rs->tex_handle[0] & 0xfffffu),
                                (unsigned long long)rs->tex_handle[1], de->count, de->instance_count,
                                (void *)rs->rp_rt,
                                rs->rp_rt ? rs->rp_rt->w : g_vk.sc_width,
                                rs->rp_rt ? rs->rp_rt->h : g_vk.sc_height,
                                (unsigned long long)rs->ub_size[0], (unsigned long long)rs->fs_ub_size[0],
                                rs->viewport.x, rs->viewport.y, rs->viewport.width, rs->viewport.height);
                    }
                    uint32_t inst = (de->instance_count > 0) ? (uint32_t)de->instance_count : 1u;
                    uint32_t elem_sz = (de->type == 2) ? 4u : 2u; /* NVN_INDEX_TYPE_UNSIGNED_INT=2, UNSIGNED_SHORT=1 */
                    VkIndexType vk_it = (de->type == 2) ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
                    void *idx_src = nvn_addr_to_host(de->indices);
                    uint32_t idx_bytes = (de->count > 0) ? (uint32_t)de->count * elem_sz : 0u;
                    uint32_t idx_off = (idx_src && idx_bytes > 0 && idx_bytes <= REPLAY_RING_SIZE)
                                       ? ring_upload(idx_src, idx_bytes, 4u) : UINT32_MAX;
                    static int s_idx_log = 0;
                    if (s_idx_log < 10) {
                        fprintf(stderr, "nvn_replay: DRAW_INDEXED[%d] prog=%u cnt=%d vb0=0x%llx tex0=0x%llx ub0=0x%llx\n",
                                s_idx_log++, prog->id, de->count,
                                (unsigned long long)rs->vb_addr[0],
                                (unsigned long long)rs->tex_handle[0],
                                (unsigned long long)rs->ub_addr[0]);
                    }
                    static int s_sq_idx = 0;
                    static int s_sub_cnt_ref = 0;
                    static int s_f190_cnt = 0;
                    if (g_presented_frames == 192 && s_f190_cnt < 60) {
                        s_f190_cnt++;
                        fprintf(stderr, "  [M15 F%d DRAW] prog=%u cnt=%d tex0..2=(0x%llx,0x%llx,0x%llx) ub0=0x%llx(%llu) vp=(%.0f,%.0f,%.0f,%.0f)\n",
                                g_presented_frames, prog->id, de->count,
                                (unsigned long long)rs->tex_handle[0], (unsigned long long)rs->tex_handle[1], (unsigned long long)rs->tex_handle[2],
                                (unsigned long long)rs->ub_addr[0], (unsigned long long)rs->ub_size[0],
                                rs->viewport.x, rs->viewport.y, rs->viewport.width, rs->viewport.height);
                    }
                    if (g_tex_cache_count >= 3 && (s_sq_idx < 4 || (s_sq_idx >= 40 && s_sq_idx < 55))) {
                        fprintf(stderr, "nvn_replay: SQ501_DRAW_INDEXED[%d] prog=%u cnt=%d type=%u mode=%u vb0=0x%llx tex0=0x%llx ub0=0x%llx fs_ub0=0x%llx vp=(%.0f,%.0f,%.0f,%.0f)\n",
                                s_sq_idx, prog->id, de->count, de->type, de->mode,
                                (unsigned long long)rs->vb_addr[0],
                                (unsigned long long)rs->tex_handle[0],
                                (unsigned long long)rs->ub_addr[0],
                                (unsigned long long)rs->fs_ub_addr[0],
                                rs->viewport.x, rs->viewport.y, rs->viewport.width, rs->viewport.height);
                    }
                    if (g_tex_cache_count >= 3) {
                        if (s_sq_idx == 0) {
                            const float *vf = (const float *)nvn_addr_to_host(rs->vb_addr[0]);
                            const uint16_t *ix = (const uint16_t *)nvn_addr_to_host(de->indices);
                            const float *vu = (const float *)nvn_addr_to_host(rs->ub_addr[0]);
                            const float *fu = (const float *)nvn_addr_to_host(rs->fs_ub_addr[0]);
                            if (vf) fprintf(stderr, "  VB0: (%.3f,%.3f) (%.3f,%.3f) (%.3f,%.3f) (%.3f,%.3f)\n",
                                            vf[0],vf[1],vf[2],vf[3],vf[4],vf[5],vf[6],vf[7]);
                            if (ix) fprintf(stderr, "  IDX: %u %u %u %u %u %u\n", ix[0],ix[1],ix[2],ix[3],ix[4],ix[5]);
                            if (vu) {
                                fprintf(stderr, "  VS_UBO[0..15]: %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f\n",
                                        vu[0],vu[1],vu[2],vu[3],vu[4],vu[5],vu[6],vu[7],vu[8],vu[9],vu[10],vu[11],vu[12],vu[13],vu[14],vu[15]);
                                fprintf(stderr, "  VS_UBO[16..27]: %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f\n",
                                        vu[16],vu[17],vu[18],vu[19],vu[20],vu[21],vu[22],vu[23],vu[24],vu[25],vu[26],vu[27]);
                                fprintf(stderr, "  VS_UBO[132..135]: %.3f %.3f %.3f %.3f\n", vu[132],vu[133],vu[134],vu[135]);
                            }
                            if (fu) fprintf(stderr, "  FS_UBO[0..7]: %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f\n",
                                            fu[0],fu[1],fu[2],fu[3],fu[4],fu[5],fu[6],fu[7]);
                            for (int ui = 0; ui < (int)M12_UBO_BANKS; ui++) {
                                if (rs->ub_addr[ui] || rs->fs_ub_addr[ui])
                                    fprintf(stderr, "  UBO_SLOTS[%d]: vs=0x%llx(%llu) fs=0x%llx(%llu)\n",
                                            ui, (unsigned long long)rs->ub_addr[ui], (unsigned long long)rs->ub_size[ui],
                                            (unsigned long long)rs->fs_ub_addr[ui], (unsigned long long)rs->fs_ub_size[ui]);
                            }
                        } else if (s_sq_idx == 47) {
                            fprintf(stderr, "  [M14 3D DRAW #47] prog=%u cnt=%d tex0..3=(0x%llx,0x%llx,0x%llx,0x%llx)\n",
                                    prog->id, de->count,
                                    (unsigned long long)rs->tex_handle[0], (unsigned long long)rs->tex_handle[1],
                                    (unsigned long long)rs->tex_handle[2], (unsigned long long)rs->tex_handle[3]);
                            const float *s12 = (const float *)nvn_addr_to_host(rs->fs_ub_addr[9] ? rs->fs_ub_addr[9] : rs->ub_addr[9]);
                            if (s12 && (rs->fs_ub_size[9] >= 368 || rs->ub_size[9] >= 368)) {
                                fprintf(stderr, "    s12[84..91]: %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f\n",
                                        s12[84],s12[85],s12[86],s12[87],s12[88],s12[89],s12[90],s12[91]);
                            }
                        } else if (s_sq_idx == 46) {
                            fprintf(stderr, "  [M12 3D DRAW #46] prog=%u cnt=%d base_v=%d\n", prog->id, de->count, de->base_vertex);
                            for (int vi = 0; vi < 4; vi++) {
                                if (rs->vb_addr[vi])
                                    fprintf(stderr, "    VB[%d]=0x%llx(%llu)\n", vi, (unsigned long long)rs->vb_addr[vi], (unsigned long long)rs->vb_size[vi]);
                            }
                            for (int ui = 0; ui < (int)M12_UBO_BANKS; ui++) {
                                if (rs->ub_addr[ui] || rs->fs_ub_addr[ui]) {
                                    fprintf(stderr, "    UBO[%d (s%d)]: vs=0x%llx(%llu) fs=0x%llx(%llu)\n",
                                            ui, ui + 3, (unsigned long long)rs->ub_addr[ui], (unsigned long long)rs->ub_size[ui],
                                            (unsigned long long)rs->fs_ub_addr[ui], (unsigned long long)rs->fs_ub_size[ui]);
                                    const float *vf = (const float *)nvn_addr_to_host(rs->ub_addr[ui]);
                                    if (vf && rs->ub_size[ui] >= 16)
                                        fprintf(stderr, "      vs[0..11]: %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f\n",
                                                vf[0],vf[1],vf[2],vf[3],vf[4],vf[5],vf[6],vf[7],vf[8],vf[9],vf[10],vf[11]);
                                    if (ui == 2 && vf && rs->ub_size[ui] >= 176) {
                                        fprintf(stderr, "      s5[12..27]: %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f\n",
                                                vf[12],vf[13],vf[14],vf[15],vf[16],vf[17],vf[18],vf[19],vf[20],vf[21],vf[22],vf[23],vf[24],vf[25],vf[26],vf[27]);
                                        fprintf(stderr, "      s5[28..43]: %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f\n",
                                                vf[28],vf[29],vf[30],vf[31],vf[32],vf[33],vf[34],vf[35],vf[36],vf[37],vf[38],vf[39],vf[40],vf[41],vf[42],vf[43]);
                                    }
                                }
                            }
                            const float *vp = (const float *)nvn_addr_to_host(rs->vb_addr[0]);
                            if (vp) fprintf(stderr, "    VB0[0..11]: %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f\n",
                                            vp[0],vp[1],vp[2],vp[3],vp[4],vp[5],vp[6],vp[7],vp[8],vp[9],vp[10],vp[11]);
                        }
                        s_sq_idx++;
                    }
                    if (idx_off != UINT32_MAX) {
                        vkCmdBindIndexBuffer(rs->vk, g_ring_buf, (VkDeviceSize)idx_off, vk_it);
                        vkCmdDrawIndexed(rs->vk, (uint32_t)de->count, inst, 0, de->base_vertex, 0);
                    } else {
                        vkCmdDraw(rs->vk, (uint32_t)de->count, inst, 0, 0);
                    }
                    g_replay_drew_any = 1;
                    g_prof_draws++;
                    break;
                }
            }
            flush_dynamic_state(rs);
            break;
        }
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

static int          g_frame_recording = 0;
static ReplayState  g_frame_rs;

int nvn_replay_is_recording(void) { return g_frame_recording; }

void nvn_replay_end_frame(void) {
    if (!g_ready || !g_frame_recording) return;
    end_render_pass_if_needed(&g_frame_rs);
    /* M17.5: If nothing drew directly into swapchain sc_images[0], blit the last full-res offscreen RTT */
    if (g_need_frame_clear && g_last_presentable_rt != NULL && g_vk.sc_count > 0) {
        M175OffscreenRT *src_rt = g_last_presentable_rt;
        image_barrier(g_cmds[0], src_rt->image, src_rt->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT);
        image_barrier(g_cmds[0], g_vk.sc_images[0], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkImageBlit blit = {0};
        blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.layerCount = 1;
        blit.srcOffsets[1].x = (int32_t)src_rt->w;
        blit.srcOffsets[1].y = (int32_t)src_rt->h;
        blit.srcOffsets[1].z = 1;
        blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.dstSubresource.layerCount = 1;
        blit.dstOffsets[1].x = (int32_t)g_vk.sc_width;
        blit.dstOffsets[1].y = (int32_t)g_vk.sc_height;
        blit.dstOffsets[1].z = 1;
        vkCmdBlitImage(g_cmds[0],
            src_rt->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            g_vk.sc_images[0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1, &blit, VK_FILTER_LINEAR);
        image_barrier(g_cmds[0], src_rt->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        src_rt->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        image_barrier(g_cmds[0], g_vk.sc_images[0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        g_need_frame_clear = 0;
        g_frame_rs.sc_img_idx = 0;
    }
    g_last_presentable_rt = NULL;
    vkEndCommandBuffer(g_cmds[0]);
    g_frame_recording = 0;

#ifdef _WIN32
    extern unsigned long long __stdcall GetTickCount64(void);
    uint64_t _t_sub0 = GetTickCount64();
#endif
    vkResetFences(g_vk.device, 1, &g_fence);

    VkSubmitInfo si = {0};
    si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers    = &g_cmds[0];
    if (check_r(vkQueueSubmit(g_vk.queue, 1, &si, g_fence), "vkQueueSubmit")) {
        vkWaitForFences(g_vk.device, 1, &g_fence, VK_TRUE, UINT64_MAX);
    }
#ifdef _WIN32
    g_prof_submit_ms += (GetTickCount64() - _t_sub0);
    g_prof_submits++;
#endif

    /* Self-Verification readback: only runs when CAPTURE_FRAME env var is explicitly set */
    static int s_rb_done = 0;
    static int s_rb_target = -1;
    if (s_rb_target < 0) {
        const char *cf = getenv("CAPTURE_FRAME");
        s_rb_target = (cf && atoi(cf) > 0) ? atoi(cf) : 0;
    }
    if (!s_rb_done && s_rb_target > 0 && g_presented_frames >= (uint64_t)s_rb_target && g_replay_drew_any) {
        s_rb_done = 1;
        VkDeviceSize img_bytes = (VkDeviceSize)g_vk.sc_width * g_vk.sc_height * 4u;
        VkBuffer rb_buf = VK_NULL_HANDLE;
        VkDeviceMemory rb_mem = VK_NULL_HANDLE;
        VkBufferCreateInfo bci = {0};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size  = img_bytes;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(g_vk.device, &bci, NULL, &rb_buf) == VK_SUCCESS) {
            VkMemoryRequirements mr = {0};
            vkGetBufferMemoryRequirements(g_vk.device, rb_buf, &mr);
            uint32_t mt = nvn_vk_find_memory_type(mr.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            VkMemoryAllocateInfo mai = {0};
            mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            mai.allocationSize = mr.size;
            mai.memoryTypeIndex = mt;
            if (mt != UINT32_MAX && vkAllocateMemory(g_vk.device, &mai, NULL, &rb_mem) == VK_SUCCESS) {
                vkBindBufferMemory(g_vk.device, rb_buf, rb_mem, 0);
                VkCommandBuffer rb_cb = g_cmds[0];
                VkCommandBufferBeginInfo rbi = {0};
                rbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
                rbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                vkBeginCommandBuffer(rb_cb, &rbi);
                VkImageMemoryBarrier ib = {0};
                ib.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                ib.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
                ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                ib.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                ib.image = g_vk.sc_images[0];
                ib.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                ib.subresourceRange.levelCount = 1;
                ib.subresourceRange.layerCount = 1;
                ib.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                ib.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                vkCmdPipelineBarrier(rb_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
                VkBufferImageCopy bic = {0};
                bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                bic.imageSubresource.layerCount = 1;
                bic.imageExtent.width = g_vk.sc_width;
                bic.imageExtent.height = g_vk.sc_height;
                bic.imageExtent.depth = 1;
                vkCmdCopyImageToBuffer(rb_cb, g_vk.sc_images[0], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb_buf, 1, &bic);
                ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                ib.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                ib.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                vkCmdPipelineBarrier(rb_cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
                vkEndCommandBuffer(rb_cb);
                vkResetFences(g_vk.device, 1, &g_fence);
                VkSubmitInfo rsi = {0};
                rsi.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                rsi.commandBufferCount = 1;
                rsi.pCommandBuffers = &rb_cb;
                vkQueueSubmit(g_vk.queue, 1, &rsi, g_fence);
                vkWaitForFences(g_vk.device, 1, &g_fence, VK_TRUE, UINT64_MAX);
                void *mapped = NULL;
                if (vkMapMemory(g_vk.device, rb_mem, 0, img_bytes, 0, &mapped) == VK_SUCCESS && mapped) {
                    const uint8_t *px = (const uint8_t *)mapped;
                    uint32_t nonblack = 0;
                    for (uint32_t i = 0; i < g_vk.sc_width * g_vk.sc_height; i++) {
                        if (px[i*4] > 4 || px[i*4+1] > 4 || px[i*4+2] > 4) nonblack++;
                    }
                    fprintf(stderr, "nvn_replay: M10.6 READBACK %ux%u fmt=%d nonblack=%u/%u\n",
                            g_vk.sc_width, g_vk.sc_height, (int)g_vk.sc_format,
                            nonblack, g_vk.sc_width * g_vk.sc_height);
                    FILE *fp = fopen("d:/Games/onetwoswitch-recomp/build/run_main13/frame_check.bin", "wb");
                    if (fp) { fwrite(px, 1, (size_t)img_bytes, fp); fclose(fp); }
                }
                vkFreeMemory(g_vk.device, rb_mem, NULL);
            }
            vkDestroyBuffer(g_vk.device, rb_buf, NULL);
        }
    }
}

int nvn_replay_submit(const uint64_t *handles, int count) {
    if (!g_ready) {
        if (!nvn_replay_init()) return 0;
    }

    if (count <= 0 || !handles) return 1;

    if (!g_frame_recording) {
        vkResetCommandPool(g_vk.device, g_pool, 0);
        VkCommandBufferBeginInfo bi = {0};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (!check_r(vkBeginCommandBuffer(g_cmds[0], &bi), "vkBeginCommandBuffer")) {
            return 0;
        }
        memset(&g_frame_rs, 0, sizeof(g_frame_rs));
        g_frame_rs.vk = g_cmds[0];
        g_frame_rs.sc_img_idx = 0xFFFFFFFFu;
        g_frame_rs.viewport.width    = (float)g_vk.sc_width;
        g_frame_rs.viewport.height   = (float)g_vk.sc_height;
        g_frame_rs.viewport.maxDepth = 1.0f;
        g_frame_rs.scissor.extent.width  = g_vk.sc_width;
        g_frame_rs.scissor.extent.height = g_vk.sc_height;
        g_frame_recording = 1;
        g_uititle_saw_movie_bg = 0;

        /* M23.2 / M31: Upload latest decoded live movie frame to GPU; gate JoyConMode purple duotone & 1100x700 card blit */
        const char *mpath = nn_movie_get_path();
        int is_joycon = (mpath && strstr(mpath, "JoyConMode") != NULL);
        if (nn_movie_is_playing()) {
            if (!g_movie_rgba) g_movie_rgba = (uint8_t *)malloc(M23_MOVIE_W * M23_MOVIE_H * 4u);
            if (g_movie_img == VK_NULL_HANDLE && g_vk.device != VK_NULL_HANDLE) {
                VkImageCreateInfo ici = {0};
                ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
                ici.imageType = VK_IMAGE_TYPE_2D;
                ici.format = VK_FORMAT_R8G8B8A8_UNORM;
                ici.extent.width = M23_MOVIE_W;
                ici.extent.height = M23_MOVIE_H;
                ici.extent.depth = 1;
                ici.mipLevels = 1;
                ici.arrayLayers = 1;
                ici.samples = VK_SAMPLE_COUNT_1_BIT;
                ici.tiling = VK_IMAGE_TILING_OPTIMAL;
                ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
                ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
                ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                if (vkCreateImage(g_vk.device, &ici, NULL, &g_movie_img) == VK_SUCCESS) {
                    VkMemoryRequirements req;
                    vkGetImageMemoryRequirements(g_vk.device, g_movie_img, &req);
                    uint32_t mt = nvn_vk_find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                    VkMemoryAllocateInfo mai = {0};
                    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
                    mai.allocationSize = req.size;
                    mai.memoryTypeIndex = mt;
                    if (mt != UINT32_MAX && vkAllocateMemory(g_vk.device, &mai, NULL, &g_movie_mem) == VK_SUCCESS) {
                        vkBindImageMemory(g_vk.device, g_movie_img, g_movie_mem, 0);
                    }
                }
            }
            uint32_t mw = 0, mh = 0;
            if (g_movie_rgba && g_movie_img != VK_NULL_HANDLE &&
                nn_movie_copy_frame(g_movie_rgba, M23_MOVIE_W * M23_MOVIE_H * 4u, &mw, &mh, &g_movie_seq)) {
                if (is_joycon) {
                    for (uint32_t pi = 0; pi < M23_MOVIE_W * M23_MOVIE_H; pi++) {
                        uint8_t *px = g_movie_rgba + pi * 4u;
                        uint32_t l = (77u * px[0] + 150u * px[1] + 29u * px[2]) >> 8;
                        uint32_t r = 35u + (l * 145u) / 255u;
                        uint32_t g = (l > 160u) ? ((l - 160u) * 45u) / 95u : (l * 8u) / 160u;
                        uint32_t b = 85u + (l * 150u) / 255u;
                        px[0] = (uint8_t)(r > 255u ? 255u : r);
                        px[1] = (uint8_t)(g > 255u ? 255u : g);
                        px[2] = (uint8_t)(b > 255u ? 255u : b);
                        uint32_t mx = pi % M23_MOVIE_W;
                        uint32_t my = pi / M23_MOVIE_W;
                        uint8_t a = 255u;
                        if (my < 14u && (mx < 14u || mx >= M23_MOVIE_W - 14u)) {
                            int32_t cx_c = (mx < 14u) ? 14 : (int32_t)(M23_MOVIE_W - 15u);
                            int32_t dx = (int32_t)mx - cx_c;
                            int32_t dy = (int32_t)my - 14;
                            int32_t d2 = dx * dx + dy * dy;
                            if (d2 > 196) a = 0u;
                            else if (d2 > 169) a = 128u;
                        }
                        px[3] = a;
                    }
                }
                uint32_t soff = ring_upload(g_movie_rgba, M23_MOVIE_W * M23_MOVIE_H * 4u, 16u);
                if (soff != UINT32_MAX) {
                    image_barrier(g_cmds[0], g_movie_img, g_movie_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        0, VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                    VkBufferImageCopy bic = {0};
                    bic.bufferOffset = soff;
                    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    bic.imageSubresource.layerCount = 1;
                    bic.imageExtent.width = M23_MOVIE_W;
                    bic.imageExtent.height = M23_MOVIE_H;
                    bic.imageExtent.depth = 1;
                    vkCmdCopyBufferToImage(g_cmds[0], g_ring_buf, g_movie_img,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
                    image_barrier(g_cmds[0], g_movie_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                    g_movie_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                    g_movie_ready = 1;
                }
            }
            if (is_joycon && g_movie_ready && g_movie_img != VK_NULL_HANDLE &&
                g_movie_target_rt && g_movie_target_rt->image != VK_NULL_HANDLE) {
                M175OffscreenRT *dst_rt = g_movie_target_rt;
                image_barrier(g_cmds[0], dst_rt->image, dst_rt->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    0, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkImageBlit blit = {0};
                blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                blit.srcSubresource.layerCount = 1;
                blit.srcOffsets[1].x = (int32_t)M23_MOVIE_W;
                blit.srcOffsets[1].y = (int32_t)M23_MOVIE_H;
                blit.srcOffsets[1].z = 1;
                blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                blit.dstSubresource.layerCount = 1;
                blit.dstOffsets[1].x = (int32_t)dst_rt->w;
                blit.dstOffsets[1].y = (int32_t)dst_rt->h;
                blit.dstOffsets[1].z = 1;
                vkCmdBlitImage(g_cmds[0], g_movie_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    dst_rt->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
                image_barrier(g_cmds[0], dst_rt->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                dst_rt->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                dst_rt->last_drawn_frame = (int)g_presented_frames;
            }
        }
    }

#ifdef _WIN32
    static LARGE_INTEGER s_rfreq = {0};
    LARGE_INTEGER r0, r1;
    if (s_rfreq.QuadPart == 0) QueryPerformanceFrequency(&s_rfreq);
    QueryPerformanceCounter(&r0);
#endif
    for (int i = 0; i < count; i++) {
        const NvnCommandList *list = nvn_cmd_get_list(handles[i]);
        if (!list) continue;
        replay_list(list, &g_frame_rs);
    }
#ifdef _WIN32
    QueryPerformanceCounter(&r1);
    g_prof_replay_us += (uint64_t)((double)(r1.QuadPart - r0.QuadPart) * 1000000.0 / (double)s_rfreq.QuadPart);
#endif
    if (0) {
        /* keep dead readback path below only when called from nvn_replay_end_frame */
        int result = 1;

    /* Self-Verification readback: only runs when CAPTURE_FRAME env var is explicitly set */
    static int s_rb_done = 0;
    static int s_rb_target = -1;
    if (s_rb_target < 0) {
        const char *cf = getenv("CAPTURE_FRAME");
        s_rb_target = (cf && atoi(cf) > 0) ? atoi(cf) : 0;
    }
    if (!s_rb_done && s_rb_target > 0 && g_presented_frames >= (uint64_t)s_rb_target && g_replay_drew_any) {
        s_rb_done = 1;
        {
            VkDeviceSize img_bytes = (VkDeviceSize)g_vk.sc_width * g_vk.sc_height * 4u;
            VkBuffer rb_buf = VK_NULL_HANDLE;
            VkDeviceMemory rb_mem = VK_NULL_HANDLE;
            VkBufferCreateInfo bci = {0};
            bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bci.size  = img_bytes;
            bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (vkCreateBuffer(g_vk.device, &bci, NULL, &rb_buf) == VK_SUCCESS) {
                VkMemoryRequirements req;
                vkGetBufferMemoryRequirements(g_vk.device, rb_buf, &req);
                uint32_t mt = nvn_vk_find_memory_type(
                    req.memoryTypeBits,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                VkMemoryAllocateInfo mai = {0};
                mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
                mai.allocationSize = req.size;
                mai.memoryTypeIndex = mt;
                if (mt != UINT32_MAX &&
                    vkAllocateMemory(g_vk.device, &mai, NULL, &rb_mem) == VK_SUCCESS &&
                    vkBindBufferMemory(g_vk.device, rb_buf, rb_mem, 0) == VK_SUCCESS) {
                    vkResetCommandPool(g_vk.device, g_pool, 0);
                    VkCommandBuffer cb = g_cmds[0];
                    VkCommandBufferBeginInfo cbi = {0};
                    cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
                    cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                    vkBeginCommandBuffer(cb, &cbi);
                    image_barrier(cb, g_vk.sc_images[0],
                        VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        0, VK_ACCESS_TRANSFER_READ_BIT,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                    VkBufferImageCopy bic = {0};
                    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    bic.imageSubresource.layerCount = 1;
                    bic.imageExtent.width  = g_vk.sc_width;
                    bic.imageExtent.height = g_vk.sc_height;
                    bic.imageExtent.depth  = 1;
                    vkCmdCopyImageToBuffer(cb, g_vk.sc_images[0],
                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb_buf, 1, &bic);
                    image_barrier(cb, g_vk.sc_images[0],
                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                        VK_ACCESS_TRANSFER_READ_BIT, 0,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
                    vkEndCommandBuffer(cb);
                    vkResetFences(g_vk.device, 1, &g_fence);
                    VkSubmitInfo rsi = {0};
                    rsi.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                    rsi.commandBufferCount = 1;
                    rsi.pCommandBuffers = &cb;
                    vkQueueSubmit(g_vk.queue, 1, &rsi, g_fence);
                    vkWaitForFences(g_vk.device, 1, &g_fence, VK_TRUE, UINT64_MAX);
                    uint8_t *px = NULL;
                    if (vkMapMemory(g_vk.device, rb_mem, 0, img_bytes, 0, (void **)&px) == VK_SUCCESS && px) {
                        uint32_t nonblack = 0;
                        for (uint32_t p = 0; p < g_vk.sc_width * g_vk.sc_height; p++) {
                            if (px[p*4] || px[p*4+1] || px[p*4+2]) nonblack++;
                        }
                        fprintf(stderr, "nvn_replay: M10.6 READBACK %ux%u fmt=%d nonblack=%u/%u\n",
                                g_vk.sc_width, g_vk.sc_height, (int)g_vk.sc_format,
                                nonblack, g_vk.sc_width * g_vk.sc_height);
                        FILE *fp = fopen("d:/Games/onetwoswitch-recomp/build/run_main13/frame_check.bin", "wb");
                        if (fp) { fwrite(px, 1, (size_t)img_bytes, fp); fclose(fp); }
                    }
                    vkFreeMemory(g_vk.device, rb_mem, NULL);
                }
                vkDestroyBuffer(g_vk.device, rb_buf, NULL);
            }
        }
    }

    return result;
    }
    return 1;
}
