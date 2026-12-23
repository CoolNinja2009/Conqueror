//! The progress, the speed limit, the stop and the pause of one run.
use std::sync::atomic::Ordering;
use std::time::{Duration, Instant};

use serde_json::json;

use crate::job::Job;

/// Why the work on a file ends before its end.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Abort {
    Stop,
    Pause,
}

pub struct Meter<'a> {
    pub job: &'a Job,
    pub total: u64,
    pub done: u64,
    pub files: u64,
    pub file: String,
    pub phase: &'static str,
    pub limited: Option<String>,
    limit: u64,
    /// The bytes that the limit still permits, and the time of the last refill.
    budget: f64,
    refill: Instant,
    said: Option<Instant>,
    said_done: u64,
    rate: f64,
}

impl<'a> Meter<'a> {
    pub fn new(job: &'a Job, limit: u64) -> Meter<'a> {
        Meter { job, total: 0, done: 0, files: 0, file: String::new(), phase: "copy", limited: None, limit, budget: 0.0, refill: Instant::now(), said: None, said_done: 0, rate: 0.0 }
    }

    pub fn check(&self) -> Result<(), Abort> {
        if self.job.stop.load(Ordering::Relaxed) {
            Err(Abort::Stop)
        } else if self.job.control.paused.load(Ordering::Relaxed) {
            Err(Abort::Pause)
        } else {
            Ok(())
        }
    }

    /// Counts bytes of work, and says it at most five times in one second.
    pub fn add(&mut self, n: u64) {
        self.done = self.done.saturating_add(n);
        self.say(false);
    }

    pub fn say(&mut self, now: bool) {
        let since = self.said.map_or(Duration::from_secs(1), |s| s.elapsed());
        if !now && since < Duration::from_millis(200) {
            return;
        }
        if self.said.is_some() && since >= Duration::from_millis(50) {
            let last = self.done.saturating_sub(self.said_done) as f64 / since.as_secs_f64();
            self.rate = if self.rate == 0.0 { last } else { self.rate * 0.8 + last * 0.2 };
        }
        self.said = Some(Instant::now());
        self.said_done = self.done;
        let paused = self.phase == "paused" || self.phase == "waiting";
        let left = if paused || self.rate < 1.0 { 0 } else { (self.total.saturating_sub(self.done) as f64 / self.rate * 1000.0) as u64 };
        self.job.event("progress", super::util::clip(json!({"phase": self.phase, "done": self.done.min(self.total), "total": self.total,
            "rate": if paused { 0 } else { self.rate as u64 }, "files": self.files, "file": self.file, "left_ms": left, "limited": self.limited})));
    }

    /// Waits as long as the limit for the speed asks. `n`: the bytes that were just read.
    pub fn throttle(&mut self, n: u64) -> Result<(), Abort> {
        let word = self.job.control.limit.load(Ordering::Relaxed);
        let limit = if word == u64::MAX { self.limit } else { word };
        if limit == 0 {
            self.budget = 0.0;
            self.refill = Instant::now();
            return Ok(());
        }
        self.budget -= n as f64;
        loop {
            // at most a quarter of a second of bytes is saved for later
            let add = self.refill.elapsed().as_secs_f64() * limit as f64;
            self.refill = Instant::now();
            self.budget = (self.budget + add).min(limit as f64 / 4.0);
            if self.budget >= 0.0 {
                return Ok(());
            }
            self.check()?;
            let word = self.job.control.limit.load(Ordering::Relaxed);
            if word != u64::MAX && word != limit {
                self.budget = 0.0;
                return Ok(());
            }
            std::thread::sleep(Duration::from_secs_f64((-self.budget / limit as f64).min(0.05)));
            self.say(false);
        }
    }
}
