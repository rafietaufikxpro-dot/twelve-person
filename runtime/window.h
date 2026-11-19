/* The window of the guest: the host's window that the game draws into.
 *
 * The game draws with NVN, which the graphics runtime turns into something the
 * host can show. This is the window that the result is put into, and the place
 * where the events of the host come from.
 */
#ifndef WINDOW_H
#define WINDOW_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The window is made. The width and the height are in pixels. */
int window_create(int width, int height, const char *title);

/* The window is made without an SDL renderer, for graphics backends that manage
   their own swap chain (e.g. Vulkan).  Call this instead of window_create()
   when the Vulkan backend will own presentation. */
int window_create_vulkan(int width, int height, const char *title);

/* The window is closed. */
void window_destroy(void);

/* The events of the host are read, so the game can be told when the window is
   closed or when it changes size. */
void window_poll_events(void);

/* The size of the window's picture, which is what the game draws for. */
void window_size(int *out_width, int *out_height);

/* Whether the window is still there. */
int window_is_open(void);

/* The number of the frames that were shown. */
uint64_t window_frame_count(void);

/* The SDL_Window pointer, for the graphics backend that needs it (e.g. Vulkan
   surface creation). The caller must include SDL3/SDL.h before this header. */
struct SDL_Window *window_sdl(void);

#ifdef __cplusplus
}
#endif

#endif /* WINDOW_H */
