//! Carry attribution (plan section 6.5). An item that enters the context is processed again in each later
//! call until a compaction or the end of the thread. For each source this file computes the introduced
//! tokens, the carried token-calls and the carry cost at the cache read price. It compares the carried
//! tokens with the measured cache reads.
//!
//! An item that enters the context after call k is first in the context of call k+1. There it is a cache
//! write. It is a cache read from call k+2 on. The first call of a segment has no separate write: its first
//! cost is its measured input-side cost.

use crate::prices::PriceTable;
use crate::reader::{Dataset, Item, Tok};
use crate::util::{percentile, ratio, round};
use serde_json::{json, Value};
use std::collections::BTreeMap;

#[derive(Default, Clone)]
pub struct SrcAgg {
    pub introduced: u64,
    pub token_calls: u64,
    /// The carry cost: the tokens in the calls that read them from the cache.
    pub cost: f64,
    /// The write cost in the first call that holds the item (for a prefix: the input cost of the first call).
    pub first_cost: f64,
    /// The measured output tokens at the output price (the source `assistant_output` only).
    pub output_cost: f64,
}

impl SrcAgg {
    pub fn attributed(&self) -> f64 {
        self.cost + self.first_cost + self.output_cost
    }
}

#[derive(Default)]
pub struct KindAgg {
    pub threads: u64,
    pub measured_cache_read: u64,
    pub prefix_token_calls: u64,
}

/// The prefix of the first segment, summed for one thread kind.
#[derive(Default)]
pub struct PrefixKind {
    pub threads: u64,
    pub first_cost: f64,
    pub carry_cost: f64,
}

pub struct Carry {
    pub kinds: BTreeMap<String, PrefixKind>,
    pub sources: BTreeMap<String, SrcAgg>,
    pub measured_cache_read: u64,
    pub measured_context_later: u64,
    pub modelled_token_calls: u64,
    pub other_token_calls: u64,
    pub thread_ratios: Vec<f64>,
    pub main: KindAgg,
    pub sub: KindAgg,
}

struct SegCall {
    read_price: f64,
    write_price: f64,
    out_price: f64,
    /// The input-side cost of this call: uncached input, cache writes and cache reads.
    input_cost: f64,
    ctx: u64,
    out: u64,
}

struct Seg {
    calls: Vec<SegCall>,
    intro: Vec<(usize, &'static str, String, u64)>,
}

const OTHER: &str = "other_input";

pub fn run(ds: &Dataset, prices: &PriceTable) -> Carry {
    let mut c = Carry {
        kinds: BTreeMap::new(),
        sources: BTreeMap::new(),
        measured_cache_read: 0,
        measured_context_later: 0,
        modelled_token_calls: 0,
        other_token_calls: 0,
        thread_ratios: Vec::new(),
        main: KindAgg::default(),
        sub: KindAgg::default(),
    };
    for th in &ds.threads {
        let mut seg = Seg { calls: Vec::new(), intro: Vec::new() };
        let mut seg_no = 0usize;
        let mut measured = 0u64;
        let mut modelled = 0u64;
        let mut prefix_tc = 0u64;
        let mut prefix_cost = (0.0f64, 0.0f64);
        let mut had_call = false;
        // Tokens of the results since the last call.
        let mut res_tokens = 0u64;
        for it in &th.items {
            match it {
                Item::Call(call) => {
                    had_call = true;
                    let ctx = call.top.context();
                    measured += call.top.cr;
                    let rp = prices.read_price(&call.model, call.top.context());
                    let (wp, op) = prices.write_out_price(&call.model, &call.top);
                    let ic = prices.cost(&call.model, call.top.context(), &Tok { output: 0, ..call.top }).map_or(0.0, |c| c.total());
                    if let Some(prev) = seg.calls.last() {
                        let k = seg.calls.len() - 1;
                        seg.intro.push((k, "assistant_output", "assistant_output".to_string(), prev.out));
                        let delta = ctx as i64 - prev.ctx as i64 - prev.out as i64;
                        let other = (delta - res_tokens as i64).max(0) as u64;
                        seg.intro.push((k, OTHER, OTHER.to_string(), other));
                    } else {
                        let name = if seg_no == 0 { "thread_prefix" } else { "segment_start" };
                        seg.intro.push((0, "prefix", name.to_string(), ctx));
                    }
                    seg.calls.push(SegCall { read_price: rp, write_price: wp, out_price: op, input_cost: ic, ctx, out: call.top.output });
                    res_tokens = 0;
                }
                Item::Result(r) => {
                    if !seg.calls.is_empty() {
                        seg.intro.push((seg.calls.len() - 1, "result", r.tool.clone(), r.tokens));
                        res_tokens += r.tokens;
                    }
                }
                Item::Compact => {
                    finalize(&mut seg, seg_no, &mut c, &mut modelled, &mut prefix_tc, &mut prefix_cost);
                    seg = Seg { calls: Vec::new(), intro: Vec::new() };
                    seg_no += 1;
                    res_tokens = 0;
                }
                _ => {}
            }
        }
        finalize(&mut seg, seg_no, &mut c, &mut modelled, &mut prefix_tc, &mut prefix_cost);
        if had_call {
            let k = c.kinds.entry(th.kind()).or_default();
            k.threads += 1;
            k.first_cost += prefix_cost.0;
            k.carry_cost += prefix_cost.1;
        }
        let kind = if th.is_main() { &mut c.main } else { &mut c.sub };
        kind.threads += 1;
        kind.measured_cache_read += measured;
        kind.prefix_token_calls += prefix_tc;
        c.measured_cache_read += measured;
        if had_call && measured > 0 {
            c.thread_ratios.push(modelled as f64 / measured as f64);
        }
    }
    c
}

fn finalize(seg: &mut Seg, seg_no: usize, c: &mut Carry, modelled: &mut u64, prefix_tc: &mut u64, prefix_cost: &mut (f64, f64)) {
    let n = seg.calls.len();
    if n == 0 {
        return;
    }
    let last = n - 1;
    let out = seg.calls[last].out;
    seg.intro.push((last, "assistant_output", "assistant_output".to_string(), out));
    // suffix[k] = sum of the read prices of the calls after call k.
    let mut suffix = vec![0.0f64; n];
    for k in (0..n.saturating_sub(1)).rev() {
        suffix[k] = suffix[k + 1] + seg.calls[k + 1].read_price;
    }
    for call in &seg.calls {
        c.sources.entry("assistant_output".to_string()).or_default().output_cost += call.out as f64 * call.out_price;
    }
    for (k, kind, name, tokens) in seg.intro.drain(..) {
        let is_prefix = kind == "prefix";
        // The prefix is read by calls 1 to n-1. Any other item is written by call k+1 and read by calls k+2 to n-1.
        let later = (if is_prefix { n - 1 } else { (n - 1 - k).saturating_sub(1) }) as u64;
        let read_sum = if is_prefix { suffix[0] } else if k + 1 < n { suffix[k + 1] } else { 0.0 };
        let first = if is_prefix {
            seg.calls[0].input_cost
        } else if k + 1 < n {
            tokens as f64 * seg.calls[k + 1].write_price
        } else {
            0.0
        };
        let tc = tokens * later;
        let e = c.sources.entry(name).or_default();
        e.introduced += tokens;
        e.token_calls += tc;
        e.cost += tokens as f64 * read_sum;
        e.first_cost += first;
        if kind == OTHER {
            c.other_token_calls += tc;
        } else {
            c.modelled_token_calls += tc;
            *modelled += tc;
        }
        if is_prefix && seg_no == 0 {
            *prefix_tc += tc;
            prefix_cost.0 += first;
            prefix_cost.1 += tokens as f64 * read_sum;
        }
    }
    for call in seg.calls.iter().skip(1) {
        c.measured_context_later += call.ctx;
    }
}

impl Carry {
    pub fn to_json(&self, total_estimated: f64) -> Value {
        let total_cost: f64 = self.sources.values().map(|s| s.cost).sum();
        let attributed: f64 = self.sources.values().map(SrcAgg::attributed).sum();
        let mut list: Vec<(&String, &SrcAgg)> = self.sources.iter().collect();
        list.sort_by(|a, b| b.1.token_calls.cmp(&a.1.token_calls).then(a.0.cmp(b.0)));
        let total_tc: u64 = self.sources.values().map(|s| s.token_calls).sum();
        let sources: Vec<Value> = list
            .iter()
            .map(|(n, s)| {
                let class = match n.as_str() {
                    "assistant_output" | "thread_prefix" | "segment_start" => "measured",
                    OTHER => "reconstructed",
                    _ => "estimated",
                };
                json!({
                    "source": n,
                    "class": class,
                    "introduced_tokens": s.introduced,
                    "carried_token_calls": s.token_calls,
                    "share_of_carried": round(ratio(s.token_calls as f64, total_tc as f64), 4),
                    "first_cost_usd": round(s.first_cost, 4),
                    "carry_cost_usd": round(s.cost, 4),
                    "output_cost_usd": round(s.output_cost, 4),
                    "attributed_cost_usd": round(s.attributed(), 4),
                    "share_of_estimated_cost": round(ratio(s.attributed(), total_estimated), 4),
                })
            })
            .collect();
        let mut ratios = self.thread_ratios.clone();
        ratios.sort_by(|a, b| a.total_cmp(b));
        let kind = |k: &KindAgg| {
            json!({
                "threads": k.threads,
                "measured_cache_read_tokens": k.measured_cache_read,
                "prefix_carried_token_calls": k.prefix_token_calls,
                "prefix_share_of_cache_reads": round(ratio(k.prefix_token_calls as f64, k.measured_cache_read as f64), 4),
            })
        };
        let m = self.modelled_token_calls as f64;
        let all = (self.modelled_token_calls + self.other_token_calls) as f64;
        json!({
            "sources": { "value": sources, "class": "estimated" },
            "attributed_cost": { "value": {
                    "sum_usd": round(attributed, 4),
                    "total_estimated_usd": round(total_estimated, 4),
                    "reconciliation": round(ratio(attributed, total_estimated), 4),
                    "remainder_usd": round(total_estimated - attributed, 4),
                }, "class": "estimated",
                "note": "first cost + carry cost + output cost of all sources, against the total estimated list cost." },
            "total_carry_cost_usd": { "value": round(total_cost, 4), "class": "estimated" },
            "measured_cache_read_tokens": { "value": self.measured_cache_read, "class": "measured" },
            "modelled_carried_tokens": { "value": self.modelled_token_calls, "class": "estimated" },
            "ratio_modelled_to_cache_reads": { "value": round(ratio(m, self.measured_cache_read as f64), 4), "class": "estimated",
                "note": "Sources without other_input. A ratio above 1 is normal: the context of a call also holds tokens that were written, not read." },
            "ratio_modelled_with_other_to_cache_reads": { "value": round(ratio(all, self.measured_cache_read as f64), 4), "class": "estimated" },
            "ratio_modelled_to_context_of_later_calls": { "value": round(ratio(m, self.measured_context_later as f64), 4), "class": "estimated",
                "note": "The share of the measured context of the calls after the first call of a segment that the sources explain." },
            "ratio_median_over_threads": { "value": percentile(&ratios, 0.5).map_or(Value::Null, |v| json!(round(v, 4))), "class": "estimated" },
            "ratio_p10_p90_over_threads": { "value": [percentile(&ratios, 0.1).map(|v| round(v, 4)), percentile(&ratios, 0.9).map(|v| round(v, 4))], "class": "estimated" },
            "threads_in_ratio": ratios.len(),
            "prefix_carry": { "main": kind(&self.main), "subagents": kind(&self.sub), "class": "reconstructed",
                "note": "The context size of the first call of a thread, carried by the later calls of its first segment." },
        })
    }
}
