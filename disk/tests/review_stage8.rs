//! Faults that a review of `logical`, of the copies with another table or sector size, and of the saved tables found. Each test failed
//! before its correction.
#![cfg(feature = "write")]
mod common;
mod image_common;
mod write_common;

use common::{p16, p32, parts};
use conqueror_disk::dev::MemDev;
use conqueror_disk::table;
use serde_json::{json, Value};
use write_common::*;

/// A disk with zeros, an MBR, and the usual signature. Entries: (slot, type, first, count) in sectors.
fn mbr(sectors: usize, list: &[(usize, u8, u32, u32)]) -> Vec<u8> {
    let mut d = vec![0u8; sectors * 512];
    p32(&mut d, 440, 0x1A2B_3C4D);
    p16(&mut d, 510, 0xAA55);
    for (slot, kind, first, count) in list {
        parts::mbr_entry(&mut d, 446 + slot * 16, 0, *kind, *first, *count);
    }
    d
}
/// A sector of the chain at `at`: its partition as (type, first, count) from this sector, and its link from the start of the chain.
fn ebr(d: &mut [u8], at: usize, part: Option<(u8, u32, u32)>, link: Option<(u32, u32)>) {
    let b = &mut d[at * 512..(at + 1) * 512];
    b[..446].fill(0);
    if let Some((kind, first, count)) = part {
        parts::mbr_entry(b, 446, 0, kind, first, count);
    }
    if let Some((first, count)) = link {
        parts::mbr_entry(b, 462, 0, 5, first, count);
    }
    p16(b, 510, 0xAA55);
}
fn fake(d: &[u8]) -> Fake {
    let f = Fake::default();
    f.add("disk", d.to_vec(), 512);
    f
}
fn logical(f: &Fake, number: u32, to: &str) -> Value {
    json!({"op": "logical", "number": number, "to": to, "targets": [f.request_disk("disk")]})
}
fn refused(p: &Value) -> Vec<String> {
    let list = p["checks"].as_array().unwrap_or_else(|| panic!("no plan: {p}"));
    list.iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap().to_string()).collect()
}
fn warned(p: &Value, id: &str) -> bool {
    p["checks"].as_array().unwrap().iter().any(|c| c["id"] == id && c["status"] == "warn")
}
/// Nothing was written.
fn untouched(f: &Fake, name: &str) -> bool {
    f.disk(name).lock().unwrap().writes.is_empty()
}
/// (number, first sector, sectors) of each partition.
fn list(d: &[u8]) -> Vec<(u32, u64, u64)> {
    let dev = MemDev(d.to_vec(), 512);
    let mut v: Vec<_> = table::read(&dev).partitions(&dev).iter().map(|p| (p.n, p.start / 512, p.length / 512)).collect();
    v.sort_by_key(|p| p.1);
    v
}

/// Two primary partitions, and two logical ones at 6200 and 7100.
fn chained() -> Vec<u8> {
    let mut d = mbr(10_000, &[(0, 7, 2048, 1000), (1, 7, 4096, 1000), (2, 0x0F, 6000, 1950)]);
    ebr(&mut d, 6000, Some((7, 200, 800)), Some((1050, 850)));
    ebr(&mut d, 7050, Some((7, 50, 800)), None);
    d
}

/// A first sector of the chain that can't be read is not a disk without logical partitions.
#[test]
fn a_chain_that_can_t_be_read_is_not_an_empty_one() {
    let d = chained();
    for bad in [6000u64, 7050] {
        let f = fake(&d);
        f.disk("disk").lock().unwrap().bad = vec![(bad * 512, 512)];
        f.disk("disk").lock().unwrap().bad_reads = vec![(bad * 512, 512)];
        let mut r = logical(&f, 2, "logical");
        r["targets"] = json!([f.identified("disk")]);
        let p = f.apply(r);
        assert_eq!(refused(&p), ["table"], "{bad}");
        assert!(untouched(&f, "disk"));
    }
    assert_eq!(fake(&d).apply(logical(&fake(&d), 2, "logical"))["event"], "done");
}

/// An entry of an old program that has only the numbers of cylinders is a partition too.
#[test]
fn an_entry_without_a_length_is_not_a_free_one() {
    let old = [0u8, 1, 1, 0, 0x06, 0xFE, 0x3F, 0x20, 0, 0, 0, 0, 0, 0, 0, 0];
    // in sector 0: the free entry for a new primary partition
    let mut d = chained();
    d[446 + 48..446 + 64].copy_from_slice(&old);
    for (n, to) in [(5, "primary"), (2, "logical")] {
        let f = fake(&d);
        assert_eq!(refused(&f.apply(logical(&f, n, to))), ["table"], "{to}");
        assert!(untouched(&f, "disk"));
    }
    // in the chain
    let mut d = chained();
    d[7050 * 512 + 446..7050 * 512 + 462].copy_from_slice(&old);
    let f = fake(&d);
    assert_eq!(refused(&f.apply(logical(&f, 2, "logical"))), ["table"]);
    // a type without a place is an entry that somebody cleared
    let mut d = chained();
    d[446 + 48 + 4] = 6;
    let f = fake(&d);
    assert_eq!(f.apply(logical(&f, 5, "primary"))["event"], "done");
}

/// Some programs add a partition in front of the others at the end of the chain, so the chain goes back.
#[test]
fn a_chain_that_goes_back() {
    let mut d = mbr(10_000, &[(0, 7, 2048, 1000), (1, 0x0F, 4000, 5000), (3, 7, 9100, 500)]);
    // the first sector of the chain has the last partition, and the next one is behind it
    ebr(&mut d, 4000, Some((7, 3100, 800)), Some((500, 800)));
    ebr(&mut d, 4500, Some((0x83, 100, 500)), Some((2000, 800)));
    ebr(&mut d, 6000, Some((0x82, 100, 500)), None);
    let old: Vec<(u64, u64)> = list(&d).iter().map(|p| (p.1, p.2)).collect();
    assert_eq!(old, [(2048, 1000), (4600, 500), (6100, 500), (7100, 800), (9100, 500)]);
    for (n, to) in [(1, "logical"), (4, "logical"), (6, "primary"), (5, "primary")] {
        let f = fake(&d);
        let end = f.apply(logical(&f, n, to));
        assert_eq!(end["event"], "done", "{n} {to}: {end}");
        let after = f.data("disk");
        assert_eq!(list(&after).iter().map(|p| (p.1, p.2)).collect::<Vec<_>>(), old, "{n} {to}");
        // each sector of the new chain is behind the one before it
        let dev = MemDev(after, 512);
        let m = table::read(&dev).mbr.unwrap();
        let at: Vec<u64> = m.logical.iter().map(|l| l.ebr_lba).collect();
        assert!(at.is_sorted(), "{at:?}");
    }
    // two sectors of the chain in front of the first partition
    let mut d = mbr(10_000, &[(0, 7, 2048, 1000), (1, 0x0F, 4000, 5000)]);
    ebr(&mut d, 4000, Some((7, 600, 500)), Some((500, 3400)));
    ebr(&mut d, 4500, Some((7, 2600, 800)), None);
    for (n, to) in [(5, "primary"), (6, "primary"), (1, "logical")] {
        let f = fake(&d);
        let end = f.apply(logical(&f, n, to));
        assert_eq!(end["event"], "done", "{n} {to}: {end}");
        assert_eq!(list(&f.data("disk")).iter().map(|p| (p.1, p.2)).collect::<Vec<_>>(), [(2048, 1000), (4600, 500), (7100, 800)], "{n} {to}");
    }
}

/// The new sector of the chain goes to an empty sector, when there is one near.
#[test]
fn the_new_sector_leaves_old_data_alone() {
    let mut d = mbr(10_000, &[(0, 7, 2048, 1000), (1, 7, 4096, 1000)]);
    // the last sectors of a deleted partition, such as the copy of its boot sector
    let old = common::content(3, 40 * 512);
    d[4056 * 512..4096 * 512].copy_from_slice(&old);
    let f = fake(&d);
    assert_eq!(f.apply(logical(&f, 2, "logical"))["event"], "done");
    assert!(f.data("disk")[4056 * 512..4096 * 512] == old);
    assert_eq!(list(&f.data("disk")).len(), 2);
}

#[test]
fn partitions_that_can_t_be_logical() {
    // a hidden extended partition has its own logical partitions
    for kind in [0x15, 0x1F] {
        let f = fake(&mbr(10_000, &[(0, 7, 2048, 1000), (1, kind, 4096, 1000)]));
        assert_eq!(refused(&f.apply(logical(&f, 2, "logical"))), ["type"]);
        assert!(untouched(&f, "disk"));
    }
}

/// A chain can have a sector without a partition: Windows leaves it when the user deletes a logical partition.
fn with_empty_sectors(base: bool) -> Vec<u8> {
    let mut d = mbr(40 * 2048, &[(0, 7, 2048, 2048), (1, 0x0F, 8 * 2048, 20 * 2048)]);
    let per = 2048u32;
    let at = |n: u32| (n * per) as usize;
    if base {
        ebr(&mut d, at(8), None, Some((4 * per, 4 * per)));
    } else {
        ebr(&mut d, at(8), Some((7, per, per)), Some((4 * per, 4 * per)));
    }
    ebr(&mut d, at(12), None, Some((8 * per, 4 * per)));
    ebr(&mut d, at(16), Some((0x83, per, 2 * per)), None);
    d[at(17) * 512..at(18) * 512].copy_from_slice(&common::content(9, 2048 * 512));
    d
}

#[test]
fn a_clone_has_the_empty_sectors_of_the_chain() {
    for base in [false, true] {
        let d = with_empty_sectors(base);
        let f = Fake::default();
        f.add("source", d.clone(), 512);
        f.add("target", dirt(50 * MIB), 512);
        let done = f.apply(clone_request(&f, &["target"], json!({})));
        assert_eq!(done["event"], "done", "{done}");
        assert_eq!(list(&f.data("target")), list(&d), "base {base}");
    }
}

#[test]
fn a_saved_table_has_the_empty_sectors_of_the_chain() {
    for base in [false, true] {
        let d = with_empty_sectors(base);
        let f = fake(&d);
        let saved = table::save(&MemDev(d.clone(), 512)).unwrap();
        // somebody makes another table, with other data at the places of the chain
        let mut other = mbr(40 * 2048, &[(0, 7, 2048, 30 * 2048)]);
        other[2048 * 512..].copy_from_slice(&dirt(39 * MIB));
        f.disk("disk").lock().unwrap().data = other;
        let done = f.apply(json!({"op": "table_write", "source": {"table": saved}, "targets": [f.request_disk("disk")], "options": {}}));
        assert_eq!(done["event"], "done", "{done}");
        assert_eq!(list(&f.data("disk")), list(&d), "base {base}");
    }
}

/// Partitions behind a damaged link don't come to the copy, so the plan must tell it.
#[test]
fn a_damaged_chain_is_not_a_silent_loss() {
    let good = with_empty_sectors(false);
    let at = 16 * MIB as usize;
    let mut unsigned = good.clone();
    unsigned[at + 510] = 0;
    let mut circle = good.clone();
    p32(&mut circle[12 * MIB as usize..], 462 + 8, 4 * 2048);
    let mut odd = good.clone();
    odd[446 + 48..446 + 64].copy_from_slice(&[0, 1, 1, 0, 6, 0xFE, 0x3F, 0x20, 0, 0, 0, 0, 0, 0, 0, 0]);
    for (what, d) in [("unsigned", unsigned), ("circle", circle), ("odd", odd)] {
        let f = Fake::default();
        f.add("source", d, 512);
        f.add("target", dirt(50 * MIB), 512);
        f.add("large", dirt(52 * MIB), 4096);
        assert_eq!(refused(&f.plan(clone_request(&f, &["target"], json!({"style": "gpt"})))), ["table"], "{what}");
        assert!(refused(&f.plan(clone_request(&f, &["large"], json!({"style": "gpt"})))).contains(&"table".into()), "{what}");
        let same = f.plan(clone_request(&f, &["target"], json!({})));
        assert!(refused(&same).is_empty() && warned(&same, "table"), "{what}: {same}");
    }
    let f = Fake::default();
    f.add("source", good, 512);
    f.add("target", dirt(50 * MIB), 512);
    assert!(!warned(&f.plan(clone_request(&f, &["target"], json!({}))), "table"));
}

/// A volume at 1 MiB of a GPT disk, and what a copy to a disk with sectors of `to` bytes gives.
fn volume_disk(volume: &[u8], to: u32) -> Fake {
    let f = Fake::default();
    let mibs = (volume.len() as u64).div_ceil(MIB);
    f.add("source", gpt_disk(mibs + 3, 512, &[(1, mibs, volume)]), 512);
    f.add("target", vec![0; (if to == 512 { mibs + 60 } else { 300 } * MIB) as usize], to);
    f
}

/// A copy with the files of a FAT must not lose the files of a folder that it can't read to its end.
#[test]
fn a_damaged_folder_is_not_a_smaller_folder() {
    let good = common::fat::build(16).data;
    let fs = conqueror_disk::fs::open(common::Patched::new(good.clone())).unwrap();
    let folder = common::walk(&*fs, Default::default()).into_iter().find(|e| e.folder && e.path != "/").unwrap();
    let place = |i: usize| folder.extents[i].offset.unwrap();
    let (layout, reserved) = (fs.layout(), 4 * 512);
    let entry = |i: usize| reserved + ((place(i) - layout.first) / layout.cluster_size + 2) as usize * 2;
    let small = common::walk(&*fs, Default::default()).into_iter().find(|e| e.path == "/SMALL.TXT").unwrap().id as u16;
    let plan = |d: &[u8], bad: Option<u64>| {
        let f = volume_disk(d, 4096);
        if let Some(at) = bad {
            f.disk("source").lock().unwrap().bad = vec![(MIB + at, 512)];
        }
        f.plan(clone_request(&f, &["target"], json!({})))
    };
    assert!(refused(&plan(&good, None)).is_empty());
    // the chain of the folder: free, a bad cluster, the cluster of a file
    for v in [0u16, 0xFFF7, small] {
        let mut d = good.clone();
        p16(&mut d, entry(0), v);
        assert_eq!(refused(&plan(&d, None)), ["sector"], "{v:#x}");
    }
    assert_eq!(refused(&plan(&good, Some(place(1)))), ["sector"], "a sector of the folder can't be read");
    // a folder without a cluster
    let at = good.windows(11).position(|w| w == b"FOTOS_~1   ").unwrap();
    let mut d = good.clone();
    p16(&mut d, at + 26, 0);
    assert_eq!(refused(&plan(&d, None)), ["sector"]);
    // half of a character in a long name: it would come to the copy as another name
    let at = good.windows(10).position(|w| w == b"F\0r\0a\0g\0m\0").unwrap();
    let mut d = good.clone();
    p16(&mut d, at + 2, 0xD800);
    assert_eq!(refused(&plan(&d, None)), ["sector"]);
}

/// The start of an old file system stays when another program makes a RAID, a volume group or a pool in its partition.
#[test]
fn an_old_file_system_does_not_hide_the_new_owner() {
    let fat = common::fat::build(16).data;
    // data in the clusters that are free for the old FAT
    let fill = |mut d: Vec<u8>| {
        let from = d.len() / 2;
        let noise = common::content(77, d.len() - from);
        d[from..].copy_from_slice(&noise);
        d
    };
    let mut raid = fill(fat.clone());
    p32(&mut raid, 4096, 0xa92b_4efc);
    p32(&mut raid, 4100, 1);
    let mut group = fill(fat.clone());
    group[512..520].copy_from_slice(b"LABELONE");
    group[536..544].copy_from_slice(b"LVM2 001");
    let mut pool = fill(fat.clone());
    pool[130 * 1024..130 * 1024 + 8].copy_from_slice(&0x00ba_b10c_u64.to_le_bytes());
    for (what, d) in [("raid", raid), ("group", group), ("pool", pool)] {
        // an image leaves out what is free
        let t = image_common::Tmp::new();
        let raw = t.write("source.bin", &d);
        let args = json!({"source": image_common::disk(&raw, 512), "target": {"path": t.path("a.cqimg")}, "mode": "used"});
        assert_eq!(image_common::ask("image_make", args).done()["written"], true);
        assert!(image_common::read_image(&t.path("a.cqimg"), None) == d, "{what}: the image is not complete");
        let f = volume_disk(&d, 512);
        let end = f.apply(clone_request(&f, &["target"], json!({})));
        assert_eq!(end["event"], "done", "{what}: {end}");
        assert!(f.data("target")[MIB as usize..][..d.len()] == d[..], "{what}: the copy is not complete");
        let f = volume_disk(&d, 4096);
        assert_eq!(refused(&f.plan(clone_request(&f, &["target"], json!({})))), ["sector"], "{what}");
    }
    // the mark of a mirror is at the end: the file system is in use, but a new one is not a part of the mirror
    let mut mirror = fat.clone();
    mirror.resize(mibs_of(&mirror), 0);
    let at = ((mirror.len() / 512 - 16) & !7) * 512;
    p32(&mut mirror, at, 0xa92b_4efc);
    p32(&mut mirror, at + 4, 1);
    let f = volume_disk(&mirror, 4096);
    assert_eq!(refused(&f.plan(clone_request(&f, &["target"], json!({})))), ["sector"]);
}
fn mibs_of(d: &[u8]) -> usize {
    d.len().div_ceil(MIB as usize) * MIB as usize
}

/// The BIOS start partition has the code of a boot loader. An old file system in it does not decide what the copy has.
#[test]
fn a_start_partition_with_an_old_file_system() {
    let mut d = common::fat::build(12).data;
    let from = d.len() / 2;
    let noise = common::content(78, d.len() - from);
    d[from..].copy_from_slice(&noise);
    for to in [512, 4096] {
        let f = volume_disk(&d, to);
        {
            let disk = f.disk("source");
            let mut disk = disk.lock().unwrap();
            bios_start(&mut disk.data);
        }
        let end = f.apply(clone_request(&f, &["target"], json!({})));
        assert_eq!(end["event"], "done", "{to}: {end}");
        assert!(f.data("target")[MIB as usize..][..d.len()] == d[..], "{to}");
    }
}
/// The first partition of a GPT gets the type of a BIOS start partition ("Hah!IdontNeedEFI").
fn bios_start(d: &mut [u8]) {
    let size = d.len();
    for (header, at) in [(512, 1024), (size - 512, size - 512 - 128 * 128)] {
        d[at..at + 16].copy_from_slice(b"Hah!IdontNeedEFI");
        let sum = table::crc32(&d[at..at + 128 * 128]);
        p32(d, header + 88, sum);
        p32(d, header + 16, 0);
        let sum = table::crc32(&d[header..header + 92]);
        p32(d, header + 16, sum);
    }
}

/// A device with a block of zeros, or a block that nobody can read.
struct Hole {
    data: std::sync::Arc<Vec<u8>>,
    at: usize,
    error: bool,
}
impl conqueror_disk::dev::Dev for Hole {
    fn size(&self) -> u64 {
        self.data.len() as u64
    }
    fn sector(&self) -> u32 {
        512
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> std::io::Result<()> {
        let from = offset as usize;
        buf.copy_from_slice(&self.data[from..from + buf.len()]);
        let (a, b) = (from.max(self.at), (from + buf.len()).min(self.at + 4096));
        if a < b {
            if self.error {
                return Err(std::io::Error::other("a bad block"));
            }
            buf[a - from..b - from].fill(0);
        }
        Ok(())
    }
}

/// The user copies files from a partition that Windows can't open. When the list misses files, it must say so.
#[test]
fn a_list_that_misses_files_says_it() {
    let images = [("xfs 5", common::xfs::build(true)), ("xfs 4", common::xfs::build(false)), ("btrfs", common::btrfs::build()), ("hfs+", common::hfsplus::build(false)), ("apfs", common::apfs::build(common::apfs::ONE))];
    for (name, mut image) in images {
        // the XFS image has a name without an inode, and a folder in itself: both get a good inode
        if name.starts_with("xfs") {
            let find = |d: &[u8], what: &[u8]| d.windows(what.len()).position(|w| w == what).unwrap();
            let at = find(&image.data, b"alpha");
            image.data[at - 9..at - 1].copy_from_slice(&common::xfs::ino(5, 2).to_be_bytes());
            let at = find(&image.data, b"loop") + if name == "xfs 5" { 5 } else { 4 };
            image.data[at..at + 4].copy_from_slice(&(common::xfs::ino(5, 2) as u32).to_be_bytes());
        }
        let data = std::sync::Arc::new(image.data);
        // (count, note) of the list, or None when there is no list
        let list = |at: usize, error: bool| {
            let f = conqueror_disk::fs::open(std::sync::Arc::new(Hole { data: data.clone(), at, error })).ok()?;
            let mut n = 0;
            f.walk_names(&mut |_, _| Ok(()), &mut |_| {
                n += 1;
                Ok(())
            })
            .ok()?;
            Some((n, f.note()))
        };
        let (all, note) = list(data.len(), false).unwrap();
        assert_eq!(note, None, "{name}");
        let mut less = 0;
        for at in (0..data.len()).step_by(4096) {
            for error in [false, true] {
                if let Some((n, note)) = list(at, error).filter(|l| l.0 < all) {
                    less += 1;
                    assert!(note.is_some(), "{name}: the block at {at} hides {} of {all} items", all - n);
                }
            }
        }
        assert!(less > 0 || name == "apfs", "{name}");
    }
}
