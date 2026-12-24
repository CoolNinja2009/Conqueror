//! The real program with a backup, killed at moments that nothing chooses, then started again.
mod copy_common;
use copy_common::program::Program;
use copy_common::*;
use serde_json::{json, Value};
use std::collections::BTreeMap;
use std::fs;
use std::path::Path;
use std::time::{Duration, Instant};

type Tree = BTreeMap<String, Vec<u8>>;

fn scan(root: &Path) -> Tree {
    let mut all = Vec::new();
    walk(root, &mut all);
    all.into_iter().filter(|p| p.is_file()).map(|p| (p.strip_prefix(root).unwrap().to_string_lossy().into_owned(), fs::read(&p).unwrap())).collect()
}

struct Dice(u64);
impl Dice {
    fn next(&mut self, n: u64) -> u64 {
        self.0 = self.0.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        (self.0 >> 33) % n
    }
}

/// Starts an operation again and again until one ends without a kill. `after` looks at the store after each kill.
fn until_done(env: &Env, op: &str, args: &Value, most_ms: u64, dice: &mut Dice, after: &mut dyn FnMut(&mut Program)) -> (Value, u32) {
    let start = Instant::now();
    let mut kills = 0;
    loop {
        let mut p = Program::start(env);
        if kills > 0 {
            after(&mut p);
        }
        p.send(op, args.clone());
        // each try gets more time, so the work ends
        let until = Instant::now() + Duration::from_millis(dice.next(most_ms) * (1 + u64::from(kills) / 6));
        while let Ok(e) = p.events.recv_timeout(until.saturating_duration_since(Instant::now())) {
            match e["event"].as_str() {
                Some("done") => return (e, kills),
                Some("error" | "stopped") => panic!("{op}: {e}"),
                _ => {}
            }
        }
        drop(p);
        kills += 1;
        assert!(start.elapsed() < Duration::from_secs(150), "{op}: no end after {kills} kills");
    }
}

#[test]
fn kills_lose_no_version() {
    let seed = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos() as u64;
    println!("seed {seed}");
    let mut dice = Dice(seed);
    let env = Env::new("backup-kill");
    let store = env.text("store");
    let mut versions: Vec<(String, Tree)> = Vec::new();
    let mut total = [0; 4];
    for round in 0..5u64 {
        for i in 0..40 {
            if round == 0 || dice.next(4) == 0 {
                env.write(&format!("s/d{}/f{i}", i % 5), &data(seed ^ (round * 100 + i), dice.next(3_000_000) as usize));
            }
        }
        let tree = scan(&env.path("s"));
        let known = versions.clone();
        let mut n = 0;
        let args = json!({"store": store, "sources": [env.text("s")], "limit": 150_000_000});
        let (done, kills) = until_done(&env, "backup_run", &args, 500, &mut dice, &mut |p| {
            let (rows, end) = p.answer("backup_list", json!({"store": store}));
            // the first kills can come before there is a store. A kill after the end of the work leaves a version more
            if end["event"] == "error" {
                assert!(known.is_empty(), "{end}");
                return;
            }
            for (id, _) in &known {
                assert!(rows.iter().any(|r| r["version"] == json!(id) && r["damaged"] == false), "{id} is lost");
            }
            let (rows, end) = p.answer("backup_check", json!({"store": store}));
            // a kill between the record in the packs and the file of the version: all is good, and a repair can give the version of the killed run
            let killed = rows.iter().filter(|r| r["event"] == "row").all(|r| r["problem"] == "version" && !known.iter().any(|k| r["version"] == json!(k.0)));
            assert!(end["result"] == "ok" || end["result"] == "repair" && killed && end["versions_good"] == end["versions"], "{end} {rows:?}");
            n += 1;
            if let Some((id, tree)) = known.last().filter(|_| n % 3 == 0) {
                let to = env.text(&format!("r{round}-{n}"));
                assert_eq!(p.answer("backup_restore", json!({"store": store, "version": id, "to": to})).1["failed"], 0);
                assert!(&scan(&env.path(&format!("r{round}-{n}/s"))) == tree);
            }
        });
        assert_eq!((&done["complete"], &done["checked"]), (&json!(true), &json!(true)));
        total[0] += kills;
        // a run that ends leaves nothing to repair
        let (rows, end) = Program::start(&env).answer("backup_check", json!({"store": store}));
        assert_eq!(end["result"], "ok", "{end} {rows:?}");
        versions.push((done["version"].as_str().unwrap().into(), tree));
    }

    // a restore: no half file, and the next start removes the parts
    let (id, tree) = &versions[1];
    let args = json!({"store": store, "version": id, "to": env.text("o"), "conflict": "different", "limit": 150_000_000});
    let (done, kills) = until_done(&env, "backup_restore", &args, 400, &mut dice, &mut |p| {
        // the first request that uses the folder of the jobs cleans up
        p.answer("copy_jobs", json!({}));
        assert!(env.parts().is_empty(), "{:?}", env.parts());
        for (p, b) in scan(&env.path("o/s")) {
            assert!(tree[&p] == b, "{p}");
        }
    });
    assert_eq!((&done["failed"], &done["complete"]), (&json!(0), &json!(true)));
    assert!(&scan(&env.path("o/s")) == tree);
    total[1] = kills;

    // a prune: the versions that stay are good at each moment
    let gone = [versions[0].0.clone(), versions[2].0.clone()];
    versions.retain(|v| !gone.contains(&v.0));
    let good = |p: &mut Program| {
        let (rows, end) = p.answer("backup_check", json!({"store": store, "read": "all"}));
        assert_eq!(end["result"], "ok", "{end} {rows:?}");
        let (rows, _) = p.answer("backup_list", json!({"store": store}));
        for (id, _) in &versions {
            assert!(rows.iter().any(|r| r["version"] == json!(id)));
        }
    };
    let ids: Vec<Value> = {
        let mut p = Program::start(&env);
        // a kill between the last write and the answer leaves versions that no answer named
        let rows = p.answer("backup_list", json!({"store": store})).0;
        rows.iter().map(|r| r["version"].clone()).filter(|v| !versions.iter().any(|x| json!(x.0) == *v)).collect()
    };
    let start = Instant::now();
    loop {
        let mut p = Program::start(&env);
        let there: Vec<Value> = p.answer("backup_list", json!({"store": store})).0.iter().map(|r| r["version"].clone()).filter(|v| ids.contains(v)).collect();
        // with all versions away, a rule that keeps all still removes the blocks that nobody needs
        let args = if there.is_empty() { json!({"store": store, "keep": {"last": 1000}, "limit": 100_000_000}) } else { json!({"store": store, "versions": there, "limit": 100_000_000}) };
        p.send("backup_prune", args);
        let until = Instant::now() + Duration::from_millis(dice.next(400) * (1 + total[2] as u64 / 6));
        let mut end = None;
        while let Ok(e) = p.events.recv_timeout(until.saturating_duration_since(Instant::now())) {
            if e["event"] != "row" && e["event"] != "progress" {
                end = Some(e);
                break;
            }
        }
        if let Some(e) = end {
            assert_eq!(e["event"], "done", "{e}");
            break;
        }
        drop(p);
        total[2] += 1;
        good(&mut Program::start(&env));
        assert!(start.elapsed() < Duration::from_secs(150));
    }
    good(&mut Program::start(&env));

    // a repair of a store that lost all but the packs
    for f in ["versions", "index"] {
        for e in fs::read_dir(env.path(&format!("store/{f}"))).unwrap().flatten() {
            let mut m = e.metadata().unwrap().permissions();
            #[allow(clippy::permissions_set_readonly_false)]
            m.set_readonly(false);
            fs::set_permissions(e.path(), m).unwrap();
            fs::remove_file(e.path()).unwrap();
        }
    }
    total[3] = until_done(&env, "backup_repair", &json!({"store": store}), 120, &mut dice, &mut |_| {}).1;
    let mut p = Program::start(&env);
    good(&mut p);
    for (i, (id, tree)) in versions.iter().enumerate() {
        assert_eq!(p.answer("backup_restore", json!({"store": store, "version": id, "to": env.text(&format!("last{i}"))})).1["failed"], 0);
        assert!(&scan(&env.path(&format!("last{i}/s"))) == tree);
    }
    println!("kills: run {}, restore {}, prune {}, repair {}", total[0], total[1], total[2], total[3]);
}
