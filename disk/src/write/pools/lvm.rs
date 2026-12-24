//! LVM: groups, volumes and snapshots. The programs of LVM give their state as JSON.
//!
//! The order of a cut: first the file system gets smaller, then this code reads its real size again, and only then the volume gets smaller.
use serde_json::{json, Map, Value};

use super::{at_start, bytes_of, content, other_pool, sector_of, file_system, free, gone, holders, id_of, is_system, is_word, members, new_name, step, Plan, Step, System, MIB};
use super::super::session::Host;
use crate::job::Fail;

/// The largest number of volumes that the view gets.
const MOST: usize = 200;

#[derive(Debug, Clone, Default)]
struct Group {
    id: String,
    name: String,
    size: u64,
    free: u64,
    extent: u64,
    missing: u64,
}
#[derive(Debug, Clone, Default)]
struct Disk {
    group: String,
    path: String,
    size: u64,
    free: u64,
}
#[derive(Debug, Clone, Default)]
pub(super) struct Volume {
    id: String,
    name: String,
    group: String,
    path: String,
    dm: String,
    size: u64,
    attr: String,
    /// The ID of the volume that this one is a snapshot of.
    origin: String,
    used: String,
    kinds: Vec<String>,
}
impl Volume {
    fn kind(&self) -> char {
        self.attr.chars().next().unwrap_or('?')
    }
    /// A usual volume: all of its space is on disks, in simple pieces.
    fn plain(&self) -> bool {
        matches!(self.kind(), '-' | 'o') && !self.kinds.is_empty() && self.kinds.iter().all(|k| k == "linear" || k == "striped")
    }
    fn snapshot(&self) -> bool {
        matches!(self.kind(), 's' | 'S') && !self.origin.is_empty()
    }
    fn broken(&self) -> bool {
        matches!(self.attr.chars().nth(4), Some('I' | 'S'))
    }
}

fn is_id(s: &str) -> bool {
    let p: Vec<&str> = s.split('-').collect();
    p.iter().map(|x| x.len()).eq([6, 4, 4, 4, 4, 4, 6]) && s.bytes().all(|b| b == b'-' || b.is_ascii_alphanumeric())
}
/// Names that LVM keeps for itself.
fn reserved(n: &str) -> bool {
    ["snapshot", "pvmove"].iter().any(|w| n.starts_with(w)) || ["_cdata", "_cmeta", "_corig", "_mlog", "_mimage", "_pmspare", "_rimage", "_rmeta", "_tdata", "_tmeta", "_vdata", "_vorigin"].iter().any(|w| n.contains(w))
}

fn rows(sys: &dyn System, program: &str, key: &str, fields: &str) -> Result<Vec<Map<String, Value>>, Fail> {
    let r = sys.run(program, &["--reportformat", "json", "--units", "b", "--nosuffix", "--options", fields])?;
    let v: Option<Value> = serde_json::from_str(&r.out).ok();
    let list = v.as_ref().and_then(|v| v.pointer(&format!("/report/0/{key}"))).and_then(Value::as_array);
    // a missing disk gives a code, but a complete list. No list is an error: it must not look like "no volumes"
    match list {
        Some(l) => Ok(l.iter().filter_map(Value::as_object).cloned().collect()),
        None => Err(Fail::new("engine", format!("{program} gave no list. {}", super::why(&r)))),
    }
}
fn word(o: &Map<String, Value>, k: &str) -> String {
    o.get(k).and_then(Value::as_str).unwrap_or_default().to_string()
}
fn num(o: &Map<String, Value>, k: &str) -> u64 {
    word(o, k).parse().unwrap_or(0)
}

#[derive(Default)]
struct All {
    groups: Vec<Group>,
    disks: Vec<Disk>,
    volumes: Vec<Volume>,
}
fn read(sys: &dyn System) -> Result<All, Fail> {
    let mut a = All::default();
    for o in rows(sys, "vgs", "vg", "vg_uuid,vg_name,vg_size,vg_free,vg_extent_size,vg_missing_pv_count")? {
        a.groups.push(Group { id: word(&o, "vg_uuid"), name: word(&o, "vg_name"), size: num(&o, "vg_size"), free: num(&o, "vg_free"), extent: num(&o, "vg_extent_size"), missing: num(&o, "vg_missing_pv_count") });
    }
    for o in rows(sys, "pvs", "pv", "pv_name,vg_uuid,pv_size,pv_free")? {
        a.disks.push(Disk { group: word(&o, "vg_uuid"), path: word(&o, "pv_name"), size: num(&o, "pv_size"), free: num(&o, "pv_free") });
    }
    // one row for each piece of a volume
    for o in rows(sys, "lvs", "lv", "lv_uuid,lv_name,vg_uuid,lv_path,lv_dm_path,lv_size,lv_attr,origin_uuid,data_percent,segtype")? {
        let id = word(&o, "lv_uuid");
        let at = a.volumes.iter().position(|v| v.id == id).unwrap_or_else(|| {
            a.volumes.push(Volume {
                id,
                name: word(&o, "lv_name"),
                group: word(&o, "vg_uuid"),
                path: word(&o, "lv_path"),
                dm: word(&o, "lv_dm_path"),
                size: num(&o, "lv_size"),
                attr: word(&o, "lv_attr"),
                origin: word(&o, "origin_uuid"),
                used: word(&o, "data_percent"),
                kinds: Vec::new(),
            });
            a.volumes.len() - 1
        });
        a.volumes[at].kinds.push(word(&o, "segtype"));
    }
    // these texts go to programs
    let good = |g: &Group| is_id(&g.id) && is_word(&g.name) && g.extent > 0;
    a.groups.retain(good);
    a.disks.retain(|d| d.path.starts_with("/dev/"));
    a.volumes.retain(|v| is_id(&v.id) && is_word(&v.name));
    Ok(a)
}
impl All {
    fn group(&self, id: &str) -> Result<&Group, Fail> {
        let g = self.groups.iter().find(|g| g.id == id).ok_or_else(|| gone("The volume group"))?;
        if self.groups.iter().filter(|h| h.name == g.name).count() > 1 {
            return Err(Fail::new("check", "Two volume groups have the same name."));
        }
        Ok(g)
    }
    fn volume(&self, id: &str) -> Result<&Volume, Fail> {
        self.volumes.iter().find(|v| v.id == id).ok_or_else(|| gone("The volume"))
    }
    fn snapshots(&self, v: &Volume) -> usize {
        self.volumes.iter().filter(|s| s.origin == v.id && s.snapshot()).count()
    }
    /// The running system has files in this group.
    fn system(&self, sys: &dyn System, g: &Group) -> Result<bool, Fail> {
        for d in self.disks.iter().filter(|d| d.group == g.id) {
            if let Some(n) = sys.class(&d.path) {
                if is_system(sys, &sys.points(&n)?) {
                    return Ok(true);
                }
            }
        }
        Ok(false)
    }
}

pub(super) fn state(sys: &dyn System, row: &dyn Fn(Value)) -> Result<(), Fail> {
    if !sys.have("vgs") {
        return Ok(());
    }
    let a = read(sys)?;
    for g in &a.groups {
        let disks: Vec<Value> = a.disks.iter().filter(|d| d.group == g.id).map(|d| json!({"dev": d.path, "size": d.size, "free": d.free})).collect();
        row(json!({"event": "row", "kind": "vg", "uuid": g.id, "name": g.name, "size": g.size, "free": g.free, "extent": g.extent, "missing": g.missing, "disks": disks, "system": a.system(sys, g)?}));
    }
    for v in a.volumes.iter().take(MOST) {
        let name = sys.class(&v.dm);
        let points = name.as_deref().map(|n| sys.points(n)).transpose()?.unwrap_or_default();
        let fs = if name.is_some() && !v.snapshot() { content(sys, &v.path)?.kind } else { String::new() };
        row(json!({"event": "row", "kind": "lv", "uuid": v.id, "group": v.group, "name": v.name, "path": v.path, "size": v.size, "fs": fs, "origin": v.origin, "snapshot": v.snapshot(), "plain": v.plain(),
            "broken": v.broken(), "merging": matches!(v.kind(), 'S' | 'O'), "used": v.used.parse::<f64>().unwrap_or(-1.0), "snapshots": a.snapshots(v), "points": points}));
    }
    Ok(())
}

/// The number of pieces for a size. All of them go into the new volume.
fn pieces(bytes: u64, g: &Group) -> u64 {
    bytes.div_ceil(g.extent).max(1)
}

pub(super) fn plan(host: &dyn Host, sys: &dyn System, op: &str, args: &Map<String, Value>, plan: &mut Plan) -> Result<(), Fail> {
    if !sys.have("vgs") {
        return Ok(());          // the plan has the check
    }
    let a = read(sys)?;
    if op == "vg_create" {
        let name = new_name(args)?;
        if a.groups.iter().any(|g| g.name == name) || sys.class(&format!("/dev/{name}")).is_some() || !sys.list(&format!("/dev/{name}")).is_empty() {
            plan.fail("name", "Another group or device has this name.");
        }
        members(host, sys, args, 1, plan)?;
        let paths: Vec<String> = plan.members.iter().map(|m| m.path()).collect();
        let list: Vec<&str> = paths.iter().map(String::as_str).collect();
        plan.steps.push(step("pvcreate", &list));
        plan.steps.push(step("vgcreate", &[&[name.as_str()], &list[..]].concat()));
        plan.facts.insert("size".into(), json!(plan.members.iter().map(|m| m.size).sum::<u64>()));
        return Ok(());
    }
    if op.starts_with("vg_") || op == "lv_create" {
        let id = id_of(args, "group", is_id)?;
        let g = a.group(&id)?;
        plan.facts.insert("group".into(), json!(g.name));
        if a.system(sys, g)? {
            plan.fail("system", "The running system uses this volume group.");
        }
        if g.missing > 0 {
            plan.fail("missing_disk", "A disk of this volume group isn't connected.");
        }
        match op {
            "vg_add" => {
                members(host, sys, args, 1, plan)?;
                // LVM refuses this too, but only after the disk is empty
                let there: Vec<u64> = a.disks.iter().filter(|d| d.group == g.id).filter_map(|d| Some(sector_of(sys, &sys.class(&d.path)?))).filter(|n| *n > 0).collect();
                if plan.members.iter().any(|m| there.iter().any(|n| *n != u64::from(m.sector))) {
                    plan.fail("sector", "The disk has another sector size than the disks of the group.");
                }
                let paths: Vec<String> = plan.members.iter().map(|m| m.path()).collect();
                let list: Vec<&str> = paths.iter().map(String::as_str).collect();
                plan.steps.push(step("pvcreate", &list));
                plan.steps.push(step("vgextend", &[&[g.name.as_str()], &list[..]].concat()));
            }
            "vg_remove" => {
                if a.volumes.iter().any(|v| v.group == g.id) {
                    plan.fail("volumes", "This group has volumes. Remove them first.");
                }
                // without --yes: LVM would remove volumes that this code doesn't see
                plan.steps.push(step("vgremove", &[&g.name]));
                let disks: Vec<&str> = a.disks.iter().filter(|d| d.group == g.id).map(|d| d.path.as_str()).collect();
                plan.steps.push(step("pvremove", &disks));
            }
            _ => {
                let name = volume_name(&a, g, args, plan)?;
                let size = bytes_of(args, "size")?;
                let n = if size == 0 { g.free / g.extent } else { pieces(size, g) };
                if n == 0 || n.saturating_mul(g.extent) > g.free {
                    plan.fail("space", "The volume group doesn't have this much free space.");
                }
                let device = format!("/dev/{}/{name}", g.name);
                plan.steps.push(step("lvcreate", &["--yes", "--wipesignatures", "y", "--extents", &n.to_string(), "--name", &name, &g.name]));
                plan.steps.push(Step::Settle);
                plan.facts.insert("size".into(), json!(n.saturating_mul(g.extent)));
                file_system(args, &name, &device, sys, plan)?;
            }
        }
        return Ok(());
    }

    let id = id_of(args, "volume", is_id)?;
    let v = a.volume(&id)?;
    let g = a.group(&v.group)?;
    let device = format!("/dev/{}/{}", g.name, v.name);
    plan.facts.insert("volume".into(), json!(v.name));
    plan.facts.insert("group".into(), json!(g.name));
    if a.system(sys, g)? {
        plan.fail("system", "The running system uses this volume group.");
        return Ok(());
    }
    if g.missing > 0 {
        plan.fail("missing_disk", "A disk of this volume group isn't connected.");
        return Ok(());
    }
    let Some(dm) = sys.class(&v.dm).filter(|_| v.path == device) else {
        plan.fail("inactive", "This volume isn't active.");
        return Ok(());
    };
    match op {
        "lv_grow" | "lv_shrink" => resize(sys, op == "lv_grow", args, (&a, v, g), &device, &dm, plan),
        "lv_snapshot" => {
            let name = volume_name(&a, g, args, plan)?;
            if !v.plain() {
                plan.fail("kind", "Conqueror can't make a snapshot of this kind of volume.");
            }
            let n = pieces(bytes_of(args, "size")?, g);
            if n.saturating_mul(g.extent) > g.free {
                plan.fail("space", "The volume group doesn't have this much free space.");
            }
            plan.facts.insert("size".into(), json!(n.saturating_mul(g.extent)));
            plan.steps.push(step("lvcreate", &["--snapshot", "--extents", &n.to_string(), "--name", &name, &device]));
            Ok(())
        }
        "lv_merge" => {
            if !v.snapshot() || v.kind() == 'S' {
                plan.fail("kind", "This volume isn't a snapshot that can go back.");
                return Ok(());
            }
            if v.broken() || v.used.parse::<f64>().is_ok_and(|p| p >= 100.0) {
                plan.fail("broken", "The snapshot was full, so it lost its data.");
            }
            let origin = a.volume(&v.origin)?;
            plan.facts.insert("origin".into(), json!(origin.name));
            plan.loses = true;
            if let Some(o) = sys.class(&origin.dm) {
                free(sys, &o, plan)?;
            }
            free(sys, &dm, plan)?;
            dedupe(plan);
            plan.steps.push(step("lvconvert", &["--merge", "--background", &format!("{}/{}", g.name, v.name)]));
            Ok(())
        }
        _ => {
            if !matches!(v.kind(), '-' | 's' | 'V' | 'r' | 'm') {
                plan.fail("kind", if v.kind() == 'o' { "This volume has snapshots. Remove them first." } else { "Conqueror can't remove this kind of volume." });
            }
            if a.snapshots(v) > 0 {
                plan.fail("snapshots", "This volume has snapshots. Remove them first.");
            }
            let c = content(sys, &device)?;
            // a snapshot has the ID of its volume, so only a path tells that a line is for the snapshot
            if at_start(sys, &dm, if v.snapshot() { "" } else { &c.uuid }) {
                plan.fail("fstab", "/etc/fstab or /etc/crypttab opens this volume at each start. Remove this entry first.");
            }
            if let Some(t) = other_pool(sys, &dm, &c)?.filter(|_| !v.snapshot()) {
                plan.fail("member", t);
            }
            plan.loses = true;
            free(sys, &dm, plan)?;
            plan.steps.push(step("lvremove", &["--yes", &format!("{}/{}", g.name, v.name)]));
            Ok(())
        }
    }
}

/// One unmount for each mount point.
fn dedupe(plan: &mut Plan) {
    let mut seen: Vec<Step> = Vec::new();
    plan.steps.retain(|s| {
        let new = !seen.contains(s);
        seen.push(s.clone());
        new
    });
}

fn volume_name(a: &All, g: &Group, args: &Map<String, Value>, plan: &mut Plan) -> Result<String, Fail> {
    let name = new_name(args)?;
    if reserved(&name) {
        plan.fail("name", "LVM keeps this name for itself.");
    }
    if a.volumes.iter().any(|v| v.group == g.id && v.name == name) {
        plan.fail("name", "Another volume has this name.");
    }
    Ok(name)
}

fn resize(sys: &dyn System, larger: bool, args: &Map<String, Value>, of: (&All, &Volume, &Group), device: &str, dm: &str, plan: &mut Plan) -> Result<(), Fail> {
    let (a, v, g) = of;
    let n = if larger { pieces(bytes_of(args, "size")?, g) } else { (bytes_of(args, "size")? / g.extent).max(1) };
    let size = n.saturating_mul(g.extent);
    let c = content(sys, device)?;
    let extents = n.to_string();
    plan.facts.insert("size".into(), json!(size));
    plan.facts.insert("old_size".into(), json!(v.size));
    plan.facts.insert("content".into(), json!(c.kind));
    if larger != (size > v.size) || size == v.size {
        plan.fail("size", "The new size isn't possible.");
        return Ok(());
    }
    if larger && size - v.size > g.free {
        plan.fail("space", "The volume group doesn't have this much free space.");
        return Ok(());
    }
    if a.snapshots(v) > 0 {
        plan.fail("snapshots", "This volume has snapshots. Remove them first.");
        return Ok(());
    }
    if larger && v.snapshot() {
        // more room for the changes. The snapshot itself keeps its size
        plan.steps.push(step("lvextend", &["--extents", &extents, device]));
        return Ok(());
    }
    if !v.plain() {
        plan.fail("kind", "Conqueror can't change the size of this kind of volume.");
        return Ok(());
    }
    let ext = matches!(c.kind.as_str(), "ext2" | "ext3" | "ext4");
    let points = sys.points(dm)?;
    // the code 1 of e2fsck: it corrected something, and all is good now
    let check = Step::Run { program: "e2fsck", args: vec!["-f".into(), "-p".into(), device.into()], good: &[0, 1] };
    if larger {
        let extend = step("lvextend", &["--extents", &extents, device]);
        match (c.kind.as_str(), points.first()) {
            _ if ext => {
                if points.is_empty() {
                    plan.steps.push(check);
                }
                plan.steps.push(extend);
                plan.steps.push(step("resize2fs", &[device]));
            }
            ("xfs", Some(p)) => plan.steps.extend([extend, step("xfs_growfs", &[p])]),
            ("btrfs", Some(p)) => plan.steps.extend([extend, step("btrfs", &["filesystem", "resize", "max", p])]),
            ("xfs" | "btrfs", None) => plan.fail("closed", "This file system grows only while the volume is open. Open it first."),
            _ => {
                plan.warn("content", "Only the volume gets larger. Its content keeps its size.");
                plan.steps.push(extend);
            }
        }
        return Ok(());
    }
    if !ext || c.unsure {
        plan.fail("content", "Only a volume with an ext4 file system can get smaller.");
        return Ok(());
    }
    // LVM can round the size down to all disks of a striped volume, so it would cut the end of the file system
    if v.kinds.iter().any(|k| k != "linear") {
        plan.fail("kind", "Conqueror can't change the size of this kind of volume.");
        return Ok(());
    }
    if g.extent % 1024 != 0 {
        plan.fail("size", "The new size isn't possible.");
        return Ok(());
    }
    if !free(sys, dm, plan)? {
        return Ok(());
    }
    let least = least_ext(sys, device);
    plan.facts.insert("least".into(), json!(least));
    match least {
        None => plan.fail("least", "The file system doesn't tell its smallest size. Check it for errors first."),
        Some(l) if size < l => plan.fail("full", "The files on this volume need more space than that."),
        _ => {}
    }
    plan.steps.push(check);
    plan.steps.push(step("resize2fs", &[device, &format!("{}K", size / 1024)]));
    plan.steps.push(Step::Fits(device.into(), size));
    plan.steps.push(step("lvreduce", &["--yes", "--extents", &extents, device]));
    plan.steps.push(Step::Run { program: "e2fsck", args: vec!["-f".into(), "-n".into(), device.into()], good: &[0] });
    Ok(())
}

/// The smallest size of an ext file system, with some room, because the program gives an estimate.
fn least_ext(sys: &dyn System, device: &str) -> Option<u64> {
    let r = sys.run("resize2fs", &["-P", device]).ok().filter(|r| r.code == 0)?;
    let blocks: u64 = r.out.lines().find_map(|l| l.rsplit_once(':').filter(|p| p.0.contains("minimum size")))?.1.trim().parse().ok()?;
    let d = sys.run("dumpe2fs", &["-h", device]).ok().filter(|r| r.code == 0)?;
    let block: u64 = d.out.lines().find_map(|l| l.strip_prefix("Block size:"))?.trim().parse().ok()?;
    let n = blocks.checked_mul(block)?;
    Some(n.saturating_add(n / 20).saturating_add(4 * MIB))
}

/// The device of a volume for a mount in a folder.
pub(super) fn device(sys: &dyn System, args: &Map<String, Value>) -> Result<String, Fail> {
    let id = id_of(args, "volume", is_id)?;
    let a = read(sys)?;
    let v = a.volume(&id)?;
    if !holders(sys, &sys.class(&v.dm).unwrap_or_default()).is_empty() && !matches!(v.kind(), 'o') {
        return Err(Fail::new("check", "Another device uses this volume."));
    }
    sys.class(&v.dm).ok_or_else(|| Fail::new("check", "This volume isn't active."))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ids_and_names() {
        assert!(is_id("QxGqRb-0abc-1def-2ghi-3jkl-4mno-5pqrst"));
        assert!(!is_id("QxGqRb-0abc-1def-2ghi-3jkl-4mno-5pqrs") && !is_id("QxGqRb/0abc-1def-2ghi-3jkl-4mno-5pqrst") && !is_id(""));
        assert!(reserved("snapshot1") && reserved("a_rimage_0") && !reserved("my-snapshot"));
        let g = Group { extent: 4 * MIB, ..Default::default() };
        assert_eq!((pieces(1, &g), pieces(4 * MIB, &g), pieces(4 * MIB + 1, &g), pieces(0, &g)), (1, 1, 2, 1));
    }
    #[test]
    fn kinds() {
        let v = |attr: &str, kinds: &[&str], origin: &str| Volume { attr: attr.into(), origin: origin.into(), kinds: kinds.iter().map(|k| k.to_string()).collect(), ..Default::default() };
        assert!(v("-wi-a-----", &["linear"], "").plain() && v("owi-aos---", &["linear", "striped"], "").plain());
        assert!(!v("Vwi-a-tz--", &["thin"], "").plain() && !v("twi-aotz--", &["thin-pool"], "").plain() && !v("-wi-a-----", &[], "").plain());
        assert!(v("swi-a-s---", &["linear"], "x").snapshot() && !v("Vwi-a-tz-k", &["thin"], "x").snapshot());
        assert!(v("swi-I-s---", &["linear"], "x").broken() && !v("swi-a-s---", &["linear"], "x").broken());
    }
}
