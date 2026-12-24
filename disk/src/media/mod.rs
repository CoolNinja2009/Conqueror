//! Start media: what a file is (Windows, Linux, Raspberry Pi), and if a disk can start a PC. The operations `media_info` and `media_check`.
//! It only reads. `write/media.rs` makes the sticks and uses the same answers for its plan.
use std::path::{Path, PathBuf};
use std::sync::Arc;

use serde_json::{json, Value};

use crate::dev::{read_bytes, Dev};
use crate::fs::{u16le, u32le, Entry};
use crate::image::iso::Disc;
use crate::image::udf;
use crate::job::{Fail, Job};
use crate::table::{self, Style};

pub mod fat;
pub mod grub;
pub mod stream;
pub mod unpack;
pub mod wim;

use stream::{Start, Stream};

/// The largest file of FAT32.
pub const FAT_MOST: u64 = u32::MAX as u64;
/// The parts of a packed image that the analysis reads, one after the other until it knows enough.
const HEADS: [u64; 3] = [64 << 20, 256 << 20, 640 << 20];

/// If a PC can start from a disk or an image.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Boot {
    pub uefi: bool,
    pub bios: bool,
    /// The start file has a signature of Microsoft. The signature itself is not checked.
    pub secure: bool,
    pub reasons: Vec<String>,
}
impl Boot {
    pub fn json(&self) -> Value {
        json!({"uefi": self.uefi, "bios": self.bios, "secure": self.secure, "reasons": self.reasons})
    }
}

/// The names of the Microsoft certificates that a PC with Secure Boot knows.
const SIGNERS: [&[u8]; 4] = [b"Microsoft Corporation UEFI CA 2011", b"Microsoft UEFI CA 2023", b"Microsoft Windows Production PCA 2011", b"Windows UEFI CA 2023"];

/// True when the EFI program has a signature with a certificate of Microsoft. `read`: (offset, length).
pub(crate) fn signed(size: u64, read: &dyn Fn(u64, u64) -> Option<Vec<u8>>) -> bool {
    let find = || {
        let head = read(0, size.min(4096)).filter(|h| h.starts_with(b"MZ"))?;
        let pe = u32le(&head, 60) as usize;
        head.get(pe..pe + 4).filter(|p| *p == b"PE\0\0")?;
        // the directory of certificates is the fifth one. Its address is a place in the file
        let first = pe + 24 + if u16le(&head, pe + 24) == 0x20B { 112 } else { 96 };
        let (at, len) = (u64::from(u32le(&head, first + 32)), u64::from(u32le(&head, first + 36)));
        let c = Some(()).filter(|_| at > 0 && len > 0 && len <= 1 << 20 && at + len <= size).and_then(|_| read(at, len))?;
        Some(SIGNERS.iter().any(|s| c.windows(s.len()).any(|w| w == *s)))
    };
    find().unwrap_or(false)
}

/// The system of an EFI start file. None: the name is another one.
pub(crate) fn efi_arch(name: &str) -> Option<&'static str> {
    [("bootx64.efi", "x64"), ("bootaa64.efi", "arm64"), ("bootia32.efi", "x86"), ("bootarm.efi", "arm"), ("bootriscv64.efi", "riscv64")].into_iter().find(|n| name.eq_ignore_ascii_case(n.0)).map(|n| n.1)
}

/// True for the code that only tells "not bootable" or gives up: ours, and the one of mkfs.fat and Windows for data drives.
fn no_start_code(b: &[u8]) -> bool {
    let start = match b[0] {
        0xEB => usize::from(b[1]) + 2,
        _ => 0,
    };
    b[start.min(439)..440].iter().all(|c| *c == 0) || b[start.min(505)..].starts_with(&[0xCD, 0x18]) || b.windows(12).any(|w| w == b"not a bootab")
}

/// Looks at a disk or an image that has a partition table or one file system.
pub fn look(dev: &Arc<dyn Dev>) -> Boot {
    let mut boot = Boot::default();
    let t = table::read(&**dev);
    let zero = read_bytes(&**dev, 0, 512).unwrap_or_else(|_| vec![0; 512]);
    let sector = u64::from(dev.sector());
    let mut places: Vec<u64> = t.partitions(&**dev).iter().map(|p| p.start).collect();
    if t.style == Style::None {
        places.push(0);
    }
    let mut pi = false;
    let mut ntfs = false;
    for at in &places {
        ntfs |= read_bytes(&**dev, *at, 512).is_ok_and(|b| &b[3..11] == b"NTFS    ");
        let Some(v) = fat::Volume::open(dev.clone(), *at) else { continue };
        pi |= is_pi(&v);
        for f in v.at("efi/boot") {
            let Some(arch) = efi_arch(&f.name).filter(|_| !f.folder) else { continue };
            boot.uefi = true;
            let sign = signed(f.size, &|at, len| v.read(&f, at, len).ok());
            boot.secure |= sign;
            boot.reasons.push(format!("The start file for UEFI ({arch}) is there{}", if sign { " and has a signature of Microsoft." } else { ". It has no signature of Microsoft, so Secure Boot must be off." }));
        }
    }
    if !boot.uefi && !pi {
        let more = if ntfs { " A PC with UEFI needs it on a FAT32 partition." } else { "" };
        boot.reasons.push(format!("No partition has a start file for UEFI.{more}"));
    }
    let code = u16le(&zero, 510) == 0xAA55 && !no_start_code(&zero);
    let active = (0..4).filter(|i| zero[446 + i * 16] == 0x80 && zero[450 + i * 16] != 0).map(|i| u64::from(u32le(&zero, 454 + i * 16)) * sector).find(|at| *at > 0);
    let disc = read_bytes(&**dev, 32768, 6).is_ok_and(|b| &b[1..6] == b"CD001");
    let grub = zero[..440].windows(4).any(|w| w == b"GRUB");
    let sys = zero[..440].windows(8).any(|w| w == b"isolinux" || w == b"SYSLINUX");
    boot.bios = code && match active {
        _ if disc || grub || sys => true,
        // each drive that Windows formats has code for the start of Windows. It needs the file bootmgr
        Some(at) => read_bytes(&**dev, at, 512).is_ok_and(|b| {
            let no_file = fat::Volume::open(dev.clone(), at).is_some_and(|v| !v.at("").iter().any(|i| i.name.eq_ignore_ascii_case("bootmgr")));
            u16le(&b, 510) == 0xAA55 && !no_start_code(&b) && !(no_file && b.windows(7).any(|w| w == b"BOOTMGR"))
        }),
        None => t.style == Style::None,
    };
    boot.reasons.push(
        match (boot.bios, code, active) {
            (true, ..) => "The first sector has start code for a PC with BIOS.",
            (_, false, _) => "The first sector has no start code for a PC with BIOS.",
            (_, _, None) => "The first sector has start code, but no partition is active.",
            _ => "The active partition has no start code for a PC with BIOS.",
        }
        .into(),
    );
    if pi {
        boot.reasons.push("It has the start files of a Raspberry Pi. A PC can't start from it.".into());
    }
    boot
}

/// True for the first partition of Raspberry Pi OS and of systems like it.
pub fn is_pi(v: &fat::Volume) -> bool {
    let list = v.list(None).unwrap_or_default();
    let has = |n: &str| list.iter().any(|i| i.name.eq_ignore_ascii_case(n));
    has("config.txt") && ["bootcode.bin", "start.elf", "start4.elf", "kernel8.img", "kernel_2712.img"].iter().any(|n| has(n))
}

/// The start partition of a Raspberry Pi image.
pub fn pi_volume(dev: &Arc<dyn Dev>) -> Option<fat::Volume> {
    table::read(&**dev).partitions(&**dev).iter().filter_map(|p| fat::Volume::open(dev.clone(), p.start)).find(is_pi)
}

/// A persistent part of a live system.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Persist {
    Casper,
    Debian,
}
impl Persist {
    pub fn name(self) -> &'static str {
        match self {
            Persist::Casper => "casper",
            Persist::Debian => "debian",
        }
    }
}

#[derive(Debug, Clone, Default)]
pub struct Info {
    pub kind: &'static str,
    pub name: String,
    pub version: String,
    pub arch: String,
    pub label: String,
    /// The bytes of the image. None: a packed file does not tell it.
    pub size: Option<u64>,
    pub boot: Boot,
    /// The start of a stick that gets the files of the disc. None: this is not a disc image, or it is packed.
    pub by_files: Option<Boot>,
    /// The image starts when it is written as it is.
    pub hybrid: bool,
    pub needs_split: bool,
    pub persist: Option<Persist>,
    /// The editions of a Windows image.
    pub editions: Vec<wim::Edition>,
    /// The files of a disc image that is not packed.
    pub disc: Option<Arc<Disc>>,
    /// Why the files of a disc image can't be read. Some systems put a file system of their own into a disc image.
    pub fault: Option<Fail>,
    pub is_disc: bool,
    /// A disc that starts only from a real disc by UEFI or BIOS (El Torito).
    pub torito: (bool, bool),
}

/// The start entries of a disc: (UEFI, BIOS).
fn torito(dev: &dyn Dev) -> (bool, bool) {
    let mut found = (false, false);
    let Some(at) = (17..32u64).filter_map(|i| read_bytes(dev, i * 2048, 2048).ok()).find(|b| b[0] == 0 && b[7..].starts_with(b"EL TORITO SPECIFICATION")).map(|b| u64::from(u32le(&b, 71)) * 2048) else { return found };
    let Ok(c) = read_bytes(dev, at, 2048) else { return found };
    if c[0] != 1 || u16le(&c, 30) != 0xAA55 {
        return found;
    }
    let mut platform = c[1];
    for e in c[32..].as_chunks::<32>().0 {
        match e[0] {
            0x90 | 0x91 => platform = e[1],
            0x88 if platform == 0xEF => found.0 = true,
            0x88 if platform == 0 => found.1 = true,
            _ => {}
        }
    }
    found
}

pub(crate) fn find<'a>(disc: &'a Disc, path: &str) -> Option<&'a Entry> {
    disc.entries.iter().find(|e| e.path.eq_ignore_ascii_case(path))
}
fn has(disc: &Disc, path: &str) -> bool {
    find(disc, path).is_some()
}

/// The start of a small file of a disc as text.
pub fn disc_text(dev: &dyn Dev, disc: &Disc, path: &str) -> Option<String> {
    let e = find(disc, path).filter(|e| !e.folder)?;
    let mut b = vec![0; e.size.min(1 << 20) as usize];
    crate::fs::read_extents(dev, e, 0, &mut b).ok()?;
    Some(String::from_utf8_lossy(&b).into_owned())
}

/// The name of the image file of Windows on a disc.
pub fn windows_image(disc: &Disc) -> Option<&Entry> {
    ["/sources/install.wim", "/sources/install.esd", "/sources/install.swm"].iter().find_map(|p| find(disc, p))
}

fn arch_of(text: &str) -> &'static str {
    let t = text.to_ascii_lowercase();
    [("amd64", "x64"), ("x86_64", "x64"), ("x64", "x64"), ("arm64", "arm64"), ("aarch64", "arm64"), ("armhf", "arm"), ("i386", "x86"), ("i686", "x86"), ("riscv64", "riscv64")]
        .into_iter()
        .find(|n| t.split(|c: char| !c.is_ascii_alphanumeric() && c != '_').any(|w| w == n.0))
        .map_or("", |n| n.1)
}

/// What the description in a WIM file says: (name, version, system).
fn windows_facts(xml: &str) -> (String, String, String) {
    let mut names = Vec::new();
    let mut rest = xml;
    while let Some(at) = rest.find("<IMAGE ").filter(|_| names.len() < 64) {
        rest = &rest[at + 7..];
        let own = &rest[..rest.find("</IMAGE>").unwrap_or(rest.len())];
        if let Some(n) = wim::element(own, "DISPLAYNAME").or_else(|| wim::element(own, "NAME")) {
            names.push(n.split_whitespace().collect::<Vec<_>>());
        }
    }
    // the words that all editions have: "Windows 11 Home" and "Windows 11 Pro"
    let same = names.first().map_or(0, |f| (0..f.len()).take_while(|i| names.iter().all(|n| n.get(*i) == f.get(*i))).count());
    let name = names.first().map(|f| f[..same.max(1).min(f.len())].join(" ")).unwrap_or_default();
    let number = |n: &str| wim::element(xml, n).filter(|v| v.len() < 9 && v.bytes().all(|c| c.is_ascii_digit()));
    let version = match (number("MAJOR"), number("MINOR"), number("BUILD")) {
        (Some(a), Some(b), Some(c)) => format!("{a}.{b}.{c}"),
        _ => String::new(),
    };
    let arch = match number("ARCH") {
        Some("0") => "x86",
        Some("9") => "x64",
        Some("12") => "arm64",
        _ => "",
    };
    let name = name.replace("&amp;", "&");
    (if name.starts_with("Windows") { name } else { "Windows".into() }, version, arch.into())
}

/// A text such as `Ubuntu 24.04.1 LTS "Noble Numbat" - Release amd64 (20240827.1)`: (name, version, system).
fn linux_facts(line: &str) -> (String, String, String) {
    let name = line.split(['"', '(']).next().unwrap_or(line).split(" - ").next().unwrap_or(line).trim();
    let version = name.split_whitespace().find(|w| w.starts_with(|c: char| c.is_ascii_digit())).unwrap_or_default();
    (name.chars().take(100).collect(), version.into(), arch_of(line).into())
}

fn disc_info(dev: &Arc<dyn Dev>, disc: &Arc<Disc>, info: &mut Info) {
    info.label = disc.label.trim().to_string();
    info.disc = Some(disc.clone());
    let efi: Vec<&Entry> = disc.entries.iter().filter(|e| !e.folder && e.path.len() > 10 && e.path.get(..10).is_some_and(|p| p.eq_ignore_ascii_case("/efi/boot/")) && efi_arch(&e.path[10..]).is_some()).collect();
    let windows = windows_image(disc).filter(|_| has(disc, "/sources/boot.wim") || has(disc, "/bootmgr"));
    if let Some(image) = windows {
        info.kind = "windows";
        info.name = "Windows".into();
        info.needs_split = image.size > FAT_MOST;
        let view = wim::View { dev: dev.clone(), file: image.clone() };
        if let Ok(w) = wim::open(&view) {
            (info.name, info.version, info.arch) = windows_facts(&w.xml);
            info.editions = wim::editions(&w.xml);
        }
    } else {
        let line = [".disk/info", ".disk/mini-info"].iter().find_map(|p| disc_text(&**dev, disc, &format!("/{p}")));
        let linux = ["/casper", "/live", "/isolinux", "/syslinux", "/boot/grub", "/boot/syslinux", "/LiveOS", "/images/pxeboot", "/arch", "/install.amd", "/boot/x86_64"].iter().any(|p| find(disc, p).is_some_and(|e| e.folder));
        if linux || line.is_some() {
            info.kind = "linux";
            (info.name, info.version, info.arch) = linux_facts(line.as_deref().and_then(|l| l.lines().next()).unwrap_or(&info.label.replace('_', " ")));
            let under = |folder: &str, end: &str| disc.entries.iter().any(|e| !e.folder && e.path.starts_with(folder) && e.path.ends_with(end));
            info.persist = match () {
                () if under("/casper/", ".squashfs") => Some(Persist::Casper),
                () if under("/live/", ".squashfs") => Some(Persist::Debian),
                () => None,
            };
        }
    }
    if info.arch.is_empty() {
        info.arch = efi.first().and_then(|e| efi_arch(&e.path[10..])).unwrap_or_default().into();
    }
    // the way by files: FAT32 and UEFI
    let mut boot = Boot { uefi: !efi.is_empty(), ..Default::default() };
    for e in &efi {
        let v = wim::View { dev: dev.clone(), file: (*e).clone() };
        boot.secure |= signed(e.size, &|at, len| read_bytes(&v, at, len as usize).ok());
    }
    boot.reasons.push(
        match (boot.uefi, boot.secure) {
            (true, true) => "The disc has a start file for UEFI with a signature of Microsoft.",
            (true, false) => "The disc has a start file for UEFI. It has no signature of Microsoft, so Secure Boot must be off.",
            _ => "The disc has no start file for UEFI.",
        }
        .into(),
    );
    boot.reasons.push(if info.torito.1 { "A stick with these files doesn't start a PC with BIOS. The disc itself does." } else { "The disc has no start code for a PC with BIOS." }.into());
    if !info.hybrid {
        info.boot = boot.clone();
    }
    info.by_files = Some(boot);
}

/// What a file is. `tick` lets a caller stop it.
pub fn info(s: &Stream, tick: &mut dyn FnMut() -> Result<(), Fail>) -> Result<Info, Fail> {
    let mut info = Info { kind: "other", size: s.told(), ..Default::default() };
    let whole = s.dev();
    let mut heads = HEADS.iter();
    let dev: Arc<dyn Dev> = loop {
        tick()?;
        let dev = match &whole {
            Some(d) => d.clone(),
            None => {
                let len = *heads.next().unwrap_or(&HEADS[0]);
                let data = s.head(len)?;
                let size = s.told().unwrap_or(1 << 50);
                let all = data.len() as u64;
                Arc::new(Start { data, size: if all < len { all } else { size } })
            }
        };
        // the folder of the first partition, or its start line, is still packed
        let more = |v: &fat::Volume| v.list(None).is_err() || is_pi(v) && v.text("cmdline.txt").is_none();
        let short = whole.is_none() && table::read(&*dev).partitions(&*dev).iter().any(|p| fat::Volume::open(dev.clone(), p.start).is_some_and(|v| more(&v)));
        if !short || heads.len() == 0 {
            break dev;
        }
    };
    info.is_disc = read_bytes(&*dev, 32768, 6).is_ok_and(|b| &b[1..6] == b"CD001") || udf::is_there(&*dev);
    let t = table::read(&*dev);
    info.hybrid = !info.is_disc || t.style != Style::None;
    if info.hybrid {
        info.boot = look(&dev);
    }
    if info.is_disc {
        info.torito = torito(&*dev);
        if whole.is_some() {
            match udf::read_any(&*dev, tick) {
                Ok(d) => disc_info(&dev, &Arc::new(d.0), &mut info),
                Err(e) if matches!(e.code, "damaged" | "unsupported") => {
                    if !info.hybrid {
                        info.boot.reasons = vec![format!("The files of the disc can't be read. {}", e.text)];
                    }
                    info.fault = Some(e);
                }
                Err(e) => return Err(e),
            }
        } else {
            let v = read_bytes(&*dev, 32768, 2048)?;
            info.label = String::from_utf8_lossy(&v[40..72]).trim().to_string();
            info.name = info.label.replace('_', " ");
        }
    } else if let Some(v) = pi_volume(&dev) {
        info.kind = "pi";
        info.label = "bootfs".into();
        info.name = "Raspberry Pi".into();
        if let Some(line) = v.text("issue.txt").and_then(|t| t.lines().next().map(str::to_string)) {
            // "Raspberry Pi reference 2025-11-24"
            if line.starts_with("Raspberry Pi reference") {
                info.name = "Raspberry Pi OS".into();
            }
            info.version = line.split_whitespace().last().filter(|w| w.starts_with(|c: char| c.is_ascii_digit())).unwrap_or_default().into();
        }
    } else if info.boot.uefi || info.boot.bios {
        info.arch = info.boot.reasons.iter().find_map(|r| ["x64", "arm64", "x86", "riscv64", "arm"].into_iter().find(|a| r.contains(&format!("({a})")))).unwrap_or_default().into();
    }
    Ok(info)
}

/// The SHA-256 of a file from a list next to it, for example `SHA256SUMS`: (hash, name of the list).
pub fn listed_sum(path: &Path) -> Option<(String, String)> {
    let folder = path.parent()?;
    let own = path.file_name()?.to_str()?;
    let hex = |t: &str| (t.len() == 64 && t.bytes().all(|c| c.is_ascii_hexdigit())).then(|| t.to_ascii_lowercase());
    let mut lists: Vec<PathBuf> = [format!("{own}.sha256"), format!("{own}.sha256sum"), format!("{own}.sha256.txt"), "SHA256SUMS".into(), "SHA256SUMS.txt".into(), "sha256sum.txt".into(), "sha256sums.txt".into()].iter().map(|n| folder.join(n)).collect();
    // Fedora: one list for each release
    let more = std::fs::read_dir(folder).ok()?.take(4096).flatten().filter(|f| f.file_name().to_str().is_some_and(|n| n.ends_with("-CHECKSUM"))).take(16);
    lists.extend(more.map(|f| f.path()));
    for l in lists {
        let Ok(text) = std::fs::metadata(&l).ok().filter(|m| m.is_file() && m.len() <= 1 << 20).map_or(Err(()), |_| std::fs::read_to_string(&l).map_err(|_| ())) else { continue };
        let name = l.file_name()?.to_string_lossy().into_owned();
        let alone = name.len() > own.len() && name.starts_with(own);
        for line in text.lines().map(str::trim) {
            let sum = if let Some((n, h)) = line.strip_prefix("SHA256 (").and_then(|r| r.split_once(") = ")) {
                hex(h).filter(|_| n == own)
            } else {
                let (h, n) = line.split_once(char::is_whitespace).unwrap_or((line, ""));
                let n = n.trim().trim_start_matches('*').trim_start_matches("./");
                hex(h).filter(|_| n == own || n.is_empty() && alone)
            };
            if let Some(s) = sum {
                return Some((s, name));
            }
        }
    }
    None
}

/// The operation `media_info`.
pub fn run_info(job: &Job) -> Result<Value, Fail> {
    job.only(&["file"])?;
    let path = PathBuf::from(job.text("file")?);
    let s = Stream::open(&path)?;
    let i = info(&s, &mut || job.alive())?;
    let sum = listed_sum(&path);
    Ok(json!({
        "kind": i.kind,
        "name": i.name,
        "version": i.version,
        "arch": i.arch,
        "label": i.label,
        "size": i.size,
        "file_size": s.file_size,
        "pack": s.pack.name(),
        "uefi": i.boot.uefi,
        "bios": i.boot.bios,
        "secure": i.boot.secure,
        "hybrid": i.hybrid,
        "needs_split": i.needs_split,
        "persist": i.persist.map(Persist::name),
        "sum": sum.as_ref().map(|s| &s.0),
        "sum_file": sum.as_ref().map(|s| &s.1),
        "reasons": i.boot.reasons,
        "editions": i.editions.iter().map(|e| json!({"index": e.index, "name": e.name, "size": e.size})).collect::<Vec<_>>(),
        "by_files": i.by_files.as_ref().map(Boot::json),
    }))
}

/// The operation `media_check`: if a PC can start from a disk. It reads some sectors of the disk.
pub fn run_check(job: &Job) -> Result<Value, Fail> {
    job.only(&[])?;
    let dev = job.open()?;
    // a disk that can't be read must not look like a disk without start files
    read_bytes(&*dev, 0, dev.sector() as usize)?;
    Ok(look(&dev).json())
}
