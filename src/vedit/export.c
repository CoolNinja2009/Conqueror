/* export.c: the minimal export (docs/plans/m13-video-edit.md, section 2.6). It runs the steps of a plan. The
 * export task replaces this file with a job and keeps the interface of the plan.
 *
 * Rules that keep the files of the user safe:
 * - The export refuses a source whose size or write time is not the same as in the plan.
 * - All files that the steps make go into a new folder <destination>\.conqueror-edit-<guid>.
 * - The output gets its final name only after all steps pass, with plat_move and no replace flag. When the name
 *   is in use at that moment, the export takes the next free name (20 tries at most).
 * - The export deletes its temporary files by name and then removes the empty folder. It never deletes a tree. */
#include "vedit.h"
#include "util.h"
#include "plat_base.h"
#include "plat_file.h"
#include "plat_sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

enum { MOVE_TRIES = 20, DELETE_TRIES = 40, DELETE_WAIT_MS = 50 };

static void set_err(char *err, int cap, const char *text) {
    if (err && cap > 0) snprintf(err, (size_t)cap, "%s", text);
}

static void api_of(wchar_t *api, int cap, const wchar_t *path) { path_for_api(api, cap, path); }

static bool exists(const wchar_t *path) {
    wchar_t api[VEDIT_PATH + 8];
    api_of(api, COUNT(api), path);
    return plat_attrs(api) != PLAT_ATTR_INVALID;
}

/* True when each source has the size and the write time of the plan. */
static bool sources_same(const VeditPlan *p, char *err, int cap) {
    for (int i = 0; i < p->nsources; i++) {
        wchar_t api[VEDIT_PATH + 8];
        api_of(api, COUNT(api), p->sources[i].path);
        PlatStat st;
        if (!plat_stat(api, &st) || (st.attrs & PLAT_ATTR_DIRECTORY) || st.size != p->sources[i].size ||
            st.written != p->sources[i].mtime) {
            set_err(err, cap, "The video changed on disk. Open it again with :edit.");
            return false;
        }
    }
    return true;
}

/* Deletes one temporary file. A program that was just stopped can hold it open for a short time. */
static void delete_temp(const wchar_t *path) {
    wchar_t api[VEDIT_PATH + 8];
    api_of(api, COUNT(api), path);
    for (int i = 0; i < DELETE_TRIES; i++) {
        if (plat_attrs(api) == PLAT_ATTR_INVALID) return;
        if (plat_delete_file(api)) return;
        plat_sleep(DELETE_WAIT_MS);
    }
}

/* Deletes each temporary file by name, then removes the folder if it is empty. */
static void clean_up(const VeditPlan *p, bool made_dir) {
    for (int i = 0; i < p->ntemp; i++) delete_temp(p->temp_files[i]);
    if (made_dir) {
        wchar_t api[VEDIT_PATH + 8];
        api_of(api, COUNT(api), p->temp_dir);
        for (int i = 0; i < DELETE_TRIES && !plat_remove_dir(api); i++) {
            if (plat_attrs(api) == PLAT_ATTR_INVALID) break;
            plat_sleep(DELETE_WAIT_MS);
        }
    }
}

/* The next name to try when the final name is in use: "<base> (edited N)<ext>" for a name that has the tag, else
 * "<stem> (N)<ext>". n starts at 2. */
static bool next_name(const wchar_t *final_path, int n, wchar_t *out, int cap) {
    wchar_t folder[VEDIT_PATH];
    if (!path_parent(final_path, folder, VEDIT_PATH)) return false;
    const wchar_t *leaf = path_leaf(final_path);
    const wchar_t *dot = wcsrchr(leaf, L'.');
    if (!dot || dot == leaf) dot = leaf + wcslen(leaf);
    wchar_t stem[600], ext[64];
    size_t sl = (size_t)(dot - leaf);
    if (sl >= COUNT(stem) || wcslen(dot) >= COUNT(ext)) return false;
    wmemcpy(stem, leaf, sl);
    stem[sl] = 0;
    wcscpy(ext, dot);

    /* remove " (edited)", " (edited N)" or " (N)" at the end of the stem */
    bool tag = false;
    size_t len = wcslen(stem);
    if (len && stem[len - 1] == L')') {
        wchar_t *open = wcsrchr(stem, L'(');
        if (open && open > stem && open[-1] == L' ') {
            const wchar_t *in = open + 1;
            bool edited = !wcsncmp(in, L"edited", 6);
            if (edited) in += 6;
            if (edited && *in == L' ') in++;
            bool digits = true;
            const wchar_t *d = in;
            for (; *d && *d != L')'; d++) if (*d < L'0' || *d > L'9') digits = false;
            if (digits && (edited || d > in)) {
                tag = edited;
                open[-1] = 0;
            }
        }
    }
    wchar_t name[700];
    if (tag) _snwprintf(name, COUNT(name) - 1, L"%ls (edited %d)%ls", stem, n, ext);
    else _snwprintf(name, COUNT(name) - 1, L"%ls (%d)%ls", stem, n, ext);
    name[COUNT(name) - 1] = 0;
    return path_join(out, cap, folder, name);
}

/* Moves the temporary output to a free final name. */
static bool move_out(const VeditPlan *p, wchar_t *done, int done_cap, char *err, int cap) {
    const wchar_t *temp_out = p->temp_files[p->ntemp - 1];
    wchar_t from[VEDIT_PATH + 8], to[VEDIT_PATH + 8], name[VEDIT_PATH];
    api_of(from, COUNT(from), temp_out);
    wcscpy(name, p->final_path);
    int n = 2, tries = 0;
    while (tries < MOVE_TRIES) {
        if (!exists(name)) {
            tries++;
            api_of(to, COUNT(to), name);
            if (plat_move(from, to, 0)) {
                if (done && done_cap > 0) { wcsncpy(done, name, (size_t)done_cap - 1); done[done_cap - 1] = 0; }
                return true;
            }
            PlatErr e = plat_last_error();
            if (e != PLAT_ERR_ALREADY_EXISTS && e != PLAT_ERR_FILE_EXISTS) {
                set_err(err, cap, "The export failed. Conqueror could not move the new video to its folder.");
                return false;
            }
        }
        if (n > 10000 || !next_name(p->final_path, n++, name, VEDIT_PATH)) break;
    }
    set_err(err, cap, "The export failed. No free name was found.");
    return false;
}

/* The last line of the error text of ffmpeg. */
static void last_line(const char *tail, char *out, int cap) {
    char t[512];
    snprintf(t, sizeof t, "%s", tail ? tail : "");
    size_t n = strlen(t);
    while (n && (t[n - 1] == '\n' || t[n - 1] == '\r' || t[n - 1] == ' ')) t[--n] = 0;
    char *l = strrchr(t, '\n');
    snprintf(out, (size_t)cap, "%s", l ? l + 1 : t);
}

VeditExportState vedit_export_run(const VeditPlan *p, volatile long *stop, wchar_t *done_path, int done_cap,
                                  char *err, int cap) {
    set_err(err, cap, "");
    if (done_path && done_cap > 0) done_path[0] = 0;
    if (!p || p->nsteps <= 0 || p->ntemp <= 0 || !p->temp_dir[0] || !p->final_path[0]) {
        set_err(err, cap, "The export failed. No file was made.");
        return VEDIT_EXPORT_FAILED;
    }
    if (stop && *stop) { set_err(err, cap, "The export stopped. No file was made."); return VEDIT_EXPORT_STOPPED; }
    if (!sources_same(p, err, cap)) return VEDIT_EXPORT_FAILED;

    wchar_t dir_api[VEDIT_PATH + 8];
    api_of(dir_api, COUNT(dir_api), p->temp_dir);
    if (!plat_make_dir(dir_api)) {
        set_err(err, cap, "The export failed. Conqueror could not make a temporary folder next to the new video.");
        return VEDIT_EXPORT_FAILED;
    }

    VeditExportState result = VEDIT_EXPORT_FAILED;
    if (p->list_index >= 0 && p->list_index < p->ntemp && p->list_text) {
        wchar_t api[VEDIT_PATH + 8];
        api_of(api, COUNT(api), p->temp_files[p->list_index]);
        PlatFile *f = plat_file_open(api, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
        bool ok = f && plat_file_write_all(f, p->list_text, strlen(p->list_text));
        if (f) plat_file_close(f);
        if (!ok) {
            set_err(err, cap, "The export failed. Conqueror could not write the list of parts.");
            goto fail;
        }
    }

    for (int i = 0; i < p->nsteps; i++) {
        if (stop && *stop) { result = VEDIT_EXPORT_STOPPED; goto fail; }
        char tail[512];
        int rc = vedit_run(p->ffmpeg, (const wchar_t *const *)p->steps[i].argv, p->steps[i].argc, p->temp_dir,
                           NULL, NULL, stop, tail, (int)sizeof tail);
        if (stop && *stop) { result = VEDIT_EXPORT_STOPPED; goto fail; }
        if (rc != 0) {
            char line[400];
            last_line(tail, line, (int)sizeof line);
            if (err && cap > 0) {
                if (rc < 0) snprintf(err, (size_t)cap, "The export failed. No file was made. ffmpeg did not start.");
                else if (line[0]) snprintf(err, (size_t)cap, "The export failed. No file was made. ffmpeg: %s", line);
                else snprintf(err, (size_t)cap, "The export failed. No file was made. ffmpeg stopped with code %d.", rc);
            }
            goto fail;
        }
    }
    if (!exists(p->temp_files[p->ntemp - 1])) {
        set_err(err, cap, "The export failed. No file was made. ffmpeg made no output.");
        goto fail;
    }
    /* A source that changed while ffmpeg read it gives a wrong result. */
    if (!sources_same(p, err, cap)) goto fail;
    if (stop && *stop) { result = VEDIT_EXPORT_STOPPED; goto fail; }
    if (!move_out(p, done_path, done_cap, err, cap)) goto fail;
    clean_up(p, true);
    return VEDIT_EXPORT_DONE;

fail:
    if (result == VEDIT_EXPORT_STOPPED) set_err(err, cap, "The export stopped. No file was made.");
    clean_up(p, true);
    return result;
}

/* ---- the export on a thread ------------------------------------------------------------------------------------ */

struct VeditExport {
    VeditPlan    *plan;
    PlatThread   *thread;
    volatile long stop;
    volatile long state;   /* VeditExportState */
    PlatLock      lock;    /* err and done */
    char          err[512];
    wchar_t       done[VEDIT_PATH];
};

static unsigned export_thread(void *arg) {
    VeditExport *x = arg;
    char err[512];
    wchar_t done[VEDIT_PATH];
    VeditExportState st = vedit_export_run(x->plan, &x->stop, done, VEDIT_PATH, err, (int)sizeof err);
    plat_lock(&x->lock);
    memcpy(x->err, err, sizeof err);
    wcscpy(x->done, done);
    plat_unlock(&x->lock);
    plat_atomic_set(&x->state, st);
    return 0;
}

VeditExport *vedit_export_start(VeditPlan *plan) {
    if (!plan) return NULL;
    VeditExport *x = calloc(1, sizeof *x);
    if (!x) return NULL;
    plat_lock_init(&x->lock);
    x->plan = plan;
    x->state = VEDIT_EXPORT_RUNNING;
    x->thread = plat_thread_start(export_thread, x);
    if (!x->thread) { free(x); return NULL; }
    return x;
}

VeditExportState vedit_export_state(VeditExport *x, wchar_t *done_path, int done_cap, char *err, int cap) {
    if (!x) return VEDIT_EXPORT_FAILED;
    VeditExportState st = (VeditExportState)plat_atomic_get(&x->state);
    if (st != VEDIT_EXPORT_RUNNING) {
        plat_lock(&x->lock);
        if (err && cap > 0) snprintf(err, (size_t)cap, "%s", x->err);
        if (done_path && done_cap > 0) { wcsncpy(done_path, x->done, (size_t)done_cap - 1); done_path[done_cap - 1] = 0; }
        plat_unlock(&x->lock);
    } else {
        if (err && cap > 0) err[0] = 0;
        if (done_path && done_cap > 0) done_path[0] = 0;
    }
    return st;
}

void vedit_export_stop(VeditExport *x) {
    if (x) plat_atomic_set(&x->stop, 1);
}

void vedit_export_free(VeditExport *x) {
    if (!x) return;
    plat_atomic_set(&x->stop, 1);
    /* vedit_run sees the stop within 30 ms, kills ffmpeg and waits 2 seconds at most; then the clean-up runs */
    plat_thread_join(x->thread, PLAT_FOREVER);
    plat_thread_free(x->thread);
    vedit_plan_free(x->plan);
    free(x->plan);
    free(x);
}
