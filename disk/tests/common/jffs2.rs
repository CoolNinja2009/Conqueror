//! A small JFFS2 dump from the description of its nodes, in both byte orders.
use crate::common::{btrfs::lzo_literals, content, Image, Patched};
use std::io::Write;

pub const HOLE: u8 = 1;
pub const RTIME: u8 = 2;
pub const RUBIN: u8 = 3;
pub const ZLIB: u8 = 6;
pub const LZO: u8 = 7;
pub const LZMA: u8 = 8;
pub const PAGE: usize = 4096;
pub const TIME: u32 = 1_700_000_000;

/// The CRC-32 of Linux with a start value and without the last inversion.
pub fn crc(start: u32, data: &[u8]) -> u32 {
    data.iter().fold(start, |c, b| (0..8).fold(c ^ u32::from(*b), |c, _| if c & 1 != 0 { 0xEDB8_8320 ^ (c >> 1) } else { c >> 1 }))
}

/// Text that each method can make shorter.
pub fn text(seed: u64, len: usize) -> Vec<u8> {
    let noise = content(seed, len);
    (0..len).map(|i| if i % 97 < 5 { noise[i] } else { b'a' + (i / 7 % 23) as u8 }).collect()
}

fn rtime(data: &[u8]) -> Vec<u8> {
    let mut last = [0usize; 256];
    let (mut out, mut at) = (Vec::new(), 0);
    while at < data.len() {
        let b = data[at];
        at += 1;
        let from = std::mem::replace(&mut last[usize::from(b)], at);
        let mut n = 0;
        while n < 255 && at + n < data.len() && data[from + n] == data[at + n] {
            n += 1;
        }
        out.extend([b, n as u8]);
        at += n;
    }
    out
}

pub fn pack(method: u8, data: &[u8]) -> Vec<u8> {
    match method {
        HOLE => Vec::new(),
        RTIME => rtime(data),
        ZLIB => miniz_oxide::deflate::compress_to_vec_zlib(data, 6),
        LZO => lzo_literals(data),
        LZMA => {
            let o = lzma_rust2::LzmaOptions { dict_size: 0x2000, lc: 0, lp: 0, pb: 0, ..Default::default() };
            let mut w = lzma_rust2::LzmaWriter::new_no_header(Vec::new(), &o, false).unwrap();
            w.write_all(data).unwrap();
            w.finish().unwrap()
        }
        _ => data.to_vec(),
    }
}

pub struct Flash {
    pub data: Vec<u8>,
    pub meta: Vec<(u64, u64)>,
    pub big: bool,
    erase: usize,
    version: u32,
}
impl Flash {
    pub fn new(big: bool, erase: usize) -> Flash {
        Flash { data: Vec::new(), meta: Vec::new(), big, erase, version: 0 }
    }
    fn b16(&self, v: u16) -> [u8; 2] {
        if self.big { v.to_be_bytes() } else { v.to_le_bytes() }
    }
    fn b32(&self, v: u32) -> [u8; 4] {
        if self.big { v.to_be_bytes() } else { v.to_le_bytes() }
    }
    fn head(&self, kind: u16, len: usize) -> Vec<u8> {
        let mut h = [self.b16(0x1985), self.b16(kind)].concat();
        h.extend(self.b32(len as u32));
        h.extend(self.b32(crc(0, &h)));
        h
    }
    /// Puts a node on the flash. A node never crosses an erase block, and each block starts with a clean marker.
    pub fn node(&mut self, n: &[u8]) -> usize {
        if self.erase - self.data.len() % self.erase < n.len() + 4 {
            self.data.resize(self.data.len().next_multiple_of(self.erase), 0xff);
        }
        if self.data.len() % self.erase == 0 {
            let clean = self.head(0x2003, 12);
            self.data.extend(clean);
        }
        let at = self.data.len();
        self.data.extend(n);
        self.data.resize(self.data.len().next_multiple_of(4), 0xff);
        at
    }
    fn next(&mut self) -> u32 {
        self.version += 1;
        self.version
    }
    #[allow(clippy::too_many_arguments)]
    pub fn inode(&mut self, ino: u32, mode: u16, isize: usize, offset: usize, size: usize, method: u8, data: &[u8]) -> usize {
        let version = self.next();
        let mut n = self.head(0xe002, 68 + data.len());
        n.extend(self.b32(ino));
        n.extend(self.b32(version));
        n.extend(self.b32(u32::from(mode)));
        n.extend(self.b16(1000));
        n.extend(self.b16(1000));
        for v in [isize as u32, TIME, TIME, TIME, offset as u32, data.len() as u32, size as u32] {
            n.extend(self.b32(v));
        }
        n.extend([method, method, 0, 0]);
        let sums = [self.b32(crc(0, data)), self.b32(crc(0, &n))].concat();
        n.extend(sums);
        n.extend(data);
        let at = self.node(&n);
        self.meta.push((at as u64, 68 + data.len().min(64) as u64));
        at
    }
    pub fn name(&mut self, folder: u32, ino: u32, kind: u8, name: &[u8]) {
        let version = self.next();
        let mut n = self.head(0xe001, 40 + name.len());
        for v in [folder, version, ino, TIME] {
            n.extend(self.b32(v));
        }
        n.extend([name.len() as u8, kind, 0, 0]);
        let sums = [self.b32(crc(0, &n)), self.b32(crc(0, name))].concat();
        n.extend(sums);
        n.extend(name);
        let at = self.node(&n);
        self.meta.push((at as u64, n.len() as u64));
    }
    /// A file in pages of 4 KiB, each one a node.
    pub fn file(&mut self, ino: u32, data: &[u8], method: u8) {
        if data.is_empty() {
            self.inode(ino, 0o100_644, 0, 0, 0, 0, &[]);
        }
        for (i, page) in data.chunks(PAGE).enumerate() {
            let end = i * PAGE + page.len();
            self.inode(ino, 0o100_644, end, i * PAGE, page.len(), method, &pack(method, page));
        }
    }
    pub fn image(self, files: Vec<(String, Vec<u8>)>, folders: Vec<String>) -> Image {
        let mut data = self.data;
        data.resize(data.len().next_multiple_of(self.erase) + self.erase, 0xff);
        Image { data, meta: self.meta, files, folders, deleted: Vec::new(), cluster: 4096 }
    }
}

pub fn build(big: bool, erase: usize) -> Image {
    let mut f = Flash::new(big, erase);
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let mut ino = 10;
    let small = b"hello flash".to_vec();
    let list = [
        ("empty", Vec::new(), 0),
        ("small.txt", small, 0),
        ("plain.bin", content(3, 5 * PAGE + 77), 0),
        ("rtime.bin", text(4, 3 * PAGE + 5), RTIME),
        ("zlib.bin", text(5, 9 * PAGE + 123), ZLIB),
        ("lzo.bin", text(6, 3 * PAGE + 900), LZO),
        ("lzma.bin", text(7, 4 * PAGE + 11), LZMA),
        ("\u{fc}ml\u{e4}ut \u{65e5}\u{672c}.txt", text(8, 100), 0),
    ];
    // the names come before the inodes, and the parts of the files are between each other
    for (i, (name, _, _)) in list.iter().enumerate() {
        f.name(1, ino + i as u32, 8, name.as_bytes());
    }
    for (name, data, method) in list {
        f.file(ino, &data, method);
        files.push((format!("/{name}"), data));
        ino += 1;
    }

    // written again in the middle, made shorter, then longer with a hole: the hole node hides the old content
    let mut want = content(20, 4 * PAGE);
    f.name(1, 100, 8, b"changed.bin");
    f.file(100, &want, 0);
    let part = text(21, 3000);
    f.inode(100, 0o100_644, want.len(), 2000, 3000, ZLIB, &pack(ZLIB, &part));
    want[2000..5000].copy_from_slice(&part);
    f.inode(100, 0o100_644, 9000, 0, 0, 0, &[]);
    f.inode(100, 0o100_644, 20000, 9000, 11000, HOLE, &[]);
    want.truncate(9000);
    want.resize(20000, 0);
    f.inode(100, 0o100_644, 20100, 20000, 100, 0, &content(22, 100));
    want.extend(content(22, 100));
    files.push(("/changed.bin".into(), want));

    // a hole with the lengths in the wrong places, as an old Linux wrote it
    f.name(1, 101, 8, b"old hole");
    f.inode(101, 0o100_644, 70000, 0, 70000, HOLE, &[]);
    let n = f.data.len() - 68;
    let (a, b) = (f.b32(70000), f.b32(0));
    f.data[n + 48..n + 52].copy_from_slice(&a);
    f.data[n + 52..n + 56].copy_from_slice(&b);
    let sum = f.b32(crc(0, &f.data[n..n + 60]));
    f.data[n + 64..n + 68].copy_from_slice(&sum);
    files.push(("/old hole".into(), vec![0; 70000]));

    f.name(1, 200, 4, b"Folder");
    f.inode(200, 0o040_755, 0, 0, 0, 0, &[]);
    f.name(200, 201, 4, b"Nested");
    f.inode(201, 0o040_755, 0, 0, 0, 0, &[]);
    f.name(201, 202, 8, b"deep.txt");
    f.file(202, b"deep", 0);
    files.push(("/Folder/Nested/deep.txt".into(), b"deep".to_vec()));
    // removed, then a new file with the same name
    f.name(1, 203, 8, b"again.txt");
    f.file(203, b"old", 0);
    f.name(1, 0, 0, b"again.txt");
    f.name(1, 204, 8, b"again.txt");
    f.file(204, b"new content", 0);
    files.push(("/again.txt".into(), b"new content".to_vec()));
    // moved to another folder
    f.name(1, 205, 8, b"before");
    f.file(205, b"moved", 0);
    f.name(200, 205, 8, b"after");
    f.name(1, 0, 0, b"before");
    files.push(("/Folder/after".into(), b"moved".to_vec()));
    // removed
    f.name(1, 206, 8, b"gone.txt");
    f.file(206, b"gone", 0);
    f.name(1, 0, 0, b"gone.txt");
    // a node that the flash marks as old, with a version that would win
    let at = f.inode(204, 0o100_644, 3, 0, 3, 0, b"bad");
    let kind = f.b16(0xc002);
    f.data[at + 2..at + 4].copy_from_slice(&kind);
    f.name(1, 207, 10, b"link");
    f.inode(207, 0o120_777, 9, 0, 9, 0, b"small.txt");
    files.push(("/link".into(), Vec::new()));
    f.name(1, 208, 1, b"pipe");
    f.inode(208, 0o010_644, 0, 0, 0, 0, &[]);
    files.push(("/pipe".into(), Vec::new()));

    f.name(1, 300, 4, b"many");
    f.inode(300, 0o040_755, 0, 0, 0, 0, &[]);
    for i in 0..300u32 {
        let name = format!("file number {i:04}");
        f.name(300, 1000 + i, 8, name.as_bytes());
        let data = text(u64::from(i), i as usize);
        f.file(1000 + i, &data, 0);
        files.push((format!("/many/{name}"), data));
    }
    let folders = ["/Folder", "/Folder/Nested", "/many"].map(String::from).to_vec();
    f.image(files, folders)
}

/// Right checksums again for each damaged node.
pub fn sums(dev: &mut Patched) {
    let base = dev.base.clone();
    let big = base[0] == 0x19;
    let n32 = |b: &[u8], at: usize| {
        let v = b[at..at + 4].try_into().unwrap();
        if big { u32::from_be_bytes(v) } else { u32::from_le_bytes(v) }
    };
    let magic = if big { [0x19, 0x85] } else { [0x85, 0x19] };
    let mut at = 0;
    while at + 12 <= base.len() {
        if base[at..at + 2] != magic {
            at += 4;
            continue;
        }
        let len = (n32(&base, at + 4) as usize).next_multiple_of(4);
        let changed: Vec<(u64, u8)> = dev.patches.range(at as u64..(at + len) as u64).map(|(a, b)| (*a, *b)).collect();
        if !changed.is_empty() {
            let mut n = base[at..at + len].to_vec();
            for (a, b) in changed {
                n[a as usize - at] = b;
            }
            let mut put = |n: &mut Vec<u8>, from: usize, to: usize, place: usize| {
                if to <= n.len() && place + 4 <= n.len() {
                    let v = crc(0, &n[from..to]);
                    let v = if big { v.to_be_bytes() } else { v.to_le_bytes() };
                    n[place..place + 4].copy_from_slice(&v);
                    for (i, b) in v.iter().enumerate() {
                        dev.patches.insert((at + place + i) as u64, *b);
                    }
                }
            };
            put(&mut n, 0, 8, 8);
            match n[if big { 3 } else { 2 }] {
                1 if len >= 40 => {
                    let size = usize::from(n[28]);
                    put(&mut n, 40, 40 + size, 36);
                    put(&mut n, 0, 32, 32);
                }
                2 if len >= 68 => {
                    let size = n32(&n, 48) as usize;
                    if at % 3 != 0 && size < 1 << 20 {
                        put(&mut n, 68, 68 + size, 60);
                    }
                    put(&mut n, 0, 60, 64);
                }
                _ => {}
            }
        }
        at += len.max(4);
    }
}
