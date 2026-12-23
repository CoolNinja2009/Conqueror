//! Start media on disks in memory: each operation, its refusals, and the state of a disk after a stop, a loss of power, a write fault or
//! a disk that lies.
use std::collections::BTreeMap;
use std::sync::Arc;

use conqueror_disk::dev::{Dev, MemDev};
use conqueror_disk::fs::{self, FileSystem};
use conqueror_disk::table::{self, Style};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};

mod common;
mod media_common;
mod write_common;
use media_common::*;
use write_common::{dirt, files, has_table, partitions, Fake, MIB};

fn disk(mib: u64) -> Vec<u8> {
    dirt(mib * MIB)
}
/// A system with one empty target for each size in MiB.
fn system(sizes: &[u64]) -> Fake {
    let f = Fake::default();
    for (i, s) in sizes.iter().enumerate() {
        f.add(&format!("t{i}"), disk(*s), 512);
    }
    f
}
fn request(f: &Fake, op: &str, file: &str, more: Value) -> Value {
    let names: Vec<String> = f.disks.lock().unwrap().keys().cloned().collect();
    let targets: Vec<Value> = names.iter().map(|n| f.request_disk(n)).collect();
    let mut r = json!({"v": 1, "do": "plan", "op": op, "file": file, "targets": targets});
    r.as_object_mut().unwrap().extend(more.as_object().unwrap().clone());
    r
}
/// The plan, and all events of the run.
fn go(f: &Fake, mut r: Value) -> (Value, Vec<Value>) {
    let plan = f.run(&r).pop().unwrap();
    if plan["can_apply"] != true {
        return (plan, Vec::new());
    }
    r["do"] = json!("apply");
    r["plan"] = plan["plan"].clone();
    let events = f.run(&r);
    (plan, events)
}
fn done(f: &Fake, r: Value) -> (Value, Value) {
    let (plan, mut events) = go(f, r);
    let last = events.pop().unwrap_or_else(|| panic!("{plan}"));
    assert_eq!(last["event"], "done", "{plan} {last}");
    (plan, last)
}
fn check<'a>(plan: &'a Value, id: &str) -> &'a Value {
    plan["checks"].as_array().unwrap_or_else(|| panic!("{plan}")).iter().find(|c| c["id"] == id).unwrap_or_else(|| panic!("no check {id}: {plan}"))
}
fn refused(plan: &Value, id: &str) {
    assert!(plan["event"] == "plan" && plan["can_apply"] == false && check(plan, id)["status"] == "fail", "{plan}");
}
fn hex(d: &[u8]) -> String {
    d.iter().map(|b| format!("{b:02x}")).collect()
}

const GRUB: &[u8] = b"set timeout=30\nmenuentry \"Try\" {\n\tlinux\t/casper/vmlinuz  --- quiet splash\n\tinitrd\t/casper/initrd\n}\n# quiet splash\n";

fn windows(big: usize) -> Vec<u8> {
    let wim = windows_wim(big);
    let mut d = iso("CCCOMA_X64", &[
        ("sources/install.wim", &wim),
        ("sources/boot.wim", &common::content(9, 2_500_000)),
        ("sources/\u{e4}\u{f6} a name that is longer than eight.txt", b"hello"),
        ("sources/empty.cab", b""),
        ("bootmgr", &common::content(10, 5000)),
        ("autounattend.xml", b"<old/>"),
        ("efi/boot/bootx64.efi", &efi(Some("Microsoft Windows Production PCA 2011"))),
    ]);
    torito(&mut d);
    d
}

/// A disc with start code and an MBR partition over all of it, as isohybrid makes it.
fn hybrid(mut d: Vec<u8>, gpt: bool) -> Vec<u8> {
    d.resize(d.len().next_multiple_of(MIB as usize) + MIB as usize, 0);
    let sectors = d.len() / 512;
    let own = d.clone();
    if gpt {
        let g = common::parts::gpt(sectors, 512, &[(64, sectors as u64 - 200, "ISO9660")]);
        d[..64 * 512].copy_from_slice(&g[..64 * 512]);
        let end = d.len() - 33 * 512;
        d[end..].copy_from_slice(&g[end..]);
    } else {
        common::parts::mbr_entry(&mut d, 446, 0x80, 0x00, 0, sectors as u32);
        d[450] = 0x17;
        d[510..512].copy_from_slice(&[0x55, 0xAA]);
    }
    d[..3].copy_from_slice(b"\xEB\x3C\x90");
    d[64..76].copy_from_slice(b"isolinux.bin");
    assert!(own[32768..] [..100] == d[32768..][..100]);
    d
}
fn ubuntu() -> Vec<u8> {
    let sum = |d: &[u8]| {
        use md5::Digest;
        hex(&md5::Md5::digest(d))
    };
    let list = format!("{}  ./boot/grub/grub.cfg\n{}  ./casper/vmlinuz\n", sum(GRUB), sum(b"kernel"));
    let d = iso("Ubuntu 24.04 LTS amd64", &[
        (".disk/info", b"Ubuntu 24.04 LTS \"Noble Numbat\" - Release amd64 (20240424)"),
        ("casper/vmlinuz", b"kernel"),
        ("casper/minimal.squashfs", &common::content(4, 3_000_000)),
        ("EFI/boot/bootx64.efi", &efi(Some(MS))),
        ("boot/grub/grub.cfg", GRUB),
        ("md5sum.txt", list.as_bytes()),
    ]);
    hybrid(d, true)
}
fn debian() -> Vec<u8> {
    hybrid(iso("d-live 12.5.0", &[(".disk/info", b"Official Debian GNU/Linux Live 12.5.0 gnome"), ("live/filesystem.squashfs", &common::content(4, 1_000_000)), ("isolinux/live.cfg", b"label live\n\tkernel /live/vmlinuz\n\tappend boot=live components quiet splash\n"), ("EFI/boot/bootx64.efi", &efi(Some(MS)))]), false)
}

#[test]
fn an_image_as_it_is() {
    let t = Tmp::new();
    // a GPT image with one FAT partition, smaller than the stick
    let fat = common::fat::build(16).data;
    let size = (fat.len() as u64).div_ceil(MIB) + 3;
    let image = write_common::gpt_disk(size, 512, &[(1, size - 3, &fat)]);
    let files_: Vec<(&str, Vec<u8>)> = vec![("a.img", image.clone()), ("a.img.gz", gz(&image)), ("a.img.xz", xz(&image)), ("a.img.zst", zst(&image)), ("a.zip", zip(&[("a.img", &image, true)]))];
    for (name, data) in files_ {
        let f = system(&[size, size + 7]);
        let p = t.write(name, &data);
        let sum = hex(&Sha256::digest(&data));
        let (plan, last) = done(&f, request(&f, "media_raw", &p, json!({"sha256": sum.to_uppercase()})));
        assert!(plan["method"] == "raw" && plan["loses_data"] == true && plan["size"] == image.len(), "{plan}");
        assert_eq!(last["targets"].as_array().unwrap().iter().filter(|t| t["checked"] == true && t["reread"] == true).count(), 2, "{last}");
        assert!(f.data("t0") == image, "{name}");
        let big = f.data("t1");
        let end = (size * MIB) as usize - 33 * 512;
        // only the two GPT sectors at the start and the copy at the end are different
        assert!(big[2 * 512..end] == image[2 * 512..end], "{name}");
        let d = MemDev(big.clone(), 512);
        let tab = table::read(&d);
        assert!(tab.main.as_ref().is_some_and(|g| g.ok()) && tab.differences(&d).is_empty(), "{:?}", tab.differences(&d));
        assert_eq!(partitions(&big, 512), partitions(&image, 512));
        assert_eq!(tab.mbr.unwrap().entries[0].sectors as usize, big.len() / 512 - 1);
        assert_eq!(files(&big, MIB, (size - 3) * MIB), files(&image, MIB, (size - 3) * MIB));
        assert!(big[big.len() - 40 * 512 - MIB as usize / 2..big.len() - 33 * 512].iter().all(|b| *b == 0));
    }
}

#[test]
fn an_image_that_is_not_a_whole_number_of_sectors() {
    let t = Tmp::new();
    for len in [700usize, MIB as usize - 1, MIB as usize + 1, 3 * MIB as usize + 5] {
        let image = common::content(8, len);
        let f = system(&[5]);
        done(&f, request(&f, "media_raw", &t.write("x.img", &image), json!({})));
        let d = f.data("t0");
        assert!(d[..len] == image && d[len..len.next_multiple_of(512)].iter().all(|b| *b == 0), "{len}");
    }
}

#[test]
fn what_can_t_go_to_a_stick() {
    let t = Tmp::new();
    let f = system(&[40]);
    let win = t.write("w.iso", &windows(1));
    refused(&f.run(&request(&f, "media_raw", &win, json!({}))).pop().unwrap(), "not_hybrid");
    refused(&f.run(&request(&f, "media_linux", &win, json!({"persist": 0, "kind": "casper"}))).pop().unwrap(), "not_hybrid");
    let small = t.write("s.img", &common::content(1, 41 * MIB as usize));
    refused(&f.run(&request(&f, "media_raw", &small, json!({}))).pop().unwrap(), "size");
    for (op, more) in [("media_windows", json!({})), ("media_files", json!({}))] {
        refused(&f.run(&request(&f, op, &small, more)).pop().unwrap(), "not_disc");
    }
    let ubuntu = t.write("u.iso", &ubuntu());
    refused(&f.run(&request(&f, "media_windows", &ubuntu, json!({}))).pop().unwrap(), "not_windows");
    refused(&f.run(&request(&f, "media_linux", &ubuntu, json!({"persist": 0, "kind": "debian"}))).pop().unwrap(), "persist");
    refused(&f.run(&request(&f, "media_pi", &ubuntu, json!({"host": "x"}))).pop().unwrap(), "not_pi");
    refused(&f.run(&request(&f, "media_files", &t.write("n.iso", &iso("X", &[("a", b"b")])), json!({}))).pop().unwrap(), "no_uefi");
    refused(&f.run(&request(&f, "media_files", &t.write("u.iso.gz", &gz(&std::fs::read(&ubuntu).unwrap())), json!({}))).pop().unwrap(), "packed");
    // two files that are one file for FAT32
    let twin = if cfg!(windows) { None } else { Some(iso("X", &[("a", b"b"), ("A", b"c"), ("efi/boot/bootx64.efi", b"MZ")])) };
    if let Some(d) = twin {
        refused(&f.run(&request(&f, "media_files", &t.write("twin.iso", &d), json!({}))).pop().unwrap(), "names");
    }
    // the start files name the disc
    let fedora = |l: &str| iso(l, &[("boot/grub/grub.cfg", format!("linux /images/vmlinuz root=live:CDLABEL={} quiet", l.replace(' ', "\\x20")).as_bytes()), ("efi/boot/bootx64.efi", b"MZ")]);
    let long = t.write("f.iso", &fedora("Fedora WS Live"));
    refused(&f.run(&request(&f, "media_files", &long, json!({}))).pop().unwrap(), "label");
    let short = t.write("g.iso", &fedora("FEDORA"));
    refused(&f.run(&request(&f, "media_files", &short, json!({}))).pop().unwrap(), "label");
    done(&f, request(&f, "media_files", &short, json!({"label": "fedora"})));

    // the disks
    let img = t.write("ok.img", &common::content(1, 3_000_000));
    let f = Fake::default();
    f.add("t0", disk(40), 4096);
    refused(&f.run(&request(&f, "media_raw", &img, json!({}))).pop().unwrap(), "sector");
    for (id, change) in [("system_disk", 0), ("read_only", 1), ("unique", 2), ("mounted", 3), ("image_here", 4)] {
        let f = system(&[40]);
        {
            let d = f.disk("t0");
            let facts = &mut d.lock().unwrap().facts;
            match change {
                0 => facts.system = true,
                1 => facts.read_only = true,
                2 => facts.twin = true,
                3 => facts.mounted = vec![conqueror_disk::write::dev::Mount { start: MIB, length: MIB, name: "busy".into() }],
                _ => *f.holds.lock().unwrap() = vec![(0, MIB)],
            }
        }
        let mut r = request(&f, "media_raw", &img, json!({}));
        refused(&f.run(&r).pop().unwrap(), id);
        r["do"] = json!("apply");
        r["plan"] = f.run(&request(&f, "media_raw", &img, json!({}))).pop().unwrap()["plan"].clone();
        let e = f.run(&r).pop().unwrap();
        assert!(e["event"] == "error" && e["check"] == id && f.disk("t0").lock().unwrap().writes.is_empty(), "{e}");
    }
    let f = system(&[40]);
    let mut r = request(&f, "media_raw", &img, json!({}));
    let one = r["targets"][0].clone();
    r["targets"].as_array_mut().unwrap().push(one);
    refused(&f.run(&r).pop().unwrap(), "twice");
}

#[test]
fn a_disc_with_a_file_system_of_its_own() {
    let t = Tmp::new();
    // TempleOS: a disc without a root folder
    let own = |mut d: Vec<u8>| {
        d[32768 + 156..32768 + 190].fill(0);
        d
    };
    let f = system(&[60]);
    let p = t.write("t.iso", &own(iso("T", &[("a", b"b")])));
    refused(&f.run(&request(&f, "media_raw", &p, json!({}))).pop().unwrap(), "not_hybrid");
    let e = f.run(&request(&f, "media_files", &p, json!({}))).pop().unwrap();
    assert!(e["event"] == "error" && e["code"] == "damaged", "{e}");
    let ask = common::serve(&json!({"v": 1, "id": 1, "req": "read", "op": "media_info", "args": {"file": p}}).to_string()).pop().unwrap();
    assert!(ask["event"] == "done" && ask["kind"] == "other" && ask["hybrid"] == false && ask["by_files"].is_null() && ask["reasons"][0].as_str().is_some_and(|r| r.starts_with("The files")), "{ask}");
    // with a table it goes to the stick as it is
    done(&f, request(&f, "media_raw", &t.write("h.iso", &own(ubuntu())), json!({})));
}

#[test]
fn wrong_requests() {
    let t = Tmp::new();
    let p = t.write("a.img", b"x");
    let f = system(&[40]);
    let ok = |op: &str, m: Value| request(&f, op, &p, m);
    let mut none = ok("media_raw", json!({}));
    none["targets"] = json!([]);
    let mut many = ok("media_raw", json!({}));
    many["targets"] = json!(vec![f.request_disk("t0"); 9]);
    let cases = vec![
        none,
        many,
        ok("media_raw", json!({"label": "X"})),
        ok("media_raw", json!({"sha256": "12"})),
        ok("media_raw", json!({"file": "a.img"})),
        ok("media_raw", json!({"split": 100})),
        ok("media_raw", json!({"do": "write"})),
        ok("media_raw", json!({"v": 2})),
        ok("media_windows", json!({"label": "TWELVE CHARS"})),
        ok("media_windows", json!({"scheme": "apm"})),
        ok("media_windows", json!({"unattend": "hello"})),
        ok("media_linux", json!({"kind": "casper"})),
        ok("media_linux", json!({"kind": "x", "persist": 0})),
        ok("media_linux", json!({"kind": "casper", "persist": 0, "label": "x"})),
        ok("media_pi", json!({"user": "pi"})),
        ok("media_pi", json!({"ssh": "yes"})),
    ];
    for r in cases {
        let e = f.run(&r).pop().unwrap();
        assert!(e["event"] == "error" && e["code"] == "protocol", "{r} {e}");
    }
    let e = f.run(&request(&f, "media_raw", &t.path("no.img"), json!({}))).pop().unwrap();
    assert_eq!(e["event"], "error");
    assert!(f.disk("t0").lock().unwrap().writes.is_empty());
}

/// The files of a disc, by its own reader.
fn disc_files(d: &[u8]) -> BTreeMap<String, Vec<u8>> {
    let dev: Arc<dyn Dev> = Arc::new(MemDev(d.to_vec(), 512));
    let disc = conqueror_disk::image::iso::read(&*dev, &mut || Ok(())).unwrap();
    disc.entries
        .iter()
        .filter(|e| !e.folder)
        .map(|e| {
            let v = conqueror_disk::media::wim::View { dev: dev.clone(), file: e.clone() };
            let mut b = vec![0; e.size as usize];
            v.read_at(0, &mut b).unwrap();
            (e.path.clone(), b)
        })
        .collect()
}

#[test]
fn a_windows_stick() {
    let t = Tmp::new();
    let image = windows(12);
    let p = t.write("w.iso", &image);
    let want = disc_files(&image);
    for (scheme, split, answer) in [("gpt", None, None), ("mbr", Some(500_000), Some("<?xml version=\"1.0\"?><unattend><Password>topsecret</Password></unattend>")), ("gpt", Some(400_000), None)] {
        // three sizes, so each disk has its own places
        let f = system(&[60, 45, 300]);
        let mut more = json!({"label": "win 11", "scheme": scheme});
        if let Some(s) = split {
            more["split"] = json!(s);
        }
        if let Some(a) = answer {
            more["unattend"] = json!(a);
        }
        let (plan, events) = go(&f, request(&f, "media_windows", &p, more));
        let last = events.last().unwrap();
        assert!(last["event"] == "done" && last["checked"] == true, "{last}");
        assert!(plan["method"] == "files" && plan["start"]["uefi"] == true && plan["start"]["bios"] == false && plan["start"]["secure"] == true, "{plan}");
        assert_eq!(check(&plan, "bios")["status"], "warn");
        assert!(!events.iter().chain([&plan]).any(|e| e.to_string().contains("topsecret")));
        for i in 0..3 {
            let d = f.data(&format!("t{i}"));
            let start = &last["targets"][i]["start"];
            assert!(start["uefi"] == true && start["secure"] == true && start["bios"] == false, "{last}");
            let dev = MemDev(d.clone(), 512);
            let tab = table::read(&dev);
            assert_eq!(tab.style, if scheme == "gpt" { Style::Gpt } else { Style::Mbr });
            assert!(tab.differences(&dev).is_empty());
            let parts = partitions(&d, 512);
            assert!(parts.len() == 1 && parts[0].0 == MIB && parts[0].0 + parts[0].1 <= d.len() as u64 - MIB, "{parts:?}");
            let mut have = files(&d, parts[0].0, parts[0].1);
            let mut want = want.clone();
            if let Some(a) = answer {
                want.insert("/autounattend.xml".into(), a.as_bytes().to_vec());
            }
            if let Some(limit) = split {
                let whole = want.remove("/sources/install.wim").unwrap();
                let names: Vec<String> = have.keys().filter(|k| k.ends_with(".swm")).cloned().collect();
                assert!(names.len() > 2 && names.contains(&"/sources/install.swm".to_string()) && names.contains(&"/sources/install2.swm".to_string()), "{names:?}");
                let total: usize = names.iter().map(|n| have.remove(n).unwrap()).map(|d| { assert!(d.len() <= limit); d.len() }).sum();
                assert!(total > whole.len());
            }
            assert!(have == want, "{:?} {:?}", have.keys(), want.keys());
            // the label and the boot sector
            let v = fs::fat::Fat::open(common::Patched::new(d[MIB as usize..(MIB + parts[0].1) as usize].to_vec())).unwrap();
            assert_eq!(v.label(), "WIN 11");
            assert!(v.clean());
        }
    }
}

#[test]
fn a_windows_image_with_a_wrong_hash_or_without_a_split() {
    let t = Tmp::new();
    let mut image = windows(6);
    // one byte in the last large resource of the image
    let content = common::content(55, 100_000 + 5 * 777);
    let at = image.windows(64).position(|w| w == &content[5000..5064]).unwrap();
    image[at] ^= 1;
    let p = t.write("w.iso", &image);
    let f = system(&[45]);
    let (_, events) = go(&f, request(&f, "media_windows", &p, json!({"split": 400_000})));
    let e = events.last().unwrap();
    assert!(e["event"] == "error" && e["code"] == "damaged", "{e}");
    assert!(!has_table(&f.data("t0"), 512));
    // ESD: solid resources
    let mut esd = windows_wim(2);
    esd[13] = 0x0E;
    let d = iso("ESD", &[("sources/install.wim", &esd), ("sources/boot.wim", b"x"), ("efi/boot/bootx64.efi", b"MZ")]);
    let p = t.write("e.iso", &d);
    let f = system(&[45]);
    refused(&f.run(&request(&f, "media_windows", &p, json!({"split": 100_000}))).pop().unwrap(), "wim_solid");
    done(&f, request(&f, "media_windows", &p, json!({})));
}

#[test]
fn a_stick_with_the_files_of_linux() {
    let t = Tmp::new();
    let image = ubuntu();
    let p = t.write("u.iso", &image);
    let f = system(&[50]);
    f.add("t4k", disk(300), 4096);
    let (plan, last) = done(&f, request(&f, "media_files", &p, json!({"label": "ubuntu"})));
    assert!(plan["start"]["uefi"] == true, "{plan}");
    assert!(last["targets"][1]["start"]["uefi"] == true, "{last}");
    let d = f.data("t0");
    let part = partitions(&d, 512)[0];
    assert!(files(&d, part.0, part.1) == disc_files(&image));
    let d = f.data("t4k");
    let part = partitions(&d, 4096)[0];
    let dev = common::Patched { base: Arc::new(d[part.0 as usize..(part.0 + part.1) as usize].to_vec()), patches: BTreeMap::new(), sector: 4096 };
    let v = fs::open(Arc::new(dev)).unwrap();
    assert_eq!(common::walk(&*v, fs::Walk::default()).iter().filter(|e| !e.folder).count(), disc_files(&image).len());
}

#[test]
fn a_live_system_with_space_for_changes() {
    let t = Tmp::new();
    for (name, image, kind, label, gpt) in [("u.iso", ubuntu(), "casper", "writable", true), ("d.iso", debian(), "debian", "persistence", false)] {
        let p = t.write(name, &image);
        for persist in [0, 70 * MIB] {
            let f = system(&[110]);
            let (plan, last) = done(&f, request(&f, "media_linux", &p, json!({"persist": persist, "kind": kind})));
            assert!(plan["persist"]["label"] == label && plan["persist"]["added"] == true && check(&plan, "persist_word")["status"] == "ok", "{plan}");
            let d = f.data("t0");
            let dev = MemDev(d.clone(), 512);
            let tab = table::read(&dev);
            assert_eq!(tab.style, if gpt { Style::Gpt } else { Style::Mbr });
            assert!(tab.differences(&dev).is_empty(), "{:?}", tab.differences(&dev));
            let parts = tab.partitions(&dev);
            let new = parts.last().unwrap();
            assert!(parts.len() == 2 && new.start % MIB == 0 && new.start >= image.len() as u64 && new.start + new.length <= d.len() as u64 - MIB, "{parts:?}");
            assert!(if persist == 0 { new.start + new.length == d.len() as u64 - MIB } else { new.length == persist }, "{parts:?}");
            let own = last["targets"][0]["parts"].as_array().unwrap().iter().find(|p| p["fs"] == "ext4").unwrap();
            assert!(own["number"] == new.n && own["start"] == new.start, "{own}");
            let ext = fs::ext4::Ext::open(common::Patched::new(d[new.start as usize..(new.start + new.length) as usize].to_vec())).unwrap();
            assert_eq!(ext.label(), label);
            let inside = files(&d, new.start, new.length);
            if kind == "debian" {
                assert_eq!(inside["/persistence.conf"], b"/ union\n");
            } else {
                assert!(inside.is_empty());
            }
            // the disc on the stick: only the start entries and their hashes are different
            let (have, want) = (disc_files(&d[..image.len()]), disc_files(&image));
            let changed: Vec<&str> = have.iter().filter(|f| want[f.0] != *f.1).map(|f| f.0.as_str()).collect();
            if kind == "casper" {
                assert_eq!(changed, ["/boot/grub/grub.cfg", "/md5sum.txt"]);
                let g = String::from_utf8(have["/boot/grub/grub.cfg"].clone()).unwrap();
                assert!(g.contains("--- persistent  \n") && g.contains("# quiet splash") && g.len() == GRUB.len(), "{g}");
                use md5::Digest;
                assert!(have["/md5sum.txt"].starts_with(hex(&md5::Md5::digest(g.as_bytes())).as_bytes()));
            } else {
                assert_eq!(changed, ["/isolinux/live.cfg"]);
                assert!(have["/isolinux/live.cfg"].ends_with(b"components persistence \n"));
            }
        }
        // not enough space
        let f = system(&[image.len() as u64 / MIB + 40]);
        refused(&f.run(&request(&f, "media_linux", &p, json!({"persist": 0, "kind": kind}))).pop().unwrap(), "size");
        let f = system(&[110]);
        refused(&f.run(&request(&f, "media_linux", &p, json!({"persist": 200 * MIB, "kind": kind}))).pop().unwrap(), "size");
    }
}

/// An image of a Raspberry Pi: one FAT32 partition with the files of its start.
fn pi_image(cmdline: &str, more: &[(&str, &[u8])]) -> Vec<u8> {
    let t = Tmp::new();
    let kernel = common::content(6, 2_000_000);
    let list = [&[("config.txt", &b"arm_64bit=1\n"[..]), ("cmdline.txt", cmdline.as_bytes()), ("kernel8.img", &kernel), ("bootcode.bin", b"x"), ("issue.txt", b"Raspberry Pi reference 2025-11-24\nGenerated using pi-gen\n"), ("efi/boot/bootaa64.efi", b"MZ")], more].concat();
    let p = t.write("pi.iso", &iso("PI", &list));
    let f = system(&[40]);
    done(&f, request(&f, "media_files", &p, json!({"label": "bootfs"})));
    f.data("t0")
}

#[test]
fn the_first_start_of_a_raspberry_pi() {
    let t = Tmp::new();
    let all = json!({"host": "raspi", "user": "anna", "password": "topsecret1", "ssid": "Home net", "psk": "wifisecret2", "country": "de", "ssh": true});
    let cases = [
        ("cloud-init", pi_image("console=tty1 root=PARTUUID=1 ds=nocloud;i=rpi", &[("user-data", b"#old"), ("network-config", b"#old"), ("meta-data", b"instance-id: x")]), vec!["/user-data", "/network-config"]),
        ("custom.toml", pi_image("console=tty1 init=/usr/lib/raspberrypi-sys-mods/firstboot", &[]), vec!["/custom.toml"]),
        ("files", pi_image("console=tty1 root=/dev/mmcblk0p2", &[]), vec!["/userconf.txt", "/ssh", "/wpa_supplicant.conf"]),
    ];
    for (way, image, names) in cases {
        for (file, data) in [("pi.img", image.clone()), ("pi.img.xz", xz(&image))] {
            let f = system(&[40, 50]);
            let p = t.write(file, &data);
            let (plan, events) = go(&f, request(&f, "media_pi", &p, all.clone()));
            let last = events.last().unwrap();
            assert!(last["event"] == "done" && plan["first_start"] == way, "{plan} {last}");
            let said = format!("{plan}{events:?}");
            assert!(!said.contains("topsecret1") && !said.contains("wifisecret2") && !said.contains("$6$"), "{said}");
            for i in 0..2 {
                let d = f.data(&format!("t{i}"));
                let part = partitions(&d, 512)[0];
                let (have, before) = (files(&d, part.0, part.1), files(&image, part.0, part.1));
                let new: Vec<&str> = have.iter().filter(|f| before.get(f.0) != Some(f.1)).map(|f| f.0.as_str()).collect();
                assert!(new.len() == names.len() && names.iter().all(|n| new.contains(n)), "{new:?}");
                assert_eq!(have.len(), before.keys().chain(have.keys()).collect::<std::collections::BTreeSet<_>>().len());
                let text = |n: &str| String::from_utf8(have[n].clone()).unwrap();
                let first = text(names[0]);
                assert!(first.contains("$6$") && first.contains("anna") && !first.contains("topsecret1"), "{first}");
                assert!(text(names.last().unwrap()).contains("wifisecret2"));
                // both FATs are the same, and no cluster is lost
                fsck(&d[part.0 as usize..(part.0 + part.1) as usize]);
                if let Ok(out) = std::env::var("CONQUEROR_FAT_OUT") {
                    std::fs::write(format!("{out}/pi-{way}.img"), &d[part.0 as usize..(part.0 + part.1) as usize]).unwrap();
                }
            }
        }
    }
    let f = system(&[50]);
    let e = f.run(&request(&f, "media_pi", &t.path("pi.img"), json!({"user": "a", "password": "topsecret\u{1}"}))).pop().unwrap();
    assert!(e["code"] == "protocol" && !e.to_string().contains("topsecret"), "{e}");
}

/// A small check of a FAT32 volume: equal FATs, each used cluster in one file, the count of free clusters.
fn fsck(d: &[u8]) {
    let n16 = |at: usize| u16::from_le_bytes([d[at], d[at + 1]]) as usize;
    let n32 = |at: usize| u32::from_le_bytes(d[at..at + 4].try_into().unwrap()) as usize;
    let (res, size) = (n16(14) * 512, n32(36) * 512);
    assert!(d[res..res + size] == d[res + size..res + 2 * size], "the FATs are different");
    let v = fs::fat::Fat::open(common::Patched::new(d.to_vec())).unwrap();
    let l = v.layout();
    let mut seen = vec![0u8; l.clusters as usize + 2];
    for e in common::walk(&v, fs::Walk::default()) {
        for x in &e.extents {
            let first = (x.offset.unwrap() - l.first) / l.cluster_size;
            (first..first + x.length.div_ceil(l.cluster_size)).for_each(|c| seen[c as usize + 2] += 1);
        }
    }
    let mut free = 0;
    for c in 2..l.clusters as usize + 2 {
        let used = n32(res + c * 4) & 0x0FFF_FFFF != 0;
        assert_eq!(usize::from(seen[c]), usize::from(used), "cluster {c}");
        free += usize::from(!used);
    }
    assert_eq!(n32(512 + 488), free, "the count of free clusters");
}

#[test]
fn the_new_file_system_has_no_errors() {
    let t = Tmp::new();
    // names that need numbers, and a folder with more than one cluster
    let many: Vec<(String, Vec<u8>)> = (0..400).map(|i| (format!("folder with files/a long file name number {i}.data"), common::content(i, i as usize * 13))).collect();
    let mut list: Vec<(&str, &[u8])> = many.iter().map(|(n, d)| (n.as_str(), d.as_slice())).collect();
    let efi = efi(None);
    list.extend([("efi/boot/bootx64.efi", &efi[..]), ("UPPER.TXT", b"a"), ("lower.txt", b"b"), ("two.dots.txt", b"c"), ("a+b=c.txt", b"d"), (".hidden", b"e"), ("deep/a/b/c/d/e/f/g.txt", b"f")]);
    let image = iso("MANY", &list);
    let p = t.write("m.iso", &image);
    let f = system(&[60]);
    let (plan, _) = done(&f, request(&f, "media_files", &p, json!({})));
    assert_eq!(check(&plan, "secure")["status"], "warn");
    let d = f.data("t0");
    let part = partitions(&d, 512)[0];
    assert!(files(&d, part.0, part.1) == disc_files(&image));
    fsck(&d[part.0 as usize..(part.0 + part.1) as usize]);
    if let Ok(out) = std::env::var("CONQUEROR_FAT_OUT") {
        std::fs::write(format!("{out}/fat.img"), &d[part.0 as usize..(part.0 + part.1) as usize]).unwrap();
        std::fs::write(format!("{out}/fat.iso"), &image).unwrap();
    }
}

#[test]
fn a_wrong_sum_writes_nothing() {
    let t = Tmp::new();
    let win = t.write("w.iso", &windows(1));
    let lin = t.write("u.iso", &ubuntu());
    let pi = t.write("p.img", &pi_image("x", &[]));
    for (op, p, more) in [("media_raw", &lin, json!({})), ("media_windows", &win, json!({})), ("media_files", &lin, json!({})), ("media_linux", &lin, json!({"persist": 0, "kind": "casper"})), ("media_pi", &pi, json!({"host": "a"}))] {
        let f = system(&[110]);
        let mut r = request(&f, op, p, more);
        r["sha256"] = json!("0".repeat(64));
        let (_, events) = go(&f, r.clone());
        let e = events.last().unwrap();
        assert!(e["event"] == "error" && e["check"] == "sha256" && f.disk("t0").lock().unwrap().writes.is_empty(), "{op} {e}");
        r["sha256"] = json!(hex(&Sha256::digest(std::fs::read(p).unwrap())));
        done(&f, r);
    }
}

#[test]
fn a_plan_is_for_one_file_and_one_choice() {
    let t = Tmp::new();
    let p = t.write("w.iso", &windows(1));
    let f = system(&[60]);
    let plan = |m: Value| f.run(&request(&f, "media_windows", &p, m)).pop().unwrap()["plan"].clone();
    let own = plan(json!({"label": "A"}));
    assert_eq!(own, plan(json!({"label": "A"})));
    assert!(own != plan(json!({"label": "B"})) && own != plan(json!({"label": "A", "scheme": "mbr"})) && own != plan(json!({"label": "A", "sha256": "1".repeat(64)})));
    let mut r = request(&f, "media_windows", &p, json!({"label": "A"}));
    r["do"] = json!("apply");
    r["plan"] = own;
    std::fs::OpenOptions::new().append(true).open(&p).and_then(|mut f| std::io::Write::write_all(&mut f, &[0; 2048])).unwrap();
    let e = f.run(&r).pop().unwrap();
    assert!(e["code"] == "changed" && f.disk("t0").lock().unwrap().writes.is_empty(), "{e}");
}

/// The operations for the tests with faults: (operation, file, members, size of the disk).
fn all_kinds(t: &Tmp) -> Vec<(&'static str, String, Value, u64)> {
    vec![
        ("media_raw", t.write("u.iso", &ubuntu()), json!({}), 8),
        ("media_windows", t.write("w.iso", &windows(3)), json!({"split": 400_000}), 42),
        ("media_linux", t.path("u.iso"), json!({"persist": 0, "kind": "casper"}), 80),
        ("media_pi", t.write("p.img", &pi_image("x", &[])), json!({"host": "h", "user": "u", "password": "p", "ssh": true}), 42),
    ]
}

#[test]
fn a_stop_or_a_loss_of_power_leaves_no_table() {
    let t = Tmp::new();
    for (op, p, more, size) in all_kinds(&t) {
        let f = system(&[size]);
        done(&f, request(&f, op, &p, more.clone()));
        let calls = f.faults.lock().unwrap().calls;
        let good = f.data("t0");
        let boot = conqueror_disk::write::tables::layout_hash(&MemDev(good.clone(), 512)).unwrap();
        let mut tables = 0;
        // each of the last calls, and some before
        let steps: Vec<usize> = (1..=calls).filter(|c| *c + 12 > calls || c % (calls / 12).max(1) == 1).collect();
        for at in steps {
            for die in [false, true] {
                let mut f = system(&[size]);
                {
                    let mut x = f.faults.lock().unwrap();
                    x.seed = at as u64;
                    if die { x.die_at = Some(at) } else { x.stop_at = Some(at) }
                }
                let (_, events) = go(&f, request(&f, op, &p, more.clone()));
                let last = events.last().unwrap();
                let d = f.data("t0");
                assert!(matches!(last["event"].as_str(), Some("done" | "stopped" | "error")), "{last}");
                if has_table(&d, 512) {
                    tables += 1;
                    // the table is there, so all of the content is there too
                    let own = partitions(&d, 512);
                    assert_eq!(own, partitions(&good, 512), "{op} {at}");
                    if op == "media_windows" {
                        assert!(files(&d, own[0].0, own[0].1).keys().eq(files(&good, own[0].0, own[0].1).keys()), "{op} {at}");
                    } else if op == "media_raw" {
                        let end = d.len() - 33 * 512;
                        assert!(d[2048..end] == good[2048..end], "{op} {at}");
                    }
                } else {
                    assert_ne!(last["event"], "done", "{op} {at}");
                }
                // a second run ends the work
                f.again();
                if at % 3 == 0 {
                    done(&f, request(&f, op, &p, more.clone()));
                    if op != "media_windows" && op != "media_linux" && op != "media_pi" {
                        assert_eq!(conqueror_disk::write::tables::layout_hash(&MemDev(f.data("t0"), 512)).unwrap(), boot);
                    }
                }
            }
        }
        assert!(tables > 0, "{op}: no run came to the table");
    }
}

#[test]
fn one_bad_disk_does_not_stop_the_other_ones() {
    let t = Tmp::new();
    for (op, p, more, size) in all_kinds(&t) {
        for fault in 0..3 {
            let f = system(&[size, size, size + 5]);
            {
                let d = f.disk("t0");
                let mut d = d.lock().unwrap();
                match fault {
                    0 => d.fail_from = Some(1),
                    // a disk that gives other bytes: in the content, and in the first MiB
                    1 => d.lies = vec![2 * MIB + 77],
                    _ => d.lies = vec![600_000],
                }
            }
            let (_, events) = go(&f, request(&f, op, &p, more.clone()));
            let last = events.last().unwrap();
            assert!(last["event"] == "done" && last["checked"] == false, "{op} {fault} {last}");
            let ok: Vec<bool> = last["targets"].as_array().unwrap().iter().map(|t| t["checked"] == true).collect();
            assert_eq!(ok, [false, true, true], "{op} {fault} {last}");
            assert_eq!(last["targets"][0]["failed"]["code"], if fault == 0 { "io" } else { "verify" }, "{op} {fault} {last}");
            assert!(has_table(&f.data("t1"), 512) && has_table(&f.data("t2"), 512));
            assert!(fault == 2 || !has_table(&f.data("t0"), 512), "{op} {fault}");
            assert!(events.iter().any(|e| e["event"] == "warning" && e["target"] == 0));
        }
    }
}

#[test]
fn another_disk_at_the_open_gets_nothing() {
    let t = Tmp::new();
    let p = t.write("u.iso", &ubuntu());
    let f = system(&[20]);
    *f.swap.lock().unwrap() = Some("t0".into());
    let (_, events) = go(&f, request(&f, "media_raw", &p, json!({})));
    let e = events.last().unwrap();
    assert!(e["code"] == "identity" && f.disk("t0").lock().unwrap().writes.is_empty(), "{e}");
}

#[test]
fn a_packed_image_that_ends_too_early() {
    let t = Tmp::new();
    let mut image = ubuntu();
    // the plan reads the first 64 MiB. The wrong byte is behind them
    image.resize(66 * MIB as usize, 0);
    image.extend(common::content(3, MIB as usize));
    let mut bad = xz(&image);
    let at = bad.len() - 500_000;
    bad[at] ^= 0x40;
    let f = system(&[80]);
    let (_, events) = go(&f, request(&f, "media_raw", &t.write("u.iso.xz", &bad), json!({})));
    let e = events.last().unwrap();
    assert!(e["event"] == "error" && e["code"] == "damaged" && !has_table(&f.data("t0"), 512), "{e}");
}

#[test]
fn the_answer_of_a_stick() {
    let t = Tmp::new();
    let ask = |d: &[u8]| {
        let i = common::TempImage::new("media-stick", d);
        common::serve(&format!(r#"{{"v":1,"id":1,"req":"read","op":"media_check","disk":{},"args":{{}}}}"#, i.disk())).pop().unwrap()
    };
    let r = ask(&ubuntu());
    assert!(r["bios"] == true && r["uefi"] == false, "{r}");
    let f = system(&[45]);
    done(&f, request(&f, "media_windows", &t.write("w.iso", &windows(1)), json!({})));
    let r = ask(&f.data("t0"));
    assert!(r["event"] == "done" && r["uefi"] == true && r["secure"] == true && r["bios"] == false && r["reasons"].as_array().is_some_and(|a| a.len() == 2), "{r}");
    let r = ask(&pi_image("x", &[]));
    assert!(r["reasons"].to_string().contains("Raspberry Pi"), "{r}");
}

#[test]
fn a_real_disc_on_a_file() {
    // CONQUEROR_ISO: a disc image of this PC. It goes to a disk in memory
    let Ok(p) = std::env::var("CONQUEROR_ISO") else { return };
    let size = std::fs::metadata(&p).unwrap().len() / MIB + 60;
    for op in ["media_raw", "media_files", "media_windows"] {
        let f = system(&[size]);
        let (plan, events) = go(&f, request(&f, op, &p, json!({})));
        println!("{op}: {plan}\n{:?}", events.last());
    }
}
