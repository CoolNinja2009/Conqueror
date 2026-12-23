//! ConquerorDiskWrite: the disk writer of Conqueror (docs/notes/disks-write-protocol.md). It takes no option: one request line on the
//! input, events on the output. Only ConquerorAdmin starts it.
use std::io::Write;
use std::process::ExitCode;
use std::sync::{Arc, Mutex};

use conqueror_disk::job::{send, Out};
use conqueror_disk::write;

fn main() -> ExitCode {
    // a panic message must not mix with the events
    std::panic::set_hook(Box::new(|info| eprintln!("{info}")));
    let out: Out = Arc::new(Mutex::new(Box::new(std::io::stdout()) as Box<dyn Write + Send>));
    let refuse = |code: &str, message: &str| {
        send(&out, &serde_json::json!({"event": "error", "code": code, "message": message}));
        ExitCode::FAILURE
    };
    if std::env::args().len() > 1 {
        return refuse("protocol", "The disk writer takes no option.");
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
