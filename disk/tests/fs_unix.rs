//! The readers of XFS, btrfs, HFS+ and APFS on images that the builders write, on damaged images and through the
//! server. No tool to make these file systems was available: the builders follow the format descriptions.
mod common;
use std::io::Read;

use common::*;
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};

/// Compares each file and folder with what the builder wrote.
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
        assert!(!e.broken, "{path} is broken");
        assert_eq!(e.size, data.len() as u64, "{path}");
        assert!(read_all(&*f, e) == *data, "content of {path}");
    }
    for folder in &image.folders {
        assert!(all.iter().any(|e| e.folder && &e.path == folder), "folder {folder}: {paths:?}");
    }
    // none of these readers may decide what a clone or an image leaves out
    assert!(f.kind().list_only() && !f.clean());
    (f, all)
}

fn find<'a>(all: &'a [Entry], path: &str) -> &'a Entry {
    all.iter().find(|e| e.path == path).unwrap_or_else(|| panic!("{path}"))
}

#[test]
fn xfs() {
    for v5 in [true, false] {
        let (f, all) = compare(&xfs::build(v5));
        assert_eq!(f.kind(), Kind::Xfs);
        assert_eq!(f.label(), "unix data");
        assert_eq!(find(&all, "/frag.bin").pieces(), 4);
        assert!(find(&all, "/link").link && find(&all, "/pipe").other);
        assert_eq!(find(&all, "/small.txt").modified, Some(1_700_000_000));
        // the second name of a file comes only with `walk_names`
        let mut names = Vec::new();
        f.walk_names(&mut |_, _| Ok(()), &mut |e| {
            names.push(e.path);
            Ok(())
        })
        .unwrap();
        assert!(names.iter().any(|n| n == "/again.txt") && names.iter().any(|n| n == "/small.txt"));
    }
}

#[test]
fn btrfs() {
    let (f, all) = compare(&btrfs::build());
    assert_eq!(f.kind(), Kind::Btrfs);
    assert_eq!(f.label(), "linux data");
    assert!(find(&all, "/zlib.bin").compressed && find(&all, "/zstd.bin").compressed && find(&all, "/lzo.bin").compressed);
    assert!(find(&all, "/inline.txt").resident);
    assert!(find(&all, "/link").link);
    assert_eq!(f.note(), None);
    // a read in the middle of a compressed extent
    let e = find(&all, "/zlib.bin");
    let whole = read_all(&*f, e);
    let mut part = [0; 100];
    assert_eq!(f.read_file(e, 131_000, &mut part).unwrap(), 100);
    assert_eq!(part, whole[131_000..131_100]);
}

#[test]
fn btrfs_refuses_what_it_cannot_read() {
    let image = btrfs::build();
    for (at, value, what) in [(0x10000 + 136, 2, "more than one device"), (0x10000 + 188, 0x80, "RAID"), (0x10000 + 811 + 17 + 24, 0x10, "RAID")] {
        let mut data = image.data.clone();
        data[at] = if at == 0x10000 + 188 { data[at] | value } else { value };
        let e = fs::open(Patched::new(data)).err().unwrap();
        assert_eq!(e.code, "unsupported", "{}", e.text);
        assert!(e.text.contains(what), "{}", e.text);
    }
}

#[test]
fn hfs_plus() {
    let image = hfsplus::build(false);
    let (f, all) = compare(&image);
    assert_eq!(f.kind(), Kind::Hfsplus);
    assert_eq!(find(&all, "/Folder/pieces.bin").pieces(), 11);
    assert!(find(&all, "/symlink").link);
    assert_eq!(find(&all, "/small.txt").modified, Some(1_700_000_000));
    assert_eq!(f.note(), None);
    assert!(!f.log_open());
    // the hidden folder of hard links and the journal are parts of the file system
    assert!(!all.iter().any(|e| e.path.contains("Private Data") || e.path == "/.journal"));
    // each block of a file is in the bitmap
    let map = used(&*f);
    for e in &walk(&*f, Walk { deleted: false, system: true }) {
        for x in &e.extents {
            let c = x.offset.unwrap() / 4096;
            assert!(map.iter().any(|r| c >= r.0 && c < r.0 + r.1), "{} uses the free block {c}", e.path);
        }
    }
    let open = fs::open(Patched::new(hfsplus::build(true).data)).unwrap();
    assert!(open.log_open() && open.note().unwrap().contains("journal"));
}

#[test]
fn apfs() {
    let (f, all) = compare(&apfs::build(apfs::ONE));
    assert_eq!(f.kind(), Kind::Apfs);
    assert_eq!(f.label(), "Macintosh HD");
    assert_eq!(find(&all, "/pieces.bin").extents.iter().filter(|x| x.offset.is_some()).count(), 2);
    assert_eq!(find(&all, "/pieces.bin").extents, find(&all, "/Folder/clone.bin").extents);
    assert!(find(&all, "/zlib inline").compressed && find(&all, "/symlink").link);
    assert_eq!(find(&all, "/pieces.bin").modified, Some(1_700_000_000));
}

#[test]
fn apfs_volumes() {
    let two = apfs::Options { volumes: &[("Data", false), ("Secret", true), ("data", false)] };
    let image = apfs::build(two);
    let f = fs::open(Patched::new(image.data.clone())).unwrap();
    let all = walk(&*f, Walk::default());
    assert!(find(&all, "/Data").folder && find(&all, "/data (2)").folder);
    assert!(!all.iter().any(|e| e.path.starts_with("/Secret")));
    assert_eq!(read_all(&*f, find(&all, "/Data/pieces.bin")).len(), 4 * 4096 - 9);
    assert!(f.note().unwrap().contains("encrypted"));
    let none = apfs::build(apfs::Options { volumes: &[("Secret", true)] });
    let e = fs::open(Patched::new(none.data)).err().unwrap();
    assert_eq!(e.code, "unsupported", "{}", e.text);
}

/// The vectors are streams of liblzo2 (`lzo1x_1_compress` and `lzo1x_999_compress`) from content that the same
/// generator makes here.
#[test]
fn lzo_reads_the_streams_of_liblzo2() {
    fn plain(seed: u64, size: usize, mode: u32) -> Vec<u8> {
        let mut r = Rng(seed * 2 + 1);
        let mut out: Vec<u8> = Vec::new();
        while out.len() < size {
            let x = r.next();
            if mode == 0 || out.is_empty() || x % 16 == 0 {
                for _ in 0..1 + (x >> 8) % if mode == 2 { 4 } else { 60 } {
                    out.push(r.next() as u8);
                }
            } else {
                let far = [8, 300, 3000, 20000, 48000][((x >> 8) % if mode != 2 { 5 } else { 2 }) as usize];
                let d = 1 + ((x >> 16) % far.min(out.len() as u64)) as usize;
                for _ in 0..2 + (x >> 40) % if mode == 2 { 6 } else { 90 } {
                    out.push(out[out.len() - d]);
                }
            }
        }
        out.truncate(size);
        out
    }
    let mut data = Vec::new();
    flate2::read::GzDecoder::new(&include_bytes!("data/lzo_vectors.bin.gz")[..]).read_to_end(&mut data).unwrap();
    let (mut at, mut count) = (0, 0);
    while at < data.len() {
        let n = |i: usize| u32::from_le_bytes(data[at + i * 4..at + i * 4 + 4].try_into().unwrap());
        let (seed, size, mode, len) = (n(0), n(1) as usize, n(2), n(3) as usize);
        let stream = &data[at + 16..at + 16 + len];
        let want = plain(u64::from(seed), size, mode);
        assert!(fs::lzo::decompress(stream, size).as_deref() == Some(&want[..]), "seed {seed}, size {size}");
        // too little room, a short stream and damaged bytes give None or other content, and never more than the room
        assert_eq!(fs::lzo::decompress(stream, size - 1), None);
        assert_eq!(fs::lzo::decompress(&stream[..len - 1], size), None);
        let mut r = Rng(u64::from(seed) + 1000);
        for _ in 0..3000 {
            let mut bad = stream.to_vec();
            for _ in 0..1 + r.below(4) {
                let i = r.below(bad.len() as u64) as usize;
                bad[i] = r.next() as u8;
            }
            assert!(fs::lzo::decompress(&bad, size).is_none_or(|o| o.len() <= size));
        }
        at += 16 + len;
        count += 1;
    }
    assert_eq!(count, 20);
}

/// Right checksums again for each damaged block, so the damage reaches the parsers.
fn sums(dev: &mut Patched) {
    let blocks: std::collections::BTreeSet<u64> = dev.patches.keys().map(|at| at / 4096).collect();
    for block in blocks {
        let from = block as usize * 4096;
        let mut data = dev.base[from..from + 4096].to_vec();
        for (at, v) in dev.patches.range(from as u64..from as u64 + 4096) {
            data[*at as usize - from] = *v;
        }
        for (i, v) in apfs::checksum(&data).to_le_bytes().into_iter().enumerate() {
            dev.patches.insert((from + i) as u64, v);
        }
    }
}

#[test]
fn hostile_xfs() {
    for v5 in [true, false] {
        hostile(&xfs::build(v5), 0x5555 + u64::from(v5), 4000, read_everything);
    }
}
#[test]
fn hostile_btrfs() {
    hostile(&btrfs::build(), 0x6666, 5000, read_everything);
}
#[test]
fn hostile_hfs_plus() {
    hostile(&hfsplus::build(true), 0x7777, 4000, read_everything);
}
#[test]
fn hostile_apfs() {
    hostile_with(&apfs::build(apfs::ONE), 0x8888, 4000, read_everything, sums);
    hostile(&apfs::build(apfs::ONE), 0x9999, 1000, read_everything);
}

/// The damaged variants must reach the readers: a change that only makes `open` fail tests nothing.
#[test]
fn hostile_variants_reach_the_new_readers() {
    use std::sync::atomic::{AtomicU32, Ordering};
    static OPENED: AtomicU32 = AtomicU32::new(0);
    fn one(dev: std::sync::Arc<Patched>) {
        if fs::open(dev).is_ok() {
            OPENED.fetch_add(1, Ordering::Relaxed);
        }
    }
    for (image, fix) in [(xfs::build(true), None), (btrfs::build(), None), (hfsplus::build(false), None), (apfs::build(apfs::ONE), Some(sums as fn(&mut Patched)))] {
        let before = OPENED.load(Ordering::Relaxed);
        hostile_with(&image, 0xaaaa, 1000, one, fix.unwrap_or(|_| {}));
        let opened = OPENED.load(Ordering::Relaxed) - before;
        assert!(opened > 400, "{opened}");
    }
}

fn unbase64(s: &str) -> Vec<u8> {
    let value = |c: u8| b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/".iter().position(|x| *x == c).unwrap() as u32;
    let mut out = Vec::new();
    for c in s.as_bytes().chunks(4) {
        let text: Vec<u8> = c.iter().copied().filter(|x| *x != b'=').collect();
        let n = text.iter().fold(0, |n, x| n << 6 | value(*x)) << (6 * (4 - text.len()));
        out.extend(&n.to_be_bytes()[1..text.len()]);
    }
    out
}

#[test]
fn server_lists_and_copies() {
    for (name, image, fs_name, first) in [
        ("xfs", xfs::build(true), "xfs", "Folder"),
        ("btrfs", btrfs::build(), "btrfs", "Folder"),
        ("hfsplus", hfsplus::build(true), "hfs+", "Folder"),
        ("apfs", apfs::build(apfs::ONE), "apfs", "Folder"),
    ] {
        let t = TempImage::new(name, &image.data);
        let events = t.request("fs_list", r#"{"folder":""}"#);
        let done = events.last().unwrap();
        assert_eq!(done["event"], "done", "{done}");
        assert_eq!(done["fs"], fs_name);
        // the journal of the HFS+ volume is open, and the XFS volume has a name without an inode
        assert_eq!(done.get("note").is_some(), matches!(fs_name, "hfs+" | "xfs"), "{done}");
        assert!(events.iter().any(|e| e["event"] == "row" && e["name"] == first && e["kind"] == "folder"), "{events:?}");

        // a drive in a tab reads the same files in parts
        for (path, data) in &image.files {
            if data.is_empty() {
                continue;
            }
            let mut got = Vec::new();
            for (offset, length) in [(0, 5), (5, 16 << 20)] {
                let events = t.request("fs_read", &serde_json::json!({"path": path, "offset": offset, "length": length}).to_string());
                let done = events.last().unwrap();
                assert_eq!((&done["event"], &done["kind"]), (&"done".into(), &"file".into()), "{name}: {path}: {done}");
                assert_eq!(done["size"], data.len());
                for e in events.iter().filter(|e| e["event"] == "row") {
                    assert_eq!(e["offset"], got.len());
                    got.extend(unbase64(e["data"].as_str().unwrap()));
                }
            }
            assert!(got == *data, "{name}: {path}");
        }
        let ask = |args: &str| t.request("fs_read", args).pop().unwrap();
        assert_eq!(ask(r#"{"path":"/"}"#)["kind"], "folder");
        assert_eq!(ask(r#"{"path":"/Folder"}"#)["kind"], "folder");
        assert_eq!(ask(r#"{"path":"/Folder","length":10}"#)["code"], "unsupported");
        assert_eq!(ask(r#"{"path":"/not there","length":10}"#)["code"], "gone");
        assert_eq!(ask(r#"{"path":"/Folder","length":99999999}"#)["event"], "error");

        let target = std::env::temp_dir().join(format!("cq-fs-{}-{name}", std::process::id()));
        std::fs::create_dir(&target).unwrap();
        let args = serde_json::json!({"items": ["/"], "folder": target.to_str().unwrap(), "conflict": "skip"}).to_string();
        let done = t.request("fs_extract", &args).pop().unwrap();
        assert_eq!(done["event"], "done", "{done}");
        assert_eq!(done["failed"], 0, "{done}");
        for (path, data) in &image.files {
            // links and special files are not copied
            if data.is_empty() {
                continue;
            }
            assert!(std::fs::read(target.join(&path[1..])).unwrap() == *data, "{name}: {path}");
        }
        std::fs::remove_dir_all(&target).unwrap();
    }
}
