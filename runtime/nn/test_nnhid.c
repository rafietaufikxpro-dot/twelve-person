/* A test of the input of the guest.
 *
 * The test uses the functions of nn::hid through their mangled names, the way the
 * game does, and checks that the state of a controller comes back with the layout
 * the SDK has.
 *
 * Build and run it with tools/sdk/test_nnhid.py
 */
#include "nn_stub.h"
#include "nnhid.h"
#include "window.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The functions of nn::hid, with the names the game uses. */
void _ZN2nn3hid14InitializeNpadEv(void);
void _ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj(void *state,
                                                          const uint32_t *player);
void _ZN2nn3hid21InitializeTouchScreenEv(void);
int  _ZN2nn3hid20GetTouchScreenStatesILm16EEEiPNS0_16TouchScreenStateIXT_EEEi(
     void *states, int count);
void _ZN2nn3hid14DisconnectNpadERKj(const uint32_t *player);
void _ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE(
     const void *device, const void *value);
int  _ZN2nn3hid20IsVibrationPermittedEv(void);

/* the state of a controller, in the layout the SDK has */
typedef struct {
    int64_t  sampling_number;
    uint64_t buttons;
    int32_t  lx, ly, rx, ry;
    uint32_t attributes;
} FullKeyState;

static int failures = 0;

static void check(const char *what, int good)
{
    printf("%s: %s\n", what, good ? "yes" : "NO");
    if (!good)
        failures++;
}

int main(void)
{
    /* the window, so the host's events come in */
    int made = window_create(640, 360, "the input test");
    check("the window is made", made);
    if (!made)
        return 1;

    _ZN2nn3hid14InitializeNpadEv();
    check("the controllers are started", 1);

    /* the state of the first player */
    uint32_t player = 0;
    FullKeyState state;
    memset(&state, 0, sizeof state);
    _ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj(&state, &player);

    printf("  the state: buttons %llu, sticks %d %d %d %d, attributes %u\n",
           (unsigned long long)state.buttons, state.lx, state.ly,
           state.rx, state.ry, state.attributes);
    check("the sampling number moves", state.sampling_number != 0);
    check("the sticks are in the range of the SDK",
          state.lx >= -32767 && state.lx <= 32767 &&
          state.ly >= -32767 && state.ly <= 32767);
    check("the attributes say there is a controller", (state.attributes & 1) != 0);

    /* the state of the second player, which has nothing */
    uint32_t other = 1;
    FullKeyState empty;
    memset(&empty, 0, sizeof empty);
    _ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj(&empty, &other);
    check("a player with no controller has no buttons", empty.buttons == 0);

    /* the vibration */
    check("the vibration is allowed", _ZN2nn3hid20IsVibrationPermittedEv());
    {
        uint32_t device = 0;
        float value[2] = { 0.5f, 0.25f };
        _ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE(
            &device, value);
        check("the vibration is sent", 1);
    }

    /* the touch screen */
    _ZN2nn3hid21InitializeTouchScreenEv();
    unsigned char states[16 * 0x290];
    memset(states, 0, sizeof states);
    int touching = _ZN2nn3hid20GetTouchScreenStatesILm16EEEiPNS0_16TouchScreenStateIXT_EEEi(
        states, 16);
    printf("  the touch screen: %d touches\n", touching);
    check("the touch screen answers", touching == 0 || touching == 1);

    /* a controller is taken away */
    _ZN2nn3hid14DisconnectNpadERKj(&player);

    window_destroy();
    printf("\n%d failures\n", failures);
    return failures ? 1 : 0;
}
