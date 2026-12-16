/* journal.c: the recovery journal (journal.h). A binary file: "CONQARC1", the state (1 writing, 2 publishing),
 * the count, then each temporary and final path as a length and UTF-16 units. */
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    if (n && (a[n - 1] == L'\\' || a[n - 1] == L'/')) swprintf(out, cap, L"%ls%ls", a, b);
    else swprintf(out, cap, L"%ls\\%ls", a, b);
}

void arc_journal_path(const wchar_t *journal_dir, uint32_t job_id, wchar_t *out, size_t cap) {
    wchar_t name[32];
    swprintf(name, 32, L"conq-%08x.job", job_id);
    jjoin(out, cap, journal_dir, name);
}

static bool put(HANDLE h, const void *p, DWORD n) {
    DWORD w = 0;
    return WriteFile(h, p, n, &w, NULL) && w == n;
}

bool arc_journal_save(const wchar_t *path, bool publishing, const wchar_t *const *temps,
                      const wchar_t *const *finals, int count) {
    wchar_t *tmp = malloc(JLONG * sizeof *tmp);
    if (!tmp) return false;
    swprintf(tmp, JLONG, L"%ls.new", path);
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_WRITE_THROUGH, NULL);
    if (h == INVALID_HANDLE_VALUE) { free(tmp); return false; }
    uint32_t state = publishing ? 2 : 1, n = (uint32_t)count;
    bool ok = put(h, "CONQARC1", 8) && put(h, &state, 4) && put(h, &n, 4);
    for (int i = 0; ok && i < count; i++) {
        const wchar_t *s[2] = { temps[i], finals[i] ? finals[i] : L"" };
        for (int k = 0; ok && k < 2; k++) {
            uint32_t len = (uint32_t)wcslen(s[k]);
            ok = put(h, &len, 4) && put(h, s[k], len * (DWORD)sizeof(wchar_t));
        }
    }
    ok = ok && FlushFileBuffers(h);
    CloseHandle(h);
    ok = ok && MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(tmp);
    free(tmp);
    return ok;
}

bool arc_journal_write(const wchar_t *journal_dir, uint32_t job_id, bool publishing, const wchar_t *const *temps,
                       const wchar_t *const *finals, int count) {
    wchar_t path[MAX_PATH * 2];
    CreateDirectoryW(journal_dir, NULL);
    arc_journal_path(journal_dir, job_id, path, MAX_PATH * 2);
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

/* Handles one journal file and deletes it. false: it is not a journal (or it could not be read). */
static bool recover_file(const wchar_t *path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    uint8_t *buf = NULL;
    DWORD got = 0;
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart >= 16 && sz.QuadPart < (64 << 20) &&
              (buf = malloc((size_t)sz.QuadPart)) && ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL) &&
              got == (DWORD)sz.QuadPart && !memcmp(buf, "CONQARC1", 8);
    CloseHandle(h);
    wchar_t *lt = malloc(JLONG * sizeof *lt), *lf = malloc(JLONG * sizeof *lf);
    if (ok && lt && lf) {
        uint32_t state, n;
        memcpy(&state, buf + 8, 4);
        memcpy(&n, buf + 12, 4);
        const uint8_t *p = buf + 16, *end = buf + got;
        for (uint32_t i = 0; i < n; i++) {
            wchar_t *temp = get_str(&p, end), *final = temp ? get_str(&p, end) : NULL;
            if (!temp || !final) { free(temp); break; }
            jlong(lt, JLONG, temp);
            jlong(lf, JLONG, final);
            if (state == 2 && final[0]) {
                /* publishing: the output was verified; finish the rename if it is not done */
                if (GetFileAttributesW(lt) != INVALID_FILE_ATTRIBUTES) {
                    SetFileAttributesW(lf, FILE_ATTRIBUTE_NORMAL);
                    SetFileAttributesW(lt, FILE_ATTRIBUTE_NORMAL);
                    MoveFileExW(lt, lf, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
                }
            } else {
                SetFileAttributesW(lt, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(lt);
            }
            free(temp);
            free(final);
        }
        DeleteFileW(path);
    }
    free(lt);
    free(lf);
    free(buf);
    return ok;
}

int arc_recover(const wchar_t *journal_dir) {
    if (!journal_dir) return 0;
    wchar_t pattern[MAX_PATH * 2];
    jjoin(pattern, MAX_PATH * 2, journal_dir, L"conq-*.job");
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE) return 0;
    int handled = 0;
    do {
        wchar_t path[MAX_PATH * 2];
        jjoin(path, MAX_PATH * 2, journal_dir, fd.cFileName);
        if (recover_file(path)) handled++;
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return handled;
}

int arc_recover_job(const wchar_t *journal_dir, uint32_t job_id) {
    if (!journal_dir) return 0;
    wchar_t path[MAX_PATH * 2];
    arc_journal_path(journal_dir, job_id, path, MAX_PATH * 2);
    return recover_file(path) ? 1 : 0;
}
