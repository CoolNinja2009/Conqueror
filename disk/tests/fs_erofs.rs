//! The reader of EROFS on images that the tests make: each layout, each map of a compressed file, each compression.
mod common;
use common::*;
#[path = "common/erofs.rs"]
mod erofs;
use erofs::{Form, Make, Method};

use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};

fn compare(image: &Image, what: &str) -> (Box<dyn FileSystem>, Vec<Entry>) {
    let f = fs::open(Patched::new(image.data.clone())).unwrap_or_else(|e| panic!("{what}: {}", e.text));
    let all = walk(&*f, Walk::default());
    assert_eq!(f.note(), None, "{what}");
    let mut paths: Vec<&str> = all.iter().filter(|e| !e.folder).map(|e| e.path.as_str()).collect();
    paths.sort_unstable();
    let mut want: Vec<&str> = image.files.iter().map(|w| w.0.as_str()).collect();
    want.sort_unstable();
    assert_eq!(paths, want, "{what}");
    let mut r = Rng(5);
    for (path, data) in &image.files {
        let e = find(&all, path);
        assert!(!e.broken, "{what}: {path} is broken");
        assert_eq!(e.size, data.len() as u64, "{what}: {path}");
        let mut got = vec![0; data.len()];
        let mut at = 0;
        for piece in got.chunks_mut(7001) {
            let n = f.read_file(e, at, piece).unwrap_or_else(|x| panic!("{what}: {path} at {at}: {}", x.text));
            assert_eq!(n, piece.len());
            at += n as u64;
        }
        assert!(got == *data, "{what}: content of {path}, first at {:?}", got.iter().zip(data).position(|(a, b)| a != b));
        assert_eq!(f.read_file(e, e.size, &mut [0; 9]).unwrap(), 0);
        for _ in 0..if data.len() > 100 { 8 } else { 0 } {
            let at = r.below(e.size + 1) as usize;
            let mut b = vec![0; r.below(20_000) as usize];
            let n = f.read_file(e, at as u64, &mut b).unwrap();
            assert!(n == b.len().min(data.len() - at) && b[..n] == data[at..at + n], "{what}: {path} at {at}");
        }
    }
    for folder in &image.folders {
        assert!(find(&all, folder).folder);
    }
    assert!(f.kind() == Kind::Erofs && f.kind().list_only() && !f.clean());
    (f, all)
}

fn find<'a>(all: &'a [Entry], path: &str) -> &'a Entry {
    all.iter().find(|e| e.path == path).unwrap_or_else(|| panic!("{path}"))
}

fn check(m: Make) {
    compare(&erofs::build(m), &format!("{m:?}"));
}

const METHODS: [Method; 4] = [Method::Lz4, Method::Lzma, Method::Deflate, Method::Zstd];

#[test]
fn facts_and_names() {
    for long in [false, true] {
        let (f, all) = compare(&erofs::build(Make { long, ..Default::default() }), "facts");
        assert_eq!(f.label(), "small volume");
        assert!(find(&all, "/link").link && find(&all, "/pipe").other);
        let e = find(&all, "/large Packed.bin");
        assert!(e.compressed && e.resident && e.extents.is_empty());
        assert_eq!((e.modified, e.attributes), (Some(1_700_000_000), 0o100_644));
        let e = find(&all, "/zeros Chunks1.bin");
        assert!(!e.compressed && e.extents.iter().any(|x| x.offset.is_none()));
        let mut names = Vec::new();
        f.walk_names(&mut |_, _| Ok(()), &mut |e| {
            names.push(e.path);
            Ok(())
        })
        .unwrap();
        assert!(names.iter().any(|n| n == "/z again.bin") && names.iter().any(|n| n == "/small Flat.bin"));
    }
}

#[test]
fn block_sizes() {
    for bits in 9..=16 {
        check(Make { bits, ..Default::default() });
        check(Make { bits, long: true, large: true, method: Method::Zstd, ..Default::default() });
    }
}

#[test]
fn full_indexes() {
    for method in METHODS {
        for (large, inline_end, fragments) in [(false, false, false), (true, false, false), (false, true, false), (true, true, false), (false, false, true), (true, false, true)] {
            check(Make { method, large, inline_end, fragments, ..Default::default() });
        }
    }
    check(Make { cluster: 2, large: true, ..Default::default() });
    check(Make { bits: 10, cluster: 3, large: true, method: Method::Lzma, ..Default::default() });
    check(Make { padding: false, ..Default::default() });
}

#[test]
fn compact_indexes() {
    for two in [false, true] {
        for method in METHODS {
            for (large, inline_end, fragments) in [(false, false, false), (true, false, false), (false, true, false), (true, true, false), (false, false, true), (true, false, true)] {
                for long in [false, true] {
                    check(Make { form: Form::Compact(two), method, large, inline_end, fragments, long, ..Default::default() });
                }
            }
        }
        check(Make { form: Form::Compact(two), bits: 9, ..Default::default() });
        check(Make { form: Form::Compact(two), padding: false, ..Default::default() });
    }
    check(Make { form: Form::Compact(false), bits: 14, large: true, ..Default::default() });
    check(Make { form: Form::Compact(false), cluster: 1, large: true, ..Default::default() });
}

#[test]
fn records() {
    for size in [4, 8, 16, 32] {
        for method in METHODS {
            for (large, fragments) in [(false, false), (true, false), (true, true)] {
                // the short records have no place for the high part, and their extents are whole clusters
                if fragments && size < 16 {
                    continue;
                }
                check(Make { form: Form::Records(size), method, cluster: 2, large, fragments, ..Default::default() });
            }
        }
    }
}

#[test]
fn metadata_box_and_devices() {
    check(Make { boxed: true, ..Default::default() });
    check(Make { boxed: true, inline_end: true, large: true, long: true, form: Form::Compact(true), ..Default::default() });
    let image = erofs::build(Make { device: true, ..Default::default() });
    compare(&image, "device");
    // the second device is not in the image
    let mut d = Patched { base: image.data.into(), patches: Default::default(), sector: 512 };
    d.patches.extend((0..4).map(|i| (2560 + 68 + i, 0)));
    erofs::fix(&mut d);
    let e = fs::open(std::sync::Arc::new(d)).err().unwrap();
    assert_eq!(e.code, "unsupported");
    assert!(e.text.contains("more than one device"), "{}", e.text);
}

#[test]
fn wrong_superblocks() {
    let good = erofs::build(Make::default()).data;
    let open = |at: usize, v: u8, sum: bool| {
        let mut p = Patched { base: good.clone().into(), patches: [(at as u64, v)].into(), sector: 512 };
        if sum {
            erofs::fix(&mut p);
        }
        fs::open(std::sync::Arc::new(p)).err().unwrap()
    };
    assert!(open(1024 + 64, b'X', false).text.contains("checksum"));
    for (at, v) in [(1024 + 81, 0x80), (1024 + 84, 0x1f), (1024 + 90, 1)] {
        assert_eq!(open(at, v, true).code, "unsupported");
    }
    // a small device
    for n in [0, 100, 1024, 1100, 2000] {
        assert!(fs::open(Patched::new(good[..n].to_vec())).is_err());
    }
}

/// Damage of the compressed content gives an error and never wrong content when the stream shows it.
#[test]
fn damaged_content_is_an_error() {
    let image = erofs::build(Make { method: Method::Zstd, large: true, ..Default::default() });
    let f = fs::open(Patched::new(image.data.clone())).unwrap();
    let e = walk(&*f, Walk::default()).into_iter().find(|e| e.path == "/large Packed.bin").unwrap();
    let mut data = image.data.clone();
    let mut magic = 0;
    for at in 0..data.len() - 4 {
        if data[at..at + 4] == [0x28, 0xb5, 0x2f, 0xfd] {
            data[at] = 0x29;
            magic += 1;
        }
    }
    assert!(magic > 5);
    let f = fs::open(Patched::new(data)).unwrap();
    let mut b = vec![0; e.size as usize];
    assert_eq!(f.read_file(&e, 0, &mut b).err().unwrap().code, "damaged");
}

/// The map of a large file comes in parts of 65,536 indexes. Reads go over the end of a part, and start in each one.
#[test]
fn large_files() {
    let block = 512usize;
    let d: Vec<u8> = (0..(65_536 * 2 + 40) * block / 8).flat_map(|i| (i as u64 / 40).to_le_bytes()).collect();
    for (form, large, inline_end, fragments) in [(Form::Full, true, false, false), (Form::Compact(true), false, true, false), (Form::Compact(true), true, false, true)] {
        let image = erofs::build_with(Make { bits: 9, form, large, inline_end, fragments, ..Default::default() }, Some(d.clone()));
        let f = fs::open(Patched::new(image.data)).unwrap();
        let e = walk(&*f, Walk::default()).into_iter().find(|e| e.path == "/more.bin").unwrap();
        for part in [2usize, 1, 0] {
            for near in [0, 1, 511, 3000, 20_000] {
                for at in [part * 65_536 * block + near, (part * 65_536 * block).saturating_sub(near)] {
                    let mut b = vec![0; 40_000];
                    let n = f.read_file(&e, at as u64, &mut b).unwrap_or_else(|x| panic!("{form:?} at {at}: {}", x.text));
                    assert!(n == b.len().min(d.len() - at) && b[..n] == d[at..at + n], "{form:?} at {at}");
                }
            }
        }
        assert!(read_all(&*f, &e) == d);
    }
}

/// Sizes that a damaged inode can have: the reader refuses them, or reads only the part that it needs.
#[test]
fn sizes_without_a_limit() {
    for (form, name) in [(Form::Full, "/large Packed.bin"), (Form::Compact(true), "/large Packed.bin"), (Form::Records(16), "/large Packed.bin"), (Form::Records(4), "/large Packed.bin"), (Form::Full, "/large Chunks1.bin"), (Form::Full, "/large Flat.bin")] {
        let image = erofs::build(Make { form, long: true, cluster: if matches!(form, Form::Records(_)) { 2 } else { 0 }, ..Default::default() });
        let good = fs::open(Patched::new(image.data.clone())).unwrap();
        let e = walk(&*good, Walk::default()).into_iter().find(|e| e.path == name).unwrap();
        let at = image.meta[1].0 + e.id * 32 + 8;
        for size in [1u64 << 31, 1 << 40, 1 << 62, i64::MAX as u64, u64::MAX] {
            let mut data = image.data.clone();
            p64(&mut data, at as usize, size);
            let f = fs::open(Patched::new(data)).unwrap();
            if let Some(e) = walk(&*f, Walk::default()).into_iter().find(|e| e.path == name) {
                assert_eq!(e.size, size);
                for at in [0, size / 2, size - 10] {
                    let mut b = vec![0; 8192];
                    // the start of a file is still there. The rest is an error
                    if let Ok(n) = f.read_file(&e, at, &mut b) {
                        assert!(at == 0 && n == 8192, "{form:?} {name} {size} at {at}");
                    }
                }
            }
        }
    }
}

/// The number of rounds. A smaller one is for a first run, to see the memory.
fn rounds(n: u32) -> u32 {
    std::env::var("CONQUEROR_FS_ROUNDS").ok().and_then(|v| v.parse().ok()).unwrap_or(n)
}

#[test]
fn hostile_images() {
    let forms = [Form::Full, Form::Compact(true), Form::Records(16), Form::Records(4)];
    for (n, form) in forms.into_iter().enumerate() {
        let image = erofs::build(Make { form, large: n % 2 == 1, cluster: if matches!(form, Form::Records(_)) { 2 } else { 0 }, inline_end: n == 1, fragments: n == 0 || n == 2, method: METHODS[n], bits: 10, ..Default::default() });
        hostile_with(&image, 11 + n as u64, rounds(500), read_everything, erofs::fix);
    }
    hostile_with(&erofs::build(Make { boxed: true, bits: 10, ..Default::default() }), 21, rounds(250), read_everything, erofs::fix);
    hostile_with(&erofs::build(Make { device: true, bits: 10, ..Default::default() }), 22, rounds(250), read_everything, erofs::fix);
}

/// The image `erofs-minix-magic` of util-linux is the start of a real volume of 1.4 GB, with zeros in the place of all content. It has
/// the inode and the compact index of one whole program, which the real tools made. The test puts known content into its five blocks.
#[test]
fn an_index_of_the_real_tools() {
    let Some(folder) = std::env::var_os("CONQUEROR_FS_IMAGES") else {
        println!("CONQUEROR_FS_IMAGES is not set: no image to read.");
        return;
    };
    let mut image = std::fs::read(std::path::Path::new(&folder).join("erofs-minix-magic.img")).unwrap();
    let e = Entry { id: 115, size: 68_952, valid: 68_952, compressed: true, resident: true, ..Default::default() };
    // zeros are not a stream: an error and no content
    let f = fs::open(Patched::new(image.clone())).unwrap_or_else(|e| panic!("{}", e.text));
    assert_eq!(f.read_file(&e, 0, &mut [0; 100]).err().unwrap().code, "damaged");
    // the ends of the extents and the blocks 4 to 8, from the bytes of the index by hand
    let d: Vec<u8> = (0..68_952 / 8).flat_map(|i| (i as u64 / 300).to_le_bytes()).collect();
    let mut from = 0;
    for (n, end) in [2 * 4096 + 1487, 3 * 4096 + 3556, 5 * 4096 + 533, 6 * 4096 + 2732, 68_952].into_iter().enumerate() {
        let s = erofs::lz4(&d[from..end]);
        put(&mut image, (n + 5) * 4096 - s.len(), &s);
        from = end;
    }
    let f = fs::open(Patched::new(image)).unwrap();
    assert!(read_all(&*f, &e) == d);
}
