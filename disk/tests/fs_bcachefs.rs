//! The reader of bcachefs on images that the builder writes, and on damaged images.
mod common;
#[path = "common/bcachefs.rs"]
mod bcachefs;

use bcachefs::{Options, build, change};
use common::*;
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};

fn compare(image: &Image) -> (Box<dyn FileSystem>, Vec<Entry>) {
    let f = fs::open(Patched::new(image.data.clone())).unwrap_or_else(|e| panic!("{}", e.text));
    let mut all = walk(&*f, Walk::default());
    all.sort_by(|a, b| a.path.cmp(&b.path));
    // a file with two names comes one time, with one of them
    let first = |p: &str| p.replace("/again.txt", "/small.txt");
    let mut paths: Vec<String> = all.iter().filter(|e| !e.folder).map(|e| first(&e.path)).collect();
    paths.sort_unstable();
    let mut want: Vec<&str> = image.files.iter().map(|w| w.0.as_str()).collect();
    want.sort_unstable();
    assert_eq!(paths, want);
    for (path, data) in &image.files {
        let e = all.iter().find(|e| &first(&e.path) == path).unwrap();
        assert!(!e.broken, "{path} is broken");
        assert_eq!(e.size, data.len() as u64, "{path}");
        assert!(read_all(&*f, e) == *data, "content of {path}");
    }
    let mut folders: Vec<&str> = all.iter().filter(|e| e.folder).map(|e| e.path.as_str()).collect();
    folders.sort_unstable();
    assert_eq!(folders, image.folders);
    assert_eq!((f.kind(), f.label().as_str(), f.note()), (Kind::Bcachefs, "cache data", None));
    assert!(f.kind().list_only() && !f.clean() && f.used(&mut |_, _| Ok(())).is_err());
    (f, all)
}

fn find<'a>(all: &'a [Entry], path: &str) -> &'a Entry {
    all.iter().find(|e| e.path == path).unwrap_or_else(|| panic!("{path}"))
}

fn error(image: &Image) -> String {
    match fs::open(Patched::new(image.data.clone())) {
        Ok(_) => panic!("the volume opens"),
        Err(e) => e.text,
    }
}

#[test]
fn files_and_folders() {
    let image = build(Options::default());
    let (f, all) = compare(&image);
    let gzip = find(&all, "/docs/deep/gzip.txt");
    assert!(gzip.compressed && !find(&all, "/docs/deep/stored.txt").compressed);
    assert_eq!((gzip.modified, gzip.created, gzip.accessed), (Some(1_700_000_000), Some(1_699_999_995), Some(1_700_000_000)));
    assert_eq!(gzip.attributes, 0x81a4);
    assert!(find(&all, "/link").link && find(&all, "/pipe").other && find(&all, "/share-c").resident);
    assert_eq!(find(&all, "/long.bin").pieces(), 1);
    assert_eq!(find(&all, "/frag.bin").extents.len(), 4);
    // any order and any place, past the end too
    let mut b = [1; 9];
    assert_eq!(f.read_file(gzip, gzip.size - 4, &mut b).unwrap(), 4);
    assert_eq!(f.read_file(gzip, gzip.size, &mut b).unwrap(), 0);
    assert_eq!(f.read_file(gzip, u64::MAX, &mut b).unwrap(), 0);
    let mut names = Vec::new();
    f.walk_names(&mut |_, _| Ok(()), &mut |e| {
        names.push(e.path);
        Ok(())
    })
    .unwrap();
    for n in ["/again.txt", "/small.txt", "/snap/again.txt", "/snap/small.txt"] {
        assert!(names.iter().any(|x| x == n), "{n}");
    }
}

#[test]
fn versions_and_forms() {
    let o = Options::default();
    for (version, inode) in [(13, 0), (14, 1), (18, 2), (23, 3), (1024, 3), (1057, 3), (1064, 3)] {
        compare(&build(Options { version, inode, ..o }));
    }
    for sum in [0, 1, 2, 5, 6, 7] {
        compare(&build(Options { sum, ..o }));
    }
    compare(&build(Options { packed: false, ..o }));
    compare(&build(Options { block: 512, ..o }));
    compare(&build(Options { node: 1 << 18, ..o }));
    compare(&build(Options { subvolumes: false, version: 13, inode: 1, ..o }));
}

#[test]
fn after_a_crash() {
    let o = Options { crash: true, ..Default::default() };
    for block in [512, 4096] {
        compare(&build(Options { block, ..o }));
    }
    compare(&build(Options { subvolumes: false, sum: 7, packed: false, ..o }));
    // an entry that the state needs is damaged: no old state comes
    let image = build(o);
    // the first entry of a bucket and the ones after it
    let magic = (0x8807_0655_0403_9211u64 ^ 0x2452_35c1_a362_5032).to_le_bytes();
    let mut damaged = 0;
    for at in (3 * 65536..6 * 65536).step_by(4096) {
        let seq = image.data[at + 24];
        if image.data[at + 16..at + 24] == magic && (10..16).contains(&seq) {
            let mut i = build(o);
            // the content, or the mark at the start
            i.data[at + if damaged % 2 == 0 { 60 } else { 16 }] ^= 1;
            // the last entry can be half-written, but here the one after it is so too
            let e = error(&i);
            assert!(e.contains("cannot read the journal"), "{seq}: {e}");
            damaged += 1;
        }
    }
    assert_eq!(damaged, 5);
}

#[test]
fn copies_of_the_superblock() {
    let o = Options::default();
    let mut image = build(o);
    image.data[4096..8192].fill(0);
    compare(&image);
    let mut image = build(o);
    image.data[4096 + 80] ^= 1;
    compare(&image);
    let n = image.data.len() - 65536;
    image.data[n + 80] ^= 1;
    assert!(error(&image).contains("no superblock is complete"));
    // bcache has the same number at the same place
    let mut image = build(Options { version: 13, ..o });
    image.data[3584..4096].fill(0);
    image.data[4096..][16..18].copy_from_slice(&[4, 0]);
    image.data[4096 + 240..][..512].fill(0);
    assert!(!error(&image).contains("bcachefs"));
}

#[test]
fn volumes_that_it_refuses() {
    let o = Options::default();
    let refused = |f: &dyn Fn(&mut [u8]), text: &str| {
        let mut image = build(o);
        change(&mut image, 1, f);
        let e = error(&image);
        assert!(e.contains(text), "{e}");
    };
    refused(&|s| p16(s, 16, 1065), "has the version 1.41");
    refused(&|s| p16(s, 16, 2048), "has the version 2.0");
    refused(&|s| p16(s, 18, 12), "has the version 0.12");
    refused(&|s| p16(s, 144 + 40 + 4, 1070), "has the version 1.46");
    refused(&|s| s[144 + 7] |= 0x40, "big-endian");
    refused(&|s| p64(s, 152, 1 << 10), "is encrypted");
    refused(&|s| p64(s, 208, 0xffff | 1 << 24), "a feature that Conqueror does not know");
    refused(&|s| p64(s, 208, 0xfdff), "a feature that Conqueror does not know");
    refused(&|s| p64(s, 216, 1), "a feature that Conqueror does not know");
    refused(&|s| s[144] &= !2, "journal");
    let two = |image: &mut Image| {
        // the list of members becomes longer: the field of the ranges is in the place of the second one
        change(image, 1, |s| s[123] = 2);
    };
    let mut image = build(o);
    two(&mut image);
    assert!(error(&image).contains("list of devices"));
    // nobody opened the volume yet
    let mut image = build(o);
    change(&mut image, 1, |s| s[144] &= !3);
    let f = fs::open(Patched::new(image.data)).unwrap_or_else(|e| panic!("{}", e.text));
    assert!(walk(&*f, Walk::default()).is_empty());
    assert!(f.note().unwrap().contains("no files"));
}

/// The checksums of the builder have the published check values, so a reader that agrees with the builder is right.
#[test]
fn checksums() {
    for (kind, want) in [(1, 0xe306_9283), (6, 0x6c40_df5f_0b49_7347), (2, 0x62ec_59e3_f1a4_f00a), (7, 0x8cb8_41db_40e6_ae83)] {
        assert_eq!(bcachefs::sum(kind, b"123456789"), want, "{kind}");
    }
}

/// Damage gives an error or a note, and never wrong content.
#[test]
fn damage_is_visible() {
    let image = build(Options { subvolumes: false, ..Default::default() });
    let f = fs::open(Patched::new(image.data.clone())).unwrap_or_else(|e| panic!("{}", e.text));
    let all = walk(&*f, Walk::default());
    for path in ["/docs/sum1-1", "/docs/sum2-2", "/docs/sum3-7", "/docs/deep/lz4.txt"] {
        let e = find(&all, path);
        let mut data = image.data.clone();
        data[e.extents[0].offset.unwrap() as usize + 5] ^= 0x10;
        let f = fs::open(Patched::new(data)).unwrap_or_else(|e| panic!("{}", e.text));
        let e = f.read_file(e, 0, &mut [0; 100]).unwrap_err();
        assert!(e.text.contains("checksum"), "{}", e.text);
    }
    // each node: a wrong byte takes its files away with a note, or makes them broken
    for (at, len) in image.meta.iter().filter(|m| m.0 > 4096 && m.0 < 23 << 20) {
        let mut data = image.data.clone();
        data[*at as usize + 100.min(*len as usize)] ^= 4;
        let Ok(f) = fs::open(Patched::new(data)) else { continue };
        let all = walk(&*f, Walk::default());
        let mut lost = f.note().is_some();
        for e in all.iter().filter(|e| !e.folder && !e.link) {
            let path = e.path.replace("/again.txt", "/small.txt");
            let want = &image.files.iter().find(|w| w.0 == path).unwrap().1;
            let mut b = vec![0; want.len()];
            match f.read_file(e, 0, &mut b) {
                Ok(_) => assert!(b == *want, "{path}"),
                Err(_) => lost = true,
            }
        }
        assert!(lost, "damage at {at} is not visible");
    }
}

#[test]
fn hostile_images() {
    let o = Options { subvolumes: true, block: 512, many: 60, ..Default::default() };
    for (seed, options) in [(7, o), (8, Options { crash: true, ..o }), (9, Options { packed: false, version: 14, inode: 0, ..o })] {
        let image = build(options);
        hostile_with(&image, seed, 700, read_everything, bcachefs::fix);
    }
    hostile(&build(o), 11, 300, read_everything);
}
