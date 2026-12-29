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
/// The phones and other devices that are connected now (adb and MTP). The reply is NET_TEXT.
pub const DEVICES: u16 = 22;
// The Conqueror network (docs/notes/network-protocol.md). An older process answers these with E_PROTOCOL.
pub const NET_STATUS: u16 = 40;
pub const NET_SETUP: u16 = 41;
pub const NET_UNLOCK: u16 = 42;
pub const NET_LOCK: u16 = 43;
pub const NET_CONFIRM: u16 = 44;
pub const NET_SET: u16 = 45;
pub const NET_RECOVERY: u16 = 46;
pub const NET_RESTORE: u16 = 47;
pub const NET_RESET: u16 = 48;
pub const NET_WATCH: u16 = 50;
pub const NET_PAIR: u16 = 51;
pub const NET_PAIR_ANSWER: u16 = 52;
pub const NET_SEND: u16 = 53;
pub const NET_OFFER_ANSWER: u16 = 54;
pub const NET_FORGET: u16 = 55;
pub const NET_TRANSFER_CANCEL: u16 = 56;
pub const NET_SHARES: u16 = 57;
pub const NET_SHARE_SET: u16 = 58;
pub const NET_SHARE_ALLOW: u16 = 59;
pub const NET_GUEST_CODE: u16 = 60;
pub const NET_GUEST_JOIN: u16 = 61;
pub const NET_SYNC_SET: u16 = 62;
pub const NET_PROGRESS_PUT: u16 = 63;
pub const NET_COMMAND: u16 = 64;
pub const NET_STREAM: u16 = 65;
pub const NET_ADD_ADDRESS: u16 = 66;
pub const NET_LOCALSEND: u16 = 67;
pub const NET_NOTICE: u16 = 68;
// Downloads (docs/plans/m12-downloads.md, section 5).
pub const DL_ADD: u16 = 70;
pub const DL_WATCH: u16 = 71;
pub const DL_CTRL: u16 = 72;
pub const DL_DETAIL: u16 = 73;
pub const DL_SET: u16 = 74;
pub const DL_CHOOSE: u16 = 75;
pub const DL_OPTIONS: u16 = 76;
/// The most links in one DL_CHOOSE.
pub const DL_MAX_CHOOSE: usize = 1000;

/// Start over the network (docs/notes/netboot-protocol.md): u8 op and three strings. The reply is NET_TEXT.
pub const NETBOOT: u16 = 80;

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
pub const NET_STATE: u16 = 120;
pub const NET_RECOVERY_CODE: u16 = 121;
pub const NET_EVENT: u16 = 122;
pub const NET_STARTED: u16 = 123;
pub const NET_TEXT: u16 = 124;
pub const NET_SHARE_LIST: u16 = 125;
pub const DL_EVENT: u16 = 130;

// NET_EVENT kinds.
pub const EV_PEER: u8 = 1;
pub const EV_PEER_GONE: u8 = 2;
pub const EV_PAIR_CODE: u8 = 3;
pub const EV_PAIR_DONE: u8 = 4;
pub const EV_OFFER: u8 = 5;
pub const EV_PROGRESS: u8 = 6;
pub const EV_TRANSFER_DONE: u8 = 7;
pub const EV_STATE: u8 = 8;
/// Watch progress from a peer: text = the key (file name and size), a = position, b = duration (ms), extra = when
/// (Unix ms). The start of NET_WATCH sends the kept records, with no device.
pub const EV_PROGRESS_SYNC: u8 = 9;
/// A peer runs a command here: text = the command line. The peer's allowlist has its first word.
pub const EV_COMMAND: u8 = 10;
/// A guest joined a share with a guest code: name = the guest, text = the share.
pub const EV_GUEST: u8 = 11;
/// A notice about a finished job from a peer: device, name, text (plain text in one line, to show only).
pub const EV_NOTICE: u8 = 12;

// NET_EVENT flags.
pub const PF_PAIRED: u32 = 1;
pub const PF_ONLINE: u32 = 2;
pub const PF_KEY_CHANGED: u32 = 4;
pub const PF_NAME_CHANGED: u32 = 8;
/// EV_PAIR_CODE: this side started the pairing. EV_PROGRESS, EV_TRANSFER_DONE: this side sends.
pub const PF_MINE: u32 = 16;
/// EV_PAIR_DONE, EV_TRANSFER_DONE: it worked.
pub const PF_OK: u32 = 32;
/// EV_PEER: a computer whose share this computer joined with a guest code (not paired).
pub const PF_HOST: u32 = 64;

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
/// A change that needs the password again: send NET_CONFIRM, then the request again.
pub const E_NEEDS_PASSWORD: u16 = 13;
/// The network identity is locked, or there is no identity (no setup).
pub const E_LOCKED: u16 = 14;
/// Input that the request can not use (a short password, an empty user name). The message says why.
pub const E_INVALID: u16 = 15;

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
    Devices,
    Netboot { op: u8, a: String, b: String, c: String },
    NetStatus,
    NetSetup { user: String, password: String, visibility: u8, private_only: bool, hello: bool },
    /// An empty password: unlock with Windows Hello.
    NetUnlock { password: String },
    NetLock,
    NetConfirm { password: String },
    NetSet { visibility: u8, private_only: bool, hello: bool },
    NetRecovery { path: String },
    NetRestore { path: String, code: String, password: String },
    NetReset,
    /// Replies NET_EVENT until CANCEL: first one EV_PEER for each known peer, then each change.
    NetWatch,
    NetPair { device: String },
    NetPairAnswer { id: u32, ok: bool },
    NetSend { device: String, paths: Vec<String> },
    NetOfferAnswer { id: u32, ok: bool },
    NetForget { device: String },
    NetTransferCancel { id: u32 },
    /// Replies NET_SHARE_LIST.
    NetShares,
    /// Adds or changes a share; an empty root removes it. Needs CONFIRM.
    NetShareSet { name: String, root: String },
    /// who: "dev:<device>" or "key:<public key>"; perm 0 removes the permission. Needs CONFIRM.
    NetShareAllow { share: String, who: String, name: String, perm: u8 },
    /// A guest code for a share: replies NET_TEXT with the code. Needs CONFIRM.
    NetGuestCode { share: String, perm: u8 },
    /// Joins a share of a computer with a guest code: replies NET_TEXT with the name of the computer.
    NetGuestJoin { device: String, code: String },
    /// The sync options of a paired computer (OPT_*) and its command allowlist. Commands need CONFIRM.
    NetSyncSet { device: String, opts: u32, allow: String },
    /// Watch progress of this computer: sent to the peers with progress sync on.
    NetProgressPut { key: String, pos: u64, dur: u64, at: u64 },
    /// Runs a command line on a paired computer; OK when it took the command.
    NetCommand { device: String, line: String },
    /// Sends a notice about a finished job to each online peer with OPT_NOTICES: OK at once.
    NetNotice { text: String },
    /// A URL on 127.0.0.1 for a file of a peer's share (peer path "/share/a/b"): replies NET_TEXT.
    NetStream { device: String, path: String },
    /// Adds a computer by its address ("100.64.0.2" or "host:port"): replies NET_TEXT with its name.
    NetAddAddress { address: String },
    /// Turns the LocalSend compatibility on or off.
    NetLocalSend { on: bool },
    /// A new download: replies NET_STARTED with its ID.
    DlAdd { url: String, folder: String, send_to: String, flags: u32, start_at: u64, limit: u64, referrer: String, options: String },
    /// Replies DL_EVENT until CANCEL: first the global state and each download, then each change.
    DlWatch,
    /// An operation (crate::dl::OP_*) on a download, or on all downloads (id 0).
    DlCtrl { id: u32, op: u8, value: u64 },
    /// Replies NET_TEXT: one line for each item, the fields separated by tabs.
    DlDetail { id: u32, what: u8 },
    /// The limits of all downloads (bytes/s, 0 none), the number of active downloads, the ffmpeg folder, and the options
    /// of all downloads (crate::dl::opts).
    DlSet { down: u64, up: u64, active: u32, ffmpeg: String, options: String },
    /// The links that the user selected on a page (a download in the state CHOOSE).
    DlChoose { id: u32, urls: Vec<String> },
    /// New options of a download: lines key=value, an empty value removes one.
    DlOptions { id: u32, options: String },
}

/// One DL_EVENT (docs/plans/m12-downloads.md, section 5). ID 0 is the state of all downloads.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct DlEvent {
    pub id: u32,
    pub state: u8,
    pub kind: u8,
    pub flags: u32,
    pub name: String,
    pub folder: String,
    pub url: String,
    pub error: String,
    pub path: String,
    /// The paired computer that gets the files at the end (device ID), or empty.
    pub send_to: String,
    pub done: u64,
    pub total: u64,
    pub down: u64,
    pub up: u64,
    pub peers: u32,
    pub seeds: u32,
    pub added: u64,
    pub start_at: u64,
    pub limit: u64,
    pub position: u32,
}

/// One share in NET_SHARE_LIST.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct NetShare {
    pub name: String,
    pub root: String,
}

/// One permission in NET_SHARE_LIST.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct NetGrant {
    pub share: String,
    pub who: String,
    pub name: String,
    pub perm: u8,
}

/// One NET_EVENT. The fields that a kind does not use are empty or 0 (docs/notes/network-protocol.md).
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct NetEvent {
    pub kind: u8,
    pub id: u32,
    pub device: String,
    pub name: String,
    pub text: String,
    pub extra: String,
    pub flags: u32,
    pub a: u64,
    pub b: u64,
}

/// The state of the network identity (NET_STATE).
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct NetState {
    pub setup: bool,
    pub unlocked: bool,
    /// The identity has a Windows Hello copy.
    pub hello: bool,
    /// Windows Hello is set up on this computer.
    pub hello_available: bool,
    /// The process listens and announces (only when unlocked).
    pub listening: bool,
    pub visibility: u8,
    pub private_only: bool,
    pub user: String,
    pub fingerprint: String,
    pub avatar: String,
    pub color: u32,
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
    NetState(NetState),
    NetRecoveryCode { code: String },
    NetEvent(NetEvent),
    NetStarted { id: u32 },
    NetText { text: String },
    NetShareList { shares: Vec<NetShare>, grants: Vec<NetGrant>, localsend: bool },
    DlEvent(DlEvent),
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
        DEVICES => Request::Devices,
        NETBOOT => Request::Netboot { op: r.u8()?, a: r.str()?, b: r.str()?, c: r.str()? },
        NET_STATUS => Request::NetStatus,
        NET_SETUP => Request::NetSetup { user: r.str()?, password: r.str()?, visibility: r.u8()?, private_only: r.bool()?, hello: r.bool()? },
        NET_UNLOCK => Request::NetUnlock { password: r.str()? },
        NET_LOCK => Request::NetLock,
        NET_CONFIRM => Request::NetConfirm { password: r.str()? },
        NET_SET => Request::NetSet { visibility: r.u8()?, private_only: r.bool()?, hello: r.bool()? },
        NET_RECOVERY => Request::NetRecovery { path: r.str()? },
        NET_RESTORE => Request::NetRestore { path: r.str()?, code: r.str()?, password: r.str()? },
        NET_RESET => Request::NetReset,
        NET_WATCH => Request::NetWatch,
        NET_PAIR => Request::NetPair { device: r.str()? },
        NET_PAIR_ANSWER => Request::NetPairAnswer { id: r.u32()?, ok: r.bool()? },
        NET_SEND => {
            let device = r.str()?;
            let n = r.u32()? as usize;
            if n > 1000 {
                return Err(BadMessage);
            }
            let mut paths = Vec::with_capacity(n);
            for _ in 0..n {
                paths.push(r.str()?);
            }
            Request::NetSend { device, paths }
        }
        NET_OFFER_ANSWER => Request::NetOfferAnswer { id: r.u32()?, ok: r.bool()? },
        NET_FORGET => Request::NetForget { device: r.str()? },
        NET_TRANSFER_CANCEL => Request::NetTransferCancel { id: r.u32()? },
        NET_SHARES => Request::NetShares,
        NET_SHARE_SET => Request::NetShareSet { name: r.str()?, root: r.str()? },
        NET_SHARE_ALLOW => Request::NetShareAllow { share: r.str()?, who: r.str()?, name: r.str()?, perm: r.u8()? },
        NET_GUEST_CODE => Request::NetGuestCode { share: r.str()?, perm: r.u8()? },
        NET_GUEST_JOIN => Request::NetGuestJoin { device: r.str()?, code: r.str()? },
        NET_SYNC_SET => Request::NetSyncSet { device: r.str()?, opts: r.u32()?, allow: r.str()? },
        NET_PROGRESS_PUT => Request::NetProgressPut { key: r.str()?, pos: r.u64()?, dur: r.u64()?, at: r.u64()? },
        NET_COMMAND => Request::NetCommand { device: r.str()?, line: r.str()? },
        NET_NOTICE => Request::NetNotice { text: r.str()? },
        NET_STREAM => Request::NetStream { device: r.str()?, path: r.str()? },
        NET_ADD_ADDRESS => Request::NetAddAddress { address: r.str()? },
        NET_LOCALSEND => Request::NetLocalSend { on: r.bool()? },
        DL_ADD => Request::DlAdd {
            url: r.str()?,
            folder: r.str()?,
            send_to: r.str()?,
            flags: r.u32()?,
            start_at: r.u64()?,
            limit: r.u64()?,
            referrer: r.str()?,
            options: r.str()?,
        },
        DL_WATCH => Request::DlWatch,
        DL_CTRL => Request::DlCtrl { id: r.u32()?, op: r.u8()?, value: r.u64()? },
        DL_DETAIL => Request::DlDetail { id: r.u32()?, what: r.u8()? },
        DL_SET => Request::DlSet { down: r.u64()?, up: r.u64()?, active: r.u32()?, ffmpeg: r.str()?, options: r.str()? },
        DL_OPTIONS => Request::DlOptions { id: r.u32()?, options: r.str()? },
        DL_CHOOSE => {
            let id = r.u32()?;
            let n = r.u32()? as usize;
            if n == 0 || n > DL_MAX_CHOOSE {
                return Err(BadMessage);
            }
            let mut urls = Vec::with_capacity(n);
            for _ in 0..n {
                urls.push(r.str()?);
            }
            Request::DlChoose { id, urls }
        }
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
        Request::Devices => DEVICES,
        Request::Netboot { .. } => NETBOOT,
        Request::NetStatus => NET_STATUS,
        Request::NetSetup { .. } => NET_SETUP,
        Request::NetUnlock { .. } => NET_UNLOCK,
        Request::NetLock => NET_LOCK,
        Request::NetConfirm { .. } => NET_CONFIRM,
        Request::NetSet { .. } => NET_SET,
        Request::NetRecovery { .. } => NET_RECOVERY,
        Request::NetRestore { .. } => NET_RESTORE,
        Request::NetReset => NET_RESET,
        Request::NetWatch => NET_WATCH,
        Request::NetPair { .. } => NET_PAIR,
        Request::NetPairAnswer { .. } => NET_PAIR_ANSWER,
        Request::NetSend { .. } => NET_SEND,
        Request::NetOfferAnswer { .. } => NET_OFFER_ANSWER,
        Request::NetForget { .. } => NET_FORGET,
        Request::NetTransferCancel { .. } => NET_TRANSFER_CANCEL,
        Request::NetShares => NET_SHARES,
        Request::NetShareSet { .. } => NET_SHARE_SET,
        Request::NetShareAllow { .. } => NET_SHARE_ALLOW,
        Request::NetGuestCode { .. } => NET_GUEST_CODE,
        Request::NetGuestJoin { .. } => NET_GUEST_JOIN,
        Request::NetSyncSet { .. } => NET_SYNC_SET,
        Request::NetProgressPut { .. } => NET_PROGRESS_PUT,
        Request::NetCommand { .. } => NET_COMMAND,
        Request::NetNotice { .. } => NET_NOTICE,
        Request::NetStream { .. } => NET_STREAM,
        Request::NetAddAddress { .. } => NET_ADD_ADDRESS,
        Request::NetLocalSend { .. } => NET_LOCALSEND,
        Request::DlAdd { .. } => DL_ADD,
        Request::DlWatch => DL_WATCH,
        Request::DlCtrl { .. } => DL_CTRL,
        Request::DlDetail { .. } => DL_DETAIL,
        Request::DlSet { .. } => DL_SET,
        Request::DlChoose { .. } => DL_CHOOSE,
        Request::DlOptions { .. } => DL_OPTIONS,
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
        Request::Netboot { op, a, b, c } => {
            w.u8(*op).str(a).str(b).str(c);
        }
        Request::NetStatus | Request::NetLock | Request::NetReset | Request::NetWatch | Request::Devices => {}
        Request::NetPair { device } | Request::NetForget { device } => {
            w.str(device);
        }
        Request::NetPairAnswer { id, ok } | Request::NetOfferAnswer { id, ok } => {
            w.u32(*id).bool(*ok);
        }
        Request::NetSend { device, paths } => {
            w.str(device).u32(paths.len() as u32);
            for p in paths {
                w.str(p);
            }
        }
        Request::NetTransferCancel { id } => {
            w.u32(*id);
        }
        Request::NetSetup { user, password, visibility, private_only, hello } => {
            w.str(user).str(password).u8(*visibility).bool(*private_only).bool(*hello);
        }
        Request::NetUnlock { password } | Request::NetConfirm { password } => {
            w.str(password);
        }
        Request::NetSet { visibility, private_only, hello } => {
            w.u8(*visibility).bool(*private_only).bool(*hello);
        }
        Request::NetRecovery { path } => {
            w.str(path);
        }
        Request::NetRestore { path, code, password } => {
            w.str(path).str(code).str(password);
        }
        Request::NetShares => {}
        Request::NetShareSet { name, root } => {
            w.str(name).str(root);
        }
        Request::NetShareAllow { share, who, name, perm } => {
            w.str(share).str(who).str(name).u8(*perm);
        }
        Request::NetGuestCode { share, perm } => {
            w.str(share).u8(*perm);
        }
        Request::NetGuestJoin { device, code } => {
            w.str(device).str(code);
        }
        Request::NetSyncSet { device, opts, allow } => {
            w.str(device).u32(*opts).str(allow);
        }
        Request::NetProgressPut { key, pos, dur, at } => {
            w.str(key).u64(*pos).u64(*dur).u64(*at);
        }
        Request::NetCommand { device, line } => {
            w.str(device).str(line);
        }
        Request::NetNotice { text } => {
            w.str(text);
        }
        Request::NetStream { device, path } => {
            w.str(device).str(path);
        }
        Request::NetAddAddress { address } => {
            w.str(address);
        }
        Request::NetLocalSend { on } => {
            w.bool(*on);
        }
        Request::DlAdd { url, folder, send_to, flags, start_at, limit, referrer, options } => {
            w.str(url).str(folder).str(send_to).u32(*flags).u64(*start_at).u64(*limit).str(referrer).str(options);
        }
        Request::DlWatch => {}
        Request::DlCtrl { id, op, value } => {
            w.u32(*id).u8(*op).u64(*value);
        }
        Request::DlDetail { id, what } => {
            w.u32(*id).u8(*what);
        }
        Request::DlSet { down, up, active, ffmpeg, options } => {
            w.u64(*down).u64(*up).u32(*active).str(ffmpeg).str(options);
        }
        Request::DlOptions { id, options } => {
            w.u32(*id).str(options);
        }
        Request::DlChoose { id, urls } => {
            w.u32(*id).u32(urls.len() as u32);
            for u in urls {
                w.str(u);
            }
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
        Reply::NetState(n) => {
            w.u16(NET_STATE).u32(id);
            w.bool(n.setup).bool(n.unlocked).bool(n.hello).bool(n.hello_available).bool(n.listening);
            w.u8(n.visibility).bool(n.private_only).str(&n.user).str(&n.fingerprint).str(&n.avatar).u32(n.color);
        }
        Reply::NetRecoveryCode { code } => {
            w.u16(NET_RECOVERY_CODE).u32(id).str(code);
        }
        Reply::NetEvent(e) => {
            w.u16(NET_EVENT).u32(id).u8(e.kind).u32(e.id).str(&e.device).str(&e.name).str(&e.text).str(&e.extra);
            w.u32(e.flags).u64(e.a).u64(e.b);
        }
        Reply::NetStarted { id: t } => {
            w.u16(NET_STARTED).u32(id).u32(*t);
        }
        Reply::NetText { text } => {
            w.u16(NET_TEXT).u32(id).str(text);
        }
        Reply::NetShareList { shares, grants, localsend } => {
            w.u16(NET_SHARE_LIST).u32(id).bool(*localsend).u32(shares.len() as u32);
            for s in shares {
                w.str(&s.name).str(&s.root);
            }
            w.u32(grants.len() as u32);
            for g in grants {
                w.str(&g.share).str(&g.who).str(&g.name).u8(g.perm);
            }
        }
        Reply::DlEvent(e) => {
            w.u16(DL_EVENT).u32(id).u32(e.id).u8(e.state).u8(e.kind).u32(e.flags);
            w.str(&e.name).str(&e.folder).str(&e.url).str(&e.error).str(&e.path).str(&e.send_to);
            w.u64(e.done).u64(e.total).u64(e.down).u64(e.up).u32(e.peers).u32(e.seeds);
            w.u64(e.added).u64(e.start_at).u64(e.limit).u32(e.position);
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
        NET_STATE => Reply::NetState(NetState {
            setup: r.bool()?,
            unlocked: r.bool()?,
            hello: r.bool()?,
            hello_available: r.bool()?,
            listening: r.bool()?,
            visibility: r.u8()?,
            private_only: r.bool()?,
            user: r.str()?,
            fingerprint: r.str()?,
            avatar: r.str()?,
            color: r.u32()?,
        }),
        NET_RECOVERY_CODE => Reply::NetRecoveryCode { code: r.str()? },
        NET_EVENT => Reply::NetEvent(NetEvent {
            kind: r.u8()?,
            id: r.u32()?,
            device: r.str()?,
            name: r.str()?,
            text: r.str()?,
            extra: r.str()?,
            flags: r.u32()?,
            a: r.u64()?,
            b: r.u64()?,
        }),
        NET_STARTED => Reply::NetStarted { id: r.u32()? },
        NET_TEXT => Reply::NetText { text: r.str()? },
        NET_SHARE_LIST => {
            let localsend = r.bool()?;
            let n = r.u32()? as usize;
            if n > 1024 {
                return Err(BadMessage);
            }
            let mut shares = Vec::with_capacity(n);
            for _ in 0..n {
                shares.push(NetShare { name: r.str()?, root: r.str()? });
            }
            let n = r.u32()? as usize;
            if n > 4096 {
                return Err(BadMessage);
            }
            let mut grants = Vec::with_capacity(n);
            for _ in 0..n {
                grants.push(NetGrant { share: r.str()?, who: r.str()?, name: r.str()?, perm: r.u8()? });
            }
            Reply::NetShareList { shares, grants, localsend }
        }
        DL_EVENT => Reply::DlEvent(DlEvent {
            id: r.u32()?,
            state: r.u8()?,
            kind: r.u8()?,
            flags: r.u32()?,
            name: r.str()?,
            folder: r.str()?,
            url: r.str()?,
            error: r.str()?,
            path: r.str()?,
            send_to: r.str()?,
            done: r.u64()?,
            total: r.u64()?,
            down: r.u64()?,
            up: r.u64()?,
            peers: r.u32()?,
            seeds: r.u32()?,
            added: r.u64()?,
            start_at: r.u64()?,
            limit: r.u64()?,
            position: r.u32()?,
        }),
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
            Request::NetStatus,
            Request::Netboot { op: 1, a: "10.0.0.2".into(), b: "r.img".into(), c: String::new() },
            Request::Devices,
            Request::NetSetup { user: "Ana".into(), password: "correct horse".into(), visibility: 1, private_only: true, hello: false },
            Request::NetUnlock { password: String::new() },
            Request::NetConfirm { password: "pw".into() },
            Request::NetSet { visibility: 2, private_only: false, hello: true },
            Request::NetRecovery { path: r"C:\x\a.cnrec".into() },
            Request::NetRestore { path: "p".into(), code: "c".into(), password: "w".into() },
            Request::NetReset,
            Request::NetWatch,
            Request::NetPair { device: "00ff".into() },
            Request::NetPairAnswer { id: 3, ok: true },
            Request::NetSend { device: "ab".into(), paths: vec!["C:\\a.txt".into(), "C:\\b".into()] },
            Request::NetOfferAnswer { id: 4, ok: false },
            Request::NetForget { device: "ab".into() },
            Request::NetTransferCancel { id: 9 },
            Request::NetShares,
            Request::NetShareSet { name: "Photos".into(), root: "C:\\P".into() },
            Request::NetShareAllow { share: "Photos".into(), who: "dev:ab".into(), name: "Bo".into(), perm: 2 },
            Request::NetGuestCode { share: "Photos".into(), perm: 1 },
            Request::NetGuestJoin { device: "ab".into(), code: "123456789".into() },
            Request::NetSyncSet { device: "ab".into(), opts: 3, allow: "play".into() },
            Request::NetProgressPut { key: "a.mkv|5".into(), pos: 1, dur: 2, at: 3 },
            Request::NetCommand { device: "ab".into(), line: "play".into() },
            Request::NetNotice { text: "The clone is done".into() },
            Request::NetStream { device: "ab".into(), path: "/Photos/a.mkv".into() },
            Request::NetAddAddress { address: "100.64.0.2".into() },
            Request::NetLocalSend { on: true },
            Request::DlAdd {
                url: "https://example.com/a.iso".into(),
                folder: "C:\\D".into(),
                send_to: "ab".into(),
                flags: 1,
                start_at: 5,
                limit: 1000,
                referrer: "https://example.com/".into(),
                options: "quality=720\n".into(),
            },
            Request::DlWatch,
            Request::DlCtrl { id: 3, op: 1, value: 9 },
            Request::DlDetail { id: 3, what: 2 },
            Request::DlSet { down: 1, up: 2, active: 3, ffmpeg: "C:\\f".into(), options: "retry=1\n".into() },
            Request::DlOptions { id: 3, options: "files=1".into() },
            Request::DlChoose { id: 4, urls: vec!["https://a/b.mp4".into(), "magnet:?xt=urn:btih:x".into()] },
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
            Reply::NetState(NetState { setup: true, user: "Ana".into(), color: 0x123456, ..Default::default() }),
            Reply::NetRecoveryCode { code: "AAAAA-BBBBB".into() },
            Reply::NetEvent(NetEvent { kind: EV_OFFER, id: 2, device: "ab".into(), name: "Bo".into(), text: "a.txt".into(), flags: PF_OK, a: 5, b: 1, ..Default::default() }),
            Reply::NetEvent(NetEvent { kind: EV_NOTICE, device: "ab".into(), name: "Bo".into(), text: "The clone is done".into(), ..Default::default() }),
            Reply::NetStarted { id: 7 },
            Reply::NetText { text: "123 456 789".into() },
            Reply::NetShareList {
                shares: vec![NetShare { name: "Photos".into(), root: "C:\\P".into() }],
                grants: vec![NetGrant { share: "Photos".into(), who: "dev:ab".into(), name: "Bo".into(), perm: 1 }],
                localsend: true,
            },
            Reply::DlEvent(DlEvent { id: 3, state: 2, kind: 1, name: "a.iso".into(), done: 5, total: 10, position: 1, ..Default::default() }),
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
