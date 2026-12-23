//! Not written yet.
use crate::job::{Fail, Job};
use serde_json::Value;
pub fn run(_job: &Job) -> Result<Value, Fail> {
    Err(Fail::unsupported("Not written yet."))
}
pub fn run_selftest(_job: &Job) -> Result<Value, Fail> {
    Err(Fail::unsupported("Not written yet."))
}
