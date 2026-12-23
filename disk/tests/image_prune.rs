//! The removal of old images: a kept image never loses an earlier one, and the last good image stays.
mod chain_common;
mod common;
mod image_common;

use std::collections::{HashMap, HashSet};

use chain_common::*;
use conqueror_disk::image::prune::{decide, Action, Item, Keep};
use image_common::*;
use serde_json::{json, Value};

const DAY: i64 = 86_400_000;

fn item(n: u8, parent: Option<u8>, time: i64) -> Item {
    let id = |n: u8| ([n; 16], [n; 32]);
    Item { id: id(n), parent: parent.map(id), stands: Vec::new(), group: [0; 16], time, size: 100, verified: false, pinned: false, latest: false, protected: false }
}
fn keep() -> Keep {
    Keep { joins: true, ..Default::default() }
}
fn words(items: &[Item], k: &Keep) -> Vec<&'static str> {
    let word = |a: &Action| match a {
        Action::Keep(w) => w,
        Action::Join => "JOIN",
        Action::Remove => "-",
        Action::Broken => "broken",
    };
    decide(items, k).actions.iter().map(word).collect()
}

#[test]
fn the_rules_choose_the_right_images() {
    // one image each day for 40 days from Thursday, 1 January 2026, at noon, all full
    let start = 20_454 * DAY + DAY / 2;
    let days: Vec<Item> = (0..40).map(|i| item(i + 1, None, start + i64::from(i) * DAY)).collect();
    let kept = |k: Keep| -> Vec<usize> { words(&days, &k).iter().enumerate().filter(|(_, w)| **w != "-").map(|(i, _)| i).collect() };
    assert_eq!(kept(keep()).len(), 40, "no rule removes nothing");
    assert_eq!(kept(Keep { last: 3, ..keep() }), [37, 38, 39]);
    assert_eq!(kept(Keep { days: 2, ..keep() }), [38, 39]);
    // 9 February, a Monday, is the last day. The Sundays before it are 8 February (38) and 1 February (31)
    assert_eq!(kept(Keep { weeks: 3, ..keep() }), [31, 38, 39]);
    assert_eq!(kept(Keep { months: 5, ..keep() }), [30, 39]);
    assert_eq!(kept(Keep { last: 1, days: 3, months: 2, ..keep() }), [30, 37, 38, 39]);
    // the day of the user: at UTC+13 noon is one hour after midnight of the next day
    let two = [item(1, None, start - DAY / 2 + 1), item(2, None, start)];
    assert_eq!(words(&two, &Keep { days: 5, ..keep() }), ["-", "newest"]);
    assert_eq!(words(&two, &Keep { days: 5, offset: 780, ..keep() }), ["day", "newest"]);
}

#[test]
fn the_last_good_image_stays() {
    let mut l: Vec<Item> = (0..5).map(|i| item(i + 1, None, i64::from(i))).collect();
    l[1].verified = true;
    assert_eq!(words(&l, &Keep { last: 1, ..keep() }), ["-", "good", "-", "-", "newest"]);
    assert_eq!(words(&l, &Keep { last: 1, max_bytes: 1, ..keep() }), ["-", "good", "-", "-", "newest"]);
    // each source has its own one
    l[0].group = [9; 16];
    assert_eq!(words(&l, &Keep { last: 1, ..keep() }), ["newest", "good", "-", "-", "newest"]);
}

#[test]
fn joins_and_branches() {
    // 1 <- 2 <- 3 <- 4
    let line = [item(1, None, 1), item(2, Some(1), 2), item(3, Some(2), 3), item(4, Some(3), 4)];
    assert_eq!(words(&line, &Keep { last: 2, ..keep() }), ["-", "-", "JOIN", "newest"]);
    let d = decide(&line, &Keep { last: 2, ..keep() });
    assert_eq!((d.joins[0].last, &d.joins[0].with[..], d.joins[0].parent), (2, &[1, 0][..], None));
    assert_eq!(words(&line, &Keep { last: 2, joins: false, ..keep() }), ["needed", "needed", "last", "newest"]);
    // two differential images: the full one stays, because two joins need more space than it
    let two = [item(1, None, 1), item(2, Some(1), 2), item(3, Some(1), 3), item(4, Some(1), 4)];
    assert_eq!(words(&two, &Keep { last: 2, ..keep() }), ["needed", "-", "last", "newest"]);
    // a missing parent: nothing of that line goes
    let gone = [item(2, Some(1), 2), item(3, Some(2), 3), item(5, None, 5)];
    assert_eq!(words(&gone, &Keep { last: 1, ..keep() }), ["broken", "broken", "newest"]);
    // a joined image stands for 2, so 1 and 2 can go
    let mut joined = item(7, None, 2);
    joined.stands = vec![line[1].id];
    let l = [line[0].clone(), line[1].clone(), line[2].clone(), line[3].clone(), joined];
    assert_eq!(words(&l, &Keep { last: 3, ..keep() }), ["-", "-", "last", "newest", "last"]);
    // the limit takes the oldest ones first, and has no effect when it can't be reached
    let sizes: Vec<Item> = (0..6).map(|i| item(i + 1, None, i64::from(i))).collect();
    assert_eq!(words(&sizes, &Keep { max_bytes: 350, ..keep() }), ["-", "-", "-", "no_rule", "no_rule", "newest"]);
    let d = decide(&sizes, &Keep { max_bytes: 50, ..keep() });
    assert!(!d.fits && d.actions.iter().all(|a| *a != Action::Remove));
}

/// Random folders: the plan done on a model, where an image is the set of the blocks that its files give.
#[test]
fn a_random_plan_never_breaks_a_kept_image() {
    let mut rng = Rng(4242);
    for case in 0..4000 {
        let n = 1 + rng.below(14) as u8;
        let mut l: Vec<Item> = Vec::new();
        for i in 1..=n {
            // the parent: the last one, any one, none or one that is missing
            let parent = match rng.below(8) {
                0 => None,
                1 if i > 1 => Some(1 + rng.below(u64::from(i) - 1) as u8),
                2 if rng.below(4) == 0 => Some(200),
                _ => Some(i - 1).filter(|p| *p > 0),
            };
            let mut x = item(i, parent, i64::from(i) * DAY / 3);
            x.size = 1 + rng.below(100);
            x.verified = rng.below(5) == 0;
            x.group = [rng.below(2) as u8; 16];
            x.pinned = rng.below(20) == 0;
            // a joined image of an earlier run
            if let (0, Some(p)) = (rng.below(6), l.last().cloned()) {
                x.stands = [vec![p.id], p.stands.clone()].concat();
                x.parent = p.parent.and_then(|q| l.iter().find(|y| y.id == q)).and_then(|q| q.parent);
                (x.time, x.group) = (p.time, p.group);
            }
            l.push(x);
        }
        let k = Keep { last: rng.below(5), days: rng.below(4), weeks: rng.below(3), months: rng.below(3), max_bytes: [0, 0, 120, 400][rng.below(4) as usize], offset: 0, joins: rng.below(4) > 0, now: 0, own: false };
        let d = decide(&l, &k);
        let (goes, joins): (Vec<bool>, HashSet<usize>) = (d.actions.iter().map(|a| matches!(a, Action::Remove | Action::Join)).collect(), d.joins.iter().map(|j| j.last).collect());
        // the folder after the run: (what it stands for, its parent). A joined image that is not complete takes the place of no other one.
        let mut after: Vec<(Vec<_>, Option<_>)> = Vec::new();
        for (i, x) in l.iter().enumerate().filter(|(i, _)| !goes[*i]) {
            assert!(!joins.contains(&i));
            let stands = if d.actions[i] == Action::Broken { Vec::new() } else { x.stands.clone() };
            after.push(([vec![x.id], stands].concat(), x.parent));
        }
        for j in &d.joins {
            assert!(k.joins && d.actions[j.last] == Action::Join && !j.with.is_empty());
            let mut ids = vec![l[j.last].id];
            ids.extend(&l[j.last].stands);
            after.push((ids, j.parent.map(|p| l[p].id)));
        }
        for (i, x) in l.iter().enumerate() {
            if matches!(d.actions[i], Action::Remove | Action::Broken) {
                continue;
            }
            // each image that stays has all its blocks: a walk up ends at a full image. A joined image comes before the old one.
            let find = |id: &_| {
                let newest = |a: &&(Vec<_>, _)| a.0[0] != *id && a.0.contains(id) && !after.iter().any(|b| b.0[1..].contains(&a.0[0]));
                after.iter().find(newest).or_else(|| after.iter().find(|a| a.0.contains(id)))
            };
            let mut at = find(&x.id).unwrap_or_else(|| panic!("case {case}: {i} is not there"));
            let mut steps = 0;
            while let Some(p) = &at.1 {
                at = find(p).unwrap_or_else(|| panic!("case {case}: {i} lost its parent, {:?} {:?}", d, l.iter().map(|x| (x.id.0[0], x.parent.map(|p| p.0[0]), x.stands.iter().map(|s| s.0[0]).collect::<Vec<_>>(), x.pinned)).collect::<Vec<_>>()));
                steps += 1;
                assert!(steps < 50);
            }
        }
        // rule 14 for each group, with the images whose chain is complete
        let whole = |i: usize| d.actions[i] != Action::Broken;
        for g in 0..2u8 {
            let stands = |x: &Item| l.iter().any(|y| y.id != x.id && y.stands.contains(&x.id));
            let list: Vec<usize> = (0..l.len()).filter(|i| l[*i].group == [g; 16] && whole(*i) && !stands(&l[*i])).collect();
            let newest = list.iter().copied().max_by_key(|i| (l[*i].time, l[*i].id));
            let good = list.iter().copied().filter(|i| l[*i].verified).max_by_key(|i| (l[*i].time, l[*i].id));
            for i in newest.into_iter().chain(good) {
                assert!(d.actions[i] != Action::Remove, "case {case}: the last good image goes");
            }
        }
        if k.last + k.days + k.weeks + k.months + k.max_bytes == 0 {
            assert!(d.actions.iter().zip(&l).all(|(a, x)| *a != Action::Remove || l.iter().any(|y| y.stands.contains(&x.id))));
        }
        if k.max_bytes > 0 && d.fits {
            assert!(d.bytes <= k.max_bytes);
        }
    }
}

fn plan(c: &Chain, args: &Value) -> Answer {
    let mut a = args.clone();
    a["folder"] = json!(c.t.0.to_string_lossy());
    let p = ask("image_prune_plan", a);
    p.done();
    p
}
fn run_args(c: &Chain, args: &Value, digest: &Value) -> Value {
    let mut a = args.clone();
    a["folder"] = json!(c.t.0.to_string_lossy());
    a["plan"] = digest.clone();
    a["password"] = json!(c.password);
    a
}
/// What the plan says for each file.
fn actions(p: &Answer) -> HashMap<String, String> {
    p.rows.iter().map(|r| (r["file"].as_str().unwrap().to_string(), r["action"].as_str().unwrap().to_string())).collect()
}

#[test]
fn a_prune_joins_removes_and_keeps_the_names() {
    for password in [None, Some("long secret")] {
        let mut c = chain(31, 6, 9, password);
        c.t.write("notes.txt", b"mine");
        c.t.write("broken.cqimg", b"not an image");
        let on = ask("image_protect", json!({"path": c.t.path("g4.cqimg"), "on": true}));
        assert_eq!(on.done()["protected"], true);
        let rules = json!({"keep": {"last": 3}});
        let before = files_of(&c.t);
        let p = plan(&c, &rules);
        assert!(files_of(&c.t) == before, "a plan changes nothing");
        let a = actions(&p);
        assert_eq!((a["g3.cqimg"].as_str(), a["g4.cqimg"].as_str(), a["g5.cqimg"].as_str(), a["broken.cqimg"].as_str()), ("remove", "join", "keep", "ignored"));
        assert_eq!((p.done()["remove"].as_u64(), p.done()["joins"].as_u64()), (Some(4), Some(1)));
        // another digest, other rules or a new image: nothing happens
        assert_eq!(ask("image_prune", run_args(&c, &rules, &json!("00"))).code(), "changed");
        assert_eq!(ask("image_prune", run_args(&c, &json!({"keep": {"last": 2}}), &p.done()["plan"])).code(), "changed");
        if password.is_some() {
            let mut a = run_args(&c, &rules, &p.done()["plan"]);
            a["password"] = json!("wrong");
            assert_eq!(ask("image_prune", a).code(), "password");
        }
        assert!(files_of(&c.t) == before);
        let done = ask("image_prune", run_args(&c, &rules, &p.done()["plan"]));
        assert_eq!((done.done()["removed"].as_u64(), done.done()["joined"].as_u64(), done.done()["left"].as_array().unwrap().len()), (Some(5), Some(1), 0), "{:?}", done.rows);
        assert_eq!(c.t.names(), ["broken.cqimg", "disk.bin", "g4.cqimg", "g5.cqimg", "g6.cqimg", "notes.txt"]);
        c.made.drain(..4);
        c.all_good();
        let info = ask("image_info", json!({"image": c.image("g4.cqimg")}));
        assert_eq!((info.done()["kind"].as_str(), info.done()["protected"].as_bool()), (Some("full"), Some(true)));
        // the same rules again: nothing to do
        let p = plan(&c, &rules);
        assert_eq!((p.done()["remove"].as_u64(), p.done()["joins"].as_u64()), (Some(0), Some(0)));
        ask("image_protect", json!({"path": c.t.path("g4.cqimg"), "on": false})).done();
    }
}

#[test]
fn a_file_that_changed_since_the_plan_stays() {
    let c = chain(32, 3, 6, None);
    let rules = json!({"keep": {"last": 1}});
    let p = plan(&c, &rules);
    let f = std::fs::File::options().write(true).open(c.t.path("g1.cqimg")).unwrap();
    f.set_modified(std::time::SystemTime::now() + std::time::Duration::from_secs(60)).unwrap();
    drop(f);
    assert_eq!(ask("image_prune", run_args(&c, &rules, &p.done()["plan"])).code(), "changed");
    assert_eq!(c.t.names().len(), 5);
    c.all_good();
}

#[test]
fn a_damaged_image_that_names_a_parent_keeps_it() {
    let c = chain(33, 4, 6, None);
    // g2 lost its end
    let d = std::fs::read(c.t.path("g2.cqimg")).unwrap();
    std::fs::write(c.t.path("g2.cqimg"), &d[..d.len() - 700]).unwrap();
    // g3 and g4 need g2, and g2 names g1
    let p = plan(&c, &json!({"keep": {"last": 1}}));
    let a = actions(&p);
    assert_eq!((a["g3.cqimg"].as_str(), a["g4.cqimg"].as_str(), a["g2.cqimg"].as_str()), ("broken", "broken", "ignored"));
    assert_eq!((a["g0.cqimg"].as_str(), a["g1.cqimg"].as_str()), ("keep", "keep"));
}

/// Many rounds of new images and removals with real files.
#[test]
fn random_rounds_with_real_images() {
    for seed in 0..6u64 {
        let mut rng = Rng(seed * 991 + 17);
        let mut c = Chain::new(seed + 60, 5, if seed == 5 { Some("p") } else { None });
        let mut number = 0;
        let mut verified: Vec<String> = Vec::new();
        for _ in 0..4 {
            for _ in 0..1 + rng.below(4) {
                change(&mut rng, &mut c.disk);
                number += 1;
                let base = match rng.below(6) {
                    0 => None,
                    1 | 2 if !c.made.is_empty() => Some(c.made[rng.below(c.made.len() as u64) as usize].0.clone()),
                    _ => c.made.last().map(|m| m.0.clone()),
                };
                let done = c.make(&format!("i{number:02}.cqimg"), base.as_deref(), if rng.below(4) == 0 { 400_000 } else { 0 });
                if rng.below(3) == 0 {
                    verified.push(done["uuid"].as_str().unwrap().into());
                }
            }
            let rules = json!({"keep": {"last": 1 + rng.below(4), "max_bytes": if rng.below(3) == 0 { 9 << 20 } else { 0 }}, "verified": verified, "one_source": true, "joins": rng.below(5) > 0});
            let p = plan(&c, &rules);
            let a = actions(&p);
            let done = ask("image_prune", run_args(&c, &rules, &p.done()["plan"]));
            assert_eq!(done.done()["left"], json!([]), "{:?}", done.rows);
            for r in &done.rows {
                if let (true, Some(u)) = (r["action"] == "joined", r["uuid"].as_str()) {
                    verified.push(u.into());
                }
            }
            c.made.retain(|m| a[&m.0] != "remove");
            assert!(!c.made.is_empty());
            c.all_good();
            let mut want: Vec<String> = c.made.iter().map(|m| m.0.clone()).collect();
            want.push("disk.bin".into());
            want.sort();
            let have: Vec<String> = c.t.names().into_iter().filter(|n| !n.contains(".cqimg.0")).collect();
            assert_eq!(have, want, "seed {seed}");
        }
    }
}

#[test]
fn a_stop_in_a_prune_loses_nothing() {
    let mut rng = Rng(77);
    let mut stopped = 0;
    for n in 0..14 {
        let mut c = chain(40 + n, 5, 24, None);
        let rules = json!({"keep": {"last": 2}});
        let p = plan(&c, &rules);
        let s = Server::start(true);
        s.send(json!({"v": 1, "id": 1, "req": "read", "op": "image_prune", "args": run_args(&c, &rules, &p.done()["plan"])}));
        std::thread::sleep(std::time::Duration::from_millis(rng.below(60)));
        s.send(json!({"v": 1, "id": 1, "req": "read_stop"}));
        loop {
            let e = s.events.recv().unwrap();
            match e["event"].as_str().unwrap() {
                "stopped" => stopped += 1,
                "done" => {}
                "error" => panic!("{e}"),
                _ => continue,
            }
            break;
        }
        drop(s);
        assert!(!c.t.names().iter().any(|n| n.ends_with(".part")));
        // the points in time that stay are there under the old name or in a joined image
        let kept: Vec<Vec<u8>> = c.made.iter().skip(4).map(|m| m.1.clone()).collect();
        let images: Vec<String> = c.t.names().into_iter().filter(|n| n.ends_with(".cqimg")).collect();
        let all: Vec<Vec<u8>> = images.iter().map(|n| read_image(&c.t.path(n), None)).collect();
        assert!(kept.iter().all(|k| all.contains(k)), "{images:?}");
        // the next run completes it
        let p = plan(&c, &rules);
        ask("image_prune", run_args(&c, &rules, &p.done()["plan"])).done();
        assert_eq!(c.t.names().iter().filter(|n| n.ends_with(".cqimg")).count(), 2, "{:?}", c.t.names());
        c.made.drain(..5);
        c.all_good();
    }
    eprintln!("{stopped} stops");
}

#[cfg(windows)]
#[test]
fn a_protected_image_can_not_change() {
    let c = chain(50, 1, 4, None);
    let path = c.t.path("g0.cqimg");
    let before = std::fs::read(&path).unwrap();
    assert_eq!(ask("image_protect", json!({"path": path})).done()["protected"], false);
    for _ in 0..2 {
        assert_eq!(ask("image_protect", json!({"path": path, "on": true})).done()["protected"], true);
    }
    assert!(std::fs::File::options().write(true).open(&path).is_err());
    assert!(std::fs::File::options().append(true).open(&path).is_err());
    assert!(std::fs::rename(c.t.path("g1.cqimg"), &path).is_err(), "another file can't take its place");
    let mut p = std::fs::metadata(&path).unwrap().permissions();
    #[allow(clippy::permissions_set_readonly_false)]
    p.set_readonly(false);
    assert!(std::fs::set_permissions(&path, p).is_err(), "a program can't take the attribute away");
    assert!(std::fs::remove_file(&path).is_err());
    // it still works as a parent
    c.all_good();
    assert_eq!(ask("image_protect", json!({"path": path, "on": false})).done()["protected"], false);
    assert!(std::fs::read(&path).unwrap() == before);
    std::fs::rename(&path, c.t.path("x.cqimg")).unwrap();
    std::fs::remove_file(c.t.path("x.cqimg")).unwrap();
}
