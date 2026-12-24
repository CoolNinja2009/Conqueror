/* image_remote.c: see image_remote.h. */
#include "image_remote.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "util.h"
#include "plat/plat_file.h"
#include "plat/plat_hash.h"

#define INDEX "index.json"
#define INDEX_MOST (16u << 20)

typedef struct File { char name[256]; uint64_t size, written; int parts; char (*sha)[65]; } File;
typedef struct Index { uint32_t part; int n; File f[RI_FILES]; } Index;

static void index_free(Index *x) {
    for (int i = 0; x && i < x->n; i++) free(x->f[i].sha);
    free(x);
}
static bool fail(RiJob *j, const char *text) {
    if (!j->error[0]) snprintf(j->error, sizeof j->error, "%s", text);
    return false;
}
static bool fail_far(RiJob *j, int code, const RemoteError *e) {
    return fail(j, e->message[0] ? e->message : remote_error_text(code));
}
static bool stopped(RiJob *j) { return plat_atomic_get(&j->stop) != 0; }
static void add(RiJob *j, uint64_t n) { plat_atomic_add64(&j->done, (int64_t)n); }

static void sha_text(PlatHash *h, char out[65]) {
    uint8_t d[32] = { 0 };
    if (!h || plat_hash_finish(h, d, 32) != 32) { out[0] = 0; return; }
    for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", d[i]);
}
static bool sha_of(const void *data, size_t n, char out[65]) {
    PlatHash *h = plat_hash_new(PLAT_HASH_SHA256);
    if (h && !plat_hash_add(h, data, n)) { plat_hash_free(h); h = NULL; }
    sha_text(h, out);
    plat_hash_free(h);
    return out[0] != 0;
}

/* "NUL", "com1.img": Windows opens a device in place of a file with such a name. */
static bool device(const char *s) {
    char w[5] = "";
    size_t n = strcspn(s, ".");
    while (n && s[n - 1] == ' ') n--;
    if (n < 3 || n > 4) return false;
    for (size_t i = 0; i < n; i++) w[i] = (char)(s[i] >= 'a' && s[i] <= 'z' ? s[i] - 32 : s[i]);
    if (n == 3) return !strcmp(w, "CON") || !strcmp(w, "PRN") || !strcmp(w, "AUX") || !strcmp(w, "NUL");
    return (!strncmp(w, "COM", 3) || !strncmp(w, "LPT", 3)) && w[3] >= '0' && w[3] <= '9';
}
/* A name from another computer must stay in the folder that the user chose. */
static bool name_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n > 240 || s[n - 1] == '.' || s[n - 1] == ' ' || !strcmp(s, INDEX)) return false;
    for (const char *c = s; *c; c++) if ((unsigned char)*c < 32 || strchr("\\/:*?\"<>|", *c)) return false;
    if (n > 7 && !strcmp(s + n - 7, ".cqpart")) return false;          /* a file of a download in work */
    return !device(s);
}
/* One file for Windows. The other system can have both, but then not both can go to this PC. */
static bool same_name(const char *a, const char *b) {
    wchar_t x[256], y[256];
    return !strcmp(a, b) || (w_from_u8(x, 256, a, -1) > 0 && w_from_u8(y, 256, b, -1) > 0 && !_wcsicmp(x, y));
}
static const char *leaf(const char *path) {
    const char *s = path + strlen(path);
    while (s > path && s[-1] != '/' && s[-1] != 0x5C) s--;
    return s;
}
static void far_join(char *out, size_t cap, const char *dir, const char *name) {
    size_t n = strlen(dir);
    snprintf(out, cap, "%s%s%s", dir, n && dir[n - 1] == '/' ? "" : "/", name);
}
static void part_name(char *out, size_t cap, const char *folder, int file, int part) {
    char n[32];
    snprintf(n, sizeof n, "f%02d-p%06d", file, part);
    far_join(out, cap, folder, n);
}
static int parts_of(uint64_t size, uint32_t part) { return size ? (int)((size + part - 1) / part) : 0; }
static uint32_t part_len(const File *f, uint32_t part, int k) {
    uint64_t left = f->size - (uint64_t)k * part;
    return (uint32_t)(left < part ? left : part);
}

/* ---- remote reads and writes --------------------------------------------------------------------------------------------------- */

typedef struct Sink { RiJob *j; PlatHash *h; uint8_t *out; uint64_t n, most; } Sink;
static bool sink(const void *data, uint32_t n, uint64_t offset, void *user) {
    Sink *s = user;
    (void)offset;
    if (stopped(s->j) || n > s->most - s->n || (s->h && !plat_hash_add(s->h, data, n))) return false;
    if (s->out) memcpy(s->out + s->n, data, n);
    s->n += n;
    add(s->j, n);
    return true;
}
/* The SHA-256 of a remote part of len bytes. out: its bytes, or NULL. */
static bool far_sha(const RiFar *far, RiJob *j, const char *path, uint32_t len, uint8_t *out, char sha[65]) {
    RemoteError e = { 0 };
    Sink s = { j, plat_hash_new(PLAT_HASH_SHA256), out, 0, len };
    int rc = s.h ? far->read(far->ctx, path, 0, len, sink, &s, &e) : REMOTE_E_NO_MEMORY;
    sha_text(rc == REMOTE_OK && s.n == len ? s.h : NULL, sha);
    plat_hash_free(s.h);
    if (rc != REMOTE_OK && !stopped(j)) return fail_far(j, rc, &e);
    return sha[0] != 0 || stopped(j) || fail(j, "The file at the remote location is shorter than it must be.");
}
static bool far_put(const RiFar *far, RiJob *j, const char *path, const uint8_t *data, uint32_t n) {
    uint64_t at = 0;
    int again = 0;
    for (;;) {
        RemoteError e = { 0 };
        uint32_t k = n - (uint32_t)at < REMOTE_CHUNK ? n - (uint32_t)at : REMOTE_CHUNK;
        uint8_t flags = (uint8_t)((at == 0 ? REMOTE_W_BEGIN : 0) | (at + k == n ? REMOTE_W_END : 0));
        uint64_t size = 0;
        if (stopped(j)) return false;
        int rc = far->write(far->ctx, path, at, flags, data + at, k, &size, &e);
        if (rc != REMOTE_OK) return fail_far(j, rc, &e);
        if (size == at + k) { add(j, k); at += k; if (flags & REMOTE_W_END) return true; continue; }
        if (size > n || ++again > 3) return fail(j, "The remote location didn't take the file.");
        at = size;
    }
}

/* ---- the index ----------------------------------------------------------------------------------------------------------------- */

static char *index_text(const Index *x) {
    size_t cap = 200;
    for (int i = 0; i < x->n; i++) cap += 600 + (size_t)x->f[i].parts * 68;
    char *s = malloc(cap);
    if (!s) return NULL;
    size_t n = (size_t)snprintf(s, cap, "{\"conqueror_remote_image\":1,\"part\":%u,\"files\":[", x->part);
    for (int i = 0; i < x->n; i++) {
        const File *f = &x->f[i];
        n += (size_t)snprintf(s + n, cap - n, "%s{\"name\":\"%s\",\"size\":\"%llu\",\"parts\":[", i ? "," : "", f->name, (unsigned long long)f->size);
        for (int k = 0; k < f->parts; k++) n += (size_t)snprintf(s + n, cap - n, "%s\"%s\"", k ? "," : "", f->sha[k]);
        n += (size_t)snprintf(s + n, cap - n, "]}");
    }
    snprintf(s + n, cap - n, "]}");
    return s;
}
static bool hex64(const char *s) {
    if (!s || strlen(s) != 64) return false;
    for (; *s; s++) if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f'))) return false;
    return true;
}
static Index *index_read(const char *text, size_t len) {
    JsonNode *o = json_parse(text, len);
    Index *x = calloc(1, sizeof *x);
    const JsonNode *files = json_get(o, "files");
    double part = json_get_num(o, "part", 0);
    bool ok = o && x && json_get_num(o, "conqueror_remote_image", 0) == 1 && files && files->type == JSON_ARRAY && files->count > 0 && files->count <= RI_FILES && part >= 16 && part <= (64u << 20);
    if (ok) x->part = (uint32_t)part;
    for (const JsonNode *n = ok ? files->child : NULL; ok && n; n = n->next) {
        File *f = &x->f[x->n];
        const char *name = json_get_str(n, "name"), *size = json_get_str(n, "size");
        const JsonNode *p = json_get(n, "parts");
        ok = name && name_ok(name) && size && *size && strlen(size) < 16 && strspn(size, "0123456789") == strlen(size) && p && p->type == JSON_ARRAY;
        if (!ok) break;
        snprintf(f->name, sizeof f->name, "%s", name);
        for (const char *c = size; *c; c++) f->size = f->size * 10 + (uint64_t)(*c - '0');
        ok = f->size / x->part < RI_PARTS && p->count == parts_of(f->size, x->part);
        for (int i = 0; ok && i < x->n; i++) ok = !same_name(x->f[i].name, f->name);
        f->parts = ok ? p->count : 0;
        f->sha = ok ? calloc((size_t)f->parts + 1, sizeof *f->sha) : NULL;
        x->n++;
        ok = ok && f->sha;
        int k = 0;
        for (const JsonNode *h = ok ? p->child : NULL; ok && h; h = h->next, k++) {
            ok = hex64(json_str(h));
            if (ok) memcpy(f->sha[k], json_str(h), 65);
        }
    }
    json_free(o);
    if (ok) return x;
    index_free(x);
    return NULL;
}
/* NULL with no error: no index is there. */
static Index *index_get(const RiFar *far, RiJob *j, const char *path) {
    uint64_t size = 0;
    bool folder = false;
    RemoteError e = { 0 };
    int rc = far->stat(far->ctx, path, &size, &folder, &e);
    if (rc == REMOTE_E_NOT_FOUND) return NULL;
    if (rc != REMOTE_OK) { fail_far(j, rc, &e); return NULL; }
    char *s = size && size <= INDEX_MOST && !folder ? malloc((size_t)size + 1) : NULL, sha[65];
    Index *x = NULL;
    int64_t before = plat_atomic_get64(&j->done);
    if (s && far_sha(far, j, path, (uint32_t)size, (uint8_t *)s, sha) && sha[0]) { s[size] = 0; x = index_read(s, (size_t)size); }
    plat_atomic_add64(&j->done, before - plat_atomic_get64(&j->done));       /* the index is not a part of the image */
    free(s);
    if (!x && !stopped(j)) fail(j, "The list of the parts at the remote location is damaged.");
    return x;
}

/* ---- up -------------------------------------------------------------------------------------------------------------------------- */

static bool file_part(const char *path, uint64_t offset, uint8_t *buf, uint32_t n) {
    wchar_t *w = w_dup_u8(path);
    PlatFile *f = w ? plat_file_open(w, PLAT_OPEN_READ | PLAT_SHARE_ALL) : NULL;
    uint32_t got = 0, all = 0;
    while (f && all < n && plat_file_read_at(f, offset + all, buf + all, n - all, &got) && got) all += got;
    if (f) plat_file_close(f);
    free(w);
    return all == n;
}
static bool file_facts(const char *path, uint64_t *size, uint64_t *written) {
    wchar_t *w = w_dup_u8(path);
    PlatStat s = { 0 };
    bool ok = w && plat_stat(w, &s) && !(s.attrs & PLAT_ATTR_DIRECTORY);
    free(w);
    if (ok) { *size = s.size; *written = s.written; }
    return ok;
}
/* One part: it is up and right after this. want: the hash that an index at the location has for it, or NULL. */
static bool part_up(const RiFar *far, RiJob *j, const char *path, const uint8_t *data, uint32_t n, const char *sha, const char *want, uint8_t *back) {
    uint64_t size = 0;
    bool folder = false;
    RemoteError e = { 0 };
    char got[65];
    if (want && strcmp(want, sha)) return fail(j, "Another image with this name is at the location. Choose another folder.");
    int rc = far->stat(far->ctx, path, &size, &folder, &e);
    if (rc != REMOTE_OK && rc != REMOTE_E_NOT_FOUND) return fail_far(j, rc, &e);
    if (rc == REMOTE_OK && size == n && !folder) {
        if (!far_sha(far, j, path, n, back, got) || stopped(j)) return false;
        if (!strcmp(got, sha)) { add(j, n); return true; }           /* it is there: it counts as sent too */
    }
    for (int tries = 0; tries < 2; tries++) {
        if (!far_put(far, j, path, data, n)) return false;
        if (!far_sha(far, j, path, n, back, got) || stopped(j)) return false;
        if (!strcmp(got, sha)) return true;
    }
    return fail(j, "A part is different at the remote location after the copy. Nothing on this PC changed.");
}
bool ri_up(const RiFar *far, const char *const *files, int n, const char *dir, RiJob *j) {
    uint32_t part = j->part ? j->part : RI_PART;
    char folder[2400], path[2500], sha[65];
    j->error[0] = 0;
    j->removed = false;
    if (n < 1 || n > RI_FILES) return fail(j, "Choose the files of one image.");
    Index *x = calloc(1, sizeof *x), *old = NULL;
    uint8_t *buf = malloc(part), *back = NULL;
    bool ok = x && buf;
    if (ok) x->part = part;
    int64_t total = 0;
    for (int i = 0; ok && i < n; i++) {
        File *f = &x->f[x->n];
        const char *name = leaf(files[i]);
        if (!name_ok(name)) { ok = fail(j, "This name can't go to a remote location."); break; }
        for (int k = 0; k < i; k++) if (same_name(x->f[k].name, name)) ok = fail(j, "Two files have the same name.");
        if (ok && !file_facts(files[i], &f->size, &f->written)) ok = fail(j, "A file of the image isn't there.");
        if (!ok) break;
        snprintf(f->name, sizeof f->name, "%s", name);
        if (f->size / part >= RI_PARTS) { ok = fail(j, "The image is too large for this."); break; }
        f->parts = parts_of(f->size, part);
        f->sha = calloc((size_t)f->parts + 1, sizeof *f->sha);
        x->n++;
        ok = f->sha != NULL;
        total += (int64_t)f->size * 2;
    }
    plat_atomic_set64(&j->total, total);
    plat_atomic_set64(&j->done, 0);
    if (ok) {
        RemoteError e = { 0 };
        char name[300];
        snprintf(name, sizeof name, "%s" RI_SUFFIX, x->f[0].name);
        far_join(folder, sizeof folder, dir, name);
        int rc = far->mkdir(far->ctx, folder, &e);
        if (rc != REMOTE_OK && rc != REMOTE_E_EXISTS) ok = fail_far(j, rc, &e);
    }
    if (ok) {
        far_join(path, sizeof path, folder, INDEX);
        old = index_get(far, j, path);
        ok = !j->error[0] && !stopped(j);
        bool same = !old || (old->part == part && old->n == x->n);
        for (int i = 0; old && same && i < x->n; i++) same = !strcmp(old->f[i].name, x->f[i].name) && old->f[i].size == x->f[i].size;
        if (ok && !same) ok = fail(j, "Another image with this name is at the location. Choose another folder.");
    }
    if (ok) ok = (back = malloc(part)) != NULL;
    for (int i = 0; ok && i < x->n; i++) {
        File *f = &x->f[i];
        for (int k = 0; ok && k < f->parts; k++) {
            uint32_t len = part_len(f, part, k);
            if (stopped(j)) ok = false;
            else if (!file_part(files[i], (uint64_t)k * part, buf, len) || !sha_of(buf, len, sha)) ok = fail(j, "Couldn't read the image on this PC.");
            else {
                memcpy(f->sha[k], sha, 65);
                part_name(path, sizeof path, folder, i, k);
                ok = part_up(far, j, path, buf, len, sha, old ? old->f[i].sha[k] : NULL, back);
            }
        }
    }
    if (ok && !old) {
        char *s = index_text(x), got[65];
        size_t len = s ? strlen(s) : 0;
        int64_t before = plat_atomic_get64(&j->done);
        far_join(path, sizeof path, folder, INDEX);
        ok = s && len <= INDEX_MOST && far_put(far, j, path, (const uint8_t *)s, (uint32_t)len) && far_sha(far, j, path, (uint32_t)len, NULL, got) && sha_of(s, len, sha);
        if (ok && strcmp(got, sha)) ok = fail(j, "The list of the parts is different at the remote location.");
        plat_atomic_add64(&j->done, before - plat_atomic_get64(&j->done));
        free(s);
    }
    ok = ok && !stopped(j);
    if (ok && j->remove_local) {
        /* only files that did not change since the copy began */
        for (int i = 0; ok && i < x->n; i++) {
            uint64_t size = 0, written = 0;
            if (!file_facts(files[i], &size, &written) || size != x->f[i].size || written != x->f[i].written) ok = fail(j, "A file changed during the copy, so it stays on this PC.");
        }
        for (int i = 0; ok && i < x->n; i++) {
            wchar_t *w = w_dup_u8(files[i]);
            if (!w || !plat_delete_file(w)) ok = fail(j, "The copy is at the location, but a file on this PC couldn't be removed.");
            free(w);
        }
        j->removed = ok;
    }
    if (!ok && !j->error[0] && !stopped(j)) fail(j, "Not enough memory.");
    index_free(old);
    index_free(x);
    free(buf);
    free(back);
    return ok;
}

/* ---- down ------------------------------------------------------------------------------------------------------------------------ */

static void local_join(char *out, size_t cap, const char *dir, const char *name, const char *more) {
    size_t n = strlen(dir);
    char sep[2] = { n && (dir[n - 1] == 0x5C || dir[n - 1] == '/') ? 0 : PLAT_SEPC, 0 };
    snprintf(out, cap, "%s%s%s%s", dir, sep, name, more);
}
/* How many parts from the start of the file are right. */
static int good_parts(const char *path, const File *f, uint32_t part, uint8_t *buf, uint64_t size) {
    int k = 0;
    char sha[65];
    for (; k < f->parts; k++) {
        uint32_t len = part_len(f, part, k);
        if ((uint64_t)k * part + len > size || !file_part(path, (uint64_t)k * part, buf, len) || !sha_of(buf, len, sha) || strcmp(sha, f->sha[k])) break;
    }
    return k;
}
bool ri_down(const RiFar *far, const char *folder, const char *to, RiJob *j) {
    char path[2500], at[2400], part_at[2400], sha[65];
    j->error[0] = 0;
    j->first[0] = 0;
    plat_atomic_set64(&j->done, 0);
    plat_atomic_set64(&j->total, 0);
    far_join(path, sizeof path, folder, INDEX);
    Index *x = index_get(far, j, path);
    if (!x) return stopped(j) ? false : fail(j, "There's no full image in this folder. A copy to it may have stopped.");
    uint8_t *buf = malloc(x->part);
    bool ok = buf != NULL;
    uint64_t total = 0, need = 0, avail = 0;
    for (int i = 0; i < x->n; i++) total += x->f[i].size;
    plat_atomic_set64(&j->total, (int64_t)total);
    /* what is here already, and what must come. A file of the user is never written over. */
    for (int i = 0; ok && i < x->n; i++) {
        uint64_t size = 0, written = 0;
        local_join(at, sizeof at, to, x->f[i].name, "");
        local_join(part_at, sizeof part_at, to, x->f[i].name, ".cqpart");
        if (file_facts(at, &size, &written)) {
            if (size != x->f[i].size || good_parts(at, &x->f[i], x->part, buf, size) != x->f[i].parts) ok = fail(j, "Another file with this name is in the folder. Choose another folder.");
        } else need += x->f[i].size - (file_facts(part_at, &size, &written) && size < x->f[i].size ? size : 0);
    }
    wchar_t *w = w_dup_u8(to);
    if (ok && (!w || !plat_disk_space(w, &avail, NULL, NULL))) ok = fail(j, "The folder on this PC isn't there.");
    if (ok && avail < need) ok = fail(j, "There isn't enough free space in this folder.");
    free(w);
    for (int i = 0; ok && i < x->n; i++) {
        File *f = &x->f[i];
        uint64_t size = 0, written = 0;
        local_join(at, sizeof at, to, f->name, "");
        local_join(part_at, sizeof part_at, to, f->name, ".cqpart");
        if (!i) snprintf(j->first, sizeof j->first, "%s", at);
        if (file_facts(at, &size, &written)) { add(j, f->size); continue; }
        int k = file_facts(part_at, &size, &written) ? good_parts(part_at, f, x->part, buf, size) : 0;
        add(j, k == f->parts ? f->size : (uint64_t)k * x->part);
        wchar_t *wp = w_dup_u8(part_at), *wa = w_dup_u8(at);
        PlatFile *out = wp ? plat_file_open(wp, PLAT_OPEN_WRITE | PLAT_OPEN_ALWAYS) : NULL;
        ok = out && wa && plat_file_seek(out, (int64_t)(k == f->parts ? f->size : (uint64_t)k * x->part), PLAT_SEEK_SET, NULL) && plat_file_truncate(out);
        if (!ok) fail(j, "Couldn't write in this folder.");
        for (; ok && k < f->parts; k++) {
            uint32_t len = part_len(f, x->part, k);
            part_name(path, sizeof path, folder, i, k);
            ok = !stopped(j) && far_sha(far, j, path, len, buf, sha) && !stopped(j);
            if (ok && strcmp(sha, f->sha[k])) ok = fail(j, "A part at the remote location is damaged.");
            if (ok && !plat_file_write_all(out, buf, len)) ok = fail(j, "Couldn't write in this folder. Check the free space.");
        }
        ok = ok && plat_file_flush(out);
        if (out) plat_file_close(out);
        if (ok && !plat_move(wp, wa, 0)) ok = fail(j, "Couldn't give the file its name.");
        free(wp);
        free(wa);
    }
    free(buf);
    index_free(x);
    return ok;
}

/* ---- the real location ----------------------------------------------------------------------------------------------------------- */

static int real_stat(void *c, const char *path, uint64_t *size, bool *folder, RemoteError *err) {
    RemoteEntry e = { 0 };
    char name[512];
    int rc = remote_stat(*(const uint32_t *)c, path, &e, name, sizeof name, err);
    if (rc == REMOTE_OK) { *size = e.size; *folder = e.kind == REMOTE_DIR; }
    return rc;
}
static int real_mkdir(void *c, const char *path, RemoteError *err) { return remote_mkdir(*(const uint32_t *)c, path, err); }
static int real_write(void *c, const char *path, uint64_t offset, uint8_t flags, const void *data, uint32_t n, uint64_t *size, RemoteError *err) {
    return remote_write(*(const uint32_t *)c, path, offset, flags, data, n, size, err);
}
static int real_read(void *c, const char *path, uint64_t offset, uint64_t len, RemoteSink s, void *user, RemoteError *err) {
    return remote_read(*(const uint32_t *)c, path, offset, len, s, user, err);
}
static int real_remove(void *c, const char *path, RemoteError *err) { return remote_delete(*(const uint32_t *)c, path, false, err); }
RiFar ri_far(const uint32_t *loc) { return (RiFar){ (void *)loc, real_stat, real_mkdir, real_write, real_read, real_remove }; }
