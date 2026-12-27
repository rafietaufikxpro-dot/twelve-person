/* NVN backend: Vulkan — Milestone M1.
 *
 * What this file does:
 *   nvn_vk_init()      — load vulkan-1.dll, create VkInstance, pick a GPU,
 *                        create VkDevice (one graphics queue), create
 *                        VkSurfaceKHR from the SDL3 window, create swapchain.
 *   nvn_vk_present()   — acquire next image, record a clear command buffer,
 *                        submit, present. Rebuilds swapchain on OUT_OF_DATE.
 *   nvn_vk_shutdown()  — idle device, destroy everything in reverse order.
 *
 * All Vulkan symbols are loaded at run time from vulkan-1.dll (no link-time
 * dependency), so the binary runs on machines that have no Vulkan SDK
 * installed as long as vulkan-1.dll is on the system (Windows ships it).
 *
 * SDL3 is used only to create the VkSurfaceKHR; the rest of the present
 * pipeline is pure Vulkan.
 *
 * Compile with:
 *   -DVK_USE_PLATFORM_WIN32_KHR -DVK_NO_PROTOTYPES
 *   -I <Vulkan-Headers/include> -I <SDL3/include>
 */

#include "nvn_vk.h"
#include "nvn_replay.h"
#include "../window.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* VK_USE_PLATFORM_WIN32_KHR and VK_NO_PROTOTYPES are set by the build script
   (-D flags); guard against redefinition warnings when they come via -D. */
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

/* ---------------------------------------------------------------- loader */

/* vulkan-1.dll handle */
static HMODULE g_vk_dll = NULL;

static PFN_vkGetInstanceProcAddr g_vkGetInstanceProcAddr = NULL;

/* Load a global function (before the instance exists). */
#define VKG(name) \
    static PFN_##name name = NULL
#define VKI(name) \
    static PFN_##name name = NULL
#define VKD(name) \
    static PFN_##name name = NULL

VKG(vkEnumerateInstanceLayerProperties);
VKG(vkEnumerateInstanceExtensionProperties);
VKG(vkCreateInstance);

VKI(vkDestroyInstance);
VKI(vkEnumeratePhysicalDevices);
VKI(vkGetPhysicalDeviceProperties);
VKI(vkGetPhysicalDeviceQueueFamilyProperties);
VKI(vkEnumerateDeviceExtensionProperties);
VKI(vkGetPhysicalDeviceMemoryProperties);
VKI(vkCreateDevice);
VKI(vkDestroySurfaceKHR);
VKI(vkGetPhysicalDeviceSurfaceSupportKHR);
VKI(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
VKI(vkGetPhysicalDeviceSurfaceFormatsKHR);
VKI(vkGetPhysicalDeviceSurfacePresentModesKHR);

VKD(vkDestroyDevice);
VKD(vkDeviceWaitIdle);
VKD(vkGetDeviceQueue);
VKD(vkCreateSwapchainKHR);
VKD(vkDestroySwapchainKHR);
VKD(vkGetSwapchainImagesKHR);
VKD(vkAcquireNextImageKHR);
VKD(vkQueuePresentKHR);
VKD(vkQueueSubmit);
VKD(vkCreateCommandPool);
VKD(vkDestroyCommandPool);
VKD(vkAllocateCommandBuffers);
VKD(vkFreeCommandBuffers);
VKD(vkBeginCommandBuffer);
VKD(vkEndCommandBuffer);
VKD(vkResetCommandBuffer);
VKD(vkCmdPipelineBarrier);
VKD(vkCmdClearColorImage);
VKD(vkCmdCopyImage);
VKD(vkCreateSemaphore);
VKD(vkDestroySemaphore);
VKD(vkCreateFence);
VKD(vkDestroyFence);
VKD(vkWaitForFences);
VKD(vkResetFences);
VKD(vkCreateImageView);
VKD(vkDestroyImageView);

static int load_global(void)
{
    g_vk_dll = LoadLibraryA("vulkan-1.dll");
    if (!g_vk_dll) {
        fprintf(stderr, "nvn_vk: vulkan-1.dll not found\n");
        return 0;
    }
    g_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)
        GetProcAddress(g_vk_dll, "vkGetInstanceProcAddr");
    if (!g_vkGetInstanceProcAddr) {
        fprintf(stderr, "nvn_vk: vkGetInstanceProcAddr not found\n");
        return 0;
    }

#define LOAD_G(name) \
    name = (PFN_##name)g_vkGetInstanceProcAddr(NULL, #name); \
    if (!name) { fprintf(stderr, "nvn_vk: missing global " #name "\n"); return 0; }

    LOAD_G(vkEnumerateInstanceLayerProperties)
    LOAD_G(vkEnumerateInstanceExtensionProperties)
    LOAD_G(vkCreateInstance)
#undef LOAD_G
    return 1;
}

static int load_instance(VkInstance inst)
{
#define LOAD_I(name) \
    name = (PFN_##name)g_vkGetInstanceProcAddr(inst, #name); \
    if (!name) { fprintf(stderr, "nvn_vk: missing instance fn " #name "\n"); return 0; }

    LOAD_I(vkDestroyInstance)
    LOAD_I(vkEnumeratePhysicalDevices)
    LOAD_I(vkGetPhysicalDeviceProperties)
    LOAD_I(vkGetPhysicalDeviceQueueFamilyProperties)
    LOAD_I(vkEnumerateDeviceExtensionProperties)
    LOAD_I(vkGetPhysicalDeviceMemoryProperties)
    LOAD_I(vkCreateDevice)
    LOAD_I(vkDestroySurfaceKHR)
    LOAD_I(vkGetPhysicalDeviceSurfaceSupportKHR)
    LOAD_I(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)
    LOAD_I(vkGetPhysicalDeviceSurfaceFormatsKHR)
    LOAD_I(vkGetPhysicalDeviceSurfacePresentModesKHR)
#undef LOAD_I
    return 1;
}

typedef PFN_vkVoidFunction (*PFN_vkGetDeviceProcAddr_t)(VkDevice, const char *);
static PFN_vkGetDeviceProcAddr_t g_vkGetDeviceProcAddr = NULL;

static int load_device(VkInstance inst, VkDevice dev)
{
    g_vkGetDeviceProcAddr = (PFN_vkGetDeviceProcAddr_t)
        g_vkGetInstanceProcAddr(inst, "vkGetDeviceProcAddr");
    if (!g_vkGetDeviceProcAddr) {
        fprintf(stderr, "nvn_vk: missing vkGetDeviceProcAddr\n");
        return 0;
    }
#define LOAD_D(name) \
    name = (PFN_##name)g_vkGetDeviceProcAddr(dev, #name); \
    if (!name) { fprintf(stderr, "nvn_vk: missing device fn " #name "\n"); return 0; }

    LOAD_D(vkDestroyDevice)
    LOAD_D(vkDeviceWaitIdle)
    LOAD_D(vkGetDeviceQueue)
    LOAD_D(vkCreateSwapchainKHR)
    LOAD_D(vkDestroySwapchainKHR)
    LOAD_D(vkGetSwapchainImagesKHR)
    LOAD_D(vkAcquireNextImageKHR)
    LOAD_D(vkQueuePresentKHR)
    LOAD_D(vkQueueSubmit)
    LOAD_D(vkCreateCommandPool)
    LOAD_D(vkDestroyCommandPool)
    LOAD_D(vkAllocateCommandBuffers)
    LOAD_D(vkFreeCommandBuffers)
    LOAD_D(vkBeginCommandBuffer)
    LOAD_D(vkEndCommandBuffer)
    LOAD_D(vkResetCommandBuffer)
    LOAD_D(vkCmdPipelineBarrier)
    LOAD_D(vkCmdClearColorImage)
    LOAD_D(vkCmdCopyImage)
    LOAD_D(vkCreateSemaphore)
    LOAD_D(vkDestroySemaphore)
    LOAD_D(vkCreateFence)
    LOAD_D(vkDestroyFence)
    LOAD_D(vkWaitForFences)
    LOAD_D(vkResetFences)
    LOAD_D(vkCreateImageView)
    LOAD_D(vkDestroyImageView)
#undef LOAD_D
    return 1;
}

/* ---------------------------------------------------------------- state */

#define MAX_SWAPCHAIN_IMAGES 8
#define FRAMES_IN_FLIGHT     2

typedef struct {
    VkCommandBuffer cmd;
    VkSemaphore     img_ready;   /* signalled when the image is acquired  */
    VkSemaphore     render_done; /* signalled when the submit is complete */
    VkFence         fence;       /* CPU waits on this before reusing      */
} Frame;

static VkInstance       g_instance     = VK_NULL_HANDLE;
static VkPhysicalDevice g_pdev         = VK_NULL_HANDLE;
static VkDevice         g_device       = VK_NULL_HANDLE;
static VkQueue          g_queue        = VK_NULL_HANDLE;
static uint32_t         g_queue_family = 0;
static VkSurfaceKHR     g_surface      = VK_NULL_HANDLE;
static VkSwapchainKHR   g_swapchain    = VK_NULL_HANDLE;
static VkFormat         g_sc_format    = VK_FORMAT_B8G8R8A8_UNORM;
static uint32_t         g_sc_width     = 1280;
static uint32_t         g_sc_height    = 720;
static uint32_t         g_sc_count     = 0;
static VkImage          g_sc_images[MAX_SWAPCHAIN_IMAGES];
static VkImageView      g_sc_views[MAX_SWAPCHAIN_IMAGES];
static VkCommandPool    g_cmd_pool     = VK_NULL_HANDLE;
static Frame            g_frames[FRAMES_IN_FLIGHT];
static uint32_t         g_frame_idx    = 0;
static uint64_t         g_total_frames = 0;
static int              g_initialized  = 0;

/* ---------------------------------------------------------------- state accessor for nvn_replay.c */

typedef struct NvnVkState {
    VkInstance       instance;
    VkPhysicalDevice pdev;
    VkDevice         device;
    VkQueue          queue;
    uint32_t         queue_family;
    uint32_t         sc_count;
    VkImage         *sc_images;
    VkImageView     *sc_views;
    uint32_t         sc_width;
    uint32_t         sc_height;
    VkFormat         sc_format;
    VkSwapchainKHR   swapchain;
} NvnVkState;

void nvn_vk_get_state(NvnVkState *out)
{
    if (!out) return;
    out->instance     = g_instance;
    out->pdev         = g_pdev;
    out->device       = g_device;
    out->queue        = g_queue;
    out->queue_family = g_queue_family;
    out->sc_count     = g_sc_count;
    out->sc_images    = g_sc_images;
    out->sc_views     = g_sc_views;
    out->sc_width     = g_sc_width;
    out->sc_height    = g_sc_height;
    out->sc_format    = g_sc_format;
    out->swapchain    = g_swapchain;
}

PFN_vkVoidFunction nvn_vk_get_device_fn(const char *name)
{
    if (!g_vkGetDeviceProcAddr || !g_device || !name) return NULL;
    return g_vkGetDeviceProcAddr(g_device, name);
}

uint32_t nvn_vk_find_memory_type(uint32_t type_filter, uint32_t props)
{
    if (!g_pdev || !vkGetPhysicalDeviceMemoryProperties) return UINT32_MAX;
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(g_pdev, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if ((type_filter & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags & props) == props)
            return i;
    }
    return UINT32_MAX;
}

/* ---------------------------------------------------------------- helpers */

static int check(VkResult r, const char *what)
{
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR)
        return 1;
    fprintf(stderr, "nvn_vk: %s failed (%d)\n", what, (int)r);
    return 0;
}

/* ---------------------------------------------------------------- instance */

static int create_instance(void)
{
    /* the extensions SDL3 needs for the surface */
    uint32_t sdl_ext_count = 0;
    char const * const *sdl_exts = SDL_Vulkan_GetInstanceExtensions(&sdl_ext_count);

    /* optional validation layer */
    const char *layers[1];
    uint32_t nlayers = 0;
    int want_validate = (getenv("NVN_VK_VALIDATE") &&
                         strcmp(getenv("NVN_VK_VALIDATE"), "1") == 0);
    if (want_validate) {
        layers[0] = "VK_LAYER_KHRONOS_validation";
        uint32_t nlp = 0;
        vkEnumerateInstanceLayerProperties(&nlp, NULL);
        VkLayerProperties *lp = (VkLayerProperties *)
            malloc(nlp * sizeof(VkLayerProperties));
        if (lp) {
            vkEnumerateInstanceLayerProperties(&nlp, lp);
            for (uint32_t i = 0; i < nlp; i++) {
                if (strcmp(lp[i].layerName, layers[0]) == 0) {
                    nlayers = 1;
                    fprintf(stderr, "nvn_vk: validation layer enabled\n");
                    break;
                }
            }
            free(lp);
        }
        if (!nlayers)
            fprintf(stderr, "nvn_vk: validation layer not installed, skipping\n");
    }

    VkApplicationInfo ai = {0};
    ai.sType            = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.pApplicationName = "1-2-Switch PC";
    ai.apiVersion       = VK_API_VERSION_1_0;

    VkInstanceCreateInfo ci = {0};
    ci.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo        = &ai;
    ci.enabledExtensionCount   = sdl_ext_count;
    ci.ppEnabledExtensionNames = sdl_exts;
    ci.enabledLayerCount       = nlayers;
    ci.ppEnabledLayerNames     = nlayers ? layers : NULL;

    VkResult r = vkCreateInstance(&ci, NULL, &g_instance);
    if (!check(r, "vkCreateInstance"))
        return 0;
    fprintf(stderr, "nvn_vk: instance created\n");
    return 1;
}

/* ---------------------------------------------------------------- surface */

static int create_surface(void)
{
    SDL_Window *win = window_sdl();
    if (!win) {
        fprintf(stderr, "nvn_vk: SDL window is not open yet\n");
        return 0;
    }
    if (!SDL_Vulkan_CreateSurface(win, g_instance, NULL, &g_surface)) {
        fprintf(stderr, "nvn_vk: SDL_Vulkan_CreateSurface failed: %s\n",
                SDL_GetError());
        return 0;
    }
    fprintf(stderr, "nvn_vk: surface created\n");
    return 1;
}

/* ---------------------------------------------------------------- device */

static int pick_device_and_queue(void)
{
    uint32_t ndev = 0;
    vkEnumeratePhysicalDevices(g_instance, &ndev, NULL);
    if (!ndev) {
        fprintf(stderr, "nvn_vk: no Vulkan physical device found\n");
        return 0;
    }
    VkPhysicalDevice *devs = (VkPhysicalDevice *)
        malloc(ndev * sizeof(VkPhysicalDevice));
    vkEnumeratePhysicalDevices(g_instance, &ndev, devs);

    /* print them all; prefer discrete */
    int preferred = -1;
    int env_device = -1;
    const char *env = getenv("NVN_VK_DEVICE");
    if (env) env_device = atoi(env);

    fprintf(stderr, "nvn_vk: %u physical device(s):\n", ndev);
    for (uint32_t i = 0; i < ndev; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(devs[i], &p);
        fprintf(stderr, "  [%u] %s (type %u)\n", i, p.deviceName, p.deviceType);
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU && preferred < 0)
            preferred = (int)i;
    }

    int chosen = (env_device >= 0 && env_device < (int)ndev)
                 ? env_device
                 : (preferred >= 0 ? preferred : 0);
    g_pdev = devs[chosen];
    free(devs);

    VkPhysicalDeviceProperties pp;
    vkGetPhysicalDeviceProperties(g_pdev, &pp);
    fprintf(stderr, "nvn_vk: using device [%d] %s\n", chosen, pp.deviceName);

    /* find a queue family that supports graphics + present */
    uint32_t nqf = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_pdev, &nqf, NULL);
    VkQueueFamilyProperties *qfp = (VkQueueFamilyProperties *)
        malloc(nqf * sizeof(VkQueueFamilyProperties));
    vkGetPhysicalDeviceQueueFamilyProperties(g_pdev, &nqf, qfp);

    int found = -1;
    for (uint32_t i = 0; i < nqf; i++) {
        if (!(qfp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
            continue;
        VkBool32 present_ok = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(g_pdev, i, g_surface, &present_ok);
        if (present_ok) {
            found = (int)i;
            break;
        }
    }
    free(qfp);
    if (found < 0) {
        fprintf(stderr, "nvn_vk: no graphics+present queue family\n");
        return 0;
    }
    g_queue_family = (uint32_t)found;
    fprintf(stderr, "nvn_vk: queue family %u\n", g_queue_family);
    return 1;
}

static int create_device(void)
{
    /* check VK_KHR_swapchain is available */
    uint32_t next = 0;
    vkEnumerateDeviceExtensionProperties(g_pdev, NULL, &next, NULL);
    VkExtensionProperties *extp = (VkExtensionProperties *)
        malloc(next * sizeof(VkExtensionProperties));
    vkEnumerateDeviceExtensionProperties(g_pdev, NULL, &next, extp);
    int has_swapchain = 0;
    for (uint32_t i = 0; i < next; i++) {
        if (strcmp(extp[i].extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) {
            has_swapchain = 1;
            break;
        }
    }
    free(extp);
    if (!has_swapchain) {
        fprintf(stderr, "nvn_vk: device lacks VK_KHR_swapchain\n");
        return 0;
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {0};
    qci.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = g_queue_family;
    qci.queueCount       = 1;
    qci.pQueuePriorities = &prio;

    const char *dev_exts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };

    VkDeviceCreateInfo ci = {0};
    ci.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    ci.queueCreateInfoCount    = 1;
    ci.pQueueCreateInfos       = &qci;
    ci.enabledExtensionCount   = 1;
    ci.ppEnabledExtensionNames = dev_exts;

    VkResult r = vkCreateDevice(g_pdev, &ci, NULL, &g_device);
    if (!check(r, "vkCreateDevice"))
        return 0;

    fprintf(stderr, "nvn_vk: logical device created\n");
    return 1;
}

/* ---------------------------------------------------------------- swapchain */

int nvn_vk_rebuild_swapchain(void)
{
    /* query surface capabilities first so minimized (0x0) windows do not destroy active views */
    VkSurfaceCapabilitiesKHR caps;
    VkResult r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_pdev, g_surface, &caps);
    if (!check(r, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"))
        return 0;

    /* choose extent */
    uint32_t w, h;
    if (caps.currentExtent.width != 0xFFFFFFFF) {
        w = caps.currentExtent.width;
        h = caps.currentExtent.height;
    } else {
        int sw, sh;
        window_size(&sw, &sh);
        w = (uint32_t)sw;
        h = (uint32_t)sh;
        if (w < caps.minImageExtent.width)  w = caps.minImageExtent.width;
        if (w > caps.maxImageExtent.width)  w = caps.maxImageExtent.width;
        if (h < caps.minImageExtent.height) h = caps.minImageExtent.height;
        if (h > caps.maxImageExtent.height) h = caps.maxImageExtent.height;
    }
    if (w == 0 || h == 0) {
        Sleep(16);
        return 0;
    }

    if (g_device != VK_NULL_HANDLE)
        vkDeviceWaitIdle(g_device);

    /* destroy old image views */
    for (uint32_t i = 0; i < g_sc_count; i++) {
        if (g_sc_views[i] != VK_NULL_HANDLE) {
            vkDestroyImageView(g_device, g_sc_views[i], NULL);
            g_sc_views[i] = VK_NULL_HANDLE;
        }
    }

    g_sc_width  = w;
    g_sc_height = h;

    /* choose format */
    uint32_t nfmt = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_pdev, g_surface, &nfmt, NULL);
    VkSurfaceFormatKHR *fmts = (VkSurfaceFormatKHR *)
        malloc(nfmt * sizeof(VkSurfaceFormatKHR));
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_pdev, g_surface, &nfmt, fmts);
    g_sc_format = fmts[0].format;
    VkColorSpaceKHR color_space = fmts[0].colorSpace;
    for (uint32_t i = 0; i < nfmt; i++) {
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM &&
            fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            g_sc_format = fmts[i].format;
            color_space = fmts[i].colorSpace;
            break;
        }
    }
    free(fmts);

    /* choose present mode: mailbox -> fifo_relaxed -> immediate -> fifo */
    uint32_t npm = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_pdev, g_surface, &npm, NULL);
    VkPresentModeKHR *pms = (VkPresentModeKHR *)
        malloc(npm * sizeof(VkPresentModeKHR));
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_pdev, g_surface, &npm, pms);
    VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;
    const char *env_pm = getenv("NVN_VK_PRESENT");
    if (!env_pm) {
        int has_mailbox = 0, has_relaxed = 0, has_imm = 0;
        for (uint32_t i = 0; i < npm; i++) {
            if (pms[i] == VK_PRESENT_MODE_MAILBOX_KHR) has_mailbox = 1;
            else if (pms[i] == VK_PRESENT_MODE_FIFO_RELAXED_KHR) has_relaxed = 1;
            else if (pms[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) has_imm = 1;
        }
        if (has_mailbox) present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
        else if (has_relaxed) present_mode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
        else if (has_imm) present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    } else {
        for (uint32_t i = 0; i < npm; i++) {
            if (strcmp(env_pm, "mailbox") == 0 && pms[i] == VK_PRESENT_MODE_MAILBOX_KHR)
                present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
            else if (strcmp(env_pm, "immediate") == 0 && pms[i] == VK_PRESENT_MODE_IMMEDIATE_KHR)
                present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
            else if (strcmp(env_pm, "fifo") == 0 && pms[i] == VK_PRESENT_MODE_FIFO_KHR)
                present_mode = VK_PRESENT_MODE_FIFO_KHR;
        }
    }
    free(pms);

    uint32_t img_count = caps.minImageCount + 1;
    if (caps.maxImageCount && img_count > caps.maxImageCount)
        img_count = caps.maxImageCount;
    if (img_count > MAX_SWAPCHAIN_IMAGES)
        img_count = MAX_SWAPCHAIN_IMAGES;

    VkSwapchainKHR old = g_swapchain;

    VkSwapchainCreateInfoKHR sci = {0};
    sci.sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface          = g_surface;
    sci.minImageCount    = img_count;
    sci.imageFormat      = g_sc_format;
    sci.imageColorSpace  = color_space;
    sci.imageExtent.width  = w;
    sci.imageExtent.height = h;
    sci.imageArrayLayers = 1;
    sci.imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                           VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                           VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform     = caps.currentTransform;
    sci.compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode      = present_mode;
    sci.clipped          = VK_TRUE;
    sci.oldSwapchain     = old;

    r = vkCreateSwapchainKHR(g_device, &sci, NULL, &g_swapchain);
    if (old != VK_NULL_HANDLE)
        vkDestroySwapchainKHR(g_device, old, NULL);
    if (!check(r, "vkCreateSwapchainKHR"))
        return 0;

    g_sc_count = 0;
    vkGetSwapchainImagesKHR(g_device, g_swapchain, &g_sc_count, NULL);
    if (g_sc_count > MAX_SWAPCHAIN_IMAGES)
        g_sc_count = MAX_SWAPCHAIN_IMAGES;
    vkGetSwapchainImagesKHR(g_device, g_swapchain, &g_sc_count, g_sc_images);

    /* create image views */
    for (uint32_t i = 0; i < g_sc_count; i++) {
        VkImageViewCreateInfo ivci = {0};
        ivci.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image    = g_sc_images[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format   = g_sc_format;
        ivci.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount     = 1;
        ivci.subresourceRange.layerCount     = 1;
        g_sc_views[i] = VK_NULL_HANDLE;
        vkCreateImageView(g_device, &ivci, NULL, &g_sc_views[i]);
    }

    fprintf(stderr, "nvn_vk: swapchain %ux%u, %u images, format %d, mode %d\n",
            w, h, g_sc_count, (int)g_sc_format, (int)present_mode);
    return 1;
}

/* ---------------------------------------------------------------- command pool + frames */

static int create_frames(void)
{
    VkCommandPoolCreateInfo pci = {0};
    pci.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.queueFamilyIndex = g_queue_family;
    pci.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkResult r = vkCreateCommandPool(g_device, &pci, NULL, &g_cmd_pool);
    if (!check(r, "vkCreateCommandPool"))
        return 0;

    VkCommandBufferAllocateInfo cbai = {0};
    cbai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool        = g_cmd_pool;
    cbai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;

    VkSemaphoreCreateInfo sci = {0};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    VkFenceCreateInfo fci = {0};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT; /* start signalled so first wait works */

    for (int i = 0; i < FRAMES_IN_FLIGHT; i++) {
        Frame *f = &g_frames[i];
        r = vkAllocateCommandBuffers(g_device, &cbai, &f->cmd);
        if (!check(r, "vkAllocateCommandBuffers"))
            return 0;
        r = vkCreateSemaphore(g_device, &sci, NULL, &f->img_ready);
        if (!check(r, "vkCreateSemaphore img_ready"))
            return 0;
        r = vkCreateSemaphore(g_device, &sci, NULL, &f->render_done);
        if (!check(r, "vkCreateSemaphore render_done"))
            return 0;
        r = vkCreateFence(g_device, &fci, NULL, &f->fence);
        if (!check(r, "vkCreateFence"))
            return 0;
    }
    return 1;
}

/* ---------------------------------------------------------------- init */

int nvn_vk_init(void)
{
    if (g_initialized)
        return 1;

    /* SDL must be initialised (window.c does this) */
    if (!window_sdl()) {
        /* try to open the window ourselves at the default size */
        fprintf(stderr, "nvn_vk: SDL window not open, cannot init\n");
        return 0;
    }

    if (!load_global())     return 0;
    if (!create_instance()) return 0;
    if (!load_instance(g_instance)) return 0;
    if (!create_surface())  return 0;
    if (!pick_device_and_queue()) return 0;
    if (!create_device())   return 0;
    if (!load_device(g_instance, g_device)) return 0;
    vkGetDeviceQueue(g_device, g_queue_family, 0, &g_queue);
    if (!nvn_vk_rebuild_swapchain()) return 0;
    if (!create_frames())   return 0;

    g_initialized = 1;
    fprintf(stderr, "nvn_vk: initialised (M1: clear + present)\n");
    return 1;
}

/* ---------------------------------------------------------------- present */

extern int nvn_replay_has_drawn(void);
static uint32_t g_last_sc_idx = 0;

uint32_t nvn_vk_current_image_idx(void)
{
    return g_last_sc_idx;
}

int nvn_vk_present(void)
{
    if (!g_initialized && !nvn_vk_init())
        return 0;

    {
        extern void nvn_replay_end_frame(void);
        nvn_replay_end_frame();
    }

    Frame *f = &g_frames[g_frame_idx % FRAMES_IN_FLIGHT];

    /* wait for this frame slot to be free */
    vkWaitForFences(g_device, 1, &f->fence, VK_TRUE, UINT64_MAX);
    vkResetFences(g_device, 1, &f->fence);

    /* acquire next swapchain image */
    uint32_t img_idx = 0;
    VkResult r = vkAcquireNextImageKHR(g_device, g_swapchain, UINT64_MAX,
                                        f->img_ready, VK_NULL_HANDLE, &img_idx);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        return nvn_vk_rebuild_swapchain();
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
        fprintf(stderr, "nvn_vk: vkAcquireNextImageKHR failed (%d)\n", (int)r);
        return 0;
    }

    g_last_sc_idx = img_idx;

    /* record: if nvn_replay has drawn, preserve swapchain content; else M1 dark navy clear */
    vkResetCommandBuffer(f->cmd, 0);

    VkCommandBufferBeginInfo bi = {0};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(f->cmd, &bi);

    VkImageMemoryBarrier barr = {0};
    barr.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barr.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barr.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barr.image               = g_sc_images[img_idx];
    barr.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barr.subresourceRange.levelCount = 1;
    barr.subresourceRange.layerCount = 1;

    if (nvn_replay_has_drawn()) {
        if (img_idx == 0) {
            barr.oldLayout     = VK_IMAGE_LAYOUT_GENERAL;
            barr.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            barr.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            barr.dstAccessMask = 0;
            vkCmdPipelineBarrier(f->cmd,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                0, 0, NULL, 0, NULL, 1, &barr);
        } else {
            /* Copy rendered frame from sc_images[0] to sc_images[img_idx] so all 3 swapchain images stay flicker-free */
            barr.oldLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
            barr.newLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barr.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(f->cmd,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, NULL, 0, NULL, 1, &barr);

            VkImageCopy cp = {0};
            cp.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            cp.srcSubresource.layerCount = 1;
            cp.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            cp.dstSubresource.layerCount = 1;
            cp.extent.width  = g_sc_width;
            cp.extent.height = g_sc_height;
            cp.extent.depth  = 1;
            vkCmdCopyImage(f->cmd, g_sc_images[0], VK_IMAGE_LAYOUT_GENERAL,
                           g_sc_images[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);

            barr.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barr.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            barr.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barr.dstAccessMask = 0;
            vkCmdPipelineBarrier(f->cmd,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                0, 0, NULL, 0, NULL, 1, &barr);
        }
        { extern void nvn_replay_mark_frame_presented(void); nvn_replay_mark_frame_presented(); }
    } else {
        /* M1 fallback clear before any draw calls arrive */
        barr.oldLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
        barr.newLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barr.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(f->cmd,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, NULL, 0, NULL, 1, &barr);

        float pulse = (float)(g_total_frames % 120) / 120.0f;
        VkClearColorValue clear_color = {{0.05f, 0.05f + pulse * 0.1f, 0.2f + pulse * 0.3f, 1.0f}};
        VkImageSubresourceRange range = {0};
        range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        range.levelCount = 1;
        range.layerCount = 1;
        vkCmdClearColorImage(f->cmd, g_sc_images[img_idx],
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             &clear_color, 1, &range);

        barr.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barr.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        barr.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barr.dstAccessMask = 0;
        vkCmdPipelineBarrier(f->cmd,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0, 0, NULL, 0, NULL, 1, &barr);
    }

    vkEndCommandBuffer(f->cmd);

    /* submit */
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = {0};
    si.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount   = 1;
    si.pWaitSemaphores      = &f->img_ready;
    si.pWaitDstStageMask    = &wait_stage;
    si.commandBufferCount   = 1;
    si.pCommandBuffers      = &f->cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores    = &f->render_done;
    r = vkQueueSubmit(g_queue, 1, &si, f->fence);
    if (!check(r, "vkQueueSubmit"))
        return 0;

    /* present */
    VkPresentInfoKHR pi = {0};
    pi.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores    = &f->render_done;
    pi.swapchainCount     = 1;
    pi.pSwapchains        = &g_swapchain;
    pi.pImageIndices      = &img_idx;
    r = vkQueuePresentKHR(g_queue, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) {
        nvn_vk_rebuild_swapchain();
    } else if (!check(r, "vkQueuePresentKHR")) {
        return 0;
    }

    g_frame_idx++;
    g_total_frames++;

#ifdef _WIN32
    {
        static int s_uncap = -1;
        if (s_uncap < 0) {
            const char *u = getenv("NVN_UNCAP_FPS");
            s_uncap = (u && strcmp(u, "1") == 0) ? 1 : 0;
        }
        if (!s_uncap) {
            static LARGE_INTEGER s_freq = {0};
            static LONGLONG s_next_qpc = 0;
            if (s_freq.QuadPart == 0) QueryPerformanceFrequency(&s_freq);
            LARGE_INTEGER now_li;
            QueryPerformanceCounter(&now_li);
            LONGLONG now = now_li.QuadPart;
            LONGLONG period = s_freq.QuadPart / 60; /* 16.667 ms/frame */
            if (s_next_qpc == 0) {
                s_next_qpc = now + period;
            } else {
                while (now < s_next_qpc) {
                    double rem_ms = (double)(s_next_qpc - now) * 1000.0 / (double)s_freq.QuadPart;
                    if (rem_ms > 2.0) Sleep((DWORD)(rem_ms - 1.5));
                    else SwitchToThread();
                    QueryPerformanceCounter(&now_li);
                    now = now_li.QuadPart;
                }
                s_next_qpc += period;
                if (now > s_next_qpc + period * 2) {
                    s_next_qpc = now + period;
                }
            }
        }
    }
#endif
    return 1;
}

/* ---------------------------------------------------------------- shutdown */

void nvn_vk_shutdown(void)
{
    if (!g_initialized)
        return;

    if (g_device != VK_NULL_HANDLE)
        vkDeviceWaitIdle(g_device);

    for (int i = 0; i < FRAMES_IN_FLIGHT; i++) {
        Frame *f = &g_frames[i];
        if (f->fence        != VK_NULL_HANDLE) vkDestroyFence(g_device, f->fence, NULL);
        if (f->render_done  != VK_NULL_HANDLE) vkDestroySemaphore(g_device, f->render_done, NULL);
        if (f->img_ready    != VK_NULL_HANDLE) vkDestroySemaphore(g_device, f->img_ready, NULL);
    }
    if (g_cmd_pool != VK_NULL_HANDLE)
        vkDestroyCommandPool(g_device, g_cmd_pool, NULL);

    for (uint32_t i = 0; i < g_sc_count; i++) {
        if (g_sc_views[i] != VK_NULL_HANDLE)
            vkDestroyImageView(g_device, g_sc_views[i], NULL);
    }
    if (g_swapchain != VK_NULL_HANDLE)
        vkDestroySwapchainKHR(g_device, g_swapchain, NULL);

    if (g_device   != VK_NULL_HANDLE) vkDestroyDevice(g_device, NULL);
    if (g_surface  != VK_NULL_HANDLE) vkDestroySurfaceKHR(g_instance, g_surface, NULL);
    if (g_instance != VK_NULL_HANDLE) vkDestroyInstance(g_instance, NULL);

    if (g_vk_dll) {
        FreeLibrary(g_vk_dll);
        g_vk_dll = NULL;
    }

    g_initialized = 0;
    fprintf(stderr, "nvn_vk: shutdown complete\n");
}

uint64_t nvn_vk_frame_count(void)
{
    return g_total_frames;
}
