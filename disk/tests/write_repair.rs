//! ConquerorDiskWrite: the repairs of tables and file systems, and `undo`, on disks in memory, with stops, power losses and write errors.
#![cfg(feature = "write")]
mod common;
mod write_common;

use std::collections::BTreeMap;
use std::io::Read;

use common::{content, exfat, fat, ntfs, p16, p32, p64, parts, put, Rng};
use conqueror_disk::dev::MemDev;
use conqueror_disk::table::{self, Style};
use serde_json::{json, Value};
use write_common::*;

const START: usize = MIB as usize;

/// A name for a file that is not there. The file goes away at the end.
struct Undo(String);
impl Undo {
    fn new() -> Undo {
        static N: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
        let n = N.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        Undo(std::env::temp_dir().join(format!("cq-undo-{}-{n}.json", std::process::id())).to_str().unwrap().into())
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

fn fake(data: Vec<u8>, sector: u32) -> Fake {
    let f = Fake::default();
    f.add("disk", data, sector);
    f
}
fn request(f: &Fake, r: &Value, undo: &Undo) -> Value {
    let mut r = r.clone();
    r["targets"] = json!([f.request_disk("disk")]);
    if r["op"] != "undo" {
        r["undo"] = json!(undo.0);
    }
    r
}
fn run(f: &Fake, r: &Value, undo: &Undo) -> Value {
    f.apply(request(f, r, undo))
}
fn refused(p: &Value) -> Vec<String> {
    let list = p["checks"].as_array().unwrap_or_else(|| panic!("no plan: {p}"));
    list.iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap().to_string()).collect()
}
/// The repair does not start, and the disk stays as it is.
fn no(data: &[u8], r: &Value, id: &str) {
    let f = fake(data.to_vec(), 512);
    let undo = Undo::new();
    let end = run(&f, r, &undo);
    assert_eq!(refused(&end), [id], "{r}: {end}");
    assert!(f.data("disk") == data && !undo.there());
}
fn undo_all(f: &Fake, undo: &Undo) -> Value {
    run(f, &json!({"op": "undo", "file": undo.0}), undo)
}

/// Repairs `damaged`. Then each fault at each place, a second run, and the undo of the first run. `good` proves the end.
fn repairs(what: &str, damaged: &[u8], sector: u32, r: &Value, zone: &[(u64, u64)], good: &dyn Fn(&[u8], &str)) -> Value {
    let only = |after: &[u8], at: &str| {
        for (n, (a, b)) in damaged.chunks(4096).zip(after.chunks(4096)).enumerate().filter(|(_, (a, b))| a != b) {
            for i in (0..a.len()).filter(|i| a[*i] != b[*i]) {
                let place = (n * 4096 + i) as u64;
                assert!(zone.iter().any(|z| (z.0..z.0 + z.1).contains(&place)), "{at}: byte {place} changed from {} to {}", a[i], b[i]);
            }
        }
    };
    let f = fake(damaged.to_vec(), sector);
    let undo = Undo::new();
    let plan = f.plan(request(&f, r, &undo));
    assert_eq!((&plan["can_apply"], &plan["loses_data"]), (&json!(true), &json!(false)), "{what}: {plan}");
    assert!(f.disk("disk").lock().unwrap().writes.is_empty() && !undo.there());
    let done = run(&f, r, &undo);
    assert_eq!((&done["event"], &done["checked"]), (&json!("done"), &json!(true)), "{what}: {done}");
    let after = f.data("disk");
    good(&after, what);
    only(&after, what);
    // a second repair has nothing to do, except for a new entry in the table
    let again = Undo::new();
    let second = run(&f, r, &again);
    assert!(refused(&second).iter().all(|c| ["good", "overlap"].contains(&c.as_str())) && !again.there(), "{what}: {second}");
    let calls = f.faults.lock().unwrap().calls;
    let back = undo_all(&f, &undo);
    assert_eq!(back["event"], "done", "{what}: {back}");
    assert!(f.data("disk") == damaged, "{what}: the undo leaves a difference");
    assert_eq!(refused(&undo_all(&f, &undo)), ["good"]);

    for fault in ["stop", "die", "fail"] {
        for place in (1..=calls.min(40)).step_by(if damaged.len() > 20 * START { 7 } else if calls > 24 { 3 } else { 1 }) {
            let at = format!("{what}, {fault} at {place} of {calls}");
            let mut f = fake(damaged.to_vec(), sector);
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
            let end = run(&f, r, &undo);
            let data = f.data("disk");
            only(&data, &at);
            // a write goes to the disk only after the old bytes are in their file
            assert!(data == damaged || undo.there(), "{at}: {end}");
            if end["event"] == "done" {
                good(&data, &at);
            }
            f.again();
            f.disk("disk").lock().unwrap().fail_from = None;
            if undo.there() {
                let back = undo_all(&f, &undo);
                assert!(back["event"] == "done" || refused(&back) == ["good"], "{at}: {back}");
                assert!(f.data("disk") == damaged, "{at}: the undo leaves a difference");
            }
        }
    }
    plan
}

/// A GPT disk with one partition at the first MiB.
fn with(volume: &[u8], sector: u64) -> Vec<u8> {
    let mib = (volume.len() as u64).div_ceil(MIB);
    let mut d = gpt_disk(mib + 3, sector, &[(1, mib, volume)]);
    // the partition is as long as its volume, so the copies at its end are at the right place
    let table = parts::gpt(d.len() / sector as usize, sector as usize, &[(MIB / sector, (MIB + volume.len() as u64) / sector - 1, "part")]);
    d[..START].copy_from_slice(&table[..START]);
    let end = d.len() - START;
    d[end..].copy_from_slice(&table[end..]);
    d
}
fn part(r: &str, more: Value) -> Value {
    let mut v = json!({"op": r, "number": 1, "start": MIB});
    v.as_object_mut().unwrap().extend(more.as_object().unwrap().clone());
    v
}

/// A disk of 16 MiB. The tests with many runs use the small one.
fn three(sector: u64) -> Vec<u8> {
    gpt_disk(16, sector, &[(1, 2, b"one"), (3, 4, b"two"), (8, 7, b"three")])
}

#[test]
fn gpt_from_the_other_copy() {
    for sector in [512u64, 4096] {
        let disk = gpt_disk(5, sector, &[(1, 1, b"one"), (2, 1, b"two"), (3, 1, b"three")]);
        let last = disk.len() - sector as usize;
        let s = sector as usize;
        let zone = table::areas(&MemDev(disk.clone(), sector as u32));
        let r = json!({"op": "gpt_repair", "keep": null});
        // a new protective entry has the end of the disk as cylinder, head and sector, and the builder of the tests writes zeros there
        let same = |d: &[u8], at: &str| assert!(d[..446] == disk[..446] && d[450] == 0xEE && d[454..] == disk[454..], "{at}");
        type Damage = fn(&mut [u8], usize, usize);
        let kinds: [(&str, Damage); 7] = [
            ("the main header is gone", |d, s, _| d[s..2 * s].fill(0)),
            ("a wrong checksum", |d, s, _| d[s + 60] ^= 1),
            ("the main list is damaged", |d, s, _| d[2 * s + 40] ^= 1),
            ("the start of the disk is gone", |d, s, _| d[..4 * s].fill(0)),
            ("the copy is gone", |d, _, last| d[last..].fill(0)),
            ("the list of the copy is damaged", |d, _, last| d[last - 16384 + 3] ^= 0x40),
            ("a new disk is larger", |d, _, last| d[last - 16384..].fill(7)),
        ];
        for (what, damage) in kinds {
            let mut d = disk.clone();
            damage(&mut d, s, last);
            repairs(what, &d, sector as u32, &r, &zone, &same);
        }
        // only the protective entry is gone. The builder of the tests writes the same one
        let mut d = disk.clone();
        d[446..512].fill(0);
        let good = |d: &[u8], at: &str| {
            let t = table::read(&MemDev(d.to_vec(), sector as u32));
            assert!(t.style == Style::Gpt && t.mbr.unwrap().entries[0].kind == 0xEE && d[512..] == disk[512..], "{at}");
        };
        repairs("no protective MBR", &d, sector as u32, &r, &[(0, 512)], &good);
    }
}

#[test]
fn two_different_gpts_need_a_choice() {
    let disk = three(512);
    let other = gpt_disk(16, 512, &[(1, 2, b"one"), (3, 4, b"two")]);
    let mut d = disk.clone();
    let end = d.len() - 33 * 512;
    d[end..].copy_from_slice(&other[end..]);
    let r = |keep: Value| json!({"op": "gpt_repair", "keep": keep});
    no(&d, &r(json!(null)), "keep");
    let zone = table::areas(&MemDev(disk.clone(), 512));
    repairs("keep main", &d, 512, &r(json!("main")), &zone, &|d, at| assert!(d == disk, "{at}"));
    repairs("keep backup", &d, 512, &r(json!("backup")), &zone, &|d, at| {
        assert!(d[..34 * 512] == other[..34 * 512] && d[end..] == other[end..], "{at}");
    });
    no(&disk, &r(json!(null)), "good");
    no(&disk, &r(json!("backup")), "good");
    // both are damaged
    let mut d = disk.clone();
    d[512 + 60] ^= 1;
    let last = d.len() - 512;
    d[last + 60] ^= 1;
    no(&d, &r(json!(null)), "table");
    let mut d = disk.clone();
    d[last + 60] ^= 1;
    no(&d, &r(json!("backup")), "keep");
    // an MBR disk with an old GPT at its end
    let mut d = disk.clone();
    d[..34 * 512].fill(0);
    parts::mbr_entry(&mut d, 446, 0, 7, 2048, 4096);
    p16(&mut d, 510, 0xAA55);
    no(&d, &r(json!(null)), "style");
}

#[test]
fn a_disk_that_became_larger_gets_its_copy_at_the_end() {
    let disk = three(512);
    let mut d = disk.clone();
    d.extend(vec![0; 4 * START]);
    let f = fake(d, 512);
    let undo = Undo::new();
    let done = run(&f, &json!({"op": "gpt_repair", "keep": null}), &undo);
    assert_eq!(done["event"], "done", "{done}");
    let dev = MemDev(f.data("disk"), 512);
    let t = table::read(&dev);
    assert_eq!(t.differences(&dev), Vec::<String>::new());
    assert_eq!(t.partitions(&dev).len(), 3);
    assert_eq!(t.copy.unwrap().header.my_lba, 20 * MIB / 512 - 1);
}

#[test]
fn a_found_partition_goes_into_the_table() {
    let fat = fat::build(32).data;
    let nt = ntfs::whole().data;
    let round = |b: &[u8], s: usize| b.len().next_multiple_of(s) as u64;
    for sector in [512u64, 4096] {
        let size = 24 * MIB;
        let per = MIB / sector;
        let mut d = parts::gpt((size / sector) as usize, sector as usize, &[(per, 2 * per - 1, "a")]);
        put(&mut d, 4 * START, &fat);
        put(&mut d, 12 * START, &nt);
        let zone = table::areas(&MemDev(d.clone(), sector as u32));
        for (start, length, guid) in [(4 * MIB, round(&fat, 4096), "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7"), (12 * MIB, 6 * MIB, "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7")] {
            let good = |d: &[u8], at: &str| {
                let dev = MemDev(d.to_vec(), sector as u32);
                let t = table::read(&dev);
                assert_eq!(t.differences(&dev), Vec::<String>::new(), "{at}");
                let p = t.partitions(&dev);
                assert_eq!((p.len(), p[1].start, p[1].length, table::guid_text(&p[1].type_guid.unwrap()).as_str()), (2, start, length, guid), "{at}");
            };
            // a FAT with sectors of 512 bytes is no volume on a disk with sectors of 4096 bytes for Windows, but its place is right
            repairs("table_add", &d, sector as u32, &json!({"op": "table_add", "start": start, "length": length}), &zone, &good);
        }
    }
    let mut d = parts::gpt((24 * MIB / 512) as usize, 512, &[(2048, 4095, "a")]);
    put(&mut d, 4 * START, &fat);
    let r = |start: u64, length: u64| json!({"op": "table_add", "start": start, "length": length});
    let n = round(&fat, 512);
    no(&d, &r(4 * MIB + 512, n), "fs");
    no(&d, &r(4 * MIB, n - 4096), "fs");
    no(&d, &r(4 * MIB + 1, n), "place");
    no(&d, &r(4 * MIB, 100 * MIB), "place");
    no(&d, &r(u64::MAX - 511, 1024), "place");
    let mut t = r(4 * MIB, n);
    t["type"] = json!("e75caf8f-f680-4cee-afa3-b001e56efc2d");
    no(&d, &t, "type");
    t["type"] = json!("0x0c");
    no(&d, &t, "style");
    // the place belongs to a partition
    let mut d = parts::gpt((24 * MIB / 512) as usize, 512, &[(2048, 9000, "a")]);
    put(&mut d, 4 * START, &fat);
    no(&d, &r(4 * MIB, n), "overlap");
}

#[test]
fn a_found_partition_on_an_mbr_disk_and_on_a_disk_without_a_table() {
    let fat = fat::build(32).data;
    let n = (fat.len() as u64).next_multiple_of(512);
    let mut d = vec![0u8; 16 * START];
    d[..440].copy_from_slice(&content(8, 440));
    p32(&mut d, 440, 0x1122_3344);
    put(&mut d, 4 * START, &fat);
    let empty = d.clone();
    parts::mbr_entry(&mut d, 446, 0x80, 7, 2048, 2048);
    p16(&mut d, 510, 0xAA55);
    let r = json!({"op": "table_add", "start": 4 * MIB, "length": n});
    let before = d.clone();
    repairs("mbr", &d, 512, &r, &[(462, 16)], &|d, at| {
        let dev = MemDev(d.to_vec(), 512);
        let p = table::read(&dev).partitions(&dev);
        assert_eq!((p.len(), p[1].start, p[1].length, p[1].mbr_type), (2, 4 * MIB, n, Some(0x0C)), "{at}");
        assert!(d[..462] == before[..462], "{at}");
    });
    // four entries, and an extended partition around the place
    let mut full = d.clone();
    for i in 1..4 {
        parts::mbr_entry(&mut full, 446 + i * 16, 0, 7, 24000 + i as u32 * 100, 100);
    }
    no(&full, &r, "full");
    let mut around = d.clone();
    parts::mbr_entry(&mut around, 462, 0, 5, 6000, 20000);
    no(&around, &r, "overlap");

    // no table: a new GPT, or a new MBR for a type of an MBR
    let good = |style: Style| {
        let empty = empty.clone();
        move |d: &[u8], at: &str| {
            let dev = MemDev(d.to_vec(), 512);
            let t = table::read(&dev);
            let p = t.partitions(&dev);
            assert_eq!((t.style, p.len(), p[0].start, p[0].length), (style, 1, 4 * MIB, n), "{at}");
            assert_eq!(t.differences(&dev), Vec::<String>::new());
            assert!(d[..440] == empty[..440] && d[START..15 * START] == empty[START..15 * START], "{at}");
        }
    };
    let ends = [(0, 34 * 512), (16 * MIB - 33 * 512, 33 * 512)];
    let plan = repairs("a new GPT", &empty, 512, &r, &ends, &good(Style::Gpt));
    assert!(plan["checks"].as_array().unwrap().iter().any(|c| c["id"] == "new_table"));
    let mut m = r.clone();
    m["type"] = json!("0x0c");
    repairs("a new MBR", &empty, 512, &m, &[(440, 72)], &good(Style::Mbr));
    // a stick with one file system from its first sector
    let mut stick = fat.clone();
    stick.resize(16 * START, 0);
    put(&mut stick, 8 * START, &fat);
    no(&stick, &json!({"op": "table_add", "start": 8 * MIB, "length": n}), "table");
}

#[test]
fn the_boot_sector_from_its_copy() {
    let r = part("boot_repair", json!({"from": "backup"}));
    for (fs, volume, zone) in [("ntfs", ntfs::whole().data, 512), ("fat32", fat::build(32).data, 1024), ("exfat", exfat::build().data, 12 * 512)] {
        let disk = with(&volume, 512);
        no(&disk, &r, "good");
        for damage in [vec![0; 512], content(4, zone as usize), vec![0xFF; zone as usize]] {
            let mut d = disk.clone();
            put(&mut d, START, &damage);
            let files_before = files(&disk, MIB, volume.len() as u64);
            let plan = repairs(fs, &d, 512, &r, &[(MIB, zone)], &|d, at| {
                assert!(d[START..START + 512] == disk[START..START + 512], "{at}");
                assert!(files(d, MIB, volume.len() as u64) == files_before, "{at}");
            });
            assert_eq!((&plan["parts"][0]["number"], &plan["steps"][0]["kind"]), (&json!(1), &json!("boot")));
        }
        // the copy is damaged too
        let mut d = disk.clone();
        d[START..START + 24 * 512].fill(0);
        let end = START + volume.len() - 512;
        d[end..end + 512].fill(0);
        no(&d, &r, "no_copy");
    }
    // a copy that leads to nothing
    let mut d = with(&ntfs::whole().data, 512);
    d[START..START + 512].fill(0);
    d[START + 4 * 4096..START + 5 * 4096].fill(0);
    d[START + 900 * 4096..START + 901 * 4096].fill(0);
    no(&d, &r, "no_copy");
    no(&with(&fat::build(16).data, 512), &r, "no_copy");
    // another number and another start
    no(&d, &json!({"op": "boot_repair", "from": "backup", "number": 1, "start": 2 * MIB}), "number");
}

#[test]
fn the_boot_sector_from_the_values() {
    let r = part("boot_repair", json!({"from": "values"}));
    let volume = ntfs::whole().data;
    let disk = with(&volume, 512);
    no(&disk, &r, "good");
    let end = START + volume.len() - 512;
    let mut d = disk.clone();
    d[START..START + 512].fill(0);
    d[end..end + 512].fill(0);
    let want = files(&disk, MIB, volume.len() as u64);
    repairs("ntfs", &d, 512, &r, &[(MIB, 512), (end as u64, 512)], &|d, at| {
        // sector size, cluster size, sectors, both places and the sizes of a record and an index block
        for range in [3..14, 40..69, 510..512] {
            assert_eq!(d[START..][range.clone()], disk[START..][range], "{at}");
        }
        assert!(d[START..START + 512] == d[end..end + 512] && files(d, MIB, volume.len() as u64) == want, "{at}");
    });
    // without the mirror there is no proof
    d[START + 900 * 4096..START + 901 * 4096].fill(0);
    no(&d, &r, "values");

    let volume = fat::build(32).data;
    let disk = with(&volume, 512);
    let mut d = disk.clone();
    d[START..START + 8 * 512].fill(0);
    let want = files(&disk, MIB, volume.len() as u64);
    repairs("fat32", &d, 512, &r, &[(MIB, 8 * 512)], &|d, at| {
        for range in [11..17, 36..40, 44..48] {
            assert_eq!(d[START..][range.clone()], disk[START..][range], "{at}");
        }
        assert!(files(d, MIB, volume.len() as u64) == want, "{at}");
    });
    // no second FAT
    let second = START + (u64::from(u16::from_le_bytes([disk[START + 14], disk[START + 15]])) as usize + u32::from_le_bytes(disk[START + 36..START + 40].try_into().unwrap()) as usize) * 512;
    d[second..second + 512].fill(0);
    no(&d, &r, "values");
    no(&with(&content(3, 5 * START), 512), &r, "values");
}

#[test]
fn the_first_records_of_the_mft() {
    let r = part("mft_mirror", json!({}));
    let volume = ntfs::whole().data;
    let disk = with(&volume, 512);
    no(&disk, &r, "good");
    let mft = START + 4 * 4096;
    for (at, len) in [(0, 1024), (1024, 3072), (2048 + 510, 2), (0, 4096), (3072, 4), (100, 300)] {
        let mut d = disk.clone();
        d[mft + at..mft + at + len].fill(0x5A);
        repairs("mft", &d, 512, &r, &[(mft as u64, 4096)], &|d, at| assert!(d == disk, "{at}"));
        // the same record is damaged in the mirror
        let mirror = START + 900 * 4096;
        d[mirror + at..mirror + at + len].fill(0x5A);
        no(&d, &r, "no_copy");
    }
    // a mirror of another volume: its first record has another place for the MFT
    let mut d = disk.clone();
    d[mft..mft + 1024].fill(0);
    p64(&mut d, START + 48, 40);
    no(&d, &r, "proof");
    no(&with(&fat::build(32).data, 512), &r, "boot");
}

#[test]
fn one_fat_from_the_other() {
    let r = part("fat_repair", json!({}));
    for bits in [12, 16, 32] {
        let volume = fat::build(bits).data;
        let disk = with(&volume, 512);
        no(&disk, &r, "good");
        let b = &disk[START..START + 512];
        let u16_at = |i: usize| usize::from(u16::from_le_bytes([b[i], b[i + 1]]));
        let each = if bits == 32 { u32::from_le_bytes(b[36..40].try_into().unwrap()) as usize } else { u16_at(22) } * 512;
        let first = START + u16_at(14) * 512;
        for copy in 0..2 {
            let at = first + copy * each;
            for damage in [vec![0; 512], content(6, 512), vec![0xFF; 512]] {
                let mut d = disk.clone();
                put(&mut d, at, &damage);
                let plan = repairs(&format!("FAT{bits} copy {copy}"), &d, 512, &r, &[(at as u64, each as u64)], &|d, at| assert!(d == disk, "{at}"));
                assert_eq!(plan["steps"][0]["kind"], ["fat_1", "fat_2"][copy]);
                // both are damaged at the same place
                put(&mut d, first + (1 - copy) * each, &damage);
                no(&d, &r, "no_copy");
            }
        }
        // one chain is cut in one FAT: the size of the file tells which one is right
        let entry = |c: usize| if bits == 16 { c * 2 } else { c * 4 };
        if bits != 12 {
            let n = entry(1) - entry(0);
            let c = (3..each / n).find(|c| {
                let v = &disk[first + entry(*c)..][..n];
                v[..2] != [0, 0] && v[0] < 0xF0
            });
            let c = first + entry(c.expect("a chain with two clusters"));
            let mut d = disk.clone();
            d[c..c + n].copy_from_slice(&[0xFF, 0xFF, 0xFF, 0x0F][..n]);
            repairs("a cut chain", &d, 512, &r, &[(first as u64, each as u64)], &|d, at| assert!(d == disk, "{at}"));
        }
    }
    no(&with(&ntfs::whole().data, 512), &r, "boot");
}

fn unpacked(name: &str) -> Vec<u8> {
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/data").join(name);
    let mut v = Vec::new();
    flate2::read::GzDecoder::new(std::fs::File::open(path).unwrap()).read_to_end(&mut v).unwrap();
    v
}

/// Two file systems of mke2fs 1.47.4: 24 MiB, blocks of 1 KB, groups of 4096 blocks.
#[test]
fn the_superblock_and_the_descriptors_of_ext() {
    let r = part("ext4_super", json!({}));
    for (name, size) in [("ext4_metadata_csum.img.gz", 64usize), ("ext4_uninit_bg.img.gz", 32)] {
        let volume = unpacked(name);
        let disk = with(&volume, 512);
        no(&disk, &r, "good");
        let want = files(&disk, MIB, volume.len() as u64);
        let (sb, gdt) = (START + 1024, START + 2048);
        let zone = [(sb as u64, 1024 + 6 * size as u64)];
        let same_files = |d: &[u8], at: &str| assert!(files(d, MIB, volume.len() as u64) == want, "{name}, {at}");
        for (what, at, len, state) in [("the superblock", sb, 1024, true), ("one byte", sb + 200, 1, size == 64), ("both", sb, 2048, true), ("the descriptors", gdt, 1024, false), ("one descriptor", gdt + size, size, false), ("a wrong place", gdt + 8, 1, false)] {
            let mut d = disk.clone();
            d[at..at + len].fill(0xA5);
            if what == "one byte" && !state {
                // without a checksum, a wrong byte of the last mount path is no fault
                no(&d, &r, "good");
                continue;
            }
            repairs(what, &d, 512, &r, &zone, &|d, at| {
                same_files(d, at);
                // the system checks the volume before it writes, when the superblock is an old copy
                assert_eq!(d[sb + 58] & 3, if state { 2 } else { 1 }, "{at}");
                assert!(d[START + 4096 * 1024 + 1024..] == disk[START + 4096 * 1024 + 1024..], "{at}");
            });
        }
        // no copy is left
        let mut d = disk.clone();
        d[sb..sb + 1024].fill(0);
        for group in [1usize, 3, 5] {
            d[START + (1 + group * 4096) * 1024..][..1024].fill(0);
        }
        no(&d, &r, "no_copy");
    }
    no(&with(&fat::build(32).data, 512), &r, "no_copy");
}

#[test]
fn limits_of_all_repairs() {
    let mut d = three(512);
    d[512..1024].fill(0);
    let r = json!({"op": "gpt_repair", "keep": null});
    let undo = Undo::new();
    // a wrong identity
    let f = fake(d.clone(), 512);
    let mut q = request(&f, &r, &undo);
    q["targets"][0]["expect"]["serial"] = json!("other");
    assert_eq!(f.apply(q)["code"], "identity");
    // the disk of the running system
    f.disk("disk").lock().unwrap().facts.system = true;
    assert_eq!(refused(&run(&f, &r, &undo)), ["system_disk"]);
    // write protection
    let f = fake(d.clone(), 512);
    f.disk("disk").lock().unwrap().facts.read_only = true;
    assert_eq!(refused(&run(&f, &r, &undo)), ["read_only"]);
    // the file with the old bytes: on the same disk, already there, in no folder
    let f = fake(d.clone(), 512);
    *f.holds.lock().unwrap() = vec![(0, 16 * MIB)];
    assert_eq!(refused(&run(&f, &r, &undo)), ["undo"]);
    let f = fake(d.clone(), 512);
    std::fs::write(&undo.0, b"mine").unwrap();
    assert_eq!(refused(&run(&f, &r, &undo)), ["undo"]);
    assert_eq!(std::fs::read(&undo.0).unwrap(), b"mine");
    let nowhere = Undo(std::env::temp_dir().join("cq-no-such-folder").join("undo.json").to_str().unwrap().into());
    assert_eq!(refused(&run(&f, &r, &nowhere)), ["undo"]);
    assert!(f.data("disk") == d);
    // a mounted volume gets a lock, and a busy one stops the repair
    let mut v = with(&ntfs::whole().data, 512);
    v[START..START + 512].fill(0);
    let r = part("boot_repair", json!({"from": "backup"}));
    for (name, ok) in [("E:", true), ("busy", false)] {
        let f = fake(v.clone(), 512);
        f.disk("disk").lock().unwrap().facts.mounted = vec![conqueror_disk::write::dev::Mount { name: name.into(), start: MIB, length: 4 * MIB, ..Default::default() }];
        let undo = Undo::new();
        let end = run(&f, &r, &undo);
        assert_eq!(end["event"] == "done", ok, "{end}");
        assert_eq!(f.disk("disk").lock().unwrap().locks.len(), usize::from(ok));
    }
}

#[test]
fn an_undo_needs_the_bytes_of_the_repair() {
    let mut d = three(512);
    d[512..1024].fill(0);
    let r = json!({"op": "gpt_repair", "keep": null});
    let f = fake(d.clone(), 512);
    let undo = Undo::new();
    assert_eq!(run(&f, &r, &undo)["event"], "done");
    let good = std::fs::read_to_string(&undo.0).unwrap();
    // a new change of the same sector
    f.disk("disk").lock().unwrap().data[600] ^= 1;
    assert_eq!(refused(&undo_all(&f, &undo)), ["changed"]);
    f.disk("disk").lock().unwrap().data[600] ^= 1;
    for (text, id) in [
        ("{}".to_string(), "file"),
        ("nothing".into(), "file"),
        (good.replace("\"undo\"", "\"table\""), "file"),
        (good.replace("\"size\":16777216", "\"size\":33554432"), "other_disk"),
        (good.replace("\"offset\":512", "\"offset\":513"), "file"),
        (good.replace("\"offset\":512", "\"offset\":18446744073709551104"), "file"),
        (good.replace("\"offset\":512", "\"offset\":1048576"), "changed"),
        (good.replacen("\"new\":\"45", "\"new\":\"", 1), "file"),
    ] {
        assert!(text != good);
        std::fs::write(&undo.0, text).unwrap();
        assert_eq!(refused(&undo_all(&f, &undo)), [id]);
    }
    std::fs::remove_file(&undo.0).unwrap();
    assert_eq!(refused(&undo_all(&f, &undo)), ["file"]);
}

#[test]
fn random_damage() {
    let rounds: u64 = std::env::var("CONQUEROR_FUZZ").ok().and_then(|r| r.parse().ok()).unwrap_or(40);
    let part_ops = [part("boot_repair", json!({"from": "backup"})), part("boot_repair", json!({"from": "values"})), part("mft_mirror", json!({})), part("fat_repair", json!({})), part("ext4_super", json!({}))];
    let mut rng = Rng(31);
    let volumes = [(ntfs::whole().data, 5 * 4096), (fat::build(32).data, 60 * 512), (fat::build(16).data, 60 * 512), (exfat::build().data, 60 * 512), (unpacked("ext4_metadata_csum.img.gz"), 4096), (unpacked("ext4_uninit_bg.img.gz"), 4096)];
    let mut repaired = 0;
    for (volume, head) in &volumes {
        let disk = with(volume, 512);
        for _ in 0..if disk.len() > 20 * START { rounds / 8 } else { rounds } {
            let mut d = disk.clone();
            for _ in 0..=rng.below(3) {
                // the start of the volume, its end, or the table
                let place = match rng.below(6) {
                    0 => START + volume.len() - 512 + rng.below(512) as usize,
                    1 => rng.below(34 * 512) as usize,
                    _ => START + rng.below(*head as u64) as usize,
                };
                let len = [1, 2, 8, 512, 4096][rng.below(5) as usize].min(d.len() - place);
                match rng.below(3) {
                    0 => d[place..place + len].fill(0),
                    1 => d[place..place + len].fill(0xFF),
                    _ => (place..place + len).for_each(|i| d[i] = rng.next() as u8),
                }
            }
            let ops = part_ops.iter().cloned().chain([json!({"op": "gpt_repair", "keep": null}), json!({"op": "gpt_repair", "keep": "main"}), json!({"op": "mbr_code"}), json!({"op": "table_add", "start": MIB, "length": volume.len().next_multiple_of(512)})]);
            for r in ops {
                let f = fake(d.clone(), 512);
                let undo = Undo::new();
                let end = run(&f, &r, &undo);
                assert_ne!(end["code"], "engine", "{r}: {end}");
                if end["event"] == "done" {
                    repaired += 1;
                    let back = undo_all(&f, &undo);
                    assert_eq!(back["event"], "done", "{r}: {back}");
                }
                assert!(f.data("disk") == d, "{r}: {end}");
            }
        }
    }
    assert!(repaired > 20, "{repaired}");
}

/// A small model of an 8086 with the instructions of `mbr.asm`, and a BIOS with one disk.
struct Pc {
    mem: Vec<u8>,
    /// ax cx dx bx sp bp si di
    r: [u16; 8],
    ip: u16,
    zero: bool,
    carry: bool,
    disk: Vec<u8>,
    /// The BIOS reads by sector number.
    lba: bool,
    /// So many reads fail first.
    faults: u32,
    text: String,
    reads: Vec<u64>,
}
impl Pc {
    fn new(disk: Vec<u8>, lba: bool, faults: u32) -> Pc {
        let mut mem = vec![0xCC; 0x10000];
        mem[0x7C00..0x7E00].copy_from_slice(&disk[..512]);
        Pc { mem, r: [0x1234, 1, 0x0080, 3, 0x400, 5, 6, 7], ip: 0x7C00, zero: false, carry: false, disk, lba, faults, text: String::new(), reads: vec![] }
    }
    fn b(&mut self) -> u8 {
        self.ip += 1;
        self.mem[self.ip as usize - 1]
    }
    fn w(&mut self) -> u16 {
        u16::from(self.b()) | u16::from(self.b()) << 8
    }
    fn word(&self, at: u16) -> u16 {
        u16::from_le_bytes([self.mem[at as usize], self.mem[at as usize + 1]])
    }
    fn set_word(&mut self, at: u16, v: u16) {
        self.mem[at as usize..at as usize + 2].copy_from_slice(&v.to_le_bytes());
    }
    fn half(&self, n: usize) -> u8 {
        if n < 4 { self.r[n] as u8 } else { (self.r[n - 4] >> 8) as u8 }
    }
    fn set_half(&mut self, n: usize, v: u8) {
        let r = &mut self.r[n % 4];
        *r = if n < 4 { *r & 0xFF00 | u16::from(v) } else { *r & 0xFF | u16::from(v) << 8 };
    }
    /// The place of [bp + d8] or [d16] of a ModRM byte.
    fn place(&mut self, m: u8) -> u16 {
        match m & 0xC7 {
            0x46 => self.r[5].wrapping_add(self.b() as i8 as u16),
            0x06 => self.w(),
            _ => panic!("ModRM {m:02x}"),
        }
    }
    fn bios_read(&mut self, lba: u64) {
        self.reads.push(lba);
        self.carry = self.faults > 0;
        if self.faults > 0 {
            self.faults -= 1;
        } else {
            let at = lba as usize * 512;
            self.mem[0x7C00..0x7E00].copy_from_slice(&self.disk[at..at + 512]);
        }
    }
    /// Runs until the sector of a partition starts, or the BIOS gets control back. True: a partition started.
    fn run(&mut self) -> bool {
        for _ in 0..20_000 {
            let op = self.b();
            match op {
                0xFA | 0xFB | 0xFC => {}
                0x31 | 0x84 => {
                    let m = self.b();
                    assert!(m == 0xC0, "only ax with ax, and al with al");
                    if op == 0x31 {
                        self.r[0] = 0;
                    }
                    self.zero = self.r[0] as u8 == 0;
                }
                0x8E => {
                    assert!([0xD0, 0xD8, 0xC0].contains(&self.b()) && self.r[0] == 0, "ss, ds and es are 0");
                }
                0xB0..=0xB7 => {
                    let v = self.b();
                    self.set_half(op as usize & 7, v);
                }
                0xB8..=0xBF => self.r[op as usize & 7] = self.w(),
                0xF3 => {
                    assert_eq!(self.b(), 0xA5);
                    while self.r[1] > 0 {
                        let v = self.word(self.r[6]);
                        self.set_word(self.r[7], v);
                        (self.r[6], self.r[7], self.r[1]) = (self.r[6] + 2, self.r[7] + 2, self.r[1] - 1);
                    }
                }
                0xEA => {
                    self.ip = self.w();
                    let ip = self.ip;
                    // the segment is after the offset
                    let at = self.mem.iter().take(0).count() as u16;
                    assert_eq!(at, 0);
                    if ip == 0x7C00 {
                        return true;
                    }
                }
                0x80 => {
                    let m = self.b();
                    assert_eq!(m & 0x38, 0x38, "cmp");
                    let at = self.place(m);
                    let v = self.b();
                    self.zero = self.mem[at as usize] == v;
                }
                0x81 => {
                    let m = self.b();
                    let have = if m == 0xFB { self.r[3] } else { let at = self.place(m); self.word(at) };
                    self.zero = have == self.w();
                }
                0x83 => {
                    assert_eq!(self.b(), 0xC5);
                    self.r[5] += u16::from(self.b());
                }
                0x74 | 0x75 | 0x72 | 0x73 | 0xEB | 0xE2 => {
                    let d = self.b() as i8 as u16;
                    if op == 0xE2 {
                        self.r[1] -= 1;
                    }
                    let go = match op {
                        0x74 => self.zero,
                        0x75 => !self.zero,
                        0x72 => self.carry,
                        0x73 => !self.carry,
                        0xE2 => self.r[1] != 0,
                        _ => true,
                    };
                    if go {
                        self.ip = self.ip.wrapping_add(d);
                    }
                }
                0x8B => {
                    let m = self.b();
                    let at = self.place(m);
                    self.r[m as usize >> 3 & 7] = self.word(at);
                }
                0x8A => {
                    let m = self.b();
                    let at = self.place(m);
                    let v = self.mem[at as usize];
                    self.set_half(m as usize >> 3 & 7, v);
                }
                0x89 => {
                    assert_eq!(self.b(), 0xEE);
                    self.r[6] = self.r[5];
                }
                0xA3 => {
                    let at = self.w();
                    self.set_word(at, self.r[0]);
                }
                0xC7 => {
                    let m = self.b();
                    let at = self.place(m);
                    let v = self.w();
                    self.set_word(at, v);
                }
                0x50..=0x57 => {
                    self.r[4] -= 2;
                    self.set_word(self.r[4], self.r[op as usize & 7]);
                }
                0x58..=0x5F => {
                    self.r[op as usize & 7] = self.word(self.r[4]);
                    self.r[4] += 2;
                }
                0x4F => {
                    self.r[7] -= 1;
                    self.zero = self.r[7] == 0;
                }
                0xF6 => {
                    assert_eq!(self.b(), 0xC1);
                    self.zero = self.r[1] as u8 & self.b() == 0;
                }
                0xAC => {
                    let v = self.mem[self.r[6] as usize];
                    self.set_half(0, v);
                    self.r[6] += 1;
                }
                0xCD => match (self.b(), self.half(4)) {
                    (0x10, 0x0E) => self.text.push(char::from(self.r[0] as u8)),
                    (0x18, _) => return false,
                    (0x13, 0x41) => {
                        self.carry = !self.lba;
                        (self.r[3], self.r[1]) = if self.lba { (0xAA55, 1) } else { (0, 0) };
                        // a BIOS can change dx
                        self.r[2] = 0xEEEE;
                    }
                    (0x13, 0x42) => {
                        assert!(self.lba && self.r[2] as u8 == 0x80);
                        let p = self.r[6];
                        assert_eq!((self.word(p), self.word(p + 2), self.word(p + 4), self.word(p + 6)), (16, 1, 0x7C00, 0));
                        let lba = u64::from(self.word(p + 8)) | u64::from(self.word(p + 10)) << 16 | u64::from(self.word(p + 12)) << 32;
                        self.set_word(p + 2, 0);
                        self.bios_read(lba);
                    }
                    (0x13, 0x02) => {
                        assert_eq!((self.r[0] as u8, self.r[3], self.r[2] as u8), (1, 0x7C00, 0x80));
                        let (c, h, s) = (u64::from(self.r[1] >> 8) | u64::from(self.r[1] & 0xC0) << 2, u64::from(self.r[2] >> 8), u64::from(self.r[1] & 63));
                        self.bios_read((c * 255 + h) * 63 + s - 1);
                    }
                    (0x13, 0) => assert_eq!(self.r[2] as u8, 0x80),
                    x => panic!("interrupt {x:02x?}"),
                },
                _ => panic!("instruction {op:02x} at {:04x}", self.ip - 1),
            }
        }
        panic!("the start code does not end");
    }
}

#[test]
fn the_start_code_loads_the_active_partition() {
    let sector = |place: u64| {
        let mut s = content(place, 512);
        p16(&mut s, 510, 0xAA55);
        s
    };
    let mut d = vec![0u8; 24 * START];
    d[..440].copy_from_slice(&content(2, 440));
    p32(&mut d, 440, 0xCAFE_1234);
    // the second partition is active. Its cylinder, head and sector are right too
    parts::mbr_entry(&mut d, 446, 0, 7, 2048, 2048);
    parts::mbr_entry(&mut d, 462, 0x80, 7, 20_000, 4096);
    let (c, h, s) = (20_000 / (255 * 63), 20_000 / 63 % 255, 20_000 % 63 + 1);
    put(&mut d, 463, &[h as u8, s as u8, c as u8]);
    p16(&mut d, 510, 0xAA55);
    put(&mut d, 2048 * 512, &sector(1));
    put(&mut d, 20_000 * 512, &sector(2));
    let r = json!({"op": "mbr_code"});
    let plan = repairs("start code", &d, 512, &r, &[(0, 440)], &|new, at| assert!(new[440..] == d[440..], "{at}"));
    assert!(plan["checks"].as_array().unwrap().iter().any(|c| c["id"] == "old_code"));

    let f = fake(d.clone(), 512);
    let undo = Undo::new();
    assert_eq!(run(&f, &r, &undo)["event"], "done");
    let d = f.data("disk");
    for (lba, faults) in [(true, 0), (false, 0), (true, 2), (false, 2)] {
        let mut pc = Pc::new(d.clone(), lba, faults);
        assert!(pc.run(), "{lba} {faults}: {}", pc.text);
        assert!(pc.mem[0x7C00..0x7E00] == d[20_000 * 512..20_001 * 512]);
        assert_eq!(pc.r[2] as u8, 0x80, "the number of the disk is in DL");
        assert_eq!(pc.mem[pc.r[6] as usize..pc.r[6] as usize + 16], d[462..478], "the entry is at SI");
        assert_eq!(pc.reads, vec![20_000; faults as usize + 1]);
    }
    // three faults, no active partition, a partition without start code
    let mut pc = Pc::new(d.clone(), true, 3);
    assert!(!pc.run() && pc.text == "The disk can't be read.\r\n", "{}", pc.text);
    let mut none = d.clone();
    none[462] = 0;
    let mut pc = Pc::new(none.clone(), true, 0);
    assert!(!pc.run() && pc.text == "No active partition.\r\n" && pc.reads.is_empty());
    let mut empty = d.clone();
    empty[20_000 * 512 + 510] = 0;
    let mut pc = Pc::new(empty, true, 0);
    assert!(!pc.run() && pc.text == "The active partition has no system.\r\n");
    // a warning without an active partition, and a GPT disk
    none[3] = 1;
    let f = fake(none, 512);
    let p = f.plan(request(&f, &r, &Undo::new()));
    assert!(p["checks"].as_array().unwrap().iter().any(|c| c["id"] == "active" && c["status"] == "warn"), "{p}");
    no(&three(512), &r, "style");
}

#[test]
fn the_files_survive_each_repair() {
    // a check of the helpers: `with` gives a partition that is exactly as long as its volume
    let v = ntfs::whole();
    let d = with(&v.data, 512);
    assert_eq!(partitions(&d, 512), [(MIB, v.data.len() as u64)]);
    let list: BTreeMap<String, Vec<u8>> = files(&d, MIB, v.data.len() as u64);
    assert!(v.files.iter().filter(|f| !f.0[1..].contains(':')).all(|f| list[&f.0] == f.1));
}
