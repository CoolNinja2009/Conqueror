//! The reader of JFFS2 on dumps that the builder writes from the format description. No dump of a real tool was available.
mod common;
#[path = "common/jffs2.rs"]
mod jffs2;

use common::*;
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};
use jffs2::*;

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
fn both_byte_orders_and_any_erase_size() {
    for (big, erase) in [(false, 64 << 10), (true, 64 << 10), (false, 128 << 10), (true, 8 << 10), (false, 0x2100)] {
        let (f, all) = compare(&build(big, erase));
        assert_eq!(f.kind(), Kind::Jffs2);
        assert_eq!(f.note(), None);
        assert!(find(&all, "/link").link && find(&all, "/pipe").other);
        assert!(find(&all, "/zlib.bin").compressed && !find(&all, "/plain.bin").compressed);
        assert_eq!(find(&all, "/small.txt").modified, Some(i64::from(TIME)));
        assert_eq!(find(&all, "/small.txt").attributes, 0o100_644);
        // a read in the middle of a compressed node, over its end
        let e = find(&all, "/zlib.bin");
        let (whole, mut part) = (read_all(&*f, e), [0; 5000]);
        assert_eq!(f.read_file(e, 8100, &mut part).unwrap(), 5000);
        assert_eq!(part, whole[8100..13100]);
        assert_eq!(f.read_file(e, e.size, &mut part).unwrap(), 0);
    }
}

#[test]
fn hard_links_and_empty_first_blocks() {
    let mut f = Flash::new(false, 64 << 10);
    f.name(1, 5, 8, b"one");
    f.name(1, 5, 8, b"two");
    f.file(5, b"same", 0);
    let mut image = f.image(vec![("/one".into(), b"same".to_vec())], Vec::new());
    let mut data = vec![0xff; 192 << 10];
    data.append(&mut image.data);
    image.data = data;
    let (f, _) = compare(&image);
    let mut names = Vec::new();
    f.walk_names(&mut |_, _| Ok(()), &mut |e| {
        names.push(e.path);
        Ok(())
    })
    .unwrap();
    assert_eq!(names, ["/one", "/two"]);
}

/// A damaged part never gives other content without an error or a note.
#[test]
fn damage_is_not_silent() {
    let mut f = Flash::new(false, 64 << 10);
    f.name(1, 5, 8, b"file");
    f.file(5, &content(1, 2 * PAGE), 0);
    let at = f.inode(5, 0o100_644, 3 * PAGE, 2 * PAGE, PAGE, 0, &content(2, PAGE));
    f.inode(5, 0o100_644, 4 * PAGE, 3 * PAGE, PAGE, 0, &content(3, PAGE));
    f.name(1, 6, 8, b"rubin");
    f.inode(6, 0o100_644, 100, 0, 100, RUBIN, &content(4, 60));
    f.name(1, 7, 8, b"good");
    f.file(7, b"good", 0);
    let image = f.image(Vec::new(), Vec::new());
    // the content of a node, and the header of a node
    for place in [at + 100, at + 5] {
        let mut data = image.data.clone();
        data[place] ^= 1;
        let f = fs::open(Patched::new(data)).unwrap();
        let all = walk(&*f, Walk::default());
        assert!(f.note().is_some());
        assert!(find(&all, "/file").broken);
        assert!(f.read_file(find(&all, "/file"), 0, &mut [0; 10]).is_err());
        assert_eq!(read_all(&*f, find(&all, "/good")), b"good");
        assert_eq!(f.read_file(find(&all, "/rubin"), 0, &mut [0; 10]).unwrap_err().code, "unsupported");
    }
}

#[test]
fn other_bytes_are_not_jffs2() {
    assert!(fs::open(Patched::new(vec![0xff; 1 << 20])).is_err());
    assert!(fs::open(Patched::new(content(9, 1 << 20))).is_err());
    let mut data = build(false, 64 << 10).data;
    data[8] ^= 1;
    assert!(!fs::jffs2::looks_like(&*Patched::new(data)));
    for len in [0, 1, 11, 12, 100] {
        assert!(!fs::jffs2::looks_like(&*Patched::new(vec![0x85; len])));
    }
}

#[test]
fn hostile_jffs2() {
    for big in [false, true] {
        let image = build(big, 64 << 10);
        hostile_with(&image, 0x1985 + u64::from(big), 1200, read_everything, sums);
        hostile(&image, 0x2985 + u64::from(big), 300, read_everything);
    }
}

#[test]
fn hostile_variants_reach_the_reader() {
    use std::sync::atomic::{AtomicU32, Ordering};
    static FILES: AtomicU32 = AtomicU32::new(0);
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
        let Ok(f) = fs::open(dev) else { return };
        if f.note().is_none() && count(&*f) > 100 && f.note().is_none() {
            FILES.fetch_add(1, Ordering::Relaxed);
        }
    }
    hostile_with(&build(false, 64 << 10), 0x3985, 300, one, sums);
    assert!(FILES.load(Ordering::Relaxed) > 30, "{FILES:?}");
}
