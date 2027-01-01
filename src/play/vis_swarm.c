/* vis_swarm.c: see vis_swarm.h. */
#include <string.h>

#include "opts.h"
#include "vis.h"
#include "vis_swarm.h"
#include "../../experiments/swarm/settings.h"
#include "../../experiments/swarm/show.h"

static struct { bool on; int mode; ShowIn in; } W;

static int wanted(void) { return vis_options()->swarm_mode == VIS_SWARM_MILD ? MODE_MILD : MODE_INTENSE; }

/* The mode is an item of the library and a button in the panel of Swarm: the one that changed last wins. */
static void follow_mode(void) {
    int now = show_mode();
    if (wanted() != W.mode) show_set_mode(W.mode = wanted());
    else if (now >= 0 && now != W.mode) W.mode = now, vis_set_option("swarm-mode", now == MODE_MILD ? "mild" : "intense");
}

void vis_swarm_free(void) {
    if (!W.on) return;
    W.on = false;
    show_end();
}
void vis_swarm_song(const PlatChar *file, int stream, const char *title) {
    if (!W.on) {
        PlatChar folder[PLAT_PATH_MAX];
        bool have = opts_state_file(L"Swarm", folder);
        if (have) plat_make_dirs(folder);
        show_start(have ? folder : NULL, false, NULL);
        W.on = true, W.mode = wanted();
        memset(&W.in, 0, sizeof W.in);
        if (show_mode() >= 0 && show_mode() != W.mode) show_set_mode(W.mode);      /* the user selected it in the library */
    }
    show_open(file, stream, title);
}
bool vis_swarm_has_song(void) { return W.on; }
void vis_swarm_cover(BareImage cover, const uint8_t *rgba, int w, int h, int id) { show_cover(cover, rgba, w, h, id); }
void vis_swarm_draw(BareVec2 size, float dt, double t, bool paused, const float *samples) {
    follow_mode();
    W.in.size = size, W.in.dt = dt, W.in.t = t, W.in.paused = paused, W.in.samples = samples;
    show_frame(&W.in);
}
void vis_swarm_panels(BareVec2 size, float top, float bottom, float side) {
    if (show_escape()) show_close();
    W.in.size = size, W.in.top = top, W.in.bottom = bottom, W.in.side = side;
    show_panels(&W.in);
}
bool vis_swarm_moves(void) { return show_moves(&W.in); }
bool vis_swarm_mouse(bool left, bool right) {
    W.in.pressed = left, W.in.right = right;
    return show_dragged();
}
bool vis_swarm_hovered(void) { return show_hovered(); }
bool vis_swarm_typing(void) { return show_typing(); }
bool vis_swarm_has_keys(void) { return show_has_keys(); }
bool vis_swarm_has_panel(void) { return show_has_panel(); }
void vis_swarm_command(const char *word) {
    static const struct { const char *word; ShowKey key; } WORDS[] = { { "settings", SHOW_SETTINGS }, { "shapes", SHOW_SHAPES }, { "mode", SHOW_MODE }, { "help", SHOW_HELP }, { "next", SHOW_NEXT },
        { "back", SHOW_BACK }, { "new", SHOW_NEW }, { "auto", SHOW_AUTO }, { "colors", SHOW_COLORS }, { "undo", SHOW_UNDO } };
    if (!strncmp(word, "open-", 5)) show_close(), show_close(), word += 5;      /* from the options: it opens also when it was open */
    for (size_t i = 0; i < sizeof WORDS / sizeof WORDS[0]; i++) if (!strcmp(word, WORDS[i].word)) show_key(WORDS[i].key);
}
bool vis_swarm_copy(VisSwarmCopy *out) { return W.on && show_copy(out); }
void vis_swarm_video(const VisSwarmCopy *in, const PlatChar *file, int stream) {
    show_start_copy(in);
    W.on = true;
    show_open(file, stream, in->title);
}
bool vis_swarm_waits(void) { return show_loading() && !show_ready(); }
bool vis_swarm_video_draw(BareVec2 size, float dt, double t, const float *samples) {
    ShowIn in = { .size = size, .dt = dt, .t = t, .silent = true, .samples = samples };
    return show_frame(&in);
}
bool vis_swarm_drop(const char *path) { return show_drop(path); }
