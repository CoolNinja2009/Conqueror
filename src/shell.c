/* shell.c: what Windows knows about files, for display.
 *
 * Icons come from the system image list (the same pictures Explorer shows),
 * looked up by extension so the file itself is never touched (plat_shell_type_info),
 * and cached per extension as Bare images. Drives are read on
 * a background thread: a disconnected share or an empty card reader can block
 * for seconds, and the UI must not. */
#include "app.h"
#include "picker.h"
#include "db.h"

#include "plat/plat.h"
#include "plat/plat_shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool picker_one(const wchar_t *initial, bool folders_only, const wchar_t *title,
                const PlatFileType *types, int type_count, wchar_t *path, int cap) {
    wchar_t **items = NULL;
    bool supported = type_count <= 1 || (type_count == 2 && !wcscmp(types[1].pattern, L"*.*"));
    int count = !supported ? -1 : picker_run(folders_only ? L"folder" : L"open", initial, title,
                                               type_count ? types[0].pattern : NULL, &items);
    if (count >= 0) {
        bool ok = count == 1 && (int)wcslen(items[0]) < cap;
        if (ok) wcscpy(path, items[0]);
        for (int i = 0; i < count; i++) free(items[i]);
        free(items);
        return ok;
    }
    return plat_shell_pick(initial, folders_only, title, types, type_count, path, cap);
}

bool shell_pick_folder(const wchar_t *initial, wchar_t *path, int cap) {
    return picker_one(initial, true, NULL, NULL, 0, path, cap);
}

/* Several files (and only files): their full paths in *out, a malloc'd array of malloc'd strings. */
int shell_pick_files(const wchar_t *initial, const wchar_t *title, wchar_t ***out) {
    int n = picker_run(L"multi", initial, title, NULL, out);
    if (n >= 0) return n;
    return plat_shell_pick_files(initial, title, out);
}

static bool code_executable(const wchar_t *path) {
#ifdef _WIN32
    return _wcsicmp(path_leaf(path), L"Code.exe") == 0 && plat_shell_is_program(path);
#else
    const wchar_t *leaf = path_leaf(path);          /* the packages of the systems have three names for it */
    return (!wcscmp(leaf, L"code") || !wcscmp(leaf, L"code-oss") || !wcscmp(leaf, L"codium")) && plat_shell_is_program(path);
#endif
}

static bool code_path(wchar_t *out, int cap) {
    char setting[ADDR_MAX * 3];
    if (db_get_text("integrations.code", setting, sizeof setting)) {
        w_from_u8(out, cap, setting, -1);
        return code_executable(out);
    }
#ifndef _WIN32
    static const wchar_t *const names[] = { L"code", L"code-oss", L"codium" };
    for (int i = 0; i < countof(names); i++)
        if (fs_find_tool(L"CONQUEROR_CODE", names[i], out, cap) && code_executable(out)) return true;
    return false;
#else
    static const struct { PlatKnownFolder base; const wchar_t *leaf; } installs[] = {
        { PLAT_FOLDER_LOCAL_APPDATA, L"Programs\\Microsoft VS Code\\Code.exe" },
        { PLAT_FOLDER_PROGRAM_FILES, L"Microsoft VS Code" PLAT_SEPW L"Code.exe" },
    };
    for (int i = 0; i < countof(installs); i++) {
        wchar_t *base = plat_known_folder(installs[i].base, PLAT_KNOWN_DONT_VERIFY);
        if (!base) continue;
        bool found = path_join(out, cap, base, installs[i].leaf) && code_executable(out);
        free(base);
        if (found) return true;
    }
    return fs_find_tool(L"CONQUEROR_CODE", L"Code.exe", out, cap) && code_executable(out);
#endif
}

void ui_locate_code(void) {
    static const PlatFileType types[] = { { L"VS Code executable", W_WIDE(W_CODE) } };
    wchar_t exe[ADDR_MAX];
    if (!picker_one(NULL, false, L"Locate " W_WIDE(W_CODE), types, 1, exe, ADDR_MAX)) return;
    if (!code_executable(exe)) { app_toast("Select " W_CODE " from your VS Code installation."); return; }
    char path[ADDR_MAX * 3];
    u8_from_w(path, sizeof path, exe, -1);
    db_set_text("integrations.code", path);
    app_toast("Saved the VS Code location.");
}

void ui_locate_mpv(void) {
    static const PlatFileType types[] = { { L"mpv executable", PLAT_SEPC == '/' ? L"mpv;ConquerorPlayer" : L"mpv.exe;mpv.com;ConquerorPlayer.exe" } };
    wchar_t exe[ADDR_MAX];
    if (!picker_one(NULL, false, L"Locate mpv" PLAT_EXE, types, 1, exe, ADDR_MAX)) return;
    if (!player_set_mpv(exe)) { app_toast("Select an executable file, such as mpv" W_EXE "."); return; }
    app_toast("Saved the mpv location.");
}

void ui_open_code(const wchar_t *const *paths, int n) {
    if (!paths || n <= 0) { app_toast("Select files or open a folder first."); return; }
    wchar_t exe[ADDR_MAX], workdir[ADDR_MAX];
    if (!code_path(exe, ADDR_MAX) || !path_parent(exe, workdir, ADDR_MAX)) {
        app_toast("VS Code is unavailable. Use Locate Code in Ctrl+K to choose " W_CODE ".");
        return;
    }
    wchar_t cmd[32767];
    int at = 0;
    bool ok = win_arg_append(cmd, countof(cmd), &at, exe) && win_arg_append(cmd, countof(cmd), &at, L"--new-window");
    for (int i = 0; i < n && ok; i++) {
        wchar_t api[ADDR_MAX + 16];
        if (!paths[i] || !paths[i][0]) return;
        path_for_api(api, countof(api), paths[i]);
        if (plat_attrs(api) == PLAT_ATTR_INVALID) {
            app_toast("A selected path is unavailable. Refresh and try again.");
            return;
        }
        ok = win_arg_append(cmd, countof(cmd), &at, paths[i]);
    }
    if (!ok) { app_toast("Select fewer paths to open in VS Code at once."); return; }
    PlatProcSpec spec = { .exe = exe, .cmdline = cmd, .cwd = workdir };
    PlatProc *proc = plat_proc_start(&spec);
    if (!proc) {
        app_toast("Couldn't open VS Code (" W_ERROR " %lu).", (unsigned long)plat_last_error());
        return;
    }
    plat_proc_free(proc);
}

/* ---- icons ------------------------------------------------------------------------------ */

static BareImage image_from_pixels(unsigned char *px, int size) {
    BareImage img = px ? bare_image_from_pixels(size, size, px) : 0;
    free(px);
    return img;
}

/* A system image list icon, 48 or 256 px square. */
static BareImage image_from_index(int index, bool big) {
    return image_from_pixels(plat_shell_icon_pixels(index, big), big ? 256 : 48);
}

/* ---- types by extension ------------------------------------------------------------------ */

/* Types resolve on a worker: the shell's lookups can take a while the first time a handler loads
 * (hundreds of ms for some), and a frame must never wait for them. Until a type is ready its rows
 * show a generic glyph and "EXT File"; the worker wakes the UI when the real ones are in. */
enum { TYPE_QUEUED, TYPE_RESOLVED, TYPE_READY };

typedef struct TypeSlot {
    char ext[32];
    bool used;
    PlatAtomic state;               /* TYPE_*: the worker moves QUEUED -> RESOLVED, the UI RESOLVED -> READY */
    PlatAtomic want_big;            /* 1: asked for, 2: pixels in big_px */
    int index;
    char name[80];                  /* from the worker */
    unsigned char *px, *big_px;     /* from the worker, made into images by the UI */
    bool seen;                      /* the worker answered */
    unsigned char *seen_px;         /* ... with this small icon, which types.cache does not have */
    const struct TypeKept *kept;    /* what the type looked like in the last run, until the worker answers */
    ShellType type;
} TypeSlot;

static TypeSlot types[1024];
static TypeSlot folder_slot;
static TypeSlot other_slot;             /* all types that come after the table is full */

static PlatLock type_lock = PLAT_LOCK_INIT;
static TypeSlot *type_queue[2048];
static int type_head, type_tail;
static PlatEvent *type_event;
static PlatThread *type_thread;
static PlatAtomic type_stop;

/* The names and small icons of the last run (types.cache in the cache folder). The shell needs up to 5 ms for each type, so without
 * them the icons of a full folder come in one after the other. The worker still asks the shell for each type: a change shows then. */
#define TYPE_PX (48 * 48 * 4)
#define TYPES_KEPT 256
typedef struct TypeKept { char ext[32], name[80]; uint32_t icon; unsigned char px[TYPE_PX]; } TypeKept;   /* icon: 0 no picture */
typedef struct TypeFile { char magic[8]; uint32_t size, count; } TypeFile;
static const char type_magic[8] = "CQTYPE1";
static TypeKept *kept;
static int kept_count;
static bool kept_changed;

static void kept_path(wchar_t *out, int cap, const wchar_t *leaf) {
    wchar_t dir[PLAT_PATH_MAX];
    db_cache_dir(dir, countof(dir));
    if (!path_join(out, cap, dir, leaf)) out[0] = 0;
}

static void kept_load(void) {
    wchar_t path[PLAT_PATH_MAX + 32];
    kept_path(path, countof(path), L"types.cache");
    PlatFile *f = path[0] ? plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_OPEN_SEQUENTIAL) : NULL;
    if (!f) return;
    TypeFile h;
    if (plat_file_read_all(f, &h, sizeof h) && !memcmp(h.magic, type_magic, sizeof h.magic) && h.size == sizeof(TypeKept) && h.count && h.count <= TYPES_KEPT) {
        TypeKept *k = malloc(sizeof *k * h.count);
        if (k && plat_file_read_all(f, k, sizeof *k * h.count)) {
            for (uint32_t i = 0; i < h.count; i++) k[i].ext[sizeof k[i].ext - 1] = 0, k[i].name[sizeof k[i].name - 1] = 0;
            kept = k;
            kept_count = (int)h.count;
        } else free(k);
    }
    plat_file_close(f);
}

static const TypeKept *kept_find(const char *ext) {
    for (int i = 0; i < kept_count; i++) if (!strcmp(kept[i].ext, ext)) return &kept[i];
    return NULL;
}

/* At the end, when a type is new or different: this run first, then what is left of the older runs. */
static void kept_save(void) {
    if (!kept_changed) return;
    wchar_t to[PLAT_PATH_MAX + 32], tmp[PLAT_PATH_MAX + 32];
    kept_path(to, countof(to), L"types.cache");
    kept_path(tmp, countof(tmp), L"types.cache.tmp");
    TypeKept *all = calloc(TYPES_KEPT, sizeof *all);
    wchar_t dir[PLAT_PATH_MAX];
    db_cache_dir(dir, countof(dir));
    plat_make_dirs(dir);
    PlatFile *f = all && to[0] && tmp[0] ? plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS) : NULL;
    if (!f) { free(all); return; }
    int n = 0;
    for (int i = 0; i < countof(types) && n < TYPES_KEPT; i++) {
        const TypeSlot *s = &types[i];
        if (!s->used || !s->seen) continue;
        strcpy(all[n].ext, s->ext);
        memcpy(all[n].name, s->type.name, sizeof all[n].name);
        const unsigned char *px = s->seen_px ? s->seen_px : s->kept && s->kept->icon ? s->kept->px : NULL;
        all[n].icon = px != NULL;
        if (px) memcpy(all[n].px, px, TYPE_PX);
        n++;
    }
    for (int i = 0, own = n; i < kept_count && n < TYPES_KEPT; i++) {
        bool have = false;
        for (int k = 0; k < own && !have; k++) have = !strcmp(all[k].ext, kept[i].ext);
        if (!have) all[n++] = kept[i];
    }
    TypeFile h = { .size = sizeof(TypeKept), .count = (uint32_t)n };
    memcpy(h.magic, type_magic, sizeof h.magic);
    bool ok = n > 0 && plat_file_write_all(f, &h, sizeof h) && plat_file_write_all(f, all, sizeof *all * (size_t)n);
    plat_file_close(f);
    if (!ok || !plat_move(tmp, to, PLAT_MOVE_REPLACE)) plat_delete_file(tmp);
    free(all);
}

static void type_enqueue(TypeSlot *s) {
    plat_lock(&type_lock);
    if (type_tail - type_head < countof(type_queue)) type_queue[type_tail++ % countof(type_queue)] = s;
    plat_unlock(&type_lock);
    plat_event_set(type_event);
}

static void resolve_type(TypeSlot *s) {
    wchar_t probe[48];
    bool folder = false;
    if (s == &folder_slot) {
        wcscpy(probe, L"folder");
        folder = true;
    } else if (s->ext[0]) {
        wcscpy(probe, L"file.");
        w_from_u8(probe + 5, countof(probe) - 5, s->ext, -1);
    } else {
        wcscpy(probe, L"file");
    }
    wchar_t type_name[80];
    s->index = plat_shell_type_info(probe, folder, type_name, countof(type_name));
    u8_from_w(s->name, sizeof s->name, type_name, -1);
    s->px = plat_shell_icon_pixels(s->index, false);
}

static unsigned type_worker(void *arg) {
    (void)arg;
    bool com = plat_thread_os_begin(PLAT_APARTMENT_UI);
    while (!plat_atomic_get(&type_stop)) {
        TypeSlot *s = NULL;
        plat_lock(&type_lock);
        if (type_head < type_tail) s = type_queue[type_head++ % countof(type_queue)];
        plat_unlock(&type_lock);
        if (!s) { plat_wait(type_event, PLAT_FOREVER); continue; }
        if (plat_atomic_get(&s->state) == TYPE_QUEUED) {
            resolve_type(s);
            plat_atomic_set(&s->state, TYPE_RESOLVED);
        }
        if (plat_atomic_get(&s->want_big) == 1) {
            s->big_px = plat_shell_icon_pixels(s->index, true);
            plat_atomic_set(&s->want_big, 2);
        }
        app_wake();
    }
    if (com) plat_thread_os_end();
    return 0;
}

/* The UI's side: takes in what the worker finished. */
static TypeSlot *settle(TypeSlot *s) {
    if (plat_atomic_get(&s->state) == TYPE_RESOLVED) {
        if (s->name[0]) memcpy(s->type.name, s->name, sizeof s->type.name);
        if (s == &folder_slot) s->type.icon = image_from_pixels(s->px, 48);
        else {
            bool same = s->kept && (s->px ? s->kept->icon && !memcmp(s->px, s->kept->px, TYPE_PX) : !s->kept->icon);
            if (!same) {
                if (s->type.icon) bare_image_free(s->type.icon);
                s->type.icon = s->px ? bare_image_from_pixels(48, 48, s->px) : 0;
            }
            if (!same || strcmp(s->kept->name, s->type.name)) kept_changed = true;
            s->seen = true;
            if (same) free(s->px);
            else s->kept = NULL, s->seen_px = s->px;
        }
        s->px = NULL;
        plat_atomic_set(&s->state, TYPE_READY);
    }
    if (plat_atomic_get(&s->want_big) == 2 && !s->type.big) {
        s->type.big = image_from_pixels(s->big_px, 256);
        s->big_px = NULL;
    }
    return s;
}

/* The one every folder needs: resolved once, in shell_init. */
static void resolve_folder(void) {
    if (folder_slot.used) return;
    folder_slot.used = true;
    snprintf(folder_slot.type.name, sizeof folder_slot.type.name, "File folder");
    resolve_type(&folder_slot);
    plat_atomic_set(&folder_slot.state, TYPE_RESOLVED);
}

ShellType *shell_folder_type(void) {
    resolve_folder();
    return &settle(&folder_slot)->type;
}

static TypeSlot *slot_of(const char *from, int n) {
    char ext[32];
    if (n <= 0 || n >= (int)sizeof ext) n = 0;
    for (int i = 0; i < n; i++) {
        char c = from[i];
        ext[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    ext[n] = 0;
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ (unsigned char)ext[i]) * 16777619u;
    for (int k = 0; k < countof(types); k++) {
        TypeSlot *s = &types[(h + (uint32_t)k) & (countof(types) - 1)];
        if (s->used && strcmp(s->ext, ext) == 0) return settle(s);
        if (!s->used) {
            s->used = true;
            strcpy(s->ext, ext);
            /* until the shell answers: "PDF File", like Explorer for a type it doesn't know */
            char up[32];
            for (int i = 0; i <= n; i++) up[i] = (ext[i] >= 'a' && ext[i] <= 'z') ? (char)(ext[i] - 32) : ext[i];
            snprintf(s->type.name, sizeof s->type.name, n ? "%s File" : "File", up);
            s->kept = kept_find(s->ext);
            if (s->kept) {
                if (s->kept->name[0]) memcpy(s->type.name, s->kept->name, sizeof s->type.name);
                if (s->kept->icon) s->type.icon = bare_image_from_pixels(48, 48, s->kept->px);
            }
            type_enqueue(s);
            return s;
        }
    }
    if (!other_slot.used) {
        other_slot.used = true;
        strcpy(other_slot.type.name, "File");
        type_enqueue(&other_slot);
    }
    return settle(&other_slot);
}

static TypeSlot *slot_for(const FsEntry *e) {
    if (fs_is_dir(e)) { shell_folder_type(); return &folder_slot; }
    return slot_of(e->name + e->ext, e->name_len - e->ext);
}

void shell_types_warm(void) {
    static const char *const common[] = { "txt", "pdf", "jpg", "png", "zip", "docx", "xlsx", "mp4", "mp3", "exe", "json", "md", "html", "csv", "log", "lnk",
        "pptx", "jpeg", "gif", "webp", "svg", "heic", "mkv", "mov", "wav", "flac", "7z", "rar", "iso", "msi", "dll", "ini", "xml", "yaml", "yml", "toml",
        "js", "ts", "css", "py", "c", "h", "cpp", "rs", "go", "java", "cs", "sh", "bat", "ps1", "doc", "xls", "url", "torrent", "psd", "ttf", "bin", "dat", "db", "" };
    shell_folder_type();
    for (int i = 0; i < countof(common); i++) slot_of(common[i], (int)strlen(common[i]));
}

ShellType *shell_type(const FsEntry *e) { return &slot_for(e)->type; }

/* A symbolic link shows "Link" on Linux. On Windows Explorer shows the type of the name, and so does the list. */
const char *shell_type_name(const FsEntry *e) {
#ifndef _WIN32
    if ((e->attrs & FS_ATTR_REPARSE) && !(e->attrs & FS_ATTR_RECALL)) return "Link";   /* a seed is a link too, but the user sees a file */
#endif
    return shell_type(e)->name;
}

BareImage shell_big_icon(const FsEntry *e) {
    if (L.lines) return 0;
    TypeSlot *s = slot_for(e);
    if (!s->type.big && plat_atomic_cas(&s->want_big, 1, 0) == 0) {
        if (s == &folder_slot) {   /* resolved on this thread already */
            s->type.big = image_from_index(s->index, true);
            plat_atomic_set(&s->want_big, 2);
        } else {
            type_enqueue(s);
        }
    }
    return s->type.big;
}

/* pending: the small icon's pixels from shell_path_icon_prefetch, made into a picture on first use */
typedef struct PathIcon {
    wchar_t path[PLAT_PATH_MAX];
    BareImage normal, big;
    int index;
    unsigned char *pending;
} PathIcon;
static PathIcon path_icons[160];
static int path_icon_count, path_icon_next;   /* path_icon_next: the oldest entry, replaced when full */

static int path_index(const wchar_t *path) {
    int index = -1;
    plat_shell_item(path, NULL, 0, &index);
    return index;
}

static PathIcon *path_icon_find(const wchar_t *path) {
    for (int i = 0; i < path_icon_count; i++)
        if (plat_path_ncmp(path_icons[i].path, path, PLAT_PATH_MAX - 1) == 0) return &path_icons[i];   /* a longer path is stored cut */
    return NULL;
}

/* The shell takes about 5 ms for each special folder the first time. Pinned folders are looked up here,
 * while the GPU device is made, so the first frame only turns their pixels into pictures. No Bare calls: there
 * is no window yet. */
void shell_path_icon_prefetch(const wchar_t *path) {
    if (path_icon_find(path) || path_icon_count >= countof(path_icons)) return;
    PathIcon *p = &path_icons[path_icon_count++];
    wcsncpy(p->path, path, PLAT_PATH_MAX - 1);
    p->index = path_index(path);
    p->pending = plat_shell_icon_pixels(p->index, false);
}

BareImage shell_path_icon(const wchar_t *path, bool big) {
    if (L.lines && !big) return 0;
    PathIcon *p = path_icon_find(path);
    if (!p) {
        if (path_icon_count < countof(path_icons)) {
            p = &path_icons[path_icon_count++];
        } else {
            /* Full: replace the oldest entry. A frame can still draw its pictures, so they are freed
               only after a whole round of replacements. */
            static BareImage retired[2][countof(path_icons)];
            p = &path_icons[path_icon_next];
            for (int k = 0; k < 2; k++) {
                if (retired[k][path_icon_next]) bare_image_free(retired[k][path_icon_next]);
                retired[k][path_icon_next] = k ? p->big : p->normal;
            }
            free(p->pending);
            memset(p, 0, sizeof *p);
            path_icon_next = (path_icon_next + 1) % countof(path_icons);
        }
        memset(p->path, 0, sizeof p->path);
        wcsncpy(p->path, path, PLAT_PATH_MAX - 1);
        p->index = path_index(path);
        p->normal = image_from_index(p->index, false);
    } else if (p->pending) {
        p->normal = image_from_pixels(p->pending, 48);   /* frees the pixels */
        p->pending = NULL;
    }
    if (big && !p->big) p->big = image_from_index(p->index, true);
    return big ? p->big : p->normal;
}

/* ---- places ------------------------------------------------------------------------------- */

int shell_places(Place *out, int max) {
    static const struct { PlatKnownFolder id; uint32_t glyph; const char *key; } known[] = {
        { PLAT_FOLDER_DESKTOP, IC_DESKTOP, "desktop" },     { PLAT_FOLDER_DOWNLOADS, IC_DOWNLOAD, "downloads" },
        { PLAT_FOLDER_DOCUMENTS, IC_DOCUMENTS, "documents" }, { PLAT_FOLDER_PICTURES, IC_PICTURES, "pictures" },
        { PLAT_FOLDER_MUSIC, IC_MUSIC, "music" },           { PLAT_FOLDER_VIDEOS, IC_VIDEO, "videos" },
    };
    int n = 0;
    for (int i = 0; i < countof(known) && n < max; i++) {
        /* DONT_VERIFY: a folder on a drive that isn't ready yet (Music on F: at sign-in) is still a place. With
           the check, Windows gives no path, the place is gone for the whole run, and its pin loses its icon. */
        wchar_t *path = plat_known_folder(known[i].id, PLAT_KNOWN_DONT_VERIFY);
        if (path) {
            Place *p = &out[n];
            memset(p, 0, sizeof *p);
            wcsncpy(p->path, path, countof(p->path) - 1);
            p->path[countof(p->path) - 1] = 0;
            wchar_t *def = plat_known_folder(known[i].id, PLAT_KNOWN_DEFAULT_PATH | PLAT_KNOWN_DONT_VERIFY);
            if (def) wcsncpy(p->def, def, countof(p->def) - 1);
            free(def);
            p->key = known[i].key;
            /* The name takes 3 ms for each folder. A process that got ready before its start (plat_spare.h) asked for it then. */
            static struct { wchar_t path[PLAT_PATH_MAX]; char name[128]; } known_name[countof(known)];
            if (wcscmp(known_name[i].path, path)) {
                wchar_t name[PLAT_PATH_MAX];
                bool ok = plat_shell_item(path, name, countof(name), NULL) && name[0];
                u8_from_w(known_name[i].name, sizeof known_name[i].name, ok ? name : path_leaf(path), -1);
                wcsncpy(known_name[i].path, path, PLAT_PATH_MAX - 1);
            }
            memcpy(p->name, known_name[i].name, sizeof p->name);
            p->glyph = known[i].glyph;
            n++;
        }
        free(path);
    }
    return n;
}

/* ---- drives (background) -------------------------------------------------------------------- */

static PlatLock drive_lock = PLAT_LOCK_INIT;
static Drive drives[DRIVES_MAX];
static int drive_icon_index[DRIVES_MAX];
static BareImage drive_icons[DRIVES_MAX][2];
static int drive_count;
static PlatEvent *drive_event;
static PlatThread *drive_thread;
static PlatAtomic drive_stop;

static unsigned drive_worker(void *arg) {
    (void)arg;
    bool com = plat_thread_os_begin(PLAT_APARTMENT_SINGLE);
    while (!drive_stop) {
        static Drive found[DRIVES_MAX];   /* only this thread */
        static wchar_t roots[DRIVES_MAX][PLAT_PATH_MAX];
        int idx[DRIVES_MAX];
        int n = 0;
        uint32_t old_mode = plat_quiet_errors_begin();
        int count = plat_drive_roots(roots[0], PLAT_PATH_MAX, DRIVES_MAX);
        for (int i = 0; i < count && !drive_stop; i++) {
            Drive *d = &found[n];
            memset(d, 0, sizeof *d);
            wcscpy(d->root, roots[i]);
            d->type = (uint32_t)plat_drive_type(d->root);
            uint64_t total, freeb;
            d->ready = plat_disk_space(d->root, NULL, &total, &freeb);
            if (d->ready) { d->total = total; d->free = freeb; }
            wchar_t name[PLAT_PATH_MAX];
            idx[n] = -1;
            if (plat_shell_item(d->root, name, countof(name), &idx[n]))
                u8_from_w(d->label, sizeof d->label, name, -1);
            if (!d->label[0]) {
                char root8[100];
                u8_from_w(root8, sizeof root8, d->root, -1);
                snprintf(d->label, sizeof d->label, "Drive (%s)", root8);
            }
            n++;
        }
        plat_quiet_errors_end(old_mode);
        plat_lock(&drive_lock);
        memcpy(drives, found, sizeof(Drive) * (size_t)n);
        for (int i = 0; i < n; i++) {
            if (drive_icon_index[i] != idx[i]) {   /* the main thread remakes these images */
                drive_icon_index[i] = idx[i];
                drive_icons[i][0] = drive_icons[i][1] = (BareImage)-1;
            }
        }
        drive_count = n;
        plat_unlock(&drive_lock);
        app_wake();
        plat_wait(drive_event, 15000);
    }
    if (com) plat_thread_os_end();
    return 0;
}

int shell_drives(Drive *out, int max) {
    plat_lock_shared(&drive_lock);
    int n = drive_count < max ? drive_count : max;
    memcpy(out, drives, sizeof(Drive) * (size_t)n);
    plat_unlock_shared(&drive_lock);
    return n;
}

int shell_drive_of(const Drive *d, int n, const wchar_t *path) {
    int best = -1;
    size_t len = 0;
    for (int i = 0; path && i < n; i++) {
        size_t k = wcslen(d[i].root);
        if (k > PLAT_ROOT_LEN && plat_is_sep(d[i].root[k - 1])) k--;
        if (k <= len || plat_path_ncmp(path, d[i].root, k)) continue;
        if (path[k] && !plat_is_sep(path[k]) && !plat_is_sep(d[i].root[k - 1])) continue;
        best = i;
        len = k;
    }
    return best;
}

bool shell_is_drive(const wchar_t *path) {
    if (path_is_root(path)) return true;
    bool found = false;
    plat_lock_shared(&drive_lock);
    for (int i = 0; i < drive_count && !found; i++) found = drives[i].root[0] && plat_path_cmp(drives[i].root, path) == 0;
    plat_unlock_shared(&drive_lock);
    return found;
}

const char *shell_drive_tag(const Drive *d, char *out, int cap) {
#ifdef _WIN32
    snprintf(out, (size_t)cap, "%c:", (char)d->root[0]);
#else
    snprintf(out, (size_t)cap, "%s", d->label);
#endif
    return out;
}

void shell_refresh_drives(void) { if (drive_event) plat_event_set(drive_event); }

BareImage shell_drive_icon(const wchar_t *root, bool big) {
    BareImage img = 0;
    int idx = -1, slot = -1;
    plat_lock_shared(&drive_lock);
    for (int i = 0; i < drive_count; i++)
        if (plat_path_cmp(drives[i].root, root) == 0) {
            slot = i;
            idx = drive_icon_index[i];
            img = drive_icons[i][big ? 1 : 0];
        }
    plat_unlock_shared(&drive_lock);
    if (slot < 0) return 0;
    if (img == (BareImage)-1 || (big && !img)) {
        BareImage made = image_from_index(idx, big);
        plat_lock(&drive_lock);
        if (drive_icon_index[slot] == idx) drive_icons[slot][big ? 1 : 0] = made;
        plat_unlock(&drive_lock);
        img = made;
    }
    return img == (BareImage)-1 ? 0 : img;
}

/* ---- system settings ------------------------------------------------------------------------ */

#ifdef __linux__
static PlatLook desktop(void) {
    PlatLook l;
    plat_shell_look(&l);
    return l;
}
bool shell_dark_mode(void) { return desktop().dark; }
BareColor shell_accent(void) {
    PlatLook l = desktop();
    return l.has_accent ? BARE_RGB(l.accent[0], l.accent[1], l.accent[2]) : BARE_RGB(0, 120, 212);
}
#else
bool shell_dark_mode(void) {
    uint32_t v = 1;
    if (!plat_reg_dword(PLAT_REG_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"AppsUseLightTheme", &v))
        return true;
    return v == 0;
}

BareColor shell_accent(void) {
    uint32_t v = 0;
    if (plat_reg_dword(PLAT_REG_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", &v))
        return BARE_RGB(v & 255, (v >> 8) & 255, (v >> 16) & 255);   /* stored as 0xAABBGGRR */
    return BARE_RGB(0, 120, 212);
}
#endif

bool shell_reduced_motion(void) {
    return !plat_shell_animations();
}

/* Through Bare, so that BARE_CONTRAST can replace the system answer for captures. */
static BareContrast last_contrast;

bool shell_high_contrast(void) {
    if (bare_system_contrast(&last_contrast)) return true;
#ifdef __linux__
    /* A Linux desktop only says that the user wants more contrast. The colours are black and white, with a clear selection. */
    PlatLook l = desktop();
    if (l.contrast && !getenv("BARE_CONTRAST")) {
        BareColor white = BARE_RGB(255, 255, 255), black = BARE_RGB(0, 0, 0);
        last_contrast = (BareContrast){ .on = true, .window = l.dark ? black : white, .text = l.dark ? white : black,
            .hot = l.dark ? BARE_RGB(255, 255, 0) : BARE_RGB(0, 0, 160), .gray = l.dark ? BARE_RGB(170, 170, 170) : BARE_RGB(85, 85, 85),
            .highlight = l.dark ? BARE_RGB(26, 235, 255) : BARE_RGB(55, 0, 110), .highlight_text = l.dark ? black : white,
            .button = l.dark ? black : white, .button_text = l.dark ? white : black };
        return true;
    }
#endif
    return false;
}

const BareContrast *shell_contrast(void) { return &last_contrast; }

const char *shell_error_text(uint32_t error) {
    static char text[300];
    if (plat_error_text(error, text, (int)sizeof text) <= 0) snprintf(text, sizeof text, "error %u", error);
    return text;
}

void shell_copy_paths(const wchar_t *const *paths, int count) {
    size_t chars = 1;
    for (int i = 0; i < count; i++) chars += wcslen(paths[i]) + 2;
    wchar_t *w = malloc(chars * sizeof(wchar_t));
    if (!w) return;
    size_t at = 0;
    for (int i = 0; i < count; i++) {
        size_t n = wcslen(paths[i]);
        memcpy(w + at, paths[i], n * sizeof(wchar_t));
        at += n;
        if (i + 1 < count) { w[at++] = L'\r'; w[at++] = L'\n'; }
    }
    w[at] = 0;
    plat_shell_clip_text(w);
    free(w);
}

/* ---- lifetime --------------------------------------------------------------------------------- */

void shell_init(void) {
    plat_shell_icons_init();
    for (int i = 0; i < 26; i++) drive_icon_index[i] = -2;
    type_event = plat_event_new(false, false);
    type_thread = plat_thread_start(type_worker, NULL);
    drive_event = plat_event_new(false, false);
    drive_thread = plat_thread_start(drive_worker, NULL);
    kept_load();
    resolve_folder();
}

void shell_quit(void) {
    /* A worker that does not end in time (a hung network drive) still waits on its event: keep that event. The
     * process exit ends the worker. */
    bool drive_ended = true, type_ended = true;
    if (drive_thread) {
        plat_atomic_set(&drive_stop, 1);
        plat_event_set(drive_event);
        drive_ended = plat_thread_join(drive_thread, 2000);
        plat_thread_free(drive_thread);
    }
    if (drive_event && drive_ended) plat_event_free(drive_event);
    if (type_thread) {
        plat_atomic_set(&type_stop, 1);
        plat_event_set(type_event);
        type_ended = plat_thread_join(type_thread, 2000);
        plat_thread_free(type_thread);
    }
    if (type_event && type_ended) plat_event_free(type_event);
    kept_save();
}

/* ---- the app's own icon ---------------------------------------------------------------------------- */

/* The ids in app.rc: the window icon (ICON) and the brand image (RCDATA) of each APP_ICON_*. */
static const int icon_ids[APP_ICON_COUNT] = { 1, 2, 3 };
static const int brand_ids[APP_ICON_COUNT] = { 2, 4, 5 };

static BareImage brand_image(int i) {
    static bool tried[APP_ICON_COUNT];
    static BareImage img[APP_ICON_COUNT];
    if (!tried[i]) {
        tried[i] = true;
        int size = 0;
        const void *bytes = plat_shell_app_data(brand_ids[i], &size);
        if (bytes) img[i] = bare_image_from_memory(bytes, size);
    }
    return img[i];
}

BareImage shell_brand(void) {
    int i = app.app_icon >= 0 && app.app_icon < APP_ICON_COUNT ? app.app_icon : APP_ICON_GRAPHITE;
    BareImage img = brand_image(i);
    return img ? img : brand_image(APP_ICON_GRAPHITE);   /* a build without the other images shows graphite */
}

void shell_app_icon_set(int icon) {
    if (icon < 0 || icon >= APP_ICON_COUNT) icon = APP_ICON_GRAPHITE;
    app.app_icon = icon;
    plat_shell_window_icon(icon_ids[icon]);
}
