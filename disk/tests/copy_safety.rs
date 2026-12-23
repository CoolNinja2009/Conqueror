//! Faults in the middle of a copy: stops, read errors, a part file that is damaged, a source that changes, links.
mod copy_common;
use copy_common::*;
use conqueror_disk::copy::Hooks;
use serde_json::json;
use std::fs;
use std::io;
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::Arc;

/// One less, when one is left.
fn take_one(left: &AtomicUsize) -> bool {
    let some = left.load(Ordering::Relaxed) > 0;
    if some {
        left.fetch_sub(1, Ordering::Relaxed);
    }
    some
}
fn media_error() -> io::Error {
    io::Error::from_raw_os_error(if cfg!(windows) { 23 } else { 5 })
}
fn full_error() -> io::Error {
    io::Error::from_raw_os_error(if cfg!(windows) { 112 } else { 28 })
}
fn small() -> Hooks {
    Hooks { block: 8192, ..Default::default() }
}

fn files(env: &Env) -> Vec<(String, Vec<u8>)> {
    let all = vec![("a".to_string(), data(10, 200_000)), ("b/c".to_string(), data(11, 70_000)), ("d".to_string(), data(12, 5)), ("e".to_string(), data(13, 131_072))];
    for (name, bytes) in &all {
        env.write(&format!("s/{name}"), bytes);
    }
    all
}

/// A stop at 20 places, each one followed by a continue. The stop comes from the reader of the source, at a chosen byte.
#[test]
fn a_stop_at_any_byte_continues() {
    let total: u64 = 200_000 + 70_000 + 5 + 131_072;
    for i in 0..20u64 {
        let at = (i * 2_654_435_761) % total;
        for mode in ["copy", "move"] {
            if mode == "move" && i % 3 != 0 {
                continue;
            }
            let mut env = Env::new("stop");
            let all = files(&env);
            let job = env.planned(&["s"], &["t1", "t2"], json!({"mode": mode}));
            let stop: Arc<std::sync::Mutex<Option<Arc<AtomicBool>>>> = Arc::default();
            let (seen, told) = (Arc::new(AtomicU64::new(0)), stop.clone());
            let mut hooks = small();
            hooks.read = Some(Arc::new(move |_, _, len| {
                if seen.fetch_add(len as u64, Ordering::Relaxed) + len as u64 > at {
                    told.lock().unwrap().as_ref().unwrap().store(true, Ordering::Relaxed);
                }
                None
            }));
            env.again(hooks);
            let (first, sink) = env.job(json!({"job": job}));
            *stop.lock().unwrap() = Some(first.stop.clone());
            let a = env.run_job("copy_run", &first, &sink);
            if a.error.is_none() {
                // the stop came with the last block
                assert_eq!(a.done["failed"], 0);
            } else {
                assert_eq!(a.error.as_deref(), Some("stopped"), "{:?}", a.events);
                assert_eq!(env.call("copy_jobs", json!({})).rows()[0]["state"], "stopped");
                // no file has its final name with other bytes, and a move lost nothing
                for (name, bytes) in &all {
                    for t in ["t1", "t2"] {
                        let p = format!("{t}/s/{name}");
                        assert!(!env.exists(&p) || &env.read(&p) == bytes, "{p}");
                    }
                    if mode == "move" && !env.exists(&format!("s/{name}")) {
                        assert_eq!(&env.read(&format!("t1/s/{name}")), bytes);
                        assert_eq!(&env.read(&format!("t2/s/{name}")), bytes);
                    }
                }
                env.again(small());
                let done = env.run(&job);
                assert_eq!(done.done["failed"], 0, "at {at}: {:?}", done.events);
            }
            for (name, bytes) in &all {
                assert_eq!(&env.read(&format!("t1/s/{name}")), bytes, "at {at}");
                assert_eq!(&env.read(&format!("t2/s/{name}")), bytes, "at {at}");
                assert_eq!(env.exists(&format!("s/{name}")), mode == "copy", "at {at}");
            }
            assert!(env.parts().is_empty(), "at {at}: {:?}", env.parts());
        }
    }
}

/// A part with other bytes in the middle: the copy goes on at the first difference.
#[test]
fn a_part_is_not_believed() {
    let env = Env::new("part");
    let bytes = data(3, 100_000);
    env.write("s/a", &bytes);
    let job = env.planned(&["s/a"], &["t"], json!({}));
    let mut wrong = bytes[..60_000].to_vec();
    wrong[30_000] ^= 1;
    wrong.extend(data(4, 100_000));
    env.write(&format!("t/.cq-{job}-1.part"), &wrong);
    let done = env.run(&job);
    assert_eq!(done.done["checked"], 1, "{:?}", done.events);
    assert_eq!(env.read("t/a"), bytes);
    assert!(env.parts().is_empty());
}

/// A second name of another file at the place of a part: no write goes into that file.
#[test]
fn a_part_that_is_a_hard_link_is_replaced() {
    let env = Env::new("partlink");
    env.write("s/a", b"new bytes");
    env.write("precious", b"do not touch");
    let job = env.planned(&["s/a"], &["t"], json!({}));
    fs::create_dir_all(env.path("t")).unwrap();
    fs::hard_link(env.path("precious"), env.path(&format!("t/.cq-{job}-1.part"))).unwrap();
    env.run(&job);
    assert_eq!(env.read("precious"), b"do not touch");
    assert_eq!(env.read("t/a"), b"new bytes");
}

fn corrupt(times: usize) -> Hooks {
    let left = AtomicUsize::new(times);
    Hooks {
        written: Some(Arc::new(move |part| {
            if part.parent().unwrap().ends_with("bad") && take_one(&left) {
                let mut b = fs::read(part).unwrap();
                b[0] ^= 1;
                fs::write(part, b).unwrap();
            }
        })),
        ..Default::default()
    }
}

#[test]
fn a_damaged_copy_is_made_again_one_time() {
    let env = Env::with("retry", corrupt(1));
    env.write("s/a", b"bytes");
    let done = env.copy(&["s/a"], &["bad"], json!({}));
    assert_eq!(done.done["checked"], 1, "{:?}", done.events);
    assert_eq!(env.read("bad/a"), b"bytes");
}

#[test]
fn two_damaged_copies_leave_no_file_and_the_source() {
    for mode in ["copy", "move"] {
        let env = Env::with("different", corrupt(100));
        env.write("s/a", b"bytes");
        env.write("bad/a", b"old");
        let done = env.copy(&["s/a"], &["good", "bad"], json!({"mode": mode, "conflict": "replace"}));
        assert_eq!(done.codes(), ["different"], "{:?}", done.events);
        assert_eq!(env.read("bad/a"), b"old");
        assert_eq!(env.read("good/a"), b"bytes");
        assert_eq!(env.read("s/a"), b"bytes", "{mode}");
        assert!(env.parts().is_empty());
    }
}

#[test]
fn one_target_fails_and_the_other_goes_on() {
    for mode in ["copy", "move"] {
        let env = Env::with("fail", Hooks { block: 4096, write: Some(Arc::new(|p, at| (p.parent().unwrap().ends_with("bad") && at >= 40_000).then(full_error))), ..Default::default() });
        env.write("s/a", &data(5, 200_000));
        let job = env.planned(&["s/a"], &["bad", "good"], json!({"mode": mode}));
        let done = env.run(&job);
        assert_eq!(done.codes(), ["full"], "{:?}", done.events);
        assert!(done.rows().iter().any(|r| r["failed"] == 1));
        assert!(!env.exists("bad/a"));
        assert_eq!(env.read("good/a"), data(5, 200_000));
        assert!(env.exists("s/a"), "a move keeps the source");
        assert!(env.parts().is_empty());
        assert_eq!(env.items(&job, "failed").len(), 1);
    }
}

fn bad_sector(path_end: &'static str, from: u64) -> Hooks {
    Hooks { block: 1 << 17, read: Some(Arc::new(move |p, at, len| (p.ends_with(path_end) && at < from + 100 && from < at + len as u64).then(media_error))), ..Default::default() }
}

#[test]
fn a_read_error_with_skip_leaves_no_target() {
    let env = Env::with("skip", bad_sector("a", 100_000));
    env.write("s/a", &data(6, 300_000));
    env.write("s/b", b"fine");
    let done = env.copy(&["s"], &["t", "u"], json!({"mode": "move"}));
    assert_eq!(done.codes(), ["damaged", "damaged"], "{:?}", done.events);
    assert!(!env.exists("t/s/a") && env.exists("s/a") && !env.exists("s/b"));
    assert!(env.parts().is_empty());
}

#[test]
fn a_read_error_with_fill_gives_zeros_and_a_marked_name() {
    let env = Env::with("fill", bad_sector("a.bin", 100_000));
    let bytes = data(7, 300_000);
    env.write("s/a.bin", &bytes);
    env.write("t/a.bin", b"old");
    let job = env.planned(&["s/a.bin"], &["t", "u"], json!({"mode": "move", "damaged": "fill", "conflict": "replace"}));
    let done = env.run(&job);
    assert_eq!(done.codes(), ["damaged", "damaged"], "{:?}", done.events);
    let got = env.read("t/a (damaged).bin");
    let mut want = bytes.clone();
    // the sector with the error
    want[98_304..102_400].fill(0);
    assert_eq!(got, want);
    assert_eq!(env.read("t/a.bin"), b"old", "a damaged copy replaces nothing");
    assert!(env.exists("s/a.bin"));
    // a second run makes no second damaged copy
    env.run(&job);
    assert!(!env.exists("t/a (damaged) (2).bin"));
}

#[test]
fn a_source_that_grows_is_read_again_and_then_fails() {
    for times in [1usize, 100] {
        let env = Env::new("grow");
        env.write("s/a", &data(8, 100_000));
        let path = env.path("s/a");
        let left = AtomicUsize::new(times);
        let mut env = env;
        let job = env.planned(&["s/a"], &["t", "u"], json!({"mode": "move"}));
        env.again(Hooks {
            block: 4096,
            read: Some(Arc::new(move |p, at, _| {
                if at == 8192 && take_one(&left) {
                    let mut f = fs::OpenOptions::new().append(true).open(p).unwrap();
                    io::Write::write_all(&mut f, b"more").unwrap();
                }
                None
            })),
            ..Default::default()
        });
        let done = env.run(&job);
        if times == 1 {
            assert_eq!(done.done["checked"], 1, "{:?}", done.events);
            assert_eq!(env.read("t/a").len(), 100_004);
            assert!(!path.exists());
        } else {
            assert_eq!(done.codes(), ["changed", "changed"], "{:?}", done.events);
            assert!(!env.exists("t/a") && path.exists());
        }
        assert!(env.parts().is_empty());
    }
}

#[test]
fn a_move_keeps_a_source_that_changed_after_the_check() {
    let mut env = Env::new("after");
    env.write("s/a", b"first");
    let job = env.planned(&["s/a"], &["t1", "t2"], json!({"mode": "move"}));
    let source = env.path("s/a");
    env.again(Hooks {
        written: Some(Arc::new(move |p| {
            if p.parent().unwrap().ends_with("t2") {
                fs::write(&source, b"changed by a person").unwrap();
            }
        })),
        ..Default::default()
    });
    env.run(&job);
    assert_eq!(env.read("s/a"), b"changed by a person");
    assert_eq!(env.read("t1/a"), b"first");
}

/// The log says "checked", and then the copy goes bad before the source is removed.
#[test]
fn a_continued_move_reads_the_copy_again() {
    let mut env = Env::new("reread");
    env.write("s/a", b"good bytes");
    env.write("s/b", &data(9, 100_000));
    let job = env.planned(&["s"], &["t1", "t2"], json!({"mode": "move"}));
    let held = env.path("s/a");
    // a log as a process leaves it that ended between the line of the check and the removal
    let hash = {
        use sha2::Digest;
        sha2::Sha256::digest(b"good bytes").iter().map(|x| format!("{x:02x}")).collect::<String>()
    };
    env.write("t1/s/a", b"good bytes");
    env.write("t2/s/a", b"bad  bytes");
    for t in ["t1/s/a", "t2/s/a"] {
        let time = fs::metadata(&held).unwrap().modified().unwrap();
        fs::OpenOptions::new().write(true).open(env.path(t)).unwrap().set_times(fs::FileTimes::new().set_modified(time)).unwrap();
    }
    let mtime = fs::metadata(&held).unwrap().modified().unwrap().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos() as i64;
    let n = env.items(&job, "all").iter().find(|i| i["path"].as_str().unwrap().ends_with('a')).unwrap()["n"].as_u64().unwrap();
    let log: String = (0..2).map(|t| format!("{}\n", json!({"n": n, "t": t, "state": "checked", "hash": hash, "size": 10, "mtime": mtime}))).collect();
    env.write(&format!("jobs/{job}/log.jsonl"), log.as_bytes());
    env.again(Hooks::default());
    env.run(&job);
    assert_eq!(env.read("s/a"), b"good bytes", "one copy is bad, so the source stays");
    assert!(!env.exists("s/b"));
}

#[test]
fn a_forged_job_reaches_nothing_outside() {
    let env = Env::new("forged");
    env.write("s/a", b"1");
    env.write("outside/victim", b"keep");
    let job = env.planned(&["s"], &["t"], json!({"mode": "move"}));
    let plan = String::from_utf8(env.read(&format!("jobs/{job}/plan.jsonl"))).unwrap();
    for (from, to) in [("\"s/a\"", "\"../outside/new\"".to_string()), ("\"s/a\"", json!(env.text("outside/new")).to_string())] {
        env.write(&format!("jobs/{job}/plan.jsonl"), plan.replace(from, &to).as_bytes());
        let done = env.run(&job);
        assert!(done.codes().contains(&"name".to_string()), "{:?}", done.events);
        assert!(!env.exists("outside/new"));
    }
    // a source that is not one of the request
    let other = plan.replace(&json!(env.text("s/a")).to_string(), &json!(env.text("outside/victim")).to_string());
    env.write(&format!("jobs/{job}/plan.jsonl"), other.as_bytes());
    env.run(&job);
    assert_eq!(env.read("outside/victim"), b"keep");
}

#[cfg(windows)]
fn link_folder(at: &std::path::Path, to: &std::path::Path) {
    let ok = std::process::Command::new("cmd").args(["/c", "mklink", "/J"]).arg(at).arg(to).output().unwrap().status.success();
    assert!(ok, "mklink");
}
#[cfg(unix)]
fn link_folder(at: &std::path::Path, to: &std::path::Path) {
    std::os::unix::fs::symlink(to, at).unwrap();
}

#[test]
fn a_link_of_the_source_is_not_followed() {
    let env = Env::new("junction");
    env.write("s/a", b"1");
    env.write("elsewhere/b", b"2");
    link_folder(&env.path("s/loop"), &env.path("s"));
    link_folder(&env.path("s/away"), &env.path("elsewhere"));
    let done = env.copy(&["s"], &["t"], json!({"mode": "move"}));
    assert_eq!(done.done["failed"], 0, "{:?}", done.events);
    assert!(fs::symlink_metadata(env.path("t/s/away")).unwrap().is_symlink());
    assert!(fs::symlink_metadata(env.path("t/s/loop")).unwrap().is_symlink());
    assert_eq!(env.read("elsewhere/b"), b"2", "the move removed the link, not what it shows");
    assert!(!env.exists("s"));
}

#[test]
fn a_target_folder_that_became_a_link_gets_nothing() {
    let env = Env::new("swap");
    env.write("s/sub/a", b"1");
    env.write("outside/a", b"keep");
    fs::create_dir_all(env.path("t/s/sub")).unwrap();
    let job = env.planned(&["s"], &["t"], json!({"conflict": "replace", "mode": "move"}));
    fs::remove_dir(env.path("t/s/sub")).unwrap();
    link_folder(&env.path("t/s/sub"), &env.path("outside"));
    let done = env.run(&job);
    assert!(done.codes().contains(&"changed".to_string()), "{:?}", done.events);
    assert_eq!(env.read("outside/a"), b"keep");
    assert_eq!(env.read("s/sub/a"), b"1");
    // and a plan sees the link as something in the way
    let again = env.copy(&["s"], &["t"], json!({"conflict": "replace"}));
    assert_eq!(again.done["copied"], 0, "{:?}", again.events);
    assert_eq!(env.read("outside/a"), b"keep");
}

#[test]
fn a_source_folder_that_became_a_link_is_not_read() {
    let env = Env::new("srcswap");
    env.write("s/sub/a", b"mine");
    env.write("private/a", b"not for the copy");
    let job = env.planned(&["s"], &["t"], json!({"mode": "move"}));
    fs::remove_dir_all(env.path("s/sub")).unwrap();
    link_folder(&env.path("s/sub"), &env.path("private"));
    let done = env.run(&job);
    assert!(done.codes().contains(&"changed".to_string()), "{:?}", done.events);
    assert!(!env.exists("t/s/sub/a"));
    assert_eq!(env.read("private/a"), b"not for the copy");
}
