/* eddiff.h: a line diff over line hashes (docs/plans/m10-safe-saving.md, section 2.4). The save of a file with mixed
 * line endings uses it to match the present lines to the line-ending map, and Compare uses it for the unified diff.
 * No Bare, no Windows.
 *
 * Algorithm: remove the common prefix and suffix. In the middle, the lines that occur one time on each side are
 * anchors; the longest increasing chain of them stays (patience). Between two anchors, Myers runs with a limit of
 * ED_DIFF_STEPS edit steps. Past the limit, the lines of that gap make one ED_DIFF_CHANGE op: the k-th line of one
 * side pairs with the k-th line of the other side. The ops always cover both sides, in order, with no gap. */
#ifndef CONQUEROR_EDDIFF_H
#define CONQUEROR_EDDIFF_H

#include <stdint.h>

#define ED_DIFF_STEPS 1024

enum { ED_DIFF_SAME, ED_DIFF_CHANGE };

/* a[a .. a + an) becomes b[b .. b + bn). For ED_DIFF_SAME, an == bn and the lines are the same. An ED_DIFF_CHANGE
 * op can have an == 0 (an insert) or bn == 0 (a delete). Two ops next to each other never have the same kind. */
typedef struct EdDiffOp { int kind; int a, an, b, bn; } EdDiffOp;

/* Compares two lists of line hashes. Returns the number of ops (a heap array in *ops; free it with free()), -1 when
 * there is no memory. Two empty lists give 0 ops and *ops NULL. */
int eddiff_lines(const uint64_t *a, int an, const uint64_t *b, int bn, EdDiffOp **ops);

#endif
