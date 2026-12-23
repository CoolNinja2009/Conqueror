//! ConquerorDiskWrite with the images of the image engine: what `image_make` saves comes back to a disk.
#![cfg(feature = "write")]
mod common;
mod image_common;
mod write_common;

use image_common::{ask, disk, Tmp};
use serde_json::{json, Value};
use write_common::*;

/// A source disk, its images in each format, and a dirty target.
fn made(t: &Tmp, name: &str, mode: &str, password: Option<&str>) -> Value {
    let raw = t.write("source.img", &source_disk());
    let mut target = json!({"path": t.path(name)});
    let mut image = json!({"path": t.path(name)});
    if let Some(p) = password {
        (target["password"], image["password"]) = (p.into(), p.into());
    }
    let answer = ask("image_make", json!({"source": disk(&raw, 512), "target": target, "mode": mode}));
    answer.done();
    image
}

fn fake(target_mib: u64) -> Fake {
    let f = Fake::default();
    f.add("source", source_disk(), 512);
    f.add("target", dirt(target_mib * MIB), 512);
    f
}

fn same_files(f: &Fake) {
    let (a, b) = (f.data("source"), f.data("target"));
    let (pa, pb) = (partitions(&a, 512), partitions(&b, 512));
    assert_eq!(pa.len(), pb.len());
    for (x, y) in pa.iter().zip(&pb).take(2) {
        assert_eq!(files(&a, x.0, x.1), files(&b, y.0, y.1));
    }
}

#[test]
fn each_format_comes_back() {
    let t = Tmp::new();
    for (name, mode, password) in [("a.cqimg", "used", None), ("b.cqimg", "all", None), ("c.cqimg", "used", Some("correct horse")), ("d.vhdx", "used", None), ("e.vhd", "all", None), ("f.img", "all", None)] {
        let image = made(&t, name, mode, password);
        for (mib, used) in [(32, "used"), (48, "used"), (32, "all")] {
            let f = fake(mib);
            let done = f.apply(json!({"op": "restore", "source": {"image": image}, "targets": [f.request_disk("target")], "options": {"mode": used}}));
            assert_eq!((done["event"].as_str(), done["checked"].as_bool()), (Some("done"), Some(true)), "{name} {mib} {used}: {done}");
            same_files(&f);
        }
    }
}

#[test]
fn a_wrong_password_changes_nothing() {
    let t = Tmp::new();
    let mut image = made(&t, "a.cqimg", "used", Some("one"));
    let f = fake(32);
    let before = f.data("target");
    for password in [json!("two"), Value::Null] {
        image["password"] = password;
        if image["password"].is_null() {
            image.as_object_mut().unwrap().remove("password");
        }
        let plan = f.plan(json!({"op": "restore", "source": {"image": image}, "targets": [f.request_disk("target")]}));
        assert_eq!((plan["event"].as_str(), plan["code"].as_str()), (Some("error"), Some("password")), "{plan}");
    }
    assert!(before == f.data("target"));
}

#[test]
fn an_image_on_the_target() {
    let t = Tmp::new();
    let image = made(&t, "a.cqimg", "used", None);
    let f = fake(48);
    let refused = |plan: &Value| plan["checks"].as_array().unwrap().iter().any(|c| c["id"] == "image_here" && c["status"] == "fail");
    let request = |op: &str, parts: Value| {
        let mut r = json!({"op": op, "source": {"image": image}, "targets": [f.request_disk("target")]});
        if !parts.is_null() {
            r["parts"] = parts;
        }
        r
    };
    assert!(!refused(&f.plan(request("restore", Value::Null))));
    f.holds.lock().unwrap().push((40 * MIB, 4 * MIB));
    let plan = f.plan(request("restore", Value::Null));
    assert!(refused(&plan) && plan["can_apply"] == false, "{plan}");
    // a comparison writes nothing
    assert!(!refused(&f.plan(request("compare", Value::Null))));
    // one partition can come from an image on another partition of the disk
    let first = partitions(&f.data("source"), 512)[0];
    f.add("target", source_disk(), 512);
    f.holds.lock().unwrap()[0] = (first.0, first.1);
    let plan = f.plan(request("restore_part", json!([{"from": 1, "start": first.0, "length": first.1}])));
    assert!(refused(&plan), "{plan}");
    f.holds.lock().unwrap()[0] = (first.0 + first.1, MIB);
    let plan = f.plan(request("restore_part", json!([{"from": 1, "start": first.0, "length": first.1}])));
    assert!(!refused(&plan), "{plan}");
}

/// A restore from a chain with `delta`: only the blocks that the target does not have are written, and the disk is right.
#[test]
fn only_the_changed_blocks_of_a_chain_come_back() {
    for password in [None, Some("pass")] {
        let t = Tmp::new();
        let mut now = source_disk();
        let parts = partitions(&now, 512);
        let mut rng = common::Rng(31);
        let mut times = vec![now.clone()];
        let image = |i: usize| json!({"path": t.path(&format!("g{i}.cqimg")), "password": password});
        for i in 0..5 {
            if i > 0 {
                // new bytes in the partition without a file system, and in a file of the first one
                for _ in 0..3 {
                    let at = (parts[2].0 + rng.below(parts[2].1 - 5000)) as usize;
                    now[at..at + 5000].iter_mut().for_each(|b| *b = rng.next() as u8);
                }
                times.push(now.clone());
            }
            let raw = t.write("source.img", &now);
            let mut args = json!({"source": disk(&raw, 512), "target": image(i), "mode": "all"});
            if i > 0 {
                args["base"] = json!(t.path(&format!("g{}.cqimg", i - 1)));
            }
            ask("image_make", args).done();
        }
        let f = fake(32);
        let restore = |i: usize, delta: bool| {
            let done = f.apply(json!({"op": "restore", "source": {"image": image(i)}, "targets": [f.request_disk("target")], "options": {"mode": "all", "delta": delta}}));
            assert_eq!((done["event"].as_str(), done["checked"].as_bool()), (Some("done"), Some(true)), "{done}");
            let have = f.data("target");
            for (p, q) in parts.iter().zip(partitions(&have, 512)) {
                assert!(times[i][p.0 as usize..(p.0 + p.1) as usize] == have[q.0 as usize..(q.0 + p.1) as usize], "generation {i}, the partition at {}", p.0);
            }
            done["written"].as_u64().unwrap()
        };
        let all = restore(0, false);
        // forward to the newest one, back to an old one, and the same one again
        for (i, blocks) in [(4, 2), (1, 2), (2, 2), (2, 0)] {
            let n = restore(i, true);
            eprintln!("generation {i}: {n} of {all} bytes");
            assert!(n <= blocks * MIB + 3 * 128 * 1024 && n < all, "generation {i}: {n} of {all}");
        }
        // a stop in the middle, then the same restore again
        let mut f = fake(32);
        f.faults.lock().unwrap().stop_at = Some(9);
        let request = json!({"op": "restore", "source": {"image": image(3)}, "targets": [f.request_disk("target")], "options": {"mode": "all"}});
        assert_ne!(f.apply(request)["event"], "done");
        f.again();
        let done = f.apply(json!({"op": "restore", "source": {"image": image(3)}, "targets": [f.request_disk("target")], "options": {"mode": "all", "delta": true}}));
        assert_eq!(done["event"], "done", "{done}");
        let (p, have) = (parts[2], f.data("target"));
        let q = partitions(&have, 512)[2];
        assert!(times[3][p.0 as usize..(p.0 + p.1) as usize] == have[q.0 as usize..(q.0 + p.1) as usize]);
        // a chain with a missing image changes nothing on the target
        std::fs::remove_file(t.path("g1.cqimg")).unwrap();
        let before = f.data("target");
        let plan = f.plan(json!({"op": "restore", "source": {"image": image(3)}, "targets": [f.request_disk("target")]}));
        assert_eq!((plan["event"].as_str(), plan["code"].as_str()), (Some("error"), Some("parent_gone")), "{plan}");
        assert!(before == f.data("target"));
    }
}

/// A restore from a format of another program is not possible: the user converts the image first.
#[test]
fn a_foreign_image_needs_a_conversion() {
    let t = Tmp::new();
    let f = fake(32);
    for (name, head) in [("a.vdi", [&[0; 64][..], &0xBEDA_107Fu32.to_le_bytes()].concat()), ("a.E01", b"EVF\x09\x0d\x0a\xff\x00\x01\x01\x00\x00\x00".to_vec())] {
        let mut d = head;
        d.resize(4096, 0);
        let p = t.write(name, &d);
        let plan = f.plan(json!({"op": "restore", "source": {"image": {"path": p}}, "targets": [f.request_disk("target")]}));
        assert_eq!((plan["event"].as_str(), plan["code"].as_str()), (Some("error"), Some("unsupported")), "{plan}");
    }
}
