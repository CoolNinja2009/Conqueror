//! `pool_state`, `pool_plan` and `pool_apply` (write/pools/): RAID, LVM, Btrfs, ZFS and folders. The disks are in memory, and the Linux of the
//! tests is a list of files and answers. It writes down each program that would change something.
#![cfg(feature = "write")]
mod common;
mod write_common;

use std::any::Any;
use std::collections::{BTreeMap, BTreeSet};
use std::io::{Read, Write};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use conqueror_disk::job::{Fail, Out};
use conqueror_disk::write::dev::Sys;
use conqueror_disk::write::pools::{Ran, System};
use conqueror_disk::write::session::{serve, Area, Found, Host};
use serde_json::{json, Value};
use write_common::*;

const GIB: u64 = 1 << 30;
const ARRAY: &str = "0a1b2c3d:11111111:22222222:33333333";
const GROUP: &str = "GrOuPa-0abc-1def-2ghi-3jkl-4mno-5pqrst";
const DATA: &str = "VoLuMe-0abc-1def-2ghi-3jkl-4mno-data00";
const SNAP: &str = "VoLuMe-0abc-1def-2ghi-3jkl-4mno-snap00";
const FS: &str = "8e2f0c1a-1111-2222-3333-0123456789ab";
const SUB: &str = "9e2f0c1a-1111-2222-3333-0123456789ab";

#[derive(Default)]
struct Linux {
    files: Mutex<BTreeMap<String, String>>,
    /// A path in /dev and its name.
    class: Mutex<BTreeMap<String, String>>,
    points: Mutex<BTreeMap<String, Vec<String>>>,
    /// The answer of a program: the start of its line, and the end of it.
    answers: Mutex<Vec<(String, Ran)>>,
    missing: Mutex<BTreeSet<String>>,
    /// All that changes something, in its order.
    did: Mutex<Vec<String>>,
    /// The change that fails: the start of its line.
    fails: Mutex<String>,
    /// A test that holds it stops each program at its start.
    wait: Mutex<()>,
}
impl Linux {
    fn file(&self, path: &str, text: &str) {
        self.files.lock().unwrap().insert(path.into(), text.into());
    }
    fn say(&self, line: &str, out: &str) {
        self.end(line, 0, out);
    }
    fn end(&self, line: &str, code: i32, out: &str) {
        let mut a = self.answers.lock().unwrap();
        a.retain(|x| x.0 != line);
        a.push((line.into(), Ran { code, out: out.into(), err: String::new() }));
    }
    fn node(&self, path: &str, name: &str) {
        self.class.lock().unwrap().insert(path.into(), name.into());
    }
    fn mount(&self, name: &str, points: &[&str]) {
        self.points.lock().unwrap().insert(name.into(), points.iter().map(|p| p.to_string()).collect());
    }
    fn change(&self, line: String) -> Result<(), Fail> {
        let fails = self.fails.lock().unwrap().clone();
        let bad = !fails.is_empty() && line.starts_with(&fails);
        self.did.lock().unwrap().push(line);
        if bad { Err(Fail::new("locked", "It failed.")) } else { Ok(()) }
    }
    fn did(&self) -> Vec<String> {
        std::mem::take(&mut *self.did.lock().unwrap())
    }
}
fn only_reads(l: &str) -> bool {
    let list = ["blkid ", "vgs ", "pvs ", "lvs ", "mdadm --detail", "btrfs subvolume list", "btrfs subvolume get-default", "btrfs scrub status", "btrfs balance status", "btrfs filesystem show", "zpool list", "zpool status", "resize2fs -P", "dumpe2fs -h", "udevadm "];
    list.iter().any(|p| l.starts_with(p))
}
impl System for Linux {
    fn have(&self, program: &str) -> bool {
        !self.missing.lock().unwrap().contains(program)
    }
    fn run(&self, program: &str, args: &[&str]) -> Result<Ran, Fail> {
        let line = format!("{program} {}", args.join(" "));
        drop(self.wait.lock().unwrap());
        if !only_reads(&line) {
            return Ok(match self.change(line) {
                Ok(()) => Ran::default(),
                Err(_) => Ran { code: 9, out: String::new(), err: "The reason.\n".into() },
            });
        }
        let a = self.answers.lock().unwrap();
        let hit = a.iter().filter(|x| line.starts_with(&x.0)).max_by_key(|x| x.0.len());
        // blkid: nothing is on the device
        Ok(hit.map_or(Ran { code: if program == "blkid" { 2 } else { 0 }, ..Default::default() }, |x| x.1.clone()))
    }
    fn read(&self, path: &str) -> Option<String> {
        self.files.lock().unwrap().get(path).cloned()
    }
    fn list(&self, folder: &str) -> Vec<String> {
        let head = format!("{folder}/");
        let all: BTreeSet<String> = self.files.lock().unwrap().keys().filter_map(|k| k.strip_prefix(&head)).filter_map(|r| r.split('/').next()).map(str::to_string).collect();
        all.into_iter().collect()
    }
    fn class(&self, path: &str) -> Option<String> {
        self.class.lock().unwrap().get(path).cloned()
    }
    fn points(&self, name: &str) -> Result<Vec<String>, Fail> {
        Ok(self.points.lock().unwrap().get(name).cloned().unwrap_or_default())
    }
    fn of_the_system(&self, point: &str) -> bool {
        ["/", "/home", "/boot", "swap"].contains(&point)
    }
    fn unmount(&self, point: &str) -> Result<(), Fail> {
        self.change(format!("umount {point}"))
    }
    fn empty_folder(&self, path: &str) -> Result<(u32, u32), Fail> {
        if path.contains("full") { Err(Fail::new("folder", "The folder isn't empty.")) } else { Ok((1000, 100)) }
    }
    fn replace_fstab(&self, old: &str, new: &str) -> Result<String, Fail> {
        assert_eq!(self.read("/etc/fstab").as_deref(), Some(old));
        if new.len() < old.len() && self.read("/stuck").is_some() {
            return Err(Fail::new("io", "The disk is full."));
        }
        self.change("fstab".into())?;
        self.file("/etc/fstab", new);
        Ok("/etc/fstab.conqueror-1".into())
    }
    fn mount_private(&self, device: &str, subvolume: u64) -> Result<String, Fail> {
        self.change(format!("private {device} {subvolume}"))?;
        Ok("/run/x".into())
    }
    fn unmount_private(&self, folder: &str) -> Result<(), Fail> {
        self.change(format!("private end {folder}"))
    }
    fn free_name(&self, _: &str, _: Option<&str>, name: &str) -> Result<(), Fail> {
        if name == "there" { Err(Fail::new("name", "This name is there already.")) } else { Ok(()) }
    }
}

struct Pc {
    fake: Fake,
    linux: Arc<Linux>,
    stuck: Mutex<Vec<String>>,
    stamp: Mutex<u32>,
    battery: Mutex<Option<u32>>,
    no_pools: bool,
}
impl Host for Pc {
    fn sys(&self, _: u32) -> Arc<dyn Sys + Send + Sync> {
        Arc::new(self.fake.clone())
    }
    fn disks(&self) -> Result<Vec<Found>, Fail> {
        let all = self.fake.disks.lock().unwrap();
        Ok(all.iter().map(|(path, d)| (path, d.lock().unwrap())).map(|(path, d)| Found { path: path.clone(), serials: d.facts.serials.clone(), size: d.facts.size }).collect())
    }
    fn stamp(&self, _: &str) -> String {
        self.stamp.lock().unwrap().to_string()
    }
    fn hold(&self, _: &str) -> Result<Box<dyn Any + Send>, Fail> {
        Ok(Box::new(()))
    }
    fn stuck(&self, _: &str, _: &Area) -> Result<Vec<String>, Fail> {
        Ok(self.stuck.lock().unwrap().clone())
    }
    fn release(&self, path: &str, area: &Area) -> Result<(), Fail> {
        self.linux.change(format!("release {path}{}", if *area == Area::Disk { "" } else { " part" }))
    }
    fn lock(&self) -> Result<Box<dyn Any + Send>, Fail> {
        Ok(Box::new(()))
    }
    fn battery(&self) -> Option<u32> {
        *self.battery.lock().unwrap()
    }
    fn grow(&self, _: &str, _: u64, _: u64) -> Result<(), Fail> {
        unreachable!()
    }
    fn pools(&self) -> Option<Arc<dyn System>> {
        if self.no_pools { None } else { Some(self.linux.clone()) }
    }
}

/// Four disks "/dev/sdb" to "/dev/sde", each with one partition of 1 GiB in the files of the system.
fn pc() -> Pc {
    let pc = Pc { fake: Fake::default(), linux: Arc::default(), stuck: Mutex::default(), stamp: Mutex::default(), battery: Mutex::default(), no_pools: false };
    for name in ["sdb", "sdc", "sdd", "sde"] {
        let path = format!("/dev/{name}");
        pc.fake.add(&path, gpt_disk(8, 512, &[(1, 2, &[7u8; 16])]), 512);
        pc.linux.node(&path, name);
        pc.linux.node(&format!("{path}1"), &format!("{name}1"));
        for (k, v) in [("partition", 1), ("start", MIB / 512), ("size", GIB / 512)] {
            pc.linux.file(&format!("/sys/block/{name}/{name}1/{k}"), &v.to_string());
        }
    }
    pc.linux.file("/etc/fstab", "UUID=aaaa-1 / ext4 rw 0 1\n");
    pc.linux.file("/proc/self/mountinfo", "22 1 8:1 / / rw - ext4 /dev/sda1 rw\n");
    pc
}
/// md127: a RAID 1 of sdx1 and sdy1.
fn with_array(l: &Linux, states: [&str; 2], degraded: u64, action: &str) {
    let d = "/sys/block/md127/md";
    for (k, v) in [("level", "raid1"), ("raid_disks", "2"), ("array_state", "clean"), ("sync_action", action), ("sync_completed", "50 / 200"), ("sync_speed", "1000"), ("metadata_version", "1.2"), ("component_size", "1000000")] {
        l.file(&format!("{d}/{k}"), v);
    }
    l.file(&format!("{d}/degraded"), &degraded.to_string());
    for (i, (n, s)) in ["sdx1", "sdy1"].iter().zip(states).enumerate() {
        l.file(&format!("{d}/dev-{n}/slot"), &i.to_string());
        l.file(&format!("{d}/dev-{n}/state"), s);
        l.node(&format!("/dev/{n}"), n);
    }
    l.file("/sys/class/block/md127/size", "2000000");
    l.say("mdadm --detail --export /dev/md127", &format!("MD_LEVEL=raid1\nMD_UUID={ARRAY}\nMD_NAME=pc:films\n"));
}
/// A group "vg" of 100 GiB with 40 GiB free, the volume "data" of 50 GiB and, when `snap`, its snapshot.
fn with_group(l: &Linux, snap: bool) {
    let list = |key: &str, rows: Value| json!({"report": [{key: rows}]}).to_string();
    l.say("vgs ", &list("vg", json!([{"vg_uuid": GROUP, "vg_name": "vg", "vg_size": (100 * GIB).to_string(), "vg_free": (40 * GIB).to_string(), "vg_extent_size": "4194304", "vg_missing_pv_count": "0"}])));
    l.say("pvs ", &list("pv", json!([{"pv_name": "/dev/sdz1", "vg_uuid": GROUP, "pv_size": (100 * GIB).to_string(), "pv_free": (40 * GIB).to_string()}])));
    let mut v = vec![json!({"lv_uuid": DATA, "lv_name": "data", "vg_uuid": GROUP, "lv_path": "/dev/vg/data", "lv_dm_path": "/dev/mapper/vg-data", "lv_size": (50 * GIB).to_string(),
        "lv_attr": if snap { "owi-a-s---" } else { "-wi-a-----" }, "origin_uuid": "", "data_percent": "", "segtype": "linear"})];
    if snap {
        v.push(json!({"lv_uuid": SNAP, "lv_name": "before", "vg_uuid": GROUP, "lv_path": "/dev/vg/before", "lv_dm_path": "/dev/mapper/vg-before", "lv_size": (10 * GIB).to_string(),
            "lv_attr": "swi-a-s---", "origin_uuid": DATA, "data_percent": "12.50", "segtype": "linear"}));
    }
    l.say("lvs ", &list("lv", json!(v)));
    l.node("/dev/mapper/vg-data", "dm-3");
    l.node("/dev/mapper/vg-before", "dm-4");
    l.node("/dev/sdz1", "sdz1");
    l.say("blkid --probe --output export /dev/vg/data", "TYPE=ext4\nUUID=bbbb-2222\n");
    l.say("resize2fs -P /dev/vg/data", "Estimated minimum size of the filesystem: 2621440\n"); // 10 GiB
    l.say("dumpe2fs -h /dev/vg/data", &format!("Block count:              {}\nBlock size:               4096\n", 20 * GIB / 4096));
}
fn with_btrfs(l: &Linux) {
    l.file(&format!("/sys/fs/btrfs/{FS}/devices/sdf1/size"), "1");
    l.file(&format!("/sys/fs/btrfs/{FS}/label"), "Photos");
    l.file("/sys/class/block/sdf1/size", "2000000");
    l.node("/dev/sdf1", "sdf1");
    l.file("/proc/self/mountinfo", "22 1 0:44 / /mnt/photos rw - btrfs /dev/sdf1 rw,subvolid=5,subvol=/\n23 1 0:44 /old /mnt/old rw - btrfs /dev/sdf1 rw,subvolid=260,subvol=/old\n");
    l.say(
        "btrfs subvolume list -p -u -q /",
        &format!("ID 256 gen 1 parent 5 top level 5 parent_uuid - uuid {SUB} path docs\nID 260 gen 1 parent 5 top level 5 parent_uuid {SUB} uuid {FS} path old\nID 261 gen 1 parent 260 top level 260 parent_uuid - uuid 7e2f0c1a-1111-2222-3333-0123456789ab path old/in\n"),
    );
    l.say("btrfs subvolume get-default", "ID 5 (FS_TREE)\n");
    l.say("btrfs scrub status", "\tno stats available\n");
    l.say("btrfs balance status", "No balance found on '/mnt/photos'\n");
}

// ---- a client ------------------------------------------------------------------------------------------------------------------------

struct Lines(Receiver<String>, Vec<u8>);
impl Read for Lines {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        if self.1.is_empty() {
            let Ok(l) = self.0.recv() else { return Ok(0) };
            self.1 = l.into_bytes();
        }
        let n = buf.len().min(self.1.len());
        buf[..n].copy_from_slice(&self.1[..n]);
        self.1.drain(..n);
        Ok(n)
    }
}
struct Events(Sender<Value>, Vec<u8>);
impl Write for Events {
    fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
        self.1.extend_from_slice(b);
        while let Some(at) = self.1.iter().position(|c| *c == b'\n') {
            let line: Vec<u8> = self.1.drain(..=at).collect();
            let _ = self.0.send(serde_json::from_slice(&line).expect("a line of JSON"));
        }
        Ok(b.len())
    }
    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}
struct Client(Option<Sender<String>>, Receiver<Value>, i64, Option<std::thread::JoinHandle<()>>);
impl Client {
    fn new(pc: &Arc<Pc>) -> Client {
        let (to, input) = channel();
        let (output, from) = channel();
        let host: Arc<dyn Host> = pc.clone();
        let out: Out = Arc::new(Mutex::new(Box::new(Events(output, Vec::new()))));
        let thread = std::thread::spawn(move || serve(Lines(input, Vec::new()), out, host));
        assert_eq!(from.recv_timeout(Duration::from_secs(60)).unwrap()["event"], "ready");
        Client(Some(to), from, 0, Some(thread))
    }
    /// The rows and the last event.
    fn all(&mut self, op: &str, args: Value) -> (Vec<Value>, Value) {
        self.2 += 1;
        self.0.as_ref().unwrap().send(format!("{}\n", json!({"v": 1, "id": self.2, "req": "read", "op": op, "args": args}))).unwrap();
        let mut rows = Vec::new();
        loop {
            let e = self.1.recv_timeout(Duration::from_secs(60)).expect("an answer");
            match e["event"].as_str().unwrap() {
                "row" => rows.push(e),
                "progress" => {}
                _ => return (rows, e),
            }
        }
    }
    fn ask(&mut self, op: &str, args: Value) -> Value {
        self.all(op, args).1
    }
}
impl Drop for Client {
    fn drop(&mut self) {
        self.0 = None;
        let _ = self.3.take().unwrap().join();
    }
}

fn disk(pc: &Pc, name: &str) -> Value {
    let e = &pc.fake.request_disk(name)["expect"];
    json!({"path": name, "serial": e["serial"], "model": "Another text", "size": e["size"], "guid": e["guid"], "style": e["style"]})
}
fn part(pc: &Pc, name: &str) -> Value {
    json!({"disk": disk(pc, name), "part": {"number": 1, "start": MIB, "length": GIB}})
}
fn mirror(pc: &Pc) -> Value {
    json!({"op": "md_create", "name": "films", "level": 1, "fs": "ext4", "members": [part(pc, "/dev/sdb"), part(pc, "/dev/sdc")]})
}
/// The IDs of the failed checks of a plan. It has no step and no apply.
fn refused(pc: &Arc<Pc>, args: Value) -> Vec<String> {
    let mut c = Client::new(pc);
    let p = c.ask("pool_plan", args.clone());
    assert!(p["event"] == "done" && p["can_apply"] == false && p["steps"] == json!([]), "{args}: {p}");
    assert_eq!(c.ask("pool_apply", json!({"pool": p["pool"]}))["event"], "error");
    assert_eq!(pc.linux.did(), Vec::<String>::new());
    p["checks"].as_array().unwrap().iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap().to_string()).collect()
}
fn error(pc: &Arc<Pc>, args: Value) -> String {
    let p = Client::new(pc).ask("pool_plan", args.clone());
    assert_eq!(p["event"], "error", "{args}: {p}");
    assert_eq!(pc.linux.did(), Vec::<String>::new());
    p["code"].as_str().unwrap().to_string()
}
/// Plan and apply. The result: what changed, and the last event.
fn run(pc: &Arc<Pc>, args: Value) -> (Vec<String>, Value) {
    let mut c = Client::new(pc);
    let p = c.ask("pool_plan", args.clone());
    assert!(p["event"] == "done" && p["can_apply"] == true, "{args}: {p}");
    assert_eq!(pc.linux.did(), Vec::<String>::new(), "a plan changes nothing");
    let end = c.ask("pool_apply", json!({"pool": p["pool"]}));
    (pc.linux.did(), end)
}
/// Each change of the operation fails once. Nothing comes after it, except the end of a private mount.
fn each_fails(make: &dyn Fn() -> Arc<Pc>, args: &dyn Fn(&Pc) -> Value) {
    let pc = make();
    let (all, end) = run(&pc, args(&pc));
    assert_eq!(end["event"], "done", "{end}");
    for i in 0..all.len() {
        if all.iter().position(|l| *l == all[i]) != Some(i) || all[i].starts_with("private end") {
            continue;
        }
        let pc = make();
        *pc.linux.fails.lock().unwrap() = all[i].clone();
        let (did, end) = run(&pc, args(&pc));
        assert_eq!(end["event"], "error", "{}: {end}", all[i]);
        assert!(["first", "later"].contains(&end["check"].as_str().unwrap()), "{end}");
        assert_eq!(did[..=i], all[..=i]);
        let more: Vec<&String> = did[i + 1..].iter().filter(|l| !l.starts_with("private end")).collect();
        assert!(more.is_empty(), "after {}: {more:?}", all[i]);
    }
}

// ---- RAID ----------------------------------------------------------------------------------------------------------------------------

#[test]
fn a_new_raid() {
    let pc = Arc::new(pc());
    let mut c = Client::new(&pc);
    let p = c.ask("pool_plan", mirror(&pc));
    assert!(p["can_apply"] == true && p["loses_data"] == true && p["facts"]["size"] == GIB, "{p}");
    assert_eq!(p["facts"]["erased"], json!(["/dev/sdb1", "/dev/sdc1"]));
    let end = c.ask("pool_apply", json!({"pool": p["pool"]}));
    assert_eq!(end["event"], "done", "{end}");
    let want = [
        "release /dev/sdb part",
        "release /dev/sdc part",
        "wipefs --all /dev/sdb1",
        "wipefs --all /dev/sdc1",
        "mdadm --create /dev/md/films --run --level=raid1 --raid-devices=2 --metadata=1.2 --name=films --bitmap=internal /dev/sdb1 /dev/sdc1",
        "wipefs --all /dev/md/films",
        "mkfs.ext4 -q -L films /dev/md/films",
    ];
    assert_eq!(pc.linux.did(), want);
    // one plan, one apply
    assert_eq!(c.ask("pool_apply", json!({"pool": p["pool"]}))["code"], "protocol");
    assert_eq!(c.ask("pool_apply", json!({"pool": 1, "more": 1}))["code"], "protocol");
    assert_eq!(pc.linux.did(), Vec::<String>::new());
    each_fails(&|| Arc::new(self::pc()), &|p| mirror(p));
    // "first" tells that nothing changed. A program that writes in more than one place can't tell it
    for (step, check) in [("release /dev/sdb", "first"), ("wipefs --all /dev/sdb1", "later"), ("release /dev/sdc", "first")] {
        let pc = Arc::new(self::pc());
        *pc.linux.fails.lock().unwrap() = step.into();
        assert_eq!(run(&pc, mirror(&pc)).1["check"], check, "{step}");
    }
}

#[test]
fn levels() {
    let pc = Arc::new(pc());
    let four = |level: u64, n: usize| {
        let members: Vec<Value> = ["/dev/sdb", "/dev/sdc", "/dev/sdd", "/dev/sde"].iter().take(n).map(|d| part(&pc, d)).collect();
        json!({"op": "md_create", "name": "x", "level": level, "members": members})
    };
    for (level, n, size) in [(0, 2, 2 * GIB), (5, 3, 2 * GIB), (6, 4, 2 * GIB), (10, 4, 2 * GIB), (1, 3, GIB)] {
        let p = Client::new(&pc).ask("pool_plan", four(level, n));
        assert!(p["can_apply"] == true && p["facts"]["size"] == size, "{level}: {p}");
    }
    assert!(!run(&pc, four(0, 2)).0.iter().any(|l| l.contains("--bitmap")));
    for (level, n) in [(0, 1), (1, 1), (5, 2), (6, 3), (10, 3)] {
        assert_eq!(refused(&pc, four(level, n)), ["few"], "{level}");
    }
    assert_eq!(error(&pc, four(4, 4)), "protocol");
}

#[test]
fn a_disk_that_must_stay() {
    let pc = Arc::new(pc());
    let set = |f: &dyn Fn(&mut Disk)| f(&mut pc.fake.disk("/dev/sdc").lock().unwrap());
    // the running system, a twin
    set(&|d| d.facts.system = true);
    assert_eq!(error(&pc, mirror(&pc)), "check");
    set(&|d| d.facts.system = false);
    set(&|d| d.facts.twin = true);
    assert_eq!(error(&pc, mirror(&pc)), "identity");
    set(&|d| d.facts.twin = false);
    set(&|d| d.facts.read_only = true);
    assert_eq!(refused(&pc, mirror(&pc)), ["read_only"]);
    set(&|d| d.facts.read_only = false);
    // another place, another serial number, one disk twice
    let with = |at: &str, v: Value| {
        let mut a = mirror(&pc);
        *a.pointer_mut(at).unwrap() = v;
        a
    };
    assert_eq!(error(&pc, with("/members/1/part/start", json!(2 * MIB))), "identity");
    assert_eq!(error(&pc, with("/members/1/part/length", json!(2 * MIB))), "identity");
    assert_eq!(error(&pc, with("/members/1/disk/serial", json!("other"))), "identity");
    assert_eq!(error(&pc, with("/members/1", part(&pc, "/dev/sdb"))), "check");
    assert_eq!(error(&pc, with("/members", json!([]))), "protocol");
    assert_eq!(error(&pc, with("/fs", json!("vfat"))), "protocol");
    for bad in ["", "-x", "a b", "a/../b", "x;reboot"] {
        assert_eq!(error(&pc, with("/name", json!(bad))), "name", "{bad}");
    }
    assert_eq!(refused(&pc, with("/name", json!("127"))), ["name"]);
    let mut more = mirror(&pc);
    more["force"] = json!(true);
    assert_eq!(error(&pc, more), "protocol");
    // a full disk has its partitions
    pc.linux.say("blkid --probe --output export /dev/sdc1", "TYPE=LVM2_member\nUUID=x\n");
    assert_eq!(refused(&pc, mirror(&pc)), ["member"]);
    let whole = refused(&pc, with("/members/1/part", Value::Null));
    assert!(whole.contains(&"member".to_string()), "{whole:?}");
    pc.linux.say("btrfs filesystem show /dev/sdc1", "Label: none\n\tTotal devices 2 FS bytes used 1\n");
    for (code, text, want) in [(0, "TYPE=linux_raid_member\n", "member"), (0, "TYPE=zfs_member\n", "member"), (8, "", "unsure"), (0, "TYPE=btrfs\n", "member")] {
        pc.linux.end("blkid --probe --output export /dev/sdc1", code, text);
        assert_eq!(refused(&pc, mirror(&pc)), [want], "{text}");
    }
    // without its program, nobody can tell if other disks need this one
    pc.linux.missing.lock().unwrap().insert("btrfs".into());
    pc.linux.say("btrfs filesystem show /dev/sdc1", "");
    assert_eq!(refused(&pc, mirror(&pc)), ["member"]);
    pc.linux.missing.lock().unwrap().clear();
    pc.linux.say("blkid --probe --output export /dev/sdc1", "TYPE=bcachefs\n");
    assert_eq!(refused(&pc, mirror(&pc)), ["member"]);
    // an old mirror of the full disk shows its partitions too
    pc.linux.say("blkid --probe --output export /dev/sdc", "TYPE=linux_raid_member\n");
    pc.linux.say("blkid --probe --output export /dev/sdc1", "TYPE=ext4\n");
    assert_eq!(refused(&pc, mirror(&pc)), ["member"]);
    pc.linux.say("blkid --probe --output export /dev/sdc", "PTTYPE=gpt\n");
    pc.linux.say("blkid --probe --output export /dev/sdc1", "TYPE=btrfs\n");
    pc.linux.say("btrfs filesystem show /dev/sdc1", "Label: none\n\tTotal devices 1 FS bytes used 1\n");
    assert_eq!(run(&pc, mirror(&pc)).1["event"], "done");
    // the start of the PC needs it
    pc.linux.say("blkid --probe --output export /dev/sdc1", "TYPE=ext4\nUUID=cccc-3333\n");
    for line in ["UUID=cccc-3333 /data ext4 rw 0 2\n", "/dev/sdc1 /data ext4 rw 0 2\n", "UUID=\"CCCC-3333\" none swap sw 0 0"] {
        pc.linux.file("/etc/fstab", line);
        assert_eq!(refused(&pc, mirror(&pc)), ["fstab"], "{line}");
    }
    pc.linux.file("/etc/fstab", "# UUID=cccc-3333 /data ext4 rw 0 2\n");
    pc.linux.file("/etc/crypttab", "# comment\nsafe UUID=cccc-3333 none luks\n");
    assert_eq!(refused(&pc, mirror(&pc)), ["fstab"]);
    pc.linux.file("/etc/crypttab", "");
    *pc.stuck.lock().unwrap() = vec!["/dev/sdc1".into()];
    assert!(refused(&pc, mirror(&pc)).contains(&"in_use".to_string()));
    pc.stuck.lock().unwrap().clear();
    pc.linux.missing.lock().unwrap().insert("mdadm".into());
    assert_eq!(refused(&pc, mirror(&pc)), ["missing"]);
    // a program for a later step
    *pc.linux.missing.lock().unwrap() = BTreeSet::from(["wipefs".to_string()]);
    assert_eq!(refused(&pc, mirror(&pc)), ["missing"]);
}

#[test]
fn a_change_after_the_plan() {
    let changes: [(&str, fn(&Pc)); 5] = [
        ("the content", |p| p.linux.say("blkid --probe --output export /dev/sdb1", "TYPE=linux_raid_member\n")),
        ("another disk in the place", |p| *p.stamp.lock().unwrap() = 1),
        ("the system", |p| p.fake.disk("/dev/sdb").lock().unwrap().facts.system = true),
        ("the name", |p| p.linux.node("/dev/md/films", "md5")),
        ("the battery", |p| *p.battery.lock().unwrap() = Some(20)),
    ];
    for (what, change) in changes {
        let pc = Arc::new(pc());
        let mut c = Client::new(&pc);
        let p = c.ask("pool_plan", mirror(&pc));
        assert_eq!(p["can_apply"], true);
        change(&pc);
        let end = c.ask("pool_apply", json!({"pool": p["pool"]}));
        assert!(end["event"] == "error" && ["identity", "check"].contains(&end["code"].as_str().unwrap()), "{what}: {end}");
        assert_eq!(pc.linux.did(), Vec::<String>::new(), "{what}");
    }
}

#[test]
fn a_disk_of_a_raid() {
    let of = |op: &str, dev: &str, slot: &str| json!({"op": op, "array": ARRAY, "device": dev, "slot": slot});
    let make = |states: [&str; 2], degraded, action: &str| {
        let pc = pc();
        with_array(&pc.linux, states, degraded, action);
        Arc::new(pc)
    };
    let pc = make(["in_sync", "in_sync"], 0, "idle");
    assert_eq!(run(&pc, of("md_fail", "sdy1", "1")).0, ["mdadm --manage /dev/md127 --fail /dev/sdy1"]);
    assert_eq!(refused(&pc, of("md_remove", "sdy1", "1")), ["state"]);
    assert_eq!(error(&pc, of("md_fail", "sdy1", "0")), "identity");
    assert_eq!(error(&pc, of("md_fail", "sdq1", "1")), "identity");
    assert_eq!(error(&pc, json!({"op": "md_fail", "array": ARRAY.replace('0', "9"), "device": "sdy1", "slot": "1"})), "identity");
    pc.linux.mount("md127", &["/home"]);
    assert_eq!(refused(&pc, of("md_fail", "sdy1", "1")), ["system"]);
    // the last good disk, a copy in work
    assert_eq!(refused(&make(["in_sync", "faulty"], 1, "idle"), of("md_fail", "sdx1", "0")), ["last"]);
    assert_eq!(refused(&make(["in_sync", "in_sync"], 0, "resync"), of("md_fail", "sdx1", "0")), ["last"]);
    let pc = make(["in_sync", "faulty"], 1, "idle");
    assert_eq!(refused(&pc, of("md_fail", "sdy1", "1")), ["state"]);
    assert_eq!(run(&pc, of("md_remove", "sdy1", "1")).0, ["mdadm --manage /dev/md127 --remove /dev/sdy1"]);
    pc.linux.class.lock().unwrap().remove("/dev/sdy1");
    assert_eq!(run(&pc, of("md_remove", "sdy1", "1")).0, ["mdadm --manage /dev/md127 --remove sdy1"], "a disk that isn't connected");
    // a new disk
    let add = |p: &Pc| json!({"op": "md_add", "array": ARRAY, "members": [part(p, "/dev/sdb")]});
    assert_eq!(run(&pc, add(&pc)).0, ["release /dev/sdb part", "wipefs --all /dev/sdb1", "mdadm --manage /dev/md127 --add /dev/sdb1"]);
    // a disk with sectors of 4096 bytes
    pc.fake.disk("/dev/sdb").lock().unwrap().facts.sector = 4096;
    pc.linux.file("/sys/class/block/md127/queue/logical_block_size", "512");
    assert_eq!(refused(&pc, add(&pc)), ["sector"]);
    pc.linux.file("/sys/class/block/md127/queue/logical_block_size", "4096");
    assert_eq!(run(&pc, add(&pc)).1["event"], "done");
    pc.fake.disk("/dev/sdb").lock().unwrap().facts.sector = 512;
    // a second partition of a disk that is in the RAID
    for (at, v) in [("partition", "2"), ("start", "9"), ("size", "9")] {
        pc.linux.file(&format!("/sys/block/sdb/sdx1/{at}"), v);
    }
    assert_eq!(refused(&pc, add(&pc)), ["same"]);
    pc.linux.files.lock().unwrap().retain(|k, _| !k.starts_with("/sys/block/sdb/sdx1/"));
    pc.linux.file("/sys/block/md127/md/component_size", &(GIB / 1024).to_string());
    assert_eq!(refused(&pc, add(&pc)), ["small"]);
    pc.linux.file("/sys/block/md127/md/level", "raid0");
    assert_eq!(refused(&pc, add(&pc)), ["level"]);
    pc.linux.file("/sys/block/md127/md/level", "raid1");
    pc.linux.file("/sys/block/md127/md/metadata_version", "external:imsm");
    assert_eq!(refused(&pc, add(&pc)), ["firmware"]);
}

// ---- LVM -----------------------------------------------------------------------------------------------------------------------------

fn lvm(snap: bool) -> Arc<Pc> {
    let pc = pc();
    with_group(&pc.linux, snap);
    Arc::new(pc)
}

#[test]
fn groups_and_volumes() {
    let pc = lvm(false);
    let made = json!({"op": "vg_create", "name": "store", "members": [part(&pc, "/dev/sdb"), part(&pc, "/dev/sdc")]});
    let did = run(&pc, made.clone()).0;
    assert_eq!(did[4..], ["pvcreate /dev/sdb1 /dev/sdc1", "vgcreate store /dev/sdb1 /dev/sdc1"]);
    let mut same = made;
    same["name"] = json!("vg");
    assert_eq!(refused(&pc, same), ["name"]);
    let did = run(&pc, json!({"op": "vg_add", "group": GROUP, "members": [part(&pc, "/dev/sdb")]})).0;
    assert_eq!(did[2..], ["pvcreate /dev/sdb1", "vgextend vg /dev/sdb1"]);
    pc.linux.file("/sys/class/block/sdz1/../queue/logical_block_size", "4096");
    assert_eq!(refused(&pc, json!({"op": "vg_add", "group": GROUP, "members": [part(&pc, "/dev/sdb")]})), ["sector"]);
    let new = |name: &str, size: u64| json!({"op": "lv_create", "group": GROUP, "name": name, "size": size, "fs": "xfs"});
    assert_eq!(run(&pc, new("films", 10 * GIB + 1)).0, ["lvcreate --yes --wipesignatures y --extents 2561 --name films vg", "wipefs --all /dev/vg/films", "mkfs.xfs -q -L films /dev/vg/films"]);
    assert_eq!(run(&pc, new("films", 0)).0[0], "lvcreate --yes --wipesignatures y --extents 10240 --name films vg");
    assert_eq!(refused(&pc, new("films", 41 * GIB)), ["space"]);
    assert_eq!(refused(&pc, new("data", GIB)), ["name"]);
    assert_eq!(refused(&pc, new("a_rimage_0", GIB)), ["name"]);
    assert_eq!(refused(&pc, json!({"op": "vg_remove", "group": GROUP})), ["volumes"]);
    pc.linux.say("lvs ", r#"{"report":[{"lv":[]}]}"#);
    assert_eq!(run(&pc, json!({"op": "vg_remove", "group": GROUP})).0, ["vgremove vg", "pvremove /dev/sdz1"]);
    // no list is not an empty list
    pc.linux.end("lvs ", 5, "");
    assert_eq!(error(&pc, json!({"op": "vg_remove", "group": GROUP})), "engine");
}

#[test]
fn a_larger_volume() {
    let grow = json!({"op": "lv_grow", "volume": DATA, "size": 60 * GIB});
    let pc = lvm(false);
    assert_eq!(run(&pc, grow.clone()).0, ["e2fsck -f -p /dev/vg/data", "lvextend --extents 15360 /dev/vg/data", "resize2fs /dev/vg/data"]);
    each_fails(&|| lvm(false), &|_| grow.clone());
    pc.linux.mount("dm-3", &["/mnt/data"]);
    assert_eq!(run(&pc, grow.clone()).0, ["lvextend --extents 15360 /dev/vg/data", "resize2fs /dev/vg/data"]);
    for (fs, last) in [("xfs", "xfs_growfs /mnt/data"), ("btrfs", "btrfs filesystem resize max /mnt/data")] {
        pc.linux.say("blkid --probe --output export /dev/vg/data", &format!("TYPE={fs}\n"));
        assert_eq!(run(&pc, grow.clone()).0, ["lvextend --extents 15360 /dev/vg/data", last]);
    }
    pc.linux.mount("dm-3", &[]);
    assert_eq!(refused(&pc, grow.clone()), ["closed"]);
    pc.linux.say("blkid --probe --output export /dev/vg/data", "TYPE=crypto_LUKS\n");
    assert_eq!(run(&pc, grow.clone()).0, ["lvextend --extents 15360 /dev/vg/data"]);
    assert_eq!(refused(&pc, json!({"op": "lv_grow", "volume": DATA, "size": 91 * GIB})), ["space"]);
    assert_eq!(refused(&pc, json!({"op": "lv_grow", "volume": DATA, "size": 40 * GIB})), ["size"]);
    pc.linux.mount("sdz1", &["/"]);
    assert_eq!(refused(&pc, grow), ["system"]);
}

#[test]
fn a_smaller_volume() {
    let cut = json!({"op": "lv_shrink", "volume": DATA, "size": 20 * GIB + 5});
    let pc = lvm(false);
    pc.linux.mount("dm-3", &["/mnt/data"]);
    let want = ["umount /mnt/data", "e2fsck -f -p /dev/vg/data", "resize2fs /dev/vg/data 20971520K", "lvreduce --yes --extents 5120 /dev/vg/data", "e2fsck -f -n /dev/vg/data"];
    assert_eq!(run(&pc, cut.clone()).0, want);
    each_fails(&|| lvm(false), &|_| cut.clone());
    // resize2fs said yes, but the file system is one block larger: the volume stays
    pc.linux.say("dumpe2fs -h /dev/vg/data", &format!("Block count: {}\nBlock size: 4096\n", 20 * GIB / 4096 + 1));
    let (did, end) = run(&pc, cut.clone());
    assert!(end["event"] == "error" && end["code"] == "check" && end["check"] == "later", "{end}");
    assert_eq!(did, want[..3]);
    pc.linux.end("dumpe2fs -h /dev/vg/data", 1, "");
    assert_eq!(refused(&pc, cut.clone()), ["least"]);
    with_group(&pc.linux, false);
    // the volume is closed now, so the answer doesn't say that nothing changed
    *pc.linux.fails.lock().unwrap() = "lvremove".into();
    assert_eq!(run(&pc, json!({"op": "lv_remove", "volume": DATA})).1["check"], "later");
    pc.linux.fails.lock().unwrap().clear();
    assert_eq!(refused(&pc, json!({"op": "lv_shrink", "volume": DATA, "size": 10 * GIB})), ["full"]);
    assert_eq!(refused(&pc, json!({"op": "lv_shrink", "volume": DATA, "size": 50 * GIB})), ["size"]);
    for fs in ["TYPE=xfs\n", "TYPE=btrfs\n", "TYPE=crypto_LUKS\n", ""] {
        pc.linux.say("blkid --probe --output export /dev/vg/data", fs);
        assert_eq!(refused(&pc, cut.clone()), ["content"], "{fs}");
    }
    with_group(&pc.linux, false);
    // LVM can cut a striped volume more than the request
    let list = pc.linux.answers.lock().unwrap().iter().find(|x| x.0 == "lvs ").unwrap().1.out.clone();
    pc.linux.say("lvs ", &list.replace("\"linear\"", "\"striped\""));
    assert_eq!(refused(&pc, cut.clone()), ["kind"]);
    with_group(&pc.linux, false);
    pc.linux.missing.lock().unwrap().insert("lvreduce".into());
    assert_eq!(refused(&pc, cut.clone()), ["missing"]);
    pc.linux.missing.lock().unwrap().clear();
    pc.linux.file("/sys/class/block/dm-3/holders/dm-9", "");
    assert_eq!(refused(&pc, cut), ["in_use"]);
}

#[test]
fn snapshots_of_a_volume() {
    let pc = lvm(false);
    let make = json!({"op": "lv_snapshot", "volume": DATA, "name": "before", "size": 10 * GIB});
    assert_eq!(run(&pc, make.clone()).0, ["lvcreate --snapshot --extents 2560 --name before /dev/vg/data"]);
    let pc = lvm(true);
    pc.linux.mount("dm-3", &["/mnt/data"]);
    assert_eq!(refused(&pc, make), ["name"]);
    assert_eq!(refused(&pc, json!({"op": "lv_shrink", "volume": DATA, "size": 20 * GIB})), ["snapshots"]);
    let gone = refused(&pc, json!({"op": "lv_remove", "volume": DATA}));
    assert!(gone.contains(&"snapshots".to_string()), "{gone:?}");
    let p = Client::new(&pc).ask("pool_plan", json!({"op": "lv_merge", "volume": SNAP}));
    assert!(p["loses_data"] == true && p["facts"]["origin"] == "data", "{p}");
    assert_eq!(run(&pc, json!({"op": "lv_merge", "volume": SNAP})).0, ["umount /mnt/data", "lvconvert --merge --background vg/before"]);
    assert_eq!(refused(&pc, json!({"op": "lv_merge", "volume": DATA})), ["kind"]);
    assert_eq!(run(&pc, json!({"op": "lv_remove", "volume": SNAP})).0, ["lvremove --yes vg/before"]);
    assert_eq!(run(&pc, json!({"op": "lv_grow", "volume": SNAP, "size": 12 * GIB})).0, ["lvextend --extents 3072 /dev/vg/before"]);
    // a line of fstab for the ID is for the volume, and a line with the path of the snapshot is for the snapshot
    pc.linux.say("blkid --probe --output export /dev/vg/before", "TYPE=ext4\nUUID=bbbb-2222\n");
    pc.linux.file("/etc/fstab", "UUID=bbbb-2222 /data ext4 rw 0 2\n");
    assert_eq!(run(&pc, json!({"op": "lv_remove", "volume": SNAP})).0, ["lvremove --yes vg/before"]);
    pc.linux.file("/etc/fstab", "/dev/mapper/vg-before /old ext4 ro 0 2\n");
    assert_eq!(refused(&pc, json!({"op": "lv_remove", "volume": SNAP})), ["fstab"]);
    let pc = lvm(false);
    let gone = json!({"op": "lv_remove", "volume": DATA});
    pc.linux.say("blkid --probe --output export /dev/vg/data", "TYPE=linux_raid_member\n");
    assert_eq!(refused(&pc, gone.clone()), ["member"]);
    with_group(&pc.linux, false);
    assert_eq!(run(&pc, gone.clone()).0, ["lvremove --yes vg/data"]);
    pc.linux.file("/etc/fstab", "/dev/mapper/vg-data /data ext4 rw 0 2\n");
    assert_eq!(refused(&pc, gone), ["fstab"]);
}

// ---- Btrfs and ZFS -------------------------------------------------------------------------------------------------------------------

#[test]
fn subvolumes() {
    let make = || {
        let pc = pc();
        with_btrfs(&pc.linux);
        Arc::new(pc)
    };
    let pc = make();
    let new = json!({"op": "sub_create", "fs": FS, "sub": 5, "name": "films"});
    assert_eq!(run(&pc, new.clone()).0, ["private /dev/sdf1 5", "btrfs subvolume create /run/x/films", "private end /run/x"]);
    let shot = json!({"op": "sub_snapshot", "fs": FS, "sub": 256, "name": "before", "read_only": true});
    assert_eq!(run(&pc, shot.clone()).0, ["private /dev/sdf1 256", "btrfs subvolume snapshot -r /run/x /run/x/.snapshots/before", "private end /run/x"]);
    each_fails(&make, &|_| shot.clone());
    // the private mount ends after an error too
    let (did, end) = run(&pc, json!({"op": "sub_snapshot", "fs": FS, "sub": 256, "name": "there"}));
    assert!(end["code"] == "name" && did == ["private /dev/sdf1 256", "private end /run/x"], "{end} {did:?}");
    let gone = |id: u64, uuid: &str| json!({"op": "sub_delete", "fs": FS, "sub": id, "uuid": uuid});
    assert_eq!(run(&pc, gone(256, SUB)).0, ["private /dev/sdf1 5", "btrfs subvolume delete --subvolid 256 /run/x", "private end /run/x"]);
    assert_eq!(refused(&pc, gone(260, FS)), ["in_use", "children"]);
    assert_eq!(error(&pc, gone(256, FS)), "identity");
    assert_eq!(error(&pc, gone(5, FS)), "identity");
    assert_eq!(error(&pc, gone(999, SUB)), "identity");
    pc.linux.say("btrfs subvolume get-default", "ID 256 gen 1 top level 5 path docs\n");
    pc.linux.file("/etc/fstab", "UUID=x /docs btrfs rw,subvol=/docs 0 0\n");
    assert_eq!(refused(&pc, gone(256, SUB)), ["default", "fstab"]);
    // a name with a space
    pc.linux.say("btrfs subvolume get-default", "ID 5 (FS_TREE)\n");
    let list = pc.linux.answers.lock().unwrap().iter().find(|x| x.0.starts_with("btrfs subvolume list")).unwrap().1.out.clone();
    pc.linux.say("btrfs subvolume list -p -u -q /", &list.replace("path docs", "path my docs"));
    pc.linux.file("/etc/fstab", "UUID=x /docs btrfs rw,subvol=/my\\040docs 0 0\n");
    assert_eq!(refused(&pc, gone(256, SUB)), ["fstab"]);
    pc.linux.file("/etc/fstab", "");
    // the change is there, only the private mount stays: this is not an error
    *pc.linux.fails.lock().unwrap() = "private end".into();
    assert_eq!(run(&pc, new.clone()).1["event"], "done");
    pc.linux.fails.lock().unwrap().clear();
    // the running system sees the subvolume as its own folder. A snapshot can go
    pc.linux.file("/proc/self/mountinfo", "22 1 0:44 / / rw - btrfs /dev/sdf1 rw,subvolid=5,subvol=/\n");
    pc.linux.say("btrfs subvolume list -p -u -q /", &list.replace("path docs", "path var/docs"));
    assert_eq!(refused(&pc, gone(256, SUB)), ["system"]);
    pc.linux.say("btrfs subvolume list -p -u -q /", &list.replace("path docs", "path .snapshots/docs"));
    assert_eq!(run(&pc, gone(256, SUB)).1["event"], "done");
    pc.linux.file("/proc/self/mountinfo", "");
    assert_eq!(refused(&pc, new), ["closed"]);
}

#[test]
fn checks_of_btrfs_and_zfs() {
    let pc = pc();
    with_btrfs(&pc.linux);
    let pc = Arc::new(pc);
    assert_eq!(run(&pc, json!({"op": "scrub_start", "fs": FS})).0, ["btrfs scrub start /mnt/photos"]);
    assert_eq!(run(&pc, json!({"op": "scrub_stop", "fs": FS})).0, ["btrfs scrub cancel /mnt/photos"]);
    pc.linux.say("btrfs scrub status", "Status: running\n");
    assert_eq!(refused(&pc, json!({"op": "scrub_start", "fs": FS})), ["state"]);
    assert_eq!(run(&pc, json!({"op": "balance_start", "fs": FS, "usage": 50})).0, ["btrfs balance start --background -dusage=50 -musage=50 /mnt/photos"]);
    assert_eq!(run(&pc, json!({"op": "balance_start", "fs": FS, "usage": 100})).0, ["btrfs balance start --background --full-balance /mnt/photos"]);
    assert_eq!(error(&pc, json!({"op": "balance_start", "fs": FS, "usage": 0})), "protocol");
    pc.linux.end("btrfs balance status", 1, "Balance on '/mnt/photos' is running\n");
    assert_eq!(refused(&pc, json!({"op": "balance_start", "fs": FS, "usage": 50})), ["state"]);
    assert_eq!(run(&pc, json!({"op": "balance_stop", "fs": FS})).0, ["btrfs balance cancel /mnt/photos"]);

    pc.linux.say("zpool list", "tank\t42\t1000\t10\tONLINE\n");
    assert_eq!(run(&pc, json!({"op": "zfs_scrub", "pool": "42"})).0, ["zpool scrub tank"]);
    assert_eq!(refused(&pc, json!({"op": "zfs_stop", "pool": "42"})), ["state"]);
    assert_eq!(error(&pc, json!({"op": "zfs_scrub", "pool": "43"})), "identity");
    pc.linux.say("zpool status", "  scan: scrub in progress since x\n");
    assert_eq!(run(&pc, json!({"op": "zfs_stop", "pool": "42"})).0, ["zpool scrub -s tank"]);
    pc.linux.missing.lock().unwrap().insert("zpool".into());
    assert_eq!(refused(&pc, json!({"op": "zfs_scrub", "pool": "42"})), ["missing"]);
}

// ---- folders -------------------------------------------------------------------------------------------------------------------------

#[test]
fn a_drive_in_a_folder() {
    let make = || {
        let pc = pc();
        pc.linux.say("blkid --probe --output export /dev/sdb1", "TYPE=ext4\nUUID=1234-abcd\n");
        pc.linux.node("/dev/disk/by-uuid/1234-abcd", "sdb1");
        Arc::new(pc)
    };
    let add = |p: &Pc, folder: &str| {
        let mut a = part(p, "/dev/sdb");
        a["op"] = json!("folder_add");
        a["folder"] = json!(folder);
        a
    };
    let pc = make();
    let before = pc.linux.read("/etc/fstab").unwrap();
    let (did, end) = run(&pc, add(&pc, "/mnt/my films"));
    assert!(did == ["fstab", "systemctl daemon-reload", "mount /mnt/my films"] && end["saved"] == "/etc/fstab.conqueror-1", "{end} {did:?}");
    let line = "UUID=1234-abcd /mnt/my\\040films ext4 defaults,nofail,x-systemd.device-timeout=10s,x-conqueror.folder 0 2\n";
    assert_eq!(pc.linux.read("/etc/fstab").unwrap(), format!("{before}{line}"));
    assert_eq!(refused(&pc, add(&pc, "/mnt/my films")), ["taken"]);
    let rows = Client::new(&pc).all("pool_state", Value::Null).0;
    assert!(rows.iter().any(|r| r["kind"] == "folder" && r["folder"] == "/mnt/my films" && r["here"] == true && r["mounted"] == false), "{rows:?}");
    // and back: all other bytes are as before
    pc.linux.file("/proc/self/mountinfo", "90 22 8:17 / /mnt/my\\040films rw - ext4 /dev/sdb1 rw\n");
    let back = json!({"op": "folder_remove", "folder": "/mnt/my films", "uuid": "1234-abcd"});
    assert_eq!(run(&pc, back.clone()).0, ["umount /mnt/my films", "fstab", "systemctl daemon-reload"]);
    assert_eq!(pc.linux.read("/etc/fstab").unwrap(), before);
    assert_eq!(error(&pc, back), "identity");
    // the mount fails: the old table comes back
    let pc = make();
    *pc.linux.fails.lock().unwrap() = "mount ".into();
    let (_, end) = run(&pc, add(&pc, "/mnt/x"));
    assert!(end["code"] == "mount" && end["check"] == "first", "{end}");
    assert_eq!(pc.linux.read("/etc/fstab").unwrap(), before);
    // the old table can't come back: the answer tells about the new line, and not that nothing changed
    let pc = make();
    *pc.linux.fails.lock().unwrap() = "mount ".into();
    pc.linux.file("/stuck", "");
    let (_, end) = run(&pc, add(&pc, "/mnt/x"));
    assert!(end["code"] == "table" && end["check"] == "later" && end["message"].as_str().unwrap().contains("still in /etc/fstab"), "{end}");
    // refusals
    let pc = make();
    assert_eq!(refused(&pc, add(&pc, "/etc/x")), ["place"]);
    assert_eq!(refused(&pc, add(&pc, "/mnt/full")), ["folder"]);
    pc.linux.node("/dev/disk/by-uuid/1234-abcd", "sdc1");
    assert_eq!(refused(&pc, add(&pc, "/mnt/x")), ["id"]);
    pc.linux.say("blkid --probe --output export /dev/sdb1", "TYPE=swap\nUUID=1234-abcd\n");
    assert_eq!(refused(&pc, add(&pc, "/mnt/x")), ["content"]);
    pc.linux.mount("sdb1", &["/home"]);
    assert_eq!(refused(&pc, add(&pc, "/mnt/x")), ["system"]);
    // FAT: the files belong to the owner of the folder. A RAID and a volume work too
    let pc = make();
    pc.linux.say("blkid --probe --output export /dev/sdb1", "TYPE=vfat\nUUID=1234-abcd\n");
    run(&pc, add(&pc, "/mnt/x"));
    assert!(pc.linux.read("/etc/fstab").unwrap().ends_with(" vfat defaults,nofail,x-systemd.device-timeout=10s,x-conqueror.folder,uid=1000,gid=100 0 0\n"));
    let pc = lvm(false);
    pc.linux.say("blkid --probe --output export /dev/dm-3", "TYPE=ext4\nUUID=bbbb-2222\n");
    pc.linux.node("/dev/disk/by-uuid/bbbb-2222", "dm-3");
    assert_eq!(run(&pc, json!({"op": "folder_add", "volume": DATA, "folder": "/data"})).1["event"], "done");
    assert_eq!(error(&pc, json!({"op": "folder_add", "folder": "/data2"})), "protocol");
}

/// The view reads the list again and again while a RAID copies. A click must not wait for the end of such a read.
#[test]
fn a_read_that_nobody_wants() {
    let pc = Arc::new(pc());
    pc.linux.say("zpool list", "tank\t42\t1000\t10\tONLINE\n");
    let mut c = Client::new(&pc);
    let slow = pc.linux.wait.lock().unwrap();
    let send = |c: &Client, v: Value| c.0.as_ref().unwrap().send(format!("{v}\n")).unwrap();
    send(&c, json!({"v": 1, "id": 50, "req": "read", "op": "pool_state"}));
    send(&c, json!({"v": 1, "id": 50, "req": "read_stop"}));
    send(&c, json!({"v": 1, "id": 51, "req": "read", "op": "pool_plan", "args": {"op": "zfs_scrub", "pool": "42"}}));
    let first = c.1.recv_timeout(Duration::from_secs(20)).expect("an answer without a wait");
    assert!(first["event"] == "stopped" && first["id"] == 50, "{first}");
    drop(slow);
    let plan = std::iter::from_fn(|| c.1.recv_timeout(Duration::from_secs(20)).ok()).find(|e| e["id"] == 51).unwrap();
    assert!(plan["event"] == "done" && plan["can_apply"] == true, "{plan}");
    assert_eq!(c.ask("pool_apply", json!({"pool": plan["pool"]}))["event"], "done");
}

// ---- state ---------------------------------------------------------------------------------------------------------------------------

#[test]
fn the_state() {
    let pc = pc();
    with_array(&pc.linux, ["in_sync", "spare"], 1, "recover");
    pc.linux.say("blkid --probe --output export /dev/md127", "TYPE=ext4\nUUID=dddd-4444\n");
    with_group(&pc.linux, true);
    with_btrfs(&pc.linux);
    pc.linux.say("zpool list", "tank\t42\t1000\t10\tDEGRADED\n");
    let pc = Arc::new(pc);
    let (rows, end) = Client::new(&pc).all("pool_state", Value::Null);
    let of = |kind: &str| rows.iter().filter(|r| r["kind"] == kind).collect::<Vec<_>>();
    let md = of("md")[0];
    assert!(md["name"] == "films" && md["fs"] == "ext4" && md["uuid"] == ARRAY && md["action"] == "recover" && md["done"] == 50 && md["total"] == 200 && md["degraded"] == 1 && md["speed"] == 1000, "{md}");
    assert!(md["members"][0]["can_fail"] == false && md["members"][1]["can_fail"] == true && md["members"][1]["dev"] == "sdy1", "{md}");
    assert!(of("vg")[0]["free"] == 40 * GIB && of("vg")[0]["disks"][0]["dev"] == "/dev/sdz1");
    let lv = of("lv");
    assert!(lv.len() == 2 && lv[0]["fs"] == "ext4" && lv[0]["snapshots"] == 1 && lv[1]["snapshot"] == true && lv[1]["used"] == 12.5 && lv[1]["origin"] == DATA, "{lv:?}");
    assert!(of("btrfs")[0]["label"] == "Photos" && of("btrfs")[0]["points"] == json!(["/mnt/photos", "/mnt/old"]));
    let sub = of("sub");
    assert!(sub.len() == 3 && sub[1]["sub"] == 260 && sub[1]["parent"] == 5 && sub[1]["snapshot"] == true && sub[1]["points"] == json!(["/mnt/old"]) && sub[0]["path"] == "docs", "{sub:?}");
    assert_eq!(of("zpool")[0]["health"], "DEGRADED");
    assert!(end["tools"]["mdadm"] == true && end["problems"] == json!([]), "{end}");
    assert_eq!(pc.linux.did(), Vec::<String>::new());
    // one part that fails doesn't hide the others
    pc.linux.end("vgs ", 5, "broken");
    let (rows, end) = Client::new(&pc).all("pool_state", Value::Null);
    assert!(rows.iter().any(|r| r["kind"] == "zpool") && end["problems"].as_array().unwrap().len() == 1, "{end}");
    // a system without this
    let other = Arc::new(Pc { no_pools: true, ..self::pc() });
    assert_eq!(Client::new(&other).ask("pool_state", Value::Null)["code"], "unsupported");
    assert_eq!(error(&other, json!({"op": "zfs_scrub", "pool": "1"})), "unsupported");
}
