//! Chains of incremental images: each generation comes back byte for byte, also after a join, a rename, a stop and a fault.
mod chain_common;
mod common;
mod image_common;

use std::path::Path;

use chain_common::*;
use image_common::*;
use serde_json::{json, Value};

#[test]
fn ten_generations_come_back() {
    for (seed, password) in [(1, None), (2, None), (3, Some("open sesame"))] {
        let c = chain(seed, 10, 14, password);
        c.all_good();
        let full = std::fs::metadata(c.t.path("g0.cqimg")).unwrap().len();
        for (i, (name, want)) in c.made.iter().enumerate() {
            assert_eq!(ask("image_verify", json!({"image": c.image(name)})).done()["result"], "ok");
            let info = ask("image_info", json!({"image": c.image(name)}));
            let chain = info.done()["chain"].as_array().unwrap();
            assert_eq!(chain.len(), i + 1);
            assert_eq!((chain[0]["file"].as_str(), chain[i]["file"].as_str()), (Some(name.as_str()), Some("g0.cqimg")));
            assert_eq!(info.done()["kind"], if i == 0 { "full" } else { "incremental" });
            // a restore into a file
            let out = c.t.path("out.img");
            ask("image_make", json!({"source": c.image(name), "target": {"path": out}, "mode": "all"})).done();
            assert!(std::fs::read(&out).unwrap() == *want, "{name}");
            let compare = ask("image_compare", json!({"image": c.image(name), "source": {"path": out}}));
            assert_eq!(compare.done()["same"], true);
            std::fs::remove_file(out).unwrap();
        }
        let small = std::fs::metadata(c.t.path("g1.cqimg")).unwrap().len();
        assert!(small < full, "{small} {full}");
    }
}

#[test]
fn a_differential_image_needs_only_the_full_one() {
    let mut c = chain(4, 3, 10, None);
    c.disk[5 * MIB] ^= 1;
    let mut a = c.args("d.cqimg", Some("g3.cqimg"), 0);
    a["base_kind"] = json!("full");
    let done = ask("image_make", a).done().clone();
    assert_eq!(done["parent"], "g0.cqimg");
    for i in 1..=3 {
        std::fs::remove_file(c.t.path(&format!("g{i}.cqimg"))).unwrap();
    }
    let disk = c.disk.clone();
    c.good("d.cqimg", &disk);
}

#[test]
fn an_image_in_parts_and_no_change() {
    let mut c = Chain::new(5, 9, Some("pw"));
    c.make("a.cqimg", None, 700_000);
    let done = c.make("b.cqimg", Some("a.cqimg"), 0);
    assert_eq!(done["unchanged"].as_u64().unwrap() as usize, c.disk.len(), "{done}");
    assert!(done["file_size"].as_u64().unwrap() < 16384, "{done}");
    c.disk[3 * MIB..6 * MIB].fill(7);
    c.make("c.cqimg", Some("b.cqimg"), 65536);
    c.all_good();
    std::fs::remove_file(c.t.path("a.cqimg.003")).unwrap();
    assert_eq!(ask("image_verify", json!({"image": c.image("c.cqimg")})).code(), "damaged");
}

#[test]
fn a_parent_is_found_after_a_rename() {
    let c = chain(6, 3, 8, None);
    let rename = |a: &str, b: &str| std::fs::rename(c.t.path(a), c.t.path(b)).unwrap();
    rename("g0.cqimg", "Holiday (1).cqimg");
    rename("g2.cqimg", "g0.cqimg");
    c.good("g3.cqimg", &c.made[3].1);
    c.good("g0.cqimg", &c.made[2].1);
    // the parent is not there: the text has its name
    rename("g1.cqimg", "g1.bak");
    let a = ask("image_info", json!({"image": c.image("g3.cqimg")}));
    assert_eq!(a.code(), "parent_gone");
    assert!(a.last["message"].as_str().unwrap().contains("g1.cqimg"), "{}", a.last);
    // another image has the name
    std::fs::copy(c.t.path("g0.cqimg"), c.t.path("g1.cqimg")).unwrap();
    assert_eq!(ask("image_verify", json!({"image": c.image("g3.cqimg")})).code(), "parent_gone");
    std::fs::remove_file(c.t.path("g1.cqimg")).unwrap();
    rename("g1.bak", "g1.cqimg");
    c.good("g3.cqimg", &c.made[3].1);
}

#[test]
fn a_changed_parent_and_a_loop() {
    let c = chain(7, 2, 8, None);
    let keep = std::fs::read(c.t.path("g1.cqimg")).unwrap();
    // the same UUID and a right checksum, but another time
    forge(&c.t.path("g1.cqimg"), |d| d[80] ^= 1);
    let a = ask("image_verify", json!({"image": c.image("g2.cqimg")}));
    assert_eq!(a.code(), "parent_changed");
    assert!(a.last["message"].as_str().unwrap().contains("g1.cqimg"));
    // an image that names itself, and two that name each other: the digest can't be right in both
    forge(&c.t.path("g1.cqimg"), |d| d.copy_within(32..48, 48));
    assert_eq!(ask("image_verify", json!({"image": c.image("g1.cqimg")})).code(), "damaged");
    std::fs::write(c.t.path("g1.cqimg"), keep).unwrap();
    let two = std::fs::read(c.t.path("g2.cqimg")).unwrap();
    forge(&c.t.path("g1.cqimg"), |d| {
        d[48..64].copy_from_slice(&two[32..48]);
        d[148..180].copy_from_slice(conqueror_disk::image::chain::head(Path::new(&c.t.path("g2.cqimg"))).unwrap().digest.as_slice());
        d[180..182].copy_from_slice(&8u16.to_le_bytes());
        d[182..190].copy_from_slice(b"g2.cqimg");
    });
    assert!(["parent_changed", "damaged"].contains(&ask("image_verify", json!({"image": c.image("g1.cqimg")})).code()));
}

#[test]
fn a_chain_has_a_limit() {
    let mut c = Chain::new(8, 3, None);
    c.make("c000.cqimg", None, 0);
    for i in 1..200 {
        c.disk[2 * MIB + i] ^= 1;
        c.make(&format!("c{i:03}.cqimg"), Some(&format!("c{:03}.cqimg", i - 1)), 0);
        c.made.truncate(1);
    }
    c.good("c199.cqimg", &c.disk);
    let info = ask("image_info", json!({"image": c.image("c199.cqimg")}));
    assert_eq!(info.done()["chain"].as_array().unwrap().len(), 200);
    let a = ask("image_make", c.args("c200.cqimg", Some("c199.cqimg"), 0));
    assert_eq!((a.code(), &a.rows[0]["reason"]), ("base", &json!("length")));
    // a join makes a short chain of it
    ask("image_join", json!({"image": c.image("c199.cqimg"), "target": {"path": c.t.path("all.cqimg")}})).done();
    c.good("all.cqimg", &c.disk);
    let a = ask("image_make", c.args("c200.cqimg", Some("all.cqimg"), 0));
    assert!(a.done()["unchanged"].as_u64().unwrap() > 0);
}

#[test]
fn a_source_that_does_not_fit() {
    let c = chain(9, 1, 8, None);
    let refused = |disk_now: Vec<u8>, sector: u32, reason: &str| {
        let raw = c.t.write("other.bin", &disk_now);
        let a = ask("image_make", json!({"source": disk(&raw, sector), "target": {"path": c.t.path("x.cqimg")}, "base": c.t.path("g1.cqimg")}));
        assert_eq!((a.code(), &a.rows[0]["reason"]), ("base", &json!(reason)), "{}", a.last);
        assert!(!Path::new(&c.t.path("x.cqimg")).exists());
    };
    let mut d = c.disk.clone();
    d.extend([0; 512]);
    refused(d, 512, "size");
    refused(c.disk.clone(), 4096, "sector");
    let mut d = c.disk.clone();
    d[440] ^= 1;
    refused(d, 512, "identity");
    let mut d = c.disk.clone();
    common::parts::mbr_entry(&mut d, 462, 0, 0x83, 2048 * 5, 2048);
    refused(d, 512, "layout");
    // the base is no Conqueror image, is in another folder, or has no password
    let a = |base: &str, target: &str, password: Value| {
        let raw = c.t.write("other.bin", &c.disk);
        let a = ask("image_make", json!({"source": disk(&raw, 512), "target": {"path": c.t.path(target), "password": password}, "base": c.t.path(base)}));
        assert_eq!(a.code(), "base", "{}", a.last);
        a.rows[0]["reason"].as_str().unwrap().to_string()
    };
    std::fs::write(c.t.path("raw.img"), &c.disk).unwrap();
    std::fs::create_dir(c.t.path("sub")).unwrap();
    assert_eq!(a("raw.img", "x.cqimg", Value::Null), "format");
    assert_eq!(a("g1.cqimg", "sub/x.cqimg", Value::Null), "folder");
    assert_eq!(a("g1.cqimg", "x.cqimg", json!("pw")), "password");
    let p = chain(9, 1, 5, Some("one"));
    let mut args = p.args("x.cqimg", Some("g1.cqimg"), 0);
    args["target"]["password"] = json!("two");
    assert_eq!(ask("image_make", args).code(), "password");
}

#[test]
fn joins_keep_each_later_image() {
    for password in [None, Some("secret")] {
        let mut c = chain(10, 6, 12, password);
        let path = |n: &str| c.t.path(n);
        let before: Vec<Vec<u8>> = (0..=6).map(|i| std::fs::read(path(&format!("g{i}.cqimg"))).unwrap()).collect();
        // a middle part: 3 and 4 become one image that needs 2
        let a = ask("image_join", json!({"image": c.image("g4.cqimg"), "from": path("g3.cqimg"), "target": {"path": path("m.cqimg")}}));
        assert_eq!((a.done()["parent"].as_str(), a.done()["joined"].as_array().unwrap().len()), (Some("g2.cqimg"), 2));
        // a full image from 0 to 2
        let a = ask("image_join", json!({"image": c.image("g2.cqimg"), "target": {"path": path("f.cqimg"), "part_size": 1 << 20}}));
        assert_eq!((a.done()["parent"].as_str(), a.done()["joined"].as_array().unwrap().len()), (None, 3));
        for (i, b) in before.iter().enumerate() {
            assert!(std::fs::read(path(&format!("g{i}.cqimg"))).unwrap() == *b, "a join changed g{i}");
        }
        for i in 0..5 {
            std::fs::remove_file(path(&format!("g{i}.cqimg"))).unwrap();
        }
        c.good("f.cqimg", &c.made[2].1);
        c.good("m.cqimg", &c.made[4].1);
        c.good("g5.cqimg", &c.made[5].1);
        c.good("g6.cqimg", &c.made[6].1);
        // a joined image has the time of its last one, and a second join still stands for the first ones
        let time = |n: &str| ask("image_info", json!({"image": c.image(n)})).done()["time"].clone();
        assert!(time("f.cqimg").as_i64() < time("m.cqimg").as_i64() && time("m.cqimg").as_i64() < time("g5.cqimg").as_i64());
        ask("image_join", json!({"image": c.image("m.cqimg"), "target": {"path": path("n.cqimg")}})).done();
        std::fs::remove_file(path("m.cqimg")).unwrap();
        c.good("g6.cqimg", &c.made[6].1);
        // an old parent without its own parents: the joined image takes its place
        std::fs::write(path("g4.cqimg"), &before[4]).unwrap();
        c.good("g6.cqimg", &c.made[6].1);
        std::fs::remove_file(path("g4.cqimg")).unwrap();
        // the chain goes on after a join
        c.disk[7 * MIB] ^= 9;
        c.make("g7.cqimg", Some("g6.cqimg"), 0);
        c.good("g7.cqimg", &c.disk);
        assert_eq!(ask("image_verify", json!({"image": c.image("g7.cqimg")})).done()["result"], "ok");
        // one image is no join, and an image that needs an earlier one stays in the folder
        assert_eq!(ask("image_join", json!({"image": c.image("n.cqimg"), "target": {"path": c.t.path("z.cqimg")}})).code(), "protocol");
        std::fs::create_dir(c.t.path("sub")).unwrap();
        let a = ask("image_join", json!({"image": c.image("g6.cqimg"), "from": c.t.path("g5.cqimg"), "target": {"path": c.t.path("sub/z.cqimg")}}));
        assert_eq!(a.code(), "protocol");
    }
}

#[test]
fn a_stop_leaves_the_chain_as_it_was() {
    let mut c = chain(11, 3, 40, None);
    c.disk[9 * MIB..12 * MIB].fill(3);
    let make = c.args("new.cqimg", Some("g3.cqimg"), 0);
    let join = json!({"image": c.image("g3.cqimg"), "target": {"path": c.t.path("new.cqimg")}});
    let before = files_of(&c.t);
    let mut rng = Rng(8);
    let (mut stopped, mut done) = (0, 0);
    for n in 0..40 {
        let (op, args) = if n % 2 == 0 { ("image_make", &make) } else { ("image_join", &join) };
        let s = Server::start(true);
        s.send(json!({"v": 1, "id": 1, "req": "read", "op": op, "args": args}));
        std::thread::sleep(std::time::Duration::from_millis(rng.below(if n % 2 == 0 { 60 } else { 90 })));
        s.send(json!({"v": 1, "id": 1, "req": "read_stop"}));
        loop {
            let e = s.events.recv().unwrap();
            match e["event"].as_str().unwrap() {
                "stopped" => stopped += 1,
                "done" => {
                    done += 1;
                    std::fs::remove_file(c.t.path("new.cqimg")).unwrap();
                }
                "error" => panic!("{e}"),
                _ => continue,
            }
            break;
        }
        assert!(files_of(&c.t) == before, "{op} {n}");
    }
    eprintln!("{stopped} stops, {done} complete");
    assert!(stopped > 5);
    c.all_good();
}

#[test]
fn a_changed_byte_in_each_file_is_found() {
    let c = chain(12, 4, 8, None);
    let mut rng = Rng(21);
    let all: Vec<Vec<u8>> = (0..=4).map(|i| std::fs::read(c.t.path(&format!("g{i}.cqimg"))).unwrap()).collect();
    for (i, data) in all.iter().enumerate() {
        let path = c.t.path(&format!("g{i}.cqimg"));
        for _ in 0..60 {
            let mut d = data.clone();
            let at = rng.below(d.len() as u64) as usize;
            d[at] ^= 1 << rng.below(8);
            std::fs::write(&path, d).unwrap();
            let own = ask("image_verify", json!({"image": c.image(&format!("g{i}.cqimg"))}));
            assert!(own.last["event"] == "error" || own.last["result"] == "damaged", "g{i} at {at}: {}", own.last);
            // a later image finds it too, or it does not need that block. Then its bytes are right.
            let last = ask("image_verify", json!({"image": c.image("g4.cqimg")}));
            if last.last["result"] == "ok" {
                c.good("g4.cqimg", &c.made[4].1);
            } else if last.last["result"] == "damaged" && i < 4 {
                assert!(last.rows.iter().all(|r| r["file"] == format!("g{i}.cqimg")), "{:?}", last.rows);
            }
        }
        std::fs::write(&path, data).unwrap();
    }
    c.all_good();
}

#[test]
fn files_come_out_of_an_incremental_image() {
    let t = Tmp::new();
    let ntfs = common::ntfs::build();
    let mut d = vec![0; MIB];
    d[510..512].copy_from_slice(&[0x55, 0xAA]);
    common::parts::mbr_entry(&mut d, 446, 0, 0x07, 2048, (ntfs.data.len() / 512) as u32);
    d.extend(&ntfs.data);
    let raw = t.write("disk.bin", &d);
    ask("image_make", json!({"source": disk(&raw, 512), "target": {"path": t.path("a.cqimg")}})).done();
    let done = ask("image_make", json!({"source": disk(&raw, 512), "target": {"path": t.path("b.cqimg")}, "base": t.path("a.cqimg")}));
    assert!(done.done()["unchanged"].as_u64().unwrap() > 0);
    std::fs::create_dir(t.path("out")).unwrap();
    let a = ask("image_extract", json!({"image": {"path": t.path("b.cqimg")}, "part": 1, "items": ["/"], "folder": t.path("out")}));
    assert_eq!(a.done()["failed"], 0);
    for (path, data) in ntfs.files.iter().filter(|f| !f.0.contains(':')) {
        assert_eq!(&std::fs::read(Path::new(&t.path("out")).join(path.trim_start_matches('/'))).unwrap(), data, "{path}");
    }
}

/// Hostile numbers in the header and the trailer with right checksums: no panic, and never wrong bytes without an error.
#[test]
fn hostile_headers_of_an_incremental_image() {
    let c = chain(13, 2, 6, None);
    let mut rng = Rng(55);
    for name in ["g1.cqimg", "g2.cqimg"] {
        let data = std::fs::read(c.t.path(name)).unwrap();
        let mut opened = 0;
        for _ in 0..500 {
            let mut d = data.clone();
            for _ in 0..1 + rng.below(3) {
                let len = d.len();
                let at = match rng.below(3) {
                    0 => rng.below(200),
                    1 => rng.below(2800),
                    _ => len as u64 - 512 + rng.below(116),
                } as usize;
                let (value, many) = ([0, 1, 0xFF, 0x80, rng.next() as u8][rng.below(5) as usize], [1, 2, 4, 8][rng.below(4) as usize]);
                d.iter_mut().skip(at).take(many).for_each(|b| *b = value);
            }
            let end = d.len() - 512;
            for (from, to) in [(0, 4096), (end, end + 512)] {
                let crc = conqueror_disk::table::crc32(&d[from..to - 4]);
                d[to - 4..to].copy_from_slice(&crc.to_le_bytes());
            }
            std::fs::write(c.t.path(name), &d).unwrap();
            for open in ["g1.cqimg", "g2.cqimg"] {
                let spec = conqueror_disk::image::Spec { path: c.t.path(open).into(), format: None, password: None };
                let Ok(image) = conqueror_disk::image::open(&spec, false) else { continue };
                opened += 1;
                let want = &c.made[if open == "g1.cqimg" { 1 } else { 2 }].1;
                let mut have = vec![0; want.len()];
                if image.size() == want.len() as u64 && image.read_at(0, &mut have).is_ok() {
                    assert!(have == *want, "wrong bytes without an error");
                }
            }
        }
        assert!(opened > 0);
        std::fs::write(c.t.path(name), data).unwrap();
    }
}
