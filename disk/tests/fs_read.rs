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

#[test]
fn a_fat12_with_a_full_fat() {
    // 1022 clusters fill the 3 sectors of each FAT to the last byte
    let mut d = fat::build(12).data;
    d.resize(d.len() + 22 * 1024, 0);
    let total = (d.len() / 512) as u16;
    p16(&mut d, 19, total);
    let f = conqueror_disk::fs::open(Patched::new(d)).unwrap();
    assert_eq!((f.kind(), f.layout().clusters), (Kind::Fat12, 1022));
}

#[test]
fn a_bad_sector_in_the_first_fat() {
    use conqueror_disk::dev::Faulty;
    for (bits, at) in [(16, 4 * 512), (32, 33 * 512)] {
        let image = fat::build(bits);
        let good = walk(&*check(&image), Walk::default());
        let dev = std::sync::Arc::new(Faulty { dev: Patched::new(image.data), bad: vec![(at, 512)], slow: vec![] });
        let list = walk(&*conqueror_disk::fs::open(dev).unwrap(), Walk::default());
        assert!(list.iter().map(|e| (&e.path, &e.extents)).eq(good.iter().map(|e| (&e.path, &e.extents))));
    }
}

#[test]
fn a_bad_sector_in_the_start_code() {
    use conqueror_disk::dev::Faulty;
    for (data, kind) in [(ntfs::build().data, Kind::Ntfs), (exfat::build().data, Kind::Exfat)] {
        let dev = std::sync::Arc::new(Faulty { dev: Patched::new(data), bad: vec![(1024, 512)], slow: vec![] });
        let f = conqueror_disk::fs::open(dev).unwrap();
        assert!(f.kind() == kind && walk(&*f, Walk::default()).len() > 5);
    }
}

#[test]
fn a_fat_label_of_windows() {
    let mut d = fat::build(32).data;
    put(&mut d, 71, b"NO NAME    ");
    assert_eq!(conqueror_disk::fs::open(Patched::new(d)).unwrap().label(), "CONQUEROR");
}

#[test]
fn exfat_with_an_entry_of_a_vendor() {
    // the three entries of "empty9" become benign entries of "empty8"
    let mut d = exfat::build().data;
    let name = utf16("empty8");
    let at = d.windows(name.len()).position(|w| w == name).unwrap() - 2 - 64;
    d[at + 1] = 5;
    for i in 3..6 {
        d[at + i * 32] = 0xE0;
    }
    let list = walk(&*conqueror_disk::fs::open(Patched::new(d)).unwrap(), Walk::default());
    assert!(list.iter().any(|e| e.path == "/empty8") && !list.iter().any(|e| e.path == "/empty9"));
}

#[test]
fn ntfs_with_a_colon_in_a_name() {
    let mut image = ntfs::build();
    let name = utf16("streams.txt");
    let at = image.data.windows(name.len()).position(|w| w == name).unwrap();
    put(&mut image.data, at, &utf16("streams:txt"));
    for f in &mut image.files {
        f.0 = f.0.replace("streams.txt", "streams:txt");
    }
    check(&image);
}

#[test]
fn ext4_times_after_2038() {
    let mut d = ext::build().data;
    // inode 14, "/tree.bin": one more in the high bits of the seconds of its change
    let at = 5 * 1024 + 13 * 256;
    p32(&mut d, at + 136, 1);
    let list = walk(&*conqueror_disk::fs::open(Patched::new(d)).unwrap(), Walk::default());
    let e = list.iter().find(|e| e.path == "/tree.bin").unwrap();
    assert_eq!((e.modified, e.accessed), (Some(1_700_000_000 + (1 << 32)), Some(1_700_000_000)));
}
