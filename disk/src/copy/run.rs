//! `copy_run`: does the work of a plan, or continues it. The log tells what is done, and each claim of the log is examined again
//! before a move removes a source.
use std::collections::{HashMap, HashSet};
use std::io;
use std::path::{Path, PathBuf};
use std::sync::atomic::Ordering;
use std::time::{Duration, Instant};

use serde_json::{json, Value};

use super::file::{copy_file, finish_attributes, remove_part, Done, Rules, Want};
use super::hash::{of_disk, of_source, Stop};
use super::meter::{Abort, Meter};
use super::plan::{on_volume, target_of};
use super::request::{Check, Mode, Request};
use super::store::{read_job, read_plan, write_job, Action, Item, State, What, Writer};
use super::util::*;
use super::{Copier, Ticket};
use crate::job::{Fail, Job};
use crate::sys::copy::{self as sys, Info, Kind, Volume};

struct Target {
    root: PathBuf,
    shown: String,
    volume: Volume,
    /// Why nothing can go to this target.
    dead: Option<Fail>,
    failed: HashSet<u32>,
}

struct Run<'a> {
    copier: &'a Copier,
    job: &'a Job,
    id: String,
    req: Request,
    targets: Vec<Target>,
    log: Writer,
    /// The source files that are in the list of the request, for the checks of a move and of links.
    sources: Vec<PathBuf>,
    /// For each of them: something else is at its place now.
    other: Vec<bool>,
    shadow: Vec<(String, String)>,
    /// What this run itself copied and checked: no second read before a move removes the source.
    fresh: HashSet<(u32, usize)>,
    /// The first finished files of the hard link groups: (n, hash).
    links: HashMap<(u64, u64), u32>,
    /// The items of a move whose copy is good and whose source could not go, and why.
    stays: HashMap<u32, &'static str>,
    bytes: u64,
}

fn broken(e: io::Error) -> Fail {
    Fail::new("io", format!("Conqueror can't write the log of the job: {e}"))
}

impl Run<'_> {
    fn final_path(&self, item: &Item, t: usize) -> Option<PathBuf> {
        let to = self.log.log.of(item.n, t).map(|s| s.to.as_str()).filter(|s| !s.is_empty()).unwrap_or(&item.dest[t].to);
        safe_path(&self.targets[t].root, to, false).ok()
    }

    fn fail_item(&mut self, item: &Item, t: usize, f: &Fail) -> Result<(), Fail> {
        self.targets[t].failed.insert(item.n);
        let path = item.path.clone();
        let target = self.targets[t].shown.clone();
        self.job.row(clip(json!({"n": item.n, "path": path, "target": target, "code": f.code, "text": f.text})));
        self.log.line(json!({"n": item.n, "t": t, "state": "failed", "code": f.code, "text": f.text})).map_err(broken)
    }

    fn done_item(&mut self, item: &Item, t: usize, d: &Done) -> Result<(), Fail> {
        for w in &d.warnings {
            self.log.line(json!({"n": item.n, "t": t, "state": "warning", "text": w})).map_err(broken)?;
        }
        let state = if d.checked { "checked" } else { "copied" };
        if d.damaged {
            // the file is there, but it is not a copy of the source: it counts as a failure
            self.targets[t].failed.insert(item.n);
            let text = "Parts of this file can't be read. The copy has zeros there.";
            let target = self.targets[t].shown.clone();
            self.job.row(clip(json!({"n": item.n, "path": item.path, "target": target, "code": "damaged", "text": text})));
            return self.log.line(json!({"n": item.n, "t": t, "state": "failed", "code": "damaged", "text": text, "to": d.to, "damaged": true})).map_err(broken);
        }
        self.fresh.insert((item.n, t));
        self.targets[t].failed.remove(&item.n);
        self.log
            .line(json!({"n": item.n, "t": t, "state": state, "hash": d.hash, "size": d.size, "mtime": d.mtime, "to": d.to, "keep": d.keep_source}))
            .map_err(broken)
    }

    /// The path where the bytes of a source are read: in a shadow copy when the request says so.
    fn read_path(&self, path: &str) -> Option<PathBuf> {
        for (volume, shadow) in &self.shadow {
            if let Some(head) = path.get(..volume.len()) {
                if head.eq_ignore_ascii_case(volume) {
                    let rest = path[volume.len()..].trim_start_matches(['\\', '/']);
                    let base = shadow.trim_end_matches(['\\', '/']);
                    return sys::long(&format!("{base}{}{rest}", std::path::MAIN_SEPARATOR));
                }
            }
        }
        sys::long(path)
    }

    /// The source of an item. No folder between the source of the request and the item may have turned into a link.
    fn source_of(&self, item: &Item) -> Result<PathBuf, Fail> {
        let path = sys::long(&item.path).ok_or_else(|| fail("name"))?;
        let at = self.sources.iter().position(|s| path.starts_with(s)).ok_or_else(|| Fail::new("changed", "This is not in the sources of the job."))?;
        if self.other[at] {
            return Err(Fail::new("gone", "This is not the source of the plan."));
        }
        let root = &self.sources[at];
        for up in path.ancestors().skip(1) {
            if !up.starts_with(root) {
                break;
            }
            match sys::stat(up) {
                Ok(i) if i.kind == Kind::Folder => {}
                Ok(_) => return Err(Fail::new("changed", "A folder of the source turned into something else.")),
                Err(e) => return Err(fail_of(&e, "read")),
            }
        }
        Ok(path)
    }

    /// The log says that the item is done, and the file is there.
    fn still_done(&self, item: &Item, t: usize) -> bool {
        if !self.log.log.done(item.n, t) {
            return false;
        }
        let Some(s) = self.log.log.of(item.n, t) else { return false };
        let Some(path) = self.final_path(item, t) else { return false };
        sys::stat(&path).is_ok_and(|i| match item.what {
            What::Link => i.kind == Kind::Link,
            _ => i.kind == Kind::File && i.size == s.size && i.mtime.abs_diff(s.mtime) < self.targets[t].volume.step.max(1) as u64,
        })
    }

    /// A drive that goes away can leave an empty folder of another volume at its place. Nothing may go there.
    fn examine_targets(&mut self) {
        for t in self.targets.iter_mut().filter(|t| t.dead.is_none()) {
            let here = std::fs::canonicalize(&t.root).and_then(|p| sys::stat(&p));
            let same = here.is_ok_and(|i| i.kind == Kind::Folder && (i.id.0 == t.volume.mount || self.copier.hooks.volume.is_some()));
            if !same {
                t.dead = Some(Fail::new("gone", "The target or its drive is no longer there."));
            }
        }
    }

    fn folder(&mut self, item: &Item) -> Result<(), Fail> {
        self.examine_targets();
        for t in 0..self.targets.len() {
            let d = item.dest[t].clone();
            if let Some(code) = &d.code {
                self.fail_item(item, t, &plan_fail(code))?;
                continue;
            }
            if d.action == Action::Skip {
                continue;
            }
            // a mirror removes what the source does not have, so it must be able to read each folder of it
            if self.req.mode == Mode::Mirror {
                let read = self.source_of(item).and_then(|s| std::fs::read_dir(s).map(drop).map_err(|e| fail_of(&e, "read")));
                if let Err(f) = read {
                    self.fail_item(item, t, &f)?;
                    continue;
                }
            }
            if let Some(f) = self.targets[t].dead.clone() {
                self.fail_item(item, t, &f)?;
                continue;
            }
            match ensure_folder(&self.targets[t].root, &d.to) {
                Ok(_) if self.log.log.done(item.n, t) => {}
                Ok(_) => self.log.line(json!({"n": item.n, "t": t, "state": "copied"})).map_err(broken)?,
                Err(f) => self.fail_item(item, t, &f)?,
            }
        }
        Ok(())
    }

    fn link(&mut self, item: &Item, t: usize, source: &Path) -> Result<(), Fail> {
        let result = (|| -> Result<Done, Fail> {
            let data = sys::read_link(source).map_err(|e| fail_of(&e, "read"))?;
            let info = sys::stat(source).map_err(|e| fail_of(&e, "read"))?;
            let to = safe_path(&self.targets[t].root, &item.dest[t].to, true)?;
            let to = own_name(to, 0, info.mtime, self.targets[t].volume.step)?;
            let done = Done { checked: true, mtime: info.mtime, to: renamed(&item.dest[t].to, &to), ..Default::default() };
            match sys::stat(&to) {
                Ok(i) if i.kind == Kind::Link && sys::read_link(&to).ok().as_ref() == Some(&data) => return Ok(done),
                Ok(_) => return Err(Fail::new("changed", "A file with this name came after the plan.")),
                Err(e) if e.kind() == io::ErrorKind::NotFound => {}
                Err(e) => return Err(fail_of(&e, "write")),
            }
            let part = beside(&to, &self.id, item.n, "part");
            remove_part(&part);
            sys::make_link(&part, &data).map_err(|e| fail_of(&e, "write"))?;
            let _ = sys::set_times(&part, &info);
            sys::rename(&part, &to, false).map_err(|e| {
                remove_part(&part);
                fail_of(&e, "write")
            })?;
            Ok(done)
        })();
        match result {
            Ok(d) => self.done_item(item, t, &d),
            Err(f) => self.fail_item(item, t, &f),
        }
    }

    /// A move on one volume to one target: a rename, which changes no byte. True: the item is done.
    fn rename_move(&mut self, item: &Item, source: &Path, info: &Info, meter: &mut Meter) -> Result<Option<Abort>, Fail> {
        let d = &item.dest[0];
        let replace = d.action == Action::Replace;
        let step = |target: &Target| -> Result<PathBuf, Fail> {
            let to = safe_path(&target.root, &d.to, true)?;
            let to = own_name(to, info.size, info.mtime, target.volume.step)?;
            match sys::stat(&to) {
                Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(to),
                Ok(i) if replace && i.kind == Kind::File && d.old == Some((i.size, i.mtime)) && !sys::same_id(i.id, info.id) => Ok(to),
                Ok(_) => Err(Fail::new("changed", "A file with this name came after the plan.")),
                Err(e) => Err(fail_of(&e, "write")),
            }
        };
        let to = match step(&self.targets[0]) {
            Ok(to) => to,
            Err(f) => return self.fail_item(item, 0, &f).map(|()| None),
        };
        let mut hash = String::new();
        if self.req.hash_file && item.what == What::File {
            let mut tick = |_: u64| meter.check();
            match of_source(source, self.req.algorithm, &mut tick) {
                Ok(h) => hash = h,
                Err(Stop::Told(a)) => return Ok(Some(a)),
                Err(Stop::Read(e)) => return self.fail_item(item, 0, &fail_of(&e, "read")).map(|()| None),
            }
        }
        let attrs = if replace { sys::writable(&to) } else { None };
        match sys::rename(source, &to, replace) {
            Ok(()) => {
                sys::sync_folder(to.parent().unwrap_or(&to));
                sys::sync_folder(source.parent().unwrap_or(source));
                let done = Done { checked: true, hash, size: info.size, mtime: info.mtime, to: renamed(&d.to, &to), ..Default::default() };
                self.bytes += info.size;
                self.done_item(item, 0, &done).map(|()| None)
            }
            Err(e) => {
                // the file that stays gets its read-only attribute back
                #[cfg(windows)]
                if let Some(a) = attrs {
                    let _ = sys::set_attrs(&to, a);
                }
                let _ = attrs;
                self.fail_item(item, 0, &fail_of(&e, "write")).map(|()| None)
            }
        }
    }

    fn file(&mut self, item: &Item, meter: &mut Meter, retry: bool) -> Result<Option<Abort>, Fail> {
        let moving = self.req.mode == Mode::Move;
        if moving {
            // a run that ended in the middle of a removal left the source with another name
            if let Ok(source) = self.source_of(item) {
                let aside = beside(&source, &self.id, item.n, "moved");
                if sys::stat(&source).is_err() && sys::stat(&aside).is_ok() {
                    let _ = sys::rename(&aside, &source, false);
                }
            }
        }
        if retry && !(0..self.targets.len()).any(|t| self.log.log.of(item.n, t).is_some_and(|s| s.state == "failed")) {
            return Ok(None);
        }
        self.examine_targets();
        let mut pending = Vec::new();
        for t in 0..self.targets.len() {
            let d = &item.dest[t];
            if let Some(code) = &d.code {
                let f = plan_fail(code);
                self.fail_item(item, t, &f)?;
            } else if d.action.writes() && !self.still_done(item, t) {
                // a filled copy of a damaged file is there: only a retry reads the source again
                if !retry && self.log.log.of(item.n, t).is_some_and(|s| s.damaged) && self.final_path(item, t).is_some_and(|p| sys::stat(&p).is_ok()) {
                    continue;
                }
                match self.targets[t].dead.clone() {
                    Some(f) => self.fail_item(item, t, &f)?,
                    None => pending.push(t),
                }
            }
        }
        let source = match self.source_of(item) {
            Ok(s) => s,
            Err(f) => {
                for t in pending {
                    self.fail_item(item, t, &f)?;
                }
                return Ok(None);
            }
        };
        if pending.is_empty() {
            // a mirror removes what the source does not have: a source that is away must show
            if self.req.mode == Mode::Mirror {
                if let Err(e) = sys::stat(&source) {
                    for t in 0..self.targets.len() {
                        if item.dest[t].code.is_none() {
                            self.fail_item(item, t, &fail_of(&e, "read"))?;
                        }
                    }
                    return Ok(None);
                }
            }
            return self.remove_source(item, &source, meter);
        }
        let info = match sys::stat(&source) {
            Ok(i) => i,
            Err(e) => {
                for t in pending {
                    // the rename of a move was done, and the line for the log did not come
                    let there = moving && e.kind() == io::ErrorKind::NotFound && self.targets.len() == 1 && self.final_path(item, t).and_then(|p| sys::stat(&p).ok()).is_some_and(|i| i.kind == Kind::File && i.size == item.size && i.mtime == item.mtime);
                    if there {
                        self.done_item(item, t, &Done { checked: true, size: item.size, mtime: item.mtime, ..Default::default() })?;
                    } else {
                        self.fail_item(item, t, &fail_of(&e, "read"))?;
                    }
                }
                return Ok(None);
            }
        };
        // the pictures of a card and the files of a move are the ones of the plan, or the user looks again
        if matches!(self.req.mode, Mode::Card | Mode::Move) && (info.size != item.size && item.what == What::File || info.mtime != item.mtime) {
            for t in pending {
                self.fail_item(item, t, &Fail::new("changed", "This changed after the plan."))?;
            }
            return Ok(None);
        }
        if moving && self.targets.len() == 1 && on_volume(&info, &self.targets[0].volume) && info.kind != Kind::Folder {
            return self.rename_move(item, &source, &info, meter);
        }
        if item.what == What::Link {
            if info.kind != Kind::Link {
                for t in pending {
                    self.fail_item(item, t, &fail("changed"))?;
                }
                return Ok(None);
            }
            for t in pending {
                self.link(item, t, &source)?;
            }
            return self.remove_source(item, &source, meter);
        }
        if info.kind != Kind::File {
            for t in pending {
                self.fail_item(item, t, &fail("changed"))?;
            }
            return Ok(None);
        }
        let read = self.read_path(&item.path).unwrap_or_else(|| source.clone());
        // a move removes the other names one by one, so a later name can have a count of 1
        let known = self.links.get(&info.id).copied();
        let group = (sys::known_id(info.id) && (info.links > 1 || known.is_some())).then_some(info.id);
        let first = group.and(known);
        let first_state: Vec<Option<State>> = (0..self.targets.len()).map(|t| first.filter(|f| self.log.log.done(*f, t)).and_then(|f| self.log.log.of(f, t).cloned())).collect();
        let mut wants = Vec::new();
        for &t in &pending {
            let d = &item.dest[t];
            let target = &self.targets[t];
            let link_from = first_state[t].as_ref().filter(|_| target.volume.hard_links).and_then(|f| safe_path(&target.root, &f.to, false).ok());
            wants.push(Want { t, root: &target.root, to: d.to.clone(), old: d.old, replace: d.action == Action::Replace, volume: &target.volume, link_from });
        }
        let rules = Rules {
            job: &self.id,
            algo: self.req.algorithm,
            hash: self.req.check != Check::None || self.req.hash_file,
            read_back: self.req.check == Check::ReadBack,
            fill: self.req.fill,
            permissions: self.req.permissions,
            hooks: &self.copier.hooks,
        };
        let names: Vec<String> = self.targets.iter().map(|t| t.shown.clone()).collect();
        let (outcome, abort) = copy_file(&read, item.n, &wants, &rules, meter, &names);
        drop(wants);
        let mut copied = false;
        for (t, result) in outcome {
            match result {
                Ok(mut done) => {
                    copied = true;
                    if done.hash.is_empty() {
                        done.hash = first_state[t].as_ref().map_or_else(String::new, |f| f.hash.clone());
                    }
                    if done.to.is_empty() {
                        done.to = item.dest[t].to.clone();
                    }
                    self.done_item(item, t, &done)?;
                }
                Err(f) => self.fail_item(item, t, &f)?,
            }
        }
        if copied {
            self.bytes += item.size;
            if let Some(g) = group {
                self.links.entry(g).or_insert(item.n);
            }
        }
        if abort.is_some() {
            return Ok(abort);
        }
        self.remove_source(item, &source, meter)
    }

    /// A move could not remove a source that it had to remove. The copy is good, so the log keeps its state.
    fn stays(&mut self, item: &Item, code: &'static str, why: &str) -> Result<(), Fail> {
        let text = format!("The source stays: {why}");
        self.stays.insert(item.n, code);
        self.job.row(clip(json!({"n": item.n, "path": item.path, "target": self.targets[0].shown, "code": code, "text": text})));
        self.log.line(json!({"n": item.n, "t": 0, "state": "warning", "text": text})).map_err(broken)
    }

    /// Rule 4: a move removes a source only when each target has its checked copy.
    fn remove_source(&mut self, item: &Item, source: &Path, meter: &mut Meter) -> Result<Option<Abort>, Fail> {
        if self.req.mode != Mode::Move || item.what == What::Folder {
            return Ok(None);
        }
        let Ok(now) = sys::stat(source) else { return Ok(None) };
        let mut finals = Vec::new();
        let mut size = 0;
        let mut mtime = 0;
        for t in 0..self.targets.len() {
            let Some(s) = self.log.log.of(item.n, t).cloned() else { return Ok(None) };
            if !item.dest[t].action.writes() || s.state != "checked" || s.keep || !self.still_done(item, t) {
                return Ok(None);
            }
            let Some(path) = self.final_path(item, t) else { return Ok(None) };
            if item.what == What::File {
                if now.size != s.size || now.mtime != s.mtime {
                    return self.stays(item, "changed", "it changed after the copy.").map(|()| None);
                }
                // a check of an earlier run: the copy is read again
                if !self.fresh.contains(&(item.n, t)) {
                    let mut tick = |_: u64| meter.check();
                    match of_disk(&path, self.req.algorithm, &mut tick) {
                        Ok((hash, true)) if !s.hash.is_empty() && hash == s.hash => {}
                        Err(Stop::Told(a)) => return Ok(Some(a)),
                        _ => return self.stays(item, "different", "a copy is different from it.").map(|()| None),
                    }
                }
                (size, mtime) = (s.size, s.mtime);
            }
            finals.push(path);
        }
        // the source gets another name first: when a target was the same file under another path, that target goes away too, and
        // the name comes back
        let aside = beside(source, &self.id, item.n, "moved");
        if let Err(e) = sys::rename(source, &aside, false) {
            let f = fail_of(&e, "remove");
            self.stays(item, f.code, &f.text)?;
            return Ok(None);
        }
        let id = sys::stat(&aside).map(|i| i.id).unwrap_or_default();
        let all_there = finals.iter().all(|f| {
            sys::stat(f).is_ok_and(|i| !sys::same_id(i.id, id) && match item.what {
                What::Link => i.kind == Kind::Link && sys::read_link(f).ok() == sys::read_link(&aside).ok(),
                _ => i.kind == Kind::File && i.size == size,
            })
        });
        let removed = if !all_there {
            Err(io::Error::other("a target is the source itself"))
        } else if item.what == What::Link {
            sys::remove_link(&aside)
        } else {
            sys::remove_unchanged(&aside, size, mtime)
        };
        match removed {
            Ok(()) => sys::sync_folder(source.parent().unwrap_or(source)),
            Err(e) => {
                sys::rename(&aside, source, false).map_err(|back| Fail::new("io", format!("The source has the name {} now: {back}", sys::show(&aside))))?;
                let f = fail_of(&e, "remove");
                self.stays(item, f.code, &f.text)?;
            }
        }
        Ok(None)
    }

    /// The times and more of the new folders, after their contents. A move removes the source folders that are empty.
    fn folders_end(&mut self, items: &[Item]) -> Result<(), Fail> {
        for item in items.iter().rev().filter(|i| i.what == What::Folder) {
            let Ok(source) = self.source_of(item) else { continue };
            let Ok(info) = sys::stat(&source) else { continue };
            let mut all = info.kind == Kind::Folder;
            for t in 0..self.targets.len() {
                let d = &item.dest[t];
                if d.action == Action::Skip || d.code.is_some() || !self.log.log.done(item.n, t) {
                    all = false;
                    continue;
                }
                let Some(path) = self.final_path(item, t) else { continue };
                if !sys::stat(&path).is_ok_and(|i| i.kind == Kind::Folder) {
                    all = false;
                    continue;
                }
                let extras = sys::extras(&source, self.req.permissions).unwrap_or_default();
                if d.action != Action::Copy {
                    // a folder that was there before does not get them, so the source folder keeps them
                    all &= extras.is_empty();
                    continue;
                }
                let mut done = Done::default();
                if self.targets[t].volume.streams {
                    for x in extras {
                        #[cfg(windows)]
                        let r = std::fs::read(sys::stream_path(&source, &x.name)).and_then(|b| std::fs::write(sys::stream_path(&path, &x.name), b));
                        #[cfg(unix)]
                        let r = sys::copy_extra(&source, &path, &x.name);
                        if let Err(e) = r {
                            done.warnings.push(format!("The extra data of the folder did not come along: {e}"));
                            all = false;
                        }
                    }
                } else if !extras.is_empty() {
                    done.warnings.push("The target can't keep the extra data of this folder.".into());
                    all = false;
                }
                if self.req.permissions {
                    if let Err(e) = sys::copy_rights(&source, &path) {
                        done.warnings.push(format!("The owner and the access rights stayed as they are: {e}"));
                    }
                }
                #[cfg(unix)]
                let _ = sys::set_mode(&path, info.attrs, self.req.permissions);
                finish_attributes(&path, &info, &mut done);
                for w in done.warnings {
                    self.log.line(json!({"n": item.n, "t": t, "state": "warning", "text": w})).map_err(broken)?;
                }
            }
            if self.req.mode == Mode::Move && all {
                // fails when something is still in it, and that is right
                let _ = sys::remove_folder(&source);
            }
        }
        Ok(())
    }

    /// The end of a mirror: examines each item of the list of deletes again, because the plan can be old. Only an item that
    /// no source has, and that is still the one of the plan, is confirmed. `sound`: the run had no failure.
    fn confirm(&mut self, items: &[Item], sound: bool) -> Result<(u64, u64), Fail> {
        self.examine_targets();
        let all_sources = (0..self.sources.len()).all(|i| !self.other[i] && sys::stat(&self.sources[i]).is_ok());
        let roots: Vec<&Item> = items.iter().filter(|i| i.what == What::Folder && self.sources.iter().any(|s| sys::show(s) == i.path)).collect();
        // the names that this job itself wrote or kept
        let mut ours: Vec<HashSet<String>> = vec![HashSet::new(); self.targets.len()];
        for i in items.iter().filter(|i| i.what != What::Delete) {
            for (t, d) in i.dest.iter().enumerate() {
                let folds = self.targets[t].volume.folds;
                ours[t].insert(folded(&d.to, folds));
                if let Some(s) = self.log.log.of(i.n, t).filter(|s| !s.to.is_empty()) {
                    ours[t].insert(folded(&s.to, folds));
                }
            }
        }
        let (mut confirmed, mut kept) = (0, 0);
        for item in items.iter().filter(|i| i.what == What::Delete) {
            self.job.alive()?;
            let t = item.target;
            let go = sound && all_sources && self.targets.get(t).is_some_and(|x| x.dead.is_none()) && {
                let target = &self.targets[t];
                let folds = target.volume.folds;
                let to = &item.dest[0].to;
                let mut under = roots.iter().filter_map(|r| {
                    let rest = folded(to, folds).strip_prefix(&format!("{}/", folded(&r.dest[t].to, folds)))?.split('/').count();
                    let names: Vec<&str> = to.split('/').collect();
                    Some((sys::long(&r.path)?, names[names.len() - rest..].to_vec()))
                });
                let mut any = false;
                let gone = under.all(|(root, names)| {
                    any = true;
                    source_has(&root, &names, folds) == Some(false)
                });
                let same = safe_path(&target.root, to, false).ok().and_then(|p| sys::stat(&p).ok()).is_some_and(|i| {
                    if item.folder { i.kind == Kind::Folder } else { i.kind != Kind::Folder && i.size == item.size && i.mtime == item.mtime }
                });
                gone && any && same && !ours[t].contains(&folded(to, folds))
            };
            let state = if go { "confirmed" } else { "kept" };
            if go {
                confirmed += 1;
            } else {
                kept += 1;
            }
            self.log.line(json!({"n": item.n, "t": t, "state": state})).map_err(broken)?;
        }
        Ok((confirmed, kept))
    }

    /// `<title>.<algorithm>` in each target, with the files of the job.
    fn hash_files(&mut self, items: &[Item], meter: &mut Meter) -> Result<Option<Abort>, Fail> {
        let algo = self.req.algorithm;
        for t in 0..self.targets.len() {
            if self.targets[t].dead.is_some() {
                continue;
            }
            let mut text = String::new();
            for item in items.iter().filter(|i| i.what == What::File) {
                let d = &item.dest[t];
                let hash = if d.action.writes() {
                    match self.log.log.of(item.n, t) {
                        Some(s) if self.log.log.done(item.n, t) => {
                            text += &super::check::line(&s.hash, if s.to.is_empty() { &d.to } else { &s.to });
                            continue;
                        }
                        _ => continue,
                    }
                } else if d.action == Action::Same {
                    let Ok(source) = self.source_of(item) else { continue };
                    let mut tick = |_: u64| meter.check();
                    match of_source(&source, algo, &mut tick) {
                        Ok(h) => h,
                        Err(Stop::Told(a)) => return Ok(Some(a)),
                        Err(Stop::Read(_)) => continue,
                    }
                } else {
                    continue;
                };
                text += &super::check::line(&hash, &d.to);
            }
            if text.is_empty() {
                continue;
            }
            if let Err(e) = write_hash_file(&self.targets[t].root, &self.req.title, algo.name(), &self.id, &text) {
                let f = fail_of(&e, "write");
                self.targets[t].failed.insert(0);
                self.job.row(clip(json!({"n": 0, "path": "", "target": self.targets[t].shown, "code": f.code, "text": format!("The hash file: {}", f.text)})));
            }
        }
        Ok(None)
    }
}

/// The source folder `root` has the path `names`. None: a folder on the way can't be read, so it is not known.
fn source_has(root: &Path, names: &[&str], folds: bool) -> Option<bool> {
    let Some((name, rest)) = names.split_first() else { return Some(true) };
    let want = folded(name, folds);
    let list = match std::fs::read_dir(root) {
        Ok(l) => l,
        Err(e) if e.kind() == io::ErrorKind::NotFound || e.kind() == io::ErrorKind::NotADirectory => return Some(false),
        Err(_) => return None,
    };
    for e in list {
        let e = e.ok()?;
        if folded(&e.file_name().to_string_lossy(), folds) == want && source_has(&e.path(), rest, folds)? {
            return Some(true);
        }
    }
    Some(false)
}

/// A new file. A hash file from before keeps its name.
fn write_hash_file(root: &Path, title: &str, algo: &str, job: &str, text: &str) -> io::Result<()> {
    let clean: String = title.chars().map(|c| if c < ' ' || "\\/:*?\"<>|".contains(c) { '_' } else { c }).take(100).collect();
    let clean = clean.trim().trim_end_matches('.');
    let base = format!("{}.{algo}", if clean.is_empty() { "copy" } else { clean });
    let part = root.join(format!(".cq-{job}-0.part"));
    remove_part(&part);
    let mut f = sys::open_part(&part, true)?;
    io::Write::write_all(&mut f, text.as_bytes())?;
    f.sync_all()?;
    drop(f);
    #[cfg(unix)]
    sys::set_mode(&part, 0o644, false)?;
    for k in 1..1000 {
        let name = if k == 1 { base.clone() } else { numbered(&base, k) };
        // a continued job does not add the same file again
        if std::fs::read(root.join(&name)).is_ok_and(|b| b == text.as_bytes()) {
            remove_part(&part);
            return Ok(());
        }
        match sys::rename(&part, &root.join(name), false) {
            Ok(()) => return Ok(()),
            Err(e) if code_of(&e) == "changed" => {}
            Err(e) => return Err(e),
        }
    }
    remove_part(&part);
    Err(io::ErrorKind::AlreadyExists.into())
}

fn plan_fail(code: &str) -> Fail {
    let code: &'static str = ["in_use", "denied", "damaged", "different", "full", "changed", "name", "taken", "too_large", "gone"].into_iter().find(|c| *c == code).unwrap_or("io");
    Fail::new(code, text_of(code, "write", &io::Error::other("it is not possible")))
}

/// The disks that the job reads and writes.
fn disks(sources: &[PathBuf], targets: &[Target]) -> Vec<String> {
    let mut all: Vec<String> = targets.iter().filter(|t| t.dead.is_none()).map(|t| t.volume.disk.clone()).collect();
    all.extend(sources.iter().filter_map(|s| sys::volume(s.parent().unwrap_or(s)).ok()).map(|v| v.disk));
    all.sort();
    all.dedup();
    all
}

/// Waits while the word `pause` holds. False: a stop.
fn wait_pause(job: &Job, meter: &mut Meter) -> bool {
    meter.phase = "paused";
    meter.say(true);
    while job.control.paused.load(Ordering::Relaxed) {
        if job.stop.load(Ordering::Relaxed) {
            return false;
        }
        std::thread::sleep(Duration::from_millis(20));
    }
    meter.phase = "copy";
    !job.stop.load(Ordering::Relaxed)
}

pub fn run(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["job", "limit", "retry", "shadow"])?;
    let started = Instant::now();
    let (id, dir) = copier.job_dir(job)?;
    let ticket = Ticket::new(copier, &id)?;
    let limit = job.num("limit", 0)?;
    let retry = job.args.get("retry").is_some_and(|v| v == &Value::Bool(true));
    let mut shadow = Vec::new();
    for s in job.args.get("shadow").and_then(Value::as_array).into_iter().flatten() {
        match (s["volume"].as_str(), s["path"].as_str()) {
            (Some(v), Some(p)) if !v.is_empty() && !p.is_empty() => shadow.push((v.to_string(), p.to_string())),
            _ => return Err(Fail::protocol("The shadow copy is not valid.")),
        }
    }
    let mut meta = read_job(&dir).ok_or_else(|| Fail::new("gone", "This job is not there."))?;
    let req = Request::parse(meta["request"].as_object().ok_or_else(|| fail("io"))?)?;
    let items = read_plan(&dir).map_err(|e| fail_of(&e, "read"))?;
    let sources: Vec<PathBuf> = req.sources.iter().filter_map(|s| sys::long(s)).collect();
    let marks = meta["targets"].as_array().cloned().unwrap_or_default();
    if marks.len() != req.targets.len() || items.iter().any(|i| i.what != What::Delete && i.dest.len() != marks.len()) {
        return Err(Fail::new("io", "The files of this job are damaged."));
    }
    let mut targets = Vec::new();
    for (mark, text) in marks.iter().zip(&req.targets) {
        let root = sys::long(text).ok_or_else(|| Fail::protocol("A target is not an absolute path."))?;
        let serial = mark["serial"].as_u64();
        // the volume first: a folder for a drive that is away must not come into being on another drive
        let found = target_of(root.clone(), &copier.hooks).and_then(|t| {
            if serial != Some(t.volume.serial) {
                return Err(Fail::new("gone", "This is not the drive of the plan."));
            }
            std::fs::create_dir_all(&root).map_err(|e| fail_of(&e, "write"))?;
            Ok(t.volume)
        });
        let (volume, dead) = match found {
            Ok(v) => (v, None),
            Err(f) => (Volume::default(), Some(f)),
        };
        targets.push(Target { shown: sys::show(&root), root, volume, dead, failed: HashSet::new() });
    }

    // each source must still be what the plan saw: the same drive, and the same file or folder
    let seen = meta["sources"].as_array().cloned().unwrap_or_default();
    let other: Vec<bool> = sources
        .iter()
        .map(|s| {
            let Some(mark) = seen.iter().find(|m| m["path"].as_str().and_then(sys::long).as_ref() == Some(s)) else { return false };
            // a source that is not there fails at its read
            let Ok(info) = sys::stat(s) else { return false };
            let at = if info.kind == Kind::Folder { s.as_path() } else { s.parent().unwrap_or(s) };
            let Ok(volume) = sys::volume(at) else { return true };
            let id = (mark["id"][0].as_u64().unwrap_or(0), mark["id"][1].as_u64().unwrap_or(0));
            mark["serial"].as_u64() != Some(volume.serial) || volume.stable_ids && sys::known_id(id) && sys::known_id(info.id) && id.1 != info.id.1
        })
        .collect();

    let log = Writer::open(&dir).map_err(broken)?;
    let read_back = req.check == Check::ReadBack;
    let mut run = Run { copier, job, id: id.clone(), req, targets, log, sources, other, shadow, fresh: HashSet::new(), links: HashMap::new(), stays: HashMap::new(), bytes: 0 };
    let mut meter = Meter::new(job, limit);
    let weight = |i: &Item| if i.what == What::File && i.dest.iter().any(|d| d.action.writes()) { i.size.saturating_mul(1 + u64::from(read_back)) } else { 0 };
    meter.total = items.iter().map(weight).sum();

    let disks = disks(&run.sources, &run.targets);
    meter.phase = "waiting";
    let turn = ticket.wait(disks, job, &mut meter);
    meter.phase = "copy";
    let mut stopped = !turn;
    if turn {
        meta["state"] = json!("running");
        write_job(&dir, &meta).map_err(broken)?;
    }
    let mut at = 0;
    while !stopped && at < items.len() {
        let item = &items[at];
        if job.stop.load(Ordering::Relaxed) {
            stopped = true;
            break;
        }
        if job.control.paused.load(Ordering::Relaxed) {
            ticket.state("paused");
            stopped = !wait_pause(job, &mut meter);
            ticket.state("running");
            continue;
        }
        let base = meter.done;
        meter.file = item.path.clone();
        meter.say(false);
        let abort = match item.what {
            What::Delete => None,
            What::Folder if retry && !(0..run.targets.len()).any(|t| run.log.log.of(item.n, t).is_some_and(|s| s.state == "failed")) => None,
            What::Folder => {
                run.folder(item)?;
                None
            }
            _ => run.file(item, &mut meter, retry)?,
        };
        match abort {
            Some(Abort::Stop) => stopped = true,
            // the item starts again after the pause, and its parts are compared
            Some(Abort::Pause) => meter.done = base,
            None => {
                meter.done = base + weight(item);
                meter.files += u64::from(item.what == What::File || item.what == What::Link);
                at += 1;
            }
        }
    }
    if !stopped {
        run.folders_end(&items)?;
        while run.req.hash_file && !stopped {
            match run.hash_files(&items, &mut meter)? {
                Some(Abort::Stop) => stopped = true,
                Some(Abort::Pause) => stopped = !wait_pause(job, &mut meter),
                None => break,
            }
        }
    }
    run.log.flush().map_err(broken)?;
    meter.say(true);
    meta["state"] = json!(if stopped { "stopped" } else { "done" });
    meta["ended"] = json!(now_ms());
    write_job(&dir, &meta).map_err(broken)?;
    for t in run.targets.iter().filter(|t| !t.failed.is_empty()) {
        job.row(json!({"target": t.shown, "failed": t.failed.len()}));
    }
    if stopped {
        return Err(Fail::stopped());
    }

    let (mut copied, mut checked, mut skipped, mut same, mut failed, mut in_use) = (0u64, 0u64, 0u64, 0u64, 0u64, 0u64);
    for item in &items {
        if item.what == What::Delete {
            continue;
        }
        let states: Vec<Option<&State>> = (0..run.targets.len()).map(|t| run.log.log.of(item.n, t)).collect();
        if states.iter().flatten().any(|s| s.state == "failed") {
            failed += 1;
            in_use += u64::from(states.iter().flatten().any(|s| s.code == "in_use"));
        } else if item.what == What::Folder {
            continue;
        } else if item.dest.iter().any(|d| d.action.writes()) {
            let want = item.dest.iter().zip(&states).filter(|(d, _)| d.action.writes());
            if want.clone().all(|(_, s)| s.is_some_and(|s| s.state == "checked" || s.state == "copied")) {
                copied += 1;
                checked += u64::from(want.clone().all(|(_, s)| s.is_some_and(|s| s.state == "checked")));
            }
        } else {
            skipped += 1;
            same += u64::from(item.dest.iter().all(|d| d.action == Action::Same));
        }
        if let Some(code) = run.stays.get(&item.n) {
            failed += 1;
            in_use += u64::from(*code == "in_use");
        }
    }
    let (deletes, kept) = run.confirm(&items, failed == 0)?;
    run.log.flush().map_err(broken)?;
    Ok(json!({"copied": copied, "checked": checked, "bytes": run.bytes, "skipped": skipped, "same": same, "failed": failed, "in_use": in_use,
        "deletes": deletes, "kept": kept, "seconds": started.elapsed().as_secs()}))
}
