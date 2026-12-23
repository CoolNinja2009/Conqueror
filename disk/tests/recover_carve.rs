//! Files by their type: real files of usual programs (`tests/data/formats/make.py`) at sectors of a disk without a file system.
mod common;
mod recover_common;

use std::path::Path;

use common::{content, p16, p32, put, TempImage};
use conqueror_disk::dev::MemDev;
use conqueror_disk::recover::formats::{Src, TYPES};
use recover_common::*;
use serde_json::json;

fn samples() -> Vec<(String, Vec<u8>)> {
    let folder = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/data/formats");
    let mut list: Vec<(String, Vec<u8>)> = std::fs::read_dir(folder).unwrap().map(|e| e.unwrap().path()).filter(|p| p.extension().is_some_and(|e| e != "py")).map(|p| (p.file_name().unwrap().to_string_lossy().into_owned(), std::fs::read(&p).unwrap())).collect();
    list.push(("old.rar".into(), rar4()));
    list.push(("new.rar".into(), rar5()));
    list.push(("old.doc".into(), doc()));
    list.sort();
    assert!(list.len() > 25);
    list
}

fn rar4() -> Vec<u8> {
    let block = |kind: u8, flags: u16, rest: &[u8], data: &[u8]| {
        let mut b = vec![0u8; 7];
        b[2] = kind;
        p16(&mut b, 3, flags);
        p16(&mut b, 5, (7 + rest.len()) as u16);
        b.extend_from_slice(rest);
        let crc = conqueror_disk::table::crc32(&b[2..]) as u16;
        p16(&mut b, 0, crc);
        b.extend_from_slice(data);
        b
    };
    let mut v = b"Rar!\x1a\x07\0".to_vec();
    v.extend(block(0x73, 0, &[0; 6], b""));
    let data = content(5, 700);
    let mut f = vec![0u8; 25];
    p32(&mut f, 0, 700);
    p32(&mut f, 4, 700);
    f[17] = 29;
    p16(&mut f, 19, 5);
    f.extend_from_slice(b"a.bin");
    v.extend(block(0x74, 0x8000, &f, &data));
    v.extend(block(0x7B, 0x4000, &[], b""));
    v
}

fn rar5() -> Vec<u8> {
    let block = |body: &[u8], data: &[u8]| {
        let mut b = vec![body.len() as u8];
        b.extend_from_slice(body);
        let mut v = conqueror_disk::table::crc32(&b).to_le_bytes().to_vec();
        v.extend(b);
        v.extend_from_slice(data);
        v
    };
    let mut v = b"Rar!\x1a\x07\x01\0".to_vec();
    v.extend(block(&[1, 0, 0], b""));
    // type 2, flags 2: the length of the data (300 = 0xAC 0x02) follows
    v.extend(block(&[2, 2, 0xAC, 0x02, 0, 0, 0, 0, 0, 1, b'a'], &content(6, 300)));
    v.extend(block(&[5, 0, 0], b""));
    v
}

fn doc() -> Vec<u8> {
    // header, FAT, folder, two sectors of content, then free entries
    let mut v = vec![0u8; 512 * 5];
    put(&mut v, 0, &[0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1]);
    p16(&mut v, 28, 0xFFFE);
    p16(&mut v, 30, 9);
    p32(&mut v, 44, 1);
    p32(&mut v, 48, 1);
    p32(&mut v, 68, u32::MAX - 1);
    for i in 0..109 {
        p32(&mut v, 76 + i * 4, if i == 0 { 0 } else { u32::MAX });
    }
    for i in 0..128 {
        p32(&mut v, 512 + i * 4, [0xFFFF_FFFD, 0xFFFF_FFFE, 3, 0xFFFF_FFFE].get(i).copied().unwrap_or(u32::MAX));
    }
    put(&mut v, 1024, &common::utf16("Root Entry"));
    put(&mut v, 1024 + 128, &common::utf16("WordDocument"));
    put(&mut v, 1536, &content(7, 1024));
    v
}

/// The ending that the search gives a sample.
fn ending(name: &str) -> &str {
    name.rsplit('.').next().unwrap()
}

#[test]
fn each_type_comes_back_whole() {
    let list = samples();
    let mut disk = content(1, 4096);
    let mut places = Vec::new();
    for (i, (name, data)) in list.iter().enumerate() {
        places.push((name.clone(), disk.len()));
        disk.extend_from_slice(data);
        disk.resize(disk.len().next_multiple_of(512), 0);
        // noise or zeros between two files
        disk.extend(if i % 2 == 0 { vec![0; 1536] } else { content(50 + i as u64, 1536) });
    }
    let image = TempImage::new("carve", &disk);
    let (files, done) = find(&image, json!({"how": "types"}));
    assert_eq!(done["trim"], false);
    for ((name, at), (_, data)) in places.iter().zip(&list) {
        let want = format!("/{:010}.{}", at / 512, ending(name));
        let f = files.iter().find(|f| path_of(f) == want).unwrap_or_else(|| panic!("{name}: no {want} in {:?}", files.iter().map(path_of).collect::<Vec<_>>()));
        assert_eq!(f["size"], data.len(), "{name}");
        assert_eq!((&f["state"], &f["lost"]), (&json!("complete"), &json!(true)));
    }
    assert_eq!(files.len(), list.len(), "{:?}", files.iter().map(path_of).collect::<Vec<_>>());

    // the content of each file, in a later request
    let to = Folder::new("carve");
    let (rows, done) = save(&image, &to, json!({"items": ids(&files)}));
    assert_eq!((rows.len(), &done["files"], &done["bad"]), (0, &json!(list.len()), &json!(0)), "{done}");
    let saved = to.files();
    for ((name, at), (_, data)) in places.iter().zip(&list) {
        assert!(saved[&format!("{:010}.{}", at / 512, ending(name))] == *data, "{name}");
    }

    // only some types
    let (files, _) = find(&image, json!({"how": "types", "types": ["jpg", "docx"]}));
    let mut ends: Vec<String> = files.iter().map(|f| ending(f["name"].as_str().unwrap()).to_string()).collect();
    ends.sort();
    ends.dedup();
    assert_eq!(ends, ["docx", "jpg", "odt", "zip"]);
    let e = ask(&image, "find_files", json!({"how": "types", "types": ["exe"]}));
    assert_eq!(e[1]["code"], "protocol");
    // all of a filter
    let to = Folder::new("carve-all");
    let (_, done) = save(&image, &to, json!({"all_of": {"kinds": ["sounds"]}, "how": "types", "hashes": true}));
    assert_eq!(done["files"], 6, "{done} {:?}", to.files().keys());
    let sums = String::from_utf8(to.files().remove("Recovered files.sha256").unwrap()).unwrap();
    assert_eq!(sums.lines().count(), 6);
    let (hash, name) = sums.lines().next().unwrap().split_once(" *").unwrap();
    assert_eq!(conqueror_disk::image::hex(&<sha2::Sha256 as sha2::Digest>::digest(&to.files()[name])), hash);
}

/// The length that a type gives for bytes, with nothing after them.
fn measure(name: &str, data: Vec<u8>) -> Option<u64> {
    let t = TYPES.iter().find(|t| (t.mark)(&data)).unwrap_or_else(|| panic!("{name} has no mark"));
    let n = data.len() as u64;
    let dev = MemDev(data, 512);
    (t.measure)(&mut Src::new(&dev, 0, n, &|| false)).map(|r| r.0)
}

#[test]
fn a_cut_or_damaged_file_does_not_come_out() {
    for (name, data) in samples() {
        assert_eq!(measure(&name, data.clone()), Some(data.len() as u64), "{name}");
        for part in [data.len() / 3, data.len() / 2, data.len() * 3 / 4] {
            let got = measure(&name, data[..part].to_vec());
            // an MP3 has no length: each part of it is a file. A PDF that was saved two times starts with a whole PDF.
            assert!(got.is_none_or(|n| (name.ends_with("mp3") || name == "page2.pdf") && n <= part as u64), "{name} cut at {part}: {got:?}");
        }
        // other data in the second half, as after a file in two pieces
        let half = data.len() / 2;
        let mut mixed = data.clone();
        mixed[half..].copy_from_slice(&content(9, data.len() - half));
        let got = measure(&name, mixed);
        // these formats only have lengths at the start: the content has no check
        let weak = ["mp3", "wav", "webp", "avif", "mp4", "mov", "m4a", "avi", "mkv", "webm", "sqlite", "doc"];
        assert!(got.is_none() || name == "page2.pdf" || weak.contains(&ending(&name)), "{name}: {got:?}");
    }
}

#[test]
fn random_damage_never_reads_past_the_end() {
    let mut r = common::Rng(77);
    for (name, data) in samples() {
        for _ in 0..300 {
            let mut d = data.clone();
            for _ in 0..=r.below(8) {
                let at = 4 + r.below(d.len().min(600) as u64 - 4) as usize;
                d[at] = if r.below(2) == 0 { 0xFF } else { r.next() as u8 };
            }
            let n = d.len() as u64;
            if !TYPES.iter().any(|t| (t.mark)(&d)) {
                continue;
            }
            assert!(measure(&name, d).is_none_or(|x| x <= n), "{name}");
        }
    }
}

#[test]
fn only_free_space_with_a_file_system() {
    // a picture in the free space of a FAT volume, and one in the clusters of a file that is there
    let mut fat = common::fat::build(16);
    let jpg = samples().into_iter().find(|s| s.0 == "plain.jpg").unwrap().1;
    let dev = common::Patched::new(fat.data.clone());
    let f = conqueror_disk::fs::open(dev).unwrap();
    let l = f.layout();
    let used = common::used(&*f);
    let is_free = |c: u64| !used.iter().any(|u| c >= u.0 && c < u.0 + u.1);
    let free = (0..l.clusters - 8).rev().find(|c| (0..8).all(|i| is_free(c + i))).unwrap();
    let busy = used.iter().find(|u| u.1 * l.cluster_size >= jpg.len() as u64).expect("used clusters with room").0;
    let at = (l.first + free * l.cluster_size) as usize;
    put(&mut fat.data, at, &jpg);
    put(&mut fat.data, (l.first + busy * l.cluster_size) as usize, &jpg);
    let image = TempImage::new("carve-free", &fat.data);
    let (files, _) = find(&image, json!({"how": "types", "types": ["jpg"]}));
    assert_eq!(files.iter().map(path_of).collect::<Vec<_>>(), [format!("/{:010}.jpg", at / 512)]);
}
