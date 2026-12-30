/* kit.c: see kit.h. */
#include "kit.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ui.h"
#include "../plat/plat_paths.h"
#include "../plat/plat_player_window.h"
#include "../plat/plat_time.h"

bool kit_focus_first;
static struct { char text[256]; double until; bool typing, typing_next; BareId slider; } K;

BareAnim kit_fade(void) {
    static uint64_t next;
    static bool calm;
    uint64_t now = plat_ticks_ms();
    if (now >= next) {   /* the system setting, read again once a second */
        calm = !plat_playwin_animations();
        next = now + 1000;
    }
    return calm ? BARE_INSTANT : BARE_EASE(0.14f, BARE_EASE_OUT);
}

bool kit_key_pressed(BareState st) {
    return st.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE));
}

void kit_icon(uint32_t cp, float size, BareColor color) {
    char u8[8] = { 0 };
    if (cp < 0x800) { u8[0] = (char)(0xC0 | (cp >> 6)); u8[1] = (char)(0x80 | (cp & 63)); }
    else { u8[0] = (char)(0xE0 | (cp >> 12)); u8[1] = (char)(0x80 | ((cp >> 6) & 63)); u8[2] = (char)(0x80 | (cp & 63)); }
    bare_text(u8, .font = P.icons, .size = size, .color = color, .nowrap = true);
}

bool kit_icon_button(BareId id, const char *name, uint32_t cp, float size, float box, bool on) {
    bool clicked = false;
    bare_row(.id = id, .width = box, .height = box, .radius = box * 0.3f, .align = BARE_CENTER, .justify = BARE_CENTER,
             .a11y = { .role = BARE_ROLE_BUTTON, .label = name, .selected = on }, .focusable = true,
             .color = on ? BARE_RGBA(72, 160, 255, 70) : BARE_CLEAR, .hover = { .color = HOVER },
             .press = { .scale = 0.9f }, .cursor = BARE_CURSOR_HAND, .animate = FADE) {
        clicked = bare_this().clicked || kit_key_pressed(bare_this());
        kit_icon(cp, size, BARE_WHITE);
    }
    return clicked;
}

bool kit_button(BareId id, const char *label, bool main, bool disabled) {
    bool clicked = false;
    bare_row(.id = id, .height = 32, .pad = { 0, 14, 0, 14 }, .radius = 10, .color = main ? ACCENT : HOVER, .align = BARE_CENTER,
             .press = { .scale = 0.96f }, .cursor = BARE_CURSOR_HAND, .focusable = !disabled, .disabled = disabled,
             .opacity = disabled ? 0.4f : 1, .a11y = { .role = BARE_ROLE_BUTTON, .label = label, .disabled = disabled }, .animate = FADE) {
        clicked = !disabled && (bare_this().clicked || kit_key_pressed(bare_this()));
        bare_text(label, .size = 13, .weight = main ? BARE_SEMIBOLD : BARE_REGULAR, .color = BARE_WHITE, .nowrap = true);
    }
    return clicked;
}

bool kit_chip(BareId id, const char *label, bool on, BareRole role) {
    bool clicked = false;
    bare_row(.id = id, .height = 28, .pad = { 0, 11, 0, 11 }, .radius = 9, .align = BARE_CENTER, .color = on ? BARE_RGBA(72, 160, 255, 80) : BARE_CLEAR,
             .hover = { .color = on ? BARE_RGBA(72, 160, 255, 100) : HOVER }, .cursor = BARE_CURSOR_HAND, .focusable = true, .animate = FADE,
             .a11y = { .role = role, .label = label, .selected = on, .checked = on }) {
        clicked = bare_this().clicked || kit_key_pressed(bare_this());
        bare_text(label, .size = 12.5f, .weight = on ? BARE_SEMIBOLD : BARE_REGULAR, .color = on ? BARE_WHITE : DIM, .nowrap = true);
    }
    return clicked;
}

bool kit_switch(BareId id, const char *label, const char *help, bool on) {
    bool clicked = false;
    bare_row(.id = id, .width = BARE_GROW, .pad = { 7, 6, 7, 6 }, .gap = 12, .radius = 9, .align = BARE_CENTER, .hover = { .color = HOVER },
             .cursor = BARE_CURSOR_HAND, .focusable = true, .animate = FADE,
             .a11y = { .role = BARE_ROLE_CHECKBOX, .label = label, .help = help, .checked = on }) {
        clicked = bare_this().clicked || kit_key_pressed(bare_this());
        bare_column(.width = BARE_GROW, .gap = 1) {
            bare_text(label, .size = 13, .color = BARE_WHITE);
            if (help && help[0]) bare_text(help, .size = 11.5f, .color = FAINT);
        }
        bare_stack(.width = 34, .height = 18, .radius = 9, .color = on ? ACCENT : BARE_RGBA(255, 255, 255, 50), .animate = FADE) {
            bare_box(.position = BARE_ABSOLUTE, .x = on ? 18.0f : 2.0f, .y = 2, .width = 14, .height = 14, .radius = 7, .color = BARE_WHITE,
                     .animate_layout = FADE);
        }
    }
    return clicked;
}

bool kit_slider(BareId id, const char *label, const char *value, float *v, float lo, float hi, float step, float def) {
    bool changed = false, moved = fabsf(*v - def) > step * 0.4f;
    float old = *v;
    if (bare_focused() == id) K.slider = id;
    bare_row(.width = BARE_GROW, .height = 30, .pad = { 0, 4, 0, 6 }, .gap = 10, .align = BARE_CENTER) {
        bare_row(.width = 76) bare_text(label, .size = 12.5f, .color = DIM, .nowrap = true);
        if (bare_slider(v, lo, hi, .id = id, .width = BARE_GROW, .a11y = { .label = label })) {
            float way = *v - old;
            *v = roundf(*v / step) * step;
            /* a key moves 1% of the range, and that can be less than one step */
            bool key = bare_key_pressed(BARE_KEY_LEFT) || bare_key_pressed(BARE_KEY_RIGHT) || bare_key_pressed(BARE_KEY_UP) || bare_key_pressed(BARE_KEY_DOWN);
            if (key && fabsf(*v - old) < step * 0.5f) *v = fmaxf(lo, fminf(hi, *v + (way > 0 ? step : -step)));
            changed = true;
        }
        char name[96];
        snprintf(name, sizeof name, "Reset %s", label);
        bare_row(.id = BARE_IDI("kit_reset", (int)(id & 0x7FFFFFFF)), .width = 62, .height = 24, .radius = 7, .align = BARE_CENTER, .justify = BARE_CENTER, .passthrough = !moved, .focusable = moved,
                 .hover = { .color = moved ? HOVER : BARE_CLEAR }, .cursor = moved ? BARE_CURSOR_HAND : BARE_CURSOR_DEFAULT,
                 .a11y = { .role = moved ? BARE_ROLE_BUTTON : BARE_ROLE_TEXT, .label = moved ? name : value, .value = value }) {
            if (moved && (bare_this().clicked || kit_key_pressed(bare_this()))) { *v = def; changed = true; }
            bare_text(value, .size = 12, .color = moved ? BARE_WHITE : FAINT, .nowrap = true);
        }
    }
    return changed;
}

bool kit_is_slider(BareId focus) { return focus && focus == K.slider; }

bool kit_menu_row(BareId id, const char *label, const char *detail, bool checked) {
    bool clicked = false;
    bare_row(.id = id, .width = BARE_GROW, .pad = { 7, 12, 7, 8 }, .gap = 8, .radius = 8, .align = BARE_CENTER,
             .a11y = { .role = BARE_ROLE_MENU_ITEM, .label = label, .help = detail, .checked = checked }, .focusable = true,
             .hover = { .color = HOVER }, .cursor = BARE_CURSOR_HAND, .animate = FADE) {
        clicked = bare_this().clicked || kit_key_pressed(bare_this());
        if (kit_focus_first) { bare_focus(id); kit_focus_first = false; }
        bare_row(.width = 16, .justify = BARE_CENTER) {
            if (checked) kit_icon(IC_CHECK, 12, ACCENT);
        }
        bare_text(label, .size = 13, .color = BARE_WHITE, .nowrap = true, .ellipsis = true, .max_lines = 1);
        if (detail && detail[0]) {
            bare_box(.width = BARE_GROW, .min_width = 12);
            bare_text(detail, .size = 12, .color = DIM, .nowrap = true);
        }
    }
    return clicked;
}

void kit_heading(const char *text) {
    bare_text(text, .size = 11, .weight = BARE_SEMIBOLD, .color = DIM, .letter_spacing = 0.4f);
}

void kit_separator(void) { bare_box(.width = BARE_GROW, .height = 1, .color = LINE); }

void kit_time(char *out, size_t cap, double s) {
    if (s < 0 || !isfinite(s)) s = 0;
    long long t = (long long)s, h = t / 3600, m = t / 60 % 60;
    if (h) snprintf(out, cap, "%lld:%02lld:%02lld", h, m, t % 60);
    else snprintf(out, cap, "%lld:%02lld", m, t % 60);
}

void kit_count(char *out, size_t cap, int n, const char *one, const char *many) { snprintf(out, cap, "%d %s", n, n == 1 ? one : many); }

const char *kit_base_name(const char *path) {
    const char *a = strrchr(path, PLAT_SEPC), *b = strrchr(path, '/');
    const char *s = a > b ? a : b;
    return s ? s + 1 : path;
}

/* ---- the message ---- */

void kit_say(const char *text) {
    snprintf(K.text, sizeof K.text, "%s", text);
    K.until = bare_time() + 4;
    bare_wake();
}

void kit_message(BareVec2 size) {
    double left = K.until - bare_time();
    if (left <= 0 || !K.text[0]) return;
    bare_wake_in((float)left + 0.02f);
    bare_row(.position = BARE_ABSOLUTE, .anchor = BARE_BOTTOM, .x = 0, .y = -126, .max_width = size.x - 40, .pad = { 9, 16, 9, 16 }, .radius = 12,
             .color = SOLID, .shadow = SHADOW, .passthrough = true, .a11y = { .role = BARE_ROLE_STATUS_BAR, .label = K.text }) {
        bare_text(K.text, .size = 13, .color = BARE_WHITE, .max_lines = 2, .ellipsis = true);
    }
}

/* ---- the fields ---- */

bool kit_field(BareId id, char *text, int cap, const char *placeholder, float width) {
    BareState s = bare_input(text, cap, .id = id, .placeholder = placeholder, .width = width, .height = 32, .size = 13);
    if (s.focused) K.typing_next = true;
    return s.changed;
}

bool kit_typing(void) { return K.typing; }

void kit_frame(void) {
    K.typing = K.typing_next;
    K.typing_next = false;
}
