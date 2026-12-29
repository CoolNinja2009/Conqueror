/* elevate.c: the command line of the elevated helper (elevate.h). */
#include "elevate.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

static const wchar_t *const op_names[] = { L"copy", L"move", L"recycle", L"delete", L"rename", L"restore", L"clean", L"disks", L"windows" };
#define N_OPS ((int)(sizeof op_names / sizeof op_names[0]))
static const wchar_t *const how_names[] = { L"keep", L"skip", L"replace" };

static bool session(ElevOp op) { return op == ELEV_DISKS || op == ELEV_WINDOWS; }   /* only a pipe name, no paths */

static bool has_target(ElevOp op) {
    return op == ELEV_COPY || op == ELEV_MOVE || op == ELEV_RENAME || op == ELEV_CLEAN || session(op);
}

static bool count_ok(ElevOp op, int n) {
    if (session(op)) return n == 0;
    if (n <= 0) return false;
    if (op == ELEV_RENAME) return n == 1;
    if (op == ELEV_RESTORE) return n % 2 == 0;
    if (op == ELEV_CLEAN) return n <= 2;
    return true;
}

wchar_t *elev_build(const ElevJob *j) {
    if (!j || j->count < 0 || (unsigned)j->op >= (unsigned)N_OPS || (unsigned)j->how > ELEV_REPLACE) return NULL;
    if (has_target(j->op) && (!j->target || !j->target[0])) return NULL;
    if (!count_ok(j->op, j->count)) return NULL;
    size_t cap = 64 + (j->target ? wcslen(j->target) * 2 + 4 : 0);
    for (int i = 0; i < j->count; i++) {
        if (!j->paths[i] || !j->paths[i][0]) return NULL;
        cap += wcslen(j->paths[i]) * 2 + 4;
    }
    if (cap > 32000) return NULL;   /* the longest command line of Windows */
    wchar_t *cmd = malloc(cap * sizeof *cmd);
    if (!cmd) return NULL;
    int n = 0;
    cmd[0] = 0;
    bool ok = win_arg_append(cmd, (int)cap, &n, op_names[j->op]);
    if (has_target(j->op)) ok = ok && win_arg_append(cmd, (int)cap, &n, j->target);
    if (j->op == ELEV_COPY || j->op == ELEV_MOVE) ok = ok && win_arg_append(cmd, (int)cap, &n, how_names[j->how]);
    if (j->op == ELEV_CLEAN) ok = ok && win_arg_append(cmd, (int)cap, &n, j->review ? L"review" : L"safe");
    if (!session(j->op)) ok = ok && win_arg_append(cmd, (int)cap, &n, L"--");
    for (int i = 0; ok && i < j->count; i++) ok = win_arg_append(cmd, (int)cap, &n, j->paths[i]);
    if (!ok) { free(cmd); return NULL; }
    return cmd;
}

void elev_free(ElevJob *j) {
    if (!j) return;
    free(j->target);
    for (int i = 0; j->paths && i < j->count; i++) free(j->paths[i]);
    free(j->paths);
    memset(j, 0, sizeof *j);
}

bool elev_parse(int argc, const wchar_t *const *argv, ElevJob *out) {
    memset(out, 0, sizeof *out);
    if (argc < 2) return false;
    int op = -1;
    for (int i = 0; i < N_OPS; i++)
        if (!wcscmp(argv[0], op_names[i])) op = i;
    if (op < 0) return false;
    out->op = (ElevOp)op;
    int k = 1;
    if (has_target(out->op)) {
        if (!argv[k][0]) return false;
        out->target = w_dup(argv[k++]);
        if (!out->target) return false;
    }
    if (out->op == ELEV_COPY || out->op == ELEV_MOVE) {
        int how = -1;
        for (int i = 0; k < argc && i < 3; i++)
            if (!wcscmp(argv[k], how_names[i])) how = i;
        if (how < 0) { elev_free(out); return false; }
        out->how = (ElevHow)how;
        k++;
    }
    if (out->op == ELEV_CLEAN) {
        bool safe = k < argc && !wcscmp(argv[k], L"safe");
        out->review = k < argc && !wcscmp(argv[k], L"review");
        if (!safe && !out->review) { elev_free(out); return false; }
        k++;
    }
    if (session(out->op)) {
        if (k == argc) return true;
        elev_free(out);
        return false;
    }
    if (k >= argc || wcscmp(argv[k], L"--")) { elev_free(out); return false; }
    k++;
    int count = argc - k;
    if (!count_ok(out->op, count)) { elev_free(out); return false; }
    out->paths = calloc((size_t)count, sizeof *out->paths);
    if (!out->paths) { elev_free(out); return false; }
    for (int i = 0; i < count; i++) {
        if (!argv[k + i][0] || !(out->paths[i] = w_dup(argv[k + i]))) { out->count = i; elev_free(out); return false; }
    }
    out->count = count;
    return true;
}

wchar_t **elev_split(const wchar_t *cmd, int *argc) {
    *argc = 0;
    size_t len = wcslen(cmd);
    wchar_t **list = NULL;
    wchar_t *word = malloc((len + 1) * sizeof *word);
    if (!word) return NULL;
    const wchar_t *p = cmd;
    for (;;) {
        while (*p == L' ' || *p == L'\t') p++;
        if (!*p) break;
        int n = 0;
        bool quoted = false;
        while (*p && (quoted || (*p != L' ' && *p != L'\t'))) {
            int slashes = 0;
            while (*p == L'\\') { slashes++; p++; }
            if (*p == L'"') {
                for (int i = 0; i < slashes / 2; i++) word[n++] = L'\\';
                if (slashes % 2) { word[n++] = L'"'; p++; }
                else if (quoted && p[1] == L'"') { word[n++] = L'"'; p += 2; }   /* "" inside quotes */
                else { quoted = !quoted; p++; }
            } else {
                for (int i = 0; i < slashes; i++) word[n++] = L'\\';
                if (*p && (quoted || (*p != L' ' && *p != L'\t'))) word[n++] = *p++;
            }
        }
        word[n] = 0;
        wchar_t **l = realloc(list, (size_t)(*argc + 1) * sizeof *l);
        wchar_t *w = w_dup(word);
        if (!l || !w) {
            free(w);
            if (l) list = l;
            for (int i = 0; i < *argc; i++) free(list[i]);
            free(list);
            free(word);
            *argc = 0;
            return NULL;
        }
        list = l;
        list[(*argc)++] = w;
    }
    free(word);
    if (!list) list = calloc(1, sizeof *list);
    return list;
}
