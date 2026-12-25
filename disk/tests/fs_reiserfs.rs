//! The reader of ReiserFS on images that a builder writes from the format description, and on damaged images.
mod common;
#[path = "common/reiserfs.rs"]
mod reiserfs;
use common::*;
use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};
use reiserfs::{Form, Log, NEW, OLD};

fn compare(image: &Image) -> (Box<dyn FileSystem>, Vec<Entry>) {
    let f = fs::open(Patched::new(image.data.clone())).unwrap_or_else(|e| panic!("{}", e.text));
    assert_eq!(f.kind(), Kind::Reiserfs);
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

fn forms() -> Vec<Form> {
    let mut out = Vec::new();
    for form in [NEW, OLD] {
        for bs in [512, 1024, 4096, 8192] {
            for log in [Log::Empty, Log::Open, Log::Lost] {
                out.push(Form { bs, log, own_log: log == Log::Lost, ..form });
            }
        }
    }
    out.push(Form { early: true, ..OLD });
    out.push(Form { early: true, log: Log::Open, ..OLD });
    out
}

#[test]
fn all_forms() {
    for form in forms() {
        println!("{form:?}");
        let (f, all) = compare(&reiserfs::build(form));
        assert_eq!(f.note(), None);
        assert_eq!(f.label(), if form.new { "reiser data" } else { "" });
        assert_eq!(f.layout().cluster_size, form.bs as u64);
        assert!(find(&all, "/link").link && find(&all, "/pipe").other);
        let e = find(&all, "/small.txt");
        assert_eq!((e.modified, e.accessed, e.attributes), (Some(1_700_000_000), Some(1_600_000_000), 0o100_600));
        assert_eq!(find(&all, "/pieces.bin").pieces(), 60);
    }
}

#[test]
fn names_and_hidden_items() {
    let f = fs::open(Patched::new(reiserfs::build(NEW).data)).unwrap();
    let mut names = Vec::new();
    f.walk_names(&mut |_, _| Ok(()), &mut |e| {
        names.push(e.path);
        Ok(())
    })
    .unwrap();
    assert!(names.iter().any(|n| n == "/small.txt") && names.iter().any(|n| n == "/Folder/second name.txt"));
    let all = walk(&*f, Walk { deleted: true, system: true });
    assert!(find(&all, "/.reiserfs_priv").system && find(&all, "/.reiserfs_priv/xattrs").system);
    assert!(!all.iter().any(|e| e.path.contains("removed")));
    // reads at the end, past the end and in the middle
    let (e, mut buf) = (find(&all, "/sparse.bin"), vec![7; 100]);
    assert_eq!(f.read_file(e, e.size - 5, &mut buf).unwrap(), 5);
    assert_eq!(f.read_file(e, e.size, &mut buf).unwrap(), 0);
    assert_eq!(f.read_file(e, u64::MAX, &mut buf).unwrap(), 0);
}

#[test]
fn journals_that_cannot_be_read() {
    let open = |data: Vec<u8>| fs::open(Patched::new(data));
    // a journal on another disk, on a volume that was closed and on one that was not
    for (state, note) in [(1, false), (2, true)] {
        let mut image = reiserfs::build(Form { own_log: true, ..NEW });
        p32(&mut image.data, 65536 + 16, 0x801);
        p16(&mut image.data, 65536 + 50, state);
        assert_eq!(compare(&image).0.note().is_some(), note);
    }
    // a transaction that writes to the journal
    let f = open(reiserfs::build(Form { log: Log::Wrong, ..NEW }).data).unwrap();
    assert!(f.note().unwrap().contains("journal"));
    // a repair that did not end
    let mut image = reiserfs::build(NEW);
    p32(&mut image.data, 65536 + 8, u32::MAX);
    assert_eq!(open(image.data).err().unwrap().code, "unsupported");
}

#[test]
fn damage_is_not_silent() {
    let image = reiserfs::build(NEW);
    let all = walk(&*fs::open(Patched::new(image.data.clone())).unwrap(), Walk::default());
    // each node of the tree in its turn: a file is right, broken or missing, and the note tells it
    for (at, len) in image.meta.iter().filter(|m| m.1 == 4096) {
        let mut data = image.data.clone();
        data[*at as usize..(at + len) as usize].fill(0x11);
        let f = fs::open(Patched::new(data)).unwrap();
        let some = walk(&*f, Walk::default());
        let mut buf = vec![0; 60 * 4096];
        for e in some.iter().filter(|e| !e.folder) {
            let want = &image.files.iter().find(|w| w.0 == e.path || e.path.ends_with("second name.txt") && w.0 == "/small.txt").unwrap().1;
            match f.read_file(e, 0, &mut buf) {
                Ok(n) => assert!(buf[..n] == want[..], "{}", e.path),
                Err(_) => assert!(e.broken),
            }
        }
        assert!(some.len() == all.len() || f.note().is_some());
    }
}

#[test]
fn small_devices() {
    for size in [0, 1, 511, 8192, 8300, 65535, 65536, 65600, 65792] {
        assert!(!fs::reiserfs::looks_like(&*Patched::new(vec![0; size])));
        let mut data = reiserfs::build(NEW).data;
        data.truncate(size);
        assert!(fs::open(Patched::new(data)).is_err());
    }
}

#[test]
fn hostile_forms() {
    for (i, form) in [NEW, OLD, Form { bs: 512, ..NEW }, Form { log: Log::Open, ..NEW }, Form { log: Log::Lost, bs: 1024, ..OLD }].into_iter().enumerate() {
        hostile(&reiserfs::build(form), 0x3333 + i as u64, 400, read_everything);
    }
}
