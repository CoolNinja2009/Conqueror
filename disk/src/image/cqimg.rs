//! Conqueror's own image, version 1: a header, blocks with a hash each, an index, facts about the source and a trailer.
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
use crate::fs::{u32le, u64le};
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

const ENCRYPTED: u32 = 1;
const INCREMENTAL: u32 = 2;

pub const UNUSED: u8 = 0;
pub const ZEROS: u8 = 1;
pub const DATA: u8 = 2;
pub const PARENT: u8 = 3;
pub const UNREAD: u8 = 4;

#[derive(Clone, Copy, Default)]
struct Entry {
    kind: u8,
    flag: u8,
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
        let mut flag = 0;
        let mut stored = Vec::new();
        if self.level > 0 {
            let z = zstd::bulk::compress(data, self.level).map_err(Fail::from)?;
            if z.len() < data.len() {
                (flag, stored) = (1, z);
            }
        }
        if let Some(key) = &self.key {
            let plain = if flag == 1 { stored.as_slice() } else { data };
            stored = seal(key, b"blk\0", number, &block_aad(&self.uuid, number), plain)?;
        } else if flag == 0 {
            stored = data.to_vec();
        }
        Ok(Packed { kind, flag, stored, hash })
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
        put(&mut h, 8, &1u32.to_le_bytes());
        put(&mut h, 12, &u32::from(key.is_some()).to_le_bytes());
        put(&mut h, 16, &BLOCK.to_le_bytes());
        put(&mut h, 20, &o.sector.to_le_bytes());
        put(&mut h, 24, &o.size.to_le_bytes());
        put(&mut h, 32, &uuid);
        put(&mut h, 64, &ids[16..32]);
        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_millis() as i64);
        put(&mut h, 80, &now.to_le_bytes());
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
        let mut stream = Stream { path: path.to_path_buf(), part: o.part_size, at: 0, file: None, parts: 0 };
        stream.push(out, &h)?;
        let codec = Arc::new(Codec { key, level: o.level, uuid });
        Ok(CqWriter { stream, header: h, index: Vec::with_capacity(count as usize), codec, meta })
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
        Ok(self.stream.parts)
    }
}

/// The last block that was read, so small reads do not unpack it again.
type Cache = Mutex<Vec<(u64, Arc<Vec<u8>>)>>;

pub struct CqImage {
    src: Src,
    block: u64,
    sector: u32,
    size: u64,
    uuid: [u8; 16],
    parent: [u8; 16],
    time: i64,
    key: Option<Key>,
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
    pub fn open(path: &Path, password: Option<&str>, direct: bool) -> Result<CqImage, Fail> {
        CqImage::open_paths(&files(path), password, direct)
    }

    /// The files of the image in their order.
    pub fn open_paths(paths: &[PathBuf], password: Option<&str>, direct: bool) -> Result<CqImage, Fail> {
        let src = Src::open_all(paths, direct)?;
        let incomplete = || damaged("it isn't complete, or a part is missing");
        if src.size() < (HEADER + TRAILER) as u64 {
            return Err(incomplete());
        }
        let h = src.vec(0, HEADER)?;
        if !h.starts_with(MAGIC) || crc32(&h[..HEADER - 4]) != u32le(&h, HEADER - 4) {
            return Err(damaged("the header is wrong"));
        }
        if u32le(&h, 8) != 1 {
            return Err(Fail::unsupported("A newer version of Conqueror made this image."));
        }
        let t = src.vec(src.size() - TRAILER as u64, TRAILER)?;
        if !t.starts_with(END) || crc32(&t[..TRAILER - 4]) != u32le(&t, TRAILER - 4) || u64le(&t, 104) != src.size() || u32le(&t, 112) != src.parts() {
            return Err(incomplete());
        }
        let (flags, block, sector, size) = (u32le(&h, 12), u32le(&h, 16), u32le(&h, 20), u64le(&h, 24));
        if !block.is_power_of_two() || !(4096..=16 << 20).contains(&block) || ![512, 1024, 2048, 4096].contains(&sector) || flags & !(ENCRYPTED | INCREMENTAL) != 0 {
            return Err(damaged("the header has wrong values"));
        }
        let count = size.div_ceil(u64::from(block));
        if count > MOST_BLOCKS || size > count * u64::from(block) {
            return Err(damaged("the size of the source is not possible"));
        }
        let sixteen = |at: usize| -> [u8; 16] { h[at..at + 16].try_into().unwrap_or_default() };
        let uuid = sixteen(32);
        let key = if flags & ENCRYPTED != 0 {
            let password = password.ok_or_else(|| Fail::new("password", "This image needs a password."))?;
            let kdf = Kdf { memory: u32le(&h, 104), passes: u32le(&h, 108), lanes: u32le(&h, 112) };
            let key = derive(password, &sixteen(88), kdf)?;
            if key.1[..] != h[116..148] {
                return Err(Fail::new("password", "The password is wrong."));
            }
            Some(key)
        } else {
            None
        };
        let section = |at: usize, hash_at: usize, most: u64| -> Result<Vec<u8>, Fail> {
            let (offset, len) = (u64le(&t, at), u64le(&t, at + 8));
            if len > most || offset < HEADER as u64 || offset.checked_add(len).is_none_or(|e| e > src.size() - TRAILER as u64) {
                return Err(damaged("a section is outside the file"));
            }
            let data = src.vec(offset, len as usize)?;
            if blake3::hash(&data).as_bytes()[..] != t[hash_at..hash_at + 32] {
                return Err(damaged("the index or the facts don't match their hash"));
            }
            Ok(data)
        };
        let want = count * ENTRY as u64;
        let mut stored = section(8, 40, want + want / 128 + 4096)?;
        if let Some(key) = &key {
            stored = unseal(key, b"idx\0", 0, &h, &stored)?;
        }
        let plain = unzstd(&stored, want)?;
        if plain.len() as u64 != want {
            return Err(damaged("the index has a wrong size"));
        }
        let mut index = Vec::with_capacity(count as usize);
        for e in plain.as_chunks::<ENTRY>().0 {
            let e = Entry { kind: e[0], flag: e[1], len: u32le(e, 2), offset: u64le(e, 6), hash: e[14..46].try_into().unwrap_or_default() };
            let fits = e.len <= block + 16 && e.offset >= HEADER as u64 && e.offset.checked_add(u64::from(e.len)).is_some_and(|end| end <= src.size());
            if e.kind > UNREAD || e.flag > 1 || (e.kind == DATA && !fits) {
                return Err(damaged("an entry of the index is wrong"));
            }
            index.push(e);
        }
        let mut meta = section(24, 72, MOST_META)?;
        if let Some(key) = &key {
            meta = unseal(key, b"met\0", 0, &uuid, &meta)?;
        }
        let meta = serde_json::from_slice(&unzstd(&meta, MOST_META)?).map_err(|_| damaged("the facts are not JSON"))?;
        let time = u64le(&h, 80) as i64;
        let parent = sixteen(48);
        Ok(CqImage { src, block: u64::from(block), sector, size, uuid, parent, time, key, index, meta, cache: Cache::default() })
    }

    pub fn blocks(&self) -> u64 {
        self.index.len() as u64
    }
    pub fn block_len(&self, i: u64) -> usize {
        (self.size - i * self.block).min(self.block) as usize
    }
    pub fn kind_of(&self, i: u64) -> u8 {
        usize::try_from(i).ok().and_then(|i| self.index.get(i)).map_or(UNUSED, |e| e.kind)
    }

    /// The block `i`, with the check of its hash.
    pub fn load(&self, i: u64) -> io::Result<Vec<u8>> {
        let e = usize::try_from(i).ok().and_then(|i| self.index.get(i)).copied().ok_or(io::ErrorKind::UnexpectedEof)?;
        let len = self.block_len(i);
        match e.kind {
            UNUSED | ZEROS => return Ok(vec![0; len]),
            PARENT => return Err(bad(format!("block {i} is in the parent image, which this version can't use"))),
            UNREAD => return Err(bad(format!("block {i} couldn't be read from the disk when the image was made"))),
            _ => {}
        }
        let wrong = || bad(format!("block {i} doesn't match its hash"));
        let mut data = self.src.vec(e.offset, e.len as usize)?;
        if let Some(key) = &self.key {
            data = unseal(key, b"blk\0", i, &block_aad(&self.uuid, i), &data).map_err(|_| wrong())?;
        }
        if e.flag == 1 {
            data = zstd::bulk::decompress(&data, len).map_err(|_| wrong())?;
        }
        if data.len() != len || *blake3::hash(&data).as_bytes() != e.hash {
            return Err(wrong());
        }
        Ok(data)
    }

    /// The hash that the index keeps for a block.
    pub fn hash_of(&self, i: u64) -> [u8; 32] {
        usize::try_from(i).ok().and_then(|i| self.index.get(i)).map_or([0; 32], |e| e.hash)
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
        Info {
            format: "cqimg",
            kind: if self.parent == [0; 16] { "full" } else { "incremental" },
            file_size: self.src.size(),
            parts: self.src.parts(),
            block: self.block as u32,
            encrypted: self.key.is_some(),
            time: Some(self.time),
            meta: self.meta.clone(),
            uuid: Some(hex(&self.uuid)),
            parent: (self.parent != [0; 16]).then(|| hex(&self.parent)),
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
}

/// A block of zeros has its own kind.
pub fn kind_of_data(data: &[u8]) -> u8 {
    if is_zero(data) { ZEROS } else { DATA }
}
