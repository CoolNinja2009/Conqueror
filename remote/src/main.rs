//! ConquerorRemote.exe --pipe \\.\pipe\ConquerorRemote-<id> --parent <pid> [--test-root <folder>]
//!
//! Conqueror starts this process on first use. The process makes the pipe (only this Windows user can open it),
//! accepts one client, checks that the client is the parent process, and serves it until the pipe closes.
#![windows_subsystem = "windows"]
#![deny(unsafe_code)]

use std::path::PathBuf;
use std::process::ExitCode;

const PIPE_PREFIX: &str = r"\\.\pipe\ConquerorRemote-";

fn main() -> ExitCode {
    let mut pipe = None;
    let mut parent = None;
    let mut test_root = None;
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--pipe" => pipe = args.next(),
            "--parent" => parent = args.next().and_then(|p| p.parse::<u32>().ok()),
            "--test-root" => test_root = args.next().map(PathBuf::from),
            _ => return ExitCode::from(2),
        }
    }
    let (Some(pipe), Some(parent)) = (pipe, parent) else { return ExitCode::from(2) };
    if !pipe.starts_with(PIPE_PREFIX) || pipe.len() > 200 {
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
        match tokio::time::timeout(std::time::Duration::from_secs(60), server.connect()).await {
            Ok(Ok(())) => {}
            _ => return ExitCode::from(5),
        }
        // Only the process that started this one may talk to it.
        if conqueror_remote::win::pipe_client_pid(&server).ok() != Some(parent) {
            return ExitCode::from(6);
        }
        conqueror_remote::server::serve(server, test_root).await;
        ExitCode::SUCCESS
    })
}
