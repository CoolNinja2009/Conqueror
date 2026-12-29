//! ConquerorRemote.exe --pipe \\.\pipe\ConquerorRemote-<id> --parent <pid> [--test-root <folder>]
//!
//! ConquerorRemote.exe --downloads: continues the downloads after the last window closed (dl/share.rs).
//!
//! On Linux the pipe is a socket in the runtime folder of the user: --pipe /run/user/1000/conqueror/ConquerorRemote-<id>.
//!
//! Conqueror starts this process on first use. The process makes the pipe (only this Windows user can open it),
//! accepts one client, checks that the client is the parent process, and serves it until the pipe closes.
#![cfg_attr(windows, windows_subsystem = "windows")]
#![deny(unsafe_code)]

use std::path::PathBuf;
use std::process::ExitCode;

#[cfg(windows)]
fn good_pipe(p: &str) -> bool {
    p.starts_with(r"\\.\pipe\ConquerorRemote-") && p.len() <= 200
}
#[cfg(unix)]
fn good_pipe(p: &str) -> bool {
    p.starts_with('/') && p.contains("/ConquerorRemote-") && p.len() < 108
}

fn main() -> ExitCode {
    let mut pipe = None;
    let mut parent = None;
    let mut test_root = None;
    let mut args = std::env::args().skip(1);
    // Setup: --state <folder> --quit ends a process that finishes downloads.
    let all: Vec<String> = std::env::args().skip(1).collect();
    if let [state, dir, quit] = all.as_slice() {
        if state == "--state" && quit == "--quit" {
            conqueror_remote::dl::share::quit_alone(&PathBuf::from(dir).join("downloads"));
            return ExitCode::SUCCESS;
        }
    }
    if std::env::args().nth(1).as_deref() == Some("--downloads") {
        let Ok(rt) = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build() else { return ExitCode::from(3) };
        rt.block_on(conqueror_remote::dl::share::Shared::new(conqueror_remote::dl::default_dir()).run_alone());
        return ExitCode::SUCCESS;
    }
    while let Some(a) = args.next() {
        match a.as_str() {
            "--pipe" => pipe = args.next(),
            "--parent" => parent = args.next().and_then(|p| p.parse::<u32>().ok()),
            "--test-root" => test_root = args.next().map(PathBuf::from),
            _ => return ExitCode::from(2),
        }
    }
    let (Some(pipe), Some(parent)) = (pipe, parent) else { return ExitCode::from(2) };
    if !good_pipe(&pipe) {
        return ExitCode::from(2);
    }
    let rt = match tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build() {
        Ok(rt) => rt,
        Err(_) => return ExitCode::from(3),
    };
    rt.block_on(async move {
        let server = match conqueror_remote::win::create_pipe(&pipe) {
            Ok(s) => s,
            Err(_) => return ExitCode::from(4),
        };
        // The parent connects at once; a pipe that nobody opens in a minute is a failed start.
        #[cfg(windows)]
        match tokio::time::timeout(std::time::Duration::from_secs(60), server.connect()).await {
            Ok(Ok(())) => {}
            _ => return ExitCode::from(5),
        }
        #[cfg(unix)]
        let server = match tokio::time::timeout(std::time::Duration::from_secs(60), server.accept()).await {
            Ok(Ok(s)) => s, // the socket has no name from here on
            _ => return ExitCode::from(5),
        };
        // Only the process that started this one may talk to it.
        if conqueror_remote::win::pipe_client_pid(&server).ok() != Some(parent) {
            return ExitCode::from(6);
        }
        conqueror_remote::server::serve(server, test_root).await;
        ExitCode::SUCCESS
    })
}
