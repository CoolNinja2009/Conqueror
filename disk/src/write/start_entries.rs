//! The operation `start_entries`: the order of the start entries of UEFI, the next start, active, name, remove, add, and the way back
//! from the file that each change saves first.
//!
//! The sequence of the writes keeps the PC able to start after a loss of power at each point: a new entry comes before the order that
//! names it, and the order loses an entry before the entry goes. Each write is read back.
use std::io::{Read, Write};

use serde_json::{json, Map, Value};

use super::pc_start::{self, Checks, Host};
use super::change;
use super::request::{number, object, text};
use super::run::Control;
use crate::job::Fail;
use crate::uefi::{self, boot_name, boot_number, LoadOption, Snapshot, Var, Vars, ACTIVE, ATTRIBUTES};

const MOST_ORDER: usize = 256;
const MOST_NAME: usize = 100;
const MOST_FILE: usize = 200;
const SAVED: u64 = 4 << 20;
/// The client reads lines of at most 64 KiB: the most bytes of the rows in one event.
const ROWS: usize = 40_000;

#[derive(Debug, Clone)]
pub enum Change {
    Order(Vec<u16>),
    Next(Option<u16>),
    Active(u16, bool),
    Rename(u16, String),
    Remove(u16),
    Add { name: String, partition: String, file: String },
}

#[derive(Debug, Clone)]
pub struct Wanted {
    /// None: `restore` has the file.
    change: Option<Change>,
    restore: Option<String>,
    undo: Option<String>,
    /// The members of the request, for the hash of the plan.
    args: Value,
}

fn entry_number(v: &Value) -> Result<u16, Fail> {
    u16::try_from(number(v, "number")?).map_err(|_| Fail::protocol("The number of a start entry is too large."))
}

/// A name that a person reads in the menu of the firmware.
fn name_of(v: &Value) -> Result<String, Fail> {
    let n = text(v, "name")?;
    let good = !n.trim().is_empty() && n.encode_utf16().count() <= MOST_NAME && !n.chars().any(char::is_control);
    if good { Ok(n) } else { Err(Fail::protocol("The name of a start entry has 1 to 100 characters.")) }
}

/// A start file of the EFI folder.
fn file_of(v: &Value) -> Result<String, Fail> {
    let f = text(v, "file")?;
    let lower = f.to_ascii_lowercase();
    let good = lower.starts_with("\\efi\\")
        && lower.ends_with(".efi")
        && f.encode_utf16().count() <= MOST_FILE
        && f[1..].split('\\').all(|p| !p.is_empty() && p != "." && p != ".." && !p.contains(['/', ':', '*', '?', '"', '<', '>', '|']) && !p.chars().any(char::is_control));
    if good { Ok(f) } else { Err(Fail::protocol("`file` is not a path such as \\EFI\\name\\start.efi.")) }
}

fn change_of(v: &Value) -> Result<Change, Fail> {
    let o = object(v, "change", &["order", "next", "active", "rename", "remove", "add"])?;
    if o.len() != 1 {
        return Err(Fail::protocol("`change` has exactly one member."));
    }
    let pair = |v: &Value| v.as_array().filter(|a| a.len() == 2).cloned().ok_or_else(|| Fail::protocol("The change needs a number and a value."));
    let (key, value) = o.iter().next().ok_or_else(|| Fail::protocol("`change` has exactly one member."))?;
    Ok(match key.as_str() {
        "order" => Change::Order(super::request::list(value, "order", MOST_ORDER)?.iter().map(entry_number).collect::<Result<_, _>>()?),
        "next" => Change::Next(if value.is_null() { None } else { Some(entry_number(value)?) }),
        "active" => {
            let p = pair(value)?;
            Change::Active(entry_number(&p[0])?, p[1].as_bool().ok_or_else(|| Fail::protocol("active is not true or false."))?)
        }
        "rename" => {
            let p = pair(value)?;
            Change::Rename(entry_number(&p[0])?, name_of(&p[1])?)
        }
        "remove" => Change::Remove(entry_number(value)?),
        _ => {
            let a = object(value, "add", &["name", "partition", "file"])?;
            let want = |k: &str| a.get(k).ok_or_else(|| Fail::protocol(format!("add.{k} is missing.")));
            let partition = text(want("partition")?, "partition")?.to_ascii_lowercase();
            if change::guid_of(&partition).is_none() {
                return Err(Fail::protocol("`partition` is not a GUID."));
            }
            Change::Add { name: name_of(want("name")?)?, partition, file: file_of(want("file")?)? }
        }
    })
}

pub(super) fn parse(o: &Map<String, Value>) -> Result<Wanted, Fail> {
    let change = o.get("change").map(change_of).transpose()?;
    let restore = o.get("restore").map(|v| pc_start::full_path(v, "restore")).transpose()?;
    let undo = o.get("undo").map(|v| pc_start::full_path(v, "undo")).transpose()?;
    if change.is_some() == restore.is_some() {
        return Err(Fail::protocol("The request needs `change` or `restore`, and not both."));
    }
    if change.is_some() && undo.is_none() {
        return Err(Fail::protocol("`undo` is missing: the file for the old values."));
    }
    let args = json!([o.get("change"), o.get("restore"), o.get("undo")]);
    Ok(Wanted { change, restore, undo, args })
}

/// One write of a variable. None removes it.
pub(super) type Write1 = (String, Option<Var>);

pub(super) struct Made {
    pub(super) writes: Vec<Write1>,
    pub(super) checks: Checks,
}

/// A variable with new data. It keeps the attributes that it has.
fn with(s: &Snapshot, name: &str, data: Vec<u8>) -> Var {
    Var { attributes: s.vars.get(name).map_or(ATTRIBUTES, |v| v.attributes), data }
}
pub(super) fn order_write(s: &Snapshot, order: &[u16]) -> Write1 {
    let data: Vec<u8> = order.iter().flat_map(|n| n.to_le_bytes()).collect();
    // a variable without data is no variable
    ("BootOrder".into(), (!data.is_empty()).then(|| with(s, "BootOrder", data)))
}

fn is_active(s: &Snapshot, n: u16) -> bool {
    s.entry(n).and_then(|v| LoadOption::parse(&v.data)).is_some_and(|o| o.attributes & ACTIVE != 0)
}

/// What the change writes, in its sequence.
pub(super) fn make(host: &dyn Host, s: &Snapshot, change: &Change, made: &mut Made) -> Result<(), Fail> {
    let order = s.order();
    let checks = &mut made.checks;
    if order.is_none() && !matches!(change, Change::Next(_) | Change::Rename(..)) {
        checks.fail("damaged", "The start order of this PC is damaged, so Conqueror doesn't change it.", "Set the order in the firmware setup.");
        return Ok(());
    }
    let order = order.unwrap_or_default();
    let current = s.current();
    let bootable = order.iter().any(|n| is_active(s, *n));
    let exists = |n: u16, checks: &mut Checks| {
        let there = s.entry(n).is_some();
        if !there {
            checks.fail("exists", format!("There is no start entry {n:04X}."), "");
        }
        there
    };
    // an entry that can be changed: it is there and it reads
    let readable = |n: u16, checks: &mut Checks| {
        if !exists(n, checks) {
            return None;
        }
        let o = s.entry(n).and_then(|v| LoadOption::parse(&v.data));
        if o.is_none() {
            checks.fail("damaged", format!("The start entry {n:04X} is damaged."), "");
        }
        o
    };
    let mut new_order = order.clone();
    match change {
        Change::Order(wanted) => {
            for (i, n) in wanted.iter().enumerate() {
                if wanted[..i].contains(n) {
                    checks.fail("order", format!("The order has the entry {n:04X} two times."), "");
                } else if !order.contains(n) {
                    exists(*n, checks);
                }
            }
            if current.is_some_and(|c| order.contains(&c) && !wanted.contains(&c)) {
                checks.fail("current", "The new order doesn't have the entry that started this PC.", "Keep it in the order.");
            }
            if bootable && !wanted.iter().any(|n| is_active(s, *n)) {
                checks.fail("active", "No active entry is in the new order.", "Put an active entry in the order.");
            }
            made.writes.push(order_write(s, wanted));
        }
        Change::Next(None) => made.writes.push(("BootNext".into(), None)),
        Change::Next(Some(n)) => {
            exists(*n, checks);
            made.writes.push(("BootNext".into(), Some(with(s, "BootNext", n.to_le_bytes().to_vec()))));
        }
        Change::Active(n, on) => {
            if let Some(o) = readable(*n, checks) {
                if !on && current == Some(*n) {
                    checks.fail("current", "This entry started the PC, so it stays active.", "");
                }
                let mut data = s.entry(*n).map(|v| v.data.clone()).unwrap_or_default();
                let attributes = if *on { o.attributes | ACTIVE } else { o.attributes & !ACTIVE };
                data[..4].copy_from_slice(&attributes.to_le_bytes());
                if !on && bootable && !order.iter().any(|x| x != n && is_active(s, *x)) {
                    checks.fail("active", "No active entry stays in the start order.", "Make another entry active first.");
                }
                made.writes.push((boot_name(*n), Some(with(s, &boot_name(*n), data))));
            }
        }
        Change::Rename(n, name) => {
            if let Some(mut o) = readable(*n, checks) {
                o.description = name.clone();
                made.writes.push((boot_name(*n), Some(with(s, &boot_name(*n), o.build()))));
            }
        }
        Change::Remove(n) => {
            exists(*n, checks);
            match current {
                Some(c) if c == *n => checks.fail("current", "This entry started the PC. Conqueror doesn't remove it.", "Start the PC with another entry first."),
                None => checks.fail("current", "The PC doesn't tell which entry started it, so Conqueror removes none.", ""),
                _ => {}
            }
            new_order.retain(|x| x != n);
            if bootable && !new_order.iter().any(|x| is_active(s, *x)) {
                checks.fail("active", "No active entry stays in the start order.", "Make another entry active first.");
            }
            // the order first, then the entry
            if new_order != order {
                made.writes.push(order_write(s, &new_order));
            }
            if s.next() == Some(*n) {
                made.writes.push(("BootNext".into(), None));
            }
            made.writes.push((boot_name(*n), None));
        }
        Change::Add { name, partition, file } => {
            let guid = change::guid_of(partition).ok_or_else(|| Fail::protocol("`partition` is not a GUID."))?;
            let found = host.partitions(&guid)?;
            let [place] = found[..] else {
                if found.is_empty() {
                    checks.fail("partition", "This PC has no partition with this GUID.", "Connect its disk.");
                } else {
                    checks.fail("twin", "Two partitions have this GUID, so the firmware could start the wrong one.", "Disconnect one of the disks.");
                }
                return Ok(());
            };
            if !place.esp {
                checks.warn("esp", "This is not an EFI system partition. Some firmware starts only from one.");
            }
            checks.warn("file", "Conqueror doesn't check that the file is on the partition. The entry goes to the end of the order.");
            let used = |n: u16| s.entry(n).is_some() || order.contains(&n) || s.next() == Some(n) || current == Some(n);
            let Some(n) = (0..=0xFF).find(|n| !used(*n)) else {
                checks.fail("full", "There is no free number for a new start entry.", "Remove an entry first.");
                return Ok(());
            };
            let drive = uefi::HardDrive { number: place.number, start: place.start, size: place.sectors, signature: guid, format: 2, signature_type: 2 };
            let option = LoadOption { attributes: ACTIVE, description: name.clone(), path: uefi::file_path(&drive, file), optional: Vec::new() };
            // the entry first, then the order that names it
            made.writes.push((boot_name(n), Some(Var { attributes: ATTRIBUTES, data: option.build() })));
            new_order.push(n);
            made.writes.push(order_write(s, &new_order));
        }
    }
    Ok(())
}

fn hex(data: &[u8]) -> String {
    data.iter().map(|b| format!("{b:02x}")).collect()
}

/// A name that a saved file can put back. BootCurrent is not one: only the firmware sets it.
fn can_save(name: &str) -> bool {
    boot_number(name).is_some() || ["BootOrder", "BootNext", "Timeout"].contains(&name)
}

/// The text of the file for the way back: all start variables, and the ones that the change makes.
pub(super) fn saved(s: &Snapshot, writes: &[Write1]) -> Vec<u8> {
    let variables: Vec<Value> = s.vars.iter().filter(|(n, _)| can_save(n)).map(|(n, v)| json!({"name": n, "attributes": v.attributes, "data": hex(&v.data)})).collect();
    let made: Vec<Value> = writes
        .iter()
        .filter(|(n, _)| !s.vars.contains_key(n))
        .filter_map(|(n, v)| Some(json!({"name": n, "data": hex(&v.as_ref()?.data)})))
        .collect();
    json!({"conqueror": "start_entries", "v": 1, "variables": variables, "made": made}).to_string().into_bytes()
}

struct Saved {
    variables: Vec<(String, Var)>,
    made: Vec<(String, Vec<u8>)>,
}

fn load(path: &str) -> Result<Saved, Fail> {
    let bad = || Fail::new("format", "The file has no saved start entries.");
    let file = std::fs::File::open(path)?;
    if !file.metadata()?.is_file() {
        return Err(bad());
    }
    let mut b = Vec::new();
    file.take(SAVED + 1).read_to_end(&mut b)?;
    let v: Value = if b.len() as u64 <= SAVED { serde_json::from_slice(&b).map_err(|_| bad())? } else { return Err(bad()) };
    if v["conqueror"] != "start_entries" || v["v"] != 1 {
        return Err(bad());
    }
    let one = |x: &Value| -> Option<(String, Vec<u8>)> {
        let name = x["name"].as_str().filter(|n| can_save(n))?;
        Some((name.to_string(), change::bytes_of(x["data"].as_str()?)?))
    };
    let mut saved = Saved { variables: Vec::new(), made: Vec::new() };
    for x in v["variables"].as_array().ok_or_else(bad)? {
        let (name, data) = one(x).ok_or_else(bad)?;
        // no variable that a signature protects
        let attributes = x["attributes"].as_u64().filter(|a| *a & !u64::from(ATTRIBUTES) == 0 && *a != 0).ok_or_else(bad)? as u32;
        if saved.variables.iter().any(|(n, _)| *n == name) {
            return Err(bad());
        }
        saved.variables.push((name, Var { attributes, data }));
    }
    for x in v["made"].as_array().ok_or_else(bad)? {
        saved.made.push(one(x).ok_or_else(bad)?);
    }
    Ok(saved)
}

/// Puts the saved values back: the entries first, then the order, and last it removes what the change made.
fn put_back(s: &Snapshot, file: &Saved, made: &mut Made) {
    let current = s.current();
    let checks = &mut made.checks;
    let mut back: Vec<&(String, Var)> = file.variables.iter().filter(|(n, v)| s.vars.get(n) != Some(v)).collect();
    back.sort_by_key(|(n, _)| (boot_number(n).is_none(), n != "BootOrder"));
    for (name, var) in back {
        if boot_number(name).is_some() && boot_number(name) == current && s.vars.contains_key(name) {
            let path = |data: &[u8]| LoadOption::parse(data).map(|o| o.path);
            if path(&var.data) != s.vars.get(name).and_then(|v| path(&v.data)) {
                checks.fail("current", "The file has another target for the entry that started this PC.", "");
            }
        }
        made.writes.push((name.clone(), Some(var.clone())));
    }
    // a variable that the change made goes away, when nothing changed it since then
    for (name, data) in &file.made {
        let still = s.vars.get(name).is_some_and(|v| v.data == *data) && !file.variables.iter().any(|(n, _)| n == name);
        // the order never goes
        if !still || name == "BootOrder" {
            continue;
        }
        if boot_number(name).is_some() && boot_number(name) == current {
            checks.fail("current", "The restore removes the entry that started this PC.", "Start the PC with another entry first.");
        }
        made.writes.push((name.clone(), None));
    }
    // the file can be older than a new installation, or from another PC
    let new = after(s, &made.writes);
    let (old_order, order) = (s.order().unwrap_or_default(), new.order().unwrap_or_default());
    let fine = |c: u16| (!old_order.contains(&c) || order.contains(&c)) && (!is_active(s, c) || is_active(&new, c));
    if made.checks.can_apply() && !current.is_none_or(fine) {
        made.checks.fail("current", "The file doesn't have the entry that started this PC in its order, or not as an active one.", "Change the entries one by one.");
    }
    if made.checks.can_apply() && old_order.iter().any(|n| is_active(s, *n)) && !order.iter().any(|n| is_active(&new, *n)) {
        made.checks.fail("active", "The order of the file has no active entry.", "Change the entries one by one.");
    }
}

/// The rows that fit into one line. A PC has some ten entries, so this cuts only a strange one.
fn rows(s: &Snapshot) -> Vec<Value> {
    let mut size = 0;
    s.rows().into_iter().take_while(|r| {
        size += r.to_string().len() + 1;
        size <= ROWS
    }).collect()
}

fn after(s: &Snapshot, writes: &[Write1]) -> Snapshot {
    let mut out = s.clone();
    for (name, var) in writes {
        match var {
            Some(v) => out.vars.insert(name.clone(), v.clone()),
            None => out.vars.remove(name),
        };
    }
    out
}

/// What the plan and the apply read and decide. Both call this, so the hash shows each change in between.
fn prepare(host: &dyn Host, w: &Wanted) -> Result<(Box<dyn Vars>, Snapshot, Made, String), Fail> {
    let vars = host.vars()?;
    if !vars.uefi() {
        return Err(Fail::unsupported("This PC started in BIOS mode, so it has no start entries."));
    }
    let s = Snapshot::read(&*vars)?;
    let mut made = Made { writes: Vec::new(), checks: Checks::default() };
    let mut file_text = Value::Null;
    match (&w.change, &w.restore) {
        (Some(c), _) => make(host, &s, c, &mut made)?,
        (None, Some(path)) => {
            let file = load(path)?;
            put_back(&s, &file, &mut made);
            file_text = json!(file.variables.iter().map(|(n, v)| (n.clone(), v.attributes, hex(&v.data))).collect::<Vec<_>>());
        }
        (None, None) => return Err(Fail::protocol("The request has no change.")),
    }
    // a write of the same value is no write
    made.writes.retain(|(n, v)| s.vars.get(n) != v.as_ref());
    let protected = |n: &String| s.vars.get(n).is_some_and(|v| v.attributes & !ATTRIBUTES != 0);
    if made.writes.iter().any(|(n, _)| protected(n)) {
        made.checks.fail("protected", "A signature protects this start variable.", "");
    }
    if made.writes.is_empty() && made.checks.can_apply() {
        made.checks.warn("same", "The start entries already have these values.");
    }
    let read: Vec<Value> = s.vars.iter().map(|(n, v)| json!([n, v.attributes, hex(&v.data)])).collect();
    let writes: Vec<Value> = made.writes.iter().map(|(n, v)| json!([n, v.as_ref().map(|v| hex(&v.data))])).collect();
    let hash = pc_start::hash(&json!(["start_entries", w.args, read, writes, file_text]));
    Ok((vars, s, made, hash))
}

pub(super) fn plan_json(host: &dyn Host, w: &Wanted) -> Result<Value, Fail> {
    let (_, s, made, hash) = prepare(host, w)?;
    let steps = made.writes.iter().enumerate().map(|(i, (name, v))| json!({"n": i + 1, "kind": "variable", "name": name, "remove": v.is_none()})).collect();
    let new = after(&s, &made.writes);
    Ok(pc_start::plan_value("start_entries", hash, &made.checks, steps, json!({"entries": rows(&new), "order": new.order()})))
}

/// The file with the old values. It never takes the place of a file that is there.
pub(super) fn save(path: &str, data: &[u8]) -> Result<(), Fail> {
    let mut f = std::fs::OpenOptions::new().write(true).create_new(true).open(path).map_err(|e| Fail::new("io", format!("The file for the old values can't be made. Nothing changed: {e}")))?;
    f.write_all(data).and_then(|()| f.sync_all()).map_err(|e| Fail::new("io", format!("The file for the old values can't be written. Nothing changed: {e}")))
}

pub(super) fn apply(host: &dyn Host, w: &Wanted, planned: &str, control: &Control) -> Result<Value, Fail> {
    let (vars, s, made, hash) = prepare(host, w)?;
    if hash != planned {
        return Err(Fail::new("changed", "The start entries changed after the plan. Nothing changed."));
    }
    made.checks.refuse()?;
    control.go()?;
    let undo = w.undo.as_deref().filter(|_| !made.writes.is_empty());
    if let Some(path) = undo {
        save(path, &saved(&s, &made.writes))?;
    }
    let back = undo.map_or(String::new(), |p| format!(" The old values are in {p}."));
    for (name, var) in &made.writes {
        vars.set(name, var.as_ref()).map_err(|e| Fail::new(e.code, format!("{name} can't be written: {}{back}", e.text)))?;
        if vars.get(name)? != *var {
            return Err(Fail::new("verify", format!("The PC didn't keep the value of {name}.{back}")));
        }
    }
    let now = Snapshot::read(&*vars)?;
    Ok(json!({"written": made.writes.len(), "undo": undo, "entries": rows(&now), "order": now.order()}))
}
