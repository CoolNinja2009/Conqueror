//! ConquerorDiskWrite: clone, restore, table_write and compare on disks in memory.
#![cfg(feature = "write")]
mod common;
mod write_common;

use serde_json::{json, Value};
use write_common::*;

fn fake(target_mib: u64) -> Fake {
    let f = Fake::default();
    f.add("source", source_disk(), 512);
    f.add("target", dirt(target_mib * MIB), 512);
    f
}

/// No byte of the target differs outside of what the plan permits: its partitions, and 1 MiB at both ends.
fn only_the_plan(before: &[u8], after: &[u8], plan: &Value) {
    let mut ok: Vec<(u64, u64)> = plan["parts"].as_array().unwrap().iter().map(|p| (p["start"].as_u64().unwrap(), p["length"].as_u64().unwrap())).collect();
    let size = before.len() as u64;
    ok.extend([(0, MIB), (size - MIB, MIB)]);
    for (i, (a, b)) in before.iter().zip(after).enumerate() {
        assert!(a == b || ok.iter().any(|r| i as u64 >= r.0 && (i as u64) < r.0 + r.1), "byte {i} changed outside of the plan");
    }
}

fn same_files(f: &Fake, source: &str, target: &str) {
    let (a, b) = (f.data(source), f.data(target));
    let (pa, pb) = (partitions(&a, 512), partitions(&b, 512));
    assert_eq!(pa.len(), pb.len());
    for (x, y) in pa.iter().zip(&pb).take(2) {
        assert_eq!(files(&a, x.0, x.1), files(&b, y.0, y.1));
    }
    // the unknown partition is copied byte for byte
    let (x, y) = (pa[2], pb[2]);
    assert!(a[x.0 as usize..(x.0 + x.1) as usize] == b[y.0 as usize..(y.0 + x.1) as usize]);
}

#[test]
fn clone_used_blocks_to_a_larger_disk() {
    let f = fake(64);
    let (source, before) = (f.data("source"), f.data("target"));
    let plan = f.plan(clone_request(&f, &["target"], json!({})));
    assert_eq!(plan["can_apply"], true, "{plan}");
    assert!(f.disk("target").lock().unwrap().writes.is_empty(), "a plan writes nothing");
    let done = f.apply(clone_request(&f, &["target"], json!({})));
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(done["checked"], true);
    assert_eq!(f.data("source"), source);
    same_files(&f, "source", "target");
    only_the_plan(&before, &f.data("target"), &plan);
    let t = f.data("target");
    assert!(has_table(&t, 512));
    // the backup is at the end of the target and both copies are good
    let dev = conqueror_disk::dev::MemDev(t, 512);
    let table = conqueror_disk::table::read(&dev);
    assert_eq!(table.differences(&dev), Vec::<String>::new());
    // compare tells that both sides are the same, and finds a change
    let mut compare = clone_request(&f, &["target"], json!({}));
    compare["op"] = json!("compare");
    let same = f.apply(compare.clone());
    assert_eq!(same["same"], true, "{same}");
    let at = partitions(&f.data("target"), 512)[2].0 + 5000;
    f.disk("target").lock().unwrap().data[at as usize] ^= 1;
    let other = f.apply(compare);
    assert_eq!((other["same"].as_bool(), other["different"].as_u64()), (Some(false), Some(512)), "{other}");
}

#[test]
fn clone_all_blocks_and_new_ids() {
    let f = fake(32);
    let done = f.apply(clone_request(&f, &["target"], json!({"mode": "all", "new_ids": true})));
    assert_eq!(done["event"], "done", "{done}");
    let (a, b) = (f.data("source"), f.data("target"));
    let (pa, pb) = (partitions(&a, 512), partitions(&b, 512));
    // FAT16: the serial number at 39 is new, all files are the same
    let at = |d: &[u8], p: (u64, u64)| d[p.0 as usize + 39..p.0 as usize + 43].to_vec();
    assert_ne!(at(&a, pa[0]), at(&b, pb[0]));
    assert_eq!(files(&a, pa[0].0, pa[0].1), files(&b, pb[0].0, pb[0].1));
    let dev = |d: Vec<u8>| conqueror_disk::dev::MemDev(d, 512);
    let (ta, tb) = (conqueror_disk::table::read(&dev(a)), conqueror_disk::table::read(&dev(b)));
    assert_ne!(ta.gpt().unwrap().header.disk_guid, tb.gpt().unwrap().header.disk_guid);
    assert_ne!(ta.gpt().unwrap().entries[0].guid, tb.gpt().unwrap().entries[0].guid);
}

#[test]
fn stop_and_power_loss_at_many_places_then_delta() {
    for op in ["stop", "die", "fail"] {
        let whole = fake(32);
        assert_eq!(whole.apply(clone_request(&whole, &["target"], json!({})))["event"], "done");
        let calls = whole.faults.lock().unwrap().calls;
        let mut rng = common::Rng(7);
        let mut places: Vec<usize> = (0..30).map(|_| 1 + rng.below(calls as u64) as usize).collect();
        places.extend([1, 2, calls - 1, calls - 2, calls - 4]);
        for place in places {
            let mut f = fake(32);
            let source = f.data("source");
            {
                let mut faults = f.faults.lock().unwrap();
                faults.seed = place as u64;
                match op {
                    "stop" => faults.stop_at = Some(place),
                    "die" => faults.die_at = Some(place),
                    _ => f.disk("target").lock().unwrap().fail_from = Some(place),
                }
            }
            let end = f.apply(clone_request(&f, &["target"], json!({})));
            assert_eq!(f.data("source"), source);
            let target = f.data("target");
            if end["event"] != "done" {
                // before the end there is no table, or the run was complete up to its last call
                let complete = target == whole.data("target");
                // only the last calls of a run can leave a table, and then the content is complete
                assert!(complete || !has_table(&target, 512) || place + 12 > calls, "{op} at {place} of {calls}: {end}");
                if !complete && has_table(&target, 512) {
                    same_files(&f, "source", "target");
                }
            }
            f.again();
            f.disk("target").lock().unwrap().fail_from = None;
            let done = f.apply(clone_request(&f, &["target"], json!({"delta": true})));
            assert_eq!(done["event"], "done", "{op} at {place}: {done}");
            assert!(f.data("target") == whole.data("target"), "{op} at {place}: not the same result");
        }
    }
}

#[test]
fn delta_writes_only_what_differs() {
    let f = fake(32);
    let first = f.apply(clone_request(&f, &["target"], json!({})));
    let again = f.apply(clone_request(&f, &["target"], json!({"delta": true})));
    // only the heads, which a run clears first
    assert!(again["written"].as_u64().unwrap() <= 3 * 128 * 1024 && first["written"].as_u64().unwrap() > MIB, "{again}");
}

#[test]
fn a_target_that_lies_fails_the_check() {
    let f = fake(32);
    f.disk("target").lock().unwrap().lies = vec![partitions(&f.data("source"), 512)[2].0 + 4096];
    let end = f.apply(clone_request(&f, &["target"], json!({})));
    assert_eq!((end["event"].as_str(), end["code"].as_str()), (Some("error"), Some("verify")), "{end}");
    assert!(!has_table(&f.data("target"), 512));
}

#[test]
fn bad_blocks_of_the_source() {
    let f = fake(32);
    let at = partitions(&f.data("source"), 512)[2].0 + 8192;
    f.disk("source").lock().unwrap().bad = vec![(at, 1024)];
    let end = f.apply(clone_request(&f, &["target"], json!({})));
    assert_eq!(end["code"], "read", "{end}");
    let done = f.apply(clone_request(&f, &["target"], json!({"skip_bad": true})));
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(done["bad"], json!([{"partition": 3, "offset": at, "length": 1024}]));
    assert_eq!(done["checked"], false);
    let t = f.data("target");
    assert!(t[at as usize..at as usize + 1024].iter().all(|b| *b == 0));
}

/// Two disks with one ID can't be connected at the same time.
#[test]
fn each_target_has_its_own_ids() {
    let f = fake(32);
    f.add("second", dirt(48 * MIB), 512);
    let ids = |name: &str| {
        let d = f.data(name);
        let entries = 2 * 512;
        let mut out: Vec<Vec<u8>> = vec![d[512 + 56..512 + 72].to_vec()];
        out.extend((0..3).map(|i| d[entries + i * 128 + 16..entries + i * 128 + 32].to_vec()));
        // the serial number of the FAT16
        let fat = partitions(&d, 512)[0].0 as usize;
        out.push(d[fat + 39..fat + 43].to_vec());
        out
    };
    let done = f.apply(clone_request(&f, &["target", "second"], json!({"new_ids": true})));
    assert_eq!(done["event"], "done", "{done}");
    let all = [ids("source"), ids("target"), ids("second")];
    for i in 0..all[0].len() {
        assert!(all[0][i] != all[1][i] && all[1][i] != all[2][i] && all[0][i] != all[2][i], "ID {i}: {all:?}");
    }
    same_files(&f, "source", "target");
    same_files(&f, "source", "second");
}

#[test]
fn two_targets_and_one_fails() {
    let f = fake(32);
    f.add("second", dirt(48 * MIB), 512);
    f.disk("second").lock().unwrap().fail_from = Some(9);
    let done = f.apply(clone_request(&f, &["target", "second"], json!({})));
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(done["targets"][0]["written"], true);
    assert_eq!(done["targets"][1]["written"], false);
    assert_eq!(done["checked"], false);
    same_files(&f, "source", "target");
    assert!(!has_table(&f.data("second"), 512));
}

#[test]
fn refusals_write_nothing() {
    let f = fake(32);
    f.add("small", dirt(8 * MIB), 512);
    f.add("big_sector", dirt(64 * MIB), 4096);
    let fails = |request: Value, id: &str| {
        let plan = f.plan(request);
        assert_eq!(plan["can_apply"], false, "{plan}");
        assert!(plan["checks"].as_array().unwrap().iter().any(|c| c["id"] == id && c["status"] == "fail"), "{id}: {plan}");
    };
    fails(clone_request(&f, &["small"], json!({})), "size");
    fails(clone_request(&f, &["source"], json!({})), "same_disk");
    fails(clone_request(&f, &["target", "target"], json!({})), "twice");
    fails(clone_request(&f, &["big_sector"], json!({})), "sector");
    for (id, set) in [("system_disk", 0), ("unique", 1), ("read_only", 2)] {
        let facts = f.disk("target").lock().unwrap().facts.clone();
        {
            let disk = f.disk("target");
            let mut d = disk.lock().unwrap();
            (d.facts.system, d.facts.twin, d.facts.read_only) = (set == 0, set == 1, set == 2);
        }
        fails(clone_request(&f, &["target"], json!({})), id);
        f.disk("target").lock().unwrap().facts = facts;
    }
    f.disk("source").lock().unwrap().facts.mounted = vec![conqueror_disk::write::dev::Mount { start: MIB, length: MIB, name: "busy".into() }];
    fails(clone_request(&f, &["target"], json!({})), "mounted");
    f.disk("source").lock().unwrap().facts.mounted.clear();

    // an identity that changed between plan and apply
    let mut request = clone_request(&f, &["target"], json!({}));
    request["v"] = json!(1);
    request["do"] = json!("apply");
    request["plan"] = f.plan(clone_request(&f, &["target"], json!({})))["plan"].clone();
    f.disk("target").lock().unwrap().data[0..512].fill(0);
    f.disk("target").lock().unwrap().data[510] = 0x55;
    let end = f.run(&request).pop().unwrap();
    assert_eq!(end["code"], "identity", "{end}");
    // another choice than the plan had
    let mut request = clone_request(&f, &["target"], json!({}));
    request["v"] = json!(1);
    request["do"] = json!("apply");
    request["plan"] = f.plan(clone_request(&f, &["target"], json!({})))["plan"].clone();
    request["options"] = json!({"new_ids": true});
    assert_eq!(f.run(&request).pop().unwrap()["code"], "changed");
    for name in ["source", "target", "small", "big_sector"] {
        assert!(f.disk(name).lock().unwrap().writes.is_empty(), "{name}");
    }
}

#[test]
fn layouts_grow_shrink_and_chosen_parts() {
    // grow: the middle partition gets the rest, the last one goes to the end
    let f = fake(64);
    let mut request = clone_request(&f, &["target"], json!({}));
    request["grow"] = json!(2);
    let plan = f.plan(request.clone());
    assert_eq!(f.apply(request)["event"], "done");
    let (pa, pb) = (partitions(&f.data("source"), 512), partitions(&f.data("target"), 512));
    assert!(pb[1].1 > pa[1].1 + 30 * MIB, "{pb:?}");
    assert_eq!(pb[2].0 + pb[2].1, 63 * MIB, "{plan}");
    same_files(&f, "source", "target");

    // parts: two partitions at chosen places
    let f = fake(64);
    let source = partitions(&f.data("source"), 512);
    let mut request = clone_request(&f, &["target"], json!({}));
    request["parts"] = json!([{"from": 3, "start": MIB, "length": 4 * MIB}, {"from": 1, "start": 8 * MIB, "length": source[0].1 + MIB}]);
    let done = f.apply(request);
    assert_eq!(done["event"], "done", "{done}");
    let t = f.data("target");
    assert_eq!(partitions(&t, 512).len(), 2);
    assert_eq!(files(&f.data("source"), source[0].0, source[0].1), files(&t, 8 * MIB, source[0].1 + MIB));

    // a FAT16 partition that becomes smaller keeps its files
    let fat = common::fat::build(16).data;
    let f = Fake::default();
    let size = (fat.len() as u64).div_ceil(MIB);
    f.add("source", gpt_disk(size + 4, 512, &[(1, size, &fat)]), 512);
    f.add("target", dirt((size + 4) * MIB), 512);
    let plan = f.plan(clone_request(&f, &["target"], json!({})));
    let min = plan["parts"][0]["min"].as_u64().unwrap();
    assert!(min < size * MIB, "{plan}");
    let length = min.div_ceil(MIB) * MIB;
    let mut request = clone_request(&f, &["target"], json!({}));
    request["parts"] = json!([{"from": 1, "start": MIB, "length": length}]);
    let done = f.apply(request.clone());
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(files(&f.data("source"), MIB, size * MIB), files(&f.data("target"), MIB, length));
    // and below the smallest length it is refused
    request["targets"] = json!([f.request_disk("target")]);
    request["parts"] = json!([{"from": 1, "start": MIB, "length": min / MIB * MIB - MIB}]);
    assert_eq!(f.plan(request)["can_apply"], false);
}

/// A blank disk of 3 TB next to the disks in memory. Only for plans.
struct Large(Fake);
struct Blank;
const TB3: u64 = 3 << 40;
impl conqueror_disk::dev::Dev for Blank {
    fn size(&self) -> u64 {
        TB3
    }
    fn sector(&self) -> u32 {
        512
    }
    fn read_at(&self, _: u64, buf: &mut [u8]) -> std::io::Result<()> {
        buf.fill(0);
        Ok(())
    }
}
impl conqueror_disk::write::dev::Sys for Large {
    fn facts(&self, path: &str) -> Result<conqueror_disk::write::dev::Facts, conqueror_disk::job::Fail> {
        if path != "large" {
            return self.0.facts(path);
        }
        Ok(conqueror_disk::write::dev::Facts { serials: vec!["large".into()], model: "fake".into(), size: TB3, sector: 512, ..Default::default() })
    }
    fn open(&self, path: &str, sector: u32) -> Result<std::sync::Arc<dyn conqueror_disk::dev::Dev>, conqueror_disk::job::Fail> {
        if path == "large" { Ok(std::sync::Arc::new(Blank)) } else { self.0.open(path, sector) }
    }
    fn open_write(&self, _: &str, _: u32) -> Result<Box<dyn conqueror_disk::write::dev::WriteDev>, conqueror_disk::job::Fail> {
        panic!("a plan writes nothing")
    }
    fn open_volume(&self, path: &str, sector: u32) -> Result<std::sync::Arc<dyn conqueror_disk::dev::Dev>, conqueror_disk::job::Fail> {
        self.open(path, sector)
    }
    fn same(&self, a: &str, b: &str) -> bool {
        a == b
    }
    fn lock_source(&self, path: &str, m: &conqueror_disk::write::dev::Mount) -> Result<Box<dyn std::any::Any + Send + Sync>, conqueror_disk::job::Fail> {
        self.0.lock_source(path, m)
    }
    fn random(&self, buf: &mut [u8]) -> Result<(), conqueror_disk::job::Fail> {
        self.0.random(buf)
    }
}

/// An MBR can't tell a place behind 2 TB, so a partition of an MBR disk grows only to there. A GPT copy uses the full disk.
#[test]
fn a_partition_of_an_mbr_disk_grows_to_2_tb() {
    let f = Fake::default();
    let mut d = vec![0u8; (8 * MIB) as usize];
    common::parts::mbr_entry(&mut d, 446, 0, 0x07, 2048, 8192);
    d[510..512].copy_from_slice(&[0x55, 0xAA]);
    f.add("source", d, 512);
    let source = f.request_disk("source");
    let large = Large(f);
    let run = |r: Value| {
        let sink = Sink::default();
        let out: conqueror_disk::job::Out = std::sync::Arc::new(std::sync::Mutex::new(Box::new(sink.clone())));
        conqueror_disk::write::run(&large, &r.to_string(), &Default::default(), &out);
        let text = String::from_utf8(sink.0.lock().unwrap().clone()).unwrap();
        serde_json::from_str::<Value>(text.lines().last().unwrap()).unwrap()
    };
    let i = run(json!({"v": 1, "do": "identify", "path": "large"}));
    let target = json!({"path": "large", "expect": {"serial": "large", "model": "fake", "size": i["size"], "sector": i["sector"], "guid": i["guid"], "style": i["style"], "layout": i["layout"]}});
    for (options, least, most) in [(json!({}), (2 << 40) - 2 * MIB, u64::from(u32::MAX) * 512), (json!({"style": "gpt"}), TB3 - 2 * MIB, TB3)] {
        let p = run(json!({"v": 1, "do": "plan", "op": "clone", "source": source, "targets": [target], "grow": 1, "options": options}));
        assert_eq!(p["can_apply"], true, "{p}");
        let end = p["parts"][0]["start"].as_u64().unwrap() + p["parts"][0]["length"].as_u64().unwrap();
        assert!((least..=most).contains(&end), "{end}");
    }
}

#[test]
fn clone_part_into_free_space_and_into_a_partition() {
    let f = fake(32);
    let other = gpt_disk(32, 512, &[(1, 4, b"keep me"), (20, 8, b"and me")]);
    f.disk("target").lock().unwrap().data = other.clone();
    let source = partitions(&f.data("source"), 512);
    let mut request = clone_request(&f, &["target"], json!({}));
    request["op"] = json!("clone_part");
    request["parts"] = json!([{"from": 1, "start": 8 * MIB, "length": source[0].1}]);
    let done = f.apply(request.clone());
    assert_eq!(done["event"], "done", "{done}");
    let t = f.data("target");
    assert_eq!(partitions(&t, 512).len(), 3);
    assert_eq!(files(&f.data("source"), source[0].0, source[0].1), files(&t, 8 * MIB, source[0].1));
    // only the new partition and the table changed
    let table = |i: u64| i < 34 * 512 || i >= 32 * MIB - 33 * 512;
    for (i, (a, b)) in other.iter().zip(&t).enumerate() {
        assert!(a == b || table(i as u64) || (i as u64 >= 8 * MIB && (i as u64) < 8 * MIB + source[0].1), "byte {i}");
    }
    // into the partition that is there now
    let writes = f.disk("target").lock().unwrap().writes.len();
    request["targets"] = json!([f.request_disk("target")]);
    assert_eq!(f.apply(request.clone())["event"], "done");
    let d = f.disk("target");
    assert!(d.lock().unwrap().writes[writes..].iter().all(|w| w.0 >= 8 * MIB && w.0 + w.1 <= 8 * MIB + source[0].1));
    // over another partition: refused
    request["parts"] = json!([{"from": 1, "start": 2 * MIB, "length": source[0].1}]);
    assert_eq!(f.plan(request)["can_apply"], false);
}

#[test]
fn sectors_of_4096_bytes_and_mbr_with_logical_partitions() {
    let f = Fake::default();
    let raw = common::content(3, (2 * MIB) as usize);
    f.add("source", gpt_disk(8, 4096, &[(1, 2, &raw)]), 4096);
    f.add("target", dirt(16 * MIB), 4096);
    let done = f.apply(clone_request(&f, &["target"], json!({})));
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(partitions(&f.data("target"), 4096), vec![(MIB, 2 * MIB)]);
    assert!(f.data("target")[MIB as usize..3 * MIB as usize] == raw[..]);

    let f = Fake::default();
    let disk = common::parts::mbr(4096, 512);
    f.add("source", disk.clone(), 512);
    f.add("target", dirt(4 * MIB), 512);
    let done = f.apply(clone_request(&f, &["target"], json!({})));
    assert_eq!(done["event"], "done", "{done}");
    let t = f.data("target");
    assert_eq!(partitions(&t, 512), partitions(&disk, 512));
    for (start, length) in partitions(&disk, 512) {
        assert!(t[start as usize..(start + length) as usize] == disk[start as usize..(start + length) as usize]);
    }
    let mut request = clone_request(&f, &["target"], json!({}));
    request["grow"] = json!(1);
    assert_eq!(f.plan(request)["can_apply"], false);
}

#[test]
fn a_saved_table_and_a_raw_image() {
    let f = fake(32);
    let source = f.data("source");
    let saved = conqueror_disk::write::tables::save(&conqueror_disk::dev::MemDev(source.clone(), 512)).unwrap();
    let before = f.data("target");
    let done = f.apply(json!({"op": "table_write", "source": {"table": saved}, "targets": [f.request_disk("target")]}));
    assert_eq!(done["event"], "done", "{done}");
    let t = f.data("target");
    assert_eq!(partitions(&t, 512), partitions(&source, 512));
    // only the table changed
    for (i, (a, b)) in before.iter().zip(&t).enumerate() {
        assert!(a == b || i < 34 * 512 || i as u64 >= 32 * MIB - 33 * 512, "byte {i}");
    }

    let path = std::env::temp_dir().join(format!("cq-write-{}.img", std::process::id()));
    std::fs::write(&path, &source).unwrap();
    let done = f.apply(json!({"op": "restore", "source": {"image": {"path": path.to_str().unwrap()}}, "targets": [f.request_disk("target")]}));
    std::fs::remove_file(&path).unwrap();
    assert_eq!(done["event"], "done", "{done}");
    same_files(&f, "source", "target");
}

#[test]
fn a_table_from_the_reader_comes_back() {
    let source = source_disk();
    let image = common::TempImage::new("saved-table", &source);
    let events = image.request("table", r#"{"save":true}"#);
    let done = events.last().unwrap();
    let saved: Value = serde_json::from_str(done["saved"].as_str().unwrap()).unwrap();
    assert!(image.request("table", "{}").last().unwrap()["saved"].is_null());
    // the disk lost its table: the first and the last MiB are zeros
    let f = fake(32);
    let mut broken = source.clone();
    let end = broken.len();
    broken[..MIB as usize].fill(0);
    broken[end - MIB as usize..].fill(0);
    f.add("target", broken, 512);
    let done = f.apply(json!({"op": "table_write", "source": {"table": saved}, "targets": [f.request_disk("target")]}));
    assert_eq!(done["event"], "done", "{done}");
    same_files(&f, "source", "target");
}

#[test]
fn hostile_tables_do_not_crash() {
    let mut rng = common::Rng(11);
    let base = source_disk();
    for round in 0..300 {
        let mut d = base.clone();
        for _ in 0..1 + rng.below(8) {
            let at = match rng.below(3) {
                0 => rng.below(512),
                1 => 512 + rng.below(96),
                _ => 1024 + rng.below(512),
            } as usize;
            d[at] = rng.next() as u8;
        }
        // a header with a correct CRC and wrong values is the harder case
        if round % 2 == 0 {
            d[512 + 16..512 + 20].fill(0);
            let crc = conqueror_disk::table::crc32(&d[512..512 + 92]);
            d[512 + 16..512 + 20].copy_from_slice(&crc.to_le_bytes());
        }
        let f = Fake::default();
        f.add("source", d, 512);
        f.add("target", vec![0; 32 * MIB as usize], 512);
        let end = f.apply(clone_request(&f, &["target"], json!({})));
        assert_ne!(end["code"], "engine", "round {round}: {end}");
    }
}

#[test]
fn identify_gives_the_values_of_expect_and_done_tells_the_parts() {
    let f = fake(48);
    let id = f.identify("source");
    assert_eq!(id["event"], "done", "{id}");
    let expect = f.request_disk("source")["expect"].clone();
    for key in ["model", "size", "sector", "guid", "style", "layout"] {
        assert_eq!(id[key], expect[key], "{key}");
    }
    assert_eq!(id["serials"], json!(["source"]));
    assert_eq!(f.identify("target")["style"], "blank");
    let other = f.run(&json!({"v": 1, "do": "identify", "path": "source", "options": {}})).pop().unwrap();
    assert_eq!(other["code"], "protocol");

    f.add("second", dirt(48 * MIB), 512);
    f.disk("second").lock().unwrap().fail_from = Some(3);
    let done = f.apply(clone_request(&f, &["target", "second"], json!({})));
    let parts = &done["targets"][0]["parts"];
    assert_eq!((parts[0]["fs"].as_str(), parts[1]["fs"].as_str(), parts[2]["fs"].as_str()), (Some("fat16"), Some("ext4"), None), "{done}");
    let fat = common::fat::build(16).data.len() as u64;
    assert!(parts[0]["fs_size"].as_u64().unwrap() <= fat && parts[0]["fs_size"].as_u64().unwrap() > fat / 2);
    assert_eq!(parts[0]["number"], 1);
    assert_eq!(done["targets"][1]["failed"]["code"], "io", "{done}");
}
