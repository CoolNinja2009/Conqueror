//! Makes small SquashFS images from the on-disk format: versions 1 to 3 in both byte orders, and version 4 with each compression.
use std::io::Write;

use super::*;

#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Make {
    pub major: u16,
    pub minor: u16,
    pub big: bool,
    /// The number of the compression in version 4.
    pub method: u16,
    pub log: u16,
    /// The option for checks of the old versions: one more byte before each block of metadata.
    pub checks: bool,
    /// The metadata is not compressed, so that changed bytes reach the reader.
    pub plain: bool,
    /// The .xz streams use the filter for x86 programs.
    pub filter: bool,
}
impl Default for Make {
    fn default() -> Make {
        Make { major: 4, minor: 0, big: false, method: 1, log: 14, checks: false, plain: false, filter: false }
    }
}

/// Writes a bit field: a big-endian volume counts from the highest bit.
fn field(b: &mut [u8], big: bool, at: usize, count: usize, v: u64) {
    assert!(count == 64 || v < 1 << count, "{v} has more than {count} bits");
    for i in 0..count {
        let bit = v >> (if big { count - 1 - i } else { i }) & 1;
        let n = at + i;
        b[n / 8] |= (bit as u8) << (if big { 7 - n % 8 } else { n % 8 });
    }
}
fn fields(big: bool, len: usize, list: &[(usize, usize, u64)]) -> Vec<u8> {
    let mut b = vec![0; len];
    for (at, count, v) in list {
        field(&mut b, big, *at, *count, *v);
    }
    b
}

/// LZO1X with literals only.
fn lzo(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    // one long run of literals, then the end mark. The first byte form is for up to 238 bytes
    if data.len() <= 238 {
        out.push(data.len() as u8 + 17);
    } else {
        let mut n = data.len() - 18;
        out.push(0);
        while n > 255 {
            out.push(0);
            n -= 255;
        }
        out.push(n as u8);
    }
    out.extend_from_slice(data);
    out.extend_from_slice(&[17, 0, 0]);
    out
}

pub struct Builder {
    m: Make,
    data: Vec<u8>,
    inodes: Table,
    folders: Table,
    fragment: Vec<u8>,
    fragments: Vec<(u64, u32)>,
    count: u64,
}

#[derive(Default)]
struct Table {
    out: Vec<u8>,
    open: Vec<u8>,
    /// The place of each block.
    starts: Vec<u64>,
}

const NONE: u32 = u32::MAX;
const TIME: u64 = 1_700_000_000;
const MADE: u64 = 1_600_000_000;

impl Builder {
    fn pack(&self, d: &[u8]) -> Vec<u8> {
        match if self.m.major < 4 { 1 } else { self.m.method } {
            1 => {
                let mut w = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::best());
                w.write_all(d).unwrap();
                w.finish().unwrap()
            }
            2 => {
                let mut w = lzma_rust2::LzmaWriter::new(Vec::new(), &lzma_rust2::LzmaOptions::with_preset(5), true, false, Some(d.len() as u64)).unwrap();
                w.write_all(d).unwrap();
                w.finish().unwrap()
            }
            3 => lzo(d),
            4 => {
                let mut o = lzma_rust2::XzOptions::with_preset(5);
                o.set_check_sum_type(lzma_rust2::CheckType::Crc32);
                if self.m.filter {
                    o.prepend_pre_filter(lzma_rust2::FilterType::BcjX86, 0);
                }
                let mut w = lzma_rust2::XzWriter::new(Vec::new(), o).unwrap();
                w.write_all(d).unwrap();
                w.finish().unwrap()
            }
            5 => crate::erofs::lz4(d),
            _ => zstd::encode_all(d, 6).unwrap(),
        }
    }
    /// LZO with literals only is never smaller, so the reader gets it at any size.
    fn better(&self, packed: usize, plain: usize) -> bool {
        packed < plain || self.m.major == 4 && self.m.method == 3 && packed < 8192
    }

    fn close(&self, t: &mut Table) {
        let d: Vec<u8> = t.open.drain(..t.open.len().min(8192)).collect();
        t.starts.push(t.out.len() as u64);
        let packed = self.pack(&d);
        let (word, d) = if !self.m.plain && self.better(packed.len(), d.len()) { (packed.len() as u16, packed) } else { (d.len() as u16 | 0x8000, d) };
        t.out.extend_from_slice(&if self.m.big { word.to_be_bytes() } else { word.to_le_bytes() });
        if self.m.checks {
            t.out.push(0xff);
        }
        t.out.extend_from_slice(&d);
    }
    /// Adds an item to a table. The result is its place: the block and the byte.
    fn add(&self, t: &mut Table, d: &[u8]) -> (u64, u64) {
        while t.open.len() >= 8192 {
            self.close(t);
        }
        let place = (t.out.len() as u64, t.open.len() as u64);
        t.open.extend_from_slice(d);
        while t.open.len() >= 8192 {
            self.close(t);
        }
        place
    }
    fn finish(&self, t: &mut Table) -> Vec<u8> {
        while !t.open.is_empty() {
            self.close(t);
        }
        std::mem::take(&mut t.out)
    }

    fn inode(&mut self, d: &[u8]) -> u64 {
        let mut t = std::mem::take(&mut self.inodes);
        let (block, at) = self.add(&mut t, d);
        self.inodes = t;
        self.count += 1;
        block << 16 | at
    }

    /// The first bytes of an inode.
    fn base(&self, kind: u64, mode: u64) -> Vec<(usize, usize, u64)> {
        match self.m.major {
            1 => vec![(0, 4, kind), (4, 12, mode), (16, 4, 1), (20, 4, 15)],
            2 => vec![(0, 4, kind), (4, 12, mode), (16, 8, 1), (24, 8, 255)],
            3 => vec![(0, 4, kind), (4, 12, mode), (16, 8, 1), (24, 8, 255), (32, 32, TIME), (64, 32, self.count + 1)],
            _ => vec![(0, 16, kind), (16, 16, mode), (64, 32, TIME), (96, 32, self.count + 1)],
        }
    }

    fn block(&mut self, d: &[u8]) -> u32 {
        let packed = self.pack(d);
        let (word, d) = if packed.len() < d.len() || self.m.method == 3 && packed.len() <= 1 << self.m.log { (packed.len() as u32, packed) } else { (d.len() as u32 | 1 << 24, d.to_vec()) };
        self.data.extend_from_slice(&d);
        word
    }

    fn close_fragment(&mut self) {
        let d = std::mem::take(&mut self.fragment);
        if !d.is_empty() {
            let at = self.data.len() as u64;
            let word = self.block(&d);
            self.fragments.push((at, word));
        }
    }

    /// `long`: the inode with 64-bit numbers. `tail`: the end goes into a fragment.
    fn file(&mut self, d: &[u8], long: bool, tail: bool) -> u64 {
        let (m, bs) = (self.m, 1usize << self.m.log);
        let start = self.data.len() as u64;
        let tail = tail && m.major > 1 && d.len() % bs != 0;
        let keep = if tail { d.len() - d.len() % bs } else { d.len() };
        let mut list = Vec::new();
        for c in d[..keep].chunks(bs) {
            let word = if m.major >= 3 && c.iter().all(|b| *b == 0) { 0 } else { self.block(c) };
            if m.major == 1 {
                let v = (word & 0x7fff) as u16 | u16::from(word & 1 << 24 != 0) << 15;
                list.extend_from_slice(&if m.big { v.to_be_bytes() } else { v.to_le_bytes() });
            } else {
                list.extend_from_slice(&if m.big { word.to_be_bytes() } else { word.to_le_bytes() });
            }
        }
        let (mut number, mut offset) = (u64::from(NONE), 0);
        if tail {
            let rest = &d[keep..];
            if self.fragment.len() + rest.len() > bs {
                self.close_fragment();
            }
            number = self.fragments.len() as u64;
            offset = self.fragment.len() as u64;
            self.fragment.extend_from_slice(rest);
        }
        let size = d.len() as u64;
        let (kind, len, more) = match (m.major, long) {
            (1, _) => (2 + 5, 15, vec![(24, 32, TIME), (56, 32, start), (88, 32, size)]),
            (2, _) => (2, 24, vec![(32, 32, TIME), (64, 32, start), (96, 32, number), (128, 32, offset), (160, 32, size)]),
            (3, false) => (2, 32, vec![(96, 64, start), (160, 32, number), (192, 32, offset), (224, 32, size)]),
            (3, true) => (9, 40, vec![(96, 32, 2), (128, 64, start), (192, 32, number), (224, 32, offset), (256, 64, size)]),
            (_, false) => (2, 32, vec![(128, 32, start), (160, 32, number), (192, 32, offset), (224, 32, size)]),
            (_, true) => (9, 56, vec![(128, 64, start), (192, 64, size), (320, 32, 2), (352, 32, number), (384, 32, offset), (416, 32, u64::from(NONE))]),
        };
        let mut f = self.base(kind, 0o644);
        f.extend(more);
        let mut i = fields(m.big, len, &f);
        i.extend_from_slice(&list);
        self.inode(&i)
    }

    /// A link or a pipe.
    fn special(&mut self, link: Option<&str>) -> u64 {
        let m = self.m;
        let kind = match (m.major, link) {
            (_, Some(_)) => 3,
            (1, None) => 0,
            _ => 6,
        };
        let mut f = self.base(kind, 0o777);
        let len = match m.major {
            1 | 2 => 4,
            3 => 16,
            _ => 20,
        };
        if m.major == 1 && link.is_none() {
            f.push((24, 4, 6));
        }
        let mut i = fields(m.big, len, &f);
        if let Some(l) = link {
            let n = (l.len() as u16).to_be_bytes();
            i.extend_from_slice(&n);
            i.extend_from_slice(l.as_bytes());
        }
        // enough bytes for the reader of any field
        i.extend_from_slice(&[0; 8]);
        self.inode(&i)
    }

    fn folder(&mut self, mut list: Vec<(String, u64, u64)>, long: bool) -> u64 {
        let m = self.m;
        list.sort();
        let mut d = Vec::new();
        let mut rest = &list[..];
        while !rest.is_empty() {
            let block = rest[0].1 >> 16;
            let n = rest.iter().take_while(|e| e.1 >> 16 == block).count().min(256);
            let count = n as u64 - 1;
            d.extend(match m.major {
                4 => fields(false, 12, &[(0, 32, count), (32, 32, block), (64, 32, 1)]),
                3 => fields(m.big, 9, &[(0, 8, count), (8, 32, block), (40, 32, 1)]),
                _ => fields(m.big, 4, &[(0, 8, count), (8, 24, block)]),
            });
            for (name, id, kind) in &rest[..n] {
                let (at, len) = (id & 0xffff, name.len() as u64 - 1);
                d.extend(match m.major {
                    4 => fields(false, 8, &[(0, 16, at), (32, 16, *kind), (48, 16, len)]),
                    3 => fields(m.big, 5, &[(0, 13, at), (13, 3, *kind), (16, 8, len), (24, 16, 5)]),
                    _ => fields(m.big, 3, &[(0, 13, at), (13, 3, *kind), (16, 8, len)]),
                });
                d.extend_from_slice(name.as_bytes());
            }
            rest = &rest[n..];
        }
        let mut t = std::mem::take(&mut self.folders);
        let (block, at) = self.add(&mut t, &d);
        self.folders = t;
        let size = d.len() as u64 + if m.major >= 3 { 3 } else { 0 };
        let (kind, len, more) = match (m.major, long) {
            (1, _) => (1, 14, vec![(24, 19, size), (43, 13, at), (56, 32, TIME), (88, 24, block)]),
            (2, false) => (1, 15, vec![(32, 19, size), (51, 13, at), (64, 32, TIME), (96, 24, block)]),
            (2, true) => (8, 18, vec![(32, 27, size), (59, 13, at), (72, 32, TIME), (104, 24, block)]),
            (3, false) => (1, 28, vec![(96, 32, 2), (128, 19, size), (147, 13, at), (160, 32, block)]),
            (3, true) => (8, 31, vec![(96, 32, 2), (128, 27, size), (155, 13, at), (168, 32, block)]),
            (_, false) => (1, 32, vec![(128, 32, block), (160, 32, 2), (192, 16, size), (208, 16, at)]),
            (_, true) => (8, 40, vec![(128, 32, 2), (160, 32, size), (192, 32, block), (272, 16, at)]),
        };
        let mut f = self.base(kind, 0o755);
        f.extend(more);
        let i = fields(m.big, len, &f);
        self.inode(&i)
    }
}

pub fn build(m: Make) -> Image {
    build_with(m, None, 0)
}

/// As `build`, with one more file, and a file of this number of blocks without content.
pub fn build_with(m: Make, more: Option<Vec<u8>>, holes: u64) -> Image {
    let bs = 1usize << m.log;
    let mut b = Builder { m, data: vec![0; 128], inodes: Table::default(), folders: Table::default(), fragment: Vec::new(), fragments: Vec::new(), count: 0 };
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let mut top = Vec::new();
    // fewer blocks when they are large: the compression is slow in a test build
    let n = if m.log > 15 { 3 } else { 9 };
    let mut zeros = crate::erofs::mixed(3, bs * n + 77);
    zeros[bs..bs * (n - 1)].fill(0);
    for (long, tail) in [(false, false), (false, true), (true, false), (true, true)] {
        for (name, d) in [("empty", Vec::new()), ("small", b"a small file\n".to_vec()), ("block", crate::erofs::mixed(1, bs)), ("zeros", zeros.clone()), ("large", crate::erofs::mixed(4, bs * if m.log > 15 { 3 } else { 20 } + bs / 3))] {
            let name = format!("{name} {long} {tail}.bin");
            let id = b.file(&d, long, tail);
            top.push((name.clone(), id, 2));
            files.push((format!("/{name}"), d));
        }
    }
    let again = top[1].1;
    if let Some(d) = more {
        let id = b.file(&d, false, true);
        top.push(("more.bin".into(), id, 2));
        files.push(("/more.bin".into(), d));
    }
    if holes > 0 {
        assert!(m.major == 4);
        let mut f = b.base(9, 0o644);
        f.extend([(128, 64, 128), (192, 64, holes * bs as u64), (352, 32, u64::from(NONE)), (416, 32, u64::from(NONE))]);
        let mut i = fields(false, 56, &f);
        i.resize(56 + holes as usize * 4, 0);
        let id = b.inode(&i);
        top.push(("holes.bin".into(), id, 2));
    }
    top.push(("z again.bin".into(), again, 2));
    let id = b.special(Some("home"));
    top.push(("link".into(), id, 3));
    files.push(("/link".into(), Vec::new()));
    let id = b.special(None);
    // the type of a pipe in an entry of version 1 is 0
    top.push(("pipe".into(), id, if m.major == 1 { 0 } else { 6 }));
    files.push(("/pipe".into(), Vec::new()));
    let mut many = Vec::new();
    for i in 0..700 {
        let d = format!("file {i}\n").into_bytes();
        let name = format!("a file with a long name {i}.txt");
        many.push((name.clone(), b.file(&d, false, true), 2));
        files.push((format!("/deep/many/{name}"), d));
    }
    let id = b.folder(many, m.major > 1);
    let word = "Füße 日本語 😀.txt";
    let one = b.file(b"names\n", false, true);
    files.push((format!("/deep/{word}"), b"names\n".to_vec()));
    let none = b.folder(Vec::new(), false);
    let id = b.folder(vec![("many".into(), id, 1), (word.into(), one, 2), ("none".into(), none, 1)], false);
    top.push(("deep".into(), id, 1));
    let root = b.folder(top, false);
    b.close_fragment();

    let mut out = std::mem::take(&mut b.data);
    let data_end = out.len() as u64;
    let mut inodes = std::mem::take(&mut b.inodes);
    let inodes_at = out.len() as u64;
    out.extend(b.finish(&mut inodes));
    let mut folders = std::mem::take(&mut b.folders);
    let folders_at = out.len() as u64;
    out.extend(b.finish(&mut folders));
    let mut t = Table::default();
    let wide = if m.major == 2 { 4 } else { 8 };
    for (at, word) in b.fragments.clone() {
        let len = if m.major == 2 { 8 } else { 16 };
        b.add(&mut t, &fields(m.big, len, &[(0, wide * 8, at), (wide * 8, 32, u64::from(word))]));
    }
    let base = out.len() as u64;
    out.extend(b.finish(&mut t));
    let fragments_at = out.len() as u64;
    for s in &t.starts {
        out.extend(fields(m.big, wide, &[(0, wide * 8, base + s)]));
    }
    let end = out.len() as u64;
    let head = if m.major == 4 {
        fields(false, 96, &[
            (32, 32, b.count),
            (64, 32, MADE),
            (96, 32, bs as u64),
            (128, 32, b.fragments.len() as u64),
            (160, 16, u64::from(m.method)),
            (176, 16, u64::from(m.log)),
            (224, 16, 4),
            (256, 64, root),
            (320, 64, end),
            (384, 64, u64::MAX),
            (448, 64, u64::MAX),
            (512, 64, inodes_at),
            (576, 64, folders_at),
            (640, 64, fragments_at),
            (704, 64, u64::MAX),
        ])
    } else {
        let mut f = vec![(32, 32, b.count), (224, 16, u64::from(m.major)), (240, 16, u64::from(m.minor)), (272, 16, u64::from(m.log)), (288, 8, u64::from(m.checks) << 2), (312, 32, MADE), (344, 64, root)];
        if m.major < 3 {
            f.extend([(64, 32, end), (160, 32, inodes_at), (192, 32, folders_at)]);
        } else {
            f.extend([(504, 64, end), (696, 64, inodes_at), (760, 64, folders_at), (824, 64, fragments_at)]);
        }
        match m.major {
            1 => f.push((256, 16, bs as u64)),
            _ => f.extend([(408, 32, bs as u64), (440, 32, b.fragments.len() as u64)]),
        }
        if m.major == 2 {
            f.push((472, 32, fragments_at));
        }
        fields(m.big, 119, &f)
    };
    put(&mut out, 0, &head);
    put(&mut out, 0, if m.big { b"sqsh" } else { b"hsqs" });
    out.resize(out.len().next_multiple_of(4096), 0);
    Image { data: out, meta: vec![(0, 119), (data_end, end - data_end)], files, folders: vec!["/deep".into(), "/deep/many".into(), "/deep/none".into()], deleted: Vec::new(), cluster: 4096 }
}
