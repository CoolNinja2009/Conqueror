//! HPFS, the file system of OS/2 (also of HPFS386). All numbers are little-endian, and all places are sectors of 512 bytes.
//!
//! The reader replaces bad sectors with their spare sectors (the hotfix map). It reads names in the code pages of `PAGES`.
//! It does not give extended attributes and access rights. It uses only the attributes with which Linux marks links and
//! devices, and only when they are in the fnode (the sector that describes a file).
use std::collections::{BTreeMap, HashMap, HashSet};
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;

const SECTOR: u64 = 512;
/// A dnode is a node in the tree of names of a folder. It has 4 sectors.
const DNODE: u64 = 4;
const SUPER_MAGIC: [u32; 2] = [0xf995_e849, 0xfa53_e9c5];
const SPARE_MAGIC: [u32; 2] = [0xf991_1849, 0xfa52_29c5];
const FNODE_MAGIC: u32 = 0xf7e4_0aae;
const ANODE_MAGIC: u32 = 0x37e4_0aae;
const DNODE_MAGIC: u32 = 0x77e4_0aae;
const PAGES_MAGIC: u32 = 0x4945_21f7;
const DEPTH: u32 = 16;
/// The flags of a name: the entry of the folder itself, a pointer to names before this one, and the end of the node.
const FIRST: u8 = 1;
const DOWN: u8 = 4;
const LAST: u8 = 8;
/// The characters 0x80 to 0xFF of the code pages.
const PAGES: [(u16, &str); 12] = [
    (437, "ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜ¢£¥₧ƒáíóúñÑªº¿⌐¬½¼¡«»░▒▓│┤╡╢╖╕╣║╗╝╜╛┐└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀αßΓπΣσµτΦΘΩδ∞φε∩≡±≥≤⌠⌡÷≈°∙·√ⁿ²■\u{a0}"),
    (850, "ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜø£Ø×ƒáíóúñÑªº¿®¬½¼¡«»░▒▓│┤ÁÂÀ©╣║╗╝¢¥┐└┴┬├─┼ãÃ╚╔╩╦╠═╬¤ðÐÊËÈıÍÎÏ┘┌█▄¦Ì▀ÓßÔÒõÕµþÞÚÛÙýÝ¯´\u{ad}±‗¾¶§÷¸°¨·¹³²■\u{a0}"),
    (852, "ÇüéâäůćçłëŐőîŹÄĆÉĹĺôöĽľŚśÖÜŤťŁ×čáíóúĄąŽžĘę¬źČş«»░▒▓│┤ÁÂĚŞ╣║╗╝Żż┐└┴┬├─┼Ăă╚╔╩╦╠═╬¤đĐĎËďŇÍÎě┘┌█▄ŢŮ▀ÓßÔŃńňŠšŔÚŕŰýÝţ´\u{ad}˝˛ˇ˘§÷¸°¨˙űŘř■\u{a0}"),
    (857, "ÇüéâäàåçêëèïîıÄÅÉæÆôöòûùİÖÜø£ØŞşáíóúñÑĞğ¿®¬½¼¡«»░▒▓│┤ÁÂÀ©╣║╗╝¢¥┐└┴┬├─┼ãÃ╚╔╩╦╠═╬¤ºªÊËÈÕÍÎÏ┘┌█▄¦Ì▀ÓßÔÒõÕµç×ÚÛÙìÿ¯´\u{ad}±ò¾¶§÷¸°¨·¹³²■\u{a0}"),
    (860, "ÇüéâãàÁçêÊèÍÔìÃÂÉÀÈôõòÚùÌÕÜ¢£Ù₧ÓáíóúñÑªº¿Ò¬½¼¡«»░▒▓│┤╡╢╖╕╣║╗╝╜╛┐└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀αßΓπΣσµτΦΘΩδ∞φε∩≡±≥≤⌠⌡÷≈°∙·√ⁿ²■\u{a0}"),
    (861, "ÇüéâäàåçêëèÐðÞÄÅÉæÆôöþûÝýÖÜø£Ø₧ƒáíóúÁÍÓÚ¿⌐¬½¼¡«»░▒▓│┤╡╢╖╕╣║╗╝╜╛┐└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀αßΓπΣσµτΦΘΩδ∞φε∩≡±≥≤⌠⌡÷≈°∙·√ⁿ²■\u{a0}"),
    (863, "ÇüéâÂà¶çêëèïî‗À§ÉÈÊôËÏûù¤ÔÜ¢£ÙÛƒ¦´óú¨¸³¯Î⌐¬½¼¾«»░▒▓│┤╡╢╖╕╣║╗╝╜╛┐└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀αßΓπΣσµτΦΘΩδ∞φε∩≡±≥≤⌠⌡÷≈°∙·√ⁿ²■\u{a0}"),
    (865, "ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜø£Ø₧ƒáíóúñÑªº¿⌐¬½¼¡«¤░▒▓│┤╡╢╖╕╣║╗╝╜╛┐└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀αßΓπΣσµτΦΘΩδ∞φε∩≡±≥≤⌠⌡÷≈°∙·√ⁿ²■\u{a0}"),
    (866, "АБВГДЕЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯабвгдежзийклмноп░▒▓│┤╡╢╖╕╣║╗╝╜╛┐└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀рстуфхцчшщъыьэюяЁёЄєЇїЎў°∙·√№¤■\u{a0}"),
    (1250, "€\u{81}‚\u{83}„…†‡\u{88}‰Š‹ŚŤŽŹ\u{90}‘’“”•–—\u{98}™š›śťžź\u{a0}ˇ˘Ł¤Ą¦§¨©Ş«¬\u{ad}®Ż°±˛ł´µ¶·¸ąş»Ľ˝ľżŔÁÂĂÄĹĆÇČÉĘËĚÍÎĎĐŃŇÓÔŐÖ×ŘŮÚŰÜÝŢßŕáâăäĺćçčéęëěíîďđńňóôőö÷řůúűüýţ˙"),
    (1251, "ЂЃ‚ѓ„…†‡€‰Љ‹ЊЌЋЏђ‘’“”•–—\u{98}™љ›њќћџ\u{a0}ЎўЈ¤Ґ¦§Ё©Є«¬\u{ad}®Ї°±Ііґµ¶·ё№є»јЅѕїАБВГДЕЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯабвгдежзийклмнопрстуфхцчшщъыьэюя"),
    (1252, "€\u{81}‚ƒ„…†‡ˆ‰Š‹Œ\u{8d}Ž\u{8f}\u{90}‘’“”•–—˜™š›œ\u{9d}žŸ\u{a0}¡¢£¤¥¦§¨©ª«¬\u{ad}®¯°±²³´µ¶·¸¹º»¼½¾¿ÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏÐÑÒÓÔÕÖ×ØÙÚÛÜÝÞßàáâãäåæçèéêëìíîïðñòóôõö÷øùúûüýþÿ"),
];

pub struct Hpfs {
    dev: Arc<dyn Dev>,
    layout: Layout,
    sectors: u64,
    root: u32,
    /// The sectors of the band for folders. It limits the number of names.
    band: u64,
    /// The bad sectors and the sectors that replace them.
    fixes: BTreeMap<u64, u64>,
    /// The number of a code page by its index in a name.
    pages: HashMap<u8, u16>,
    dirty: bool,
    label: String,
    cache: Cache,
    /// The dnodes that the walk in work read, so a damaged folder cannot make it read one again and again.
    seen: Mutex<HashSet<u32>>,
    missed: AtomicBool,
    odd_page: AtomicBool,
}

fn magic(b: &[u8], want: [u32; 2]) -> bool {
    [u32le(b, 0), u32le(b, 4)] == want
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    read_bytes(dev, 16 * SECTOR, 1024).is_ok_and(|b| magic(&b, SUPER_MAGIC) && magic(&b[512..], SPARE_MAGIC))
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    let b = read_bytes(&*dev, 16 * SECTOR, 1024)?;
    let (s, spare) = b.split_at(512);
    if !magic(s, SUPER_MAGIC) || !magic(spare, SPARE_MAGIC) {
        return Err(damaged("the superblock of HPFS is wrong"));
    }
    if s[8] != 2 || !matches!(s[9], 2 | 3) {
        return Err(Fail::unsupported("This HPFS volume has a version that Conqueror does not know."));
    }
    let sectors = u64::from(u32le(s, 16));
    if sectors < 24 {
        return Err(damaged("the superblock of HPFS is wrong"));
    }
    if sectors * SECTOR > dev.size() {
        return Err(damaged("the HPFS volume is larger than its partition"));
    }
    let mut fs = Hpfs {
        layout: Layout { cluster_size: SECTOR, clusters: sectors, first: 0 },
        sectors,
        root: u32le(s, 12),
        band: u64::from(u32le(s, 48)),
        fixes: BTreeMap::new(),
        pages: HashMap::new(),
        dirty: spare[8] & 1 != 0,
        label: String::new(),
        cache: Cache::new(),
        seen: Default::default(),
        missed: AtomicBool::new(false),
        odd_page: AtomicBool::new(false),
        dev,
    };
    fs.load_fixes(u32le(spare, 12), u32le(spare, 16) as usize, u32le(spare, 20) as usize)?;
    fs.load_pages(u32le(spare, 32));
    if let Ok(boot) = fs.read(0, 1) {
        if boot[38] == 0x28 && &boot[54..62] == b"HPFS    " {
            fs.label = fs.name(&boot[43..54], 0).trim_end_matches([' ', '\0']).to_string();
        }
    }
    if fs.fnode(fs.root).is_none_or(|f| !is_folder(&f)) {
        return Err(damaged("the top folder of HPFS is not there"));
    }
    // the label is not the name of a file
    fs.odd_page = AtomicBool::new(false);
    Ok(Box::new(fs))
}

fn is_folder(fnode: &[u8]) -> bool {
    u16le(fnode, 54) & 0x100 != 0
}

/// The type of an item that Linux saved in the attributes of the fnode, in the form of a Unix mode.
fn unix_type(fnode: &[u8]) -> u16 {
    let mut at = usize::from(u16le(fnode, 184)) + usize::from(u16le(fnode, 40));
    let end = (at + usize::from(u16le(fnode, 52))).min(fnode.len());
    let mut mode = 0;
    // each attribute: flags, length of the name, length of the value, name, zero, value
    while at >= 196 && at + 4 <= end {
        let (name, value) = (usize::from(fnode[at + 1]), usize::from(u16le(fnode, at + 2)));
        let next = at + 5 + name + value;
        if next > end {
            break;
        }
        match &fnode[at + 4..at + 4 + name] {
            b"SYMLINK" => return 0xa000,
            b"MODE" if value == 2 && fnode[at] & 1 == 0 => mode = u16le(fnode, at + 5 + name) & 0xf000,
            _ => {}
        }
        at = next;
    }
    mode
}

impl Hpfs {
    /// Reads whole sectors, and takes the spare sector of each bad one.
    fn read(&self, sector: u32, count: u64) -> Result<Arc<Vec<u8>>, Fail> {
        let at = u64::from(sector);
        if at + count > self.sectors {
            return Err(damaged("a sector is past the end"));
        }
        let len = (count * SECTOR) as usize;
        if self.fixes.range(at..at + count).next().is_none() {
            return self.cache.get(&*self.dev, at * SECTOR, len);
        }
        let mut out = Vec::with_capacity(len);
        for n in at..at + count {
            out.extend_from_slice(&self.cache.get(&*self.dev, self.fixes.get(&n).unwrap_or(&n) * SECTOR, SECTOR as usize)?);
        }
        Ok(Arc::new(out))
    }

    /// The hotfix map: `room` numbers of bad sectors, then `room` numbers of spare sectors. Only the first `used` count.
    fn load_fixes(&mut self, map: u32, used: usize, room: usize) -> Result<(), Fail> {
        if used == 0 {
            return Ok(());
        }
        if room > 256 || used > room {
            return Err(damaged("the list of bad sectors is wrong"));
        }
        let b = self.read(map, 4)?;
        for i in 0..used {
            let (from, to) = (u64::from(u32le(&b, i * 4)), u64::from(u32le(&b, (room + i) * 4)));
            if to == 0 || to >= self.sectors {
                return Err(damaged("the list of bad sectors is wrong"));
            }
            self.fixes.insert(from, to);
        }
        Ok(())
    }

    fn load_pages(&mut self, at: u32) {
        let Some(b) = self.read(at, 1).ok().filter(|b| u32le(b, 0) == PAGES_MAGIC) else { return };
        for i in 0..(u32le(&b, 4) as usize).min(31) {
            let e = 16 + i * 16;
            if let Ok(index) = u8::try_from(u16le(&b, e)) {
                self.pages.insert(index, u16le(&b, e + 2));
            }
        }
    }

    fn name(&self, b: &[u8], page: u8) -> String {
        if b.is_ascii() {
            return b.iter().map(|c| char::from(*c)).collect();
        }
        // 1004 is the name of OS/2 for 1252
        let number = self.pages.get(&page).map(|n| if *n == 1004 { 1252 } else { *n });
        let table = PAGES.iter().find(|p| Some(p.0) == number).unwrap_or_else(|| {
            self.odd_page.store(true, Relaxed);
            &PAGES[1]
        });
        b.iter().map(|c| if c.is_ascii() { char::from(*c) } else { table.1.chars().nth(usize::from(*c) - 0x80).unwrap_or('\u{fffd}') }).collect()
    }

    fn fnode(&self, at: u32) -> Option<Arc<Vec<u8>>> {
        self.read(at, 1).ok().filter(|f| u32le(f, 0) == FNODE_MAGIC)
    }

    /// One node of the tree of extents, which starts at `at` in the sector. `next` is the first sector of the file that is
    /// not in `out`. False: a part is wrong or missing.
    fn node(&self, b: &[u8], at: usize, most: usize, depth: u32, next: &mut u64, out: &mut Vec<Extent>) -> bool {
        let count = usize::from(u8at(b, at + 5));
        if u8at(b, at) & 0x80 != 0 {
            return depth < DEPTH
                && count > 0
                && count <= most / 8
                && (0..count).all(|i| {
                    let down = u32le(b, at + 12 + i * 8);
                    let before = *next;
                    let Some(a) = self.read(down, 1).ok().filter(|a| u32le(a, 0) == ANODE_MAGIC && u32le(a, 4) == down) else { return false };
                    // each node gives a part of the file, so a loop comes to an end
                    self.node(&a, 12, 480, depth + 1, next, out) && *next > before
                });
        }
        count <= most / 12
            && (0..count).all(|i| {
                let e = at + 8 + i * 12;
                let (first, length, disk) = (u64::from(u32le(b, e)), u64::from(u32le(b, e + 4)), u64::from(u32le(b, e + 8)));
                // HPFS has no holes. A file cannot have more sectors than the volume.
                if first != *next || length == 0 || disk == 0 || disk + length > self.sectors || first + length > self.sectors {
                    return false;
                }
                let mut done = 0;
                for (bad, spare) in self.fixes.range(disk..disk + length) {
                    push(out, (first + done) * SECTOR, Some((disk + done) * SECTOR), (bad - disk - done) * SECTOR, false);
                    push(out, (first + bad - disk) * SECTOR, Some(spare * SECTOR), SECTOR, false);
                    done = bad - disk + 1;
                }
                push(out, (first + done) * SECTOR, Some((disk + done) * SECTOR), (length - done) * SECTOR, false);
                *next += length;
                true
            })
    }

    /// The place, the length and the flags of each entry of a dnode. False in the second value: the rest is damaged.
    fn slots(b: &[u8]) -> (Vec<(usize, usize, u8)>, bool) {
        let (mut out, mut at) = (Vec::new(), 20);
        loop {
            let (len, flags) = (usize::from(u16le(b, at)), u8at(b, at + 2));
            let need = 31 + usize::from(u8at(b, at + 30)) + if flags & DOWN != 0 { 4 } else { 0 };
            if len < need || !len.is_multiple_of(4) || at + len > b.len() {
                return (out, false);
            }
            out.push((at, len, flags));
            if flags & LAST != 0 {
                return (out, true);
            }
            at += len;
        }
    }

    fn dnode(&self, at: u32) -> Option<Arc<Vec<u8>>> {
        self.read(at, DNODE).ok().filter(|d| u32le(d, 0) == DNODE_MAGIC && u32le(d, 16) == at)
    }
}

/// The first number of an `Id` is the place of the name on the volume (as `Entry::mark`): times and sizes are there.
/// The second number is the sector of the fnode.
impl Folders for Hpfs {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let mut out = Vec::new();
        let miss = || self.missed.store(true, Relaxed);
        let Some(f) = self.fnode(folder.1 as u32).filter(|f| is_folder(f)) else {
            miss();
            return Ok(out);
        };
        // the only extent of a folder is the top of its tree of names
        let mut stack = vec![u32le(&f, 72)];
        while let Some(at) = stack.pop() {
            let node = if self.seen.lock().unwrap_or_else(|p| p.into_inner()).insert(at) { self.dnode(at) } else { None };
            let Some(b) = node else {
                miss();
                continue;
            };
            let (slots, whole) = Self::slots(&b);
            if !whole {
                miss();
            }
            for (e, len, flags) in slots {
                if flags & DOWN != 0 {
                    stack.push(u32le(&b, e + len - 4));
                }
                if flags & (FIRST | LAST) == 0 {
                    let name = self.name(&b[e + 31..e + 31 + usize::from(b[e + 30])], b[e + 29]);
                    out.push((name, (u64::from(at) * SECTOR + e as u64, u64::from(u32le(&b, e + 4)))));
                }
            }
            if out.len() > 1 << 22 {
                return Err(Fail::new("too_large", "A folder has too many files to read."));
            }
        }
        Ok(out)
    }

    fn item(&self, id: Id) -> Option<Entry> {
        // the entry can continue in the next sector
        let sector = u32::try_from(id.0 / SECTOR).ok()?;
        let from = (id.0 % SECTOR) as usize;
        let two = self.read(sector, 2).or_else(|_| self.read(sector, 1)).ok()?;
        let d = two.get(from..from + 32)?;
        let f = self.fnode(id.1 as u32)?;
        let folder = d[3] & 0x10 != 0;
        if folder != is_folder(&f) {
            return None;
        }
        let kind = unix_type(&f);
        // the times are local. They come as if they were UTC.
        let time = |at: usize| Some(i64::from(u32le(d, at))).filter(|t| *t != 0);
        let mut e = Entry {
            id: id.1,
            mark: id.0,
            modified: time(8),
            accessed: time(16),
            created: time(20),
            attributes: u32::from(d[3] & 0x37),
            folder,
            link: !folder && kind == 0xa000,
            other: !folder && matches!(kind, 0x1000 | 0x2000 | 0x6000 | 0xc000),
            ..Default::default()
        };
        if folder || e.link || e.other {
            return Some(e);
        }
        e.size = u32le(d, 12).into();
        // the fnode has the length that a program wrote. The bytes after it have no content.
        e.valid = e.size.min(u32le(&f, 160).into());
        let mut next = 0;
        e.broken = !self.node(&f, 56, 96, 0, &mut next, &mut e.extents) || next * SECTOR < e.valid;
        Some(e)
    }
}

impl FileSystem for Hpfs {
    fn kind(&self) -> Kind {
        Kind::Hpfs
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of HPFS."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.seen.lock().unwrap_or_else(|p| p.into_inner()).clear();
        // about 10 names for each sector of the band
        tree::walk(self, (0, self.root.into()), what, false, self.band.min(self.sectors) * 10, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        // zeros in the place of a missing extent would look like the content
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        read_extents(&*self.dev, entry, offset, buf)
    }
    fn clean(&self) -> bool {
        false
    }
    fn note(&self) -> Option<&'static str> {
        if self.missed.load(Relaxed) {
            Some(tree::MISSED)
        } else if self.dirty {
            Some("The computer did not close this volume correctly. Some files can be old or missing.")
        } else if self.odd_page.load(Relaxed) {
            Some("Some names use a code page that Conqueror does not know. Their letters can be wrong.")
        } else {
            None
        }
    }
    fn label(&self) -> String {
        self.label.clone()
    }
}
