/* ui_git.c: the Git column and the branch in the address bar (see ui_git.h). */
#include "ui_git.h"

#include <stdio.h>
#include <string.h>

void ui_git_tick(void) {
    static bool started;
    if (!started) { started = true; git_init(app_wake); }
    git_tick();
}

static const wchar_t *git_target_dir(const Tab *t, wchar_t *buf, int cap) {
    if (t && t == active_tab() && ui_tools_map_shown() && ui_tools_map_zoomed_dir(buf, cap)) return buf;
    return t ? t->path : NULL;
}

/* The status of a tab's folder (or the zoomed Tree folder), once a frame for each tab. */
static const GitStatus *status_of(const Tab *t, const wchar_t *dir, char *rel, int cap) {
    rel[0] = 0;
    if (!t || t->kind != LOC_DIR || !dir || t->arc || t->remote || tab_searching(t)) return NULL;
    return git_folder(dir, rel, cap);
}

static struct { uint32_t uid, nav; double at; const GitStatus *st; char rel[1024]; uint64_t rev; wchar_t dir[ADDR_MAX]; } last;

static const GitStatus *cached(const Tab *t) {
    wchar_t buf[ADDR_MAX];
    const wchar_t *dir = git_target_dir(t, buf, (int)countof(buf));
    double now = bare_time();
    if (last.uid != t->uid || last.nav != t->nav || last.at != now || last.rev != git_revision() ||
        wcscmp(last.dir, dir ? dir : L"") != 0) {
        last.uid = t->uid;
        last.nav = t->nav;
        last.at = now;
        last.rev = git_revision();
        wcsncpy(last.dir, dir ? dir : L"", countof(last.dir) - 1);
        last.dir[countof(last.dir) - 1] = 0;
        last.st = status_of(t, dir, last.rel, (int)sizeof last.rel);
    }
    return last.st;
}

bool ui_git_column_shown(const Tab *t) { return git_available() && cached(t) != NULL; }

GitState ui_git_of(const Tab *t, const FsEntry *e) {
    const GitStatus *st = cached(t);
    if (!st || !e) return GIT_CLEAN;
    char path[2048];
    if (last.rel[0]) snprintf(path, sizeof path, "%s/%.*s", last.rel, (int)e->name_len, e->name);
    else snprintf(path, sizeof path, "%.*s", (int)e->name_len, e->name);
    return git_state(st, path, fs_is_dir(e));
}

BareColor ui_git_color(GitState s) {
    switch (s) {
    case GIT_CONFLICT: return L.danger;
    case GIT_MODIFIED: case GIT_DELETED: return L.warn;
    case GIT_ADDED: return L.good;
    case GIT_RENAMED: return BARE_RGB(86, 156, 214);
    case GIT_UNTRACKED: return BARE_RGB(78, 186, 170);
    case GIT_IGNORED: return L.faint;
    default: return L.muted;
    }
}

void ui_git_cell(GitState s, float width) {
    const char *word = git_state_word(s);
    bare_row(.width = width, .height = 22, .gap = 6, .pad = { 0, 8, 0, 8 }, .align = BARE_CENTER, .clip = true,
             .a11y = { .role = BARE_ROLE_CELL, .label = word[0] ? word : NULL }) {
        if (word[0]) {
            BareColor c = ui_git_color(s);
            bare_box(.width = 7, .height = 7, .radius = 3.5f, .color = c);
            bare_text(word, .font = app.font, .size = L.font - 0.5f, .color = s == GIT_IGNORED ? L.faint : L.text,
                      .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
        }
    }
}

void ui_git_branch(Tab *t, bool small) {
    char rel[8];
    wchar_t buf[ADDR_MAX];
    const wchar_t *dir = git_target_dir(t, buf, (int)countof(buf));
    if (!git_available() || !t || t->kind != LOC_DIR || !dir || t->arc || t->remote) return;
    const GitStatus *st = git_folder(dir, rel, (int)sizeof rel);
    if (!st) return;
    char name[300], ab[48] = "", help[640];
    if (st->detached || !st->branch[0])
        snprintf(name, sizeof name, st->oid[0] ? "detached at %.7s" : "no commit", st->oid);
    else
        snprintf(name, sizeof name, "%s", st->branch);
    if (st->has_ab && (st->ahead || st->behind)) {
        if (st->ahead && st->behind) snprintf(ab, sizeof ab, "\xE2\x86\x91%d \xE2\x86\x93%d", st->ahead, st->behind);
        else if (st->ahead) snprintf(ab, sizeof ab, "\xE2\x86\x91%d", st->ahead);
        else snprintf(ab, sizeof ab, "\xE2\x86\x93%d", st->behind);
    }
    if (st->upstream[0])
        snprintf(help, sizeof help, st->ahead == 1 ? "Branch %s: %d commit ahead of %s and %d behind. Click to refresh."
                       : "Branch %s: %d commits ahead of %s and %d behind. Click to refresh.",
                 name, st->ahead, st->upstream, st->behind);
    else
        snprintf(help, sizeof help, "Branch %s has no upstream branch. Click to refresh.", name);
    GitState all = git_state(st, "", true);
    float h = small ? 20.0f : 24.0f;
    bare_row(.id = BARE_ID("git_branch"), .height = h, .pad = { 0, small ? 7.0f : 9.0f, 0, small ? 7.0f : 8.0f },
             .gap = 6, .align = BARE_CENTER, .radius = h / 2, .color = L.accent_soft,
             .hover = { .color = L.hover }, .press = { .color = L.press }, .animate = L.fast,
             .a11y = { .role = BARE_ROLE_BUTTON, .label = name, .help = help, .status = ab[0] ? ab : NULL }) {
        if (bare_this().clicked) git_refresh(dir);
        /* the dot: the strongest state of the repository (clean: the accent) */
        bare_box(.width = 7, .height = 7, .radius = 3.5f, .color = all >= GIT_UNTRACKED ? ui_git_color(all) : L.accent);
        bare_text(name, .font = app.font, .size = small ? 11.5f : 12.0f, .weight = BARE_SEMIBOLD, .color = L.text,
                  .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
        if (ab[0]) bare_text(ab, .font = app.font, .size = small ? 11.0f : 11.5f, .color = L.muted, .nowrap = true);
    }
}
