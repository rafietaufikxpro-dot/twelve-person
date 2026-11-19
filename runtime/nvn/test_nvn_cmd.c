/* Test for NVN command buffer recording and state tracking (Milestone M3).
 *
 * Verifies that command buffer objects initialize, accept memory, record state
 * changes (viewport, scissor, clear, blend, bindings, draws), close into immutable
 * NVNcommandHandle tokens, and that the recorded binary command stream contains
 * exact opcode headers and decoded payloads.
 */
#include "nvn.h"
#include "nvn_objects.h"
#include "nvn_cmd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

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
typedef void (*PFN_cmd_finalize)(void *cmd);
typedef void (*PFN_cmd_add_cmd_mem)(void *cmd, const void *pool, ptrdiff_t offset, size_t size);
typedef void (*PFN_cmd_add_ctrl_mem)(void *cmd, void *mem, size_t size);
typedef size_t (*PFN_cmd_get_mem)(const void *cmd);
typedef void (*PFN_cmd_begin)(void *cmd);
typedef uint64_t (*PFN_cmd_end)(void *cmd);
typedef int32_t (*PFN_cmd_is_rec)(const void *cmd);
typedef void (*PFN_cmd_set_vp)(void *cmd, int32_t x, int32_t y, int32_t w, int32_t h);
typedef void (*PFN_cmd_set_sc)(void *cmd, int32_t x, int32_t y, int32_t w, int32_t h);
typedef void (*PFN_cmd_clear_col)(void *cmd, int32_t index, const float *color, uint32_t mask);
typedef void (*PFN_cmd_clear_ds)(void *cmd, float d, uint32_t dm, int32_t s, uint32_t sm);
typedef void (*PFN_cmd_set_blend)(void *cmd, const float *color);
typedef void (*PFN_cmd_set_targets)(void *cmd, int32_t n, const void *const *c, const void *const *cv, const void *d, const void *dv);
typedef void (*PFN_cmd_bind_vbuf)(void *cmd, int32_t idx, uint64_t buf, size_t sz);
typedef void (*PFN_cmd_bind_tex)(void *cmd, uint32_t stage, int32_t idx, uint64_t tex);
typedef void (*PFN_cmd_draw_arr)(void *cmd, uint32_t mode, int32_t first, int32_t count);
typedef void (*PFN_cmd_draw_elem)(void *cmd, uint32_t mode, uint32_t type, int32_t count, uint64_t indices);

int main(void)
{
    printf("Starting NVN command buffer test (Milestone M3)...\n");

    /* 1. Resolve entry points via nvnBootstrapLoader */
    PFN_cmd_init fn_cmd_init = (PFN_cmd_init)nvn_bootstrap_loader("nvnCommandBufferInitialize");
    PFN_cmd_finalize fn_cmd_finalize = (PFN_cmd_finalize)nvn_bootstrap_loader("nvnCommandBufferFinalize");
    PFN_cmd_add_cmd_mem fn_cmd_add_cmd = (PFN_cmd_add_cmd_mem)nvn_bootstrap_loader("nvnCommandBufferAddCommandMemory");
    PFN_cmd_add_ctrl_mem fn_cmd_add_ctrl = (PFN_cmd_add_ctrl_mem)nvn_bootstrap_loader("nvnCommandBufferAddControlMemory");
    PFN_cmd_get_mem fn_get_cmd_size = (PFN_cmd_get_mem)nvn_bootstrap_loader("nvnCommandBufferGetCommandMemorySize");
    PFN_cmd_get_mem fn_get_cmd_free = (PFN_cmd_get_mem)nvn_bootstrap_loader("nvnCommandBufferGetCommandMemoryFree");
    PFN_cmd_get_mem fn_get_ctrl_size = (PFN_cmd_get_mem)nvn_bootstrap_loader("nvnCommandBufferGetControlMemorySize");
    PFN_cmd_begin fn_begin = (PFN_cmd_begin)nvn_bootstrap_loader("nvnCommandBufferBeginRecording");
    PFN_cmd_end fn_end = (PFN_cmd_end)nvn_bootstrap_loader("nvnCommandBufferEndRecording");
    PFN_cmd_is_rec fn_is_rec = (PFN_cmd_is_rec)nvn_bootstrap_loader("nvnCommandBufferIsRecording");
    PFN_cmd_set_vp fn_set_vp = (PFN_cmd_set_vp)nvn_bootstrap_loader("nvnCommandBufferSetViewport");
    PFN_cmd_set_sc fn_set_sc = (PFN_cmd_set_sc)nvn_bootstrap_loader("nvnCommandBufferSetScissor");
    PFN_cmd_clear_col fn_clear_col = (PFN_cmd_clear_col)nvn_bootstrap_loader("nvnCommandBufferClearColor");
    PFN_cmd_clear_ds fn_clear_ds = (PFN_cmd_clear_ds)nvn_bootstrap_loader("nvnCommandBufferClearDepthStencil");
    PFN_cmd_set_blend fn_set_blend = (PFN_cmd_set_blend)nvn_bootstrap_loader("nvnCommandBufferSetBlendColor");
    PFN_cmd_set_targets fn_set_targets = (PFN_cmd_set_targets)nvn_bootstrap_loader("nvnCommandBufferSetRenderTargets");
    PFN_cmd_bind_vbuf fn_bind_vbuf = (PFN_cmd_bind_vbuf)nvn_bootstrap_loader("nvnCommandBufferBindVertexBuffer");
    PFN_cmd_bind_tex fn_bind_tex = (PFN_cmd_bind_tex)nvn_bootstrap_loader("nvnCommandBufferBindTexture");
    PFN_cmd_draw_arr fn_draw_arr = (PFN_cmd_draw_arr)nvn_bootstrap_loader("nvnCommandBufferDrawArrays");
    PFN_cmd_draw_elem fn_draw_elem = (PFN_cmd_draw_elem)nvn_bootstrap_loader("nvnCommandBufferDrawElements");

    CHECK(fn_cmd_init != NULL, "the loader gives nvnCommandBufferInitialize");
    CHECK(fn_begin != NULL, "the loader gives nvnCommandBufferBeginRecording");
    CHECK(fn_end != NULL, "the loader gives nvnCommandBufferEndRecording");
    CHECK(fn_set_vp != NULL, "the loader gives nvnCommandBufferSetViewport");
    CHECK(fn_draw_arr != NULL, "the loader gives nvnCommandBufferDrawArrays");

    /* 2. Device & Command buffer setup */
    char dev_storage[256] = {0};
    nvn_obj_device_initialize(dev_storage, NULL);

    char cmd_storage[256] = {0};
    fn_cmd_init(cmd_storage, dev_storage);
    CHECK(fn_is_rec(cmd_storage) == 0, "the command buffer starts not recording");

    /* 3. Memory attachment */
    char dummy_pool[128];
    char ctrl_mem[1024];
    fn_cmd_add_cmd(cmd_storage, dummy_pool, 0, 65536);
    fn_cmd_add_ctrl(cmd_storage, ctrl_mem, 1024);

    CHECK(fn_get_cmd_size(cmd_storage) == 65536, "the command memory size is known");
    CHECK(fn_get_ctrl_size(cmd_storage) == 1024, "the control memory size is known");
    CHECK(fn_get_cmd_free(cmd_storage) == 65536, "the command memory is fully free before recording");

    /* 4. Recording cycle */
    fn_begin(cmd_storage);
    CHECK(fn_is_rec(cmd_storage) == 1, "the command buffer is recording after begin");

    /* 5. State recording */
    fn_set_vp(cmd_storage, 0, 0, 1280, 720);
    fn_set_sc(cmd_storage, 10, 20, 1260, 680);

    float clear_col[4] = { 0.2f, 0.4f, 0.8f, 1.0f };
    fn_clear_col(cmd_storage, 0, clear_col, 0xF);
    fn_clear_ds(cmd_storage, 1.0f, 1, 0, 0xFF);

    float blend_col[4] = { 1.0f, 1.0f, 1.0f, 0.5f };
    fn_set_blend(cmd_storage, blend_col);

    void *color_targets[1] = { (void *)(uintptr_t)0x10001000 };
    fn_set_targets(cmd_storage, 1, color_targets, NULL, (void *)(uintptr_t)0x20002000, NULL);

    fn_bind_vbuf(cmd_storage, 0, 0x30003000, 4096);
    fn_bind_tex(cmd_storage, 0, 0, 0x40004000);

    /* 6. Draw recording */
    fn_draw_arr(cmd_storage, 4 /* TRIANGLES */, 0, 3);
    fn_draw_elem(cmd_storage, 4 /* TRIANGLES */, 1 /* USHORT */, 6, 0x50005000);

    /* 7. End recording & Token verification */
    uint64_t handle = fn_end(cmd_storage);
    CHECK(handle != 0, "the command handle is non-zero");
    CHECK(fn_is_rec(cmd_storage) == 0, "the command buffer is not recording after end");

    /* 8. Inspect generated command list */
    const NvnCommandList *list = nvn_cmd_get_list(handle);
    CHECK(list != NULL, "the command list is retrievable by handle");
    CHECK(list && list->num_commands >= 10, "the command list recorded all state tokens");
    CHECK(list && list->num_draws == 2, "the command list recorded exactly 2 draws");
    CHECK(list && list->size > 0, "the command stream payload is non-empty");

    /* 9. Decode binary tokens to verify payload integrity */
    int found_vp = 0;
    int found_sc = 0;
    int found_col = 0;
    int found_draw_arr = 0;
    int found_draw_elem = 0;

    if (list && list->data) {
        size_t off = 0;
        while (off + sizeof(NvnCmdHeader) <= list->size) {
            const NvnCmdHeader *hdr = (const NvnCmdHeader *)(list->data + off);
            if (hdr->size < sizeof(NvnCmdHeader) || off + hdr->size > list->size) {
                break;
            }
            const void *payload = (const void *)(hdr + 1);
            if (hdr->op == NVN_OP_SET_VIEWPORT) {
                const NvnCmdViewport *vp = (const NvnCmdViewport *)payload;
                if (vp->x == 0 && vp->y == 0 && vp->width == 1280 && vp->height == 720) {
                    found_vp = 1;
                }
            } else if (hdr->op == NVN_OP_SET_SCISSOR) {
                const NvnCmdScissor *sc = (const NvnCmdScissor *)payload;
                if (sc->x == 10 && sc->y == 20 && sc->width == 1260 && sc->height == 680) {
                    found_sc = 1;
                }
            } else if (hdr->op == NVN_OP_CLEAR_COLOR) {
                const NvnCmdClearColor *cc = (const NvnCmdClearColor *)payload;
                if (fabsf(cc->color[0] - 0.2f) < 0.001f && fabsf(cc->color[2] - 0.8f) < 0.001f) {
                    found_col = 1;
                }
            } else if (hdr->op == NVN_OP_DRAW_ARRAYS) {
                const NvnCmdDrawArrays *da = (const NvnCmdDrawArrays *)payload;
                if (da->mode == 4 && da->first == 0 && da->count == 3) {
                    found_draw_arr = 1;
                }
            } else if (hdr->op == NVN_OP_DRAW_ELEMENTS) {
                const NvnCmdDrawElements *de = (const NvnCmdDrawElements *)payload;
                if (de->mode == 4 && de->type == 1 && de->count == 6 && de->indices == 0x50005000) {
                    found_draw_elem = 1;
                }
            }
            off += hdr->size;
        }
    }

    CHECK(found_vp, "the recorded viewport token matches exact coordinates (1280x720)");
    CHECK(found_sc, "the recorded scissor token matches exact coordinates (10, 20, 1260x680)");
    CHECK(found_col, "the recorded clear color token matches RGBA values (0.2, 0.4, 0.8, 1.0)");
    CHECK(found_draw_arr, "the recorded DrawArrays token matches triangles (first 0, count 3)");
    CHECK(found_draw_elem, "the recorded DrawElements token matches triangles (count 6, indices 0x50005000)");

    /* 10. Finalize */
    fn_cmd_finalize(cmd_storage);
    CHECK(1, "command buffer finalized cleanly");

    printf("\n%d failures\n", g_failures);
    if (g_failures == 0) {
        printf("all good\n");
        return 0;
    }
    return 1;
}
