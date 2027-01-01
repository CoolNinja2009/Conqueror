/* vis_opts.h: the options of the visualiser of Conqueror Player (docs/plans/m4-audio-visualiser.md, section 2.7).
 *
 * The file player-visualiser.conf has one "key=value" line for each option. The first value of each key in the
 * table of vis_opts.c is the default. An unknown key or value is ignored. The value of each enum below is the
 * index of its text in the table, so all defaults are 0, and the yes/no options are true. */
#ifndef CONQUEROR_VIS_OPTS_H
#define CONQUEROR_VIS_OPTS_H

#include "plat_base.h"
#include "vis_looks.h"

typedef enum VisStyle { VIS_STYLE_ASCII, VIS_STYLE_PARTICLES, VIS_STYLE_PHONK, VIS_STYLE_CUSTOM, VIS_STYLE_SWARM, VIS_STYLE_OFF } VisStyle;
typedef enum VisSensitivity { VIS_SENS_AUTO, VIS_SENS_LOW, VIS_SENS_NORMAL, VIS_SENS_HIGH } VisSensitivity;
typedef enum VisLayout { VIS_LAYOUT_SYMMETRIC, VIS_LAYOUT_LINEAR, VIS_LAYOUT_RING } VisLayout;
typedef enum VisChars { VIS_CHARS_DENSE, VIS_CHARS_BLOCKS, VIS_CHARS_DOTS, VIS_CHARS_SIMPLE } VisChars;
typedef enum VisAsciiColour {
    VIS_ACOL_SPECTRUM, VIS_ACOL_WHITE, VIS_ACOL_GREEN, VIS_ACOL_AMBER, VIS_ACOL_AURORA, VIS_ACOL_COVER
} VisAsciiColour;
typedef enum VisDensity { VIS_DENSITY_NORMAL, VIS_DENSITY_FINE, VIS_DENSITY_LARGE } VisDensity;
typedef enum VisFall { VIS_FALL_NORMAL, VIS_FALL_FAST, VIS_FALL_SLOW } VisFall;
typedef enum VisParticlesColour {
    VIS_PCOL_COVER, VIS_PCOL_BLUE, VIS_PCOL_VIOLET, VIS_PCOL_PINK, VIS_PCOL_AMBER, VIS_PCOL_GREEN, VIS_PCOL_WHITE
} VisParticlesColour;
typedef enum VisCount { VIS_COUNT_NORMAL, VIS_COUNT_FEW, VIS_COUNT_MANY } VisCount;
typedef enum VisRing { VIS_RING_LINE, VIS_RING_BARS, VIS_RING_DOTS } VisRing;
typedef enum VisSwarmMode { VIS_SWARM_INTENSE, VIS_SWARM_MILD } VisSwarmMode;
typedef enum VisBass { VIS_BASS_NORMAL, VIS_BASS_LOW, VIS_BASS_HIGH } VisBass;

typedef enum VisPhonkLook {
#define X(id, key, label) VIS_PHONK_##id,
    VIS_LOOKS(X)
#undef X
    VIS_PHONK_COUNT
} VisPhonkLook;
typedef enum VisPhonkColour {
    VIS_PHCOL_LOOK, VIS_PHCOL_COVER, VIS_PHCOL_GOLD, VIS_PHCOL_RED, VIS_PHCOL_GREEN, VIS_PHCOL_BLUE, VIS_PHCOL_VIOLET, VIS_PHCOL_WHITE
} VisPhonkColour;
typedef enum VisPhonkCentre { VIS_PHCEN_LETTERS, VIS_PHCEN_COVER, VIS_PHCEN_NONE } VisPhonkCentre;

typedef enum VisPhonkSize { VIS_PHSIZE_NORMAL, VIS_PHSIZE_LARGE, VIS_PHSIZE_LARGEST } VisPhonkSize;
typedef enum VisPhonkPlace { VIS_PHPLACE_MIDDLE, VIS_PHPLACE_HIGHER, VIS_PHPLACE_LOWER } VisPhonkPlace;

typedef struct VisOpts {
    VisStyle style;
    VisSwarmMode swarm_mode;
    VisSensitivity sensitivity;
    bool idle;                          /* the idle animation on pause */
    VisLayout ascii_layout;
    VisChars ascii_chars;
    VisAsciiColour ascii_colour;
    bool ascii_mirror;
    VisDensity ascii_density;
    VisFall ascii_fall;
    bool ascii_peaks;
    bool ascii_glow;
    VisParticlesColour particles_colour;
    VisCount particles_count;
    VisRing particles_ring;
    VisBass particles_bass;
    bool particles_shake;
    VisPhonkLook phonk_look;
    VisPhonkColour phonk_colour;
    VisPhonkCentre phonk_centre;        /* what is in the middle: the first letters of the artist, the cover, nothing */
    VisPhonkSize phonk_size;            /* the size and the place of the picture of a face */
    VisPhonkPlace phonk_place;
    int phonk_change;                   /* each song has its own preset, from its name */
    bool phonk_timer;                   /* the time of the song below the shape */
    bool phonk_smoke;
    bool phonk_camera;                  /* the zoom, the turn and the blur on a kick */
} VisOpts;

void vis_opts_defaults(VisOpts *o);
/* Sets one option from its file key and value. False for an unknown key or value (o does not change). */
bool vis_opts_set(VisOpts *o, const char *key, const char *value);
/* The file value of one option, NULL for an unknown key. */
const char *vis_opts_get(const VisOpts *o, const char *key);
/* All options as "key=value" lines (LF). Returns the length, or 0 when cap is too small. */
int  vis_opts_format(const VisOpts *o, char *text, int cap);
/* Sets the options of the lines in text (n bytes). Accepts CR LF, a UTF-8 BOM, "#" comments and spaces around the
 * key and the value. Ignores a line longer than 256 characters, an unknown key and an unknown value. Returns the
 * number of options that it set. */
int  vis_opts_parse(VisOpts *o, const char *text, size_t n);
/* Sets the defaults, then the options of the file (64 KB at most). False when the file cannot be read. */
bool vis_opts_load(VisOpts *o, const PlatChar *file);
/* Writes a temporary file next to file, then replaces file with it (plat_move, PLAT_MOVE_REPLACE). */
bool vis_opts_save(const VisOpts *o, const PlatChar *file);

/* The table, for the tab and the tests. */
int         vis_opts_key_count(void);
const char *vis_opts_key(int key);                  /* NULL when key is out of range */
int         vis_opts_value_count(int key);
const char *vis_opts_value_name(int key, int value);   /* NULL when out of range */

#endif
