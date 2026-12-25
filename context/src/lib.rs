//! The context profiler (plan docs/plans/m19-context-engine.md, section 6). It reads Claude Code session
//! transcripts and reports where the tokens and the estimated cost go. It reads files only. It has no
//! network code, no unsafe code and no Windows-only code.

pub mod analysis;
pub mod calib;
pub mod carry;
pub mod detect;
pub mod each;
pub mod pictures;
pub mod prefix;
pub mod prices;
pub mod reader;
pub mod readonly;
pub mod roundtrip;
pub mod sim;
pub mod util;

pub use analysis::{Options, Report};

use std::path::PathBuf;

/// Read the transcripts under `paths` and build the report. `prices_json` replaces the built-in price table.
pub fn profile(paths: &[PathBuf], opts: &Options, prices_json: Option<&str>) -> Result<Report, String> {
    let prices = prices::PriceTable::parse(prices_json.unwrap_or(prices::BUILTIN))?;
    let files = reader::collect_files(paths)?;
    let mut ds = reader::read_files(&files);
    ds.groups = paths.iter().map(|p| p.file_name().map_or_else(|| p.display().to_string(), |n| n.to_string_lossy().into_owned())).collect();
    Ok(analysis::analyze(ds, &prices, opts))
}
