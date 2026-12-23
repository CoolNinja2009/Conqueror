//! `image_prune_plan` and `image_prune`: which images of a folder can go, and with which joins, so that no kept image loses an
//! earlier image that it needs. `decide` is the decision alone, without files. The run makes the new images first, and then removes
//! only files that the plan names, that are still the same, and that no image in the folder needs.
use std::collections::{HashMap, HashSet};
use std::path::{Path, PathBuf};

use serde_json::{json, Value};

use super::chain::{self, Join, MOST_CHAIN};
use super::cqimg::{self, part_path, CqImage, Digest, Head, Parent, Uuid};
use super::out::rename_new;
use super::{hex, protect};
use crate::job::{Fail, Job};

/// The exact content of an image.
pub type Id = (Uuid, Digest);

/// The rules of the caller. A rule with 0 is off. Without a rule, all images stay.
#[derive(Debug, Clone, Default)]
pub struct Keep {
    pub last: u64,
    pub days: u64,
    pub weeks: u64,
    pub months: u64,
    pub max_bytes: u64,
    /// The minutes from UTC to the time of the user.
    pub offset: i64,
    /// False: an image that a kept one needs stays, and no join comes.
    pub joins: bool,
    /// The time now (Unix ms). 0: not known.
    pub now: i64,
    /// The rules are for one job. Another PC can save to the same folder: with more than one source, a source without a good image is not
    /// the one of the job, and all of its images stay.
    pub own: bool,
}

/// One image as the decision sees it.
#[derive(Debug, Clone)]
pub struct Item {
    pub id: Id,
    pub parent: Option<Id>,
    pub stands: Vec<Id>,
    /// Images of one source have the same value.
    pub group: Uuid,
    pub time: i64,
    pub size: u64,
    pub verified: bool,
    /// A file that nobody can read completely names this image as its parent.
    pub pinned: bool,
    /// The last image that a check found good. Its time can be wrong.
    pub latest: bool,
    /// The user protects it.
    pub protected: bool,
}
impl Item {
    /// True when an image that names `id` can use this one.
    pub fn is(&self, id: &Id) -> bool {
        self.id == *id || self.stands.contains(id)
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Action {
    /// It stays, and the word tells why: a rule, "newest", "good", "protected", "future", "other" or "needed".
    Keep(&'static str),
    /// It stays as its own point in time, but in a new file that also has the blocks of the images before it.
    Join,
    Remove,
    /// An image that it needs is missing. It stays.
    Broken,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct JoinPlan {
    /// The image that stays.
    pub last: usize,
    /// The images before it that go into the new file, the newest first.
    pub with: Vec<usize>,
    pub parent: Option<usize>,
}

#[derive(Debug, Clone)]
pub struct Decision {
    pub actions: Vec<Action>,
    pub joins: Vec<JoinPlan>,
    /// An estimate: a joined image has at least the size of the largest of its images.
    pub bytes: u64,
    /// False: `max_bytes` is too small, so it had no effect.
    pub fits: bool,
}

struct Graph<'a> {
    items: &'a [Item],
    /// The image that has the earlier blocks.
    up: Vec<Option<usize>>,
    broken: Vec<bool>,
    /// Another image has its content and its place in the chain.
    replaced: Vec<bool>,
}

impl Graph<'_> {
    fn new(items: &[Item]) -> Graph<'_> {
        let mut exact: HashMap<Id, usize> = HashMap::new();
        let mut stands: HashMap<Id, Vec<usize>> = HashMap::new();
        for (i, x) in items.iter().enumerate() {
            exact.entry(x.id).or_insert(i);
            for s in x.stands.iter().filter(|s| **s != x.id) {
                stands.entry(*s).or_default().push(i);
            }
        }
        let lines = |replaced: &[bool]| -> (Vec<Option<usize>>, Vec<bool>) {
            // the joined image comes first, so the old one can go
            let find = |id: &Id| -> Option<usize> {
                let list = stands.get(id).map(Vec::as_slice).unwrap_or_default();
                list.iter().copied().find(|i| !replaced[*i]).or_else(|| exact.get(id).copied()).or_else(|| list.first().copied())
            };
            let up: Vec<Option<usize>> = items.iter().map(|x| x.parent.as_ref().and_then(find)).collect();
            let broken = (0..items.len())
                .map(|i| {
                    let mut at = i;
                    for _ in 0..MOST_CHAIN {
                        match (up[at], &items[at].parent) {
                            (Some(p), _) => at = p,
                            (None, Some(_)) => return true,
                            (None, None) => return false,
                        }
                    }
                    true
                })
                .collect();
            (up, broken)
        };
        let named: Vec<bool> = items.iter().map(|x| stands.contains_key(&x.id)).collect();
        let (_, broken) = lines(&named);
        // only an image that is complete, and that no other one stands for, can take the place of an old one. A protected image needs a
        // protected one.
        let good = |old: usize, new: usize| !broken[new] && !named[new] && (items[new].protected || !items[old].protected);
        let replaced: Vec<bool> = (0..items.len()).map(|i| stands.get(&items[i].id).is_some_and(|l| l.iter().any(|n| good(i, *n)))).collect();
        let (up, broken) = lines(&replaced);
        Graph { items, up, broken, replaced }
    }

    /// The time of each image for the order. An image is never older than the one before it, also when the clock of the PC was wrong.
    fn times(&self) -> Vec<(i64, usize)> {
        let mut list: Vec<Option<(i64, usize)>> = vec![None; self.items.len()];
        for i in 0..list.len() {
            let (mut line, mut at) = (Vec::new(), Some(i));
            while let Some(a) = at.filter(|a| list[*a].is_none() && line.len() < MOST_CHAIN) {
                line.push(a);
                at = self.up[a];
            }
            let mut before = at.and_then(|a| list[a]);
            for a in line.into_iter().rev() {
                let own = self.items[a].time;
                let t = before.map_or((own, 0), |b| if own > b.0 { (own, 0) } else { (b.0, b.1 + 1) });
                list[a] = Some(t);
                before = Some(t);
            }
        }
        list.into_iter().zip(self.items).map(|(t, x)| t.unwrap_or((x.time, 0))).collect()
    }

    /// The images that stay (true) and the joins for a set of kept images.
    fn plan(&self, kept: &[bool], joins: bool) -> (Vec<bool>, Vec<JoinPlan>) {
        let n = self.items.len();
        let mut stay = kept.to_vec();
        // the lines of kept images that go through each image that is not kept
        let mut lines: Vec<HashSet<usize>> = vec![HashSet::new(); n];
        loop {
            lines.iter_mut().for_each(HashSet::clear);
            let mut fresh = false;
            for i in (0..n).filter(|i| stay[*i]).collect::<Vec<_>>() {
                let mut below = i;
                while let Some(p) = self.up[below].filter(|p| !stay[*p]) {
                    if !lines[p].insert(below) {
                        break;
                    }
                    below = p;
                }
            }
            for i in 0..n {
                if !stay[i] && lines[i].len() > usize::from(joins) {
                    stay[i] = true;
                    fresh = true;
                }
            }
            if !fresh {
                break;
            }
        }
        let mut list = Vec::new();
        for i in (0..n).filter(|i| stay[*i] && !self.broken[*i]) {
            let (mut with, mut at) = (Vec::new(), i);
            while let Some(p) = self.up[at].filter(|p| !stay[*p]) {
                with.push(p);
                at = p;
            }
            if !with.is_empty() {
                list.push(JoinPlan { last: i, with, parent: self.up[at] });
            }
        }
        list.sort_by_key(|j| (self.items[j.last].time, self.items[j.last].id));
        (stay, list)
    }

    fn bytes(&self, stay: &[bool], joins: &[JoinPlan]) -> u64 {
        let own: u64 = stay.iter().zip(self.items).filter(|(s, _)| **s).map(|(_, x)| x.size).sum();
        joins.iter().map(|j| j.with.iter().map(|w| self.items[*w].size).max().unwrap_or(0).saturating_sub(self.items[j.last].size)).sum::<u64>() + own
    }
}

/// The day, the week (from Monday) and the month of a time, as numbers.
fn calendar(time: i64, offset: i64) -> (i64, i64, i64) {
    let day = time.saturating_add(offset.saturating_mul(60_000)).div_euclid(86_400_000);
    // the date of a day, from a year that starts in March
    let z = day + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z.rem_euclid(146_097);
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let m = (5 * doy + 2) / 153;
    (day, (day + 3).div_euclid(7), (era * 400 + yoe) * 12 + m)
}

pub fn decide(items: &[Item], keep: &Keep) -> Decision {
    let g = Graph::new(items);
    let n = items.len();
    let mut why: Vec<Option<&'static str>> = vec![None; n];
    // images that no rule touches: they need an image that is not there, or a damaged file needs them
    let mut fixed: Vec<bool> = (0..n).map(|i| g.broken[i] || items[i].pinned).collect();
    // with all images before them, as they are
    for i in (0..n).filter(|i| fixed[*i]).collect::<Vec<_>>() {
        let mut at = i;
        for _ in 0..n {
            let Some(p) = g.up[at] else { break };
            fixed[p] = true;
            at = p;
        }
    }
    let times = g.times();
    // a time that is not here yet is a fault of a clock: such an image stays, and it is not the newest one
    let future = |i: usize| keep.now > 0 && items[i].time > keep.now.saturating_add(86_400_000);
    let mut order: Vec<usize> = (0..n).filter(|i| !g.broken[*i] && !g.replaced[*i]).collect();
    for i in &order {
        if items[*i].protected {
            why[*i] = Some("protected");
        } else if items[*i].latest {
            why[*i] = Some("good");
        } else if future(*i) {
            why[*i] = Some("future");
        }
    }
    order.retain(|i| !future(*i));
    order.sort_by_key(|i| std::cmp::Reverse((times[*i], items[*i].id)));
    let mut groups: Vec<Uuid> = Vec::new();
    for i in &order {
        if !groups.contains(&items[*i].group) {
            groups.push(items[*i].group);
        }
    }
    let rules = keep.last > 0 || keep.days > 0 || keep.weeks > 0 || keep.months > 0;
    let many = groups.len() > 1;
    for group in groups {
        let list: Vec<usize> = order.iter().copied().filter(|i| items[*i].group == group).collect();
        // rule 14: the newest image, and the newest one that a check found good
        if let Some(i) = list.iter().find(|i| items[**i].verified) {
            why[*i].get_or_insert("good");
        }
        why[list[0]] = why[list[0]].filter(|w| *w == "protected").or(Some("newest"));
        let mut mark = |i: usize, word: &'static str| _ = why[i].get_or_insert(word);
        if keep.own && many && !list.iter().any(|i| items[*i].verified) {
            list.iter().for_each(|i| mark(*i, "other"));
        }
        if !rules {
            list.iter().for_each(|i| mark(*i, "no_rule"));
        }
        list.iter().take(usize::try_from(keep.last).unwrap_or(usize::MAX)).for_each(|i| mark(*i, "last"));
        // the newest image of each of the last days, weeks and months that have one
        type Period = fn((i64, i64, i64)) -> i64;
        let periods: [(u64, &'static str, Period); 3] = [(keep.days, "day", |c| c.0), (keep.weeks, "week", |c| c.1), (keep.months, "month", |c| c.2)];
        for (count, word, of) in periods {
            let (mut last, mut left) = (None, count);
            for i in &list {
                let p = of(calendar(items[*i].time, keep.offset));
                if left > 0 && last != Some(p) {
                    (last, left) = (Some(p), left - 1);
                    mark(*i, word);
                }
            }
        }
    }
    let kept_of = |why: &[Option<&str>]| -> Vec<bool> { (0..n).map(|i| fixed[i] || why[i].is_some()).collect() };
    let result = |why: &[Option<&'static str>]| {
        let (stay, joins) = g.plan(&kept_of(why), keep.joins);
        let bytes = g.bytes(&stay, &joins);
        (stay, joins, bytes)
    };
    let (mut stay, mut joins, mut bytes) = result(&why);
    let mut fits = true;
    if keep.max_bytes > 0 && bytes > keep.max_bytes {
        // the oldest one goes first. The last good image and the newest one never go.
        let mut fewer = why.clone();
        fits = false;
        for i in order.iter().rev().filter(|i| why[**i].is_some_and(|w| !["good", "newest", "protected"].contains(&w))) {
            fewer[*i] = None;
            let r = result(&fewer);
            if r.2 <= keep.max_bytes {
                (stay, joins, bytes) = r;
                why = fewer;
                fits = true;
                break;
            }
        }
    }
    let actions = (0..n)
        .map(|i| {
            if g.broken[i] {
                Action::Broken
            } else if joins.iter().any(|j| j.last == i) {
                Action::Join
            } else if stay[i] {
                Action::Keep(why[i].unwrap_or("needed"))
            } else {
                Action::Remove
            }
        })
        .collect();
    Decision { actions, joins, bytes, fits }
}

/// An image file of the folder with what the plan knows about it.
struct Found {
    path: PathBuf,
    protected: bool,
    head: Head,
    /// (length, time of the last change) of each file.
    files: Vec<(u64, Option<std::time::SystemTime>)>,
}

fn name_of(path: &Path) -> String {
    path.file_name().unwrap_or_default().to_string_lossy().into_owned()
}

fn state(path: &Path) -> std::io::Result<Vec<(u64, Option<std::time::SystemTime>)>> {
    cqimg::files(path).iter().map(|p| p.metadata().map(|m| (m.len(), m.modified().ok()))).collect()
}

/// The images of a folder, and the files that are not complete images.
struct Folder {
    images: Vec<Found>,
    /// (file, why, the parent that it names).
    other: Vec<(PathBuf, String, Option<Parent>)>,
}

impl Folder {
    fn read(job: &Job, folder: &Path) -> Result<Folder, Fail> {
        let mut f = Folder { images: Vec::new(), other: Vec::new() };
        let mut seen = HashSet::new();
        for path in chain::images(folder)? {
            job.alive()?;
            match (chain::head(&path), state(&path)) {
                (Ok(head), Ok(files)) => {
                    if seen.insert((head.uuid, head.digest)) {
                        f.images.push(Found { protected: protect::is_on(&path), path, head, files });
                    } else {
                        f.other.push((path, "This is a copy of another image in the folder.".into(), None));
                    }
                }
                (Err(e), _) => {
                    let parent = chain::start(&path).and_then(|s| s.parent);
                    f.other.push((path, e.text, parent));
                }
                (_, Err(e)) => f.other.push((path, e.to_string(), None)),
            }
        }
        // an image that a job makes now needs the image that it names. A file that a crash left counts for two days.
        for e in std::fs::read_dir(folder)? {
            let path = e?.path();
            let is_part = path.extension().is_some_and(|x| x.eq_ignore_ascii_case("part")) && chain::is_image(&path.with_extension(""));
            let new = |p: &Path| p.metadata().and_then(|m| m.modified()).is_ok_and(|t| t.elapsed().is_ok_and(|d| d.as_secs() < 2 * 86_400) || t.elapsed().is_err());
            if is_part && new(&path) {
                let parent = chain::start(&path).and_then(|s| s.parent);
                f.other.push((path, "This image is not complete. A job can be writing it now.".into(), parent));
            }
        }
        Ok(f)
    }

    fn items(&self, r: &Request) -> Vec<Item> {
        let (verified, one_source) = (&r.verified, r.one_source);
        let parents: Vec<&Parent> = self.other.iter().filter_map(|o| o.2.as_ref()).collect();
        let good = |h: &Head| verified.contains(&hex(&h.uuid)) || h.stands.iter().any(|s| verified.contains(&hex(&s.0)));
        let latest = |h: &Head| r.latest.as_ref().is_some_and(|l| *l == hex(&h.uuid) || h.stands.iter().any(|s| *l == hex(&s.0)));
        self.images
            .iter()
            .map(|f| {
                let h = &f.head;
                let group = match (one_source, h.source) {
                    (_, s) if s != [0; 16] => s,
                    (true, _) => [0; 16],
                    // the disk has no serial number: only one chain is sure to be from one disk
                    _ => h.chain,
                };
                Item {
                    id: (h.uuid, h.digest),
                    parent: h.parent.as_ref().map(|p| (p.uuid, p.digest)),
                    stands: h.stands.clone(),
                    group,
                    time: h.time,
                    size: h.file_size,
                    verified: good(h),
                    pinned: parents.iter().any(|p| h.is(p)),
                    latest: latest(h),
                    protected: f.protected,
                }
            })
            .collect()
    }

    /// True when each image that names a parent still finds it without the image `gone`, and each kept point in time is there.
    fn safe_without(&self, gone: usize, kept: &[Id]) -> bool {
        let x = &self.images[gone].head;
        let others = || self.images.iter().enumerate().filter(|(i, _)| *i != gone).map(|(_, f)| &f.head);
        let parents = others().filter_map(|h| h.parent.as_ref()).chain(self.other.iter().filter_map(|o| o.2.as_ref()));
        let orphan = parents.into_iter().any(|p| x.is(p) && !others().any(|o| o.is(p)));
        !orphan && kept.iter().all(|id| others().any(|o| (o.uuid, o.digest) == *id || o.stands.contains(id)))
    }
}

pub struct Request<'a> {
    pub folder: &'a Path,
    pub keep: Keep,
    /// The UUIDs of the images that a check found good.
    pub verified: HashSet<String>,
    /// The one that a check found good last.
    pub latest: Option<String>,
    pub one_source: bool,
}

struct Plan {
    folder: Folder,
    items: Vec<Item>,
    decision: Decision,
    digest: String,
}

fn make(job: &Job, r: &Request) -> Result<Plan, Fail> {
    let folder = Folder::read(job, r.folder)?;
    let items = folder.items(r);
    let decision = decide(&items, &r.keep);
    let files: Vec<Value> = folder
        .images
        .iter()
        .zip(&items)
        .zip(&decision.actions)
        .map(|((f, i), a)| {
            let changed: Vec<Value> = f.files.iter().map(|(n, t)| json!([n, t.and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok()).map(|d| d.as_nanos().to_string())])).collect();
            json!([name_of(&f.path), hex(&i.id.0), hex(&i.id.1), changed, format!("{a:?}"), f.protected])
        })
        .collect();
    let joins: Vec<Value> = decision.joins.iter().map(|j| json!([j.last, j.with, j.parent])).collect();
    let all = json!(["cqimg prune v1", r.folder.to_string_lossy(), format!("{:?}", Keep { now: 0, ..r.keep.clone() }), files, joins]);
    let digest = blake3::hash(all.to_string().as_bytes()).to_hex().to_string();
    Ok(Plan { folder, items, decision, digest })
}

fn short(path: &Path) -> String {
    name_of(path).chars().take(255).collect()
}

/// The plan as rows and an answer. It changes nothing.
pub fn plan(job: &Job, r: &Request) -> Result<Value, Fail> {
    let p = make(job, r)?;
    let (mut remove, mut before) = (0u64, 0u64);
    for ((f, i), a) in p.folder.images.iter().zip(&p.items).zip(&p.decision.actions) {
        let (action, why) = match a {
            Action::Keep(w) => ("keep", *w),
            Action::Join => ("join", ""),
            Action::Remove => ("remove", ""),
            Action::Broken => ("broken", ""),
        };
        before += i.size;
        remove += u64::from(*a == Action::Remove);
        // the names of the images that go into the new file, the oldest first
        let with: Option<Vec<String>> = p.decision.joins.iter().find(|j| p.folder.images[j.last].path == f.path).map(|j| j.with.iter().rev().take(MOST_CHAIN).map(|w| hex(&p.items[*w].id.0)).collect());
        job.row(json!({
            "file": short(&f.path), "uuid": hex(&i.id.0), "time": i.time, "size": i.size, "parts": f.head.parts, "encrypted": f.head.encrypted, "verified": i.verified,
            "parent": i.parent.map(|p| hex(&p.0)), "source": hex(&i.group), "action": action, "why": why, "with": with,
        }));
    }
    for (path, text, _) in &p.folder.other {
        job.row(json!({"file": short(path), "action": "ignored", "text": text.chars().take(500).collect::<String>()}));
    }
    Ok(json!({
        "plan": p.digest, "images": p.items.len(), "remove": remove, "joins": p.decision.joins.len(), "before": before, "after": p.decision.bytes, "fits": p.decision.fits,
    }))
}

/// A free name for a joined image next to the old one.
fn new_name(old: &Path) -> Result<PathBuf, Fail> {
    let stem = old.file_stem().unwrap_or_default().to_os_string();
    for n in 1..1000 {
        let mut name = stem.clone();
        name.push(if n == 1 { ".joined.cqimg".to_string() } else { format!(".joined-{n}.cqimg") });
        let p = old.with_file_name(name);
        if p.symlink_metadata().is_err() && super::out::part_of(&p).symlink_metadata().is_err() {
            return Ok(p);
        }
    }
    Err(Fail::new("exists", "The folder has too many joined images."))
}

/// Removes the files of an image. The first file goes last, so a part of an image never looks like nothing.
fn remove(f: &Found) -> Result<(), Fail> {
    let changed = || Fail::new("changed", format!("The image \"{}\" changed since the plan, so it stays.", short(&f.path)));
    // the protection of Conqueror changes no content and no time
    let again = chain::head(&f.path)?;
    if (again.uuid, again.digest) != (f.head.uuid, f.head.digest) || state(&f.path)? != f.files {
        return Err(changed());
    }
    let on = protect::is_on(&f.path);
    if on != f.protected {
        return Err(changed());
    }
    if on {
        protect::set(&f.path, false)?;
    }
    for p in cqimg::files(&f.path).iter().rev() {
        if let Err(e) = std::fs::remove_file(p) {
            if on {
                let _ = protect::set(&f.path, true);
            }
            return Err(e.into());
        }
    }
    Ok(())
}

/// Does a plan. `digest` is the value of `image_prune_plan` with the same request.
pub fn run(job: &Job, r: &Request, digest: &str, password: Option<&str>, paused: &(dyn Fn() -> bool + Sync)) -> Result<Value, Fail> {
    let p = make(job, r)?;
    if p.digest != digest {
        return Err(Fail::new("changed", "The images or the rules changed since the plan. Make a new plan."));
    }
    // all chains open before the first change: a wrong password or a damaged index ends the job here
    for j in &p.decision.joins {
        job.alive()?;
        CqImage::open(&p.folder.images[j.last].path, password, false)?;
    }
    let of = |i: usize| p.items[i].id;
    let going: HashSet<Id> = (0..p.items.len()).filter(|i| matches!(p.decision.actions[*i], Action::Remove | Action::Join)).map(of).collect();
    let kept: Vec<Id> = (0..p.items.len()).filter(|i| p.decision.actions[*i] != Action::Remove).map(of).collect();
    let (mut removed, mut joined, mut freed, mut left) = (0u64, 0u64, 0u64, HashSet::new());
    // removes what no image needs now
    let mut clear = |job: &Job, left: &mut HashSet<Id>| -> Result<(), Fail> {
        loop {
            job.alive()?;
            let now = Folder::read(job, r.folder)?;
            let mut list: Vec<usize> = (0..now.images.len()).filter(|i| going.contains(&(now.images[*i].head.uuid, now.images[*i].head.digest))).collect();
            // the newest first, so no image loses its parent before it goes
            list.sort_by_key(|i| std::cmp::Reverse((now.images[*i].head.time, now.images[*i].head.uuid)));
            let next = list.into_iter().find(|i| !left.contains(&(now.images[*i].head.uuid, now.images[*i].head.digest)) && now.safe_without(*i, &kept));
            let Some(i) = next else { return Ok(()) };
            let id = (now.images[i].head.uuid, now.images[i].head.digest);
            // the file of the plan, not the one that is there now
            let Some(f) = p.folder.images.iter().find(|f| (f.head.uuid, f.head.digest) == id && f.path == now.images[i].path) else {
                left.insert(id);
                continue;
            };
            match remove(f) {
                Ok(()) => {
                    removed += 1;
                    freed += f.head.file_size;
                    job.row(json!({"file": short(&f.path), "action": "removed", "size": f.head.file_size}));
                }
                Err(e) => {
                    left.insert(id);
                    job.row(json!({"file": short(&f.path), "action": "left", "code": e.code, "text": e.text}));
                }
            }
        }
    };
    clear(job, &mut left)?;
    for j in &p.decision.joins {
        job.alive()?;
        let old = &p.folder.images[j.last];
        let image = CqImage::open(&old.path, password, false)?;
        // the chain on the disk now: the images of the plan are its first ones
        let names: Vec<Id> = image.chain().map(|(_, h)| (h.uuid, h.digest)).collect();
        let want: Vec<Id> = std::iter::once(j.last).chain(j.with.iter().copied()).map(of).collect();
        if !names.starts_with(&want) {
            return Err(Fail::new("changed", "The images changed since the plan. Make a new plan."));
        }
        let target = new_name(&old.path)?;
        let part_size = if old.files.len() > 1 { old.files[0].0 } else { 0 };
        let made = Join { image: &image, count: want.len(), target: &target, password, part_size }.run(job, paused)?;
        drop(image);
        joined += 1;
        if protect::is_on(&old.path) {
            protect::set(&target, true)?;
        }
        job.row(json!({"file": short(&old.path), "action": "joined", "size": made.file_size, "uuid": hex(&made.uuid)}));
        clear(job, &mut left)?;
        // the new file gets the old name when that is free
        if old.path.symlink_metadata().is_err() {
            take_name(&target, &old.path, made.parts);
        }
    }
    let names = |list: &HashSet<Id>| -> Vec<String> { p.folder.images.iter().filter(|f| list.contains(&(f.head.uuid, f.head.digest))).map(|f| short(&f.path)).take(100).collect() };
    Ok(json!({"removed": removed, "joined": joined, "freed": freed, "left": names(&left)}))
}

/// Renames all files of an image, or none.
fn take_name(from: &Path, to: &Path, parts: u32) {
    let on = protect::is_on(from);
    if on && protect::set(from, false).is_err() {
        return;
    }
    let mut last = to;
    for n in 1..=parts {
        if rename_new(&part_path(from, n), &part_path(to, n)).is_err() {
            for m in 1..n {
                let _ = rename_new(&part_path(to, m), &part_path(from, m));
            }
            last = from;
            break;
        }
    }
    if on {
        let _ = protect::set(last, true);
    }
}
