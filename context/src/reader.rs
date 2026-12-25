//! The transcript reader. It reads JSON lines, counts each API call one time, and builds one thread of
//! items for each main session and each subagent. It keeps sizes, hashes and IDs. It keeps no text.

use crate::util::{fnv64, iso_to_ms, FNV_SEED};
use serde_json::Value;
use std::collections::{BTreeMap, HashMap, HashSet};
use std::fs::File;
use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};

/// Token counts in the five price classes.
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct Tok {
    pub input: u64,
    pub output: u64,
    pub cw5: u64,
    pub cw1: u64,
    pub cr: u64,
}

impl Tok {
    /// The context size of a call: all input tokens.
    pub fn context(&self) -> u64 {
        self.input + self.cw5 + self.cw1 + self.cr
    }
    pub fn cache_write(&self) -> u64 {
        self.cw5 + self.cw1
    }
    pub fn add(&mut self, o: &Tok) {
        self.input += o.input;
        self.output += o.output;
        self.cw5 += o.cw5;
        self.cw1 += o.cw1;
        self.cr += o.cr;
    }
}

/// One tool call of the model.
#[derive(Clone, Debug)]
pub struct ToolUse {
    pub id: String,
    pub name: String,
    pub input_hash: u64,
    pub path: Option<String>,
    pub offset: Option<u64>,
    pub limit: Option<u64>,
    /// A read-only tool call: Read, Grep, Glob, or a shell command of a read-only program (see `readonly.rs`).
    pub readonly: bool,
}

/// One API call (all content blocks of one `message.id` merged).
#[derive(Clone, Debug)]
pub struct Call {
    pub id: String,
    pub model: String,
    pub ts: Option<i64>,
    /// The fields of `usage` at the top level. The context size comes from these.
    pub top: Tok,
    /// The billed tokens: the sum of `usage.iterations` when it has items, else the same as `top`.
    pub billed: Tok,
    pub thinking: Option<u64>,
    pub tools: Vec<ToolUse>,
    /// The ID of the `api-request` record of this call (`requestRef`).
    pub req_ref: Option<String>,
}

/// One tool result: sizes and a hash. The text is not kept.
#[derive(Clone, Debug)]
pub struct ToolRes {
    pub tool_use_id: String,
    pub tool: String,
    pub input_hash: u64,
    pub path: Option<String>,
    /// First and last line (inclusive) that a Read gave.
    pub range: Option<(u64, u64)>,
    /// The range that the Read asked for (from the tool input only).
    pub req_range: Option<(u64, u64)>,
    /// Paths that a Bash command changed (`bashEditDiff.changedFiles`).
    pub changed: Vec<String>,
    pub bytes: u64,
    pub images: u32,
    /// Width and height of the images whose data is in the trace.
    pub image_sizes: Vec<(u32, u32)>,
    pub is_error: bool,
    pub hash: u64,
    /// The estimated tokens (set by the calibration).
    pub tokens: u64,
}

#[derive(Clone, Debug)]
pub enum Item {
    Call(Call),
    Result(ToolRes),
    /// A user message with text or an image, or the summary after a compaction.
    UserText,
    Attachment,
    /// A `compact_boundary` record.
    Compact,
}

#[derive(Clone)]
pub struct Thread {
    pub session: String,
    pub agent: Option<String>,
    /// The `agentType` from the `.meta.json` file next to a subagent transcript.
    pub agent_type: Option<String>,
    /// The index of the path on the command line that the file came from.
    pub group: usize,
    pub file: String,
    pub items: Vec<Item>,
}

impl Thread {
    pub fn is_main(&self) -> bool {
        self.agent.is_none()
    }
    /// The kind of the thread: `main`, or the agent type of a subagent.
    pub fn kind(&self) -> String {
        match (&self.agent, &self.agent_type) {
            (None, _) => "main".to_string(),
            (Some(_), Some(t)) => t.clone(),
            (Some(_), None) => "subagent (no meta file)".to_string(),
        }
    }
    pub fn label(&self) -> String {
        let s: String = self.session.chars().take(8).collect();
        match &self.agent {
            None => format!("{s}/main"),
            Some(a) => format!("{s}/{}", a.chars().take(8).collect::<String>()),
        }
    }
}

#[derive(Default, Debug)]
pub struct Facts {
    pub files: u64,
    pub unreadable_files: u64,
    pub lines: u64,
    pub bad_lines: u64,
    pub duplicate_lines: u64,
    pub merged_lines: u64,
    pub synthetic_calls: u64,
    pub calls: u64,
    pub calls_iterations_differ: u64,
    pub tool_results: u64,
    pub results_unknown_tool: u64,
    pub unused: BTreeMap<String, (u64, u64)>,
    /// Records of the prefix report (`api-request*`): lines and bytes.
    pub prefix_records: BTreeMap<String, (u64, u64)>,
    pub versions: BTreeMap<String, u64>,
    pub compactions: Vec<(String, u64, u64)>,
    pub bash_changed_files: u64,
    pub thinking_tokens: u64,
    pub calls_with_thinking_field: u64,
}

/// What an `api-request` record says about one request: the shape (system prompt and tools), the kind of
/// thread request and the hashes of the messages that it sends.
#[derive(Clone, Debug)]
pub struct ReqInfo {
    pub shape_hash: String,
    pub tail: Vec<String>,
}

/// The sizes in an `api-request-shape` record: system prompt and tool definitions. No text is kept.
#[derive(Clone, Debug, Default)]
pub struct ShapeInfo {
    pub system_bytes: u64,
    pub system_blocks: u64,
    /// Name and bytes of each tool definition.
    pub tools: Vec<(String, u64)>,
}

#[derive(Default)]
pub struct Dataset {
    pub threads: Vec<Thread>,
    /// Sorted unique session IDs.
    pub sessions: Vec<String>,
    pub facts: Facts,
    /// The names of the paths on the command line (one for each group).
    pub groups: Vec<String>,
    pub requests: HashMap<String, ReqInfo>,
    pub shapes: HashMap<String, ShapeInfo>,
    /// Bytes of each `api-request-blob` line, by hash. The blob content is not read.
    pub blobs: HashMap<String, u64>,
}

impl Dataset {
    /// A dataset of the threads of some groups (for the rows of `--each`). Facts and request tables are empty.
    pub fn subset(&self, pick: impl Fn(usize) -> bool) -> Dataset {
        let threads: Vec<Thread> = self.threads.iter().filter(|t| pick(t.group)).cloned().collect();
        let mut sessions: Vec<String> = threads.iter().map(|t| t.session.clone()).collect();
        sessions.sort();
        sessions.dedup();
        Dataset { threads, sessions, groups: self.groups.clone(), ..Dataset::default() }
    }

    pub fn session_index(&self, id: &str) -> usize {
        self.sessions.binary_search_by(|s| s.as_str().cmp(id)).unwrap_or(0)
    }
}

const USED: [&str; 4] = ["assistant", "user", "attachment", "system"];

/// A transcript file and the index of the path on the command line that it came from.
#[derive(Clone, Debug)]
pub struct SourceFile {
    pub path: PathBuf,
    pub group: usize,
}

/// Find all transcript files under the paths. A file is used as it is. A folder is searched for `*.jsonl`.
/// Links are not followed. Top-level session files come before subagent files, and an earlier path comes
/// before a later path, so a call that two paths hold belongs to the first path.
pub fn collect_files(paths: &[PathBuf]) -> Result<Vec<SourceFile>, String> {
    let mut out: Vec<SourceFile> = Vec::new();
    for (group, p) in paths.iter().enumerate() {
        let md = std::fs::symlink_metadata(p).map_err(|e| format!("{}: {e}", p.display()))?;
        let mut found = Vec::new();
        if md.is_dir() {
            walk(p, &mut found);
        } else if md.is_file() {
            found.push(p.clone());
        }
        found.sort();
        out.extend(found.into_iter().map(|path| SourceFile { path, group }));
    }
    let mut seen = HashSet::new();
    out.retain(|f| seen.insert(f.path.clone()));
    out.sort_by_key(|f| (thread_id(&f.path).1.is_some(), f.group));
    Ok(out)
}

fn walk(dir: &Path, out: &mut Vec<PathBuf>) {
    let Ok(rd) = std::fs::read_dir(dir) else { return };
    for e in rd.flatten() {
        let Ok(ft) = e.file_type() else { continue };
        if ft.is_symlink() {
            continue;
        }
        let p = e.path();
        if ft.is_dir() {
            walk(&p, out);
        } else if ft.is_file() && p.extension().is_some_and(|x| x == "jsonl") {
            out.push(p);
        }
    }
}

/// The session ID and the agent ID of a file, from its path.
fn thread_id(path: &Path) -> (String, Option<String>) {
    let comps: Vec<String> = path.components().map(|c| c.as_os_str().to_string_lossy().into_owned()).collect();
    let stem = path.file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default();
    if let Some(pos) = comps.iter().rposition(|c| c == "subagents") {
        if pos > 0 {
            let agent = stem.strip_prefix("agent-").unwrap_or(&stem).to_string();
            return (comps[pos - 1].clone(), Some(agent));
        }
    }
    (stem, None)
}

/// The `agentType` of `agent-<hex>.meta.json`, next to a subagent transcript. Other keys are not read.
fn read_agent_type(path: &Path) -> Option<String> {
    let meta = path.with_extension("meta.json");
    let md = std::fs::metadata(&meta).ok()?;
    if md.len() > 1 << 20 {
        return None;
    }
    let v: Value = serde_json::from_slice(&std::fs::read(&meta).ok()?).ok()?;
    let t = v.get("agentType")?.as_str()?;
    Some(t.chars().take(64).collect())
}

fn num(v: &Value, k: &str) -> u64 {
    v.get(k).and_then(Value::as_u64).unwrap_or(0)
}

fn tok_from(v: &Value) -> Tok {
    let total = num(v, "cache_creation_input_tokens");
    let (mut cw5, mut cw1) = (0, 0);
    if let Some(c) = v.get("cache_creation") {
        cw5 = num(c, "ephemeral_5m_input_tokens");
        cw1 = num(c, "ephemeral_1h_input_tokens");
    }
    if cw5 + cw1 < total {
        // The split is missing or short: the rest is a 5-minute write.
        cw5 = total.saturating_sub(cw1);
    }
    Tok { input: num(v, "input_tokens"), output: num(v, "output_tokens"), cw5, cw1, cr: num(v, "cache_read_input_tokens") }
}

fn same_totals(a: &Tok, b: &Tok) -> bool {
    a.input == b.input && a.output == b.output && a.cache_write() == b.cache_write() && a.cr == b.cr
}

fn as_u64_loose(v: Option<&Value>) -> Option<u64> {
    match v? {
        Value::Number(n) => n.as_u64(),
        Value::String(s) => s.trim().parse().ok(),
        _ => None,
    }
}

fn parse_tool_use(b: &Value) -> Option<ToolUse> {
    let id = b.get("id")?.as_str()?.to_string();
    let name = b.get("name").and_then(Value::as_str).unwrap_or("").to_string();
    let input = b.get("input");
    let input_hash = input.map_or(0, |i| fnv64(FNV_SEED, i.to_string().as_bytes()));
    let path = input
        .and_then(|i| i.get("file_path").or_else(|| i.get("notebook_path")))
        .and_then(Value::as_str)
        .map(str::to_string);
    let offset = as_u64_loose(input.and_then(|i| i.get("offset")));
    let limit = as_u64_loose(input.and_then(|i| i.get("limit")));
    let readonly = match name.as_str() {
        "Read" | "Grep" | "Glob" => true,
        "Bash" | "PowerShell" => input.and_then(|i| i.get("command")).and_then(Value::as_str).is_some_and(crate::readonly::is_read_only),
        _ => false,
    };
    Some(ToolUse { id, name, input_hash, path, offset, limit, readonly })
}

struct MsgRef {
    file: usize,
    thread: usize,
    item: usize,
}

struct Reader {
    threads: Vec<Thread>,
    facts: Facts,
    seen_msg: HashMap<String, MsgRef>,
    seen_uuid: HashSet<String>,
    seen_synthetic: HashSet<String>,
    tool_uses: HashMap<String, ToolUse>,
    requests: HashMap<String, ReqInfo>,
    shapes: HashMap<String, ShapeInfo>,
    blobs: HashMap<String, u64>,
}

/// Read all files. A file that cannot be opened is counted and skipped.
pub fn read_files(files: &[SourceFile]) -> Dataset {
    let mut r = Reader {
        threads: Vec::new(),
        facts: Facts::default(),
        seen_msg: HashMap::new(),
        seen_uuid: HashSet::new(),
        seen_synthetic: HashSet::new(),
        tool_uses: HashMap::new(),
        requests: HashMap::new(),
        shapes: HashMap::new(),
        blobs: HashMap::new(),
    };
    for (fi, f) in files.iter().enumerate() {
        r.read_file(fi, &f.path, f.group);
    }
    let mut sessions: Vec<String> = r.threads.iter().map(|t| t.session.clone()).collect();
    sessions.sort();
    sessions.dedup();
    Dataset { threads: r.threads, sessions, facts: r.facts, groups: Vec::new(), requests: r.requests, shapes: r.shapes, blobs: r.blobs }
}

/// The type of a line, when the line starts with `{"type":"`. This avoids a parse of unused lines.
fn quick_type(line: &[u8]) -> Option<&str> {
    let rest = line.strip_prefix(b"{\"type\":\"")?;
    let end = rest.iter().position(|&c| c == b'"')?;
    std::str::from_utf8(&rest[..end]).ok()
}

impl Reader {
    fn read_file(&mut self, fi: usize, path: &Path, group: usize) {
        let Ok(f) = File::open(path) else {
            self.facts.unreadable_files += 1;
            return;
        };
        self.facts.files += 1;
        let (session, agent) = thread_id(path);
        let ti = self.threads.len();
        let agent_type = if agent.is_some() { read_agent_type(path) } else { None };
        self.threads.push(Thread { session, agent, agent_type, group, file: path.display().to_string(), items: Vec::new() });
        let mut rdr = BufReader::with_capacity(1 << 20, f);
        let mut buf: Vec<u8> = Vec::new();
        loop {
            buf.clear();
            match rdr.read_until(b'\n', &mut buf) {
                Ok(0) => break,
                Ok(_) => {}
                Err(_) => {
                    self.facts.bad_lines += 1;
                    break;
                }
            }
            let len = buf.len() as u64;
            while buf.last().is_some_and(|c| *c == b'\n' || *c == b'\r') {
                buf.pop();
            }
            if buf.iter().all(|c| c.is_ascii_whitespace()) {
                continue;
            }
            self.facts.lines += 1;
            if let Some(t) = quick_type(&buf) {
                if t == "api-request-blob" {
                    self.blob(&buf, len);
                    continue;
                }
                if !USED.contains(&t) && t != "api-request" && t != "api-request-shape" {
                    self.unused(t.to_string(), len);
                    continue;
                }
            }
            match serde_json::from_slice::<Value>(&buf) {
                Ok(v) if v.is_object() => self.handle(&v, len, fi, ti),
                _ => self.facts.bad_lines += 1,
            }
        }
    }

    fn blob(&mut self, line: &[u8], len: u64) {
        let e = self.facts.prefix_records.entry("api-request-blob".to_string()).or_insert((0, 0));
        e.0 += 1;
        e.1 += len;
        let head = &line[..line.len().min(400)];
        let key = b"\"hash\":\"";
        if let Some(p) = head.windows(key.len()).position(|w| w == key) {
            let start = p + key.len();
            if let Some(h) = head.get(start..start + 64).and_then(|h| std::str::from_utf8(h).ok()) {
                self.blobs.insert(h.to_string(), len);
            }
        }
    }

    /// Keys and sizes of `api-request` and `api-request-shape` records. Their text is not kept.
    fn prefix_record(&mut self, v: &Value, ty: &str, len: u64) {
        let e = self.facts.prefix_records.entry(ty.to_string()).or_insert((0, 0));
        e.0 += 1;
        e.1 += len;
        let s = |k: &str| v.get(k).and_then(Value::as_str).map(str::to_string);
        if ty == "api-request" {
            if let (Some(id), Some(shape_hash)) = (s("id"), s("shapeHash")) {
                let tail = v.get("tail").and_then(Value::as_array).map(|a| a.iter().filter_map(|x| x.as_str().map(str::to_string)).collect()).unwrap_or_default();
                self.requests.insert(id, ReqInfo { shape_hash, tail });
            }
        } else if let (Some(h), Some(shape)) = (s("shapeHash"), v.get("shape")) {
            let mut info = ShapeInfo::default();
            match shape.get("system") {
                Some(Value::Array(a)) => {
                    for b in a {
                        info.system_blocks += 1;
                        info.system_bytes += b.get("text").and_then(Value::as_str).map_or_else(|| b.to_string().len(), str::len) as u64;
                    }
                }
                Some(Value::String(t)) => {
                    info.system_blocks = 1;
                    info.system_bytes = t.len() as u64;
                }
                _ => {}
            }
            if let Some(a) = shape.get("tools").and_then(Value::as_array) {
                for t in a {
                    let name = t.get("name").and_then(Value::as_str).unwrap_or("(no name)").to_string();
                    info.tools.push((name, t.to_string().len() as u64));
                }
            }
            self.shapes.insert(h, info);
        }
    }

    fn unused(&mut self, t: String, len: u64) {
        let e = self.facts.unused.entry(t).or_insert((0, 0));
        e.0 += 1;
        e.1 += len;
    }

    fn handle(&mut self, v: &Value, len: u64, fi: usize, ti: usize) {
        let ty = v.get("type").and_then(Value::as_str).unwrap_or("");
        if ty == "api-request" || ty == "api-request-shape" {
            self.prefix_record(v, ty, len);
            return;
        }
        if !USED.contains(&ty) {
            self.unused(if ty.is_empty() { "(no type)".to_string() } else { ty.to_string() }, len);
            return;
        }
        if ty != "assistant" {
            if let Some(u) = v.get("uuid").and_then(Value::as_str) {
                if !self.seen_uuid.insert(u.to_string()) {
                    self.facts.duplicate_lines += 1;
                    return;
                }
            }
        }
        if let Some(ver) = v.get("version").and_then(Value::as_str) {
            *self.facts.versions.entry(ver.to_string()).or_insert(0) += 1;
        }
        match ty {
            "assistant" => self.assistant(v, fi, ti),
            "user" => self.user(v, ti),
            "attachment" => self.threads[ti].items.push(Item::Attachment),
            _ => self.system(v, len, ti),
        }
    }

    fn system(&mut self, v: &Value, len: u64, ti: usize) {
        let sub = v.get("subtype").and_then(Value::as_str).unwrap_or("");
        if sub == "compact_boundary" {
            let m = v.get("compactMetadata");
            let trigger = m.and_then(|m| m.get("trigger")).and_then(Value::as_str).unwrap_or("").to_string();
            let pre = m.map_or(0, |m| num(m, "preTokens"));
            let post = m.map_or(0, |m| num(m, "postTokens"));
            self.facts.compactions.push((trigger, pre, post));
            self.threads[ti].items.push(Item::Compact);
        } else {
            self.unused(format!("system/{sub}"), len);
        }
    }

    fn assistant(&mut self, v: &Value, fi: usize, ti: usize) {
        let Some(msg) = v.get("message") else {
            self.facts.bad_lines += 1;
            return;
        };
        let Some(id) = msg.get("id").and_then(Value::as_str) else {
            self.facts.bad_lines += 1;
            return;
        };
        let model = msg.get("model").and_then(Value::as_str).unwrap_or("").to_string();
        if model == "<synthetic>" {
            if self.seen_synthetic.insert(id.to_string()) {
                self.facts.synthetic_calls += 1;
            }
            return;
        }
        let tools: Vec<ToolUse> = msg
            .get("content")
            .and_then(Value::as_array)
            .map(|a| {
                a.iter().filter(|b| b.get("type").and_then(Value::as_str) == Some("tool_use")).filter_map(parse_tool_use).collect()
            })
            .unwrap_or_default();
        for t in &tools {
            self.tool_uses.entry(t.id.clone()).or_insert_with(|| t.clone());
        }
        if let Some(r) = self.seen_msg.get(id) {
            if r.file != fi {
                self.facts.duplicate_lines += 1;
                return;
            }
            self.facts.merged_lines += 1;
            if let Item::Call(c) = &mut self.threads[r.thread].items[r.item] {
                for t in tools {
                    if !c.tools.iter().any(|x| x.id == t.id) {
                        c.tools.push(t);
                    }
                }
            }
            return;
        }
        let usage = msg.get("usage");
        let top = usage.map(tok_from).unwrap_or_default();
        let mut billed = top;
        if let Some(items) = usage.and_then(|u| u.get("iterations")).and_then(Value::as_array) {
            if !items.is_empty() {
                billed = Tok::default();
                for it in items {
                    billed.add(&tok_from(it));
                }
                if !same_totals(&billed, &top) {
                    self.facts.calls_iterations_differ += 1;
                }
            }
        }
        let thinking = usage.and_then(|u| u.get("output_tokens_details")).and_then(|d| d.get("thinking_tokens")).and_then(Value::as_u64);
        if let Some(t) = thinking {
            self.facts.thinking_tokens += t;
            self.facts.calls_with_thinking_field += 1;
        }
        let req_ref = v.get("requestRef").and_then(Value::as_str).map(str::to_string);
        let ts = v.get("timestamp").and_then(Value::as_str).and_then(iso_to_ms);
        self.facts.calls += 1;
        let th = &mut self.threads[ti];
        self.seen_msg.insert(id.to_string(), MsgRef { file: fi, thread: ti, item: th.items.len() });
        th.items.push(Item::Call(Call { id: id.to_string(), model, ts, top, billed, thinking, tools, req_ref }));
    }

    fn user(&mut self, v: &Value, ti: usize) {
        let content = v.get("message").and_then(|m| m.get("content"));
        let tur = v.get("toolUseResult");
        let mut has_text = v.get("isCompactSummary").and_then(Value::as_bool) == Some(true);
        match content {
            Some(Value::String(_)) => has_text = true,
            Some(Value::Array(blocks)) => {
                let n_results = blocks.iter().filter(|b| b.get("type").and_then(Value::as_str) == Some("tool_result")).count();
                for b in blocks {
                    match b.get("type").and_then(Value::as_str) {
                        Some("tool_result") => {
                            let r = self.tool_result(b, if n_results == 1 { tur } else { None });
                            self.threads[ti].items.push(Item::Result(r));
                        }
                        _ => has_text = true,
                    }
                }
            }
            _ => {}
        }
        if has_text {
            self.threads[ti].items.push(Item::UserText);
        }
    }

    fn tool_result(&mut self, b: &Value, tur: Option<&Value>) -> ToolRes {
        let id = b.get("tool_use_id").and_then(Value::as_str).unwrap_or("").to_string();
        let mut bytes = 0u64;
        let mut images = 0u32;
        let mut image_sizes = Vec::new();
        let mut hash = FNV_SEED;
        match b.get("content") {
            Some(Value::String(s)) => {
                bytes = s.len() as u64;
                hash = fnv64(hash, s.as_bytes());
            }
            Some(Value::Array(parts)) => {
                for p in parts {
                    match p.get("type").and_then(Value::as_str) {
                        Some("text") => {
                            if let Some(t) = p.get("text").and_then(Value::as_str) {
                                bytes += t.len() as u64;
                                hash = fnv64(hash, t.as_bytes());
                                hash = fnv64(hash, b"\x1f");
                            }
                        }
                        Some("image") => {
                            images += 1;
                            image_sizes.extend(p.pointer("/source/data").and_then(Value::as_str).and_then(crate::pictures::size_of_base64));
                        }
                        _ => {}
                    }
                }
            }
            _ => {}
        }
        let is_error = b.get("is_error").and_then(Value::as_bool).unwrap_or(false);
        self.facts.tool_results += 1;
        let tu = self.tool_uses.get(&id);
        if tu.is_none() {
            self.facts.results_unknown_tool += 1;
        }
        let tool = tu.map_or("(unknown)".to_string(), |t| t.name.clone());
        let mut path = tu.and_then(|t| t.path.clone());
        let mut range = None;
        let mut req_range = None;
        if tool == "Read" {
            if let Some(t) = tu {
                let start = t.offset.unwrap_or(1).max(1);
                let end = t.limit.map_or(u64::MAX, |l| start.saturating_add(l).saturating_sub(1));
                range = Some((start, end));
                req_range = range;
            }
            if let Some(f) = tur.and_then(|t| t.get("file")) {
                if path.is_none() {
                    path = f.get("filePath").and_then(Value::as_str).map(str::to_string);
                }
                if let (Some(s), Some(n)) = (f.get("startLine").and_then(Value::as_u64), f.get("numLines").and_then(Value::as_u64)) {
                    range = Some((s, (s + n).saturating_sub(1).max(s)));
                }
            }
        }
        let mut changed = Vec::new();
        if let Some(files) = tur.and_then(|t| t.get("bashEditDiff")).and_then(|d| d.get("changedFiles")).and_then(Value::as_array) {
            self.facts.bash_changed_files += files.len() as u64;
            for f in files {
                let p = f.as_str().or_else(|| f.get("path").or_else(|| f.get("filePath")).and_then(Value::as_str));
                changed.extend(p.map(str::to_string));
            }
        }
        ToolRes {
            tool_use_id: id,
            tool,
            input_hash: tu.map_or(0, |t| t.input_hash),
            path,
            range,
            req_range,
            changed,
            bytes,
            images,
            image_sizes,
            is_error,
            hash,
            tokens: 0,
        }
    }
}
