# Start over the network (feature 272)

`ConquerorRemote` is the server (`remote/src/netboot/`). The app controls it through one request of the pipe protocol. The rescue
system is the client. The server is on Windows only: Linux gives a user no port below 1024.

## The pipe request

`NETBOOT` (80): u8 `op`, string `a`, string `b`, string `c`. The reply is `NET_TEXT` or `ERROR` (`E_INVALID`, with a text for the user).

| op | a, b, c | Text of the reply |
|---|---|---|
| 0 adapters | - | `<address>\t<1: usable>\t<name>` for each IPv4 address of an adapter that is up |
| 1 start | address, rescue image, disk image or "" | the status |
| 2 status | - | `off`, or `on\t<address>\t<HTTP port>\t<image name>` and `pc\t<address>\t<MAC>\t<state>\t<bytes>` for each PC |
| 3 code | the code | the status |
| 4 stop | - | `off` |

States of a PC: `start`, `notuefi`, `load`, `ask`, `ok`, `image`.

## Safety rules

- The server is off until the user starts it. It stops with "Stop the server", with Close, and when Conqueror ends.
- An address is usable when Windows calls its network private or domain, and the address is private or link-local.
- The server looks at its network each 5 seconds. When the network is not private any more, or the address is gone, it stops.
- Each socket is bound to that address. A sender must be in its subnet (a PC without an address sends from 0.0.0.0).
- Proxy DHCP gives no address, mask, router or name server. It answers only option 60 `PXEClient` (UEFI x64, types 7 and 9) and
  `HTTPClient` (type 16). It does not answer a relayed request.
- TFTP and HTTP are read only. A name selects a file from a fixed list. It is never a path on the disk.
- At most 64 PCs are in the list, and 64 transfers of one service run at the same time.
- Conqueror opens no firewall rule. Windows asks the user. UDP 67, 69, 4011 and the transfer ports, and one TCP port, must be permitted
  on private networks.
- The traffic is not encrypted. An other person on the same network can read the disk image while it moves. Use a network that you
  trust, or an image with a password.

## The boot

1. The firmware asks for an address (the router answers) and for a start file (the proxy DHCP answers `bootx64.efi`).
2. TFTP gives `bootx64.efi` (shim of Debian). Shim asks for `grubx64.efi` and gets `netboot/grubnetx64.efi` of the rescue image.
3. GRUB asks for its `grub.cfg`. The server makes the menu. Each name that ends with `grub.cfg` gets it.
4. GRUB loads `live/vmlinuz` and `live/initrd.img`. The signatures are those of Debian, so Secure Boot can stay on.
5. `scripts/rescue-net` (`boot=rescue-net`) gets `live/filesystem.squashfs` over HTTP to RAM and checks `cqr.sha256`.

The rescue image is the `.img` file of `packaging/rescue`. The server reads its EFI partition (FAT32) directly. An image without
`netboot/grubnetx64.efi` is refused.

The hash finds a damaged transfer. It does not protect against a person who can change the traffic.

## The disk image

1. The PC asks `GET /ask` and gets `token`, `code` (6 digits), `name` and `size`, one on each line.
2. The PC shows the code. The user enters it in Conqueror. Conqueror never shows the code of a PC.
3. The PC asks `GET /state/<token>` until the answer is `yes` (`wait`, or `no` when the server does not know the token).
4. `GET /t/<token>/` lists the image, and `GET /t/<token>/<name>` gives it, with ranges. Only the address that asked gets it.
5. `rescue-netimage` mounts it with `httpdirfs`. The user restores it with the usual restore sheet. Nothing writes to a disk by itself.

A new question of the same PC ends its old approval. A DHCP packet changes the address of a PC in the list only before the PC asks for
the image: such a packet has no proof of its sender.

## Words of the UI

"Start PCs over the network", "Network", "Rescue image", "Disk image for the PCs (optional)", "Start the server", "Stop the server",
"PCs that asked", "Code that the PC shows", "Allow".

## Not tested

No firmware, shim, GRUB or rescue system started from this server. The tests use own small clients on 127.0.0.1.
