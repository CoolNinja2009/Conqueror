/* edlsp.h: a client of the Language Server Protocol (docs/notes/code-editor.md, "Language servers").
 *
 * One EdLsp is one server process for one root folder. Three threads belong to it: one starts the program and writes,
 * one reads the answers and parses them, one reads stderr. No call here waits for the server, so a server that
 * hangs never stops a frame. The owner calls edlsp_take in each frame. No Bare. */
#ifndef CONQUEROR_EDLSP_H
#define CONQUEROR_EDLSP_H

#include "edfile.h"
#include "../json.h"

/* ---- the servers that Conqueror knows ---- */
typedef struct EdLspServer {
    const char *name;                   /* "gopls": the program, and the name that the user sees */
    const char *args;
    const char *exts;                   /* ".go=go;.mod=go.mod": the file types and their language ids */
    const char *marks;                  /* "go.mod;.git": the files that make a folder the root */
} EdLspServer;
int  edlsp_server_count(void);
const EdLspServer *edlsp_server_at(int i);
/* The server for a file name, and the language id of the file. NULL: none. */
const EdLspServer *edlsp_server_for(const char *name, char *id, int cap);
/* The root folder for a file: the nearest folder with a mark of the server, but never above a folder with ".git";
 * else the folder of the file. It reads the disk. */
bool edlsp_root(const EdLspServer *s, const PlatChar *file, PlatChar *out, int cap);
/* Finds the program in the folders of PATH and in the usual folders of such programs, never in root. It makes
 * the program to start, its command line and the folder where it starts. False: it is not on this PC. */
typedef struct EdLspCommand { PlatChar exe[1024], line[2300], dir[1024]; } EdLspCommand;
/* A program in PATH or in a usual folder for tools, but never one below root. The disk is read: use a worker. */
bool edlsp_program(const char *name, const PlatChar *root, PlatChar *out, int cap);
bool edlsp_find(const EdLspServer *s, const PlatChar *root, EdLspCommand *out);
/* The same for a program that the caller names. */
bool edlsp_command(const PlatChar *program, const char *args, const PlatChar *root, EdLspCommand *out);
/* True when path is folder or is in it. */
bool edlsp_inside(const PlatChar *path, const PlatChar *folder);

/* ---- places ---- */
/* A place in the units of the server: UTF-16 units, or bytes when the server chose UTF-8. */
typedef struct EdLspRange { int line, col, end_line, end_col; } EdLspRange;
int edlsp_units(const char *line, int len, int bytes, bool utf8);   /* byte column to units of the server */
int edlsp_bytes(const char *line, int len, int units, bool utf8);   /* and back */
char     *edlsp_uri(const PlatChar *path);                          /* heap */
PlatChar *edlsp_path(const char *uri);                              /* heap; NULL: not a file */

/* ---- one server ---- */
typedef struct EdLsp EdLsp;
typedef enum EdLspState { EDLSP_STARTING, EDLSP_READY, EDLSP_STOPPED } EdLspState;
enum {                                  /* what the server can do */
    EDLSP_CAN_COMPLETE = 1, EDLSP_CAN_HOVER = 2, EDLSP_CAN_DEFINITION = 4, EDLSP_CAN_REFERENCES = 8, EDLSP_CAN_RENAME = 16,
    EDLSP_CAN_FORMAT = 32, EDLSP_UTF8 = 64, EDLSP_SYNC = 128, EDLSP_SAVE = 256,
};
typedef enum EdLspAsk { EDLSP_ASK_INIT, EDLSP_ASK_COMPLETE, EDLSP_ASK_HOVER, EDLSP_ASK_DEFINITION, EDLSP_ASK_REFERENCES, EDLSP_ASK_RENAME,
                        EDLSP_ASK_FORMAT } EdLspAsk;

EdLsp *edlsp_start(const EdLspCommand *cmd, const PlatChar *root, void (*wake)(void *user), void *user);
/* Asks the server to end, and ends it by force after a short time. It returns at once. */
void   edlsp_free(EdLsp *l);
EdLspState edlsp_state(EdLsp *l);
unsigned edlsp_can(EdLsp *l);
bool   edlsp_busy(EdLsp *l);            /* the server reports work, such as an index */
bool   edlsp_trigger(EdLsp *l, char c); /* a character after which the server gives completions */
void   edlsp_last_words(EdLsp *l, char *out, int cap);   /* the last line of stderr */

/* The document must be open before a request names it. text is UTF-8 with "\n". */
void edlsp_open(EdLsp *l, const PlatChar *path, const char *id, int version, const char *text, size_t len);
void edlsp_change(EdLsp *l, const PlatChar *path, int version, const char *text, size_t len);
void edlsp_saved(EdLsp *l, const PlatChar *path);
void edlsp_file_changed(EdLsp *l, const PlatChar *path);         /* a file that is not open has new bytes on the disk */
void edlsp_close(EdLsp *l, const PlatChar *path);

/* Sends a request; the number of the request, 0 when the server cannot do it. line and col are units of the server.
 * arg: the new name (rename), the trigger character (complete); width and tabs: format. */
typedef struct EdLspRequest {
    EdLspAsk what;
    const PlatChar *path;
    int line, col;
    const char *arg;
    int width;
    bool tabs;
    uint32_t limit;                     /* ms; 0: 10,000 */
} EdLspRequest;
uint32_t edlsp_ask(EdLsp *l, const EdLspRequest *r);
void     edlsp_cancel(EdLsp *l, uint32_t id);

typedef enum EdLspEventKind { EDLSP_EV_READY, EDLSP_EV_ANSWER, EDLSP_EV_DIAGNOSTICS, EDLSP_EV_STOPPED } EdLspEventKind;
typedef struct EdLspEvent {
    EdLspEventKind kind;
    uint32_t id;                        /* the request of an answer */
    EdLspAsk what;
    bool failed, late;                  /* late: no answer in its time */
    char error[256];
    JsonNode *message;                  /* owned */
    const JsonNode *result;             /* the result of an answer, the params of diagnostics. NULL is a valid answer */
    struct EdLspEvent *next;
} EdLspEvent;
EdLspEvent *edlsp_take(EdLsp *l);       /* NULL: nothing now */
void edlsp_event_free(EdLspEvent *e);

/* ---- the parts of the answers (pure) ---- */
typedef struct EdLspEdit { EdLspRange at; char *text; } EdLspEdit;
void edlsp_edits_free(EdLspEdit *e, int n);
/* A list of TextEdit, in the order of the text. -1: the list is not usable (edits that overlap). */
int  edlsp_edits(const JsonNode *list, EdLspEdit **out);

typedef struct EdLspItem {
    char *label, *filter, *detail, *insert;   /* insert NULL: the label */
    bool ranged;                        /* at is the range that insert replaces */
    EdLspRange at;
    EdLspEdit *more;                    /* other changes, such as an import */
    int more_count;
    int order;                          /* the place in the order of the server */
} EdLspItem;
int  edlsp_items(const JsonNode *result, EdLspItem **out, int max, bool *incomplete);
void edlsp_items_free(EdLspItem *v, int n);

typedef struct EdLspPlace { PlatChar *path; EdLspRange at; } EdLspPlace;
int  edlsp_places(const JsonNode *result, EdLspPlace **out, int max);
void edlsp_places_free(EdLspPlace *v, int n);

typedef struct EdLspFile { PlatChar *path; int version; EdLspEdit *edits; int count; } EdLspFile;
/* The files of a WorkspaceEdit. -1: it has changes that Conqueror does not do (new, moved or deleted files). */
int  edlsp_files(const JsonNode *result, EdLspFile **out);
void edlsp_files_free(EdLspFile *v, int n);

typedef struct EdLspNote { EdLspRange at; int severity; char *text; } EdLspNote;   /* severity: 1 error, 2 warning, 3 and 4 less */
int  edlsp_notes(const JsonNode *params, EdLspNote **out, int max, PlatChar **path, int *version);   /* version -1: none */
void edlsp_notes_free(EdLspNote *v, int n);

/* The text of a hover, without the marks of Markdown. */
void edlsp_hover(const JsonNode *result, char *out, int cap);
/* The text after the edits. NULL: an edit is outside the text, or no memory. */
char *edlsp_apply(const char *text, size_t len, const EdLspEdit *e, int n, bool utf8, size_t *out_len);

/* Splits a stream into messages. Give it bytes with edlsp_feed; it calls fn for each complete message. False: the
 * stream is broken. */
typedef struct EdLspFrames { char *buf; size_t len, cap; } EdLspFrames;
bool edlsp_feed(EdLspFrames *f, const char *data, size_t n, void (*fn)(void *user, const char *body, size_t len), void *user);

#endif
