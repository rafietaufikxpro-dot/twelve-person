/* NVN object and resource lifecycle management (Milestone M2).
 *
 * Implements guest object lifecycle and tracking. All guest NVN objects
 * (allocated in guest memory) are registered in a side table keyed by their
 * guest address.
 */
#include "nvn_objects.h"
#include "nvn_vk.h"
#include "nvn.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* ---------------------------------------------------------------- side table */

typedef enum {
    OBJ_NONE = 0,
    OBJ_DEVICE,
    OBJ_QUEUE,
    OBJ_WINDOW,
    OBJ_MEMPOOL,
    OBJ_BUFFER,
    OBJ_TEXTURE,
    OBJ_SAMPLER,
    OBJ_TEXPOOL,
    OBJ_SAMPLERPOOL,
    OBJ_SYNC,
} ObjType;

/* Internal structure associated with any guest object or builder */
typedef struct NvnSideObj {
    uint64_t key; /* guest address */
    ObjType  type;

    /* generic builder / resource fields */
    void    *device;
    void    *memory;
    uint64_t size;
    uint64_t pool;
    uint64_t offset;
    int32_t  flags;
    int32_t  priority;
    int32_t  interval;
    int32_t  active_textures;
    int32_t  num_textures;
    void    *textures[16];

    /* texture parameters */
    int32_t  target;
    int32_t  format;
    int32_t  width;
    int32_t  height;
    int32_t  depth;
    int32_t  levels;
    int32_t  samples;
    int32_t  depth_stencil_mode;
    int64_t  stride;
    int64_t  storage_size;
    uint8_t  swizzle[4];
    uint8_t  layout[8];
    int32_t  has_layout;

    /* sampler parameters */
    uint8_t  min_filter;
    uint8_t  mag_filter;
    uint8_t  wrap_s;
    uint8_t  wrap_t;
    uint8_t  wrap_r;
    uint8_t  compare_mode;
    uint8_t  compare_func;
    uint8_t  reduction_filter;
    float    lod_bias;
    float    max_anisotropy;

    /* pool items */
    int32_t  descriptor_count;
    void   **pool_items;
    struct NvnTexDesc *pool_descs;
    uint16_t *pool_smp_wraps;

    struct NvnSideObj *next;
} NvnSideObj;

typedef struct NvnTexDesc {
    void   *memory;
    int32_t width;
    int32_t height;
    int32_t format;
    int32_t flags;
    uint8_t swizzle[4];
    uint8_t layout[8];
    int32_t has_layout;
    int32_t has_swizzle;
} NvnTexDesc;

#define HASH_BUCKETS 4096
static NvnSideObj *g_obj_table[HASH_BUCKETS];

#ifdef _WIN32
static SRWLOCK g_table_lock = SRWLOCK_INIT;
static void lock_table(void)   { AcquireSRWLockExclusive(&g_table_lock); }
static void unlock_table(void) { ReleaseSRWLockExclusive(&g_table_lock); }
#else
static void lock_table(void)   {}
static void unlock_table(void) {}
#endif

static unsigned obj_hash(uint64_t key)
{
    return (unsigned)((key >> 3) * 2654435761u) & (HASH_BUCKETS - 1);
}

static NvnSideObj *get_obj(const void *ptr, int create)
{
    if (!ptr) return NULL;
    uint64_t key = (uint64_t)(uintptr_t)ptr;
    unsigned h = obj_hash(key);

    lock_table();
    NvnSideObj *cur = g_obj_table[h];
    while (cur) {
        if (cur->key == key) {
            unlock_table();
            return cur;
        }
        cur = cur->next;
    }

    if (!create) {
        unlock_table();
        return NULL;
    }

    NvnSideObj *obj = (NvnSideObj *)calloc(1, sizeof(NvnSideObj));
    if (!obj) {
        unlock_table();
        return NULL;
    }
    obj->key = key;
    obj->next = g_obj_table[h];
    g_obj_table[h] = obj;
    unlock_table();
    return obj;
}

static void drop_obj(const void *ptr)
{
    if (!ptr) return;
    uint64_t key = (uint64_t)(uintptr_t)ptr;
    unsigned h = obj_hash(key);

    lock_table();
    NvnSideObj **pp = &g_obj_table[h];
    while (*pp) {
        if ((*pp)->key == key) {
            NvnSideObj *to_free = *pp;
            *pp = to_free->next;
            if (to_free->pool_items) free(to_free->pool_items);
            free(to_free);
            break;
        }
        pp = &(*pp)->next;
    }
    unlock_table();
}

void nvn_objects_init(void)
{
    /* already initialized statically */
}

/* ---------------------------------------------------------------- Device */

static void *g_active_device = NULL;

void nvn_obj_device_builder_set_defaults(void *builder)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (!b) return;
    b->flags = 0;
}

void nvn_obj_device_builder_set_flags(void *builder, int32_t flags)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) b->flags = flags;
}

int32_t nvn_obj_device_builder_get_flags(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? b->flags : 0;
}

int32_t nvn_obj_device_initialize(void *device, const void *builder)
{
    NvnSideObj *d = get_obj(device, 1);
    NvnSideObj *b = get_obj(builder, 0);
    if (!d) return 0;
    d->type = OBJ_DEVICE;
    d->flags = b ? b->flags : 0;
    g_active_device = device;
    {
        static int vk_booted = 0;
        if (!vk_booted) {
            extern int window_create_vulkan(int width, int height, const char *title);
            extern int nvn_vk_init(void);
            vk_booted = 1;
            if (window_create_vulkan(1280, 720, "1-2-Switch (Recomp)")) {
                nvn_vk_init();
            }
        }
    }
    return 1;
}

void nvn_obj_device_finalize(void *device)
{
    if (g_active_device == device) g_active_device = NULL;
    drop_obj(device);
}

/* ---------------------------------------------------------------- Queue */

void nvn_obj_queue_builder_set_defaults(void *builder)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (!b) return;
    b->flags = 0;
    b->priority = 100; /* normal */
    b->size = 65536;   /* default command memory */
}

void nvn_obj_queue_builder_set_flags(void *builder, int32_t flags)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) b->flags = flags;
}

void nvn_obj_queue_builder_set_command_memory_size(void *builder, size_t size)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) b->size = (uint64_t)size;
}

void nvn_obj_queue_builder_set_compute_memory_size(void *builder, size_t size)
{
    (void)builder; (void)size;
}

void nvn_obj_queue_builder_set_control_memory_size(void *builder, size_t size)
{
    (void)builder; (void)size;
}

void nvn_obj_queue_builder_set_command_flush_threshold(void *builder, size_t size)
{
    (void)builder; (void)size;
}

void nvn_obj_queue_builder_set_queue_priority(void *builder, int32_t priority)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) b->priority = priority;
}

void nvn_obj_queue_builder_set_queue_memory(void *builder, void *memory, size_t size)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) {
        b->memory = memory;
        b->size = (uint64_t)size;
    }
}

int32_t nvn_obj_queue_builder_get_flags(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? b->flags : 0;
}

size_t nvn_obj_queue_builder_get_command_memory_size(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? (size_t)b->size : 65536;
}

size_t nvn_obj_queue_builder_get_compute_memory_size(const void *builder)
{
    (void)builder; return 262144;
}

size_t nvn_obj_queue_builder_get_control_memory_size(const void *builder)
{
    (void)builder; return 16384;
}

size_t nvn_obj_queue_builder_get_command_flush_threshold(const void *builder)
{
    (void)builder; return 0;
}

int32_t nvn_obj_queue_builder_get_queue_priority(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? b->priority : 100;
}

void *nvn_obj_queue_builder_get_memory(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? b->memory : NULL;
}

size_t nvn_obj_queue_builder_get_memory_size(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? (size_t)b->size : 0;
}

size_t nvn_obj_queue_builder_get_queue_memory_size(const void *builder)
{
    (void)builder; return 65536 + 262144 + 16384;
}

int32_t nvn_obj_queue_initialize(void *queue, const void *builder)
{
    NvnSideObj *q = get_obj(queue, 1);
    NvnSideObj *b = get_obj(builder, 0);
    if (!q) return 0;
    q->type = OBJ_QUEUE;
    if (b) {
        q->flags = b->flags;
        q->priority = b->priority;
        q->memory = b->memory;
        q->size = b->size;
    }
    return 1;
}

void nvn_obj_queue_finalize(void *queue)
{
    drop_obj(queue);
}

int32_t nvn_obj_queue_acquire_texture(void *queue, void *window, int32_t texture_idx)
{
    (void)queue; (void)window; (void)texture_idx;
    return 1;
}

void nvn_obj_queue_present_texture(void *queue, void *window, int32_t texture_idx)
{
    (void)queue; (void)window; (void)texture_idx;
    extern int nvn_replay_has_drawn(void);
    extern int nvn_replay_is_recording(void);
    if (nvn_replay_has_drawn() && !nvn_replay_is_recording())
        return;
    /* Present the frame to the Vulkan display surface */
    nvn_vk_present();
}

/* ---------------------------------------------------------------- Window */

void nvn_obj_window_builder_set_defaults(void *builder)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (!b) return;
    b->interval = 1;
    b->num_textures = 0;
    b->active_textures = 0;
}

void nvn_obj_window_builder_set_device(void *builder, void *device)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) b->device = device;
}

void nvn_obj_window_builder_set_textures(void *builder, int32_t count, void *const *textures)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (!b) return;
    if (count > 16) count = 16;
    b->num_textures = count;
    b->active_textures = count;
    for (int i = 0; i < count; i++) {
        b->textures[i] = textures ? textures[i] : NULL;
    }
}

void nvn_obj_window_builder_set_present_interval(void *builder, int32_t interval)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) b->interval = interval;
}

void nvn_obj_window_builder_set_num_active_textures(void *builder, int32_t count)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) b->active_textures = count;
}

int32_t nvn_obj_window_builder_get_present_interval(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? b->interval : 1;
}

int32_t nvn_obj_window_builder_get_num_textures(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? b->num_textures : 0;
}

int32_t nvn_obj_window_builder_get_num_active_textures(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? b->active_textures : 0;
}

void *nvn_obj_window_builder_get_texture(const void *builder, int32_t index)
{
    NvnSideObj *b = get_obj(builder, 0);
    if (!b || index < 0 || index >= b->num_textures) return NULL;
    return b->textures[index];
}

static void *g_win_textures[16];
static int   g_win_tex_count = 0;

int32_t nvn_obj_window_initialize(void *window, const void *builder)
{
    NvnSideObj *w = get_obj(window, 1);
    NvnSideObj *b = get_obj(builder, 0);
    if (!w) return 0;
    w->type = OBJ_WINDOW;
    if (b) {
        w->interval = b->interval;
        w->num_textures = b->num_textures;
        w->active_textures = b->active_textures;
        g_win_tex_count = 0;
        for (int i = 0; i < b->num_textures; i++) {
            w->textures[i] = b->textures[i];
            if (g_win_tex_count < 16)
                g_win_textures[g_win_tex_count++] = b->textures[i];
        }
    }
    return 1;
}

int nvn_obj_is_window_texture(const void *tex)
{
    if (!tex) return 0;
    extern uint8_t *g_guest_base;
    uintptr_t p = (uintptr_t)tex;
    uintptr_t gb = (uintptr_t)g_guest_base;
    for (int i = 0; i < g_win_tex_count; i++) {
        uintptr_t wt = (uintptr_t)g_win_textures[i];
        if (!wt) continue;
        if (p == wt || (gb && p == gb + wt) || (gb && wt == gb + p))
            return 1;
    }
    return 0;
}

void nvn_obj_window_finalize(void *window)
{
    drop_obj(window);
}

int32_t nvn_obj_window_acquire_texture(void *window, void *sync, int32_t *out_idx)
{
    extern void window_poll_events(void);
    window_poll_events();
    (void)sync;
    static int32_t s_next_idx = 0;
    NvnSideObj *w = get_obj(window, 0);
    int total = (w && w->active_textures > 0) ? w->active_textures : 2;
    if (out_idx) {
        *out_idx = s_next_idx % total;
        s_next_idx++;
    }
    return 0; /* NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS */
}

void nvn_obj_window_set_present_interval(void *window, int32_t interval)
{
    NvnSideObj *w = get_obj(window, 1);
    if (w) w->interval = interval;
}

int32_t nvn_obj_window_get_present_interval(const void *window)
{
    NvnSideObj *w = get_obj(window, 0);
    return w ? w->interval : 1;
}

int32_t nvn_obj_window_get_num_textures(const void *window)
{
    NvnSideObj *w = get_obj(window, 0);
    return w ? w->num_textures : 0;
}

int32_t nvn_obj_window_get_num_active_textures(const void *window)
{
    NvnSideObj *w = get_obj(window, 0);
    return w ? w->active_textures : 0;
}

void nvn_obj_window_set_num_active_textures(void *window, int32_t count)
{
    NvnSideObj *w = get_obj(window, 1);
    if (w) w->active_textures = count;
}

/* ---------------------------------------------------------------- Memory Pool */

void nvn_obj_memory_pool_builder_set_defaults(void *builder)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) {
        b->memory = NULL;
        b->size = 0;
        b->flags = 0;
    }
}

void nvn_obj_memory_pool_builder_set_device(void *builder, void *device)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) b->device = device;
}

void nvn_obj_memory_pool_builder_set_flags(void *builder, int32_t flags)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) b->flags = flags;
}

void nvn_obj_memory_pool_builder_set_storage(void *builder, void *memory, size_t size)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) {
        b->memory = memory;
        b->size = (uint64_t)size;
    }
}

void *nvn_obj_memory_pool_builder_get_device(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? b->device : g_active_device;
}

void *nvn_obj_memory_pool_builder_get_memory(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? b->memory : NULL;
}

size_t nvn_obj_memory_pool_builder_get_size(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? (size_t)b->size : 0;
}

int32_t nvn_obj_memory_pool_builder_get_flags(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? b->flags : 0;
}

int32_t nvn_obj_memory_pool_initialize(void *pool, const void *builder)
{
    NvnSideObj *p = get_obj(pool, 1);
    NvnSideObj *b = get_obj(builder, 0);
    if (!p) return 0;
    p->type = OBJ_MEMPOOL;
    if (b) {
        p->memory = b->memory;
        p->size   = b->size;
        p->flags  = b->flags;
        p->device = b->device;
    }
    return 1;
}

void nvn_obj_memory_pool_finalize(void *pool)
{
    drop_obj(pool);
}

void *nvn_obj_memory_pool_map(const void *pool)
{
    NvnSideObj *p = get_obj(pool, 0);
    return p ? p->memory : NULL;
}

size_t nvn_obj_memory_pool_get_size(const void *pool)
{
    NvnSideObj *p = get_obj(pool, 0);
    return p ? (size_t)p->size : 0;
}

int32_t nvn_obj_memory_pool_get_flags(const void *pool)
{
    NvnSideObj *p = get_obj(pool, 0);
    return p ? p->flags : 0;
}

uint64_t nvn_obj_memory_pool_get_buffer_address(const void *pool)
{
    return (uint64_t)(uintptr_t)nvn_obj_memory_pool_map(pool);
}

/* ---------------------------------------------------------------- Buffer */

void nvn_obj_buffer_builder_set_defaults(void *builder)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) {
        b->pool = 0;
        b->offset = 0;
        b->size = 0;
    }
}

void nvn_obj_buffer_builder_set_device(void *builder, void *device)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) b->device = device;
}

void nvn_obj_buffer_builder_set_storage(void *builder, void *pool, size_t offset, size_t size)
{
    NvnSideObj *b = get_obj(builder, 1);
    if (b) {
        b->pool = (uint64_t)(uintptr_t)pool;
        b->offset = (uint64_t)offset;
        b->size = (uint64_t)size;
    }
}

void *nvn_obj_buffer_builder_get_device(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? b->device : g_active_device;
}

void *nvn_obj_buffer_builder_get_memory_pool(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? (void *)(uintptr_t)b->pool : NULL;
}

size_t nvn_obj_buffer_builder_get_memory_offset(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? (size_t)b->offset : 0;
}

size_t nvn_obj_buffer_builder_get_size(const void *builder)
{
    NvnSideObj *b = get_obj(builder, 0);
    return b ? (size_t)b->size : 0;
}

int32_t nvn_obj_buffer_initialize(void *buffer, const void *builder)
{
    NvnSideObj *buf = get_obj(buffer, 1);
    NvnSideObj *b   = get_obj(builder, 0);
    if (!buf) return 0;
    buf->type = OBJ_BUFFER;
    if (b) {
        buf->pool   = b->pool;
        buf->offset = b->offset;
        buf->size   = b->size;
        NvnSideObj *mp = get_obj((void *)(uintptr_t)b->pool, 0);
        if (mp && mp->memory) {
            buf->memory = (char *)mp->memory + b->offset;
        }
    }
    return 1;
}

void nvn_obj_buffer_finalize(void *buffer)
{
    drop_obj(buffer);
}

void *nvn_obj_buffer_map(const void *buffer)
{
    NvnSideObj *buf = get_obj(buffer, 0);
    return buf ? buf->memory : NULL;
}

uint64_t nvn_obj_buffer_get_address(const void *buffer)
{
    return (uint64_t)(uintptr_t)nvn_obj_buffer_map(buffer);
}

size_t nvn_obj_buffer_get_size(const void *buffer)
{
    NvnSideObj *buf = get_obj(buffer, 0);
    return buf ? (size_t)buf->size : 0;
}

void *nvn_obj_buffer_get_memory_pool(const void *buffer)
{
    NvnSideObj *buf = get_obj(buffer, 0);
    return buf ? (void *)(uintptr_t)buf->pool : NULL;
}

size_t nvn_obj_buffer_get_memory_offset(const void *buffer)
{
    NvnSideObj *buf = get_obj(buffer, 0);
    return buf ? (size_t)buf->offset : 0;
}

/* ---------------------------------------------------------------- Texture */

int32_t nvn_obj_texture_initialize(void *texture, const void *builder)
{
    NvnSideObj *t = get_obj(texture, 1);
    if (!t) return 0;
    t->type = OBJ_TEXTURE;

    /* read properties from texture builder */
    t->flags   = (int32_t)nvn_texture_builder_get_flags((void *)builder);
    t->target  = (int32_t)nvn_texture_builder_get_target((void *)builder);
    t->format  = (int32_t)nvn_texture_builder_get_format((void *)builder);
    t->width   = (int32_t)nvn_texture_builder_get_width((void *)builder);
    t->height  = (int32_t)nvn_texture_builder_get_height((void *)builder);
    t->depth   = (int32_t)nvn_texture_builder_get_depth((void *)builder);
    t->levels  = (int32_t)nvn_texture_builder_get_levels((void *)builder);
    t->samples = (int32_t)nvn_texture_builder_get_samples((void *)builder);
    t->depth_stencil_mode = (int32_t)nvn_texture_builder_get_depth_stencil_mode((void *)builder);
    t->stride  = nvn_texture_builder_get_stride((void *)builder);
    t->storage_size = nvn_texture_builder_get_storage_size((void *)builder);
    nvn_texture_builder_get_swizzle((void *)builder, t->swizzle);
    nvn_texture_builder_get_packaged_texture_layout((void *)builder, t->layout);
    t->has_layout = nvn_texture_builder_has_packaged_layout((void *)builder);
    t->pool    = nvn_texture_builder_get_memory_pool((void *)builder);
    t->offset  = nvn_texture_builder_get_memory_offset((void *)builder);

    NvnSideObj *mp = get_obj((void *)(uintptr_t)t->pool, 0);
    if (mp && mp->memory) {
        t->memory = (char *)mp->memory + t->offset;
    }
    return 1;
}

void nvn_obj_texture_finalize(void *texture)
{
    drop_obj(texture);
}

int64_t nvn_obj_texture_get_flags(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? t->flags : 0;
}

int64_t nvn_obj_texture_get_target(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? t->target : 1;
}

int64_t nvn_obj_texture_get_format(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? t->format : 0;
}

int64_t nvn_obj_texture_get_width(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? t->width : 0;
}

int64_t nvn_obj_texture_get_height(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? t->height : 0;
}

int64_t nvn_obj_texture_get_depth(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? t->depth : 0;
}

int64_t nvn_obj_texture_get_levels(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? t->levels : 1;
}

int64_t nvn_obj_texture_get_samples(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? t->samples : 1;
}

int64_t nvn_obj_texture_get_stride(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? t->stride : 0;
}

int64_t nvn_obj_texture_get_storage_size(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? t->storage_size : 0;
}

uint64_t nvn_obj_texture_get_memory_offset(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? t->offset : 0;
}

uint64_t nvn_obj_texture_get_pool(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? t->pool : 0;
}

uint64_t nvn_obj_texture_get_texture_address(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? (uint64_t)(uintptr_t)t->memory : 0;
}

int64_t nvn_obj_texture_get_depth_stencil_mode(const void *texture)
{
    NvnSideObj *t = get_obj(texture, 0);
    return t ? t->depth_stencil_mode : 0;
}

static NvnSideObj *g_tex_pools[64];
static int g_tex_pool_count = 0;

int32_t nvn_obj_texture_pool_initialize(void *pool, void *memory_pool, size_t offset, int32_t count)
{
    NvnSideObj *tp = get_obj(pool, 1);
    if (!tp) return 0;
    tp->type = OBJ_TEXPOOL;
    tp->pool = (uint64_t)(uintptr_t)memory_pool;
    tp->offset = (uint64_t)offset;
    tp->descriptor_count = count > 0 ? count : 0;
    if (tp->descriptor_count > 0) {
        tp->pool_items = (void **)calloc((size_t)tp->descriptor_count, sizeof(void *));
        tp->pool_descs = (NvnTexDesc *)calloc((size_t)tp->descriptor_count, sizeof(NvnTexDesc));
    }
    int seen = 0;
    for (int i = 0; i < g_tex_pool_count; i++) {
        if (g_tex_pools[i] == tp) { seen = 1; break; }
    }
    if (!seen && g_tex_pool_count < 64) {
        g_tex_pools[g_tex_pool_count++] = tp;
    }
    return 1;
}

void nvn_obj_texture_pool_finalize(void *pool)
{
    NvnSideObj *tp = get_obj(pool, 0);
    if (tp) {
        for (int i = 0; i < g_tex_pool_count; i++) {
            if (g_tex_pools[i] == tp) {
                for (int j = i; j + 1 < g_tex_pool_count; j++) g_tex_pools[j] = g_tex_pools[j + 1];
                g_tex_pools[--g_tex_pool_count] = NULL;
                break;
            }
        }
        if (tp->pool_descs) {
            free(tp->pool_descs);
            tp->pool_descs = NULL;
        }
    }
    drop_obj(pool);
}

void nvn_obj_texture_pool_register_texture(void *pool, int32_t id, const void *texture, const void *view)
{
    NvnSideObj *tp = get_obj(pool, 0);
    if (tp && tp->pool_items && id >= 0 && id < tp->descriptor_count) {
        tp->pool_items[id] = (void *)texture;
        if (tp->pool_descs && texture) {
            NvnSideObj *t = get_obj(texture, 0);
            if (t && t->width > 0 && t->height > 0) {
                tp->pool_descs[id].memory = t->memory;
                tp->pool_descs[id].width  = t->width;
                tp->pool_descs[id].height = t->height;
                tp->pool_descs[id].format = t->format;
                tp->pool_descs[id].flags  = t->flags;
                memcpy(tp->pool_descs[id].swizzle, t->swizzle, 4);
                memcpy(tp->pool_descs[id].layout, t->layout, 8);
                tp->pool_descs[id].has_layout = t->has_layout;
                tp->pool_descs[id].has_swizzle = 0;
                if (view) {
                    const uint8_t *vb = (const uint8_t *)view;
                    if (vb[0] == 'S' && vb[1] == 'W' && vb[2] == 'Z' && vb[3] == 1) {
                        memcpy(tp->pool_descs[id].swizzle, vb + 4, 4);
                        tp->pool_descs[id].has_swizzle = 1;
                    }
                }
            }
        }
        int seen = 0;
        for (int i = 0; i < g_tex_pool_count; i++) {
            if (g_tex_pools[i] == tp) { seen = 1; break; }
        }
        if (!seen && g_tex_pool_count < 64) {
            g_tex_pools[g_tex_pool_count++] = tp;
        }
    }
}

int nvn_obj_get_texture_info_by_id(int32_t tex_id, void **out_mem, int32_t *out_w, int32_t *out_h, int32_t *out_fmt)
{
    if (tex_id < 0) return 0;
    for (int i = g_tex_pool_count - 1; i >= 0; i--) {
        NvnSideObj *tp = g_tex_pools[i];
        if (!tp || !tp->pool_items || tex_id >= tp->descriptor_count) continue;
        if (tp->pool_descs && tp->pool_descs[tex_id].memory &&
            tp->pool_descs[tex_id].width > 0 && tp->pool_descs[tex_id].height > 0) {
            if (out_mem) *out_mem = tp->pool_descs[tex_id].memory;
            if (out_w)   *out_w   = tp->pool_descs[tex_id].width;
            if (out_h)   *out_h   = tp->pool_descs[tex_id].height;
            if (out_fmt) *out_fmt = tp->pool_descs[tex_id].format;
            return 1;
        }
        void *tex = tp->pool_items[tex_id];
        if (!tex) continue;
        NvnSideObj *t = get_obj(tex, 0);
        if (!t || !t->memory || t->width <= 0 || t->height <= 0) continue;
        if (out_mem) *out_mem = t->memory;
        if (out_w)   *out_w   = t->width;
        if (out_h)   *out_h   = t->height;
        if (out_fmt) *out_fmt = t->format;
        return 1;
    }
    return 0;
}

int nvn_obj_get_texture_meta_by_id(int32_t tex_id, uint8_t out_swizzle[4], uint8_t out_layout[8], int32_t *out_has_layout)
{
    if (tex_id < 0) return 0;
    for (int i = g_tex_pool_count - 1; i >= 0; i--) {
        NvnSideObj *tp = g_tex_pools[i];
        if (!tp || !tp->pool_items || tex_id >= tp->descriptor_count) continue;
        if (tp->pool_descs && tp->pool_descs[tex_id].memory &&
            tp->pool_descs[tex_id].width > 0 && tp->pool_descs[tex_id].height > 0) {
            if (out_swizzle) memcpy(out_swizzle, tp->pool_descs[tex_id].swizzle, 4);
            if (out_layout)  memcpy(out_layout, tp->pool_descs[tex_id].layout, 8);
            if (out_has_layout) *out_has_layout = tp->pool_descs[tex_id].has_layout;
            return 1;
        }
        void *tex = tp->pool_items[tex_id];
        if (!tex) continue;
        NvnSideObj *t = get_obj(tex, 0);
        if (!t || !t->memory || t->width <= 0 || t->height <= 0) continue;
        if (out_swizzle) memcpy(out_swizzle, t->swizzle, 4);
        if (out_layout)  memcpy(out_layout, t->layout, 8);
        if (out_has_layout) *out_has_layout = t->has_layout;
        return 1;
    }
    return 0;
}

int nvn_obj_texture_has_explicit_swizzle(int32_t tex_id)
{
    if (tex_id < 0) return 0;
    for (int i = g_tex_pool_count - 1; i >= 0; i--) {
        NvnSideObj *tp = g_tex_pools[i];
        if (!tp || !tp->pool_items || tex_id >= tp->descriptor_count) continue;
        if (tp->pool_descs && tp->pool_descs[tex_id].memory &&
            tp->pool_descs[tex_id].width > 0 && tp->pool_descs[tex_id].height > 0) {
            return tp->pool_descs[tex_id].has_swizzle ? 1 : 0;
        }
        if (tp->pool_items[tex_id]) return 0;
    }
    return 0;
}

void *nvn_obj_get_texture_ptr_by_id(int32_t tex_id)
{
    if (tex_id < 0) return NULL;
    for (int i = g_tex_pool_count - 1; i >= 0; i--) {
        NvnSideObj *tp = g_tex_pools[i];
        if (!tp || !tp->pool_items || tex_id >= tp->descriptor_count) continue;
        if (tp->pool_items[tex_id]) return tp->pool_items[tex_id];
    }
    return NULL;
}

int32_t nvn_obj_texture_pool_get_size(const void *pool)
{
    NvnSideObj *tp = get_obj(pool, 0);
    return tp ? tp->descriptor_count : 0;
}

/* ---------------------------------------------------------------- Sampler */

int32_t nvn_obj_sampler_initialize(void *sampler, const void *builder)
{
    NvnSideObj *s = get_obj(sampler, 1);
    if (!s) return 0;
    s->type = OBJ_SAMPLER;
    s->min_filter       = (uint8_t)nvn_sampler_builder_get_min_mag_filter((void *)builder);
    s->mag_filter       = s->min_filter;
    s->wrap_s           = (uint8_t)nvn_sampler_builder_get_wrap_mode((void *)builder);
    s->wrap_t           = (uint8_t)nvn_sampler_builder_get_wrap_mode_t((void *)builder);
    s->wrap_r           = s->wrap_s;
    s->compare_mode     = (uint8_t)nvn_sampler_builder_get_compare((void *)builder);
    s->reduction_filter = (uint8_t)nvn_sampler_builder_get_reduction_filter((void *)builder);
    s->max_anisotropy   = (float)nvn_sampler_builder_get_max_anisotropy((void *)builder);
    s->lod_bias         = nvn_sampler_builder_get_lod_bias((void *)builder);
    return 1;
}

void nvn_obj_sampler_finalize(void *sampler)
{
    drop_obj(sampler);
}

int64_t nvn_obj_sampler_get_min_mag_filter(const void *sampler)
{
    NvnSideObj *s = get_obj(sampler, 0);
    return s ? s->min_filter : 0;
}

int64_t nvn_obj_sampler_get_wrap_mode(const void *sampler)
{
    NvnSideObj *s = get_obj(sampler, 0);
    return s ? s->wrap_s : 0;
}

int64_t nvn_obj_sampler_get_compare(const void *sampler)
{
    NvnSideObj *s = get_obj(sampler, 0);
    return s ? s->compare_mode : 0;
}

int64_t nvn_obj_sampler_get_reduction_filter(const void *sampler)
{
    NvnSideObj *s = get_obj(sampler, 0);
    return s ? s->reduction_filter : 0;
}

int64_t nvn_obj_sampler_get_max_anisotropy(const void *sampler)
{
    NvnSideObj *s = get_obj(sampler, 0);
    return s ? (int64_t)s->max_anisotropy : 1;
}

float nvn_obj_sampler_get_lod_bias(const void *sampler)
{
    NvnSideObj *s = get_obj(sampler, 0);
    return s ? s->lod_bias : 0.0f;
}

static void *g_sampler_pools[64];
static int   g_sampler_pool_count = 0;

int32_t nvn_obj_sampler_pool_initialize(void *pool, void *memory_pool, size_t offset, int32_t count)
{
    NvnSideObj *sp = get_obj(pool, 1);
    if (!sp) return 0;
    sp->type = OBJ_SAMPLERPOOL;
    sp->pool = (uint64_t)(uintptr_t)memory_pool;
    sp->offset = (uint64_t)offset;
    sp->descriptor_count = count > 0 ? count : 0;
    if (sp->descriptor_count > 0) {
        sp->pool_items = (void **)calloc((size_t)sp->descriptor_count, sizeof(void *));
        sp->pool_smp_wraps = (uint16_t *)calloc((size_t)sp->descriptor_count, sizeof(uint16_t));
    }
    int found = 0;
    for (int i = 0; i < g_sampler_pool_count; i++) {
        if (g_sampler_pools[i] == pool) { found = 1; break; }
    }
    if (!found && g_sampler_pool_count < 64) {
        g_sampler_pools[g_sampler_pool_count++] = pool;
    }
    return 1;
}

void nvn_obj_sampler_pool_finalize(void *pool)
{
    for (int i = 0; i < g_sampler_pool_count; i++) {
        if (g_sampler_pools[i] == pool) {
            for (int j = i; j + 1 < g_sampler_pool_count; j++) g_sampler_pools[j] = g_sampler_pools[j + 1];
            g_sampler_pools[--g_sampler_pool_count] = NULL;
            break;
        }
    }
    NvnSideObj *sp = get_obj(pool, 0);
    if (sp && sp->pool_smp_wraps) {
        free(sp->pool_smp_wraps);
        sp->pool_smp_wraps = NULL;
    }
    drop_obj(pool);
}

void nvn_obj_sampler_pool_register_sampler(void *pool, int32_t id, const void *sampler)
{
    NvnSideObj *sp = get_obj(pool, 0);
    if (sp && sp->pool_items && id >= 0 && id < sp->descriptor_count) {
        sp->pool_items[id] = (void *)sampler;
        if (sp->pool_smp_wraps) {
            NvnSideObj *s = get_obj(sampler, 0);
            if (s) {
                sp->pool_smp_wraps[id] = (uint16_t)(0x8000u | (s->wrap_s & 0xffu) | ((s->wrap_t & 0xffu) << 8));
            }
        }
    }
}

void nvn_obj_sampler_pool_register_sampler_builder(void *pool, int32_t id, const void *builder)
{
    NvnSideObj *sp = get_obj(pool, 0);
    if (sp && sp->pool_items && id >= 0 && id < sp->descriptor_count) {
        sp->pool_items[id] = (void *)builder;
        if (sp->pool_smp_wraps && builder) {
            uint8_t ws = (uint8_t)nvn_sampler_builder_get_wrap_mode((void *)builder);
            uint8_t wt = (uint8_t)nvn_sampler_builder_get_wrap_mode_t((void *)builder);
            sp->pool_smp_wraps[id] = (uint16_t)(0x8000u | ws | ((uint16_t)wt << 8));
        }
    }
}

int nvn_obj_get_sampler_wrap_by_id(int32_t smp_id, int32_t *out_s, int32_t *out_t)
{
    if (smp_id < 0) return 0;
    for (int i = g_sampler_pool_count - 1; i >= 0; i--) {
        NvnSideObj *sp = get_obj(g_sampler_pools[i], 0);
        if (sp && sp->pool_smp_wraps && smp_id < sp->descriptor_count) {
            uint16_t v = sp->pool_smp_wraps[smp_id];
            if (v & 0x8000u) {
                if (out_s) *out_s = (int32_t)(v & 0xffu);
                if (out_t) *out_t = (int32_t)((v >> 8) & 0xffu);
                return 1;
            }
        }
    }
    return 0;
}

int32_t nvn_obj_sampler_pool_get_size(const void *pool)
{
    NvnSideObj *sp = get_obj(pool, 0);
    return sp ? sp->descriptor_count : 0;
}

/* ---------------------------------------------------------------- Sync */

int32_t nvn_obj_sync_initialize(void *sync, void *device)
{
    NvnSideObj *s = get_obj(sync, 1);
    if (!s) return 0;
    s->type = OBJ_SYNC;
    s->device = device;
    return 1;
}

void nvn_obj_sync_finalize(void *sync)
{
    drop_obj(sync);
}

int32_t nvn_obj_sync_wait(void *sync, uint64_t timeout_ns)
{
    (void)sync; (void)timeout_ns;
    return 0; /* NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED */
}
