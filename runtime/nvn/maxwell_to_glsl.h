#ifndef MAXWELL_TO_GLSL_H
#define MAXWELL_TO_GLSL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Translate a Tegra X1 Maxwell NVN binary shader (starting at the 0x12345678
 * 48-byte NVN header, followed by 80-byte SPH at +0x30 and SASS at +0x80)
 * into GLSL 450 suitable for ssbu_glslang.dll -> SPIR-V.
 *
 * stage: 0 = vertex shader, 1 = fragment shader.
 * Returns 1 on success (out_glsl NUL-terminated), 0 if unsupported/fallback needed.
 */
int maxwell_to_glsl(const void *nvn_shader_data, size_t max_bytes,
                    int stage, char *out_glsl, size_t out_cap);
int maxwell_to_glsl_ex(const void *nvn_shader_data, size_t max_bytes,
                       const void *nvn_shader_ctrl, int stage,
                       char *out_glsl, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* MAXWELL_TO_GLSL_H */
