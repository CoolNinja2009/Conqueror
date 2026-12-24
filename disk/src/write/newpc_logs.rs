//! The logs of a SYSTEM hive (SYSTEM.LOG1, SYSTEM.LOG2). The program replays no log: a dirty hive is refused (docs/notes/disks-write-protocol.md).
//! It only makes sure that an old log never applies to a changed hive.
use crate::hive;

pub const LOGS: [&str; 2] = ["SYSTEM.LOG1", "SYSTEM.LOG2"];

fn number(d: &[u8], at: usize) -> Option<u32> {
    d.get(at..at + 4).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
}

/// The highest sequence number of the entries of a log.
pub fn last_entry(log: &[u8]) -> Option<u32> {
    let (mut at, mut last) = (512usize, None);
    while log.get(at..at + 4) == Some(b"HvLE") {
        let (Some(size), Some(seq)) = (number(log, at + 4), number(log, at + 12)) else { break };
        if size < 512 || size % 512 != 0 {
            break;
        }
        last = last.max(Some(seq));
        at = at.saturating_add(size as usize);
    }
    last
}

/// Gives a changed hive a sequence number above all entries of the old logs, so that they can never apply to it.
pub fn pass(hive: &mut [u8], above: u32) {
    let next = number(hive, 4).unwrap_or(0).max(above).wrapping_add(1).to_le_bytes();
    hive[4..8].copy_from_slice(&next);
    hive[8..12].copy_from_slice(&next);
    let sum = hive::checksum(hive).to_le_bytes();
    hive[508..512].copy_from_slice(&sum);
}
