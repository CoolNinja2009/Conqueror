//! The real program, killed at moments that nothing chooses, then started again.
mod copy_common;
use copy_common::*;
use serde_json::{json, Value};
use std::io::{BufRead, BufReader, Write};
use std::process::{Child, ChildStdin, Command, Stdio};
use std::sync::mpsc::{channel, Receiver};
use std::time::{Duration, Instant};

struct Program {
    child: Child,
    input: ChildStdin,
    events: Receiver<Value>,
}
impl Drop for Program {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

impl Program {
    fn start(env: &Env) -> Program {
        let mut child = Command::new(env!("CARGO_BIN_EXE_ConquerorDisk")).arg("copy").arg("--jobs").arg(env.path("jobs")).stdin(Stdio::piped()).stdout(Stdio::piped()).spawn().unwrap();
        let input = child.stdin.take().unwrap();
        let output = BufReader::new(child.stdout.take().unwrap());
        let (send, events) = channel();
        std::thread::spawn(move || {
            for line in output.lines().map_while(Result::ok) {
                if send.send(serde_json::from_str(&line).unwrap()).is_err() {
                    break;
                }
            }
        });
        let p = Program { child, input, events };
        assert_eq!(p.next()["event"], "ready");
        p
    }
    fn next(&self) -> Value {
        self.events.recv_timeout(Duration::from_secs(10)).expect("no answer")
    }
    fn send(&mut self, op: &str, args: Value) {
        writeln!(self.input, "{}", json!({"v": 1, "id": 1, "req": "read", "op": op, "args": args})).unwrap();
    }
    fn answer(&mut self, op: &str, args: Value) -> (Vec<Value>, Value) {
        self.send(op, args);
        let mut rows = Vec::new();
        loop {
            let e = self.next();
            match e["event"].as_str() {
                Some("row") => rows.push(e),
                Some("done" | "error" | "stopped") => return (rows, e),
                _ => {}
            }
        }
    }
}

#[test]
fn kills_at_random_moments_lose_nothing() {
    let seed = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos() as u64;
    for (round, mode) in ["copy", "move"].into_iter().enumerate() {
        let env = Env::new("kill");
        let all: Vec<(String, Vec<u8>)> = (0..24).map(|i| (format!("f{}/{i}", i % 3), data(i, if i % 8 == 0 { 700_000 } else { 9000 }))).collect();
        for (name, bytes) in &all {
            env.write(&format!("s/{name}"), bytes);
        }
        let mut program = Program::start(&env);
        let (_, plan) = program.answer("copy_plan", json!({"sources": [env.text("s")], "targets": [env.text("t"), env.text("u")], "mode": mode}));
        let job = plan["job"].as_str().unwrap().to_string();
        let start = Instant::now();
        let mut kills = 0;
        let done = loop {
            // a limit makes the work long enough to be in the middle of it
            program.send("copy_run", json!({"job": job, "limit": 8_000_000}));
            let wait = Duration::from_millis((data(seed.wrapping_add(kills + round as u64 * 100), 1)[0] as u64) + 10);
            let until = Instant::now() + wait;
            let mut finished = None;
            while let Ok(e) = program.events.recv_timeout(until.saturating_duration_since(Instant::now())) {
                if matches!(e["event"].as_str(), Some("done" | "error")) {
                    finished = Some(e);
                    break;
                }
            }
            if let Some(e) = finished {
                break e;
            }
            drop(program);
            kills += 1;
            // no name has other bytes, and each file of the source is somewhere complete
            for (name, bytes) in &all {
                for t in ["t", "u"] {
                    let p = format!("{t}/s/{name}");
                    assert!(!env.exists(&p) || &env.read(&p) == bytes, "seed {seed}: {p}");
                }
                if !env.exists(&format!("s/{name}")) {
                    assert_eq!(mode, "move");
                    let aside = std::fs::read_dir(env.path(&format!("s/{name}")).parent().unwrap()).into_iter().flatten().flatten().any(|e| std::fs::read(e.path()).is_ok_and(|b| &b == bytes));
                    assert!(aside || (env.exists(&format!("t/s/{name}")) && env.exists(&format!("u/s/{name}"))), "seed {seed}: {name} is lost");
                }
            }
            program = Program::start(&env);
            assert!(start.elapsed() < Duration::from_secs(40), "seed {seed}: no end after {kills} kills");
        };
        assert_eq!(done["event"], "done", "seed {seed}: {done}");
        assert_eq!(done["failed"], 0, "seed {seed}: {done}");
        for (name, bytes) in &all {
            assert_eq!(&env.read(&format!("t/s/{name}")), bytes, "seed {seed}");
            assert_eq!(&env.read(&format!("u/s/{name}")), bytes, "seed {seed}");
            assert_eq!(env.exists(&format!("s/{name}")), mode == "copy", "seed {seed}: {name}");
        }
        assert!(env.parts().is_empty(), "seed {seed}: {:?}", env.parts());
        let (jobs, _) = program.answer("copy_jobs", json!({}));
        assert_eq!(jobs[0]["state"], "done");
    }
}

/// A kill leaves a job that says "interrupted", and a second process waits for the first one to end.
#[test]
fn interrupted_and_busy() {
    let env = Env::new("interrupted");
    env.write("s/a", &data(1, 2_000_000));
    let mut first = Program::start(&env);
    let (_, plan) = first.answer("copy_plan", json!({"sources": [env.text("s")], "targets": [env.text("t")]}));
    let job = plan["job"].as_str().unwrap().to_string();
    first.send("copy_run", json!({"job": job, "limit": 500_000}));
    loop {
        if first.next()["event"] == "progress" {
            break;
        }
    }
    let mut second = Program::start(&env);
    assert_eq!(second.answer("copy_jobs", json!({})).1["code"], "busy");
    drop(first);
    let (rows, _) = second.answer("copy_jobs", json!({}));
    assert_eq!(rows[0]["state"], "interrupted");
    assert!(!env.exists("t/s/a"));
    assert_eq!(second.answer("copy_run", json!({"job": job})).1["checked"], 1);
}
