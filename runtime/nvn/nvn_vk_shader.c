/* NVN Vulkan Shader Pipeline Subsystem — Milestone M5.
 *
 * Implements:
 *   - Loading ssbu_glslang.dll dynamically
 *   - Compiling GLSL into SPIR-V words
 *   - Creating VkShaderModule, VkRenderPass, VkFramebuffer, VkPipelineLayout, VkPipeline
 *   - Program registry and lifecycle
 *   - Pipeline caching per topology
 */

#include "nvn_vk_shader.h"
#include "maxwell_to_glsl.h"
#include "nvn_vk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* ---------------------------------------------------------------- Vulkan State Borrowing */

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

extern void nvn_vk_get_state(NvnVkState *out);
extern PFN_vkVoidFunction nvn_vk_get_device_fn(const char *name);

#define LOAD_D(name) static PFN_##name name = NULL
LOAD_D(vkCreateShaderModule);
LOAD_D(vkDestroyShaderModule);
LOAD_D(vkCreateDescriptorSetLayout);
LOAD_D(vkDestroyDescriptorSetLayout);
LOAD_D(vkCreatePipelineLayout);
LOAD_D(vkDestroyPipelineLayout);
LOAD_D(vkCreateRenderPass);
LOAD_D(vkDestroyRenderPass);
LOAD_D(vkCreateFramebuffer);
LOAD_D(vkDestroyFramebuffer);
LOAD_D(vkCreateGraphicsPipelines);
LOAD_D(vkDestroyPipeline);
#undef LOAD_D

/* ---------------------------------------------------------------- glslang function pointers */

typedef int  (*PFN_ssbu_glsl_to_spirv)(int stage, const char *src,
                                       uint32_t **words, size_t *count,
                                       char *log, size_t log_size);
typedef void (*PFN_ssbu_spirv_free)(uint32_t *words);

static HMODULE                 g_glslang_dll       = NULL;
static PFN_ssbu_glsl_to_spirv  g_glsl_to_spirv     = NULL;
static PFN_ssbu_spirv_free     g_spirv_free        = NULL;

/* ---------------------------------------------------------------- Subsystem State */

static NvnVkState    g_vk;
static int           g_shader_ready = 0;
static VkRenderPass  g_default_render_pass = VK_NULL_HANDLE;
static VkFramebuffer g_swapchain_fbs[16]   = {0};
static uint32_t      g_swapchain_fb_count  = 0;

/* Program object linked list */
static NvnVkProgram *g_programs = NULL;
static uint32_t      g_program_next_id = 1;

/* ---------------------------------------------------------------- Helper: Load DLL */

static int load_glslang_dll(void) {
    if (g_glslang_dll) return 1;

    const char *candidates[] = {
        "ssbu_glslang.dll",
        "deps/ssbu_glslang.dll",
        "../deps/ssbu_glslang.dll",
        "D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/ssbu_glslang.dll",
        NULL
    };

    for (int i = 0; candidates[i]; i++) {
        g_glslang_dll = LoadLibraryA(candidates[i]);
        if (g_glslang_dll) break;
    }

    if (!g_glslang_dll) {
        fprintf(stderr, "nvn_vk_shader: could not find ssbu_glslang.dll\n");
        return 0;
    }

    g_glsl_to_spirv = (PFN_ssbu_glsl_to_spirv)GetProcAddress(g_glslang_dll, "ssbu_glsl_to_spirv");
    g_spirv_free    = (PFN_ssbu_spirv_free)GetProcAddress(g_glslang_dll, "ssbu_spirv_free");

    if (!g_glsl_to_spirv || !g_spirv_free) {
        fprintf(stderr, "nvn_vk_shader: ssbu_glslang.dll missing required export symbols\n");
        FreeLibrary(g_glslang_dll);
        g_glslang_dll = NULL;
        return 0;
    }

    return 1;
}

static int load_vk_device_fns(void) {
#define LDF(name) \
    name = (PFN_##name)nvn_vk_get_device_fn(#name); \
    if (!name) { fprintf(stderr, "nvn_vk_shader: missing device fn " #name "\n"); return 0; }

    LDF(vkCreateShaderModule)
    LDF(vkDestroyShaderModule)
    LDF(vkCreateDescriptorSetLayout)
    LDF(vkDestroyDescriptorSetLayout)
    LDF(vkCreatePipelineLayout)
    LDF(vkDestroyPipelineLayout)
    LDF(vkCreateRenderPass)
    LDF(vkDestroyRenderPass)
    LDF(vkCreateFramebuffer)
    LDF(vkDestroyFramebuffer)
    LDF(vkCreateGraphicsPipelines)
    LDF(vkDestroyPipeline)
#undef LDF
    return 1;
}

/* ---------------------------------------------------------------- RenderPass & Framebuffers */

static int create_default_render_pass(void) {
    if (g_default_render_pass != VK_NULL_HANDLE) return 1;

    VkAttachmentDescription color_att = {0};
    color_att.format         = g_vk.sc_format;
    color_att.samples        = VK_SAMPLE_COUNT_1_BIT;
    color_att.loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD; /* preserve previously cleared pixels */
    color_att.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    color_att.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color_att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color_att.initialLayout  = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color_att.finalLayout    = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkAttachmentReference color_ref = {0};
    color_ref.attachment = 0;
    color_ref.layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass = {0};
    subpass.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments    = &color_ref;

    VkSubpassDependency dep = {0};
    dep.srcSubpass    = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass    = 0;
    dep.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.srcAccessMask = 0;
    dep.dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo rpci = {0};
    rpci.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1;
    rpci.pAttachments    = &color_att;
    rpci.subpassCount    = 1;
    rpci.pSubpasses      = &subpass;
    rpci.dependencyCount = 1;
    rpci.pDependencies   = &dep;

    VkResult r = vkCreateRenderPass(g_vk.device, &rpci, NULL, &g_default_render_pass);
    if (r != VK_SUCCESS) {
        fprintf(stderr, "nvn_vk_shader: vkCreateRenderPass failed (%d)\n", (int)r);
        return 0;
    }
    return 1;
}

static int create_swapchain_framebuffers(void) {
    if (!create_default_render_pass()) return 0;

    for (uint32_t i = 0; i < g_vk.sc_count && i < 16; i++) {
        if (g_swapchain_fbs[i] != VK_NULL_HANDLE) {
            vkDestroyFramebuffer(g_vk.device, g_swapchain_fbs[i], NULL);
            g_swapchain_fbs[i] = VK_NULL_HANDLE;
        }

        VkImageView attachments[] = { g_vk.sc_views[i] };

        VkFramebufferCreateInfo fbci = {0};
        fbci.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbci.renderPass      = g_default_render_pass;
        fbci.attachmentCount = 1;
        fbci.pAttachments    = attachments;
        fbci.width           = g_vk.sc_width;
        fbci.height          = g_vk.sc_height;
        fbci.layers          = 1;

        VkResult r = vkCreateFramebuffer(g_vk.device, &fbci, NULL, &g_swapchain_fbs[i]);
        if (r != VK_SUCCESS) {
            fprintf(stderr, "nvn_vk_shader: vkCreateFramebuffer %u failed (%d)\n", i, (int)r);
            return 0;
        }
    }
    g_swapchain_fb_count = g_vk.sc_count;
    return 1;
}

/* ---------------------------------------------------------------- Lifecycle */

int nvn_vk_shader_init(void) {
    if (g_shader_ready) return 1;

    nvn_vk_get_state(&g_vk);
    if (!g_vk.device) {
        fprintf(stderr, "nvn_vk_shader: nvn_vk is not initialized\n");
        return 0;
    }

    if (!load_vk_device_fns()) return 0;
    if (!load_glslang_dll()) return 0;
    if (!create_swapchain_framebuffers()) return 0;

    g_shader_ready = 1;
    fprintf(stderr, "nvn_vk_shader: initialised (M5 shader pipeline)\n");
    return 1;
}

void nvn_vk_shader_shutdown(void) {
    if (!g_shader_ready) return;

    /* Destroy all programs */
    while (g_programs) {
        nvn_vk_program_finalize(g_programs->guest_prog);
    }

    /* Destroy swapchain framebuffers */
    for (uint32_t i = 0; i < g_swapchain_fb_count; i++) {
        if (g_swapchain_fbs[i] != VK_NULL_HANDLE) {
            vkDestroyFramebuffer(g_vk.device, g_swapchain_fbs[i], NULL);
            g_swapchain_fbs[i] = VK_NULL_HANDLE;
        }
    }
    g_swapchain_fb_count = 0;

    /* Destroy render pass */
    if (g_default_render_pass != VK_NULL_HANDLE) {
        vkDestroyRenderPass(g_vk.device, g_default_render_pass, NULL);
        g_default_render_pass = VK_NULL_HANDLE;
    }

    if (g_glslang_dll) {
        FreeLibrary(g_glslang_dll);
        g_glslang_dll   = NULL;
        g_glsl_to_spirv = NULL;
        g_spirv_free    = NULL;
    }

    g_shader_ready = 0;
    fprintf(stderr, "nvn_vk_shader: shutdown\n");
}

int nvn_vk_shader_ready(void) {
    return g_shader_ready;
}

/* ---------------------------------------------------------------- GLSL Compilation & SPIR-V */

int nvn_vk_compile_glsl(int stage, const char *src,
                         uint32_t **out_words, size_t *out_count,
                         char *log, size_t log_sz) {
    if (!g_shader_ready) {
        if (!nvn_vk_shader_init()) return 0;
    }
    if (!g_glsl_to_spirv || !src || !out_words || !out_count) return 0;

    return g_glsl_to_spirv(stage, src, out_words, out_count, log, log_sz);
}

void nvn_vk_spirv_free(uint32_t *words) {
    if (g_spirv_free && words) {
        g_spirv_free(words);
    }
}

int nvn_vk_create_shader_module(const uint32_t *words, size_t word_count,
                                 VkShaderModule *out_mod) {
    if (!g_shader_ready) {
        if (!nvn_vk_shader_init()) return 0;
    }
    if (!words || word_count == 0 || !out_mod) return 0;

    VkShaderModuleCreateInfo smci = {0};
    smci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = word_count * sizeof(uint32_t);
    smci.pCode    = words;

    VkResult r = vkCreateShaderModule(g_vk.device, &smci, NULL, out_mod);
    if (r != VK_SUCCESS) {
        fprintf(stderr, "nvn_vk_shader: vkCreateShaderModule failed (%d)\n", (int)r);
        return 0;
    }
    return 1;
}

/* ---------------------------------------------------------------- Program Lifecycle */

int nvn_vk_program_init(void *guest_prog) {
    if (!guest_prog) return 0;
    if (!g_shader_ready) {
        if (!nvn_vk_shader_init()) return 0;
    }

    NvnVkProgram *prog = nvn_vk_program_get(guest_prog);
    if (prog) return 1;

    prog = (NvnVkProgram *)calloc(1, sizeof(NvnVkProgram));
    if (!prog) return 0;

    prog->guest_prog = guest_prog;
    prog->id         = g_program_next_id++;

    /* Create default descriptor set layout (binding 0: UBO dyn, binding 1: uTex0, binding 2: SSBO dyn, bindings 3..5: uTex1..uTex3) */
    VkDescriptorSetLayoutBinding bindings[6] = {0};
    bindings[0].binding         = 0;
    bindings[0].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags      = VK_SHADER_STAGE_ALL_GRAPHICS;

    bindings[1].binding         = 1;
    bindings[1].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;

    bindings[2].binding         = 2;
    bindings[2].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
    bindings[2].descriptorCount = 1;
    bindings[2].stageFlags      = VK_SHADER_STAGE_ALL_GRAPHICS;

    for (uint32_t ti = 0; ti < 3u; ti++) {
        bindings[3u + ti].binding         = 3u + ti;
        bindings[3u + ti].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[3u + ti].descriptorCount = 1;
        bindings[3u + ti].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    }

    VkDescriptorSetLayoutCreateInfo dslci = {0};
    dslci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 6;
    dslci.pBindings    = bindings;

    vkCreateDescriptorSetLayout(g_vk.device, &dslci, NULL, &prog->desc_layout);

    /* Create pipeline layout */
    VkPipelineLayoutCreateInfo plci = {0};
    plci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount         = prog->desc_layout != VK_NULL_HANDLE ? 1 : 0;
    plci.pSetLayouts            = &prog->desc_layout;

    vkCreatePipelineLayout(g_vk.device, &plci, NULL, &prog->pipe_layout);

    prog->next = g_programs;
    g_programs = prog;
    return 1;
}

void nvn_vk_program_finalize(void *guest_prog) {
    if (!guest_prog) return;

    NvnVkProgram **curr = &g_programs;
    while (*curr) {
        if ((*curr)->guest_prog == guest_prog) {
            NvnVkProgram *p = *curr;
            *curr = p->next;
            /* Note: pipe_layout, desc_layout, fallback/cached shader modules, and
               in-flight pipelines may be shared across programs or active on the GPU.
               Just unlink and free the wrapper struct safely. */
            free(p);
            return;
        }
        curr = &(*curr)->next;
    }
}

NvnVkProgram* nvn_vk_program_get(void *guest_prog) {
    if (!guest_prog) return NULL;
    for (NvnVkProgram *p = g_programs; p; p = p->next) {
        if (p->guest_prog == guest_prog)
            return p;
    }
    return NULL;
}

int nvn_vk_program_set_glsl(void *guest_prog, const char *vs_src, const char *fs_src) {
    if (!guest_prog) return 0;
    NvnVkProgram *prog = nvn_vk_program_get(guest_prog);
    if (!prog) {
        if (!nvn_vk_program_init(guest_prog)) return 0;
        prog = nvn_vk_program_get(guest_prog);
    }
    if (!prog) return 0;

    /* Invalidate previously cached pipelines */
    for (int i = 0; i < NVN_VK_PIPE_MAX_TOPOLOGIES; i++) {
        if (prog->pipelines[i] != VK_NULL_HANDLE) {
            vkDestroyPipeline(g_vk.device, prog->pipelines[i], NULL);
            prog->pipelines[i] = VK_NULL_HANDLE;
        }
    }

    char log[1024];

    /* Compile Vertex Shader */
    if (vs_src) {
        if (prog->vs_module != VK_NULL_HANDLE) {
            vkDestroyShaderModule(g_vk.device, prog->vs_module, NULL);
            prog->vs_module = VK_NULL_HANDLE;
        }
        uint32_t *vs_words = NULL;
        size_t vs_count = 0;
        if (!nvn_vk_compile_glsl(0 /* VERTEX */, vs_src, &vs_words, &vs_count, log, sizeof(log))) {
            fprintf(stderr, "nvn_vk_shader: Vertex shader compile failed:\n%s\n", log);
            return 0;
        }
        if (!nvn_vk_create_shader_module(vs_words, vs_count, &prog->vs_module)) {
            nvn_vk_spirv_free(vs_words);
            return 0;
        }
        nvn_vk_spirv_free(vs_words);
    }

    /* Compile Fragment Shader */
    if (fs_src) {
        if (prog->fs_module != VK_NULL_HANDLE) {
            vkDestroyShaderModule(g_vk.device, prog->fs_module, NULL);
            prog->fs_module = VK_NULL_HANDLE;
        }
        uint32_t *fs_words = NULL;
        size_t fs_count = 0;
        if (!nvn_vk_compile_glsl(1 /* FRAGMENT */, fs_src, &fs_words, &fs_count, log, sizeof(log))) {
            fprintf(stderr, "nvn_vk_shader: Fragment shader compile failed:\n%s\n", log);
            return 0;
        }
        if (!nvn_vk_create_shader_module(fs_words, fs_count, &prog->fs_module)) {
            nvn_vk_spirv_free(fs_words);
            return 0;
        }
        nvn_vk_spirv_free(fs_words);
    }

    return 1;
}

static VkShaderModule g_fallback_vs_mod = VK_NULL_HANDLE;
static VkShaderModule g_fallback_fs_mod = VK_NULL_HANDLE;

int nvn_vk_program_set_shaders(void *guest_prog, int count, const void *stage_data) {
    if (!guest_prog) return 0;
    static int s_logged = 0;
    if (stage_data && count > 0 && s_logged < 20) {
        typedef struct { uint64_t data; uint64_t control; uint64_t reserved; } NvnShaderDataRaw;
        const NvnShaderDataRaw *sd = (const NvnShaderDataRaw *)stage_data;
        fprintf(stderr, "nvn_vk_shader: SetShaders[%d] count=%d", s_logged, count);
        for (int i = 0; i < count && i < 6; i++) {
            const uint32_t *sph = sd[i].data ? (const uint32_t *)(uintptr_t)sd[i].data : NULL;
            uint32_t w0 = sph ? sph[0] : 0;
            uint32_t stg = (w0 >> 10) & 0xf; /* Maxwell SPH shader type: 1=VS, 5=FS */
            fprintf(stderr, " [i=%d data=0x%llx ctrl=0x%llx sph0=0x%08x stg=%u]",
                    i, (unsigned long long)sd[i].data, (unsigned long long)sd[i].control, w0, stg);
        }
        fprintf(stderr, "\n");
        if (s_logged == 0 && count >= 2 && sd[0].data && sd[1].data) {
            FILE *f0 = fopen("dump_shader0_vs.bin", "wb");
            if (f0) { fwrite((const void *)(uintptr_t)sd[0].data, 1, 4096, f0); fclose(f0); }
            FILE *f1 = fopen("dump_shader0_fs.bin", "wb");
            if (f1) { fwrite((const void *)(uintptr_t)sd[1].data, 1, 4096, f1); fclose(f1); }
        }
        s_logged++;
    }
    NvnVkProgram *prog = nvn_vk_program_get(guest_prog);
    if (!prog) {
        if (!nvn_vk_program_init(guest_prog)) return 0;
        prog = nvn_vk_program_get(guest_prog);
    }
    if (!prog) return 0;
    if (stage_data && count >= 2) {
        typedef struct { uint64_t data; uint64_t control; uint64_t reserved; } NvnShaderDataRaw;
        const NvnShaderDataRaw *sd = (const NvnShaderDataRaw *)stage_data;
        extern uint64_t g_guest_base;
        prog->maxwell_vs_data  = sd[0].data;
        prog->maxwell_fs_data  = sd[1].data;
        prog->maxwell_vs_ctrl  = (sd[0].control && sd[0].control < 0x1400000000ULL) ? (sd[0].control + g_guest_base) : sd[0].control;
        prog->maxwell_fs_ctrl  = (sd[1].control && sd[1].control < 0x1400000000ULL) ? (sd[1].control + g_guest_base) : sd[1].control;
        prog->maxwell_compiled = 0;
    }
    if (prog->vs_module == VK_NULL_HANDLE && g_shader_ready) {
        if (g_fallback_vs_mod == VK_NULL_HANDLE) {
            static const char *k_fallback_vs =
                "#version 450\n"
                "layout(location = 0) out vec2 vUV;\n"
                "void main() {\n"
                "    vec2 pos[3] = vec2[](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));\n"
                "    vec2 p = pos[gl_VertexIndex % 3];\n"
                "    vUV = p * 0.5 + 0.5;\n"
                "    gl_Position = vec4(p, 0.0, 1.0);\n"
                "}\n";
            static const char *k_fallback_fs =
                "#version 450\n"
                "layout(location = 0) in vec2 vUV;\n"
                "layout(binding = 0) uniform UBO { mat4 uMVP; vec4 uColor; };\n"
                "layout(binding = 1) uniform sampler2D uTex;\n"
                "layout(location = 0) out vec4 outColor;\n"
                "void main() {\n"
                "    vec4 tex = texture(uTex, vUV);\n"
                "    outColor = (tex.a > 0.001) ? tex : vec4(0.12, 0.22, 0.42, 1.0);\n"
                "}\n";
            uint32_t *w = NULL; size_t n = 0; char log[256];
            if (g_glsl_to_spirv && g_glsl_to_spirv(0, k_fallback_vs, &w, &n, log, sizeof(log))) {
                nvn_vk_create_shader_module(w, n, &g_fallback_vs_mod);
                g_spirv_free(w);
            }
            w = NULL; n = 0;
            if (g_glsl_to_spirv && g_glsl_to_spirv(1, k_fallback_fs, &w, &n, log, sizeof(log))) {
                nvn_vk_create_shader_module(w, n, &g_fallback_fs_mod);
                g_spirv_free(w);
            }
        }
        prog->vs_module = g_fallback_vs_mod;
        prog->fs_module = g_fallback_fs_mod;
    }
    return 1;
}

/* ---------------------------------------------------------------- Pipeline Creation & Caching */

VkRenderPass nvn_vk_get_default_render_pass(void) {
    if (!g_shader_ready) {
        if (!nvn_vk_shader_init()) return VK_NULL_HANDLE;
    }
    return g_default_render_pass;
}

VkFramebuffer nvn_vk_get_swapchain_framebuffer(uint32_t image_idx) {
    if (!g_shader_ready) {
        if (!nvn_vk_shader_init()) return VK_NULL_HANDLE;
    }
    if (image_idx >= g_swapchain_fb_count) return VK_NULL_HANDLE;
    return g_swapchain_fbs[image_idx];
}

static int32_t  g_active_va_cnt = 0;
static uint32_t g_active_va[16];
static int32_t  g_active_vs_cnt = 0;
static uint64_t g_active_vs[8];

void nvn_vk_set_active_vertex_layout(int32_t na, const uint32_t *attribs,
                                     int32_t ns, const uint64_t *streams) {
    g_active_va_cnt = (na > 16) ? 16 : (na < 0 ? 0 : na);
    if (g_active_va_cnt > 0 && attribs) memcpy(g_active_va, attribs, (size_t)g_active_va_cnt * 4);
    g_active_vs_cnt = (ns > 8) ? 8 : (ns < 0 ? 0 : ns);
    if (g_active_vs_cnt > 0 && streams) memcpy(g_active_vs, streams, (size_t)g_active_vs_cnt * 8);
}

static VkFormat nvn_vattrib_fmt_to_vk(uint32_t fmt) {
    switch (fmt) {
        case 22: return VK_FORMAT_R32G32_SFLOAT;
        case 34: return VK_FORMAT_R32G32B32_SFLOAT;
        case 52: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case 56: return VK_FORMAT_R8G8B8A8_UNORM;
        case 42: return VK_FORMAT_R16G16_SFLOAT;
        case 65: return VK_FORMAT_R16G16B16A16_SFLOAT;
        default: return VK_FORMAT_R32G32B32_SFLOAT;
    }
}

static int     g_blend_enable = 1;
static uint8_t g_blend_src_c = 5, g_blend_dst_c = 6, g_blend_src_a = 2, g_blend_dst_a = 1;
static uint8_t g_blend_eq_c = 1, g_blend_eq_a = 1;

void nvn_vk_set_active_blend(int enable, uint8_t src_c, uint8_t dst_c,
                             uint8_t src_a, uint8_t dst_a, uint8_t eq_c, uint8_t eq_a) {
    g_blend_enable = enable ? 1 : 0;
    g_blend_src_c = src_c ? src_c : 5;
    g_blend_dst_c = dst_c ? dst_c : 6;
    g_blend_src_a = src_a ? src_a : 2;
    g_blend_dst_a = dst_a ? dst_a : 1;
    g_blend_eq_c  = eq_c  ? eq_c  : 1;
    g_blend_eq_a  = eq_a  ? eq_a  : 1;
}

static VkBlendFactor nvn_blend_factor_to_vk(uint8_t f) {
    switch (f) {
        case 1:  return VK_BLEND_FACTOR_ZERO;
        case 2:  return VK_BLEND_FACTOR_ONE;
        case 3:  return VK_BLEND_FACTOR_SRC_COLOR;
        case 4:  return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 5:  return VK_BLEND_FACTOR_SRC_ALPHA;
        case 6:  return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case 7:  return VK_BLEND_FACTOR_DST_ALPHA;
        case 8:  return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case 9:  return VK_BLEND_FACTOR_DST_COLOR;
        case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        case 17: return VK_BLEND_FACTOR_CONSTANT_COLOR;
        case 18: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
        case 19: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
        case 20: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
        default: return VK_BLEND_FACTOR_ONE;
    }
}

static VkBlendOp nvn_blend_op_to_vk(uint8_t op) {
    switch (op) {
        case 2:  return VK_BLEND_OP_SUBTRACT;
        case 3:  return VK_BLEND_OP_REVERSE_SUBTRACT;
        case 4:  return VK_BLEND_OP_MIN;
        case 5:  return VK_BLEND_OP_MAX;
        case 1:
        default: return VK_BLEND_OP_ADD;
    }
}

VkPipeline nvn_vk_program_get_pipeline(NvnVkProgram *prog, VkRenderPass pass, uint32_t topology) {
    if (!prog || !g_shader_ready) return VK_NULL_HANDLE;

    /* M10.3: Lazy Maxwell SASS -> GLSL 450 -> SPIR-V compile ONLY when actually drawn */
    if (!prog->maxwell_compiled && prog->maxwell_vs_data && prog->maxwell_fs_data && g_glsl_to_spirv) {
        prog->maxwell_compiled = 1;
        typedef struct { uint64_t key; int stage; VkShaderModule mod; } M10Cache;
        static M10Cache s_m10_cache[2048];
        static int s_m10_cnt = 0;
        static char glsl_tmp[65536];
        uint64_t keys[2]  = { prog->maxwell_vs_data, prog->maxwell_fs_data };
        uint64_t ctrls[2] = { prog->maxwell_vs_ctrl, prog->maxwell_fs_ctrl };
        VkShaderModule mods[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
        for (int st = 0; st < 2; st++) {
            int found = -1;
            for (int ci = 0; ci < s_m10_cnt; ci++) {
                if (s_m10_cache[ci].key == keys[st] && s_m10_cache[ci].stage == st) {
                    found = ci; break;
                }
            }
            if (found >= 0) {
                mods[st] = s_m10_cache[found].mod;
            } else {
                VkShaderModule m = VK_NULL_HANDLE;
                if (getenv("DUMP_UI_GLSL") && prog->id == 4255 && st == 1 && ctrls[st]) {
                    const uint8_t *cb = (const uint8_t *)(uintptr_t)ctrls[st];
                    const uint8_t *db = (const uint8_t *)(uintptr_t)keys[st];
                    uint32_t magic_c = 0, c1_off = 0, code_sz = 0;
                    memcpy(&magic_c, cb, 4);
                    memcpy(&c1_off, cb + 0x700, 4);
                    memcpy(&code_sz, cb + 0x704, 4);
                    fprintf(stderr, "  [M28 CTRL prog=4255 st=1] magic=0x%08x c1_off=0x%x code_sz=0x%x\n",
                            magic_c, c1_off, code_sz);
                    if (db && c1_off > 0 && c1_off < 0x100000u) {
                        float f0[4] = {0}, f3[4] = {0};
                        memcpy(f0, db + c1_off, 16);
                        memcpy(f3, db + 0x30u + c1_off, 16);
                        fprintf(stderr, "    data+c1: (%.6g, %.6g, %.6g, %.6g) | data+0x30+c1: (%.6g, %.6g, %.6g, %.6g)\n",
                                f0[0], f0[1], f0[2], f0[3], f3[0], f3[1], f3[2], f3[3]);
                    }
                }
                if (maxwell_to_glsl_ex((const void *)(uintptr_t)keys[st], 16384,
                                       (const void *)(uintptr_t)ctrls[st], st, glsl_tmp, sizeof(glsl_tmp))) {
                    if (getenv("DUMP_UI_GLSL") && (prog->id == 14 || prog->id == 28 || prog->id == 29 || prog->id == 55 || prog->id == 58 || prog->id == 4255 || prog->id == 4257 || prog->id == 4270 || (st == 0 && s_m10_cnt < 10))) {
                        char fn[64];
                        snprintf(fn, sizeof(fn), "dump_prog_%u_st%d.glsl", prog->id, st);
                        FILE *fg = fopen(fn, "wb");
                        if (fg) { fwrite(glsl_tmp, 1, strlen(glsl_tmp), fg); fclose(fg); }
                        if ((prog->id == 55 || prog->id == 58) && st == 0) {
                            char bfn[64];
                            snprintf(bfn, sizeof(bfn), "dump_prog_%u_st0.bin", prog->id);
                            FILE *fb = fopen(bfn, "wb");
                            if (fb) { fwrite((const void *)(uintptr_t)keys[st], 1, 2048, fb); fclose(fb); }
                        }
                    }
                    uint32_t *w = NULL; size_t nw = 0; char log[256];
                    if (g_glsl_to_spirv(st, glsl_tmp, &w, &nw, log, sizeof(log))) {
                        nvn_vk_create_shader_module(w, nw, &m);
                    } else {
                        fprintf(stderr, "nvn_vk_shader: glslang FAILED prog=%u stage=%d: %s\n", prog->id, st, log);
                    }
                    if (w) g_spirv_free(w);
                } else if (getenv("DUMP_UI_GLSL")) {
                    fprintf(stderr, "nvn_vk_shader: maxwell_to_glsl FAILED prog=%u stage=%d\n", prog->id, st);
                }
                if (s_m10_cnt < 2048) {
                    s_m10_cache[s_m10_cnt].key   = keys[st];
                    s_m10_cache[s_m10_cnt].stage = st;
                    s_m10_cache[s_m10_cnt].mod   = m;
                    s_m10_cnt++;
                }
                mods[st] = m;
            }
        }
        if (mods[0] != VK_NULL_HANDLE && mods[1] != VK_NULL_HANDLE) {
            prog->vs_module = mods[0];
            prog->fs_module = mods[1];
            static int s_lazy_ok = 0;
            if (++s_lazy_ok <= 10) {
                fprintf(stderr, "nvn_vk_shader: M10.3 LAZY compiled REAL Maxwell VS+FS (#%d, cache=%d)\n",
                        s_lazy_ok, s_m10_cnt);
            }
        }
    }

    if (prog->vs_module == VK_NULL_HANDLE || prog->fs_module == VK_NULL_HANDLE)
        return VK_NULL_HANDLE;

    uint32_t topo_idx = topology < NVN_VK_PIPE_MAX_TOPOLOGIES ? topology : 0;
    uint32_t bkey = (uint32_t)(g_blend_enable & 1) |
                    ((uint32_t)(g_blend_src_c & 0x1f) << 1) |
                    ((uint32_t)(g_blend_dst_c & 0x1f) << 6) |
                    ((uint32_t)(g_blend_src_a & 0x1f) << 11) |
                    ((uint32_t)(g_blend_dst_a & 0x1f) << 16) |
                    ((uint32_t)(g_blend_eq_c  & 0x7)  << 21) |
                    ((uint32_t)(g_blend_eq_a  & 0x7)  << 24);
    for (int i = 0; i < prog->pipe_cache_cnt; i++) {
        if (prog->pipe_cache[i].topo == topo_idx && prog->pipe_cache[i].blend_key == bkey)
            return prog->pipe_cache[i].pipe;
    }

    /* Shader stages */
    VkPipelineShaderStageCreateInfo stages[2] = {0};
    stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = prog->vs_module;
    stages[0].pName  = "main";

    stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = prog->fs_module;
    stages[1].pName  = "main";

    /* M9.3: Dynamic Vertex Input from NVN VertexAttribState & VertexStreamState */
    VkVertexInputBindingDescription   vbinds[8];
    VkVertexInputAttributeDescription vattrs[16];
    uint32_t nbinds = 0, nattrs = 0;
    for (int32_t i = 0; i < g_active_vs_cnt && i < 8; i++) {
        uint32_t stride = (uint32_t)(g_active_vs[i] & 0xffffffffu);
        uint32_t div    = (uint32_t)(g_active_vs[i] >> 32);
        if (stride == 0) continue;
        vbinds[nbinds].binding   = (uint32_t)i;
        vbinds[nbinds].stride    = stride;
        vbinds[nbinds].inputRate = div ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
        nbinds++;
    }
    if (nbinds > 0) {
        for (int32_t i = 0; i < g_active_va_cnt && i < 16; i++) {
            uint32_t a = g_active_va[i];
            uint32_t fmt  = a & 0xffu;
            uint32_t off  = (a >> 8) & 0xffffu;
            uint32_t strm = (a >> 24) & 0xffu;
            if (fmt == 0 || strm >= (uint32_t)g_active_vs_cnt) continue;
            vattrs[nattrs].location = (uint32_t)i;
            vattrs[nattrs].binding  = strm;
            vattrs[nattrs].format   = nvn_vattrib_fmt_to_vk(fmt);
            vattrs[nattrs].offset   = off;
            nattrs++;
        }
    }
    VkPipelineVertexInputStateCreateInfo visci = {0};
    visci.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    visci.vertexBindingDescriptionCount   = nbinds;
    visci.pVertexBindingDescriptions      = nbinds ? vbinds : NULL;
    visci.vertexAttributeDescriptionCount = nattrs;
    visci.pVertexAttributeDescriptions    = nattrs ? vattrs : NULL;

    /* Input assembly */
    VkPipelineInputAssemblyStateCreateInfo iasci = {0};
    iasci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    iasci.primitiveRestartEnable = VK_FALSE;
    switch (topology) {
    case 0: /* NVN_DRAW_PRIMITIVE_POINTS */
        iasci.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        break;
    case 1: /* NVN_DRAW_PRIMITIVE_LINES */
        iasci.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        break;
    case 3: /* NVN_DRAW_PRIMITIVE_LINE_STRIP */
        iasci.topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        break;
    case 5: /* NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP */
        iasci.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        break;
    case 4: /* NVN_DRAW_PRIMITIVE_TRIANGLES */
    default:
        iasci.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        break;
    }

    /* Dynamic viewport and scissor */
    VkPipelineViewportStateCreateInfo vsci = {0};
    vsci.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vsci.viewportCount = 1;
    vsci.scissorCount  = 1;

    VkDynamicState dyn_states[] = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR
    };
    VkPipelineDynamicStateCreateInfo dsci = {0};
    dsci.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dsci.dynamicStateCount = 2;
    dsci.pDynamicStates    = dyn_states;

    /* Rasterizer */
    VkPipelineRasterizationStateCreateInfo rsci = {0};
    rsci.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rsci.polygonMode = VK_POLYGON_MODE_FILL;
    rsci.cullMode    = VK_CULL_MODE_NONE;
    rsci.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rsci.lineWidth   = 1.0f;

    /* Multisampling */
    VkPipelineMultisampleStateCreateInfo msci = {0};
    msci.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    msci.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    /* Color Blending (per-draw NVN BlendState + ColorState) */
    VkPipelineColorBlendAttachmentState cbas = {0};
    cbas.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    cbas.blendEnable    = g_blend_enable ? VK_TRUE : VK_FALSE;
    cbas.srcColorBlendFactor = nvn_blend_factor_to_vk(g_blend_src_c);
    cbas.dstColorBlendFactor = nvn_blend_factor_to_vk(g_blend_dst_c);
    cbas.colorBlendOp        = nvn_blend_op_to_vk(g_blend_eq_c);
    cbas.srcAlphaBlendFactor = nvn_blend_factor_to_vk(g_blend_src_a);
    cbas.dstAlphaBlendFactor = nvn_blend_factor_to_vk(g_blend_dst_a);
    cbas.alphaBlendOp        = nvn_blend_op_to_vk(g_blend_eq_a);

    VkPipelineColorBlendStateCreateInfo cbsci = {0};
    cbsci.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cbsci.attachmentCount = 1;
    cbsci.pAttachments    = &cbas;

    /* Graphics pipeline create */
    VkGraphicsPipelineCreateInfo gpci = {0};
    gpci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount          = 2;
    gpci.pStages             = stages;
    gpci.pVertexInputState   = &visci;
    gpci.pInputAssemblyState = &iasci;
    gpci.pViewportState      = &vsci;
    gpci.pRasterizationState = &rsci;
    gpci.pMultisampleState   = &msci;
    gpci.pColorBlendState    = &cbsci;
    gpci.pDynamicState       = &dsci;
    gpci.layout              = prog->pipe_layout;
    gpci.renderPass          = (pass != VK_NULL_HANDLE) ? pass : g_default_render_pass;
    gpci.subpass             = 0;

    VkPipeline pipe = VK_NULL_HANDLE;
    VkResult r = vkCreateGraphicsPipelines(g_vk.device, VK_NULL_HANDLE, 1, &gpci, NULL, &pipe);
    if (r != VK_SUCCESS) {
        fprintf(stderr, "nvn_vk_shader: vkCreateGraphicsPipelines failed (%d)\n", (int)r);
        return VK_NULL_HANDLE;
    }

    if (prog->pipe_cache_cnt < NVN_VK_PIPE_CACHE_MAX) {
        prog->pipe_cache[prog->pipe_cache_cnt].topo = topo_idx;
        prog->pipe_cache[prog->pipe_cache_cnt].blend_key = bkey;
        prog->pipe_cache[prog->pipe_cache_cnt].pipe = pipe;
        prog->pipe_cache_cnt++;
    }
    prog->pipelines[topo_idx] = pipe;
    return pipe;
}
