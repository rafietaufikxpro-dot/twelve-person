/* NVN Vulkan Shader Pipeline Subsystem — Milestone M5.
 *
 * Provides:
 *   - GLSL to SPIR-V compilation via ssbu_glslang.dll
 *   - VkShaderModule creation and lifetime tracking
 *   - NVNprogram object lifecycle and shader attachment
 *   - Pipeline layout and descriptor set layout generation
 *   - Graphics pipeline creation, state configuration, and caching
 *   - Default VkRenderPass and swapchain VkFramebuffer creation
 */
#ifndef NVN_VK_SHADER_H
#define NVN_VK_SHADER_H

#include <stdint.h>
#include <stddef.h>

#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Subsystem Lifecycle */
int  nvn_vk_shader_init(void);
void nvn_vk_shader_shutdown(void);
int  nvn_vk_shader_ready(void);

/* Compile GLSL text into SPIR-V words using ssbu_glslang.dll.
   stage: 0 = Vertex, 1 = Fragment, 5 = Compute.
   Returns 1 on success, 0 on error (error details in log). */
int  nvn_vk_compile_glsl(int stage, const char *src,
                         uint32_t **out_words, size_t *out_count,
                         char *log, size_t log_sz);

/* Free SPIR-V words allocated by ssbu_glslang */
void nvn_vk_spirv_free(uint32_t *words);

/* Create a VkShaderModule from SPIR-V bytecode words. */
int  nvn_vk_create_shader_module(const uint32_t *words, size_t word_count,
                                 VkShaderModule *out_mod);

/* Program object tracking */
#define NVN_VK_PIPE_MAX_TOPOLOGIES 8
#define NVN_VK_PIPE_CACHE_MAX      16

typedef struct NvnVkPipeEntry {
    uint32_t   topo;
    uint32_t   blend_key;
    VkPipeline pipe;
} NvnVkPipeEntry;

typedef struct NvnVkProgram {
    void            *guest_prog;
    uint32_t         id;
    VkShaderModule   vs_module;
    VkShaderModule   fs_module;
    VkDescriptorSetLayout desc_layout;
    VkPipelineLayout pipe_layout;
    VkPipeline       pipelines[NVN_VK_PIPE_MAX_TOPOLOGIES];
    NvnVkPipeEntry   pipe_cache[NVN_VK_PIPE_CACHE_MAX];
    int              pipe_cache_cnt;
    uint64_t         maxwell_vs_data;
    uint64_t         maxwell_fs_data;
    uint64_t         maxwell_vs_ctrl;
    uint64_t         maxwell_fs_ctrl;
    int              maxwell_compiled;
    struct NvnVkProgram *next;
} NvnVkProgram;

/* Program Object Lifecycle */
int           nvn_vk_program_init(void *guest_prog);
void          nvn_vk_program_finalize(void *guest_prog);
int           nvn_vk_program_set_glsl(void *guest_prog, const char *vs_src, const char *fs_src);
int           nvn_vk_program_set_shaders(void *guest_prog, int count, const void *stage_data);
NvnVkProgram* nvn_vk_program_get(void *guest_prog);

/* RenderPass & Framebuffer management */
VkRenderPass  nvn_vk_get_default_render_pass(void);
VkFramebuffer nvn_vk_get_swapchain_framebuffer(uint32_t image_idx);

/* Pipeline retrieval / caching */
void          nvn_vk_set_active_vertex_layout(int32_t na, const uint32_t *attribs,
                                              int32_t ns, const uint64_t *streams);
void          nvn_vk_set_active_blend(int enable, uint8_t src_c, uint8_t dst_c,
                                      uint8_t src_a, uint8_t dst_a, uint8_t eq_c, uint8_t eq_a);
VkPipeline    nvn_vk_program_get_pipeline(NvnVkProgram *prog, VkRenderPass pass, uint32_t topology);

#ifdef __cplusplus
}
#endif

#endif /* NVN_VK_SHADER_H */
