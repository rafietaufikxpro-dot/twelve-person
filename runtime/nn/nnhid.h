/* The input of the guest: the part of nn::hid that the game uses.
 *
 * The guest runs on the host, so its controllers are the host's controllers. The
 * runtime reads them with SDL and gives the game the state it expects: the buttons
 * and the sticks of a Pro Controller, the touch screen, and the vibration.
 *
 * The layouts are the ones the SDK has:
 *
 *   NpadFullKeyState (and the other styles, they share the layout):
 *     int64  sampling number
 *     uint64 buttons
 *     int32  left stick x, left stick y, right stick x, right stick y
 *     uint32 attributes (bit 0 is "there is a controller", bit 1 is "it is wired")
 *
 *   TouchScreenState<16>:
 *     int64  sampling number
 *     int32  number of touches
 *     int32  which touch the state belongs to
 *     TouchState[16], each of them:
 *       int32 x, y
 *       uint32 flags (bit 0 is "it is touching")
 */
#ifndef NNHID_H
#define NNHID_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* the number of the buttons of a Pro Controller, in the order the SDK has */
enum {
    NNHID_BUTTON_A = 0,
    NNHID_BUTTON_B,
    NNHID_BUTTON_X,
    NNHID_BUTTON_Y,
    NNHID_BUTTON_STICK_L,
    NNHID_BUTTON_STICK_R,
    NNHID_BUTTON_L,
    NNHID_BUTTON_R,
    NNHID_BUTTON_ZL,
    NNHID_BUTTON_ZR,
    NNHID_BUTTON_PLUS,
    NNHID_BUTTON_MINUS,
    NNHID_BUTTON_LEFT,
    NNHID_BUTTON_UP,
    NNHID_BUTTON_RIGHT,
    NNHID_BUTTON_DOWN,
};

/* the state of one controller, in the layout the SDK has */
typedef struct {
    int64_t  sampling_number;
    uint64_t buttons;
    int32_t  lx, ly, rx, ry;
    uint32_t attributes;
} NnhidState;

/* one touch on the screen */
typedef struct {
    int32_t  x, y;
    uint32_t flags;
} NnhidTouch;

/* the state of the touch screen */
typedef struct {
    int64_t  sampling_number;
    int32_t  count;
    int32_t  pad;
    NnhidTouch touch[16];
} NnhidTouchScreen;

/* The runtime is started and stopped. */
int nnhid_init(void);
void nnhid_shutdown(void);

/* The state of a controller is read. The player is 0 to 7. When the controller is
   not there, the state is left alone and 0 is given back. */
int nnhid_get_state(uint32_t player, NnhidState *out);

/* The state of the touch screen. */
int nnhid_get_touch_screen(NnhidTouchScreen *out);

/* The events are read so the game sees a controller that is plugged in or taken
   out. */
void nnhid_poll(void);

/* The vibration of a controller is set. The values are 0.0 to 1.0. */
void nnhid_vibrate(uint32_t player, float low, float high);

/* A controller is made to go away, and two are swapped. */
void nnhid_disconnect(uint32_t player);
void nnhid_swap(uint32_t a, uint32_t b);

/* The style of a controller: 1 is a Pro Controller, 2 is a Joy-Con pair, 3 is a
   single Joy-Con, 4 is the handheld. */
uint32_t nnhid_style(uint32_t player);

/* The colour of the LEDs of a controller. */
uint32_t nnhid_led(uint32_t player);

/* Whether a vibration is allowed. */
int nnhid_vibration_permitted(void);

/* Debug shortcut (DEBUG_SPIN=1 env var or F9 hotkey) to fast-forward to Spin Minigames (md612). */
int  nn_debug_spin_active(void);
void nn_debug_spin_notify_sq502(void);
void nn_debug_spin_notify_md612(void);

#ifdef __cplusplus
}
#endif

#endif /* NNHID_H */
