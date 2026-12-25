//! A small UBIFS volume from the description of its nodes, alone or in an UBI image.
use crate::common::{btrfs::lzo_literals, content, Image, Patched, Rng};

pub const PEB: usize = 32 << 10;
const DATA_AT: usize = 4096;
const VID_AT: usize = 2048;
pub const LEB: usize = PEB - DATA_AT;
const UNIT: usize = 2048;
const LOG: usize = 2;
const MAIN: usize = 3 + LOG + 3;
const LEBS: usize = 90;
const BLOCK: usize = 4096;
pub const TIME: u64 = 1_700_000_000;
pub const LZO: u16 = 1;
pub const ZLIB: u16 = 2;
pub const ZSTD: u16 = 3;
const FANOUT: usize = 8;

type Key = (u32, u32);
type Place = (u32, u32, u32);

pub fn crc(data: &[u8]) -> u32 {
    data.iter().fold(!0, |c, b| (0..8).fold(c ^ u32::from(*b), |c, _| if c & 1 != 0 { 0xEDB8_8320 ^ (c >> 1) } else { c >> 1 }))
}

/// The hash of names that UBIFS took from ReiserFS.
fn r5(name: &[u8]) -> u32 {
    let mut a = 0u32;
    for b in name {
        let c = i32::from(*b as i8);
        a = a.wrapping_add((c << 4) as u32).wrapping_add((c >> 4) as u32).wrapping_mul(11);
    }
    let a = a & 0x1fff_ffff;
    if a <= 2 { a + 3 } else { a }
}

fn text(seed: u64, len: usize) -> Vec<u8> {
    let noise = content(seed, len);
    (0..len).map(|i| if i % 97 < 5 { noise[i] } else { b'a' + (i / 7 % 23) as u8 }).collect()
}

fn pack(method: u16, data: &[u8]) -> Vec<u8> {
    match method {
        LZO => lzo_literals(data),
        ZLIB => miniz_oxide::deflate::compress_to_vec(data, 6),
        ZSTD => zstd::stream::encode_all(data, 3).unwrap(),
        _ => data.to_vec(),
    }
}

#[derive(Clone, Copy, PartialEq)]
pub enum Journal {
    /// All changes are in the index.
    None,
    /// The volume was in use: the last changes are in the journal only.
    Open,
    /// As `Open`, and the last write is not whole.
    Torn,
}

pub struct Volume {
    blocks: Vec<Vec<u8>>,
    block: usize,
    sequence: u64,
    keys: Vec<(Key, Place)>,
    test_hash: bool,
}
impl Volume {
    fn node(&mut self, kind: u8, group: u8, body: &[u8]) -> Vec<u8> {
        self.sequence += 1;
        let mut n = [0x0610_1831u32.to_le_bytes(), [0; 4]].concat();
        n.extend(self.sequence.to_le_bytes());
        n.extend((24 + body.len() as u32).to_le_bytes());
        n.extend([kind, group, 0, 0]);
        n.extend(body);
        let sum = crc(&n[8..]);
        n[4..8].copy_from_slice(&sum.to_le_bytes());
        n
    }
    fn hash(&self, name: &[u8]) -> u32 {
        if self.test_hash {
            let mut b = [0; 4];
            let n = name.len().min(4);
            b[..n].copy_from_slice(&name[..n]);
            u32::from_le_bytes(b) & 0x1fff_ffff
        } else {
            r5(name)
        }
    }
    fn key(k: Key) -> Vec<u8> {
        [k.0.to_le_bytes(), k.1.to_le_bytes(), [0; 4], [0; 4]].concat()
    }
    #[allow(clippy::too_many_arguments)]
    fn inode(&mut self, ino: u32, mode: u32, size: usize, links: u32, flags: u32, data: &[u8], group: u8) -> (Key, Vec<u8>) {
        let mut b = Self::key((ino, 0));
        for v in [1, size as u64, TIME, TIME, TIME] {
            b.extend(v.to_le_bytes());
        }
        for v in [0, 0, 0, links, 0, 0, mode, flags, data.len() as u32, 0, 0, 0, 0] {
            b.extend(v.to_le_bytes());
        }
        b.extend([0; 28]);
        b.extend(data);
        ((ino, 0), self.node(0, group, &b))
    }
    fn name(&mut self, folder: u32, name: &[u8], ino: u64, kind: u8, group: u8) -> (Key, Vec<u8>) {
        let key = (folder, 2 << 29 | self.hash(name));
        let mut b = Self::key(key);
        b.extend(ino.to_le_bytes());
        b.extend([0, kind]);
        b.extend((name.len() as u16).to_le_bytes());
        b.extend([0; 4]);
        b.extend(name);
        b.push(0);
        (key, self.node(2, group, &b))
    }
    fn data(&mut self, ino: u32, block: usize, method: u16, data: &[u8]) -> (Key, Vec<u8>) {
        let key = (ino, 1 << 29 | block as u32);
        let mut b = Self::key(key);
        b.extend((data.len() as u32).to_le_bytes());
        b.extend(method.to_le_bytes());
        b.extend([0; 2]);
        b.extend(pack(method, data));
        (key, self.node(1, 0, &b))
    }
    fn cut(&mut self, ino: u32, old: usize, new: usize) -> (Key, Vec<u8>) {
        let mut b = ino.to_le_bytes().to_vec();
        b.extend([0; 12]);
        b.extend((old as u64).to_le_bytes());
        b.extend((new as u64).to_le_bytes());
        ((0, 0), self.node(4, 0, &b))
    }
    /// Fills the block to a whole unit with a node for unused space, as each write does.
    fn fill(&mut self) {
        let mut b = std::mem::take(&mut self.blocks[self.block]);
        self.pad(&mut b);
        self.blocks[self.block] = b;
    }
    fn pad(&mut self, b: &mut Vec<u8>) {
        b.resize(b.len().next_multiple_of(8), 0);
        let end = b.len().next_multiple_of(UNIT);
        let gap = end - b.len();
        if gap >= 28 {
            b.extend(self.node(5, 0, &(gap as u32 - 28).to_le_bytes()));
            b.resize(end, 0);
        } else {
            b.resize(end, 0xce);
        }
    }
    fn put(&mut self, n: &[u8]) -> Place {
        if self.blocks[self.block].len() + n.len() + 8 > LEB {
            self.fill();
            self.block += 1;
        }
        let b = &mut self.blocks[self.block];
        let at = (self.block as u32, b.len() as u32, n.len() as u32);
        b.extend(n);
        b.resize(b.len().next_multiple_of(8), 0);
        at
    }
    fn add(&mut self, (key, n): (Key, Vec<u8>)) {
        let at = self.put(&n);
        self.keys.push((key, at));
    }
    fn file(&mut self, folder: u32, name: &str, ino: u32, data: &[u8], method: u16) {
        let n = self.name(folder, name.as_bytes(), u64::from(ino), 0, 0);
        self.add(n);
        let n = self.inode(ino, 0o100_644, data.len(), 1, 1, &[], 0);
        self.add(n);
        for (i, part) in data.chunks(BLOCK).enumerate() {
            let n = self.data(ino, i, method, part);
            self.add(n);
        }
    }
    /// Writes the index of all nodes. The result is its root.
    fn commit(&mut self) -> Place {
        self.fill();
        self.block += 1;
        let mut list = std::mem::take(&mut self.keys);
        list.sort();
        let mut level = 0u16;
        loop {
            let mut next = Vec::new();
            for part in list.chunks(FANOUT) {
                let mut b = [(part.len() as u16).to_le_bytes(), level.to_le_bytes()].concat();
                for (key, at) in part {
                    for v in [at.0, at.1, at.2, key.0, key.1] {
                        b.extend(v.to_le_bytes());
                    }
                }
                let n = self.node(9, 0, &b);
                next.push((part[0].0, self.put(&n)));
            }
            if next.len() == 1 {
                self.fill();
                self.block += 1;
                return next[0].1;
            }
            list = next;
            level += 1;
        }
    }
}

pub struct Options {
    pub journal: Journal,
    pub test_hash: bool,
    pub flags: u32,
}
pub const PLAIN: Options = Options { journal: Journal::None, test_hash: false, flags: 0 };

/// The logical blocks of a volume, and what a reader finds in it.
pub fn volume(o: &Options) -> (Vec<Vec<u8>>, Image) {
    let mut v = Volume { blocks: vec![Vec::new(); LEBS], block: MAIN, sequence: 1000, keys: Vec::new(), test_hash: o.test_hash };
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let n = v.inode(1, 0o040_755, 0, 3, 1, &[], 0);
    v.add(n);
    let list = [
        ("empty", Vec::new(), 0),
        ("small.txt", b"hello flash".to_vec(), 0),
        ("plain.bin", content(3, 5 * BLOCK + 77), 0),
        ("lzo.bin", text(4, 3 * BLOCK + 500), LZO),
        ("zlib.bin", text(5, 9 * BLOCK + 123), ZLIB),
        ("zstd.bin", text(6, 40 * BLOCK + 9), ZSTD),
        ("\u{fc}ml\u{e4}ut \u{65e5}\u{672c}.txt", text(8, 100), 0),
    ];
    for (i, (name, data, method)) in list.iter().enumerate() {
        v.file(1, name, 64 + i as u32, data, *method);
        files.push((format!("/{name}"), data.clone()));
    }
    // blocks 1 and 3 to 6 are holes
    let mut want = vec![0; 8 * BLOCK - 5];
    want[..BLOCK].copy_from_slice(&content(9, BLOCK));
    want[2 * BLOCK..3 * BLOCK].copy_from_slice(&content(10, BLOCK));
    want[7 * BLOCK..].copy_from_slice(&content(11, BLOCK - 5));
    let n = v.name(1, b"sparse.bin", 80, 0, 0);
    v.add(n);
    let n = v.inode(80, 0o100_600, want.len(), 1, 0, &[], 0);
    v.add(n);
    for i in [7, 0, 2] {
        let n = v.data(80, i, 0, &want[i * BLOCK..((i + 1) * BLOCK).min(want.len())]);
        v.add(n);
    }
    files.push(("/sparse.bin".into(), want));
    for (folder, name, ino) in [(1, "Folder", 90), (90, "Nested", 91), (1, "many", 92)] {
        let n = v.name(folder, name.as_bytes(), ino, 1, 0);
        v.add(n);
        let n = v.inode(ino as u32, 0o040_755, 0, 2, 1, &[], 0);
        v.add(n);
    }
    v.file(91, "deep.txt", 93, b"deep", 0);
    files.push(("/Folder/Nested/deep.txt".into(), b"deep".to_vec()));
    let n = v.name(1, b"link", 94, 2, 0);
    v.add(n);
    let n = v.inode(94, 0o120_777, 9, 1, 1, b"small.txt", 0);
    v.add(n);
    files.push(("/link".into(), Vec::new()));
    let n = v.name(1, b"pipe", 95, 5, 0);
    v.add(n);
    let n = v.inode(95, 0o010_644, 0, 1, 1, &[], 0);
    v.add(n);
    files.push(("/pipe".into(), Vec::new()));
    for i in 0..300u32 {
        let name = format!("file number {i:04}");
        let data = text(u64::from(i), i as usize);
        v.file(92, &name, 1000 + i, &data, 0);
        files.push((format!("/many/{name}"), data));
    }
    if o.journal != Journal::None {
        v.file(1, "gone.txt", 600, b"gone", 0);
        v.file(1, "before", 601, b"moved", 0);
        v.file(1, "grow.bin", 602, b"start", 0);
    }
    let root = v.commit();

    // the log: the start of the commit, then the journal
    let mut log = v.node(10, 0, &7u64.to_le_bytes());
    let commit = v.sequence;
    v.pad(&mut log);
    if o.journal != Journal::None {
        let mut set = |path: &str, data: Vec<u8>| {
            files.retain(|f| f.0 != path);
            files.push((path.into(), data));
        };
        let first = v.block;
        // a new file, whose nodes are one group
        let mut nodes = vec![v.name(1, b"new.txt", 700, 0, 1), v.inode(700, 0o100_644, 0, 1, 1, &[], 1), v.inode(1, 0o040_755, 0, 3, 1, &[], 2)];
        nodes.push(v.data(700, 0, 0, b"new"));
        nodes.push(v.inode(700, 0o100_644, 3, 1, 1, &[], 0));
        set("/new.txt", b"new".to_vec());
        // a block of a file that is in the index
        let mut data = content(3, 5 * BLOCK + 77);
        data[BLOCK..2 * BLOCK].copy_from_slice(&text(12, BLOCK));
        nodes.push(v.data(66, 1, ZLIB, &data[BLOCK..2 * BLOCK]));
        set("/plain.bin", data);
        // shorter, then longer with a hole
        let mut data = text(5, 9 * BLOCK + 123);
        nodes.push(v.cut(68, data.len(), 5000));
        data.truncate(5000);
        nodes.push(v.data(68, 1, ZSTD, &data[BLOCK..]));
        data.resize(5 * BLOCK, 0);
        data.extend(b"end");
        nodes.push(v.data(68, 5, 0, b"end"));
        nodes.push(v.inode(68, 0o100_644, data.len(), 1, 1, &[], 0));
        set("/zlib.bin", data);
        // removed
        nodes.push(v.name(1, b"gone.txt", 0, 0, 1));
        nodes.push(v.inode(600, 0o100_644, 4, 0, 1, &[], 2));
        // moved
        nodes.push(v.name(90, b"after", 601, 0, 1));
        nodes.push(v.name(1, b"before", 0, 0, 2));
        set("/Folder/after", b"moved".to_vec());
        // content that is longer than its inode tells: Linux corrects the size
        nodes.push(v.data(602, 0, 0, &content(13, BLOCK)));
        set("/grow.bin", content(13, BLOCK));
        // enough for a second part of the journal
        for i in 0..8 {
            nodes.push(v.name(1, format!("late {i}").as_bytes(), 710 + i, 0, 1));
            nodes.push(v.inode(710 + i as u32, 0o100_644, BLOCK, 1, 1, &[], 2));
            nodes.push(v.data(710 + i as u32, 0, 0, &content(20 + i, BLOCK)));
            set(&format!("/late {i}"), content(20 + i, BLOCK));
        }
        for (_, n) in nodes {
            v.put(&n);
        }
        if o.journal == Journal::Torn {
            // a group without its last node, and a node that is not whole
            let (_, a) = v.name(1, b"half", 800, 0, 1);
            v.put(&a);
            let (_, mut b) = v.inode(800, 0o100_644, 0, 1, 1, &[], 2);
            b[50] ^= 1;
            v.put(&b);
        } else {
            v.fill();
        }
        for block in first..=v.block {
            let mut b = Vec::new();
            for n in [block as u32, 0, 1 + (block - first) as u32 % 2] {
                b.extend(n.to_le_bytes());
            }
            b.extend([0; 28]);
            let mut n = v.node(8, 0, &b);
            v.pad(&mut n);
            log.extend(n);
        }
    }
    v.blocks[4] = log;
    // the older part of the log
    let now = v.sequence;
    v.sequence = commit - 100;
    v.blocks[3] = v.node(10, 0, &6u64.to_le_bytes());
    v.sequence = now;

    let mut m = Vec::new();
    for n in [2000u64, 7] {
        m.extend(n.to_le_bytes());
    }
    let dirty = u32::from(o.journal != Journal::None);
    for n in [dirty, 4, root.0, root.1, root.2, MAIN as u32, MAIN as u32, 0] {
        m.extend(n.to_le_bytes());
    }
    m.resize(512 - 24, 0);
    // an older master node is before the right one, with an index that is not there
    let mut old = m.clone();
    old[24] = 0xff;
    let mut master = v.node(7, 0, &old);
    v.pad(&mut master);
    let good = v.node(7, 0, &m);
    v.blocks[2] = [&master[..], &good].concat();
    // the first copy can be damaged
    let mut torn = good;
    torn[400] ^= 1;
    v.blocks[1] = [&master[..], &torn].concat();

    let mut s = vec![0, 0, u8::from(o.test_hash), 0];
    for n in [o.flags, UNIT as u32, LEB as u32, LEBS as u32, LEBS as u32, 1 << 20, 0, LOG as u32, 2, 1, 1, FANOUT as u32, 0, 5] {
        s.extend(n.to_le_bytes());
    }
    s.resize(4096 - 24, 0);
    v.blocks[0] = v.node(6, 0, &s);
    let folders = ["/Folder", "/Folder/Nested", "/many"].map(String::from).to_vec();
    (v.blocks, Image { data: Vec::new(), meta: Vec::new(), files, folders, deleted: Vec::new(), cluster: 4096 })
}

/// The structures of an image: all nodes, but of the content only the first bytes.
fn meta(data: &[u8]) -> Vec<(u64, u64)> {
    let nodes = (0..data.len() / 8).map(|i| i * 8).filter(|at| data[*at..].starts_with(&0x0610_1831u32.to_le_bytes()));
    nodes.map(|at| (at as u64, u64::from(u32::from_le_bytes(data[at + 16..at + 20].try_into().unwrap())).min(if data[at + 20] == 1 { 70 } else { 512 }))).collect()
}

/// The image of one volume, as mkfs.ubifs writes it.
pub fn build(o: &Options) -> Image {
    let (blocks, mut image) = volume(o);
    for mut b in blocks {
        b.resize(LEB, 0xff);
        image.data.extend(b);
    }
    image.meta = meta(&image.data);
    image
}

fn sealed(mut h: Vec<u8>) -> Vec<u8> {
    let sum = crc(&h);
    h.extend(sum.to_be_bytes());
    h
}
fn ec() -> Vec<u8> {
    let mut h = b"UBI#\x01\0\0\0".to_vec();
    h.extend(3u64.to_be_bytes());
    for n in [VID_AT as u32, DATA_AT as u32, 77] {
        h.extend(n.to_be_bytes());
    }
    h.resize(60, 0);
    sealed(h)
}
/// `copy`: the length and the checksum of a block that UBI moved.
fn vid(volume: u32, block: u32, sequence: u64, copy: Option<(u32, u32)>) -> Vec<u8> {
    let mut h = b"UBI!\x01\x01".to_vec();
    h.extend([u8::from(copy.is_some()), 0]);
    let (size, sum) = copy.unwrap_or((0, 0));
    for n in [volume, block, 0, size, 0, 0, sum, 0] {
        h.extend(n.to_be_bytes());
    }
    h.extend(sequence.to_be_bytes());
    h.resize(60, 0);
    sealed(h)
}
fn peb(vid: Option<&[u8]>, data: &[u8]) -> Vec<u8> {
    let mut p = vec![0xff; PEB];
    p[..64].copy_from_slice(&ec());
    if let Some(v) = vid {
        p[VID_AT..VID_AT + 64].copy_from_slice(v);
    }
    p[DATA_AT..DATA_AT + data.len()].copy_from_slice(data);
    p
}

/// An UBI image with these volumes (number, name, blocks). The blocks have no order, and old copies are between them.
pub fn ubi(volumes: &[(u32, &str, Vec<Vec<u8>>)]) -> Vec<u8> {
    let mut table = Vec::new();
    for i in 0..128 {
        let mut r = vec![0; 168];
        if let Some((_, name, _)) = volumes.iter().find(|v| v.0 == i) {
            r[3] = 90;
            r[12] = 1;
            r[15] = name.len() as u8;
            r[16..16 + name.len()].copy_from_slice(name.as_bytes());
        }
        table.extend(sealed(r));
    }
    let mut list = vec![peb(Some(&vid(0x7fff_efff, 0, 1, None)), &table), peb(Some(&vid(0x7fff_efff, 1, 2, None)), &table), peb(None, &[]), vec![0; PEB]];
    let mut sequence = 1000;
    for (n, _, blocks) in volumes {
        for (i, b) in blocks.iter().enumerate().filter(|b| !b.1.is_empty()) {
            sequence += 10;
            let i = i as u32;
            list.push(peb(Some(&vid(*n, i, sequence, None)), b));
            match i % 5 {
                // older content
                0 => list.push(peb(Some(&vid(*n, i, sequence - 900, None)), &content(u64::from(i), 9000))),
                // a move that did not end, and one that did
                1 => list.push(peb(Some(&vid(*n, i, sequence + 5, Some((9000, 1)))), &content(u64::from(i), 9000))),
                2 => {
                    list.push(peb(Some(&vid(*n, i, sequence - 5, None)), &b[..b.len() / 2]));
                    list.push(peb(Some(&vid(*n, i, sequence + 5, Some((b.len() as u32, crc(b))))), b));
                }
                _ => {}
            }
        }
    }
    // the first block stays the first
    let mut r = Rng(99);
    for i in (2..list.len()).rev() {
        list.swap(i, 1 + r.below(i as u64) as usize);
    }
    list.concat()
}

pub fn build_ubi(o: &Options) -> Image {
    let (blocks, mut image) = volume(o);
    image.data = ubi(&[(0, "rootfs", blocks)]);
    image.meta = meta(&image.data);
    image.meta.extend((0..image.data.len() / PEB).flat_map(|i| [((i * PEB) as u64, 64), ((i * PEB + VID_AT) as u64, 64)]));
    image
}

/// Right checksums again for each damaged node and header.
pub fn sums(dev: &mut Patched) {
    let base = dev.base.clone();
    let get = |dev: &Patched, at: usize, len: usize| {
        let mut n = base[at..at + len].to_vec();
        for (a, b) in dev.patches.range(at as u64..(at + len) as u64) {
            n[*a as usize - at] = *b;
        }
        n
    };
    let mut done = std::collections::HashSet::new();
    let places: Vec<usize> = dev.patches.keys().map(|a| *a as usize).collect();
    for p in places {
        // the node that starts before this place
        let Some(at) = (0..=p / 8).rev().take(600).map(|i| i * 8).find(|at| base[*at..].starts_with(&0x0610_1831u32.to_le_bytes()) || base[*at..].starts_with(b"UBI")) else { continue };
        if !done.insert(at) {
            continue;
        }
        let (sum, place) = if base[at..].starts_with(b"UBI") {
            (crc(&get(dev, at, 60)).to_be_bytes(), at + 60)
        } else {
            let len = u32::from_le_bytes(get(dev, at + 16, 4).try_into().unwrap()) as usize;
            if len < 24 || at.saturating_add(len) > base.len() {
                continue;
            }
            (crc(&get(dev, at, len)[8..]).to_le_bytes(), at + 4)
        };
        dev.patches.extend(sum.iter().enumerate().map(|(i, b)| ((place + i) as u64, *b)));
    }
}
