//! `wipe_free`: overwrites the free space of a mounted volume. It fills the space with files in one folder of its own, and removes them.
//!
//! A record in the jobs folder names that folder before it exists. After a crash the next start of the program removes the folder.
use std::fs::{self, File};
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::Ordering;
use std::time::{Duration, Instant};

use serde_json::{json, Value};

use super::meter::{Abort, Meter};
use super::store::write_whole;
use super::util::*;
use super::{Copier, Ticket};
use crate::dev::Aligned;
use crate::job::{Fail, Job};
use crate::sys::copy::{self as sys, Kind, Volume};

const MIB: u64 = 1 << 20;
const BLOCK: u64 = 4 * MIB;
/// One file. FAT32 takes less than 4 GiB.
const FILE: u64 = 1 << 30;
/// This much stays free until the end, so other programs can work.
const LAST: u64 = 100 * MIB;
/// The volume of the running system always keeps this much.
const SYSTEM: u64 = 1 << 30;
/// Room for the names of the small files. The file with this size goes away before them.
const SPARE: u64 = 8 * MIB;
/// A file of this size is inside of the MFT of NTFS.
const SMALL: usize = 640;
const MOST_SMALL: u64 = 200_000;
const NOTE: &str = "conqueror-wipe.txt";

/// The bytes that go over the old ones.
pub enum Fill {
    Zeros,
    Random(Box<blake3::OutputReader>),
}
impl Fill {
    /// `method`: "zeros" or "random".
    pub fn new(method: &str) -> Result<Fill, Fail> {
        match method {
            "zeros" => Ok(Fill::Zeros),
            "random" => {
                let mut key = [0; 32];
                crate::image::random(&mut key)?;
                Ok(Fill::Random(Box::new(blake3::Hasher::new_keyed(&key).finalize_xof())))
            }
            _ => Err(Fail::protocol("The method is not zeros or random.")),
        }
    }
    pub fn next(&mut self, buf: &mut [u8]) {
        match self {
            Fill::Zeros => buf.fill(0),
            Fill::Random(r) => r.fill(buf),
        }
    }
}

/// Waits in a pause. An error after a stop.
pub fn go(meter: &mut Meter) -> Result<(), Fail> {
    match meter.check() {
        Ok(()) => return Ok(()),
        Err(Abort::Stop) => return Err(Fail::stopped()),
        Err(Abort::Pause) => {}
    }
    let phase = std::mem::replace(&mut meter.phase, "paused");
    meter.say(true);
    while meter.job.control.paused.load(Ordering::Relaxed) && !meter.job.stop.load(Ordering::Relaxed) {
        std::thread::sleep(Duration::from_millis(20));
    }
    meter.phase = phase;
    meter.check().map_err(|_| Fail::stopped())
}

fn full(e: &io::Error) -> bool {
    code_of(e) == "full"
}

/// The volume while it fills.
struct Room<'a> {
    folder: PathBuf,
    volume: &'a Volume,
    /// A test: the size of the free space.
    fake: Option<u64>,
    /// Bytes in the files that are there.
    used: u64,
    /// All bytes that were written.
    written: u64,
    limit: u64,
    files: u64,
    small: u64,
}
impl Room<'_> {
    fn free(&self) -> Result<u64, Fail> {
        match self.fake {
            Some(n) => Ok(n.saturating_sub(self.used)),
            None => Ok(sys::volume(&self.folder).map_err(|e| fail_of(&e, "read"))?.free),
        }
    }
    fn file(&mut self, name: &str) -> io::Result<File> {
        let f = sys::open_part(&self.folder.join(name), true)?;
        self.files += 1;
        Ok(f)
    }
    /// The number of bytes that went to the file. Less than all: the volume is full.
    fn write(&mut self, f: &mut File, mut buf: &[u8]) -> io::Result<u64> {
        let mut done = 0;
        if let Some(n) = self.fake {
            buf = &buf[..buf.len().min(n.saturating_sub(self.used) as usize)];
            if buf.is_empty() {
                return Ok(0);
            }
        }
        while !buf.is_empty() {
            match f.write(buf) {
                Ok(0) => break,
                Ok(n) => {
                    done += n as u64;
                    self.used += n as u64;
                    self.written += n as u64;
                    buf = &buf[n..];
                }
                Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
                Err(e) if full(&e) => break,
                Err(e) => return Err(e),
            }
        }
        Ok(done)
    }
    fn save(&self, f: &File) -> Result<(), Fail> {
        match f.sync_all() {
            Err(e) if !full(&e) => Err(fail_of(&e, "write")),
            _ => Ok(()),
        }
    }

    /// Large files until only `floor` bytes are free.
    fn large(&mut self, fill: &mut Fill, floor: u64, meter: &mut Meter) -> Result<(), Fail> {
        let mut buf = Aligned::new(BLOCK as usize);
        let most = FILE.min(self.volume.most);
        loop {
            let before = self.free()?;
            if before <= floor || self.written >= self.limit {
                return Ok(());
            }
            let mut f = self.file(&format!("fill-{:08}.tmp", self.files)).map_err(|e| fail_of(&e, "write"))?;
            let (mut size, mut end) = (0, false);
            while size < most && !end {
                go(meter)?;
                let n = BLOCK.min(self.free()?.saturating_sub(floor)).min(self.limit - self.written).min(most - size);
                if n == 0 {
                    end = true;
                    break;
                }
                fill.next(&mut buf[..n as usize]);
                let done = self.write(&mut f, &buf[..n as usize]).map_err(|e| fail_of(&e, "write"))?;
                size += done;
                end = done < n;
                meter.files = self.files;
                meter.done = self.written;
                meter.say(false);
            }
            self.save(&f)?;
            drop(f);
            // a file system with compression can store zeros in no space at all
            if size >= 64 * MIB && before.saturating_sub(self.free()?) < size / 2 {
                if let Fill::Random(_) = fill {
                    return Err(Fail::new("in_place", "The free space of this volume doesn't become smaller, so Conqueror can't overwrite it."));
                }
                *fill = Fill::new("random")?;
            }
            if end {
                return Ok(());
            }
        }
    }

    /// The last bytes: smaller and smaller pieces until the volume takes no more, then files inside of the MFT.
    fn last(&mut self, fill: &mut Fill, meter: &mut Meter) -> Result<(), Fail> {
        let mut buf = Aligned::new(MIB as usize);
        let say = |e: &io::Error| fail_of(e, "write");
        let spare = (self.volume.fs == "NTFS").then(|| self.file("spare.tmp"));
        if let Some(Ok(mut f)) = spare {
            for _ in 0..SPARE / MIB {
                fill.next(&mut buf);
                self.write(&mut f, &buf).map_err(|e| say(&e))?;
            }
            self.save(&f)?;
        }
        let mut f = match self.file("fill-last.tmp") {
            Err(e) if full(&e) => return Ok(()),
            r => r.map_err(|e| say(&e))?,
        };
        let mut size = MIB;
        while size >= 512 && self.written < self.limit {
            go(meter)?;
            fill.next(&mut buf[..size as usize]);
            if self.write(&mut f, &buf[..size as usize]).map_err(|e| say(&e))? < size {
                size /= 2;
            }
            meter.done = self.written;
            meter.say(false);
        }
        self.save(&f)?;
        drop(f);
        let spare = self.folder.join("spare.tmp");
        let Ok(i) = sys::stat(&spare) else { return Ok(()) };
        fs::remove_file(&spare).map_err(|e| say(&e))?;
        self.used -= i.size.min(self.used);
        meter.phase = "small";
        while self.small < MOST_SMALL && self.written < self.limit {
            go(meter)?;
            fill.next(&mut buf[..SMALL]);
            let mut f = match self.file(&format!("small-{:08}.tmp", self.small)) {
                Err(e) if full(&e) => break,
                r => r.map_err(|e| say(&e))?,
            };
            if self.write(&mut f, &buf[..SMALL]).map_err(|e| say(&e))? < SMALL as u64 {
                break;
            }
            self.small += 1;
            meter.files = self.files;
            meter.say(false);
        }
        Ok(())
    }
}

/// Removes the files that this program made in the folder, and the folder. A file with another name stays, and so does the folder then.
fn empty(folder: &Path) -> io::Result<()> {
    let ours = |n: &str| n == "spare.tmp" || n.strip_suffix(".tmp").is_some_and(|s| s.strip_prefix("fill-").or_else(|| s.strip_prefix("small-")).is_some_and(|s| s == "last" || s.len() == 8 && s.bytes().all(|b| b.is_ascii_digit())));
    let mut last = None;
    for n in 0..5 {
        if n > 0 {
            // a virus scanner can still read a file
            std::thread::sleep(Duration::from_millis(200));
        }
        last = None;
        for e in fs::read_dir(folder)?.flatten() {
            if ours(&e.file_name().to_string_lossy()) && sys::stat(&e.path()).is_ok_and(|i| i.kind == Kind::File) {
                last = fs::remove_file(e.path()).err().or(last);
            }
        }
        if last.is_none() {
            break;
        }
    }
    if let Some(e) = last {
        return Err(e);
    }
    match fs::remove_file(folder.join(NOTE)) {
        Err(e) if e.kind() != io::ErrorKind::NotFound => return Err(e),
        _ => {}
    }
    fs::remove_dir(folder)?;
    sys::sync_folder(folder.parent().unwrap_or(folder));
    Ok(())
}

/// Removes the folders that a crash left. A record stays while its volume is away.
pub fn clean_up(dir: &Path) {
    for e in fs::read_dir(dir).into_iter().flatten().flatten() {
        let name = e.file_name().to_string_lossy().into_owned();
        let Some(id) = name.strip_prefix("wipe-").and_then(|n| n.strip_suffix(".json")) else { continue };
        let record: Value = fs::read(e.path()).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default();
        let folder = record["folder"].as_str().and_then(sys::long).filter(|f| f.file_name().is_some_and(|n| n.to_string_lossy() == folder_name(id)));
        let Some(folder) = folder else {
            // a record that a crash cut: its folder was not there yet
            let _ = fs::remove_file(e.path());
            continue;
        };
        let away = folder.parent().and_then(|p| sys::volume(p).ok()).is_none_or(|v| Some(v.serial) != record["serial"].as_u64());
        if away {
            continue;
        }
        let gone = match sys::stat(&folder) {
            Err(e) => e.kind() == io::ErrorKind::NotFound,
            Ok(i) => i.kind == Kind::Folder && empty(&folder).is_ok(),
        };
        if gone {
            let _ = fs::remove_file(e.path());
        }
    }
}

fn folder_name(id: &str) -> String {
    format!("Conqueror wipe of free space {id}")
}

/// The volume of the running system, or of the jobs of this program.
fn of_the_system(copier: &Copier, real: &Path, v: &Volume) -> bool {
    // the subvolumes of btrfs have different numbers, and one free space
    let store = sys::store(real);
    let mount = |p: &Path| fs::canonicalize(p).is_ok_and(|p| sys::stat(&p).is_ok_and(|i| i.id.0 == v.mount) || store.is_some() && sys::store(&p) == store);
    sys::system_roots().iter().any(|p| mount(p)) || mount(&copier.dir)
}

pub fn run(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["root", "method", "limit"])?;
    let started = Instant::now();
    let root = sys::long(job.text("root")?).ok_or_else(|| Fail::protocol("The path is not valid."))?;
    let method = job.args.get("method").map_or(Ok("zeros"), |_| job.text("method"))?;
    let limit = job.num("limit", u64::MAX)?;
    let mut fill = Fill::new(method)?;
    let real = fs::canonicalize(&root).map_err(|e| fail_of(&e, "read"))?;
    if !sys::stat(&real).is_ok_and(|i| i.kind == Kind::Folder) {
        return Err(Fail::protocol("The path is not a folder."));
    }
    let mut volume = sys::volume(&real).map_err(|e| fail_of(&e, "read"))?;
    if let Some(f) = &copier.hooks.volume {
        f(&real, &mut volume);
    }
    if sys::remote(&real, &volume) {
        return Err(Fail::new("remote", "This is not a drive of this PC."));
    }
    let system = copier.hooks.room.map_or_else(|| of_the_system(copier, &real, &volume), |r| r.1);
    let mut raw = [0; 4];
    crate::image::random(&mut raw)?;
    let id = crate::image::hex(&raw);
    let ticket = Ticket::new(copier, &format!("wipe-{id}"))?;
    let mut meter = Meter::new(job, 0);
    meter.phase = "waiting";
    let mut out = json!({"root": sys::show(&root), "method": method, "system": system});
    if !ticket.wait(vec![volume.disk.clone()], job, &mut meter) {
        return Err(Fail::stopped());
    }
    meter.phase = "fill";
    let folder = real.join(folder_name(&id));
    let mut room = Room { folder: folder.clone(), volume: &volume, fake: copier.hooks.room.map(|r| r.0), used: 0, written: 0, limit, files: 0, small: 0 };
    // `free` of the system needs a folder that exists
    let first = room.fake.unwrap_or(volume.free);
    let floor = if system { SYSTEM } else { 0 };
    if first <= floor {
        return Err(Fail::new("full", "The drive of the running system has less than 1 GB of free space, so Conqueror doesn't fill it."));
    }
    let record = copier.dir.join(format!("wipe-{id}.json"));
    let say = |e: io::Error| fail_of(&e, "write");
    write_whole(&record, json!({"v": 1, "folder": folder.to_string_lossy(), "serial": volume.serial}).to_string().as_bytes()).map_err(say)?;
    meter.total = (first - floor).min(limit);
    let mut work = || -> Result<(), Fail> {
        fs::create_dir(&folder).map_err(say)?;
        fs::write(folder.join(NOTE), "Conqueror fills the free space of this drive with these files, so that nobody can read deleted files again.\r\nIt removes them at the end. If Conqueror doesn't run, you can delete this folder.\r\n").map_err(say)?;
        // without it the files of a compressed drive can take no space. The check of the space finds that too
        let _ = sys::no_compression(&folder);
        room.large(&mut fill, if system { SYSTEM } else { LAST }, &mut meter)?;
        if !system {
            meter.phase = "last";
            room.last(&mut fill, &mut meter)?;
        }
        Ok(())
    };
    let mut result = work();
    let left = room.free().unwrap_or(0);
    // a quota, or the reserve of ext4: old data stays in the space that this program can't fill
    let kept = match room.fake {
        Some(_) => copier.hooks.kept,
        None => sys::volume(&folder).map_or(0, |v| v.all_free.saturating_sub(v.free)),
    };
    if result.is_ok() && room.written < limit && kept > LAST {
        result = Err(Fail::new("kept", format!("The file system keeps {} MB of the free space for itself or for other users, and old data can still be there.", kept / 1_000_000)));
    }
    meter.phase = "remove";
    meter.say(true);
    let removed = match sys::stat(&folder) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
        _ => empty(&folder),
    };
    if removed.is_ok() {
        let _ = fs::remove_file(&record);
    }
    let word = match &result {
        Ok(()) => "complete",
        Err(e) if e.code == "stopped" => "stopped",
        Err(_) => "not_complete",
    };
    let more = json!({
        "result": word, "written": room.written, "files": room.files, "small": room.small, "free": first, "left": left, "limited": room.written >= limit,
        "removed": removed.is_ok(), "folder": removed.as_ref().err().map(|_| sys::show(&folder)), "seconds": started.elapsed().as_secs(),
        "failed": result.as_ref().err().filter(|e| e.code != "stopped").map(|e| json!({"code": e.code, "message": e.text})),
    });
    if let (Value::Object(o), Value::Object(m)) = (&mut out, more) {
        o.extend(m);
    }
    Ok(clip(out))
}
