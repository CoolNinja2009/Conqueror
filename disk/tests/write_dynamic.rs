//! ConquerorDiskWrite: `to_basic` (a dynamic disk becomes a basic one) and its `undo`, on disks in memory. This file builds the database of
//! the Logical Disk Manager by itself, field by field, as the documents of the Linux driver and of libldm tell it. No disk of a real Windows
//! made these images.
#![cfg(feature = "write")]
mod common;
mod write_common;

use common::{content, fat, ntfs, parts, put, Rng};
use conqueror_disk::dev::MemDev;
use conqueror_disk::table::{self, Style};
use conqueror_disk::write::dev::Mount;
use serde_json::{json, Value};
use write_common::*;

const S: usize = 512;
const DISK: &str = "1d8b32cb-9d3c-4a6e-8c57-0b61c9f0a001";
const OTHER: &str = "2e9c43dc-0e4d-4b7f-9d68-1c72da01b002";
const META: [u8; 16] = [0xAA, 0xC8, 0x08, 0x58, 0x8F, 0x7E, 0xE0, 0x42, 0x85, 0xD2, 0xE1, 0xE9, 0x04, 0x34, 0xCF, 0xB3];
const DATA: [u8; 16] = [0xA0, 0x60, 0x9B, 0xAF, 0x31, 0x14, 0x62, 0x4F, 0xBC, 0x68, 0x33, 0x11, 0x71, 0x4A, 0x69, 0xAD];

fn b16(b: &mut [u8], at: usize, v: u16) {
    put(b, at, &v.to_be_bytes());
}
fn b32(b: &mut [u8], at: usize, v: u32) {
    put(b, at, &v.to_be_bytes());
}
fn b64(b: &mut [u8], at: usize, v: u64) {
    put(b, at, &v.to_be_bytes());
}
/// A number with its length, without the zeros in front.
fn num(v: u64) -> Vec<u8> {
    let b = v.to_be_bytes();
    let from = b.iter().position(|x| *x != 0).unwrap_or(7);
    [vec![(8 - from) as u8], b[from..].to_vec()].concat()
}
fn var(v: &str) -> Vec<u8> {
    [vec![v.len() as u8], v.as_bytes().to_vec()].concat()
}
fn hex(guid: &str) -> Vec<u8> {
    let t: String = guid.chars().filter(|c| *c != '-').collect();
    (0..16).map(|i| u8::from_str_radix(&t[i * 2..i * 2 + 2], 16).unwrap()).collect()
}

/// A record before it goes into its blocks: (flags, type, fields).
type Rec = (u8, u8, Vec<u8>);

fn volume(id: u64, name: &str, kind: &str, children: u64, size: u64, mbr: u8) -> Rec {
    let mut b = [num(id), var(name), var(kind), var("")].concat();
    b.extend(b"ACTIVE\0\0\0\0\0\0\0\0");
    b.extend([if kind == "gen" { 3 } else { 4 }, 0, id as u8, 0, 0, 0, 0x15]);
    b.extend(num(children));
    b.extend([7; 16]);
    b.extend(num(size));
    b.extend([0, 0, 0, 0, mbr]);
    b.extend([id as u8 + 0x40; 16]);
    // a hint for the letter
    b.extend(var("E:"));
    (0x02, 0x51, b)
}
fn comp(id: u64, name: &str, kind: u8, children: u64, parent: u64) -> Rec {
    let mut b = [num(id), var(name), var("ACTIVE"), vec![kind, 0, 0, 0, 0], num(children), vec![0; 16], num(parent), vec![0]].concat();
    if kind == 1 {
        b.extend([num(128), num(children)].concat());
    }
    (if kind == 1 { 0x10 } else { 0 }, 0x32, b)
}
fn piece(id: u64, name: &str, start: u64, offset: u64, size: u64, parent: u64, disk: u64) -> Rec {
    let mut b = [num(id), var(name), vec![0; 12]].concat();
    b.extend(start.to_be_bytes());
    b.extend(offset.to_be_bytes());
    b.extend([num(size), num(parent), num(disk), num(1)].concat());
    (0x08, 0x33, b)
}
fn disk3(id: u64, name: &str, guid: &str) -> Rec {
    (0, 0x34, [num(id), var(name), var(guid), var(""), vec![0; 12]].concat())
}
fn disk4(id: u64, name: &str, guid: &str) -> Rec {
    (0, 0x44, [num(id), var(name), hex(guid), vec![0; 29]].concat())
}
fn group() -> Rec {
    (0, 0x35, [num(1), var("PC-Dg0"), var("aa8b32cb-9d3c-4a6e-8c57-0b61c9f0a001"), vec![0; 12]].concat())
}

/// A disk of the tests, with places in sectors.
#[derive(Clone)]
struct Ldm {
    sectors: u64,
    first: u64,
    /// (start on the disk, sectors, name, MBR type)
    volumes: Vec<(u64, u64, String, u8)>,
    /// These records come in place of the ones for `volumes`.
    records: Option<Vec<Rec>>,
    other: bool,
    gpt: bool,
    config: u64,
}
impl Ldm {
    fn mbr(mib: u64, volumes: &[(u64, u64)]) -> Ldm {
        let sectors = mib * 2048;
        let list = volumes.iter().enumerate().map(|(i, v)| (v.0 * 2048, v.1 * 2048, format!("Volume{}", i + 1), 7)).collect();
        Ldm { sectors, first: 63, volumes: list, records: None, other: false, gpt: false, config: sectors - 2048 }
    }
    /// The database is in the first MiB of its partition at sector 34.
    fn gpt(mib: u64, volumes: &[(u64, u64)]) -> Ldm {
        Ldm { gpt: true, first: 34, config: 34, ..Ldm::mbr(mib, volumes) }
    }
    fn own(&self) -> Vec<Rec> {
        let mut v = vec![group(), disk4(2, "Disk1", DISK)];
        if self.other {
            v.push(disk4(3, "Disk2", OTHER));
            v.extend([volume(900, "Far1", "gen", 1, 5000, 7), comp(901, "Far1-01", 2, 1, 900), piece(902, "Disk2-01", 0, 0, 5000, 901, 3)]);
        }
        for (i, (start, count, name, kind)) in self.volumes.iter().enumerate() {
            let id = 0x100 + i as u64 * 16;
            v.extend([volume(id, name, "gen", 1, *count, *kind), comp(id + 1, &format!("{name}-01"), 2, 1, id), piece(id + 2, "Disk1-01", start - self.first, 0, *count, id + 1, 2)]);
        }
        v
    }
    fn head(&self) -> Vec<u8> {
        let mut b = vec![0; S];
        put(&mut b, 0, b"PRIVHEAD");
        b16(&mut b, 0x0C, 2);
        b16(&mut b, 0x0E, 12);
        put(&mut b, 0x30, DISK.as_bytes());
        let end = if self.gpt { self.sectors - 34 } else { self.config };
        b64(&mut b, 0x11B, self.first);
        b64(&mut b, 0x123, end - self.first);
        b64(&mut b, 0x12B, self.config);
        b64(&mut b, 0x133, 2048);
        b
    }
    fn database(&self) -> Vec<u8> {
        let recs = self.records.clone().unwrap_or_else(|| self.own());
        let mut c = vec![0; 2048 * S];
        for at in [1, 2, 2045, 2046] {
            let b = &mut c[at * S..(at + 1) * S];
            put(b, 0, b"TOCBLOCK");
            put(b, 0x24, b"config");
            b64(b, 0x2E, 17);
            b64(b, 0x36, 1481);
            put(b, 0x46, b"log");
            b64(b, 0x50, 1498);
            b64(b, 0x58, 224);
        }
        let head = self.head();
        put(&mut c, 1856 * S, &head);
        put(&mut c, 2047 * S, &head);
        // the blocks: 128 bytes with a header of 16
        let mut blocks: Vec<Vec<u8>> = Vec::new();
        for (g, (flags, kind, b)) in recs.iter().enumerate() {
            let mut whole = vec![0; 8];
            (whole[2], whole[3]) = (*flags, *kind);
            b32(&mut whole, 4, b.len() as u32);
            whole.extend(b);
            let of = whole.len().div_ceil(112);
            for (n, part) in whole.chunks(112).enumerate() {
                let mut v = vec![0; 128];
                put(&mut v, 0, b"VBLK");
                b32(&mut v, 8, g as u32 + 1);
                b16(&mut v, 0x0C, n as u16);
                b16(&mut v, 0x0E, of as u16);
                put(&mut v, 16, part);
                blocks.push(v);
            }
            // an empty record between two others
            if g % 5 == 1 {
                let mut v = vec![0; 128];
                put(&mut v, 0, b"VBLK");
                blocks.push(v);
            }
        }
        // the order of the blocks tells nothing
        blocks.reverse();
        let db = 17 * S;
        let v = &mut c[db..];
        put(v, 0, b"VMDB");
        b32(v, 4, blocks.len() as u32 + 4);
        b32(v, 8, 128);
        b32(v, 0x0C, 512);
        b16(v, 0x10, 1);
        b16(v, 0x12, 4);
        b16(v, 0x14, 10);
        put(v, 0x16, b"PC-Dg0");
        b64(v, 0x75, 77);
        b64(v, 0x7D, 77);
        for (at, kinds) in [(0x85, &[0x51u8][..]), (0x89, &[0x32]), (0x8D, &[0x33]), (0x91, &[0x34, 0x44])] {
            b32(v, at, recs.iter().filter(|r| kinds.contains(&r.1)).count() as u32);
        }
        for (i, b) in blocks.iter().enumerate() {
            put(v, 512 + i * 128, b);
        }
        c
    }
    fn build(&self) -> Vec<u8> {
        let mut d = if self.gpt {
            let last = self.sectors - 34;
            let mut d = parts::gpt(self.sectors as usize, S, &[(34, 2081, "LDM metadata partition"), (2082, last, "LDM data partition")]);
            for at in [2 * S, (self.sectors as usize - 33) * S] {
                put(&mut d, at, &META);
                put(&mut d, at + 128, &DATA);
            }
            seal(&mut d);
            d
        } else {
            let mut d = vec![0; self.sectors as usize * S];
            put(&mut d, 0, &[0xFA, 0x33, 0xC0]);
            put(&mut d, 440, &[0x4D, 0x3C, 0x2B, 0x1A]);
            parts::mbr_entry(&mut d, 446, 0x80, 0x42, self.first as u32, (self.sectors - self.first) as u32);
            put(&mut d, 510, &[0x55, 0xAA]);
            put(&mut d, 6 * S, &self.head());
            d
        };
        for (i, (start, count, ..)) in self.volumes.iter().enumerate() {
            let own = match i {
                0 => ntfs::build().data,
                1 => fat::build(16).data,
                _ => content(i as u64, 9000),
            };
            assert!(own.len() as u64 <= count * 512);
            put(&mut d, *start as usize * S, &own);
        }
        put(&mut d, self.config as usize * S, &self.database());
        d
    }
}
/// The checksums of both copies of a GPT.
fn seal(d: &mut [u8]) {
    let last = d.len() / S - 1;
    for (h, l) in [(1, 2), (last, last - 32)] {
        let sum = table::crc32(&d[l * S..(l + 32) * S]);
        put(d, h * S + 88, &sum.to_le_bytes());
        put(d, h * S + 16, &[0; 4]);
        let sum = table::crc32(&d[h * S..h * S + 92]);
        put(d, h * S + 16, &sum.to_le_bytes());
    }
}

struct Undo(String);
impl Undo {
    fn new() -> Undo {
        static N: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
        let n = N.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        Undo(std::env::temp_dir().join(format!("cq-basic-{}-{n}.json", std::process::id())).to_str().unwrap().into())
    }
    fn there(&self) -> bool {
        std::path::Path::new(&self.0).exists()
    }
}
impl Drop for Undo {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.0);
    }
}

fn fake(data: Vec<u8>) -> Fake {
    let f = Fake::default();
    f.add("disk", data, 512);
    f
}
fn request(f: &Fake, style: Value, undo: &Undo) -> Value {
    json!({"op": "to_basic", "style": style, "undo": undo.0, "targets": [f.request_disk("disk")]})
}
fn run(f: &Fake, style: Value, undo: &Undo) -> Value {
    f.apply(request(f, style, undo))
}
fn back(f: &Fake, undo: &Undo) -> Value {
    f.apply(json!({"op": "undo", "file": undo.0, "targets": [f.request_disk("disk")]}))
}
fn refused(p: &Value) -> Vec<String> {
    let list = p["checks"].as_array().unwrap_or_else(|| panic!("no plan: {p}"));
    list.iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap().to_string()).collect()
}
/// The conversion does not start, and the disk stays as it is.
fn no(data: Vec<u8>, style: Value, id: &str, what: &str) {
    let f = fake(data.clone());
    let undo = Undo::new();
    let end = run(&f, style, &undo);
    assert_eq!(refused(&end), [id], "{what}: {end}");
    assert!(f.data("disk") == data && !undo.there() && f.disk("disk").lock().unwrap().writes.is_empty(), "{what}");
}

/// Converts, proves each volume, then the undo. Then each fault at each place, and the undo of what is there.
fn converts(what: &str, l: &Ldm, style: Value) -> (Vec<u8>, Value) {
    let old = l.build();
    let f = fake(old.clone());
    let undo = Undo::new();
    let plan = f.plan(request(&f, style.clone(), &undo));
    assert_eq!((&plan["can_apply"], &plan["loses_data"]), (&json!(true), &json!(false)), "{what}: {plan}");
    assert!(!undo.there());
    let done = run(&f, style.clone(), &undo);
    assert_eq!(done["event"], "done", "{what}: {done}");
    let new = f.data("disk");
    let good = |new: &[u8], at: &str| {
        let t = table::read(&MemDev(new.to_vec(), 512));
        let parts = t.partitions(&MemDev(new.to_vec(), 512));
        for v in &l.volumes {
            assert!(parts.iter().any(|p| (p.start, p.length) == (v.0 * 512, v.1 * 512) && p.mbr_type != Some(0x42) && p.type_guid != Some(META) && p.type_guid != Some(DATA)), "{at}: {} is not there", v.2);
        }
        if t.style == Style::Gpt {
            assert!(t.differences(&MemDev(new.to_vec(), 512)).is_empty(), "{at}");
        }
    };
    let volumes = |d: &[u8], at: &str| {
        for v in &l.volumes {
            let r = v.0 as usize * S..(v.0 + v.1) as usize * S;
            assert!(d[r.clone()] == old[r], "{at}: a byte of {} changed", v.2);
        }
    };
    good(&new, what);
    volumes(&new, what);
    let end = back(&f, &undo);
    assert_eq!(end["event"], "done", "{what}: {end}");
    assert!(f.data("disk") == old, "{what}: the undo leaves a difference");

    let calls = f.faults.lock().unwrap().calls;
    for fault in ["stop", "die", "fail"] {
        for place in 1..=calls {
            let at = format!("{what}, {fault} at {place} of {calls}");
            let mut f = fake(old.clone());
            {
                let mut x = f.faults.lock().unwrap();
                x.seed = place as u64;
                match fault {
                    "stop" => x.stop_at = Some(place),
                    "die" => x.die_at = Some(place),
                    _ => f.disk("disk").lock().unwrap().fail_from = Some(place),
                }
            }
            let undo = Undo::new();
            let end = run(&f, style.clone(), &undo);
            let data = f.data("disk");
            volumes(&data, &at);
            assert!(data == old || undo.there(), "{at}: {end}");
            if end["event"] == "done" {
                good(&data, &at);
            }
            f.again();
            f.disk("disk").lock().unwrap().fail_from = None;
            if undo.there() {
                let end = back(&f, &undo);
                assert!(end["event"] == "done" || refused(&end) == ["good"], "{at}: {end}");
                assert!(f.data("disk") == old, "{at}: the undo leaves a difference");
            }
        }
    }
    (new, plan)
}

#[test]
fn an_mbr_disk() {
    let mut l = Ldm::mbr(16, &[(1, 6), (7, 3), (12, 2)]);
    // a long name makes a record of more than one block
    l.volumes[1].2 = "N".repeat(200);
    let old = l.build();
    let (new, plan) = converts("MBR", &l, Value::Null);
    let t = table::read(&MemDev(new.clone(), 512));
    let m = t.mbr.as_ref().unwrap();
    assert_eq!((t.style, m.disk_signature), (Style::Mbr, 0x1A2B_3C4D));
    assert_eq!(m.entries.map(|e| e.kind), [0x07, 0x0E, 0x07, 0]);
    assert_eq!(new[..446], old[..446]);
    // only sector 0 is new
    assert!(new[512..] == old[512..]);
    let ids: Vec<_> = plan["checks"].as_array().unwrap().iter().map(|c| c["id"].as_str().unwrap()).collect();
    assert_eq!(ids, ["no_fs"], "{plan}");
    assert_eq!(plan["parts"].as_array().unwrap().len(), 3);
}

#[test]
fn the_active_partition_stays_active() {
    let mut l = Ldm::mbr(16, &[(1, 6), (7, 3)]);
    l.other = true;
    let mut d = l.build();
    // a disk that was a basic one before has an entry for each old partition
    parts::mbr_entry(&mut d, 446, 0, 0x42, 63, 100);
    parts::mbr_entry(&mut d, 462, 0x80, 0x42, 2048, 6 * 2048);
    parts::mbr_entry(&mut d, 478, 0, 0x42, 7 * 2048, 9 * 2048);
    let f = fake(d);
    let undo = Undo::new();
    let done = run(&f, Value::Null, &undo);
    assert_eq!(done["event"], "done", "{done}");
    let m = table::read(&MemDev(f.data("disk"), 512)).mbr.unwrap();
    assert_eq!(m.entries.map(|e| (e.boot, e.kind, e.first_lba)), [(0, 0, 0), (0x80, 7, 2048), (0, 0x0E, 7 * 2048), (0, 0, 0)]);
}

#[test]
fn a_partition_of_the_maker_stays() {
    let l = Ldm::mbr(16, &[(3, 6), (9, 3)]);
    let mut d = l.build();
    parts::mbr_entry(&mut d, 494, 0, 0x12, 2048, 2048);
    for style in [Value::Null, json!("gpt")] {
        if style.is_null() {
            let f = fake(d.clone());
            let undo = Undo::new();
            assert_eq!(run(&f, style, &undo)["event"], "done");
            let e = table::read(&MemDev(f.data("disk"), 512)).mbr.unwrap().entries;
            assert_eq!(e.map(|e| e.kind), [7, 0x0E, 0, 0x12]);
        } else {
            no(d.clone(), style, "type", "a type without a GUID");
        }
    }
    // a volume over it
    parts::mbr_entry(&mut d, 494, 0, 0x12, 2048, 3 * 2048);
    no(d, Value::Null, "database", "a volume over a partition");
}

#[test]
fn a_gpt_disk() {
    let l = Ldm::gpt(16, &[(2, 6), (8, 3), (12, 3)]);
    let (new, _) = converts("GPT", &l, Value::Null);
    let t = table::read(&MemDev(new, 512));
    let g = t.gpt().unwrap();
    assert_eq!(g.entries.len(), 3);
    assert!(g.entries.iter().all(|e| e.type_guid == parts::BASIC && e.guid != [0; 16]));
    assert_eq!(g.header.disk_guid, [9; 16]);
}

#[test]
fn other_partitions_of_a_gpt_stay() {
    let l = Ldm::gpt(16, &[(3, 6), (9, 3)]);
    let mut d = l.build();
    for at in [2 * S, d.len() - 33 * S] {
        // an EFI partition between the database and the data, and one entry for a volume
        let mut e = d[at + 128..at + 256].to_vec();
        put(&mut e, 32, &(9 * 2048u64).to_le_bytes());
        put(&mut d, at + 384, &e);
        put(&mut d, at + 128 + 40, &(9 * 2048u64 - 1).to_le_bytes());
        put(&mut d, at + 128 + 32, &(3 * 2048u64).to_le_bytes());
        put(&mut e, 0, &[0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B]);
        put(&mut e, 16, &[0x77; 16]);
        put(&mut e, 32, &4096u64.to_le_bytes());
        put(&mut e, 40, &(3 * 2048u64 - 1).to_le_bytes());
        put(&mut d, at + 256, &e);
    }
    seal(&mut d);
    let f = fake(d);
    let undo = Undo::new();
    let done = run(&f, Value::Null, &undo);
    assert_eq!(done["event"], "done", "{done}");
    let t = table::read(&MemDev(f.data("disk"), 512));
    let list: Vec<_> = t.gpt().unwrap().entries.iter().map(|e| (e.n, e.first_lba, e.guid == [0x77; 16])).collect();
    assert_eq!(list, [(2, 3 * 2048, false), (3, 4096, true), (4, 9 * 2048, false)]);
    // the choice of a GPT changes nothing on a GPT disk
    let undo2 = Undo::new();
    assert_eq!(refused(&run(&f, Value::Null, &undo2)), ["style"]);
}

#[test]
fn an_mbr_disk_gets_a_gpt() {
    let five = Ldm::mbr(24, &[(1, 6), (7, 3), (10, 2), (12, 2), (14, 5)]);
    no(five.build(), Value::Null, "full", "five volumes in an MBR");
    let (new, plan) = converts("MBR to GPT", &five, json!("gpt"));
    let t = table::read(&MemDev(new, 512));
    assert_eq!((t.style, t.gpt().unwrap().entries.len()), (Style::Gpt, 5));
    assert!(plan["checks"].as_array().unwrap().iter().any(|c| c["id"] == "boot" && c["status"] == "warn"));
    // no space for the GPT before the first volume
    let mut l = Ldm::mbr(16, &[(1, 6)]);
    l.first = 7;
    l.volumes[0].0 = 20;
    no(l.build(), json!("gpt"), "place", "no space for a GPT");
}

#[test]
fn volumes_that_are_not_simple() {
    let l = Ldm::mbr(16, &[(1, 6), (7, 3)]);
    let start = 2048 - 63;
    let base = || vec![group(), disk4(2, "Disk1", DISK), disk3(3, "Disk2", OTHER)];
    let one = |more: Vec<Rec>| Ldm { records: Some([base(), more].concat()), ..l.clone() };
    let mirror = one(vec![volume(10, "V", "gen", 2, 4096, 7), comp(11, "V-01", 2, 1, 10), comp(12, "V-02", 2, 1, 10), piece(13, "a", start, 0, 4096, 11, 2), piece(14, "b", 0, 0, 4096, 12, 3)]);
    // the other half of a mirror is gone from the records, but the volume still tells of two
    let half = one(vec![volume(10, "V", "gen", 2, 4096, 7), comp(11, "V-01", 2, 1, 10), piece(13, "a", start, 0, 4096, 11, 2)]);
    let span = one(vec![volume(10, "V", "gen", 1, 8192, 7), comp(11, "V-01", 2, 2, 10), piece(13, "a", start, 0, 4096, 11, 2), piece(14, "b", 0, 4096, 4096, 11, 3)]);
    let here = one(vec![volume(10, "V", "gen", 1, 8192, 7), comp(11, "V-01", 2, 2, 10), piece(13, "a", start, 0, 4096, 11, 2), piece(14, "b", start + 9000, 4096, 4096, 11, 2)]);
    let stripe = one(vec![volume(10, "V", "gen", 1, 8192, 7), comp(11, "V-01", 1, 2, 10), piece(13, "a", start, 0, 4096, 11, 2), piece(14, "b", 0, 0, 4096, 11, 3)]);
    let raid = one(vec![volume(10, "V", "raid5", 1, 8192, 7), comp(11, "V-01", 3, 3, 10), piece(13, "a", start, 0, 4096, 11, 2), piece(14, "b", 0, 0, 4096, 11, 3), piece(15, "c", 5000, 0, 4096, 11, 3)]);
    for (what, l) in [("mirror", mirror), ("half of a mirror", half), ("spanned", span), ("two pieces", here), ("striped", stripe), ("RAID-5", raid)] {
        no(l.build(), Value::Null, "volume", what);
        no(l.build(), json!("gpt"), "volume", what);
    }
    // such a volume on the other disks only is no problem
    let far = one(vec![
        volume(10, "V", "gen", 1, 12288, 7), comp(11, "V-01", 2, 1, 10), piece(13, "a", start, 0, 12288, 11, 2),
        volume(20, "W", "gen", 1, 8192, 7), comp(21, "W-01", 1, 2, 20), piece(23, "c", 0, 0, 4096, 21, 3), piece(24, "d", 9000, 0, 4096, 21, 3),
    ]);
    let f = fake(far.build());
    let undo = Undo::new();
    let plan = f.plan(request(&f, Value::Null, &undo));
    assert!(plan["can_apply"] == true && plan["checks"].as_array().unwrap().iter().any(|c| c["id"] == "group"), "{plan}");
}

#[test]
fn records_that_are_wrong() {
    let l = Ldm::mbr(16, &[(1, 6), (7, 3)]);
    let c = l.config as usize * S;
    let good = l.build();
    type Damage = Box<dyn Fn(&mut Vec<u8>)>;
    let list: Vec<(&str, &str, Damage)> = vec![
        ("no header", "database", Box::new(|d| d[6 * S] = 0)),
        ("no copy of the header", "database", Box::new(move |d| {
            d[c + 1856 * S] = 0;
            d[c + 2047 * S] = 0;
        })),
        ("a different copy", "database", Box::new(move |d| d[c + 1856 * S + 0x12A] ^= 1)),
        ("another version of the header", "version", Box::new(|d| d[6 * S + 0x0F] = 13)),
        ("the database is over the volumes", "database", Box::new(move |d| {
            for at in [6 * S, c + 1856 * S, c + 2047 * S] {
                b64(d, at + 0x12B, 3000);
            }
        })),
        ("the database is behind the disk", "database", Box::new(move |d| {
            for at in [6 * S, c + 1856 * S, c + 2047 * S] {
                b64(d, at + 0x12B, u64::MAX - 5);
            }
        })),
        ("no table of contents", "database", Box::new(move |d| [1, 2, 2045, 2046].iter().for_each(|n| d[c + n * S] = 0))),
        ("two different tables of contents", "database", Box::new(move |d| d[c + 2 * S + 0x35] = 18)),
        ("no start of the records", "database", Box::new(move |d| d[c + 17 * S] = 0)),
        ("another version of the records", "version", Box::new(move |d| d[c + 17 * S + 0x15] = 11)),
        ("a change in work", "unfinished", Box::new(move |d| d[c + 17 * S + 0x11] = 2)),
        ("a change that is not saved", "unfinished", Box::new(move |d| d[c + 17 * S + 0x84] ^= 1)),
        ("a wrong count", "database", Box::new(move |d| d[c + 17 * S + 0x88] = 3)),
        ("a record is gone", "database", Box::new(move |d| d[c + 18 * S..c + 18 * S + 128].fill(0))),
        ("a record is not in use", "database", Box::new(move |d| d[c + 18 * S + 0x0F] = 0)),
        ("a size of zero", "database", Box::new(move |d| d[c + 17 * S + 8..c + 17 * S + 12].fill(0))),
        ("too many records", "database", Box::new(move |d| d[c + 17 * S + 5] = 0xFF)),
        ("an extended partition", "table", Box::new(|d| parts::mbr_entry(d, 462, 0, 0x0F, 40, 10))),
        ("a basic disk", "style", Box::new(|d| d[450] = 7)),
    ];
    for (what, id, damage) in &list {
        let mut d = good.clone();
        damage(&mut d);
        no(d, Value::Null, id, what);
    }
    let with = |r: Vec<Rec>| Ldm { records: Some(r), ..l.clone() }.build();
    let v = |id: u64, start: u64, size: u64| vec![volume(id, "V", "gen", 1, size, 7), comp(id + 1, "c", 2, 1, id), piece(id + 2, "p", start, 0, size, id + 1, 2)];
    let base = vec![group(), disk4(2, "Disk1", DISK)];
    no(with([base.clone(), v(10, 1985, 4096), v(20, 5000, 4096)].concat()), Value::Null, "database", "two volumes overlap");
    no(with([base.clone(), v(10, 1985, 90000)].concat()), Value::Null, "database", "a volume goes over the end");
    no(with([base.clone(), v(10, u64::MAX, 4096)].concat()), Value::Null, "database", "a start that is too large");
    no(with([base.clone(), v(10, 1985, 4096), v(10, 9000, 4096)].concat()), Value::Null, "database", "one number two times");
    no(with(base.clone()), Value::Null, "empty", "no volumes");
    no(with([vec![group(), disk4(2, "Disk1", OTHER)], v(10, 1985, 4096)].concat()), Value::Null, "database", "another disk");
    no(with([base.clone(), vec![piece(12, "p", 0, 0, 50, 99, 2)]].concat()), Value::Null, "database", "a part without an owner");
    no(with([base.clone(), vec![volume(10, "V", "gen", 1, 4000, 7), comp(11, "c", 2, 1, 10), piece(12, "p", 1985, 0, 4096, 11, 2)]].concat()), Value::Null, "database", "two sizes");
    // the NTFS of the first volume needs more than this
    no(with([base, v(10, 1985, 100)].concat()), Value::Null, "fs_size", "a file system that is too large");
}

#[test]
fn both_forms_of_a_disk_record() {
    for disk in [disk3(2, "Disk1", DISK), disk4(2, "Disk1", DISK)] {
        let l = Ldm::mbr(16, &[(1, 6)]);
        let l = Ldm { records: Some(vec![group(), disk, volume(10, "V", "gen", 1, 12288, 7), comp(11, "c", 2, 1, 10), piece(12, "p", 1985, 0, 12288, 11, 2)]), ..l };
        let f = fake(l.build());
        assert_eq!(run(&f, Value::Null, &Undo::new())["event"], "done");
    }
}

#[test]
fn a_disk_in_use() {
    let l = Ldm::mbr(16, &[(1, 6)]);
    let mount = Mount { start: MIB, length: 6 * MIB, name: "E:\\".into() };
    let f = fake(l.build());
    f.disk("disk").lock().unwrap().facts.mounted.push(mount.clone());
    let undo = Undo::new();
    assert_eq!(refused(&run(&f, Value::Null, &undo)), ["online"]);
    f.disk("disk").lock().unwrap().facts.system = true;
    assert_eq!(refused(&run(&f, Value::Null, &undo)), ["system_disk"]);
    assert!(f.disk("disk").lock().unwrap().writes.is_empty() && !undo.there());

    // a volume comes between the plan and the write
    let f = fake(l.build());
    let mut late = f.disk("disk").lock().unwrap().facts.clone();
    late.mounted.push(mount.clone());
    *f.late.lock().unwrap() = Some(late);
    let end = run(&f, Value::Null, &undo);
    assert_eq!((&end["event"], &end["check"]), (&json!("error"), &json!("online")), "{end}");
    assert!(f.disk("disk").lock().unwrap().writes.is_empty() && !undo.there());

    // the way back needs the same
    let f = fake(l.build());
    assert_eq!(run(&f, Value::Null, &undo)["event"], "done");
    f.disk("disk").lock().unwrap().facts.mounted.push(mount);
    assert_eq!(refused(&back(&f, &undo)), ["online"]);
    f.disk("disk").lock().unwrap().facts.mounted.clear();
    assert_eq!(back(&f, &undo)["event"], "done");
}

/// The volumes change between the plan and the apply. The partition table of a dynamic disk stays the same then.
#[test]
fn other_volumes_after_the_plan() {
    let l = Ldm::mbr(16, &[(1, 6), (7, 3)]);
    let f = fake(l.build());
    let undo = Undo::new();
    let mut r = request(&f, Value::Null, &undo);
    let plan = f.plan(r.clone());
    assert_eq!(plan["can_apply"], true, "{plan}");
    let mut more = l.clone();
    more.volumes[1].1 += 2048;
    let new = more.build();
    f.disk("disk").lock().unwrap().data = new.clone();
    (r["v"], r["do"], r["plan"]) = (json!(1), json!("apply"), plan["plan"].clone());
    let end = f.run(&r).pop().unwrap();
    assert_eq!((&end["event"], &end["code"]), (&json!("error"), &json!("changed")), "{end}");
    assert!(f.data("disk") == new && !undo.there());
}

/// An `undo` that stopped after the header of the GPT: the rest of it needs an offline disk too.
#[test]
fn a_second_undo_needs_an_offline_disk() {
    let l = Ldm::gpt(16, &[(2, 6), (8, 3)]);
    let old = l.build();
    let f = fake(old.clone());
    let undo = Undo::new();
    assert_eq!(run(&f, Value::Null, &undo)["event"], "done");
    let last = old.len() / S - 1;
    {
        let disk = f.disk("disk");
        let mut d = disk.lock().unwrap();
        for n in [1, last] {
            d.data[n * S..(n + 1) * S].copy_from_slice(&old[n * S..(n + 1) * S]);
        }
        d.facts.mounted.push(Mount { start: 2 * MIB, length: 6 * MIB, name: "E:\\".into() });
    }
    let end = back(&f, &undo);
    assert_eq!(refused(&end), ["online"], "{end}");
}

#[test]
fn wrong_requests_and_other_sectors() {
    let f = fake(Ldm::mbr(16, &[(1, 6)]).build());
    let undo = Undo::new();
    for style in [json!("mbr"), json!(1), json!("GPT")] {
        assert_eq!(f.plan(request(&f, style, &undo))["code"], "protocol");
    }
    let mut r = request(&f, Value::Null, &undo);
    r["undo"] = json!("undo.json");
    assert_eq!(f.plan(r)["code"], "protocol");
    let f = Fake::default();
    let mut d = vec![0; 16 << 20];
    parts::mbr_entry(&mut d, 446, 0, 0x42, 8, 4000);
    put(&mut d, 510, &[0x55, 0xAA]);
    f.add("disk", d, 4096);
    assert_eq!(refused(&run(&f, Value::Null, &undo)), ["sector"]);
}

/// Random damage of the records: never a fault, and each run that goes on leaves the volumes at their places.
#[test]
fn random_damage() {
    let mut rng = Rng(7);
    let l = Ldm::mbr(16, &[(1, 6), (7, 3)]);
    let g = Ldm::gpt(16, &[(2, 6), (8, 3)]);
    let used = l.own().len() * 128 + 2048;
    for round in 0..600 {
        let l = if round % 2 == 0 { &l } else { &g };
        let mut d = l.build();
        let c = l.config as usize * S;
        for _ in 0..1 + rng.below(3) {
            let at = match rng.below(6) {
                0 => 6 * S + rng.below(0x180) as usize,
                1 => c + S + rng.below(0x70) as usize,
                2 => c + 2047 * S + rng.below(0x180) as usize,
                3 => c + 17 * S + rng.below(0xA0) as usize,
                _ => c + 18 * S + rng.below(used as u64) as usize,
            };
            d[at] = rng.next() as u8;
        }
        let f = fake(d.clone());
        let undo = Undo::new();
        let end = run(&f, if round % 3 == 0 && !l.gpt { json!("gpt") } else { Value::Null }, &undo);
        assert!(end["code"] != "engine", "{round}: {end}");
        let new = f.data("disk");
        if end["event"] == "done" {
            // the table never names a place outside of the volumes that the records had
            let dev = MemDev(new.clone(), 512);
            let parts = table::read(&dev).partitions(&dev);
            let whole = |p: &table::Partition| l.volumes.iter().any(|v| (p.start, p.length) == (v.0 * 512, v.1 * 512));
            // a byte of a start and of a size can change without a trace in the records: then the file system must still fit
            assert!(!parts.is_empty() && parts.iter().filter(|p| !whole(p)).count() <= 2, "{round}: {parts:?}");
            assert_eq!(back(&f, &undo)["event"], "done");
        } else {
            assert!(new == d, "{round}");
        }
        assert!(f.data("disk") == d, "{round}");
    }
}
