//! The items of a version. A folder is a list of items in the order of the bytes of their names, cut into blocks as a file is.
use std::collections::VecDeque;

use serde_json::{json, Map, Value};

use super::format::{damaged, put_b, put_i, put_u, shown, Cut, Id};
use super::store::Reader;
use crate::copy::util::clip;
use crate::image::hex;
use crate::job::Fail;

/// A file with more blocks than this keeps their IDs in blocks of their own.
pub const INLINE: usize = 128;
/// The longest record of one item: a name, a link and the names of many streams.
const MOST_ITEM: usize = 16 << 20;

/// The blocks of some bytes, in their order.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Refs {
    /// `ids` are the blocks of the list of the IDs.
    pub deep: bool,
    pub ids: Vec<Id>,
}
impl Refs {
    fn write(&self, out: &mut Vec<u8>) {
        put_u(out, (self.ids.len() as u64) << 1 | u64::from(self.deep));
        self.ids.iter().for_each(|i| out.extend_from_slice(i));
    }
    fn read(c: &mut Cut) -> Option<Refs> {
        let n = c.u()?;
        let ids = c.take(usize::try_from(n >> 1).ok()?.checked_mul(32)?)?;
        Some(Refs { deep: n & 1 == 1, ids: ids.as_chunks::<32>().0.to_vec() })
    }
    pub fn to_json(&self) -> Value {
        json!({"deep": self.deep, "ids": self.ids.iter().map(|i| hex(i)).collect::<Vec<_>>()})
    }
    pub fn from_json(v: &Value) -> Option<Refs> {
        let ids: Option<Vec<Id>> = v["ids"].as_array()?.iter().map(|i| i.as_str().and_then(unhex).and_then(|b| b.try_into().ok())).collect();
        Some(Refs { deep: v["deep"].as_bool()?, ids: ids? })
    }
    /// One value that stands for these bytes.
    pub fn key(&self) -> Id {
        match self.ids.as_slice() {
            [one] if !self.deep => *one,
            _ => {
                let mut b = Vec::new();
                self.write(&mut b);
                *blake3::hash(&b).as_bytes()
            }
        }
    }
}

pub fn unhex(s: &str) -> Option<Vec<u8>> {
    let b = s.as_bytes();
    if !b.len().is_multiple_of(2) || !b.iter().all(u8::is_ascii_hexdigit) {
        return None;
    }
    (0..b.len()).step_by(2).map(|i| u8::from_str_radix(&s[i..i + 2], 16).ok()).collect()
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum What {
    File = 1,
    Folder = 2,
    Link = 3,
}
impl What {
    pub fn name(self) -> &'static str {
        match self {
            What::File => "file",
            What::Folder => "folder",
            What::Link => "link",
        }
    }
}

/// The file had this time only a moment before the read. A later change can have the same time, so the next run reads it again.
pub const FRESH: u64 = 1;

/// An alternate data stream or an extended attribute.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Extra {
    pub name: Vec<u8>,
    pub size: u64,
    pub data: Refs,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Item {
    pub what: What,
    /// One name. For a source: its full path.
    pub name: Vec<u8>,
    /// A folder has the sum of the files in it.
    pub size: u64,
    /// The files and links in a folder.
    pub count: u64,
    pub mtime: i64,
    pub born: i64,
    pub attrs: u32,
    pub uid: u32,
    pub gid: u32,
    /// The number of the file in its volume. 0: not known, or not the same after the next start.
    pub number: u64,
    pub flags: u64,
    /// BLAKE3 of all bytes of a file.
    pub hash: Id,
    pub data: Refs,
    pub extras: Vec<Extra>,
    /// The data of a link, as the system of the version has it.
    pub link: Vec<u8>,
}

impl Item {
    pub fn new(what: What, name: Vec<u8>) -> Item {
        Item { what, name, size: 0, count: 0, mtime: 0, born: 0, attrs: 0, uid: 0, gid: 0, number: 0, flags: 0, hash: [0; 32], data: Refs::default(), extras: Vec::new(), link: Vec::new() }
    }

    /// Adds the record: its length, then its members. A later version can add members at the end.
    pub fn write(&self, out: &mut Vec<u8>) {
        let mut b = Vec::with_capacity(160 + self.name.len());
        b.push(self.what as u8);
        put_b(&mut b, &self.name);
        put_u(&mut b, self.size);
        put_u(&mut b, self.count);
        put_i(&mut b, self.mtime);
        put_i(&mut b, self.born);
        for v in [self.attrs, self.uid, self.gid] {
            put_u(&mut b, u64::from(v));
        }
        put_u(&mut b, self.number);
        put_u(&mut b, self.flags);
        if self.what == What::File {
            b.extend_from_slice(&self.hash);
        }
        self.data.write(&mut b);
        put_u(&mut b, self.extras.len() as u64);
        for x in &self.extras {
            put_b(&mut b, &x.name);
            put_u(&mut b, x.size);
            x.data.write(&mut b);
        }
        put_b(&mut b, &self.link);
        put_b(out, &b);
    }

    fn read(b: &[u8]) -> Option<Item> {
        let mut c = Cut(b);
        let what = match c.take(1)?[0] {
            1 => What::File,
            2 => What::Folder,
            3 => What::Link,
            _ => return None,
        };
        let mut i = Item::new(what, c.b()?.to_vec());
        (i.size, i.count, i.mtime, i.born) = (c.u()?, c.u()?, c.i()?, c.i()?);
        let mut small = || c.u().and_then(|v| u32::try_from(v).ok());
        (i.attrs, i.uid, i.gid) = (small()?, small()?, small()?);
        (i.number, i.flags) = (c.u()?, c.u()?);
        if what == What::File {
            i.hash = c.id()?;
        }
        i.data = Refs::read(&mut c)?;
        for _ in 0..c.u()? {
            i.extras.push(Extra { name: c.b()?.to_vec(), size: c.u()?, data: Refs::read(&mut c)? });
        }
        i.link = c.b()?.to_vec();
        Some(i)
    }

    /// The two items have the same bytes: data, extra data, and the target of a link.
    pub fn same_bytes(&self, o: &Item) -> bool {
        self.what == o.what && self.size == o.size && self.hash == o.hash && self.extras == o.extras && self.link == o.link && (self.what != What::Folder || self.data == o.data)
    }
    /// 0 is a time that is not known: older versions of Conqueror on Linux did not save it.
    pub fn same_born(&self, o: &Item) -> bool {
        self.born == o.born || self.born == 0 || o.born == 0
    }
    /// Also the times and the attributes. The number of the file is not a part of this.
    pub fn same_all(&self, o: &Item) -> bool {
        self.same_bytes(o) && self.same_born(o) && (self.mtime, self.attrs, self.uid, self.gid) == (o.mtime, o.attrs, o.uid, o.gid)
    }
}

/// The items of one folder, one after the other. It holds one block at a time.
pub struct Listing {
    ids: VecDeque<Id>,
    buf: Vec<u8>,
    at: usize,
    last: Option<Vec<u8>>,
}

impl Listing {
    pub fn open(r: &Reader, refs: &Refs) -> Result<Listing, Fail> {
        Ok(Listing { ids: r.ids(refs)?.into(), buf: Vec::new(), at: 0, last: None })
    }

    /// The next item. None: the end.
    pub fn next(&mut self, r: &Reader) -> Result<Option<Item>, Fail> {
        loop {
            let mut c = Cut(&self.buf[self.at..]);
            let whole = c.u().and_then(|n| usize::try_from(n).ok()).filter(|n| *n <= MOST_ITEM);
            if let Some(b) = whole.and_then(|n| c.take(n)) {
                let item = Item::read(b).ok_or_else(|| damaged("an item of a folder is wrong"))?;
                self.at = self.buf.len() - c.0.len();
                // each name one time: two items with one name could change a folder into a link
                if self.last.as_ref().is_some_and(|l| *l >= item.name) {
                    return Err(damaged("the order of a folder is wrong"));
                }
                self.last = Some(item.name.clone());
                return Ok(Some(item));
            }
            let Some(id) = self.ids.pop_front() else {
                return if self.at == self.buf.len() { Ok(None) } else { Err(damaged("a folder is not complete")) };
            };
            if self.buf.len() - self.at > MOST_ITEM {
                return Err(damaged("an item of a folder is too long"));
            }
            self.buf.drain(..self.at);
            self.at = 0;
            self.buf.extend_from_slice(&r.get(&id)?);
        }
    }
}

/// All items below a folder: each folder before its content. It has no limit for the depth, because it uses no recursion.
pub struct Walk<'a> {
    r: &'a Reader,
    stack: Vec<(Listing, Vec<Vec<u8>>)>,
}
impl<'a> Walk<'a> {
    pub fn new(r: &'a Reader, refs: &Refs, path: Vec<Vec<u8>>) -> Result<Walk<'a>, Fail> {
        Ok(Walk { r, stack: vec![(Listing::open(r, refs)?, path)] })
    }
    /// The next item and its path. `enter` tells if the content of a folder comes too.
    pub fn next(&mut self, mut enter: impl FnMut(&Item) -> bool) -> Result<Option<(Item, Vec<Vec<u8>>)>, Fail> {
        while let Some((list, path)) = self.stack.last_mut() {
            let Some(item) = list.next(self.r)? else {
                self.stack.pop();
                continue;
            };
            let mut path = path.clone();
            path.push(item.name.clone());
            if item.what == What::Folder && enter(&item) {
                self.stack.push((Listing::open(self.r, &item.data)?, path.clone()));
            }
            return Ok(Some((item, path)));
        }
        Ok(None)
    }
}

/// The text of a path in a version: the path of the source, then the names.
pub fn path_text(path: &[Vec<u8>], sep: u8) -> Vec<u8> {
    let mut out = Vec::new();
    for (i, n) in path.iter().enumerate() {
        if i > 0 && out.last() != Some(&sep) {
            out.push(sep);
        }
        out.extend_from_slice(n);
    }
    out
}

/// Puts a path (or a name) into a row: `path`, and `raw` with all its bytes when the text can't have them.
pub fn put_path(row: &mut Value, member: &str, bytes: &[u8]) {
    let text = shown(bytes);
    let exact = text.as_bytes() == bytes;
    let text = clip(json!(text));
    if !exact || text.as_str().is_some_and(|t| t.len() != bytes.len()) {
        row["raw"] = json!(if bytes.len() <= 12_000 { hex(bytes) } else { String::new() });
    }
    row[member] = text;
}

/// A path of a request: a text, or {"raw": the bytes as hexadecimal digits}.
pub fn path_of(v: &Value) -> Result<Vec<u8>, Fail> {
    let raw = |o: &Map<String, Value>| o.get("raw").and_then(Value::as_str).and_then(unhex).filter(|_| o.len() == 1);
    match v {
        Value::String(s) if !s.contains('\0') => Ok(s.as_bytes().to_vec()),
        Value::Object(o) => raw(o).filter(|b| !b.contains(&0)).ok_or_else(|| Fail::protocol("A path is not valid.")),
        _ => Err(Fail::protocol("A path is not valid.")),
    }
}

/// The two names are one name for a system that ignores the case.
pub fn alike(a: &[u8], b: &[u8]) -> bool {
    a == b || matches!((std::str::from_utf8(a), std::str::from_utf8(b)), (Ok(a), Ok(b)) if a.to_uppercase() == b.to_uppercase())
}

/// The item with this name in a folder. `folds`: another case is good too, when no item has the exact name.
pub fn find(r: &Reader, refs: &Refs, name: &[u8], folds: bool) -> Result<Option<Item>, Fail> {
    let mut list = Listing::open(r, refs)?;
    let mut near = None;
    while let Some(i) = list.next(r)? {
        if i.name == name {
            return Ok(Some(i));
        }
        if folds && near.is_none() && alike(&i.name, name) {
            near = Some(i);
        }
    }
    Ok(near)
}

/// The item at a path of a version, and its real path. None: it is not in the version.
pub fn at_path(r: &Reader, root: &Refs, windows: bool, path: &[u8]) -> Result<Option<(Item, Vec<Vec<u8>>)>, Fail> {
    let sep = if windows { b'\\' } else { b'/' };
    let mut want: Vec<u8> = path.iter().map(|c| if windows && *c == b'/' { b'\\' } else { *c }).collect();
    while want.len() > 1 && want.last() == Some(&sep) {
        want.pop();
    }
    let trim = |b: &[u8]| -> usize { if b.len() > 1 && b.last() == Some(&sep) { b.len() - 1 } else { b.len() } };
    let same = |a: &[u8], b: &[u8]| a == b || (windows && alike(a, b));
    let mut list = Listing::open(r, root)?;
    // two sources can't be inside each other, so one of them is the start of the path
    while let Some(source) = list.next(r)? {
        let n = trim(&source.name);
        // the case of some letters changes the length in bytes, so the cut is at a separator, not at a length
        let cuts = std::iter::once(want.len()).chain(want.iter().enumerate().filter(|(_, c)| **c == sep).map(|(i, _)| i.max(1)));
        let Some(cut) = cuts.into_iter().find(|&c| same(&want[..c], &source.name[..n])) else { continue };
        let mut path = vec![source.name.clone()];
        let mut at = source;
        for name in want[cut..].split(|c| *c == sep).filter(|n| !n.is_empty()) {
            if at.what != What::Folder {
                return Ok(None);
            }
            let Some(next) = find(r, &at.data, name, windows)? else { return Ok(None) };
            path.push(next.name.clone());
            at = next;
        }
        return Ok(Some((at, path)));
    }
    Ok(None)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn items_come_back() {
        let mut i = Item::new(What::File, b"name \xED\xA0\x80".to_vec());
        i.size = u64::MAX;
        i.mtime = -5;
        i.attrs = 0x20;
        i.number = 77;
        i.data = Refs { deep: true, ids: vec![[3; 32], [4; 32]] };
        i.extras = vec![Extra { name: b":x:$DATA".to_vec(), size: 3, data: Refs { deep: false, ids: vec![[9; 32]] } }];
        let mut l = Item::new(What::Link, b"l".to_vec());
        l.link = vec![0, 1, 2];
        for x in [i, l] {
            let mut b = Vec::new();
            x.write(&mut b);
            let mut c = Cut(&b);
            let body = c.b().unwrap();
            assert_eq!(Item::read(body).unwrap(), x);
            // a later version adds members
            let more = [body, b"new"].concat();
            assert_eq!(Item::read(&more).unwrap(), x);
            for n in 0..body.len() {
                assert!(Item::read(&body[..n]).is_none());
            }
        }
        let r = Refs { deep: false, ids: vec![[1; 32]] };
        assert_eq!(Refs::from_json(&r.to_json()).unwrap(), r);
        assert!(unhex("0g").is_none() && unhex("0").is_none());
    }

    #[test]
    fn paths_of_rows() {
        assert_eq!(path_text(&[b"D:\\".to_vec(), b"a".to_vec(), b"b".to_vec()], b'\\'), b"D:\\a\\b");
        assert_eq!(path_text(&[b"D:\\x".to_vec(), b"a".to_vec()], b'\\'), b"D:\\x\\a");
        let mut row = json!({});
        put_path(&mut row, "path", b"a\xED\xA0\x80");
        assert_eq!(path_of(&json!({"raw": row["raw"]})).unwrap(), b"a\xED\xA0\x80");
        let mut row = json!({});
        put_path(&mut row, "path", "\u{e4}".as_bytes());
        assert!(row["raw"].is_null() && row["path"] == "\u{e4}");
        assert!(path_of(&json!({"raw": "zz"})).is_err() && path_of(&json!(3)).is_err());
    }
}
