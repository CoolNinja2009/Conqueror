//! ConquerorDisk: reads disks for the Disks view of Conqueror. The protocol is docs/notes/disks-read-protocol.md.
use std::process::ExitCode;

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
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
            eprintln!("usage: ConquerorDisk serve | image | version");
            ExitCode::from(2)
        }
    }
}
