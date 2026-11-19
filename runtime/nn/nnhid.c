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

#include <stdio.h>
#include <string.h>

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
    p->style = 1;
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

/* The controllers are read and the ones that come and go are noticed. */
void nnhid_poll(void)
{
    if (!g_started)
        return;

    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_GAMEPAD_ADDED) {
            int slot = player_free();
            if (slot < 0)
                continue;
            SDL_Gamepad *pad = SDL_OpenGamepad(event.gdevice.which);
            if (!pad)
                continue;
            g_players[slot].pad = pad;
            g_players[slot].id = SDL_GetGamepadID(pad);
            g_players[slot].connected = 1;
            g_players[slot].style = 1;
            /* the keyboard is the controller of the first player, when there is
               room for it */
            if (slot == 0)
                g_keyboard_player = -1;
        } else if (event.type == SDL_EVENT_GAMEPAD_REMOVED) {
            int slot = player_find(event.gdevice.which);
            if (slot < 0)
                continue;
            if (g_players[slot].haptic)
                SDL_CloseHaptic(g_players[slot].haptic);
            if (g_players[slot].pad)
                SDL_CloseGamepad(g_players[slot].pad);
            player_clear(&g_players[slot]);
        }
    }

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

/* The keyboard's buttons and sticks. */
static uint64_t keyboard_buttons(int32_t *lx, int32_t *ly)
{
    int count = 0;
    const bool *keys = SDL_GetKeyboardState(&count);
    uint64_t buttons = 0;
    for (size_t i = 0; i < sizeof g_key_buttons / sizeof g_key_buttons[0]; i++) {
        if (keys[g_key_buttons[i].key])
            buttons |= 1ull << g_key_buttons[i].button;
    }

    *lx = 0;
    *ly = 0;
    if (keys[SDL_SCANCODE_LEFT])
        *lx = -STICK_MAX;
    if (keys[SDL_SCANCODE_RIGHT])
        *lx = STICK_MAX;
    if (keys[SDL_SCANCODE_UP])
        *ly = STICK_MAX;
    if (keys[SDL_SCANCODE_DOWN])
        *ly = -STICK_MAX;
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
        out->sampling_number = g_sampling;
        out->buttons = buttons;
        out->lx = lx;
        out->ly = ly;
        out->rx = 0;
        out->ry = 0;
        out->attributes = 1;    /* there is a controller */
        return 1;
    }

    if (!p->connected || !p->pad) {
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
        return 1;
    if ((int)player == g_keyboard_player)
        return 1;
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
