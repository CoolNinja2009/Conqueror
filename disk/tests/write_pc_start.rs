//! `start_entries` and `win_start` (write/pc_start.rs). The variables are in memory, the disks are in memory, and a script stands in
//! the place of bcdboot and bcdedit. No test writes a firmware variable, gives a drive letter or starts a program of Windows.
#![cfg(feature = "devtools")]
mod common;
mod write_common;

use std::any::Any;
use std::path::PathBuf;
use std::sync::{Arc, Mutex};

use conqueror_disk::dev::Dev;
use conqueror_disk::job::{Fail, Out};
use conqueror_disk::uefi::{self, Fake as Vars, HardDrive, LoadOption};
use conqueror_disk::write::dev::{Facts, Mount, Sys, WriteDev};
use conqueror_disk::write::pc_start::{Host, Mounted, Place, Volume, WinHost};
use conqueror_disk::write::{self, Control};
use serde_json::{json, Value};
use write_common::{Fake, Sink};

const GUID: &str = "11111111-2222-3333-4444-555555555555";

#[derive(Default)]
struct Win {
    volume: Mutex<Volume>,
    tools: Mutex<PathBuf>,
    /// "mount" and "unmount", in their sequence.
    letters: Arc<Mutex<Vec<&'static str>>>,
}

struct Letter(Arc<Mutex<Vec<&'static str>>>);
impl Mounted for Letter {
    fn letter(&self) -> &str {
        "Q:"
    }
}
impl Drop for Letter {
    fn drop(&mut self) {
        self.0.lock().unwrap().push("unmount");
    }
}

#[derive(Default)]
struct Pc {
    disks: Fake,
    vars: Vars,
    partitions: Vec<Place>,
    win: Option<Win>,
}

impl Sys for Pc {
    fn facts(&self, path: &str) -> Result<Facts, Fail> {
        self.disks.facts(path)
    }
    fn open(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
        self.disks.open(path, sector)
    }
    fn open_write(&self, _: &str, _: u32) -> Result<Box<dyn WriteDev>, Fail> {
        panic!("these operations write no sector");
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
    fn partitions(&self, guid: &[u8; 16]) -> Result<Vec<Place>, Fail> {
        assert_eq!(guid[0], 0x11);
        Ok(self.partitions.clone())
    }
    fn windows(&self) -> Option<&dyn WinHost> {
        self.win.as_ref().map(|w| w as &dyn WinHost)
    }
}

impl WinHost for Win {
    fn machine(&self) -> u16 {
        0x8664
    }
    fn volume(&self, _: &str, _: u64) -> Result<Option<Volume>, Fail> {
        Ok(Some(self.volume.lock().unwrap().clone()))
    }
    fn mount(&self, _: &Volume) -> Result<Box<dyn Mounted>, Fail> {
        self.letters.lock().unwrap().push("mount");
        Ok(Box::new(Letter(self.letters.clone())))
    }
    fn bcdboot(&self) -> PathBuf {
        self.tools.lock().unwrap().join("bcdboot.cmd")
    }
    fn bcdedit(&self) -> PathBuf {
        self.tools.lock().unwrap().join("bcdedit.cmd")
    }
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
    fn apply(&self, r: Value) -> Value {
        let plan = self.plan(r.clone());
        if plan["event"] != "plan" || plan["can_apply"] != true {
            return plan;
        }
        self.apply_of(r, &plan)
    }
    fn var(&self, name: &str) -> Option<Vec<u8>> {
        self.vars.0.lock().unwrap().vars.get(name).map(|v| v.data.clone())
    }
    fn all(&self) -> Vec<(String, Vec<u8>)> {
        self.vars.0.lock().unwrap().vars.iter().map(|(n, v)| (n.clone(), v.data.clone())).collect()
    }
    fn log(&self) -> Vec<String> {
        self.vars.0.lock().unwrap().log.iter().map(|(n, d)| if d.is_some() { n.clone() } else { format!("-{n}") }).collect()
    }
}

/// A folder of one test. It goes at the end.
struct Folder(PathBuf);
impl Folder {
    fn new(name: &str) -> Folder {
        let p = std::env::temp_dir().join(format!("cq-pcstart-{}-{name}", std::process::id()));
        let _ = std::fs::remove_dir_all(&p);
        std::fs::create_dir_all(&p).unwrap();
        Folder(p)
    }
    fn file(&self, name: &str) -> String {
        self.0.join(name).to_str().unwrap().to_string()
    }
}
impl Drop for Folder {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

fn entry(name: &str, active: bool) -> Vec<u8> {
    let drive = HardDrive { number: 1, start: 2048, size: 1000, signature: [7; 16], format: 2, signature_type: 2 };
    LoadOption { attributes: u32::from(active), description: name.into(), path: uefi::file_path(&drive, "\\EFI\\x\\a.efi"), optional: vec![1, 2, 3] }.build()
}

fn order(list: &[u16]) -> Vec<u8> {
    list.iter().flat_map(|n| n.to_le_bytes()).collect()
}

/// Three entries. 0 started the PC.
fn pc() -> Pc {
    let pc = Pc { partitions: vec![Place { number: 1, start: 2048, sectors: 204800, esp: true }], ..Default::default() };
    pc.vars.put("Boot0000", entry("Windows", true));
    pc.vars.put("Boot0001", entry("Linux", true));
    pc.vars.put("Boot0002", entry("Old", false));
    pc.vars.put("BootOrder", order(&[0, 1, 2]));
    pc.vars.put("BootCurrent", order(&[0]));
    pc.vars.put("Timeout", order(&[2]));
    pc
}

fn change(c: Value, undo: &str) -> Value {
    json!({"op": "start_entries", "change": c, "undo": undo})
}

fn check_ids(plan: &Value) -> Vec<String> {
    plan["checks"].as_array().unwrap().iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap().to_string()).collect()
}

#[test]
fn each_change_writes_and_the_saved_file_takes_it_back() {
    let changes = [
        json!({"order": [1, 0, 2]}),
        json!({"next": 1}),
        json!({"active": [1, false]}),
        json!({"active": [2, true]}),
        json!({"rename": [1, "My Linux"]}),
        json!({"remove": 1}),
        json!({"add": {"name": "New", "partition": GUID, "file": "\\EFI\\new\\boot.efi"}}),
    ];
    let folder = Folder::new("each");
    for (i, c) in changes.iter().enumerate() {
        let pc = pc();
        let before = pc.all();
        let undo = folder.file(&format!("undo{i}.json"));
        let done = pc.apply(change(c.clone(), &undo));
        assert_eq!(done["event"], "done", "{c}: {done}");
        assert_ne!(pc.all(), before, "{c}");
        assert!(done["written"].as_u64().unwrap() >= 1);
        let back = pc.apply(json!({"op": "start_entries", "restore": undo}));
        assert_eq!(back["event"], "done", "{c}: {back}");
        assert_eq!(pc.all(), before, "{c}");
    }
}

#[test]
fn what_each_change_writes() {
    let folder = Folder::new("writes");
    let one = |c: Value, name: &str| {
        let pc = pc();
        let done = pc.apply(change(c, &folder.file(name)));
        assert_eq!(done["event"], "done", "{done}");
        pc
    };
    let p = one(json!({"next": 1}), "a");
    assert_eq!((p.var("BootNext"), p.log()), (Some(order(&[1])), vec!["BootNext".to_string()]));
    let p = one(json!({"active": [1, false]}), "b");
    assert_eq!(p.var("Boot0001"), Some(entry("Linux", false)));
    // the path and the optional data stay byte for byte
    let p = one(json!({"rename": [1, "My Linux"]}), "c");
    assert_eq!(p.var("Boot0001"), Some(entry("My Linux", true)));
    // the order first, then the entry
    let p = one(json!({"remove": 1}), "d");
    assert_eq!(p.log(), ["BootOrder", "-Boot0001"]);
    assert_eq!(p.var("BootOrder"), Some(order(&[0, 2])));
    // the entry first, then the order, at its end
    let p = one(json!({"add": {"name": "New", "partition": GUID, "file": "\\EFI\\new\\boot.efi"}}), "e");
    assert_eq!(p.log(), ["Boot0003", "BootOrder"]);
    assert_eq!(p.var("BootOrder"), Some(order(&[0, 1, 2, 3])));
    let o = LoadOption::parse(&p.var("Boot0003").unwrap()).unwrap();
    assert_eq!((o.attributes, o.description.as_str(), o.file().as_deref()), (1, "New", Some("\\EFI\\new\\boot.efi")));
    let drive = o.hard_drive().unwrap();
    assert_eq!((drive.number, drive.start, drive.size, drive.format, drive.signature_type), (1, 2048, 204800, 2, 2));
    assert_eq!(o.partition().as_deref(), Some(GUID));
}

#[test]
fn the_plan_shows_the_entries_after_the_change_and_writes_nothing() {
    let pc = pc();
    let folder = Folder::new("plan");
    let plan = pc.plan(change(json!({"order": [2, 0, 1]}), &folder.file("u")));
    assert_eq!((&plan["event"], &plan["op"], &plan["can_apply"], &plan["loses_data"]), (&json!("plan"), &json!("start_entries"), &json!(true), &json!(false)));
    assert_eq!(plan["order"], json!([2, 0, 1]));
    assert_eq!(plan["entries"][0]["name"], "Old");
    assert_eq!(plan["steps"], json!([{"n": 1, "kind": "variable", "name": "BootOrder", "remove": false}]));
    assert!(pc.log().is_empty());
    assert!(!folder.0.join("u").exists());
}

#[test]
fn the_entry_that_started_the_pc_stays() {
    let folder = Folder::new("current");
    for (c, id) in [
        (json!({"remove": 0}), "current"),
        (json!({"active": [0, false]}), "current"),
        (json!({"order": [1, 2]}), "current"),
        (json!({"remove": 7}), "exists"),
        (json!({"next": 7}), "exists"),
        (json!({"order": [0, 0, 1]}), "order"),
        (json!({"order": [0, 1, 9]}), "exists"),
    ] {
        let pc = pc();
        let plan = pc.plan(change(c.clone(), &folder.file("u")));
        assert!(check_ids(&plan).contains(&id.to_string()), "{c}: {plan}");
        let done = pc.apply_of(change(c.clone(), &folder.file("u")), &plan);
        assert_eq!(done["code"], "check", "{c}");
        assert!(pc.log().is_empty());
    }
    // without BootCurrent nobody knows what must stay
    let pc = pc();
    pc.vars.0.lock().unwrap().vars.remove("BootCurrent");
    let plan = pc.plan(change(json!({"remove": 1}), &folder.file("u")));
    assert_eq!(check_ids(&plan), ["current"]);
}

#[test]
fn one_active_entry_stays_and_damage_refuses() {
    let folder = Folder::new("damage");
    let u = folder.file("u");
    let pc = pc();
    pc.vars.put("BootCurrent", order(&[9]));
    pc.vars.put("Boot0001", entry("Linux", false));
    assert_eq!(check_ids(&pc.plan(change(json!({"remove": 0}), &u))), ["active"]);
    assert_eq!(check_ids(&pc.plan(change(json!({"active": [0, false]}), &u))), ["active"]);
    pc.vars.put("Boot0001", vec![1, 0]);
    assert_eq!(check_ids(&pc.plan(change(json!({"rename": [1, "x"]}), &u))), ["damaged"]);
    // a damaged entry can go
    assert_eq!(pc.plan(change(json!({"remove": 1}), &u))["can_apply"], true);
    pc.vars.put("BootOrder", vec![0, 0, 1]);
    assert_eq!(check_ids(&pc.plan(change(json!({"order": [0]}), &u))), ["damaged"]);
    assert_eq!(check_ids(&pc.plan(change(json!({"remove": 2}), &u))), ["damaged"]);
}

#[test]
fn a_change_between_plan_and_apply_refuses() {
    let folder = Folder::new("changed");
    let pc = pc();
    let r = change(json!({"next": 1}), &folder.file("u"));
    let plan = pc.plan(r.clone());
    pc.vars.put("Timeout", order(&[9]));
    let done = pc.apply_of(r, &plan);
    assert_eq!(done["code"], "changed", "{done}");
    assert!(pc.log().is_empty() && !folder.0.join("u").exists());
}

#[test]
fn a_file_that_is_there_stops_the_job_before_the_first_write() {
    let folder = Folder::new("there");
    std::fs::write(folder.0.join("u"), "old").unwrap();
    let pc = pc();
    let done = pc.apply(change(json!({"next": 1}), &folder.file("u")));
    assert_eq!(done["code"], "io", "{done}");
    assert!(pc.log().is_empty());
    assert_eq!(std::fs::read(folder.0.join("u")).unwrap(), b"old");
}

#[test]
fn each_write_is_read_back() {
    let folder = Folder::new("back");
    let pc = pc();
    pc.vars.0.lock().unwrap().ignores = vec!["BootOrder".into()];
    let u = folder.file("u");
    let done = pc.apply(change(json!({"order": [1, 0, 2]}), &u));
    assert_eq!(done["code"], "verify", "{done}");
    assert!(done["message"].as_str().unwrap().contains(&u), "{done}");
}

/// The power goes after each count of writes: each entry that the order names is there, and the current entry is in it.
#[test]
fn a_loss_of_power_keeps_the_order_true() {
    let folder = Folder::new("power");
    let changes = [json!({"remove": 1}), json!({"add": {"name": "New", "partition": GUID, "file": "\\EFI\\a.efi"}})];
    for (i, c) in changes.iter().enumerate() {
        for after in 0..3 {
            let pc = pc();
            pc.vars.put("BootNext", order(&[1]));
            let u = folder.file(&format!("u{i}{after}"));
            let restore = folder.file(&format!("r{i}{after}"));
            let before = pc.all();
            pc.vars.0.lock().unwrap().fail_after = Some(after);
            let done = pc.apply(change(c.clone(), &u));
            assert!(done["event"] == "done" || done["code"] == "io", "{done}");
            for n in pc.var("BootOrder").unwrap().chunks(2) {
                let name = uefi::boot_name(u16::from_le_bytes([n[0], n[1]]));
                assert!(pc.var(&name).is_some(), "{c}, {after}: the order names {name}");
            }
            assert!(pc.var("BootOrder").unwrap().chunks(2).any(|n| n == [0, 0]));
            // the file takes each half change back
            pc.vars.0.lock().unwrap().fail_after = None;
            if std::path::Path::new(&u).exists() {
                let back = pc.apply(json!({"op": "start_entries", "restore": u, "undo": restore}));
                assert_eq!(back["event"], "done", "{back}");
                assert_eq!(pc.all(), before, "{c}, {after}");
            }
        }
    }
}

#[test]
fn a_restore_keeps_what_changed_later_and_refuses_bad_files() {
    let folder = Folder::new("restore");
    let u = folder.file("u");
    let first = pc();
    assert_eq!(first.apply(change(json!({"add": {"name": "New", "partition": GUID, "file": "\\EFI\\a.efi"}}), &u))["event"], "done");
    // another program took the number of the new entry: it stays
    first.vars.put("Boot0003", entry("Another", true));
    assert_eq!(first.apply(json!({"op": "start_entries", "restore": u}))["event"], "done");
    assert_eq!(first.var("Boot0003"), Some(entry("Another", true)));
    assert_eq!(first.var("BootOrder"), Some(order(&[0, 1, 2])));

    // the new entry started the PC: it stays
    let second = pc();
    let w = folder.file("w");
    assert_eq!(second.apply(change(json!({"add": {"name": "New", "partition": GUID, "file": "\\EFI\\a.efi"}}), &w))["event"], "done");
    second.vars.put("BootCurrent", order(&[3]));
    assert_eq!(check_ids(&second.plan(json!({"op": "start_entries", "restore": w}))), ["current"]);

    for text in ["{}", "no", r#"{"conqueror":"start_entries","v":1,"variables":[{"name":"SecureBoot","attributes":7,"data":"00"}],"made":[]}"#,
        r#"{"conqueror":"start_entries","v":1,"variables":[{"name":"Timeout","attributes":39,"data":"00"}],"made":[]}"#,
        r#"{"conqueror":"start_entries","v":1,"variables":[],"made":[{"name":"PK","data":"00"}]}"#]
    {
        std::fs::write(folder.0.join("bad"), text).unwrap();
        assert_eq!(first.plan(json!({"op": "start_entries", "restore": folder.file("bad")}))["code"], "format", "{text}");
    }
}

#[test]
fn a_new_entry_needs_one_partition() {
    let folder = Folder::new("add");
    let r = change(json!({"add": {"name": "New", "partition": GUID, "file": "\\EFI\\a.efi"}}), &folder.file("u"));
    let mut p = pc();
    p.partitions = Vec::new();
    assert_eq!(check_ids(&p.plan(r.clone())), ["partition"]);
    p.partitions = vec![Place { number: 1, start: 2048, sectors: 10, esp: true }; 2];
    assert_eq!(check_ids(&p.plan(r.clone())), ["twin"]);
}

#[test]
fn bios_and_wrong_requests() {
    let p = pc();
    let u = "C:\\u.json";
    let u = if cfg!(windows) { u } else { "/tmp/u.json" };
    for bad in [
        json!({"op": "start_entries"}),
        json!({"op": "start_entries", "change": {"next": 1}}),
        json!({"op": "start_entries", "change": {"next": 1}, "undo": "u.json"}),
        json!({"op": "start_entries", "change": {"next": 1}, "undo": u, "restore": u}),
        json!({"op": "start_entries", "change": {"next": 1, "remove": 1}, "undo": u}),
        json!({"op": "start_entries", "change": {"next": 65536}, "undo": u}),
        json!({"op": "start_entries", "change": {"rename": [1, ""]}, "undo": u}),
        json!({"op": "start_entries", "change": {"rename": [1, "a\nb"]}, "undo": u}),
        json!({"op": "start_entries", "change": {"add": {"name": "n", "partition": GUID, "file": "\\Windows\\a.efi"}}, "undo": u}),
        json!({"op": "start_entries", "change": {"add": {"name": "n", "partition": GUID, "file": "\\EFI\\..\\a.efi"}}, "undo": u}),
        json!({"op": "start_entries", "change": {"add": {"name": "n", "partition": "x", "file": "\\EFI\\a.efi"}}, "undo": u}),
        json!({"op": "start_entries", "change": {"next": 1}, "undo": u, "targets": []}),
    ] {
        assert_eq!(p.plan(bad.clone())["code"], "protocol", "{bad}");
    }
    p.vars.0.lock().unwrap().bios = true;
    assert_eq!(p.plan(change(json!({"next": 1}), u))["code"], "unsupported");
    // a system without these operations, as the test files of a devtools build
    let other = Fake::default();
    let answer = other.run(&json!({"v": 1, "do": "plan", "op": "start_entries", "change": {"next": 1}, "undo": u}));
    assert_eq!(answer.last().unwrap()["code"], "unsupported");
}

/// The session of Linux (write/session.rs): `write_plan` and `write_apply` of `start_entries`, which has no disk.
mod session {
    use super::*;
    use conqueror_disk::write::session::{serve, Area, Found, Host as SessionHost};
    use std::io::Read;

    struct Lines(Arc<Pc>);
    impl SessionHost for Lines {
        fn sys(&self, _: u32) -> Arc<dyn Sys + Send + Sync> {
            self.0.clone()
        }
        fn disks(&self) -> Result<Vec<Found>, Fail> {
            panic!("no disk");
        }
        fn hold(&self, _: &str) -> Result<Box<dyn Any + Send>, Fail> {
            panic!("no disk");
        }
        fn stuck(&self, _: &str, _: &Area) -> Result<Vec<String>, Fail> {
            panic!("no disk");
        }
        fn release(&self, _: &str, _: &Area) -> Result<(), Fail> {
            panic!("no disk");
        }
        fn lock(&self) -> Result<Box<dyn Any + Send>, Fail> {
            Ok(Box::new(()))
        }
        fn grow(&self, _: &str, _: u64, _: u64) -> Result<(), Fail> {
            panic!("no disk");
        }
    }

    /// The input of the program: each line comes after the answer of the one before it.
    struct Input {
        lines: Vec<String>,
        given: usize,
        sink: Sink,
    }
    impl Read for Input {
        fn read(&mut self, b: &mut [u8]) -> std::io::Result<usize> {
            let answers = || String::from_utf8_lossy(&self.sink.0.lock().unwrap()).lines().filter(|l| l.contains("\"id\":")).count();
            for _ in 0..3000 {
                if answers() >= self.given {
                    break;
                }
                std::thread::sleep(std::time::Duration::from_millis(10));
            }
            let Some(line) = self.lines.get(self.given) else { return Ok(0) };
            assert!(line.len() < b.len());
            b[..line.len()].copy_from_slice(line.as_bytes());
            self.given += 1;
            Ok(line.len())
        }
    }

    #[test]
    fn a_plan_and_an_apply() {
        let folder = Folder::new("session");
        let pc = Arc::new(pc());
        let sink = Sink::default();
        let line = |id: u32, op: &str, args: Value| format!("{}\n", json!({"v": 1, "id": id, "req": "read", "op": op, "args": args}));
        let input = Input {
            lines: vec![
                line(1, "write_plan", change(json!({"next": 1}), &folder.file("u"))),
                line(2, "write_apply", json!({"write": 1})),
                line(3, "write_plan", json!({"op": "start_entries", "change": {"next": 1}, "undo": folder.file("v"), "targets": []})),
                line(4, "write_plan", json!({"op": "win_start", "windows": "D:\\Windows"})),
            ],
            given: 0,
            sink: sink.clone(),
        };
        serve(input, Arc::new(Mutex::new(Box::new(sink.clone()))), Arc::new(Lines(pc.clone())));
        let text = String::from_utf8(sink.0.lock().unwrap().clone()).unwrap();
        let answers: Vec<Value> = text.lines().skip(1).map(|l| serde_json::from_str(l).unwrap()).collect();
        assert_eq!((&answers[0]["event"], &answers[0]["can_apply"], &answers[0]["plan"]["op"]), (&json!("done"), &json!(true), &json!("start_entries")), "{text}");
        assert_eq!((&answers[1]["event"], &answers[1]["result"]["written"]), (&json!("done"), &json!(1)), "{text}");
        assert_eq!(answers[2]["code"], "protocol", "{text}");
        assert_eq!(answers[3]["code"], "unsupported", "{text}");
        assert_eq!(pc.var("BootNext"), Some(order(&[1])));
    }
}

#[cfg(windows)]
mod windows {
    use super::*;
    use std::fs;

    const MIB: u64 = 1 << 20;

    fn pe(machine: u16) -> Vec<u8> {
        let mut b = vec![0u8; 256];
        b[..2].copy_from_slice(b"MZ");
        b[0x3C] = 128;
        b[128..132].copy_from_slice(b"PE\0\0");
        b[132..134].copy_from_slice(&machine.to_le_bytes());
        b
    }

    /// A PC with a Windows folder, a disk with one partition, a volume and the two scripts.
    fn setup(name: &str) -> (Folder, Pc, Value) {
        let f = Folder::new(name);
        for d in ["Windows\\System32", "esp\\EFI\\Microsoft\\Boot\\Fonts", "tools"] {
            fs::create_dir_all(f.0.join(d)).unwrap();
        }
        fs::write(f.0.join("Windows\\System32\\winload.efi"), pe(0x8664)).unwrap();
        fs::write(f.0.join("Windows\\System32\\winload.exe"), pe(0x8664)).unwrap();
        fs::write(f.0.join("esp\\EFI\\Microsoft\\Boot\\BCD"), "store").unwrap();
        fs::write(f.0.join("esp\\EFI\\Microsoft\\Boot\\Fonts\\a.ttf"), "font").unwrap();
        fs::write(f.0.join("tools\\bcdboot.cmd"), "@echo %* >> \"%~dp0log.txt\"\r\n@exit /b 0\r\n").unwrap();
        fs::write(f.0.join("tools\\bcdedit.cmd"), "@echo saved > \"%~2\"\r\n@echo %* >> \"%~dp0log.txt\"\r\n").unwrap();
        let mut pc = Pc::default();
        pc.disks.add("A", write_common::gpt_disk(64, 512, &[(1, 32, &[])]), 512);
        let volume = Volume { root: format!("{}\\", f.file("esp")), fs: "FAT32".into(), free: 100 * MIB, letter: None };
        pc.win = Some(Win { volume: Mutex::new(volume), tools: Mutex::new(f.0.join("tools")), ..Default::default() });
        let r = json!({"op": "win_start", "windows": f.file("Windows"), "firmware": "UEFI", "targets": [pc.disks.request_disk("A")],
            "number": 1, "start": MIB, "undo": f.file("copy")});
        (f, pc, r)
    }

    /// bcdboot also writes the file that a PC starts without an entry. It can be the start file of another system.
    #[test]
    fn the_copy_has_the_start_file_without_an_entry() {
        let (f, pc, r) = setup("fallback");
        fs::create_dir_all(f.0.join("esp\\EFI\\Boot")).unwrap();
        fs::write(f.0.join("esp\\EFI\\Boot\\bootx64.efi"), "shim of Linux").unwrap();
        let done = pc.apply(r);
        assert_eq!(done["event"], "done", "{done}");
        assert_eq!(fs::read(f.0.join("copy\\EFI\\Boot\\bootx64.efi")).unwrap(), b"shim of Linux");
    }

    fn said(f: &Folder) -> String {
        fs::read_to_string(f.0.join("tools\\log.txt")).unwrap_or_default()
    }
    fn letters(pc: &Pc) -> Vec<&'static str> {
        pc.win.as_ref().unwrap().letters.lock().unwrap().clone()
    }

    #[test]
    fn the_old_files_then_bcdboot_with_a_letter_for_that_time() {
        let (f, pc, r) = setup("run");
        let plan = pc.plan(r.clone());
        assert_eq!((&plan["event"], &plan["can_apply"]), (&json!("plan"), &json!(true)), "{plan}");
        assert!(letters(&pc).is_empty() && said(&f).is_empty() && !f.0.join("copy").exists());
        let done = pc.apply_of(r, &plan);
        assert_eq!(done["event"], "done", "{done}");
        assert_eq!(fs::read(f.0.join("copy\\EFI\\Microsoft\\Boot\\BCD")).unwrap(), b"store");
        assert_eq!(fs::read(f.0.join("copy\\EFI\\Microsoft\\Boot\\Fonts\\a.ttf")).unwrap(), b"font");
        assert!(said(&f).contains("/s Q: /f UEFI") && said(&f).contains(&f.file("Windows")), "{}", said(&f));
        assert_eq!(letters(&pc), ["mount", "unmount"]);
    }

    #[test]
    fn the_letter_goes_after_a_failure_and_a_letter_that_is_there_stays() {
        let (f, pc, r) = setup("fail");
        fs::write(f.0.join("tools\\bcdboot.cmd"), "@echo Failure when attempting to copy boot files.\r\n@exit /b 15\r\n").unwrap();
        let done = pc.apply(r.clone());
        assert_eq!(done["code"], "engine", "{done}");
        let m = done["message"].as_str().unwrap();
        assert!(m.contains("15") && m.contains("Failure when") && m.contains(&f.file("copy")), "{m}");
        assert_eq!(letters(&pc), ["mount", "unmount"]);

        let (f, pc, r) = setup("letter");
        pc.win.as_ref().unwrap().volume.lock().unwrap().letter = Some("S:".into());
        assert_eq!(pc.apply(r)["event"], "done");
        assert!(said(&f).contains("/s S:"));
        assert!(letters(&pc).is_empty());
    }

    #[test]
    fn a_store_that_is_open_comes_from_bcdedit() {
        use std::os::windows::fs::OpenOptionsExt;
        let (f, pc, r) = setup("open");
        let open = fs::OpenOptions::new().read(true).share_mode(0).open(f.0.join("esp\\EFI\\Microsoft\\Boot\\BCD")).unwrap();
        let done = pc.apply(r);
        drop(open);
        assert_eq!(done["event"], "done", "{done}");
        assert!(said(&f).contains("/export"));
        assert!(fs::read_to_string(f.0.join("copy\\BCD")).unwrap().contains("saved"));
    }

    #[test]
    fn the_checks_of_the_plan() {
        let (f, mut pc, r) = setup("checks");
        let with = |key: &str, v: Value| {
            let mut x = r.clone();
            x[key] = v;
            x
        };
        let set = |pc: &Pc, fs_name: &str, free: u64| {
            let mut v = pc.win.as_ref().unwrap().volume.lock().unwrap();
            v.fs = fs_name.into();
            v.free = free;
        };
        set(&pc, "NTFS", 100 * MIB);
        assert_eq!(check_ids(&pc.plan(r.clone())), ["format"]);
        set(&pc, "FAT32", MIB);
        assert_eq!(check_ids(&pc.plan(r.clone())), ["space"]);
        set(&pc, "", 0);
        assert_eq!(check_ids(&pc.plan(r.clone())), ["volume"]);
        set(&pc, "FAT32", 100 * MIB);
        // a GPT disk has no active partition
        assert_eq!(check_ids(&pc.plan(with("firmware", json!("BIOS")))), ["active"]);
        assert_eq!(check_ids(&pc.plan(with("firmware", json!("ALL")))), ["active"]);
        assert_eq!(check_ids(&pc.plan(with("windows", json!(f.file("tools"))))), ["windows"]);
        assert_eq!(check_ids(&pc.plan(with("undo", json!(f.file("tools"))))), ["copy"]);
        assert_eq!(pc.plan(with("start", json!(2 * MIB)))["code"], "identity");
        fs::write(f.0.join("Windows\\System32\\winload.efi"), pe(0xAA64)).unwrap();
        assert_eq!(check_ids(&pc.plan(r.clone())), ["arch"]);
        assert_eq!(pc.apply(r.clone())["can_apply"], false);
        assert!(said(&f).is_empty());

        for bad in [with("windows", json!("\\\\server\\Windows")), with("windows", json!("D:")), with("windows", json!("D:\\a\\..\\Windows")), with("firmware", json!("uefi")), with("undo", json!("x"))] {
            assert_eq!(pc.plan(bad.clone())["code"], "protocol", "{bad}");
        }
        pc.win = None;
        assert_eq!(pc.plan(r)["code"], "unsupported");
    }

    #[test]
    fn bios_on_an_mbr_disk() {
        let (f, mut pc, mut r) = setup("bios");
        let mut mbr = vec![0u8; 64 << 20];
        mbr[440..444].copy_from_slice(&[1, 2, 3, 4]);
        let e = &mut mbr[446..462];
        e[0] = 0x80;
        e[4] = 7;
        e[8..12].copy_from_slice(&2048u32.to_le_bytes());
        e[12..16].copy_from_slice(&65536u32.to_le_bytes());
        mbr[510..512].copy_from_slice(&[0x55, 0xAA]);
        pc.disks = Fake::default();
        pc.disks.add("A", mbr, 512);
        r["targets"] = json!([pc.disks.request_disk("A")]);
        r["firmware"] = json!("BIOS");
        pc.win.as_ref().unwrap().volume.lock().unwrap().fs = "NTFS".into();
        fs::create_dir(f.0.join("esp\\Boot")).unwrap();
        fs::write(f.0.join("esp\\bootmgr"), "mgr").unwrap();
        let done = pc.apply(r);
        assert_eq!(done["event"], "done", "{done}");
        assert_eq!(fs::read(f.0.join("copy\\bootmgr")).unwrap(), b"mgr");
        assert!(!f.0.join("copy\\EFI").exists());
        assert!(said(&f).contains("/f BIOS"));
    }
}

/// A new order without one active entry leaves the PC without a start.
#[test]
fn an_order_has_an_active_entry() {
    let folder = Folder::new("order");
    let u = folder.file("u");
    // the PC started from a stick, or its firmware doesn't tell
    for current in [Some(order(&[9])), None] {
        let pc = pc();
        match current {
            Some(c) => pc.vars.put("BootCurrent", c),
            None => _ = pc.vars.0.lock().unwrap().vars.remove("BootCurrent"),
        }
        for list in [json!([]), json!([2])] {
            let plan = pc.plan(change(json!({"order": list}), &u));
            assert_eq!(check_ids(&plan), ["active"], "{plan}");
        }
        assert_eq!(pc.plan(change(json!({"order": [1, 2]}), &u))["can_apply"], true);
    }
}

/// A saved file is older than a new installation, or it is from another PC. The entry that started the PC stays in the order, and active.
#[test]
fn a_restore_never_locks_the_running_system_out() {
    let folder = Folder::new("old-file");
    let u = folder.file("u");
    assert_eq!(pc().apply(change(json!({"next": 1}), &u))["event"], "done");
    let back = json!({"op": "start_entries", "restore": u});
    // Windows made a new entry for itself after the file
    let new = pc();
    new.vars.put("Boot0005", entry("Windows", true));
    new.vars.put("BootOrder", order(&[5, 1]));
    new.vars.put("BootCurrent", order(&[5]));
    let plan = new.plan(back.clone());
    assert_eq!(check_ids(&plan), ["current"], "{plan}");
    // the file has the entry of the running system as not active
    let off = pc();
    off.vars.put("Boot0002", entry("Old", true));
    off.vars.put("BootCurrent", order(&[2]));
    let plan = off.plan(back);
    assert_eq!(check_ids(&plan), ["current"], "{plan}");
}
