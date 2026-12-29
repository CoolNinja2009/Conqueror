/* session_end.c: see plat_session.h. The hold is an inhibitor of systemd-logind: a file descriptor that the system bus gives, and that
 * stays open for the time of the hold. logind holds a shut down and a restart, not a sign-out. The system does not tell about a try. */
#include "desktop.h"
#include "dbus.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "../plat_session.h"

static int held = -1;

void plat_session_hold(const char *why, void (*wake)(void)) {
    static bool refused;
    (void)wake;
    if (!why) {
        if (held >= 0) close(held);
        held = -1;
        refused = false;
        return;
    }
    if (held >= 0 || refused) return;
    LxBus *c = lx_dbus_system();
    if (!c) return;
    LxMsg *m = lx_dbus.message_new_method_call("org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "Inhibit");
    if (m) {
        const char *what = "shutdown", *who = "Conqueror", *mode = "block";
        LxIter it;
        lx_dbus.message_iter_init_append(m, &it);
        lx_dbus.message_iter_append_basic(&it, 's', &what);
        lx_dbus.message_iter_append_basic(&it, 's', &who);
        lx_dbus.message_iter_append_basic(&it, 's', &why);
        lx_dbus.message_iter_append_basic(&it, 's', &mode);
        LxBusError e;
        lx_dbus.error_init(&e);
        LxMsg *r = lx_dbus.connection_send_with_reply_and_block(c, m, 2000, &e);
        if (r && lx_dbus.message_iter_init(r, &it) && lx_dbus.message_iter_get_arg_type(&it) == 'h') lx_dbus.message_iter_get_basic(&it, &held);
        if (r) lx_dbus.message_unref(r);
        lx_dbus.error_free(&e);
        lx_dbus.message_unref(m);
    }
    lx_dbus_close(c);                                  /* the descriptor holds by itself */
    refused = held < 0;                                /* no second question in each frame */
}

bool plat_session_tried(PlatEnd *how) { (void)how; return false; }

bool plat_session_is_ending(void) { return false; }

bool plat_session_end(PlatEnd how) {
    if (plat_test_run()) return true;   /* a hidden test never ends the session */
    char prog[PATH_MAX], verb[24], id[64] = "";
    char *argv[] = { prog, verb, NULL, NULL };
    const char *s = getenv("XDG_SESSION_ID");
    if (how == PLAT_END_SIGNOUT) {
        size_t n = 0;
        for (; s && s[n] && n < sizeof id - 1; n++) {
            if (!((s[n] >= '0' && s[n] <= '9') || (s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z'))) return false;
            id[n] = s[n];
        }
        if (!n || (s && s[n])) return false;
        argv[2] = id;
    }
    snprintf(verb, sizeof verb, "%s", how == PLAT_END_SIGNOUT ? "terminate-session" : how == PLAT_END_RESTART ? "reboot" : "poweroff");
    plat_session_hold(NULL, NULL);                     /* our own end must not wait for our own hold */
    return px_find_program("loginctl", prog, sizeof prog) && lx_start(argv, NULL, false);
}
