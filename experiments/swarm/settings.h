/* settings.h: all that a user can change in Swarm, in one table. The panel, the file and the presets come from this table. Pure C.
 *
 * To add a setting: add one row to SETTINGS. Then use set->name in swarm.c, or send it to a shader in swarm_gpu.c. */
#ifndef SWARM_SETTINGS_H
#define SWARM_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>

typedef enum SettingKind { K_PERCENT, K_SECONDS, K_NUMBER, K_DEGREES, K_SWITCH, K_CHOICE } SettingKind;
typedef enum SettingGroup { G_BLASTS, G_BUILDS, G_SHAPES, G_SOUND, G_MOTION, G_CAMERA, G_LIGHT, G_COLORS, G_OWN_COLORS, G_PROGRAM, SETTING_GROUPS } SettingGroup;

/* name, group, label, least, most, start value, kind, choices or help */
#define SETTINGS(X) \
    X(explode_on,       G_BLASTS, "Explode on",                 0, 3, 3, K_CHOICE,  "Never|Drops|Hard bass hits|Each loudness peak") \
    X(explode_ease,     G_BLASTS, "Sensitivity",                0, 2, 1, K_PERCENT, "More: weaker hits explode too") \
    X(explode_gap,      G_BLASTS, "Shortest time between",      0.1f, 15, 0.28f, K_SECONDS, "Two explosions are never nearer than this") \
    X(explode_size,     G_BLASTS, "Force",                      0, 3, 1, K_PERCENT, "How hard the particles fly out") \
    X(explode_speed,    G_BLASTS, "Speed of the wave",          0.2f, 3, 1, K_PERCENT, "How fast the explosion goes out") \
    X(explode_small,    G_BLASTS, "Smallest explosion",         0, 1, 0.30f, K_PERCENT, "The size for the weakest hit") \
    X(explode_large,    G_BLASTS, "Largest explosion",          0, 1, 0.80f, K_PERCENT, "The size for the hardest hit") \
    X(drop_size,        G_BLASTS, "Size of drops",              0, 1.5f, 1, K_PERCENT, "The big moments of the song") \
    X(drop_rest,        G_BLASTS, "Quiet time after a drop",    0, 8, 1, K_SECONDS, "No other explosion cuts a drop short") \
    X(explode_back,     G_BLASTS, "Time to come back",          0.2f, 4, 1, K_PERCENT, "Less: the shape is back sooner") \
    X(explode_early,    G_BLASTS, "Start earlier",              -0.3f, 0.3f, 0, K_SECONDS, "Above 0: before the beat. Below 0: after it") \
    X(explode_kind,     G_BLASTS, "Kind",                       0, 5, 0, K_CHOICE,  "Mix|Ball|Ring|Fountain|Spiral|Two sides") \
    X(explode_swirl,    G_BLASTS, "Swirl",                      0, 4, 1, K_PERCENT, "Turbulence in the explosion") \
    X(explode_flash,    G_BLASTS, "Flash",                      0, 2, 1, K_PERCENT, "Light at each explosion") \
    X(explode_shake,    G_BLASTS, "Camera shake",               0, 4, 1, K_PERCENT, "") \
    X(explode_bend,     G_BLASTS, "Shock wave",                 0, 4, 1, K_PERCENT, "The picture bends at the front of the wave") \
    X(build_kind,       G_BUILDS, "Kind",                       0, 9, 0, K_CHOICE,  "Mix|Black hole|String|Crystal|Storm|Shell|Tunnel|Three balls|Wall|None") \
    X(build_time,       G_BUILDS, "Length",                     0.5f, 6, 1.9f, K_SECONDS, "How long before a drop it starts") \
    X(build_least,      G_BUILDS, "Only for strong drops",      0, 1, 0.3f, K_PERCENT, "More: weak drops have no build-up") \
    X(build_dark,       G_BUILDS, "Darkness",                   0, 1.8f, 1, K_PERCENT, "The light goes down before the drop") \
    X(shape_time,       G_SHAPES, "Time for each shape",        2, 90, 12.5f, K_SECONDS, "") \
    X(shape_drop,       G_SHAPES, "New shape at each drop",     0, 1, 1, K_SWITCH, "") \
    X(shape_blast,      G_SHAPES, "Change inside an explosion", 0, 1, 1, K_SWITCH, "A new shape waits for an explosion that is near") \
    X(shape_change,     G_SHAPES, "Length of a change",         0.2f, 8, 3, K_SECONDS, "") \
    X(shape_change_blast, G_SHAPES, "Length in an explosion",   0.2f, 8, 1.1f, K_SECONDS, "") \
    X(shape_title,      G_SHAPES, "Song name at the start",     0, 20, 6.5f, K_SECONDS, "0: no name") \
    X(shape_order,      G_SHAPES, "Order",                      0, 1, 0, K_CHOICE, "Mixed|As in the list") \
    X(shape_stars,      G_SHAPES, "Only shapes with a star",    0, 1, 0, K_SWITCH, "Click the stars in the list of shapes") \
    X(shape_size,       G_SHAPES, "Size",                       0.3f, 2, 1, K_PERCENT, "") \
    X(shape_fuzz,       G_SHAPES, "Blur of the lines",          0, 20, 1, K_PERCENT, "More: a cloud. Less: thin lines") \
    X(shape_life,       G_SHAPES, "Movement",                   0, 3, 1, K_PERCENT, "Wings, legs, waves and wind") \
    X(shape_loose,      G_SHAPES, "Loose particles",            0, 1, 0.18f, K_PERCENT, "They float around the shape") \
    X(shape_dust,       G_SHAPES, "Free dust",                  0, 1, 0.06f, K_PERCENT, "They go where they want") \
    X(sound_all,        G_SOUND,  "Reaction to the song",       0, 3, 1, K_PERCENT, "All bands") \
    X(sound_bass,       G_SOUND,  "Bass",                       0, 3, 1, K_PERCENT, "") \
    X(sound_kick,       G_SOUND,  "Kicks",                      0, 4, 1, K_PERCENT, "") \
    X(sound_treble,     G_SOUND,  "Treble sparks",              0, 5, 1, K_PERCENT, "") \
    X(sound_push,       G_SOUND,  "Sound moves the particles",  0, 4, 1, K_PERCENT, "") \
    X(sound_light,      G_SOUND,  "Sound lights the particles", 0, 4, 1, K_PERCENT, "") \
    X(move_speed,       G_MOTION, "Speed of time",              0, 3, 1, K_PERCENT, "") \
    X(move_hold,        G_MOTION, "Hold on the shape",          0.05f, 4, 1, K_PERCENT, "Less: soft as smoke. More: hard as steel") \
    X(move_air,         G_MOTION, "Air resistance",             0.1f, 4, 1, K_PERCENT, "Less: the particles swing longer") \
    X(move_flow,        G_MOTION, "Turbulence",                 0, 6, 1, K_PERCENT, "") \
    X(move_gas,         G_MOTION, "Pressure",                   0, 5, 1, K_PERCENT, "Particles push each other away") \
    X(move_fall,        G_MOTION, "Gravity",                    -10, 10, 0, K_NUMBER, "Below 0: the particles go up") \
    X(move_wind,        G_MOTION, "Wind",                       -10, 10, 0, K_NUMBER, "") \
    X(move_turn,        G_MOTION, "Whirl",                      -10, 10, 0, K_NUMBER, "Turns all particles around the middle") \
    X(move_mouse,       G_MOTION, "Force of the mouse",         0, 4, 1, K_PERCENT, "") \
    X(move_mouse_wide,  G_MOTION, "Reach of the mouse",         0.2f, 4, 1, K_PERCENT, "") \
    X(cam_far,          G_CAMERA, "Distance",                   0.3f, 2.5f, 1, K_PERCENT, "") \
    X(cam_turn,         G_CAMERA, "Turn speed",                 -6, 6, 1, K_PERCENT, "0: it stays. Below 0: the other way") \
    X(cam_tilt,         G_CAMERA, "Tilt",                       -80, 80, 0, K_DEGREES, "") \
    X(cam_sway,         G_CAMERA, "Sway",                       0, 5, 1, K_PERCENT, "") \
    X(cam_lens,         G_CAMERA, "Lens",                       0.4f, 3, 1, K_PERCENT, "Less: wide. More: narrow") \
    X(cam_kick,         G_CAMERA, "Jump with the kicks",        0, 6, 1, K_PERCENT, "") \
    X(cam_blur,         G_CAMERA, "Blur out of focus",          0, 6, 1, K_PERCENT, "") \
    X(cam_trail,        G_CAMERA, "Lines of fast particles",    0, 8, 1, K_PERCENT, "How long a fast particle looks") \
    X(light_all,        G_LIGHT,  "Brightness",                 0.1f, 4, 1, K_PERCENT, "") \
    X(light_size,       G_LIGHT,  "Size of a particle",         0.3f, 5, 1, K_PERCENT, "") \
    X(light_glow,       G_LIGHT,  "Glow",                       0, 5, 1, K_PERCENT, "") \
    X(light_fog,        G_LIGHT,  "Fog",                        0, 6, 1, K_PERCENT, "") \
    X(light_sun,        G_LIGHT,  "Sunlight",                   0, 4, 1, K_PERCENT, "Light with shadows from one side") \
    X(light_core,       G_LIGHT,  "Light in the middle",        0, 4, 1, K_PERCENT, "It follows the bass") \
    X(light_even,       G_LIGHT,  "Same brightness",            0, 1.5f, 1, K_PERCENT, "Bright pictures get darker, as for an eye") \
    X(light_contrast,   G_LIGHT,  "Contrast",                   0.4f, 2.5f, 1, K_PERCENT, "") \
    X(light_edge,       G_LIGHT,  "Dark corners",               0, 2, 1, K_PERCENT, "") \
    X(light_fringe,     G_LIGHT,  "Color fringes",              0, 10, 1, K_PERCENT, "At the edges of the picture") \
    X(light_grain,      G_LIGHT,  "Film grain",                 0, 12, 1, K_PERCENT, "") \
    X(color_theme,      G_COLORS, "Colors",                     0, 8, 0, K_CHOICE, "The song selects|Ember|Deep sea|Orchid|Aurora|Blood and ice|Bone|Cover of the song|My colors") \
    X(color_full,       G_COLORS, "Strength",                   0, 3, 1, K_PERCENT, "0: black and white") \
    X(color_shift,      G_COLORS, "Shift",                      -180, 180, 0, K_DEGREES, "Turns all colors around the color wheel") \
    X(color_cycle,      G_COLORS, "Rainbow speed",              -3, 3, 0, K_NUMBER, "Turns in 10 seconds") \
    X(color_change,     G_COLORS, "Speed of a change",          0.1f, 10, 1, K_PERCENT, "") \
    X(sky_light,        G_COLORS, "Background light",           0, 30, 1, K_PERCENT, "") \
    X(sky_own,          G_COLORS, "Background of its own",      0, 1, 0, K_SWITCH, "Off: from the colors of the particles") \
    X(sky_hue,          G_COLORS, "Background color",           0, 360, 230, K_DEGREES, "") \
    X(sky_full,         G_COLORS, "Background strength",        0, 1, 0.8f, K_PERCENT, "") \
    X(own1_hue,         G_OWN_COLORS, "Bass: color",            0, 360, 255, K_DEGREES, "") \
    X(own1_full,        G_OWN_COLORS, "Bass: strength",         0, 1, 0.95f, K_PERCENT, "") \
    X(own1_light,       G_OWN_COLORS, "Bass: light",            0, 1.5f, 0.9f, K_PERCENT, "") \
    X(own2_hue,         G_OWN_COLORS, "Low middle: color",      0, 360, 322, K_DEGREES, "") \
    X(own2_full,        G_OWN_COLORS, "Low middle: strength",   0, 1, 0.92f, K_PERCENT, "") \
    X(own2_light,       G_OWN_COLORS, "Low middle: light",      0, 1.5f, 0.95f, K_PERCENT, "") \
    X(own3_hue,         G_OWN_COLORS, "High middle: color",     0, 360, 180, K_DEGREES, "") \
    X(own3_full,        G_OWN_COLORS, "High middle: strength",  0, 1, 0.8f, K_PERCENT, "") \
    X(own3_light,       G_OWN_COLORS, "High middle: light",     0, 1.5f, 1, K_PERCENT, "") \
    X(own4_hue,         G_OWN_COLORS, "Treble: color",          0, 360, 45, K_DEGREES, "") \
    X(own4_full,        G_OWN_COLORS, "Treble: strength",       0, 1, 0.3f, K_PERCENT, "") \
    X(own4_light,       G_OWN_COLORS, "Treble: light",          0, 1.5f, 1, K_PERCENT, "") \
    X(particles,        G_PROGRAM, "Particles",                 0, 3, 1, K_CHOICE, "260,000|1 million|2 million|4 million") \
    X(pause_speed,      G_PROGRAM, "Movement in a pause",       0, 1, 0.22f, K_PERCENT, "") \
    X(volume,           G_PROGRAM, "Volume",                    0, 1, 0.8f, K_PERCENT, "") \
    X(show_names,       G_PROGRAM, "Show the name of a shape",  0, 1, 1, K_SWITCH, "When you select one") \
    X(show_hint,        G_PROGRAM, "Show the keys at the start", 0, 1, 1, K_SWITCH, "")

typedef struct Settings {
#define X(name, ...) float name;
    SETTINGS(X)
#undef X
} Settings;
enum { SETTING_COUNT = (int)(sizeof(Settings) / sizeof(float)) };

typedef struct SettingInfo {
    const char *name, *label, *help;     /* help: for K_CHOICE the choices with | between them */
    float lo, hi, start;
    SettingKind kind;
    SettingGroup group;
} SettingInfo;
extern const SettingInfo SETTING[SETTING_COUNT];
extern const char *const SETTING_GROUP_NAMES[SETTING_GROUPS];

float *setting_at(Settings *s, int i);
void settings_start(Settings *s);                 /* the start values: Intense */
typedef enum SettingMode { MODE_MILD, MODE_INTENSE, MODE_COUNT } SettingMode;
/* A mode sets only how often and how hard the song explodes, so all other choices stay. */
void settings_mode(Settings *s, SettingMode mode);
int  settings_mode_of(const Settings *s);         /* -1: changed by the user */
void settings_clean(Settings *s);                 /* all values in their limits */
void setting_text(int i, float v, char *out, int cap);            /* for a person: 120%, 1.5 s, Ring */
bool setting_choice(int i, int choice, char *out, int cap);       /* false: no such choice */

/* The file: a line `name = value` for each setting, with comments. Lines that are not known stay out. The caller adds its own lines (star, off). */
int  settings_write(const Settings *s, char *out, int cap);
/* Gives the other known lines to `more` (NULL: none). Returns the number of settings in the text. Settings without a line do not change. */
int  settings_read(Settings *s, const char *text, void (*more)(void *user, const char *name, const char *value), void *user);
void settings_surprise(Settings *s, unsigned seed);               /* changes the look and the movement, not the program and not the explosion times */

#endif
