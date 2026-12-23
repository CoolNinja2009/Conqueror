//! The readers on images that the builders write, and on damaged images.
mod common;
use common::*;
use conqueror_disk::fs::{Kind, Walk};

#[test]
fn ntfs() {
    let image = ntfs::build();
    let f = check(&image);
    assert_eq!(f.kind(), Kind::Ntfs);
    let all = walk(&*f, Walk { deleted: false, system: true });
    let find = |p: &str| all.iter().find(|e| e.path == p).unwrap_or_else(|| panic!("{p}"));
    assert_eq!(find("/fragmented file.bin").pieces(), 3);
    assert_eq!(find("/with list.bin").pieces(), 3);
    assert_eq!(find("/Docs/sparse.img").pieces(), 2);
    assert!(find("/Docs/sparse.img").extents.iter().any(|x| x.offset.is_none()));
    assert!(find("/compressed.dat").compressed);
    assert!(find("/$MFT").system && find("/$Bitmap").system && find("/$Extend").system);
    assert_eq!(find("/$MFT").pieces(), 2);
    assert_eq!(find("/compressed.dat").modified, Some(1_700_000_000));
}

#[test]
fn fat() {
    for (bits, kind) in [(12, Kind::Fat12), (16, Kind::Fat16), (32, Kind::Fat32)] {
        let image = fat::build(bits);
        let f = check(&image);
        assert_eq!(f.kind(), kind);
        let all = walk(&*f, Walk::default());
        let frag = all.iter().find(|e| e.path == "/Fragmented.bin").unwrap();
        assert_eq!(frag.pieces(), 3);
        // 2023-11-14 22:13:20
        assert_eq!(frag.modified, Some(1_700_000_000 - 1_700_000_000 % 86_400 + 22 * 3600 + 13 * 60 + 20));
    }
}

#[test]
fn exfat() {
    let image = exfat::build();
    let f = check(&image);
    assert_eq!(f.kind(), Kind::Exfat);
    let all = walk(&*f, Walk { deleted: false, system: true });
    assert_eq!(all.iter().find(|e| e.path == "/Fragmented.bin").unwrap().pieces(), 4);
    assert!(all.iter().any(|e| e.path == "/$Bitmap" && e.system));
}

#[test]
fn ext4() {
    let image = ext::build();
    let f = check(&image);
    assert_eq!(f.kind(), Kind::Ext4);
    assert_eq!(f.layout().cluster_size, 1024);
    let all = walk(&*f, Walk { deleted: false, system: true });
    let find = |p: &str| all.iter().find(|e| e.path == p).unwrap_or_else(|| panic!("{p}"));
    assert_eq!(find("/tree.bin").pieces(), 4);
    assert_eq!(find("/$Journal").size, 20 * 1024);
    assert!(find("/$InodeTables").system);
    // group 2 has no bitmap: only its own metadata is used
    let in_group: u64 = used(&*f).iter().map(|r| (r.0 + r.1).min(1536).saturating_sub(r.0.max(1024))).sum();
    assert_eq!(in_group, 2 + 8);
}

#[test]
fn hostile_ntfs() {
    hostile(&ntfs::build(), 0x1111, 2000, read_everything);
}
#[test]
fn hostile_fat() {
    for bits in [12, 16, 32] {
        hostile(&fat::build(bits), 0x2222 + u64::from(bits), 700, read_everything);
    }
}
#[test]
fn hostile_exfat() {
    hostile(&exfat::build(), 0x3333, 2000, read_everything);
}
#[test]
fn hostile_ext4() {
    hostile(&ext::build(), 0x4444, 2000, read_everything);
}

/// The damaged variants must reach the readers: a change that only makes `open` fail tests nothing.
#[test]
fn hostile_variants_reach_the_readers() {
    use std::sync::atomic::{AtomicU32, Ordering};
    static OPENED: AtomicU32 = AtomicU32::new(0);
    fn one(dev: std::sync::Arc<Patched>) {
        if conqueror_disk::fs::open(dev).is_ok() {
            OPENED.fetch_add(1, Ordering::Relaxed);
        }
    }
    hostile(&ntfs::build(), 0x1111, 2000, one);
    assert!(OPENED.load(Ordering::Relaxed) > 1000, "{OPENED:?}");
}
