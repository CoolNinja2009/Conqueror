//! A builder of bcachefs images. It has its own checksums and its own packed keys, so it does not repeat an error of the reader.
use std::collections::BTreeMap;
use std::sync::Mutex;

use super::common::{Image, Patched, content, p16, p32, p64, put};
use conqueror_disk::dev::Dev;

const ID: [u8; 16] = [0x11, 0x92, 3, 4, 0x55, 6, 7, 0x88, 9, 10, 11, 12, 13, 14, 15, 16];
const OLD: [u8; 16] = [0xc6, 0x85, 0x73, 0xf6, 0x4e, 0x1a, 0x45, 0xca, 0x82, 0x65, 0xf5, 0x7f, 0x48, 0xba, 0x6d, 0x81];
const NEW: [u8; 16] = [0xc6, 0x85, 0x73, 0xf6, 0x66, 0xce, 0x90, 0xa9, 0xd9, 0x6a, 0x60, 0xcf, 0x80, 0x3d, 0xf7, 0xef];
const TOP: u32 = u32::MAX;
/// The snapshots of the main subvolume and of the snapshot, below `TOP`.
const MAIN: u32 = TOP - 1;
const SNAP: u32 = TOP - 2;
const BUCKET: usize = 1 << 16;
const SIZE: usize = 24 << 20;
const BASE: u64 = 1_600_000_000;

#[derive(Clone, Copy)]
pub struct Options {
    pub version: u16,
    pub sum: u8,
    pub block: usize,
    pub node: usize,
    /// Nodes pack their keys.
    pub packed: bool,
    pub subvolumes: bool,
    /// The volume had a crash: a part of the keys is only in the journal.
    pub crash: bool,
    /// The form of the inodes: 0 is the oldest one, with the old numbers.
    pub inode: u8,
    /// The names in the large folder.
    pub many: usize,
}
impl Default for Options {
    fn default() -> Options {
        Options { version: 1064, sum: 1, block: 4096, node: 1 << 15, packed: true, subvolumes: true, crash: false, inode: 3, many: 500 }
    }
}

fn crc32c(seed: u32, b: &[u8]) -> u32 {
    let mut c = seed;
    for x in b {
        c ^= u32::from(*x);
        for _ in 0..8 {
            c = if c & 1 == 1 { c >> 1 ^ 0x82F6_3B78 } else { c >> 1 };
        }
    }
    c
}
fn crc64(seed: u64, b: &[u8]) -> u64 {
    let mut c = seed;
    for x in b {
        c ^= u64::from(*x) << 56;
        for _ in 0..8 {
            c = if c >> 63 == 1 { c << 1 ^ 0x42F0_E1EB_A9EA_3693 } else { c << 1 };
        }
    }
    c
}
pub fn sum(kind: u8, b: &[u8]) -> u64 {
    match kind {
        1 => u64::from(!crc32c(u32::MAX, b)),
        2 => !crc64(u64::MAX, b),
        5 => u64::from(crc32c(0, b)),
        6 => crc64(0, b),
        7 => xxhash_rust::xxh64::xxh64(b, 0),
        _ => 0,
    }
}

type Pos = (u64, u64, u32);
#[derive(Clone)]
struct K {
    kind: u8,
    size: u32,
    value: Vec<u8>,
}
type Tree = BTreeMap<Pos, K>;

fn put_pos(b: &mut [u8], at: usize, p: Pos) {
    p32(b, at, p.2);
    p64(b, at + 4, p.1);
    p64(b, at + 12, p.0);
}
/// A key as the journal has it.
fn whole(p: Pos, k: &K) -> Vec<u8> {
    let mut b = vec![0; 40 + k.value.len().next_multiple_of(8)];
    b[0] = (b.len() / 8) as u8;
    b[1] = 1;
    b[2] = k.kind;
    p32(&mut b, 16, k.size);
    put_pos(&mut b, 20, p);
    put(&mut b, 40, &k.value);
    b
}
/// The bits and the first values for some keys, in the order inode, offset, snapshot, size.
fn format(keys: &[(Pos, K)]) -> [(u32, u64); 4] {
    let field = |f: &dyn Fn(&(Pos, K)) -> u64| {
        let (low, high) = (keys.iter().map(f).min().unwrap_or(0), keys.iter().map(f).max().unwrap_or(0));
        (64 - (high - low).leading_zeros(), low)
    };
    [field(&|k| k.0.0), field(&|k| k.0.1), field(&|k| u64::from(k.0.2)), field(&|k| u64::from(k.1.size))]
}
fn packed(p: Pos, k: &K, f: &[(u32, u64); 4]) -> Vec<u8> {
    let words = (24 + f.iter().map(|f| f.0).sum::<u32>()).div_ceil(64) as usize;
    let mut bits = Vec::new();
    for (v, (n, low)) in [p.0, p.1, u64::from(p.2), u64::from(k.size)].into_iter().zip(f) {
        bits.extend((0..*n).rev().map(|i| (v - low) >> i & 1));
    }
    // the first bit is the highest bit of the last word
    let mut key = vec![0u64; words];
    for (i, b) in bits.iter().enumerate() {
        key[words - 1 - i / 64] |= b << (63 - i % 64);
    }
    let mut b: Vec<u8> = key.iter().flat_map(|w| w.to_le_bytes()).collect();
    b.extend(&k.value);
    b.resize(b.len().next_multiple_of(8), 0);
    b[0] = (b.len() / 8) as u8;
    b[2] = k.kind;
    b
}

pub fn varint(v: u64) -> Vec<u8> {
    let n = (64 - v.leading_zeros()).div_ceil(7).max(1) as usize;
    if n > 8 {
        return [&[0xff][..], &v.to_le_bytes()].concat();
    }
    let word = u128::from(v) << n | ((1 << (n - 1)) - 1);
    word.to_le_bytes()[..n].to_vec()
}
fn old_number(v: u64) -> Vec<u8> {
    let used = 64 - v.leading_zeros() as usize;
    let (i, len) = [1, 2, 3, 4, 6, 8, 10, 13].into_iter().enumerate().find(|(i, len)| used < len * 8 - i).unwrap();
    (u128::from(v) | 1 << (len * 8 - 1 - i)).to_be_bytes()[16 - len..].to_vec()
}

/// A simple encoder of LZ4: it looks for 4 equal bytes at the last place of the same 4 bytes.
pub fn lz4(b: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut seen: BTreeMap<[u8; 4], usize> = BTreeMap::new();
    let (mut at, mut from) = (0, 0);
    let more = |out: &mut Vec<u8>, mut n: usize| {
        if n >= 15 {
            n -= 15;
            while n >= 255 {
                out.push(255);
                n -= 255;
            }
            out.push(n as u8);
        }
    };
    // the last 12 bytes have no match
    while at + 12 < b.len() {
        let word: [u8; 4] = b[at..at + 4].try_into().unwrap();
        let old = seen.insert(word, at).filter(|o| at - o < 65536);
        let Some(old) = old else {
            at += 1;
            continue;
        };
        let mut n = 4;
        while at + n < b.len() - 5 && b[old + n] == b[at + n] {
            n += 1;
        }
        let lit = at - from;
        out.push((lit.min(15) << 4 | (n - 4).min(15)) as u8);
        more(&mut out, lit);
        out.extend(&b[from..at]);
        out.extend(((at - old) as u16).to_le_bytes());
        more(&mut out, n - 4);
        at += n;
        from = at;
    }
    let lit = b.len() - from;
    out.push((lit.min(15) << 4) as u8);
    more(&mut out, lit);
    out.extend(&b[from..]);
    out
}

/// A checksum in the image: its place, and what it covers.
#[derive(Clone, Copy)]
enum Sum {
    Super(usize),
    Set(usize, bool),
    Journal(usize),
}
/// The checksums of each image. The first bytes of the image, which bcachefs does not use, are the number of its list.
static SUMS: Mutex<Vec<Vec<Sum>>> = Mutex::new(Vec::new());

/// Makes the checksums of a damaged image right again.
pub fn fix(p: &mut Patched) {
    let sums = SUMS.lock().unwrap()[usize::from(p.base[0])].clone();
    for s in &sums {
        let word = |at: usize, len: usize| {
            let mut b = [0; 8];
            let _ = p.read_at(at as u64, &mut b[..len]);
            u64::from_le_bytes(b) as usize
        };
        let (at, len, kind) = match *s {
            Sum::Super(at) => (at, 752 + word(at + 124, 4) * 8, word(at + 144, 1) >> 2),
            Sum::Set(at, first) => {
                let head = if first { 136 } else { 16 };
                (at, head + 24 + word(at + head + 22, 2) * 8, word(at + head + 16, 1) & 15)
            }
            Sum::Journal(at) => (at, 56 + word(at + 40, 4) * 8, word(at + 36, 1) & 15),
        };
        if len > 1 << 20 || !p.patches.range(at as u64..(at + len) as u64).any(|_| true) {
            continue;
        }
        let mut b = vec![0; len];
        if p.read_at(at as u64, &mut b).is_ok() {
            let v = sum(kind as u8, &b[16..]);
            p.patches.extend(v.to_le_bytes().into_iter().chain([0; 8]).enumerate().map(|(i, b)| ((at + i) as u64, b)));
        }
    }
}

struct Builder {
    o: Options,
    data: Vec<u8>,
    /// The next free byte.
    next: usize,
    trees: BTreeMap<u8, Tree>,
    /// Keys for the journal: tree, level, place.
    late: Vec<(u8, u8, Pos, K)>,
    meta: Vec<(u64, u64)>,
    sums: Vec<Sum>,
    seq: u64,
}

/// A pointer to the disk.
fn pointer(at: usize) -> u64 {
    1 | (at as u64 / 512) << 4 | 7 << 56
}
/// The checksum entry of an extent: `form` 1 to 3 is the size of the entry. The sizes are sectors.
fn pack(form: u8, stored: usize, size: usize, skip: usize, sum: u8, method: u8, value: u64) -> Vec<u8> {
    let (s, u, o, t, m) = (stored as u64 - 1, size as u64 - 1, skip as u64, u64::from(sum), u64::from(method));
    let words = match form {
        1 => vec![0b10 | s << 2 | u << 9 | o << 16 | t << 24 | m << 28 | value << 32],
        2 => vec![0b100 | s << 3 | u << 12 | o << 21 | t << 40 | m << 44, value],
        _ => vec![0b1000 | s << 4 | u << 17 | o << 30 | t << 56 | m << 60, value, 0],
    };
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}

impl Builder {
    fn space(&mut self, len: usize) -> usize {
        let at = self.next;
        self.next = (at + len).next_multiple_of(self.o.block);
        assert!(self.next <= SIZE - BUCKET);
        at
    }
    fn store(&mut self, b: &[u8]) -> usize {
        let at = self.space(b.len());
        put(&mut self.data, at, b);
        at
    }
    fn key(&mut self, tree: u8, p: Pos, kind: u8, size: u32, value: Vec<u8>) {
        self.trees.entry(tree).or_default().insert(p, K { kind, size, value });
    }
    fn inode(&mut self, number: u64, mode: u32, size: u64, snapshot: u32) {
        let time = 100_000_000u64 * 1_000_000_000;
        let pair = |v: u64| [varint(v), varint(0)].concat();
        let (kind, mut b) = match self.o.inode {
            3 => {
                let mut b = vec![0; 48];
                p64(&mut b, 16, 6 << 24 | 6 << 31 | u64::from(mode) << 36);
                p64(&mut b, 32, size);
                (29, b)
            }
            2 => {
                let mut b = vec![0; 26];
                p64(&mut b, 16, 7 << 24);
                p16(&mut b, 24, mode as u16);
                (23, b)
            }
            v => {
                let mut b = vec![0; 14];
                p32(&mut b, 8, 7 << 24 | u32::from(v) << 31);
                p16(&mut b, 12, mode as u16);
                (8, b)
            }
        };
        for t in [time + 1, time + 2, time, time - 5_000_000_000] {
            b.extend(if self.o.inode == 0 { old_number(t) } else { pair(t) });
        }
        if self.o.inode < 3 {
            b.extend(if self.o.inode == 0 { old_number(size) } else { varint(size) });
        }
        for id in [1000, 100] {
            b.extend(if self.o.inode == 0 { old_number(id) } else { varint(id) });
        }
        self.key(1, (0, number, snapshot), kind, 0, b);
    }
    fn dirent(&mut self, folder: u64, hash: u64, name: &str, number: u64, kind: u8, snapshot: u32) {
        let mut b = number.to_le_bytes().to_vec();
        b.push(kind);
        b.extend(name.as_bytes());
        self.key(2, (folder, hash, snapshot), 10, 0, b);
    }
    fn extent(&mut self, file: u64, start: u64, sectors: usize, snapshot: u32, kind: u8, value: Vec<u8>) {
        self.key(0, (file, start + sectors as u64, snapshot), kind, sectors as u32, value);
    }
    /// Writes a piece of a file, with a checksum when `form` is not 0, and gives its value.
    fn piece(&mut self, b: &[u8], form: u8, kind: u8, method: u8) -> Vec<u8> {
        let mut raw = b.to_vec();
        raw.resize(raw.len().next_multiple_of(self.o.block), 0);
        let size = raw.len() / 512;
        let mut stored = match method {
            1 | 3 => lz4(&raw),
            2 => {
                let mut out = Vec::with_capacity(raw.len() * 2 + 100);
                let mut c = flate2::Compress::new(flate2::Compression::best(), false);
                assert_eq!(c.compress_vec(&raw, &mut out, flate2::FlushCompress::Finish).unwrap(), flate2::Status::StreamEnd);
                out
            }
            4 => {
                let z = zstd::bulk::compress(&raw, 3).unwrap();
                [&(z.len() as u32).to_le_bytes()[..], &z].concat()
            }
            _ => raw,
        };
        stored.resize(stored.len().next_multiple_of(self.o.block), 0);
        let at = self.store(&stored);
        let mut v = if form == 0 { Vec::new() } else { pack(form, stored.len() / 512, size, 0, kind, method, sum(kind, &stored)) };
        // an old copy on the same device, which the reader must not use
        v.extend((pointer(BUCKET) | 2).to_le_bytes());
        v.extend(pointer(at).to_le_bytes());
        v
    }

    /// Writes one node with its keys in more than one set, and gives the key of the parent.
    fn node(&mut self, tree: u8, level: u8, min: Pos, max: Pos, keys: &[(Pos, K)]) -> K {
        self.seq += 1;
        let (o, seq) = (self.o, 0xabcd_0000 + self.seq);
        let f = format(keys);
        let at = self.space(o.node);
        let mut b = vec![0u8; o.node];
        p64(&mut b, 16, u64::from_le_bytes(ID[..8].try_into().unwrap()) ^ 0x9013_5c78_b99e_07f5);
        p64(&mut b, 24, u64::from(tree) | u64::from(level) << 4 | 1 << 8 | seq << 32);
        put_pos(&mut b, 32, min);
        put_pos(&mut b, 52, max);
        let words = (24 + f.iter().map(|f| f.0).sum::<u32>()).div_ceil(64);
        b[80] = words as u8;
        b[81] = 6;
        for (i, (bits, low)) in f.iter().enumerate() {
            b[82 + i] = *bits as u8;
            p64(&mut b, 88 + i * 8, *low);
        }
        let encode = |i: usize, p: Pos, k: &K| if o.packed && i % 5 != 4 { packed(p, k, &f) } else { whole(p, k) };
        let other = |k: &K| K { value: vec![0x55; k.value.len()], ..k.clone() };
        // the first set has old values of some keys, and keys that a later set deletes
        let mut sets: Vec<(u64, Vec<u8>)> = vec![(3, Vec::new()); 3];
        for (i, (p, k)) in keys.iter().enumerate() {
            match i % 3 {
                0 => sets[0].1.extend(encode(i, *p, k)),
                1 => {
                    sets[0].1.extend(encode(i, *p, &other(k)));
                    sets[1].1.extend(encode(i, *p, k));
                }
                _ => sets[1].1.extend(encode(i, *p, k)),
            }
            // this set is from before a crash: its number does not count
            if level == 0 {
                sets[2].1.extend(encode(i, *p, &K { kind: 0, size: k.size, value: Vec::new() }).iter());
            }
        }
        if let Some((p, k)) = keys.last().filter(|(p, _)| p.1 < max.1 && level == 0) {
            let p = (p.0, p.1 + 1, p.2);
            sets[0].1.extend(whole(p, k));
            sets[1].1.extend(whole(p, &K { kind: 0, size: 0, value: Vec::new() }));
        }
        sets[2].0 = 77;
        let mut from = 0;
        for (i, (number, set)) in sets.iter().enumerate() {
            let head = if i == 0 { 136 } else { from + 16 };
            let end = head + 24 + set.len();
            assert!(end <= o.node, "too many keys for a node");
            p64(&mut b, head, seq);
            p64(&mut b, head + 8, *number);
            p32(&mut b, head + 16, u32::from(o.sum) | (from as u32 / 512) << 16);
            p16(&mut b, head + 20, o.version);
            p16(&mut b, head + 22, (set.len() / 8) as u16);
            put(&mut b, head + 24, set);
            let v = sum(o.sum, &b[from + 16..end]);
            p64(&mut b, from, v);
            self.sums.push(Sum::Set(at + from, i == 0));
            from = end.next_multiple_of(o.block);
        }
        self.meta.push((at as u64, from as u64));
        put(&mut self.data, at, &b);
        let mut v = vec![0; 40];
        p64(&mut v, 8, seq);
        p16(&mut v, 16, (from / 512) as u16);
        put_pos(&mut v, 20, min);
        v.extend(pointer(at).to_le_bytes());
        K { kind: 18, size: 0, value: v }
    }

    /// Writes a tree, and gives the level and the key of its root.
    fn tree(&mut self, id: u8, leaf: usize) -> (u8, K) {
        let all: Vec<(Pos, K)> = self.trees.get(&id).cloned().unwrap_or_default().into_iter().collect();
        let mut level = 0;
        let mut keys = all;
        loop {
            // a node of the higher levels has few keys, so the trees are deep
            let most = if level == 0 { leaf } else { 12 };
            let count = keys.len().div_ceil(most).max(1);
            let mut up: Vec<(Pos, K)> = Vec::new();
            let mut min = (0, 0, 0);
            for i in 0..count {
                let part = &keys[(i * most).min(keys.len())..((i + 1) * most).min(keys.len())];
                let max = if i + 1 == count { (u64::MAX, u64::MAX, u32::MAX) } else { part.last().unwrap().0 };
                let k = self.node(id, level, min, max, part);
                min = if max.2 == u32::MAX { (max.0, max.1.wrapping_add(1), 0) } else { (max.0, max.1, max.2 + 1) };
                up.push((max, k));
            }
            if count == 1 {
                return (level, up.remove(0).1);
            }
            // after a crash the parent has an old pointer, and the journal has the new one
            if self.o.crash && level == 0 {
                self.late.push((id, 1, up[0].0, up[0].1.clone()));
                p64(&mut up[0].1.value, 8, 1);
            }
            keys = up;
            level += 1;
        }
    }
}

/// A part of an entry of the journal.
fn part(tree: u8, level: u8, kind: u8, data: &[u8]) -> Vec<u8> {
    let mut b = vec![0; 8];
    p16(&mut b, 0, (data.len() / 8) as u16);
    (b[2], b[3], b[4]) = (tree, level, kind);
    b.extend(data);
    b
}

pub fn build(o: Options) -> Image {
    let mut b = Builder { o, data: vec![0; SIZE], next: 16 * BUCKET, trees: BTreeMap::new(), late: Vec::new(), meta: Vec::new(), sums: Vec::new(), seq: 0 };
    let (folder, file) = (0x41ed, 0x81a4);
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let mut folders = vec!["/docs".to_string(), "/docs/deep".into(), "/many".into(), "/Ünïcode".into()];
    let sector = o.block / 512;
    let mut number = 5000u64;
    b.inode(4096, folder, 0, TOP);
    for (i, (path, parent, id)) in [("docs", 4096, 4100u64), ("deep", 4100, 4101), ("many", 4096, 4102), ("Ünïcode", 4096, 4103)].iter().enumerate() {
        b.inode(*id, folder, 0, TOP);
        b.dirent(*parent, 1000 + i as u64, path, *id, 4, TOP);
    }
    // each file: its path, its content, and what writes its extents
    let mut hash = 1 << 40;
    let mut add = |b: &mut Builder, parent: u64, path: &str, data: Vec<u8>| -> u64 {
        number += 1;
        hash += 0x1357;
        b.inode(number, file, data.len() as u64, TOP);
        b.dirent(parent, hash, path.rsplit('/').next().unwrap(), number, 8, TOP);
        files.push((path.to_string(), data));
        number
    };
    let text = |len: usize| -> Vec<u8> { content(9, len).iter().map(|b| b"some words that repeat "[usize::from(*b) % 23 / 5 * 5]).collect() };

    add(&mut b, 4096, "/empty.txt", Vec::new());
    let id = add(&mut b, 4096, "/small.txt", b"hello".to_vec());
    let v = b.piece(b"hello", 1, 5, 0);
    b.extent(id, 0, sector, TOP, 6, v);
    let data = content(1, 3 * o.block + 300);
    let id = add(&mut b, 4100, "/docs/plain.bin", data.clone());
    let v = b.piece(&data, 0, 0, 0);
    b.extent(id, 0, 4 * sector, TOP, 6, v);
    // the short names of the types: each checksum, in each size of the entry
    for (form, kind) in [(1, 0), (1, 1), (1, 5), (2, 2), (2, 6), (2, 7), (3, 7), (3, 1)] {
        let data = content(20 + u64::from(form * 10 + kind), 2 * o.block + 11);
        let id = add(&mut b, 4100, &format!("/docs/sum{form}-{kind}"), data.clone());
        let v = b.piece(&data, form, kind, 0);
        b.extent(id, 0, 3 * sector, TOP, 6, v);
    }
    // compressed files with more than one extent
    for (method, name) in [(1, "lz4-old"), (2, "gzip"), (3, "lz4"), (4, "zstd"), (5, "stored")] {
        let data = text(150_000);
        let id = add(&mut b, 4101, &format!("/docs/deep/{name}.txt"), data.clone());
        for (i, part) in data.chunks(1 << 16).enumerate() {
            let v = b.piece(part, if i % 2 == 0 { 2 } else { 1 }, if i % 2 == 0 { 7 } else { 1 }, method);
            b.extent(id, i as u64 * 128, part.len().next_multiple_of(o.block) / 512, TOP, 6, v);
        }
    }
    // pieces, holes, reserved space and space that is not written
    let mut data = vec![0; 20 * o.block + 100];
    let id = add(&mut b, 4096, "/frag.bin", data.clone());
    for (i, at) in [1usize, 5, 6, 20].into_iter().enumerate() {
        let part = content(60 + i as u64, if at == 20 { 100 } else { o.block });
        put(&mut data, at * o.block, &part);
        let v = b.piece(&part, 1, 1, 0);
        b.extent(id, (at * sector) as u64, sector, TOP, 6, v);
    }
    let junk = b.store(&content(3, o.block));
    b.extent(id, 8 * sector as u64, sector, TOP, 7, vec![0; 8]);
    b.extent(id, 9 * sector as u64, sector, TOP, 6, (pointer(junk) | 8).to_le_bytes().to_vec());
    files.last_mut().unwrap().1 = data;
    let mut add = |b: &mut Builder, parent: u64, path: &str, data: Vec<u8>| -> u64 {
        number += 1;
        hash += 0x1357;
        b.inode(number, file, data.len() as u64, TOP);
        b.dirent(parent, hash, path.rsplit('/').next().unwrap(), number, 8, TOP);
        files.push((path.to_string(), data));
        number
    };
    // the middle of a compressed extent is overwritten: its two ends stay
    let mut data = text(8 * o.block);
    let v = b.piece(&data, 1, 1, 4);
    let middle = content(70, 2 * o.block);
    put(&mut data, 3 * o.block, &middle);
    let id = add(&mut b, 4096, "/overwritten.txt", data);
    b.extent(id, 0, 3 * sector, TOP, 6, v.clone());
    let mut end = v;
    let word = u64::from_le_bytes(end[..8].try_into().unwrap());
    p64(&mut end, 0, word | (5 * sector as u64) << 16);
    b.extent(id, 5 * sector as u64, 3 * sector, TOP, 6, end);
    let v = b.piece(&middle, 1, 5, 0);
    b.extent(id, 3 * sector as u64, 2 * sector, TOP, 6, v);
    // content in the key
    let id = add(&mut b, 4103, "/Ünïcode/日本語.txt", "inline ✓".into());
    b.extent(id, 0, sector, TOP, 17, "inline ✓".into());
    let words = text(1200);
    let id = add(&mut b, 4103, "/Ünïcode/new inline", words[512..].to_vec());
    let mut v = vec![0; 24];
    v[0] = 1;
    p32(&mut v, 4, 1);
    let mut padded = words.clone();
    padded.resize(1200, 0);
    p64(&mut v, 8, sum(1, &padded));
    v.extend(&padded);
    b.extent(id, 0, 688usize.next_multiple_of(o.block) / 512, TOP, 40, v);
    // two files share content. The second one uses only a part of the shared extents
    let shared = content(80, 6 * o.block);
    let at = 1u64 << 33;
    for i in 0..2 {
        let v = b.piece(&shared[i * 3 * o.block..(i + 1) * 3 * o.block], 1, 1, 0);
        b.key(7, (0, at + (3 * sector * (i + 1)) as u64, 0), 16, 3 * sector as u32, [&2u64.to_le_bytes()[..], &v].concat());
    }
    b.key(7, (0, at + 1000, 0), 19, sector as u32, [&1u64.to_le_bytes()[..], b"shared inline"].concat());
    let id = add(&mut b, 4096, "/share-a", shared.clone());
    b.extent(id, 0, 6 * sector, TOP, 15, [at.to_le_bytes(), [0; 8]].concat());
    let id = add(&mut b, 4096, "/share-b", shared[2 * o.block..5 * o.block].to_vec());
    b.extent(id, 0, 3 * sector, TOP, 15, [(at + 2 * sector as u64).to_le_bytes(), [0; 8]].concat());
    let id = add(&mut b, 4096, "/share-c", b"shared inline".to_vec());
    b.extent(id, 0, sector, TOP, 15, [(at + 1000 - sector as u64).to_le_bytes(), [0; 8]].concat());
    // a file with many extents
    let data = content(90, 400 * 512);
    let id = add(&mut b, 4096, "/long.bin", data.clone());
    let place = b.store(&data);
    for i in 0..400 {
        b.extent(id, i, 1, TOP, 6, pointer(place + i as usize * 512).to_le_bytes().to_vec());
    }
    // a folder with many names, a second name, a link and a pipe
    for i in 0..o.many {
        add(&mut b, 4102, &format!("/many/name of file {i:04}"), Vec::new());
    }
    b.dirent(4096, 77, "again.txt", 5002, 8, TOP);
    b.inode(4500, 0xa1ff, 9, TOP);
    b.dirent(4096, 78, "link", 4500, 10, TOP);
    b.extent(4500, 0, sector, TOP, 17, b"small.txt".to_vec());
    b.inode(4501, 0x11a4, 0, TOP);
    b.dirent(4096, 79, "pipe", 4501, 1, TOP);
    files.extend([("/link".to_string(), Vec::new()), ("/pipe".into(), Vec::new())]);
    // a name in a folder that ignores the case
    b.inode(4502, file, 0, TOP);
    let mut v = 4502u64.to_le_bytes().to_vec();
    v.extend([0x88, 0, 0, 5, 0, 5, 0]);
    v.extend(b"UpperupperX");
    b.key(2, (4100, 80, TOP), 10, 0, v);
    files.push(("/docs/Upper".into(), Vec::new()));

    if o.subvolumes {
        // the snapshot has the state before the changes of the main subvolume
        let mut old: Vec<(String, Vec<u8>)> = files.iter().map(|f| (format!("/snap{}", f.0), f.1.clone())).collect();
        folders.extend(folders.clone().iter().map(|f| format!("/snap{f}")));
        folders.push("/snap".into());
        let snapshot = |parent: u32| {
            let mut v = vec![0; 40];
            p32(&mut v, 4, parent);
            v
        };
        b.key(9, (0, u64::from(TOP), 0), 22, 0, snapshot(0));
        for (id, s) in [(1u64, MAIN), (2, SNAP)] {
            b.key(9, (0, u64::from(s), 0), 22, 0, snapshot(TOP));
            let mut v = vec![0; 24];
            p32(&mut v, 4, s);
            p64(&mut v, 8, 4096);
            b.key(8, (0, id, 0), 21, 0, v);
        }
        let mut v = [2u32.to_le_bytes(), 1u32.to_le_bytes()].concat();
        v.push(16);
        v.extend(b"snap");
        // the entry is older than the snapshot, so only its number of the subvolume hides it there
        b.key(2, (4096, 90, TOP), 10, 0, v);
        // the main subvolume: a file goes, another one gets new content in its first block and is longer
        let (p, _) = b.trees[&2].iter().find(|(_, k)| k.value[9..].starts_with(b"plain.bin")).map(|(p, k)| (*p, k.clone())).unwrap();
        b.key(2, (p.0, p.1, MAIN), 4, 0, Vec::new());
        files.retain(|f| f.0 != "/docs/plain.bin");
        let new = content(99, 2 * o.block);
        let id = 5000 + 2;
        b.inode(id, file, new.len() as u64, MAIN);
        let v = b.piece(&new, 1, 1, 0);
        b.extent(id, 0, 2 * sector, MAIN, 6, v);
        b.extent(id, 0, sector, MAIN, 36, Vec::new());
        files.iter_mut().find(|f| f.0 == "/small.txt").unwrap().1 = new;
        // a file that is only in the snapshot, and one that only the other one had
        b.inode(4600, file, 3, SNAP);
        b.dirent(4096, 91, "only here", 4600, 8, SNAP);
        b.extent(4600, 0, sector, SNAP, 17, b"old".to_vec());
        old.push(("/snap/only here".into(), b"old".to_vec()));
        files.extend(old);
    }

    // after a crash, the trees do not have all keys, and they have some that are gone
    if o.crash {
        for id in [0u8, 1, 2, 7] {
            let t = b.trees.get_mut(&id).unwrap();
            let some: Vec<Pos> = t.keys().copied().step_by(7).collect();
            for (i, p) in some.into_iter().enumerate() {
                let k = t[&p].clone();
                if i % 2 == 0 {
                    t.remove(&p);
                } else {
                    t.get_mut(&p).unwrap().value = vec![0; k.value.len()];
                }
                b.late.push((id, 0, p, k));
            }
        }
        let gone = (4096, 5, TOP);
        b.dirent(4096, 5, "gone.txt", 5002, 8, TOP);
        b.late.push((2, 0, gone, K { kind: 0, size: 0, value: Vec::new() }));
    }
    let mut roots = Vec::new();
    for id in [0u8, 1, 2, 7, 8, 9] {
        if b.trees.contains_key(&id) {
            let (level, k) = b.tree(id, if o.node > 1 << 15 { 300 } else { 40 });
            let max = (u64::MAX, u64::MAX, u32::MAX);
            roots.extend(part(id, level, 1, &whole(max, &k)));
        }
    }
    if o.crash {
        journal(&mut b, &roots);
    }
    supers(&mut b, &roots);
    let mut folders_done = folders;
    folders_done.sort();
    let mut sums = SUMS.lock().unwrap();
    b.data[0] = sums.len() as u8;
    sums.push(b.sums);
    Image { data: b.data, meta: b.meta, files, folders: folders_done, deleted: Vec::new(), cluster: o.block as u64 }
}

/// Four safe entries in two buckets, one entry that is not safe, and one that is half-written.
fn journal(b: &mut Builder, roots: &[u8]) {
    let late: Vec<Vec<u8>> = std::mem::take(&mut b.late).iter().map(|(t, l, p, k)| part(*t, *l, if *t == 2 { 11 } else { 0 }, &whole(*p, k))).collect();
    let each = late.len().div_ceil(4);
    let wrong = part(2, 0, 0, &whole((4096, 1000, TOP), &K { kind: 0, size: 0, value: Vec::new() }));
    // an older value of a key: the later entry must win
    let first = [late[each + 1].clone(), late[0].clone()].map(|mut v| {
        let n = v.len();
        v[n - 8..].fill(0x77);
        v
    });
    let mut entries: Vec<(u64, u32, Vec<u8>)> = vec![(9, 0, wrong.clone()), (10, 0, first.concat())];
    for i in 0..4 {
        // the number 12 is in the list of the numbers that do not count
        let seq = [11, 13, 14, 15][i as usize];
        entries.push((seq, if i == 1 { 0x20 } else { 0 }, [roots, &late[(i * each).min(late.len())..((i + 1) * each).min(late.len())].concat()].concat()));
    }
    entries.push((16, 0x20, wrong.clone()));
    entries.push((17, 0, wrong));
    let buckets = [5usize, 3, 4];
    let mut at = 0;
    for (i, (seq, flags, data)) in entries.iter().enumerate() {
        let len = (56 + data.len()).next_multiple_of(b.o.block);
        if at / BUCKET != (at + len - 1) / BUCKET {
            at = at.next_multiple_of(BUCKET);
        }
        let place = buckets[at / BUCKET] * BUCKET + at % BUCKET;
        let mut j = vec![0; 56];
        p64(&mut j, 16, u64::from_le_bytes(ID[..8].try_into().unwrap()) ^ 0x2452_35c1_a362_5032);
        p64(&mut j, 24, *seq);
        p32(&mut j, 32, u32::from(b.o.version));
        p32(&mut j, 36, u32::from(b.o.sum) | flags);
        p32(&mut j, 40, (data.len() / 8) as u32);
        p64(&mut j, 48, if *flags == 0 { 10.min(*seq) } else { 0 });
        j.extend(data);
        let v = sum(b.o.sum, &j[16..]);
        p64(&mut j, 0, if i + 1 == entries.len() { !v } else { v });
        put(&mut b.data, place, &j);
        b.meta.push((place as u64, j.len() as u64));
        if i + 1 < entries.len() {
            b.sums.push(Sum::Journal(place));
        }
        at += len;
    }
}

fn supers(b: &mut Builder, roots: &[u8]) {
    let o = b.o;
    let magic = if o.version < 1024 { OLD } else { NEW };
    let mut list = vec![0; 512];
    put(&mut list, 0, &magic);
    (list[17], list[18]) = (7, 2);
    let places = [4096, SIZE - BUCKET];
    p64(&mut list, 24, places[0] as u64 / 512);
    p64(&mut list, 32, places[1] as u64 / 512);
    put(&mut b.data, 3584, &list);
    for (i, at) in places.into_iter().enumerate() {
        let mut s = vec![0; 752];
        p16(&mut s, 16, o.version);
        p16(&mut s, 18, o.version);
        put(&mut s, 24, &magic);
        put(&mut s, 40, &ID);
        put(&mut s, 56, &[7; 16]);
        put(&mut s, 72, "cache data".as_bytes());
        p64(&mut s, 104, at as u64 / 512);
        p64(&mut s, 112, 40 + i as u64);
        p16(&mut s, 120, (o.block / 512) as u16);
        s[123] = 1;
        p64(&mut s, 128, BASE * 1_000_000_000);
        p32(&mut s, 140, 1);
        p64(&mut s, 144, 1 | u64::from(!o.crash) << 1 | u64::from(o.sum) << 2 | (o.node as u64 / 512) << 12);
        p64(&mut s, 208, 0xffff);
        put(&mut s, 240, &list);
        let mut field = |kind: u32, data: &[u8]| {
            let mut f = vec![0; 8];
            f.extend(data);
            let n = f.len() as u32 / 8;
            p32(&mut f, 0, n);
            p32(&mut f, 4, kind);
            s.extend(f);
        };
        let mut member = vec![3; 56];
        p64(&mut member, 16, (SIZE / BUCKET) as u64);
        p16(&mut member, 24, 0);
        p16(&mut member, 26, (BUCKET / 512) as u16);
        field(1, &member);
        field(8, &[12u64, 13, 70, 80].iter().flat_map(|v| v.to_le_bytes()).collect::<Vec<_>>());
        field(9, &[3u64, 3].iter().flat_map(|v| v.to_le_bytes()).collect::<Vec<_>>());
        if !o.crash {
            field(6, &[&[0; 16][..], roots].concat());
        }
        let n = (s.len() - 752) as u32 / 8;
        p32(&mut s, 124, n);
        let v = sum(o.sum, &s[16..]);
        p64(&mut s, 0, v);
        put(&mut b.data, at, &s);
        b.sums.push(Sum::Super(at));
        b.meta.push((at as u64, s.len() as u64));
    }
}

/// Changes the superblocks, and makes their checksums right.
pub fn change(image: &mut Image, kind: u8, f: impl Fn(&mut [u8])) {
    for at in [4096, SIZE - BUCKET] {
        let len = 752 + u32::from_le_bytes(image.data[at + 124..at + 128].try_into().unwrap()) as usize * 8;
        let s = &mut image.data[at..at + len];
        f(s);
        let v = sum(kind, &s[16..]);
        p64(s, 0, v);
    }
}
