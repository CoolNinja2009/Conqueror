//! The bytes of a backup store: heads, keys, blocks, packs, and the names of files. The layout is in docs/notes/disks-backup-format.md.
//! No function here touches a file, so a test can give it any bytes.
use std::ffi::{OsStr, OsString};
use std::io;

use aes_gcm::aead::{Aead, Payload};
use aes_gcm::{Aes256Gcm, KeyInit};
use zeroize::Zeroizing;

use crate::fs::{u32le, u64le};
use crate::image::cqimg::{stretch, Kdf, KDF};
use crate::image::{put, random};
use crate::job::Fail;
use crate::table::crc32;

pub type Id = [u8; 32];
/// The ID of a store, a pack, an index or a version.
pub type Uid = [u8; 16];

pub const VERSION: u32 = 1;
pub const HEAD: usize = 256;
pub const BLOCK_HEAD: usize = 52;
const TAIL: usize = 64;
const ENTRY: usize = 46;
const BLOCK_MAGIC: &[u8] = b"CQBK";
const TAIL_MAGIC: &[u8] = b"CQPKEND\n";
/// The largest block before the compression.
pub const MOST_BLOCK: usize = 4 << 20;
/// The largest pack that a reader takes: the target size of a pack, and one more block.
pub const MOST_PACK: u64 = 256 << 20;
const MOST_BODY: u64 = 256 << 20;
/// The bytes that the encryption adds.
const TAG: usize = 16;

/// What a block holds.
pub mod kind {
    /// The bytes of a file, a stream or an extended attribute.
    pub const DATA: u8 = 1;
    /// A part of the list of a folder.
    pub const TREE: u8 = 2;
    /// A list of block IDs, for a file with many blocks.
    pub const LIST: u8 = 3;
    /// The problems of a run.
    pub const NOTE: u8 = 4;
    /// The record of a version.
    pub const RECORD: u8 = 5;
}
const KINDS: usize = 8;

/// The five kinds of files of a store.
pub mod magic {
    pub const STORE: [u8; 8] = *b"CQSTORE\n";
    pub const PACK: [u8; 8] = *b"CQPACK\r\n";
    pub const INDEX: [u8; 8] = *b"CQINDEX\n";
    pub const VERSION: [u8; 8] = *b"CQVERS\r\n";
    pub const MARKS: [u8; 8] = *b"CQMARKS\n";
}

pub fn damaged(what: impl std::fmt::Display) -> Fail {
    Fail::new("damaged", format!("The backup is damaged: {what}."))
}
fn bad(what: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, what.to_string())
}

/// The start of each file of a store. Each one has what the key needs, so each pack opens without the other files.
#[derive(Clone, Copy)]
pub struct Head {
    pub magic: [u8; 8],
    pub store: Uid,
    pub id: Uid,
    pub encrypted: bool,
    pub salt: [u8; 16],
    pub kdf: Kdf,
    pub check: [u8; 32],
    /// 0: a pack of data. 1: a pack of folders and records.
    pub class: u8,
    pub made: i64,
    /// The length and the BLAKE3 hash of the bytes after the head. Not for a pack.
    pub body: u64,
    pub body_hash: [u8; 32],
}

impl Head {
    /// The head of a new store, and its keys.
    pub fn new(password: Option<&str>, made: i64) -> Result<(Head, Keys), Fail> {
        let (mut store, mut salt) = ([0; 16], [0; 16]);
        random(&mut store)?;
        random(&mut salt)?;
        let mut h = Head { magic: magic::STORE, store, id: store, encrypted: password.is_some(), salt, kdf: KDF, check: [0; 32], class: 0, made, body: 0, body_hash: [0; 32] };
        if !h.encrypted {
            (h.salt, h.kdf) = ([0; 16], Kdf { memory: 0, passes: 0, lanes: 0 });
        }
        let keys = Keys::new(&h, password, true)?;
        h.check = keys.check;
        Ok((h, keys))
    }
    /// The head of another file of the same store, with a new ID.
    pub fn other(&self, magic: [u8; 8], class: u8) -> Result<Head, Fail> {
        let mut id = [0; 16];
        random(&mut id)?;
        Ok(Head { magic, id, class, body: 0, body_hash: [0; 32], ..*self })
    }

    pub fn write(&self) -> [u8; HEAD] {
        let mut b = [0; HEAD];
        put(&mut b, 0, &self.magic);
        put(&mut b, 8, &VERSION.to_le_bytes());
        put(&mut b, 12, &u32::from(self.encrypted).to_le_bytes());
        put(&mut b, 16, &self.store);
        put(&mut b, 32, &self.id);
        put(&mut b, 48, &self.salt);
        for (at, v) in [(64, self.kdf.memory), (68, self.kdf.passes), (72, self.kdf.lanes)] {
            put(&mut b, at, &v.to_le_bytes());
        }
        put(&mut b, 76, &self.check);
        b[108] = self.class;
        put(&mut b, 112, &self.made.to_le_bytes());
        put(&mut b, 120, &self.body.to_le_bytes());
        put(&mut b, 128, &self.body_hash);
        let crc = crc32(&b[..HEAD - 4]);
        put(&mut b, HEAD - 4, &crc.to_le_bytes());
        b
    }

    pub fn read(b: &[u8], magic: [u8; 8]) -> Result<Head, Fail> {
        let b = b.get(..HEAD).filter(|b| b[..8] == magic).ok_or_else(|| damaged("a file has a wrong start"))?;
        if crc32(&b[..HEAD - 4]) != u32le(b, HEAD - 4) {
            return Err(damaged("the start of a file is wrong"));
        }
        if u32le(b, 8) != VERSION || u32le(b, 12) > 1 {
            return Err(Fail::unsupported("A newer version of Conqueror made this backup."));
        }
        let uid = |at: usize| -> Uid { b[at..at + 16].try_into().unwrap_or_default() };
        let hash = |at: usize| -> [u8; 32] { b[at..at + 32].try_into().unwrap_or_default() };
        Ok(Head {
            magic,
            store: uid(16),
            id: uid(32),
            encrypted: u32le(b, 12) == 1,
            salt: uid(48),
            kdf: Kdf { memory: u32le(b, 64), passes: u32le(b, 68), lanes: u32le(b, 72) },
            check: hash(76),
            class: b[108],
            made: u64le(b, 112) as i64,
            body: u64le(b, 120),
            body_hash: hash(128),
        })
    }
    /// The two files belong to one store and use one key.
    pub fn same_store(&self, o: &Head) -> bool {
        self.store == o.store && self.encrypted == o.encrypted && self.check == o.check
    }
}

/// The keys of a store.
pub struct Keys {
    /// None: the store has no password.
    data: Option<Zeroizing<[u8; 32]>>,
    /// One key for the IDs of each kind of block.
    ids: Zeroizing<[[u8; 32]; KINDS]>,
    /// The table of the cut into blocks. With a password it is a secret, because the lengths of the blocks tell something about the bytes.
    pub gear: Box<[u64; 256]>,
    pub check: [u8; 32],
}

impl Keys {
    /// `new`: the store is new, so the head has no check value.
    pub fn new(h: &Head, password: Option<&str>, new: bool) -> Result<Keys, Fail> {
        let password = password.filter(|p| !p.is_empty());
        let (data, names, check) = match (h.encrypted, password) {
            (true, None) => return Err(Fail::new("password", "This backup needs a password.")),
            // a person who gives a password must not get a store without one
            (false, Some(_)) => return Err(Fail::new("no_password", "This backup has no password. Its files are not encrypted.")),
            (false, None) => (None, Zeroizing::new(blake3::derive_key("Conqueror backup v1 names", b"")), [0; 32]),
            (true, Some(p)) => {
                let master = stretch(p, &h.salt, h.kdf)?;
                let part = |what: &[u8]| Zeroizing::new(*blake3::keyed_hash(&master, what).as_bytes());
                (Some(part(b"cqbackup data v1")), part(b"cqbackup names v1"), *part(b"cqbackup check v1"))
            }
        };
        if !new && check != h.check {
            return Err(Fail::new("password", "The password is wrong."));
        }
        let mut ids = Zeroizing::new([[0; 32]; KINDS]);
        for (k, id) in ids.iter_mut().enumerate() {
            *id = *blake3::keyed_hash(&names, &[k as u8]).as_bytes();
        }
        let mut table = [0u8; 2048];
        blake3::Hasher::new_keyed(&names).update(b"gear").finalize_xof().fill(&mut table);
        let mut gear = Box::new([0u64; 256]);
        for (g, b) in gear.iter_mut().zip(table.as_chunks::<8>().0) {
            *g = u64::from_le_bytes(*b);
        }
        Ok(Keys { data, ids, gear, check })
    }

    /// The ID of a block: its keyed BLAKE3 hash.
    pub fn id(&self, kind: u8, data: &[u8]) -> Id {
        *blake3::keyed_hash(&self.ids[usize::from(kind) % KINDS], data).as_bytes()
    }

    /// The cipher of one file. Each file has its own key, so a number that is new in the file is a new nonce.
    fn cipher(&self, file: &Uid) -> Option<Aes256Gcm> {
        self.data.as_ref().and_then(|k| Aes256Gcm::new_from_slice(blake3::keyed_hash(k, file).as_bytes()).ok())
    }
    fn seal(&self, file: &Uid, what: &[u8; 4], number: u64, aad: &[u8], data: Vec<u8>) -> Result<Vec<u8>, Fail> {
        match self.cipher(file) {
            None => Ok(data),
            Some(c) => c.encrypt(&nonce(what, number).into(), Payload { msg: &data, aad }).map_err(|_| Fail::new("io", "Conqueror couldn't encrypt the data.")),
        }
    }
    fn unseal(&self, file: &Uid, what: &[u8; 4], number: u64, aad: &[u8], data: Vec<u8>) -> io::Result<Vec<u8>> {
        match self.cipher(file) {
            None => Ok(data),
            Some(c) => c.decrypt(&nonce(what, number).into(), Payload { msg: &data, aad }).map_err(|_| bad("the encrypted data doesn't match")),
        }
    }
}

fn nonce(kind: &[u8; 4], number: u64) -> [u8; 12] {
    let mut n = [0; 12];
    put(&mut n, 0, kind);
    put(&mut n, 4, &number.to_le_bytes());
    n
}

/// Unpacks zstd data with a limit. The memory grows with the real output only.
fn unzstd(data: &[u8], most: u64) -> io::Result<Vec<u8>> {
    let mut out = Vec::new();
    let d = zstd::stream::read::Decoder::new(data).map_err(|_| bad("the compressed data is wrong"))?;
    io::Read::read_to_end(&mut io::Read::take(d, most + 1), &mut out).map_err(|_| bad("the compressed data is wrong"))?;
    if out.len() as u64 > most {
        return Err(bad("the compressed data is too large"));
    }
    Ok(out)
}

/// A small file of the store: a head, and one compressed (and encrypted) body.
pub fn whole(head: &Head, keys: &Keys, body: &[u8]) -> Result<Vec<u8>, Fail> {
    let packed = zstd::bulk::compress(body, 3).map_err(Fail::from)?;
    let sealed = keys.seal(&head.id, b"all\0", 0, &head.store, packed)?;
    let h = Head { body: sealed.len() as u64, body_hash: *blake3::hash(&sealed).as_bytes(), ..*head };
    let mut out = h.write().to_vec();
    out.extend_from_slice(&sealed);
    Ok(out)
}
/// The body of such a file. `own`: the head of the store.
pub fn open_whole(bytes: &[u8], magic: [u8; 8], own: &Head, keys: &Keys) -> Result<(Head, Vec<u8>), Fail> {
    let h = Head::read(bytes, magic)?;
    if !h.same_store(own) {
        return Err(damaged("a file belongs to another backup"));
    }
    let body = &bytes[HEAD..];
    if body.len() as u64 != h.body || *blake3::hash(body).as_bytes() != h.body_hash {
        return Err(damaged("a file is not complete or has wrong bytes"));
    }
    let open = || unzstd(&keys.unseal(&h.id, b"all\0", 0, &h.store, body.to_vec())?, MOST_BODY);
    let plain = open().map_err(|e| damaged(e))?;
    Ok((h, plain))
}

/// One block in a pack.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Entry {
    pub id: Id,
    /// The number of the pack in the index in memory.
    pub pack: u32,
    /// Where the stored bytes start in the pack.
    pub at: u32,
    /// The length in the pack, and before the compression.
    pub len: u32,
    pub size: u32,
    pub kind: u8,
    /// 1: compressed.
    pub flag: u8,
}
impl Entry {
    pub fn write(&self, out: &mut Vec<u8>) {
        out.extend_from_slice(&[self.kind, self.flag]);
        for v in [self.len, self.size, self.at] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out.extend_from_slice(&self.id);
    }
    /// `end`: where the blocks of the pack end.
    fn read(b: &[u8; ENTRY], pack: u32, end: u64) -> Option<Entry> {
        let e = Entry { id: b[14..].try_into().ok()?, pack, at: u32le(b, 10), len: u32le(b, 2), size: u32le(b, 6), kind: b[0], flag: b[1] };
        e.possible(end).then_some(e)
    }
    /// The start of the block in its pack. A look without the list needs it.
    pub fn head(&self) -> [u8; BLOCK_HEAD] {
        let mut h = [0; BLOCK_HEAD];
        put(&mut h, 0, BLOCK_MAGIC);
        (h[4], h[5]) = (self.kind, self.flag);
        put(&mut h, 8, &self.len.to_le_bytes());
        put(&mut h, 12, &self.size.to_le_bytes());
        put(&mut h, 16, &self.id);
        let crc = crc32(&h[..48]);
        put(&mut h, 48, &crc.to_le_bytes());
        h
    }
    fn possible(&self, end: u64) -> bool {
        (kind::DATA..=kind::RECORD).contains(&self.kind)
            && self.flag <= 1
            && self.size as usize <= MOST_BLOCK
            && self.len as usize <= MOST_BLOCK + TAG
            && self.at as usize >= HEAD + BLOCK_HEAD
            && u64::from(self.at) + u64::from(self.len) <= end
    }
}
/// The list of entries of one pack. None: the bytes are not a list.
pub fn read_entries(b: &[u8], pack: u32, end: u64) -> Option<Vec<Entry>> {
    let (rows, rest) = b.as_chunks::<ENTRY>();
    if !rest.is_empty() {
        return None;
    }
    rows.iter().map(|r| Entry::read(r, pack, end)).collect()
}
pub const fn entries_size(count: usize) -> usize {
    count * ENTRY
}

fn aad(store: &Uid, pack: &Uid, e: &Entry) -> [u8; 70] {
    let mut a = [0; 70];
    put(&mut a, 0, store);
    put(&mut a, 16, pack);
    a[32] = e.kind;
    a[33] = e.flag;
    put(&mut a, 34, &e.size.to_le_bytes());
    put(&mut a, 38, &e.id);
    a
}

/// Compresses a block, when that makes it smaller. `level` 0: no compression.
pub fn compress(data: &[u8], level: i32) -> Result<(u8, Vec<u8>), Fail> {
    thread_local!(static TOOL: std::cell::RefCell<Option<(i32, zstd::bulk::Compressor<'static>)>> = const { std::cell::RefCell::new(None) });
    if level > 0 && data.len() > 16 {
        let z = TOOL.with_borrow_mut(|t| -> io::Result<Vec<u8>> {
            if t.as_ref().is_none_or(|t| t.0 != level) {
                *t = Some((level, zstd::bulk::Compressor::new(level)?));
            }
            t.as_mut().map_or(Ok(Vec::new()), |t| t.1.compress(data))
        })?;
        if !z.is_empty() && z.len() < data.len() {
            return Ok((1, z));
        }
    }
    Ok((0, data.to_vec()))
}

/// A pack that grows in memory.
pub struct Pack {
    pub head: Head,
    pub bytes: Vec<u8>,
    pub entries: Vec<Entry>,
}
impl Pack {
    pub fn new(own: &Head, class: u8) -> Result<Pack, Fail> {
        let head = own.other(magic::PACK, class)?;
        Ok(Pack { head, bytes: head.write().to_vec(), entries: Vec::new() })
    }
    /// Adds a block that `compress` made ready. The length that it takes.
    pub fn add(&mut self, keys: &Keys, kind: u8, id: Id, size: usize, flag: u8, stored: Vec<u8>) -> Result<u64, Fail> {
        let at = self.bytes.len() + BLOCK_HEAD;
        let mut e = Entry { id, pack: 0, at: at as u32, len: 0, size: size as u32, kind, flag };
        let sealed = keys.seal(&self.head.id, b"blk\0", at as u64, &aad(&self.head.store, &self.head.id, &e), stored)?;
        e.len = sealed.len() as u32;
        self.bytes.extend_from_slice(&e.head());
        self.bytes.extend_from_slice(&sealed);
        self.entries.push(e);
        Ok((BLOCK_HEAD + sealed.len()) as u64)
    }
    /// Writes the list of the blocks at the end.
    pub fn finish(&mut self, keys: &Keys) -> Result<(), Fail> {
        let mut list = Vec::with_capacity(self.entries.len() * ENTRY);
        self.entries.iter().for_each(|e| e.write(&mut list));
        let packed = zstd::bulk::compress(&list, 3).map_err(Fail::from)?;
        let at = self.bytes.len() as u64;
        let sealed = keys.seal(&self.head.id, b"end\0", at, &self.head.store, packed)?;
        let mut t = [0; TAIL];
        put(&mut t, 0, TAIL_MAGIC);
        put(&mut t, 8, &at.to_le_bytes());
        put(&mut t, 16, &(sealed.len() as u32).to_le_bytes());
        put(&mut t, 20, &(self.entries.len() as u32).to_le_bytes());
        put(&mut t, 24, blake3::hash(&sealed).as_bytes());
        let crc = crc32(&t[..TAIL - 4]);
        put(&mut t, TAIL - 4, &crc.to_le_bytes());
        self.bytes.extend_from_slice(&sealed);
        self.bytes.extend_from_slice(&t);
        Ok(())
    }
}

/// The list of the blocks from the end of a pack. `read`: gives bytes of the pack. An error of the file is an `Err` of the outer kind;
/// a list that is not good is None.
pub fn read_tail(head: &Head, keys: &Keys, size: u64, pack: u32, read: impl Fn(u64, usize) -> io::Result<Vec<u8>>) -> io::Result<Option<Vec<Entry>>> {
    if size < (HEAD + TAIL) as u64 || size > MOST_PACK {
        return Ok(None);
    }
    let t = read(size - TAIL as u64, TAIL)?;
    let (at, len) = (u64le(&t, 8), u64::from(u32le(&t, 16)));
    if &t[..8] != TAIL_MAGIC || crc32(&t[..TAIL - 4]) != u32le(&t, TAIL - 4) || at < HEAD as u64 || at.checked_add(len) != Some(size - TAIL as u64) {
        return Ok(None);
    }
    let sealed = read(at, len as usize)?;
    if blake3::hash(&sealed).as_bytes() != &t[24..56] {
        return Ok(None);
    }
    let list = keys.unseal(&head.id, b"end\0", at, &head.store, sealed).and_then(|b| unzstd(&b, MOST_BODY));
    Ok(list.ok().and_then(|l| read_entries(&l, pack, at)).filter(|l| l.len() == u32le(&t, 20) as usize))
}

/// Finds the blocks of a pack without its list. It goes from block to block, and after a damaged one it looks for the next start.
/// It gives only the blocks with correct bytes.
pub fn scan_pack(head: &Head, keys: &Keys, bytes: &[u8], pack: u32) -> Vec<Entry> {
    let mut out = Vec::new();
    let mut at = HEAD;
    while at + BLOCK_HEAD <= bytes.len() {
        let h = &bytes[at..at + BLOCK_HEAD];
        if &h[..4] == BLOCK_MAGIC && crc32(&h[..48]) == u32le(h, 48) {
            let start = at + BLOCK_HEAD;
            let e = Entry { id: h[16..48].try_into().unwrap_or_default(), pack, at: start as u32, len: u32le(h, 8), size: u32le(h, 12), kind: h[4], flag: h[5] };
            if e.possible(bytes.len() as u64) {
                let end = start + e.len as usize;
                if decode(head, keys, &e, bytes[start..end].to_vec()).is_ok() {
                    out.push(e);
                    at = end;
                    continue;
                }
            }
        }
        // the next place that can be a start
        at += 1;
        match bytes[at..].windows(4).position(|w| w == BLOCK_MAGIC) {
            Some(n) => at += n,
            None => break,
        }
    }
    out
}

/// The bytes of a block, after the check of its hash.
pub fn decode(head: &Head, keys: &Keys, e: &Entry, stored: Vec<u8>) -> io::Result<Vec<u8>> {
    let packed = keys.unseal(&head.id, b"blk\0", u64::from(e.at), &aad(&head.store, &head.id, e), stored)?;
    let data = if e.flag & 1 != 0 { unzstd(&packed, u64::from(e.size))? } else { packed };
    if data.len() != e.size as usize || keys.id(e.kind, &data) != e.id {
        return Err(bad("the bytes of a block are different"));
    }
    Ok(data)
}

// ---- numbers and texts of the records

pub fn put_u(out: &mut Vec<u8>, mut v: u64) {
    while v >= 0x80 {
        out.push(v as u8 | 0x80);
        v >>= 7;
    }
    out.push(v as u8);
}
pub fn put_i(out: &mut Vec<u8>, v: i64) {
    put_u(out, ((v << 1) ^ (v >> 63)) as u64);
}
pub fn put_b(out: &mut Vec<u8>, b: &[u8]) {
    put_u(out, b.len() as u64);
    out.extend_from_slice(b);
}
/// Reads what the `put_` functions wrote. Each function gives None at the end of the bytes.
pub struct Cut<'a>(pub &'a [u8]);
impl<'a> Cut<'a> {
    pub fn u(&mut self) -> Option<u64> {
        let mut v = 0u64;
        for shift in (0..64).step_by(7) {
            let (&b, rest) = self.0.split_first()?;
            self.0 = rest;
            v |= u64::from(b & 0x7F).checked_shl(shift)?;
            if b & 0x80 == 0 {
                return Some(v);
            }
        }
        None
    }
    pub fn i(&mut self) -> Option<i64> {
        self.u().map(|v| (v >> 1) as i64 ^ -((v & 1) as i64))
    }
    pub fn take(&mut self, n: usize) -> Option<&'a [u8]> {
        let (a, b) = self.0.split_at_checked(n)?;
        self.0 = b;
        Some(a)
    }
    pub fn b(&mut self) -> Option<&'a [u8]> {
        let n = usize::try_from(self.u()?).ok()?;
        self.take(n)
    }
    pub fn id(&mut self) -> Option<Id> {
        self.take(32)?.try_into().ok()
    }
}

// ---- names

/// The bytes of a name or a path: UTF-8, with the lone surrogates of Windows in three bytes each (WTF-8), or the bytes of Linux.
#[cfg(windows)]
pub fn name_bytes(n: &OsStr) -> Vec<u8> {
    let mut out = Vec::with_capacity(n.len());
    for c in char::decode_utf16(std::os::windows::ffi::OsStrExt::encode_wide(n)) {
        match c {
            Ok(c) => out.extend_from_slice(c.encode_utf8(&mut [0; 4]).as_bytes()),
            Err(e) => {
                let s = e.unpaired_surrogate();
                out.extend_from_slice(&[0xE0 | (s >> 12) as u8, 0x80 | ((s >> 6) & 0x3F) as u8, 0x80 | (s & 0x3F) as u8]);
            }
        }
    }
    out
}
#[cfg(unix)]
pub fn name_bytes(n: &OsStr) -> Vec<u8> {
    std::os::unix::ffi::OsStrExt::as_bytes(n).to_vec()
}
/// The name of such bytes. None: this system can't have a file with that name.
#[cfg(windows)]
pub fn name_of(mut b: &[u8]) -> Option<OsString> {
    let mut wide: Vec<u16> = Vec::with_capacity(b.len());
    loop {
        let (good, rest) = match std::str::from_utf8(b) {
            Ok(s) => (s, &b[b.len()..]),
            Err(e) => (std::str::from_utf8(&b[..e.valid_up_to()]).ok()?, &b[e.valid_up_to()..]),
        };
        wide.extend(good.encode_utf16());
        if rest.is_empty() {
            return Some(std::os::windows::ffi::OsStringExt::from_wide(&wide));
        }
        let [0xED, x @ 0xA0..=0xBF, y @ 0x80..=0xBF, ..] = *rest else { return None };
        let s = 0xD000 | (u16::from(x & 0x3F) << 6) | u16::from(y & 0x3F);
        // two halves that belong together are one character: only the usual form of it is correct
        if s >= 0xDC00 && good.is_empty() && wide.last().is_some_and(|w| (0xD800..0xDC00).contains(w)) {
            return None;
        }
        wide.push(s);
        b = &rest[3..];
    }
}
#[cfg(unix)]
pub fn name_of(b: &[u8]) -> Option<OsString> {
    Some(std::os::unix::ffi::OsStringExt::from_vec(b.to_vec()))
}

/// The name for a person. U+FFFD stands for what is not Unicode.
pub fn shown(b: &[u8]) -> String {
    String::from_utf8_lossy(b).into_owned()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn store(password: Option<&str>) -> (Head, Keys) {
        let (mut h, _) = Head::new(None, 5).unwrap();
        if password.is_some() {
            // a cheap key for the test
            h = Head { encrypted: true, salt: [7; 16], kdf: Kdf { memory: 8, passes: 1, lanes: 1 }, ..h };
        }
        let k = Keys::new(&h, password, true).unwrap();
        h.check = k.check;
        (h, k)
    }

    #[test]
    fn heads_and_keys() {
        let (h, _) = store(Some("a"));
        let b = h.write();
        let r = Head::read(&b, magic::STORE).unwrap();
        assert!(r.same_store(&h) && r.salt == h.salt && r.made == 5);
        assert!(Keys::new(&r, Some("a"), false).is_ok());
        assert_eq!(Keys::new(&r, Some("b"), false).err().unwrap().code, "password");
        assert_eq!(Keys::new(&r, None, false).err().unwrap().code, "password");
        assert_eq!(Keys::new(&store(None).0, Some("b"), false).err().unwrap().code, "no_password");
        for at in 0..HEAD {
            let mut x = b;
            x[at] ^= 4;
            assert!(Head::read(&x, magic::STORE).is_err(), "{at}");
        }
        // the values of a key can't ask for hours of work
        let mut evil = r;
        evil.kdf.memory = 1 << 30;
        assert_eq!(Keys::new(&evil, Some("a"), false).err().unwrap().code, "damaged");
    }

    #[test]
    fn packs_with_and_without_their_list() {
        for password in [None, Some("secret")] {
            let (h, k) = store(password);
            let mut p = Pack::new(&h, 0).unwrap();
            let blocks: Vec<Vec<u8>> = (0..20u8).map(|i| if i % 3 == 0 { blake3::hash(&[i]).as_bytes().repeat(1 + usize::from(i)) } else { vec![i; usize::from(i) * 700] }).collect();
            for b in &blocks {
                let (flag, stored) = compress(b, 3).unwrap();
                p.add(&k, kind::DATA, k.id(kind::DATA, b), b.len(), flag, stored).unwrap();
            }
            p.finish(&k).unwrap();
            let bytes = &p.bytes;
            let read = |at: u64, n: usize| Ok(bytes[at as usize..at as usize + n].to_vec());
            let list = read_tail(&p.head, &k, bytes.len() as u64, 0, read).unwrap().unwrap();
            assert_eq!(list, p.entries);
            assert_eq!(scan_pack(&p.head, &k, bytes, 0), list);
            for (e, b) in list.iter().zip(&blocks) {
                assert_eq!(&decode(&p.head, &k, e, bytes[e.at as usize..(e.at + e.len) as usize].to_vec()).unwrap(), b);
                if password.is_some() && b.len() > 100 {
                    assert!(!bytes.windows(40).any(|w| w == &b[..40]), "the bytes are readable");
                }
            }
            // each changed bit loses at most one block
            for at in (HEAD..bytes.len()).step_by(7) {
                let mut x = bytes.clone();
                x[at] ^= 0x10;
                let found = scan_pack(&p.head, &k, &x, 0);
                assert!(found.len() + 1 >= list.len(), "{at}: {}", found.len());
                assert!(found.iter().all(|e| list.contains(e)));
            }
        }
    }

    #[test]
    fn whole_files_find_each_change() {
        let (h, k) = store(Some("x"));
        let own = h.other(magic::VERSION, 0).unwrap();
        let b = whole(&own, &k, b"the text of a version").unwrap();
        assert_eq!(open_whole(&b, magic::VERSION, &h, &k).unwrap().1, b"the text of a version");
        for at in 0..b.len() {
            let mut x = b.clone();
            x[at] ^= 1;
            assert!(open_whole(&x, magic::VERSION, &h, &k).is_err(), "{at}");
        }
        assert!(open_whole(&b[..b.len() - 1], magic::VERSION, &h, &k).is_err());
        // a file of another store
        let (h2, k2) = store(Some("x"));
        let foreign = whole(&h2.other(magic::VERSION, 0).unwrap(), &k2, b"x").unwrap();
        assert!(open_whole(&foreign, magic::VERSION, &h, &k).is_err());
    }

    #[test]
    fn numbers() {
        let mut b = Vec::new();
        for v in [0, 1, 127, 128, 300, u64::MAX] {
            put_u(&mut b, v);
        }
        for v in [0, -1, 1, i64::MIN, i64::MAX] {
            put_i(&mut b, v);
        }
        let mut c = Cut(&b);
        assert_eq!([0; 6].map(|_| c.u().unwrap()), [0, 1, 127, 128, 300, u64::MAX]);
        assert_eq!([0; 5].map(|_| c.i().unwrap()), [0, -1, 1, i64::MIN, i64::MAX]);
        assert!(c.u().is_none() && Cut(&[0x80; 20]).u().is_none() && Cut(&[5, 1]).b().is_none());
    }

    #[cfg(windows)]
    #[test]
    fn names_with_lone_surrogates() {
        use std::os::windows::ffi::{OsStrExt, OsStringExt};
        for w in [vec![0x61, 0xD800, 0x62], vec![0xDC00, 0xD83D], vec![0xD83D, 0xDE00], vec![0xD800, 0xD800, 0xDC01], vec![0xE4, 0x20AC], vec![]] {
            let n = OsString::from_wide(&w);
            let b = name_bytes(&n);
            assert_eq!(name_of(&b).unwrap().encode_wide().collect::<Vec<_>>(), w);
        }
        // two forms of one name would be two files for the store and one for Windows
        assert!(name_of(b"\xED\xA0\xBD\xED\xB8\x80").is_none());
        assert!(name_of(b"a\xFFb").is_none() && name_of(b"\xED\xA0").is_none());
    }
}
