/* winclean.c: the large items of Windows on the Clean screen (winclean.h). */
#include "winclean.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"

/* ---- the items ---- */

static const struct { const char *word, *title, *help, *warning, *tool; } items[WC_ITEMS] = {
    { "previous", "Previous version of Windows",
      "Windows keeps it after an upgrade, so that you can go back. It removes the files by itself after about 10 days.",
      "This deletes the previous version of Windows and other files that an upgrade left. After that, you can't go back to that version. "
      "If you need a file from its Users folder, copy the file first. This can't be undone.",
      "cleanmgr.exe /autoclean" },
    { "delivery", "Delivery Optimization files",
      "Downloaded updates and Store apps that this PC can share with other PCs.",
      "This deletes the shared downloads. Windows downloads them again when it needs them. This can't be undone.",
      "Delete-DeliveryOptimizationCache -Force" },
    { "components", "Old versions of Windows components",
      "The component store (WinSxS) keeps the replaced files of each update.",
      "This deletes replaced versions of Windows components. It can take an hour, and it can't stop before its end. "
      "After that, you can't uninstall some of the older updates. This can't be undone.",
      "Dism.exe /Online /Cleanup-Image /StartComponentCleanup" },
};

const char *wc_word(WcItem i) { return i >= 0 && i < WC_ITEMS ? items[i].word : ""; }
const char *wc_title(WcItem i) { return i >= 0 && i < WC_ITEMS ? items[i].title : ""; }
const char *wc_help(WcItem i) { return i >= 0 && i < WC_ITEMS ? items[i].help : ""; }
const char *wc_warning(WcItem i) { return i >= 0 && i < WC_ITEMS ? items[i].warning : ""; }
const char *wc_tool_text(WcItem i) { return i >= 0 && i < WC_ITEMS ? items[i].tool : ""; }

bool wc_word_parse(const char *word, WcItem *out) {
    for (int i = 0; word && i < WC_ITEMS; i++)
        if (!strcmp(word, items[i].word)) { *out = (WcItem)i; return true; }
    return false;
}

/* The module has its full path. The helper gives PSModulePath without the folders of the user, for the modules that this one loads. */
#define PS_EXE L"WindowsPowerShell\\v1.0\\powershell.exe"
#define PS_ARGS(what) L"-NoLogo -NoProfile -NonInteractive -Command \"$ErrorActionPreference='Stop'; try { " \
    L"Import-Module ($PSHOME + '\\Modules\\DeliveryOptimization\\DeliveryOptimization.psd1'); " what L" } catch { exit 1 }\""

bool wc_command(WcItem i, WcStep step, const wchar_t **exe, const wchar_t **args) {
    *exe = *args = NULL;
    switch (i) {
    case WC_PREVIOUS:
        if (step == WC_CLEAN) { *exe = L"cleanmgr.exe"; *args = L"/autoclean"; }
        break;
    case WC_DELIVERY:
        *exe = PS_EXE;
        *args = step == WC_CLEAN ? PS_ARGS(L"DeliveryOptimization\\Delete-DeliveryOptimizationCache -Force")
                                 : PS_ARGS(L"'CacheSizeBytes=' + (DeliveryOptimization\\Get-DeliveryOptimizationPerfSnap).CacheSizeBytes");
        break;
    case WC_COMPONENTS:
        *exe = L"Dism.exe";
        *args = step == WC_CLEAN ? L"/English /Online /Cleanup-Image /StartComponentCleanup" : L"/English /Online /Cleanup-Image /AnalyzeComponentStore";
        break;
    }
    return *exe != NULL;
}

/* ---- the texts of the tools ---- */

uint64_t wc_size_parse(const char *t) {
    char unit[16] = "";
    double v = 0;
    if (!t || sscanf(t, " %lf %15s", &v, unit) != 2 || !(v >= 0) || v > 1e9) return 0;
    double k = !strcmp(unit, "bytes") || !strcmp(unit, "B") ? 1 : !strcmp(unit, "KB") ? 1024.0 : !strcmp(unit, "MB") ? 1048576.0
             : !strcmp(unit, "GB") ? 1073741824.0 : !strcmp(unit, "TB") ? 1099511627776.0 : 0;
    return (uint64_t)(v * k);
}

static const char *after(const char *line, const char *label) {
    const char *p = strstr(line, label);
    if (!p) return NULL;
    p += strlen(label);
    while (*p == ' ' || *p == '\t') p++;
    if (*p++ != ':') return NULL;
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

void wc_store_line(WcStore *s, const char *line) {
    const char *v;
    if ((v = after(line, "Backups and Disabled Features")) != NULL) s->backups = wc_size_parse(v);
    else if ((v = after(line, "Cache and Temporary Data")) != NULL) s->cache = wc_size_parse(v);
    else if ((v = after(line, "Number of Reclaimable Packages")) != NULL) s->packages = atoi(v);
    else if ((v = after(line, "Component Store Cleanup Recommended")) != NULL) s->recommended = !strncmp(v, "Yes", 3) ? 1 : !strncmp(v, "No", 2) ? 0 : -1;
}

double wc_percent(const char *line) {
    const char *p = line ? strchr(line, '%') : NULL;
    if (!p || !strchr(line, '[')) return -1;
    const char *b = p;
    while (b > line && (isdigit((unsigned char)b[-1]) || b[-1] == '.')) b--;
    if (b == p) return -1;
    double v = atof(b);
    return v >= 0 && v <= 100 ? v : -1;
}

/* ---- the end in ConquerorAdmin.exe ---- */

typedef struct Serve {
    const WcHost *h;
    WcItem item;
    WcStore store;
    uint64_t cache;
    bool cache_known;
    double percent;
} Serve;

static void tool_line(const char *line, void *user) {
    Serve *s = user;
    if (s->item == WC_COMPONENTS) wc_store_line(&s->store, line);
    const char *c = s->item == WC_DELIVERY ? strstr(line, "CacheSizeBytes=") : NULL;
    if (c && isdigit((unsigned char)c[15])) { s->cache = strtoull(c + 15, NULL, 10); s->cache_known = true; }
    double p = wc_percent(line);
    if (p >= 0 && p != s->percent) {
        char out[160];
        s->percent = p;
        snprintf(out, sizeof out, "{\"type\":\"progress\",\"item\":\"%s\",\"percent\":%.1f}", wc_word(s->item), p);
        s->h->write_line(s->h->user, out);
    }
}

static bool tool(Serve *s, WcItem i, WcStep step, uint32_t *code) {
    const wchar_t *exe, *args;
    s->item = i;
    s->percent = -1;
    s->cache_known = false;
    s->store = (WcStore){ .recommended = -1 };
    *code = 0;
    return wc_command(i, step, &exe, &args) && s->h->run(s->h->user, exe, args, tool_line, s, code);
}

/* The check of one item. Returns true when a clean of it can start. */
static bool check(Serve *s, WcItem i) {
    const WcHost *h = s->h;
    char out[256], bytes[64] = "";
    uint32_t code = 0;
    bool there = false, recommended = false;
    const char *bad = NULL;
    if (i == WC_PREVIOUS) {
        there = h->previous_there(h->user);
        if (there) snprintf(bytes, sizeof bytes, ",\"bytes\":%llu", (unsigned long long)h->previous_bytes(h->user));
    } else if (!tool(s, i, WC_CHECK, &code)) {
        bad = "start";
    } else if (code) {
        bad = "tool";
    } else if (i == WC_DELIVERY) {
        if (!s->cache_known) bad = "answer";
        else if ((there = s->cache > 0) == true) snprintf(bytes, sizeof bytes, ",\"bytes\":%llu", (unsigned long long)s->cache);
    } else {
        if (s->store.recommended < 0) bad = "answer";   /* a text that this version does not know: no clean */
        recommended = s->store.recommended == 1;
        there = !bad && (recommended || s->store.packages > 0);
        if (there) snprintf(bytes, sizeof bytes, ",\"bytes\":%llu", (unsigned long long)(s->store.backups + s->store.cache));
    }
    if (bad) snprintf(out, sizeof out, "{\"type\":\"item\",\"item\":\"%s\",\"present\":false,\"error\":\"%s\",\"code\":%u}", wc_word(i), bad, code);
    else snprintf(out, sizeof out, "{\"type\":\"item\",\"item\":\"%s\",\"present\":%s%s,\"recommended\":%s}", wc_word(i), there ? "true" : "false",
                  bytes, recommended ? "true" : "false");
    h->write_line(h->user, out);
    return there;
}

#define RESTART_NEEDED 3010u               /* ERROR_SUCCESS_REBOOT_REQUIRED */

static void clean(Serve *s, WcItem i) {
    const WcHost *h = s->h;
    char out[256];
    uint32_t code = 0;
    uint64_t before = h->free_bytes(h->user);
    const char *bad = NULL;
    if (!tool(s, i, WC_CLEAN, &code)) bad = "start";
    else if (code && code != RESTART_NEEDED) bad = "tool";
    else if (i == WC_PREVIOUS && h->previous_there(h->user)) bad = "still_there";
    uint64_t now = h->free_bytes(h->user);
    if (bad) snprintf(out, sizeof out, "{\"type\":\"result\",\"item\":\"%s\",\"ok\":false,\"error\":\"%s\",\"code\":%u}", wc_word(i), bad, code);
    else snprintf(out, sizeof out, "{\"type\":\"result\",\"item\":\"%s\",\"ok\":true,\"freed\":%llu,\"restart\":%s}", wc_word(i),
                  (unsigned long long)(now > before ? now - before : 0), code == RESTART_NEEDED ? "true" : "false");
    h->write_line(h->user, out);
}

void wc_serve(const WcHost *h) {
    Serve s = { .h = h };
    bool can[WC_ITEMS] = { false };
    char line[1024];
    if (!h->write_line(h->user, "{\"type\":\"hello\",\"v\":1}")) return;
    while (h->read_line(h->user, line, sizeof line)) {
        JsonNode *o = json_parse(line, strlen(line));
        const char *op = o ? json_get_str(o, "op") : NULL;
        WcItem i;
        if (op && !strcmp(op, "check")) {
            for (int k = 0; k < WC_ITEMS; k++) can[k] = check(&s, (WcItem)k);
            h->write_line(h->user, "{\"type\":\"checked\"}");
        } else if (op && !strcmp(op, "clean") && wc_word_parse(json_get_str(o, "item"), &i) && can[i]) {
            can[i] = false;                /* one clean for each check */
            clean(&s, i);
        } else {
            h->write_line(h->user, "{\"type\":\"error\",\"error\":\"request\"}");
        }
        json_free(o);
    }
}
