//! Not written yet.
use crate::job::{Fail, Job};
use serde_json::Value;
pub fn run_map(_job: &Job) -> Result<Value, Fail> {
    Err(Fail::unsupported("Not written yet."))
}
pub fn run_who(_job: &Job) -> Result<Value, Fail> {
    Err(Fail::unsupported("Not written yet."))
}
pub fn run_file(_job: &Job) -> Result<Value, Fail> {
    Err(Fail::unsupported("Not written yet."))
}
