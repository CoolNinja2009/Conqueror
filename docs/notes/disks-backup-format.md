# Format of a file backup, version 1

A backup of files with versions is one folder, the store. `ConquerorDisk copy` makes it and reads it (`disk/src/backup/`). The operations are in
`disks-backup-protocol.md`. All numbers are little-endian. An ID is 16 random bytes for a file of the store, and 32 bytes for a block.

## The files

| Path | Content |
|---|---|
| `conqueror-backup.cqs` | The head of the store. It shows that the folder is a backup |
| `packs/<2 hex>/<32 hex>.pack` | The blocks. The name is the ID of the pack, and the folder is its first byte |
| `index/<32 hex>.cqi` | Where each block is. Only a faster way: the packs have the same lists |
| `versions/<8 digits>-<8 hex>.cqv` | One version: its number, and 4 random bytes |
| `damaged.cqm` | The blocks that a check found damaged |
| `lock` | The process that changes the store now |
| `*.part` | A file that is not complete. The next change of the store removes it |
| `packs/<2 hex>/<32 hex>.bad` | A damaged pack that a repair replaced. The next prune removes it |

- A file of the store never changes after its rename. A new file gets the name `.part`, a flush, a read past the cache with a comparison, and then its
  name. Only the head and `damaged.cqm` can be replaced, with one rename.
- The files get the read-only attribute (Linux: mode 0400). This stops an accident. It does not stop a program that removes the attribute, and it
  does not stop ransomware. For that, the user disconnects the drive or uses a share that keeps its own snapshots.
- The store never follows a link. A link or a junction in it is damage.

## The head

Each file of the store, but not `lock`, starts with 256 bytes. Each head has all values for the key, so one pack opens without the other files.

| Offset | Size | Content |
|---|---|---|
| 0 | 8 | `CQSTORE\n`, `CQPACK\r\n`, `CQINDEX\n`, `CQVERS\r\n` or `CQMARKS\n` |
| 8 | 4 | The version of the format: 1. A reader refuses another one |
| 12 | 4 | 1: encrypted. 0: not |
| 16 | 16 | The ID of the store |
| 32 | 16 | The ID of this file |
| 48 | 16 | The salt of the password. Zeros without a password |
| 64 | 12 | Argon2id: memory in KiB (65536), passes (3), lanes (1), 4 bytes each. A reader refuses more than 1 GiB, 20 passes or 8 lanes |
| 76 | 32 | The check value of the password |
| 108 | 1 | Pack: 0 for data of files, 1 for folders and records |
| 112 | 8 | Unix ms when the store was made |
| 120 | 8 | The length of the body. 0 for a pack |
| 128 | 32 | BLAKE3 of the body as it is on the drive |
| 252 | 4 | CRC-32 of the bytes 0 to 251 |

The other bytes are zeros. The body of an index, a version or a marks file is one zstd frame, encrypted when the store has a password.

## Keys

With a password, `master` is Argon2id of the password and the salt (32 bytes), the same function as in `disks-image-protocol.md`.

| Key | Value |
|---|---|
| data key | BLAKE3 with the key `master` of `cqbackup data v1` |
| names key | BLAKE3 with the key `master` of `cqbackup names v1`. Without a password: `derive_key("Conqueror backup v1 names", "")` |
| check value | BLAKE3 with the key `master` of `cqbackup check v1` |
| key of one file | BLAKE3 with the data key of the ID of the file |
| key for the IDs of a kind of block | BLAKE3 with the names key of one byte, the kind |

- The cipher is AES-256-GCM with a tag of 16 bytes at the end. The nonce has 4 bytes for the use and 8 bytes for a number: `blk\0` and the offset of
  the block in the pack, `end\0` and the offset of the list of the pack, or `all\0` and 0 for a body. Each file has its own key and no file changes, so no nonce
  comes two times.
- The additional data of a block is the ID of the store, the ID of the pack, the kind, the flag, the size (4 bytes) and the ID of the block. For a list and a
  body it is the ID of the store.
- With a password, the IDs and the cut points depend on the secret key. A person without the password sees the number and the sizes of the packs and
  versions, and the times of the files. This person can't look for a known file.
- A password can't change. A new password needs a new store.

## Blocks

| Kind | Content |
|---|---|
| 1 | Data of a file, a stream or an extended attribute |
| 2 | A part of the list of a folder |
| 3 | A part of a list of block IDs |
| 4 | Problems of a run: lines of JSON |
| 5 | The record of a version |

The ID of a block is BLAKE3 of its bytes, with the key for its kind. A store keeps a block one time.

The cut is FastCDC with the gear table of the first 2,048 bytes of BLAKE3 (names key, `gear`, as an XOF): 256 numbers of 8 bytes. The hash is
`h = (h << 1) + gear[byte]`. It starts at 0 after the least length. A cut comes when the high `bits + 1` bits are 0, and after the usual length when the high `bits - 1` bits are 0.

| | Least | Usual (`bits`) | Most |
|---|---|---|---|
| Data | 512 KiB | 1 MiB (20) | 4 MiB |
| Folders | 16 KiB | 64 KiB (16) | 256 KiB |

A different cut is no error for a reader. It only makes the store larger.

## A pack

A pack is about 32 MiB, and a reader permits 256 MiB. After the head come the blocks, one after the other. Before the stored bytes of each block are 52 bytes:

| Offset | Size | Content |
|---|---|---|
| 0 | 4 | `CQBK` |
| 4 | 1 | The kind |
| 5 | 1 | 1: a zstd frame. 0: the bytes as they are |
| 8 | 4 | The length on the drive, with the tag |
| 12 | 4 | The size of the block, at most 4 MiB |
| 16 | 32 | The ID |
| 48 | 4 | CRC-32 of the bytes 0 to 47 |

After the blocks comes the list: one zstd frame (encrypted with a password) of 46 bytes for each block: kind, flag, length, size, offset of the stored
bytes (4 bytes each), ID. The last 64 bytes are:

| Offset | Size | Content |
|---|---|---|
| 0 | 8 | `CQPKEND\n` |
| 8 | 8 | The offset of the list |
| 16 | 4 | The length of the list on the drive |
| 20 | 4 | The number of blocks |
| 24 | 32 | BLAKE3 of the list as it is on the drive |
| 60 | 4 | CRC-32 of the bytes 0 to 59 |

## An index file

The body has one part for each pack: ID (16), class (1), size of the pack (8), number of blocks (4), and the list with 46 bytes for each block. One file has at
most 256 packs or about one million blocks. A pack that is in no index file, or that has another size, gives its own list. A damaged index file is ignored.

## Folders

The list of a folder is a row of items in the order of the bytes of their names, cut into blocks of kind 2. Each name comes one time, and a reader refuses another
order. `u` is a number of 7 bits for each byte, the low part first. `i` is a `u` of the zigzag form. `b` is a `u` and that many bytes.

One item is a `b` with these members. A later version of the format can add members at the end.

| Member | Type | Content |
|---|---|---|
| what | 1 byte | 1 file, 2 folder, 3 link |
| name | b | WTF-8 (Windows) or the bytes of the name (Linux). In the first list: the full path of the source |
| size, count | u, u | Bytes of a file. A folder has the sum of its bytes, and the number of files and links in it |
| changed, made | i, i | ns from 1970 |
| attributes, uid, gid | u, u, u | Windows attributes, or the mode of Linux |
| number | u | The file ID of the volume. 0: not known |
| flags | u | 1: the file was very new at the read, so the next run reads it again |
| hash | 32 bytes | Only a file: BLAKE3 of all bytes, without a key |
| data | refs | The blocks of the file, or of the list of the folder |
| extras | u, then for each: name b, size u, refs | Alternate data streams or extended attributes |
| link | b | Linux: the target. Windows: one byte (1: a folder), then the reparse data |

`refs` is `u` (the number of IDs times 2, plus 1 when they are indirect) and the IDs. More than 128 blocks are indirect: the IDs of the
data are cut into blocks of kind 3, and `refs` has the IDs of these.

Two folders with the same items have the same blocks. So a version with no change costs only its record and the lists on the way to each change.

## A version

The body is one JSON object, and the same bytes are a block of kind 5 in the last pack of the run.

`v` (1), `id` (the file name), `n`, `name`, `made`, `ended` (Unix ms), `machine`, `system` ("windows", "linux"), `engine`, `sources`, `filters`, `full_read`,
`shadow`, `files`, `folders`, `links`, `bytes`, `read_files`, `read_bytes`, `failed`, `in_use`, `online`, `complete`, `new_bytes`, `stored_bytes`, `root`, `problems`. `root`
and `problems` are {`deep`, `ids`}: the refs of the first list and of the problems.

## Marks

The body has 20 bytes for each mark: the ID of the pack, and the offset of the stored bytes of a block. The index does not use a marked block. So the next run writes it again
when a source still has its bytes, and all versions that need it are good again. The offset 0 is for damage to the head, a block start or the list of the pack: its blocks stay in use, and a repair writes them into a new pack.

## The lock

One process at a time changes the store. It holds the file `lock` with a lock of the system, which goes away when the process ends. The holder also writes
`{"machine", "pid", "from", "beat"}` and counts `beat` up every 5 seconds, because some network drives have no real locks. At its end it makes the file empty. A process that
gets the lock and finds the name of another PC waits 15 seconds. When `beat` changes in this time, the answer is `busy`. Reads need no lock.

## The order of the writes

A run: packs with their check, index files, then the version. A crash leaves packs that no version needs, and the next run uses their blocks. All packs with data are on the drive before
the pack with the record of the version. A stop counts only until that pack has its name.

A prune: the files of the old versions, then the packs without a used block, then the new packs with their check, then the old packs that they replace, then the index.
A read at the same time finds that a pack is away, reads the index again and goes on.

## The way back from damage

1. The head is away or damaged: any pack has the same values. A change of the store writes the head again.
2. The index is away or damaged: each pack has its list.
3. The list or the head of a pack is damaged: the reader looks at each block start in the pack. It takes only blocks with a correct hash. The ID of the pack is
   also its file name.
4. The files of the versions are away: the blocks of kind 5 have the same records.
5. A block is damaged: the files that need it are lost in this store until a run finds the same bytes in a source. All other files stay good.

`backup_repair` does the steps 1 to 4. The packs alone are enough for it.
