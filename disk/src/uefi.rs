//! The start entries of UEFI: `EFI_LOAD_OPTION`, `BootOrder`, `BootNext`, `BootCurrent`, `Timeout` (UEFI specification, sections
//! "Load Options", "Device Path Protocol" and "Globally Defined Variables"). This file does not touch the firmware: `uefi_sys.rs` has
//! the calls of the systems. A damaged variable never stops the program: its entry has `readable` false.
use std::collections::BTreeMap;

use serde_json::{json, Value};

use crate::job::Fail;
use crate::table::guid_text;

/// NON_VOLATILE, BOOTSERVICE_ACCESS and RUNTIME_ACCESS: the attributes of each start variable that a system writes.
pub const ATTRIBUTES: u32 = 7;
pub const ACTIVE: u32 = 1;

const END: u8 = 0x7F;
const END_ENTIRE: u8 = 0xFF;
const MEDIA: u8 = 4;
const HARD_DRIVE: u8 = 1;
const FILE_PATH: u8 = 4;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Var {
    pub attributes: u32,
    pub data: Vec<u8>,
}

/// The variables of the firmware, in the GUID of the global variables.
pub trait Vars: Send {
    /// False: the PC started with BIOS, so it has no variables.
    fn uefi(&self) -> bool;
    /// The names `Boot####` that can exist. A system with no list function gives the usual numbers.
    fn list(&self) -> Result<Vec<String>, Fail>;
    /// None: there is no such variable.
    fn get(&self, name: &str) -> Result<Option<Var>, Fail>;
    /// Writes a variable, or removes it (None). Only the writer has this.
    fn set(&self, _name: &str, _var: Option<&Var>) -> Result<(), Fail> {
        Err(Fail::unsupported("This program does not write start variables."))
    }
}

pub fn boot_name(n: u16) -> String {
    format!("Boot{n:04X}")
}

/// The number of a name `Boot####` with four capital hexadecimal digits.
pub fn boot_number(name: &str) -> Option<u16> {
    let d = name.strip_prefix("Boot").filter(|d| d.len() == 4 && d.bytes().all(|c| c.is_ascii_digit() || (b'A'..=b'F').contains(&c)))?;
    u16::from_str_radix(d, 16).ok()
}

fn u16_at(b: &[u8], at: usize) -> u16 {
    b.get(at..at + 2).map_or(0, |x| u16::from_le_bytes([x[0], x[1]]))
}

/// The nodes of a device path list, each with its header. None: a length is wrong, or the list does not end with an end node.
pub fn nodes(path: &[u8]) -> Option<Vec<&[u8]>> {
    let mut list = Vec::new();
    let mut at = 0;
    while at < path.len() {
        let length = usize::from(u16_at(path, at + 2));
        if length < 4 {
            return None;
        }
        list.push(path.get(at..at + length)?);
        at += length;
    }
    let last = list.last()?;
    (last[0] == END && last[1] == END_ENTIRE && last.len() == 4).then_some(list)
}

/// The partition of a hard drive node.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct HardDrive {
    pub number: u32,
    /// The first sector and the count of sectors.
    pub start: u64,
    pub size: u64,
    pub signature: [u8; 16],
    /// 1: MBR, 2: GPT.
    pub format: u8,
    /// 0: none, 1: the MBR signature, 2: the partition GUID.
    pub signature_type: u8,
}

impl HardDrive {
    pub fn node(&self) -> Vec<u8> {
        let mut n = vec![MEDIA, HARD_DRIVE, 42, 0];
        n.extend_from_slice(&self.number.to_le_bytes());
        n.extend_from_slice(&self.start.to_le_bytes());
        n.extend_from_slice(&self.size.to_le_bytes());
        n.extend_from_slice(&self.signature);
        n.extend_from_slice(&[self.format, self.signature_type]);
        n
    }
    fn read(n: &[u8]) -> Option<HardDrive> {
        if n.len() != 42 || n[0] != MEDIA || n[1] != HARD_DRIVE {
            return None;
        }
        Some(HardDrive {
            number: u32::from_le_bytes(n[4..8].try_into().ok()?),
            start: u64::from_le_bytes(n[8..16].try_into().ok()?),
            size: u64::from_le_bytes(n[16..24].try_into().ok()?),
            signature: n[24..40].try_into().ok()?,
            format: n[40],
            signature_type: n[41],
        })
    }
}

fn utf16z(text: &str) -> Vec<u8> {
    text.encode_utf16().chain([0]).flat_map(u16::to_le_bytes).collect()
}

/// A device path to a file on a partition: the hard drive node, the file path node and the end.
pub fn file_path(drive: &HardDrive, file: &str) -> Vec<u8> {
    let name = utf16z(file);
    let mut p = drive.node();
    p.extend_from_slice(&[MEDIA, FILE_PATH]);
    p.extend_from_slice(&((name.len() + 4) as u16).to_le_bytes());
    p.extend_from_slice(&name);
    p.extend_from_slice(&[END, END_ENTIRE, 4, 0]);
    p
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LoadOption {
    pub attributes: u32,
    pub description: String,
    /// The device path list, byte for byte.
    pub path: Vec<u8>,
    pub optional: Vec<u8>,
}

/// Where the description ends: the offset behind its zero.
fn description_end(data: &[u8]) -> Option<usize> {
    (6..data.len().saturating_sub(1)).step_by(2).find(|at| u16_at(data, *at) == 0).map(|at| at + 2)
}

impl LoadOption {
    /// None: the variable is damaged.
    pub fn parse(data: &[u8]) -> Option<LoadOption> {
        let at = description_end(data)?;
        let text: Vec<u16> = (6..at - 2).step_by(2).map(|i| u16_at(data, i)).collect();
        let end = at.checked_add(usize::from(u16_at(data, 4)))?;
        let path = data.get(at..end)?;
        nodes(path)?;
        Some(LoadOption {
            attributes: u32::from_le_bytes(data.get(..4)?.try_into().ok()?),
            description: String::from_utf16_lossy(&text),
            path: path.to_vec(),
            optional: data[end..].to_vec(),
        })
    }

    pub fn build(&self) -> Vec<u8> {
        let mut b = self.attributes.to_le_bytes().to_vec();
        b.extend_from_slice(&(self.path.len() as u16).to_le_bytes());
        b.extend_from_slice(&utf16z(&self.description));
        b.extend_from_slice(&self.path);
        b.extend_from_slice(&self.optional);
        b
    }

    /// The nodes of the first device path: it is the one that starts.
    fn first(&self) -> impl Iterator<Item = &[u8]> {
        nodes(&self.path).unwrap_or_default().into_iter().take_while(|n| n[0] != END)
    }

    pub fn hard_drive(&self) -> Option<HardDrive> {
        self.first().find_map(HardDrive::read)
    }

    /// The GUID of the partition. An MBR partition has none.
    pub fn partition(&self) -> Option<String> {
        self.hard_drive().filter(|d| d.signature_type == 2).map(|d| guid_text(&d.signature))
    }

    pub fn file(&self) -> Option<String> {
        let mut file = String::new();
        for n in self.first().filter(|n| n[0] == MEDIA && n[1] == FILE_PATH) {
            let text: Vec<u16> = (4..n.len() - 1).step_by(2).map(|i| u16_at(n, i)).take_while(|c| *c != 0).collect();
            let part = String::from_utf16_lossy(&text);
            if !file.is_empty() && !file.ends_with('\\') && !part.starts_with('\\') {
                file.push('\\');
            }
            file.push_str(&part);
        }
        (!file.is_empty()).then_some(file)
    }
}

/// All start variables, read one time.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Snapshot {
    pub vars: BTreeMap<String, Var>,
}

pub const SINGLE: [&str; 4] = ["BootOrder", "BootNext", "BootCurrent", "Timeout"];

impl Snapshot {
    pub fn read(from: &dyn Vars) -> Result<Snapshot, Fail> {
        let mut s = Snapshot::default();
        let mut names = from.list()?;
        names.retain(|n| boot_number(n).is_some());
        names.extend(SINGLE.map(String::from));
        for name in names {
            if let Some(v) = from.get(&name)? {
                s.vars.insert(name, v);
            }
        }
        // an entry that the order names can have a number outside of the list
        let named: Vec<u16> = s.order().unwrap_or_default().into_iter().chain(s.next()).chain(s.current()).collect();
        for name in named.into_iter().map(boot_name) {
            if let std::collections::btree_map::Entry::Vacant(free) = s.vars.entry(name) {
                if let Some(v) = from.get(free.key())? {
                    free.insert(v);
                }
            }
        }
        Ok(s)
    }

    /// Empty: there is no order. None: the variable is damaged.
    pub fn order(&self) -> Option<Vec<u16>> {
        let Some(v) = self.vars.get("BootOrder") else { return Some(Vec::new()) };
        (v.data.len() % 2 == 0).then(|| v.data.chunks_exact(2).map(|c| u16::from_le_bytes([c[0], c[1]])).collect())
    }

    fn one(&self, name: &str) -> Option<u16> {
        self.vars.get(name).filter(|v| v.data.len() == 2).map(|v| u16_at(&v.data, 0))
    }
    pub fn next(&self) -> Option<u16> {
        self.one("BootNext")
    }
    pub fn current(&self) -> Option<u16> {
        self.one("BootCurrent")
    }
    pub fn timeout(&self) -> Option<u16> {
        self.one("Timeout")
    }

    pub fn entries(&self) -> impl Iterator<Item = (u16, &Var)> {
        self.vars.iter().filter_map(|(n, v)| Some((boot_number(n)?, v)))
    }
    pub fn entry(&self, n: u16) -> Option<&Var> {
        self.vars.get(&boot_name(n))
    }

    /// One row for each entry: first the ones of the order, in its sequence.
    pub fn rows(&self) -> Vec<Value> {
        let order = self.order().unwrap_or_default();
        let place = |n: u16| order.iter().position(|o| *o == n);
        let mut list: Vec<(u16, &Var)> = self.entries().collect();
        list.sort_by_key(|(n, _)| (place(*n).unwrap_or(usize::MAX), *n));
        list.into_iter()
            .map(|(n, v)| {
                let o = LoadOption::parse(&v.data);
                // the attribute and the name of a damaged entry are still of use, when they are there
                let attributes = v.data.get(..4).map_or(0, |b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]));
                let name = o.as_ref().map(|o| o.description.clone()).unwrap_or_default();
                json!({
                    "number": n,
                    "name": name.chars().take(200).collect::<String>(),
                    "active": attributes & ACTIVE != 0,
                    "order": place(n),
                    "next": self.next() == Some(n),
                    "current": self.current() == Some(n),
                    "partition": o.as_ref().and_then(LoadOption::partition),
                    "file": o.as_ref().and_then(LoadOption::file).map(|f| f.chars().take(400).collect::<String>()),
                    "readable": o.is_some(),
                })
            })
            .collect()
    }
}

/// Variables in memory, for the tests. The log has each write in its sequence.
#[cfg(any(feature = "devtools", test))]
#[derive(Clone, Default)]
pub struct Fake(pub std::sync::Arc<std::sync::Mutex<FakeState>>);

#[cfg(any(feature = "devtools", test))]
#[derive(Default)]
pub struct FakeState {
    pub bios: bool,
    pub vars: BTreeMap<String, Var>,
    pub log: Vec<(String, Option<Vec<u8>>)>,
    /// Each write after this many writes fails, as after a loss of power.
    pub fail_after: Option<usize>,
    /// The firmware says "yes" to a write of this name and keeps its old value.
    pub ignores: Vec<String>,
}

#[cfg(any(feature = "devtools", test))]
impl Fake {
    pub fn put(&self, name: &str, data: Vec<u8>) {
        self.0.lock().unwrap().vars.insert(name.into(), Var { attributes: ATTRIBUTES, data });
    }
}

#[cfg(any(feature = "devtools", test))]
impl Vars for Fake {
    fn uefi(&self) -> bool {
        !self.0.lock().unwrap().bios
    }
    fn list(&self) -> Result<Vec<String>, Fail> {
        Ok(self.0.lock().unwrap().vars.keys().cloned().collect())
    }
    fn get(&self, name: &str) -> Result<Option<Var>, Fail> {
        Ok(self.0.lock().unwrap().vars.get(name).cloned())
    }
    fn set(&self, name: &str, var: Option<&Var>) -> Result<(), Fail> {
        let mut s = self.0.lock().unwrap();
        if s.fail_after.is_some_and(|n| s.log.len() >= n) {
            return Err(Fail::new("io", "The firmware did not take the value."));
        }
        s.log.push((name.into(), var.map(|v| v.data.clone())));
        if s.ignores.iter().any(|n| n == name) {
            return Ok(());
        }
        match var {
            Some(v) => s.vars.insert(name.into(), v.clone()),
            None => s.vars.remove(name),
        };
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    // byte arrays as the specification gives them
    fn w(text: &str) -> Vec<u8> {
        text.encode_utf16().chain([0]).flat_map(u16::to_le_bytes).collect()
    }
    const GUID: [u8; 16] = [0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B];

    fn hd() -> Vec<u8> {
        let mut n = vec![0x04, 0x01, 0x2A, 0x00, 1, 0, 0, 0];
        n.extend_from_slice(&2048u64.to_le_bytes());
        n.extend_from_slice(&204800u64.to_le_bytes());
        n.extend_from_slice(&GUID);
        n.extend_from_slice(&[0x02, 0x02]);
        n
    }
    fn file_node(path: &str) -> Vec<u8> {
        let p = w(path);
        let mut n = vec![0x04, 0x04, (p.len() + 4) as u8, 0];
        n.extend_from_slice(&p);
        n
    }
    fn option(attributes: u32, name: &str, path: &[u8], optional: &[u8]) -> Vec<u8> {
        let mut b = attributes.to_le_bytes().to_vec();
        b.extend_from_slice(&(path.len() as u16).to_le_bytes());
        b.extend_from_slice(&w(name));
        b.extend_from_slice(path);
        b.extend_from_slice(optional);
        b
    }
    const END_NODE: [u8; 4] = [0x7F, 0xFF, 0x04, 0x00];

    fn windows() -> Vec<u8> {
        let path = [hd(), file_node("\\EFI\\Microsoft\\Boot\\bootmgfw.efi"), END_NODE.to_vec()].concat();
        option(1, "Windows Boot Manager", &path, b"WINDOWS\0")
    }

    #[test]
    fn a_load_option_reads_and_builds_byte_for_byte() {
        let data = windows();
        let o = LoadOption::parse(&data).unwrap();
        assert_eq!(o.attributes, 1);
        assert_eq!(o.description, "Windows Boot Manager");
        assert_eq!(o.partition().as_deref(), Some("c12a7328-f81f-11d2-ba4b-00a0c93ec93b"));
        assert_eq!(o.file().as_deref(), Some("\\EFI\\Microsoft\\Boot\\bootmgfw.efi"));
        assert_eq!(o.hard_drive().unwrap(), HardDrive { number: 1, start: 2048, size: 204800, signature: GUID, format: 2, signature_type: 2 });
        assert_eq!(o.optional, b"WINDOWS\0");
        assert_eq!(o.build(), data);
    }

    #[test]
    fn the_path_that_the_writer_makes() {
        let drive = HardDrive { number: 1, start: 2048, size: 204800, signature: GUID, format: 2, signature_type: 2 };
        assert_eq!(drive.node(), hd());
        assert_eq!(file_path(&drive, "\\EFI\\a.efi"), [hd(), file_node("\\EFI\\a.efi"), END_NODE.to_vec()].concat());
    }

    #[test]
    fn unknown_nodes_and_more_paths_stay() {
        // a vendor node, a PCI node, an end of an instance and a second path
        let vendor = [0x04, 0x03, 0x07, 0x00, 9, 8, 7];
        let pci = [0x01, 0x01, 0x06, 0x00, 0x00, 0x1F];
        let path = [&pci[..], &vendor, &[0x7F, 0x01, 0x04, 0x00], &file_node("second"), &END_NODE].concat();
        let data = option(0, "Net", &path, &[]);
        let o = LoadOption::parse(&data).unwrap();
        assert_eq!(o.build(), data);
        assert_eq!((o.partition(), o.file()), (None, None));
        assert_eq!(nodes(&o.path).unwrap().len(), 5);
    }

    #[test]
    fn two_file_nodes_make_one_path() {
        let path = [hd(), file_node("\\EFI"), file_node("boot.efi"), END_NODE.to_vec()].concat();
        assert_eq!(LoadOption::parse(&option(1, "x", &path, &[])).unwrap().file().as_deref(), Some("\\EFI\\boot.efi"));
    }

    #[test]
    fn an_mbr_drive_has_no_guid() {
        let drive = HardDrive { number: 1, start: 63, size: 10, signature: [1; 16], format: 1, signature_type: 1 };
        let o = LoadOption::parse(&option(1, "x", &file_path(&drive, "\\EFI\\a.efi"), &[])).unwrap();
        assert_eq!(o.partition(), None);
        assert!(o.hard_drive().is_some());
    }

    #[test]
    fn damaged_variables_give_none_and_never_panic() {
        let good = windows();
        // each shorter form: without the whole path it is damaged
        let whole = good.len() - 8;
        for n in 0..whole {
            assert!(LoadOption::parse(&good[..n]).is_none(), "{n}");
        }
        for at in 0..good.len() {
            for value in [0, 1, 3, 0x7F, 0xFF] {
                let mut b = good.clone();
                b[at] = value;
                if let Some(o) = LoadOption::parse(&b) {
                    let _ = (o.file(), o.partition(), o.build());
                }
            }
        }
        // a node length of 0, no end node, no zero behind the name
        assert!(LoadOption::parse(&option(1, "x", &[1, 1, 0, 0], &[])).is_none());
        assert!(LoadOption::parse(&option(1, "x", &hd(), &[])).is_none());
        assert!(LoadOption::parse(&[1, 0, 0, 0, 0, 0, b'a', 0, b'b', 0]).is_none());
    }

    #[test]
    fn the_snapshot_and_its_rows() {
        let fake = Fake::default();
        fake.put("BootOrder", vec![1, 0, 0, 0, 9, 0]);
        fake.put("BootCurrent", vec![0, 0]);
        fake.put("BootNext", vec![2, 0]);
        fake.put("Timeout", vec![5, 0]);
        fake.put("Boot0000", windows());
        fake.put("Boot0001", option(0, "Other", &END_NODE, &[]));
        fake.put("Boot0002", vec![1, 0, 0, 0, 0xFF]);
        fake.put("Boot000a", windows()); // not a name of the specification
        let s = Snapshot::read(&fake).unwrap();
        assert_eq!(s.order().unwrap(), [1, 0, 9]);
        assert_eq!((s.next(), s.current(), s.timeout()), (Some(2), Some(0), Some(5)));
        let rows = s.rows();
        assert_eq!(rows.iter().map(|r| r["number"].as_u64().unwrap()).collect::<Vec<_>>(), [1, 0, 2]);
        assert_eq!(rows[0]["active"], false);
        assert_eq!(rows[0]["order"], 0);
        assert_eq!(rows[1]["current"], true);
        assert_eq!(rows[2]["readable"], false);
        assert_eq!(rows[2]["active"], true);
        assert_eq!(rows[2]["next"], true);
        assert_eq!(rows[2]["order"], Value::Null);
    }

    #[test]
    fn an_order_of_an_odd_length_is_damaged() {
        let fake = Fake::default();
        fake.put("BootOrder", vec![1, 0, 0]);
        let s = Snapshot::read(&fake).unwrap();
        assert!(s.order().is_none());
        assert!(s.rows().is_empty());
    }

    #[test]
    fn names_of_entries() {
        assert_eq!(boot_name(0x1A), "Boot001A");
        assert_eq!(boot_number("Boot001A"), Some(26));
        for bad in ["Boot001a", "Boot1", "BootOrder", "BootNext", "Boot+001", "Driver0000"] {
            assert_eq!(boot_number(bad), None, "{bad}");
        }
    }
}
