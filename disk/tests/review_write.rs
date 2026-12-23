//! Faults that a review of ConquerorDiskWrite found. Each test failed before its correction.
#![cfg(feature = "write")]
mod common;
mod write_common;

use conqueror_disk::dev::MemDev;
use conqueror_disk::table::{self, crc32};
use serde_json::json;
use write_common::*;

const MARK: &[u8] = b"these bytes are in a cluster that the bitmap calls free";

/// A clone in the mode "used" of a disk with this one volume. `at`: the place of the mark in the volume. True: the mark came over.
fn mark_comes_over(mut volume: Vec<u8>, at: usize, snapshot: bool) -> bool {
    volume[at..at + MARK.len()].copy_from_slice(MARK);
    let f = Fake::default();
    let mib = (volume.len() as u64).div_ceil(MIB);
    f.add("source", gpt_disk(mib + 3, 512, &[(1, mib, &volume)]), 512);
    f.add("target", dirt((mib + 3) * MIB), 512);
    f.add("snapshot", volume, 512);
    let mut request = clone_request(&f, &["target"], json!({}));
    if snapshot {
        request["source"]["volumes"] = json!([{"number": 1, "path": "snapshot"}]);
    }
    let done = f.apply(request);
    assert_eq!((done["event"].as_str(), done["checked"].as_bool()), (Some("done"), Some(true)), "{done}");
    let from = MIB as usize + at;
    f.data("target")[from..from + MARK.len()] == *MARK
}

/// The start of a cluster that the file system calls free, behind the head of the volume, which always goes over.
fn free_place(volume: &[u8]) -> usize {
    let f = conqueror_disk::fs::open(common::Patched::new(volume.to_vec())).unwrap();
    let (l, used) = (f.layout(), common::used(&*f));
    let first = (256 << 10) / l.cluster_size;
    let free = (first..l.clusters).find(|c| !used.iter().any(|u| u.0 <= *c && *c < u.0 + u.1)).unwrap();
    (l.first + free * l.cluster_size) as usize
}

/// NTFS with a $Volume (its flags) and a $LogFile that is clean or not.
fn ntfs(flags: u16, clean_log: bool) -> Vec<u8> {
    use common::ntfs::{attr, attr_runs};
    let mut d = common::ntfs::build().data;
    let mut info = vec![0u8; 12];
    info[8] = 3;
    info[9] = 1;
    info[10..12].copy_from_slice(&flags.to_le_bytes());
    // the log is at cluster 1000, which the bitmap has as used after this
    let log = [(Some(1000u64), 2u64)];
    for (n, a) in [(2usize, attr_runs(0x80, "", 0, 0, &log, 8192, 8192, 0)), (3, attr(0x70, "", 0, &info))] {
        let mut r = vec![0u8; 1024];
        r[..4].copy_from_slice(b"FILE");
        for (at, v) in [(4, 48u16), (6, 3), (16, 1), (18, 1), (20, 56), (22, 1)] {
            r[at..at + 2].copy_from_slice(&v.to_le_bytes());
        }
        r[28..32].copy_from_slice(&1024u32.to_le_bytes());
        r[56..56 + a.len()].copy_from_slice(&a);
        let end = 56 + a.len();
        r[end..end + 4].fill(0xFF);
        r[24..28].copy_from_slice(&(end as u32 + 8).to_le_bytes());
        // the update sequence: the number 1 at the end of each sector
        r[48] = 1;
        for (i, tail) in [510usize, 1022].into_iter().enumerate() {
            let old = [r[tail], r[tail + 1]];
            r[50 + i * 2..52 + i * 2].copy_from_slice(&old);
            r[tail..tail + 2].copy_from_slice(&[1, 0]);
        }
        d[4 * 4096 + n * 1024..][..1024].copy_from_slice(&r);
    }
    for page in [1000 * 4096, 1001 * 4096] {
        d[page..page + 4].copy_from_slice(b"RSTR");
        d[page + 0x18] = 0x30;
        d[page + 0x30] = 5;
        // the list of the clients: empty when the log was closed
        d[page + 0x30 + 12..page + 0x30 + 14].copy_from_slice(&(if clean_log { 0xFFFFu16 } else { 0 }).to_le_bytes());
    }
    d[3 * 4096 + 1000 / 8] |= 3;
    d
}

/// The bitmap of a volume that was not closed well can miss clusters of files. Such a volume goes over with all its bytes.
#[test]
fn a_volume_that_was_not_closed_well_goes_over_in_full() {
    let exfat = common::exfat::build().data;
    let ext = common::ext::build().data;
    let (a, b) = (free_place(&exfat), free_place(&ext));
    assert!(!mark_comes_over(exfat.clone(), a, false), "a clean volume: only the used blocks");
    assert!(!mark_comes_over(ext.clone(), b, false), "a clean volume: only the used blocks");

    let mut d = exfat;
    d[106] |= 2;
    assert!(mark_comes_over(d, a, false), "exFAT with VolumeDirty");
    let mut d = ext.clone();
    d[1024 + 96] |= 4;
    assert!(mark_comes_over(d, b, false), "ext4 with a journal that waits");
    let mut d = ext;
    d[1024 + 58] &= !1;
    assert!(mark_comes_over(d, b, false), "ext2 that was not unmounted");

    let at = 900 * 4096;
    assert!(!mark_comes_over(ntfs(0, true), at, false), "a clean volume: only the used blocks");
    assert!(mark_comes_over(ntfs(1, true), at, false), "NTFS with the dirty flag");
    assert!(mark_comes_over(ntfs(0, false), at, false), "NTFS with changes in its log");
    // Windows wrote the bitmap before the snapshot, but its log is open
    assert!(!mark_comes_over(ntfs(0, false), at, true), "a snapshot of a mounted volume");
}

/// GRUB has its second part behind the MBR. A saved MBR must not write zeros there.
#[test]
fn a_saved_mbr_keeps_the_loader_behind_it() {
    let mut disk = common::parts::mbr(4096, 512);
    disk[512..1024].fill(0xEB);
    let end = disk.len();
    disk[end - 512..].fill(0x77);
    let saved = conqueror_disk::write::tables::save(&MemDev(disk.clone(), 512)).unwrap();
    let f = Fake::default();
    f.add("target", disk.clone(), 512);
    let done = f.apply(json!({"op": "table_write", "source": {"table": saved}, "targets": [f.request_disk("target")]}));
    assert_eq!(done["event"], "done", "{done}");
    assert!(f.data("target")[512..] == disk[512..], "the same table on the same disk changes nothing behind sector 0");
    // a GPT goes: an MBR and a GPT on one disk is a table that nobody understands
    f.add("target", gpt_disk(2, 512, &[]), 512);
    let done = f.apply(json!({"op": "table_write", "source": {"table": saved}, "targets": [f.request_disk("target")]}));
    assert_eq!(done["event"], "done", "{done}");
    let t = f.data("target");
    assert!(t[512..1024].iter().chain(&t[t.len() - 512..]).all(|b| *b == 0));
}

/// A GPT with a list of `count` entries of `size` bytes, at LBA `at`.
fn long_gpt(sectors: u64, count: u32, size: usize, at: u64, parts: &[(u64, u64)]) -> Vec<u8> {
    let mut d = vec![0u8; sectors as usize * 512];
    common::parts::mbr_entry(&mut d, 446, 0, 0xEE, 1, sectors as u32 - 1);
    d[510..512].copy_from_slice(&[0x55, 0xAA]);
    let mut list = vec![0u8; count as usize * size];
    for (i, p) in parts.iter().enumerate() {
        let e = &mut list[i * size..];
        e[..16].copy_from_slice(&common::parts::BASIC);
        e[16..32].fill(i as u8 + 1);
        e[32..40].copy_from_slice(&p.0.to_le_bytes());
        e[40..48].copy_from_slice(&p.1.to_le_bytes());
    }
    let n = (list.len() as u64).div_ceil(512);
    let last = sectors - 1;
    for (my, other, place) in [(1, last, at), (last, 1, last - n)] {
        let mut h = vec![0u8; 92];
        h[..8].copy_from_slice(b"EFI PART");
        for (o, v) in [(8, 0x10000u32), (12, 92), (80, count), (84, size as u32), (88, crc32(&list))] {
            h[o..o + 4].copy_from_slice(&v.to_le_bytes());
        }
        for (o, v) in [(24, my), (32, other), (40, at + n), (48, last - n - 1), (72, place)] {
            h[o..o + 8].copy_from_slice(&v.to_le_bytes());
        }
        h[56..72].fill(9);
        let crc = crc32(&h);
        h[16..20].copy_from_slice(&crc.to_le_bytes());
        d[my as usize * 512..][..92].copy_from_slice(&h);
        d[place as usize * 512..][..list.len()].copy_from_slice(&list);
    }
    d
}

/// The list of a GPT must not lie over the first partition: the table is written after the check of the content.
#[test]
fn a_long_gpt_list_never_covers_a_partition() {
    // 1,024 entries of 2,048 bytes are 2 MiB, and the partition is behind them on the source
    let mut disk = long_gpt(16 * 2048, 1024, 2048, 2, &[(6144, 8191)]);
    disk[6144 * 512..][..MARK.len()].copy_from_slice(MARK);
    let f = Fake::default();
    f.add("source", disk, 512);
    f.add("target", dirt(16 * MIB), 512);
    let mut request = clone_request(&f, &["target"], json!({}));
    request["parts"] = json!([{"from": 1, "start": MIB, "length": MIB}]);
    let end = f.apply(request);
    if end["event"] == "done" {
        assert!(f.data("target")[MIB as usize..][..MARK.len()] == *MARK, "the list is over the partition: {end}");
    } else {
        assert!(f.disk("target").lock().unwrap().writes.is_empty(), "{end}");
    }

    // a saved table: the partition starts at sector 10, inside the place of a list with 128 entries
    let saved = conqueror_disk::write::tables::save(&MemDev(long_gpt(4096, 4, 128, 2, &[(10, 99)]), 512)).unwrap();
    let mut target = vec![0u8; 4096 * 512];
    target[10 * 512..][..MARK.len()].copy_from_slice(MARK);
    f.add("target", target, 512);
    f.apply(json!({"op": "table_write", "source": {"table": saved}, "targets": [f.request_disk("target")]}));
    assert!(f.data("target")[10 * 512..][..MARK.len()] == *MARK, "the list is over the partition");
}

/// The list of a GPT can be at another place than sector 2: some boards have their loader there. A new partition must not write over it.
#[test]
fn a_new_partition_keeps_what_is_before_the_gpt_list() {
    let mut target = long_gpt(16 * 2048, 128, 128, 1024, &[(4096, 6143)]);
    target[2 * 512..][..MARK.len()].copy_from_slice(MARK);
    let dev = MemDev(target.clone(), 512);
    let t = table::read(&dev);
    assert_eq!((t.gpt().unwrap().header.entries_lba, t.differences(&dev).len()), (1024, 0));
    let f = Fake::default();
    f.add("source", source_disk(), 512);
    f.add("target", target, 512);
    let mut request = clone_request(&f, &["target"], json!({}));
    let length = partitions(&f.data("source"), 512)[2].1;
    request["op"] = json!("clone_part");
    request["parts"] = json!([{"from": 3, "start": 8 * MIB, "length": length}]);
    let end = f.apply(request);
    assert!(f.data("target")[2 * 512..][..MARK.len()] == *MARK, "{end}");
}

/// A snapshot of another volume than the partition would give the target wrong content with a correct check.
#[test]
fn a_snapshot_of_another_volume_is_refused() {
    let f = Fake::default();
    let mine = common::exfat::build().data;
    let mut other = mine.clone();
    other[100] ^= 0xFF; // the serial number of the volume
    f.add("source", gpt_disk(8, 512, &[(1, 2, &mine), (4, 2, &common::ext::build().data[..MIB as usize])]), 512);
    f.add("target", dirt(8 * MIB), 512);
    f.add("same", mine.clone(), 512);
    f.add("other", other, 512);
    f.add("fat", common::fat::build(16).data, 512);
    for (path, good) in [("same", true), ("other", false), ("fat", false)] {
        let mut request = clone_request(&f, &["target"], json!({}));
        request["source"]["volumes"] = json!([{"number": 1, "path": path}]);
        assert_eq!(f.plan(request)["can_apply"] == true, good, "{path}");
    }
}

/// The smallest length comes from the snapshot too: the mounted volume changes between the plan and the apply.
#[test]
fn the_plan_of_a_snapshot_does_not_change_with_the_volume() {
    let f = Fake::default();
    let fat = common::fat::build(16).data;
    let mib = (fat.len() as u64).div_ceil(MIB);
    f.add("source", gpt_disk(mib + 3, 512, &[(1, mib, &fat)]), 512);
    f.add("target", gpt_disk(mib + 3, 512, &[]), 512);
    f.add("snapshot", fat.clone(), 512);
    let mut request = clone_request(&f, &["target"], json!({}));
    request["op"] = json!("clone_part");
    request["parts"] = json!([{"from": 1, "start": MIB, "length": mib * MIB}]);
    request["source"]["volumes"] = json!([{"number": 1, "path": "snapshot"}]);
    let before = f.plan(request.clone());
    assert_eq!(before["can_apply"], true, "{before}");
    // a program writes a file: the last cluster of the FAT is in use now
    let reserved = u64::from(fat[14]) + u64::from(fat[15]) * 256;
    let size = usize::from(u16::from_le_bytes([fat[22], fat[23]])) * 512;
    let clusters = conqueror_disk::fs::open(common::Patched::new(fat)).unwrap().layout().clusters as usize;
    let at = (MIB + reserved * 512) as usize;
    assert!((clusters + 2) * 2 <= size);
    f.disk("source").lock().unwrap().data[at + (clusters + 1) * 2..][..2].fill(0xFF);
    let after = f.plan(request);
    assert_eq!((&before["min"], &before["parts"]), (&after["min"], &after["parts"]));
}

/// Another disk comes to the path between the plan and the open for writing. Both are blank, so size and table are the same.
#[test]
fn a_disk_that_changes_before_the_open_is_not_written() {
    let f = Fake::default();
    f.add("source", source_disk(), 512);
    f.add("target", vec![0; 32 * MIB as usize], 512);
    let request = clone_request(&f, &["target"], json!({}));
    *f.swap.lock().unwrap() = Some("target".into());
    let end = f.apply(request);
    assert_eq!(end["code"], "identity", "{end}");
    assert!(f.disk("target").lock().unwrap().writes.is_empty());
}

/// Windows counts the partitions of an MBR without its empty entries, so its number 2 can be the entry 3. The request tells where each is.
#[test]
fn the_numbers_of_the_caller_name_partitions_by_their_start() {
    let mut disk = vec![0u8; 8 * MIB as usize];
    disk[440] = 7;
    common::parts::mbr_entry(&mut disk, 462, 0, 0x83, 2048, 2048); // entry 2
    common::parts::mbr_entry(&mut disk, 478, 0, 0x83, 4096, 2048); // entry 3
    disk[510..512].copy_from_slice(&[0x55, 0xAA]);
    disk[MIB as usize..][..5].copy_from_slice(b"first");
    disk[2 * MIB as usize..][..6].copy_from_slice(b"second");
    let f = Fake::default();
    f.add("source", disk, 512);
    f.add("target", dirt(8 * MIB), 512);
    let mut request = clone_request(&f, &["target"], json!({}));
    request["source"]["numbers"] = json!([{"number": 1, "start": MIB}, {"number": 2, "start": 2 * MIB}]);
    request["parts"] = json!([{"from": 2, "start": MIB, "length": 2 * MIB}]);
    let plan = f.plan(request.clone());
    assert_eq!(plan["parts"][0]["from"], 2, "{plan}");
    let done = f.apply(request.clone());
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(done["targets"][0]["parts"][0]["from"], 2, "{done}");
    assert!(f.data("target")[MIB as usize..].starts_with(b"second"));
    // a partition that is not in the table is an error, and not another partition
    f.add("target", dirt(8 * MIB), 512);
    request["targets"] = json!([f.request_disk("target")]);
    request["source"]["numbers"] = json!([{"number": 1, "start": MIB}, {"number": 2, "start": 3 * MIB}]);
    assert_ne!(f.plan(request)["can_apply"], true);
}
