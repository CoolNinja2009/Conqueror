//! The reader of Reiser4 on images that a builder writes from the format description, and on damaged images.
mod common;
#[path = "common/reiser4.rs"]
mod reiser4;
use common::*;
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};
use reiser4::{Form, Log, BS, LARGE, SHORT};

fn compare(image: &Image) -> (Box<dyn FileSystem>, Vec<Entry>) {
    let f = fs::open(Patched::new(image.data.clone())).unwrap_or_else(|e| panic!("{}", e.text));
    assert_eq!(f.kind(), Kind::Reiser4);
    let all = walk(&*f, Walk::default());
    let mut paths: Vec<&str> = all.iter().filter(|e| !e.folder).map(|e| e.path.as_str()).collect();
    paths.sort_unstable();
    let mut want: Vec<&str> = image.files.iter().map(|w| w.0.as_str()).collect();
    want.sort_unstable();
    assert_eq!(paths, want);
    let later = fs::open(Patched::new(image.data.clone())).unwrap();
    for (path, data) in &image.files {
        let e = find(&all, path);
        assert!(!e.broken, "{path} is broken");
        assert_eq!(e.size, data.len() as u64, "{path}");
        assert!(read_all(&*later, e) == *data, "content of {path}");
    }
    let mut folders: Vec<&str> = all.iter().filter(|e| e.folder).map(|e| e.path.as_str()).collect();
    folders.sort_unstable();
    assert_eq!(folders, image.folders);
    assert!(f.kind().list_only() && !f.clean() && f.used(&mut |_, _| Ok(())).is_err());
    (f, all)
}

fn find<'a>(all: &'a [Entry], path: &str) -> &'a Entry {
    all.iter().find(|e| e.path == path).unwrap_or_else(|| panic!("{path}"))
}

#[test]
fn all_forms() {
    for keys in [LARGE, SHORT] {
        for sums in [false, true] {
            for log in [Log::Empty, Log::Open] {
                let form = Form { sums, log, ..keys };
                println!("{form:?}");
                let (f, all) = compare(&reiser4::build(form));
                assert_eq!((f.note(), f.label().as_str()), (None, "reiser4 data"));
                assert!(find(&all, "/link").link && find(&all, "/pipe").other);
                let e = find(&all, "/small.o");
                assert_eq!((e.modified, e.accessed, e.attributes), (Some(1_700_000_000), Some(1_600_000_000), 0o100_600));
                assert_eq!(find(&all, "/mixed.bin").attributes, 0o100_644);
                for name in ["/lzo.bin", "/lzo small.bin", "/gzip.bin", "/zstd.bin"] {
                    assert!(find(&all, name).compressed);
                }
                let mut second = false;
                f.walk_names(&mut |_, _| Ok(()), &mut |e| {
                    second |= e.path == "/Folder/second name of a file.txt";
                    Ok(())
                })
                .unwrap();
                assert!(second);
            }
        }
    }
}

#[test]
fn any_place_of_a_compressed_file() {
    let image = reiser4::build(LARGE);
    let f = fs::open(Patched::new(image.data.clone())).unwrap();
    let all = walk(&*f, Walk::default());
    let mut r = Rng(5);
    for (path, data) in image.files.iter().filter(|w| find(&all, &w.0).compressed) {
        let e = find(&all, path);
        for _ in 0..200 {
            let at = r.below(data.len() as u64 + 10);
            let mut buf = vec![7; r.below(100_000) as usize];
            let n = f.read_file(e, at, &mut buf).unwrap();
            let want = &data[data.len().min(at as usize)..];
            assert!(buf[..n] == want[..want.len().min(buf.len())], "{path} at {at}");
        }
        assert_eq!(f.read_file(e, u64::MAX, &mut [0; 9]).unwrap(), 0);
    }
}

#[test]
fn volumes_that_cannot_be_read() {
    let text = |data: Vec<u8>| fs::open(Patched::new(data)).err().unwrap();
    let mut image = reiser4::build(LARGE);
    p16(&mut image.data, 16 * BS + 16, 1);
    assert_eq!(text(image.data).code, "unsupported");
    let mut image = reiser4::build(LARGE);
    p32(&mut image.data, 17 * BS + 84, 2);
    assert_eq!(text(image.data).code, "unsupported");
    // a damaged journal: the old superblock names a wrong root
    let f = fs::open(Patched::new(reiser4::build(Form { log: Log::Wrong, ..LARGE }).data)).unwrap();
    assert!(f.note().unwrap().contains("journal"));
}

/// The place of the stat data that starts with these bytes.
fn place(data: &[u8], what: &[u8]) -> usize {
    let mut found = data.windows(what.len()).enumerate().filter(|w| w.1 == what).map(|w| w.0);
    let at = found.next().unwrap();
    assert!(found.next().is_none());
    at
}

#[test]
fn wrong_compressed_content_gives_an_error() {
    let image = reiser4::build(LARGE);
    let all = walk(&*fs::open(Patched::new(image.data.clone())).unwrap(), Walk::default());
    let mut buf = vec![0; 1000];
    for name in ["/lzo.bin", "/gzip.bin", "/zstd.bin"] {
        let e = find(&all, name);
        let mut data = image.data.clone();
        // one byte of the first unit: its sum tells it
        data[e.extents[0].offset.unwrap() as usize + 20] ^= 1;
        let f = fs::open(Patched::new(data)).unwrap();
        let again = walk(&*f, Walk::default());
        let e = find(&again, name);
        assert!(f.read_file(e, 5, &mut buf).is_err());
        assert_eq!(f.read_file(e, e.size - 1500, &mut buf).unwrap(), 1000);
    }
    // an encrypted file, and a compression that nobody knows
    let gzip = [&[2, 0, 0, 0, 4, 0, 10, 0][..], &[1, 0]].concat();
    for (at, value, code) in [(6, 8, "unsupported"), (8, 9, "unsupported")] {
        let mut data = image.data.clone();
        let slot = place(&data, &gzip);
        p16(&mut data, slot + at, value);
        let f = fs::open(Patched::new(data)).unwrap();
        let again = walk(&*f, Walk::default());
        assert_eq!(f.read_file(find(&again, "/gzip.bin"), 0, &mut buf).err().unwrap().code, code);
    }
}

#[test]
fn damage_is_not_silent() {
    for sums in [false, true] {
        let image = reiser4::build(Form { sums, ..LARGE });
        let all = walk(&*fs::open(Patched::new(image.data.clone())).unwrap(), Walk::default());
        for (at, len) in image.meta.iter().filter(|m| m.1 == BS as u64) {
            let mut data = image.data.clone();
            if sums {
                // one changed byte in the free space or in the content: the sum of the node tells it
                data[*at as usize + 2000] ^= 1;
            } else {
                data[*at as usize..(at + len) as usize].fill(0x11);
            }
            let f = fs::open(Patched::new(data)).unwrap();
            let some = walk(&*f, Walk::default());
            for e in some.iter().filter(|e| !e.folder) {
                let want = &image.files.iter().find(|w| w.0 == e.path || e.path.ends_with("second name of a file.txt") && w.0 == "/small.o").unwrap().1;
                let mut buf = vec![0; want.len() + 1];
                match f.read_file(e, 0, &mut buf) {
                    Ok(n) => assert!(buf[..n] == want[..], "{}", e.path),
                    Err(_) => assert!(e.broken),
                }
            }
            assert!(some.len() == all.len() || f.note().is_some());
        }
    }
}

#[test]
fn small_devices() {
    for size in [0, 511, 65535, 65536, 65590, 65600, 69632, 70000, 100_000] {
        let mut data = reiser4::build(LARGE).data;
        data.truncate(size);
        assert!(fs::open(Patched::new(data)).is_err());
    }
}

#[test]
fn hostile_forms() {
    for (i, form) in [LARGE, SHORT, Form { log: Log::Open, ..LARGE }].into_iter().enumerate() {
        hostile(&reiser4::build(form), 0x4444 + i as u64, 500, read_everything);
    }
    hostile_with(&reiser4::build(Form { sums: true, ..SHORT }), 0x5555, 500, read_everything, reiser4::fix);
}
