//! The detectors of plan section 6.6, and the quantities that come from the same passes: duplicate reads,
//! reads in many sessions and cache rewrites. Each finding has a count, estimated tokens and evidence.

use crate::reader::{Call, Dataset, Item, Thread, ToolRes};
use crate::util::{norm_path, ratio, round, Redactor};
use serde_json::{json, Value};
use std::collections::{BTreeMap, HashMap, HashSet};

/// (session, path key, content hash) to the reads: (thread index, estimated tokens, tool call ID).
type CrossThread = HashMap<(usize, String, u64), Vec<(usize, u64, String)>>;

pub const LARGE_RESULT_BYTES: u64 = 20_000;
const READ_ONLY: [&str; 3] = ["Read", "Grep", "Glob"];

pub struct Finding {
    pub name: &'static str,
    pub brief_class: &'static str,
    pub count: u64,
    pub tokens: u64,
    pub evidence: Vec<(u64, String)>,
    pub extra: Value,
}

#[derive(Default)]
pub struct Counted {
    pub count: u64,
    pub tokens: u64,
    pub bytes: u64,
}

/// Reads of the same path with an overlapping requested range as an earlier Read of the segment, with no
/// change of the path between them, whatever the content.
#[derive(Default)]
pub struct RepeatReads {
    pub count: u64,
    pub bytes: u64,
    pub tokens: u64,
    pub short: u64,
    pub image_repeats: u64,
}

pub const SHORT_REPEAT_BYTES: u64 = 400;

#[derive(Default)]
pub struct Detection {
    pub findings: Vec<Finding>,
    pub read_tokens: u64,
    pub read_bytes: u64,
    pub read_count: u64,
    pub dup: Counted,
    pub reread: Counted,
    pub cross_session_bytes: u64,
    pub cross_session_files: Vec<(String, u64, u64, u64)>,
    pub cache_write_total: u64,
    pub rewrite: Counted,
    pub repeat: RepeatReads,
    pub rewrite_by_cause: BTreeMap<&'static str, (u64, u64)>,
}

struct Cands {
    count: u64,
    tokens: u64,
    list: Vec<(u64, String)>,
}

impl Cands {
    fn new() -> Cands {
        Cands { count: 0, tokens: 0, list: Vec::new() }
    }
    fn add(&mut self, tokens: u64, evidence: String) {
        self.count += 1;
        self.tokens += tokens;
        self.list.push((tokens, evidence));
    }
    fn finish(mut self, name: &'static str, brief_class: &'static str, top: usize, extra: Value) -> Finding {
        self.list.sort_by(|a, b| b.0.cmp(&a.0).then_with(|| a.1.cmp(&b.1)));
        self.list.truncate(top);
        Finding { name, brief_class, count: self.count, tokens: self.tokens, evidence: self.list, extra }
    }
}

fn reference(th: &Thread, id: &str, path: Option<&str>, red: &Redactor) -> String {
    let mut s = format!("thread={} id={}", th.label(), id);
    if let Some(p) = path {
        s.push_str(&format!(" path={}", red.path(p)));
    }
    s
}

fn overlaps(a: (u64, u64), b: (u64, u64)) -> bool {
    a.0 <= b.1 && b.0 <= a.1
}

fn cache_lifetime_ms(prev: &Call) -> i64 {
    if prev.top.cw1 > 0 && prev.top.cw5 == 0 {
        3_600_000
    } else {
        300_000
    }
}

pub fn run(ds: &Dataset, top: usize, red: &Redactor) -> Detection {
    let mut d = Detection::default();
    let mut dup = Cands::new();
    let mut reread = Cands::new();
    let mut overlap = Cands::new();
    let mut large = Cands::new();
    let mut large_by_tool: BTreeMap<String, (u64, u64)> = BTreeMap::new();
    let mut retry = Cands::new();
    let mut edit_fail = Cands::new();
    let mut rewrite = Cands::new();
    let mut single = Cands::new();
    // (session, path, hash) -> reads (thread index, tokens, id)
    let mut cross_thread: CrossThread = HashMap::new();
    // path -> (first spelling, sessions, bytes, tokens, reads)
    let mut by_path: HashMap<String, (String, HashSet<usize>, u64, u64, u64)> = HashMap::new();

    for (ti, th) in ds.threads.iter().enumerate() {
        let sess = ds.session_index(&th.session);
        let mut seen_seg: HashSet<(String, u64)> = HashSet::new();
        let mut seen_before: HashSet<(String, u64)> = HashSet::new();
        let mut ranges: HashMap<String, Vec<(u64, u64, u64)>> = HashMap::new();
        let mut asked: HashMap<String, Vec<(u64, u64)>> = HashMap::new();
        let mut prev_call: Option<&Call> = None;
        let mut tok_by_id: HashMap<&str, u64> = HashMap::new();
        for it in &th.items {
            if let Item::Result(r) = it {
                tok_by_id.insert(&r.tool_use_id, r.tokens);
            }
        }
        // Single tool runs: calls in sequence that each have one read-only tool call.
        let mut run_calls: Vec<&Call> = Vec::new();
        let flush_run = |run: &mut Vec<&Call>, single: &mut Cands| {
            if run.len() >= 3 {
                let tokens: u64 = run.iter().filter_map(|c| tok_by_id.get(c.tools[0].id.as_str())).sum();
                single.add(tokens, format!("thread={} id={} calls={}", th.label(), run[0].tools[0].id, run.len()));
            }
            run.clear();
        };
        for it in &th.items {
            match it {
                Item::Compact => {
                    seen_before.extend(seen_seg.drain());
                    ranges.clear();
                    asked.clear();
                    prev_call = None;
                }
                Item::Call(c) => {
                    d.cache_write_total += c.billed.cache_write();
                    if let Some(p) = prev_call {
                        let pctx = p.top.context();
                        if pctx > 0
                            && (c.top.cr as f64) < 0.5 * pctx as f64
                            && (c.top.cache_write() as f64) > 0.2 * pctx as f64
                        {
                            let cause = match (p.ts, c.ts) {
                                (Some(a), Some(b)) if b - a > cache_lifetime_ms(p) => "time_gap",
                                _ if p.model != c.model => "model_change",
                                _ => "unknown",
                            };
                            let cw = c.top.cache_write();
                            let e = d.rewrite_by_cause.entry(cause).or_insert((0, 0));
                            e.0 += 1;
                            e.1 += cw;
                            rewrite.add(cw, format!("thread={} id={} cause={}", th.label(), c.id, cause));
                        }
                    }
                    prev_call = Some(c);
                    if c.tools.len() == 1 && READ_ONLY.contains(&c.tools[0].name.as_str()) {
                        run_calls.push(c);
                    } else {
                        flush_run(&mut run_calls, &mut single);
                    }
                }
                Item::Result(r) => {
                    repeat_check(r, &mut asked, &mut d.repeat);
                    result_checks(r, th, ti, sess, red, &mut Checks {
                        d: &mut d,
                        dup: &mut dup,
                        reread: &mut reread,
                        overlap: &mut overlap,
                        large: &mut large,
                        large_by_tool: &mut large_by_tool,
                        edit_fail: &mut edit_fail,
                        seen_seg: &mut seen_seg,
                        seen_before: &seen_before,
                        ranges: &mut ranges,
                        cross_thread: &mut cross_thread,
                        by_path: &mut by_path,
                    });
                }
                _ => {}
            }
        }
        flush_run(&mut run_calls, &mut single);
        retry_pass(th, red, &mut retry);
    }

    // Reads in more than one thread of one session.
    let mut xt = Cands::new();
    for ((_s, path, _h), reads) in &cross_thread {
        let threads: HashSet<usize> = reads.iter().map(|r| r.0).collect();
        if threads.len() >= 2 {
            let first = reads[0].0;
            let tokens: u64 = reads.iter().filter(|r| r.0 != first).map(|r| r.1).sum();
            let id = reads.iter().find(|r| r.0 != first).map_or(String::new(), |r| r.2.clone());
            xt.add(tokens, format!("id={id} path={} threads={}", red.path(path), threads.len()));
        }
    }

    // Files that three or more sessions read.
    let mut xs = Cands::new();
    for (key, (spell, sessions, bytes, tokens, reads)) in &by_path {
        if sessions.len() >= 3 {
            d.cross_session_bytes += bytes;
            d.cross_session_files.push((red.path(if spell.is_empty() { key } else { spell }), sessions.len() as u64, *bytes, *reads));
            xs.add(*tokens, format!("path={} sessions={} reads={} bytes={}", red.path(spell), sessions.len(), reads, bytes));
        }
    }
    d.cross_session_files.sort_by(|a, b| b.2.cmp(&a.2).then_with(|| a.0.cmp(&b.0)));
    d.cross_session_files.truncate(top);

    d.dup.count = dup.count;
    d.dup.tokens = dup.tokens;
    d.reread.count = reread.count;
    d.reread.tokens = reread.tokens;
    d.rewrite = Counted { count: rewrite.count, tokens: rewrite.tokens, bytes: 0 };
    let large_extra = json!(large_by_tool.iter().map(|(k, v)| (k.clone(), json!({"count": v.0, "tokens": v.1}))).collect::<serde_json::Map<_, _>>());
    d.findings = vec![
        dup.finish("duplicate_read", "Redundant reads", top, Value::Null),
        reread.finish("reread_after_compaction", "Context thrashing", top, Value::Null),
        overlap.finish("overlapping_read", "Overlapping reads", top, Value::Null),
        xt.finish("cross_thread_read", "Agent duplication", top, Value::Null),
        xs.finish("cross_session_read", "Repeated discovery", top, Value::Null),
        large.finish("large_result", "Read and log amplification", top, large_extra),
        retry.finish("retry_loop", "Retry amplification", top, Value::Null),
        edit_fail.finish("edit_failure", "Stale context", top, Value::Null),
        rewrite.finish("cache_rewrite", "Cache churn", top, json!(d.rewrite_by_cause.iter().map(|(k, v)| (k.to_string(), json!({"count": v.0, "cache_write_tokens": v.1}))).collect::<serde_json::Map<_, _>>())),
        single.finish("single_tool_run", "Tool amplification", top, Value::Null),
    ];
    d
}

/// Retry loops: the same tool and the same input two or more times in sequence, each with an error.
fn retry_pass(th: &Thread, red: &Redactor, out: &mut Cands) {
    let mut group: Option<((&str, u64), u64, u64, String)> = None;
    let flush = |g: Option<((&str, u64), u64, u64, String)>, out: &mut Cands| {
        if let Some((_, n, tokens, ev)) = g {
            if n >= 2 {
                out.add(tokens, ev);
            }
        }
    };
    for it in &th.items {
        let Item::Result(r) = it else { continue };
        let key = (r.tool.as_str(), r.input_hash);
        if r.is_error && r.input_hash != 0 {
            if let Some(g) = group.as_mut().filter(|g| g.0 == key) {
                g.1 += 1;
                g.2 += r.tokens;
                continue;
            }
            flush(group.take(), out);
            group = Some((key, 1, 0, reference(th, &r.tool_use_id, None, red) + &format!(" tool={}", r.tool)));
        } else {
            flush(group.take(), out);
        }
    }
    flush(group.take(), out);
}

/// The repeat_read_request metric. A change of a path (Edit, Write, or a Bash change) forgets its earlier reads.
fn repeat_check(r: &ToolRes, asked: &mut HashMap<String, Vec<(u64, u64)>>, out: &mut RepeatReads) {
    for p in &r.changed {
        asked.remove(&norm_path(p));
    }
    let Some(path) = r.path.as_deref() else { return };
    let pk = norm_path(path);
    if matches!(r.tool.as_str(), "Edit" | "Write" | "MultiEdit" | "NotebookEdit") {
        if !r.is_error {
            asked.remove(&pk);
        }
        return;
    }
    if r.tool != "Read" || r.is_error {
        return;
    }
    let range = r.req_range.unwrap_or((1, u64::MAX));
    let list = asked.entry(pk).or_default();
    if list.iter().any(|x| overlaps(*x, range)) {
        if r.images > 0 && r.bytes == 0 {
            out.image_repeats += 1;
        } else {
            out.count += 1;
            out.bytes += r.bytes;
            out.tokens += r.tokens;
            out.short += u64::from(r.bytes < SHORT_REPEAT_BYTES);
        }
    }
    list.push(range);
}

struct Checks<'a> {
    d: &'a mut Detection,
    dup: &'a mut Cands,
    reread: &'a mut Cands,
    overlap: &'a mut Cands,
    large: &'a mut Cands,
    large_by_tool: &'a mut BTreeMap<String, (u64, u64)>,
    edit_fail: &'a mut Cands,
    seen_seg: &'a mut HashSet<(String, u64)>,
    seen_before: &'a HashSet<(String, u64)>,
    ranges: &'a mut HashMap<String, Vec<(u64, u64, u64)>>,
    cross_thread: &'a mut CrossThread,
    by_path: &'a mut HashMap<String, (String, HashSet<usize>, u64, u64, u64)>,
}

fn result_checks(r: &ToolRes, th: &Thread, ti: usize, sess: usize, red: &Redactor, c: &mut Checks) {
    if r.bytes > LARGE_RESULT_BYTES {
        c.large.add(r.tokens, reference(th, &r.tool_use_id, r.path.as_deref(), red) + &format!(" tool={} bytes={}", r.tool, r.bytes));
        let e = c.large_by_tool.entry(r.tool.clone()).or_insert((0, 0));
        e.0 += 1;
        e.1 += r.tokens;
    }
    if r.is_error && matches!(r.tool.as_str(), "Edit" | "Write" | "MultiEdit") {
        c.edit_fail.add(r.tokens, reference(th, &r.tool_use_id, r.path.as_deref(), red) + &format!(" tool={}", r.tool));
    }
    if r.tool != "Read" {
        return;
    }
    c.d.read_tokens += r.tokens;
    c.d.read_bytes += r.bytes;
    c.d.read_count += 1;
    let (Some(path), false) = (r.path.as_deref(), r.is_error || r.bytes == 0) else { return };
    let pk = norm_path(path);
    let e = c.by_path.entry(pk.clone()).or_insert_with(|| (path.to_string(), HashSet::new(), 0, 0, 0));
    e.1.insert(sess);
    e.2 += r.bytes;
    e.3 += r.tokens;
    e.4 += 1;
    c.cross_thread.entry((sess, pk.clone(), r.hash)).or_default().push((ti, r.tokens, r.tool_use_id.clone()));
    let key = (pk.clone(), r.hash);
    let ev = reference(th, &r.tool_use_id, Some(path), red);
    let range = r.range.unwrap_or((1, u64::MAX));
    if c.seen_seg.contains(&key) {
        c.dup.add(r.tokens, ev);
        c.d.dup.bytes += r.bytes;
    } else if c.seen_before.contains(&key) {
        c.reread.add(r.tokens, ev);
        c.d.reread.bytes += r.bytes;
    } else if c.ranges.get(&pk).is_some_and(|v| v.iter().any(|x| x.2 != r.hash && overlaps((x.0, x.1), range))) {
        c.overlap.add(r.tokens, ev);
    }
    c.seen_seg.insert(key);
    c.ranges.entry(pk).or_default().push((range.0, range.1, r.hash));
}

impl Detection {
    pub fn findings_json(&self) -> Value {
        let list: Vec<Value> = self
            .findings
            .iter()
            .map(|f| {
                json!({
                    "detector": f.name,
                    "brief_class": f.brief_class,
                    "count": { "value": f.count, "class": "reconstructed" },
                    "estimated_tokens": { "value": f.tokens, "class": "estimated" },
                    "share_of_read_tokens": if f.name.ends_with("read") || f.name == "reread_after_compaction" {
                        json!(round(ratio(f.tokens as f64, self.read_tokens as f64), 4))
                    } else { Value::Null },
                    "details": f.extra,
                    "evidence": f.evidence.iter().map(|(t, e)| json!({"estimated_tokens": t, "ref": e})).collect::<Vec<_>>(),
                })
            })
            .collect();
        Value::Array(list)
    }
}
