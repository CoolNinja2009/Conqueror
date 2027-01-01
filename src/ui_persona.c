/* ui_persona.c: the "What you are" item of the status line and its sheet (see ui_persona.h).
 *
 * The first scan starts only when the user asks for it in the sheet: the scan reads the names of all files of the
 * user, so the user must know of it. After that, a scan that is older than a week starts again by itself, with
 * background priority. The profile of the last scan is kept in the setting "persona.raw" (counts only, no file
 * names), so the title is there at once after a start, and a change of the rude-titles setting needs no new scan. */
#include "app.h"
#include "ui_persona.h"
#include "persona.h"
#include "persona_scan.h"
#include "db.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAW_CAP (256 * 1024)
#define WEEK_MS (7ll * 24 * 3600 * 1000)
#define TOP 6                      /* the titles in the sheet */

static struct {
    PersonaRaw *raw;               /* the profile of the last finished scan, NULL when none */
    float *shares;                 /* its share for each title */
    float *applies;                /* 0..1 for each title: it applies to the user (0.5 and more), also with a small share */
    int *order;                    /* the titles, largest share first */
    int64_t scanned_at;            /* Unix ms */
    PersonaScan *scan;             /* a scan that runs now */
    bool asked;                    /* the user started the scan that runs (false: the weekly scan) */
    bool open, all;                /* the sheet; its list of all titles */
    int pick;                      /* the title whose reasons the sheet shows; -1: the first title */
    bool weekly_tried;             /* one weekly scan in each run */
    bool outdated;                 /* there is a saved profile, but from an older version of the tables: scan again */
} P;

bool ui_persona_on(void) { return db_get_bool("persona.on", true); }
void ui_persona_set_on(bool on) { db_set_bool("persona.on", on); }
bool ui_persona_rude(void) { return db_get_bool("persona.rude", true); }
bool ui_persona_open(void) { return P.open; }

static int cmp_share(const void *a, const void *b) {
    float d = P.shares[*(const int *)b] - P.shares[*(const int *)a];
    return d > 0 ? 1 : d < 0 ? -1 : *(const int *)a - *(const int *)b;
}

static void classify(void) {
    if (!P.raw) return;
    int n = persona_titles();
    if (!P.shares) P.shares = calloc((size_t)n, sizeof *P.shares);
    if (!P.order) P.order = calloc((size_t)n, sizeof *P.order);
    if (!P.applies) P.applies = calloc((size_t)n, sizeof *P.applies);
    if (!P.shares || !P.order || !P.applies) return;
    persona_classify_all(P.raw, P.shares, P.applies, ui_persona_rude());
    for (int t = 0; t < n; t++) P.order[t] = t;
    qsort(P.order, (size_t)n, sizeof *P.order, cmp_share);
    P.pick = -1;
}

static bool have(void) { return P.raw && P.shares && P.order && P.applies; }

int ui_persona_title(void) { return have() && P.shares[P.order[0]] > 0.05f ? P.order[0] : -1; }

void ui_persona_set_rude(bool on) {
    db_set_bool("persona.rude", on);
    classify();
}

/* Puts a saved profile in place. False when the text is not a profile of these tables. */
static bool take(const char *text) {
    PersonaRaw *r = persona_raw_new();
    if (!r || !persona_raw_load(r, text)) {
        persona_raw_free(r);
        return false;
    }
    persona_raw_free(P.raw);
    P.raw = r;
    classify();
    return true;
}

void ui_persona_init(void) {
    char *text = malloc(RAW_CAP);
    if (text && db_get_text("persona.raw", text, RAW_CAP) && text[0]) {
        if (take(text)) P.scanned_at = db_get_int("persona.scanned_at", 0);
        else P.outdated = true;    /* the user asked for a scan before, so the next one starts by itself */
    }
    free(text);
}

static void start(bool asked) {
    if (P.scan) return;
    P.scan = persona_scan_start(&(PersonaScanOpts){ .quiet = !asked, .wake = app_wake });
    P.asked = asked;
    if (!P.scan && asked) app_toast("Couldn't start the scan");
}

static void stop(void) {
    persona_scan_free(P.scan);   /* cancels the scan and waits for its thread */
    P.scan = NULL;
}

/* Once a frame while the item or the sheet is shown: takes the result of a scan, and starts the weekly scan. */
static void tick(void) {
    if (P.scan) {
        PersonaScanState st = persona_scan_state(P.scan, NULL, NULL);
        if (st == PERSONA_SCAN_RUNNING) return;
        const PersonaRaw *raw = persona_scan_raw(P.scan);
        char *text = raw ? persona_raw_save(raw) : NULL;
        if (text && take(text)) {
            P.scanned_at = db_now();
            db_set_text("persona.raw", text);
            db_set_int("persona.scanned_at", P.scanned_at);
        } else if (P.asked && st != PERSONA_SCAN_CANCELLED) app_toast("The scan failed");
        free(text);
        stop();
        return;
    }
    /* the weekly scan: only after a first scan that the user started, and not in the first seconds of a start */
    if (!P.weekly_tried && ui_persona_on() && bare_time() > 20 && (have() ? db_now() - P.scanned_at > WEEK_MS : P.outdated)) {
        P.weekly_tried = true;     /* scanned_at stays: the sheet shows the age of the result */
        start(false);
    }
}

void ui_persona_quit(void) {
    stop();
    persona_raw_free(P.raw);
    free(P.shares);
    free(P.applies);
    free(P.order);
    memset(&P, 0, sizeof P);
}

bool ui_persona_show(bool scan) {
    P.open = true;
    P.all = false;
    P.pick = -1;
    if (scan) start(true);
    return true;
}

/* ---- the item ---------------------------------------------------------------------------------------------------- */

void ui_persona_chip(void) {
    if (!ui_persona_on()) return;
    tick();
    char label[96], name[160];
    bool busy = P.scan && !have();
    if (have()) {
        int t = P.order[0];
        snprintf(label, sizeof label, "%s %d%%", persona_title_name(t), (int)(P.shares[t] * 100 + 0.5f));
        snprintf(name, sizeof name, "What you are: %s", label);
    } else {
        snprintf(label, sizeof label, "%s", busy ? "Reading your files\xE2\x80\xA6" : "What are you?");
        snprintf(name, sizeof name, "What you are");
    }
    bare_row(.id = BARE_ID("persona_chip"), .height = 20, .pad = { 0, 9, 0, 7 }, .gap = 6, .radius = 10, .align = BARE_CENTER,
             .a11y = { .role = BARE_ROLE_BUTTON, .label = name, .help = "Opens the What you are sheet." },
             .color = L.sheet ? BARE_CLEAR : L.accent_soft, .hover = { .color = L.hover }, .press = { .scale = 0.96f }, .animate = L.fast) {
        if (bare_this().clicked) ui_persona_show(false);
        ui_icon(IC_PERSON, 11, L.accent);
        bare_text(label, .font = app.font, .size = 12, .color = have() ? L.text : L.muted, .nowrap = true);
    }
    if (busy) bare_wake_in(0.5f);
}

/* ---- the sheet --------------------------------------------------------------------------------------------------- */

static void text(const char *s, float size, BareColor c) {
    bare_text(s, .font = app.font, .size = size, .color = c, .shadow = L.text_shadow);
}

static void commas(char *out, int cap, uint64_t v) {
    char raw[32];
    int n = snprintf(raw, sizeof raw, "%llu", (unsigned long long)v), k = 0;
    for (int i = 0; i < n && k + 2 < cap; i++) {
        out[k++] = raw[i];
        if ((n - i - 1) % 3 == 0 && i + 1 < n) out[k++] = ',';
    }
    out[k] = 0;
}

/* What a scan does now. */
static void progress_line(char *out, int cap) {
    uint64_t files = 0;
    PersonaScanPhase phase = PERSONA_PHASE_FILES;
    persona_scan_state(P.scan, &files, &phase);
    char num[32];
    commas(num, sizeof num, files);
    if (phase == PERSONA_PHASE_GIT) snprintf(out, (size_t)cap, "Reading your Git repositories\xE2\x80\xA6  %s files so far", num);
    else if (phase == PERSONA_PHASE_PROGRAMS) snprintf(out, (size_t)cap, "Reading the list of programs\xE2\x80\xA6");
    else snprintf(out, (size_t)cap, "Reading the names of your files\xE2\x80\xA6  %s so far", num);
}

/* One title with its share as a bar. A click shows its reasons. */
static void share_row(int t, bool picked) {
    char pct[16];
    float f = P.shares[t];
    if (f < 0.01f) snprintf(pct, sizeof pct, "<1%%");
    else snprintf(pct, sizeof pct, "%d%%", (int)(f * 100 + 0.5f));
    bare_row(.id = BARE_IDI("persona_row", (uint32_t)t), .width = BARE_GROW, .height = 28, .pad = { 0, 8, 0, 8 }, .gap = 12,
             .align = BARE_CENTER, .radius = L.liquid ? 8.0f : 4.0f, .color = picked ? L.hover : BARE_CLEAR,
             .hover = { .color = L.hover }, .focusable = true,
             .a11y = { .role = BARE_ROLE_BUTTON, .label = persona_title_name(t), .help = pct, .checked = P.applies[t] >= 0.5f },
             .animate = L.fast) {
        BareState s = bare_this();
        if (s.clicked || (s.focused && bare_key_pressed(BARE_KEY_ENTER))) P.pick = t;
        bare_row(.width = 190, .gap = 7, .align = BARE_CENTER) {
            bare_text(persona_title_name(t), .font = app.font, .size = 13, .color = L.text, .nowrap = true);
            if (P.applies[t] >= 0.5f) ui_icon(IC_CHECK, 9, L.accent);   /* this title applies to the user */
        }
        bare_row(.width = BARE_GROW, .height = 6, .radius = 3, .color = L.track) {
            bare_box(.width = BARE_PERCENT(f * 100), .height = 6, .radius = 3, .color = L.accent, .animate = L.ui);
        }
        bare_row(.width = 44, .justify = BARE_END) {
            bare_text(pct, .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
        }
    }
}

/* All titles by category, with the share of each. */
static void all_titles(void) {
    bool rude = ui_persona_rude();
    const char *category = "";
    bare_column(.id = BARE_ID("persona_all"), .width = BARE_GROW, .height = 300, .scroll = BARE_SCROLL_Y, .gap = 2) {
        for (int t = 0; t < persona_titles(); t++) {
            if (!rude && persona_title_rude(t)) continue;
            if (strcmp(category, persona_title_category(t))) {
                category = persona_title_category(t);
                bare_row(.width = BARE_GROW, .pad = { 8, 8, 2, 8 }) {
                    bare_text(category, .font = app.font, .size = 12, .weight = BARE_SEMIBOLD, .color = L.muted, .nowrap = true);
                }
            }
            share_row(t, P.pick == t);
        }
    }
}

static void result_view(void) {
    int first = P.order[0];
    int shown = P.pick >= 0 ? P.pick : first;
    char line[160];
    bare_row(.width = BARE_GROW, .gap = 14, .align = BARE_CENTER) {
        bare_text(persona_title_name(first), .font = app.display, .size = 30, .color = L.text, .letter_spacing = -0.2f,
                  .nowrap = true, .shadow = L.text_shadow);
        snprintf(line, sizeof line, "%d%%", (int)(P.shares[first] * 100 + 0.5f));
        bare_text(line, .font = app.display, .size = 30, .color = L.accent, .nowrap = true);
    }
    text(persona_title_blurb(first), 13, L.muted);   /* always of the first title: it is below its name */
    text("The shares divide 100% between all titles. A check mark shows each title that applies to you.", 12, L.faint);
    if (P.all) all_titles();
    else bare_column(.width = BARE_GROW, .gap = 2) {
        /* the titles with the largest shares, then the titles that apply with a small share (a second hobby) */
        int rows = 0;
        for (int i = 0; i < persona_titles() && rows < TOP + 4; i++) {
            int t = P.order[i];
            bool by_share = i < TOP && (!i || P.shares[t] >= 0.005f);
            if (!by_share && P.applies[t] < 0.5f) continue;
            share_row(t, shown == t);
            rows++;
        }
    }
    /* what the scan found for the title that is picked */
    char lines[8][112];
    int n = persona_evidence(P.raw, shown, lines, 8);
    bool applies = P.applies[shown] >= 0.5f || shown == first;
    bare_column(.width = BARE_GROW, .gap = 3, .padding = 12, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field) {
        if (applies) snprintf(line, sizeof line, "Why %s", persona_title_name(shown));
        else snprintf(line, sizeof line, "%s does not apply to you. The scan found:", persona_title_name(shown));
        bare_text(line, .font = app.font, .size = 12, .weight = BARE_SEMIBOLD, .color = L.muted, .nowrap = true);
        if (shown != first) text(persona_title_blurb(shown), 13, L.muted);
        if (!n) text("The scan found nothing that is typical for this title.", 13, L.muted);
        for (int i = 0; i < n; i++) text(lines[i], 13, L.text);
    }
}

void ui_persona_sheet(void) {
    if (!P.open) return;
    tick();
    if (bare_key_pressed(BARE_KEY_ESCAPE)) {
        P.open = false;
        return;
    }
    char line[200];
    bare_stack(.id = BARE_ID("persona_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "What you are" }, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("persona_sheet"), .width = 620, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1,
                    .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            bare_row(.gap = 10, .align = BARE_CENTER) {
                ui_icon(IC_PERSON, 18, L.accent);
                bare_text("What you are", .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
            }
            if (have()) {
                result_view();
                char files[32];
                const uint64_t nfiles = (uint64_t)P.raw->sc[persona_scalar_find("files")];
                const char *noun = nfiles == 1 ? "file" : "files";
                commas(files, sizeof files, nfiles);
                int64_t days = (db_now() - P.scanned_at) / (24ll * 3600 * 1000);
                if (P.scan) progress_line(line, sizeof line);
                else if (days <= 0) snprintf(line, sizeof line, "From the names of %s %s, scanned today.", files, noun);
                else snprintf(line, sizeof line, "From the names of %s %s, scanned %lld %s ago.", files, noun, (long long)days,
                              days == 1 ? "day" : "days");
                text(line, 12, L.faint);
            } else if (P.scan) {
                progress_line(line, sizeof line);
                text(line, 13, L.text);
                text("You can close this sheet. The status line shows the title when the scan is complete.", 13, L.muted);
                bare_wake_in(0.3f);
            } else {
                text("Conqueror can tell what you are: a programmer, a photographer, a binge watcher or one of 77 others.", 13, L.text);
                text("A scan reads the names, sizes and dates of your files, the names of your programs and when you last used "
                     "them, the list of recent files and the subjects of your Git commits. It does not read the contents of files. The scan and its "
                     "result stay on this computer.", 13, L.muted);
            }
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                if (have() && ui_button(BARE_ID("persona_all_btn"), IC_LIST, P.all ? "Show the first titles" : "Show all titles", true, false).clicked)
                    P.all = !P.all;
                bare_box(.width = BARE_GROW);
                if (P.scan) {
                    if (ui_button(BARE_ID("persona_stop"), IC_CLOSE, "Stop the scan", true, false).clicked) stop();
                } else if (ui_button(BARE_ID("persona_scan"), IC_REFRESH, have() ? "Scan again" : "Start the scan", true, !have()).clicked)
                    start(true);
                if (ui_button(BARE_ID("persona_close"), 0, "Close", true, have()).clicked) P.open = false;
            }
        }
    }
}
