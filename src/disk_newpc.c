/* disk_newpc.c: see disk_newpc.h. */
#include "disk_newpc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_images.h"

bool newpc_chosen(const NewPcAsk *a, const DiskInfo *d, const DiskPartInfo *p) {
    return a->disk && d && p && disk_same(a->disk, d) && !strcmp(a->disk->path, d->path) && a->part == p->number && a->start == p->start;
}

bool newpc_wrong(const NewPcAsk *a, char *why, size_t cap) {
    const char *t = NULL;
    if (!a->disk || !a->part) t = "Choose the Windows drive first.";
    else if (a->disk->health.level == DISK_HEALTH_FAILING) t = "This disk is failing, and each change can be its last work. Copy your files, or save an image.";
    else if (!a->undo[0]) t = "Conqueror can't save the old registry. Check the free space of the Windows drive.";
    else if (a->drivers[0] && (strchr(a->drivers, '"') || (a->drivers[0] == 0x5C && a->drivers[1] == 0x5C))) t = "Choose a folder on a drive of this PC.";
    snprintf(why, cap, "%s", t ? t : "");
    return t != NULL;
}

char *newpc_json(const NewPcAsk *a) {
    char *d = a->disk ? disk_ref_json(a->disk) : NULL, *undo = image_quote(a->undo), *drivers = a->drivers[0] ? image_quote(a->drivers) : NULL, *s = NULL;
    if (d && undo && (drivers || !a->drivers[0])) {
        size_t cap = strlen(d) + strlen(undo) + (drivers ? strlen(drivers) : 0) + 160;
        s = malloc(cap);
        if (s) snprintf(s, cap, "{\"op\":\"newpc\",\"targets\":[%s],\"number\":%d,\"start\":%llu,\"undo\":%s%s%s%s}", d, a->part, (unsigned long long)a->start, undo,
                        drivers ? ",\"drivers\":" : "", drivers ? drivers : "", a->restore ? ",\"restore\":true" : "");
    }
    free(d);
    free(undo);
    free(drivers);
    return s;
}

static void line_add(char *out, size_t cap, const char *s) {
    size_t n = strlen(out);
    if (n < cap) snprintf(out + n, cap - n, "%s%s", n ? "\n" : "", s);
}

bool newpc_plan_text(const JsonNode *done, int *write, char *out, size_t cap) {
    static const struct { const char *id, *text; } t[] = {
        { "system", "This disk has the system that runs now. Do this from another PC or from a rescue stick." },
        { "twin", "Two disks have the same ID. Disconnect one of them." },
        { "disk", "The disk is read-only." },
        { "volume", "The files of this drive can't be opened. Unlock it, or give it a drive letter first." },
        { "windows", "This drive has no Windows." },
        { "asleep", "This Windows is in hibernation. Start it once and shut it down fully." },
        { "dirty", "Windows didn't close its registry correctly. Start this Windows once and shut it down fully." },
        { "hive", "The registry of this Windows is damaged." },
        { "drivers", "The folder has no drivers. Choose the folder with the unpacked drivers (.inf files)." },
        { "copy", "Conqueror can't save the old registry." },
        { "nothing", "This Windows already starts its standard disk drivers. Choose a folder to add more drivers." },
    };
    const JsonNode *plan = json_get(done, "plan"), *checks = json_get(plan, "checks"), *changes = json_get(plan, "changes"), *can_apply = json_get(done, "can_apply");
    char good[1800] = "", bad[1800] = "";
    *write = (int)json_get_num(done, "write", 0);
    for (const JsonNode *x = checks ? checks->child : NULL; x; x = x->next) {
        const char *id = json_get_str(x, "id"), *s = json_get_str(x, "status"), *d = json_get_str(x, "detail"), *say = NULL;
        if (!id || !s || !strcmp(s, "ok")) continue;
        for (size_t i = 0; !say && i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].id, id)) say = t[i].text;
        line_add(!strcmp(s, "warn") ? good : bad, sizeof good, say ? say : d && d[0] ? d : "A check failed.");
    }
    for (const JsonNode *x = changes ? changes->child : NULL; x; x = x->next) if (json_str(x)) line_add(good, sizeof good, json_str(x));
    bool can = can_apply && can_apply->type == JSON_TRUE && *write && !bad[0];
    snprintf(out, cap, "%s", can ? good : bad[0] ? bad : "This change isn't possible.");
    return can;
}

const char *newpc_fail_text(const char *code, const char *message) {
    if (!strcmp(code, "denied") || !strcmp(code, "cancelled")) return "Conqueror needs administrator rights for this.";
    if (!strcmp(code, "changed")) return "Something changed since the check. Try again.";
    if (!strcmp(code, "busy")) return "Another disk job is running. Wait until it finishes.";
    if (!strcmp(code, "identity")) return "The disk changed. Close this and try again.";
    return message && message[0] ? message : "That didn't work.";
}
