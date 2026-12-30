/* winclean_admin.h: the session of the large items of Windows (src/winclean.h) in ConquerorAdmin.exe. */
#ifndef CONQUEROR_WINCLEAN_ADMIN_H
#define CONQUEROR_WINCLEAN_ADMIN_H
#include <stdint.h>
#include <wchar.h>
/* pipe: the base name of the two pipes. Returns 0 at the end of the input, or a Win32 error when the session did not start. */
uint32_t windows_session(const wchar_t *pipe);
#endif
