/* mpvlib.h: libmpv (libmpv-2.dll, libmpv.so.2), loaded at run time (third_party/mpv/client.h for the types). Every call goes through M. */
#ifndef PLAY_MPVLIB_H
#define PLAY_MPVLIB_H

#include <stdbool.h>
#include <wchar.h>

#include "../../third_party/mpv/client.h"

#define MPVLIB_FUNCS(X) \
    X(unsigned long, mpv_client_api_version, (void)) \
    X(const char *, mpv_error_string, (int)) \
    X(void, mpv_free, (void *)) \
    X(mpv_handle *, mpv_create, (void)) \
    X(int, mpv_initialize, (mpv_handle *)) \
    X(void, mpv_terminate_destroy, (mpv_handle *)) \
    X(void, mpv_free_node_contents, (mpv_node *)) \
    X(int, mpv_set_option_string, (mpv_handle *, const char *, const char *)) \
    X(int, mpv_command, (mpv_handle *, const char **)) \
    X(int, mpv_command_node, (mpv_handle *, mpv_node *, mpv_node *)) \
    X(int, mpv_command_ret, (mpv_handle *, const char **, mpv_node *)) \
    X(int, mpv_command_string, (mpv_handle *, const char *)) \
    X(int, mpv_command_async, (mpv_handle *, uint64_t, const char **)) \
    X(int, mpv_set_property, (mpv_handle *, const char *, mpv_format, void *)) \
    X(int, mpv_set_property_string, (mpv_handle *, const char *, const char *)) \
    X(int, mpv_get_property, (mpv_handle *, const char *, mpv_format, void *)) \
    X(char *, mpv_get_property_string, (mpv_handle *, const char *)) \
    X(int, mpv_observe_property, (mpv_handle *, uint64_t, const char *, mpv_format)) \
    X(mpv_event *, mpv_wait_event, (mpv_handle *, double)) \
    X(void, mpv_wakeup, (mpv_handle *)) \
    X(void, mpv_set_wakeup_callback, (mpv_handle *, void (*)(void *), void *))

/* Only for picture.c: a libmpv without them is no error. */
struct mpv_render_context;
struct mpv_render_param;
#define MPVLIB_RENDER_FUNCS(X) \
    X(int, mpv_render_context_create, (struct mpv_render_context **, mpv_handle *, struct mpv_render_param *)) \
    X(void, mpv_render_context_set_update_callback, (struct mpv_render_context *, void (*)(void *), void *)) \
    X(uint64_t, mpv_render_context_update, (struct mpv_render_context *)) \
    X(int, mpv_render_context_render, (struct mpv_render_context *, struct mpv_render_param *)) \
    X(void, mpv_render_context_report_swap, (struct mpv_render_context *)) \
    X(void, mpv_render_context_free, (struct mpv_render_context *))

#define MPVLIB_DECLARE(r, n, a) r (*n) a;
typedef struct MpvLib { MPVLIB_FUNCS(MPVLIB_DECLARE) MPVLIB_RENDER_FUNCS(MPVLIB_DECLARE) } MpvLib;
extern MpvLib M;

/* Loads libmpv from dir (NULL: the folder mpv next to this exe, then next to this exe, then the libraries of the system except on Windows).
 * False if it isn't there or too old. */
bool mpvlib_load(const wchar_t *dir);
/* The file of libmpv for a program in the folder app: app/mpv first, then app (the layout of 1.0.6 and older). */
bool mpvlib_find(const wchar_t *app, wchar_t *out, int cap);

#endif
