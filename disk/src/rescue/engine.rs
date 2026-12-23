//! The read of a damaged source into an image, as GNU ddrescue does it: large blocks first with a jump over bad and slow
//! areas, then the edges of the failed blocks, then each sector of them, then the bad sectors again. The code is our own,
//! from the description of the algorithm.
//!
//! The source is only read. A read runs on a second thread, so a disk that does not answer cannot stop the program. The map
//! calls a sector done only after its data is in the image, and the image goes to the disk before the map does.
use std::fs::File;
use std::io;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{channel, Receiver, RecvTimeoutError, Sender};
use std::sync::Arc;
use std::time::{Duration, Instant};

use serde_json::{json, Map as Members, Value};

use super::map::{Map, Place, Ranges, BAD, DONE, UNSCRAPED, UNTRIED, UNTRIMMED};
use super::target;
use crate::dev::{read_exact_at, Aligned, Dev};
use crate::job::{send, Control, Fail, Job, Out};
use crate::scan::Rate;

pub const DEFAULT_BLOCK: u64 = 128 << 10;
pub const MOST_BLOCK: u64 = 16 << 20;
/// The first jump after a failed block. Each failed block after it doubles the jump.
const LEAST_SKIP: u64 = 64 << 10;
/// The jumps grow to a hundredth of the source, and at least to this.
const LEAST_MOST_SKIP: u64 = 1 << 20;
const MOST_SKIP: u64 = 1 << 30;
/// Failed reads with no good one between them before the program asks if the disk is still there.
const DOUBT: u32 = 32;

/// How far a run goes.
#[derive(Debug, Clone, Copy, PartialEq, PartialOrd)]
pub enum Phases {
    /// The two copy passes that jump over bad areas.
    Quick,
    /// Also the third pass, which reads all that the jumps left.
    Copy,
    Trim,
    Scrape,
    /// Also the retries.
    All,
}

#[derive(Debug, Clone)]
pub struct Options {
    pub block: u64,
    pub phases: Phases,
    pub reverse: bool,
    pub retries: u32,
    /// The run ends when more reads than this fail.
    pub max_errors: Option<u64>,
    /// Bytes for each second. A slower read in the first two passes makes a jump. 0: no limit.
    pub min_rate: u64,
    /// Bytes for each second. 0: no limit.
    pub max_rate: u64,
    /// The run ends when no read was good for this long. 0: no limit.
    pub timeout_s: u64,
    /// Degrees Celsius. 0: no pause for the temperature.
    pub max_temp: u64,
    /// A read above this time is slow. 0: no rest.
    pub slow_ms: u64,
    pub rest_s: u64,
    /// The number of characters of the map in the `map` rows. 0: no rows.
    pub cells: u64,
}
impl Default for Options {
    fn default() -> Options {
        Options {
            block: DEFAULT_BLOCK,
            phases: Phases::All,
            reverse: false,
            retries: 1,
            max_errors: None,
            min_rate: 0,
            max_rate: 0,
            timeout_s: 0,
            max_temp: 0,
            slow_ms: 0,
            rest_s: 60,
            cells: 0,
        }
    }
}

/// The times of the engine. Tests make them short.
#[derive(Debug, Clone, Copy)]
pub struct Timing {
    pub save_every: Duration,
    pub say_every: Duration,
    /// A read without an answer after this time: the program tells that the disk does not answer.
    pub no_answer: Duration,
    pub temp_every: Duration,
    /// How long the reads must be slow before a rest.
    pub slow_for: Duration,
}
impl Default for Timing {
    fn default() -> Timing {
        Timing {
            save_every: Duration::from_secs(5),
            say_every: Duration::from_millis(200),
            no_answer: Duration::from_secs(10),
            temp_every: Duration::from_secs(30),
            slow_for: Duration::from_secs(60),
        }
    }
}

/// The temperature of the source in degrees Celsius. None: not known.
pub type Temperature = Box<dyn FnMut() -> Option<u64> + Send>;

/// Why a run ended before its work was done.
#[derive(Debug, Clone)]
pub enum End {
    Stopped,
    Timeout,
    Gone,
    MaxErrors,
    Failed(Fail),
}
impl From<Fail> for End {
    fn from(f: Fail) -> End {
        End::Failed(f)
    }
}
impl From<io::Error> for End {
    fn from(e: io::Error) -> End {
        End::Failed(e.into())
    }
}

/// What a job says, without a borrow of the job.
pub struct Say {
    out: Out,
    id: i64,
    pub stop: Arc<AtomicBool>,
    control: Arc<Control>,
}
impl Say {
    pub fn new(job: &Job, out: Out) -> Say {
        Say { out, id: job.id, stop: job.stop.clone(), control: job.control.clone() }
    }
    pub fn event(&self, name: &str, mut body: Members<String, Value>) {
        body.insert("event".into(), json!(name));
        body.insert("id".into(), json!(self.id));
        send(&self.out, &Value::Object(body));
    }
    pub fn row(&self, body: Value) {
        if let Value::Object(m) = body {
            self.event("row", m);
        }
    }
    pub fn progress(&self, body: Value) {
        if let Value::Object(m) = body {
            self.event("progress", m);
        }
    }
    pub fn state(&self, state: &str, celsius: Option<u64>) {
        self.row(json!({"area": "state", "state": state, "celsius": celsius}));
    }
    pub fn warning(&self, code: &str, text: &str) {
        self.row(json!({"area": "warning", "code": code, "text": text}));
    }
}

type Answer = (Aligned, io::Result<()>);

/// The thread that reads. It can stay in a read for ever: then the program leaves it.
struct Reader {
    ask: Sender<(u64, usize, Aligned)>,
    answer: Receiver<Answer>,
    buffer: Option<Aligned>,
}
impl Reader {
    fn new(dev: Arc<dyn Dev>, size: usize) -> Reader {
        let (ask, asked) = channel::<(u64, usize, Aligned)>();
        let (tell, answer) = channel::<Answer>();
        std::thread::spawn(move || {
            for (at, len, mut buf) in asked {
                let result = dev.read_at(at, &mut buf[..len]);
                if tell.send((buf, result)).is_err() {
                    break;
                }
            }
        });
        Reader { ask, answer, buffer: Some(Aligned::new(size)) }
    }
}

/// The result of one read.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Got {
    Good { slow: bool },
    Bad,
}

/// An error that says that the disk is not there, not that a sector is bad.
fn gone(e: &io::Error) -> bool {
    if matches!(e.kind(), io::ErrorKind::NotFound | io::ErrorKind::PermissionDenied) {
        return true;
    }
    // Windows: invalid handle, not ready, device does not exist, no such device, media changed, no media, not
    // connected, device removed. Linux: ENXIO, ENODEV, ENOMEDIUM.
    let codes: &[i32] = if cfg!(windows) { &[6, 21, 55, 433, 1110, 1112, 1167, 1617] } else { &[6, 19, 123] };
    e.raw_os_error().is_some_and(|c| codes.contains(&c))
}

pub struct Core {
    pub say: Say,
    pub opts: Options,
    times: Timing,
    reader: Reader,
    pub sector: u64,
    pub size: u64,
    image: File,
    map_path: PathBuf,
    pub map: Map,
    pub place: Place,
    /// The areas of this run, for the progress.
    pub domain: Ranges,
    temperature: Option<Temperature>,
    pub errors: u64,
    /// Failed reads since the last good one, and what the map had there before.
    doubt: u32,
    suspect: Vec<(u64, u64, u8)>,
    last_good: Option<u64>,
    good_at: Instant,
    slow_since: Option<Instant>,
    saved: Instant,
    said: Instant,
    cells_said: Instant,
    temp_read: Option<Instant>,
    temp_warned: bool,
    due: Instant,
    rate: Rate,
    read_bytes: u64,
    /// The first end of the run, for the reads of a file system.
    pub ended: Option<End>,
    /// The run reads the file systems to find what to read first.
    pub planning: bool,
    /// The system did not take the data of the image. The map must not say that it did.
    unsynced: bool,
}

impl Core {
    #[allow(clippy::too_many_arguments)]
    pub fn new(say: Say, opts: Options, times: Timing, dev: Arc<dyn Dev>, image: File, map_path: PathBuf, map: Map, place: Place, temperature: Option<Temperature>) -> Core {
        let sector = u64::from(dev.sector().max(1));
        let size = dev.size();
        let buffer = opts.block.max(64 << 10).max(sector) as usize;
        let last_good = map.areas().find(|a| a.2 == DONE).map(|a| a.0);
        let now = Instant::now();
        Core {
            say,
            opts,
            times,
            reader: Reader::new(dev, buffer),
            sector,
            size,
            image,
            map_path,
            map,
            place,
            domain: vec![(0, size)],
            temperature,
            errors: 0,
            doubt: 0,
            suspect: Vec::new(),
            last_good,
            good_at: now,
            slow_since: None,
            saved: now,
            said: now.checked_sub(Duration::from_secs(1)).unwrap_or(now),
            cells_said: now,
            temp_read: None,
            temp_warned: false,
            due: now,
            rate: Rate::new(),
            read_bytes: 0,
            ended: None,
            planning: false,
            unsynced: false,
        }
    }

    /// The image, for the reads of a file system.
    pub fn image(&self) -> &File {
        &self.image
    }

    fn alive(&self) -> Result<(), End> {
        if self.say.stop.load(Ordering::Relaxed) {
            Err(End::Stopped)
        } else {
            Ok(())
        }
    }

    fn timed_out(&self) -> Result<(), End> {
        if self.opts.timeout_s > 0 && self.good_at.elapsed() >= Duration::from_secs(self.opts.timeout_s) {
            Err(End::Timeout)
        } else {
            Ok(())
        }
    }

    /// Reads into the buffer of the reader. The outer error ends the run.
    fn fetch(&mut self, at: u64, len: usize) -> Result<io::Result<()>, End> {
        self.alive()?;
        let engine = || End::Failed(Fail::new("engine", "The read failed inside Conqueror."));
        let buf = self.reader.buffer.take().ok_or_else(engine)?;
        self.reader.ask.send((at, len, buf)).map_err(|_| engine())?;
        let start = Instant::now();
        let mut told = false;
        loop {
            match self.reader.answer.recv_timeout(Duration::from_millis(20)) {
                Ok((buf, result)) => {
                    self.reader.buffer = Some(buf);
                    if told {
                        self.say.state("running", None);
                    }
                    return Ok(result);
                }
                Err(RecvTimeoutError::Disconnected) => return Err(engine()),
                Err(RecvTimeoutError::Timeout) => {
                    self.alive()?;
                    if !told && start.elapsed() >= self.times.no_answer {
                        told = true;
                        self.say.state("no_answer", None);
                        self.save(true)?;
                    }
                    self.timed_out()?;
                }
            }
        }
    }

    /// Puts the bytes of the buffer into the image. A part that is zeros and reads as zeros already stays a hole.
    fn keep(&mut self, at: u64, len: usize) -> Result<(), End> {
        let buf = self.reader.buffer.as_ref().ok_or_else(|| End::Failed(Fail::new("engine", "No buffer.")))?;
        let data = &buf[..len];
        if crate::image::is_zero(data) {
            let mut old = vec![0; len];
            if read_exact_at(&self.image, at, &mut old).is_ok() && crate::image::is_zero(&old) {
                return Ok(());
            }
        }
        crate::image::write_at(&self.image, at, data)?;
        Ok(())
    }

    /// Gives back to the map what it had before the reads that the disk did not really answer.
    fn take_back(&mut self) {
        for (a, b, s) in std::mem::take(&mut self.suspect).into_iter().rev() {
            self.map.set(a, b, s);
        }
        self.doubt = 0;
    }

    /// After many failed reads: a sector that was good must still be good. If not, the disk is gone.
    fn probe(&mut self) -> Result<(), End> {
        if let Some(good) = self.last_good {
            let len = self.sector.min(self.size - good) as usize;
            let mut there = self.fetch(good, len)?.is_ok();
            if !there && good != 0 {
                there = self.fetch(0, len)?.is_ok();
            }
            if !there {
                self.take_back();
                return Err(End::Gone);
            }
        }
        self.suspect.clear();
        self.doubt = 0;
        Ok(())
    }

    /// Reads one piece that is not done. A good read goes into the image; a failed one gets the state `on_error`.
    pub fn attempt(&mut self, at: u64, len: u64, on_error: u8) -> Result<Got, End> {
        let start = Instant::now();
        let result = self.fetch(at, len as usize)?;
        let took = start.elapsed();
        self.read_bytes += len;
        if self.opts.slow_ms > 0 && took >= Duration::from_millis(self.opts.slow_ms) {
            self.slow_since.get_or_insert(start);
        } else {
            self.slow_since = None;
        }
        match result {
            Ok(()) => {
                self.keep(at, len as usize)?;
                self.map.set(at, at + len, DONE);
                self.suspect.clear();
                self.doubt = 0;
                self.last_good = Some(at);
                self.good_at = Instant::now();
                let slow = self.opts.min_rate > 0 && (len as f64 / took.as_secs_f64().max(1e-6)) < self.opts.min_rate as f64;
                Ok(Got::Good { slow })
            }
            Err(e) => {
                if gone(&e) {
                    self.take_back();
                    return Err(End::Gone);
                }
                self.suspect.extend(self.map.within(at, at + len));
                self.map.set(at, at + len, on_error);
                self.errors += 1;
                self.doubt += 1;
                if self.doubt >= DOUBT {
                    self.probe()?;
                }
                let too_many = self.opts.max_errors.is_some_and(|m| self.errors > m);
                if too_many || self.timed_out().is_err() {
                    // before the run ends: a disk that is gone must not leave bad sectors in the map
                    self.probe()?;
                    return Err(if too_many { End::MaxErrors } else { End::Timeout });
                }
                Ok(Got::Bad)
            }
        }
    }

    /// The image goes to the disk, then the map takes its new text.
    pub fn save(&mut self, now: bool) -> Result<(), End> {
        if !now && self.saved.elapsed() < self.times.save_every {
            return Ok(());
        }
        let lost = || End::Failed(Fail::new("io", "The data of the image did not reach the disk."));
        if self.unsynced {
            return Err(lost());
        }
        // after a failed sync, a second one can tell of success although the data is gone
        if let Err(e) = self.image.sync_data() {
            self.unsynced = true;
            return Err(e.into());
        }
        target::save(&self.map_path, &self.map.text(self.place))?;
        self.saved = Instant::now();
        Ok(())
    }

    fn wait(&mut self, time: Duration) -> Result<(), End> {
        let start = Instant::now();
        while start.elapsed() < time {
            self.alive()?;
            std::thread::sleep(Duration::from_millis(10).min(time));
        }
        Ok(())
    }

    fn no_temperature(&mut self) {
        if !self.temp_warned {
            self.temp_warned = true;
            self.say.warning("temperature", "The disk does not tell its temperature, so Conqueror can't pause when it is hot.");
        }
    }

    fn cool(&mut self) -> Result<(), End> {
        if self.opts.max_temp == 0 || self.temp_read.is_some_and(|t| t.elapsed() < self.times.temp_every) {
            return Ok(());
        }
        if self.temperature.is_none() {
            self.no_temperature();
        }
        let Some(mut read) = self.temperature.take() else { return Ok(()) };
        let mut told = false;
        let result = loop {
            self.temp_read = Some(Instant::now());
            let now = read();
            let limit = if told { self.opts.max_temp.saturating_sub(5) } else { self.opts.max_temp.saturating_sub(1) };
            match now {
                Some(t) if t > limit => {
                    if !told {
                        told = true;
                        self.say.state("hot", Some(t));
                        if let Err(e) = self.save(true) {
                            break Err(e);
                        }
                    }
                    if let Err(e) = self.wait(self.times.temp_every) {
                        break Err(e);
                    }
                }
                other => {
                    if other.is_none() {
                        self.no_temperature();
                    }
                    break Ok(());
                }
            }
        };
        self.temperature = Some(read);
        if told {
            self.say.state("running", None);
            self.good_at = Instant::now();
        }
        result
    }

    fn throttle(&mut self, len: u64) -> Result<(), End> {
        let word = self.say.control.limit.load(Ordering::Relaxed);
        let limit = if word == u64::MAX { self.opts.max_rate } else { word };
        if limit == 0 {
            return Ok(());
        }
        let now = Instant::now();
        if self.due + Duration::from_secs(1) < now {
            self.due = now;
        }
        self.due += Duration::from_secs_f64((len as f64 / limit as f64).min(3600.0));
        while Instant::now() < self.due {
            self.alive()?;
            std::thread::sleep(Duration::from_millis(10).min(self.due.saturating_duration_since(Instant::now())));
        }
        Ok(())
    }

    fn pause(&mut self) -> Result<(), End> {
        if !self.say.control.paused.load(Ordering::Relaxed) {
            return Ok(());
        }
        self.save(true)?;
        self.say.state("paused", None);
        while self.say.control.paused.load(Ordering::Relaxed) {
            self.wait(Duration::from_millis(50))?;
        }
        self.say.state("running", None);
        self.good_at = Instant::now();
        Ok(())
    }

    /// The progress of the list of files.
    pub fn listing(&mut self, done: u64, total: u64) {
        if self.said.elapsed() >= self.times.say_every || done >= total {
            self.said = Instant::now();
            self.say.progress(json!({"phase": "files", "done": done, "total": total, "rate": 0}));
        }
    }

    fn report(&mut self, now: bool) {
        // the reads of the file systems have their own progress
        if self.planning || !now && self.said.elapsed() < self.times.say_every {
            return;
        }
        self.said = Instant::now();
        let total: u64 = self.domain.iter().map(|r| r.1 - r.0).sum();
        let done = self.map.count(DONE, &self.domain);
        let rate = self.rate.add(self.read_bytes);
        let left = total.saturating_sub(done).saturating_mul(1000).checked_div(rate).unwrap_or(0);
        let phase = match self.place.status {
            UNTRIMMED => "trim",
            UNSCRAPED => "scrape",
            BAD => "retry",
            _ => "copy",
        };
        let m = &self.map;
        self.say.progress(json!({"phase": phase, "pass": self.place.pass, "tier": self.place.tier, "done": done, "total": total, "rate": rate, "left_ms": left,
            "at": self.place.pos, "rescued": m.bytes(DONE), "bad": m.bytes(BAD), "failed": m.bytes(UNTRIMMED) + m.bytes(UNSCRAPED), "untried": m.bytes(UNTRIED),
            "errors": self.errors}));
        if self.opts.cells > 0 && (now || self.cells_said.elapsed() >= Duration::from_secs(1)) {
            self.cells_said = Instant::now();
            self.say.row(json!({"area": "map", "cells": self.map.cells(self.opts.cells)}));
        }
    }

    /// All that happens between two reads.
    pub fn tick(&mut self, len: u64) -> Result<(), End> {
        self.alive()?;
        self.report(false);
        self.save(false)?;
        self.pause()?;
        self.cool()?;
        if self.opts.rest_s > 0 && self.slow_since.is_some_and(|t| t.elapsed() >= self.times.slow_for) {
            self.save(true)?;
            self.say.state("rest", None);
            self.wait(Duration::from_secs(self.opts.rest_s))?;
            self.say.state("running", None);
            self.slow_since = None;
            self.good_at = Instant::now();
        }
        self.throttle(len)?;
        self.timed_out()
    }

    fn here(&mut self, status: u8, pass: u32, tier: usize, pos: u64) {
        self.place = Place { pos, status, pass, tier: tier as u32 };
    }

    /// One copy pass over the areas that are not tried. With `jump`, a bad or slow block makes a jump.
    fn copy_pass(&mut self, tier: usize, ranges: &[(u64, u64)], pass: u32, forward: bool, from: Option<u64>) -> Result<(), End> {
        let jump = pass < 3;
        let (sector, block) = (self.sector, self.opts.block);
        let first = LEAST_SKIP.max(block).next_multiple_of(sector);
        let most = (self.size / 100).clamp(LEAST_MOST_SKIP, MOST_SKIP).max(first) / sector * sector;
        let mut skip = first;
        let mut pos = from.unwrap_or(if forward { 0 } else { self.size });
        loop {
            let (a, b) = if forward {
                let Some((a, b)) = self.map.next(UNTRIED, pos, ranges) else { break };
                (a, b.min(a.saturating_add(block)))
            } else {
                let Some((a, b)) = self.map.prev(UNTRIED, pos, ranges) else { break };
                (a.max(b.saturating_sub(block).next_multiple_of(sector)), b)
            };
            self.here(UNTRIED, pass, tier, if forward { a } else { b });
            let got = self.attempt(a, b - a, if b - a <= sector { BAD } else { UNTRIMMED })?;
            if jump && got != (Got::Good { slow: false }) {
                pos = if forward { b.saturating_add(skip) } else { a.saturating_sub(skip) };
                skip = skip.saturating_mul(2).min(most);
            } else {
                pos = if forward { b } else { a };
                skip = first;
            }
            self.place.pos = pos.min(self.size);
            self.tick(b - a)?;
        }
        Ok(())
    }

    /// One sector at the start of `a..b`, or at its end.
    fn edge(&self, a: u64, b: u64, forward: bool) -> (u64, u64) {
        if forward {
            (a, (a + self.sector).min(b))
        } else {
            (((b - 1) / self.sector * self.sector).max(a), b)
        }
    }

    /// Reads each failed block from both ends up to its first bad sector. The middle goes to the scrape.
    fn trim(&mut self, tier: usize, ranges: &[(u64, u64)]) -> Result<(), End> {
        let mut from = 0;
        while let Some((mut a, mut b)) = self.map.next(UNTRIMMED, from, ranges) {
            from = b;
            for forward in [true, false] {
                while a < b {
                    let (x, y) = self.edge(a, b, forward);
                    self.here(UNTRIMMED, 1, tier, x);
                    let got = self.attempt(x, y - x, BAD)?;
                    if forward {
                        a = y;
                    } else {
                        b = x;
                    }
                    self.tick(y - x)?;
                    if got == Got::Bad {
                        break;
                    }
                }
            }
            // only the part that is still a failed block
            for (x, y, s) in self.map.within(a, b) {
                if s == UNTRIMMED {
                    self.map.set(x, y, UNSCRAPED);
                }
            }
        }
        Ok(())
    }

    /// Reads each sector of `state` one time.
    fn sectors(&mut self, tier: usize, ranges: &[(u64, u64)], state: u8, pass: u32, forward: bool, from: Option<u64>) -> Result<(), End> {
        let mut pos = from.unwrap_or(if forward { 0 } else { self.size });
        loop {
            let found = if forward { self.map.next(state, pos, ranges) } else { self.map.prev(state, pos, ranges) };
            let Some((a, b)) = found else { break };
            let (x, y) = self.edge(a, b, forward);
            self.here(state, pass, tier, if forward { x } else { y });
            self.attempt(x, y - x, BAD)?;
            pos = if forward { y } else { x };
            self.place.pos = pos;
            self.tick(y - x)?;
        }
        Ok(())
    }

    fn end_of_phase(&mut self) -> Result<(), End> {
        if self.doubt > 0 {
            self.probe()?;
        }
        self.save(true)
    }

    /// All phases over the groups of areas. `resume`: the place of the last run.
    pub fn run(&mut self, tiers: &[Ranges], resume: Place) -> Result<(), End> {
        let reverse = self.opts.reverse;
        let phases = self.opts.phases;
        // the copy passes, one group of areas after the other
        let copying = resume.status == UNTRIED;
        for (t, ranges) in tiers.iter().enumerate() {
            let at = if copying { (resume.tier as usize).min(tiers.len() - 1) } else { 0 };
            if t < at {
                continue;
            }
            let (first_pass, mut from) = if copying && t == at { (resume.pass.min(3), Some(resume.pos)) } else { (1, None) };
            let last = if phases == Phases::Quick { 2 } else { 3 };
            for pass in first_pass..=last {
                let forward = (pass != 2) != reverse;
                self.copy_pass(t, ranges, pass, forward, from.take())?;
            }
        }
        // a saved place can have left areas behind it. The quick passes leave the areas that they jumped over.
        if phases != Phases::Quick {
            for (t, ranges) in tiers.iter().enumerate() {
                if self.map.next(UNTRIED, 0, ranges).is_some() {
                    self.copy_pass(t, ranges, 3, !reverse, None)?;
                }
            }
        }
        self.end_of_phase()?;
        if phases >= Phases::Trim {
            for (t, ranges) in tiers.iter().enumerate() {
                self.trim(t, ranges)?;
            }
            self.end_of_phase()?;
        }
        if phases >= Phases::Scrape {
            for (t, ranges) in tiers.iter().enumerate() {
                self.sectors(t, ranges, UNSCRAPED, 1, !reverse, None)?;
            }
            self.end_of_phase()?;
        }
        if phases == Phases::All {
            let retrying = resume.status == BAD;
            let first = if retrying { resume.pass.max(1) } else { 1 };
            for pass in first..=self.opts.retries {
                // one pass forward, the next one backward
                let forward = (pass % 2 == 1) != reverse;
                let at = if retrying && pass == first { (resume.tier as usize).min(tiers.len() - 1) } else { 0 };
                for (t, ranges) in tiers.iter().enumerate().skip(at) {
                    let from = (retrying && pass == first && t == at).then_some(resume.pos);
                    self.sectors(t, ranges, BAD, pass, forward, from)?;
                }
                self.end_of_phase()?;
            }
        }
        self.place = Place::default();
        self.place.status = if phases == Phases::All { DONE } else { UNTRIED };
        Ok(())
    }

    /// The last save and the last words of a run.
    pub fn finish(&mut self) -> Result<(), End> {
        self.report(true);
        self.save(true)
    }
}
