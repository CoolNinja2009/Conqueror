/* setfind.c: see setfind.h. */
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "setfind.h"

#define WORD_MAX 48

/* What people type, and the word that Settings has. More than one row with the same word is possible. */
static const struct { const char *typed, *has; } same[] = {
    { "colour", "color" }, { "colours", "color" }, { "night", "dark" }, { "mode", "dark" }, { "theme", "dark" }, { "theme", "liquid" },
    { "style", "liquid" }, { "skin", "liquid" }, { "font", "text size" }, { "bigger", "text size" }, { "zoom", "text size" },
    { "animation", "motion" }, { "animations", "motion" }, { "effects", "motion" }, { "transparency", "glass" }, { "transparent", "glass" },
    { "blur", "glass" }, { "wallpaper", "background" }, { "screenshot", "background updates" }, { "boot", "start" }, { "launch", "start" },
    { "login", "background" }, { "trash", "recycle" }, { "bin", "recycle" }, { "navigation", "sidebar" }, { "panel", "sidebar" },
    { "autoplay", "drive" }, { "usb", "drive" }, { "ram", "memory" }, { "gpu", "graphics" }, { "dgpu", "graphics" }, { "igpu", "graphics" }, { "battery", "graphics" }, { "movies", "video" }, { "movie", "video" }, { "films", "video" },
    { "music", "cover" }, { "incognito", "private" }, { "delete", "clear" }, { "upgrade", "update" }, { "version", "update" },
    { "addon", "plugins" }, { "addons", "plugins" }, { "extensions", "plugins" }, { "default", "open folders" }, { "session", "restore" },
    { "hotkey", "shortcut" }, { "dialog", "open and save" }, { "junk", "clean" }, { "cache", "clean" }, { "accent", "color" },
};

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static bool letter(char c) { return (c >= '0' && c <= '9') || (low(c) >= 'a' && low(c) <= 'z') || (unsigned char)c >= 0x80; }

/* 2: at the start of a word, 1: inside a word, 0: not there. word is in lower case. */
static int where(const char *text, const char *word) {
    int found = 0;
    for (const char *p = text; p && *p; p++) {
        size_t i = 0;
        while (word[i] && low(p[i]) == word[i]) i++;
        if (word[i]) continue;
        if (p == text || !letter(p[-1])) return 2;
        found = 1;
    }
    return found;
}

static int word_score(const char *word, const char *title, const char *help, const char *group, const char *page) {
    bool longer = strlen(word) > 2;                                /* one or two letters are inside nearly each word */
    int t = where(title, word), best = t == 2 ? 100 : t && longer ? 60 : 0;
    for (size_t i = 0; best < 50 && i < sizeof same / sizeof *same; i++)
        if (!strcmp(same[i].typed, word) && (where(title, same[i].has) == 2 || where(group, same[i].has) == 2)) best = 50;
    if (best < 30 && (where(group, word) == 2 || where(page, word) == 2)) best = 30;
    if (best < 20 && where(help, word) == 2) best = 20;
    return best;
}

int setfind_score(const char *query, const char *title, const char *help, const char *group, const char *page) {
    int sum = 0;
    const char *p = query;
    while (*p) {
        char word[WORD_MAX];
        size_t n = 0;
        while (*p == ' ') p++;
        for (; *p && *p != ' '; p++) if (n < WORD_MAX - 1) word[n++] = low(*p);
        word[n] = 0;
        if (!n) break;
        int s = word_score(word, title, help, group, page);
        if (!s) return 0;
        sum += s;
    }
    if (!sum) return 0;
    size_t i = 0;                                                  /* the title starts with all that was typed */
    while (*query == ' ') query++;
    while (title && query[i] && low(query[i]) == low(title[i])) i++;
    return sum + (query[i] ? 0 : 40);
}
