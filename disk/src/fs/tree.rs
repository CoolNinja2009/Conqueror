//! The walk through the folders of a file system that gives the names in each folder (XFS, btrfs, HFS+, APFS).
//! All limits for a damaged or hostile folder structure are here: a folder is read one time, the depth, the path,
//! the number of entries, their extents and the bytes of all paths have a limit.
use std::collections::HashSet;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};

use super::*;

/// What names an item: the tree (a subvolume or a volume) and the number in it.
pub(crate) type Id = (u64, u64);

/// The note of a file system whose list misses items.
pub(crate) const MISSED: &str = "A part of the file system is damaged. Some files are not in the list.";

pub(crate) trait Folders {
    /// The names in a folder. A folder that is damaged gives what can be read, and sets `missed`.
    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail>;
    /// A walk did not give all items, because of damage or a limit.
    fn missed(&self) -> &AtomicBool;
    /// The item without its path, or None when it is damaged.
    fn item(&self, id: Id) -> Option<Entry>;
}

const DEPTH: usize = 256;
const ENTRIES: u64 = 1 << 22;
const EXTENTS: u64 = 1 << 23;
const PATHS: u64 = 1 << 29;

fn too_large() -> Fail {
    Fail::new("too_large", "This file system has too many files to read.")
}

/// Gives each item below `root` one time. `names`: a file with more than one name comes with each one.
pub(crate) fn walk(f: &dyn Folders, root: Id, what: Walk, names: bool, total: u64, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
    let miss = || f.missed().store(true, Relaxed);
    let mut folders = HashSet::from([root]);
    let mut files = HashSet::new();
    let mut stack = vec![(root, String::from("/"), 0usize, false)];
    let (mut count, mut extents, mut paths) = (0u64, 0u64, 0u64);
    while let Some((id, path, depth, system)) = stack.pop() {
        tick(count.min(total), total)?;
        for (name, child) in f.children(id)? {
            count += 1;
            if count > ENTRIES {
                return Err(too_large());
            }
            if count % 1024 == 0 {
                tick(count.min(total), total)?;
            }
            if name.is_empty() || name == "." || name == ".." {
                continue;
            }
            let Some(mut e) = f.item(child) else {
                miss();
                continue;
            };
            e.path = join(&path, &clean(name));
            e.system |= system;
            if e.system && !what.system {
                continue;
            }
            if e.path.len() > PATH_MOST {
                miss();
                continue;
            }
            paths += e.path.len() as u64;
            extents += e.extents.len() as u64;
            if paths > PATHS || extents > EXTENTS {
                return Err(too_large());
            }
            if e.folder {
                // the second name of a folder is damage: it would make a loop
                if !folders.insert(child) {
                    miss();
                    continue;
                }
                if depth < DEPTH {
                    stack.push((child, e.path.clone(), depth + 1, e.system));
                } else {
                    miss();
                }
            } else if !names && !files.insert(child) {
                continue;
            }
            visit(e)?;
        }
    }
    Ok(())
}
