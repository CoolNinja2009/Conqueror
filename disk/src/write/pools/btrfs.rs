//! Btrfs: subvolumes, snapshots, scrub and balance. Snapshots, a scrub and a balance don't remove a file, so the running system permits them.
//!
//! A user can own folders of a file system, and can put a link there. So a change works in a private mount of exactly one subvolume, and a delete
//! names the subvolume by its number.
use serde_json::{json, Map, Value};

use super::{bytes_of, call, gone, id_of, is_uuid, new_name, step, Plan, Step, System};
use crate::job::Fail;

const MOST: usize = 300;
/// The folder for snapshots in the subvolume that they belong to.
pub(super) const SNAPSHOTS: &str = ".snapshots";

#[derive(Debug, Clone, PartialEq)]
pub(super) enum What {
    Create(String),
    Snapshot(String, bool),
    Delete(u64),
}
/// A change in the private mount of a subvolume of the file system on a device.
#[derive(Debug, Clone, PartialEq)]
pub(super) struct Inside {
    device: String,
    sub: u64,
    what: What,
}
impl Inside {
    pub(super) fn line(&self) -> String {
        match &self.what {
            What::Create(n) => format!("btrfs subvolume create {n}"),
            What::Snapshot(n, ro) => format!("btrfs subvolume snapshot {}. {SNAPSHOTS}/{n}", if *ro { "-r " } else { "" }),
            What::Delete(id) => format!("btrfs subvolume delete --subvolid {id}"),
        }
    }
}

#[derive(Debug, Clone, Default, PartialEq)]
struct Sub {
    id: u64,
    parent: u64,
    uuid: String,
    snapshot: bool,
    path: String,
}
#[derive(Debug, Default)]
struct Fs {
    uuid: String,
    label: String,
    /// The names in /sys/class/block.
    devices: Vec<String>,
    /// (mount point, number of the subvolume)
    mounts: Vec<(String, u64)>,
}

/// A word of /proc/self/mountinfo and of fstab.
fn unescape(s: &str) -> String {
    s.replace("\\040", " ").replace("\\011", "\t").replace("\\012", "\n").replace("\\134", "\\")
}
/// The running system, or a user of it, needs this subvolume as a folder, also without a mount of its own: "/var/lib/x", "/home", "/home/me".
/// Snapshots in the folder for them are no files of the system.
fn in_system(list: &[Sub], s: &Sub, mounts: &[(String, u64)]) -> bool {
    const FOLDERS: [&str; 14] = ["bin", "boot", "efi", "etc", "gnu", "lib", "lib64", "nix", "opt", "root", "sbin", "srv", "usr", "var"];
    if s.path.split('/').any(|c| c == SNAPSHOTS) {
        return false;
    }
    mounts.iter().any(|(point, id)| {
        // the path below the mounted subvolume. 5 is the top, and it is not in the list
        let below = match list.iter().find(|m| m.id == *id) {
            Some(m) => s.path.strip_prefix(&m.path).and_then(|r| r.strip_prefix('/')),
            None => (*id == 5).then_some(s.path.as_str()),
        };
        let Some(below) = below else { return false };
        let full = format!("{point}/{below}");
        let all: Vec<&str> = full.split('/').filter(|c| !c.is_empty()).collect();
        all.first().is_some_and(|f| FOLDERS.contains(f) || *f == "home" && all.len() <= 2)
    })
}

/// (mount point, device, subvolume) of each btrfs in /proc/self/mountinfo.
fn mounts(text: &str) -> Vec<(String, String, u64)> {
    text.lines()
        .filter_map(|l| {
            let (head, tail) = l.split_once(" - ")?;
            let point = unescape(head.split(' ').nth(4)?);
            let mut t = tail.split(' ');
            let (kind, source, options) = (t.next()?, unescape(t.next()?), t.next()?);
            let id = options.split(',').find_map(|o| o.strip_prefix("subvolid="))?.parse().ok()?;
            (kind == "btrfs").then_some((point, source, id))
        })
        .collect()
}
fn all(sys: &dyn System) -> Vec<Fs> {
    let mounted = mounts(&sys.read("/proc/self/mountinfo").unwrap_or_default());
    let mounted: Vec<(String, Option<String>, u64)> = mounted.into_iter().map(|m| (m.0, sys.class(&m.1), m.2)).collect();
    let mut ids: Vec<String> = sys.list("/sys/fs/btrfs").into_iter().filter(|n| is_uuid(n)).collect();
    ids.sort();
    ids.into_iter()
        .map(|uuid| {
            let mut devices = sys.list(&format!("/sys/fs/btrfs/{uuid}/devices"));
            devices.sort();
            let mounts = mounted.iter().filter(|m| m.1.as_ref().is_some_and(|d| devices.contains(d))).map(|m| (m.0.clone(), m.2)).collect();
            Fs { label: sys.read(&format!("/sys/fs/btrfs/{uuid}/label")).unwrap_or_default().trim().to_string(), uuid, devices, mounts }
        })
        .collect()
}

/// The lines of `btrfs subvolume list -p -u -q`: names and values, and the path last.
fn subs(text: &str) -> Vec<Sub> {
    text.lines()
        .filter_map(|l| {
            let (head, path) = l.split_once(" path ")?;
            let w: Vec<&str> = head.split_whitespace().collect();
            let get = |k: &str| w.iter().position(|x| *x == k).and_then(|i| w.get(i + 1)).copied();
            Some(Sub {
                id: get("ID")?.parse().ok()?,
                parent: get("parent").or(get("level"))?.parse().ok()?,
                uuid: get("uuid").filter(|u| is_uuid(u)).unwrap_or_default().to_string(),
                snapshot: get("parent_uuid").is_some_and(is_uuid),
                path: path.strip_prefix("<FS_TREE>/").unwrap_or(path).to_string(),
            })
        })
        .collect()
}
fn subs_of(sys: &dyn System, point: &str) -> Result<Vec<Sub>, Fail> {
    Ok(subs(&call(sys, "btrfs", &["subvolume", "list", "-p", "-u", "-q", point], &[0])?.out))
}
/// "ID 256 gen 30 top level 5 path @", or "ID 5 (FS_TREE)".
fn default_sub(text: &str) -> u64 {
    text.split_whitespace().nth(1).and_then(|t| t.parse().ok()).unwrap_or(0)
}

/// The number before "%" in brackets or before " left".
fn percent(text: &str) -> Option<f64> {
    let at = text.find('%')?;
    let from = text[..at].rfind(|c: char| !c.is_ascii_digit() && c != '.').map_or(0, |i| i + 1);
    text[from..at].parse().ok()
}
/// (state, percent or -1, errors) of `btrfs scrub status`.
fn scrub(text: &str) -> (&'static str, f64, String) {
    let get = |k: &str| text.lines().find_map(|l| l.trim().strip_prefix(k)).map(str::trim);
    let state = match get("Status:") {
        Some("running") => "running",
        Some("finished") => "done",
        Some("aborted" | "interrupted") => "stopped",
        // btrfs-progs before 5.2
        None if text.contains("running for") => "running",
        None if text.contains("finished after") => "done",
        None if text.contains("was aborted") => "stopped",
        _ => "",
    };
    let errors = get("Error summary:").filter(|e| *e != "no errors found").unwrap_or_default();
    (state, get("Bytes scrubbed:").and_then(percent).unwrap_or(-1.0), errors.chars().filter(|c| !c.is_control()).take(120).collect())
}
fn balance(text: &str) -> (&'static str, f64) {
    let state = if text.contains(" is running") { "running" } else if text.contains(" is paused") { "paused" } else { "" };
    let left = text.split(',').find(|p| p.trim_end().trim_end_matches('.').ends_with("left")).and_then(percent);
    (state, left.map_or(-1.0, |l| (100.0 - l).clamp(0.0, 100.0)))
}

pub(super) fn state(sys: &dyn System, row: &dyn Fn(Value)) -> Result<(), Fail> {
    for f in all(sys) {
        let size: u64 = f.devices.iter().map(|d| super::size_of(sys, d)).sum();
        let points: Vec<&String> = f.mounts.iter().map(|m| &m.0).collect();
        let system = f.mounts.iter().any(|m| sys.of_the_system(&m.0));
        let mut o = json!({"event": "row", "kind": "btrfs", "uuid": f.uuid, "label": f.label, "size": size, "devices": f.devices, "points": points, "system": system});
        let point = f.mounts.first().map(|m| m.0.clone()).filter(|_| sys.have("btrfs"));
        let Some(p) = point else {
            row(o);
            continue;
        };
        let run = |args: &[&str]| sys.run("btrfs", args).map(|r| r.out).unwrap_or_default();
        let (s, done, errors) = scrub(&run(&["scrub", "status", &p]));
        o["scrub"] = json!({"state": s, "percent": done, "errors": errors});
        let (s, done) = balance(&run(&["balance", "status", &p]));
        o["balance"] = json!({"state": s, "percent": done});
        let start = default_sub(&run(&["subvolume", "get-default", &p]));
        let fixed = subs(&run(&["subvolume", "list", "-p", "-u", "-q", "-r", &p]));
        let list = subs_of(sys, &p)?;
        o["more"] = json!(list.len().saturating_sub(MOST));
        row(o);
        for s in list.iter().take(MOST) {
            let at: Vec<&String> = f.mounts.iter().filter(|m| m.1 == s.id).map(|m| &m.0).collect();
            row(json!({"event": "row", "kind": "sub", "fs": f.uuid, "sub": s.id, "parent": s.parent, "uuid": s.uuid, "path": s.path, "snapshot": s.snapshot, "read_only": fixed.iter().any(|x| x.id == s.id),
                "default": s.id == start, "points": at}));
        }
    }
    Ok(())
}

pub(super) fn plan(sys: &dyn System, op: &str, args: &Map<String, Value>, plan: &mut Plan) -> Result<(), Fail> {
    let id = id_of(args, "fs", is_uuid)?;
    let f = all(sys).into_iter().find(|f| f.uuid.eq_ignore_ascii_case(&id)).ok_or_else(|| gone("The Btrfs file system"))?;
    plan.facts.insert("label".into(), json!(f.label));
    let Some(point) = f.mounts.first().map(|m| m.0.clone()) else {
        plan.fail("closed", "Open this drive first.");
        return Ok(());
    };
    if !sys.have("btrfs") {
        return Ok(());          // the plan has the check
    }
    let run = |args: &[&str]| call(sys, "btrfs", args, &[0, 1]).map(|r| r.out);
    let device = format!("/dev/{}", f.devices.first().ok_or_else(|| gone("The disk"))?);
    match op {
        "scrub_start" => {
            if scrub(&run(&["scrub", "status", &point])?).0 == "running" {
                plan.fail("state", "The check runs already.");
            }
            plan.steps.push(step("btrfs", &["scrub", "start", &point]));
        }
        "scrub_stop" => plan.steps.push(step("btrfs", &["scrub", "cancel", &point])),
        "balance_start" => {
            if !balance(&run(&["balance", "status", &point])?).0.is_empty() {
                plan.fail("state", "A balance is there already.");
            }
            let usage = bytes_of(args, "usage")?;
            if !(1..=100).contains(&usage) {
                return Err(Fail::protocol("usage is from 1 to 100."));
            }
            let limits = [format!("-dusage={usage}"), format!("-musage={usage}")];
            let how: Vec<&str> = if usage == 100 { vec!["--full-balance"] } else { limits.iter().map(String::as_str).collect() };
            plan.steps.push(step("btrfs", &[&["balance", "start", "--background"], &how[..], &[point.as_str()]].concat()));
        }
        "balance_stop" => plan.steps.push(step("btrfs", &["balance", "cancel", &point])),
        _ => {
            let sub = bytes_of(args, "sub")?;
            let list = subs_of(sys, &point)?;
            let hit = list.iter().find(|s| s.id == sub);
            // 5 is the top of each file system. It is not in the list
            if hit.is_none() && (sub != 5 || op == "sub_delete") {
                return Err(gone("The subvolume"));
            }
            plan.facts.insert("path".into(), json!(hit.map_or("", |s| s.path.as_str())));
            let what = match op {
                "sub_create" => What::Create(new_name(args)?),
                "sub_snapshot" => What::Snapshot(new_name(args)?, args.get("read_only").and_then(Value::as_bool).unwrap_or(true)),
                _ => {
                    let s = hit.ok_or_else(|| gone("The subvolume"))?;
                    if s.uuid != id_of(args, "uuid", is_uuid)? {
                        return Err(gone("The subvolume"));
                    }
                    if sub < 256 || f.mounts.iter().any(|m| m.1 == sub) {
                        plan.fail("in_use", "This subvolume is open as a folder of the system now.");
                    }
                    if in_system(&list, s, &f.mounts) {
                        plan.fail("system", "The running system has files in this subvolume.");
                    }
                    if list.iter().any(|c| c.parent == sub) {
                        plan.fail("children", "Other subvolumes are in this one. Delete them first.");
                    }
                    if default_sub(&call(sys, "btrfs", &["subvolume", "get-default", &point], &[0])?.out) == sub {
                        plan.fail("default", "The file system opens this subvolume by default.");
                    }
                    // the start of the system can mount it by its name
                    let table = sys.read("/etc/fstab").unwrap_or_default();
                    let named = |o: &str| o.strip_prefix("subvol=").map(|p| unescape(p).trim_matches('/') == s.path) == Some(true) || o == format!("subvolid={sub}");
                    if table.lines().filter(|l| !l.trim_start().starts_with('#')).filter_map(|l| l.split_whitespace().nth(3)).any(|o| o.split(',').any(named)) {
                        plan.fail("fstab", "/etc/fstab mounts this subvolume at each start. Remove this entry first.");
                    }
                    plan.loses = true;
                    What::Delete(sub)
                }
            };
            let at = if matches!(what, What::Delete(_)) { 5 } else { sub };
            plan.steps.push(Step::Btrfs(Inside { device, sub: at, what }));
        }
    }
    Ok(())
}

/// The change in the private mount. The mount goes away also after an error.
pub(super) fn inside(sys: &dyn System, b: &Inside) -> Result<(), Fail> {
    let folder = sys.mount_private(&b.device, b.sub)?;
    let work = || match &b.what {
        What::Create(n) => {
            sys.free_name(&folder, None, n)?;
            call(sys, "btrfs", &["subvolume", "create", &format!("{folder}/{n}")], &[0])
        }
        What::Snapshot(n, ro) => {
            sys.free_name(&folder, Some(SNAPSHOTS), n)?;
            let to = format!("{folder}/{SNAPSHOTS}/{n}");
            let args: &[&str] = if *ro { &["subvolume", "snapshot", "-r", &folder, &to] } else { &["subvolume", "snapshot", &folder, &to] };
            call(sys, "btrfs", args, &[0])
        }
        What::Delete(id) => call(sys, "btrfs", &["subvolume", "delete", "--subvolid", &id.to_string(), &folder], &[0]),
    };
    let result = work();
    // the change is there or not, also when the private mount stays
    let _ = sys.unmount_private(&folder);
    result.map(|_| ())
}

#[cfg(test)]
mod tests {
    use super::*;

    const U1: &str = "8e2f0c1a-1111-2222-3333-0123456789ab";

    #[test]
    fn the_list_of_subvolumes() {
        let text = format!("ID 256 gen 31 parent 5 top level 5 parent_uuid -                                    uuid {U1} path @\n\
                            ID 260 gen 9 parent 256 top level 256 parent_uuid {U1} uuid 9e2f0c1a-1111-2222-3333-0123456789ab path @/.snapshots/my path x\nbroken\n");
        let l = subs(&text);
        assert_eq!(l.len(), 2);
        assert_eq!(l[0], Sub { id: 256, parent: 5, uuid: U1.into(), snapshot: false, path: "@".into() });
        assert!(l[1].snapshot && l[1].parent == 256 && l[1].path == "@/.snapshots/my path x");
        assert_eq!((default_sub("ID 5 (FS_TREE)\n"), default_sub("ID 256 gen 3 top level 5 path @\n"), default_sub("")), (5, 256, 0));
    }

    #[test]
    fn subvolumes_of_the_system() {
        let sub = |id: u64, path: &str| Sub { id, path: path.into(), ..Default::default() };
        let list = [sub(256, "@"), sub(257, "@home")];
        let of = |path: &str, mounts: &[(&str, u64)]| in_system(&list, &sub(300, path), &mounts.iter().map(|m| (m.0.to_string(), m.1)).collect::<Vec<_>>());
        for bad in ["@/var/lib/machines", "@/usr", "@/home", "@/home/me", "@home/me"] {
            assert!(of(bad, &[("/", 256), ("/home", 257)]), "{bad}");
        }
        for good in ["@/films", "@home/me/projects", "@/.snapshots/1/snapshot", "@/home/me/x", "other/var", "@old/var"] {
            assert!(!of(good, &[("/", 256), ("/home", 257)]), "{good}");
        }
        assert!(of("var", &[("/", 5)]) && !of("var", &[("/mnt/disk", 5)]) && !of("var", &[]));
    }

    #[test]
    fn mounted_subvolumes() {
        let text = "22 1 0:44 /@ / rw,noatime shared:1 - btrfs /dev/sda2 rw,space_cache=v2,subvolid=256,subvol=/@\n\
                    23 1 0:44 /x /mnt/my\\040disk rw - btrfs /dev/sda2 rw,subvolid=300,subvol=/x\n24 1 8:1 / /boot rw - ext4 /dev/sda1 rw\n";
        assert_eq!(mounts(text), [("/".to_string(), "/dev/sda2".to_string(), 256), ("/mnt/my disk".into(), "/dev/sda2".into(), 300)]);
    }

    #[test]
    fn the_progress() {
        let new = "UUID:             x\nScrub started:    Mon Jun 25 10:00:00 2018\nStatus:           running\nDuration:         0:00:05\nTotal to scrub:   688.77GiB\nBytes scrubbed:   160.36GiB  (23.28%)\nError summary:    csum=2\n  Corrected:      2\n";
        assert_eq!(scrub(new), ("running", 23.28, "csum=2".to_string()));
        assert_eq!(scrub("UUID: x\n\tno stats available\n"), ("", -1.0, String::new()));
        assert_eq!(scrub("scrub status for x\n\tscrub started at Mon, running for 00:00:05\n").0, "running");
        assert_eq!(scrub("Status:  finished\nError summary:    no errors found\n"), ("done", -1.0, String::new()));
        assert_eq!(balance("Balance on '/x' is running\n3 out of about 10 chunks balanced (4 considered),  70% left\n"), ("running", 30.0));
        assert_eq!(balance("No balance found on '/x'\n"), ("", -1.0));
        assert_eq!(balance("Balance on '/x' is paused\n0 out of about 1 chunks balanced (0 considered), 100% left\n"), ("paused", 0.0));
    }
}
