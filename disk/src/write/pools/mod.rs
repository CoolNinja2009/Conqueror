//! RAID (mdadm), LVM, Btrfs, ZFS and folders of Linux (docs/notes/disks-pools-protocol.md): the operations `pool_state`, `pool_plan` and
//! `pool_apply` of the session. Only Linux has them. The programs of the system do the work.
//!
//! The rules: a request names a disk by its identity, and an array, a volume or a file system by its ID. No path and no word of a request comes
//! to a program without a strict check. A plan is a list of steps from the state of the system. The apply makes the plan again directly before
//! the first step, and it refuses when one byte of it is different. `System` is the PC, so the tests have no device.
use std::sync::{Mutex, PoisonError};
use std::time::Instant;

use serde_json::{json, Map, Value};
use sha2::{Digest, Sha256};

use super::run::Control;
use super::session::{known_json, locate, no_system, object, tell, text, want_of, Area, Host, Known};
use crate::job::{Fail, Out};

mod btrfs;
mod folder;
#[cfg(target_os = "linux")]
pub mod linux;
mod lvm;
mod md;
mod zfs;

pub(super) const MIB: u64 = 1 << 20;
const MOST_MEMBERS: usize = 16;
/// Smaller partitions have no use in an array or a group.
const LEAST_MEMBER: u64 = 256 * MIB;

/// The end of a program.
#[derive(Debug, Clone, Default)]
pub struct Ran {
    pub code: i32,
    pub out: String,
    pub err: String,
}

/// What this module needs from Linux. A name of a device is its name in /sys/class/block.
pub trait System: Send + Sync {
    fn have(&self, program: &str) -> bool;
    /// Starts a program by its full path, without a shell, and waits for its end.
    fn run(&self, program: &str, args: &[&str]) -> Result<Ran, Fail>;
    /// A file of /proc, /sys or /etc, without the line ends at its end when it is in /sys.
    fn read(&self, path: &str) -> Option<String>;
    fn list(&self, folder: &str) -> Vec<String>;
    /// The name of the device of a path in /dev.
    fn class(&self, path: &str) -> Option<String>;
    /// The mount points of all that is on a device, and "swap".
    fn points(&self, name: &str) -> Result<Vec<String>, Fail>;
    fn of_the_system(&self, point: &str) -> bool;
    /// Without force. An error with the code `locked` when a program uses files there.
    fn unmount(&self, point: &str) -> Result<(), Fail>;
    /// Ok(owner, group) when it is an empty folder without a link in its path.
    fn empty_folder(&self, path: &str) -> Result<(u32, u32), Fail>;
    /// Replaces /etc/fstab in one step when it still has the old text. The result: the path of the saved copy.
    fn replace_fstab(&self, old: &str, new: &str) -> Result<String, Fail>;
    /// Mounts a btrfs subvolume in a folder that only root can open.
    fn mount_private(&self, device: &str, subvolume: u64) -> Result<String, Fail>;
    fn unmount_private(&self, folder: &str) -> Result<(), Fail>;
    /// In a folder of `mount_private`: the name is not there yet. `sub`: a folder for snapshots, made when it is not there.
    fn free_name(&self, folder: &str, sub: Option<&str>, name: &str) -> Result<(), Fail>;
}

#[derive(Debug, Clone, PartialEq)]
enum Step {
    Run { program: &'static str, args: Vec<String>, good: &'static [i32] },
    /// udev reads the new devices.
    Settle,
    Unmount(String),
    /// Unmounts what is on the member with this index.
    Release(usize),
    /// The ext file system on the device is not larger than this. It stands before each step that cuts a volume.
    Fits(String, u64),
    Btrfs(btrfs::Inside),
    FolderAdd { folder: String, old: String, new: String },
    FolderRemove { old: String, new: String },
}

/// A program and its arguments. The exit code must be 0.
fn step(program: &'static str, args: &[&str]) -> Step {
    Step::Run { program, args: args.iter().map(|a| a.to_string()).collect(), good: &[0] }
}

/// A disk or a partition that goes into an array or a group. All of its data goes away.
#[derive(Clone)]
struct Member {
    known: Known,
    area: Area,
    name: String,
    size: u64,
    sector: u32,
}
impl Member {
    fn path(&self) -> String {
        format!("/dev/{}", self.name)
    }
}

#[derive(Default)]
struct Plan {
    loses: bool,
    steps: Vec<Step>,
    /// (id, "fail" or "warn", text)
    checks: Vec<(&'static str, &'static str, String)>,
    facts: Map<String, Value>,
    members: Vec<Member>,
}
impl Plan {
    fn fail(&mut self, id: &'static str, text: impl Into<String>) {
        self.checks.push((id, "fail", text.into()));
    }
    fn warn(&mut self, id: &'static str, text: impl Into<String>) {
        self.checks.push((id, "warn", text.into()));
    }
    fn can(&self) -> bool {
        !self.steps.is_empty() && self.checks.iter().all(|c| c.1 != "fail")
    }
    /// All that the plan depends on.
    fn hash(&self) -> String {
        let mut h = Sha256::new();
        h.update(format!("{:?} {:?} {}", self.steps, self.checks, Value::Object(self.facts.clone())));
        for m in &self.members {
            h.update(format!("|{} {} {} {} {:?}", m.name, m.size, m.known.stamp, known_json(&m.known), m.area));
        }
        h.finalize().iter().map(|b| format!("{b:02x}")).collect()
    }
    fn json(&self) -> Value {
        let steps: Vec<String> = self.steps.iter().filter_map(line).collect();
        let checks: Vec<Value> = self.checks.iter().map(|c| json!({"id": c.0, "status": c.1, "detail": c.2})).collect();
        json!({"can_apply": self.can(), "loses_data": self.loses, "steps": steps, "checks": checks, "facts": self.facts})
    }
}

/// A step as the user reads it.
fn line(s: &Step) -> Option<String> {
    Some(match s {
        Step::Run { program, args, .. } => format!("{program} {}", args.join(" ")),
        Step::Unmount(p) => format!("umount {p}"),
        Step::Btrfs(b) => b.line(),
        Step::FolderAdd { folder, .. } => format!("mount {folder}"),
        Step::FolderRemove { .. } => "/etc/fstab".into(),
        Step::Release(_) | Step::Settle | Step::Fits(..) => return None,
    })
}

/// The newest plan of a session. One plan is good for one apply.
#[derive(Default)]
pub struct Kept(Mutex<(u64, Option<(u64, Map<String, Value>, String)>)>);

// ---- words of a request --------------------------------------------------------------------------------------------------------------

/// A name for a new array, group, volume or subvolume.
fn new_name(o: &Map<String, Value>) -> Result<String, Fail> {
    let n = text(o, "name")?;
    let good = !n.is_empty() && n.len() <= 30 && n.as_bytes()[0].is_ascii_alphanumeric() && n.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-');
    if good { Ok(n) } else { Err(Fail::new("name", "The name isn't valid.")) }
}
fn bytes_of(o: &Map<String, Value>, key: &str) -> Result<u64, Fail> {
    o.get(key).and_then(Value::as_u64).filter(|n| *n < 1 << 60).ok_or_else(|| Fail::protocol(format!("{key} is not a size.")))
}
/// `8-4-4-4-12` hex digits.
fn is_uuid(s: &str) -> bool {
    let p: Vec<&str> = s.split('-').collect();
    p.iter().map(|x| x.len()).eq([8, 4, 4, 4, 12]) && s.bytes().all(|b| b == b'-' || b.is_ascii_hexdigit())
}
/// A name that a program of the system gave. It must not look like an option, and it must not have a space or a control character.
fn is_word(s: &str) -> bool {
    !s.is_empty() && s.len() < 256 && !s.starts_with(['-', '.']) && s.bytes().all(|b| b.is_ascii_alphanumeric() || b"_+.-:".contains(&b))
}
fn id_of(o: &Map<String, Value>, key: &str, good: fn(&str) -> bool) -> Result<String, Fail> {
    text(o, key)?.split_whitespace().next().filter(|s| good(s)).map(str::to_string).ok_or_else(|| Fail::protocol(format!("{key} is not valid.")))
}
fn gone(what: &str) -> Fail {
    Fail::new("identity", format!("{what} isn't there anymore."))
}

/// The file system for a new array or volume: steps on the device, which Conqueror made a moment ago. An old file system can be in its data.
fn file_system(o: &Map<String, Value>, name: &str, device: &str, sys: &dyn System, plan: &mut Plan) -> Result<(), Fail> {
    let fs = o.get("fs").and_then(Value::as_str).unwrap_or_default();
    let (program, most): (&'static str, usize) = match fs {
        "" => ("", 0),
        "ext4" => ("mkfs.ext4", 16),
        "xfs" => ("mkfs.xfs", 12),
        "btrfs" => ("mkfs.btrfs", 30),
        _ => return Err(Fail::protocol("The file system isn't known.")),
    };
    plan.steps.push(step("wipefs", &["--all", device]));
    if fs.is_empty() {
        return Ok(());
    }
    if !sys.have(program) {
        plan.fail("missing", format!("The program {program} isn't installed."));
    }
    let label = &name[..name.len().min(most)];
    plan.steps.push(step(program, &if fs == "ext4" { vec!["-q", "-L", label, device] } else { vec!["-q", "-L", label, device] }));
    plan.steps.push(Step::Settle);
    Ok(())
}

// ---- facts of the system -------------------------------------------------------------------------------------------------------------

/// KEY=value lines.
fn pairs(text: &str) -> Vec<(&str, &str)> {
    text.lines().filter_map(|l| l.trim().split_once('=')).collect()
}
fn pair<'a>(list: &[(&'a str, &'a str)], key: &str) -> &'a str {
    list.iter().find(|p| p.0 == key).map_or("", |p| p.1)
}

/// What is on a device.
#[derive(Debug, Default, Clone)]
struct Content {
    kind: String,
    uuid: String,
    unsure: bool,
}
fn content(sys: &dyn System, device: &str) -> Result<Content, Fail> {
    let r = sys.run("blkid", &["--probe", "--output", "export", device])?;
    let p = pairs(&r.out);
    match r.code {
        0 => Ok(Content { kind: pair(&p, "TYPE").into(), uuid: pair(&p, "UUID").into(), unsure: false }),
        2 => Ok(Content::default()),
        _ => Ok(Content { unsure: true, ..Default::default() }),
    }
}
fn number(sys: &dyn System, path: &str) -> u64 {
    sys.read(path).and_then(|t| t.trim().parse().ok()).unwrap_or(0)
}
fn size_of(sys: &dyn System, name: &str) -> u64 {
    number(sys, &format!("/sys/class/block/{name}/size")).saturating_mul(512)
}
/// The size of a sector as programs see it. A partition has the one of its disk. 0: not known.
fn sector_of(sys: &dyn System, name: &str) -> u64 {
    let at = |dir: &str| number(sys, &format!("/sys/class/block/{name}/{dir}queue/logical_block_size"));
    match at("") { 0 => at("../"), n => n }
}
fn holders(sys: &dyn System, name: &str) -> Vec<String> {
    sys.list(&format!("/sys/class/block/{name}/holders"))
}
fn is_system(sys: &dyn System, points: &[String]) -> bool {
    points.iter().any(|p| sys.of_the_system(p))
}

/// Another pool needs what is on this device: the text for the user. Each program tells its own member with another name.
fn other_pool(sys: &dyn System, name: &str, c: &Content) -> Result<Option<String>, Fail> {
    if c.kind.ends_with("_member") || ["bcache", "bcachefs", "drbd", "ceph_bluestore"].contains(&c.kind.as_str()) {
        return Ok(Some(format!("/dev/{name} is a part of a RAID, a volume group or a pool. Take it out there, or erase it first.")));
    }
    if c.kind != "btrfs" {
        return Ok(None);
    }
    if !sys.have("btrfs") {
        return Ok(Some(format!("/dev/{name} has Btrfs, and other disks can be a part of it. Install the package btrfs-progs first.")));
    }
    let show = sys.run("btrfs", &["filesystem", "show", &format!("/dev/{name}")])?;
    let more = show.out.split("Total devices").nth(1).and_then(|t| t.split_whitespace().next()?.parse::<u32>().ok());
    Ok((more != Some(1)).then(|| format!("/dev/{name} is a part of a Btrfs file system on more than one disk.")))
}

/// /etc/fstab mounts this device at each start, or /etc/crypttab opens it. Then a change of the device can stop the start of the PC.
/// Without an ID, only the lines with a path count.
fn at_start(sys: &dyn System, name: &str, uuid: &str) -> bool {
    // the second word of crypttab is the device
    let locks = sys.read("/etc/crypttab").unwrap_or_default();
    let locks = locks.lines().map(str::trim).filter(|l| !l.starts_with('#')).filter_map(|l| l.split_ascii_whitespace().nth(1)).collect::<Vec<_>>().join("\n");
    let table = sys.read("/etc/fstab").unwrap_or_default() + "\n" + &locks;
    let by_uuid = |s: &str| !uuid.is_empty() && s.trim_matches('"').eq_ignore_ascii_case(uuid);
    let hit = table.lines().map(str::trim).filter(|l| !l.starts_with('#')).any(|l| {
        let what = l.split_ascii_whitespace().next().unwrap_or_default();
        match what.split_once('=') {
            Some(("UUID", id)) => by_uuid(id),
            Some((key @ ("LABEL" | "PARTUUID" | "PARTLABEL"), id)) => sys.class(&format!("/dev/disk/by-{}/{}", key.to_ascii_lowercase(), id.trim_matches('"'))).as_deref() == Some(name),
            _ => what.starts_with("/dev/") && sys.class(what).as_deref() == Some(name),
        }
    });
    hit
}

/// The steps that unmount the points of a device, the deepest one first. False: the system uses it, and the plan has the check.
fn free(sys: &dyn System, name: &str, plan: &mut Plan) -> Result<bool, Fail> {
    let points = sys.points(name)?;
    if is_system(sys, &points) {
        plan.fail("system", "The running system uses this volume.");
        return Ok(false);
    }
    if !holders(sys, name).is_empty() {
        plan.fail("in_use", "Another device uses this volume, for example an encrypted drive that is open.");
        return Ok(false);
    }
    plan.steps.extend(points.into_iter().map(Step::Unmount));
    Ok(true)
}

/// One member of the request: `{"disk": {...}, "part": {"number","start","length"} or null}`.
fn member(host: &dyn Host, sys: &dyn System, v: &Value, plan: &mut Plan) -> Result<Member, Fail> {
    let o = object(Some(v), "member", &["disk", "part"])?;
    let known = locate(host, &want_of(o.get("disk"), host.images())?, true)?;
    let facts = host.sys(512).facts(&known.path)?;
    let disk = sys.class(&known.path).ok_or_else(|| gone("The disk"))?;
    if facts.twin {
        return Err(Fail::new("identity", "Two disks have the same identity. Disconnect one of them."));
    }
    no_system(host, &known, 512)?;
    let parts: Vec<(String, u64, u64, u64)> = sys
        .list(&format!("/sys/block/{disk}"))
        .into_iter()
        .filter_map(|n| {
            let at = |k: &str| sys.read(&format!("/sys/block/{disk}/{n}/{k}"))?.trim().parse::<u64>().ok();
            Some((n.clone(), at("partition")?, at("start")? * 512, at("size")? * 512))
        })
        .collect();
    let (name, area, size) = match o.get("part") {
        None | Some(Value::Null) => (disk.clone(), Area::Disk, facts.size),
        Some(p) => {
            let p = object(Some(p), "part", &["number", "start", "length"])?;
            let want = (bytes_of(p, "number")?, bytes_of(p, "start")?, bytes_of(p, "length")?);
            let hit = parts.iter().find(|q| (q.1, q.2, q.3) == want).ok_or_else(|| Fail::new("identity", "The partition isn't at its place anymore."))?;
            (hit.0.clone(), Area::Shared(vec![(want.1, want.2)]), want.2)
        }
    };
    let m = Member { size, sector: facts.sector, area, name, known };
    let path = m.path();
    if facts.read_only {
        plan.fail("read_only", format!("{path} is read-only."));
    }
    if size < LEAST_MEMBER {
        plan.fail("small", format!("{path} is too small."));
    }
    if let Some(d) = host.stuck(&m.known.path, &m.area)?.first() {
        plan.fail("in_use", format!("{d} is in use by a RAID, a volume group or an encrypted drive."));
    }
    // the old mirror of a full disk also shows the partitions in it
    if m.name != disk {
        let c = content(sys, &format!("/dev/{disk}"))?;
        if c.kind.ends_with("_member") {
            plan.fail("member", format!("/dev/{disk} is a part of a RAID, a volume group or a pool. Take it out there, or erase it first."));
        }
    }
    // the data of a full disk is in its partitions too
    let all: Vec<&str> = std::iter::once(m.name.as_str()).chain(parts.iter().filter(|_| m.name == disk).map(|p| p.0.as_str())).collect();
    for n in all {
        let c = content(sys, &format!("/dev/{n}"))?;
        if c.unsure {
            plan.fail("unsure", format!("Linux can't tell what is on /dev/{n}. Erase it first."));
        } else if let Some(t) = other_pool(sys, n, &c)? {
            plan.fail("member", t);
        }
        if at_start(sys, n, &c.uuid) {
            plan.fail("fstab", format!("/etc/fstab or /etc/crypttab opens /dev/{n} at each start. Remove this entry first."));
        }
    }
    Ok(m)
}

/// The members of a request, each on its own disk, with the steps that empty them. `same`: all need one sector size.
fn members(host: &dyn Host, sys: &dyn System, o: &Map<String, Value>, least: usize, plan: &mut Plan) -> Result<(), Fail> {
    let list = o.get("members").and_then(Value::as_array).filter(|l| !l.is_empty() && l.len() <= MOST_MEMBERS).ok_or_else(|| Fail::protocol("The request has no members, or too many."))?;
    for v in list {
        let m = member(host, sys, v, plan)?;
        if plan.members.iter().any(|q| q.known.path == m.known.path) {
            return Err(Fail::new("check", "Two members are on one disk, so one failed disk takes both."));
        }
        if plan.members.first().is_some_and(|q| q.sector != m.sector) {
            plan.fail("sector", "The disks have different sector sizes.");
        }
        plan.members.push(m);
    }
    if plan.members.len() < least {
        plan.fail("few", format!("This needs {least} disks or more."));
    }
    plan.loses = true;
    // all of them are free before the first one loses its data: a program can hold the last one
    plan.steps.extend((0..plan.members.len()).map(Step::Release));
    for i in 0..plan.members.len() {
        let path = plan.members[i].path();
        plan.steps.push(step("wipefs", &["--all", &path]));
    }
    plan.steps.push(Step::Settle);
    let lost: Vec<String> = plan.members.iter().map(Member::path).collect();
    plan.facts.insert("erased".into(), json!(lost));
    Ok(())
}

// ---- plan ----------------------------------------------------------------------------------------------------------------------------

fn make(host: &dyn Host, sys: &dyn System, args: &Map<String, Value>) -> Result<Plan, Fail> {
    let op = text(args, "op")?;
    let only = |known: &[&str]| object(Some(&Value::Object(args.clone())), "args", &[&["op"], known].concat()).map(|_| ());
    let mut plan = Plan::default();
    let need = |plan: &mut Plan, program: &str, name: &str| {
        if !sys.have(program) {
            plan.fail("missing", format!("The package {name} isn't installed."));
        }
    };
    match op.as_str() {
        "md_create" | "md_add" | "md_fail" | "md_remove" => {
            need(&mut plan, "mdadm", "mdadm");
            only(match op.as_str() {
                "md_create" => &["name", "level", "members", "fs"],
                "md_add" => &["array", "members"],
                _ => &["array", "device", "slot"],
            })?;
            md::plan(host, sys, &op, args, &mut plan)?;
        }
        "vg_create" | "vg_add" | "vg_remove" | "lv_create" | "lv_grow" | "lv_shrink" | "lv_snapshot" | "lv_merge" | "lv_remove" => {
            need(&mut plan, "vgs", "lvm2");
            only(match op.as_str() {
                "vg_create" => &["name", "members"],
                "vg_add" => &["group", "members"],
                "vg_remove" => &["group"],
                "lv_create" => &["group", "name", "size", "fs"],
                "lv_grow" | "lv_shrink" => &["volume", "size"],
                "lv_snapshot" => &["volume", "name", "size"],
                _ => &["volume"],
            })?;
            lvm::plan(host, sys, &op, args, &mut plan)?;
        }
        "sub_create" | "sub_snapshot" | "sub_delete" | "scrub_start" | "scrub_stop" | "balance_start" | "balance_stop" => {
            need(&mut plan, "btrfs", "btrfs-progs");
            only(match op.as_str() {
                "sub_create" => &["fs", "sub", "name"],
                "sub_snapshot" => &["fs", "sub", "name", "read_only"],
                "sub_delete" => &["fs", "sub", "uuid"],
                "balance_start" => &["fs", "usage"],
                _ => &["fs"],
            })?;
            btrfs::plan(sys, &op, args, &mut plan)?;
        }
        "zfs_scrub" | "zfs_stop" => {
            need(&mut plan, "zpool", "zfs-utils");
            only(&["pool"])?;
            zfs::plan(sys, &op, args, &mut plan)?;
        }
        "folder_add" | "folder_remove" => {
            only(if op == "folder_add" { &["disk", "part", "array", "volume", "folder"] } else { &["folder", "uuid"] })?;
            folder::plan(host, sys, &op, args, &mut plan)?;
        }
        _ => return Err(Fail::unsupported("The operation isn't known.")),
    }
    // a program that isn't there must not stop the work in its middle
    if !plan.checks.iter().any(|c| c.0 == "missing") {
        let mut names: Vec<&str> = plan.steps.iter().filter_map(|s| match s {
            Step::Run { program, .. } => Some(*program),
            Step::Fits(..) => Some("dumpe2fs"),
            Step::FolderAdd { .. } => Some("mount"),
            _ => None,
        }).filter(|p| !sys.have(p)).collect();
        names.sort_unstable();
        names.dedup();
        for n in names {
            plan.fail("missing", format!("The program {n} isn't installed."));
        }
    }
    // a refused plan has no steps, so nobody can see one as possible
    if plan.checks.iter().any(|c| c.1 == "fail") {
        plan.steps.clear();
    }
    Ok(plan)
}

// ---- apply ---------------------------------------------------------------------------------------------------------------------------

/// The last lines that a program wrote about its error, in one line.
fn why(r: &Ran) -> String {
    let text = if r.err.trim().is_empty() { &r.out } else { &r.err };
    let lines: Vec<&str> = text.lines().map(str::trim).filter(|l| !l.is_empty()).collect();
    let all = lines[lines.len().saturating_sub(3)..].join(" ");
    all.chars().filter(|c| !c.is_control()).take(300).collect()
}
fn call(sys: &dyn System, program: &str, args: &[&str], good: &[i32]) -> Result<Ran, Fail> {
    let r = sys.run(program, args)?;
    if good.contains(&r.code) { Ok(r) } else { Err(Fail::new("engine", format!("{program} ended with the code {}. {}", r.code, why(&r)))) }
}

/// The size of the ext file system on a device: blocks times the size of a block.
fn ext_size(sys: &dyn System, device: &str) -> Result<u64, Fail> {
    let r = call(sys, "dumpe2fs", &["-h", device], &[0])?;
    let get = |k: &str| r.out.lines().find_map(|l| l.strip_prefix(k)).and_then(|t| t.trim().parse::<u64>().ok());
    let size = get("Block count:").zip(get("Block size:")).and_then(|(n, s)| n.checked_mul(s)).filter(|s| *s > 0);
    size.ok_or_else(|| Fail::new("damaged", "The size of the file system isn't known."))
}

fn do_step(host: &dyn Host, sys: &dyn System, plan: &Plan, s: &Step, done: &mut Map<String, Value>) -> Result<(), Fail> {
    match s {
        Step::Run { program, args, good } => {
            let args: Vec<&str> = args.iter().map(String::as_str).collect();
            call(sys, program, &args, good).map(|_| ())
        }
        Step::Settle => {
            if sys.have("udevadm") {
                let _ = sys.run("udevadm", &["settle", "--timeout=20"]);
            }
            Ok(())
        }
        Step::Unmount(point) => sys.unmount(point),
        Step::Release(i) => host.release(&plan.members[*i].known.path, &plan.members[*i].area),
        Step::Fits(device, most) => match ext_size(sys, device)? {
            n if n <= *most => Ok(()),
            _ => Err(Fail::new("check", "The file system is larger than the new size, so the volume stays as it is.")),
        },
        Step::Btrfs(b) => btrfs::inside(sys, b),
        Step::FolderAdd { folder, old, new } => folder::add(sys, folder, old, new, done),
        Step::FolderRemove { old, new } => folder::remove(sys, old, new, done),
    }
}

fn apply(host: &dyn Host, sys: &dyn System, args: &Map<String, Value>, hash: &str, id: i64, control: &Control, out: &Out) -> Result<Value, Fail> {
    let _lock = host.lock()?;
    let plan = make(host, sys, args)?;
    if !plan.can() || plan.hash() != hash {
        return Err(Fail::new("identity", "The disks changed after the plan. Nothing was written."));
    }
    if let Some(p) = host.battery().filter(|_| plan.loses || plan.steps.iter().any(|s| matches!(s, Step::Fits(..)))) {
        return Err(Fail::new("check", format!("The battery has {p}%. Connect the power supply.")));
    }
    let mut held = Vec::new();
    for m in &plan.members {
        held.push(host.hold(&m.known.path)?);
        if m.known.stamp != host.stamp(&m.known.path) {
            return Err(Fail::new("identity", "A disk was replaced. Nothing was written."));
        }
    }
    control.go()?;
    let start = Instant::now();
    let mut done = Map::new();
    let mut wrote = false;
    for (i, s) in plan.steps.iter().enumerate() {
        tell(out, id, json!({"event": "progress", "phase": "step", "done": i, "total": plan.steps.len()}));
        if let Err(e) = do_step(host, sys, &plan, s, &mut done) {
            // the view tells the user if the disks are as before. These programs can write a part of their work before an error
            let part = matches!(s, Step::Run { program, args, .. } if ["wipefs", "pvcreate", "e2fsck", "resize2fs"].contains(program) || program.starts_with("mkfs.") || args.iter().any(|a| a == "--create"));
            return Err(Fail::new(e.code, format!("{}\u{0}{}", e.text.replace('\0', " "), if wrote || part || e.code == "table" { "later" } else { "first" })));
        }
        // a closed drive is a change that the user sees
        wrote |= !matches!(s, Step::Settle | Step::Release(_) | Step::Fits(..));
    }
    done.insert("seconds".into(), json!(start.elapsed().as_secs()));
    Ok(Value::Object(done))
}

// ---- the operations of the session ---------------------------------------------------------------------------------------------------

/// `pool_state`, `pool_plan` and `pool_apply`. The result has the members of the event `done`.
pub fn work(host: &dyn Host, kept: &Kept, op: &str, args: Option<&Value>, id: i64, control: &Control, out: &Out) -> Result<Value, Fail> {
    let sys = host.pools().ok_or_else(|| Fail::unsupported("Only Linux has this."))?;
    let sys = &*sys;
    let mut kept = kept.0.lock().unwrap_or_else(PoisonError::into_inner);
    match op {
        "pool_state" => {
            let row = |v: Value| tell(out, id, v);
            let has = |p: &str| sys.have(p);
            md::state(sys, &row)?;
            control.go()?;
            let mut problems = Vec::new();
            for part in [lvm::state, btrfs::state, zfs::state] {
                // one broken pool must not hide the others
                if let Err(e) = part(sys, &row) {
                    problems.push(e.text);
                }
                control.go()?;
            }
            folder::state(sys, &row);
            Ok(json!({"tools": {"mdadm": has("mdadm"), "lvm": has("vgs"), "btrfs": has("btrfs"), "zfs": has("zpool"), "ext4": has("mkfs.ext4"), "xfs": has("mkfs.xfs")}, "problems": problems}))
        }
        "pool_plan" => {
            kept.1 = None;
            let o = args.and_then(Value::as_object).ok_or_else(|| Fail::protocol("args is not an object."))?;
            let plan = make(host, sys, o)?;
            control.go()?;
            let mut v = plan.json();
            kept.0 += 1;
            v["pool"] = json!(kept.0);
            if plan.can() {
                kept.1 = Some((kept.0, o.clone(), plan.hash()));
            }
            Ok(v)
        }
        "pool_apply" => {
            let n = object(args, "args", &["pool"])?.get("pool").and_then(Value::as_u64);
            match kept.1.take_if(|k| Some(k.0) == n) {
                Some((_, o, hash)) => apply(host, sys, &o, &hash, id, control, out),
                None => Err(Fail::protocol("The plan isn't the newest plan, or it was used.")),
            }
        }
        _ => Err(Fail::protocol("Unknown operation.")),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn words() {
        let name = |s: &str| new_name(json!({"name": s}).as_object().unwrap()).is_ok();
        for good in ["data", "Data-2", "a_b", "9"] {
            assert!(name(good), "{good}");
        }
        for bad in ["", "-x", "a b", "a/b", "..", ".x", "é", "a\n", "a;b", "$(x)", "0123456789012345678901234567890"] {
            assert!(!name(bad), "{bad}");
        }
        assert!(is_uuid("8e2f0c1a-1111-2222-3333-0123456789ab") && !is_uuid("8e2f0c1a-1111-2222-3333-0123456789a") && !is_uuid("../f0c1a-1111-2222-3333-0123456789ab"));
        assert!(is_word("host:data") && !is_word("-rf") && !is_word("a b") && !is_word("a/b") && !is_word(""));
    }

    #[test]
    fn the_reason_of_a_program() {
        let r = Ran { code: 5, out: "x".into(), err: "  one\n\n two\u{7}\nthree\nfour\n".into() };
        assert_eq!(why(&r), "two three four");
        assert_eq!(why(&Ran { out: "only out\n".into(), ..Default::default() }), "only out");
    }
}
