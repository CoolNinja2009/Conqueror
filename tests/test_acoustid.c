/* test_acoustid.c: the requests and the answers of AcoustID (src/acoustid.c). No requests go out. */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "acoustid.h"

#define REC(title, artist, length) "{\"id\":\"x\",\"duration\":" #length ",\"title\":\"" title "\",\"artists\":[{\"id\":\"y\",\"name\":\"" artist "\"}]}"
#define RESULT(score, recs) "{\"id\":\"r\",\"score\":" #score ",\"recordings\":[" recs "]}"
#define OK(results) "{\"status\":\"ok\",\"results\":[" results "]}"
#define ERR(code, text) "{\"status\":\"error\",\"error\":{\"code\":" #code ",\"message\":\"" text "\"}}"

static AidFound f;
static AidAnswer said;
static TagMatch match(const char *json, const char *title) {
    said = acoustid_read(json, strlen(json), 200, title, &f);
    return f.match;
}

TEST(clear_answers) {
    CHECK(match(OK(RESULT(0.97, REC("Low Tide", "The Quiet Harbour", 201.4))), "") == TAG_STRONG && said == AID_OK);
    CHECK(!strcmp(f.title, "Low Tide") && !strcmp(f.artist, "The Quiet Harbour"));
    CHECK(match(OK(RESULT(0.97, REC("Low Tide", "A", 200) "," REC("low tide", "a", 230) "," REC("Other", "B", 200))), "") == TAG_STRONG && !strcmp(f.title, "Low Tide"));
    CHECK(match(OK(RESULT(0.97, REC("Low Tide", "A", 200))), "low tide") == TAG_STRONG);
    CHECK(match(OK(RESULT(0.5, REC("Bad", "A", 200)) "," RESULT(0.95, REC("Good", "A", 200))), "") == TAG_STRONG && !strcmp(f.title, "Good"));
    CHECK(match(OK(RESULT(0.97, REC("Low Tide", "A", 200)) "," RESULT(0.96, REC("Low Tide", "A", 200))), "") == TAG_STRONG);
    CHECK(match(OK("{\"score\":0.99,\"id\":\"n\"}," RESULT(0.95, REC("Good", "A", 200))), "") == TAG_STRONG);        /* the best one has no names */
    const char *two = OK("{\"score\":0.95,\"recordings\":[{\"duration\":200,\"title\":\"T\",\"artists\":[{\"name\":\"A\",\"joinphrase\":\" & \"},{\"name\":\"B\"}]}]}");
    CHECK(match(two, "") == TAG_STRONG && !strcmp(f.artist, "A & B"));
}

TEST(answers_that_are_not_sure) {
    CHECK(match(OK(RESULT(0.97, REC("One", "A", 200) "," REC("Two", "B", 200))), "") == TAG_WEAK);       /* a tie */
    CHECK(match(OK(RESULT(0.80, REC("One", "A", 200))), "") == TAG_WEAK);
    CHECK(match(OK(RESULT(0.97, REC("One", "A", 210))), "") == TAG_WEAK);                                /* a different length */
    CHECK(match(OK(RESULT(0.97, "{\"title\":\"One\",\"artists\":[{\"name\":\"A\"}]}")), "") == TAG_WEAK);   /* no length */
    CHECK(match(OK(RESULT(0.97, REC("One", "A", 200))), "Another Song") == TAG_WEAK);                    /* the file says something else */
    CHECK(match(OK(RESULT(0.97, REC("One", "A", 200)) "," RESULT(0.94, REC("Two", "A", 200))), "") == TAG_WEAK);
}

TEST(no_answers) {
    CHECK(match(OK(RESULT(0.60, REC("One", "A", 200))), "") == TAG_NONE && said == AID_OK);
    CHECK(match(OK(""), "") == TAG_NONE && said == AID_OK);
    CHECK(match(OK(RESULT(0.97, "{\"id\":\"only an id\"}")), "") == TAG_NONE && said == AID_OK);
    CHECK(match(ERR(14, "too many requests"), "") == TAG_NONE && said == AID_BUSY);
    match(ERR(21, "user key required"), "");
    CHECK(said == AID_NEEDS_USER);
    match(ERR(4, "invalid API key"), "");
    CHECK(said == AID_BAD_KEY);
    match(ERR(99, "invalid user API key"), "");
    CHECK(said == AID_BAD_KEY);
    match(ERR(5, "internal error"), "");
    CHECK(said == AID_NOTHING);
    match("<html>", "");
    CHECK(said == AID_NOTHING);
    match("", "");
    CHECK(said == AID_NOTHING);
}

TEST(the_form) {
    char print[301], out[1200];
    memset(print, 'A', 300);
    print[300] = 0;
    print[3] = '_', print[4] = '+';
    CHECK(acoustid_body(200.6, print, out, sizeof out));
    CHECK(!strncmp(out, "format=json&meta=recordings&duration=201&fingerprint=AAA_%2BAAA", 62));
    CHECK(!strstr(out, "client") && !strstr(out, "user"));      /* the keys go into the head */
    CHECK(!acoustid_body(200, print, out, 400) && !acoustid_body(0, print, out, sizeof out));
    print[199] = 0;
    CHECK(!acoustid_body(200, print, out, sizeof out));
}

static bool link_ok(const char *json, AidLink *l) { return acoustid_link_read(json, strlen(json), l) == AID_OK; }

TEST(the_connection) {
    AidLink l;
    CHECK(link_ok("{\"status\":\"ok\",\"user\":{\"apikey\":\"UzBdV3X80J\",\"link\":{\"code\":\"WT14-9E3S\",\"url\":\"https://acoustid.org/link?code=WT14-9E3S\"}}}", &l));
    CHECK(!strcmp(l.key, "UzBdV3X80J") && !strcmp(l.code, "WT14-9E3S") && !strcmp(l.url, "https://acoustid.org/link?code=WT14-9E3S"));
    CHECK(!link_ok("{\"status\":\"ok\",\"user\":{\"apikey\":\"UzBdV3X80J\",\"link\":{\"code\":\"W\",\"url\":\"https://acoustid.org.example.com/\"}}}", &l) && !l.key[0]);
    CHECK(!link_ok("{\"status\":\"ok\",\"user\":{\"apikey\":\"a\\r\\nX: b\",\"link\":{\"code\":\"W\",\"url\":\"https://acoustid.org/link\"}}}", &l));
    static const struct { const char *name; AidState s; } v[] = { { "pending", AID_PENDING }, { "approved", AID_APPROVED }, { "declined", AID_DECLINED },
        { "revoked", AID_DECLINED }, { "expired", AID_EXPIRED }, { "unknown", AID_UNKNOWN } };
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
        char t[120];
        AidState s = AID_PENDING;
        snprintf(t, sizeof t, "{\"status\":\"ok\",\"key\":{\"state\":\"%s\"}}", v[i].name);
        CHECK(acoustid_status_read(t, strlen(t), &s) == AID_OK && s == v[i].s);
    }
    AidState s;
    const char *odd = "{\"status\":\"ok\",\"key\":{\"state\":\"new word\"}}";
    CHECK(acoustid_status_read(odd, strlen(odd), &s) == AID_NOTHING);
}

TEST(keys) {
    CHECK(acoustid_key_ok("abc-DEF_9") && !acoustid_key_ok("") && !acoustid_key_ok("abc def") && !acoustid_key_ok("abc\r\ndef"));
}

int main(void) {
    RUN(clear_answers);
    RUN(answers_that_are_not_sure);
    RUN(no_answers);
    RUN(the_form);
    RUN(the_connection);
    RUN(keys);
    return TEST_EXIT();
}
