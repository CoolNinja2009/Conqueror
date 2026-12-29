/* clipboard_files.c: virtual files (files without a path, as an e-mail's attachments) from the clipboard or a drop,
 * staged as real files in a new folder under %TEMP%. See clipboard_files.h; the data source is in
 * plat/plat_clip.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "clipboard_files.h"
#include "ops.h"
#include "util.h"

#include "plat/plat.h"
#include "plat/plat_clip.h"
#include "plat/plat_fileop.h"

enum { STAGE_PATH = 1024 };

typedef struct StagedItem {
    wchar_t *file, *folder;
    OpsId file_id, folder_id;
} StagedItem;

/* A folder that the source gave, below the folder "tree" of the stage. */
typedef struct StagedDir {
    wchar_t *path;
    OpsId id;
} StagedDir;

struct ClipboardFiles {
    PlatThread *worker;
    PlatClipHandoff *source;
    void (*wake)(void);
    wchar_t root[STAGE_PATH];
    OpsId root_id;
    StagedItem *items;
    StagedDir *dirs;            /* in the order that made them: a folder comes before the folders in it */
    int dir_count, dir_cap;
    const wchar_t **paths;      /* what to paste: the loose files and the top folders */
    int count, path_count;
    uint32_t error;
    PlatAtomic cancelled;
};

bool clipboard_has_virtual_files(void) { return plat_clip_has_virtual_files(); }

static bool cancelled(ClipboardFiles *job) { return plat_atomic_get(&job->cancelled) != 0; }

static void delete_file(const wchar_t *path, OpsId expected) {
    if (!path || !(expected.file || expected.volume)) return;
    wchar_t api[STAGE_PATH + 16];
    path_for_api(api, countof(api), path);
    PlatFile *h = plat_file_open(api, PLAT_OPEN_DELETE | PLAT_OPEN_ATTRS | PLAT_SHARE_READ | PLAT_SHARE_WRITE |
                                      PLAT_OPEN_NO_FOLLOW);
    if (!h) return;
    OpsId id;
    if (plat_fileop_index(h, &id.volume, &id.file, NULL) && ops_same(id, expected)) plat_file_delete_on_close(h, true);
    plat_file_close(h);
}

static void clean_stage(ClipboardFiles *job) {
    for (int i = 0; job->items && i < job->count; i++) {
        StagedItem *item = &job->items[i];
        delete_file(item->file, item->file_id);
        if (item->folder) ops_remove_new_folder(item->folder, item->folder_id);
        free(item->file);
        free(item->folder);
    }
    for (int i = job->dir_count - 1; i >= 0; i--) {   /* the deepest first */
        ops_remove_new_folder(job->dirs[i].path, job->dirs[i].id);
        free(job->dirs[i].path);
    }
    free(job->dirs);
    if (job->root[0]) ops_remove_new_folder(job->root, job->root_id);
    free(job->items);
    free(job->paths);
}

/* The folder parent\name of the stage, made at its first use. *made: this call made it. */
static uint32_t stage_dir(ClipboardFiles *job, const wchar_t *parent, const wchar_t *name, wchar_t *path, int cap, bool *made) {
    *made = false;
    if (!path_join(path, cap, parent, name)) return PLAT_ERR_FILENAME_EXCED_RANGE;
    for (int i = job->dir_count - 1; i >= 0; i--)
        if (!plat_path_cmp(job->dirs[i].path, path)) return 0;
    if (job->dir_count == job->dir_cap) {
        int c = job->dir_cap ? job->dir_cap * 2 : 16;
        StagedDir *d = realloc(job->dirs, (size_t)c * sizeof *d);
        if (!d) return PLAT_ERR_NOT_ENOUGH_MEMORY;
        job->dirs = d;
        job->dir_cap = c;
    }
    StagedDir *d = &job->dirs[job->dir_count];
    *d = (StagedDir){ .path = w_dup(path) };
    if (!d->path) return PLAT_ERR_NOT_ENOUGH_MEMORY;
    uint32_t error = ops_new_folder(parent, name);
    if (!error && !ops_identity(path, &d->id)) error = PLAT_ERR_ACCESS_DENIED;
    if (error) { free(d->path); return error; }
    job->dir_count++;
    *made = true;
    return 0;
}

static uint32_t stage_file(ClipboardFiles *job, PlatClipData *source, const PlatClipVirtual *desc, int i, const wchar_t *path) {
    StagedItem *item = &job->items[i];
    item->file = w_dup(path);
    if (!item->file) return PLAT_ERR_NOT_ENOUGH_MEMORY;
    wchar_t api[STAGE_PATH + 16];
    path_for_api(api, countof(api), path);
    PlatFile *output = plat_file_open(api, PLAT_OPEN_WRITE | PLAT_OPEN_ATTRS | PLAT_OPEN_DELETE | PLAT_SHARE_READ |
                                           PLAT_CREATE_NEW);
    if (!output) return plat_last_error();
    if (!plat_fileop_index(output, &item->file_id.volume, &item->file_id.file, NULL)) {
        uint32_t failure = plat_last_error();
        plat_file_delete_on_close(output, true);
        plat_file_close(output);
        return failure;
    }
    uint64_t written = 0;
    uint32_t error = plat_clip_virtual_save(source, i, output, desc->has_size, desc->size, &job->cancelled, &written);
    if (!error && desc->has_size && written != desc->size) error = PLAT_ERR_INVALID_DATA;
    if (!error && !plat_file_flush(output)) error = plat_last_error();
    /* the date of the source stays. The file is complete without it, so a failure does not matter */
    if (!error && desc->written) plat_file_set_times(output, 0, 0, desc->written);
    plat_file_close(output);
    return error;
}

/* An entry of a folder: its name is a path below the top folder, as "Folder\sub\a.txt". Each part must be a good name, so that
 * nothing goes out of the stage. */
static uint32_t stage_tree(ClipboardFiles *job, PlatClipData *source, const PlatClipVirtual *desc, int i, bool is_dir) {
    wchar_t name[PLAT_PATH_MAX], parent[STAGE_PATH], path[STAGE_PATH];
    bool made;
    wcscpy(name, desc->name);
    uint32_t error = stage_dir(job, job->root, L"tree", parent, countof(parent), &made);
    for (wchar_t *part = name, *next; !error && part; part = next) {
        wchar_t *end = part + wcscspn(part, L"\\/");
        next = *end && (end[1] || !is_dir) ? end + 1 : NULL;    /* a folder can have a separator at the end */
        *end = 0;
        if (ops_check_name(part) != OPS_NAME_OK) return PLAT_ERR_INVALID_NAME;
        if (!next && !is_dir) {
            if (!path_join(path, countof(path), parent, part)) return PLAT_ERR_FILENAME_EXCED_RANGE;
            return stage_file(job, source, desc, i, path);
        }
        error = stage_dir(job, parent, part, path, countof(path), &made);
        if (!error && made && part == name) job->paths[job->path_count++] = job->dirs[job->dir_count - 1].path;
        if (!error) wcscpy(parent, path);
    }
    return error;
}

static uint32_t stage_item(ClipboardFiles *job, PlatClipData *source, const PlatClipVirtual *desc, int i) {
    if (!wmemchr(desc->name, 0, countof(desc->name)) || (desc->has_attrs && (desc->attrs & PLAT_ATTR_REPARSE_POINT)))
        return PLAT_ERR_INVALID_NAME;
    bool is_dir = desc->has_attrs && (desc->attrs & PLAT_ATTR_DIRECTORY);
    if (is_dir || wcspbrk(desc->name, L"\\/")) return stage_tree(job, source, desc, i, is_dir);
    /* a loose file has a folder of its own, so that two files with one name do not meet */
    if (ops_check_name(desc->name) != OPS_NAME_OK) return PLAT_ERR_INVALID_NAME;
    StagedItem *item = &job->items[i];
    wchar_t leaf[24], folder[STAGE_PATH], path[STAGE_PATH];
    swprintf(leaf, countof(leaf), L"%d", i);
    if (!path_join(folder, countof(folder), job->root, leaf) || !path_join(path, countof(path), folder, desc->name))
        return PLAT_ERR_FILENAME_EXCED_RANGE;
    item->folder = w_dup(folder);
    if (!item->folder) return PLAT_ERR_NOT_ENOUGH_MEMORY;
    uint32_t error = ops_new_folder(job->root, leaf);
    if (error) return error;
    if (!ops_identity(folder, &item->folder_id)) return PLAT_ERR_ACCESS_DENIED;
    error = stage_file(job, source, desc, i, path);
    if (!error) job->paths[job->path_count++] = item->file;
    return error;
}

static uint32_t stage_all(ClipboardFiles *job, PlatClipData *source) {
    PlatClipVirtual *list = NULL;
    int n = 0;
    uint32_t error = plat_clip_virtual_list(source, &list, &n);
    if (!error) {
        job->count = n;
        job->items = calloc((size_t)job->count, sizeof *job->items);
        job->paths = calloc((size_t)job->count, sizeof *job->paths);
        error = job->items && job->paths ? 0 : PLAT_ERR_NOT_ENOUGH_MEMORY;
        for (int i = 0; !error && i < job->count; i++)
            error = cancelled(job) ? PLAT_ERR_CANCELLED : stage_item(job, source, &list[i], i);
    }
    free(list);
    return error;
}

static unsigned stage_worker(void *arg) {
    ClipboardFiles *job = arg;
    bool init = plat_thread_os_begin(PLAT_APARTMENT_SINGLE);
    PlatClipData *source = NULL;
    PlatResult hr = plat_clip_handoff_take(job->source, &source);
    job->error = PLAT_FAILED(hr) ? plat_fileop_err_of(hr) : stage_all(job, source);
    plat_clip_data_release(source);
    if (init) plat_thread_os_end();
    if (job->wake) job->wake();
    return 0;
}

ClipboardFiles *clipboard_stage_files(PlatClipData *source, void (*wake)(void)) {
    if (!source) return NULL;
    if (!plat_clip_data_has_virtual_files(source)) return NULL;
    ClipboardFiles *job = calloc(1, sizeof *job);
    if (!job) return NULL;
    wchar_t temp[PLAT_PATH_MAX], id[39], leaf[64];
    int n = plat_temp_dir(temp, countof(temp));
    bool root = n && n < countof(temp) && plat_guid_text(id);
    if (root) {
        swprintf(leaf, countof(leaf), L"Conqueror-attachments-%ls", id);
        root = path_join(job->root, countof(job->root), temp, leaf) && ops_new_folder(temp, leaf) == 0 &&
               ops_identity(job->root, &job->root_id);
    }
    job->wake = wake;
    if (root && (job->source = plat_clip_handoff(source)) != NULL) {
        job->worker = plat_thread_start(stage_worker, job);
        if (job->worker) return job;
        plat_clip_handoff_free(job->source);
    }
    clean_stage(job);
    free(job);
    return NULL;
}

ClipboardFiles *clipboard_stage_paste(void (*wake)(void)) {
    PlatClipData *source = plat_clip_get();
    if (!source) return NULL;
    ClipboardFiles *job = clipboard_stage_files(source, wake);
    plat_clip_data_release(source);
    return job;
}

bool clipboard_stage_done(ClipboardFiles *job, uint32_t *error) {
    if (!job || !plat_thread_join(job->worker, 0)) return false;
    if (error) *error = job->error;
    return true;
}

void clipboard_stage_cancel(ClipboardFiles *job) {
    if (job) plat_atomic_set(&job->cancelled, 1);
}

const wchar_t *const *clipboard_stage_paths(ClipboardFiles *job, int *count) {
    uint32_t error;
    *count = clipboard_stage_done(job, &error) && !error ? job->path_count : 0;
    return *count ? job->paths : NULL;
}

void clipboard_stage_free(ClipboardFiles *job) {
    if (!job) return;
    if (!plat_thread_join(job->worker, 0)) return;
    plat_thread_free(job->worker);
    clean_stage(job);
    free(job);
}
