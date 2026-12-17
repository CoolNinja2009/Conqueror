//! The pipe protocol between Conqueror and ConquerorRemote.exe (docs/notes/remote-protocol.md).
//!
//! A frame is a u32 length (little-endian) and a body of that many bytes. A body is a u16 kind, a u32 request id
//! and a payload. Integers are little-endian. A string is a u32 byte count and UTF-8 bytes. Bytes are a u32 count
//! and the bytes. The parser takes data from the app only, but it checks every length all the same: a parser
//! that cannot panic is easier to fuzz.

pub const VERSION: u16 = 1;
/// The largest body. A data chunk is at most CHUNK bytes, so this leaves room for the header.
pub const MAX_FRAME: usize = 4 << 20;
pub const CHUNK: usize = 1 << 20;
/// The longest string in a message (a path or a URL).
pub const MAX_STR: usize = 32 << 10;
/// The most entries in one ENTRIES frame.
pub const PAGE: usize = 2000;

// Requests (app -> process).
pub const HELLO: u16 = 1;
pub const PING: u16 = 2;
pub const CANCEL: u16 = 3;
pub const OPEN: u16 = 10;
pub const CLOSE: u16 = 11;
pub const LIST: u16 = 12;
pub const STAT: u16 = 13;
pub const READ: u16 = 14;
pub const WRITE: u16 = 15;
pub const MKDIR: u16 = 16;
pub const DELETE: u16 = 17;
pub const RENAME: u16 = 18;
pub const SET_CREDENTIAL: u16 = 19;
pub const FORGET_CREDENTIAL: u16 = 20;
pub const TRUST_HOST_KEY: u16 = 21;

// Replies (process -> app).
pub const HELLO_OK: u16 = 101;
pub const OK: u16 = 102;
pub const ERROR: u16 = 103;
pub const OPENED: u16 = 104;
pub const ENTRIES: u16 = 105;
pub const DATA: u16 = 106;
pub const STAT_OK: u16 = 107;
pub const AUTH_NEEDED: u16 = 108;
pub const HOST_KEY: u16 = 109;
pub const WRITTEN: u16 = 110;

// Error codes in ERROR.
pub const E_PROTOCOL: u16 = 1;
pub const E_NOT_FOUND: u16 = 2;
pub const E_DENIED: u16 = 3;
pub const E_AUTH: u16 = 4;
pub const E_OFFLINE: u16 = 5;
pub const E_UNSUPPORTED: u16 = 6;
pub const E_EXISTS: u16 = 7;
pub const E_CANCELLED: u16 = 8;
pub const E_INTERNAL: u16 = 9;
pub const E_BAD_URL: u16 = 10;
pub const E_NO_LOCATION: u16 = 11;
pub const E_HOST_KEY: u16 = 12;

// Capabilities in OPENED: what a location supports. The app hides or disables the rest.
pub const CAP_READ: u32 = 1;
pub const CAP_WRITE: u32 = 2;
pub const CAP_MKDIR: u32 = 4;
pub const CAP_DELETE: u32 = 8;
pub const CAP_RENAME: u32 = 16;
pub const CAP_READ_RANGE: u32 = 32; // READ at any offset (resumes a download)
pub const CAP_MTIME: u32 = 64; // entries carry modification times
/// The location could not connect: it shows the last listings that the process kept, read-only.
pub const CAP_OFFLINE: u32 = 1 << 30;

// Entry kinds.
pub const KIND_FILE: u8 = 0;
pub const KIND_DIR: u8 = 1;
pub const KIND_LINK: u8 = 2;

// Entry flags.
pub const F_READONLY: u32 = 1;
pub const F_HIDDEN: u32 = 2;

// WRITE flags.
pub const W_BEGIN: u8 = 1; // the first chunk: start a new upload (offset must be 0)
pub const W_END: u8 = 2; // the last chunk: commit the upload to the location

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Entry {
    pub name: String,
    pub kind: u8,
    pub size: u64,
    /// Milliseconds since 1970-01-01 UTC; 0 when not known.
    pub mtime: i64,
    pub flags: u32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Request {
    Hello { min: u16, max: u16, client: String },
    Ping,
    Cancel { target: u32 },
    Open { url: String },
    Close { loc: u32 },
    List { loc: u32, path: String },
    Stat { loc: u32, path: String },
    Read { loc: u32, path: String, offset: u64, len: u64 },
    Write { loc: u32, path: String, offset: u64, flags: u8, data: Vec<u8> },
    Mkdir { loc: u32, path: String },
    Delete { loc: u32, path: String, recursive: bool },
    Rename { loc: u32, from: String, to: String },
    SetCredential { url: String, user: String, secret: String, save: bool },
    ForgetCredential { url: String },
    TrustHostKey { url: String, fingerprint: String },
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Reply {
    HelloOk { version: u16, server: String, pid: u32 },
    Ok,
    Error { code: u16, message: String },
    Opened { loc: u32, caps: u32, home: String, display: String },
    Entries { entries: Vec<Entry>, more: bool, offline: bool },
    Data { offset: u64, eof: bool, data: Vec<u8> },
    StatOk(Entry),
    AuthNeeded { user: String, display: String },
    HostKey { fingerprint: String, changed: bool },
    Written { size: u64 },
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct BadMessage;

/// A reader over one body. Each call checks the length, so a short or hostile body gives an error, not a panic.
pub struct Reader<'a> {
    buf: &'a [u8],
    pos: usize,
}

impl<'a> Reader<'a> {
    pub fn new(buf: &'a [u8]) -> Self {
        Reader { buf, pos: 0 }
    }
    fn take(&mut self, n: usize) -> Result<&'a [u8], BadMessage> {
        let end = self.pos.checked_add(n).ok_or(BadMessage)?;
        let s = self.buf.get(self.pos..end).ok_or(BadMessage)?;
        self.pos = end;
        Ok(s)
    }
    pub fn u8(&mut self) -> Result<u8, BadMessage> {
        Ok(self.take(1)?[0])
    }
    pub fn u16(&mut self) -> Result<u16, BadMessage> {
        let b = self.take(2)?;
        Ok(u16::from_le_bytes([b[0], b[1]]))
    }
    pub fn u32(&mut self) -> Result<u32, BadMessage> {
        let b = self.take(4)?;
        Ok(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }
    pub fn u64(&mut self) -> Result<u64, BadMessage> {
        let b = self.take(8)?;
        let mut a = [0u8; 8];
        a.copy_from_slice(b);
        Ok(u64::from_le_bytes(a))
    }
    pub fn i64(&mut self) -> Result<i64, BadMessage> {
        Ok(self.u64()? as i64)
    }
    pub fn bool(&mut self) -> Result<bool, BadMessage> {
        match self.u8()? {
            0 => Ok(false),
            1 => Ok(true),
            _ => Err(BadMessage),
        }
    }
    pub fn bytes(&mut self, max: usize) -> Result<Vec<u8>, BadMessage> {
        let n = self.u32()? as usize;
        if n > max {
            return Err(BadMessage);
        }
        Ok(self.take(n)?.to_vec())
    }
    pub fn str(&mut self) -> Result<String, BadMessage> {
        let n = self.u32()? as usize;
        if n > MAX_STR {
            return Err(BadMessage);
        }
        let s = std::str::from_utf8(self.take(n)?).map_err(|_| BadMessage)?;
        if s.contains('\0') {
            return Err(BadMessage);
        }
        Ok(s.to_owned())
    }
    pub fn end(&self) -> Result<(), BadMessage> {
        if self.pos == self.buf.len() {
            Ok(())
        } else {
            Err(BadMessage)
        }
    }
}

#[derive(Default)]
pub struct Writer {
    pub buf: Vec<u8>,
}

impl Writer {
    pub fn u8(&mut self, v: u8) -> &mut Self {
        self.buf.push(v);
        self
    }
    pub fn u16(&mut self, v: u16) -> &mut Self {
        self.buf.extend_from_slice(&v.to_le_bytes());
        self
    }
    pub fn u32(&mut self, v: u32) -> &mut Self {
        self.buf.extend_from_slice(&v.to_le_bytes());
        self
    }
    pub fn u64(&mut self, v: u64) -> &mut Self {
        self.buf.extend_from_slice(&v.to_le_bytes());
        self
    }
    pub fn bool(&mut self, v: bool) -> &mut Self {
        self.u8(v as u8)
    }
    pub fn bytes(&mut self, v: &[u8]) -> &mut Self {
        self.u32(v.len() as u32);
        self.buf.extend_from_slice(v);
        self
    }
    pub fn str(&mut self, v: &str) -> &mut Self {
        // A string longer than MAX_STR can not be read back: cut it at a character boundary.
        let mut n = v.len().min(MAX_STR);
        while !v.is_char_boundary(n) {
            n -= 1;
        }
        self.bytes(&v.as_bytes()[..n])
    }
}

fn entry(r: &mut Reader) -> Result<Entry, BadMessage> {
    Ok(Entry { name: r.str()?, kind: r.u8()?, size: r.u64()?, mtime: r.i64()?, flags: r.u32()? })
}

fn put_entry(w: &mut Writer, e: &Entry) {
    w.str(&e.name).u8(e.kind).u64(e.size).u64(e.mtime as u64).u32(e.flags);
}

/// Splits a body into its kind, its id and its payload.
pub fn header(body: &[u8]) -> Result<(u16, u32, &[u8]), BadMessage> {
    let mut r = Reader::new(body);
    let kind = r.u16()?;
    let id = r.u32()?;
    Ok((kind, id, &body[6..]))
}

/// Reads a request body (kind, id and payload).
pub fn parse_request(body: &[u8]) -> Result<(u32, Request), BadMessage> {
    let (kind, id, payload) = header(body)?;
    let mut r = Reader::new(payload);
    let req = match kind {
        HELLO => Request::Hello { min: r.u16()?, max: r.u16()?, client: r.str()? },
        PING => Request::Ping,
        CANCEL => Request::Cancel { target: r.u32()? },
        OPEN => Request::Open { url: r.str()? },
        CLOSE => Request::Close { loc: r.u32()? },
        LIST => Request::List { loc: r.u32()?, path: r.str()? },
        STAT => Request::Stat { loc: r.u32()?, path: r.str()? },
        READ => Request::Read { loc: r.u32()?, path: r.str()?, offset: r.u64()?, len: r.u64()? },
        WRITE => Request::Write { loc: r.u32()?, path: r.str()?, offset: r.u64()?, flags: r.u8()?, data: r.bytes(CHUNK)? },
        MKDIR => Request::Mkdir { loc: r.u32()?, path: r.str()? },
        DELETE => Request::Delete { loc: r.u32()?, path: r.str()?, recursive: r.bool()? },
        RENAME => Request::Rename { loc: r.u32()?, from: r.str()?, to: r.str()? },
        SET_CREDENTIAL => Request::SetCredential { url: r.str()?, user: r.str()?, secret: r.str()?, save: r.bool()? },
        FORGET_CREDENTIAL => Request::ForgetCredential { url: r.str()? },
        TRUST_HOST_KEY => Request::TrustHostKey { url: r.str()?, fingerprint: r.str()? },
        _ => return Err(BadMessage),
    };
    r.end()?;
    Ok((id, req))
}

/// Writes a request body (for tests and the fuzz targets; the app has its own writer in C).
pub fn write_request(id: u32, req: &Request) -> Vec<u8> {
    let mut w = Writer::default();
    let kind = match req {
        Request::Hello { .. } => HELLO,
        Request::Ping => PING,
        Request::Cancel { .. } => CANCEL,
        Request::Open { .. } => OPEN,
        Request::Close { .. } => CLOSE,
        Request::List { .. } => LIST,
        Request::Stat { .. } => STAT,
        Request::Read { .. } => READ,
        Request::Write { .. } => WRITE,
        Request::Mkdir { .. } => MKDIR,
        Request::Delete { .. } => DELETE,
        Request::Rename { .. } => RENAME,
        Request::SetCredential { .. } => SET_CREDENTIAL,
        Request::ForgetCredential { .. } => FORGET_CREDENTIAL,
        Request::TrustHostKey { .. } => TRUST_HOST_KEY,
    };
    w.u16(kind).u32(id);
    match req {
        Request::Hello { min, max, client } => {
            w.u16(*min).u16(*max).str(client);
        }
        Request::Ping => {}
        Request::Cancel { target } => {
            w.u32(*target);
        }
        Request::Open { url } => {
            w.str(url);
        }
        Request::Close { loc } => {
            w.u32(*loc);
        }
        Request::List { loc, path } | Request::Stat { loc, path } | Request::Mkdir { loc, path } => {
            w.u32(*loc).str(path);
        }
        Request::Read { loc, path, offset, len } => {
            w.u32(*loc).str(path).u64(*offset).u64(*len);
        }
        Request::Write { loc, path, offset, flags, data } => {
            w.u32(*loc).str(path).u64(*offset).u8(*flags).bytes(data);
        }
        Request::Delete { loc, path, recursive } => {
            w.u32(*loc).str(path).bool(*recursive);
        }
        Request::Rename { loc, from, to } => {
            w.u32(*loc).str(from).str(to);
        }
        Request::SetCredential { url, user, secret, save } => {
            w.str(url).str(user).str(secret).bool(*save);
        }
        Request::ForgetCredential { url } => {
            w.str(url);
        }
        Request::TrustHostKey { url, fingerprint } => {
            w.str(url).str(fingerprint);
        }
    }
    w.buf
}

/// Writes a reply body.
pub fn write_reply(id: u32, reply: &Reply) -> Vec<u8> {
    let mut w = Writer::default();
    match reply {
        Reply::HelloOk { version, server, pid } => {
            w.u16(HELLO_OK).u32(id).u16(*version).str(server).u32(*pid);
        }
        Reply::Ok => {
            w.u16(OK).u32(id);
        }
        Reply::Error { code, message } => {
            w.u16(ERROR).u32(id).u16(*code).str(message);
        }
        Reply::Opened { loc, caps, home, display } => {
            w.u16(OPENED).u32(id).u32(*loc).u32(*caps).str(home).str(display);
        }
        Reply::Entries { entries, more, offline } => {
            w.u16(ENTRIES).u32(id).bool(*more).bool(*offline).u32(entries.len() as u32);
            for e in entries {
                put_entry(&mut w, e);
            }
        }
        Reply::Data { offset, eof, data } => {
            w.u16(DATA).u32(id).u64(*offset).bool(*eof).bytes(data);
        }
        Reply::StatOk(e) => {
            w.u16(STAT_OK).u32(id);
            put_entry(&mut w, e);
        }
        Reply::AuthNeeded { user, display } => {
            w.u16(AUTH_NEEDED).u32(id).str(user).str(display);
        }
        Reply::HostKey { fingerprint, changed } => {
            w.u16(HOST_KEY).u32(id).str(fingerprint).bool(*changed);
        }
        Reply::Written { size } => {
            w.u16(WRITTEN).u32(id).u64(*size);
        }
    }
    w.buf
}

/// Reads a reply body (for tests and the fuzz targets).
pub fn parse_reply(body: &[u8]) -> Result<(u32, Reply), BadMessage> {
    let (kind, id, payload) = header(body)?;
    let mut r = Reader::new(payload);
    let reply = match kind {
        HELLO_OK => Reply::HelloOk { version: r.u16()?, server: r.str()?, pid: r.u32()? },
        OK => Reply::Ok,
        ERROR => Reply::Error { code: r.u16()?, message: r.str()? },
        OPENED => Reply::Opened { loc: r.u32()?, caps: r.u32()?, home: r.str()?, display: r.str()? },
        ENTRIES => {
            let more = r.bool()?;
            let offline = r.bool()?;
            let n = r.u32()? as usize;
            if n > PAGE {
                return Err(BadMessage);
            }
            let mut entries = Vec::with_capacity(n);
            for _ in 0..n {
                entries.push(entry(&mut r)?);
            }
            Reply::Entries { entries, more, offline }
        }
        DATA => Reply::Data { offset: r.u64()?, eof: r.bool()?, data: r.bytes(CHUNK)? },
        STAT_OK => Reply::StatOk(entry(&mut r)?),
        AUTH_NEEDED => Reply::AuthNeeded { user: r.str()?, display: r.str()? },
        HOST_KEY => Reply::HostKey { fingerprint: r.str()?, changed: r.bool()? },
        WRITTEN => Reply::Written { size: r.u64()? },
        _ => return Err(BadMessage),
    };
    r.end()?;
    Ok((id, reply))
}

/// A path in a location: "/" or "/a/b", with no empty, "." or ".." parts and no backslash. The app sends paths
/// in this form; the process refuses any other form, so a path can not climb out of the location's root.
pub fn check_path(p: &str) -> bool {
    if p == "/" {
        return true;
    }
    if !p.starts_with('/') || p.ends_with('/') || p.contains('\\') {
        return false;
    }
    p[1..].split('/').all(|part| !part.is_empty() && part != "." && part != "..")
}

/// The parent of a checked path ("/" for "/a").
pub fn parent(p: &str) -> &str {
    match p.rfind('/') {
        Some(0) | None => "/",
        Some(i) => &p[..i],
    }
}

/// The last part of a checked path ("" for "/").
pub fn file_name(p: &str) -> &str {
    p.rsplit('/').next().unwrap_or("")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn requests_round_trip() {
        let all = vec![
            Request::Hello { min: 1, max: 1, client: "Conqueror".into() },
            Request::Ping,
            Request::Cancel { target: 7 },
            Request::Open { url: "sftp://me@host:2222/home".into() },
            Request::List { loc: 1, path: "/a/b".into() },
            Request::Read { loc: 1, path: "/x".into(), offset: 5, len: 100 },
            Request::Write { loc: 2, path: "/y".into(), offset: 0, flags: W_BEGIN | W_END, data: vec![1, 2, 3] },
            Request::Delete { loc: 3, path: "/z".into(), recursive: true },
            Request::Rename { loc: 3, from: "/a".into(), to: "/b".into() },
            Request::SetCredential { url: "ftp://h".into(), user: "u".into(), secret: "p".into(), save: false },
        ];
        for (i, r) in all.iter().enumerate() {
            let body = write_request(i as u32, r);
            assert_eq!(parse_request(&body), Ok((i as u32, r.clone())));
            // Every cut body fails, and so does a body with a byte more.
            for n in 0..body.len() {
                assert!(parse_request(&body[..n]).is_err());
            }
            let mut longer = body.clone();
            longer.push(0);
            assert!(parse_request(&longer).is_err());
        }
    }

    #[test]
    fn replies_round_trip() {
        let e = Entry { name: "ä.txt".into(), kind: KIND_FILE, size: 3, mtime: 1_700_000_000_000, flags: F_HIDDEN };
        let all = vec![
            Reply::HelloOk { version: 1, server: "ConquerorRemote 0.1".into(), pid: 42 },
            Reply::Error { code: E_NOT_FOUND, message: "no".into() },
            Reply::Entries { entries: vec![e.clone(), e.clone()], more: true, offline: false },
            Reply::Data { offset: 9, eof: true, data: vec![0; 10] },
            Reply::StatOk(e),
            Reply::HostKey { fingerprint: "SHA256:abc".into(), changed: true },
        ];
        for (i, r) in all.iter().enumerate() {
            let body = write_reply(i as u32, r);
            assert_eq!(parse_reply(&body), Ok((i as u32, r.clone())));
        }
    }

    #[test]
    fn bad_bodies() {
        assert!(parse_request(&[]).is_err());
        assert!(parse_request(&[0xff, 0xff, 0, 0, 0, 0]).is_err());
        // A string that says it is longer than the body.
        let mut w = Writer::default();
        w.u16(OPEN).u32(1).u32(1000);
        assert!(parse_request(&w.buf).is_err());
        // A string with a NUL, and one that is not UTF-8.
        let mut w = Writer::default();
        w.u16(OPEN).u32(1).bytes(b"a\0b");
        assert!(parse_request(&w.buf).is_err());
        let mut w = Writer::default();
        w.u16(OPEN).u32(1).bytes(&[0xc3]);
        assert!(parse_request(&w.buf).is_err());
        // A bool that is not 0 or 1.
        let mut w = Writer::default();
        w.u16(DELETE).u32(1).u32(1).str("/a").u8(2);
        assert!(parse_request(&w.buf).is_err());
    }

    #[test]
    fn paths() {
        for ok in ["/", "/a", "/a/b c", "/ä/.hidden"] {
            assert!(check_path(ok), "{ok}");
        }
        for bad in ["", "a", "/a/", "//a", "/a/../b", "/..", "/.", "/a\\b", "/a//b"] {
            assert!(!check_path(bad), "{bad}");
        }
        assert_eq!(parent("/a/b"), "/a");
        assert_eq!(parent("/a"), "/");
        assert_eq!(file_name("/a/b"), "b");
    }
}
