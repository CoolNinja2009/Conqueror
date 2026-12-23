//! Backups of files and folders with versions (`backup_...` of `ConquerorDisk copy`). The protocol is in docs/notes/disks-backup-protocol.md,
//! and the bytes of a store are in docs/notes/disks-backup-format.md.
//!
//! `format` has the bytes, `store` has the files of a store, `tree` has the lists of the folders. `run` makes a version with `add`. `browse`
//! reads, `restore` writes files of the user, and `care` checks, removes old versions and repairs.
mod add;
mod browse;
mod care;
mod cdc;
pub mod format;
mod restore;
mod run;
mod store;
mod tree;

use std::path::PathBuf;
use std::sync::{Arc, Mutex};
use std::time::Duration;

use zeroize::Zeroizing;

use crate::copy::meter::{Abort, Meter};
use crate::copy::Op;
use crate::job::Fail;

pub use restore::clean_up;

/// The store that a read opened last.
pub struct Opened {
    dir: PathBuf,
    password: Option<Zeroizing<String>>,
    reader: Arc<store::Reader>,
}

/// The progress of a run that has more than one thread.
struct Pace<'a> {
    meter: Mutex<Meter<'a>>,
}
impl Pace<'_> {
    /// Counts bytes that nobody had to read. The limit for the speed is not for them.
    fn pass(&self, n: u64) {
        add::hold(&self.meter).add(n);
    }
    /// Counts `n` bytes, and waits for the limit and while the word `pause` holds. The error is a stop.
    fn tick(&self, n: u64, phase: &'static str) -> Result<(), Fail> {
        loop {
            {
                let mut m = add::hold(&self.meter);
                match m.check() {
                    Err(Abort::Stop) => return Err(Fail::stopped()),
                    Err(Abort::Pause) => {
                        m.phase = "paused";
                        m.say(false);
                    }
                    Ok(()) => {
                        m.phase = phase;
                        m.add(n);
                        return if m.throttle(n) == Err(Abort::Stop) { Err(Fail::stopped()) } else { Ok(()) };
                    }
                }
            }
            std::thread::sleep(Duration::from_millis(50));
        }
    }
}

/// The function of an operation of the backups.
pub fn operation(name: &str) -> Option<Op> {
    Some(match name {
        "backup_run" => run::run,
        "backup_list" => browse::list,
        "backup_browse" => browse::browse,
        "backup_versions" => browse::versions,
        "backup_problems" => browse::problems,
        "backup_diff" => browse::diff,
        "backup_close" => browse::close,
        "backup_restore" => restore::run,
        "backup_check" => care::check,
        "backup_prune" => care::prune,
        "backup_repair" => care::repair,
        _ => return None,
    })
}
