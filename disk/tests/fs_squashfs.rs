//! The reader of SquashFS on images that the tests make: versions 1 to 3 in both byte orders, version 4 with each compression.
mod common;
use common::*;
#[allow(dead_code)]
#[path = "common/erofs.rs"]
mod erofs;
#[path = "common/squashfs.rs"]
mod squashfs;
use squashfs::Make;

use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};

fn find<'a>(all: &'a [Entry], path: &str) -> &'a Entry {
    all.iter().find(|e| e.path == path).unwrap_or_else(|| panic!("{path}"))
}

fn check(m: Make) -> (Box<dyn FileSystem>, Vec<Entry>) {
    let image = squashfs::build(m);
    let f = fs::open(Patched::new(image.data.clone())).unwrap_or_else(|e| panic!("{m:?}: {}", e.text));
    let all = walk(&*f, Walk::default());
    assert_eq!(f.note(), None, "{m:?}");
    let mut paths: Vec<&str> = all.iter().filter(|e| !e.folder).map(|e| e.path.as_str()).collect();
    paths.sort_unstable();
    let mut want: Vec<&str> = image.files.iter().map(|w| w.0.as_str()).collect();
    want.sort_unstable();
    assert_eq!(paths, want, "{m:?}");
    let mut r = Rng(5);
    for (path, data) in &image.files {
        let e = find(&all, path);
        assert_eq!(e.size, data.len() as u64, "{m:?}: {path}");
        let mut got = vec![0; data.len()];
        let mut at = 0;
        for piece in got.chunks_mut(7001) {
            let n = f.read_file(e, at, piece).unwrap_or_else(|x| panic!("{m:?}: {path} at {at}: {}", x.text));
            assert_eq!(n, piece.len());
            at += n as u64;
        }
        assert!(got == *data, "{m:?}: content of {path}");
        assert_eq!(f.read_file(e, e.size, &mut [0; 9]).unwrap(), 0);
        for _ in 0..if data.len() > 100 { 4 } else { 0 } {
            let at = r.below(e.size + 1) as usize;
            let mut b = vec![0; r.below(50_000) as usize];
            let n = f.read_file(e, at as u64, &mut b).unwrap();
            assert!(n == b.len().min(data.len() - at) && b[..n] == data[at..at + n], "{m:?}: {path} at {at}");
        }
    }
    for folder in &image.folders {
        assert!(find(&all, folder).folder);
    }
    assert!(f.kind() == Kind::Squashfs && f.kind().list_only() && !f.clean());
    assert!(find(&all, "/link").link && find(&all, "/pipe").other);
    let e = find(&all, "/small false false.bin");
    assert_eq!((e.modified, e.attributes, e.resident, e.compressed), (Some(1_700_000_000), 0o100_644, true, true), "{m:?}");
    // the old versions have no time for a link
    assert_eq!(find(&all, "/link").modified, Some(if m.major < 3 { 1_600_000_000 } else { 1_700_000_000 }));
    let mut names = Vec::new();
    f.walk_names(&mut |_, _| Ok(()), &mut |e| {
        names.push(e.path);
        Ok(())
    })
    .unwrap();
    assert_eq!(names.len(), all.len() + 1);
    (f, all)
}

#[test]
fn version_4() {
    for method in 1..=6 {
        for log in [12, 14, 17] {
            check(Make { method, log, ..Default::default() });
        }
        check(Make { method, plain: true, ..Default::default() });
    }
    check(Make { method: 4, filter: true, ..Default::default() });
    check(Make { method: 6, log: 20, ..Default::default() });
}

#[test]
fn old_versions() {
    for big in [false, true] {
        for (major, minor, log) in [(1, 0, 15), (1, 0, 12), (2, 0, 14), (2, 1, 16), (3, 0, 14), (3, 1, 17)] {
            for (checks, plain) in [(false, false), (true, false), (false, true)] {
                check(Make { major, minor, big, log, checks, plain, ..Default::default() });
            }
        }
    }
}

/// The list of the blocks of a large file comes in groups of 1,024. A list of zeros is short on the disk, so its size has a limit.
#[test]
fn large_files() {
    let d: Vec<u8> = (0..4096 * 2500 / 8 + 50).flat_map(|i| (i as u64 / 40).to_le_bytes()).collect();
    let image = squashfs::build_with(Make { log: 12, ..Default::default() }, Some(d.clone()), 1 << 21);
    let f = fs::open(Patched::new(image.data)).unwrap();
    let all = walk(&*f, Walk::default());
    let e = find(&all, "/more.bin");
    for at in [2048 * 4096 - 5000, 1024 * 4096 - 1, 1024 * 4096, 2500 * 4096 - 10, 0] {
        let mut b = vec![0; 20_000];
        let n = f.read_file(e, at as u64, &mut b).unwrap();
        assert!(n == b.len().min(d.len() - at) && b[..n] == d[at..at + n], "at {at}");
    }
    assert!(read_all(&*f, e) == d);
    let e = find(&all, "/holes.bin");
    assert_eq!(e.size, 1 << 33);
    for at in [0, 1 << 32, (1 << 33) - 10] {
        let mut b = vec![1; 10];
        assert_eq!(f.read_file(e, at, &mut b).unwrap(), 10);
        assert_eq!(b, [0; 10]);
    }
}

/// The number of rounds. A smaller one is for a first run, to see the memory.
fn rounds(n: u32) -> u32 {
    std::env::var("CONQUEROR_FS_ROUNDS").ok().and_then(|v| v.parse().ok()).unwrap_or(n)
}

#[test]
fn what_it_refuses() {
    let good = squashfs::build(Make::default()).data;
    let open = |list: &[(u64, u8)]| fs::open(std::sync::Arc::new(Patched { base: good.clone().into(), patches: list.iter().copied().collect(), sector: 512 })).err().unwrap();
    let e = open(&[(28, 5)]);
    assert!(e.code == "unsupported" && e.text.contains("version 5.0"), "{}", e.text);
    assert_eq!(open(&[(30, 1)]).code, "unsupported");
    assert_eq!(open(&[(20, 7)]).code, "unsupported");
    // the size in the superblock is larger than the device
    assert!(open(&[(44, 1)]).text.contains("longer"));
    for n in [0, 4, 96, 119, 4096] {
        assert!(fs::open(Patched::new(good[..n].to_vec())).is_err());
    }
}

#[test]
fn hostile_images() {
    let makes = [
        Make { method: 6, log: 12, plain: true, ..Default::default() },
        Make { method: 1, log: 12, ..Default::default() },
        Make { major: 3, minor: 1, big: true, log: 12, plain: true, ..Default::default() },
        Make { major: 2, minor: 1, log: 12, plain: true, ..Default::default() },
        Make { major: 1, log: 12, plain: true, ..Default::default() },
    ];
    for (n, m) in makes.into_iter().enumerate() {
        hostile(&squashfs::build(m), 31 + n as u64, rounds(500), read_everything);
    }
}

/// Damage in the content of each compression: an error or the right size, and no panic.
#[test]
fn hostile_content() {
    for method in 1..=6 {
        let mut image = squashfs::build(Make { method, log: 12, plain: true, ..Default::default() });
        image.meta = vec![(128, image.data.len() as u64 / 4)];
        hostile(&image, 50 + u64::from(method), rounds(60), read_everything);
    }
}
