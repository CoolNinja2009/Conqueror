/* swarm.c: the window, the sound and the keys of Swarm, the test program (README.md). show.c has the rest.
 *
 *     Swarm [song] [key=value ...]
 *
 * For the checks (on Bare's clock, without sound): silent=yes, at=<seconds>, form=<1 to 439, or a name with _ for a space>, build=<1 to 8>, skin=<1 to 7>, count=<1 to 4>, size=<w>x<h>, stats=yes.
 * silent=yes uses no files of the user, unless folder=<path> gives a folder for them. panel=yes opens the settings, and set=<name>:<value> changes one.
 * volume=<0 to 100> is the volume at the start. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "bare.h"
#include "panel.h"
#include "show.h"
#include "../../src/play/vis_dsp.h"

static struct {
    const Song *song;
    SDL_AudioStream *stream;
    SDL_Mutex *lock;
    int cursor;                   /* the next sample for the sound card */
    bool paused, silent, fresh;
    double at;
} A;

static void SDLCALL give_sound(void *user, SDL_AudioStream *stream, int more, int total) {
    (void)user, (void)total;
    int16_t buf[2048];
    SDL_LockMutex(A.lock);
    const Song *s = A.song;
    while (more > 0) {
        int want = more / 4 + 1, n = want < 1024 ? want : 1024;
        if (!s || A.paused || A.cursor >= s->n) memset(buf, 0, (size_t)n * 4);
        else {
            if (n > s->n - A.cursor) n = s->n - A.cursor;
            memcpy(buf, s->pcm + A.cursor * 2, (size_t)n * 4);
            A.cursor += n;
        }
        SDL_PutAudioStreamData(stream, buf, n * 4);
        more -= n * 4;
    }
    SDL_UnlockMutex(A.lock);
}

/* The sound card gets the new song before the old one goes. */
static void new_song(const Song *s) {
    SDL_LockMutex(A.lock);
    A.song = s, A.cursor = (int)(A.at * VIS_RATE), A.paused = false, A.fresh = true;
    SDL_UnlockMutex(A.lock);
    if (!s) return;
    bare_title(s->title);
    if (!A.silent && !A.stream) {
        SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, VIS_RATE };
        if (SDL_InitSubSystem(SDL_INIT_AUDIO)) A.stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, give_sound, NULL);
        if (A.stream) SDL_SetAudioStreamGain(A.stream, SET.volume), SDL_ResumeAudioStreamDevice(A.stream);
    }
}

int main(int argc, char **argv) {
    (void)argv;
    int wargc = 0, width = 1280, height = 720;
    PlatChar **wargv = plat_args(&wargc);
    bool stats = false;
    const PlatChar *file = NULL;
    static char folder[1024], want_form[100] = "";
    for (int i = 1; i < argc && wargv && i < wargc; i++) {        /* before the other words: they change the saved settings */
        char arg[1024];
        if (plat_utf16_to_utf8(wargv[i], -1, arg, sizeof arg) > 0) {
            if (!strncmp(arg, "folder=", 7)) snprintf(folder, sizeof folder, "%s", arg + 7);
            if (!strncmp(arg, "silent=", 7)) A.silent = true;
        }
    }
    if (!folder[0] && !A.silent) {
        char *home = SDL_GetPrefPath("Conqueror", "Swarm");
        if (home) snprintf(folder, sizeof folder, "%s", home);
        SDL_free(home);
    }
    static PlatChar wide[4096];
    show_start(folder[0] && plat_utf8_to_utf16(folder, -1, wide, 4096) > 0 ? wide : NULL, true, new_song);
    for (int i = 1; i < argc && wargv && i < wargc; i++) {
        char key[64] = "", arg[256];
        if (plat_utf16_to_utf8(wargv[i], -1, arg, sizeof arg) <= 0) { file = wargv[i]; continue; }
        int value = 0;
        if (sscanf(arg, "%15[a-z]=%n", key, &value) != 1 || !value || strlen(key) < 2) { file = wargv[i]; continue; }
        if (!strcmp(key, "at")) A.at = atof(arg + value);
        else if (!strcmp(key, "silent") || !strcmp(key, "folder")) continue;
        else if (!strcmp(key, "panel")) panel_show(true);
        else if (!strcmp(key, "set")) { for (char *c = arg + value; *c; c++) if (*c == ':') *c = '='; settings_read(&SET, arg + value, NULL, NULL); }
        else if (!strcmp(key, "stats")) stats = true;
        else if (!strcmp(key, "volume")) SET.volume = (float)atoi(arg + value) / 100;
        else if (!strcmp(key, "build")) SET.build_kind = (float)atoi(arg + value);
        else if (!strcmp(key, "form")) {
            for (char *c = arg + value; *c; c++) if (*c == '_') *c = ' ';
            if (arg[value + strspn(arg + value, "0123456789")]) snprintf(want_form, sizeof want_form, "%s", arg + value);
            else snprintf(want_form, sizeof want_form, "%d", atoi(arg + value) - 1);
        }
        else if (!strcmp(key, "skin")) SET.color_theme = (float)atoi(arg + value);
        else if (!strcmp(key, "count")) SET.particles = (float)(atoi(arg + value) - 1);
        else if (!strcmp(key, "size")) sscanf(arg + value, "%dx%d", &width, &height);
        else file = wargv[i];
    }
    settings_clean(&SET);
    if (!bare_window_with(.width = width, .height = height, .title = "Swarm")) return 1;
    bare_background(BARE_RGB(0, 0, 0));
    static const char *const MORE[] = { "seguisym.ttf", "msyh.ttc", "malgun.ttf", "YuGothM.ttc" };      /* the stars, and names of songs in other scripts */
    const char *windows = SDL_getenv("WINDIR");
    for (int i = 0; i < 4; i++) bare_font_add_fallback(bare_font_later(bare_fmt("%s/Fonts/%s", windows ? windows : "C:/Windows", MORE[i])));
    A.lock = SDL_CreateMutex();
    if (want_form[0]) show_form(want_form);
    if (file) show_open(file, -1, NULL);
    while (A.silent && show_loading() && !show_ready()) plat_sleep(5);          /* the checks start with the whole song */

    VisClock clock = { 0 };
    double began = 0, still = 0, slow = 0, slowest = 0, off = 0, t = 0;
    int nslow = 0;
    bool full = false, turn_full = false;
    const Song *told = NULL;
    while (bare_frame()) {
        float dt = bare_dt();
        if (dt < 0) dt = 0;
        const char *dropped = bare_file_dropped();
        if (dropped && !show_drop(dropped) && plat_utf8_to_utf16(dropped, -1, wide, 4096) > 0) A.at = 0, show_open(wide, -1, NULL);
        if (A.fresh) A.fresh = false, began = bare_time(), off = 0, vis_clock_jump(&clock, A.at);
        const Song *s = A.song;

        /* The keys. */
        double jump = 0;
        bool typing = show_typing(), busy = show_has_keys(), ctrl = bare_key_down(BARE_KEY_CTRL);   /* the keys go to a field or to a control */
        if (show_escape() && !show_close() && full) turn_full = true;
        if (!typing) {
            static const struct { BareKey key; ShowKey does; } KEYS[] = { { BARE_KEY_H, SHOW_HELP }, { BARE_KEY_S, SHOW_SETTINGS }, { BARE_KEY_L, SHOW_SHAPES }, { BARE_KEY_M, SHOW_MODE }, { BARE_KEY_A, SHOW_AUTO },
                { BARE_KEY_C, SHOW_COLORS }, { BARE_KEY_N, SHOW_NEXT }, { BARE_KEY_B, SHOW_BACK }, { BARE_KEY_R, SHOW_NEW }, { BARE_KEY_P, SHOW_COUNT } };
            for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0] && !ctrl; i++) if (bare_key_pressed(KEYS[i].key)) show_key(KEYS[i].does);
            if (ctrl && bare_key_pressed(BARE_KEY_Z)) show_key(SHOW_UNDO);
            for (int i = 0; i < 9; i++) if (bare_key_pressed((BareKey)(BARE_KEY_1 + i))) show_form(bare_fmt("%d", i));
            if (!busy && bare_key_pressed(BARE_KEY_SPACE)) A.paused = !A.paused;
            if (!busy && bare_key_pressed(BARE_KEY_LEFT)) jump = -5;
            if (!busy && bare_key_pressed(BARE_KEY_RIGHT)) jump = 5;
            if (!busy && (bare_key_pressed(BARE_KEY_UP) || bare_key_pressed(BARE_KEY_DOWN))) SET.volume += bare_key_down(BARE_KEY_UP) ? 0.05f : -0.05f, settings_clean(&SET);
            if (bare_key_pressed(BARE_KEY_F)) turn_full = true;
        }
        static float gain = -1;
        if (A.stream && gain != SET.volume) gain = SET.volume, SDL_SetAudioStreamGain(A.stream, gain);
        if (turn_full || bare_key_pressed(BARE_KEY_F11)) {
            turn_full = false;
            int n = 0;
            SDL_Window **all = SDL_GetWindows(&n);
            full = !full;
            if (n > 0) SDL_SetWindowFullscreen(all[0], full);
            SDL_free(all);
        }

        /* The time in the song. */
        t = 0;
        if (s && A.silent) off += jump, t = A.at + bare_time() - began + off;
        else if (s) {
            SDL_LockMutex(A.lock);
            if (jump != 0) {
                double to = (double)A.cursor / VIS_RATE + jump;
                A.cursor = (int)((to < 0 ? 0 : to > s->map.duration - 1 ? s->map.duration - 1 : to) * VIS_RATE);
            }
            double read = (double)A.cursor / VIS_RATE - 0.030;       /* what the sound card still has */
            SDL_UnlockMutex(A.lock);
            if (jump != 0) vis_clock_jump(&clock, read);
            t = A.stream ? vis_clock_step(&clock, read, A.paused, 1, dt) : bare_time() - began;
        }
        if (t < 0) t = 0;
        still = A.paused ? still + dt : 0;

        bare_stack(.width = BARE_GROW, .height = BARE_GROW) {
            BareVec2 size = bare_window_size();
            BareState view = bare_box(.id = BARE_ID("swarm_view"), .position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = size.x, .height = size.y);
            ShowIn in = { .size = size, .dt = dt, .t = t, .paused = A.paused, .silent = A.silent, .pressed = view.pressed, .right = view.right_pressed, .hovered = view.hovered };
            show_frame(&in);
            show_panels(&in);
        }
        slow += dt, nslow++;
        if (dt > slowest) slowest = dt;
        if (stats && slow >= 1) {
            if (s && told != s) told = s, show_stats();
            printf("t=%.2f fps=%.0f slowest_ms=%.1f form=%s\n", t, nslow / slow, slowest * 1000, show_form_now());
            fflush(stdout);
            slow = slowest = 0, nslow = 0;
        }
        bare_continuous(still < 600);
    }
    if (A.stream) SDL_DestroyAudioStream(A.stream);
    show_end();
    SDL_DestroyMutex(A.lock);
    plat_args_free(wargv);
    bare_quit();
    return 0;
}
