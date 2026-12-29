/* taskbar.c: plat_taskbar.h for Linux: a mark on the window. The desktops have no common way for the rest. */
#include "sdl.h"

#include "../plat_taskbar.h"

void plat_taskbar_progress(PlatTaskbar state, int permille) { (void)state; (void)permille; }

void plat_taskbar_attention(void) {
    int n = 0;
    SDL_Window **w = SDL_GetWindows(&n);
    if (w && n && !plat_test_run() && !(SDL_GetWindowFlags(w[0]) & SDL_WINDOW_INPUT_FOCUS)) SDL_FlashWindow(w[0], SDL_FLASH_UNTIL_FOCUSED);
    SDL_free(w);
}

/* The screen saver of SDL also holds the sleep of the usual desktops. */
void plat_taskbar_keep_awake(bool on) {
    static bool now;
    if (on == now || plat_test_run()) return;
    now = on;
    if (on) SDL_DisableScreenSaver();
    else SDL_EnableScreenSaver();
}
