//! The comparison of projects (`--each`, plan section 8.1). Each path on the command line is one row. The
//! last row is the total. Paths with fewer calls than `--min-calls` go into one row "others".

use crate::carry;
use crate::detect;
use crate::prices::PriceTable;
use crate::reader::{Dataset, Item};
use crate::util::{ratio, round, Redactor};
use serde_json::{json, Value};

/// The decision rule of the plan: the retrieval part continues if Read results cause this share of the cost
/// in the total, or in two or more projects with `RULE_MIN_CALLS` calls or more.
pub const RULE_READ_SHARE: f64 = 0.15;
pub const RULE_MIN_CALLS: u64 = 500;

#[derive(Default)]
pub struct Row {
    pub name: String,
    pub calls: u64,
    pub sessions: u64,
    pub cost: f64,
    /// Shares of the estimated cost: model text, Bash, thread prefix, context after a compaction, Read, other input, other tools.
    pub shares: [f64; 7],
    pub read_token_share: f64,
    pub repeat_share: f64,
    pub cross_session_share: f64,
}

pub const SOURCE_NAMES: [&str; 7] = ["model text", "Bash", "thread prefix", "after compaction", "Read", "other input", "other tools"];

pub fn row(name: &str, ds: &Dataset, prices: &PriceTable) -> Row {
    let mut r = Row { name: name.to_string(), sessions: ds.sessions.len() as u64, ..Row::default() };
    let (mut read_tok, mut all_tok) = (0u64, 0u64);
    for th in &ds.threads {
        for it in &th.items {
            match it {
                Item::Call(c) => {
                    r.calls += 1;
                    r.cost += prices.cost(&c.model, c.top.context(), &c.billed).map_or(0.0, |x| x.total());
                }
                Item::Result(x) => {
                    all_tok += x.tokens;
                    if x.tool == "Read" {
                        read_tok += x.tokens;
                    }
                }
                _ => {}
            }
        }
    }
    let carry = carry::run(ds, prices);
    for (n, s) in &carry.sources {
        let i = match n.as_str() {
            "assistant_output" => 0,
            "Bash" => 1,
            "thread_prefix" => 2,
            "segment_start" => 3,
            "Read" => 4,
            "other_input" => 5,
            _ => 6,
        };
        r.shares[i] += ratio(s.attributed(), r.cost);
    }
    let det = detect::run(ds, 0, &Redactor { on: false });
    r.read_token_share = ratio(read_tok as f64, all_tok as f64);
    r.repeat_share = ratio(det.repeat.tokens as f64, det.read_tokens as f64);
    r.cross_session_share = ratio(det.cross_session_bytes as f64, det.read_bytes as f64);
    r
}

pub struct Each {
    pub rows: Vec<Row>,
    pub total: Row,
    pub small_paths: u64,
    pub projects_over_rule: u64,
    pub rule_total: bool,
    pub rule_projects: bool,
}

pub fn run(ds: &Dataset, prices: &PriceTable, min_calls: u64, red: &Redactor) -> Each {
    let n = ds.groups.len();
    let all: Vec<Row> = (0..n).map(|g| row(&ds.groups[g], &ds.subset(|x| x == g), prices)).collect();
    let rule_projects_n = all.iter().filter(|r| r.calls >= RULE_MIN_CALLS && r.shares[4] >= RULE_READ_SHARE).count() as u64;
    let small: Vec<usize> = (0..n).filter(|g| all[*g].calls < min_calls).collect();
    let mut rows: Vec<Row> = Vec::new();
    for (g, mut r) in all.into_iter().enumerate() {
        if !small.contains(&g) {
            if red.on {
                r.name = format!("project-{g}");
            }
            rows.push(r);
        }
    }
    rows.sort_by(|a, b| b.cost.total_cmp(&a.cost).then(a.name.cmp(&b.name)));
    if !small.is_empty() {
        rows.push(row(&format!("others ({} paths)", small.len()), &ds.subset(|x| small.contains(&x)), prices));
    }
    let total = row("total", ds, prices);
    Each {
        rule_total: total.shares[4] >= RULE_READ_SHARE,
        rule_projects: rule_projects_n >= 2,
        projects_over_rule: rule_projects_n,
        small_paths: small.len() as u64,
        rows,
        total,
    }
}

fn row_json(r: &Row) -> Value {
    let mut shares = serde_json::Map::new();
    for (i, n) in SOURCE_NAMES.iter().enumerate() {
        shares.insert((*n).to_string(), json!(round(r.shares[i], 4)));
    }
    json!({
        "name": r.name, "calls": r.calls, "sessions": r.sessions, "estimated_cost_usd": round(r.cost, 2),
        "share_of_cost_by_source": shares,
        "read_share_of_tool_result_tokens": round(r.read_token_share, 4),
        "repeat_read_share_of_read_tokens": round(r.repeat_share, 4),
        "cross_session_share_of_read_bytes": round(r.cross_session_share, 4),
    })
}

impl Each {
    pub fn to_json(&self) -> Value {
        json!({
            "rows": { "value": self.rows.iter().map(row_json).collect::<Vec<_>>(), "class": "estimated" },
            "total": row_json(&self.total),
            "decision_rule": {
                "text": "The retrieval part continues if Read results cause 15% or more of the estimated cost in the total, or in two or more projects with 500 calls or more.",
                "read_share_of_cost_total": round(self.total.shares[4], 4),
                "projects_with_500_calls_and_read_share_15_percent": self.projects_over_rule,
                "met_by_total": self.rule_total, "met_by_projects": self.rule_projects,
                "retrieval_continues": self.rule_total || self.rule_projects,
            },
            "note": "Shares are the attributed cost of a source divided by the estimated cost of the row. They do not add up to 100%: part of the cost is not attributed.",
        })
    }

    pub fn text(&self) -> Vec<String> {
        let mut v = vec![format!("Projects [estimated]: {} rows. Cost shares: {}.", self.rows.len(), SOURCE_NAMES.join(" / "))];
        let short = |s: &str| {
            let s = s.strip_prefix("C--Users-cooln-").unwrap_or(s);
            let n = s.chars().count();
            if n > 34 { format!("..{}", s.chars().skip(n - 32).collect::<String>()) } else { s.to_string() }
        };
        for r in self.rows.iter().chain(std::iter::once(&self.total)) {
            v.push(format!(
                "  {:<34} {:>6} calls {:>4} sess ${:>8.2} | {} | Read/tools {:.0}% repeat {:.0}% x-session {:.0}%",
                short(&r.name), r.calls, r.sessions, r.cost,
                r.shares.iter().map(|s| format!("{:.0}", 100.0 * s)).collect::<Vec<_>>().join("/"),
                100.0 * r.read_token_share, 100.0 * r.repeat_share, 100.0 * r.cross_session_share
            ));
        }
        v.push(format!(
            "  Rule: Read share of cost in total {:.1}% (limit 15%); projects with 500 calls and 15% or more: {}. Retrieval part {}.",
            100.0 * self.total.shares[4], self.projects_over_rule, if self.rule_total || self.rule_projects { "continues" } else { "is closed" }
        ));
        v
    }
}
