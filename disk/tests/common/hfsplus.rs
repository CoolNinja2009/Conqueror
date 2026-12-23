//! A small HFS+ volume from the format description (Technical Note 1150): catalog, extents file, attributes,
//! a journal, hard links and compressed files.
use std::io::Write;

use super::*;

pub const BS: usize = 4096;
const BLOCKS: usize = 512;
const EPOCH: u32 = 2_082_844_800;

fn b16(v: u16) -> [u8; 2] {
    v.to_be_bytes()
}
fn b32(v: u32) -> [u8; 4] {
    v.to_be_bytes()
}
fn p16b(b: &mut [u8], at: usize, v: u16) {
    put(b, at, &b16(v));
}
fn p32b(b: &mut [u8], at: usize, v: u32) {
    put(b, at, &b32(v));
}
fn p64b(b: &mut [u8], at: usize, v: u64) {
    put(b, at, &v.to_be_bytes());
}

struct Volume {
    data: Vec<u8>,
    meta: Vec<(u64, u64)>,
    used: Vec<bool>,
    next: usize,
}

type Runs = Vec<(u32, u32)>;

impl Volume {
    fn take(&mut self, blocks: usize) -> u32 {
        let at = self.next;
        self.next += blocks;
        self.used[at..at + blocks].fill(true);
        at as u32
    }
    /// Writes the content in one piece.
    fn store(&mut self, content: &[u8]) -> Runs {
        if content.is_empty() {
            return Vec::new();
        }
        let n = content.len().div_ceil(BS);
        let at = self.take(n);
        put(&mut self.data, at as usize * BS, content);
        vec![(at, n as u32)]
    }

    /// The fork data of 80 bytes, with the first 8 extents.
    fn fork(size: u64, runs: &Runs) -> Vec<u8> {
        let mut f = vec![0; 80];
        p64b(&mut f, 0, size);
        p32b(&mut f, 12, runs.iter().map(|r| r.1).sum());
        for (i, r) in runs.iter().take(8).enumerate() {
            p32b(&mut f, 16 + i * 8, r.0);
            p32b(&mut f, 20 + i * 8, r.1);
        }
        f
    }

    /// A B-tree: a header node and leaf nodes with at most `most` records each.
    fn tree(&mut self, records: &[(Vec<u8>, Vec<u8>)], most: usize) -> Vec<u8> {
        let leaves: Vec<&[(Vec<u8>, Vec<u8>)]> = records.chunks(most).collect();
        let nodes = 1 + leaves.len();
        let mut tree = vec![0; nodes * BS];
        tree[8] = 1;
        p16b(&mut tree, 10, 3);
        p32b(&mut tree, 24, u32::from(!leaves.is_empty()));
        p16b(&mut tree, 32, BS as u16);
        p32b(&mut tree, 36, nodes as u32);
        for (n, leaf) in leaves.iter().enumerate() {
            let node = &mut tree[(n + 1) * BS..(n + 2) * BS];
            p32b(node, 0, if n + 1 < leaves.len() { n as u32 + 2 } else { 0 });
            node[8] = 0xff;
            p16b(node, 10, leaf.len() as u16);
            let mut at = 14;
            for (i, (key, value)) in leaf.iter().enumerate() {
                p16b(node, BS - 2 * (i + 1), at as u16);
                p16b(node, at, key.len() as u16);
                put(node, at + 2, key);
                at = (at + 2 + key.len()).next_multiple_of(2);
                put(node, at, value);
                at = (at + value.len()).next_multiple_of(2);
            }
            p16b(node, BS - 2 * (leaf.len() + 1), at as u16);
            assert!(at < BS - 2 * (leaf.len() + 1), "the node is full");
        }
        let runs = self.store(&tree);
        self.meta.push((runs[0].0 as u64 * BS as u64, tree.len() as u64));
        Self::fork(tree.len() as u64, &runs)
    }
}

fn name16(name: &str) -> Vec<u8> {
    let units: Vec<u8> = name.encode_utf16().flat_map(u16::to_be_bytes).collect();
    [b16(units.len() as u16 / 2).to_vec(), units].concat()
}
fn catalog_key(parent: u32, name: &str) -> Vec<u8> {
    [b32(parent).to_vec(), name16(name)].concat()
}

struct File {
    mode: u16,
    owner: u8,
    special: u32,
    finder: &'static [u8; 8],
    data: Vec<u8>,
    resource: Vec<u8>,
}
impl Default for File {
    fn default() -> File {
        File { mode: 0o100_644, owner: 0, special: 0, finder: &[0; 8], data: vec![0; 80], resource: vec![0; 80] }
    }
}

fn record(kind: u16, id: u32) -> Vec<u8> {
    let mut r = vec![0; if kind == 1 { 88 } else { 248 }];
    p16b(&mut r, 0, kind);
    p32b(&mut r, 8, id);
    p32b(&mut r, 16, EPOCH + 1_700_000_000);
    r
}

fn file(id: u32, f: File) -> Vec<u8> {
    let mut r = record(2, id);
    r[41] = f.owner;
    p16b(&mut r, 42, f.mode);
    p32b(&mut r, 44, f.special);
    put(&mut r, 48, f.finder);
    put(&mut r, 88, &f.data);
    put(&mut r, 168, &f.resource);
    r
}

fn zlib(data: &[u8]) -> Vec<u8> {
    let mut e = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
    e.write_all(data).unwrap();
    e.finish().unwrap()
}

fn decmpfs(method: u32, size: usize, data: &[u8]) -> Vec<u8> {
    let mut v = b"fpmc".to_vec();
    v.extend(method.to_le_bytes());
    v.extend((size as u64).to_le_bytes());
    v.extend(data);
    v
}

/// The resource fork of method 4: its header, the length of the data, the number of units, the table and the units.
pub fn resource_fork(units: &[Vec<u8>]) -> Vec<u8> {
    let mut table = (units.len() as u32).to_le_bytes().to_vec();
    let mut at = 4 + units.len() * 8;
    for u in units {
        table.extend((at as u32).to_le_bytes());
        table.extend((u.len() as u32).to_le_bytes());
        at += u.len();
    }
    let body = [table, units.concat()].concat();
    let mut out = vec![0; 0x100];
    p32b(&mut out, 0, 0x100);
    out.extend(b32(body.len() as u32));
    out.extend(body);
    out
}

/// `open_journal`: the journal has a transaction that is not applied.
pub fn build(open_journal: bool) -> Image {
    let mut v = Volume { data: vec![0; BLOCKS * BS], meta: Vec::new(), used: vec![false; BLOCKS], next: 0 };
    // the header and the allocation file
    v.take(1);
    let allocation = v.take(1);
    let info = v.take(1);
    let journal = v.take(2);
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let mut catalog: Vec<(Vec<u8>, Vec<u8>)> = Vec::new();
    let mut attributes: Vec<(Vec<u8>, Vec<u8>)> = Vec::new();
    let mut overflow: Vec<(Vec<u8>, Vec<u8>)> = Vec::new();

    catalog.push((catalog_key(1, "Mac HD"), record(1, 2)));
    // a thread record, which a reader does not need
    catalog.push((catalog_key(2, ""), [b16(3).to_vec(), vec![0; 6], name16("Mac HD")].concat()));
    catalog.push((catalog_key(2, "Folder"), record(1, 16)));

    let small = content(1, 1500);
    let runs = v.store(&small);
    catalog.push((catalog_key(2, "small.txt"), file(17, File { data: Volume::fork(1500, &runs), ..Default::default() })));
    files.push(("/small.txt".into(), small));

    // 11 pieces: 8 in the record and 3 in the extents file
    let whole = content(2, 11 * BS - 5);
    let mut runs = Runs::new();
    for (i, part) in whole.chunks(BS).enumerate() {
        runs.extend(v.store(part));
        if i < 10 {
            v.take(1);
        }
    }
    catalog.push((catalog_key(16, "pieces.bin"), file(18, File { data: Volume::fork(whole.len() as u64, &runs), ..Default::default() })));
    let mut value = vec![0; 64];
    for (i, r) in runs[8..].iter().enumerate() {
        p32b(&mut value, i * 8, r.0);
        p32b(&mut value, i * 8 + 4, r.1);
    }
    let start: u32 = runs[..8].iter().map(|r| r.1).sum();
    overflow.push(([vec![0, 0], b32(18).to_vec(), b32(start).to_vec()].concat(), value));
    files.push(("/Folder/pieces.bin".into(), whole));

    let attribute = |id: u32, value: Vec<u8>| {
        let key = [vec![0, 0], b32(id).to_vec(), b32(0).to_vec(), name16("com.apple.decmpfs")].concat();
        let data = [b32(0x10).to_vec(), vec![0; 8], b32(value.len() as u32).to_vec(), value].concat();
        (key, data)
    };
    let compressed = |data: Vec<u8>, resource: Vec<u8>| File { owner: 0x20, data, resource, ..Default::default() };

    let text: Vec<u8> = (0..3000).map(|i| (i % 37) as u8).collect();
    attributes.push(attribute(19, decmpfs(3, text.len(), &zlib(&text))));
    catalog.push((catalog_key(2, "zlib inline"), file(19, compressed(vec![0; 80], vec![0; 80]))));
    files.push(("/zlib inline".into(), text.clone()));

    attributes.push(attribute(20, decmpfs(9, 200, &[&[0xcc][..], &content(3, 200)].concat())));
    catalog.push((catalog_key(2, "stored inline"), file(20, compressed(vec![0; 80], vec![0; 80]))));
    files.push(("/stored inline".into(), content(3, 200)));

    // three units in the resource fork, the second one stored
    let big: Vec<u8> = (0..150_000).map(|i| (i / 7 % 251) as u8).collect();
    let units: Vec<Vec<u8>> = big.chunks(65536).enumerate().map(|(i, u)| if i == 1 { [&[0xff][..], u].concat() } else { zlib(u) }).collect();
    let fork = resource_fork(&units);
    let runs = v.store(&fork);
    attributes.push(attribute(21, decmpfs(4, big.len(), &[])));
    catalog.push((catalog_key(2, "zlib fork"), file(21, compressed(vec![0; 80], Volume::fork(fork.len() as u64, &runs)))));
    files.push(("/zlib fork".into(), big));

    // a hard link: two names, the content in a hidden folder
    let shared = content(4, 5000);
    let runs = v.store(&shared);
    catalog.push((catalog_key(2, "\0\0\0\0HFS+ Private Data"), record(1, 22)));
    catalog.push((catalog_key(22, "iNode77"), file(23, File { data: Volume::fork(5000, &runs), ..Default::default() })));
    for (id, name) in [(24, "link one"), (25, "link two")] {
        catalog.push((catalog_key(16, name), file(id, File { special: 77, finder: b"hlnkhfs+", ..Default::default() })));
    }
    // the walk gives a file with two names one time
    files.push(("/Folder/link one".into(), shared));

    let target = b"small.txt";
    let runs = v.store(target);
    catalog.push((catalog_key(2, "symlink"), file(26, File { mode: 0o120_777, finder: b"slnkrhap", data: Volume::fork(9, &runs), ..Default::default() })));
    files.push(("/symlink".into(), Vec::new()));
    let runs = v.store(&content(5, BS));
    catalog.push((catalog_key(2, ".journal"), file(27, File { data: Volume::fork(BS as u64, &runs), ..Default::default() })));

    let extents = v.tree(&overflow, 3);
    let catalog_fork = v.tree(&catalog, 5);
    let attributes = v.tree(&attributes, 2);

    let at = info as usize * BS;
    p32b(&mut v.data, at, 1);
    p64b(&mut v.data, at + 36, journal as u64 * BS as u64);
    p64b(&mut v.data, at + 44, 2 * BS as u64);
    let at = journal as usize * BS;
    put(&mut v.data, at, &0x4a4e_4c78u32.to_le_bytes());
    put(&mut v.data, at + 4, &0x1234_5678u32.to_le_bytes());
    p64(&mut v.data, at + 8, 512);
    p64(&mut v.data, at + 16, if open_journal { 1024 } else { 512 });

    let mut h = vec![0; 512];
    put(&mut h, 0, b"H+\x00\x04");
    // unmounted and journaled
    p32b(&mut h, 4, 0x2100);
    p32b(&mut h, 12, info);
    p32b(&mut h, 32, files.len() as u32);
    p32b(&mut h, 40, BS as u32);
    p32b(&mut h, 44, BLOCKS as u32);
    put(&mut h, 112, &Volume::fork(BLOCKS.div_ceil(8) as u64, &vec![(allocation, 1)]));
    put(&mut h, 192, &extents);
    put(&mut h, 272, &catalog_fork);
    put(&mut h, 352, &attributes);
    let mut bits = vec![0u8; BLOCKS.div_ceil(8)];
    for (i, used) in v.used.iter().enumerate() {
        if *used {
            bits[i / 8] |= 0x80 >> (i % 8);
        }
    }
    put(&mut v.data, allocation as usize * BS, &bits);
    put(&mut v.data, 1024, &h);
    v.meta.push((1024, 512));
    v.meta.push((info as u64 * BS as u64, 64));
    assert!(v.next < BLOCKS);

    Image { data: v.data, meta: v.meta, files, folders: vec!["/Folder".into()], deleted: Vec::new(), cluster: BS as u64 }
}
