/* runout.h: runs a console program without a window and returns what it prints. */
#ifndef CONQUEROR_RUNOUT_H
#define CONQUEROR_RUNOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

typedef enum RunEnd {
    RUN_ENDED,       /* the program ended by itself: code */
    RUN_NOT_STARTED,
    RUN_STOPPED,     /* stop said so */
    RUN_TOO_LONG,    /* the time limit, or more output than max */
} RunEnd;

typedef struct RunOut {
    char *text;              /* the standard output, with a NUL after size bytes. free() it, also after a failure (it can be NULL) */
    size_t size;
    char errors[2048];       /* the end of the standard error output */
    uint32_t code;
} RunOut;

/* args[0] is the full path of the program. The call waits. stop (or NULL) is asked some times each second. At a stop, the program and all
 * programs that it started end. */
RunEnd run_output(const wchar_t *const *args, int n, size_t max, uint32_t timeout_ms, bool (*stop)(void *ctx), void *ctx, RunOut *out);
/* The same for a program that the user waits for: normal priority. With low priority it gets no time while the PC is busy. */
RunEnd run_output_soon(const wchar_t *const *args, int n, size_t max, uint32_t timeout_ms, bool (*stop)(void *ctx), void *ctx, RunOut *out);

#endif
