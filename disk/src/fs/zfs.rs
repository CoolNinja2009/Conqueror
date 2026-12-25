//! ZFS pools on one device, or on a mirror when this device has a full copy. It reads versions 1 to 28 and the version 5000 with its
//! features, in both byte orders. It compares the checksum of each block, and tries the other copies of a block after an error.
//!
//! The datasets are folders, as in the tree of their names: the first dataset of the pool is the top folder. ZFS makes an empty
//! folder where it mounts a dataset, so the dataset takes the place of an empty folder with its name. If a file or a folder with
//! content has the name, the dataset gets a number, for example "home (2)".
//!
//! The reader does not show snapshots and volumes (zvol). It does not show encrypted datasets, and datasets with a checksum that it
//! does not know (Skein and Edon-R): a note tells the user. It cannot read RAID-Z, dRAID and pools on more than one device.
//! It does not read the intent log. If the newest state of the pool is damaged, it reads an older one, with a note.
use std::collections::{HashMap, HashSet};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;

mod codec;
mod pool;
use codec::{packed_list, List, Look};
use pool::{Block, Bp, Dnode, Objects, Pool, State};

/// The features that a reader must know, and that this one does. They change nothing here, or the code has them.
const KNOWN: &[&str] = &[
    "org.illumos:lz4_compress",
    "com.joyent:multi_vdev_crash_dump",
    "com.delphix:hole_birth",
    "com.delphix:extensible_dataset",
    "com.delphix:embedded_data",
    "org.open-zfs:large_blocks",
    "org.zfsonlinux:large_dnode",
    "org.illumos:sha512",
    "org.illumos:skein",
    "org.illumos:edonr",
    "com.delphix:redaction_bookmarks",
    "com.delphix:redacted_datasets",
    "com.delphix:redaction_list_spill",
    "com.delphix:bookmark_written",
    "com.datto:bookmark_v2",
    "com.datto:encryption",
    "org.freebsd:zstd_compress",
    "com.delphix:head_errlog",
    "org.openzfs:blake3",
    "com.klarasystems:vdev_zaps_v2",
    "com.klarasystems:dynamic_gang_header",
    "org.zfsonlinux:longname",
];
/// The types of objects.
const DSL_DIR: u8 = 12;
const DSL_DATASET: u8 = 16;
const ZNODE: u8 = 17;
const FILE: u8 = 19;
const FOLDER: u8 = 20;
const SA: u8 = 44;
const DATASETS: usize = 1 << 16;
/// The most extents of one file, the most blocks that one file gives extents for, and the most extents of one walk. A file above
/// them has no extents: a reader of the content does not need them.
const FILE_EXTENTS: usize = 1 << 16;
const FILE_BLOCKS: u64 = 1 << 18;
const ALL_EXTENTS: u64 = 1 << 21;

/// The attributes of files in new datasets: the layouts tell which attribute is where.
struct Attributes {
    /// The length of each attribute. 0: each file has its own length.
    widths: HashMap<u16, u16>,
    layouts: HashMap<u16, Vec<u16>>,
    /// Mode, size, and the times of access, change and creation.
    wanted: [Option<u16>; 5],
}

struct Files {
    objects: Objects,
    top: u64,
    attributes: Option<Attributes>,
}

struct Dataset {
    name: String,
    children: Vec<u64>,
    /// None: the dataset is only the parent of other datasets that can be read.
    files: Option<Files>,
}

#[derive(Default)]
struct Hidden {
    encrypted: bool,
    unknown: Option<Fail>,
    damaged: bool,
    volumes: bool,
    log: bool,
}

pub struct Zfs {
    pool: Pool,
    layout: Layout,
    top: u64,
    /// The datasets by the number of their object in the pool.
    datasets: HashMap<u64, Dataset>,
    note: Option<&'static str>,
    extents: AtomicU64,
    missed: AtomicBool,
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    pool::looks_like(dev)
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    let (label, states) = pool::read_labels(&*dev)?;
    match label.number("state") {
        Some(3) => return Err(Fail::unsupported("This device is a spare device of a ZFS pool. It has no files.")),
        Some(4) => return Err(Fail::unsupported("This device is a cache of a ZFS pool. It has no files.")),
        _ => {}
    }
    let vdev = label.lists("vdev_tree").first().ok_or_else(|| damaged("the label of ZFS has no device"))?;
    simple(vdev, 0)?;
    if vdev.number("is_log") == Some(1) {
        return Err(Fail::unsupported("This device has only the log of a ZFS pool. It has no files."));
    }
    for (name, _) in label.lists("features_for_read").iter().flatten() {
        known(name)?;
    }
    let mut fail = damaged("no state of the ZFS pool is correct");
    for (n, state) in states.iter().take(32).enumerate() {
        match Zfs::at(dev.clone(), &label, vdev, state) {
            Ok(mut fs) => {
                if n > 0 {
                    fs.note = Some("The newest state of this ZFS pool is damaged. The list shows an older state, without the last changes.");
                } else if fs.note.is_none() && label.number("state") == Some(2) {
                    fs.note = Some("Someone destroyed this ZFS pool. Conqueror shows the files that were in it.");
                }
                return Ok(Box::new(fs));
            }
            // an older state helps only when a block is wrong
            Err(e) if e.code == "unsupported" || e.code == "too_large" => return Err(e),
            Err(e) if n == 0 => fail = e,
            Err(_) => {}
        }
    }
    Err(fail)
}

/// One device, or a mirror of devices.
fn simple(vdev: &List, depth: u32) -> Result<(), Fail> {
    match vdev.text("type") {
        "disk" | "file" => Ok(()),
        "mirror" | "replacing" | "spare" if depth < 4 => vdev.lists("children").iter().try_for_each(|c| simple(c, depth + 1)),
        "raidz" | "draid" => Err(Fail::unsupported("This ZFS pool uses RAID-Z. Conqueror can only read a pool on one device or on a mirror.")),
        _ => Err(Fail::unsupported("This ZFS pool has a kind of device that Conqueror does not know.")),
    }
}

fn known(feature: &str) -> Result<(), Fail> {
    if KNOWN.contains(&feature) {
        Ok(())
    } else if feature == "com.delphix:device_removal" {
        Err(Fail::unsupported("Someone removed a device from this ZFS pool. Conqueror cannot read a pool after that."))
    } else {
        Err(Fail::unsupported("This ZFS pool uses a feature that Conqueror does not know."))
    }
}

/// The tables with one number for each name.
fn numbers(pool: &Pool, table: &Dnode) -> Result<(HashMap<String, u64>, bool), Fail> {
    let mut out = HashMap::new();
    let whole = table.names(pool, &mut |name, width, value| {
        if width == 8 && value.len() == 8 {
            out.insert(String::from_utf8_lossy(name).into_owned(), u64be(value, 0));
        }
    })?;
    Ok((out, whole))
}

impl Zfs {
    fn at(dev: Arc<dyn Dev>, label: &List, vdev: &List, state: &State) -> Result<Zfs, Fail> {
        let shift = vdev.number("ashift").filter(|s| (9..=16).contains(s)).ok_or_else(|| damaged("the label of ZFS is wrong"))? as u32;
        let id = vdev.number("id").unwrap_or(0);
        let mut pool = Pool::new(dev, label.text("name").to_string(), id, shift, state)?;
        let top = Objects::open(&pool, &state.root)?;
        let (mut names, mut salt) = (HashMap::new(), None);
        let whole = top.object(&pool, 1)?.names(&pool, &mut |name, width, value| {
            match name {
                b"org.illumos:checksum_salt" if width == 1 => salt = value.try_into().ok(),
                _ if width == 8 && value.len() == 8 => _ = names.insert(name.to_vec(), u64be(value, 0)),
                _ => {}
            }
        })?;
        let find = |name: &str| names.get(name.as_bytes()).copied();
        if !whole {
            return Err(damaged("the first table of the ZFS pool is wrong"));
        }
        pool.salt = salt;
        if let Some(n) = find("features_for_read") {
            let (features, whole) = numbers(&pool, &top.object(&pool, n)?)?;
            if !whole {
                return Err(damaged("the features of the ZFS pool are wrong"));
            }
            features.iter().filter(|f| *f.1 != 0).try_for_each(|f| known(f.0))?;
        }
        if label.number("vdev_children") != Some(1) {
            alone(&pool, &top, find("config"), id)?;
        }
        let first = find("root_dataset").ok_or_else(|| damaged("the ZFS pool has no first dataset"))?;
        let cluster = 1u64 << shift;
        let layout = Layout { cluster_size: cluster, clusters: pool.dev.size() / cluster, first: 0 };
        let mut fs = Zfs { pool, layout, top: first, datasets: HashMap::new(), note: None, extents: AtomicU64::new(0), missed: AtomicBool::new(false) };
        let hidden = fs.find_datasets(&top)?;
        fs.missed.store(hidden.damaged, Relaxed);
        if fs.datasets.is_empty() {
            return Err(match hidden.unknown {
                _ if hidden.damaged => damaged("no dataset of the ZFS pool can be read"),
                Some(e) => e,
                None if hidden.encrypted => Fail::unsupported("The datasets of this ZFS pool are encrypted. Conqueror cannot read them."),
                None if hidden.volumes => Fail::unsupported("This ZFS pool has only volumes and no files."),
                None => damaged("no dataset of the ZFS pool can be read"),
            });
        }
        fs.note = match (hidden.encrypted, hidden.unknown.is_some(), hidden.log) {
            (false, false, false) => None,
            (true, false, false) => Some("Conqueror does not show the encrypted datasets of this pool."),
            (false, true, false) => Some("Conqueror does not show some datasets of this pool, because it does not know their format."),
            (true, true, false) => Some("Conqueror does not show the encrypted datasets of this pool, and datasets with a format that it does not know."),
            (false, false, true) => Some("Conqueror does not read the log of ZFS. Files that changed just before a crash can be old."),
            (_, _, true) => Some("Conqueror does not show some datasets of this pool, and it does not read the log of ZFS. Files that changed just before a crash can be old."),
        };
        Ok(fs)
    }

    /// Finds all datasets below the first one, and keeps those that can be read, with their parents.
    fn find_datasets(&mut self, top: &Objects) -> Result<Hidden, Fail> {
        let mut hidden = Hidden::default();
        let mut stack = vec![(self.top, String::new())];
        let mut order = Vec::new();
        while let Some((number, name)) = stack.pop() {
            if order.len() >= DATASETS {
                return Err(Fail::new("too_large", "This ZFS pool has too many datasets to read."));
            }
            // a second place of a dataset is damage: it would make a loop
            let folder = top.object(&self.pool, number).ok().filter(|d| d.bonus_kind == DSL_DIR && !self.datasets.contains_key(&number));
            let Some(folder) = folder else {
                hidden.damaged = true;
                continue;
            };
            let mut children = Vec::new();
            let table = folder.bonus.n64(32);
            if table != 0 {
                match top.object(&self.pool, table).and_then(|t| numbers(&self.pool, &t)) {
                    Ok((names, whole)) => {
                        hidden.damaged |= !whole;
                        children = names.into_iter().filter(|(n, _)| !n.is_empty() && !n.starts_with(['$', '%'])).collect();
                        children.sort();
                    }
                    Err(_) => hidden.damaged = true,
                }
            }
            let files = match self.dataset(top, folder.bonus.n64(8), &mut hidden) {
                Ok(f) => f,
                Err(e) => {
                    if e.code == "unsupported" {
                        hidden.unknown = Some(e);
                    } else {
                        hidden.damaged = true;
                    }
                    None
                }
            };
            order.push(number);
            self.datasets.insert(number, Dataset { name: clean(name), children: children.iter().map(|c| c.1).collect(), files });
            stack.extend(children.into_iter().map(|(name, number)| (number, name)));
        }
        // the children come after their parent
        for number in order.into_iter().rev() {
            let Some(mut d) = self.datasets.remove(&number) else { continue };
            d.children.retain(|c| self.datasets.contains_key(c));
            if d.files.is_some() || !d.children.is_empty() {
                self.datasets.insert(number, d);
            }
        }
        Ok(hidden)
    }

    /// The file system of a dataset. None: the reader does not show it, and `hidden` tells why.
    fn dataset(&self, top: &Objects, number: u64, hidden: &mut Hidden) -> Result<Option<Files>, Fail> {
        let pool = &self.pool;
        let d = top.object(pool, number)?;
        let bp = Bp::at(&d.bonus, 128);
        // the flag 1: a transfer of this dataset did not end
        if d.bonus_kind != DSL_DATASET || d.bonus.data.len() < 256 || d.bonus.n64(120) & 1 != 0 || bp.hole() {
            return Err(damaged("a dataset is not complete"));
        }
        if bp.encrypted() {
            hidden.encrypted = true;
            return Ok(None);
        }
        let objects = Objects::open(pool, &bp)?;
        match objects.kind() {
            2 => {}
            3 => {
                hidden.volumes = true;
                return Ok(None);
            }
            _ => return Err(damaged("a dataset has an unknown type")),
        }
        let (names, _) = numbers(pool, &objects.object(pool, 1)?)?;
        if names.get("VERSION").is_some_and(|v| *v > 5) {
            return Err(Fail::unsupported("The file system in this ZFS pool has a version that Conqueror does not know."));
        }
        let first = *names.get("ROOT").ok_or_else(|| damaged("a dataset has no top folder"))?;
        let attributes = match names.get("SA_ATTRS") {
            Some(n) if *n != 0 => Some(attributes(pool, &objects, *n)?),
            _ => None,
        };
        hidden.log |= pool.log_waits(&objects.head, 512);
        Ok(Some(Files { objects, top: first, attributes }))
    }

    fn files(&self, dataset: u64) -> Option<&Files> {
        self.datasets.get(&dataset)?.files.as_ref()
    }

    /// Mode, size, and the times of access, change and creation.
    fn values(&self, files: &Files, d: &Dnode) -> Option<[u64; 5]> {
        if d.bonus_kind == ZNODE {
            return (d.bonus.data.len() >= 264).then(|| [72, 80, 0, 16, 48].map(|at| d.bonus.n64(at)));
        }
        let a = files.attributes.as_ref().filter(|_| d.bonus_kind == SA)?;
        let mut out = [None; 5];
        a.read(&d.bonus.data, &mut out)?;
        if let Some(bp) = d.spill.filter(|bp| !bp.hole() && out.contains(&None)) {
            a.read(&self.pool.meta(&bp).ok()?.data, &mut out)?;
        }
        out[4] = out[4].or(Some(0));
        out.iter().copied().collect::<Option<Vec<u64>>>()?.try_into().ok()
    }

    /// The places of the content, for the map of a file. `read_file` does not use them.
    fn extents(&self, d: &Dnode, e: &mut Entry) {
        let mut blocks = 0u64;
        let mut away = false;
        let budget = ALL_EXTENTS.saturating_sub(self.extents.load(Relaxed));
        let end = d.blocks(&self.pool, &mut |n, bp| {
            blocks += 1;
            if blocks > FILE_BLOCKS || e.extents.len() >= FILE_EXTENTS || e.extents.len() as u64 >= budget {
                return Err(Fail::new("too_large", ""));
            }
            if bp.level() > 0 {
                return Ok(());
            }
            e.compressed |= bp.compressed();
            // content in the pointer, or in more than one place, is not an extent
            if bp.embedded() || bp.gang() {
                e.resident = true;
                return Ok(());
            }
            match self.pool.place(bp) {
                Some(at) => push(&mut e.extents, n.saturating_mul(d.block), Some(at), bp.stored(), false),
                None => away = true,
            }
            Ok(())
        });
        match end {
            Err(x) if x.code == "too_large" => {
                e.extents = Vec::new();
                e.resident = true;
            }
            Err(_) => e.broken = true,
            Ok(()) => e.broken = away,
        }
        self.extents.fetch_add(e.extents.len() as u64, Relaxed);
    }

    fn empty(&self, files: &Files, number: u64) -> bool {
        let mut count = 0;
        let whole = files.objects.object(&self.pool, number).ok().filter(|d| d.kind == FOLDER).and_then(|d| d.names(&self.pool, &mut |_, _, _| count += 1).ok());
        whole == Some(true) && count == 0
    }

    fn walk_all(&self, what: Walk, names: bool, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.extents.store(0, Relaxed);
        tree::walk(self, self.start(self.top), what, names, 0, tick, visit)
    }

    /// The top folder of a dataset. The number 0 stands for a dataset that is only the parent of others.
    fn start(&self, dataset: u64) -> Id {
        (dataset, self.files(dataset).map_or(0, |f| f.top))
    }
}

/// All devices of the pool are in its configuration. The other ones can only be a log or places without a device.
fn alone(pool: &Pool, top: &Objects, config: Option<u64>, id: u64) -> Result<(), Fail> {
    let bad = || damaged("the configuration of the ZFS pool is wrong");
    let d = top.object(pool, config.ok_or_else(bad)?)?;
    let size = d.bonus.n64(0);
    if !(4..=16 << 20).contains(&size) {
        return Err(bad());
    }
    let mut b = vec![0; size as usize];
    d.read(pool, 0, &mut b)?;
    let list = packed_list(&b).ok_or_else(bad)?;
    let root = list.lists("vdev_tree").first().ok_or_else(bad)?;
    for v in root.lists("children") {
        let other = v.number("id") != Some(id) && !matches!(v.text("type"), "hole" | "missing") && v.number("is_log") != Some(1);
        if other && v.text("alloc_bias") == "special" {
            return Err(Fail::unsupported("A part of this ZFS pool is on a special device. Conqueror can only read a pool on one device or on a mirror."));
        }
        if other && v.text("alloc_bias") != "dedup" {
            return Err(pool::elsewhere());
        }
    }
    Ok(())
}

fn attributes(pool: &Pool, objects: &Objects, number: u64) -> Result<Attributes, Fail> {
    let bad = || damaged("the attributes of a dataset are wrong");
    let (names, _) = numbers(pool, &objects.object(pool, number)?)?;
    let open = |name: &str| objects.object(pool, *names.get(name).ok_or_else(bad)?);
    let (registry, whole) = numbers(pool, &open("REGISTRY")?)?;
    let mut layouts = HashMap::new();
    let good = open("LAYOUTS")?.names(pool, &mut |name, width, value| {
        if let (2, Some(n)) = (width, std::str::from_utf8(name).ok().and_then(|n| n.parse().ok())) {
            layouts.insert(n, value.as_chunks::<2>().0.iter().map(|v| u16::from_be_bytes(*v)).collect());
        }
    })?;
    if !whole || !good {
        return Err(bad());
    }
    Ok(Attributes {
        widths: registry.values().map(|v| (*v as u16, (v >> 24) as u16)).collect(),
        layouts,
        wanted: ["ZPL_MODE", "ZPL_SIZE", "ZPL_ATIME", "ZPL_MTIME", "ZPL_CRTIME"].map(|n| registry.get(n).map(|v| *v as u16)),
    })
}

impl Attributes {
    /// Reads the attributes in one area. The signature tells the byte order: ZFS does not change it with the block around it.
    fn read(&self, data: &[u8], out: &mut [Option<u64>; 5]) -> Option<()> {
        const MAGIC: u32 = 0x2F_505A;
        let big = match (u32le(data, 0), u32be(data, 0)) {
            (MAGIC, _) => false,
            (_, MAGIC) => true,
            _ => return None,
        };
        let b = Block { data: data.to_vec(), big };
        let info = b.n16(4);
        let layout = self.layouts.get(&(info & 0x3ff).max(1))?;
        let (mut at, mut own) = (usize::from(info >> 10) * 8, 0);
        for a in layout {
            let mut n = usize::from(*self.widths.get(a)?);
            if n == 0 {
                n = usize::from(b.n16(6 + own * 2));
                own += 1;
            }
            if at + n > data.len() {
                return None;
            }
            if let Some(i) = self.wanted.iter().position(|w| *w == Some(*a)).filter(|_| n >= 8) {
                out[i] = Some(b.n64(at));
            }
            at += n.next_multiple_of(8);
        }
        Some(())
    }
}

impl Folders for Zfs {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let mut out: Vec<(String, Id)> = Vec::new();
        let Some(dataset) = self.datasets.get(&folder.0) else { return Ok(out) };
        if let Some(files) = dataset.files.as_ref().filter(|_| folder.1 != 0) {
            let d = files.objects.object(&self.pool, folder.1).ok().filter(|d| d.kind == FOLDER);
            let whole = d.map(|d| {
                d.names(&self.pool, &mut |name, width, value| {
                    if width == 8 && value.len() >= 8 {
                        // the upper bits have the type
                        out.push((clean(String::from_utf8_lossy(name).into_owned()), (folder.0, u64be(value, 0) & ((1 << 48) - 1))));
                    }
                })
            });
            match whole {
                Some(Ok(true)) => {}
                Some(Err(e)) if e.code == "too_large" => return Err(e),
                _ => self.missed.store(true, Relaxed),
            }
        }
        if folder != self.start(folder.0) || dataset.children.is_empty() {
            return Ok(out);
        }
        let mut names: HashMap<String, usize> = out.iter().enumerate().map(|(i, o)| (o.0.clone(), i)).collect();
        for child in &dataset.children {
            let Some(d) = self.datasets.get(child) else { continue };
            let mut name = d.name.clone();
            if let Some(i) = names.get(&name).copied() {
                if out[i].1 .0 == folder.0 && dataset.files.as_ref().is_some_and(|f| self.empty(f, out[i].1 .1)) {
                    out[i].1 = self.start(*child);
                    continue;
                }
                name = (2..).map(|n| format!("{} ({n})", d.name)).find(|n| !names.contains_key(n)).unwrap_or(name);
            }
            names.insert(name.clone(), out.len());
            out.push((name, self.start(*child)));
        }
        Ok(out)
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let mut e = Entry { id: id.1, mark: id.0, ..Default::default() };
        if id.1 == 0 {
            (e.folder, e.attributes) = (true, 0o40755);
            return self.datasets.contains_key(&id.0).then_some(e);
        }
        let files = self.files(id.0)?;
        let d = files.objects.object(&self.pool, id.1).ok()?;
        let [mode, size, accessed, modified, created] = self.values(files, &d)?;
        let kind = mode & 0xf000;
        e.attributes = mode as u32;
        e.accessed = Some(accessed as i64);
        e.modified = Some(modified as i64);
        e.created = Some(created as i64).filter(|t| *t != 0);
        e.folder = kind == 0x4000;
        e.link = kind == 0xa000;
        e.other = !matches!(kind, 0x4000 | 0x8000 | 0xa000);
        if e.folder != (d.kind == FOLDER) || !matches!(d.kind, FILE | FOLDER) {
            return None;
        }
        if kind == 0x8000 {
            e.size = size.min(1 << 62);
            e.valid = e.size;
            self.extents(&d, &mut e);
        }
        Some(e)
    }
}

impl FileSystem for Zfs {
    fn kind(&self) -> Kind {
        Kind::Zfs
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of ZFS."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.walk_all(what, false, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.walk_all(Walk::default(), true, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        // zeros in the place of a missing block would look like the content
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        if offset >= entry.size || buf.is_empty() {
            return Ok(0);
        }
        let files = self.files(entry.mark).ok_or_else(|| damaged("the dataset of the file is not there"))?;
        let d = files.objects.object(&self.pool, entry.id)?;
        if d.kind != FILE {
            return Err(damaged("the object of the file is wrong"));
        }
        let n = (entry.size - offset).min(buf.len() as u64) as usize;
        d.read(&self.pool, offset, &mut buf[..n])?;
        Ok(n)
    }
    fn clean(&self) -> bool {
        false
    }
    fn note(&self) -> Option<&'static str> {
        if self.missed.load(Relaxed) { Some(tree::MISSED) } else { self.note }
    }
    fn label(&self) -> String {
        clean(self.pool.name.clone())
    }
}
