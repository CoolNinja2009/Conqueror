//! Discs in the place of a partition: ISO 9660 (with Joliet or Rock Ridge) and UDF, on a stick, an optical disc or a hard disk.
//! The readers of disc images in `crate::image` do the work. This file only gives them the form of a file system.
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use super::*;
use crate::image::iso::Disc;
use crate::image::udf;

/// `open` has no stop, so a list that needs more time than this waits for `walk`, which has one.
const PATIENCE: Duration = Duration::from_secs(2);

struct Files {
    disc: Disc,
    kind: Kind,
}

pub struct DiscFs {
    dev: Arc<dyn Dev>,
    /// The kind before the list is there.
    first: Kind,
    files: Mutex<Option<Arc<Files>>>,
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    // the first descriptor of ISO 9660 is at the sector 16, and its version is 1
    read_bytes(dev, 32768, 7).is_ok_and(|b| &b[1..7] == b"CD001\x01") || udf::is_there(dev)
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    open_within(dev, PATIENCE)
}

/// As `open`, with the time that the first read of the list can use.
pub fn open_within(dev: Arc<dyn Dev>, patience: Duration) -> Result<Box<dyn FileSystem>, Fail> {
    let first = if udf::is_there(&*dev) { Kind::Udf } else { Kind::Iso9660 };
    let f = DiscFs { dev, first, files: Mutex::new(None) };
    let start = Instant::now();
    match f.files(&mut || if start.elapsed() >= patience { Err(Fail::stopped()) } else { Ok(()) }) {
        Err(e) if e.code != "stopped" => Err(e),
        _ => Ok(Box::new(f)),
    }
}

impl DiscFs {
    fn known(&self) -> Option<Arc<Files>> {
        self.files.lock().unwrap_or_else(|p| p.into_inner()).clone()
    }

    /// The list of the disc. The first call reads it, and all others share it.
    fn files(&self, tick: &mut dyn FnMut() -> Result<(), Fail>) -> Result<Arc<Files>, Fail> {
        if let Some(f) = self.known() {
            return Ok(f);
        }
        let (disc, name) = udf::read_any(&*self.dev, tick)?;
        let made = Arc::new(Files { disc, kind: if name == "udf" { Kind::Udf } else { Kind::Iso9660 } });
        *self.files.lock().unwrap_or_else(|p| p.into_inner()) = Some(made.clone());
        Ok(made)
    }
}

impl FileSystem for DiscFs {
    fn kind(&self) -> Kind {
        self.known().map_or(self.first, |f| f.kind)
    }
    fn layout(&self) -> Layout {
        Layout { cluster_size: 2048, clusters: self.dev.size() / 2048, first: 0 }
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of a disc."))
    }
    fn walk(&self, _what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        let files = self.files(&mut || tick(0, 0))?;
        // the first entry is the top folder, which no walk gives
        let list = files.disc.entries.get(1..).unwrap_or_default();
        for (n, e) in list.iter().enumerate() {
            if n % 1024 == 0 {
                tick(n as u64, list.len() as u64)?;
            }
            visit(e.clone())?;
        }
        Ok(())
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        read_extents(&*self.dev, entry, offset, buf)
    }
    fn clean(&self) -> bool {
        false
    }
    /// Empty until the list is there.
    fn label(&self) -> String {
        self.known().map_or_else(String::new, |f| f.disc.label.clone())
    }
}
