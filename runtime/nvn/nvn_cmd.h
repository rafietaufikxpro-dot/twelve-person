/* NVN command buffer recording and state tracking (Milestone M3).
 *
 * Implements recording of guest GPU commands into an internal command
 * stream, tracking state modifications (viewports, scissors, render targets,
 * states, binds), and creating immutable NVNcommandHandle tokens on EndRecording.
 */
#ifndef NVN_CMD_H
#define NVN_CMD_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum NvnOp {
    NVN_OP_NOP = 0,
    NVN_OP_SET_VIEWPORT,
    NVN_OP_SET_VIEWPORTS,
    NVN_OP_SET_SCISSOR,
    NVN_OP_SET_SCISSORS,
    NVN_OP_SET_DEPTH_RANGE,
    NVN_OP_SET_DEPTH_RANGES,
    NVN_OP_SET_BLEND_COLOR,
    NVN_OP_SET_STENCIL_REF,
    NVN_OP_SET_STENCIL_MASK,
    NVN_OP_SET_STENCIL_VALUE_MASK,
    NVN_OP_SET_POINT_SIZE,
    NVN_OP_SET_LINE_WIDTH,
    NVN_OP_SET_POLYGON_OFFSET_CLAMP,
    NVN_OP_SET_RASTERIZER_DISCARD,
    NVN_OP_SET_DEPTH_CLAMP,
    NVN_OP_SET_PRIMITIVE_RESTART,
    NVN_OP_SET_SAMPLE_MASK,
    NVN_OP_SET_RENDER_TARGETS,
    NVN_OP_SET_TEXTURE_POOL,
    NVN_OP_SET_SAMPLER_POOL,

    /* State binds */
    NVN_OP_BIND_PROGRAM,
    NVN_OP_BIND_BLEND_STATE,
    NVN_OP_BIND_CHANNEL_MASK_STATE,
    NVN_OP_BIND_COLOR_STATE,
    NVN_OP_BIND_DEPTH_STENCIL_STATE,
    NVN_OP_BIND_MULTISAMPLE_STATE,
    NVN_OP_BIND_POLYGON_STATE,
    NVN_OP_BIND_VERTEX_ATTRIB_STATE,
    NVN_OP_BIND_VERTEX_STREAM_STATE,

    /* Resource binds */
    NVN_OP_BIND_VERTEX_BUFFER,
    NVN_OP_BIND_VERTEX_BUFFERS,
    NVN_OP_BIND_UNIFORM_BUFFER,
    NVN_OP_BIND_UNIFORM_BUFFERS,
    NVN_OP_BIND_STORAGE_BUFFER,
    NVN_OP_BIND_STORAGE_BUFFERS,
    NVN_OP_BIND_TEXTURE,
    NVN_OP_BIND_TEXTURES,
    NVN_OP_BIND_SEPARATE_TEXTURE,
    NVN_OP_BIND_SEPARATE_SAMPLER,

    /* Clears & Transfers */
    NVN_OP_CLEAR_COLOR,
    NVN_OP_CLEAR_DEPTH_STENCIL,
    NVN_OP_CLEAR_BUFFER,
    NVN_OP_COPY_BUFFER_TO_BUFFER,
    NVN_OP_COPY_BUFFER_TO_TEXTURE,
    NVN_OP_COPY_TEXTURE_TO_BUFFER,
    NVN_OP_COPY_TEXTURE_TO_TEXTURE,
    NVN_OP_UPDATE_UNIFORM_BUFFER,
    NVN_OP_BARRIER,

    /* Draws & Dispatches */
    NVN_OP_DRAW_ARRAYS,
    NVN_OP_DRAW_ARRAYS_INSTANCED,
    NVN_OP_DRAW_ELEMENTS,
    NVN_OP_DRAW_ELEMENTS_BASE_VERTEX,
    NVN_OP_DRAW_ELEMENTS_INSTANCED,
    NVN_OP_DISPATCH_COMPUTE,

    /* Command calls */
    NVN_OP_CALL_COMMANDS,
    NVN_OP_COPY_COMMANDS
} NvnOp;

#pragma pack(push, 1)

typedef struct NvnCmdHeader {
    uint16_t op;
    uint16_t size; /* total bytes including header */
} NvnCmdHeader;

typedef struct NvnCmdViewport {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} NvnCmdViewport;

typedef struct NvnCmdScissor {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} NvnCmdScissor;

typedef struct NvnCmdClearColor {
    int32_t index;
    float color[4];
    uint32_t mask;
} NvnCmdClearColor;

typedef struct NvnCmdClearDepthStencil {
    float depth;
    uint32_t depth_mask;
    int32_t stencil;
    uint32_t stencil_mask;
} NvnCmdClearDepthStencil;

typedef struct NvnCmdBlendColor {
    float color[4];
} NvnCmdBlendColor;

typedef struct NvnCmdDepthRange {
    float near_val;
    float far_val;
} NvnCmdDepthRange;

typedef struct NvnCmdScalarFloat {
    float value;
} NvnCmdScalarFloat;

typedef struct NvnCmdScalarInt {
    int32_t value;
} NvnCmdScalarInt;

typedef struct NvnCmdScalarUint64 {
    uint64_t value;
} NvnCmdScalarUint64;

typedef struct NvnCmdRenderTargets {
    int32_t num_colors;
    uint64_t color_targets[8];
    uint64_t depth_target;
} NvnCmdRenderTargets;

typedef struct NvnCmdBindProgram {
    uint64_t program;
    uint32_t stages;
} NvnCmdBindProgram;

typedef struct NvnCmdBindBuffer {
    int32_t index;
    uint64_t buffer;
    uint64_t offset;
    uint64_t size;
} NvnCmdBindBuffer;

typedef struct NvnCmdBindStageBuffer {
    uint32_t stage;
    int32_t index;
    uint64_t buffer;
    uint64_t offset;
    uint64_t size;
} NvnCmdBindStageBuffer;

typedef struct NvnCmdBindStageTexture {
    uint32_t stage;
    int32_t index;
    uint64_t texture;
} NvnCmdBindStageTexture;

typedef struct NvnCmdDrawArrays {
    uint32_t mode;
    int32_t first;
    int32_t count;
    int32_t instance_count;
} NvnCmdDrawArrays;

typedef struct NvnCmdDrawElements {
    uint32_t mode;
    uint32_t type;
    int32_t count;
    uint64_t indices;
    int32_t base_vertex;
    int32_t instance_count;
} NvnCmdDrawElements;

typedef struct NvnCmdBarrier {
    uint32_t flags;
} NvnCmdBarrier;

typedef struct NvnCmdCall {
    uint64_t handle;
    int32_t count;
} NvnCmdCall;

#pragma pack(pop)

/* An immutable command list token produced by EndRecording */
typedef struct NvnCommandList {
    uint64_t handle;
    uint8_t *data;
    size_t size;
    uint32_t num_commands;
    uint32_t num_draws;
} NvnCommandList;

/* Command buffer lifecycle & state tracking */
void nvn_cmd_init(void);

int32_t nvn_cmd_initialize(void *cmd, void *device);
void nvn_cmd_finalize(void *cmd);

void nvn_cmd_add_command_memory(void *cmd, const void *pool, ptrdiff_t offset, size_t size);
void nvn_cmd_add_control_memory(void *cmd, void *memory, size_t size);
size_t nvn_cmd_get_command_memory_size(const void *cmd);
size_t nvn_cmd_get_command_memory_used(const void *cmd);
size_t nvn_cmd_get_command_memory_free(const void *cmd);
size_t nvn_cmd_get_control_memory_size(const void *cmd);
size_t nvn_cmd_get_control_memory_used(const void *cmd);
size_t nvn_cmd_get_control_memory_free(const void *cmd);

void nvn_cmd_begin_recording(void *cmd);
uint64_t nvn_cmd_end_recording(void *cmd);
int32_t nvn_cmd_is_recording(const void *cmd);

/* Recording state setters */
void nvn_cmd_set_viewport(void *cmd, int32_t x, int32_t y, int32_t width, int32_t height);
void nvn_cmd_set_viewports(void *cmd, int32_t first, int32_t count, const void *viewports);
void nvn_cmd_set_scissor(void *cmd, int32_t x, int32_t y, int32_t width, int32_t height);
void nvn_cmd_set_scissors(void *cmd, int32_t first, int32_t count, const void *scissors);
void nvn_cmd_set_depth_range(void *cmd, float n, float f);
void nvn_cmd_set_depth_ranges(void *cmd, int32_t first, int32_t count, const void *ranges);
void nvn_cmd_set_blend_color(void *cmd, const float *color);
void nvn_cmd_set_point_size(void *cmd, float size);
void nvn_cmd_set_line_width(void *cmd, float width);
void nvn_cmd_set_polygon_offset_clamp(void *cmd, float factor, float units, float clamp);
void nvn_cmd_set_rasterizer_discard(void *cmd, int32_t discard);
void nvn_cmd_set_depth_clamp(void *cmd, int32_t clamp);
void nvn_cmd_set_primitive_restart(void *cmd, int32_t enable, uint32_t index);
void nvn_cmd_set_sample_mask(void *cmd, uint32_t mask);
void nvn_cmd_set_stencil_ref(void *cmd, int32_t faces, int32_t ref);
void nvn_cmd_set_stencil_mask(void *cmd, int32_t faces, uint32_t mask);
void nvn_cmd_set_stencil_value_mask(void *cmd, int32_t faces, uint32_t mask);

/* Targets and Pools */
void nvn_cmd_set_render_targets(void *cmd, int32_t num_colors, const void *const *colors,
                                const void *const *color_views, const void *depth, const void *depth_view);
void nvn_cmd_set_texture_pool(void *cmd, const void *pool);
void nvn_cmd_set_sampler_pool(void *cmd, const void *pool);

/* State bindings */
void nvn_cmd_bind_program(void *cmd, const void *prog, uint32_t stages);
void nvn_cmd_bind_blend_state(void *cmd, const void *state);
void nvn_cmd_bind_channel_mask_state(void *cmd, const void *state);
void nvn_cmd_bind_color_state(void *cmd, const void *state);
void nvn_cmd_bind_depth_stencil_state(void *cmd, const void *state);
void nvn_cmd_bind_multisample_state(void *cmd, const void *state);
void nvn_cmd_bind_polygon_state(void *cmd, const void *state);
void nvn_cmd_bind_vertex_attrib_state(void *cmd, int32_t count, const void *attribs);
void nvn_cmd_bind_vertex_stream_state(void *cmd, int32_t count, const void *streams);

/* Resource bindings */
void nvn_cmd_bind_vertex_buffer(void *cmd, int32_t index, uint64_t buffer, size_t size);
void nvn_cmd_bind_vertex_buffers(void *cmd, int32_t first, int32_t count, const void *buffers);
void nvn_cmd_bind_uniform_buffer(void *cmd, uint32_t stage, int32_t index, uint64_t buffer, size_t size);
void nvn_cmd_bind_uniform_buffers(void *cmd, uint32_t stage, int32_t first, int32_t count, const void *buffers);
void nvn_cmd_bind_storage_buffer(void *cmd, uint32_t stage, int32_t index, uint64_t buffer, size_t size);
void nvn_cmd_bind_storage_buffers(void *cmd, uint32_t stage, int32_t first, int32_t count, const void *buffers);
void nvn_cmd_bind_texture(void *cmd, uint32_t stage, int32_t index, uint64_t texture_handle);
void nvn_cmd_bind_textures(void *cmd, uint32_t stage, int32_t first, int32_t count, const uint64_t *textures);
void nvn_cmd_bind_separate_texture(void *cmd, uint32_t stage, int32_t index, uint64_t texture_handle);
void nvn_cmd_bind_separate_sampler(void *cmd, uint32_t stage, int32_t index, uint64_t sampler_handle);

/* Clears & Transfers */
void nvn_cmd_clear_color(void *cmd, int32_t index, const float *color, uint32_t mask);
void nvn_cmd_clear_colori(void *cmd, int32_t index, const int32_t *color, uint32_t mask);
void nvn_cmd_clear_colorui(void *cmd, int32_t index, const uint32_t *color, uint32_t mask);
void nvn_cmd_clear_depth_stencil(void *cmd, float depth, uint32_t depth_mask, int32_t stencil, uint32_t stencil_mask);
void nvn_cmd_clear_buffer(void *cmd, uint64_t buffer, uint64_t size, uint32_t value);
void nvn_cmd_copy_buffer_to_buffer(void *cmd, uint64_t src, uint64_t dst, uint64_t size, uint32_t flags);
void nvn_cmd_copy_buffer_to_texture(void *cmd, uint64_t src, uint64_t dst, const void *copy_region);
void nvn_cmd_copy_texture_to_buffer(void *cmd, uint64_t src, uint64_t dst, const void *copy_region);
void nvn_cmd_copy_texture_to_texture(void *cmd, uint64_t src, uint64_t src_view, const void *src_region, uint64_t dst, uint64_t dst_view, const void *dst_region, int32_t flags);
void nvn_cmd_update_uniform_buffer(void *cmd, uint64_t buffer, uint64_t buffer_size, int64_t update_offset, uint64_t update_size, const void *data);
void nvn_cmd_barrier(void *cmd, uint32_t barrier_flags);

/* Draws */
void nvn_cmd_draw_arrays(void *cmd, uint32_t mode, int32_t first, int32_t count);
void nvn_cmd_draw_arrays_instanced(void *cmd, uint32_t mode, int32_t first, int32_t count, int32_t base_instance, int32_t instance_count);
void nvn_cmd_draw_elements(void *cmd, uint32_t mode, uint32_t type, int32_t count, uint64_t indices);
void nvn_cmd_draw_elements_base_vertex(void *cmd, uint32_t mode, uint32_t type, int32_t count, uint64_t indices, int32_t base_vertex);
void nvn_cmd_draw_elements_instanced(void *cmd, uint32_t mode, uint32_t type, int32_t count, uint64_t indices, int32_t base_vertex, int32_t base_instance, int32_t instance_count);
void nvn_cmd_dispatch_compute(void *cmd, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z);

/* Command handle invocation */
void nvn_cmd_call_commands(void *cmd, int32_t count, const uint64_t *handles);
void nvn_cmd_copy_commands(void *cmd, int32_t count, const uint64_t *handles);

/* Retrieve an immutable recorded command list by its handle */
const NvnCommandList *nvn_cmd_get_list(uint64_t handle);

#ifdef __cplusplus
}
#endif

#endif /* NVN_CMD_H */
