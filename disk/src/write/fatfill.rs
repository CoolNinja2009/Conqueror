//! Files in a FAT32 file system: a new volume with a tree of files (`Tree`), and more files in the root folder of a volume that exists
//! (`add`). This file only makes bytes and places. The content of the files of a tree goes to the disk by its place.
use std::collections::{BTreeMap, HashSet};

use super::change::{no, Put, Stop};
use super::mkfat::Shape;
use crate::fs::{u16le, u32le};
use crate::job::Fail;
use crate::media::fat::Volume;
use crate::media::FAT_MOST;

/// The most entries of 32 bytes in a folder.
const MOST_ENTRIES: usize = 65_536;
const END: u32 = 0x0FFF_FFFF;

fn put(b: &mut [u8], at: usize, v: &[u8]) {
    b[at..at + v.len()].copy_from_slice(v);
}

/// Unix seconds as (date, time) of FAT.
fn date(t: Option<i64>) -> (u16, u16) {
    let Some(t) = t.filter(|t| (315_532_800..4_354_819_200).contains(t)) else { return (0x21, 0) };
    let (days, s) = (t.div_euclid(86_400), t.rem_euclid(86_400));
    // the date from the days after 0000-03-01, in eras of 400 years
    let z = days + 719_468;
    let (era, doe) = (z.div_euclid(146_097), z.rem_euclid(146_097));
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let (d, m) = (doy - (153 * mp + 2) / 5 + 1, if mp < 10 { mp + 3 } else { mp - 9 });
    let y = yoe + era * 400 + i64::from(m <= 2);
    (((y - 1980) << 9 | m << 5 | d) as u16, ((s / 3600) << 11 | ((s / 60) % 60) << 5 | ((s % 60) / 2)) as u16)
}

/// Why FAT does not take this name. None: it does.
fn bad_name(name: &str) -> bool {
    name.is_empty() || name.encode_utf16().count() > 255 || name.ends_with(['.', ' ']) || name.chars().any(|c| c < ' ' || "\"*/:<>?\\|\u{7f}\u{fffd}".contains(c))
}

/// The 8.3 name, and true when the long name is necessary too.
fn short(name: &str, taken: &HashSet<[u8; 11]>) -> Option<([u8; 11], bool)> {
    let code = |s: &str, most: usize| -> Vec<u8> {
        s.chars().filter(|c| !matches!(c, ' ' | '.')).map(|c| if c.is_ascii_alphanumeric() || "$%'-_@~`!(){}^#&".contains(c) { c.to_ascii_uppercase() as u8 } else { b'_' }).take(most).collect()
    };
    let (base, more) = match name.rsplit_once('.') {
        Some((b, m)) if !b.is_empty() => (b, m),
        _ => (name, ""),
    };
    let join = |b: &[u8], m: &[u8]| {
        let mut s = [b' '; 11];
        s[..b.len()].copy_from_slice(b);
        s[8..8 + m.len()].copy_from_slice(m);
        s
    };
    let (b, m) = (code(base, 8), code(more, 3));
    let whole = join(&b, &m);
    let plain = if m.is_empty() { String::from_utf8_lossy(&b).into_owned() } else { format!("{}.{}", String::from_utf8_lossy(&b), String::from_utf8_lossy(&m)) };
    if plain.eq_ignore_ascii_case(name) && !taken.contains(&whole) {
        return Some((whole, plain != name));
    }
    let hash = name.chars().fold(0u32, |h, c| h.wrapping_mul(31).wrapping_add(c as u32));
    (1..100_000u32).find_map(|n| {
        // as Windows: some short numbers, then a part of a hash
        let tail = if n < 5 { format!("~{n}") } else { format!("{:04X}~{}", hash.wrapping_add(n / 9) as u16, n % 9 + 1) };
        let keep = b.len().min(8 - tail.len());
        let s = join(&[&b[..keep], tail.as_bytes()].concat(), &m);
        (!taken.contains(&s)).then_some((s, true))
    })
}

struct Slot {
    attributes: u8,
    cluster: u32,
    size: u32,
    time: Option<i64>,
}

fn entry(name: &[u8; 11], s: &Slot) -> [u8; 32] {
    let mut e = [0; 32];
    let (d, t) = date(s.time);
    put(&mut e, 0, name);
    e[11] = s.attributes;
    put(&mut e, 14, &t.to_le_bytes());
    put(&mut e, 16, &d.to_le_bytes());
    put(&mut e, 18, &d.to_le_bytes());
    put(&mut e, 20, &((s.cluster >> 16) as u16).to_le_bytes());
    put(&mut e, 22, &t.to_le_bytes());
    put(&mut e, 24, &d.to_le_bytes());
    put(&mut e, 26, &(s.cluster as u16).to_le_bytes());
    put(&mut e, 28, &s.size.to_le_bytes());
    e
}

/// The entries of a long name, and the 8.3 entry behind them.
fn entries(name: &str, short: &[u8; 11], long: bool, s: &Slot) -> Vec<u8> {
    let mut out = Vec::new();
    if long {
        let sum = short.iter().fold(0u8, |s, c| s.rotate_right(1).wrapping_add(*c));
        let mut units: Vec<u16> = name.encode_utf16().collect();
        if units.len() % 13 != 0 {
            units.push(0);
            units.resize(units.len().next_multiple_of(13), 0xFFFF);
        }
        let count = units.len() / 13;
        for (i, part) in units.chunks_exact(13).enumerate().rev() {
            let mut e = [0u8; 32];
            e[0] = (i + 1) as u8 | if i + 1 == count { 0x40 } else { 0 };
            e[11] = 0x0F;
            e[13] = sum;
            for (k, u) in part.iter().enumerate() {
                let at = [1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30][k];
                put(&mut e, at, &u.to_le_bytes());
            }
            out.extend(e);
        }
    }
    out.extend(entry(short, s));
    out
}

pub struct File {
    pub path: String,
    pub size: u64,
    pub time: Option<i64>,
    /// The attributes of its entry: 0x20 for a usual file.
    pub attributes: u8,
}

enum Kid {
    /// The number of the file.
    File(usize),
    Folder(usize),
}
struct Folder {
    parent: usize,
    /// By the name in small letters: (name, 8.3 name, true for a long name, what it is).
    kids: BTreeMap<String, (String, [u8; 11], bool, Kid)>,
    taken: HashSet<[u8; 11]>,
    slots: usize,
    attributes: u8,
    time: Option<i64>,
}
impl Folder {
    fn new(parent: usize, slots: usize) -> Folder {
        Folder { parent, kids: BTreeMap::new(), taken: HashSet::new(), slots, attributes: 0x10, time: None }
    }
}

/// The folders and files of a new volume.
pub struct Tree {
    files: Vec<File>,
    folders: Vec<Folder>,
}

/// The bytes of a new volume, relative to its start. The content of the files is not in it.
pub struct Volume32 {
    pub boot: Vec<u8>,
    /// The other reserved sectors, the FATs and the folders.
    pub puts: Vec<Put>,
    /// The place of each file.
    pub at: Vec<u64>,
    pub used: u64,
}

impl Tree {
    /// `folders`: also the empty ones.
    pub fn new(files: Vec<File>, folders: &[String]) -> Result<Tree, Stop> {
        let mut t = Tree { files: Vec::new(), folders: vec![Folder::new(0, 0)] };
        // the short names of the start files must not depend on the order
        for f in folders {
            t.folder(f)?;
        }
        for (i, f) in files.iter().enumerate() {
            if f.size > FAT_MOST {
                return no("large_file", format!("{} is too large for FAT32.", f.path), "Write the image as it is, if it permits that.");
            }
            let (folder, name) = f.path.rsplit_once('/').unwrap_or(("", &f.path));
            let at = t.folder(folder)?;
            t.child(at, name, &f.path, Kid::File(i))?;
        }
        t.files = files;
        Ok(t)
    }

    fn folder(&mut self, path: &str) -> Result<usize, Stop> {
        let mut at = 0;
        for name in path.split('/').filter(|p| !p.is_empty()) {
            at = match self.folders[at].kids.get(&name.to_lowercase()) {
                Some((n, _, _, Kid::Folder(i))) if n == name => *i,
                Some(_) => return no("names", format!("Two names in {path} are the same for FAT32."), "Write the image as it is, if it permits that."),
                None => {
                    let i = self.folders.len();
                    self.child(at, name, path, Kid::Folder(i))?;
                    self.folders.push(Folder::new(at, 2));
                    i
                }
            };
        }
        Ok(at)
    }

    /// A file that the caller changed has another size.
    pub fn resize(&mut self, file: usize, size: u64) {
        self.files[file].size = size;
    }

    /// The attributes and the time of a folder of this tree.
    pub fn folder_facts(&mut self, path: &str, attributes: u8, time: Option<i64>) {
        if let Ok(i) = self.folder(path) {
            (self.folders[i].attributes, self.folders[i].time) = (attributes & 0x27 | 0x10, time);
        }
    }

    fn child(&mut self, folder: usize, name: &str, path: &str, kid: Kid) -> Result<(), Stop> {
        let fix = "Write the image as it is, if it permits that.";
        if bad_name(name) {
            return no("names", format!("FAT32 can't have the name {path}."), fix);
        }
        let f = &mut self.folders[folder];
        let Some((s, long)) = short(name, &f.taken) else { return no("names", format!("Too many names are like {path}."), fix) };
        f.taken.insert(s);
        f.slots += 1 + if long { name.encode_utf16().count().div_ceil(13) } else { 0 };
        if f.slots > MOST_ENTRIES - 2 {
            return no("names", format!("The folder of {path} has too many files for FAT32."), fix);
        }
        if f.kids.insert(name.to_lowercase(), (name.into(), s, long, kid)).is_some() {
            return no("names", format!("{path} has the same name as another file for FAT32."), fix);
        }
        Ok(())
    }

    /// The bytes of the clusters that this tree needs.
    pub fn space(&self, cluster: u64) -> u64 {
        let folders: u64 = self.folders.iter().map(|f| ((f.slots as u64 + 1) * 32).next_multiple_of(cluster)).sum();
        folders + self.files.iter().map(|f| f.size.next_multiple_of(cluster)).sum::<u64>()
    }

    pub fn fill(&self, s: &Shape, hidden: u64, serial: [u8; 4], label: Option<[u8; 11]>) -> Result<Volume32, Stop> {
        let cluster = s.per * s.sector;
        if self.space(cluster) > s.clusters * cluster {
            return no("size", format!("The disk is too small. The files need {} bytes.", self.space(cluster) + s.data()), "Choose a larger disk.");
        }
        let mut fat = vec![0x0FFF_FFF8u32, END];
        let mut chain = |bytes: u64| {
            let (first, n) = (fat.len() as u32, bytes.div_ceil(cluster) as u32);
            fat.extend((first + 1..first + n).chain([END].into_iter().take(n.min(1) as usize)));
            if n == 0 { 0 } else { first }
        };
        let folders: Vec<u32> = self.folders.iter().map(|f| chain((f.slots as u64 + 1) * 32)).collect();
        let files: Vec<u32> = self.files.iter().map(|f| chain(f.size)).collect();
        let place = |c: u32| if c < 2 { s.data() } else { s.data() + u64::from(c - 2) * cluster };

        let boot = s.boot(hidden, serial, label);
        let used = fat.len() as u64;
        let mut puts = s.reserved(&boot, s.clusters + 2 - used, used.min(s.clusters + 1));
        let mut bytes: Vec<u8> = fat.iter().flat_map(|v| v.to_le_bytes()).collect();
        bytes.resize(bytes.len().next_multiple_of(s.sector as usize), 0);
        for i in 0..2 {
            let at = (s.reserved + i * s.fat) * s.sector;
            puts.push(Put::new(at, bytes.clone()));
            puts.push(Put::zeros((at + bytes.len() as u64, s.fat * s.sector - bytes.len() as u64)));
        }
        for (i, f) in self.folders.iter().enumerate() {
            let mut b = Vec::new();
            let own = |cluster| Slot { attributes: 0x10, cluster, size: 0, time: None };
            if i == 0 {
                if let Some(l) = label {
                    b.extend(entry(&l, &Slot { attributes: 0x08, cluster: 0, size: 0, time: None }));
                }
            } else {
                b.extend(entry(b".          ", &own(folders[i])));
                // the root folder has the number 0 here
                b.extend(entry(b"..         ", &own(if f.parent == 0 { 0 } else { folders[f.parent] })));
            }
            for (name, short, long, kid) in f.kids.values() {
                let slot = match kid {
                    Kid::Folder(k) => Slot { attributes: self.folders[*k].attributes, time: self.folders[*k].time, ..own(folders[*k]) },
                    Kid::File(k) => Slot { attributes: self.files[*k].attributes & 0x27, cluster: files[*k], size: self.files[*k].size as u32, time: self.files[*k].time },
                };
                b.extend(entries(name, short, *long, &slot));
            }
            b.resize(((f.slots as u64 + 1) * 32).next_multiple_of(cluster) as usize, 0);
            puts.push(Put::new(place(folders[i]), b));
        }
        Ok(Volume32 { boot, puts, at: files.iter().map(|c| place(*c)).collect(), used: s.data() + (used - 2) * cluster })
    }
}

/// The writes that put files into the root folder of a volume. A file with the same name goes away. The places are those of the device.
pub fn add(v: &Volume, files: &[(String, Vec<u8>)], time: i64) -> Result<Vec<Put>, Fail> {
    let full = || Fail::new("no_space", "The start partition of the image has no space for the settings of the first start.");
    let sector = v.sector as usize;
    let first = v.start + v.reserved * v.sector;
    if v.bits == 12 || v.fat * v.sector > 64 << 20 {
        return Err(Fail::unsupported("Conqueror can't add files to the start partition of this image."));
    }
    let mut fat = crate::dev::read_bytes(&*v.dev, first, (v.fat * v.sector) as usize)?;
    let before = fat.clone();
    let wide = v.bits == 32;
    let get = |fat: &[u8], c: u32| if wide { u32le(fat, c as usize * 4) & END } else { u32::from(u16le(fat, c as usize * 2)) };
    let set = |fat: &mut [u8], c: u32, n: u32| match wide {
        true => {
            let keep = u32le(fat, c as usize * 4) & !END;
            put(fat, c as usize * 4, &(keep | n & END).to_le_bytes());
        }
        false => put(fat, c as usize * 2, &(n as u16).to_le_bytes()),
    };
    // the FAT can have fewer entries than the volume has clusters
    let most = (v.clusters + 2).min(fat.len() as u64 / if wide { 4 } else { 2 }) as u32;
    let mut next = 2;
    let mut free = |fat: &mut [u8], count: usize| -> Option<Vec<u32>> {
        let mut list = Vec::with_capacity(count);
        while list.len() < count && next < most {
            if get(fat, next) == 0 {
                list.push(next);
            }
            next += 1;
        }
        if list.len() < count {
            return None;
        }
        for (i, c) in list.iter().enumerate() {
            set(fat, *c, list.get(i + 1).copied().unwrap_or(END));
        }
        Some(list)
    };

    let mut root = v.folder(None)?;
    let old: Vec<Vec<u8>> = root.iter().map(|p| p.1.clone()).collect();
    // an entry that starts with 0 is the end of the folder. A new entry there must not show old bytes behind it
    let mut end = false;
    for e in root.iter_mut().flat_map(|p| p.1.chunks_mut(32)) {
        end |= e[0] == 0;
        if end {
            e.fill(0);
        }
    }
    let mut puts = Vec::new();
    for (name, text) in files {
        let list = v.list(None)?;
        if let Some(i) = list.iter().find(|i| i.name.eq_ignore_ascii_case(name)) {
            if i.folder {
                return Err(Fail::unsupported(format!("The start partition has a folder with the name {name}.")));
            }
            for c in v.chain(i.cluster, i.size.max(1))? {
                set(&mut fat, c, 0);
            }
            // the 8.3 entry and the long name in front of it
            let mut long = Vec::new();
            'old: for p in 0..root.len() {
                for at in (0..root[p].1.len()).step_by(32) {
                    let e = &root[p].1[at..at + 32];
                    if e[11] & 0x3F == 0x0F && e[0] != 0xE5 {
                        long.push((p, at));
                        continue;
                    }
                    if e[..11] == i.short && e[11] & 8 == 0 {
                        long.push((p, at));
                        for (p, at) in long {
                            root[p].1[at] = 0xE5;
                        }
                        break 'old;
                    }
                    long.clear();
                }
            }
        }
        let count = (text.len() as u64).div_ceil(v.cluster) as usize;
        let clusters = free(&mut fat, count).ok_or_else(full)?;
        for (c, part) in clusters.iter().zip(text.chunks(v.cluster as usize)) {
            let mut b = part.to_vec();
            b.resize(v.cluster as usize, 0);
            puts.push(Put::new(v.place(*c).ok_or_else(full)?, b));
        }
        let taken: HashSet<[u8; 11]> = root.iter().flat_map(|p| p.1.as_chunks::<32>().0).filter(|e| e[0] != 0 && e[0] != 0xE5 && e[11] & 0x3F != 0x0F).map(|e| e[..11].try_into().unwrap_or_default()).collect();
        let (s, long) = short(name, &taken).filter(|_| !bad_name(name)).ok_or_else(full)?;
        let new = entries(name, &s, long, &Slot { attributes: 0x20, cluster: clusters.first().copied().unwrap_or(0), size: text.len() as u32, time: Some(time) });
        let want = new.len() / 32;
        let slots = |root: &[(u64, Vec<u8>)]| -> Option<Vec<(usize, usize)>> {
            let mut run = Vec::new();
            for (p, piece) in root.iter().enumerate() {
                for at in (0..piece.1.len()).step_by(32) {
                    if matches!(piece.1[at], 0 | 0xE5) {
                        run.push((p, at));
                        if run.len() == want {
                            return Some(run);
                        }
                    } else {
                        run.clear();
                    }
                }
            }
            None
        };
        let run = match slots(&root) {
            Some(r) => r,
            None if v.root_entries == 0 => {
                // the chain in memory can be longer than the one on the disk
                let mut end = v.root_cluster;
                if !(2..most).contains(&end) {
                    return Err(full());
                }
                let mut steps = 0;
                while (2..most).contains(&get(&fat, end)) {
                    end = get(&fat, end);
                    steps += 1;
                    if steps > most {
                        return Err(Fail::new("damaged", "The start partition of the image is damaged."));
                    }
                }
                let c = free(&mut fat, 1).ok_or_else(full)?[0];
                set(&mut fat, end, c);
                root.push((v.place(c).ok_or_else(full)?, vec![0; v.cluster as usize]));
                slots(&root).ok_or_else(full)?
            }
            None => return Err(full()),
        };
        for ((p, at), e) in run.into_iter().zip(new.as_chunks::<32>().0) {
            root[p].1[at..at + 32].copy_from_slice(e);
        }
    }
    for (i, (at, data)) in root.into_iter().enumerate() {
        if old.get(i) != Some(&data) {
            puts.push(Put::new(at, data));
        }
    }
    for (i, (a, b)) in fat.chunks(sector).zip(before.chunks(sector)).enumerate().filter(|(_, (a, b))| a != b) {
        debug_assert!(b.len() == a.len());
        for n in 0..v.fats {
            puts.push(Put::new(first + n * v.fat * v.sector + (i * sector) as u64, a.to_vec()));
        }
    }
    if wide && v.info > 0 && v.info < v.reserved {
        let at = v.start + v.info * v.sector;
        let mut b = crate::dev::read_bytes(&*v.dev, at, sector)?;
        if u32le(&b, 0) == 0x4161_5252 && u32le(&b, 484) == 0x6141_7272 {
            let count = (2..most).filter(|c| get(&fat, *c) == 0).count() as u32;
            put(&mut b, 488, &count.to_le_bytes());
            put(&mut b, 492, &2u32.to_le_bytes());
            puts.push(Put::new(at, b));
        }
    }
    Ok(puts)
}
