/* arcpath.c: archive entry path checks. See arcpath.h. */
#include "arcpath.h"
#include <stdlib.h>
#include <string.h>
#include "util.h"
#include "plat/plat.h"

static bool is_sep(wchar_t c) { return plat_is_sep(c); }

/* A drive-relative path such as C:x or C:\x. A lowercase letter before a colon is left to ops_check_name as a
 * name with a colon (a:b); both are refused, this picks the reason the tests ask for. */
static bool drive_at(const wchar_t *s) {
#ifdef _WIN32
    return s && s[0] >= L'A' && s[0] <= L'Z' && s[1] == L':';
#else
    (void)s;
    return false;   /* a colon is a usual character of a name */
#endif
}

ArcPath arc_path_check(const wchar_t *entry, wchar_t *out, size_t cap, OpsName *why) {
    if (why) *why = OPS_NAME_OK;
    if (out && cap) out[0] = 0;
    if (!entry || !entry[0]) return ARC_PATH_EMPTY;
    if (is_sep(entry[0]) || drive_at(entry)) return ARC_PATH_ABSOLUTE;

    size_t len = 0;
    const wchar_t *p = entry;
    while (*p) {
        if (is_sep(*p)) { p++; continue; }
        const wchar_t *start = p;
        while (*p && !is_sep(*p)) p++;
        size_t n = (size_t)(p - start);
        if (n == 1 && start[0] == L'.') continue;
        if (n == 2 && start[0] == L'.' && start[1] == L'.') {
            if (out && cap) out[0] = 0;
            return ARC_PATH_TRAVERSAL;
        }

        wchar_t small[256];
        wchar_t *comp = small;
        if (n >= sizeof small / sizeof small[0]) {
            comp = malloc((n + 1) * sizeof *comp);
            if (!comp) {
                if (why) *why = OPS_NAME_LONG;
                if (out && cap) out[0] = 0;
                return ARC_PATH_BAD_NAME;
            }
        }
        wmemcpy(comp, start, n);
        comp[n] = 0;
        OpsName bad = ops_check_name(comp);
        if (comp != small) free(comp);
        if (bad != OPS_NAME_OK) {
            if (why) *why = bad;
            if (out && cap) out[0] = 0;
            return ARC_PATH_BAD_NAME;
        }

        size_t need = len ? len + 1 + n : n;
        if (need > ARC_PATH_MAX_CHARS || !out || need + 1 > cap) {
            if (out && cap) out[0] = 0;
            return ARC_PATH_TOO_LONG;
        }
        if (len) out[len++] = PLAT_SEP;
        wmemcpy(out + len, start, n);
        len += n;
        out[len] = 0;
    }
    return len ? ARC_PATH_OK : ARC_PATH_EMPTY;
}

/* ---- arc_path_inside ----------------------------------------------------------------------------------------- */

static bool same_text_ci(const wchar_t *a, size_t an, const wchar_t *b, size_t bn) {
    return an == bn && plat_path_equal(a, (int)an, b, (int)bn);
}

static PlatFile *open_existing(const wchar_t *path, wchar_t *api, int api_cap) {
    path_for_api(api, api_cap, path);
    return plat_file_open(api, PLAT_OPEN_ATTRS | PLAT_SHARE_ALL | PLAT_OPEN_DIR);
}

/* A short buffer first, then one for the longest final path the old code took (65536 characters). */
static wchar_t *final_path(PlatFile *h) {
    static const int caps[] = { 512, 65537 };
    for (int i = 0; i < 2; i++) {
        wchar_t *buf = malloc((size_t)caps[i] * sizeof *buf);
        if (!buf) return NULL;
        if (plat_file_final_path(h, buf, caps[i])) return buf;
        free(buf);
    }
    return NULL;
}

/* Trim trailing backslashes, keeping the one in a drive root such as \\?\C:\ so the separator test below works. */
static void trim_final(wchar_t *s) {
    size_t n = wcslen(s);
    while (n > 0 && s[n - 1] == PLAT_SEP) {
        if (n >= 2 && s[n - 2] == L':') break;
        n--;
    }
    s[n] = 0;
}

static bool inside_final(wchar_t *root_final, wchar_t *target_final) {
    trim_final(root_final);
    trim_final(target_final);
    size_t rn = wcslen(root_final), tn = wcslen(target_final);
    if (!rn || tn < rn) return false;
    if (!plat_path_equal(target_final, (int)rn, root_final, (int)rn)) return false;
    if (tn == rn) return true;
    if (root_final[rn - 1] == PLAT_SEP) return true;
    return target_final[rn] == PLAT_SEP;
}

static bool has_parent_component(const wchar_t *s) {
    const wchar_t *p = s;
    while (*p) {
        while (*p && is_sep(*p)) p++;
        const wchar_t *start = p;
        while (*p && !is_sep(*p)) p++;
        if (p - start == 2 && start[0] == L'.' && start[1] == L'.') return true;
    }
    return false;
}

bool arc_path_inside(const wchar_t *root, const wchar_t *rel) {
    if (!root || !root[0] || !rel || !rel[0]) return false;
    if (is_sep(rel[0]) || drive_at(rel) || has_parent_component(rel)) return false;

    size_t rn = wcslen(root);
    wchar_t *rbuf = malloc((rn + 1) * sizeof *rbuf);
    size_t reln = wcslen(rel);
    wchar_t *rrel = malloc((reln + 1) * sizeof *rrel);
    bool ok = false;
    if (!rbuf || !rrel) goto done;
    for (size_t i = 0; i < rn; i++) rbuf[i] = is_sep(root[i]) ? PLAT_SEP : root[i];
    rbuf[rn] = 0;
    while (rn > 0 && rbuf[rn - 1] == PLAT_SEP && !(rn == 3 && rbuf[1] == L':')) rbuf[--rn] = 0;
    if (!rn) goto done;

    for (size_t i = 0; i < reln; i++) rrel[i] = is_sep(rel[i]) ? PLAT_SEP : rel[i];
    rrel[reln] = 0;
    while (reln > 0 && rrel[reln - 1] == PLAT_SEP) rrel[--reln] = 0;
    if (!reln) goto done;

    size_t fn = rn + 1 + reln;
    wchar_t *full = malloc((fn + 1) * sizeof *full);
    wchar_t *cand = malloc((fn + 1) * sizeof *cand);
    wchar_t *api = malloc((fn + 8) * sizeof *api);
    PlatFile *root_h = NULL, *deep_h = NULL;
    bool deep_owned = false, fail_closed = false;
    if (!full || !cand || !api) {
        free(full); free(cand); free(api);
        goto done;
    }
    size_t pos = 0;
    wmemcpy(full, rbuf, rn);
    pos = rn;
    if (full[pos - 1] != PLAT_SEP) full[pos++] = PLAT_SEP;
    wmemcpy(full + pos, rrel, reln);
    pos += reln;
    full[pos] = 0;

    root_h = open_existing(rbuf, api, (int)(fn + 8));
    if (!root_h) {
        free(full); free(cand); free(api);
        goto done;
    }
    wmemcpy(cand, full, pos + 1);
    for (;;) {
        size_t cn = wcslen(cand);
        if (same_text_ci(cand, cn, rbuf, rn)) { deep_h = root_h; deep_owned = false; break; }
        PlatFile *h = open_existing(cand, api, (int)(fn + 8));
        if (h) { deep_h = h; deep_owned = true; break; }
        /* Only a part that isn't there lets us look at its parent. One that is there but won't open (a junction
         * to a missing or unreadable folder) can't be followed, so it can't be shown to stay inside. */
        PlatErr err = plat_last_error();
        if ((err != PLAT_ERR_FILE_NOT_FOUND && err != PLAT_ERR_PATH_NOT_FOUND) ||
            plat_attrs(api) != PLAT_ATTR_INVALID) {
            fail_closed = true;
            break;
        }
        size_t cut = cn;
        while (cut > rn && cand[cut - 1] != PLAT_SEP) cut--;
        if (cut <= rn) wmemcpy(cand, rbuf, rn + 1);
        else {
            size_t new_len = cut - 1;
            if (new_len < rn) new_len = rn;
            cand[new_len] = 0;
        }
        if (wcslen(cand) == rn && !same_text_ci(cand, rn, rbuf, rn)) {
            wmemcpy(cand, rbuf, rn + 1);
        }
    }

    wchar_t *fr = fail_closed ? NULL : final_path(root_h);
    wchar_t *ft = deep_owned ? final_path(deep_h) : fr;
    if (fr && ft) ok = inside_final(fr, ft);
    if (deep_owned) {
        if (ft) free(ft);
        plat_file_close(deep_h);
    }
    if (fr) free(fr);
    plat_file_close(root_h);
    free(full); free(cand); free(api);
done:
    free(rbuf);
    free(rrel);
    return ok;
}
