//! Stop, power loss and write errors at many places of each op that writes, and `compare`.
#![cfg(feature = "write")]
mod common;
mod write_common;

use serde_json::{json, Value};
use write_common::*;

/// The request of an op. The `expect` of each disk is read again for each run.
fn request(f: &Fake, op: &str, image: &str) -> Value {
    let source_length = partitions(&f.data("source"), 512)[0].1;
    let targets = json!([f.request_disk("target")]);
    let image = json!({"image": {"path": image}});
    match op {
        "restore" => json!({"op": op, "source": image, "targets": targets}),
        "restore_part" => json!({"op": op, "source": image, "targets": targets, "parts": [{"from": 1, "start": 8 * MIB, "length": source_length}]}),
        "clone_part" => json!({"op": op, "source": f.request_disk("source"), "targets": targets, "parts": [{"from": 1, "start": 8 * MIB, "length": source_length}]}),
        "into" => json!({"op": "clone_part", "source": f.request_disk("source"), "targets": targets, "parts": [{"from": 1, "start": 20 * MIB, "length": 8 * MIB}]}),
        _ => {
            let saved = conqueror_disk::write::tables::save(&conqueror_disk::dev::MemDev(f.data("source"), 512)).unwrap();
            json!({"op": "table_write", "source": {"table": saved}, "targets": targets})
        }
    }
}

fn start(op: &str) -> Fake {
    let f = Fake::default();
    f.add("source", source_disk(), 512);
    let target = match op {
        "restore" | "table_write" => dirt(32 * MIB),
        _ => gpt_disk(32, 512, &[(1, 4, b"keep me"), (20, 8, b"and me")]),
    };
    f.add("target", target, 512);
    f
}

/// No byte differs outside of the partitions of the plan and 1 MiB at both ends.
fn only_the_plan(before: &[u8], after: &[u8], parts: &[(u64, u64)], at: &str) {
    let size = before.len() as u64;
    let mut ok = parts.to_vec();
    ok.extend([(0, MIB), (size - MIB, MIB)]);
    for (i, (a, b)) in before.iter().zip(after).enumerate() {
        assert!(a == b || ok.iter().any(|r| i as u64 >= r.0 && (i as u64) < r.0 + r.1), "{at}: byte {i} changed outside of the plan");
    }
}

#[test]
fn stop_power_loss_and_errors_in_each_op() {
    let image = std::env::temp_dir().join(format!("cq-write-ops-{}.img", std::process::id()));
    std::fs::write(&image, source_disk()).unwrap();
    let image_path = image.to_str().unwrap();
    for op in ["restore", "restore_part", "clone_part", "into", "table_write"] {
        let whole = start(op);
        let plan = whole.plan(request(&whole, op, image_path));
        assert_eq!(plan["can_apply"], true, "{op}: {plan}");
        let parts: Vec<(u64, u64)> = plan["parts"].as_array().unwrap().iter().map(|p| (p["start"].as_u64().unwrap(), p["length"].as_u64().unwrap())).collect();
        let before = whole.data("target");
        assert_eq!(whole.apply(request(&whole, op, image_path))["event"], "done", "{op}");
        let calls = whole.faults.lock().unwrap().calls;
        let want = whole.data("target");
        only_the_plan(&before, &want, &parts, op);
        let mut rng = common::Rng(17);
        let mut places: Vec<usize> = (0..24).map(|_| 1 + rng.below(calls as u64) as usize).collect();
        places.extend([1, 2, calls, calls.saturating_sub(1).max(1), calls.saturating_sub(3).max(1)]);
        for fault in ["stop", "die", "fail"] {
            for &place in &places {
                let at = format!("{op}, {fault} at {place} of {calls}");
                let mut f = start(op);
                let source = f.data("source");
                {
                    let mut faults = f.faults.lock().unwrap();
                    faults.seed = place as u64;
                    match fault {
                        "stop" => faults.stop_at = Some(place),
                        "die" => faults.die_at = Some(place),
                        _ => f.disk("target").lock().unwrap().fail_from = Some(place),
                    }
                }
                let end = f.apply(request(&f, op, image_path));
                assert_eq!(f.data("source"), source, "{at}");
                let target = f.data("target");
                only_the_plan(&before, &target, &parts, &at);
                if op == "restore" && end["event"] != "done" && has_table(&target, 512) {
                    assert!(target == want || place + 12 > calls, "{at}: a table before the end: {end}");
                }
                f.again();
                f.disk("target").lock().unwrap().fail_from = None;
                let mut again = request(&f, op, image_path);
                if op != "table_write" {
                    again["options"] = json!({"delta": true});
                }
                let done = f.apply(again);
                assert_eq!(done["event"], "done", "{at}, the second run: {done}");
                let got = f.data("target");
                let diff: Vec<usize> = (0..got.len()).filter(|&i| got[i] != want[i]).collect();
                assert!(diff.is_empty(), "{at}: not the same result: {} bytes, {:?}", diff.len(), &diff[..diff.len().min(40)]);
            }
        }
    }
    std::fs::remove_file(&image).unwrap();
}

#[test]
fn compare_counts_the_differences_and_writes_nothing() {
    let f = Fake::default();
    f.add("source", source_disk(), 512);
    f.add("target", dirt(32 * MIB), 512);
    assert_eq!(f.apply(clone_request(&f, &["target"], json!({})))["event"], "done");
    let mut request = clone_request(&f, &["target"], json!({}));
    request["op"] = json!("compare");
    let writes = f.disk("target").lock().unwrap().writes.len();
    let done = f.apply(request.clone());
    assert_eq!((done["event"].as_str(), done["different"].as_u64()), (Some("done"), Some(0)), "{done}");
    let at = partitions(&f.data("target"), 512)[2].0 + 12345;
    f.disk("target").lock().unwrap().data[at as usize] ^= 1;
    request["targets"] = json!([f.request_disk("target")]);
    let done = f.apply(request);
    let ranges = done["ranges"].as_array().unwrap();
    assert!(done["different"].as_u64().unwrap() > 0 && ranges.len() == 1, "{done}");
    let (from, length) = (ranges[0]["offset"].as_u64().unwrap(), ranges[0]["length"].as_u64().unwrap());
    assert!(from <= at && at < from + length, "{done}");
    assert_eq!(f.disk("target").lock().unwrap().writes.len(), writes);
}
