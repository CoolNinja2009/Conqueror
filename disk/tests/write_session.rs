//! `ConquerorDiskWrite session` (write/session.rs): one plan and one apply, the identity of each disk, the rules of the requests, the
//! relay of the events and the stop at a safe place. The disks are in memory. The tests at the end start the real program with files.
#![cfg(feature = "write")]
mod common;
mod write_common;

use std::any::Any;
use std::io::{Read, Write};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use conqueror_disk::job::{Fail, Out};
use conqueror_disk::write::care::Care;
use conqueror_disk::write::iscsi::Ask;
use conqueror_disk::write::dev::Sys;
use conqueror_disk::write::session::{serve, Area, Found, Host};
use serde_json::{json, Value};
use write_common::*;

const WAIT: Duration = Duration::from_secs(60);

/// The system of the tests: the disks of a `Fake`, and faults that a test sets.
#[derive(Default)]
struct Pc {
    fake: Fake,
    stuck: Mutex<Vec<String>>,
    busy: AtomicBool,
    battery: Mutex<Option<u32>>,
    stamp: Mutex<u32>,
    grow_fails: AtomicBool,
    released: Mutex<Vec<(String, Area)>>,
    grown: Mutex<Vec<(String, u64, u64)>>,
    cared: Mutex<Vec<(String, Care)>>,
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
        self.released.lock().unwrap().push((path.into(), area.clone()));
        if self.busy.load(Ordering::Relaxed) { Err(Fail::new("locked", "A program uses files.")) } else { Ok(()) }
    }
    fn lock(&self) -> Result<Box<dyn Any + Send>, Fail> {
        Ok(Box::new(()))
    }
    fn battery(&self) -> Option<u32> {
        *self.battery.lock().unwrap()
    }
    fn grow(&self, path: &str, start: u64, length: u64) -> Result<(), Fail> {
        self.grown.lock().unwrap().push((path.into(), start, length));
        if self.grow_fails.load(Ordering::Relaxed) { Err(Fail::new("engine", "resize2fs ended with the code 1.")) } else { Ok(()) }
    }
    fn care(&self, path: &str, care: &Care, go: &dyn Fn() -> Result<(), Fail>) -> Result<Value, Fail> {
        self.cared.lock().unwrap().push((path.into(), care.clone()));
        // a long TRIM
        while matches!(care, Care::Trim(0, _)) {
            go()?;
            std::thread::sleep(Duration::from_millis(5));
        }
        Ok(if care.reads() { json!({"apm": 128, "aam": -1}) } else { json!({}) })
    }
    fn iscsi(&self, ask: &Ask) -> Result<Value, Fail> {
        match ask {
            Ask::Disconnect(_) => Err(Fail::new("in_use", "/dev/sdb is in use.")),
            _ => Ok(json!({"service": true, "portals": [], "targets": [{"name": if ask.reads() { "read" } else { "write" }}]})),
        }
    }
}

/// The input of a session: the lines of a channel. The end of the channel is the end of the input.
struct Lines(Receiver<String>, Vec<u8>);
impl Read for Lines {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        if self.1.is_empty() {
            match self.0.recv() {
                Ok(l) => self.1 = l.into_bytes(),
                Err(_) => return Ok(0),
            }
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
            assert!(line.len() < 65536, "an answer is too long");
            let _ = self.0.send(serde_json::from_slice(&line).expect("a line of JSON"));
        }
        Ok(b.len())
    }
    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

struct Client {
    to: Option<Sender<String>>,
    from: Receiver<Value>,
    thread: Option<std::thread::JoinHandle<()>>,
    id: i64,
}
impl Client {
    fn new(pc: &Arc<Pc>) -> Client {
        let (to, input) = channel();
        let (output, from) = channel();
        let host: Arc<dyn Host> = pc.clone();
        let out: Out = Arc::new(Mutex::new(Box::new(Events(output, Vec::new()))));
        let thread = std::thread::spawn(move || serve(Lines(input, Vec::new()), out, host));
        let mut c = Client { to: Some(to), from, thread: Some(thread), id: 0 };
        let ready = c.next();
        assert!(ready["event"] == "ready" && ready["v"] == 1, "{ready}");
        c
    }
    fn next(&mut self) -> Value {
        self.from.recv_timeout(WAIT).expect("an answer")
    }
    fn send(&mut self, line: &str) {
        self.to.as_ref().unwrap().send(format!("{line}\n")).unwrap();
    }
    fn start(&mut self, op: &str, args: Value) -> i64 {
        self.id += 1;
        self.send(&json!({"v": 1, "id": self.id, "req": "read", "op": op, "args": args}).to_string());
        self.id
    }
    /// The rows and the last event of a request.
    fn end(&mut self, id: i64) -> (Vec<Value>, Value) {
        let mut rows = Vec::new();
        loop {
            let v = self.next();
            assert_eq!(v["id"], id, "{v}");
            match v["event"].as_str().unwrap() {
                "progress" => {}
                "row" => rows.push(v),
                _ => return (rows, v),
            }
        }
    }
    fn ask(&mut self, op: &str, args: Value) -> Value {
        let id = self.start(op, args);
        self.end(id).1
    }
    fn close(&mut self) {
        self.to = None;
        self.thread.take().unwrap().join().unwrap();
    }
}

fn pc() -> Arc<Pc> {
    let pc = Pc::default();
    pc.fake.add("source", source_disk(), 512);
    pc.fake.add("target", dirt(48 * MIB), 512);
    Arc::new(pc)
}

/// The disk as the app names it.
fn shown(pc: &Pc, name: &str) -> Value {
    let r = pc.fake.request_disk(name);
    let e = &r["expect"];
    json!({"path": name, "serial": e["serial"], "model": "Another text", "size": e["size"], "guid": e["guid"], "style": e["style"]})
}
fn clone_args(pc: &Pc) -> Value {
    json!({"op": "clone", "source": {"disk": shown(pc, "source")}, "targets": [shown(pc, "target")], "options": {"mode": "used", "check": true}})
}
fn code(v: &Value) -> &str {
    assert_eq!(v["event"], "error", "{v}");
    v["code"].as_str().unwrap()
}
fn untouched(pc: &Pc) {
    assert!(pc.fake.disk("target").lock().unwrap().writes.is_empty());
}

#[test]
fn one_plan_one_apply() {
    let pc = pc();
    let mut c = Client::new(&pc);
    let plan = c.ask("write_plan", clone_args(&pc));
    assert!(plan["event"] == "done" && plan["write"] == 1 && plan["can_apply"] == true && plan["battery"] == -1, "{plan}");
    assert!(plan["plan"]["event"] == "plan" && plan["plan"]["loses_data"] == true && plan["plan"]["parts"].as_array().unwrap().len() == 3);
    untouched(&pc);
    assert!(pc.released.lock().unwrap().is_empty(), "a plan releases nothing");
    assert_eq!(code(&c.ask("write_apply", json!({"write": 2}))), "protocol");
    let done = c.ask("write_apply", json!({"write": 1}));
    assert!(done["event"] == "done" && done["result"]["event"] == "done" && done["result"]["targets"][0]["written"] == true && done["result"]["checked"] == true, "{done}");
    assert_eq!(*pc.released.lock().unwrap(), [("target".to_string(), Area::Disk)]);
    let (from, to) = (pc.fake.data("source"), pc.fake.data("target"));
    let (a, b) = (partitions(&from, 512), partitions(&to, 512));
    assert_eq!(a, b);
    for p in &a[..2] {
        assert_eq!(files(&from, p.0, p.1), files(&to, p.0, p.1));
    }
    assert_eq!(code(&c.ask("write_apply", json!({"write": 1}))), "protocol", "a plan is good for one apply");
    c.close();
}

#[test]
fn a_new_plan_removes_the_old_one() {
    let pc = pc();
    let mut c = Client::new(&pc);
    assert_eq!(c.ask("write_plan", clone_args(&pc))["write"], 1);
    assert_eq!(code(&c.ask("write_plan", json!({"op": "clone"}))), "protocol");
    assert_eq!(code(&c.ask("write_apply", json!({"write": 1}))), "protocol");
    assert_eq!(c.ask("write_plan", clone_args(&pc))["write"], 2);
    assert_eq!(c.ask("write_plan", clone_args(&pc))["write"], 3);
    assert_eq!(code(&c.ask("write_apply", json!({"write": 2}))), "protocol");
    untouched(&pc);
}

#[test]
fn identity() {
    let pc = pc();
    let mut c = Client::new(&pc);
    // the path of a request opens nothing: the disk is found by its serial number
    let mut a = clone_args(&pc);
    a["targets"][0]["path"] = json!("source");
    let plan = c.ask("write_plan", a);
    assert_eq!(plan["plan"]["steps"].as_array().map(|s| !s.is_empty()), Some(true), "{plan}");
    let done = c.ask("write_apply", json!({"write": plan["write"]}));
    assert_eq!(done["result"]["targets"][0]["path"], "target", "{done}");
    pc.fake.disk("target").lock().unwrap().writes.clear();

    for (key, value) in [("serial", json!("another")), ("size", json!(MIB)), ("guid", json!("00000000-0000-0000-0000-000000000001"))] {
        let mut a = clone_args(&pc);
        a["targets"][0][key] = value;
        assert_eq!(code(&c.ask("write_plan", a)), "identity", "{key}");
    }
    let mut a = clone_args(&pc);
    a["targets"][0]["serial"] = json!("");
    a["targets"][0]["guid"] = Value::Null;
    assert_eq!(code(&c.ask("write_plan", a)), "identity", "a target without any identity");
    let mut a = clone_args(&pc);
    a["targets"][0]["style"] = json!("other");
    assert_eq!(code(&c.ask("write_plan", a)), "unsupported");

    // a twin
    pc.fake.add("twin", pc.fake.data("target"), 512);
    pc.fake.disk("twin").lock().unwrap().facts.serials = vec!["target".into()];
    assert_eq!(code(&c.ask("write_plan", clone_args(&pc))), "identity");
    pc.fake.disks.lock().unwrap().remove("twin");

    let mut a = clone_args(&pc);
    a["targets"] = json!([shown(&pc, "source")]);
    assert_eq!(code(&c.ask("write_plan", a)), "check", "the target is the source");
    let mut a = clone_args(&pc);
    a["targets"] = json!([shown(&pc, "target"), shown(&pc, "target")]);
    assert_eq!(code(&c.ask("write_plan", a)), "protocol", "one target two times");
    untouched(&pc);
}

#[test]
fn changes_between_plan_and_apply() {
    let pc = pc();
    let mut c = Client::new(&pc);
    let mut n = 0;
    let mut plan = |c: &mut Client| {
        n += 1;
        let p = c.ask("write_plan", clone_args(&pc));
        assert!(p["write"] == n && p["can_apply"] == true, "{p}");
        json!({"write": n})
    };
    // the same data in another disk that came to the same place
    let w = plan(&mut c);
    *pc.stamp.lock().unwrap() = 7;
    assert_eq!(code(&c.ask("write_apply", w)), "identity");
    // the table of the source
    let w = plan(&mut c);
    pc.fake.disk("source").lock().unwrap().data[1024 + 60] ^= 1;
    assert_eq!(code(&c.ask("write_apply", w.clone())), "identity");
    pc.fake.disk("source").lock().unwrap().data[1024 + 60] ^= 1;
    assert_eq!(code(&c.ask("write_apply", w)), "protocol", "a plan that failed is used");
    // the target is away
    let w = plan(&mut c);
    let disk = pc.fake.disks.lock().unwrap().remove("target").unwrap();
    assert_eq!(code(&c.ask("write_apply", w)), "identity");
    pc.fake.disks.lock().unwrap().insert("target".into(), disk);
    // another disk comes at the open for writing
    let w = plan(&mut c);
    *pc.fake.swap.lock().unwrap() = Some("target".into());
    let end = c.ask("write_apply", w);
    assert!(end["event"] == "error" && end["code"] == "identity", "{end}");
    untouched(&pc);
}

#[test]
fn a_target_in_use_or_of_the_system() {
    let pc = pc();
    let mut c = Client::new(&pc);
    // a program uses it at the apply
    assert_eq!(c.ask("write_plan", clone_args(&pc))["can_apply"], true);
    pc.busy.store(true, Ordering::Relaxed);
    assert_eq!(code(&c.ask("write_apply", json!({"write": 1}))), "locked");
    pc.busy.store(false, Ordering::Relaxed);
    // LUKS or LVM holds it at the plan
    pc.stuck.lock().unwrap().push("/dev/sdb2".into());
    let p = c.ask("write_plan", clone_args(&pc));
    assert!(p["can_apply"] == false && p["plan"]["can_apply"] == false && p["plan"]["checks"].to_string().contains("/dev/sdb2"), "{p}");
    assert_eq!(code(&c.ask("write_apply", json!({"write": 2}))), "check");
    pc.stuck.lock().unwrap().clear();
    // the disk of the running system
    pc.fake.disk("target").lock().unwrap().facts.system = true;
    let p = c.ask("write_plan", clone_args(&pc));
    assert!(p["event"] == "error" || p["can_apply"] == false, "{p}");
    assert_eq!(c.ask("write_apply", json!({"write": 3}))["event"], "error");
    pc.fake.disk("target").lock().unwrap().facts.system = false;
    // the battery
    *pc.battery.lock().unwrap() = Some(12);
    let p = c.ask("write_plan", clone_args(&pc));
    assert!(p["battery"] == 12 && p["can_apply"] == false, "{p}");
    untouched(&pc);
}

#[test]
fn requests_that_are_wrong() {
    let pc = pc();
    let mut c = Client::new(&pc);
    let change = |f: &dyn Fn(&mut Value)| {
        let mut a = clone_args(&pc);
        f(&mut a);
        a
    };
    let bad = [
        change(&|a| a["path"] = json!("/dev/sda")),
        change(&|a| a["op"] = json!("identify")),
        change(&|a| a["op"] = json!("restore")),
        change(&|a| a["source"]["table"] = json!("/t.json")),
        change(&|a| a["source"] = json!({})),
        change(&|a| a["source"]["disk"]["expect"] = json!({})),
        change(&|a| a["source"]["disk"] = json!({"image": "/tmp/x.img", "sector": 512})),
        change(&|a| a["targets"] = json!([])),
        change(&|a| a["targets"] = json!(vec![1; 9])),
        change(&|a| a["options"] = Value::Null),
        change(&|a| a["options"] = json!({"mode": "fast"})),
        change(&|a| a["options"] = json!({"check": true})),
        change(&|a| a["options"]["force"] = json!(true)),
        change(&|a| a["targets"][0]["style"] = json!("apm")),
        change(&|a| a["targets"][0]["size"] = json!(0)),
        change(&|a| a["parts"] = json!("all")),
        json!([]),
        Value::Null,
    ];
    for a in bad {
        assert_eq!(code(&c.ask("write_plan", a.clone())), "protocol", "{a}");
    }
    for (path, want) in [("relative.vhdx", "protocol"), ("/dev/sda", "protocol"), ("\\\\.\\PhysicalDrive0", "protocol"), ("/proc/kcore", "protocol")] {
        let image = change(&|a| (a["op"], a["source"]) = (json!("restore"), json!({"image": {"path": path}})));
        assert_eq!(code(&c.ask("write_plan", image)), want, "{path}");
        let table = change(&|a| (a["op"], a["source"]) = (json!("table_write"), json!({"table": path})));
        assert_eq!(code(&c.ask("write_plan", table)), want, "{path}");
    }
    assert_eq!(code(&c.ask("format", json!({}))), "protocol");
    for line in ["{", "[1]", "{\"v\":1,\"req\":\"read\"}", "{\"v\":1,\"id\":-4,\"req\":\"read\"}"] {
        c.send(line);
        let v = c.next();
        assert!(v["event"] == "error" && v["code"] == "protocol" && v["id"] == 0, "{line}: {v}");
    }
    for line in ["{\"v\":2,\"id\":900,\"req\":\"read\",\"op\":\"write_plan\"}", "{\"v\":1,\"id\":900,\"req\":\"apply\"}", "{\"v\":1,\"id\":900,\"req\":\"read\",\"op\":\"write_plan\",\"x\":1}"] {
        c.send(line);
        let v = c.next();
        assert!(v["code"] == "protocol" && v["id"] == 900, "{line}: {v}");
    }
    c.send(&"x".repeat(70_000));
    assert_eq!(code(&c.next()), "protocol");
    c.thread.take().unwrap().join().unwrap();      // a line that is too long ends the session
    untouched(&pc);
}

/// The operations without a source: some partitions of one disk.
#[test]
fn changes_of_a_partition() {
    let pc = pc();
    let mut c = Client::new(&pc);
    let places = partitions(&pc.fake.data("source"), 512);
    pc.fake.disk("source").lock().unwrap().data[places[0].0 as usize + 38] = 0x29;      // this FAT16 has a serial number
    let before = pc.fake.data("source");
    let ask = |op: &str, more: Value| {
        let mut a = json!({"op": op, "targets": [shown(&pc, "source")]});
        a.as_object_mut().unwrap().extend(more.as_object().unwrap().clone());
        a
    };
    let edit = |number: u32, start: u64| ask("edit", json!({"edits": [{"number": number, "start": start, "name": "Data"}]}));
    // the number and the start must agree with the disk, and the start is necessary
    assert_eq!(code(&c.ask("write_plan", edit(1, places[1].0))), "identity");
    assert_eq!(code(&c.ask("write_plan", edit(2, places[1].0 + 512))), "identity");
    for bad in [
        ask("edit", json!({"edits": [{"number": 1, "name": "Data"}]})),
        ask("edit", json!({"edits": []})),
        ask("edit", json!({"edits": [{"number": 1, "start": places[0].0, "name": "x"}], "source": {}})),
        ask("serial", json!({"number": 1, "serial": "new"})),
        ask("format_fat32", json!({"number": 3, "start": -1})),
        ask("format_fat32", json!({"number": 3, "start": places[2].0, "path": "/dev/sda"})),
        ask("clear", json!({"style": "gpt", "number": 1})),
        json!({"op": "edit", "targets": [shown(&pc, "source"), shown(&pc, "target")], "edits": [{"number": 1, "start": places[0].0, "name": "x"}]}),
    ] {
        assert_eq!(code(&c.ask("write_plan", bad.clone())), "protocol", "{bad}");
    }
    assert!(pc.fake.disk("source").lock().unwrap().writes.is_empty() && pc.released.lock().unwrap().is_empty());

    let run = |c: &mut Client, a: Value| {
        let p = c.ask("write_plan", a);
        assert!(p["event"] == "done" && p["can_apply"] == true && p["plan"]["event"] == "plan", "{p}");
        let done = c.ask("write_apply", json!({"write": p["write"]}));
        assert!(done["event"] == "done" && done["result"]["event"] == "done" && done["result"]["targets"][0]["checked"] == true, "{done}");
        p
    };
    let p = run(&mut c, edit(2, places[1].0));
    assert_eq!(p["plan"]["loses_data"], false);
    assert_eq!(*pc.released.lock().unwrap(), [("source".to_string(), Area::Shared(vec![places[1]]))]);
    pc.released.lock().unwrap().clear();
    run(&mut c, ask("serial", json!({"number": 1, "start": places[0].0, "serial": "1A2B-3C4D"})));
    assert_eq!(*pc.released.lock().unwrap(), [("source".to_string(), Area::Shared(vec![places[0]]))]);
    let after = pc.fake.data("source");
    assert_eq!(partitions(&after, 512), places);
    places[..2].iter().for_each(|p| assert_eq!(files(&before, p.0, p.1), files(&after, p.0, p.1)));
    assert_eq!(after[places[0].0 as usize + 39..][..4], [0x4D, 0x3C, 0x2B, 0x1A]);

    // the app shows the disk as it was before the plan: a program changed it meanwhile
    let stale = edit(3, places[2].0);
    let p = c.ask("write_plan", stale);
    assert_eq!(p["can_apply"], true, "{p}");
    pc.fake.disk("source").lock().unwrap().data[512 + 56] ^= 1;
    assert_eq!(c.ask("write_apply", json!({"write": p["write"]}))["event"], "error");
}

/// A primary partition of an MBR disk becomes a logical one, and comes back.
#[test]
fn a_logical_partition() {
    let pc = pc();
    let mut d = dirt(48 * MIB);
    d[..MIB as usize].fill(0);
    common::p32(&mut d, 440, 0x1A2B_3C4D);
    common::parts::mbr_entry(&mut d, 446, 0, 0x07, 2048, 20480);
    common::parts::mbr_entry(&mut d, 462, 0, 0x07, 24576, 40960);
    common::p16(&mut d, 510, 0xAA55);
    pc.fake.add("mbr", d.clone(), 512);
    let mut c = Client::new(&pc);
    let ask = |number: u32, start: u64, to: &str| json!({"op": "logical", "targets": [shown(&pc, "mbr")], "number": number, "start": start, "to": to});
    let start = 24576 * 512;
    let mut no_start = ask(2, start, "logical");
    no_start.as_object_mut().unwrap().remove("start");
    let mut more = ask(2, start, "logical");
    more["undo"] = json!("/x");
    let mut two = ask(2, start, "logical");
    two["targets"] = json!([shown(&pc, "mbr"), shown(&pc, "target")]);
    for bad in [no_start, more, two, ask(2, start, "both")] {
        assert_eq!(code(&c.ask("write_plan", bad.clone())), "protocol", "{bad}");
    }
    assert_eq!(code(&c.ask("write_plan", ask(2, start + 512, "logical"))), "identity");
    for (number, to, now) in [(2, "logical", 5), (5, "primary", 2)] {
        let p = c.ask("write_plan", ask(number, start, to));
        assert!(p["can_apply"] == true && p["plan"]["loses_data"] == false && p["plan"]["parts"][0]["number"] == now, "{p}");
        let done = c.ask("write_apply", json!({"write": p["write"]}));
        assert!(done["event"] == "done" && done["result"]["targets"][0]["checked"] == true, "{done}");
        assert_eq!(pc.released.lock().unwrap().pop(), Some(("mbr".to_string(), Area::Shared(vec![(start, 40960 * 512)]))));
        let after = pc.fake.data("mbr");
        assert_eq!(partitions(&after, 512), [(MIB, 10 * MIB), (start, 20 * MIB)]);
        assert!(d[MIB as usize..11 * MIB as usize] == after[MIB as usize..11 * MIB as usize] && d[start as usize..] == after[start as usize..]);
    }
    pc.fake.disk("mbr").lock().unwrap().facts.system = true;
    assert_eq!(code(&c.ask("write_plan", ask(2, start, "logical"))), "check");
}

/// The options `style` and `efi` go to the plan and to the apply. A disk with other sectors has its own size in `expect`.
#[test]
fn a_gpt_copy_of_an_mbr_disk() {
    let pc = pc();
    let ext = common::ext::build().data;
    let mut d = vec![0u8; 12 * MIB as usize];
    common::p32(&mut d, 440, 0x1A2B_3C4D);
    common::parts::mbr_entry(&mut d, 446, 0, 0x83, 2048, 20480);
    common::p16(&mut d, 510, 0xAA55);
    d[MIB as usize..MIB as usize + ext.len()].copy_from_slice(&ext);
    pc.fake.add("source", d.clone(), 512);
    pc.fake.add("target", dirt(64 * MIB), 512);
    pc.fake.add("large", dirt(64 * MIB), 4096);
    let mut c = Client::new(&pc);
    let ask = |target: &str, options: Value| {
        let mut a = clone_args(&pc);
        a["targets"] = json!([shown(&pc, target)]);
        options.as_object().unwrap().iter().for_each(|(k, v)| a["options"][k] = v.clone());
        a
    };
    for bad in [json!({"style": "mbr"}), json!({"efi": 34 * MIB}), json!({"style": "gpt", "efi": "34"})] {
        assert_eq!(code(&c.ask("write_plan", ask("target", bad.clone()))), "protocol", "{bad}");
    }
    // ext with blocks of 1024 bytes does not work on the disk with large sectors
    let p = c.ask("write_plan", ask("large", json!({})));
    assert!(p["can_apply"] == false && p["plan"]["checks"][0]["id"] == "sector", "{p}");
    let p = c.ask("write_plan", ask("target", json!({"style": "gpt", "efi": 34 * MIB})));
    assert!(p["can_apply"] == true && p["plan"]["parts"].as_array().unwrap().len() == 2, "{p}");
    let done = c.ask("write_apply", json!({"write": p["write"]}));
    assert!(done["event"] == "done" && done["result"]["targets"][0]["checked"] == true, "{done}");
    let after = pc.fake.data("target");
    assert_eq!(partitions(&after, 512), [(MIB, 10 * MIB), (29 * MIB, 34 * MIB)]);
    assert!(files(&after, MIB, 10 * MIB) == files(&d, MIB, 10 * MIB) && pc.fake.data("source") == d);
}

/// `clear` and `layout` take up to 16 disks, and never the one of the running system.
#[test]
fn changes_of_full_disks() {
    let pc = pc();
    let mut c = Client::new(&pc);
    let names: Vec<String> = (0..17).map(|i| format!("stick{i}")).collect();
    names.iter().for_each(|n| pc.fake.add(n, dirt(48 * MIB), 512));
    let ask = |n: usize| json!({"op": "layout", "targets": names[..n].iter().map(|n| shown(&pc, n)).collect::<Vec<_>>(), "style": "gpt", "parts": [{"share": 100}]});
    assert_eq!(code(&c.ask("write_plan", ask(17))), "protocol");
    let p = c.ask("write_plan", ask(16));
    assert!(p["can_apply"] == true && p["plan"]["loses_data"] == true, "{p}");
    let done = c.ask("write_apply", json!({"write": p["write"]}));
    assert!(done["event"] == "done" && done["result"]["targets"].as_array().unwrap().len() == 16, "{done}");
    assert!(names[..16].iter().all(|n| partitions(&pc.fake.data(n), 512).len() == 1));
    let released = pc.released.lock().unwrap().clone();
    assert!(released.len() == 16 && released.iter().all(|r| r.1 == Area::Disk), "all disks are free before the first write");

    let clear = |n: &str| json!({"op": "clear", "targets": [shown(&pc, n)], "style": "none"});
    let mut twice = clear(&names[0]);
    twice["targets"] = json!([shown(&pc, &names[0]), shown(&pc, &names[0])]);
    assert_eq!(code(&c.ask("write_plan", twice)), "protocol");
    pc.fake.disk("source").lock().unwrap().facts.system = true;
    pc.fake.disk("source").lock().unwrap().facts.system_parts = Some(vec![(MIB, MIB)]);
    assert_eq!(code(&c.ask("write_plan", clear("source"))), "check");
    // also a change that the engine permits: the partition is not one that the system uses
    let last = *partitions(&pc.fake.data("source"), 512).last().unwrap();
    let edit = json!({"op": "edit", "targets": [shown(&pc, "source")], "edits": [{"number": 3, "start": last.0, "name": "x"}]});
    assert_eq!(code(&c.ask("write_plan", edit)), "check");
    assert!(pc.fake.disk("source").lock().unwrap().writes.is_empty());

    // it became the disk of the system after the plan
    let p = c.ask("write_plan", clear("target"));
    pc.fake.disk("target").lock().unwrap().facts.system = true;
    assert_eq!(code(&c.ask("write_apply", json!({"write": p["write"]}))), "check");
    pc.fake.disk("target").lock().unwrap().facts.system = false;
    // LUKS or LVM holds it
    pc.stuck.lock().unwrap().push("/dev/sdb2".into());
    assert_eq!(c.ask("write_plan", clear("target"))["can_apply"], false);
    untouched(&pc);
}

/// `erase` and `purge`: a full disk, a partition and the free space, each with only its own part of the disk.
#[test]
fn erases() {
    let pc = pc();
    let mut c = Client::new(&pc);
    let places = partitions(&pc.fake.data("source"), 512);
    let before = pc.fake.data("source");
    let ask = |op: &str, name: &str, more: Value| {
        let mut a = json!({"op": op, "targets": [shown(&pc, name)]});
        a.as_object_mut().unwrap().extend(more.as_object().unwrap().clone());
        a
    };
    for bad in [
        ask("erase", "source", json!({"what": "disk", "method": "zeros", "number": 1, "start": places[0].0})),
        ask("erase", "source", json!({"what": "partition", "method": "zeros", "number": 1})),
        ask("erase", "source", json!({"what": "all", "method": "zeros"})),
        ask("erase", "source", json!({"what": "disk", "method": "zeros", "file": "/etc/passwd"})),
        ask("purge", "source", json!({"method": "auto", "what": "disk"})),
        ask("purge", "source", json!({"method": "luks_key"})),
        json!({"op": "erase", "what": "gaps", "method": "zeros", "targets": [shown(&pc, "source"), shown(&pc, "target")]}),
    ] {
        assert_eq!(code(&c.ask("write_plan", bad.clone())), "protocol", "{bad}");
    }
    let one = |n: u32, start: u64| ask("erase", "source", json!({"what": "partition", "method": "zeros", "number": n, "start": start}));
    assert_eq!(code(&c.ask("write_plan", one(2, places[1].0 + 512))), "identity");
    assert!(pc.fake.disk("source").lock().unwrap().writes.is_empty() && pc.released.lock().unwrap().is_empty());

    let run = |c: &mut Client, a: Value| {
        let p = c.ask("write_plan", a);
        assert!(p["event"] == "done" && p["can_apply"] == true && p["plan"]["loses_data"] == true, "{p}");
        let done = c.ask("write_apply", json!({"write": p["write"]}));
        assert!(done["event"] == "done" && done["result"]["event"] == "done", "{done}");
    };
    run(&mut c, one(2, places[1].0));
    let after = pc.fake.data("source");
    let (from, to) = (places[1].0 as usize, (places[1].0 + places[1].1) as usize);
    assert!(after[from..to].iter().all(|b| *b == 0));
    assert_eq!(files(&before, places[0].0, places[0].1), files(&after, places[0].0, places[0].1));
    assert_eq!(*pc.released.lock().unwrap(), [("source".to_string(), Area::Shared(vec![places[1]]))]);
    pc.released.lock().unwrap().clear();

    run(&mut c, ask("erase", "source", json!({"what": "gaps", "method": "random", "verify": "full"})));
    assert!(matches!(&pc.released.lock().unwrap()[0].1, Area::Shared(l) if places.iter().all(|p| !l.contains(p))));
    pc.released.lock().unwrap().clear();
    assert_eq!(files(&before, places[0].0, places[0].1), files(&pc.fake.data("source"), places[0].0, places[0].1));

    run(&mut c, ask("erase", "target", json!({"what": "disk", "method": "zeros", "verify": "sample"})));
    assert!(pc.fake.data("target").iter().all(|b| *b == 0));
    assert_eq!(*pc.released.lock().unwrap(), [("target".to_string(), Area::Disk)]);

    // the disk of the running system stays, also when the partition is one that the system does not use
    pc.fake.disk("source").lock().unwrap().facts.system = true;
    let last = *places.last().unwrap();
    assert_eq!(code(&c.ask("write_plan", one(places.len() as u32, last.0))), "check");
}

/// A raw image goes to a stick. The file must be a usual one, and the disk of the system stays.
#[test]
fn start_media() {
    let pc = pc();
    let mut c = Client::new(&pc);
    let folder = std::env::temp_dir().join(format!("cq-session-media-{}", std::process::id()));
    std::fs::create_dir_all(&folder).unwrap();
    let file = folder.join("stick.img");
    let image = pc.fake.data("source");
    std::fs::write(&file, &image).unwrap();
    pc.fake.add("stick", dirt(image.len() as u64 + 8 * MIB), 512);
    let ask = |name: &str, file: &str, more: Value| {
        let mut a = json!({"op": "media_raw", "targets": [shown(&pc, name)], "file": file});
        a.as_object_mut().unwrap().extend(more.as_object().unwrap().clone());
        a
    };
    let path = file.to_str().unwrap();
    assert_eq!(code(&c.ask("write_plan", ask("stick", "stick.img", json!({})))), "protocol");
    assert_eq!(code(&c.ask("write_plan", ask("stick", "/dev/sda", json!({})))), "protocol");
    assert_eq!(code(&c.ask("write_plan", ask("stick", path, json!({"persist": 0})))), "protocol");
    let p = c.ask("write_plan", ask("stick", path, json!({})));
    assert!(p["event"] == "done" && p["can_apply"] == true && p["plan"]["loses_data"] == true, "{p}");
    let done = c.ask("write_apply", json!({"write": p["write"]}));
    assert!(done["event"] == "done" && done["result"]["checked"] == true, "{done}");
    assert_eq!(partitions(&pc.fake.data("stick"), 512), partitions(&image, 512));
    assert_eq!(*pc.released.lock().unwrap(), [("stick".to_string(), Area::Disk)]);
    // a wrong hash changes nothing
    let before = pc.fake.data("stick");
    let p = c.ask("write_plan", ask("stick", path, json!({"sha256": "0".repeat(64)})));
    assert_eq!(c.ask("write_apply", json!({"write": p["write"]}))["event"], "error");
    assert!(before == pc.fake.data("stick"));
    pc.fake.disk("stick").lock().unwrap().facts.system = true;
    assert_eq!(code(&c.ask("write_plan", ask("stick", path, json!({})))), "check");
    std::fs::remove_dir_all(&folder).unwrap();
}

/// A stick with several systems takes a list of usual files, each with a full path. Windows on a USB disk is not for this system.
#[test]
fn several_systems() {
    let pc = pc();
    let mut c = Client::new(&pc);
    let folder = std::env::temp_dir().join(format!("cq-session-multi-{}", std::process::id()));
    std::fs::create_dir_all(&folder).unwrap();
    let file = folder.join("no.iso");
    std::fs::write(&file, vec![7u8; 1 << 20]).unwrap();
    let path = file.to_str().unwrap();
    pc.fake.add("stick", dirt(64 * MIB), 512);
    let before = pc.fake.data("stick");
    let ask = |items: Value| json!({"op": "media_multi", "targets": [shown(&pc, "stick")], "items": items});
    for wrong in [json!([]), json!("x"), json!([{"file": "no.iso"}]), json!([{"file": path}, {"file": "/dev/sda"}]), json!([{"file": path, "menu": 1}]), json!([{}]), json!(vec![json!({"file": path}); 9])] {
        assert_eq!(code(&c.ask("write_plan", ask(wrong.clone()))), "protocol", "{wrong}");
    }
    let p = c.ask("write_plan", ask(json!([{"file": path}])));
    assert!(p["event"] == "done" && p["can_apply"] == false && p["plan"]["checks"].as_array().unwrap().iter().any(|c| c["id"] == "not_disc" && c["status"] == "fail"), "{p}");
    let mut usb = ask(json!([]));
    usb["op"] = json!("win_usb");
    assert_eq!(code(&c.ask("write_plan", usb)), "unsupported");
    assert!(before == pc.fake.data("stick"));
    std::fs::remove_dir_all(&folder).unwrap();
}

/// A repair of a GPT, and the old sectors back. Both keep the partitions of the disk.
#[test]
fn repairs() {
    let pc = pc();
    let mut c = Client::new(&pc);
    let file = std::env::temp_dir().join(format!("cq-session-undo-{}.json", std::process::id()));
    let _ = std::fs::remove_file(&file);
    let path = file.to_str().unwrap();
    let mut bad = pc.fake.data("source");
    bad[512 + 56] ^= 0xFF; // the main header has a wrong checksum now
    pc.fake.add("broken", bad.clone(), 512);
    let ask = |op: &str, more: Value| {
        let mut a = json!({"op": op, "targets": [shown(&pc, "broken")]});
        a.as_object_mut().unwrap().extend(more.as_object().unwrap().clone());
        a
    };
    for wrong in [
        ask("gpt_repair", json!({"keep": null})),
        ask("gpt_repair", json!({"keep": null, "undo": "undo.json"})),
        ask("gpt_repair", json!({"undo": path, "number": 1})),
        ask("boot_repair", json!({"from": "backup", "undo": path})),
        ask("undo", json!({"file": path})),
        json!({"op": "gpt_repair", "undo": path, "targets": [shown(&pc, "broken"), shown(&pc, "target")]}),
    ] {
        assert_ne!(c.ask("write_plan", wrong.clone())["can_apply"], true, "{wrong}");
    }
    let mut run = |a: Value| {
        let p = c.ask("write_plan", a);
        assert!(p["event"] == "done" && p["can_apply"] == true && p["plan"]["loses_data"] == false, "{p}");
        let done = c.ask("write_apply", json!({"write": p["write"]}));
        assert!(done["event"] == "done" && done["result"]["checked"] == true, "{done}");
    };
    run(ask("gpt_repair", json!({"keep": null, "undo": path})));
    assert!(pc.fake.data("broken") == pc.fake.data("source"));
    run(ask("undo", json!({"file": path})));
    assert!(pc.fake.data("broken") == bad);
    pc.fake.disk("broken").lock().unwrap().facts.system = true;
    std::fs::remove_file(&file).unwrap();
    assert_eq!(code(&c.ask("write_plan", ask("gpt_repair", json!({"undo": path})))), "check");
}

/// TRIM, the state, the motor and the levels: the identity, the disk of the system and a stop.
#[test]
fn care() {
    let pc = pc();
    let mut c = Client::new(&pc);
    let ask = |id: i64, name: &str, args: Value| json!({"v": 1, "id": id, "req": "read", "op": "care", "disk": shown(&pc, name), "args": args, "part": {"number": 1, "start": MIB, "length": MIB}}).to_string();
    let mut run = |line: String, id: i64| {
        c.send(&line);
        c.end(id).1
    };
    let done = run(ask(500, "source", json!({"do": "power"})), 500);
    assert!(done["event"] == "done" && done["apm"] == 128 && done["aam"] == -1, "{done}");
    assert_eq!(run(ask(501, "source", json!({"do": "trim"})), 501)["event"], "done");
    assert_eq!(run(ask(502, "source", json!({"do": "state", "read_only": true})), 502)["event"], "done");
    assert_eq!(*pc.cared.lock().unwrap(), [Care::Power { apm: None, aam: None }, Care::Trim(MIB, MIB), Care::ReadOnly(true)].map(|c| ("source".to_string(), c)));
    pc.cared.lock().unwrap().clear();
    // another disk, a wrong request, an operation that Linux does not have
    let mut other: Value = serde_json::from_str(&ask(503, "source", json!({"do": "sleep"}))).unwrap();
    other["disk"]["serial"] = json!("X");
    assert_eq!(code(&run(other.to_string(), 503)), "identity");
    assert_eq!(code(&run(ask(504, "source", json!({"do": "sleep", "now": true})), 504)), "protocol");
    assert_eq!(code(&run(ask(505, "source", json!({"do": "state", "offline": true})), 505)), "unsupported");
    // the disk of the running system
    pc.fake.disk("source").lock().unwrap().facts.system = true;
    assert_eq!(code(&run(ask(506, "source", json!({"do": "sleep"})), 506)), "check");
    assert_eq!(code(&run(ask(507, "source", json!({"do": "state", "read_only": true})), 507)), "check");
    assert!(pc.cared.lock().unwrap().is_empty());
    assert_eq!(run(ask(508, "source", json!({"do": "trim"})), 508)["event"], "done");
    // a stop
    let mut long: Value = serde_json::from_str(&ask(509, "source", json!({"do": "trim"}))).unwrap();
    long["part"]["start"] = json!(0);
    c.send(&long.to_string());
    c.send(&ask(510, "source", json!({"do": "power"})));
    assert_eq!(code(&c.next()), "busy");
    c.send("{\"v\":1,\"id\":509,\"req\":\"read_stop\"}");
    assert_eq!(c.end(509).1["event"], "stopped");
    // the disks of a plan are only in args
    c.send(&json!({"v": 1, "id": 511, "req": "read", "op": "write_plan", "disk": {}, "args": clone_args(&pc)}).to_string());
    assert_eq!(code(&c.next()), "protocol");
    c.close();
}

/// The disks of a server in the network: the request has no disk, and a password does not come back.
#[test]
fn iscsi() {
    let pc = pc();
    let mut c = Client::new(&pc);
    let ask = |id: i64, args: Value| json!({"v": 1, "id": id, "req": "read", "op": "iscsi", "args": args}).to_string();
    let mut run = |line: String, id: i64| {
        c.send(&line);
        c.end(id).1
    };
    let done = run(ask(600, json!({"do": "list"})), 600);
    assert!(done["event"] == "done" && done["service"] == true && done["targets"][0]["name"] == "read", "{done}");
    let connect = |secret: &str| json!({"do": "connect", "address": "10.0.0.2", "target": "iqn.2005-10.org.nas:a", "user": "me", "secret": secret});
    let done = run(ask(601, connect("s3cret-s3cret")), 601);
    assert!(done["targets"][0]["name"] == "write" && !done.to_string().contains("s3cret"), "{done}");
    let bad = run(ask(602, connect("s3cret")), 602);
    assert!(code(&bad) == "weak" && !bad.to_string().contains("s3cret"), "{bad}");
    assert_eq!(code(&run(ask(603, json!({"do": "disconnect", "target": "iqn.2005-10.org.nas:a"})), 603)), "in_use");
    assert_eq!(code(&run(ask(604, json!({"do": "find", "address": "a;b"})), 604)), "protocol");
    c.close();
}

#[test]
fn saved_tables() {
    let pc = pc();
    let mut c = Client::new(&pc);
    let folder = std::env::temp_dir().join(format!("cq-session-table-{}", std::process::id()));
    std::fs::create_dir_all(&folder).unwrap();
    let file = |name: &str, text: &str| {
        let p = folder.join(name);
        std::fs::write(&p, text).unwrap();
        p.to_str().unwrap().to_string()
    };
    let ask = |path: &str| json!({"op": "table_write", "source": {"table": path}, "targets": [shown(&pc, "target")], "options": {"mode": "used"}});
    let saved = conqueror_disk::write::tables::save(&conqueror_disk::dev::MemDev(pc.fake.data("source"), 512)).unwrap();
    let good = file("good.json", &saved.to_string());
    for wrong in [file("text.json", "hello"), file("list.json", "[1]"), file("other.json", "{\"a\":1}"), file("long.json", &format!("{{\"a\":\"{}\"}}", "x".repeat(5 << 20)))] {
        assert_eq!(code(&c.ask("write_plan", ask(&wrong))), "format", "{wrong}");
    }
    assert_eq!(c.ask("write_plan", ask(folder.join("none.json").to_str().unwrap()))["event"], "error");
    assert_eq!(c.ask("write_plan", ask(folder.to_str().unwrap()))["event"], "error");
    #[cfg(unix)]
    {
        let link = folder.join("link.json");
        std::os::unix::fs::symlink(&good, &link).unwrap();
        assert_eq!(c.ask("write_plan", ask(link.to_str().unwrap()))["event"], "error", "a link");
    }
    let p = c.ask("write_plan", ask(&good));
    assert_eq!(p["can_apply"], true, "{p}");
    std::fs::write(&good, "changed after the plan").unwrap();
    let done = c.ask("write_apply", json!({"write": p["write"]}));
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(partitions(&pc.fake.data("target"), 512), partitions(&pc.fake.data("source"), 512));
    std::fs::remove_dir_all(&folder).unwrap();
}

/// A larger partition: the file system gets the space, or the user reads that it did not.
#[test]
fn growth() {
    for fails in [false, true] {
        let pc = pc();
        pc.grow_fails.store(fails, Ordering::Relaxed);
        let mut c = Client::new(&pc);
        let from = partitions(&pc.fake.data("source"), 512);
        let mut a = clone_args(&pc);
        a["parts"] = json!([{"from": 2, "start": MIB, "length": from[1].1 + 8 * MIB}, {"from": 1, "start": 20 * MIB, "length": 20 * MIB}]);
        let p = c.ask("write_plan", a);
        assert_eq!(p["can_apply"], true, "{p}");
        let id = c.start("write_apply", json!({"write": 1}));
        let (rows, done) = c.end(id);
        assert_eq!(done["event"], "done", "{done}");
        let grown = pc.grown.lock().unwrap().clone();
        assert_eq!(grown, [("target".to_string(), MIB, from[1].1 + 8 * MIB)], "only the ext file system: {done}");
        let told = rows.iter().filter(|r| r["warning"].as_str().unwrap().contains("doesn't use all of its space")).count();
        assert_eq!(told, if fails { 2 } else { 1 }, "{rows:?}");
    }
}

/// `clone_part` releases only its own place on the target.
#[test]
fn one_partition() {
    let pc = pc();
    pc.fake.add("target", gpt_disk(48, 512, &[(1, 4, b"keep me"), (20, 20, b"and me")]), 512);
    let mut c = Client::new(&pc);
    let mut a = clone_args(&pc);
    a["op"] = json!("clone_part");
    a["parts"] = json!([{"from": 1, "start": 20 * MIB, "length": 20 * MIB}]);
    let p = c.ask("write_plan", a);
    assert_eq!(p["can_apply"], true, "{p}");
    let done = c.ask("write_apply", json!({"write": 1}));
    assert_eq!(done["event"], "done", "{done}");
    assert_eq!(*pc.released.lock().unwrap(), [("target".to_string(), Area::Part(20 * MIB, 20 * MIB))]);
    assert_eq!(pc.fake.data("target")[MIB as usize..][..7], *b"keep me");
}

/// A stick with a file system and no table: Conqueror calls it "mbr" on Linux.
#[test]
fn a_disk_without_a_table() {
    let pc = pc();
    pc.fake.add("source", common::fat::build(16).data, 512);
    let mut c = Client::new(&pc);
    let mut a = clone_args(&pc);
    a["source"]["disk"]["style"] = json!("mbr");
    let p = c.ask("write_plan", a);
    assert_eq!(p["can_apply"], true, "{p}");
    let done = c.ask("write_apply", json!({"write": 1}));
    assert_eq!(done["event"], "done", "{done}");
    let (from, to) = (pc.fake.data("source"), pc.fake.data("target"));
    assert_eq!(files(&from, 0, from.len() as u64), files(&to, 0, from.len() as u64));
}

#[test]
fn compare_writes_nothing() {
    let pc = pc();
    let mut other = source_disk();
    *other.last_mut().unwrap() ^= 1;
    other[2 * MIB as usize] ^= 1;
    pc.fake.add("target", other, 512);
    let mut c = Client::new(&pc);
    let mut a = clone_args(&pc);
    a["op"] = json!("compare");
    a["options"] = json!({"mode": "all"});
    pc.stuck.lock().unwrap().push("/dev/sdb1".into());       // a comparison needs no lock of the target
    let p = c.ask("write_plan", a);
    assert!(p["can_apply"] == true && p["plan"]["loses_data"] == false, "{p}");
    let done = c.ask("write_apply", json!({"write": 1}));
    assert_eq!(done["result"]["same"], false, "{done}");
    assert!(pc.released.lock().unwrap().is_empty());
    untouched(&pc);
}

#[test]
fn pause_busy_and_stop() {
    let pc = pc();
    let mut c = Client::new(&pc);
    c.ask("write_plan", clone_args(&pc));
    // the pause comes before the first call on the target, so the job waits
    let gate = pc.fake.faults.lock().unwrap();
    let id = c.start("write_apply", json!({"write": 1}));
    c.send(&json!({"v": 1, "id": id, "req": "read_say", "word": "pause"}).to_string());
    let other = c.start("write_plan", clone_args(&pc));
    let v = loop {
        let v = c.next();
        if v["id"] == other { break v }
    };
    assert_eq!(code(&v), "busy");
    drop(gate);
    std::thread::sleep(Duration::from_millis(300));
    assert!(c.from.try_iter().all(|v| v["event"] == "progress"), "the job did not wait");
    c.send(&json!({"v": 1, "id": id + 77, "req": "read_stop"}).to_string());     // another number stops nothing
    c.send(&json!({"v": 1, "id": id, "req": "read_say", "word": "resume"}).to_string());
    assert_eq!(c.end(id).1["event"], "done");

    // a stop in the middle leaves no table, and the session goes on
    c.ask("write_plan", clone_args(&pc));
    let at = pc.fake.faults.lock().unwrap().calls + 20;
    pc.fake.faults.lock().unwrap().stop_at = Some(at);
    let gate = pc.fake.faults.lock().unwrap();
    let id = c.start("write_apply", json!({"write": 2}));
    c.send(&json!({"v": 1, "id": id, "req": "read_stop"}).to_string());
    std::thread::sleep(Duration::from_millis(100));
    drop(gate);
    assert_eq!(c.end(id).1["event"], "stopped");
    let p = c.ask("write_plan", clone_args(&pc));
    assert_eq!(p["write"], 3, "{p}");
}

/// The app went away in the middle of a job: the job stops at a safe place, and the target shows no half table.
#[test]
fn the_end_of_the_input_stops_a_job() {
    let pc = pc();
    let mut c = Client::new(&pc);
    c.ask("write_plan", clone_args(&pc));
    let gate = pc.fake.faults.lock().unwrap();
    c.start("write_apply", json!({"write": 1}));
    c.to = None;
    std::thread::sleep(Duration::from_millis(100));
    drop(gate);
    c.thread.take().unwrap().join().unwrap();
    let last = c.from.try_iter().last().unwrap();
    assert_eq!(last["event"], "stopped", "{last}");
    assert!(!has_table(&pc.fake.data("target"), 512));
}

// ---- the program, with files as disks --------------------------------------------------------------------------------------------

#[cfg(feature = "devtools")]
#[test]
fn the_program_clones_files() {
    use std::process::{Command, Stdio};
    let exe = env!("CARGO_BIN_EXE_ConquerorDiskWrite");
    let folder = std::env::temp_dir().join(format!("cq-session-{}", std::process::id()));
    std::fs::create_dir_all(&folder).unwrap();
    let (a, b) = (folder.join("a.img"), folder.join("b.img"));
    std::fs::write(&a, source_disk()).unwrap();
    std::fs::write(&b, dirt(48 * MIB)).unwrap();
    let disk = |p: &std::path::Path| json!({"image": p.to_str().unwrap(), "sector": 512});
    let mut run = Command::new(exe).arg("session").stdin(Stdio::piped()).stdout(Stdio::piped()).spawn().unwrap();
    let mut to = run.stdin.take().unwrap();
    let mut from = std::io::BufRead::lines(std::io::BufReader::new(run.stdout.take().unwrap())).map(|l| serde_json::from_str::<Value>(&l.unwrap()).unwrap());
    let first = from.next().unwrap();
    if first["code"] == "unsupported" {
        return; // Windows as an administrator: ConquerorAdmin has the session
    }
    assert_eq!(first["event"], "ready", "{first}");
    let plan = json!({"v": 1, "id": 1, "req": "read", "op": "write_plan", "args": {"op": "clone", "source": {"disk": disk(&a)}, "targets": [disk(&b)], "options": {"mode": "used", "check": true}}});
    writeln!(to, "{plan}").unwrap();
    let v = from.next().unwrap();
    assert!(v["event"] == "done" && v["can_apply"] == true, "{v}");
    writeln!(to, "{}", json!({"v": 1, "id": 2, "req": "read", "op": "write_apply", "args": {"write": v["write"]}})).unwrap();
    let v = from.find(|v| v["event"] != "progress").unwrap();
    assert!(v["event"] == "done" && v["result"]["checked"] == true, "{v}");
    drop(to);
    assert!(run.wait().unwrap().success());
    assert_eq!(partitions(&std::fs::read(&b).unwrap(), 512), partitions(&source_disk(), 512));
    let bad = Command::new(exe).args(["session", "more"]).stdin(Stdio::null()).output().unwrap();
    assert!(!bad.status.success());
    std::fs::remove_dir_all(&folder).unwrap();
}
