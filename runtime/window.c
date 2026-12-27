/* The window of the guest: the host's window that the game draws into.
 *
 * The window is made with SDL. The graphics runtime puts what the game drew into
 * the picture of this window and shows it.
 */
#include "window.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

static SDL_Window *g_window = NULL;
static SDL_Renderer *g_renderer = NULL;
static int g_width = 1280;
static int g_height = 720;
static int g_open = 0;
static uint64_t g_frames = 0;

int window_create(int width, int height, const char *title)
{
    if (g_window)
        return 1;

    if (width <= 0)
        width = 1280;
    if (height <= 0)
        height = 720;

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "the window could not be started: %s\n", SDL_GetError());
        return 0;
    }

    SDL_Window *window = SDL_CreateWindow(title ? title : "Nintendo Switch",
                                          width, height,
                                          SDL_WINDOW_RESIZABLE |
                                          SDL_WINDOW_VULKAN);
    if (!window) {
        fprintf(stderr, "the window could not be made: %s\n", SDL_GetError());
        return 0;
    }

    SDL_Renderer *renderer = SDL_CreateRenderer(window, NULL);
    if (!renderer) {
        fprintf(stderr, "the renderer could not be made: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        return 0;
    }

    g_window = window;
    g_renderer = renderer;
    g_width = width;
    g_height = height;
    g_open = 1;
    return 1;
}

/* Open the window without an SDL renderer, for backends (Vulkan) that manage
   their own swap chain.  window_create() may also be called first; if the
   window is already open this is a no-op. */
int window_create_vulkan(int width, int height, const char *title)
{
    if (g_window)
        return 1;

    if (width  <= 0) width  = 1280;
    if (height <= 0) height = 720;

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "the window could not be started: %s\n", SDL_GetError());
        return 0;
    }

    SDL_Window *window = SDL_CreateWindow(title ? title : "Nintendo Switch",
                                          width, height,
                                          SDL_WINDOW_RESIZABLE |
                                          SDL_WINDOW_VULKAN);
    if (!window) {
        fprintf(stderr, "the window could not be made: %s\n", SDL_GetError());
        return 0;
    }

    g_window  = window;
    g_renderer = NULL;   /* no SDL renderer in Vulkan mode */
    g_width   = width;
    g_height  = height;
    g_open    = 1;
    return 1;
}

void window_destroy(void)
{
    if (g_renderer) {
        SDL_DestroyRenderer(g_renderer);
        g_renderer = NULL;
    }
    if (g_window) {
        SDL_DestroyWindow(g_window);
        g_window = NULL;
    }
    g_open = 0;
}

void window_poll_events(void)
{
    if (!g_window)
        return;

    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT ||
            event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
            (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE && getenv("CAPTURE_FRAME") == NULL)) {
            g_open = 0;
            fprintf(stderr, "window: close requested, exiting.\n");
            fflush(stderr);
            extern void nn_movie_stop(void);
            nn_movie_stop();
            _exit(0);
        } else if (event.type == SDL_EVENT_WINDOW_RESIZED) {
            g_width = event.window.data1;
            g_height = event.window.data2;
        }
    }
}

void window_size(int *out_width, int *out_height)
{
    if (out_width)
        *out_width = g_width;
    if (out_height)
        *out_height = g_height;
}

int window_is_open(void)
{
    return g_open;
}

uint64_t window_frame_count(void)
{
    return g_frames;
}

struct SDL_Window *window_sdl(void)
{
    return g_window;
}
