//! A stick with several systems: the partitions, the menu, the changes in the start entries, and each refusal.
use std::collections::BTreeMap;
use std::sync::Arc;

use conqueror_disk::dev::{Dev, MemDev};
use conqueror_disk::fs::{self, FileSystem};
use conqueror_disk::media::grub;
use conqueror_disk::table::{self, Style};
use serde_json::{json, Value};
use sha2::Digest;

mod common;
mod media_common;
mod write_common;
use media_common::*;
use write_common::{dirt, files, has_table, partitions, Fake, MIB};

type Files = BTreeMap<String, Vec<u8>>;

fn system(sizes: &[u64]) -> Fake {
    let f = Fake::default();
    for (i, s) in sizes.iter().enumerate() {
        f.add(&format!("t{i}"), dirt(*s * MIB), 512);
    }
    f
}
fn request(f: &Fake, items: Value) -> Value {
    let names: Vec<String> = f.disks.lock().unwrap().keys().cloned().collect();
    json!({"v": 1, "do": "plan", "op": "media_multi", "items": items, "targets": names.iter().map(|n| f.request_disk(n)).collect::<Vec<_>>()})
}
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
fn refused(f: &Fake, items: Value, id: &str) {
    let plan = f.run(&request(f, items)).pop().unwrap();
    assert!(plan["event"] == "plan" && plan["can_apply"] == false && check(&plan, id)["status"] == "fail", "{id}: {plan}");
    assert!(f.disks.lock().unwrap().values().all(|d| d.lock().unwrap().writes.is_empty()));
}
fn md5(d: &[u8]) -> String {
    md5::Md5::digest(d).iter().map(|b| format!("{b:02x}")).collect()
}
fn text(f: &Files, path: &str) -> String {
    String::from_utf8(f.get(path).unwrap_or_else(|| panic!("{path} {:?}", f.keys())).clone()).unwrap()
}

/// A live disc with a shim and GRUB. `more`: files that take the place of the usual ones.
fn live(label: &str, info: &str, cfg: &str, start: Option<(Vec<u8>, Vec<u8>)>, more: &[(&str, &[u8])]) -> Vec<u8> {
    let (first, second) = start.map_or((efi(None), None), |s| (s.0, Some(s.1)));
    let sums = format!("{}  ./boot/grub/grub.cfg\n{}  ./same\n", md5(cfg.as_bytes()), md5(b"same"));
    let mut list: Vec<(&str, &[u8])> = vec![(".disk/info", info.as_bytes()), ("boot/grub/grub.cfg", cfg.as_bytes()), ("EFI/boot/bootx64.efi", &first), ("same", b"same"), ("md5sum.txt", sums.as_bytes())];
    if let Some(g) = &second {
        list.push(("EFI/boot/grubx64.efi", g));
    }
    list.extend(more);
    iso(label, &list)
}
const TRY: &str = "menuentry \"Try\" {\n\tlinux\t/casper/vmlinuz  --- quiet splash\n\tinitrd\t/casper/initrd\n}\n";
const LIVE: &str = "menuentry \"Live\" {\n linux /live/vmlinuz boot=live components quiet\n}\nmenuentry \"Install\" {\n linux /install/vmlinuz quiet\n}\n";

fn ubuntu(generation: u32, number: Option<&str>) -> Vec<u8> {
    let n = number.unwrap_or_default().as_bytes();
    let mut more: Vec<(&str, &[u8])> = vec![("casper/vmlinuz", b"kernel"), ("casper/minimal.squashfs", b"files")];
    if number.is_some() {
        more.push((".disk/casper-uuid-generic", n));
    }
    live("Ubuntu 24.04 LTS amd64", "Ubuntu 24.04 LTS \"Noble Numbat\" - Release amd64 (20240424)", TRY, Some((shim(generation, MS), grub("/boot/grub", "", &MODULES, generation))), &more)
}
fn debian(version: &str) -> Vec<u8> {
    let cfg = "normal (memdisk)/grub.cfg\n";
    live(&format!("d-live {version}"), &format!("Official Debian GNU/Linux Live {version} gnome"), LIVE, Some((shim(4, MS), grub("/EFI/debian", cfg, &MODULES, 4))), &[("live/vmlinuz", b"kernel"), ("live/filesystem.squashfs", &common::content(4, 1_000_000))])
}
fn fedora(line: &str) -> Vec<u8> {
    let cfg = format!("search --no-floppy --set=root -l 'Fedora-WS-Live-41'\nlinux /images/vmlinuz {line} quiet\n");
    live("Fedora-WS-Live-41", "Fedora", &cfg, None, &[])
}
fn windows(label: &str) -> Vec<u8> {
    let wim = windows_wim(6);
    iso(label, &[("sources/install.wim", &wim), ("sources/boot.wim", b"boot"), ("bootmgr", b"x"), ("efi/boot/bootx64.efi", &efi(Some("Microsoft Windows Production PCA 2011")))])
}
/// The files of a disc, by its own reader.
fn disc_files(d: &[u8]) -> Files {
    let dev: Arc<dyn Dev> = Arc::new(MemDev(d.to_vec(), 512));
    let disc = conqueror_disk::image::iso::read(&*dev, &mut || Ok(())).unwrap();
    let read = |e: &fs::Entry| {
        let mut b = vec![0; e.size as usize];
        conqueror_disk::media::wim::View { dev: dev.clone(), file: e.clone() }.read_at(0, &mut b).unwrap();
        b
    };
    disc.entries.iter().filter(|e| !e.folder).map(|e| (e.path.clone(), read(e))).collect()
}
/// The serial number of a FAT32 volume as GRUB writes it, and its name.
fn volume(d: &[u8], (at, len): (u64, u64)) -> (String, String) {
    let s = &d[at as usize + 67..at as usize + 71];
    let v = fs::fat::Fat::open(common::Patched::new(d[at as usize..(at + len) as usize].to_vec())).unwrap();
    assert!(v.clean());
    (format!("{:02X}{:02X}-{:02X}{:02X}", s[3], s[2], s[1], s[0]), v.label())
}

#[test]
fn the_reader_of_grub() {
    let g = grub("/EFI/debian", "normal (memdisk)/grub.cfg\n", &MODULES, 7);
    let c = grub::read(&g, 0x8664).unwrap();
    assert!(c.prefix == "/EFI/debian" && c.config.starts_with("normal") && c.modules == MODULES && c.fits(), "{c:?}");
    assert_eq!((grub::generation(&g, 0x8664, "grub"), grub::generation(&g, 0x8664, "shim"), grub::generation(&shim(4, MS), 0x8664, "shim")), (7, 0, 4));
    assert!(grub::is_shim(&shim(4, MS), 0x8664, "grubx64.efi") && !grub::is_shim(&g, 0x8664, "grubx64.efi") && !grub::is_shim(&shim(4, MS), 0xAA64, "grubaa64.efi"));
    // each cut and each changed byte of the head: no panic
    for n in (0..g.len()).step_by(37) {
        let _ = (grub::read(&g[..n], 0x8664), grub::generation(&g[..n], 0x8664, "grub"), grub::has_signature(&g[..n]));
    }
    for i in 0..1700 {
        for v in [0xFF, 0x80, 0] {
            let mut b = g.clone();
            b[i] = v;
            let _ = (grub::read(&b, 0x8664), grub::generation(&b, 0x8664, "grub"), grub::has_signature(&b));
        }
    }
}

#[test]
fn several_systems_with_a_menu() {
    let t = Tmp::new();
    let images = [debian("12.5.0"), windows("CCCOMA_X64"), ubuntu(5, None)];
    let paths: Vec<String> = images.iter().enumerate().map(|(i, d)| t.write(&format!("{i}.iso"), d)).collect();
    // two sticks of other sizes get the same files
    let f = system(&[400, 520]);
    let items = json!([{"file": paths[0], "persist": 70 * MIB}, {"file": paths[1]}, {"file": paths[2], "persist": 64 * MIB}]);
    let mut r = request(&f, items);
    r["split"] = json!(400_000);
    let (plan, last) = done(&f, r);
    assert!(plan["method"] == "files" && plan["loses_data"] == true && plan["start"]["uefi"] == true && plan["start"]["bios"] == false && plan["start"]["secure"] == true, "{plan}");
    assert!(check(&plan, "menu")["status"] == "ok" && check(&plan, "bios")["status"] == "warn", "{plan}");
    assert!(check(&plan, "menu")["detail"].as_str().unwrap().contains("comes from Ubuntu"), "{plan}");
    for i in 0..2 {
        let d = f.data(&format!("t{i}"));
        assert!(last["targets"][i]["checked"] == true && last["targets"][i]["start"]["uefi"] == true, "{last}");
        let dev = MemDev(d.clone(), 512);
        let tab = table::read(&dev);
        assert!(tab.style == Style::Gpt && tab.differences(&dev).is_empty());
        let parts = partitions(&d, 512);
        assert_eq!(parts.len(), 6);
        assert!(parts.windows(2).all(|w| w[0].0 + w[0].1 <= w[1].0) && parts.iter().all(|p| p.0 % MIB == 0) && parts[5].0 + parts[5].1 <= d.len() as u64 - MIB);
        let kinds: Vec<String> = tab.main.as_ref().unwrap().entries.iter().map(|e| table::guid_text(&e.type_guid)).collect();
        assert!(kinds[0].to_ascii_lowercase().starts_with("c12a7328") && kinds[1..4].iter().all(|k| k.to_ascii_lowercase().starts_with("ebd0a0a2")), "{kinds:?}");

        // the menu
        let menu = files(&d, parts[0].0, parts[0].1);
        let names: Vec<(String, String)> = parts[..4].iter().map(|p| volume(&d, *p)).collect();
        assert!(names[0].1 == "START MENU" && names[2].1 == "CCCOMA_X64", "{names:?}");
        assert!((0..4).all(|a| (0..a).all(|b| names[a] != names[b] && names[a].0 != names[b].0)), "{names:?}");
        assert!(menu["/EFI/BOOT/BOOTX64.EFI"] == shim(5, MS) && menu["/EFI/BOOT/grubx64.efi"] == grub("/boot/grub", "", &MODULES, 5));
        assert_eq!(menu.keys().map(String::as_str).collect::<Vec<_>>(), ["/EFI/BOOT/BOOTX64.EFI", "/EFI/BOOT/grub.cfg", "/EFI/BOOT/grubx64.efi", "/boot/grub/grub.cfg"]);
        let cfg = text(&menu, "/boot/grub/grub.cfg");
        for (n, name) in [(1, "Debian"), (2, "Windows"), (3, "Ubuntu")] {
            let at = cfg.find(&format!("--fs-uuid --set=root {}", names[n].0)).unwrap_or_else(|| panic!("{cfg}"));
            assert!(cfg[..at].rfind("menuentry").is_some_and(|m| cfg[m..at].contains(name)), "{cfg}");
        }
        // the path is the one on the disc
        assert!(cfg.contains("chainloader /EFI/boot/bootx64.efi") && cfg.contains("chainloader /efi/boot/bootx64.efi"), "{cfg}");

        // Debian keeps changes
        let (have, mut want) = (files(&d, parts[1].0, parts[1].1), disc_files(&images[0]));
        let new = LIVE.replace("/live/vmlinuz boot", "/live/vmlinuz persistence boot");
        want.insert("/boot/grub/grub.cfg".into(), new.clone().into_bytes());
        let sums = text(&want, "/md5sum.txt").replace(&md5(LIVE.as_bytes()), &md5(new.as_bytes()));
        want.insert("/md5sum.txt".into(), sums.into_bytes());
        assert!(have == want, "{:?} {:?}\n{}", have.keys(), want.keys(), text(&have, "/boot/grub/grub.cfg"));
        // Windows, with its image in parts
        let have = files(&d, parts[2].0, parts[2].1);
        assert!(have.contains_key("/sources/install.swm") && have.contains_key("/sources/install2.swm") && !have.contains_key("/sources/install.wim"));
        // Ubuntu
        let have = files(&d, parts[3].0, parts[3].1);
        assert!(text(&have, "/boot/grub/grub.cfg").contains("/casper/vmlinuz persistent  ---"));
        // the space for changes, in the order of the list
        for (n, label, conf) in [(4, "persistence", true), (5, "writable", false)] {
            let e = fs::ext4::Ext::open(common::Patched::new(d[parts[n].0 as usize..(parts[n].0 + parts[n].1) as usize].to_vec())).unwrap();
            assert_eq!(e.label(), label);
            let inside = files(&d, parts[n].0, parts[n].1);
            assert!(if conf { inside["/persistence.conf"] == b"/ union\n" } else { inside.is_empty() });
        }
    }
    // the files are the same on both sticks, so one plan is good for both
    let (a, b) = (f.data("t0"), f.data("t1"));
    let p = partitions(&a, 512);
    assert!(files(&a, p[0].0, p[0].1) == files(&b, p[0].0, p[0].1));
}

#[test]
fn without_a_shim_there_is_no_menu() {
    let t = Tmp::new();
    let no = |start: (Vec<u8>, Vec<u8>)| live("NOSHIM", "Linux", "linux /x\n", Some(start), &[]);
    let few: Vec<&str> = MODULES.iter().copied().filter(|m| *m != "chain").collect();
    let good = grub("/boot/grub", "", &MODULES, 4);
    let cases = [
        no((efi(Some(MS)), good.clone())),
        no((shim(4, "Some other name"), good)),
        no((shim(4, MS), grub("/boot/grub", "", &few, 4))),
        no((shim(4, MS), grub("(hd0,gpt1)/grub", "", &MODULES, 4))),
        no((shim(4, MS), grub("/boot/grub", "search --file /x --set=root\n", &MODULES, 4))),
        no((shim(4, MS), efi(Some("X")))),
    ];
    for (i, image) in cases.iter().enumerate() {
        let f = system(&[150]);
        let items = json!([{"file": t.write(&format!("a{i}.iso"), image)}, {"file": t.write(&format!("b{i}.iso"), &windows("W"))}]);
        let (plan, _) = done(&f, request(&f, items));
        assert_eq!(check(&plan, "menu")["status"], "warn", "{i} {plan}");
        let d = f.data("t0");
        let parts = partitions(&d, 512);
        assert!(parts.len() == 2 && files(&d, parts[0].0, parts[0].1) == disc_files(image), "{i}");
        assert_eq!(check_or(&plan, "secure"), if i == 1 { "warn" } else { "" }, "{i} {plan}");
    }
}
fn check_or<'a>(plan: &'a Value, id: &str) -> &'a str {
    plan["checks"].as_array().unwrap().iter().find(|c| c["id"] == id).and_then(|c| c["status"].as_str()).unwrap_or("")
}

#[test]
fn a_system_that_looks_for_its_name() {
    let t = Tmp::new();
    let f = system(&[200]);
    let items = |line: &str, n: u32| json!([{"file": t.write(&format!("{n}.iso"), &fedora(line))}, {"file": t.write("u.iso", &ubuntu(4, None))}]);
    done(&f, request(&f, items("root=live:CDLABEL=Fedora-WS-Live-41 rd.live.image", 1)));
    let d = f.data("t0");
    let p = partitions(&d, 512);
    let (id, label) = volume(&d, p[1]);
    let cfg = text(&files(&d, p[1].0, p[1].1), "/boot/grub/grub.cfg");
    assert_eq!(cfg, format!("search --no-floppy --set=root --fs-uuid {id}\nlinux /images/vmlinuz root=live:/dev/disk/by-uuid/{id} rd.live.image quiet\n"));
    assert_eq!(label, "FEDORA-WS-L");
    // a form that nobody knows
    let f = system(&[200]);
    refused(&f, items("foo=LABEL=Fedora-WS-Live-41", 2), "label");
    // a name that FAT32 can have stays, and the second disc with this name gets its number
    let one = |n: &str, name: &str| t.write(n, &live("RESCUE", name, &format!("search --set=root --label RESCUE\nlinux /{n}\n"), None, &[]));
    let (a, b) = (one("a.iso", "A"), one("b.iso", "B"));
    done(&f, request(&f, json!([{"file": a}, {"file": b}])));
    let d = f.data("t0");
    let p = partitions(&d, 512);
    assert_eq!((volume(&d, p[0]).1, volume(&d, p[1]).1), ("RESCUE".into(), "RESCUE2".into()));
    assert!(text(&files(&d, p[0].0, p[0].1), "/boot/grub/grub.cfg").contains("--label RESCUE\n"));
    assert!(text(&files(&d, p[1].0, p[1].1), "/boot/grub/grub.cfg").contains(&format!("--fs-uuid {}\n", volume(&d, p[1]).0)));
}

#[test]
fn two_live_systems_of_one_kind() {
    let t = Tmp::new();
    let (a, b) = (t.write("a.iso", &debian("12.5.0")), t.write("b.iso", &debian("13.0.0")));
    let f = system(&[400]);
    done(&f, request(&f, json!([{"file": a, "persist": 64 * MIB}, {"file": b, "persist": 64 * MIB}])));
    let d = f.data("t0");
    let p = partitions(&d, 512);
    let cfg = |n: usize| text(&files(&d, p[n].0, p[n].1), "/boot/grub/grub.cfg");
    assert!(cfg(1).contains(&format!("/live/vmlinuz persistence live-media=/dev/disk/by-uuid/{} boot=live", volume(&d, p[1]).0)), "{}", cfg(1));
    assert!(cfg(2).contains(&format!("/live/vmlinuz persistence persistence-label=persist-2 live-media=/dev/disk/by-uuid/{} boot=live", volume(&d, p[2]).0)), "{}", cfg(2));
    assert!(cfg(2).contains(" linux /install/vmlinuz quiet\n"));
    let label = |n: usize| fs::ext4::Ext::open(common::Patched::new(d[p[n].0 as usize..(p[n].0 + p[n].1) as usize].to_vec())).unwrap().label();
    assert_eq!((label(3), label(4)), ("persistence".into(), "persist-2".into()));
    // two of the Ubuntu family: a number on the disc is enough, else the word; only one keeps changes
    let (a, b) = (t.write("u1.iso", &ubuntu(4, Some("1-2-3"))), t.write("u2.iso", &ubuntu(4, None)));
    let f = system(&[400]);
    done(&f, request(&f, json!([{"file": a}, {"file": b}])));
    let d = f.data("t0");
    let p = partitions(&d, 512);
    let cfg = |n: usize| text(&files(&d, p[n].0, p[n].1), "/boot/grub/grub.cfg");
    assert!(cfg(1) == TRY && cfg(2).contains("vmlinuz live-media=/dev/disk/by-uuid/"));
    let f = system(&[400]);
    refused(&f, json!([{"file": a, "persist": 64 * MIB}, {"file": b, "persist": 64 * MIB}]), "persist_twice");
}

#[test]
fn what_can_t_go_together() {
    let t = Tmp::new();
    let f = system(&[150]);
    let (win, win2, deb) = (t.write("w.iso", &windows("A")), t.write("w2.iso", &windows("B")), t.write("d.iso", &debian("12.5.0")));
    refused(&f, json!([{"file": win}, {"file": win2}]), "two_windows");
    refused(&f, json!([{"file": win}, {"file": win}]), "twice");
    refused(&f, json!([{"file": win, "persist": 64 * MIB}]), "persist");
    refused(&f, json!([{"file": deb, "persist": 32 * MIB}]), "size");
    refused(&f, json!([{"file": deb, "persist": 200 * MIB}]), "size");
    refused(&f, json!([{"file": t.write("n.iso", &iso("X", &[("a", b"b")]))}]), "no_uefi");
    refused(&f, json!([{"file": t.write("x.img", &common::content(1, 3_000_000))}]), "not_disc");
    refused(&f, json!([{"file": t.write("d.iso.gz", &gz(&debian("12.5.0")))}]), "packed");
    // the entries have a signature, or no line for the word
    let signed = live("S", "Official Debian GNU/Linux Live 12 gnome", LIVE, None, &[("boot/grub/grub.cfg.sig", b"x"), ("live/vmlinuz", b"k"), ("live/filesystem.squashfs", b"x")]);
    refused(&f, json!([{"file": t.write("s.iso", &signed), "persist": 64 * MIB}]), "persist");
    let odd = live("S", "Official Debian GNU/Linux Live 12 gnome", "linux \"/live/vmlinuz\" boot=live\n", None, &[("live/vmlinuz", b"k"), ("live/filesystem.squashfs", b"x")]);
    let odd = t.write("o.iso", &odd);
    refused(&f, json!([{"file": odd, "persist": 64 * MIB}]), "persist");
    refused(&f, json!([{"file": deb}, {"file": odd}]), "same_kind");
    // a file on the target
    *f.holds.lock().unwrap() = vec![(0, MIB)];
    refused(&f, json!([{"file": deb}]), "image_here");
    f.holds.lock().unwrap().clear();
    f.disk("t0").lock().unwrap().facts.system = true;
    refused(&f, json!([{"file": deb}]), "system_disk");
}

#[test]
fn wrong_requests() {
    let t = Tmp::new();
    let p = t.write("a.iso", &debian("1"));
    let f = system(&[100]);
    let mut cases = vec![request(&f, json!([])), request(&f, json!(vec![json!({"file": p}); 9])), request(&f, json!([{"file": "a.iso"}])), request(&f, json!([{"file": p, "x": 1}])), request(&f, json!([{"file": p, "persist": -1}])), request(&f, json!([{"file": p, "sha256": "12"}])), request(&f, json!({"file": p}))];
    for (k, v) in [("file", json!(p)), ("sha256", json!("00")), ("label", json!("X")), ("scheme", json!("mbr"))] {
        let mut r = request(&f, json!([{"file": p}]));
        r[k] = v;
        cases.push(r);
    }
    for r in cases {
        let e = f.run(&r).pop().unwrap();
        assert!(e["event"] == "error" && e["code"] == "protocol", "{r} {e}");
    }
}

#[test]
fn a_file_that_changes_and_a_wrong_sum() {
    let t = Tmp::new();
    let (a, b) = (t.write("a.iso", &debian("12.5.0")), t.write("b.iso", &windows("W")));
    let f = system(&[150]);
    let sum = |p: &str| sha2::Sha256::digest(std::fs::read(p).unwrap()).iter().map(|b| format!("{b:02x}")).collect::<String>();
    // the hash of the second file is wrong: the stick has no partition table
    let (_, events) = go(&f, request(&f, json!([{"file": a, "sha256": sum(&a)}, {"file": b, "sha256": sum(&a)}])));
    let e = events.last().unwrap();
    assert!(e["event"] == "error" && !has_table(&f.data("t0"), 512), "{e}");
    done(&f, request(&f, json!([{"file": a, "sha256": sum(&a)}, {"file": b, "sha256": sum(&b)}])));
    // the second file is another one after the plan
    let f = system(&[150]);
    let mut r = request(&f, json!([{"file": a}, {"file": b}]));
    let plan = f.run(&r).pop().unwrap();
    std::fs::write(&b, windows("OTHER ONE")).unwrap();
    r["do"] = json!("apply");
    r["plan"] = plan["plan"].clone();
    let e = f.run(&r).pop().unwrap();
    assert!(e["event"] == "error" && f.disk("t0").lock().unwrap().writes.is_empty(), "{e}");
}

#[test]
fn a_stop_or_a_loss_of_power_leaves_no_table() {
    let t = Tmp::new();
    let items = json!([{"file": t.write("a.iso", &debian("12.5.0")), "persist": 64 * MIB}, {"file": t.write("b.iso", &windows("W"))}]);
    let f = system(&[190]);
    done(&f, request(&f, items.clone()));
    let calls = f.faults.lock().unwrap().calls;
    let good = f.data("t0");
    let mut tables = 0;
    for at in (1..=calls).filter(|c| *c + 10 > calls || c % (calls / 8).max(1) == 1) {
        for die in [false, true] {
            let mut f = system(&[190]);
            {
                let mut x = f.faults.lock().unwrap();
                x.seed = at as u64;
                if die { x.die_at = Some(at) } else { x.stop_at = Some(at) }
            }
            let (_, events) = go(&f, request(&f, items.clone()));
            let last = events.last().unwrap();
            let d = f.data("t0");
            if has_table(&d, 512) {
                tables += 1;
                let own = partitions(&d, 512);
                assert_eq!(own, partitions(&good, 512), "{at}");
                for p in &own[..3] {
                    assert!(files(&d, p.0, p.1).keys().eq(files(&good, p.0, p.1).keys()), "{at}");
                }
            } else {
                assert_ne!(last["event"], "done", "{at}");
            }
            f.again();
        }
    }
    assert!(tables > 0);
}

#[test]
fn one_bad_disk_does_not_stop_the_other_one() {
    let t = Tmp::new();
    let items = json!([{"file": t.write("a.iso", &debian("12.5.0"))}, {"file": t.write("b.iso", &windows("W"))}]);
    // a wrong byte in a file of the menu, of a system and in a boot sector
    let good = system(&[140]);
    done(&good, request(&good, items.clone()));
    let d = good.data("t0");
    let place = |what: &[u8]| d.windows(what.len()).position(|w| w == what).unwrap() as u64;
    let start = partitions(&d, 512)[2].0;
    for (fault, code) in [(None, "io"), (Some(place(b"# The start menu")), "verify"), (Some(place(&common::content(4, 1_000_000)[..64]) + 5000), "verify"), (Some(start + 77), "verify")] {
        let f = system(&[140, 150]);
        {
            let d = f.disk("t0");
            let mut d = d.lock().unwrap();
            match fault {
                None => d.fail_from = Some(1),
                Some(at) => d.lies = vec![at],
            }
        }
        let (_, events) = go(&f, request(&f, items.clone()));
        let last = events.last().unwrap();
        assert!(last["event"] == "done" && last["checked"] == false && last["targets"][0]["failed"]["code"] == code && last["targets"][1]["checked"] == true, "{fault:?} {last}");
        assert!(!has_table(&f.data("t0"), 512) && has_table(&f.data("t1"), 512));
    }
}
