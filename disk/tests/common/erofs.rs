//! Makes small EROFS images from the on-disk format: each layout, each form of the map of a compressed file, each compression.
use std::io::Write;

use conqueror_disk::dev::Dev;

use super::*;

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Form {
    Full,
    /// Indexes of 4 bytes, or of 2 bytes where they fit.
    Compact(bool),
    /// Records of 4, 8, 16 or 32 bytes.
    Records(usize),
}
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Method {
    Lz4,
    Lzma,
    Deflate,
    Zstd,
}

#[derive(Clone, Copy, Debug)]
pub struct Make {
    /// The logarithm of the block size.
    pub bits: u32,
    /// The index of a file is for this number of blocks (as a logarithm).
    pub cluster: u32,
    pub form: Form,
    pub method: Method,
    /// Clusters of more than one block.
    pub large: bool,
    /// Without it, the streams start at the start of a block.
    pub padding: bool,
    pub inline_end: bool,
    pub fragments: bool,
    /// Extended inodes.
    pub long: bool,
    /// The inodes are in the metadata box.
    pub boxed: bool,
    /// The chunks are on a second device, which is in the same image.
    pub device: bool,
}
impl Default for Make {
    fn default() -> Make {
        Make { bits: 12, cluster: 0, form: Form::Full, method: Method::Lz4, large: false, padding: true, inline_end: false, fragments: false, long: false, boxed: false, device: false }
    }
}

const NO_BLOCK: u32 = u32::MAX;

/// Content that a compression makes smaller, with parts that no compression makes smaller.
pub fn mixed(seed: u64, len: usize) -> Vec<u8> {
    let mut r = Rng(seed * 2 + 1);
    let mut out = Vec::with_capacity(len + 64);
    while out.len() < len {
        for _ in 0..300 {
            out.extend_from_slice([&b"liquid "[..], b"glass ", b"folder ", b"of the ", b"drive\n", b"0123 "][r.below(6) as usize]);
            if r.below(20) == 0 {
                out.extend_from_slice(&r.next().to_le_bytes());
            }
        }
        if r.below(3) == 0 {
            out.extend(content(r.next() >> 8, 5000));
        }
    }
    out.truncate(len);
    out
}

/// A simple LZ4 block: the last match of each 4 bytes.
pub fn lz4(data: &[u8]) -> Vec<u8> {
    let mut last = std::collections::HashMap::new();
    let mut out = Vec::new();
    let (mut at, mut from) = (0, 0);
    let long = |out: &mut Vec<u8>, mut n: usize| {
        while n >= 255 {
            out.push(255);
            n -= 255;
        }
        out.push(n as u8);
    };
    let mut emit = |literals: &[u8], pair: Option<(usize, usize)>| {
        let m = pair.map_or(0, |p| p.1 - 4);
        out.push((literals.len().min(15) << 4 | m.min(15)) as u8);
        if literals.len() >= 15 {
            long(&mut out, literals.len() - 15);
        }
        out.extend_from_slice(literals);
        if let Some((distance, _)) = pair {
            out.extend_from_slice(&(distance as u16).to_le_bytes());
            if m >= 15 {
                long(&mut out, m - 15);
            }
        }
    };
    // the format wants literals at the end
    while at + 12 < data.len() {
        let key: [u8; 4] = data[at..at + 4].try_into().unwrap();
        if let Some(old) = last.insert(key, at).filter(|o| at - o < 65536) {
            let mut n = 4;
            while at + n + 5 < data.len() && data[old + n] == data[at + n] {
                n += 1;
            }
            emit(&data[from..at], Some((at - old, n)));
            at += n;
            from = at;
        } else {
            at += 1;
        }
    }
    emit(&data[from..], None);
    out
}

pub fn pack(method: Method, data: &[u8]) -> Vec<u8> {
    match method {
        Method::Lz4 => lz4(data),
        Method::Lzma => {
            let mut out = vec![0; data.len() * 2 + 100];
            let (read, written) = lzma_rust2::MicroLzmaEncoder::new(&lzma_rust2::LzmaOptions::with_preset(6)).unwrap().compress_prefix(data, &mut out).unwrap();
            assert_eq!(read as usize, data.len());
            out.truncate(written as usize);
            out
        }
        Method::Deflate => {
            let mut w = flate2::write::DeflateEncoder::new(Vec::new(), flate2::Compression::best());
            w.write_all(data).unwrap();
            w.finish().unwrap()
        }
        Method::Zstd => zstd::encode_all(data, 6).unwrap(),
    }
}

/// CRC-32C, one bit at a time and without the last inversion.
fn crc(data: &[u8]) -> u32 {
    let mut c = 0x5045_B54Au32;
    for b in data {
        c ^= u32::from(*b);
        for _ in 0..8 {
            c = if c & 1 == 1 { c >> 1 ^ 0x82F6_3B78 } else { c >> 1 };
        }
    }
    c
}

/// Makes the checksum of a changed superblock right again.
pub fn fix(p: &mut Patched) {
    let mut head = vec![0; 1024];
    p.read_at(1024, &mut head).unwrap();
    let bs = 1u64 << head[12].clamp(9, 16);
    let len = if bs > 1024 { bs - 1024 } else { bs };
    let mut b = vec![0; len as usize];
    if p.read_at(1024, &mut b).is_ok() {
        for (i, v) in crc(&b[8..]).to_le_bytes().into_iter().enumerate() {
            p.patches.insert(1028 + i as u64, v);
        }
    }
}

/// How a file is on the disk.
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum How {
    Flat,
    Inline,
    /// The kind of the table (0: 4 bytes, 1: 8 bytes, 2: 8 bytes with 48 bits). Chunks of two blocks.
    Chunks(u8),
    Packed,
}

struct Extent {
    at: usize,
    size: usize,
    /// None: the content is not compressed. The number selects one of the two methods.
    method: Option<usize>,
    /// The first byte and the length on the disk, or the inline data.
    place: u64,
    length: u64,
    inline: Option<Vec<u8>>,
    hole: bool,
    part: bool,
}

pub struct Builder {
    m: Make,
    bs: usize,
    data: Vec<u8>,
    meta: Vec<u8>,
    /// The ends of files.
    packed: Vec<u8>,
    device_start: usize,
}

const TIME: i64 = 1_700_000_000;

impl Builder {
    fn new(m: Make) -> Builder {
        let bs = 1 << m.bits;
        // the superblock, then the data. The first blocks of data are never at 0
        let mut b = Builder { m, bs, data: vec![0; 4096usize.next_multiple_of(bs)], meta: Vec::new(), packed: Vec::new(), device_start: 0 };
        b.device_start = b.data.len();
        // the top folder gets its inode at the end
        b.meta.resize(128, 0);
        b
    }
    fn align(&mut self) -> u64 {
        self.data.resize(self.data.len().next_multiple_of(self.bs), 0);
        self.data.len() as u64
    }
    fn blocks(&mut self, d: &[u8]) -> u32 {
        let at = self.align();
        self.data.extend_from_slice(d);
        self.align();
        (at >> self.m.bits) as u32
    }

    /// Writes an inode with what comes after it. The result is its number, without the bit of the metadata box.
    fn inode(&mut self, mode: u16, size: usize, layout: u16, value: u32, tail: &[u8], one_block: bool) -> u64 {
        let long = self.m.long;
        let own = if long { 64 } else { 32 };
        // one of these places is good when the tail is short enough. Without this check the loop has no end
        assert!(!one_block || (0..self.bs).step_by(32).any(|at| (at + own + 16) % self.bs + tail.len() <= self.bs), "a tail of {} bytes never fits", tail.len());
        loop {
            self.meta.resize(self.meta.len().next_multiple_of(32), 0);
            let at = self.meta.len();
            // an attribute area, which the reader must skip. It is 12 + 4 bytes
            let end = at + own + 16;
            if one_block && end % self.bs + tail.len() > self.bs {
                self.meta.push(0);
                continue;
            }
            let mut i = vec![0; own + 16];
            p16(&mut i, 0, u16::from(long) | layout << 1);
            p16(&mut i, 2, 2);
            p16(&mut i, 4, mode);
            p32(&mut i, 16, value);
            if long {
                p64(&mut i, 8, size as u64);
                p64(&mut i, 32, TIME as u64);
                p32(&mut i, 44, 1);
            } else {
                p16(&mut i, 6, 1);
                p32(&mut i, 8, size as u32);
                p32(&mut i, 12, 1000);
            }
            i[own..].fill(0xAB);
            self.meta.extend_from_slice(&i);
            self.meta.extend_from_slice(tail);
            return at as u64 / 32;
        }
    }

    fn file(&mut self, d: &[u8], how: How) -> u64 {
        let mode = 0o100_644;
        match how {
            _ if d.is_empty() => self.inode(mode, 0, 0, NO_BLOCK, &[], false),
            How::Flat => {
                let b = self.blocks(d);
                self.inode(mode, d.len(), 0, b, &[], false)
            }
            How::Inline => {
                let body = (d.len() - 1) / self.bs * self.bs;
                // a whole block does not fit after an inode: the real tools make such a file flat
                if d.len() - body > self.bs / 2 {
                    return self.file(d, How::Flat);
                }
                let b = if body > 0 { self.blocks(&d[..body]) } else { NO_BLOCK };
                self.inode(mode, d.len(), 2, b, &d[body..], true)
            }
            How::Chunks(kind) => {
                let mut table = Vec::new();
                for c in d.chunks(self.bs * 2) {
                    let hole = c.iter().all(|b| *b == 0);
                    let mut b = if hole { NO_BLOCK } else { self.blocks(c) };
                    if kind == 0 {
                        table.extend_from_slice(&b.to_le_bytes());
                        continue;
                    }
                    if self.m.device && !hole {
                        b -= (self.device_start / self.bs) as u32;
                    }
                    table.extend_from_slice(&(if hole { u16::MAX } else { 0u16 }).to_le_bytes());
                    table.extend_from_slice(&u16::from(self.m.device).to_le_bytes());
                    table.extend_from_slice(&b.to_le_bytes());
                }
                self.inode(mode, d.len(), 4, 1 | u32::from(kind > 0) << 5 | u32::from(kind == 2) << 6, &table, false)
            }
            // a file with less than two whole clusters has no place for the count of the blocks
            How::Packed if !matches!(self.m.form, Form::Records(_)) && self.m.cluster > 0 && d.len() > self.bs && d.len() < self.bs * 2 << self.m.cluster => self.file(d, How::Flat),
            How::Packed => self.compressed(mode, d),
        }
    }

    fn methods(&self) -> [Method; 2] {
        // the old form without the padding is for LZ4 only
        [self.m.method, if self.m.method == Method::Lz4 && self.m.padding { Method::Deflate } else { Method::Lz4 }]
    }

    /// Cuts the content into extents and writes their blocks.
    fn extents(&mut self, d: &[u8], tight: bool) -> Vec<Extent> {
        let cluster = self.bs << self.m.cluster;
        let mut r = Rng(d.len() as u64 + 7);
        let mut out = Vec::new();
        let mut at = 0;
        let methods = self.methods();
        while at < d.len() {
            let left = d.len() - at;
            // a record of 4 or 8 bytes is for one cluster
            let whole = matches!(self.m.form, Form::Records(4 | 8));
            let mut size = if whole { cluster.min(left) } else { (cluster + r.below(cluster as u64 * if self.m.large { 6 } else { 2 }) as usize).min(left) };
            if self.m.cluster > 0 && !matches!(self.m.form, Form::Records(_)) {
                // the count of blocks is in the index after the start, so an extent with more than one block has two indexes or more
                size = size.max(cluster * 2).min(left);
                if left - size < cluster * 2 {
                    size = left;
                }
            }
            let zeros = d[at..at + size].iter().all(|b| *b == 0);
            let index = r.below(2) as usize;
            let stream = pack(methods[index], &d[at..at + size]);
            let mut blocks = stream.len().div_ceil(self.bs);
            let mut e = Extent { at, size, method: Some(index), place: 0, length: 0, inline: None, hole: false, part: false };
            if zeros && matches!(self.m.form, Form::Full | Form::Records(_)) {
                e.hole = true;
            } else if blocks * self.bs >= size || !self.m.large && blocks > 1 {
                // as it is. The part goes to the end of a cluster at most, so each cluster of the index has one start
                size = if whole { size } else { cluster.min(left) };
                e.size = size;
                e.method = None;
                if self.m.fragments && !matches!(self.m.form, Form::Records(_)) {
                    // interlaced: the content goes round the end of the block
                    size = self.bs.min(left);
                    e.size = size;
                    let mut b = vec![0; self.bs];
                    for (i, v) in d[at..at + size].iter().enumerate() {
                        b[(at + i) % self.bs] = *v;
                    }
                    e.place = u64::from(self.blocks(&b)) * self.bs as u64;
                    e.length = self.bs as u64;
                } else if tight {
                    e.place = self.data.len() as u64;
                    self.data.extend_from_slice(&d[at..at + size]);
                    e.length = size as u64;
                } else {
                    e.place = u64::from(self.blocks(&d[at..at + size])) * self.bs as u64;
                    e.length = size.next_multiple_of(self.bs) as u64;
                }
            } else if tight {
                e.place = self.data.len() as u64;
                e.length = stream.len() as u64;
                self.data.extend_from_slice(&stream);
            } else {
                blocks = blocks.max(1);
                let mut b = vec![0; blocks * self.bs];
                let to = if self.m.padding { b.len() - stream.len() } else { 0 };
                put(&mut b, to, &stream);
                e.place = u64::from(self.blocks(&b)) * self.bs as u64;
                e.length = b.len() as u64;
            }
            at += size;
            out.push(e);
        }
        out
    }

    fn compressed(&mut self, mode: u16, all: &[u8]) -> u64 {
        let (m, bs) = (self.m, self.bs);
        let bits = m.bits + m.cluster;
        let records = matches!(m.form, Form::Records(_));
        let mut head = vec![0u8; 8];
        let mut flags = 0u16;
        let mut fragment = None;
        if m.fragments && all.len() > 100 && all.len() < bs * 2 {
            // a short file is in the packed file as a whole
            p64(&mut head, 0, self.packed.len() as u64 | 1 << 63);
            self.packed.extend_from_slice(all);
            return self.inode(mode, all.len(), if m.form == Form::Full || records { 1 } else { 3 }, 0, &head, false);
        }
        if m.fragments && !records {
            flags |= 0x10;
        }
        let mut list = self.extents(all, matches!(m.form, Form::Records(16 | 32 | 4)));
        let mut keep = all.len();
        if m.fragments && list.len() > 1 {
            // the last extent goes into the packed file
            keep = list.pop().unwrap().at;
            fragment = Some(self.packed.len());
            self.packed.extend_from_slice(&all[keep..]);
            flags |= 0x20;
        }
        let methods = self.methods().map(|k| k as u8);
        head[6] = methods[0] | methods[1] << 4;
        head[7] = m.cluster as u8;
        if let Form::Records(size) = m.form {
            return self.records(mode, all.len(), list, fragment, flags, size);
        }
        let mut inline = Vec::new();
        if m.inline_end && fragment.is_none() {
            let e = list.last_mut().unwrap();
            let stream = e.method.map(|k| pack(self.methods()[k], &all[e.at..])).filter(|s| s.len() < bs / 4);
            if let Some(stream) = stream {
                flags |= 8;
                p16(&mut head, 2, stream.len() as u16);
                inline = stream.clone();
                e.inline = Some(stream);
            }
        }
        if let Some(f) = fragment {
            p32(&mut head, 0, f as u32);
            list.push(Extent { at: keep, size: all.len() - keep, method: Some(0), place: 0, length: 0, inline: None, hole: false, part: false });
        }
        if m.large {
            flags |= 6;
        }
        // one index for each cluster: (kind, offset, block, blocks after a head, distances, flags)
        let count = all.len().div_ceil(1 << bits);
        let mut index: Vec<(u32, u32, u32, u16)> = Vec::new();
        for n in 0..count {
            let (from, to) = (n << bits, (n + 1) << bits);
            let next = list.partition_point(|e| e.at < from);
            let inside = Some(next).filter(|k| list.get(*k).is_some_and(|e| e.at < to));
            assert!(list.get(next + 1).is_none_or(|e| e.at >= to));
            if let Some(k) = inside {
                let e = &list[k];
                let kind = e.method.map_or(0, |k| [1, 3][k]);
                index.push((kind, (e.at - from) as u32, (e.place / bs as u64) as u32, u16::from(e.hole) << 14 | u16::from(e.part) << 15));
                continue;
            }
            if from >= all.len() {
                break;
            }
            let k = next - 1;
            let start = list[k].at >> bits;
            let next = list.get(k + 1).map_or(all.len(), |e| e.at) >> bits;
            let distance = (n - start) as u32;
            let first = if distance == 1 && m.large { 1 << 11 | (list[k].length / bs as u64) as u32 } else { distance };
            index.push((2, first, (next - n) as u32, 0));
        }
        // the real tools add a start at the end of the file when it is inside a cluster
        let end = all.len() % (1 << bits);
        if end != 0 && list.last().unwrap().at >> bits != count - 1 && list.last().unwrap().at + list.last().unwrap().size == all.len() {
            *index.last_mut().unwrap() = (0, end as u32, 0, 0);
        }
        let mut table = Vec::new();
        let layout = if m.form == Form::Full {
            table.resize(8, 0);
            for (kind, first, second, flag) in &index {
                let mut e = [0u8; 8];
                p16(&mut e, 0, *kind as u16 | flag);
                if *kind == 2 {
                    p16(&mut e, 4, *first as u16);
                    p16(&mut e, 6, *second as u16);
                } else {
                    p16(&mut e, 2, *first as u16);
                    p32(&mut e, 4, *second);
                }
                table.extend_from_slice(&e);
            }
            1
        } else {
            flags |= u16::from(m.form == Form::Compact(true));
            3
        };
        if layout == 3 {
            // the place of the packs decides how many have 4 bytes at the start, so the inode place must be known
            let own = if m.long { 64 } else { 32 };
            let start = self.meta.len().next_multiple_of(32) + own + 16;
            let start = start.next_multiple_of(8) + 8;
            let total = all.len().div_ceil(bs);
            let first = ((32 - start % 32) / 4) & 7;
            let two = if m.form == Form::Compact(true) && first < total { (total - first) / 16 * 16 } else { 0 };
            let low = bits.max(12);
            let mut n = 0;
            while n < index.len() {
                let (entries, size, width) = if n >= first && n < first + two { (16, 32, 14) } else { (2, 8, 16) };
                let mut b = vec![0u8; size];
                let part = &index[n..index.len().min(n + entries)];
                let mut base = None;
                let mut before = 0u32;
                for (i, (kind, first, second, _)) in part.iter().enumerate() {
                    let mut low_value = *first;
                    if *kind == 2 {
                        if first & 1 << 11 != 0 {
                            before += first & 0x7ff;
                        } else if i + 1 == entries {
                            low_value = *second;
                        }
                    } else {
                        // the block of the first start in the pack gives the base
                        if base.is_none() && *second != 0 {
                            base = Some(second.wrapping_sub(before + u32::from(!m.large)));
                        }
                        let counted = part.get(i + 1).is_some_and(|x| x.0 == 2 && x.1 & 1 << 11 != 0);
                        before += u32::from(!counted);
                    }
                    let v = u64::from(low_value | kind << low) << (i * width % 8);
                    for (k, x) in v.to_le_bytes().into_iter().enumerate().take_while(|x| i * width / 8 + x.0 < size - 4) {
                        b[i * width / 8 + k] |= x;
                    }
                }
                p32(&mut b, size - 4, base.unwrap_or(0));
                table.extend_from_slice(&b);
                n += entries;
            }
        }
        p16(&mut head, 4, flags);
        head.extend_from_slice(&table);
        let mut tail = head;
        if !inline.is_empty() {
            // the end of the file must be in one block. A step of 32 bytes does not change the packs of the index
            let own = if m.long { 64 } else { 32 };
            let place = |n: usize| (n.next_multiple_of(32) + own + 16 + tail.len()) % bs + inline.len() <= bs;
            let step = (0..bs).step_by(32).find(|s| place(self.meta.len() + s)).expect("a place for the end of the file");
            self.meta.resize(self.meta.len() + step, 0);
            tail.extend_from_slice(&inline);
        }
        self.inode(mode, all.len(), layout, 0, &tail, false)
    }

    fn records(&mut self, mode: u16, size: usize, list: Vec<Extent>, fragment: Option<usize>, mut flags: u16, record: usize) -> u64 {
        flags |= 1 | (record.trailing_zeros() as u16 - 2) << 1;
        let mut head = vec![0u8; 8];
        if record > 8 {
            p32(&mut head, 0, (list.len() + usize::from(fragment.is_some())) as u32);
        }
        p16(&mut head, 4, flags);
        if record <= 8 {
            head[7] = self.m.cluster as u8;
        }
        // records start at a multiple of their size
        let own = if self.m.long { 64 } else { 32 };
        let at = self.meta.len().next_multiple_of(32) + own + 16 + 8;
        head.resize(8 + at.next_multiple_of(record) - at, 0);
        if record == 4 {
            let first = list.iter().find(|e| !e.hole).map_or(0, |e| e.place);
            head.extend_from_slice(&first.to_le_bytes());
        }
        let methods = self.methods();
        for e in &list {
            let word = if e.hole { 0 } else { e.length as u32 | e.method.map_or(0, |k| methods[k] as u32 + 1) << 28 | u32::from(e.part) << 27 };
            let mut r = vec![0u8; record];
            p32(&mut r, 0, word);
            if record >= 8 {
                p32(&mut r, 4, e.place as u32);
            }
            if record >= 16 {
                p32(&mut r, 8, (e.place >> 32) as u32);
                p32(&mut r, 12, e.at as u32);
            }
            head.extend_from_slice(&r);
        }
        if let Some(f) = fragment {
            let mut r = vec![0u8; record];
            p32(&mut r, 0, f as u32);
            if record >= 16 {
                p32(&mut r, 12, list.iter().map(|e| e.size).sum::<usize>() as u32);
            }
            head.extend_from_slice(&r);
        }
        self.inode(mode, size, 1, 0, &head, false)
    }

    fn number(&self, n: u64) -> u64 {
        if self.m.boxed { n | 1 << 63 } else { n }
    }

    /// The blocks of a folder. The names are in the order of their bytes.
    fn names(&self, mut list: Vec<(Vec<u8>, u64, u8)>) -> Vec<u8> {
        list.sort();
        let mut out = Vec::new();
        let mut rest = &list[..];
        while !rest.is_empty() {
            let mut n = 0;
            let mut size = 0;
            while n < rest.len() && size + 12 + rest[n].0.len() <= self.bs {
                size += 12 + rest[n].0.len();
                n += 1;
            }
            let mut b = vec![0u8; self.bs];
            let mut at = n * 12;
            for (i, (name, nid, kind)) in rest[..n].iter().enumerate() {
                p64(&mut b, i * 12, *nid);
                p16(&mut b, i * 12 + 8, at as u16);
                b[i * 12 + 10] = *kind;
                put(&mut b, at, name);
                at += name.len();
            }
            rest = &rest[n..];
            if rest.is_empty() {
                b.truncate(at);
            }
            out.extend_from_slice(&b);
        }
        out
    }

    /// Writes a folder with this number of its own, or with a new one.
    fn folder(&mut self, mut list: Vec<(&str, u64, u8)>, flat: bool) -> u64 {
        list.extend([(".", 0, 2), ("..", 0, 2)]);
        let d = self.names(list.into_iter().map(|(n, i, k)| (n.as_bytes().to_vec(), i, k)).collect());
        let n = if flat {
            let b = self.blocks(&d);
            self.inode(0o040_755, d.len(), 0, b, &[], false)
        } else {
            let body = (d.len() - 1) / self.bs * self.bs;
            let b = if body > 0 { self.blocks(&d[..body]) } else { NO_BLOCK };
            self.inode(0o040_755, d.len(), 2, b, &d[body..], true)
        };
        self.number(n)
    }
}

pub fn build(m: Make) -> Image {
    build_with(m, None)
}

/// As `build`, with one more compressed file.
pub fn build_with(m: Make, more: Option<Vec<u8>>) -> Image {
    let mut b = Builder::new(m);
    let bs = b.bs;
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let mut top: Vec<(String, u64, u8)> = Vec::new();
    let mut zeros = mixed(3, bs * 40 + 77);
    zeros[bs * 8..bs * 24].fill(0);
    let hows = [How::Flat, How::Inline, How::Chunks(0), How::Chunks(1), How::Chunks(2), How::Packed];
    for how in hows {
        for (name, d) in [("empty", Vec::new()), ("small", b"a small file\n".to_vec()), ("block", mixed(1, bs)), ("middle", mixed(2, bs * 5 + 123)), ("zeros", zeros.clone()), ("large", mixed(4, bs * 90 + 1))] {
            // a device number is only in the table with 8 bytes, and the end of an inline file fits only when it is short
            let d = if how == How::Inline { d[..d.len() - d.len() % bs + (d.len() % bs).min(bs / 3)].to_vec() } else { d };
            let name = format!("{name} {how:?}.bin").replace(['(', ')'], "");
            let n = b.file(&d, how);
            top.push((name.clone(), b.number(n), 1));
            files.push((format!("/{name}"), d));
        }
    }
    if let Some(d) = more {
        let n = b.file(&d, How::Packed);
        top.push(("more.bin".into(), b.number(n), 1));
        files.push(("/more.bin".into(), d));
    }
    let n = b.inode(0o120_777, 4, 2, NO_BLOCK, b"home", true);
    top.push(("link".into(), b.number(n), 7));
    files.push(("/link".into(), Vec::new()));
    let n = b.inode(0o010_644, 0, 0, 0, &[], false);
    top.push(("pipe".into(), b.number(n), 5));
    files.push(("/pipe".into(), Vec::new()));
    // a second name
    let first = top[1].1;
    top.push(("z again.bin".into(), first, 1));
    let mut many = Vec::new();
    for i in 0..300 {
        let d = format!("file {i}\n").into_bytes();
        let n = b.file(&d, if i % 7 == 0 { How::Packed } else { How::Inline });
        many.push((format!("a file with a long name {i}.txt"), b.number(n), 1));
        files.push((format!("/deep/many/a file with a long name {i}.txt"), d));
    }
    let n = b.folder(many.iter().map(|m| (m.0.as_str(), m.1, m.2)).collect(), true);
    let word = "Füße 日本語 😀.txt";
    let one = b.file(b"names\n", How::Inline);
    files.push((format!("/deep/{word}"), b"names\n".to_vec()));
    let one = b.number(one);
    let n = b.folder(vec![("many", n, 2), (word, one, 1)], false);
    top.push(("deep".into(), n, 2));
    let list = top.iter().map(|t| (t.0.as_bytes().to_vec(), t.1, t.2)).chain([(b".".to_vec(), 0, 2), (b"..".to_vec(), 0, 2)]).collect();
    let d = b.names(list);
    let root = b.blocks(&d);

    // the packed file never has a fragment itself
    let mut packed = 0;
    if m.fragments {
        let d = std::mem::take(&mut b.packed);
        b.m.fragments = false;
        packed = b.file(&d, How::Packed);
        packed = b.number(packed);
    }
    // the top folder has the first inode
    let r = &mut b.meta[32..64];
    p16(r, 4, 0o040_755);
    p32(r, 8, d.len() as u32);
    p32(r, 16, root);

    let mut box_inode = 0;
    if m.boxed {
        let inodes = std::mem::take(&mut b.meta);
        let at = b.blocks(&inodes);
        b.meta.resize(64, 0);
        b.m.long = true;
        box_inode = b.inode(0o100_600, inodes.len(), 0, at, &[], false);
    }
    let meta_at = b.align() as usize;
    let mut data = std::mem::take(&mut b.data);
    data.extend_from_slice(&b.meta);
    data.resize(data.len().next_multiple_of(bs), 0);
    // the reader must not go past the real end
    let wide = m.boxed || matches!(m.form, Form::Records(_));
    let mut incompat = u32::from(m.padding) | 2 | 4 | 0x10;
    if m.fragments {
        incompat |= 0x20;
    }
    if m.device || m.large {
        incompat |= 8;
    }
    if wide {
        incompat |= 0x80;
    }
    if m.boxed {
        incompat |= 0x100;
    }
    let s = 1024;
    p32(&mut data, s, 0xE0F5_E1E2);
    p32(&mut data, s + 8, 1);
    data[s + 12] = m.bits as u8;
    data[s + 13] = u8::from(m.boxed);
    let number = b.number(1);
    if wide {
        p64(&mut data, s + 112, number);
    } else {
        p16(&mut data, s + 14, 1);
    }
    p64(&mut data, s + 16, files.len() as u64);
    p64(&mut data, s + 24, TIME as u64 - 1000);
    let blocks = (data.len() / bs) as u32;
    p32(&mut data, s + 36, blocks);
    p32(&mut data, s + 40, (meta_at / bs) as u32);
    put(&mut data, s + 64, b"small volume");
    p32(&mut data, s + 80, incompat);
    p16(&mut data, s + 84, 0xf);
    p64(&mut data, s + 96, packed);
    p64(&mut data, s + 128, box_inode);
    if m.device {
        p16(&mut data, s + 86, 1);
        p16(&mut data, s + 88, 20);
        let first = b.device_start / bs;
        p32(&mut data, 2560 + 64, blocks - first as u32);
        p32(&mut data, 2560 + 68, first as u32);
    }
    let len = if bs > 1024 { bs - 1024 } else { bs };
    let sum = crc(&data[s + 8..s + len]);
    p32(&mut data, s + 4, sum);
    let mut meta = vec![(1024, 144), (meta_at as u64, (data.len() - meta_at) as u64), (u64::from(root) * bs as u64, d.len() as u64)];
    if m.boxed {
        // the box is just before the metadata
        meta.push((meta_at as u64 - 60_000, 60_000));
    }
    Image { data, meta, files, folders: vec!["/deep".into(), "/deep/many".into()], deleted: Vec::new(), cluster: bs as u64 }
}
