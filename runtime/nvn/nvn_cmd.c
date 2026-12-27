/* NVN command buffer recording and state tracking (Milestone M3).
 *
 * Implements recording of guest NVN GPU commands, state tracking, and
 * packaging into immutable command list tokens for queue submission.
 */
#include "nvn_cmd.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#define MAX_CMD_BUFFERS 65536
#define MAX_COMMAND_LISTS 65536
#define CMD_HASH_SIZE 131072
#define CMD_HASH_MASK (CMD_HASH_SIZE - 1)

typedef struct InternalCmdBuf {
    const void *guest_ptr;
    void *device;
    int32_t recording;
    int32_t used;

    uint8_t *data;
    size_t size;
    size_t capacity;

    size_t cmd_mem_size;
    size_t cmd_mem_used;
    size_t ctrl_mem_size;
    size_t ctrl_mem_used;

    uint32_t num_commands;
    uint32_t num_draws;
} InternalCmdBuf;

static InternalCmdBuf s_cmd_buffers[MAX_CMD_BUFFERS];
static int32_t s_num_cmd_buffers = 0;
static int32_t s_free_slots[MAX_CMD_BUFFERS];
static int32_t s_free_top = 0;
static int32_t s_cmd_hash[CMD_HASH_SIZE];

static NvnCommandList s_command_lists[MAX_COMMAND_LISTS];
static int32_t s_num_command_lists = 0;
static uint64_t s_next_handle = 0x90000001ULL;

#ifdef _WIN32
static INIT_ONCE s_cmd_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION s_cmd_cs;
static BOOL CALLBACK cmd_once_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&s_cmd_cs);
    memset(s_cmd_hash, -1, sizeof(s_cmd_hash));
    return TRUE;
}
static void ensure_cmd_sync(void) {
    InitOnceExecuteOnce(&s_cmd_once, cmd_once_cb, NULL, NULL);
}
#define CMD_LOCK()   do { ensure_cmd_sync(); EnterCriticalSection(&s_cmd_cs); } while (0)
#define CMD_UNLOCK() do { LeaveCriticalSection(&s_cmd_cs); } while (0)
#else
static int s_hash_inited = 0;
static void ensure_cmd_sync(void) {
    if (!s_hash_inited) {
        memset(s_cmd_hash, -1, sizeof(s_cmd_hash));
        s_hash_inited = 1;
    }
}
#define CMD_LOCK()   ensure_cmd_sync()
#define CMD_UNLOCK() do {} while (0)
#endif

static inline uint32_t hash_ptr(const void *ptr) {
    uint64_t h = ((uint64_t)(uintptr_t)ptr >> 4) * 11400714819323198485ULL;
    return (uint32_t)(h >> 47) & CMD_HASH_MASK;
}

void nvn_cmd_init(void) {
    CMD_LOCK();
    for (int32_t i = 0; i < s_num_cmd_buffers; i++) {
        if (s_cmd_buffers[i].data) {
            free(s_cmd_buffers[i].data);
            s_cmd_buffers[i].data = NULL;
        }
        s_cmd_buffers[i].used = 0;
        s_cmd_buffers[i].guest_ptr = NULL;
    }
    s_num_cmd_buffers = 0;
    s_free_top = 0;
    memset(s_cmd_hash, -1, sizeof(s_cmd_hash));
    s_num_command_lists = 0;
    s_next_handle = 0x90000001ULL;
    CMD_UNLOCK();
}

static InternalCmdBuf *find_cmd(const void *ptr, int32_t create) {
    if (!ptr) return NULL;
    CMD_LOCK();
    uint32_t idx = hash_ptr(ptr);
    int32_t tomb = -1;
    uint32_t pos = idx;
    for (uint32_t probe = 0; probe < CMD_HASH_SIZE; probe++) {
        uint32_t p = (idx + probe) & CMD_HASH_MASK;
        int32_t slot = s_cmd_hash[p];
        if (slot == -1) {
            pos = p;
            break;
        }
        if (slot == -2) {
            if (tomb < 0) tomb = (int32_t)p;
            continue;
        }
        if (s_cmd_buffers[slot].used && s_cmd_buffers[slot].guest_ptr == ptr) {
            InternalCmdBuf *res = &s_cmd_buffers[slot];
            CMD_UNLOCK();
            return res;
        }
    }
    if (!create || (s_free_top == 0 && s_num_cmd_buffers >= MAX_CMD_BUFFERS)) {
        static int s_warn = 0;
        if (create && !s_warn) { s_warn = 1; fprintf(stderr, "nvn_cmd: MAX_CMD_BUFFERS (%d) FULL!\n", MAX_CMD_BUFFERS); }
        CMD_UNLOCK();
        return NULL;
    }
    int32_t new_slot = (s_free_top > 0) ? s_free_slots[--s_free_top] : s_num_cmd_buffers++;
    InternalCmdBuf *cb = &s_cmd_buffers[new_slot];
    memset(cb, 0, sizeof(*cb));
    cb->guest_ptr = ptr;
    cb->used = 1;
    s_cmd_hash[(tomb >= 0) ? (uint32_t)tomb : pos] = new_slot;
    CMD_UNLOCK();
    return cb;
}

static void *cmd_append(InternalCmdBuf *cb, uint16_t op, uint16_t payload_size) {
    if (!cb || !cb->recording) return NULL;

    uint16_t total_size = (uint16_t)(sizeof(NvnCmdHeader) + payload_size);
    total_size = (uint16_t)((total_size + 3) & ~3); /* 4-byte align */

    if (cb->size + total_size > cb->capacity) {
        size_t new_cap = cb->capacity ? cb->capacity * 2 : 4096;
        while (new_cap < cb->size + total_size) {
            new_cap *= 2;
        }
        uint8_t *new_data = (uint8_t *)realloc(cb->data, new_cap);
        if (!new_data) return NULL;
        cb->data = new_data;
        cb->capacity = new_cap;
    }

    NvnCmdHeader *hdr = (NvnCmdHeader *)(cb->data + cb->size);
    hdr->op = op;
    hdr->size = total_size;

    cb->size += total_size;
    cb->num_commands++;
    cb->cmd_mem_used += total_size;

    return (void *)(hdr + 1);
}

/* Lifecycle */
int32_t nvn_cmd_initialize(void *cmd, void *device) {
    InternalCmdBuf *cb = find_cmd(cmd, 1);
    if (!cb) return 0;
    cb->device = device;
    cb->recording = 0;
    cb->size = 0;
    cb->num_commands = 0;
    cb->num_draws = 0;
    return 1;
}

void nvn_cmd_finalize(void *cmd) {
    if (!cmd) return;
    CMD_LOCK();
    uint32_t idx = hash_ptr(cmd);
    for (uint32_t probe = 0; probe < CMD_HASH_SIZE; probe++) {
        uint32_t p = (idx + probe) & CMD_HASH_MASK;
        int32_t slot = s_cmd_hash[p];
        if (slot == -1) break;
        if (slot >= 0 && s_cmd_buffers[slot].used && s_cmd_buffers[slot].guest_ptr == cmd) {
            if (s_cmd_buffers[slot].data) {
                free(s_cmd_buffers[slot].data);
                s_cmd_buffers[slot].data = NULL;
            }
            s_cmd_buffers[slot].used = 0;
            s_cmd_buffers[slot].guest_ptr = NULL;
            s_cmd_buffers[slot].recording = 0;
            if (s_free_top < MAX_CMD_BUFFERS) {
                s_free_slots[s_free_top++] = slot;
            }
            s_cmd_hash[p] = -2;
            break;
        }
    }
    CMD_UNLOCK();
}

void nvn_cmd_add_command_memory(void *cmd, const void *pool, ptrdiff_t offset, size_t size) {
    (void)pool;
    (void)offset;
    InternalCmdBuf *cb = find_cmd(cmd, 1);
    if (cb) {
        cb->cmd_mem_size = size;
        cb->cmd_mem_used = 0;
    }
}

void nvn_cmd_add_control_memory(void *cmd, void *memory, size_t size) {
    (void)memory;
    InternalCmdBuf *cb = find_cmd(cmd, 1);
    if (cb) {
        cb->ctrl_mem_size = size;
        cb->ctrl_mem_used = 0;
    }
}

size_t nvn_cmd_get_command_memory_size(const void *cmd) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    return cb ? cb->cmd_mem_size : 0;
}

size_t nvn_cmd_get_command_memory_used(const void *cmd) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    return cb ? cb->cmd_mem_used : 0;
}

size_t nvn_cmd_get_command_memory_free(const void *cmd) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!cb || cb->cmd_mem_size < cb->cmd_mem_used) return 0;
    return cb->cmd_mem_size - cb->cmd_mem_used;
}

size_t nvn_cmd_get_control_memory_size(const void *cmd) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    return cb ? cb->ctrl_mem_size : 0;
}

size_t nvn_cmd_get_control_memory_used(const void *cmd) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    return cb ? cb->ctrl_mem_used : 0;
}

size_t nvn_cmd_get_control_memory_free(const void *cmd) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!cb || cb->ctrl_mem_size < cb->ctrl_mem_used) return 0;
    return cb->ctrl_mem_size - cb->ctrl_mem_used;
}

void nvn_cmd_begin_recording(void *cmd) {
    InternalCmdBuf *cb = find_cmd(cmd, 1);
    if (!cb) return;
    cb->recording = 1;
    cb->size = 0;
    cb->num_commands = 0;
    cb->num_draws = 0;
    cb->cmd_mem_used = 0;
    cb->ctrl_mem_used = 0;
}

uint64_t nvn_cmd_end_recording(void *cmd) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!cb || !cb->recording) return 0;

    cb->recording = 0;
    cb->ctrl_mem_used += 32;

    /* M15/M30: Thread-safe 64K ring buffer of command lists */
    CMD_LOCK();
    uint64_t h = s_next_handle++;
    uint32_t slot = (uint32_t)((h - 0x90000001ULL) & (MAX_COMMAND_LISTS - 1));
    NvnCommandList *cl = &s_command_lists[slot];
    if (cl->data) {
        free(cl->data);
        cl->data = NULL;
    }
    cl->handle = h;
    cl->size = cb->size;
    cl->num_commands = cb->num_commands;
    cl->num_draws = cb->num_draws;
    if (cb->size > 0 && cb->data) {
        cl->data = (uint8_t *)malloc(cb->size);
        if (cl->data) {
            memcpy(cl->data, cb->data, cb->size);
        }
    } else {
        cl->data = NULL;
    }
    CMD_UNLOCK();

    cb->size = 0;
    cb->num_commands = 0;
    cb->num_draws = 0;
    return h;
}

int32_t nvn_cmd_is_recording(const void *cmd) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    return cb ? cb->recording : 0;
}

/* State setters */
void nvn_cmd_set_viewport(void *cmd, int32_t x, int32_t y, int32_t width, int32_t height) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdViewport *p = (NvnCmdViewport *)cmd_append(cb, NVN_OP_SET_VIEWPORT, sizeof(*p));
    if (p) {
        p->x = x;
        p->y = y;
        p->width = width;
        p->height = height;
    }
}

void nvn_cmd_set_viewports(void *cmd, int32_t first, int32_t count, const void *viewports) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!viewports || count <= 0) return;
    uint16_t bytes = (uint16_t)(sizeof(int32_t) * 2 + count * sizeof(NvnCmdViewport));
    uint8_t *p = (uint8_t *)cmd_append(cb, NVN_OP_SET_VIEWPORTS, bytes);
    if (p) {
        memcpy(p, &first, sizeof(first));
        memcpy(p + 4, &count, sizeof(count));
        memcpy(p + 8, viewports, count * sizeof(NvnCmdViewport));
    }
}

void nvn_cmd_set_scissor(void *cmd, int32_t x, int32_t y, int32_t width, int32_t height) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScissor *p = (NvnCmdScissor *)cmd_append(cb, NVN_OP_SET_SCISSOR, sizeof(*p));
    if (p) {
        p->x = x;
        p->y = y;
        p->width = width;
        p->height = height;
    }
}

void nvn_cmd_set_scissors(void *cmd, int32_t first, int32_t count, const void *scissors) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!scissors || count <= 0) return;
    uint16_t bytes = (uint16_t)(sizeof(int32_t) * 2 + count * sizeof(NvnCmdScissor));
    uint8_t *p = (uint8_t *)cmd_append(cb, NVN_OP_SET_SCISSORS, bytes);
    if (p) {
        memcpy(p, &first, sizeof(first));
        memcpy(p + 4, &count, sizeof(count));
        memcpy(p + 8, scissors, count * sizeof(NvnCmdScissor));
    }
}

void nvn_cmd_set_depth_range(void *cmd, float n, float f) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdDepthRange *p = (NvnCmdDepthRange *)cmd_append(cb, NVN_OP_SET_DEPTH_RANGE, sizeof(*p));
    if (p) {
        p->near_val = n;
        p->far_val = f;
    }
}

void nvn_cmd_set_depth_ranges(void *cmd, int32_t first, int32_t count, const void *ranges) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!ranges || count <= 0) return;
    uint16_t bytes = (uint16_t)(sizeof(int32_t) * 2 + count * sizeof(NvnCmdDepthRange));
    uint8_t *p = (uint8_t *)cmd_append(cb, NVN_OP_SET_DEPTH_RANGES, bytes);
    if (p) {
        memcpy(p, &first, sizeof(first));
        memcpy(p + 4, &count, sizeof(count));
        memcpy(p + 8, ranges, count * sizeof(NvnCmdDepthRange));
    }
}

void nvn_cmd_set_blend_color(void *cmd, const float *color) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdBlendColor *p = (NvnCmdBlendColor *)cmd_append(cb, NVN_OP_SET_BLEND_COLOR, sizeof(*p));
    if (p && color) {
        memcpy(p->color, color, sizeof(p->color));
    }
}

void nvn_cmd_set_point_size(void *cmd, float size) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScalarFloat *p = (NvnCmdScalarFloat *)cmd_append(cb, NVN_OP_SET_POINT_SIZE, sizeof(*p));
    if (p) p->value = size;
}

void nvn_cmd_set_line_width(void *cmd, float width) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScalarFloat *p = (NvnCmdScalarFloat *)cmd_append(cb, NVN_OP_SET_LINE_WIDTH, sizeof(*p));
    if (p) p->value = width;
}

void nvn_cmd_set_polygon_offset_clamp(void *cmd, float factor, float units, float clamp) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    float payload[3] = { factor, units, clamp };
    void *p = cmd_append(cb, NVN_OP_SET_POLYGON_OFFSET_CLAMP, sizeof(payload));
    if (p) memcpy(p, payload, sizeof(payload));
}

void nvn_cmd_set_rasterizer_discard(void *cmd, int32_t discard) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScalarInt *p = (NvnCmdScalarInt *)cmd_append(cb, NVN_OP_SET_RASTERIZER_DISCARD, sizeof(*p));
    if (p) p->value = discard;
}

void nvn_cmd_set_depth_clamp(void *cmd, int32_t clamp) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScalarInt *p = (NvnCmdScalarInt *)cmd_append(cb, NVN_OP_SET_DEPTH_CLAMP, sizeof(*p));
    if (p) p->value = clamp;
}

void nvn_cmd_set_primitive_restart(void *cmd, int32_t enable, uint32_t index) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    uint32_t payload[2] = { (uint32_t)enable, index };
    void *p = cmd_append(cb, NVN_OP_SET_PRIMITIVE_RESTART, sizeof(payload));
    if (p) memcpy(p, payload, sizeof(payload));
}

void nvn_cmd_set_sample_mask(void *cmd, uint32_t mask) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScalarInt *p = (NvnCmdScalarInt *)cmd_append(cb, NVN_OP_SET_SAMPLE_MASK, sizeof(*p));
    if (p) p->value = (int32_t)mask;
}

void nvn_cmd_set_stencil_ref(void *cmd, int32_t faces, int32_t ref) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    int32_t payload[2] = { faces, ref };
    void *p = cmd_append(cb, NVN_OP_SET_STENCIL_REF, sizeof(payload));
    if (p) memcpy(p, payload, sizeof(payload));
}

void nvn_cmd_set_stencil_mask(void *cmd, int32_t faces, uint32_t mask) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    uint32_t payload[2] = { (uint32_t)faces, mask };
    void *p = cmd_append(cb, NVN_OP_SET_STENCIL_MASK, sizeof(payload));
    if (p) memcpy(p, payload, sizeof(payload));
}

void nvn_cmd_set_stencil_value_mask(void *cmd, int32_t faces, uint32_t mask) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    uint32_t payload[2] = { (uint32_t)faces, mask };
    void *p = cmd_append(cb, NVN_OP_SET_STENCIL_VALUE_MASK, sizeof(payload));
    if (p) memcpy(p, payload, sizeof(payload));
}

/* Targets & Pools */
void nvn_cmd_set_render_targets(void *cmd, int32_t num_colors, const void *const *colors,
                                const void *const *color_views, const void *depth, const void *depth_view) {
    (void)color_views;
    (void)depth_view;
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdRenderTargets *p = (NvnCmdRenderTargets *)cmd_append(cb, NVN_OP_SET_RENDER_TARGETS, sizeof(*p));
    if (p) {
        extern uint8_t *g_guest_base;
        p->num_colors = num_colors;
        for (int32_t i = 0; i < 8; i++) {
            uint64_t raw = (i < num_colors && colors) ? (uint64_t)(uintptr_t)colors[i] : 0;
            if (raw && raw < 0x1400000000ULL && g_guest_base)
                raw = (uint64_t)(uintptr_t)(g_guest_base + raw);
            p->color_targets[i] = raw;
        }
        p->depth_target = depth ? (uintptr_t)depth : 0;
    }
}

void nvn_cmd_set_texture_pool(void *cmd, const void *pool) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScalarUint64 *p = (NvnCmdScalarUint64 *)cmd_append(cb, NVN_OP_SET_TEXTURE_POOL, sizeof(*p));
    if (p) p->value = (uintptr_t)pool;
}

void nvn_cmd_set_sampler_pool(void *cmd, const void *pool) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScalarUint64 *p = (NvnCmdScalarUint64 *)cmd_append(cb, NVN_OP_SET_SAMPLER_POOL, sizeof(*p));
    if (p) p->value = (uintptr_t)pool;
}

/* State binds */
void nvn_cmd_bind_program(void *cmd, const void *prog, uint32_t stages) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdBindProgram *p = (NvnCmdBindProgram *)cmd_append(cb, NVN_OP_BIND_PROGRAM, sizeof(*p));
    if (p) {
        p->program = (uintptr_t)prog;
        p->stages = stages;
    }
}

void nvn_cmd_bind_blend_state(void *cmd, const void *state) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScalarUint64 *p = (NvnCmdScalarUint64 *)cmd_append(cb, NVN_OP_BIND_BLEND_STATE, sizeof(*p));
    if (p) {
        uint64_t packed = 0;
        if (state) memcpy(&packed, state, 8);
        p->value = packed;
    }
}

void nvn_cmd_bind_channel_mask_state(void *cmd, const void *state) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScalarUint64 *p = (NvnCmdScalarUint64 *)cmd_append(cb, NVN_OP_BIND_CHANNEL_MASK_STATE, sizeof(*p));
    if (p) p->value = (uintptr_t)state;
}

void nvn_cmd_bind_color_state(void *cmd, const void *state) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScalarUint64 *p = (NvnCmdScalarUint64 *)cmd_append(cb, NVN_OP_BIND_COLOR_STATE, sizeof(*p));
    if (p) {
        uint32_t packed = 0;
        if (state) memcpy(&packed, state, 4);
        p->value = (uint64_t)packed;
    }
}

void nvn_cmd_bind_depth_stencil_state(void *cmd, const void *state) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScalarUint64 *p = (NvnCmdScalarUint64 *)cmd_append(cb, NVN_OP_BIND_DEPTH_STENCIL_STATE, sizeof(*p));
    if (p) p->value = (uintptr_t)state;
}

void nvn_cmd_bind_multisample_state(void *cmd, const void *state) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScalarUint64 *p = (NvnCmdScalarUint64 *)cmd_append(cb, NVN_OP_BIND_MULTISAMPLE_STATE, sizeof(*p));
    if (p) p->value = (uintptr_t)state;
}

void nvn_cmd_bind_polygon_state(void *cmd, const void *state) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdScalarUint64 *p = (NvnCmdScalarUint64 *)cmd_append(cb, NVN_OP_BIND_POLYGON_STATE, sizeof(*p));
    if (p) p->value = (uintptr_t)state;
}

void nvn_cmd_bind_vertex_attrib_state(void *cmd, int32_t count, const void *attribs) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!attribs || count <= 0) return;
    uint16_t bytes = (uint16_t)(sizeof(int32_t) + count * 4);
    uint8_t *p = (uint8_t *)cmd_append(cb, NVN_OP_BIND_VERTEX_ATTRIB_STATE, bytes);
    if (p) {
        memcpy(p, &count, sizeof(count));
        memcpy(p + 4, attribs, count * 4);
    }
}

void nvn_cmd_bind_vertex_stream_state(void *cmd, int32_t count, const void *streams) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!streams || count <= 0) return;
    uint16_t bytes = (uint16_t)(sizeof(int32_t) + count * 8);
    uint8_t *p = (uint8_t *)cmd_append(cb, NVN_OP_BIND_VERTEX_STREAM_STATE, bytes);
    if (p) {
        memcpy(p, &count, sizeof(count));
        memcpy(p + 4, streams, count * 8);
    }
}

/* Resource binds */
void nvn_cmd_bind_vertex_buffer(void *cmd, int32_t index, uint64_t buffer, size_t size) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdBindBuffer *p = (NvnCmdBindBuffer *)cmd_append(cb, NVN_OP_BIND_VERTEX_BUFFER, sizeof(*p));
    if (p) {
        p->index = index;
        p->buffer = buffer;
        p->offset = 0;
        p->size = size;
    }
}

void nvn_cmd_bind_vertex_buffers(void *cmd, int32_t first, int32_t count, const void *buffers) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!buffers || count <= 0) return;
    uint16_t bytes = (uint16_t)(sizeof(int32_t) * 2 + count * 16);
    uint8_t *p = (uint8_t *)cmd_append(cb, NVN_OP_BIND_VERTEX_BUFFERS, bytes);
    if (p) {
        memcpy(p, &first, sizeof(first));
        memcpy(p + 4, &count, sizeof(count));
        memcpy(p + 8, buffers, count * 16);
    }
}

void nvn_cmd_bind_uniform_buffer(void *cmd, uint32_t stage, int32_t index, uint64_t buffer, size_t size) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdBindStageBuffer *p = (NvnCmdBindStageBuffer *)cmd_append(cb, NVN_OP_BIND_UNIFORM_BUFFER, sizeof(*p));
    if (p) {
        p->stage = stage;
        p->index = index;
        p->buffer = buffer;
        p->offset = 0;
        p->size = size;
    }
}

void nvn_cmd_bind_uniform_buffers(void *cmd, uint32_t stage, int32_t first, int32_t count, const void *buffers) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!buffers || count <= 0) return;
    uint16_t bytes = (uint16_t)(sizeof(uint32_t) + sizeof(int32_t) * 2 + count * 16);
    uint8_t *p = (uint8_t *)cmd_append(cb, NVN_OP_BIND_UNIFORM_BUFFERS, bytes);
    if (p) {
        memcpy(p, &stage, sizeof(stage));
        memcpy(p + 4, &first, sizeof(first));
        memcpy(p + 8, &count, sizeof(count));
        memcpy(p + 12, buffers, count * 16);
    }
}

void nvn_cmd_bind_storage_buffer(void *cmd, uint32_t stage, int32_t index, uint64_t buffer, size_t size) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdBindStageBuffer *p = (NvnCmdBindStageBuffer *)cmd_append(cb, NVN_OP_BIND_STORAGE_BUFFER, sizeof(*p));
    if (p) {
        p->stage = stage;
        p->index = index;
        p->buffer = buffer;
        p->offset = 0;
        p->size = size;
    }
}

void nvn_cmd_bind_storage_buffers(void *cmd, uint32_t stage, int32_t first, int32_t count, const void *buffers) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!buffers || count <= 0) return;
    uint16_t bytes = (uint16_t)(sizeof(uint32_t) + sizeof(int32_t) * 2 + count * 16);
    uint8_t *p = (uint8_t *)cmd_append(cb, NVN_OP_BIND_STORAGE_BUFFERS, bytes);
    if (p) {
        memcpy(p, &stage, sizeof(stage));
        memcpy(p + 4, &first, sizeof(first));
        memcpy(p + 8, &count, sizeof(count));
        memcpy(p + 12, buffers, count * 16);
    }
}

void nvn_cmd_bind_texture(void *cmd, uint32_t stage, int32_t index, uint64_t texture_handle) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdBindStageTexture *p = (NvnCmdBindStageTexture *)cmd_append(cb, NVN_OP_BIND_TEXTURE, sizeof(*p));
    if (p) {
        p->stage = stage;
        p->index = index;
        p->texture = texture_handle;
    }
}

void nvn_cmd_bind_textures(void *cmd, uint32_t stage, int32_t first, int32_t count, const uint64_t *textures) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!textures || count <= 0) return;
    uint16_t bytes = (uint16_t)(sizeof(uint32_t) + sizeof(int32_t) * 2 + count * sizeof(uint64_t));
    uint8_t *p = (uint8_t *)cmd_append(cb, NVN_OP_BIND_TEXTURES, bytes);
    if (p) {
        memcpy(p, &stage, sizeof(stage));
        memcpy(p + 4, &first, sizeof(first));
        memcpy(p + 8, &count, sizeof(count));
        memcpy(p + 12, textures, count * sizeof(uint64_t));
    }
}

void nvn_cmd_bind_separate_texture(void *cmd, uint32_t stage, int32_t index, uint64_t texture_handle) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdBindStageTexture *p = (NvnCmdBindStageTexture *)cmd_append(cb, NVN_OP_BIND_SEPARATE_TEXTURE, sizeof(*p));
    if (p) {
        p->stage = stage;
        p->index = index;
        p->texture = texture_handle;
    }
}

void nvn_cmd_bind_separate_sampler(void *cmd, uint32_t stage, int32_t index, uint64_t sampler_handle) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdBindStageTexture *p = (NvnCmdBindStageTexture *)cmd_append(cb, NVN_OP_BIND_SEPARATE_SAMPLER, sizeof(*p));
    if (p) {
        p->stage = stage;
        p->index = index;
        p->texture = sampler_handle;
    }
}

/* Clears & Transfers */
void nvn_cmd_clear_color(void *cmd, int32_t index, const float *color, uint32_t mask) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdClearColor *p = (NvnCmdClearColor *)cmd_append(cb, NVN_OP_CLEAR_COLOR, sizeof(*p));
    if (p) {
        p->index = index;
        if (color) memcpy(p->color, color, sizeof(p->color));
        else memset(p->color, 0, sizeof(p->color));
        p->mask = mask;
    }
}

void nvn_cmd_clear_colori(void *cmd, int32_t index, const int32_t *color, uint32_t mask) {
    float cf[4] = { 0 };
    if (color) {
        cf[0] = (float)color[0];
        cf[1] = (float)color[1];
        cf[2] = (float)color[2];
        cf[3] = (float)color[3];
    }
    nvn_cmd_clear_color(cmd, index, cf, mask);
}

void nvn_cmd_clear_colorui(void *cmd, int32_t index, const uint32_t *color, uint32_t mask) {
    float cf[4] = { 0 };
    if (color) {
        cf[0] = (float)color[0];
        cf[1] = (float)color[1];
        cf[2] = (float)color[2];
        cf[3] = (float)color[3];
    }
    nvn_cmd_clear_color(cmd, index, cf, mask);
}

void nvn_cmd_clear_depth_stencil(void *cmd, float depth, uint32_t depth_mask, int32_t stencil, uint32_t stencil_mask) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdClearDepthStencil *p = (NvnCmdClearDepthStencil *)cmd_append(cb, NVN_OP_CLEAR_DEPTH_STENCIL, sizeof(*p));
    if (p) {
        p->depth = depth;
        p->depth_mask = depth_mask;
        p->stencil = stencil;
        p->stencil_mask = stencil_mask;
    }
}

void nvn_cmd_clear_buffer(void *cmd, uint64_t buffer, uint64_t size, uint32_t value) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    uint64_t payload[4] = { buffer, 0, size, (uint64_t)value };
    void *p = cmd_append(cb, NVN_OP_CLEAR_BUFFER, sizeof(payload));
    if (p) memcpy(p, payload, sizeof(payload));
}

void nvn_cmd_copy_buffer_to_buffer(void *cmd, uint64_t src, uint64_t dst, uint64_t size, uint32_t flags) {
    (void)flags;
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    uint64_t payload[5] = { src, dst, 0, 0, size };
    void *p = cmd_append(cb, NVN_OP_COPY_BUFFER_TO_BUFFER, sizeof(payload));
    if (p) memcpy(p, payload, sizeof(payload));
}

void nvn_cmd_copy_buffer_to_texture(void *cmd, uint64_t src, uint64_t dst, const void *copy_region) {
    (void)copy_region;
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    uint64_t payload[2] = { src, dst };
    void *p = cmd_append(cb, NVN_OP_COPY_BUFFER_TO_TEXTURE, sizeof(payload));
    if (p) memcpy(p, payload, sizeof(payload));
}

void nvn_cmd_copy_texture_to_buffer(void *cmd, uint64_t src, uint64_t dst, const void *copy_region) {
    (void)copy_region;
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    uint64_t payload[2] = { src, dst };
    void *p = cmd_append(cb, NVN_OP_COPY_TEXTURE_TO_BUFFER, sizeof(payload));
    if (p) memcpy(p, payload, sizeof(payload));
}

void nvn_cmd_copy_texture_to_texture(void *cmd, uint64_t src, uint64_t src_view, const void *src_region, uint64_t dst, uint64_t dst_view, const void *dst_region, int32_t flags) {
    (void)src_view;
    (void)src_region;
    (void)dst_view;
    (void)dst_region;
    (void)flags;
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    uint64_t payload[2] = { src, dst };
    void *p = cmd_append(cb, NVN_OP_COPY_TEXTURE_TO_TEXTURE, sizeof(payload));
    if (p) memcpy(p, payload, sizeof(payload));
}

void nvn_cmd_update_uniform_buffer(void *cmd, uint64_t buffer, uint64_t buffer_size, int64_t update_offset, uint64_t update_size, const void *data) {
    (void)buffer_size;
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!data || update_size == 0 || update_size > 65536 || update_offset < 0) return;
    uint16_t bytes = (uint16_t)(sizeof(uint64_t) * 2 + sizeof(uint32_t) + update_size);
    uint8_t *p = (uint8_t *)cmd_append(cb, NVN_OP_UPDATE_UNIFORM_BUFFER, bytes);
    if (p) {
        uint64_t off = (uint64_t)update_offset;
        memcpy(p, &buffer, 8);
        memcpy(p + 8, &off, 8);
        uint32_t sz = (uint32_t)update_size;
        memcpy(p + 16, &sz, 4);
        memcpy(p + 20, data, (size_t)update_size);
    }
}

void nvn_cmd_barrier(void *cmd, uint32_t barrier_flags) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdBarrier *p = (NvnCmdBarrier *)cmd_append(cb, NVN_OP_BARRIER, sizeof(*p));
    if (p) p->flags = barrier_flags;
}

/* Draws */
void nvn_cmd_draw_arrays(void *cmd, uint32_t mode, int32_t first, int32_t count) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdDrawArrays *p = (NvnCmdDrawArrays *)cmd_append(cb, NVN_OP_DRAW_ARRAYS, sizeof(*p));
    if (p) {
        p->mode = mode;
        p->first = first;
        p->count = count;
        p->instance_count = 1;
        if (cb) cb->num_draws++;
    }
}

void nvn_cmd_draw_arrays_instanced(void *cmd, uint32_t mode, int32_t first, int32_t count, int32_t base_instance, int32_t instance_count) {
    (void)base_instance;
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdDrawArrays *p = (NvnCmdDrawArrays *)cmd_append(cb, NVN_OP_DRAW_ARRAYS_INSTANCED, sizeof(*p));
    if (p) {
        p->mode = mode;
        p->first = first;
        p->count = count;
        p->instance_count = instance_count;
        if (cb) cb->num_draws++;
    }
}

void nvn_cmd_draw_elements(void *cmd, uint32_t mode, uint32_t type, int32_t count, uint64_t indices) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdDrawElements *p = (NvnCmdDrawElements *)cmd_append(cb, NVN_OP_DRAW_ELEMENTS, sizeof(*p));
    if (p) {
        p->mode = mode;
        p->type = type;
        p->count = count;
        p->indices = indices;
        p->base_vertex = 0;
        p->instance_count = 1;
        if (cb) cb->num_draws++;
    }
}

void nvn_cmd_draw_elements_base_vertex(void *cmd, uint32_t mode, uint32_t type, int32_t count, uint64_t indices, int32_t base_vertex) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdDrawElements *p = (NvnCmdDrawElements *)cmd_append(cb, NVN_OP_DRAW_ELEMENTS_BASE_VERTEX, sizeof(*p));
    if (p) {
        p->mode = mode;
        p->type = type;
        p->count = count;
        p->indices = indices;
        p->base_vertex = base_vertex;
        p->instance_count = 1;
        if (cb) cb->num_draws++;
    }
}

void nvn_cmd_draw_elements_instanced(void *cmd, uint32_t mode, uint32_t type, int32_t count, uint64_t indices, int32_t base_vertex, int32_t base_instance, int32_t instance_count) {
    (void)base_instance;
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    NvnCmdDrawElements *p = (NvnCmdDrawElements *)cmd_append(cb, NVN_OP_DRAW_ELEMENTS_INSTANCED, sizeof(*p));
    if (p) {
        p->mode = mode;
        p->type = type;
        p->count = count;
        p->indices = indices;
        p->base_vertex = base_vertex;
        p->instance_count = instance_count;
        if (cb) cb->num_draws++;
    }
}

void nvn_cmd_dispatch_compute(void *cmd, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    uint32_t payload[3] = { groups_x, groups_y, groups_z };
    void *p = cmd_append(cb, NVN_OP_DISPATCH_COMPUTE, sizeof(payload));
    if (p) {
        memcpy(p, payload, sizeof(payload));
        if (cb) cb->num_draws++;
    }
}

void nvn_cmd_call_commands(void *cmd, int32_t count, const uint64_t *handles) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!handles || count <= 0) return;
    uint16_t bytes = (uint16_t)(sizeof(int32_t) + count * sizeof(uint64_t));
    uint8_t *p = (uint8_t *)cmd_append(cb, NVN_OP_CALL_COMMANDS, bytes);
    if (p) {
        memcpy(p, &count, sizeof(count));
        memcpy(p + 4, handles, count * sizeof(uint64_t));
    }
}

void nvn_cmd_copy_commands(void *cmd, int32_t count, const uint64_t *handles) {
    InternalCmdBuf *cb = find_cmd(cmd, 0);
    if (!handles || count <= 0) return;
    uint16_t bytes = (uint16_t)(sizeof(int32_t) + count * sizeof(uint64_t));
    uint8_t *p = (uint8_t *)cmd_append(cb, NVN_OP_COPY_COMMANDS, bytes);
    if (p) {
        memcpy(p, &count, sizeof(count));
        memcpy(p + 4, handles, count * sizeof(uint64_t));
    }
}

const NvnCommandList *nvn_cmd_get_list(uint64_t handle) {
    if (handle < 0x90000001ULL) return NULL;
    CMD_LOCK();
    uint32_t slot = (uint32_t)((handle - 0x90000001ULL) & (MAX_COMMAND_LISTS - 1));
    const NvnCommandList *res = (s_command_lists[slot].handle == handle) ? &s_command_lists[slot] : NULL;
    CMD_UNLOCK();
    return res;
}
