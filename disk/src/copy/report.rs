//! `copy_report`: the report of a job as HTML, CSV or text. It never replaces a file.
use std::fs::File;
use std::io::{self, BufWriter, Write};

use serde_json::{json, Value};

use super::store::{read_job, read_log, read_plan, Action, What};
use super::util::*;
use super::Copier;
use crate::job::{Fail, Job};
use crate::sys::copy as sys;

const HEAD: [&str; 7] = ["Source", "Target", "Size", "Result", "Hash", "Code", "Message"];

fn html(s: &str) -> String {
    s.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;").replace('"', "&quot;")
}

/// A spreadsheet must not read a name as a formula.
fn csv(s: &str) -> String {
    let guard = if s.starts_with(['=', '+', '-', '@', '\t', '\r']) { "'" } else { "" };
    format!("\"{guard}{}\"", s.replace('"', "\"\""))
}

fn plain(s: &str) -> String {
    s.chars().map(|c| if c.is_control() { ' ' } else { c }).collect()
}

pub fn run(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["job", "format", "file"])?;
    let (_, dir) = copier.job_dir(job)?;
    let format = job.text("format")?;
    if !["html", "csv", "text"].contains(&format) {
        return Err(Fail::protocol("format is not valid."));
    }
    let file = sys::long(job.text("file")?).ok_or_else(|| Fail::protocol("file is not an absolute path."))?;
    let meta = read_job(&dir).ok_or_else(|| fail("gone"))?;
    let items = read_plan(&dir).map_err(|e| fail_of(&e, "read"))?;
    let log = read_log(&dir).map_err(|e| fail_of(&e, "read"))?;
    let roots: Vec<&str> = meta["targets"].as_array().into_iter().flatten().map(|t| t["path"].as_str().unwrap_or("")).collect();
    let title = meta["request"]["title"].as_str().filter(|t| !t.is_empty()).unwrap_or("Copy");
    let state = meta["state"].as_str().unwrap_or("");

    let new = File::create_new(&file).map_err(|e| match e.kind() {
        io::ErrorKind::AlreadyExists => Fail::new("io", "A file with this name is already there."),
        _ => fail_of(&e, "write"),
    })?;
    let mut w = BufWriter::new(new);
    let mut write = || -> io::Result<()> {
        match format {
            "html" => {
                writeln!(w, "<!doctype html>\n<meta charset=\"utf-8\">\n<title>{}</title>", html(title))?;
                writeln!(w, "<style>body{{font:14px sans-serif}}td,th{{border:1px solid #999;padding:2px 6px;text-align:left}}table{{border-collapse:collapse}}</style>")?;
                writeln!(w, "<h1>{}</h1>\n<p>State: {}</p>\n<table>", html(title), html(state))?;
                writeln!(w, "<tr>{}</tr>", HEAD.map(|h| format!("<th>{h}</th>")).concat())?;
            }
            "csv" => writeln!(w, "\u{feff}{}\r", HEAD.map(csv).join(","))?,
            _ => writeln!(w, "{}\nState: {}\n{}", plain(title), state, HEAD.join("\t"))?,
        }
        for i in &items {
            for (k, d) in i.dest.iter().enumerate() {
                let t = if i.what == What::Delete { i.target } else { k };
                let logged = log.of(i.n, t);
                let failed_plan = d.code.as_deref();
                if i.what == What::Folder && failed_plan.is_none() && logged.is_none_or(|s| s.state != "failed") {
                    continue;
                }
                let rel = logged.map(|s| s.to.as_str()).filter(|s| !s.is_empty()).unwrap_or(&d.to);
                let root = roots.get(t).copied().unwrap_or("").trim_end_matches(['\\', '/']);
                let target = format!("{root}{}{}", std::path::MAIN_SEPARATOR, rel.replace('/', std::path::MAIN_SEPARATOR_STR));
                let result = match (logged.map(|s| s.state.as_str()), d.action) {
                    (Some(s), _) => s,
                    _ if failed_plan.is_some() => "failed",
                    (None, Action::Same) => "same",
                    (None, Action::Skip) => "skipped",
                    (None, Action::Delete) => "only in the target",
                    _ => "not done",
                };
                let code = logged.map(|s| s.code.as_str()).filter(|c| !c.is_empty()).or(failed_plan).unwrap_or("");
                let warnings = log.warnings.iter().filter(|w| w.0 == i.n && w.1 == t).map(|w| w.2.as_str());
                let message: Vec<&str> = logged.map(|s| s.text.as_str()).into_iter().chain(warnings).filter(|s| !s.is_empty()).collect();
                let source = if i.what == What::Delete { "" } else { &i.path };
                let cells = [source.to_string(), target, i.size.to_string(), result.to_string(), logged.map_or(String::new(), |s| s.hash.clone()), code.to_string(), message.join(" ")];
                match format {
                    "html" => writeln!(w, "<tr>{}</tr>", cells.map(|c| format!("<td>{}</td>", html(&c))).concat())?,
                    "csv" => writeln!(w, "{}\r", cells.map(|c| csv(&c)).join(","))?,
                    _ => writeln!(w, "{}", cells.map(|c| plain(&c)).join("\t"))?,
                }
            }
        }
        if format == "html" {
            writeln!(w, "</table>")?;
        }
        w.flush()
    };
    let result = write();
    drop(w);
    if let Err(e) = result {
        // a part of a report must not look like a report, and its name must be free for the next try
        let _ = std::fs::remove_file(&file);
        return Err(fail_of(&e, "write"));
    }
    Ok(json!({"file": sys::show(&file)}))
}
