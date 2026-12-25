//! A small Reiser4 volume from the format description: large or short keys, nodes with or without a checksum, and changes that are only
//! in the journal.
use std::io::Write;

use crate::common::*;

pub const BS: usize = 4096;
const BLOCKS: usize = 1500;
const SUPER: usize = 17;

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Log {
    Empty,
    /// The newest blocks of the tree, the superblock and a block of a file are only in the journal, in two transactions.
    Open,
    /// The journal is damaged.
    Wrong,
}

#[derive(Clone, Copy, Debug)]
pub struct Form {
    pub large: bool,
    pub sums: bool,
    pub log: Log,
}
pub const LARGE: Form = Form { large: true, sums: false, log: Log::Empty };
pub const SHORT: Form = Form { large: false, ..LARGE };

/// Folder and kind, order, object, offset.
type Key = [u64; 4];
/// Folder, order, object.
type Object = (u64, u64, u64);

const STAT: u16 = 0;
const NAMES: u16 = 2;
const POINTER: u16 = 3;
const EXTENT: u16 = 5;
const TAIL: u16 = 6;
const PACKED: u16 = 7;

struct Volume {
    f: Form,
    data: Vec<u8>,
    next: usize,
    items: Vec<(Key, u16, Vec<u8>)>,
    tree: Vec<usize>,
}

/// CRC-32C without the inversion at the end, over all of a node but the sum.
fn sum(node: &[u8]) -> u32 {
    node[..28].iter().chain(&node[32..]).fold(!0u32, |c, b| (0..8).fold(c ^ u32::from(*b), |c, _| if c & 1 != 0 { 0x82F6_3B78 ^ (c >> 1) } else { c >> 1 }))
}

/// Right sums again in the damaged nodes.
pub fn fix(dev: &mut Patched) {
    let blocks: std::collections::BTreeSet<usize> = dev.patches.keys().map(|at| *at as usize / BS).collect();
    for from in blocks.into_iter().map(|b| b * BS) {
        let mut node = dev.base[from..from + BS].to_vec();
        if node[..2] != [1, 0] || &node[8..12] != b"SF4R" {
            continue;
        }
        for (at, v) in dev.patches.range(from as u64..(from + BS) as u64) {
            node[*at as usize - from] = *v;
        }
        for (i, v) in sum(&node).to_le_bytes().into_iter().enumerate() {
            dev.patches.insert((from + 28 + i) as u64, v);
        }
    }
}

fn adler(data: &[u8]) -> u32 {
    let (mut a, mut b) = (1u32, 0u32);
    for x in data {
        a = (a + u32::from(*x)) % 65521;
        b = (b + a) % 65521;
    }
    b << 16 | a
}

/// An LZO stream: 200 bytes, and then the same bytes again and again.
fn lzo(data: &[u8]) -> Vec<u8> {
    assert!(data.len() > 600 && data[200..].iter().zip(data).all(|(a, b)| a == b));
    let mut out = vec![17 + 200];
    out.extend(&data[..200]);
    out.push(0x20);
    let mut rest = data.len() - 200 - 2 - 31;
    while rest > 255 {
        out.push(0);
        rest -= 255;
    }
    out.push(rest as u8);
    out.extend((199u16 << 2).to_le_bytes());
    out.extend([0x11, 0, 0]);
    out
}

fn deflate(data: &[u8]) -> Vec<u8> {
    let mut e = flate2::write::DeflateEncoder::new(Vec::new(), flate2::Compression::fast());
    e.write_all(data).unwrap();
    e.finish().unwrap()
}

/// The three numbers of the key of a name, and whether the name is too long for them.
fn name_key(large: bool, name: &str) -> ([u64; 3], bool) {
    let n = name.as_bytes();
    let pack = |from: usize, room: usize| (0..room).fold(0u64, |v, i| v << 8 | u64::from(n.get(from + i).copied().unwrap_or(0)));
    // two long names of the test get the same key
    let hash = 0x1234_5678;
    let whole = if large { 23 } else { 15 };
    let long = n.len() > whole;
    // the highest bits group names by their end
    let first = pack(0, 7) | u64::from(long) << 56 | if name.ends_with(".o") { 1 << 57 } else { 0 };
    if large {
        ([first, pack(7, 8), if long { hash } else { pack(15, 8) }], long)
    } else {
        ([0, first, if long { hash } else { pack(7, 8) }], long)
    }
}

impl Volume {
    fn block(&mut self, data: &[u8]) -> usize {
        let n = self.next;
        self.next += 1;
        put(&mut self.data, n * BS, data);
        n
    }
    fn key(&self, k: &[u64]) -> Vec<u8> {
        k.iter().enumerate().filter(|(i, _)| self.f.large || *i != 1).flat_map(|(_, v)| v.to_le_bytes()).collect()
    }
    fn body(&mut self, o: Object, offset: usize, kind: u16, data: Vec<u8>) {
        self.items.push(([o.0 << 4 | 4, o.1, o.2, offset as u64], kind, data));
    }

    /// `link`: the target of a link. `slots`: (member, plugin).
    fn stat(&mut self, o: Object, mode: u16, size: usize, link: Option<&str>, slots: &[(u16, u16)]) {
        let nanos = o.2 % 2 == 1;
        let mask = 3 | u16::from(nanos) << 2 | u16::from(link.is_some()) << 3 | u16::from(!slots.is_empty()) << 4;
        let mut d = mask.to_le_bytes().to_vec();
        d.extend(mode.to_le_bytes());
        d.extend(1u32.to_le_bytes());
        d.extend((size as u64).to_le_bytes());
        let mut unix = [0; 28];
        p32(&mut unix, 8, 1_600_000_000);
        p32(&mut unix, 12, 1_700_000_000);
        d.extend(unix);
        if nanos {
            d.extend([9; 12]);
        }
        if let Some(l) = link {
            d.extend(l.as_bytes());
            d.push(0);
        }
        if !slots.is_empty() {
            d.extend((slots.len() as u16).to_le_bytes());
            for (a, b) in slots {
                d.extend(a.to_le_bytes());
                d.extend(b.to_le_bytes());
            }
        }
        self.items.push(([o.0 << 4 | 1, o.1, o.2, 0], STAT, d));
    }

    fn folder(&mut self, o: Object, parent: Object, names: &[(String, Object)], most: usize, slots: &[(u16, u16)]) {
        self.stat(o, 0o040_755, names.len() + 2, None, slots);
        let mut all = vec![([0; 3], None, o), (name_key(self.f.large, "..").0, None, parent)];
        for (name, child) in names {
            let (key, long) = name_key(self.f.large, name);
            all.push((key, long.then_some(name), *child));
        }
        all.sort_by_key(|a| a.0);
        for part in all.chunks(most) {
            let mut heads = (part.len() as u16).to_le_bytes().to_vec();
            let id = if self.f.large { 24 } else { 16 };
            let mut tail = Vec::new();
            for (key, name, child) in part {
                heads.extend(self.key(&[0, key[0], key[1], key[2]]).split_off(8));
                heads.extend(((2 + part.len() * (id + 2) + tail.len()) as u16).to_le_bytes());
                tail.extend(self.key(&[child.0 << 4 | 1, child.1, child.2]));
                if let Some(n) = name {
                    tail.extend(n.as_bytes());
                    tail.push(0);
                }
            }
            heads.extend(tail);
            let k = part[0].0;
            self.items.push(([o.2 << 4, k[0], k[1], k[2]], NAMES, heads));
        }
    }

    /// (block, count) as one item. The block 0 is a hole.
    fn extents(&mut self, o: Object, offset: usize, list: &[(usize, usize)]) {
        let d = list.iter().flat_map(|(a, n)| [(*a as u64).to_le_bytes(), (*n as u64).to_le_bytes()].concat()).collect();
        self.body(o, offset, EXTENT, d);
    }
    fn blocks(&mut self, data: &[u8]) -> usize {
        let at = self.next;
        for b in data.chunks(BS) {
            self.block(b);
        }
        at
    }

    /// One unit of a compressed file in items of at most `most` bytes.
    fn unit(&mut self, o: Object, offset: usize, shift: u8, stored: &[u8], sum: bool, most: usize) {
        let mut data = stored.to_vec();
        if sum {
            data.extend(adler(stored).to_le_bytes());
        }
        for (i, part) in data.chunks(most).enumerate() {
            self.body(o, offset + i * most, PACKED, [&[shift], part].concat());
        }
    }

    fn node(&mut self, level: u8, items: &[(Key, u16, Vec<u8>)]) -> usize {
        let mut b = vec![0; BS];
        let head = if self.f.sums { 32 } else { 28 };
        let size = if self.f.large { 38 } else { 30 };
        p16(&mut b, 0, u16::from(self.f.sums));
        p16(&mut b, 2, items.len() as u16);
        put(&mut b, 8, b"SF4R");
        b[26] = level;
        let mut at = head;
        for (i, (key, kind, data)) in items.iter().enumerate() {
            let h = BS - (i + 1) * size;
            put(&mut b, h, &self.key(key));
            p16(&mut b, h + size - 6, at as u16);
            p16(&mut b, h + size - 2, *kind);
            put(&mut b, at, data);
            at += data.len();
        }
        let room = BS - items.len() * size;
        assert!(at <= room);
        p16(&mut b, 4, (room - at) as u16);
        p16(&mut b, 6, at as u16);
        if self.f.sums {
            let s = sum(&b);
            p32(&mut b, 28, s);
        }
        let n = self.block(&b);
        self.tree.push(n);
        n
    }

    /// Writes the tree and gives its root and its height. Extents are in the level above the leaves.
    fn write_tree(&mut self) -> (usize, u8) {
        let mut items = std::mem::take(&mut self.items);
        items.sort_by_key(|i| i.0);
        let mut row: Vec<(Key, u16, Vec<u8>)> = Vec::new();
        let mut leaf: Vec<(Key, u16, Vec<u8>)> = Vec::new();
        let mut room = BS - 32;
        for item in items.into_iter().map(Some).chain([None]) {
            let extent = item.as_ref().is_some_and(|i| i.1 == EXTENT);
            let need = item.as_ref().map_or(0, |i| i.2.len() + 38);
            if !leaf.is_empty() && (item.is_none() || extent || need > room || leaf.len() == 12) {
                let at = self.node(1, &leaf);
                row.push((leaf[0].0, POINTER, (at as u64).to_le_bytes().to_vec()));
                leaf.clear();
                room = BS - 32;
            }
            let Some(item) = item else { break };
            if extent {
                row.push(item);
            } else {
                room -= need;
                leaf.push(item);
            }
        }
        let mut level = 1;
        while level == 1 || row.len() > 1 {
            level += 1;
            let mut up = Vec::new();
            for part in row.chunks(6) {
                let at = self.node(level, part);
                up.push((part[0].0, POINTER, (at as u64).to_le_bytes().to_vec()));
            }
            row = up;
        }
        (self.next - 1, level)
    }
}

pub const LONG: &str = "a very long name with more characters";

pub fn build(f: Form) -> Image {
    let mut v = Volume { f, data: vec![0; BLOCKS * BS], next: SUPER + 5, items: Vec::new(), tree: Vec::new() };
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let top = (41, 0, 42);
    let mut names: Vec<(String, Object)> = Vec::new();
    // the order of an object with a large key is a part of its first name
    let object = |folder: u64, id: u64, name: &str| (folder, if f.large { name_key(true, name).0[0] } else { 0 }, id);
    let mut add = |name: &str, id: u64| {
        names.push((name.into(), object(42, id, name)));
        names[names.len() - 1].1
    };

    let o = add("empty.txt", 100);
    v.stat(o, 0o100_644, 0, None, &[]);
    files.push(("/empty.txt".into(), Vec::new()));

    // a tail in more than one item, and names at the limit of a key
    for (i, name) in ["small.o", "fifteen charact", "sixteen characte", "23 characters 789 12345", "24 characters 789 123456", "Grüße 文.bin"].iter().enumerate() {
        let data = content(i as u64 + 1, 700 * i + 90);
        let o = add(name, 101 + i as u64);
        v.stat(o, 0o100_600, data.len(), None, &[]);
        for (n, part) in data.chunks(1500).enumerate() {
            v.body(o, n * 1500, TAIL, part.to_vec());
        }
        files.push((format!("/{name}"), data));
    }

    // two long names with the same key
    for i in 0..2 {
        let name = format!("{LONG} {i}");
        let data = content(20 + i, 40);
        let o = add(&name, 110 + i);
        v.stat(o, 0o100_644, 40, None, &[]);
        v.body(o, 0, TAIL, data.clone());
        files.push((format!("/{name}"), data));
    }

    // extents in three items, with a hole in an item, a range without an item and a range past the end
    let data = content(30, 20 * BS - 100);
    let o = add("pieces.bin", 120);
    let mut want = Vec::new();
    v.stat(o, 0o100_644, 30 * BS + 5, None, &[]);
    let a = v.blocks(&data[..5 * BS]);
    v.next += 3;
    let b = v.blocks(&data[5 * BS..9 * BS]);
    v.next += 1;
    let c = v.blocks(&data[9 * BS..]);
    v.extents(o, 0, &[(a, 5), (0, 2), (b, 4)]);
    v.extents(o, 11 * BS, &[(c, 1)]);
    v.extents(o, 15 * BS, &[(c + 1, 10)]);
    want.extend(&data[..5 * BS]);
    want.resize(7 * BS, 0);
    want.extend(&data[5 * BS..10 * BS]);
    want.resize(15 * BS, 0);
    want.extend(&data[10 * BS..]);
    want.resize(30 * BS + 5, 0);
    files.push(("/pieces.bin".into(), want));

    // a change from tails to extents that did not end
    let data = content(31, 3 * BS + 77);
    let o = add("mixed.bin", 121);
    v.stat(o, 0o110_644, data.len(), None, &[]);
    let at = v.blocks(&data[..2 * BS]);
    v.extents(o, 0, &[(at, 2)]);
    for (n, part) in data[2 * BS..].chunks(1000).enumerate() {
        v.body(o, 2 * BS + n * 1000, TAIL, part.to_vec());
    }
    files.push(("/mixed.bin".into(), data));

    // compressed files with each method and with different sizes of a unit
    let again = |seed: u64, len: usize| content(seed, 200).into_iter().cycle().take(len).collect::<Vec<u8>>();
    for (i, (name, method, shift)) in [("lzo.bin", None, 16u8), ("lzo small.bin", Some(0), 12), ("gzip.bin", Some(1), 15), ("zstd.bin", Some(2), 14)].into_iter().enumerate() {
        let i = i as u64;
        let size = 1usize << shift;
        let pack = |d: &[u8]| match method {
            None | Some(0) => lzo(d),
            Some(1) => deflate(d),
            _ => zstd::bulk::compress(d, 3).unwrap(),
        };
        let (one, two, last) = (again(40 + i, size), content(50 + i, size), again(60 + i, 2000));
        let o = add(name, 130 + i);
        let mut slots = vec![(0, 4)];
        slots.extend(method.map(|m| (10, m)));
        v.stat(o, 0o100_644, 4 * size + 2000, None, &slots);
        v.unit(o, 0, shift, &pack(&one), true, 111);
        // content that is not smaller has no sum
        v.unit(o, size, shift, &two, false, 1900);
        // then a unit that is a hole
        v.unit(o, 3 * size, shift, &pack(&one), true, 4000);
        v.unit(o, 4 * size, shift, &pack(&last), true, 4000);
        files.push((format!("/{name}"), [one.clone(), two, vec![0; size], one, last].concat()));
    }

    let o = add("link", 140);
    v.stat(o, 0o120_777, 7, Some("small.o"), &[]);
    files.push(("/link".into(), Vec::new()));
    let o = add("pipe", 141);
    v.stat(o, 0o010_644, 0, None, &[(0, 3)]);
    files.push(("/pipe".into(), Vec::new()));

    let folder = object(42, 200, "Folder");
    let many = object(42, 201, "many");
    let sub = object(200, 202, "Sub");
    let none = object(202, 203, "nothing");
    let first = names.iter().find(|n| n.0 == "small.o").unwrap().1;
    names.push(("Folder".into(), folder));
    names.push(("many".into(), many));
    v.folder(folder, top, &[("Sub".into(), sub), ("second name of a file.txt".into(), first)], 10, &[]);
    let deep = object(202, 204, "deep.txt");
    v.folder(sub, folder, &[("deep.txt".into(), deep), ("nothing".into(), none)], 10, &[]);
    v.folder(none, sub, &[], 10, &[]);
    v.stat(deep, 0o100_644, 70, None, &[]);
    v.body(deep, 0, TAIL, content(70, 70));
    files.push(("/Folder/Sub/deep.txt".into(), content(70, 70)));
    let list: Vec<_> = (0..300).map(|i| (format!("file {i}{}", if i % 3 == 0 { " with a long name.o" } else { "" }), i)).map(|(n, i)| (n.clone(), object(201, 1000 + i, &n))).collect();
    v.folder(many, top, &list, 33, &[]);
    for (i, (name, o)) in list.iter().enumerate() {
        let data = content(100 + i as u64, i % 50);
        v.stat(*o, 0o100_644, data.len(), None, &[]);
        if !data.is_empty() {
            v.body(*o, 0, TAIL, data.clone());
        }
        files.push((format!("/many/{name}"), data));
    }
    // the root folder tells the default plugins: LZO is number 0
    v.folder(top, (0, 0, 41), &names, 6, &[(0, 1), (8, 0), (10, 0), (12, 0)]);

    let (root, height) = v.write_tree();
    let d = &mut v.data;
    let m = 16 * BS;
    put(d, m, b"ReIsEr4");
    p16(d, m + 18, BS as u16);
    put(d, m + 36, b"reiser4 data");
    let s = SUPER * BS;
    p64(d, s, BLOCKS as u64);
    p64(d, s + 16, root as u64);
    p64(d, s + 32, files.len() as u64);
    put(d, s + 52, b"ReIsEr40FoRmAt");
    p16(d, s + 68, u16::from(height));
    p64(d, s + 72, u64::from(f.large));
    p32(d, s + 80, 2);
    p32(d, s + 84, u32::from(f.sums));
    let mut meta: Vec<(u64, u64)> = v.tree.iter().map(|n| ((n * BS) as u64, BS as u64)).collect();
    meta.extend([(m as u64, 52), (s as u64, 88), (((SUPER + 2) * BS) as u64, 8), (((SUPER + 3) * BS) as u64, 8)]);
    if f.log != Log::Empty {
        journal(&mut v, a, &mut meta);
    }
    assert!(v.next <= BLOCKS);
    let folders = ["/Folder", "/Folder/Sub", "/Folder/Sub/nothing", "/many"].map(String::from).to_vec();
    Image { data: v.data, meta, files, folders, deleted: Vec::new(), cluster: BS as u64 }
}

/// Moves the newest content of the tree, the superblock and one block of a file into the journal. `file`: a block of an extent.
fn journal(v: &mut Volume, file: usize, meta: &mut Vec<(u64, u64)>) {
    let mut blocks = v.tree.clone();
    blocks.extend([SUPER, file + 2]);
    let old = vec![0xA5; BS];
    let write = |v: &mut Volume, before: usize, list: &[(usize, Vec<u8>)], meta: &mut Vec<(u64, u64)>| {
        let copies: Vec<usize> = list.iter().map(|(_, d)| v.block(d)).collect();
        let head = v.next;
        // records with few pairs, so there is more than one
        let parts: Vec<Vec<(usize, usize)>> = list.iter().map(|l| l.0).zip(copies).collect::<Vec<_>>().chunks(40).map(<[_]>::to_vec).collect();
        let mut b = vec![0; BS];
        put(&mut b, 0, b"TxMagic4");
        p32(&mut b, 16, 1 + parts.len() as u32);
        p64(&mut b, 24, before as u64);
        p64(&mut b, 32, head as u64 + 1);
        v.block(&b);
        meta.push(((head * BS) as u64, 40));
        for (i, part) in parts.iter().enumerate() {
            let mut b = vec![0; BS];
            put(&mut b, 0, b"LogMagc4");
            p32(&mut b, 16, 1 + parts.len() as u32);
            p32(&mut b, 20, i as u32 + 1);
            p64(&mut b, 24, if i + 1 < parts.len() { v.next as u64 + 1 } else { head as u64 });
            for (n, (to, from)) in part.iter().enumerate() {
                p64(&mut b, 32 + n * 16, *to as u64);
                p64(&mut b, 40 + n * 16, *from as u64);
            }
            let at = v.block(&b);
            meta.push(((at * BS) as u64, 32 + 16 * part.len() as u64));
        }
        head
    };
    let newest: Vec<_> = blocks.iter().map(|n| (*n, v.data[n * BS..(n + 1) * BS].to_vec())).collect();
    let done = write(v, 0, &[(blocks[0], old.clone())], meta);
    let stale: Vec<_> = blocks[..2].iter().map(|n| (*n, old.clone())).collect();
    let one = write(v, done, &stale, meta);
    let two = write(v, one, &newest, meta);
    for n in &blocks {
        if *n == SUPER {
            // the old root
            p64(&mut v.data, n * BS + 16, 3);
        } else {
            put(&mut v.data, n * BS, &old);
        }
    }
    p64(&mut v.data, (SUPER + 2) * BS, two as u64);
    p64(&mut v.data, (SUPER + 3) * BS, done as u64);
    if v.f.log == Log::Wrong {
        v.data[one * BS] = 0;
    }
}
