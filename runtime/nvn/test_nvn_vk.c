/* A self-test of the Vulkan backend (NVN item 9, M1).
 *
 * When NVN_VK_SELFTEST=<n> is set, the test opens the SDL window, calls
 * nvn_vk_present() n times (each one clears the screen to a colour), prints
 * timing, shuts down, and exits 0 on success or 1 on any Vulkan error.
 *
 * Without the env variable it still runs the same loop for 120 frames as a
 * quick visual check (close the window to stop).
 *
 * Build and run: python tools/nvn/test_nvn_vk.py
 */
#include "nvn_vk.h"
#include "../window.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
static uint64_t now_ms(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint64_t)(c.QuadPart * 1000LL / f.QuadPart);
}
#else
#include <time.h>
static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)(ts.tv_sec * 1000ULL + ts.tv_nsec / 1000000ULL);
}
#endif

int main(void)
{
    const char *env = getenv("NVN_VK_SELFTEST");
    int target = env ? atoi(env) : 120;
    if (target <= 0) target = 120;

    printf("nvn_vk selftest: will present %d frame(s)\n", target);

    /* open the SDL window for Vulkan */
    if (!window_create_vulkan(1280, 720, "nvn_vk selftest")) {
        fprintf(stderr, "selftest: window_create_vulkan failed\n");
        return 1;
    }

    /* init the Vulkan backend */
    if (!nvn_vk_init()) {
        fprintf(stderr, "selftest: nvn_vk_init failed\n");
        return 1;
    }

    uint64_t t0 = now_ms();
    int presented = 0;

    while (presented < target && window_is_open()) {
        window_poll_events();
        if (!nvn_vk_present()) {
            fprintf(stderr, "selftest: nvn_vk_present failed at frame %d\n",
                    presented);
            nvn_vk_shutdown();
            window_destroy();
            return 1;
        }
        presented++;
    }

    uint64_t elapsed = now_ms() - t0;
    printf("nvn_vk selftest: %d frames in %llu ms (%.1f fps)\n",
           presented, (unsigned long long)elapsed,
           presented > 0 && elapsed > 0
               ? (double)presented * 1000.0 / (double)elapsed
               : 0.0);

    nvn_vk_shutdown();
    window_destroy();

    if (presented < target) {
        printf("selftest: window closed early (%d of %d frames)\n",
               presented, target);
        /* not a failure — user closed the window */
    }
    printf("selftest: OK\n");
    return 0;
}
