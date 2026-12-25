//! ConquerorDiskWrite: clones disks, restores images and writes partition tables (docs/notes/disks-write-protocol.md). This module
//! is the only code of the crate that writes to a disk or sends it a command that removes data, and only the second program has it (feature `write`).
use std::io::{BufRead, BufReader, Read, Write};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::atomic::Ordering;
use std::sync::Arc;

use serde_json::{json, Map, Value};

use crate::job::{Fail, Out};

pub mod care;
mod change;
mod content;
mod convert;
pub mod dev;
mod dynamic;
mod edit;
pub mod erase;
mod fatfill;
#[cfg(any(feature = "devtools", test))]
pub mod files;
mod ids;
pub mod iscsi;
pub mod keys;
mod kinds;
mod layout;
#[cfg(target_os = "linux")]
pub mod linux;
#[cfg(target_os = "linux")]
pub mod linux_host;
#[cfg(target_os = "linux")]
mod linux_net;
mod logical;
pub mod media;
mod mkext4;
mod mkfat;
mod exfat_sector;
pub mod newpc;
mod multi;
pub mod newpc_logs;
pub mod pc_start;
pub mod rescue_menu;
mod start_entries;
mod win_start;
pub mod win_usb;
pub mod ntfs_fit;
mod pi;
mod plan;
pub mod pools;
pub mod purge;
mod repair;
mod repair_fs;
mod request;
mod run;
pub mod session;
mod source;
pub mod start;
pub mod tables;
#[cfg(windows)]
pub mod win;

pub use request::{parse, Request};
pub use run::Control;

const LINE: u64 = 4 << 20;

impl Fail {
    /// A check that refuses the job. The event has its id.
    fn check(id: &str, text: impl Into<String>) -> Fail {
        Fail::new("check", format!("{}\u{0}{id}", text.into()))
    }
}

fn event(out: &Out, name: &str, body: Value) {
    let mut o = Map::new();
    o.insert("event".into(), json!(name));
    if let Value::Object(m) = body {
        o.extend(m);
    }
    // not `job::send`: its limit is the one of the reads
    let mut line = Value::Object(o).to_string();
    line.push('\n');
    let mut to = out.lock().unwrap_or_else(|e| e.into_inner());
    let _ = to.write_all(line.as_bytes()).and_then(|()| to.flush());
}

fn end(out: &Out, e: &Fail) {
    if e.code == "stopped" {
        event(out, "stopped", json!({"resumable": true}));
        return;
    }
    let mut body = match e.text.split_once('\u{0}') {
        Some((text, check)) => json!({"code": e.code, "message": text, "check": check}),
        None => json!({"code": e.code, "message": e.text}),
    };
    if let Some(m) = body["message"].as_str().filter(|m| m.len() > 2000) {
        body["message"] = json!(m.chars().take(500).collect::<String>());
    }
    event(out, "error", body);
}

/// The event `plan` of a request.
fn plan_event(sys: &dyn dev::Sys, request: &Request) -> Result<Value, Fail> {
    let plan = plan::make(sys, request)?;
    let checks: Vec<Value> = plan.checks.iter().map(|c| json!({"id": c.id, "status": c.status, "detail": c.detail, "fix": c.fix})).collect();
    Ok(json!({
        "event": "plan",
        "op": request.op.name(),
        "plan": plan.hash(request),
        "can_apply": plan.can_apply(),
        "loses_data": plan.loses_data() && request.op != request::Op::Compare,
        "steps": plan.steps_json(request),
        "parts": plan.parts_json(),
        "min": plan.min,
        "checks": checks,
    }))
}

fn answer(sys: &dyn dev::Sys, request: &Request, control: &Control, out: &Out) -> Result<(), Fail> {
    if let request::Source::PcStart(w) = &request.source {
        pc_start::answer(sys, request, w, control, out)?;
    } else if let Some(c) = &request.change {
        let (name, body) = if request.apply { ("done", change::apply(sys, request, c, control, out)?) } else { ("plan", change::plan_json(sys, request, c)?.0) };
        event(out, name, body);
    } else if let request::Source::Media(w) = &request.source {
        let (name, body) = if request.apply { ("done", media::apply(sys, request, w, control, out)?) } else { ("plan", media::plan_json(sys, request, w, control, out)?) };
        event(out, name, body);
    } else if request.op == request::Op::Identify {
        event(out, "done", plan::identify(sys, &request.targets[0].path)?);
    } else if request.apply {
        let done = run::job(sys, request, control, out)?;
        event(out, "done", done);
    } else {
        event(out, "plan", plan_event(sys, request)?);
    }
    Ok(())
}

/// One run: the request in `line`. The last event is `plan`, `done`, `stopped` or `error`. True when the job did what was asked.
pub fn run(sys: &dyn dev::Sys, line: &str, control: &Control, out: &Out) -> bool {
    let result = catch_unwind(AssertUnwindSafe(|| answer(sys, &parse(line)?, control, out)));
    let result = result.unwrap_or_else(|_| Err(Fail::new("engine", "The writer had a fault and stopped. The target may be incomplete.")));
    match result {
        Ok(()) => true,
        Err(e) => {
            end(out, &e);
            false
        }
    }
}

/// The request line of a run. The rest of the input has `stop`, `pause` and `resume`, and its end is a stop.
pub fn input(input: impl Read + Send + 'static) -> Result<(String, Arc<Control>), Fail> {
    let mut input = BufReader::new(input);
    let mut line = Vec::new();
    input.by_ref().take(LINE).read_until(b'\n', &mut line)?;
    if line.last() != Some(&b'\n') && line.len() as u64 == LINE {
        return Err(Fail::protocol("The request is too long."));
    }
    let line = String::from_utf8(line).map_err(|_| Fail::protocol("The request is not UTF-8."))?;
    let control = Arc::new(Control::default());
    let shared = control.clone();
    std::thread::spawn(move || {
        let mut more = Vec::new();
        loop {
            more.clear();
            if !matches!(input.by_ref().take(64).read_until(b'\n', &mut more), Ok(n) if n > 0) {
                shared.stop.store(true, Ordering::Relaxed);
                return;
            }
            match more.trim_ascii() {
                b"stop" => shared.stop.store(true, Ordering::Relaxed),
                b"pause" => shared.pause.store(true, Ordering::Relaxed),
                b"resume" => shared.pause.store(false, Ordering::Relaxed),
                _ => {}
            }
        }
    });
    Ok((line.trim().to_string(), control))
}

/// Random bytes of the system.
pub fn system_random(buf: &mut [u8]) -> Result<(), Fail> {
    #[cfg(windows)]
    {
        use windows_sys::Win32::Security::Cryptography::{BCryptGenRandom, BCRYPT_USE_SYSTEM_PREFERRED_RNG};
        // SAFETY: the buffer lives until the end of the call.
        let status = unsafe { BCryptGenRandom(std::ptr::null_mut(), buf.as_mut_ptr(), buf.len() as u32, BCRYPT_USE_SYSTEM_PREFERRED_RNG) };
        if status != 0 {
            return Err(Fail::new("engine", "The system gives no random numbers."));
        }
    }
    #[cfg(unix)]
    std::io::Read::read_exact(&mut std::fs::File::open("/dev/urandom")?, buf)?;
    Ok(())
}
