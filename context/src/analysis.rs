//! The report: totals, cost, tool results, duplicates, cache rewrites, calibration, carry and detectors.
//! It builds the JSON report and the text summary (at most 80 lines) from one pass of numbers.

use crate::calib;
use crate::carry;
use crate::detect;
use crate::each;
use crate::prefix;
use crate::roundtrip;
use crate::sim;
use crate::prices::{Cost, PriceTable};
use crate::reader::{Dataset, Item, Tok};
use crate::util::{percentile, ratio, round, Redactor};
use serde_json::{json, Map, Value};
use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write;

pub const SUPPORTED_FIRST: (u64, u64, u64) = (2, 1, 345);
pub const SUPPORTED_LAST: (u64, u64, u64) = (2, 1, 353);

#[derive(Clone, Debug)]
pub struct Options {
    pub top: usize,
    pub redact: bool,
    /// One row for each path (the comparison of projects).
    pub each: bool,
    /// With `each`: paths with fewer calls go into one row.
    pub min_calls: u64,
}

impl Default for Options {
    fn default() -> Options {
        Options { top: 10, redact: false, each: false, min_calls: 0 }
    }
}

pub struct Report {
    pub json: Value,
    pub text: String,
}

fn m(value: impl Into<Value>, class: &str) -> Value {
    json!({ "value": value.into(), "class": class })
}

fn tok_json(t: &Tok) -> Value {
    json!({ "input": t.input, "cache_write_5m": t.cw5, "cache_write_1h": t.cw1, "cache_read": t.cr, "output": t.output })
}

fn cost_json(c: &Cost) -> Value {
    let t = c.total();
    let part = |x: f64| json!({ "usd": round(x, 4), "share": round(ratio(x, t), 4) });
    json!({
        "total_usd": round(t, 4),
        "uncached_input": part(c.input),
        "cache_write_5m": part(c.write5),
        "cache_write_1h": part(c.write1),
        "cache_read": part(c.read),
        "output": part(c.output),
    })
}

fn version_tuple(v: &str) -> Option<(u64, u64, u64)> {
    let mut it = v.split('.').map(|p| p.parse::<u64>().ok());
    Some((it.next()??, it.next()??, it.next()??))
}

fn int(n: u64) -> String {
    let s = n.to_string();
    let mut out = String::new();
    for (i, c) in s.chars().enumerate() {
        if i > 0 && (s.len() - i).is_multiple_of(3) {
            out.push(',');
        }
        out.push(c);
    }
    out
}

fn pct(x: f64) -> String {
    format!("{:.1}%", x * 100.0)
}

#[derive(Default)]
struct Agg {
    calls: u64,
    tok: Tok,
    cost: Cost,
}

impl Agg {
    fn add(&mut self, t: &Tok, c: Option<&Cost>) {
        self.calls += 1;
        self.tok.add(t);
        if let Some(c) = c {
            self.cost.add(c);
        }
    }
}

pub fn analyze(mut ds: Dataset, prices: &PriceTable, opts: &Options) -> Report {
    let red = Redactor { on: opts.redact };
    let top = opts.top;
    let cal = calib::run(&ds);
    calib::assign_tokens(&mut ds, &cal);
    let det = detect::run(&ds, top, &red);
    let carry = carry::run(&ds, prices);
    let each = opts.each.then(|| each::run(&ds, prices, opts.min_calls, &red));
    let prefix = prefix::run(&ds, &carry);
    let trips = roundtrip::run(&ds, prices);
    let sim = sim::run(&ds, prices);

    // Tokens and cost.
    let mut total = Agg::default();
    let mut by_model: BTreeMap<String, Agg> = BTreeMap::new();
    let mut by_kind: [Agg; 2] = [Agg::default(), Agg::default()];
    let mut by_session: BTreeMap<String, Agg> = BTreeMap::new();
    let mut no_price: BTreeSet<String> = BTreeSet::new();
    let mut thread_rows: Vec<(f64, Value)> = Vec::new();
    for th in &ds.threads {
        let mut ctxs: Vec<f64> = Vec::new();
        let (mut sum_ctx, mut sum_new) = (0u64, 0u64);
        let mut first_ctx = None;
        let mut tcost = 0.0;
        let mut calls = 0u64;
        for it in &th.items {
            let Item::Call(c) = it else { continue };
            let cost = prices.cost(&c.model, c.top.context(), &c.billed);
            if cost.is_none() {
                no_price.insert(c.model.clone());
            }
            total.add(&c.billed, cost.as_ref());
            by_model.entry(c.model.clone()).or_default().add(&c.billed, cost.as_ref());
            by_kind[usize::from(!th.is_main())].add(&c.billed, cost.as_ref());
            by_session.entry(th.session.clone()).or_default().add(&c.billed, cost.as_ref());
            let ctx = c.top.context();
            ctxs.push(ctx as f64);
            sum_ctx += ctx;
            sum_new += c.top.input + c.top.cache_write();
            first_ctx.get_or_insert(ctx);
            tcost += cost.map_or(0.0, |x| x.total());
            calls += 1;
        }
        if calls == 0 {
            continue;
        }
        ctxs.sort_by(|a, b| a.total_cmp(b));
        let kindname = if th.is_main() { "main" } else { "subagent" };
        thread_rows.push((
            tcost,
            json!({
                "thread": th.label(), "kind": kindname, "calls": calls,
                "context_median": percentile(&ctxs, 0.5).map(|v| v as u64),
                "context_p90": percentile(&ctxs, 0.9).map(|v| v as u64),
                "context_max": ctxs.last().map(|v| *v as u64),
                "processing_ratio": round(ratio(sum_ctx as f64, sum_new as f64), 2),
                "thread_prefix_tokens": first_ctx,
                "estimated_cost_usd": round(tcost, 4),
            }),
        ));
    }
    thread_rows.sort_by(|a, b| b.0.total_cmp(&a.0));

    // Tool results.
    #[derive(Default)]
    struct ToolAgg {
        count: u64,
        bytes: u64,
        tokens: u64,
        images: u64,
        errors: u64,
    }
    let mut tools: BTreeMap<String, ToolAgg> = BTreeMap::new();
    for th in &ds.threads {
        for it in &th.items {
            if let Item::Result(r) = it {
                let t = tools.entry(r.tool.clone()).or_default();
                t.count += 1;
                t.bytes += r.bytes;
                t.tokens += r.tokens;
                t.images += u64::from(r.images);
                t.errors += u64::from(r.is_error);
            }
        }
    }
    let all_tokens: u64 = tools.values().map(|t| t.tokens).sum();
    let all_bytes: u64 = tools.values().map(|t| t.bytes).sum();
    let mut tool_list: Vec<(&String, &ToolAgg)> = tools.iter().collect();
    tool_list.sort_by(|a, b| b.1.tokens.cmp(&a.1.tokens).then(a.0.cmp(b.0)));
    let tools_json: Vec<Value> = tool_list
        .iter()
        .map(|(n, t)| {
            json!({ "tool": n, "results": t.count, "text_bytes": t.bytes, "estimated_tokens": t.tokens,
                    "share_of_tokens": round(ratio(t.tokens as f64, all_tokens as f64), 4),
                    "share_of_bytes": round(ratio(t.bytes as f64, all_bytes as f64), 4),
                    "image_parts": t.images, "errors": t.errors })
        })
        .collect();
    let tool_share = |name: &str| tools.get(name).map_or(0.0, |t| ratio(t.tokens as f64, all_tokens as f64));

    // Cache rewrites.
    let rewrite_share = ratio(det.rewrite.tokens as f64, det.cache_write_total as f64);
    let cause_json: Map<String, Value> = det
        .rewrite_by_cause
        .iter()
        .map(|(k, v)| (k.to_string(), json!({ "count": v.0, "cache_write_tokens": v.1 })))
        .collect();

    // Reader facts.
    let f = &ds.facts;
    let unused: Map<String, Value> = f.unused.iter().map(|(k, v)| (k.clone(), json!({ "lines": v.0, "bytes": v.1 }))).collect();
    let versions: Map<String, Value> = f.versions.iter().map(|(k, v)| (k.clone(), json!(v))).collect();
    let version_warnings: Vec<String> = f
        .versions
        .keys()
        .filter(|v| version_tuple(v).is_none_or(|t| t < SUPPORTED_FIRST || t > SUPPORTED_LAST))
        .map(|v| format!("Version {v} is outside 2.1.345 to 2.1.353. The format can be different."))
        .collect();
    let error_total: u64 = tools.values().map(|t| t.errors).sum();
    let mut err_list: Vec<(&String, u64)> = tools.iter().filter(|(_, t)| t.errors > 0).map(|(k, t)| (k, t.errors)).collect();
    err_list.sort_by(|a, b| b.1.cmp(&a.1).then(a.0.cmp(b.0)));
    err_list.truncate(5);
    let errors_top: Vec<Value> = err_list.iter().map(|(k, n)| json!({ "tool": k, "errors": n })).collect();
    let compact_pre: u64 = f.compactions.iter().map(|c| c.1).sum();
    let compact_post: u64 = f.compactions.iter().map(|c| c.2).sum();

    let tot_cost = total.cost.total();
    let attributed: f64 = carry.sources.values().map(|s| s.attributed()).sum();
    let sessions_json: Vec<Value> = by_session
        .iter()
        .map(|(s, a)| json!({ "session": s, "calls": a.calls, "tokens": tok_json(&a.tok), "estimated_cost_usd": round(a.cost.total(), 4) }))
        .collect();
    let models_json: Map<String, Value> = by_model
        .iter()
        .map(|(k, a)| {
            let mut v = cost_json(&a.cost);
            v["calls"] = json!(a.calls);
            v["tokens"] = tok_json(&a.tok);
            v["in_price_table"] = json!(prices.get(k).is_some());
            (k.clone(), v)
        })
        .collect();
    let kind_json = |a: &Agg| {
        let mut v = cost_json(&a.cost);
        v["calls"] = json!(a.calls);
        v["tokens"] = tok_json(&a.tok);
        v["share_of_cost"] = json!(round(ratio(a.cost.total(), tot_cost), 4));
        v
    };

    let json = json!({
        "schema_version": 1,
        "program": "ConquerorContext",
        "program_version": env!("CARGO_PKG_VERSION"),
        "redacted_paths": opts.redact,
        "price_table": { "as_of": prices.as_of, "source": prices.source, "note": prices.note,
                         "models": prices.models.keys().collect::<Vec<_>>() },
        "reader": {
            "files": m(f.files, "measured"),
            "unreadable_files": m(f.unreadable_files, "measured"),
            "lines": m(f.lines, "measured"),
            "bad_lines": m(f.bad_lines, "measured"),
            "duplicate_lines_removed": m(f.duplicate_lines, "measured"),
            "merged_block_lines": m(f.merged_lines, "measured"),
            "synthetic_calls_skipped": m(f.synthetic_calls, "measured"),
            "calls_where_iterations_differ_from_top_level": m(f.calls_iterations_differ, "measured"),
            "tool_results": m(f.tool_results, "measured"),
            "tool_results_without_known_tool_call": m(f.results_unknown_tool, "measured"),
            "unused_record_types": m(Value::Object(unused), "measured"),
            "versions_seen": m(Value::Object(versions), "measured"),
            "version_warnings": version_warnings,
            "models_without_price": m(no_price.iter().map(String::as_str).collect::<Vec<_>>(), "measured"),
            "bash_changed_files": m(f.bash_changed_files, "measured"),
            "prefix_records": m(Value::Object(f.prefix_records.iter().map(|(k, v)| (k.clone(), json!({ "lines": v.0, "bytes": v.1 }))).collect()), "measured"),
            "tool_results_with_error_flag": m(json!({ "total": error_total, "top_tools": errors_top }), "measured"),
        },
        "totals": {
            "api_calls": m(total.calls, "measured"),
            "tokens_billed": m(tok_json(&total.tok), "measured"),
            "thinking_tokens": m(f.thinking_tokens, "measured"),
            "calls_with_thinking_field": m(f.calls_with_thinking_field, "measured"),
            "compactions": m(f.compactions.len() as u64, "measured"),
            "compaction_pre_tokens": m(compact_pre, "measured"),
            "compaction_post_tokens": m(compact_post, "measured"),
        },
        "cost": {
            "total": m(cost_json(&total.cost), "estimated"),
            "by_model": m(Value::Object(models_json), "estimated"),
            "main_thread": m(kind_json(&by_kind[0]), "estimated"),
            "subagents": m(kind_json(&by_kind[1]), "estimated"),
            "note": "List price of the billed tokens. It is not the bill.",
        },
        "tool_results": {
            "by_tool": m(tools_json, "estimated"),
            "total_estimated_tokens": m(all_tokens, "estimated"),
            "total_text_bytes": m(all_bytes, "measured"),
            "calibration_available": cal.available(),
            "note": "Bytes are measured. Tokens are estimated by the calibration. Image parts are counted, not turned into tokens.",
        },
        "read_duplicates": {
            "read_results": m(det.read_count, "measured"),
            "read_estimated_tokens": m(det.read_tokens, "estimated"),
            "exact_duplicate_reads": m(det.dup.count, "reconstructed"),
            "exact_duplicate_tokens": m(det.dup.tokens, "estimated"),
            "exact_duplicate_share_of_read_tokens": m(round(ratio(det.dup.tokens as f64, det.read_tokens as f64), 4), "estimated"),
            "repeat_read_request": m(json!({
                "count": det.repeat.count,
                "text_bytes_delivered": det.repeat.bytes,
                "estimated_tokens": det.repeat.tokens,
                "delivered_under_400_bytes": det.repeat.short,
                "image_repeats_not_counted": det.repeat.image_repeats,
                "share_of_read_tokens": round(ratio(det.repeat.tokens as f64, det.read_tokens as f64), 4),
            }), "reconstructed"),
            "rereads_after_compaction": m(det.reread.count, "reconstructed"),
            "reread_tokens": m(det.reread.tokens, "estimated"),
            "reread_share_of_read_tokens": m(round(ratio(det.reread.tokens as f64, det.read_tokens as f64), 4), "estimated"),
        },
        "cross_session_reads": {
            "read_text_bytes": m(det.read_bytes, "measured"),
            "bytes_of_files_read_in_3_or_more_sessions": m(det.cross_session_bytes, "reconstructed"),
            "share_of_read_bytes": m(round(ratio(det.cross_session_bytes as f64, det.read_bytes as f64), 4), "reconstructed"),
            "top_files": m(det.cross_session_files.iter().map(|(p, s, b, r)| json!({"path": p, "sessions": s, "bytes": b, "reads": r})).collect::<Vec<_>>(), "reconstructed"),
        },
        "cache_rewrites": {
            "count": m(det.rewrite.count, "reconstructed"),
            "cache_write_tokens_in_rewrites": m(det.rewrite.tokens, "measured"),
            "all_cache_write_tokens": m(det.cache_write_total, "measured"),
            "share_of_cache_write_tokens": m(round(rewrite_share, 4), "reconstructed"),
            "by_cause": m(Value::Object(cause_json), "reconstructed"),
        },
        "prefix_report": prefix.json,
        "round_trips": trips.to_json(tot_cost),
        "compaction_simulation": sim.to_json(),
        "projects": each.as_ref().map(each::Each::to_json),
        "calibration": cal.to_json(),
        "carry": carry.to_json(tot_cost),
        "detectors": det.findings_json(),
        "sessions": sessions_json,
        "threads": thread_rows.iter().map(|r| r.1.clone()).collect::<Vec<_>>(),
        "unavailable": {
            "bill": "Not in the transcript. The report gives a list-price estimate only.",
            "subscription_allowance": "No conversion from tokens is documented.",
            "active_context_content": "The transcript does not show what the model holds in its context.",
        },
    });

    // The text summary.
    let mut t = String::new();
    let mut w = |s: String| {
        let _ = writeln!(t, "{s}");
    };
    w(format!("ConquerorContext profile (schema 1). Prices as of {}.", prices.as_of));
    w(format!(
        "Reader: {} files, {} lines, {} bad lines, {} duplicate lines removed, {} block lines merged, {} synthetic calls skipped.",
        int(f.files), int(f.lines), int(f.bad_lines), int(f.duplicate_lines), int(f.merged_lines), int(f.synthetic_calls)
    ));
    w(format!(
        "Calls: {} (main {}, subagents {}). Sum of iterations differs from the top level in {} calls.",
        int(total.calls), int(by_kind[0].calls), int(by_kind[1].calls), int(f.calls_iterations_differ)
    ));
    w(format!(
        "Tokens [measured]: input {}, cache write 5m {}, cache write 1h {}, cache read {}, output {}.",
        int(total.tok.input), int(total.tok.cw5), int(total.tok.cw1), int(total.tok.cr), int(total.tok.output)
    ));
    w(format!("Compactions: {} (tokens before {}, after {}). Thinking tokens (where given): {}.", f.compactions.len(), int(compact_pre), int(compact_post), int(f.thinking_tokens)));
    w(format!("Estimated list cost [estimated]: ${:.2}. Models with no price: {}.", tot_cost, if no_price.is_empty() { "none".to_string() } else { no_price.iter().cloned().collect::<Vec<_>>().join(", ") }));
    let c = &total.cost;
    w(format!(
        "  By price class: uncached input ${:.2} ({}), 5m write ${:.2} ({}), 1h write ${:.2} ({}), cache read ${:.2} ({}), output ${:.2} ({}).",
        c.input, pct(ratio(c.input, tot_cost)), c.write5, pct(ratio(c.write5, tot_cost)), c.write1, pct(ratio(c.write1, tot_cost)),
        c.read, pct(ratio(c.read, tot_cost)), c.output, pct(ratio(c.output, tot_cost))
    ));
    for (k, a) in &by_model {
        w(format!("  Model {k}: {} calls, ${:.2} ({}).", int(a.calls), a.cost.total(), pct(ratio(a.cost.total(), tot_cost))));
    }
    w(format!(
        "  Main threads ${:.2} ({}). Subagents ${:.2} ({}).",
        by_kind[0].cost.total(), pct(ratio(by_kind[0].cost.total(), tot_cost)), by_kind[1].cost.total(), pct(ratio(by_kind[1].cost.total(), tot_cost))
    ));
    w(format!("Tool results [bytes measured, tokens estimated]: {} text bytes, {} tokens.", int(all_bytes), int(all_tokens)));
    let mut rest = (0u64, 0u64, 0u64);
    for (i, (n, a)) in tool_list.iter().enumerate() {
        if i < 3 || matches!(n.as_str(), "Read" | "Bash" | "Grep") {
            w(format!("  {}: {} results, {} bytes, {} tokens ({}), {} image parts.", n, int(a.count), int(a.bytes), int(a.tokens), pct(tool_share(n)), a.images));
        } else {
            rest.0 += a.count;
            rest.1 += a.bytes;
            rest.2 += a.tokens;
        }
    }
    w(format!("  Other tools: {} results, {} bytes, {} tokens ({}).", int(rest.0), int(rest.1), int(rest.2), pct(ratio(rest.2 as f64, all_tokens as f64))));
    w(format!(
        "Read results: {} ({} estimated tokens). Exact duplicates in one segment: {}, {} tokens ({} of Read tokens). Rereads after compaction: {}, {} tokens ({}).",
        int(det.read_count), int(det.read_tokens), int(det.dup.count), int(det.dup.tokens), pct(ratio(det.dup.tokens as f64, det.read_tokens as f64)),
        int(det.reread.count), int(det.reread.tokens), pct(ratio(det.reread.tokens as f64, det.read_tokens as f64))
    ));
    w(format!(
        "Repeat read requests (same path, overlapping range, no change between): {}, {} bytes delivered, {} under 400 bytes, {} tokens; {} image repeats not counted.",
        int(det.repeat.count), int(det.repeat.bytes), int(det.repeat.short), int(det.repeat.tokens), int(det.repeat.image_repeats)
    ));
    w(format!(
        "Files read in 3 or more sessions: {} of {} Read bytes ({}).",
        int(det.cross_session_bytes), int(det.read_bytes), pct(ratio(det.cross_session_bytes as f64, det.read_bytes as f64))
    ));
    for (p, s, b, r) in det.cross_session_files.iter().take(5) {
        w(format!("  {p}: {s} sessions, {r} reads, {} bytes.", int(*b)));
    }
    w(format!(
        "Cache rewrites with no compaction: {}, {} cache write tokens, {} of all cache writes ({}).",
        int(det.rewrite.count), int(det.rewrite.tokens), int(det.cache_write_total), pct(rewrite_share)
    ));
    for (k, v) in &det.rewrite_by_cause {
        w(format!("  Cause {k}: {} rewrites, {} tokens.", int(v.0), int(v.1)));
    }
    let pm = |k: &carry::KindAgg| pct(ratio(k.prefix_token_calls as f64, k.measured_cache_read as f64));
    w(format!("Thread prefix carried, as share of measured cache reads [reconstructed]: subagents {}, main threads {}.", pm(&carry.sub), pm(&carry.main)));
    w("Calibration [estimated] (fit on even sessions, test on odd sessions):".to_string());
    let mut cal_lines = cal.models.iter().map(|(k, v)| (k.as_str(), v)).collect::<Vec<_>>();
    cal_lines.push(("(all models)", &cal.global));
    for (k, v) in cal_lines {
        let e = |x: Option<f64>| x.map_or("n/a".to_string(), pct);
        w(format!(
            "  {k}: a={} b={} fit {} test {} median error {} p90 error {}.",
            v.train.map_or("n/a".to_string(), |f| format!("{:.3}", f.a)),
            v.train.map_or("n/a".to_string(), |f| format!("{:.1}", f.b)),
            v.n_train, v.n_test, e(v.median_err), e(v.p90_err)
        ));
    }
    w(format!(
        "Attributed cost by source [estimated] (first = write in the first call, or input cost of a first call; carry = cache reads; sum {} of ${:.2} estimated; remainder ${:.2}):",
        pct(ratio(attributed, tot_cost)), tot_cost, tot_cost - attributed
    ));
    let mut asrc: Vec<_> = carry.sources.iter().collect();
    asrc.sort_by(|a, b| b.1.attributed().total_cmp(&a.1.attributed()).then(a.0.cmp(b.0)));
    for (n, s) in asrc.iter().take(9) {
        w(format!(
            "  {n}: first ${:.2}, carry ${:.2}, output ${:.2}, sum ${:.2} ({}).",
            s.first_cost, s.cost, s.output_cost, s.attributed(), pct(ratio(s.attributed(), tot_cost))
        ));
    }
    if let Some(e) = &each {
        for l in e.text() {
            w(l);
        }
    }
    w("Prefix report (size = context of the first call) [measured]:".to_string());
    for l in prefix.text {
        w(l);
    }
    for l in trips.text(tot_cost) {
        w(l);
    }
    for l in sim.text() {
        w(l);
    }
    let mut ratios = carry.thread_ratios.clone();
    ratios.sort_by(|a, b| a.total_cmp(b));
    w(format!(
        "Carry [estimated]: modelled carried tokens / measured cache reads = {:.3} (median over {} threads {}). Sources explain {} of the context of later calls.",
        ratio(carry.modelled_token_calls as f64, carry.measured_cache_read as f64), ratios.len(),
        percentile(&ratios, 0.5).map_or("n/a".to_string(), |v| format!("{v:.3}")),
        pct(ratio(carry.modelled_token_calls as f64, carry.measured_context_later as f64))
    ));
    let total_tc: u64 = carry.sources.values().map(|s| s.token_calls).sum();
    let mut srcs: Vec<_> = carry.sources.iter().collect();
    srcs.sort_by(|a, b| b.1.token_calls.cmp(&a.1.token_calls).then(a.0.cmp(b.0)));
    for (n, s) in srcs.iter().take(8) {
        w(format!("  {n}: introduced {}, carried {} ({}), carry cost ${:.2}.", int(s.introduced), int(s.token_calls), pct(ratio(s.token_calls as f64, total_tc as f64)), s.cost));
    }
    w("Detectors (count, estimated tokens):".to_string());
    if let Some(l) = det.findings.iter().find(|x| x.name == "large_result") {
        if let Some(o) = l.extra.as_object() {
            let parts: Vec<String> = o.iter().map(|(k, v)| format!("{k} {} / {}", v["count"], int(v["tokens"].as_u64().unwrap_or(0)))).collect();
            w(format!("  large_result by tool (count / tokens): {}.", parts.join(", ")));
        }
    }
    let mut fl: Vec<_> = det.findings.iter().collect();
    fl.sort_by(|a, b| b.tokens.cmp(&a.tokens).then(a.name.cmp(b.name)));
    for x in fl {
        w(format!("  {}: {}, {} tokens.", x.name, int(x.count), int(x.tokens)));
    }
    let unused_total: u64 = f.unused.values().map(|v| v.1).sum();
    let mut un: Vec<_> = f.unused.iter().collect();
    un.sort_by_key(|a| std::cmp::Reverse(a.1 .1));
    w(format!(
        "Unused record types: {} bytes. Largest: {}.",
        int(unused_total),
        un.iter().take(4).map(|(k, v)| format!("{k} {} lines {} bytes", int(v.0), int(v.1))).collect::<Vec<_>>().join("; ")
    ));
    w(format!("Versions seen: {}.", f.versions.keys().cloned().collect::<Vec<_>>().join(", ")));
    for wv in &version_warnings {
        w(format!("Warning: {wv}"));
    }
    Report { json, text: t }
}
