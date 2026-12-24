//! A system of disks in memory for the tests of the writer. It can stop, die with a loss of the writes that were not flushed, fail a
//! write, lie in a read and have bad sectors. It never touches a real disk.
#![allow(dead_code)]
use std::any::Any;
use std::collections::BTreeMap;
use std::io::{self, Write};
use std::sync::atomic::Ordering;
use std::sync::{Arc, Mutex};

use conqueror_disk::dev::Dev;
use conqueror_disk::job::{Fail, Out};
use conqueror_disk::table::{self, Style};
use conqueror_disk::write::dev::{Facts, Mount, Sys, WriteDev};
use conqueror_disk::write::purge::Wire;
use conqueror_disk::write::{self, tables, Control};
use serde_json::{json, Value};

use crate::common::{self, parts, Rng};

pub const MIB: u64 = 1 << 20;

#[derive(Default)]
pub struct Disk {
    pub data: Vec<u8>,
    /// What stays after a loss of power: the data at the last flush.
    pub durable: Vec<u8>,
    pending: Vec<(u64, Vec<u8>)>,
    pub sector: u32,
    /// (offset, length) of each write.
    pub writes: Vec<(u64, u64)>,
    pub facts: Facts,
    /// Reads of these ranges fail.
    pub bad: Vec<(u64, u64)>,
    /// A read through the writer gives a changed byte at these places.
    pub lies: Vec<u64>,
    /// Each write from this call on fails.
    pub fail_from: Option<usize>,
    /// The first sector of a write that fails is still new on the disk.
    pub tears: bool,
    /// A write in these ranges fails.
    pub bad_writes: Vec<(u64, u64)>,
    /// A read through the writer in these ranges fails.
    pub bad_reads: Vec<(u64, u64)>,
    /// The disk says "yes" to each write in these ranges and keeps its old data.
    pub ignores: Vec<(u64, u64)>,
    /// From this call on the disk is gone, with the error of the system for that.
    pub gone_from: Option<usize>,
    /// The ranges that the writer locked.
    pub locks: Vec<(u64, u64)>,
}

fn hit(list: &[(u64, u64)], offset: u64, len: usize) -> bool {
    list.iter().any(|b| b.0 < offset + len as u64 && offset < b.0 + b.1)
}
impl Disk {
    fn gone(&self, calls: usize) -> io::Result<()> {
        // ERROR_DEVICE_NOT_CONNECTED, ENODEV
        let code = if cfg!(windows) { 1167 } else { 19 };
        if self.gone_from.is_some_and(|n| calls >= n) { Err(io::Error::from_raw_os_error(code)) } else { Ok(()) }
    }
}

#[derive(Default)]
pub struct Faults {
    pub calls: usize,
    /// The job gets "stop" at this call on a target.
    pub stop_at: Option<usize>,
    /// The power goes at this call: the writes that were not flushed stay in part, in any order.
    pub die_at: Option<usize>,
    pub dead: bool,
    pub seed: u64,
}

#[derive(Clone)]
pub struct Fake {
    pub disks: Arc<Mutex<BTreeMap<String, Arc<Mutex<Disk>>>>>,
    pub faults: Arc<Mutex<Faults>>,
    pub control: Arc<Control>,
    pub random: Arc<Mutex<Rng>>,
    /// The ranges of each target with the volume of the image.
    pub holds: Arc<Mutex<Vec<(u64, u64)>>>,
    /// Another disk comes to this path at the open for writing.
    pub swap: Arc<Mutex<Option<String>>>,
    /// The facts of each disk from its open for writing on.
    pub late: Arc<Mutex<Option<Facts>>>,
    /// The path for the commands of a disk.
    pub wires: Arc<Mutex<BTreeMap<String, MakeWire>>>,
}
pub type MakeWire = Box<dyn Fn() -> Wire + Send>;

impl Default for Fake {
    fn default() -> Fake {
        Fake { disks: Default::default(), faults: Default::default(), control: Default::default(), random: Arc::new(Mutex::new(Rng(99))), holds: Default::default(), swap: Default::default(), late: Default::default(), wires: Default::default() }
    }
}

impl Fake {
    pub fn add(&self, name: &str, data: Vec<u8>, sector: u32) {
        let facts = Facts { serials: vec![name.into()], model: "fake".into(), size: data.len() as u64, sector, ..Default::default() };
        let disk = Disk { durable: data.clone(), data, sector, facts, ..Default::default() };
        self.disks.lock().unwrap().insert(name.into(), Arc::new(Mutex::new(disk)));
    }
    pub fn disk(&self, name: &str) -> Arc<Mutex<Disk>> {
        self.disks.lock().unwrap()[name].clone()
    }
    pub fn data(&self, name: &str) -> Vec<u8> {
        self.disk(name).lock().unwrap().data.clone()
    }
    /// The disk as a request names it.
    pub fn request_disk(&self, name: &str) -> Value {
        let disk = self.disk(name);
        let d = disk.lock().unwrap();
        let dev = common::Patched { base: Arc::new(d.data.clone()), patches: BTreeMap::new(), sector: d.sector };
        let t = table::read(&dev);
        let guid = match t.style {
            Style::Gpt => t.gpt().map(|g| table::guid_text(&g.header.disk_guid)),
            Style::Mbr => t.mbr.as_ref().map(|m| format!("{:08x}", m.disk_signature)),
            Style::None => None,
        };
        let style = if t.style == Style::None { "blank" } else { t.style.name() };
        json!({"path": name, "expect": {"serial": name, "model": "fake", "size": d.data.len(), "sector": d.sector, "guid": guid, "style": style,
            "layout": tables::layout_hash(&dev).unwrap()}})
    }
    /// The disk as a request names it, from the answer of `identify`: with the bad sectors of the disk.
    pub fn identified(&self, name: &str) -> Value {
        let i = self.identify(name);
        if i["event"] == "error" {
            return self.request_disk(name);
        }
        json!({"path": name, "expect": {"serial": name, "model": "fake", "size": i["size"], "sector": i["sector"], "guid": i["guid"], "style": i["style"], "layout": i["layout"]}})
    }
    /// A new run: the faults and the stop are gone, the disks stay.
    pub fn again(&mut self) {
        self.faults = Default::default();
        self.control = Default::default();
    }
    pub fn run(&self, request: &Value) -> Vec<Value> {
        let sink = Sink::default();
        let out: Out = Arc::new(Mutex::new(Box::new(sink.clone())));
        write::run(self, &request.to_string(), &self.control, &out);
        let text = String::from_utf8(sink.0.lock().unwrap().clone()).unwrap();
        text.lines().map(|l| serde_json::from_str(l).unwrap()).collect()
    }
    pub fn identify(&self, path: &str) -> Value {
        self.run(&json!({"v": 1, "do": "identify", "path": path})).pop().unwrap()
    }
    /// The plan, and then the apply of it. The last event.
    pub fn apply(&self, mut request: Value) -> Value {
        request["v"] = json!(1);
        request["do"] = json!("plan");
        let plan = self.run(&request).pop().unwrap();
        if plan["event"] != "plan" || plan["can_apply"] != true {
            return plan;
        }
        request["do"] = json!("apply");
        request["plan"] = plan["plan"].clone();
        self.run(&request).pop().unwrap()
    }
    pub fn plan(&self, mut request: Value) -> Value {
        request["v"] = json!(1);
        request["do"] = json!("plan");
        self.run(&request).pop().unwrap()
    }

    /// One call on a target. An error when the power is gone.
    fn call(&self) -> io::Result<()> {
        let mut f = self.faults.lock().unwrap();
        f.calls += 1;
        if f.stop_at == Some(f.calls) {
            self.control.stop.store(true, Ordering::Relaxed);
        }
        if f.die_at == Some(f.calls) {
            f.dead = true;
            let mut rng = Rng(f.seed * 2 + 1);
            for disk in self.disks.lock().unwrap().values() {
                let mut d = disk.lock().unwrap();
                let mut lost = std::mem::take(&mut d.pending);
                let mut kept = d.durable.clone();
                while !lost.is_empty() {
                    let (at, data) = lost.swap_remove(rng.below(lost.len() as u64) as usize);
                    if rng.below(2) == 0 {
                        kept[at as usize..at as usize + data.len()].copy_from_slice(&data);
                    }
                }
                d.data = kept.clone();
                d.durable = kept;
            }
        }
        if f.dead { Err(io::Error::other("the power is gone")) } else { Ok(()) }
    }
}

struct Memory {
    disk: Arc<Mutex<Disk>>,
}
impl Dev for Memory {
    fn size(&self) -> u64 {
        self.disk.lock().unwrap().data.len() as u64
    }
    fn sector(&self) -> u32 {
        self.disk.lock().unwrap().sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let d = self.disk.lock().unwrap();
        let end = offset + buf.len() as u64;
        if d.bad.iter().any(|b| b.0 < end && offset < b.0 + b.1) {
            return Err(io::Error::other("a bad sector"));
        }
        let data = d.data.get(offset as usize..end as usize).ok_or(io::ErrorKind::UnexpectedEof)?;
        buf.copy_from_slice(data);
        Ok(())
    }
}

struct Target {
    fake: Fake,
    disk: Arc<Mutex<Disk>>,
}
impl WriteDev for Target {
    fn size(&self) -> u64 {
        self.disk.lock().unwrap().data.len() as u64
    }
    fn sector(&self) -> u32 {
        self.disk.lock().unwrap().sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        self.fake.call()?;
        let calls = self.fake.faults.lock().unwrap().calls;
        let d = self.disk.lock().unwrap();
        let end = offset + buf.len() as u64;
        d.gone(calls)?;
        if hit(&d.bad_reads, offset, buf.len()) {
            return Err(io::Error::other("a bad sector"));
        }
        buf.copy_from_slice(d.data.get(offset as usize..end as usize).ok_or(io::ErrorKind::UnexpectedEof)?);
        for at in d.lies.iter().filter(|a| **a >= offset && **a < end) {
            buf[(at - offset) as usize] ^= 1;
        }
        Ok(())
    }
    fn write_at(&self, offset: u64, buf: &[u8]) -> io::Result<()> {
        self.fake.call()?;
        let calls = self.fake.faults.lock().unwrap().calls;
        let mut d = self.disk.lock().unwrap();
        if d.fail_from.is_some_and(|n| calls >= n) {
            if d.tears {
                let n = d.sector as usize;
                d.data[offset as usize..offset as usize + n].copy_from_slice(&buf[..n]);
            }
            return Err(io::Error::other("a write fault"));
        }
        d.gone(calls)?;
        if hit(&d.bad_writes, offset, buf.len()) {
            return Err(io::Error::other("a bad sector"));
        }
        let sector = u64::from(d.sector);
        assert!(offset % sector == 0 && buf.len() as u64 % sector == 0, "a write that is not in whole sectors");
        let mut new = buf.to_vec();
        for (at, len) in &d.ignores {
            let (from, to) = ((*at).max(offset), (at + len).min(offset + buf.len() as u64));
            if from < to {
                new[(from - offset) as usize..(to - offset) as usize].copy_from_slice(&d.data[from as usize..to as usize]);
            }
        }
        d.data[offset as usize..offset as usize + buf.len()].copy_from_slice(&new);
        d.pending.push((offset, new));
        d.writes.push((offset, buf.len() as u64));
        Ok(())
    }
    fn flush(&self) -> io::Result<()> {
        self.fake.call()?;
        let mut d = self.disk.lock().unwrap();
        for (at, data) in std::mem::take(&mut d.pending) {
            d.durable[at as usize..at as usize + data.len()].copy_from_slice(&data);
        }
        Ok(())
    }
    fn lock(&self, ranges: &[(u64, u64)]) -> Result<(), Fail> {
        self.disk.lock().unwrap().locks.extend(ranges);
        Ok(())
    }
    fn forget(&self) -> Result<(), Fail> {
        Ok(())
    }
    fn reread(&self) -> Result<(), Fail> {
        Ok(())
    }
}

impl Sys for Fake {
    fn facts(&self, path: &str) -> Result<Facts, Fail> {
        let disks = self.disks.lock().unwrap();
        let disk = disks.get(path).ok_or_else(|| Fail::new("io", "no such disk"))?;
        let facts = disk.lock().unwrap().facts.clone();
        Ok(facts)
    }
    fn open(&self, path: &str, _: u32) -> Result<Arc<dyn Dev>, Fail> {
        Ok(Arc::new(Memory { disk: self.disk(path) }))
    }
    fn open_write(&self, path: &str, _: u32) -> Result<Box<dyn WriteDev>, Fail> {
        if self.swap.lock().unwrap().as_deref() == Some(path) {
            self.disk(path).lock().unwrap().facts.serials = vec!["another disk".into()];
        }
        if let Some(f) = self.late.lock().unwrap().clone() {
            self.disk(path).lock().unwrap().facts = f;
        }
        Ok(Box::new(Target { fake: self.clone(), disk: self.disk(path) }))
    }
    fn open_volume(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
        self.open(path, sector)
    }
    fn same(&self, a: &str, b: &str) -> bool {
        a == b
    }
    fn holds(&self, _: &str, _: &str) -> Vec<(u64, u64)> {
        self.holds.lock().unwrap().clone()
    }
    fn lock_source(&self, _: &str, m: &Mount) -> Result<Box<dyn Any + Send + Sync>, Fail> {
        if m.name.contains("busy") { Err(Fail::new("locked", "in use")) } else { Ok(Box::new(())) }
    }
    fn commands(&self, path: &str) -> Result<Wire, Fail> {
        self.wires.lock().unwrap().get(path).map(|w| w()).ok_or_else(|| Fail::unsupported("no commands here"))
    }
    fn random(&self, buf: &mut [u8]) -> Result<(), Fail> {
        let mut r = self.random.lock().unwrap();
        buf.iter_mut().for_each(|b| *b = r.next() as u8);
        Ok(())
    }
}

#[derive(Clone, Default)]
pub struct Sink(pub Arc<Mutex<Vec<u8>>>);
impl Write for Sink {
    fn write(&mut self, b: &[u8]) -> io::Result<usize> {
        self.0.lock().unwrap().extend_from_slice(b);
        Ok(b.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

/// A target with other bytes at each place, so a write that should not be there shows.
pub fn dirt(len: u64) -> Vec<u8> {
    common::content(123, len as usize)
}

/// A GPT disk of `mib` MiB with these partitions: (first MiB, MiB, content). The content starts the partition.
pub fn gpt_disk(mib: u64, sector: u64, list: &[(u64, u64, &[u8])]) -> Vec<u8> {
    let per = MIB / sector;
    let ranges: Vec<(u64, u64, &str)> = list.iter().map(|p| (p.0 * per, (p.0 + p.1) * per - 1, "part")).collect();
    let mut d = parts::gpt((mib * per) as usize, sector as usize, &ranges);
    for (first, size, content) in list {
        let at = (first * MIB) as usize;
        assert!(content.len() as u64 <= size * MIB);
        d[at..at + content.len()].copy_from_slice(content);
    }
    d
}

/// The usual source of the tests: FAT16, ext4 and unknown bytes.
pub fn source_disk() -> Vec<u8> {
    let fat = common::fat::build(16).data;
    let ext = common::ext::build().data;
    let raw = common::content(5, (2 * MIB) as usize);
    let (a, b) = ((fat.len() as u64).div_ceil(MIB), (ext.len() as u64).div_ceil(MIB));
    gpt_disk(a + b + 5, 512, &[(1, a, &fat), (1 + a, b, &ext), (1 + a + b, 2, &raw)])
}

pub fn clone_request(fake: &Fake, targets: &[&str], options: Value) -> Value {
    let targets: Vec<Value> = targets.iter().map(|t| fake.request_disk(t)).collect();
    json!({"op": "clone", "source": fake.request_disk("source"), "targets": targets, "options": options})
}

/// True when some system would see a partition table.
pub fn has_table(data: &[u8], sector: u32) -> bool {
    let dev = common::Patched { base: Arc::new(data.to_vec()), patches: BTreeMap::new(), sector };
    data.get(510..512) == Some(&[0x55, 0xAA]) && table::read(&dev).style != Style::None
}

/// Each file of the file system in a range of a disk, with its content.
pub fn files(data: &[u8], start: u64, length: u64) -> BTreeMap<String, Vec<u8>> {
    let part = data[start as usize..(start + length) as usize].to_vec();
    let f = conqueror_disk::fs::open(common::Patched::new(part)).expect("a file system");
    common::walk(&*f, conqueror_disk::fs::Walk { deleted: false, system: false })
        .into_iter()
        .filter(|e| !e.folder)
        .map(|e| (e.path.clone(), common::read_all(&*f, &e)))
        .collect()
}

/// (start, length) of each partition of a disk.
pub fn partitions(data: &[u8], sector: u32) -> Vec<(u64, u64)> {
    let dev = common::Patched { base: Arc::new(data.to_vec()), patches: BTreeMap::new(), sector };
    table::read(&dev).partitions(&dev).iter().map(|p| (p.start, p.length)).collect()
}
