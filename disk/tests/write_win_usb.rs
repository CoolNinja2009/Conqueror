//! `win_usb` (write/win_usb.rs). The disks are in memory. Scripts that record their arguments stand in the place of dism and bcdboot, and
//! folders stand in the place of the two volumes. No test formats a volume, gives a drive letter or starts a program of Windows.
#![cfg(all(windows, feature = "devtools"))]
use std::any::Any;
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use conqueror_disk::dev::{Dev, MemDev};
use conqueror_disk::job::{Fail, Out};
use conqueror_disk::uefi::Vars;
use conqueror_disk::write::dev::{Facts, Mount, Sys, WriteDev};
use conqueror_disk::write::pc_start::{Host, Mounted, Place, Volume, WinHost};
use conqueror_disk::write::win_usb::{Attached, Installer};
use conqueror_disk::write::{self, Control};
use serde_json::{json, Value};

mod common;
mod media_common;
mod write_common;
use media_common::*;
use write_common::{dirt, files, has_table, partitions, Fake, Sink, MIB};

#[derive(Default)]
struct Faults {
    internal: bool,
    unknown: bool,
    machine: u16,
    /// Another disk comes to the path after the layout, at this step.
    swap_at: &'static str,
    no_volume: bool,
    no_format: bool,
    no_attach: bool,
    other_image: bool,
    little: bool,
}

struct Win {
    t: Tmp,
    fault: Faults,
    formatted: Mutex<bool>,
    log: Arc<Mutex<Vec<String>>>,
    disks: Fake,
}
struct Letter(&'static str, Arc<Mutex<Vec<String>>>);
impl Mounted for Letter {
    fn letter(&self) -> &str {
        self.0
    }
}
impl Drop for Letter {
    fn drop(&mut self) {
        self.1.lock().unwrap().push(format!("free {}", self.0));
    }
}
struct Iso(PathBuf, Arc<Mutex<Vec<String>>>);
impl Attached for Iso {
    fn root(&self) -> PathBuf {
        self.0.clone()
    }
}
impl Drop for Iso {
    fn drop(&mut self) {
        self.1.lock().unwrap().push("detach".into());
    }
}

impl Win {
    fn say(&self, what: &str) {
        self.log.lock().unwrap().push(what.into());
        if !self.fault.swap_at.is_empty() && what == self.fault.swap_at {
            // the user takes the disk out and connects another one of the same size
            let d = self.disks.disk("t0");
            let mut d = d.lock().unwrap();
            let len = d.data.len();
            d.data = write_common::gpt_disk(len as u64 / MIB, 512, &[(1, 100, b"x"), (101, 20, b"y")]);
        }
    }
    fn folder(&self, name: &str) -> PathBuf {
        let p = self.t.0.join(name);
        std::fs::create_dir_all(&p).unwrap();
        p
    }
}

impl WinHost for Win {
    fn machine(&self) -> u16 {
        if self.fault.machine == 0 { 0x8664 } else { self.fault.machine }
    }
    fn volume(&self, disk: &str, start: u64) -> Result<Option<Volume>, Fail> {
        assert_eq!(disk, "t0");
        if self.fault.no_volume {
            return Ok(None);
        }
        let data = self.disks.data("t0");
        let Some(n) = partitions(&data, 512).iter().position(|p| p.0 == start) else { return Ok(None) };
        let (name, fs) = if n == 0 { ("efi", "FAT32") } else { ("main", if *self.formatted.lock().unwrap() { "NTFS" } else { "" }) };
        let free = if self.fault.little { 10 } else { 1 << 40 };
        Ok(Some(Volume { root: self.folder(name).to_string_lossy().into_owned(), fs: fs.into(), free, letter: None }))
    }
    fn mount(&self, v: &Volume) -> Result<Box<dyn Mounted>, Fail> {
        let l = if v.fs == "NTFS" { "Q:" } else { "R:" };
        self.say(&format!("mount {l}"));
        Ok(Box::new(Letter(l, self.log.clone())))
    }
    fn bcdboot(&self) -> PathBuf {
        self.t.0.join("bcdboot.cmd")
    }
    fn bcdedit(&self) -> PathBuf {
        panic!("not here")
    }
    fn installer(&self) -> Option<&dyn Installer> {
        Some(self)
    }
}
impl Installer for Win {
    fn external(&self, _: &str) -> Option<bool> {
        if self.fault.unknown { None } else { Some(!self.fault.internal) }
    }
    fn dism(&self) -> PathBuf {
        self.t.0.join("dism.cmd")
    }
    fn format(&self, disk: &str, start: u64, label: &str) -> Result<(), Fail> {
        let data = self.disks.data("t0");
        assert!(disk == "t0" && label == "Windows" && partitions(&data, 512)[1].0 == start);
        self.say("format");
        if self.fault.no_format {
            return Err(Fail::new("engine", "Windows didn't format the new partition."));
        }
        *self.formatted.lock().unwrap() = true;
        Ok(())
    }
    fn attach(&self, iso: &Path) -> Result<Box<dyn Attached>, Fail> {
        assert!(iso.is_absolute() && !has_table(&self.disks.data("t0"), 512));
        self.say("attach");
        if self.fault.no_attach {
            return Err(Fail::new("io", "Windows can't open the ISO file as a drive."));
        }
        let root = self.folder("iso");
        self.t.write("iso/sources/install.wim", &if self.fault.other_image { vec![1] } else { image() });
        Ok(Box::new(Iso(root, self.log.clone())))
    }
    fn root_of(&self, letter: &str) -> Option<String> {
        Some(self.folder(if letter == "Q:" { "main" } else { "efi" }).to_string_lossy().into_owned())
    }
    fn flush(&self, _: &Volume) -> Result<(), Fail> {
        Ok(())
    }
    fn patience(&self) -> Duration {
        Duration::from_millis(300)
    }
}
impl Host for Win {
    fn vars(&self) -> Result<Box<dyn Vars>, Fail> {
        panic!("this operation reads no variable")
    }
    fn partitions(&self, _: &[u8; 16]) -> Result<Vec<Place>, Fail> {
        panic!("not here")
    }
    fn windows(&self) -> Option<&dyn WinHost> {
        Some(self)
    }
}

impl Sys for Win {
    fn facts(&self, path: &str) -> Result<Facts, Fail> {
        self.disks.facts(path)
    }
    fn open(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
        self.disks.open(path, sector)
    }
    fn open_write(&self, path: &str, sector: u32) -> Result<Box<dyn WriteDev>, Fail> {
        self.disks.open_write(path, sector)
    }
    fn open_volume(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
        self.disks.open_volume(path, sector)
    }
    fn same(&self, a: &str, b: &str) -> bool {
        a == b
    }
    fn holds(&self, file: &str, disk: &str) -> Vec<(u64, u64)> {
        self.disks.holds(file, disk)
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

fn image() -> Vec<u8> {
    windows_wim(1)
}
fn disc() -> Vec<u8> {
    iso("CCCOMA_X64", &[("sources/install.wim", &image()), ("sources/boot.wim", b"boot"), ("bootmgr", b"x"), ("efi/boot/bootx64.efi", &efi(Some(MS)))])
}

impl Win {
    fn new(fault: Faults) -> Win {
        let w = Win { t: Tmp::new(), fault, formatted: Mutex::new(false), log: Default::default(), disks: Fake::default() };
        w.disks.add("t0", dirt(130 * MIB), 512);
        w.t.write("w.iso", &disc());
        w.tool("dism", "echo [=====  40.0%% ]\r\nmkdir \"%~dp0main\\Windows\\System32\" 2>nul\r\necho [======100.0%%======]\r\nexit /b 0");
        w.tool("bcdboot", "mkdir \"%~dp0efi\\EFI\\Boot\" 2>nul\r\necho x>\"%~dp0efi\\EFI\\Boot\\bootx64.efi\"\r\nexit /b 0");
        w
    }
    /// A script that writes its arguments into a file, then does its work.
    fn tool(&self, name: &str, work: &str) {
        self.t.write(&format!("{name}.cmd"), format!("@echo off\r\necho %*>>\"%~dp0{name}.txt\"\r\nif exist \"%~dp0main\\san_policy.xml\" copy /y \"%~dp0main\\san_policy.xml\" \"%~dp0policy.txt\" >nul\r\n{work}\r\n").as_bytes());
    }
    fn request(&self) -> Value {
        json!({"v": 1, "do": "plan", "op": "win_usb", "targets": [self.disks.request_disk("t0")], "file": self.t.path("w.iso"), "index": 2})
    }
    fn run(&self, r: &Value, control: &Arc<Control>) -> Vec<Value> {
        let sink = Sink::default();
        let out: Out = Arc::new(Mutex::new(Box::new(sink.clone())));
        write::run(self, &r.to_string(), control, &out);
        let text = String::from_utf8(sink.0.lock().unwrap().clone()).unwrap();
        text.lines().map(|l| serde_json::from_str(l).unwrap()).collect()
    }
    fn plan(&self) -> Value {
        self.run(&self.request(), &Default::default()).pop().unwrap()
    }
    fn apply_with(&self, control: &Arc<Control>) -> Vec<Value> {
        let mut r = self.request();
        let plan = self.plan();
        assert!(plan["can_apply"] == true, "{plan}");
        r["do"] = json!("apply");
        r["plan"] = plan["plan"].clone();
        self.run(&r, control)
    }
    fn apply(&self) -> Vec<Value> {
        self.apply_with(&Default::default())
    }
    fn said(&self, name: &str) -> Vec<String> {
        std::fs::read_to_string(self.t.path(name)).unwrap_or_default().lines().map(|l| l.trim().replace('"', "").replace("\\\\", "\\")).collect()
    }
    fn untouched(&self) -> bool {
        self.disks.disk("t0").lock().unwrap().writes.is_empty()
    }
}

#[test]
fn a_portable_windows() {
    let w = Win::new(Faults::default());
    let plan = w.plan();
    assert!(plan["op"] == "win_usb" && plan["loses_data"] == true && plan["edition"] == "Windows 11 Pro" && plan["parts"].as_array().unwrap().len() == 2, "{plan}");
    assert!(w.untouched() && w.log.lock().unwrap().is_empty());
    let events = w.apply();
    let last = events.last().unwrap();
    assert!(last["event"] == "done" && last["checked"] == true, "{last}");
    assert!(events.iter().any(|e| e["event"] == "progress" && e["done"] == 1000 && e["total"] == 1000));
    // the disk
    let d = w.disks.data("t0");
    let parts = partitions(&d, 512);
    let dev = MemDev(d.clone(), 512);
    let table = conqueror_disk::table::read(&dev);
    assert!(table.differences(&dev).is_empty() && parts.len() == 2 && parts[0].1 == 100 * MIB && parts[1].0 + parts[1].1 <= d.len() as u64 - MIB / 2);
    assert!(files(&d, parts[0].0, parts[0].1).is_empty());
    // the programs, with the letters that they got
    let iso = w.t.path("iso");
    assert_eq!(w.said("dism.txt"), [
        format!("/English /Apply-Image /ImageFile:{iso}\\sources\\install.wim /Index:2 /ApplyDir:Q:\\ /Verify"),
        "/English /Image:Q:\\ /Apply-Unattend:Q:\\san_policy.xml".to_string(),
    ]);
    assert_eq!(w.said("bcdboot.txt"), ["Q:\\Windows /s R: /f UEFI /nofirmwaresync"]);
    assert_eq!(*w.log.lock().unwrap(), ["attach", "format", "mount Q:", "detach", "mount R:", "free R:", "free Q:"]);
    // the settings
    assert!(w.said("policy.txt").iter().any(|l| l.contains("<SanPolicy>4</SanPolicy>")) && !w.t.0.join("main/san_policy.xml").exists());
    let answers = std::fs::read_to_string(w.t.path("main/Windows/System32/Sysprep/unattend.xml")).unwrap();
    assert!(answers.contains("<UninstallWindowsRE>true</UninstallWindowsRE>") && answers.contains("processorArchitecture=\"amd64\""));
}

#[test]
fn an_image_without_a_disc() {
    let w = Win::new(Faults::default());
    let mut r = w.request();
    r["file"] = json!(w.t.write("my image.wim", &image()));
    r["index"] = json!(1);
    r["plan"] = w.run(&r, &Default::default()).pop().unwrap()["plan"].clone();
    r["do"] = json!("apply");
    let last = w.run(&r, &Default::default()).pop().unwrap();
    assert_eq!(last["event"], "done", "{last}");
    assert!(w.said("dism.txt")[0].contains("my image.wim /Index:1 /ApplyDir:Q:\\") && !w.log.lock().unwrap().contains(&"attach".to_string()));
}

#[test]
fn what_it_refuses() {
    type Change = fn(&Win, &mut Value);
    let cases: Vec<(&str, Faults, Change)> = vec![
        ("internal", Faults { internal: true, ..Default::default() }, |_, _| {}),
        ("internal", Faults { unknown: true, ..Default::default() }, |_, _| {}),
        ("arch", Faults { machine: 0xAA64, ..Default::default() }, |_, _| {}),
        ("edition", Faults::default(), |_, r| r["index"] = json!(3)),
        ("not_windows", Faults::default(), |w, r| r["file"] = json!(w.t.write("x.iso", &iso("X", &[("a", b"b")])))),
        ("not_windows", Faults::default(), |w, r| r["file"] = json!(w.t.write("x.bin", &common::content(3, 100_000)))),
        ("image_here", Faults::default(), |w, _| *w.disks.holds.lock().unwrap() = vec![(0, MIB)]),
        ("system_disk", Faults::default(), |w, _| w.disks.disk("t0").lock().unwrap().facts.system = true),
        ("read_only", Faults::default(), |w, _| w.disks.disk("t0").lock().unwrap().facts.read_only = true),
        ("size", Faults::default(), |w, r| {
            w.disks.add("t0", dirt(112 * MIB), 512);
            r["targets"] = json!([w.disks.request_disk("t0")]);
        }),
        ("unique", Faults::default(), |w, _| w.disks.disk("t0").lock().unwrap().facts.twin = true),
    ];
    for (id, fault, change) in cases {
        let w = Win::new(fault);
        let mut r = w.request();
        change(&w, &mut r);
        let plan = w.run(&r, &Default::default()).pop().unwrap();
        let failed: Vec<&str> = plan["checks"].as_array().unwrap_or_else(|| panic!("{id} {plan}")).iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap()).collect();
        assert!(failed.contains(&id) && plan["can_apply"] == false, "{id} {plan}");
        r["do"] = json!("apply");
        r["plan"] = plan["plan"].clone();
        let e = w.run(&r, &Default::default()).pop().unwrap();
        assert!(e["event"] == "error" && w.untouched() && w.log.lock().unwrap().is_empty() && w.said("dism.txt").is_empty(), "{id} {e}");
    }
    // Microsoft asks for 32 GB, but a smaller disk is permitted
    let w = Win::new(Faults::default());
    assert!(w.plan()["checks"].as_array().unwrap().iter().any(|c| c["id"] == "small" && c["status"] == "warn"));
}

#[test]
fn wrong_requests() {
    let w = Win::new(Faults::default());
    let more: BTreeMap<&str, Vec<Value>> = BTreeMap::from([
        ("index", vec![json!(0), json!(65), json!("1"), Value::Null, json!(-1)]),
        ("file", vec![json!("w.iso"), json!("\\\\.\\PhysicalDrive1"), json!("\\\\?\\C:\\a"), Value::Null]),
        ("targets", vec![json!([]), json!([w.disks.request_disk("t0"), w.disks.request_disk("t0")])]),
        ("label", vec![json!("x")]),
    ]);
    for (k, list) in more {
        for v in list {
            let mut r = w.request();
            r[k] = v;
            let e = w.run(&r, &Default::default()).pop().unwrap();
            assert!(e["event"] == "error" && e["code"] == "protocol", "{r} {e}");
        }
    }
    assert!(w.untouched());
}

#[test]
fn each_step_that_fails() {
    let run = |w: &Win| w.apply().pop().unwrap();
    // before the first write
    for fault in [Faults { no_attach: true, ..Default::default() }, Faults { other_image: true, ..Default::default() }] {
        let w = Win::new(fault);
        let e = run(&w);
        assert!(e["event"] == "error" && w.untouched(), "{e}");
    }
    // Windows doesn't show the partition, or doesn't format it, or it is too small
    for (fault, code) in [(Faults { no_volume: true, ..Default::default() }, "io"), (Faults { no_format: true, ..Default::default() }, "engine")] {
        let w = Win::new(fault);
        let e = run(&w);
        assert!(e["event"] == "error" && e["code"] == code && w.said("dism.txt").is_empty(), "{e}");
        assert!(w.log.lock().unwrap().contains(&"detach".to_string()));
    }
    // dism fails, makes no Windows folder, or fails at the settings
    for (work, calls) in [("echo Error: 5\r\necho Access is denied.\r\nexit /b 5", 1), ("exit /b 0", 1), ("mkdir \"%~dp0main\\Windows\\System32\"\r\nif exist \"%~dp0main\\san_policy.xml\" exit /b 7\r\nexit /b 0", 2)] {
        let w = Win::new(Faults::default());
        w.tool("dism", work);
        let e = run(&w);
        assert!(e["event"] == "error" && e["code"] == "engine" && e["message"].as_str().unwrap().contains("Windows isn't complete on the disk"), "{e}");
        assert!(w.said("dism.txt").len() == calls && w.said("bcdboot.txt").is_empty(), "{e}");
        if work.contains("denied") {
            assert!(e["message"].as_str().unwrap().contains("Access is denied"), "{e}");
        }
        // no letter stays
        let log = w.log.lock().unwrap().clone();
        assert!(log.contains(&"free Q:".to_string()) && log.contains(&"detach".to_string()), "{log:?}");
    }
    for work in ["exit /b 1", "exit /b 0"] {
        let w = Win::new(Faults::default());
        w.tool("bcdboot", work);
        let e = run(&w);
        assert!(e["event"] == "error" && e["code"] == "engine" && w.log.lock().unwrap().contains(&"free R:".to_string()), "{e}");
    }
    // a program that isn't there
    let w = Win::new(Faults::default());
    std::fs::remove_file(Installer::dism(&w)).unwrap();
    assert_eq!(run(&w)["code"], "engine");
}

#[test]
fn another_disk_during_the_work() {
    for at in ["format", "mount Q:"] {
        let w = Win::new(Faults { swap_at: at, ..Default::default() });
        let e = w.apply().pop().unwrap();
        assert_eq!(e["event"], "error", "{e}");
        assert!(w.said("bcdboot.txt").is_empty() && !w.log.lock().unwrap().contains(&"mount R:".to_string()), "{at} {e}");
        if at == "format" {
            assert!(w.said("dism.txt").is_empty(), "{e}");
        }
    }
    // at the open for writing
    let w = Win::new(Faults::default());
    *w.disks.swap.lock().unwrap() = Some("t0".into());
    let e = w.apply().pop().unwrap();
    assert!(e["code"] == "identity" && w.untouched() && !w.log.lock().unwrap().contains(&"format".to_string()), "{e}");
}

#[test]
fn a_changed_file_and_a_stop() {
    let w = Win::new(Faults::default());
    let mut r = w.request();
    r["plan"] = w.plan()["plan"].clone();
    r["do"] = json!("apply");
    w.t.write("w.iso", &disc());
    let mut d = disc();
    d.push(0);
    w.t.write("w.iso", &d);
    let e = w.run(&r, &Default::default()).pop().unwrap();
    assert!(e["code"] == "changed" && w.untouched(), "{e}");
    // a stop while dism works ends dism
    let w = Win::new(Faults::default());
    w.tool("dism", "echo [== 5.0%% ]\r\nping -n 30 127.0.0.1 >nul\r\nexit /b 0");
    let control = Arc::new(Control::default());
    let (stop, seen) = (control.clone(), w.t.0.join("dism.txt"));
    let t = std::thread::spawn(move || {
        for _ in 0..600 {
            if seen.exists() {
                break;
            }
            std::thread::sleep(Duration::from_millis(50));
        }
        stop.stop.store(true, std::sync::atomic::Ordering::Relaxed);
    });
    let from = std::time::Instant::now();
    let last = w.apply_with(&control).pop().unwrap();
    t.join().unwrap();
    assert!(last["event"] == "stopped" && w.said("bcdboot.txt").is_empty(), "{last}");
    assert!(from.elapsed() < Duration::from_secs(28));
}
