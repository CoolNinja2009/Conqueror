/* export.c: the export of a plan (docs/plans/m13-export.md, sections 2.3, 2.5 and 2.6). It runs the steps of the
 * plan at low priority, checks the output with ffprobe and gives the output its final name. vedit_export_start
 * runs it on a thread; vedit_export_run runs it on the calling thread.
 *
 * Rules that keep the files of the user safe:
 * - The export refuses a plan with a step output that is not a file in the temporary folder, a step without "-n",
 *   or a temporary file that is a source. It refuses a source whose size or write time is not the same as in the
 *   plan, before the steps, after the steps and before a replace.
 * - No export starts without its journal (journal.c). The journal tells the next start what to do after a crash.
 * - All files that the steps make go into a new hidden folder <target folder>\.conqueror-edit-<GUID>. The export
 *   never uses a folder that was there.
 * - The output gets its final name only after it passed the check and was flushed, with plat_move and no replace
 *   flag. When the name is in use at that moment, the export takes the next free name.
 * - Replace sends the original to the Recycle Bin through ops_delete (the same path as Delete). When that fails,
 *   the original stays and the output gets the free "(edited)" name of the plan.
 * - When the original left its path and the output can get no name, the export puts the original back from the
 *   Recycle Bin. When that fails too (or the shell deleted the original), the output is the only copy of the video:
 *   the export keeps it in the temporary folder with the journal, and the recovery at the next start moves it.
 * - On failure or stop, the export deletes each temporary file by name (up to 10 seconds of retries) and removes
 *   the empty folder. It never deletes a folder tree. When a file stays, the journal stays too. */
#include "vedit.h"
#include "ops.h"
#include "util.h"
#include "../words.h"
#include "plat_base.h"
#include "plat_file.h"
#include "plat_fileop.h"
#include "plat_sync.h"
#include "plat_time.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

enum { CLEAN_MS = 10000, DELETE_WAIT_MS = 50, WAKE_MS = 250, WINDOW_MS = 5000, LEFT_AFTER_MS = 1500, PROBE_MAX = 1 << 16 };

/* ---- wording (docs/notes/m13-wording.md) ------------------------------------------------------------------------ */

static const char *const T_FAILED   = "The export failed. No file was made.";
static const char *const T_STOPPED  = "The export stopped. No file was made.";
static const char *const T_NO_SPACE = "The export failed. The disk doesn't have enough free space. No file was made.";
static const char *const T_FOLDER   = "The export failed. Couldn't write to this folder. No file was made.";
static const char *const T_CHECK    = "The export failed. The new video didn't pass the check. No file was made.";
static const char *const T_KILLED   = "The export failed. ffmpeg stopped. No file was made.";
static const char *const T_KEPT     = "The export stopped. Conqueror removes a temporary file at the next start.";
static const char *const T_KEPT_ADD = " Conqueror removes a temporary file at the next start.";
static const char *const T_CHANGED  = "The video changed on disk. Open it again with :edit.";
static const char *const T_JOURNAL  = "The export failed. Couldn't write the recovery file. No file was made.";
static const char *const T_NO_OUT   = "The export failed. No file was made. ffmpeg made no output.";
static const char *const T_NO_START = "The export failed. No file was made. ffmpeg didn't start.";
static const char *const T_MOVE     = "The export failed. Couldn't move the new video to its folder.";
static const char *const T_NO_NAME  = "The export failed. No free name was found.";
static const char *const T_FELL     = "Couldn't move the original to the " W_BIN ". The new video is saved as %s.";
static const char *const T_FELL_PUT = "Couldn't move the new video to the path of the original. The new video is saved as %s.";
static const char *const T_BACK     = " The original is back at its path.";
static const char *const T_LEFT_BIN = " The original is in the Recycle Bin. The new video stays in the hidden folder %s. Conqueror moves it to its folder at the next start.";
static const char *const T_LEFT_DEL = " The original was too large for the Recycle Bin, and it was deleted. The new video stays in the hidden folder %s. Conqueror moves it to its folder at the next start.";

/* ---- test faults ----------------------------------------------------------------------------------------------- */

static PlatAtomic g_fault;

void vedit_export_test_fault(VeditFault f) { plat_atomic_set(&g_fault, (long)f); }
static VeditFault fault(void) { return (VeditFault)plat_atomic_get(&g_fault); }
static void hang(void) { for (;;) plat_sleep(1000); }   /* a test fault: the test kills this process */

/* ---- small helpers --------------------------------------------------------------------------------------------- */

static void set_err(VeditResult *r, const char *text) { snprintf(r->err, sizeof r->err, "%s", text); }

static void api_of(wchar_t *api, int cap, const wchar_t *path) { path_for_api(api, cap, path); }

static uint32_t attrs_of(const wchar_t *path) {
    wchar_t api[VEDIT_PATH + 8];
    api_of(api, COUNT(api), path);
    return plat_attrs(api);
}

static void copy_w(wchar_t *dst, int cap, const wchar_t *src) {
    wcsncpy(dst, src ? src : L"", (size_t)cap - 1);
    dst[cap - 1] = 0;
}

/* A path as the plan gives it to ffmpeg (path_for_api) back in the plain form. */
static const wchar_t *plain(const wchar_t *p, wchar_t *buf, int cap) {
    if (!wcsncmp(p, L"\\\\?\\UNC\\", 8)) { _snwprintf(buf, (size_t)cap - 1, L"\\\\%ls", p + 8); buf[cap - 1] = 0; return buf; }
    if (!wcsncmp(p, L"\\\\?\\", 4)) return p + 4;
    return p;
}

static bool stopped(volatile long *stop) { return stop && *stop; }

/* True when source i (or each source, i < 0) has the size and the write time of the plan. */
static bool sources_same(const VeditPlan *p, int only) {
    for (int i = 0; i < p->nsources; i++) {
        if (only >= 0 && i != only) continue;
        wchar_t api[VEDIT_PATH + 8];
        api_of(api, COUNT(api), p->sources[i].path);
        PlatStat st;
        if (!plat_stat(api, &st) || (st.attrs & PLAT_ATTR_DIRECTORY) || st.size != p->sources[i].size ||
            st.written != p->sources[i].mtime)
            return false;
    }
    return true;
}

static const wchar_t *ext_of(const wchar_t *path) {
    const wchar_t *leaf = path_leaf(path);
    const wchar_t *dot = wcsrchr(leaf, L'.');
    return dot && dot != leaf ? dot : L"";
}

/* Step 1 of the sequence: the plan writes only into its temporary folder, and never to a source. */
static bool plan_ok(const VeditPlan *p, bool replace) {
    if (!p || p->nsteps <= 0 || p->ntemp <= 0 || !p->temp_dir[0] || !p->final_path[0] || !p->ffmpeg[0]) return false;
    if (p->nsources < 1) return false;   /* a replace of an edit with music has more than one: the first is the video */
    VeditJournalData *d = malloc(sizeof *d);
    bool ok = d && vedit_journal_from_plan(p, replace ? p->sources[0].path : NULL, d);
    free(d);
    if (!ok) return false;
    for (int i = 0; i < p->nsteps; i++)
        for (const VeditStep *s = &p->steps[i]; s; s = s->alt) {   /* the step and each alternative */
        if (s->argc < 2) return false;
        bool no_replace = false;
        for (int k = 0; k < s->argc; k++)
            if (s->argv[k] && !wcscmp(s->argv[k], L"-n")) no_replace = true;
        if (!no_replace || !s->argv[s->argc - 1]) return false;
        wchar_t buf[VEDIT_PATH + 8];
        const wchar_t *out = plain(s->argv[s->argc - 1], buf, COUNT(buf));
        bool found = false;
        for (int t = 0; t < p->ntemp; t++)
            if (!plat_path_cmp(out, p->temp_files[t])) found = true;
        if (!found) return false;
        }
    for (int i = 0; i < p->nsources; i++) {
        if (!plat_path_cmp(p->sources[i].path, p->final_path)) return false;
        for (int t = 0; t < p->ntemp; t++)
            if (!plat_path_cmp(p->sources[i].path, p->temp_files[t])) return false;
    }
    if (p->list_index >= 0 && (p->list_index >= p->ntemp || !p->list_text ||
                               wcscmp(path_leaf(p->temp_files[p->list_index]), L"list.ffconcat") != 0))
        return false;
    /* Replace: the output has the extension of the original (the journal check made sure that the folder is the
     * same). */
    if (replace && p->what != VEDIT_OUT_VIDEO) return false;
    for (int i = 0; i < p->ntexts; i++)
        if (p->texts[i].temp < 0 || p->texts[i].temp >= p->ntemp - 1 || !p->texts[i].text ||
            _wcsicmp(ext_of(p->temp_files[p->texts[i].temp]), L".txt") != 0)
            return false;
    if (replace && _wcsicmp(ext_of(p->temp_files[p->ntemp - 1]), ext_of(p->sources[0].path)) != 0) return false;
    return true;
}

/* Step 3: the estimate times 1.1 (times 2 for a copy with parts and a joined output) plus 64 MB. */
static bool space_ok(const VeditPlan *p) {
    double need = (double)p->estimated_bytes * 1.1;
    if (p->copy && p->nsteps > 1) need *= 2.0;
    need += (double)p->temp_bytes;
    need += 64.0 * 1024.0 * 1024.0;
    uint64_t avail = 0;
    if (fault() != VEDIT_FAULT_NO_SPACE) {
        wchar_t folder[VEDIT_PATH], api[VEDIT_PATH + 8];
        if (!path_parent(p->temp_dir, folder, VEDIT_PATH)) return true;
        api_of(api, COUNT(api), folder);
        if (!plat_disk_space(api, &avail, NULL, NULL)) return true;   /* not known: the steps tell */
    }
    return (double)avail >= need;
}

/* A clear reason for a step that failed (step 7 of the sequence). */
static void step_error(VeditResult *r, int rc, const char *tail) {
    if (strstr(tail, "No space left on device") || strstr(tail, "not enough space on the disk")) set_err(r, T_NO_SPACE);
    else if (strstr(tail, "Permission denied")) set_err(r, T_FOLDER);
    else if (rc < 0) set_err(r, T_NO_START);
    else {
        char line[400];
        vedit_ffmpeg_reason(tail, line, (int)sizeof line);
        /* ffmpeg with -v error always tells why it failed. No text: something ended it from outside. */
        if (line[0]) snprintf(r->err, sizeof r->err, "The export failed. No file was made. ffmpeg: %s", line);
        else set_err(r, T_KILLED);
    }
}

/* ---- the run --------------------------------------------------------------------------------------------------- */

/* What the caller gets during the run. */
typedef struct Hooks {
    void (*progress)(void *user, const VeditProgress *p);
    void (*ready)(void *user);   /* READY_TO_REPLACE */
    bool (*wait)(void *user);    /* after ready: true to go on, false on stop */
    void *user;
} Hooks;

typedef struct Run {
    const VeditPlan *p;
    const Hooks     *h;
    VeditProgress    prog;
    VeditProgressParse parse;
    int64_t          done_before;   /* the sum of the lengths of the finished steps */
    uint64_t         t0;
    struct { uint64_t t; int64_t done; } win[64];
    int              nwin;
} Run;

static void report(Run *R) { if (R->h->progress) R->h->progress(R->h->user, &R->prog); }

/* done_us, and left_us from the rate of done_us over the wall clock in the last 5 seconds. */
static void note_done(Run *R, int64_t done) {
    uint64_t now = plat_ticks_ms();
    R->prog.done_us = done;
    if (R->nwin == 0 || now - R->win[R->nwin - 1].t >= 100) {
        if (R->nwin == COUNT(R->win)) {
            memmove(&R->win[0], &R->win[1], sizeof R->win[0] * (size_t)(COUNT(R->win) - 1));
            R->nwin--;
        }
        R->win[R->nwin].t = now;
        R->win[R->nwin].done = done;
        R->nwin++;
    }
    int first = 0;
    while (first < R->nwin - 1 && now - R->win[first].t > WINDOW_MS) first++;
    if (first) {
        memmove(&R->win[0], &R->win[first], sizeof R->win[0] * (size_t)(R->nwin - first));
        R->nwin -= first;
    }
    R->prog.left_us = -1;
    if (now - R->t0 >= LEFT_AFTER_MS && R->nwin >= 2) {
        uint64_t dt = now - R->win[0].t;
        int64_t dd = done - R->win[0].done;
        if (dt >= 500 && dd > 0) {
            double rate = (double)dd / (double)dt;   /* media microseconds in one millisecond */
            int64_t rest = R->prog.total_us - done;
            R->prog.left_us = rest > 0 ? (int64_t)((double)rest / rate * 1000.0) : 0;
        }
    }
}

static void on_out(void *user, const char *bytes, int n) {
    Run *R = user;
    if (n > 0 && fault() == VEDIT_FAULT_HANG_RUN) hang();
    vedit_progress_feed(&R->parse, bytes, (size_t)n);
    int64_t len = R->p->steps[R->prog.step].length_us, cur = R->parse.out_us;
    if (cur > len) cur = len;
    if (cur < 0) cur = 0;
    R->prog.speed = R->parse.speed;
    note_done(R, R->done_before + cur);
    report(R);
}

static void on_pid(void *user, uint32_t pid) {
    Run *R = user;
    R->prog.pid = pid;
    report(R);
}

typedef struct Text { char *p; size_t n, cap; } Text;

static void text_add(void *user, const char *b, int n) {
    Text *t = user;
    if (n <= 0 || t->n + (size_t)n + 1 > PROBE_MAX) return;
    if (t->n + (size_t)n + 1 > t->cap) {
        size_t nc = t->cap ? t->cap * 2 : 4096;
        while (nc < t->n + (size_t)n + 1) nc *= 2;
        char *p = realloc(t->p, nc);
        if (!p) return;
        t->p = p;
        t->cap = nc;
    }
    memcpy(t->p + t->n, b, (size_t)n);
    t->n += (size_t)n;
    t->p[t->n] = 0;
}

typedef enum Check { CHECK_OK, CHECK_FAILED, CHECK_STOPPED } Check;

/* A sound file, a GIF or a picture: ffprobe opens it, it has the stream of its kind, and a sound file has its length. */
static bool other_ok(const VeditPlan *p, const char *text) {
    VeditAsset a;
    memset(&a, 0, sizeof a);
    if (p->what != VEDIT_OUT_SOUND) return vedit_parse_asset(text, VEDIT_ASSET_PICTURE, &a) && a.width == p->out_width && a.height == p->out_height;
    if (!vedit_parse_asset(text, VEDIT_ASSET_SOUND, &a)) return false;
    int64_t diff = a.duration_us - p->length_us;
    return (diff < 0 ? -diff : diff) <= p->length_us / 50 + 500000;
}

/* Section 2.5: ffprobe opens the output, it has a video stream (and an audio stream when the plan has sound), and
 * its duration is near the length of the plan. */
static Check check_output(Run *R, const wchar_t *ffprobe, const wchar_t *out, volatile long *stop) {
    const VeditPlan *p = R->p;
    wchar_t api[VEDIT_PATH + 8];
    api_of(api, COUNT(api), out);
    PlatStat st;
    if (!plat_stat(api, &st) || (st.attrs & PLAT_ATTR_DIRECTORY) || st.size == 0) return CHECK_FAILED;
    const wchar_t *args[] = { L"-v", L"error", L"-protocol_whitelist", L"file", L"-show_entries",
                              L"format=duration:stream=codec_type,width,height", L"-of", L"flat", api };
    Text t = { 0 };
    int rc = vedit_run_pid(ffprobe, args, COUNT(args), NULL, VEDIT_RUN_LOW_PRIORITY, text_add, NULL, &t, stop, NULL, 0);
    if (stopped(stop)) { free(t.p); return CHECK_STOPPED; }
    if (p->what != VEDIT_OUT_VIDEO) {
        bool good = rc == 0 && t.p && other_ok(p, t.p);
        free(t.p);
        return good ? CHECK_OK : CHECK_FAILED;
    }
    VeditSource *s = malloc(sizeof *s);
    bool ok = rc == 0 && t.p && s && vedit_parse_source(t.p, s);
    if (ok && p->has_audio && !s->has_audio) ok = false;
    if (ok) {
        int64_t len = p->length_us, tol = len / 50;
        if (tol < 500000) tol = 500000;
        tol += 100000 * (int64_t)(p->nclips > 0 ? p->nclips : 1);
        int64_t diff = s->duration_us - len;
        if (diff < 0) diff = -diff;
        if (s->duration_us <= 0 || diff > tol) ok = false;
    }
    free(s);
    free(t.p);
    return ok ? CHECK_OK : CHECK_FAILED;
}

/* Deletes each temporary file by name (up to 10 seconds of retries in all: a program that was just killed can hold
 * a file for a short time), then removes the folder if it is empty. keep_out: the output (the last temporary file)
 * and the folder stay. False when a file that must go stays. */
static bool clean_up(const VeditPlan *p, bool made_dir, bool keep_out) {
    if (!made_dir) return true;   /* the folder is not ours: touch nothing in it */
    uint64_t deadline = plat_ticks_ms() + CLEAN_MS;
    bool all = true;
    for (int i = 0; i < p->ntemp; i++) {
        if (keep_out && i == p->ntemp - 1) continue;
        wchar_t api[VEDIT_PATH + 8];
        api_of(api, COUNT(api), p->temp_files[i]);
        for (;;) {
            uint32_t a = plat_attrs(api);
            if (a == PLAT_ATTR_INVALID || (a & PLAT_ATTR_DIRECTORY)) break;
            if (plat_delete_file(api)) break;
            if (plat_ticks_ms() >= deadline) { all = false; break; }
            plat_sleep(DELETE_WAIT_MS);
        }
    }
    if (keep_out) return all;
    wchar_t dir[VEDIT_PATH + 8];
    api_of(dir, COUNT(dir), p->temp_dir);
    while (!plat_remove_dir(dir)) {
        if (plat_attrs(dir) == PLAT_ATTR_INVALID || !all) break;
        if (plat_ticks_ms() >= deadline) { all = false; break; }   /* the journal lets the next start remove it */
        plat_sleep(DELETE_WAIT_MS);
    }
    return all;
}

/* What replace_out did with the output. */
typedef enum Put {
    PUT_DONE,     /* the output has a name */
    PUT_FAILED,   /* the output has no name, and the original is at its path: the output can go */
    PUT_KEPT      /* the output has no name, and the original is not at its path: the output must stay */
} Put;

/* The replace (section 2.6), after the output passed the check and was flushed. */
static Put replace_out(Run *R, const VeditExportOptions *o, VeditJournal *j, const wchar_t *temp_out,
                       VeditResult *r) {
    const VeditPlan *p = R->p;
    bool fell = false;
    if (!sources_same(p, 0)) {
        fell = true;   /* the original changed during the wait: keep it, and save the output as a new file */
    } else {
        const wchar_t *paths[1] = { r->original };
        OpsJob *job = ops_delete(paths, 1, true, o->owner, NULL);
        if (!job) {
            fell = true;
        } else {
            OpsResult res;
            while (!ops_finished(job, &res)) plat_sleep(20);   /* a delete runs to the end */
            const wchar_t *now = NULL;
            uint32_t e = 0;
            OpsItemState st = ops_item(job, 0, &now, &e, NULL);
            if (st == OPS_ITEM_DONE && now && now[0]) {
                copy_w(r->recycled, VEDIT_PATH, now);
                vedit_journal_set_recycled(j, r->recycled);
            } else if (st == OPS_ITEM_DONE) {
                r->original_deleted = true;   /* the shell asked, and the user let it delete the original */
            } else {
                fell = true;
            }
            ops_free(job);
        }
    }
    if (!fell) {
        if (r->recycled[0] && fault() == VEDIT_FAULT_HANG_REPLACED) hang();
        wchar_t from[VEDIT_PATH + 8], to[VEDIT_PATH + 8];
        api_of(from, COUNT(from), temp_out);
        api_of(to, COUNT(to), r->original);
        if (attrs_of(r->original) == PLAT_ATTR_INVALID && plat_move(from, to, 0)) {
            r->replaced = true;
            copy_w(r->done_path, VEDIT_PATH, r->original);
            return PUT_DONE;
        }
    }
    /* The fallback: the free "(edited)" name of the plan. When the original left its path, the journal keeps state 3
     * or 4: the recovery then puts the output at the path of the original, or at a free "(edited)" name. */
    bool gone = r->recycled[0] || r->original_deleted;
    if (!gone) vedit_journal_set_state(j, VEDIT_JOURNAL_PUBLISHING);
    r->replace_fell_back = true;
    uint32_t e = vedit_publish(temp_out, p->final_path, r->done_path, VEDIT_PATH);
    if (e == 0) {
        char name[600];
        u8_from_w(name, (int)sizeof name, path_leaf(r->done_path), -1);
        snprintf(r->err, sizeof r->err, gone ? T_FELL_PUT : T_FELL, name);
        return PUT_DONE;
    }
    r->done_path[0] = 0;
    r->replace_fell_back = false;
    set_err(r, e == PLAT_ERR_ALREADY_EXISTS ? T_NO_NAME : T_MOVE);
    if (!gone) return PUT_FAILED;
    size_t n = strlen(r->err);

    /* The output has no name, and the original is not at its path. First put the original back. The restore never
     * replaces a file. */
    if (r->recycled[0]) {
        wchar_t to[VEDIT_PATH + 8];
        api_of(to, COUNT(to), r->original);
        if (plat_recycle_restore(r->recycled, to) == 0) {
            r->recycled[0] = 0;
            snprintf(r->err + n, sizeof r->err - n, "%s", T_BACK);
            return PUT_FAILED;
        }
    }
    /* The output is the only copy of the video now: it must stay. */
    char folder[200];
    u8_from_w(folder, (int)sizeof folder, path_leaf(p->temp_dir), -1);
    snprintf(r->err + n, sizeof r->err - n, r->recycled[0] ? T_LEFT_BIN : T_LEFT_DEL, folder);
    return PUT_KEPT;
}

static VeditExportState export_core(const VeditPlan *p, const VeditExportOptions *o, volatile long *stop,
                                    const Hooks *h, VeditResult *r) {
    memset(r, 0, sizeof *r);
    if (!o || !o->journal_dir || !o->journal_dir[0] || !o->ffprobe || !o->ffprobe[0] || !plan_ok(p, o->replace)) {
        set_err(r, T_FAILED);
        return VEDIT_EXPORT_FAILED;
    }
    if (o->replace) copy_w(r->original, VEDIT_PATH, p->sources[0].path);
    if (stopped(stop)) { set_err(r, T_STOPPED); return VEDIT_EXPORT_STOPPED; }
    if (!sources_same(p, -1)) { set_err(r, T_CHANGED); return VEDIT_EXPORT_FAILED; }
    if (!space_ok(p)) { set_err(r, T_NO_SPACE); return VEDIT_EXPORT_FAILED; }

    /* The journal before any other file. */
    wchar_t api[VEDIT_PATH + 8];
    api_of(api, COUNT(api), o->journal_dir);
    PlatErr de = plat_make_dirs(api);
    VeditJournal *j = (de == PLAT_ERR_SUCCESS || de == PLAT_ERR_ALREADY_EXISTS)
                          ? vedit_journal_create(o->journal_dir, p, o->replace ? r->original : NULL) : NULL;
    if (!j) { set_err(r, T_JOURNAL); return VEDIT_EXPORT_FAILED; }

    Run R = { 0 };
    R.p = p;
    R.h = h;
    R.t0 = plat_ticks_ms();
    R.prog.nsteps = p->nsteps;
    R.prog.left_us = -1;
    for (int i = 0; i < p->nsteps; i++) R.prog.total_us += p->steps[i].length_us;

    VeditExportState result = VEDIT_EXPORT_FAILED;
    int jstate = VEDIT_JOURNAL_WRITING;
    const wchar_t *temp_out = p->temp_files[p->ntemp - 1];

    wchar_t dir_api[VEDIT_PATH + 8];
    api_of(dir_api, COUNT(dir_api), p->temp_dir);
    bool made_dir = plat_make_dir(dir_api);   /* it fails when the name is there: never use a folder that is there */
    if (!made_dir) {
        PlatErr e = plat_last_error();
        if (e == PLAT_ERR_ACCESS_DENIED || e == PLAT_ERR_WRITE_PROTECT) set_err(r, T_FOLDER);
        else if (e == PLAT_ERR_DISK_FULL || e == PLAT_ERR_HANDLE_DISK_FULL) set_err(r, T_NO_SPACE);
        else set_err(r, "The export failed. Couldn't create a temporary folder next to the new video.");
        goto fail;
    }
    plat_set_attrs(dir_api, PLAT_ATTR_HIDDEN);
    report(&R);

    for (int i = p->list_index >= 0 ? -1 : 0; i < p->ntexts; i++) {   /* -1: the list of the parts */
        const char *text = i < 0 ? p->list_text : p->texts[i].text;
        wchar_t lapi[VEDIT_PATH + 8];
        api_of(lapi, COUNT(lapi), p->temp_files[i < 0 ? p->list_index : p->texts[i].temp]);
        PlatFile *f = plat_file_open(lapi, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
        bool ok = f && plat_file_write_all(f, text, strlen(text));
        PlatErr e = ok ? 0 : plat_last_error();
        if (f) plat_file_close(f);
        if (!ok) {
            if (e == PLAT_ERR_DISK_FULL || e == PLAT_ERR_HANDLE_DISK_FULL) set_err(r, T_NO_SPACE);
            else if (e == PLAT_ERR_ACCESS_DENIED) set_err(r, T_FOLDER);
            else set_err(r, i < 0 ? "The export failed. Couldn't write the list of parts." : "The export failed. Couldn't write a temporary file.");
            goto fail;
        }
    }

    /* The steps, at low priority. When an encoder fails, its alternative runs (the next encoder of the list). */
    for (int i = 0; i < p->nsteps; i++) {
        const VeditStep *st = &p->steps[i];
        for (;;) {
            if (stopped(stop)) { result = VEDIT_EXPORT_STOPPED; goto fail; }
            R.prog.step = i;
            R.prog.phase = VEDIT_PHASE_RUN;
            R.prog.enc = st->enc;
            memset(&R.parse, 0, sizeof R.parse);
            note_done(&R, R.done_before);
            report(&R);
            char tail[2048];
            int rc = vedit_run_pid(p->ffmpeg, (const wchar_t *const *)st->argv, st->argc, p->temp_dir,
                                   VEDIT_RUN_LOW_PRIORITY, on_out, on_pid, &R, stop, tail, (int)sizeof tail);
            if (stopped(stop)) { result = VEDIT_EXPORT_STOPPED; goto fail; }
            if (rc == 0) break;
            step_error(r, rc, tail);
            /* No alternative for a full disk, a folder that can not be written, an ffmpeg that did not start, or an
             * ffmpeg that something ended from outside (no error text): the next encoder can not change these. */
            bool final = !st->alt || rc < 0 || !strcmp(r->err, T_NO_SPACE) || !strcmp(r->err, T_FOLDER) ||
                         !strcmp(r->err, T_KILLED);
            if (final) goto fail;
            /* The output of the failed run goes first: each command has -n, and ffmpeg never replaces a file. */
            wchar_t obuf[VEDIT_PATH + 8], oapi[VEDIT_PATH + 8];
            const wchar_t *out = plain(st->argv[st->argc - 1], obuf, COUNT(obuf));
            api_of(oapi, COUNT(oapi), out);
            uint64_t deadline = plat_ticks_ms() + CLEAN_MS;
            for (;;) {
                uint32_t a = plat_attrs(oapi);
                if (a == PLAT_ATTR_INVALID) break;
                if (!(a & PLAT_ATTR_DIRECTORY) && plat_delete_file(oapi)) break;
                if ((a & PLAT_ATTR_DIRECTORY) || plat_ticks_ms() >= deadline) goto fail;
                plat_sleep(DELETE_WAIT_MS);
            }
            if (r->failed_enc == VEDIT_ENC_NONE) r->failed_enc = st->enc;
            r->err[0] = 0;
            R.prog.fell_back = true;
            R.prog.pid = 0;
            st = st->alt;
        }
        if (st->enc != VEDIT_ENC_NONE) r->enc = st->enc;
        R.done_before += p->steps[i].length_us;
        R.prog.pid = 0;
        note_done(&R, R.done_before);
        report(&R);
    }
    uint32_t oa = attrs_of(temp_out);
    if (oa == PLAT_ATTR_INVALID || (oa & PLAT_ATTR_DIRECTORY)) { set_err(r, T_NO_OUT); goto fail; }

    /* The check. */
    R.prog.phase = VEDIT_PHASE_CHECK;
    R.prog.pid = 0;
    report(&R);
    Check c = check_output(&R, o->ffprobe, temp_out, stop);
    if (c == CHECK_STOPPED) { result = VEDIT_EXPORT_STOPPED; goto fail; }
    if (c != CHECK_OK) { set_err(r, T_CHECK); goto fail; }

    /* The data goes to the disk before the rename. */
    {
        wchar_t oapi[VEDIT_PATH + 8];
        api_of(oapi, COUNT(oapi), temp_out);
        PlatFile *f = plat_file_open(oapi, PLAT_OPEN_WRITE | PLAT_SHARE_READ);
        bool ok = f && plat_file_flush(f);
        if (f) plat_file_close(f);
        if (!ok) { set_err(r, T_FAILED); goto fail; }
    }
    if (!sources_same(p, -1)) { set_err(r, T_CHANGED); goto fail; }
    if (stopped(stop)) { result = VEDIT_EXPORT_STOPPED; goto fail; }

    R.prog.phase = VEDIT_PHASE_PUBLISH;
    report(&R);
    if (!o->replace) {
        if (!vedit_journal_set_state(j, VEDIT_JOURNAL_PUBLISHING)) { set_err(r, T_JOURNAL); goto fail; }
        jstate = VEDIT_JOURNAL_PUBLISHING;
        if (fault() == VEDIT_FAULT_HANG_PUBLISH) hang();
        uint32_t e = vedit_publish(temp_out, p->final_path, r->done_path, VEDIT_PATH);
        if (e != 0) { set_err(r, e == PLAT_ERR_ALREADY_EXISTS ? T_NO_NAME : T_MOVE); goto fail; }
    } else {
        if (!vedit_journal_set_state(j, VEDIT_JOURNAL_REPLACING)) { set_err(r, T_JOURNAL); goto fail; }
        jstate = VEDIT_JOURNAL_REPLACING;
        /* The UI lets go of the original first: Windows does not move a file to the Recycle Bin while another
         * program has it open without delete sharing. */
        if (h->ready) h->ready(h->user);
        bool go = h->wait ? h->wait(h->user) : true;
        if (!go || stopped(stop)) { result = VEDIT_EXPORT_STOPPED; goto fail; }
        Put put = replace_out(&R, o, j, temp_out, r);
        if (put == PUT_FAILED) goto fail;
        if (put == PUT_KEPT) {
            /* The output is the only copy of the video: it stays with the journal (state 3 or 4), and the recovery at
             * the next start moves it. Never go to the clean-up of "fail", which deletes the output. */
            r->done_path[0] = 0;
            r->replaced = false;
            clean_up(p, true, true);
            vedit_journal_close(j, false);
            return VEDIT_EXPORT_FAILED;
        }
    }

    /* Done: the other temporary files go. */
    {
        bool clean = clean_up(p, true, false);
        vedit_journal_close(j, clean);
        return VEDIT_EXPORT_DONE;
    }

fail:
    {
        /* The output did not pass, or the export stopped: the journal tells the next start to delete it. */
        if (jstate != VEDIT_JOURNAL_WRITING) vedit_journal_set_state(j, VEDIT_JOURNAL_WRITING);
        r->done_path[0] = 0;
        r->replaced = false;
        bool clean = clean_up(p, made_dir, false);
        vedit_journal_close(j, clean);
        if (result == VEDIT_EXPORT_STOPPED) set_err(r, clean ? T_STOPPED : T_KEPT);
        else {
            if (!r->err[0]) set_err(r, T_FAILED);
            if (!clean) {
                size_t n = strlen(r->err);
                snprintf(r->err + n, sizeof r->err - n, "%s", T_KEPT_ADD);
            }
        }
        return result;
    }
}

/* ---- the export on the calling thread -------------------------------------------------------------------------- */

typedef struct Plain { VeditProgressFn fn; void *user; volatile long *stop; } Plain;

static void plain_progress(void *user, const VeditProgress *p) {
    Plain *pl = user;
    if (pl->fn) pl->fn(pl->user, p);
}

static bool plain_wait(void *user) {
    Plain *pl = user;
    return !stopped(pl->stop);
}

VeditExportState vedit_export_run(const VeditPlan *plan, const VeditExportOptions *o, volatile long *stop,
                                  VeditProgressFn progress, void *user, VeditResult *out) {
    VeditResult local;
    Plain pl = { progress, user, stop };
    Hooks h = { plain_progress, NULL, plain_wait, &pl };
    return export_core(plan, o, stop, &h, out ? out : &local);
}

/* ---- the export on a thread ------------------------------------------------------------------------------------ */

struct VeditExport {
    VeditPlan         *plan;
    VeditExportOptions o;
    wchar_t            ffprobe[VEDIT_PATH], journal_dir[VEDIT_PATH];
    PlatThread        *thread;
    PlatEvent         *go;      /* set by vedit_export_continue and vedit_export_stop */
    PlatAtomic         stop;
    PlatLock           lock;    /* state, prog and res */
    VeditExportState   state;
    VeditProgress      prog;
    VeditResult        res;
    uint64_t           last_wake;   /* the export thread only */
};

static void wake(VeditExport *x, bool always) {
    uint64_t now = plat_ticks_ms();
    if (!x->o.wake || (!always && now - x->last_wake < WAKE_MS)) return;
    x->last_wake = now;
    x->o.wake(x->o.wake_user);
}

static void thread_progress(void *user, const VeditProgress *p) {
    VeditExport *x = user;
    plat_lock(&x->lock);
    x->prog = *p;
    plat_unlock(&x->lock);
    wake(x, false);
}

static void thread_ready(void *user) {
    VeditExport *x = user;
    plat_lock(&x->lock);
    x->state = VEDIT_EXPORT_READY_TO_REPLACE;
    copy_w(x->res.original, VEDIT_PATH, x->plan->sources[0].path);
    plat_unlock(&x->lock);
    wake(x, true);
}

static bool thread_wait(void *user) {
    VeditExport *x = user;
    plat_wait(x->go, PLAT_FOREVER);
    plat_lock(&x->lock);
    x->state = VEDIT_EXPORT_RUNNING;
    plat_unlock(&x->lock);
    wake(x, true);
    return !plat_atomic_get(&x->stop);
}

static unsigned export_thread(void *arg) {
    VeditExport *x = arg;
    VeditResult *r = malloc(sizeof *r);
    VeditExportState st = VEDIT_EXPORT_FAILED;
    Hooks h = { thread_progress, thread_ready, thread_wait, x };
    if (r) st = export_core(x->plan, &x->o, &x->stop, &h, r);
    plat_lock(&x->lock);
    if (r) x->res = *r;
    else snprintf(x->res.err, sizeof x->res.err, "%s", T_FAILED);
    x->state = st;
    plat_unlock(&x->lock);
    free(r);
    wake(x, true);
    return 0;
}

VeditExport *vedit_export_start(VeditPlan *plan, const VeditExportOptions *o) {
    if (!plan || !o) return NULL;
    VeditExport *x = calloc(1, sizeof *x);
    if (!x) return NULL;
    plat_lock_init(&x->lock);
    x->plan = plan;
    x->o = *o;
    copy_w(x->ffprobe, VEDIT_PATH, o->ffprobe);
    copy_w(x->journal_dir, VEDIT_PATH, o->journal_dir);
    x->o.ffprobe = x->ffprobe;
    x->o.journal_dir = x->journal_dir;
    x->state = VEDIT_EXPORT_RUNNING;
    x->prog.left_us = -1;
    x->prog.nsteps = plan->nsteps;
    x->go = plat_event_new(true, false);
    x->thread = x->go ? plat_thread_start(export_thread, x) : NULL;
    if (!x->thread) {
        if (x->go) plat_event_free(x->go);
        free(x);
        return NULL;
    }
    return x;
}

VeditExportState vedit_export_poll(VeditExport *x, VeditProgress *p, VeditResult *r) {
    if (!x) return VEDIT_EXPORT_FAILED;
    plat_lock(&x->lock);
    VeditExportState st = x->state;
    if (p) *p = x->prog;
    if (r) {
        if (st != VEDIT_EXPORT_RUNNING) *r = x->res;
        else memset(r, 0, sizeof *r);
    }
    plat_unlock(&x->lock);
    return st;
}

void vedit_export_continue(VeditExport *x) {
    if (x) plat_event_set(x->go);
}

void vedit_export_stop(VeditExport *x) {
    if (!x) return;
    plat_atomic_set(&x->stop, 1);
    plat_event_set(x->go);   /* a wait for the replace ends too */
}

void vedit_export_free(VeditExport *x) {
    if (!x) return;
    vedit_export_stop(x);
    /* vedit_run sees the stop within 30 ms, kills the tree of ffmpeg and waits 2 seconds at most; then the clean-up
     * runs (10 seconds at most) */
    plat_thread_join(x->thread, PLAT_FOREVER);
    plat_thread_free(x->thread);
    plat_event_free(x->go);
    vedit_plan_free(x->plan);
    free(x->plan);
    free(x);
}
