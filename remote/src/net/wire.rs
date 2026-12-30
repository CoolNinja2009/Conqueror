//! What goes over the network (docs/notes/network-protocol.md, "On the network"): the discovery packets, the
//! Noise XX handshake and the messages of a session. Every parser checks every length: the data comes from other
//! computers.

use std::time::Duration;

use sha2::{Digest, Sha256};
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};

use super::identity::NOISE;
use crate::proto::{self, BadMessage, Reader, Writer};

pub const PROLOGUE: &[u8] = b"conqueror-net-1";
pub const MAGIC: &[u8; 4] = b"CQN1";
/// The discovery group and port, and the default session port (TCP).
pub const GROUP: std::net::Ipv4Addr = std::net::Ipv4Addr::new(239, 255, 43, 217);
pub const PORT: u16 = 43217;
/// A Noise message is at most 65535 bytes; the AEAD tag takes 16.
pub const MAX_NOISE: usize = 65535;
pub const MAX_PLAIN: usize = MAX_NOISE - 16;
/// The data in one chunk message.
pub const CHUNK: usize = 60 * 1024;
/// The files (and empty folders) in one send.
pub const MAX_FILES: usize = 10_000;
/// The folders in one name ("a/b/c.txt" has 3 parts) and the bytes in one name.
pub const MAX_DEPTH: usize = 32;
pub const MAX_PATH_BYTES: usize = 1024;
/// The entries in one Offer or Accept message: a send of more files has more messages.
pub const BATCH: usize = 40;
pub const MAX_NAME: usize = 64;

// Discovery packets.
pub const D_ANNOUNCE: u8 = 1;
pub const D_QUERY: u8 = 2;

// Purposes of a session (in the initiator's Hello).
pub const P_PAIR: u8 = 1;
pub const P_SEND: u8 = 2;
/// File requests on the shares of the responder (a paired computer, or a guest with a grant).
pub const P_FILES: u8 = 3;
/// A guest code (SPAKE2 in Pake messages), then file requests.
pub const P_GUEST: u8 = 4;
/// One Clip, Progress, Command or Notice message, and its answer.
pub const P_SYNC: u8 = 5;
/// Only the handshake: the initiator learns the device, key and name at an address (a computer added by address).
pub const P_PROBE: u8 = 6;

// File request operations (FsReq.op). Paths are "/" or "/a/b" inside the share.
pub const FS_SHARES: u8 = 1;
pub const FS_LIST: u8 = 2;
pub const FS_STAT: u8 = 3;
/// a = the offset; the answer is FsData messages, then FsEnd.
pub const FS_READ: u8 = 4;
/// a = the size. The answer is FsOk (go) or FsErr; after FsOk, FsData messages and FsEnd follow, and the answer is
/// FsOk with the size.
pub const FS_PUT: u8 = 5;
pub const FS_MKDIR: u8 = 6;
/// a = 1 for a folder, 2 for a folder and everything in it.
pub const FS_REMOVE: u8 = 7;
/// path2 = the new path.
pub const FS_RENAME: u8 = 8;
/// The entries in one FsEntries message.
pub const FS_BATCH: usize = 50;
/// The longest text in a Clip message.
pub const MAX_CLIP: usize = 60_000;
/// The longest text in a Notice message, in bytes.
pub const MAX_NOTICE: usize = 500;

/// A text that a Notice can carry: 1 to MAX_NOTICE bytes of plain text in one line. It has no control character,
/// no line separator and no mark that changes the direction of text.
pub fn good_notice(t: &str) -> bool {
    !t.is_empty()
        && t.len() <= MAX_NOTICE
        && !t.chars().any(|c| c.is_control() || matches!(c, '\u{2028}' | '\u{2029}' | '\u{202a}'..='\u{202e}' | '\u{2066}'..='\u{2069}'))
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Packet {
    pub kind: u8,
    pub device: [u8; 16],
    pub public: [u8; 32],
    pub port: u16,
    pub name: String,
}

fn arr<const N: usize>(r: &mut Reader) -> Result<[u8; N], BadMessage> {
    let mut a = [0u8; N];
    for b in a.iter_mut() {
        *b = r.u8()?;
    }
    Ok(a)
}

pub fn write_packet(p: &Packet) -> Vec<u8> {
    let mut w = Writer::default();
    w.buf.extend_from_slice(MAGIC);
    w.u8(p.kind);
    w.buf.extend_from_slice(&p.device);
    w.buf.extend_from_slice(&p.public);
    w.u16(p.port);
    let name = clip_name(&p.name);
    w.u8(name.len() as u8);
    w.buf.extend_from_slice(name.as_bytes());
    w.buf
}

pub fn parse_packet(b: &[u8]) -> Result<Packet, BadMessage> {
    if b.len() > 512 || !b.starts_with(MAGIC) {
        return Err(BadMessage);
    }
    let mut r = Reader::new(&b[4..]);
    let kind = r.u8()?;
    if kind != D_ANNOUNCE && kind != D_QUERY {
        return Err(BadMessage);
    }
    let device = arr::<16>(&mut r)?;
    let public = arr::<32>(&mut r)?;
    let port = r.u16()?;
    let n = r.u8()? as usize;
    let mut name = Vec::with_capacity(n);
    for _ in 0..n {
        name.push(r.u8()?);
    }
    r.end()?;
    let name = String::from_utf8(name).map_err(|_| BadMessage)?;
    if name.chars().any(|c| c.is_control()) || port == 0 {
        return Err(BadMessage);
    }
    Ok(Packet { kind, device, public, port, name })
}

/// A user name cut to MAX_NAME bytes at a character boundary.
pub fn clip_name(s: &str) -> &str {
    let mut n = s.len().min(MAX_NAME);
    while !s.is_char_boundary(n) {
        n -= 1;
    }
    &s[..n]
}

// ---- session messages ----------------------------------------------------------------------------------------------

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Msg {
    /// The handshake payloads: the responder's in message 2, the initiator's (with a purpose) in message 3.
    Hello { device: [u8; 16], name: String, purpose: u8 },
    /// Pairing: this side's user says that the codes match (or not).
    Confirm { ok: bool },
    /// The files: a relative name ("a.txt", "Photos/b.jpg"; "Photos/Empty/" is an empty folder) and a size. A send
    /// of more than BATCH files has more Offer messages; `more` is true on all of them but the last.
    Offer { tid: [u8; 16], more: bool, files: Vec<(String, u64)> },
    /// The receiver accepts: (index, offset) for each file that it has a part of, or all of (offset = size: the
    /// sender skips it). Files that are not in the list start at 0. In batches, like Offer.
    Accept { more: bool, offsets: Vec<(u32, u64)> },
    Decline,
    Chunk { file: u32, data: Vec<u8> },
    FileEnd { file: u32, sha: [u8; 32] },
    FileResult { file: u32, ok: bool },
    Done,
    Error { text: String },
    /// A file request (FS_*). share is empty for FS_SHARES.
    FsReq { op: u8, share: String, path: String, path2: String, a: u64 },
    FsEntries { more: bool, entries: Vec<proto::Entry> },
    FsOk { a: u64 },
    FsErr { code: u16, text: String },
    FsData { data: Vec<u8> },
    FsEnd,
    /// A SPAKE2 message or a key confirmation.
    Pake { data: Vec<u8> },
    /// Clipboard text.
    Clip { text: String },
    /// Watch progress: a key for the video (name and size), the position and duration in milliseconds, and when.
    Progress { key: String, pos: u64, dur: u64, at: u64 },
    /// A command line for the other computer, which runs it only if its allowlist for this computer has it.
    Command { line: String },
    /// A short message about a finished job. The other computer only shows it (good_notice).
    Notice { text: String },
}

const M_HELLO: u8 = 1;
const M_CONFIRM: u8 = 2;
const M_OFFER: u8 = 3;
const M_ACCEPT: u8 = 4;
const M_DECLINE: u8 = 5;
const M_CHUNK: u8 = 6;
const M_FILE_END: u8 = 7;
const M_FILE_RESULT: u8 = 8;
const M_DONE: u8 = 9;
const M_ERROR: u8 = 10;
const M_FS_REQ: u8 = 11;
const M_FS_ENTRIES: u8 = 12;
const M_FS_OK: u8 = 13;
const M_FS_ERR: u8 = 14;
const M_FS_DATA: u8 = 15;
const M_FS_END: u8 = 16;
const M_PAKE: u8 = 17;
const M_CLIP: u8 = 18;
const M_PROGRESS: u8 = 19;
const M_COMMAND: u8 = 20;
const M_NOTICE: u8 = 21;

pub fn write_msg(m: &Msg) -> Vec<u8> {
    let mut w = Writer::default();
    match m {
        Msg::Hello { device, name, purpose } => {
            w.u8(M_HELLO);
            w.buf.extend_from_slice(device);
            w.str(clip_name(name)).u8(*purpose);
        }
        Msg::Confirm { ok } => {
            w.u8(M_CONFIRM).bool(*ok);
        }
        Msg::Offer { tid, more, files } => {
            w.u8(M_OFFER);
            w.buf.extend_from_slice(tid);
            w.bool(*more).u32(files.len() as u32);
            for (n, s) in files {
                w.str(n).u64(*s);
            }
        }
        Msg::Accept { more, offsets } => {
            w.u8(M_ACCEPT).bool(*more).u32(offsets.len() as u32);
            for (i, o) in offsets {
                w.u32(*i).u64(*o);
            }
        }
        Msg::Decline => {
            w.u8(M_DECLINE);
        }
        Msg::Chunk { file, data } => {
            w.u8(M_CHUNK).u32(*file).bytes(data);
        }
        Msg::FileEnd { file, sha } => {
            w.u8(M_FILE_END).u32(*file);
            w.buf.extend_from_slice(sha);
        }
        Msg::FileResult { file, ok } => {
            w.u8(M_FILE_RESULT).u32(*file).bool(*ok);
        }
        Msg::Done => {
            w.u8(M_DONE);
        }
        Msg::Error { text } => {
            w.u8(M_ERROR).str(text);
        }
        Msg::FsReq { op, share, path, path2, a } => {
            w.u8(M_FS_REQ).u8(*op).str(share).str(path).str(path2).u64(*a);
        }
        Msg::FsEntries { more, entries } => {
            w.u8(M_FS_ENTRIES).bool(*more).u32(entries.len() as u32);
            for e in entries {
                w.str(&e.name).u8(e.kind).u64(e.size).u64(e.mtime as u64).u32(e.flags);
            }
        }
        Msg::FsOk { a } => {
            w.u8(M_FS_OK).u64(*a);
        }
        Msg::FsErr { code, text } => {
            w.u8(M_FS_ERR).u16(*code).str(text);
        }
        Msg::FsData { data } => {
            w.u8(M_FS_DATA).bytes(data);
        }
        Msg::FsEnd => {
            w.u8(M_FS_END);
        }
        Msg::Pake { data } => {
            w.u8(M_PAKE).bytes(data);
        }
        Msg::Clip { text } => {
            w.u8(M_CLIP).str(text);
        }
        Msg::Progress { key, pos, dur, at } => {
            w.u8(M_PROGRESS).str(key).u64(*pos).u64(*dur).u64(*at);
        }
        Msg::Command { line } => {
            w.u8(M_COMMAND).str(line);
        }
        Msg::Notice { text } => {
            w.u8(M_NOTICE).str(text);
        }
    }
    w.buf
}

pub fn parse_msg(b: &[u8]) -> Result<Msg, BadMessage> {
    let mut r = Reader::new(b);
    let m = match r.u8()? {
        M_HELLO => {
            let device = arr::<16>(&mut r)?;
            let name = r.str()?;
            if name.len() > MAX_NAME || name.chars().any(|c| c.is_control()) {
                return Err(BadMessage);
            }
            Msg::Hello { device, name, purpose: r.u8()? }
        }
        M_CONFIRM => Msg::Confirm { ok: r.bool()? },
        M_OFFER => {
            let tid = arr::<16>(&mut r)?;
            let more = r.bool()?;
            let n = r.u32()? as usize;
            if n == 0 || n > BATCH {
                return Err(BadMessage);
            }
            let mut files = Vec::with_capacity(n);
            for _ in 0..n {
                files.push((r.str()?, r.u64()?));
            }
            Msg::Offer { tid, more, files }
        }
        M_ACCEPT => {
            let more = r.bool()?;
            let n = r.u32()? as usize;
            if n > BATCH {
                return Err(BadMessage);
            }
            let mut offsets = Vec::with_capacity(n);
            for _ in 0..n {
                offsets.push((r.u32()?, r.u64()?));
            }
            Msg::Accept { more, offsets }
        }
        M_DECLINE => Msg::Decline,
        M_CHUNK => Msg::Chunk { file: r.u32()?, data: r.bytes(CHUNK)? },
        M_FILE_END => Msg::FileEnd { file: r.u32()?, sha: arr::<32>(&mut r)? },
        M_FILE_RESULT => Msg::FileResult { file: r.u32()?, ok: r.bool()? },
        M_DONE => Msg::Done,
        M_ERROR => Msg::Error { text: r.str()? },
        M_FS_REQ => Msg::FsReq { op: r.u8()?, share: r.str()?, path: r.str()?, path2: r.str()?, a: r.u64()? },
        M_FS_ENTRIES => {
            let more = r.bool()?;
            let n = r.u32()? as usize;
            if n > FS_BATCH {
                return Err(BadMessage);
            }
            let mut entries = Vec::with_capacity(n);
            for _ in 0..n {
                entries.push(proto::Entry { name: r.str()?, kind: r.u8()?, size: r.u64()?, mtime: r.u64()? as i64, flags: r.u32()? });
            }
            Msg::FsEntries { more, entries }
        }
        M_FS_OK => Msg::FsOk { a: r.u64()? },
        M_FS_ERR => Msg::FsErr { code: r.u16()?, text: r.str()? },
        M_FS_DATA => Msg::FsData { data: r.bytes(CHUNK)? },
        M_FS_END => Msg::FsEnd,
        M_PAKE => Msg::Pake { data: r.bytes(1024)? },
        M_CLIP => {
            let text = r.str()?;
            if text.len() > MAX_CLIP {
                return Err(BadMessage);
            }
            Msg::Clip { text }
        }
        M_PROGRESS => Msg::Progress { key: r.str()?, pos: r.u64()?, dur: r.u64()?, at: r.u64()? },
        M_COMMAND => Msg::Command { line: r.str()? },
        M_NOTICE => {
            let text = r.str()?;
            if !good_notice(&text) {
                return Err(BadMessage);
            }
            Msg::Notice { text }
        }
        _ => return Err(BadMessage),
    };
    r.end()?;
    Ok(m)
}

/// A name of a device of Windows, also with an extension ("nul", "COM1.log").
pub fn reserved_name(n: &str) -> bool {
    let stem = n.split('.').next().unwrap_or("").to_ascii_uppercase();
    let reserved = ["CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"];
    let numbered = (stem.starts_with("COM") || stem.starts_with("LPT")) && stem.len() == 4 && stem.as_bytes()[3].is_ascii_digit();
    reserved.contains(&stem.as_str()) || numbered
}

/// A file name from another computer, checked: one name, no folder, nothing that Windows treats in a special way.
pub fn safe_name(n: &str) -> Option<&str> {
    if n.is_empty() || n.len() > 255 || n == "." || n == ".." {
        return None;
    }
    if n.chars().any(|c| c.is_control() || "<>:\"/\\|?*".contains(c)) || n.ends_with('.') || n.ends_with(' ') || n.starts_with(' ') {
        return None;
    }
    if reserved_name(n) {
        return None;
    }
    Some(n)
}

/// A relative name from another computer, checked: "a.txt", "Photos/2024/b.jpg", or "Photos/Empty/" for an empty
/// folder. Each part is a safe_name. Returns the parts and whether it is a folder.
pub fn safe_path(n: &str) -> Option<(Vec<&str>, bool)> {
    if n.is_empty() || n.len() > MAX_PATH_BYTES {
        return None;
    }
    let (body, folder) = match n.strip_suffix('/') {
        Some(b) => (b, true),
        None => (n, false),
    };
    let parts: Vec<&str> = body.split('/').collect();
    if parts.len() > MAX_DEPTH || parts.iter().any(|p| safe_name(p).is_none()) {
        return None;
    }
    Some((parts, folder))
}

/// The six digits that both users compare at pairing: from the hash of the handshake, which an attacker in the
/// middle can not make the same on both sides.
pub fn sas(handshake_hash: &[u8]) -> String {
    let d = Sha256::digest([b"conqueror-sas".as_slice(), handshake_hash].concat());
    let v = u32::from_le_bytes([d[0], d[1], d[2], d[3]]) % 1_000_000;
    format!("{:03} {:03}", v / 1000, v % 1000)
}

// ---- the Noise link ------------------------------------------------------------------------------------------------

#[derive(Debug)]
pub enum LinkError {
    Io(std::io::Error),
    Noise,
    Bad,
    Timeout,
}

impl From<std::io::Error> for LinkError {
    fn from(e: std::io::Error) -> Self {
        LinkError::Io(e)
    }
}

impl std::fmt::Display for LinkError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            LinkError::Io(e) => write!(f, "{e}"),
            LinkError::Noise => write!(f, "The encrypted connection failed."),
            LinkError::Bad => write!(f, "The other computer sent a message that is not valid."),
            LinkError::Timeout => write!(f, "The other computer did not answer in time."),
        }
    }
}

const IO_TIMEOUT: Duration = Duration::from_secs(30);

/// How long to wait for a computer that first reads `bytes` of a file (a resume), also from a slow disk.
pub fn hash_wait(bytes: u64) -> Duration {
    IO_TIMEOUT + Duration::from_secs(bytes >> 23)
}

async fn read_frame<S: AsyncRead + Unpin>(io: &mut S, buf: &mut Vec<u8>) -> Result<(), LinkError> {
    let mut len = [0u8; 2];
    io.read_exact(&mut len).await?;
    let n = u16::from_be_bytes(len) as usize;
    buf.resize(n, 0);
    io.read_exact(buf).await?;
    Ok(())
}

async fn write_frame<S: AsyncWrite + Unpin>(io: &mut S, data: &[u8]) -> Result<(), LinkError> {
    let mut f = Vec::with_capacity(data.len() + 2);
    f.extend_from_slice(&(data.len() as u16).to_be_bytes());
    f.extend_from_slice(data);
    io.write_all(&f).await?;
    io.flush().await?;
    Ok(())
}

pub struct Link<S> {
    io: S,
    noise: snow::TransportState,
    buf: Vec<u8>,
    plain: Vec<u8>,
}

pub struct Shook<S> {
    pub link: Link<S>,
    pub remote_key: [u8; 32],
    pub remote: Msg,
    pub hash: Vec<u8>,
}

fn builder(key: &[u8; 32]) -> Result<snow::Builder<'_>, LinkError> {
    snow::Builder::new(NOISE.parse().map_err(|_| LinkError::Noise)?)
        .local_private_key(key)
        .map_err(|_| LinkError::Noise)?
        .prologue(PROLOGUE)
        .map_err(|_| LinkError::Noise)
}

fn finish<S>(hs: snow::HandshakeState, io: S, remote: Msg) -> Result<Shook<S>, LinkError> {
    let remote_key: [u8; 32] = hs.get_remote_static().and_then(|k| k.try_into().ok()).ok_or(LinkError::Noise)?;
    let hash = hs.get_handshake_hash().to_vec();
    let noise = hs.into_transport_mode().map_err(|_| LinkError::Noise)?;
    Ok(Shook { link: Link { io, noise, buf: Vec::new(), plain: vec![0; MAX_NOISE] }, remote_key, remote, hash })
}

async fn timed<T>(f: impl std::future::Future<Output = Result<T, LinkError>>) -> Result<T, LinkError> {
    tokio::time::timeout(IO_TIMEOUT, f).await.map_err(|_| LinkError::Timeout)?
}

/// Noise XX as the initiator: -> e; <- e, ee, s, es (the responder's Hello); -> s, se (our Hello).
pub async fn initiate<S: AsyncRead + AsyncWrite + Unpin>(mut io: S, key: &[u8; 32], hello: &Msg) -> Result<Shook<S>, LinkError> {
    let mut hs = builder(key)?.build_initiator().map_err(|_| LinkError::Noise)?;
    let mut out = vec![0u8; MAX_NOISE];
    let mut payload = vec![0u8; MAX_NOISE];
    let mut buf = Vec::new();
    let n = hs.write_message(&[], &mut out).map_err(|_| LinkError::Noise)?;
    timed(write_frame(&mut io, &out[..n])).await?;
    timed(read_frame(&mut io, &mut buf)).await?;
    let n = hs.read_message(&buf, &mut payload).map_err(|_| LinkError::Noise)?;
    let remote = parse_msg(&payload[..n]).map_err(|_| LinkError::Bad)?;
    if !matches!(remote, Msg::Hello { .. }) {
        return Err(LinkError::Bad);
    }
    let n = hs.write_message(&write_msg(hello), &mut out).map_err(|_| LinkError::Noise)?;
    timed(write_frame(&mut io, &out[..n])).await?;
    finish(hs, io, remote)
}

pub async fn respond<S: AsyncRead + AsyncWrite + Unpin>(mut io: S, key: &[u8; 32], hello: &Msg) -> Result<Shook<S>, LinkError> {
    let mut hs = builder(key)?.build_responder().map_err(|_| LinkError::Noise)?;
    let mut out = vec![0u8; MAX_NOISE];
    let mut payload = vec![0u8; MAX_NOISE];
    let mut buf = Vec::new();
    timed(read_frame(&mut io, &mut buf)).await?;
    hs.read_message(&buf, &mut payload).map_err(|_| LinkError::Noise)?;
    let n = hs.write_message(&write_msg(hello), &mut out).map_err(|_| LinkError::Noise)?;
    timed(write_frame(&mut io, &out[..n])).await?;
    timed(read_frame(&mut io, &mut buf)).await?;
    let n = hs.read_message(&buf, &mut payload).map_err(|_| LinkError::Noise)?;
    let remote = parse_msg(&payload[..n]).map_err(|_| LinkError::Bad)?;
    if !matches!(remote, Msg::Hello { .. }) {
        return Err(LinkError::Bad);
    }
    finish(hs, io, remote)
}

impl<S: AsyncRead + AsyncWrite + Unpin> Link<S> {
    pub async fn send(&mut self, m: &Msg) -> Result<(), LinkError> {
        self.send_within(m, IO_TIMEOUT).await
    }

    /// `wait`: how long the other side can take before it reads again (a file that it reads first, see hash_wait).
    pub async fn send_within(&mut self, m: &Msg, wait: Duration) -> Result<(), LinkError> {
        let plain = write_msg(m);
        if plain.len() > MAX_PLAIN {
            return Err(LinkError::Bad);
        }
        let mut out = vec![0u8; plain.len() + 16];
        let n = self.noise.write_message(&plain, &mut out).map_err(|_| LinkError::Noise)?;
        tokio::time::timeout(wait, write_frame(&mut self.io, &out[..n])).await.map_err(|_| LinkError::Timeout)?
    }

    /// The next message; `wait` is how long the other side may take (a user who decides takes long).
    pub async fn recv_within(&mut self, wait: Duration) -> Result<Msg, LinkError> {
        tokio::time::timeout(wait, read_frame(&mut self.io, &mut self.buf)).await.map_err(|_| LinkError::Timeout)??;
        let n = self.noise.read_message(&self.buf, &mut self.plain).map_err(|_| LinkError::Noise)?;
        parse_msg(&self.plain[..n]).map_err(|_| LinkError::Bad)
    }

    pub async fn recv(&mut self) -> Result<Msg, LinkError> {
        self.recv_within(IO_TIMEOUT).await
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::net::identity::{public_of, random};

    #[test]
    fn packets() {
        let p = Packet { kind: D_ANNOUNCE, device: [7; 16], public: [9; 32], port: 43217, name: "Ana ä".into() };
        let b = write_packet(&p);
        assert_eq!(parse_packet(&b), Ok(p.clone()));
        for n in 0..b.len() {
            assert!(parse_packet(&b[..n]).is_err());
        }
        let mut long = b.clone();
        long.push(0);
        assert!(parse_packet(&long).is_err());
        let mut bad = b.clone();
        bad[4] = 9;
        assert!(parse_packet(&bad).is_err());
        // A name longer than MAX_NAME is cut at a character boundary.
        let q = Packet { name: "ä".repeat(100), ..p };
        assert_eq!(parse_packet(&write_packet(&q)).unwrap().name.len(), 64);
    }

    #[test]
    fn messages() {
        let all = vec![
            Msg::Hello { device: [1; 16], name: "Bo".into(), purpose: P_SEND },
            Msg::Confirm { ok: true },
            Msg::Offer { tid: [2; 16], more: true, files: vec![("a.txt".into(), 5), ("Photos/b".into(), 0)] },
            Msg::Accept { more: false, offsets: vec![(0, 0), (1, 7)] },
            Msg::Decline,
            Msg::Chunk { file: 1, data: vec![3; 100] },
            Msg::FileEnd { file: 1, sha: [4; 32] },
            Msg::FileResult { file: 1, ok: false },
            Msg::Done,
            Msg::Error { text: "no".into() },
            Msg::FsReq { op: FS_RENAME, share: "Photos".into(), path: "/a".into(), path2: "/b".into(), a: 7 },
            Msg::FsEntries {
                more: true,
                entries: vec![proto::Entry { name: "ä.txt".into(), kind: 0, size: 5, mtime: -1, flags: 2 }],
            },
            Msg::FsOk { a: 9 },
            Msg::FsErr { code: 3, text: "read-only".into() },
            Msg::FsData { data: vec![1, 2, 3] },
            Msg::FsEnd,
            Msg::Pake { data: vec![5; 33] },
            Msg::Clip { text: "copied".into() },
            Msg::Progress { key: "film.mkv|1000".into(), pos: 5, dur: 10, at: 11 },
            Msg::Command { line: "download https://example.com/a".into() },
            Msg::Notice { text: "Backup \"Fotos ä\" is done".into() },
        ];
        for m in all {
            let b = write_msg(&m);
            assert_eq!(parse_msg(&b), Ok(m.clone()));
            for n in 0..b.len() {
                assert!(parse_msg(&b[..n]).is_err());
            }
        }
        assert!(parse_msg(&write_msg(&Msg::Offer { tid: [0; 16], more: false, files: vec![] })).is_err());
        // A full batch of the longest names fits in one Noise message.
        let big = Msg::Offer { tid: [0; 16], more: false, files: vec![("x".repeat(MAX_PATH_BYTES), u64::MAX); BATCH] };
        assert!(write_msg(&big).len() <= MAX_PLAIN);
        let over = Msg::Accept { more: false, offsets: vec![(0, 0); BATCH + 1] };
        assert!(parse_msg(&write_msg(&over)).is_err());
        assert!(parse_msg(&[0xEE]).is_err());
    }

    #[test]
    fn notices() {
        for ok in ["x".to_string(), "Backup \"Photos\" is done".into(), "ä".repeat(MAX_NOTICE / 2), "x".repeat(MAX_NOTICE)] {
            assert!(good_notice(&ok), "{ok}");
            let m = Msg::Notice { text: ok };
            assert_eq!(parse_msg(&write_msg(&m)), Ok(m.clone()));
        }
        let long = "x".repeat(MAX_NOTICE + 1);
        for bad in ["", long.as_str(), "a\nb", "a\rb", "a\tb", "a\0b", "a\u{1b}[31m", "a\u{7f}", "a\u{85}", "a\u{2028}b", "a\u{202e}b", "a\u{2067}b"] {
            assert!(!good_notice(bad), "{bad:?}");
            assert!(parse_msg(&write_msg(&Msg::Notice { text: bad.into() })).is_err(), "{bad:?}");
        }
        // Bytes that are not UTF-8.
        assert!(parse_msg(&[M_NOTICE, 2, 0, 0, 0, 0xC3, 0x28]).is_err());
        // A version without this message has no number for it: such a parser refuses the message.
        assert!(parse_msg(&[M_NOTICE + 1]).is_err());
    }

    #[test]
    fn names() {
        for ok in ["a.txt", "ä 日.txt", ".hidden", "COM10.txt", "console.log"] {
            assert!(safe_name(ok).is_some(), "{ok}");
        }
        for bad in ["", ".", "..", "a/b", "a\\b", "c:x", "a?", "nul", "NUL.txt", "com1", "LPT9.log", "a.", "a ", " a", "x\u{1}"] {
            assert!(safe_name(bad).is_none(), "{bad}");
        }
        assert!(safe_name(&"x".repeat(256)).is_none());
        assert_eq!(safe_path("a.txt"), Some((vec!["a.txt"], false)));
        assert_eq!(safe_path("Photos/2024/b.jpg"), Some((vec!["Photos", "2024", "b.jpg"], false)));
        assert_eq!(safe_path("Photos/Empty/"), Some((vec!["Photos", "Empty"], true)));
        for bad in ["", "/a", "a//b", "a/../b", "a/./b", "a\\b", "a/nul/b", "c:/x", "a/b /c", "/"] {
            assert!(safe_path(bad).is_none(), "{bad}");
        }
        assert!(safe_path(&"a/".repeat(MAX_DEPTH + 1)).is_none());
        assert!(safe_path(&"x".repeat(MAX_PATH_BYTES + 1)).is_none());
    }

    #[test]
    fn sas_is_six_digits() {
        let s = sas(b"abc");
        assert_eq!(s.len(), 7);
        assert_eq!(s, sas(b"abc"));
        assert_ne!(s, sas(b"abd"));
    }

    #[tokio::test]
    async fn handshake_and_messages() {
        let (a, b) = tokio::io::duplex(1 << 20);
        let (ka, kb): ([u8; 32], [u8; 32]) = (random(), random());
        let ha = Msg::Hello { device: [1; 16], name: "A".into(), purpose: P_PAIR };
        let hb = Msg::Hello { device: [2; 16], name: "B".into(), purpose: 0 };
        let (ra, rb) = tokio::join!(initiate(a, &ka, &ha), respond(b, &kb, &hb));
        let (mut sa, mut sb) = (ra.unwrap(), rb.unwrap());
        assert_eq!(sa.remote_key, public_of(&kb));
        assert_eq!(sb.remote_key, public_of(&ka));
        assert_eq!(sa.remote, hb);
        assert_eq!(sb.remote, ha);
        assert_eq!(sas(&sa.hash), sas(&sb.hash));
        let big = Msg::Chunk { file: 0, data: vec![5; CHUNK] };
        sa.link.send(&big).await.unwrap();
        assert_eq!(sb.link.recv().await.unwrap(), big);
        sb.link.send(&Msg::Done).await.unwrap();
        assert_eq!(sa.link.recv().await.unwrap(), Msg::Done);
    }

    #[tokio::test]
    async fn handshake_with_garbage_fails() {
        let (a, mut b) = tokio::io::duplex(1 << 16);
        let k: [u8; 32] = random();
        let t = tokio::spawn(async move { respond(a, &k, &Msg::Done).await.map(|_| ()) });
        b.write_all(&[0, 5, 1, 2, 3, 4, 5]).await.unwrap();
        drop(b);
        assert!(t.await.unwrap().is_err());
    }
}
