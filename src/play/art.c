/* art.c: see art.h. The order for a song: the cover that the user chose, the one in the file, one next to it, one from the internet
 * (covers.c), and at last one that is drawn from the names (covergen.c). */
#include "art.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "artjob.h"
#include "covergen_ui.h"
#include "covers.h"
#include "kit.h"
#include "queue.h"
#include "store.h"
#include "ui.h"
#include "vis.h"
#include "../plat/plat_paths.h"
#include "../plat/plat_text.h"

#define SLOTS 4096
#define PATH 2048

/* Songs whose file has no picture. Bare tries a failed picture again each 5 seconds; then the row would show the sign for a moment. */
static uint64_t no_art[SLOTS], asked[SLOTS];
/* art_find_all: the ids of the songs at the start, so a sort or a shuffle of the queue skips none. */
static struct { bool on; int at, total; int64_t *ids; } F;

static uint64_t key_of(const PlistItem *it) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (const unsigned char *c = (const unsigned char *)it->path; *c; c++) h = (h ^ *c) * 0x100000001B3ull;
    h = (h ^ it->size) * 0x100000001B3ull;
    h = (h ^ it->written) * 0x100000001B3ull;
    return h ? h : 1;
}

static bool wide(const PlistItem *it, wchar_t *out) { return plat_utf8_to_utf16(it->path, -1, out, PATH) > 0; }

static BareImage look(const PlistItem *it, int px, ArtKind *kind, bool front) {
    *kind = ART_LOADING;
    if (!it->read) return 0;
    bool song = it->kind == PLIST_SONG, stream = strstr(it->path, "://") != NULL || !it->size;
    uint64_t key = key_of(it);
    BarePictureOptions inside = { .width = px, .height = song ? px : 0, .still = true, .poster = true };
    if (!song) {
        BareImage img = stream ? 0 : bare_picture_(it->path, inside);
        *kind = img ? ART_FILE : stream || bare_picture_failed(it->path, inside) ? ART_NONE : ART_LOADING;
        return img;
    }
    wchar_t path[PATH], cover[PATH];
    char cover8[PATH * 3];
    bool have = !stream && wide(it, path) && covers_cached(path, it->size, it->written, cover, PATH) && plat_utf16_to_utf8(cover, -1, cover8, sizeof cover8) > 0;
    BarePictureOptions file = { .width = px, .height = px, .still = true };
    if (have && covers_is_own(cover)) { *kind = ART_OWN; return bare_picture_(cover8, file); }
    if (!stream && no_art[key % SLOTS] != key) {
        BareImage img = bare_picture_(it->path, inside);
        if (img) { *kind = ART_FILE; return img; }
        if (!bare_picture_failed(it->path, inside)) return 0;
        no_art[key % SLOTS] = key;
    }
    if (have) {
        BareImage img = bare_picture_(cover8, file);
        static const ArtKind of[] = { [COVERS_FROM_DATABASE] = ART_ONLINE, [COVERS_FROM_YOUTUBE] = ART_YOUTUBE, [COVERS_FROM_VIDEO] = ART_VIDEO };
        *kind = img ? wcsstr(cover, L"k-") && covers_is_cache(cover) ? of[covers_source(cover)] : ART_BESIDE : ART_LOADING;
        if (img || !bare_picture_failed(cover8, file)) return img;
    }
    *kind = ART_GENERATED;
    if (!stream && asked[key % SLOTS] != key && covers_enabled() && !store_is_private()) {
        asked[key % SLOTS] = key;
        artjob_add(it, front);
    }
    char title[300];
    queue_title(it, title, sizeof title);
    return covergen_image(it->artist, it->album, title, px);
}

BareImage art_of(const PlistItem *it, int px, ArtKind *kind) { return look(it, px, kind, true); }

ArtKind art_box(const PlistItem *it, float w, float h, float radius) {
    ArtKind kind;
    BareImage img = art_of(it, (int)((w > h ? w : h) * bare_pixel_scale() + 0.5f), &kind);
    bare_row(.width = w, .height = h, .radius = radius, .color = BARE_RGBA(255, 255, 255, 18), .image = img, .image_fit = BARE_FIT_COVER,
             .align = BARE_CENTER, .justify = BARE_CENTER, .passthrough = true, .clip = true) {
        if (!img) kit_icon(it->kind == PLIST_SONG ? IC_AUDIO : IC_VIDEO, h * 0.36f, FAINT);
    }
    return kind;
}

const char *art_label(ArtKind kind) {
    return kind == ART_GENERATED ? "Generated cover" : kind == ART_YOUTUBE ? "From YouTube" : kind == ART_VIDEO ? "From the video" : "";
}

/* ---- all songs ---- */

void art_find_all(void) {
    memset(asked, 0, sizeof asked);
    artjob_reset();
    free(F.ids);
    F.ids = Q.l.n > 0 ? malloc(sizeof *F.ids * (size_t)Q.l.n) : NULL;
    F.total = F.ids ? Q.l.n : 0;
    for (int i = 0; i < F.total; i++) F.ids[i] = Q.l.v[i].id;
    F.on = true;
    F.at = 0;
    bare_wake();
}

bool art_finding(int *done, int *total) {
    int left = artjob_left();
    *total = F.total;
    *done = F.at - left < 0 ? 0 : F.at - left;
    return F.on;
}

/* The songs that wait are asked for again when a row shows them. */
static void cancel(void) {
    artjob_cancel();
    memset(asked, 0, sizeof asked);
}

void art_stop_finding(void) { F.on = false; cancel(); }

void art_frame(void) {
    if (artjob_news()) bare_wake();
    if (artjob_left() && !covers_enabled()) cancel();   /* the user turned the search off */
    if (!F.on) return;
    for (int k = 0; k < 4 && F.at < F.total && artjob_left() < 40; k++) {   /* the first look tells which songs have a picture */
        ArtKind kind;
        int i = queue_find(F.ids[F.at]);
        const PlistItem *it = i >= 0 ? &Q.l.v[i] : NULL;   /* NULL: it left the queue */
        if (it && it->kind == PLIST_SONG) look(it, 64, &kind, false);
        else kind = ART_NONE;
        if (kind == ART_LOADING) { bare_wake_in(0.1f); break; }
        F.at++;
    }
    if (F.at < F.total || artjob_left()) { bare_wake_in(0.25f); return; }
    F.on = false;
    char text[96], count[48];
    kit_count(count, sizeof count, artjob_found(), "cover", "covers");
    snprintf(text, sizeof text, artjob_found() ? "Found %s." : "No new covers were found.", count);
    kit_say(text);
}

/* ---- one song ---- */

static void again(const PlistItem *it) {
    uint64_t key = key_of(it);
    no_art[key % SLOTS] = 0;
    vis_cover_changed(it->path);
    bare_wake();
}

void art_choose(const PlistItem *it, const char *picture) {
    wchar_t path[PATH], w[PATH];
    int r = wide(it, path) && plat_utf8_to_utf16(picture, -1, w, PATH) > 0 ? covers_set_own(path, w) : -1;
    kit_say(r > 0 ? "Cover changed. The song file stays the same." : r == 0 ? "This file isn't a picture." : "Couldn't save the cover.");
    if (r > 0) again(it);
}

void art_wrong(const PlistItem *it) {
    wchar_t path[PATH];
    if (!wide(it, path)) return;
    covers_reject(path, it->size, it->written);
    again(it);
    kit_say("Cover removed. The player won't look for this one again.");
}

void art_remove_own(const PlistItem *it) {
    wchar_t path[PATH];
    if (wide(it, path) && covers_remove_own(path)) again(it);
}
