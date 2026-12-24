//! ZFS: the state of the pools, and the start and the stop of a check (scrub). Conqueror makes no other change of ZFS.
use serde_json::{json, Map, Value};

use super::{call, gone, id_of, step, Plan, System};
use crate::job::Fail;

struct Pool {
    name: String,
    guid: String,
    size: u64,
    used: u64,
    health: String,
}
fn is_name(s: &str) -> bool {
    s.len() < 256 && s.starts_with(|c: char| c.is_ascii_alphabetic()) && s.bytes().all(|b| b.is_ascii_alphanumeric() || b"_.:-".contains(&b))
}
fn is_guid(s: &str) -> bool {
    !s.is_empty() && s.len() <= 20 && s.bytes().all(|b| b.is_ascii_digit())
}
fn pools(text: &str) -> Vec<Pool> {
    text.lines()
        .filter_map(|l| {
            let mut w = l.split('\t');
            let (name, guid) = (w.next()?, w.next()?);
            let mut n = || w.next()?.trim().parse::<u64>().ok();
            let (size, used) = (n().unwrap_or(0), n().unwrap_or(0));
            let health = w.next()?.trim().to_string();
            (is_name(name) && is_guid(guid)).then(|| Pool { name: name.into(), guid: guid.into(), size, used, health })
        })
        .collect()
}
fn read(sys: &dyn System) -> Result<Vec<Pool>, Fail> {
    Ok(pools(&call(sys, "zpool", &["list", "-H", "-p", "-o", "name,guid,size,allocated,health"], &[0])?.out))
}

/// (state, percent or -1, the text about errors) of `zpool status`.
fn scan(text: &str) -> (&'static str, f64, String) {
    let line = |k: &str| text.lines().map(str::trim).position(|l| l.starts_with(k));
    let lines: Vec<&str> = text.lines().map(str::trim).collect();
    let mut state = "";
    let mut done = -1.0;
    if let Some(at) = line("scan:") {
        let first = lines[at];
        state = if first.contains("in progress") {
            if first.contains("resilver") { "copies" } else { "running" }
        } else if first.contains("canceled") {
            "stopped"
        } else if first.contains("paused") {
            "paused"
        } else if first.contains("repaired") || first.contains("resilvered") {
            "done"
        } else {
            ""
        };
        if matches!(state, "running" | "copies" | "paused") {
            let hit = lines[at..].iter().take(4).find_map(|l| l.split(',').find(|p| p.contains("% done")));
            done = hit.and_then(|p| p.trim().split('%').next()?.trim().parse().ok()).unwrap_or(-1.0);
        }
    }
    let errors = line("errors:").map(|i| lines[i]["errors:".len()..].trim()).filter(|e| *e != "No known data errors").unwrap_or_default();
    (state, done, errors.chars().filter(|c| !c.is_control()).take(200).collect())
}

pub(super) fn state(sys: &dyn System, row: &dyn Fn(Value)) -> Result<(), Fail> {
    if !sys.have("zpool") {
        return Ok(());
    }
    for p in read(sys)? {
        let (state, done, errors) = scan(&sys.run("zpool", &["status", &p.name]).map(|r| r.out).unwrap_or_default());
        row(json!({"event": "row", "kind": "zpool", "name": p.name, "uuid": p.guid, "size": p.size, "used": p.used, "health": p.health, "scrub": {"state": state, "percent": done, "errors": errors}}));
    }
    Ok(())
}

pub(super) fn plan(sys: &dyn System, op: &str, args: &Map<String, Value>, plan: &mut Plan) -> Result<(), Fail> {
    if !sys.have("zpool") {
        return Ok(());          // the plan has the check
    }
    let id = id_of(args, "pool", is_guid)?;
    let p = read(sys)?.into_iter().find(|p| p.guid == id).ok_or_else(|| gone("The ZFS pool"))?;
    let now = scan(&sys.run("zpool", &["status", &p.name])?.out).0;
    plan.facts.insert("name".into(), json!(p.name));
    if op == "zfs_scrub" {
        if matches!(now, "running" | "copies") {
            plan.fail("state", "The pool checks or copies data already.");
        }
        plan.steps.push(step("zpool", &["scrub", &p.name]));
    } else {
        if !matches!(now, "running" | "paused") {
            plan.fail("state", "No check runs now.");
        }
        plan.steps.push(step("zpool", &["scrub", "-s", &p.name]));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_list() {
        let l = pools("tank\t1234567890123456789\t1000\t10\tONLINE\n-bad\t1\t1\t1\tONLINE\nx\tabc\t1\t1\tONLINE\n");
        assert_eq!((l.len(), l[0].name.as_str(), l[0].size, l[0].used, l[0].health.as_str()), (1, "tank", 1000, 10, "ONLINE"));
    }
    #[test]
    fn the_check() {
        let run = "  pool: tank\n state: ONLINE\n  scan: scrub in progress since Sun Jul 25 16:07:49 2021\n\t374G scanned at 1.2G/s, 200G issued at 100M/s, 3.48T total\n\t0B repaired, 5.61% done, 09:44:52 to go\nconfig:\n\nerrors: No known data errors\n";
        assert_eq!(scan(run), ("running", 5.61, String::new()));
        assert_eq!(scan("  scan: scrub repaired 0B in 00:00:10 with 0 errors on Sun\nerrors: 3 data errors, use '-v' for a list\n"), ("done", -1.0, "3 data errors, use '-v' for a list".into()));
        assert_eq!(scan("  scan: scrub canceled on Sun\n").0, "stopped");
        assert_eq!(scan("  scan: none requested\n").0, "");
        assert_eq!(scan("  scan: resilver in progress since x\n\t1G resilvered, 10.00% done, 1 to go\n"), ("copies", 10.0, String::new()));
    }
}
