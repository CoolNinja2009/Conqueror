//! Small FAT12, FAT16 and FAT32 volumes.
use super::{content, p16, p32, put, Image};

const BPS: usize = 512;
const DATE: u16 = (43 << 9) | (11 << 5) | 14;
const TIME: u16 = (22 << 11) | (13 << 5) | 10;

struct Volume {
    bits: u32,
    data: Vec<u8>,
    fat: Vec<u32>,
    cluster: usize,
    heap: usize,
}
impl Volume {
    fn chain(&mut self, list: &[u32]) {
        for w in list.windows(2) {
            self.fat[w[0] as usize] = w[1];
        }
        if let Some(l) = list.last() {
            self.fat[*l as usize] = 0x0FFF_FFFF;
        }
    }
    fn write(&mut self, list: &[u32], data: &[u8]) {
        for (i, c) in list.iter().enumerate() {
            let at = self.heap + (*c as usize - 2) * self.cluster;
            let part = &data[(i * self.cluster).min(data.len())..((i + 1) * self.cluster).min(data.len())];
            put(&mut self.data, at, part);
        }
    }
    fn file(&mut self, list: &[u32], data: &[u8]) {
        self.chain(list);
        self.write(list, data);
    }
}

fn short(name: &[u8; 11], attr: u8, cluster: u32, size: u32) -> [u8; 32] {
    let mut e = [0; 32];
    put(&mut e, 0, name);
    e[11] = attr;
    p16(&mut e, 14, TIME);
    p16(&mut e, 16, DATE);
    p16(&mut e, 18, DATE);
    p16(&mut e, 20, (cluster >> 16) as u16);
    p16(&mut e, 22, TIME);
    p16(&mut e, 24, DATE);
    p16(&mut e, 26, cluster as u16);
    p32(&mut e, 28, size);
    e
}

/// The long name entries and the short entry.
fn long(name: &str, alias: &[u8; 11], attr: u8, cluster: u32, size: u32) -> Vec<u8> {
    let sum = alias.iter().fold(0u8, |s, c| s.rotate_right(1).wrapping_add(*c));
    let mut units: Vec<u16> = name.encode_utf16().collect();
    if !units.len().is_multiple_of(13) {
        units.push(0);
        units.resize(units.len().div_ceil(13) * 13, 0xFFFF);
    }
    let parts: Vec<&[u16]> = units.chunks(13).collect();
    let mut out = Vec::new();
    for (i, p) in parts.iter().enumerate().rev() {
        let mut e = [0u8; 32];
        e[0] = (i + 1) as u8 | if i + 1 == parts.len() { 0x40 } else { 0 };
        e[11] = 0x0F;
        e[13] = sum;
        for (u, at) in p.iter().zip([1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30]) {
            p16(&mut e, at, *u);
        }
        out.extend(e);
    }
    out.extend(short(alias, attr, cluster, size));
    out
}

fn deleted(mut set: Vec<u8>) -> Vec<u8> {
    for e in set.chunks_mut(32) {
        e[0] = 0xE5;
    }
    set
}

pub fn build(bits: u32) -> Image {
    // the number of clusters decides the type
    let (clusters, spc, reserved, root_entries): (usize, usize, usize, usize) = match bits {
        12 => (1000, 2, 1, 224),
        16 => (5000, 1, 4, 512),
        _ => (8000, 1, 32, 0),
    };
    let fat_sectors = ((clusters + 2) * bits as usize).div_ceil(8).div_ceil(BPS);
    let root_sectors = root_entries * 32 / BPS;
    let data_start = reserved + 2 * fat_sectors + root_sectors;
    let total = data_start + clusters * spc;
    let mut v = Volume { bits, data: vec![0; total * BPS], fat: vec![0; clusters + 2], cluster: spc * BPS, heap: data_start * BPS };
    let cs = v.cluster;
    let b = &mut v.data[..512];
    put(b, 0, &[0xEB, 0x3C, 0x90]);
    put(b, 3, b"MSDOS5.0");
    p16(b, 11, BPS as u16);
    b[13] = spc as u8;
    p16(b, 14, reserved as u16);
    b[16] = 2;
    p16(b, 17, root_entries as u16);
    b[21] = 0xF8;
    if total < 65536 && bits != 32 {
        p16(b, 19, total as u16);
    } else {
        p32(b, 32, total as u32);
    }
    if bits == 32 {
        p32(b, 36, fat_sectors as u32);
        p32(b, 44, 2);
        p16(b, 48, 1);
        p16(b, 50, 6);
        put(b, 71, b"CONQUEROR  ");
        put(b, 82, b"FAT32   ");
    } else {
        p16(b, 22, fat_sectors as u16);
        put(b, 43, b"CONQUEROR  ");
        put(b, 54, if bits == 12 { b"FAT12   " } else { b"FAT16   " });
    }
    p16(b, 510, 0xAA55);
    if bits == 32 {
        let copy = v.data[..512].to_vec();
        put(&mut v.data, 6 * BPS, &copy);
    }
    v.fat[0] = 0x0FFF_FFF8;
    v.fat[1] = 0x0FFF_FFFF;

    let mut files = Vec::new();
    let small = content(11, 100);
    v.file(&[3], &small);
    let frag_list = [4u32, 9, 10, 6];
    let frag = content(12, 3 * cs + 77);
    v.file(&frag_list, &frag);
    let inner = content(13, cs);
    v.file(&[11], &inner);
    // a folder of two clusters that are not together
    let mut sub = Vec::new();
    sub.extend(short(b".          ", 0x10, 12, 0));
    sub.extend(short(b"..         ", 0x10, 0, 0));
    for i in 0..(cs / 32) {
        let name = format!("E{i:03}    TXT");
        sub.extend(short(name.as_bytes().try_into().unwrap(), 0x20, 0, 0));
        files.push((format!("/Fotos é 漢/E{i:03}.TXT"), Vec::new()));
    }
    sub.extend(long("a file with a very long name, longer than one entry.dat", b"AFILEW~1DAT", 0x20, 11, inner.len() as u32));
    let gone = content(14, 2 * cs);
    v.write(&[20, 21], &gone);
    sub.extend(deleted(long("gone file.bin", b"GONEFI~1BIN", 0x20, 20, gone.len() as u32)));
    v.file(&[12, 30, 31], &sub);

    let mut root = Vec::new();
    root.extend(short(b"CONQUEROR  ", 0x08, 0, 0));
    root.extend(short(b"SMALL   TXT", 0x20, 3, small.len() as u32));
    root.extend(long("Fragmented.bin", b"FRAGME~1BIN", 0x20, 4, frag.len() as u32));
    root.extend(long("Fotos é 漢", b"FOTOS_~1   ", 0x10, 12, 0));
    root.extend(deleted(short(b"OLD     TXT", 0x20, 40, 10).to_vec()));
    files.push(("/SMALL.TXT".into(), small));
    files.push(("/Fragmented.bin".into(), frag));
    files.push(("/Fotos é 漢/a file with a very long name, longer than one entry.dat".into(), inner));
    if bits == 32 {
        v.file(&[2], &root);
    } else {
        put(&mut v.data, (reserved + 2 * fat_sectors) * BPS, &root);
    }

    // the two FATs
    let mut table = vec![0u8; fat_sectors * BPS];
    for (i, e) in v.fat.iter().enumerate() {
        match v.bits {
            12 => {
                let at = i + i / 2;
                let old = u16::from_le_bytes([table[at], table[at + 1]]);
                let e = (*e & 0xFFF) as u16;
                p16(&mut table, at, if i % 2 == 0 { (old & 0xF000) | e } else { (old & 0x000F) | (e << 4) });
            }
            16 => p16(&mut table, i * 2, *e as u16),
            _ => p32(&mut table, i * 4, *e),
        }
    }
    put(&mut v.data, reserved * BPS, &table);
    put(&mut v.data, (reserved + fat_sectors) * BPS, &table);
    let heap = v.heap as u64;
    let meta = vec![(0, 90), (510, 2), ((reserved * BPS) as u64, 128), (heap, 33 * cs as u64), ((reserved + 2 * fat_sectors) as u64 * BPS as u64, 512)];
    Image {
        data: v.data,
        meta,
        files,
        folders: vec!["/".into(), "/Fotos é 漢".into()],
        deleted: vec!["/Fotos é 漢/gone file.bin".into(), "/_LD.TXT".into()],
        cluster: cs as u64,
    }
}
