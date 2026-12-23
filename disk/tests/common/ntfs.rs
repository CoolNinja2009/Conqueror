//! A small NTFS volume: 512-byte sectors, 4096-byte clusters, 1024-byte records, and an MFT in two pieces.
use super::{content, p16, p32, p64, put, utf16, Image};

const CS: usize = 4096;
const CLUSTERS: usize = 1024;
const RECORD: usize = 1024;
/// The MFT: (first cluster, number of clusters).
const MFT: [(u64, u64); 2] = [(4, 8), (40, 8)];
const RECORDS: usize = 64;
const FILETIME: u64 = (1_700_000_000 + 11_644_473_600) * 10_000_000;

pub fn runs(list: &[(Option<u64>, u64)]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut last = 0i64;
    for (lcn, len) in list {
        let ln = (1..8).find(|n| *len < 1 << (8 * n)).unwrap();
        let (on, delta) = match lcn {
            None => (0, 0),
            Some(l) => {
                let d = *l as i64 - last;
                last = *l as i64;
                ((1..8).find(|n| (-(1i64 << (8 * n - 1))..1i64 << (8 * n - 1)).contains(&d)).unwrap(), d)
            }
        };
        out.push((on << 4 | ln) as u8);
        out.extend_from_slice(&len.to_le_bytes()[..ln]);
        out.extend_from_slice(&delta.to_le_bytes()[..on]);
    }
    out.push(0);
    out
}

pub fn attr(kind: u32, name: &str, flags: u16, value: &[u8]) -> Vec<u8> {
    let n = utf16(name);
    let at = (24 + n.len()).next_multiple_of(8);
    let len = (at + value.len()).next_multiple_of(8);
    let mut a = vec![0; len];
    p32(&mut a, 0, kind);
    p32(&mut a, 4, len as u32);
    a[9] = (n.len() / 2) as u8;
    p16(&mut a, 10, 24);
    p16(&mut a, 12, flags);
    put(&mut a, 24, &n);
    p32(&mut a, 16, value.len() as u32);
    p16(&mut a, 20, at as u16);
    put(&mut a, at, value);
    a
}

#[allow(clippy::too_many_arguments)]
pub fn attr_runs(kind: u32, name: &str, flags: u16, vcn: u64, list: &[(Option<u64>, u64)], size: u64, valid: u64, unit: u16) -> Vec<u8> {
    let n = utf16(name);
    let r = runs(list);
    let at = (64 + n.len()).next_multiple_of(8);
    let len = (at + r.len()).next_multiple_of(8);
    let mut a = vec![0; len];
    p32(&mut a, 0, kind);
    p32(&mut a, 4, len as u32);
    a[8] = 1;
    a[9] = (n.len() / 2) as u8;
    p16(&mut a, 10, 64);
    p16(&mut a, 12, flags);
    put(&mut a, 64, &n);
    let total: u64 = list.iter().map(|x| x.1).sum();
    p64(&mut a, 16, vcn);
    p64(&mut a, 24, (vcn + total).wrapping_sub(1));
    p16(&mut a, 32, at as u16);
    p16(&mut a, 34, unit);
    p64(&mut a, 40, total * CS as u64);
    p64(&mut a, 48, size);
    p64(&mut a, 56, valid);
    put(&mut a, at, &r);
    a
}

fn standard() -> Vec<u8> {
    let mut v = vec![0; 48];
    for i in 0..4 {
        p64(&mut v, i * 8, FILETIME);
    }
    attr(0x10, "", 0, &v)
}

fn file_name(parent: u64, parent_seq: u64, name: &str, space: u8) -> Vec<u8> {
    let n = utf16(name);
    let mut v = vec![0; 66 + n.len()];
    p64(&mut v, 0, parent | parent_seq << 48);
    for i in 1..5 {
        p64(&mut v, i * 8, FILETIME);
    }
    v[64] = (n.len() / 2) as u8;
    v[65] = space;
    put(&mut v, 66, &n);
    attr(0x30, "", 0, &v)
}

struct Volume {
    data: Vec<u8>,
    bitmap: Vec<u8>,
}
impl Volume {
    fn mark(&mut self, c: u64, n: u64) {
        for i in c..c + n {
            self.bitmap[i as usize / 8] |= 1 << (i % 8);
        }
    }
    /// Writes content into runs of clusters and marks them.
    fn fill(&mut self, list: &[(Option<u64>, u64)], data: &[u8]) {
        let mut at = 0;
        for (lcn, len) in list {
            let bytes = *len as usize * CS;
            if let Some(l) = lcn {
                self.mark(*l, *len);
                let have = data.len().saturating_sub(at).min(bytes);
                put(&mut self.data, *l as usize * CS, &data[at..at + have]);
            }
            at += bytes;
        }
    }
    fn record(&mut self, n: usize, seq: u16, flags: u16, base: u64, attrs: &[Vec<u8>]) {
        let mut r = vec![0; RECORD];
        put(&mut r, 0, b"FILE");
        p16(&mut r, 4, 48);
        p16(&mut r, 6, 3);
        p16(&mut r, 16, seq);
        p16(&mut r, 18, 1);
        p16(&mut r, 20, 56);
        p16(&mut r, 22, flags);
        p32(&mut r, 28, RECORD as u32);
        p64(&mut r, 32, if base == 0 { 0 } else { base | 1 << 48 });
        p32(&mut r, 44, n as u32);
        let mut at = 56;
        for a in attrs {
            put(&mut r, at, a);
            at += a.len();
        }
        p32(&mut r, at, u32::MAX);
        p32(&mut r, 24, at as u32 + 8);
        // the fixups
        p16(&mut r, 48, 7);
        for i in 1..3 {
            let end = i * 512 - 2;
            let old = [r[end], r[end + 1]];
            put(&mut r, 48 + i * 2, &old);
            p16(&mut r, end, 7);
        }
        let per = CS / RECORD;
        let mut vcn = (n / per) as u64;
        for (lcn, len) in MFT {
            if vcn < len {
                put(&mut self.data, (lcn + vcn) as usize * CS + n % per * RECORD, &r);
                return;
            }
            vcn -= len;
        }
        panic!("the record is not in the MFT");
    }
}

/// A file with a folder parent: record, parent, name, data attributes and flags.
#[allow(clippy::too_many_arguments)]
fn file(v: &mut Volume, n: usize, flags: u16, parent: u64, name: &str, data: Vec<Vec<u8>>) {
    let pseq = if parent == 5 { 5 } else { 1 };
    let mut list = vec![standard(), file_name(parent, pseq, name, 3)];
    list.extend(data);
    v.record(n, 1, flags, 0, &list);
}

/// A compression unit: one LZNT1 chunk with a literal and a long copy of it, then chunks without compression.
fn compressed_unit() -> (Vec<u8>, Vec<u8>) {
    let plain_first: Vec<u8> = std::iter::repeat_n(b'A', 4096).collect();
    // flags 0b10: one literal, then a copy of 4095 bytes from 1 byte back (at position 1: 12 bits of length)
    let chunk = [0b10u8, b'A', 0xFC, 0x0F];
    let mut packed = Vec::new();
    packed.extend_from_slice(&(0xB000u16 | (chunk.len() as u16 - 1)).to_le_bytes());
    packed.extend_from_slice(&chunk);
    let second = content(77, 4096);
    packed.extend_from_slice(&(0x3000u16 | 4095).to_le_bytes());
    packed.extend_from_slice(&second);
    let mut plain = plain_first;
    plain.extend_from_slice(&second);
    plain.resize(16 * CS, 0);
    (packed, plain)
}

pub fn build() -> Image {
    let mut v = Volume { data: vec![0; CLUSTERS * CS], bitmap: vec![0; CLUSTERS / 8] };
    let boot = &mut v.data[..512];
    put(boot, 0, &[0xEB, 0x52, 0x90]);
    put(boot, 3, b"NTFS    ");
    p16(boot, 11, 512);
    boot[13] = 8;
    boot[21] = 0xF8;
    // the sector after the volume holds the copy of the boot sector
    p64(boot, 40, (CLUSTERS * 8 - 8) as u64);
    p64(boot, 48, MFT[0].0);
    p64(boot, 56, 2);
    boot[64] = 0xF6;
    boot[68] = 1;
    p64(boot, 72, 0x1234_5678_9ABC_DEF0);
    p16(boot, 510, 0xAA55);
    let copy = v.data[..512].to_vec();
    let at = CLUSTERS * CS - 512;
    put(&mut v.data, at, &copy);
    v.mark(0, 1);
    for (l, n) in MFT {
        v.mark(l, n);
    }

    let mft_runs: Vec<(Option<u64>, u64)> = MFT.iter().map(|(l, n)| (Some(*l), *n)).collect();
    let mft_size = (RECORDS * RECORD) as u64;
    file(&mut v, 0, 1, 5, "$MFT", vec![attr_runs(0x80, "", 0, 0, &mft_runs, mft_size, mft_size, 0)]);
    let index = [(Some(2u64), 1u64)];
    v.fill(&index, b"INDX");
    v.record(5, 5, 3, 0, &[standard(), file_name(5, 5, ".", 3), attr_runs(0xA0, "$I30", 0, 0, &index, CS as u64, CS as u64, 0)]);
    let bitmap_runs = [(Some(3u64), 1u64)];
    let bitmap_size = (CLUSTERS / 8) as u64;
    file(&mut v, 6, 1, 5, "$Bitmap", vec![attr_runs(0x80, "", 0, 0, &bitmap_runs, bitmap_size, bitmap_size, 0)]);
    file(&mut v, 11, 3, 5, "$Extend", vec![]);

    let mut files = Vec::new();
    // nested folders with long and non-ASCII names
    file(&mut v, 24, 3, 5, "Docs", vec![]);
    file(&mut v, 25, 3, 24, "Überraschung in a folder with a long name", vec![]);
    let small = content(1, 300);
    file(&mut v, 26, 1, 25, "résumé 漢字.txt", vec![attr(0x80, "", 0, &small)]);
    files.push(("/Docs/Überraschung in a folder with a long name/résumé 漢字.txt".to_string(), small));

    // three pieces, the last one before the others
    let frag = [(Some(100u64), 3u64), (Some(200), 2), (Some(50), 2)];
    let data = content(2, 6 * CS + 123);
    v.fill(&frag, &data);
    // a DOS name before the Win32 name
    v.record(27, 1, 1, 0, &[standard(), file_name(5, 5, "FRAGME~1.BIN", 2), file_name(5, 5, "fragmented file.bin", 1), attr_runs(0x80, "", 0, 0, &frag, data.len() as u64, data.len() as u64, 0)]);
    files.push(("/fragmented file.bin".to_string(), data));

    // sparse, with a valid size before the end
    let sparse = [(Some(300u64), 1u64), (None, 20), (Some(310), 1)];
    let mut disk = content(3, CS);
    disk.resize(21 * CS, 0);
    disk.extend(content(4, CS));
    v.fill(&sparse, &disk);
    let size = 22 * CS as u64;
    let valid = 21 * CS as u64 + 100;
    file(&mut v, 28, 1, 24, "sparse.img", vec![attr_runs(0x80, "", 0x8000, 0, &sparse, size, valid, 0)]);
    let mut want = disk.clone();
    want[valid as usize..].fill(0);
    files.push(("/Docs/sparse.img".to_string(), want));

    // compressed: one unit of 16 clusters in 2 clusters, then one unit without compression
    let (packed, mut plain) = compressed_unit();
    let comp = [(Some(400u64), 2u64), (None, 14), (Some(420), 16)];
    v.fill(&comp[..1], &packed);
    let second = content(5, 16 * CS);
    v.fill(&comp[2..], &second);
    plain.extend_from_slice(&second);
    let size = plain.len() as u64;
    file(&mut v, 29, 1, 5, "compressed.dat", vec![attr_runs(0x80, "", 1, 0, &comp, size, size, 4)]);
    files.push(("/compressed.dat".to_string(), plain));

    // an attribute list: the second part of the data is in record 31, which comes before its base in no order
    let first = [(Some(500u64), 2u64)];
    let rest = [(Some(600u64), 1u64), (Some(520), 1)];
    let data = content(6, 4 * CS);
    v.fill(&first, &data);
    v.fill(&rest, &data[2 * CS..]);
    let mut list = Vec::new();
    for (kind, vcn, record) in [(0x10u32, 0u64, 32u64), (0x30, 0, 32), (0x80, 0, 32), (0x80, 2, 31)] {
        let mut e = vec![0; 32];
        p32(&mut e, 0, kind);
        p16(&mut e, 4, 32);
        p64(&mut e, 8, vcn);
        p64(&mut e, 16, record | 1 << 48);
        list.extend(e);
    }
    v.record(31, 1, 1, 32, &[attr_runs(0x80, "", 0, 2, &rest, 0, 0, 0)]);
    file(&mut v, 32, 1, 5, "with list.bin", vec![attr(0x20, "", 0, &list), attr_runs(0x80, "", 0, 0, &first, data.len() as u64, data.len() as u64, 0)]);
    files.push(("/with list.bin".to_string(), data));

    // a named stream
    let stream = content(7, 90);
    let plain_data = content(8, 50);
    file(&mut v, 33, 1, 24, "streams.txt", vec![attr(0x80, "", 0, &plain_data), attr(0x80, "Zone.Identifier", 0, &stream)]);
    files.push(("/Docs/streams.txt".to_string(), plain_data));
    files.push(("/Docs/streams.txt:Zone.Identifier".to_string(), stream));

    // deleted: the record is not in use, and its clusters are free
    let gone = content(9, 2 * CS);
    put(&mut v.data, 700 * CS, &gone);
    file(&mut v, 34, 0, 24, "deleted.doc", vec![attr_runs(0x80, "", 0, 0, &[(Some(700), 2)], gone.len() as u64, gone.len() as u64, 0)]);

    v.mark(3, 1);
    let bitmap = v.bitmap.clone();
    put(&mut v.data, 3 * CS, &bitmap);

    let mut meta = vec![(0, 512), (3 * CS as u64, 128)];
    meta.extend(MFT.iter().map(|(l, n)| (l * CS as u64, (n * CS as u64).min(36 * RECORD as u64))));
    Image {
        data: v.data,
        meta,
        files,
        folders: vec!["/".into(), "/Docs".into(), "/Docs/Überraschung in a folder with a long name".into()],
        deleted: vec!["/Docs/deleted.doc".into()],
        cluster: CS as u64,
    }
}

/// NTFS with a $Volume (its flags) and a $LogFile that is clean or not.
pub fn with_log(flags: u16, clean_log: bool) -> Vec<u8> {
    let mut d = build().data;
    let mut info = vec![0u8; 12];
    info[8] = 3;
    info[9] = 1;
    info[10..12].copy_from_slice(&flags.to_le_bytes());
    // the log is at cluster 1000, which the bitmap has as used after this
    let log = [(Some(1000u64), 2u64)];
    for (n, a) in [(2usize, attr_runs(0x80, "", 0, 0, &log, 8192, 8192, 0)), (3, attr(0x70, "", 0, &info))] {
        let mut r = vec![0u8; 1024];
        r[..4].copy_from_slice(b"FILE");
        for (at, v) in [(4, 48u16), (6, 3), (16, 1), (18, 1), (20, 56), (22, 1)] {
            r[at..at + 2].copy_from_slice(&v.to_le_bytes());
        }
        r[28..32].copy_from_slice(&1024u32.to_le_bytes());
        r[56..56 + a.len()].copy_from_slice(&a);
        let end = 56 + a.len();
        r[end..end + 4].fill(0xFF);
        r[24..28].copy_from_slice(&(end as u32 + 8).to_le_bytes());
        // the update sequence: the number 1 at the end of each sector
        r[48] = 1;
        for (i, tail) in [510usize, 1022].into_iter().enumerate() {
            let old = [r[tail], r[tail + 1]];
            r[50 + i * 2..52 + i * 2].copy_from_slice(&old);
            r[tail..tail + 2].copy_from_slice(&[1, 0]);
        }
        d[4 * 4096 + n * 1024..][..1024].copy_from_slice(&r);
    }
    for page in [1000 * 4096, 1001 * 4096] {
        d[page..page + 4].copy_from_slice(b"RSTR");
        d[page + 0x18] = 0x30;
        d[page + 0x30] = 5;
        // the list of the clients: empty when the log was closed
        d[page + 0x30 + 12..page + 0x30 + 14].copy_from_slice(&(if clean_log { 0xFFFFu16 } else { 0 }).to_le_bytes());
    }
    d[3 * 4096 + 1000 / 8] |= 3;
    d
}

/// The volume of `build` with what a real one has too: the first system files with their names, a mirror of the first four records at
/// cluster 900, the stream $Bad, and the copy of the boot sector at the sector after the last one.
pub fn whole() -> Image {
    let mut i = build();
    let mut v = Volume { bitmap: i.data[3 * CS..3 * CS + CLUSTERS / 8].to_vec(), data: std::mem::take(&mut i.data) };
    p64(&mut v.data, 56, 900);
    let one = |v: &mut Volume, n: usize, seq: u16, name: &str, data: Vec<Vec<u8>>| {
        let mut list = vec![standard(), file_name(5, 5, name, 3)];
        list.extend(data);
        v.record(n, seq, 1, 0, &list);
    };
    let size = 4 * RECORD as u64;
    one(&mut v, 1, 1, "$MFTMirr", vec![attr_runs(0x80, "", 0, 0, &[(Some(900), 1)], size, size, 0)]);
    one(&mut v, 2, 2, "$LogFile", vec![attr(0x80, "", 0, b"log")]);
    one(&mut v, 3, 3, "$Volume", vec![attr(0x60, "", 0, &utf16("whole"))]);
    let clusters = CLUSTERS as u64 - 1;
    one(&mut v, 8, 8, "$BadClus", vec![attr(0x80, "", 0, b""), attr_runs(0x80, "$Bad", 0, 0, &[(None, clusters)], clusters * CS as u64, 0, 0)]);
    let mut root = vec![0u8; 32];
    p32(&mut root, 0, 0x30);
    p32(&mut root, 4, 1);
    p32(&mut root, 8, CS as u32);
    v.record(5, 5, 3, 0, &[standard(), file_name(5, 5, ".", 3), attr(0x90, "$I30", 0, &root), attr_runs(0xA0, "$I30", 0, 0, &[(Some(2), 1)], CS as u64, CS as u64, 0)]);
    v.mark(900, 1);
    let mirror = v.data[4 * CS..5 * CS].to_vec();
    put(&mut v.data, 900 * CS, &mirror);
    let bitmap = v.bitmap.clone();
    put(&mut v.data, 3 * CS, &bitmap);
    // 1023 clusters and one sector
    p64(&mut v.data, 40, clusters * 8);
    let boot = v.data[..512].to_vec();
    put(&mut v.data, 1023 * CS, &boot);
    v.data.truncate(1023 * CS + 512);
    i.data = v.data;
    i.meta.push((900 * CS as u64, size));
    i
}
