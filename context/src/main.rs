//! ConquerorContext.exe: the command line of the context profiler.

use conqueror_context::{profile, Options};
use std::path::PathBuf;
use std::process::ExitCode;

const USAGE: &str = "Use: ConquerorContext profile <path>... [--json <file>] [--redact] [--top <n>] [--prices <file>] [--each] [--min-calls <n>]\n\
       ConquerorContext version\n\
A path is a transcript file, a session folder or a project folder.\n\
--json writes the full report to a file. --redact replaces each path with a hash. --top gives the number of\n\
evidence items for each finding (default 10). --prices replaces the built-in price table.\n\
--each gives one row for each path and a total. --min-calls <n> puts the paths with fewer calls into one row.";

fn fail(msg: &str) -> ExitCode {
    eprintln!("Error: {msg}");
    ExitCode::from(2)
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    match args.first().map(String::as_str) {
        Some("version") => {
            println!("ConquerorContext {}", env!("CARGO_PKG_VERSION"));
            ExitCode::SUCCESS
        }
        Some("profile") => run_profile(&args[1..]),
        _ => {
            eprintln!("{USAGE}");
            ExitCode::from(2)
        }
    }
}

fn run_profile(args: &[String]) -> ExitCode {
    let mut paths: Vec<PathBuf> = Vec::new();
    let mut json_out: Option<PathBuf> = None;
    let mut prices_file: Option<PathBuf> = None;
    let mut opts = Options::default();
    let mut i = 0;
    while i < args.len() {
        let a = args[i].as_str();
        let mut value = |name: &str| -> Result<String, String> {
            i += 1;
            args.get(i).cloned().ok_or_else(|| format!("{name} needs a value"))
        };
        let r: Result<(), String> = match a {
            "--json" => value("--json").map(|v| json_out = Some(PathBuf::from(v))),
            "--prices" => value("--prices").map(|v| prices_file = Some(PathBuf::from(v))),
            "--top" => value("--top").and_then(|v| v.parse().map(|n| opts.top = n).map_err(|_| "--top needs a number".to_string())),
            "--min-calls" => value("--min-calls").and_then(|v| v.parse().map(|n| opts.min_calls = n).map_err(|_| "--min-calls needs a number".to_string())),
            "--each" => {
                opts.each = true;
                Ok(())
            }
            "--redact" => {
                opts.redact = true;
                Ok(())
            }
            _ if a.starts_with("--") => Err(format!("unknown option {a}")),
            _ => {
                paths.push(PathBuf::from(a));
                Ok(())
            }
        };
        if let Err(e) = r {
            return fail(&e);
        }
        i += 1;
    }
    if paths.is_empty() {
        return fail("give at least one path");
    }
    let prices_text = match &prices_file {
        Some(p) => match std::fs::read_to_string(p) {
            Ok(t) => Some(t),
            Err(e) => return fail(&format!("{}: {e}", p.display())),
        },
        None => None,
    };
    let report = match profile(&paths, &opts, prices_text.as_deref()) {
        Ok(r) => r,
        Err(e) => return fail(&e),
    };
    print!("{}", report.text);
    if let Some(p) = json_out {
        let body = serde_json::to_string_pretty(&report.json).unwrap_or_default();
        if let Err(e) = std::fs::write(&p, body) {
            return fail(&format!("{}: {e}", p.display()));
        }
    }
    ExitCode::SUCCESS
}
