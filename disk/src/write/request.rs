//! The request of docs/notes/disks-write-protocol.md. All values come from outside: a wrong type is an error.
use serde_json::{Map, Value};

use crate::job::Fail;

pub(super) const MOST_TARGETS: usize = 8;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Op {
    Clone,
    ClonePart,
    Restore,
    RestorePart,
    TableWrite,
    Compare,
    /// `do` "identify": the values of `expect` for one disk. Only the path of the request is set.
    Identify,
    /// An operation without a source: `Request::change` tells which one.
    Change,
    /// Start media: `Source::Media` tells which one.
    Media,
    /// How the PC starts: `Source::PcStart` has the request (pc_start.rs).
    StartEntries,
    WinStart,
    RescueMenu,
    NewPc,
    /// Windows on a USB disk (win_usb.rs).
    WinUsb,
}
impl Op {
    pub fn name(self) -> &'static str {
        match self {
            Op::Clone => "clone",
            Op::ClonePart => "clone_part",
            Op::Restore => "restore",
            Op::RestorePart => "restore_part",
            Op::TableWrite => "table_write",
            Op::Compare => "compare",
            Op::Identify => "identify",
            Op::Change => "change",
            Op::Media => "media",
            Op::StartEntries => "start_entries",
            Op::WinStart => "win_start",
            Op::RescueMenu => "rescue_menu",
            Op::NewPc => "newpc",
            Op::WinUsb => "win_usb",
        }
    }
    /// The job puts one partition somewhere and keeps the rest of the target.
    pub fn one_part(self) -> bool {
        matches!(self, Op::ClonePart | Op::RestorePart)
    }
}

/// The disk as the caller saw it.
#[derive(Debug, Clone, Default)]
pub struct Expect {
    pub serial: String,
    pub model: String,
    pub size: u64,
    pub sector: u32,
    pub guid: String,
    pub style: String,
    pub layout: String,
}

#[derive(Debug, Clone, Default)]
pub struct DiskReq {
    pub path: String,
    pub expect: Expect,
    /// (partition number, path): where the content of a source partition comes from.
    pub volumes: Vec<(u32, String)>,
    /// (partition number of the caller, start): Windows numbers partitions in its own way. Empty: the numbers are those of the table.
    pub numbers: Vec<(u32, u64)>,
}

#[derive(Debug, Clone)]
pub enum Source {
    Disk(DiskReq),
    Image(Value),
    Table(Value),
    Media(std::sync::Arc<super::media::Wanted>),
    PcStart(std::sync::Arc<super::pc_start::Wanted>),
}

/// A partition of `parts`: from which partition of the source, and its place on the target.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Part {
    pub from: u32,
    pub start: u64,
    pub length: u64,
}

#[derive(Debug, Clone)]
pub struct Request {
    pub apply: bool,
    pub op: Op,
    pub source: Source,
    pub targets: Vec<DiskReq>,
    pub parts: Vec<Part>,
    pub grow: Option<u32>,
    /// `mode` "used". False: "all".
    pub used: bool,
    pub clean: bool,
    pub new_ids: bool,
    pub check: bool,
    pub delta: bool,
    pub skip_bad: bool,
    /// `style` "gpt": the copy of an MBR disk gets a GPT.
    pub gpt: bool,
    /// The length of a new EFI partition. 0: none.
    pub efi: u64,
    pub plan: String,
    pub change: Option<super::change::Change>,
}

impl Request {
    /// True when no target is a device: a request of a test on usual files.
    pub fn is_files(&self) -> bool {
        self.targets.iter().all(|t| !t.path.starts_with("\\\\") && !t.path.starts_with("/dev/"))
    }
    pub fn sector(&self) -> u32 {
        self.targets.first().map_or(512, |t| t.expect.sector.max(512))
    }
}

pub(super) fn object<'a>(v: &'a Value, what: &str, known: &[&str]) -> Result<&'a Map<String, Value>, Fail> {
    let o = v.as_object().ok_or_else(|| Fail::protocol(format!("{what} is not an object.")))?;
    match o.keys().find(|k| !known.contains(&k.as_str())) {
        Some(k) => Err(Fail::protocol(format!("Unknown member of {what}: {k}."))),
        None => Ok(o),
    }
}
pub(super) fn text(v: &Value, what: &str) -> Result<String, Fail> {
    v.as_str().filter(|s| !s.contains('\0')).map(str::to_string).ok_or_else(|| Fail::protocol(format!("{what} is not a text.")))
}
pub(super) fn number(v: &Value, what: &str) -> Result<u64, Fail> {
    v.as_u64().ok_or_else(|| Fail::protocol(format!("{what} is not a whole number.")))
}
pub(super) fn flag(o: &Map<String, Value>, key: &str, default: bool) -> Result<bool, Fail> {
    match o.get(key) {
        None | Some(Value::Null) => Ok(default),
        Some(v) => v.as_bool().ok_or_else(|| Fail::protocol(format!("{key} is not true or false."))),
    }
}
pub(super) fn list<'a>(v: &'a Value, what: &str, most: usize) -> Result<&'a [Value], Fail> {
    v.as_array().filter(|a| a.len() <= most).map(Vec::as_slice).ok_or_else(|| Fail::protocol(format!("{what} is not a list.")))
}

pub(super) fn disk(v: &Value, source: bool) -> Result<DiskReq, Fail> {
    let known: &[&str] = if source { &["path", "expect", "volumes", "numbers"] } else { &["path", "expect"] };
    let o = object(v, "disk", known)?;
    let e = object(&v["expect"], "expect", &["serial", "model", "size", "sector", "guid", "style", "layout"])?;
    let want = |key: &str| e.get(key).ok_or_else(|| Fail::protocol(format!("expect.{key} is missing.")));
    let expect = Expect {
        serial: text(want("serial")?, "serial")?,
        model: text(want("model")?, "model")?,
        size: number(want("size")?, "size")?,
        sector: u32::try_from(number(want("sector")?, "sector")?).ok().filter(|s| matches!(s, 512 | 4096)).ok_or_else(|| Fail::unsupported("Conqueror can't write disks with this sector size."))?,
        guid: match want("guid")? {
            Value::Null => String::new(),
            g => text(g, "guid")?.to_ascii_lowercase(),
        },
        style: text(want("style")?, "style")?,
        layout: text(want("layout")?, "layout")?,
    };
    let mut volumes = Vec::new();
    if let Some(all) = o.get("volumes") {
        for one in list(all, "volumes", 128)? {
            object(one, "volume", &["number", "path"])?;
            let n = u32::try_from(number(&one["number"], "number")?).map_err(|_| Fail::protocol("A partition number is too large."))?;
            volumes.push((n, text(&one["path"], "path")?));
        }
    }
    let mut numbers = Vec::new();
    if let Some(all) = o.get("numbers") {
        for one in list(all, "numbers", 256)? {
            object(one, "number", &["number", "start"])?;
            let n = u32::try_from(number(&one["number"], "number")?).map_err(|_| Fail::protocol("A partition number is too large."))?;
            numbers.push((n, number(&one["start"], "start")?));
        }
    }
    Ok(DiskReq { path: text(&v["path"], "path")?, expect, volumes, numbers })
}

pub fn parse(line: &str) -> Result<Request, Fail> {
    let v: Value = serde_json::from_str(line).map_err(|_| Fail::protocol("The request is not JSON."))?;
    if v["do"] == "identify" {
        object(&v, "identify", &["v", "do", "path"])?;
        let target = DiskReq { path: text(&v["path"], "path")?, ..Default::default() };
        return Ok(Request {
            apply: false,
            op: Op::Identify,
            source: Source::Table(Value::Null),
            targets: vec![target],
            parts: Vec::new(),
            grow: None,
            used: false,
            clean: false,
            new_ids: false,
            check: false,
            delta: false,
            skip_bad: false,
            gpt: false,
            efi: 0,
            plan: String::new(),
            change: None,
        });
    }
    if let Some(r) = super::change::parse(&v)? {
        return Ok(r);
    }
    if let Some(r) = super::media::parse(&v)? {
        return Ok(r);
    }
    if let Some(r) = super::pc_start::parse(&v)? {
        return Ok(r);
    }
    let o = object(&v, "the request", &["v", "do", "op", "source", "targets", "parts", "grow", "options", "plan"])?;
    if v["v"] != 1 {
        return Err(Fail::protocol("The version of the request is not 1."));
    }
    let apply = match v["do"].as_str() {
        Some("plan") => false,
        Some("apply") => true,
        _ => return Err(Fail::protocol("`do` is not identify, plan or apply.")),
    };
    let op = match v["op"].as_str() {
        Some("clone") => Op::Clone,
        Some("clone_part") => Op::ClonePart,
        Some("restore") => Op::Restore,
        Some("restore_part") => Op::RestorePart,
        Some("table_write") => Op::TableWrite,
        Some("compare") => Op::Compare,
        _ => return Err(Fail::protocol("Unknown operation.")),
    };
    let s = object(&v["source"], "source", &["path", "expect", "volumes", "numbers", "image", "table"])?;
    let source = match (op, s.get("image"), s.get("table")) {
        (Op::TableWrite, None, Some(t)) if s.len() == 1 => Source::Table(t.clone()),
        (Op::Restore | Op::RestorePart | Op::Compare, Some(i), None) if s.len() == 1 => Source::Image(i.clone()),
        (Op::Clone | Op::ClonePart | Op::Compare, None, None) => Source::Disk(disk(&v["source"], true)?),
        _ => return Err(Fail::protocol("The source doesn't fit the operation.")),
    };
    let targets = list(&v["targets"], "targets", MOST_TARGETS)?.iter().map(|t| disk(t, false)).collect::<Result<Vec<_>, _>>()?;
    let mut parts = Vec::new();
    if let Some(all) = o.get("parts").filter(|p| !p.is_null()) {
        for one in list(all, "parts", 128)? {
            object(one, "part", &["from", "start", "length"])?;
            let from = u32::try_from(number(&one["from"], "from")?).map_err(|_| Fail::protocol("A partition number is too large."))?;
            parts.push(Part { from, start: number(&one["start"], "start")?, length: number(&one["length"], "length")? });
        }
    }
    let grow = match o.get("grow") {
        None | Some(Value::Null) => None,
        Some(g) => Some(u32::try_from(number(g, "grow")?).map_err(|_| Fail::protocol("grow is too large."))?),
    };
    let none = Map::new();
    let options = match o.get("options") {
        None | Some(Value::Null) => &none,
        Some(x) => object(x, "options", &["mode", "clean", "new_ids", "check", "delta", "skip_bad", "style", "efi"])?,
    };
    let used = match options.get("mode").map(|m| m.as_str()) {
        None | Some(Some("used")) => true,
        Some(Some("all")) => false,
        _ => return Err(Fail::protocol("`mode` is not used or all.")),
    };
    let gpt = match options.get("style").map(|s| s.as_str()) {
        None => false,
        Some(Some("gpt")) if matches!(op, Op::Clone | Op::Restore) => true,
        _ => return Err(Fail::protocol("`style` is not gpt, or it doesn't go with this operation.")),
    };
    let efi = options.get("efi").map_or(Ok(0), |n| number(n, "efi"))?;
    if efi % (1 << 20) != 0 || efi != 0 && !gpt {
        return Err(Fail::protocol("`efi` needs a `style`, and it is a number of whole MiB."));
    }
    let request = Request {
        apply,
        op,
        source,
        targets,
        parts,
        grow,
        used,
        clean: flag(options, "clean", false)?,
        new_ids: flag(options, "new_ids", false)?,
        check: flag(options, "check", true)?,
        delta: flag(options, "delta", false)?,
        skip_bad: flag(options, "skip_bad", false)?,
        gpt,
        efi,
        plan: o.get("plan").map_or(Ok(String::new()), |p| text(p, "plan"))?,
        change: None,
    };
    let wrong = if request.targets.is_empty() {
        Some("The request has no target.")
    } else if op.one_part() && (request.parts.len() != 1 || request.grow.is_some()) {
        Some("This operation takes exactly one part and no grow.")
    } else if op == Op::TableWrite && (!request.parts.is_empty() || request.grow.is_some()) {
        Some("A saved table takes no parts.")
    } else if !request.parts.is_empty() && request.grow.is_some() {
        Some("`parts` and `grow` don't go together.")
    } else {
        None
    };
    match wrong {
        Some(w) => Err(Fail::protocol(w)),
        None => Ok(request),
    }
}
