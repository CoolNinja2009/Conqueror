//! ConquerorDiskWrite: `clone` and `restore` to a disk with another sector size, and of an MBR disk to a GPT disk.
//!
//! `CONQUEROR_CONVERT_OUT` names a folder that gets some of the results, for a check with sfdisk, e2fsck and fsck.fat.
#![cfg(feature = "write")]
mod common;
mod media_common;
mod write_common;

use std::collections::{BTreeMap, BTreeSet};

use common::{p16, p32, parts, Rng};
use conqueror_disk::dev::MemDev;
use conqueror_disk::fs::{self, Kind};
use conqueror_disk::table::{self, guid_text, Style, Table};
use serde_json::{json, Value};
use write_common::*;

const EFI: &str = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b";
const LINUX: &str = "0fc63daf-8483-4772-8e79-3d69d8477de4";
const SWAP: &str = "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f";
const BASIC: &str = "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7";
const RECOVERY: &str = "de94bba4-06d1-4d40-a16a-bfd50179d6ac";

/// A partition of an MBR disk, in MiB.
struct P {
    first: u64,
    mib: u64,
    kind: u8,
    logical: bool,
    data: Vec<u8>,
}
fn p(first: u64, mib: u64, kind: u8, logical: bool, data: Vec<u8>) -> P {
    P { first, mib, kind, logical, data }
}

/// A disk with a loader behind its MBR. The sector of the chain of a logical partition is 1 MiB before it.
fn mbr_disk(mib: u64, sector: u64, list: &[P]) -> Vec<u8> {
    let per = MIB / sector;
    let mut d = vec![0u8; (mib * MIB) as usize];
    d[..440].fill(0xE8);
    d[sector as usize..MIB as usize / 2].fill(0xE9);
    p32(&mut d, 440, 0x1A2B_3C4D);
    p16(&mut d, 510, 0xAA55);
    let mut slot = 0;
    for x in list.iter().filter(|x| !x.logical) {
        parts::mbr_entry(&mut d, 446 + slot * 16, if slot == 0 { 0x80 } else { 0 }, x.kind, (x.first * per) as u32, (x.mib * per) as u32);
        slot += 1;
    }
    let logical: Vec<&P> = list.iter().filter(|x| x.logical).collect();
    if let (Some(a), Some(b)) = (logical.first(), logical.last()) {
        let base = a.first - 1;
        parts::mbr_entry(&mut d, 446 + slot * 16, 0, 0x0F, (base * per) as u32, ((b.first + b.mib - base) * per) as u32);
        for (i, x) in logical.iter().enumerate() {
            let e = &mut d[((x.first - 1) * MIB) as usize..];
            parts::mbr_entry(e, 446, 0, x.kind, per as u32, (x.mib * per) as u32);
            if let Some(n) = logical.get(i + 1) {
                parts::mbr_entry(e, 462, 0, 5, ((n.first - 1 - base) * per) as u32, ((n.mib + 1) * per) as u32);
            }
            p16(e, 510, 0xAA55);
        }
    }
    for x in list {
        assert!(x.data.len() as u64 <= x.mib * MIB);
        d[(x.first * MIB) as usize..][..x.data.len()].copy_from_slice(&x.data);
    }
    d
}

fn mibs(d: &[u8]) -> u64 {
    (d.len() as u64).div_ceil(MIB)
}
fn system(source: Vec<u8>, sector: u32, target: Vec<u8>, to: u32) -> Fake {
    let f = Fake::default();
    f.add("source", source, sector);
    f.add("target", target, to);
    f
}
fn table_of(d: &[u8], sector: u32) -> Table {
    table::read(&MemDev(d.to_vec(), sector))
}
fn refused(p: &Value) -> Vec<String> {
    let list = p["checks"].as_array().unwrap_or_else(|| panic!("no plan: {p}"));
    list.iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap().to_string()).collect()
}
fn has(p: &Value, id: &str, status: &str) -> bool {
    p["checks"].as_array().unwrap().iter().any(|c| c["id"] == id && c["status"] == status)
}
fn n(v: &Value) -> u64 {
    v.as_u64().unwrap()
}
fn save(name: &str, d: &[u8]) {
    if let Ok(out) = std::env::var("CONQUEROR_CONVERT_OUT") {
        std::fs::write(format!("{out}/{name}"), d).unwrap();
    }
}

/// The table of a new GPT disk: both copies are good, the disk has no other table, and all IDs are different.
fn good_gpt(d: &[u8], sector: u32) -> Table {
    let dev = MemDev(d.to_vec(), sector);
    let t = table::read(&dev);
    assert_eq!((t.style, t.differences(&dev)), (Style::Gpt, Vec::<String>::new()));
    let m = t.mbr.as_ref().unwrap();
    assert!(m.entries[0].kind == 0xEE && m.entries[1..].iter().all(|e| !e.used()) && m.disk_signature == 0);
    assert!(d[..440].iter().all(|b| *b == 0), "the start code is for an MBR disk");
    let g = t.gpt().unwrap();
    let mut ids: BTreeSet<[u8; 16]> = g.entries.iter().map(|e| e.guid).collect();
    ids.insert(g.header.disk_guid);
    assert_eq!(ids.len(), g.entries.len() + 1);
    assert!(!ids.contains(&[0; 16]));
    for e in &g.entries {
        assert!(e.first_lba >= g.header.first_usable && e.last_lba <= g.header.last_usable);
    }
    let mut places: Vec<(u64, u64)> = g.entries.iter().map(|e| (e.first_lba, e.last_lba)).collect();
    places.sort_unstable();
    assert!(places.windows(2).all(|w| w[0].1 < w[1].0));
    t
}
/// (number, type, attributes) of each partition.
fn kinds(t: &Table) -> Vec<(u32, String, u64)> {
    t.gpt().unwrap().entries.iter().map(|e| (e.n, guid_text(&e.type_guid), e.attributes)).collect()
}

/// No byte of the target differs outside of what the plan permits: its partitions, and 1 MiB at both ends.
fn only_the_plan(before: &[u8], after: &[u8], plan: &Value) {
    let size = before.len() as u64;
    let mut ok: Vec<(u64, u64)> = plan["parts"].as_array().unwrap().iter().map(|p| (n(&p["start"]), n(&p["length"]))).collect();
    ok.extend([(0, MIB), (size - MIB, MIB)]);
    for (i, (a, b)) in before.chunks(4096).zip(after.chunks(4096)).enumerate() {
        let at = i as u64 * 4096;
        assert!(a == b || ok.iter().any(|r| at >= r.0 && at + 4096 <= r.0 + r.1), "the block at {at} changed outside of the plan");
    }
}

/// What a FAT volume has: (path, content, attributes, time), and its label.
type Tree = (BTreeMap<String, (Vec<u8>, u32, Option<i64>)>, Option<[u8; 11]>);
fn fat_tree(d: &[u8]) -> Tree {
    let v = fs::fat::Fat::open(common::Patched::new(d.to_vec())).unwrap();
    let list = common::walk(&v, fs::Walk::default()).into_iter().filter(|e| e.path != "/");
    let tree = list.map(|e| (e.path.clone(), (if e.folder { Vec::new() } else { common::read_all(&v, &e) }, e.attributes, e.modified))).collect();
    (tree, v.volume_label())
}

/// A check of a FAT32 volume by the specification: the values of the boot sector, equal FATs, each used cluster in one file, and the
/// count of free clusters.
fn fsck(d: &[u8], sector: usize, hidden: u64) {
    let n16 = |at: usize| u16::from_le_bytes([d[at], d[at + 1]]) as usize;
    let n32 = |at: usize| u32::from_le_bytes(d[at..at + 4].try_into().unwrap()) as usize;
    assert_eq!((n16(11), n16(17), n16(19), n16(22), n16(510)), (sector, 0, 0, 0, 0xAA55));
    assert_eq!(n32(28) as u64, hidden, "the hidden sectors");
    assert!(d[..512] == d[6 * sector..6 * sector + 512], "the copy of the boot sector");
    let (res, size, total) = (n16(14) * sector, n32(36) * sector, n32(32) * sector);
    assert!(total <= d.len() && total + MIB as usize > d.len());
    assert!(d[res..res + size] == d[res + size..res + 2 * size], "the FATs are different");
    let v = fs::fat::Fat::open(common::Patched::new(d.to_vec())).unwrap();
    let l = v.layout_of();
    assert!(l.1 >= 65_525 && l.0.is_multiple_of(sector as u64));
    let mut seen = vec![0u8; l.1 as usize + 2];
    for e in common::walk(&v, fs::Walk::default()) {
        for x in &e.extents {
            let first = (x.offset.unwrap() - l.2) / l.0;
            (first..first + x.length.div_ceil(l.0)).for_each(|c| seen[c as usize + 2] += 1);
        }
    }
    let mut free = 0;
    for c in 2..l.1 as usize + 2 {
        let used = n32(res + c * 4) & 0x0FFF_FFFF != 0;
        assert_eq!(usize::from(seen[c]), usize::from(used), "cluster {c}");
        free += usize::from(!used);
    }
    assert_eq!(n32(sector + 488), free, "the count of free clusters");
}
trait Shape {
    fn layout_of(&self) -> (u64, u64, u64);
}
impl Shape for fs::fat::Fat {
    fn layout_of(&self) -> (u64, u64, u64) {
        let l = fs::FileSystem::layout(self);
        (l.cluster_size, l.clusters, l.first)
    }
}

fn slice(d: &[u8], at: (u64, u64)) -> &[u8] {
    &d[at.0 as usize..(at.0 + at.1) as usize]
}

/// An MBR disk of all kinds: FAT16, recovery, ext4 and swap in the extended partition.
fn usual() -> (Vec<u8>, Vec<P>) {
    let (fat, ext) = (common::fat::build(16).data, common::ext::build().data);
    let (a, b) = (mibs(&fat), mibs(&ext));
    let list = vec![
        p(1, a, 0x06, false, fat),
        p(1 + a, 2, 0x27, false, common::content(1, 2 * MIB as usize)),
        p(4 + a, b, 0x83, true, ext),
        p(5 + a + b, 1, 0x82, true, common::content(2, MIB as usize)),
        p(7 + a + b, 2, 0x17, true, common::content(3, 2 * MIB as usize)),
    ];
    (mbr_disk(10 + a + b, 512, &list), list)
}

/// All contents of the source are on the target.
fn same_contents(source: &[u8], target: &[u8], list: &[P], done: &Value) {
    let new = done["targets"][0]["parts"].as_array().unwrap();
    for x in list {
        let old = (x.first * MIB, x.mib * MIB);
        // the number and the place in the answer are those of the table
        let i = partitions(source, 512).iter().position(|p| p.0 == old.0).unwrap();
        let from = table_of(source, 512).partitions(&MemDev(source.to_vec(), 512))[i].n;
        let r = new.iter().find(|r| r["from"] == from).unwrap_or_else(|| panic!("no partition {from}: {done}"));
        let now = (n(&r["start"]), n(&r["length"]));
        if r["fs"].is_null() {
            assert!(slice(source, old) == &slice(target, now)[..old.1 as usize], "partition {from}");
        } else {
            assert_eq!(files(source, old.0, old.1), files(target, now.0, now.1), "partition {from}");
        }
    }
}

#[test]
fn an_mbr_disk_becomes_a_gpt_disk() {
    let (d, list) = usual();
    let size = mibs(&d);
    for (new_ids, efi, mib) in [(false, 0, size + 1), (true, 0, size + 30), (false, 34, size + 40)] {
        let f = system(d.clone(), 512, dirt(mib * MIB), 512);
        let before = f.data("target");
        let r = clone_request(&f, &["target"], json!({"style": "gpt", "efi": efi * MIB, "new_ids": new_ids}));
        let plan = f.plan(r.clone());
        assert_eq!(plan["can_apply"], true, "{plan}");
        assert!(has(&plan, "boot", "warn") && f.disk("target").lock().unwrap().writes.is_empty());
        let done = f.apply(r);
        assert_eq!((done["event"].as_str(), done["checked"].as_bool()), (Some("done"), Some(true)), "{done}");
        assert!(f.data("source") == d);
        let t = f.data("target");
        only_the_plan(&before, &t, &plan);
        let table = good_gpt(&t, 512);
        let hidden = 3 << 62;
        let mut want: Vec<(u32, String, u64)> = [(1, BASIC, 0), (2, RECOVERY, 1 << 63 | 1), (5, LINUX, 0), (6, SWAP, 0), (7, BASIC, hidden)].map(|k| (k.0, k.1.to_string(), k.2)).into();
        if efi > 0 {
            want.insert(2, (3, EFI.into(), 0));
        }
        let mut have = kinds(&table);
        have.sort();
        assert_eq!(have, want);
        same_contents(&d, &t, &list, &done);
        // the boot sector of the FAT has its new place
        let fat = n(&plan["parts"][0]["start"]);
        assert_eq!(u32::from_le_bytes(t[fat as usize + 28..fat as usize + 32].try_into().unwrap()), u32::from_le_bytes(d[MIB as usize + 28..MIB as usize + 32].try_into().unwrap()));
        assert_eq!(slice(&d, (MIB + 39, 4)) == slice(&t, (fat + 39, 4)), !new_ids, "the serial number");
        if efi > 0 {
            let e = plan["parts"].as_array().unwrap().iter().find(|p| p["number"] == 3).unwrap().clone();
            assert_eq!((n(&e["from"]), n(&e["length"])), (0, efi * MIB));
            // at the end of the disk, before the copy of the table
            assert_eq!(n(&e["start"]) + efi * MIB, (mib - 1) * MIB);
            let e = (n(&e["start"]), efi * MIB);
            fsck(slice(&t, e), 512, e.0 / 512);
            assert!(files(&t, e.0, e.1).is_empty());
            save("mbr-to-gpt.img", &t);
        } else {
            // the reader of `compare` finds the same content
            let mut r = clone_request(&f, &["target"], json!({}));
            r["op"] = json!("compare");
            if !new_ids {
                assert_eq!(f.apply(r)["same"], true);
            }
        }
    }
}

#[test]
fn what_can_t_become_a_gpt_disk() {
    let (d, _) = usual();
    let size = mibs(&d);
    let f = system(d.clone(), 512, dirt((size + 60) * MIB), 512);
    f.add("tight", dirt((size + 10) * MIB), 512);
    f.add("gpt", source_disk(), 512);
    f.add("blank", common::content(8, 8 * MIB as usize), 512);
    let ask = |source: &str, target: &str, options: Value, parts: Value| {
        let mut r = json!({"op": "clone", "source": f.request_disk(source), "targets": [f.request_disk(target)], "options": options});
        if !parts.is_null() {
            r["parts"] = parts;
        }
        f.plan(r)
    };
    let gpt = json!({"style": "gpt"});
    assert_eq!(refused(&ask("gpt", "target", gpt.clone(), Value::Null)), ["style"]);
    assert_eq!(refused(&ask("blank", "target", gpt.clone(), Value::Null)), ["style"]);
    // the EFI partition: too small, no space, and one is there already
    assert_eq!(refused(&ask("source", "target", json!({"style": "gpt", "efi": 20 * MIB}), Value::Null)), ["efi"]);
    assert_eq!(refused(&ask("source", "tight", json!({"style": "gpt", "efi": 34 * MIB}), Value::Null)), ["size"]);
    let one = |start: u64| json!([{"from": 1, "start": start * MIB, "length": 3 * MIB}]);
    let efi = json!({"style": "gpt", "efi": 34 * MIB});
    // the space between and before the partitions is good too
    let end = size + 60 - 1;
    let p = ask("source", "target", efi.clone(), one(end - 3));
    assert_eq!((refused(&p).len(), n(&p["parts"][1]["start"])), (0, MIB), "{p}");
    assert_eq!(refused(&ask("source", "target", efi.clone(), json!([{"from": 1, "start": 30 * MIB, "length": (size + 28) * MIB}]))), ["efi"]);
    let mut other = d.clone();
    other[446 + 4] = 0xEF;
    f.add("with_efi", other.clone(), 512);
    assert_eq!(refused(&ask("with_efi", "target", efi, Value::Null)), ["efi"]);
    assert_eq!(refused(&ask("with_efi", "target", gpt.clone(), Value::Null)), Vec::<String>::new());
    // a type without a GUID, and without this partition
    other[446 + 4] = 0xA5;
    f.add("bsd", other, 512);
    assert_eq!(refused(&ask("bsd", "target", gpt.clone(), Value::Null)), ["style"]);
    assert_eq!(refused(&ask("bsd", "target", gpt.clone(), json!([{"from": 5, "start": MIB, "length": 10 * MIB}]))), Vec::<String>::new());
    // the request
    for (op, o) in [("clone_part", json!({"style": "gpt"})), ("compare", json!({"style": "gpt"})), ("clone", json!({"style": "mbr"})), ("clone", json!({"style": 1})), ("clone", json!({"efi": 40 * MIB})), ("clone", json!({"style": "gpt", "efi": 1000})), ("clone", json!({"style": "gpt", "efi": "40"})), ("clone", json!({"style": "gpt", "efi": -1}))] {
        let mut r = clone_request(&f, &["target"], o.clone());
        r["op"] = json!(op);
        r["parts"] = json!([{"from": 1, "start": MIB, "length": 3 * MIB}]);
        assert_eq!(f.plan(r)["code"], "protocol", "{op} {o}");
    }
    // the choice belongs to the plan
    let mut r = clone_request(&f, &["target"], json!({}));
    (r["v"], r["do"], r["plan"]) = (json!(1), json!("apply"), f.plan(r.clone())["plan"].clone());
    r["options"] = gpt;
    assert_eq!(f.run(&r).pop().unwrap()["code"], "changed");
    for name in ["target", "tight"] {
        assert!(f.disk(name).lock().unwrap().writes.is_empty());
    }
}

/// Random MBR disks: each partition is on the GPT disk with its bytes.
#[test]
fn random_mbr_disks() {
    let mut rng = Rng(88);
    for round in 0..60 {
        let mut list = Vec::new();
        let (count, first) = (1 + rng.below(7), rng.below(4));
        let mut at = 1;
        for i in 0..count {
            // at most three primary partitions, and the logical ones are neighbours
            let logical = i >= first && (i < count - first.min(count).min(2) || count - i > 3) || i >= 3;
            at += rng.below(3) + u64::from(logical);
            let mib = 1 + rng.below(2);
            list.push(p(at, mib, [0x07, 0x83, 0x82, 0x27, 0x8E, 0xFD, 0x0C][rng.below(7) as usize], logical, common::content(round * 10 + i, (mib * MIB) as usize)));
            at += mib;
        }
        // logical ones after a primary one after a logical one are not possible
        let last = list.iter().rposition(|x| x.logical).unwrap_or(0);
        let start = list.iter().position(|x| x.logical).unwrap_or(0);
        list[start..=last].iter_mut().filter(|_| start != last).for_each(|x| {
            x.logical = true;
        });
        // each logical one needs its MiB for the chain
        let mut shift = 0;
        let mut end = 1;
        for x in &mut list {
            x.first += shift;
            let need = end + u64::from(x.logical);
            if x.first < need {
                shift += need - x.first;
                x.first = need;
            }
            end = x.first + x.mib;
        }
        if list.iter().filter(|x| !x.logical).count() > 3 {
            continue;
        }
        let d = mbr_disk(end + 1, 512, &list);
        assert_eq!(partitions(&d, 512).len(), list.len(), "round {round}");
        let f = system(d.clone(), 512, dirt((end + 1 + rng.below(3)) * MIB), 512);
        let done = f.apply(clone_request(&f, &["target"], json!({"style": "gpt", "new_ids": round % 2 == 0})));
        assert_eq!(done["event"], "done", "round {round}: {done}");
        let t = f.data("target");
        assert_eq!(good_gpt(&t, 512).gpt().unwrap().entries.len(), list.len());
        same_contents(&d, &t, &list, &done);
    }
}

/// A target after a fault has no table, or it is complete.
fn faults(make: &dyn Fn() -> Fake, options: Value, rounds: usize, good: &dyn Fn(&Fake)) {
    let whole = make();
    let done = whole.apply(clone_request(&whole, &["target"], options.clone()));
    assert_eq!(done["event"], "done", "{done}");
    good(&whole);
    let calls = whole.faults.lock().unwrap().calls;
    let mut rng = Rng(5);
    for round in 0..rounds {
        // the most interesting calls are the last ones
        let place = if round % 4 == 3 { calls - rng.below(20.min(calls as u64)) as usize } else { 1 + rng.below(calls as u64) as usize };
        let fault = ["stop", "die", "fail"][round % 3];
        let at = format!("round {round}: {fault} at {place} of {calls}");
        let mut f = make();
        f.faults.lock().unwrap().seed = round as u64;
        match fault {
            "stop" => f.faults.lock().unwrap().stop_at = Some(place),
            "die" => f.faults.lock().unwrap().die_at = Some(place),
            _ => f.disk("target").lock().unwrap().fail_from = Some(place),
        }
        let source = f.data("source");
        let end = f.apply(clone_request(&f, &["target"], options.clone()));
        assert!(f.data("source") == source, "{at}");
        let sector = f.disk("target").lock().unwrap().sector;
        if has_table(&f.data("target"), sector) {
            assert!(place + 20 > calls, "{at}: {end}");
            // the content was complete before the table came. The copy of the table at the end can miss
            good(&f);
        } else {
            assert_ne!(end["event"], "done", "{at}");
        }
        f.again();
        f.disk("target").lock().unwrap().fail_from = None;
        let done = f.apply(clone_request(&f, &["target"], options.clone()));
        assert_eq!(done["event"], "done", "{at}: {done}");
        good(&f);
    }
}

#[test]
fn after_a_fault_the_gpt_disk_has_no_table_or_is_complete() {
    let (d, list) = usual();
    let size = mibs(&d);
    let old: Vec<_> = list.iter().map(|x| (x.first * MIB, x.mib * MIB)).collect();
    faults(&|| system(d.clone(), 512, dirt((size + 36) * MIB), 512), json!({"style": "gpt", "efi": 34 * MIB}), 40, &|f| {
        let t = f.data("target");
        let now = partitions(&t, 512);
        assert_eq!(now.len(), 6);
        for i in [0, 2] {
            let new = now[[0, 1, 3, 4, 5][i]];
            assert_eq!(files(&d, old[i].0, old[i].1), files(&t, new.0, new.1));
        }
    });
}

fn ext4_4k() -> Vec<u8> {
    media_common::data("ext4_4k.img")
}

/// A disk with 512-byte sectors: FAT16 as the EFI partition, ext4 with blocks of 4096 bytes, swap.
fn linux_disk(fat: Vec<u8>) -> Vec<u8> {
    let (a, ext) = (mibs(&fat), ext4_4k());
    let b = mibs(&ext);
    let mut swap = common::content(4, MIB as usize);
    swap[4086..4096].copy_from_slice(b"SWAPSPACE2");
    let mut d = gpt_disk(a + b + 3, 512, &[(1, a, &fat), (1 + a, b, &ext), (1 + a + b, 1, &swap)]);
    let size = d.len();
    set_types(&mut d, 512, &[EFI, LINUX, SWAP], size);
    d
}
/// New types for the partitions of a GPT.
fn set_types(d: &mut [u8], sector: usize, list: &[&str], size: usize) {
    let bytes = |g: &str| -> [u8; 16] {
        let h: Vec<u8> = g.replace('-', "").as_bytes().chunks(2).map(|c| u8::from_str_radix(std::str::from_utf8(c).unwrap(), 16).unwrap()).collect();
        let mut b: [u8; 16] = h.try_into().unwrap();
        b[..4].reverse();
        b[4..6].reverse();
        b[6..8].reverse();
        b
    };
    let lists = 128 * 128usize;
    let rows = lists.div_ceil(sector) * sector;
    for (header, at) in [(sector, 2 * sector), (size - sector, size - sector - rows)] {
        for (i, g) in list.iter().enumerate() {
            d[at + i * 128..at + i * 128 + 16].copy_from_slice(&bytes(g));
        }
        let sum = table::crc32(&d[at..at + lists]);
        p32(d, header + 88, sum);
        p32(d, header + 16, 0);
        let sum = table::crc32(&d[header..header + 92]);
        p32(d, header + 16, sum);
    }
}

/// FAT16 with all that a copy of the files must keep: hidden files, times, a label, long names, an empty folder.
fn fat16() -> Vec<u8> {
    let mut d = common::fat::build(16).data;
    p32(&mut d, 39, 0x2808_AF1D);
    // the attributes of SMALL.TXT: hidden and read-only
    let at = d.windows(11).position(|w| w == b"SMALL   TXT").unwrap();
    d[at + 11] = 0x23;
    let at = d.windows(11).position(|w| w == b"FOTOS_~1   ").unwrap();
    d[at + 11] = 0x16;
    d
}

#[test]
fn a_disk_with_other_sectors_and_back() {
    let d = linux_disk(fat16());
    let old = partitions(&d, 512);
    let want = fat_tree(slice(&d, old[0]));
    assert!(want.0.len() > 10 && want.1 == Some(*b"CONQUEROR  "));
    let f = system(d.clone(), 512, dirt(300 * MIB), 4096);
    let before = f.data("target");
    let r = clone_request(&f, &["target"], json!({}));
    let plan = f.plan(r.clone());
    assert_eq!(plan["can_apply"], true, "{plan}");
    assert!(has(&plan, "new_fs", "warn"));
    let done = f.apply(r);
    assert_eq!((done["event"].as_str(), done["checked"].as_bool()), (Some("done"), Some(true)), "{done}");
    let t = f.data("target");
    only_the_plan(&before, &t, &plan);
    let table = good_gpt(&t, 4096);
    assert_eq!(kinds(&table), [(1, EFI.to_string(), 0), (2, LINUX.into(), 0), (3, SWAP.into(), 0)]);
    let now = partitions(&t, 4096);
    assert!(now.iter().all(|p| p.0 % MIB == 0));
    // the FAT: a new file system with the same files
    fsck(slice(&t, now[0]), 4096, now[0].0 / 4096);
    assert_eq!(fat_tree(slice(&t, now[0])), want);
    assert_eq!(slice(&t, (now[0].0 + 67, 4)), slice(&d, (old[0].0 + 39, 4)), "the serial number stays, so a list of drives finds it");
    // the others: byte for byte
    assert_eq!(files(&d, old[1].0, old[1].1), files(&t, now[1].0, now[1].1));
    let ext = ext4_4k();
    let v = fs::open(common::Patched::new(ext.clone())).unwrap();
    for (c, count) in common::used(&*v) {
        let r = (v.layout().first + c * 4096, count * 4096);
        assert!(slice(&ext, r) == slice(&t, (now[1].0 + r.0, r.1)), "block {c}");
    }
    assert!(slice(&d, old[2]) == slice(&t, now[2]));
    save("to-4kn.img", &t);

    // and back: the new FAT32 comes to a disk with small sectors
    let back = system(t.clone(), 4096, dirt(340 * MIB), 512);
    let done = back.apply(clone_request(&back, &["target"], json!({"new_ids": true, "clean": true})));
    assert_eq!(done["event"], "done", "{done}");
    let b = back.data("target");
    good_gpt(&b, 512);
    let again = partitions(&b, 512);
    fsck(slice(&b, again[0]), 512, again[0].0 / 512);
    assert_eq!(fat_tree(slice(&b, again[0])), want);
    assert_ne!(slice(&b, (again[0].0 + 67, 4)), slice(&t, (now[0].0 + 67, 4)));
    assert_eq!(files(&d, old[1].0, old[1].1), files(&b, again[1].0, again[1].1));
    // `clean`: no old byte is behind the files
    let v = fs::fat::Fat::open(common::Patched::new(slice(&b, again[0]).to_vec())).unwrap();
    let l = fs::FileSystem::layout(&v);
    let last = common::used(&v).last().map(|u| u.0 + u.1).unwrap();
    assert!(slice(&b, again[0])[(l.first + last * l.cluster_size) as usize..].iter().all(|x| *x == 0));
    save("from-4kn.img", &b);
}

#[test]
fn what_stays_on_its_sector_size() {
    let vol = |data: &[u8], sector: u64| gpt_disk(mibs(data) + 4, sector, &[(1, mibs(data), data), (1 + mibs(data), 1, b"nothing that is known")]);
    let list: [(&str, Vec<u8>, u32); 6] = [
        ("NTFS", common::ntfs::build().data, 512),
        ("exFAT", common::exfat::build().data, 512),
        ("ext4 with blocks of 1024", common::ext::build().data, 512),
        ("BitLocker", { let mut b = common::content(1, 4096); b[3..11].copy_from_slice(b"-FVE-FS-"); b }, 512),
        ("can't read", { let mut b = vec![0; 4096]; b[..6].copy_from_slice(b"LUKS\xba\xbe"); b }, 512),
        ("NTFS", { let mut b = common::ntfs::build().data; assert_eq!((b[12], b[13]), (2, 8)); (b[12], b[13]) = (16, 1); let n = u64::from_le_bytes(b[40..48].try_into().unwrap()); common::p64(&mut b, 40, n / 8); b }, 4096),
    ];
    for (what, data, from) in list {
        let to = 4608 - from;
        let f = system(vol(&data, u64::from(from)), from, dirt(64 * MIB), to);
        let plan = f.plan(clone_request(&f, &["target"], json!({})));
        assert_eq!(refused(&plan), ["sector", "sector"], "{what}: {plan}");
        let text = plan["checks"][0]["detail"].as_str().unwrap();
        assert!(text.starts_with("Partition 1 has ") && text.contains(what), "{what}: {text}");
        assert!(f.disk("target").lock().unwrap().writes.is_empty());
        // one partition into an existing GPT disk: the same rule
        f.add("target", gpt_disk(64, u64::from(to), &[(1, 2, b"first")]), to);
        let mut r = clone_request(&f, &["target"], json!({}));
        r["op"] = json!("clone_part");
        r["parts"] = json!([{"from": 1, "start": 8 * MIB, "length": 40 * MIB}]);
        assert_eq!(refused(&f.plan(r)), ["sector"], "{what}");
    }
    // targets of two kinds, a comparison and a saved table
    let d = linux_disk(fat16());
    let f = system(d.clone(), 512, dirt(300 * MIB), 4096);
    f.add("small", dirt(300 * MIB), 512);
    assert_eq!(refused(&f.plan(clone_request(&f, &["target", "small"], json!({})))), ["sector"]);
    let mut r = clone_request(&f, &["target"], json!({}));
    r["op"] = json!("compare");
    assert_eq!(refused(&f.plan(r)), ["sector"]);
    let saved = conqueror_disk::write::tables::save(&MemDev(d, 512)).unwrap();
    assert_eq!(refused(&f.plan(json!({"op": "table_write", "source": {"table": saved}, "targets": [f.request_disk("target")]}))), ["sector"]);
    // logical partitions only as a GPT disk
    let mbr = mbr_disk(40, 512, &[p(2, 26, 0x83, true, ext4_4k())]);
    let f = system(mbr.clone(), 512, dirt(40 * MIB), 4096);
    assert_eq!(refused(&f.plan(clone_request(&f, &["target"], json!({})))), ["logical"]);
    let done = f.apply(clone_request(&f, &["target"], json!({"style": "gpt"})));
    assert_eq!(done["event"], "done", "{done}");
    let t = f.data("target");
    good_gpt(&t, 4096);
    let now = partitions(&t, 4096)[0];
    assert_eq!(files(&mbr, 2 * MIB, 26 * MIB), files(&t, now.0, now.1));
}

/// A FAT volume that a copy of the files can't keep: the plan refuses it.
#[test]
fn a_fat_with_names_or_chains_that_are_lost() {
    let at = |d: &[u8], name: &[u8; 11]| d.windows(11).position(|w| w == name).unwrap();
    // a short name with a character of an old code page
    let mut names = common::fat::build(16).data;
    let i = at(&names, b"SMALL   TXT");
    names[i + 2] = 0x81;
    // a chain that ends too early
    let mut chain = common::fat::build(16).data;
    let i = at(&chain, b"SMALL   TXT");
    p32(&mut chain, i + 28, 100_000);
    for (d, text) in [(names, "character set"), (chain, "damaged file")] {
        let f = system(gpt_disk(20, 512, &[(1, mibs(&d), &d)]), 512, vec![0; 300 * MIB as usize], 4096);
        let plan = f.plan(clone_request(&f, &["target"], json!({})));
        assert_eq!(refused(&plan), ["sector"], "{plan}");
        assert!(plan["checks"][0]["detail"].as_str().unwrap().contains(text), "{plan}");
    }
    // a place that is too small tells the smallest length, and that length works
    let d = common::fat::build(12).data;
    let f = system(gpt_disk(20, 512, &[(1, mibs(&d), &d)]), 512, vec![0; 300 * MIB as usize], 4096);
    let mut r = clone_request(&f, &["target"], json!({}));
    r["parts"] = json!([{"from": 1, "start": MIB, "length": 20 * MIB}]);
    let plan = f.plan(r.clone());
    assert_eq!(refused(&plan), ["fs_size"]);
    let min = n(&plan["parts"][0]["min"]);
    r["parts"][0]["length"] = json!(min - MIB);
    assert_eq!(refused(&f.plan(r.clone())), ["fs_size"]);
    r["parts"][0]["length"] = json!(min);
    assert_eq!(f.apply(r)["event"], "done");
    fsck(slice(&f.data("target"), (MIB, min)), 4096, MIB / 4096);
}

/// An MBR disk with other sectors keeps its style, gets no start code and has the type of FAT32.
#[test]
fn an_mbr_disk_with_other_sectors_and_an_image() {
    let fat = fat16();
    let d = mbr_disk(60, 512, &[p(1, mibs(&fat), 0x06, false, fat.clone()), p(20, 26, 0x83, false, ext4_4k())]);
    let t = media_common::Tmp::new();
    let path = t.write("disk.img", &d);
    let f = system(d.clone(), 512, dirt(320 * MIB), 4096);
    let restore = json!({"op": "restore", "source": {"image": {"path": path}}, "targets": [f.request_disk("target")], "options": {}});
    for r in [clone_request(&f, &["target"], json!({})), restore] {
        let mut r = r;
        r["targets"] = json!([f.request_disk("target")]);
        let plan = f.plan(r.clone());
        assert!(has(&plan, "boot", "warn"), "{plan}");
        assert_eq!(f.apply(r)["event"], "done");
        let t = f.data("target");
        let table = table_of(&t, 4096);
        let m = table.mbr.as_ref().unwrap();
        assert_eq!((table.style, m.disk_signature, m.entries.map(|e| e.kind)), (Style::Mbr, 0x1A2B_3C4D, [0x0C, 0x83, 0, 0]));
        assert!(t[..440].iter().all(|b| *b == 0) && t[4096..MIB as usize].iter().all(|b| *b == 0), "no start code");
        let now = partitions(&t, 4096);
        fsck(slice(&t, now[0]), 4096, now[0].0 / 4096);
        assert_eq!(fat_tree(slice(&t, now[0])).0, fat_tree(&fat).0);
        assert_eq!(files(&d, 20 * MIB, 26 * MIB), files(&t, now[1].0, now[1].1));
    }
    // one partition goes into free space of a disk with other sectors
    let f = system(d.clone(), 512, gpt_disk(64, 4096, &[(1, 4, b"keep me")]), 4096);
    let before = f.data("target");
    let mut r = clone_request(&f, &["target"], json!({}));
    r["op"] = json!("clone_part");
    r["parts"] = json!([{"from": 2, "start": 10 * MIB, "length": 30 * MIB}]);
    assert_eq!(f.apply(r)["event"], "done");
    let t = f.data("target");
    assert_eq!(files(&d, 20 * MIB, 26 * MIB), files(&t, 10 * MIB, 30 * MIB));
    assert!(before[6 * 4096..10 * MIB as usize] == t[6 * 4096..10 * MIB as usize]);
}

/// A bad place of the source has its place on the source in the answer, also when its file is at another place on the target.
#[test]
fn a_bad_block_in_a_file_that_moves() {
    let d = linux_disk(fat16());
    let first = partitions(&d, 512)[0].0;
    let v = fs::fat::Fat::open(common::Patched::new(fat16())).unwrap();
    let e = common::walk(&v, fs::Walk::default()).into_iter().find(|e| e.path == "/Fragmented.bin").unwrap();
    // the second piece of the file
    let bad = first + e.extents[1].offset.unwrap();
    let f = system(d, 512, vec![0; 300 * MIB as usize], 4096);
    f.disk("source").lock().unwrap().bad = vec![(bad, 512)];
    assert_eq!(f.apply(clone_request(&f, &["target"], json!({})))["code"], "read");
    let done = f.apply(clone_request(&f, &["target"], json!({"skip_bad": true})));
    assert_eq!((done["event"].as_str(), done["checked"].as_bool()), (Some("done"), Some(false)), "{done}");
    let row = &done["bad"][0];
    let start = first + e.extents[0].offset.unwrap();
    assert!(row["partition"] == 1 && (start..=bad).contains(&n(&row["offset"])), "{done}, {bad}");
}

#[test]
fn after_a_fault_the_disk_with_other_sectors_has_no_table_or_is_complete() {
    // ext4 only: a small disk, many places
    let ext = ext4_4k();
    let d = gpt_disk(28, 512, &[(1, 24, &ext), (25, 2, &{ let mut s = common::content(4, MIB as usize); s[4086..4096].copy_from_slice(b"SWAPSPACE2"); s })]);
    let want = files(&d, MIB, 24 * MIB);
    faults(&|| system(d.clone(), 512, dirt(40 * MIB), 4096), json!({}), 40, &|f| {
        let t = f.data("target");
        let now = partitions(&t, 4096);
        assert!(files(&t, now[0].0, now[0].1) == want && slice(&t, (now[1].0, MIB)) == &d[25 * MIB as usize..26 * MIB as usize]);
    });
    // with a new FAT32
    let d = linux_disk(fat16());
    let want = fat_tree(&fat16());
    faults(&|| system(d.clone(), 512, vec![0x55; 292 * MIB as usize], 4096), json!({}), 20, &|f| {
        let t = f.data("target");
        let now = partitions(&t, 4096);
        assert!(fat_tree(slice(&t, now[0])) == want);
        fsck(slice(&t, now[0]), 4096, now[0].0 / 4096);
    });
}

/// Damaged FAT volumes never crash the plan, and a copy that ends well has the files that the reader gives.
#[test]
fn damaged_fat_volumes() {
    let mut rng = Rng(80);
    let good = fat16();
    let (mut done, mut no) = (0, 0);
    for round in 0..150 {
        let mut fat = good.clone();
        for _ in 0..1 + rng.below(4) {
            let area = [90, 4 * 512 + 40 * 512, 60 * 512][rng.below(3) as usize].min(fat.len());
            let at = rng.below(area as u64) as usize;
            fat[at] = rng.next() as u8;
        }
        let f = system(gpt_disk(8, 4096, &[(1, 4, &fat)]), 4096, vec![0; 48 * MIB as usize], 512);
        let end = f.apply(clone_request(&f, &["target"], json!({})));
        assert_ne!(end["code"], "engine", "round {round}: {end}");
        if end["event"] != "done" {
            no += 1;
            continue;
        }
        done += 1;
        let t = f.data("target");
        let now = partitions(&t, 512)[0];
        if fs::open(common::Patched::new(fat.clone())).is_ok_and(|v| v.kind() != Kind::Fat32) {
            let mut padded = fat.clone();
            padded.resize(4 * MIB as usize, 0);
            assert_eq!(fat_tree(&padded).0, fat_tree(slice(&t, now)).0, "round {round}");
        }
    }
    assert!(done > 40 && no > 10, "{done} {no}");
}

/// The sample exFAT volume, with areas that are on whole sectors of 4096 bytes: clusters of 4096 bytes, the FAT at 128 KiB.
fn exfat_4k() -> Vec<u8> {
    const CS: usize = 4096;
    let (fat_at, heap, clusters) = (256usize, 512usize, 64usize);
    let mut d = vec![0u8; heap * 512 + clusters * CS];
    let b = &mut d[..512];
    b[..3].copy_from_slice(&[0xEB, 0x76, 0x90]);
    b[3..11].copy_from_slice(b"EXFAT   ");
    common::p64(b, 72, ((heap * 512 + clusters * CS) / 512) as u64);
    p32(b, 80, fat_at as u32);
    p32(b, 84, 8);
    p32(b, 88, heap as u32);
    p32(b, 92, clusters as u32);
    p32(b, 96, 4);
    p32(b, 100, 0xCAFE_F00D);
    p16(b, 104, 0x100);
    (b[108], b[109], b[110]) = (9, 3, 1);
    p16(b, 510, 0xAA55);
    let sum = d[..11 * 512].iter().enumerate().filter(|(i, _)| !matches!(i, 106 | 107 | 112)).fold(0u32, |s, (_, c)| s.rotate_right(1).wrapping_add(u32::from(*c)));
    for i in 0..128 {
        p32(&mut d, 11 * 512 + i * 4, sum);
    }
    let region = d[..12 * 512].to_vec();
    d[12 * 512..24 * 512].copy_from_slice(&region);
    let fat = fat_at * 512;
    // cluster 2: bitmap, 3: up-case table, 4: root, 5 and 6: a file
    for (c, next) in [(0, 0xFFFF_FFF8u32), (1, !0), (2, !0), (3, !0), (4, !0), (5, 6), (6, !0)] {
        p32(&mut d, fat + c * 4, next);
    }
    let at = |c: usize| heap * 512 + (c - 2) * CS;
    d[at(2)] = 0x1F;
    let file = common::content(80, 6000);
    d[at(5)..at(5) + file.len()].copy_from_slice(&file);
    let root = at(4);
    d[root] = 0x81;
    p32(&mut d, root + 20, 2);
    common::p64(&mut d, root + 24, 8);
    d[root + 32] = 0x82;
    p32(&mut d, root + 52, 3);
    common::p64(&mut d, root + 56, 128);
    let mut set = [0u8; 96];
    (set[0], set[1], set[32], set[33], set[35], set[64]) = (0x85, 2, 0xC0, 1, 5, 0xC1);
    common::p64(&mut set, 40, 6000);
    p32(&mut set, 52, 5);
    common::p64(&mut set, 56, 6000);
    for (i, c) in "a.bin".encode_utf16().enumerate() {
        set[66 + i * 2..68 + i * 2].copy_from_slice(&c.to_le_bytes());
    }
    let check = set.iter().enumerate().filter(|(i, _)| *i != 2 && *i != 3).fold(0u16, |s, (_, c)| s.rotate_right(1).wrapping_add(u16::from(*c)));
    p16(&mut set, 2, check);
    d[root + 64..root + 160].copy_from_slice(&set);
    d
}

/// Both boot regions of an exFAT volume have the sector size, a good checksum and the same bytes.
fn exfat_boot(d: &[u8], sector: usize) {
    assert_eq!((&d[3..11], 1usize << d[108]), (&b"EXFAT   "[..], sector));
    assert_eq!(1usize << (d[108] + d[109]), 4096, "the size of a cluster stays");
    let sum = d[..11 * sector].iter().enumerate().filter(|(i, _)| !matches!(i, 106 | 107 | 112)).fold(0u32, |s, (_, c)| s.rotate_right(1).wrapping_add(u32::from(*c))).to_le_bytes();
    assert!(d[11 * sector..12 * sector].chunks(4).all(|c| c == sum), "the checksum");
    assert!(d[..12 * sector] == d[12 * sector..24 * sector], "the copy of the boot region");
}

fn exfat_files(d: &[u8]) -> Vec<(String, Vec<u8>)> {
    let v = fs::open(common::Patched::new(d.to_vec())).unwrap();
    assert_eq!(v.kind(), Kind::Exfat);
    common::walk(&*v, fs::Walk::default()).into_iter().filter(|e| !e.folder).map(|e| (e.path.clone(), common::read_all(&*v, &e))).collect()
}

#[test]
fn exfat_goes_to_sectors_of_4096_bytes_and_back() {
    let volume = exfat_4k();
    let want = exfat_files(&volume);
    assert_eq!((want.len(), want[0].1.len()), (1, 6000));
    let d = gpt_disk(mibs(&volume) + 2, 512, &[(1, mibs(&volume), &volume)]);
    let f = system(d, 512, dirt(64 * MIB), 4096);
    let done = f.apply(clone_request(&f, &["target"], json!({"new_ids": true})));
    assert_eq!((done["event"].as_str(), done["checked"].as_bool()), (Some("done"), Some(true)), "{done}");
    let t = f.data("target");
    let now = partitions(&t, 4096)[0];
    exfat_boot(slice(&t, now), 4096);
    assert_eq!(exfat_files(slice(&t, now)), want);

    let back = system(t.clone(), 4096, dirt(64 * MIB), 512);
    let done = back.apply(clone_request(&back, &["target"], json!({})));
    assert_eq!(done["event"], "done", "{done}");
    let b = back.data("target");
    let again = partitions(&b, 512)[0];
    exfat_boot(slice(&b, again), 512);
    assert_eq!(exfat_files(slice(&b, again)), want);

    // a boot region with a wrong checksum is not made good
    let mut wrong = volume.clone();
    wrong[200] ^= 1;
    let f = system(gpt_disk(mibs(&wrong) + 2, 512, &[(1, mibs(&wrong), &wrong)]), 512, dirt(64 * MIB), 4096);
    assert_eq!(refused(&f.plan(clone_request(&f, &["target"], json!({})))), ["sector"]);
}
