/* The rules of the updates: versions, the answer of the releases service, the list of checksums, and the check of a file. */
#include "test.h"
#include "update.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_file.h"

#define ROOT "https://github.com/a/b/"
#define FILES ROOT "releases/download/"

static int release_of(const char *json, const char *current, UpdateRelease *r) { return update_read(json, strlen(json), current, ROOT, r); }

static void versions(void) {
    static const char *const up[] = { "1.0.0-alpha", "1.0.0-beta", "1.0.0-beta.2", "1.0.0-beta.10", "1.0.0-rc", "1.0.0", "1.0.1", "1.0.10", "1.2.0", "2.0.0" };
    for (int i = 0; i < countof(up); i++)
        for (int j = 0; j < countof(up); j++) {
            int c = update_version_cmp(up[i], up[j]);
            CHECK((i < j && c < 0) || (i > j && c > 0) || (i == j && c == 0));
        }
    CHECK(update_version_cmp("v1.0.1", "1.0.1") == 0);
    CHECK(update_version_cmp("latest", "0.0.1") < 0);
    static const char *const bad[] = { "", "1", "1.0", "1.0.", "1.0.0.0", "1.0.0-", "1.0.0-gamma", "1.0.0-beta.", "1.0.0-beta.x", "1.0.0 ", "-1.0.0", "9999999999.0.0" };
    for (int i = 0; i < countof(bad); i++) CHECK(!update_version_ok(bad[i]));
    CHECK(!update_version_ok(NULL));
}

#define ASSETS(v, base) "\"assets\":[{\"name\":\"Conqueror-" v "-setup.exe\",\"browser_download_url\":\"" base "v" v "/Conqueror-" v "-setup.exe\"}," \
                        "{\"name\":\"SHA256SUMS\",\"browser_download_url\":\"" base "v" v "/SHA256SUMS\"}]"
#define REL(v, pre, draft, base) "{\"tag_name\":\"v" v "\",\"html_url\":\"" ROOT "releases/tag/v" v "\",\"draft\":" draft ",\"prerelease\":" pre "," ASSETS(v, base) "}"

static void releases(void) {
    UpdateRelease r;
    /* the order of the list does not matter, and a draft does not count */
    const char *list = "[" REL("1.0.1", "false", "false", FILES) "," REL("1.2.0", "false", "false", FILES) "," REL("1.3.0", "false", "true", FILES) "," REL("1.4.0-beta", "true", "false", FILES) "]";
    CHECK(release_of(list, "1.0.0", &r) == 1);
    CHECK(!strcmp(r.version, "1.2.0"));
    CHECK(!strcmp(r.name, "Conqueror-1.2.0-setup.exe"));
    CHECK(!strcmp(r.setup, FILES "v1.2.0/Conqueror-1.2.0-setup.exe"));
    CHECK(!strcmp(r.sums, FILES "v1.2.0/SHA256SUMS"));
    CHECK(!strcmp(r.page, ROOT "releases/tag/v1.2.0"));
    CHECK(release_of(list, "1.2.0", &r) == 0 && !r.version[0]);
    CHECK(release_of(list, "9.0.0", &r) == 0);
    CHECK(release_of(list, "1.0.0-beta", &r) == 1 && !strcmp(r.version, "1.4.0-beta"));      /* a test release gets test releases */
    const char *odd = "[" REL("1.4.0", "true", "false", FILES) "]";                     /* marked as a test release, without a label */
    CHECK(release_of(odd, "1.0.0", &r) == 0);
    CHECK(release_of(odd, "1.0.0-rc", &r) == 1);
    CHECK(release_of("[]", "1.0.0", &r) == 0);
    CHECK(release_of("{\"message\":\"Not Found\"}", "1.0.0", &r) == -1);
    CHECK(release_of("[{", "1.0.0", &r) == -1);
    CHECK(release_of("[1,null,{\"tag_name\":5},{\"tag_name\":\"v2.0.0\",\"assets\":7}]", "1.0.0", &r) == 1);
    CHECK(!r.setup[0] && !r.sums[0] && !r.page[0]);
    /* a media package is not a version of Conqueror (docs/plans/m33-small-setup.md) */
    #define MEDIA "{\"tag_name\":\"media-ffmpeg-n9.1.3\",\"html_url\":\"" ROOT "releases/tag/media-ffmpeg-n9.1.3\",\"draft\":false,\"prerelease\":false,\"assets\":[]}"
    CHECK(release_of("[" MEDIA "," REL("1.0.1", "false", "false", FILES) "," MEDIA "]", "1.0.0", &r) == 1);
    CHECK(!strcmp(r.version, "1.0.1") && r.setup[0]);
    CHECK(release_of("[" MEDIA "]", "1.0.0", &r) == 0);
}

/* A file from another place is never taken. */
static void addresses(void) {
    static const char *const base[] = { "http://github.com/a/b/releases/download/", "https://github.com/x/b/releases/download/", "https://github.com.evil.example/a/b/releases/download/",
                                        FILES "../../../../x/y/", "https://evil.example/" FILES };
    for (int i = 0; i < countof(base); i++) {
        char json[1200];
        snprintf(json, sizeof json, "[{\"tag_name\":\"v2.0.0\",\"assets\":[{\"name\":\"Conqueror-2.0.0-setup.exe\",\"browser_download_url\":\"%sv2.0.0/Conqueror-2.0.0-setup.exe\"}]}]", base[i]);
        UpdateRelease r;
        CHECK(release_of(json, "1.0.0", &r) == 1);
        CHECK(!r.setup[0]);
    }
}

#define ABC "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
#define NIL "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"

static void sums(void) {
    uint8_t s[32];
    CHECK(update_sum(NIL "  other.exe\n" ABC "  a.exe\n", "a.exe", s) && s[0] == 0xba && s[31] == 0xad);
    CHECK(update_sum(ABC " *a.exe\r\n", "a.exe", s));
    CHECK(update_sum(ABC "  a.exe", "a.exe", s));
    CHECK(!update_sum(ABC "  a.exe\n" NIL "  a.exe\n", "a.exe", s));     /* two answers are no answer */
    CHECK(!update_sum(ABC "  xa.exe\n", "a.exe", s));
    CHECK(!update_sum(ABC "  a.exe.old\n", "a.exe", s));
    CHECK(!update_sum("zz7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  a.exe\n", "a.exe", s));
    CHECK(!update_sum("", "a.exe", s));

    fx_begin(L"update");
    wchar_t path[MAX_PATH * 2];
    fx_file(L"a.exe", "abc");
    fx_path(path, L"a.exe");
    CHECK(update_sum(ABC "  a.exe\n", "a.exe", s) && update_file_ok(path, s));
    s[5] ^= 1;
    CHECK(!update_file_ok(path, s));
    fx_path(path, L"b.exe");
    CHECK(!update_file_ok(path, s));
    fx_end();
}

/* The setup programs of other versions go, and a window finds the one that another window got. */
static void folder_of_files(void) {
    fx_begin(L"update-folder");
    wchar_t dir[MAX_PATH * 2], path[MAX_PATH * 2];
    fx_dir(L"u");
    fx_file(L"u\\Conqueror-1.0.1-setup.exe", "a");
    fx_file(L"u\\Conqueror-1.0.2-setup.exe.part", "b");
    fx_file(L"u\\Conqueror-notes-setup.exe", "c");
    fx_path(dir, L"u");
    CHECK(update_waits(dir, "1.0.0"));
    CHECK(!update_waits(dir, "1.0.1"));             /* a part is not complete */
    update_tidy(dir, "1.0.2");
    fx_path(path, L"u\\Conqueror-1.0.1-setup.exe");
    CHECK(plat_attrs(path) == PLAT_ATTR_INVALID);
    fx_path(path, L"u\\Conqueror-1.0.2-setup.exe.part");
    CHECK(plat_attrs(path) != PLAT_ATTR_INVALID);
    update_tidy(dir, "");
    CHECK(plat_attrs(path) == PLAT_ATTR_INVALID);
    fx_path(path, L"u\\Conqueror-notes-setup.exe");
    CHECK(plat_attrs(path) != PLAT_ATTR_INVALID);
    fx_path(dir, L"none");
    CHECK(!update_waits(dir, "1.0.0"));
    fx_end();
}

int main(void) {
    RUN(versions);
    RUN(releases);
    RUN(addresses);
    RUN(sums);
    RUN(folder_of_files);
    return TEST_EXIT();
}
