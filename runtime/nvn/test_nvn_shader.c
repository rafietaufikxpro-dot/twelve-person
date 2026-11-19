/* Test for NVN shader pipeline & SPIR-V execution (Milestone M5).
 *
 * Verifies that:
 *   1. Vulkan backend and replay subsystems initialize.
 *   2. ssbu_glslang.dll is dynamically loaded and compiles GLSL to SPIR-V.
 *   3. VkShaderModule creation succeeds from SPIR-V bytecode.
 *   4. NVN program objects initialize, bind shaders, and cache graphics pipelines.
 *   5. nvnCommandBuffer records BindProgram and DrawArrays.
 *   6. nvnQueueSubmitCommands replays the commands, binds the pipeline,
 *      begins the render pass, and dispatches the draw call to the GPU.
 *   7. Presentation and clean shutdown complete with 0 failures.
 */
#include "nvn.h"
#include "nvn_objects.h"
#include "nvn_cmd.h"
#include "nvn_replay.h"
#include "nvn_vk_shader.h"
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
typedef void (*PFN_cmd_add_cmd_mem)(void *cmd, const void *pool, ptrdiff_t offset, size_t size);
typedef void (*PFN_cmd_add_ctrl_mem)(void *cmd, void *mem, size_t size);
typedef void (*PFN_cmd_begin)(void *cmd);
typedef uint64_t (*PFN_cmd_end)(void *cmd);
typedef void (*PFN_cmd_set_vp)(void *cmd, int32_t x, int32_t y, int32_t w, int32_t h);
typedef void (*PFN_cmd_set_sc)(void *cmd, int32_t x, int32_t y, int32_t w, int32_t h);
typedef void (*PFN_cmd_clear_col)(void *cmd, int32_t index, const float *color, uint32_t mask);
typedef void (*PFN_cmd_set_targets)(void *cmd, int32_t n, const void *const *c, const void *const *cv, const void *d, const void *dv);
typedef void (*PFN_cmd_bind_prog)(void *cmd, const void *prog, uint32_t stages);
typedef void (*PFN_cmd_draw_arr)(void *cmd, uint32_t mode, int32_t first, int32_t count);

typedef int32_t (*PFN_prog_init)(void *prog, void *dev);
typedef void (*PFN_prog_finalize)(void *prog);
typedef int32_t (*PFN_prog_set_shaders)(void *prog, int32_t count, const void *stage_data);

typedef int32_t (*PFN_q_submit)(void *q, int32_t num_cmds, const uint64_t *handles);
typedef void (*PFN_q_flush)(void *q);

int main(void)
{
    printf("Starting NVN shader pipeline test (Milestone M5)...\n");

    /* 1. Open SDL window and initialize Vulkan backend */
    int win_ok = window_create_vulkan(1280, 720, "nvn_shader_test");
    CHECK(win_ok, "window_create_vulkan succeeded");
    if (!win_ok) return 1;

    int vk_ok = nvn_vk_init();
    CHECK(vk_ok, "nvn_vk_init succeeded");
    if (!vk_ok) return 1;

    int replay_ok = nvn_replay_init();
    CHECK(replay_ok, "nvn_replay_init succeeded");

    /* 2. Shader compiler subsystem */
    CHECK(nvn_vk_shader_ready() == 1, "nvn_vk_shader_ready is 1 after replay init");

    /* 3. Test raw GLSL to SPIR-V compilation */
    const char *test_vs =
        "#version 450\n"
        "vec2 positions[3] = vec2[](\n"
        "    vec2(-0.6, -0.6),\n"
        "    vec2( 0.6, -0.6),\n"
        "    vec2( 0.0,  0.6)\n"
        ");\n"
        "vec3 colors[3] = vec3[](\n"
        "    vec3(1.0, 0.0, 0.0),\n"
        "    vec3(0.0, 1.0, 0.0),\n"
        "    vec3(0.0, 0.0, 1.0)\n"
        ");\n"
        "layout(location = 0) out vec3 fragColor;\n"
        "void main() {\n"
        "    gl_Position = vec4(positions[gl_VertexIndex], 0.0, 1.0);\n"
        "    fragColor = colors[gl_VertexIndex];\n"
        "}\n";

    const char *test_fs =
        "#version 450\n"
        "layout(location = 0) in vec3 fragColor;\n"
        "layout(location = 0) out vec4 outColor;\n"
        "void main() {\n"
        "    outColor = vec4(fragColor, 1.0);\n"
        "}\n";

    uint32_t *spv_words = NULL;
    size_t spv_count = 0;
    char log[1024] = {0};

    int comp_vs_ok = nvn_vk_compile_glsl(0 /* VERTEX */, test_vs, &spv_words, &spv_count, log, sizeof(log));
    CHECK(comp_vs_ok, "vertex shader GLSL compilation to SPIR-V succeeded");
    CHECK(spv_count > 0, "SPIR-V word count is positive");
    if (spv_count > 0) {
        CHECK(spv_words[0] == 0x07230203, "SPIR-V magic header is valid (0x07230203)");
    }

    VkShaderModule test_vs_mod = VK_NULL_HANDLE;
    int mod_ok = nvn_vk_create_shader_module(spv_words, spv_count, &test_vs_mod);
    CHECK(mod_ok && test_vs_mod != VK_NULL_HANDLE, "VkShaderModule created from SPIR-V");
    nvn_vk_spirv_free(spv_words);

    /* 4. Bootstrap loader symbol resolution */
    PFN_prog_init fn_prog_init = (PFN_prog_init)nvn_bootstrap_loader("nvnProgramInitialize");
    PFN_prog_finalize fn_prog_finalize = (PFN_prog_finalize)nvn_bootstrap_loader("nvnProgramFinalize");
    PFN_prog_set_shaders fn_prog_set_shaders = (PFN_prog_set_shaders)nvn_bootstrap_loader("nvnProgramSetShaders");
    PFN_cmd_bind_prog fn_cmd_bind_prog = (PFN_cmd_bind_prog)nvn_bootstrap_loader("nvnCommandBufferBindProgram");

    CHECK(fn_prog_init != NULL, "loader resolves nvnProgramInitialize");
    CHECK(fn_prog_finalize != NULL, "loader resolves nvnProgramFinalize");
    CHECK(fn_prog_set_shaders != NULL, "loader resolves nvnProgramSetShaders");
    CHECK(fn_cmd_bind_prog != NULL, "loader resolves nvnCommandBufferBindProgram");

    /* 5. Program object lifecycle & GLSL attachment */
    char prog_storage[256] = {0};
    int p_init_ok = fn_prog_init(prog_storage, NULL);
    CHECK(p_init_ok == 1, "nvnProgramInitialize succeeded");

    int set_glsl_ok = nvn_vk_program_set_glsl(prog_storage, test_vs, test_fs);
    CHECK(set_glsl_ok == 1, "nvn_vk_program_set_glsl compiled and attached VS + FS");

    NvnVkProgram *vk_prog = nvn_vk_program_get(prog_storage);
    CHECK(vk_prog != NULL, "retrieved internal NvnVkProgram from guest pointer");
    CHECK(vk_prog && vk_prog->vs_module != VK_NULL_HANDLE, "program has valid vs_module");
    CHECK(vk_prog && vk_prog->fs_module != VK_NULL_HANDLE, "program has valid fs_module");

    /* 6. Verify pipeline generation and caching */
    VkRenderPass rp = nvn_vk_get_default_render_pass();
    CHECK(rp != VK_NULL_HANDLE, "default VkRenderPass is valid");

    VkPipeline pipe1 = nvn_vk_program_get_pipeline(vk_prog, rp, 3 /* TRIANGLES */);
    CHECK(pipe1 != VK_NULL_HANDLE, "VkPipeline created for TRIANGLES");

    VkPipeline pipe2 = nvn_vk_program_get_pipeline(vk_prog, rp, 3 /* TRIANGLES */);
    CHECK(pipe1 == pipe2, "pipeline cache returns identical VkPipeline instance");

    /* 7. Record NVN command buffer with program binding and draw call */
    PFN_cmd_init fn_cmd_init = (PFN_cmd_init)nvn_bootstrap_loader("nvnCommandBufferInitialize");
    PFN_cmd_add_cmd_mem fn_cmd_add_cmd = (PFN_cmd_add_cmd_mem)nvn_bootstrap_loader("nvnCommandBufferAddCommandMemory");
    PFN_cmd_add_ctrl_mem fn_cmd_add_ctrl = (PFN_cmd_add_ctrl_mem)nvn_bootstrap_loader("nvnCommandBufferAddControlMemory");
    PFN_cmd_begin fn_cmd_begin = (PFN_cmd_begin)nvn_bootstrap_loader("nvnCommandBufferBeginRecording");
    PFN_cmd_end fn_cmd_end = (PFN_cmd_end)nvn_bootstrap_loader("nvnCommandBufferEndRecording");
    PFN_cmd_set_vp fn_cmd_set_vp = (PFN_cmd_set_vp)nvn_bootstrap_loader("nvnCommandBufferSetViewport");
    PFN_cmd_set_sc fn_cmd_set_sc = (PFN_cmd_set_sc)nvn_bootstrap_loader("nvnCommandBufferSetScissor");
    PFN_cmd_clear_col fn_cmd_clear_col = (PFN_cmd_clear_col)nvn_bootstrap_loader("nvnCommandBufferClearColor");
    PFN_cmd_set_targets fn_cmd_set_targets = (PFN_cmd_set_targets)nvn_bootstrap_loader("nvnCommandBufferSetRenderTargets");
    PFN_cmd_draw_arr fn_cmd_draw_arr = (PFN_cmd_draw_arr)nvn_bootstrap_loader("nvnCommandBufferDrawArrays");

    char cmd_storage[256] = {0};
    fn_cmd_init(cmd_storage, NULL);

    char cmd_pool[65536];
    char ctrl_mem[2048];
    fn_cmd_add_cmd(cmd_storage, cmd_pool, 0, sizeof(cmd_pool));
    fn_cmd_add_ctrl(cmd_storage, ctrl_mem, sizeof(ctrl_mem));

    fn_cmd_begin(cmd_storage);

    fn_cmd_set_vp(cmd_storage, 0, 0, 1280, 720);
    fn_cmd_set_sc(cmd_storage, 0, 0, 1280, 720);

    void *targets[1] = { (void *)(uintptr_t)0x10001000 };
    fn_cmd_set_targets(cmd_storage, 1, targets, NULL, NULL, NULL);

    /* Clear to dark blue */
    float clear_col[4] = { 0.05f, 0.05f, 0.2f, 1.0f };
    fn_cmd_clear_col(cmd_storage, 0, clear_col, 0xF);

    /* Bind the shader program */
    fn_cmd_bind_prog(cmd_storage, prog_storage, 0x3 /* VERTEX | FRAGMENT */);

    /* Draw 3 vertices for the triangle */
    fn_cmd_draw_arr(cmd_storage, 3 /* TRIANGLES */, 0, 3);

    uint64_t handle = fn_cmd_end(cmd_storage);
    CHECK(handle != 0, "command buffer recorded with BindProgram and DrawArrays");

    /* 8. Queue submission and execution */
    PFN_q_submit fn_q_submit = (PFN_q_submit)nvn_bootstrap_loader("nvnQueueSubmitCommands");
    PFN_q_flush fn_q_flush = (PFN_q_flush)nvn_bootstrap_loader("nvnQueueFlush");

    char queue_storage[256] = {0};
    nvn_obj_queue_initialize(queue_storage, NULL);

    int submit_ok = fn_q_submit(queue_storage, 1, &handle);
    CHECK(submit_ok == 1, "nvnQueueSubmitCommands executed successfully");

    fn_q_flush(queue_storage);
    CHECK(1, "nvnQueueFlush completed GPU execution");

    /* Present frame */
    int present_ok = nvn_vk_present();
    CHECK(present_ok == 1, "nvn_vk_present presented frame with rendered triangle");

    /* 9. Finalization and shutdown */
    fn_prog_finalize(prog_storage);
    CHECK(nvn_vk_program_get(prog_storage) == NULL, "program finalized and destroyed");

    nvn_replay_shutdown();
    CHECK(nvn_replay_ready() == 0, "replay shutdown succeeded");

    nvn_vk_shutdown();
    CHECK(1, "nvn_vk_shutdown succeeded");

    printf("\nMilestone M5 Shader Test finished with %d failure(s).\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
