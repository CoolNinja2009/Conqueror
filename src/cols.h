/* cols.h: the columns of the Details layout, and the forms in which their order, widths and visibility are saved
 * (docs/plans/m23-photo-columns.md). No Bare, no Win32. */
#ifndef CONQUEROR_COLS_H
#define CONQUEROR_COLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Append only: saved widths are in this order, and columns.order and columns.hidden keep these numbers. */
enum { COL_NAME, COL_MODIFIED, COL_TYPE, COL_SIZE, COL_LENGTH, COL_TAGS, COL_GIT, COL_RATING, COL_DIMS, COL_TAKEN, COL_COUNT };

/* The columns that the user can move: all except Name (first), Tags and Git (last). */
#define COLS_MOVABLE 7
bool cols_movable(int c);

/* The columns that are off until the user turns them on, as bits (1 << COL_*). */
#define COLS_EXTRA ((1u << COL_RATING) | (1u << COL_DIMS) | (1u << COL_TAKEN))

/* columns.order: one digit for each movable column. An older version saved four: the others go to the end, in the
 * order of COL_*. A number that is not correct gives the default order. */
void    cols_order_read(int64_t saved, int seq[COLS_MOVABLE]);
int64_t cols_order_write(const int seq[COLS_MOVABLE]);
/* Moves column c to place k (0 to COLS_MOVABLE: before the column that is there now). False when nothing changes. */
bool    cols_order_move(int seq[COLS_MOVABLE], int c, int k);

/* The bits of the hidden columns from columns.hidden (the columns of older versions) and columns.extra (the extra
 * columns that are on), and back. */
uint32_t cols_hidden_read(int64_t hidden, int64_t extra);
int64_t  cols_hidden_write(uint32_t hidden);
int64_t  cols_extra_write(uint32_t hidden);

/* The widths as text: "320,170,150". cols_widths_read also accepts the text in [ ], and it returns the count of the
 * widths that it found. The others in w do not change. */
void cols_widths_write(char *out, size_t cap, const float *w, int n);
int  cols_widths_read(const char *s, float *w, int n);

#endif
