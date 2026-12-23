//! A small ext4 volume: 1024-byte blocks, four groups of 512 blocks, sparse_super, one group with BLOCK_UNINIT, a journal,
//! files with an extent tree, with a block map and with inline data.
use super::{content, p16, p32, put, Image};

const BS: usize = 1024;
const PER: usize = 512;
const GROUPS: usize = 4;
const IPG: usize = 32;
const INODE: usize = 256;
const TIME: u32 = 1_700_000_000;

struct Volume {
    data: Vec<u8>,
    used: Vec<bool>,
}
impl Volume {
    fn mark(&mut self, block: usize, n: usize) {
        self.used[block..block + n].fill(true);
    }
    fn block(&mut self, block: usize, data: &[u8]) {
        self.mark(block, 1);
        put(&mut self.data, block * BS, data);
    }
    fn blocks(&mut self, list: &[usize], data: &[u8]) {
        for (i, b) in list.iter().enumerate() {
            let part = &data[(i * BS).min(data.len())..((i + 1) * BS).min(data.len())];
            self.block(*b, part);
        }
    }
    fn table(group: usize) -> usize {
        // after the superblock, the descriptors and the two bitmaps
        1 + group * PER + 4
    }
    fn inode(&mut self, n: usize, mode: u16, flags: u32, size: u64, map: &[u8]) {
        let (g, i) = ((n - 1) / IPG, (n - 1) % IPG);
        let at = Self::table(g) * BS + i * INODE;
        let b = &mut self.data[at..at + INODE];
        p16(b, 0, mode);
        p32(b, 4, size as u32);
        p32(b, 8, TIME);
        p32(b, 12, TIME);
        p32(b, 16, TIME);
        p16(b, 26, 1);
        p32(b, 32, flags);
        put(b, 40, map);
        p16(b, 128, 28);
        p32(b, 144, TIME);
    }
}

/// An extent tree of one level: (logical, block, length, unwritten).
fn leaf(list: &[(u32, u32, u16, bool)], size: usize) -> Vec<u8> {
    let mut b = vec![0u8; size];
    p16(&mut b, 0, 0xF30A);
    p16(&mut b, 2, list.len() as u16);
    p16(&mut b, 4, ((size - 12) / 12) as u16);
    for (i, (logical, block, len, unwritten)) in list.iter().enumerate() {
        let at = 12 + i * 12;
        p32(&mut b, at, *logical);
        p16(&mut b, at + 4, len + if *unwritten { 32768 } else { 0 });
        p32(&mut b, at + 8, *block);
    }
    b
}

fn folder(entries: &[(u32, u8, &str)], size: usize) -> Vec<u8> {
    let mut b = vec![0u8; size];
    let mut at = 0;
    for (i, (inode, kind, name)) in entries.iter().enumerate() {
        let need = (8 + name.len()).next_multiple_of(4);
        let len = if i + 1 == entries.len() { size - at } else { need };
        p32(&mut b, at, *inode);
        p16(&mut b, at + 4, len as u16);
        b[at + 6] = name.len() as u8;
        b[at + 7] = *kind;
        put(&mut b, at + 8, name.as_bytes());
        at += len;
    }
    b
}

fn pointers(list: &[usize]) -> Vec<u8> {
    list.iter().flat_map(|b| (*b as u32).to_le_bytes()).collect()
}

pub fn build() -> Image {
    let blocks = 1 + GROUPS * PER;
    let mut v = Volume { data: vec![0; blocks * BS], used: vec![false; blocks] };
    let table_blocks = IPG * INODE / BS;
    v.mark(0, 1);
    for g in 0..GROUPS {
        let start = 1 + g * PER;
        // sparse_super: groups 0, 1 and 3
        if g != 2 {
            v.mark(start, 2);
        }
        v.mark(start + 2, 2);
        v.mark(Volume::table(g), table_blocks);
    }

    let extents = 0x8_0000;
    let mut files = Vec::new();
    let one = |block: u32, n: u16| leaf(&[(0, block, n, false)], 60);
    // root (2), lost+found (11)
    v.inode(2, 0x41ED, extents, BS as u64, &one(100, 1));
    v.block(100, &folder(&[(2, 2, "."), (2, 2, ".."), (11, 2, "lost+found"), (12, 2, "Ordner ü 漢字"), (14, 1, "tree.bin"), (15, 1, "map.bin"), (16, 1, "inline.txt"), (17, 7, "link")], BS));
    v.inode(11, 0x41C0, extents, BS as u64, &one(101, 1));
    v.block(101, &folder(&[(11, 2, "."), (2, 2, "..")], BS));
    v.inode(12, 0x41ED, extents, BS as u64, &one(102, 1));
    v.block(102, &folder(&[(12, 2, "."), (2, 2, ".."), (13, 1, "a long name with spaces and ümlauts, in a nested folder.txt"), (18, 1, "sparse.bin")], BS));
    let small = content(31, 1500);
    v.inode(13, 0x81A4, extents, 1500, &one(110, 2));
    v.blocks(&[110, 111], &small);
    files.push(("/Ordner ü 漢字/a long name with spaces and ümlauts, in a nested folder.txt".to_string(), small));

    // an extent tree of depth 1 with three pieces and an unwritten one
    let mut data = content(32, 10 * BS);
    v.blocks(&[200, 201, 202], &data[..3 * BS]);
    v.blocks(&[600, 601, 602], &data[3 * BS..6 * BS]);
    v.blocks(&[150, 151], &data[6 * BS..8 * BS]);
    v.blocks(&[160, 161], &data[8 * BS..]);
    let node = leaf(&[(0, 200, 3, false), (3, 600, 3, false), (6, 150, 2, false), (8, 160, 2, true)], BS);
    v.block(120, &node);
    let mut index = vec![0u8; 60];
    p16(&mut index, 0, 0xF30A);
    p16(&mut index, 2, 1);
    p16(&mut index, 4, 4);
    p16(&mut index, 6, 1);
    p32(&mut index, 16, 120);
    let size = 10 * BS - 3;
    v.inode(14, 0x81A4, extents, size as u64, &index);
    data[8 * BS..].fill(0);
    data.truncate(size);
    files.push(("/tree.bin".to_string(), data));

    // a block map: 12 direct blocks, then an indirect block, then a double indirect block, with holes
    let mut map = vec![0usize; 15];
    let logical = 12 + 256 + 3;
    let mut want = vec![0u8; logical * BS];
    let mut next = 700;
    let place = |v: &mut Volume, want: &mut Vec<u8>, at: usize, next: &mut usize| {
        let d = content(100 + at as u64, BS);
        put(want, at * BS, &d);
        v.block(*next, &d);
        *next += 1;
        *next - 1
    };
    for (i, p) in map.iter_mut().enumerate().take(12) {
        if i != 5 {
            *p = place(&mut v, &mut want, i, &mut next);
        }
    }
    let mut ind = vec![0usize; 256];
    for i in [0usize, 1, 255] {
        ind[i] = place(&mut v, &mut want, 12 + i, &mut next);
    }
    v.block(900, &pointers(&ind));
    let leaves = [0, place(&mut v, &mut want, 12 + 256 + 1, &mut next)];
    v.block(902, &pointers(&leaves));
    v.block(901, &pointers(&[902]));
    map[12] = 900;
    map[13] = 901;
    v.inode(15, 0x81A4, 0, want.len() as u64, &pointers(&map));
    files.push(("/map.bin".to_string(), want));

    // inline data: 60 bytes in the block map and the rest in an attribute
    let text = content(33, 90);
    v.inode(16, 0x81A4, 0x1000_0000, 90, &text[..60]);
    let at = Volume::table(0) * BS + 15 * INODE + 128 + 28;
    p32(&mut v.data, at, 0xEA02_0000);
    let e = at + 4;
    v.data[e] = 4;
    v.data[e + 1] = 7;
    p16(&mut v.data, e + 2, 40);
    p32(&mut v.data, e + 8, 30);
    put(&mut v.data, e + 16, b"data");
    put(&mut v.data, e + 40, &text[60..]);
    files.push(("/inline.txt".to_string(), text));
    v.inode(17, 0xA1FF, 0, 8, b"tree.bin");
    files.push(("/link".to_string(), b"tree.bin".to_vec()));
    let mut sparse = content(34, BS);
    sparse.resize(50 * BS, 0);
    sparse.extend(content(35, BS));
    v.inode(18, 0x81A4, extents, sparse.len() as u64, &leaf(&[(0, 300, 1, false), (50, 301, 1, false)], 60));
    v.block(300, &sparse[..BS]);
    v.block(301, &sparse[50 * BS..]);
    files.push(("/Ordner ü 漢字/sparse.bin".to_string(), sparse));

    // the journal
    v.inode(8, 0x8180, extents, 20 * BS as u64, &one(400, 20));
    v.mark(400, 20);

    // the superblock and its copies, the descriptors and the bitmaps
    let mut sb = vec![0u8; BS];
    p32(&mut sb, 0, (GROUPS * IPG) as u32);
    p32(&mut sb, 4, blocks as u32);
    p32(&mut sb, 20, 1);
    p32(&mut sb, 32, PER as u32);
    p32(&mut sb, 36, PER as u32);
    p32(&mut sb, 40, IPG as u32);
    p16(&mut sb, 56, 0xEF53);
    p16(&mut sb, 58, 1);
    p32(&mut sb, 76, 1);
    p32(&mut sb, 84, 11);
    p16(&mut sb, 88, INODE as u16);
    p32(&mut sb, 92, 0x4);
    p32(&mut sb, 96, 0x2 | 0x40 | 0x8000);
    p32(&mut sb, 100, 0x1 | 0x10);
    put(&mut sb, 104, &content(36, 16));
    put(&mut sb, 120, b"conqueror");
    p32(&mut sb, 224, 8);
    let mut gdt = vec![0u8; BS];
    for g in 0..GROUPS {
        let start = 1 + g * PER;
        p32(&mut gdt, g * 32, (start + 2) as u32);
        p32(&mut gdt, g * 32 + 4, (start + 3) as u32);
        p32(&mut gdt, g * 32 + 8, Volume::table(g) as u32);
        // group 2 has no files: its bitmap is not written
        if g == 2 {
            p16(&mut gdt, g * 32 + 18, 2);
        }
    }
    for g in [0, 1, 3] {
        let start = 1 + g * PER;
        p16(&mut sb, 90, g as u16);
        put(&mut v.data, start * BS, &sb);
        put(&mut v.data, (start + 1) * BS, &gdt);
    }
    for g in [0, 1, 3] {
        let start = 1 + g * PER;
        let mut map = vec![0u8; BS];
        for i in 0..PER {
            if v.used[start + i] {
                map[i / 8] |= 1 << (i % 8);
            }
        }
        put(&mut v.data, (start + 2) * BS, &map);
    }
    let meta = vec![
        (1024, 256),
        (2048, 128),
        (Volume::table(0) as u64 * BS as u64, 18 * INODE as u64),
        (100 * BS as u64, 3 * BS as u64),
        (120 * BS as u64, 64),
        (900 * BS as u64, 3 * BS as u64),
    ];
    Image {
        data: v.data,
        meta,
        files,
        folders: vec!["/".into(), "/lost+found".into(), "/Ordner ü 漢字".into()],
        deleted: vec![],
        cluster: BS as u64,
    }
}
