//! The reader of HPFS on images that the builder writes from the format description, and on damaged images.
mod common;
#[path = "common/hpfs.rs"]
mod hpfs;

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
fn hpfs_volume() {
    let image = hpfs::build(false);
    let (f, all) = compare(&image);
    assert_eq!(f.kind(), Kind::Hpfs);
    assert_eq!(f.label(), "WARP 4");
    assert_eq!(f.note(), None);
    assert_eq!(all.iter().filter(|e| e.path.starts_with("/Folder/many")).count(), 400);
    // 8 pieces, and one bad sector in the second half of a piece
    assert_eq!(find(&all, "/pieces.bin").pieces(), 9);
    assert_eq!(find(&all, "/many pieces.bin").pieces(), 131);
    assert_eq!(find(&all, "/deep tree.bin").pieces(), 180);
    assert!(find(&all, "/link").link && find(&all, "/pipe").other);
    let e = find(&all, "/half");
    assert_eq!((e.size, e.valid, e.attributes), (2000, 700, 0x21));
    assert_eq!((e.modified, e.accessed, e.created), (Some(1_700_000_000), Some(1_700_000_001), Some(1_699_999_999)));
    // a second walk with the same reader gives the same
    assert_eq!(walk(&*f, Walk::default()).len(), all.len());
    let again = fs::open(Patched::new(image.data.clone())).unwrap();
    for e in all.iter().filter(|e| !e.folder) {
        assert!(read_all(&*again, e) == image.files.iter().find(|x| x.0 == e.path).unwrap().1);
    }
}

#[test]
fn notes_and_damage() {
    let image = hpfs::build(true);
    let (f, _) = compare(&image);
    assert!(f.note().unwrap().contains("code page"));
    let mut data = image.data.clone();
    data[17 * 512 + 8] |= 1;
    assert!(fs::open(Patched::new(data)).unwrap().note().unwrap().contains("close"));
    let mut data = image.data.clone();
    data[16 * 512 + 9] = 9;
    assert_eq!(fs::open(Patched::new(data)).err().unwrap().code, "unsupported");
    // the first extent of a file starts at the wrong sector of the file
    let all = walk(&*f, Walk::default());
    let e = find(&all, "/blocks.bin");
    let mut data = image.data.clone();
    data[e.id as usize * 512 + 64] = 1;
    let g = fs::open(Patched::new(data)).unwrap();
    let all = walk(&*g, Walk::default());
    let e = find(&all, "/blocks.bin");
    assert!(e.broken && g.read_file(e, 0, &mut [0; 10]).is_err());
    // both signatures are necessary, and a small device has none
    for at in [16 * 512, 16 * 512 + 4, 17 * 512, 17 * 512 + 4] {
        let mut data = image.data.clone();
        data[at] ^= 1;
        assert!(!fs::hpfs::looks_like(&MemDev(data, 512)));
    }
    for len in [0, 512, 8192, 8704, 9000] {
        assert!(!fs::hpfs::looks_like(&MemDev(image.data[..len].to_vec(), 512)));
    }
    let e = fs::open(Patched::new(image.data[..1 << 20].to_vec())).err().unwrap();
    assert_eq!(e.code, "damaged");
}

#[test]
fn hostile_hpfs() {
    hostile(&hpfs::build(false), 0x5151, 2000, read_everything);
}
