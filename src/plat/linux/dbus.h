/* dbus.h: the few functions of libdbus that Conqueror uses. The library loads at run time, so Conqueror also starts without it. */
#ifndef CONQUEROR_LX_DBUS_H
#define CONQUEROR_LX_DBUS_H

#include <stdbool.h>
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
    LxBus *(*connection_open_private)(const char *, LxBusError *);
    unsigned (*bus_register)(LxBus *, LxBusError *);
    void (*connection_close)(LxBus *);
    void (*connection_unref)(LxBus *);
    const char *(*message_get_path)(LxMsg *);
    const char *(*message_get_interface)(LxMsg *);
    const char *(*message_get_error_name)(LxMsg *);
    uint32_t (*message_get_reply_serial)(LxMsg *);
    unsigned (*connection_get_unix_fd)(LxBus *, int *);
} LxDbus;

extern LxDbus lx_dbus;
/* A connection of its own to the session bus. NULL without the library or without a bus. */
LxBus *lx_dbus_session(void);
/* The same for the system bus. The tests give the address of their own bus in CONQUEROR_DISKS_BUS. */
LxBus *lx_dbus_system(void);
void lx_dbus_close(LxBus *c);                          /* NULL-safe; only for a connection of these two functions */

/* The arguments of a message as a tree of plain values, so that a reader needs no iterators. */
typedef struct LxVal LxVal;
struct LxVal {
    char type;                 /* 's': text (also a path, a signature and an array of bytes), 'n': an integer or a boolean, 'd', 'a': an array or
                                  a struct, '{': a dictionary */
    const char *key;           /* an entry of a dictionary: its key when that is a text, else "" */
    const char *s;             /* 's', else "" */
    uint64_t u;                /* 'n'. A negative number is there as int64_t */
    double d;
    LxVal *child, *next;       /* 'a' and '{': the first value; the next value of the same list */
    int n;
};
/* The root is an 'a' with one value for each argument. NULL without memory. Free it with lx_val_free. */
LxVal *lx_val_read(LxMsg *m);
void lx_val_free(LxVal *root);
/* NULL-safe. A missing value or a wrong type gives NULL, "" or def. */
const LxVal *lx_get(const LxVal *dict, const char *key);
const LxVal *lx_at(const LxVal *array, int i);
const char *lx_text(const LxVal *dict, const char *key);
uint64_t lx_num(const LxVal *dict, const char *key, uint64_t def);
double lx_real(const LxVal *dict, const char *key, double def);

/* One entry of an open a{sv} container. type is a basic type ('s', 'b', 't', 'o'); for 'b' the value is an unsigned. */
void lx_opt(LxIter *dict, const char *key, int type, const void *value);

#endif
