//! The files of a job: `job.json`, `plan.jsonl` and `log.jsonl`. Each line of a `.jsonl` file is complete or ignored.
use std::collections::HashMap;
use std::fs::{self, File, OpenOptions};
use std::io::{self, BufRead, BufReader, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::time::Instant;

use serde_json::{json, Value};

use super::util::now_ms;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum What {
    File,
    Folder,
    Link,
    Delete,
}
impl What {
    pub fn name(self) -> &'static str {
        match self {
            What::File => "file",
            What::Folder => "folder",
            What::Link => "link",
            What::Delete => "delete",
        }
    }
}

/// What the run does for one item at one target.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Action {
    Copy,
    Replace,
    KeepBoth,
    Skip,
    Same,
    Delete,
    Link,
}
impl Action {
    pub fn name(self) -> &'static str {
        match self {
            Action::Copy => "copy",
            Action::Replace => "replace",
            Action::KeepBoth => "keep_both",
            Action::Skip => "skip",
            Action::Same => "same",
            Action::Delete => "delete",
            Action::Link => "link",
        }
    }
    fn parse(s: &str) -> Option<Action> {
        [Action::Copy, Action::Replace, Action::KeepBoth, Action::Skip, Action::Same, Action::Delete, Action::Link].into_iter().find(|a| a.name() == s)
    }
    /// The run writes to the target.
    pub fn writes(self) -> bool {
        matches!(self, Action::Copy | Action::Replace | Action::KeepBoth | Action::Link)
    }
}

#[derive(Debug, Clone)]
pub struct Dest {
    pub action: Action,
    /// The path below the target, with `/`.
    pub to: String,
    /// The size and time of the file that `replace` replaces.
    pub old: Option<(u64, i64)>,
    /// Why the plan leaves this item out.
    pub code: Option<String>,
}

#[derive(Debug, Clone)]
pub struct Item {
    pub n: u32,
    pub what: What,
    /// The full path of the source. For a delete: the path below the target.
    pub path: String,
    pub size: u64,
    pub mtime: i64,
    /// One for each target. A delete has one, for the target `target`.
    pub dest: Vec<Dest>,
    pub target: usize,
    /// A delete of a folder: it goes only when it is empty.
    pub folder: bool,
}

impl Item {
    pub fn to_json(&self) -> Value {
        let dest: Vec<Value> = self.dest.iter().map(|d| json!({"a": d.action.name(), "to": d.to, "old": d.old.map(|o| json!([o.0, o.1])), "code": d.code})).collect();
        json!({"n": self.n, "kind": self.what.name(), "path": self.path, "size": self.size, "mtime": self.mtime, "dest": dest, "target": self.target, "dir": self.folder})
    }
    pub fn from_json(v: &Value) -> Option<Item> {
        let what = match v["kind"].as_str()? {
            "file" => What::File,
            "folder" => What::Folder,
            "link" => What::Link,
            "delete" => What::Delete,
            _ => return None,
        };
        let dest = v["dest"].as_array()?.iter().map(|d| {
            Some(Dest {
                action: Action::parse(d["a"].as_str()?)?,
                to: d["to"].as_str()?.to_string(),
                old: d["old"].as_array().and_then(|o| Some((o.first()?.as_u64()?, o.get(1)?.as_i64()?))),
                code: d["code"].as_str().map(str::to_string),
            })
        });
        Some(Item {
            n: u32::try_from(v["n"].as_u64()?).ok()?,
            what,
            path: v["path"].as_str()?.to_string(),
            size: v["size"].as_u64()?,
            mtime: v["mtime"].as_i64()?,
            dest: dest.collect::<Option<Vec<_>>>()?,
            target: v["target"].as_u64().unwrap_or(0) as usize,
            folder: v["dir"] == true,
        })
    }
}

/// The last state of an item at a target.
#[derive(Debug, Clone, Default)]
pub struct State {
    /// "copied", "checked", "failed", "deleted", and for a delete of a mirror "confirmed" or "kept".
    pub state: String,
    pub hash: String,
    pub code: String,
    pub text: String,
    /// The name, when it is not the one of the plan.
    pub to: String,
    /// The size and time of the source at its read.
    pub size: u64,
    pub mtime: i64,
    /// A move keeps the source: something of it did not come along.
    pub keep: bool,
    /// The file has zeros where the source could not be read.
    pub damaged: bool,
}

#[derive(Debug, Default)]
pub struct Log {
    pub states: HashMap<(u32, usize), State>,
    pub warnings: Vec<(u32, usize, String)>,
}

impl Log {
    pub fn of(&self, n: u32, t: usize) -> Option<&State> {
        self.states.get(&(n, t))
    }
    pub fn done(&self, n: u32, t: usize) -> bool {
        self.of(n, t).is_some_and(|s| matches!(s.state.as_str(), "copied" | "checked"))
    }
    fn take(&mut self, v: &Value) -> Option<()> {
        let n = u32::try_from(v["n"].as_u64()?).ok()?;
        let t = v["t"].as_u64()? as usize;
        let text = |k: &str| v[k].as_str().unwrap_or("").to_string();
        if v["state"] == "warning" {
            self.warnings.push((n, t, text("text")));
        } else {
            let s = State { state: text("state"), hash: text("hash"), code: text("code"), text: text("text"), to: text("to"), size: v["size"].as_u64().unwrap_or(0), mtime: v["mtime"].as_i64().unwrap_or(0), keep: v["keep"] == true, damaged: v["damaged"] == true };
            self.states.insert((n, t), s);
        }
        Some(())
    }
}

/// The lines of a `.jsonl` file that are complete and are JSON.
fn lines(path: &Path, mut take: impl FnMut(Value)) -> io::Result<()> {
    let file = match File::open(path) {
        Ok(f) => f,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(()),
        Err(e) => return Err(e),
    };
    let mut r = BufReader::new(file);
    let mut line = Vec::new();
    loop {
        line.clear();
        if r.read_until(b'\n', &mut line)? == 0 {
            return Ok(());
        }
        if line.last() == Some(&b'\n') {
            if let Ok(v) = serde_json::from_slice(&line) {
                take(v);
            }
        }
    }
}

pub fn read_plan(dir: &Path) -> io::Result<Vec<Item>> {
    let mut out = Vec::new();
    lines(&dir.join("plan.jsonl"), |v| out.extend(Item::from_json(&v)))?;
    Ok(out)
}
pub fn read_log(dir: &Path) -> io::Result<Log> {
    let mut log = Log::default();
    lines(&dir.join("log.jsonl"), |v| {
        log.take(&v);
    })?;
    Ok(log)
}

/// Writes a new version of a file: a temporary file, a flush, a rename.
pub fn write_whole(path: &Path, bytes: &[u8]) -> io::Result<()> {
    let mut name = path.file_name().unwrap_or_default().to_os_string();
    name.push(".tmp");
    let tmp = path.with_file_name(name);
    let mut f = File::create(&tmp)?;
    f.write_all(bytes)?;
    f.sync_all()?;
    drop(f);
    fs::rename(&tmp, path)
}

pub fn read_job(dir: &Path) -> Option<Value> {
    let v: Value = serde_json::from_slice(&fs::read(dir.join("job.json")).ok()?).ok()?;
    (v["v"] == 1 && v["request"].is_object()).then_some(v)
}
pub fn write_job(dir: &Path, v: &Value) -> io::Result<()> {
    write_whole(&dir.join("job.json"), v.to_string().as_bytes())
}

/// The log of a run. It adds to the log that is there.
pub struct Writer {
    file: File,
    flushed: Instant,
    pub log: Log,
}
impl Writer {
    pub fn open(dir: &Path) -> io::Result<Writer> {
        let log = read_log(dir)?;
        let path: PathBuf = dir.join("log.jsonl");
        let mut file = OpenOptions::new().read(true).append(true).create(true).open(path)?;
        // a line that a crash cut must not join the next one
        if file.seek(SeekFrom::End(0))? > 0 {
            file.seek(SeekFrom::End(-1))?;
            let mut last = [0u8];
            file.read_exact(&mut last)?;
            if last != *b"\n" {
                file.write_all(b"\n")?;
            }
        }
        Ok(Writer { file, flushed: Instant::now(), log })
    }
    pub fn line(&mut self, mut v: Value) -> io::Result<()> {
        v["time"] = json!(now_ms());
        self.log.take(&v);
        self.file.write_all(format!("{v}\n").as_bytes())?;
        if self.flushed.elapsed().as_millis() >= 1000 {
            self.flush()?;
        }
        Ok(())
    }
    pub fn flush(&mut self) -> io::Result<()> {
        self.flushed = Instant::now();
        self.file.sync_data()
    }
}
