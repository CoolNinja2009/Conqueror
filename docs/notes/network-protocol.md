# Conqueror network: setup, pairing and quick send

Conqueror network lets two computers on the same local network find each other, pair, and send files. The
process `ConquerorRemote.exe` (`remote/src/net/`) does all of the network work. The app (`src/ui_net.c`) talks to
the process through the pipe protocol (`docs/notes/remote-protocol.md`). The app has no network code.

## Rules

- Nothing listens and nothing announces before setup, and nothing listens while the network is locked.
- No password goes over the network. Each user types their own password on their own computer.
- Two computers pair one time. Both users compare six digits on their screens, and each user confirms with their
  own password. After pairing, a send needs no password, but the receiver accepts or declines each transfer.
- The network works on private networks only, unless the user clears "Only on private networks" in the
  network sheet.

## Setup and the identity

Setup asks for a user name (1 to 32 characters), a password (12 characters or more) and who can see this
computer. The process makes an X25519 key pair. This key is the identity of the computer on the network.

The process keeps its files in `%LOCALAPPDATA%\Conqueror\net` (`CONQUEROR_NET_DIR` changes the folder, for tests):

| File | Contents |
|---|---|
| `identity.cnid` | User name, settings, the public key, and the private key sealed with the password |
| `peers.txt` | The paired computers: device ID, public key, name, date of pairing |
| `device.id` | A random 16-byte ID for this computer. Reset does not remove it. |
| `net.log` | One line for each session from another computer: time, address, device, purpose, result |

The private key is sealed with XChaCha20-Poly1305. The key for the seal comes from Argon2id (64 MiB, 3 passes,
1 lane) with a random 16-byte salt. The additional data is a label and the public key, so a changed public key
in the file stops the unlock.

The fingerprint is the first 25 bytes of the SHA-256 of the public key, in base32 (8 groups of 5 characters). The
base32 alphabet has no `I`, `L`, `O` or `U`. The avatar color comes from the public key.

### Windows Hello

When the user selects "Unlock with Windows Hello", the process makes a key in `KeyCredentialManager` (name
"Conqueror network") and signs a random challenge. The signature is RSASSA-PKCS1-v1_5, so the same challenge
always gives the same signature. The SHA-256 of the signature is the key of a second seal of the private key. An
unlock with Windows Hello signs the challenge again and opens the second seal. When Windows Hello is not
available or the user cancels, setup completes without it.

### The password check for changes

These requests need the password again if the last check is older than 120 seconds: `NET_SET`, `NET_RECOVERY`,
`NET_PAIR`, a yes to `NET_PAIR_ANSWER`, and `NET_FORGET`. Without a recent check, the process replies `ERROR`
with `E_NEEDS_PASSWORD`. The app then shows the password sheet, sends `NET_CONFIRM` and sends the request again.

### Recovery file

The recovery file (`Conqueror recovery.cnrec` in Documents) has the private key sealed with a recovery code. The
code is 25 base32 characters in 5 groups. The app shows the code one time. The key for this seal comes from
Argon2id (19 MiB, 2 passes). `NET_RESTORE` opens the file with the code and seals the key again with a new
password. The fingerprint stays the same, so paired computers do not see a key change.

### Reset

`NET_RESET` removes `identity.cnid`, `peers.txt` and the Windows Hello key. The computer gets a new key at the next
setup, and paired computers see a key change.

## Pipe messages

The requests and replies use the frames of `docs/notes/remote-protocol.md`. The protocol version stays 1. An
older process replies `ERROR` with `E_PROTOCOL` to these kinds.

| Kind | Request | Payload | Reply |
|---|---|---|---|
| 40 | `NET_STATUS` | none | `NET_STATE` |
| 41 | `NET_SETUP` | user string, password string, visibility `u8`, private only `bool`, Hello `bool` | `NET_STATE` |
| 42 | `NET_UNLOCK` | password string (empty: Windows Hello) | `NET_STATE` |
| 43 | `NET_LOCK` | none | `NET_STATE` |
| 44 | `NET_CONFIRM` | password string | `OK` |
| 45 | `NET_SET` | visibility `u8`, private only `bool`, Hello `bool` | `NET_STATE` |
| 46 | `NET_RECOVERY` | path string | `NET_RECOVERY_CODE` |
| 47 | `NET_RESTORE` | path string, code string, new password string | `NET_STATE` |
| 48 | `NET_RESET` | none | `NET_STATE` |
| 50 | `NET_WATCH` | none | `NET_EVENT` replies until `CANCEL` |
| 51 | `NET_PAIR` | device string (32 hex digits) | `OK`, then events |
| 52 | `NET_PAIR_ANSWER` | pairing ID `u32`, yes `bool` | `OK` |
| 53 | `NET_SEND` | device string, count `u32` (1 to 1000), paths | `NET_STARTED` |
| 54 | `NET_OFFER_ANSWER` | transfer ID `u32`, yes `bool` | `OK` |
| 55 | `NET_FORGET` | device string | `OK` |
| 56 | `NET_TRANSFER_CANCEL` | transfer ID `u32` | `OK` |

| Kind | Reply | Payload |
|---|---|---|
| 120 | `NET_STATE` | setup, unlocked, Hello, Hello available, listening (`bool` each), visibility `u8`, private only `bool`, user, fingerprint, avatar (strings), color `u32` |
| 121 | `NET_RECOVERY_CODE` | code string |
| 122 | `NET_EVENT` | kind `u8`, ID `u32`, device, name, text, extra (strings), flags `u32`, a `u64`, b `u64` |
| 123 | `NET_STARTED` | transfer ID `u32` |

Visibility: 0 everyone on the network, 1 only paired computers, 2 nobody (this computer can still send).

New error codes: `E_NEEDS_PASSWORD` 13, `E_LOCKED` 14, `E_INVALID` 15.

### Events

`NET_WATCH` first sends the state and all known computers, then one event for each change. A watch that falls
behind gets the full list again.

| Kind | Name | Fields |
|---|---|---|
| 1 | `PEER` | device, name, text = fingerprint, flags, a = avatar color |
| 2 | `PEER_GONE` | device |
| 3 | `PAIR_CODE` | ID, device, name, text = the six digits, extra = fingerprint, flags (`MINE` when this side asked) |
| 4 | `PAIR_DONE` | ID, device, name, flags (`OK` when both users said yes), text = the reason when not |
| 5 | `OFFER` | ID, device, name, text = first top item, extra = `folder` or empty, flags = top items, a = total bytes, b = file count |
| 6 | `PROGRESS` | ID, device, name, a = bytes done, b = total bytes, flags (`MINE` for a send) |
| 7 | `TRANSFER_DONE` | ID, device, flags (`OK`), text = the error or the folder of the files |
| 8 | `STATE` | the state changed: the app sends `NET_STATUS` |

Flags: `PAIRED` 1, `ONLINE` 2, `KEY_CHANGED` 4, `NAME_CHANGED` 8, `MINE` 16, `OK` 32.

## On the network

### Discovery

UDP multicast, group `239.255.43.217`, port 43217. A packet is at most 512 bytes:

`CQN1` | kind `u8` (1 announce, 2 query) | device (16 bytes) | public key (32 bytes) | TCP port `u16` | name length `u8` | name (UTF-8, at most 64 bytes)

- Everyone: the process announces every 5 seconds and answers queries.
- Only paired computers: the process does not announce. It answers a query only from a paired device. Its own
  queries send the device ID only, with no name and no public key.
- Nobody: the process does not announce and does not answer.

A computer that sends nothing for 20 seconds is offline.

### DNS-SD

DNS-SD runs beside the multicast, through the DNS API of Windows (`DnsServiceRegister`, `DnsServiceBrowse`,
`DnsServiceResolve`, Windows 10 1903 or later). The service is `_conqueror._tcp.local`. The instance name is the
device ID in hex. The TXT record has `v` (1), `d` (device ID, hex), `k` (public key, hex) and `n` (name).

- Everyone: the process registers its instance with the TCP port, and browses.
- Only paired computers: the process browses only. Paired computers find it with the multicast query.
- Nobody: no DNS-SD.

The process resolves each instance that it finds every 5 seconds. An instance that does not answer goes offline
after 20 seconds, as with the multicast.

### Sessions

TCP, port 43217 (another port when 43217 is in use; the announce gives the port). Each Noise message has a `u16`
big-endian length before it. The handshake is `Noise_XX_25519_ChaChaPoly_BLAKE2s` with the prologue
`conqueror-net-1`. The responder sends its `Hello` in message 2, and the initiator sends its `Hello` (with the
purpose: 1 pair, 2 send) in message 3. After the handshake, each message is one Noise transport message.

Session messages use the encoding of the pipe protocol (little-endian, strings with a `u32` length):

| Type | Message | Payload |
|---|---|---|
| 1 | `Hello` | device (16 bytes), name string, purpose `u8` |
| 2 | `Confirm` | yes `bool` |
| 3 | `Offer` | transfer ID (16 bytes), more `bool`, count `u32` (1 to 40), then name string and size `u64` for each entry |
| 4 | `Accept` | more `bool`, count `u32` (0 to 40), then index `u32` and offset `u64` for each entry that does not start at 0 |
| 5 | `Decline` | none |
| 6 | `Chunk` | file `u32`, data (at most 60 KiB) |
| 7 | `FileEnd` | file `u32`, SHA-256 (32 bytes) |
| 8 | `FileResult` | file `u32`, OK `bool` |
| 9 | `Done` | none |
| 10 | `Error` | text string |

### Pairing

1. The two sides do the handshake. Each side shows the six digits: the first bytes of
   SHA-256(`conqueror-sas` || handshake hash), as `123 456`. An attacker in the middle can not make the digits
   the same on both sides.
2. Each user compares the digits and types their own password.
3. Each side sends `Confirm`. When both sides say yes, each side adds the other to `peers.txt`.

### Quick send

1. The sender connects, checks that the public key is the one in `peers.txt`, and sends the entries in `Offer`
   messages of 40 entries. `more` is true on all but the last message.
2. The receiver refuses a computer that is not paired. It asks its user, and waits at most 10 minutes.
3. The receiver sends `Accept` messages, or `Decline`. An entry with a partial file (`<name>.<4 bytes of the transfer
   ID>.conqpart`) has its size as the offset. An entry that arrived in an earlier try has the offset `u64::MAX`, and
   the sender skips it.
4. The sender sends the rest of each file in chunks, then `FileEnd` with the SHA-256 of the whole file. An empty
   folder has only `FileEnd`.
5. The receiver checks the hash, renames the partial file (`a (2).txt` when the name is in use), writes
   Mark-of-the-Web (`Zone.Identifier`, ZoneId 3), and sends `FileResult`.

### Folders

An entry name is a relative path with `/`: `a.txt`, `Photos/2024/b.jpg`, or `Photos/Empty/` (with `/` at the end)
for an empty folder. The sender walks each folder that the user sends. It does not follow links or junctions. A
send has at most 10,000 entries, 32 folder levels and 1024 bytes in one name. The receiver checks each part of each
name, and refuses two entries with the same name.

A top folder whose name is in use in Downloads gets a free name (`Photos (2)`). The receiver keeps a record of the
transfer in `transfers\<transfer ID>.txt` in the net folder: the folder name of each top folder, and each entry that
arrived. The next try of the same transfer uses the same folders and skips what arrived. The record goes when the
transfer is complete.

The offer event gives the first top item in text, `folder` in extra when it is a folder, the number of top items in
flags, and the number of files in b.

### Drop

A paired computer that is online takes a drop in the sidebar. The drop is a quick send of the dropped files and
folders, from Conqueror or from another program. The label of the drag is "Send to NAME".

The transfer ID is the first 16 bytes of the SHA-256 of the receiver's key and the names, sizes and modification
times of the files. The same send after a break continues from the partial files.

The receiver checks each file name: one name, no folder, no reserved name (`CON`, `NUL`, `COM1` and the others),
no `<>:"/\|?*`, no control characters, no space or dot at the end.

### A changed key

When a paired device ID comes with a different public key, the process marks the computer "key changed" and
does not send to it. The user must forget the computer and pair again.

### Limits

At most 16 sessions at the same time and 4 from one address. A session stops after 30 seconds without data,
except while a user decides. At most 10,000 entries in one send and 256 paired computers.

## The firewall

The installer option "Allow Conqueror network through the firewall" (off by default) adds an inbound rule for
`ConquerorRemote.exe` on the private profile. Windows asks for an administrator. An uninstall that the user starts
removes the rule. Without the rule, Windows asks the first time that the process listens.

## Captures

`CONQUEROR_NET_SHEET` opens one sheet with sample data, for captures: `setup`, `unlock`, `confirm`, `net`, `offer`
(the recovery file offer), `recovery`, `restore`, `reset`, `pair`, `incoming` (a file offer).

## Not done yet, and differences from PRODUCT_SPEC

- Each chunk is encrypted by the Noise transport (ChaCha20-Poly1305). There is no second XChaCha20 layer for each
  chunk.
- Bare does not draw color emoji. The pairing code is six digits, and the avatar is the first letter of the name
  on the key color.
