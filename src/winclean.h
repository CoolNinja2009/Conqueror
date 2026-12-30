/* winclean.h: the large items of Windows on the Clean screen (docs/plans/m16-clean-screen.md, "The page Windows").
 *
 * The previous version of Windows, the cache of Delivery Optimization and the component store need administrator rights, and
 * nothing can bring them back. Only documented tools of Windows change them, and ConquerorAdmin.exe starts these tools:
 *
 *   previous     cleanmgr.exe /autoclean               (learn.microsoft.com, "cleanmgr")
 *   delivery     Delete-DeliveryOptimizationCache       (learn.microsoft.com, module DeliveryOptimization)
 *   components   Dism.exe /StartComponentCleanup        (learn.microsoft.com, "Clean up the WinSxS folder"). Never /ResetBase
 *
 * This file has no Windows call. wc_serve is the end in ConquerorAdmin.exe: it does its work through WcHost, so a test gives it
 * a false Windows. WcRun is the end in Conqueror: it starts the helper, reads its lines on a worker and keeps what the page shows.
 *
 * The protocol: JSON lines, version 1.
 *   helper   {"type":"hello","v":1}
 *   Conqueror {"op":"check"}
 *   helper   {"type":"item","item":"components","present":true,"bytes":1,"recommended":true} for each item, then {"type":"checked"}
 *   Conqueror {"op":"clean","item":"components"}
 *   helper   {"type":"progress","item":"components","percent":20.0}, then
 *            {"type":"result","item":"components","ok":true,"freed":1,"restart":false} or ok false with "code"
 * One item at a time. The helper cleans only an item that the check of this session found. The end of the input ends the helper after the
 * tool in work: a tool of Windows is never killed. */
#ifndef CONQUEROR_WINCLEAN_H
#define CONQUEROR_WINCLEAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

typedef enum WcItem { WC_PREVIOUS = 0, WC_DELIVERY, WC_COMPONENTS } WcItem;
#define WC_ITEMS 3

const char *wc_word(WcItem i);             /* "previous", "delivery", "components" */
bool wc_word_parse(const char *word, WcItem *out);
const char *wc_title(WcItem i);
const char *wc_help(WcItem i);             /* what it is */
const char *wc_warning(WcItem i);          /* the text of the confirmation: what goes, and that nothing brings it back */
const char *wc_tool_text(WcItem i);        /* "Dism.exe /Online /Cleanup-Image /StartComponentCleanup": what will run */

/* The program (below the system folder) and the arguments of a step. NULL when an item has no such step. */
typedef enum WcStep { WC_CHECK, WC_CLEAN } WcStep;
bool wc_command(WcItem i, WcStep step, const wchar_t **exe, const wchar_t **args);

/* ---- the end in ConquerorAdmin.exe ---- */

typedef void (*WcLineFn)(const char *line, void *user);
typedef struct WcHost {
    void *user;
    bool (*read_line)(void *user, char *buf, size_t cap);          /* false: the end of the input */
    bool (*write_line)(void *user, const char *line);
    /* Starts a program of the system folder, gives each line of its output, and waits for its end. False: it did not start. */
    bool (*run)(void *user, const wchar_t *exe, const wchar_t *args, WcLineFn line, void *line_user, uint32_t *exit_code);
    bool (*previous_there)(void *user);                            /* Windows.old is on the system drive */
    uint64_t (*previous_bytes)(void *user);
    uint64_t (*free_bytes)(void *user);                            /* the free space of the system drive */
} WcHost;
void wc_serve(const WcHost *h);

/* What `Dism /English /AnalyzeComponentStore` prints. One line at a time. */
typedef struct WcStore { uint64_t backups, cache; int packages; int recommended; } WcStore;   /* recommended: -1 not known */
void wc_store_line(WcStore *s, const char *line);
uint64_t wc_size_parse(const char *text);  /* "434.51 MB" in bytes, 0 when it is not a size */
double wc_percent(const char *line);       /* "[=====  20.0%   ]" gives 20, else -1 */

/* ---- the end in Conqueror ---- */

typedef struct WcInfo {
    bool checked, present, bytes_known, recommended;
    uint64_t bytes;
    bool cleaned, failed, restart;         /* the last clean of this item */
    uint64_t freed;
    char error[200];
} WcInfo;
typedef enum WcState { WC_OFF = 0, WC_STARTING, WC_CHECKING, WC_READY, WC_CLEANING } WcState;
typedef struct WcPoll {
    WcState state;
    WcItem item;                           /* CLEANING */
    double percent;                        /* CLEANING: -1 when the tool does not tell */
    bool cancelled;                        /* the user said no at the prompt */
    char error[300];                       /* why the last session ended, or "" */
    WcInfo info[WC_ITEMS];
} WcPoll;

typedef struct WcRun WcRun;
WcRun *wc_run_new(void (*wake)(void));
void wc_run_free(WcRun *r);                /* closes the input of the helper. It ends after the tool in work */
void wc_run_set_admin(WcRun *r, const wchar_t *exe, bool plain);   /* tests: a helper with no prompt */
/* One prompt of Windows, then the check. False when a session works now. owner: the window of the prompt. */
bool wc_run_check(WcRun *r, void *owner);
/* Only in the state READY, and only an item that the check found. */
bool wc_run_clean(WcRun *r, WcItem i);
void wc_run_poll(WcRun *r, WcPoll *out);

#endif
