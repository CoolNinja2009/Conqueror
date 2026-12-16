/* dirsize.c: recursive folder size scanner. See dirsize.h. */
#include "dirsize.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>
#include "util.h"

#define DIRSIZE_PATH_MAX 32760   /* leaves room for "\*" and the NUL inside the 32,767 limit */
#define DIRSIZE_CHECK_EVERY 256  /* well under the required 1,000 entries */

typedef struct Frame {
    wchar_t *path;
    bool is_root;
} Frame;

static wchar_t *dup_n(const wchar_t *s, size_t n) {
    wchar_t *d = malloc((n + 1) * sizeof *d);
    if (!d) return NULL;
    wmemcpy(d, s, n);
    d[n] = 0;
    return d;
}

/* Absolute \\?\ form (long paths work), backslashes only, trailing backslash removed except for a drive root. */
static wchar_t *to_extended(const wchar_t *root) {
    if (!root || !root[0]) return NULL;
    size_t n = wcslen(root);
    if (n >= DIRSIZE_PATH_MAX) return NULL;
    wchar_t *work = dup_n(root, n);
    if (!work) return NULL;
    for (size_t i = 0; i < n; i++)
        if (work[i] == L'/') work[i] = L'\\';
    wchar_t *out = NULL;
    if (wcsncmp(work, L"\\\\?\\", 4) == 0) {
        out = work;
        work = NULL;
    } else if (work[0] == L'\\' && work[1] == L'\\') {
        size_t len = 8 + (n - 2);   /* "\\?\UNC\" + work+2 */
        out = malloc((len + 1) * sizeof *out);
        if (out) {
            wmemcpy(out, L"\\\\?\\UNC\\", 8);
            wmemcpy(out + 8, work + 2, n - 1);   /* includes the NUL */
        }
    } else if (n >= 3 && iswalpha(work[0]) && work[1] == L':' && work[2] == L'\\') {
        out = malloc((n + 5) * sizeof *out);
        if (out) {
            wmemcpy(out, L"\\\\?\\", 4);
            wmemcpy(out + 4, work, n + 1);
        }
    } else {
        wchar_t *norm = malloc(32768 * sizeof *norm);
        if (norm && path_normalize(norm, 32768, work)) out = to_extended(norm);
        free(norm);
    }
    free(work);
    if (out) {
        size_t on = wcslen(out);
        while (on > 4 && out[on - 1] == L'\\') {
            if (on == 7 && out[5] == L':' && out[6] == L'\\') break;
            out[--on] = 0;
        }
    }
    return out;
}

static bool push_frame(Frame **stack, size_t *count, size_t *cap, wchar_t *path, bool is_root) {
    if (*count == *cap) {
        size_t ncap = *cap ? *cap * 2 : 32;
        Frame *ns = realloc(*stack, ncap * sizeof *ns);
        if (!ns) return false;
        *stack = ns;
        *cap = ncap;
    }
    (*stack)[(*count)++] = (Frame){ path, is_root };
    return true;
}

static void free_frames(Frame *stack, size_t count) {
    for (size_t i = 0; i < count; i++) free(stack[i].path);
}

DirSizeStatus dirsize_scan(const wchar_t *root, volatile LONG *cancel, void (*progress)(const DirSize *, void *),
                           void *ctx, DirSize *out) {
    if (!out) return DIRSIZE_NOT_FOUND;
    memset(out, 0, sizeof *out);

    wchar_t *ext = to_extended(root);
    if (!ext) return DIRSIZE_NOT_FOUND;

    DWORD attrs = GetFileAttributesW(ext);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        free(ext);
        return e == ERROR_ACCESS_DENIED ? DIRSIZE_DENIED : DIRSIZE_NOT_FOUND;
    }
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        free(ext);
        return DIRSIZE_NOT_A_FOLDER;
    }

    DirSize s = { 0, 0, 0, 0, false };
    if (progress) progress(&s, ctx);
    if (cancel && *cancel) {
        free(ext);
        *out = s;
        out->complete = false;
        return DIRSIZE_CANCELLED;
    }

    Frame *stack = NULL;
    size_t count = 0, cap = 0;
    if (!push_frame(&stack, &count, &cap, ext, true)) {
        free(ext);
        s.skipped = 1;
        s.complete = false;
        *out = s;
        return DIRSIZE_OK;
    }

    uint64_t seen = 0;
    uint64_t last = now_ms();
    DirSizeStatus status = DIRSIZE_OK;

    while (count > 0) {
        if (cancel && *cancel) {
            status = DIRSIZE_CANCELLED;
            break;
        }
        Frame fr = stack[--count];
        wchar_t *folder = fr.path;
        if (cancel && *cancel) {
            free(folder);
            status = DIRSIZE_CANCELLED;
            break;
        }

        size_t flen = wcslen(folder);
        bool trail = flen && folder[flen - 1] == L'\\';
        wchar_t *pat = malloc((flen + (trail ? 2 : 3)) * sizeof *pat);
        if (!pat) {
            free(folder);
            s.skipped++;
            s.complete = false;
            continue;
        }
        size_t plen = flen;
        wmemcpy(pat, folder, flen);
        if (!trail) pat[plen++] = L'\\';
        pat[plen++] = L'*';
        pat[plen] = 0;

        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL,
                                    FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) {
            DWORD e = GetLastError();
            free(pat);
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_NO_MORE_FILES) {
                if (!fr.is_root) s.folders++;
            } else if (fr.is_root) {
                free(folder);
                status = DIRSIZE_DENIED;
                break;
            } else {
                s.skipped++;
                s.complete = false;
            }
            free(folder);
            continue;
        }
        if (!fr.is_root) s.folders++;

        bool cancelled_here = false;
        for (;;) {
            if (!(fd.cFileName[0] == L'.' && (fd.cFileName[1] == 0 ||
                  (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0)))) {
                seen++;
                if (seen % DIRSIZE_CHECK_EVERY == 0) {
                    if (cancel && *cancel) {
                        cancelled_here = true;
                        break;
                    }
                    uint64_t t = now_ms();
                    if (progress && t - last >= 100) {
                        DirSize snap = s;
                        snap.complete = false;
                        progress(&snap, ctx);
                        last = now_ms();
                        if (cancel && *cancel) {
                            cancelled_here = true;
                            break;
                        }
                    }
                }
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    /* Links (junctions, directory symlinks, mount points) name another place: not counted. Other
                     * reparse points are the folder itself, such as OneDrive's online-only folders: counted from
                     * their listing, which never downloads a file. dwReserved0 holds the tag. */
                    bool link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                                IsReparseTagNameSurrogate(fd.dwReserved0);
                    if (!link) {
                        size_t nl = wcslen(fd.cFileName);
                        size_t need = flen + (trail ? 0 : 1) + nl;
                        if (need >= DIRSIZE_PATH_MAX) {
                            s.skipped++;
                            s.complete = false;
                        } else {
                            wchar_t *child = malloc((need + 1) * sizeof *child);
                            if (!child) {
                                s.skipped++;
                                s.complete = false;
                            } else {
                                size_t pos = flen;
                                wmemcpy(child, folder, flen);
                                if (!trail) child[pos++] = L'\\';
                                wmemcpy(child + pos, fd.cFileName, nl + 1);
                                if (!push_frame(&stack, &count, &cap, child, false)) {
                                    free(child);
                                    s.skipped++;
                                    s.complete = false;
                                }
                            }
                        }
                    }
                } else {
                    s.bytes += ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
                    s.files++;
                }
            }
            if (cancelled_here) break;
            if (!FindNextFileW(h, &fd)) {
                if (GetLastError() != ERROR_NO_MORE_FILES) {
                    s.skipped++;
                    s.complete = false;
                }
                break;
            }
        }
        FindClose(h);
        free(pat);
        free(folder);
        if (cancelled_here) {
            status = DIRSIZE_CANCELLED;
            break;
        }
    }

    free_frames(stack, count);
    free(stack);
    if (status == DIRSIZE_CANCELLED) {
        s.complete = false;
        *out = s;
        return DIRSIZE_CANCELLED;
    }
    if (status == DIRSIZE_DENIED) {
        memset(out, 0, sizeof *out);
        return DIRSIZE_DENIED;
    }
    s.complete = s.skipped == 0;
    *out = s;
    return DIRSIZE_OK;
}
