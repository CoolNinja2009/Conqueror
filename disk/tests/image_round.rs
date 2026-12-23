//! Each format that Conqueror writes: make, read back, verify, compare, convert.
mod image_common;

use image_common::*;
use serde_json::{json, Value};

/// Makes the image and checks what it gives back.
fn round(t: &Tmp, data: &[u8], sector: u32, name: &str, target: Value) -> Value {
    let raw = t.write("source.bin", data);
    let out = t.path(name);
    let mut target = target;
    target["path"] = json!(out);
    let made = ask("image_make", json!({"source": disk(&raw, sector), "target": target, "mode": "all", "check": true}));
    let done = made.done().clone();
    assert_eq!(done["written"], true);
    assert_eq!(done["checked"], true);
    assert_eq!(done["size"].as_u64().unwrap(), data.len() as u64);
    let password = target["password"].as_str();
    let back = read_image(&out, password);
    assert_eq!(&back[..data.len()], data, "{name}");
    assert!(back[data.len()..].iter().all(|c| *c == 0), "{name}: the end of a virtual disk is zeros");
    let image = json!({"path": out, "password": password});
    let verify = ask("image_verify", json!({"image": image}));
    assert_eq!(verify.done()["result"], "ok", "{name}");
    let compare = ask("image_compare", json!({"image": image, "source": disk(&raw, sector)}));
    // a virtual disk has whole sectors: a source of another size differs at the end only
    if data.len().is_multiple_of(sector.max(512) as usize) || !(name.ends_with("vhd") || name.ends_with("vhdx")) {
        assert_eq!(compare.done()["same"], true, "{name}: {:?}", compare.rows);
    }
    let info = ask("image_info", json!({"image": image}));
    assert_eq!(info.done()["sector"].as_u64().unwrap(), u64::from(if name.ends_with("vhd") || name.ends_with(".img") { 512 } else { sector }));
    done
}

#[test]
fn cqimg_round_trips() {
    let sizes = [1, 4096, (1 << 20) - 512, 3 << 20, (5 << 20) + 777];
    for (i, size) in sizes.into_iter().enumerate() {
        let data = content(i as u64 + 1, size);
        let t = Tmp::new();
        round(&t, &data, 512, "a.cqimg", json!({"level": 3}));
    }
    let data = content(9, (9 << 20) + 4096);
    for level in [0, 1, 19] {
        let t = Tmp::new();
        let done = round(&t, &data, 4096, "a.cqimg", json!({"level": level}));
        assert_eq!(done["parts"], 1);
    }
}

#[test]
fn cqimg_parts_and_password() {
    let data = content(3, (6 << 20) + 100);
    for password in [None, Some("open sesame")] {
        let t = Tmp::new();
        let done = round(&t, &data, 512, "a.cqimg", json!({"part_size": 300_000, "password": password, "level": 1}));
        let parts = done["parts"].as_u64().unwrap();
        assert!(parts > 3, "{parts}");
        assert_eq!(t.names().len() as u64, parts + 1);
        assert!(t.names().iter().any(|n| n == "a.cqimg.002"));
        let total: u64 = t.names().iter().filter(|n| n.starts_with("a.")).map(|n| std::fs::metadata(t.path(n)).unwrap().len()).sum();
        assert_eq!(done["file_size"].as_u64().unwrap(), total);
    }
    let t = Tmp::new();
    round(&t, &data, 512, "a.cqimg", json!({"password": "p", "level": 0}));
    let bytes = std::fs::read(t.path("a.cqimg")).unwrap();
    assert!(!bytes.windows(20).any(|w| w == b"Conqueror Conqueror "), "the content is not in the clear");
}

#[test]
fn same_content_same_hash() {
    let data = content(4, (3 << 20) + 5);
    let t = Tmp::new();
    let a = round(&t, &data, 512, "a.cqimg", json!({"level": 5}))["hash"].clone();
    let b = round(&t, &data, 512, "b.img", json!({}))["hash"].clone();
    assert_eq!(a, b);
}

#[test]
fn raw_vhd_and_vhdx_round_trips() {
    for (i, size) in [512, 1 << 20, (2 << 20) + 512, (7 << 20) - 512].into_iter().enumerate() {
        let data = content(20 + i as u64, size);
        for (name, sector) in [("a.img", 512), ("a.vhd", 512), ("a.vhdx", 512), ("b.vhdx", 4096)] {
            if size % sector as usize != 0 {
                continue;
            }
            for kind in ["dynamic", "fixed"] {
                let t = Tmp::new();
                round(&t, &data, sector, name, json!({"kind": kind}));
                let info = ask("image_info", json!({"image": {"path": t.path(name)}}));
                if !name.ends_with(".img") {
                    assert_eq!(info.done()["kind"], kind);
                }
            }
        }
    }
    let t = Tmp::new();
    round(&t, &content(31, 100_001), 512, "odd.vhdx", json!({}));
    let raw = t.write("s", &[0; 8192]);
    let no = ask("image_make", json!({"source": disk(&raw, 4096), "target": {"path": t.path("x.vhd")}, "mode": "all"}));
    assert_eq!(no.code(), "unsupported");
}

#[test]
fn a_dynamic_disk_leaves_zeros_out() {
    let mut data = vec![0; 40 << 20];
    data[17 << 20] = 1;
    let t = Tmp::new();
    for name in ["a.vhd", "a.vhdx", "a.cqimg"] {
        let done = round(&t, &data, 512, name, json!({}));
        assert!(done["file_size"].as_u64().unwrap() < 9 << 20, "{name}: {done}");
    }
}

#[test]
fn convert_from_one_format_to_the_next() {
    let data = content(5, 5 << 20);
    let t = Tmp::new();
    round(&t, &data, 512, "a.vhdx", json!({}));
    let mut from = "a.vhdx".to_string();
    for to in ["b.cqimg", "c.vhd", "d.img", "e.vhdx"] {
        let made = ask("image_make", json!({"source": {"path": t.path(&from)}, "target": {"path": t.path(to)}, "mode": "all"}));
        assert_eq!(made.done()["checked"], true, "{to}");
        assert_eq!(read_image(&t.path(to), None), data, "{to}");
        from = to.to_string();
    }
}

#[test]
fn compare_shows_the_different_ranges() {
    let data = content(6, 3 << 20);
    let t = Tmp::new();
    round(&t, &data, 512, "a.cqimg", json!({}));
    let mut other = data.clone();
    other[1000] ^= 1;
    other[(2 << 20) + 5] ^= 1;
    other.extend([1; 700]);
    let changed = t.write("other.bin", &other);
    let a = ask("image_compare", json!({"image": {"path": t.path("a.cqimg")}, "source": disk(&changed, 512)}));
    assert_eq!(a.done()["same"], false);
    assert_eq!(a.done()["different"], 512 + 512 + 700);
    let ranges: Vec<(u64, u64)> = a.rows.iter().map(|r| (r["offset"].as_u64().unwrap(), r["length"].as_u64().unwrap())).collect();
    assert_eq!(ranges, [(512, 512), (2 << 20, 512), (3 << 20, 700)]);
}

#[test]
fn new_disks_grow_and_compact() {
    let t = Tmp::new();
    for (name, format) in [("a.vhd", "vhd"), ("a.vhdx", "vhdx"), ("b.vhd", "vhd"), ("b.vhdx", "vhdx")] {
        let kind = if name.starts_with('a') { "dynamic" } else { "fixed" };
        let path = t.path(name);
        ask("vdisk_new", json!({"path": path, "format": format, "kind": kind, "size": 8 << 20})).done();
        assert_eq!(read_image(&path, None), vec![0; 8 << 20]);
        assert_eq!(ask("vdisk_new", json!({"path": path, "format": format, "kind": kind, "size": 8 << 20})).code(), "exists");
        // smaller and equal are not possible
        for size in [4u64 << 20, 8 << 20] {
            assert_eq!(ask("vdisk_resize", json!({"image": {"path": path}, "size": size})).code(), "unsupported");
        }
        // the table of a VHD gets longer above 8 MB (four blocks), and much longer at 3 GB
        let sizes: &[u64] = if kind == "dynamic" { &[10 << 20, 3 << 30] } else { &[10 << 20, 20 << 20] };
        for &size in sizes {
            ask("vdisk_resize", json!({"image": {"path": path}, "size": size})).done();
            let info = ask("image_info", json!({"image": {"path": path}}));
            assert_eq!(info.done()["size"], size, "{name}");
            assert_eq!(ask("image_verify", json!({"image": {"path": path}})).done()["result"], "ok", "{name} {size}");
        }
    }
    // the content stays when the disk gets larger
    let data = content(7, 6 << 20);
    for name in ["c.vhd", "c.vhdx"] {
        for kind in ["dynamic", "fixed"] {
            let t = Tmp::new();
            round(&t, &data, 512, name, json!({"kind": kind}));
            let path = t.path(name);
            ask("vdisk_resize", json!({"image": {"path": path}, "size": 900u64 << 20})).done();
            let back = read_image(&path, None);
            assert_eq!(back.len(), 900 << 20);
            assert_eq!(&back[..data.len()], &data[..], "{name} {kind}");
            assert!(back[data.len()..].iter().all(|c| *c == 0), "{name} {kind}");
            let small = format!("small-{name}");
            let done = ask("vdisk_compact", json!({"image": {"path": path}, "target": t.path(&small), "check": true}));
            assert!(done.done()["after"].as_u64().unwrap() < 12 << 20, "{}", done.last);
            assert_eq!(read_image(&t.path(&small), None), back);
        }
    }
}

#[test]
fn a_raw_disk_of_a_new_name() {
    let t = Tmp::new();
    for (kind, name) in [("dynamic", "a.img"), ("fixed", "b.img")] {
        let done = ask("vdisk_new", json!({"path": t.path(name), "format": "raw", "kind": kind, "size": 1 << 20}));
        assert_eq!(done.done()["file_size"], 1 << 20);
    }
    assert_eq!(ask("vdisk_new", json!({"path": t.path("c"), "format": "qcow2", "kind": "fixed", "size": 1 << 20})).code(), "unsupported");
    assert_eq!(ask("vdisk_new", json!({"path": "relative.img", "format": "raw", "kind": "fixed", "size": 1 << 20})).code(), "protocol");
}

#[test]
fn serve_mode_has_three_operations_and_only_for_disks() {
    let t = Tmp::new();
    let raw = t.write("s", &content(8, 1 << 20));
    let out = t.path("a.cqimg");
    ask_in(false, "image_make", json!({"source": disk(&raw, 512), "target": {"path": out}, "mode": "all"})).done();
    ask_in(false, "image_info", json!({"image": {"path": out}})).done();
    assert_eq!(ask_in(false, "image_compare", json!({"image": {"path": out}, "source": disk(&raw, 512)})).done()["same"], true);
    let from_image = ask_in(false, "image_make", json!({"source": {"path": out}, "target": {"path": t.path("b.cqimg")}}));
    assert_eq!(from_image.code(), "protocol");
    for op in ["image_verify", "image_extract", "vdisk_new", "vdisk_resize", "iso_make"] {
        assert_eq!(ask_in(false, op, json!({})).code(), "protocol", "{op}");
    }
    // and the image mode has no reads of disks
    assert_eq!(ask("table", json!({})).code(), "protocol");
}

#[test]
fn pause_and_resume() {
    let t = Tmp::new();
    let raw = t.write("s", &content(10, 40 << 20));
    let s = Server::start(true);
    s.send(json!({"v": 1, "id": 1, "req": "read", "op": "image_make", "args": {"source": disk(&raw, 512), "target": {"path": t.path("a.cqimg"), "level": 19}, "mode": "all"}}));
    s.send(json!({"v": 1, "id": 1, "req": "read_say", "word": "pause"}));
    // nothing ends while it is paused
    let until = std::time::Instant::now() + std::time::Duration::from_millis(1500);
    while let Ok(e) = s.events.recv_timeout(until.saturating_duration_since(std::time::Instant::now())) {
        assert_eq!(e["event"], "progress", "{e}");
    }
    s.send(json!({"v": 1, "id": 1, "req": "read_say", "word": "resume"}));
    loop {
        let e = s.events.recv().unwrap();
        if e["event"] != "progress" {
            assert_eq!(e["event"], "done", "{e}");
            break;
        }
    }
}
