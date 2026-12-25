/* explorerkeep.h: the rules of the memory keeper of File Explorer, without Windows (docs/plans/m26-explorer-relief.md, section 5.2).
 *
 * The helper ConquerorOpen.exe reads the facts (plat_explorer.h) and asks these functions what to do. All times are in seconds since
 * 1970, all sizes in bytes. */
#ifndef CONQUEROR_EXPLORERKEEP_H
#define CONQUEROR_EXPLORERKEEP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum KeepMode { KEEP_OFF, KEEP_ASK, KEEP_AUTO, KEEP_MODES } KeepMode;

#define KEEP_LIMIT_DEFAULT 250           /* MB of memory that only File Explorer uses */
#define KEEP_CHECK_S       600           /* one check each 10 minutes */
/* The limits that a user can choose, in MB. i outside the list gives 0. */
int keep_limit(int i);
/* The limit of a saved value: a value that is not in the list gives the default. */
int keep_limit_of(uint32_t saved);

typedef struct KeepFacts {
    bool screen_free;                    /* no full-screen program and no presentation */
    bool folder_window, copy_window;     /* visible windows of File Explorer */
    uint64_t io;                         /* bytes that it read and wrote in 2 seconds */
    bool away;                           /* the PC is locked, or the display is off */
    int64_t age;                         /* seconds since File Explorer started */
    int64_t since_restart;               /* seconds since the last automatic restart. Below 0: none */
} KeepFacts;

typedef enum KeepWhy {
    KEEP_SAFE,
    KEEP_WHY_SCREEN, KEEP_WHY_FOLDER, KEEP_WHY_COPY, KEEP_WHY_IO,     /* these stop a click or a command too */
    KEEP_WHY_HERE, KEEP_WHY_SOON                                      /* these stop only an automatic restart */
} KeepWhy;
KeepWhy keep_safe(const KeepFacts *f, bool by_user);
/* What the user reads when a click or a command can't restart File Explorer. "" for the other reasons. */
const char *keep_why_text(KeepWhy why);

/* The Ask mode shows one message in 24 hours. asked: the time of the last one, 0: none. */
bool keep_may_ask(int64_t now, int64_t asked);
/* False when less than 20% of the memory came back. */
bool keep_worth(uint64_t before, uint64_t after);
/* The question. free_bytes: what a restart probably gives back, 0: not known. */
void keep_question(char *out, size_t cap, uint64_t uses, uint64_t free_bytes);

typedef struct KeepSample {
    int64_t time;
    uint64_t ram, bytes;                 /* the memory that only it uses in RAM, and all of it */
    uint32_t threads, handles;
    uint64_t cpu_ms;
    bool restart;                        /* a restart by Conqueror was the reason for this line */
} KeepSample;
#define KEEP_LOG_HEAD "time,ram,private,threads,handles,cpu_ms,restart\n"
#define KEEP_LOG_DAYS 14
/* One line of explorer.csv, with its end. */
int  keep_line(char *out, size_t cap, const KeepSample *s);
bool keep_read_line(const char *line, KeepSample *s);
/* The log with the new line and without the lines of more than 14 days ago and the lines that nobody can read. The caller frees it. */
char *keep_log_add(const char *log, const KeepSample *s);
/* The memory that File Explorer had 10 to 40 minutes after the last restart in the log. 0: not known. */
uint64_t keep_settled(const char *log);

#endif
