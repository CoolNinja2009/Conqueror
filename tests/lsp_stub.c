/* lsp_stub.c: a made-up language server for test_edlsp and tools/test_editor.py. The environment variable CQ_LSP_MODE (or
 * the first argument) makes it bad: slow, hang, crash, cut, old, order, big, noise, deaf, noinit. "BUG" in a text is an error. */
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#define pause_ms(n) Sleep(n)
#else
#include <unistd.h>
#define pause_ms(n) usleep((n) * 1000)
#endif
#include "../src/ed/edlsp.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

typedef struct Doc { char *uri, *text; int version; } Doc;
static Doc docs[32];
static int ndocs, asked;
static const char *mode = "";
static char *held;                      /* mode order: the answer that waits for the next one */

static void raw(const char *s, size_t n) {
    char head[64];
    int h = sprintf(head, "Content-Length: %u\r\n\r\n", (unsigned)n);
    if (!strcmp(mode, "cut")) {
        fwrite(head, 1, 9, stdout); fflush(stdout); pause_ms(30);
        fwrite(head + 9, 1, (size_t)h - 9, stdout); fwrite(s, 1, n / 2, stdout); fflush(stdout); pause_ms(30);
        fwrite(s + n / 2, 1, n - n / 2, stdout);
    } else {
        fwrite(head, 1, (size_t)h, stdout);
        fwrite(s, 1, n, stdout);
    }
    fflush(stdout);
}
static char *buf;
static size_t len, cap;
static void add(const char *fmt, ...) {
    va_list va;
    if (cap - len < 70000) { cap = cap ? cap * 2 : 1 << 18; buf = realloc(buf, cap); }
    va_start(va, fmt);
    len += (size_t)vsnprintf(buf + len, cap - len, fmt, va);
    va_end(va);
}
static void flush(void) { raw(buf, len); len = 0; }

static Doc *doc(const char *uri) {
    PlatChar *a = edlsp_path(uri), *b;
    Doc *d = NULL;
    for (int i = 0; i < ndocs && !d; i++) {
        b = edlsp_path(docs[i].uri);
        if (a && b && !plat_path_cmp(a, b)) d = &docs[i];
        free(b);
    }
    free(a);
    return d;
}

/* The place of a byte of the text, in UTF-16 units. */
static void place(const char *t, size_t at, int *line, int *col) {
    size_t s = 0;
    *line = 0;
    for (size_t i = 0; i < at; i++) if (t[i] == '\n') { (*line)++; s = i + 1; }
    *col = edlsp_units(t + s, (int)(at - s), (int)(at - s), false);
}
static size_t offset(const char *t, int line, int col) {
    size_t i = 0;
    while (line > 0 && t[i]) if (t[i++] == '\n') line--;
    const char *e = strchr(t + i, '\n');
    return i + (size_t)edlsp_bytes(t + i, e ? (int)(e - t - (ptrdiff_t)i) : (int)strlen(t + i), col, false);
}
static int word_byte(char c) { return c == '_' || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z'); }
static void word_at(const char *t, size_t at, char *w, int n) {
    size_t a = at, b = at;
    while (a > 0 && word_byte(t[a - 1])) a--;
    while (word_byte(t[b])) b++;
    snprintf(w, (size_t)n, "%.*s", (int)(b - a), t + a);
}
static const char *next_word(const char *from, const char *t, const char *w) {
    size_t n = strlen(w);
    for (const char *p = from; n && (p = strstr(p, w)) != NULL; p++)
        if ((p == t || !word_byte(p[-1])) && !word_byte(p[n])) return p;
    return NULL;
}
static void range(const char *t, size_t a, size_t b) {
    int l0, c0, l1, c1;
    place(t, a, &l0, &c0);
    place(t, b, &l1, &c1);
    add("{\"start\":{\"line\":%d,\"character\":%d},\"end\":{\"line\":%d,\"character\":%d}}", l0, c0, l1, c1);
}

static void diagnostics(const Doc *d) {
    add("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":\"%s\",\"version\":%d,\"diagnostics\":[", d->uri,
        !strcmp(mode, "old") ? d->version - 1 : d->version);
    int n = 0;
    for (const char *p = d->text; (p = strstr(p, "BUG")) != NULL; p += 3) {
        add("%s{\"severity\":%d,\"message\":\"This is bug %d.\\nMore about it.\",\"range\":", n ? "," : "", n % 2 ? 2 : 1, n + 1);
        range(d->text, (size_t)(p - d->text), (size_t)(p - d->text) + 3);
        add("}");
        n++;
    }
    add("]}}");
    flush();
}

/* other.c next to the document is a file of the project that is not open. */
static char *other(const char *uri, char *out_uri, size_t cap_uri) {
    const char *s = strrchr(uri, '/');
    snprintf(out_uri, cap_uri, "%.*s/other.c", (int)(s - uri), uri);
    if (doc(out_uri)) return NULL;
    PlatChar *p = edlsp_path(out_uri);
    char u[1024];
    u8_from_w(u, sizeof u, p, -1);
    free(p);
    FILE *f = fopen(u, "rb");
    if (!f) return NULL;
    char *t = calloc(1, 65536);
    if (fread(t, 1, 65535, f) == 0) t[0] = 0;
    fclose(f);
    if (!strncmp(t, "\xEF\xBB\xBF", 3)) memmove(t, t + 3, strlen(t + 3) + 1);   /* the byte order mark is no text */
    return t;
}

static void request(const JsonNode *id, const char *m, const JsonNode *p) {
    const char *uri = json_get_str(json_get(p, "textDocument"), "uri");
    Doc *d = uri ? doc(uri) : NULL;
    int line = (int)json_get_num(json_get(p, "position"), "line", 0), col = (int)json_get_num(json_get(p, "position"), "character", 0);
    char w[128] = "", ou[1024];
    if (d) word_at(d->text, offset(d->text, line, col), w, sizeof w);
    if (!strcmp(m, "initialize")) {
        if (!strcmp(mode, "noinit")) return;
        /* the server asks first, and waits for the answer in its own way */
        add("{\"jsonrpc\":\"2.0\",\"id\":\"cfg\",\"method\":\"workspace/configuration\",\"params\":{\"items\":[{},{}]}}");
        flush();
        add("{\"jsonrpc\":\"2.0\",\"id\":%.0f,\"result\":{\"capabilities\":{\"textDocumentSync\":{\"openClose\":true,\"change\":1,\"save\":true},"
            "\"completionProvider\":{\"triggerCharacters\":[\".\"]},\"hoverProvider\":true,\"definitionProvider\":true,\"referencesProvider\":{},"
            "\"renameProvider\":true,\"documentFormattingProvider\":true}}}", id->number);
        flush();
        return;
    }
    if (!strcmp(m, "shutdown")) { add("{\"jsonrpc\":\"2.0\",\"id\":%.0f,\"result\":null}", id->number); flush(); return; }
    asked++;
    if (!strcmp(mode, "crash")) { fprintf(stderr, "the stub breaks now\n"); fflush(stderr); exit(3); }
    if (!strcmp(mode, "hang")) for (;;) pause_ms(1000);
    if (!strcmp(mode, "slow")) pause_ms(400);
    if (!strcmp(mode, "changed") && asked == 1) {
        add("{\"jsonrpc\":\"2.0\",\"id\":%.0f,\"error\":{\"code\":-32801,\"message\":\"content modified\"}}", id->number);
        flush();
        return;
    }
    add("{\"jsonrpc\":\"2.0\",\"id\":%.0f,\"result\":", id->number);
    if (!d) add("null");
    else if (!strcmp(m, "textDocument/completion")) {
        size_t at = offset(d->text, line, col), a = at;
        while (a > 0 && word_byte(d->text[a - 1])) a--;
        add("{\"isIncomplete\":false,\"items\":[{\"label\":\"server_beta\",\"sortText\":\"2\",\"kind\":3,\"detail\":\"void ()\",\"textEdit\":{\"newText\":\"server_beta()\",\"range\":");
        range(d->text, a, at);
        add("},\"additionalTextEdits\":[{\"newText\":\"#include <beta>\\n\",\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,\"character\":0}}}]},"
            "{\"label\":\"server_alpha\",\"sortText\":\"1\",\"kind\":6}]}");
    } else if (!strcmp(m, "textDocument/hover")) {
        if (!w[0]) add("null");
        else {
            add("{\"contents\":{\"kind\":\"markdown\",\"value\":\"```c\\nint %s\\n```\\n---\\nThe **docs** of `%s`.", w, w);
            if (!strcmp(mode, "big")) for (int i = 0; i < 200000; i++) add("a long line of the text %d\\n", i);
            add("\"}}");
        }
    } else if (!strcmp(m, "textDocument/definition")) {
        const char *q = next_word(d->text, d->text, w);
        char *o = q && q == d->text + offset(d->text, line, col) ? other(uri, ou, sizeof ou) : NULL;   /* on the first one: the other file */
        const char *oq = o ? next_word(o, o, w) : NULL;
        if (oq) { add("[{\"targetUri\":\"%s\",\"targetSelectionRange\":", ou); range(o, (size_t)(oq - o), (size_t)(oq - o) + strlen(w)); add("}]"); }
        else if (q) { add("{\"uri\":\"%s\",\"range\":", d->uri); range(d->text, (size_t)(q - d->text), (size_t)(q - d->text) + strlen(w)); add("}"); }
        else add("null");
        free(o);
    } else if (!strcmp(m, "textDocument/references") || !strcmp(m, "textDocument/rename")) {
        bool ren = m[13] == 'r' && m[15] == 'n';
        const char *to = json_get_str(p, "newName");
        char *o = other(uri, ou, sizeof ou);
        add(ren ? "{\"changes\":{" : "[");
        int n = 0;
        if (ren && !strcmp(mode, "outside") && asked == 1) {   /* the first answer leaves the folder */
            add("\"%.*s/x/../../out.c\":[{\"newText\":\"bad\",\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,\"character\":0}}}]", (int)(strrchr(uri, '/') - uri), uri);
            n++;
        }
        for (int i = 0; i <= ndocs; i++) {
            const char *t = i < ndocs ? docs[i].text : o, *u = i < ndocs ? docs[i].uri : ou;
            if (!t || !t[0]) continue;
            int k = 0;
            for (const char *q = t; (q = next_word(q, t, w)) != NULL; q += strlen(w)) {
                if (ren) {
                    if (!k) add("%s\"%s\":[", n ? "," : "", u);
                    add("%s{\"newText\":\"%s\",\"range\":", k ? "," : "", to);
                } else add("%s{\"uri\":\"%s\",\"range\":", n + k ? "," : "", u);
                size_t off = ren && i == ndocs && !strcmp(mode, "stale") ? 1 : 0;   /* the places of an older text */
                range(t, (size_t)(q - t) + off, (size_t)(q - t) + strlen(w) + off);
                add("}");
                k++;
            }
            if (k && ren) { add("]"); n++; }
            else n += k;
        }
        add(ren ? "}}" : "]");
        free(o);
    } else if (!strcmp(m, "textDocument/formatting")) {   /* the spaces before "=" become one */
        int n = 0;
        add("[");
        for (const char *q = d->text; (q = strchr(q, '=')) != NULL; q++) {
            const char *s = q;
            while (s > d->text && s[-1] == ' ') s--;
            if (q - s == 1) continue;
            add("%s{\"newText\":\" \",\"range\":", n++ ? "," : "");
            range(d->text, (size_t)(s - d->text), (size_t)(q - d->text));
            add("}");
        }
        add("]");
    } else add("null");
    add("}");
    if (!strcmp(mode, "order") && !held) {   /* this answer goes after the next one */
        held = malloc(len + 1);
        memcpy(held, buf, len + 1);
        len = 0;
        return;
    }
    flush();
    if (held) { raw(held, strlen(held)); free(held); held = NULL; }
}

static void message(void *user, const char *body, size_t n) {
    (void)user;
    JsonNode *j = json_parse(body, n);
    if (!j) return;
    const JsonNode *id = json_get(j, "id"), *p = json_get(j, "params"), *td = json_get(p, "textDocument");
    const char *m = json_get_str(j, "method"), *uri = json_get_str(td, "uri");
    if (m && id) request(id, m, p);
    else if (m && !strcmp(m, "exit")) exit(0);
    else if (m && !strcmp(m, "textDocument/didOpen") && ndocs < 32) {
        docs[ndocs++] = (Doc){ _strdup(uri), _strdup(json_get_str(td, "text")), (int)json_get_num(td, "version", 0) };
        diagnostics(&docs[ndocs - 1]);
    } else if (m && uri && !strcmp(m, "textDocument/didChange")) {
        Doc *d = doc(uri);
        const char *t = json_get_str(json_at(json_get(p, "contentChanges"), 0), "text");
        if (d && t) { free(d->text); d->text = _strdup(t); d->version = (int)json_get_num(td, "version", 0); diagnostics(d); }
    } else if (m && uri && !strcmp(m, "textDocument/didClose")) {
        Doc *d = doc(uri);
        if (d) { free(d->uri); free(d->text); *d = docs[--ndocs]; }
    }
    json_free(j);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (argc > 1) mode = argv[1];
    else if (getenv("CQ_LSP_MODE")) mode = getenv("CQ_LSP_MODE");
    setvbuf(stdin, NULL, _IONBF, 0);
    if (!strcmp(mode, "deaf")) for (;;) pause_ms(1000);
    if (!strcmp(mode, "noise")) { printf("Welcome to the stub\n"); fflush(stdout); }
    static EdLspFrames f;
    static char in[65536];
    for (;;) {
#ifdef _WIN32
        int n = _read(0, in, sizeof in);
#else
        int n = (int)read(0, in, sizeof in);
#endif
        if (n <= 0 || !edlsp_feed(&f, in, (size_t)n, message, NULL)) return 0;
    }
}
