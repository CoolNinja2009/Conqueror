//! Faults that a review found. Each test asks for the correct result.
mod copy_common;
#[cfg(windows)]
use conqueror_disk::copy::Hooks;
use conqueror_disk::sys::copy as sys;
use copy_common::*;
use serde_json::{json, Value};
use std::fs;
use std::path::PathBuf;

fn job_of(plan: &Answer) -> String {
    plan.done["job"].as_str().unwrap_or_else(|| panic!("no job: {:?} {:?}", plan.error, plan.events)).to_string()
}
fn files_below(env: &Env, rel: &str) -> Vec<(String, String)> {
    let mut all = Vec::new();
    walk(&env.path(rel), &mut all);
    all.retain(|p| p.is_file());
    let mut out: Vec<(String, String)> = all.iter().map(|p| (p.file_name().unwrap().to_string_lossy().into_owned(), fs::read_to_string(p).unwrap())).collect();
    out.sort();
    out
}
#[cfg(windows)]
fn no_hooks_without_streams() -> Hooks {
    Hooks { volume: Some(std::sync::Arc::new(|_, v| v.streams = false)), ..Default::default() }
}
fn set_state(env: &Env, job: &str, state: &str) {
    let p = env.dir.join("jobs").join(job).join("job.json");
    let mut v: Value = serde_json::from_slice(&fs::read(&p).unwrap()).unwrap();
    v["state"] = json!(state);
    fs::write(p, v.to_string()).unwrap();
}
fn file_number(env: &Env, job: &str) -> u64 {
    env.items(job, "all").iter().find(|i| i["kind"] == "file").unwrap()["n"].as_u64().unwrap()
}

/// A folder that nobody can read is a failure, and a mirror then removes nothing.
#[cfg(windows)]
#[test]
fn an_unreadable_folder_is_a_failure() {
    for mode in ["copy", "mirror"] {
        let env = Env::new("unreadable");
        env.write("s/a", b"a");
        env.write("s/private/tax.pdf", b"tax");
        env.write("t/s/old.txt", b"old");
        let me = std::env::var("USERNAME").unwrap();
        let p = env.text("s/private");
        std::process::Command::new("icacls").args([&p, "/deny", &format!("{me}:(RD)")]).output().unwrap();
        let plan = env.plan(&["s"], &["t"], json!({"mode": mode}));
        let job = job_of(&plan);
        let done = env.run(&job);
        let listed = env.call("copy_jobs", json!({})).rows()[0]["failed"].clone();
        std::process::Command::new("icacls").args([&p, "/remove:d", &me]).output().unwrap();
        assert_eq!(done.done["failed"], 1, "{mode} {:?}", done.events);
        assert_eq!(listed, 1);
        assert_eq!(plan.done["deletes"], 0);
        assert_eq!(done.done["deletes"], 0);
        assert!(env.items(&job, "remove").is_empty());
    }
}

/// A mirror and "Only changes" replace a changed file when the request has no `conflict`, as Conqueror sends them.
#[test]
fn a_mirror_updates_a_changed_file() {
    for mode in ["mirror", "changes"] {
        let env = Env::new("update");
        env.write("s/doc.txt", b"version 2, longer");
        env.write("t/s/doc.txt", b"version 1");
        set_time(&env.path("t/s/doc.txt"), 1_500_000_000);
        let done = env.copy(&["s"], &["t"], json!({"mode": mode}));
        assert_eq!(done.done["copied"], 1, "{:?}", done.events);
        assert_eq!(env.read("t/s/doc.txt"), b"version 2, longer");
    }
}

/// Two cameras give different pictures one name. The second card keeps both.
#[test]
fn a_second_card_keeps_both() {
    let env = Env::new("card2");
    env.write("card1/DCIM/100/IMG_0001.JPG", b"first camera");
    env.write("card2/DCIM/100/IMG_0001.JPG", b"second camera!");
    for c in ["card1", "card2"] {
        let done = env.copy(&[c], &["t"], json!({"mode": "card"}));
        assert_eq!(done.done["failed"], 0, "{:?}", done.events);
    }
    let all = files_below(&env, "t");
    assert_eq!(all.len(), 2, "{all:?}");
}

/// Same name, size and time, other bytes: the plan does not say that the picture is there.
#[test]
fn a_card_compares_the_bytes() {
    for conflict in ["keep_both", "skip"] {
        let env = Env::new("card-bytes");
        env.write("card1/IMG.JPG", b"picture one");
        env.write("card2/IMG.JPG", b"picture two");
        for c in ["card1", "card2"] {
            set_time(&env.path(&format!("{c}/IMG.JPG")), 1_500_000_000);
        }
        env.copy(&["card1"], &["t"], json!({"mode": "card"}));
        let plan = env.plan(&["card2"], &["t"], json!({"mode": "card", "conflict": conflict}));
        assert_eq!(plan.done["same"], 0, "{:?}", plan.events);
        let done = env.run(&job_of(&plan));
        assert_eq!(done.done["same"], 0);
        assert_eq!(done.done[if conflict == "skip" { "skipped" } else { "copied" }], 1, "{:?}", done.events);
        // the same card again: now the bytes are there
        let again = env.plan(&["card2"], &["t"], json!({"mode": "card"}));
        assert_eq!(again.done["same"], i32::from(conflict == "keep_both"), "{:?}", again.events);
    }
}

/// Another folder under the path of the source: a run works with the source of the plan only.
#[test]
fn another_source_under_the_same_path() {
    let env = Env::new("other-source");
    env.write("card/DCIM/IMG_1.JPG", b"card A");
    env.write("card/DCIM/IMG_2.JPG", b"card A two");
    env.write("other/DCIM/IMG_1.JPG", b"card B, another picture");
    let job = env.planned(&["card"], &["t", "u"], json!({"mode": "move"}));
    fs::rename(env.path("card"), env.path("card-out")).unwrap();
    fs::rename(env.path("other"), env.path("card")).unwrap();
    let done = env.run(&job);
    assert_eq!(done.done["copied"], 0, "{:?}", done.events);
    assert!(done.codes().contains(&"gone".to_string()), "{:?}", done.events);
    assert!(!env.exists("t/card/DCIM/IMG_1.JPG"));
    assert!(env.exists("card/DCIM/IMG_1.JPG"));
}

/// Card A is stopped, card B gets its letter, and the user continues.
#[test]
fn a_continue_with_another_card() {
    let env = Env::new("other-card");
    for i in 1..4 {
        env.write(&format!("card/DCIM/IMG_{i}.JPG"), format!("A{i}").as_bytes());
        env.write(&format!("b/DCIM/IMG_{i}.JPG"), format!("B{i} other").as_bytes());
    }
    let job = env.planned(&["card"], &["t"], json!({"mode": "card"}));
    fs::rename(env.path("card"), env.path("cardA")).unwrap();
    fs::rename(env.path("b"), env.path("card")).unwrap();
    let done = env.run(&job);
    assert_eq!(done.done["copied"], 0, "{:?}", done.events);
    assert!(done.done["failed"].as_u64().unwrap() >= 3);
    assert!(files_below(&env, "t").is_empty());
}

/// A file of a card or of a move that is not the one of the plan fails.
#[test]
fn a_picture_that_changed_after_the_plan() {
    for mode in ["card", "move"] {
        let env = Env::new("changed-after");
        env.write("s/IMG.JPG", b"planned");
        let job = env.planned(&["s"], &["t", "u"], json!({"mode": mode}));
        env.write("s/IMG.JPG", b"another, longer picture");
        let done = env.run(&job);
        assert_eq!(done.codes(), ["changed", "changed"], "{mode} {:?}", done.events);
        assert!(env.exists("s/IMG.JPG"));
        assert!(files_below(&env, "t").is_empty());
    }
}

/// A program keeps the file open and writes it in place while it is read. No torn copy gets the name.
#[cfg(windows)]
#[test]
fn a_writer_that_keeps_the_file_open() {
    use std::os::windows::fs::{FileExt, OpenOptionsExt};
    use std::sync::{Arc, Mutex};
    let held: Arc<Mutex<Option<fs::File>>> = Arc::default();
    let h2 = held.clone();
    let hooks = Hooks {
        block: 8192,
        read: Some(Arc::new(move |_, at, _| {
            if at == 3 * 8192 {
                if let Some(f) = h2.lock().unwrap().as_ref() {
                    f.seek_write(b"NEW", 0).unwrap();
                    f.seek_write(b"NEW", 90_000).unwrap();
                }
            }
            None
        })),
        ..Default::default()
    };
    let env = Env::with("writer", hooks);
    let mut d = vec![b'.'; 100_000];
    d[0..3].copy_from_slice(b"OLD");
    d[90_000..90_003].copy_from_slice(b"OLD");
    env.write("s/db", &d);
    set_time(&env.path("s/db"), 1_500_000_000);
    *held.lock().unwrap() = Some(fs::OpenOptions::new().write(true).read(true).share_mode(7).open(env.path("s/db")).unwrap());
    let done = env.copy(&["s"], &["t"], json!({}));
    assert_eq!(done.codes(), ["changed"], "{:?}", done.events);
    assert!(!env.exists("t/s/db"));
}

/// The rename was done and the line of the log did not come, on a target without streams: the source stays.
#[cfg(windows)]
#[test]
fn a_continued_move_keeps_a_source_with_extra_data() {
    let mut env = Env::with("lost-keep", no_hooks_without_streams());
    env.write("s/a", b"1");
    fs::write(format!("{}:notes", env.text("s/a")), b"worth something").unwrap();
    set_time(&env.path("s/a"), 1_500_000_000);
    let job = env.planned(&["s"], &["t", "u"], json!({"mode": "move"}));
    env.run(&job);
    assert!(env.exists("s/a"));
    fs::write(env.dir.join("jobs").join(&job).join("log.jsonl"), b"").unwrap();
    env.again(no_hooks_without_streams());
    let done = env.run(&job);
    assert_eq!(done.done["failed"], 0, "{:?}", done.events);
    assert!(env.exists("s/a"));
}

/// The list of the jobs keeps each source and the whole request, in rows that stay short.
#[test]
fn the_list_keeps_the_whole_request() {
    let env = Env::new("many");
    let names: Vec<String> = (0..600).map(|i| format!("s/a rather long file name for the list {i:04}")).collect();
    for n in &names {
        env.write(n, b"x");
    }
    let v: Vec<&str> = names.iter().map(String::as_str).collect();
    let masks: Vec<String> = (0..50).map(|i| format!("*.{i:03}")).collect();
    env.planned(&v, &["t"], json!({"exclude": masks, "conflict": "newer", "permissions": true, "min_size": 1, "title": "Many"}));
    let jobs = env.call("copy_jobs", json!({}));
    let rows = jobs.rows();
    assert!(rows.iter().all(|r| r.to_string().len() < 60_000));
    let list = |name: &str| -> usize { rows[0]["sources"].as_array().filter(|_| name == "sources").map_or(0, Vec::len) + rows.iter().filter(|r| r["list"] == name).map(|r| r["values"].as_array().unwrap().len()).sum::<usize>() };
    assert_eq!(list("sources"), 600);
    let request = &rows[0]["request"];
    assert_eq!(request["exclude"].as_array().unwrap().len(), 50);
    assert_eq!((&request["conflict"], &request["permissions"], &request["min_size"]), (&json!("newer"), &json!(true), &json!(1)));
}

/// Forget of a move that a crash cut between the new name and the removal, while the source is away: the job stays.
#[test]
fn forget_keeps_a_job_while_its_source_is_away() {
    let env = Env::new("forget-away");
    env.write("s/a", b"1");
    let job = env.planned(&["s"], &["t", "u"], json!({"mode": "move"}));
    let n = file_number(&env, &job);
    let aside = format!("s/.cq-{job}-{n}.moved");
    fs::rename(env.path("s/a"), env.path(&aside)).unwrap();
    set_state(&env, &job, "running");
    fs::rename(env.path("s"), env.path("away")).unwrap();
    let f = env.call("copy_forget", json!({"job": job}));
    assert_eq!(f.error.as_deref(), Some("gone"), "{:?}", f.events);
    assert!(env.dir.join("jobs").join(&job).join("job.json").is_file());
    fs::rename(env.path("away"), env.path("s")).unwrap();
    // a new file took the name: the source can't get it back, and the job stays
    env.write("s/a", b"new");
    assert_eq!(env.call("copy_forget", json!({"job": job})).error.as_deref(), Some("changed"));
    fs::remove_file(env.path("s/a")).unwrap();
    let f = env.call("copy_forget", json!({"job": job}));
    assert!(f.error.is_none(), "{:?}", f.events);
    assert_eq!(env.read("s/a"), b"1");
}

/// The volume and the folder have short names of 8.3 form here.
#[cfg(windows)]
fn short_names(env: &Env) -> bool {
    env.write("probe/A long name.txt", b"x");
    env.exists("probe/ALONGN~1.TXT")
}

/// A name of the source that is the short name of another file of the target.
#[cfg(windows)]
#[test]
fn a_short_name_takes_a_free_name() {
    let env = Env::new("short");
    if !short_names(&env) {
        println!("no short names here");
        return;
    }
    // this order gives the two files of the source: the other order would write one file two times
    env.write("s/ALONGN~1.TXT", b"the short one, other text");
    env.write("s/A long name.txt", b"the long one");
    env.write("t/s/A long name.txt", b"the long one");
    for p in ["s/A long name.txt", "t/s/A long name.txt"] {
        set_time(&env.path(p), 1_500_000_000);
    }
    for targets in [&["t"][..], &["new"]] {
        let done = env.copy(&["s"], targets, json!({"mode": "changes"}));
        assert_eq!(done.done["failed"], 0, "{:?}", done.events);
        assert_eq!(env.read(&format!("{}/s/A long name.txt", targets[0])), b"the long one");
        assert_eq!(env.read(&format!("{}/s/ALONGN~1 (2).TXT", targets[0])), b"the short one, other text");
    }
}

/// The short name of a file that only the target has.
#[cfg(windows)]
#[test]
fn a_short_name_of_a_stranger() {
    for (mode, targets) in [("copy", &["t"][..]), ("move", &["t"]), ("move", &["t", "u"])] {
        let env = Env::new("stranger");
        if !short_names(&env) {
            return;
        }
        env.write("s/REPORT~1.TXT", b"small");
        for t in targets {
            env.write(&format!("{t}/s/report of the year.txt"), b"the only copy of the report");
        }
        let done = env.copy(&["s"], targets, json!({"mode": mode, "conflict": "replace"}));
        assert_eq!(done.done["failed"], 0, "{mode} {:?}", done.events);
        for t in targets {
            assert_eq!(env.read(&format!("{t}/s/report of the year.txt")), b"the only copy of the report");
            assert_eq!(env.read(&format!("{t}/s/REPORT~1 (2).TXT")), b"small");
        }
    }
}

/// A file is where the source has a folder: a failure, not a silent skip.
#[test]
fn another_kind_of_item_is_a_failure() {
    let env = Env::new("kind");
    env.write("s/notes/one.txt", b"1");
    env.write("s/list", b"a file");
    env.write("t/s/notes", b"was a file");
    env.write("t/s/list/x", b"was a folder");
    env.write("t/s/old.txt", b"old");
    let done = env.copy(&["s"], &["t"], json!({"mode": "mirror"}));
    assert_eq!(done.done["failed"], 3, "{:?}", done.events);
    assert_eq!(done.done["skipped"], 0);
    assert_eq!(done.done["deletes"], 0);
    assert_eq!(env.read("t/s/notes"), b"was a file");
}

/// The plan of a mirror is old: an item that the source has again is not removed.
#[test]
fn a_mirror_examines_its_list_again() {
    let env = Env::new("old-list");
    env.write("s/a", b"a");
    env.write("t/s/back.txt", b"only copy");
    env.write("t/s/later.txt", b"changes after the plan");
    env.write("t/s/gone.txt", b"gone");
    env.write("t/s/d/deep", b"deep");
    env.write("t/s/d2/deep", b"deep");
    let job = env.planned(&["s"], &["t"], json!({"mode": "mirror"}));
    env.write("s/back.txt", b"only copy");
    env.write("s/d2/deep", b"deep");
    env.write("t/s/later.txt", b"other bytes and another size");
    let done = env.run(&job);
    let paths: Vec<String> = env.items(&job, "remove").iter().map(|i| i["path"].as_str().unwrap().into()).collect();
    assert_eq!(paths, ["s/d/deep", "s/d", "s/gone.txt"], "{:?}", done.events);
    assert_eq!(done.done["deletes"], 3);
    assert_eq!(done.done["kept"], 4);
}

/// The source folder is another one now, or it is away: the mirror removes nothing and tells a failure.
#[test]
fn a_mirror_without_its_source_removes_nothing() {
    for again in [true, false] {
        let env = Env::new("source-away");
        env.write("s/a", b"a");
        env.write("t/s/a", b"a");
        for p in ["s/a", "t/s/a"] {
            set_time(&env.path(p), 1_500_000_000);
        }
        env.write("t/s/b", b"b");
        let job = env.planned(&["s"], &["t"], json!({"mode": "mirror"}));
        fs::rename(env.path("s"), env.path("away")).unwrap();
        if again {
            env.write("s/a", b"a");
        }
        let done = env.run(&job);
        assert!(done.done["failed"].as_u64().unwrap() >= 1, "{:?}", done.events);
        assert_eq!(done.done["deletes"], 0);
        assert!(env.items(&job, "remove").is_empty());
    }
}

/// A folder that is only in the target: each file of it is on the list, then the folders.
#[test]
fn a_folder_only_in_the_target_is_listed_file_by_file() {
    let env = Env::new("only-there");
    env.write("s/a", b"a");
    env.write("t/s/old/one", b"1");
    env.write("t/s/old/deep/two", b"22");
    fs::create_dir_all(env.path("t/s/old/empty")).unwrap();
    env.write("t/s/half/three", b"3");
    env.write("t/s/half/keep.tmp", b"k");
    let plan = env.plan(&["s"], &["t"], json!({"mode": "mirror", "exclude": ["*.tmp"]}));
    assert_eq!((&plan.done["deletes"], &plan.done["delete_folders"], &plan.done["delete_bytes"]), (&json!(3), &json!(3), &json!(4)), "{:?}", plan.events);
    let list = env.items(&job_of(&plan), "delete");
    let paths: Vec<(&str, bool)> = list.iter().map(|i| (i["path"].as_str().unwrap(), i["folder"] == true)).collect();
    assert_eq!(paths, [("s/half/three", false), ("s/old/deep/two", false), ("s/old/deep", true), ("s/old/empty", true), ("s/old/one", false), ("s/old", true)]);
}

/// A rename that fails leaves the file of the target read-only, as it was.
#[cfg(windows)]
#[test]
fn a_failed_rename_keeps_read_only() {
    use std::os::windows::fs::OpenOptionsExt;
    let env = Env::new("readonly-rename");
    env.write("s/a", b"new content");
    let t = env.write("t/s/a", b"old");
    let mut perm = fs::metadata(&t).unwrap().permissions();
    perm.set_readonly(true);
    fs::set_permissions(&t, perm).unwrap();
    let job = env.planned(&["s"], &["t"], json!({"mode": "move", "conflict": "replace"}));
    // no share for delete: the rename of the source fails
    let held = fs::OpenOptions::new().read(true).share_mode(3).open(env.path("s/a")).unwrap();
    let done = env.run(&job);
    drop(held);
    assert_eq!(done.done["failed"], 1, "{:?}", done.events);
    assert!(fs::metadata(&t).unwrap().permissions().readonly());
}

/// The ID of a file has the volume of its GUID, not only the serial number that a clone of a drive shares.
#[test]
fn an_id_names_the_volume() {
    let env = Env::new("volume-id");
    let p = env.write("s/a", b"a");
    let real = fs::canonicalize(&p).unwrap();
    let info = sys::stat(&real).unwrap();
    let volume = sys::volume(real.parent().unwrap()).unwrap();
    assert_eq!(info.id.0, volume.mount);
    #[cfg(windows)]
    assert!(info.id.0 > u64::from(u32::MAX), "{:x}", info.id.0);
    let folder = PathBuf::from(real.parent().unwrap());
    assert_eq!(sys::stat(&folder).unwrap().id.0, info.id.0);
}

/// A number of all ones tells nothing, as 0 does.
#[test]
fn an_unknown_number() {
    use conqueror_disk::sys::copy::{known_id, same_id};
    assert!(!known_id((1, 0)) && !known_id((1, u64::MAX)) && known_id((1, 7)));
    assert!(!same_id((1, u64::MAX), (1, u64::MAX)) && same_id((1, 7), (1, 7)));
}

#[test]
fn a_file_that_is_there_is_not_work() {
    let env = Env::new("not_work");
    for i in 0..3 {
        env.write(&format!("s/{i}"), &data(i, 100));
    }
    env.copy(&["s"], &["t"], json!({}));
    env.write("s/new", b"new");
    for mode in ["copy", "changes", "mirror", "move"] {
        let plan = env.plan(&["s"], &["t"], json!({"mode": mode}));
        assert_eq!((plan.done["files"].as_u64(), plan.done["same"].as_u64()), (Some(1), Some(3)), "{mode}: {:?}", plan.events);
        env.call("copy_forget", json!({"job": job_of(&plan)}));
    }
    // a move keeps the source of a file that no check compared
    let job = env.planned(&["s"], &["t"], json!({"mode": "move"}));
    env.run(&job);
    assert!(env.exists("s/0") && !env.exists("s/new"));
    let jobs = env.call("copy_jobs", json!({}));
    let row = jobs.rows().into_iter().find(|r| r["job"] == job.as_str()).unwrap().clone();
    assert_eq!((row["files"].as_u64(), row["done_files"].as_u64()), (Some(1), Some(1)), "{row}");
}
