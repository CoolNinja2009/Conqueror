//! The reader of JFS on volumes that a builder writes from the format description.
mod common;
#[path = "common/jfs.rs"]
mod jfs;

use common::*;
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};
use jfs::Options;

const LINUX: Options = Options { bs: 4096, os2: false, state: 0 };

fn names(f: &dyn FileSystem) -> Vec<String> {
    let mut out = Vec::new();
    f.walk_names(&mut |_, _| Ok(()), &mut |e| {
        out.push(e.path);
        Ok(())
    })
    .unwrap();
    out
}

fn compare(image: &Image) -> (Box<dyn FileSystem>, Vec<Entry>) {
    let f = fs::open(Patched::new(image.data.clone())).unwrap_or_else(|e| panic!("{}", e.text));
    let all = walk(&*f, Walk::default());
    let mut paths: Vec<&str> = all.iter().filter(|e| !e.folder).map(|e| e.path.as_str()).collect();
    paths.sort_unstable();
    let mut want: Vec<&str> = image.files.iter().map(|w| w.0.as_str()).collect();
    want.sort_unstable();
    assert_eq!(paths, want);
    for (path, data) in &image.files {
        let e = all.iter().find(|e| &e.path == path).unwrap();
        assert!(!e.broken && e.size == data.len() as u64, "{path}");
        assert!(read_all(&*f, e) == *data, "content of {path}");
    }
    for folder in &image.folders {
        assert!(all.iter().any(|e| e.folder && &e.path == folder), "{folder}");
    }
    assert!(f.kind() == Kind::Jfs && f.kind().list_only() && !f.clean());
    (f, all)
}

fn find<'a>(all: &'a [Entry], path: &str) -> &'a Entry {
    all.iter().find(|e| e.path == path).unwrap_or_else(|| panic!("{path}"))
}

#[test]
fn linux_and_os2() {
    for bs in [4096, 2048, 1024, 512] {
        for os2 in [false, true] {
            let (f, all) = compare(&jfs::build(Options { bs, os2, state: 0 }));
            assert_eq!(f.label(), if os2 { "os2 data" } else { "linux jfs data" });
            assert_eq!(f.layout().cluster_size, bs as u64);
            let e = find(&all, "/small.txt");
            assert_eq!((e.accessed, e.modified, e.created, e.attributes), (Some(1_600_000_000), Some(1_700_000_000), Some(1_500_000_000), 0o100_644));
            assert!(find(&all, "/link").link && find(&all, "/pipe").other);
            assert_eq!(find(&all, "/frag.bin").pieces(), 4);
            let names = names(&*f);
            assert_eq!(names.iter().filter(|n| n.starts_with("/more/")).count(), 602);
            assert!(names.iter().any(|n| n == "/Folder/second name"));
            // one name points to an inode that is free
            assert!(f.note().unwrap().contains("damaged"));
        }
    }
}

#[test]
fn an_unclean_volume_has_a_note() {
    let f = fs::open(Patched::new(jfs::build(Options { state: 1, ..LINUX }).data)).unwrap();
    assert!(f.note().unwrap().contains("newest changes"));
    assert_eq!(fs::open(Patched::new(jfs::build(LINUX).data)).unwrap().note(), None);
}

#[test]
fn the_second_copies_help() {
    let image = jfs::build(LINUX);
    // the superblock without its signature word is damage here, the first table is lost too
    let mut data = image.data.clone();
    data[0x8000 + 16] = 7;
    data[0xb000..0xf000].fill(0x5a);
    compare(&Image { data, files: image.files.clone(), folders: Vec::new(), meta: Vec::new(), deleted: Vec::new(), cluster: 4096 });
}

#[test]
fn refuses_what_it_cannot_read() {
    let mut data = jfs::build(LINUX).data;
    data[0x8000 + 44] = 1;
    let e = fs::open(Patched::new(data.clone())).err().unwrap();
    assert!(e.code == "unsupported" && e.text.contains("compression"), "{}", e.text);
    data.truncate(3 << 20);
    data[0x8000 + 44] = 0;
    assert!(fs::open(Patched::new(data)).err().unwrap().text.contains("larger"));
}

/// UFS2 and ReiserFS do not remove the superblock of an old JFS.
#[test]
fn another_file_system_over_an_old_jfs_wins() {
    for (at, magic) in [(0x1_0000 + 52, &b"ReIsEr2Fs"[..]), (0x1_0000 + 1372, &0x1954_0119u32.to_le_bytes())] {
        let mut data = jfs::build(LINUX).data;
        put(&mut data, at, magic);
        assert!(!fs::jfs::looks_like(&*Patched::new(data)));
    }
    for size in [0, 511, 512, 32768, 0x8010, 0x10000] {
        assert!(!fs::jfs::looks_like(&*Patched::new(jfs::build(LINUX).data[..size].to_vec())));
    }
}

#[test]
fn a_compressed_extent_is_no_content() {
    let mut data = jfs::build(LINUX).data;
    // the flag of the first extent of /small.txt
    let at = (0..data.len() - 512).step_by(512).find(|at| u32::from_le_bytes(data[at + 8..at + 12].try_into().unwrap()) == 4 && data[at + 4] == 16 && data[at + 40] == 1).unwrap();
    data[at + 224 + 32] = 4;
    let f = fs::open(Patched::new(data)).unwrap();
    let all = walk(&*f, Walk::default());
    assert!(find(&all, "/small.txt").broken && f.read_file(find(&all, "/small.txt"), 0, &mut [0; 10]).is_err());
}

#[test]
fn hostile_jfs() {
    for (n, o) in [LINUX, Options { bs: 512, os2: true, state: 2 }].into_iter().enumerate() {
        hostile(&jfs::build(o), 0x1111 + n as u64, 2000, read_everything);
    }
}

/// The damaged variants must reach the parsers: a change that only makes `open` fail tests nothing.
#[test]
fn hostile_variants_open() {
    use std::sync::atomic::{AtomicU32, Ordering::Relaxed};
    static OPENED: AtomicU32 = AtomicU32::new(0);
    fn one(dev: std::sync::Arc<Patched>) {
        OPENED.fetch_add(u32::from(fs::open(dev).is_ok()), Relaxed);
    }
    hostile(&jfs::build(LINUX), 0x2222, 1000, one);
    assert!(OPENED.load(Relaxed) > 400, "{}", OPENED.load(Relaxed));
}
