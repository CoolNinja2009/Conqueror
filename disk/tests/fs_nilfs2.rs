//! The reader of NILFS2 on volumes that the builder writes, and on damaged volumes.
mod common;
#[path = "common/nilfs2.rs"]
mod nilfs2;

use common::*;
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};
use nilfs2::{Options, PLAIN, SMALL};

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
        assert_eq!(f.read_file(e, e.size, &mut [0; 9]).unwrap(), 0);
    }
    for folder in &image.folders {
        assert!(all.iter().any(|e| e.folder && &e.path == folder), "folder {folder}");
    }
    assert_eq!(all.iter().filter(|e| e.folder).count(), image.folders.len());
    assert!(f.kind().list_only() && !f.clean() && f.kind() == Kind::Nilfs2);
    assert_eq!(f.label(), "Größe log");
    (f, all)
}

fn find<'a>(all: &'a [Entry], path: &str) -> &'a Entry {
    all.iter().find(|e| e.path == path).unwrap_or_else(|| panic!("{path}"))
}

#[test]
fn volumes() {
    for base in [PLAIN, SMALL] {
        for o in [base, Options { behind: true, ..base }, Options { behind: true, fsync: true, ..base }, Options { snapshot: true, ..base }, Options { second_newer: true, ..base }] {
            let image = nilfs2::build(o);
            assert!(image.files.iter().any(|f| f.1 == b"version 2"));
            let (f, all) = compare(&image);
            match f.note() {
                Some(n) if o.fsync => assert!(n.contains("did not close")),
                Some(n) if o.snapshot => assert!(n.contains("snapshots")),
                n => assert_eq!((n, o.fsync || o.snapshot), (None, false)),
            }
            let small = find(&all, "/small.txt");
            assert!(small.modified == Some(1_700_000_000) && small.accessed == Some(1_700_000_001) && small.attributes == 0o100644);
            assert!(find(&all, "/link").link && find(&all, "/pipe").other && find(&all, "/sparse.bin").extents.len() == 5);
            let mut names = Vec::new();
            f.walk_names(&mut |_, _| Ok(()), &mut |e| {
                names.push(e.path);
                Ok(())
            })
            .unwrap();
            assert!(names.iter().any(|n| n == "/again.txt") && names.iter().any(|n| n == "/small.txt"));
        }
    }
}

#[test]
fn damaged_logs() {
    // a log that is not complete does not count: the state before it stays
    let image = nilfs2::build(Options { behind: true, ..PLAIN });
    let (at, count) = nilfs2::last_log(&image.data, 4096);
    let mut data = image.data.clone();
    data[at + count / 2 * 4096] ^= 1;
    let f = fs::open(Patched::new(data)).unwrap();
    let all = walk(&*f, Walk::default());
    assert_eq!(read_all(&*f, find(&all, "/version.txt")), b"version 1");
    // the newest superblock leads to a wrong log: the other one is older, and the reader follows the logs from there
    let image = nilfs2::build(PLAIN);
    let mut data = image.data.clone();
    data[at + 4096] ^= 1;
    let f = fs::open(Patched::new(data)).unwrap();
    let all = walk(&*f, Walk::default());
    assert_eq!(read_all(&*f, find(&all, "/version.txt")), b"version 1");
    assert!(f.note().unwrap().contains("did not close"));
    // one of the superblocks is enough
    let mut data = image.data.clone();
    data[1024 + 100] ^= 1;
    assert!(fs::open(Patched::new(data)).is_ok());
}

#[test]
fn refuses_what_it_cannot_read() {
    let image = nilfs2::build(PLAIN);
    let second = ((image.data.len() >> 12) - 1) << 12;
    for (at, value, what) in [(0x110, 1, "does not know"), (0, 3, "revision 2")] {
        let mut data = image.data.clone();
        for copy in [1024, second] {
            data[copy + at] = value;
            nilfs2::fix_super(&mut data[copy..copy + 1024]);
        }
        let e = fs::open(Patched::new(data)).err().unwrap();
        assert_eq!(e.code, "unsupported");
        assert!(e.text.contains(what), "{}", e.text);
    }
    // without the first signature, the second superblock can be from an old format
    let mut data = image.data;
    data[1024 + 6] = 0;
    assert_eq!(fs::open(Patched::new(data)).err().unwrap().code, "unsupported");
}

/// Right checksums again for the superblocks, the super root and the last log.
fn sums(dev: &mut Patched) {
    let bs = if dev.base[1024 + 20] == 0 { 1024 } else { 4096 };
    let (at, count) = nilfs2::last_log(&dev.base, bs);
    let second = ((dev.base.len() >> 12) - 1) << 12;
    let mut fix = |at: usize, len: usize, f: fn(&mut [u8])| {
        let range = at as u64..(at + len) as u64;
        if dev.patches.range(range.clone()).next().is_none() {
            return;
        }
        let mut b = dev.base[at..at + len].to_vec();
        for (p, v) in dev.patches.range(range) {
            b[*p as usize - at] = *v;
        }
        f(&mut b);
        // the functions change only the first 20 bytes
        for (n, v) in b[..20].iter().enumerate() {
            dev.patches.insert((at + n) as u64, *v);
        }
    };
    fix(1024, 1024, nilfs2::fix_super);
    fix(second, 1024, nilfs2::fix_super);
    fix(at + (count - 1) * bs, bs, nilfs2::fix_root);
    fix(at, count * bs, nilfs2::fix_log);
}

/// The damaged volumes that the reader opened. Without this count, a test of refused volumes only would look right.
static OPENED: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
fn read_and_count(dev: std::sync::Arc<Patched>) {
    OPENED.fetch_add(u32::from(fs::open(dev.clone()).is_ok()), std::sync::atomic::Ordering::Relaxed);
    read_everything(dev);
}

#[test]
fn damaged_volumes() {
    for (o, seed) in [(PLAIN, 21), (SMALL, 22)] {
        let mut image = nilfs2::build(Options { names: 40, ..o });
        // only the parts of the last checkpoint and the superblocks
        let bs = o.block;
        let (at, count) = nilfs2::last_log(&image.data, bs);
        let end = ((image.data.len() >> 12) - 1) << 12;
        image.meta.retain(|m| m.0 == 1024 || m.0 == end as u64 || (at..at + count * bs).contains(&(m.0 as usize)));
        hostile_with(&image, seed, 2000, read_and_count, sums);
        // the same without right checksums, so the reader goes back to older logs
        hostile(&image, seed + 10, 200, read_everything);
    }
    let opened = OPENED.load(std::sync::atomic::Ordering::Relaxed);
    println!("{opened} of 4000 volumes opened");
    assert!(opened > 1500);
}

#[test]
fn small_devices() {
    let image = nilfs2::build(PLAIN);
    for len in [0, 1, 512, 1024, 1030, 2048, 4096, 8192, 1 << 16, 1 << 20] {
        assert!(fs::open(Patched::new(image.data[..len].to_vec())).is_err());
    }
}

#[test]
fn a_checkpoint_with_the_signature_of_ext() {
    let mut data = nilfs2::build(PLAIN).data;
    data[1024 + 56..1024 + 58].copy_from_slice(&0xEF53u16.to_le_bytes());
    nilfs2::fix_super(&mut data[1024..2048]);
    let dev = Patched::new(data);
    assert_eq!(conqueror_disk::ident::identify(&*dev).unwrap().kind, "nilfs2");
    assert_eq!(fs::open(dev).map(|f| f.kind()).unwrap_or_else(|e| panic!("{}", e.text)), Kind::Nilfs2);
}
