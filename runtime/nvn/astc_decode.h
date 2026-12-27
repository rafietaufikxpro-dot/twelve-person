#ifndef ASTC_DECODE_H
#define ASTC_DECODE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Decodes a pitch-linear sequence of 128-bit ASTC 2D LDR blocks into tightly
 * packed RGBA8888 pixels (dst_rgba must hold width * height * 4 bytes).
 * Supports all 14 standard 2D block footprints (4x4 through 12x12).
 * Returns 1 on success, 0 on invalid arguments.
 */
int astc_decode_image_rgba8(const uint8_t *src_blocks,
                            uint32_t width, uint32_t height,
                            uint32_t blk_w, uint32_t blk_h,
                            int is_srgb, uint8_t *dst_rgba);

#ifdef __cplusplus
}
#endif

#endif /* ASTC_DECODE_H */
