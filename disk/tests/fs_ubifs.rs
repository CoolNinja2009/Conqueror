//! The reader of UBIFS and UBI on images that the builder writes from the format description. The image of mkfs.ubifs is in fs_tools.
mod common;
#[path = "common/ubifs.rs"]
mod ubifs;

use common::*;
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};
use ubifs::*;

fn compare(image: &Image) -> (Box<dyn FileSystem>, Vec<Entry>) {
    let f = fs::open(Patched::new(image.data.clone())).unwrap_or_else(|e| panic!("{}", e.text));
    let all = walk(&*f, Walk::default());
    let mut paths: Vec<&str> = all.iter().filter(|e| !e.folder).map(|e| e.path.as_str()).collect();
    paths.sort_unstable();
    let mut want: Vec<&str> = image.files.iter().map(|w| w.0.as_str()).collect();
    want.sort_unstable();
    assert_eq!(paths, want);
    // another reader reads from the entries alone
    let other = fs::open(Patched::new(image.data.clone())).unwrap_or_else(|e| panic!("{}", e.text));
    for (path, data) in &image.files {
        let e = find(&all, path);
        assert!(!e.broken, "{path} is broken");
        assert_eq!(e.size, data.len() as u64, "{path}");
        assert!(read_all(&*other, e) == *data, "content of {path}");
    }
    for folder in &image.folders {
        assert!(find(&all, folder).folder);
    }
    assert!(f.kind().list_only() && !f.clean() && f.used(&mut |_, _| Ok(())).is_err());
    (f, all)
}

fn find<'a>(all: &'a [Entry], path: &str) -> &'a Entry {
    all.iter().find(|e| e.path == path).unwrap_or_else(|| panic!("{path}"))
}

#[test]
fn volume_and_ubi_with_each_journal() {
    for journal in [Journal::None, Journal::Open, Journal::Torn] {
        for test_hash in [false, true] {
            let o = Options { journal, test_hash, flags: 0 };
            for (image, label) in [(build(&o), ""), (build_ubi(&o), "rootfs")] {
                let (f, all) = compare(&image);
                assert_eq!(f.kind(), Kind::Ubifs);
                assert_eq!(f.label(), label);
                assert_eq!(f.note().is_some(), journal == Journal::Torn, "{:?}", f.note());
                assert!(find(&all, "/link").link && find(&all, "/pipe").other);
                assert_eq!(find(&all, "/small.txt").modified, Some(TIME as i64));
                assert_eq!(find(&all, "/sparse.bin").attributes, 0o100_600);
                let e = find(&all, "/zstd.bin");
                let (whole, mut part) = (read_all(&*f, e), [0; 5000]);
                assert_eq!(f.read_file(e, 8100, &mut part).unwrap(), 5000);
                assert_eq!(part, whole[8100..13100]);
                assert_eq!(f.read_file(e, e.size, &mut part).unwrap(), 0);
            }
        }
    }
}

#[test]
fn more_than_one_volume() {
    let ((a, image), (b, _)) = (volume(&PLAIN), volume(&Options { journal: Journal::Open, ..PLAIN }));
    let data = ubi(&[(0, "kernel", vec![b"no file system".to_vec()]), (1, "rootfs", a), (5, "data", b)]);
    let f = fs::open(Patched::new(data)).unwrap_or_else(|e| panic!("{}", e.text));
    let all = walk(&*f, Walk::default());
    assert!(find(&all, "/rootfs").folder && find(&all, "/data").folder);
    assert!(f.note().unwrap().contains("more volumes"));
    for (path, data) in &image.files {
        assert!(read_all(&*f, find(&all, &format!("/rootfs{path}"))) == *data, "{path}");
    }
    assert_eq!(read_all(&*f, find(&all, "/data/new.txt")), b"new");
    let none = fs::open(Patched::new(ubi(&[(0, "kernel", vec![b"no file system".to_vec()])]))).err().unwrap();
    assert!(none.code == "unsupported" && none.text.contains("no UBIFS volume"), "{}", none.text);
}

#[test]
fn refuses_what_it_cannot_read() {
    for (flags, text) in [(0x20, "authentication"), (0x100, "does not know")] {
        let e = fs::open(Patched::new(build(&Options { flags, ..PLAIN }).data)).err().unwrap();
        assert!(e.code == "unsupported" && e.text.contains(text), "{}", e.text);
    }
    let f = fs::open(Patched::new(build(&Options { flags: 0x18, ..PLAIN }).data)).unwrap();
    assert!(f.note().unwrap().contains("encrypted"));
}

#[test]
fn a_damaged_node_gives_an_error() {
    let image = build(&PLAIN);
    // the content of the first block of plain.bin
    let part = &content(3, 5 * 4096)[100..200];
    let at = image.data.windows(100).position(|w| w == part).unwrap();
    let mut data = image.data.clone();
    data[at] ^= 1;
    let f = fs::open(Patched::new(data)).unwrap();
    let all = walk(&*f, Walk::default());
    let e = find(&all, "/plain.bin");
    assert_eq!(f.read_file(e, 0, &mut [0; 10]).unwrap_err().code, "damaged");
    assert_eq!(f.read_file(e, 4096, &mut [0; 10]).unwrap(), 10);
}

#[test]
fn small_devices_do_not_panic() {
    let (plain, ubi) = (build(&PLAIN).data, build_ubi(&PLAIN).data);
    for len in [0, 1, 24, 63, 64, 4095, 4096, 5000] {
        for data in [&plain, &ubi] {
            assert!(fs::open(Patched::new(data[..len].to_vec())).is_err());
        }
    }
}

#[test]
fn hostile_ubifs() {
    let o = Options { journal: Journal::Open, ..PLAIN };
    hostile_with(&build(&o), 0x0610, 1000, read_everything, sums);
    hostile_with(&build_ubi(&o), 0x1831, 700, read_everything, sums);
    hostile(&build_ubi(&o), 0x1832, 300, read_everything);
}

#[test]
fn hostile_variants_reach_the_reader() {
    use std::sync::atomic::{AtomicU32, Ordering};
    static OPENED: AtomicU32 = AtomicU32::new(0);
    /// The number of items. An error is a right answer to damage.
    fn count(f: &dyn FileSystem) -> usize {
        let mut n = 0;
        let _ = f.walk(Walk::default(), &mut |_, _| Ok(()), &mut |_| {
            n += 1;
            Ok(())
        });
        n
    }
    fn one(dev: std::sync::Arc<Patched>) {
        if fs::open(dev).is_ok_and(|f| count(&*f) > 100) {
            OPENED.fetch_add(1, Ordering::Relaxed);
        }
    }
    hostile_with(&build(&Options { journal: Journal::Open, ..PLAIN }), 0x3985, 300, one, sums);
    assert!(OPENED.load(Ordering::Relaxed) > 60, "{OPENED:?}");
}
