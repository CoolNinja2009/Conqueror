/* netboot_view.c: see netboot_view.h. */
#include "netboot_view.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The next field of a line, cut at the tab. *at goes to NULL after the last one. */
static void field(const char **at, const char *end, char *out, size_t cap) {
    out[0] = 0;
    if (!*at) return;
    const char *p = *at, *tab = memchr(p, '\t', (size_t)(end - p));
    size_t n = (size_t)((tab ? tab : end) - p);
    if (n >= cap) {
        n = cap - 1;
        while (n && ((unsigned char)p[n] & 0xC0) == 0x80) n--;   /* not in the middle of a character */
    }
    memcpy(out, p, n);
    out[n] = 0;
    *at = tab ? tab + 1 : NULL;
}
static const char *line_end(const char *p) {
    const char *e = strchr(p, '\n');
    return e ? e : p + strlen(p);
}

void netboot_adapters(const char *text, NetbootAdapters *out) {
    memset(out, 0, sizeof *out);
    for (const char *p = text; *p && out->n < NETBOOT_ADAPTERS_MAX;) {
        const char *end = line_end(p), *at = p;
        NetbootAdapter *a = &out->a[out->n];
        char usable[4];
        field(&at, end, a->ip, sizeof a->ip);
        field(&at, end, usable, sizeof usable);
        field(&at, end, a->name, sizeof a->name);
        a->usable = !strcmp(usable, "1");
        if (a->ip[0] && a->name[0]) out->n++;
        p = *end ? end + 1 : end;
    }
}

void netboot_status(const char *text, NetbootStatus *out) {
    static const char *const words[] = { "start", "notuefi", "load", "ask", "ok", "image" };
    memset(out, 0, sizeof *out);
    for (const char *p = text; *p;) {
        const char *end = line_end(p), *at = p;
        char kind[8];
        field(&at, end, kind, sizeof kind);
        if (!strcmp(kind, "on")) {
            char port[8];
            out->on = true;
            field(&at, end, out->ip, sizeof out->ip);
            field(&at, end, port, sizeof port);
            field(&at, end, out->image, sizeof out->image);
        } else if (!strcmp(kind, "pc") && out->n < NETBOOT_PCS_MAX) {
            NetbootPc *c = &out->pc[out->n];
            char state[12], sent[24];
            field(&at, end, c->ip, sizeof c->ip);
            field(&at, end, c->mac, sizeof c->mac);
            field(&at, end, state, sizeof state);
            field(&at, end, sent, sizeof sent);
            c->sent = strtoull(sent, NULL, 10);
            for (int i = 0; i < 6; i++)
                if (!strcmp(state, words[i])) { c->state = (NetbootPcState)i; out->n++; break; }
        }
        p = *end ? end + 1 : end;
    }
}

const char *netboot_pc_text(NetbootPcState s) {
    switch (s) {
    case NB_PC_START: return "Asked how to start";
    case NB_PC_NOT_UEFI: return "Can't start: it needs UEFI on a 64-bit PC";
    case NB_PC_LOAD: return "Reads the rescue system";
    case NB_PC_ASK: return "Asks for the disk image";
    case NB_PC_ALLOWED: return "Can read the disk image";
    case NB_PC_IMAGE: return "Reads the disk image";
    }
    return "";
}

bool netboot_code_ok(const char *code) {
    int digits = 0;
    for (; *code; code++) {
        if (*code >= '0' && *code <= '9') digits++;
        else if (*code != ' ') return false;
    }
    return digits == 6;
}

bool netboot_asks(const NetbootStatus *s) {
    for (int i = 0; i < s->n; i++) if (s->pc[i].state == NB_PC_ASK) return true;
    return false;
}
