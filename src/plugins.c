/* plugins.c: plugins (plugins.h; docs/plans/m14-workspaces.md, section 3). No Bare, no Win32.
 *
 * The load reads every file of a plugin into memory, then makes the digest from those bytes. So the review sheet, the
 * trust row, the signature check and each run all use one set of bytes: a file that changes after the load does not
 * run until the next load gives it a new digest, which needs review again (unless a trusted publisher signed it). */
#include "plugins.h"

#include "db.h"
#include "json.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_hash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Plugin *list;
static int count;
static wchar_t folder[PLAT_PATH_MAX];

/* ---- small helpers ------------------------------------------------------------------------------------------------- */

static void say(char *out, int cap, const char *fmt, const char *a) {
    if (out && cap > 0) snprintf(out, (size_t)cap, fmt, a ? a : "");
}

static bool copy_field(char *out, size_t cap, const char *v, bool need) {
    if (!v) { out[0] = 0; return !need; }
    size_t n = strlen(v);
    if ((need && !n) || n >= cap) return false;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)v[i] < 0x20) return false;
    memcpy(out, v, n + 1);
    return true;
}

bool plugins_id_ok(const char *id) {
    if (!id) return false;
    size_t n = strlen(id);
    if (n < 2 || n >= PLUGIN_ID_MAX || id[0] < 'a' || id[0] > 'z') return false;
    for (size_t i = 0; i < n; i++) {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return true;
}

static bool word_ok(const char *w) {   /* a command word: 1 to 32 characters a-z, 0-9 and - */
    if (!w) return false;
    size_t n = strlen(w);
    if (!n || n > 32) return false;
    for (size_t i = 0; i < n; i++) {
        char c = w[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return true;
}

bool plugins_script_name_ok(const char *name) {
    if (!name) return false;
    size_t n = strlen(name);
    if (n < 5 || n >= PLUGIN_SCRIPT_NAME || _stricmp(name + n - 4, ".lua")) return false;
    if (strpbrk(name, "\\/:*?\"<>|") || strstr(name, "..")) return false;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)name[i] < 0x20) return false;
    return true;
}

static bool ext_ok(const char *e) {
    if (!e) return false;
    size_t n = strlen(e);
    if (!n || n > 15) return false;
    for (size_t i = 0; i < n; i++) {
        char c = e[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    }
    return true;
}

/* ---- the manifest -------------------------------------------------------------------------------------------------- */

static bool script_of(const JsonNode *o, char *out, const char *what, char *err, int cap) {
    const char *s = json_get_str(o, "script");
    if (!plugins_script_name_ok(s)) {
        say(err, cap, "The script name of %s must end in .lua and can't have \\, /, : or \"..\".", what);
        return false;
    }
    snprintf(out, PLUGIN_SCRIPT_NAME, "%s", s);
    return true;
}

static const JsonNode *array_of(const JsonNode *root, const char *key, int max, const char *what, char *err, int cap,
                                bool *bad) {
    const JsonNode *a = json_get(root, key);
    if (!a) return NULL;
    if (a->type != JSON_ARRAY) { say(err, cap, "\"%s\" must be a list.", key); *bad = true; return NULL; }
    if (a->count > max) {
        char t[80];
        snprintf(t, sizeof t, "%d %s", max, what);
        say(err, cap, "A plugin can have %s at most.", t);
        *bad = true;
        return NULL;
    }
    return a;
}

bool plugins_parse_manifest(const char *text, size_t len, Plugin *p, char *err, int cap) {
    if (err && cap > 0) err[0] = 0;
    if (len > PLUGIN_MANIFEST_MAX) { say(err, cap, "%s", "The file plugin.json is too big."); return false; }
    JsonNode *root = json_parse(text, len);
    if (!root || root->type != JSON_OBJECT) {
        json_free(root);
        say(err, cap, "%s", "The file plugin.json is not valid JSON.");
        return false;
    }
    bool ok = false, bad = false;
    const char *id = json_get_str(root, "id");
    if (!plugins_id_ok(id)) {
        say(err, cap, "%s", "The id must have 2 to 32 characters a-z, 0-9 and -, and start with a letter.");
        goto done;
    }
    snprintf(p->id, sizeof p->id, "%s", id);
    if (!copy_field(p->name, sizeof p->name, json_get_str(root, "name"), true)) {
        say(err, cap, "%s", "The name must be text of 1 to 80 characters.");
        goto done;
    }
    if (!copy_field(p->version, sizeof p->version, json_get_str(root, "version"), false) ||
        !copy_field(p->publisher, sizeof p->publisher, json_get_str(root, "publisher"), false) ||
        !copy_field(p->description, sizeof p->description, json_get_str(root, "description"), false)) {
        say(err, cap, "%s", "The version, publisher or description is too long or has a control character.");
        goto done;
    }

    const JsonNode *a = array_of(root, "commands", PLUGIN_CMD_MAX, "commands", err, cap, &bad);
    if (bad) goto done;
    for (int i = 0; a && i < a->count; i++) {
        const JsonNode *c = json_at(a, i);
        PluginCommand *pc = &p->cmd[p->ncmd];
        const char *w = json_get_str(c, "word");
        if (!word_ok(w)) { say(err, cap, "%s", "A command word must have 1 to 32 characters a-z, 0-9 and -."); goto done; }
        for (int k = 0; k < p->ncmd; k++)
            if (!strcmp(p->cmd[k].word, w)) { say(err, cap, "The command word \"%s\" is there two times.", w); goto done; }
        snprintf(pc->word, sizeof pc->word, "%s", w);
        if (!copy_field(pc->label, sizeof pc->label, json_get_str(c, "label"), true) ||
            !copy_field(pc->help, sizeof pc->help, json_get_str(c, "help"), false)) {
            say(err, cap, "The label of the command \"%s\" must be text of 1 to 80 characters.", w);
            goto done;
        }
        if (!script_of(c, pc->script, "a command", err, cap)) goto done;
        p->ncmd++;
    }
    a = array_of(root, "columns", PLUGIN_COL_MAX, "columns", err, cap, &bad);
    if (bad) goto done;
    for (int i = 0; a && i < a->count; i++) {
        const JsonNode *c = json_at(a, i);
        PluginColumn *pc = &p->col[p->ncol];
        if (!copy_field(pc->name, sizeof pc->name, json_get_str(c, "name"), true)) {
            say(err, cap, "%s", "A column name must be text of 1 to 40 characters.");
            goto done;
        }
        double w = json_get_num(c, "width", 120);
        pc->width = (float)(w < 60 ? 60 : w > 600 ? 600 : w);
        if (!script_of(c, pc->script, "a column", err, cap)) goto done;
        p->ncol++;
    }
    a = array_of(root, "previewers", PLUGIN_PREV_MAX, "previewers", err, cap, &bad);
    if (bad) goto done;
    for (int i = 0; a && i < a->count; i++) {
        const JsonNode *c = json_at(a, i);
        PluginPreviewer *pv = &p->prev[p->nprev];
        const JsonNode *ex = json_get(c, "extensions");
        if (!ex || ex->type != JSON_ARRAY || !ex->count || ex->count > PLUGIN_EXT_MAX) {
            say(err, cap, "%s", "A previewer must have a list of 1 to 8 extensions.");
            goto done;
        }
        for (int k = 0; k < ex->count; k++) {
            const char *e = json_str(json_at(ex, k));
            if (e && e[0] == '.') e++;
            char low[16] = "";
            if (e && strlen(e) < sizeof low) {
                snprintf(low, sizeof low, "%s", e);
                for (char *q = low; *q; q++) if (*q >= 'A' && *q <= 'Z') *q = (char)(*q - 'A' + 'a');
            }
            if (!ext_ok(low)) { say(err, cap, "%s", "An extension must have 1 to 15 letters or digits, such as \"csv\"."); goto done; }
            snprintf(pv->ext[pv->next++], sizeof pv->ext[0], "%s", low);
        }
        if (!script_of(c, pv->script, "a previewer", err, cap)) goto done;
        p->nprev++;
    }
    a = array_of(root, "sidebar", PLUGIN_SIDE_MAX, "sidebar sections", err, cap, &bad);
    if (bad) goto done;
    for (int i = 0; a && i < a->count; i++) {
        const JsonNode *c = json_at(a, i);
        PluginSide *ps = &p->side[p->nside];
        if (!copy_field(ps->label, sizeof ps->label, json_get_str(c, "label"), true)) {
            say(err, cap, "%s", "A sidebar label must be text of 1 to 60 characters.");
            goto done;
        }
        if (!script_of(c, ps->script, "a sidebar section", err, cap)) goto done;
        p->nside++;
    }
    if (!p->ncmd && !p->ncol && !p->nprev && !p->nside) {
        say(err, cap, "%s", "The plugin adds nothing: it has no commands, columns, previewers or sidebar sections.");
        goto done;
    }
    ok = true;
done:
    json_free(root);
    return ok;
}

/* ---- the digest and the signature ---------------------------------------------------------------------------------- */

static void hex(const unsigned char *b, int n, char *out) {
    static const char d[] = "0123456789abcdef";
    for (int i = 0; i < n; i++) { out[i * 2] = d[b[i] >> 4]; out[i * 2 + 1] = d[b[i] & 15]; }
    out[n * 2] = 0;
}

static bool sha256_hex(const void *data, size_t n, char out[65]) {
    unsigned char h[32];
    PlatHash *ph = plat_hash_new(PLAT_HASH_SHA256);
    bool ok = ph && plat_hash_add(ph, data, n) && plat_hash_finish(ph, h, 32) == 32;
    plat_hash_free(ph);
    if (ok) hex(h, 32, out);
    return ok;
}

static void lower_name(const char *in, char *out, size_t cap) {
    snprintf(out, cap, "%s", in);
    for (char *q = out; *q; q++) if (*q >= 'A' && *q <= 'Z') *q = (char)(*q - 'A' + 'a');
}

static int by_lower(const void *a, const void *b) {
    char x[PLUGIN_SCRIPT_NAME], y[PLUGIN_SCRIPT_NAME];
    lower_name(((const PluginFile *)a)->name, x, sizeof x);
    lower_name(((const PluginFile *)b)->name, y, sizeof y);
    return strcmp(x, y);
}

bool plugins_digest(const PluginFile *files, int n, char out[65]) {
    out[0] = 0;
    if (n < 0 || n > PLUGIN_FILES_MAX) return false;
    PluginFile sorted[PLUGIN_FILES_MAX];
    memcpy(sorted, files, sizeof *files * (size_t)n);
    qsort(sorted, (size_t)n, sizeof *sorted, by_lower);
    size_t cap = (size_t)n * (PLUGIN_SCRIPT_NAME + 100) + 1, len = 0;
    char *text = malloc(cap);
    if (!text) return false;
    text[0] = 0;
    for (int i = 0; i < n; i++) {
        char name[PLUGIN_SCRIPT_NAME], h[65];
        lower_name(sorted[i].name, name, sizeof name);
        if (!sha256_hex(sorted[i].text ? sorted[i].text : "", sorted[i].len, h)) { free(text); return false; }
        len += (size_t)snprintf(text + len, cap - len, "%s\t%zu\t%s\n", name, sorted[i].len, h);
    }
    bool ok = sha256_hex(text, len, out);
    free(text);
    return ok;
}

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

int plugins_base64_decode(const char *t, unsigned char *out, int cap) {
    if (!t) return -1;
    int n = 0, bits = 0;
    unsigned acc = 0;
    bool pad = false;
    for (; *t; t++) {
        if (*t == '=') { pad = true; continue; }
        if (*t == ' ' || *t == '\r' || *t == '\n') continue;
        int v = b64_val(*t);
        if (v < 0 || pad) return -1;
        acc = (acc << 6) | (unsigned)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= cap) return -1;
            out[n++] = (unsigned char)(acc >> bits);
        }
    }
    return n;
}

int plugins_base64_encode(const unsigned char *d, int n, char *out, int cap) {
    static const char a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int k = 0;
    for (int i = 0; i < n; i += 3) {
        unsigned v = (unsigned)d[i] << 16 | (i + 1 < n ? (unsigned)d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        if (k + 4 >= cap) return -1;
        out[k++] = a[v >> 18 & 63];
        out[k++] = a[v >> 12 & 63];
        out[k++] = i + 1 < n ? a[v >> 6 & 63] : '=';
        out[k++] = i + 2 < n ? a[v & 63] : '=';
    }
    out[k] = 0;
    return k;
}

bool plugins_check_sig(const char *text, size_t len, const char *digest, char *publisher, char *key) {
    if (publisher) publisher[0] = 0;
    if (key) key[0] = 0;
    JsonNode *root = json_parse(text, len);
    const char *pub = json_get_str(root, "publisher"), *k = json_get_str(root, "key"), *sig = json_get_str(root, "signature");
    if (publisher && pub) snprintf(publisher, 81, "%s", pub);
    if (key && k && strlen(k) < 100) snprintf(key, 100, "%s", k);
    unsigned char kb[64], sb[64];
    bool ok = digest && strlen(digest) == 64 && plugins_base64_decode(k, kb, 64) == 64 &&
              plugins_base64_decode(sig, sb, 64) == 64 && plat_sig_verify_p256(kb, digest, 64, sb);
    json_free(root);
    return ok;
}

/* ---- trust in the database ----------------------------------------------------------------------------------------- */

typedef struct TrustRow { char plugin[PLUGIN_ID_MAX], digest[65], how[16]; } TrustRow;
typedef struct TrustRead { TrustRow rows[PLUGIN_MAX * 2]; int n; char keys[64][100]; int nkeys; } TrustRead;

static bool trust_read_job(sqlite3 *db, void *ctx) {
    TrustRead *r = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT plugin, digest, how FROM plugin_trust", -1, &st, NULL) != SQLITE_OK) return false;
    while (sqlite3_step(st) == SQLITE_ROW && r->n < (int)(sizeof r->rows / sizeof r->rows[0])) {
        TrustRow *t = &r->rows[r->n++];
        snprintf(t->plugin, sizeof t->plugin, "%s", (const char *)sqlite3_column_text(st, 0));
        snprintf(t->digest, sizeof t->digest, "%s", (const char *)sqlite3_column_text(st, 1));
        snprintf(t->how, sizeof t->how, "%s", (const char *)sqlite3_column_text(st, 2));
    }
    sqlite3_finalize(st);
    if (sqlite3_prepare_v2(db, "SELECT key FROM plugin_publishers", -1, &st, NULL) != SQLITE_OK) return false;
    while (sqlite3_step(st) == SQLITE_ROW && r->nkeys < 64)
        snprintf(r->keys[r->nkeys++], sizeof r->keys[0], "%s", (const char *)sqlite3_column_text(st, 0));
    sqlite3_finalize(st);
    return true;
}

static void apply_trust(Plugin *p, const TrustRead *r) {
    if (p->state == PLUGIN_ERROR || p->state == PLUGIN_BAD_SIGNATURE) return;
    p->key_trusted = false;
    for (int i = 0; p->sig_ok && i < r->nkeys; i++)
        if (!strcmp(r->keys[i], p->sig_key)) p->key_trusted = true;
    const TrustRow *row = NULL;
    for (int i = 0; i < r->n; i++)
        if (!strcmp(r->rows[i].plugin, p->id)) row = &r->rows[i];
    bool same = row && !strcmp(row->digest, p->digest);
    if (same && !strcmp(row->how, "off")) p->state = PLUGIN_OFF;
    else if (p->key_trusted) p->state = PLUGIN_PUBLISHER;
    else if (same && !strcmp(row->how, "created")) p->state = PLUGIN_CREATED;
    else if (same && (!strcmp(row->how, "version") || !strcmp(row->how, "publisher"))) p->state = PLUGIN_TRUSTED;
    else p->state = PLUGIN_NEEDS_REVIEW;
}

static void reapply_trust(void) {
    TrustRead *r = calloc(1, sizeof *r);
    if (!r) return;
    if (db_call(trust_read_job, r))
        for (int i = 0; i < count; i++) apply_trust(&list[i], r);
    free(r);
}

typedef struct TrustWrite { const char *id, *digest, *how, *key, *publisher; } TrustWrite;

static bool trust_write_job(sqlite3 *db, void *ctx) {
    TrustWrite *w = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "INSERT INTO plugin_trust (plugin, digest, how, updated_at) VALUES (?, ?, ?, ?) "
                               "ON CONFLICT (plugin) DO UPDATE SET digest = excluded.digest, how = excluded.how, "
                               "updated_at = excluded.updated_at", -1, &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, w->id, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, w->digest, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, w->how, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 4, db_now());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (ok && w->key) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO plugin_publishers (key, name, added_at) VALUES (?, ?, ?)", -1,
                               &st, NULL) != SQLITE_OK)
            return false;
        sqlite3_bind_text(st, 1, w->key, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, w->publisher ? w->publisher : "", -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 3, db_now());
        ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
    }
    return ok;
}

static Plugin *find_mut(const char *id) {
    for (int i = 0; id && i < count; i++)
        if (!strcmp(list[i].id, id)) return &list[i];
    return NULL;
}

static bool write_trust(const char *id, const char *digest, const char *how, bool publisher) {
    Plugin *p = find_mut(id);
    if (!p || !digest || strcmp(p->digest, digest) || p->state == PLUGIN_ERROR || p->state == PLUGIN_BAD_SIGNATURE)
        return false;
    if (publisher && !p->sig_ok) return false;
    TrustWrite w = { id, digest, how, publisher ? p->sig_key : NULL, p->sig_publisher };
    if (!db_call(trust_write_job, &w)) return false;
    reapply_trust();
    return true;
}

bool plugins_trust(const char *id, const char *digest, bool publisher) {
    return write_trust(id, digest, publisher ? "publisher" : "version", publisher);
}
bool plugins_turn_off(const char *id, const char *digest) { return write_trust(id, digest, "off", false); }
bool plugins_mark_created(const char *id, const char *digest) { return write_trust(id, digest, "created", false); }

static bool forget_job(sqlite3 *db, void *ctx) {
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "DELETE FROM plugin_publishers WHERE key = ?", -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, ctx, -1, SQLITE_STATIC);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool plugins_forget_publisher(const char *key) {
    if (!key || !key[0] || !db_call(forget_job, (void *)key)) return false;
    reapply_trust();
    return true;
}

typedef struct AcceptCtx { const char *id, *word, *digest; bool found; } AcceptCtx;

static bool accepted_job(sqlite3 *db, void *ctx) {
    AcceptCtx *a = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM plugin_accepted WHERE plugin = ? AND command = ? AND digest = ?", -1, &st,
                           NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, a->id, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, a->word, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, a->digest, -1, SQLITE_STATIC);
    a->found = sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
    return true;
}

bool plugins_accepted(const char *id, const char *word, const char *digest) {
    AcceptCtx a = { id, word, digest, false };
    return id && word && digest && db_call(accepted_job, &a) && a.found;
}

static bool accept_job(sqlite3 *db, void *ctx) {
    AcceptCtx *a = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO plugin_accepted (plugin, command, digest) VALUES (?, ?, ?)", -1,
                           &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, a->id, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, a->word, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, a->digest, -1, SQLITE_STATIC);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

void plugins_accept(const char *id, const char *word, const char *digest) {
    AcceptCtx a = { id, word, digest, false };
    if (id && word && digest) db_call(accept_job, &a);
}

/* ---- the load ------------------------------------------------------------------------------------------------------ */

static void plugin_release(Plugin *p) {
    for (int i = 0; i < p->nfiles; i++) free(p->files[i].text);
    p->nfiles = 0;
}

static char *read_file(const wchar_t *path, size_t max, size_t *len, bool *too_big) {
    *len = 0;
    *too_big = false;
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_READ);
    if (!f) return NULL;
    uint64_t size = 0;
    char *buf = NULL;
    if (plat_file_size(f, &size)) {
        if (size > max) *too_big = true;
        else if ((buf = malloc((size_t)size + 1)) != NULL) {
            if (plat_file_read_all(f, buf, (size_t)size)) { buf[size] = 0; *len = (size_t)size; }
            else { free(buf); buf = NULL; }
        }
    }
    plat_file_close(f);
    return buf;
}

static bool has_file(const Plugin *p, const char *name) {
    for (int i = 0; i < p->nfiles; i++)
        if (!_stricmp(p->files[i].name, name)) return true;
    return false;
}

/* Reads one plugin folder into p. A problem sets PLUGIN_ERROR and the reason. */
static void read_plugin(const wchar_t *dir, Plugin *p, bool (*taken)(const char *)) {
    char *sig = NULL;
    size_t sig_len = 0;
    PlatDir *d = plat_dir_open(dir, 0);
    PlatDirEntry e;
    while (d && plat_dir_next(d, &e)) {
        if (e.attrs & PLAT_ATTR_DIRECTORY) continue;
        char name[PLUGIN_SCRIPT_NAME];
        if (u8_from_w(name, sizeof name, e.name, -1) <= 0) continue;
        bool manifest = !_stricmp(name, "plugin.json"), is_sig = !_stricmp(name, "plugin.sig");
        if (!manifest && !is_sig && !plugins_script_name_ok(name)) continue;
        wchar_t path[PLAT_PATH_MAX];
        if (!path_join(path, PLAT_PATH_MAX, dir, e.name)) continue;
        size_t len = 0;
        bool big = false;
        char *text = read_file(path, manifest || is_sig ? PLUGIN_MANIFEST_MAX : 256 * 1024, &len, &big);
        if (!text) {
            if (p->state != PLUGIN_ERROR) {
                p->state = PLUGIN_ERROR;
                snprintf(p->error, sizeof p->error, big ? "The file %s is too big." : "Conqueror can't read the file %s.", name);
            }
            continue;
        }
        if (is_sig) { free(sig); sig = text; sig_len = len; continue; }
        if (p->nfiles == PLUGIN_FILES_MAX) {
            free(text);
            if (p->state != PLUGIN_ERROR) {
                p->state = PLUGIN_ERROR;
                snprintf(p->error, sizeof p->error, "A plugin can have %d files at most.", PLUGIN_FILES_MAX);
            }
            continue;
        }
        PluginFile *f = &p->files[p->nfiles++];
        snprintf(f->name, sizeof f->name, "%s", name);
        f->text = text;
        f->len = len;
    }
    if (d) plat_dir_close(d);
    qsort(p->files, (size_t)p->nfiles, sizeof p->files[0], by_lower);
    if (!plugins_digest(p->files, p->nfiles, p->digest) && p->state != PLUGIN_ERROR) {
        p->state = PLUGIN_ERROR;
        snprintf(p->error, sizeof p->error, "Conqueror can't make the digest of the files.");
    }
    if (sig) {
        p->has_sig = true;
        p->sig_ok = p->digest[0] && plugins_check_sig(sig, sig_len, p->digest, p->sig_publisher, p->sig_key);
        free(sig);
    }
    if (p->state == PLUGIN_ERROR) return;
    const PluginFile *man = NULL;
    for (int i = 0; i < p->nfiles; i++)
        if (!_stricmp(p->files[i].name, "plugin.json")) man = &p->files[i];
    if (!man) { p->state = PLUGIN_ERROR; snprintf(p->error, sizeof p->error, "The folder has no plugin.json."); return; }
    char err[300];
    if (!plugins_parse_manifest(man->text, man->len, p, err, sizeof err)) {
        p->state = PLUGIN_ERROR;
        snprintf(p->error, sizeof p->error, "%s", err);
        return;
    }
    for (int i = 0; i < p->ncmd + p->ncol + p->nprev + p->nside; i++) {
        const char *s = i < p->ncmd ? p->cmd[i].script : i < p->ncmd + p->ncol ? p->col[i - p->ncmd].script
                      : i < p->ncmd + p->ncol + p->nprev ? p->prev[i - p->ncmd - p->ncol].script
                                                         : p->side[i - p->ncmd - p->ncol - p->nprev].script;
        if (!has_file(p, s)) {
            p->state = PLUGIN_ERROR;
            snprintf(p->error, sizeof p->error, "The script %s is not in the plugin folder.", s);
            return;
        }
    }
    if (taken && taken(p->id)) {
        p->state = PLUGIN_ERROR;
        snprintf(p->error, sizeof p->error, "\"%s\" is a command of Conqueror. Give the plugin another id.", p->id);
        return;
    }
    if (p->has_sig && !p->sig_ok) {
        p->state = PLUGIN_BAD_SIGNATURE;
        snprintf(p->error, sizeof p->error, "The signature does not match the files. A file changed after the signature.");
    }
}

void plugins_free(void) {
    for (int i = 0; i < count; i++) plugin_release(&list[i]);
    free(list);
    list = NULL;
    count = 0;
}

int plugins_load(const wchar_t *dir, bool (*taken)(const char *word)) {
    plugins_free();
    wcsncpy(folder, dir ? dir : L"", PLAT_PATH_MAX - 1);
    folder[PLAT_PATH_MAX - 1] = 0;
    if (!folder[0]) return 0;
    plat_make_dirs(folder);
    list = calloc(PLUGIN_MAX, sizeof *list);
    if (!list) return 0;
    PlatDir *d = plat_dir_open(folder, 0);
    PlatDirEntry e;
    while (d && plat_dir_next(d, &e) && count < PLUGIN_MAX) {
        if (!(e.attrs & PLAT_ATTR_DIRECTORY) || e.name[0] == L'.') continue;
        wchar_t sub[PLAT_PATH_MAX];
        if (!path_join(sub, PLAT_PATH_MAX, folder, e.name)) continue;
        Plugin *p = &list[count];
        memset(p, 0, sizeof *p);
        u8_from_w(p->folder_name, sizeof p->folder_name, e.name, -1);
        p->state = PLUGIN_NEEDS_REVIEW;
        read_plugin(sub, p, taken);
        if (!p->id[0]) snprintf(p->id, sizeof p->id, "%.32s", p->folder_name);   /* for the sheet only */
        for (int k = 0; k < count && p->state != PLUGIN_ERROR; k++)
            if (!strcmp(list[k].id, p->id)) {
                p->state = PLUGIN_ERROR;
                snprintf(p->error, sizeof p->error, "Another plugin has the id \"%s\".", p->id);
            }
        count++;
    }
    if (d) plat_dir_close(d);
    reapply_trust();
    return count;
}

const wchar_t *plugins_folder(void) { return folder; }
int plugins_count(void) { return count; }
const Plugin *plugins_at(int i) { return i >= 0 && i < count ? &list[i] : NULL; }
const Plugin *plugins_find(const char *id) { return find_mut(id); }

bool plugins_runs(const Plugin *p) {
    return p && (p->state == PLUGIN_TRUSTED || p->state == PLUGIN_PUBLISHER || p->state == PLUGIN_CREATED);
}

const char *plugins_state_word(PluginState s) {
    switch (s) {
    case PLUGIN_NEEDS_REVIEW: return "Needs review";
    case PLUGIN_TRUSTED: return "Trusted";
    case PLUGIN_PUBLISHER: return "Trusted publisher";
    case PLUGIN_CREATED: return "Made here";
    case PLUGIN_OFF: return "Off";
    case PLUGIN_BAD_SIGNATURE: return "Bad signature";
    default: return "Has errors";
    }
}

const char *plugins_script(const Plugin *p, const char *name, size_t *len) {
    for (int i = 0; p && name && i < p->nfiles; i++)
        if (!_stricmp(p->files[i].name, name)) {
            if (len) *len = p->files[i].len;
            return p->files[i].text;
        }
    return NULL;
}

/* ---- :plugin new --------------------------------------------------------------------------------------------------- */

static bool write_text(const wchar_t *dir, const wchar_t *name, const char *text) {
    wchar_t path[PLAT_PATH_MAX];
    if (!path_join(path, PLAT_PATH_MAX, dir, name)) return false;
    PlatFile *f = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
    if (!f) return false;
    bool ok = plat_file_write_all(f, text, strlen(text));
    plat_file_close(f);
    return ok;
}

bool plugins_write_sample(const wchar_t *dir, const char *id, char *why, int cap) {
    if (!plugins_id_ok(id)) {
        say(why, cap, "%s", "The id must have 2 to 32 characters a-z, 0-9 and -, and start with a letter.");
        return false;
    }
    wchar_t wid[PLUGIN_ID_MAX], sub[PLAT_PATH_MAX];
    w_from_u8(wid, PLUGIN_ID_MAX, id, -1);
    if (!dir || !path_join(sub, PLAT_PATH_MAX, dir, wid)) { say(why, cap, "%s", "The plugins folder is not known."); return false; }
    if (plat_attrs(sub) != PLAT_ATTR_INVALID) { say(why, cap, "The folder \"%s\" is in the plugins folder already.", id); return false; }
    if (plat_make_dirs(sub)) { say(why, cap, "%s", "Conqueror can't make the plugin folder."); return false; }
    char manifest[2048];
    snprintf(manifest, sizeof manifest,
             "{\n"
             "  \"id\": \"%s\",\n"
             "  \"name\": \"%s\",\n"
             "  \"version\": \"1.0\",\n"
             "  \"publisher\": \"\",\n"
             "  \"description\": \"A sample plugin. Change its scripts, then review it again.\",\n"
             "  \"commands\": [ { \"word\": \"count\", \"label\": \"Count the selected items\", "
             "\"help\": \"Shows the number and the size of the selected items.\", \"script\": \"count.lua\" } ],\n"
             "  \"columns\": [ { \"name\": \"Age\", \"script\": \"age.lua\", \"width\": 90 } ],\n"
             "  \"previewers\": [ { \"extensions\": [ \"csv\" ], \"script\": \"csv.lua\" } ],\n"
             "  \"sidebar\": [ { \"label\": \"Plugin folders\", \"script\": \"places.lua\" } ]\n"
             "}\n",
             id, id);
    static const char count_lua[] =
        "-- A plugin command. conqueror.items is the selection. A command call goes through the dry run first.\n"
        "local n, size = 0, 0\n"
        "for _, it in ipairs(conqueror.items) do\n"
        "  n = n + 1\n"
        "  size = size + (it.size or 0)\n"
        "end\n"
        "conqueror.notify(string.format(\"%d %s, %.1f MB\", n, n == 1 and \"item\" or \"items\", size / 1e6))\n";
    static const char age_lua[] =
        "-- A plugin column. It gets all items of the folder, and gives the text of each cell with conqueror.put.\n"
        "local now = conqueror.now()\n"
        "for _, it in ipairs(conqueror.items) do\n"
        "  if it.modified then\n"
        "    local days = (now - it.modified) // 86400\n"
        "    conqueror.put(it.path, days == 0 and \"today\" or (days .. \" d\"))\n"
        "  end\n"
        "end\n";
    static const char csv_lua[] =
        "-- A previewer. It gets one file, and gives the text that Quick look shows.\n"
        "local it = conqueror.items[1]\n"
        "local text = conqueror.read(it.path, 65536) or \"\"\n"
        "local rows, cols, out = 0, 0, {}\n"
        "for line in text:gmatch(\"[^\\r\\n]+\") do\n"
        "  rows = rows + 1\n"
        "  local n = select(2, line:gsub(\",\", \",\")) + 1\n"
        "  if n > cols then cols = n end\n"
        "  if rows <= 20 then out[#out + 1] = line end\n"
        "end\n"
        "conqueror.put(\"text\", string.format(\"%d rows, %d columns\\n\\n%s\", rows, cols, table.concat(out, \"\\n\")))\n";
    static const char places_lua[] =
        "-- A sidebar section. It gets the plugin folder as its one item, and gives each entry with conqueror.put.\n"
        "local it = conqueror.items[1]\n"
        "conqueror.put(\"This plugin\", it.path)\n"
        "conqueror.put(\"All plugins\", it.dir)\n";
    bool ok = write_text(sub, L"plugin.json", manifest) && write_text(sub, L"count.lua", count_lua) &&
              write_text(sub, L"age.lua", age_lua) && write_text(sub, L"csv.lua", csv_lua) &&
              write_text(sub, L"places.lua", places_lua);
    if (!ok) say(why, cap, "%s", "Conqueror can't write the files of the plugin.");
    return ok;
}
