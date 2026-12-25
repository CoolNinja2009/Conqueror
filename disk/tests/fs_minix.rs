//! The reader of Minix on images that the builder writes from the format description, and on damaged images.
mod common;
#[path = "common/minix.rs"]
mod minix;

use common::*;
use conqueror_disk::dev::{FileDev, MemDev};
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};
use minix::Options;

const BASE: Options = Options { version: 1, big: false, name: 14, block: 1024, log: 0, triple: false };
const ALL: [Options; 9] = [
    BASE,
    Options { name: 30, ..BASE },
    Options { big: true, name: 30, ..BASE },
    Options { version: 2, triple: true, ..BASE },
    Options { version: 2, name: 30, big: true, ..BASE },
    Options { version: 2, name: 30, log: 1, ..BASE },
    Options { version: 3, name: 60, triple: true, ..BASE },
    Options { version: 3, name: 60, block: 4096, ..BASE },
    Options { version: 3, name: 60, block: 2048, big: true, log: 1, ..BASE },
];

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
    let mut folders: Vec<&str> = all.iter().filter(|e| e.folder).map(|e| e.path.as_str()).collect();
    folders.sort_unstable();
    assert_eq!(folders, image.folders);
    assert!(f.kind().list_only() && !f.clean());
    assert_eq!(f.used(&mut |_, _| Ok(())).err().unwrap().code, "unsupported");
    (f, all)
}

fn find<'a>(all: &'a [Entry], path: &str) -> &'a Entry {
    all.iter().find(|e| e.path == path).unwrap_or_else(|| panic!("{path}"))
}

#[test]
fn all_versions() {
    for o in ALL {
        let image = minix::build(o);
        let (f, all) = compare(&image);
        assert_eq!(f.kind(), Kind::Minix);
        assert_eq!(f.note(), None);
        assert_eq!(f.layout().cluster_size, image.cluster);
        assert!(find(&all, "/link").link && find(&all, "/pipe").other);
        assert_eq!(find(&all, "/small.txt").modified, Some(1_700_000_000));
        assert_eq!(find(&all, "/small.txt").attributes, 0o100644);
        assert_eq!(find(&all, "/blocks.bin").pieces(), 7);
        assert!(find(&all, "/sparse.bin").extents.iter().any(|x| x.offset.is_none()));
        let mut names = Vec::new();
        f.walk_names(&mut |_, _| Ok(()), &mut |e| {
            names.push(e.path);
            Ok(())
        })
        .unwrap();
        assert!(names.iter().any(|n| n == "/again") && names.iter().any(|n| n == "/small.txt"));
        // a new reader finds the content from the entry alone
        let again = fs::open(Patched::new(image.data.clone())).unwrap();
        let mut part = [0; 100];
        let e = find(&all, "/double.bin");
        assert_eq!(again.read_file(e, e.size - 60, &mut part).unwrap(), 60);
        assert_eq!(part[..60], image.files.iter().find(|x| x.0 == "/double.bin").unwrap().1[e.size as usize - 60..]);
    }
}

#[test]
fn damage_is_not_silent() {
    let image = minix::build(BASE);
    let table = 4 * 1024;
    // blocks.bin is the inode 4: its second zone is past the end of the volume
    let mut data = image.data.clone();
    p16(&mut data, table + 3 * 32 + 16, 0xfff0);
    let f = fs::open(Patched::new(data)).unwrap();
    let all = walk(&*f, Walk::default());
    let e = find(&all, "/blocks.bin");
    assert!(e.broken && f.read_file(e, 0, &mut [0; 10]).is_err());
    // the state of a mounted volume
    let mut data = image.data.clone();
    data[1024 + 18] = 0;
    assert!(fs::open(Patched::new(data)).unwrap().note().unwrap().contains("closed"));
}

#[test]
fn flags_of_version_3() {
    let good = minix::build(ALL[7]).data;
    let mut data = good.clone();
    // Linux never writes the mark, so a volume without it can be good
    data[1024 + 14] = 0;
    assert_eq!(fs::open(Patched::new(data)).unwrap().note(), None);
    let mut data = good;
    data[1024 + 15] = 1;
    assert_eq!(fs::open(Patched::new(data)).err().unwrap().code, "unsupported");
}

/// The signature is weak: each number that does not agree makes the volume something else.
#[test]
fn a_weak_signature_is_not_enough() {
    let good = minix::build(BASE).data;
    assert!(fs::minix::looks_like(&MemDev(good.clone(), 512)));
    let top = (4096 + 320 * 32) / 1024;
    let root = usize::from(u16::from_le_bytes([good[4096 + 14], good[4096 + 15]])) * 1024;
    assert!(root / 1024 > top);
    for at in [1024, 1024 + 2, 1024 + 4, 1024 + 6, 1024 + 8, 1024 + 10, 4096, 4096 + 14, root, root + 2, root + 32 - 16, root + 18] {
        let mut data = good.clone();
        p16(&mut data, at, if matches!(at, 1024 | 1034) { 0xffff } else { 0 });
        assert!(!fs::minix::looks_like(&MemDev(data, 512)), "{at}");
    }
    let mut only = vec![0; 8192];
    p16(&mut only, 1040, 0x138f);
    for len in [0, 512, 1024, 1050, 1056, 8192] {
        assert!(!fs::minix::looks_like(&MemDev(only[..len].to_vec(), 512)));
        assert!(!fs::minix::looks_like(&MemDev(good[..len].to_vec(), 512)));
    }
}

/// An image of the real mkfs.erofs whose superblock has the signature of Minix by chance.
#[test]
fn erofs_with_the_signature_of_minix() {
    let Some(folder) = std::env::var_os("CONQUEROR_FS_IMAGES") else {
        println!("CONQUEROR_FS_IMAGES is not set: no images to read.");
        return;
    };
    let open = |name: &str| FileDev::open(std::path::Path::new(&folder).join(name).to_str().unwrap(), 512).unwrap();
    assert!(!fs::minix::looks_like(&open("erofs-minix-magic.img")));
    assert!(fs::minix::looks_like(&open("minix-LE.img")) && fs::minix::looks_like(&open("minix-BE.img")));
}

#[test]
fn hostile_minix() {
    for (i, o) in ALL.into_iter().enumerate() {
        // the large hole of the triple indirect zone only makes the copy of the image slow
        hostile(&minix::build(Options { triple: false, ..o }), 0x3131 + i as u64, 500, read_everything);
    }
}
