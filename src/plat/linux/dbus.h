/* dbus.h: the few functions of libdbus that Conqueror uses. The library loads at run time, so Conqueror also starts without it. */
#ifndef CONQUEROR_LX_DBUS_H
#define CONQUEROR_LX_DBUS_H

#include <stdint.h>

typedef struct { const char *name, *message; unsigned bits; void *pad; } LxBusError;
typedef struct { void *p[16]; int i[8]; } LxIter;       /* larger than DBusMessageIter */
typedef struct LxBus LxBus;
typedef struct LxMsg LxMsg;
typedef struct LxDbus {
    void (*error_init)(LxBusError *);
    void (*error_free)(LxBusError *);
    LxBus *(*bus_get_private)(int, LxBusError *);
    void (*bus_add_match)(LxBus *, const char *, LxBusError *);
    int (*bus_request_name)(LxBus *, const char *, unsigned, LxBusError *);
    void (*connection_set_exit_on_disconnect)(LxBus *, unsigned);
    unsigned (*connection_read_write)(LxBus *, int);
    LxMsg *(*connection_pop_message)(LxBus *);
    unsigned (*connection_send)(LxBus *, LxMsg *, uint32_t *);
    LxMsg *(*connection_send_with_reply_and_block)(LxBus *, LxMsg *, int, LxBusError *);
    void (*connection_flush)(LxBus *);
    unsigned (*connection_get_is_connected)(LxBus *);
    LxMsg *(*message_new_method_call)(const char *, const char *, const char *, const char *);
    LxMsg *(*message_new_method_return)(LxMsg *);
    LxMsg *(*message_new_error)(LxMsg *, const char *, const char *);
    void (*message_set_auto_start)(LxMsg *, unsigned);
    void (*message_unref)(LxMsg *);
    unsigned (*message_is_signal)(LxMsg *, const char *, const char *);
    int (*message_get_type)(LxMsg *);
    const char *(*message_get_member)(LxMsg *);
    unsigned (*message_get_no_reply)(LxMsg *);
    unsigned (*message_iter_init)(LxMsg *, LxIter *);
    int (*message_iter_get_arg_type)(LxIter *);
    void (*message_iter_recurse)(LxIter *, LxIter *);
    unsigned (*message_iter_next)(LxIter *);
    void (*message_iter_get_basic)(LxIter *, void *);
    void (*message_iter_init_append)(LxMsg *, LxIter *);
    unsigned (*message_iter_open_container)(LxIter *, int, const char *, LxIter *);
    unsigned (*message_iter_close_container)(LxIter *, LxIter *);
    unsigned (*message_iter_append_basic)(LxIter *, int, const void *);
} LxDbus;

extern LxDbus lx_dbus;
/* A connection of its own to the session bus. NULL without the library or without a bus. */
LxBus *lx_dbus_session(void);

#endif
