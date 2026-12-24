//! Faults that a review of `newpc` and of the hive editor found. Each test failed before its correction. The hives and the disks are made
//! as in newpc.rs: no test opens a hive or a disk of this PC.
#![cfg(all(feature = "devtools", windows))]
mod common;
mod write_common;

use std::any::Any;
use std::fs;
use std::os::windows::ffi::OsStrExt;
use std::path::{Path, PathBuf};
use std::ptr::{null, null_mut};
use std::sync::{Arc, Mutex};

use conqueror_disk::dev::Dev;
use conqueror_disk::hive::Hive;
use conqueror_disk::job::{Fail, Out};
use conqueror_disk::uefi;
use conqueror_disk::write::dev::{Facts, Mount, Sys, WriteDev};
use conqueror_disk::write::newpc;
use conqueror_disk::write::pc_start::{Host, Mounted, Place, Volume, WinHost};
use conqueror_disk::write::{self, Control};
use serde_json::{json, Value};
use windows_sys::Win32::System::Registry::*;
use write_common::{Fake, Sink};

const MIB: u64 = 1 << 20;

struct Folder(PathBuf);
impl Folder {
    fn new(name: &str) -> Folder {
        let p = std::env::temp_dir().join(format!("cq-review-newpc-{}-{name}", std::process::id()));
        let _ = fs::remove_dir_all(&p);
        fs::create_dir_all(&p).unwrap();
        Folder(p)
    }
    fn file(&self, name: &str) -> String {
        self.0.join(name).display().to_string()
    }
}
impl Drop for Folder {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

fn w(s: &str) -> Vec<u16> {
    std::ffi::OsStr::new(s).encode_wide().chain([0]).collect()
}

/// A private hive of this process in a file. The keys close before the hive unloads.
struct Reg(HKEY);
impl Reg {
    fn load(file: &Path) -> Result<Reg, u32> {
        let mut k = null_mut();
        // SAFETY: the text ends with 0, and the call fills the handle.
        let e = unsafe { RegLoadAppKeyW(w(&file.display().to_string()).as_ptr(), &mut k, KEY_ALL_ACCESS, 0, 0) };
        if e == 0 { Ok(Reg(k)) } else { Err(e) }
    }
    fn make(&self, path: &str) -> Reg {
        let mut k = null_mut();
        // SAFETY: the text ends with 0, and the call fills the handle.
        let e = unsafe { RegCreateKeyExW(self.0, w(path).as_ptr(), 0, null(), 0, KEY_ALL_ACCESS, null(), &mut k, null_mut()) };
        assert_eq!(e, 0, "{path}");
        Reg(k)
    }
    fn set(&self, name: &str, kind: u32, data: &[u8]) {
        // SAFETY: the text ends with 0, and the data has its length.
        assert_eq!(unsafe { RegSetValueExW(self.0, w(name).as_ptr(), 0, kind, data.as_ptr(), data.len() as u32) }, 0);
    }
    fn dword(&self, name: &str, v: u32) {
        self.set(name, REG_DWORD, &v.to_le_bytes());
    }
    /// The value as Windows reads it.
    fn get(&self, path: &str, name: &str) -> Option<u32> {
        let (mut v, mut n) = (0u32, 4u32);
        // SAFETY: both texts end with 0, and the buffer has 4 bytes.
        let e = unsafe { RegGetValueW(self.0, w(path).as_ptr(), w(name).as_ptr(), RRF_RT_REG_DWORD, null_mut(), (&mut v as *mut u32).cast(), &mut n) };
        (e == 0).then_some(v)
    }
}
impl Drop for Reg {
    fn drop(&mut self) {
        // SAFETY: the handle is open.
        unsafe { RegCloseKey(self.0) };
    }
}

/// The SYSTEM hive of a Windows of an old PC: its disk drivers wait, and an Intel driver must start but has no file.
fn system_hive(file: &Path) {
    let root = Reg::load(file).unwrap();
    let select = root.make("Select");
    for (name, v) in [("Current", 1), ("Default", 1), ("Failed", 0), ("LastKnownGood", 2)] {
        select.dword(name, v);
    }
    for set in ["ControlSet001", "ControlSet002", "ControlSet003"] {
        for (service, start) in [("stornvme", 3u32), ("storahci", 0), ("pciide", 3), ("iaStorVD", 0), ("iaStorAVC", 0), ("vhdmp", 3)] {
            let k = root.make(&format!("{set}\\Services\\{service}"));
            k.dword("Start", start);
            k.dword("Type", 1);
            if service == "iaStorAVC" {
                let path: Vec<u8> = w("\\SystemRoot\\System32\\drivers\\iaStorAVC.sys").iter().flat_map(|c| c.to_le_bytes()).collect();
                k.set("ImagePath", REG_EXPAND_SZ, &path);
            }
        }
        for service in ["stornvme", "storahci"] {
            let k = root.make(&format!("{set}\\Services\\{service}\\StartOverride"));
            k.dword("0", 3);
            k.set("a long name of a value", REG_SZ, &[b'x', 0, 0, 0, 0, 0, 0, 0, 0, 0]);
        }
        // many services, so the list of subkeys has more than one page
        for i in 0..700 {
            root.make(&format!("{set}\\Services\\other{i:04}")).dword("Start", 3);
        }
    }
    // SAFETY: the handle is open.
    assert_eq!(unsafe { RegFlushKey(root.0) }, 0);
}

/// A volume with a Windows folder.
fn windows(f: &Folder) -> PathBuf {
    let root = f.0.join("vol");
    let system32 = root.join("Windows\\System32");
    fs::create_dir_all(system32.join("config")).unwrap();
    fs::create_dir_all(system32.join("drivers")).unwrap();
    for d in ["stornvme", "storahci", "pciide", "iaStorVD"] {
        fs::write(system32.join(format!("drivers\\{d}.sys")), "driver").unwrap();
    }
    // the hive comes from a file in a folder of its own, so no log file is next to it
    let made = f.0.join("made");
    fs::create_dir_all(&made).unwrap();
    system_hive(&made.join("SYSTEM"));
    fs::copy(made.join("SYSTEM"), system32.join("config\\SYSTEM")).unwrap();
    root
}

/// What Windows reads in a copy of the hive.
fn read_back(f: &Folder, bytes: &[u8], name: &str) -> Reg {
    let file = f.0.join(name);
    fs::write(&file, bytes).unwrap();
    Reg::load(&file).unwrap_or_else(|e| panic!("Windows doesn't load the hive: {e}"))
}

// ---- the operation -----------------------------------------------------------------------------------------------------------------

struct Pc {
    disks: Fake,
    volume: Volume,
    tools: PathBuf,
    system: bool,
}
struct Letter;
impl Mounted for Letter {
    fn letter(&self) -> &str {
        "Q:"
    }
}
impl Sys for Pc {
    fn facts(&self, path: &str) -> Result<Facts, Fail> {
        self.disks.facts(path).map(|mut f| {
            f.system = self.system;
            f
        })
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
        panic!("this operation reads no variable")
    }
    fn partitions(&self, _: &[u8; 16]) -> Result<Vec<Place>, Fail> {
        Ok(Vec::new())
    }
    fn windows(&self) -> Option<&dyn WinHost> {
        Some(self)
    }
}
impl WinHost for Pc {
    fn machine(&self) -> u16 {
        0x8664
    }
    fn volume(&self, _: &str, _: u64) -> Result<Option<Volume>, Fail> {
        Ok(Some(self.volume.clone()))
    }
    fn mount(&self, _: &Volume) -> Result<Box<dyn Mounted>, Fail> {
        Ok(Box::new(Letter))
    }
    fn bcdboot(&self) -> PathBuf {
        self.tools.join("bcdboot.cmd")
    }
    fn bcdedit(&self) -> PathBuf {
        self.tools.join("bcdedit.cmd")
    }
}
impl Pc {
    fn send(&self, r: &mut Value, what: &str) -> Value {
        (r["v"], r["do"]) = (json!(1), json!(what));
        let sink = Sink::default();
        let out: Out = Arc::new(Mutex::new(Box::new(sink.clone())));
        write::run(self, &r.to_string(), &Arc::new(Control::default()), &out);
        let text = String::from_utf8(sink.0.lock().unwrap().clone()).unwrap();
        serde_json::from_str(text.lines().last().unwrap()).unwrap()
    }
    fn apply(&self, mut r: Value) -> Value {
        let plan = self.send(&mut r, "plan");
        if plan["can_apply"] != true {
            return plan;
        }
        r["plan"] = plan["plan"].clone();
        self.send(&mut r, "apply")
    }
}

fn setup(name: &str) -> (Folder, Pc, Value, PathBuf) {
    let f = Folder::new(name);
    let root = windows(&f);
    fs::create_dir_all(f.0.join("tools")).unwrap();
    fs::write(f.0.join("tools\\dism.cmd"), "@echo %* >> \"%~dp0log.txt\"\r\n@exit /b 0\r\n").unwrap();
    let disks = Fake::default();
    disks.add("A", write_common::gpt_disk(64, 512, &[(1, 32, &[])]), 512);
    let r = json!({"op": "newpc", "targets": [disks.request_disk("A")], "number": 1, "start": MIB, "undo": f.file("SYSTEM.saved")});
    let volume = Volume { root: format!("{}\\", root.display()), fs: "NTFS".into(), free: 100 * MIB, letter: None };
    let tools = f.0.join("tools");
    let hive = root.join("Windows\\System32\\config\\SYSTEM");
    (f, Pc { disks, volume, tools, system: false }, r, hive)
}

/// The checks of a plan that failed.
fn refused(p: &Value) -> Vec<&str> {
    let list = p["checks"].as_array().unwrap_or_else(|| panic!("no plan: {p}"));
    list.iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap()).collect()
}

/// The place of the `vk` cell of a value with this name: `skip` values with the name are before it.
fn value_cell(d: &[u8], name: &str, skip: usize) -> usize {
    let at = d.windows(name.len()).enumerate().filter(|(_, w)| *w == name.as_bytes()).nth(skip).unwrap().0 - 20;
    assert_eq!(&d[at..at + 2], b"vk");
    at
}

#[test]
fn a_run_makes_only_the_changes_of_its_plan() {
    let (f, pc, mut r, hive) = setup("drift");
    let old = fs::read(&hive).unwrap();
    let plan = pc.send(&mut r, "plan");
    assert_eq!(plan["can_apply"], true, "{plan}");
    r["plan"] = plan["plan"].clone();
    // the plan said that stornvme starts and that iaStorVD stays: without the files, a run would do something else
    for d in ["stornvme", "iaStorVD"] {
        fs::remove_file(f.0.join(format!("vol\\Windows\\System32\\drivers\\{d}.sys"))).unwrap();
    }
    let done = pc.send(&mut r, "apply");
    assert_eq!(done["code"], "changed", "{done}");
    assert!(fs::read(&hive).unwrap() == old && !f.0.join("SYSTEM.saved").exists());
}

#[test]
fn the_copy_of_the_old_hive_never_goes_away() {
    let (_f, pc, mut r, hive) = setup("same");
    let old = fs::read(&hive).unwrap();
    // the name that the program uses for the new hive
    let undo = hive.with_file_name("system.CQNEW");
    r["undo"] = json!(undo.display().to_string());
    let done = pc.apply(r);
    let changed = fs::read(&hive).unwrap() != old;
    assert!(!changed || fs::read(&undo).is_ok_and(|b| b == old), "the old hive is lost: {done}");
    assert!(changed == (done["event"] == "done"), "{done}");
}

#[test]
fn a_driver_path_ends_at_its_first_zero() {
    let f = Folder::new("zero");
    let root = windows(&f);
    let system = root.join("Windows\\System32\\config\\SYSTEM");
    {
        let r = Reg::load(&system).unwrap();
        let path: Vec<u8> = "\\SystemRoot\\System32\\drivers\\iaStorVD.sys\0old text\0".encode_utf16().flat_map(u16::to_le_bytes).collect();
        r.make("ControlSet001\\Services\\iaStorVD").set("ImagePath", REG_EXPAND_SZ, &path);
        // SAFETY: the handle is open.
        assert_eq!(unsafe { RegFlushKey(r.0) }, 0);
    }
    let mut h = Hive::open(fs::read(&system).unwrap()).unwrap();
    let done = newpc::change(&mut h, &root.join("Windows")).unwrap();
    // its file is there, and Windows can need it
    assert!(!done.iter().any(|d| d.contains("iaStorVD")), "{done:?}");
}

#[test]
fn a_value_that_points_to_a_key_does_not_harm_the_key() {
    let f = Folder::new("cross");
    let root = windows(&f);
    let good = fs::read(root.join("Windows\\System32\\config\\SYSTEM")).unwrap();
    let top = &good[36..40];
    let intact = |d: Vec<u8>, name: &str| {
        let mut h = Hive::open(d).unwrap();
        // an error is good too: nothing is written then
        if newpc::change(&mut h, &root.join("Windows")).is_ok() {
            let r = read_back(&f, &h.finish(), name);
            assert_eq!(r.get("ControlSet001\\Services\\other0001", "Start"), Some(3), "{name}");
        }
    };
    // a value that goes away has its data in the cell of the root key. It is the last one that the program removes, in
    // ControlSet002\Services\storahci\StartOverride: the program does not read the root key after it.
    let mut d = good.clone();
    let v = value_cell(&d, "a long name of a value", 3);
    d[v + 8..v + 12].copy_from_slice(top);
    intact(d, "gone");
    // the Start of ControlSet002\Services\stornvme (706 values are before it) has its data in the cell of the root key. Windows keeps four
    // bytes in the value itself.
    let mut d = good.clone();
    let v = value_cell(&d, "Start\0\0\0", 706);
    d[v + 4..v + 8].copy_from_slice(&4u32.to_le_bytes());
    d[v + 8..v + 12].copy_from_slice(top);
    intact(d, "number");
}

#[test]
fn a_hibernation_file_that_can_not_be_read_does_not_count_as_awake() {
    let (f, pc, mut r, _) = setup("unread");
    let file = f.0.join("vol\\hiberfil.sys");
    fs::write(&file, "HIBRdata").unwrap();
    let held = fs::OpenOptions::new().read(true).write(true).open(&file).unwrap();
    // each read of another handle fails, as on a damaged disk
    held.lock().unwrap();
    let plan = pc.send(&mut r, "plan");
    held.unlock().unwrap();
    assert_ne!(plan["can_apply"], true, "{plan}");
}

#[test]
fn a_take_back_puts_only_the_proven_copy_back() {
    let (f, pc, mut r, hive) = setup("back");
    let old = fs::read(&hive).unwrap();
    assert_eq!(pc.apply(r.clone())["event"], "done");
    let new = fs::read(&hive).unwrap();
    r["restore"] = json!(true);
    let undo = f.0.join("SYSTEM.saved");
    // a copy without its end: Windows would not start with it
    fs::write(&undo, &old[..old.len() / 2]).unwrap();
    let done = pc.apply(r.clone());
    assert_eq!(refused(&done), ["copy"], "{done}");
    // the copy is another one after the plan
    fs::write(&undo, &old).unwrap();
    let plan = pc.send(&mut r, "plan");
    r["plan"] = plan["plan"].clone();
    fs::write(&undo, &new).unwrap();
    assert_eq!(pc.send(&mut r, "apply")["code"], "changed");
    assert!(fs::read(&hive).unwrap() == new);
    fs::write(&undo, &old).unwrap();
    assert_eq!(pc.send(&mut r, "apply")["event"], "done");
    assert!(fs::read(&hive).unwrap() == old);
}
