//! The reader of YAFFS2 and YAFFS1 on dumps that the builder writes from the format description. No dump of a real tool was available.
mod common;
#[path = "common/yaffs2.rs"]
mod yaffs2;

use common::*;
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};
use yaffs2::*;

const USUAL: Shape = Shape { page: 2048, spare: 64, kept: Kept::Sum(0), big: false };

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
fn each_layout() {
    for (page, spare, kept) in [
        (2048, 64, Kept::Sum(0)),
        (2048, 64, Kept::Sum(2)),
        (2048, 64, Kept::Bare(2)),
        (2048, 64, Kept::Extra(2)),
        (4096, 128, Kept::Sum(0)),
        (4096, 128, Kept::Bare(40)),
        (4096, 224, Kept::Sum(2)),
        (512, 16, Kept::One),
        (512, 16, Kept::OneLinux),
    ] {
        for big in [false, true] {
            let s = Shape { page, spare, kept, big };
            println!("{s:?}");
            let (f, all) = compare(&build(s));
            assert_eq!(f.kind(), Kind::Yaffs2);
            assert_eq!(f.note(), None, "{s:?}");
            assert!(find(&all, "/link").link && find(&all, "/pipe").other);
            assert_eq!(find(&all, "/small.txt").modified, Some(i64::from(TIME)));
            assert_eq!(find(&all, "/small.txt").attributes, 0o100_644);
            let e = find(&all, "/plain.bin");
            let (whole, mut part) = (read_all(&*f, e), [0; 5000]);
            assert_eq!(f.read_file(e, 1000, &mut part).unwrap(), 5000);
            assert_eq!(part, whole[1000..6000]);
            assert_eq!(f.read_file(e, e.size, &mut part).unwrap(), 0);
        }
    }
}

#[test]
fn images_of_mkyaffs2image() {
    for big in [false, true] {
        let (f, _) = compare(&tool(big));
        assert_eq!(f.note(), None);
    }
}

#[test]
fn hard_links_and_empty_first_blocks() {
    let mut f = Flash::new(USUAL);
    f.data = vec![0xff; 2112 * 64 * 3];
    f.item(1, 3, 1, "", 0o040_755, 0);
    f.file(300, 1, "one", b"same");
    f.header(301, 0, &Header { kind: 4, parent: 1, name: "two", mode: 0, size: 0, target: 300, shadows: 0, shrink: false });
    let (f, _) = compare(&f.image(vec![("/one".into(), b"same".to_vec())], Vec::new()));
    let mut names = Vec::new();
    f.walk_names(&mut |_, _| Ok(()), &mut |e| {
        names.push(e.path);
        Ok(())
    })
    .unwrap();
    assert_eq!(names, ["/one", "/two"]);
}

#[test]
fn a_lost_folder_and_large_files() {
    let mut f = Flash::new(USUAL);
    f.item(1, 3, 1, "", 0o040_755, 0);
    // the folder 400 has no header
    f.file(300, 400, "orphan", b"lost");
    let size = (5u64 << 30) + 9;
    f.header(301, 0, &Header { kind: 1, parent: 1, name: "large", mode: 0o100_644, size, target: 0, shadows: 0, shrink: false });
    f.page(301, (size / 2048) as u32 + 1, 9, 0, b"last part", None);
    let f = fs::open(Patched::new(f.image(Vec::new(), Vec::new()).data)).unwrap_or_else(|e| panic!("{}", e.text));
    let all = walk(&*f, Walk::default());
    assert_eq!(read_all(&*f, find(&all, "/lost+found/orphan")), b"lost");
    let (e, mut end) = (find(&all, "/large"), [1; 20]);
    assert_eq!(e.size, size);
    assert_eq!(f.read_file(e, size - 12, &mut end).unwrap(), 12);
    assert_eq!(end[..12], *b"\0\0\0last part");
}

/// One wrong bit in the tags is corrected. More wrong bits give a note, and a file with a missing part gives an error.
#[test]
fn damaged_tags() {
    for kept in [Kept::Sum(0), Kept::One] {
        let s = if kept == Kept::One { Shape { page: 512, spare: 16, kept, big: false } } else { USUAL };
        let image = build(s);
        let step = s.page + s.spare;
        // a page with content of plain.bin
        let part = &content(3, 20 * s.page + 77)[5 * s.page..5 * s.page + 100];
        let at = image.data.windows(100).position(|w| w == part).unwrap();
        assert_eq!(at % step, 0);
        for bit in 0..8 {
            let mut data = image.data.clone();
            data[at + s.page + 1] ^= 1 << bit;
            let f = fs::open(Patched::new(data)).unwrap();
            let all = walk(&*f, Walk::default());
            assert_eq!(f.note(), None);
            assert!(read_all(&*f, find(&all, "/plain.bin")) == content(3, 20 * s.page + 77), "{kept:?} {bit}");
        }
        let mut data = image.data.clone();
        // YAFFS1: bits whose numbers give no place of one bit
        data[at + s.page] ^= if kept == Kept::One { 0 } else { 0x13 };
        data[at + s.page + 2] ^= if kept == Kept::One { 0 } else { 0x31 };
        data[at + s.page + 11] ^= if kept == Kept::One { 0xc0 } else { 0 };
        data[at + s.page + 12] ^= if kept == Kept::One { 0x3f } else { 0 };
        let f = fs::open(Patched::new(data)).unwrap();
        let all = walk(&*f, Walk::default());
        assert!(f.note().is_some(), "{kept:?}");
        let e = find(&all, "/plain.bin");
        assert!(e.broken && f.read_file(e, 0, &mut [0; 10]).is_err());
        assert_eq!(read_all(&*f, find(&all, "/small.txt")), b"hello flash");
    }
}

/// The checksum of YAFFS1 can take three wrong bits for one other bit. The part of the file is then missing, which must not look like a hole.
#[test]
fn a_wrong_correction_of_yaffs1_is_no_hole() {
    let image = build(Shape { page: 512, spare: 16, kept: Kept::One, big: false });
    let part = &content(3, 20 * 512 + 77)[5 * 512..5 * 512 + 100];
    let at = image.data.windows(100).position(|w| w == part).unwrap();
    let mut data = image.data.clone();
    data[at + 512] ^= 0x13;
    data[at + 512 + 2] ^= 0x31;
    let f = fs::open(Patched::new(data)).unwrap();
    let all = walk(&*f, Walk::default());
    assert!(f.read_file(find(&all, "/plain.bin"), 0, &mut [0; 10]).is_err());
}

/// YAFFS has no magic number, so other content must not look like it.
#[test]
fn other_bytes_are_not_yaffs() {
    let no = |data: Vec<u8>| assert!(!fs::yaffs2::looks_like(&*Patched::new(data)));
    for len in [0, 1, 528, 2112, 2112 * 64] {
        for byte in [0, 1, 0xff] {
            no(vec![byte; len]);
        }
        no(content(len as u64, len));
    }
    no(ntfs::build().data);
    // the pages without the spare areas
    no(build(USUAL).data.chunks(2112).flat_map(|p| p[..2048].to_vec()).collect());
    // a size that is not whole pages, and one header alone
    let mut data = build(USUAL).data;
    data.pop();
    no(data);
    let mut f = Flash::new(USUAL);
    f.item(1, 3, 1, "", 0o040_755, 0);
    no(f.image(Vec::new(), Vec::new()).data);
}

#[test]
fn hostile_yaffs2() {
    let image = build(USUAL);
    hostile_with(&image, 0x5941, 1200, read_everything, sums);
    hostile(&image, 0x5942, 400, read_everything);
    hostile(&build(Shape { page: 512, spare: 16, kept: Kept::One, big: false }), 0x5943, 400, read_everything);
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
    hostile_with(&build(USUAL), 0x3985, 300, one, sums);
    assert!(OPENED.load(Ordering::Relaxed) > 100, "{OPENED:?}");
}
