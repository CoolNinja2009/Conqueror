/* The model of "Start PCs over the network": the answers of ConquerorRemote, also damaged ones. */
#include "test.h"
#include "netboot_view.h"

#include <string.h>

int main(void) {
    NetbootAdapters a;
    netboot_adapters("192.168.1.5\t1\tEthernet\n10.0.0.2\t0\tCafe Wi-Fi\n\nbad\n", &a);
    CHECK(a.n == 2);
    CHECK(a.a[0].usable && !strcmp(a.a[0].ip, "192.168.1.5") && !strcmp(a.a[0].name, "Ethernet"));
    CHECK(!a.a[1].usable);
    netboot_adapters("", &a);
    CHECK(a.n == 0);

    static NetbootStatus s;
    netboot_status("off\n", &s);
    CHECK(!s.on && s.n == 0);
    netboot_status("on\t192.168.1.5\t50000\tpc.cqimg\npc\t192.168.1.9\taa:bb:cc:dd:ee:ff\task\t12\npc\t\t11:22:33:44:55:66\tnotuefi\t0\npc\tx\ty\tnonsense\t1\n", &s);
    CHECK(s.on && !strcmp(s.image, "pc.cqimg") && !strcmp(s.ip, "192.168.1.5"));
    CHECK(s.n == 2);
    CHECK(s.pc[0].state == NB_PC_ASK && s.pc[0].sent == 12 && !strcmp(s.pc[0].ip, "192.168.1.9"));
    CHECK(s.pc[1].state == NB_PC_NOT_UEFI && !s.pc[1].ip[0]);
    CHECK(netboot_asks(&s));
    netboot_status("on\t1.2.3.4\t1\t\npc\t1.2.3.9\t\timage\t999999999999\n", &s);
    CHECK(!s.image[0] && s.pc[0].sent == 999999999999ull && !netboot_asks(&s));

    /* a long path is cut between two characters */
    char status[600] = "on\t1.2.3.4\t1\t";
    for (int i = 0; i < 150; i++) strcat(status, "\xC3\xA9");
    netboot_status(status, &s);
    CHECK(strlen(s.image) == sizeof s.image - 2);   /* whole two-byte characters only */

    CHECK(netboot_code_ok("123456"));
    CHECK(netboot_code_ok(" 123 456 "));
    CHECK(!netboot_code_ok("12345"));
    CHECK(!netboot_code_ok("1234567"));
    CHECK(!netboot_code_ok("12345a"));
    CHECK(!netboot_code_ok(""));
    return TEST_EXIT();
}
