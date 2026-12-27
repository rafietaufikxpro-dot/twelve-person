/* M23: Host Video Decoder Bridge (WebM / MP4 -> live RGBA frames via movie_decode.py) */
#include "nn_movie.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static volatile int  g_movie_running = 0;
static volatile int  g_movie_stop_req = 0;
static uint32_t      g_movie_w = 0;
static uint32_t      g_movie_h = 0;
static uint64_t      g_movie_seq = 0;
static uint8_t      *g_movie_buf = NULL;
static uint32_t      g_movie_buf_bytes = 0;
static char          g_movie_cur_path[512] = {0};

#ifdef _WIN32
static CRITICAL_SECTION g_movie_cs;
static int              g_movie_cs_init = 0;
static HANDLE           g_movie_thread = NULL;
static HANDLE           g_movie_proc = NULL;
static HANDLE           g_movie_pipe_rd = NULL;

static void movie_lock_init(void) {
    if (!g_movie_cs_init) {
        InitializeCriticalSection(&g_movie_cs);
        g_movie_cs_init = 1;
    }
}

static DWORD WINAPI movie_reader_thread(LPVOID param) {
    (void)param;
    uint32_t frame_bytes = g_movie_w * g_movie_h * 4u;
    uint8_t *tmp = (uint8_t *)malloc(frame_bytes);
    if (!tmp) {
        g_movie_running = 0;
        return 0;
    }

    while (!g_movie_stop_req && g_movie_pipe_rd) {
        uint32_t got = 0;
        while (got < frame_bytes && !g_movie_stop_req) {
            DWORD n = 0;
            if (!ReadFile(g_movie_pipe_rd, tmp + got, frame_bytes - got, &n, NULL) || n == 0) {
                got = 0;
                break;
            }
            got += (uint32_t)n;
        }
        if (got < frame_bytes) break;

        EnterCriticalSection(&g_movie_cs);
        if (g_movie_buf && g_movie_buf_bytes >= frame_bytes) {
            memcpy(g_movie_buf, tmp, frame_bytes);
            g_movie_seq++;
        }
        LeaveCriticalSection(&g_movie_cs);
    }

    free(tmp);
    g_movie_running = 0;
    return 0;
}
#endif

static void resolve_movie_path(const char *in_path, char *out, size_t out_sz) {
    if (!in_path || !out || out_sz == 0) return;
    /* Strip Switch RomFS prefixes like "Contents:/" or "rom:/" */
    const char *p = in_path;
    if (strncmp(p, "Contents:/", 10) == 0) p += 10;
    else if (strncmp(p, "rom:/", 5) == 0)  p += 5;
    while (*p == '/' || *p == '\\') p++;

    /* If already an absolute Windows path, copy directly */
    if ((p[0] && p[1] == ':') || (in_path[0] && in_path[1] == ':')) {
        snprintf(out, out_sz, "%s", in_path);
        return;
    }
    snprintf(out, out_sz, "d:/Games/onetwoswitch-recomp/game_data/romfs/%s", p);
#ifdef _WIN32
    if (GetFileAttributesA(out) == INVALID_FILE_ATTRIBUTES && strncmp(p, "movie/", 6) == 0) {
        char alt[512];
        snprintf(alt, sizeof(alt), "d:/Games/onetwoswitch-recomp/game_data/romfs/movie/%s", p);
        if (GetFileAttributesA(alt) != INVALID_FILE_ATTRIBUTES) {
            snprintf(out, out_sz, "%s", alt);
        }
    }
#endif
}

void nn_movie_stop(void) {
#ifdef _WIN32
    g_movie_stop_req = 1;
    if (g_movie_pipe_rd) {
        CloseHandle(g_movie_pipe_rd);
        g_movie_pipe_rd = NULL;
    }
    if (g_movie_proc) {
        TerminateProcess(g_movie_proc, 0);
        WaitForSingleObject(g_movie_proc, 500);
        CloseHandle(g_movie_proc);
        g_movie_proc = NULL;
    }
    if (g_movie_thread) {
        WaitForSingleObject(g_movie_thread, 500);
        CloseHandle(g_movie_thread);
        g_movie_thread = NULL;
    }
    g_movie_running = 0;
#endif
}

int nn_movie_open(const char *guest_or_host_path, uint32_t target_w, uint32_t target_h, int loop) {
    if (!guest_or_host_path || target_w == 0 || target_h == 0) return 0;
#ifdef _WIN32
    char host_path[512];
    resolve_movie_path(guest_or_host_path, host_path, sizeof(host_path));
    if (GetFileAttributesA(host_path) == INVALID_FILE_ATTRIBUTES) {
        fprintf(stderr, "nn_movie: file not found \"%s\" (from \"%s\")\n", host_path, guest_or_host_path);
        return 0;
    }
    if (g_movie_running && g_movie_cur_path[0] && _stricmp(g_movie_cur_path, host_path) == 0) {
        return 1;
    }
    movie_lock_init();
    nn_movie_stop();
    snprintf(g_movie_cur_path, sizeof(g_movie_cur_path), "%s", host_path);

    uint32_t frame_bytes = target_w * target_h * 4u;
    EnterCriticalSection(&g_movie_cs);
    if (g_movie_buf_bytes < frame_bytes) {
        free(g_movie_buf);
        g_movie_buf = (uint8_t *)calloc(1, frame_bytes);
        g_movie_buf_bytes = g_movie_buf ? frame_bytes : 0;
    }
    g_movie_w = target_w;
    g_movie_h = target_h;
    g_movie_seq = 0;
    LeaveCriticalSection(&g_movie_cs);
    if (!g_movie_buf) return 0;

    SECURITY_ATTRIBUTES sa = { sizeof(SECURITY_ATTRIBUTES), NULL, TRUE };
    HANDLE hRead = NULL, hWrite = NULL;
    if (!CreatePipe(&hRead, &hWrite, &sa, frame_bytes * 2u)) return 0;
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    char cmd[1024];
    snprintf(cmd, sizeof(cmd),
             "\"C:/Python314/python.exe\" \"d:/Games/onetwoswitch-recomp/tools/movie_decode.py\" \"%s\" %u %u %d",
             host_path, target_w, target_h, loop ? 1 : 0);

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWrite;
    si.hStdError  = GetStdHandle(STD_ERROR_HANDLE);
    si.hStdInput  = GetStdHandle(STD_INPUT_HANDLE);

    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(hRead);
        CloseHandle(hWrite);
        return 0;
    }
    CloseHandle(hWrite);
    CloseHandle(pi.hThread);

    g_movie_proc = pi.hProcess;
    g_movie_pipe_rd = hRead;
    g_movie_stop_req = 0;
    g_movie_running = 1;
    g_movie_thread = CreateThread(NULL, 0, movie_reader_thread, NULL, 0, NULL);
    fprintf(stderr, "nn_movie: M23 started live decoder \"%s\" (%ux%u)\n", host_path, target_w, target_h);
    return 1;
#else
    (void)guest_or_host_path; (void)target_w; (void)target_h; (void)loop;
    return 0;
#endif
}

int nn_movie_is_playing(void) {
    return g_movie_running ? 1 : 0;
}

const char *nn_movie_get_path(void) {
    return g_movie_cur_path;
}

int nn_movie_copy_frame(uint8_t *dst, uint32_t max_bytes,
                        uint32_t *out_w, uint32_t *out_h, uint64_t *io_seq) {
    if (!dst || !io_seq) return 0;
#ifdef _WIN32
    if (!g_movie_cs_init || !g_movie_buf) return 0;
    int copied = 0;
    EnterCriticalSection(&g_movie_cs);
    if (g_movie_seq != *io_seq && g_movie_w > 0 && g_movie_h > 0) {
        uint32_t need = g_movie_w * g_movie_h * 4u;
        if (need <= max_bytes && need <= g_movie_buf_bytes) {
            memcpy(dst, g_movie_buf, need);
            *io_seq = g_movie_seq;
            if (out_w) *out_w = g_movie_w;
            if (out_h) *out_h = g_movie_h;
            copied = 1;
        }
    }
    LeaveCriticalSection(&g_movie_cs);
    return copied;
#else
    (void)max_bytes; (void)out_w; (void)out_h;
    return 0;
#endif
}
