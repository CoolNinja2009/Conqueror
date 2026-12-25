//! The faults that the review of stage 5 found: erase, start media, and the overwrite of files and of free space. Each test failed before
//! its correction. All disks are in memory, and all files are in a temporary folder.
#![cfg(feature = "write")]
mod common;
mod copy_common;
mod media_common;
mod write_common;

use std::fs;
use std::io;
use std::path::Path;
use std::sync::atomic::{AtomicU32, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use common::{p32, parts, put};
use conqueror_disk::copy::Hooks;
use conqueror_disk::dev::Dev;
use conqueror_disk::media;
use conqueror_disk::sys::copy as sys;
use conqueror_disk::write::dev::Facts;
use copy_common::Env;
use media_common::{iso, xz, zip, Tmp};
use serde_json::{json, Value};
use write_common::{dirt, gpt_disk, partitions, Fake, MIB};

fn fake(data: Vec<u8>) -> Fake {
    let f = Fake::default();
    f.add("disk", data, 512);
    f
}
fn request(f: &Fake, op: &str, more: Value) -> Value {
    let mut r = json!({"op": op, "targets": [f.request_disk("disk")]});
    r.as_object_mut().unwrap().extend(more.as_object().unwrap().clone());
    r
}
fn fails(plan: &Value) -> Vec<&str> {
    let list = plan["checks"].as_array().unwrap_or_else(|| panic!("no plan: {plan}"));
    list.iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap()).collect()
}
fn untouched(f: &Fake) {
    assert!(f.disk("disk").lock().unwrap().writes.is_empty(), "the disk has a write");
}
fn partition(number: u32, start: u64) -> Value {
    json!({"what": "partition", "method": "zeros", "passes": 1, "verify": "full", "number": number, "start": start})
}

/// A damaged or strange table can have a partition over the table itself. Its erase would take the entries of all other partitions.
#[test]
fn a_partition_over_the_table_is_refused() {
    let sectors = 16 * 2048;
    // over the list of the main GPT, and over the copy
    let front = parts::gpt(sectors, 512, &[(2, 4095, "over"), (8192, 12287, "data")]);
    let back = parts::gpt(sectors, 512, &[(2048, 4095, "data"), (8192, sectors as u64 - 1, "over")]);
    for (d, n, start) in [(front, 1, 2 * 512), (back, 2, 8192 * 512)] {
        let f = fake(d);
        assert_eq!(fails(&f.plan(request(&f, "erase", partition(n, start)))), ["table"]);
        assert_eq!(fails(&f.plan(request(&f, "format_fat32", json!({"number": n, "start": start, "label": "X"})))), ["table"]);
        untouched(&f);
    }
    // the first logical partition covers the sector that names the second one
    let mut d = parts::mbr(16 * 2048, 512);
    p32(&mut d, 200 * 512 + 446 + 12, 100);
    let f = fake(d);
    assert_eq!(partitions(&f.data("disk"), 512).len(), 3);
    assert_eq!(fails(&f.plan(request(&f, "erase", partition(5, 202 * 512)))), ["table"]);
    untouched(&f);
}

/// The same table on the target of a clone: the content of the partition would go over the list of the partitions.
#[test]
fn a_clone_into_a_partition_over_the_table_is_refused() {
    let f = fake(parts::gpt(16 * 2048, 512, &[(2, 8193, "over"), (12288, 14335, "data")]));
    f.add("source", gpt_disk(8, 512, &[(1, 4, b"data")]), 512);
    let clone = json!({"op": "clone_part", "source": f.request_disk("source"), "targets": [f.request_disk("disk")], "parts": [{"from": 1, "start": 1024, "length": 4 * MIB}]});
    assert_eq!(fails(&f.plan(clone)), ["table"]);
    untouched(&f);
}

/// The members of a RAID have its data at the end of the disk, behind all partitions.
#[test]
fn the_gaps_of_a_raid_member_are_refused() {
    let gaps = json!({"what": "gaps", "method": "zeros", "passes": 1, "verify": "full"});
    let plain = parts::mbr(16 * 2048, 512);
    let end = plain.len();
    let mut linux = plain.clone();
    let at = ((end / 512 - 16) & !7) * 512;
    put(&mut linux, at, &0xa92b_4efcu32.to_le_bytes());
    put(&mut linux, at + 4, &1u32.to_le_bytes());
    let mut intel = plain.clone();
    put(&mut intel, end - 1024, b"Intel Raid ISM Cfg Sig. 1.1.00");
    for d in [linux, intel] {
        let f = fake(d);
        assert_eq!(fails(&f.plan(request(&f, "erase", gaps.clone()))), ["pool"]);
        untouched(&f);
    }
    let f = fake(plain);
    assert!(fails(&f.plan(request(&f, "erase", gaps))).is_empty());
}

/// Between the plan and the open, the system can start to use the disk, or a second disk with the same identity can come.
#[test]
fn a_disk_that_the_system_uses_at_the_open() {
    let t = Tmp::new();
    let p = t.write("a.img", &gpt_disk(6, 512, &[(1, 4, b"data")]));
    for twin in [true, false] {
        let f = fake(dirt(8 * MIB));
        let facts = f.disk("disk").lock().unwrap().facts.clone();
        *f.late.lock().unwrap() = Some(Facts { twin, system: !twin, ..facts });
        let e = f.apply(request(&f, "media_raw", json!({"file": p})));
        assert!(e["event"] == "error" && e["code"] == "identity", "{e}");
        untouched(&f);
    }
}

/// The start of a Raspberry Pi on a disk of 40 MiB, and the place of its FAT32 volume.
fn pi() -> (Vec<u8>, usize) {
    let t = Tmp::new();
    let list = [("config.txt", &b"arm_64bit=1\n"[..]), ("cmdline.txt", b"console=tty1 root=/dev/mmcblk0p2"), ("kernel8.img", b"kernel"), ("bootcode.bin", b"x"), ("efi/boot/bootaa64.efi", b"MZ")];
    let p = t.write("pi.iso", &iso("PI", &list));
    let f = fake(dirt(40 * MIB));
    let done = f.apply(request(&f, "media_files", json!({"file": p, "label": "bootfs"})));
    assert_eq!(done["event"], "done", "{done}");
    let d = f.data("disk");
    let at = partitions(&d, 512)[0].0 as usize;
    (d, at)
}
fn n16(d: &[u8], at: usize) -> usize {
    usize::from(u16::from_le_bytes([d[at], d[at + 1]]))
}
fn n32(d: &[u8], at: usize) -> usize {
    u32::from_le_bytes(d[at..at + 4].try_into().unwrap()) as usize
}
/// The last event of the operation, which must come soon.
fn soon(image: Vec<u8>, size: u64) -> Value {
    let (tell, answer) = std::sync::mpsc::channel();
    std::thread::spawn(move || {
        let t = Tmp::new();
        let p = t.write("pi.img", &image);
        let f = fake(dirt(size));
        let _ = tell.send(f.apply(request(&f, "media_pi", json!({"file": p, "ssh": true, "user": "anna", "password": "topsecret1"}))));
    });
    answer.recv_timeout(Duration::from_secs(30)).expect("the operation has no end")
}

/// The root folder of the image is full, and its chain of clusters is a circle.
#[test]
fn a_root_folder_without_an_end() {
    let (mut d, at) = pi();
    let (reserved, fat) = (n16(&d, at + 14), n32(&d, at + 36));
    let cluster = usize::from(d[at + 13]) * 512;
    for i in 0..2 {
        p32(&mut d, at + (reserved + i * fat) * 512 + 8, 2);
    }
    let root = at + (reserved + 2 * fat) * 512;
    for e in d[root..root + cluster].chunks_mut(32).filter(|e| e[0] == 0) {
        e[..11].copy_from_slice(b"FULL       ");
        e[11] = 8;
    }
    let e = soon(d, 48 * MIB);
    assert!(e["event"] == "error" && e["code"] == "damaged", "{e}");
}

/// The image tells more clusters than its FAT has entries, and all entries are in use.
#[test]
fn more_clusters_than_the_fat_has() {
    let (mut d, at) = pi();
    let (reserved, fat, each) = (n16(&d, at + 14), n32(&d, at + 36), usize::from(d[at + 13]));
    let entries = fat * 128;
    p32(&mut d, at + 32, (reserved + 2 * fat + (entries + 6) * each) as u32);
    for i in 0..2 {
        let from = at + (reserved + i * fat) * 512;
        d[from..from + fat * 512].chunks_mut(4).filter(|e| **e == [0; 4]).for_each(|e| e.copy_from_slice(&[0xFF, 0xFF, 0xFF, 0x0F]));
    }
    let size = (at + (reserved + 2 * fat + (entries + 8) * each) * 512).next_multiple_of(MIB as usize) + MIB as usize;
    d.resize(size, 0);
    let e = soon(d, size as u64);
    assert!(e["event"] == "error" && e["code"] == "no_space", "{e}");
}

/// A disk with zeros behind its start. It counts the bytes of all reads.
struct Long {
    head: Vec<u8>,
    size: u64,
    read: AtomicU64,
}
impl Dev for Long {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        512
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        self.read.fetch_add(buf.len() as u64, Ordering::Relaxed);
        for (i, b) in buf.iter_mut().enumerate() {
            *b = self.head.get(offset as usize + i).copied().unwrap_or(0);
        }
        Ok(())
    }
}

/// A start file tells a certificate of 200 MiB. The program must not read it.
#[test]
fn a_certificate_that_is_too_large() {
    // FAT32 with clusters of 4 KiB: the root, "efi", "boot", and the start file in all other clusters
    let (clusters, reserved) = (70_000usize, 32usize);
    let fat = ((clusters + 2) * 4).div_ceil(512);
    let data = reserved + 2 * fat;
    let mut b = vec![0u8; (data + 4 * 8) * 512];
    put(&mut b, 0, &[0xEB, 0x58, 0x90]);
    put(&mut b, 3, b"MSDOS5.0");
    common::p16(&mut b, 11, 512);
    b[13] = 8;
    common::p16(&mut b, 14, reserved as u16);
    b[16] = 2;
    b[21] = 0xF8;
    p32(&mut b, 32, (data + clusters * 8) as u32);
    p32(&mut b, 36, fat as u32);
    p32(&mut b, 44, 2);
    put(&mut b, 82, b"FAT32   ");
    put(&mut b, 510, &[0x55, 0xAA]);
    for c in 0..clusters as u32 + 2 {
        p32(&mut b, reserved * 512 + c as usize * 4, if c < 5 { 0x0FFF_FFFF } else { c + 1 });
    }
    let size = 250u32 << 20;
    for (c, name, kind, next, len) in [(2, b"EFI        ", 0x10, 3u16, 0), (3, b"BOOT       ", 0x10, 4, 0), (4, b"BOOTX64 EFI", 0x20, 5, size)] {
        let at = data * 512 + (c - 2) * 4096;
        put(&mut b, at, name);
        b[at + 11] = kind;
        common::p16(&mut b, at + 26, next);
        p32(&mut b, at + 28, len);
    }
    let mut program = media_common::efi(Some(media_common::MS));
    p32(&mut program, 128 + 24 + 112 + 32, 4096);
    p32(&mut program, 128 + 24 + 112 + 36, 200 << 20);
    b.truncate(data * 512 + 3 * 4096);
    b.extend(program);
    let dev = Arc::new(Long { head: b, size: (data + clusters * 8) as u64 * 512, read: AtomicU64::new(0) });
    let disk: Arc<dyn Dev> = dev.clone();
    let boot = media::look(&disk);
    assert!(boot.uefi && !boot.secure, "{boot:?}");
    assert!(dev.read.load(Ordering::Relaxed) < 32 * MIB, "{} bytes", dev.read.load(Ordering::Relaxed));
}

/// The list of a ZIP archive tells a size near the largest number. The disk must stay as it is.
#[test]
fn a_packed_image_with_an_impossible_size() {
    let t = Tmp::new();
    for size in [u64::MAX, u64::MAX - 511] {
        let mut d = zip(&[("a.img", &gpt_disk(6, 512, &[(1, 4, b"data")]), true)]);
        let end = d.len() - 22;
        let list = n32(&d, end + 16);
        p32(&mut d, list + 24, u32::MAX);
        common::p16(&mut d, list + 30, 12);
        p32(&mut d, end + 12, (end - list + 12) as u32);
        d.splice(end..end, [&[1u8, 0, 8, 0][..], &size.to_le_bytes()].concat());
        let p = t.write("a.zip", &d);
        let f = fake(dirt(8 * MIB));
        let e = f.apply(request(&f, "media_raw", json!({"file": p})));
        assert!(e["event"] == "error" && e["code"] == "damaged", "{e}");
        untouched(&f);
    }
}

/// A very long row of zeros behind a packed image. Each group of 4 was one read, without a stop.
#[test]
fn a_packed_image_with_zeros_behind_it() {
    let t = Tmp::new();
    let mut d = xz(&gpt_disk(6, 512, &[(1, 4, b"data")]));
    let f = fake(dirt(8 * MIB));
    d.resize(d.len() + 4096, 0);
    let plan = f.plan(request(&f, "media_raw", json!({"file": t.write("short.xz", &d)})));
    assert_eq!(plan["can_apply"], true, "{plan}");
    d.resize(d.len() + (16 << 20), 0);
    let e = f.plan(request(&f, "media_raw", json!({"file": t.write("long.xz", &d)})));
    assert_eq!(e["code"], "damaged", "{e}");
}

/// The image ends before its copy of the GPT, and its last partition goes to the last sector of the disk. The copy has no place there.
#[test]
fn no_copy_of_the_gpt_over_a_partition() {
    let sectors = 8 * 2048u64;
    let mut image = parts::gpt(sectors as usize + 100, 512, &[(2048, sectors - 1, "data")]);
    image.truncate(sectors as usize * 512);
    let content = common::content(3, 7 << 20);
    image[1 << 20..].copy_from_slice(&content);
    let t = Tmp::new();
    let p = t.write("a.img", &image);
    let f = fake(dirt(8 * MIB));
    let done = f.apply(request(&f, "media_raw", json!({"file": p})));
    assert_eq!(done["event"], "done", "{done}");
    assert!(f.data("disk")[1 << 20..] == content[..], "the end of the partition has other data than the image");
}

/// An engine that can wipe only inside of its own folder.
fn fenced(name: &str, hooks: Hooks) -> Env {
    let mut e = Env::new(name);
    let fence = Some(e.dir.clone());
    e.again(Hooks { fence, ..hooks });
    e
}
fn wipe(e: &Env, args: Value) -> (Value, Value) {
    let plan = e.call("wipe_plan", args.clone()).done;
    let mut r = args;
    r["plan"] = plan["plan"].clone();
    (plan, e.call("wipe_files", r).done)
}

/// A program gives the file one more name while the job waits. The user did not agree to the loss of that file.
#[test]
fn a_new_name_after_the_plan() {
    let names = Arc::new(Mutex::new(None));
    let (n, count) = (names.clone(), AtomicU32::new(0));
    // the second scan is the one of the run, and it has the facts of the file already
    let hook = Arc::new(move |_: &Path, _: &mut sys::Volume| {
        if count.fetch_add(1, Ordering::Relaxed) == 1 {
            let (from, to): (std::path::PathBuf, std::path::PathBuf) = n.lock().unwrap().clone().unwrap();
            fs::hard_link(from, to).unwrap();
        }
    });
    let e = fenced("review-name", Hooks { volume: Some(hook), ..Default::default() });
    let one = e.write("one", b"the same data");
    *names.lock().unwrap() = Some((one, e.path("other")));
    let (_, done) = wipe(&e, json!({"paths": [e.text("one")]}));
    assert_eq!((done["result"].as_str(), done["files"].as_u64()), (Some("not_complete"), Some(0)), "{done}");
    assert_eq!(e.read("other"), b"the same data");
    assert_eq!(e.read("one"), b"the same data");
}

/// On Linux another folder of the same file system can be mounted in a folder (`mount --bind`). Its files are not in the choice.
#[test]
fn a_mount_in_a_folder_is_refused() {
    let mut e = fenced("review-mount", Hooks::default());
    e.write("f/a", b"go");
    e.write("f/in/b", b"stay");
    e.write("f/one", b"stay");
    let (fence, mounts) = (Some(e.dir.clone()), vec![e.path("f/in"), e.path("f/one")]);
    e.again(Hooks { fence, mounts, ..Default::default() });
    for list in [vec![e.text("f")], vec![e.text("f/in")], vec![e.text("f/one")]] {
        let (plan, done) = wipe(&e, json!({"paths": list}));
        assert!(plan["can_run"] == false && plan["refused"].as_u64() > Some(0) && done.is_null(), "{plan} {done}");
    }
    assert!(e.read("f/a") == b"go" && e.read("f/in/b") == b"stay" && e.read("f/one") == b"stay");
}

/// A quota or the reserve of ext4 keeps free space from this program. The result must not say that all of it is overwritten.
#[test]
fn free_space_that_nobody_can_fill() {
    for (kept, word) in [(300 * MIB, "not_complete"), (MIB, "complete")] {
        let e = Env::with("review-kept", Hooks { room: Some(((1 << 30) + 2 * MIB, true)), kept, ..Default::default() });
        let a = e.call("wipe_free", json!({"root": e.dir.to_str().unwrap()}));
        if a.error.as_deref() == Some("remote") {
            return; // a file system in memory
        }
        let done = a.done;
        assert_eq!(done["result"], word, "{done}");
        assert_eq!(done["failed"]["code"].as_str(), (kept > MIB).then_some("kept"), "{done}");
    }
}

/// Two subvolumes of btrfs have different device numbers and the same free space. So do two datasets of a ZFS pool.
#[test]
fn volumes_that_share_their_space() {
    let info = "22 1 0:30 /@ / rw shared:1 - btrfs /dev/sda2 rw,subvol=/@\n\
                23 22 0:31 /@data /data\\040x rw - btrfs /dev/sda2 rw,subvol=/@data\n\
                24 22 8:17 / /mnt/usb rw - ext4 /dev/sdb1 rw\n\
                25 22 0:44 / /tank rw - zfs tank/home rw\n\
                26 22 0:45 / /tank/a rw - zfs tank rw\n";
    let of = |p: &str| sys::store_of(info, p);
    assert!(of("/").is_some() && of("/") == of("/data x") && of("/data x/deep") == of("/home/me"));
    assert!(of("/tank") == of("/tank/a/b") && of("/tank") != of("/") && of("/tankard") == of("/"));
    assert_eq!(of("/mnt/usb/f"), None);
}
