/* ui_disks_health.c: the page Health of the Disks view: the state of one disk, its values, a graph of each value over time and the
 * estimate of its life (docs/plans/m24-disk-suite.md, group B). The page reads the disk when it shows a new one: first without rights, because
 * some disks answer that way. While it shows, it reads again each minute. */
#include "ui_disks_int.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "ui_storage_draw.h"
#include "util.h"
#include "plat/plat_ui.h"

#define alpha(...) dk_alpha(__VA_ARGS__)
#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)
#define label(...) dk_label(__VA_ARGS__)
#define chip(...) dk_chip(__VA_ARGS__)

typedef enum Value { V_TEMP = 0, V_WEAR, V_WRITTEN, V_BAD, V_CABLE, VALUES } Value;
static const char *const value_name[VALUES] = { "Temperature", "Life used", "Written", "Bad sectors", "Cable errors" };

static struct {
    char id[DISK_KEY_CAP];     /* the disk of the page: its key, or its path */
    DiskInfo *disk;
    DiskRead *read;
    bool admin, answered, denied;
    char error[300];
    DiskDoc facts;
    DiskHealthPoint now;
    DiskHist *hist;
    DiskHealthPoint *p;        /* the saved points, and the new ones of this page at the end */
    int n;
    Value value;
    double next;
    SgCanvas canvas;
    float hover;               /* where the mouse is in the graph, or below 0 */
} H;

void dk_health_free(void) {
    disk_read_free(H.read);
    disks_hist_free(H.hist);
    disk_info_free(H.disk);
    doc_clear(&H.facts);
    dk_doc_forget();
    free(H.p);
    sg_free(&H.canvas);
    Value v = H.value;
    memset(&H, 0, sizeof H);
    H.value = v;
}

static void point_add(const DiskHealthPoint *p) {
    DiskHealthPoint *v = realloc(H.p, (size_t)(H.n + 1) * sizeof *v);
    if (!v) return;
    H.p = v;
    H.p[H.n] = *p;
    if (!H.p[H.n].time) H.p[H.n].time = db_now();
    H.n++;
}

static void health_read(bool admin) {
    disk_read_free(H.read);
    H.admin = admin;
    H.denied = false;
    H.error[0] = 0;
    H.next = bare_time() + 60;
    H.read = dk_read("smart", H.disk, NULL, NULL, admin);
}

static void show(const DiskInfo *d) {
    char id[DISK_KEY_CAP], key[DISK_KEY_CAP];
    bool known = disk_key(d, key, sizeof key);
    snprintf(id, sizeof id, "%s", known ? key : d->path);
    if (H.disk && !strcmp(H.id, id)) return;
    dk_health_free();
    H.disk = disk_info_copy(d);
    if (!H.disk) return;
    snprintf(H.id, sizeof H.id, "%s", id);
    H.hover = -1;
    doc_health(&H.facts, &d->health);
    H.now = (DiskHealthPoint){ .level = d->health.level, .celsius = -1, .wear_percent = -1, .life_left_percent = -1, .hours = -1, .starts = -1, .bad_sectors = -1, .media_errors = -1,
                               .cable_errors = -1, .unsafe_stops = -1, .bytes_written = -1, .bytes_read = -1 };
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) { H.p = disks_sample_points(&H.n); health_read(false); return; }
#endif
    if (known) H.hist = disks_hist_ask(key, app_wake);
    if (!d->error && disks_can_read(dk_rights())) health_read(dk_rights());
}

void dk_health_frame(bool shown) {
    if (!shown) { if (H.disk) dk_health_free(); return; }
    const DiskInfo *d = dk_disk();
    if (!d) return;
    show(d);
    if (!H.disk) return;
    const DiskHistData *h = H.hist ? disks_hist_take(H.hist) : NULL;
    if (h) {   /* the saved points come before the new ones */
        DiskHealthPoint *v = malloc((size_t)(h->n_health + H.n + 1) * sizeof *v);
        if (v) {
            if (h->n_health) memcpy(v, h->health, (size_t)h->n_health * sizeof *v);
            if (H.n) memcpy(v + h->n_health, H.p, (size_t)H.n * sizeof *v);
            free(H.p);
            H.p = v;
            H.n += h->n_health;
        }
        disks_hist_free(H.hist);
        H.hist = NULL;
    }
    if (!H.read) {
        if (H.answered && !dk_sample()) { if (bare_time() > H.next) health_read(H.admin); else bare_wake_in((float)(H.next - bare_time()) + 0.05f); }
        return;
    }
    if (dk_sample()) bare_wake_in(0.05f);
    DiskReadInfo i;
    JsonNode *o;
    while ((o = disk_read_row(H.read)) != NULL) json_free(o);
    disk_read_info(H.read, &i);
    if (i.state < DISK_READ_DONE) return;
    if (i.state == DISK_READ_DONE) {
        DiskHealthPoint p;
        const JsonNode *r = disk_read_result(H.read);
        if (disk_point_of(r, &p)) {
            H.now = p;
            point_add(&p);
            if (!dk_sample()) dk_watch_health(H.disk, &p);
        }
        doc_clear(&H.facts);
        doc_answer_end(&H.facts, "smart", H.disk, r);
        dk_doc_forget();
        H.answered = true;
    } else if (i.state == DISK_READ_FAILED) {
        if (!H.admin && !strcmp(i.code, "denied")) {
            if (dk_rights()) { health_read(true); return; }
            H.denied = true;
        } else snprintf(H.error, sizeof H.error, "%s", !strcmp(i.code, "unsupported") ? H.disk->bus == DISK_BUS_USB ? "This disk or its USB adapter doesn't give its health data." : "This disk doesn't give its health data."
                                                       : dk_fail_text(i.code, H.disk));
        H.answered = false;
    }
    disk_read_free(H.read);
    H.read = NULL;
}

/* ---- the graph ------------------------------------------------------------------------------------------------------------- */

static double value_of(const DiskHealthPoint *p, Value v) {   /* below 0: not known */
    switch (v) {
    case V_TEMP: return p->celsius;
    case V_WEAR: return p->wear_percent >= 0 ? p->wear_percent : p->life_left_percent >= 0 ? 100 - p->life_left_percent : -1;
    case V_WRITTEN: return (double)p->bytes_written;
    case V_BAD: return (double)p->bad_sectors;
    case V_CABLE: return (double)p->cable_errors;
    default: return -1;
    }
}
static void value_text(char *out, size_t cap, double x, Value v) {
    if (v == V_TEMP) snprintf(out, cap, "%.0f \xC2\xB0" "C", x);
    else if (v == V_WEAR) snprintf(out, cap, "%.0f%%", x);
    else if (v == V_WRITTEN) disk_size_text((uint64_t)x, out, (int)cap);
    else snprintf(out, cap, "%.0f", x);
}
static void date_text(char *out, int cap, int64_t ms) { fmt_time(out, cap, ((uint64_t)ms + 11644473600000ull) * 10000ull); }

static const char *value_chip(int k, char *b, size_t cap) {   /* only the values that this disk gives */
    (void)b, (void)cap;
    if ((int)H.value == k) return value_name[k];
    for (int i = 0; i < H.n; i++) if (value_of(&H.p[i], (Value)k) >= 0) return value_name[k];
    return NULL;
}

static void graph(float w, float h) {
    Value v = H.value;
    double lo = 1e300, hi = -1, last = -1;
    int n = 0, first = -1, end = 0;
    char a[48], b[96], t[220];
    for (int i = 0; i < H.n; i++) {
        double x = value_of(&H.p[i], v);
        if (x < 0) continue;
        if (first < 0) first = i;
        end = i;
        last = x;
        if (x < lo) lo = x;
        if (x > hi) hi = x;
        n++;
    }
    int hit = dk_chips("dh_v", "Graph", w, VALUES, value_chip, (int)H.value);
    if (hit >= 0) H.value = (Value)hit;
    if (n < 2) {
        bare_column(.width = BARE_GROW, .height = h, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 6, .radius = L.liquid ? 14.0f : 5.0f, .color = L.field) {
            if (n) { value_text(a, sizeof a, last, v); text(a, 22, L.text, true); }
            text(n ? "The graph starts with the next reading." : "No values yet.", 12.5f, L.muted, false);
        }
        return;
    }
    double base = v == V_TEMP ? lo - 5 > 0 ? lo - 5 : 0 : v == V_WRITTEN ? lo : 0, top = hi + (hi - base) * 0.12;
    if (v == V_WEAR && top < 10) top = 10;
    if (top <= base) top = base + 1;
    int64_t t0 = H.p[first].time, t1 = H.p[end].time;
    if (t1 <= t0) t1 = t0 + 1;
    value_text(a, sizeof a, hi, v);
    value_text(b, sizeof b, lo, v);
    snprintf(t, sizeof t, "%s: from %s to %s", value_name[v], b, a);
    bare_stack(.id = BARE_ID("dh_graph"), .width = BARE_GROW, .height = h, .radius = L.liquid ? 14.0f : 5.0f, .color = L.field, .a11y = { .role = BARE_ROLE_IMAGE, .label = t }) {
        BareState s = bare_this();
        if (s.rect.w < 80) continue;
        w = s.rect.w;
        float bottom = h - 24;
        BareColor c = v == V_TEMP && hi >= 70 ? L.warn : ((v == V_BAD && H.now.level != DISK_HEALTH_GOOD) || v == V_CABLE) && hi > 0 ? L.danger : L.accent;
        sg_begin(&H.canvas, w, h, bottom);
        float px = 0, py = 0, near = 1e9f, nx = 0, ny = 0;
        int at = -1, some = 0;
        float mx = s.hovered ? bare_mouse().x - s.rect.x : -1;
        for (int i = first; i <= end; i++) {
            double x = value_of(&H.p[i], v);
            if (x < 0) continue;
            float gx = 8 + (float)((double)(H.p[i].time - t0) / (double)(t1 - t0)) * (w - 16), gy = bottom - (float)((x - base) / (top - base)) * (bottom - 14);
            if (some++) { sg_area(&H.canvas, px, py, gx, gy, bottom, bottom, c, 0.04f, 0.32f); sg_line(&H.canvas, px, py, gx, gy, 2, c, 1, 0, 0); }
            px = gx;
            py = gy;
            if (mx >= 0 && fabsf(gx - mx) < near) { near = fabsf(gx - mx); at = i; nx = gx; ny = gy; }
        }
        sg_line(&H.canvas, 8, bottom + 0.5f, w - 8, bottom + 0.5f, 1, L.muted, 0.35f, 0, 0);
        sg_dot(&H.canvas, at >= 0 ? nx : px, at >= 0 ? ny : py, 4.5f, L.text, 1);
        sg_dot(&H.canvas, at >= 0 ? nx : px, at >= 0 ? ny : py, 3, c, 1);
        sg_end(&H.canvas, BARE_ID("dh_canvas"), 0, 0, 1);
        bare_row(.position = BARE_ABSOLUTE, .x = 12, .y = 8) text(a, 12, L.muted, false);
        date_text(b, sizeof b, H.p[first].time);
        bare_row(.position = BARE_ABSOLUTE, .x = 10, .y = h - 20, .width = w - 20) { text(b, 11.5f, L.muted, false); bare_box(.width = BARE_GROW); date_text(b, sizeof b, H.p[end].time); text(b, 11.5f, L.muted, false); }
        if (at >= 0) {
            value_text(a, sizeof a, value_of(&H.p[at], v), v);
            date_text(b, sizeof b, H.p[at].time);
            snprintf(t, sizeof t, "%s" DOT "%s", a, b);
            bare_row(.position = BARE_ABSOLUTE, .x = nx > w - 220 ? nx - 210 : nx + 12, .y = ny > 44 ? ny - 38 : ny + 12, .pad = { 5, 10, 5, 10 }, .radius = L.liquid ? 9.0f : 4.0f, .color = L.bar,
                     .border = 1, .border_color = L.edge, .shadow = L.float_shadow) text(t, 12, L.text, false);
        }
    }
}

/* ---- the life of an SSD ------------------------------------------------------------------------------------------------------ */

static void span_text(char *out, size_t cap, double days) {
    if (days < 45) snprintf(out, cap, "%.0f days", days);
    else if (days < 700) snprintf(out, cap, "%.0f months", days / 30.4);
    else snprintf(out, cap, "%.0f years", days / 365.25);
}
static bool life_text(char *out, size_t cap) {
    DiskLife l;
    if (!disk_life(H.p, H.n, &l)) return false;
    if (l.from_history) {
        char a[40], b[40];
        span_text(a, sizeof a, l.days_low);
        span_text(b, sizeof b, l.days_high);
        if (l.over) snprintf(out, cap, "At the rate of the last months, the flash memory lasts more than %s.", a);
        else if (!strcmp(a, b)) snprintf(out, cap, "At the rate of the last months, the flash memory lasts about %s.", a);
        else snprintf(out, cap, "At the rate of the last months, the flash memory lasts from %s to %s.", a, b);
    } else {   /* time with the power on */
        int lo = l.days_low * 24, hi = l.days_high * 24;
        for (int r = 10; r <= 1000; r *= 10) if (lo > r * 20) { lo -= lo % r; hi -= hi % r; }
        if (l.over) snprintf(out, cap, "At the average rate since it was new, the flash memory lasts more than %d hours of use.", lo);
        else snprintf(out, cap, "At the average rate since it was new, the flash memory lasts from %d to %d more hours of use.", lo, hi);
    }
    return true;
}

/* ---- the page ------------------------------------------------------------------------------------------------------------------ */

static void go(int cmd) { ui_cmd(cmd, active_tab()); }

static void left_column(float w) {
    static DiskDoc f;          /* without its first line: the card has it */
    f = H.facts;
    if (f.n) { f.line++; f.n--; }
    bare_column(.id = BARE_ID("dh_facts"), .width = w) dk_doc(&f, "dh_row", w, 0, 0);
    if (H.denied) {
        bare_column(.width = w, .gap = 8, .pad = { 6, 0, 0, 0 }) {
            para("This disk gives its values only with administrator rights.", L.text);
            para(T_ASK_RIGHTS, L.muted);
            if (ui_button(BARE_ID("dh_more"), IC_SHIELD, "Read values", !H.read, true).clicked) health_read(true);
        }
    } else if (H.error[0]) bare_row(.width = w, .pad = { 6, 0, 0, 0 }) para(H.error, L.muted);
    else if (H.read && !H.answered) label("Reading" ELL);
}

void dk_health_page(float w) {
    const DiskInfo *d = H.disk;
    float side = L.liquid ? 14.0f : 12.0f, room = w - 2 * side - 14;
    char title[200], life[300];
    bare_column(.id = BARE_ID("dh_page"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 6, side, 14, side }, .gap = 12) {
        dk_picker(false, room);
        if (!d) continue;
        DiskLevel level = H.now.level != DISK_HEALTH_NONE ? H.now.level : d->health.level;
        BareColor c = dk_level_color(level);
        disk_title(d, title, sizeof title);
        bare_row(.width = BARE_GROW, .pad = { 13, 16, 13, 16 }, .gap = 13, .align = BARE_CENTER, .radius = L.liquid ? 16.0f : 5.0f, .color = alpha(c, L.dark ? 34 : 28), .border = app.high_contrast ? 1.0f : 0,
                 .border_color = c, .a11y = { .role = BARE_ROLE_GROUP, .label = title, .value = disk_level_name(level) }) {
            ui_icon(level == DISK_HEALTH_GOOD ? IC_CHECK : level == DISK_HEALTH_NONE ? IC_INFO : IC_WARN, 19, c);
            bare_column(.width = BARE_GROW, .gap = 3, .clip = true) {
                text(disk_level_name(level), 16, L.text, true);
                text(title, 12.5f, L.muted, false);
                const char *why = H.facts.n && H.facts.line[0].n > 1 ? strstr(H.facts.line[0].cell[1], ". ") : NULL;
                if (why && why[2]) para(why + 2, L.text);
                if (level >= DISK_HEALTH_WATCH) para("Copy the files that you want to keep to another disk.", L.text);
            }
            if (H.now.celsius >= 0) { char t[32]; snprintf(t, sizeof t, "%d \xC2\xB0" "C", H.now.celsius); text(t, 22, H.now.celsius >= 70 ? L.warn : L.text, true); }
        }
        bool two = room > 700;
        float lw = two ? room * 0.42f : room;
        if (two) bare_row(.width = BARE_GROW, .gap = 22) {
            bare_column(.width = lw) left_column(lw);
            bare_column(.width = room - lw - 22, .gap = 10) { graph(room - lw - 22, 230); if (life_text(life, sizeof life)) para(life, L.muted); }
        } else { left_column(lw); graph(room, 190); if (life_text(life, sizeof life)) para(life, L.muted); }
        static const struct { int cmd; uint32_t glyph; const char *name; } b[] = {
            { UC_DISKS_VALUES, 0xEB51, "All values" }, { UC_DISKS_SELFTEST, 0xE9D9, "Self-test" }, { UC_DISKS_SCAN, 0xE9D9, "Surface scan" }, { UC_DISKS_SPEED, 0xEC4A, "Speed test" }, { UC_DISKS_EVENTS, IC_HISTORY, "System events" } };
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .clip = true) {
            for (int i = 0; i < countof(b); i++) {
                if (d->error && b[i].cmd != UC_DISKS_EVENTS) continue;
                if (ui_button(BARE_IDI("dh_go", (uint32_t)i), b[i].glyph, b[i].name, true, false).clicked) go(b[i].cmd);
            }
            if (H.answered && ui_button(BARE_ID("dh_save"), 0xE74E, "Save report" ELL, true, false).clicked) {
                DiskDoc r = { 0 };
                char name[260];
                doc_head(&r, "Health");
                doc_add(&r, &H.facts);
                if (life_text(life, sizeof life)) doc_note(&r, DOC_PLAIN, "%s", life);
                doc_head(&r, "Disk");
                doc_disk(&r, d);
                if (H.n) {
                    doc_head(&r, "History");
                    doc_cols(&r, 6, "Time", "Temperature", "Life used", "Written", "Bad sectors", "Cable errors");
                    for (int i = 0; i < H.n; i++) {
                        char when[96], v[VALUES][48];
                        date_text(when, sizeof when, H.p[i].time);
                        for (int k = 0; k < VALUES; k++) { double x = value_of(&H.p[i], (Value)k); if (x >= 0) value_text(v[k], sizeof v[k], x, (Value)k); else v[k][0] = 0; }
                        doc_row(&r, DOC_PLAIN, 6, when, v[0], v[1], v[2], v[3], v[4]);
                    }
                }
                snprintf(name, sizeof name, "Health of %s", title);
                dk_save_doc(&r, name, DOC_HTML);
                doc_clear(&r);
            }
        }
    }
}
