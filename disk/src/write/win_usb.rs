//! `win_usb`: Windows on a USB disk, from the installation image of Windows.
//!
//! The disk gets a new table with an EFI partition (FAT32) and a partition for Windows, as the operation `layout` makes them. Windows then
//! formats the second one with NTFS, `dism` puts the chosen edition on it, and `bcdboot` makes the start files. Two settings make it a portable
//! Windows: it keeps the disks in the PC offline (SAN policy 4), and it has no recovery environment.
//!
//! Only a disk that the user can take out is permitted. Each step finds its partition by the number of the disk and its place, and the disk
//! stays open for all of the job, so Windows gives its number to no other disk.
use std::io::Read;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use serde_json::{json, Value};

use super::change;
use super::dev::Sys;
use super::pc_start::{full_path, hash, plan_value, Host, Mounted, Volume, WinHost};
use super::plan::Check;
use super::request::{number, object, Request};
use super::run::{Control, Progress};
use super::{event, plan};
use crate::dev::Dev;
use crate::job::{Fail, Out};
use crate::media::stream::Stream;
use crate::media::wim::{self, editions, Edition};
use crate::table;

const MIB: u64 = 1 << 20;
/// Microsoft asks for 32 GB.
const GOOD_SIZE: u64 = 30_000_000_000;
/// The most time that a program with a short work gets after a stop.
const LAST_WORK: Duration = Duration::from_secs(300);

/// A disc image as a drive for as long as the value lives.
pub trait Attached {
    /// The root folder.
    fn root(&self) -> PathBuf;
}

/// What this operation needs from Windows.
pub trait Installer {
    /// True for a disk that the user can take out: USB, a card, or removable media. None: not known.
    fn external(&self, disk: &str) -> Option<bool>;
    /// The full path of dism.exe.
    fn dism(&self) -> PathBuf;
    /// A quick format with NTFS of the volume at this place.
    fn format(&self, disk: &str, start: u64, label: &str) -> Result<(), Fail>;
    /// Opens an ISO file as a drive, for reading only.
    fn attach(&self, iso: &Path) -> Result<Box<dyn Attached>, Fail>;
    /// The root of the volume that has this drive letter now. None: no volume has it.
    fn root_of(&self, letter: &str) -> Option<String>;
    /// Puts all that Windows still keeps in memory for this volume on the disk.
    fn flush(&self, volume: &Volume) -> Result<(), Fail>;
    /// The most time that Windows gets to show a new partition.
    fn patience(&self) -> Duration {
        Duration::from_secs(30)
    }
}

#[derive(Debug, Clone)]
pub struct Wanted {
    file: String,
    index: u32,
    /// The request `layout` for the disk.
    layout: Request,
}

pub(super) fn parse(v: &Value) -> Result<Wanted, Fail> {
    let o = object(v, "the request", &["v", "do", "op", "targets", "plan", "file", "index"])?;
    let file = full_path(o.get("file").unwrap_or(&Value::Null), "file")?;
    let index = u32::try_from(number(o.get("index").unwrap_or(&Value::Null), "index")?).ok().filter(|i| (1..=64).contains(i)).ok_or_else(|| Fail::protocol("`index` is not a number from 1 to 64."))?;
    let sector = v["targets"][0]["expect"]["sector"].as_u64().unwrap_or(512);
    let efi = if sector > 512 { 300 } else { 100 } * MIB;
    let layout = json!({"v": 1, "do": "plan", "op": "layout", "targets": v["targets"], "style": "gpt",
        "parts": [{"size": efi, "type": "efi", "fs": "fat32", "label": "SYSTEM"}, {"type": "data", "name": "Windows"}]});
    let layout = change::parse(&layout)?.filter(|l| l.targets.len() == 1).ok_or_else(|| Fail::protocol("`win_usb` takes one target."))?;
    Ok(Wanted { file, index, layout })
}

/// The image of Windows in the file: its path in the disc (empty: the file itself), its size and its editions.
fn image_of(file: &Path) -> Result<Option<(String, u64, Vec<Edition>)>, Fail> {
    let stream = Stream::open(file)?;
    let Some(dev) = stream.dev() else { return Ok(None) };
    if let Ok(w) = wim::open(&*dev) {
        return Ok((w.parts == 1).then(|| (String::new(), dev.size(), editions(&w.xml))));
    }
    let info = crate::media::info(&stream, &mut || Ok(()))?;
    let Some(disc) = info.disc.filter(|_| info.kind == "windows") else { return Ok(None) };
    let Some(e) = crate::media::windows_image(&disc) else { return Ok(None) };
    let w = wim::open(&wim::View { dev, file: e.clone() })?;
    Ok((w.parts == 1).then(|| (e.path.clone(), e.size, editions(&w.xml))))
}

struct Ready<'a> {
    win: &'a dyn WinHost,
    tools: &'a dyn Installer,
    checks: Vec<Check>,
    layout: Value,
    inside: String,
    image_size: u64,
    edition: Option<Edition>,
    hash: String,
}

/// The reads and the checks. The plan and the apply call this.
fn prepare<'a>(sys: &dyn Sys, host: &'a dyn Host, w: &Wanted) -> Result<Ready<'a>, Fail> {
    let win = host.windows();
    let tools = win.and_then(WinHost::installer);
    let (Some(win), Some(tools)) = (win, tools) else { return Err(Fail::unsupported("Only Windows puts Windows on a disk.")) };
    let (disk, change) = (&w.layout.targets[0], w.layout.change.as_ref().ok_or_else(|| Fail::new("engine", "The plan has no layout."))?);
    let (layout, _) = change::plan_json(sys, &w.layout, change)?;
    let mut checks = Vec::new();
    let mut say = |id: &'static str, status: &'static str, detail: String, fix: &str| checks.push(Check { id, status, detail, fix: fix.into() });
    match tools.external(&disk.path) {
        Some(true) => {}
        Some(false) => say("internal", "fail", "This disk is in the PC. A portable Windows goes only to a disk that you can take out.".into(), "Choose a USB disk."),
        None => say("internal", "fail", "Windows doesn't tell how this disk is connected.".into(), "Choose a USB disk."),
    }
    if sys.holds(&w.file, &disk.path).iter().any(|r| r.1 > 0) {
        say("image_here", "fail", "The file is on this disk.".into(), "Copy the file to another disk first.");
    }
    let meta = std::fs::metadata(&w.file)?;
    let image = image_of(Path::new(&w.file))?;
    let edition = image.as_ref().and_then(|i| i.2.iter().find(|e| e.index == w.index)).cloned();
    match (&image, &edition) {
        (None, _) => say("not_windows", "fail", "This file has no Windows that Conqueror can put on a disk.".into(), "Choose the ISO file of Windows from Microsoft."),
        (Some(_), None) => say("edition", "fail", "The file doesn't have this edition.".into(), "Choose the edition again."),
        (Some(_), Some(e)) => {
            if e.machine != win.machine() {
                say("arch", "fail", "This Windows is for another kind of processor than this PC.".into(), "Make the disk on a PC with that processor.");
            }
            // the size is a text in the file, so it can be any number
            let need = e.size.saturating_add(e.size / 10).saturating_add(layout["parts"][0]["length"].as_u64().unwrap_or(0) + 16 * MIB);
            if e.size == 0 {
                say("edition", "fail", "The file doesn't tell how much space this edition needs.".into(), "Choose the ISO file of Windows from Microsoft.");
            } else if disk.expect.size < need {
                say("size", "fail", format!("The disk is too small. {} needs {} GB.", e.name, need.div_ceil(1 << 30)), "Choose a larger disk.");
            } else if disk.expect.size < GOOD_SIZE {
                say("small", "warn", "Windows needs a disk of 32 GB or more for its updates.".into(), "");
            }
        }
    }
    say("portable", "ok", "This Windows keeps the disks in the PC offline.".into(), "");
    let facts = image.as_ref().map(|i| json!([i.0, i.1, edition.as_ref().map(|e| (&e.name, e.size))]));
    let changed = meta.modified().ok().and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok()).map(|d| d.as_nanos().to_string());
    let hash = hash(&json!(["win_usb", w.file, w.index, layout["plan"], meta.len(), changed, facts, win.machine()]));
    let (inside, image_size, _) = image.unwrap_or_default();
    Ok(Ready { win, tools, checks, layout, inside, image_size, edition, hash })
}

/// The event `plan`: the one of the layout, with the steps and checks of this operation.
pub(super) fn plan_json(sys: &dyn Sys, host: &dyn Host, w: &Wanted) -> Result<Value, Fail> {
    let r = prepare(sys, host, w)?;
    let mut steps = r.layout["steps"].as_array().cloned().unwrap_or_default();
    let at = [r.layout["parts"][0].clone(), r.layout["parts"][1].clone()];
    let size = r.edition.as_ref().map_or(0, |e| e.size);
    for (kind, part, length) in [("format", 2, at[1]["length"].as_u64().unwrap_or(0)), ("files", 2, size), ("start_files", 1, 0), ("settings", 2, 0)] {
        steps.push(json!({"n": steps.len() + 1, "kind": kind, "partition": part, "to": at[part - 1]["start"], "length": length}));
    }
    let mut checks = r.layout["checks"].as_array().cloned().unwrap_or_default();
    checks.extend(r.checks.iter().map(|c| json!({"target": 0, "id": c.id, "status": c.status, "detail": c.detail, "fix": c.fix})));
    let can = checks.iter().all(|c| c["status"] != "fail");
    Ok(plan_value("win_usb", r.hash, &Default::default(), steps, json!({
        "can_apply": can, "loses_data": true, "parts": r.layout["parts"], "min": r.layout["min"], "checks": checks, "edition": r.edition.map(|e| e.name),
    })))
}

/// The last percent value in a piece of the output of dism: "[====  12.3%   ]".
fn percent(text: &str) -> Option<f64> {
    let end = text.rfind('%')?;
    let start = text[..end].rfind(|c: char| !c.is_ascii_digit() && c != '.').map_or(0, |i| i + 1);
    text[start..end].parse().ok().filter(|p| (0.0..=100.0).contains(p))
}

/// How a program ends when the user stops the job.
#[derive(Clone, Copy, PartialEq)]
enum Halt {
    Now,
    /// The program works for a short time with parts of the registry that this Windows has open for it. A killed program leaves them open, so
    /// it ends its work first.
    AfterWork,
}

/// Runs a program of Windows with a list of arguments. `tick` gets the percent of the program in tenths.
fn run_tool(program: &Path, args: &[String], halt: Halt, control: &Control, tick: &mut dyn FnMut(u32)) -> Result<(), Fail> {
    let name = program.file_stem().unwrap_or_default().to_string_lossy().into_owned();
    let mut c = Command::new(program);
    c.args(args).stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::null());
    #[cfg(windows)]
    std::os::windows::process::CommandExt::creation_flags(&mut c, 0x0800_0000); // CREATE_NO_WINDOW
    let mut child = c.spawn().map_err(|e| Fail::new("engine", format!("{name} didn't start: {e}")))?;
    let mut from = child.stdout.take().ok_or_else(|| Fail::new("engine", format!("{name} has no output.")))?;
    let at = Arc::new(AtomicU32::new(0));
    let to = at.clone();
    let reader = std::thread::spawn(move || {
        let mut last = String::new();
        let mut b = [0u8; 4096];
        while let Ok(n) = from.read(&mut b) {
            if n == 0 {
                break;
            }
            last.push_str(&String::from_utf8_lossy(&b[..n]));
            if let Some(p) = percent(&last) {
                to.store((p * 10.0) as u32, Ordering::Relaxed);
            }
            if last.len() > 4000 {
                last = last.chars().rev().take(1000).collect::<Vec<_>>().into_iter().rev().collect();
            }
        }
        last
    });
    let mut asked: Option<Instant> = None;
    let status = loop {
        if let Some(s) = child.try_wait()? {
            break s;
        }
        let go = match halt {
            Halt::Now => control.go(),
            // no wait for the end of a pause: the program works on
            Halt::AfterWork if !control.stop.load(Ordering::Relaxed) => Ok(()),
            Halt::AfterWork if asked.get_or_insert_with(Instant::now).elapsed() < LAST_WORK => Ok(()),
            Halt::AfterWork => Err(Fail::stopped()),
        };
        if let Err(e) = go {
            let _ = child.kill();
            let _ = child.wait();
            // the thread ends with the pipe, which a program that this one started can hold for some time
            return Err(e);
        }
        tick(at.load(Ordering::Relaxed));
        std::thread::sleep(Duration::from_millis(100));
    };
    let said = reader.join().unwrap_or_default();
    if status.success() {
        return Ok(());
    }
    let lines: Vec<&str> = said.lines().map(str::trim).filter(|l| !l.is_empty() && !l.contains('%') && !l.starts_with("Version") && !l.starts_with("Deployment Image")).collect();
    let said: String = lines.join(" ").chars().take(400).collect();
    Err(Fail::new("engine", format!("{name} ended with the code {}. {said}", status.code().map_or_else(|| "none".to_string(), |c| c.to_string()))))
}

/// The answer file for the policy of the disks: a portable Windows does not open the disks in the PC.
fn san_policy(arch: &str) -> String {
    format!("<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\"?>\r\n<unattend xmlns=\"urn:schemas-microsoft-com:unattend\">\r\n<settings pass=\"offlineServicing\">\r\n<component name=\"Microsoft-Windows-PartitionManager\" processorArchitecture=\"{arch}\" publicKeyToken=\"31bf3856ad364e35\" language=\"neutral\" versionScope=\"nonSxS\" xmlns:wcm=\"http://schemas.microsoft.com/WMIConfig/2002/State\" xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">\r\n<SanPolicy>4</SanPolicy>\r\n</component>\r\n</settings>\r\n</unattend>\r\n")
}
/// The answer file for the first start: no recovery environment.
fn no_recovery(arch: &str) -> String {
    format!("<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n<unattend xmlns=\"urn:schemas-microsoft-com:unattend\">\r\n<settings pass=\"oobeSystem\">\r\n<component name=\"Microsoft-Windows-WinRE-RecoveryAgent\" processorArchitecture=\"{arch}\" publicKeyToken=\"31bf3856ad364e35\" language=\"neutral\" versionScope=\"nonSxS\" xmlns:wcm=\"http://schemas.microsoft.com/WMIConfig/2002/State\" xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">\r\n<UninstallWindowsRE>true</UninstallWindowsRE>\r\n</component>\r\n</settings>\r\n</unattend>\r\n")
}

/// The volume at a place. Windows needs some time to find a new partition.
fn wait_for(win: &dyn WinHost, tools: &dyn Installer, disk: &str, start: u64, control: &Control, ready: &dyn Fn(&Volume) -> bool) -> Result<Volume, Fail> {
    let from = Instant::now();
    loop {
        if let Some(v) = win.volume(disk, start)?.filter(|v| !v.root.is_empty() && ready(v)) {
            return Ok(v);
        }
        if from.elapsed() > tools.patience() {
            return Err(Fail::new("io", "Windows doesn't show the new partition."));
        }
        control.go()?;
        std::thread::sleep(Duration::from_millis(250));
    }
}

/// A drive letter: its own one, or one for as long as the value lives.
struct Drive {
    letter: String,
    _mounted: Option<Box<dyn Mounted>>,
}
fn drive(win: &dyn WinHost, v: &Volume) -> Result<Drive, Fail> {
    let (letter, mounted) = match &v.letter {
        Some(l) => (l.clone(), None),
        None => {
            let m = win.mount(v)?;
            (m.letter().to_string(), Some(m))
        }
    };
    // the letter goes into the arguments of programs
    if letter.len() != 2 || !letter.as_bytes()[0].is_ascii_alphabetic() || !letter.ends_with(':') {
        return Err(Fail::new("engine", "Windows gave no drive letter."));
    }
    Ok(Drive { letter, _mounted: mounted })
}
/// The letter comes from an earlier read, and the user can give it to another volume at any time.
fn still(tools: &dyn Installer, d: &Drive, v: &Volume) -> Result<(), Fail> {
    match tools.root_of(&d.letter) {
        Some(r) if r.eq_ignore_ascii_case(&v.root) => Ok(()),
        _ => Err(Fail::new("identity", format!("Another drive has the letter {} now. Conqueror stopped.", d.letter))),
    }
}

pub(super) fn apply(sys: &dyn Sys, host: &dyn Host, request: &Request, w: &Wanted, control: &Control, out: &Out) -> Result<Value, Fail> {
    let started = Instant::now();
    let r = prepare(sys, host, w)?;
    if r.hash != request.plan {
        return Err(Fail::new("changed", "The disks or the choices changed since the plan. Make a new plan."));
    }
    if let Some(c) = r.checks.iter().find(|c| c.status == "fail") {
        return Err(Fail::check(c.id, c.detail.clone()));
    }
    if let Some(c) = r.layout["checks"].as_array().and_then(|l| l.iter().find(|c| c["status"] == "fail")) {
        return Err(Fail::check(c["id"].as_str().unwrap_or_default(), c["detail"].as_str().unwrap_or_default()));
    }
    let edition = r.edition.clone().ok_or_else(|| Fail::new("engine", "The plan has no edition."))?;
    control.go()?;
    // the image opens before the first write: a file that does not open must not cost a disk its files
    let attached = if r.inside.is_empty() { None } else { Some(r.tools.attach(Path::new(&w.file))?) };
    let image = match &attached {
        None => PathBuf::from(&w.file),
        Some(a) => r.inside.split('/').filter(|p| !p.is_empty()).fold(a.root(), |p, n| p.join(n)),
    };
    if std::fs::metadata(&image).map_or(0, |m| m.len()) != r.image_size {
        return Err(Fail::new("changed", "Windows shows another file in the image than the plan has. Nothing changed."));
    }

    // the table and the EFI partition
    let mut layout = w.layout.clone();
    layout.apply = true;
    layout.plan = r.layout["plan"].as_str().unwrap_or_default().to_string();
    let change = layout.change.clone().ok_or_else(|| Fail::new("engine", "The plan has no layout."))?;
    let made = change::apply(sys, &layout, &change, control, out)?;
    if made["checked"] != true || made["targets"][0]["reread"] != true {
        return Err(Fail::new("io", "Windows doesn't read the new partition table. Remove the disk, connect it, then start again."));
    }

    // from here the disk stays open, so its number stays with it
    let part = |i: usize, k: &str| made["targets"][0]["parts"][i][k].as_u64().unwrap_or(0);
    let (efi, start) = (part(0, "start"), part(1, "start"));
    let disk = &layout.targets[0];
    let (_open, id) = same_disk(sys, &layout, &[(efi, part(0, "length")), (start, part(1, "length"))], None)?;
    let own = |sys: &dyn Sys| same_disk(sys, &layout, &[(efi, part(0, "length")), (start, part(1, "length"))], Some(id)).map(|_| ());

    wait_for(r.win, r.tools, &disk.path, start, control, &|_| true)?;
    own(sys)?;
    event(out, "step", json!({"kind": "format", "target": 0}));
    r.tools.format(&disk.path, start, "Windows")?;
    let main = wait_for(r.win, r.tools, &disk.path, start, control, &|v| v.fs.eq_ignore_ascii_case("NTFS"))?;
    let find_system = || wait_for(r.win, r.tools, &disk.path, efi, control, &|v| v.fs.eq_ignore_ascii_case("FAT32"));
    find_system()?;
    if main.free < edition.size {
        return Err(Fail::new("size", "The new partition doesn't have enough space for this Windows."));
    }
    own(sys)?;
    let not_ready = |e: Fail| if e.code == "stopped" { e } else { Fail::new(e.code, format!("{} Windows isn't complete on the disk.", e.text.trim_end())) };

    let target = drive(r.win, &main)?;
    let root = format!("{}\\", target.letter);
    let mut files = Progress::new(out, "copy", 1000, Some(0));
    let args = [
        "/English".to_string(),
        "/Apply-Image".into(),
        format!("/ImageFile:{}", image.display()),
        format!("/Index:{}", edition.index),
        format!("/ApplyDir:{root}"),
        "/Verify".into(),
    ];
    still(r.tools, &target, &main)?;
    run_tool(&r.tools.dism(), &args, Halt::Now, control, &mut |p| files.at(u64::from(p.min(999)))).map_err(not_ready)?;
    files.at(1000);
    drop(attached);
    let folder = Path::new(&main.root).join("Windows");
    if !folder.join("System32").is_dir() {
        return Err(not_ready(Fail::new("engine", "The image has no Windows folder.")));
    }

    event(out, "step", json!({"kind": "settings", "target": 0}));
    let arch = if edition.machine == 0xAA64 { "arm64" } else { "amd64" };
    let policy = Path::new(&main.root).join("san_policy.xml");
    let written = |r: std::io::Result<()>| r.map_err(|e| not_ready(e.into()));
    written(std::fs::write(&policy, san_policy(arch)))?;
    let args = ["/English".to_string(), format!("/Image:{root}"), format!("/Apply-Unattend:{root}san_policy.xml")];
    // the work of the last step was long
    own(sys)?;
    still(r.tools, &target, &main)?;
    run_tool(&r.tools.dism(), &args, Halt::AfterWork, control, &mut |_| {}).map_err(not_ready)?;
    let _ = std::fs::remove_file(&policy);
    let answers = folder.join("System32").join("Sysprep");
    written(std::fs::create_dir_all(&answers))?;
    written(std::fs::write(answers.join("unattend.xml"), no_recovery(arch)))?;
    control.go()?;

    event(out, "step", json!({"kind": "start_files", "target": 0}));
    own(sys)?;
    let system = find_system()?;
    let boot = drive(r.win, &system)?;
    still(r.tools, &boot, &system)?;
    still(r.tools, &target, &main)?;
    // the start entries of this PC stay as they are
    let args = [format!("{root}Windows"), "/s".to_string(), boot.letter.clone(), "/f".into(), "UEFI".into(), "/nofirmwaresync".into()];
    run_tool(&r.win.bcdboot(), &args, Halt::AfterWork, control, &mut |_| {}).map_err(not_ready)?;
    let first = if edition.machine == 0xAA64 { "bootaa64.efi" } else { "bootx64.efi" };
    if !Path::new(&system.root).join("EFI").join("Boot").join(first).is_file() {
        return Err(not_ready(Fail::new("engine", "bcdboot made no start file.")));
    }
    // the user can take the disk out when the job is done
    for v in [&system, &main] {
        r.tools.flush(v).map_err(not_ready)?;
    }
    Ok(json!({"seconds": started.elapsed().as_secs(), "written": edition.size, "checked": true, "bad": [], "edition": edition.name, "targets": made["targets"]}))
}

/// Opens the disk for reading and compares it with the request, and with the table that this job made. Gives the ID of the disk.
fn same_disk(sys: &dyn Sys, layout: &Request, parts: &[(u64, u64)], id: Option<[u8; 16]>) -> Result<(Arc<dyn Dev>, [u8; 16]), Fail> {
    let differs = || Fail::new("identity", "Another disk is at this place now. Conqueror stopped.");
    let d = &layout.targets[0];
    let dev = sys.open(&d.path, d.expect.sector)?;
    let facts = sys.facts(&d.path)?;
    plan::known(&facts, &d.expect).map_err(|_| differs())?;
    if facts.twin || facts.system {
        return Err(differs());
    }
    let t = table::read(&*dev);
    let have: Vec<(u64, u64)> = t.partitions(&*dev).iter().map(|p| (p.start, p.length)).collect();
    let own = t.gpt().filter(|g| g.ok()).map(|g| g.header.disk_guid).ok_or_else(differs)?;
    if have != parts || id.is_some_and(|i| i != own) {
        return Err(differs());
    }
    Ok((dev, own))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_percent_of_dism() {
        assert_eq!(percent("\r\n[                           3.0%                           ] "), Some(3.0));
        assert_eq!(percent("[===  12.5% ]\r[======100.0%======]\r\n"), Some(100.0));
        assert_eq!(percent("The operation completed"), None);
        assert_eq!(percent("%"), None);
        assert_eq!(percent("999%"), None);
    }
}
