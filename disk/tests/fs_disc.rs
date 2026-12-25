//! Discs as file systems: UDF and ISO 9660 through `fs::open`.
mod common;
use common::*;
#[path = "common/disc.rs"]
mod disc;
use std::io::Read;
use std::time::Duration;

use conqueror_disk::fs::{self, Entry, FileSystem, Kind, Walk};
use conqueror_disk::job::Fail;

fn compare(f: &dyn FileSystem, files: &[(String, Vec<u8>)]) -> Vec<Entry> {
    let all = walk(f, Walk::default());
    let mut paths: Vec<&str> = all.iter().filter(|e| !e.folder).map(|e| e.path.as_str()).collect();
    paths.sort_unstable();
    let mut want: Vec<&str> = files.iter().map(|w| w.0.as_str()).collect();
    want.sort_unstable();
    assert_eq!(paths, want);
    for (path, data) in files {
        let e = all.iter().find(|e| &e.path == path).unwrap();
        assert!(e.size == data.len() as u64 && read_all(f, e) == *data, "{path}");
    }
    assert!(f.kind().list_only() && !f.clean());
    all
}

#[test]
fn udf_with_the_sectors_of_a_disk() {
    for bs in [512, 1024, 2048, 4096] {
        let image = disc::udf(bs);
        let f = fs::open(Patched::new(image.data.clone())).unwrap_or_else(|e| panic!("{bs}: {}", e.text));
        assert_eq!((f.kind(), f.label().as_str()), (Kind::Udf, "small disc"));
        let all = compare(&*f, &image.files);
        assert!(all.iter().any(|e| e.folder && e.path == "/many"));
        assert_eq!(all.iter().find(|e| e.path == "/large.bin").unwrap().pieces(), 2);
        assert_eq!(all[0].modified, Some(1_700_000_000));
    }
}

/// Windows made these two discs.
#[test]
fn udf_of_windows() {
    for name in ["media_udf102.iso.gz", "media_udf250.iso.gz"] {
        let mut d = Vec::new();
        let file = std::fs::File::open(format!("{}/tests/data/{name}", env!("CARGO_MANIFEST_DIR"))).unwrap();
        flate2::read::GzDecoder::new(file).read_to_end(&mut d).unwrap();
        let f = fs::open(Patched::new(d)).unwrap_or_else(|e| panic!("{name}: {}", e.text));
        assert_eq!((f.kind(), f.label().as_str()), (Kind::Udf, "TEST_DISC"), "{name}");
        let all = walk(&*f, Walk::default());
        assert_eq!(all.iter().filter(|e| !e.folder).count(), 64);
        let e = all.iter().find(|e| e.path == "/efi/boot/bootx64.efi").unwrap();
        assert_eq!(read_all(&*f, e), b"EFI file\n");
    }
}

#[test]
fn iso_9660() {
    let root = std::env::temp_dir().join(format!("cq-fs-disc-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&root);
    std::fs::create_dir_all(root.join("many")).unwrap();
    let mut files = vec![("/empty.txt".to_string(), Vec::new()), ("/large.bin".into(), content(3, 50_001)), ("/Füße 日本語.txt".into(), b"names\n".to_vec())];
    files.extend((0..100).map(|i| (format!("/many/a file with a long name {i}.txt"), format!("file {i}\n").into_bytes())));
    for (path, d) in &files {
        std::fs::write(root.join(&path[1..]), d).unwrap();
    }
    let plan = conqueror_disk::image::iso::Plan::new(&root, "MY DISC", &mut |_, _| {}, &|| Ok(())).unwrap();
    let iso = std::env::temp_dir().join(format!("cq-fs-disc-{}.iso", std::process::id()));
    plan.write(&mut std::fs::File::create(&iso).unwrap(), &mut |_, _| {}, &mut |_| Ok(())).unwrap();
    let data = std::fs::read(&iso).unwrap();
    let _ = (std::fs::remove_dir_all(&root), std::fs::remove_file(&iso));
    let f = fs::open(Patched::new(data.clone())).unwrap_or_else(|e| panic!("{}", e.text));
    assert_eq!((f.kind(), f.label().as_str()), (Kind::Iso9660, "MY DISC"));
    compare(&*f, &files);
    let image = Image { meta: vec![(32_768, 200_000.min(data.len() as u64 - 32_768))], data, files, folders: Vec::new(), deleted: Vec::new(), cluster: 2048 };
    hostile(&image, 3, 1000, read_everything);
}

/// A list that needs too much time at the open comes with the first walk, which has a stop.
#[test]
fn a_late_list() {
    let image = disc::udf(2048);
    let f = fs::disc::open_within(Patched::new(image.data.clone()), Duration::ZERO).unwrap();
    assert_eq!((f.kind(), f.label().as_str()), (Kind::Udf, ""));
    let e = f.walk(Walk::default(), &mut |_, _| Err(Fail::stopped()), &mut |_| Ok(())).unwrap_err();
    assert_eq!(e.code, "stopped");
    compare(&*f, &image.files);
    assert_eq!(f.label(), "small disc");
}

#[test]
fn hostile_images() {
    for (n, bs) in [512, 2048, 4096].into_iter().enumerate() {
        hostile(&disc::udf(bs), 60 + n as u64, 700, read_everything);
    }
}
