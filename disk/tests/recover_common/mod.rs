//! Helpers of the recovery tests: a source file, a target folder and the requests.
#![allow(dead_code)]
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use serde_json::{json, Value};

use crate::common::{serve, TempImage};

pub struct Folder(pub PathBuf);
impl Folder {
    pub fn new(name: &str) -> Folder {
        let p = std::env::temp_dir().join(format!("cq-recover-{}-{name}", std::process::id()));
        let _ = std::fs::remove_dir_all(&p);
        std::fs::create_dir(&p).unwrap();
        Folder(p)
    }
    /// All files below the folder: relative path with "/" -> content.
    pub fn files(&self) -> BTreeMap<String, Vec<u8>> {
        fn walk(root: &Path, at: &Path, out: &mut BTreeMap<String, Vec<u8>>) {
            for e in std::fs::read_dir(at).unwrap().map(Result::unwrap) {
                if e.file_type().unwrap().is_dir() {
                    walk(root, &e.path(), out);
                } else {
                    out.insert(e.path().strip_prefix(root).unwrap().to_string_lossy().replace('\\', "/"), std::fs::read(e.path()).unwrap());
                }
            }
        }
        let mut out = BTreeMap::new();
        walk(&self.0, &self.0, &mut out);
        out
    }
}
impl Drop for Folder {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

pub fn ask(image: &TempImage, op: &str, args: Value) -> Vec<Value> {
    let disk: Value = serde_json::from_str(&image.disk()).unwrap();
    serve(&json!({"v": 1, "id": 1, "req": "read", "op": op, "disk": disk, "args": args}).to_string())
}

/// The files of a `find_files`, and its `done`.
pub fn find(image: &TempImage, args: Value) -> (Vec<Value>, Value) {
    let events = ask(image, "find_files", args);
    let done = events.last().unwrap().clone();
    assert_eq!(done["event"], "done", "{done}");
    let mut files = Vec::new();
    for r in events.iter().filter(|e| e["event"] == "row") {
        let list = r["files"].as_array().unwrap();
        assert!(!list.is_empty() && list.len() <= 200);
        files.extend(list.iter().cloned());
    }
    assert_eq!(done["count"], files.len());
    (files, done)
}

pub fn path_of(f: &Value) -> String {
    format!("{}/{}", f["path"].as_str().unwrap(), f["name"].as_str().unwrap())
}

pub fn named<'a>(files: &'a [Value], path: &str) -> &'a Value {
    files.iter().find(|f| path_of(f) == path).unwrap_or_else(|| panic!("no {path} in {:?}", files.iter().map(path_of).collect::<Vec<_>>()))
}

pub fn ids(files: &[Value]) -> Vec<String> {
    files.iter().map(|f| f["id"].as_str().unwrap().to_string()).collect()
}

/// `recover_files`. Gives the rows and the last event.
pub fn save(image: &TempImage, to: &Folder, mut args: Value) -> (Vec<Value>, Value) {
    args["to"] = json!(to.0.to_str().unwrap());
    let events = ask(image, "recover_files", args);
    let rows = events.iter().filter(|e| e["event"] == "row").cloned().collect();
    (rows, events.last().unwrap().clone())
}

pub fn unbase64(t: &str) -> Vec<u8> {
    let v = |c: u8| match c {
        b'A'..=b'Z' => c - b'A',
        b'a'..=b'z' => c - b'a' + 26,
        b'0'..=b'9' => c - b'0' + 52,
        b'+' => 62,
        _ => 63,
    };
    let b: Vec<u8> = t.bytes().filter(|c| *c != b'=').map(v).collect();
    b.chunks(4)
        .flat_map(|c| {
            let n = c.iter().fold(0u32, |n, x| n << 6 | u32::from(*x)) << (6 * (4 - c.len()));
            n.to_be_bytes()[1..c.len()].to_vec()
        })
        .collect()
}
