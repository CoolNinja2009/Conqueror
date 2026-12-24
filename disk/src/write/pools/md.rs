//! RAID with mdadm. The state comes from /sys, which each kernel has in the same form. mdadm gives the ID and makes the changes.
use serde_json::{json, Map, Value};

use super::{content, file_system, gone, id_of, is_system, members, new_name, number, pair, pairs, sector_of, size_of, step, text, Plan, Step, System};
use super::super::session::Host;
use crate::job::Fail;

#[derive(Debug, Clone, PartialEq)]
pub(super) struct Part {
    pub name: String,
    pub slot: String,
    pub state: String,
    /// It has blocks that nobody can read.
    pub bad: bool,
}
impl Part {
    fn has(&self, word: &str) -> bool {
        self.state.split(',').any(|s| s.trim() == word)
    }
}

#[derive(Debug, Clone, Default)]
pub(super) struct Array {
    /// "md127"
    pub name: String,
    pub title: String,
    pub uuid: String,
    level: String,
    metadata: String,
    disks: u64,
    degraded: u64,
    state: String,
    action: String,
    /// The copies are not equal yet, also when no copy runs now (an array that nobody wrote to since the start).
    pending: bool,
    done: u64,
    total: u64,
    speed: u64,
    /// The bytes that each member gives.
    used: u64,
    parts: Vec<Part>,
}
impl Array {
    /// The data is copied or compared now.
    fn works(&self) -> bool {
        !matches!(self.action.as_str(), "" | "idle" | "frozen")
    }
    /// Data stays when this member goes away.
    fn can_lose(&self, p: &Part) -> bool {
        if self.action == "reshape" {
            return false;       // the data moves, and each disk has a part of it
        }
        if !p.has("in_sync") {
            return p.has("spare") || p.has("faulty");       // it has no data that the others don't have. A journal has
        }
        if self.pending {
            return false;
        }
        let others = self.parts.iter().filter(|q| *q != p && q.has("in_sync") && !q.has("faulty") && !q.bad).count() as u64;
        match self.level.as_str() {
            _ if self.works() => false,
            "raid1" => others >= 1,
            "raid4" | "raid5" => self.degraded == 0 && others + 1 >= self.disks,
            "raid6" => self.degraded <= 1 && others + 2 >= self.disks,
            // which two disks have the same data is not clear from here
            "raid10" => self.degraded == 0 && others + 1 >= self.disks,
            _ => false,
        }
    }
}

fn is_id(s: &str) -> bool {
    let p: Vec<&str> = s.split(':').collect();
    p.len() == 4 && p.iter().all(|x| x.len() == 8 && x.bytes().all(|b| b.is_ascii_hexdigit()))
}
fn is_kernel_name(s: &str) -> bool {
    !s.is_empty() && s.len() < 32 && s.bytes().all(|b| b.is_ascii_alphanumeric() || b"_-".contains(&b)) && !s.starts_with('-')
}

fn array(sys: &dyn System, name: &str) -> Option<Array> {
    let dir = format!("/sys/block/{name}/md");
    let get = |k: &str| sys.read(&format!("{dir}/{k}")).unwrap_or_default().trim().to_string();
    let level = get("level");
    if level.is_empty() || !is_kernel_name(name) {
        return None;
    }
    let (done, total) = get("sync_completed").split_once('/').and_then(|(a, b)| Some((a.trim().parse().ok()?, b.trim().parse().ok()?))).unwrap_or((0, 0));
    let mut parts: Vec<Part> = sys
        .list(&dir)
        .into_iter()
        .filter_map(|e| {
            let of = |k: &str| sys.read(&format!("{dir}/{e}/{k}")).unwrap_or_default().trim().to_string();
            Some(Part { name: e.strip_prefix("dev-").filter(|n| is_kernel_name(n))?.to_string(), slot: of("slot"), state: of("state"), bad: !of("bad_blocks").is_empty() })
        })
        .collect();
    parts.sort_by_key(|p| (p.slot.parse::<u64>().unwrap_or(u64::MAX), p.name.clone()));
    let mut a = Array {
        name: name.into(),
        level,
        metadata: get("metadata_version"),
        disks: number(sys, &format!("{dir}/raid_disks")),
        degraded: number(sys, &format!("{dir}/degraded")),
        state: get("array_state"),
        action: get("sync_action"),
        pending: !matches!(get("resync_start").as_str(), "" | "none"),
        speed: get("sync_speed").split_whitespace().next().and_then(|s| s.parse().ok()).unwrap_or(0),
        used: number(sys, &format!("{dir}/component_size")).saturating_mul(1024),
        done,
        total,
        parts,
        ..Default::default()
    };
    if let Ok(r) = sys.run("mdadm", &["--detail", "--export", &format!("/dev/{name}")]) {
        let p = pairs(&r.out);
        a.uuid = Some(pair(&p, "MD_UUID")).filter(|u| is_id(u)).unwrap_or_default().to_ascii_lowercase();
        // "host:name"
        a.title = pair(&p, "MD_NAME").rsplit(':').next().unwrap_or_default().chars().filter(|c| !c.is_control()).take(60).collect();
    }
    Some(a)
}
pub(super) fn arrays(sys: &dyn System) -> Vec<Array> {
    let mut names: Vec<String> = sys.list("/sys/block").into_iter().filter(|n| n.starts_with("md")).collect();
    names.sort();
    names.iter().filter_map(|n| array(sys, n)).collect()
}
/// The array with this ID, as it is now.
pub(super) fn find(sys: &dyn System, args: &Map<String, Value>) -> Result<Array, Fail> {
    let id = id_of(args, "array", is_id)?;
    let mut hits: Vec<Array> = arrays(sys).into_iter().filter(|a| a.uuid.eq_ignore_ascii_case(&id)).collect();
    if hits.len() == 1 { Ok(hits.remove(0)) } else { Err(gone("The RAID")) }
}

pub(super) fn state(sys: &dyn System, row: &dyn Fn(Value)) -> Result<(), Fail> {
    for a in arrays(sys) {
        let points = sys.points(&a.name)?;
        let fs = content(sys, &format!("/dev/{}", a.name))?.kind;
        let parts: Vec<Value> = a.parts.iter().map(|p| json!({"dev": p.name, "slot": p.slot, "state": p.state, "can_fail": !p.has("faulty") && a.can_lose(p)})).collect();
        row(json!({"event": "row", "kind": "md", "dev": a.name, "name": a.title, "uuid": a.uuid, "level": a.level, "size": size_of(sys, &a.name), "disks": a.disks, "degraded": a.degraded,
            "fs": fs, "state": a.state, "action": a.action, "done": a.done, "total": a.total, "speed": a.speed, "members": parts, "system": is_system(sys, &points), "points": points}));
    }
    Ok(())
}

pub(super) fn plan(host: &dyn Host, sys: &dyn System, op: &str, args: &Map<String, Value>, plan: &mut Plan) -> Result<(), Fail> {
    if op == "md_create" {
        return create(host, sys, args, plan);
    }
    let a = find(sys, args)?;
    let device = format!("/dev/{}", a.name);
    plan.facts.insert("array".into(), json!(a.name));
    plan.facts.insert("name".into(), json!(a.title));
    if !a.metadata.starts_with("1.") && !a.metadata.starts_with("0.9") {
        plan.fail("firmware", "The firmware of the PC made this RAID. Change it in the setup of the PC.");
        return Ok(());
    }
    if a.level == "raid0" || a.level == "linear" {
        plan.fail("level", "This RAID has no copy of its data, so no disk of it can change.");
        return Ok(());
    }
    if op == "md_add" {
        members(host, sys, args, 1, plan)?;
        for i in 0..plan.members.len() {
            let (path, size) = (plan.members[i].path(), plan.members[i].size);
            // a second copy on the same disk goes away with the first one
            let disk = sys.class(&plan.members[i].known.path).unwrap_or_default();
            let parts = sys.list(&format!("/sys/block/{disk}"));
            if a.parts.iter().any(|p| !p.has("faulty") && (p.name == disk || parts.contains(&p.name))) {
                plan.fail("same", "This disk is in the RAID already, so one failed disk takes both.");
            }
            // the sectors of the RAID would get larger, and then its file system can't open any more
            let sector = sector_of(sys, &a.name);
            if sector > 0 && u64::from(plan.members[i].sector) > sector {
                plan.fail("sector", "The disk has larger sectors than the RAID.");
            }
            // the array keeps 1 MiB or more of each disk for its own data
            if size < a.used.saturating_add(super::MIB) {
                plan.fail("small", format!("{path} is smaller than the other disks of the RAID."));
            }
        }
        for m in plan.members.clone() {
            plan.steps.push(step("mdadm", &["--manage", &device, "--add", &m.path()]));
        }
        plan.facts.insert("spare".into(), json!(a.degraded == 0));
        return Ok(());
    }
    let (name, slot) = (text(args, "device")?, text(args, "slot")?);
    let p = a.parts.iter().find(|p| p.name == name && p.slot == slot).ok_or_else(|| gone("The disk of the RAID"))?;
    // mdadm knows a disk that isn't connected any more by its name in the kernel
    let path = Some(format!("/dev/{}", p.name)).filter(|d| sys.class(d).is_some()).unwrap_or_else(|| p.name.clone());
    plan.facts.insert("device".into(), json!(p.name));
    if op == "md_fail" {
        if is_system(sys, &sys.points(&a.name)?) && p.has("in_sync") {
            plan.fail("system", "The running system uses this RAID.");
        } else if p.has("faulty") {
            plan.fail("state", "This disk is out of work already.");
        } else if !a.can_lose(p) {
            plan.fail("last", if a.works() { "The RAID copies data now. Wait until it is complete." } else { "The RAID needs this disk. Without it, data is lost." });
        }
        plan.steps.push(step("mdadm", &["--manage", &device, "--fail", &path]));
    } else {
        // a working disk leaves only after md_fail, so there are two clear decisions
        if !p.has("faulty") && !p.has("spare") || p.has("in_sync") {
            plan.fail("state", "This disk works in the RAID. Mark it as failed first.");
        }
        if p.has("spare") && p.slot != "none" {
            plan.fail("state", "The RAID copies data to this disk now. Mark it as failed first.");
        }
        plan.steps.push(step("mdadm", &["--manage", &device, "--remove", &path]));
    }
    Ok(())
}

fn create(host: &dyn Host, sys: &dyn System, args: &Map<String, Value>, plan: &mut Plan) -> Result<(), Fail> {
    let name = new_name(args)?;
    let level = args.get("level").and_then(Value::as_u64).unwrap_or(u64::MAX);
    let (word, least) = match level {
        0 => ("raid0", 2),
        1 => ("raid1", 2),
        5 => ("raid5", 3),
        6 => ("raid6", 4),
        10 => ("raid10", 4),
        _ => return Err(Fail::protocol("The level isn't known.")),
    };
    let device = format!("/dev/md/{name}");
    // a name of the form "127" or "md5" would be a number for mdadm
    if name.bytes().all(|b| b.is_ascii_digit()) || name.strip_prefix("md").is_some_and(|r| r.starts_with(|c: char| c.is_ascii_digit() || c == '_')) {
        plan.fail("name", "Use a name that is not a number.");
    }
    if arrays(sys).iter().any(|a| a.title == name) || sys.class(&device).is_some() {
        plan.fail("name", "Another RAID has this name.");
    }
    members(host, sys, args, least, plan)?;
    let n = plan.members.len() as u64;
    let small = plan.members.iter().map(|m| m.size).min().unwrap_or(0);
    let large = plan.members.iter().map(|m| m.size).max().unwrap_or(0);
    let count = match level {
        0 => n,
        1 => 1,
        5 => n.saturating_sub(1),
        6 => n.saturating_sub(2),
        _ => 0,
    };
    let size = if level == 0 { plan.members.iter().map(|m| m.size).sum() } else if level == 10 { small / 2 * n } else { small * count };
    plan.facts.insert("size".into(), json!(size));
    if level != 0 && large - small > large / 20 {
        plan.warn("sizes", "The RAID uses only the size of the smallest disk on each disk.");
    }
    if level == 0 {
        plan.warn("level", "One failed disk destroys all files of a RAID 0.");
    }
    let count = plan.members.len().to_string();
    let mut all = vec!["--create".to_string(), device.clone(), "--run".into(), format!("--level={word}"), format!("--raid-devices={count}"), "--metadata=1.2".into(), format!("--name={name}")];
    if level != 0 {
        all.push("--bitmap=internal".into());
    }
    all.extend(plan.members.iter().map(|m| m.path()));
    plan.steps.push(Step::Run { program: "mdadm", args: all, good: &[0] });
    plan.steps.push(Step::Settle);
    file_system(args, &name, &device, sys, plan)
}

/// The device of an array for a mount in a folder.
pub(super) fn device(sys: &dyn System, args: &Map<String, Value>) -> Result<String, Fail> {
    Ok(find(sys, args)?.name)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn of(level: &str, degraded: u64, action: &str, states: &[&str]) -> Array {
        let parts = states.iter().enumerate().map(|(i, s)| Part { name: format!("sd{i}"), slot: i.to_string(), state: s.to_string(), bad: false }).collect();
        Array { level: level.into(), degraded, action: action.into(), disks: states.len() as u64, parts, ..Default::default() }
    }
    #[test]
    fn a_disk_that_the_array_needs_stays() {
        let can = |a: Array| a.can_lose(&a.parts[0]);
        assert!(can(of("raid1", 0, "idle", &["in_sync", "in_sync"])));
        assert!(!can(of("raid1", 1, "idle", &["in_sync", "faulty"])));
        assert!(!can(of("raid1", 1, "recover", &["in_sync", "spare"])));
        assert!(can(of("raid1", 1, "recover", &["spare", "in_sync"])));
        assert!(!can(of("raid1", 0, "resync", &["in_sync", "in_sync"])));
        assert!(can(of("raid5", 0, "idle", &["in_sync"; 3])));
        assert!(!can(of("raid5", 1, "idle", &["in_sync", "in_sync", "faulty"])));
        assert!(!can(of("raid5", 0, "idle", &["in_sync", "in_sync", "faulty"])), "the count and the states don't agree");
        assert!(can(of("raid6", 1, "idle", &["in_sync", "in_sync", "in_sync", "faulty"])));
        assert!(!can(of("raid6", 2, "idle", &["in_sync", "in_sync", "faulty", "faulty"])));
        assert!(can(of("raid10", 0, "idle", &["in_sync"; 4])));
        assert!(!can(of("raid10", 1, "idle", &["in_sync", "in_sync", "in_sync", "faulty"])));
        assert!(!can(of("raid0", 0, "", &["in_sync", "in_sync"])));
        assert!(!can(of("raid5", 0, "idle", &["journal", "in_sync", "in_sync", "in_sync"])), "the last writes can be only there");
        assert!(!can(of("raid1", 0, "idle", &["", "in_sync"])), "the state can't be read");
        assert!(!can(of("raid5", 1, "reshape", &["spare", "in_sync", "in_sync", "in_sync"])));
        assert!(!can(Array { pending: true, ..of("raid5", 0, "idle", &["in_sync"; 3]) }), "the kernel waits with the copy");
        let mut a = of("raid1", 0, "idle", &["in_sync", "in_sync"]);
        a.parts[1].bad = true;
        assert!(!can(a), "the other disk can't read all");
    }
    #[test]
    fn ids() {
        assert!(is_id("0a1b2c3d:00000000:FFFFFFFF:12345678"));
        assert!(!is_id("0a1b2c3d:00000000:FFFFFFFF") && !is_id("0a1b2c3d:00000000:FFFFFFFF:1234567 ") && !is_id(""));
    }
}
