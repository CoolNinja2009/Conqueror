//! MBR, GPT, the boot sectors, the signatures and the operations on images.
mod common;
use common::*;
use conqueror_disk::dev::MemDev;
use conqueror_disk::{boot, ident, table};
use serde_json::Value;

const MB: usize = 1024 * 1024;

fn rows(events: &[Value]) -> Vec<&Value> {
    events.iter().filter(|e| e["event"] == "row").collect()
}
fn done(events: &[Value]) -> &Value {
    let last = events.last().unwrap();
    assert_eq!(last["event"], "done", "{last}");
    last
}

#[test]
fn mbr_and_logical_partitions() {
    for sector in [512usize, 4096] {
        let dev = MemDev(parts::mbr(600, sector), sector as u32);
        let t = table::read(&dev);
        assert_eq!(t.style, table::Style::Mbr);
        let list: Vec<(u32, u64, u64)> = t.partitions(&dev).iter().map(|p| (p.n, p.start / sector as u64, p.length / sector as u64)).collect();
        assert_eq!(list, [(1, 64, 100), (5, 202, 50), (6, 302, 40)]);
    }
    // a chain that goes back ends
    let mut d = parts::mbr(600, 512);
    parts::mbr_entry(&mut d[300 * 512..], 462, 0, 0x05, 0, 1);
    parts::mbr_entry(&mut d[200 * 512..], 462, 0, 0x05, 100, 1);
    parts::mbr_entry(&mut d[300 * 512..], 462, 0, 0x05, 100, 1);
    assert_eq!(table::read(&MemDev(d, 512)).mbr.unwrap().logical.len(), 2);
}

#[test]
fn gpt_and_its_copy() {
    assert_eq!(table::crc32(b"123456789"), 0xCBF4_3926);
    for sector in [512usize, 4096] {
        let data = parts::gpt(600, sector, &[(40, 99, "Données"), (100, 199, "two")]);
        let dev = MemDev(data.clone(), sector as u32);
        let t = table::read(&dev);
        assert_eq!(t.style, table::Style::Gpt);
        assert!(t.main.as_ref().unwrap().ok() && t.copy.as_ref().unwrap().ok());
        assert_eq!(t.differences(&dev), Vec::<String>::new());
        let p = t.partitions(&dev);
        assert_eq!((p[0].n, p[0].name.as_str(), p[1].length), (1, "Données", 100 * sector as u64));
        assert_eq!(table::guid_name(&p[0].type_guid.unwrap()), "Basic data");

        // a damaged main table: the copy is in use
        let mut bad = data.clone();
        bad[sector + 40] ^= 1;
        let dev = MemDev(bad, sector as u32);
        let t = table::read(&dev);
        assert!(!t.main.as_ref().unwrap().header_ok && t.gpt().unwrap().ok());
        assert!(t.differences(&dev).iter().any(|d| d.contains("header of the main GPT")));
        assert_eq!(t.partitions(&dev).len(), 2);
    }
}

#[test]
fn table_op() {
    let image = TempImage::new("table", &parts::gpt(600, 512, &[(40, 99, "one")]));
    let events = serve(&format!(r#"{{"v":1,"id":1,"req":"read","op":"table","disk":{}}}"#, image.disk()));
    let d = done(&events);
    assert_eq!((d["style"].as_str(), d["main"].as_str(), d["copy"].as_str()), (Some("gpt"), Some("ok"), Some("ok")));
    assert_eq!(d["differences"].as_array().unwrap().len(), 0);
    let r = rows(&events);
    for area in ["mbr", "gpt", "gpt_copy", "entry"] {
        assert!(r.iter().any(|x| x["area"] == area), "{area}");
    }
    let entry = r.iter().find(|x| x["area"] == "entry").unwrap();
    assert_eq!((entry["first"].as_u64(), entry["type_name"].as_str(), entry["name"].as_str()), (Some(40), Some("Basic data"), Some("one")));

    let image = TempImage::new("mbr", &parts::mbr(600, 512));
    let events = serve(&format!(r#"{{"v":1,"id":1,"req":"read","op":"table","disk":{}}}"#, image.disk()));
    assert_eq!(done(&events)["style"], "mbr");
    assert_eq!(rows(&events).iter().filter(|x| x["area"] == "entry").count(), 4);
}

#[test]
fn boot_sectors_and_their_copies() {
    for (image, fs, copy) in [
        (ntfs::build(), "ntfs", "same"),
        (fat::build(32), "fat32", "same"),
        (fat::build(16), "fat", "none"),
        (fat::build(12), "fat", "none"),
        (exfat::build(), "exfat", "same"),
        (ext::build(), "ext", "same"),
    ] {
        let dev = MemDev(image.data.clone(), 512);
        let b = boot::look(&dev).unwrap_or_else(|| panic!("no boot data: {fs}"));
        assert_eq!((b.fs, b.main_ok, b.copy), (fs, true, copy), "{fs}");
        let file = TempImage::new(&format!("boot-{fs}-{}", image.data.len()), &image.data);
        let events = file.request("boot", "{}");
        assert_eq!(done(&events)["copy"], copy);
        assert!(rows(&events).len() > 5);
        if copy == "same" && fs != "ext" {
            // without the main data, the copy still names the file system
            let mut bad = image.data.clone();
            let at = b.main_at as usize;
            bad[at..at + 512].fill(0);
            let b = boot::look(&MemDev(bad, 512)).unwrap_or_else(|| panic!("no copy: {fs}"));
            assert_eq!((b.fs, b.main_ok), (fs, false), "{fs}");
            assert_ne!(b.copy, "bad", "{fs}");
        }
    }
    assert!(boot::look(&MemDev(vec![0; MB], 512)).is_none());
    // ext without its main superblock: the copy is where mkfs puts it (1024-byte blocks, 8192 in each group)
    let mut d = vec![0; 9 * MB];
    let copy = ext::build().data[1024..2048].to_vec();
    put(&mut d, 8193 * 1024, &copy);
    let b = boot::look(&MemDev(d, 512)).unwrap();
    assert_eq!((b.fs, b.main_ok, b.copy_at), ("ext", false, Some(8193 * 1024)));
}

#[test]
fn signatures() {
    let kind = |d: Vec<u8>| ident::identify(&MemDev(d, 512)).unwrap().kind;
    let with = |at: usize, sig: &[u8]| {
        let mut d = vec![0u8; MB];
        put(&mut d, at, sig);
        d
    };
    assert_eq!(kind(vec![0; MB]), "empty");
    assert_eq!(kind(content(5, MB)), "random");
    assert_eq!(kind(with(100, b"text")), "unknown");
    assert_eq!(ident::identify(&MemDev(with(0, b"LUKS\xba\xbe\0\x02"), 512)).unwrap().text, "LUKS 2 encryption");
    for (at, sig, want) in [
        (3, &b"-FVE-FS-"[..], "bitlocker"),
        (512, b"LABELONE\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0LVM2 001", "lvm"),
        (4096, &[0xfc, 0x4e, 0x2b, 0xa9, 1, 0, 0, 0], "mdraid"),
        (MB - 65536, &[0xfc, 0x4e, 0x2b, 0xa9, 0, 0, 0, 0], "mdraid"),
        (128 * 1024 + 2048, &[0x0c, 0xb1, 0xba, 0, 0, 0, 0, 0], "zfs"),
        (0x10040, b"_BHRfS_M", "btrfs"),
        (0, b"XFSB", "xfs"),
        (1024, &[0x10, 0x20, 0xF5, 0xF2], "f2fs"),
        (32, b"NXSB", "apfs"),
        (1024, b"H+\0\x04", "hfsplus"),
        (3, b"ReFS\0\0\0\0", "refs"),
        (4086, b"SWAPSPACE2", "swap"),
        (32769, b"CD001", "iso9660"),
        (0, b"hsqs", "squashfs"),
    ] {
        assert_eq!(kind(with(at, sig)), want);
    }
    for (image, want) in [(ntfs::build(), "ntfs"), (fat::build(12), "fat"), (exfat::build(), "exfat"), (ext::build(), "ext")] {
        assert_eq!(kind(image.data), want);
    }
}

/// A GPT disk with an NTFS partition at sector 2048.
fn disk_with_ntfs() -> (Vec<u8>, Image) {
    let inner = ntfs::build();
    let sectors = 2048 + inner.data.len() / 512 + 100;
    let mut d = parts::gpt(sectors, 512, &[(2048, 2048 + inner.data.len() as u64 / 512 - 1, "win")]);
    put(&mut d, 2048 * 512, &inner.data);
    (d, inner)
}

#[test]
fn identify_who_and_map() {
    let (d, inner) = disk_with_ntfs();
    let base = 2048 * 512u64;
    let cs = inner.cluster;
    let file = TempImage::new("who", &d);
    let events = serve(&format!(r#"{{"v":1,"id":1,"req":"read","op":"identify","disk":{}}}"#, file.disk()));
    assert_eq!(done(&events)["count"], 1);
    assert_eq!((rows(&events)[0]["kind"].as_str(), rows(&events)[0]["start"].as_u64()), (Some("ntfs"), Some(base)));

    let ranges = [(0u64, 512u64), (100 * 512, 512), (base + 101 * cs, 512), (base + 800 * cs, 4096), (base + 3 * cs, 10), (base + 700 * cs, 100)];
    let list: Vec<String> = ranges.iter().map(|r| format!(r#"{{"offset":{},"length":{}}}"#, r.0, r.1)).collect();
    let events = serve(&format!(r#"{{"v":1,"id":1,"req":"read","op":"who","disk":{},"args":{{"ranges":[{}]}}}}"#, file.disk(), list.join(",")));
    let count = done(&events)["count"].as_u64().unwrap();
    assert_eq!(count, rows(&events).len() as u64);
    let what = |at: u64| rows(&events).iter().find(|r| r["offset"] == at).map(|r| (r["what"].as_str().unwrap().to_string(), r["path"].as_str().map(str::to_string)));
    assert_eq!(what(0), Some(("table".into(), None)));
    assert_eq!(what(100 * 512), Some(("unallocated".into(), None)));
    assert_eq!(what(base + 101 * cs), Some(("file".into(), Some("/fragmented file.bin".into()))));
    assert_eq!(what(base + 800 * cs), Some(("free".into(), None)));
    assert_eq!(what(base + 3 * cs), Some(("system".into(), Some("/$Bitmap".into()))));
    assert_eq!(what(base + 700 * cs), Some(("free".into(), None)));

    let events = serve(&format!(r#"{{"v":1,"id":1,"req":"read","op":"map","disk":{},"part":{{"number":1,"start":{base},"length":{}}},"args":{{"cells":1024}}}}"#, file.disk(), inner.data.len()));
    let d = done(&events);
    assert_eq!((d["fs"].as_str(), d["clusters"].as_u64(), d["cluster"].as_u64()), (Some("ntfs"), Some(1023), Some(4096)));
    assert_eq!(d["fragmented"], 3 + 1);
    assert_eq!(d["worst"][0]["pieces"], 3);
    assert!(d["used"].as_u64().unwrap() > 40 && d["largest_free"].as_u64().unwrap() > 100);
    let row = rows(&events)[0];
    assert_eq!(row["used"].as_array().unwrap().len(), 1023);
    assert_eq!((row["used"][100].as_u64(), row["used"][800].as_u64(), row["broken"][100].as_u64(), row["system"][4].as_u64()), (Some(100), Some(0), Some(100), Some(100)));
}

#[test]
fn map_of_each_file_system() {
    for (i, image) in [fat::build(12), fat::build(32), exfat::build(), ext::build()].into_iter().enumerate() {
        let file = TempImage::new(&format!("map{i}"), &image.data);
        let events = file.request("map", r#"{"cells":8192}"#);
        assert!(done(&events)["files"].as_u64().unwrap() >= 3);
        assert!(done(&events)["fragmented"].as_u64().unwrap() >= 1);
        let cells: usize = rows(&events).iter().map(|r| r["used"].as_array().unwrap().len()).sum();
        assert!(cells > 500);
    }
}

#[test]
fn file_of_this_computer() {
    // a file in the folder of the build: the request needs no rights and no disk
    let path = std::env::current_exe().unwrap();
    let request = serde_json::json!({"v": 1, "id": 1, "req": "read", "op": "file", "args": {"path": path.to_str().unwrap()}});
    let events = serve(&request.to_string());
    let last = events.last().unwrap();
    if last["event"] == "error" {
        println!("file: {last}");
        return;
    }
    assert_eq!(last["size"].as_u64().unwrap(), std::fs::metadata(&path).unwrap().len());
    assert!(last["pieces"].as_u64().unwrap() >= 1);
    assert!(!rows(&events).is_empty());
}

#[test]
fn hostile_tables_and_boot() {
    fn one(dev: std::sync::Arc<Patched>) {
        let t = table::read(&*dev);
        let _ = (t.partitions(&*dev), t.areas(&*dev), t.differences(&*dev));
        let _ = boot::look(&*dev);
        let _ = ident::identify(&*dev);
    }
    let whole = |data: Vec<u8>, meta: Vec<(u64, u64)>| Image { data, meta, files: vec![], folders: vec![], deleted: vec![], cluster: 512 };
    hostile(&whole(parts::gpt(600, 512, &[(40, 99, "a")]), vec![(440, 72), (512, 92), (1024, 256), (599 * 512, 92)]), 7, 2000, one);
    hostile(&whole(parts::mbr(600, 512), vec![(440, 72), (200 * 512 + 440, 72), (300 * 512 + 440, 72)]), 8, 2000, one);
    for (seed, image) in [(9, ntfs::build()), (10, fat::build(32)), (11, exfat::build()), (12, ext::build())] {
        let mut meta = image.meta.clone();
        meta.truncate(1);
        hostile(&whole(image.data, meta), seed, 300, one);
    }
}

#[test]
fn old_copies_do_not_hide_a_new_file_system() {
    // a format as FAT32, exFAT or ext leaves the copy of the NTFS boot sector in the last sector
    let old = ntfs::build().data[..512].to_vec();
    for (mut image, fs) in [(fat::build(32), "fat32"), (exfat::build(), "exfat"), (ext::build(), "ext")] {
        let last = image.data.len() - 512;
        put(&mut image.data, last, &old);
        let b = boot::look(&MemDev(image.data, 512)).unwrap();
        assert_eq!((b.fs, b.main_ok), (fs, true));
    }
    // FAT32 over exFAT: the copy of the exFAT boot region is in the reserved sectors
    let mut d = fat::build(32).data;
    put(&mut d, 12 * 512, &exfat::build().data[12 * 512..24 * 512]);
    assert_eq!(boot::look(&MemDev(d, 512)).unwrap().fs, "fat32");

    // one file system from sector 0, with the copy of an old GPT behind it
    let volume = fat::build(32).data;
    let sectors = volume.len() / 512 + 100;
    let mut d = parts::gpt(sectors, 512, &[(2048, 4095, "old")]);
    put(&mut d, 0, &volume);
    let dev = MemDev(d, 512);
    let t = table::read(&dev);
    assert_eq!((t.style, t.copy.is_some_and(|g| g.ok())), (table::Style::None, true));
    assert_eq!(ident::identify(&dev).unwrap().kind, "fat");
}

#[test]
fn a_bad_sector_does_not_hide_the_file_system() {
    use conqueror_disk::dev::Faulty;
    let kind = |data: Vec<u8>, bad: u64| ident::identify(&Faulty { dev: std::sync::Arc::new(MemDev(data, 512)), bad: vec![(bad, 512)], slow: vec![] }).map(|f| f.kind);
    assert_eq!(kind(ntfs::build().data, 512).unwrap(), "ntfs");
    assert_eq!(kind(ext::build().data, 100 * 1024).unwrap(), "ext");
    // nobody knows what the bad sector has, so the disk is not empty
    assert_eq!(kind(vec![0; MB], 4096).unwrap(), "unknown");
    assert!(kind(vec![0; MB], 0).is_err());
}

/// A disk can need seconds for each read of a bad sector: a large bad area must not become hundreds of reads.
#[test]
fn a_large_bad_area_costs_few_reads() {
    use std::sync::atomic::{AtomicU32, Ordering};
    struct Count(Vec<u8>, u64, AtomicU32);
    impl conqueror_disk::dev::Dev for Count {
        fn size(&self) -> u64 {
            self.0.len() as u64
        }
        fn sector(&self) -> u32 {
            512
        }
        fn read_at(&self, at: u64, buf: &mut [u8]) -> std::io::Result<()> {
            if at + buf.len() as u64 > self.1 && at < 256 * 1024 {
                self.2.fetch_add(1, Ordering::Relaxed);
                return Err(std::io::ErrorKind::Other.into());
            }
            buf.copy_from_slice(&self.0[at as usize..at as usize + buf.len()]);
            Ok(())
        }
    }
    let mut data = ntfs::build().data;
    data.resize(MB, 0);
    let dev = Count(data.clone(), 8192, AtomicU32::new(0));
    assert_eq!(ident::identify(&dev).unwrap().kind, "ntfs");
    assert!(dev.2.load(Ordering::Relaxed) < 100, "{:?}", dev.2);
    // nothing at all: one read tells it
    let dev = Count(data, 0, AtomicU32::new(0));
    assert!(ident::identify(&dev).is_err());
    assert_eq!(dev.2.load(Ordering::Relaxed), 1);
}
