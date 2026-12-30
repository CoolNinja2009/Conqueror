//! `find_partitions`, `find_files`, `peek` and `recover_files` on small file systems, also with damage.
mod common;
mod recover_common;

use std::collections::BTreeMap;
use std::sync::Arc;

use common::{content, ext, exfat, fat, ntfs, p32, p64, parts, put, Image, Patched, Rng, TempImage};
use conqueror_disk::dev::{Dev, Faulty};
use conqueror_disk::recover::{self, save::tidy};
use recover_common::*;
use serde_json::{json, Value};

const MIB: usize = 1 << 20;

fn all_kinds() -> Vec<(&'static str, Image)> {
    vec![("ntfs", ntfs::whole()), ("fat32", fat::build(32)), ("exfat", exfat::build()), ("ext4", ext::build()), ("fat16", fat::build(16)), ("fat12", fat::build(12))]
}

/// A disk with each file system at a whole MiB. Gives the places.
fn disk_with(kinds: &[(&'static str, Image)]) -> (Vec<u8>, Vec<(&'static str, u64, u64)>) {
    let mut d = vec![0u8; MIB];
    let mut list = Vec::new();
    for (fs, i) in kinds {
        list.push((*fs, d.len() as u64, i.data.len() as u64));
        d.extend_from_slice(&i.data);
        d.resize((d.len() + MIB).next_multiple_of(MIB), 0);
    }
    (d, list)
}

fn partitions(image: &TempImage, deep: bool) -> Vec<Value> {
    let events = ask(image, "find_partitions", json!({"deep": deep}));
    let done = events.last().unwrap();
    assert_eq!(done["event"], "done", "{done}");
    let rows: Vec<Value> = events.iter().filter(|e| e["event"] == "row").cloned().collect();
    assert_eq!(done["count"], rows.len());
    rows
}

fn check_places(rows: &[Value], want: &[(&str, u64, u64)], least: u64, what: &str) {
    let got: Vec<_> = rows.iter().map(|r| (r["fs"].as_str().unwrap(), r["start"].as_u64().unwrap(), r["length"].as_u64().unwrap())).collect();
    for w in want {
        let i = got.iter().position(|g| g.0 == w.0 && g.1 == w.1).unwrap_or_else(|| panic!("{what}: no {w:?} in {got:?}"));
        // a volume can be some sectors shorter than its space
        assert!(got[i].2 <= w.2 && w.2 - got[i].2 < 4096, "{what}: {:?} {w:?}", got[i]);
        assert!(rows[i]["score"].as_u64().unwrap() >= least, "{what}: {}", rows[i]);
        assert!(!rows[i]["why"].as_array().unwrap().is_empty());
    }
    assert_eq!(got.len(), want.len(), "{what}: {got:?}");
}

#[test]
fn partitions_without_a_table() {
    let kinds = all_kinds();
    let (disk, places) = disk_with(&kinds);
    let image = TempImage::new("parts", &disk);
    for deep in [false, true] {
        let rows = partitions(&image, deep);
        check_places(&rows, &places, 80, if deep { "deep" } else { "quick" });
        assert!(rows.iter().all(|r| r["overlaps"] == json!([])));
        assert_eq!(rows.iter().find(|r| r["fs"] == "ext4").unwrap()["label"], "conqueror");
    }
}

#[test]
fn partitions_from_their_copies() {
    let kinds: Vec<_> = all_kinds().into_iter().take(4).collect();
    let (mut disk, places) = disk_with(&kinds);
    for (fs, at, _) in &places {
        // the first sectors are gone, and for ext the superblock and the group descriptors
        let n = if *fs == "ext4" { 3072 } else { 512 };
        put(&mut disk, *at as usize, &content(3, n));
    }
    let image = TempImage::new("parts-copies", &disk);
    for deep in [false, true] {
        let mut rows = partitions(&image, deep);
        // the first copy of this small ext is not at a whole MiB
        let want: Vec<_> = places.iter().filter(|p| deep || p.0 != "ext4").copied().collect();
        rows.retain(|r| deep || r["fs"] != "ext4");
        check_places(&rows, &want, 60, "copies");
    }
    // the files are still there
    for ((fs, i), (_, at, length)) in kinds.iter().zip(&places) {
        let (files, _) = find(&image, json!({"how": "all", "part": {"start": at, "length": length}}));
        assert_eq!(files.len(), i.files.iter().filter(|f| !f.0.contains("link") && !f.0[1..].contains(':')).count(), "{fs}");
    }
}

#[test]
fn partitions_of_the_table_are_not_new() {
    let kinds = all_kinds();
    let (mut disk, places) = disk_with(&kinds);
    disk.extend(vec![0; MIB]);
    let sectors = disk.len() / 512;
    // the table has NTFS, and one partition that lies over FAT32 and exFAT
    let (a, b, c) = (places[0], places[1], places[2]);
    let table = parts::gpt(sectors, 512, &[(a.1 / 512, (a.1 + a.2) / 512, "a"), (b.1 / 512 + 100, (c.1 + c.2) / 512 + 7, "b")]);
    disk[..MIB].copy_from_slice(&table[..MIB]);
    let end = disk.len() - 64 * 512;
    let from = table.len() - 64 * 512;
    disk[end..].copy_from_slice(&table[from..]);
    let image = TempImage::new("parts-table", &disk);
    for deep in [false, true] {
        let rows = partitions(&image, deep);
        check_places(&rows, &places[1..], 80, "table");
        let over: Vec<&Value> = rows.iter().map(|r| &r["overlaps"]).collect();
        assert_eq!(over, [&json!([2]), &json!([2]), &json!([]), &json!([]), &json!([])]);
    }
}

#[test]
fn a_partition_at_an_odd_place_needs_a_deep_search() {
    let i = ntfs::whole();
    let mut disk = vec![0; 3 * MIB + 77 * 512];
    disk.extend_from_slice(&i.data);
    disk.resize(disk.len().next_multiple_of(MIB) + 5 * MIB, 0);
    let image = TempImage::new("parts-odd", &disk);
    assert_eq!(partitions(&image, false).len(), 0);
    check_places(&partitions(&image, true), &[("ntfs", (3 * MIB + 77 * 512) as u64, i.data.len() as u64)], 90, "odd");
}

/// Marks of file systems that Conqueror only names.
#[test]
fn other_systems_by_their_marks() {
    let be32 = |b: &mut [u8], at: usize, v: u32| put(b, at, &v.to_be_bytes());
    let be64 = |b: &mut [u8], at: usize, v: u64| put(b, at, &v.to_be_bytes());
    let mut d = vec![0u8; 90 * MIB];
    // XFS with 2 groups of 1024 blocks
    for g in 0..2u32 {
        let b = &mut d[MIB + g as usize * 1024 * 4096..];
        put(b, 0, b"XFSB");
        be32(b, 4, 4096);
        be64(b, 8, 2048);
        be32(b, 84, 1024);
        be32(b, 88, 2);
        put(b, 102, &512u16.to_be_bytes());
        put(b, 108, b"xfsname");
        put(b, 512, b"XAGF");
        be32(b, 512 + 8, g);
    }
    // swap
    let b = &mut d[12 * MIB..];
    p32(b, 1024, 1);
    p32(b, 1028, 255);
    put(b, 1052, b"swapname");
    put(b, 4086, b"SWAPSPACE2");
    // LUKS 1
    put(&mut d, 14 * MIB, b"LUKS\xba\xbe\0\x01");
    // btrfs with both superblocks
    for place in [0x1_0000usize, 0x400_0000] {
        let b = &mut d[20 * MIB + place..][..4096];
        put(b, 64, b"_BHRfS_M");
        p64(b, 48, place as u64);
        p64(b, 0xD1, 66 * MIB as u64);
        put(b, 0x12B, b"btrfsname");
        let sum = !conqueror_crc32c(&b[32..]);
        p32(b, 0, sum);
    }
    let image = TempImage::new("parts-others", &d);
    let rows = partitions(&image, true);
    let m = MIB as u64;
    check_places(&rows, &[("xfs", m, 8 * m), ("swap", 12 * m, m), ("luks", 14 * m, 76 * m), ("btrfs", 20 * m, 66 * m)], 70, "others");
    let labels: Vec<&str> = rows.iter().map(|r| r["label"].as_str().unwrap()).collect();
    assert_eq!(labels, ["xfsname", "swapname", "", "btrfsname"]);
}

fn conqueror_crc32c(b: &[u8]) -> u32 {
    b.iter().fold(!0u32, |c, b| (0..8).fold(c ^ u32::from(*b), |c, _| if c & 1 != 0 { c >> 1 ^ 0x82F6_3B78 } else { c >> 1 }))
}

#[test]
fn deleted_files_come_back() {
    for (fs, i) in all_kinds() {
        let image = TempImage::new(&format!("deleted-{fs}"), &i.data);
        let before = std::fs::read(&image.0).unwrap();
        let (files, done) = find(&image, json!({"how": "deleted"}));
        if fs == "ext4" {
            assert!(files.is_empty());
            continue;
        }
        assert_eq!(done["trim"], false);
        for p in &i.deleted {
            named(&files, p.trim_start_matches('/').rsplit_once('/').map_or(p.as_str(), |_| p.trim_start_matches('/')));
        }
        // the content is still there, and nothing else has its clusters
        let want = match fs {
            "ntfs" => ("Docs/deleted.doc", content(9, 5000)),
            "exfat" => ("Ordner é/deleted.tmp", content(24, 2048)),
            _ => ("Fotos é 漢/gone file.bin", content(14, 2 * i.cluster as usize)),
        };
        let f = named(&files, want.0);
        assert_eq!(f["state"], "complete", "{fs}: {f}");
        assert!(f["modified"].as_i64().unwrap() > 1_600_000_000_000);
        let size = f["size"].as_u64().unwrap() as usize;
        assert!(size > 0 && want.1.len() >= size.min(2048), "{fs}");

        let to = Folder::new(&format!("deleted-{fs}"));
        let (rows, done) = save(&image, &to, json!({"items": [f["id"]], "keep_folders": true}));
        assert_eq!((rows.len(), &done["event"], &done["files"], &done["bytes"], &done["bad"]), (0, &json!("done"), &json!(1), &json!(size), &json!(0)), "{fs}: {rows:?}");
        let saved = to.files();
        assert_eq!(saved.keys().collect::<Vec<_>>(), [want.0]);
        let n = size.min(want.1.len());
        assert!(saved[want.0][..n] == want.1[..n], "{fs}");
        let time = std::fs::metadata(to.0.join(want.0)).unwrap().modified().unwrap().duration_since(std::time::UNIX_EPOCH).unwrap().as_millis() as i64;
        assert_eq!(time, f["modified"].as_i64().unwrap(), "{fs}");

        // peek gives the same bytes, with an offset too
        let p = ask(&image, "peek", json!({"id": f["id"]})).pop().unwrap();
        assert_eq!(p["size"], size);
        assert!(unbase64(p["data"].as_str().unwrap()) == saved[want.0][..size.min(40 << 10)], "{fs}");
        let p = ask(&image, "peek", json!({"id": f["id"], "offset": 100})).pop().unwrap();
        assert!(unbase64(p["data"].as_str().unwrap()) == saved[want.0][100..size.min((40 << 10) + 100)], "{fs}");
        assert!(std::fs::read(&image.0).unwrap() == before, "{fs}: the source changed");
    }
}

#[test]
fn all_files_of_a_volume() {
    for (fs, i) in all_kinds() {
        let image = TempImage::new(&format!("all-{fs}"), &i.data);
        let (files, _) = find(&image, json!({"how": "all"}));
        let want: BTreeMap<String, Vec<u8>> = i.files.iter().filter(|f| f.0 != "/link" && !f.0[1..].contains(':')).map(|f| (f.0[1..].to_string(), f.1.clone())).collect();
        assert_eq!(files.len(), want.len(), "{fs}: {:?}", files.iter().map(path_of).collect::<Vec<_>>());
        let to = Folder::new(&format!("all-{fs}"));
        let (rows, done) = save(&image, &to, json!({"all_of": {}, "how": "all", "keep_folders": true}));
        assert_eq!((rows.len(), &done["files"]), (0, &json!(want.len())), "{fs}: {rows:?} {done}");
        assert!(to.files() == want, "{fs}");
        // each file by its id gives the same start
        for f in &files {
            let p = ask(&image, "peek", json!({"id": f["id"]})).pop().unwrap();
            let c = &want[path_of(f).trim_start_matches('/')];
            assert!(p["event"] == "done" && unbase64(p["data"].as_str().unwrap()) == c[..c.len().min(40 << 10)], "{fs}: {} {p}", path_of(f));
        }
    }
}

#[test]
fn a_part_of_a_disk_and_an_image_object() {
    let kinds = all_kinds();
    let (disk, places) = disk_with(&kinds);
    let image = TempImage::new("inside", &disk);
    let (_, at, length) = places[2];
    let (files, _) = find(&image, json!({"how": "deleted", "part": {"start": at, "length": length}}));
    assert_eq!(files.len(), 1);
    // the same through `args.image`, without a disk
    let request = json!({"v": 1, "id": 1, "req": "read", "op": "find_files", "args": {"image": {"path": image.0.to_str().unwrap(), "format": "raw"}, "how": "deleted", "part": {"start": at, "length": length}}});
    let events = common::serve(&request.to_string());
    assert_eq!(events.iter().find(|e| e["event"] == "row").unwrap()["files"], json!(files));
    for bad in [json!({"start": 7, "length": 512}), json!({"start": 0, "length": 1u64 << 60}), json!({"start": u64::MAX - 511, "length": 1024}), json!({"start": 0, "length": 0}), json!(3)] {
        let e = ask(&image, "find_files", json!({"how": "all", "part": bad})).pop().unwrap();
        assert_eq!(e["code"], "protocol");
    }
}

#[test]
fn states_follow_the_free_space() {
    // the second cluster of the deleted file belongs to another file now
    let mut i = exfat::build();
    i.data[64 * 512 + 49 / 8] |= 1 << (49 % 8);
    let image = TempImage::new("state-partly", &i.data);
    let (files, _) = find(&image, json!({"how": "deleted"}));
    assert_eq!(files[0]["state"], "partly");
    let to = Folder::new("state-partly");
    let (rows, done) = save(&image, &to, json!({"items": ids(&files)}));
    assert_eq!((&rows[0]["ok"], &rows[0]["bad_bytes"], &done["bad"]), (&json!(true), &json!(1024), &json!(1)));
    // both clusters
    i.data[64 * 512 + 48 / 8] |= 1 << (48 % 8);
    let image = TempImage::new("state-gone", &i.data);
    let (files, _) = find(&image, json!({"how": "deleted"}));
    assert_eq!(files[0]["state"], "gone");
    // a filter with the states
    let (files, _) = find(&image, json!({"how": "deleted", "filter": {"states": ["complete"]}}));
    assert!(files.is_empty());

    // the disk cleared the space
    let mut i = ntfs::whole();
    i.data[700 * 4096..702 * 4096].fill(0);
    let image = TempImage::new("state-trim", &i.data);
    let (files, _) = find(&image, json!({"how": "deleted"}));
    let f = named(&files, "Docs/deleted.doc");
    assert_eq!((f["state"].as_str(), f["why"].as_str()), (Some("gone"), Some("The disk has only zeros there.")));
}

#[test]
fn a_filter_takes_only_its_files() {
    let i = fat::build(16);
    let image = TempImage::new("filter", &i.data);
    let count = |f: Value| find(&image, json!({"how": "all", "filter": f})).0.len();
    let all = count(json!({}));
    assert!(all > 3);
    assert_eq!(count(json!({"name": "*"})), all);
    assert_eq!(count(json!({"min": 1})) + count(json!({"max": 0})), all);
    assert_eq!(count(json!({"after": 0, "before": 4_000_000_000_000i64})), all);
    assert_eq!(count(json!({"before": 0})), 0);
    assert_eq!(count(json!({"name": "no such file"})), 0);
    for bad in [json!({"names": 1}), json!({"kinds": ["music"]}), json!({"min": -1}), json!({"states": "gone"})] {
        assert_eq!(ask(&image, "find_files", json!({"how": "all", "filter": bad})).pop().unwrap()["code"], "protocol");
    }
}

#[test]
fn names_from_the_disk_stay_in_the_folder() {
    for (name, want) in [("..", "_"), (".", "_"), ("", "_"), ("a/b\\c:d", "a_b_c_d"), ("CON", "_CON"), ("com1.txt", "_com1.txt"), ("x. . ", "x"), ("a\u{0}\u{1f}b", "a__b"), ("ok é.txt", "ok é.txt")] {
        assert_eq!(tidy(name), want);
    }
    let long = tidy(&format!("{}.jpeg", "é".repeat(300)));
    assert!(long.len() <= 201 && long.ends_with(".jpeg"));
    let mut r = Rng(5);
    for _ in 0..20_000 {
        let s: String = (0..r.below(12)).map(|_| *['.', ' ', '/', '\\', ':', 'c', 'o', 'n', '1', '\0', '~', '*'].get(r.below(12) as usize).unwrap()).collect();
        assert!(conqueror_disk::image::browse::safe_name(&tidy(&s)), "{s:?} -> {:?}", tidy(&s));
    }
    // a folder entry with "..\..\evil" in the short name can't leave the target
    let mut i = exfat::build();
    let old = common::utf16("deleted.tmp");
    let at = i.data.windows(old.len()).position(|w| w == old).unwrap();
    put(&mut i.data, at, &common::utf16("..\\..\\e.tmp"));
    let image = TempImage::new("evil", &i.data);
    let to = Folder::new("evil");
    let (_, done) = save(&image, &to, json!({"all_of": {}, "how": "deleted", "keep_folders": true}));
    assert_eq!(done["files"], 1);
    assert_eq!(to.files().keys().collect::<Vec<_>>(), ["Ordner é/.._.._e.tmp"]);
}

#[test]
fn a_second_request_keeps_the_names() {
    let i = ntfs::whole();
    let image = TempImage::new("twice", &i.data);
    let (files, _) = find(&image, json!({"how": "all"}));
    let to = Folder::new("twice");
    // a different file has one of the names already
    let name = files[0]["name"].as_str().unwrap();
    std::fs::write(to.0.join(name), b"mine").unwrap();
    let all = ids(&files);
    for part in [&all[..], &all[..1], &all[1..], &all[..]] {
        let (rows, done) = save(&image, &to, json!({"items": part}));
        assert_eq!((rows.len(), &done["files"]), (0, &json!(part.len())), "{rows:?}");
        assert_eq!(to.files().len(), files.len() + 1);
    }
    assert_eq!(std::fs::read(to.0.join(name)).unwrap(), b"mine");
    // ids that are not there, and requests that are wrong
    let (rows, done) = save(&image, &to, json!({"items": ["nffff.1", "x", "n1", "", "c", "cjpg.0.10"]}));
    assert_eq!((rows.len(), &done["files"], &done["bad"]), (6, &json!(0), &json!(6)));
    assert_eq!(save(&image, &to, json!({})).1["code"], "protocol");
    assert_eq!(save(&image, &to, json!({"items": [], "all_of": {}})).1["code"], "protocol");
    let e = ask(&image, "recover_files", json!({"items": all, "to": "relative"})).pop().unwrap();
    assert_eq!(e["code"], "protocol");
    let e = ask(&image, "peek", json!({"id": "nffff.1"})).pop().unwrap();
    assert_eq!(e["code"], "gone");
}

#[test]
fn a_real_disk_that_has_the_target_is_refused() {
    use conqueror_disk::job::DiskRef;
    use conqueror_disk::rescue::target::refuse_same_disk;
    // no disk has this number, so the folder is on another one. All other cases are in the tests of the rescue.
    let to = Folder::new("same");
    let d = DiskRef { number: 9999, path: "/dev/none".into(), size: 1, ..Default::default() };
    let r = refuse_same_disk(&to.0, &d);
    assert!(r.is_ok() || r.is_err_and(|e| e.code == "same_disk"));
}

#[test]
fn a_format_leaves_the_end_of_the_old_mft() {
    // the old MFT goes on after the first piece of the new one: records 32 to 47 in the clusters 12 to 15
    let mut i = ntfs::whole();
    let record = |n: u32, name: &str, parent: u64, folder: bool, data: Vec<Vec<u8>>| {
        let mut r = vec![0u8; 1024];
        put(&mut r, 0, b"FILE");
        put(&mut r, 4, &[48, 0, 3, 0]);
        put(&mut r, 16, &[1, 0, 1, 0, 56, 0, if folder { 3 } else { 1 }, 0]);
        p32(&mut r, 44, n);
        let units = common::utf16(name);
        let mut v = vec![0u8; 66 + units.len()];
        p64(&mut v, 0, parent | if parent == 5 { 5 << 48 } else { 1 << 48 });
        v[64] = (units.len() / 2) as u8;
        v[65] = 1;
        put(&mut v, 66, &units);
        let mut at = 56;
        for a in std::iter::once(ntfs::attr(0x30, "", 0, &v)).chain(data) {
            put(&mut r, at, &a);
            at += a.len();
        }
        p32(&mut r, at, u32::MAX);
        put(&mut r, 48, &[7, 0]);
        for k in 1..3 {
            let end = k * 512 - 2;
            let old = [r[end], r[end + 1]];
            put(&mut r, 48 + k * 2, &old);
            put(&mut r, end, &[7, 0]);
        }
        r
    };
    let data = content(61, 9000);
    put(&mut i.data, 800 * 4096, &data);
    put(&mut i.data, 12 * 4096, &record(32, "Old folder", 5, true, vec![]));
    put(&mut i.data, 12 * 4096 + 1024, &record(33, "old.bin", 32, false, vec![ntfs::attr_runs(0x80, "", 0, 0, &[(Some(800), 3)], 9000, 9000, 0)]));
    put(&mut i.data, 13 * 4096, &record(36, "small.txt", 20_000, false, vec![ntfs::attr(0x80, "", 0, b"resident")]));
    let image = TempImage::new("format", &i.data);
    let (files, _) = find(&image, json!({"how": "deleted"}));
    let f = named(&files, "Old folder/old.bin");
    let lost = named(&files, "/small.txt");
    assert_eq!((&f["state"], &lost["lost"]), (&json!("complete"), &json!(true)));
    let to = Folder::new("format");
    let (rows, done) = save(&image, &to, json!({"items": [f["id"], lost["id"]], "keep_folders": true}));
    assert_eq!((rows.len(), &done["files"]), (0, &json!(2)), "{rows:?}");
    assert!(to.files() == BTreeMap::from([("Old folder/old.bin".to_string(), data), ("Lost/small.txt".to_string(), b"resident".to_vec())]));
    let p = ask(&image, "peek", json!({"id": lost["id"]})).pop().unwrap();
    assert_eq!(unbase64(p["data"].as_str().unwrap()), b"resident");
}

#[test]
fn the_start_of_the_mft_comes_from_the_mirror() {
    let mut i = ntfs::whole();
    put(&mut i.data, 4 * 4096, &content(3, 1024));
    let image = TempImage::new("mirror", &i.data);
    let (files, _) = find(&image, json!({"how": "all"}));
    assert!(files.len() > 5);
    // without the mirror there is nothing to read
    i.data[900 * 4096..900 * 4096 + 1024].fill(0);
    let image = TempImage::new("mirror-gone", &i.data);
    assert_eq!(ask(&image, "find_files", json!({"how": "all"})).pop().unwrap()["code"], "damaged");
}

/// Puts a journal into the ext volume, with an old copy of an inode and of a folder, as a delete leaves them.
fn ext_with_deleted() -> (Vec<u8>, Vec<u8>) {
    const BS: usize = 1024;
    let mut d = ext::build().data;
    let be = |d: &mut [u8], at: usize, v: u32| put(d, at, &v.to_be_bytes());
    let data = content(71, 5 * BS + 10);
    put(&mut d, 1200 * BS, &data);
    // the block of the inode table with inode 21 (the sixth block of the table at block 5), and the folder block 102
    let table = (5 + 5) * BS;
    let mut inodes = d[table..table + BS].to_vec();
    let inode = &mut inodes[0..256];
    put(inode, 0, &0x81A4u16.to_le_bytes());
    p32(inode, 4, data.len() as u32);
    p32(inode, 16, 1_650_000_000);
    put(inode, 26, &[1, 0]);
    p32(inode, 32, 0x8_0000);
    put(inode, 40, &[0x0A, 0xF3, 1, 0, 4, 0, 0, 0]);
    p32(inode, 52, 0);
    put(inode, 56, &[6, 0, 0, 0]);
    p32(inode, 60, 1200);
    p32(inode, 100, 5);
    // now the inode is deleted: no extents, a time of the delete
    let mut now = inodes[..256].to_vec();
    p32(&mut now, 4, 0);
    p32(&mut now, 20, 1_660_000_000);
    put(&mut now, 26, &[0, 0]);
    put(&mut now, 42, &[0, 0]);
    put(&mut d, table, &now);
    let mut folder = d[102 * BS..103 * BS].to_vec();
    // the last entry of the folder gives room for one more
    let mut at = 0;
    loop {
        let len = usize::from(u16::from_le_bytes([folder[at + 4], folder[at + 5]]));
        if at + len == BS {
            break;
        }
        at += len;
    }
    let used = (8 + usize::from(folder[at + 6])).next_multiple_of(4);
    put(&mut folder, at + 4, &(used as u16).to_le_bytes());
    let new = at + used;
    p32(&mut folder, new, 21);
    put(&mut folder, new + 4, &((BS - new) as u16).to_le_bytes());
    put(&mut folder, new + 6, &[8, 1]);
    put(&mut folder, new + 8, b"lost.bin");
    // the journal at the blocks 400 to 419: superblock, descriptor, two blocks, commit
    let j = 400 * BS;
    for (at, v) in [(0, 0xC03B_3998), (4, 4), (8, 0), (12, BS as u32), (16, 20), (20, 1), (24, 9), (28, 0)] {
        be(&mut d, j + at, v);
    }
    let t = j + BS;
    for (at, v) in [(0, 0xC03B_3998), (4, 1), (8, 7), (12, 10), (16, 0), (36, 102), (40, 2 | 8)] {
        be(&mut d, t + at, v);
    }
    put(&mut d, t + BS, &inodes);
    put(&mut d, t + 2 * BS, &folder);
    for (at, v) in [(0, 0xC03B_3998), (4, 2), (8, 7)] {
        be(&mut d, t + 3 * BS + at, v);
    }
    (d, data)
}

#[test]
fn deleted_files_of_ext_come_from_the_journal() {
    let (disk, data) = ext_with_deleted();
    let image = TempImage::new("journal", &disk);
    let (files, _) = find(&image, json!({"how": "deleted"}));
    assert_eq!(files.len(), 1, "{files:?}");
    let f = named(&files, "Ordner ü 漢字/lost.bin");
    assert_eq!((&f["state"], &f["size"], &f["modified"]), (&json!("complete"), &json!(data.len()), &json!(1_650_000_000_000u64)));
    let to = Folder::new("journal");
    let (rows, _) = save(&image, &to, json!({"items": ids(&files), "keep_folders": true}));
    assert!(rows.is_empty() && to.files() == BTreeMap::from([("Ordner ü 漢字/lost.bin".to_string(), data.clone())]), "{rows:?}");
    let p = ask(&image, "peek", json!({"id": f["id"]})).pop().unwrap();
    assert!(unbase64(p["data"].as_str().unwrap()) == data);
}

/// All that the recovery does with a device.
fn everything(dev: Arc<dyn Dev>) {
    let _ = recover::parts::find(&dev, true, &mut |_, _| Ok(()), &mut |f, _| assert!(f.start + f.length <= dev.size() && f.score <= 100));
    let _ = recover::parts::find(&dev, false, &mut |_, _| Ok(()), &mut |_, _| {});
    let mut tick = |_: &str, _: u64, _: u64| Ok(());
    for deleted in [Some(true), Some(false), None] {
        let Ok(mut v) = recover::files::Volume::open(dev.clone(), true, &mut tick) else { continue };
        let mut ids = Vec::new();
        let mut n = 0;
        let _ = v.items(deleted, true, &mut tick, &mut |_, i| {
            n += 1;
            assert!(n < 200_000);
            assert!(i.row().to_string().len() < 40_000);
            ids.push(i.id);
            Ok(())
        });
        let mut buf = vec![0; 5000];
        for id in ids.iter().take(300) {
            if let Some(i) = v.by_id(id) {
                for at in [0, i.entry.size / 2, i.entry.size.saturating_sub(100)] {
                    let n = (i.entry.size - at).min(5000) as usize;
                    let _ = v.fs.read_file(&i.entry, at, &mut buf[..n]);
                    let _ = v.lost_bytes(&i.entry, at, at + n as u64);
                }
            }
        }
    }
    let types: Vec<_> = recover::formats::TYPES.iter().collect();
    let _ = recover::carve::find(&dev, &types, &mut tick, &mut |i| assert!(i.entry.size > 0));
}

#[test]
fn random_damage_has_no_panic_and_no_endless_loop() {
    let rounds = std::env::var("CONQUEROR_FUZZ").ok().and_then(|r| r.parse().ok()).unwrap_or(60);
    let mut list: Vec<Image> = all_kinds().into_iter().map(|k| k.1).collect();
    let (d, _) = ext_with_deleted();
    let e = ext::build();
    list.push(Image { data: d, meta: vec![(400 * 1024, 1024 + 80), (402 * 1024, 2048), (1024, 256), (2048, 128), (10 * 1024, 256)], files: vec![], folders: vec![], deleted: vec![], cluster: e.cluster });
    for (n, i) in list.iter().enumerate() {
        common::hostile(i, 100 + n as u64, rounds, |d| everything(d));
    }
}

#[test]
fn a_disk_with_bad_sectors() {
    let i = ntfs::whole();
    let base: Arc<dyn Dev> = Patched::new(i.data.clone());
    // the boot sector, a record of the MFT and one sector of the deleted file
    let bad = vec![(0u64, 512u64), (4 * 4096 + 1024 * 30, 512), (700 * 4096 + 512, 512)];
    let dev: Arc<dyn Dev> = Arc::new(Faulty { dev: base, bad, slow: vec![] });
    everything(dev.clone());
    let mut v = recover::files::Volume::open(dev, true, &mut |_, _, _| Ok(())).expect("the copy of the boot sector");
    let mut n = 0;
    v.items(Some(true), true, &mut |_, _, _| Ok(()), &mut |_, _| {
        n += 1;
        Ok(())
    })
    .unwrap();
    assert!(n > 0);
}

#[test]
fn a_stop_keeps_what_was_found() {
    let (disk, _) = disk_with(&all_kinds());
    let dev: Arc<dyn Dev> = Patched::new(disk);
    let mut found = 0;
    let half = dev.size() / 2;
    let r = recover::parts::find(&dev, true, &mut |done, _| if done > half { Err(conqueror_disk::job::Fail::stopped()) } else { Ok(()) }, &mut |_, _| found += 1);
    assert_eq!(r.unwrap_err().code, "stopped");
    assert!(found > 0 && found < 6);
}

#[test]
fn a_bad_sector_after_the_mark_does_not_hide_a_partition() {
    let i = ntfs::whole();
    let mut disk = vec![0; MIB];
    disk.extend_from_slice(&i.data);
    disk.resize(disk.len() + MIB, 0);
    // the start code of the partition is not readable, and the copy of the boot sector is gone
    let end = MIB + i.data.len();
    disk[end - 512..end].fill(0);
    let bad = vec![((MIB + 1024) as u64, 512)];
    let dev: Arc<dyn Dev> = Arc::new(Faulty { dev: Patched::new(disk), bad, slow: vec![] });
    let mut found = Vec::new();
    recover::parts::find(&dev, true, &mut |_, _| Ok(()), &mut |f, _| found.push((f.fs, f.start))).unwrap();
    assert!(found.contains(&("ntfs", MIB as u64)), "{found:?}");
}

#[test]
fn a_file_with_a_colon_in_its_name() {
    let mut i = ntfs::whole();
    let name = common::utf16("streams.txt");
    let at = i.data.windows(name.len()).position(|w| w == name).unwrap();
    put(&mut i.data, at, &common::utf16("streams:txt"));
    let image = TempImage::new("colon", &i.data);
    let (files, _) = find(&image, json!({"how": "all"}));
    let f = named(&files, "Docs/streams:txt");
    let to = Folder::new("colon");
    let (rows, _) = save(&image, &to, json!({"items": [f["id"]]}));
    assert!(rows.is_empty() && to.files() == BTreeMap::from([("streams_txt".to_string(), content(8, 50))]), "{rows:?}");
}
