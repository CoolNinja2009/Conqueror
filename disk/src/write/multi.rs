//! `media_multi`: a stick with several systems. Each disc image gets its own FAT32 partition with its files, and a system that can keep changes
//! gets an ext4 partition for them. The first partition is small and has a menu.
//!
//! Conqueror ships no start program. The menu uses the signed shim and GRUB of one of the disc images, so the stick works with Secure Boot.
//! That GRUB reads our `grub.cfg` from its own prefix, and starts the usual start file of the partition that the user selects. It finds a
//! partition by its serial number. Each system then starts as if it was alone on the stick.
//!
//! The serial numbers come from the request and not from random numbers, so the plan knows each byte of each file.
use std::collections::HashSet;
use std::ops::Range;
use std::path::PathBuf;
use std::sync::Arc;

use serde_json::Value;
use sha2::{Digest, Sha256};

use super::change::{guid_of, new_guid, no, Out1, Put, Random, Stage, Stop, MIB};
use super::fatfill::{File, Tree};
use super::media::{self, casper_label, disc_names, files_of, full_file, has_label, needs_label, rehash, sum_of, wipe, Body, From, Item, NewFat, Spot, LISTS};
use super::request::{list, number, object};
use super::run::Control;
use super::tables::{Entry, Gpt};
use super::{mkext4, mkfat};
use crate::dev::Dev;
use crate::fs::read_extents;
use crate::image::iso::Disc;
use crate::job::Fail;
use crate::media::grub::{self, Core, ARCHS};
use crate::media::stream::Stream;
use crate::media::{Boot, Info, Persist};

/// The most systems on a stick.
pub const MOST: usize = 8;
/// A start file above this size is not one.
const MOST_START: u64 = 32 * MIB;
/// Free space on the partition of a system, for a system that writes there.
const SLACK: u64 = 8 * MIB;
/// More than each disk has. The sums with a larger number do not fit in 64 bits.
const MOST_PERSIST: u64 = 1 << 50;
const EFI: &str = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b";
const OTHER_FILE: &str = "Remove one of the files.";

/// One file of the request.
#[derive(Clone)]
pub(super) struct One {
    pub file: PathBuf,
    sha256: Option<String>,
    /// The bytes for changes. 0: none.
    persist: u64,
}

/// One FAT32 partition of the stick.
pub(super) struct Vol {
    pub tree: Tree,
    pub items: Range<usize>,
    label: [u8; 11],
    serial: [u8; 4],
    /// What the user reads.
    name: String,
    menu: bool,
    persist: Option<Space>,
}

/// The ext4 partition for the changes of a system.
struct Space {
    label: String,
    size: u64,
    kind: Persist,
}

pub(super) fn parse(v: &Value) -> Result<Vec<One>, Fail> {
    let items = list(v, "items", MOST)?;
    if items.is_empty() {
        return Err(Fail::protocol("The request has no file."));
    }
    items
        .iter()
        .map(|i| {
            let o = object(i, "an item", &["file", "sha256", "persist"])?;
            let given = |k: &str| o.get(k).filter(|v| !v.is_null());
            Ok(One { file: full_file(&i["file"])?, sha256: sum_of(given("sha256"))?, persist: given("persist").map_or(Ok(0), |p| number(p, "persist"))?.min(MOST_PERSIST) })
        })
        .collect()
}

/// A serial number as GRUB and Linux write it.
fn uuid(s: [u8; 4]) -> String {
    format!("{:02X}{:02X}-{:02X}{:02X}", s[3], s[2], s[1], s[0])
}

/// A name for the menu and for a partition. It comes from a file, so only plain characters stay.
fn plain(name: &str) -> String {
    let t: String = name.chars().map(|c| if c.is_ascii_alphanumeric() || " ._()+-".contains(c) { c } else { ' ' }).collect();
    t.split_whitespace().collect::<Vec<_>>().join(" ").chars().take(36).collect::<String>().trim().to_string()
}

/// A FAT32 name that no other volume of the stick has.
fn free_label(from: &str, taken: &HashSet<[u8; 11]>) -> [u8; 11] {
    let base: String = from.chars().filter(|c| c.is_ascii_alphanumeric() || " _-".contains(*c)).take(11).collect();
    let base = if base.trim().is_empty() { "SYSTEM".to_string() } else { base.trim().to_string() };
    let tries = std::iter::once(base.clone()).chain((2..100).map(|n| format!("{}{n}", base.chars().take(9).collect::<String>())));
    tries.filter_map(|t| mkfat::label(&t)).find(|l| !taken.contains(l)).unwrap_or(*b"SYSTEM     ")
}

/// What changes in the start entries of one system.
#[derive(Default)]
struct Patch {
    /// The disc name goes away, and the serial number of the partition comes in its place.
    names: Vec<String>,
    uuid: String,
    /// Words for the lines that start the kernel of the live system.
    words: String,
    kind: Option<Persist>,
}
impl Patch {
    /// True for a line that starts the kernel of the live system. The other lines are a memory test or an installer.
    fn live(&self, line: &str) -> bool {
        let first = line.split_whitespace().next().unwrap_or_default();
        matches!(first, "linux" | "linuxefi") && match self.kind {
            Some(Persist::Casper) => line.contains("/casper/") || line.contains("boot=casper"),
            Some(Persist::Debian) => line.contains("boot=live"),
            None => false,
        }
    }

    /// The new text, and the count of the kernel lines that have the words. None: no change.
    fn apply(&self, text: &str) -> Option<(String, usize)> {
        let mut lines = 0;
        let new: String = text
            .split_inclusive('\n')
            .map(|line| {
                let mut l = line.to_string();
                for n in &self.names {
                    l = replace_name(&l, n, &self.uuid);
                }
                if !self.words.is_empty() && self.live(&l) {
                    if let Some(at) = after_kernel(&l) {
                        l.insert_str(at, &format!(" {}", self.words));
                        lines += 1;
                    }
                }
                l
            })
            .collect();
        (new != text).then_some((new, lines))
    }
}

/// The place behind the path of the kernel: words there are for the live system, and not for the one that it installs.
fn after_kernel(line: &str) -> Option<usize> {
    let start = line.len() - line.trim_start().len();
    let word = start + line[start..].find([' ', '\t'])?;
    let path = word + (line[word..].len() - line[word..].trim_start_matches([' ', '\t']).len());
    let end = path + line[path..].find(char::is_whitespace).unwrap_or(line.len() - path);
    (end > path && !line[path..end].contains(['"', '\'', '\\'])).then_some(end)
}

/// Puts the serial number in the place of the name of the disc, only in the forms that dracut, anaconda and GRUB know with both.
fn replace_name(line: &str, name: &str, uuid: &str) -> String {
    let mut l = line.to_string();
    let search = l.trim_start().starts_with("search ");
    let mut forms = vec![
        (format!("root=live:CDLABEL={name}"), format!("root=live:/dev/disk/by-uuid/{uuid}")),
        (format!("root=live:LABEL={name}"), format!("root=live:/dev/disk/by-uuid/{uuid}")),
        (format!("=hd:LABEL={name}"), format!("=hd:UUID={uuid}")),
    ];
    if search {
        for word in ["--label", "-l"] {
            for q in ["'", "\"", ""] {
                forms.push((format!(" {word} {q}{name}{q}"), format!(" --fs-uuid {uuid}")));
            }
        }
    }
    for (from, to) in forms {
        let mut at = 0;
        while let Some(n) = l[at..].find(&from).map(|n| n + at) {
            let end = n + from.len();
            // "Fedora-41" is not "Fedora-41-x"
            if l[end..].chars().next().is_none_or(|c| c.is_whitespace() || matches!(c, ':' | '\'' | '"')) {
                l.replace_range(n..end, &to);
                at = n + to.len();
            } else {
                at = end;
            }
        }
    }
    l
}

fn lower(e: &crate::fs::Entry) -> String {
    e.path.to_ascii_lowercase()
}

fn read_small(dev: &dyn Dev, e: &crate::fs::Entry, most: u64) -> Option<Vec<u8>> {
    if e.folder || e.link || e.size == 0 || e.size > most {
        return None;
    }
    let mut b = vec![0; e.size as usize];
    read_extents(dev, e, 0, &mut b).ok().filter(|n| *n == b.len()).map(|_| b)
}

/// The files of a disc with changes: (path, new bytes). None: the words of the patch are on no line, or the name of the disc stays somewhere.
fn patched(dev: &dyn Dev, disc: &Disc, p: &Patch, control: &Control) -> Result<Option<Vec<(String, Vec<u8>)>>, Fail> {
    // a signature of a start entry: a changed file does not start
    if disc.entries.iter().any(|e| lower(e).ends_with(".cfg.sig")) {
        return Ok(None);
    }
    let mut lists: Vec<(String, Vec<u8>, bool)> = disc.entries.iter().filter(|e| LISTS.contains(&lower(e).as_str())).filter_map(|e| Some((e.path.clone(), read_small(dev, e, 16 * MIB)?, false))).collect();
    let mut out = Vec::new();
    let mut lines = 0;
    for e in disc.entries.iter().filter(|e| (lower(e).ends_with(".cfg") || lower(e).ends_with(".conf")) && !["/isolinux/", "/syslinux/"].iter().any(|f| lower(e).starts_with(f))) {
        // a disc can have a million small files, and the user can stop the read of them
        control.go()?;
        let Some(before) = read_small(dev, e, MIB) else { continue };
        let Ok(text) = std::str::from_utf8(&before) else {
            // the bytes stay, and the name of the disc must not be in them
            if has_label(&String::from_utf8_lossy(&before), &p.names) { return Ok(None) } else { continue }
        };
        let new = p.apply(text);
        if has_label(new.as_ref().map_or(text, |n| &n.0), &p.names) {
            return Ok(None);
        }
        let Some((new, n)) = new else { continue };
        lines += n;
        for (_, l, changed) in &mut lists {
            *changed |= rehash(l, &e.path, &before, new.as_bytes());
        }
        out.push((e.path.clone(), new.into_bytes()));
    }
    if !p.words.is_empty() && lines == 0 {
        return Ok(None);
    }
    out.extend(lists.into_iter().filter(|l| l.2).map(|l| (l.0, l.1)));
    Ok(Some(out))
}

/// A shim and a GRUB of one disc.
struct Starter {
    arch: usize,
    /// The generations of shim and GRUB: a PC can refuse old ones.
    rank: (u32, u32),
    core: Core,
    /// (name, bytes)
    files: Vec<(String, Vec<u8>)>,
    from: String,
}

fn starter(dev: &dyn Dev, disc: &Disc, arch: usize, name: &str) -> Option<Starter> {
    let (machine, first, second, keys, _) = ARCHS[arch];
    let get = |n: &str| crate::media::find(disc, &format!("/efi/boot/{n}")).and_then(|e| read_small(dev, e, MOST_START));
    let (shim, grub) = (get(first)?, get(second)?);
    let signed = crate::media::signed(shim.len() as u64, &|at, len| shim.get(at as usize..(at + len) as usize).map(<[u8]>::to_vec));
    let core = grub::read(&grub, machine)?;
    if !signed || !grub::is_shim(&shim, machine, second) || !grub::has_signature(&grub) || !core.fits() {
        return None;
    }
    let rank = (grub::generation(&shim, machine, "shim"), grub::generation(&grub, machine, "grub"));
    let mut files = vec![(first.to_ascii_uppercase(), shim), (second.to_string(), grub)];
    files.extend(get(keys).map(|b| (keys.to_string(), b)));
    Some(Starter { arch, rank, core, files, from: name.to_string() })
}

/// Our configuration for GRUB. `systems`: (name, serial number, the start file for each machine).
fn config(systems: &[(String, String, [Option<String>; 2])]) -> String {
    let mut t = String::from("# The start menu of this stick. Conqueror made it.\nset timeout=30\nset default=0\n");
    for (i, (.., name)) in ARCHS.iter().enumerate() {
        t += &format!("if [ \"$grub_cpu\" = \"{name}\" ]; then\n");
        for (name, uuid, start) in systems {
            let Some(path) = &start[i] else { continue };
            t += &format!("  menuentry \"{name}\" {{\n    if search --no-floppy --fs-uuid --set=root {uuid}; then\n      chainloader {path}\n    else\n      echo \"This system isn't on the stick anymore.\"\n      sleep 5\n    fi\n  }}\n");
        }
        t += "fi\n";
    }
    t
}

/// A path whose folders have the names that other paths have already: FAT32 knows no difference between large and small letters.
fn same_case(path: &str, have: &[File]) -> String {
    let mut out = String::new();
    for part in path.split('/').filter(|p| !p.is_empty()) {
        let next = format!("{out}/{part}");
        out = have.iter().filter_map(|f| f.path.get(..next.len()).filter(|p| p.eq_ignore_ascii_case(&next) && f.path[next.len()..].starts_with('/'))).next().map_or(next.clone(), str::to_string);
    }
    out
}

/// Reads all files and decides what each partition gets. `seed`: the request, for the serial numbers.
pub(super) fn prepare(wanted: &[One], split: (u64, u64), seed: &str, control: &Control) -> Result<From, Stop> {
    struct Read {
        info: Info,
        name: String,
    }
    let mut subs: Vec<(From, Read)> = Vec::new();
    for (n, one) in wanted.iter().enumerate() {
        control.go()?;
        let file = one.file.file_name().unwrap_or_default().to_string_lossy().into_owned();
        if wanted[..n].iter().any(|o| o.file == one.file) {
            return no("twice", format!("{file} is in the list two times."), OTHER_FILE);
        }
        let mut stream = Stream::open(&one.file)?;
        let info = crate::media::info(&stream, &mut || control.go())?;
        if let Some(e) = &info.fault {
            return Err(e.clone().into());
        }
        if info.is_disc && info.disc.is_none() {
            return no("packed", format!("Conqueror can't read the files in {file}, because it is packed."), "Unpack the file first.");
        }
        if info.disc.is_none() {
            return no("not_disc", format!("{file} isn't a disc image. A stick with several systems takes only ISO files."), OTHER_FILE);
        }
        let size = stream.size(&mut |_| control.go())?;
        let windows = info.kind == "windows";
        if windows && subs.iter().any(|s| s.1.info.kind == "windows") {
            return no("two_windows", "The stick can have only one Windows. With two, the setup of Windows can take the files of the other one.", OTHER_FILE);
        }
        let mut name = plain(&if windows || info.name.contains(&info.version) { info.name.clone() } else { format!("{} {}", info.name, info.version) });
        if name.is_empty() {
            name = plain(&file);
        }
        if subs.iter().any(|s| s.1.name == name) {
            name = format!("{} ({})", name.chars().take(32).collect::<String>().trim_end(), n + 1);
        }
        let mut f = From::new(stream, info.clone(), size);
        files_of(windows, None, split, &mut f, control)?;
        subs.push((f, Read { info, name }));
    }

    // the numbers of the partitions
    let mut serials: Vec<[u8; 4]> = Vec::new();
    for i in 0..=wanted.len() {
        let of = |more: u32| -> [u8; 4] { Sha256::digest(format!("{seed} {i} {more}").as_bytes())[..4].try_into().unwrap_or_default() };
        let own = (0..1000).map(of).find(|s| *s != [0; 4] && !serials.contains(s)).ok_or_else(|| Fail::new("engine", "No serial number is free."))?;
        serials.push(own);
    }

    let count = |k: Persist| subs.iter().filter(|s| s.1.info.persist == Some(k)).count();
    let live = [count(Persist::Casper), count(Persist::Debian)];
    let mut out: Option<From> = None;
    let mut taken: HashSet<[u8; 11]> = HashSet::from([*b"START MENU "]);
    let mut starters: Vec<Starter> = Vec::new();
    let mut systems = Vec::new();
    let mut unsigned: Vec<String> = Vec::new();
    let (mut casper, mut debian) = (false, 0);
    for (n, (mut f, r)) in subs.into_iter().enumerate() {
        control.go()?;
        let (Some(dev), Some(disc)) = (f.dev.clone(), f.info.disc.clone()) else { return Err(Fail::new("engine", "The plan has no disc.").into()) };
        let serial = serials[n + 1];
        let own = disc.label.trim().to_string();
        let mut p = Patch { uuid: uuid(serial), kind: r.info.persist, ..Default::default() };

        // the name of the partition
        let exact = mkfat::label(&own).filter(|l| String::from_utf8_lossy(l).trim_end() == own && !taken.contains(l));
        let needs = needs_label(&*dev, &disc);
        let label = match exact {
            Some(l) if needs => l,
            _ => free_label(if own.is_empty() { &r.name } else { &own }, &taken),
        };
        taken.insert(label);
        if needs && String::from_utf8_lossy(&label).trim_end() != own {
            p.names = disc_names(&own).to_vec();
        }

        // the changes of a live system
        let mut persist = None;
        let mut words = Vec::new();
        if wanted[n].persist > 0 {
            match r.info.persist {
                Some(Persist::Casper) if casper => return no("persist_twice", format!("Only one system of the Ubuntu family on a stick can keep changes. {} would use the space of the other one.", r.name), "Choose no space for changes for one of them."),
                Some(Persist::Casper) => {
                    casper = true;
                    words.push("persistent".to_string());
                    persist = Some(Space { label: casper_label(&r.info).into(), size: wanted[n].persist, kind: Persist::Casper });
                }
                Some(Persist::Debian) => {
                    debian += 1;
                    words.push("persistence".to_string());
                    let label = if debian == 1 { "persistence".to_string() } else { format!("persist-{debian}") };
                    if debian > 1 {
                        words.push(format!("persistence-label={label}"));
                    }
                    persist = Some(Space { label, size: wanted[n].persist, kind: Persist::Debian });
                }
                None => return no("persist", format!("{} can't keep changes on a stick with several systems.", r.name), "Choose no space for changes for this system."),
            }
        }
        // each live system takes the files of its own partition. Ubuntu knows them by a number on the disc
        let alone = match r.info.persist {
            Some(Persist::Casper) => live[0] == 1 || disc.entries.iter().any(|e| lower(e).starts_with("/.disk/casper-uuid")),
            Some(Persist::Debian) => live[1] == 1,
            None => true,
        };
        if !alone {
            words.push(format!("live-media=/dev/disk/by-uuid/{}", p.uuid));
        }
        p.words = words.join(" ");
        let changes = if p.names.is_empty() && p.words.is_empty() { Vec::new() } else {
            match patched(&*dev, &disc, &p, control)? {
                Some(c) => c,
                None if !p.names.is_empty() => return no("label", format!("The start files of {} look for a disc with the name {own}, and Conqueror can't change this.", r.name), "Make a stick with this file only."),
                None if !alone => return no("same_kind", format!("{} and another system on the stick look for the same files, and Conqueror can't tell this one where its files are.", r.name), OTHER_FILE),
                None => return no("persist", format!("Conqueror can't add the word for changes to the start entries of {}.", r.name), "Choose no space for changes for this system."),
            }
        };

        // the menu
        let mut start = [None, None];
        for (arch, (_, first, ..)) in ARCHS.iter().enumerate() {
            start[arch] = crate::media::find(&disc, &format!("/efi/boot/{first}")).map(|e| e.path.clone()).filter(|p| p.bytes().all(|c| c.is_ascii_alphanumeric() || b"/._-".contains(&c)));
            starters.extend(starter(&*dev, &disc, arch, &r.name));
        }
        if start.iter().all(Option::is_none) {
            return no("no_uefi", format!("{} has no start file for a PC with 64 bits.", r.name), OTHER_FILE);
        }
        if !r.info.by_files.as_ref().is_some_and(|b| b.secure) {
            unsigned.push(r.name.clone());
        }
        systems.push((r.name.clone(), uuid(serial), start));

        // into the list for the disks
        let mut tree = f.tree.take().ok_or_else(|| Fail::new("engine", "The plan has no files."))?;
        for (path, bytes) in changes {
            let i = f.items.iter().position(|i| i.path == path).ok_or_else(|| Fail::new("engine", "A changed file isn't on the disc."))?;
            tree.resize(i, bytes.len() as u64);
            f.items[i].size = bytes.len() as u64;
            f.items[i].body = Body::Bytes(Arc::new(bytes));
        }
        let to = match &mut out {
            Some(o) => o,
            None => {
                let mut own = f.info.clone();
                (own.name, own.kind) = ("Several systems".into(), "multi");
                out.insert(From::new(Stream::open(&wanted[0].file)?, own, 0))
            }
        };
        let base = to.items.len();
        to.items.append(&mut f.items);
        if let Some(mut s) = f.set.take() {
            s.items = s.items.start + base..s.items.end + base;
            to.set = Some(s);
        }
        // each system starts with UEFI only: one note for all of them is enough
        to.notes.extend(f.notes.drain(..).filter(|n| n.0 != "bios").map(|n| (n.0, n.1, format!("{}: {}", r.name, n.2), n.3)));
        if let Some(s) = &persist {
            to.notes.push(("persist_word", "ok", format!("{} keeps its changes in its own space.", r.name), ""));
            debug_assert!(!s.label.is_empty());
        }
        to.size += f.size;
        to.more.push((f.stream, wanted[n].sha256.clone()));
        to.vols.push(Vol { tree, items: base..to.items.len(), label, serial, name: r.name, menu: false, persist });
    }
    let mut out = out.ok_or_else(|| Fail::new("engine", "The plan has no files."))?;
    out.dev = None;

    // for each machine, the newest pair of all discs
    let mut best: Vec<Starter> = Vec::new();
    for arch in 0..ARCHS.len() {
        let mut own: Vec<Starter> = Vec::new();
        for i in (0..starters.len()).rev().filter(|i| starters[*i].arch == arch).collect::<Vec<_>>() {
            own.push(starters.remove(i));
        }
        own.sort_by_key(|s| s.rank);
        best.extend(own.pop());
    }
    let missing: Vec<&str> = systems.iter().filter(|s| !best.iter().any(|b| s.2[b.arch].is_some())).map(|s| s.0.as_str()).collect();
    if best.is_empty() || !missing.is_empty() {
        out.notes.push(("menu", "warn", "The stick gets no start menu of its own, because none of the files has a signed shim and GRUB that Conqueror can use. Each system starts from the start menu of the PC.".into(), "Add an ISO file of Ubuntu or Debian to get a menu."));
        best.clear();
    } else {
        let from: Vec<&str> = best.iter().map(|b| b.from.as_str()).collect();
        out.notes.push(("menu", "ok", format!("The stick shows a menu with {} systems. The start program comes from {}.", systems.len(), from.join(" and ")), ""));
        out.vols.insert(0, Vol { tree: Tree::new(Vec::new(), &[])?, items: 0..0, label: *b"START MENU ", serial: serials[0], name: "Start menu".into(), menu: true, persist: None });
        let first = out.items.len();
        let mut files: Vec<File> = Vec::new();
        let mut add = |path: &str, bytes: Arc<Vec<u8>>| {
            let path = same_case(path, &files);
            if files.iter().any(|f: &File| f.path.eq_ignore_ascii_case(&path)) {
                return;
            }
            files.push(File { path: path.clone(), size: bytes.len() as u64, time: None, attributes: 0x20 });
            out.items.push(Item { path, size: bytes.len() as u64, body: Body::Bytes(bytes) });
        };
        let text = Arc::new(config(&systems).into_bytes());
        for b in &mut best {
            for (name, bytes) in b.files.drain(..) {
                add(&format!("/EFI/BOOT/{name}"), Arc::new(bytes));
            }
        }
        for folder in best.iter().map(|b| b.core.prefix.as_str()).chain(["/boot/grub", "/EFI/BOOT"]) {
            add(&format!("{folder}/grub.cfg"), text.clone());
        }
        out.vols[0].tree = Tree::new(files, &[])?;
        out.vols[0].items = first..out.items.len();
    }
    if !unsigned.is_empty() {
        out.notes.push(("secure", "warn", format!("No signature of Microsoft: {}.", unsigned.join(", ")), "Turn off Secure Boot to start these systems."));
    }
    out.notes.push(("bios", "warn", "The stick starts PCs with UEFI. It doesn't start old PCs that have only BIOS.".into(), ""));
    let boot = Boot { uefi: true, bios: false, secure: unsigned.is_empty(), reasons: Vec::new() };
    (out.info.boot, out.info.by_files, out.info.hybrid) = (boot.clone(), Some(boot), false);
    Ok(out)
}

/// The length of a partition for these files.
fn length_of(tree: &Tree, sector: u64) -> Result<u64, Stop> {
    let mut length = mkfat::smallest(sector, 0).max((tree.space(sector) + SLACK).next_multiple_of(MIB));
    for _ in 0..64 {
        let s = mkfat::shape(sector, length, 0)?;
        let need = tree.space(s.per * sector) + s.data() + SLACK;
        if need <= length {
            return Ok(length);
        }
        length = need.next_multiple_of(MIB);
    }
    no("size", "The files don't fit in a FAT32 partition.", OTHER_FILE)
}

/// The writes for one disk: the partitions one after the other, each with its file system. The boot sectors and the table go last.
pub(super) fn place(f: &From, size: u64, sector: u64, random: &mut Random) -> Result<Spot, Stop> {
    let mut spot = Spot { at: vec![0; f.items.len()], pads: vec![0; f.items.len()], ..Default::default() };
    let mut at = MIB;
    let mut entries: Vec<Entry> = Vec::new();
    let mut boots = Vec::new();
    let mut puts = Vec::new();
    let mut heads = Vec::new();
    let total: u64 = f.items.iter().map(|i| i.size).sum();
    spot.steps.push(("wipe", 0, 0, size));
    // the last MiB has the copy of the GPT
    let end = (size - MIB) / MIB * MIB;
    let mut fits = true;
    for v in &f.vols {
        let length = length_of(&v.tree, sector)?;
        let n = entries.len() as u32 + 1;
        fits &= at + length <= end;
        if fits {
            let shape = mkfat::shape(sector, length, 0)?;
            let new = v.tree.fill(&shape, at / sector, v.serial, Some(v.label))?;
            let cluster = shape.per * sector;
            for (k, i) in v.items.clone().enumerate() {
                spot.at[i] = at + new.at[k];
                spot.pads[i] = f.items[i].size.next_multiple_of(cluster) - f.items[i].size;
            }
            puts.extend(new.puts.into_iter().map(|p| Put { at: p.at + at, data: p.data }));
            boots.push(Put::new(at, new.boot.clone()));
            heads.extend([(at, MIB), (at + length - MIB, MIB)]);
            spot.fats.push(NewFat { start: at, length, boot: new.boot, items: v.items.clone() });
            spot.parts.push(Out1 { number: n, start: at, length, min: length, fs: Some("fat32"), fs_size: shape.volume() });
        }
        let kind = if v.menu { EFI } else { media::DATA };
        entries.push(Entry { n, start: at, length, type_guid: guid_of(kind).unwrap_or_default(), guid: new_guid(random)?, name: v.name.clone(), ..Default::default() });
        spot.steps.push(("partition", n, at, length));
        at += length;
    }
    spot.after.push(Stage { puts, stop: true, forget: false });
    spot.steps.push(("files", 0, MIB, total));
    spot.steps.push(("check", 0, MIB, total));
    for p in f.vols.iter().filter_map(|v| v.persist.as_ref()) {
        let length = p.size.next_multiple_of(MIB);
        if length < mkext4::LEAST {
            return no("size", format!("The space for changes needs at least {} bytes.", mkext4::LEAST), "Choose more space for changes.");
        }
        let n = entries.len() as u32 + 1;
        fits &= at + length <= end;
        if fits {
            let (uuid, hash_seed) = (new_guid(random)?, new_guid(random)?);
            let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs()) as u32;
            let file = (p.kind == Persist::Debian).then_some(mkext4::Small { name: "persistence.conf", text: b"/ union\n" });
            let puts = mkext4::make(length, &mkext4::Wanted { label: &p.label, uuid, hash_seed, now, file })?;
            heads.extend([(at, MIB), (at + length - MIB, MIB)]);
            spot.after.push(Stage { puts: puts.into_iter().map(|p| Put { at: p.at + at, data: p.data }).collect(), stop: true, forget: false });
            spot.parts.push(Out1 { number: n, start: at, length, min: length, fs: Some("ext4"), fs_size: length });
        }
        entries.push(Entry { n, start: at, length, type_guid: guid_of(media::LINUX).unwrap_or_default(), guid: new_guid(random)?, name: p.label.clone(), ..Default::default() });
        spot.steps.push(("persist", n, at, length));
        at += length;
    }
    if !fits {
        return no("size", format!("The disk is too small. These systems need {} bytes.", at + MIB), "Choose a larger disk, or fewer systems.");
    }
    let lists = Gpt::list_sectors(128, 128, sector);
    let g = Gpt { disk_guid: new_guid(random)?, count: 128, size: 128, first: 2 + lists, last: size / sector - lists - 2, entries };
    spot.last = vec![Stage::of(boots)];
    spot.last.extend(g.new_disk(size, sector, &[]).into_iter().map(|s| Stage::of(s.into_iter().map(|(at, b)| Put::new(at, b)).collect())));
    spot.steps.push(("table", 0, 0, MIB));
    spot.wipe = wipe(size, heads);
    spot.min = at + MIB;
    Ok(spot)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn words_for_a_live_system() {
        let p = Patch { words: "persistent".into(), kind: Some(Persist::Casper), ..Default::default() };
        let text = "menuentry \"Try\" {\n\tlinux\t/casper/vmlinuz  --- quiet splash\n\tinitrd /casper/initrd\n}\nlinux /boot/memtest\n# linux /casper/x\nlinux \"/casper/a b\"\n";
        let (new, n) = p.apply(text).unwrap();
        assert!(n == 1 && new.contains("\tlinux\t/casper/vmlinuz persistent  --- quiet splash\n"), "{new}");
        assert_eq!(new.len(), text.len() + " persistent".len());
        let p = Patch { words: "persistence".into(), kind: Some(Persist::Debian), ..Default::default() };
        assert_eq!(p.apply("  linux /live/vmlinuz boot=live\n").unwrap().0, "  linux /live/vmlinuz persistence boot=live\n");
        assert!(p.apply("linux /d-i/vmlinuz vga=788\n").is_none() && p.apply("linux").is_none() && p.apply("").is_none());
    }

    #[test]
    fn a_name_becomes_a_number() {
        let p = Patch { names: disc_names("Fedora-WS-41").to_vec(), uuid: "12AB-34CD".into(), ..Default::default() };
        for (from, to) in [
            ("linux /v root=live:CDLABEL=Fedora-WS-41 rd.live.image\n", "linux /v root=live:/dev/disk/by-uuid/12AB-34CD rd.live.image\n"),
            ("linux /v inst.stage2=hd:LABEL=Fedora-WS-41:/x", "linux /v inst.stage2=hd:UUID=12AB-34CD:/x"),
            ("search --no-floppy --set=root -l 'Fedora-WS-41'\n", "search --no-floppy --set=root --fs-uuid 12AB-34CD\n"),
            ("search --set=root --label Fedora-WS-41", "search --set=root --fs-uuid 12AB-34CD"),
        ] {
            assert_eq!(p.apply(from).unwrap().0, to);
        }
        // another disc, and a form that nobody knows
        for same in ["linux /v root=live:CDLABEL=Fedora-WS-41-x\n", "linux /v foo=LABEL=Fedora-WS-41\n"] {
            assert!(p.apply(same).is_none() && has_label(same, &p.names), "{same}");
        }
    }

    #[test]
    fn a_name_can_t_leave_the_menu() {
        assert_eq!(plain("a\"} $x `y`\\\n{b} \u{e4}"), "a x y b");
        assert_eq!(uuid([0xCD, 0x34, 0xAB, 0x12]), "12AB-34CD");
        let t = config(&[("One".into(), "12AB-34CD".into(), [Some("/EFI/BOOT/BOOTX64.EFI".into()), None])]);
        assert_eq!(t.matches("menuentry").count(), 1);
        assert_eq!(t.matches('{').count(), t.matches('}').count());
        let have = [File { path: "/EFI/BOOT/a".into(), size: 0, time: None, attributes: 0 }];
        assert_eq!(same_case("/efi/boot/grub.cfg", &have), "/EFI/BOOT/grub.cfg");
        assert_eq!(same_case("/efi/debian/grub.cfg", &have), "/EFI/debian/grub.cfg");
    }
}
