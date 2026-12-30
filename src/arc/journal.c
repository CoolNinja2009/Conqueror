/* journal.c: the recovery journal (journal.h). A binary file: "CONQARC1", the state (1 writing, 2 publishing),
 * the count, then each temporary and final path as a length and UTF-16 units. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat/plat_text.h"
#include "../plat/plat_file.h"
#include "journal.h"

#define JLONG 32768

static void jlong(wchar_t *out, size_t cap, const wchar_t *p) {
    if (!wcsncmp(p, L"\\\\?\\", 4)) swprintf(out, cap, L"%ls", p);
    else if (p[0] == L'\\' && p[1] == L'\\') swprintf(out, cap, L"\\\\?\\UNC\\%ls", p + 2);
    else if (p[0] && p[1] == L':') swprintf(out, cap, L"\\\\?\\%ls", p);
    else swprintf(out, cap, L"%ls", p);
}

static void jjoin(wchar_t *out, size_t cap, const wchar_t *a, const wchar_t *b) {
    size_t n = wcslen(a);
    if (n && plat_is_sep(a[n - 1])) swprintf(out, cap, L"%ls%ls", a, b);
    else swprintf(out, cap, L"%ls" PLAT_SEPW L"%ls", a, b);
}

void arc_journal_path(const wchar_t *journal_dir, uint32_t job_id, wchar_t *out, size_t cap) {
    wchar_t name[32];
    swprintf(name, 32, L"conq-%08x.job", job_id);
    jjoin(out, cap, journal_dir, name);
}

static bool put(PlatFile *h, const void *p, uint32_t n) {
    uint32_t w = 0;
    return plat_file_write(h, p, n, &w) && w == n;
}

bool arc_journal_save(const wchar_t *path, bool publishing, const wchar_t *const *temps,
                      const wchar_t *const *finals, int count) {
    wchar_t *tmp = malloc(JLONG * sizeof *tmp);
    if (!tmp) return false;
    swprintf(tmp, JLONG, L"%ls.new", path);
    PlatFile *h = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS | PLAT_OPEN_WRITE_THROUGH);
    if (!h) { free(tmp); return false; }
    uint32_t state = publishing ? 2 : 1, n = (uint32_t)count;
    bool ok = put(h, "CONQARC1", 8) && put(h, &state, 4) && put(h, &n, 4);
    for (int i = 0; ok && i < count; i++) {
        const wchar_t *s[2] = { temps[i], finals[i] ? finals[i] : L"" };
        for (int k = 0; ok && k < 2; k++) {
            uint32_t len = (uint32_t)wcslen(s[k]);
            ok = put(h, &len, 4) && put(h, s[k], len * (uint32_t)sizeof(wchar_t));
        }
    }
    ok = ok && plat_file_flush(h);
    plat_file_close(h);
    ok = ok && plat_move(tmp, path, PLAT_MOVE_REPLACE | PLAT_MOVE_WRITE_THROUGH);
    if (!ok) plat_delete_file(tmp);
    free(tmp);
    return ok;
}

bool arc_journal_write(const wchar_t *journal_dir, uint32_t job_id, bool publishing, const wchar_t *const *temps,
                       const wchar_t *const *finals, int count) {
    wchar_t path[PLAT_PATH_MAX * 2];
    plat_make_dir(journal_dir);
    arc_journal_path(journal_dir, job_id, path, PLAT_PATH_MAX * 2);
    return arc_journal_save(path, publishing, temps, finals, count);
}

static wchar_t *get_str(const uint8_t **p, const uint8_t *end) {
    if (end - *p < 4) return NULL;
    uint32_t len;
    memcpy(&len, *p, 4);
    *p += 4;
    if (len >= JLONG || (size_t)(end - *p) < len * sizeof(wchar_t)) return NULL;
    wchar_t *s = malloc(((size_t)len + 1) * sizeof *s);
    if (!s) return NULL;
    memcpy(s, *p, len * sizeof(wchar_t));
    s[len] = 0;
    *p += len * sizeof(wchar_t);
    return s;
}

/* A temporary file that is still there, because a program (or the job of another window) has it open. */
static bool still_there(const wchar_t *p) { return plat_attrs(p) != PLAT_ATTR_INVALID; }

/* Handles one journal file and deletes it. A journal with a file that is still in use stays for the next time.
 * false: that, or it is not a journal (or it could not be read). */
static bool recover_file(const wchar_t *path) {
    PlatFile *h = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_READ);
    if (!h) return false;
    uint64_t sz = 0;
    uint8_t *buf = NULL;
    uint32_t got = 0;
    bool ok = plat_file_size(h, &sz) && sz >= 16 && sz < (64 << 20) &&
              (buf = malloc((size_t)sz)) && plat_file_read(h, buf, (uint32_t)sz, &got) &&
              got == (uint32_t)sz && !memcmp(buf, "CONQARC1", 8);
    plat_file_close(h);
    wchar_t *lt = malloc(JLONG * sizeof *lt), *lf = malloc(JLONG * sizeof *lf);
    if (ok && lt && lf) {
        uint32_t state, n;
        memcpy(&state, buf + 8, 4);
        memcpy(&n, buf + 12, 4);
        const uint8_t *p = buf + 16, *end = buf + got;
        bool left = false;
        for (uint32_t i = 0; i < n; i++) {
            wchar_t *temp = get_str(&p, end), *final = temp ? get_str(&p, end) : NULL;
            if (!temp || !final) { free(temp); break; }
            jlong(lt, JLONG, temp);
            jlong(lf, JLONG, final);
            if (state == 2 && final[0]) {
                /* publishing: the output was verified; finish the rename if it is not done */
                PlatStat now, new;
                if (plat_stat(lt, &new)) {
                    plat_set_attrs(lt, PLAT_ATTR_NORMAL);
                    if (plat_stat(lf, &now) && now.written > new.written) {   /* changed since then: the later one stays */
                        plat_delete_file(lt);
                    } else {
                        plat_set_attrs(lf, PLAT_ATTR_NORMAL);
                        plat_move(lt, lf, PLAT_MOVE_REPLACE | PLAT_MOVE_WRITE_THROUGH);
                    }
                    left |= still_there(lt);
                }
            } else {
                plat_set_attrs(lt, PLAT_ATTR_NORMAL);
                if (!plat_delete_file(lt)) left |= still_there(lt);
            }
            free(temp);
            free(final);
        }
        if (left) ok = false;
        else plat_delete_file(path);
    }
    free(lt);
    free(lf);
    free(buf);
    return ok;
}

int arc_recover(const wchar_t *journal_dir) {
    if (!journal_dir) return 0;
    wchar_t pattern[PLAT_PATH_MAX * 2];
    jjoin(pattern, PLAT_PATH_MAX * 2, journal_dir, L"conq-*.job");
    PlatDir *find = plat_dir_open(pattern, PLAT_DIR_PATTERN | PLAT_DIR_SHORT_NAMES);   /* as FindFirstFileW */
    if (!find) return 0;
    int handled = 0;
    PlatDirEntry fd;
    while (plat_dir_next(find, &fd)) {
        wchar_t path[PLAT_PATH_MAX * 2];
        jjoin(path, PLAT_PATH_MAX * 2, journal_dir, fd.name);
        if (recover_file(path)) handled++;
    }
    plat_dir_close(find);
    return handled;
}

int arc_recover_job(const wchar_t *journal_dir, uint32_t job_id) {
    if (!journal_dir) return 0;
    wchar_t path[PLAT_PATH_MAX * 2];
    arc_journal_path(journal_dir, job_id, path, PLAT_PATH_MAX * 2);
    return recover_file(path) ? 1 : 0;
}
