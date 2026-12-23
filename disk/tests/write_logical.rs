//! ConquerorDiskWrite: `logical` (a primary partition becomes a logical one, and back) on disks in memory. A reader of this file reads the
//! tables, so an error of the program in its own reader shows.
#![cfg(feature = "write")]
mod common;
mod write_common;

use common::{p16, p32, parts, Rng};
use conqueror_disk::dev::MemDev;
use conqueror_disk::table;
use serde_json::{json, Value};
use write_common::*;

const SIGNATURE: u32 = 0x1A2B_3C4D;

/// A partition of the model, in sectors.
#[derive(Debug, Clone, Copy, PartialEq)]
struct One {
    first: u64,
    count: u64,
    kind: u8,
    logical: bool,
    active: bool,
    /// The slot of a primary partition, from 0.
    slot: usize,
}

/// What a system sees: (first, count, type) of each partition, the primary ones by slot, and the extended partition.
#[derive(Debug, Clone, PartialEq, Default)]
struct Seen {
    primary: Vec<(usize, u64, u64, u8, u8)>,
    logical: Vec<(u64, u64, u8)>,
    extended: Option<(usize, u64, u64)>,
    ebrs: Vec<u64>,
}
impl Seen {
    /// Each partition by its place, without how the table names it.
    fn all(&self) -> Vec<(u64, u64, u8)> {
        let mut v: Vec<_> = self.primary.iter().map(|p| (p.1, p.2, p.3)).chain(self.logical.iter().copied()).collect();
        v.sort_unstable();
        v
    }
}

/// Reads a table by the rules of Linux and Windows. It panics when the table breaks one.
fn see(d: &[u8], sector: usize, at: &str) -> Seen {
    let entry = |s: u64, i: usize| {
        let e = &d[s as usize * sector + 446 + i * 16..][..16];
        (e[0], e[4], u64::from(u32::from_le_bytes(e[8..12].try_into().unwrap())), u64::from(u32::from_le_bytes(e[12..16].try_into().unwrap())))
    };
    let signed = |s: u64| d[s as usize * sector + 510..s as usize * sector + 512] == [0x55, 0xAA];
    let end = (d.len() / sector) as u64;
    let mut seen = Seen::default();
    assert!(signed(0), "{at}: no MBR");
    for i in 0..4 {
        let (boot, kind, first, count) = entry(0, i);
        if kind == 0 {
            continue;
        }
        assert!(first > 0 && count > 0 && first + count <= end, "{at}: entry {i} is not on the disk");
        if matches!(kind, 5 | 0x0F) {
            assert!(seen.extended.is_none(), "{at}: two extended partitions");
            seen.extended = Some((i, first, count));
        } else {
            seen.primary.push((i, first, count, kind, boot));
        }
    }
    if let Some((_, base, size)) = seen.extended {
        let mut ebr = base;
        loop {
            assert!(signed(ebr) && ebr >= base && ebr < base + size, "{at}: the chain leaves the extended partition at {ebr}");
            assert!(!seen.ebrs.contains(&ebr), "{at}: a circle");
            seen.ebrs.push(ebr);
            let (boot, kind, first, count) = entry(ebr, 0);
            if kind != 0 {
                assert!(boot == 0 && first > 0 && ebr + first + count <= base + size, "{at}: a logical partition leaves the extended one");
                seen.logical.push((ebr + first, count, kind));
            }
            let (_, kind, first, count) = entry(ebr, 1);
            if kind == 0 {
                break;
            }
            assert!(kind == 5 && count > 0 && base + first > ebr && base + first + count <= base + size, "{at}: a bad link");
            ebr = base + first;
        }
    }
    // nothing overlaps: partitions, the extended one, and the sectors of the table
    let mut outer: Vec<(u64, u64)> = seen.primary.iter().map(|p| (p.1, p.2)).chain(seen.extended.map(|e| (e.1, e.2))).chain([(0, 1)]).collect();
    let mut inner: Vec<(u64, u64)> = seen.logical.iter().map(|l| (l.0, l.1)).chain(seen.ebrs.iter().map(|e| (*e, 1))).collect();
    for list in [&mut outer, &mut inner] {
        list.sort_unstable();
        assert!(list.windows(2).all(|w| w[0].0 + w[0].1 <= w[1].0), "{at}: {list:?} overlap");
    }
    seen
}

/// The disk of a model. Each partition and each gap has bytes. `x`: the extended partition as (slot, first, count).
fn build(sectors: u64, sector: usize, list: &[One], x: Option<(usize, u64, u64)>, ebrs: &[u64]) -> Vec<u8> {
    let mut d = common::content(sectors ^ 7, sectors as usize * sector);
    // no loader is behind the MBR
    let first = list.iter().map(|p| p.first).min().unwrap_or(sectors) as usize;
    d[..first * sector].fill(0);
    d[..20].copy_from_slice(b"boot code of somebody".first_chunk::<20>().unwrap());
    p32(&mut d, 440, SIGNATURE);
    p16(&mut d, 510, 0xAA55);
    for p in list.iter().filter(|p| !p.logical) {
        parts::mbr_entry(&mut d, 446 + p.slot * 16, if p.active { 0x80 } else { 0 }, p.kind, p.first as u32, p.count as u32);
    }
    let Some((slot, base, count)) = x else { return d };
    parts::mbr_entry(&mut d, 446 + slot * 16, 0, 0x0F, base as u32, count as u32);
    let logical: Vec<&One> = list.iter().filter(|p| p.logical).collect();
    assert_eq!(logical.len().max(1), ebrs.len());
    for (i, at) in ebrs.iter().enumerate() {
        let b = &mut d[*at as usize * sector..][..sector];
        b.fill(0);
        if *at > first as u64 {
            b[..11].copy_from_slice(b"code of ebr");
        }
        if let Some(p) = logical.get(i) {
            parts::mbr_entry(b, 446, 0, p.kind, (p.first - at) as u32, p.count as u32);
        }
        if let Some(n) = ebrs.get(i + 1).filter(|_| i + 1 < logical.len()) {
            let p = logical[i + 1];
            parts::mbr_entry(b, 462, 0, 5, (n - base) as u32, (p.first + p.count - n) as u32);
        }
        p16(b, 510, 0xAA55);
    }
    d
}

fn fake(data: Vec<u8>, sector: usize) -> Fake {
    let f = Fake::default();
    f.add("disk", data, sector as u32);
    f
}
fn ask(f: &Fake, number: u32, start: Option<u64>, to: &str) -> Value {
    let mut r = json!({"op": "logical", "number": number, "to": to, "targets": [f.request_disk("disk")]});
    if let Some(s) = start {
        r["start"] = json!(s);
    }
    r
}
fn refused(p: &Value) -> Vec<String> {
    let list = p["checks"].as_array().unwrap_or_else(|| panic!("no plan: {p}"));
    list.iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap().to_string()).collect()
}
fn plain(first: u64, count: u64, logical: bool, slot: usize) -> One {
    One { first, count, kind: 0x07, logical, active: false, slot }
}

/// Only sector 0 and sectors that nobody uses have other bytes. The old chain stays, so the old sector 0 is a full undo.
fn only_free(before: &[u8], after: &[u8], sector: usize, old: &Seen, at: &str) {
    assert_eq!(before.len(), after.len());
    let used = |s: u64| old.all().iter().any(|p| (p.0..p.0 + p.1).contains(&s)) || old.ebrs.contains(&s);
    for (s, (a, b)) in before.chunks(sector).zip(after.chunks(sector)).enumerate() {
        assert!(a == b || s == 0 || !used(s as u64), "{at}: sector {s} changed");
    }
    // sector 0: only its entries
    assert!(before[..446] == after[..446] && before[510..sector] == after[510..sector], "{at}: the boot code changed");
}

fn numbers(p: &Value) -> Vec<(u64, u64)> {
    p["parts"].as_array().unwrap().iter().map(|p| (p["number"].as_u64().unwrap(), p["start"].as_u64().unwrap())).collect()
}

#[test]
fn a_primary_partition_becomes_a_logical_one_and_comes_back() {
    for sector in [512usize, 4096] {
        let list = [plain(2048, 1000, false, 0), plain(4096, 2000, false, 1), plain(8192, 500, false, 3)];
        let d = build(10_000, sector, &list, None, &[]);
        let f = fake(d.clone(), sector);
        let s = sector as u64;
        let r = ask(&f, 2, Some(4096 * s), "logical");
        let p = f.plan(r.clone());
        assert_eq!((p["can_apply"].as_bool(), p["loses_data"].as_bool(), p["op"].as_str()), (Some(true), Some(false), Some("logical")), "{p}");
        assert_eq!(numbers(&p), [(5, 4096 * s)]);
        assert!(p["checks"].as_array().unwrap().iter().any(|c| c["id"] == "boot" && c["status"] == "warn"), "{p}");
        assert!(f.disk("disk").lock().unwrap().writes.is_empty());
        let done = f.apply(r);
        assert_eq!((done["event"].as_str(), done["checked"].as_bool()), (Some("done"), Some(true)), "{done}");
        let after = f.data("disk");
        let (old, new) = (see(&d, sector, "old"), see(&after, sector, "new"));
        only_free(&d, &after, sector, &old, "to logical");
        assert_eq!(new.extended, Some((1, 4095, 2001)));
        assert_eq!((new.primary.len(), new.logical.clone(), new.all()), (2, vec![(4096, 2000, 7)], old.all()));
        // two writes: the free sector first, and sector 0 last
        assert_eq!(f.disk("disk").lock().unwrap().writes, vec![(4095 * s, s), (0, s)]);
        // back
        let back = f.apply(ask(&f, 5, Some(4096 * s), "primary"));
        assert_eq!(back["event"], "done", "{back}");
        assert_eq!(numbers(&back["targets"][0]), [(2, 4096 * s)]);
        assert_eq!(see(&f.data("disk"), sector, "back"), old);
    }
}

#[test]
fn the_extended_partition_grows_and_shrinks() {
    // P0, P1, [L5, L6], P3
    let list = [plain(2048, 1000, false, 0), plain(4096, 1000, false, 1), plain(6200, 800, true, 0), plain(7100, 800, true, 0), plain(8000, 900, false, 3)];
    let d = build(10_000, 512, &list, Some((2, 6000, 1950)), &[6000, 7050]);
    let old = see(&d, 512, "old");
    let step = |f: &Fake, n: u32, at: u64, to: &str| {
        let done = f.apply(ask(f, n, Some(at * 512), to));
        assert_eq!(done["event"], "done", "{done}");
        let seen = see(&f.data("disk"), 512, to);
        assert_eq!(seen.all(), old.all());
        seen
    };
    let f = fake(d.clone(), 512);
    // the one after it: the chain gets a new end
    let s = step(&f, 4, 8000, "logical");
    assert_eq!((s.logical.iter().map(|l| l.0).collect::<Vec<_>>(), s.primary.len()), (vec![6200, 7100, 8000], 2));
    let x = s.extended.unwrap();
    assert!(x.0 == 2 && x.1 >= 6000 && x.1 < 6200 && x.1 + x.2 == 8900, "{x:?}");
    // the one before it: the chain gets a new start
    let s = step(&f, 2, 4096, "logical");
    assert_eq!((s.logical.iter().map(|l| l.0).collect::<Vec<_>>(), s.primary.len()), (vec![4096, 6200, 7100, 8000], 1));
    // the first one goes out again, then the last one, and then the others
    let s = step(&f, 5, 4096, "primary");
    assert_eq!((s.logical.len(), s.primary.iter().map(|p| (p.0, p.1)).collect::<Vec<_>>()), (3, vec![(0, 2048), (1, 4096)]));
    let s = step(&f, 7, 8000, "primary");
    assert_eq!((s.logical.len(), s.primary.last().unwrap().0), (2, 3));
    assert!(refused(&f.plan(ask(&f, 5, Some(6200 * 512), "primary"))) == ["full"]);
    assert_eq!(refused(&f.plan(ask(&f, 1, Some(2048 * 512), "logical"))), ["extended"]);
    step(&f, 2, 4096, "logical");
    let s = step(&f, 1, 2048, "logical");
    assert_eq!((s.logical.len(), s.primary.len()), (4, 1), "nothing is between them now: {s:?}");
}

#[test]
fn what_it_refuses() {
    let two = |sector: usize| build(10_000, sector, &[plain(2048, 1000, false, 0), plain(4096, 1000, false, 1)], None, &[]);
    let case = |d: Vec<u8>, n: u32, at: Option<u64>, to: &str| {
        let f = fake(d.clone(), 512);
        let r = ask(&f, n, at.map(|a| a * 512), to);
        let p = f.plan(r.clone());
        let good = p["can_apply"] == true;
        assert_eq!(f.apply(r)["event"], if good { "done" } else { "plan" });
        assert!(good || f.data("disk") == d && f.disk("disk").lock().unwrap().writes.is_empty());
        refused(&p)
    };
    assert_eq!(case(two(512), 1, Some(4096), "logical"), Vec::<String>::new(), "the start is what counts");
    assert_eq!(case(two(512), 1, Some(4097), "logical"), ["number"]);
    assert_eq!(case(two(512), 3, None, "logical"), ["number"]);
    assert_eq!(case(two(512), 1, None, "primary"), ["number"]);
    assert_eq!(case(gpt_disk(16, 512, &[(1, 2, b"one")]), 1, None, "logical"), ["style"]);
    assert_eq!(case(dirt(16 * MIB), 1, None, "logical"), ["table"]);
    // the active partition
    let mut d = two(512);
    d[446] = 0x80;
    assert_eq!(case(d.clone(), 1, None, "logical"), ["active"]);
    assert_eq!(case(d, 2, None, "logical"), Vec::<String>::new());
    // no sector before it: at the end of its neighbour, and right behind the MBR
    let d = build(10_000, 512, &[plain(2048, 2048, false, 0), plain(4096, 1000, false, 1)], None, &[]);
    assert_eq!(case(d, 2, None, "logical"), ["place"]);
    assert_eq!(case(build(10_000, 512, &[plain(1, 2047, false, 0)], None, &[]), 1, None, "logical"), ["place"]);
    // a boot loader can fill the space behind the MBR
    let mut d = two(512);
    d[2047 * 512 + 9] = 1;
    assert_eq!(case(d.clone(), 1, None, "logical"), Vec::<String>::new(), "the sector before it is free");
    d[512..2048 * 512].fill(1);
    assert_eq!(case(d, 1, None, "logical"), ["place"]);
    // a primary partition between it and the extended one
    let list = [plain(2048, 500, false, 0), plain(3000, 500, false, 1), plain(6200, 800, true, 0)];
    let d = build(10_000, 512, &list, Some((2, 6000, 1000)), &[6000]);
    assert_eq!(case(d.clone(), 1, None, "logical"), ["extended"]);
    assert_eq!(case(d.clone(), 2, None, "logical"), Vec::<String>::new());
    // it is that already
    assert_eq!(case(d.clone(), 5, None, "logical"), ["number"]);
    // a middle one, and a table without a free entry
    let list = [plain(2048, 500, false, 0), plain(4100, 500, true, 0), plain(5100, 500, true, 0), plain(6100, 500, true, 0)];
    let d = build(10_000, 512, &list, Some((1, 4000, 4000)), &[4000, 5000, 6000]);
    assert_eq!(case(d.clone(), 6, None, "primary"), ["extended"]);
    assert_eq!(case(d.clone(), 5, None, "primary"), Vec::<String>::new());
    let list = [&list[..], &[plain(8100, 100, false, 2), plain(8300, 100, false, 3)]].concat();
    let d = build(10_000, 512, &list, Some((1, 4000, 4000)), &[4000, 5000, 6000]);
    assert_eq!(case(d.clone(), 5, None, "primary"), ["full"]);
    // no room for a second copy of an old sector of the chain
    let list = [plain(2048, 500, false, 0), plain(4001, 999, true, 0), plain(5001, 999, true, 0), plain(6001, 999, true, 0)];
    let d = build(10_000, 512, &list, Some((1, 4000, 4000)), &[4000, 5000, 6000]);
    assert_eq!(case(d.clone(), 1, None, "logical"), ["place"]);
    // a chain that ends in a bad sector, a circle, and entries of other programs
    let good = build(10_000, 512, &[plain(2048, 500, false, 0), plain(4100, 500, true, 0), plain(5100, 500, true, 0)], Some((1, 4000, 4000)), &[4000, 5000]);
    assert_eq!(case(good.clone(), 1, None, "logical"), Vec::<String>::new());
    for (at, v) in [(5000 * 512 + 510, 0u8), (4000 * 512 + 478 + 4, 7), (4000 * 512 + 462 + 9, 0x10)] {
        let mut d = good.clone();
        d[at] = v;
        assert_eq!(case(d, 1, None, "logical"), ["table"], "{at}");
    }
    let mut d = good.clone();
    parts::mbr_entry(&mut d[5000 * 512..], 462, 0, 5, 1000, 700);
    assert_eq!(case(d, 1, None, "logical"), ["table"]);
    // the disk of the running system, also when it does not use this partition
    let f = fake(two(512), 512);
    (f.disk("disk").lock().unwrap().facts.system, f.disk("disk").lock().unwrap().facts.system_parts) = (true, Some(vec![(2048 * 512, 1000 * 512)]));
    assert_eq!(refused(&f.plan(ask(&f, 2, None, "logical"))), ["system_disk"]);
    // a volume in use
    let f = fake(two(512), 512);
    f.disk("disk").lock().unwrap().facts.mounted.push(conqueror_disk::write::dev::Mount { start: 4096 * 512, length: MIB, name: "busy".into() });
    assert_eq!(refused(&f.plan(ask(&f, 2, None, "logical"))), ["mounted"]);
    assert_eq!(refused(&f.plan(ask(&f, 1, None, "logical"))), Vec::<String>::new());
    // the request
    for bad in [json!({"to": "both"}), json!({"to": 1}), json!({"number": "1"}), json!({"start": -1}), json!({"size": 1}), json!({"options": {}})] {
        let mut r = ask(&f, 1, None, "logical");
        r.as_object_mut().unwrap().extend(bad.as_object().unwrap().clone());
        assert_eq!(f.plan(r)["code"], "protocol", "{bad}");
    }
}

/// Each stop, loss of power and write error leaves the old table or the new one, and never a part of it.
#[test]
fn after_each_fault_the_table_is_the_old_or_the_new_one() {
    let list = [plain(2048, 1000, false, 0), plain(4096, 1000, false, 1), plain(6200, 800, true, 0), plain(7100, 800, true, 0), plain(8000, 900, false, 3)];
    for sector in [512usize, 4096] {
        let d = build(10_000, sector, &list, Some((2, 6000, 1950)), &[6000, 7050]);
        for (n, to) in [(4, "logical"), (2, "logical"), (5, "primary"), (6, "primary")] {
            // a free slot for the way back
            let d = if to == "primary" {
                let mut d = d.clone();
                d[446 + 48..446 + 64].fill(0);
                d
            } else {
                d.clone()
            };
            let old = see(&d, sector, "old");
            let f = fake(d.clone(), sector);
            assert_eq!(f.apply(ask(&f, n, None, to))["event"], "done");
            let (want, calls) = (f.data("disk"), f.faults.lock().unwrap().calls);
            let new = see(&want, sector, "new");
            let mut rng = Rng(n as u64);
            let mut kinds = [0; 2];
            for fault in ["stop", "die", "fail"] {
                for round in 0..60 {
                    let place = if calls <= 20 { 1 + round % calls } else { 1 + rng.below(calls as u64) as usize };
                    let at = format!("{to} {n}, {fault} at {place} of {calls}, round {round}");
                    let mut f = fake(d.clone(), sector);
                    f.faults.lock().unwrap().seed = round as u64;
                    match fault {
                        "stop" => f.faults.lock().unwrap().stop_at = Some(place),
                        "die" => f.faults.lock().unwrap().die_at = Some(place),
                        _ => f.disk("disk").lock().unwrap().fail_from = Some(place),
                    }
                    let end = f.apply(ask(&f, n, None, to));
                    let have = f.data("disk");
                    only_free(&d, &have, sector, &old, &at);
                    let seen = see(&have, sector, &at);
                    assert!(seen == old || seen == new, "{at}: {seen:?}");
                    assert!(end["event"] != "done" || seen == new, "{at}");
                    kinds[usize::from(seen == new)] += 1;
                    if seen == old {
                        f.again();
                        f.disk("disk").lock().unwrap().fail_from = None;
                        assert_eq!(f.apply(ask(&f, n, None, to))["event"], "done", "{at}");
                        assert!(f.data("disk") == want, "{at}: the second run");
                    }
                }
            }
            assert!(kinds.iter().all(|k| *k > 5), "{kinds:?}");
        }
    }
}

/// The table that the caller saved before the change brings the old table back.
#[test]
fn the_saved_table_is_the_undo() {
    let list = [plain(2048, 1000, false, 0), plain(4096, 1000, false, 1), plain(6200, 800, true, 0), plain(7100, 800, true, 0)];
    let d = build(10_000, 512, &list, Some((2, 6000, 1950)), &[6000, 7050]);
    let f = fake(d.clone(), 512);
    let saved = table::save(&MemDev(d.clone(), 512)).unwrap();
    assert_eq!(f.apply(ask(&f, 2, None, "logical"))["event"], "done");
    assert_ne!(see(&f.data("disk"), 512, "new"), see(&d, 512, "old"));
    let done = f.apply(json!({"op": "table_write", "source": {"table": saved}, "targets": [f.request_disk("disk")], "options": {}}));
    assert_eq!(done["event"], "done", "{done}");
    let back = f.data("disk");
    assert_eq!(see(&back, 512, "back"), see(&d, 512, "old"));
    // only the new sectors of the chain keep other bytes
    let changed: Vec<usize> = (0..10_000).filter(|s| d[s * 512..(s + 1) * 512] != back[s * 512..(s + 1) * 512]).filter(|s| *s != 0).collect();
    assert!((1..=3).contains(&changed.len()) && changed.iter().all(|s| (3048..4096).contains(s) || (6001..6200).contains(s) || (7051..7100).contains(s)), "{changed:?}");
}

/// A random disk: partitions with random gaps, and some neighbours of them are in an extended partition.
fn random(rng: &mut Rng) -> (Vec<One>, Option<(usize, u64, u64)>, Vec<u64>, u64) {
    let count = 1 + rng.below(7) as usize;
    let first = rng.below(count as u64) as usize;
    let mut logical = if rng.below(4) == 0 { 0 } else { rng.below((count - first) as u64 + 1) as usize };
    // at most three primary partitions next to an extended one
    while count - logical > if logical > 0 { 3 } else { 4 } {
        logical += 1;
    }
    let first = first.min(count - logical);
    let mut slots: Vec<usize> = (0..4).collect();
    for i in (1..4).rev() {
        slots.swap(i, rng.below(i as u64 + 1) as usize);
    }
    let gap = |rng: &mut Rng, least: u64| least + if rng.below(2) == 0 { rng.below(4) } else { rng.below(80) };
    let (mut at, mut list, mut ebrs) = (1, Vec::new(), Vec::new());
    let mut x: Option<(usize, u64, u64)> = None;
    for i in 0..count {
        let inside = (first..first + logical).contains(&i);
        let start = at + gap(rng, u64::from(inside));
        if inside {
            let ebr = at + rng.below(start - at);
            ebrs.push(ebr);
            x = x.or_else(|| Some((slots.pop().unwrap(), ebr, 0)));
        }
        let size = 1 + rng.below(60);
        let kind = [0x07, 0x0C, 0x83, 0x82, 0x27][rng.below(5) as usize];
        list.push(One { first: start, count: size, kind, logical: inside, active: !inside && rng.below(6) == 0, slot: if inside { 0 } else { slots.pop().unwrap() } });
        at = start + size;
        if inside && i + 1 == first + logical {
            // the extended partition can have free space behind its last partition
            at += rng.below(3) * rng.below(30);
            if let Some(x) = &mut x {
                x.2 = at - x.1;
            }
        }
    }
    (list, x, ebrs, at + 5 + rng.below(50))
}

#[test]
fn a_random_model_of_mbr_disks() {
    let mut rng = Rng(139);
    let mut ends: std::collections::BTreeMap<String, usize> = Default::default();
    for round in 0..3000 {
        let sector = if round % 5 == 0 { 4096 } else { 512 };
        let (list, x, ebrs, sectors) = random(&mut rng);
        let mut d = build(sectors.max(64), sector, &list, x, &ebrs);
        let first = list.iter().map(|p| p.first).chain(x.map(|x| x.1)).min().unwrap() as usize;
        let loader = first > 1 && rng.below(4) == 0;
        if loader {
            d[sector..first * sector].fill(0xE8);
        }
        let f = fake(d.clone(), sector);
        let mut at = format!("round {round}: {list:?}, extended {x:?}, {ebrs:?}");
        let mut old = see(&d, sector, &at);
        // some changes in a row, on the same disk
        for turn in 0..4 {
            let pick = old.all()[rng.below(old.all().len() as u64) as usize];
            let logical = old.logical.contains(&pick);
            let to = if logical { "primary" } else { "logical" };
            at = format!("{at}\nturn {turn}: {pick:?} to {to}");
            let before = f.data("disk");
            let end = f.apply(ask(&f, 0, Some(pick.0 * sector as u64), to));
            let after = f.data("disk");
            let new = see(&after, sector, &at);
            // what the rules of an MBR permit
            let primary = old.primary.iter().find(|p| p.1 == pick.0);
            let place = old.logical.iter().position(|l| *l == pick);
            let between = |p: &(usize, u64, u64, u8, u8)| old.extended.is_some_and(|x| p.1 != pick.0 && (p.1 > pick.0) == (p.1 < x.1));
            let want = if primary.is_some_and(|p| p.4 != 0) {
                Some("active")
            } else if !logical && old.primary.iter().any(between) || place.is_some_and(|i| i > 0 && i + 1 < old.logical.len()) {
                Some("extended")
            } else if logical && old.logical.len() > 1 && old.primary.len() == 3 {
                Some("full")
            } else {
                None
            };
            if end["event"] != "done" {
                let why = refused(&end);
                assert!(before == after, "{at}");
                assert_eq!(why.len(), 1, "{at}: {end}");
                *ends.entry(why[0].clone()).or_default() += 1;
                if let Some(w) = want {
                    assert_eq!(why[0], w, "{at}");
                    continue;
                }
                // the only other reason: a gap without a free sector
                assert_eq!(why[0], "place", "{at}");
                let mut gaps = Vec::new();
                let mut edge = 1;
                for p in old.all() {
                    let taken = old.ebrs.iter().filter(|e| (edge..p.0).contains(*e)).count() as u64;
                    let near = p.0 == pick.0 || old.logical.contains(&p);
                    gaps.push(!near || p.0 - edge > taken && !(edge == 1 && loader));
                    edge = p.0 + p.1;
                }
                assert!(gaps.iter().any(|g| !g), "{at}: each gap has a free sector, but {end}");
                continue;
            }
            assert_eq!(want, None, "{at}");
            *ends.entry(to.into()).or_default() += 1;
            only_free(&before, &after, sector, &old, &at);
            assert_eq!(new.all(), old.all(), "{at}");
            assert_eq!(new.logical.contains(&pick), !logical, "{at}");
            // the other partitions stay what they are, with their slots and flags
            assert!(new.logical.iter().filter(|l| **l != pick).eq(old.logical.iter().filter(|l| **l != pick)), "{at}");
            assert!(new.primary.iter().filter(|p| p.1 != pick.0).eq(old.primary.iter().filter(|p| p.1 != pick.0)), "{at}");
            let number = numbers(&end["targets"][0])[0].0;
            match new.logical.iter().position(|l| *l == pick) {
                Some(i) => assert_eq!(number, i as u64 + 5, "{at}"),
                None => assert_eq!(number, new.primary.iter().find(|p| p.1 == pick.0).unwrap().0 as u64 + 1, "{at}"),
            }
            // the reader of the program agrees
            let t = table::read(&MemDev(after.clone(), sector as u32));
            assert_eq!(t.partitions(&MemDev(after, sector as u32)).len(), old.all().len(), "{at}");
            old = new;
        }
    }
    for k in ["logical", "primary", "active", "extended", "full", "place"] {
        assert!(ends.get(k).is_some_and(|n| *n > 60), "{k}: {ends:?}");
    }
}

/// Random bytes in the table never lead to a write into a partition.
#[test]
fn a_damaged_table_never_costs_a_partition() {
    let list = [plain(20, 30, false, 0), plain(60, 30, false, 1), plain(110, 30, true, 0), plain(150, 30, true, 0), plain(200, 30, false, 3)];
    let base = build(300, 512, &list, Some((2, 100, 90)), &[100, 145]);
    let mut rng = Rng(4);
    let mut done = 0;
    for round in 0..2000 {
        let mut d = base.clone();
        for _ in 0..1 + rng.below(3) {
            let s = [0usize, 100, 145][rng.below(3) as usize];
            d[s * 512 + 446 + rng.below(66) as usize] = [0, 1, 5, 0x0F, 0x80, rng.next() as u8][rng.below(6) as usize];
        }
        let dev = MemDev(d.clone(), 512);
        let parts = table::read(&dev).partitions(&dev);
        let f = fake(d.clone(), 512);
        let to = if rng.below(2) == 0 { "logical" } else { "primary" };
        let end = f.apply(ask(&f, 1 + rng.below(6) as u32, None, to));
        assert_ne!(end["code"], "engine", "round {round}: {end}");
        let after = f.data("disk");
        if end["event"] != "done" {
            assert!(d == after, "round {round}");
            continue;
        }
        done += 1;
        for p in parts {
            let r = p.start as usize..(p.start + p.length) as usize;
            assert!(d[r.clone()] == after[r], "round {round}: partition {}", p.n);
        }
    }
    assert!(done > 50, "{done}");
}
