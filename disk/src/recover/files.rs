//! `find_files`: the files of a file system (`all`), its deleted files (`deleted`), or files by their type (`types`).
use std::sync::Arc;

use serde_json::{json, Value};

use super::{carve, formats, texts, volume, Filter, Rows, Source, State};
use crate::dev::{read_bytes, Dev};
use crate::fs::{Bits, Entry, Extent, FileSystem, Kind, Layout, Walk};
use crate::job::{Fail, Job};

/// A file system with more clusters gets no map of shared clusters: it would need too much memory.
const MOST_CLUSTERS: u64 = 1 << 31;
/// The longest text of a path or a name in a row.
const LONG: usize = 4000;

/// One file that a search found.
#[derive(Debug, Clone)]
pub struct Item {
    pub id: String,
    /// The folder with "/", without one at the start. Empty: the root folder, or not known when `lost` is true.
    pub folder: String,
    pub name: String,
    pub state: State,
    pub why: &'static str,
    pub lost: bool,
    pub entry: Entry,
}

impl Item {
    pub fn row(&self) -> Value {
        let short = |s: &str| if s.len() > LONG { s.chars().take(LONG / 4).collect() } else { s.to_string() };
        let mut v = json!({
            "id": self.id,
            "path": short(&self.folder),
            "name": short(&self.name),
            "size": self.entry.size,
            "modified": self.entry.modified.and_then(|t| t.checked_mul(1000)),
            "state": self.state.name(),
        });
        if self.lost {
            v["lost"] = json!(true);
        }
        if !self.why.is_empty() {
            v["why"] = json!(self.why);
        }
        v
    }
}

/// A file system with the maps that the state of a deleted file needs.
pub struct Volume {
    pub dev: Arc<dyn Dev>,
    pub fs: Box<dyn FileSystem>,
    pub layout: Layout,
    /// The clusters in use. None: the map can't be read.
    used: Option<Bits>,
    /// The clusters that more than one deleted file had.
    shared: Option<Bits>,
    fat32: bool,
    /// The samples of deleted files: all, and those with zeros only.
    samples: (u32, u32),
    /// The reads that look for the first cluster of a file on FAT32.
    tries: u32,
}

pub type Tick<'a> = dyn FnMut(&str, u64, u64) -> Result<(), Fail> + 'a;

impl Volume {
    /// `map`: also read which clusters are free. FAT32 needs that for each deleted file.
    pub fn open(dev: Arc<dyn Dev>, map: bool, tick: &mut Tick) -> Result<Volume, Fail> {
        let (fs, _) = volume::open(dev.clone())?;
        let layout = fs.layout();
        let fat32 = fs.kind() == Kind::Fat32;
        if !map && !fat32 {
            return Ok(Volume { dev, fs, layout, used: None, shared: None, fat32, samples: (0, 0), tries: 0 });
        }
        let mut used = Bits::new(layout.clusters);
        let mut n = 0u32;
        let read = fs.used(&mut |at, count| {
            n += 1;
            if n % 4096 == 0 {
                tick("map", at, layout.clusters)?;
            }
            for c in at..(at + count).min(layout.clusters) {
                used.take(c);
            }
            Ok(())
        });
        let used = match read {
            Ok(()) => Some(used),
            Err(e) if e.code == "stopped" => return Err(e),
            Err(_) => None,
        };
        Ok(Volume { dev, fs, layout, used, shared: None, fat32, samples: (0, 0), tries: 1 << 16 })
    }

    /// The clusters of an extent.
    fn clusters(&self, x: &Extent) -> std::ops::Range<u64> {
        let Some(at) = x.offset.and_then(|o| o.checked_sub(self.layout.first)) else { return 0..0 };
        let cs = self.layout.cluster_size;
        at / cs..(at.saturating_add(x.length).div_ceil(cs)).min(self.layout.clusters)
    }

    /// The bytes of a file from `offset` to `end` that are not its own any more: a file uses their cluster now, or their place is not known.
    pub fn lost_bytes(&self, e: &Entry, offset: u64, end: u64) -> u64 {
        if e.resident || (!e.deleted && !e.broken) {
            return 0;
        }
        let cs = self.layout.cluster_size;
        let (mut bad, mut known) = (0, 0);
        for x in &e.extents {
            let (from, to) = (offset.max(x.file_offset), end.min(x.file_offset.saturating_add(x.length)));
            let Some(o) = x.offset.filter(|_| from < to) else { continue };
            known += to - from;
            let mut at = from;
            while e.deleted && at < to {
                let Some(place) = (o + (at - x.file_offset)).checked_sub(self.layout.first) else { return bad + (end - offset) };
                let n = (cs - place % cs).min(to - at);
                bad += if self.used.as_ref().is_some_and(|u| u.has(place / cs)) { n } else { 0 };
                at += n;
            }
        }
        if e.broken { bad + (end - offset).saturating_sub(known) } else { bad }
    }

    /// Finds the clusters that more than one deleted file had: only one of these files can be complete.
    fn share(&mut self, tick: &mut Tick) -> Result<(), Fail> {
        if self.layout.clusters > MOST_CLUSTERS {
            return Ok(());
        }
        let mut once = Bits::new(self.layout.clusters);
        let mut twice = Bits::new(self.layout.clusters);
        self.each(tick, &mut |v, e| {
            // a list of extents of a damaged file system can name the same clusters many times
            let mut left = v.layout.clusters;
            for x in &e.extents {
                for c in v.clusters(x) {
                    left = left.saturating_sub(1);
                    if left == 0 {
                        return;
                    }
                    if !once.take(c) {
                        twice.take(c);
                    }
                }
            }
        })?;
        self.shared = Some(twice);
        Ok(())
    }

    /// Gives each deleted file.
    fn each(&self, tick: &mut Tick, f: &mut dyn FnMut(&Volume, Entry)) -> Result<(), Fail> {
        let mut one = |e: Entry| {
            if !e.folder && !e.system && !e.link && !e.other && e.deleted && !named_stream(self.fs.kind(), &e) {
                f(self, e);
            }
            Ok(())
        };
        self.fs.walk(Walk { deleted: true, system: false }, &mut |d, t| tick("shared", d, t), &mut one)?;
        self.fs.lost(&mut |d, t| tick("journal", d, t), &mut one)
    }

    /// On FAT32, Windows clears the high half of the first cluster when it deletes a file. A type with a known start tells which half it was.
    fn first_cluster(&mut self, e: &mut Entry, name: &str) -> bool {
        if !self.fat32 || !e.deleted || e.id >> 16 != 0 || e.size == 0 || self.layout.clusters < 1 << 16 {
            return true;
        }
        let end = name.rsplit_once('.').map_or("", |n| n.1);
        let cs = self.layout.cluster_size;
        let mut c = e.id;
        let mut known = false;
        while c < self.layout.clusters + 2 && self.tries > 0 {
            if c >= 2 && !self.used.as_ref().is_some_and(|u| u.has(c - 2)) {
                self.tries -= 1;
                let head = read_bytes(&*self.dev, self.layout.first + (c - 2) * cs, 512.min(cs) as usize).unwrap_or_default();
                match formats::starts(end, &head) {
                    None => return false,
                    Some(true) => {
                        known = true;
                        break;
                    }
                    Some(false) => {}
                }
            }
            c += 1 << 16;
        }
        if known {
            let n = e.size.div_ceil(cs).min(self.layout.clusters + 2 - c);
            e.extents = vec![Extent { file_offset: 0, offset: Some(self.layout.first + (c - 2) * cs), length: n * cs, unwritten: false }];
            e.broken = n * cs < e.size;
            // the id then has the cluster, because the entry has not
            e.id = c;
        }
        known
    }

    /// Three places of a file, to see if the disk cleared them. None: no sample.
    fn cleared(&mut self, e: &Entry) -> Option<bool> {
        // a hard disk needs a seek for each sample: when the first ones have data, only some follow
        let (n, zero) = self.samples;
        if n >= 64 && zero == 0 && n % 16 != 0 {
            self.samples.0 += 1;
            return None;
        }
        let sector = u64::from(self.dev.sector().max(512));
        let mut any = false;
        for at in [0, e.size / 2, e.size - 1] {
            let Some(x) = e.extents.iter().find(|x| x.file_offset <= at && at - x.file_offset < x.length && x.offset.is_some() && !x.unwritten) else { continue };
            let place = (x.offset.unwrap_or(0) + (at - x.file_offset)) / sector * sector;
            let Ok(b) = read_bytes(&*self.dev, place, sector.min(self.dev.size().saturating_sub(place)) as usize) else { return None };
            if !crate::image::is_zero(&b) {
                self.samples.0 += 1;
                return Some(false);
            }
            any = true;
        }
        if any {
            self.samples = (n + 1, zero + 1);
        }
        any.then_some(true)
    }

    /// What is still there of a file.
    fn state(&mut self, e: &Entry, known: bool) -> (State, &'static str) {
        if e.encrypted {
            return (State::Unknown, "Windows encrypted this file. Conqueror can't read it.");
        }
        if e.compressed && e.unit == 0 {
            return (State::Unknown, "Conqueror can't read the compression of this file.");
        }
        if !e.deleted {
            return if e.broken { (State::Partly, "The list of its clusters is damaged.") } else { (State::Complete, "") };
        }
        if e.resident || e.size == 0 {
            return (State::Complete, "");
        }
        if !known {
            return (State::Unknown, "FAT32 doesn't keep the full place of a deleted file.");
        }
        let (mut all, mut used, mut shared) = (0u64, 0u64, 0u64);
        let need = e.size.div_ceil(self.layout.cluster_size);
        'all: for x in &e.extents {
            for c in self.clusters(x) {
                if all >= need.min(self.layout.clusters) {
                    break 'all;
                }
                all += 1;
                used += u64::from(self.used.as_ref().is_some_and(|u| u.has(c)));
                shared += u64::from(self.shared.as_ref().is_some_and(|s| s.has(c)));
            }
        }
        if all == 0 {
            return (State::Gone, "The place of its data is not known any more.");
        }
        if self.used.is_none() {
            return (State::Unknown, "The map of the free space can't be read.");
        }
        if used == all {
            return (State::Gone, "Other files use its space now.");
        }
        if used < all && self.cleared(e) == Some(true) {
            return (State::Gone, "The disk has only zeros there.");
        }
        if used > 0 {
            return (State::Partly, "Other files use a part of its space now.");
        }
        if e.broken {
            return (State::Partly, "The list of its clusters is not complete.");
        }
        if shared > 0 {
            return (State::Unknown, "Another deleted file had the same space, before or after this one.");
        }
        (State::Complete, "")
    }

    fn id(&self, e: &Entry) -> String {
        match self.fs.kind() {
            Kind::Ntfs => format!("n{:x}.{:x}", e.id, e.mark),
            Kind::Fat12 | Kind::Fat16 | Kind::Fat32 | Kind::Exfat if self.fat32 && e.deleted && e.id >> 16 != 0 => format!("f{:x}.{:x}", e.mark, e.id),
            Kind::Fat12 | Kind::Fat16 | Kind::Fat32 | Kind::Exfat => format!("f{:x}", e.mark),
            _ => format!("e{:x}.{:x}", e.id, e.mark),
        }
    }

    fn item(&mut self, mut e: Entry) -> Item {
        let path = std::mem::take(&mut e.path);
        let (folder, name) = path.rsplit_once('/').unwrap_or(("", &path));
        let rest = folder.strip_prefix("/$Orphan");
        let lost = rest.is_some_and(|r| r.is_empty() || r.starts_with('/'));
        let folder = rest.filter(|_| lost).unwrap_or(folder).trim_start_matches('/').to_string();
        let name = name.to_string();
        let known = self.first_cluster(&mut e, &name);
        let (state, why) = self.state(&e, known);
        Item { id: self.id(&e), folder, name, state, why, lost, entry: e }
    }

    /// Gives each file of a search as an item. `which`: only the deleted files, only the others, or both. `states`: with the full state.
    pub fn items(&mut self, which: Option<bool>, states: bool, tick: &mut Tick, f: &mut dyn FnMut(&mut Volume, Item) -> Result<(), Fail>) -> Result<(), Fail> {
        let want = |deleted: bool| which.is_none_or(|w| w == deleted);
        if states && want(true) {
            self.share(tick)?;
        }
        // the walk borrows the file system, and the state of a file changes the counters: the reader leaves the volume for that time
        let kind = self.fs.kind();
        let fs = std::mem::replace(&mut self.fs, Box::new(Nothing(self.layout, kind)));
        let phase = if want(true) { "deleted" } else { "list" };
        let mut one = |v: &mut Volume, e: Entry| {
            if e.folder || e.system || e.link || e.other || !want(e.deleted) || named_stream(kind, &e) {
                return Ok(());
            }
            let i = v.item(e);
            f(v, i)
        };
        let mut done = fs.walk(Walk { deleted: want(true), system: false }, &mut |d, t| tick(phase, d, t), &mut |e| one(self, e));
        if done.is_ok() && want(true) {
            done = fs.lost(&mut |d, t| tick("journal", d, t), &mut |e| one(self, e));
        }
        self.fs = fs;
        done
    }

    /// The file with this id. It reads the entry again, so a change since the search shows.
    pub fn by_id(&mut self, id: &str) -> Option<Item> {
        let hex = |t: &str| u64::from_str_radix(t, 16).ok().filter(|_| !t.starts_with('+'));
        let (n, mark) = match (self.fs.kind(), id.get(..1)?) {
            (Kind::Ntfs, "n") | (Kind::Ext2 | Kind::Ext3 | Kind::Ext4, "e") => id[1..].split_once('.').and_then(|(a, b)| Some((hex(a)?, hex(b)?)))?,
            (Kind::Fat12 | Kind::Fat16 | Kind::Fat32 | Kind::Exfat, "f") => {
                let (mark, cluster) = id[1..].split_once('.').unwrap_or((&id[1..], "0"));
                (hex(cluster)?, hex(mark)?)
            }
            _ => return None,
        };
        let mut e = self.fs.entry(n, mark)?;
        let (cs, end) = (self.layout.cluster_size, self.layout.clusters + 2);
        if self.fat32 && e.deleted && n >= 2 && n < end && n & 0xFFFF == e.id & 0xFFFF {
            e.id = n;
            e.extents = vec![Extent { file_offset: 0, offset: Some(self.layout.first + (n - 2) * cs), length: e.size.div_ceil(cs).min(end - n) * cs, unwritten: false }];
            e.broken = e.extents[0].length < e.size;
        }
        Some(self.item(e))
    }

    /// True when the disk probably cleared the space of deleted files.
    pub fn trimmed(&self) -> bool {
        self.samples.1 >= 3 && self.samples.1 * 2 >= self.samples.0
    }
}

/// A named stream of NTFS ("path:name") is not a file of its own. Its entry has no mark, but a file that Linux made with a colon in its name has one.
fn named_stream(kind: Kind, e: &Entry) -> bool {
    kind == Kind::Ntfs && e.mark == 0 && e.path.rsplit('/').next().is_some_and(|n| n.contains(':'))
}

/// The place of a reader while it is in work.
struct Nothing(Layout, Kind);
impl FileSystem for Nothing {
    fn kind(&self) -> Kind {
        self.1
    }
    fn layout(&self) -> Layout {
        self.0
    }
    fn used(&self, _: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Ok(())
    }
    fn walk(&self, _: Walk, _: &mut crate::fs::Tick, _: &mut crate::fs::Visit) -> Result<(), Fail> {
        Ok(())
    }
    fn read_file(&self, _: &Entry, _: u64, _: &mut [u8]) -> Result<usize, Fail> {
        Ok(0)
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum How {
    All,
    Deleted,
    Types,
}
pub fn how(job: &Job) -> Result<How, Fail> {
    match job.args.get("how").and_then(Value::as_str) {
        Some("all") => Ok(How::All),
        Some("deleted") => Ok(How::Deleted),
        Some("types") => Ok(How::Types),
        _ => Err(Fail::protocol("how is not known.")),
    }
}

pub fn run(job: &Job) -> Result<Value, Fail> {
    job.only(&["part", "image", "how", "types", "filter"])?;
    let how = how(job)?;
    let filter = Filter::read(job.args.get("filter"))?;
    let types = formats::choose(texts(&job.args, "types")?.as_deref())?;
    let source = Source::open(job)?;
    let (dev, ..) = source.part(job)?;
    let mut rows = Rows::new(job);
    let mut tick = |phase: &str, done: u64, total: u64| {
        job.progress(phase, done, total, 0);
        job.alive()
    };
    if how == How::Types {
        let mut sent = std::time::Instant::now();
        let mut give = |i: Item| {
            if filter.takes(&i) {
                rows.add(i.row());
            }
            if sent.elapsed().as_millis() > 500 {
                rows.send();
                sent = std::time::Instant::now();
            }
        };
        let result = carve::find(&dev, &types, &mut tick, &mut give);
        rows.send();
        return Ok(json!({"count": rows.count, "trim": result?}));
    }
    let mut v = Volume::open(dev, true, &mut tick)?;
    let mut sent = std::time::Instant::now();
    let result = v.items(Some(how == How::Deleted), true, &mut tick, &mut |_, i| {
        if filter.takes(&i) {
            rows.add(i.row());
        }
        // a slow search shows what it has
        if sent.elapsed().as_millis() > 500 {
            rows.send();
            sent = std::time::Instant::now();
        }
        Ok(())
    });
    // a stop keeps what the search found
    rows.send();
    result?;
    Ok(json!({"count": rows.count, "trim": v.trimmed()}))
}
