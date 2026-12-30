//! The changed files between two images.
mod common;
mod image_common;

use common::{exfat, ext, fat, ntfs};
use image_common::*;
use serde_json::{json, Value};

const CS: usize = 4096;

/// The place of an NTFS record in the volume.
fn record(d: &[u8], n: u32) -> usize {
    (0..d.len()).step_by(1024).find(|a| d[*a..].starts_with(b"FILE") && d[a + 44..a + 48] == n.to_le_bytes()).unwrap()
}
fn find(d: &[u8], what: &[u8]) -> usize {
    d.windows(what.len()).position(|w| w == what).unwrap()
}

/// An MBR disk with one partition at 1 MiB.
fn on_disk(volume: &[u8]) -> Vec<u8> {
    let mut d = vec![0; 1 << 20];
    common::parts::mbr_entry(&mut d, 446, 0, 0x07, 2048, (volume.len() / 512) as u32);
    d[510..512].copy_from_slice(&[0x55, 0xAA]);
    d.extend(volume);
    d
}

fn rows(a: &Answer) -> Vec<(String, String, String)> {
    let mut l: Vec<_> = a.rows.iter().map(|r| (r["change"].as_str().unwrap().to_string(), r["path"].as_str().unwrap().to_string(), r["what"].as_array().unwrap().iter().map(|w| w.as_str().unwrap()).collect::<Vec<_>>().join(" "))).collect();
    l.sort();
    l
}
fn text(l: &[(&str, &str, &str)]) -> Vec<(String, String, String)> {
    l.iter().map(|r| (r.0.to_string(), r.1.to_string(), r.2.to_string())).collect()
}

/// The images of two disks: raw, full Conqueror images, and an incremental one.
fn compare(old: &[u8], new: &[u8]) -> Vec<Answer> {
    let t = Tmp::new();
    let (a, b) = (t.write("a.img", old), t.write("b.img", new));
    ask("image_make", json!({"source": disk(&a, 512), "target": {"path": t.path("a.cqimg")}})).done();
    ask("image_make", json!({"source": disk(&b, 512), "target": {"path": t.path("b.cqimg")}, "base": t.path("a.cqimg")})).done();
    let diff = |a: &str, b: &str| {
        let r = ask("image_diff", json!({"old": {"path": t.path(a)}, "new": {"path": t.path(b)}}));
        r.done();
        r
    };
    vec![diff("a.img", "b.img"), diff("a.cqimg", "b.cqimg"), diff("a.cqimg", "b.img")]
}

#[test]
fn ntfs_files_by_their_reference() {
    let v = ntfs::build().data;
    let same = compare(&on_disk(&v), &on_disk(&v));
    assert!(same.iter().all(|a| a.rows.is_empty() && a.done()["partitions"][0]["state"] == "compared"));
    let mut d = v.clone();
    // other bytes in the second piece of a file: its size and time stay
    d[200 * CS + 77] ^= 1;
    // small data inside its record
    let r = record(&d, 33);
    let at = r + find(&d[r..r + 1024], &common::content(8, 50));
    d[at] ^= 1;
    // another name
    let r = record(&d, 26);
    let at = r + find(&d[r..r + 1024], &common::utf16("résumé"));
    d[at] = b'R';
    // a deleted file is in use now, and another one is not
    let r = record(&d, 34);
    d[r + 22] = 1;
    let r = record(&d, 28);
    d[r + 22] = 0;
    // another file in the same record
    let r = record(&d, 29);
    d[r + 16] = 9;
    // a defragmentation: the same content at another place
    let r = record(&d, 32);
    let (from, to) = (ntfs::runs(&[(Some(500), 2)]), ntfs::runs(&[(Some(640), 2)]));
    let at = r + find(&d[r..r + 1024], &from);
    d[at..at + to.len()].copy_from_slice(&to);
    d.copy_within(500 * CS..502 * CS, 640 * CS);
    d[500 * CS..502 * CS].fill(0xEE);
    let folder = "/Docs/Überraschung in a folder with a long name";
    for a in compare(&on_disk(&v), &on_disk(&d)) {
        assert_eq!(
            rows(&a),
            text(&[
                ("changed", "/Docs/streams.txt", "data"),
                ("changed", "/fragmented file.bin", "data"),
                ("gone", "/Docs/sparse.img", ""),
                ("gone", "/compressed.dat", ""),
                ("new", "/Docs/deleted.doc", ""),
                ("new", "/compressed.dat", ""),
                ("renamed", &format!("{folder}/Résumé 漢字.txt"), ""),
            ])
        );
        let r = a.rows.iter().find(|r| r["change"] == "renamed").unwrap();
        assert_eq!((&r["old_path"], &r["part"]), (&json!(format!("{folder}/résumé 漢字.txt")), &json!(1)));
        let d = a.done();
        assert_eq!((d["new"].as_u64(), d["gone"].as_u64(), d["changed"].as_u64(), d["renamed"].as_u64()), (Some(2), Some(2), Some(2), Some(1)));
    }
}

#[test]
fn the_other_file_systems_by_the_path() {
    for (name, image) in [("fat16", fat::build(16)), ("fat32", fat::build(32)), ("exfat", exfat::build()), ("ext", ext::build())] {
        // one byte in the first cluster of a file
        let (path, data) = image.files.iter().find(|f| f.1.len() >= 1024).unwrap();
        let mut d = image.data.clone();
        let at = find(&d, &data[..512]);
        d[at + 9] ^= 1;
        for a in compare(&on_disk(&image.data), &on_disk(&d)) {
            assert_eq!(rows(&a), text(&[("changed", path, "data")]), "{name}");
        }
    }
}

#[test]
fn partitions_that_came_went_or_changed() {
    let (n, f) = (ntfs::build().data, fat::build(16).data);
    let t = Tmp::new();
    let (a, b) = (t.write("a.img", &on_disk(&n)), t.write("b.img", &on_disk(&f)));
    let state = |a: &str, b: &str, part: Value| {
        let r = ask("image_diff", json!({"old": {"path": a}, "new": {"path": b}, "part": part}));
        r.done()["partitions"].as_array().unwrap().iter().map(|p| p["state"].as_str().unwrap().to_string()).collect::<Vec<_>>()
    };
    assert_eq!(state(&a, &b, Value::Null), ["formatted"]);
    let mut d = on_disk(&n);
    common::parts::mbr_entry(&mut d, 446, 0, 0x07, 4096, 2048);
    let c = t.write("c.img", &d);
    assert_eq!(state(&a, &c, Value::Null), ["new", "gone"]);
    assert_eq!(state(&a, &c, json!(1)), ["new"]);
    // the answer has a limit for its rows and none for its numbers
    let r = ask("image_diff", json!({"old": {"path": t.write("x.img", &f), "format": "raw"}, "new": {"path": t.write("y.img", &fat::build(16).data), "format": "raw"}, "most": 0}));
    assert_eq!((r.rows.len(), r.done()["changed"].as_u64()), (0, Some(0)));
    assert_eq!(ask("image_diff", json!({"old": {"path": a}, "new": {"path": b}, "part": 9})).code(), "protocol");
}

/// A disc of Windows: the files are in UDF.
#[test]
fn a_disc_with_udf() {
    use std::io::Read;
    let data = |name: &str| {
        let mut out = Vec::new();
        let f = std::fs::File::open(format!("{}/tests/data/{name}.gz", env!("CARGO_MANIFEST_DIR"))).unwrap();
        flate2::read::GzDecoder::new(f).read_to_end(&mut out).unwrap();
        out
    };
    let mut d = data("media_udf102.iso");
    let t = Tmp::new();
    let a = t.write("a.iso", &d);
    let at = find(&d, &data("media_plain.bin")[..64]);
    d[at] ^= 1;
    let r = ask("image_diff", json!({"old": {"path": a}, "new": {"path": t.write("b.iso", &d)}}));
    assert_eq!(r.done()["changed"], 1, "{:?} {}", r.rows, r.last);
    assert_eq!(r.rows[0]["path"], "/sources/install.bin");
}

/// A file that Linux made on NTFS can have a colon in its name: its changes count too.
#[test]
fn an_ntfs_file_with_a_colon() {
    let mut old = ntfs::build().data;
    let name = common::utf16("streams.txt");
    let at = find(&old, &name);
    old[at..at + name.len()].copy_from_slice(&common::utf16("streams:txt"));
    let mut new = old.clone();
    let r = record(&new, 33);
    let at = r + find(&new[r..r + 1024], &common::content(8, 50));
    new[at] ^= 1;
    for a in compare(&on_disk(&old), &on_disk(&new)) {
        assert!(rows(&a).iter().any(|r| r.0 == "changed" && r.1.ends_with("/streams:txt")), "{:?}", a.rows);
    }
}
