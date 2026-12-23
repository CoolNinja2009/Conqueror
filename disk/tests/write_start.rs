//! The start files of a clone with new IDs (`write::start`).
#![cfg(feature = "write")]
mod common;
mod write_common;

use std::sync::Arc;

use conqueror_disk::fs::{self, Walk};
use conqueror_disk::write::dev::{Fence, Sys};
use conqueror_disk::write::start::{self, start_file, Done, Swaps, What};
use write_common::Fake;

const OLD: [u8; 16] = [0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b];
const NEW: [u8; 16] = [7; 16];

#[test]
fn the_files() {
    assert_eq!(start_file("/EFI/Microsoft/Boot/BCD"), Some(What::Hive));
    assert_eq!(start_file("/Windows/System32/config/SYSTEM"), Some(What::Hive));
    assert_eq!(start_file("/etc/fstab"), Some(What::Text));
    assert_eq!(start_file("/loader/entries/arch.conf"), Some(What::Text));
    assert_eq!(start_file("/boot/grub/grub.cfg"), Some(What::Text));
    for no in ["/", "/home/a/etc/fstab", "/Windows/System32/config/SYSTEM.LOG1", "/users/grub.cfg", "/etc/fstab.old"] {
        assert_eq!(start_file(no), None, "{no}");
    }
}

#[test]
fn values_of_windows() {
    let mut s = Swaps::default();
    s.guid(OLD, NEW);
    s.guid([0; 16], [9; 16]);
    let mut hive = common::content(1, 4000);
    hive[1001..1017].copy_from_slice(&OLD);
    hive[3984..4000].copy_from_slice(&OLD);
    assert_eq!(s.find(What::Hive, &hive), vec![(1001, NEW.to_vec()), (3984, NEW.to_vec())]);
    assert!(s.find(What::Hive, &[]).is_empty() && s.find(What::Text, &hive).is_empty());

    // an MBR disk: the signature alone is not enough, because 4 bytes can be anything
    let mut s = Swaps::default();
    s.mbr((0x11223344, 0x55667788), vec![(1 << 20, 2 << 20), (5 << 30, 6 << 30)]);
    let mut hive = vec![0u8; 512];
    hive[8..12].copy_from_slice(&0x11223344u32.to_le_bytes());
    assert!(s.find(What::Hive, &hive).is_empty());
    // a device of the BCD store
    hive[100..108].copy_from_slice(&(5u64 << 30).to_le_bytes());
    hive[120] = 1;
    hive[124..128].copy_from_slice(&0x11223344u32.to_le_bytes());
    // a drive letter
    hive[200..204].copy_from_slice(&0x11223344u32.to_le_bytes());
    hive[204..212].copy_from_slice(&(1u64 << 20).to_le_bytes());
    let new = 0x55667788u32.to_le_bytes().to_vec();
    assert_eq!(s.find(What::Hive, &hive), vec![(100, (6u64 << 30).to_le_bytes().to_vec()), (124, new.clone()), (200, new), (204, (2u64 << 20).to_le_bytes().to_vec())]);
}

#[test]
fn values_of_linux() {
    let mut s = Swaps::default();
    s.guid(OLD, NEW);
    s.mbr((0xabcd1234, 0x0000beef), vec![]);
    s.serial([0x78, 0x56, 0x34, 0x12, 0, 0, 0, 0], [0xEF, 0xBE, 0xAD, 0xDE, 0, 0, 0, 0], false);
    s.serial([1, 2, 3, 4, 5, 6, 7, 8], [9; 8], true);
    let text = "PARTUUID=c12a7328-f81f-11d2-ba4b-00a0c93ec93b / ext4\nUUID=1234-5678 /boot vfat\nUUID=0807060504030201 /win ntfs\nroot=PARTUUID=abcd1234-02\nPARTUUID=C12A7328-F81F-11D2-BA4B-00A0C93EC93B x\nX1234-5678 1234-56789 91234-5678\n";
    let mut out = text.as_bytes().to_vec();
    for (at, new) in s.find(What::Text, text.as_bytes()) {
        out[at..at + new.len()].copy_from_slice(&new);
    }
    let want = "PARTUUID=07070707-0707-0707-0707-070707070707 / ext4\nUUID=DEAD-BEEF /boot vfat\nUUID=0909090909090909 /win ntfs\nroot=PARTUUID=0000beef-02\nPARTUUID=07070707-0707-0707-0707-070707070707 x\nX1234-5678 1234-56789 91234-5678\n";
    assert_eq!(String::from_utf8(out).unwrap(), want);
}

/// In each file system, the new values come into the files, and nothing else changes.
#[test]
fn in_a_file_system() {
    for (name, image) in [("fat", common::fat::build(32)), ("ntfs", common::ntfs::build()), ("ext", common::ext::build()), ("exfat", common::exfat::build())] {
        let base = common::Patched::new(image.data.clone());
        let volume = fs::open(base.clone()).unwrap();
        let mut list = Vec::new();
        volume.walk(Walk::default(), &mut |_, _| Ok(()), &mut |e| {
            if !e.folder && !e.link && !e.other && !e.path.contains(':') && e.valid == e.size && e.size > 1000 && e.extents.iter().all(|x| x.offset.is_some() && !x.unwritten) {
                list.push(e);
            }
            Ok(())
        }).unwrap();
        let file = list.iter().find(|e| !e.resident && !e.compressed && !e.encrypted && !e.extents.is_empty()).unwrap_or_else(|| panic!("{name}: no file for the test"));
        // the old value over the end of the first piece when the file has more than one, else in its middle
        let at = if file.extents.len() > 1 { file.extents[0].length - 7 } else { 333 };
        let mut data = image.data.clone();
        let mut places = Vec::new();
        for (i, b) in OLD.iter().enumerate() {
            let o = at + i as u64;
            let x = file.extents.iter().find(|x| x.file_offset <= o && o < x.file_offset + x.length).unwrap();
            places.push((x.offset.unwrap() + o - x.file_offset) as usize);
            data[places[i]] = *b;
        }
        let f = Fake::default();
        let mut disk = vec![0u8; 1 << 20];
        disk.extend_from_slice(&data);
        disk.resize(disk.len().next_multiple_of(1 << 20), 0xEE);
        let before = disk.clone();
        f.add("target", disk, 512);
        let mut s = Swaps::default();
        s.guid(OLD, NEW);
        let (start, len) = (1u64 << 20, data.len() as u64);
        let fence = Fence::new(f.open_write("target", 512).unwrap(), vec![(start, len)]);
        let mut done = Done::default();
        let path = file.path.clone();
        start::correct(f.open("target", 512).unwrap(), start, len, &s, &|p| (p == path).then_some(What::Hive), &fence, &mut done).unwrap();
        assert_eq!(done, Done { files: 1, left: vec![] }, "{name}");
        let mut want = before;
        for p in places {
            want[start as usize + p] = NEW[0];
        }
        assert!(f.data("target") == want, "{name}: other bytes changed");
        let after = fs::open(Arc::new(conqueror_disk::dev::Window::new(f.open("target", 512).unwrap(), start, len))).unwrap();
        let mut now = vec![0; 16];
        assert_eq!(after.read_file(file, at, &mut now).unwrap(), 16);
        assert_eq!(now, NEW, "{name}");
    }
}
