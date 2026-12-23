//! `smart` and `selftest`: the health of ATA, NVMe and SCSI disks. Each command goes through the gate (gate.rs).
pub mod ata;
pub mod bridge;
pub mod gate;
pub mod health;
pub mod nvme;
pub mod scsi;

#[cfg(target_os = "linux")]
pub(crate) mod linux;
#[cfg(target_os = "linux")]
use linux as plat;
#[cfg(all(target_os = "linux", feature = "write"))]
pub use linux::port;
#[cfg(windows)]
mod win;
#[cfg(windows)]
use win as plat;

use std::io;

use serde_json::{json, Value};

use crate::job::{DiskRef, Fail, Job};
use bridge::Bridge;
use gate::{Ata, Gate};
use health::{Health, Row, SelfTest};

/// How to talk to a disk.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Style {
    /// The ATA call of the system.
    Ata,
    /// ATA inside SCSI.
    Bridged(Bridge),
    /// The NVMe call of the system, or NVMe behind a bridge.
    Nvme(Option<Bridge>),
    Scsi,
}

/// The type of connection that the system tells.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Bus {
    Ata,
    Nvme,
    Usb,
    /// SAS, SCSI, RAID and others.
    Scsi,
    /// Virtual disks and cards: they have no health values.
    None,
}

/// The ways to try, the best first. `vendor`: the USB vendor number of the bridge (0: not known). A vendor command goes only to a
/// bridge of that vendor.
pub fn styles(bus: Bus, vendor: u16) -> Vec<Style> {
    use Style::{Bridged, Nvme, Scsi};
    match bus {
        Bus::Nvme => vec![Nvme(None)],
        Bus::Ata => vec![Style::Ata, Bridged(Bridge::Sat16)],
        Bus::Scsi => vec![Bridged(Bridge::Sat16), Scsi],
        Bus::None => vec![],
        Bus::Usb => {
            let mut s = vec![Bridged(Bridge::Sat16)];
            match vendor {
                // JMicron: its NVMe bridges use the opcode of SAT (12), so SAT (12) does not go to a JMicron bridge
                0x152D => s.extend([Nvme(Some(Bridge::NvmeJMicron)), Bridged(Bridge::JMicron)]),
                0x0BDA => s.extend([Nvme(Some(Bridge::NvmeRealtek)), Bridged(Bridge::Sat12)]),
                0x174C => s.extend([Nvme(Some(Bridge::NvmeAsmedia)), Bridged(Bridge::Sat12)]),
                0x04B4 => s.extend([Bridged(Bridge::Sat12), Bridged(Bridge::Cypress)]),
                0x04FC => s.extend([Bridged(Bridge::Sat12), Bridged(Bridge::Sunplus)]),
                _ => s.push(Bridged(Bridge::Sat12)),
            }
            s.push(Scsi);
            s
        }
    }
}

/// What the system gives for one disk: the ways to talk to it.
pub struct Found {
    pub tries: Vec<(Style, Gate)>,
    /// No moving parts. None: not known.
    pub ssd: Option<bool>,
    pub sector: u64,
}

/// A disk that answered.
pub struct Disk {
    pub gate: Gate,
    pub style: Style,
    pub identity: Option<ata::Identity>,
    pub controller: Option<nvme::Controller>,
    pub ssd: bool,
    pub sector: u64,
}

fn damaged() -> Fail {
    Fail::new("io", "The disk sent data that isn't valid.")
}

fn identify(gate: &Gate) -> io::Result<Vec<u8>> {
    let mut b = vec![0u8; 512];
    gate.ata(&Ata { command: 0xEC, count: 1, ..Ata::default() }, &mut b)?;
    Ok(b)
}

/// One SMART command that returns a block.
fn smart_block(gate: &Gate, feature: u8, log: u8) -> io::Result<Vec<u8>> {
    let mut b = vec![0u8; 512];
    gate.ata(&Ata { command: 0xB0, features: feature, count: 1, lba: 0xC24F00 | u64::from(log), device: 0 }, &mut b)?;
    Ok(b)
}

/// SMART STATUS: Some(true) when the disk says that it will fail.
fn smart_status(gate: &Gate) -> Option<bool> {
    let r = gate.ata(&Ata { command: 0xB0, features: 0xDA, lba: 0xC24F00, ..Ata::default() }, &mut []).ok()?;
    match r.lba >> 8 & 0xFFFF {
        0x2CF4 => Some(true),
        0xC24F => Some(false),
        _ => None,
    }
}

fn log_page(gate: &Gate, page: u8) -> Vec<u8> {
    let mut b = vec![0u8; 4096];
    // PC 01: the values of now
    let cdb = [0x4D, 0, 0x40 | page, 0, 0, 0, 0, (b.len() >> 8) as u8, b.len() as u8, 0];
    match gate.scsi(&cdb, &mut b) {
        Ok(n) => b.truncate(n),
        Err(_) => b.clear(),
    }
    b
}

/// Finds the way that the disk answers.
pub fn probe(found: Found) -> Result<Disk, Fail> {
    let Found { tries, ssd, sector } = found;
    let mut first: Option<io::Error> = None;
    for (style, gate) in tries {
        let mut identity = None;
        let mut controller = None;
        let answered = match style {
            Style::Ata | Style::Bridged(_) => identify(&gate).map(|b| identity = ata::identify(&b)).map(|()| identity.is_some()),
            Style::Nvme(_) => {
                let mut b = vec![0u8; 4096];
                gate.nvme_identify(1, 0, &mut b).map(|()| controller = nvme::controller(&b)).map(|()| controller.is_some())
            }
            Style::Scsi => {
                let mut b = [0u8; 36];
                gate.scsi(&[0x12, 0, 0, 0, 36, 0], &mut b).map(|n| n >= 8)
            }
        };
        match answered {
            Ok(true) => {
                let ssd = identity.as_ref().and_then(|i| i.rpm).map(|r| r == 0).or(ssd).unwrap_or(false);
                return Ok(Disk { gate, style, identity, controller, ssd, sector });
            }
            Ok(false) => {}
            Err(e) => {
                first.get_or_insert(e);
            }
        }
    }
    match first {
        Some(e) if e.kind() == io::ErrorKind::PermissionDenied => Err(e.into()),
        _ => Err(Fail::unsupported("This disk or its adapter doesn't give health values.")),
    }
}

/// The disk of a request, ready for commands.
pub fn open(d: &DiskRef) -> Result<Disk, Fail> {
    if d.image.is_some() {
        return Err(Fail::unsupported("A disk image has no health values."));
    }
    probe(plat::open(d)?)
}

/// The facts of an ATA disk that need rights: the answer of the disk, its native size and its size before a configuration change.
pub struct Areas {
    pub native_sectors: Option<u64>,
    pub dco_sectors: Option<u64>,
}

impl Disk {
    pub fn kind(&self) -> &'static str {
        match self.style {
            Style::Ata | Style::Bridged(_) => "ata",
            Style::Nvme(_) => "nvme",
            Style::Scsi => "scsi",
        }
    }

    /// READ NATIVE MAX and DCO IDENTIFY. Both only read.
    pub fn areas(&self) -> Areas {
        let none = Areas { native_sectors: None, dco_sectors: None };
        let Some(id) = &self.identity else { return none };
        let native_sectors = if id.hpa {
            let command = if id.lba48 { 0x27 } else { 0xF8 };
            let r = self.gate.ata(&Ata { command, device: 0x40, ..Ata::default() }, &mut []);
            r.ok().map(|r| r.lba + 1).filter(|n| *n >= id.sectors)
        } else {
            None
        };
        let dco_sectors = if id.dco {
            let mut b = vec![0u8; 512];
            let r = self.gate.ata(&Ata { command: 0xB1, features: 0xC2, count: 1, ..Ata::default() }, &mut b);
            r.ok().and_then(|_| ata::dco_sectors(&b)).filter(|n| *n >= id.sectors)
        } else {
            None
        };
        Areas { native_sectors, dco_sectors }
    }

    /// The summary and the table of values.
    pub fn health(&self) -> Result<(Health, Vec<Row>), Fail> {
        match self.style {
            Style::Ata | Style::Bridged(_) => {
                let id = self.identity.clone().unwrap_or_default();
                let data = smart_block(&self.gate, 0xD0, 0).map_err(|e| {
                    if !id.smart {
                        Fail::unsupported("This disk has no SMART values.")
                    } else if !id.smart_on {
                        Fail::unsupported("SMART is turned off on this disk.")
                    } else {
                        e.into()
                    }
                })?;
                let limits = smart_block(&self.gate, 0xD1, 0).ok();
                ata::smart(&data, limits.as_deref(), smart_status(&self.gate), self.ssd, &id.model).ok_or_else(damaged)
            }
            Style::Nvme(_) => {
                let mut b = vec![0u8; 512];
                self.gate.nvme_log(0x02, 0xFFFF_FFFF, &mut b)?;
                nvme::health(&b).ok_or_else(damaged)
            }
            Style::Scsi => {
                let mut defects = [0u8; 8];
                let cdb = [0x37, 0, 0x0D, 0, 0, 0, 0, 0, 8, 0];
                let got = self.gate.scsi(&cdb, &mut defects).unwrap_or(0);
                let pages = scsi::Pages {
                    write_errors: log_page(&self.gate, 0x02),
                    read_errors: log_page(&self.gate, 0x03),
                    verify_errors: log_page(&self.gate, 0x05),
                    temperature: log_page(&self.gate, 0x0D),
                    start_stop: log_page(&self.gate, 0x0E),
                    endurance: log_page(&self.gate, 0x11),
                    background: log_page(&self.gate, 0x15),
                    exceptions: log_page(&self.gate, 0x2F),
                    grown_defects: scsi::defect_count(&defects[..got]),
                };
                scsi::health(&pages).ok_or_else(|| Fail::unsupported("This disk doesn't give health values."))
            }
        }
    }

    /// The state of the self-test and the list of results.
    pub fn selftest(&self) -> Result<SelfTest, Fail> {
        let none = || Fail::unsupported("This disk has no self-test.");
        match self.style {
            Style::Ata | Style::Bridged(_) => {
                let data = smart_block(&self.gate, 0xD0, 0).map_err(|_| none())?;
                let mut t = ata::selftest_status(&data).ok_or_else(damaged)?;
                t.supported |= self.identity.as_ref().is_some_and(|i| i.selftest);
                if !t.supported {
                    return Err(none());
                }
                if let Ok(log) = smart_block(&self.gate, 0xD5, 0x06) {
                    t.log = ata::selftest_log(&log, self.sector);
                }
                Ok(t)
            }
            Style::Nvme(bridge) => {
                let c = self.controller.as_ref().filter(|c| c.selftest && bridge.is_none()).ok_or_else(none)?;
                let mut b = vec![0u8; 564];
                self.gate.nvme_log(0x06, 0xFFFF_FFFF, &mut b)?;
                let mut t = nvme::selftest_log(&b, self.sector).ok_or_else(damaged)?;
                t.minutes_short = Some(2);
                t.minutes_long = Some(c.long_minutes).filter(|m| *m > 0);
                Ok(t)
            }
            Style::Scsi => {
                let page = log_page(&self.gate, 0x10);
                if page.len() < 4 {
                    return Err(none());
                }
                let mut t = scsi::selftest_log(&page, self.sector);
                let mut sense = [0u8; 18];
                if self.gate.scsi(&[0x03, 0, 0, 0, 18, 0], &mut sense).is_ok() {
                    if let Some(p) = scsi::progress(&sense) {
                        t.running = true;
                        t.percent_done = Some(p);
                    }
                }
                Ok(t)
            }
        }
    }

    /// Starts a self-test in the background (`long` or short), or stops it (`None`).
    pub fn selftest_command(&self, long: Option<bool>) -> Result<(), Fail> {
        match self.style {
            Style::Ata | Style::Bridged(_) => {
                let code = match long {
                    Some(false) => 0x01,
                    Some(true) => 0x02,
                    None => 0x7F,
                };
                self.gate.ata(&Ata { command: 0xB0, features: 0xD4, lba: 0xC24F00 | code, ..Ata::default() }, &mut [])?;
            }
            Style::Nvme(_) => {
                let code = match long {
                    Some(false) => 1,
                    Some(true) => 2,
                    None => 0xF,
                };
                self.gate.nvme_selftest(0xFFFF_FFFF, code)?;
            }
            Style::Scsi => {
                let code = match long {
                    Some(false) => 0x20,
                    Some(true) => 0x40,
                    None => 0x80,
                };
                self.gate.scsi(&[0x1D, code, 0, 0, 0, 0], &mut [])?;
            }
        }
        Ok(())
    }

    /// The rows and the `done` of `smart`.
    pub fn report(&self) -> Result<(Vec<Value>, Value), Fail> {
        let (health, rows) = self.health()?;
        let mut done = health.json();
        done["kind"] = json!(self.kind());
        done["selftest"] = match self.selftest() {
            Ok(t) => json!({"running": t.running, "percent_done": t.percent_done, "minutes_short": t.minutes_short,
                            "minutes_long": t.minutes_long}),
            Err(_) => Value::Null,
        };
        Ok((rows.iter().map(Row::json).collect(), done))
    }
}

pub fn run(job: &Job) -> Result<Value, Fail> {
    job.only(&[])?;
    let disk = open(job.disk()?)?;
    job.alive()?;
    let (rows, done) = disk.report()?;
    for row in rows {
        job.row(row);
    }
    Ok(done)
}

/// `selftest` on an open disk: the rows (the log, only for "status") and the `done`.
pub fn selftest_on(disk: &Disk, action: &str, long: bool) -> Result<(Vec<Value>, Value), Fail> {
    let before = disk.selftest()?;
    match action {
        "status" => {}
        "start" => {
            if before.running {
                return Err(Fail::new("busy", "A self-test is in work on this disk."));
            }
            disk.selftest_command(Some(long))?;
        }
        "stop" => disk.selftest_command(None)?,
        _ => return Err(Fail::protocol("The action is not known.")),
    }
    let now = if action == "status" { before } else { disk.selftest()? };
    let minutes = if long { now.minutes_long } else { now.minutes_short };
    let rows = if action == "status" {
        now.log.iter().map(|r| json!({"kind": r.kind, "result": r.result, "ok": r.ok, "hours": r.hours, "offset": r.offset})).collect()
    } else {
        Vec::new()
    };
    // some disks need a moment before they tell that the test runs
    let running = now.running || action == "start";
    Ok((rows, json!({"running": running, "percent_done": now.percent_done, "minutes": minutes})))
}

pub fn run_selftest(job: &Job) -> Result<Value, Fail> {
    job.only(&["action", "kind"])?;
    let action = job.text("action")?;
    if !["start", "stop", "status"].contains(&action) {
        return Err(Fail::protocol("The action is not known."));
    }
    let long = match job.args.get("kind").and_then(Value::as_str) {
        Some("long") => true,
        Some("short") | None if action != "start" => false,
        Some("short") => false,
        _ => return Err(Fail::protocol("The type of test is not known.")),
    };
    let disk = open(job.disk()?)?;
    job.alive()?;
    let (rows, done) = selftest_on(&disk, action, long)?;
    for row in rows {
        job.row(row);
    }
    Ok(done)
}
