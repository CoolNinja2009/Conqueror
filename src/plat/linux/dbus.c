/* dbus.c: loads libdbus (dbus.h). */
#include "dbus.h"
#include "linux.h"

#include <dlfcn.h>
#include <pthread.h>

LxDbus lx_dbus;
static const char *const dbus_names[] = {
    "dbus_error_init", "dbus_error_free", "dbus_bus_get_private", "dbus_bus_add_match", "dbus_bus_request_name", "dbus_connection_set_exit_on_disconnect",
    "dbus_connection_read_write", "dbus_connection_pop_message", "dbus_connection_send", "dbus_connection_send_with_reply_and_block",
    "dbus_connection_flush", "dbus_connection_get_is_connected", "dbus_message_new_method_call", "dbus_message_new_method_return",
    "dbus_message_new_error", "dbus_message_set_auto_start", "dbus_message_unref", "dbus_message_is_signal", "dbus_message_get_type", "dbus_message_get_member",
    "dbus_message_get_no_reply", "dbus_message_iter_init", "dbus_message_iter_get_arg_type", "dbus_message_iter_recurse",
    "dbus_message_iter_next", "dbus_message_iter_get_basic", "dbus_message_iter_init_append", 
    "dbus_message_iter_open_container", "dbus_message_iter_close_container", "dbus_message_iter_append_basic" };
_Static_assert(sizeof lx_dbus == sizeof dbus_names, "one name for each function");

static bool loaded;
static void load(void) {
    void *h = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
    if (!h) return;
    for (size_t i = 0; i < sizeof dbus_names / sizeof *dbus_names; i++) {
        void *p = dlsym(h, dbus_names[i]);
        if (!p) return;
        memcpy((char *)&lx_dbus + i * sizeof p, &p, sizeof p);
    }
    loaded = true;
}
LxBus *lx_dbus_session(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, load);
    if (!loaded) return NULL;
    LxBusError e;
    lx_dbus.error_init(&e);
    LxBus *c = lx_dbus.bus_get_private(0, &e);
    lx_dbus.error_free(&e);
    if (c) lx_dbus.connection_set_exit_on_disconnect(c, 0);
    return c;
}
