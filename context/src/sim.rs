//! The compaction simulation (plan section 8.1). For each thread, the measured growth of the context is
//! replayed with a compaction limit. When the context goes above the limit, the simulation adds one
//! compaction: one call that reads the full context, an output of the median size of the real summaries,
//! a new context, and a recovery cost. The simulation cannot show the loss of quality.

use crate::prices::PriceTable;
use crate::reader::{Dataset, Item, Tok};
use crate::util::{percentile, round};
use serde_json::{json, Value};

/// The compaction limits in tokens. `None` means no limit.
pub const LIMITS: &[Option<u64>] = &[Some(100_000), Some(150_000), Some(200_000), Some(300_000), None];

/// A limit below the size of the context after a compaction triggers when the context has grown by this much above it.
const MIN_GROWTH: u64 = 10_000;

/// The calls after a real compaction that the recovery cost counts.
const RECOVERY_CALLS: usize = 10;

#[derive(Default, Clone)]
pub struct SimRow {
    pub limit: Option<u64>,
    pub compactions: u64,
    pub reads: f64,
    pub writes: f64,
    pub output: f64,
    pub compaction: f64,
    pub recovery: f64,
}

impl SimRow {
    pub fn total(&self) -> f64 {
        self.reads + self.writes + self.output + self.compaction + self.recovery
    }
}

pub struct Sim {
    pub rows: Vec<SimRow>,
    pub real_cost: f64,
    pub real_compactions: u64,
    /// Median size of the real summaries: the median `postTokens` of the real compactions.
    pub summary_tokens: Option<u64>,
    /// Read tokens in the ten calls after a real compaction, minus the mean of ten calls.
    pub recovery_tokens: Option<f64>,
    /// Mean Read tokens in the calls after a real compaction, and the mean of the same number of calls.
    pub recovery_parts: Option<(f64, f64)>,
}

struct SimCall {
    ctx: u64,
    out: u64,
    read_price: f64,
    write_price: f64,
    out_price: f64,
    segment_start: bool,
    input_cost: f64,
}

fn calls_of(ds: &Dataset, prices: &PriceTable) -> Vec<Vec<SimCall>> {
    let mut all = Vec::new();
    for th in &ds.threads {
        let mut v = Vec::new();
        let mut after_compact = false;
        for it in &th.items {
            match it {
                Item::Compact => after_compact = true,
                Item::Call(c) => {
                    let (wp, op) = prices.write_out_price(&c.model, &c.top);
                    let ic = prices.cost(&c.model, c.top.context(), &Tok { output: 0, ..c.top }).map_or(0.0, |x| x.total());
                    v.push(SimCall { ctx: c.top.context(), out: c.top.output, read_price: prices.read_price(&c.model, c.top.context()), write_price: wp, out_price: op, segment_start: after_compact, input_cost: ic });
                    after_compact = false;
                }
                _ => {}
            }
        }
        if !v.is_empty() {
            all.push(v);
        }
    }
    all
}

/// The measured recovery: Read tokens in the calls after each real compaction, less the mean of the same number of calls.
fn recovery_tokens(ds: &Dataset) -> Option<(f64, f64)> {
    let (mut read_tokens, mut calls) = (0u64, 0u64);
    let mut per_compaction: Vec<u64> = Vec::new();
    for th in &ds.threads {
        for (i, it) in th.items.iter().enumerate() {
            match it {
                Item::Call(_) => calls += 1,
                Item::Result(r) if r.tool == "Read" => read_tokens += r.tokens,
                Item::Compact => {
                    let (mut n, mut sum) = (0usize, 0u64);
                    for later in &th.items[i + 1..] {
                        match later {
                            Item::Call(_) => {
                                n += 1;
                                if n > RECOVERY_CALLS {
                                    break;
                                }
                            }
                            Item::Result(r) if r.tool == "Read" => sum += r.tokens,
                            _ => {}
                        }
                    }
                    if n > 0 {
                        per_compaction.push(sum);
                    }
                }
                _ => {}
            }
        }
    }
    if per_compaction.is_empty() || calls == 0 {
        return None;
    }
    let mean_after = per_compaction.iter().sum::<u64>() as f64 / per_compaction.len() as f64;
    let mean_ten = read_tokens as f64 / calls as f64 * RECOVERY_CALLS as f64;
    Some((mean_after, mean_ten))
}

fn replay(threads: &[Vec<SimCall>], limit: Option<u64>, summary: Option<u64>, recovery: f64) -> SimRow {
    let mut row = SimRow { limit, ..SimRow::default() };
    for calls in threads {
        let first = &calls[0];
        let new_ctx = first.ctx + summary.unwrap_or(0);
        let mut c = first.ctx;
        let mut prev_out = 0u64;
        row.writes += first.input_cost;
        row.output += first.out as f64 * first.out_price;
        prev_out += first.out;
        for (i, call) in calls.iter().enumerate().skip(1) {
            let g = if call.segment_start { 0 } else { call.ctx.saturating_sub(calls[i - 1].ctx).saturating_sub(calls[i - 1].out) };
            row.reads += c as f64 * call.read_price;
            row.writes += (prev_out + g) as f64 * call.write_price;
            row.output += call.out as f64 * call.out_price;
            c += prev_out + g;
            prev_out = call.out;
            if let (Some(l), Some(s)) = (limit, summary) {
                if c > l.max(new_ctx + MIN_GROWTH) {
                    row.compactions += 1;
                    row.compaction += c as f64 * call.read_price + s as f64 * call.out_price + new_ctx as f64 * call.write_price;
                    row.recovery += recovery * call.write_price;
                    c = new_ctx;
                    prev_out = 0;
                }
            }
        }
    }
    row
}

pub fn run(ds: &Dataset, prices: &PriceTable) -> Sim {
    let threads = calls_of(ds, prices);
    let mut posts: Vec<f64> = ds.facts.compactions.iter().map(|c| c.2 as f64).collect();
    posts.sort_by(|a, b| a.total_cmp(b));
    let summary = percentile(&posts, 0.5).map(|v| v as u64);
    let parts = recovery_tokens(ds);
    let recovery = parts.map(|(a, b)| (a - b).max(0.0));
    let real_cost: f64 = ds
        .threads
        .iter()
        .flat_map(|t| t.items.iter())
        .filter_map(|i| if let Item::Call(c) = i { prices.cost(&c.model, c.top.context(), &c.billed) } else { None })
        .map(|c| c.total())
        .sum();
    let rows = LIMITS
        .iter()
        .filter(|l| l.is_none() || (summary.is_some() && recovery.is_some()))
        .map(|l| replay(&threads, *l, summary, recovery.unwrap_or(0.0)))
        .collect();
    Sim { rows, real_cost, real_compactions: ds.facts.compactions.len() as u64, summary_tokens: summary, recovery_tokens: recovery, recovery_parts: parts }
}

impl Sim {
    pub fn to_json(&self) -> Value {
        let rows: Vec<Value> = self
            .rows
            .iter()
            .map(|r| {
                json!({
                    "limit_tokens": r.limit, "compactions": r.compactions,
                    "reads_usd": round(r.reads, 2), "writes_usd": round(r.writes, 2), "output_usd": round(r.output, 2),
                    "compaction_usd": round(r.compaction, 2), "recovery_usd": round(r.recovery, 2), "total_usd": round(r.total(), 2),
                })
            })
            .collect();
        json!({
            "rows": { "value": rows, "class": "estimated" },
            "real_cost_usd": { "value": round(self.real_cost, 2), "class": "estimated" },
            "real_compactions": { "value": self.real_compactions, "class": "measured" },
            "summary_tokens": { "value": self.summary_tokens, "class": "measured" },
            "recovery_read_tokens_per_compaction": { "value": self.recovery_tokens.map(|v| v.round()), "class": "estimated" },
            "recovery_mean_read_tokens_after_compaction": { "value": self.recovery_parts.map(|p| p.0.round()), "class": "measured" },
            "recovery_mean_read_tokens_of_ten_calls": { "value": self.recovery_parts.map(|p| p.1.round()), "class": "measured" },
            "available": self.summary_tokens.is_some() && self.recovery_tokens.is_some(),
            "note": "The simulation replays the measured growth of each thread. It cannot show the loss of quality. A limit below the context size after a compaction triggers after 10,000 tokens of growth.",
        })
    }

    pub fn text(&self) -> Vec<String> {
        let mut v = vec![format!(
            "Compaction simulation [estimated] (real cost ${:.2}, {} real compactions, summary {} tokens, recovery {} Read tokens (after a compaction {}, mean of ten calls {}); no loss of quality is modelled):",
            self.real_cost, self.real_compactions,
            self.summary_tokens.map_or("n/a".to_string(), |s| s.to_string()),
            self.recovery_tokens.map_or("n/a".to_string(), |s| format!("{s:.0}")),
            self.recovery_parts.map_or("n/a".to_string(), |p| format!("{:.0}", p.0)),
            self.recovery_parts.map_or("n/a".to_string(), |p| format!("{:.0}", p.1))
        )];
        for r in &self.rows {
            v.push(format!(
                "  limit {:>9}: {:>4} compactions, reads ${:.0}, writes ${:.0}, output ${:.0}, compaction ${:.0}, recovery ${:.0}, total ${:.0}.",
                r.limit.map_or("none".to_string(), |l| l.to_string()), r.compactions, r.reads, r.writes, r.output, r.compaction, r.recovery, r.total()
            ));
        }
        v
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn call(ctx: u64, out: u64, input_cost: f64) -> SimCall {
        SimCall { ctx, out, read_price: 0.2e-6, write_price: 5e-6, out_price: 20e-6, segment_start: false, input_cost }
    }

    fn near(a: f64, b: f64) {
        assert!((a - b).abs() < 1e-9, "{a} != {b}");
    }

    #[test]
    fn replay_with_a_limit_matches_the_numbers_by_hand() {
        // Contexts 50,000, 60,000 and 70,000 with 1,000 output tokens in each call. Growth 9,000 for each call.
        let calls = vec![vec![call(50_000, 1000, 0.25), call(60_000, 1000, 0.0), call(70_000, 1000, 0.0)]];
        // No limit: reads 50,000 and 60,000 tokens at 0.2; writes 0.25 + 2 x 10,000 tokens at 5; output 3,000 tokens at 20.
        let r = replay(&calls, None, Some(5000), 100.0);
        assert_eq!(r.compactions, 0);
        near(r.reads, 110_000.0 * 0.2e-6);
        near(r.writes, 0.25 + 20_000.0 * 5e-6);
        near(r.output, 3000.0 * 20e-6);
        // Limit 65,000: the context is 70,000 after the third call. The new context is 50,000 + 5,000 = 55,000.
        let r = replay(&calls, Some(65_000), Some(5000), 100.0);
        assert_eq!(r.compactions, 1);
        near(r.compaction, 70_000.0 * 0.2e-6 + 5000.0 * 20e-6 + 55_000.0 * 5e-6);
        near(r.recovery, 100.0 * 5e-6);
        near(r.reads, 110_000.0 * 0.2e-6);
        near(r.total(), r.reads + r.writes + r.output + r.compaction + r.recovery);
        // A limit above the context gives no compaction.
        assert_eq!(replay(&calls, Some(80_000), Some(5000), 100.0).compactions, 0);
    }

    #[test]
    fn a_real_compaction_starts_a_new_segment_without_growth() {
        let mut second = call(10_000, 1000, 0.0);
        second.segment_start = true;
        let calls = vec![vec![call(50_000, 1000, 0.0), second]];
        // The growth of a segment start is 0, so the second call writes only the output of the first call.
        let r = replay(&calls, None, None, 0.0);
        near(r.writes, 1000.0 * 5e-6);
        near(r.reads, 50_000.0 * 0.2e-6);
    }
}
