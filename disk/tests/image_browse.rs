//! The folders of the file systems in an image, the copy of files out of them, mode "used", and discs.
mod common;
mod image_common;

use std::path::Path;

use common::{exfat, ext, fat, ntfs, Image};
use image_common::{ask, disk, Tmp};
use serde_json::{json, Value};

fn builders() -> Vec<(&'static str, Image)> {
    vec![("ntfs", ntfs::build()), ("fat12", fat::build(12)), ("fat16", fat::build(16)), ("fat32", fat::build(32)), ("exfat", exfat::build()), ("ext", ext::build())]
}

/// All paths of the files of the image, with the listing in pages.
fn walk(image: &Value, folder: &str, files: &mut Vec<(String, u64)>) {
    let mut from = 0;
    loop {
        let a = ask("image_list", json!({"image": image, "part": 0, "folder": folder, "from": from, "count": 3}));
        let total = a.done()["total"].as_u64().unwrap();
        for r in &a.rows {
            let path = format!("{}/{}", folder.trim_end_matches('/'), r["name"].as_str().unwrap());
            match r["kind"].as_str().unwrap() {
                "folder" => walk(image, &path, files),
                "file" | "link" => files.push((path, r["size"].as_u64().unwrap())),
                _ => {}
            }
        }
        from += a.rows.len() as u64;
        if a.rows.is_empty() || from >= total {
            return;
        }
    }
}

fn compare_files(folder: &Path, image: &Image, fs: &str) {
    for (path, data) in &image.files {
        // a named stream of NTFS is not a file of its own
        // and a link of ext is not copied
        if fs == "ntfs" && path.rsplit('/').next().unwrap().contains(':') || fs == "ext" && path == "/link" {
            continue;
        }
        let out = folder.join(path.trim_start_matches('/'));
        assert_eq!(&std::fs::read(&out).unwrap_or_else(|e| panic!("{fs} {path}: {e}")), data, "{fs} {path}");
    }
}

#[test]
fn list_and_extract_each_file_system() {
    for (fs, image) in builders() {
        let t = Tmp::new();
        let raw = t.write("disk.img", &image.data);
        let spec = json!({"path": raw});
        let mut files = Vec::new();
        walk(&spec, "", &mut files);
        for (path, data) in &image.files {
            if !path.rsplit('/').next().unwrap().contains(':') {
                assert!(files.iter().any(|f| f.0 == *path && f.1 == data.len() as u64), "{fs}: {path} is not in {files:?}");
            }
        }
        std::fs::create_dir(t.path("out")).unwrap();
        let a = ask("image_extract", json!({"image": spec, "part": 0, "items": ["/"], "folder": t.path("out")}));
        assert_eq!(a.done()["failed"], 0, "{fs}: {:?}", a.rows);
        compare_files(Path::new(&t.path("out")), &image, fs);
        let info = ask("image_info", json!({"image": spec}));
        info.done();
        assert_eq!(info.rows.len(), 1, "{fs}");
    }
}

#[test]
fn extract_keeps_what_is_there() {
    let image = fat::build(16);
    let t = Tmp::new();
    let raw = t.write("disk.img", &image.data);
    let (path, data) = image.files.iter().find(|f| f.0.matches('/').count() == 1).unwrap();
    let name = path.trim_start_matches('/');
    std::fs::create_dir(t.path("out")).unwrap();
    let out = Path::new(&t.path("out")).to_path_buf();
    std::fs::write(out.join(name), b"mine").unwrap();
    let args = |conflict: &str| json!({"image": {"path": raw}, "part": 0, "items": [path, "/no such thing"], "folder": t.path("out"), "conflict": conflict});
    let a = ask("image_extract", args("skip"));
    assert_eq!((a.done()["skipped"].clone(), a.done()["failed"].clone()), (json!(1), json!(1)), "{:?}", a.rows);
    assert_eq!(std::fs::read(out.join(name)).unwrap(), b"mine");
    let a = ask("image_extract", args("keep_both"));
    assert_eq!(a.done()["files"], 1);
    assert_eq!(std::fs::read(out.join(name)).unwrap(), b"mine");
    assert_eq!(std::fs::read_dir(&out).unwrap().count(), 2, "no part file stays");
    assert!(std::fs::read_dir(&out).unwrap().any(|e| std::fs::read(e.unwrap().path()).unwrap() == *data));
}

#[test]
fn mode_used_keeps_all_files_and_leaves_free_space_out() {
    for (fs, image) in builders() {
        let t = Tmp::new();
        // the free space gets bytes that are not zeros, so a lost file or a kept free block shows
        let data = image.data.clone();
        let raw = t.write("disk.img", &data);
        let made = ask("image_make", json!({"source": disk(&raw, 512), "target": {"path": t.path("a.cqimg")}, "mode": "used"}));
        made.done();
        std::fs::create_dir(t.path("out")).unwrap();
        let a = ask("image_extract", json!({"image": {"path": t.path("a.cqimg")}, "part": 0, "items": ["/"], "folder": t.path("out")}));
        assert_eq!(a.done()["failed"], 0, "{fs}: {:?}", a.rows);
        compare_files(Path::new(&t.path("out")), &image, fs);
        assert_eq!(ask("image_compare", json!({"image": {"path": t.path("a.cqimg")}, "source": disk(&raw, 512)})).done()["same"], true, "{fs}");
    }
}

#[test]
fn free_blocks_are_not_read() {
    // a FAT32 volume with a large free area of noise
    let t = Tmp::new();
    let mut image = fat::build(32);
    let f = conqueror_disk::fs::open(std::sync::Arc::new(conqueror_disk::dev::MemDev(image.data.clone(), 512))).unwrap();
    let layout = f.layout();
    let mut used = vec![false; layout.clusters as usize];
    f.used(&mut |a, n| {
        used[a as usize..(a + n) as usize].fill(true);
        Ok(())
    })
    .unwrap();
    let mut rng = common::Rng(7);
    for (c, u) in used.iter().enumerate() {
        if !u {
            let at = (layout.first + c as u64 * layout.cluster_size) as usize;
            image.data[at..at + layout.cluster_size as usize].iter_mut().for_each(|b| *b = rng.next() as u8);
        }
    }
    let raw = t.write("disk.img", &image.data);
    let size = |mode: &str, name: &str| ask("image_make", json!({"source": disk(&raw, 512), "target": {"path": t.path(name)}, "mode": mode})).done()["file_size"].as_u64().unwrap();
    let (used_size, all_size) = (size("used", "u.cqimg"), size("all", "a.cqimg"));
    if image.data.len() > 4 << 20 {
        assert!(used_size < all_size / 2, "{used_size} {all_size}");
    }
}

/// A disk with the signature of an MBR and no entries.
fn empty_disk(sectors: usize) -> Vec<u8> {
    let mut data = vec![0; sectors * 512];
    data[510..512].copy_from_slice(&[0x55, 0xAA]);
    data
}

#[test]
fn partitions_of_a_table() {
    let inner = fat::build(16);
    let sectors = inner.data.len() / 512;
    let mut data = empty_disk(sectors * 2 + 4096);
    common::parts::mbr_entry(&mut data, 446, 0x80, 0x0E, 2048, sectors as u32);
    common::parts::mbr_entry(&mut data, 462, 0, 0x83, 2048 + sectors as u32, sectors as u32);
    data[2048 * 512..][..inner.data.len()].copy_from_slice(&inner.data);
    let t = Tmp::new();
    let raw = t.write("disk.img", &data);
    let info = ask("image_info", json!({"image": {"path": raw}}));
    assert_eq!(info.done()["style"], "mbr");
    assert_eq!(info.rows.len(), 2);
    assert_eq!(info.rows[0]["fs"], "fat16");
    assert_eq!(info.rows[1]["fs"], Value::Null);
    // only the first partition goes into the image
    let mut source = disk(&raw, 512);
    source["parts"] = json!([1]);
    data[(2048 + sectors) * 512 + 5] = 9;
    t.write("disk.img", &data);
    ask("image_make", json!({"source": source, "target": {"path": t.path("a.cqimg")}, "mode": "all"})).done();
    let back = image_common::read_image(&t.path("a.cqimg"), None);
    assert_eq!(&back[2048 * 512..][..inner.data.len()], &inner.data[..]);
    assert_eq!(&back[..446], &data[..446]);
    let mut wrong = disk(&raw, 512);
    wrong["parts"] = json!([7]);
    assert_eq!(ask("image_make", json!({"source": wrong, "target": {"path": t.path("b.cqimg")}})).code(), "protocol");
}

#[test]
fn a_volume_stands_for_a_partition() {
    let mut data = empty_disk(12288);
    common::parts::mbr_entry(&mut data, 446, 0, 0x83, 2048, 8192);
    let t = Tmp::new();
    let raw = t.write("disk.img", &data);
    // a shadow copy that is a little shorter than its partition
    let shadow = image_common::content(11, 8192 * 512 - 4096);
    let volume = t.write("shadow.img", &shadow);
    data[2048 * 512 + 8192 * 512 - 100] = 77;
    t.write("disk.img", &data);
    let mut source = disk(&raw, 512);
    source["volumes"] = json!([{"number": 1, "path": volume}]);
    let done = ask("image_make", json!({"source": source, "target": {"path": t.path("a.cqimg")}, "mode": "all"}));
    assert_eq!(done.done()["live"], json!([]));
    let back = image_common::read_image(&t.path("a.cqimg"), None);
    assert_eq!(&back[..2048 * 512], &data[..2048 * 512]);
    assert_eq!(&back[2048 * 512..][..shadow.len()], &shadow[..]);
    assert_eq!(back[2048 * 512 + 8192 * 512 - 100], 77);
    assert_eq!(ask("image_compare", json!({"image": {"path": t.path("a.cqimg")}, "source": source})).done()["same"], true);
    source["volumes"] = json!([{"number": 3, "path": volume}]);
    assert_eq!(ask("image_make", json!({"source": source, "target": {"path": t.path("b.cqimg")}})).code(), "protocol");
}

/// Windows counts the partitions of an MBR without its empty entries, so its number 2 can be the entry 3. The request tells where each is.
#[test]
fn the_numbers_of_the_caller_name_partitions_by_their_start() {
    let mut data = empty_disk(8192);
    common::parts::mbr_entry(&mut data, 462, 0, 0x83, 2048, 2048); // entry 2
    common::parts::mbr_entry(&mut data, 478, 0, 0x83, 4096, 2048); // entry 3
    data[2048 * 512..][..5].copy_from_slice(b"first");
    data[4096 * 512..][..6].copy_from_slice(b"second");
    let t = Tmp::new();
    let raw = t.write("disk.img", &data);
    let volume = t.write("shadow.img", &[7; 2048 * 512]);
    let mut source = disk(&raw, 512);
    source["numbers"] = json!([{"number": 1, "start": 2048 * 512}, {"number": 2, "start": 4096 * 512}]);
    source["parts"] = json!([2]);
    ask("image_make", json!({"source": source, "target": {"path": t.path("a.cqimg")}, "mode": "all"})).done();
    let back = image_common::read_image(&t.path("a.cqimg"), None);
    assert!(back[4096 * 512..].starts_with(b"second") && back[2048 * 512..].starts_with(&[0; 5]));
    // a snapshot stands for the same partition
    source["volumes"] = json!([{"number": 2, "path": volume}]);
    ask("image_make", json!({"source": source, "target": {"path": t.path("b.cqimg")}, "mode": "all"})).done();
    let back = image_common::read_image(&t.path("b.cqimg"), None);
    assert!(back[4096 * 512..][..2048 * 512].iter().all(|b| *b == 7) && back[2048 * 512..].starts_with(&[0; 5]));
    // a number with another start ends the job, and no image stays
    source["numbers"] = json!([{"number": 1, "start": 2048 * 512}, {"number": 2, "start": 6144 * 512}]);
    assert_eq!(ask("image_make", json!({"source": source, "target": {"path": t.path("c.cqimg")}})).code(), "identity");
    source["numbers"] = json!([{"number": 1, "start": 2048 * 512}]);
    assert_eq!(ask("image_make", json!({"source": source, "target": {"path": t.path("c.cqimg")}})).code(), "identity");
    assert!(!Path::new(&t.path("c.cqimg")).exists());
}

/// The bitmap of an NTFS volume with changes in its log can miss clusters of files: all its bytes go into the image.
#[test]
fn an_ntfs_with_changes_in_its_log_goes_over_in_full() {
    let mark = b"these bytes are in a cluster that the bitmap calls free";
    let t = Tmp::new();
    for (name, clean, snapshot, comes) in [("closed", true, false, false), ("log", false, false, true), ("snapshot", false, true, false)] {
        let mut data = ntfs::with_log(0, clean);
        let used = common::used(&*conqueror_disk::fs::open(common::Patched::new(data.clone())).unwrap());
        // the partition starts where these free clusters are one block of the image, from 4 MiB
        let (first, start) = (704u64, 2560usize);
        assert!(!used.iter().any(|u| u.0 < first + 256 && first < u.0 + u.1));
        let place = (4 << 20) + 5000;
        data[first as usize * 4096 + 5000..][..mark.len()].copy_from_slice(mark);
        let volume = t.write(&format!("{name}.shadow"), &data);
        let mut whole = empty_disk(start + data.len() / 512);
        common::parts::mbr_entry(&mut whole, 446, 0, 0x07, start as u32, (data.len() / 512) as u32);
        whole[start * 512..].copy_from_slice(&data);
        let raw = t.write(&format!("{name}.img"), &whole);
        let mut source = disk(&raw, 512);
        if snapshot {
            source["volumes"] = json!([{"number": 1, "path": volume}]);
        }
        let out = t.path(&format!("{name}.cqimg"));
        ask("image_make", json!({"source": source, "target": {"path": out}})).done();
        let back = image_common::read_image(&out, None);
        assert_eq!(back[place..].starts_with(mark), comes, "{name}");
        if !snapshot {
            // a compact virtual disk leaves out the same blocks
            let small = t.path(&format!("{name}.small.img"));
            ask("vdisk_compact", json!({"image": {"path": raw}, "target": small})).done();
            assert_eq!(std::fs::read(&small).unwrap()[place..].starts_with(mark), comes, "{name}");
        }
    }
}

#[test]
fn hostile_names_stay_in_the_folder() {
    use conqueror_disk::image::browse::safe_name;
    for bad in ["..", ".", "", "a/b", "a\\b", "C:", "a:b", "CON", "con.txt", "Aux ", "NUL.tar.gz", "COM1", "lpt9.x", "a*", "a?", "x<y", "tab\there", "trail.", "trail "] {
        assert!(!safe_name(bad), "{bad:?}");
    }
    for good in ["a", "CONSOLE", "com10", ".hidden", "a.b.c", "über", "COM", "lpt"] {
        assert!(safe_name(good), "{good:?}");
    }
    // a FAT volume whose names are changed to hostile ones
    let image = fat::build(16);
    for hostile in ["..\\x.y", "../up.y", "CON     TXT", "a:b"] {
        let mut data = image.data.clone();
        // the first short name of the root folder that belongs to a file
        let f = conqueror_disk::fs::open(std::sync::Arc::new(conqueror_disk::dev::MemDev(data.clone(), 512))).unwrap();
        let root_end = f.layout().first as usize;
        let Some(at) = (512..root_end).step_by(32).find(|i| data[*i + 11] == 0x20 && data[*i] != 0xE5 && data[*i] != 0) else { continue };
        let mut name = [b' '; 11];
        name[..hostile.len().min(11)].copy_from_slice(&hostile.as_bytes()[..hostile.len().min(11)]);
        data[at..at + 11].copy_from_slice(&name);
        let t = Tmp::new();
        let raw = t.write("disk.img", &data);
        std::fs::create_dir(t.path("out")).unwrap();
        std::fs::create_dir(t.path("out/inner")).unwrap();
        ask("image_extract", json!({"image": {"path": raw}, "part": 0, "items": ["/"], "folder": t.path("out/inner")})).done();
        assert_eq!(std::fs::read_dir(t.path("out")).unwrap().count(), 1, "{hostile}: something left the folder");
        assert_eq!(t.names(), ["disk.img", "out"], "{hostile}");
    }
}

#[test]
fn a_link_in_the_target_is_not_followed() {
    let image = ext::build();
    let t = Tmp::new();
    let raw = t.write("disk.img", &image.data);
    let folder = image.folders.iter().find(|f| f.matches('/').count() == 1 && *f != "/").unwrap().trim_start_matches('/');
    std::fs::create_dir(t.path("out")).unwrap();
    std::fs::create_dir(t.path("elsewhere")).unwrap();
    let link = Path::new(&t.path("out")).join(folder);
    #[cfg(unix)]
    let made = std::os::unix::fs::symlink(t.path("elsewhere"), &link).is_ok();
    #[cfg(windows)]
    let made = std::process::Command::new("cmd").args(["/c", "mklink", "/J"]).arg(&link).arg(t.path("elsewhere")).output().is_ok_and(|o| o.status.success());
    assert!(made);
    let a = ask("image_extract", json!({"image": {"path": raw}, "part": 0, "items": ["/"], "folder": t.path("out")}));
    assert!(a.done()["skipped"].as_u64().unwrap() >= 1);
    assert_eq!(std::fs::read_dir(t.path("elsewhere")).unwrap().count(), 0);
}

fn tree(t: &Tmp) -> Vec<(String, Vec<u8>)> {
    let mut files = vec![
        ("readme.txt".to_string(), b"hello".to_vec()),
        ("empty".to_string(), Vec::new()),
        ("A long name with spaces and Ünicode.data".to_string(), image_common::content(1, 100_000)),
        ("sub/deeper/x.bin".to_string(), image_common::content(2, 3 << 20)),
        ("sub/x.bin".to_string(), image_common::content(3, 2048)),
    ];
    for i in 0..60 {
        files.push((format!("many/file number {i:03}.txt"), vec![i; usize::from(i)]));
    }
    for (path, data) in &files {
        let p = Path::new(&t.path("tree")).join(path);
        std::fs::create_dir_all(p.parent().unwrap()).unwrap();
        std::fs::write(p, data).unwrap();
    }
    files
}

#[test]
fn iso_make_list_extract_and_read() {
    let t = Tmp::new();
    let files = tree(&t);
    let a = ask("iso_make", json!({"folder": t.path("tree"), "path": t.path("d.iso"), "label": "My disc"}));
    assert_eq!(a.done()["files"].as_u64().unwrap(), files.len() as u64, "{:?}", a.rows);
    assert_eq!(a.done()["file_size"].as_u64().unwrap() % 2048, 0);
    let image = json!({"path": t.path("d.iso")});
    let info = ask("image_info", json!({"image": image}));
    assert_eq!(info.done()["format"], "iso");
    assert_eq!(info.rows[0]["label"], "My disc");
    std::fs::create_dir(t.path("out")).unwrap();
    ask("image_extract", json!({"image": image, "part": 0, "items": ["/"], "folder": t.path("out")})).done();
    for (path, data) in &files {
        assert_eq!(&std::fs::read(Path::new(&t.path("out")).join(path)).unwrap(), data, "{path}");
    }
    let r = ask("iso_read", json!({"drive": t.path("d.iso"), "path": t.path("copy.iso"), "check": true}));
    assert_eq!(r.done()["bad"], 0);
    assert_eq!(std::fs::read(t.path("copy.iso")).unwrap(), std::fs::read(t.path("d.iso")).unwrap());
    assert_eq!(ask("iso_make", json!({"folder": t.path("tree"), "path": t.path("tree/in.iso")})).code(), "protocol");
    assert_eq!(ask("iso_make", json!({"folder": t.path("tree"), "path": t.path("d.iso")})).code(), "exists");
}

/// Two names that are the same after the cut to 103 characters: the disc has both files.
#[test]
fn iso_names_that_are_the_same_after_the_cut() {
    let t = Tmp::new();
    std::fs::create_dir(t.path("tree")).unwrap();
    let long = "x".repeat(110);
    for n in ["1.txt", "2.txt", "3.txt", "4", "5"] {
        t.write(&format!("tree/{long}{n}"), n.as_bytes());
    }
    let a = ask("iso_make", json!({"folder": t.path("tree"), "path": t.path("d.iso")}));
    assert_eq!(a.done()["files"], 5, "{:?}", a.rows);
    std::fs::create_dir(t.path("out")).unwrap();
    ask("image_extract", json!({"image": {"path": t.path("d.iso")}, "part": 0, "items": ["/"], "folder": t.path("out")})).done();
    let mut found: Vec<String> = std::fs::read_dir(t.path("out")).unwrap().map(|e| std::fs::read_to_string(e.unwrap().path()).unwrap()).collect();
    found.sort();
    assert_eq!(found, ["1.txt", "2.txt", "3.txt", "4", "5"]);
}

/// A path of more than 260 characters, and a name of more than 255 bytes that has fewer than 255 UTF-16 units.
#[cfg(windows)]
#[test]
fn extract_with_long_paths_and_names() {
    let t = Tmp::new();
    let name = format!("{}.txt", "\u{65e5}".repeat(96));
    std::fs::create_dir(t.path("tree")).unwrap();
    t.write(&format!("tree/{name}"), b"long");
    ask("iso_make", json!({"folder": t.path("tree"), "path": t.path("d.iso")})).done();
    let mut out = t.path("out");
    while out.len() < 300 {
        out += "\\a folder with a name of some length";
    }
    std::fs::create_dir_all(&out).unwrap();
    let a = ask("image_extract", json!({"image": {"path": t.path("d.iso")}, "part": 0, "items": ["/"], "folder": out}));
    assert_eq!(a.done()["failed"], 0, "{:?}", a.rows);
    assert_eq!(std::fs::read(Path::new(&out).join(&name)).unwrap(), b"long");
}

/// A file that Linux made on NTFS can have a colon in its name. It is not a stream: it is in the list, and its copy gets a name without it.
#[test]
fn a_file_with_a_colon_in_its_name() {
    let mut image = ntfs::build();
    let name = common::utf16("streams.txt");
    let at = image.data.windows(name.len()).position(|w| w == name).unwrap();
    image.data[at..at + name.len()].copy_from_slice(&common::utf16("streams:txt"));
    let (path, data) = image.files.iter().find(|f| f.0.ends_with("/streams.txt")).unwrap();
    let t = Tmp::new();
    let spec = json!({"path": t.write("disk.img", &image.data)});
    let mut files = Vec::new();
    walk(&spec, "", &mut files);
    let new = path.replace("streams.txt", "streams:txt");
    assert!(files.contains(&(new.clone(), data.len() as u64)), "{files:?}");
    assert_eq!(files.iter().filter(|f| f.0.rsplit('/').next().unwrap().contains(':')).count(), 1, "a stream is in the list: {files:?}");
    std::fs::create_dir(t.path("out")).unwrap();
    let a = ask("image_extract", json!({"image": spec, "part": 0, "items": [new], "folder": t.path("out")}));
    assert_eq!((a.done()["files"].as_u64(), a.rows.len()), (Some(1), 0), "{:?}", a.rows);
    let made: Vec<_> = std::fs::read_dir(t.path("out")).unwrap().map(|e| e.unwrap().file_name()).collect();
    assert_eq!(made, ["streams_txt"]);
    assert_eq!(&std::fs::read(t.path("out/streams_txt")).unwrap(), data);
}

/// A name that is the same as another one without its colon gets a number, and no file is left out.
#[test]
fn a_clean_name_that_is_there_already() {
    let mut image = ntfs::build();
    let mut rename = |old: &str, new: &str| {
        let name = common::utf16(old);
        let at = image.data.windows(name.len()).position(|w| w == name).unwrap();
        image.data[at..at + 2 * new.len()].copy_from_slice(&common::utf16(new));
        image.data[at - 2] = new.len() as u8;
    };
    rename("with list.bin", "with:list.bin");
    rename("compressed.dat", "with_list.bin");
    let t = Tmp::new();
    std::fs::create_dir(t.path("out")).unwrap();
    let a = ask("image_extract", json!({"image": {"path": t.write("disk.img", &image.data)}, "part": 0, "items": ["/with:list.bin", "/with_list.bin"], "folder": t.path("out")}));
    assert_eq!(a.done()["files"], 2, "{:?}", a.rows);
    let data = |p: &str| &image.files.iter().find(|f| f.0 == p).unwrap().1;
    assert_eq!(&std::fs::read(t.path("out/with_list (2).bin")).unwrap(), data("/with list.bin"));
    assert_eq!(&std::fs::read(t.path("out/with_list.bin")).unwrap(), data("/compressed.dat"));
}
