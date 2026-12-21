//! The price table: a data file with a date and a source address, and the list-price cost of token counts.

use crate::reader::Tok;
use serde_json::Value;
use std::collections::BTreeMap;

/// The built-in table. `--prices <file>` replaces it.
pub const BUILTIN: &str = include_str!("../prices.json");

/// The list price of one model, in dollars for each million tokens.
#[derive(Clone, Debug)]
pub struct Price {
    pub input: f64,
    pub output: f64,
    pub write5: f64,
    pub write1: f64,
    pub read: f64,
}

/// The cost of token counts, split by price class, in dollars.
#[derive(Clone, Copy, Default, Debug)]
pub struct Cost {
    pub input: f64,
    pub write5: f64,
    pub write1: f64,
    pub read: f64,
    pub output: f64,
}

impl Cost {
    pub fn total(&self) -> f64 {
        self.input + self.write5 + self.write1 + self.read + self.output
    }
    pub fn add(&mut self, o: &Cost) {
        self.input += o.input;
        self.write5 += o.write5;
        self.write1 += o.write1;
        self.read += o.read;
        self.output += o.output;
    }
}

pub struct PriceTable {
    pub as_of: String,
    pub source: String,
    pub note: String,
    pub models: BTreeMap<String, Price>,
}

impl PriceTable {
    pub fn parse(text: &str) -> Result<PriceTable, String> {
        let v: Value = serde_json::from_str(text).map_err(|e| format!("price table: {e}"))?;
        let models_v = v.get("models").and_then(Value::as_object).ok_or("price table: no models")?;
        let mut models = BTreeMap::new();
        for (name, m) in models_v {
            let f = |k: &str| m.get(k).and_then(Value::as_f64);
            let input = f("input_per_million").ok_or_else(|| format!("price table: {name} has no input price"))?;
            let output = f("output_per_million").ok_or_else(|| format!("price table: {name} has no output price"))?;
            models.insert(
                name.clone(),
                Price {
                    input,
                    output,
                    write5: input * f("cache_write_5m_multiplier").unwrap_or(1.25),
                    write1: input * f("cache_write_1h_multiplier").unwrap_or(2.0),
                    read: input * f("cache_read_multiplier").unwrap_or(0.1),
                },
            );
        }
        let s = |k: &str| v.get(k).and_then(Value::as_str).unwrap_or("").to_string();
        Ok(PriceTable { as_of: s("as_of"), source: s("source"), note: s("note"), models })
    }

    /// The price of a model. A model name with a suffix (a date) matches the longest name in the table.
    pub fn get(&self, model: &str) -> Option<&Price> {
        if let Some(p) = self.models.get(model) {
            return Some(p);
        }
        self.models.iter().filter(|(k, _)| model.starts_with(k.as_str())).max_by_key(|(k, _)| k.len()).map(|(_, p)| p)
    }

    /// The cost of billed tokens. `None` when the model is not in the table.
    pub fn cost(&self, model: &str, t: &Tok) -> Option<Cost> {
        let p = self.get(model)?;
        let m = 1e-6;
        Some(Cost {
            input: t.input as f64 * p.input * m,
            write5: t.cw5 as f64 * p.write5 * m,
            write1: t.cw1 as f64 * p.write1 * m,
            read: t.cr as f64 * p.read * m,
            output: t.output as f64 * p.output * m,
        })
    }

    /// The effective write price of a call, and the output price, in dollars for one token. The write price
    /// is the mean of the 5-minute and 1-hour prices by their tokens. Without a cache write it is the input price.
    pub fn write_out_price(&self, model: &str, t: &Tok) -> (f64, f64) {
        let Some(p) = self.get(model) else { return (0.0, 0.0) };
        let w = t.cw5 + t.cw1;
        let write = if w == 0 { p.input } else { (t.cw5 as f64 * p.write5 + t.cw1 as f64 * p.write1) / w as f64 };
        (write * 1e-6, p.output * 1e-6)
    }

    /// The cache read price of one token, in dollars. Zero for an unknown model.
    pub fn read_price(&self, model: &str) -> f64 {
        self.get(model).map_or(0.0, |p| p.read * 1e-6)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn builtin_parses_and_prices() {
        let t = PriceTable::parse(BUILTIN).unwrap();
        assert_eq!(t.as_of, "2026-11-03");
        let tok = Tok { input: 1_000_000, output: 1_000_000, cw5: 1_000_000, cw1: 1_000_000, cr: 1_000_000 };
        let c = t.cost("claude-opus-5-5", &tok).unwrap();
        assert!((c.input - 4.0).abs() < 1e-9 && (c.output - 20.0).abs() < 1e-9);
        assert!((c.write5 - 5.0).abs() < 1e-9 && (c.write1 - 8.0).abs() < 1e-9 && (c.read - 0.2).abs() < 1e-9);
        assert!(t.cost("claude-opus-5-5-20261201", &tok).is_some());
        assert!(t.cost("other-model", &tok).is_none());
    }

    #[test]
    fn bad_table_is_an_error() {
        assert!(PriceTable::parse("{}").is_err());
        assert!(PriceTable::parse("nope").is_err());
    }
}
