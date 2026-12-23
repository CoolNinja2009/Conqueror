//! A small btrfs volume from the format description: two chunks with logical addresses, a tree of chunks, a tree of
//! roots, the top tree with two leaves and one subvolume.
use std::collections::BTreeMap;
use std::io::Write;

use super::*;

pub const BS: usize = 4096;
const SIZE: usize = 2 << 20;
/// Logical start, place and length of the chunk of the system and of the chunk of all other blocks.
const SYSTEM: (u64, u64, u64) = (0x10_0000, 0x2_0000, 0x2_0000);
const MAIN: (u64, u64, u64) = (0x100_0000, 0x4_0000, 0x1c_0000);

type Key = (u64, u8, u64);
type Items = BTreeMap<Key, Vec<u8>>;

struct Volume {
    data: Vec<u8>,
    meta: Vec<(u64, u64)>,
    /// The next free logical address of the main chunk.
    next: u64,
}

fn place(logical: u64) -> usize {
    let c = if logical >= MAIN.0 { MAIN } else { SYSTEM };
    (c.1 + logical - c.0) as usize
}

fn key(k: Key) -> Vec<u8> {
    let mut out = k.0.to_le_bytes().to_vec();
    out.push(k.1);
    out.extend(k.2.to_le_bytes());
    out
}

impl Volume {
    fn space(&mut self, len: usize) -> u64 {
        let at = self.next;
        self.next += len.next_multiple_of(BS) as u64;
        at
    }
    fn data(&mut self, content: &[u8]) -> u64 {
        let at = self.space(content.len().max(1));
        put(&mut self.data, place(at), content);
        at
    }

    fn node(&mut self, at: u64, level: u8, count: usize, body: &[(usize, Vec<u8>)]) {
        let mut b = vec![0; BS];
        p64(&mut b, 48, at);
        p32(&mut b, 96, count as u32);
        b[100] = level;
        for (from, part) in body {
            put(&mut b, *from, part);
        }
        put(&mut self.data, place(at), &b);
        self.meta.push((place(at) as u64, BS as u64));
    }

    fn leaf(&mut self, at: u64, items: &[(&Key, &Vec<u8>)]) {
        let mut body = Vec::new();
        let mut end = BS - 101;
        for (i, (k, v)) in items.iter().enumerate() {
            end -= v.len();
            let mut head = key(**k);
            head.extend((end as u32).to_le_bytes());
            head.extend((v.len() as u32).to_le_bytes());
            body.push((101 + i * 25, head));
            body.push((101 + end, v.to_vec()));
        }
        assert!(101 + items.len() * 25 < 101 + end, "the leaf is full");
        self.node(at, 0, items.len(), &body);
    }

    /// A tree with at most `most` items in a leaf. Gives the logical address of its root.
    fn tree(&mut self, items: &Items, most: usize) -> u64 {
        let list: Vec<(&Key, &Vec<u8>)> = items.iter().collect();
        let mut children = Vec::new();
        for part in list.chunks(most) {
            let at = self.space(BS);
            self.leaf(at, part);
            children.push((*part[0].0, at));
        }
        if children.len() == 1 {
            return children[0].1;
        }
        let at = self.space(BS);
        let body: Vec<(usize, Vec<u8>)> = children
            .iter()
            .enumerate()
            .map(|(i, (k, child))| {
                let mut p = key(*k);
                p.extend(child.to_le_bytes());
                (101 + i * 33, p)
            })
            .collect();
        self.node(at, 1, children.len(), &body);
        at
    }
}

fn inode(size: u64, mode: u32) -> Vec<u8> {
    let mut b = vec![0; 160];
    p64(&mut b, 16, size);
    p32(&mut b, 52, mode);
    p64(&mut b, 136, 1_700_000_000);
    b
}

fn name(items: &mut Items, folder: u64, index: u64, text: &str, target: u64, subvolume: bool) {
    let mut v = key((target, if subvolume { 132 } else { 1 }, 0));
    v.extend([0; 8]);
    v.extend(0u16.to_le_bytes());
    v.extend((text.len() as u16).to_le_bytes());
    v.push(1);
    v.extend(text.as_bytes());
    items.insert((folder, 96, index), v);
}

fn head(ram: u64, method: u8, kind: u8) -> Vec<u8> {
    let mut v = vec![0; 21];
    p64(&mut v, 8, ram);
    v[16] = method;
    v[20] = kind;
    v
}

fn extent(ram: u64, method: u8, kind: u8, disk: u64, size: u64, offset: u64, length: u64) -> Vec<u8> {
    let mut v = head(ram, method, kind);
    for n in [disk, size, offset, length] {
        v.extend(n.to_le_bytes());
    }
    v
}

/// Content that a compressor can make smaller.
fn text(seed: u64, len: usize) -> Vec<u8> {
    let words = content(seed, 97);
    (0..len).map(|i| words[(i / 3 + i % 11) % 97]).collect()
}

fn zlib(data: &[u8]) -> Vec<u8> {
    let mut e = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
    e.write_all(data).unwrap();
    e.finish().unwrap()
}

/// An LZO1X stream with literals only, for 19 to 4096 bytes.
pub fn lzo_literals(data: &[u8]) -> Vec<u8> {
    let mut rest = data.len() - 18;
    let mut out = vec![0];
    while rest > 255 {
        out.push(0);
        rest -= 255;
    }
    out.push(rest as u8);
    out.extend(data);
    out.extend([0x11, 0, 0]);
    out
}

/// The form of btrfs: the total length, then each sector with its length. A length never crosses a sector.
fn lzo_framed(sectors: &[&[u8]]) -> Vec<u8> {
    let mut out = vec![0; 4];
    for s in sectors {
        let part = lzo_literals(s);
        if BS - out.len() % BS < 4 {
            out.resize(out.len().next_multiple_of(BS), 0);
        }
        out.extend((part.len() as u32).to_le_bytes());
        out.extend(part);
    }
    let total = out.len() as u32;
    p32(&mut out, 0, total);
    out
}

pub fn build() -> Image {
    let mut v = Volume { data: vec![0; SIZE], meta: Vec::new(), next: MAIN.0 };
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let mut top = Items::new();
    top.insert((256, 1, 0), inode(0, 0o040_755));
    let names = ["inline.txt", "plain.bin", "zlib.bin", "zstd.bin", "lzo.bin", "inline zstd", "link", "Folder"];
    for (i, n) in names.iter().enumerate() {
        name(&mut top, 256, 2 + i as u64, n, 257 + i as u64, false);
    }
    name(&mut top, 256, 20, "Sub volume", 300, true);

    let small = text(1, 900);
    top.insert((257, 1, 0), inode(900, 0o100_644));
    top.insert((257, 108, 0), [head(900, 0, 0), small.clone()].concat());
    files.push(("/inline.txt".into(), small));

    // two pieces, a hole, a gap without an item and space that is not written
    let (a, b, c) = (content(2, 2 * BS), content(3, BS), content(4, BS));
    let (at_a, at_b, at_c) = (v.data(&a), v.data(&b), v.data(&c));
    let size = 7 * BS - 10;
    let mut want = vec![0; size];
    want[..2 * BS].copy_from_slice(&a);
    want[5 * BS..6 * BS].copy_from_slice(&b);
    top.insert((258, 1, 0), inode(size as u64, 0o100_644));
    let b2 = 2 * BS as u64;
    top.insert((258, 108, 0), extent(b2, 0, 1, at_a, b2, 0, b2));
    top.insert((258, 108, b2), extent(BS as u64, 0, 1, 0, 0, 0, BS as u64));
    top.insert((258, 108, 5 * BS as u64), extent(BS as u64, 0, 1, at_b, BS as u64, 0, BS as u64));
    top.insert((258, 108, 6 * BS as u64), extent(BS as u64, 0, 2, at_c, BS as u64, 0, BS as u64));
    files.push(("/plain.bin".into(), want));

    // zlib: one whole unit and a part of a second one
    let (first, second) = (text(5, 32 * BS), text(6, 4 * BS));
    let size = 34 * BS;
    let (za, zb) = (zlib(&first), zlib(&second));
    let (at_a, at_b) = (v.data(&za), v.data(&zb));
    top.insert((259, 1, 0), inode(size as u64, 0o100_644));
    let pad = |n: usize| n.next_multiple_of(BS) as u64;
    top.insert((259, 108, 0), extent(32 * BS as u64, 1, 1, at_a, pad(za.len()), 0, 32 * BS as u64));
    top.insert((259, 108, 32 * BS as u64), extent(4 * BS as u64, 1, 1, at_b, pad(zb.len()), BS as u64, 2 * BS as u64));
    files.push(("/zlib.bin".into(), [&first[..], &second[BS..3 * BS]].concat()));

    let plain = text(7, 8 * BS);
    let packed = zstd::bulk::compress(&plain, 3).unwrap();
    let at = v.data(&packed);
    let size = 8 * BS - 77;
    top.insert((260, 1, 0), inode(size as u64, 0o100_644));
    top.insert((260, 108, 0), extent(8 * BS as u64, 3, 1, at, pad(packed.len()), 0, 8 * BS as u64));
    files.push(("/zstd.bin".into(), plain[..size].to_vec()));

    // lzo: the first stream ends 2 bytes before a sector ends, so the next length is in the next sector
    let plain = content(8, 3 * BS - 200);
    let packed = lzo_framed(&[&plain[..4066], &plain[4066..8000], &plain[8000..]]);
    assert_eq!(packed[4094..4096], [0, 0]);
    let at = v.data(&packed);
    let size = plain.len();
    top.insert((261, 1, 0), inode(size as u64, 0o100_644));
    top.insert((261, 108, 0), extent(size as u64, 2, 1, at, pad(packed.len()), 0, size as u64));
    files.push(("/lzo.bin".into(), plain));

    let plain = text(9, 3000);
    top.insert((262, 1, 0), inode(3000, 0o100_644));
    top.insert((262, 108, 0), [head(3000, 3, 0), zstd::bulk::compress(&plain, 3).unwrap()].concat());
    files.push(("/inline zstd".into(), plain));

    top.insert((263, 1, 0), inode(9, 0o120_777));
    top.insert((263, 108, 0), [head(9, 0, 0), b"plain.bin".to_vec()].concat());
    files.push(("/link".into(), Vec::new()));
    top.insert((264, 1, 0), inode(0, 0o040_755));
    name(&mut top, 264, 2, "empty", 265, false);
    top.insert((265, 1, 0), inode(0, 0o100_644));
    files.push(("/Folder/empty".into(), Vec::new()));

    let mut sub = Items::new();
    sub.insert((256, 1, 0), inode(0, 0o040_755));
    name(&mut sub, 256, 2, "in the subvolume", 257, false);
    // the entry that a snapshot has for a subvolume below it: it has no reference
    name(&mut sub, 256, 3, "not here", 300, true);
    let inner = text(10, 500);
    sub.insert((257, 1, 0), inode(500, 0o100_644));
    sub.insert((257, 108, 0), [head(500, 0, 0), inner.clone()].concat());
    files.push(("/Sub volume/in the subvolume".into(), inner));

    let top_root = v.tree(&top, 9);
    let sub_root = v.tree(&sub, 20);
    let mut roots = Items::new();
    for (id, at) in [(5, top_root), (300, sub_root)] {
        let mut item = vec![0; 439];
        p64(&mut item, 168, 256);
        p64(&mut item, 176, at);
        roots.insert((id, 132, 0), item);
    }
    roots.insert((5, 156, 300), vec![0; 30]);
    let root = v.tree(&roots, 20);

    let chunk = |c: (u64, u64, u64), kind: u64, copies: &[u64]| {
        let mut item = vec![0; 48];
        p64(&mut item, 0, c.2);
        p64(&mut item, 24, kind);
        p16(&mut item, 44, copies.len() as u16);
        for at in copies {
            item.extend(1u64.to_le_bytes());
            item.extend(at.to_le_bytes());
            item.extend([0; 16]);
        }
        item
    };
    // the chunk of the system has two copies (DUP)
    let system = chunk(SYSTEM, 2 | 0x20, &[SYSTEM.1, SYSTEM.1]);
    let mut chunks = Items::new();
    chunks.insert((256, 228, SYSTEM.0), system.clone());
    chunks.insert((256, 228, MAIN.0), chunk(MAIN, 1, &[MAIN.1]));
    let list: Vec<(&Key, &Vec<u8>)> = chunks.iter().collect();
    v.leaf(SYSTEM.0, &list);

    let mut s = vec![0; 4096];
    p64(&mut s, 48, 0x10000);
    put(&mut s, 0x40, b"_BHRfS_M");
    p64(&mut s, 80, root);
    p64(&mut s, 88, SYSTEM.0);
    p64(&mut s, 112, SIZE as u64);
    p64(&mut s, 136, 1);
    p32(&mut s, 144, BS as u32);
    p32(&mut s, 148, BS as u32);
    let array = [key((256, 228, SYSTEM.0)), system].concat();
    p32(&mut s, 160, array.len() as u32);
    p64(&mut s, 188, 0x8 | 0x10 | 0x200);
    p64(&mut s, 201, 1);
    put(&mut s, 299, b"linux data");
    put(&mut s, 811, &array);
    put(&mut v.data, 0x10000, &s);
    v.meta.push((0x10000, 1024));
    assert!(v.next - MAIN.0 <= MAIN.2);

    let folders = ["/Folder", "/Sub volume"].map(String::from).to_vec();
    Image { data: v.data, meta: v.meta, files, folders, deleted: Vec::new(), cluster: BS as u64 }
}
