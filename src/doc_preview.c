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
    bool started;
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
    memset(&D, 0, sizeof D);
}

static void start_worker(void) {
    wchar_t self[ADDR_MAX], dir[ADDR_MAX], exe[ADDR_MAX], cmd[96], path[ADDR_MAX + 16];
    if (!plat_exe_path(self, ADDR_MAX) || !path_parent(self, dir, ADDR_MAX) ||
        !path_join(exe, ADDR_MAX, dir, L"ConquerorDoc" PLAT_EXE)) return;
    path_for_api(path, ADDR_MAX + 16, D.path);
    uint32_t len = (uint32_t)wcslen(path);
    PlatFile *in = NULL, *send = NULL, *out = NULL;
    if (!plat_pipe(&in, &send, sizeof path + sizeof len, false, false)) return;
    if (plat_pipe(&D.pipe, &out, 256 * 1024, false, false) &&
        plat_file_write_all(send, &len, sizeof len) && plat_file_write_all(send, path, len * sizeof *path)) {
        swprintf(cmd, 96, L"ConquerorDoc.exe %llu %llu", (unsigned long long)plat_worker_pipe_id(in),
                 (unsigned long long)plat_worker_pipe_id(out));
        D.worker = plat_worker_start(exe, cmd, in, out);
    }
    plat_file_close(send);
    plat_file_close(in);
    plat_file_close(out);
    if (!D.worker) stop_worker();
}

/* Read only bytes already available, including when the worker exits between frames. */
static bool pending(void) {
    uint32_t available;
    if (!plat_pipe_available(D.pipe, &available)) return false;
    DocReply *r = &D.reply;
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
        D.preview.image = bare_image_from_pixels(r->width, r->height, D.data);
    } else {
        wchar_t text[DOC_TEXT];
        int n = plat_utf8_to_utf16((const char *)D.data, r->bytes, text, DOC_TEXT);
        if (n > 0) plat_utf16_to_utf8(text, n, D.preview.text, DOC_TEXT - 1);
    }
    return false;
}

const DocPreview *doc_preview(const wchar_t *path, uint64_t size, uint64_t modified) {
    const wchar_t *ext = path ? wcsrchr(path, '.') : NULL;
    if (!ext || (_wcsicmp(ext, L".pdf") && _wcsicmp(ext, L".docx") && _wcsicmp(ext, L".pptx") &&
                 _wcsicmp(ext, L".pptm") && _wcsicmp(ext, L".ppsx") && _wcsicmp(ext, L".ppsm") &&
                 _wcsicmp(ext, L".xlsx") && _wcsicmp(ext, L".odt") && _wcsicmp(ext, L".odp") && _wcsicmp(ext, L".ods"))) {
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
    if (!D.started && now - D.selected >= 120) {
        D.started = true;
        start_worker();
    }
    if (D.worker && (now - D.selected > 5000 || !pending())) stop_worker();
    if (!D.started || D.worker) bare_wake_in(0.016f);
    return &D.preview;
}
