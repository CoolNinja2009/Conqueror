/* rescue-keys <seconds>: opens the Disks view of Conqueror with a virtual keyboard of the kernel (uinput): Escape, Ctrl+K, "disks", Enter.
 * The keys have the key codes of a real keyboard. A Wayland "virtual keyboard" (wtype) has codes of its own, and Conqueror reads the
 * codes. It needs root (rescue-app calls it with pkexec). */
#include <fcntl.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int fd;

static void event(int type, int code, int value) {
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = (unsigned short)type, e.code = (unsigned short)code, e.value = value;
    if (write(fd, &e, sizeof e) != sizeof e) exit(1);
}
/* One key, with Ctrl when ctrl is not 0. The pauses give Conqueror a frame for each change. */
static void key(int code, int ctrl) {
    if (ctrl) event(EV_KEY, KEY_LEFTCTRL, 1), event(EV_SYN, SYN_REPORT, 0), usleep(100000);
    event(EV_KEY, code, 1), event(EV_SYN, SYN_REPORT, 0), usleep(100000);
    event(EV_KEY, code, 0), event(EV_SYN, SYN_REPORT, 0), usleep(100000);
    if (ctrl) event(EV_KEY, KEY_LEFTCTRL, 0), event(EV_SYN, SYN_REPORT, 0), usleep(100000);
}

int main(int argc, char **argv) {
    static const int word[] = { KEY_D, KEY_I, KEY_S, KEY_K, KEY_S };
    static const int used[] = { KEY_ESC, KEY_ENTER, KEY_LEFTCTRL, KEY_K, KEY_D, KEY_I, KEY_S };
    unsigned wait = argc > 1 ? (unsigned)atoi(argv[1]) : 3;
    struct uinput_setup setup;
    fd = open("/dev/uinput", O_WRONLY | O_CLOEXEC);
    if (fd < 0) { perror("/dev/uinput"); return 1; }
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    for (size_t i = 0; i < sizeof used / sizeof *used; i++) ioctl(fd, UI_SET_KEYBIT, used[i]);
    memset(&setup, 0, sizeof setup);
    setup.id.bustype = BUS_VIRTUAL;
    strcpy(setup.name, "Conqueror rescue keys");
    if (ioctl(fd, UI_DEV_SETUP, &setup) || ioctl(fd, UI_DEV_CREATE)) { perror("uinput"); return 1; }
    sleep(wait);                                    /* the compositor finds the new keyboard */
    key(KEY_ESC, 0);                                /* closes a palette of an attempt before this one */
    sleep(wait);
    key(KEY_K, 1);
    sleep(wait);
    for (size_t i = 0; i < sizeof word / sizeof *word; i++) key(word[i], 0);
    sleep(wait);
    key(KEY_ENTER, 0);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    return 0;
}
