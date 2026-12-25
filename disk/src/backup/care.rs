//! The care of a store: `backup_check` compares, `backup_prune` removes old versions, `backup_repair` makes the index and the files of the
//! versions again from the packs.
//!
//! A run without a user calls these. So a prune keeps the last good version of each name in all cases, and it removes nothing when it
//! can't read what a version needs.
use std::borrow::Cow;
use std::collections::{HashMap, HashSet};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::mpsc::sync_channel;
use std::sync::{Arc, Mutex};
use std::time::Instant;

use serde_json::{json, Map, Value};

use super::add::{hold, Adder, PACK};
use super::browse::version_row;
use super::format::{decode, kind, magic, read_tail, Entry, Head, Id, Uid, BLOCK_HEAD};
use super::store::{read_disk, remove, Index, PackInfo, Place, Reader, Store, Version};
use super::tree::{path_text, put_path, Item, Listing, Refs, What};
use super::Pace;
use crate::copy::meter::Meter;
use crate::copy::util::fail_of;
use crate::copy::{Copier, Ticket};
use crate::image::{hex, random};
use crate::job::{Fail, Job};
use crate::sys::copy as sys;

const ROWS: u64 = 1000;

/// Puts all index files together. The packs are the truth, so a failure at each point loses nothing.
pub fn join_index(store: &Store) -> Result<(), Fail> {
    let ix = Index::load(store, false, false, &|| Ok(()))?;
    write_all(store, &ix)
}
fn write_all(store: &Store, ix: &Index) -> Result<(), Fail> {
    let bad: HashSet<Uid> = ix.notes.iter().map(|n| n.0).collect();
    let order = pack_order(ix);
    let list = |n: usize| Cow::Owned(in_pack(ix, &order, n as u32).map(|i| ix.entries[i as usize]).collect());
    let packs = ix.packs.iter().enumerate().filter(|(_, p)| !bad.contains(&p.id)).map(|(n, p)| (p, list(n)));
    let new: HashSet<String> = store.write_index(packs)?.into_iter().collect();
    for (name, _) in ix.files.iter().filter(|f| !new.contains(&f.0)) {
        remove(&store.index_path(name)).map_err(|e| fail_of(&e, "write"))?;
    }
    Ok(())
}

/// One bit for each entry of the index.
struct Bits(Vec<u64>);
impl Bits {
    fn new(n: usize) -> Bits {
        Bits(vec![0; n.div_ceil(64)])
    }
    fn set(&mut self, i: usize) {
        self.0[i / 64] |= 1 << (i % 64);
    }
    fn get(&self, i: usize) -> bool {
        self.0[i / 64] >> (i % 64) & 1 == 1
    }
}

/// A folder in work: its list, its path, its key, and if something in it is damaged.
type Level = (Listing, Vec<Vec<u8>>, Id, bool);

/// Looks at everything that some versions need.
struct Look<'a> {
    r: &'a Reader,
    ix: &'a Index,
    job: &'a Job,
    /// Blocks that are damaged although the index has them.
    broken: HashSet<Id>,
    /// The folders without a problem. Versions share most of their folders, so each one costs one look.
    clean: HashSet<Id>,
    /// A list can't be read, so nobody knows all blocks that a version needs.
    blind: std::cell::Cell<bool>,
}
impl<'a> Look<'a> {
    fn new(r: &'a Reader, ix: &'a Index, job: &'a Job, broken: HashSet<Id>) -> Look<'a> {
        Look { r, ix, job, broken, clean: HashSet::new(), blind: std::cell::Cell::new(false) }
    }
    fn good(&self, id: &Id) -> bool {
        self.ix.has(id) && !self.broken.contains(id)
    }
    /// All blocks of these bytes are good. `each` gets the IDs, also those of the lists.
    fn refs(&self, refs: &Refs, each: &mut dyn FnMut(&Id)) -> Result<bool, Fail> {
        refs.ids.iter().for_each(&mut *each);
        let mut good = refs.ids.iter().all(|i| self.good(i));
        if refs.deep && !good {
            self.blind.set(true);
        }
        if refs.deep && good {
            match self.r.ids(refs) {
                Ok(ids) => {
                    ids.iter().for_each(&mut *each);
                    good = ids.iter().all(|i| self.good(i));
                }
                Err(f) if f.code == "damaged" => {
                    self.blind.set(true);
                    good = false;
                }
                Err(f) => return Err(f),
            }
        }
        Ok(good)
    }
    /// The list of a folder can be read to its end. A failure of the drive is an error: it says nothing about the blocks.
    fn list(&self, refs: &Refs) -> Result<Option<Listing>, Fail> {
        let look = || -> Result<Listing, Fail> {
            for id in self.r.ids(refs)? {
                self.r.get(&id)?;
            }
            Listing::open(self.r, refs)
        };
        match look() {
            Ok(l) => Ok(Some(l)),
            Err(f) if f.code == "damaged" => {
                self.blind.set(true);
                Ok(None)
            }
            Err(f) => Err(f),
        }
    }

    /// Goes through the folders of a version that no look found clean before. `each` gets the ID of each block, and `bad` gets each item
    /// that is not complete; when it gives false, the look ends. True: all of the version is good.
    fn version(&mut self, root: &Refs, each: &mut dyn FnMut(&Id), bad: &mut dyn FnMut(&Item, &[Vec<u8>]) -> bool) -> Result<bool, Fail> {
        let top = Item::new(What::Folder, Vec::new());
        let mut good = self.refs(root, each)?;
        let mut stack: Vec<Level> = Vec::new();
        if !self.clean.contains(&root.key()) {
            match self.list(root)?.filter(|_| good) {
                Some(l) => stack.push((l, Vec::new(), root.key(), false)),
                None => {
                    self.blind.set(true);
                    bad(&top, &[]);
                    return Ok(false);
                }
            }
        }
        while let Some((list, path, key, dirty)) = stack.last_mut() {
            self.job.alive()?;
            let item = match list.next(self.r) {
                Ok(Some(i)) => i,
                end => {
                    if let Err(f) = end {
                        if f.code != "damaged" {
                            return Err(f);
                        }
                        *dirty = true;
                        self.blind.set(true);
                        if !bad(&top, path) {
                            return Ok(false);
                        }
                    }
                    let (key, dirty) = (*key, *dirty);
                    stack.pop();
                    if !dirty {
                        self.clean.insert(key);
                    } else {
                        good = false;
                        if let Some(up) = stack.last_mut() {
                            up.3 = true;
                        }
                    }
                    continue;
                }
            };
            let mut whole = self.refs(&item.data, each)?;
            if item.what == What::Folder && !whole {
                self.blind.set(true);
            }
            for x in &item.extras {
                whole &= self.refs(&x.data, each)?;
            }
            let mut next = None;
            if item.what == What::Folder && whole && !self.clean.contains(&item.data.key()) {
                next = self.list(&item.data)?;
                whole = next.is_some();
            }
            let Some((_, path, _, dirty)) = stack.last_mut() else { break };
            let mut path = path.clone();
            path.push(item.name.clone());
            if !whole {
                *dirty = true;
                good = false;
                if !bad(&item, &path) {
                    return Ok(false);
                }
            }
            if let Some(l) = next {
                stack.push((l, path, item.data.key(), false));
            }
        }
        Ok(good)
    }
}

/// The order of the entries in their packs, without a second copy of them.
fn pack_order(ix: &Index) -> Vec<u32> {
    let mut o: Vec<u32> = (0..ix.entries.len() as u32).collect();
    o.sort_unstable_by_key(|i| (ix.entries[*i as usize].pack, ix.entries[*i as usize].at));
    o
}

/// The entries of one pack.
fn in_pack<'a>(ix: &'a Index, order: &'a [u32], p: u32) -> impl Iterator<Item = u32> + 'a {
    let from = order.partition_point(|i| ix.entries[*i as usize].pack < p);
    order[from..].iter().copied().take_while(move |i| ix.entries[*i as usize].pack == p)
}

/// Rows of problems, at most `ROWS` of them.
struct Rows<'a> {
    job: &'a Job,
    n: u64,
}
impl Rows<'_> {
    fn say(&mut self, problem: &str, path: &[u8], version: &str, text: &str) {
        self.n += 1;
        if self.n <= ROWS {
            let mut row = json!({"problem": problem, "version": version, "text": text});
            put_path(&mut row, "path", path);
            self.job.row(row);
        }
    }
    fn end(&self) {
        if self.n > ROWS {
            self.job.row(json!({"problem": "more", "version": "", "path": "", "text": format!("{} more problems.", self.n - ROWS), "count": self.n - ROWS}));
        }
    }
}

fn wait<'a>(copier: &'a Copier, place: &Place, job: &Job, meter: &mut Meter) -> Result<Ticket<'a>, Fail> {
    let t = Ticket::new(copier, &format!("backup {}", sys::show(&place.dir).to_uppercase()))?;
    meter.phase = "waiting";
    let disk = sys::volume(&place.dir).map(|v| vec![v.disk]).unwrap_or_default();
    if t.wait(disk, job, meter) { Ok(t) } else { Err(Fail::stopped()) }
}

// ---- check

pub fn check(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["store", "store_id", "password", "read", "limit"])?;
    let started = Instant::now();
    let percent = match job.args.get("read") {
        None | Some(Value::Null) => 0,
        Some(Value::String(s)) if s == "index" => 0,
        Some(Value::String(s)) if s == "all" => 100,
        Some(v) => v.as_u64().filter(|p| (1..=100).contains(p)).ok_or_else(|| Fail::protocol("read is not valid."))?,
    };
    let place = Place::of(job)?;
    let mut meter = Meter::new(job, job.num("limit", 0)?);
    let _turn = wait(copier, &place, job, &mut meter)?;
    let alive = || job.alive();
    // a drive that is read-only has no lock and no run
    let (store, lock) = match Store::open_to_change(&place, &copier.hooks, false, &alive) {
        Ok((s, l)) => (s, Some(l)),
        Err(e) if e.code == "denied" || e.code == "io" => (Store::open(&place, &copier.hooks)?, None),
        Err(e) => return Err(e),
    };
    meter.phase = "index";
    meter.say(true);
    let store = Arc::new(store);
    let ix = Arc::new(Index::load(&store, lock.is_some(), false, &alive)?);
    let r = Reader::new(store.clone(), ix.clone());
    let mut rows = Rows { job, n: 0 };
    for (id, text) in &ix.notes {
        rows.say("pack", sys::show(&store.pack_path(id)).as_bytes(), "", text);
    }
    let marks = store.marks();
    let versions = store.versions()?;
    for v in versions.iter().filter(|v| v.bad) {
        rows.say("version", b"", &v.id, "The file of this version is damaged. \"Repair\" can make it again.");
    }

    // the packs also have the record of each version. A record that is newer than all versions tells that the file of its version is lost
    let newest = versions.last().map_or(0, |v| v.n);
    let mut lost = 0u64;
    for e in ix.entries.iter().filter(|e| e.kind == kind::RECORD) {
        alive()?;
        if let Some(v) = r.read(&ix, e).ok().and_then(|b| Version::of(&b)).filter(|v| v.n > newest) {
            lost += 1;
            rows.say("version", b"", &v.id, "The file of this version is missing. \"Repair\" can make it again.");
        }
    }

    // the bytes of the packs
    let order = pack_order(&ix);
    let mut packs: Vec<u32> = (0..ix.packs.len() as u32).collect();
    if percent < 100 {
        let mut seed = [0; 8];
        random(&mut seed)?;
        packs.sort_by_key(|p| xxhash_rust::xxh64::xxh64(&ix.packs[*p as usize].id, u64::from_le_bytes(seed)));
        packs.truncate((packs.len() as u64 * percent).div_ceil(100) as usize);
        packs.sort_unstable();
    }
    meter.total = packs.iter().map(|p| ix.packs[*p as usize].size).sum();
    let pace = Pace { meter: Mutex::new(meter) };
    let found: Mutex<Vec<Entry>> = Mutex::default();
    let lists: Mutex<Vec<Uid>> = Mutex::default();
    let bytes_read = AtomicU64::new(0);
    let read = std::thread::scope(|s| -> Result<(), Fail> {
        let (send, receive) = sync_channel::<(u32, Vec<u8>)>(1);
        let receive = Arc::new(Mutex::new(receive));
        for _ in 0..3 {
            let receive = receive.clone();
            let (order, ix, store, found, lists, marks) = (&order, &ix, &store, &found, &lists, &marks);
            s.spawn(move || loop {
                let next = hold(&receive).recv();
                let Ok((p, bytes)) = next else { return };
                let own = ix.packs[p as usize];
                let head = Head::read(&bytes, magic::PACK).ok().filter(|h| h.same_store(&store.head) && h.id == own.id);
                let mut good = head.is_some();
                let head = head.unwrap_or(Head { magic: magic::PACK, id: own.id, ..store.head });
                let part = |at: u64, n: usize| bytes.get(at as usize..at as usize + n).map(<[u8]>::to_vec).ok_or_else(|| std::io::ErrorKind::UnexpectedEof.into());
                // the list of the pack also has the blocks that the index takes from another pack
                let list = read_tail(&head, &store.keys, bytes.len() as u64, p, part).ok().flatten().unwrap_or_else(|| {
                    good = false;
                    in_pack(ix, order, p).map(|i| ix.entries[i as usize]).collect()
                });
                for e in list.iter().filter(|e| !marks.contains(&(own.id, e.at))) {
                    let at = e.at as usize;
                    good &= bytes.get(at - BLOCK_HEAD..at).is_some_and(|b| b == e.head());
                    if bytes.get(at..at + e.len as usize).is_none_or(|b| decode(&head, &store.keys, e, b.to_vec()).is_err()) {
                        hold(found).push(*e);
                    }
                }
                if !good {
                    hold(lists).push(own.id);
                }
            });
        }
        drop(receive);
        for p in &packs {
            let own = ix.packs[*p as usize];
            hold(&pace.meter).file = hex(&own.id);
            match read_disk(&store.pack_path(&own.id), &alive) {
                Ok((bytes, _)) => {
                    let n = bytes.len() as u64;
                    bytes_read.fetch_add(n, Ordering::Relaxed);
                    let _ = send.send((*p, bytes));
                    pace.tick(n, "read")?;
                }
                // the drive can't read a place of this pack: each block of it gets a look of its own
                Err(f) if f.code == "damaged" => {
                    hold(&lists).push(own.id);
                    for i in in_pack(&ix, &order, *p) {
                        pace.tick(0, "read")?;
                        if r.read(&ix, &ix.entries[i as usize]).is_err() {
                            hold(&found).push(ix.entries[i as usize]);
                        }
                    }
                    pace.tick(own.size, "read")?;
                }
                Err(f) => return Err(f),
            }
        }
        Ok(())
    });
    read?;
    let mut lists: HashSet<Uid> = lists.into_inner().unwrap_or_else(|e| e.into_inner()).into_iter().collect();
    lists.extend(marks.iter().filter(|m| m.1 == 0).map(|m| m.0));
    for id in &lists {
        rows.say("list", sys::show(&store.pack_path(id)).as_bytes(), "", "The start or the list of this pack is damaged. \"Repair\" writes the pack again.");
    }
    // a second read decides: a bad cable can give wrong bytes one time
    let mut broken = HashSet::new();
    let mut new_marks = marks.clone();
    new_marks.extend(lists.iter().map(|id| (*id, 0)));
    let mut damaged = marks.iter().filter(|m| m.1 != 0).count();
    for e in found.into_inner().unwrap_or_else(|e| e.into_inner()) {
        let pack = ix.packs[e.pack as usize].id;
        match r.read(&ix, &e) {
            Ok(_) => rows.say("weak", sys::show(&store.pack_path(&pack)).as_bytes(), "", "The drive gave wrong bytes one time. Check the cable and the health of this drive."),
            Err(f) if f.code == "damaged" => {
                damaged += 1;
                if ix.find(&e.id).is_some_and(|x| (x.pack, x.at) == (e.pack, e.at)) {
                    broken.insert(e.id);
                }
                new_marks.insert((pack, e.at));
            }
            Err(f) => return Err(f),
        }
    }

    // what each version needs
    let mut look = Look::new(&r, &ix, job, broken);
    let mut used = Bits::new(ix.entries.len());
    let mut missing: HashSet<Id> = HashSet::new();
    let (mut files, mut good) = (0u64, 0u64);
    for v in versions.iter().filter(|v| !v.bad) {
        pace.tick(0, "versions")?;
        let mut each = |id: &Id| match ix.at(id) {
            Some(i) => used.set(i),
            None => {
                missing.insert(*id);
            }
        };
        let notes = look.refs(&v.problems, &mut each)?;
        let whole = look.version(&v.root, &mut each, &mut |i, path| {
            files += 1;
            let what = if i.what == What::Folder { "folder" } else { "file" };
            rows.say(what, &path_text(path, v.sep()), &v.id, "This is damaged in the backup.");
            true
        })?;
        good += u64::from(whole && notes);
    }
    let marked = lock.is_some() && (new_marks == marks || store.write_marks(&new_marks).is_ok());
    let unused: u64 = ix.entries.iter().enumerate().filter(|(i, e)| !used.get(*i) && e.kind != kind::RECORD).map(|(_, e)| u64::from(e.len) + BLOCK_HEAD as u64).sum();
    rows.end();
    let result = match good == versions.len() as u64 {
        false => "damaged",
        // all files are good, but a repair has work
        true if lost > 0 || damaged > 0 || !ix.notes.is_empty() || !lists.is_empty() => "repair",
        true => "ok",
    };
    Ok(json!({"result": result, "versions": versions.len(), "versions_good": good, "packs": ix.packs.len(), "packs_read": packs.len(), "blocks": ix.entries.len(),
        "bytes": ix.packs.iter().map(|p| p.size).sum::<u64>(), "bytes_read": bytes_read.load(Ordering::Relaxed), "damaged_blocks": damaged, "missing_blocks": missing.len(), "files": files,
        "unused": unused, "marked": marked, "problems": rows.n, "seconds": started.elapsed().as_secs_f64()}))
}

// ---- prune

#[derive(Default, Debug, Clone, Copy, PartialEq)]
struct Keep {
    last: u64,
    days: u64,
    weeks: u64,
    months: u64,
    years: u64,
}
impl Keep {
    fn parse(v: &Value) -> Result<Keep, Fail> {
        let wrong = || Fail::protocol("keep is not valid.");
        let o: &Map<String, Value> = v.as_object().ok_or_else(wrong)?;
        let mut k = Keep::default();
        for (name, n) in o {
            let n = n.as_u64().ok_or_else(wrong)?;
            *match name.as_str() {
                "last" => &mut k.last,
                "days" => &mut k.days,
                "weeks" => &mut k.weeks,
                "months" => &mut k.months,
                "years" => &mut k.years,
                _ => return Err(wrong()),
            } = n;
        }
        // a rule that keeps nothing is a mistake, not a wish
        if k == Keep::default() { Err(Fail::protocol("keep has no number.")) } else { Ok(k) }
    }
}

/// What the rules know about a version. The newest one comes last.
#[derive(Clone, Debug)]
struct Old {
    /// The local date: year, month, day.
    date: (u32, u32, u32),
    complete: bool,
}

/// The number of the day, for the weeks (Howard Hinnant, days from civil).
fn day_number((y, m, d): (u32, u32, u32)) -> i64 {
    let y = i64::from(y) - i64::from(m <= 2);
    let (era, yoe) = (y.div_euclid(400), y.rem_euclid(400));
    let doy = (153 * ((i64::from(m) + 9) % 12) + 2) / 5 + i64::from(d) - 1;
    era * 146_097 + yoe * 365 + yoe / 4 - yoe / 100 + doy
}

/// Why each version stays. An empty list: it can go. The last good version is not a part of this: `prune` adds it.
fn choose(all: &[Old], k: Keep) -> Vec<Vec<&'static str>> {
    let mut why = vec![Vec::new(); all.len()];
    if let Some(w) = why.last_mut() {
        w.push("newest");
    }
    for i in (0..all.len()).rev().take(usize::try_from(k.last).unwrap_or(usize::MAX)) {
        why[i].push("last");
    }
    type Key = fn(&Old) -> i64;
    let groups: [(&'static str, u64, Key); 4] = [
        ("day", k.days, |o| day_number(o.date)),
        // a week starts on Monday
        ("week", k.weeks, |o| (day_number(o.date) + 2).div_euclid(7)),
        ("month", k.months, |o| i64::from(o.date.0) * 12 + i64::from(o.date.1)),
        ("year", k.years, |o| i64::from(o.date.0)),
    ];
    for (name, n, key) in groups {
        let mut seen: Vec<i64> = Vec::new();
        for i in (0..all.len()).rev() {
            let at = key(&all[i]);
            if seen.contains(&at) {
                continue;
            }
            if seen.len() as u64 >= n {
                break;
            }
            seen.push(at);
            // the newest one of the day that is complete is worth more than a newer one that is not
            let best = (0..=i).rev().take_while(|j| key(&all[*j]) == at).find(|j| all[*j].complete).unwrap_or(i);
            why[best].push(name);
        }
    }
    why
}

/// Reads the used blocks of some packs and writes them into new packs. The answer: the packs that have nothing more to give, and the blocks
/// that nobody can read. `loose`: a pack with such a block is also ready.
#[allow(clippy::too_many_arguments)]
fn repack(store: &Arc<Store>, r: &Reader, ix: &Index, packs: &[u32], wanted: &dyn Fn(usize) -> bool, loose: bool, pace: &Pace, job: &Job) -> Result<(Vec<u32>, HashSet<(Uid, u32)>), Fail> {
    if packs.is_empty() {
        return Ok(Default::default());
    }
    let (add, receive) = Adder::new(store.clone(), Arc::new(Index::default()), 3);
    let order = pack_order(ix);
    let (mut done, mut lost) = (Vec::new(), HashSet::new());
    std::thread::scope(|s| {
        let writer = s.spawn(|| add.writer(receive, &|| job.alive()));
        let mut copy = || -> Result<(), Fail> {
            for p in packs {
                let mut whole = true;
                for i in in_pack(ix, &order, *p).filter(|i| wanted(*i as usize)) {
                    let e = &ix.entries[i as usize];
                    match r.read(ix, e) {
                        Ok(data) => add.put(e.kind, e.id, &data)?,
                        Err(f) if f.code == "damaged" => {
                            lost.insert((ix.packs[*p as usize].id, e.at));
                            whole = loose;
                        }
                        Err(f) => return Err(f),
                    }
                    pace.tick(u64::from(e.len), "write")?;
                }
                if whole {
                    done.push(*p);
                }
            }
            add.finish()
        };
        let result = copy();
        if let Err(f) = &result {
            add.fail(f.clone());
        }
        add.close();
        writer.join().map_err(|_| Fail::new("engine", "The work failed inside Conqueror."))?;
        result
    })?;
    // the writer has read back each new pack. Only now the old ones can go
    add.failed().map_or(Ok(()), Err)?;
    job.alive()?;
    Ok((done, lost))
}

fn remove_packs(store: &Store, packs: impl Iterator<Item = PackInfo>) -> Result<(u64, u64), Fail> {
    let (mut n, mut bytes) = (0, 0);
    for p in packs {
        remove(&store.pack_path(&p.id)).map_err(|e| fail_of(&e, "write"))?;
        n += 1;
        bytes += p.size;
    }
    Ok((n, bytes))
}

pub fn prune(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["store", "store_id", "password", "keep", "versions", "name", "dry", "limit"])?;
    let started = Instant::now();
    let keep = job.args.get("keep").filter(|v| !v.is_null()).map(Keep::parse).transpose()?;
    let named: Option<Vec<&str>> = match job.args.get("versions") {
        None | Some(Value::Null) => None,
        Some(v) => Some(v.as_array().and_then(|a| a.iter().map(Value::as_str).collect()).ok_or_else(|| Fail::protocol("versions is not valid."))?),
    };
    if keep.is_some() == named.is_some() {
        return Err(Fail::protocol("A prune needs either keep or versions."));
    }
    let dry = job.args.get("dry").is_some_and(|v| v == true);
    let only = job.args.get("name").and_then(Value::as_str);
    let place = Place::of(job)?;
    let mut meter = Meter::new(job, job.num("limit", 0)?);
    let _turn = wait(copier, &place, job, &mut meter)?;
    let alive = || job.alive();
    let (store, _lock) = Store::open_to_change(&place, &copier.hooks, false, &alive)?;
    let store = Arc::new(store);
    meter.phase = "index";
    meter.say(true);
    let ix = Arc::new(Index::load(&store, true, false, &alive)?);
    let r = Reader::new(store.clone(), ix.clone());
    let versions = store.versions()?;
    if let Some(n) = named.iter().flatten().find(|n| !versions.iter().any(|v| v.id == **n)) {
        return Err(Fail::new("gone", format!("The version {n} is not in the backup.")));
    }
    let pace = Pace { meter: Mutex::new(meter) };
    let mut look = Look::new(&r, &ix, job, HashSet::new());

    // which versions stay, and why
    let mut why: Vec<Vec<&'static str>> = vec![Vec::new(); versions.len()];
    // two PCs can save to one store with jobs of the same name. Each one has its own versions, and a rule is only for this PC
    let mut groups: HashMap<(&str, &str), Vec<usize>> = HashMap::new();
    for (i, v) in versions.iter().enumerate() {
        if v.bad {
            // nobody knows what it needs. Only the user can remove it
            why[i].push("damaged");
        } else {
            groups.entry((v.name(), v.machine())).or_default().push(i);
        }
    }
    let here = sys::machine();
    for ((name, machine), list) in &groups {
        let old: Vec<Old> = list.iter().map(|i| Old { date: sys::local_date(versions[*i].made().div_euclid(1000)).unwrap_or((1970, 1, 1)), complete: versions[*i].complete() }).collect();
        match keep.filter(|_| only.is_none_or(|n| n == *name) && (machine.is_empty() || *machine == here)) {
            Some(k) => choose(&old, k).into_iter().zip(list).for_each(|(w, i)| why[*i] = w),
            None => list.iter().for_each(|i| why[*i].push("other")),
        }
        // the last version that is complete and has all of its blocks. Without one: the last one that has all of its blocks
        let mut good = None;
        for wants in [true, false] {
            for i in list.iter().rev().filter(|i| !wants || versions[**i].complete()) {
                pace.tick(0, "versions")?;
                if good.is_none() && look.version(&versions[*i].root, &mut |_| {}, &mut |_, _| false)? {
                    good = Some(*i);
                }
            }
        }
        match good {
            Some(i) => why[i].push("good"),
            // no version is good: each one can have the only copy of a file
            None => list.iter().for_each(|i| why[*i].push("good")),
        }
    }
    if let Some(n) = &named {
        for (i, v) in versions.iter().enumerate().filter(|(_, v)| n.contains(&v.id.as_str())) {
            why[i].retain(|w| *w == "good" && !v.bad);
        }
    }

    // the blocks that the other versions need
    let mut used = Bits::new(ix.entries.len());
    look.clean.clear();
    for (i, v) in versions.iter().enumerate().filter(|(i, _)| !why[*i].is_empty()) {
        pace.tick(0, "versions")?;
        let unknown = |v: &Version| Fail::new("damaged", format!("The version {} is damaged, so Conqueror can't know which blocks it needs. Nothing was removed. Repair the backup, or remove this version.", v.id));
        if v.bad {
            return Err(unknown(v));
        }
        look.blind.set(false);
        let mut each = |id: &Id| {
            if let Some(i) = ix.at(id) {
                used.set(i);
            }
        };
        look.refs(&v.problems, &mut each)?;
        // a file with a missing block is only this file. A list that can't be read hides what the version needs
        look.version(&v.root, &mut each, &mut |_, _| true)?;
        if look.blind.get() {
            return Err(unknown(&versions[i]));
        }
    }
    let kept: HashSet<&str> = versions.iter().enumerate().filter(|(i, _)| !why[*i].is_empty()).map(|(_, v)| v.id.as_str()).collect();
    // the records of the versions that go must go too: "Repair" would bring them back
    let mut old_record = HashSet::new();
    for (i, e) in ix.entries.iter().enumerate().filter(|(_, e)| e.kind == kind::RECORD) {
        match r.read(&ix, e) {
            Ok(b) if Version::of(&b).is_some_and(|v| kept.contains(v.id.as_str())) => used.set(i),
            Ok(_) => {
                old_record.insert(e.pack);
            }
            Err(f) if f.code == "damaged" => {}
            Err(f) => return Err(f),
        }
    }

    // the packs
    let mut need = vec![0u64; ix.packs.len()];
    for (i, e) in ix.entries.iter().enumerate().filter(|(i, _)| used.get(*i)) {
        let _ = i;
        need[e.pack as usize] += u64::from(e.len) + BLOCK_HEAD as u64;
    }
    let small = store.hooks.pack.unwrap_or(PACK) as u64 / 4;
    let is_small = |p: usize| need[p] > 0 && ix.packs[p].size < small;
    let many = [0, 1].map(|c| (0..need.len()).filter(|p| ix.packs[*p].class == c && is_small(*p)).count() >= 16);
    let marks = store.marks();
    let weak: HashSet<Uid> = marks.iter().map(|m| m.0).chain(ix.notes.iter().map(|n| n.0)).collect();
    let (mut empty, mut again) = (Vec::new(), Vec::new());
    for (p, info) in ix.packs.iter().enumerate() {
        let waste = info.size.saturating_sub(need[p]);
        if need[p] == 0 {
            empty.push(p as u32);
        } else if old_record.contains(&(p as u32)) || weak.contains(&info.id) || waste > info.size / 5 && waste > 64 << 10 || is_small(p) && many[usize::from(info.class == 1)] {
            again.push(p as u32);
        }
    }
    let size = |l: &[u32]| l.iter().map(|p| ix.packs[*p as usize].size).sum::<u64>();
    let before: u64 = ix.packs.iter().map(|p| p.size).sum();
    let estimate = (size(&empty) + size(&again)).saturating_sub(again.iter().map(|p| need[*p as usize]).sum());
    for (v, w) in versions.iter().zip(&why).rev() {
        let mut row = version_row(v);
        row["action"] = json!(if w.is_empty() { "delete" } else { "keep" });
        row["why"] = json!(w);
        job.row(row);
    }
    let deleted = versions.len() - kept.len();
    if dry {
        return Ok(json!({"dry": true, "kept": kept.len(), "deleted": deleted, "freed": estimate, "stored": before.saturating_sub(estimate), "packs_removed": empty.len() + again.len(), "written": again.iter().map(|p| need[*p as usize]).sum::<u64>(), "seconds": started.elapsed().as_secs_f64()}));
    }

    // from here on something goes. The files of the versions first: after a crash the store has blocks that nothing needs, and no version
    // without its blocks
    job.alive()?;
    for v in versions.iter().filter(|v| !kept.contains(v.id.as_str())) {
        remove(&store.version_path(&v.id)).map_err(|e| fail_of(&e, "write"))?;
    }
    sys::sync_folder(&store.dir.join("versions"));
    let info = |p: &u32| ix.packs[*p as usize];
    let (mut removed, mut freed) = remove_packs(&store, empty.iter().map(info))?;
    hold(&pace.meter).total = again.iter().map(|p| need[*p as usize]).sum();
    let (copied, lost) = repack(&store, &r, &ix, &again, &|i| used.get(i), false, &pace, job)?;
    drop(r);
    let (n, bytes) = remove_packs(&store, copied.iter().map(info))?;
    (removed, freed) = (removed + n, freed + bytes);
    // a damaged block of a pack that is away needs no mark
    let gone: HashSet<Uid> = empty.iter().chain(&copied).map(|p| ix.packs[*p as usize].id).collect();
    let left: HashSet<(Uid, u32)> = marks.union(&lost).filter(|m| !gone.contains(&m.0)).copied().collect();
    if left != marks {
        store.write_marks(&left)?;
    }
    store.remove_replaced()?;
    if removed > 0 || ix.fresh > 0 {
        join_index(&store)?;
    }
    let after: u64 = store.packs(false)?.values().sum();
    let written = after.saturating_sub(before - freed);
    Ok(json!({"dry": false, "kept": kept.len(), "deleted": deleted, "freed": before.saturating_sub(after), "stored": after, "packs_removed": removed, "written": written, "seconds": started.elapsed().as_secs_f64()}))
}

// ---- repair

pub fn repair(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["store", "store_id", "password"])?;
    let started = Instant::now();
    let place = Place::of(job)?;
    let mut meter = Meter::new(job, 0);
    let _turn = wait(copier, &place, job, &mut meter)?;
    let alive = || job.alive();
    let (store, _lock) = Store::open_to_change(&place, &copier.hooks, false, &alive)?;
    let store = Arc::new(store);
    let mut rows = Rows { job, n: 0 };
    meter.phase = "index";
    meter.say(true);
    let marks = store.marks();
    let sizes = store.packs(true)?;
    // the marks get a new look: a drive that was weak can be good again
    let mut still = HashSet::new();
    let mut bad: HashSet<Uid> = marks.iter().map(|m| m.0).filter(|p| sizes.contains_key(p)).collect();
    for id in &bad {
        let size = sizes[id];
        let (class, list, _) = match store.entries_of(id, size, 0) {
            Ok(l) => l,
            Err(f) if f.code == "damaged" => continue,
            Err(f) => return Err(f),
        };
        let one = Arc::new(Index { packs: vec![PackInfo { id: *id, class, size }], ..Default::default() });
        let r = Reader::new(store.clone(), one.clone());
        for e in list.iter().filter(|e| marks.contains(&(*id, e.at))) {
            alive()?;
            if r.read(&one, e).is_err() {
                still.insert((*id, e.at));
            }
        }
    }
    let ix = Arc::new(Index::without(&store, &still, false, true, &alive)?);
    let r = Reader::new(store.clone(), ix.clone());

    // the good blocks of a damaged pack go into a new pack, and the old file stays under another name until the next prune
    bad.extend(ix.notes.iter().map(|n| n.0));
    let packs: Vec<u32> = (0..ix.packs.len() as u32).filter(|p| bad.contains(&ix.packs[*p as usize].id)).collect();
    meter.total = ix.entries.iter().filter(|e| packs.contains(&e.pack)).map(|e| u64::from(e.len)).sum();
    let pace = Pace { meter: Mutex::new(meter) };
    let (copied, _) = repack(&store, &r, &ix, &packs, &|_| true, true, &pace, job)?;
    for p in &copied {
        let path = store.pack_path(&ix.packs[*p as usize].id);
        sys::rename(&path, &path.with_extension("bad"), false).map_err(|e| fail_of(&e, "write"))?;
        rows.say("pack", sys::show(&path).as_bytes(), "", "This pack was damaged. Its good blocks are in a new pack.");
    }
    drop((r, ix));
    store.write_marks(&HashSet::new())?;

    let ix = Arc::new(Index::load(&store, false, !copied.is_empty(), &alive)?);
    write_all(&store, &ix)?;
    let r = Reader::new(store.clone(), ix.clone());
    let versions = store.versions()?;
    let good: HashSet<&str> = versions.iter().filter(|v| !v.bad).map(|v| v.id.as_str()).collect();
    let mut look = Look::new(&r, &ix, job, HashSet::new());
    let (mut restored, mut seen) = (0u64, HashSet::new());
    for e in ix.entries.iter().filter(|e| e.kind == kind::RECORD) {
        let record = match r.read(&ix, e) {
            Ok(b) => b,
            Err(f) if f.code == "damaged" => continue,
            Err(f) => return Err(f),
        };
        let Some(v) = Version::of(&record).filter(|v| !good.contains(v.id.as_str()) && seen.insert(v.id.clone())) else { continue };
        // a version whose folders are away has nothing for the user
        if !look.version(&v.root, &mut |_| {}, &mut |i, _| i.what != What::Folder)? && look.list(&v.root)?.is_none() {
            continue;
        }
        remove(&store.version_path(&v.id)).map_err(|e| fail_of(&e, "write"))?;
        store.write_version(&v.id, &record)?;
        restored += 1;
        rows.say("version", b"", &v.id, "This version is in the list again.");
    }
    let lost: Vec<&Version> = versions.iter().filter(|v| v.bad && !seen.contains(&v.id)).collect();
    for v in &lost {
        rows.say("lost", b"", &v.id, "The packs don't have the record of this version, so it stays damaged.");
    }
    rows.end();
    Ok(json!({"packs": ix.packs.len(), "blocks": ix.entries.len(), "packs_repaired": copied.len(), "packs_damaged": ix.notes.len(), "damaged_blocks": still.len(), "versions": good.len() as u64 + restored,
        "versions_restored": restored, "versions_lost": lost.len(), "seconds": started.elapsed().as_secs_f64()}))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn olds(list: &[(u32, u32, u32, bool)]) -> Vec<Old> {
        list.iter().map(|(y, m, d, c)| Old { date: (*y, *m, *d), complete: *c }).collect()
    }
    fn stays(all: &[Old], k: Keep) -> Vec<usize> {
        choose(all, k).iter().enumerate().filter(|(_, w)| !w.is_empty()).map(|(i, _)| i).collect()
    }

    #[test]
    fn rules_for_the_age() {
        let all = olds(&[(2024, 12, 31, true), (2025, 1, 1, true), (2025, 1, 5, true), (2025, 1, 6, true), (2025, 1, 6, true), (2025, 1, 7, false)]);
        let k = Keep::default();
        assert_eq!(stays(&all, Keep { last: 1, ..k }), [5]);
        assert_eq!(stays(&all, Keep { last: 3, ..k }), [3, 4, 5]);
        assert_eq!(stays(&all, Keep { days: 2, ..k }), [4, 5]);
        assert_eq!(stays(&all, Keep { days: 3, ..k }), [2, 4, 5]);
        // the 6th is a Monday. The newest one of that week is not complete, so the one before it has the place, and the newest stays too
        assert_eq!(stays(&all, Keep { weeks: 1, ..k }), [4, 5]);
        assert_eq!(stays(&all, Keep { weeks: 2, ..k }), [2, 4, 5]);
        assert_eq!(stays(&all, Keep { months: 2, ..k }), [0, 4, 5]);
        assert_eq!(stays(&all, Keep { years: 9, ..k }), [0, 4, 5]);
        assert_eq!(stays(&all, Keep { last: u64::MAX, ..k }).len(), 6);
        assert!(stays(&[], Keep { last: 1, ..k }).is_empty());
        assert_eq!(day_number((1970, 1, 1)) - day_number((1969, 12, 31)), 1);
        assert_eq!(day_number((2024, 3, 1)) - day_number((2024, 2, 28)), 2);
    }

    #[test]
    fn a_rule_that_keeps_nothing_is_wrong() {
        for v in [json!({}), json!({"last": 0}), json!({"last": -1}), json!({"hours": 1}), json!([1]), json!({"days": "7"})] {
            assert!(Keep::parse(&v).is_err(), "{v}");
        }
        assert_eq!(Keep::parse(&json!({"days": 7, "years": 2})).unwrap(), Keep { days: 7, years: 2, ..Default::default() });
    }
}
