//! `rescue_menu` (write/rescue_menu.rs): the disk is in memory, the variables too, and two temporary folders stand in the place of
//! a partition with the name CQRESCUE. No test touches a real partition or variable.
#![cfg(feature = "devtools")]
mod common;
mod write_common;

use std::any::Any;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

use conqueror_disk::dev::Dev;
use conqueror_disk::job::{Fail, Out};
use conqueror_disk::table;
use conqueror_disk::uefi::{self, Fake as Vars, HardDrive, LoadOption};
use conqueror_disk::write::dev::{Facts, Mount, Sys, WriteDev};
use conqueror_disk::write::pc_start::{Host, Mounted, Place, Volume, WinHost};
use conqueror_disk::write::rescue_menu::RescueHost;
use conqueror_disk::write::{self, Control};
use serde_json::{json, Value};
use write_common::{gpt_disk, Fake, Sink};

const MIB: u64 = 1 << 20;

struct Pc {
    disks: Fake,
    vars: Vars,
    dir: PathBuf,
    free: u64,
    fs: String,
    label: String,
    /// A second disk with the same partition table: a clone. Its partition is the folder "twin".
    twin: bool,
}

impl Sys for Pc {
    fn facts(&self, path: &str) -> Result<Facts, Fail> {
        self.disks.facts(path)
    }
    fn open(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
        self.disks.open(path, sector)
    }
    fn open_write(&self, _: &str, _: u32) -> Result<Box<dyn WriteDev>, Fail> {
        panic!("this operation writes no sector");
    }
    fn open_volume(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
        self.disks.open_volume(path, sector)
    }
    fn same(&self, a: &str, b: &str) -> bool {
        a == b
    }
    fn lock_source(&self, p: &str, m: &Mount) -> Result<Box<dyn Any + Send + Sync>, Fail> {
        self.disks.lock_source(p, m)
    }
    fn random(&self, b: &mut [u8]) -> Result<(), Fail> {
        self.disks.random(b)
    }
    fn pc_start(&self) -> Option<&dyn Host> {
        Some(self)
    }
}

impl Host for Pc {
    fn vars(&self) -> Result<Box<dyn uefi::Vars>, Fail> {
        Ok(Box::new(self.vars.clone()))
    }
    fn partitions(&self, _: &[u8; 16]) -> Result<Vec<Place>, Fail> {
        Ok(vec![Place { number: 1, start: 2048, sectors: 2048, esp: true }])
    }
    fn windows(&self) -> Option<&dyn WinHost> {
        Some(self)
    }
}

impl WinHost for Pc {
    fn machine(&self) -> u16 {
        0x8664
    }
    fn volume(&self, disk: &str, start: u64) -> Result<Option<Volume>, Fail> {
        let root = format!("{}{}", self.dir.join(if disk == "d0" { "part" } else { "twin" }).display(), std::path::MAIN_SEPARATOR);
        Ok((start == 3 * MIB).then(|| Volume { root, fs: self.fs.clone(), free: self.free, letter: None }))
    }
    fn mount(&self, _: &Volume) -> Result<Box<dyn Mounted>, Fail> {
        panic!("no letter is needed")
    }
    fn bcdboot(&self) -> PathBuf {
        PathBuf::new()
    }
    fn bcdedit(&self) -> PathBuf {
        PathBuf::new()
    }
    fn rescue(&self) -> Option<&dyn RescueHost> {
        Some(self)
    }
}

impl RescueHost for Pc {
    fn disks(&self) -> Vec<String> {
        if self.twin { vec!["d1".into(), "d0".into()] } else { vec!["d0".into()] }
    }
    fn label(&self, _: &Volume) -> String {
        self.label.clone()
    }
}

impl Drop for Pc {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.dir);
    }
}

fn put(path: &Path, data: &[u8]) {
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    std::fs::write(path, data).unwrap();
}

fn entry(name: &str, guid: [u8; 16], file: &str) -> Vec<u8> {
    let drive = HardDrive { number: 1, start: 2048, size: 2048, signature: guid, format: 2, signature_type: 2 };
    LoadOption { attributes: 1, description: name.into(), path: uefi::file_path(&drive, file), optional: Vec::new() }.build()
}

fn order(list: &[u16]) -> Vec<u8> {
    list.iter().flat_map(|n| n.to_le_bytes()).collect()
}

fn pc(name: &str) -> Pc {
    let dir = std::env::temp_dir().join(format!("cq-rescue-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("part").join("System Volume Information")).unwrap();
    for f in ["BOOTX64.EFI", "grubx64.efi", "mmx64.efi"] {
        put(&dir.join("stick").join("EFI").join("BOOT").join(f), f.as_bytes());
    }
    for f in ["vmlinuz", "initrd.img", "filesystem.squashfs"] {
        put(&dir.join("stick").join("live").join(f), f.as_bytes());
    }
    let disks = Fake::default();
    for d in ["d0", "d1"] {
        disks.add(d, gpt_disk(8, 512, &[(1, 1, b""), (3, 2, b"")]), 512);
    }
    let guids: Vec<[u8; 16]> = {
        let dev = disks.open("d0", 512).unwrap();
        table::read(&*dev).gpt().unwrap().entries.iter().filter(|e| e.type_guid != [0; 16]).map(|e| e.guid).collect()
    };
    let vars = Vars::default();
    vars.put("Boot0000", entry("Windows Boot Manager", guids[0], "\\EFI\\Microsoft\\Boot\\bootmgfw.efi"));
    vars.put("BootOrder", order(&[0]));
    vars.put("BootCurrent", order(&[0]));
    Pc { disks, vars, dir, free: 2000 * MIB, fs: "FAT32".into(), label: "CQRESCUE".into(), twin: false }
}

impl Pc {
    fn run(&self, request: &Value) -> Value {
        let sink = Sink::default();
        let out: Out = Arc::new(Mutex::new(Box::new(sink.clone())));
        write::run(self, &request.to_string(), &Arc::new(Control::default()), &out);
        let text = String::from_utf8(sink.0.lock().unwrap().clone()).unwrap();
        serde_json::from_str(text.lines().last().unwrap()).unwrap()
    }
    fn plan(&self, mut r: Value) -> Value {
        r["v"] = json!(1);
        r["do"] = json!("plan");
        self.run(&r)
    }
    fn apply_of(&self, mut r: Value, plan: &Value) -> Value {
        r["v"] = json!(1);
        r["do"] = json!("apply");
        r["plan"] = plan["plan"].clone();
        self.run(&r)
    }
    fn add(&self, once: bool) -> Value {
        json!({"op": "rescue_menu", "action": "add", "source": self.dir.join("stick"), "once": once, "undo": self.dir.join("undo.json")})
    }
    fn remove(&self) -> Value {
        json!({"op": "rescue_menu", "action": "remove", "undo": self.dir.join("undo2.json")})
    }
    fn var(&self, name: &str) -> Option<Vec<u8>> {
        self.vars.0.lock().unwrap().vars.get(name).map(|v| v.data.clone())
    }
    fn at(&self, path: &str) -> PathBuf {
        path.split('/').fold(self.dir.clone(), |p, part| p.join(part))
    }
    fn untouched(&self) {
        assert!(!self.at("part/live").exists() && !self.at("part/EFI").exists() && !self.at("part/ConquerorRescue.txt").exists(), "the partition");
        assert_eq!(self.var("BootOrder"), Some(order(&[0])));
        assert!(self.var("Boot0001").is_none() && self.var("BootNext").is_none());
    }
}

fn failed(plan: &Value) -> Vec<String> {
    assert_eq!(plan["event"], "plan", "{plan}");
    plan["checks"].as_array().unwrap().iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap().to_string()).collect()
}

#[test]
fn adds_and_removes_and_windows_stays_first() {
    let pc = pc("ok");
    let plan = pc.plan(pc.add(true));
    assert_eq!(failed(&plan), Vec::<String>::new(), "{plan}");
    pc.untouched();
    let done = pc.apply_of(pc.add(true), &plan);
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(done["once"], true);
    assert_eq!(pc.var("BootOrder"), Some(order(&[0, 1])));
    assert_eq!(pc.var("BootNext"), Some(order(&[1])));
    let e = LoadOption::parse(&pc.var("Boot0001").unwrap()).unwrap();
    assert_eq!(e.file().as_deref(), Some("\\EFI\\BOOT\\BOOTX64.EFI"));
    assert_eq!(std::fs::read(pc.at("part/EFI/BOOT/grubx64.efi")).unwrap(), b"grubx64.efi");
    assert_eq!(std::fs::read(pc.at("part/live/initrd.img")).unwrap(), b"initrd.img");
    let cfg = std::fs::read_to_string(pc.at("part/boot/grub/grub.cfg")).unwrap();
    let part = e.partition().unwrap();
    assert!(cfg.contains(&format!("cqr.part={part}")) && cfg.contains(&format!("conqueror-rescue-{part}")), "{cfg}");
    assert!(pc.at(&format!("part/live/conqueror-rescue-{part}")).is_file());
    // for packaging/rescue/test-pc.sh: a start of this file in a virtual machine
    if let Ok(out) = std::env::var("CQR_CFG_OUT") {
        std::fs::write(out, &cfg).unwrap();
    }
    assert!(pc.at("undo.json").is_file());
    // a second add is refused
    assert!(failed(&pc.plan(pc.add(false))).contains(&"present".to_string()));

    // a file of the user on the partition stays
    put(&pc.at("part/mine.txt"), b"x");
    let plan = pc.plan(pc.remove());
    assert_eq!(failed(&plan), Vec::<String>::new(), "{plan}");
    let done = pc.apply_of(pc.remove(), &plan);
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(pc.var("BootOrder"), Some(order(&[0])));
    assert!(pc.var("Boot0001").is_none() && pc.var("BootNext").is_none());
    assert!(!pc.at("part/live").exists() && !pc.at("part/EFI").exists() && !pc.at("part/boot").exists() && !pc.at("part/ConquerorRescue.txt").exists());
    assert!(pc.at("part/mine.txt").exists());
    assert_eq!(done["left"], true);
}

#[test]
fn each_refusal_changes_nothing() {
    let case = |name: &str, change: &dyn Fn(&mut Pc), want: &str| {
        let mut p = pc(name);
        change(&mut p);
        let plan = p.plan(p.add(false));
        if plan["event"] == "plan" {
            assert!(failed(&plan).contains(&want.to_string()), "{name}: {plan}");
            let done = p.apply_of(p.add(false), &plan);
            assert_eq!(done["event"], "error", "{name}: {done}");
        } else {
            assert_eq!(plan["event"], "error", "{name}: {plan}");
            assert!(plan.to_string().contains(want), "{name}: {plan}");
        }
        assert!(!p.at("part/live/vmlinuz").exists(), "{name}");
        assert!(p.var("Boot0001").is_none(), "{name}");
    };
    case("label", &|p| p.label = "DATA".into(), "partition");
    case("ntfs", &|p| p.fs = "NTFS".into(), "partition");
    case("not-empty", &|p| put(&p.at("part/photo.jpg"), b"x"), "partition");
    case("space", &|p| p.free = MIB, "space");
    case("no-kernel", &|p| std::fs::remove_file(p.at("stick/live/vmlinuz")).unwrap(), "source");
    case("bios", &|p| p.vars.0.lock().unwrap().bios = true, "BIOS");
    // a rescue stick has the same name: a removal never deletes from it
    let p = pc("stick-stays");
    put(&p.at("part/live/vmlinuz"), b"of a stick");
    assert!(failed(&p.plan(p.remove())).contains(&"present".to_string()));
    assert_eq!(std::fs::read(p.at("part/live/vmlinuz")).unwrap(), b"of a stick");
}

#[test]
fn each_failed_step_leaves_no_new_file() {
    // a file of the stick can't be copied: a folder stands in its place
    let p = pc("copy");
    let plan = p.plan(p.add(false));
    p.vars.0.lock().unwrap().fail_after = Some(0);
    assert_eq!(p.apply_of(p.add(false), &plan)["event"], "error");
    p.untouched();
    // the firmware takes the entry and not the order
    let p = pc("order");
    let plan = p.plan(p.add(false));
    p.vars.0.lock().unwrap().fail_after = Some(1);
    assert_eq!(p.apply_of(p.add(false), &plan)["event"], "error");
    assert_eq!(p.var("BootOrder"), Some(order(&[0])));
    assert!(!p.at("part/live").exists() && !p.at("part/ConquerorRescue.txt").exists());
    // the stick changes after the plan
    let p = pc("changed");
    let plan = p.plan(p.add(false));
    put(&p.at("stick/live/vmlinuz"), b"another kernel");
    let done = p.apply_of(p.add(false), &plan);
    assert_eq!(done["event"], "error", "{done}");
    p.untouched();
}

#[test]
fn the_request_is_strict() {
    let p = pc("request");
    for r in [
        json!({"op": "rescue_menu", "action": "add", "undo": p.at("u")}),
        json!({"op": "rescue_menu", "action": "remove", "source": p.at("stick"), "undo": p.at("u")}),
        json!({"op": "rescue_menu", "action": "add", "source": "stick", "undo": p.at("u")}),
        json!({"op": "rescue_menu", "action": "format", "undo": p.at("u")}),
        json!({"op": "rescue_menu", "action": "remove"}),
    ] {
        assert_eq!(p.plan(r.clone())["event"], "error", "{r}");
    }
}

/// A clone of the disk has the same files and the same partition GUID. Conqueror can't know which one the start entry means.
#[test]
fn a_removal_never_takes_the_files_of_a_clone() {
    let mut pc = pc("clone");
    let plan = pc.plan(pc.add(false));
    assert_eq!(pc.apply_of(pc.add(false), &plan)["event"], "done");
    for f in ["ConquerorRescue.txt", "live/vmlinuz", "EFI/BOOT/BOOTX64.EFI"] {
        put(&pc.at(&format!("twin/{f}")), b"of the clone");
    }
    pc.twin = true;
    let plan = pc.plan(pc.remove());
    assert_eq!(failed(&plan), ["twin"], "{plan}");
    assert_eq!(pc.apply_of(pc.remove(), &plan)["event"], "error");
    assert!(pc.at("twin/live/vmlinuz").is_file() && pc.at("part/live/vmlinuz").is_file());
    assert_eq!(pc.var("BootOrder"), Some(order(&[0, 1])));
}
