/* viewrule.c: the view that fits the items of a folder. */
#include "viewrule.h"

#include <string.h>

static const char *const pictures[] = {
    "jpg", "jpeg", "jpe", "jfif", "png", "gif", "webp", "bmp", "heic", "heif", "avif", "tif", "tiff", "jxr", "jxl", "psd",
    "dng", "cr2", "cr3", "crw", "nef", "nrw", "arw", "sr2", "orf", "rw2", "raf", "pef", "srw", "3fr", "iiq", "x3f", "rwl",
    "mp4", "m4v", "mkv", "webm", "avi", "mov", "wmv", "mpg", "mpeg", "m2ts", "mts", "flv", "3gp", "ogv", "vob", 0 };
static const char *const songs[] = {
    "mp3", "m4a", "aac", "flac", "wav", "ogg", "oga", "opus", "wma", "aif", "aiff", "alac", "ape", "wv", 0 };
/* Files that go with pictures, films and albums. */
static const char *const beside[] = {
    "xmp", "aae", "thm", "srt", "vtt", "sub", "idx", "ass", "ssa", "sup", "lrc", "cue", "m3u", "m3u8", "log", "nfo", "sfv", "md5", 0 };

static bool same(const char *a, const char *b) {
    for (; *a && *b; a++, b++) if ((*a >= 'A' && *a <= 'Z' ? *a + 32 : *a) != *b) return false;
    return *a == *b;
}

static bool in(const char *const *list, const char *ext) {
    for (; *list; list++) if (same(ext, *list)) return true;
    return false;
}

void viewrule_add(ViewCount *c, const char *name, const char *ext, uint64_t size, bool folder, bool hidden) {
    if (hidden || name[0] == '.') return;
    if (folder) { c->others++; return; }
    if (in(beside, ext) || same(name, "thumbs.db") || same(name, "desktop.ini")) return;
    /* .ts is a video of a TV recorder, or a TypeScript file. The size tells. */
    if (in(pictures, ext) || (same(ext, "ts") && size >= 2u << 20)) c->pictures++;
    else if (in(songs, ext)) c->songs++;
    else c->others++;
}

ViewFit viewrule_fit(const ViewCount *c) {
    int64_t all = (int64_t)c->pictures + c->songs + c->others;
    /* One cover.jpg next to its songs is a part of the album, and not a picture. */
    if (c->songs >= FIT_AT_LEAST && c->songs * (int64_t)100 >= all * FIT_PERCENT) return FIT_SONGS;
    if (c->pictures >= FIT_AT_LEAST && c->pictures * (int64_t)100 >= all * FIT_PERCENT) return FIT_PICTURES;
    return FIT_NONE;
}

/* A list that is not complete: 24 items after 120 ms, or any items after 400 ms (a slow drive). */
enum { ENOUGH = 24, SOON = 120, LATE = 400 };

bool viewrule_ready(bool complete, int items, uint32_t ms) {
    return complete || (items >= ENOUGH && ms >= SOON) || (items > 0 && ms >= LATE);
}

uint32_t viewrule_wait(int items, uint32_t ms) {
    uint32_t until = items >= ENOUGH || ms < SOON ? SOON : LATE;
    return ms < until ? until - ms : 50;
}
