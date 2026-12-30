//! ConquerorDiskWrite: `edit`, `serial`, `clear`, `layout` and `format_fat32` on disks in memory, with stops, power losses and write errors.
#![cfg(feature = "write")]
mod common;
mod write_common;

use common::{p16, p32, p64, parts, put};
use conqueror_disk::dev::MemDev;
use conqueror_disk::fs::{self, Kind};
use conqueror_disk::table::{self, crc32, guid_text, Style, Table};
use serde_json::{json, Value};
use write_common::*;

const EFI: &str = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b";
const LINUX: &str = "0fc63daf-8483-4772-8e79-3d69d8477de4";
const BASIC: &str = "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7";
const ID: &str = "11223344-5566-4788-99aa-bbccddeeff00";

fn fake(data: Vec<u8>, sector: u32) -> Fake {
    let f = Fake::default();
    f.add("disk", data, sector);
    f
}
fn request(f: &Fake, mut r: Value) -> Value {
    r["targets"] = json!([f.request_disk("disk")]);
    r
}
fn run(f: &Fake, r: Value) -> Value {
    f.apply(request(f, r))
}
fn plan(f: &Fake, r: Value) -> Value {
    f.plan(request(f, r))
}
/// The checks that refuse the plan.
fn refused(p: &Value) -> Vec<String> {
    let list = p["checks"].as_array().unwrap_or_else(|| panic!("no plan: {p}"));
    list.iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap().to_string()).collect()
}
fn table_of(data: &[u8], sector: u32) -> Table {
    table::read(&MemDev(data.to_vec(), sector))
}
fn same_copies(data: &[u8], sector: u32) {
    let dev = MemDev(data.to_vec(), sector);
    let t = table::read(&dev);
    assert_eq!(t.differences(&dev), Vec::<String>::new());
}
/// All bytes outside of these ranges are the same.
fn only(before: &[u8], after: &[u8], ranges: &[(u64, u64)], at: &str) {
    assert_eq!(before.len(), after.len());
    for (n, (a, b)) in before.chunks(4096).zip(after.chunks(4096)).enumerate().filter(|(_, (a, b))| a != b) {
        for i in (0..a.len()).filter(|i| a[*i] != b[*i]).map(|i| n * 4096 + i) {
            assert!(ranges.iter().any(|r| (r.0..r.0 + r.1).contains(&(i as u64))), "{at}: byte {i} changed outside of the plan");
        }
    }
}
fn table_ranges(data: &[u8], sector: u32) -> Vec<(u64, u64)> {
    table::areas(&MemDev(data.to_vec(), sector))
}
fn three(sector: u64) -> Vec<u8> {
    let mut d = gpt_disk(16, sector, &[(1, 2, b"one"), (3, 4, b"two"), (8, 7, b"three")]);
    // sectors that nobody uses have bytes too
    let free = (7 * MIB) as usize;
    put(&mut d, free, &common::content(9, MIB as usize));
    d
}

/// Runs a request with each fault at many places. `good` proves the end state, and `after` a state after a fault.
fn faults(what: &str, start: &dyn Fn() -> Fake, r: &Value, allowed: &[(u64, u64)], after: &dyn Fn(&[u8], &str), good: &dyn Fn(&[u8], &str)) {
    let f = start();
    let before = f.data("disk");
    let done = run(&f, r.clone());
    assert_eq!(done["event"], "done", "{what}: {done}");
    assert_eq!(done["checked"], true);
    good(&f.data("disk"), what);
    only(&before, &f.data("disk"), allowed, what);
    let calls = f.faults.lock().unwrap().calls;
    let mut rng = common::Rng(5);
    let mut places: Vec<usize> = if calls <= 40 { (1..=calls).collect() } else { (0..30).map(|_| 1 + rng.below(calls as u64) as usize).collect() };
    places.extend((0..6).map(|n| calls.saturating_sub(n).max(1)));
    for fault in ["stop", "die", "fail"] {
        for &place in &places {
            for seed in 0..if fault == "die" && calls <= 40 { 6 } else { 1 } {
                let at = format!("{what}, {fault} at {place} of {calls}, seed {seed}");
                let mut f = start();
                {
                    let mut x = f.faults.lock().unwrap();
                    x.seed = (place + 100 * seed) as u64;
                    match fault {
                        "stop" => x.stop_at = Some(place),
                        "die" => x.die_at = Some(place),
                        _ => f.disk("disk").lock().unwrap().fail_from = Some(place),
                    }
                }
                let end = run(&f, r.clone());
                let data = f.data("disk");
                only(&before, &data, allowed, &at);
                if end["event"] == "done" {
                    good(&data, &at);
                } else {
                    after(&data, &at);
                }
                f.again();
                f.disk("disk").lock().unwrap().fail_from = None;
                let again = run(&f, r.clone());
                assert_eq!(again["event"], "done", "{at}, the second run: {again}, after {end}");
                good(&f.data("disk"), &at);
                only(&before, &f.data("disk"), allowed, &at);
            }
        }
    }
}

#[test]
fn edit_changes_one_entry_of_a_gpt() {
    for sector in [512u64, 4096] {
        let f = fake(three(sector), sector as u32);
        let before = f.data("disk");
        let edits = json!([{"number": 2, "type": LINUX, "name": "Daten ü", "guid": ID, "attributes": {"set": ["read_only", "required"], "clear": ["hidden"]}}, {"number": 3, "hidden": true}]);
        let r = json!({"op": "edit", "edits": edits});
        let p = plan(&f, r.clone());
        assert_eq!((p["can_apply"].as_bool(), p["loses_data"].as_bool(), p["op"].as_str()), (Some(true), Some(false), Some("edit")), "{p}");
        assert!(f.disk("disk").lock().unwrap().writes.is_empty());
        let done = run(&f, r);
        assert_eq!(done["event"], "done", "{done}");
        let after = f.data("disk");
        same_copies(&after, sector as u32);
        only(&before, &after, &table_ranges(&before, sector as u32), "edit");
        // sector 0 does not change
        assert_eq!(before[..sector as usize], after[..sector as usize]);
        let (old, new) = (table_of(&before, sector as u32), table_of(&after, sector as u32));
        let (old, new) = (&old.gpt().unwrap().entries, &new.gpt().unwrap().entries);
        assert_eq!(old[0], new[0]);
        assert_eq!((guid_text(&new[1].type_guid), guid_text(&new[1].guid), new[1].name.as_str(), new[1].attributes), (LINUX.into(), ID.into(), "Daten ü", 1 << 60 | 1));
        assert_eq!((new[1].first_lba, new[1].last_lba), (old[1].first_lba, old[1].last_lba));
        assert_eq!((new[2].attributes, new[2].guid, new[2].name.as_str()), (3 << 62, old[2].guid, "part"));
        // only the two partitions of the change are locked
        assert_eq!(f.disk("disk").lock().unwrap().locks, vec![(3 * MIB, 4 * MIB), (8 * MIB, 7 * MIB)]);
        // the copy goes first
        let writes = f.disk("disk").lock().unwrap().writes.clone();
        assert!(writes[0].0 > 15 * MIB && writes[1].0 == 16 * MIB - sector && writes[3].0 == sector, "{writes:?}");
        // back to visible, with a new GUID
        assert_eq!(run(&f, json!({"op": "edit", "edits": [{"number": 3, "hidden": false, "guid": "new"}]}))["event"], "done");
        let t = table_of(&f.data("disk"), sector as u32);
        let e = &t.gpt().unwrap().entries[2];
        assert!(e.attributes == 0 && e.guid != old[2].guid && e.guid[7] >> 4 == 4);
    }
}

/// A GPT with entries of 256 bytes, a longer header and values that this program does not know.
fn odd_gpt() -> Vec<u8> {
    let mut d = three(512);
    let sectors = d.len() as u64 / 512;
    let mut list = vec![0u8; 64 * 256];
    for i in 0..3 {
        let e = d[1024 + i * 128..1024 + (i + 1) * 128].to_vec();
        put(&mut list, i * 256, &e);
        put(&mut list, i * 256 + 128, &common::content(70 + i as u64, 128));
    }
    for (my, at) in [(1u64, 2u64), (sectors - 1, sectors - 33)] {
        let h = my as usize * 512;
        p32(&mut d, h + 12, 120);
        put(&mut d, h + 92, b"values of the future.......!");
        p32(&mut d, h + 80, 64);
        p32(&mut d, h + 84, 256);
        p32(&mut d, h + 88, crc32(&list));
        p32(&mut d, h + 16, 0);
        let sum = crc32(&d[h..h + 120]);
        p32(&mut d, h + 16, sum);
        put(&mut d, at as usize * 512, &list);
    }
    d
}

#[test]
fn edit_keeps_what_it_does_not_know() {
    let f = fake(odd_gpt(), 512);
    let before = f.data("disk");
    assert_eq!(run(&f, json!({"op": "edit", "edits": [{"number": 2, "name": "x"}]}))["event"], "done");
    let after = f.data("disk");
    same_copies(&after, 512);
    let sectors = after.len() / 512;
    for (header, list) in [(512, 1024), ((sectors - 1) * 512, (sectors - 33) * 512)] {
        assert_eq!(before[header + 20..header + 88], after[header + 20..header + 88]);
        assert_eq!(before[header + 92..header + 512], after[header + 92..header + 512]);
        let name = list + 256 + 56..list + 256 + 128;
        for i in list..list + 64 * 256 {
            assert!(before[i] == after[i] || name.contains(&i));
        }
    }
    assert_eq!(table_of(&after, 512).gpt().unwrap().entries[1].name, "x");
}

#[test]
fn edit_after_each_fault_has_the_old_or_the_new_table() {
    for sector in [512u32, 4096] {
        let r = json!({"op": "edit", "edits": [{"number": 1, "type": EFI, "name": "a long name of a partition"}, {"number": 3, "guid": ID, "hidden": true}]});
        let start = move || fake(three(sector.into()), sector);
        let whole = start();
        let before = whole.data("disk");
        assert_eq!(run(&whole, r.clone())["event"], "done");
        let want = whole.data("disk");
        let entries = |d: &[u8]| table_of(d, sector).gpt().filter(|g| g.ok()).unwrap_or_else(|| panic!("no table")).entries.clone();
        let (old, new) = (entries(&before), entries(&want));
        let allowed = table_ranges(&before, sector);
        faults("edit of a GPT", &start, &r, &allowed, &|d, at| {
            let have = entries(d);
            assert!(have == old || have == new, "{at}");
        }, &|d, at| assert!(d == want, "{at}"));
    }
}

fn mbr_disk(sector: usize) -> Vec<u8> {
    let mut d = parts::mbr(8192, sector);
    let mut rng = common::Rng(3);
    // the contents of the partitions, so a write into them shows
    for (first, count) in [(64, 100), (202, 50), (302, 40), (600, 1000)] {
        d[first * sector..(first + count) * sector].iter_mut().for_each(|b| *b = rng.next() as u8);
    }
    parts::mbr_entry(&mut d, 478, 0, 0x0C, 600, 1000);
    put(&mut d, 0, b"boot code of somebody");
    d
}

#[test]
fn edit_of_an_mbr_changes_single_bytes() {
    for sector in [512usize, 4096] {
        let f = fake(mbr_disk(sector), sector as u32);
        let before = f.data("disk");
        let r = json!({"op": "edit", "edits": [{"number": 3, "active": true, "hidden": true}, {"number": 1, "type": "0x17"}, {"number": 6, "type": "0x07"}]});
        let p = plan(&f, r.clone());
        assert!(p["can_apply"] == true && p["checks"].as_array().unwrap().iter().any(|c| c["id"] == "boot"), "{p}");
        assert_eq!(run(&f, r)["event"], "done");
        let after = f.data("disk");
        let changed: Vec<(usize, u8)> = (0..before.len()).filter(|i| before[*i] != after[*i]).map(|i| (i, after[i])).collect();
        assert_eq!(changed, vec![(446, 0), (450, 0x17), (478, 0x80), (482, 0x1C), (300 * sector + 450, 0x07)]);
        assert_eq!(run(&f, json!({"op": "edit", "edits": [{"number": 1, "hidden": false}, {"number": 3, "active": false, "hidden": false}]}))["event"], "done");
        let t = table_of(&f.data("disk"), sector as u32).mbr.unwrap();
        assert_eq!([t.entries[0].kind, t.entries[0].boot, t.entries[2].kind, t.entries[2].boot], [0x07, 0, 0x0C, 0]);
    }
    // each fault leaves each partition with its old or its new type
    let r = json!({"op": "edit", "edits": [{"number": 5, "type": "0x07"}, {"number": 6, "hidden": false, "active": false}, {"number": 1, "hidden": true}]});
    assert_eq!(refused(&plan(&fake(mbr_disk(512), 512), r)), ["type"]);
    let r = json!({"op": "edit", "edits": [{"number": 5, "type": "0x07"}, {"number": 6, "type": "0x8e"}, {"number": 1, "hidden": true}]});
    let before = mbr_disk(512);
    faults("edit of an MBR", &|| fake(mbr_disk(512), 512), &r, &[(0, 512), (200 * 512, 512), (300 * 512, 512)], &|d, at| {
        let m = table_of(d, 512).mbr.unwrap_or_else(|| panic!("{at}: no table"));
        assert!([0x07, 0x17].contains(&m.entries[0].kind) && [0x83, 0x07].contains(&m.logical[0].entry.kind) && [0x82, 0x8E].contains(&m.logical[1].entry.kind), "{at}");
    }, &|d, _| {
        let changed: Vec<(usize, u8)> = (0..d.len()).filter(|i| before[*i] != d[*i]).map(|i| (i, d[i])).collect();
        assert_eq!(changed, vec![(450, 0x17), (200 * 512 + 450, 0x07), (300 * 512 + 450, 0x8E)]);
    });
}

#[test]
fn edit_refuses() {
    let gpt = || fake(three(512), 512);
    let one = |f: &Fake, e: Value| refused(&plan(f, json!({"op": "edit", "edits": [e]})));
    for (e, id) in [
        (json!({"number": 4, "name": "x"}), "number"),
        (json!({"number": 0, "name": "x"}), "number"),
        (json!({"number": 4000, "name": "x"}), "number"),
        (json!({"number": 1, "active": true}), "style"),
        (json!({"number": 1, "type": "0x07"}), "style"),
        (json!({"number": 1, "type": "00000000-0000-0000-0000-000000000000"}), "type"),
        (json!({"number": 1, "type": "e75caf8f-f680-4cee-afa3-b001e56efc2d"}), "type"),
        // the GUID of partition 2, and the one of the disk
        (json!({"number": 1, "guid": "02020202-0202-0202-0202-020202020202"}), "guid_used"),
        (json!({"number": 1, "guid": "09090909-0909-0909-0909-090909090909"}), "guid_used"),
    ] {
        assert_eq!(one(&gpt(), e.clone()), [id], "{e}");
    }
    let mbr = || fake(mbr_disk(512), 512);
    for (e, id) in [
        (json!({"number": 2, "type": "0x07"}), "number"),
        (json!({"number": 4, "type": "0x07"}), "number"),
        (json!({"number": 7, "type": "0x07"}), "number"),
        (json!({"number": 5, "active": true}), "active"),
        (json!({"number": 1, "name": "x"}), "style"),
        (json!({"number": 1, "guid": "new"}), "style"),
        (json!({"number": 1, "attributes": {"set": ["hidden"]}}), "style"),
        (json!({"number": 1, "type": "0x05"}), "type"),
        (json!({"number": 1, "type": "0x00"}), "type"),
        (json!({"number": 1, "type": "0xe7"}), "type"),
        (json!({"number": 5, "hidden": true}), "type"),
    ] {
        assert_eq!(one(&mbr(), e.clone()), [id], "{e}");
    }
    // a disk without a table
    assert_eq!(one(&fake(dirt(16 * MIB), 512), json!({"number": 1, "name": "x"})), ["table"]);
    // the request itself
    for bad in [
        json!({"op": "edit", "edits": []}),
        json!({"op": "edit"}),
        json!({"op": "edit", "edits": [{"number": 1}]}),
        json!({"op": "edit", "edits": [{"number": 1, "attributes": {}}]}),
        json!({"op": "edit", "edits": [{"number": 1, "name": "x", "size": 5}]}),
        json!({"op": "edit", "edits": [{"number": 1, "name": "1234567890123456789012345678901234567"}]}),
        json!({"op": "edit", "edits": [{"number": 1, "type": "efi"}]}),
        json!({"op": "edit", "edits": [{"number": 1, "type": "0x7"}]}),
        json!({"op": "edit", "edits": [{"number": 1, "guid": "{11223344-5566-4788-99aa-bbccddeeff00}"}]}),
        json!({"op": "edit", "edits": [{"number": 1, "attributes": {"set": ["bootable"]}}]}),
        json!({"op": "edit", "edits": [{"number": 1, "attributes": {"set": ["hidden"], "clear": ["hidden"]}}]}),
        json!({"op": "edit", "edits": [{"number": 1, "attributes": {"set": ["hidden"]}, "hidden": false}]}),
        json!({"op": "edit", "edits": [{"number": 1, "type": "0x07", "hidden": true}]}),
        json!({"op": "edit", "edits": [{"number": 1, "active": true}, {"number": 2, "active": true}]}),
        json!({"op": "edit", "edits": [{"number": 1, "name": "x"}, {"number": 1, "name": "y"}]}),
        json!({"op": "edit", "edits": [{"number": 1, "name": "x"}], "source": {}}),
        json!({"op": "edit", "edits": [{"number": 1, "name": "x"}], "options": {}}),
        json!({"op": "serial", "number": 1}),
        json!({"op": "serial", "number": 1, "serial": "xyz"}),
        json!({"op": "serial", "number": 1, "serial": "123"}),
        json!({"op": "clear"}),
        json!({"op": "clear", "style": "apm"}),
        json!({"op": "layout", "parts": [{}]}),
        json!({"op": "layout", "style": "gpt", "parts": []}),
        json!({"op": "layout", "style": "gpt", "parts": [{"size": 5, "share": 5}]}),
        json!({"op": "layout", "style": "gpt", "parts": [{"size": 0}]}),
        json!({"op": "layout", "style": "gpt", "parts": [{"size": u64::MAX}]}),
        json!({"op": "layout", "style": "gpt", "parts": [{"share": 60}, {"share": 41}]}),
        json!({"op": "layout", "style": "gpt", "parts": [{"fs": "ntfs"}]}),
        json!({"op": "layout", "style": "gpt", "parts": [{"label": "x"}]}),
        json!({"op": "layout", "style": "gpt", "parts": [{"type": "swamp"}]}),
        json!({"op": "layout", "style": "gpt", "parts": [{}], "from_table": {}}),
        json!({"op": "layout", "from_table": {}}),
        json!({"op": "format_fat32", "number": 1, "cluster": 3000}),
        json!({"op": "format_fat32", "number": 1, "cluster": 131072}),
        json!({"op": "format_fat32", "number": 1, "label": "a:b"}),
        json!({"op": "format_fat32", "number": 1, "full": 1}),
    ] {
        let end = plan(&gpt(), bad.clone());
        assert_eq!((end["event"].as_str(), end["code"].as_str()), (Some("error"), Some("protocol")), "{bad}: {end}");
    }
    let f = gpt();
    f.add("other", three(512), 512);
    let two = json!({"op": "edit", "edits": [{"number": 1, "name": "x"}], "targets": [f.request_disk("disk"), f.request_disk("other")]});
    assert_eq!(f.plan(two)["code"], "protocol");
}

/// Writes both headers again after a change of a field or of the lists.
fn sign(d: &mut [u8], header: usize) {
    let at = u64::from_le_bytes(d[header + 72..header + 80].try_into().unwrap()) as usize * 512;
    let list = crc32(&d[at..at + 128 * 128]);
    p32(d, header + 88, list);
    p32(d, header + 16, 0);
    let sum = crc32(&d[header..header + 92]);
    p32(d, header + 16, sum);
}

#[test]
fn damaged_and_hostile_tables_stop_an_edit() {
    let good = three(512);
    let last = good.len() - 512;
    let e = json!({"op": "edit", "edits": [{"number": 1, "name": "x"}]});
    let mut cases: Vec<(&str, Vec<u8>)> = Vec::new();
    let mut add = |what, change: &dyn Fn(&mut Vec<u8>)| {
        let mut d = good.clone();
        change(&mut d);
        cases.push((what, d));
    };
    add("a damaged main header", &|d| d[512 + 40] ^= 1);
    add("a damaged copy of the header", &|d| d[last + 40] ^= 1);
    add("no copy", &|d| d[last..].fill(0));
    add("another entry of the main list", &|d| d[1024 + 128 + 60] ^= 1);
    add("another entry of the copy", &|d| d[last - 16384 + 128 + 60] ^= 1);
    add("a place of this entry", &|d| d[1024 + 32] ^= 1);
    add("another disk ID in the copy", &|d| {
        d[last + 56] ^= 1;
        sign(d, last);
    });
    add("the main list inside a partition", &|d| {
        let list = d[1024..1024 + 16384].to_vec();
        put(d, 3 * MIB as usize, &list);
        p64(d, 512 + 72, 3 * MIB / 512);
        sign(d, 512);
    });
    add("the main list over the header", &|d| {
        p64(d, 512 + 72, 1);
        sign(d, 512);
    });
    add("both lists at the same place", &|d| {
        p64(d, last + 72, 2);
        sign(d, last);
    });
    add("two partitions overlap", &|d| {
        for (h, l) in [(512, 1024), (last, last - 16384)] {
            p64(d, l + 40, 4 * MIB / 512);
            sign(d, h);
        }
    });
    add("a hybrid MBR", &|d| parts::mbr_entry(d, 462, 0, 0x07, 2048, 4096));
    for (what, d) in cases {
        let f = fake(d.clone(), 512);
        assert_eq!(refused(&plan(&f, e.clone())), ["table"], "{what}");
        assert_eq!(run(&f, e.clone())["event"], "plan");
        assert!(f.data("disk") == d && f.disk("disk").lock().unwrap().writes.is_empty());
    }
    // an MBR whose second EBR is inside the first logical partition
    let mut d = mbr_disk(512);
    let link = 200 * 512 + 462;
    parts::mbr_entry(&mut d, link, 0, 0x05, 20, 60);
    let inner = 220 * 512;
    d[inner..inner + 512].fill(0);
    parts::mbr_entry(&mut d[inner..], 446, 0, 0x82, 100, 40);
    p16(&mut d, inner + 510, 0xAA55);
    assert_eq!(refused(&plan(&fake(d, 512), json!({"op": "edit", "edits": [{"number": 6, "type": "0x07"}]}))), ["table"]);
}

#[test]
fn random_damage_never_reaches_a_partition() {
    for (n, base) in [three(512), mbr_disk(512), odd_gpt()].into_iter().enumerate() {
        let mut rng = common::Rng(40 + n as u64);
        let areas = table_ranges(&base, 512);
        let mut done = 0;
        for round in 0..600 {
            let mut d = base.clone();
            for _ in 0..1 + rng.below(3) {
                let a = areas[rng.below(areas.len() as u64) as usize];
                // most of a list is empty
                d[(a.0 + rng.below(a.1.min(512))) as usize] = rng.next() as u8;
            }
            // half of the damage has a good checksum
            if n == 0 && rng.below(2) == 0 {
                let last = d.len() - 512;
                for h in [512, last] {
                    if u64::from_le_bytes(d[h + 72..h + 80].try_into().unwrap()) < (d.len() / 512 - 33) as u64 {
                        sign(&mut d, h);
                    }
                }
            }
            let r = match rng.below(3) {
                0 => json!({"op": "edit", "edits": [{"number": 1, "hidden": true}]}),
                1 => json!({"op": "edit", "edits": [{"number": 5, "type": "0x07"}, {"number": 6, "type": "0x07"}]}),
                _ => json!({"op": "edit", "edits": [{"number": 3, "guid": "new", "name": "n"}]}),
            };
            let f = fake(d.clone(), 512);
            let end = run(&f, r);
            assert_ne!(end["code"], "engine", "round {round}: {end}");
            let after = f.data("disk");
            if end["event"] == "done" {
                done += 1;
                only(&d, &after, &table_ranges(&d, 512), &format!("disk {n}, round {round}"));
                let t = table::read(&MemDev(d.clone(), 512));
                for p in t.partitions(&MemDev(d.clone(), 512)) {
                    let r = p.start as usize..(p.start + p.length) as usize;
                    assert!(d[r.clone()] == after[r], "disk {n}, round {round}: partition {}", p.n);
                }
            } else {
                assert!(d == after);
            }
        }
        assert!(done > 5, "{done}");
    }
}

#[test]
fn the_disk_of_the_running_system() {
    let make = |parts: Option<Vec<(u64, u64)>>| {
        let f = fake(three(512), 512);
        let d = f.disk("disk");
        let mut d = d.lock().unwrap();
        d.facts.system = true;
        d.facts.system_parts = parts;
        drop(d);
        f
    };
    let edit = |n: u32| json!({"op": "edit", "edits": [{"number": n, "name": "x"}]});
    let known = || Some(vec![(3 * MIB, 4 * MIB)]);
    assert_eq!(run(&make(known()), edit(1))["event"], "done");
    assert_eq!(refused(&plan(&make(known()), edit(2))), ["system_disk"]);
    // nobody knows what the system uses
    assert_eq!(refused(&plan(&make(None), edit(1))), ["system_disk"]);
    assert_eq!(refused(&plan(&make(Some(Vec::new())), edit(1))), ["system_disk"]);
    // the EFI partition starts the system, also when no fact names it
    let f = make(None);
    let mut data = f.data("disk");
    let last = data.len() - 512;
    for (h, l) in [(512, 1024), (last, last - 16384)] {
        put(&mut data, l, &[0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B]);
        sign(&mut data, h);
    }
    let f = fake(data, 512);
    assert_eq!(refused(&plan(&f, edit(1))), Vec::<String>::new());
    let d = f.disk("disk");
    (d.lock().unwrap().facts.system, d.lock().unwrap().facts.system_parts) = (true, known());
    assert_eq!(refused(&plan(&f, edit(1))), ["system_disk"]);
    for r in [json!({"op": "clear", "style": "none"}), json!({"op": "layout", "style": "gpt", "parts": [{}]})] {
        assert_eq!(refused(&plan(&make(known()), r.clone())), ["system_disk"], "{r}");
    }
    assert!(refused(&plan(&make(known()), json!({"op": "serial", "number": 1, "serial": "new"}))).contains(&"system_disk".to_string()));
    assert!(refused(&plan(&make(known()), json!({"op": "format_fat32", "number": 1}))).contains(&"system_disk".to_string()));
    // the active flag also changes the partition that starts the system
    let f = fake(mbr_disk(512), 512);
    let d = f.disk("disk");
    (d.lock().unwrap().facts.system, d.lock().unwrap().facts.system_parts) = (true, Some(vec![(64 * 512, 100 * 512)]));
    assert_eq!(refused(&plan(&f, json!({"op": "edit", "edits": [{"number": 3, "active": true}]}))), ["system_disk"]);
    assert_eq!(refused(&plan(&f, json!({"op": "edit", "edits": [{"number": 3, "hidden": true}]}))), Vec::<String>::new());
}

#[test]
fn mounted_volumes_and_other_facts() {
    let mount = |f: &Fake, start: u64, name: &str| {
        f.disk("disk").lock().unwrap().facts.mounted.push(conqueror_disk::write::dev::Mount { start, length: MIB, name: name.into() })
    };
    let r = json!({"op": "edit", "edits": [{"number": 2, "name": "x"}]});
    let f = fake(three(512), 512);
    // a busy volume that the change does not touch
    mount(&f, MIB, "busy one");
    assert_eq!(run(&f, r.clone())["event"], "done");
    mount(&f, 3 * MIB, "idle two");
    let p = plan(&f, r.clone());
    assert!(p["can_apply"] == true && p["checks"][0]["id"] == "mounted" && p["checks"][0]["status"] == "warn", "{p}");
    mount(&f, 3 * MIB, "busy two");
    assert_eq!(refused(&plan(&f, r.clone())), ["mounted"]);
    assert_eq!(refused(&plan(&f, json!({"op": "clear", "style": "gpt"}))), ["mounted", "mounted"]);
    let f = fake(three(512), 512);
    (f.disk("disk").lock().unwrap().facts.twin, f.disk("disk").lock().unwrap().facts.read_only) = (true, true);
    assert_eq!(refused(&plan(&f, r.clone())), ["unique", "read_only"]);
    // a plan is for one state of the disk
    let f = fake(three(512), 512);
    let mut q = request(&f, r);
    (q["v"], q["do"], q["plan"]) = (json!(1), json!("apply"), json!("0"));
    assert_eq!(f.run(&q).pop().unwrap()["code"], "changed");
    q["targets"][0]["expect"]["layout"] = json!("0");
    assert_eq!(f.run(&q).pop().unwrap()["code"], "identity");
    assert!(f.disk("disk").lock().unwrap().writes.is_empty());
}

/// The test volume has no signature in front of its serial number.
fn fat(bits: u32) -> Vec<u8> {
    let mut v = common::fat::build(bits).data;
    if bits == 32 {
        (v[66], v[6 * 512 + 66]) = (0x29, 0x29);
    } else {
        v[38] = 0x29;
    }
    v
}
fn fat32_disk(sector: u64) -> (Vec<u8>, u64) {
    let fat = fat(32);
    let mib = (fat.len() as u64).div_ceil(MIB) + 3;
    (gpt_disk(mib + 2, sector, &[(1, mib, &fat)]), mib * MIB)
}
fn ntfs_disk(sector: u64) -> (Vec<u8>, u64) {
    let mut v = common::ntfs::build().data;
    let boot = v[..512].to_vec();
    let at = u64::from_le_bytes(boot[40..48].try_into().unwrap()) as usize * 512;
    put(&mut v, at, &boot);
    let mib = (v.len() as u64).div_ceil(MIB) + 1;
    (gpt_disk(mib + 2, sector, &[(1, mib, &v)]), mib * MIB)
}
fn exfat_disk(sector: u64) -> (Vec<u8>, u64) {
    let v = common::exfat::build().data;
    let mib = (v.len() as u64).div_ceil(MIB) + 1;
    (gpt_disk(mib + 2, sector, &[(1, mib, &v)]), mib * MIB)
}
fn crc32c(data: &[u8]) -> u32 {
    !data.iter().fold(!0u32, |c, b| (0..8).fold(c ^ u32::from(*b), |c, _| if c & 1 != 0 { 0x82F6_3B78 ^ (c >> 1) } else { c >> 1 }))
}
/// The places of the superblocks of the test volume.
const SUPERS: [usize; 3] = [1024, 513 * 1024, (1 + 3 * 512) * 1024];
fn ext_disk(sector: u64, sums: bool) -> (Vec<u8>, u64) {
    let mut v = common::ext::build().data;
    for at in SUPERS {
        assert_eq!(v[at + 56..at + 58], [0x53, 0xEF], "a superblock at {at}");
        // the volume of the other tests has the feature uninit_bg
        v[at + 0x64] &= !0x10;
        if sums {
            v[at + 0x65] |= 0x04;
            v[at + 0x61] |= 0x20;
            p32(&mut v, at + 0x270, 0x1234_5678);
            let sum = !crc32c(&v[at..at + 1020]);
            p32(&mut v, at + 1020, sum);
        }
    }
    let mib = (v.len() as u64).div_ceil(MIB) + 1;
    (gpt_disk(mib + 2, sector, &[(1, mib, &v)]), mib * MIB)
}
fn ext_good(d: &[u8], uuid: &[u8], sums: bool, at: &str) {
    for s in SUPERS {
        let sb = &d[MIB as usize + s..MIB as usize + s + 1024];
        assert!(sb[0x68..0x78] == *uuid, "{at}: the UUID at {s}");
        assert!(!sums || sb[1020..1024] == (!crc32c(&sb[..1020])).to_le_bytes(), "{at}: the checksum at {s}");
    }
}

#[test]
fn serial_numbers() {
    for sector in [512u32, 4096] {
        let part = MIB as usize;
        // NTFS: 8 bytes, in both boot sectors
        let (disk, length) = ntfs_disk(sector.into());
        let copy = part + u64::from_le_bytes(disk[part + 40..part + 48].try_into().unwrap()) as usize * 512;
        let f = fake(disk.clone(), sector);
        let done = run(&f, json!({"op": "serial", "number": 1, "serial": "0123456789ABCDEF"}));
        assert_eq!((done["event"].as_str(), done["targets"][0]["parts"][0]["fs"].as_str()), (Some("done"), Some("ntfs")), "{done}");
        let d = f.data("disk");
        for at in [part, copy] {
            assert_eq!(d[at + 0x48..at + 0x50], [0xEF, 0xCD, 0xAB, 0x89, 0x67, 0x45, 0x23, 0x01]);
        }
        only(&disk, &d, &[((part + 0x48) as u64, 8), ((copy + 0x48) as u64, 8)], "ntfs");
        assert_eq!(files(&d, MIB, length), files(&disk, MIB, length));

        // FAT32: 4 bytes, in both boot sectors
        let (disk, length) = fat32_disk(sector.into());
        let f = fake(disk.clone(), sector);
        assert_eq!(run(&f, json!({"op": "serial", "number": 1, "serial": "1A2B-3C4D"}))["event"], "done");
        let d = f.data("disk");
        assert_eq!(d[part + 67..part + 71], [0x4D, 0x3C, 0x2B, 0x1A]);
        only(&disk, &d, &[((part + 67) as u64, 4), ((part + 6 * 512 + 67) as u64, 4)], "fat32");
        assert_eq!(files(&d, MIB, length), files(&disk, MIB, length));

        // exFAT: both regions, with their checksums
        let (disk, length) = exfat_disk(sector.into());
        let f = fake(disk.clone(), sector);
        assert_eq!(run(&f, json!({"op": "serial", "number": 1, "serial": "new"}))["event"], "done");
        let d = f.data("disk");
        assert_ne!(d[part + 100..part + 104], disk[part + 100..part + 104]);
        for r in [part, part + 12 * 512] {
            let sum = conqueror_disk_sum(&d[r..r + 11 * 512]);
            assert_eq!(d[r + 100..r + 104], d[part + 100..part + 104]);
            assert!(d[r + 11 * 512..r + 12 * 512].chunks(4).all(|c| c == sum.to_le_bytes()));
        }
        assert_eq!(files(&d, MIB, length), files(&disk, MIB, length));

        // ext4: the UUID in each superblock
        for sums in [false, true] {
            let (disk, length) = ext_disk(sector.into(), sums);
            let f = fake(disk.clone(), sector);
            let done = run(&f, json!({"op": "serial", "number": 1, "serial": ID}));
            assert_eq!(done["event"], "done", "{done}");
            let d = f.data("disk");
            ext_good(&d, &(0..16).map(|i| u8::from_str_radix(&ID.replace('-', "")[i * 2..i * 2 + 2], 16).unwrap()).collect::<Vec<_>>(), sums, "ext4");
            let places: Vec<(u64, u64)> = SUPERS.iter().flat_map(|s| [((part + s + 0x68) as u64, 16), ((part + s + 1020) as u64, 4)]).collect();
            only(&disk, &d, &places, "ext4");
            assert_eq!(files(&d, MIB, length), files(&disk, MIB, length));
        }
    }
}
fn conqueror_disk_sum(region: &[u8]) -> u32 {
    region.iter().enumerate().filter(|(i, _)| ![106, 107, 112].contains(i)).fold(0u32, |s, (_, b)| s.rotate_right(1).wrapping_add(u32::from(*b)))
}

#[test]
fn serial_after_each_fault() {
    let sb = |at: usize| (MIB + at as u64, 1024);
    for sector in [512u32, 4096] {
        let r = |s: &str| json!({"op": "serial", "number": 1, "serial": s});
        let boot = |copy: usize| {
            // one of the two boot sectors is complete at each moment
            move |d: &[u8], at: &str| assert!([0, copy].iter().any(|c| d[MIB as usize + c + 510..MIB as usize + c + 512] == [0x55, 0xAA]), "{at}")
        };
        let whole = |make: &dyn Fn() -> Vec<u8>, r: &Value| {
            let f = fake(make(), sector);
            assert_eq!(run(&f, r.clone())["event"], "done");
            f.data("disk")
        };
        let disk = ntfs_disk(sector.into()).0;
        let ntfs = || disk.clone();
        let (want, zone) = (whole(&ntfs, &r("0011223344556677")), [(MIB, ntfs_disk(sector.into()).1)]);
        faults("NTFS", &|| fake(ntfs(), sector), &r("0011223344556677"), &zone, &boot(0), &|d, at| assert!(d == want, "{at}"));
        let disk = fat32_disk(sector.into()).0;
        let fat32 = || disk.clone();
        let want = whole(&fat32, &r("00112233"));
        faults("FAT32", &|| fake(fat32(), sector), &r("00112233"), &[(MIB, 4096)], &boot(6 * 512), &|d, at| assert!(d == want, "{at}"));
        let disk = exfat_disk(sector.into()).0;
        let ex = || disk.clone();
        let want = whole(&ex, &r("00112233"));
        faults("exFAT", &|| fake(ex(), sector), &r("00112233"), &[(MIB, 24 * 512)], &|d, at| {
            let region = |r: usize| conqueror_disk_sum(&d[r..r + 11 * 512]).to_le_bytes() == d[r + 11 * 512..r + 11 * 512 + 4];
            assert!(region(MIB as usize) || region(MIB as usize + 12 * 512), "{at}: no good boot region");
        }, &|d, at| assert!(d == want, "{at}"));
        let disk = ext_disk(sector.into(), true).0;
        let ext = || disk.clone();
        for id in [ID, "new"] {
            faults("ext4", &|| fake(ext(), sector), &r(id), &SUPERS.map(sb), &|d, at| {
                let good = SUPERS.iter().any(|s| {
                    let sb = &d[MIB as usize + s..MIB as usize + s + 1024];
                    sb[1020..1024] == (!crc32c(&sb[..1020])).to_le_bytes()
                });
                assert!(good, "{at}: no good superblock");
            }, &|d, at| {
                let at0 = MIB as usize + 1024 + 0x68;
                ext_good(d, &d[at0..at0 + 16], true, at);
            });
        }
    }
}

#[test]
fn serial_refuses() {
    let part = MIB as usize;
    let case = |disk: Vec<u8>, s: &str| refused(&plan(&fake(disk, 512), json!({"op": "serial", "number": 1, "serial": s})));
    assert_eq!(case(ntfs_disk(512).0, "1234ABCD"), ["serial_form"]);
    assert_eq!(case(fat32_disk(512).0, "0123456789ABCDEF"), ["serial_form"]);
    assert_eq!(case(ext_disk(512, false).0, "1234ABCD"), ["serial_form"]);
    assert_eq!(case(three(512), "new"), ["fs"]);
    assert_eq!(refused(&plan(&fake(three(512), 512), json!({"op": "serial", "number": 9, "serial": "new"}))), ["number"]);
    let ext = |change: &dyn Fn(&mut [u8])| {
        let mut d = ext_disk(512, false).0;
        for s in SUPERS {
            change(&mut d[part + s..part + s + 1024]);
        }
        case(d, "new")
    };
    assert_eq!(ext(&|s| s[0x65] |= 0x04), ["uuid_sums"]);
    assert_eq!(ext(&|s| s[0x64] |= 0x10), ["uuid_sums"]);
    assert_eq!(ext(&|s| s[0x5D] |= 0x08), ["uuid_sums"]);
    assert_eq!(ext(&|s| s[0x60] |= 0x04), ["volume"]);
    assert_eq!(ext(&|s| s[0x60] |= 0x08), ["fs"]);
    assert_eq!(ext(&|s| p32(s, 4, 0xFFFF_FFFF)), ["volume"]);
    assert_eq!(ext(&|s| p32(s, 32, 1)), ["volume"]);
    assert_eq!(ext(&|s| p32(s, 24, 99)), ["volume"]);
    // a wrong checksum, and a damaged copy
    let mut d = ext_disk(512, true).0;
    d[part + 1024 + 200] ^= 1;
    assert_eq!(case(d, "new"), ["volume"]);
    let mut d = ext_disk(512, true).0;
    d[part + SUPERS[1] + 56] ^= 1;
    assert_eq!(case(d, "new"), ["volume"]);
    // boot sectors with sizes that are not possible
    for (make, at) in [(ntfs_disk as fn(u64) -> (Vec<u8>, u64), 40), (exfat_disk, 72)] {
        for v in [0, u64::MAX, 1 << 40] {
            let mut d = make(512).0;
            p64(&mut d, part + at, v);
            assert_eq!(case(d, "new"), ["volume"]);
        }
    }
    let mut d = fat32_disk(512).0;
    p32(&mut d, part + 32, u32::MAX);
    assert_eq!(case(d, "new"), ["volume"]);
    // random damage in the first sectors never leads to a write outside of the partition
    let mut rng = common::Rng(8);
    for (make, len) in [(ntfs_disk as fn(u64) -> (Vec<u8>, u64), 512), (exfat_disk, 512), (fat32_disk, 512), (|s| ext_disk(s, false), 2048)] {
        for _ in 0..60 {
            let (mut d, length) = make(512);
            for _ in 0..1 + rng.below(4) {
                d[part + if len == 2048 { 1024 } else { 0 } + rng.below(300) as usize] = rng.next() as u8;
            }
            let f = fake(d.clone(), 512);
            let end = run(&f, json!({"op": "serial", "number": 1, "serial": "new"}));
            assert_ne!(end["code"], "engine", "{end}");
            only(&d, &f.data("disk"), &[(MIB, length)], "a damaged volume");
        }
    }
}

#[test]
fn a_volume_without_a_table_has_the_number_0() {
    let mut d = fat(16);
    d.resize(d.len().next_multiple_of(512) + 5 * 512, 0);
    let f = fake(d, 512);
    let done = run(&f, json!({"op": "serial", "number": 0, "serial": "AABBCCDD"}));
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(f.data("disk")[39..43], [0xDD, 0xCC, 0xBB, 0xAA]);
}

#[test]
fn clear_removes_the_table_and_the_heads() {
    for sector in [512u32, 4096] {
        for style in ["none", "gpt", "mbr"] {
            let (mut disk, length) = ntfs_disk(sector.into());
            let copy = MIB + u64::from_le_bytes(disk[MIB as usize + 40..MIB as usize + 48].try_into().unwrap()) * 512;
            // bytes in the middle of the partition stay
            let middle = 2 * MIB as usize + 5000;
            disk[middle] = 77;
            let f = fake(disk.clone(), sector);
            let p = plan(&f, json!({"op": "clear", "style": style}));
            assert!(p["loses_data"] == true && p["can_apply"] == true && p["parts"] == json!([]), "{p}");
            let done = run(&f, json!({"op": "clear", "style": style}));
            assert_eq!(done["event"], "done", "{done}");
            let d = f.data("disk");
            let size = d.len() as u64;
            only(&disk, &d, &[(0, 2 * MIB), (MIB + length - MIB, 2 * MIB), (copy / 4096 * 4096, 4096)], style);
            assert!(d[MIB as usize..2 * MIB as usize].iter().all(|b| *b == 0) && d[copy as usize..copy as usize + 512].iter().all(|b| *b == 0));
            let dev = MemDev(d.clone(), sector);
            let t = table::read(&dev);
            match style {
                "gpt" => {
                    assert!(t.style == Style::Gpt && t.differences(&dev).is_empty() && t.gpt().unwrap().entries.is_empty());
                    assert_ne!(t.gpt().unwrap().header.disk_guid, [9; 16]);
                }
                "mbr" => assert!(d[510..512] == [0x55, 0xAA] && d[440..444] != [0; 4] && d[446..510].iter().all(|b| *b == 0)),
                _ => assert!(d[..MIB as usize].iter().all(|b| *b == 0) && t.style == Style::None && d[size as usize - 512..].iter().all(|b| *b == 0)),
            }
        }
    }
    let start = || fake(mbr_big(), 512);
    let ends = [(0, 6 * MIB), (7 * MIB, MIB)];
    faults("clear", &start, &json!({"op": "clear", "style": "gpt"}), &ends, &|_, _| {}, &|d, at| {
        assert!(table_of(d, 512).style == Style::Gpt && d[MIB as usize..MIB as usize + 512].iter().all(|b| *b == 0), "{at}");
    });
    // a table that nobody understands is no reason to keep it
    let mut d = three(512);
    parts::mbr_entry(&mut d, 462, 0, 0x07, 2048, 4096);
    assert_eq!(run(&fake(d, 512), json!({"op": "clear", "style": "none"}))["event"], "done");
}
/// An MBR disk of 8 MiB with one partition of 4 MiB with bytes in it.
fn mbr_big() -> Vec<u8> {
    let mut d = dirt(8 * MIB);
    d[..512].fill(0);
    parts::mbr_entry(&mut d, 446, 0x80, 0x07, 2048, 8192);
    p16(&mut d, 510, 0xAA55);
    d
}

/// The FAT32 of a partition: a reader opens it, it is empty, and its values agree.
fn fat32_good(d: &[u8], start: u64, length: u64, label: &str, at: &str) {
    let p = &d[start as usize..(start + length) as usize];
    let u16at = |o: usize| u64::from(u16::from_le_bytes([p[o], p[o + 1]]));
    let u32at = |o: usize| u64::from(u32::from_le_bytes(p[o..o + 4].try_into().unwrap()));
    let (bps, spc, reserved, fat) = (u16at(11), u64::from(p[13]), u16at(14), u32at(36));
    assert!(p[..3] == [0xEB, 0x58, 0x90] && p[21] == 0xF8 && p[510..512] == [0x55, 0xAA], "{at}: no boot sector");
    assert_eq!((u32at(28), u32at(32) * bps), (start / bps, length), "{at}");
    let clusters = (u32at(32) - reserved - 2 * fat) / spc;
    assert!(clusters >= 65_525, "{at}");
    // the copy of the boot sector, and both FSInfo sectors
    assert_eq!(p[..bps as usize], p[(6 * bps) as usize..(7 * bps) as usize], "{at}");
    for s in [1, 7] {
        let i = (s * bps) as usize;
        assert_eq!((u32at(i), u32at(i + 484), u32at(i + 488), u32at(i + 492), u32at(i + 508)), (0x4161_5252, 0x6141_7272, clusters - 1, 3, 0xAA55_0000), "{at}");
    }
    for f in 0..2 {
        let i = ((reserved + f * fat) * bps) as usize;
        assert_eq!((u32at(i), u32at(i + 4), u32at(i + 8)), (0x0FFF_FFF8, 0x0FFF_FFFF, 0x0FFF_FFFF), "{at}");
        assert!(p[i + 12..i + (fat * bps) as usize].iter().all(|b| *b == 0), "{at}: the FAT is not empty");
    }
    let root = ((reserved + 2 * fat) * bps) as usize;
    let used = if label.is_empty() { 0 } else { 32 };
    assert_eq!(String::from_utf8_lossy(&p[71..82]).trim(), if label.is_empty() { "NO NAME" } else { label }, "{at}");
    assert_eq!(String::from_utf8_lossy(&p[root..root + if used > 0 { 11 } else { 0 }]).trim(), label, "{at}");
    assert!(p[root + used..root + (spc * bps) as usize].iter().all(|b| *b == 0), "{at}: the root folder is not empty");
    let dev = std::sync::Arc::new(MemDev(p.to_vec(), bps as u32));
    let system = fs::open(dev).unwrap_or_else(|e| panic!("{at}: {e:?}"));
    assert_eq!((system.kind(), system.layout().clusters, system.label().as_str()), (Kind::Fat32, clusters, label), "{at}");
    let list = common::walk(&*system, fs::Walk { deleted: true, system: false });
    assert!(list.len() == 1 && list[0].path == "/", "{at}: {list:?}");
}

/// 38 MiB: a partition of 35 MiB with old bytes, and 1 MiB that belongs to somebody else.
fn old_disk(kind: &[u8; 16]) -> Vec<u8> {
    let old = dirt(35 * MIB);
    let mut d = gpt_disk(38, 512, &[(1, 35, &old), (36, 1, b"keep")]);
    let last = d.len() - 512;
    for (h, l) in [(512, 1024), (last, last - 16384)] {
        put(&mut d, l, kind);
        sign(&mut d, h);
    }
    d
}

#[test]
fn format_fat32_of_one_partition() {
    let linux: [u8; 16] = [0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47, 0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4];
    for (kind, label, full) in [(&parts::BASIC, "usb stick", false), (&linux, "", true)] {
        let disk = old_disk(kind);
        let f = fake(disk.clone(), 512);
        let r = json!({"op": "format_fat32", "number": 1, "label": label, "cluster": 0, "full": full});
        let p = plan(&f, r.clone());
        assert!(p["can_apply"] == true && p["loses_data"] == true && p["min"].as_u64().unwrap() <= 35 * MIB, "{p}");
        let done = run(&f, r);
        assert_eq!(done["event"], "done", "{done}");
        assert_eq!(done["targets"][0]["parts"], json!([{"from": 0, "number": 1, "start": MIB, "length": 35 * MIB, "fs": "fat32", "fs_size": 35 * MIB}]));
        let d = f.data("disk");
        fat32_good(&d, MIB, 35 * MIB, &label.to_uppercase(), "format");
        same_copies(&d, 512);
        let t = table_of(&d, 512);
        assert_eq!(guid_text(&t.gpt().unwrap().entries[0].type_guid), BASIC);
        let mut zone = vec![(MIB, 35 * MIB)];
        if kind == &linux {
            zone.extend(table_ranges(&disk, 512));
        }
        only(&disk, &d, &zone, "format");
        // the boot sector is the last write
        assert_eq!(f.disk("disk").lock().unwrap().writes.last(), Some(&(MIB, 512)));
        assert_eq!(f.disk("disk").lock().unwrap().locks, vec![(MIB, 35 * MIB)]);
        if full {
            let end = (36 * MIB - 4096) as usize;
            assert!(d[end..end + 4096].iter().all(|b| *b == 0));
        }
    }
    // a recovery partition has the attributes "required" and "no drive letter": the new volume needs a letter
    let recovery: [u8; 16] = [0xA4, 0xBB, 0x94, 0xDE, 0xD1, 0x06, 0x40, 0x4D, 0xA1, 0x6A, 0xBF, 0xD5, 0x01, 0x79, 0xD6, 0xAC];
    let mut d = old_disk(&recovery);
    let last = d.len() - 512;
    for (h, l) in [(512, 1024), (last, last - 16384)] {
        put(&mut d, l + 48, &(1u64 << 63 | 1).to_le_bytes());
        sign(&mut d, h);
    }
    let f = fake(d, 512);
    assert_eq!(run(&f, json!({"op": "format_fat32", "number": 1}))["event"], "done");
    let d = f.data("disk");
    same_copies(&d, 512);
    let t = table_of(&d, 512);
    let e = &t.gpt().unwrap().entries[0];
    assert_eq!((guid_text(&e.type_guid).as_str(), e.attributes), (BASIC, 0));
    // an MBR partition gets the type 0x0C, a disk of 4096-byte sectors gets its own sizes
    let mut d = vec![0xAAu8; (262 * MIB) as usize];
    d[..4096].fill(0);
    let per = (MIB / 4096) as u32;
    parts::mbr_entry(&mut d, 446, 0, 0x07, per, 260 * per);
    p16(&mut d, 510, 0xAA55);
    let f = fake(d, 4096);
    let done = run(&f, json!({"op": "format_fat32", "number": 1}));
    assert_eq!(done["event"], "done", "{done}");
    let d = f.data("disk");
    fat32_good(&d, MIB, 260 * MIB, "", "4096");
    assert_eq!(table_of(&d, 4096).mbr.unwrap().entries[0].kind, 0x0C);
    // refusals
    let f = fake(old_disk(&linux), 512);
    let case = |n: u32, cluster: u64| refused(&plan(&f, json!({"op": "format_fat32", "number": n, "cluster": cluster})));
    assert_eq!((case(2, 0), case(1, 4096), case(7, 0)), (vec!["size".into()], vec!["cluster".into()], vec!["number".into()]));
    // a bad sector under a full format
    let f = fake(old_disk(&parts::BASIC), 512);
    f.disk("disk").lock().unwrap().lies = vec![20 * MIB];
    let end = run(&f, json!({"op": "format_fat32", "number": 1, "full": true}));
    assert_eq!((end["event"].as_str(), end["code"].as_str()), (Some("error"), Some("verify")), "{end}");
    assert_eq!(f.data("disk")[MIB as usize + 510], 0, "no boot sector");
}

/// Windows counts partitions without the empty entries, so its partition 2 can be entry 3. The start tells which one.
#[test]
fn the_start_names_the_partition() {
    let mut disk = gpt_disk(16, 512, &[(1, 2, b"one"), (3, 4, b"two"), (8, 7, b"three")]);
    let t = table_of(&disk, 512);
    let starts: Vec<u64> = t.partitions(&MemDev(disk.clone(), 512)).iter().map(|p| p.start).collect();
    // entry 2 goes away: entry 3 is now the second partition
    let end = disk.len();
    disk[1024 + 128..1024 + 256].fill(0);
    disk[end - 33 * 512 + 128..end - 33 * 512 + 256].fill(0);
    sign(&mut disk, 512);
    sign(&mut disk, end - 512);
    same_copies(&disk, 512);
    let gap = fake(disk.clone(), 512);
    let p = plan(&gap, json!({"op": "edit", "edits": [{"number": 2, "start": starts[2], "name": "new"}]}));
    assert_eq!((&p["parts"][0]["number"], &p["parts"][0]["start"]), (&json!(2), &json!(starts[2])), "{p}");
    let done = run(&gap, json!({"op": "edit", "edits": [{"number": 2, "start": starts[2], "name": "new"}]}));
    assert_eq!(done["event"], "done", "{done}");
    let names: Vec<String> = table_of(&gap.data("disk"), 512).gpt().unwrap().entries.iter().map(|e| e.name.clone()).collect();
    assert_eq!(names, ["part", "new"]);
    for wrong in [json!({"op": "edit", "edits": [{"number": 1, "start": starts[1], "name": "x"}]}), json!({"op": "serial", "number": 1, "start": starts[0] + 512, "serial": "new"}),
                  json!({"op": "edit", "edits": [{"number": 1, "start": starts[0], "name": "x"}, {"number": 3, "start": starts[0], "name": "y"}]})] {
        assert_eq!(refused(&plan(&gap, wrong)), ["number"]);
    }
}

#[test]
fn format_after_each_fault() {
    let linux: [u8; 16] = [0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47, 0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4];
    let disk = old_disk(&linux);
    let mut zone = vec![(MIB, 35 * MIB)];
    zone.extend(table_ranges(&disk, 512));
    faults("format", &|| fake(disk.clone(), 512), &json!({"op": "format_fat32", "number": 1, "label": "A"}), &zone, &|d, at| {
        assert!(table_of(d, 512).gpt().is_some_and(|g| g.ok() && g.entries.len() == 2), "{at}");
        // a file system shows only when all of it is there
        if d[MIB as usize + 510..MIB as usize + 512] == [0x55, 0xAA] && d[MIB as usize] == 0xEB && d[MIB as usize + 82..MIB as usize + 87] == *b"FAT32" {
            fat32_good(d, MIB, 35 * MIB, "A", at);
        }
    }, &|d, at| {
        fat32_good(d, MIB, 35 * MIB, "A", at);
        same_copies(d, 512);
    });
}

fn spots(done: &Value, target: usize) -> Vec<(u64, u64)> {
    done["targets"][target]["parts"].as_array().unwrap().iter().map(|p| (p["start"].as_u64().unwrap() / MIB, p["length"].as_u64().unwrap() / MIB)).collect()
}

#[test]
fn layout_of_new_tables() {
    // sizes, shares and the rest
    for sector in [512u32, 4096] {
        let f = fake(dirt(64 * MIB), sector);
        let list = json!([{"size": 5 * MIB - 1, "type": "efi", "name": "EFI"}, {"share": 50, "type": "linux"}, {"type": "swap"}, {"type": LINUX, "name": "last"}, {"size": MIB, "type": "recovery"}]);
        let r = json!({"op": "layout", "style": "gpt", "parts": list});
        let done = run(&f, r);
        assert_eq!(done["event"], "done", "{done}");
        // 62 whole MiB are free: 5 and 1 are fixed, 28 of 56 are the share, and 14 for each of the others
        assert_eq!(spots(&done, 0), [(1, 5), (6, 28), (34, 14), (48, 14), (62, 1)]);
        let d = f.data("disk");
        same_copies(&d, sector);
        let t = table_of(&d, sector);
        let g = t.gpt().unwrap();
        let kinds: Vec<String> = g.entries.iter().map(|e| guid_text(&e.type_guid)).collect();
        assert_eq!(kinds, [EFI, LINUX, "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", LINUX, "de94bba4-06d1-4d40-a16a-bfd50179d6ac"]);
        assert!(g.entries[0].name == "EFI" && g.entries[4].attributes == 1 << 63 | 1);
        assert_eq!((0..5).filter(|i| g.entries[..*i].iter().any(|e| e.guid == g.entries[*i].guid)).count(), 0);
        // no old bytes at the start of a partition
        assert!(d[6 * MIB as usize..7 * MIB as usize].iter().all(|b| *b == 0));
    }
    // MBR with two FAT32, and equal parts
    let f = fake(dirt(80 * MIB), 512);
    let done = run(&f, json!({"op": "layout", "style": "mbr", "parts": [{"fs": "fat32", "label": "one"}, {"fs": "fat32", "cluster": 512}]}));
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(spots(&done, 0), [(1, 39), (40, 40)]);
    let d = f.data("disk");
    fat32_good(&d, MIB, 39 * MIB, "ONE", "mbr");
    fat32_good(&d, 40 * MIB, 40 * MIB, "", "mbr");
    let m = table_of(&d, 512).mbr.unwrap();
    assert_eq!((m.entries[0].kind, m.entries[1].kind), (0x0C, 0x0C));
    // refusals
    let case = |r: Value| refused(&plan(&fake(dirt(40 * MIB), 512), r));
    assert_eq!(case(json!({"op": "layout", "style": "gpt", "parts": [{"size": 39 * MIB}]})), ["size"]);
    assert_eq!(case(json!({"op": "layout", "style": "gpt", "parts": [{"size": 38 * MIB}, {}]})), ["size"]);
    assert_eq!(case(json!({"op": "layout", "style": "gpt", "parts": [{"size": 38 * MIB}]})), Vec::<String>::new());
    assert_eq!(case(json!({"op": "layout", "style": "gpt", "parts": [{"size": 20 * MIB, "fs": "fat32"}]})), ["size"]);
    assert_eq!(case(json!({"op": "layout", "style": "gpt", "parts": [{"fs": "fat32", "cluster": 65536}]})), ["cluster"]);
    assert_eq!(case(json!({"op": "layout", "style": "mbr", "parts": [{"type": "msr"}]})), ["type"]);
    assert_eq!(case(json!({"op": "layout", "style": "mbr", "parts": [{"type": LINUX}]})), ["type"]);
    assert_eq!(case(json!({"op": "layout", "style": "gpt", "parts": [{"type": "0x07"}]})), ["type"]);
    assert_eq!(case(json!({"op": "layout", "style": "mbr", "parts": [{"name": "x"}]})), ["style"]);
    assert_eq!(case(json!({"op": "layout", "style": "mbr", "parts": [{}, {}, {}, {}, {}]})), ["count"]);
}

#[test]
fn layout_after_each_fault() {
    let r = json!({"op": "layout", "style": "gpt", "parts": [{"size": 34 * MIB, "fs": "fat32", "label": "x"}, {}]});
    let old = dirt(40 * MIB);
    faults("layout", &|| fake(old.clone(), 512), &r, &[(0, 40 * MIB)], &|d, at| {
        // a table shows only when all file systems are there
        if has_table(d, 512) {
            fat32_good(d, MIB, 34 * MIB, "X", at);
        }
    }, &|d, at| {
        same_copies(d, 512);
        assert_eq!(partitions(d, 512), [(MIB, 34 * MIB), (35 * MIB, 4 * MIB)], "{at}");
        fat32_good(d, MIB, 34 * MIB, "X", at);
    });
}

#[test]
fn one_layout_for_many_disks() {
    let f = Fake::default();
    let names: Vec<String> = (0..16).map(|i| format!("stick{i:02}")).collect();
    for (i, n) in names.iter().enumerate() {
        f.add(n, dirt((8 + i as u64) * MIB), if i % 2 == 0 { 512 } else { 4096 });
    }
    let targets = |f: &Fake| names.iter().map(|n| f.request_disk(n)).collect::<Vec<_>>();
    f.disk("stick03").lock().unwrap().fail_from = Some(0);
    let r = json!({"op": "layout", "style": "gpt", "parts": [{"size": 2 * MIB}, {}], "targets": targets(&f)});
    let p = f.plan(r.clone());
    assert_eq!(p["parts"].as_array().unwrap().len(), 32);
    assert_eq!((p["parts"][31]["target"].as_u64(), p["parts"][31]["length"].as_u64()), (Some(15), Some(19 * MIB)), "{p}");
    let done = f.apply(r);
    assert_eq!((done["event"].as_str(), done["checked"].as_bool()), (Some("done"), Some(false)), "{done}");
    let mut ids = Vec::new();
    for (i, n) in names.iter().enumerate() {
        let t = &done["targets"][i];
        if i == 3 {
            assert!(t["written"] == false && t["failed"]["code"] == "io", "{t}");
            continue;
        }
        assert_eq!((t["written"].as_bool(), t["checked"].as_bool()), (Some(true), Some(true)), "{t}");
        let sector = if i % 2 == 0 { 512 } else { 4096 };
        same_copies(&f.data(n), sector);
        ids.push(table_of(&f.data(n), sector).gpt().unwrap().header.disk_guid);
        assert_eq!(spots(&done, i), [(1, 2), (3, 4 + i as u64)]);
    }
    ids.sort_unstable();
    ids.dedup();
    assert_eq!(ids.len(), 15, "each disk has its own ID");
    // too many disks, and one of them two times
    f.add("more", dirt(8 * MIB), 512);
    let mut list = targets(&f);
    list.push(f.request_disk("more"));
    assert_eq!(f.plan(json!({"op": "clear", "style": "gpt", "targets": list}))["code"], "protocol");
    let list = json!([f.request_disk("more"), f.request_disk("stick00"), f.request_disk("more")]);
    let p = f.plan(json!({"op": "clear", "style": "gpt", "targets": list}));
    assert_eq!((refused(&p), p["checks"][0]["target"].as_u64()), (vec!["twice".to_string()], Some(2)));
}

#[test]
fn layout_from_a_saved_table() {
    let saved = |d: Vec<u8>, sector: u32| table::save(&MemDev(d, sector)).unwrap();
    // a disk of 100 MiB: EFI 10, data 60, data 20
    let mut from = gpt_disk(100, 512, &[(1, 10, b""), (11, 60, b""), (75, 20, b"")]);
    let last = from.len() - 512;
    for (h, l) in [(512, 1024), (last, last - 16384)] {
        put(&mut from, l, &[0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B]);
        p64(&mut from, l + 128 + 48, 1 << 62);
        sign(&mut from, h);
    }
    let v = saved(from, 512);
    for (mib, sector, want) in [(200, 512, [(1, 10), (11, 60), (71, 20)]), (92, 4096, [(1, 10), (11, 60), (71, 20)]), (52, 512, [(1, 10), (11, 30), (41, 10)]), (8, 512, [(1, 0), (1, 0), (1, 0)])] {
        let f = fake(dirt(mib * MIB), sector);
        let r = json!({"op": "layout", "from_table": v});
        if mib == 8 {
            // 6 MiB: 10 + 60 + 20 become 0.66 and more, so the first one has no space
            assert_eq!(refused(&plan(&f, r)), ["size"]);
            continue;
        }
        let done = run(&f, r);
        assert_eq!(done["event"], "done", "{done}");
        assert_eq!(spots(&done, 0), want, "{mib}");
        let d = f.data("disk");
        same_copies(&d, sector);
        let t = table_of(&d, sector);
        let e = &t.gpt().unwrap().entries;
        assert_eq!((guid_text(&e[0].type_guid).as_str(), e[1].attributes, e[2].name.as_str()), (EFI, 1 << 62, "part"));
        assert!(e.iter().all(|e| e.guid[1..] != [e.guid[0]; 15]), "new GUIDs");
    }
    // 12 MiB: the EFI partition does not keep its size any more
    let done = run(&fake(dirt(12 * MIB), 512), json!({"op": "layout", "from_table": v}));
    assert_eq!(spots(&done, 0), [(1, 1), (2, 6), (8, 2)]);
    let mut m = mbr_big();
    let r = json!({"op": "layout", "style": "gpt", "from_table": saved(m.clone(), 512)});
    assert_eq!(refused(&plan(&fake(dirt(40 * MIB), 512), r)), ["style"]);
    let f = fake(dirt(40 * MIB), 512);
    assert_eq!(run(&f, json!({"op": "layout", "from_table": saved(m.clone(), 512)}))["event"], "done");
    let t = table_of(&f.data("disk"), 512).mbr.unwrap();
    assert_eq!((t.entries[0].kind, t.entries[0].boot, t.entries[0].first_lba, t.entries[0].sectors), (0x07, 0x80, 2048, 8192));
    assert_eq!(refused(&plan(&f, json!({"op": "layout", "from_table": saved(mbr_disk(512), 512)}))), ["logical"]);
    m[..512].fill(0);
    assert_eq!(refused(&plan(&f, json!({"op": "layout", "from_table": saved(m, 512)}))), ["table"]);
}
