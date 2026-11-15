#include "client.h"
#include "common.h"
#include "console.h"
#include "groad_window.h"
#include "input.h"
#include "keys.h"
#include "quakedef.h"
#include "sys.h"
#include "vid.h"
#include "vid_groad.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <xkbcommon/xkbcommon-keysyms.h>

#ifndef BTN_LEFT
#define BTN_LEFT 0x110
#define BTN_RIGHT 0x111
#define BTN_MIDDLE 0x112
#define BTN_SIDE 0x113
#define BTN_EXTRA 0x114
#endif

cvar_t in_mouse = { "in_mouse", "1" };
cvar_t _windowed_mouse = { "_windowed_mouse", "1", true };
static cvar_t m_filter = { "m_filter", "0" };

static bool mouse_available;
static bool mouse_grabbed;
static bool window_focused;
static bool relative_warning_printed;
static bool mouse_motion_reported;
static float mouse_x;
static float mouse_y;

static knum_t key_from_keysym(uint32_t keysym)
{
    if (keysym >= XKB_KEY_A && keysym <= XKB_KEY_Z) {
        return (knum_t)(K_a + (keysym - XKB_KEY_A));
    }
    if (keysym >= XKB_KEY_space && keysym <= XKB_KEY_asciitilde) {
        return (knum_t)keysym;
    }
    if (keysym >= XKB_KEY_F1 && keysym <= XKB_KEY_F15) {
        return (knum_t)(K_F1 + (keysym - XKB_KEY_F1));
    }

    switch (keysym) {
    case XKB_KEY_BackSpace: return K_BACKSPACE;
    case XKB_KEY_Tab: return K_TAB;
    case XKB_KEY_Clear: return K_CLEAR;
    case XKB_KEY_Return: return K_ENTER;
    case XKB_KEY_Pause: return K_PAUSE;
    case XKB_KEY_Escape: return K_ESCAPE;
    case XKB_KEY_Delete: return K_DEL;
    case XKB_KEY_KP_0: return K_KP0;
    case XKB_KEY_KP_1: return K_KP1;
    case XKB_KEY_KP_2: return K_KP2;
    case XKB_KEY_KP_3: return K_KP3;
    case XKB_KEY_KP_4: return K_KP4;
    case XKB_KEY_KP_5: return K_KP5;
    case XKB_KEY_KP_6: return K_KP6;
    case XKB_KEY_KP_7: return K_KP7;
    case XKB_KEY_KP_8: return K_KP8;
    case XKB_KEY_KP_9: return K_KP9;
    case XKB_KEY_KP_Decimal: return K_KP_PERIOD;
    case XKB_KEY_KP_Divide: return K_KP_DIVIDE;
    case XKB_KEY_KP_Multiply: return K_KP_MULTIPLY;
    case XKB_KEY_KP_Subtract: return K_KP_MINUS;
    case XKB_KEY_KP_Add: return K_KP_PLUS;
    case XKB_KEY_KP_Enter: return K_KP_ENTER;
    case XKB_KEY_KP_Equal: return K_KP_EQUALS;
    case XKB_KEY_Up: return K_UPARROW;
    case XKB_KEY_Down: return K_DOWNARROW;
    case XKB_KEY_Left: return K_LEFTARROW;
    case XKB_KEY_Right: return K_RIGHTARROW;
    case XKB_KEY_Insert: return K_INS;
    case XKB_KEY_Home: return K_HOME;
    case XKB_KEY_End: return K_END;
    case XKB_KEY_Page_Up: return K_PGUP;
    case XKB_KEY_Page_Down: return K_PGDN;
    case XKB_KEY_Num_Lock: return K_NUMLOCK;
    case XKB_KEY_Caps_Lock: return K_CAPSLOCK;
    case XKB_KEY_Scroll_Lock: return K_SCROLLOCK;
    case XKB_KEY_Shift_R: return K_RSHIFT;
    case XKB_KEY_Shift_L: return K_LSHIFT;
    case XKB_KEY_Control_R: return K_RCTRL;
    case XKB_KEY_Control_L: return K_LCTRL;
    case XKB_KEY_Alt_R: return K_RALT;
    case XKB_KEY_Alt_L: return K_LALT;
    case XKB_KEY_Meta_R: return K_RMETA;
    case XKB_KEY_Meta_L: return K_LMETA;
    case XKB_KEY_Super_L: return K_LSUPER;
    case XKB_KEY_Super_R: return K_RSUPER;
    case XKB_KEY_Mode_switch: return K_MODE;
    case XKB_KEY_Multi_key: return K_COMPOSE;
    case XKB_KEY_Help: return K_HELP;
    case XKB_KEY_Print: return K_PRINT;
    case XKB_KEY_Sys_Req: return K_SYSREQ;
    case XKB_KEY_Break: return K_BREAK;
    case XKB_KEY_Menu: return K_MENU;
    default: return K_UNKNOWN;
    }
}

static knum_t key_from_button(uint32_t button)
{
    switch (button) {
    case BTN_LEFT: return K_MOUSE1;
    case BTN_RIGHT: return K_MOUSE2;
    case BTN_MIDDLE: return K_MOUSE3;
    case BTN_SIDE: return K_MOUSE4;
    case BTN_EXTRA: return K_MOUSE5;
    default: return K_UNKNOWN;
    }
}

static void set_mouse_grab(bool enabled)
{
    struct groad_window *window = GROAD_VID_Window();

    if (!window || enabled == mouse_grabbed) {
        return;
    }
    if (groad_window_set_relative_pointer(window, enabled) != 0 && enabled &&
        errno == ENOTSUP && !relative_warning_printed) {
        Con_Printf("Wayland compositor has no relative-pointer lock; "
                   "using edge-limited motion deltas.\n");
        relative_warning_printed = true;
    }
    mouse_grabbed = enabled;
    mouse_x = mouse_y = 0.0f;
}

void IN_ProcessEvents(void)
{
    struct groad_window *window = GROAD_VID_Window();
    struct groad_window_event event;

    if (!window) {
        return;
    }
    if (groad_window_poll_events(window) < 0) {
        groad_window_set_should_close(window, true);
        return;
    }
    while (groad_window_next_event(window, &event) > 0) {
        switch (event.type) {
        case GROAD_WINDOW_EVENT_KEY: {
            knum_t key = key_from_keysym(event.data.key.keysym);
            if (key != K_UNKNOWN) {
                Key_Event(key, event.data.key.pressed);
            }
            break;
        }
        case GROAD_WINDOW_EVENT_POINTER_MOTION:
            if (mouse_available && mouse_grabbed) {
                mouse_x += (float)event.data.motion.dx;
                mouse_y += (float)event.data.motion.dy;
            }
            break;
        case GROAD_WINDOW_EVENT_POINTER_BUTTON: {
            knum_t key = key_from_button(event.data.button.button);
            if (key != K_UNKNOWN) {
                Key_Event(key, event.data.button.pressed);
            }
            break;
        }
        case GROAD_WINDOW_EVENT_POINTER_AXIS:
            if (event.data.axis.y != 0.0) {
                knum_t key = event.data.axis.y < 0.0 ?
                    K_MWHEELUP : K_MWHEELDOWN;
                Key_Event(key, true);
                Key_Event(key, false);
            }
            break;
        case GROAD_WINDOW_EVENT_FOCUS:
            window_focused = event.data.focus.focused;
            if (!window_focused) {
                set_mouse_grab(false);
                Key_ClearStates();
            }
            break;
        case GROAD_WINDOW_EVENT_NONE:
        default:
            break;
        }
    }
}

void IN_Init(void)
{
    Cvar_RegisterVariable(&in_mouse);
    Cvar_RegisterVariable(&_windowed_mouse);
    Cvar_RegisterVariable(&m_filter);
    mouse_available = !COM_CheckParm("-nomouse");
    mouse_grabbed = false;
    window_focused = false;
    mouse_motion_reported = false;
    mouse_x = mouse_y = 0.0f;
}

void IN_Shutdown(void)
{
    set_mouse_grab(false);
    mouse_available = false;
    window_focused = false;
}

void IN_Commands(void)
{
    struct groad_window *window = GROAD_VID_Window();
    bool want_grab;

    IN_ProcessEvents();
    if (window && groad_window_should_close(window)) {
        Sys_Quit();
    }
    want_grab = mouse_available && in_mouse.value != 0.0f &&
                key_dest == key_game && window_focused;
    set_mouse_grab(want_grab);
}

void IN_Move(usercmd_t *cmd)
{
    static float old_mouse_x;
    static float old_mouse_y;
    float x = mouse_x;
    float y = mouse_y;

    if (!mouse_available || !mouse_grabbed) {
        mouse_x = mouse_y = 0.0f;
        return;
    }
    if (m_filter.value != 0.0f) {
        x = (x + old_mouse_x) * 0.5f;
        y = (y + old_mouse_y) * 0.5f;
    }
    old_mouse_x = mouse_x;
    old_mouse_y = mouse_y;
    mouse_x = mouse_y = 0.0f;

    if (!mouse_motion_reported && (x != 0.0f || y != 0.0f)) {
        Con_Printf("GROAD mouse input applied: dx=%.3f dy=%.3f\n", x, y);
        mouse_motion_reported = true;
    }
    x *= sensitivity.value;
    y *= sensitivity.value;
    if ((in_strafe.state & 1) ||
        (lookstrafe.value &&
         ((in_mlook.state & 1) ^ (int)m_freelook.value))) {
        cmd->sidemove += m_side.value * x;
    } else {
        cl.viewangles[YAW] -= m_yaw.value * x;
    }
    if ((in_mlook.state & 1) ^ (int)m_freelook.value) {
        if (x || y) {
            V_StopPitchDrift();
        }
    }
    if (((in_mlook.state & 1) ^ (int)m_freelook.value) &&
        !(in_strafe.state & 1)) {
        cl.viewangles[PITCH] += m_pitch.value * y;
        cl.viewangles[PITCH] = qclamp(cl.viewangles[PITCH], -70.0f, 80.0f);
    } else if ((in_strafe.state & 1) && noclip_anglehack) {
        cmd->upmove -= m_forward.value * y;
    } else {
        cmd->forwardmove -= m_forward.value * y;
    }
}

void IN_Accumulate(void)
{
}

void IN_ModeChanged(void)
{
}

void IN_ClearStates(void)
{
    mouse_x = mouse_y = 0.0f;
}
