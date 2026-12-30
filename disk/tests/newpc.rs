//! `newpc` (write/newpc.rs) and the hive editor (hive.rs). Each hive is a new file in a temporary folder that RegLoadAppKeyW makes:
//! no test opens a hive of this PC. The disks are in memory, and a script stands in the place of DISM.
#![cfg(all(feature = "devtools", windows))]
mod common;
mod write_common;

use std::any::Any;
use std::fs;
use std::os::windows::ffi::OsStrExt;
use std::path::{Path, PathBuf};
use std::ptr::{null, null_mut};
use std::sync::{Arc, Mutex};

use common::Rng;
use conqueror_disk::dev::Dev;
use conqueror_disk::hive::{self, Hive};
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
        let p = std::env::temp_dir().join(format!("cq-newpc-{}-{name}", std::process::id()));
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

#[test]
fn windows_loads_the_changed_hive_and_reads_the_new_values() {
    let f = Folder::new("edit");
    let root = windows(&f);
    let old = fs::read(root.join("Windows\\System32\\config\\SYSTEM")).unwrap();
    let mut h = Hive::open(old.clone()).unwrap();
    let done = newpc::change(&mut h, &root.join("Windows")).unwrap();
    assert!(done.iter().any(|d| d == "ControlSet001: stornvme starts with Windows (it was 3)."), "{done:?}");
    let new = h.finish();
    assert_eq!(new.len(), old.len());
    assert_eq!((&new[4..8], hive::checksum(&new)), (&new[8..12], u32::from_le_bytes(new[508..512].try_into().unwrap())));
    let r = read_back(&f, &new, "check");
    for set in ["ControlSet001", "ControlSet002"] {
        let get = |s: &str, v: &str| r.get(&format!("{set}\\Services\\{s}"), v);
        assert_eq!((get("stornvme", "Start"), get("storahci", "Start"), get("pciide", "Start")), (Some(0), Some(0), Some(0)));
        // its file is there, so it stays; the other one has no file
        assert_eq!((get("iaStorVD", "Start"), get("iaStorAVC", "Start"), get("vhdmp", "Start")), (Some(0), Some(4), Some(3)));
        assert_eq!((get("stornvme\\StartOverride", "0"), get("storahci\\StartOverride", "0")), (None, None));
        assert_eq!(get("other0699", "Start"), Some(3));
    }
    // Select doesn't name this set
    assert_eq!(r.get("ControlSet003\\Services\\stornvme", "Start"), Some(3));
    drop(r);
    // a second time changes nothing
    let mut h = Hive::open(new.clone()).unwrap();
    assert!(newpc::change(&mut h, &root.join("Windows")).unwrap().is_empty());
    assert!(h.finish() == new);
}

#[test]
fn a_dirty_or_damaged_hive_is_refused_and_damage_never_stops_the_program() {
    let f = Folder::new("damage");
    let root = windows(&f);
    let good = fs::read(root.join("Windows\\System32\\config\\SYSTEM")).unwrap();
    let sum = |d: &mut Vec<u8>| {
        let s = hive::checksum(d).to_le_bytes();
        d[508..512].copy_from_slice(&s);
    };
    let mut d = good.clone();
    d[4] = d[4].wrapping_add(1);
    sum(&mut d);
    assert!(matches!(Hive::open(d), Err(hive::Error::Dirty)));
    let mut d = good.clone();
    d[12] ^= 1;
    assert!(matches!(Hive::open(d), Err(hive::Error::Dirty)));
    for short in [0, 100, 4096, 5000] {
        assert!(Hive::open(good[..short].to_vec()).is_err());
    }
    let mut rng = Rng(234);
    let bins = u32::from_le_bytes(good[40..44].try_into().unwrap()) as usize;
    for _ in 0..3000 {
        let mut d = good.clone();
        for _ in 0..1 + rng.below(24) {
            let area = if rng.below(2) == 0 { 8192 } else { bins as u64 };
            let at = 4096 + rng.below(area) as usize;
            let v = [0u8, 0xFF, 0x80, rng.next() as u8][rng.below(4) as usize];
            d[at] = v;
        }
        if rng.below(4) == 0 {
            d[36..40].copy_from_slice(&(rng.next() as u32).to_le_bytes());
            sum(&mut d);
        }
        if let Ok(mut h) = Hive::open(d) {
            let _ = newpc::change(&mut h, &root.join("Windows"));
            assert_eq!(h.finish().len(), good.len());
        }
    }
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

#[test]
fn a_plan_writes_nothing_and_an_apply_keeps_a_copy() {
    let (f, pc, mut r, hive) = setup("apply");
    let old = fs::read(&hive).unwrap();
    let plan = pc.send(&mut r.clone(), "plan");
    assert_eq!((&plan["event"], &plan["can_apply"]), (&json!("plan"), &json!(true)), "{plan}");
    assert!(plan["changes"].as_array().unwrap().len() >= 6 && !f.0.join("SYSTEM.saved").exists() && fs::read(&hive).unwrap() == old, "{plan}");
    let done = pc.apply(r.clone());
    assert_eq!(done["event"], "done", "{done}");
    assert!(fs::read(f.0.join("SYSTEM.saved")).unwrap() == old && !hive.with_file_name("SYSTEM.cqnew").exists());
    assert!(!f.0.join("tools\\log.txt").exists(), "no DISM without a folder");
    assert_eq!(read_back(&f, &fs::read(&hive).unwrap(), "check").get("ControlSet001\\Services\\stornvme", "Start"), Some(0));
    // the second time there is nothing to do
    r["undo"] = json!(f.file("second"));
    assert_eq!(refused(&pc.send(&mut r, "plan")), ["nothing"]);
}

#[test]
fn drivers_from_a_folder_go_to_dism() {
    let (f, pc, mut r, _) = setup("dism");
    fs::create_dir_all(f.0.join("drivers\\nvme")).unwrap();
    r["drivers"] = json!(f.file("drivers"));
    assert_eq!(refused(&pc.send(&mut r.clone(), "plan")), ["drivers"]);
    fs::write(f.0.join("drivers\\nvme\\x.INF"), "[Version]").unwrap();
    // a folder that nobody can read, as "System Volume Information" on a drive
    let shut = f.0.join("drivers\\shut");
    fs::create_dir(&shut).unwrap();
    let rights = |args: &[&str]| assert!(std::process::Command::new("icacls").arg(&shut).args(args).output().unwrap().status.success());
    rights(&["/deny", "*S-1-1-0:(RD)"]);
    let closed = fs::read_dir(&shut).is_err();
    let plan = pc.send(&mut r.clone(), "plan");
    rights(&["/remove:d", "*S-1-1-0"]);
    assert!(closed && plan["can_apply"] == true, "{plan}");
    let done = pc.apply(r.clone());
    assert_eq!(done["event"], "done", "{done}");
    let said = fs::read_to_string(f.0.join("tools\\log.txt")).unwrap();
    assert!(said.contains("/Image:Q:\\") && said.contains("/Add-Driver") && said.contains("/Driver:") && said.contains("/Recurse"), "{said}");
    // a failure of DISM tells what is done and where the copy is
    fs::write(f.0.join("tools\\dism.cmd"), "@echo Error 50\r\n@exit /b 50\r\n").unwrap();
    r["undo"] = json!(f.file("again"));
    let done = pc.apply(r);
    let m = done["message"].as_str().unwrap_or_default();
    assert!(done["code"] == "engine" && m.contains("50") && m.contains("again"), "{done}");
}

#[test]
fn what_is_refused() {
    let (f, mut pc, r, hive) = setup("refuse");
    let good = fs::read(&hive).unwrap();
    let plan = |pc: &Pc| pc.send(&mut r.clone(), "plan");
    // the running system: nothing of it is read
    pc.system = true;
    assert_eq!(refused(&plan(&pc)), ["system"]);
    pc.system = false;
    // hibernation
    fs::write(f.0.join("vol\\hiberfil.sys"), "HIBRdata").unwrap();
    assert_eq!(refused(&plan(&pc)), ["asleep"]);
    fs::write(f.0.join("vol\\hiberfil.sys"), [0u8; 64]).unwrap();
    assert_eq!(refused(&plan(&pc)), Vec::<&str>::new());
    // a dirty hive
    let mut d = good.clone();
    d[4] = d[4].wrapping_add(1);
    let s = hive::checksum(&d).to_le_bytes();
    d[508..512].copy_from_slice(&s);
    fs::write(&hive, &d).unwrap();
    assert_eq!(refused(&plan(&pc)), ["dirty"]);
    fs::write(&hive, "not a hive").unwrap();
    assert_eq!(refused(&plan(&pc)), ["dirty"].map(|_| "hive"));
    fs::write(&hive, &good).unwrap();
    // no Windows
    let root = pc.volume.root.clone();
    pc.volume.root = format!("{}\\", f.file("tools"));
    assert_eq!(refused(&plan(&pc)), ["windows"]);
    pc.volume.root = String::new();
    assert_eq!(refused(&plan(&pc)), ["volume"]);
    pc.volume.root = root;
    // the copy is there
    fs::write(f.0.join("SYSTEM.saved"), "x").unwrap();
    assert_eq!(refused(&plan(&pc)), ["copy"]);
    fs::remove_file(f.0.join("SYSTEM.saved")).unwrap();
    // the plan is for the hive that it read
    let mut a = r.clone();
    a["plan"] = plan(&pc)["plan"].clone();
    let mut h = Hive::open(good.clone()).unwrap();
    let k = h.open_key("ControlSet001\\Services\\other0001").unwrap().unwrap();
    h.set_dword(k, "Start", 4).unwrap();
    fs::write(&hive, h.finish()).unwrap();
    assert_eq!(pc.send(&mut a, "apply")["code"], "changed");
    fs::write(&hive, &good).unwrap();
    // a junction on the way could lead into the running system
    let windows = f.0.join("vol\\Windows");
    let real = f.0.join("elsewhere");
    fs::rename(&windows, &real).unwrap();
    let made = std::process::Command::new("cmd").args(["/c", "mklink", "/J"]).arg(&windows).arg(&real).output().unwrap();
    assert!(made.status.success());
    let p = plan(&pc);
    assert!(p["code"] == "check" && p["message"].as_str().unwrap().contains("link"), "{p}");
    fs::remove_dir(&windows).unwrap();
    // requests with wrong values
    for (key, value) in [("undo", json!("relative")), ("start", json!("x")), ("drivers", json!("\\\\server\\share")), ("drivers", json!("C:\\a\"b")), ("other", json!(1))] {
        let mut bad = r.clone();
        bad[key] = value;
        assert_eq!(pc.send(&mut bad, "plan")["code"], "protocol", "{key}");
    }
}

// ---- the logs of a hive ----------------------------------------------------------------------------------

/// The hash of the log entries of Windows (Marvin32).
fn marvin(data: &[u8]) -> u64 {
    fn mix(l: &mut u32, h: &mut u32) {
        *h ^= *l;
        *l = l.rotate_left(20).wrapping_add(*h);
        *h = h.rotate_left(9) ^ *l;
        *l = l.rotate_left(27).wrapping_add(*h);
        *h = h.rotate_left(19);
    }
    let seed = 0x82EF_4D88_7A4E_55C5u64;
    let (mut l, mut h) = (seed as u32, (seed >> 32) as u32);
    let mut words = data.chunks_exact(4);
    for w in &mut words {
        l = l.wrapping_add(u32::from_le_bytes(w.try_into().unwrap()));
        mix(&mut l, &mut h);
    }
    let mut last = 0x80u32;
    for b in words.remainder().iter().rev() {
        last = (last << 8) | u32::from(*b);
    }
    l = l.wrapping_add(last);
    mix(&mut l, &mut h);
    mix(&mut l, &mut h);
    (u64::from(h) << 32) | u64::from(l)
}

fn put32(d: &mut [u8], at: usize, v: u32) {
    d[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

/// From a clean hive and the same hive with later changes: the dirty primary file, and the log that holds the changes, as Windows 8.1 and
/// later write them.
fn dirty(old: &[u8], new: &[u8]) -> (Vec<u8>, Vec<u8>) {
    let seq = u32::from_le_bytes(old[8..12].try_into().unwrap());
    let bins = u32::from_le_bytes(new[40..44].try_into().unwrap()) as usize;
    // the log ends on a full sector of 4096 bytes: Windows does not take another length
    let size = (512 + 48 + bins).div_ceil(4096) * 4096 - 512;
    let mut entry = vec![0u8; size];
    entry[..4].copy_from_slice(b"HvLE");
    put32(&mut entry, 4, size as u32);
    put32(&mut entry, 12, seq);
    put32(&mut entry, 16, bins as u32);
    put32(&mut entry, 20, 1);
    put32(&mut entry, 40, 0);
    put32(&mut entry, 44, bins as u32);
    entry[48..48 + bins].copy_from_slice(&new[4096..4096 + bins]);
    let one = marvin(&entry[40..]);
    entry[24..32].copy_from_slice(&one.to_le_bytes());
    let two = marvin(&entry[..32]);
    entry[32..40].copy_from_slice(&two.to_le_bytes());
    let mut log = new[..512].to_vec();
    put32(&mut log, 4, seq);
    put32(&mut log, 8, seq);
    put32(&mut log, 28, 6);
    let sum = hive::checksum(&log);
    put32(&mut log, 508, sum);
    log.extend_from_slice(&entry);
    let mut primary = old.to_vec();
    put32(&mut primary, 4, seq.wrapping_add(1));
    let sum = hive::checksum(&primary);
    put32(&mut primary, 508, sum);
    (primary, log)
}

#[test]
fn a_dirty_hive_is_refused_and_an_old_log_never_applies_to_the_changed_hive() {
    let f = Folder::new("dirty");
    let (f2, pc, mut request, hive_at) = setup("dirtyjob");
    let clean = fs::read(&hive_at).unwrap();
    let later = f.0.join("later");
    fs::write(&later, &clean).unwrap();
    Reg::load(&later).unwrap().make("ControlSet001\\Services\\other0007").dword("Start", 77);
    let (primary, log) = dirty(&clean, &fs::read(&later).unwrap());
    // the hive that Windows makes from a hive with this log next to it
    let with_log = |hive: &[u8], name: &str| {
        let dir = f.0.join(name);
        fs::create_dir_all(&dir).unwrap();
        fs::write(dir.join("SYSTEM"), hive).unwrap();
        fs::write(dir.join("SYSTEM.LOG1"), &log).unwrap();
        Reg::load(&dir.join("SYSTEM")).unwrap()
    };
    // the log is a real one: Windows takes the change from it, and only for the dirty hive
    let r = with_log(&primary, "replay");
    assert_eq!(r.get("ControlSet001\\Services\\other0007", "Start"), Some(77), "Windows didn't replay the log");
    drop(r);
    let r = with_log(&clean, "ignored");
    assert_eq!(r.get("ControlSet001\\Services\\other0007", "Start"), Some(3));
    drop(r);

    let config = hive_at.parent().unwrap().to_path_buf();
    fs::write(&hive_at, &primary).unwrap();
    fs::write(config.join("SYSTEM.LOG1"), &log).unwrap();
    fs::create_dir_all(f2.0.join("work")).unwrap();
    request["work"] = json!(f2.file("work"));
    assert_eq!(refused(&pc.send(&mut request.clone(), "plan")), ["dirty"]);
    assert!(fs::read(&hive_at).unwrap() == primary && fs::read(config.join("SYSTEM.LOG1")).unwrap() == log);

    // a clean hive with that log
    fs::write(&hive_at, &clean).unwrap();
    let undo = f2.file("SYSTEM.saved");
    let done = pc.apply(request.clone());
    assert_eq!(done["event"], "done", "{done}");
    let written = fs::read(&hive_at).unwrap();
    assert_eq!(fs::read(config.join("SYSTEM.LOG1")).unwrap().len(), 0);
    // the old log next to the new hive changes nothing: a stop before the log is empty is safe
    let r = with_log(&written, "stopped");
    assert_eq!(r.get("ControlSet001\\Services\\stornvme", "Start"), Some(0));
    assert_eq!(r.get("ControlSet001\\Services\\other0007", "Start"), Some(3));
    drop(r);
    assert!(fs::read(&undo).unwrap() == clean && fs::read(format!("{undo}.LOG1")).unwrap() == log);
    request["restore"] = json!(true);
    let done = pc.apply(request);
    assert_eq!(done["event"], "done", "{done}");
    assert!(fs::read(&hive_at).unwrap() == clean && fs::read(config.join("SYSTEM.LOG1")).unwrap() == log);
}
