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
