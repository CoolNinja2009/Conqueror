//! A small and strict reader and editor of a registry hive file ("regf"), for the SYSTEM hive of a Windows that does not run.
//!
//! It changes no size and allocates nothing. It can do two things: give an existing DWORD a new value, and remove all values of a key.
//! It refuses a hive that Windows did not close correctly (the two sequence numbers differ): the changes of such a hive are partly in its
//! log files, and this reader does not read them (write/newpc_logs.rs lets Windows replay them on a copy). All offsets are checked, so a damaged hive gives an error and never a panic.

/// The header. The hive bins start behind it, and all cell offsets count from there.
const BASE: usize = 4096;
/// The most items of one list, and the most cells that one search visits.
const MOST: usize = 100_000;
/// "No cell".
const NONE: u32 = u32::MAX;

pub const REG_EXPAND_SZ: u32 = 2;
pub const REG_SZ: u32 = 1;
pub const REG_DWORD: u32 = 4;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Error {
    /// The bytes are not a hive, or it is damaged.
    Damaged(&'static str),
    /// Windows did not close the hive correctly.
    Dirty,
}
impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Error::Damaged(what) => write!(f, "The registry file is damaged ({what})."),
            Error::Dirty => f.write_str("Windows didn't close the registry file correctly, and a part of its changes is in its log files."),
        }
    }
}

type Result<T> = std::result::Result<T, Error>;
const fn bad(what: &'static str) -> Error {
    Error::Damaged(what)
}

pub struct Hive {
    data: Vec<u8>,
    /// The end of the hive bins in `data`.
    end: usize,
    changed: bool,
}

/// A key: the place of its cell content.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Key(usize);

#[derive(Debug, Clone, Copy)]
struct Value {
    /// The content of the `vk` cell.
    at: usize,
}

fn u16at(d: &[u8], at: usize) -> Result<u16> {
    d.get(at..at + 2).map(|b| u16::from_le_bytes([b[0], b[1]])).ok_or(bad("short"))
}
fn u32at(d: &[u8], at: usize) -> Result<u32> {
    d.get(at..at + 4).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]])).ok_or(bad("short"))
}

/// The checksum of the header: the XOR of its first 127 numbers.
pub fn checksum(head: &[u8]) -> u32 {
    let sum = head[..508].chunks_exact(4).fold(0, |s, c| s ^ u32::from_le_bytes([c[0], c[1], c[2], c[3]]));
    match sum {
        0 => 1,
        u32::MAX => u32::MAX - 1,
        s => s,
    }
}

/// A name of a key or a value: one byte for each character, or UTF-16.
fn name_of(b: &[u8], small: bool) -> String {
    if small {
        b.iter().map(|c| char::from(*c)).collect()
    } else {
        String::from_utf16_lossy(&b.chunks_exact(2).map(|c| u16::from_le_bytes([c[0], c[1]])).collect::<Vec<_>>())
    }
}
fn same_name(a: &str, b: &str) -> bool {
    a.to_lowercase() == b.to_lowercase()
}

impl Hive {
    pub fn open(data: Vec<u8>) -> Result<Hive> {
        if data.len() < BASE + 32 || &data[..4] != b"regf" {
            return Err(bad("no regf mark"));
        }
        if u32at(&data, 508)? != checksum(&data) {
            return Err(Error::Dirty);
        }
        if u32at(&data, 4)? != u32at(&data, 8)? {
            return Err(Error::Dirty);
        }
        if u32at(&data, 20)? != 1 || !(3..=6).contains(&u32at(&data, 24)?) || u32at(&data, 28)? != 0 || u32at(&data, 32)? != 1 {
            return Err(bad("unknown version"));
        }
        let bins = u32at(&data, 40)? as usize;
        if bins == 0 || !bins.is_multiple_of(4096) || bins > data.len() - BASE || &data[BASE..BASE + 4] != b"hbin" {
            return Err(bad("size of the hive bins"));
        }
        Ok(Hive { end: BASE + bins, data, changed: false })
    }

    /// The content of an allocated cell: its place and its length.
    fn cell(&self, offset: u32) -> Result<(usize, usize)> {
        let at = (offset as usize).checked_add(BASE).filter(|a| a.is_multiple_of(8) && *a + 4 <= self.end).ok_or(bad("cell offset"))?;
        let size = i32::from_le_bytes([self.data[at], self.data[at + 1], self.data[at + 2], self.data[at + 3]]);
        // a negative size is an allocated cell
        let length = if size < 0 { size.unsigned_abs() as usize } else { return Err(bad("free cell in use")) };
        if length < 8 || !length.is_multiple_of(8) || length > self.end - at {
            return Err(bad("cell size"));
        }
        Ok((at + 4, length - 4))
    }

    /// The `nk` cell at an offset.
    fn key(&self, offset: u32) -> Result<Key> {
        let (at, len) = self.cell(offset)?;
        if len < 76 || &self.data[at..at + 2] != b"nk" || 76 + usize::from(u16at(&self.data, at + 72)?) > len {
            return Err(bad("key"));
        }
        Ok(Key(at))
    }

    pub fn root(&self) -> Result<Key> {
        self.key(u32at(&self.data, 36)?)
    }

    fn name(&self, k: Key) -> Result<String> {
        let len = usize::from(u16at(&self.data, k.0 + 72)?);
        let small = u16at(&self.data, k.0 + 2)? & 0x20 != 0;
        Ok(name_of(&self.data[k.0 + 76..k.0 + 76 + len], small))
    }

    /// The key cells of a subkey list. `deep`: a list of lists can't hold another list of lists.
    fn list(&self, offset: u32, deep: bool, out: &mut Vec<u32>) -> Result<()> {
        let (at, len) = self.cell(offset)?;
        if len < 4 {
            return Err(bad("subkey list"));
        }
        let count = usize::from(u16at(&self.data, at + 2)?);
        let sig = &self.data[at..at + 2];
        let step = match sig {
            b"lf" | b"lh" => 8,
            b"li" => 4,
            b"ri" if !deep => 4,
            _ => return Err(bad("subkey list")),
        };
        if 4 + count * step > len || out.len() + count > MOST {
            return Err(bad("subkey list"));
        }
        for i in 0..count {
            let child = u32at(&self.data, at + 4 + i * step)?;
            if sig == b"ri" {
                self.list(child, true, out)?;
            } else {
                out.push(child);
            }
        }
        Ok(())
    }

    /// The direct subkey with this name. The case of the letters is not important.
    pub fn child(&self, k: Key, name: &str) -> Result<Option<Key>> {
        if u32at(&self.data, k.0 + 20)? == 0 {
            return Ok(None);
        }
        let mut all = Vec::new();
        self.list(u32at(&self.data, k.0 + 28)?, false, &mut all)?;
        for offset in all {
            let c = self.key(offset)?;
            if same_name(&self.name(c)?, name) {
                return Ok(Some(c));
            }
        }
        Ok(None)
    }

    /// A key by its path from the root, with "\" between the names.
    pub fn open_key(&self, path: &str) -> Result<Option<Key>> {
        let mut k = self.root()?;
        for part in path.split('\\').filter(|p| !p.is_empty()) {
            match self.child(k, part)? {
                Some(c) => k = c,
                None => return Ok(None),
            }
        }
        Ok(Some(k))
    }

    /// The place of the value list of a key, and the count of its values.
    fn value_list(&self, k: Key) -> Result<Option<(usize, usize)>> {
        let count = u32at(&self.data, k.0 + 36)? as usize;
        if count == 0 {
            return Ok(None);
        }
        let (at, len) = self.cell(u32at(&self.data, k.0 + 40)?)?;
        if count > MOST || count * 4 > len {
            return Err(bad("value list"));
        }
        Ok(Some((at, count)))
    }

    fn value_at(&self, offset: u32) -> Result<Value> {
        let (at, len) = self.cell(offset)?;
        if len < 20 || &self.data[at..at + 2] != b"vk" || 20 + usize::from(u16at(&self.data, at + 2)?) > len {
            return Err(bad("value"));
        }
        Ok(Value { at })
    }

    fn value(&self, k: Key, name: &str) -> Result<Option<Value>> {
        let Some((list, count)) = self.value_list(k)? else { return Ok(None) };
        for i in 0..count {
            let v = self.value_at(u32at(&self.data, list + i * 4)?)?;
            let len = usize::from(u16at(&self.data, v.at + 2)?);
            let small = u16at(&self.data, v.at + 16)? & 1 != 0;
            if same_name(&name_of(&self.data[v.at + 20..v.at + 20 + len], small), name) {
                return Ok(Some(v));
            }
        }
        Ok(None)
    }

    /// The place and the length of the data of a value. None: the data is in more than one cell.
    fn data_of(&self, v: Value) -> Result<Option<(usize, usize)>> {
        let size = u32at(&self.data, v.at + 4)?;
        // the top bit: the data is in the field of the offset
        if size & 0x8000_0000 != 0 {
            let n = (size & 0x7FFF_FFFF) as usize;
            return if n <= 4 { Ok(Some((v.at + 8, n))) } else { Err(bad("value data")) };
        }
        let n = size as usize;
        if n == 0 {
            return Ok(Some((v.at, 0)));
        }
        if n > 16344 {
            return Ok(None);
        }
        let (at, len) = self.cell(u32at(&self.data, v.at + 8)?)?;
        if n > len {
            return Err(bad("value data"));
        }
        Ok(Some((at, n)))
    }

    /// The place of the four bytes of a DWORD value. None: the key has no such value, or it has another type.
    fn dword_place(&self, k: Key, name: &str) -> Result<Option<usize>> {
        let Some(v) = self.value(k, name)? else { return Ok(None) };
        if u32at(&self.data, v.at + 12)? != REG_DWORD {
            return Ok(None);
        }
        Ok(self.data_of(v)?.filter(|d| d.1 == 4).map(|d| d.0))
    }

    pub fn dword(&self, k: Key, name: &str) -> Result<Option<u32>> {
        self.dword_place(k, name)?.map(|at| u32at(&self.data, at)).transpose()
    }

    /// A text value (REG_SZ or REG_EXPAND_SZ).
    pub fn text(&self, k: Key, name: &str) -> Result<Option<String>> {
        let Some(v) = self.value(k, name)? else { return Ok(None) };
        if ![REG_SZ, REG_EXPAND_SZ].contains(&u32at(&self.data, v.at + 12)?) {
            return Ok(None);
        }
        Ok(self.data_of(v)?.map(|(at, n)| name_of(&self.data[at..at + n], false).trim_end_matches('\0').to_string()))
    }

    /// The count of values of a key.
    pub fn values(&self, k: Key) -> Result<usize> {
        Ok(self.value_list(k)?.map_or(0, |v| v.1))
    }

    /// Gives an existing DWORD a new value, in place. False: there is no such DWORD.
    pub fn set_dword(&mut self, k: Key, name: &str, value: u32) -> Result<bool> {
        let Some(at) = self.dword_place(k, name)? else { return Ok(false) };
        self.data[at..at + 4].copy_from_slice(&value.to_le_bytes());
        self.changed = true;
        Ok(true)
    }

    /// Marks an allocated cell as free.
    fn free(&mut self, content: usize, length: usize) {
        self.data[content - 4..content].copy_from_slice(&((length + 4) as u32).to_le_bytes());
    }

    /// Removes all values of a key. All cells are checked before the first change.
    pub fn delete_values(&mut self, k: Key) -> Result<usize> {
        let Some((list, count)) = self.value_list(k)? else { return Ok(0) };
        let mut cells = vec![self.cell(u32at(&self.data, k.0 + 40)?)?];
        for i in 0..count {
            let offset = u32at(&self.data, list + i * 4)?;
            let v = self.value_at(offset)?;
            cells.push(self.cell(offset)?);
            let size = u32at(&self.data, v.at + 4)?;
            // data in more than one cell stays: it is lost space and no damage
            if size & 0x8000_0000 == 0 && size > 0 && size <= 16344 {
                cells.push(self.cell(u32at(&self.data, v.at + 8)?)?);
            }
        }
        cells.sort_unstable();
        // one cell in two roles is damage, and a free of it can harm the other role
        if cells.windows(2).any(|w| w[0].0 + w[0].1 > w[1].0) {
            return Err(bad("cells overlap"));
        }
        for (at, len) in cells {
            self.free(at, len);
        }
        self.data[k.0 + 36..k.0 + 40].copy_from_slice(&0u32.to_le_bytes());
        self.data[k.0 + 40..k.0 + 44].copy_from_slice(&NONE.to_le_bytes());
        self.changed = true;
        Ok(count)
    }

    /// The bytes of the hive. After a change, both sequence numbers are one higher and the checksum is new.
    pub fn finish(mut self) -> Vec<u8> {
        if self.changed {
            let next = u32::from_le_bytes([self.data[4], self.data[5], self.data[6], self.data[7]]).wrapping_add(1).to_le_bytes();
            self.data[4..8].copy_from_slice(&next);
            self.data[8..12].copy_from_slice(&next);
            let sum = checksum(&self.data).to_le_bytes();
            self.data[508..512].copy_from_slice(&sum);
        }
        self.data
    }
}
