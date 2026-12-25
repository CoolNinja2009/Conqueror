//! The reader of HFS on images that the builder writes from the format description, and on damaged images.
mod common;
#[path = "common/hfs.rs"]
mod hfs;

use common::*;
use conqueror_disk::dev::MemDev;
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};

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
        assert_eq!(f.read_file(e, e.size, &mut [0; 10]).unwrap(), 0);
    }
    for folder in &image.folders {
        assert!(find(&all, folder).folder);
    }
    assert!(f.kind().list_only() && !f.clean());
    assert_eq!(f.used(&mut |_, _| Ok(())).err().unwrap().code, "unsupported");
    (f, all)
}

fn find<'a>(all: &'a [Entry], path: &str) -> &'a Entry {
    all.iter().find(|e| e.path == path).unwrap_or_else(|| panic!("{path}"))
}

#[test]
fn hfs_volume() {
    for bs in [512, 1536, 4096] {
        let image = hfs::build(bs, false);
        let (f, all) = compare(&image);
        assert_eq!(f.kind(), Kind::Hfs);
        assert_eq!(f.label(), "Daten ä");
        assert_eq!(f.note(), None);
        assert_eq!(find(&all, "/pieces.bin").pieces(), 13);
        assert_eq!(find(&all, "/three").pieces(), 3);
        assert!(find(&all, "/alias").link);
        assert_eq!((find(&all, "/small.txt").attributes, find(&all, "/three").attributes), (1, 2));
        assert_eq!(find(&all, "/small.txt").modified, Some(1_700_000_000));
        assert_eq!(find(&all, "/small.txt").created, Some(1_600_000_000));
        // the offsets count from the start of the partition
        for e in all.iter().filter(|e| e.size > 0) {
            let at = e.extents[0].offset.unwrap() as usize;
            let want = &image.files.iter().find(|x| x.0 == e.path).unwrap().1;
            let n = want.len().min(bs);
            assert!(image.data[at..at + n] == want[..n], "{}", e.path);
        }
        let system = walk(&*f, Walk { deleted: false, system: true });
        assert!(find(&system, "/$Catalog").system && find(&system, "/$Catalog").pieces() > 3 && !find(&system, "/$Catalog").broken);
    }
}

#[test]
fn notes_and_damage() {
    let image = hfs::build(512, true);
    let f = fs::open(Patched::new(image.data.clone())).unwrap();
    assert!(f.note().unwrap().contains("resource fork"));
    let mut data = image.data.clone();
    data[1024 + 10] = 0;
    assert!(fs::open(Patched::new(data)).unwrap().note().unwrap().contains("close"));
    // a record with more extents of one file (the number 23) starts at the wrong block
    let mut data = image.data.clone();
    let at = data.windows(6).position(|w| w == [7, 0, 0, 0, 0, 23]).unwrap();
    data[at + 6] = 0x70;
    let f = fs::open(Patched::new(data)).unwrap();
    let list = walk(&*f, Walk::default());
    let e = find(&list, "/pieces.bin");
    assert!(e.broken && f.read_file(e, 0, &mut [0; 10]).is_err());
    assert_eq!(list.iter().filter(|e| e.broken).count(), 1);
    // the extents file is empty now: the catalog that needs it is not complete
    let mut data = image.data.clone();
    data[1024 + 130..1024 + 134].fill(0);
    let f = fs::open(Patched::new(data)).unwrap();
    assert_eq!(f.walk(Walk::default(), &mut |_, _| Ok(()), &mut |_| Ok(())).err().unwrap().code, "damaged");
    assert!(f.note().unwrap().contains("damaged"));
    // a volume that does not fit into its partition
    let e = fs::open(Patched::new(image.data[..1 << 20].to_vec())).err().unwrap();
    assert_eq!(e.code, "damaged");
    for len in [0, 512, 1024, 1100, 1536] {
        let _ = fs::hfs::looks_like(&MemDev(image.data[..len].to_vec(), 512));
    }
    let mut only = vec![0; 4096];
    put(&mut only, 1024, b"BD");
    assert!(!fs::hfs::looks_like(&MemDev(only, 512)));
}

#[test]
fn an_hfs_plus_volume_inside() {
    let (image, start) = hfs::wrapper();
    let (f, all) = compare(&image);
    assert_eq!(f.kind(), Kind::Hfsplus);
    assert_eq!(f.layout().first, start as u64);
    // the same place on the partition as in the image: the callers read the extents themselves
    let mut checked = 0;
    for e in all.iter().filter(|e| e.size > 0 && !e.compressed && !e.link) {
        let want = &image.files.iter().find(|x| x.0 == e.path).unwrap().1;
        for x in &e.extents {
            let (at, from) = (x.offset.unwrap() as usize, x.file_offset as usize);
            let n = (x.length as usize).min(want.len() - from);
            assert!(image.data[at..at + n] == want[from..from + n], "{}", e.path);
            checked += 1;
        }
    }
    assert!(checked > 10 && all.iter().any(|e| e.compressed && !e.extents.is_empty()));
    // a new reader finds the content from the entry alone
    let again = fs::open(Patched::new(image.data.clone())).unwrap();
    for e in all.iter().filter(|e| !e.folder) {
        assert!(read_all(&*again, e) == image.files.iter().find(|x| x.0 == e.path).unwrap().1);
    }
    let e = fs::open(Patched::new(image.data[..1 << 20].to_vec())).err().unwrap();
    assert_eq!(e.code, "damaged");
}

#[test]
fn hostile_hfs() {
    for (i, bs) in [512, 1536, 4096].into_iter().enumerate() {
        hostile(&hfs::build(bs, true), 0x4141 + i as u64, 1500, read_everything);
    }
    hostile(&hfs::wrapper().0, 0x4242, 1500, read_everything);
}
