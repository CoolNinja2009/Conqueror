//! `rescue_menu` (write/rescue_menu.rs): the disk is in memory, the variables too, and two temporary folders stand in the place of
//! the EFI system partition and drive C:. A script stands in the place of icacls. No test touches a real partition or variable.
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

const ID: &str = "0a1b2c3d-1111-2222-3333-444455556666";
const MIB: u64 = 1 << 20;

struct Pc {
    disks: Fake,
    vars: Vars,
    dir: PathBuf,
    /// The free space of the two volumes, and the file system of the second.
    free: (u64, u64),
    fs: String,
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
    fn volume(&self, _: &str, start: u64) -> Result<Option<Volume>, Fail> {
        let v = |folder: &str, fs: &str, free, letter: Option<&str>| {
            let root = format!("{}{}", self.dir.join(folder).display(), std::path::MAIN_SEPARATOR);
            Some(Volume { root, fs: fs.into(), free, letter: letter.map(String::from) })
        };
        Ok(if start == MIB { v("esp", "FAT32", self.free.0, None) } else { v("c", &self.fs, self.free.1, Some("C:")) })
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
        vec!["d0".into()]
    }
    fn system_drive(&self) -> Result<(String, PathBuf), Fail> {
        Ok(("C:".into(), self.dir.join("c")))
    }
    fn icacls(&self) -> PathBuf {
        self.dir.join(if cfg!(windows) { "icacls.cmd" } else { "icacls" })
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

fn tool(dir: &Path, code: i32) {
    #[cfg(windows)]
    std::fs::write(dir.join("icacls.cmd"), format!("@echo off\r\necho %1>>\"%~dp0log\"\r\nexit /b {code}\r\n")).unwrap();
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let p = dir.join("icacls");
        std::fs::write(&p, format!("#!/bin/sh\necho \"$1\">>\"{}/log\"\nexit {code}\n", dir.display())).unwrap();
        std::fs::set_permissions(&p, std::fs::Permissions::from_mode(0o755)).unwrap();
    }
}

fn entry(name: &str, guid: [u8; 16], file: &str) -> Vec<u8> {
    let drive = HardDrive { number: 1, start: 2048, size: 2048, signature: guid, format: 2, signature_type: 2 };
    LoadOption { attributes: 1, description: name.into(), path: uefi::file_path(&drive, file), optional: Vec::new() }.build()
}

fn order(list: &[u16]) -> Vec<u8> {
    list.iter().flat_map(|n| n.to_le_bytes()).collect()
}

fn pc(name: &str, bitlocker: bool) -> Pc {
    let dir = std::env::temp_dir().join(format!("cq-rescue-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("esp").join("EFI").join("Microsoft")).unwrap();
    std::fs::create_dir_all(dir.join("c")).unwrap();
    tool(&dir, 0);
    for f in ["BOOTX64.EFI", "grubx64.efi", "mmx64.efi"] {
        put(&dir.join("stick").join("EFI").join("BOOT").join(f), f.as_bytes());
    }
    for f in ["vmlinuz", "initrd.img", "filesystem.squashfs"] {
        put(&dir.join("stick").join("live").join(f), f.as_bytes());
    }
    put(&dir.join("stick").join("live").join(format!("conqueror-rescue-{ID}")), b"");
    let disks = Fake::default();
    let mut windows = vec![0u8; 512];
    if bitlocker {
        windows[3..11].copy_from_slice(b"-FVE-FS-");
    }
    disks.add("d0", gpt_disk(8, 512, &[(1, 1, b""), (3, 2, &windows)]), 512);
    let esp_guid = {
        let dev = disks.open("d0", 512).unwrap();
        table::read(&*dev).gpt().unwrap().entries.iter().find(|e| e.type_guid != [0; 16]).unwrap().guid
    };
    let vars = Vars::default();
    vars.put("Boot0000", entry("Windows Boot Manager", esp_guid, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi"));
    vars.put("BootOrder", order(&[0]));
    vars.put("BootCurrent", order(&[0]));
    Pc { disks, vars, dir, free: (64 * MIB, 100_000 * MIB), fs: "NTFS".into() }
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
        assert!(!self.at("c/ConquerorRescue").exists(), "the folder of C:");
        assert!(!self.at("esp/EFI/ConquerorRescue").exists() && !self.at("esp/boot").exists(), "the EFI partition");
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
    let pc = pc("ok", false);
    let plan = pc.plan(pc.add(true));
    assert_eq!(failed(&plan), Vec::<String>::new(), "{plan}");
    pc.untouched();
    let done = pc.apply_of(pc.add(true), &plan);
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(done["once"], true);
    assert_eq!(pc.var("BootOrder"), Some(order(&[0, 1])));
    assert_eq!(pc.var("BootNext"), Some(order(&[1])));
    let e = LoadOption::parse(&pc.var("Boot0001").unwrap()).unwrap();
    assert_eq!(e.file().as_deref(), Some("\\EFI\\ConquerorRescue\\shimx64.efi"));
    assert_eq!(std::fs::read(pc.at("esp/EFI/ConquerorRescue/shimx64.efi")).unwrap(), b"BOOTX64.EFI");
    assert_eq!(std::fs::read(pc.at("c/ConquerorRescue/live/initrd.img")).unwrap(), b"initrd.img");
    let cfg = std::fs::read_to_string(pc.at("esp/boot/grub/grub.cfg")).unwrap();
    // for packaging/rescue/test-pc.sh: a start of this file in a virtual machine
    if let Ok(out) = std::env::var("CQR_CFG_OUT") {
        std::fs::write(out, &cfg).unwrap();
    }
    assert!(cfg.contains("cqr.dir=/ConquerorRescue") && cfg.contains(&format!("conqueror-rescue-{ID}")), "{cfg}");
    assert!(std::fs::read_to_string(pc.at("log")).unwrap().contains("ConquerorRescue"), "icacls got the folder");
    assert!(pc.at("undo.json").is_file());
    // a second add is refused
    assert!(failed(&pc.plan(pc.add(false))).contains(&"present".to_string()));

    // a file of the user in our folder stays, and so does the folder
    put(&pc.at("c/ConquerorRescue/mine.txt"), b"x");
    let plan = pc.plan(pc.remove());
    assert_eq!(failed(&plan), Vec::<String>::new(), "{plan}");
    let done = pc.apply_of(pc.remove(), &plan);
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(pc.var("BootOrder"), Some(order(&[0])));
    assert!(pc.var("Boot0001").is_none() && pc.var("BootNext").is_none());
    assert!(!pc.at("esp/EFI/ConquerorRescue").exists() && !pc.at("esp/boot").exists() && pc.at("esp/EFI/Microsoft").exists());
    assert!(pc.at("c/ConquerorRescue/mine.txt").exists() && !pc.at("c/ConquerorRescue/live").exists());
    assert_eq!(done["left"], true);
}

#[test]
fn each_refusal_changes_nothing() {
    let case = |name: &str, bitlocker: bool, change: &dyn Fn(&mut Pc), want: &str| {
        let mut p = pc(name, bitlocker);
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
        assert!(!p.at("c/ConquerorRescue/live").exists() && !p.at("esp/EFI/ConquerorRescue/shimx64.efi").exists(), "{name}");
        assert!(p.var("Boot0001").is_none(), "{name}");
    };
    case("bitlocker", true, &|_| {}, "bitlocker");
    case("space-esp", false, &|p| p.free.0 = MIB, "space");
    case("space-c", false, &|p| p.free.1 = 100 * MIB, "space");
    case("ntfs", false, &|p| p.fs = "ReFS".into(), "format");
    case("config", false, &|p| put(&p.at("esp/boot/grub/grub.cfg"), b"# of Linux"), "config");
    case("present", false, &|p| put(&p.at("c/ConquerorRescue/other"), b""), "present");
    case("no-kernel", false, &|p| std::fs::remove_file(p.at("stick/live/vmlinuz")).unwrap(), "source");
    case("no-id", false, &|p| std::fs::remove_file(p.at(&format!("stick/live/conqueror-rescue-{ID}"))).unwrap(), "source");
    case("bios", false, &|p| p.vars.0.lock().unwrap().bios = true, "BIOS");
    case("no-current", false, &|p| drop(p.vars.0.lock().unwrap().vars.remove("BootCurrent")), "EFI system partition");
    // a config of another system stays byte for byte
    let p = pc("config-stays", false);
    put(&p.at("esp/boot/grub/grub.cfg"), b"# of Linux");
    assert_eq!(p.plan(p.remove())["can_apply"], false);
    assert_eq!(std::fs::read(p.at("esp/boot/grub/grub.cfg")).unwrap(), b"# of Linux");
}

#[test]
fn each_failed_step_leaves_no_new_file() {
    // the folder can't be protected
    let p = pc("icacls", false);
    tool(&p.dir, 1);
    let plan = p.plan(p.add(false));
    assert_eq!(p.apply_of(p.add(false), &plan)["event"], "error");
    p.untouched();
    // the firmware takes no write: the first one, then the second one (the order)
    for n in 0..2 {
        let p = pc(&format!("vars{n}"), false);
        let plan = p.plan(p.add(false));
        p.vars.0.lock().unwrap().fail_after = Some(n);
        assert_eq!(p.apply_of(p.add(false), &plan)["event"], "error", "{n}");
        assert_eq!(p.var("BootOrder"), Some(order(&[0])), "{n}");
        assert!(!p.at("c/ConquerorRescue").exists() && !p.at("esp/EFI/ConquerorRescue").exists(), "{n}");
    }
    // the stick changes after the plan
    let p = pc("changed", false);
    let plan = p.plan(p.add(false));
    put(&p.at("stick/live/vmlinuz"), b"another kernel");
    let done = p.apply_of(p.add(false), &plan);
    assert_eq!(done["event"], "error", "{done}");
    p.untouched();
}

#[test]
fn the_request_is_strict() {
    let p = pc("request", false);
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
