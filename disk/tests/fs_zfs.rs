//! The reader of ZFS on pools that the builder writes, and on damaged ones. No tool of ZFS was available: the builder follows the
//! description of the format.
mod common;
#[path = "common/zfs.rs"]
mod zfs;

use common::*;
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};
use zfs::{build, Options};

fn open(data: Vec<u8>) -> Box<dyn FileSystem> {
    fs::open(Patched::new(data)).unwrap_or_else(|e| panic!("{}", e.text))
}
fn refused(o: Options) -> String {
    let e = fs::open(Patched::new(build(o).image.data)).err().expect("the pool must not open");
    assert_eq!(e.code, "unsupported", "{}", e.text);
    e.text
}

/// Compares each file and folder with what the builder wrote.
fn compare(image: &Image) -> (Box<dyn FileSystem>, Vec<Entry>) {
    let f = open(image.data.clone());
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
    }
    let mut folders: Vec<&str> = all.iter().filter(|e| e.folder).map(|e| e.path.as_str()).collect();
    folders.sort_unstable();
    let mut want: Vec<&str> = image.folders.iter().map(String::as_str).collect();
    want.sort_unstable();
    assert_eq!(folders, want);
    assert!(f.kind() == Kind::Zfs && f.kind().list_only() && !f.clean());
    assert!(f.used(&mut |_, _| Ok(())).is_err());
    assert_eq!(f.label(), "tank");
    (f, all)
}

fn find<'a>(all: &'a [Entry], path: &str) -> &'a Entry {
    all.iter().find(|e| e.path == path).unwrap_or_else(|| panic!("{path}"))
}

#[test]
fn new_and_old_pools_in_both_byte_orders() {
    for (modern, big, shift) in [(true, false, 12), (true, true, 12), (false, false, 9), (false, true, 9), (true, false, 9), (true, false, 13)] {
        let (f, all) = compare(&build(Options { modern, big, shift, ..Default::default() }).image);
        assert_eq!(f.note(), None, "modern {modern}, big {big}, sector {shift}");
        let e = find(&all, "/plain.bin");
        assert_eq!((e.modified, e.accessed, e.created), (Some(zfs::TIME as i64), Some(zfs::TIME as i64 + 1), Some(zfs::TIME as i64 - 9)));
        assert_eq!(e.attributes, 0o100644);
        // each block has its own place, and the map tells where
        assert_eq!(e.pieces(), 5);
        let mut part = [0; 100];
        f.read_file(e, 16384, &mut part).unwrap();
        let at = e.extents[1].offset.unwrap();
        assert_eq!(f.layout().first, 0);
        assert!(at > zfs::FIRST as u64 && e.extents[1].file_offset == 16384);
        assert!(find(&all, "/link").link && find(&all, "/pipe").other);
        assert!(find(&all, "/lzjb.bin").compressed && !e.compressed);
        assert_eq!(find(&all, "/small.txt").resident, modern);
        if modern {
            assert_eq!(find(&all, "/spill.bin").attributes, 0o100600);
        }
        // the second name of a file comes only with `walk_names`
        let mut names = Vec::new();
        f.walk_names(&mut |_, _| Ok(()), &mut |e| {
            names.push(e.path);
            Ok(())
        })
        .unwrap();
        assert_eq!(names.iter().filter(|n| n.starts_with("/Folder/inner/")).count(), 2);
        // a read in the middle of a compressed block, from an entry of an earlier reader
        let e = find(&all, "/gzip.bin");
        let whole = read_all(&*f, e);
        let again = open(build(Options { modern, big, shift, ..Default::default() }).image.data);
        let n = again.read_file(e, 32_700, &mut part).unwrap();
        assert_eq!(part[..n], whole[32_700..32_800]);
        assert_eq!(again.read_file(e, e.size, &mut part).unwrap(), 0);
    }
}

#[test]
fn heads_of_blocks_in_pieces_can_have_one_sector() {
    compare(&build(Options { features: &["com.klarasystems:dynamic_gang_header"], ..Default::default() }).image);
}

#[test]
fn datasets_are_folders() {
    let (f, all) = compare(&build(Options { datasets: true, ..Default::default() }).image);
    assert!(f.note().unwrap().contains("encrypted"));
    assert!(!all.iter().any(|e| e.path.starts_with("/secret") || e.path.starts_with("/volume") || e.path.contains("ORIGIN")));
    assert_eq!(all.iter().filter(|e| e.path == "/home").count(), 1);
}

#[test]
fn a_mirror_and_a_pool_with_a_log_device() {
    for device in ["mirror", "replacing", "file"] {
        compare(&build(Options { device, ..Default::default() }).image);
    }
    compare(&build(Options { more: Some(("disk", "log")), ..Default::default() }).image);
    compare(&build(Options { more: Some(("hole", "")), modern: false, shift: 9, ..Default::default() }).image);
}

#[test]
fn pools_that_conqueror_cannot_read() {
    assert!(refused(Options { device: "raidz", ..Default::default() }).contains("RAID-Z"));
    assert!(refused(Options { device: "draid", ..Default::default() }).contains("RAID-Z"));
    assert!(refused(Options { more: Some(("disk", "")), ..Default::default() }).contains("more than one device"));
    assert!(refused(Options { more: Some(("disk", "")), modern: false, shift: 9, ..Default::default() }).contains("more than one device"));
    assert!(refused(Options { more: Some(("mirror", "special")), ..Default::default() }).contains("special device"));
    assert!(refused(Options { features: &["org.example:new"], ..Default::default() }).contains("a feature that Conqueror does not know"));
    assert!(refused(Options { features: &["com.delphix:device_removal"], ..Default::default() }).contains("removed a device"));
    assert!(refused(Options { encrypted: true, ..Default::default() }).contains("encrypted"));
}

#[test]
fn a_dataset_with_an_unknown_checksum_has_a_note() {
    let (f, _) = compare(&build(Options { other_sum: zfs::SKEIN, ..Default::default() }).image);
    assert!(f.note().unwrap().contains("does not know their format"));
}

#[test]
fn the_log_has_a_note() {
    for (modern, big) in [(true, false), (true, true), (false, false), (false, true)] {
        let (f, _) = compare(&build(Options { modern, big, log: true, ..Default::default() }).image);
        assert!(f.note().is_some_and(|n| n.contains("log of ZFS")), "modern {modern}, big {big}");
    }
}

#[test]
fn damage_is_an_error_and_not_wrong_content() {
    let built = build(Options::default());
    for name in ["plain.bin", "fletcher2.bin", "sha256.bin", "sha512.bin", "blake3.bin"] {
        let mut data = built.image.data.clone();
        data[built.places[name] + 1000] ^= 1;
        let f = open(data);
        let all = walk(&*f, Walk::default());
        let e = find(&all, &format!("/{name}"));
        let mut b = [0; 512];
        assert!(f.read_file(e, 0, &mut b).unwrap_err().text.contains("checksum"), "{name}");
        // the next block is right
        assert_eq!(f.read_file(e, 16384, &mut b).unwrap().min(100), 100, "{name}");
    }
    // one label is enough, and the first one can be the wrong one
    let mut data = built.image.data.clone();
    data[20000] ^= 1;
    data[131072..262144].fill(0);
    assert_eq!(walk(&*open(data), Walk::default()).len(), built.image.files.len() + built.image.folders.len());
    // old labels at the end do not hide another file system
    let mut data = built.image.data.clone();
    data[..512 << 10].fill(0);
    assert!(fs::open(Patched::new(data)).err().unwrap().text.contains("cannot read this file system"));
    for size in [0, 1, 4096, 300 << 10, (4 << 20) + 1] {
        assert!(fs::open(Patched::new(built.image.data[..size].to_vec())).is_err());
    }
}

#[test]
fn hostile_pools() {
    // with checksums: damage ends at the checksum, or a second copy helps
    let small = Options { datasets: true, log: true, many: 60, ..Default::default() };
    hostile_with(&build(small.clone()).image, 7, 500, read_everything, zfs::fix);
    // without checksums: the damage comes to all the code behind them
    let image = build(Options { open: true, ..small.clone() }).image;
    for seed in [1, 2, 3] {
        hostile_with(&image, seed, 500, read_everything, zfs::fix);
    }
    let old = build(Options { open: true, modern: false, ..small }).image;
    hostile_with(&old, 5, 500, read_everything, zfs::fix);
}
