/* The input of the guest: the controllers and the touch screen, read with SDL.
 *
 * The game asks for the state of a controller with nn::hid; the runtime reads the
 * host's controllers with SDL and gives the game the state it expects.
 *
 * The controllers are the host's game controllers, and the keyboard is a controller
 * as well, so the game can be played without one. The keys are the ones the
 * reference runtime uses:
 *   the arrows are the left stick, Z X C V are A B X Y, Q and E are L and R,
 *   A and S are ZL and ZR, Enter is Plus, Backspace is Minus, and I J K L are the
 *   d-pad up, left, down and right.
 */
#include "nnhid.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <SDL3/SDL.h>

#define MAX_PLAYERS 8

/* one controller, as the host gives it */
typedef struct {
    SDL_JoystickID id;
    SDL_Gamepad *pad;
    SDL_Haptic *haptic;
    int connected;
    uint32_t style;
    uint32_t led;
    float rumble_low;
    float rumble_high;
} Player;

static Player g_players[MAX_PLAYERS];
static int g_started = 0;
static int64_t g_sampling = 0;

/* the player that the keyboard is */
static int g_keyboard_player = 0;

/* the touch screen of the host, when there is one */
static SDL_TouchID g_touch = 0;

/* The keyboard's keys, and the button each one is. The numbers are the ones of
   NnhidButton, with the sticks at the end. */
static const struct {
    SDL_Scancode key;
    int button;
} g_key_buttons[] = {
    { SDL_SCANCODE_Z,        NNHID_BUTTON_A },
    { SDL_SCANCODE_X,        NNHID_BUTTON_B },
    { SDL_SCANCODE_C,        NNHID_BUTTON_X },
    { SDL_SCANCODE_V,        NNHID_BUTTON_Y },
    { SDL_SCANCODE_Q,        NNHID_BUTTON_L },
    { SDL_SCANCODE_E,        NNHID_BUTTON_R },
    { SDL_SCANCODE_A,        NNHID_BUTTON_ZL },
    { SDL_SCANCODE_S,        NNHID_BUTTON_ZR },
    { SDL_SCANCODE_RETURN,   NNHID_BUTTON_PLUS },
    { SDL_SCANCODE_BACKSPACE, NNHID_BUTTON_MINUS },
    { SDL_SCANCODE_I,        NNHID_BUTTON_UP },
    { SDL_SCANCODE_J,        NNHID_BUTTON_LEFT },
    { SDL_SCANCODE_K,        NNHID_BUTTON_DOWN },
    { SDL_SCANCODE_L,        NNHID_BUTTON_RIGHT },
};

/* The stick of the keyboard goes from -32767 to 32767. */
#define STICK_MAX 32767

static void player_clear(Player *p)
{
    p->id = 0;
    p->pad = NULL;
    p->haptic = NULL;
    p->connected = 0;
    p->style = 4; /* NpadStyleJoyDual for 1-2-Switch */
    p->led = 0;
    p->rumble_low = 0;
    p->rumble_high = 0;
}

int nnhid_init(void)
{
    if (g_started)
        return 1;

    memset(g_players, 0, sizeof g_players);
    for (int i = 0; i < MAX_PLAYERS; i++)
        player_clear(&g_players[i]);

    /* the video is not needed here; the window is made by the window runtime */
    fprintf(stderr, "nnhid: SDL_Init for the input\n");
    if (!SDL_Init(SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK | SDL_INIT_EVENTS)) {
        fprintf(stderr, "the input could not be started: %s\n", SDL_GetError());
        return 0;
    }
    fprintf(stderr, "nnhid: SDL_Init done\n");

    g_started = 1;
    nnhid_poll();
    return 1;
}

static volatile int g_debug_spin_inited   = 0;
static volatile int g_debug_spin_on       = 0;
static volatile int g_debug_spin_in_sq502 = 0;
static volatile int g_debug_spin_in_md612 = 0;
static int          g_debug_spin_f9_prev  = 0;

int nn_debug_spin_active(void)
{
    if (!g_debug_spin_inited) {
        g_debug_spin_inited = 1;
        const char *e = getenv("DEBUG_SPIN");
        if (e && atoi(e) != 0) {
            g_debug_spin_on = 1;
            fprintf(stderr, "[DEBUG_SPIN] Enabled via DEBUG_SPIN=1 -> fast-forwarding to Spin Minigames (md612)\n");
        }
    }
#ifdef _WIN32
    {
        int f9 = (GetAsyncKeyState(VK_F9) & 0x8000) ? 1 : 0;
        if (f9 && !g_debug_spin_f9_prev) {
            g_debug_spin_on = !g_debug_spin_on;
            if (g_debug_spin_on && g_debug_spin_in_md612)
                g_debug_spin_in_md612 = 0;
            fprintf(stderr, "[DEBUG_SPIN] F9 pressed -> %s\n",
                    g_debug_spin_on ? "ENABLED (fast-forwarding to md612)" : "DISABLED");
        }
        g_debug_spin_f9_prev = f9;
    }
#endif
    return (g_debug_spin_on && !g_debug_spin_in_md612) ? 1 : 0;
}

void nn_debug_spin_notify_sq502(void)
{
    g_debug_spin_in_sq502 = 1;
}

void nn_debug_spin_notify_md612(void)
{
    if (g_debug_spin_on) {
        fprintf(stderr, "[DEBUG_SPIN] Reached Spin Minigames (md612) -> manual control restored!\n");
    }
    g_debug_spin_in_md612 = 1;
    g_debug_spin_on = 0;
}

void nnhid_shutdown(void)
{
    if (!g_started)
        return;
    for (int i = 0; i < MAX_PLAYERS; i++) {
        if (g_players[i].haptic)
            SDL_CloseHaptic(g_players[i].haptic);
        if (g_players[i].pad)
            SDL_CloseGamepad(g_players[i].pad);
        player_clear(&g_players[i]);
    }
    SDL_Quit();
    g_started = 0;
}

/* The player of a controller, or -1. */
static int player_find(SDL_JoystickID id)
{
    for (int i = 0; i < MAX_PLAYERS; i++) {
        if (g_players[i].connected && g_players[i].id == id)
            return i;
    }
    return -1;
}

static int player_free(void)
{
    for (int i = 0; i < MAX_PLAYERS; i++) {
        if (!g_players[i].connected)
            return i;
    }
    return -1;
}

/* The controllers are read and the ones that come and go are noticed.
   Note: On Windows, SDL_PollEvent must only be called on the window thread (window.c),
   so nnhid_poll avoids stealing window events from the render thread. */
void nnhid_poll(void)
{
    if (!g_started)
        return;

    /* the keyboard is the first player that has no controller */
    if (g_keyboard_player < 0) {
        for (int i = 0; i < MAX_PLAYERS; i++) {
            if (!g_players[i].connected) {
                g_keyboard_player = i;
                break;
            }
        }
    }
}

/* The buttons of the host's controller, in the order the SDK has. */
static uint64_t pad_buttons(SDL_Gamepad *pad)
{
    uint64_t buttons = 0;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH))
        buttons |= 1ull << NNHID_BUTTON_A;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_EAST))
        buttons |= 1ull << NNHID_BUTTON_B;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_WEST))
        buttons |= 1ull << NNHID_BUTTON_X;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_NORTH))
        buttons |= 1ull << NNHID_BUTTON_Y;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER))
        buttons |= 1ull << NNHID_BUTTON_L;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER))
        buttons |= 1ull << NNHID_BUTTON_R;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_STICK))
        buttons |= 1ull << NNHID_BUTTON_STICK_L;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_STICK))
        buttons |= 1ull << NNHID_BUTTON_STICK_R;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT))
        buttons |= 1ull << NNHID_BUTTON_LEFT;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP))
        buttons |= 1ull << NNHID_BUTTON_UP;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT))
        buttons |= 1ull << NNHID_BUTTON_RIGHT;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN))
        buttons |= 1ull << NNHID_BUTTON_DOWN;
    return buttons;
}

/* The stick of the host's controller, in the units the SDK uses. */
static void pad_sticks(SDL_Gamepad *pad, int32_t *lx, int32_t *ly,
                       int32_t *rx, int32_t *ry)
{
    Sint16 x = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
    Sint16 y = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
    Sint16 a = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
    Sint16 b = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY);
    *lx = x;
    *ly = -y;      /* the host's y goes down, the SDK's goes up */
    *rx = a;
    *ry = -b;
}

/* The keyboard's buttons and sticks (thread-safe via Win32 GetAsyncKeyState on Windows). */
static uint64_t keyboard_buttons(int32_t *lx, int32_t *ly)
{
    uint64_t buttons = 0;
    *lx = 0;
    *ly = 0;

#ifdef _WIN32
    if (GetAsyncKeyState('Z') & 0x8000)         buttons |= (1ull << NNHID_BUTTON_A);
    if (GetAsyncKeyState(VK_SPACE) & 0x8000)    buttons |= (1ull << NNHID_BUTTON_A);
    if (GetAsyncKeyState('X') & 0x8000)         buttons |= (1ull << NNHID_BUTTON_B);
    if (GetAsyncKeyState('C') & 0x8000)         buttons |= (1ull << NNHID_BUTTON_X);
    if (GetAsyncKeyState('V') & 0x8000)         buttons |= (1ull << NNHID_BUTTON_Y);
    if (GetAsyncKeyState('Q') & 0x8000)         buttons |= (1ull << NNHID_BUTTON_L);
    if (GetAsyncKeyState('E') & 0x8000)         buttons |= (1ull << NNHID_BUTTON_R);
    if (GetAsyncKeyState('A') & 0x8000)         buttons |= (1ull << NNHID_BUTTON_ZL);
    if (GetAsyncKeyState('S') & 0x8000)         buttons |= (1ull << NNHID_BUTTON_ZR);
    if (GetAsyncKeyState(VK_RETURN) & 0x8000)   buttons |= (1ull << NNHID_BUTTON_A);
    if (GetAsyncKeyState(VK_BACK) & 0x8000)     buttons |= (1ull << NNHID_BUTTON_MINUS);
    if (GetAsyncKeyState('I') & 0x8000)         buttons |= (1ull << NNHID_BUTTON_UP);
    if (GetAsyncKeyState('J') & 0x8000)         buttons |= (1ull << NNHID_BUTTON_LEFT);
    if (GetAsyncKeyState('K') & 0x8000)         buttons |= (1ull << NNHID_BUTTON_DOWN);
    if (GetAsyncKeyState('L') & 0x8000)         buttons |= (1ull << NNHID_BUTTON_RIGHT);

    if (GetAsyncKeyState(VK_LEFT) & 0x8000)  { *lx = -STICK_MAX; buttons |= (1ull << NNHID_BUTTON_LEFT); }
    if (GetAsyncKeyState(VK_RIGHT) & 0x8000) { *lx =  STICK_MAX; buttons |= (1ull << NNHID_BUTTON_RIGHT); }
    if (GetAsyncKeyState(VK_UP) & 0x8000)    { *ly =  STICK_MAX; buttons |= (1ull << NNHID_BUTTON_UP); }
    if (GetAsyncKeyState(VK_DOWN) & 0x8000)  { *ly = -STICK_MAX; buttons |= (1ull << NNHID_BUTTON_DOWN); }
#else
    int count = 0;
    const bool *keys = SDL_GetKeyboardState(&count);
    for (size_t i = 0; i < sizeof g_key_buttons / sizeof g_key_buttons[0]; i++) {
        if (keys[g_key_buttons[i].key])
            buttons |= 1ull << g_key_buttons[i].button;
    }
    if (keys[SDL_SCANCODE_LEFT])  *lx = -STICK_MAX;
    if (keys[SDL_SCANCODE_RIGHT]) *lx =  STICK_MAX;
    if (keys[SDL_SCANCODE_UP])    *ly =  STICK_MAX;
    if (keys[SDL_SCANCODE_DOWN])  *ly = -STICK_MAX;
#endif
    return buttons;
}

int nnhid_get_state(uint32_t player, NnhidState *out)
{
    if (!out || player >= MAX_PLAYERS)
        return 0;

    nnhid_poll();
    g_sampling++;

    Player *p = &g_players[player];

    /* the keyboard counts as a controller too */
    if ((int)player == g_keyboard_player) {
        int32_t lx = 0, ly = 0;
        uint64_t buttons = keyboard_buttons(&lx, &ly);
        extern int nn_swkbd_get_count(void);
        static int s_test_press = -1;
        if (s_test_press < 0) {
            const char *e = getenv("TEST_PRESS_A");
            s_test_press = e ? atoi(e) : 0;
        }
        if (s_test_press == 1 && g_sampling >= 100 && ((g_sampling % 80) >= 10 && (g_sampling % 80) < 25)) {
            buttons |= (1ull << NNHID_BUTTON_A);
        } else if (s_test_press >= 2 && g_sampling >= 100) {
            uint64_t ph = g_sampling % 90;
            if (nn_swkbd_get_count() < 2) {
                if (ph >= 10 && ph < 25) buttons |= (1ull << NNHID_BUTTON_A);
            } else if (s_test_press >= 3 && g_sampling >= 1400) {
                /* In sq502 (Mode Select / Team Setup), just press A to confirm defaults */
                if (ph >= 15 && ph < 30) {
                    buttons |= (1ull << NNHID_BUTTON_A);
                }
            } else {
                /* After Player 1 & Player 2 are named, click Ready! (Left/Down + A), never Plus (Pause)! */
                if (ph >= 5 && ph < 18) {
                    buttons |= (1ull << NNHID_BUTTON_LEFT);
                    lx = -32767;
                } else if (ph >= 25 && ph < 38) {
                    buttons |= (1ull << NNHID_BUTTON_DOWN);
                    ly = -32767;
                } else if (ph >= 50 && ph < 65) {
                    buttons |= (1ull << NNHID_BUTTON_A);
                }
            }
        }
        if (nn_debug_spin_active() && g_sampling >= 60) {
            if (g_debug_spin_in_sq502) {
                uint64_t ph = g_sampling % 40;
                if (ph >= 8 && ph < 20)
                    buttons |= (1ull << NNHID_BUTTON_A);
            } else if (nn_swkbd_get_count() < 2) {
                uint64_t ph = g_sampling % 45;
                if (ph >= 8 && ph < 20)
                    buttons |= (1ull << NNHID_BUTTON_A);
            } else {
                uint64_t ph = g_sampling % 60;
                if (ph >= 4 && ph < 14) {
                    buttons |= (1ull << NNHID_BUTTON_LEFT);
                    lx = -32767;
                } else if (ph >= 18 && ph < 28) {
                    buttons |= (1ull << NNHID_BUTTON_DOWN);
                    ly = -32767;
                } else if (ph >= 34 && ph < 46) {
                    buttons |= (1ull << NNHID_BUTTON_A);
                }
            }
        }
        out->sampling_number = g_sampling;
        out->buttons = buttons;
        out->lx = lx;
        out->ly = ly;
        out->rx = 0;
        out->ry = 0;
        out->attributes = 1 | 16;    /* IsConnected | IsRightConnected */
        return 1;
    }

    if (!p->connected || !p->pad) {
        if (player == 1) {
            /* Virtual Player 2 Joy-Con Right (for 2-player Joy-Con Mode on 1 keyboard!) */
            uint64_t b2 = 0;
            int32_t lx2 = 0, ly2 = 0;
#ifdef _WIN32
            if (GetAsyncKeyState('N') & 0x8000)         b2 |= (1ull << NNHID_BUTTON_A);
            if (GetAsyncKeyState(VK_SPACE) & 0x8000)    b2 |= (1ull << NNHID_BUTTON_A);
            if (GetAsyncKeyState(VK_RETURN) & 0x8000)   b2 |= (1ull << NNHID_BUTTON_A);
            if (GetAsyncKeyState('M') & 0x8000)         b2 |= (1ull << NNHID_BUTTON_B);
            if (GetAsyncKeyState('W') & 0x8000)       { ly2 =  STICK_MAX; b2 |= (1ull << NNHID_BUTTON_UP); }
            if (GetAsyncKeyState('S') & 0x8000)       { ly2 = -STICK_MAX; b2 |= (1ull << NNHID_BUTTON_DOWN); }
            if (GetAsyncKeyState('A') & 0x8000)       { lx2 = -STICK_MAX; b2 |= (1ull << NNHID_BUTTON_LEFT); }
            if (GetAsyncKeyState('D') & 0x8000)       { lx2 =  STICK_MAX; b2 |= (1ull << NNHID_BUTTON_RIGHT); }
#endif
            extern int nn_swkbd_get_count(void);
            static int s_test_press2 = -1;
            if (s_test_press2 < 0) {
                const char *e = getenv("TEST_PRESS_A");
                s_test_press2 = e ? atoi(e) : 0;
            }
            if (s_test_press2 >= 2 && nn_swkbd_get_count() >= 2 && ((g_sampling % 90) >= 50 && (g_sampling % 90) < 65)) {
                b2 |= (1ull << NNHID_BUTTON_A);
            }
            if (nn_debug_spin_active() && nn_swkbd_get_count() >= 2 && !g_debug_spin_in_sq502) {
                uint64_t ph = g_sampling % 60;
                if (ph >= 34 && ph < 46)
                    b2 |= (1ull << NNHID_BUTTON_A);
            }
            out->sampling_number = g_sampling;
            out->buttons = b2;
            out->lx = lx2;
            out->ly = ly2;
            out->rx = 0;
            out->ry = 0;
            out->attributes = 1 | 16; /* IsConnected | IsRightConnected */
            return 1;
        }
        out->sampling_number = g_sampling;
        out->buttons = 0;
        out->lx = out->ly = out->rx = out->ry = 0;
        out->attributes = 0;
        return 0;
    }

    out->sampling_number = g_sampling;
    out->buttons = pad_buttons(p->pad);
    pad_sticks(p->pad, &out->lx, &out->ly, &out->rx, &out->ry);
    out->attributes = 1 | 2;   /* there is a controller, and it is wired */
    return 1;
}

int nnhid_get_touch_screen(NnhidTouchScreen *out)
{
    if (!out)
        return 0;

    memset(out, 0, sizeof *out);
    out->sampling_number = ++g_sampling;

    if (!g_started)
        return 0;

    /* the first finger that is on the screen is the touch the game sees */
    int fingers = 0;
    SDL_Finger **list = g_touch ? SDL_GetTouchFingers(g_touch, &fingers) : NULL;
    if (list && fingers > 0 && list[0]) {
        out->count = 1;
        out->pad = 0;
        out->touch[0].x = (int32_t)(list[0]->x * 1920.0f);
        out->touch[0].y = (int32_t)(list[0]->y * 1080.0f);
        out->touch[0].flags = 1;
    }
    return out->count > 0;
}

/* The state of a controller is put into the guest's place. The state of every
   style has the same layout, so the same body works for all of them. */
int nnhid_get_npad_state(void *state, uint32_t player)
{
    if (!state)
        return 0;
    NnhidState out;
    memset(&out, 0, sizeof out);
    int found = nnhid_get_state(player, &out);
    memcpy(state, &out, sizeof out);
    return found;
}

/* The state of the touch screen is put into the guest's place. The guest's place
   holds one state for each touch. */
int nnhid_get_touch_states(void *state, int32_t count)
{
    if (!state || count <= 0)
        return 0;

    NnhidTouchScreen screen;
    memset(&screen, 0, sizeof screen);
    nnhid_get_touch_screen(&screen);

    /* the guest's place is an array of states, each of them the size the SDK has */
    unsigned char *out = (unsigned char *)state;
    for (int32_t i = 0; i < count; i++) {
        NnhidTouchScreen one = screen;
        one.pad = i;
        if (i >= screen.count) {
            one.count = 0;
            one.touch[0].flags = 0;
        }
        memcpy(out + i * sizeof(NnhidTouchScreen), &one, sizeof one);
    }
    return screen.count > 0;
}

/* The colour of the LEDs of a controller. The SDK has the colours as three bytes
   and a flag for each one. */
int nnhid_get_colour(void *colour, uint32_t player)
{
    if (!colour)
        return 0;
    /* the pattern is a bit for each of the four players */
    (void)nnhid_led(player);
    unsigned char *out = (unsigned char *)colour;
    for (int i = 0; i < 3; i++)
        out[i] = 0;
    out[3] = 0;
    return 1;
}

/* The vibration of a controller is set. The device handle is a number that says
   which controller it is; the value holds the strength of the two motors. */
int nnhid_send_vibration(const void *device, const void *value)
{
    if (!device || !value)
        return 0;

    /* the device handle is a structure with the number of the player in it */
    const unsigned char *handle = (const unsigned char *)device;
    uint32_t player = 0;
    memcpy(&player, handle, sizeof player > 4 ? 4 : sizeof player);

    /* the vibration value has the strength of the low and the high motor, as
       numbers from 0 to 1 in a float */
    float low = 0, high = 0;
    memcpy(&low, value, sizeof low);
    memcpy(&high, (const unsigned char *)value + sizeof low, sizeof high);

    nnhid_vibrate(player, low, high);
    return 1;
}

void nnhid_vibrate(uint32_t player, float low, float high)
{
    if (player >= MAX_PLAYERS)
        return;
    Player *p = &g_players[player];
    if (!p->connected || !p->pad)
        return;

    p->rumble_low = low;
    p->rumble_high = high;

    /* SDL takes the strength as 0 to 1 for each motor */
    float strong = low > high ? low : high;
    SDL_Joystick *joystick = SDL_GetGamepadJoystick(p->pad);
    if (!joystick)
        return;
    if (!p->haptic)
        p->haptic = SDL_OpenHapticFromJoystick(joystick);
    if (!p->haptic)
        return;
    if (!SDL_InitHapticRumble(p->haptic)) {
        SDL_CloseHaptic(p->haptic);
        p->haptic = NULL;
        return;
    }
    /* SDL has one motor, so the stronger of the two is used */
    SDL_PlayHapticRumble(p->haptic, strong, 100);
}

void nnhid_disconnect(uint32_t player)
{
    if (player >= MAX_PLAYERS)
        return;
    Player *p = &g_players[player];
    if (p->haptic)
        SDL_CloseHaptic(p->haptic);
    if (p->pad)
        SDL_CloseGamepad(p->pad);
    player_clear(p);
}

void nnhid_swap(uint32_t a, uint32_t b)
{
    if (a >= MAX_PLAYERS || b >= MAX_PLAYERS || a == b)
        return;
    Player temp = g_players[a];
    g_players[a] = g_players[b];
    g_players[b] = temp;
}

uint32_t nnhid_style(uint32_t player)
{
    if (player >= MAX_PLAYERS)
        return 0;
    if ((int)player == g_keyboard_player || player == 1)
        return 16; /* NpadStyleJoyRight (single vertical Joy-Con for 1-2-Switch) */
    return g_players[player].style;
}

uint32_t nnhid_led(uint32_t player)
{
    if (player >= MAX_PLAYERS)
        return 0;
    return g_players[player].led;
}

int nnhid_vibration_permitted(void)
{
    return 1;
}

/* ---- M20: Full 6-DOF SixAxis IMU Motion Sensor Emulation (SDL3 + Mouse + Keyboard) ---- */
typedef struct {
    float pitch, yaw, roll;     /* radians */
    float ang_x, ang_y, ang_z;  /* cumulative angle (turns) */
    int   mouse_init;
    int   last_mx, last_my;
    int   in_motion;
} ImuState;

static ImuState g_imu[MAX_PLAYERS];

int nnhid_get_six_axis_handles(void *out_handles, int count, uint32_t player, uint32_t style)
{
    if (!out_handles || count <= 0) return 0;
    uint32_t h = (player & 0xffu) | ((style & 0xffffu) << 8);
    memcpy(out_handles, &h, 4);
    return 1;
}

int nnhid_get_six_axis_states(void *out_states, int count, const void *handle)
{
    if (!out_states || count <= 0) return 0;
    uint32_t hval = 0;
    if (handle) memcpy(&hval, handle, 4);
    uint32_t player = hval & 0xffu;
    if (player >= MAX_PLAYERS) player = 0;
    ImuState *imu = &g_imu[player];

    /* nn::hid::SixAxisSensorState (96 bytes):
       +0x00 deltaTime (i64), +0x08 samplingNumber (i64),
       +0x10 accel[3] (f32), +0x1C gyro[3] (f32), +0x28 angle[3] (f32),
       +0x34 direction[9] (3x3 f32), +0x58 attributes (u32) */
    uint8_t buf[96];
    memset(buf, 0, sizeof buf);
    int64_t dt = 5000000LL; /* 5 ms */
    float dt_s = 0.005f;
    int64_t sn = (int64_t)(++g_sampling);

    float gx = 0.0f, gy = 0.0f, gz = 0.0f; /* angular velocity (turns/sec for Switch) */
    float lin_ax = 0.0f, lin_ay = 0.0f, lin_az = 0.0f;
    int moving = 0;

    /* 1. Try real SDL3 gamepad IMU if connected and supported */
    int used_sdl_imu = 0;
    Player *p = &g_players[player];
    if (p->connected && p->pad) {
        if (!SDL_GamepadSensorEnabled(p->pad, SDL_SENSOR_GYRO) &&
            SDL_GamepadHasSensor(p->pad, SDL_SENSOR_GYRO)) {
            SDL_SetGamepadSensorEnabled(p->pad, SDL_SENSOR_GYRO, true);
        }
        if (!SDL_GamepadSensorEnabled(p->pad, SDL_SENSOR_ACCEL) &&
            SDL_GamepadHasSensor(p->pad, SDL_SENSOR_ACCEL)) {
            SDL_SetGamepadSensorEnabled(p->pad, SDL_SENSOR_ACCEL, true);
        }
        float sg[3] = {0}, sa[3] = {0};
        if (SDL_GamepadSensorEnabled(p->pad, SDL_SENSOR_GYRO) &&
            SDL_GetGamepadSensorData(p->pad, SDL_SENSOR_GYRO, sg, 3)) {
            /* SDL gyro is rad/s -> Switch uses turns/s (rad / 2pi) */
            const float inv_2pi = 0.15915494f;
            gx = sg[0] * inv_2pi; gy = sg[1] * inv_2pi; gz = sg[2] * inv_2pi;
            imu->pitch += sg[0] * dt_s;
            imu->yaw   += sg[1] * dt_s;
            imu->roll  += sg[2] * dt_s;
            if (fabsf(sg[0]) > 0.15f || fabsf(sg[1]) > 0.15f || fabsf(sg[2]) > 0.15f) moving = 1;
            used_sdl_imu = 1;
        }
        if (SDL_GamepadSensorEnabled(p->pad, SDL_SENSOR_ACCEL) &&
            SDL_GetGamepadSensorData(p->pad, SDL_SENSOR_ACCEL, sa, 3)) {
            /* SDL accel is m/s^2 -> Switch uses G (divide by 9.80665) */
            lin_ax = sa[0] / 9.80665f;
            lin_ay = sa[1] / 9.80665f;
            lin_az = sa[2] / 9.80665f;
            used_sdl_imu = 1;
        }
        /* Fallback for gamepads without hardware gyro/accel: Right Stick = tilt/aim, Triggers = shake */
        if (!used_sdl_imu) {
            float rx = (float)SDL_GetGamepadAxis(p->pad, SDL_GAMEPAD_AXIS_RIGHTX) / 32767.0f;
            float ry = (float)SDL_GetGamepadAxis(p->pad, SDL_GAMEPAD_AXIS_RIGHTY) / 32767.0f;
            float lt = (float)SDL_GetGamepadAxis(p->pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) / 32767.0f;
            float rt = (float)SDL_GetGamepadAxis(p->pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) / 32767.0f;
            if (fabsf(rx) > 0.15f) {
                imu->yaw -= rx * 2.6f * dt_s;
                gy = -rx * 0.42f;
                moving = 1;
            }
            if (fabsf(ry) > 0.15f) {
                imu->pitch -= ry * 2.6f * dt_s;
                gx = -ry * 0.42f;
                moving = 1;
            }
            if (lt > 0.5f || rt > 0.5f) {
                float phase = sinf((float)sn * 0.65f);
                lin_ax = 2.8f * phase; lin_ay = 2.2f * phase; lin_az = 1.8f * phase;
                gx = 1.2f * phase; gy = 0.9f * phase; gz = 1.1f * phase;
                moving = 1;
            }
            used_sdl_imu = 1;
        }
    }

#ifdef _WIN32
    /* 2. Keyboard + Mouse 6-DOF Motion Controls */
    if (!used_sdl_imu && (player == (uint32_t)g_keyboard_player || player == 0)) {
        if (GetAsyncKeyState('0') & 0x8000) {
            imu->pitch = imu->yaw = imu->roll = 0.0f;
            imu->ang_x = imu->ang_y = imu->ang_z = 0.0f;
        }
        const float rate = 2.6f; /* rad/s */
        if (GetAsyncKeyState('R') & 0x8000) { imu->pitch += rate * dt_s; gx =  0.42f; moving = 1; }
        if (GetAsyncKeyState('T') & 0x8000) { imu->pitch -= rate * dt_s; gx = -0.42f; moving = 1; }
        if (GetAsyncKeyState('Y') & 0x8000) { imu->yaw   += rate * dt_s; gy =  0.42f; moving = 1; }
        if (GetAsyncKeyState('U') & 0x8000) { imu->yaw   -= rate * dt_s; gy = -0.42f; moving = 1; }
        if (GetAsyncKeyState('G') & 0x8000) { imu->roll  += rate * dt_s; gz =  0.42f; moving = 1; }
        if (GetAsyncKeyState('H') & 0x8000) { imu->roll  -= rate * dt_s; gz = -0.42f; moving = 1; }
        if (GetAsyncKeyState('F') & 0x8000) {
            /* Shake / Swing Joy-Con */
            float phase = sinf((float)sn * 0.65f);
            lin_ax = 2.8f * phase; lin_ay = 2.2f * phase; lin_az = 1.8f * phase;
            gx = 1.2f * phase; gy = 0.9f * phase; gz = 1.1f * phase;
            moving = 1;
        }
        /* Right-mouse drag = smooth 3D Joy-Con tilt/aim */
        POINT pt;
        if (GetCursorPos(&pt)) {
            if (!imu->mouse_init) {
                imu->last_mx = pt.x; imu->last_my = pt.y; imu->mouse_init = 1;
            }
            int dx = pt.x - imu->last_mx;
            int dy = pt.y - imu->last_my;
            imu->last_mx = pt.x; imu->last_my = pt.y;
            if ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) && (dx != 0 || dy != 0)) {
                imu->yaw   -= (float)dx * 0.008f;
                imu->pitch -= (float)dy * 0.008f;
                gy = -(float)dx * 0.04f;
                gx = -(float)dy * 0.04f;
                lin_ax += (float)dx * 0.05f;
                lin_ay -= (float)dy * 0.05f;
                moving = 1;
            }
        }
    } else if (!used_sdl_imu && player == 1) {
        /* Player 2 virtual Joy-Con 6-DOF Motion Controls (O/P, [/], B, or Numpad 0..9) */
        if (GetAsyncKeyState(VK_NUMPAD0) & 0x8000) {
            imu->pitch = imu->yaw = imu->roll = 0.0f;
            imu->ang_x = imu->ang_y = imu->ang_z = 0.0f;
        }
        const float rate = 2.6f; /* rad/s */
        if ((GetAsyncKeyState('O') & 0x8000) || (GetAsyncKeyState(VK_NUMPAD8) & 0x8000)) { imu->pitch += rate * dt_s; gx =  0.42f; moving = 1; }
        if ((GetAsyncKeyState('P') & 0x8000) || (GetAsyncKeyState(VK_NUMPAD2) & 0x8000)) { imu->pitch -= rate * dt_s; gx = -0.42f; moving = 1; }
        if (GetAsyncKeyState(VK_NUMPAD7) & 0x8000) { imu->yaw   += rate * dt_s; gy =  0.42f; moving = 1; }
        if (GetAsyncKeyState(VK_NUMPAD9) & 0x8000) { imu->yaw   -= rate * dt_s; gy = -0.42f; moving = 1; }
        if ((GetAsyncKeyState(VK_OEM_4) & 0x8000) || (GetAsyncKeyState(VK_NUMPAD4) & 0x8000)) { imu->roll  += rate * dt_s; gz =  0.42f; moving = 1; }
        if ((GetAsyncKeyState(VK_OEM_6) & 0x8000) || (GetAsyncKeyState(VK_NUMPAD6) & 0x8000)) { imu->roll  -= rate * dt_s; gz = -0.42f; moving = 1; }
        if ((GetAsyncKeyState('B') & 0x8000) || (GetAsyncKeyState(VK_NUMPAD5) & 0x8000)) {
            /* Shake / Swing Player 2 Joy-Con */
            float phase = sinf((float)sn * 0.65f);
            lin_ax = 2.8f * phase; lin_ay = 2.2f * phase; lin_az = 1.8f * phase;
            gx = 1.2f * phase; gy = 0.9f * phase; gz = 1.1f * phase;
            moving = 1;
        }
    }
#endif

    imu->in_motion = moving;
    imu->ang_x += gx * dt_s;
    imu->ang_y += gy * dt_s;
    imu->ang_z += gz * dt_s;

    /* Compute 3x3 rotation matrix (Rz * Ry * Rx) for SixAxisSensorState::direction */
    float cx = cosf(imu->pitch), sx = sinf(imu->pitch);
    float cy = cosf(imu->yaw),   sy = sinf(imu->yaw);
    float cz = cosf(imu->roll),  sz = sinf(imu->roll);
    float dir[9] = {
        cy * cz,  cz * sx * sy - cx * sz,  cx * cz * sy + sx * sz,
        cy * sz,  cx * cz + sx * sy * sz,  cx * sy * sz - cz * sx,
        -sy,      cy * sx,                 cx * cy
    };

    /* Gravity vector (0, -1, 0) rotated into local Joy-Con frame + linear acceleration */
    float ax, ay, az;
    if (used_sdl_imu && (lin_ax != 0.0f || lin_ay != 0.0f || lin_az != 0.0f)) {
        ax = lin_ax; ay = lin_ay; az = lin_az;
    } else {
        ax = -dir[3] + lin_ax;
        ay = -dir[4] + lin_ay;
        az = -dir[5] + lin_az;
    }

    uint32_t attrs = 1; /* IsConnected */
    memcpy(buf + 0x00, &dt, 8);
    memcpy(buf + 0x08, &sn, 8);
    memcpy(buf + 0x10, &ax, 4); memcpy(buf + 0x14, &ay, 4); memcpy(buf + 0x18, &az, 4);
    memcpy(buf + 0x1C, &gx, 4); memcpy(buf + 0x20, &gy, 4); memcpy(buf + 0x24, &gz, 4);
    memcpy(buf + 0x28, &imu->ang_x, 4); memcpy(buf + 0x2C, &imu->ang_y, 4); memcpy(buf + 0x30, &imu->ang_z, 4);
    memcpy(buf + 0x34, dir, sizeof dir);
    memcpy(buf + 0x58, &attrs, 4);
    memcpy(out_states, buf, sizeof buf);
    return 1;
}

int nnhid_is_six_axis_at_rest(const void *handle)
{
    uint32_t hval = 0;
    if (handle) memcpy(&hval, handle, 4);
    uint32_t player = hval & 0xffu;
    if (player >= MAX_PLAYERS) player = 0;
    return g_imu[player].in_motion ? 0 : 1;
}

int32_t nnhid_show_controller_support(void *out_info, const void *arg)
{
    (void)arg;
    if (out_info) {
        /* ControllerSupportResultInfo: +0x00 playerCount (int8), +0x04 selectedId (uint32) */
        memset(out_info, 0, 8);
        ((int8_t *)out_info)[0] = 2; /* 2 players ready */
        uint32_t sid = 0;
        memcpy((uint8_t *)out_info + 4, &sid, 4);
    }
    return 0; /* nn::ResultSuccess */
}
