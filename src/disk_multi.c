/* disk_multi.c: the model of a stick with several systems, and of Windows on a USB disk. See disk_multi.h. */
#include "disk_multi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_images.h"
#include "disk_write.h"
#include "disks.h"
#include "json.h"

#define MIB (1024ull * 1024ull)
#define GIB (1024ull * MIB)

int multi_add(WriteMulti *m, const char *file) {
    for (int i = 0; i < m->n; i++) if (!strcmp(m->item[i].file, file)) return 0;
    if (m->n == MULTI_MOST || strlen(file) >= sizeof m->item[0].file) return -1;
    MultiItem *x = &m->item[m->n++];
    memset(x, 0, sizeof *x);
    snprintf(x->file, sizeof x->file, "%s", file);
    return 1;
}
void multi_remove(WriteMulti *m, int i) {
    if (i < 0 || i >= m->n) return;
    memmove(m->item + i, m->item + i + 1, (size_t)(m->n - i - 1) * sizeof *m->item);
    m->n--;
    if (m->at == i + 1) m->at = -1;                     /* its answer goes to nobody */
    else if (m->at > i + 1) m->at--;
}
int multi_next(WriteMulti *m) {
    if (m->at) return -1;
    for (int i = 0; i < m->n; i++) if (!m->item[i].known) { m->at = i + 1; return i; }
    return -1;
}

static bool yes(const JsonNode *o, const char *key) { const JsonNode *x = json_get(o, key); return x && x->type == JSON_TRUE; }
static uint64_t size_of(const JsonNode *o, const char *key) { double v = json_get_num(o, key, 0); return v > 0 && v < 1e18 ? (uint64_t)v : 0; }

void multi_info(WriteMulti *m, const JsonNode *done) {
    int i = m->at - 1;
    m->at = 0;
    if (i < 0 || i >= m->n) return;
    MultiItem *x = &m->item[i];
    x->known = true;
    const char *kind = done ? json_get_str(done, "kind") : NULL, *name = json_get_str(done, "name"), *version = json_get_str(done, "version"), *pack = json_get_str(done, "pack");
    if (!kind) return;
    const JsonNode *files = json_get(done, "by_files");
    x->readable = true;
    x->disc = files && files->type == JSON_OBJECT && (!pack || !strcmp(pack, "none"));
    x->windows = !strcmp(kind, "windows");
    x->uefi = yes(files, "uefi");
    x->secure = yes(files, "secure");
    x->keeps = json_get_str(done, "persist") != NULL;
    x->size = size_of(done, "size");
    bool twice = name && version && strstr(name, version);
    snprintf(x->name, sizeof x->name, "%s%s%s", name && name[0] ? name : x->windows ? "Windows" : "", version && version[0] && !twice ? " " : "", version && !twice ? version : "");
}

const char *multi_item_no(const WriteMulti *m, int i) {
    const MultiItem *x = &m->item[i];
    if (!x->known) return NULL;
    if (!x->readable) return "Conqueror can't read this file";
    if (!x->disc) return "This isn't an ISO file with files that Conqueror can read";
    if (!x->uefi) return "It doesn't start PCs with UEFI";
    for (int k = 0; k < i; k++) if (x->windows && m->item[k].windows) return "A stick can have only one Windows";
    return NULL;
}

uint64_t multi_size(const WriteMulti *m) {
    uint64_t n = 48 * MIB;                              /* the menu, and the partition table */
    for (int i = 0; i < m->n; i++) n += m->item[i].size + m->item[i].size / 50 + 48 * MIB + (uint64_t)m->item[i].keep_gb * GIB;
    return n;
}

typedef struct Text { char *s; size_t n; bool bad; } Text;
static void put(Text *t, const char *s) {
    size_t k = s ? strlen(s) : 0;
    char *b = s ? realloc(t->s, t->n + k + 1) : NULL;
    if (!b) { t->bad = true; return; }
    memcpy(b + t->n, s, k + 1);
    t->s = b;
    t->n += k;
}
static void put_quoted(Text *t, const char *s) { char *q = image_quote(s); put(t, q); free(q); }
static char *text_end(Text *t) { if (t->bad) { free(t->s); return NULL; } return t->s; }

char *multi_json(const WriteMulti *m) {
    Text t = { 0 };
    put(&t, ",\"items\":[");
    for (int i = 0; i < m->n; i++) {
        char keep[64];
        put(&t, i ? ",{\"file\":" : "{\"file\":");
        put_quoted(&t, m->item[i].file);
        snprintf(keep, sizeof keep, ",\"persist\":%llu", (unsigned long long)m->item[i].keep_gb << 30);
        if (m->item[i].keep_gb > 0) put(&t, keep);
        put(&t, "}");
    }
    put(&t, "]");
    return text_end(&t);
}

void usbwin_info(WriteUsbWin *u, const JsonNode *done) {
    memset(u, 0, sizeof *u);
    u->known = true;
    const char *kind = done ? json_get_str(done, "kind") : NULL;
    if (!kind || strcmp(kind, "windows")) return;
    const JsonNode *l = json_get(done, "editions");
    for (const JsonNode *x = l && l->type == JSON_ARRAY ? l->child : NULL; x && u->n < MULTI_EDITIONS; x = x->next) {
        const char *name = json_get_str(x, "name");
        int index = (int)json_get_num(x, "index", 0);
        if (index < 1 || index > 64) continue;
        u->edition[u->n].index = index;
        u->edition[u->n].size = size_of(x, "size");
        snprintf(u->edition[u->n].name, sizeof u->edition[u->n].name, "%s", name && name[0] ? name : "Windows");
        /* the edition that most people have */
        if (name && strlen(name) > 4 && !strcmp(name + strlen(name) - 4, " Pro")) u->on = u->n;
        u->n++;
    }
    u->windows = u->n > 0;
}

/* ---- for disk_write.c -------------------------------------------------------------------------------------------------------------- */

bool multi_wrong(const WriteAsk *a, char *why, size_t cap) {
    const WriteMulti *m = &a->multi;
    uint64_t need = multi_size(m);
    char t[160], z[32];
    why[0] = 0;
    if (a->op == WRITE_USB_WINDOWS) {
        const WriteUsbWin *u = &a->usb;
        if (!a->file[0]) snprintf(why, cap, "Choose the ISO file of Windows first.");
        else if (!u->known) snprintf(why, cap, "Conqueror reads the file first.");
        else if (!u->windows) snprintf(why, cap, "This file has no Windows. Choose the ISO file of Windows from Microsoft.");
        else if (!a->n_targets) snprintf(why, cap, "Choose a USB disk.");
        need = u->n ? u->edition[u->on].size + u->edition[u->on].size / 10 + 256 * MIB : 0;
    } else {
        if (!m->n) snprintf(why, cap, "Add the ISO files first.");
        for (int i = 0; !why[0] && i < m->n; i++) {
            const char *no = multi_item_no(m, i);
            const char *leaf = m->item[i].file;
            for (const char *c = leaf; *c; c++) if (*c == '/' || *c == 0x5C) leaf = c + 1;
            if (!m->item[i].known) snprintf(why, cap, "Conqueror reads the files first.");
            else if (no) snprintf(why, cap, "%.150s can't go to the stick. %s.", leaf, no);
        }
        if (!why[0] && !a->n_targets) snprintf(why, cap, "Choose a stick.");
    }
    for (int i = 0; !why[0] && i < a->n_targets; i++) if (a->target[i]->size < need) {
        disk_title(a->target[i], t, sizeof t);
        disk_size_text(need, z, sizeof z);
        snprintf(why, cap, "%s is too small. This needs %s.", t, z);
    }
    return why[0] != 0;
}

char *multi_ask_json(const WriteAsk *a) {
    if (a->op == WRITE_STICKS) return multi_json(&a->multi);
    Text t = { 0 };
    char n[40];
    put(&t, ",\"file\":");
    put_quoted(&t, a->file);
    snprintf(n, sizeof n, ",\"index\":%d", a->usb.n ? a->usb.edition[a->usb.on].index : 0);
    put(&t, n);
    return text_end(&t);
}

void multi_end_text(const WriteAsk *a, int good, char *out, size_t cap) {
    if (a->op == WRITE_USB_WINDOWS) snprintf(out, cap, "Windows is on the disk. To start it, connect the disk to a PC and open the boot menu of the PC. The first start takes some minutes.");
    else if (good > 1) snprintf(out, cap, "%d sticks are ready and checked.", good);
    else snprintf(out, cap, "The stick is ready and checked. To start from it, open the boot menu of the PC, then choose a system.");
}
