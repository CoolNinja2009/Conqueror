//! The reader of F2FS on volumes that the builder writes, on damaged volumes, and its decompression on streams.
mod common;
#[path = "common/f2fs.rs"]
mod f2fs;
use std::io::Read;

use common::*;
use conqueror_disk::fs::f2fs::packed;
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};
use f2fs::{Options, FULL, PLAIN};

fn compare(image: &Image) -> (Box<dyn FileSystem>, Vec<Entry>) {
    let f = fs::open(Patched::new(image.data.clone())).unwrap_or_else(|e| panic!("{}", e.text));
    let all = walk(&*f, Walk::default());
    let mut paths: Vec<&str> = all.iter().filter(|e| !e.folder).map(|e| e.path.as_str()).collect();
    paths.sort_unstable();
    let mut want: Vec<&str> = image.files.iter().map(|w| w.0.as_str()).collect();
    want.sort_unstable();
    assert_eq!(paths, want);
    for (path, data) in &image.files {
        let e = find(&all, path);
        assert!(!e.broken, "{path} is broken");
        assert_eq!(e.size, data.len() as u64, "{path}");
        assert!(read_all(&*f, e) == *data, "content of {path}");
        assert_eq!(f.read_file(e, e.size, &mut [0; 9]).unwrap(), 0);
    }
    for folder in &image.folders {
        assert!(all.iter().any(|e| e.folder && &e.path == folder), "folder {folder}");
    }
    assert_eq!(all.iter().filter(|e| e.folder).count(), image.folders.len());
    assert!(f.kind().list_only() && !f.clean() && f.kind() == Kind::F2fs);
    assert_eq!(f.label(), "Flash Größe");
    (f, all)
}

fn find<'a>(all: &'a [Entry], path: &str) -> &'a Entry {
    all.iter().find(|e| e.path == path).unwrap_or_else(|| panic!("{path}"))
}

#[test]
fn volumes() {
    for o in [
        PLAIN,
        FULL,
        Options { compact: false, ..PLAIN },
        Options { compact: false, closed: false, ..FULL },
        Options { closed: false, ..PLAIN },
        Options { payload: 2, ..PLAIN },
        Options { payload: 2, large_bitmap: true, ..PLAIN },
        Options { torn: true, ..PLAIN },
        Options { block: 16384, compact: false, ..FULL },
    ] {
        let image = f2fs::build(o);
        let (f, all) = compare(&image);
        assert_eq!(f.note().is_some(), !o.closed, "{:?}", f.note());
        let small = find(&all, "/small.txt");
        assert!(small.resident && small.modified == Some(1_700_000_000) && small.accessed == Some(1_700_000_001));
        assert_eq!(small.created, o.extra.then_some(1_600_000_000));
        assert_eq!(small.attributes, 0o100644);
        assert!(find(&all, "/link").link && find(&all, "/pipe").other && find(&all, "/sparse.bin").pieces() > 2);
        let mut names = Vec::new();
        f.walk_names(&mut |_, _| Ok(()), &mut |e| {
            names.push(e.path);
            Ok(())
        })
        .unwrap();
        assert!(names.iter().any(|n| n == "/again.txt") && names.iter().any(|n| n == "/small.txt"));
        if o.extra {
            // reads at any place of a cluster, with a new reader for the same entry
            let e = find(&all, "/lz4.bin");
            assert!(e.compressed);
            let whole = &image.files.iter().find(|f| f.0 == "/lz4.bin").unwrap().1;
            let g = fs::open(Patched::new(image.data.clone())).unwrap();
            let mut r = Rng(5);
            for _ in 0..200 {
                let at = r.below(e.size) as usize;
                let mut part = vec![1; r.below(60_000) as usize + 1];
                let n = g.read_file(e, at as u64, &mut part).unwrap();
                assert_eq!(n, part.len().min(whole.len() - at));
                assert!(part[..n] == whole[at..at + n]);
            }
        }
    }
}

#[test]
fn the_tree_of_nodes() {
    let (data, size, blocks) = f2fs::build_far();
    let f = fs::open(Patched::new(data)).unwrap();
    let all = walk(&*f, Walk::default());
    let e = find(&all, "/far.bin");
    assert!(!e.broken && e.size == size && e.extents.iter().map(|x| x.length).sum::<u64>() == 12 * 4096);
    for (n, d) in &blocks {
        let mut b = vec![1; 4096];
        assert_eq!(f.read_file(e, n * 4096, &mut b).unwrap(), 4096);
        assert!(b == *d, "block {n}");
        if !blocks.iter().any(|o| o.0 == n + 1) && n + 1 < size / 4096 {
            f.read_file(e, (n + 1) * 4096, &mut b).unwrap();
            assert!(b.iter().all(|b| *b == 0));
        }
    }
}

#[test]
fn encrypted() {
    let f = fs::open(Patched::new(f2fs::build_encrypted())).unwrap();
    let all = walk(&*f, Walk::default());
    let e = all.iter().find(|e| e.path.starts_with("/secret/encrypted name ")).unwrap();
    assert!(e.encrypted && find(&all, "/secret").encrypted && !find(&all, "/plain 3").encrypted);
    assert_eq!(f.read_file(e, 0, &mut [0; 10]).unwrap_err().code, "unsupported");
    assert!(f.note().unwrap().contains("encrypted"));
}

#[test]
fn refuses_what_it_cannot_read() {
    let image = f2fs::build(PLAIN);
    for (at, value, what) in [(2201 + 68, b'/', "more than one device"), (2180 + 3, 1, "does not know")] {
        let mut data = image.data.clone();
        for copy in [1024, 4096 + 1024] {
            data[copy + at] = value;
            f2fs::fix_super(&mut data[copy..copy + 3072]);
        }
        let e = fs::open(Patched::new(data)).err().unwrap();
        assert_eq!(e.code, "unsupported");
        assert!(e.text.contains(what), "{}", e.text);
    }
    // the copy of the superblock helps when the first one has wrong bytes
    let mut data = image.data.clone();
    data[1024 + 1700] ^= 1;
    assert!(fs::open(Patched::new(data.clone())).is_ok());
    data[4096 + 1024 + 1700] ^= 1;
    assert_eq!(fs::open(Patched::new(data)).err().unwrap().code, "damaged");
    // without the first signature, the copy can be from an old format
    let mut data = image.data;
    data[1024] = 0;
    assert_eq!(fs::open(Patched::new(data)).err().unwrap().code, "unsupported");
}

#[test]
fn wrong_compressed_content_gives_an_error() {
    let image = f2fs::build(FULL);
    let f = fs::open(Patched::new(image.data.clone())).unwrap();
    let all = walk(&*f, Walk::default());
    for name in ["/lzo.bin", "/lz4.bin", "/zstd.bin", "/lzorle.bin"] {
        let e = find(&all, name);
        let mut data = image.data.clone();
        data[e.extents[0].offset.unwrap() as usize + 200] ^= 0x10;
        let g = fs::open(Patched::new(data)).unwrap();
        assert_eq!(g.read_file(e, 5, &mut [0; 100]).unwrap_err().code, "damaged", "{name}");
    }
    // a missing node gives a broken file, not zeros
    let image = f2fs::build(PLAIN);
    let f = fs::open(Patched::new(image.data.clone())).unwrap();
    let id = find(&walk(&*f, Walk::default()), "/nodes.bin").id as u32;
    let mut data = image.data;
    let node = (4096..data.len() / 4096).find(|b| {
        let n = |at: usize| u32::from_le_bytes(data[b * 4096 + at..b * 4096 + at + 4].try_into().unwrap());
        n(4076) == id && n(4072) != id
    });
    data[node.unwrap() * 4096 + 4072] ^= 1;
    let f = fs::open(Patched::new(data)).unwrap();
    let all = walk(&*f, Walk::default());
    let e = find(&all, "/nodes.bin");
    assert!(e.broken && f.read_file(e, 0, &mut [0; 10]).is_err());
}

#[test]
fn streams() {
    // the streams of liblzo2 are also right in version 1, when their first bytes say so
    let mut data = Vec::new();
    flate2::read::GzDecoder::new(&include_bytes!("data/lzo_vectors.bin.gz")[..]).read_to_end(&mut data).unwrap();
    let (mut at, mut count) = (0, 0);
    while at < data.len() {
        let n = |i: usize| u32::from_le_bytes(data[at + i * 4..at + i * 4 + 4].try_into().unwrap()) as usize;
        let (size, len) = (n(1), n(3));
        let stream = &data[at + 16..at + 16 + len];
        let want = fs::lzo::decompress(stream, size).unwrap();
        let mut one = vec![17, 1];
        one.extend_from_slice(stream);
        assert!(packed::lzo_rle(&one, size).as_deref() == Some(&want[..]));
        assert_eq!(packed::lzo_rle(&one, size - 1), None);
        at += 16 + len;
        count += 1;
    }
    assert_eq!(count, 20);
    // from the text of the format: 4 literals, a run of 4 + (2 << 3 | 5) zeros with 2 literals after it, the end
    assert_eq!(packed::lzo_rle(&[17, 1, 21, 1, 2, 3, 4, 0x18 | 5, 0xfe, 0xff, 2, 8, 9, 17, 0, 0], 100).unwrap(), [&[1, 2, 3, 4][..], &[0; 25], &[8, 9]].concat());
    // LZ4: 1 literal, a copy that overlaps with 19 + 1 bytes, 5 literals
    assert_eq!(packed::lz4(&[0x1f, b'a', 1, 0, 1, 0x50, b'b', b'c', b'd', b'e', b'f'], 100).unwrap(), b"aaaaaaaaaaaaaaaaaaaaabcdef");
    let mut r = Rng(77);
    for method in 0..4 {
        for (seed, size) in [(1, 4 * 4096), (2, 16 * 4096), (3, 1 << 20)] {
            let plain = f2fs::prose(seed, size);
            let stream = f2fs::pack(method, &plain);
            assert!(stream.len() < size);
            assert!(packed::unpack(method, &stream, size).is_some_and(|o| o == plain), "method {method}, size {size}");
            assert_eq!(packed::unpack(method, &stream, size - 1), None);
            assert_eq!(packed::unpack(method, &stream, size + 1), None);
            for _ in 0..if size > 1 << 17 { 10 } else { 300 } {
                let mut bad = stream.clone();
                for _ in 0..1 + r.below(4) {
                    let i = r.below(bad.len() as u64) as usize;
                    bad[i] = r.next() as u8;
                }
                bad.truncate(bad.len() - r.below(3) as usize);
                assert!(packed::unpack(method, &bad, size).is_none_or(|o| o.len() == size));
            }
        }
    }
}

/// Right checksums again for the superblocks and the checkpoints.
fn sums(dev: &mut Patched) {
    let mut fix = |at: usize, len: usize, f: fn(&mut [u8])| {
        if dev.patches.range(at as u64..(at + len) as u64).next().is_none() {
            return;
        }
        let mut b = dev.base[at..at + len].to_vec();
        for (p, v) in dev.patches.range(at as u64..(at + len) as u64) {
            b[*p as usize - at] = *v;
        }
        let old = b.clone();
        f(&mut b);
        for (n, (a, b)) in old.iter().zip(&b).enumerate() {
            if a != b {
                dev.patches.insert((at + n) as u64, *b);
            }
        }
    };
    fix(1024, 3072, f2fs::fix_super);
    fix(512 * 4096, 4096, f2fs::fix_checkpoint);
    fix(1024 * 4096, 4096, f2fs::fix_checkpoint);
    // the last block of a pack has the same change as the first
    for pack in [512u64 * 4096, 1024 * 4096] {
        let changed: Vec<(u64, u8)> = dev.patches.range(pack..pack + 4096).map(|p| (*p.0, *p.1)).collect();
        let total = u64::from(u32::from_le_bytes(dev.base[pack as usize + 136..pack as usize + 140].try_into().unwrap()));
        dev.patches.extend(changed.into_iter().map(|(at, v)| (at + (total - 1) * 4096, v)));
    }
}

/// The damaged volumes that the reader opened. Without this count, a test of refused volumes only would look right.
static OPENED: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
fn read_and_count(dev: std::sync::Arc<Patched>) {
    OPENED.fetch_add(u32::from(fs::open(dev.clone()).is_ok()), std::sync::atomic::Ordering::Relaxed);
    read_everything(dev);
}

#[test]
fn damaged_volumes() {
    hostile_with(&f2fs::build(Options { names: 40, ..PLAIN }), 11, 2000, read_and_count, sums);
    // without the feature of checksums in the inodes, the damage goes to the parsers
    let mut image = f2fs::build(Options { names: 40, ..FULL });
    for at in [1024, 4096 + 1024] {
        image.data[at + 2180] &= !0x20;
        f2fs::fix_super(&mut image.data[at..at + 3072]);
    }
    hostile_with(&image, 12, 2000, read_and_count, sums);
    let opened = OPENED.load(std::sync::atomic::Ordering::Relaxed);
    println!("{opened} of 4000 volumes opened");
    assert!(opened > 1500);
}

#[test]
fn small_devices() {
    let image = f2fs::build(PLAIN);
    for len in [0, 1, 512, 1024, 1030, 2048, 4096, 8192, 1 << 20, 3 << 20] {
        assert!(fs::open(Patched::new(image.data[..len].to_vec())).is_err());
    }
}
