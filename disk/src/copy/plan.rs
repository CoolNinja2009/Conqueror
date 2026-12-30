//! `copy_plan`: reads the sources and the targets, and decides for each item and each target what the run does. It changes nothing
//! outside the jobs folder.
use std::collections::{HashMap, HashSet};
use std::ffi::OsString;
use std::path::{Path, PathBuf};

use serde_json::{json, Value};

use super::card;
use super::hash::same_content;
use super::request::{Conflict, Mode, Request};
use super::store::{Action, Dest, Item, What};
use super::util::*;
use super::{Copier, Hooks};
use crate::job::{Fail, Job};
use crate::sys::copy::{self as sys, Info, Kind, Volume};

const PROBLEMS: usize = 200;
const DEEP: usize = 200;

/// One target of the request.
pub struct Target {
    pub root: PathBuf,
    pub volume: Volume,
}

/// The volume of a folder that can still be missing: the one of the nearest folder that is there.
pub fn target_of(path: PathBuf, hooks: &Hooks) -> Result<Target, Fail> {
    let mut at = path.as_path();
    loop {
        match std::fs::metadata(at) {
            Ok(m) if m.is_dir() => break,
            Ok(_) => return Err(Fail::new("changed", "A file is where the target folder must be.")),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => at = at.parent().ok_or_else(|| fail("gone"))?,
            Err(e) => return Err(fail_of(&e, "read")),
        }
    }
    let mut volume = sys::volume(at).map_err(|e| fail_of(&e, "read"))?;
    if let Some(f) = &hooks.volume {
        f(&path, &mut volume);
    }
    Ok(Target { root: path, volume })
}

/// The files and folders that a source tree gives, before the targets count.
struct Entry {
    /// The folder of it in `entries`.
    parent: Option<usize>,
    what: What,
    path: PathBuf,
    name: String,
    info: Option<Info>,
    /// Why this item can't be copied.
    code: Option<&'static str>,
}

struct Planner<'a> {
    job: &'a Job,
    req: &'a Request,
    entries: Vec<Entry>,
    seen: HashSet<(u64, u64)>,
    problems: usize,
    errors: u64,
    blocked: bool,
    /// A source is missing, so a mirror can't know what is only in the target.
    partial: bool,
}

impl Planner<'_> {
    fn problem(&mut self, problem: &str, level: &str, path: &str, text: &str) {
        self.problems += 1;
        if level == "error" {
            self.errors += 1;
        }
        if self.problems <= PROBLEMS {
            self.job.row(clip(json!({"problem": problem, "level": level, "path": path, "text": text})));
        }
    }
    /// A problem that stops the whole plan.
    fn block(&mut self, problem: &str, path: &str, text: &str) {
        self.blocked = true;
        self.problem(problem, "error", path, text);
    }

    fn add(&mut self, parent: Option<usize>, what: What, path: PathBuf, name: String, info: Option<Info>, code: Option<&'static str>) -> usize {
        if let Some(c) = code {
            let shown = sys::show(&path);
            self.problem(c, "error", &shown, &text_of(c, "read", &std::io::Error::other("it is not a file")));
        }
        self.entries.push(Entry { parent, what, path, name, info, code });
        self.entries.len() - 1
    }

    /// The items below a folder. `rel`: its path below the source.
    fn walk(&mut self, folder: usize, rel: &str, depth: usize) -> Result<(), Fail> {
        self.job.alive()?;
        let path = self.entries[folder].path.clone();
        let read = std::fs::read_dir(&path).and_then(|d| d.map(|e| e.map(|e| e.file_name())).collect::<std::io::Result<Vec<OsString>>>());
        let mut names = match read {
            Ok(n) if depth < DEEP => n,
            other => {
                let code = other.err().map_or("name", |e| code_of(&e));
                self.entries[folder].code = Some(code);
                // what is in it is not known, so a mirror can't know what is only in the target
                self.partial = true;
                let shown = sys::show(&path);
                self.problem(code, "error", &shown, "The system can't read this folder.");
                return Ok(());
            }
        };
        names.sort();
        for os in names {
            let path = path.join(&os);
            let Some(name) = os.to_str() else {
                // a name that is not valid Unicode can't go through the protocol without a change: the item fails
                let lossy = os.to_string_lossy().into_owned();
                self.add(Some(folder), What::File, path, lossy, None, Some("name"));
                continue;
            };
            let below = join_rel(rel, name);
            let info = match sys::stat(&path) {
                Ok(i) => i,
                Err(e) => {
                    self.partial = true;
                    self.add(Some(folder), What::File, path, name.into(), None, Some(code_of(&e)));
                    continue;
                }
            };
            match info.kind {
                Kind::Folder => {
                    if self.req.excluded(&below, true) {
                        continue;
                    }
                    if sys::known_id(info.id) && !self.seen.insert(info.id) {
                        let shown = sys::show(&path);
                        self.problem("loop", "warning", &shown, "This folder is in the copy already.");
                        continue;
                    }
                    let at = self.add(Some(folder), What::Folder, path, name.into(), Some(info), None);
                    self.walk(at, &below, depth + 1)?;
                    // only the filters for files are in use, and no file came: the folder stays away
                    if self.req.file_filters() && self.entries.len() == at + 1 && self.entries[at].code.is_none() {
                        self.entries.pop();
                    }
                }
                Kind::File | Kind::Link => {
                    let size = (info.kind == Kind::File).then_some(info.size);
                    if self.req.excluded(&below, false) || !self.req.wanted(&below, size, info.mtime) {
                        continue;
                    }
                    let what = if info.kind == Kind::File { What::File } else { What::Link };
                    self.add(Some(folder), what, path, name.into(), Some(info), None);
                }
                Kind::Other => {
                    self.add(Some(folder), What::File, path, name.into(), Some(info), Some("io"));
                }
            }
        }
        Ok(())
    }
}

/// The IDs of a path and of each folder above it that is there.
pub(crate) fn chain(path: &Path) -> Vec<(u64, u64)> {
    // through links: the real place counts
    let mut at = path;
    let real = loop {
        match std::fs::canonicalize(at) {
            Ok(r) => break r,
            Err(_) => match at.parent() {
                Some(p) => at = p,
                None => return Vec::new(),
            },
        }
    };
    real.ancestors().filter_map(|a| sys::stat(a).ok().map(|i| i.id)).filter(|i| sys::known_id(*i)).collect()
}
pub(crate) fn id_of(path: &Path) -> Option<(u64, u64)> {
    std::fs::canonicalize(path).ok().and_then(|p| sys::stat(&p).ok()).map(|i| i.id)
}

/// The overlap rules (rule 8 of the protocol). The IDs decide, not the text.
fn overlaps(p: &mut Planner, roots: &[usize], targets: &[Target]) {
    let req = p.req;
    let folds = targets.iter().any(|t| t.volume.folds);
    for (i, a) in targets.iter().enumerate() {
        for (j, b) in targets.iter().enumerate() {
            let text = |t: &Target| PathBuf::from(folded(&t.root.to_string_lossy(), folds));
            let inside = id_of(&b.root).is_some_and(|id| chain(&a.root).contains(&id)) || text(a).starts_with(text(b));
            if i != j && inside {
                p.block("targets", &sys::show(&a.root), "Two targets are the same folder, or one is inside the other.");
                return;
            }
        }
    }
    for &r in roots {
        let e = &p.entries[r];
        let (Some(info), path, name, what) = (e.info, e.path.clone(), e.name.clone(), e.what) else { continue };
        let shown = sys::show(&path);
        for &other in roots {
            let o = &p.entries[other];
            let Some(oi) = o.info else { continue };
            if other == r {
                continue;
            }
            let same = o.path == path || (info.kind == Kind::Folder && sys::same_id(oi.id, info.id));
            let inside = oi.kind == Kind::Folder && path.parent().is_some_and(|up| chain(up).contains(&oi.id));
            if same || inside {
                p.block("sources", &shown, "A source is in the list two times, or inside another source.");
                return;
            }
        }
        for t in targets {
            if info.kind == Kind::Folder && chain(&t.root).contains(&info.id) {
                p.block("inside", &sys::show(&t.root), "The target is inside the source.");
                return;
            }
            let dest = if req.mode == Mode::Card { t.root.clone() } else { t.root.join(&name) };
            let Some(di) = sys::stat(&dest).ok() else { continue };
            let same = sys::same_id(di.id, info.id);
            // a copy of a file beside itself with "keep both" is a new file
            if same && !(what == What::File && req.conflict == Conflict::KeepBoth && req.mode != Mode::Move) {
                p.block("same", &shown, "The source and the target are the same.");
                return;
            }
            if info.kind == Kind::Folder && di.kind == Kind::Folder && chain(&path).iter().skip(1).any(|id| sys::same_id(*id, di.id)) {
                p.block("inside", &shown, "The source is inside the place where its copy goes.");
                return;
            }
        }
    }
}

/// What `existing` at the wanted place means for a file of the source. None: look at another name.
enum Verdict {
    Take(Action, Option<(u64, i64)>),
    OtherName,
    /// Another kind of item has the name, so this one can't come.
    Taken,
}

fn same_file(src: &Info, t: &Info, step: i64) -> bool {
    t.kind == Kind::File && t.size == src.size && src.mtime.abs_diff(t.mtime) < step.max(1) as u64
}

fn verdict(req: &Request, what: What, src: &Info, src_path: &Path, to: &Path, existing: &Info, v: &Volume) -> Verdict {
    use Conflict as C;
    let keep = req.conflict == C::KeepBoth;
    let skip = Verdict::Take(Action::Skip, None);
    match what {
        What::File if existing.kind == Kind::File => {
            if sys::same_id(existing.id, src.id) {
                return if keep { Verdict::OtherName } else { skip };
            }
            let updates = matches!(req.mode, Mode::Changes | Mode::Mirror);
            // a camera gives other pictures the same name, and size and time can agree: the bytes decide
            if same_file(src, existing, v.step) && (req.conflict != C::Replace || updates) && (req.mode != Mode::Card || same_content(src_path, to)) {
                return Verdict::Take(Action::Same, None);
            }
            let replace = Verdict::Take(Action::Replace, Some((existing.size, existing.mtime)));
            match req.conflict {
                C::Skip => skip,
                C::Replace | C::Different => replace,
                C::Newer if src.mtime.saturating_sub(existing.mtime) >= v.step.max(1) => replace,
                C::Newer => skip,
                C::KeepBoth => Verdict::OtherName,
            }
        }
        What::Link if existing.kind == Kind::Link && sys::read_link(src_path).ok().is_some_and(|a| sys::read_link(to).ok() == Some(a)) => Verdict::Take(Action::Same, None),
        // a folder never gives way to a file, and nothing writes through a link
        _ if keep => Verdict::OtherName,
        What::Link if existing.kind == Kind::Link && req.conflict == C::Skip => skip,
        _ => Verdict::Taken,
    }
}

/// The names that the plan already gave in each target, and what they are.
type Claims = Vec<HashMap<String, usize>>;

/// The place of each entry in each target.
fn place(p: &mut Planner, targets: &[Target]) -> Result<Vec<Item>, Fail> {
    let req = p.req;
    let mut claims: Claims = targets.iter().map(|_| HashMap::new()).collect();
    let mut items: Vec<Item> = Vec::new();
    // for each entry: the folder of its children in each target, or why they stay away
    let mut folders: Vec<Vec<Dest>> = Vec::with_capacity(p.entries.len());
    let card = req.mode == Mode::Card;
    for i in 0..p.entries.len() {
        p.job.alive()?;
        let e = &p.entries[i];
        let (parent, what, info, code, path) = (e.parent, e.what, e.info, e.code, e.path.clone());
        let name = e.name.clone();
        // a camera card has no folders of its own: each file goes into the folder of its date
        if card && what == What::Folder && code.is_none() {
            folders.push(Vec::new());
            continue;
        }
        let card_folder = match (&info, card && code.is_none()) {
            (Some(info), true) => Some(card::folder(&req.card_folders, &path, info.mtime, what == What::File)?),
            _ => None,
        };
        let mut dest = Vec::new();
        for (t, target) in targets.iter().enumerate() {
            let v = &target.volume;
            let up = match (&card_folder, parent) {
                (Some(f), _) => Dest { action: Action::Copy, to: f.clone(), old: None, code: None },
                (None, Some(x)) if !card => folders[x][t].clone(),
                _ => Dest { action: Action::Same, to: String::new(), old: None, code: None },
            };
            let want = join_rel(&up.to, &name);
            let skip = |to: String, code: Option<String>| Dest { action: Action::Skip, to, old: None, code };
            if let Some(c) = code {
                dest.push(skip(want, Some(c.into())));
                continue;
            }
            if up.action == Action::Skip {
                dest.push(skip(want, up.code.clone()));
                continue;
            }
            if !name_ok(&name, v) || !want.split('/').all(|n| name_ok(n, v)) {
                dest.push(skip(want, Some("name".into())));
                continue;
            }
            let Some(src) = info else {
                dest.push(skip(want, Some("io".into())));
                continue;
            };
            if what == What::File && src.size > v.most {
                dest.push(skip(want, Some("too_large".into())));
                continue;
            }
            let mut picked = None;
            let mut aliased = false;
            for k in 1..10_000u32 {
                let n = if k == 1 { name.clone() } else { numbered(&name, k) };
                let to = join_rel(&up.to, &n);
                let key = folded_exact(&to, v.folds);
                if let Some(&other) = claims[t].get(&key) {
                    let o = &items[other];
                    if what == What::Folder && o.what == What::Folder {
                        picked = Some(Dest { action: Action::Same, to: o.dest[t].to.clone(), old: None, code: None });
                        break;
                    }
                    // the same file of a camera card a second time
                    let twin = card && what == What::File && o.what == What::File && o.size == src.size && o.mtime == src.mtime;
                    if twin && same_content(&path, Path::new(&sys::long(&o.path).unwrap_or_default())) {
                        picked = Some(Dest { action: Action::Same, to, old: None, code: None });
                        break;
                    }
                    continue;
                }
                let at = target.root.join(to.replace('/', std::path::MAIN_SEPARATOR_STR));
                let action = match what {
                    What::Link => Action::Link,
                    _ => Action::Copy,
                };
                // a folder above that is new has nothing in it
                let existing = if up.action == Action::Copy && card_folder.is_none() { Err(std::io::ErrorKind::NotFound.into()) } else { sys::stat(&at) };
                match existing {
                    // the short name of another file: this item takes the next free name
                    Ok(_) if !sys::named(&at) => {
                        aliased = true;
                        continue;
                    }
                    Ok(x) if what == What::Folder && x.kind == Kind::Folder => picked = Some(Dest { action: Action::Same, to, old: None, code: None }),
                    Ok(x) => match verdict(req, what, &src, &path, &at, &x, v) {
                        Verdict::Take(a, old) => picked = Some(Dest { action: a, to, old, code: None }),
                        Verdict::OtherName => continue,
                        Verdict::Taken => picked = Some(skip(to, Some("taken".into()))),
                    },
                    Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                        let action = if k > 1 && (aliased || req.conflict == Conflict::KeepBoth) && what != What::Folder { Action::KeepBoth } else { action };
                        picked = Some(Dest { action, to, old: None, code: None });
                    }
                    Err(e) => picked = Some(skip(to, Some(code_of(&e).into()))),
                }
                break;
            }
            dest.push(picked.unwrap_or_else(|| skip(want, Some("name".into()))));
        }
        for (t, d) in dest.iter().enumerate() {
            if let Some(c) = d.code.as_deref().filter(|_| code.is_none()) {
                if parent.is_none_or(|x| folders[x].get(t).is_none_or(|u| u.code.is_none())) {
                    let shown = sys::show(&path);
                    let text = text_of(c, "write", &std::io::Error::other("it is not possible"));
                    p.problem(c, "error", &shown, &text);
                }
            }
        }
        folders.push(dest.clone());
        let n = items.len() as u32 + 1;
        for (t, d) in dest.iter().enumerate() {
            if d.action != Action::Skip {
                claims[t].entry(folded_exact(&d.to, targets[t].volume.folds)).or_insert(items.len());
            }
        }
        items.push(Item { n, what, path: sys::show(&path), size: info.map_or(0, |i| if what == What::File { i.size } else { 0 }), mtime: info.map_or(0, |i| i.mtime), dest, target: 0, folder: false });
    }
    Ok(items)
}

/// One item of the list of deletes.
fn delete(t: usize, to: String, info: &Info, folder: bool) -> Item {
    let size = if folder { 0 } else { info.size };
    let dest = vec![Dest { action: Action::Delete, to: to.clone(), old: None, code: None }];
    Item { n: 0, what: What::Delete, path: to, size, mtime: info.mtime, dest, target: t, folder }
}
/// A folder that is only in the target: each file below it, then the folders, the deepest one first. So nothing goes that the
/// list does not show. False: something stays in the folder, so the folder is not on the list.
fn only_there(p: &Planner, t: usize, folder: &Path, to: &str, below: &str, out: &mut Vec<Item>, depth: usize) -> Result<bool, Fail> {
    p.job.alive()?;
    if depth >= DEEP {
        return Ok(false);
    }
    let Ok(list) = std::fs::read_dir(folder) else { return Ok(false) };
    let mut names: Vec<std::io::Result<(OsString, PathBuf)>> = list.map(|e| e.map(|e| (e.file_name(), e.path()))).collect();
    let mut all = names.iter().all(Result::is_ok);
    names.retain(Result::is_ok);
    let mut names: Vec<(OsString, PathBuf)> = names.into_iter().flatten().collect();
    names.sort();
    for (os, path) in names {
        let (Some(name), Ok(info)) = (os.to_str(), sys::stat(&path)) else {
            all = false;
            continue;
        };
        let (to, sub) = (join_rel(to, name), join_rel(below, name));
        let folder = info.kind == Kind::Folder;
        if is_part(name) || p.req.excluded(&sub, folder) || (!folder && !p.req.wanted(&sub, Some(info.size), info.mtime)) {
            all = false;
        } else if !folder {
            out.push(delete(t, to, &info, false));
        } else if only_there(p, t, &path, &to, &sub, out, depth + 1)? {
            out.push(delete(t, to, &info, true));
        } else {
            all = false;
        }
    }
    Ok(all)
}

/// The items of a mirror that are only in the target. `sources`: the source folders that go into `target/rel`.
/// When one of them can't be read, nothing below this folder is on the list.
fn deletes(p: &mut Planner, (t, target): (usize, &Target), rel: &str, sources: &[PathBuf], below: &str, out: &mut Vec<Item>, depth: usize) -> Result<(), Fail> {
    p.job.alive()?;
    let folds = target.volume.folds;
    let mut have: HashMap<String, Vec<PathBuf>> = HashMap::new();
    for s in sources {
        let Ok(list) = std::fs::read_dir(s) else { return Ok(()) };
        for e in list {
            let Ok(e) = e else { return Ok(()) };
            let name = folded(&e.file_name().to_string_lossy(), folds);
            have.entry(name).or_default().push(e.path());
        }
    }
    let Ok(at) = safe_path(&target.root, &join_rel(rel, "x"), false) else { return Ok(()) };
    let Some(Ok(list)) = at.parent().map(std::fs::read_dir) else { return Ok(()) };
    let mut there: Vec<(OsString, PathBuf)> = list.flatten().map(|e| (e.file_name(), e.path())).collect();
    there.sort();
    for (os, path) in there {
        let Some(name) = os.to_str() else { continue };
        let Ok(info) = sys::stat(&path) else { continue };
        let (to, sub) = (join_rel(rel, name), join_rel(below, name));
        match have.get(&folded(name, folds)) {
            None => {
                let folder = info.kind == Kind::Folder;
                if is_part(name) || p.req.excluded(&sub, folder) {
                    continue;
                }
                if folder {
                    if only_there(p, t, &path, &to, &sub, out, depth + 1)? {
                        out.push(delete(t, to, &info, true));
                    }
                } else if p.req.wanted(&sub, Some(info.size), info.mtime) {
                    out.push(delete(t, to, &info, false));
                }
            }
            Some(s) if info.kind == Kind::Folder && depth < DEEP && !p.req.excluded(&sub, true) => {
                let folders: Vec<PathBuf> = s.iter().filter(|s| sys::stat(s).is_ok_and(|i| i.kind == Kind::Folder)).cloned().collect();
                if folders.len() == s.len() {
                    deletes(p, (t, target), &to, &folders, &sub, out, depth + 1)?;
                }
            }
            Some(_) => {}
        }
    }
    Ok(())
}

fn round_up(size: u64, cluster: u64) -> u64 {
    let c = cluster.max(1);
    size.div_ceil(c).saturating_mul(c)
}

pub fn run(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    let req = Request::parse(&job.args)?;
    let mut p = Planner { job, req: &req, entries: Vec::new(), seen: HashSet::new(), problems: 0, errors: 0, blocked: false, partial: false };

    let mut targets = Vec::new();
    for t in &req.targets {
        let Some(path) = sys::long(t) else {
            return Err(Fail::protocol("A target is not an absolute path."));
        };
        match target_of(path, &copier.hooks) {
            Ok(t) => targets.push(t),
            Err(e) => p.block("target", t, &e.text),
        }
    }
    let mut roots = Vec::new();
    for s in &req.sources {
        let Some(path) = sys::long(s) else {
            return Err(Fail::protocol("A source is not an absolute path."));
        };
        let info = match sys::stat(&path) {
            Ok(i) if i.kind != Kind::Other => i,
            Ok(_) => {
                p.partial = true;
                p.problem("io", "error", s, "This is not a file or a folder.");
                continue;
            }
            Err(e) => {
                p.partial = true;
                p.problem(code_of(&e), "error", s, &fail_of(&e, "read").text);
                continue;
            }
        };
        let name = path.file_name().and_then(|n| n.to_str()).map_or_else(|| sys::root_name(&path), str::to_string);
        let what = match info.kind {
            Kind::Folder => What::Folder,
            Kind::Link => What::Link,
            _ => What::File,
        };
        p.seen.insert(info.id);
        let at = p.add(None, what, path, name, Some(info), None);
        roots.push(at);
        if what == What::Folder {
            p.walk(at, "", 0)?;
        }
    }
    if roots.is_empty() {
        p.block("sources", "", "No source can be read.");
    }
    if !p.blocked {
        overlaps(&mut p, &roots, &targets);
    }

    let mut items = if p.blocked { Vec::new() } else { place(&mut p, &targets)? };
    let mut gone = Vec::new();
    if !p.blocked && !p.partial && req.mode == Mode::Mirror {
        for (t, target) in targets.iter().enumerate() {
            let mut groups: Vec<(String, Vec<PathBuf>)> = Vec::new();
            let mut unknown: HashSet<String> = HashSet::new();
            let kept: HashSet<String> = items.iter().map(|i| folded(&i.dest[t].to, target.volume.folds)).collect();
            for item in &items {
                let d = &item.dest[t];
                let is_root = req.sources.iter().filter_map(|s| sys::long(s)).any(|s| sys::show(&s) == item.path);
                if item.what != What::Folder || !is_root {
                    continue;
                }
                if d.action == Action::Skip {
                    unknown.insert(folded(&d.to, target.volume.folds));
                    continue;
                }
                let Some(path) = sys::long(&item.path) else { continue };
                match groups.iter_mut().find(|g| g.0 == d.to) {
                    Some(g) => g.1.push(path),
                    None => groups.push((d.to.clone(), vec![path])),
                }
            }
            for (rel, sources) in groups {
                if !unknown.contains(&folded(&rel, target.volume.folds)) {
                    let mut found = Vec::new();
                    deletes(&mut p, (t, target), &rel, &sources, "", &mut found, 0)?;
                    // a name that the plan itself uses is not one to delete
                    gone.extend(found.into_iter().filter(|g: &Item| !kept.contains(&folded(&g.path, target.volume.folds))));
                }
            }
        }
        for g in &mut gone {
            g.n = items.len() as u32 + 1;
            items.push(g.clone());
        }
    }

    // a target without streams or extended attributes loses them: one warning for each such target
    for (t, target) in targets.iter().enumerate().filter(|(_, x)| !x.volume.streams) {
        let loses = items.iter().filter(|i| i.what != What::Delete && i.dest[t].action.writes()).any(|i| {
            let extras = sys::long(&i.path).and_then(|p| sys::extras(&p, req.permissions).ok()).unwrap_or_default();
            extras.iter().any(|x| x.name != ":Zone.Identifier:$DATA")
        });
        if loses {
            let shown = sys::show(&target.root);
            p.problem("streams", "warning", &shown, "This target can't keep the extra data of some files. A move keeps those sources.");
        }
    }

    // the space that each target needs
    // a move on one volume to one target only renames, so it needs no space
    let rename_only = req.mode == Mode::Move && targets.len() == 1;
    let mut lines = Vec::new();
    for (t, target) in targets.iter().enumerate() {
        let v = &target.volume;
        let needs: u64 = items
            .iter()
            .filter(|i| i.what == What::File && i.dest[0].action != Action::Delete && i.dest.get(t).is_some_and(|d| d.action.writes()))
            .filter(|i| !(rename_only && sys::long(&i.path).and_then(|p| sys::stat(&p).ok()).is_some_and(|s| on_volume(&s, v))))
            .map(|i| round_up(i.size, v.cluster))
            .sum();
        if needs > v.free {
            let shown = sys::show(&target.root);
            p.block("space", &shown, "There isn't enough space on this target.");
        }
        lines.push(json!({"path": sys::show(&target.root), "free": v.free, "needs": needs, "fs": v.fs, "disk": v.disk, "removable": v.removable}));
    }
    if p.problems > PROBLEMS {
        let more = p.problems - PROBLEMS;
        job.row(json!({"problem": "more", "level": "error", "path": "", "text": format!("And {more} more problems.")}));
    }

    let (mut files, mut folders, mut bytes, mut same, mut conflicts, mut dels, mut del_bytes) = (0u64, 0u64, 0u64, 0u64, 0u64, 0u64, 0u64);
    let mut del_folders = 0u64;
    for i in &items {
        match i.what {
            What::Delete if i.folder => {
                del_folders += 1;
                continue;
            }
            What::Delete => {
                dels += 1;
                del_bytes += i.size;
                continue;
            }
            What::Folder => folders += 1,
            // a file that nothing writes is not work
            _ => files += u64::from(i.dest.iter().any(|d| d.action.writes())),
        }
        if i.dest.iter().any(|d| d.action.writes()) {
            bytes += i.size;
        }
        if i.what != What::Folder {
            same += u64::from(i.dest.iter().all(|d| d.action == Action::Same));
            conflicts += u64::from(i.dest.iter().any(|d| matches!(d.action, Action::Replace | Action::KeepBoth) || (d.action == Action::Skip && d.code.is_none())));
        }
    }
    let id = if p.blocked {
        None
    } else {
        let mut marks = Vec::new();
        for t in &targets {
            marks.push(json!({"path": sys::show(&t.root), "serial": t.volume.serial}));
        }
        // what each source was: a run and a continue work only with the same one
        let mut from = Vec::new();
        let mut volumes = HashMap::new();
        for &r in &roots {
            let e = &p.entries[r];
            let Some(info) = e.info else { continue };
            let serial = source_volume(&e.path, info.kind == Kind::Folder, &mut volumes).map(|v| v.0);
            from.push(json!({"path": sys::show(&e.path), "serial": serial, "id": [info.id.0, info.id.1]}));
        }
        let totals = json!({"files": files, "folders": folders, "bytes": bytes, "deletes": dels + del_folders});
        Some(copier.create(&job.args, &marks, &from, &totals, &items)?)
    };
    Ok(clip(json!({"job": id, "files": files, "folders": folders, "bytes": bytes, "same": same, "conflicts": conflicts, "deletes": dels,
        "delete_bytes": del_bytes, "delete_folders": del_folders, "errors": p.errors, "targets": lines})))
}

/// The file is on the volume. Linux: the number of the file is the one of the volume.
pub fn on_volume(file: &Info, v: &Volume) -> bool {
    file.id.0 == v.mount
}
