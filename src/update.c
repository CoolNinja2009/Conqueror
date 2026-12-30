/* update.c: see update.h. */
#include "update.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "plat/plat.h"
#include "plat/plat_file.h"
#include "plat/plat_hash.h"
#include "plat/plat_http.h"
#include "plat/plat_proc.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include "util.h"

#define TIMEOUT 20000
#define LIST_MAX (4u << 20)
#define SUMS_MAX (256u << 10)

/* ---- the rules ---------------------------------------------------------------------------------------------- */

typedef struct Version { int n[3], stage, stage_n; } Version;   /* stage: 0 alpha, 1 beta, 2 rc, 3 none */

static bool number(const char **p, int *out) {
    if (!isdigit((unsigned char)**p)) return false;
    long v = 0;
    while (isdigit((unsigned char)**p)) {
        v = v * 10 + (*(*p)++ - '0');
        if (v > 1000000) return false;
    }
    *out = (int)v;
    return true;
}

static bool version_read(const char *s, Version *v) {
    memset(v, 0, sizeof *v);
    v->stage = 3;
    if (!s) return false;
    if (*s == 'v') s++;
    for (int i = 0; i < 3; i++) {
        if (i && *s++ != '.') return false;
        if (!number(&s, &v->n[i])) return false;
    }
    if (!*s) return true;
    static const char *const stage[] = { "-alpha", "-beta", "-rc" };
    for (int i = 0; i < 3; i++) {
        size_t n = strlen(stage[i]);
        if (strncmp(s, stage[i], n)) continue;
        s += n;
        v->stage = i;
        return !*s || (*s++ == '.' && number(&s, &v->stage_n) && !*s);
    }
    return false;
}

bool update_version_ok(const char *v) { Version x; return version_read(v, &x); }

int update_version_cmp(const char *a, const char *b) {
    Version x, y;
    bool p = version_read(a, &x), q = version_read(b, &y);
    if (!p || !q) return (int)p - (int)q;
    for (int i = 0; i < 3; i++) if (x.n[i] != y.n[i]) return x.n[i] - y.n[i];
    return x.stage != y.stage ? x.stage - y.stage : x.stage_n - y.stage_n;
}

/* An address below root, without a part that leaves it. */
static bool below(const char *url, const char *root) {
    return url && !strncmp(url, root, strlen(root)) && !strstr(url, "..") && !strpbrk(url, " \"\\\r\n");
}

int update_read(const char *json, size_t len, const char *current, const char *root, UpdateRelease *out) {
    memset(out, 0, sizeof *out);
    JsonNode *list = json_parse(json, len);
    if (!list || list->type != JSON_ARRAY) { json_free(list); return -1; }
    Version mine;
    bool test = version_read(current, &mine) && mine.stage < 3;
    char files[340];
    snprintf(files, sizeof files, "%sreleases/download/", root);
    for (const JsonNode *r = list->child; r; r = r->next) {
        const char *tag = json_get_str(r, "tag_name"), *page = json_get_str(r, "html_url");
        const JsonNode *draft = json_get(r, "draft"), *pre = json_get(r, "prerelease");
        Version v;
        if (!version_read(tag, &v) || (draft && draft->type == JSON_TRUE)) continue;
        if (!test && (v.stage < 3 || (pre && pre->type == JSON_TRUE))) continue;
        const char *plain = *tag == 'v' ? tag + 1 : tag;
        if (update_version_cmp(plain, current) <= 0 || (out->version[0] && update_version_cmp(plain, out->version) <= 0)) continue;
        UpdateRelease u = { 0 };
        snprintf(u.version, sizeof u.version, "%s", plain);
        if (below(page, root)) snprintf(u.page, sizeof u.page, "%s", page);
        snprintf(u.name, sizeof u.name, "Conqueror-%s-setup.exe", plain);
        const JsonNode *assets = json_get(r, "assets");
        for (const JsonNode *a = assets && assets->type == JSON_ARRAY ? assets->child : NULL; a; a = a->next) {
            const char *name = json_get_str(a, "name"), *url = json_get_str(a, "browser_download_url");
            if (!name || !below(url, files) || strlen(url) >= sizeof u.setup) continue;
            if (!strcmp(name, u.name)) snprintf(u.setup, sizeof u.setup, "%s", url);
            else if (!strcmp(name, "SHA256SUMS")) snprintf(u.sums, sizeof u.sums, "%s", url);
        }
        *out = u;
    }
    json_free(list);
    return out->version[0] ? 1 : 0;
}

static int hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

bool update_sum(const char *text, const char *name, uint8_t out[32]) {
    int found = 0;
    size_t want = strlen(name);
    for (const char *p = text; *p;) {
        size_t n = strcspn(p, "\r\n");
        /* "<64 digits>  <name>", or " *<name>" */
        if (n == 66 + want && p[64] == ' ' && (p[65] == ' ' || p[65] == '*') && !memcmp(p + 66, name, want)) {
            bool ok = true;
            for (int i = 0; i < 32 && ok; i++) {
                int a = hex(p[i * 2]), b = hex(p[i * 2 + 1]);
                ok = a >= 0 && b >= 0;
                if (ok) out[i] = (uint8_t)(a << 4 | b);
            }
            if (!ok) return false;
            found++;
        }
        p += n;
        p += strspn(p, "\r\n");
    }
    return found == 1;
}

bool update_file_ok(const wchar_t *path, const uint8_t sum[32]) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_OPEN_SEQUENTIAL);
    if (!f) return false;
    PlatHash *h = plat_hash_new(PLAT_HASH_SHA256);
    enum { N = 1 << 20 };
    char *buf = malloc(N);
    uint8_t got[32];
    bool ok = h && buf;
    for (uint32_t n = 1; ok && n;) {
        ok = plat_file_read(f, buf, N, &n);
        if (ok && n) ok = plat_hash_add(h, buf, n);
    }
    ok = ok && plat_hash_finish(h, got, sizeof got) == 32 && !memcmp(got, sum, 32);
    if (h) plat_hash_free(h);
    free(buf);
    plat_file_close(f);
    return ok;
}

/* The version in "Conqueror-<version>-setup.exe". part: ".part" is after it, so the download is not complete. */
static bool setup_name(const wchar_t *file, char *version, size_t cap, bool *part) {
    static const char head[] = "Conqueror-", tail[] = "-setup.exe";
    char name[200];
    if (wcslen(file) >= 60 || u8_from_w(name, sizeof name, file, -1) <= 0 || strncmp(name, head, sizeof head - 1)) return false;
    char *end = strstr(name, tail);
    if (!end || end < name + sizeof head - 1) return false;
    const char *rest = end + sizeof tail - 1;
    *part = !strcmp(rest, ".part");
    if (*rest && !*part) return false;
    *end = 0;
    snprintf(version, cap, "%s", name + sizeof head - 1);
    return update_version_ok(version);
}

void update_tidy(const wchar_t *folder, const char *keep) {
    PlatDir *d = plat_dir_open(folder, 0);
    PlatDirEntry e;
    while (d && plat_dir_next(d, &e)) {
        char v[48];
        bool part;
        wchar_t path[PLAT_PATH_MAX];
        if ((e.attrs & PLAT_ATTR_DIRECTORY) || !setup_name(e.name, v, sizeof v, &part) || !strcmp(v, keep)) continue;
        if (path_join(path, countof(path), folder, e.name)) plat_delete_file(path);
    }
    if (d) plat_dir_close(d);
}

bool update_waits(const wchar_t *folder, const char *current) {
    PlatDir *d = plat_dir_open(folder, 0);
    PlatDirEntry e;
    bool found = false;
    while (d && !found && plat_dir_next(d, &e)) {
        char v[48];
        bool part;
        found = !(e.attrs & PLAT_ATTR_DIRECTORY) && setup_name(e.name, v, sizeof v, &part) && !part && update_version_cmp(v, current) > 0;
    }
    if (d) plat_dir_close(d);
    return found;
}

/* ---- the worker --------------------------------------------------------------------------------------------- */

static PlatLock lock = PLAT_LOCK_INIT;
static struct {
    char repo[120], current[48], api[300], root[300], agent[80];
    wchar_t folder[PLAT_PATH_MAX], file[PLAT_PATH_MAX];
    void (*wake)(void);
    UpdateInfo info;                /* under lock */
    uint8_t sum[32];
    bool load;
    PlatAtomic cancel;
    PlatThread *thread;
} U;

static void tell(void) { if (U.wake) U.wake(); }

static void set_state(UpdateState s) {
    plat_lock(&lock);
    U.info.state = s;
    plat_unlock(&lock);
    tell();
}

typedef struct Take { PlatFile *f; PlatHttpHead head; bool placed; uint64_t at, told; } Take;

static bool take(void *user, const void *bytes, uint32_t n) {
    Take *t = user;
    if (plat_atomic_get(&U.cancel)) return false;
    if (!t->placed) {
        if (!plat_file_seek(t->f, (int64_t)t->head.from, PLAT_SEEK_SET, NULL)) return false;
        t->at = t->head.from;
        t->placed = true;
    }
    if (!plat_file_write_all(t->f, bytes, n)) return false;
    t->at += n;
    plat_lock(&lock);
    U.info.done = t->at;
    U.info.total = t->head.length;
    plat_unlock(&lock);
    if (t->at - t->told > (2u << 20)) { t->told = t->at; tell(); }
    return true;
}

/* Gets the setup program into U.file. A part of an earlier run continues; its SHA-256 decides at the end. */
static UpdateState load(const UpdateRelease *r) {
    PlatHttpResult sums = { 0 };
    bool ok = plat_http_get(r->sums, U.agent, TIMEOUT, SUMS_MAX, &sums) && sums.status == 200 && sums.body;
    bool listed = ok && update_sum(sums.body, r->name, U.sum);
    free(sums.body);
    if (!ok) return UPDATE_NO_ANSWER;
    if (!listed) return UPDATE_BAD_FILE;

    wchar_t name[120], part[PLAT_PATH_MAX];
    w_from_u8(name, countof(name), r->name, -1);
    plat_make_dir(U.folder);
    if (!path_join(U.file, countof(U.file), U.folder, name) || wcslen(U.file) + 6 > countof(part)) return UPDATE_BAD_FILE;
    if (update_file_ok(U.file, U.sum)) return UPDATE_READY;       /* from an earlier run */
    swprintf(part, countof(part), L"%ls.part", U.file);

    Take t = { .f = plat_file_open(part, PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_OPEN_ALWAYS) };   /* no share: one window loads it */
    if (!t.f) return UPDATE_FOUND;
    uint64_t have = 0;
    plat_file_size(t.f, &have);
    set_state(UPDATE_LOADING);
    bool whole = plat_http_stream(r->setup, U.agent, TIMEOUT, have, NULL, take, &t, &U.cancel, &t.head);
    if (!t.placed && t.head.status == 416) whole = true;           /* all of it was there */
    else if (t.head.status != 200 && t.head.status != 206) whole = false;
    plat_file_flush(t.f);
    plat_file_close(t.f);
    if (!whole) return plat_atomic_get(&U.cancel) ? UPDATE_FOUND : UPDATE_NO_ANSWER;   /* the part stays */
    if (!update_file_ok(part, U.sum)) { plat_delete_file(part); return UPDATE_BAD_FILE; }
    return plat_move(part, U.file, PLAT_MOVE_REPLACE | PLAT_MOVE_WRITE_THROUGH) && update_file_ok(U.file, U.sum) ? UPDATE_READY : UPDATE_BAD_FILE;
}

static unsigned work(void *arg) {
    (void)arg;
    plat_thread_priority(NULL, PLAT_PRIORITY_BACKGROUND_BEGIN);
    char old[80];                   /* the setup program of this version did its work */
    wchar_t name[80], path[PLAT_PATH_MAX];
    snprintf(old, sizeof old, "Conqueror-%s-setup.exe", U.current);
    w_from_u8(name, countof(name), old, -1);
    if (path_join(path, countof(path), U.folder, name)) plat_delete_file(path);
    PlatHttpResult got = { 0 };
    char url[400];
    snprintf(url, sizeof url, "%srepos/%s/releases?per_page=20", U.api, U.repo);
    UpdateState end = UPDATE_NO_ANSWER;
    UpdateRelease r;
    if (plat_http_get(url, U.agent, TIMEOUT, LIST_MAX, &got) && got.status == 200 && got.body) {
        int found = update_read(got.body, got.size, U.current, U.root, &r);
        end = found < 0 ? UPDATE_NO_ANSWER : found ? UPDATE_FOUND : UPDATE_CURRENT;
        plat_lock(&lock);
        U.info.checked = (int64_t)(plat_time_now() / 10000000u) - 11644473600ll;
        if (found > 0) U.info.release = r;
        plat_unlock(&lock);
        if (found >= 0) update_tidy(U.folder, r.version);              /* a release that a newer one replaced, or that is not there now */
        if (found > 0 && U.load && r.setup[0] && r.sums[0]) end = load(&r);
    } else if (got.status == 404) end = UPDATE_NO_RELEASES;
    free(got.body);
    set_state(end);
    return 0;
}

void update_init(const UpdateConfig *c) {
    snprintf(U.repo, sizeof U.repo, "%s", c->repo ? c->repo : "");
    snprintf(U.current, sizeof U.current, "%s", c->current);
    snprintf(U.api, sizeof U.api, "%s", c->api ? c->api : "https://api.github.com/");
    if (c->root) snprintf(U.root, sizeof U.root, "%s", c->root);
    else snprintf(U.root, sizeof U.root, "https://github.com/%s/", U.repo);
    snprintf(U.agent, sizeof U.agent, "Conqueror/%s", U.current);
    wcsncpy(U.folder, c->folder, countof(U.folder) - 1);
    U.wake = c->wake;
}

void update_start(bool want_load) {
    if (!U.repo[0]) return;
    plat_lock(&lock);
    UpdateState s = U.info.state;
    plat_unlock(&lock);
    if (s == UPDATE_CHECKING || s == UPDATE_LOADING || s == UPDATE_READY) return;
    if (U.thread) {
        plat_thread_join(U.thread, PLAT_FOREVER);                  /* it set its last state: it ends now */
        plat_thread_free(U.thread);
    }
    U.load = want_load;
    set_state(UPDATE_CHECKING);
    U.thread = plat_thread_start(work, NULL);
    if (!U.thread) set_state(UPDATE_NO_ANSWER);
}

void update_get(UpdateInfo *out) {
    plat_lock(&lock);
    *out = U.info;
    plat_unlock(&lock);
}

bool update_install(bool relaunch) {
    UpdateInfo i;
    update_get(&i);
    if (i.state != UPDATE_READY || !update_file_ok(U.file, U.sum)) return false;
    wchar_t cmd[PLAT_PATH_MAX + 32];
    swprintf(cmd, countof(cmd), L"\"%ls\" /S%ls", U.file, relaunch ? L" /RELAUNCH" : L"");
    PlatProc *p = plat_proc_start(&(PlatProcSpec){ .exe = U.file, .cmdline = cmd, .cwd = U.folder });
    if (!p) return false;
    plat_proc_free(p);
    return true;
}

void update_quit(void) {
    plat_atomic_set(&U.cancel, 1);
    if (!U.thread) return;
    if (plat_thread_join(U.thread, 1500)) plat_thread_free(U.thread);   /* else the end of the process ends it */
    U.thread = NULL;
}
