//! ConquerorDiskWrite: `erase` on disks in memory, with stops, bad sectors, a disk that ignores writes and one that goes away.
#![cfg(feature = "write")]
mod common;
mod write_common;

use common::{put, Rng};
use conqueror_disk::dev::MemDev;
use conqueror_disk::table;
use conqueror_disk::write::erase::samples;
use serde_json::{json, Value};
use write_common::*;

fn fake(data: Vec<u8>, sector: u32) -> Fake {
    let f = Fake::default();
    f.add("disk", data, sector);
    f
}
fn request(f: &Fake, mut r: Value) -> Value {
    r["op"] = json!("erase");
    r["targets"] = json!([f.request_disk("disk")]);
    r
}
fn disk(method: &str, verify: &str) -> Value {
    json!({"what": "disk", "method": method, "passes": 1, "verify": verify})
}
fn run(f: &Fake, r: Value) -> Value {
    f.apply(request(f, r))
}
/// All events of the apply.
fn events(f: &Fake, r: Value) -> Vec<Value> {
    let mut r = request(f, r);
    let plan = f.plan(r.clone());
    assert_eq!(plan["can_apply"], true, "{plan}");
    r["v"] = json!(1);
    r["do"] = json!("apply");
    r["plan"] = plan["plan"].clone();
    f.run(&r)
}
fn refused(p: &Value) -> Vec<String> {
    let list = p["checks"].as_array().unwrap_or_else(|| panic!("no plan: {p}"));
    list.iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap().to_string()).collect()
}
fn only(before: &[u8], after: &[u8], ranges: &[(u64, u64)]) {
    assert_eq!(before.len(), after.len());
    for i in (0..before.len()).filter(|i| before[*i] != after[*i]) {
        assert!(ranges.iter().any(|r| (r.0..r.0 + r.1).contains(&(i as u64))), "byte {i} changed outside of the plan");
    }
}
fn zero(b: &[u8]) -> bool {
    b.iter().all(|b| *b == 0)
}
/// Three partitions, and bytes in all space that nobody uses.
fn three(sector: u64) -> Vec<u8> {
    let table = gpt_disk(16, sector, &[(1, 2, b"one"), (4, 4, b"two"), (9, 5, b"three")]);
    let mut d = dirt(16 * MIB);
    for (at, len) in table::areas(&MemDev(table.clone(), sector as u32)) {
        put(&mut d, at as usize, &table[at as usize..(at + len) as usize]);
    }
    d
}

#[test]
fn a_disk_is_blank_after_each_method() {
    for sector in [512u32, 4096] {
        for (method, verify) in [("zeros", "full"), ("zeros", "sample"), ("zeros", "none"), ("random", "full"), ("test", "full")] {
            let f = fake(three(sector.into()), sector);
            let done = run(&f, disk(method, verify));
            assert_eq!(done["event"], "done", "{method}: {done}");
            assert_eq!(done["result"], "complete", "{method}: {done}");
            let t = &done["targets"][0];
            let data = f.data("disk");
            assert_eq!(table::read(&MemDev(data.clone(), sector)).style, table::Style::None);
            assert!(!has_table(&data, sector));
            assert_eq!(t["level"], "clear");
            assert_eq!(t["checked"], verify != "none");
            assert_eq!((t["bytes"].as_u64(), t["erased"].as_u64()), (Some(16 * MIB), Some(16 * MIB)));
            assert_eq!((t["bad_count"].as_u64(), t["serial"].as_str(), t["model"].as_str()), (Some(0), Some("disk"), Some("fake")));
            assert_eq!(t["speed"].is_object(), method == "test");
            assert!(t["bytes_written"].as_u64().unwrap() >= 16 * MIB);
            for key in ["start", "end"] {
                assert!(t[key].as_str().is_some_and(|s| s.starts_with("20") && s.ends_with('Z') && s.len() == 20), "{t}");
            }
            assert!(done["program"].as_str().unwrap().starts_with("ConquerorDiskWrite "));
            if method == "random" {
                // the ends are zeros, and no other sector is the old one or zeros
                assert!(zero(&data[..65536]) && zero(&data[data.len() - 65536..]));
                assert!(data[65536..data.len() - 65536].chunks(4096).all(|c| !zero(c)));
            } else {
                assert!(zero(&data));
            }
        }
    }
}

#[test]
fn each_pass_has_new_random_data() {
    let f = fake(three(512), 512);
    let mut r = disk("random", "full");
    r["passes"] = json!(3);
    let list = events(&f, r);
    let done = list.last().unwrap();
    assert_eq!(done["targets"][0]["passes"], 3);
    assert!(done["targets"][0]["bytes_written"].as_u64().unwrap() >= 48 * MIB);
    for n in 1..=3 {
        assert!(list.iter().any(|e| e["event"] == "progress" && e["phase"] == "erase" && e["pass"] == n && e["passes"] == 3 && e["done"] == e["total"]));
    }
}

/// The table goes first, so no stop leaves a table that points to empty partitions.
#[test]
fn the_table_goes_first() {
    let f = fake(three(512), 512);
    run(&f, disk("zeros", "full"));
    let d = f.disk("disk");
    let writes = d.lock().unwrap().writes.clone();
    let areas = table::areas(&MemDev(three(512), 512));
    let first: Vec<_> = writes.iter().take(2).copied().collect();
    assert!(areas.iter().all(|a| first.iter().any(|w| w.0 <= a.0 && a.0 + a.1 <= w.0 + w.1)), "{first:?} {areas:?}");
}

#[test]
fn a_partition_keeps_its_entry() {
    let before = three(512);
    for method in ["zeros", "random", "test"] {
        let f = fake(before.clone(), 512);
        // Windows has another number for it
        let done = run(&f, json!({"what": "partition", "method": method, "passes": 1, "verify": "full", "number": 7, "start": 4 * MIB}));
        assert_eq!(done["result"], "complete", "{done}");
        let after = f.data("disk");
        only(&before, &after, &[(4 * MIB, 4 * MIB)]);
        assert_eq!(partitions(&after, 512), partitions(&before, 512));
        assert!(zero(&after[4 * MIB as usize..4 * MIB as usize + 65536]) && zero(&after[8 * MIB as usize - 65536..8 * MIB as usize]));
        assert_eq!(f.disk("disk").lock().unwrap().locks, vec![(4 * MIB, 4 * MIB)]);
        let part = &after[4 * MIB as usize..8 * MIB as usize];
        assert!(part.chunks(4096).zip(before[4 * MIB as usize..].chunks(4096)).all(|(a, b)| a != b));
    }
}

#[test]
fn the_gaps_and_nothing_else() {
    let before = three(512);
    let f = fake(before.clone(), 512);
    let done = run(&f, json!({"what": "gaps", "method": "zeros", "passes": 1, "verify": "full"}));
    assert_eq!(done["result"], "complete", "{done}");
    let after = f.data("disk");
    // the first MiB from the first sector that a partition can use, the holes, and the end before the copy of the table
    let gaps = [(34 * 512, MIB - 34 * 512), (3 * MIB, MIB), (8 * MIB, MIB), (14 * MIB, 2 * MIB - 33 * 512)];
    only(&before, &after, &gaps);
    for g in gaps {
        assert!(zero(&after[g.0 as usize..(g.0 + g.1) as usize]), "{g:?}");
    }
    assert!(f.disk("disk").lock().unwrap().locks.is_empty());
    // a table that the engine does not fully understand
    let mut bad = before.clone();
    let at = bad.len() - 512 + 60;
    bad[at] ^= 1;
    let f = fake(bad, 512);
    let p = f.plan(request(&f, json!({"what": "gaps", "method": "zeros", "passes": 1, "verify": "full"})));
    assert_eq!(refused(&p), ["table"], "{p}");
    let f = fake(dirt(8 * MIB), 512);
    let p = f.plan(request(&f, json!({"what": "gaps", "method": "zeros", "passes": 1, "verify": "full"})));
    assert_eq!(refused(&p), ["table"], "{p}");
}

/// A disk with an MBR: the loader before the first MiB stays, and so do the tables of the logical partitions.
#[test]
fn the_gaps_of_an_mbr_disk() {
    let mut before = dirt(16 * MIB);
    let entry = |b: &mut [u8], at: usize, kind: u8, first: u64, n: u64| {
        b[at..at + 16].fill(0);
        b[at + 4] = kind;
        put(b, at + 8, &(first as u32).to_le_bytes());
        put(b, at + 12, &(n as u32).to_le_bytes());
    };
    let per = MIB / 512;
    before[446..510].fill(0);
    put(&mut before, 510, &[0x55, 0xAA]);
    entry(&mut before, 446, 0x07, 2 * per, 2 * per);
    entry(&mut before, 462, 0x05, 6 * per, 8 * per);
    // the second logical partition starts 1 MiB after its own table
    for (at, first, next) in [(6u64, 1u64, Some(3u64)), (9, 1, None)] {
        let base = (at * MIB) as usize;
        before[base + 446..base + 510].fill(0);
        put(&mut before, base + 510, &[0x55, 0xAA]);
        entry(&mut before, base + 446, 0x83, first * per, per);
        if let Some(n) = next {
            entry(&mut before, base + 462, 0x05, n * per, 3 * per);
        }
    }
    assert_eq!(partitions(&before, 512).len(), 3, "the fixture");
    let f = fake(before.clone(), 512);
    let r = json!({"what": "gaps", "method": "zeros", "passes": 1, "verify": "full"});
    let p = f.plan(request(&f, r.clone()));
    for id in ["boot_area", "extended"] {
        assert!(p["checks"].as_array().unwrap().iter().any(|c| c["id"] == id && c["status"] == "warn"), "{p}");
    }
    let done = run(&f, r);
    assert_eq!(done["result"], "complete", "{done}");
    let after = f.data("disk");
    assert_eq!(partitions(&after, 512), partitions(&before, 512));
    assert_eq!(after[..MIB as usize], before[..MIB as usize]);
    for (at, len) in partitions(&before, 512) {
        assert_eq!(after[at as usize..(at + len) as usize], before[at as usize..(at + len) as usize]);
    }
    // the full extended partition
    assert_eq!(after[6 * MIB as usize..14 * MIB as usize], before[6 * MIB as usize..14 * MIB as usize]);
    assert!(zero(&after[MIB as usize..2 * MIB as usize]) && zero(&after[14 * MIB as usize..]));
}

/// A stop at 20 random places: a true result, no table, and the bytes that the result tells are gone.
#[test]
fn stops() {
    let start = three(512);
    let f = fake(start.clone(), 512);
    run(&f, disk("zeros", "full"));
    let calls = f.faults.lock().unwrap().calls;
    let mut rng = Rng(77);
    let (mut early, mut late) = (0, 0);
    for _ in 0..20 {
        let at = 1 + rng.below(calls as u64) as usize;
        let f = fake(start.clone(), 512);
        f.faults.lock().unwrap().stop_at = Some(at);
        let done = run(&f, disk("zeros", "full"));
        let data = f.data("disk");
        if done["event"] == "stopped" {
            assert_eq!(data, start, "stop {at}: nothing happened");
            early += 1;
            continue;
        }
        assert_eq!(done["event"], "done", "stop {at}: {done}");
        assert!(!has_table(&data, 512), "stop {at}");
        let t = &done["targets"][0];
        if done["result"] == "complete" {
            assert!(zero(&data));
            continue;
        }
        late += 1;
        assert_eq!((done["result"].as_str(), t["result"].as_str(), t["level"].is_null(), t["checked"].as_bool()), (Some("stopped"), Some("stopped"), true, Some(false)), "{done}");
        let n = t["erased"].as_u64().unwrap() as usize;
        assert!(zero(&data[..n]), "stop {at}");
        if t["phase"] == "erase" {
            assert_eq!(t["phase_done"].as_u64().unwrap() as usize, n);
            only(&start, &data, &[(0, n as u64 + 4 * MIB), (15 * MIB, MIB)]);
        }
    }
    assert!(late > 5, "{early} {late}");
}

/// Each place where the power can go: the disk has its old table or none.
#[test]
fn power_losses() {
    let start = three(512);
    let f = fake(start.clone(), 512);
    run(&f, disk("random", "none"));
    let calls = f.faults.lock().unwrap().calls;
    for at in 1..=calls {
        let f = fake(start.clone(), 512);
        *f.faults.lock().unwrap() = Faults { die_at: Some(at), seed: at as u64, ..Default::default() };
        let done = run(&f, disk("random", "none"));
        assert_ne!(done["result"], "complete", "loss {at}: {done}");
        let data = f.data("disk");
        // an answer without a result for the disk says that nothing happened to it
        if done["event"] != "done" {
            assert_eq!(data, start, "loss {at}: {done}");
        }
        // between the first write and its save, one of the two copies can stay: its partitions are then still complete
        if has_table(&data, 512) || table::read(&MemDev(data.clone(), 512)).style != table::Style::None {
            only(&start, &data, &[(0, MIB), (15 * MIB, MIB)]);
        }
    }
}

/// A write can change the disk and fail. The answer never says that nothing happened then.
#[test]
fn a_first_write_that_fails_in_part() {
    let start = three(512);
    let f = fake(start.clone(), 512);
    run(&f, disk("zeros", "none"));
    let calls = f.faults.lock().unwrap().calls;
    let mut torn = 0;
    for at in 1..=calls {
        let f = fake(start.clone(), 512);
        {
            let d = f.disk("disk");
            let mut d = d.lock().unwrap();
            (d.fail_from, d.tears) = (Some(at), true);
        }
        let done = run(&f, disk("zeros", "none"));
        if f.data("disk") != start {
            torn += 1;
            assert_eq!(done["event"], "done", "fault {at}: {done}");
            assert!(at > 1 || done["targets"][0]["result"] == "not_complete", "{done}");
        }
    }
    assert!(torn > 0);
}

#[test]
fn a_disk_that_keeps_old_data() {
    // it ignores all writes
    let f = fake(three(512), 512);
    f.disk("disk").lock().unwrap().ignores = vec![(0, 16 * MIB)];
    let done = run(&f, disk("zeros", "full"));
    assert_eq!((done["result"].as_str(), done["targets"][0]["failed"]["code"].as_str()), (Some("not_complete"), Some("verify")), "{done}");
    assert!(done["targets"][0]["level"].is_null() && done["targets"][0]["checked"] == false);
    // it ignores the writes from the middle on, as a false stick does
    let f = fake(three(512), 512);
    f.disk("disk").lock().unwrap().ignores = vec![(5 * MIB, 10 * MIB)];
    let done = run(&f, disk("zeros", "full"));
    let t = &done["targets"][0];
    assert_eq!((done["result"].as_str(), t["failed"]["code"].as_str(), t["bad"][0]["kind"].as_str(), t["bad"][0]["offset"].as_u64()), (Some("not_complete"), Some("bad_disk"), Some("data"), Some(5 * MIB)), "{done}");
    // one sector
    for verify in ["full", "sample"] {
        let f = fake(three(512), 512);
        f.disk("disk").lock().unwrap().ignores = vec![(5 * MIB + 1024, 512)];
        let done = run(&f, disk("random", verify));
        let t = &done["targets"][0];
        assert_eq!(t["bad"], json!([{"kind": "data", "offset": 5 * MIB + 1024, "length": 512}]), "{done}");
        assert_eq!((t["result"].as_str(), t["bad_bytes"].as_u64(), t["level"].is_null()), (Some("not_complete"), Some(512), true));
    }
    // a wrong byte in a read
    let f = fake(three(512), 512);
    f.disk("disk").lock().unwrap().lies = vec![6 * MIB + 5];
    assert_eq!(run(&f, disk("zeros", "full"))["result"], "not_complete");
}

#[test]
fn bad_sectors() {
    for sector in [512u32, 4096] {
        for (method, passes) in [("zeros", 1), ("random", 3), ("test", 1)] {
            let f = fake(three(sector.into()), sector);
            {
                let d = f.disk("disk");
                let mut d = d.lock().unwrap();
                d.bad_writes = vec![(3 * MIB, 4096), (3 * MIB + 8192, 4096)];
                d.bad_reads = vec![(9 * MIB + 65536, 8192)];
            }
            let mut r = disk(method, "full");
            r["passes"] = json!(passes);
            let done = run(&f, r);
            let t = &done["targets"][0];
            assert_eq!((done["result"].as_str(), t["failed"].is_null()), (Some("not_complete"), true), "{done}");
            assert_eq!(t["bad"], json!([
                {"kind": "write", "offset": 3 * MIB, "length": 4096},
                {"kind": "write", "offset": 3 * MIB + 8192, "length": 4096},
                {"kind": "read", "offset": 9 * MIB + 65536, "length": 8192},
            ]), "{method}: {done}");
            assert_eq!((t["bad_count"].as_u64(), t["bad_bytes"].as_u64()), (Some(3), Some(16384)));
            let data = f.data("disk");
            assert!(!has_table(&data, sector));
            // all other places have the new data
            if method != "random" {
                assert!(zero(&data[..3 * MIB as usize]) && zero(&data[3 * MIB as usize + 12288..]));
            }
        }
    }
}

#[test]
fn a_disk_that_dies() {
    // no write works from the third MiB on: the work ends after 100 places in a row
    let f = fake(three(512), 512);
    f.disk("disk").lock().unwrap().bad_writes = vec![(3 * MIB, 12 * MIB)];
    let done = run(&f, disk("zeros", "full"));
    let t = &done["targets"][0];
    assert_eq!((t["result"].as_str(), t["failed"]["code"].as_str()), (Some("not_complete"), Some("bad_disk")), "{done}");
    assert_eq!(t["erased"].as_u64(), Some(3 * MIB), "{done}");
    assert!(f.disk("disk").lock().unwrap().writes.iter().all(|w| w.0 < 3 * MIB || w.0 >= 15 * MIB));
    // the cable comes off
    let f = fake(three(512), 512);
    f.disk("disk").lock().unwrap().gone_from = Some(24);
    let done = run(&f, disk("zeros", "full"));
    assert_eq!((done["result"].as_str(), done["targets"][0]["failed"]["code"].as_str()), (Some("not_complete"), Some("io")), "{done}");
}

#[test]
fn more_than_one_disk() {
    let f = Fake::default();
    for n in ["a", "b", "c"] {
        f.add(n, three(512), 512);
    }
    f.disk("b").lock().unwrap().ignores = vec![(0, 16 * MIB)];
    f.disk("c").lock().unwrap().facts.solid = Some(true);
    f.disk("a").lock().unwrap().facts.solid = Some(false);
    let all = ["a", "b", "c"].map(|n| f.request_disk(n));
    let r = json!({"op": "erase", "what": "disk", "method": "zeros", "passes": 1, "verify": "full", "targets": all});
    let done = f.apply(r.clone());
    let of = |k: &str| done["targets"].as_array().unwrap().iter().map(|t| t[k].clone()).collect::<Vec<_>>();
    assert_eq!(done["result"], "not_complete");
    assert_eq!(of("result"), ["complete", "not_complete", "complete"]);
    assert_eq!(of("note"), [json!(null), json!("maybe_ssd"), json!("ssd")]);
    assert_eq!(of("path"), ["a", "b", "c"]);
    assert!(zero(&f.data("a")) && zero(&f.data("c")));
    // too many, and one disk two times
    let nine = json!({"op": "erase", "what": "disk", "method": "zeros", "targets": vec![f.request_disk("a"); 9]});
    assert_eq!(f.plan(nine)["event"], "error");
    let two = json!({"op": "erase", "what": "disk", "method": "zeros", "targets": vec![f.request_disk("a"); 2]});
    assert_eq!(refused(&f.plan(two)), ["twice"]);
}

#[test]
fn refusals() {
    let all = |f: &Fake| {
        [disk("zeros", "full"), json!({"what": "partition", "method": "zeros", "number": 2, "start": 4 * MIB}), json!({"what": "gaps", "method": "zeros"})].map(|r| refused(&f.plan(request(f, r))))
    };
    // the disk of the running system
    let f = fake(three(512), 512);
    {
        let d = f.disk("disk");
        let mut d = d.lock().unwrap();
        d.facts.system = true;
        d.facts.system_parts = Some(vec![(MIB, 2 * MIB)]);
    }
    assert_eq!(all(&f), [["system_disk"], ["system_disk"], ["system_disk"]]);
    // a volume that programs use: only the job that touches it is refused
    let f = fake(three(512), 512);
    f.disk("disk").lock().unwrap().facts.mounted = vec![conqueror_disk::write::dev::Mount { start: 4 * MIB, length: 4 * MIB, name: "busy".into() }];
    assert_eq!(all(&f), [vec!["mounted"], vec!["mounted"], vec![]] as [Vec<&str>; 3]);
    let f = fake(three(512), 512);
    f.disk("disk").lock().unwrap().facts.twin = true;
    assert_eq!(all(&f), [["unique"], ["unique"], ["unique"]]);
    let f = fake(three(512), 512);
    f.disk("disk").lock().unwrap().facts.read_only = true;
    assert_eq!(all(&f)[0], ["read_only"]);
    // a member of a Linux RAID in the second partition
    let mut d = three(512);
    put(&mut d, 4 * MIB as usize + 4096, &0xa92b_4efcu32.to_le_bytes());
    put(&mut d, 4 * MIB as usize + 4100, &1u32.to_le_bytes());
    let f = fake(d, 512);
    assert_eq!(all(&f), [vec!["pool"], vec!["pool"], vec![]] as [Vec<&str>; 3]);
    assert!(f.disk("disk").lock().unwrap().writes.is_empty());
}

#[test]
fn another_disk_or_another_plan() {
    let f = fake(three(512), 512);
    let mut r = request(&f, disk("zeros", "full"));
    r["targets"][0]["expect"]["serial"] = json!("another");
    let p = f.plan(r);
    assert_eq!((p["event"].as_str(), p["code"].as_str()), (Some("error"), Some("identity")), "{p}");
    // another disk comes to the path at the open
    let f = fake(three(512), 512);
    *f.swap.lock().unwrap() = Some("disk".into());
    let done = run(&f, disk("zeros", "full"));
    assert_eq!((done["event"].as_str(), done["code"].as_str()), (Some("error"), Some("identity")), "{done}");
    assert!(f.disk("disk").lock().unwrap().writes.is_empty());
    // the plan of another choice
    let f = fake(three(512), 512);
    let plan = f.plan(request(&f, disk("zeros", "full")));
    let mut r = request(&f, disk("random", "full"));
    r["v"] = json!(1);
    r["do"] = json!("apply");
    r["plan"] = plan["plan"].clone();
    let e = f.run(&r).pop().unwrap();
    assert_eq!(e["code"], "changed", "{e}");
    assert!(f.disk("disk").lock().unwrap().writes.is_empty());
}

#[test]
fn wrong_requests() {
    let f = fake(three(512), 512);
    for bad in [
        json!({"what": "disk", "method": "zeros", "passes": 0}),
        json!({"what": "disk", "method": "zeros", "passes": 8}),
        json!({"what": "disk", "method": "ones"}),
        json!({"what": "disk"}),
        json!({"method": "zeros"}),
        json!({"what": "all", "method": "zeros"}),
        json!({"what": "disk", "method": "zeros", "verify": "yes"}),
        json!({"what": "disk", "method": "test", "passes": 2}),
        json!({"what": "disk", "method": "zeros", "number": 1, "start": MIB}),
        json!({"what": "partition", "method": "zeros", "number": 1}),
        json!({"what": "partition", "method": "zeros", "start": MIB}),
        json!({"what": "disk", "method": "zeros", "force": true}),
    ] {
        let p = f.plan(request(&f, bad.clone()));
        assert_eq!((p["event"].as_str(), p["code"].as_str()), (Some("error"), Some("protocol")), "{bad}: {p}");
    }
    let p = f.plan(request(&f, json!({"what": "partition", "method": "zeros", "number": 2, "start": 5 * MIB})));
    assert_eq!(refused(&p), ["number"]);
}

#[test]
fn the_plan_tells_the_work() {
    let f = fake(three(512), 512);
    f.disk("disk").lock().unwrap().facts.solid = Some(true);
    let p = f.plan(request(&f, json!({"what": "partition", "method": "random", "passes": 2, "verify": "none", "number": 2, "start": 4 * MIB})));
    assert_eq!((p["loses_data"].as_bool(), p["what"].as_str(), p["method"].as_str(), p["passes"].as_u64(), p["verify"].as_str()), (Some(true), Some("partition"), Some("random"), Some(2), Some("none")));
    assert_eq!(p["targets"], json!([{"target": 0, "method": "random", "bytes": 4 * MIB, "check_bytes": 0, "ranges": 1, "level": "clear", "note": "ssd"}]));
    let warn: Vec<&str> = p["checks"].as_array().unwrap().iter().filter(|c| c["status"] == "warn").map(|c| c["id"].as_str().unwrap()).collect();
    assert_eq!(warn, ["ssd", "verify"]);
}

/// NIST SP 800-88: two places in each of 1000 parts, at least 10% of all, and both ends.
#[test]
fn the_samples() {
    let f = Fake::default();
    for total in [300 * MIB, 5000 * MIB + 512, 4_000_787_030_016] {
        let (list, count) = samples(total, 4096, &f).unwrap();
        assert_eq!(count, 2002);
        assert!(list.windows(2).all(|w| w[0].0 + w[0].1 < w[1].0), "sorted, with no overlap");
        assert_eq!(list[0].0, 0);
        assert!(list[0].1 >= 64 * MIB);
        let last = list.last().unwrap();
        assert!(last.0 + last.1 == total && last.1 >= 64 * MIB);
        assert!(list.iter().map(|l| l.1).sum::<u64>() >= total / 10);
        let part = total / 1000 / 4096 * 4096;
        for i in 0..1000 {
            let hit: u64 = list.iter().map(|l| (l.0 + l.1).min((i + 1) * part).saturating_sub(l.0.max(i * part))).sum();
            assert!(hit * 10 >= part, "part {i} of {total}");
        }
    }
    // a small range is read in full
    assert_eq!(samples(10 * MIB, 4096, &f).unwrap().0, [(0, 10 * MIB)]);
}
