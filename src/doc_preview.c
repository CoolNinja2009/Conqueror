#include "doc_preview.h"
#include "addr.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_worker.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    wchar_t path[ADDR_MAX];
    uint64_t size, modified, selected;
    bool started, know, turned;   /* know: the facts are there; turned: a page change, so no wait */
    int want, shown;              /* the page that the helper draws, and the page of the picture */
    BareImage old;                /* the last page: another view can still draw it in this frame */
    PlatProc *worker;
    PlatFile *pipe;
    DocReply reply;
    unsigned char *data;
    uint32_t received;
    DocPreview preview;
} D;

static void stop_worker(void) {
    plat_proc_free(D.worker);   /* Closing the job cancels a slow or superseded preview. */
    plat_file_close(D.pipe);
    free(D.data);
    D.worker = NULL;
    D.pipe = NULL;
    D.data = NULL;
}

void doc_preview_clear(void) {
    if (!D.path[0]) return;
    stop_worker();
    if (D.preview.image) bare_image_free(D.preview.image);
    if (D.old) bare_image_free(D.old);
    memset(&D, 0, sizeof D);
}

static void start_worker(void) {
    wchar_t self[ADDR_MAX], dir[ADDR_MAX], exe[ADDR_MAX], cmd[128], path[ADDR_MAX + 16];
    if (!plat_exe_path(self, ADDR_MAX) || !path_parent(self, dir, ADDR_MAX) ||
        !path_join(exe, ADDR_MAX, dir, L"ConquerorDoc" PLAT_EXE)) return;
    path_for_api(path, ADDR_MAX + 16, D.path);
    uint32_t len = (uint32_t)wcslen(path);
    PlatFile *in = NULL, *send = NULL, *out = NULL;
    if (!plat_pipe(&in, &send, sizeof path + sizeof len, false, false)) return;
    if (plat_pipe(&D.pipe, &out, 256 * 1024, false, false) &&
        plat_file_write_all(send, &len, sizeof len) && plat_file_write_all(send, path, len * sizeof *path)) {
        swprintf(cmd, 128, L"ConquerorDoc.exe %llu %llu %d", (unsigned long long)plat_worker_pipe_id(in),
                 (unsigned long long)plat_worker_pipe_id(out), D.want);
        D.worker = plat_worker_start(exe, cmd, in, out);
    }
    plat_file_close(send);
    plat_file_close(in);
    plat_file_close(out);
    if (!D.worker) stop_worker();
}

/* The helper read an unknown file, so its text is made valid here. */
static void clean(char *s, size_t cap) {
    wchar_t w[256];
    s[cap - 1] = 0;
    int n = plat_utf8_to_utf16(s, (int)strlen(s), w, 256);
    for (int i = 0; i < n; i++) if (w[i] < 32) w[i] = ' ';
    n = n > 0 ? plat_utf16_to_utf8(w, n, s, (int)cap - 1) : 0;
    s[n > 0 ? n : 0] = 0;
}

static void take_facts(DocFacts *f) {
    clean(f->title, sizeof f->title);
    clean(f->author, sizeof f->author);
    facts_of_doc(f, &D.preview.facts);
    const wchar_t *ext = wcsrchr(D.path, '.');
    D.preview.pages = ext && !_wcsicmp(ext, L".pdf") && f->pages < 1000000 ? (int)f->pages : 0;
}

/* Read only bytes already available, including when the worker exits between frames. */
static bool pending(void) {
    uint32_t available;
    if (!plat_pipe_available(D.pipe, &available)) return false;
    DocReply *r = &D.reply;
    if (!D.know) {
        DocFacts f;
        if (available < sizeof f) return true;
        if (!plat_file_read_all(D.pipe, &f, sizeof f)) return false;
        D.know = true;
        available -= sizeof f;
        take_facts(&f);
    }
    if (!D.data) {
        if (available < sizeof *r) return true;
        if (!plat_file_read_all(D.pipe, r, sizeof *r) || !r->bytes) return false;
        if (r->width || r->height) {
            if (r->width > DOC_EDGE || r->height > DOC_EDGE || r->bytes != r->width * r->height * 4) return false;
        } else if (r->bytes >= DOC_TEXT) return false;
        D.data = malloc(r->bytes);
        if (!D.data) return false;
        available -= sizeof *r;
    }
    uint32_t left = r->bytes - D.received;
    if (available > left || !plat_file_read_all(D.pipe, D.data + D.received, available)) return false;
    D.received += available;
    if (D.received < r->bytes) return true;
    if (r->width) {
        BareImage page = bare_image_from_pixels(r->width, r->height, D.data);
        if (page) {
            if (D.old) bare_image_free(D.old);
            D.old = D.preview.image;
            D.preview.image = page;
            D.shown = D.want;
        }
    } else {
        wchar_t text[DOC_TEXT];
        int n = plat_utf8_to_utf16((const char *)D.data, r->bytes, text, DOC_TEXT);
        if (n > 0) plat_utf16_to_utf8(text, n, D.preview.text, DOC_TEXT - 1);
    }
    return false;
}

const DocPreview *doc_preview_peek(const wchar_t *path) { return D.path[0] && !wcscmp(path, D.path) ? &D.preview : NULL; }

void doc_preview_go(int page) {
    if (page < 0 || page >= D.preview.pages || page == D.want) return;
    stop_worker();
    D.want = D.preview.page = page;
    D.started = D.know = false;
    D.turned = true;
    D.received = 0;
    memset(&D.reply, 0, sizeof D.reply);
    D.selected = plat_ticks_ms();
    bare_wake();
}

const DocPreview *doc_preview(const wchar_t *path, uint64_t size, uint64_t modified) {
    const wchar_t *ext = path ? wcsrchr(path, '.') : NULL;
    if (!ext || (_wcsicmp(ext, L".pdf") && _wcsicmp(ext, L".docx") && _wcsicmp(ext, L".docm") && _wcsicmp(ext, L".pptx") &&
                 _wcsicmp(ext, L".pptm") && _wcsicmp(ext, L".ppsx") && _wcsicmp(ext, L".ppsm") &&
                 _wcsicmp(ext, L".xlsx") && _wcsicmp(ext, L".xlsm") && _wcsicmp(ext, L".odt") && _wcsicmp(ext, L".odp") && _wcsicmp(ext, L".ods"))) {
        doc_preview_clear();
        return NULL;
    }
    uint64_t now = plat_ticks_ms();
    if (size != D.size || modified != D.modified || wcscmp(path, D.path)) {
        doc_preview_clear();
        if (wcslen(path) >= ADDR_MAX) return NULL;
        wcscpy(D.path, path);
        D.size = size;
        D.modified = modified;
        D.selected = now;
    }
    if (!D.started && (D.turned || now - D.selected >= 120)) {
        D.started = true;
        D.selected = now;          /* the limit of time starts with the helper: a frame before it can take seconds */
        start_worker();
    }
    uint32_t had = D.received;
    bool more = D.worker && pending();
    if (D.received != had) D.selected = now;
    if (D.worker && (!more || now - D.selected > 5000)) {
        stop_worker();
        D.want = D.preview.page = D.shown;   /* a page that could not be drawn: the buttons go on from the one that shows */
    }
    if (!D.started || D.worker) bare_wake_in(0.016f);
    return &D.preview;
}
