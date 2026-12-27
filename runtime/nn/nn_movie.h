#ifndef NN_MOVIE_H
#define NN_MOVIE_H

#include <stdint.h>

/* M23: Host Video Decoder Bridge (WebM VP8/VP9 & MP4 H.264 -> live RGBA frames) */
int  nn_movie_open(const char *guest_or_host_path, uint32_t target_w, uint32_t target_h, int loop);
void nn_movie_stop(void);
int  nn_movie_is_playing(void);
const char *nn_movie_get_path(void);

/* Copies latest decoded RGBA frame into dst (must be >= w*h*4 bytes) if seq changed.
 * Returns 1 if a new frame was copied, 0 otherwise. */
int  nn_movie_copy_frame(uint8_t *dst, uint32_t max_bytes,
                         uint32_t *out_w, uint32_t *out_h, uint64_t *io_seq);

#endif /* NN_MOVIE_H */
