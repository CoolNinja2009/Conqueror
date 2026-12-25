//! A small HFS volume from the format description (Inside Macintosh: Files): catalog, extents file, names in MacRoman,
//! and an HFS volume around an HFS+ volume.
use crate::common::*;

const EPOCH: u32 = 2_082_844_800;
/// The first allocation block in sectors.
const FIRST: usize = 9;

fn b16(b: &mut [u8], at: usize, v: usize) {
    put(b, at, &u16::try_from(v).unwrap().to_be_bytes());
}
fn b32(b: &mut [u8], at: usize, v: usize) {
    put(b, at, &(v as u32).to_be_bytes());
}

type Runs = Vec<(usize, usize)>;
type Records = Vec<(Vec<u8>, Vec<u8>)>;

struct Volume {
    data: Vec<u8>,
    meta: Vec<(u64, u64)>,
    bs: usize,
    next: usize,
    overflow: Records,
}

impl Volume {
    fn place(&self, block: usize) -> usize {
        FIRST * 512 + block * self.bs
    }
    /// Writes the content in pieces of `most` blocks, with a free block between two pieces.
    fn store(&mut self, content: &[u8], most: usize) -> Runs {
        let mut runs = Vec::new();
        for part in content.chunks(most * self.bs) {
            let n = part.len().div_ceil(self.bs);
            let at = self.place(self.next);
            put(&mut self.data, at, part);
            runs.push((self.next, n));
            self.next += n + 1;
        }
        runs
    }
    /// The first 3 extents. The others go to the extents file.
    fn extents(&mut self, id: usize, runs: &Runs) -> [u8; 12] {
        let record = |list: &[(usize, usize)]| {
            let mut r = [0; 12];
            for (i, e) in list.iter().enumerate() {
                b16(&mut r, i * 4, e.0);
                b16(&mut r, i * 4 + 2, e.1);
            }
            r
        };
        let mut start = 0;
        for (i, list) in runs.chunks(3).enumerate() {
            if i > 0 {
                let mut key = vec![0; 7];
                b32(&mut key, 1, id);
                b16(&mut key, 5, start);
                self.overflow.push((key, record(list).to_vec()));
            }
            start += list.iter().map(|e| e.1).sum::<usize>();
        }
        record(&runs[..runs.len().min(3)])
    }
}

/// A B-tree with nodes of 512 bytes: the header, the leaf nodes in a mixed order, and one index node on top.
fn tree(records: &Records, key: usize) -> Vec<u8> {
    let node = |kind: u8, height: u8, records: &[Vec<u8>], next: usize, before: usize| {
        let mut n = vec![0; 512];
        b32(&mut n, 0, next);
        b32(&mut n, 4, before);
        (n[8], n[9]) = (kind, height);
        b16(&mut n, 10, records.len());
        let mut at = 14;
        for (i, r) in records.iter().enumerate() {
            b16(&mut n, 510 - i * 2, at);
            put(&mut n, at, r);
            at += r.len();
        }
        b16(&mut n, 510 - records.len() * 2, at);
        assert!(at <= 510 - records.len() * 2);
        n
    };
    let mut leaves: Vec<Vec<Vec<u8>>> = Vec::new();
    let mut room = 0;
    for (k, d) in records {
        let mut r = vec![k.len() as u8];
        r.extend_from_slice(k);
        r.resize(r.len().next_multiple_of(2), 0);
        r.extend_from_slice(d);
        if leaves.is_empty() || room < r.len() + 2 {
            leaves.push(Vec::new());
            room = 512 - 16;
        }
        room -= r.len() + 2;
        leaves.last_mut().unwrap().push(r);
    }
    // the leaf i is in the node count - i: the order of the nodes is not the order of the names
    let count = leaves.len();
    let mut out = vec![0; (count + 2) * 512];
    let mut head = vec![0; 106];
    b16(&mut head, 0, if count == 0 { 0 } else { 2 });
    b32(&mut head, 2, if count == 0 { 0 } else { count + 1 });
    b32(&mut head, 6, records.len());
    b32(&mut head, 10, count);
    b32(&mut head, 14, usize::from(count > 0));
    b16(&mut head, 18, 512);
    b16(&mut head, 20, key);
    b32(&mut head, 22, count + 2);
    put(&mut out, 0, &node(1, 0, &[head, vec![0; 128], vec![0xff; 256]], 0, 0));
    let mut index = Vec::new();
    for (i, l) in leaves.iter().enumerate() {
        put(&mut out, (count - i) * 512, &node(0xff, 1, l, count - i - 1, if i == 0 { 0 } else { count - i + 1 }));
        if index.len() < 10 {
            let mut r = l[0][..usize::from(l[0][0]) + 1].to_vec();
            r.resize(key + 1, 0);
            r[0] = key as u8;
            r.extend_from_slice(&((count - i) as u32).to_be_bytes());
            index.push(r);
        }
    }
    put(&mut out, (count + 1) * 512, &node(0, 2, &index, 0, 0));
    out
}

fn catalog_key(parent: usize, name: &[u8]) -> Vec<u8> {
    let mut k = vec![0; 6];
    b32(&mut k, 1, parent);
    k[5] = name.len() as u8;
    k.extend_from_slice(name);
    k
}

fn folder(id: usize) -> Vec<u8> {
    let mut d = vec![0; 70];
    d[0] = 1;
    b32(&mut d, 6, id);
    b32(&mut d, 10, (EPOCH + 1_600_000_000) as usize);
    b32(&mut d, 14, (EPOCH + 1_700_000_000) as usize);
    d
}

/// `bs`: the size of an allocation block. HFS permits each multiple of 512.
pub fn build(bs: usize, resource: bool) -> Image {
    let blocks = (3 << 20) / bs;
    let mut v = Volume { data: vec![0; FIRST * 512 + blocks * bs + 1024], meta: vec![(1024, 162)], bs, next: 0, overflow: Vec::new() };
    let mut catalog: Records = vec![(catalog_key(1, b"Daten \x8a"), folder(2))];
    let mut files = Vec::new();
    // the parent, the name on the disk, the path, the content, the most blocks of a piece, the Finder flags, locked
    let mut plan: Vec<(usize, Vec<u8>, String, Vec<u8>, usize, usize, bool)> = vec![
        (2, b"empty".to_vec(), "/empty".into(), Vec::new(), 1, 0, false),
        (2, b"small.txt".to_vec(), "/small.txt".into(), b"Hello, Macintosh".to_vec(), 1, 0, true),
        (2, b"three".to_vec(), "/three".into(), content(1, 5 * bs + 7), 2, 0x4000, false),
        (2, b"pieces.bin".to_vec(), "/pieces.bin".into(), content(2, 25 * bs + 300), 2, 0, false),
        (2, b"one piece".to_vec(), "/one piece".into(), content(3, 40 * bs), 1000, 0, false),
        (2, b"1/2 \x80\xa7\xf0\xff".to_vec(), "/1_2 Äß\u{f8ff}ˇ".into(), b"odd".to_vec(), 1, 0, false),
        (2, b"alias".to_vec(), "/alias".into(), Vec::new(), 1, 0x8000, false),
        (17, b"at the bottom".to_vec(), "/Ordner f\u{fc}r/deep/at the bottom".into(), b"deep".to_vec(), 1, 0, false),
    ];
    for i in 0..150 {
        plan.push((16, format!("many {i}").into_bytes(), format!("/Ordner f\u{fc}r/many {i}"), format!("file {i}").into_bytes(), 1, 0, false));
    }
    catalog.push((catalog_key(2, b"Ordner f\x9fr"), folder(16)));
    catalog.push((catalog_key(16, b"deep"), folder(17)));
    for (n, (parent, name, path, data, most, flags, locked)) in plan.into_iter().enumerate() {
        let id = 20 + n;
        let runs = v.store(&data, most);
        let mut d = vec![0; 102];
        d[0] = 2;
        d[2] = 0x80 | u8::from(locked);
        put(&mut d, 4, b"TEXTttxt");
        b16(&mut d, 12, flags);
        b32(&mut d, 20, id);
        b32(&mut d, 26, data.len());
        b32(&mut d, 30, data.len().next_multiple_of(bs));
        b32(&mut d, 44, (EPOCH + 1_600_000_000) as usize);
        b32(&mut d, 48, (EPOCH + 1_700_000_000) as usize);
        put(&mut d, 74, &v.extents(id, &runs));
        if resource && path == "/small.txt" {
            let r = v.store(b"resource", 1);
            b32(&mut d, 36, 8);
            b32(&mut d, 40, bs);
            put(&mut d, 86, &v.extents(id, &r));
        }
        catalog.push((catalog_key(parent, &name), d));
        files.push((path, data));
    }
    // the records of the kinds 3 and 4 tell the folder of an item
    let mut thread = vec![0; 46];
    thread[0] = 3;
    b32(&mut thread, 10, 1);
    catalog.push((catalog_key(2, b""), thread));
    catalog.sort();
    let c = tree(&catalog, 37);
    // the catalog has more than 3 pieces, so the extents file is necessary to read it
    let runs = v.store(&c, (c.len() / bs / 5).max(1));
    assert!(runs.len() > 3);
    for r in &runs {
        let at = v.place(r.0) as u64;
        v.meta.push((at, (r.1 * bs) as u64));
    }
    let catalog_extents = v.extents(4, &runs);
    v.overflow.sort();
    let x = tree(&v.overflow.clone(), 7);
    let runs = v.store(&x, 1000);
    v.meta.push((v.place(runs[0].0) as u64, x.len() as u64));
    let extents_extents = v.extents(3, &runs);
    assert!(v.next < blocks);

    let mut m = vec![0; 512];
    put(&mut m, 0, b"BD");
    b16(&mut m, 10, 0x100);
    b16(&mut m, 14, 3);
    b16(&mut m, 18, blocks);
    b32(&mut m, 20, bs);
    b32(&mut m, 24, bs * 4);
    b16(&mut m, 28, FIRST);
    b32(&mut m, 30, 1000);
    m[36] = 7;
    put(&mut m, 37, b"Daten \x8a");
    b32(&mut m, 84, files.len());
    b32(&mut m, 88, 2);
    b32(&mut m, 130, x.len().next_multiple_of(bs));
    put(&mut m, 134, &extents_extents);
    b32(&mut m, 146, c.len().next_multiple_of(bs));
    put(&mut m, 150, &catalog_extents);
    put(&mut v.data, 1024, &m);
    let end = v.data.len() - 1024;
    put(&mut v.data, end, &m);
    Image { data: v.data, meta: v.meta, files, folders: vec!["/Ordner f\u{fc}r".into(), "/Ordner f\u{fc}r/deep".into()], deleted: Vec::new(), cluster: bs as u64 }
}

/// An HFS volume around the HFS+ volume of the other builder. The second value is the start of the inner volume.
pub fn wrapper() -> (Image, usize) {
    let mut inner = hfsplus::build(false);
    let bs = 4096;
    let (first, skip) = (16, 5);
    let start = first * 512 + skip * bs;
    let count = inner.data.len().div_ceil(bs);
    let mut data = vec![0; start + (count + 2) * bs + 1024];
    put(&mut data, start, &inner.data);
    let m = &mut data[1024..1536];
    put(m, 0, b"BD");
    b16(m, 10, 0x100);
    b16(m, 14, 3);
    b16(m, 18, skip + count + 2);
    b32(m, 20, bs);
    b16(m, 28, first);
    m[36] = 4;
    put(m, 37, b"Wrap");
    put(m, 124, b"H+");
    b16(m, 126, skip);
    b16(m, 128, count);
    inner.data = data;
    for r in &mut inner.meta {
        r.0 += start as u64;
    }
    inner.meta.push((1024, 162));
    (inner, start)
}
