/* toolfind.h: finds a program that the user installed (yt-dlp, fpcalc). The order is the order of find in remote/src/dl/tools.rs. */
#ifndef CONQUEROR_TOOLFIND_H
#define CONQUEROR_TOOLFIND_H

#include <stdbool.h>
#include <wchar.h>

/* The path of the program `name` (without .exe). The variable env (a full path) wins; when it names no file, there is no program. Then:
 * the tools folder and the folder of this program (also of the app when this program is in its folder "player"), the Links folders of
 * winget, ~/.local/bin, PATH. In a hidden test (plat_test_run) only the variable counts, so a test never starts the real program. */
bool tool_find(const wchar_t *name, const wchar_t *env, wchar_t *out, int cap);
/* The same without the rule for a hidden test. For test_toolfind. */
bool tool_find_in(const wchar_t *name, const wchar_t *env, const wchar_t *program, wchar_t *out, int cap);

#endif
