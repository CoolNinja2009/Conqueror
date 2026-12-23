//! The real program as a child process.
use super::*;
use std::io::{BufRead, BufReader, Write};
use std::process::{Child, ChildStdin, Command, Stdio};
use std::sync::mpsc::{channel, Receiver};
use std::time::Duration;

pub struct Program {
    pub child: Child,
    pub input: ChildStdin,
    pub events: Receiver<Value>,
}
impl Drop for Program {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

impl Program {
    pub fn start(env: &Env) -> Program {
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
    pub fn next(&self) -> Value {
        self.events.recv_timeout(Duration::from_secs(10)).expect("no answer")
    }
    pub fn send(&mut self, op: &str, args: Value) {
        writeln!(self.input, "{}", json!({"v": 1, "id": 1, "req": "read", "op": op, "args": args})).unwrap();
    }
    pub fn answer(&mut self, op: &str, args: Value) -> (Vec<Value>, Value) {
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
