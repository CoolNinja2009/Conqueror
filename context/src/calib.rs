//! Token calibration from usage deltas (plan section 6.4). Between two calls of one thread, the context
//! grows by the output of the first call and by the new content. For intervals that hold tool results
//! only, the fit `delta = a * bytes + b * results` gives the tokens of a result. All values are estimates.

use crate::reader::{Dataset, Item};
use crate::util::{percentile, round};
use serde_json::{json, Value};
use std::collections::BTreeMap;

/// An interval between two calls with tool results only.
pub struct Interval {
    pub model: String,
    pub session: usize,
    pub bytes: f64,
    pub results: f64,
    pub delta: f64,
}

#[derive(Clone, Copy, Debug)]
pub struct Fit {
    pub a: f64,
    pub b: f64,
}

impl Fit {
    pub fn predict(&self, bytes: f64, results: f64) -> f64 {
        self.a * bytes + self.b * results
    }
}

/// The least squares fit of `delta = a * bytes + b * results`. Needs 3 intervals or more.
pub fn fit(iv: &[&Interval]) -> Option<Fit> {
    if iv.len() < 3 {
        return None;
    }
    let (mut sxx, mut sxy, mut syy, mut sdx, mut sdy) = (0.0, 0.0, 0.0, 0.0, 0.0);
    for i in iv {
        sxx += i.bytes * i.bytes;
        sxy += i.bytes * i.results;
        syy += i.results * i.results;
        sdx += i.bytes * i.delta;
        sdy += i.results * i.delta;
    }
    let det = sxx * syy - sxy * sxy;
    if det.abs() > 1e-9 * (sxx * syy).abs().max(1.0) {
        Some(Fit { a: (sdx * syy - sdy * sxy) / det, b: (sdy * sxx - sdx * sxy) / det })
    } else if sxx > 0.0 {
        Some(Fit { a: sdx / sxx, b: 0.0 })
    } else {
        None
    }
}

/// Find the intervals: two calls of one thread and one model, with no compaction between them, and only
/// tool results (without images) in between. Only the intervals with a growth above 0 are kept.
pub fn collect(ds: &Dataset) -> Vec<Interval> {
    let mut out = Vec::new();
    for th in &ds.threads {
        let session = ds.session_index(&th.session);
        let mut prev: Option<(&str, u64, u64)> = None;
        let (mut bytes, mut results, mut dirty) = (0u64, 0u64, false);
        for it in &th.items {
            match it {
                Item::Call(c) => {
                    let ctx = c.top.context();
                    if let Some((model, pctx, pout)) = prev {
                        if !dirty && results > 0 && model == c.model {
                            let delta = ctx as i64 - pctx as i64 - pout as i64;
                            if delta > 0 {
                                out.push(Interval { model: c.model.clone(), session, bytes: bytes as f64, results: results as f64, delta: delta as f64 });
                            }
                        }
                    }
                    prev = Some((&c.model, ctx, c.top.output));
                    bytes = 0;
                    results = 0;
                    dirty = false;
                }
                Item::Result(r) => {
                    bytes += r.bytes;
                    results += 1;
                    if r.images > 0 {
                        dirty = true;
                    }
                }
                Item::UserText | Item::Attachment => dirty = true,
                Item::Compact => prev = None,
            }
        }
    }
    out
}

pub struct ModelCal {
    pub train: Option<Fit>,
    pub all: Option<Fit>,
    pub n_all: usize,
    pub n_train: usize,
    pub n_test: usize,
    pub median_err: Option<f64>,
    pub p90_err: Option<f64>,
}

pub struct Calibration {
    pub models: BTreeMap<String, ModelCal>,
    pub global: ModelCal,
}

fn calibrate(iv: &[&Interval]) -> ModelCal {
    let train: Vec<&Interval> = iv.iter().copied().filter(|i| i.session % 2 == 0).collect();
    let test: Vec<&Interval> = iv.iter().copied().filter(|i| i.session % 2 == 1).collect();
    let tf = fit(&train);
    let mut errs: Vec<f64> = Vec::new();
    if let Some(f) = &tf {
        for i in &test {
            errs.push((f.predict(i.bytes, i.results) - i.delta).abs() / i.delta);
        }
    }
    errs.sort_by(|a, b| a.total_cmp(b));
    ModelCal {
        train: tf,
        all: fit(iv),
        n_all: iv.len(),
        n_train: train.len(),
        n_test: test.len(),
        median_err: percentile(&errs, 0.5),
        p90_err: percentile(&errs, 0.9),
    }
}

/// Fit for each model and for all models together.
pub fn run(ds: &Dataset) -> Calibration {
    let iv = collect(ds);
    let mut by_model: BTreeMap<String, Vec<&Interval>> = BTreeMap::new();
    for i in &iv {
        by_model.entry(i.model.clone()).or_default().push(i);
    }
    let models = by_model.iter().map(|(m, v)| (m.clone(), calibrate(v))).collect();
    let all: Vec<&Interval> = iv.iter().collect();
    Calibration { models, global: calibrate(&all) }
}

const MIN_FOR_ESTIMATE: usize = 20;

impl Calibration {
    fn fit_for(&self, model: Option<&str>) -> Option<Fit> {
        if let Some(m) = model.and_then(|m| self.models.get(m)) {
            if m.n_all >= MIN_FOR_ESTIMATE {
                if let Some(f) = m.all.filter(|f| f.a > 0.0) {
                    return Some(f);
                }
            }
        }
        self.global.all.filter(|f| f.a > 0.0)
    }

    /// The estimated tokens of one result, from the fit of its model (or of all models).
    pub fn tokens(&self, model: Option<&str>, bytes: u64) -> u64 {
        match self.fit_for(model) {
            Some(f) => f.predict(bytes as f64, 1.0).max(0.0).round() as u64,
            None => 0,
        }
    }

    pub fn available(&self) -> bool {
        self.global.all.is_some_and(|f| f.a > 0.0)
    }

    pub fn to_json(&self) -> Value {
        let one = |name: &str, m: &ModelCal| {
            let f = |x: Option<f64>| x.map_or(Value::Null, |v| json!(round(v, 4)));
            json!({
                "model": name,
                "a_tokens_per_byte": f(m.train.map(|t| t.a)),
                "b_tokens_per_result": f(m.train.map(|t| t.b)),
                "a_all": f(m.all.map(|t| t.a)),
                "b_all": f(m.all.map(|t| t.b)),
                "intervals_all": m.n_all,
                "intervals_fit": m.n_train,
                "intervals_test": m.n_test,
                "median_relative_error": f(m.median_err),
                "p90_relative_error": f(m.p90_err),
            })
        };
        let mut list: Vec<Value> = self.models.iter().map(|(k, v)| one(k, v)).collect();
        list.push(one("(all models)", &self.global));
        json!({ "value": list, "class": "estimated",
                "note": "Fit on sessions with an even index. Test on sessions with an odd index. a_all and b_all use all intervals and give the token estimates." })
    }
}

/// Set the estimated tokens of each result. A result uses the model of the call before it.
pub fn assign_tokens(ds: &mut Dataset, cal: &Calibration) {
    for th in &mut ds.threads {
        let first = th.items.iter().find_map(|i| if let Item::Call(c) = i { Some(c.model.clone()) } else { None });
        let mut model = first;
        for it in &mut th.items {
            match it {
                Item::Call(c) => model = Some(c.model.clone()),
                Item::Result(r) => {
                    let pictures: u64 = r.image_sizes.iter().map(|s| crate::pictures::tokens(model.as_deref(), *s)).sum();
                    r.tokens = cal.tokens(model.as_deref(), r.bytes) + pictures;
                }
                _ => {}
            }
        }
    }
}
