//! The loop of `ConquerorDisk serve` and `ConquerorDisk copy`: one JSON request in each line, one thread for each read.
use serde_json::{json, Map, Value};
use std::collections::HashMap;
use std::io::{BufRead, BufReader, Read};
use std::process::ExitCode;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

use crate::job::{send, Control, DiskRef, Fail, Job, Out, PartRef};

const LINE: u64 = 65536;
const MOST: usize = 8;

/// The function of one operation.
pub type Run = Box<dyn FnOnce(&Job) -> Result<Value, Fail> + Send>;

/// Gives the function of an operation by its name.
pub type Find = Box<dyn Fn(&str) -> Option<Run>>;

/// What a program of this loop can do.
pub struct Program {
    /// The operation with this name, or None.
    pub find: Find,
    /// The longest request line.
    pub line: u64,
    /// The most requests in work at the same time.
    pub most: usize,
    /// `read_say` talks to a request in work.
    pub say: bool,
}

/// Each operation of the protocol.
fn operation(name: &str) -> Option<Run> {
    let run: fn(&Job) -> Result<Value, Fail> = match name {
        "facts" => crate::facts::run,
        "identify" => crate::ident::run,
        "fs_list" => crate::image::ops::fs_list,
        "fs_read" => crate::image::ops::fs_read,
        "fs_extract" => crate::image::ops::fs_extract,
        "table" => crate::table::run,
        "boot" => crate::boot::run,
        "sectors" => crate::sectors::run,
        "map" => crate::map::run_map,
        "who" => crate::map::run_who,
        "file" => crate::map::run_file,
        "scan" => crate::scan::run,
        "speed" => crate::speed::run,
        "speed_file" => crate::speed::run_file,
        "smart" => crate::smart::run,
        "selftest" => crate::smart::run_selftest,
        "check" => crate::check::run,
        "events" => crate::events::run,
        "rescue" => crate::rescue::run,
        "rescue_info" => crate::rescue::saved::info,
        "rescue_mark" => crate::rescue::saved::mark,
        "rescue_report" => crate::rescue::saved::report,
        "media_info" => crate::media::run_info,
        "media_check" => crate::media::run_check,
        "start_entries" => crate::uefi_sys::run,
        _ => crate::recover::operation(name)?,
    };
    Some(Box::new(run))
}

pub fn run(images: bool) -> ExitCode {
    serve(std::io::stdin().lock(), Arc::new(Mutex::new(Box::new(std::io::stdout()))), images);
    ExitCode::SUCCESS
}

/// `ConquerorDisk image`: the same loop with the operations of the images only.
pub fn run_image(images: bool) -> ExitCode {
    listen(std::io::stdin().lock(), Arc::new(Mutex::new(Box::new(std::io::stdout()))), images, true);
    ExitCode::SUCCESS
}

/// Reads requests until the end of the input. All reads stop before it returns.
pub fn serve(input: impl Read, out: Out, images: bool) {
    let find = |n: &str| operation(n).or_else(|| image_operation(n, true));
    run_loop(input, out, images, &Program { find: Box::new(find), line: LINE, most: MOST, say: true });
}

/// The operations of the images. `disk`: only the ones that read a disk with rights.
fn image_operation(name: &str, disk: bool) -> Option<Run> {
    // a recovery from an image needs no rights
    crate::image::ops::operation(name, disk).or_else(|| crate::recover::operation(name)).map(|run| Box::new(run) as Run)
}

/// The loop of both modes. `image`: the mode of the images.
pub fn listen(input: impl Read, out: Out, images: bool, image: bool) {
    if !image {
        return serve(input, out, images);
    }
    run_loop(input, out, images, &Program { find: Box::new(|n| image_operation(n, false)), line: LINE, most: MOST, say: true });
}

/// The loop for the operations of `program`.
pub fn run_loop(input: impl Read, out: Out, images: bool, program: &Program) {
    send(&out, &json!({"event": "ready", "v": 1, "engine": concat!("ConquerorDisk ", env!("CARGO_PKG_VERSION"))}));
    type Running = HashMap<i64, (Arc<AtomicBool>, Arc<Control>)>;
    let running: Arc<Mutex<Running>> = Arc::default();
    let mut threads: Vec<std::thread::JoinHandle<()>> = Vec::new();
    let mut input = BufReader::new(input);
    loop {
        let mut line = Vec::new();
        match input.by_ref().take(program.line).read_until(b'\n', &mut line) {
            Ok(0) | Err(_) => break,
            Ok(_) => {}
        }
        if line.last() != Some(&b'\n') && line.len() as u64 == program.line {
            error(&out, 0, &Fail::protocol("The request is too long."));
            break;
        }
        while matches!(line.last(), Some(b'\n' | b'\r')) {
            line.pop();
        }
        if line.is_empty() {
            continue;
        }
        threads.retain(|t| !t.is_finished());
        let parsed = parse(&line, images, program);
        // a request can have a password
        zeroize::Zeroize::zeroize(&mut line);
        let (id, request) = match parsed {
            Ok(r) => r,
            Err((id, e)) => {
                error(&out, id, &e);
                continue;
            }
        };
        let (run, disk, part, args) = match request {
            Request::Run(r) => r,
            Request::Stop => {
                if let Some((stop, _)) = running.lock().unwrap().get(&id) {
                    stop.store(true, Ordering::Relaxed);
                }
                continue;
            }
            Request::Say(word, value) => {
                if let Some((_, c)) = running.lock().unwrap().get(&id) {
                    match word.as_str() {
                        "pause" => c.paused.store(true, Ordering::Relaxed),
                        "resume" => c.paused.store(false, Ordering::Relaxed),
                        "first" => c.first.store(true, Ordering::Relaxed),
                        _ => c.limit.store(value, Ordering::Relaxed),
                    }
                }
                continue;
            }
        };
        let stop = Arc::new(AtomicBool::new(false));
        {
            let r = running.lock().unwrap();
            let refuse = if r.contains_key(&id) {
                Some(Fail::protocol("A read with this id is in work."))
            } else if r.len() >= program.most {
                Some(Fail::new("busy", "Too many reads are in work."))
            } else {
                None
            };
            if let Some(e) = refuse {
                drop(r);
                error(&out, id, &e);
                continue;
            }
        }
        let job = Job::new(id, disk, part, args, stop.clone(), out.clone());
        running.lock().unwrap().insert(id, (stop, job.control.clone()));
        let (running, out) = (running.clone(), out.clone());
        threads.push(std::thread::spawn(move || {
            let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| run(&job)))
                .unwrap_or_else(|_| Err(Fail::new("engine", "The read failed inside Conqueror.")));
            running.lock().unwrap().remove(&id);
            match result {
                Ok(v) => job.event("done", v),
                Err(e) if e.code == "stopped" => job.event("stopped", json!({})),
                Err(e) => error(&out, id, &e),
            }
        }));
    }
    for (stop, _) in running.lock().unwrap().values() {
        stop.store(true, Ordering::Relaxed);
    }
    for t in threads {
        let _ = t.join();
    }
}

fn error(out: &Out, id: i64, e: &Fail) {
    let mut text = e.text.clone();
    if text.len() > 2000 {
        text = text.chars().take(500).collect();
    }
    send(out, &json!({"event": "error", "id": id, "code": e.code, "message": text}));
}

type Work = (Run, Option<DiskRef>, Option<PartRef>, Map<String, Value>);

enum Request {
    Run(Work),
    Stop,
    /// A word of `read_say` and its value.
    Say(String, u64),
}

fn parse(line: &[u8], images: bool, program: &Program) -> Result<(i64, Request), (i64, Fail)> {
    let bad = |id: i64, t: &str| (id, Fail::protocol(t));
    let v: Value = serde_json::from_slice(line).map_err(|_| bad(0, "The request is not JSON."))?;
    let o = v.as_object().ok_or_else(|| bad(0, "The request is not an object."))?;
    let id = o.get("id").and_then(Value::as_i64).filter(|i| *i > 0).ok_or_else(|| bad(0, "The request has no id."))?;
    if o.get("v").and_then(Value::as_i64) != Some(1) {
        return Err(bad(id, "The version is not 1."));
    }
    let say = program.say && o.get("req").and_then(Value::as_str) == Some("read_say");
    let extra: &[&str] = if say { &["word", "value"] } else { &[] };
    if let Some(k) = o.keys().find(|k| !["v", "id", "req", "op", "disk", "part", "args"].contains(&k.as_str()) && !extra.contains(&k.as_str())) {
        return Err((id, Fail::protocol(format!("Unknown member: {k}."))));
    }
    match o.get("req").and_then(Value::as_str) {
        Some("read_stop") => return Ok((id, Request::Stop)),
        Some("read") => {}
        Some("read_say") if say => {
            let word = o.get("word").and_then(Value::as_str).filter(|w| ["pause", "resume", "first", "limit"].contains(w)).ok_or_else(|| bad(id, "Unknown word."))?;
            let value = o.get("value").and_then(Value::as_u64);
            if word == "limit" && value.is_none() {
                return Err(bad(id, "The limit is not a whole number."));
            }
            return Ok((id, Request::Say(word.into(), value.unwrap_or(0))));
        }
        _ => return Err(bad(id, "Unknown request.")),
    }
    let run = o.get("op").and_then(Value::as_str).and_then(|n| (program.find)(n)).ok_or_else(|| bad(id, "Unknown operation."))?;
    let disk = match o.get("disk") {
        None | Some(Value::Null) => None,
        Some(Value::Object(d)) => Some(disk_ref(d, images).ok_or_else(|| bad(id, "The disk of the request is not valid."))?),
        _ => return Err(bad(id, "The disk of the request is not valid.")),
    };
    let part = match o.get("part") {
        None | Some(Value::Null) => None,
        Some(p) => {
            let n = |k: &str| p.get(k).and_then(Value::as_u64);
            match (n("number"), n("start"), n("length")) {
                (Some(number), Some(start), Some(length)) if number <= 1024 => Some(PartRef { number: number as u32, start, length }),
                _ => return Err(bad(id, "The partition of the request is not valid.")),
            }
        }
    };
    let args = match o.get("args") {
        None | Some(Value::Null) => Map::new(),
        Some(Value::Object(a)) => a.clone(),
        _ => return Err(bad(id, "The arguments are not an object.")),
    };
    Ok((id, Request::Run((run, disk, part, args))))
}

pub(crate) fn disk_ref(d: &Map<String, Value>, images: bool) -> Option<DiskRef> {
    let text = |k: &str| d.get(k).and_then(Value::as_str).unwrap_or("").to_string();
    if let Some(path) = d.get("image") {
        let sector = d.get("sector").map_or(Some(512), Value::as_u64).filter(|s| [512, 1024, 2048, 4096].contains(s))?;
        return images.then(|| path.as_str().map(|p| DiskRef { image: Some((p.into(), sector as u32)), ..Default::default() }))?;
    }
    Some(DiskRef {
        number: d.get("number").and_then(Value::as_i64).unwrap_or(-1),
        path: text("path"),
        serial: text("serial"),
        model: text("model"),
        size: d.get("size").and_then(Value::as_u64)?,
        image: None,
    })
}
