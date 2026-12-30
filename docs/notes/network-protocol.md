# Conqueror network: the protocol

Conqueror network lets two computers on the same local network find each other, pair, send files, share folders,
sync and run commands on each other. The
process `ConquerorRemote.exe` (`remote/src/net/`) does all of the network work. The app (`src/ui_net.c`) talks to
the process through the pipe protocol (`docs/notes/remote-protocol.md`). The app has no network code.

## Rules

- Nothing listens and nothing announces before setup, and nothing listens while the network is locked.
- No password goes over the network. Each user types their own password on their own computer.
- Two computers pair one time. Both users compare six digits on their screens, and each user confirms with their
  own password. After pairing, a send needs no password, but the receiver accepts or declines each transfer.
- The network works on private networks only, unless the user clears "Only on private networks" in the
  network sheet.
- A shared folder is visible only to the paired computers and the guests that the owner selects. Each sync and
  the commands are off until both users turn them on for each other.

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
| 57 | `NET_SHARES` | none | `NET_SHARE_LIST` |
| 58 | `NET_SHARE_SET` | name string, root string (a folder or a remote URL; empty removes the share) | `OK` (needs the password check) |
| 59 | `NET_SHARE_ALLOW` | share, who (`dev:<device>` or `key:<public key>`), name (strings), permission `u8` (0 none, 1 read, 2 read and change) | `OK` (needs the password check) |
| 60 | `NET_GUEST_CODE` | share string, permission `u8` | `NET_TEXT` with the code (needs the password check) |
| 61 | `NET_GUEST_JOIN` | device string, code string | `NET_TEXT` with the name of the computer |
| 62 | `NET_SYNC_SET` | device string, options `u32`, allowlist string | `OK` (more commands need the password check) |
| 63 | `NET_PROGRESS_PUT` | key string, position `u64`, duration `u64`, time `u64` (milliseconds) | `OK` |
| 64 | `NET_COMMAND` | device string, command line string | `OK` when the other computer took it |
| 65 | `NET_STREAM` | device string, path string (`/share/a/b.mkv`) | `NET_TEXT` with an `http://127.0.0.1` URL |
| 66 | `NET_ADD_ADDRESS` | address string | `NET_TEXT` with the name of the computer |
| 67 | `NET_LOCALSEND` | on `bool` | `OK` |
| 68 | `NET_NOTICE` | text string (see "Notices") | `OK` at once. `E_INVALID` for a text that is not valid |

| Kind | Reply | Payload |
|---|---|---|
| 120 | `NET_STATE` | setup, unlocked, Hello, Hello available, listening (`bool` each), visibility `u8`, private only `bool`, user, fingerprint, avatar (strings), color `u32` |
| 121 | `NET_RECOVERY_CODE` | code string |
| 122 | `NET_EVENT` | kind `u8`, ID `u32`, device, name, text, extra (strings), flags `u32`, a `u64`, b `u64` |
| 123 | `NET_STARTED` | transfer ID `u32` |
| 124 | `NET_TEXT` | text string |
| 125 | `NET_SHARE_LIST` | LocalSend on `bool`, count `u32`, then name and root (strings) for each share, count `u32`, then share, who, name (strings) and permission `u8` for each permission |

Visibility: 0 everyone on the network, 1 only paired computers, 2 nobody (this computer can still send).

New error codes: `E_NEEDS_PASSWORD` 13, `E_LOCKED` 14, `E_INVALID` 15.

### Events

`NET_WATCH` first sends the state and all known computers, then one event for each change. A watch that falls
behind gets the full list again.

| Kind | Name | Fields |
|---|---|---|
| 1 | `PEER` | device, name, text = fingerprint, flags, a = avatar color, b = sync options, extra = the name at the pairing (with `NAME_CHANGED`), a tab, and the allowlist |
| 2 | `PEER_GONE` | device |
| 3 | `PAIR_CODE` | ID, device, name, text = the six digits, extra = fingerprint, flags (`MINE` when this side asked) |
| 4 | `PAIR_DONE` | ID, device, name, flags (`OK` when both users said yes), text = the reason when not |
| 5 | `OFFER` | ID, device, name, text = first top item, extra = `folder` or empty, flags = top items, a = total bytes, b = file count |
| 6 | `PROGRESS` | ID, device, name, a = bytes done, b = total bytes, flags (`MINE` for a send) |
| 7 | `TRANSFER_DONE` | ID, device, flags (`OK`), text = the error or the folder of the files |
| 8 | `STATE` | the state changed: the app sends `NET_STATUS` |
| 9 | `PROGRESS_SYNC` | device, name, text = key, a = position, b = duration (ms), extra = time (Unix ms). The start of `NET_WATCH` sends the kept records without a device. |
| 10 | `COMMAND` | device, name, text = the command line |
| 11 | `GUEST` | name = the guest, text = the share |
| 12 | `NOTICE` | device, name, text = a message about a finished job |

Flags: `PAIRED` 1, `ONLINE` 2, `KEY_CHANGED` 4, `NAME_CHANGED` 8, `MINE` 16, `OK` 32, `HOST` 64 (this computer
joined a share of that computer with a guest code; it is not paired).

Sync options: `CLIP` 1 (the clipboard text), `PROGRESS` 2 (watch progress), `COMMANDS` 4 (the computer can run
the commands of its allowlist here), `NOTICES` 8 (messages about finished backups and disk jobs, in both directions).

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
purpose) in message 3. After the handshake, each message is one Noise transport message.

| Purpose | What the session does |
|---|---|
| 1 | Pairing |
| 2 | A quick send |
| 3 | File requests on the shares of the responder |
| 4 | A guest code (SPAKE2), then file requests |
| 5 | One `Clip`, `Progress`, `Command` or `Notice` message, and its answer (`Done` or `Error`) |
| 6 | Only the handshake: a computer added by address |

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
| 11 | `FsReq` | operation `u8`, share, path, path 2 (strings), a `u64` |
| 12 | `FsEntries` | more `bool`, count `u32` (0 to 50), then name string, kind `u8`, size `u64`, time `i64`, flags `u32` for each entry |
| 13 | `FsOk` | a `u64` |
| 14 | `FsErr` | error code `u16` (the codes of the pipe protocol), text string |
| 15 | `FsData` | data (at most 1 MiB) |
| 16 | `FsEnd` | none |
| 17 | `Pake` | data (at most 1024 bytes) |
| 18 | `Clip` | text string (at most 60,000 bytes) |
| 19 | `Progress` | key string, position `u64`, duration `u64`, time `u64` |
| 20 | `Command` | command line string |
| 21 | `Notice` | text string (at most 500 bytes, see "Notices") |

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
   the sender skips it. A partial name above 255 characters is cut and gets a part of its hash. Each side waits 30 s,
   and 1 s more for each 8 MiB of the partial file.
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
transfer in `transfers\<transfer ID>.txt` in the net folder: the folder name of each top folder, and each file that
arrived, with the name that it got. A file that is not there any more, or has a different size, comes again with a free name. The next try of the same transfer uses the same folders and skips what arrived. The record goes when the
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

### Shared folders

The owner keeps the shares in `shares.txt` in the network folder: a name, a root, and the permission of each
paired computer (`dev:<device>`) or guest (`key:<public key>`). A root is a folder of the owner's computer, or a
remote location that the owner's app connects to (`sftp://`, `smb://` and the other schemes). For a remote root,
the owner's process uses its own connection: the credentials stay on the owner's computer, and the other
computer never sees them.

The other computer opens `peer://<device>/` in a tab. The root folder of that location has one folder for each
share that the computer can use. A share that the computer can only read has the read-only flag. The tab sends
`FsReq` messages on one session (purpose 3), and opens the session again when it closes:

| Operation | Name | Answer |
|---|---|---|
| 1 | `SHARES` | `FsEntries` (the shares that this computer can use) |
| 2 | `LIST` | `FsEntries` (more than one message for a large folder) |
| 3 | `STAT` | `FsEntries` with one entry |
| 4 | `READ` | a = offset; `FsData` messages, then `FsEnd`, on a session of its own |
| 5 | `PUT` | a = size; `FsOk` (start), then the other side sends `FsData` and `FsEnd`, then `FsOk` with the size; on a session of its own |
| 6 | `MKDIR` | `FsOk` |
| 7 | `REMOVE` | a = 1 for a folder, 2 for a folder and all of its contents; `FsOk` |
| 8 | `RENAME` | path 2 = the new path; `FsOk` |

The owner checks the permission for each request: read for `LIST`, `STAT` and `READ`, read and change for the
others. A share that the computer can not use is "not found". A path part `..`, `.`, an empty part, `:` or `\`
is refused. A path that goes out of the share through a junction or a link is refused: the deepest part of the
path that exists must be in the share after `canonicalize`. A file that a peer puts in a local share gets
Mark-of-the-Web, as a received file does. The share itself can not be removed or renamed.

### Guest codes

The owner selects a share and makes a guest code: 9 digits, shown as `123 456 789`. The code works one time, for
10 minutes, and allows 3 tries. The guest selects the owner's computer and types the code (purpose 4):

1. The guest sends `Pake`: the first 3 digits (they pick the code) and the SPAKE2 message A. The password of
   SPAKE2 is all 9 digits. The identities are the two public keys of the Noise session.
2. The owner sends `Pake`: the SPAKE2 message B and a confirmation (HMAC-SHA-256 of the SPAKE2 key, the role and
   the Noise handshake hash).
3. The guest checks the confirmation and sends its own confirmation in `Pake`.
4. The owner checks it, adds the permission for the guest's key and sends `FsOk`. The guest keeps the owner's
   computer in `hosts.txt`.

An attacker who does not know the code gets one guess for each try, and the confirmation binds the code to this
Noise session. After the join, the guest opens `peer://<device>/` as a paired computer does, and the owner checks
the guest's key on each session.

### Sync

Each sync goes only to paired computers that are on the network, and only when the option is on for that computer.
The receiver also checks its own option for the sender: both users must turn it on.

- Clipboard: the process looks at the clipboard sequence number each 0.7 seconds. New text (60,000 bytes or less)
  goes in a `Clip` message. The text that came from a peer is not sent back.
- Watch progress: the key of a video is its file name in lowercase and its size (`film.mkv|734003200`), so the
  same video has the same key in any folder. The app sends the progress of a video that played on this computer
  when it changes. The receiver keeps the newest record for each key (2,000 or fewer, in `progress.txt`). When
  the user plays a video, newer progress from a peer comes first: the app writes it to the watch history before
  the player starts.

### Commands

`:on COMPUTER COMMAND` or `COMMAND @COMPUTER` sends a command line to a paired computer (`Command` message,
purpose 5). The receiver runs the command only when:

- the commands option is on for the sender, and its allowlist has the name of the command (the first word),
- the line has no `;`, no line break and no placeholder,
- the command is one that rules can run. It runs as a rule step does: no sheet opens.

The app shows each command that a peer runs. A rule uses `:on` (the parser refuses `@` in a rule). The paths in
the command are paths on the other computer: the sender checks only the words of the command.

### Notices

A paired computer gets a short message when a backup, a clone, a restore or an erase ends on this computer
(`Notice` message, number 21, purpose 5). The text is, for example, `Backup "Photos" is done` or `The clone isn't
complete`. It has no path, serial number or error detail.

The sender sends it only to the paired computers that are online and have the `NOTICES` option on. It sends nothing
when the network is locked. It does not try again later, and it does not tell the user if a computer didn't take it.

The receiver checks the message:

- The text has 1 to 500 bytes of UTF-8 in one line, without control characters, line separators or marks that
  change the direction of text. A text that breaks this rule is not a valid message.
- The sender is paired, and the `NOTICES` option is on for it on the receiver.
- At most 10 messages in one minute from one computer. The receiver answers `Error` for the others and drops them.

The app shows the text in a toast, with the name of the computer in front. It never runs or opens anything from it.

A version of Conqueror without this message does not know the number 21. Its parser refuses the message and closes
the connection without an answer. The sender ignores this error. Such a version also removes the `NOTICES` bit from
the options.

### Video streams

A video in a `peer://` tab plays through a local HTTP server of the process (`127.0.0.1`, a random port). The
URL has a random token for each video. The server takes `GET` and `HEAD` with `Range`, and reads the file with
`READ` from the owner. Only connections from this computer are taken.

### Computers by address

On Tailscale, ZeroTier and other networks where discovery does not reach, the user adds a computer by its address
(`NET_ADD_ADDRESS`, port 43217 when the address has none). The process makes a session with purpose 6, which ends
after the handshake, and learns the device, the key and the name. The addresses are in `addresses.txt`, and the
process tries them again each 15 seconds. Pairing then works as on a local network.

### LocalSend

When the user turns on "Receive files from LocalSend apps", the process acts as a LocalSend v2 receiver over
HTTP on port 53317: it announces itself to the LocalSend multicast group (224.0.0.167) and takes `register`,
`info`, `prepare-upload`, `upload` and `cancel`. LocalSend has no pairing and no verified identity. The offer
shows the sender as "NAME (LocalSend, not verified)", the user accepts each transfer, and the files go to the
Downloads folder with Mark-of-the-Web. It works on private networks only, as the other parts do. Conqueror does not send to LocalSend devices. The choice is in
`localsend.txt`.

### A changed key

When a paired device ID comes with a different public key, the process marks the computer "key changed" and
does not send to it. The user must forget the computer and pair again.

### Limits

At most 16 sessions at the same time and 4 from one address. A session stops after 30 seconds without data,
except while a user decides. A file session stops after 5 minutes without a request. At most 10,000 entries in
one send, 256 paired computers, 64 shares, 1,024 permissions, 32 commands in an allowlist and 64 stream tokens.

## The firewall

The installer option "Allow Conqueror network through the firewall" (off by default) adds an inbound rule for
`ConquerorRemote.exe` on the private profile. Windows asks for an administrator. An uninstall that the user starts
removes the rule. Without the rule, Windows asks the first time that the process listens.

## Captures

`CONQUEROR_NET_SHEET` opens one sheet with sample data, for captures: `setup`, `unlock`, `confirm`, `net`, `offer`
(the recovery file offer), `recovery`, `restore`, `reset`, `pair`, `incoming` (a file offer), `shares`, `share`,
`peer` (the sync settings of a computer), `join`, `code` (a guest code), `add` (a computer by address).

## Not done yet, and differences from PRODUCT_SPEC

- Each chunk is encrypted by the Noise transport (ChaCha20-Poly1305). There is no second XChaCha20 layer for each
  chunk.
- Bare does not draw color emoji. The pairing code is six digits, and the avatar is the first letter of the name
  on the key color.
- The clipboard sync sends text only (no pictures and no files).
- There is no internet relay. Computers on different networks connect through a VPN (Tailscale, ZeroTier) and
  "Add by address".
- The LocalSend compatibility receives only, over HTTP (not HTTPS).
- The video stream does not record watch progress on the computer that plays it.
- The automated tests run two and three processes on one computer (loopback). Nothing of milestone 9 was tested
  between two real computers.
