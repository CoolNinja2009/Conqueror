//! A disk that gets full at a random byte. The room is a value of the whole program, so this test has a file of its own.
#![cfg(feature = "devtools")]
mod chain_common;
mod common;
mod image_common;

use std::sync::atomic::Ordering;

use chain_common::*;
use conqueror_disk::image::fault::ROOM;
use image_common::*;
use serde_json::json;

#[test]
fn a_full_disk_leaves_the_chain_as_it_was() {
    let mut c = chain(71, 4, 9, None);
    c.disk[3 * MIB..5 * MIB].iter_mut().enumerate().for_each(|(i, b)| *b = ((i * i) >> 7) as u8);
    let make = c.args("new.cqimg", Some("g4.cqimg"), 0);
    let join = json!({"image": c.image("g4.cqimg"), "target": {"path": c.t.path("new.cqimg"), "part_size": 1 << 20}});
    let folder = c.t.0.to_string_lossy().into_owned();
    let digest = ask("image_prune_plan", json!({"folder": folder, "keep": {"last": 2}})).done()["plan"].clone();
    let prune = json!({"folder": folder, "keep": {"last": 2}, "plan": digest});
    let before = files_of(&c.t);
    let mut rng = Rng(5);
    for (op, args) in [("image_make", &make), ("image_join", &join), ("image_prune", &prune)] {
        ROOM.store(1 << 40, Ordering::Relaxed);
        if op != "image_prune" {
            ask(op, args.clone()).done();
            c.t.names().iter().filter(|n| n.starts_with("new")).for_each(|n| std::fs::remove_file(c.t.path(n)).unwrap());
        }
        let need = if op == "image_prune" { 1 << 20 } else { (1 << 40) - ROOM.load(Ordering::Relaxed) };
        for i in 0..30 {
            ROOM.store(if i == 0 { need - 1 } else { rng.below(need) }, Ordering::Relaxed);
            assert_eq!(ask(op, args.clone()).code(), "no_space", "{op}");
            assert!(files_of(&c.t) == before, "{op} {:?}", c.t.names());
        }
    }
    ROOM.store(u64::MAX, Ordering::Relaxed);
    c.all_good();
    ask("image_prune", prune).done();
    c.made.drain(..3);
    c.all_good();
}
