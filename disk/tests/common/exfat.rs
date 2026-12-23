//! A small exFAT volume.
use super::{content, p16, p32, p64, put, utf16, Image};

const BPS: usize = 512;
const CS: usize = 1024;
const FAT_AT: usize = 24;
const HEAP: usize = 64;
const CLUSTERS: usize = 1000;
const STAMP: u32 = ((43 << 9 | 11 << 5 | 14) << 16) | (22 << 11 | 13 << 5 | 10);

struct Volume {
    data: Vec<u8>,
    bitmap: Vec<u8>,
}
impl Volume {
    fn write(&mut self, list: &[u32], data: &[u8]) {
        for (i, c) in list.iter().enumerate() {
            let at = HEAP * BPS + (*c as usize - 2) * CS;
            put(&mut self.data, at, &data[(i * CS).min(data.len())..((i + 1) * CS).min(data.len())]);
            self.bitmap[(*c as usize - 2) / 8] |= 1 << ((*c - 2) % 8);
        }
    }
    fn chain(&mut self, list: &[u32]) {
        for (i, c) in list.iter().enumerate() {
            let next = list.get(i + 1).copied().unwrap_or(0xFFFF_FFFF);
            p32(&mut self.data, FAT_AT * BPS + *c as usize * 4, next);
        }
    }
}

fn set(name: &str, folder: bool, first: u32, size: u64, valid: u64, no_chain: bool) -> Vec<u8> {
    let units = utf16(name);
    let names = (units.len() / 2).div_ceil(15);
    let mut out = vec![0u8; 32 * (2 + names)];
    out[0] = 0x85;
    out[1] = 1 + names as u8;
    p16(&mut out, 4, if folder { 0x10 } else { 0x20 });
    for at in [8, 12, 16] {
        p32(&mut out, at, STAMP);
    }
    out[32] = 0xC0;
    out[33] = 1 | if no_chain { 2 } else { 0 };
    out[35] = (units.len() / 2) as u8;
    p64(&mut out, 40, valid);
    p32(&mut out, 52, first);
    p64(&mut out, 56, size);
    for (i, part) in units.chunks(30).enumerate() {
        let at = 64 + i * 32;
        out[at] = 0xC1;
        put(&mut out, at + 2, part);
    }
    let sum = out.iter().enumerate().filter(|(i, _)| *i != 2 && *i != 3).fold(0u16, |s, (_, c)| s.rotate_right(1).wrapping_add(u16::from(*c)));
    p16(&mut out, 2, sum);
    out
}

pub fn build() -> Image {
    let total = HEAP + CLUSTERS * CS / BPS;
    let mut v = Volume { data: vec![0; total * BPS], bitmap: vec![0; CLUSTERS.div_ceil(8)] };
    let b = &mut v.data[..512];
    put(b, 0, &[0xEB, 0x76, 0x90]);
    put(b, 3, b"EXFAT   ");
    p64(b, 72, total as u64);
    p32(b, 80, FAT_AT as u32);
    p32(b, 84, 8);
    p32(b, 88, HEAP as u32);
    p32(b, 92, CLUSTERS as u32);
    p32(b, 96, 4);
    p32(b, 100, 0xCAFE_F00D);
    p16(b, 104, 0x100);
    b[108] = 9;
    b[109] = 1;
    b[110] = 1;
    p16(b, 510, 0xAA55);
    // the boot region, its checksum and its copy
    let sum = v.data[..11 * BPS].iter().enumerate().filter(|(i, _)| !matches!(i, 106 | 107 | 112)).fold(0u32, |s, (_, c)| s.rotate_right(1).wrapping_add(u32::from(*c)));
    for i in 0..BPS / 4 {
        p32(&mut v.data, 11 * BPS + i * 4, sum);
    }
    let region = v.data[..12 * BPS].to_vec();
    put(&mut v.data, 12 * BPS, &region);
    p32(&mut v.data, FAT_AT * BPS, 0xFFFF_FFF8);
    p32(&mut v.data, FAT_AT * BPS + 4, 0xFFFF_FFFF);
    // cluster 2: bitmap, 3: up-case table, 4 and 5: root
    v.chain(&[2]);
    v.chain(&[3]);
    v.chain(&[4, 8]);

    let mut files = Vec::new();
    let small = content(21, 700);
    v.write(&[10], &small);
    let frag_list = [12u32, 20, 13, 30];
    let frag = content(22, 3 * CS + 5);
    v.write(&frag_list, &frag);
    v.chain(&frag_list);
    let long = content(23, 5 * CS);
    v.write(&[40, 41, 42, 43, 44], &long);
    let gone = content(24, 2 * CS);
    v.write(&[50, 51], &gone);
    // the clusters of a deleted file are free
    v.bitmap[6] = 0;

    let mut sub = set("inside a folder é漢 with a name of more than fifteen characters.bin", false, 40, long.len() as u64, 4000, true);
    let mut old = set("deleted.tmp", false, 50, gone.len() as u64, gone.len() as u64, true);
    for e in old.chunks_mut(32) {
        e[0] &= 0x7F;
    }
    sub.extend(old);
    v.write(&[11], &sub);

    let mut root = vec![0u8; 96];
    root[0] = 0x81;
    p32(&mut root, 20, 2);
    p64(&mut root, 24, CLUSTERS.div_ceil(8) as u64);
    root[32] = 0x82;
    p32(&mut root, 52, 3);
    p64(&mut root, 56, 128);
    root[64] = 0x83;
    root.extend(set("Small.txt", false, 10, small.len() as u64, small.len() as u64, true));
    root.extend(set("Fragmented.bin", false, 12, frag.len() as u64, frag.len() as u64, false));
    root.extend(set("Ordner é", true, 11, CS as u64, CS as u64, true));
    // more entries than one cluster has, so the chain of the root is in use
    for i in 0..10 {
        root.extend(set(&format!("empty{i}"), false, 0, 0, 0, false));
        files.push((format!("/empty{i}"), Vec::new()));
    }
    v.write(&[4, 8], &root);
    v.write(&[3], &[0; 128]);
    let bitmap = v.bitmap.clone();
    let mut with_own = bitmap.clone();
    with_own[0] |= 1;
    v.write(&[2], &with_own);

    files.push(("/Small.txt".into(), small));
    files.push(("/Fragmented.bin".into(), frag));
    let mut long = long;
    long[4000..].fill(0);
    files.push(("/Ordner é/inside a folder é漢 with a name of more than fifteen characters.bin".into(), long));
    let heap = (HEAP * BPS) as u64;
    Image {
        data: v.data,
        meta: vec![(0, 112), ((FAT_AT * BPS) as u64, 200), (heap, 3 * CS as u64), (heap + 6 * CS as u64, CS as u64), (heap + 9 * CS as u64, 512)],
        files,
        folders: vec!["/".into(), "/Ordner é".into()],
        deleted: vec!["/Ordner é/deleted.tmp".into()],
        cluster: CS as u64,
    }
}
