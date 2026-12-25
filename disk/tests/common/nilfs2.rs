//! Builds NILFS2 volumes from the description of the format: logs, the table of addresses, checkpoints, maps and folders.
//! Each checkpoint is one log with all files, so an older log has older content.
#![allow(dead_code)]
use std::collections::BTreeMap;

use crate::common::{content, p16, p32, p64, put, Image};

const SEED: u32 = 0x1234_5678;
const SEGMENTS: usize = 5;
/// The numbers of the checkpoints need the second block of the list.
const FIRST_CNO: u64 = 30;

#[derive(Clone, Copy)]
pub struct Options {
    pub block: usize,
    /// The number of children in a node of a tree. A small number gives a high tree.
    pub fanout: usize,
    /// The superblock is older than the last checkpoint, and the volume was not closed.
    pub behind: bool,
    /// A log without a super root at the end, as fsync writes it.
    pub fsync: bool,
    pub snapshot: bool,
    pub second_newer: bool,
    /// The names in the large folder.
    pub names: usize,
}
pub const PLAIN: Options = Options { block: 4096, fanout: 200, behind: false, fsync: false, snapshot: false, second_newer: false, names: 300 };
pub const SMALL: Options = Options { block: 1024, fanout: 3, ..PLAIN };

pub fn crc(seed: u32, data: &[u8]) -> u32 {
    static TABLE: std::sync::OnceLock<[u32; 256]> = std::sync::OnceLock::new();
    let table = TABLE.get_or_init(|| std::array::from_fn(|i| (0..8).fold(i as u32, |c, _| if c & 1 != 0 { 0xEDB8_8320 ^ (c >> 1) } else { c >> 1 })));
    data.iter().fold(seed, |c, b| table[usize::from(c as u8 ^ b)] ^ (c >> 8))
}

/// The first block after the superblock.
fn first_block(bs: usize) -> usize {
    2048usize.div_ceil(bs)
}

struct Log {
    /// The first block, and the blocks after the summary.
    at: usize,
    blocks: Vec<Vec<u8>>,
    /// Which blocks are structures.
    meta: Vec<usize>,
}

pub struct Builder {
    o: Options,
    data: Vec<u8>,
    log: Log,
    per_segment: usize,
    seq: u64,
    vblock: u64,
    /// The table: virtual block -> (block, first checkpoint).
    table: BTreeMap<u64, (u64, u64)>,
    cno: u64,
    meta: Vec<(u64, u64)>,
}

pub struct File {
    pub ino: u64,
    pub mode: u16,
    pub links: u16,
    pub size: u64,
    pub blocks: BTreeMap<u64, Vec<u8>>,
}

impl Builder {
    fn new(o: Options) -> Builder {
        let per_segment = if o.block == 1024 { 8192 } else { 2048 };
        Builder { o, data: vec![0; (SEGMENTS * per_segment) * o.block + 4096 + 512], log: Log { at: first_block(o.block), blocks: Vec::new(), meta: Vec::new() }, per_segment, seq: 5, vblock: 100, table: BTreeMap::new(), cno: FIRST_CNO, meta: Vec::new() }
    }

    fn real(&mut self, data: &[u8], meta: bool) -> u64 {
        let mut b = data.to_vec();
        b.resize(self.o.block, 0);
        self.log.blocks.push(b);
        // one block for the summary
        if meta {
            self.log.meta.push(self.log.blocks.len());
        }
        (self.log.at + self.log.blocks.len()) as u64
    }

    fn virt(&mut self, data: &[u8], meta: bool) -> u64 {
        let place = self.real(data, meta);
        // the numbers jump over a group of the table, and over a block with the free counts
        self.vblock += match self.vblock {
            150 => self.o.block as u64 * 8,
            n if n == 200 + self.o.block as u64 * 8 && self.o.block == 1024 => 8192 * 256,
            _ => 1,
        };
        self.table.insert(self.vblock, (place, self.cno));
        self.vblock
    }

    /// The map of a file with these pointers. `real`: the nodes have real places.
    fn map(&mut self, list: &BTreeMap<u64, u64>, real: bool) -> [u8; 56] {
        let mut m = [0; 56];
        if list.keys().all(|k| *k < 6) {
            for (k, p) in list {
                p64(&mut m, 8 + *k as usize * 8, *p);
            }
            return m;
        }
        let mut level = 1;
        let mut rows: Vec<(u64, u64)> = list.iter().map(|(k, p)| (*k, *p)).collect();
        while rows.len() > 3 {
            let mut up = Vec::new();
            for part in rows.chunks(self.o.fanout) {
                let mut b = vec![0; self.o.block];
                b[1] = level;
                p16(&mut b, 2, part.len() as u16);
                let most = (self.o.block - 16) / 16;
                for (i, (k, p)) in part.iter().enumerate() {
                    p64(&mut b, 16 + i * 8, *k);
                    p64(&mut b, 16 + (most + i) * 8, *p);
                }
                up.push((part[0].0, if real { self.real(&b, true) } else { self.virt(&b, true) }));
            }
            rows = up;
            level += 1;
        }
        m[0] = 1;
        m[1] = level;
        p16(&mut m, 2, rows.len() as u16);
        for (i, (k, p)) in rows.iter().enumerate() {
            p64(&mut m, 8 + i * 8, *k);
            p64(&mut m, 32 + i * 8, *p);
        }
        m
    }

    fn inode(&self, mode: u16, links: u16, size: u64, map: &[u8; 56]) -> Vec<u8> {
        let mut i = vec![0; 128];
        p64(&mut i, 8, size);
        p64(&mut i, 16, 1_700_000_002);
        p64(&mut i, 24, 1_700_000_000);
        p16(&mut i, 48, mode);
        p16(&mut i, 50, links);
        put(&mut i, 56, map);
        p64(&mut i, 112, 1_700_000_001);
        i
    }

    /// The blocks of a file with groups of entries. It counts the blocks one by one.
    fn groups(&self, entries: &BTreeMap<u64, Vec<u8>>) -> BTreeMap<u64, Vec<u8>> {
        let bs = self.o.block;
        let mut out: BTreeMap<u64, Vec<u8>> = BTreeMap::new();
        let (mut group, mut at, mut start) = (0, 1, 1);
        out.insert(0, vec![0xEE; bs]);
        for (n, e) in entries {
            let each = (bs / e.len()) as u64;
            while n / (bs as u64 * 8) > group {
                group += 1;
                at = start + 1 + (bs as u64 * 8).div_ceil(each);
                if group % (bs as u64 / 4) == 0 {
                    out.insert(at, vec![0xEE; bs]);
                    at += 1;
                }
                start = at;
            }
            let rest = n % (bs as u64 * 8);
            out.entry(at).or_insert_with(|| vec![0; bs])[(rest / 8) as usize] |= 1 << (rest % 8);
            put(out.entry(at + 1 + rest / each).or_insert_with(|| vec![0; bs]), (rest % each) as usize * e.len(), e);
        }
        out
    }

    fn end_log(&mut self, flags: u16, next: usize) {
        let bs = self.o.block;
        let mut s = vec![0; bs];
        let count = self.log.blocks.len() + 1;
        assert!(self.log.at % self.per_segment + count <= self.per_segment, "a segment is full: {count}");
        p32(&mut s, 8, 0x1eaf_fa11);
        p16(&mut s, 12, 64);
        p16(&mut s, 14, flags);
        p64(&mut s, 16, self.seq);
        p64(&mut s, 32, next as u64);
        p32(&mut s, 40, count as u32);
        p32(&mut s, 48, 64);
        let start = self.log.at * bs;
        put(&mut self.data, start, &s);
        for (n, b) in self.log.blocks.iter().enumerate() {
            put(&mut self.data, start + (n + 1) * bs, b);
        }
        fix_log(&mut self.data[start..start + count * bs]);
        self.meta.extend(self.log.meta.iter().map(|n| ((start + n * bs) as u64, bs as u64)));
        self.meta.push((start as u64, 64));
        self.log = Log { at: self.log.at + count, blocks: Vec::new(), meta: Vec::new() };
    }

    /// The next log starts a new segment.
    fn jump(&mut self, segment: usize) {
        self.log.at = segment * self.per_segment;
        self.seq += 1;
    }

    /// Writes a log with a checkpoint of these files.
    fn checkpoint(&mut self, files: &[File], next: usize) {
        let mut inodes = BTreeMap::new();
        for f in files {
            let folder = f.mode & 0xf000 == 0x4000;
            let list: BTreeMap<u64, u64> = f.blocks.iter().map(|(k, d)| (*k, self.virt(d, folder))).collect();
            let map = self.map(&list, false);
            inodes.insert(f.ino, self.inode(f.mode, f.links, f.size, &map));
        }
        let blocks = self.groups(&inodes);
        let list = blocks.iter().map(|(k, d)| (*k, self.virt(d, true))).collect();
        let map = self.map(&list, false);
        let ifile = self.inode(0o100000, 1, 0, &map);

        let mut list = BTreeMap::new();
        let each = (self.o.block / 192) as u64;
        let mut c = vec![0; 192];
        p64(&mut c, 0, 2);
        p64(&mut c, 8, u64::from(self.o.snapshot));
        list.insert(0, self.virt(&c, true));
        let mut b = vec![0; self.o.block];
        let at = (self.cno % each) as usize * 192;
        // the other entries are not in use
        (0..each as usize).for_each(|n| b[n * 192] = 2);
        b[at] = 0;
        p64(&mut b, at + 24, self.cno);
        p64(&mut b, at + 48, files.len() as u64);
        put(&mut b, at + 64, &ifile);
        list.insert(self.cno / each, self.virt(&b, true));
        let map = self.map(&list, false);
        let cpfile = self.inode(0o100000, 1, 0, &map);

        let table = self.table.iter().map(|(n, (place, cno))| {
            let mut e = vec![0; 32];
            p64(&mut e, 0, *place);
            p64(&mut e, 8, *cno);
            p64(&mut e, 16, u64::MAX);
            (*n, e)
        });
        let blocks = self.groups(&table.collect());
        let list = blocks.iter().map(|(k, d)| (*k, self.real(d, true))).collect();
        let map = self.map(&list, true);
        let dat = self.inode(0o100000, 1, 0, &map);
        let mut r = vec![0; 16 + 3 * 128];
        p16(&mut r, 4, 400);
        put(&mut r, 16, &dat);
        put(&mut r, 16 + 128, &cpfile);
        let sum = crc(SEED, &r[4..]);
        p32(&mut r, 0, sum);
        self.real(&r, true);
        self.end_log(7, next);
        self.cno += 1;
    }

    fn supers(&mut self, first: &Point, second: &Point) {
        let size = self.data.len();
        for (at, p) in [(1024, first), (((size >> 12) - 1) << 12, second)] {
            let mut s = vec![0; 1024];
            p32(&mut s, 0, 2);
            p16(&mut s, 6, 0x3434);
            p16(&mut s, 8, 280);
            p32(&mut s, 12, SEED);
            p32(&mut s, 20, self.o.block.trailing_zeros() - 10);
            p64(&mut s, 24, SEGMENTS as u64);
            p64(&mut s, 32, size as u64);
            p64(&mut s, 40, first_block(self.o.block) as u64);
            p32(&mut s, 48, self.per_segment as u32);
            p32(&mut s, 52, 5);
            p64(&mut s, 56, p.cno);
            p64(&mut s, 64, p.at);
            p64(&mut s, 72, p.seq);
            p16(&mut s, 0x74, u16::from(p.closed));
            p32(&mut s, 0x8c, 11);
            for (n, v) in [128, 32, 192, 16].into_iter().enumerate() {
                p16(&mut s, 0x90 + n * 2, v);
            }
            put(&mut s, 0xa8, "Größe log".as_bytes());
            p64(&mut s, 0x108, 2);
            fix_super(&mut s);
            put(&mut self.data, at, &s);
            self.meta.push((at as u64, 280));
        }
    }
}

struct Point {
    cno: u64,
    at: u64,
    seq: u64,
    closed: bool,
}

pub fn fix_super(s: &mut [u8]) {
    let n = usize::from(u16::from_le_bytes([s[8], s[9]]));
    if (20..=s.len()).contains(&n) {
        let seed = u32::from_le_bytes(s[12..16].try_into().unwrap());
        let sum = crc(crc(crc(seed, &s[..16]), &[0; 4]), &s[20..n]);
        p32(s, 16, sum);
    }
}

/// The checksum of a whole log.
pub fn fix_log(b: &mut [u8]) {
    let sum = crc(SEED, &b[4..]);
    p32(b, 0, sum);
}

/// The checksum of the super root, which is the last block of a log.
pub fn fix_root(b: &mut [u8]) {
    let n = usize::from(u16::from_le_bytes([b[4], b[5]]));
    if (4..=b.len()).contains(&n) {
        let sum = crc(SEED, &b[4..n]);
        p32(b, 0, sum);
    }
}

fn folder(ino: u64, bs: usize, names: &[(&str, u64)], up: u64) -> File {
    let mut blocks = BTreeMap::new();
    let mut b = vec![0; bs];
    let mut at = 0;
    let mut last = 0;
    let mut list = vec![(".", ino), ("..", up)];
    list.extend(names);
    for (i, (name, n)) in list.iter().enumerate() {
        let len = (12 + name.len()).next_multiple_of(8);
        // a deleted name: the entry stays without an inode
        let gone = if i == 4 { 24 } else { 0 };
        if at + len + gone > bs {
            p16(&mut b, last + 8, (bs - last) as u16);
            blocks.insert(blocks.len() as u64, std::mem::replace(&mut b, vec![0; bs]));
            at = 0;
        }
        if gone > 0 {
            p16(&mut b, at + 8, 24);
            b[at + 10] = 4;
            put(&mut b, at + 12, b"gone");
            at += 24;
        }
        p64(&mut b, at, *n);
        p16(&mut b, at + 8, len as u16);
        b[at + 10] = name.len() as u8;
        put(&mut b, at + 12, name.as_bytes());
        last = at;
        at += len;
    }
    p16(&mut b, last + 8, (bs - last) as u16);
    blocks.insert(blocks.len() as u64, b);
    File { ino, mode: 0o040755, links: 2, size: (blocks.len() * bs) as u64, blocks }
}

fn file(ino: u64, bs: usize, data: &[u8]) -> File {
    // blocks of zeros are holes
    let blocks = data.chunks(bs).enumerate().filter(|(_, d)| d.iter().any(|b| *b != 0)).map(|(n, d)| (n as u64, d.to_vec())).collect();
    File { ino, mode: 0o100644, links: 1, size: data.len() as u64, blocks }
}

pub fn build(o: Options) -> Image {
    let bs = o.block;
    let mut b = Builder::new(o);
    let mut points = Vec::new();
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    // three checkpoints: two logs in the first segment and one in the third
    for version in 0..3 {
        if version == 2 {
            // the block numbers of the old checkpoints are not in the table now
            b.jump(2);
            b.table.clear();
        }
        points.push(Point { cno: b.cno, at: b.log.at as u64, seq: b.seq, closed: !o.behind });
        files.clear();
        let mut list = Vec::new();
        let mut root: Vec<(String, u64)> = Vec::new();
        let mut sparse = content(3, 60 * bs + 5);
        for n in [0, 3, 4, 7, 30, 31, 32, 59] {
            sparse[n * bs..(n + 1) * bs].fill(0);
        }
        let mut few = content(4, 5 * bs + 77);
        few[bs..3 * bs].fill(0);
        let mut end = content(6, 3 * bs);
        end.resize(90 * bs + 1, 0);
        for (n, (name, data)) in [("empty.txt", Vec::new()), ("small.txt", content(1, 777)), ("blocks.bin", content(2, 40 * bs + 100)), ("sparse.bin", sparse), ("direct.bin", few), ("end.bin", end), ("version.txt", format!("version {version}").into_bytes()), ("ünïcödé 日本.txt", b"name".to_vec())]
            .into_iter()
            .enumerate()
        {
            let ino = 12 + n as u64;
            list.push(file(ino, bs, &data));
            files.push((format!("/{name}"), data));
            root.push((name.into(), ino));
        }
        list[1].links = 2;
        // a file in the second group of inodes
        let deep = bs as u64 * 8 + 33;
        list.push(file(deep, bs, b"deep"));
        files.push(("/Folder/Ordner/deep.txt".into(), b"deep".to_vec()));
        list.push(folder(31, bs, &[("deep.txt", deep)], 30));
        list.push(folder(30, bs, &[("Ordner", 31)], 2));
        let names: Vec<(String, u64)> = (0..o.names).map(|n| (format!("{n:03}{}", "-name".repeat(n % 7)), 100 + n as u64)).collect();
        for (n, (name, ino)) in names.iter().enumerate() {
            let text = format!("text {n}").into_bytes();
            list.push(file(*ino, bs, &text));
            files.push((format!("/many/{name}"), text));
        }
        list.push(folder(32, bs, &names.iter().map(|n| (n.0.as_str(), n.1)).collect::<Vec<_>>(), 2));
        list.push(File { mode: 0o120777, ..file(33, bs, b"small.txt") });
        list.push(File { mode: 0o010644, ..file(34, bs, b"") });
        files.push(("/link".into(), Vec::new()));
        files.push(("/pipe".into(), Vec::new()));
        let mut all: Vec<(&str, u64)> = root.iter().map(|n| (n.0.as_str(), n.1)).collect();
        all.extend([("link", 33), ("pipe", 34), ("again.txt", 13), ("Folder", 30), ("many", 32)]);
        list.push(folder(2, bs, &all, 2));
        let next = if version == 2 { 4 } else { 2 } * b.per_segment;
        b.checkpoint(&list, next);
    }
    if o.fsync {
        b.real(&content(8, bs), false);
        b.end_log(1 | 2 | 8, 4 * b.per_segment);
    }
    let (new, old) = (&points[2], &points[0]);
    let (first, second) = if o.behind { (old, old) } else if o.second_newer { (old, new) } else { (new, old) };
    b.supers(first, second);
    Image { data: b.data, meta: b.meta, files, folders: vec!["/Folder".into(), "/Folder/Ordner".into(), "/many".into()], deleted: Vec::new(), cluster: bs as u64 }
}

/// The place, the block and the count of blocks of the last log with a checkpoint.
pub fn last_log(data: &[u8], bs: usize) -> (usize, usize) {
    let at = if bs == 1024 { 8192 } else { 2048 } * 2 * bs;
    (at, u32::from_le_bytes(data[at + 40..at + 44].try_into().unwrap()) as usize)
}
