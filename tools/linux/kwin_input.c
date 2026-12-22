/* kwin_input.c: moves the pointer and presses buttons and keys in a virtual KWin (KWIN_WAYLAND_NO_PERMISSION_CHECKS=1).
 * Commands on stdin: move X Y | down B | up B | key CODE 0|1 | sleep MS. Only for tests. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

static const struct wl_message requests[] = {
    { "authenticate", "ss", NULL }, { "pointer_motion", "ff", NULL }, { "button", "uu", NULL }, { "axis", "uf", NULL },
    { "touch_down", "2uff", NULL }, { "touch_motion", "2uff", NULL }, { "touch_up", "2u", NULL }, { "touch_cancel", "2", NULL },
    { "touch_frame", "2", NULL }, { "pointer_motion_absolute", "3ff", NULL }, { "keyboard_key", "4uu", NULL } };
static const struct wl_interface fake = { "org_kde_kwin_fake_input", 4, 11, requests, 0, NULL };
static struct wl_proxy *input;

static void global(void *u, struct wl_registry *r, uint32_t name, const char *face, uint32_t version) {
    (void)u;
    if (!strcmp(face, fake.name)) input = wl_registry_bind(r, name, &fake, version < 4 ? version : 4);
}
static void gone(void *u, struct wl_registry *r, uint32_t name) { (void)u; (void)r; (void)name; }
static const struct wl_registry_listener listen = { global, gone };

int main(void) {
    struct wl_display *d = wl_display_connect(NULL);
    if (!d) return puts("no display"), 1;
    wl_registry_add_listener(wl_display_get_registry(d), &listen, NULL);
    wl_display_roundtrip(d);
    if (!input) return puts("no fake input"), 1;
    wl_proxy_marshal(input, 0, "test", "test");
    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        int a = 0, b = 0;
        char w[16] = "";
        sscanf(line, "%15s %d %d", w, &a, &b);
        if (!strcmp(w, "move")) wl_proxy_marshal(input, 9, wl_fixed_from_int(a), wl_fixed_from_int(b));
        else if (!strcmp(w, "down")) wl_proxy_marshal(input, 2, 0x110u + (unsigned)a, 1u);
        else if (!strcmp(w, "up")) wl_proxy_marshal(input, 2, 0x110u + (unsigned)a, 0u);
        else if (!strcmp(w, "key")) wl_proxy_marshal(input, 10, (unsigned)a, (unsigned)b);
        else if (!strcmp(w, "sleep")) { usleep((unsigned)a * 1000u); continue; }
        if (wl_display_roundtrip(d) < 0) return puts("lost"), 1;
        usleep(20000);
    }
    return 0;
}
