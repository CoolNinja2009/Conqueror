//! Tests of the context profiler. Each test makes a small trace in a temporary folder with the helper
//! below. No real transcript is in the repository.

use conqueror_context::calib;
use conqueror_context::carry;
use conqueror_context::detect::{self, Detection};
use conqueror_context::prices::PriceTable;
use conqueror_context::reader::{self, Dataset, Item};
use conqueror_context::util::Redactor;
use conqueror_context::{profile, Options};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};

// ---------------------------------------------------------------------------------------------------------
// The trace builder.

fn tmp(name: &str) -> PathBuf {
    let d = std::env::temp_dir().join("conqueror-context-tests").join(format!("{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}

fn ts(secs: u64) -> String {
    format!("2026-12-01T{:02}:{:02}:{:02}.000Z", secs / 3600, secs / 60 % 60, secs % 60)
}

#[derive(Clone, Copy)]
struct U {
    input: u64,
    cw5: u64,
    cw1: u64,
    cr: u64,
    out: u64,
}

impl U {
    fn new(cr: u64, cw5: u64, out: u64) -> U {
        U { input: 0, cw5, cw1: 0, cr, out }
    }
    fn json(&self) -> Value {
        json!({
            "input_tokens": self.input, "output_tokens": self.out,
            "cache_creation_input_tokens": self.cw5 + self.cw1, "cache_read_input_tokens": self.cr,
            "cache_creation": { "ephemeral_5m_input_tokens": self.cw5, "ephemeral_1h_input_tokens": self.cw1 },
        })
    }
}

struct Trace {
    session: String,
    version: String,
    lines: Vec<String>,
    n: u64,
    req_ref: Option<String>,
}

impl Trace {
    fn new(session: &str) -> Trace {
        Trace { session: session.to_string(), version: "2.1.350".to_string(), lines: Vec::new(), n: 0, req_ref: None }
    }

    fn uuid(&mut self) -> String {
        self.n += 1;
        format!("{}-uuid-{}", self.session, self.n)
    }

    fn raw(&mut self, s: &str) {
        self.lines.push(s.to_string());
    }

    fn push(&mut self, v: Value) {
        self.lines.push(v.to_string());
    }

    /// One call with one line for each content block (a thinking block, then the tool uses).
    fn call_with(&mut self, id: &str, model: &str, secs: u64, usage: Value, tools: &[(&str, &str, Value)]) {
        let mut blocks = vec![json!({"type": "thinking", "thinking": ""})];
        for (tid, name, input) in tools {
            blocks.push(json!({"type": "tool_use", "id": tid, "name": name, "input": input}));
        }
        if tools.is_empty() {
            blocks.push(json!({"type": "text", "text": "done"}));
        }
        for b in blocks {
            let uuid = self.uuid();
            self.push(json!({
                "type": "assistant", "uuid": uuid, "requestRef": self.req_ref, "sessionId": self.session, "version": self.version, "timestamp": ts(secs),
                "message": { "id": id, "model": model, "role": "assistant", "content": [b], "usage": usage },
            }));
        }
    }

    fn call(&mut self, id: &str, model: &str, secs: u64, u: U, tools: &[(&str, &str, Value)]) {
        self.call_with(id, model, secs, u.json(), tools);
    }

    fn result(&mut self, tool_use_id: &str, text: &str, is_error: bool) {
        let uuid = self.uuid();
        self.push(json!({
            "type": "user", "uuid": uuid, "sessionId": self.session, "version": self.version, "timestamp": ts(0),
            "message": { "role": "user", "content": [
                { "type": "tool_result", "tool_use_id": tool_use_id, "content": text, "is_error": is_error } ] },
        }));
    }

    fn user_text(&mut self, text: &str) {
        let uuid = self.uuid();
        self.push(json!({
            "type": "user", "uuid": uuid, "sessionId": self.session, "version": self.version, "timestamp": ts(0),
            "message": { "role": "user", "content": text },
        }));
    }

    fn compact(&mut self) {
        let uuid = self.uuid();
        self.push(json!({
            "type": "system", "subtype": "compact_boundary", "uuid": uuid, "sessionId": self.session, "version": self.version,
            "compactMetadata": { "trigger": "auto", "preTokens": 5000, "postTokens": 500 },
        }));
    }

    /// A call with one tool and its result.
    #[allow(clippy::too_many_arguments)]
    fn step(&mut self, n: u64, secs: u64, u: U, tool: &str, input: Value, text: &str, is_error: bool) {
        let tid = format!("{}-tu{n}", self.session);
        self.call(&format!("{}-m{n}", self.session), "claude-opus-5-5", secs, u, &[(&tid, tool, input)]);
        self.result(&tid, text, is_error);
    }

    fn write(&self, path: &Path) {
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(path, self.lines.join("\n") + "\n").unwrap();
    }

    fn write_main(&self, dir: &Path) {
        self.write(&dir.join(format!("{}.jsonl", self.session)));
    }

    fn write_agent(&self, dir: &Path, session: &str, agent: &str) {
        self.write(&dir.join(session).join("subagents").join(format!("agent-{agent}.jsonl")));
    }
}

fn load(dir: &Path) -> Dataset {
    reader::read_files(&reader::collect_files(&[dir.to_path_buf()]).unwrap())
}

fn detect_all(dir: &Path) -> Detection {
    detect::run(&load(dir), 10, &Redactor { on: false })
}

fn count(d: &Detection, name: &str) -> u64 {
    d.findings.iter().find(|f| f.name == name).unwrap().count
}

fn read_input(path: &str) -> Value {
    json!({ "file_path": path })
}

fn calls_of(ds: &Dataset) -> Vec<&reader::Call> {
    ds.threads.iter().flat_map(|t| t.items.iter()).filter_map(|i| if let Item::Call(c) = i { Some(c) } else { None }).collect()
}

fn u0() -> U {
    U::new(1000, 100, 10)
}

// ---------------------------------------------------------------------------------------------------------
// The reader.

#[test]
fn reader_removes_duplicates_across_two_files() {
    let dir = tmp("dedupe");
    let mut main = Trace::new("sess1");
    main.step(1, 0, u0(), "Bash", json!({"command": "ls"}), "out", false);
    main.write_main(&dir);
    // The subagent file repeats the lines of its parent (same message ID, same user UUID) and has one call of its own.
    let mut sub = Trace::new("sess1");
    sub.lines = main.lines.clone();
    sub.n = 100;
    sub.call("sub-m1", "claude-opus-5-5", 5, u0(), &[]);
    sub.write_agent(&dir, "sess1", "abcd");
    let ds = load(&dir);
    let calls = calls_of(&ds);
    assert_eq!(calls.len(), 2, "each message ID is counted one time");
    assert_eq!(ds.facts.calls, 2);
    // The repeated call is owned by the main thread (read first).
    let main_thread = ds.threads.iter().find(|t| t.is_main()).unwrap();
    assert!(main_thread.items.iter().any(|i| matches!(i, Item::Call(c) if c.id == "sess1-m1")));
    let sub_thread = ds.threads.iter().find(|t| !t.is_main()).unwrap();
    assert_eq!(sub_thread.agent.as_deref(), Some("abcd"));
    assert_eq!(sub_thread.items.iter().filter(|i| matches!(i, Item::Call(_))).count(), 1);
    // Removed: 2 assistant lines (thinking and tool_use) and 1 user line of the repeated call.
    assert_eq!(ds.facts.duplicate_lines, 3);
    assert_eq!(ds.facts.tool_results, 1);
    let total: u64 = calls.iter().map(|c| c.billed.output).sum();
    assert_eq!(total, 20);
}

#[test]
fn reader_merges_blocks_and_counts_usage_once() {
    let dir = tmp("merge");
    let mut t = Trace::new("s");
    t.call("m1", "claude-opus-5-5", 0, U::new(500, 50, 7), &[("tu1", "Read", read_input("a.c")), ("tu2", "Read", read_input("b.c"))]);
    t.write_main(&dir);
    let ds = load(&dir);
    let calls = calls_of(&ds);
    assert_eq!(calls.len(), 1);
    assert_eq!(calls[0].billed.output, 7);
    assert_eq!(calls[0].tools.len(), 2);
    assert_eq!(ds.facts.merged_lines, 2, "three block lines make one call");
    assert_eq!(ds.facts.duplicate_lines, 0);
}

#[test]
fn reader_uses_the_sum_of_iterations_for_billing() {
    let dir = tmp("iterations");
    let mut t = Trace::new("s");
    let mut u = U::new(1000, 100, 10).json();
    u["iterations"] = json!([
        { "input_tokens": 0, "output_tokens": 4, "cache_creation_input_tokens": 100, "cache_read_input_tokens": 1000 },
        { "input_tokens": 0, "output_tokens": 8, "cache_creation_input_tokens": 100, "cache_read_input_tokens": 1000 },
    ]);
    t.call_with("m1", "claude-opus-5-5", 0, u, &[]);
    // A call whose iterations have the same sum as the top level.
    let mut same = U::new(1000, 100, 10).json();
    same["iterations"] = json!([{ "input_tokens": 0, "output_tokens": 10, "cache_creation_input_tokens": 100, "cache_read_input_tokens": 1000 }]);
    t.call_with("m2", "claude-opus-5-5", 1, same, &[]);
    t.write_main(&dir);
    let ds = load(&dir);
    let calls = calls_of(&ds);
    assert_eq!(calls[0].billed.output, 12);
    assert_eq!(calls[0].billed.cr, 2000);
    assert_eq!(calls[0].top.output, 10, "the context size comes from the top level");
    assert_eq!(calls[0].top.context(), 1100);
    assert_eq!(calls[1].billed.output, 10);
    assert_eq!(ds.facts.calls_iterations_differ, 1);
}

#[test]
fn reader_counts_unused_bad_and_synthetic_lines() {
    let dir = tmp("misc");
    let mut t = Trace::new("s");
    t.version = "2.0.1".to_string();
    t.raw("{\"type\":\"data-flow-records\",\"data\":\"0123456789\"}");
    t.raw("{\"type\":\"data-flow-records\",\"data\":\"0123456789\"}");
    t.raw("{\"parentUuid\":null,\"type\":\"custom-title\",\"title\":\"x\"}");
    t.raw("{this is not json");
    t.raw("");
    t.call("m-syn", "<synthetic>", 0, U::new(0, 0, 0), &[]);
    t.call("m1", "claude-opus-5-5", 0, u0(), &[]);
    t.write_main(&dir);
    let ds = load(&dir);
    assert_eq!(ds.facts.bad_lines, 1);
    assert_eq!(ds.facts.synthetic_calls, 1);
    assert_eq!(ds.facts.calls, 1);
    assert_eq!(ds.facts.unused["data-flow-records"].0, 2);
    assert!(ds.facts.unused["data-flow-records"].1 > 50);
    assert_eq!(ds.facts.unused["custom-title"].0, 1);
    let report = profile(&[dir], &Options { top: 5, redact: false, ..Options::default() }, None).unwrap();
    let warn = report.json["reader"]["version_warnings"].as_array().unwrap();
    assert_eq!(warn.len(), 1, "a version outside 2.1.345 to 2.1.353 gives a warning");
}

#[test]
fn reader_reads_the_cache_write_split() {
    let dir = tmp("split");
    let mut t = Trace::new("s");
    t.call("m1", "claude-opus-5-5", 0, U { input: 3, cw5: 10, cw1: 20, cr: 5, out: 1 }, &[]);
    // No split object: all cache writes are 5-minute writes.
    let mut u = json!({ "input_tokens": 0, "output_tokens": 1, "cache_creation_input_tokens": 40, "cache_read_input_tokens": 0 });
    u["output_tokens_details"] = json!({ "thinking_tokens": 3 });
    t.call_with("m2", "claude-opus-5-5", 1, u, &[]);
    t.write_main(&dir);
    let ds = load(&dir);
    let c = calls_of(&ds);
    assert_eq!((c[0].top.cw5, c[0].top.cw1), (10, 20));
    assert_eq!((c[1].top.cw5, c[1].top.cw1), (40, 0));
    assert_eq!(ds.facts.thinking_tokens, 3);
}

#[test]
fn reader_counts_broken_lines_and_reads_the_rest() {
    let dir = tmp("broken");
    let mut t = Trace::new("s");
    t.call("m1", "claude-opus-5-5", 0, u0(), &[]);
    t.raw("{\"type\":\"assistant\",\"uuid\":\"cut\",\"message\":{\"id\":\"m-cut\",");
    t.raw("[1,2,3]");
    t.raw("\"a string\"");
    t.raw("{\"type\":\"assistant\",\"uuid\":\"a1\"}");
    t.raw("{\"type\":\"assistant\",\"uuid\":\"a2\",\"message\":{\"role\":\"assistant\"}}");
    t.raw("   \t  ");
    t.raw("\u{0}\u{0}\u{0}");
    // A cut line of a type that the reader does not use is not parsed, so it counts as unused, not as broken.
    t.raw("{\"type\":\"data-flow-records\",\"data\":\"cut");
    t.call("m2", "claude-opus-5-5", 1, u0(), &[]);
    let mut bytes = (t.lines.join("\n") + "\n").into_bytes();
    // A line that is not UTF-8, then a last line that the app did not finish (no line end).
    bytes.extend_from_slice(b"{\"type\":\"user\",\"uuid\":\"b\",\"message\":{\"content\":\"\xff\xfe\"}}\n");
    bytes.extend_from_slice(b"{\"type\":\"user\",\"uuid\":\"c\",\"mess");
    std::fs::write(dir.join("s.jsonl"), bytes).unwrap();
    let ds = load(&dir);
    assert_eq!(ds.facts.bad_lines, 8);
    assert_eq!(ds.facts.unused["data-flow-records"].0, 1);
    assert_eq!(ds.facts.calls, 2, "the calls before and after the broken lines");
    assert_eq!(ds.facts.lines, 4 + 9, "a line of spaces is not a line");
    assert_eq!(ds.facts.unreadable_files, 0);
}

#[test]
fn reader_counts_unknown_record_types() {
    let dir = tmp("unknown");
    let mut t = Trace::new("s");
    t.raw("{\"type\":\"brand-new-record\",\"uuid\":\"n\"}");
    t.raw("{\"uuid\":\"n\",\"type\":\"brand-new-record\"}");
    t.raw("{\"uuid\":\"n2\",\"message\":{}}");
    t.raw("{\"type\":7}");
    t.raw("{\"type\":\"system\",\"subtype\":\"brand-new\",\"uuid\":\"s1\"}");
    t.raw("{\"type\":\"system\",\"uuid\":\"s2\"}");
    // Unknown blocks next to known blocks in a call, a tool result and a user message.
    t.push(json!({"type": "assistant", "uuid": "a", "message": { "id": "m1", "model": "claude-opus-5-5", "usage": u0().json(),
        "content": [ {"type": "brand_new_block"}, {"type": "tool_use", "id": "tu1", "name": "Bash", "input": {"command": "ls"}} ] }}));
    t.push(json!({"type": "user", "uuid": "r", "message": { "content": [ {"type": "tool_result", "tool_use_id": "tu1",
        "content": [ {"type": "text", "text": "ab"}, {"type": "brand_new_part", "text": "not counted"}, {"type": "image"} ]} ] }}));
    t.push(json!({"type": "user", "uuid": "u", "message": { "content": [ {"type": "brand_new_block"} ] }}));
    t.write_main(&dir);
    let ds = load(&dir);
    assert_eq!(ds.facts.bad_lines, 0);
    assert_eq!(ds.facts.unused["brand-new-record"].0, 2, "with the type first and not first");
    assert_eq!(ds.facts.unused["(no type)"].0, 2);
    assert_eq!(ds.facts.unused["system/brand-new"].0, 1);
    assert_eq!(ds.facts.unused["system/"].0, 1);
    assert_eq!(ds.facts.duplicate_lines, 0, "lines that the reader does not use are not checked for duplicates");
    assert_eq!(calls_of(&ds)[0].tools.len(), 1);
    let items = &ds.threads[0].items;
    let r = items.iter().find_map(|i| if let Item::Result(r) = i { Some(r) } else { None }).unwrap();
    assert_eq!((r.bytes, r.images), (2, 1));
    assert_eq!(items.iter().filter(|i| matches!(i, Item::UserText)).count(), 1);
}

#[test]
fn a_thread_with_two_compactions() {
    let dir = tmp("two-compactions");
    let mut t = read_trace("s", &[("a.c", "same"), ("b.c", "other")]);
    t.compact();
    t.step(10, 10, U::new(300, 0, 10), "Read", read_input("a.c"), "same", false); // after the first compaction
    t.step(11, 11, U::new(350, 0, 10), "Read", read_input("a.c"), "same", false); // again in the same segment
    t.compact();
    t.step(12, 12, U::new(100, 2000, 10), "Read", read_input("a.c"), "same", false); // after the second one
    t.step(13, 13, U::new(2100, 0, 10), "Read", read_input("b.c"), "other", false); // read before the first one
    t.write_main(&dir);
    let ds = load(&dir);
    assert_eq!(ds.facts.compactions, vec![("auto".to_string(), 5000, 500), ("auto".to_string(), 5000, 500)]);
    assert_eq!(ds.threads[0].items.iter().filter(|i| matches!(i, Item::Compact)).count(), 2);
    let d = detect_all(&dir);
    assert_eq!(count(&d, "reread_after_compaction"), 3);
    assert_eq!(count(&d, "duplicate_read"), 1);
    assert_eq!(count(&d, "cache_rewrite"), 0, "a low cache read directly after a compaction is not a rewrite");
    let report = profile(&[dir], &Options { top: 5, redact: false, ..Options::default() }, None).unwrap();
    assert!(report.json.to_string().contains("\"compactions\""));
}

#[test]
fn reader_reads_a_file_with_crlf_line_ends() {
    let mut t = Trace::new("s");
    t.raw("{\"type\":\"data-flow-records\",\"data\":\"0123456789\"}");
    t.raw("");
    t.step(1, 0, u0(), "Read", read_input("a.c"), "line one\nline two\n", false);
    t.compact();
    t.user_text("go on");
    t.raw("{this is not json");
    let lf = tmp("crlf-lf");
    t.write_main(&lf);
    let crlf = tmp("crlf-crlf");
    std::fs::write(crlf.join("s.jsonl"), t.lines.join("\r\n") + "\r\n").unwrap();
    let (a, b) = (load(&lf), load(&crlf));
    assert_eq!((b.facts.lines, b.facts.bad_lines, b.facts.calls), (a.facts.lines, a.facts.bad_lines, a.facts.calls));
    assert_eq!((b.facts.tool_results, b.facts.bad_lines, b.facts.compactions.len()), (1, 1, 1));
    assert_eq!(b.threads[0].items.len(), a.threads[0].items.len());
    let result = |d: &Dataset| {
        d.threads[0].items.iter().find_map(|i| if let Item::Result(r) = i { Some((r.bytes, r.hash)) } else { None }).unwrap()
    };
    assert_eq!(result(&b), result(&a), "the line end of the file is not part of a result");
    // The sizes of the lines are the sizes in the file, so each line has one more byte.
    assert_eq!(b.facts.unused["data-flow-records"].1, a.facts.unused["data-flow-records"].1 + 1);
}

// ---------------------------------------------------------------------------------------------------------
// The calibration.

/// A trace whose context grows by exactly `0.5 * bytes + 20 * results + output` at each call.
fn calibration_dir(name: &str, sessions: usize, calls: usize) -> PathBuf {
    let dir = tmp(name);
    let mut seed = 12345u64;
    let mut rnd = move |m: u64| {
        seed = seed.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        (seed >> 33) % m
    };
    for s in 0..sessions {
        let mut t = Trace::new(&format!("s{s}"));
        let mut ctx = 5000u64;
        for i in 0..calls {
            let n = 1 + rnd(3);
            let tools: Vec<(String, String, Value)> =
                (0..n).map(|k| (format!("s{s}-tu{i}-{k}"), "Bash".to_string(), json!({"command": format!("c{i}-{k}")}))).collect();
            let refs: Vec<(&str, &str, Value)> = tools.iter().map(|(a, b, c)| (a.as_str(), b.as_str(), c.clone())).collect();
            t.call(&format!("s{s}-m{i}"), "claude-opus-5-5", i as u64, U::new(ctx, 0, 100), &refs);
            let mut growth = 100u64;
            for (tid, _, _) in &tools {
                let bytes = 2 * (50 + rnd(2000));
                t.result(tid, &"x".repeat(bytes as usize), false);
                growth += bytes / 2 + 20;
            }
            ctx += growth;
        }
        t.call(&format!("s{s}-last"), "claude-opus-5-5", calls as u64, U::new(ctx, 0, 100), &[]);
        t.write_main(&dir);
    }
    dir
}

#[test]
fn calibration_recovers_a_known_fit() {
    let dir = calibration_dir("calibration-fit", 8, 30);
    let mut ds = load(&dir);
    let cal = calib::run(&ds);
    let m = &cal.models["claude-opus-5-5"];
    let all = m.all.unwrap();
    assert!((all.a - 0.5).abs() < 1e-6, "a = {}", all.a);
    assert!((all.b - 20.0).abs() < 1e-3, "b = {}", all.b);
    assert!(m.n_train > 50 && m.n_test > 50);
    assert!(m.median_err.unwrap() < 1e-6 && m.p90_err.unwrap() < 1e-6);
    calib::assign_tokens(&mut ds, &cal);
    let r = ds.threads[0].items.iter().find_map(|i| if let Item::Result(r) = i { Some(r) } else { None }).unwrap();
    assert_eq!(r.tokens, (0.5 * r.bytes as f64 + 20.0).round() as u64);
}

#[test]
fn calibration_skips_dirty_intervals() {
    let dir = tmp("calibration-dirty");
    let mut t = Trace::new("s0");
    for i in 0..6u64 {
        t.step(i, i, U::new(1000 + i * 200, 0, 10), "Bash", json!({"command": format!("c{i}")}), &"y".repeat(100 + i as usize), false);
        if i % 2 == 0 {
            t.user_text("a prompt");
        }
    }
    t.call("last", "claude-opus-5-5", 9, U::new(5000, 0, 10), &[]);
    t.write_main(&dir);
    let iv = calib::collect(&load(&dir));
    // The intervals after calls 0, 2 and 4 hold user text. The intervals after calls 1, 3 and 5 are clean.
    assert_eq!(iv.len(), 3);
}

// ---------------------------------------------------------------------------------------------------------
// The detectors. Each has a positive and a negative case.

fn read_trace(session: &str, reads: &[(&str, &str)]) -> Trace {
    let mut t = Trace::new(session);
    for (i, (path, text)) in reads.iter().enumerate() {
        t.step(i as u64, i as u64, U::new(1000 + i as u64 * 50, 0, 10), "Read", read_input(path), text, false);
    }
    t
}

#[test]
fn detector_duplicate_read() {
    let dir = tmp("dup-pos");
    read_trace("s", &[("a.c", "same"), ("b.c", "other"), ("a.c", "same")]).write_main(&dir);
    let d = detect_all(&dir);
    assert_eq!(count(&d, "duplicate_read"), 1);
    assert_eq!(count(&d, "reread_after_compaction"), 0);
    let dir = tmp("dup-neg");
    read_trace("s", &[("a.c", "same"), ("b.c", "same"), ("a.c", "changed")]).write_main(&dir);
    let d = detect_all(&dir);
    assert_eq!(count(&d, "duplicate_read"), 0, "other path or other content is not a duplicate");
}

#[test]
fn detector_reread_after_compaction() {
    let dir = tmp("reread-pos");
    let mut t = read_trace("s", &[("a.c", "same")]);
    t.compact();
    t.step(9, 9, U::new(300, 0, 10), "Read", read_input("a.c"), "same", false);
    t.write_main(&dir);
    let d = detect_all(&dir);
    assert_eq!(count(&d, "reread_after_compaction"), 1);
    assert_eq!(count(&d, "duplicate_read"), 0, "a reread after a compaction is not a duplicate in one segment");
    let dir = tmp("reread-neg");
    let mut t = read_trace("s", &[("a.c", "same")]);
    t.compact();
    t.step(9, 9, U::new(300, 0, 10), "Read", read_input("a.c"), "changed", false);
    t.write_main(&dir);
    assert_eq!(count(&detect_all(&dir), "reread_after_compaction"), 0);
}

#[test]
fn detector_overlapping_read() {
    let mk = |name: &str, second_offset: u64| {
        let dir = tmp(name);
        let mut t = Trace::new("s");
        t.step(0, 0, U::new(1000, 0, 10), "Read", json!({"file_path": "a.c", "offset": 1, "limit": 100}), "first part", false);
        t.step(1, 1, U::new(1100, 0, 10), "Read", json!({"file_path": "a.c", "offset": second_offset, "limit": 100}), "second part", false);
        t.write_main(&dir);
        detect_all(&dir)
    };
    assert_eq!(count(&mk("overlap-pos", 50), "overlapping_read"), 1);
    assert_eq!(count(&mk("overlap-neg", 200), "overlapping_read"), 0);
}

#[test]
fn detector_cross_thread_read() {
    let dir = tmp("xthread-pos");
    read_trace("s", &[("a.c", "same")]).write_main(&dir);
    read_trace("agent", &[("a.c", "same")]).write_agent(&dir, "s", "aa11");
    let d = detect_all(&dir);
    assert_eq!(count(&d, "cross_thread_read"), 1);
    let dir = tmp("xthread-neg");
    read_trace("s", &[("a.c", "same"), ("a.c", "same")]).write_main(&dir);
    assert_eq!(count(&detect_all(&dir), "cross_thread_read"), 0);
}

#[test]
fn detector_cross_session_read() {
    let mk = |name: &str, n: usize| {
        let dir = tmp(name);
        for i in 0..n {
            read_trace(&format!("s{i}"), &[("a.c", &format!("text {i}"))]).write_main(&dir);
        }
        detect_all(&dir)
    };
    let d = mk("xsession-pos", 3);
    assert_eq!(count(&d, "cross_session_read"), 1);
    assert!(d.cross_session_bytes > 0);
    let d = mk("xsession-neg", 2);
    assert_eq!(count(&d, "cross_session_read"), 0);
    assert_eq!(d.cross_session_bytes, 0);
}

#[test]
fn detector_large_result() {
    let mk = |name: &str, n: usize| {
        let dir = tmp(name);
        let mut t = Trace::new("s");
        t.step(0, 0, U::new(1000, 0, 10), "Bash", json!({"command": "big"}), &"z".repeat(n), false);
        t.write_main(&dir);
        detect_all(&dir)
    };
    assert_eq!(count(&mk("large-pos", 20_001), "large_result"), 1);
    assert_eq!(count(&mk("large-neg", 20_000), "large_result"), 0);
}

#[test]
fn detector_retry_loop() {
    let mk = |name: &str, steps: &[(&str, bool)]| {
        let dir = tmp(name);
        let mut t = Trace::new("s");
        for (i, (cmd, err)) in steps.iter().enumerate() {
            t.step(i as u64, i as u64, U::new(1000 + i as u64 * 10, 0, 10), "Bash", json!({"command": cmd}), "text", *err);
        }
        t.write_main(&dir);
        detect_all(&dir)
    };
    assert_eq!(count(&mk("retry-pos", &[("make", true), ("make", true), ("make", true)]), "retry_loop"), 1);
    assert_eq!(count(&mk("retry-neg1", &[("make", true), ("make", false)]), "retry_loop"), 0);
    assert_eq!(count(&mk("retry-neg2", &[("make a", true), ("make b", true)]), "retry_loop"), 0);
}

#[test]
fn detector_edit_failure() {
    let mk = |name: &str, err: bool| {
        let dir = tmp(name);
        let mut t = Trace::new("s");
        t.step(0, 0, U::new(1000, 0, 10), "Edit", json!({"file_path": "a.c"}), "no match", err);
        t.write_main(&dir);
        detect_all(&dir)
    };
    assert_eq!(count(&mk("edit-pos", true), "edit_failure"), 1);
    assert_eq!(count(&mk("edit-neg", false), "edit_failure"), 0);
}

fn rewrite_dir(name: &str, second: (u64, U, &str), compact: bool) -> Detection {
    let dir = tmp(name);
    let mut t = Trace::new("s");
    t.call("m1", "claude-opus-5-5", 0, U::new(0, 1000, 10), &[]);
    t.call("m2", "claude-opus-5-5", 10, U::new(1000, 50, 10), &[]);
    if compact {
        t.compact();
    }
    t.call("m3", second.2, second.0, second.1, &[]);
    t.write_main(&dir);
    detect_all(&dir)
}

#[test]
fn detector_cache_rewrite() {
    // Cache read below 50% of the previous context (1050), cache write above 20% of it.
    let bad = U::new(100, 2000, 10);
    let d = rewrite_dir("rewrite-unknown", (20, bad, "claude-opus-5-5"), false);
    assert_eq!(count(&d, "cache_rewrite"), 1);
    assert_eq!(d.rewrite_by_cause["unknown"].0, 1);
    assert_eq!(d.rewrite.tokens, 2000);
    let d = rewrite_dir("rewrite-gap", (2000, bad, "claude-opus-5-5"), false);
    assert_eq!(d.rewrite_by_cause["time_gap"].0, 1);
    let d = rewrite_dir("rewrite-model", (20, bad, "claude-sonnet-5-5"), false);
    assert_eq!(d.rewrite_by_cause["model_change"].0, 1);
    // Negative: the cache read is high.
    let d = rewrite_dir("rewrite-neg-read", (20, U::new(1000, 2000, 10), "claude-opus-5-5"), false);
    assert_eq!(count(&d, "cache_rewrite"), 0);
    // Negative: the cache write is small.
    let d = rewrite_dir("rewrite-neg-write", (20, U::new(100, 100, 10), "claude-opus-5-5"), false);
    assert_eq!(count(&d, "cache_rewrite"), 0);
    // Negative: a compaction is between the calls.
    let d = rewrite_dir("rewrite-neg-compact", (20, bad, "claude-opus-5-5"), true);
    assert_eq!(count(&d, "cache_rewrite"), 0);
}

#[test]
fn detector_single_tool_run() {
    let mk = |name: &str, n: usize| {
        let dir = tmp(name);
        let mut t = Trace::new("s");
        for i in 0..n {
            t.step(i as u64, i as u64, U::new(1000 + i as u64 * 10, 0, 10), "Grep", json!({"pattern": format!("p{i}")}), "hit", false);
        }
        t.call("end", "claude-opus-5-5", 99, U::new(2000, 0, 10), &[]);
        t.write_main(&dir);
        detect_all(&dir)
    };
    assert_eq!(count(&mk("run-pos", 3), "single_tool_run"), 1);
    assert_eq!(count(&mk("run-neg", 2), "single_tool_run"), 0);
}

// ---------------------------------------------------------------------------------------------------------
// The carry attribution.

#[test]
fn carry_attribution_on_a_small_thread() {
    let dir = tmp("carry");
    let mut t = Trace::new("s");
    // Contexts: 1000, 1100, 1210. Outputs: 10, 20, 30. No calibration, so the results have 0 tokens.
    t.step(0, 0, U::new(900, 100, 10), "Bash", json!({"command": "a"}), "r", false);
    t.step(1, 1, U::new(1100, 0, 20), "Bash", json!({"command": "b"}), "r", false);
    t.call("m2", "claude-opus-5-5", 2, U::new(1210, 0, 30), &[]);
    t.write_main(&dir);
    let ds = load(&dir);
    let prices = PriceTable::parse(conqueror_context::prices::BUILTIN).unwrap();
    let c = carry::run(&ds, &prices);
    assert_eq!(c.sources["thread_prefix"].introduced, 1000);
    assert_eq!(c.sources["thread_prefix"].token_calls, 2000);
    assert_eq!(c.sources["assistant_output"].introduced, 60);
    // An item after call k is written by call k+1 and read by calls k+2 and later.
    assert_eq!(c.sources["assistant_output"].token_calls, 10);
    assert_eq!(c.sources["other_input"].token_calls, 90);
    assert_eq!(c.measured_cache_read, 900 + 1100 + 1210);
    assert_eq!(c.modelled_token_calls, 2000 + 10);
    let near = |a: f64, b: f64| assert!((a - b).abs() < 1e-12, "{a} != {b}");
    // The first cost of the prefix: the input side of call 0 (900 reads at 0.2, 100 writes at 5 dollars for each million).
    near(c.sources["thread_prefix"].first_cost, 900.0 * 0.2e-6 + 100.0 * 5e-6);
    // Output cost: 60 output tokens at 20 dollars for each million. Write cost: output of call 0 is written by call 1
    // (no cache write, so the uncached input price of 4 dollars) and output of call 1 by call 2.
    near(c.sources["assistant_output"].output_cost, 60.0 * 20e-6);
    near(c.sources["assistant_output"].first_cost, 10.0 * 4e-6 + 20.0 * 4e-6);
    // The output of call 0 is read by call 2 only.
    near(c.sources["assistant_output"].cost, 10.0 * 0.2e-6);
    // The carry cost: the prefix is read by two later calls at the Opus read price (0.2 dollars for each million).
    assert!((c.sources["thread_prefix"].cost - 2000.0 * 0.2e-6).abs() < 1e-12);
}

// ---------------------------------------------------------------------------------------------------------
// Redaction and privacy.

const SECRET: &str = "sk-live-SECRET-4711";

fn secret_dir(name: &str) -> PathBuf {
    let dir = tmp(name);
    let mut t = Trace::new("s");
    t.user_text(&format!("Please use the key {SECRET} for the upload."));
    t.step(0, 0, U::new(1000, 0, 10), "Read", read_input("C:\\Users\\alice\\proj\\secret_file.c"), &format!("password = {SECRET}"), false);
    t.step(1, 1, U::new(1100, 0, 10), "Read", read_input("C:\\Users\\alice\\proj\\secret_file.c"), &format!("password = {SECRET}"), false);
    t.call("end", "claude-opus-5-5", 2, U::new(1200, 0, 10), &[]);
    t.write_main(&dir);
    dir
}

#[test]
fn report_holds_no_prompt_or_result_text() {
    let dir = secret_dir("privacy-plain");
    let r = profile(&[dir], &Options { top: 10, redact: false, ..Options::default() }, None).unwrap();
    let json = serde_json::to_string(&r.json).unwrap();
    assert!(!json.contains(SECRET) && !r.text.contains(SECRET));
    // Control: the path is in the report when --redact is off, and the detector found the duplicate.
    assert!(json.contains("secret_file.c"));
    assert_eq!(r.json["read_duplicates"]["exact_duplicate_reads"]["value"], 1);
}

#[test]
fn redact_replaces_paths_with_hashes() {
    let dir = secret_dir("privacy-redact");
    let r = profile(&[dir], &Options { top: 10, redact: true, ..Options::default() }, None).unwrap();
    let json = serde_json::to_string(&r.json).unwrap();
    assert!(!json.contains("alice") && !json.contains("secret_file") && !r.text.contains("alice"));
    assert!(json.contains("path-") && json.contains(".c"));
    assert!(!json.contains(SECRET));
}

// ---------------------------------------------------------------------------------------------------------
// The report and the program.

#[test]
fn report_has_the_schema_and_the_classes() {
    let dir = calibration_dir("calibration-report", 4, 25);
    let r = profile(&[dir], &Options { top: 3, redact: false, ..Options::default() }, None).unwrap();
    assert_eq!(r.json["schema_version"], 1);
    assert_eq!(r.json["totals"]["api_calls"]["class"], "measured");
    assert_eq!(r.json["cost"]["total"]["class"], "estimated");
    assert_eq!(r.json["carry"]["sources"]["class"], "estimated");
    assert_eq!(r.json["detectors"].as_array().unwrap().len(), 10);
    assert!(r.text.lines().count() <= 80);
    assert_eq!(r.json["price_table"]["as_of"], "2026-11-03");
}

#[test]
fn a_model_without_a_price_is_listed_and_has_no_cost() {
    let dir = tmp("noprice");
    let mut t = Trace::new("s");
    t.call("m1", "unknown-model-1", 0, u0(), &[]);
    t.write_main(&dir);
    let r = profile(&[dir], &Options { top: 3, redact: false, ..Options::default() }, None).unwrap();
    assert_eq!(r.json["reader"]["models_without_price"]["value"], json!(["unknown-model-1"]));
    assert_eq!(r.json["cost"]["total"]["value"]["total_usd"], 0.0);
}

#[test]
fn a_price_file_replaces_the_built_in_table() {
    let dir = tmp("prices");
    let mut t = Trace::new("s");
    t.call("m1", "my-model", 0, U { input: 1_000_000, cw5: 0, cw1: 0, cr: 0, out: 0 }, &[]);
    t.write_main(&dir);
    let table = r#"{"as_of":"2030-01-01","source":"test","models":{"my-model":{"input_per_million":3,"output_per_million":9}}}"#;
    let r = profile(&[dir], &Options { top: 3, redact: false, ..Options::default() }, Some(table)).unwrap();
    assert_eq!(r.json["price_table"]["as_of"], "2030-01-01");
    assert_eq!(r.json["cost"]["total"]["value"]["total_usd"], 3.0);
}

#[test]
fn the_program_writes_the_json_file_and_nothing_else() {
    let dir = tmp("cli");
    read_trace("s", &[("a.c", "x")]).write_main(&dir);
    let out = tmp("cli-out").join("report.json");
    let exe = env!("CARGO_BIN_EXE_ConquerorContext");
    let o = std::process::Command::new(exe).arg("profile").arg(&dir).arg("--json").arg(&out).arg("--top").arg("2").output().unwrap();
    assert!(o.status.success());
    assert!(String::from_utf8_lossy(&o.stdout).contains("Calls: 1"));
    let v: Value = serde_json::from_str(&std::fs::read_to_string(&out).unwrap()).unwrap();
    assert_eq!(v["schema_version"], 1);
    let bad = std::process::Command::new(exe).arg("profile").arg(dir.join("missing")).output().unwrap();
    assert!(!bad.status.success());
    let ver = std::process::Command::new(exe).arg("version").output().unwrap();
    assert!(String::from_utf8_lossy(&ver.stdout).starts_with("ConquerorContext"));
}

// ---------------------------------------------------------------------------------------------------------
// Repeat read requests, error counts and the large result split.

fn repeat_dir(name: &str, steps: &[(&str, Value, &str)], compact_after: Option<usize>) -> Detection {
    let dir = tmp(name);
    let mut t = Trace::new("s");
    for (i, (tool, input, text)) in steps.iter().enumerate() {
        t.step(i as u64, i as u64, U::new(1000 + i as u64 * 10, 0, 10), tool, input.clone(), text, false);
        if compact_after == Some(i) {
            t.compact();
        }
    }
    t.write_main(&dir);
    detect_all(&dir)
}

#[test]
fn repeat_read_request_counts_repeats_with_other_content() {
    let whole = || json!({"file_path": "a.c"});
    // The same path twice, with other content (the hash differs) and a short second answer.
    let d = repeat_dir("repeat-pos", &[("Read", whole(), &"x".repeat(1000)), ("Read", whole(), "unchanged")], None);
    assert_eq!((d.repeat.count, d.repeat.bytes, d.repeat.short), (1, 9, 1));
    // A range that does not overlap is not a repeat.
    let r = |o: u64| json!({"file_path": "a.c", "offset": o, "limit": 10});
    let d = repeat_dir("repeat-range", &[("Read", r(1), "a"), ("Read", r(100), "b"), ("Read", r(105), "c")], None);
    assert_eq!(d.repeat.count, 1);
    // An Edit between the reads, a Bash change of the path, or a compaction clears the earlier reads.
    let d = repeat_dir("repeat-edit", &[("Read", whole(), "a"), ("Edit", whole(), "ok"), ("Read", whole(), "b")], None);
    assert_eq!(d.repeat.count, 0);
    let d = repeat_dir("repeat-compact", &[("Read", whole(), "a"), ("Read", json!({"file_path": "b.c"}), "b")], Some(0));
    assert_eq!(d.repeat.count, 0);
    let d = repeat_dir("repeat-compact2", &[("Read", whole(), "a"), ("Read", whole(), "b")], Some(0));
    assert_eq!(d.repeat.count, 0, "a compaction starts a new segment");
}

#[test]
fn error_flags_are_counted_by_tool_and_large_results_split_by_tool() {
    let dir = tmp("errors");
    let mut t = Trace::new("s");
    t.step(0, 0, U::new(1000, 0, 10), "Bash", json!({"command": "a"}), &"z".repeat(25_000), true);
    t.step(1, 1, U::new(1100, 0, 10), "Bash", json!({"command": "b"}), "x", true);
    t.step(2, 2, U::new(1200, 0, 10), "Edit", json!({"file_path": "a.c"}), &"q".repeat(21_000), true);
    t.step(3, 3, U::new(1300, 0, 10), "Read", json!({"file_path": "b.c"}), "fine", false);
    t.write_main(&dir);
    let r = profile(&[dir], &Options { top: 5, redact: false, ..Options::default() }, None).unwrap();
    let e = &r.json["reader"]["tool_results_with_error_flag"]["value"];
    assert_eq!(e["total"], 3);
    assert_eq!(e["top_tools"][0], json!({"tool": "Bash", "errors": 2}));
    let large = r.json["detectors"].as_array().unwrap().iter().find(|d| d["detector"] == "large_result").unwrap();
    assert_eq!(large["details"]["Bash"]["count"], 1);
    assert_eq!(large["details"]["Edit"]["count"], 1);
    assert!(r.text.contains("large_result by tool"));
}

#[test]
fn attributed_cost_has_a_reconciliation() {
    let dir = calibration_dir("calibration-cost", 4, 25);
    let r = profile(&[dir], &Options { top: 3, redact: false, ..Options::default() }, None).unwrap();
    let c = &r.json["carry"]["attributed_cost"]["value"];
    let total = c["total_estimated_usd"].as_f64().unwrap();
    let sum = c["sum_usd"].as_f64().unwrap();
    assert!(total > 0.0 && sum > 0.0);
    assert!((c["remainder_usd"].as_f64().unwrap() - (total - sum)).abs() < 1e-3);
    assert!(r.json["carry"]["sources"]["value"][0]["attributed_cost_usd"].is_number());
    assert!(r.text.contains("Attributed cost by source"));
}

// ---------------------------------------------------------------------------------------------------------
// The comparison of projects, the prefix report and the round-trip report.

#[test]
fn each_makes_one_row_for_each_path_and_counts_a_shared_call_once() {
    let a = tmp("each-a");
    let b = tmp("each-b");
    let mut ta = Trace::new("a1");
    for i in 0..3 {
        ta.step(i, i, U::new(1000 + i * 10, 0, 10), "Bash", json!({"command": "ls"}), "r", false);
    }
    ta.write_main(&a);
    // Folder b holds a copy of the same session file, and one call of its own.
    ta.write_main(&b);
    let mut tb = Trace::new("b1");
    tb.step(0, 0, U::new(1000, 0, 10), "Bash", json!({"command": "ls"}), "r", false);
    tb.write_main(&b);
    let opts = Options { each: true, min_calls: 2, ..Options::default() };
    let r = profile(&[a.clone(), b.clone()], &opts, None).unwrap();
    let p = &r.json["projects"];
    let rows = p["rows"]["value"].as_array().unwrap();
    assert_eq!(rows.len(), 2, "one row for the large path and one row 'others'");
    assert_eq!(rows[0]["calls"], 3);
    assert!(rows[1]["name"].as_str().unwrap().starts_with("others"));
    assert_eq!(rows[1]["calls"], 1);
    assert_eq!(p["total"]["calls"], 4, "the shared call is counted for the first path");
    assert_eq!(p["decision_rule"]["retrieval_continues"], false);
    assert!(r.text.contains("Retrieval part is closed"));
    // Without --each there is no project table.
    let r = profile(&[a], &Options::default(), None).unwrap();
    assert!(r.json["projects"].is_null());
}

fn prefix_dir(with_ref: bool) -> (PathBuf, usize) {
    let dir = tmp(if with_ref { "prefix-pos" } else { "prefix-neg" });
    let mut t = Trace::new("s");
    let sys = "x".repeat(100);
    t.raw(&json!({"type": "api-request-shape", "shapeHash": "h1", "shape": {
        "system": [{"type": "text", "text": sys}],
        "tools": [{"name": "mcp__srv__a", "description": "d"}, {"name": "Bash", "description": "dd"}] }}).to_string());
    t.raw(&json!({"type": "api-request", "id": "rq1", "shapeHash": "h1", "tail": ["b".repeat(64)]}).to_string());
    let blob = format!(
        "{{\"type\":\"api-request-blob\",\"sessionId\":\"s\",\"hash\":\"{}\",\"message\":{{\"role\":\"user\",\"content\":[{{\"type\":\"text\",\"text\":\"{}\"}}]}}}}",
        "b".repeat(64),
        "y".repeat(500)
    );
    let blob_len = blob.len();
    t.raw(&blob);
    if with_ref {
        t.req_ref = Some("rq1".to_string());
    }
    t.call("m1", "claude-opus-5-5", 0, U::new(0, 4000, 10), &[]);
    t.write_main(&dir);
    // A subagent with a meta file.
    let mut a = Trace::new("agent");
    a.call("am1", "claude-opus-5-5", 1, U::new(0, 2000, 10), &[]);
    a.write_agent(&dir, "s", "ab12");
    std::fs::write(dir.join("s").join("subagents").join("agent-ab12.meta.json"), r#"{"agentType":"Explore","description":"never read"}"#).unwrap();
    (dir, blob_len)
}

#[test]
fn prefix_report_reads_the_composition_from_the_request_records() {
    let (dir, blob_len) = prefix_dir(true);
    let r = profile(&[dir], &Options::default(), None).unwrap();
    let p = &r.json["prefix_report"];
    let kinds = p["kinds"].as_array().unwrap();
    let names: Vec<&str> = kinds.iter().map(|k| k["kind"].as_str().unwrap()).collect();
    assert!(names.contains(&"main") && names.contains(&"Explore"));
    let main = kinds.iter().find(|k| k["kind"] == "main").unwrap();
    assert_eq!(main["prefix_tokens"]["median"], 4000.0);
    let comp = &main["composition"];
    assert_eq!(comp["mean_system_bytes"], 100.0);
    let tools = json!({"name": "mcp__srv__a", "description": "d"}).to_string().len() + json!({"name": "Bash", "description": "dd"}).to_string().len();
    assert_eq!(comp["mean_tool_definition_bytes"], tools as f64);
    assert_eq!(comp["mean_tools"], 2.0);
    assert_eq!(comp["mean_first_message_bytes"], (blob_len + 1 - 150) as f64);
    assert_eq!(p["composition"]["available"], true);
    let servers: Vec<&str> = p["composition"]["tools_by_server"].as_array().unwrap().iter().map(|s| s["server"].as_str().unwrap()).collect();
    assert!(servers.contains(&"srv") && servers.contains(&"built-in"));
    assert!(!serde_json::to_string(&r.json).unwrap().contains("never read"));
}

#[test]
fn prefix_composition_is_unavailable_without_a_request_link() {
    let (dir, _) = prefix_dir(false);
    let r = profile(&[dir], &Options::default(), None).unwrap();
    assert_eq!(r.json["prefix_report"]["composition"]["available"], false);
    assert_eq!(r.json["prefix_report"]["composition"]["class"], "unavailable");
    assert!(r.json["prefix_report"]["kinds"][0]["composition"].is_null());
}

fn trip(name: &str, cmds: &[(&str, Value)]) -> Value {
    let dir = tmp(name);
    let mut t = Trace::new("s");
    for (i, (tool, input)) in cmds.iter().enumerate() {
        t.step(i as u64, i as u64, U::new(1000 + i as u64 * 10, 0, 10), tool, input.clone(), "r", false);
    }
    t.write_main(&dir);
    profile(&[dir], &Options::default(), None).unwrap().json["round_trips"].clone()
}

#[test]
fn round_trip_runs_of_read_only_calls() {
    let sh = |c: &str| json!({"command": c});
    let v = trip("trip-pos", &[("Bash", sh("rtk git status")), ("Read", json!({"file_path": "a"})), ("Bash", sh("ls | head")), ("Bash", sh("make")), ("Grep", json!({"pattern": "x"}))]);
    assert_eq!(v["avoidable_calls"]["value"], 2, "a run of 3 gives 2 avoidable calls; the single Grep after make is no run");
    assert_eq!(v["total_runs"]["value"], 1);
    assert_eq!(v["runs_by_length"]["value"][0]["length"], 3);
    let v = trip("trip-neg", &[("Bash", sh("ls > out.txt")), ("Bash", sh("git status && rm x")), ("Read", json!({"file_path": "a"})), ("Edit", json!({"file_path": "a"})), ("Read", json!({"file_path": "a"}))]);
    assert_eq!(v["avoidable_calls"]["value"], 0);
    assert_eq!(v["total_runs"]["value"], 0);
}
