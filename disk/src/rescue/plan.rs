//! What a rescue reads first: the files that the user asked for, then the used areas of the file systems, then the rest.
//! The readers of the file systems read through the engine, so what they read goes into the image and is not read again.
use std::io;
use std::sync::{Arc, Mutex, MutexGuard};

use super::engine::{Core, End, Got};
use super::map::{Ranges, BAD, DONE, UNTRIED, UNTRIMMED};
use crate::dev::{read_exact_at, Dev, Window};
use crate::fs::{self, FileSystem, Walk};
use crate::map::{merge, minus};
use crate::table;

/// What the request wants first.
#[derive(Debug, Clone, Default)]
pub struct Want {
    pub used: bool,
    /// The rest stays not tried.
    pub only_used: bool,
    /// Folders and files of a file system in the source, with "/" at the start.
    pub files: Vec<String>,
}
impl Want {
    pub fn everything(&self) -> bool {
        !self.used && !self.only_used && self.files.is_empty()
    }
}

/// The source as the readers of the file systems see it.
struct Through {
    core: Arc<Mutex<Core>>,
    size: u64,
    sector: u32,
}

fn lock(core: &Mutex<Core>) -> MutexGuard<'_, Core> {
    core.lock().unwrap_or_else(|p| p.into_inner())
}

impl Through {
    /// Makes all of `from..to` done, in whole sectors. An error: a part of it can't be read now.
    fn fill(core: &mut Core, from: u64, to: u64) -> io::Result<()> {
        let bad = || io::Error::other("a part of the disk that could not be read");
        let mut at = from;
        while at < to {
            if core.ended.is_some() {
                return Err(bad());
            }
            let Some((_, end, state)) = core.map.area(at) else { return Err(bad()) };
            let end = end.min(to).min(at.saturating_add(core.opts.block));
            match state {
                DONE => {}
                UNTRIED => {
                    let fail = if end - at <= core.sector { BAD } else { UNTRIMMED };
                    let got = core.attempt(at, end - at, fail).and_then(|got| core.tick(end - at).map(|()| got));
                    match got {
                        Ok(Got::Good { .. }) => {}
                        Ok(Got::Bad) => return Err(bad()),
                        Err(e) => {
                            core.ended = Some(e);
                            return Err(bad());
                        }
                    }
                }
                // a read that failed before: the later phases try it again
                _ => return Err(bad()),
            }
            at = end;
        }
        Ok(())
    }
}

impl Dev for Through {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let end = offset.checked_add(buf.len() as u64).filter(|e| *e <= self.size).ok_or(io::ErrorKind::UnexpectedEof)?;
        let sector = u64::from(self.sector);
        let mut core = lock(&self.core);
        Through::fill(&mut core, offset / sector * sector, end.next_multiple_of(sector).min(self.size))?;
        read_exact_at(core.image(), offset, buf)
    }
}

/// True when `path` is one of `wanted` or is in one of them. `exact`: upper and lower case are different.
fn wanted(path: &str, list: &[String], exact: bool) -> bool {
    let lower = |s: &str| if exact { s.to_string() } else { s.to_lowercase() };
    let path = lower(path);
    list.iter().any(|w| {
        let w = lower(w);
        let w = w.trim_end_matches('/');
        // ":" starts the name of a named stream of NTFS
        path.strip_prefix(w).is_some_and(|rest| rest.is_empty() || rest.starts_with('/') || rest.starts_with(':'))
    })
}

struct Found {
    files: Ranges,
    used: Ranges,
}

/// The areas of one file system. `sure`: the partition has only this one. `start` and `length`: where it is in the source.
fn one(core: &Arc<Mutex<Core>>, system: &dyn FileSystem, sure: bool, start: u64, length: u64, want: &Want, found: &mut Found) {
    let layout = system.layout();
    let clip = |a: u64, b: u64| (start + a.min(length), start + b.min(length));
    if want.used || want.only_used {
        let old = !sure || !system.clean() || system.log_open();
        let mut used = vec![clip(0, layout.first), clip(layout.end(), length)];
        // NTFS keeps a copy of the boot sector in the last sector of the partition
        used.push(clip(length.saturating_sub(lock(core).sector), length));
        let read = system.used(&mut |first, count| {
            let a = layout.first.saturating_add(first.saturating_mul(layout.cluster_size));
            used.push(clip(a, a.saturating_add(count.saturating_mul(layout.cluster_size))));
            if used.len() > 1 << 16 {
                used = merge(std::mem::take(&mut used));
            }
            Ok(())
        });
        // a list of used clusters that can be old is good for the order, and not good to leave something out
        if want.only_used && (old || read.is_err()) {
            lock(core).say.warning("used", "Conqueror can't be sure which parts of a file system are used, so it takes all of it.");
            used = vec![(start, start + length)];
        } else if read.is_err() {
            lock(core).say.warning("used", "Conqueror can't read which parts of a file system are used.");
        }
        found.used.extend(used);
    }
    if !want.files.is_empty() {
        let exact = matches!(system.kind(), fs::Kind::Ext2 | fs::Kind::Ext3 | fs::Kind::Ext4);
        let files = &mut found.files;
        let walked = system.walk(
            Walk::default(),
            &mut |done, all| {
                let mut core = lock(core);
                core.listing(done, all);
                core.tick(0).map_err(|e| {
                    core.ended = Some(e);
                    crate::job::Fail::stopped()
                })
            },
            &mut |e| {
                if wanted(&e.path, &want.files, exact) {
                    for x in &e.extents {
                        if let Some(o) = x.offset {
                            files.push(clip(o, o.saturating_add(x.length)));
                        }
                    }
                }
                if lock(core).ended.is_some() {
                    return Err(crate::job::Fail::stopped());
                }
                Ok(())
            },
        );
        if walked.is_err() {
            lock(core).say.warning("files", "Conqueror can't read all of the list of files.");
        }
    }
}

/// Whole sectors around each range, inside the source, sorted and without overlap.
fn whole(list: Ranges, sector: u64, size: u64) -> Ranges {
    merge(list.into_iter().map(|(a, b)| (a / sector * sector, b.min(size).next_multiple_of(sector).min(size))).collect())
}

/// The groups of areas of the run, in their order. `partition`: the source is one partition.
pub fn tiers(core: &Arc<Mutex<Core>>, want: &Want, partition: bool) -> Result<Vec<Ranges>, End> {
    let (size, sector) = {
        let c = lock(core);
        (c.size, c.sector)
    };
    if want.everything() {
        return Ok(vec![vec![(0, size)]]);
    }
    lock(core).planning = true;
    let dev: Arc<dyn Dev> = Arc::new(Through { core: core.clone(), size, sector: sector as u32 });
    let mut found = Found { files: Vec::new(), used: Vec::new() };
    let mut parts = vec![(0, size)];
    if !partition {
        let t = table::read(&*dev);
        if t.style != table::Style::None {
            parts = t.partitions(&*dev).iter().map(|p| (p.start, p.length)).collect();
            found.used.extend(t.areas(&*dev).into_iter().map(|(a, n)| (a, a.saturating_add(n))));
        }
    }
    for (start, length) in parts {
        if lock(core).ended.is_some() {
            break;
        }
        let part = Arc::new(Window::new(dev.clone(), start, length));
        match fs::open(part.clone()) {
            // an old file system below a RAID, a volume group or a pool does not say what is free
            Ok(system) => {
                let sure = !want.only_used || crate::ident::over(&*part).is_none();
                one(core, &*system, sure, start, length, want, &mut found);
            }
            // the run ends: that is not a fault of the file system
            Err(_) if lock(core).ended.is_some() => break,
            Err(_) => {
                lock(core).say.warning("file_system", "Conqueror can't read a file system on the source, so it goes on without its list of files.");
                if want.only_used {
                    found.used.push((start, start + length));
                }
            }
        }
    }
    let mut core = lock(core);
    core.planning = false;
    if let Some(e) = core.ended.clone() {
        return Err(e);
    }
    if !want.files.is_empty() && found.files.is_empty() {
        core.say.warning("files", "Conqueror did not find the folders or files that you chose.");
    }
    let files = whole(found.files, sector, size);
    let used = minus(&whole(found.used, sector, size), &files);
    let mut tiers = vec![files, used];
    if !want.only_used {
        let before = merge(tiers.concat());
        tiers.push(minus(&[(0, size)], &before));
    }
    tiers.retain(|t| !t.is_empty());
    if tiers.is_empty() {
        tiers.push(Vec::new());
    }
    Ok(tiers)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_wanted_folder_has_its_files_and_streams() {
        let list = vec!["/Users/Ann/".to_string(), "/a.txt".to_string()];
        assert!(wanted("/users/ann/x.doc", &list, false));
        assert!(wanted("/Users/Ann", &list, false));
        assert!(wanted("/a.txt:stream", &list, false));
        assert!(!wanted("/Users/Annie/x.doc", &list, false));
        assert!(!wanted("/users/ann/x.doc", &list, true));
        assert!(wanted("/anything", &["/".to_string()], true));
    }
}
