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

    /* Create default descriptor set layout (binding 0: uniform buffer, binding 1: sampler) */
    VkDescriptorSetLayoutBinding bindings[2] = {0};
    bindings[0].binding         = 0;
    bindings[0].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags      = VK_SHADER_STAGE_ALL_GRAPHICS;

    bindings[1].binding         = 1;
    bindings[1].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo dslci = {0};
    dslci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 2;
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

            /* Destroy cached pipelines */
            for (int i = 0; i < NVN_VK_PIPE_MAX_TOPOLOGIES; i++) {
                if (p->pipelines[i] != VK_NULL_HANDLE) {
                    vkDestroyPipeline(g_vk.device, p->pipelines[i], NULL);
                    p->pipelines[i] = VK_NULL_HANDLE;
                }
            }

            if (p->pipe_layout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(g_vk.device, p->pipe_layout, NULL);
                p->pipe_layout = VK_NULL_HANDLE;
            }
            if (p->desc_layout != VK_NULL_HANDLE) {
                vkDestroyDescriptorSetLayout(g_vk.device, p->desc_layout, NULL);
                p->desc_layout = VK_NULL_HANDLE;
            }
            if (p->vs_module != VK_NULL_HANDLE) {
                vkDestroyShaderModule(g_vk.device, p->vs_module, NULL);
                p->vs_module = VK_NULL_HANDLE;
            }
            if (p->fs_module != VK_NULL_HANDLE) {
                vkDestroyShaderModule(g_vk.device, p->fs_module, NULL);
                p->fs_module = VK_NULL_HANDLE;
            }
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

int nvn_vk_program_set_shaders(void *guest_prog, int count, const void *stage_data) {
    if (!guest_prog) return 0;
    /* Default fallback: initialize program object if not present */
    if (!nvn_vk_program_get(guest_prog)) {
        nvn_vk_program_init(guest_prog);
    }
    (void)count; (void)stage_data;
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

VkPipeline nvn_vk_program_get_pipeline(NvnVkProgram *prog, VkRenderPass pass, uint32_t topology) {
    if (!prog || !g_shader_ready) return VK_NULL_HANDLE;
    if (prog->vs_module == VK_NULL_HANDLE || prog->fs_module == VK_NULL_HANDLE)
        return VK_NULL_HANDLE;

    uint32_t topo_idx = topology < NVN_VK_PIPE_MAX_TOPOLOGIES ? topology : 0;
    if (prog->pipelines[topo_idx] != VK_NULL_HANDLE)
        return prog->pipelines[topo_idx];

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

    /* Empty vertex input (shaders generate coordinates or use attributes) */
    VkPipelineVertexInputStateCreateInfo visci = {0};
    visci.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    /* Input assembly */
    VkPipelineInputAssemblyStateCreateInfo iasci = {0};
    iasci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    iasci.primitiveRestartEnable = VK_FALSE;
    switch (topology) {
    case 0: /* POINTS */
        iasci.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        break;
    case 1: /* LINES */
        iasci.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        break;
    case 2: /* LINE_STRIP */
        iasci.topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        break;
    case 4: /* TRIANGLE_STRIP */
        iasci.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        break;
    case 3: /* TRIANGLES */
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

    /* Color Blending */
    VkPipelineColorBlendAttachmentState cbas = {0};
    cbas.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    cbas.blendEnable    = VK_TRUE;
    cbas.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    cbas.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cbas.colorBlendOp        = VK_BLEND_OP_ADD;
    cbas.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cbas.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    cbas.alphaBlendOp        = VK_BLEND_OP_ADD;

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

    prog->pipelines[topo_idx] = pipe;
    return pipe;
}
