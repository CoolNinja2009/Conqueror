//! ConquerorDiskWrite: the disk writer of Conqueror (docs/notes/disks-write-protocol.md). Without an option: one request line on the
//! input, events on the output. Only ConquerorAdmin starts it so. `session` (Linux, as root through pkexec): the plans and runs of the
//! Disks view. A path of a disk never comes from the client there.
use std::io::Write;
use std::process::ExitCode;
use std::sync::{Arc, Mutex};

use conqueror_disk::job::{send, Fail, Out};
use conqueror_disk::write;

fn main() -> ExitCode {
    // a panic message must not mix with the events
    std::panic::set_hook(Box::new(|info| eprintln!("{info}")));
    let out: Out = Arc::new(Mutex::new(Box::new(std::io::stdout()) as Box<dyn Write + Send>));
    let refuse = |code: &str, message: &str| {
        send(&out, &serde_json::json!({"event": "error", "code": code, "message": message}));
        ExitCode::FAILURE
    };
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    if args.len() == 1 && args[0] == "session" {
        return match host() {
            Ok(host) => {
                write::session::serve(std::io::stdin(), out, host);
                ExitCode::SUCCESS
            }
            Err(e) => refuse(e.code, &e.text),
        };
    }
    if !args.is_empty() {
        return refuse("protocol", "The disk writer has only the option session.");
    }
    let (line, control) = match write::input(std::io::stdin()) {
        Ok(r) => r,
        Err(e) => return refuse(e.code, &e.text),
    };
    let request = match write::parse(&line) {
        Ok(r) => r,
        Err(e) => return refuse(e.code, &e.text),
    };
    match run(&request, &line, &control, &out) {
        Some(true) => ExitCode::SUCCESS,
        Some(false) => ExitCode::FAILURE,
        None => refuse("unsupported", "The disk writer doesn't work on this system."),
    }
}

/// The disks of a session: files in a build for tests without administrator rights, else the disks of Linux.
fn host() -> Result<Arc<dyn write::session::Host>, Fail> {
    if !conqueror_disk::sys::elevated() {
        #[cfg(feature = "devtools")]
        return Ok(Arc::new(write::files::FilesHost));
        #[allow(unreachable_code)]
        return Err(Fail::new("denied", "The disk writer needs administrator rights."));
    }
    #[cfg(target_os = "linux")]
    {
        write::linux_host::guard();
        return Ok(Arc::new(write::linux_host::LinuxHost));
    }
    #[allow(unreachable_code)]
    Err(Fail::unsupported("On this system, ConquerorAdmin has the session."))
}

/// The disks of the request: files in a build for tests without administrator rights, else the real ones.
fn run(request: &write::Request, line: &str, control: &write::Control, out: &Out) -> Option<bool> {
    #[cfg(feature = "devtools")]
    if !conqueror_disk::sys::elevated() && request.is_files() {
        return Some(write::run(&write::files::Files { sector: request.sector() }, line, control, out));
    }
    let _ = request;
    #[cfg(windows)]
    return Some(write::run(&write::win::Windows, line, control, out));
    #[cfg(target_os = "linux")]
    return Some(write::run(&write::linux::Linux, line, control, out));
    #[allow(unreachable_code)]
    None
}
