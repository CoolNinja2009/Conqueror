/* Plugins: the manifest rules, base64, the digest, trust of a version and Keep off, a change that needs review again,
 * :plugin new, a signature from a key that the test makes (a trusted publisher, an update, a bad signature), an id that
 * is a command already, the dry run acceptance, and the script additions (conqueror.put, conqueror.read and
 * no_commands). Fixtures and state.db are under %TEMP%. */
#include "test.h"
#include "db.h"
#include "plugins.h"
#include "script.h"
#include "plat/plat_hash.h"

#include <stdlib.h>

static wchar_t plug_dir[MAX_PATH * 2];

static bool parse(const char *json, char *err) {
    Plugin p;
    memset(&p, 0, sizeof p);
    return plugins_parse_manifest(json, strlen(json), &p, err, 300);
}

TEST(manifest_rules) {
    char err[300];
    CHECK(parse("{\"id\":\"wc\",\"name\":\"Word count\",\"commands\":[{\"word\":\"count\",\"label\":\"Count\","
                "\"script\":\"count.lua\"}]}", err));
    CHECK(!parse("{\"id\":\"WC\",\"name\":\"x\",\"commands\":[]}", err));                  /* upper case */
    CHECK(strstr(err, "2 to 32") != NULL);
    CHECK(!parse("{\"id\":\"wc\",\"name\":\"x\"}", err));                                    /* adds nothing */
    CHECK(strstr(err, "adds nothing") != NULL);
    CHECK(!parse("{\"id\":\"wc\",\"name\":\"x\",\"columns\":[{\"name\":\"A\",\"script\":\"..\\\\a.lua\"}]}", err));
    CHECK(!parse("{\"id\":\"wc\",\"name\":\"x\",\"columns\":[{\"name\":\"A\",\"script\":\"a.txt\"}]}", err));
    CHECK(!parse("{\"id\":\"wc\",\"name\":\"x\",\"previewers\":[{\"extensions\":[\"c s\"],\"script\":\"a.lua\"}]}", err));
    CHECK(parse("{\"id\":\"wc\",\"name\":\"x\",\"previewers\":[{\"extensions\":[\".CSV\"],\"script\":\"a.lua\"}]}", err));
    CHECK(!parse("{\"id\":\"wc\",\"name\":\"x\",\"commands\":[{\"word\":\"a\",\"label\":\"A\",\"script\":\"a.lua\"},"
                 "{\"word\":\"a\",\"label\":\"B\",\"script\":\"a.lua\"}]}", err));          /* the same word */
    CHECK(!parse("not json", err));
    CHECK(!parse("{\"id\":\"wc\",\"name\":\"x\",\"sidebar\":{}}", err));                     /* not a list */
    Plugin p;
    memset(&p, 0, sizeof p);
    const char *full = "{\"id\":\"tools\",\"name\":\"Tools\",\"version\":\"2.1\",\"publisher\":\"Ana\","
                       "\"columns\":[{\"name\":\"Words\",\"script\":\"w.lua\",\"width\":10}],"
                       "\"previewers\":[{\"extensions\":[\"md\",\"TXT\"],\"script\":\"p.lua\"}],"
                       "\"sidebar\":[{\"label\":\"Projects\",\"script\":\"s.lua\"}]}";
    CHECK(plugins_parse_manifest(full, strlen(full), &p, err, sizeof err));
    CHECK(p.ncol == 1 && p.col[0].width == 60.0f);   /* 60 at least */
    CHECK(p.nprev == 1 && p.prev[0].next == 2 && !strcmp(p.prev[0].ext[1], "txt"));
    CHECK(p.nside == 1 && !strcmp(p.side[0].label, "Projects"));
    CHECK(!strcmp(p.version, "2.1") && !strcmp(p.publisher, "Ana"));
}

TEST(base64) {
    unsigned char data[64], back[64];
    for (int i = 0; i < 64; i++) data[i] = (unsigned char)(i * 37 + 5);
    char text[100];
    CHECK(plugins_base64_encode(data, 64, text, sizeof text) == 88);
    CHECK(plugins_base64_decode(text, back, 64) == 64);
    CHECK(!memcmp(data, back, 64));
    CHECK(plugins_base64_decode("TWFu", back, 64) == 3 && !memcmp(back, "Man", 3));
    CHECK(plugins_base64_decode("TW!u", back, 64) == -1);
}

static void write_file(const wchar_t *rel, const char *text) {
    wchar_t p[MAX_PATH * 2];
    _snwprintf(p, MAX_PATH * 2, L"%ls\\%ls", plug_dir, rel);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(h, text, (DWORD)strlen(text), &w, NULL);
    CloseHandle(h);
}

static bool taken(const char *word) { return !strcmp(word, "copy") || !strcmp(word, "tab"); }

TEST(trust_a_version) {
    char why[200];
    CHECK(plugins_write_sample(plug_dir, "sample", why, sizeof why));
    CHECK(!plugins_write_sample(plug_dir, "sample", why, sizeof why));   /* the folder is there */
    CHECK(!plugins_write_sample(plug_dir, "Bad Id", why, sizeof why));
    CHECK(plugins_load(plug_dir, taken) == 1);
    const Plugin *p = plugins_find("sample");
    CHECK(p != NULL);
    if (!p) return;
    CHECK(p->state == PLUGIN_NEEDS_REVIEW);
    CHECK(!plugins_runs(p));
    CHECK(strlen(p->digest) == 64);
    CHECK(p->nfiles == 5 && !strcmp(p->files[0].name, "age.lua"));   /* in name order */
    CHECK(p->ncmd == 1 && p->ncol == 1 && p->nprev == 1 && p->nside == 1);
    size_t len = 0;
    CHECK(plugins_script(p, "count.lua", &len) != NULL && len > 10);
    CHECK(plugins_script(p, "nothing.lua", &len) == NULL);

    char digest[65];
    strcpy(digest, p->digest);
    CHECK(!plugins_trust("sample", "0000", false));   /* not the digest of the sheet */
    CHECK(plugins_find("sample")->state == PLUGIN_NEEDS_REVIEW);
    CHECK(plugins_trust("sample", digest, false));
    CHECK(plugins_find("sample")->state == PLUGIN_TRUSTED);
    CHECK(!plugins_trust("sample", digest, true));    /* no signature: no publisher to trust */

    db_close();
    db_open();
    CHECK(plugins_load(plug_dir, taken) == 1);
    CHECK(plugins_find("sample")->state == PLUGIN_TRUSTED);
    CHECK(!strcmp(plugins_find("sample")->digest, digest));   /* the same bytes, the same digest */

    write_file(L"sample\\age.lua", "conqueror.put('x', 'y')\n");   /* a change: review again */
    plugins_load(plug_dir, taken);
    p = plugins_find("sample");
    CHECK(p->state == PLUGIN_NEEDS_REVIEW);
    CHECK(strcmp(p->digest, digest) != 0);
    strcpy(digest, p->digest);
    CHECK(plugins_turn_off("sample", digest));
    CHECK(plugins_find("sample")->state == PLUGIN_OFF);
    CHECK(plugins_mark_created("sample", digest));
    CHECK(plugins_find("sample")->state == PLUGIN_CREATED);
    CHECK(plugins_runs(plugins_find("sample")));

    CHECK(!plugins_accepted("sample", "count", digest));
    plugins_accept("sample", "count", digest);
    CHECK(plugins_accepted("sample", "count", digest));
    CHECK(!plugins_accepted("sample", "count", "other"));
}

TEST(errors) {
    char why[200];
    CHECK(plugins_write_sample(plug_dir, "copy", why, sizeof why));   /* a command of Conqueror */
    fx_dir(L"plugins\\empty");
    fx_dir(L"plugins\\missing");
    write_file(L"missing\\plugin.json", "{\"id\":\"missing\",\"name\":\"M\",\"commands\":[{\"word\":\"go\",\"label\":\"Go\","
                                        "\"script\":\"go.lua\"}]}");
    CHECK(plugins_load(plug_dir, taken) == 4);
    const Plugin *c = plugins_find("copy");
    CHECK(c && c->state == PLUGIN_ERROR && strstr(c->error, "is a command of Conqueror"));
    const Plugin *m = plugins_find("missing");
    CHECK(m && m->state == PLUGIN_ERROR && strstr(m->error, "go.lua"));
    const Plugin *e = plugins_find("empty");
    CHECK(e && e->state == PLUGIN_ERROR && strstr(e->error, "plugin.json"));
    CHECK(!plugins_trust("copy", c ? c->digest : "", false));
    CHECK(!plugins_runs(c));
}

static void sign(const uint8_t priv[32], const uint8_t pub[64], const char *digest, const wchar_t *rel) {
    uint8_t sig[64];
    CHECK(plat_sig_sign_p256(priv, pub, digest, 64, sig));
    char k64[100], s64[100], text[400];
    plugins_base64_encode(pub, 64, k64, sizeof k64);
    plugins_base64_encode(sig, 64, s64, sizeof s64);
    snprintf(text, sizeof text, "{ \"publisher\": \"Ana\", \"key\": \"%s\", \"signature\": \"%s\" }", k64, s64);
    write_file(rel, text);
}

TEST(signatures) {
    uint8_t priv[32], pub[64], sig[64];
    CHECK(plat_sig_new_key_p256(priv, pub));
    CHECK(plat_sig_sign_p256(priv, pub, "hello", 5, sig));
    CHECK(plat_sig_verify_p256(pub, "hello", 5, sig));
    CHECK(!plat_sig_verify_p256(pub, "hellO", 5, sig));

    char why[200];
    CHECK(plugins_write_sample(plug_dir, "signed", why, sizeof why));
    plugins_load(plug_dir, taken);
    const Plugin *p = plugins_find("signed");
    CHECK(p && !p->has_sig);
    if (!p) return;
    char digest[65];
    strcpy(digest, p->digest);   /* plugin.sig is not in the digest */
    sign(priv, pub, digest, L"signed\\plugin.sig");
    plugins_load(plug_dir, taken);
    p = plugins_find("signed");
    CHECK(p->has_sig && p->sig_ok && !strcmp(p->sig_publisher, "Ana"));
    CHECK(!strcmp(p->digest, digest));
    CHECK(p->state == PLUGIN_NEEDS_REVIEW);   /* a good signature of a key that the user does not trust yet */
    CHECK(plugins_trust("signed", digest, true));
    CHECK(plugins_find("signed")->state == PLUGIN_PUBLISHER);

    /* an update, signed by the same key: it runs with no review */
    write_file(L"signed\\count.lua", "conqueror.notify('new')\n");
    plugins_load(plug_dir, taken);
    p = plugins_find("signed");
    CHECK(p->state == PLUGIN_BAD_SIGNATURE);   /* the old signature does not match the new files */
    CHECK(!plugins_runs(p));
    CHECK(!plugins_trust("signed", p->digest, false));
    sign(priv, pub, p->digest, L"signed\\plugin.sig");
    plugins_load(plug_dir, taken);
    CHECK(plugins_find("signed")->state == PLUGIN_PUBLISHER);

    /* another key: not trusted */
    uint8_t priv2[32], pub2[64];
    CHECK(plat_sig_new_key_p256(priv2, pub2));
    sign(priv2, pub2, plugins_find("signed")->digest, L"signed\\plugin.sig");
    plugins_load(plug_dir, taken);
    CHECK(plugins_find("signed")->state == PLUGIN_NEEDS_REVIEW);   /* the trust row is for an older digest */
    CHECK(plugins_find("signed")->sig_ok && !plugins_find("signed")->key_trusted);

    char key[100];
    plugins_base64_encode(pub, 64, key, sizeof key);
    CHECK(plugins_forget_publisher(key));
}

/* ---- the script additions ---- */

static Script *run(const char *text, bool no_commands, const char *path) {
    ScriptStart s;
    memset(&s, 0, sizeof s);
    s.name = "t.lua";
    s.text = text;
    s.len = strlen(text);
    s.no_commands = no_commands;
    const char *paths[1] = { path };
    s.paths = paths;
    s.npaths = path ? 1 : 0;
    Script *sc = script_start(&s);
    for (int i = 0; sc && i < 500; i++) {
        ScriptState st = script_poll(sc, NULL);
        if (st == SCRIPT_DONE || st == SCRIPT_FAILED) break;
        Sleep(10);
    }
    return sc;
}

TEST(script_put_and_read) {
    wchar_t wpath[MAX_PATH * 2];
    fx_file(L"data.csv", "a,b,c\n1,2,3\n");
    fx_path(wpath, L"data.csv");
    char path[MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, wpath, -1, path, sizeof path, NULL, NULL);
    Script *s = run("local t = conqueror.read(conqueror.items[1].path)\n"
                    "conqueror.put('text', t)\n"
                    "conqueror.put('n', 42)\n"
                    "local ok, res = conqueror.run('notify', nil, 'hi')\n"
                    "conqueror.put('run', tostring(ok) .. ':' .. res.message)\n"
                    "conqueror.put('missing', tostring(conqueror.read('C:\\\\no\\\\such\\\\file.txt')))\n",
                    true, path);
    CHECK(s != NULL);
    if (!s) return;
    CHECK(script_poll(s, NULL) == SCRIPT_DONE);
    const char *k, *v;
    CHECK(script_output(s, -1, NULL, NULL) == 4);
    CHECK(script_output(s, 0, &k, &v) == 4 && !strcmp(k, "text") && !strcmp(v, "a,b,c\n1,2,3\n"));
    CHECK(script_output(s, 1, &k, &v) == 4 && !strcmp(v, "42"));
    CHECK(script_output(s, 2, &k, &v) == 4 && !strncmp(v, "false:A plugin column", 21));
    CHECK(script_output(s, 3, &k, &v) == 4 && !strcmp(v, "nil"));
    script_free(s);

    s = run("for i = 1, 6000 do conqueror.put(tostring(i), 'x') end", true, NULL);   /* too many results */
    CHECK(s && script_poll(s, NULL) == SCRIPT_FAILED);
    CHECK(s && script_output(s, -1, NULL, NULL) == SCRIPT_PUT_MAX);
    script_free(s);
}

int main(void) {
    fx_begin(L"plugins");
    fx_dir(L"state");
    fx_dir(L"plugins");
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"state");
    fx_path(plug_dir, L"plugins");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    CHECK(db_open() == DB_OK);
    RUN(manifest_rules);
    RUN(base64);
    RUN(trust_a_version);
    RUN(errors);
    RUN(signatures);
    RUN(script_put_and_read);
    plugins_free();
    db_close();
    fx_end();
    return TEST_EXIT();
}
