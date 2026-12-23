//! The reads of a store: its versions, their files, and what is different between them. They take no lock and write nothing, so they work
//! on a drive that is read-only and at the same time as a run.
use std::sync::Arc;

use serde_json::{json, Value};

use super::format::shown;
use super::store::{Index, Place, Reader, Store, Version};
use super::tree::{at_path, path_of, path_text, put_path, Item, Listing, Walk, What};
use super::Opened;
use crate::copy::util::clip;
use crate::copy::Copier;
use crate::job::{Fail, Job};
use crate::sys::copy as sys;

/// Opens the store of a request. The last one stays open, because its index can be large.
pub fn reader(copier: &Copier, job: &Job) -> Result<Arc<Reader>, Fail> {
    let place = Place::of(job)?;
    let mut opened = super::add::hold(&copier.opened);
    if let Some(o) = opened.as_ref().filter(|o| o.dir == place.dir && o.password == place.password && place.id.as_ref().is_none_or(|i| *i == crate::image::hex(&o.reader.store.head.store))) {
        if o.reader.store.index_files().is_ok_and(|f| !f.is_empty() && f == o.reader.index().files) {
            return Ok(o.reader.clone());
        }
    }
    *opened = None;
    let store = Arc::new(Store::open(&place, &copier.hooks)?);
    let index = Arc::new(Index::load(&store, false, false, &|| job.alive())?);
    let reader = Arc::new(Reader::new(store, index));
    *opened = Some(Opened { dir: place.dir, password: place.password, reader: reader.clone() });
    Ok(reader)
}

/// `backup_close`: Conqueror does not need the store any more. The memory and the password go.
pub fn close(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&[])?;
    *super::add::hold(&copier.opened) = None;
    Ok(json!({}))
}

pub(super) fn ms(ns: i64) -> i64 {
    ns.div_euclid(1_000_000)
}

/// The part of a long list that a request wants.
struct Page {
    from: u64,
    count: u64,
    at: u64,
}
impl Page {
    fn of(job: &Job) -> Result<Page, Fail> {
        let count = job.num("count", 1000)?;
        if count > 1000 {
            return Err(Fail::protocol("At most 1000 items come at one time."));
        }
        Ok(Page { from: job.num("from", 0)?, count, at: 0 })
    }
    /// Counts one item. True: the request wants it.
    fn wants(&mut self) -> bool {
        self.at += 1;
        self.at > self.from && self.at - self.from <= self.count
    }
}

pub fn version_row(v: &Version) -> Value {
    if v.bad {
        return json!({"version": v.id, "n": v.n, "damaged": true, "complete": false});
    }
    let mut row = v.meta.clone();
    if let Some(o) = row.as_object_mut() {
        for k in ["v", "id"] {
            o.remove(k);
        }
        let count = o.get("sources").and_then(Value::as_array).map_or(0, Vec::len);
        o.insert("source_count".into(), json!(count));
        o.insert("version".into(), json!(v.id));
        o.insert("damaged".into(), json!(false));
        // the lists are for a look only
        for k in ["sources", "filters"] {
            if let Some(x) = o.get_mut(k) {
                if x.to_string().len() > 16_000 {
                    *x = if k == "sources" { x.as_array_mut().map_or(Value::Null, |a| { a.truncate(5); clip(json!(a)) }) } else { json!({"long": true}) };
                }
            }
        }
    }
    clip(row)
}

pub fn list(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["store", "store_id", "password", "name"])?;
    // the list needs no index
    let store = Store::open(&Place::of(job)?, &copier.hooks)?;
    let name = job.args.get("name").and_then(Value::as_str);
    let all = store.versions()?;
    let mut count = 0;
    for v in all.iter().rev().filter(|v| name.is_none_or(|n| v.bad || v.name() == n)) {
        job.alive()?;
        job.row(version_row(v));
        count += 1;
    }
    let packs = store.packs(false)?;
    let free = sys::volume(&store.dir).map_or(0, |v| v.free);
    Ok(json!({"store_id": crate::image::hex(&store.head.store), "count": count, "encrypted": store.head.encrypted, "made": store.head.made, "packs": packs.len(), "stored": packs.values().sum::<u64>(), "free": free}))
}

pub(super) fn item_row(i: &Item) -> Value {
    let hash = if i.what == What::File { crate::image::hex(&i.hash) } else { String::new() };
    let mut row = json!({"kind": i.what.name(), "size": i.size, "count": i.count, "time": ms(i.mtime), "born": ms(i.born), "attributes": i.attrs, "hash": hash, "streams": i.extras.len()});
    if i.what == What::Link {
        row["target"] = json!(link_text(&i.link));
    }
    row
}

/// Where a link goes, for a person: the print name of the data of Windows, or the text of Linux.
fn link_text(d: &[u8]) -> String {
    let n = |at: usize| d.get(at..at + 2).map_or(0, |b| usize::from(u16::from_le_bytes([b[0], b[1]])));
    // the first byte is the mark of a folder
    let base = match d.get(1..5) {
        Some([0x0C, 0, 0, 0xA0]) => 21,
        Some([0x03, 0, 0, 0xA0]) => 17,
        _ => return clip(json!(shown(d))).as_str().unwrap_or("").to_string(),
    };
    let part = |off: usize, len: usize| d.get(base + n(off)..base + n(off) + n(len)).map(|t| String::from_utf16_lossy(&t.as_chunks::<2>().0.iter().map(|c| u16::from_le_bytes(*c)).collect::<Vec<_>>())).unwrap_or_default();
    let print = part(13, 15);
    clip(json!(if print.is_empty() { part(9, 11) } else { print })).as_str().unwrap_or("").to_string()
}

/// The items of one folder of a version. Without a path: the sources.
pub fn browse(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["store", "store_id", "password", "version", "path", "from", "count"])?;
    let mut page = Page::of(job)?;
    let r = reader(copier, job)?;
    let v = r.store.version(job.text("version")?)?;
    let path = job.args.get("path").filter(|p| !p.is_null()).map_or(Ok(Vec::new()), path_of)?;
    let (refs, at, mut done) = if path.is_empty() {
        (v.root.clone(), Vec::new(), json!({}))
    } else {
        let (item, at) = at_path(&r, &v.root, v.windows(), &path)?.ok_or_else(|| Fail::new("gone", "This is not in the version."))?;
        if item.what != What::Folder {
            return Err(Fail::protocol("This is not a folder."));
        }
        (item.data.clone(), at, item_row(&item))
    };
    let mut list = Listing::open(&r, &refs)?;
    while let Some(i) = list.next(&r)? {
        job.alive()?;
        if !page.wants() {
            continue;
        }
        let mut row = item_row(&i);
        let mut path = at.clone();
        path.push(i.name.clone());
        put_path(&mut row, "path", &path_text(&path, v.sep()));
        row["name"] = clip(json!(shown(&i.name)));
        job.row(row);
    }
    done["total"] = json!(page.at);
    put_path(&mut done, "path", &path_text(&at, v.sep()));
    Ok(done)
}

/// The versions in which a file (or a folder) is not the one of the version before.
pub fn versions(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["store", "store_id", "password", "path", "name"])?;
    let path = path_of(job.args.get("path").unwrap_or(&Value::Null))?;
    let r = reader(copier, job)?;
    let name = job.args.get("name").and_then(Value::as_str);
    let all = r.store.versions()?;
    let mut last: Option<Option<Item>> = None;
    let (mut rows, mut unread) = (Vec::new(), 0u64);
    for v in all.iter().filter(|v| name.is_none_or(|n| v.bad || v.name() == n)) {
        job.alive()?;
        if v.bad {
            unread += 1;
            continue;
        }
        let now = match at_path(&r, &v.root, v.windows(), &path) {
            Ok(x) => x,
            Err(f) if f.code == "damaged" => {
                unread += 1;
                continue;
            }
            Err(f) => return Err(f),
        };
        // a version of other sources says nothing about this file
        let covered = now.is_some() || covers(&r, v, &path)?;
        if !covered {
            continue;
        }
        let state = match (&last, &now) {
            (None | Some(None), Some(_)) => "new",
            (Some(Some(a)), Some((b, _))) if !a.same_bytes(b) || a.mtime != b.mtime => "changed",
            (Some(Some(_)), None) => "deleted",
            _ => continue,
        };
        let mut row = now.as_ref().map_or(json!({}), |n| item_row(&n.0));
        put_path(&mut row, "path", &now.as_ref().map_or_else(|| path.clone(), |n| path_text(&n.1, v.sep())));
        for (k, x) in [("version", json!(v.id)), ("made", json!(v.made())), ("complete", json!(v.complete())), ("state", json!(state)), ("name", json!(v.name()))] {
            row[k] = x;
        }
        rows.push(row);
        last = Some(now.map(|n| n.0));
    }
    let count = rows.len();
    // the newest one first
    rows.into_iter().rev().for_each(|row| job.row(row));
    Ok(json!({"count": count, "unread": unread}))
}

/// One of the sources of the version is the start of this path.
fn covers(r: &Reader, v: &Version, path: &[u8]) -> Result<bool, Fail> {
    let mut list = Listing::open(r, &v.root)?;
    let fold = |b: &[u8]| -> String { if v.windows() { shown(b).to_uppercase().replace('/', "\\") } else { shown(b) } };
    let (path, sep) = (fold(path), char::from(v.sep()));
    while let Some(s) = list.next(r)? {
        let s = fold(&s.name);
        let s = s.trim_end_matches(sep);
        if path.strip_prefix(s).is_some_and(|rest| rest.is_empty() || rest.starts_with(sep)) {
            return Ok(true);
        }
    }
    Ok(false)
}

/// The problems of a run.
pub fn problems(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["store", "store_id", "password", "version", "from", "count"])?;
    let mut page = Page::of(job)?;
    let r = reader(copier, job)?;
    let v = r.store.version(job.text("version")?)?;
    for id in r.ids(&v.problems)? {
        job.alive()?;
        for line in r.get(&id)?.split(|c| *c == b'\n').filter(|l| !l.is_empty()) {
            if page.wants() {
                let row: Value = serde_json::from_slice(line).ok().filter(Value::is_object).ok_or_else(|| super::format::damaged("the list of the problems is wrong"))?;
                job.row(row);
            }
        }
    }
    Ok(json!({"total": page.at}))
}

/// What is different from version `a` to version `b`.
pub fn diff(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["store", "store_id", "password", "a", "b", "from", "count"])?;
    let page = Page::of(job)?;
    let r = reader(copier, job)?;
    let (a, b) = (r.store.version(job.text("a")?)?, r.store.version(job.text("b")?)?);
    let mut d = Diff { job, r: &r, page, sep: b.sep(), new: 0, changed: 0, deleted: 0, touched: 0, bytes: 0 };
    // pairs of folders with one path. A folder with equal blocks has no difference
    let mut stack: Vec<(Listing, Listing, Vec<Vec<u8>>)> = Vec::new();
    if a.root != b.root {
        stack.push((Listing::open(&r, &a.root)?, Listing::open(&r, &b.root)?, Vec::new()));
    }
    let mut heads: Vec<(Option<Item>, Option<Item>)> = vec![(None, None)];
    let mut ends: Vec<(bool, bool)> = vec![(false, false)];
    while let Some((la, lb, path)) = stack.last_mut() {
        job.alive()?;
        let (Some(h), Some(e)) = (heads.last_mut(), ends.last_mut()) else { break };
        if h.0.is_none() && !e.0 {
            h.0 = la.next(&r)?;
            e.0 = h.0.is_none();
        }
        if h.1.is_none() && !e.1 {
            h.1 = lb.next(&r)?;
            e.1 = h.1.is_none();
        }
        let order = match (&h.0, &h.1) {
            (None, None) => {
                stack.pop();
                heads.pop();
                ends.pop();
                continue;
            }
            (Some(_), None) => std::cmp::Ordering::Less,
            (None, Some(_)) => std::cmp::Ordering::Greater,
            (Some(x), Some(y)) => x.name.cmp(&y.name),
        };
        let x = if order.is_le() { h.0.take() } else { None };
        let y = if order.is_ge() { h.1.take() } else { None };
        let mut path = path.clone();
        path.push(x.as_ref().or(y.as_ref()).map(|i| i.name.clone()).unwrap_or_default());
        match (x, y) {
            (Some(x), Some(y)) if x.what == What::Folder && y.what == What::Folder => {
                let (mut p, mut q) = (x.clone(), y.clone());
                // the times of a folder change with each file in it: that is no news
                (p.mtime, p.size, p.count) = (0, 0, 0);
                (q.mtime, q.size, q.count) = (0, 0, 0);
                (p.data, q.data) = Default::default();
                if !p.same_all(&q) {
                    d.say("attributes", &path, Some(&x), Some(&y));
                }
                if x.data != y.data {
                    stack.push((Listing::open(&r, &x.data)?, Listing::open(&r, &y.data)?, path));
                    heads.push((None, None));
                    ends.push((false, false));
                }
            }
            (Some(x), Some(y)) if x.what == y.what => {
                if !x.same_bytes(&y) {
                    d.say("changed", &path, Some(&x), Some(&y));
                } else if !x.same_all(&y) {
                    d.say("attributes", &path, Some(&x), Some(&y));
                }
            }
            // another kind of item: the old one went, and a new one came
            (x, y) => {
                if let Some(x) = x {
                    d.tree("deleted", x, path.clone())?;
                }
                if let Some(y) = y {
                    d.tree("new", y, path)?;
                }
            }
        }
    }
    Ok(json!({"total": d.page.at, "new": d.new, "changed": d.changed, "deleted": d.deleted, "attributes": d.touched, "bytes": d.bytes}))
}

struct Diff<'a> {
    job: &'a Job,
    r: &'a Reader,
    page: Page,
    sep: u8,
    new: u64,
    changed: u64,
    deleted: u64,
    touched: u64,
    bytes: u64,
}
impl Diff<'_> {
    fn say(&mut self, state: &str, path: &[Vec<u8>], a: Option<&Item>, b: Option<&Item>) {
        match state {
            "new" => self.new += 1,
            "changed" => self.changed += 1,
            "deleted" => self.deleted += 1,
            _ => self.touched += 1,
        }
        if let Some(b) = b.filter(|b| state != "attributes" && b.what == What::File) {
            self.bytes += b.size;
        }
        if self.page.wants() {
            let one = b.or(a);
            let mut row = json!({"state": state, "kind": one.map_or("", |i| i.what.name()), "size": b.map(|i| i.size), "time": b.map(|i| ms(i.mtime)), "size_before": a.map(|i| i.size), "time_before": a.map(|i| ms(i.mtime))});
            put_path(&mut row, "path", &path_text(path, self.sep));
            self.job.row(row);
        }
    }
    /// An item that only one of the versions has, with all that is in it.
    fn tree(&mut self, state: &str, top: Item, path: Vec<Vec<u8>>) -> Result<(), Fail> {
        let say = |d: &mut Diff, i: &Item, path: &[Vec<u8>]| if state == "new" { d.say(state, path, None, Some(i)) } else { d.say(state, path, Some(i), None) };
        say(self, &top, &path);
        if top.what == What::Folder {
            let mut walk = Walk::new(self.r, &top.data, path)?;
            while let Some((i, path)) = walk.next(|_| true)? {
                self.job.alive()?;
                say(self, &i, &path);
            }
        }
        Ok(())
    }
}
