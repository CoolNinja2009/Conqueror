/* kit.h: the small controls, colours and helpers that the parts of the player's window share (ui.c, panel.c and the others). */
#ifndef PLAY_KIT_H
#define PLAY_KIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bare.h"

#define ACCENT BARE_RGB(72, 160, 255)
#define PANEL BARE_RGBA(14, 14, 18, 205)
#define SOLID BARE_RGBA(22, 22, 28, 255)
#define DIM BARE_RGBA(255, 255, 255, 165)
#define FAINT BARE_RGBA(255, 255, 255, 110)
#define HOVER BARE_RGBA(255, 255, 255, 34)
#define LINE BARE_RGBA(255, 255, 255, 22)
#define SHADOW ((BareShadow){ 0, 8, 32, 0, BARE_RGBA(0, 0, 0, 120) })
#define FADE kit_fade()

enum { IC_PLAY = 0xE768, IC_PAUSE = 0xE769, IC_PREV = 0xE892, IC_NEXT = 0xE893, IC_VOLUME = 0xE767, IC_MUTE = 0xE74F,
       IC_FULL = 0xE740, IC_UNFULL = 0xE73F, IC_SUBS = 0xE7F0, IC_AUDIO = 0xE8D6, IC_SPEED = 0xEC4A, IC_PIP = 0xE8A7,
       IC_MIN = 0xE921, IC_MAX = 0xE922, IC_RESTORE = 0xE923, IC_CLOSE = 0xE8BB, IC_CHECK = 0xE73E, IC_REPLAY = 0xE72C,
       IC_MORE = 0xE712, IC_SETTINGS = 0xE713, IC_OPEN = 0xE8E5, IC_LIST = 0xE8FD, IC_CHEVRON = 0xE76C, IC_BACK = 0xE72B,
       IC_SHUFFLE = 0xE8B1, IC_REPEAT = 0xE8EE, IC_REPEAT_ONE = 0xE8ED, IC_ADD = 0xE710, IC_REMOVE = 0xE711, IC_SAVE = 0xE74E,
       IC_SEARCH = 0xE721, IC_TIMER = 0xE916, IC_VIDEO = 0xE714, IC_SOUND = 0xE9E9, IC_LYRICS = 0xE8BD, IC_EDIT = 0xE70F,
       IC_UNDO = 0xE7A7, IC_LEFT = 0xE76B, IC_DOWN = 0xE70D, IC_CAMERA = 0xE722, IC_WARN = 0xE7BA, IC_GLOBE = 0xE774 };

/* The one animation: the feedback time of Conqueror, and none when the animations of Windows are off. */
BareAnim kit_fade(void);
void kit_icon(uint32_t cp, float size, BareColor color);
/* Enter or Space on a focused control: the same as a click. */
bool kit_key_pressed(BareState st);
/* name: what a screen reader calls it */
bool kit_icon_button(BareId id, const char *name, uint32_t cp, float size, float box, bool on);
/* A button with a text. main: the button of the main action. */
bool kit_button(BareId id, const char *label, bool main, bool disabled);
/* A choice of a small group (a tab, a preset): on shows that it is the chosen one. */
bool kit_chip(BareId id, const char *label, bool on, BareRole role);
/* A switch with its name at the left. True when the user changed it. */
bool kit_switch(BareId id, const char *label, const char *help, bool on);
/* A slider with its name at the left and its value at the right. The value is a button that sets it back to def when it is different. */
bool kit_slider(BareId id, const char *label, const char *value, float *v, float lo, float hi, float step, float def);
bool kit_is_slider(BareId focus);   /* the focused control is a slider: the arrow keys move it */
bool kit_menu_row(BareId id, const char *label, const char *detail, bool checked);
void kit_heading(const char *text);
void kit_separator(void);
/* The next menu row takes the focus (a menu that the keyboard opened). */
extern bool kit_focus_first;

/* "3:07" or "1:02:03" */
void kit_time(char *out, size_t cap, double seconds);
/* "14 songs", "1 song" */
void kit_count(char *out, size_t cap, int n, const char *one, const char *many);
const char *kit_base_name(const char *path);
/* One short message at the bottom of the window for some seconds. */
void kit_say(const char *text);
void kit_message(BareVec2 size);   /* draws it */

/* A text field of the window has the keyboard, so mpv gets no keys. */
bool kit_field(BareId id, char *text, int cap, const char *placeholder, float width);
bool kit_typing(void);
void kit_frame(void);              /* at the start of each frame */

#endif
