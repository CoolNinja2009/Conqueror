//! A partition, a RAID or a volume in an empty folder, by a line in /etc/fstab. The line has our mark, and only a line with the mark goes away.
//! `nofail`: the PC starts also without the disk.
use serde_json::{json, Map, Value};

use super::{content, gone, lvm, md, text, Plan, Step, System};
use super::super::session::{locate, object, want_of, Host};
use crate::job::Fail;

const MARK: &str = "x-conqueror.folder";
/// (type in the table, options, order of the check at the start)
const KINDS: [(&str, bool, u8); 8] = [("ext2", false, 2), ("ext3", false, 2), ("ext4", false, 2), ("xfs", false, 0), ("btrfs", false, 0), ("vfat", true, 0), ("exfat", true, 0), ("ntfs3", true, 0)];

fn escape(s: &str) -> String {
    s.replace('\\', "\\134").replace(' ', "\\040").replace('\t', "\\011")
}
fn plain(s: &str) -> String {
    s.replace("\\040", " ").replace("\\011", "\t").replace("\\134", "\\")
}
/// An ID of a file system goes into the table without a quote.
fn is_fs_id(s: &str) -> bool {
    (4..=40).contains(&s.len()) && s.bytes().all(|b| b.is_ascii_hexdigit() || b == b'-')
}

/// A line of the table: (device, folder, type, options).
fn fields(line: &str) -> Option<(String, String, String, String)> {
    let l = line.trim();
    let mut w = l.split_ascii_whitespace();        // another space, for example U+00A0, is a part of a name
    if l.starts_with('#') {
        return None;
    }
    Some((w.next()?.to_string(), plain(w.next()?), w.next()?.to_string(), w.next().unwrap_or("defaults").to_string()))
}
fn ours(options: &str) -> bool {
    options.split(',').any(|o| o == MARK)
}

/// Where a drive can be. The folders of the system stay without one: a program there would not find its files.
fn good_place(p: &str) -> bool {
    const NO: [&str; 20] = ["/bin", "/boot", "/dev", "/efi", "/etc", "/lib", "/lib32", "/lib64", "/libx32", "/nix", "/proc", "/root", "/run", "/sbin", "/snap", "/sys", "/sysroot", "/tmp", "/usr", "/var"];
    p.starts_with('/')
        && p.len() > 1
        && p.len() < 1000
        && !p.ends_with('/')
        && !p.chars().any(char::is_control)
        && p[1..].split('/').all(|c| !c.is_empty() && c != "." && c != "..")
        && !NO.iter().any(|n| p == *n || p.strip_prefix(n).is_some_and(|r| r.starts_with('/')))
        && !["/home", "/mnt", "/media", "/opt", "/srv"].contains(&p)
}

/// The table without the line of this folder. All other bytes stay.
fn without(table: &str, uuid: &str, folder: &str) -> Option<String> {
    let hit = |l: &str| fields(l).is_some_and(|f| f.0 == format!("UUID={uuid}") && f.1 == folder && ours(&f.3));
    let left: String = table.split_inclusive('\n').filter(|l| !hit(l)).collect();
    (left != table).then_some(left)
}

fn mounted(sys: &dyn System, folder: &str) -> bool {
    let info = sys.read("/proc/self/mountinfo").unwrap_or_default();
    let there = info.lines().filter_map(|l| l.split(' ').nth(4)).any(|p| plain(p) == folder);
    there
}

pub(super) fn state(sys: &dyn System, row: &dyn Fn(Value)) {
    for f in sys.read("/etc/fstab").unwrap_or_default().lines().filter_map(fields).filter(|f| ours(&f.3)) {
        if let Some(id) = f.0.strip_prefix("UUID=").filter(|i| is_fs_id(i)) {
            row(json!({"event": "row", "kind": "folder", "uuid": id, "folder": f.1, "fs": f.2, "mounted": mounted(sys, &f.1), "here": sys.class(&format!("/dev/disk/by-uuid/{id}")).is_some()}));
        }
    }
}

/// The name of the device in the request: a partition or a full disk, a RAID or a volume.
fn device(host: &dyn Host, sys: &dyn System, args: &Map<String, Value>) -> Result<String, Fail> {
    match (args.get("disk"), args.get("array"), args.get("volume")) {
        (Some(d), None, None) => {
            let k = locate(host, &want_of(Some(d), host.images())?, true)?;
            let disk = sys.class(&k.path).ok_or_else(|| gone("The disk"))?;
            let Some(p) = args.get("part").filter(|p| !p.is_null()) else { return Ok(disk) };
            let p = object(Some(p), "part", &["number", "start", "length"])?;
            let want = ["partition", "start", "size"].iter().zip(["number", "start", "length"]).map(|(_, k)| super::bytes_of(p, k)).collect::<Result<Vec<_>, _>>()?;
            sys.list(&format!("/sys/block/{disk}"))
                .into_iter()
                .find(|n| {
                    let at = |k: &str| sys.read(&format!("/sys/block/{disk}/{n}/{k}")).and_then(|t| t.trim().parse::<u64>().ok());
                    at("partition") == Some(want[0]) && at("start").map(|s| s * 512) == Some(want[1]) && at("size").map(|s| s * 512) == Some(want[2])
                })
                .ok_or_else(|| Fail::new("identity", "The partition isn't at its place anymore."))
        }
        (None, Some(_), None) => md::device(sys, args),
        (None, None, Some(_)) => lvm::device(sys, args),
        _ => Err(Fail::protocol("The request needs one drive.")),
    }
}

pub(super) fn plan(host: &dyn Host, sys: &dyn System, op: &str, args: &Map<String, Value>, plan: &mut Plan) -> Result<(), Fail> {
    let folder = text(args, "folder")?;
    let Some(old) = sys.read("/etc/fstab") else {
        plan.fail("table", "The file /etc/fstab can't be read.");
        return Ok(());
    };
    plan.facts.insert("folder".into(), json!(folder));
    if op == "folder_remove" {
        let id = super::id_of(args, "uuid", is_fs_id)?;
        let Some(new) = without(&old, &id, &folder) else { return Err(gone("The entry of this folder")) };
        if sys.of_the_system(&folder) {
            plan.fail("system", "The running system uses this folder.");
        }
        if mounted(sys, &folder) {
            plan.steps.push(Step::Unmount(folder));
        }
        plan.steps.push(Step::FolderRemove { old, new });
        return Ok(());
    }

    if !good_place(&folder) {
        plan.fail("place", "A drive can't be in this folder. Use a new folder, for example below /mnt or in your home folder.");
        return Ok(());
    }
    if old.lines().filter_map(fields).any(|f| f.1 == folder) || mounted(sys, &folder) {
        plan.fail("taken", "Another drive is in this folder.");
        return Ok(());
    }
    let (user, group) = match sys.empty_folder(&folder) {
        Ok(o) => o,
        Err(e) => {
            plan.fail("folder", e.text);
            return Ok(());
        }
    };
    let name = device(host, sys, args)?;
    let points = sys.points(&name)?;
    if points.iter().any(|p| sys.of_the_system(p)) {
        plan.fail("system", "The running system uses this drive.");
        return Ok(());
    }
    let mut c = content(sys, &format!("/dev/{name}"))?;
    if c.kind == "ntfs" {
        c.kind = "ntfs3".into();        // the driver of the kernel
    }
    plan.facts.insert("device".into(), json!(name));
    plan.facts.insert("content".into(), json!(c.kind));
    let Some((kind, owner, pass)) = KINDS.iter().find(|k| k.0 == c.kind) else {
        plan.fail("content", "This drive has no file system that Conqueror can put in a folder.");
        return Ok(());
    };
    let link = format!("/dev/disk/by-uuid/{}", c.uuid);
    if is_fs_id(&c.uuid) && sys.class(&link).is_none() && sys.have("udevadm") {
        // the drive is new, so the link of its ID can be late: udev looks at the drive again
        let _ = sys.run("udevadm", &["trigger", "--settle", &format!("/dev/{name}")]);
    }
    // a copy of a disk has the same ID, and then nobody knows which one comes into the folder
    if !is_fs_id(&c.uuid) || sys.class(&link).as_deref() != Some(name.as_str()) {
        plan.fail("id", "The ID of this drive isn't clear. A copy of it can be connected.");
        return Ok(());
    }
    let mut options = format!("defaults,nofail,x-systemd.device-timeout=10s,{MARK}");
    if *owner {
        // these file systems have no owners. The owner of the folder gets the files
        options.push_str(&format!(",uid={user},gid={group}"));
    }
    let mut new = old.clone();
    if !new.is_empty() && !new.ends_with('\n') {
        new.push('\n');
    }
    new.push_str(&format!("UUID={} {} {kind} {options} 0 {pass}\n", c.uuid, escape(&folder)));
    plan.steps.push(Step::FolderAdd { folder, old, new });
    Ok(())
}

fn reload(sys: &dyn System) {
    if sys.have("systemctl") {
        let _ = sys.run("systemctl", &["daemon-reload"]);
    }
}

/// The new line, then the mount by this line. When the mount fails, the old table comes back, so the next start is as before.
pub(super) fn add(sys: &dyn System, folder: &str, old: &str, new: &str, done: &mut Map<String, Value>) -> Result<(), Fail> {
    sys.empty_folder(folder)?;
    let saved = sys.replace_fstab(old, new)?;
    reload(sys);
    if let Err(e) = super::call(sys, "mount", &[folder], &[0]) {
        let back = sys.replace_fstab(new, old);
        reload(sys);
        return Err(match back {
            Ok(_) => Fail::new("mount", format!("{} /etc/fstab is as before.", e.text)),
            Err(b) => Fail::new("table", format!("{} The new line is still in /etc/fstab: {}. The old file is {saved}.", e.text, b.text)),
        });
    }
    done.insert("saved".into(), json!(saved));
    Ok(())
}
pub(super) fn remove(sys: &dyn System, old: &str, new: &str, done: &mut Map<String, Value>) -> Result<(), Fail> {
    done.insert("saved".into(), json!(sys.replace_fstab(old, new)?));
    reload(sys);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn places() {
        for good in ["/mnt/data", "/home/me/My disk", "/data", "/media/me/x", "/srv/films", "/various"] {
            assert!(good_place(good), "{good}");
        }
        for bad in ["", "/", "data", "/etc", "/etc/x", "/usr/local/x", "/home", "/mnt", "/mnt/", "/mnt//x", "/mnt/../etc", "/mnt/./x", "/var/lib/x", "/mnt/a\nb", "/boot/efi", "/tmp/x"] {
            assert!(!good_place(bad), "{bad}");
        }
    }

    #[test]
    fn only_our_line_goes_away() {
        let ours = "UUID=1234-ABCD /mnt/my\\040disk vfat defaults,nofail,x-conqueror.folder,uid=1000,gid=1000 0 0\n";
        let table = format!("# a comment\n\nUUID=1234-ABCD /mnt/other vfat defaults 0 0\nUUID=1234-ABCD /mnt/my\\040disk vfat defaults 0 0\n{ours}/dev/sda1 / ext4 rw 0 1");
        let left = without(&table, "1234-ABCD", "/mnt/my disk").unwrap();
        assert_eq!(left, table.replace(ours, ""));
        assert!(without(&left, "1234-ABCD", "/mnt/my disk").is_none(), "a line without the mark stays");
        assert!(without(&table, "1234-ABCE", "/mnt/my disk").is_none());
        let odd = "UUID=1234-ABCD /mnt/a\u{a0}b vfat defaults,x-conqueror.folder 0 0\n";
        assert_eq!(without(odd, "1234-ABCD", "/mnt/a\u{a0}b").as_deref(), Some(""));
        assert_eq!(plain(&escape("/mnt/a b\\040c")), "/mnt/a b\\040c");
    }
}
