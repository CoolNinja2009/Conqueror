/* plat_hotkey.h: global hotkeys (see plat_base.h).
 *
 * A PlatHotkeys object has its own thread. The thread registers each hotkey and gets the key presses (Windows:
 * RegisterHotKey with no window, and WM_HOTKEY in the message queue of the thread). The fired callback runs on
 * that thread: keep it short, and give the work to another thread.
 *
 * The keys and modifiers are Conqueror's own codes. The Windows file changes them to virtual keys. A hotkey does
 * not fire again while the key is held down (Windows: MOD_NOREPEAT). */
#ifndef CONQUEROR_PLAT_HOTKEY_H
#define CONQUEROR_PLAT_HOTKEY_H

#include "plat_base.h"

typedef struct PlatHotkeys PlatHotkeys;

/* Modifiers: one or more, joined with |. */
enum {
    PLAT_MOD_ALT   = 0x1u,
    PLAT_MOD_CTRL  = 0x2u,
    PLAT_MOD_SHIFT = 0x4u,
    PLAT_MOD_WIN   = 0x8u,
};

/* Keys. The letters and the digits are their ASCII codes. */
enum {
    PLAT_KEY_NONE = 0,
    PLAT_KEY_0 = '0', PLAT_KEY_1, PLAT_KEY_2, PLAT_KEY_3, PLAT_KEY_4,
    PLAT_KEY_5, PLAT_KEY_6, PLAT_KEY_7, PLAT_KEY_8, PLAT_KEY_9,
    PLAT_KEY_A = 'A', PLAT_KEY_B, PLAT_KEY_C, PLAT_KEY_D, PLAT_KEY_E, PLAT_KEY_F, PLAT_KEY_G, PLAT_KEY_H,
    PLAT_KEY_I, PLAT_KEY_J, PLAT_KEY_K, PLAT_KEY_L, PLAT_KEY_M, PLAT_KEY_N, PLAT_KEY_O, PLAT_KEY_P,
    PLAT_KEY_Q, PLAT_KEY_R, PLAT_KEY_S, PLAT_KEY_T, PLAT_KEY_U, PLAT_KEY_V, PLAT_KEY_W, PLAT_KEY_X,
    PLAT_KEY_Y, PLAT_KEY_Z,
    PLAT_KEY_F1 = 0x100, PLAT_KEY_F2, PLAT_KEY_F3, PLAT_KEY_F4, PLAT_KEY_F5, PLAT_KEY_F6, PLAT_KEY_F7,
    PLAT_KEY_F8, PLAT_KEY_F9, PLAT_KEY_F10, PLAT_KEY_F11, PLAT_KEY_F12, PLAT_KEY_F13, PLAT_KEY_F14,
    PLAT_KEY_F15, PLAT_KEY_F16, PLAT_KEY_F17, PLAT_KEY_F18, PLAT_KEY_F19, PLAT_KEY_F20, PLAT_KEY_F21,
    PLAT_KEY_F22, PLAT_KEY_F23, PLAT_KEY_F24,
    PLAT_KEY_SPACE = 0x200, PLAT_KEY_ENTER, PLAT_KEY_TAB, PLAT_KEY_ESC, PLAT_KEY_INSERT, PLAT_KEY_DELETE,
    PLAT_KEY_HOME, PLAT_KEY_END, PLAT_KEY_PAGE_UP, PLAT_KEY_PAGE_DOWN, PLAT_KEY_UP, PLAT_KEY_DOWN,
    PLAT_KEY_LEFT, PLAT_KEY_RIGHT,
};

/* Starts the hotkey thread. fired(id, ctx) runs on that thread when a registered hotkey is pressed. NULL and the
 * last error on failure. */
PlatHotkeys *plat_hotkeys_start(void (*fired)(int id, void *ctx), void *ctx);
/* Registers a hotkey with an id (0 to 0xBFFF, one id for one hotkey). mods: PLAT_MOD_ values, key: a PLAT_KEY_
 * value. Returns PLAT_ERR_SUCCESS, PLAT_ERR_HOTKEY_ALREADY_REGISTERED when another program (or this one) has
 * the same keys, PLAT_ERR_ALREADY_EXISTS when the id is in use, PLAT_ERR_INVALID_PARAMETER for an id or a key
 * that is not known, or another error. Any thread can call it, fired too. */
PlatErr plat_hotkey_add(PlatHotkeys *h, int id, uint32_t mods, uint32_t key);
/* Removes the hotkey with this id. Returns PLAT_ERR_SUCCESS, or the error (the id was not registered). */
PlatErr plat_hotkey_remove(PlatHotkeys *h, int id);
/* Removes all the hotkeys, stops the thread and frees h. After it returns, fired does not run again. Do not call
 * it from fired. */
void plat_hotkeys_stop(PlatHotkeys *h);

#endif
