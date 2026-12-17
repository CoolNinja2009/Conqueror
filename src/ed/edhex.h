/* edhex.h: the reader of the hex view (docs/plans/m10-code-editor.md, section 2.7).
 *
 * It reads 64 KB blocks when they are necessary and keeps 8 of them. It opens the file for each block and closes
 * it again, so no handle stops a rename of the folder. It is for one thread. */
#ifndef CONQUEROR_EDHEX_H
#define CONQUEROR_EDHEX_H

#include "plat/plat.h"

#include <stdbool.h>
#include <stdint.h>

#define ED_HEX_BLOCK   (64u * 1024u)
#define ED_HEX_BLOCKS  8
#define ED_HEX_ROW     16                       /* bytes in a row */
#define ED_HEX_ROW_TEXT 96                      /* the room for the text of one row */

typedef struct EdHex EdHex;

/* NULL and the last error when the file cannot be read. */
EdHex   *edhex_open(const PlatChar *path);
void     edhex_close(EdHex *h);
/* The size when the file was opened, or after edhex_refresh. */
uint64_t edhex_size(const EdHex *h);
/* Reads the size again and drops the blocks. */
bool     edhex_refresh(EdHex *h);
/* Copies up to n bytes from offset into out. Returns the bytes copied (fewer at the end of the file), or -1 when
 * a read failed. */
int      edhex_read(EdHex *h, uint64_t offset, uint8_t *out, int n);
/* One row as text: the offset (8 hexadecimal digits, more for a file of 4 GB or more), two spaces, 16 bytes
 * ("48 65 ..", with one more space after the eighth), two spaces, and the bytes as ASCII ('.' for the others).
 * A row at the end of the file has spaces for the missing bytes. Returns the length, or -1 when the read
 * failed. */
int      edhex_row(EdHex *h, uint64_t offset, char *out, int cap);

#endif
