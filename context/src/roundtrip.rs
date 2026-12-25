//! The round-trip report (plan section 8.1). A read-only call is a call whose tool calls are all Read, Grep
//! or Glob, or a shell command of a read-only program (`readonly.rs`). A run is two or more read-only calls
//! in sequence in one thread. For a run of length L, L - 1 calls are avoidable. This is an upper limit,
//! because a later read can depend on an earlier result.

use crate::prices::PriceTable;
use crate::reader::{Call, Dataset, Item};
use crate::util::{ratio, round};
use serde_json::{json, Value};
use std::collections::BTreeMap;

#[derive(Default)]
pub struct RoundTrip {
    pub calls: u64,
    pub multi_tool_calls: u64,
    /// Run length to the number of runs.
    pub runs: BTreeMap<u64, u64>,
    pub avoidable_calls: u64,
    /// The cache read cost of the context of each avoidable call, in dollars.
    pub saved_cost: f64,
    /// Pattern to (calls, cache read cost of those calls).
    pub patterns: BTreeMap<&'static str, (u64, f64)>,
}

pub fn pattern(c: &Call) -> &'static str {
    match c.tools.as_slice() {
        [] => "no tool",
        [t] if t.name == "Bash" || t.name == "PowerShell" => "one shell command",
        [t] if t.name == "Read" => "one Read",
        [_] => "one other tool",
        _ => "several tools",
    }
}

pub fn is_read_only_call(c: &Call) -> bool {
    !c.tools.is_empty() && c.tools.iter().all(|t| t.readonly)
}

pub fn run(ds: &Dataset, prices: &PriceTable) -> RoundTrip {
    let mut r = RoundTrip::default();
    for th in &ds.threads {
        let mut len = 0u64;
        let flush = |len: &mut u64, r: &mut RoundTrip| {
            if *len >= 2 {
                *r.runs.entry(*len).or_insert(0) += 1;
            }
            *len = 0;
        };
        for it in &th.items {
            match it {
                Item::Call(c) => {
                    let rp = prices.read_price(&c.model, c.top.context());
                    r.calls += 1;
                    r.multi_tool_calls += u64::from(c.tools.len() >= 2);
                    let p = r.patterns.entry(pattern(c)).or_insert((0, 0.0));
                    p.0 += 1;
                    p.1 += c.top.cr as f64 * rp;
                    if is_read_only_call(c) {
                        len += 1;
                        if len >= 2 {
                            r.avoidable_calls += 1;
                            r.saved_cost += c.top.context() as f64 * rp;
                        }
                    } else {
                        flush(&mut len, &mut r);
                    }
                }
                Item::Compact => flush(&mut len, &mut r),
                _ => {}
            }
        }
        flush(&mut len, &mut r);
    }
    r
}

impl RoundTrip {
    pub fn to_json(&self, total_cost: f64) -> Value {
        let runs: Vec<Value> = self.runs.iter().map(|(l, n)| json!({ "length": l, "runs": n, "avoidable_calls": n * (l - 1) })).collect();
        let pats: Vec<Value> = self
            .patterns
            .iter()
            .map(|(k, v)| json!({ "pattern": k, "calls": v.0, "share_of_calls": round(ratio(v.0 as f64, self.calls as f64), 4), "cache_read_cost_usd": round(v.1, 4) }))
            .collect();
        json!({
            "runs_by_length": { "value": runs, "class": "reconstructed" },
            "total_runs": { "value": self.runs.values().sum::<u64>(), "class": "reconstructed" },
            "avoidable_calls": { "value": self.avoidable_calls, "class": "reconstructed",
                "note": "Upper limit: a later read can depend on an earlier result." },
            "avoidable_share_of_calls": { "value": round(ratio(self.avoidable_calls as f64, self.calls as f64), 4), "class": "reconstructed" },
            "cost_upper_limit_usd": { "value": round(self.saved_cost, 4), "class": "estimated" },
            "cost_upper_limit_share": { "value": round(ratio(self.saved_cost, total_cost), 4), "class": "estimated" },
            "calls_with_two_or_more_tool_calls": { "value": self.multi_tool_calls, "class": "measured" },
            "share_of_calls_with_two_or_more_tool_calls": { "value": round(ratio(self.multi_tool_calls as f64, self.calls as f64), 4), "class": "measured" },
            "patterns": { "value": pats, "class": "measured" },
        })
    }

    pub fn text(&self, total_cost: f64) -> Vec<String> {
        let runs: u64 = self.runs.values().sum();
        let bucket = |lo: u64, hi: u64| self.runs.range(lo..=hi).map(|(_, n)| n).sum::<u64>();
        let mut v = vec![format!(
            "Round trips [reconstructed]: {runs} runs of 2 or more read-only calls (length 2: {}, 3: {}, 4-5: {}, 6 or more: {}). Avoidable calls (upper limit): {} of {} ({:.1}%). Cost upper limit ${:.2} ({:.1}% of total).",
            bucket(2, 2), bucket(3, 3), bucket(4, 5), bucket(6, u64::MAX), self.avoidable_calls, self.calls,
            100.0 * ratio(self.avoidable_calls as f64, self.calls as f64), self.saved_cost, 100.0 * ratio(self.saved_cost, total_cost)
        )];
        v.push(format!("  Calls with 2 or more tool calls [measured]: {:.1}%.", 100.0 * ratio(self.multi_tool_calls as f64, self.calls as f64)));
        let pats: Vec<String> = self.patterns.iter().map(|(k, p)| format!("{k} {:.1}% (${:.2})", 100.0 * ratio(p.0 as f64, self.calls as f64), p.1)).collect();
        v.push(format!("  Patterns, share of calls (cache read cost): {}.", pats.join(", ")));
        v
    }
}
