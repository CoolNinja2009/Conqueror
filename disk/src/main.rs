//! ConquerorDisk: reads disks for the Disks view of Conqueror (docs/notes/disks-read-protocol.md), and copies files with a check of
//! each file (docs/notes/disks-copy-protocol.md).
use std::process::ExitCode;

fn main() -> ExitCode {
    let os: Vec<std::ffi::OsString> = std::env::args_os().skip(1).collect();
    if let [copy, jobs, folder] = os.as_slice() {
        if copy == "copy" && jobs == "--jobs" {
            return conqueror_disk::copy::run(std::path::Path::new(folder));
        }
    }
    let args: Vec<String> = os.iter().map(|a| a.to_string_lossy().into_owned()).collect();
    let words: Vec<&str> = args.iter().map(String::as_str).collect();
    match words.as_slice() {
        ["version"] => {
            println!("ConquerorDisk {}", env!("CARGO_PKG_VERSION"));
            ExitCode::SUCCESS
        }
        ["serve"] => conqueror_disk::serve::run(false),
        ["serve", "--images"] if conqueror_disk::sys::elevated() => {
            eprintln!("--images is only for tests without administrator rights");
            ExitCode::from(2)
        }
        ["serve", "--images"] => conqueror_disk::serve::run(true),
        ["image"] => conqueror_disk::serve::run_image(false),
        ["image", "--images"] if conqueror_disk::sys::elevated() => {
            eprintln!("--images is only for tests without administrator rights");
            ExitCode::from(2)
        }
        ["image", "--images"] => conqueror_disk::serve::run_image(true),
        _ => {
            eprintln!("usage: ConquerorDisk serve | copy --jobs <folder> | image | version");
            ExitCode::from(2)
        }
    }
}
