//! The request `care` of the session on Linux (docs/notes/disks-read-protocol.md): TRIM, the read-only state, the stop of the motor and the
//! levels of power and noise. None of them changes a file or a partition. On Windows, src/plat/win/disks_care.c does this work.
//!
//! This file has the parse and the commands to a disk. They go through `Port`, so the tests can be the disk. `linux_host.rs` finds the
//! devices and makes the calls of the system.
use std::io;

use serde_json::{json, Map, Value};

use crate::job::Fail;
use crate::smart::ata::word;
use crate::smart::bridge::{good, sat16, Data, Port};
use crate::smart::gate::Ata;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Care {
    /// Start and length of the partition.
    Trim(u64, u64),
    ReadOnly(bool),
    Sleep,
    /// The new levels, 0 (off) to 254. Without a level, it only reads.
    Power { apm: Option<u8>, aam: Option<u8> },
}
impl Care {
    /// The disk of the running system permits it.
    pub fn for_the_system(&self) -> bool {
        matches!(self, Care::Trim(..) | Care::Power { .. })
    }
    /// It only reads.
    pub fn reads(&self) -> bool {
        *self == Care::Power { apm: None, aam: None }
    }
}

/// `args` and `part` of a request.
pub fn parse(args: Option<&Value>, part: Option<&Value>) -> Result<Care, Fail> {
    let a = args.and_then(Value::as_object).ok_or_else(|| Fail::protocol("The request isn't valid."))?;
    let word = a.get("do").and_then(Value::as_str).unwrap_or_default();
    let known: &[&str] = match word {
        "trim" | "sleep" => &["do"],
        "state" => &["do", "offline", "read_only"],
        "power" => &["do", "apm", "aam"],
        "folder" => return Err(Fail::unsupported("Linux mounts a partition in a folder.")),
        _ => return Err(Fail::unsupported("The care isn't known.")),
    };
    if a.keys().any(|k| !known.contains(&k.as_str())) {
        return Err(Fail::protocol("The request has an unknown member."));
    }
    let level = |a: &Map<String, Value>, k: &str| match a.get(k) {
        None => Ok(None),
        Some(v) => v.as_u64().filter(|n| *n <= 254).map(|n| Some(n as u8)).ok_or_else(|| Fail::protocol("The level isn't valid.")),
    };
    match word {
        "trim" => {
            let n = |k: &str| part.and_then(|p| p.get(k)).and_then(Value::as_u64);
            let (start, length) = n("start").zip(n("length").filter(|l| *l > 0)).ok_or_else(|| Fail::protocol("The partition isn't valid."))?;
            Ok(Care::Trim(start, length))
        }
        "sleep" => Ok(Care::Sleep),
        "power" => Ok(Care::Power { apm: level(a, "apm")?, aam: level(a, "aam")? }),
        _ if a.contains_key("offline") => Err(Fail::unsupported("Linux has no offline state of a disk.")),
        _ => a.get("read_only").and_then(Value::as_bool).map(Care::ReadOnly).ok_or_else(|| Fail::protocol("The request has no state.")),
    }
}

/// The parts of a TRIM, so a stop does not have to wait for all of it: (start, length). The last one goes to the end of the file system.
/// `total` 0: one part, because the addresses of this file system are not places in it.
pub fn trim_parts(total: u64) -> Vec<(u64, u64)> {
    const GIB: u64 = 1 << 30;
    let step = (total / 100).next_multiple_of(GIB).max(GIB);
    let n = (total / step).max(1);
    (0..n).map(|i| (i * step, if i + 1 == n { u64::MAX - i * step } else { step })).collect()
}

fn ata(port: &dyn Port, command: u8, features: u8, count: u8, data: Option<&mut [u8]>) -> io::Result<usize> {
    let tf = Ata { command, features, count: u16::from(count), ..Ata::default() };
    match data {
        Some(d) => good(port, &sat16(&tf, true), Data::In(d), 30),
        None => good(port, &sat16(&tf, false), Data::None, 30),
    }
}

/// (power, noise) from IDENTIFY DEVICE, as `wd_care_levels` reads them. None: the disk has no such level. 0: it is off.
fn levels(id: &[u8]) -> (Option<u8>, Option<u8>) {
    let one = |bit: u16, at: usize| {
        let there = word(id, 83) & 0xC000 == 0x4000 && word(id, 83) & bit != 0;
        let value = if word(id, 86) & bit != 0 { word(id, at) as u8 } else { 0 };
        Some(value).filter(|v| there && *v <= 254)
    };
    (one(1 << 3, 91), one(1 << 9, 94))
}

/// Reads the levels, and sets the ones of the request.
pub fn power(port: &dyn Port, apm: Option<u8>, aam: Option<u8>) -> Result<Value, Fail> {
    let read = || {
        let mut id = [0u8; 512];
        match ata(port, 0xEC, 0, 1, Some(&mut id)) {
            Ok(512) => Ok(levels(&id)),
            _ => Err(Fail::unsupported("The disk doesn't tell its levels.")),
        }
    };
    let (mut p, mut n) = read()?;
    if apm.is_some() && p.is_none() || aam.is_some() && n.is_none() {
        return Err(Fail::unsupported("The disk doesn't have this level."));
    }
    let set = |level: Option<u8>, on: u8, off: u8, what: &str| match level {
        Some(v) => ata(port, 0xEF, if v == 0 { off } else { on }, v, None).map(|_| ()).map_err(|e| Fail::new("io", format!("The disk refused the {what} level: {e}"))),
        None => Ok(()),
    };
    set(apm, 0x05, 0x85, "power")?;
    set(aam, 0x42, 0xC2, "noise")?;
    if apm.is_some() || aam.is_some() {
        (p, n) = read()?;
    }
    Ok(json!({"apm": p.map_or(-1, i32::from), "aam": n.map_or(-1, i32::from)}))
}

/// First all bytes in its cache go to the disk, then the motor stops. The next access starts it again.
pub fn sleep(port: &dyn Port) -> Result<(), Fail> {
    good(port, &[0x35, 0, 0, 0, 0, 0, 0, 0, 0, 0], Data::None, 60).map_err(|e| Fail::new("io", format!("The disk didn't save its cache: {e}")))?;
    good(port, &[0x1B, 0, 0, 0, 0, 0], Data::None, 60)
        .or_else(|_| ata(port, 0xE0, 0, 0, None))
        .map(|_| ())
        .map_err(|e| Fail::unsupported(format!("The disk didn't stop its motor: {e}")))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::smart::bridge::Reply;
    use std::sync::Mutex;

    /// A disk that keeps its levels, and the commands that it got.
    #[derive(Default)]
    struct Fake {
        id: Mutex<Vec<u8>>,
        got: Mutex<Vec<Vec<u8>>>,
        /// The first byte of a command that the disk refuses.
        refuses: Vec<u8>,
    }
    fn put(id: &mut [u8], n: usize, v: u16) {
        id[n * 2..n * 2 + 2].copy_from_slice(&v.to_le_bytes());
    }
    impl Fake {
        fn new(apm: Option<u16>, aam: Option<u16>) -> Fake {
            let mut id = vec![0; 512];
            put(&mut id, 83, 0x4000 | u16::from(apm.is_some()) << 3 | u16::from(aam.is_some()) << 9);
            put(&mut id, 86, u16::from(apm.is_some_and(|v| v > 0)) << 3 | u16::from(aam.is_some_and(|v| v > 0)) << 9);
            put(&mut id, 91, 0x4000 | apm.unwrap_or(0));
            put(&mut id, 94, 0x8000 | aam.unwrap_or(0));
            Fake { id: Mutex::new(id), ..Fake::default() }
        }
    }
    impl Port for Fake {
        fn send(&self, cdb: &[u8], data: Data, _: u32) -> io::Result<Reply> {
            self.got.lock().unwrap().push(cdb.to_vec());
            let mut id = self.id.lock().unwrap();
            if self.refuses.contains(&cdb[0]) {
                return Ok(Reply { status: 2, got: 0, sense: vec![0x70, 0, 5, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x20, 0] });
            }
            if cdb[0] == 0x85 && cdb[14] == 0xEF {
                let (bit, at, on) = match cdb[4] {
                    0x05 | 0x85 => (3, 91, cdb[4] == 0x05),
                    _ => (9, 94, cdb[4] == 0x42),
                };
                let w = word(&id, 86) & !(1 << bit) | u16::from(on) << bit;
                put(&mut id, 86, w);
                put(&mut id, at, u16::from(cdb[6]));
            }
            if let Data::In(d) = data {
                d.copy_from_slice(&id);
                return Ok(Reply { status: 0, got: 512, sense: Vec::new() });
            }
            // the registers after a command without data: "recovered error"
            Ok(Reply { status: 2, got: 0, sense: vec![0x72, 1, 0, 0x1D] })
        }
    }

    #[test]
    fn requests() {
        let part = json!({"number": 2, "start": 4096, "length": 8192});
        assert_eq!(parse(Some(&json!({"do": "trim"})), Some(&part)).unwrap(), Care::Trim(4096, 8192));
        assert_eq!(parse(Some(&json!({"do": "state", "read_only": true})), None).unwrap(), Care::ReadOnly(true));
        assert_eq!(parse(Some(&json!({"do": "sleep"})), None).unwrap(), Care::Sleep);
        assert_eq!(parse(Some(&json!({"do": "power", "aam": 128})), None).unwrap(), Care::Power { apm: None, aam: Some(128) });
        assert!(parse(Some(&json!({"do": "power"})), None).unwrap().reads());
        for (a, want) in [
            (json!({"do": "trim"}), "protocol"),
            (json!({"do": "trim", "path": "/"}), "protocol"),
            (json!({"do": "state"}), "protocol"),
            (json!({"do": "state", "read_only": 1}), "protocol"),
            (json!({"do": "state", "offline": true}), "unsupported"),
            (json!({"do": "power", "apm": 255}), "protocol"),
            (json!({"do": "power", "apm": -1}), "protocol"),
            (json!({"do": "folder", "folder": "/x", "on": true}), "unsupported"),
            (json!({"do": "erase"}), "unsupported"),
            (json!([]), "protocol"),
        ] {
            assert_eq!(parse(Some(&a), None).unwrap_err().code, want, "{a}");
        }
    }

    #[test]
    fn the_parts_of_a_trim() {
        const GIB: u64 = 1 << 30;
        for total in [0, 4096, GIB - 1, GIB, 10 * GIB + 5, 250 * GIB, 8000 * GIB + 1] {
            let parts = trim_parts(total);
            assert!(!parts.is_empty() && parts.len() <= 101, "{total}");
            assert!(parts.windows(2).all(|w| w[0].0 + w[0].1 == w[1].0) && parts[0].0 == 0, "{total}");
            let last = parts[parts.len() - 1];
            // Linux refuses a start behind the end of the file system
            assert!(last.0 + last.1 == u64::MAX && (last.0 < total || last.0 == 0), "{total}");
        }
    }

    #[test]
    fn levels_of_a_disk() {
        let d = Fake::new(Some(128), Some(0));
        assert_eq!(power(&d, None, None).unwrap(), json!({"apm": 128, "aam": 0}));
        assert!(d.got.lock().unwrap().iter().all(|c| c[14] == 0xEC), "a read changes nothing");
        assert_eq!(power(&d, Some(0), Some(254)).unwrap(), json!({"apm": 0, "aam": 254}));
        let sent: Vec<(u8, u8, u8)> = d.got.lock().unwrap().iter().filter(|c| c[14] == 0xEF).map(|c| (c[4], c[6], c[2])).collect();
        assert_eq!(sent, [(0x85, 0, 0x20), (0x42, 254, 0x20)]);
        let d = Fake::new(None, Some(200));
        assert_eq!(power(&d, None, None).unwrap(), json!({"apm": -1, "aam": 200}));
        assert_eq!(power(&d, Some(1), Some(128)).unwrap_err().code, "unsupported");
        assert!(d.got.lock().unwrap().iter().all(|c| c[14] == 0xEC));
        assert_eq!(power(&Fake { refuses: vec![0x85], ..Fake::default() }, None, None).unwrap_err().code, "unsupported");
        // bytes that are not the answer of an ATA disk
        assert_eq!(levels(&[0xFF; 512]), (None, None));
        assert_eq!(levels(&[]), (None, None));
    }

    #[test]
    fn the_motor_stops_after_the_cache_is_saved() {
        let first = |d: &Fake| d.got.lock().unwrap().iter().map(|c| c[0]).collect::<Vec<_>>();
        let d = Fake::default();
        sleep(&d).unwrap();
        assert_eq!(first(&d), [0x35, 0x1B]);
        assert_eq!(d.got.lock().unwrap()[1][4], 0, "START 0");
        let d = Fake { refuses: vec![0x1B], ..Fake::default() };
        sleep(&d).unwrap();
        assert_eq!(first(&d), [0x35, 0x1B, 0x85]);
        assert_eq!(d.got.lock().unwrap()[2][14], 0xE0);
        let d = Fake { refuses: vec![0x35], ..Fake::default() };
        assert_eq!(sleep(&d).unwrap_err().code, "io");
        assert_eq!(first(&d), [0x35], "no stop when the cache isn't saved");
        assert_eq!(sleep(&Fake { refuses: vec![0x1B, 0x85], ..Fake::default() }).unwrap_err().code, "unsupported");
    }
}
