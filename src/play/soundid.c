/* soundid.c: see soundid.h. */
#include "soundid.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "opts.h"
#include "store.h"
#include "vis_feed.h"
#include "../covers.h"
#include "../runout.h"
#include "../toolfind.h"
#include "../webget.h"
#include "../plat/plat_file.h"
#include "../plat/plat_launch.h"
#include "../plat/plat_sync.h"
#include "../plat/plat_text.h"

#define KEY_FILE L"acoustid.key"      /* a key that the user accepted on the page */
#define WAIT_FILE L"acoustid.wait"    /* a key that waits for this */
#define PRINT 60000
#define CALL_MS 60000
#define POLLS 600                     /* of 3 seconds: the server tells the end before */
#define API "https://api.acoustid.org/v2/"

bool soundid_on(void) { return acoustid_app_key()[0] && covers_enabled() && !store_is_private(); }

/* ---- the fingerprint ---- */

static struct { PlatLock lock; bool known, fpcalc, can; wchar_t exe[1024]; } F;

bool soundid_can(bool (*stop)(void *), void *ctx) {
    plat_lock(&F.lock);
    if (!F.known) {
        RunOut r = { 0 };
        if (vis_find_ffmpeg(F.exe, 1024)) {
            const wchar_t *args[] = { F.exe, L"-hide_banner", L"-h", L"muxer=chromaprint" };
            RunEnd e = run_output(args, 4, 1 << 16, 15000, stop, ctx, &r);
            F.can = e == RUN_ENDED && r.text && strstr(r.text, "fp_format");
            if (e == RUN_STOPPED) { free(r.text); plat_unlock(&F.lock); return false; }   /* ask again */
        }
        free(r.text);
        if (!F.can) F.can = F.fpcalc = tool_find(L"fpcalc", L"CONQUEROR_FPCALC", F.exe, 1024);
        F.known = true;
    }
    bool can = F.can;
    plat_unlock(&F.lock);
    return can;
}

bool soundid_print(const wchar_t *path, char *out, size_t cap, bool (*stop)(void *), void *ctx) {
    if (!soundid_can(stop, ctx)) return false;
    const wchar_t *ff[] = { F.exe, L"-nostdin", L"-hide_banner", L"-loglevel", L"error", L"-protocol_whitelist", L"file,pipe", L"-i", path, L"-map", L"0:a:0", L"-vn",
                            L"-sn", L"-dn", L"-t", L"120", L"-f", L"chromaprint", L"-fp_format", L"base64", L"-" };
    const wchar_t *fp[] = { F.exe, L"-plain", L"-length", L"120", path };
    RunOut r = { 0 };
    RunEnd e = F.fpcalc ? run_output(fp, 5, PRINT, CALL_MS, stop, ctx, &r) : run_output(ff, (int)(sizeof ff / sizeof *ff), PRINT, CALL_MS, stop, ctx, &r);
    size_t n = r.text ? strcspn(r.text, "\r\n =") : 0;
    bool ok = e == RUN_ENDED && !r.code && n >= 200 && n < cap;
    if (ok) { memcpy(out, r.text, n); out[n] = 0; }
    free(r.text);
    return ok;
}

/* ---- the user key ---- */

static PlatLock key_lock;

static bool key_read(char *key, bool *waits) {
    wchar_t file[PLAT_PATH_MAX];
    key[0] = 0;
    plat_lock(&key_lock);
    char *text = opts_state_file(KEY_FILE, file) ? store_read(file, 256, NULL) : NULL;
    *waits = !text;
    if (!text && opts_state_file(WAIT_FILE, file)) text = store_read(file, 256, NULL);
    plat_unlock(&key_lock);
    if (!text) return false;
    size_t n = strcspn(text, " \r\n");
    text[n] = 0;
    bool ok = acoustid_key_ok(text);
    if (ok) memcpy(key, text, n + 1);
    free(text);
    return ok;
}

/* NULL: no key. */
static void key_write(const char *key, bool waits) {
    wchar_t file[PLAT_PATH_MAX];
    plat_lock(&key_lock);
    for (int i = 0; i < 2; i++) {      /* the key is in one of the two files */
        if (!opts_state_file(i ? WAIT_FILE : KEY_FILE, file)) continue;
        PlatFile *f = key && waits == (i == 1) ? plat_file_open(file, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS) : NULL;
        if (!f) { plat_delete_file(file); continue; }
        plat_make_private(file);
        plat_file_write_all(f, key, strlen(key));
        plat_file_close(f);
    }
    plat_unlock(&key_lock);
}

static WebAnswer post(const char *what, const char *user, const char *body, bool (*stop)(void *), void *ctx, PlatHttpResult *res) {
    char url[96], headers[ACOUSTID_KEY * 2 + 64];
    snprintf(url, sizeof url, API "%s", what);
    snprintf(headers, sizeof headers, "Acoustid-App-Key: %s\r\n%s%s%s", acoustid_app_key(), user ? "Acoustid-User-Key: " : "", user ? user : "", user ? "\r\n" : "");
    return web_post(url, headers, body, 1 << 20, stop, ctx, res);
}

/* What the server says about the key of the user. */
static AidAnswer status(const char *key, AidState *s, bool (*stop)(void *), void *ctx) {
    PlatHttpResult res;
    if (post("user/link_status", key, "format=json", stop, ctx, &res) == WEB_NONE || !res.body) return AID_NOTHING;
    AidAnswer a = acoustid_status_read(res.body, res.size, s);
    free(res.body);
    return a;
}

/* A key that the user accepted. A key that waits gets one question. */
static SoundAnswer user_key(char *key, bool (*stop)(void *), void *ctx) {
    bool waits;
    if (!key_read(key, &waits)) return SOUND_NEEDS_USER;
    if (!waits) return SOUND_FOUND;
    AidState s;
    AidAnswer a = status(key, &s, stop, ctx);
    if (a != AID_OK) return a == AID_NOTHING || a == AID_BUSY ? SOUND_OFFLINE : SOUND_NEEDS_USER;
    if (s == AID_APPROVED) { key_write(key, false); return SOUND_FOUND; }
    if (s != AID_PENDING) key_write(NULL, false);
    return SOUND_NEEDS_USER;
}

SoundAnswer soundid_ask(const wchar_t *path, double length, const char *title, AidFound *out, bool (*stop)(void *), void *ctx) {
    char key[ACOUSTID_KEY];
    *out = (AidFound){ 0 };
    if (!soundid_on() || length < SOUNDID_SHORTEST || !soundid_can(stop, ctx)) return SOUND_NOTHING;
    SoundAnswer u = user_key(key, stop, ctx);
    if (u != SOUND_FOUND) return u;
    char *print = malloc(PRINT), *body = malloc(PRINT * 3 + 200);
    PlatHttpResult res = { 0 };
    SoundAnswer r = SOUND_NOTHING;
    if (print && body && soundid_print(path, print, PRINT, stop, ctx) && acoustid_body(length, print, body, PRINT * 3 + 200)) {
        r = SOUND_OFFLINE;
        if (post("lookup", key, body, stop, ctx, &res) != WEB_NONE && res.body) {
            AidAnswer a = acoustid_read(res.body, res.size, length, title, out);
            AidState s;
            if (a == AID_OK) r = out->match == TAG_NONE ? SOUND_NOTHING : SOUND_FOUND;
            else if ((a == AID_NEEDS_USER || a == AID_BAD_KEY) && status(key, &s, stop, ctx) == AID_OK && s != AID_APPROVED) {
                if (s != AID_PENDING) key_write(NULL, false);   /* the user took the permission back */
                r = SOUND_NEEDS_USER;
            }
            free(res.body);
        }
    }
    free(print);
    free(body);
    return r;
}

/* ---- the connection ---- */

static struct { PlatLock lock; PlatThread *thread; PlatAtomic stop, ended; LinkState state; AidLink link; } C;

static void set_state(LinkState s) {
    plat_lock(&C.lock);
    C.state = s;
    plat_unlock(&C.lock);
}
static bool stopped(void *ctx) { (void)ctx; return plat_atomic_get(&C.stop) != 0; }

static LinkState connect_user(void) {
    PlatHttpResult res;
    AidLink link;
    /* "device" is for the name of the PC, which stays here */
    if (post("user/request_link", NULL, "format=json&device=Conqueror", stopped, NULL, &res) == WEB_NONE || !res.body) return LINK_FAILED;
    AidAnswer a = acoustid_link_read(res.body, res.size, &link);
    free(res.body);
    if (a != AID_OK) return LINK_FAILED;
    key_write(link.key, true);
    plat_lock(&C.lock);
    C.link = link;
    C.state = LINK_WAITS;
    plat_unlock(&C.lock);
    for (int i = 0; i < POLLS; i++) {
        for (int k = 0; k < (plat_test_run() ? 3 : 30); k++) { if (stopped(NULL)) return LINK_NONE; plat_sleep(100); }
        AidState s;
        if (status(link.key, &s, stopped, NULL) != AID_OK || s == AID_PENDING) continue;   /* no answer: the next one can come */
        key_write(s == AID_APPROVED ? link.key : NULL, false);
        return s == AID_APPROVED ? LINK_DONE : s == AID_DECLINED ? LINK_DECLINED : LINK_EXPIRED;
    }
    return LINK_EXPIRED;
}

static unsigned run(void *arg) {
    (void)arg;
    set_state(connect_user());
    plat_atomic_set(&C.ended, 1);
    return 0;
}

void soundid_connect_stop(void) {
    plat_atomic_set(&C.stop, 1);   /* no join: a request can take some seconds, and the window must not wait */
    set_state(LINK_NONE);
}

void soundid_connect(void) {
    if (!soundid_on()) return;
    plat_atomic_set(&C.stop, 0);
    if (C.thread && !plat_atomic_get(&C.ended)) {         /* the one before goes on. It tells its end in run, also when it stops now */
        set_state(C.link.code[0] ? LINK_WAITS : LINK_ASKS);
        return;
    }
    if (C.thread) { plat_thread_join(C.thread, PLAT_FOREVER); plat_thread_free(C.thread); }
    plat_atomic_set(&C.ended, 0);
    C.link = (AidLink){ 0 };
    set_state(LINK_ASKS);
    C.thread = plat_thread_start(run, NULL);
    if (!C.thread) set_state(LINK_FAILED);
}

LinkState soundid_link(char code[24]) {
    plat_lock(&C.lock);
    if (plat_atomic_get(&C.ended) && (C.state == LINK_ASKS || C.state == LINK_WAITS)) C.state = LINK_NONE;   /* it stopped before a new click */
    LinkState s = C.state;
    memcpy(code, C.link.code, sizeof C.link.code);
    plat_unlock(&C.lock);
    return s;
}

void soundid_open_page(void) {
    wchar_t url[200];
    plat_lock(&C.lock);
    bool ok = plat_utf8_to_utf16(C.link.url, -1, url, 200) > 0;
    plat_unlock(&C.lock);
    if (ok && url[0] && !plat_test_run()) plat_launch_open(url, NULL);
}
