//! The reader of UFS on volumes that a builder writes from the format description, and on the image of a real FreeBSD.
mod common;
#[path = "common/ufs.rs"]
mod ufs;

use std::io;
use std::sync::Arc;

use common::*;
use conqueror_disk::dev::Dev;
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};
use ufs::{Built, Options, FREEBSD, MAGIC1, MAGIC2};

/// 4.4BSD on a PC.
const BSD: Options = Options { magic: MAGIC1, big: false, bs: 8192, fs: 1024, place: 8192, old: false, sun: None, folder: 512, clean: 1 };
const SPARC: Options = Options { big: true, old: true, sun: Some(1), ..BSD };
const SUN_PC: Options = Options { big: false, ..SPARC };
const APPLE: Options = Options { big: true, folder: 1024, ..BSD };

fn open(data: &[u8]) -> Result<Box<dyn FileSystem>, conqueror_disk::job::Fail> {
    fs::open(Patched::new(data.to_vec()))
}

fn compare(b: &Built, kind: Kind) -> (Box<dyn FileSystem>, Vec<Entry>) {
    let f = open(&b.image.data).unwrap_or_else(|e| panic!("{}", e.text));
    let all = walk(&*f, Walk::default());
    let mut paths: Vec<&str> = all.iter().filter(|e| !e.folder).map(|e| e.path.as_str()).collect();
    paths.sort_unstable();
    let mut want: Vec<&str> = b.image.files.iter().map(|w| w.0.as_str()).chain(["/huge.bin"]).collect();
    want.sort_unstable();
    assert_eq!(paths, want);
    for (path, data) in &b.image.files {
        let e = find(&all, path);
        assert!(!e.broken && e.size == data.len() as u64, "{path}");
        assert!(read_all(&*f, e) == *data, "content of {path}");
    }
    for folder in &b.image.folders {
        assert!(find(&all, folder).folder);
    }
    let e = find(&all, "/huge.bin");
    assert!(!e.broken && e.size == b.huge && e.pieces() == b.pieces.len() as u64);
    for (at, data) in &b.pieces {
        // some zeros of the hole before the piece, then the piece
        let mut buf = vec![1; data.len() + 50];
        let before = if b.pieces.iter().any(|p| p.0 + p.1.len() as u64 == *at) { 0 } else { 50 };
        let n = f.read_file(e, at - before, &mut buf).unwrap();
        assert!(n >= data.len(), "{at}: {n}");
        assert!(buf[..before as usize].iter().all(|b| *b == 0) && buf[before as usize..][..data.len()] == data[..], "piece at {at}");
    }
    assert_eq!(f.read_file(e, b.huge, &mut [0; 9]).unwrap(), 0);
    let mut names = Vec::new();
    f.walk_names(&mut |_, _| Ok(()), &mut |e| {
        names.push(e.path);
        Ok(())
    })
    .unwrap();
    assert!(names.iter().filter(|n| n.starts_with("/many/")).count() > 400);
    assert!(names.iter().any(|n| n == "/Folder/second name"));
    assert!(f.kind() == kind && kind.list_only() && !f.clean());
    let e = find(&all, "/small.txt");
    assert_eq!((e.accessed, e.modified, e.attributes), (Some(1_600_000_000), Some(1_700_000_000), 0o100_644));
    assert_eq!(e.created, (kind == Kind::Ufs2).then_some(1_500_000_000));
    assert!(find(&all, "/link").link && find(&all, "/pipe").other);
    // the name "lost" points to a free inode
    assert!(f.note().unwrap().contains("damaged"), "{:?}", f.note());
    (f, all)
}

fn find<'a>(all: &'a [Entry], path: &str) -> &'a Entry {
    all.iter().find(|e| e.path == path).unwrap_or_else(|| panic!("{path}"))
}

#[test]
fn ufs1() {
    let geometry = [(8192, 1024), (4096, 512), (4096, 4096), (16384, 2048)];
    for (bs, fs) in geometry {
        for o in [BSD, SPARC, SUN_PC, APPLE, Options { old: true, ..BSD }, Options { big: true, ..BSD }, Options { old: true, folder: 1024, ..APPLE }] {
            compare(&ufs::build(Options { bs, fs, ..o }), Kind::Ufs1);
        }
    }
}

#[test]
fn ufs2() {
    for (bs, fs) in [(32768, 4096), (16384, 2048), (4096, 512), (65536, 8192)] {
        for big in [false, true] {
            let (f, _) = compare(&ufs::build(Options { bs, fs, big, ..FREEBSD }), Kind::Ufs2);
            assert_eq!(f.label(), "bsd data");
        }
    }
    for place in [0, 8192, 262_144] {
        compare(&ufs::build(Options { place, ..FREEBSD }), Kind::Ufs2);
    }
    compare(&ufs::build(Options { magic: 0x1901_2038, ..FREEBSD }), Kind::Ufs2);
}

#[test]
fn notes() {
    let note = |o: Options| open(&ufs::build(o).image.data).unwrap().note();
    assert_eq!(note(FREEBSD), None);
    assert_eq!(note(SPARC), None);
    assert_eq!(note(Options { sun: Some(2), ..SUN_PC }), None);
    assert!(note(Options { clean: 0, ..FREEBSD }).unwrap().contains("newest changes"));
    assert!(note(Options { sun: Some(0), ..SPARC }).unwrap().contains("newest changes"));
    assert!(note(Options { sun: Some(0xfd), ..SPARC }).unwrap().contains("log"));
    // Solaris wrote the whole log to its place
    let mut data = ufs::build(Options { sun: Some(0xfd), ..SPARC }).image.data;
    data[8192 + 7] = 1;
    assert_eq!(open(&data).unwrap().note(), None);
}

#[test]
fn refuses_what_it_cannot_read() {
    for (magic, what) in [(0x1996_0408u32, "setup"), (0xde_cade, "Solaris"), (0x09_5014, "HP-UX"), (0x0523_1994, "HP-UX")] {
        let mut data = ufs::build(SPARC).image.data;
        put(&mut data, 8192 + 1372, &magic.to_be_bytes());
        let e = open(&data).err().unwrap();
        assert!(e.code == "unsupported" && e.text.contains(what), "{}", e.text);
    }
    let mut data = ufs::build(BSD).image.data;
    data.truncate(data.len() - 1024);
    assert!(open(&data).err().unwrap().text.contains("larger"));
}

/// A flag of the inode has another meaning in Solaris.
#[test]
fn strange_files_give_an_error() {
    for (o, flags, what) in [(SPARC, 4u32, Some("compressed")), (APPLE, 4, None), (APPLE, 0x20_0000, Some("snapshot")), (SPARC, 0x20_0000, None)] {
        let mut b = ufs::build(o);
        put(&mut b.image.data, b.small + 100, &flags.to_be_bytes());
        let f = open(&b.image.data).unwrap();
        let all = walk(&*f, Walk::default());
        let r = f.read_file(find(&all, "/small.txt"), 0, &mut [0; 10]);
        match what {
            Some(w) => assert!(r.err().unwrap().text.contains(w)),
            None => assert_eq!(r.unwrap(), 10),
        }
    }
}

/// Solaris: a negative block number of a file with reserved space reads as zeros. In another file it is damage.
#[test]
fn reserved_blocks_of_solaris() {
    let mut b = ufs::build(SPARC);
    let at = b.small + 40;
    let p = i32::from_be_bytes(b.image.data[at..at + 4].try_into().unwrap());
    put(&mut b.image.data, at, &(-p).to_be_bytes());
    let read = |data: &[u8]| {
        let f = open(data).unwrap();
        let all = walk(&*f, Walk::default());
        let mut buf = [1; 700];
        f.read_file(find(&all, "/small.txt"), 0, &mut buf).map(|_| buf)
    };
    assert!(read(&b.image.data).is_err());
    put(&mut b.image.data, b.small + 100, &2u32.to_be_bytes());
    assert!(read(&b.image.data).unwrap() == [0; 700]);
}

/// A new UFS2 leaves the superblock of an old UFS1, and an old UFS2 without its first folder does not hide a UFS1.
#[test]
fn two_superblocks() {
    let old = ufs::build(BSD).image.data;
    let mut b = ufs::build(FREEBSD);
    b.image.data[8192..8192 + 1376].copy_from_slice(&old[8192..8192 + 1376]);
    compare(&b, Kind::Ufs2);
    let mut one = ufs::build(BSD);
    let two = ufs::build(FREEBSD).image.data;
    // the place is in the inodes that are free
    let from = 65536;
    if one.image.data[from..from + 1376].iter().all(|b| *b == 0) {
        one.image.data[from..from + 1376].copy_from_slice(&two[from..from + 1376]);
        compare(&one, Kind::Ufs1);
    } else {
        panic!("the builder uses the place of the UFS2 superblock");
    }
}

#[test]
fn small_devices() {
    for size in [0, 100, 512, 8192, 9000, 16383, 65536, 70000] {
        for o in [BSD, FREEBSD] {
            let data = ufs::build(o).image.data[..size].to_vec();
            assert!(open(&data).is_err());
        }
    }
}

#[test]
fn hostile_ufs() {
    for (n, o) in [Options { bs: 4096, fs: 512, ..FREEBSD }, SPARC, Options { old: true, bs: 4096, fs: 512, ..BSD }, Options { bs: 4096, fs: 512, big: true, ..FREEBSD }].into_iter().enumerate() {
        hostile(&ufs::build(o).image, 0x3333 + n as u64, 2000, read_everything);
    }
}

#[test]
fn hostile_variants_open() {
    use std::sync::atomic::{AtomicU32, Ordering::Relaxed};
    static OPENED: AtomicU32 = AtomicU32::new(0);
    fn one(dev: Arc<Patched>) {
        OPENED.fetch_add(u32::from(fs::open(dev).is_ok()), Relaxed);
    }
    hostile(&ufs::build(FREEBSD).image, 0x4444, 1000, one);
    assert!(OPENED.load(Relaxed) > 400, "{}", OPENED.load(Relaxed));
}

/// The start of a real volume, then zeros to the size of that volume.
struct Longer(Vec<u8>, u64);
impl Dev for Longer {
    fn size(&self) -> u64 {
        self.1
    }
    fn sector(&self) -> u32 {
        512
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        buf.fill(0);
        let from = (offset as usize).min(self.0.len());
        let part = &self.0[from..(from + buf.len()).min(self.0.len())];
        buf[..part.len()].copy_from_slice(part);
        Ok(())
    }
}

/// The image of util-linux has only the first MB of a volume of 2.3 GB. Its first folder is behind that MB, so no name can come.
#[test]
fn the_start_of_a_real_volume() {
    let Some(folder) = std::env::var_os("CONQUEROR_FS_IMAGES") else {
        println!("CONQUEROR_FS_IMAGES is not set: no image to read.");
        return;
    };
    let data = std::fs::read(std::path::Path::new(&folder).join("ufs.img")).unwrap();
    assert!(fs::ufs::looks_like(&*Patched::new(data.clone())));
    let f = fs::open(Arc::new(Longer(data, 1_224_940 * 2048))).unwrap_or_else(|e| panic!("{}", e.text));
    assert_eq!((f.kind(), f.layout().clusters, f.layout().cluster_size), (Kind::Ufs2, 1_224_940, 2048));
    assert!(walk(&*f, Walk::default()).is_empty() && f.note().unwrap().contains("not in the list"));
}

#[test]
fn magic_is_not_enough() {
    let mut data = vec![0; 1 << 20];
    put(&mut data, 65536 + 1372, &MAGIC2.to_le_bytes());
    put(&mut data, 8192 + 1372, &MAGIC1.to_be_bytes());
    assert!(!fs::ufs::looks_like(&*Patched::new(data)));
}
