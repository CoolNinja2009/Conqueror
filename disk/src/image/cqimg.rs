//! Conqueror's own image: a header, blocks with a hash each, an index, facts about the source and a trailer. Version 1 is a full
//! image. Version 2 has a parent: a block that did not change is in an earlier image (`chain.rs` finds it).
//! The layout is in docs/notes/disks-image-protocol.md.
use std::fs::File;
use std::io::{self, Read};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

use aes_gcm::aead::{Aead, Payload};
use aes_gcm::{Aes256Gcm, KeyInit};
use serde_json::Value;
use zeroize::Zeroizing;

use super::out::Outputs;
use super::{bad, damaged, hex, is_zero, pieces, put, random, within, write_at, Hole, Image, Info, Src};
use crate::dev::Dev;
use crate::fs::{u16le, u32le, u64le};
use crate::job::Fail;
use crate::table::crc32;

pub const MAGIC: &[u8] = b"CQIMG\r\n\x1a";
const END: &[u8] = b"CQIMGEND";
const HEADER: usize = 4096;
const TRAILER: usize = 512;
pub const BLOCK: u32 = 1 << 20;
/// The most blocks of one image: 16 TiB with blocks of 1 MiB. It limits the memory of the index.
pub const MOST_BLOCKS: u64 = 1 << 24;
pub const MOST_PARTS: u32 = 10_000;
pub const LEAST_PART: u64 = 65536;
const ENTRY: usize = 46;
const MOST_META: u64 = 1 << 20;
/// The most images that one image can stand for after joins.
pub const MOST_STANDS: usize = 32;
const MOST_NAME: usize = 1024;

const ENCRYPTED: u32 = 1;
const INCREMENTAL: u32 = 2;

pub const UNUSED: u8 = 0;
pub const ZEROS: u8 = 1;
pub const DATA: u8 = 2;
pub const PARENT: u8 = 3;
pub const UNREAD: u8 = 4;

pub type Uuid = [u8; 16];
/// A value that names the exact content of an image: BLAKE3 of its header, of the hash of its index and of the hash of its facts.
/// The index has the hash of each block, and the header of an incremental image has the digest of its parent.
pub type Digest = [u8; 32];

#[derive(Clone, Copy, Default)]
struct Entry {
    kind: u8,
    flag: u8,
    /// The image of the chain that has the bytes. 0: this one.
    layer: u8,
    len: u32,
    offset: u64,
    hash: [u8; 32],
}

#[derive(Clone, Copy)]
pub struct Kdf {
    pub memory: u32,
    pub passes: u32,
    pub lanes: u32,
}
pub const KDF: Kdf = Kdf { memory: 64 * 1024, passes: 3, lanes: 1 };

struct Key(Aes256Gcm, [u8; 32]);

/// The key and the value that shows if a password is right.
fn derive(password: &str, salt: &[u8; 16], kdf: Kdf) -> Result<Key, Fail> {
    let key = stretch(password, salt, kdf)?;
    let check = *blake3::keyed_hash(&key, b"cqimg key check v1").as_bytes();
    let cipher = Aes256Gcm::new_from_slice(&*key).map_err(|_| Fail::new("io", "Conqueror couldn't make the key."))?;
    Ok(Key(cipher, check))
}

/// The key of a password: Argon2id. The backups use it too.
pub(crate) fn stretch(password: &str, salt: &[u8; 16], kdf: Kdf) -> Result<Zeroizing<[u8; 32]>, Fail> {
    // the upper limits of the protocol, so a file cannot ask for hours of work
    if !(8..=1 << 20).contains(&kdf.memory) || !(1..=20).contains(&kdf.passes) || !(1..=8).contains(&kdf.lanes) {
        return Err(damaged("the values for the key are not possible"));
    }
    let failed = |_| Fail::new("io", "Conqueror couldn't make the key.");
    let params = argon2::Params::new(kdf.memory, kdf.passes, kdf.lanes, Some(32)).map_err(failed)?;
    let mut key = Zeroizing::new([0u8; 32]);
    argon2::Argon2::new(argon2::Algorithm::Argon2id, argon2::Version::V0x13, params)
        .hash_password_into(password.as_bytes(), salt, &mut *key)
        .map_err(failed)?;
    Ok(key)
}

fn nonce(kind: &[u8; 4], number: u64) -> [u8; 12] {
    let mut n = [0; 12];
    put(&mut n, 0, kind);
    put(&mut n, 4, &number.to_le_bytes());
    n
}

fn seal(key: &Key, kind: &[u8; 4], number: u64, aad: &[u8], data: &[u8]) -> Result<Vec<u8>, Fail> {
    key.0.encrypt(&nonce(kind, number).into(), Payload { msg: data, aad }).map_err(|_| Fail::new("io", "Conqueror couldn't encrypt the data."))
}
fn unseal(key: &Key, kind: &[u8; 4], number: u64, aad: &[u8], data: &[u8]) -> io::Result<Vec<u8>> {
    key.0.decrypt(&nonce(kind, number).into(), Payload { msg: data, aad }).map_err(|_| bad("the encrypted data doesn't match"))
}

fn block_aad(uuid: &[u8; 16], number: u64) -> [u8; 24] {
    let mut a = [0; 24];
    put(&mut a, 0, uuid);
    put(&mut a, 16, &number.to_le_bytes());
    a
}

/// One block, ready for the file.
pub struct Packed {
    pub kind: u8,
    flag: u8,
    stored: Vec<u8>,
    hash: [u8; 32],
}

/// Turns blocks into the bytes of the file. More than one thread uses it.
pub struct Codec {
    key: Option<Key>,
    level: i32,
    uuid: [u8; 16],
}

impl Codec {
    /// `data` is one block of the source. None: a block without data, of the kind `kind`.
    pub fn pack(&self, number: u64, kind: u8, data: Option<&[u8]>, hash: [u8; 32]) -> Result<Packed, Fail> {
        let Some(data) = data.filter(|_| kind == DATA) else { return Ok(Packed { kind, flag: 0, stored: Vec::new(), hash }) };
        if self.level > 0 {
            let z = zstd::bulk::compress(data, self.level).map_err(Fail::from)?;
            if z.len() < data.len() {
                return self.wrap(number, 1, z, hash);
            }
        }
        self.wrap(number, 0, data.to_vec(), hash)
    }

    /// `bytes` is the block as the file keeps it before the encryption. `flag` 1: compressed.
    fn wrap(&self, number: u64, flag: u8, bytes: Vec<u8>, hash: [u8; 32]) -> Result<Packed, Fail> {
        let stored = match &self.key {
            Some(key) => seal(key, b"blk\0", number, &block_aad(&self.uuid, number), &bytes)?,
            None => bytes,
        };
        Ok(Packed { kind: DATA, flag, stored, hash })
    }

    /// The block `number` of `image` for a new image: checked with its hash, and not compressed again.
    pub fn repack(&self, image: &CqImage, number: u64) -> Result<Packed, Fail> {
        let e = image.entry(number)?;
        if e.kind != DATA {
            return Ok(Packed { kind: e.kind, flag: 0, stored: Vec::new(), hash: e.hash });
        }
        let (bytes, _) = image.unpack(number, &e)?;
        self.wrap(number, e.flag, bytes, e.hash)
    }
}

/// The stream of the image, cut into files of `part` bytes.
struct Stream {
    path: PathBuf,
    part: u64,
    at: u64,
    file: Option<File>,
    parts: u32,
}

/// The name of the part `n`, from 1.
pub fn part_path(path: &Path, n: u32) -> PathBuf {
    if n <= 1 {
        return path.to_path_buf();
    }
    let mut s = path.as_os_str().to_owned();
    s.push(format!(".{n:03}"));
    PathBuf::from(s)
}

impl Stream {
    fn push(&mut self, out: &mut Outputs, mut data: &[u8]) -> Result<(), Fail> {
        while !data.is_empty() {
            let inside = self.at.checked_rem(self.part).unwrap_or(self.at);
            let index = self.at.checked_div(self.part).unwrap_or(0);
            if index >= u64::from(self.parts) {
                if self.parts >= MOST_PARTS {
                    return Err(Fail::new("too_large", "The image needs too many parts."));
                }
                if let Some(f) = self.file.take() {
                    f.sync_all()?;
                }
                self.parts += 1;
                self.file = Some(out.create(&part_path(&self.path, self.parts))?);
            }
            let room = if self.part == 0 { u64::MAX } else { self.part - inside };
            let n = room.min(data.len() as u64) as usize;
            let f = self.file.as_ref().ok_or_else(|| Fail::new("io", "The image has no open file."))?;
            write_at(f, inside, &data[..n])?;
            self.at += n as u64;
            data = &data[n..];
        }
        Ok(())
    }
}

pub struct Options<'a> {
    pub size: u64,
    pub sector: u32,
    pub level: i32,
    pub part_size: u64,
    pub password: Option<&'a str>,
    pub meta: &'a Value,
    pub origin: Origin,
}

/// The image that has the blocks that did not change.
#[derive(Debug, Clone)]
pub struct Parent {
    pub uuid: Uuid,
    pub digest: Digest,
    /// Its file name, for a message and as the first place to look.
    pub name: String,
}

/// Where an image comes from.
#[derive(Debug, Clone, Default)]
pub struct Origin {
    pub parent: Option<Parent>,
    /// The chain that goes on. None: a new one.
    pub chain: Option<Uuid>,
    /// Zeros: the source has no serial number.
    pub source: Uuid,
    /// A joined image keeps the time of its last image. None: now.
    pub time: Option<i64>,
    /// The images that this one can replace as a parent.
    pub stands: Vec<(Uuid, Digest)>,
}

pub struct CqWriter {
    stream: Stream,
    header: Vec<u8>,
    index: Vec<Entry>,
    codec: Arc<Codec>,
    meta: Vec<u8>,
}

impl CqWriter {
    pub fn new(out: &mut Outputs, path: &Path, o: &Options) -> Result<CqWriter, Fail> {
        let count = o.size.div_ceil(u64::from(BLOCK));
        if count > MOST_BLOCKS {
            return Err(Fail::unsupported("A Conqueror image can hold at most 16 TB."));
        }
        let mut ids = [0u8; 48];
        random(&mut ids)?;
        let uuid: [u8; 16] = ids[..16].try_into().unwrap_or_default();
        let salt: [u8; 16] = ids[32..].try_into().unwrap_or_default();
        let key = o.password.map(|p| derive(p, &salt, KDF)).transpose()?;
        let mut h = vec![0; HEADER];
        put(&mut h, 0, MAGIC);
        let g = &o.origin;
        put(&mut h, 8, &(1 + u32::from(g.parent.is_some())).to_le_bytes());
        put(&mut h, 12, &((ENCRYPTED * u32::from(key.is_some())) | (INCREMENTAL * u32::from(g.parent.is_some()))).to_le_bytes());
        put(&mut h, 16, &BLOCK.to_le_bytes());
        put(&mut h, 20, &o.sector.to_le_bytes());
        put(&mut h, 24, &o.size.to_le_bytes());
        put(&mut h, 32, &uuid);
        put(&mut h, 64, g.chain.as_ref().map_or(&ids[16..32], |c| c));
        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_millis() as i64);
        put(&mut h, 80, &g.time.unwrap_or(now).to_le_bytes());
        if let Some(p) = &g.parent {
            if p.name.len() > MOST_NAME {
                return Err(Fail::protocol("The name of the earlier image is too long."));
            }
            put(&mut h, 48, &p.uuid);
            put(&mut h, AT_DIGEST, &p.digest);
            put(&mut h, AT_NAME, &(p.name.len() as u16).to_le_bytes());
            put(&mut h, AT_NAME + 2, p.name.as_bytes());
        }
        if g.stands.len() > MOST_STANDS {
            return Err(Fail::unsupported("This image was joined too many times. Make a new full image."));
        }
        put(&mut h, AT_STANDS, &(g.stands.len() as u16).to_le_bytes());
        for (i, (uuid, digest)) in g.stands.iter().enumerate() {
            put(&mut h, AT_STANDS + 2 + i * 48, uuid);
            put(&mut h, AT_STANDS + 18 + i * 48, digest);
        }
        put(&mut h, AT_SOURCE, &g.source);
        if let Some(key) = &key {
            put(&mut h, 88, &salt);
            put(&mut h, 104, &KDF.memory.to_le_bytes());
            put(&mut h, 108, &KDF.passes.to_le_bytes());
            put(&mut h, 112, &KDF.lanes.to_le_bytes());
            put(&mut h, 116, &key.1);
        }
        let crc = crc32(&h[..HEADER - 4]);
        put(&mut h, HEADER - 4, &crc.to_le_bytes());
        let mut meta = zstd::bulk::compress(&serde_json::to_vec(o.meta).unwrap_or_default(), 3).map_err(Fail::from)?;
        if let Some(key) = &key {
            meta = seal(key, b"met\0", 0, &uuid, &meta)?;
        }
        // a part of an older image would count as a part of this one
        Outputs::free(&part_path(path, 2))?;
        let mut stream = Stream { path: path.to_path_buf(), part: o.part_size, at: 0, file: None, parts: 0 };
        stream.push(out, &h)?;
        let codec = Arc::new(Codec { key, level: o.level, uuid });
        Ok(CqWriter { stream, header: h, index: Vec::with_capacity(count as usize), codec, meta })
    }

    pub fn uuid(&self) -> Uuid {
        self.codec.uuid
    }
    /// The bytes of the source that are in the parent.
    pub fn same(&self) -> u64 {
        let size = u64le(&self.header, 24);
        let block = u64::from(BLOCK);
        self.index.iter().zip(0u64..).filter(|(e, _)| e.kind == PARENT).map(|(_, i)| (size - i * block).min(block)).sum()
    }

    pub fn codec(&self) -> Arc<Codec> {
        self.codec.clone()
    }

    /// The blocks come in rising order.
    pub fn block(&mut self, out: &mut Outputs, p: Packed) -> Result<(), Fail> {
        let mut e = Entry { kind: p.kind, flag: p.flag, hash: p.hash, ..Default::default() };
        if p.kind == DATA {
            (e.len, e.offset) = (p.stored.len() as u32, self.stream.at);
            self.stream.push(out, &p.stored)?;
        }
        self.index.push(e);
        Ok(())
    }

    /// Writes the index, the facts and the trailer. The number of files.
    pub fn finish(mut self, out: &mut Outputs) -> Result<u32, Fail> {
        let mut plain = Vec::with_capacity(self.index.len() * ENTRY);
        for e in &self.index {
            plain.extend_from_slice(&[e.kind, e.flag]);
            plain.extend_from_slice(&e.len.to_le_bytes());
            plain.extend_from_slice(&e.offset.to_le_bytes());
            plain.extend_from_slice(&e.hash);
        }
        let mut index = zstd::bulk::compress(&plain, 3).map_err(Fail::from)?;
        if let Some(key) = &self.codec.key {
            index = seal(key, b"idx\0", 0, &self.header, &index)?;
        }
        let index_at = self.stream.at;
        self.stream.push(out, &index)?;
        let meta_at = self.stream.at;
        let meta = std::mem::take(&mut self.meta);
        self.stream.push(out, &meta)?;
        let total = self.stream.at + TRAILER as u64;
        // the trailer is the end of the last file
        let part = self.stream.part;
        let parts = if part == 0 { 1 } else { total.div_ceil(part) as u32 };
        let mut t = vec![0; TRAILER];
        put(&mut t, 0, END);
        for (at, v) in [(8, index_at), (16, index.len() as u64), (24, meta_at), (32, meta.len() as u64), (104, total)] {
            put(&mut t, at, &v.to_le_bytes());
        }
        put(&mut t, 40, blake3::hash(&index).as_bytes());
        put(&mut t, 72, blake3::hash(&meta).as_bytes());
        put(&mut t, 112, &parts.to_le_bytes());
        let crc = crc32(&t[..TRAILER - 4]);
        put(&mut t, TRAILER - 4, &crc.to_le_bytes());
        self.stream.push(out, &t)?;
        if let Some(f) = self.stream.file.take() {
            f.sync_all()?;
        }
        Outputs::free(&part_path(&self.stream.path, self.stream.parts + 1))?;
        Ok(self.stream.parts)
    }
}

/// The places of the values in the header that came after the first version of Conqueror. A header without them has zeros.
const AT_DIGEST: usize = 148;
const AT_NAME: usize = 180;
const AT_STANDS: usize = AT_NAME + 2 + MOST_NAME;
pub const AT_SOURCE: usize = AT_STANDS + 2 + MOST_STANDS * 48;

/// The header of an image. It needs no password.
pub struct Start {
    pub encrypted: bool,
    pub block: u32,
    pub sector: u32,
    pub size: u64,
    pub uuid: Uuid,
    pub parent: Option<Parent>,
    pub chain: Uuid,
    pub time: i64,
    pub stands: Vec<(Uuid, Digest)>,
    pub source: Uuid,
    raw: Vec<u8>,
}

impl Start {
    pub fn read(src: &Src) -> Result<Start, Fail> {
        if src.size() < HEADER as u64 {
            return Err(damaged("it isn't complete, or a part is missing"));
        }
        let h = src.vec(0, HEADER)?;
        if !h.starts_with(MAGIC) || crc32(&h[..HEADER - 4]) != u32le(&h, HEADER - 4) {
            return Err(damaged("the header is wrong"));
        }
        let version = u32le(&h, 8);
        if !(1..=2).contains(&version) {
            return Err(Fail::unsupported("A newer version of Conqueror made this image."));
        }
        let (flags, block, sector, size) = (u32le(&h, 12), u32le(&h, 16), u32le(&h, 20), u64le(&h, 24));
        if !block.is_power_of_two() || !(4096..=16 << 20).contains(&block) || ![512, 1024, 2048, 4096].contains(&sector) || flags & !(ENCRYPTED | INCREMENTAL) != 0 {
            return Err(damaged("the header has wrong values"));
        }
        let count = size.div_ceil(u64::from(block));
        if count > MOST_BLOCKS || size > count * u64::from(block) {
            return Err(damaged("the size of the source is not possible"));
        }
        let sixteen = |at: usize| -> Uuid { h[at..at + 16].try_into().unwrap_or_default() };
        let digest = |at: usize| -> Digest { h[at..at + 32].try_into().unwrap_or_default() };
        let incremental = flags & INCREMENTAL != 0;
        let (uuid, parent) = (sixteen(32), sixteen(48));
        if incremental != (version == 2) || incremental != (parent != [0; 16]) || parent == uuid && incremental {
            return Err(damaged("the header has wrong values"));
        }
        let (name, stands) = (usize::from(u16le(&h, AT_NAME)), usize::from(u16le(&h, AT_STANDS)));
        if name > MOST_NAME || stands > MOST_STANDS {
            return Err(damaged("the header has wrong values"));
        }
        let name = String::from_utf8_lossy(&h[AT_NAME + 2..AT_NAME + 2 + name]).into_owned();
        Ok(Start {
            encrypted: flags & ENCRYPTED != 0,
            block,
            sector,
            size,
            uuid,
            parent: incremental.then(|| Parent { uuid: parent, digest: digest(AT_DIGEST), name }),
            chain: sixteen(64),
            time: u64le(&h, 80) as i64,
            stands: (0..stands).map(|i| (sixteen(AT_STANDS + 2 + i * 48), digest(AT_STANDS + 18 + i * 48))).collect(),
            source: sixteen(AT_SOURCE),
            raw: h,
        })
    }

    fn blocks(&self) -> u64 {
        self.size.div_ceil(u64::from(self.block))
    }
}

/// The header and the trailer of an image that has all its parts. It needs no password.
pub struct Head {
    pub start: Start,
    pub digest: Digest,
    pub file_size: u64,
    pub parts: u32,
    trailer: Vec<u8>,
}

impl std::ops::Deref for Head {
    type Target = Start;
    fn deref(&self) -> &Start {
        &self.start
    }
}

impl Head {
    pub fn read(src: &Src) -> Result<Head, Fail> {
        let incomplete = || damaged("it isn't complete, or a part is missing");
        if src.size() < (HEADER + TRAILER) as u64 {
            return Err(incomplete());
        }
        let start = Start::read(src)?;
        let t = src.vec(src.size() - TRAILER as u64, TRAILER)?;
        if !t.starts_with(END) || crc32(&t[..TRAILER - 4]) != u32le(&t, TRAILER - 4) || u64le(&t, 104) != src.size() || u32le(&t, 112) != src.parts() {
            return Err(incomplete());
        }
        let mut digest = blake3::Hasher::new();
        digest.update(&start.raw).update(&t[40..104]);
        Ok(Head { digest: *digest.finalize().as_bytes(), file_size: src.size(), parts: src.parts(), start, trailer: t })
    }

    /// True when a child that names `parent` can use this image.
    pub fn is(&self, parent: &Parent) -> bool {
        (self.uuid, self.digest) == (parent.uuid, parent.digest) || self.stands_for(parent)
    }
    pub fn stands_for(&self, parent: &Parent) -> bool {
        self.stands.contains(&(parent.uuid, parent.digest))
    }
}

/// One file of a chain.
struct Layer {
    path: PathBuf,
    src: Src,
    head: Head,
    key: Option<Key>,
}

impl Layer {
    /// The file with its header and its trailer. `unlock` makes the key.
    fn open(paths: &[PathBuf], direct: bool) -> Result<Layer, Fail> {
        let src = Src::open_all(paths, direct)?;
        let head = Head::read(&src)?;
        Ok(Layer { path: paths.first().cloned().unwrap_or_default(), src, head, key: None })
    }

    fn unlock(&mut self, password: Option<&str>) -> Result<(), Fail> {
        let h = &self.head.raw;
        if self.head.encrypted {
            let password = password.ok_or_else(|| Fail::new("password", "This image needs a password."))?;
            let kdf = Kdf { memory: u32le(h, 104), passes: u32le(h, 108), lanes: u32le(h, 112) };
            let key = derive(password, &h[88..104].try_into().unwrap_or_default(), kdf)?;
            if key.1[..] != h[116..148] {
                return Err(Fail::new("password", "The password is wrong."));
            }
            self.key = Some(key);
        }
        Ok(())
    }

    /// The stored bytes of the index or of the facts, with the check of their hash.
    fn section(&self, at: usize, hash_at: usize, most: u64) -> Result<Vec<u8>, Fail> {
        let t = &self.head.trailer;
        let (offset, len) = (u64le(t, at), u64le(t, at + 8));
        if len > most || offset < HEADER as u64 || offset.checked_add(len).is_none_or(|e| e > self.src.size() - TRAILER as u64) {
            return Err(damaged("a section is outside the file"));
        }
        let data = self.src.vec(offset, len as usize)?;
        if blake3::hash(&data).as_bytes()[..] != t[hash_at..hash_at + 32] {
            return Err(damaged("the index or the facts don't match their hash"));
        }
        Ok(data)
    }

    fn index(&self) -> Result<Vec<Entry>, Fail> {
        let count = self.head.blocks();
        let want = count * ENTRY as u64;
        let mut stored = self.section(8, 40, want + want / 128 + 4096)?;
        if let Some(key) = &self.key {
            stored = unseal(key, b"idx\0", 0, &self.head.raw, &stored)?;
        }
        let plain = unzstd(&stored, want)?;
        if plain.len() as u64 != want {
            return Err(damaged("the index has a wrong size"));
        }
        let mut index = Vec::with_capacity(count as usize);
        for e in plain.as_chunks::<ENTRY>().0 {
            let e = Entry { kind: e[0], flag: e[1], layer: 0, len: u32le(e, 2), offset: u64le(e, 6), hash: e[14..46].try_into().unwrap_or_default() };
            let fits = e.len <= self.head.block + 16 && e.offset >= HEADER as u64 && e.offset.checked_add(u64::from(e.len)).is_some_and(|end| end <= self.src.size());
            if e.kind > UNREAD || e.flag > 1 || (e.kind == DATA && !fits) || (e.kind == PARENT && self.head.parent.is_none()) {
                return Err(damaged("an entry of the index is wrong"));
            }
            index.push(e);
        }
        Ok(index)
    }

    fn meta(&self) -> Result<Value, Fail> {
        let mut meta = self.section(24, 72, MOST_META)?;
        if let Some(key) = &self.key {
            meta = unseal(key, b"met\0", 0, &self.head.uuid, &meta)?;
        }
        serde_json::from_slice(&unzstd(&meta, MOST_META)?).map_err(|_| damaged("the facts are not JSON"))
    }

    fn name(&self) -> String {
        self.path.file_name().unwrap_or_default().to_string_lossy().into_owned()
    }
}

/// The last blocks that were read, so small reads do not unpack them again.
type Cache = Mutex<Vec<(u64, Arc<Vec<u8>>)>>;

/// An image with all images that it needs.
pub struct CqImage {
    /// The image itself, then its parent, and so on to the full image.
    layers: Vec<Layer>,
    block: u64,
    sector: u32,
    size: u64,
    /// A block of a parent has the kind `DATA` and the number of its layer. `PARENT` stays only when the parents are not open.
    index: Vec<Entry>,
    meta: Value,
    cache: Cache,
}

/// The files of an image: the name and all parts that follow it.
pub fn files(path: &Path) -> Vec<PathBuf> {
    let mut list = vec![path.to_path_buf()];
    for n in 2..=MOST_PARTS {
        let p = part_path(path, n);
        if !p.is_file() {
            break;
        }
        list.push(p);
    }
    list
}

/// Unpacks zstd data with a limit. The memory grows with the real output only.
fn unzstd(data: &[u8], most: u64) -> io::Result<Vec<u8>> {
    let mut out = Vec::new();
    let d = zstd::stream::read::Decoder::new(data).map_err(|_| bad("the compressed data is wrong"))?;
    d.take(most + 1).read_to_end(&mut out).map_err(|_| bad("the compressed data is wrong"))?;
    if out.len() as u64 > most {
        return Err(bad("the compressed data is too large"));
    }
    Ok(out)
}

impl CqImage {
    /// Opens an image, and its parents in the same folder.
    pub fn open(path: &Path, password: Option<&str>, direct: bool) -> Result<CqImage, Fail> {
        CqImage::open_chain(path, password, direct, false).or_else(|e| match e.code {
            // an old parent can be there without its own parents: a joined image can stand for it
            "parent_gone" | "parent_changed" => CqImage::open_chain(path, password, direct, true).map_err(|_| e),
            _ => Err(e),
        })
    }

    fn open_chain(path: &Path, password: Option<&str>, direct: bool, joined: bool) -> Result<CqImage, Fail> {
        // the parents of a link are in the folder of its target
        let real = if path.is_symlink() { std::fs::canonicalize(path)? } else { path.to_path_buf() };
        let folder = real.parent().filter(|p| !p.as_os_str().is_empty()).unwrap_or(Path::new("."));
        let mut find = super::chain::Finder::new(folder, joined);
        let mut first = Layer::open(&files(&real), direct)?;
        first.unlock(password)?;
        let of_parent = |l: &Path, e: Fail| Fail::new(e.code, format!("The earlier image \"{}\": {}", l.file_name().unwrap_or_default().to_string_lossy(), e.text));
        let mut earlier: Vec<Layer> = Vec::new();
        while let Some(parent) = earlier.last().unwrap_or(&first).head.parent.clone() {
            if earlier.len() + 1 >= super::chain::MOST_CHAIN {
                return Err(damaged(format!("it needs more than {} images", super::chain::MOST_CHAIN)));
            }
            let path = find.parent(&parent)?;
            let layer = Layer::open(&files(&path), direct).map_err(|e| of_parent(&path, e))?;
            // the header can't lead back to an image of the chain
            if !layer.head.is(&parent) || earlier.iter().chain([&first]).any(|l| l.head.uuid == layer.head.uuid) {
                return Err(super::chain::changed(&layer.name()));
            }
            earlier.push(layer);
        }
        // a key takes a tenth of a second and 64 MiB, so a few threads share the work
        let next = Mutex::new(earlier.iter_mut());
        std::thread::scope(|s| {
            let work: Vec<_> = (0..super::make::threads().min(4))
                .map(|_| {
                    s.spawn(|| loop {
                        let Some(l) = next.lock().unwrap_or_else(|p| p.into_inner()).next() else { return Ok(()) };
                        l.unlock(password).map_err(|e| of_parent(&l.path, e))?;
                    })
                })
                .collect();
            work.into_iter().try_for_each(|w| w.join().unwrap_or_else(|_| Err(Fail::new("engine", "Conqueror couldn't make the key."))))
        })?;
        let mut image = CqImage::from_layer(first)?;
        for layer in earlier {
            let path = layer.path.clone();
            image.below(layer).map_err(|e| of_parent(&path, e))?;
        }
        if image.index.iter().any(|e| e.kind == PARENT) {
            return Err(damaged("a block has no data in the chain"));
        }
        Ok(image)
    }

    /// The files of one image in their order. Its parents stay closed, so a block of a parent can't be read.
    pub fn open_paths(paths: &[PathBuf], password: Option<&str>, direct: bool) -> Result<CqImage, Fail> {
        let mut layer = Layer::open(paths, direct)?;
        layer.unlock(password)?;
        CqImage::from_layer(layer)
    }

    fn from_layer(layer: Layer) -> Result<CqImage, Fail> {
        let (index, meta) = (layer.index()?, layer.meta()?);
        let (block, sector, size) = (u64::from(layer.head.block), layer.head.sector, layer.head.size);
        Ok(CqImage { layers: vec![layer], block, sector, size, index, meta, cache: Cache::default() })
    }

    /// Adds the parent of the last layer: the blocks that are in it get their place.
    fn below(&mut self, layer: Layer) -> Result<(), Fail> {
        if (u64::from(layer.head.block), layer.head.sector, layer.head.size) != (self.block, self.sector, self.size) {
            return Err(damaged("it has another size than the image after it"));
        }
        let n = self.layers.len() as u8;
        for (e, p) in self.index.iter_mut().zip(layer.index()?).filter(|(e, _)| e.kind == PARENT) {
            if e.hash != p.hash || !matches!(p.kind, DATA | PARENT) {
                return Err(damaged("a block is not the one that the image after it needs"));
            }
            if p.kind == DATA {
                *e = Entry { layer: n, ..p };
            }
        }
        self.layers.push(layer);
        Ok(())
    }

    pub fn blocks(&self) -> u64 {
        self.index.len() as u64
    }
    pub fn block_len(&self, i: u64) -> usize {
        (self.size - i * self.block).min(self.block) as usize
    }
    fn entry(&self, i: u64) -> io::Result<Entry> {
        usize::try_from(i).ok().and_then(|i| self.index.get(i)).copied().ok_or_else(|| io::ErrorKind::UnexpectedEof.into())
    }
    pub fn kind_of(&self, i: u64) -> u8 {
        self.entry(i).map_or(UNUSED, |e| e.kind)
    }
    /// The number of the image that has the bytes of a block: 0 is this one.
    pub fn layer_of(&self, i: u64) -> usize {
        self.entry(i).map_or(0, |e| usize::from(e.layer))
    }
    /// The bytes that a block needs in its file.
    pub fn stored(&self, i: u64) -> u64 {
        self.entry(i).ok().filter(|e| e.kind == DATA).map_or(0, |e| u64::from(e.len))
    }

    /// The images of the chain: this one, its parent and so on. (its first file, its header)
    pub fn chain(&self) -> impl ExactSizeIterator<Item = (&Path, &Head)> + Clone {
        self.layers.iter().map(|l| (l.path.as_path(), &l.head))
    }
    pub fn head(&self) -> &Head {
        &self.layers[0].head
    }

    /// The name of the file that has a block.
    pub fn file_of(&self, i: u64) -> String {
        self.layers.get(self.layer_of(i)).map_or_else(String::new, Layer::name)
    }

    /// The bytes of a block as its file keeps them before the encryption, and the plain block, with the check of its hash.
    fn unpack(&self, i: u64, e: &Entry) -> io::Result<(Vec<u8>, Option<Vec<u8>>)> {
        let layer = self.layers.get(usize::from(e.layer)).ok_or(io::ErrorKind::UnexpectedEof)?;
        let wrong = || {
            let place = if e.layer > 0 { format!(" in the earlier image \"{}\"", layer.name()) } else { String::new() };
            bad(format!("block {i}{place} doesn't match its hash"))
        };
        let len = self.block_len(i);
        let mut data = layer.src.vec(e.offset, e.len as usize)?;
        if let Some(key) = &layer.key {
            data = unseal(key, b"blk\0", i, &block_aad(&layer.head.uuid, i), &data).map_err(|_| wrong())?;
        }
        let plain = if e.flag == 1 { Some(zstd::bulk::decompress(&data, len).map_err(|_| wrong())?) } else { None };
        let p = plain.as_deref().unwrap_or(&data);
        if p.len() != len || *blake3::hash(p).as_bytes() != e.hash {
            return Err(wrong());
        }
        Ok((data, plain))
    }

    /// The block `i`, with the check of its hash.
    pub fn load(&self, i: u64) -> io::Result<Vec<u8>> {
        let e = self.entry(i)?;
        match e.kind {
            UNUSED | ZEROS => Ok(vec![0; self.block_len(i)]),
            PARENT => Err(bad(format!("block {i} is in an earlier image, which isn't open"))),
            UNREAD => Err(bad(format!("block {i} couldn't be read from the disk when the image was made"))),
            _ => self.unpack(i, &e).map(|(data, plain)| plain.unwrap_or(data)),
        }
    }

    /// The hash that the index keeps for a block.
    pub fn hash_of(&self, i: u64) -> [u8; 32] {
        self.entry(i).map_or([0; 32], |e| e.hash)
    }

    /// The hash of a block of 1 MiB when the image can give its bytes. Two images with the same proof have the same bytes there.
    pub fn proof(&self, i: u64) -> Option<[u8; 32]> {
        self.entry(i).ok().filter(|e| self.block == u64::from(BLOCK) && matches!(e.kind, UNUSED | ZEROS | DATA)).map(|e| e.hash)
    }

    fn cached(&self, i: u64) -> io::Result<Arc<Vec<u8>>> {
        let found = self.cache.lock().map_err(|_| io::Error::other("lock"))?.iter().find(|c| c.0 == i).map(|c| c.1.clone());
        if let Some(d) = found {
            return Ok(d);
        }
        let data = Arc::new(self.load(i)?);
        let mut c = self.cache.lock().map_err(|_| io::Error::other("lock"))?;
        if c.len() >= 8 {
            c.remove(0);
        }
        c.push((i, data.clone()));
        Ok(data)
    }
}

impl Dev for CqImage {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        within(offset, buf.len(), self.size)?;
        for (i, inside, out) in pieces(offset, buf, self.block) {
            if matches!(self.kind_of(i), UNUSED | ZEROS) {
                out.fill(0);
                continue;
            }
            let data = self.cached(i)?;
            let from = inside as usize;
            out.copy_from_slice(data.get(from..from + out.len()).ok_or(io::ErrorKind::UnexpectedEof)?);
        }
        Ok(())
    }
}

impl Image for CqImage {
    fn info(&self) -> Info {
        let head = self.head();
        Info {
            format: "cqimg",
            kind: if head.parent.is_none() { "full" } else { "incremental" },
            file_size: head.file_size,
            parts: head.parts,
            block: self.block as u32,
            encrypted: head.encrypted,
            time: Some(head.time),
            meta: self.meta.clone(),
            uuid: Some(hex(&head.uuid)),
            parent: head.parent.as_ref().map(|p| hex(&p.uuid)),
        }
    }
    fn hole(&self, offset: u64, length: u64) -> Option<Hole> {
        let (from, to) = (offset / self.block, offset.saturating_add(length).div_ceil(self.block));
        let mut kinds = (from..to).map(|i| self.kind_of(i));
        let first = kinds.next()?;
        if !matches!(first, UNUSED | ZEROS) || !kinds.all(|k| matches!(k, UNUSED | ZEROS)) {
            return None;
        }
        Some(if (from..to).all(|i| self.kind_of(i) == UNUSED) { Hole::Unused } else { Hole::Zero })
    }
    fn chained(&self) -> Option<&CqImage> {
        Some(self)
    }
}

/// A block of zeros has its own kind.
pub fn kind_of_data(data: &[u8]) -> u8 {
    if is_zero(data) { ZEROS } else { DATA }
}
