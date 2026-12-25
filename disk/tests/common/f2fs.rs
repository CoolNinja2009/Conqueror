//! Builds F2FS volumes from the description of the format. `Options` has the variants. The writers of LZ4 and LZO are small and simple.
#![allow(dead_code)]
use std::collections::BTreeMap;

use crate::common::{content, p16, p32, p64, put, Image};

const MAGIC: u32 = 0xF2F5_2010;
const CP: usize = 512;
const NAT: usize = 2560;
const MAIN: usize = 4096;
const SEGMENTS: usize = 4;
const NEW: u32 = u32::MAX;
const PACKED: u32 = u32::MAX - 1;

#[derive(Clone, Copy)]
pub struct Options {
    pub block: usize,
    /// Extra attributes, inode checksums, creation times and compression.
    pub extra: bool,
    pub compact: bool,
    pub closed: bool,
    pub payload: usize,
    pub large_bitmap: bool,
    /// The newer pack has a damaged end, so the older one counts.
    pub torn: bool,
    /// The names in the large folder.
    pub names: u32,
}
pub const PLAIN: Options = Options { block: 4096, extra: false, compact: true, closed: true, payload: 0, large_bitmap: false, torn: false, names: 500 };
pub const FULL: Options = Options { extra: true, ..PLAIN };

pub fn crc(seed: u32, data: &[u8]) -> u32 {
    static TABLE: std::sync::OnceLock<[u32; 256]> = std::sync::OnceLock::new();
    let table = TABLE.get_or_init(|| std::array::from_fn(|i| (0..8).fold(i as u32, |c, _| if c & 1 != 0 { 0xEDB8_8320 ^ (c >> 1) } else { c >> 1 })));
    data.iter().fold(seed, |c, b| table[usize::from(c as u8 ^ b)] ^ (c >> 8))
}

pub struct Builder {
    o: Options,
    pub data: Vec<u8>,
    next: usize,
    nid: u32,
    nat: Vec<(u32, u32, u32)>,
    pub meta: Vec<(u64, u64)>,
}

struct New {
    ino: u32,
    mode: u16,
    size: u64,
    inline: u8,
    /// (method, log of the blocks in a cluster)
    packing: Option<(u8, u8)>,
}

impl Builder {
    fn block(&mut self, data: &[u8]) -> u32 {
        // a hole after each fourth block, so files are in pieces
        self.next += 1 + usize::from(self.next % 4 == 3);
        let at = self.next;
        assert!(at < MAIN + SEGMENTS * 512, "the volume is full");
        put(&mut self.data, at * self.o.block, data);
        at as u32
    }

    fn number(&mut self) -> u32 {
        self.nid += 1;
        // nodes in more than one block of the table
        if self.nid == 40 {
            self.nid = (self.o.block / 9) as u32 + 7;
        }
        self.nid
    }

    fn node(&mut self, nid: u32, ino: u32, mut b: Vec<u8>) {
        let bs = self.o.block;
        p32(&mut b, bs - 24, nid);
        p32(&mut b, bs - 20, ino);
        p64(&mut b, bs - 12, 11);
        if nid == ino && self.o.extra {
            let seed = crc(!0, &[7; 16]);
            p32(&mut b, 368, 0);
            let sum = crc(crc(crc(seed, &ino.to_le_bytes()), &b[68..72]), &b);
            p32(&mut b, 368, sum);
        }
        let at = self.block(&b);
        self.nat.push((nid, ino, at));
        self.meta.push((u64::from(at) * bs as u64, bs as u64));
    }

    fn head(&self, n: &New) -> (Vec<u8>, usize, usize) {
        let mut b = vec![0; self.o.block];
        let extra = self.o.extra;
        p16(&mut b, 0, n.mode);
        b[3] = n.inline | if extra { 0x20 } else { 0 };
        p32(&mut b, 12, 1);
        p64(&mut b, 16, n.size);
        p64(&mut b, 24, 1);
        p64(&mut b, 32, 1_700_000_001);
        p64(&mut b, 40, 1_700_000_002);
        p64(&mut b, 48, 1_700_000_000);
        p32(&mut b, 68, 0x1234 + n.ino);
        let mut words = 0;
        let mut xattr = if n.inline & 5 != 0 { 50 } else { 0 };
        if extra {
            words = 9;
            // the size of the attributes is free with this feature
            xattr = if n.inline & 1 != 0 { 37 } else { 0 };
            p16(&mut b, 360, 36);
            p16(&mut b, 362, xattr as u16);
            p64(&mut b, 372, 1_600_000_000);
            if let Some((method, log)) = n.packing {
                p32(&mut b, 80, 4);
                b[392] = method;
                b[393] = log;
                b[394] = 1;
            }
        }
        // the end of the addresses has attributes
        let all = (self.o.block - 360 - 44) / 4;
        for w in 0..xattr {
            p32(&mut b, 360 + (all - w - 1) * 4, 0xF2F5_2011);
        }
        (b, 360 + words * 4, all - words - xattr)
    }

    /// Writes an inode with the blocks of a file: block of the file -> place.
    fn mapped(&mut self, n: New, map: &BTreeMap<u64, u32>) {
        let bs = self.o.block;
        let (mut b, from, mut direct) = self.head(&n);
        let (mut per, ids) = ((bs - 24) / 4, (bs - 24) as u64 / 4);
        if let Some((_, log)) = n.packing {
            direct = direct >> log << log;
            per = per >> log << log;
        }
        let per = per as u64;
        // the tree of nodes: the place in it -> node
        let mut nodes: BTreeMap<Vec<u64>, Vec<u8>> = BTreeMap::new();
        for (block, place) in map {
            if *block < direct as u64 {
                p32(&mut b, from + *block as usize * 4, *place);
                continue;
            }
            let r = block - direct as u64;
            let path = if r < 2 * per {
                vec![r / per]
            } else if r - 2 * per < 2 * ids * per {
                let r = r - 2 * per;
                vec![2 + r / (ids * per), r / per % ids]
            } else {
                let r = r - 2 * per - 2 * ids * per;
                vec![4, r / (ids * per), r / per % ids]
            };
            p32(nodes.entry(path).or_insert_with(|| vec![0; bs]), (r % per) as usize * 4, *place);
        }
        while let Some(path) = nodes.keys().max_by_key(|p| p.len()).cloned() {
            let node = nodes.remove(&path).unwrap();
            let nid = self.number();
            self.node(nid, n.ino, node);
            let (last, up) = path.split_last().unwrap();
            if up.is_empty() {
                p32(&mut b, bs - 44 + *last as usize * 4, nid);
            } else {
                p32(nodes.entry(up.to_vec()).or_insert_with(|| vec![0; bs]), *last as usize * 4, nid);
            }
        }
        self.node(n.ino, n.ino, b);
    }

    pub fn file(&mut self, blocks: &[(u64, Vec<u8>)], size: u64) -> u32 {
        let ino = self.number();
        let mut map = BTreeMap::new();
        for (n, d) in blocks {
            let place = if d.is_empty() { NEW } else { self.block(d) };
            map.insert(*n, place);
        }
        self.mapped(New { ino, mode: 0o100644, size, inline: 1, packing: None }, &map);
        ino
    }

    fn inline(&mut self, mode: u16, text: &[u8]) -> u32 {
        let ino = self.number();
        let (mut b, from, room) = self.head(&New { ino, mode, size: text.len() as u64, inline: 2 | 8 | 1, packing: None });
        assert!(text.len() <= (room - 1) * 4);
        put(&mut b, from + 4, text);
        self.node(ino, ino, b);
        ino
    }

    /// A compressed file. A cluster that does not get smaller is plain, and a cluster of zeros is a hole.
    fn packed(&mut self, method: u8, log: u8, data: &[u8]) -> u32 {
        let (ino, bs) = (self.number(), self.o.block);
        let blocks = 1 << log;
        let mut map = BTreeMap::new();
        for (c, part) in data.chunks(blocks * bs).enumerate() {
            let first = (c * blocks) as u64;
            if part.iter().all(|b| *b == 0) {
                continue;
            }
            let mut whole = part.to_vec();
            whole.resize(blocks * bs, 0);
            let small = pack(method, &whole);
            if small.len() + 24 <= (blocks - 1) * bs {
                let mut d = vec![0; 24];
                p32(&mut d, 0, small.len() as u32);
                p32(&mut d, 4, crc(MAGIC, &small));
                d.extend(small);
                map.insert(first, PACKED);
                let used = d.len().div_ceil(bs);
                for n in 1..blocks {
                    let place = if n <= used { self.block(&d[(n - 1) * bs..(n * bs).min(d.len())]) } else if n % 2 == 0 { NEW } else { 0 };
                    map.insert(first + n as u64, place);
                }
            } else {
                for (n, d) in part.chunks(bs).enumerate() {
                    let place = self.block(d);
                    map.insert(first + n as u64, place);
                }
            }
        }
        self.mapped(New { ino, mode: 0o100600, size: data.len() as u64, inline: 0, packing: Some((method, log)) }, &map);
        ino
    }

    fn folder(&mut self, ino: u32, names: &[(&str, u32)], inline: bool) {
        let bs = self.o.block;
        let mut list = vec![(".", ino), ("..", 3)];
        list.extend(names);
        if inline {
            let (mut b, from, room) = self.head(&New { ino, mode: 0o040755, size: 3488, inline: 4, packing: None });
            let rest = entries(&mut b[from + 4..from + room * 4], &list);
            assert!(rest.is_empty());
            return self.node(ino, ino, b);
        }
        // level n has 2^n buckets of two blocks. A name goes to its bucket of the first level with space, so there are holes.
        let mut buckets: BTreeMap<u64, Vec<(&str, u32)>> = BTreeMap::new();
        let most = bs * 8 / 153 / 2 - 40;
        for e in list {
            let hash = u64::from(crc(1, e.0.as_bytes()));
            let block = (0..).map(|level: u32| ((1u64 << level) - 1) * 2 + hash % (1 << level) * 2).flat_map(|b| [b, b + 1]).find(|b| buckets.get(b).is_none_or(|l| l.len() < most)).unwrap();
            buckets.entry(block).or_default().push(e);
        }
        let mut map = BTreeMap::new();
        for (n, list) in &buckets {
            let mut b = vec![0; bs];
            assert!(entries(&mut b, list).is_empty());
            let place = self.block(&b);
            self.meta.push((u64::from(place) * bs as u64, bs as u64));
            map.insert(*n, place);
        }
        // a reserved block without content
        let end = buckets.keys().last().unwrap() + 2;
        map.insert(end - 1, NEW);
        self.mapped(New { ino, mode: 0o040755, size: end * bs as u64, inline: 0, packing: None }, &map);
    }

    pub fn finish(mut self) -> (Vec<u8>, Vec<(u64, u64)>) {
        let (bs, o) = (self.o.block, self.o);
        let features = if o.extra { 0x20 | 0x8 | 0x40 | 0x100 | 0x2000 } else { 0 } | 0x800;
        let blocks = MAIN + SEGMENTS * 512;
        let mut s = vec![0; 3072];
        for (at, v) in [(0, MAGIC as usize), (8, 9), (12, bs.trailing_zeros() as usize - 9), (16, bs.trailing_zeros() as usize), (20, 9), (24, 1), (28, 1), (32, 3068), (36, blocks), (44, SEGMENTS), (48, 7 + SEGMENTS), (52, 2), (56, 2), (60, 2), (64, 1), (68, SEGMENTS), (72, CP), (76, CP), (80, 1536), (84, NAT), (88, 3584), (92, MAIN), (96, 3), (100, 1), (104, 2), (1664, o.payload), (2180, features)] {
            p32(&mut s, at, v as u32);
        }
        put(&mut s, 108, &[7; 16]);
        put(&mut s, 124, &crate::common::utf16("Flash Größe"));
        fix_super(&mut s);
        put(&mut self.data, 1024, &s);
        put(&mut self.data, bs + 1024, &s);

        // the table: the second block of it is in its second place, and the first place has old values
        let each = bs / 9;
        let mut journal = Vec::new();
        for (n, (nid, ino, place)) in self.nat.iter().enumerate() {
            let mut e = vec![0; 9];
            let row = (*nid as usize / each, *nid as usize % each * 9);
            if n % 9 == 1 && journal.len() < 38 {
                // the table is old for these, and the journal is right
                p32(&mut e, 1, *ino);
                p32(&mut e, 5, MAIN as u32);
                journal.push((*nid, *ino, *place));
            } else {
                p32(&mut e, 1, *ino);
                p32(&mut e, 5, *place);
            }
            let first = (NAT + row.0) * bs + row.1;
            let at = if row.0 == 1 { first + 512 * bs } else { first };
            put(&mut self.data, at, &e);
            if row.0 == 1 {
                p32(&mut e, 5, MAIN as u32 + 1);
                put(&mut self.data, first, &e);
            }
        }
        assert!(!journal.is_empty());
        // pack 1 has version 10. Pack 2 has version 11, or it is torn.
        for (pack, version) in [(0, 10u64), (1, 11)] {
            let good = (pack == 1) != o.torn;
            let start = 1 + o.payload;
            let sums = if o.compact { 1 } else { 3 } + if o.closed { 3 } else { 0 };
            let total = start + sums + 1;
            let mut c = vec![0; bs * (1 + o.payload)];
            p64(&mut c, 0, version);
            let flags = u32::from(o.closed) | if o.compact { 4 } else { 0 } | if o.large_bitmap { 0x400 } else { 0 };
            for (at, v) in [(132, flags as usize), (136, total), (140, start), (144, self.nat.len()), (148, self.nat.len()), (156, 64), (160, 64)] {
                p32(&mut c, at, v as u32);
            }
            let bitmap = if o.large_bitmap { 196 } else if o.payload > 0 { 192 } else { 192 + 64 };
            // the bit of block 1. A wrong place of the bitmap or order of the bits gives old nodes.
            c[bitmap] = if good { 0x40 } else { 0 };
            c[192 + if o.payload > 0 || o.large_bitmap { 64 + 4 } else { 0 }] |= 0x01;
            p32(&mut c, 164, if o.large_bitmap { 192 } else { bs as u32 - 4 });
            fix_checkpoint(&mut c[..bs]);
            let at = (CP + pack * 512) * bs;
            put(&mut self.data, at, &c);
            let mut tail = c[..bs].to_vec();
            if pack == 1 && o.torn {
                p64(&mut tail, 0, 9);
                fix_checkpoint(&mut tail);
            }
            put(&mut self.data, at + (total - 1) * bs, &tail);
            let j = at + start * bs + if o.compact { 0 } else { bs / 8 * 7 };
            let journal: &[(u32, u32, u32)] = if good { &journal } else { &[(3, 3, MAIN as u32)] };
            p16(&mut self.data, j, journal.len() as u16);
            for (n, e) in journal.iter().enumerate() {
                p32(&mut self.data, j + 2 + n * 13, e.0);
                p32(&mut self.data, j + 2 + n * 13 + 5, e.1);
                p32(&mut self.data, j + 2 + n * 13 + 9, e.2);
            }
            self.meta.push((at as u64, 260));
            self.meta.push((j as u64, 40));
        }
        self.meta.push((1024, 110));
        self.meta.push(((NAT * bs) as u64, 1200));
        (self.data, self.meta)
    }
}

pub fn fix_super(s: &mut [u8]) {
    let sum = crc(MAGIC, &s[..3068]);
    p32(s, 3068, sum);
}

/// The checksum of a checkpoint block.
pub fn fix_checkpoint(c: &mut [u8]) {
    let at = u32::from_le_bytes(c[164..168].try_into().unwrap()) as usize;
    if at + 4 <= c.len() {
        let sum = crc(crc(MAGIC, &c[..at]), &c[at + 4..]);
        p32(c, at, sum);
    }
}

/// Writes names into a block of a folder. It gives back the names without a place.
fn entries<'a>(b: &mut [u8], names: &[(&'a str, u32)]) -> Vec<(&'a str, u32)> {
    let count = b.len() * 8 / (19 * 8 + 1);
    let (texts, records) = (b.len() - count * 8, b.len() - count * 19);
    let mut n = 0;
    let mut rest = Vec::new();
    for (i, (name, ino)) in names.iter().enumerate() {
        let slots = name.len().div_ceil(8);
        if n + slots > count {
            rest.push((*name, *ino));
            continue;
        }
        p32(b, records + n * 11, crc(1, name.as_bytes()));
        p32(b, records + n * 11 + 4, *ino);
        p16(b, records + n * 11 + 8, name.len() as u16);
        put(b, texts + n * 8, name.as_bytes());
        for s in n..n + slots {
            b[s / 8] |= 1 << (s % 8);
        }
        n += slots;
        // a deleted name keeps its bytes, but not its bits
        if i == 1 && n < count {
            p32(b, records + n * 11 + 4, 77);
            p16(b, records + n * 11 + 8, 4);
            put(b, texts + n * 8, b"gone");
            n += 1;
        }
    }
    rest
}

/// Text that packs well.
pub fn prose(seed: u64, len: usize) -> Vec<u8> {
    let mut out = Vec::new();
    let r = content(seed, len / 8 + 64);
    let mut n = 0;
    while out.len() < len {
        n += 1;
        match r[n % r.len()] % 5 {
            0 => out.extend_from_slice(&r[n % 32..n % 32 + 7]),
            1 => out.extend(std::iter::repeat_n(0, usize::from(r[(n + 1) % r.len()]) * 9)),
            2 => out.extend(std::iter::repeat_n(b'x', 20)),
            _ => out.extend(format!("line {} of the text, ", n % 90).bytes()),
        }
    }
    out.truncate(len);
    out
}

pub fn pack(method: u8, data: &[u8]) -> Vec<u8> {
    match method {
        2 => zstd::stream::encode_all(data, 3).unwrap(),
        1 => lz4(data),
        _ => lzo(data, method == 3),
    }
}

/// The copies in the data: (literals before it, distance, length). The last one has no copy. Literals are 0 or more than 3.
fn copies(data: &[u8], far: usize, tail: usize) -> Vec<(usize, usize, usize)> {
    let mut last = std::collections::HashMap::new();
    let (mut at, mut from) = (0, 0);
    let mut out = Vec::new();
    while at + 4 + tail <= data.len() {
        let key: [u8; 4] = data[at..at + 4].try_into().unwrap();
        let old = last.insert(key, at);
        if let Some(old) = old.filter(|o| at - o <= far && (at == from || at - from > 3)) {
            let most = data.len() - tail - at;
            let len = (4..most).find(|n| data[old + n] != data[at + n]).unwrap_or(most);
            out.push((at - from, at - old, len));
            at += len;
            from = at;
        } else {
            at += 1;
        }
    }
    out.push((data.len() - from, 0, 0));
    out
}

pub fn lz4(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut at = 0;
    for (lits, distance, len) in copies(data, 65535, 12) {
        let m = len.saturating_sub(4);
        out.push((lits.min(15) << 4 | m.min(15)) as u8);
        let long = |out: &mut Vec<u8>, n: usize| {
            if n >= 15 {
                out.extend(std::iter::repeat_n(255, (n - 15) / 255));
                out.push(((n - 15) % 255) as u8);
            }
        };
        long(&mut out, lits);
        out.extend_from_slice(&data[at..at + lits]);
        at += lits + len;
        if distance > 0 {
            out.extend_from_slice(&(distance as u16).to_le_bytes());
            long(&mut out, m);
        }
    }
    out
}

/// LZO1X with the instructions for long literals and for copies in 16 KiB, and runs of zeros in the version with RLE.
pub fn lzo(data: &[u8], runs: bool) -> Vec<u8> {
    let mut out = if runs { vec![17, 1] } else { Vec::new() };
    let mut at = 0;
    let long = |out: &mut Vec<u8>, base: u8, mask: usize, n: usize| {
        if n <= mask {
            out.push(base | n as u8);
        } else {
            out.push(base);
            let n = n - mask;
            out.extend(std::iter::repeat_n(0, (n - 1) / 255));
            out.push(((n - 1) % 255 + 1) as u8);
        }
    };
    // the place of the two bits with the count of literals after a copy
    let mut bits: Option<usize> = None;
    for (lits, distance, len) in copies(data, 16384, 0) {
        match (lits, bits) {
            (0, _) => {}
            (1..=3, Some(b)) => out[b] |= lits as u8,
            (1..=3, None) => out.push(17 + lits as u8),
            _ => long(&mut out, 0, 15, lits - 3),
        }
        out.extend_from_slice(&data[at..at + lits]);
        at += lits;
        let mut rest = len;
        while rest > 0 {
            if runs && rest >= 4 && data[at..at + rest].iter().all(|b| *b == 0) {
                // the copy after this one must have 4 bytes or more
                let n = if rest <= 2051 { rest } else { 2051.min(rest - 4) };
                out.push(0x18 | ((n - 4) & 7) as u8);
                bits = Some(out.len());
                out.extend_from_slice(&[0xfc, 0xff, ((n - 4) >> 3) as u8]);
                (at, rest) = (at + n, rest - n);
                continue;
            }
            long(&mut out, 32, 31, rest - 2);
            bits = Some(out.len());
            out.extend_from_slice(&(((distance - 1) << 2) as u16).to_le_bytes());
            (at, rest) = (at + rest, 0);
        }
    }
    out.extend_from_slice(&[17, 0, 0]);
    out
}

pub fn start(o: Options) -> Builder {
    Builder { o, data: vec![0; (MAIN + SEGMENTS * 512) * o.block], next: MAIN + 2, nid: 3, nat: Vec::new(), meta: Vec::new() }
}

/// A volume with one of each kind of file.
pub fn build(o: Options) -> Image {
    let bs = o.block;
    let mut b = start(o);
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let mut root: Vec<(String, u32)> = Vec::new();
    let mut add = |files: &mut Vec<(String, Vec<u8>)>, name: &str, ino: u32, data: Vec<u8>| {
        files.push((format!("/{name}"), data));
        root.push((name.into(), ino));
    };
    let ino = b.file(&[], 0);
    add(&mut files, "empty.txt", ino, Vec::new());
    let small = content(1, 777);
    let ino_small = b.inline(0o100644, &small);
    add(&mut files, "small.txt", ino_small, small);

    let data = content(2, 9 * bs + 100);
    let parts: Vec<(u64, Vec<u8>)> = data.chunks(bs).enumerate().map(|(n, d)| (n as u64, d.to_vec())).collect();
    let ino = b.file(&parts, data.len() as u64);
    add(&mut files, "blocks.bin", ino, data);
    // holes, reserved blocks, and an end after the last block
    let mut data = content(3, 12 * bs + 5);
    for n in [0, 3, 4, 7, 10, 11] {
        data[n * bs..(n + 1) * bs].fill(0);
    }
    let parts: Vec<(u64, Vec<u8>)> = [1, 2, 5, 6, 8, 9, 12].iter().map(|n| (*n as u64, data[n * bs..((n + 1) * bs).min(data.len())].to_vec())).chain([(7, Vec::new()), (3, Vec::new())]).collect();
    let ino = b.file(&parts, data.len() as u64);
    add(&mut files, "sparse.bin", ino, data);
    // the last address of the inode and the first of a direct node
    let direct = b.head(&New { ino: 1, mode: 0, size: 0, inline: 1, packing: None }).2;
    let mut data = vec![0; (direct + 3) * bs];
    let parts: Vec<(u64, Vec<u8>)> = [direct - 1, direct, direct + 2].iter().map(|n| (*n as u64, content(*n as u64, bs))).collect();
    for (n, d) in &parts {
        put(&mut data, *n as usize * bs, d);
    }
    let ino = b.file(&parts, data.len() as u64);
    add(&mut files, "nodes.bin", ino, data);

    if o.extra {
        for (method, name) in [(0, "lzo.bin"), (1, "lz4.bin"), (2, "zstd.bin"), (3, "lzorle.bin")] {
            // small clusters, a cluster that does not pack, a hole, and a short end
            let mut data = prose(u64::from(method) + 20, 16 * bs);
            put(&mut data, 4 * bs, &content(9, 4 * bs));
            data[8 * bs..12 * bs].fill(0);
            data.truncate(13 * bs + 321);
            let ino = b.packed(method, 2, &data);
            add(&mut files, name, ino, data);
        }
        let mut data = prose(30, 40 * bs + 9);
        // a cluster in a direct node
        let far = 920 / 16 * 16 * bs;
        if bs == 4096 {
            data.resize(far, 0);
            data.extend(prose(31, 17 * bs));
        }
        let ino = b.packed(2, 4, &data);
        add(&mut files, "far.zst", ino, data);
    }
    let (inner, deep) = (b.number(), b.number());
    let text = "Ünïcode, 日本".as_bytes().to_vec();
    let ino = b.inline(0o100644, &text);
    files.push(("/Folder/Ordner/ünïcödé 日本 with a long name.txt".into(), text));
    b.folder(deep, &[("ünïcödé 日本 with a long name.txt", ino)], true);
    b.folder(inner, &[("Ordner", deep)], true);
    let many = b.number();
    let mut names = Vec::new();
    for n in 0..o.names {
        let text = format!("text {n}").into_bytes();
        let ino = b.inline(0o100600, &text);
        let name = format!("{n:03}{}", "-name".repeat(n as usize % 5));
        files.push((format!("/many/{name}"), text));
        names.push((name, ino));
    }
    let list: Vec<(&str, u32)> = names.iter().map(|n| (n.0.as_str(), n.1)).collect();
    b.folder(many, &list, false);
    let link = b.inline(0o120777, b"small.txt");
    let pipe = b.inline(0o010644, b"");
    files.push(("/link".into(), Vec::new()));
    files.push(("/pipe".into(), Vec::new()));
    let mut all: Vec<(&str, u32)> = root.iter().map(|n| (n.0.as_str(), n.1)).collect();
    all.extend([("link", link), ("pipe", pipe), ("again.txt", ino_small), ("Folder", inner), ("many", many)]);
    b.folder(3, &all, false);
    let (data, meta) = b.finish();
    Image { data, meta, files, folders: vec!["/Folder".into(), "/Folder/Ordner".into(), "/many".into()], deleted: Vec::new(), cluster: bs as u64 }
}

/// A volume with one file whose blocks are at each kind of place in the tree of nodes: the image, and the blocks.
pub fn build_far() -> (Vec<u8>, u64, Vec<(u64, Vec<u8>)>) {
    let mut b = start(PLAIN);
    let d = b.head(&New { ino: 1, mode: 0, size: 0, inline: 1, packing: None }).2 as u64;
    let (n, one) = (1018, 1018 * 1018);
    let places = [0, d - 1, d, d + n - 1, d + n, d + 2 * n - 1, d + 2 * n, d + 2 * n + one - 1, d + 2 * n + one, d + 2 * n + 2 * one - 1, d + 2 * n + 2 * one, d + 2 * n + 2 * one + 5 * one + 7 * n + 9];
    let blocks: Vec<(u64, Vec<u8>)> = places.iter().map(|p| (*p, content(p + 5, 4096))).collect();
    let size = (places[11] + 1) * 4096;
    let ino = b.file(&blocks, size);
    // the journal has some nodes, so there must be enough of them
    let other = b.inline(0o100644, b"other");
    b.folder(3, &[("far.bin", ino), ("other", other)], false);
    (b.finish().0, size, blocks)
}

/// A volume with a file and a folder that are encrypted.
pub fn build_encrypted() -> Vec<u8> {
    let mut b = start(PLAIN);
    let mut list = Vec::new();
    for n in 0..20 {
        list.push((format!("plain {n}"), b.inline(0o100644, b"open")));
    }
    let (dir, file) = (b.number(), b.number());
    let secret = |b: &mut Builder, ino: u32, mode: u16, inline: u8, names: Option<&[(&str, u32)]>| {
        let (mut n, from, room) = b.head(&New { ino, mode, size: 4096, inline, packing: None });
        n[2] = 4;
        if let Some(names) = names {
            entries(&mut n[from + 4..from + room * 4], names);
        }
        b.node(ino, ino, n);
    };
    secret(&mut b, file, 0o100644, 1, None);
    secret(&mut b, dir, 0o040755, 4, Some(&[(".", dir), ("..", 3), ("\u{1}\u{2}\u{3}/x", file)]));
    let mut all: Vec<(&str, u32)> = list.iter().map(|n| (n.0.as_str(), n.1)).collect();
    all.push(("secret", dir));
    b.folder(3, &all, false);
    b.finish().0
}
