/* edconfig.h: .editorconfig files (https://spec.editorconfig.org) and the clean-up of a text at a save. */
#ifndef CONQUEROR_EDCONFIG_H
#define CONQUEROR_EDCONFIG_H

#include "edfile.h"

/* -1: the files say nothing. */
typedef struct EdConfig {
    int tabs;                           /* 1: indent with tabs, 0: with spaces */
    int size, tab_width;
    int trim, final_newline;            /* 0 or 1 */
    bool size_is_tab;                   /* indent_size = tab */
} EdConfig;

void edconfig_init(EdConfig *c);
/* A pattern of a section against a path below the folder of the file, with '/' (both UTF-8). */
bool edconfig_match(const char *pattern, const char *path);
/* Puts the values of one file into c. path: the document, from the folder of the file. Returns true for "root = true". */
bool edconfig_apply(EdConfig *c, const char *text, const char *path);
/* All files that count for a document. It reads the disk: call it on a worker. */
void edconfig_read(const PlatChar *path, EdConfig *c, PlatAtomic *cancel);
/* The indent for the editor: what the files say, and the rest from now. */
EdIndent edconfig_indent(const EdConfig *c, EdIndent now);

#endif
