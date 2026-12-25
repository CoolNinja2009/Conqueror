//! A builder of small ZFS pools from the description of the format: labels, uberblocks, the objects of the pool, datasets, and
//! files with each compression and checksum that the reader knows.
#![allow(dead_code)]
use std::collections::BTreeMap;

use sha2::Digest;

use super::common::{content, put, Image, Patched};

pub const FIRST: usize = 4 << 20;
const LABEL: usize = 256 << 10;
const SEAL: u64 = 0x0210_da7a_b10c_7a11;
const TXG: u64 = 100;
pub const TIME: u64 = 1_700_000_000;
const SALT: [u8; 32] = *b"a key of thirty-two bytes, yes!!";

pub const OFF: u64 = 2;
pub const LZJB: u64 = 3;
pub const GZIP: u64 = 10;
pub const ZLE: u64 = 14;
pub const LZ4: u64 = 15;
pub const ZSTD: u64 = 16;
pub const FLETCHER2: u64 = 6;
pub const FLETCHER4: u64 = 7;
pub const SHA256: u64 = 8;
pub const SHA512: u64 = 11;
pub const SKEIN: u64 = 12;
pub const BLAKE3: u64 = 14;

#[derive(Clone)]
pub struct Options {
    /// A big-endian computer wrote the pool.
    pub big: bool,
    pub shift: u32,
    /// Version 5000 with features and system attributes. False: version 8 with znodes.
    pub modern: bool,
    /// More datasets than the first one.
    pub datasets: bool,
    /// No checksum in block pointers and no compression, so damage in a test comes to the code behind them.
    pub open: bool,
    /// The log of the first dataset has a record that is not in the folders.
    pub log: bool,
    /// Names of features in the table of the pool.
    pub features: &'static [&'static str],
    /// The type of the top device in the label.
    pub device: &'static str,
    /// The checksum of the second dataset.
    pub other_sum: u64,
    /// One more device in the configuration: its type, and if it is a log or special.
    pub more: Option<(&'static str, &'static str)>,
    /// The first dataset is encrypted.
    pub encrypted: bool,
    /// The names in the folder with many names.
    pub many: u64,
}
impl Default for Options {
    fn default() -> Options {
        Options { big: false, shift: 12, modern: true, datasets: false, open: false, log: false, features: &[], device: "disk", other_sum: FLETCHER4, more: None, encrypted: false, many: 700 }
    }
}

pub struct Built {
    pub image: Image,
    /// Named places in the image: a block of the file with this name.
    pub places: BTreeMap<&'static str, usize>,
}

struct Pool {
    data: Vec<u8>,
    o: Options,
    next: usize,
    meta: Vec<(u64, u64)>,
    places: BTreeMap<&'static str, usize>,
}

/// How to write a block.
#[derive(Clone, Copy)]
struct How {
    pack: u64,
    sum: u64,
    copies: usize,
    embed: bool,
    gang: bool,
    encrypted: bool,
    /// The first copy gets wrong content.
    bad_first: bool,
}
const META: How = How { pack: LZ4, sum: FLETCHER4, copies: 2, embed: false, gang: false, encrypted: false, bad_first: false };
const DATA: How = How { pack: OFF, copies: 1, ..META };

type Pointer = [u64; 16];
const HOLE: Pointer = [0; 16];

struct Object {
    kind: u8,
    block: usize,
    /// The binary logarithm of a block of pointers.
    shift: u8,
    pointers: usize,
    blocks: Vec<Option<Vec<u8>>>,
    how: How,
    bonus: (u8, Vec<u8>),
    spill: Option<Vec<u8>>,
    slots: usize,
}
impl Object {
    fn new(kind: u8, block: usize, content: &[u8], how: How) -> Object {
        Object { kind, block, shift: 14, pointers: 1, blocks: content.chunks(block).map(|c| Some(pad(c, block))).collect(), how, bonus: (0, Vec::new()), spill: None, slots: 1 }
    }
}
fn pad(c: &[u8], size: usize) -> Vec<u8> {
    let mut b = c.to_vec();
    b.resize(size, 0);
    b
}

fn seal(b: &mut [u8], at: usize, verifier: [u64; 4], big: bool, sum: impl Fn(&[u8]) -> [u64; 4]) {
    let n = |v: u64| if big { v.to_be_bytes() } else { v.to_le_bytes() };
    put(b, at, &n(SEAL));
    for (i, v) in verifier.iter().enumerate() {
        put(b, at + 8 + i * 8, &n(*v));
    }
    let s = sum(b);
    for (i, v) in s.iter().enumerate() {
        put(b, at + 8 + i * 8, &n(*v));
    }
}
fn words(d: &[u8], big: bool) -> [u64; 4] {
    std::array::from_fn(|i| {
        let w = d[i * 8..i * 8 + 8].try_into().unwrap();
        if big { u64::from_be_bytes(w) } else { u64::from_le_bytes(w) }
    })
}
fn sha256(b: &[u8]) -> [u64; 4] {
    words(&sha2::Sha256::digest(b), true)
}
fn fletcher2(b: &[u8], big: bool) -> [u64; 4] {
    let mut s = [0u64; 4];
    for (i, w) in b.chunks(8).enumerate() {
        let w: [u8; 8] = w.try_into().unwrap();
        let w = if big { u64::from_be_bytes(w) } else { u64::from_le_bytes(w) };
        s[i % 2] = s[i % 2].wrapping_add(w);
        s[i % 2 + 2] = s[i % 2 + 2].wrapping_add(s[i % 2]);
    }
    s
}
fn fletcher4(b: &[u8], big: bool) -> [u64; 4] {
    let mut s = [0u64; 4];
    for w in b.chunks(4) {
        let w: [u8; 4] = w.try_into().unwrap();
        s[0] = s[0].wrapping_add(u64::from(if big { u32::from_be_bytes(w) } else { u32::from_le_bytes(w) }));
        for i in 1..4 {
            s[i] = s[i].wrapping_add(s[i - 1]);
        }
    }
    s
}

/// The longest earlier text at `at`: (distance, length).
fn earlier(b: &[u8], at: usize, far: usize, most: usize) -> (usize, usize) {
    let mut best = (0, 0);
    let most = most.min(b.len() - at);
    for from in (at.saturating_sub(far.min(40))..at).rev() {
        let n = (0..most).take_while(|i| b[from + i] == b[at + i]).count();
        if n > best.1 {
            best = (at - from, n);
        }
        // long enough: the test needs a correct stream and not a short one
        if n >= most.min(300) {
            break;
        }
    }
    best
}
fn lzjb(b: &[u8]) -> Vec<u8> {
    let (mut out, mut at, mut map) = (Vec::new(), 0, 0);
    let mut bit = 8;
    while at < b.len() {
        if bit == 8 {
            (map, bit) = (out.len(), 0);
            out.push(0);
        }
        let (back, n) = earlier(b, at, 1023, 66);
        if n >= 3 {
            out[map] |= 1 << bit;
            out.extend((((n - 3) << 10 | back) as u16).to_be_bytes());
            at += n;
        } else {
            out.push(b[at]);
            at += 1;
        }
        bit += 1;
    }
    out
}
fn zle(b: &[u8]) -> Vec<u8> {
    let (mut out, mut at) = (Vec::new(), 0);
    while at < b.len() {
        let zeros = b[at..].iter().take_while(|c| **c == 0).count().min(192);
        if zeros > 0 {
            out.push((zeros + 63) as u8);
            at += zeros;
        } else {
            let n = b[at..].iter().take_while(|c| **c != 0).count().min(64);
            out.push(n as u8 - 1);
            out.extend(&b[at..at + n]);
            at += n;
        }
    }
    out
}
fn lz4(b: &[u8]) -> Vec<u8> {
    let long = |out: &mut Vec<u8>, n: usize| {
        if n >= 15 {
            let mut n = n - 15;
            while n >= 255 {
                out.push(255);
                n -= 255;
            }
            out.push(n as u8);
        }
    };
    let (mut out, mut at, mut start) = (Vec::new(), 0, 0);
    while at + 12 < b.len() {
        let (back, n) = earlier(b, at, 65535, b.len() - 5 - at);
        if n < 4 {
            at += 1;
            continue;
        }
        out.push(((at - start).min(15) << 4 | (n - 4).min(15)) as u8);
        long(&mut out, at - start);
        out.extend(&b[start..at]);
        out.extend((back as u16).to_le_bytes());
        long(&mut out, n - 4);
        at += n;
        start = at;
    }
    out.push(((b.len() - start).min(15) << 4) as u8);
    long(&mut out, b.len() - start);
    out.extend(&b[start..]);
    let mut head = (out.len() as u32).to_be_bytes().to_vec();
    head.append(&mut out);
    head
}
fn pack(method: u64, b: &[u8]) -> Vec<u8> {
    match method {
        LZJB => lzjb(b),
        5..=13 => miniz_oxide::deflate::compress_to_vec_zlib(b, (method - 4) as u8),
        ZLE => zle(b),
        LZ4 => lz4(b),
        ZSTD => {
            let mut c = zstd::bulk::Compressor::new(3).unwrap();
            c.include_contentsize(false).unwrap();
            let frame = c.compress(b).unwrap();
            assert_eq!(frame[..4], [0x28, 0xB5, 0x2F, 0xFD]);
            let mut out = (frame.len() as u32 - 4).to_be_bytes().to_vec();
            out.extend((10405u32 << 8 | 3).to_be_bytes());
            out.extend(&frame[4..]);
            out
        }
        _ => b.to_vec(),
    }
}

impl Pool {
    fn n16(&self, v: u16) -> [u8; 2] {
        if self.o.big { v.to_be_bytes() } else { v.to_le_bytes() }
    }
    fn n32(&self, v: u32) -> [u8; 4] {
        if self.o.big { v.to_be_bytes() } else { v.to_le_bytes() }
    }
    fn n64(&self, v: u64) -> [u8; 8] {
        if self.o.big { v.to_be_bytes() } else { v.to_le_bytes() }
    }
    fn many(&self, v: &[u64]) -> Vec<u8> {
        v.iter().flat_map(|v| self.n64(*v)).collect()
    }
    fn sum(&self, method: u64, b: &[u8]) -> [u64; 4] {
        match method {
            FLETCHER2 => fletcher2(b, self.o.big),
            FLETCHER4 => fletcher4(b, self.o.big),
            SHA256 => sha256(b),
            SHA512 => words(&sha2::Sha512_256::digest(b), self.o.big),
            BLAKE3 => words(blake3::keyed_hash(&SALT, b).as_bytes(), self.o.big),
            _ => [1, 2, 3, 4],
        }
    }
    /// Space on the disk. A free sector follows, so two blocks are never in one piece.
    fn space(&mut self, len: usize) -> usize {
        let at = self.next;
        self.next = (at + len).next_multiple_of(1 << self.o.shift) + (1 << self.o.shift);
        assert!(FIRST + self.next + 2 * LABEL < self.data.len(), "the image is too small");
        at
    }

    fn write(&mut self, content: &[u8], kind: u8, level: u64, how: How) -> Pointer {
        let mut how = how;
        if self.o.open {
            (how.sum, how.pack, how.gang, how.bad_first) = (OFF, if kind == 19 { how.pack } else { OFF }, false, false);
        }
        let mut stored = pack(how.pack, content);
        let mut bp = HOLE;
        let common = u64::from(kind) << 48 | level << 56 | u64::from(!self.o.big) << 63;
        if how.embed && stored.len() <= 112 {
            let bytes = pad(&stored, 112);
            for (i, w) in (0..16).filter(|i| *i != 6 && *i != 10).zip(bytes.chunks(8)) {
                bp[i] = u64::from_le_bytes(w.try_into().unwrap());
            }
            bp[6] = (content.len() as u64 - 1) | (stored.len() as u64 - 1) << 25 | how.pack << 32 | 1 << 39 | common;
            bp[10] = 50;
            return bp;
        }
        let round = stored.len().next_multiple_of(1 << self.o.shift);
        if round >= content.len() {
            // no gain: the block stays as it is
            how.pack = OFF;
            stored = content.to_vec();
        } else {
            stored.resize(round, 0);
        }
        bp[6] = (content.len() as u64 / 512 - 1) | (stored.len() as u64 / 512 - 1) << 16 | how.pack << 32 | how.sum << 40 | common | u64::from(how.encrypted) << 61;
        bp[10] = 50;
        bp[11] = 1;
        let s = self.sum(how.sum, &stored);
        bp[12..16].copy_from_slice(&s);
        for i in 0..how.copies {
            let at = if how.gang { self.gang(&stored, kind, how, i) } else { self.space(stored.len()) };
            bp[i * 2] = stored.len() as u64 / 512;
            bp[i * 2 + 1] = at as u64 / 512 | u64::from(how.gang) << 63;
            if !how.gang {
                put(&mut self.data, FIRST + at, &stored);
                if how.bad_first && i == 0 {
                    self.data[FIRST + at + 5] ^= 0x40;
                }
                if kind != 19 {
                    self.meta.push(((FIRST + at) as u64, stored.len() as u64));
                }
            }
        }
        bp
    }

    /// A block in pieces. The second piece is in pieces too.
    fn gang(&mut self, stored: &[u8], kind: u8, how: How, copy: usize) -> usize {
        assert_eq!(copy, 0);
        let third = (stored.len() / 3).next_multiple_of(1 << self.o.shift);
        assert!(third * 3 > stored.len() || third * 3 == stored.len());
        let size = if self.o.modern && self.o.features.contains(&"com.klarasystems:dynamic_gang_header") { 1 << self.o.shift } else { 512 };
        let at = self.space(size);
        let mut head = vec![0; size];
        for (i, piece) in stored.chunks(third).enumerate() {
            let deeper = i == 1 && piece.len() >= 3 << self.o.shift;
            let p = self.write(piece, kind, 0, How { pack: OFF, gang: deeper, copies: 1, ..how });
            put(&mut head, i * 128, &self.many(&p));
        }
        seal(&mut head, size - 40, [0, at as u64, 50, 0], self.o.big, sha256);
        put(&mut self.data, FIRST + at, &head);
        at
    }

    /// Writes the content of an object. Gives its head.
    fn object(&mut self, o: Object) -> Vec<u8> {
        let mut level = 0;
        let mut row: Vec<Pointer> = o.blocks.iter().map(|b| b.as_ref().map_or(HOLE, |b| self.write(b, o.kind, 0, o.how))).collect();
        let fan = 1 << (o.shift - 7);
        while row.len() > o.pointers {
            level += 1;
            row = row
                .chunks(fan)
                .map(|c| {
                    if c.iter().all(|p| *p == HOLE) {
                        return HOLE;
                    }
                    let b: Vec<u8> = c.iter().flat_map(|p| self.many(p)).collect();
                    let sum = if o.how.sum == OFF { FLETCHER4 } else { o.how.sum };
                    self.write(&pad(&b, fan * 128), o.kind, level, How { sum, encrypted: o.how.encrypted, ..META })
                })
                .collect();
        }
        let mut d = vec![0; o.slots * 512];
        (d[0], d[1], d[2], d[3], d[4], d[12]) = (o.kind, o.shift, level as u8 + 1, o.pointers as u8, o.bonus.0, o.slots as u8 - 1);
        put(&mut d, 8, &self.n16((o.block / 512) as u16));
        put(&mut d, 10, &self.n16(o.bonus.1.len() as u16));
        put(&mut d, 16, &self.n64(o.blocks.len().saturating_sub(1) as u64));
        for (i, p) in row.iter().enumerate() {
            put(&mut d, 64 + i * 128, &self.many(p));
        }
        put(&mut d, 64 + o.pointers * 128, &o.bonus.1);
        let mut end = 64 + o.pointers * 128 + o.bonus.1.len();
        if let Some(s) = o.spill {
            d[7] = 4;
            let p = self.write(&s, 44, 0, META);
            let at = d.len() - 128;
            put(&mut d, at, &self.many(&p));
            end += 128;
        }
        assert!(end <= d.len());
        d
    }

    /// A small table of names.
    fn small_table(&self, names: &[(String, u64)]) -> Vec<u8> {
        let mut b = vec![0; ((names.len() + 1) * 64).next_multiple_of(512)];
        put(&mut b, 0, &self.n64((1 << 63) + 3));
        for (i, (name, v)) in names.iter().enumerate() {
            // a free entry in the middle
            let at = 64 + if i == 0 { 0 } else { i * 64 };
            put(&mut b, at, &self.n64(*v));
            put(&mut b, at + 14, name.as_bytes());
        }
        b
    }

    /// A large table of names with leaves of `1 << shift` bytes. `outside`: the table of the leaves has its own blocks.
    fn large_table(&self, names: &[(Vec<u8>, u8, Vec<u8>)], shift: u32, outside: bool) -> Vec<u8> {
        let size = 1usize << shift;
        let count = (size - size / 16) / 24 - 2;
        let mut leaves: Vec<Vec<u8>> = Vec::new();
        let mut used = count;
        for (name, width, value) in names {
            let name = [&name[..], &[0]].concat();
            let need = 1 + name.len().div_ceil(21) + value.len().div_ceil(21);
            if used + need > count {
                let mut l = vec![0; size];
                put(&mut l, 0, &self.n64(1 << 63));
                put(&mut l, 24, &self.n32(0x2AB_1EAF));
                (0..count).for_each(|c| l[48 + size / 16 + c * 24] = 253);
                leaves.push(l);
                used = 0;
            }
            let l = leaves.last_mut().unwrap();
            let place = |c: usize| 48 + size / 16 + c * 24;
            let mut array = |l: &mut Vec<u8>, b: &[u8]| {
                let first = used;
                for (i, part) in b.chunks(21).enumerate() {
                    let at = place(used);
                    l[at] = 251;
                    put(l, at + 1, part);
                    let last = (i + 1) * 21 >= b.len();
                    put(l, at + 22, &self.n16(if last { 0xffff } else { used as u16 + 1 }));
                    used += 1;
                }
                first as u16
            };
            let (n, v) = (array(l, &name), array(l, value));
            let at = place(used);
            used += 1;
            (l[at], l[at + 1]) = (252, *width);
            put(l, at + 4, &self.n16(n));
            put(l, at + 6, &self.n16(name.len() as u16));
            put(l, at + 8, &self.n16(v));
            put(l, at + 10, &self.n16((value.len() / usize::from(*width)) as u16));
            let have = if self.o.big { u16::from_be_bytes([l[30], l[31]]) } else { u16::from_le_bytes([l[30], l[31]]) };
            put(l, 30, &self.n16(have + 1));
        }
        let words = size / 8;
        // each leaf has at least two places
        let slots = (leaves.len() * 2).next_power_of_two().max(if outside { words * 2 } else { 1 });
        let blocks = if outside { slots / words } else { 0 };
        let mut out = vec![0; size * (1 + blocks)];
        for (at, v) in [(0, (1 << 63) + 1), (8, 0x2_F52A_B2AB), (16, u64::from(outside)), (24, blocks as u64), (32, u64::from(slots.trailing_zeros())), (64, leaves.len() as u64), (72, names.len() as u64)] {
            put(&mut out, at, &self.n64(v));
        }
        let start = if outside { size } else { size / 2 };
        assert!(outside || slots <= words / 2);
        for s in 0..slots {
            put(&mut out, start + s * 8, &self.n64((1 + blocks + s * leaves.len() / slots) as u64));
        }
        leaves.iter().for_each(|l| out.extend(l));
        out
    }

    /// A set of objects: its head.
    fn objects(&mut self, kind: u64, list: BTreeMap<u64, Vec<u8>>, log: Pointer, encrypted: bool) -> Pointer {
        let last = list.iter().map(|(n, d)| *n as usize + d.len() / 512).max().unwrap();
        let mut all = vec![0; (last * 512).next_multiple_of(16 << 10)];
        for (n, d) in list {
            put(&mut all, n as usize * 512, &d);
        }
        let mut o = Object::new(10, 16 << 10, &all, META);
        // small blocks of pointers, so the list of objects has levels
        (o.shift, o.pointers) = (if self.o.modern { 12 } else { 14 }, if self.o.modern { 1 } else { 3 });
        let d = self.object(o);
        let mut head = vec![0; if self.o.modern { 4096 } else { 1024 }];
        put(&mut head, 0, &d);
        put(&mut head, 528, &self.many(&log));
        put(&mut head, 704, &self.n64(kind));
        self.write(&head, 11, 0, How { copies: 3, encrypted, ..META })
    }

    /// One block of the log with one record.
    fn log(&mut self) -> Pointer {
        let new = self.o.modern;
        let at = self.space(8192);
        let mut b = vec![0; 8192];
        let (chain, record) = if new { (0, 184) } else { (8192 - 184, 0) };
        put(&mut b, chain + 136, &self.n64(if new { 184 + 64 } else { 64 }));
        put(&mut b, record, &self.many(&[9, 64, TXG + 1, 7]));
        let id = [11, 22, 33, 1];
        let big = self.o.big;
        let covered = if new { 4096 } else { 8192 };
        seal(&mut b[..covered], chain + 144, id, big, |b| if new { fletcher4(b, big) } else { fletcher2(b, big) });
        put(&mut self.data, FIRST + at, &b);
        let mut p = HOLE;
        (p[0], p[1], p[10]) = (16, at as u64 / 512, TXG + 1);
        p[6] = 15 | 15 << 16 | OFF << 32 | if new { 9 } else { 5 } << 40 | 9 << 48 | u64::from(!big) << 63;
        p[12..16].copy_from_slice(&id);
        p
    }
}

/// The attributes of a file, as system attributes or as a znode. `second`: a part is in the spill block.
fn attributes(p: &Pool, mode: u64, size: u64, link: &str, second: bool) -> ((u8, Vec<u8>), Option<Vec<u8>>) {
    let times = [TIME + 1, 0, TIME, 5, TIME + 2, 0, TIME - 9, 0];
    if !p.o.modern {
        let mut b = p.many(&times);
        b.extend(p.many(&[4, mode, size, 3, 1]));
        b.resize(264, 0);
        b.extend(link.as_bytes());
        return ((17, b), None);
    }
    let head = |layout: u16, header: u16, own: &[u16]| {
        let mut b = p.n32(0x2F_505A).to_vec();
        b.extend(p.n16(layout | header / 8 << 10));
        own.iter().for_each(|n| b.extend(p.n16(*n)));
        pad(&b, usize::from(header))
    };
    if second {
        // 3: a long attribute with its own length, then the mode. 4: the size and the times
        let mut a = head(3, 8, &[13]);
        a.extend(pad(b"some long one", 16));
        a.extend(p.many(&[mode]));
        let mut s = head(4, 8, &[]);
        s.extend(p.many(&[size]));
        s.extend(p.many(&times));
        return ((44, a), Some(pad(&s, 512)));
    }
    let mut b = head(if link.is_empty() { 2 } else { 5 }, 8, if link.is_empty() { &[] } else { &[1] });
    if !link.is_empty() {
        put(&mut b, 6, &p.n16(link.len() as u16));
    }
    b.extend(p.many(&[mode, size, 4, 0, 0]));
    b.extend(p.many(&times));
    b.extend(link.as_bytes());
    ((44, b), None)
}

/// One dataset while it grows.
struct Set {
    objects: BTreeMap<u64, Vec<u8>>,
    next: u64,
}
impl Set {
    fn add(&mut self, d: Vec<u8>) -> u64 {
        let n = self.next;
        // a large head takes the next places too, and it starts at a multiple of its size
        let size = d.len() as u64 / 512;
        let n = n.next_multiple_of(size);
        self.next = n + size;
        self.objects.insert(n, d);
        n
    }
    fn file(&mut self, p: &mut Pool, data: &[u8], block: usize, how: How, change: impl FnOnce(&mut Object)) -> u64 {
        let mut o = Object::new(19, block, data, how);
        (o.bonus, o.spill) = attributes(p, 0o100644, data.len() as u64, "", false);
        change(&mut o);
        let d = p.object(o);
        self.add(d)
    }
    fn folder(&mut self, p: &mut Pool, names: &[(&str, u64, u64)]) -> u64 {
        let list: Vec<(String, u64)> = names.iter().map(|(n, k, v)| (n.to_string(), k << 60 | v)).collect();
        let b = p.small_table(&list);
        let mut o = Object::new(20, b.len(), &b, META);
        (o.bonus, o.spill) = attributes(p, 0o40755, names.len() as u64 + 2, "", false);
        let d = p.object(o);
        self.add(d)
    }
    /// The objects that each file system has, and the head of the set.
    fn end(mut self, p: &mut Pool, top: u64, log: bool, encrypted: bool) -> Pointer {
        let mut names = vec![("ROOT".to_string(), top), ("VERSION".to_string(), if p.o.modern { 5 } else { 3 }), ("DELETE_QUEUE".to_string(), 0)];
        if p.o.modern {
            let registry: Vec<(String, u64)> = [("ZPL_ATIME", 0, 16), ("ZPL_MTIME", 1, 16), ("ZPL_CTIME", 2, 16), ("ZPL_CRTIME", 3, 16), ("ZPL_GEN", 4, 8), ("ZPL_MODE", 5, 8), ("ZPL_SIZE", 6, 8), ("ZPL_UID", 12, 8), ("ZPL_GID", 13, 8), ("ZPL_SYMLINK", 17, 0), ("ZPL_DXATTR", 20, 0)]
                .iter()
                .map(|(n, a, l)| (n.to_string(), a | l << 24))
                .collect();
            let b = p.small_table(&registry);
            let registry = p.object(Object::new(46, b.len(), &b, META));
            let registry = self.add(registry);
            let be = |v: &[u16]| v.iter().flat_map(|n| n.to_be_bytes()).collect::<Vec<u8>>();
            let layouts = [("2", vec![5u16, 6, 4, 12, 13, 0, 1, 2, 3]), ("3", vec![20, 5]), ("4", vec![6, 0, 1, 2, 3]), ("5", vec![5, 6, 4, 12, 13, 0, 1, 2, 3, 17])];
            let layouts: Vec<(Vec<u8>, u8, Vec<u8>)> = layouts.iter().map(|(n, v)| (n.as_bytes().to_vec(), 2, be(v))).collect();
            let b = p.large_table(&layouts, 14, false);
            let layouts = p.object(Object::new(47, 16 << 10, &b, META));
            let layouts = self.add(layouts);
            let b = p.small_table(&[("REGISTRY".into(), registry), ("LAYOUTS".into(), layouts)]);
            let master = p.object(Object::new(45, b.len(), &b, META));
            names.push(("SA_ATTRS".into(), self.add(master)));
        }
        let b = p.small_table(&names);
        let master = p.object(Object::new(21, b.len(), &b, META));
        self.objects.insert(1, master);
        let log = if log { p.log() } else { HOLE };
        p.objects(2, self.objects, log, encrypted)
    }
}
fn set() -> Set {
    Set { objects: BTreeMap::new(), next: 2 }
}

/// Text that each compression makes shorter.
fn text(seed: u64, len: usize) -> Vec<u8> {
    let r = content(seed, 64);
    (0..len).map(|i| if i / 40 % 3 == 0 { 0 } else { r[(i / 7 * 5 + i % 7) % 64] | 1 }).collect()
}

struct Xdr(Vec<u8>);
impl Xdr {
    fn n(&mut self, v: u32) {
        self.0.extend(v.to_be_bytes());
    }
    fn text(&mut self, s: &str) {
        self.n(s.len() as u32);
        self.0.extend(pad(s.as_bytes(), s.len().next_multiple_of(4)));
    }
    fn pair(&mut self, name: &str, kind: u32, count: u32, value: &[u8]) {
        let at = self.0.len();
        self.n(0);
        self.n(64);
        self.text(name);
        self.n(kind);
        self.n(count);
        self.0.extend(value);
        let size = (self.0.len() - at) as u32;
        put(&mut self.0, at, &size.to_be_bytes());
    }
}
enum V<'a> {
    N(u64),
    S(&'a str),
    L(Vec<Vec<u8>>),
    /// A list as one value.
    One(Vec<u8>),
    Yes,
}
fn list(items: &[(&str, V)]) -> Vec<u8> {
    let mut x = Xdr(Vec::new());
    x.n(0);
    x.n(1);
    for (name, v) in items {
        match v {
            V::N(n) => x.pair(name, 8, 1, &n.to_be_bytes()),
            V::S(s) => {
                let mut t = Xdr(Vec::new());
                t.text(s);
                x.pair(name, 9, 1, &t.0);
            }
            V::One(l) => x.pair(name, 19, 1, l),
            V::L(l) => x.pair(name, 20, l.len() as u32, &l.concat()),
            V::Yes => x.pair(name, 1, 0, &[]),
        }
    }
    x.n(0);
    x.n(0);
    x.0
}

pub fn build(o: Options) -> Built {
    let size = [14usize, 28, 48][o.shift.saturating_sub(11).min(2) as usize] << 20;
    let mut p = Pool { data: vec![0; size + 12345], o: o.clone(), next: 0, meta: Vec::new(), places: BTreeMap::new() };
    let p = &mut p;
    let (mut files, mut folders): (Vec<(String, Vec<u8>)>, Vec<String>) = (Vec::new(), Vec::new());
    let mut first = set();
    let mut names: Vec<(String, u64, u64)> = Vec::new();
    let mut add = |names: &mut Vec<(String, u64, u64)>, name: &str, data: Vec<u8>, n: u64| {
        names.push((name.into(), 8, n));
        files.push((format!("/{name}"), data));
    };

    // the simple files
    let n = first.file(p, b"", 512, DATA, |o| o.blocks = vec![None]);
    add(&mut names, "empty", vec![], n);
    let data = b"hello from zfs\n".to_vec();
    let n = first.file(p, &data, 512, How { embed: o.modern, pack: if o.modern { LZ4 } else { OFF }, ..DATA }, |_| {});
    add(&mut names, "small.txt", data, n);
    let data = content(3, 5 * 16384 - 77);
    p.places.insert("plain.bin", FIRST + p.next);
    let n = first.file(p, &data, 16 << 10, DATA, |_| {});
    add(&mut names, "plain.bin", data, n);
    // each compression
    let mut methods = vec![(LZJB, "lzjb.bin"), (GZIP, "gzip.bin"), (ZLE, "zle.bin")];
    if o.modern {
        methods.extend([(LZ4, "lz4.bin"), (ZSTD, "zstd.bin")]);
    }
    for (i, (pack, name)) in methods.iter().enumerate() {
        let data = text(20 + i as u64, 3 * 32768 - 1000);
        let n = first.file(p, &data, 32 << 10, How { pack: *pack, ..DATA }, |_| {});
        add(&mut names, name, data, n);
    }
    // each checksum
    let mut sums = vec![(FLETCHER2, "fletcher2.bin"), (SHA256, "sha256.bin"), (OFF, "nosum.bin")];
    if o.modern {
        sums.extend([(SHA512, "sha512.bin"), (BLAKE3, "blake3.bin")]);
    }
    for (i, (sum, name)) in sums.iter().enumerate() {
        let data = content(40 + i as u64, 2 * 8192 + 100);
        p.places.insert(name, FIRST + p.next);
        let n = first.file(p, &data, 8 << 10, How { sum: *sum, ..DATA }, |_| {});
        add(&mut names, name, data, n);
    }
    // holes: in the middle of a block of pointers, a whole block of pointers, and at the end
    let mut data = vec![0; 700 * 512 + 9];
    let used = [0, 3, 4, 40, 300, 639];
    used.iter().for_each(|b| data[b * 512..b * 512 + 512].copy_from_slice(&content(60 + *b as u64, 512)));
    let n = first.file(p, &data, 512, DATA, |o| {
        (0..o.blocks.len()).filter(|b| !used.contains(b)).for_each(|b| o.blocks[b] = None);
        // the object ends before the size of the file
        o.blocks.truncate(640);
        o.shift = if o.bonus.0 == 44 { 12 } else { 10 };
    });
    add(&mut names, "sparse.bin", data, n);
    // more levels of pointers
    let data = content(70, 200 * 512);
    let n = first.file(p, &data, 512, DATA, |o| (o.shift, o.pointers) = if o.bonus.0 == 44 { (12, 1) } else { (10, 1) });
    add(&mut names, "levels.bin", data, n);
    // a block in pieces, and one whose first copy is wrong
    let gang = 16usize << o.shift;
    let data = content(71, gang + 50);
    let n = first.file(p, &data, gang, How { gang: true, ..DATA }, |_| {});
    add(&mut names, "gang.bin", data, n);
    let data = content(72, 4096);
    let n = first.file(p, &data, 4096, How { bad_first: true, copies: 2, ..DATA }, |_| {});
    add(&mut names, "copies.bin", data, n);
    if o.modern {
        // a large head of 1024 bytes, and attributes in the spill block
        let data = content(73, 3000);
        let n = first.file(p, &data, 4096, DATA, |o| o.slots = 2);
        add(&mut names, "large head.bin", data, n);
        let data = content(74, 3000);
        let (bonus, spill) = attributes(p, 0o100600, 3000, "", true);
        let n = first.file(p, &data, 4096, DATA, |o| (o.bonus, o.spill) = (bonus, spill));
        add(&mut names, "spill.bin", data, n);
    }
    // a link, a pipe and a second name
    for (name, mode, kind) in [("link", 0o120777, 10), ("pipe", 0o10600, 1)] {
        let (bonus, _) = attributes(p, mode, 9, if kind == 10 { "small.txt" } else { "" }, false);
        let n = first.file(p, b"", 512, DATA, |o| (o.bonus, o.blocks) = (bonus, vec![None]));
        names.push((name.into(), kind, n));
        files.push((format!("/{name}"), Vec::new()));
    }

    // a folder with many names, long and not ASCII
    let mut many = Vec::new();
    for i in 0..o.many {
        let name = match i {
            0 => "Grüße – 日本語.txt".to_string(),
            1 => "x".repeat(255),
            2 if o.modern => "ü".repeat(500),
            _ => format!("file number {i:04}.txt"),
        };
        let data = format!("content {i}").into_bytes();
        let n = first.file(p, &data, 512, DATA, |_| {});
        many.push((name.clone().into_bytes(), 8, (8 << 60 | n).to_be_bytes().to_vec()));
        files.push((format!("/Folder/many/{name}"), data));
    }
    let shift = if o.modern { 12 } else { 14 };
    let b = p.large_table(&many, shift, o.modern);
    let mut many = Object::new(20, 1 << shift, &b, META);
    many.bonus = attributes(p, 0o40755, 702, "", false).0;
    let d = p.object(many);
    let many = first.add(d);
    let data = b"deep".to_vec();
    let deep = first.file(p, &data, 512, DATA, |_| {});
    files.push(("/Folder/inner/deep.txt".into(), data));
    let inner = first.folder(p, &[("deep.txt", 8, deep), ("again.txt", 8, deep)]);
    let folder = first.folder(p, &[("many", 4, many), ("inner", 4, inner)]);
    names.push(("Folder".into(), 4, folder));
    folders.extend(["/Folder", "/Folder/many", "/Folder/inner"].map(String::from));

    // other datasets
    let mut pool = set();
    let mut children = Vec::new();
    if o.datasets {
        let mount = first.folder(p, &[]);
        let deep = first.file(p, b"deep", 512, DATA, |_| {});
        let full = first.folder(p, &[("deep.txt", 8, deep)]);
        names.extend([("home".to_string(), 4, mount), ("data".to_string(), 4, full)]);
        files.push(("/data/deep.txt".into(), b"deep".to_vec()));
        folders.extend(["/home", "/data", "/data (2)", "/home/user", "/locked", "/locked/in"].map(String::from));
        let mut one = |pool: &mut Set, p: &mut Pool, path: &str, kind: &str, below: &[(String, u64)]| -> u64 {
            let mut s = set();
            let data = format!("the file of {path}").into_bytes();
            let n = s.file(p, &data, 512, DATA, |_| {});
            let top = s.folder(p, &[("file.txt", 8, n)]);
            let head = match kind {
                "volume" => p.objects(3, s.objects, HOLE, false),
                _ => s.end(p, top, false, kind == "encrypted"),
            };
            if kind.is_empty() {
                files.push((format!("{path}/file.txt"), data));
            }
            dataset(pool, p, head, below)
        };
        let user = one(&mut pool, p, "/home/user", "", &[]);
        let home = one(&mut pool, p, "/home", "", &[("user".into(), user)]);
        let data = one(&mut pool, p, "/data (2)", "", &[]);
        let secret = one(&mut pool, p, "/secret", "encrypted", &[]);
        let volume = one(&mut pool, p, "/volume", "volume", &[]);
        let inside = one(&mut pool, p, "/locked/in", "", &[]);
        let locked = one(&mut pool, p, "/locked", "encrypted", &[("in".into(), inside)]);
        children = [("home", home), ("data", data), ("secret", secret), ("volume", volume), ("locked", locked), ("$ORIGIN", 9999)].map(|(n, v)| (n.to_string(), v)).to_vec();
    }
    if o.other_sum != FLETCHER4 {
        let mut s = set();
        let n = s.file(p, b"x", 512, DATA, |_| {});
        let top = s.folder(p, &[("file.txt", 8, n)]);
        let mut head = s.end(p, top, false, false);
        head[6] = head[6] & !(0xff << 40) | o.other_sum << 40;
        children.push(("other".into(), dataset(&mut pool, p, head, &[])));
    }
    let list_of: Vec<(&str, u64, u64)> = names.iter().map(|(n, k, v)| (n.as_str(), *k, *v)).collect();
    let top = first.folder(p, &list_of);
    let head = first.end(p, top, o.log, o.encrypted);
    let root = dataset(&mut pool, p, head, &children);

    // the objects of the pool
    let device = |id: u64, kind: &str, role: &str| {
        let mut v = vec![("type", V::S(kind)), ("id", V::N(id)), ("guid", V::N(77 + id)), ("ashift", V::N(u64::from(o.shift))), ("asize", V::N(8 << 20)), ("is_log", V::N(u64::from(role == "log")))];
        if role == "special" {
            v.push(("alloc_bias", V::S("special")));
        }
        if kind == "mirror" || kind == "raidz" {
            v.push(("children", V::L((0..2).map(|i| list(&[("type", V::S("disk")), ("id", V::N(i)), ("guid", V::N(770 + i))])).collect())));
        }
        list(&v)
    };
    let mut devices = vec![device(0, o.device, "")];
    devices.extend(o.more.map(|(kind, role)| device(1, kind, role)));
    let config = [&[1, 1, 0, 0][..], &list(&[("name", V::S("tank")), ("vdev_tree", V::One(list(&[("type", V::S("root")), ("children", V::L(devices.clone()))])))])].concat();
    let mut c = Object::new(3, 16 << 10, &config, META);
    c.bonus = (4, p.n64(config.len() as u64).to_vec());
    let c = p.object(c);
    let c = pool.add(c);
    let mut table = vec![(b"root_dataset".to_vec(), 8, root.to_be_bytes().to_vec()), (b"config".to_vec(), 8, c.to_be_bytes().to_vec())];
    if o.modern {
        let mut f: Vec<(String, u64)> = ["com.delphix:embedded_data", "org.openzfs:blake3"].iter().chain(o.features).map(|n| (n.to_string(), 1)).collect();
        f.push(("com.delphix:some future".into(), 0));
        let b = p.small_table(&f);
        let f = p.object(Object::new(0xC4, b.len(), &b, META));
        table.push((b"features_for_read".to_vec(), 8, pool.add(f).to_be_bytes().to_vec()));
        table.push((b"org.illumos:checksum_salt".to_vec(), 1, SALT.to_vec()));
    }
    let b = p.large_table(&table, 14, false);
    let d = p.object(Object::new(1, 16 << 10, &b, META));
    pool.objects.insert(1, d);
    let state = p.objects(1, pool.objects, HOLE, false);

    // the labels
    let mut label = vec![
        ("version", V::N(if o.modern { 5000 } else { 8 })),
        ("name", V::S("tank")),
        ("state", V::N(1)),
        ("txg", V::N(TXG)),
        ("pool_guid", V::N(5)),
        ("guid", V::N(77)),
        ("vdev_tree", V::One(devices[0].clone())),
    ];
    if o.modern {
        label.push(("vdev_children", V::N(devices.len() as u64)));
        label.push(("features_for_read", V::One(list(&[("com.delphix:hole_birth", V::Yes), ("com.delphix:embedded_data", V::Yes)]))));
    }
    let label = [&[1, u8::from(!o.big), 0, 0][..], &list(&label)].concat();
    let mut meta = p.meta.clone();
    for at in [0, LABEL, size - 2 * LABEL, size - LABEL] {
        put(&mut p.data, at + (16 << 10), &label);
        meta.push(((at + (16 << 10)) as u64, label.len() as u64));
        // the newest uberblock, and one from a time before the pool had files
        let shift = o.shift.clamp(10, 13);
        for (slot, txg, bp) in [(TXG as usize % (131072 >> shift), TXG, state), (3, TXG - 1, HOLE)] {
            let place = at + (128 << 10) + (slot << shift);
            let head = p.many(&[0xba_b10c, if o.modern { 5000 } else { 8 }, txg, 82, TIME]);
            put(&mut p.data, place, &head);
            let root = p.many(&bp);
            put(&mut p.data, place + 40, &root);
            meta.push((place as u64, 168));
        }
    }
    let big = o.big;
    let shift = o.shift;
    seal_labels(&mut p.data, big, shift);
    let image = Image { data: std::mem::take(&mut p.data), meta, files, folders, deleted: Vec::new(), cluster: 1 << shift };
    Built { image, places: std::mem::take(&mut p.places) }
}

/// Adds a dataset with its folder to the objects of the pool. Gives the number of the folder.
fn dataset(pool: &mut Set, p: &mut Pool, head: Pointer, children: &[(String, u64)]) -> u64 {
    let list: Vec<(String, u64)> = children.to_vec();
    let b = p.small_table(&list);
    let names = p.object(Object::new(13, b.len(), &b, META));
    let names = pool.add(names);
    let mut b = p.many(&[0; 16]);
    b.extend(p.many(&head));
    b.resize(320, 0);
    let mut o = Object::new(16, 512, &[], META);
    o.bonus = (16, b);
    o.blocks = vec![None];
    let d = p.object(o);
    let set = pool.add(d);
    let mut o = Object::new(12, 512, &[], META);
    o.bonus = (12, pad(&p.many(&[TIME, set, 0, 0, names]), 256));
    o.blocks = vec![None];
    let d = p.object(o);
    pool.add(d)
}

fn seal_labels(data: &mut [u8], big: bool, shift: u32) {
    let end = data.len() / LABEL * LABEL;
    for at in [0, LABEL, end - 2 * LABEL, end - LABEL] {
        let config = at + (16 << 10);
        seal(&mut data[config..at + (128 << 10)], (112 << 10) - 40, [config as u64, 0, 0, 0], big, sha256);
        let step = 1 << shift.clamp(10, 13);
        for place in (at + (128 << 10)..at + LABEL).step_by(step) {
            if data[place..place + 8] != [0; 8] {
                seal(&mut data[place..place + step], step - 40, [place as u64, 0, 0, 0], big, sha256);
            }
        }
    }
}

/// Makes the checksums of the changed labels and uberblocks right again (little-endian, sectors of 4096 bytes).
pub fn fix(p: &mut Patched) {
    let end = p.base.len() / LABEL * LABEL;
    let labels = [0, LABEL, end - 2 * LABEL, end - LABEL];
    let mut areas = std::collections::BTreeSet::new();
    for at in p.patches.keys() {
        let Some(l) = labels.iter().find(|l| (**l..**l + LABEL).contains(&(*at as usize))) else { continue };
        let inside = *at as usize - l;
        if (16 << 10..128 << 10).contains(&inside) {
            areas.insert((l + (16 << 10), 112 << 10));
        } else if inside >= 128 << 10 {
            areas.insert((l + inside / 4096 * 4096, 4096));
        }
    }
    for (at, len) in areas {
        let mut b = p.base[at..at + len].to_vec();
        for (k, v) in p.patches.range(at as u64..(at + len) as u64) {
            b[*k as usize - at] = *v;
        }
        seal(&mut b, len - 40, [at as u64, 0, 0, 0], false, sha256);
        p.patches.extend((len - 40..len).map(|i| ((at + i) as u64, b[i])));
    }
}
