//! The prefix report (plan section 8.1). For each thread kind it gives the prefix size (the context size of
//! the first call), the first cost and the carry cost of the prefix. The composition (system prompt, tool
//! definitions by server, first messages) comes from the keys and sizes of the `api-request` and
//! `api-request-shape` records. Their text is not kept. The bytes of the first messages come from the size
//! of the `api-request-blob` lines that the first request lists; the blob content is not parsed.

use crate::carry::Carry;
use crate::reader::{Dataset, Item};
use crate::util::{percentile, ratio, round};
use serde_json::{json, Value};
use std::collections::BTreeMap;

/// The bytes of a blob line that are not the message: the keys, the session ID and the hash.
const BLOB_OVERHEAD: u64 = 150;

#[derive(Default)]
struct Kind {
    ctxs: Vec<f64>,
    with_shape: u64,
    system: u64,
    tools: u64,
    tool_count: u64,
    first_msgs: u64,
    msgs_found: u64,
    prefix_tokens_with_shape: u64,
}

/// `mcp__<server>__tool` gives `<server>`. Any other name is built-in.
pub fn server_of(tool: &str) -> String {
    match tool.strip_prefix("mcp__") {
        Some(rest) => rest.split("__").next().unwrap_or("").to_string(),
        None => "built-in".to_string(),
    }
}

pub struct PrefixReport {
    pub json: Value,
    pub text: Vec<String>,
}

pub fn run(ds: &Dataset, carry: &Carry) -> PrefixReport {
    let mut kinds: BTreeMap<String, Kind> = BTreeMap::new();
    let mut servers: BTreeMap<String, (u64, u64)> = BTreeMap::new();
    for th in &ds.threads {
        let Some(first) = th.items.iter().find_map(|i| if let Item::Call(c) = i { Some(c) } else { None }) else { continue };
        let k = kinds.entry(th.kind()).or_default();
        let ctx = first.top.context();
        k.ctxs.push(ctx as f64);
        let Some(req) = first.req_ref.as_ref().and_then(|r| ds.requests.get(r)) else { continue };
        let Some(shape) = ds.shapes.get(&req.shape_hash) else { continue };
        k.with_shape += 1;
        k.prefix_tokens_with_shape += ctx;
        k.system += shape.system_bytes;
        k.tools += shape.tools.iter().map(|t| t.1).sum::<u64>();
        k.tool_count += shape.tools.len() as u64;
        for (name, bytes) in &shape.tools {
            let e = servers.entry(server_of(name)).or_insert((0, 0));
            e.0 += bytes;
            e.1 += 1;
        }
        let blobs: Vec<u64> = req.tail.iter().filter_map(|h| ds.blobs.get(h)).copied().collect();
        if !blobs.is_empty() {
            k.msgs_found += 1;
            k.first_msgs += blobs.iter().map(|b| b.saturating_sub(BLOB_OVERHEAD)).sum::<u64>();
        }
    }
    let mut list: Vec<(&String, &Kind)> = kinds.iter().collect();
    list.sort_by(|a, b| b.1.ctxs.len().cmp(&a.1.ctxs.len()).then(a.0.cmp(b.0)));
    let mut kinds_json = Vec::new();
    let mut text = Vec::new();
    for (name, k) in &list {
        let mut c = k.ctxs.clone();
        c.sort_by(|a, b| a.total_cmp(b));
        let pc = carry.kinds.get(*name);
        let n = k.with_shape.max(1) as f64;
        let (sys, tools, msgs) = (k.system as f64 / n, k.tools as f64 / n, k.first_msgs as f64 / k.msgs_found.max(1) as f64);
        let sum = sys + tools + if k.msgs_found > 0 { msgs } else { 0.0 };
        let mean_tokens = k.prefix_tokens_with_shape as f64 / n;
        let split = |b: f64| if k.with_shape > 0 { json!(round(mean_tokens * ratio(b, sum), 0)) } else { Value::Null };
        kinds_json.push(json!({
            "kind": name, "threads": c.len(),
            "prefix_tokens": { "median": percentile(&c, 0.5), "p90": percentile(&c, 0.9), "max": c.last(), "class": "measured" },
            "prefix_first_cost_usd": pc.map(|p| round(p.first_cost, 2)),
            "prefix_carry_cost_usd": pc.map(|p| round(p.carry_cost, 2)),
            "composition": if k.with_shape == 0 { Value::Null } else { json!({
                "class": "reconstructed", "threads_with_shape": k.with_shape,
                "mean_system_bytes": round(sys, 0), "mean_tool_definition_bytes": round(tools, 0), "mean_tools": round(k.tool_count as f64 / n, 1),
                "mean_first_message_bytes": if k.msgs_found > 0 { json!(round(msgs, 0)) } else { Value::Null },
                "mean_prefix_tokens": round(mean_tokens, 0),
                "tokens_system": split(sys), "tokens_tools": split(tools), "tokens_first_messages": if k.msgs_found > 0 { split(msgs) } else { Value::Null },
            }) },
        }));
        if text.len() < 6 {
            text.push(format!(
                "  {name}: {} threads, prefix median {} p90 {} max {}, first ${:.2}, carry ${:.2}.",
                c.len(), percentile(&c, 0.5).unwrap_or(0.0) as u64, percentile(&c, 0.9).unwrap_or(0.0) as u64, c.last().copied().unwrap_or(0.0) as u64,
                pc.map_or(0.0, |p| p.first_cost), pc.map_or(0.0, |p| p.carry_cost)
            ));
        }
    }
    // Composition over all threads that have a shape, by bytes.
    let tot_with: u64 = kinds.values().map(|k| k.with_shape).sum();
    let sys: u64 = kinds.values().map(|k| k.system).sum();
    let tools: u64 = kinds.values().map(|k| k.tools).sum();
    let msgs: u64 = kinds.values().map(|k| k.first_msgs).sum();
    let msgs_n: u64 = kinds.values().map(|k| k.msgs_found).sum();
    let toks: u64 = kinds.values().map(|k| k.prefix_tokens_with_shape).sum();
    let mut srv: Vec<(&String, &(u64, u64))> = servers.iter().collect();
    srv.sort_by(|a, b| b.1 .0.cmp(&a.1 .0).then(a.0.cmp(b.0)));
    let servers_json: Vec<Value> = srv
        .iter()
        .map(|(s, (b, n))| json!({ "server": s, "mean_bytes_per_thread": round(*b as f64 / tot_with.max(1) as f64, 0), "tools_per_thread": round(*n as f64 / tot_with.max(1) as f64, 1) }))
        .collect();
    let available = tot_with > 0;
    let mean = |x: u64, n: u64| x as f64 / n.max(1) as f64;
    let total_bytes = mean(sys, tot_with) + mean(tools, tot_with) + if msgs_n > 0 { mean(msgs, msgs_n) } else { 0.0 };
    let mean_tokens = mean(toks, tot_with);
    let share = |b: f64| round(ratio(b, total_bytes), 4);
    if available {
        text.push(format!(
            "  Composition [reconstructed], {tot_with} threads with a shape: system prompt {} bytes ({:.0}%), tool definitions {} bytes ({:.0}%, {:.0} tools), first messages {} bytes ({:.0}%) of a mean prefix of {:.0} tokens.",
            mean(sys, tot_with) as u64, 100.0 * share(mean(sys, tot_with)), mean(tools, tot_with) as u64, 100.0 * share(mean(tools, tot_with)),
            mean(kinds.values().map(|k| k.tool_count).sum(), tot_with),
            mean(msgs, msgs_n) as u64, 100.0 * share(if msgs_n > 0 { mean(msgs, msgs_n) } else { 0.0 }), mean_tokens
        ));
        let top: Vec<String> = srv.iter().take(4).map(|(s, (b, _))| format!("{s} {} bytes", (*b as f64 / tot_with as f64) as u64)).collect();
        text.push(format!("  Tool definitions by server (mean bytes per thread): {}.", top.join(", ")));
    } else {
        text.push("  Composition: unavailable (no api-request-shape record matches a first call).".to_string());
    }
    let json = json!({
        "kinds": kinds_json,
        "composition": { "class": if available { "reconstructed" } else { "unavailable" }, "available": available, "threads_with_shape": tot_with,
            "mean_system_bytes": round(mean(sys, tot_with), 0), "mean_tool_definition_bytes": round(mean(tools, tot_with), 0),
            "mean_first_message_bytes": if msgs_n > 0 { json!(round(mean(msgs, msgs_n), 0)) } else { Value::Null },
            "mean_prefix_tokens": round(mean_tokens, 0),
            "share_system": share(mean(sys, tot_with)), "share_tools": share(mean(tools, tot_with)),
            "share_first_messages": if msgs_n > 0 { json!(share(mean(msgs, msgs_n))) } else { Value::Null },
            "tools_by_server": servers_json,
            "note": "Bytes come from the sizes in api-request-shape and api-request-blob lines. Tokens are divided by bytes. The text is not read." },
    });
    PrefixReport { json, text }
}
