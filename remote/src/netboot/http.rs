//! HTTP/1.1, read only: GET and HEAD with one range. It knows the start files, the question of a PC for the disk
//! image, and the image itself, which goes only to a PC that the user approved with its code.

use std::io;
use std::net::Ipv4Addr;
use std::sync::Arc;
use std::time::Duration;

use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpStream;

use super::files::{key, VFile};
use super::Shared;

const MAX_HEAD: usize = 8192;
const IDLE: Duration = Duration::from_secs(60);

#[derive(Debug, PartialEq, Eq)]
pub struct Head {
    pub head_only: bool,
    pub path: String,
    pub range: Option<String>,
    pub close: bool,
}

/// The request, or the status that answers it. A request with a body is not accepted.
pub fn parse(h: &str) -> Result<Head, u16> {
    let mut lines = h.split("\r\n");
    let mut first = lines.next().unwrap_or("").split(' ');
    let (method, path, version) = (first.next().unwrap_or(""), first.next().unwrap_or(""), first.next().unwrap_or(""));
    if !version.starts_with("HTTP/1.") || first.next().is_some() || !path.starts_with('/') {
        return Err(400);
    }
    let head_only = match method {
        "GET" => false,
        "HEAD" => true,
        _ => return Err(405),
    };
    let mut out = Head { head_only, path: path.to_string(), range: None, close: version == "HTTP/1.0" };
    for l in lines {
        let Some((k, v)) = l.split_once(':') else { continue };
        let v = v.trim();
        match k.to_ascii_lowercase().as_str() {
            "range" => out.range = Some(v.to_string()),
            "connection" => out.close = out.close || v.eq_ignore_ascii_case("close"),
            "content-length" if v != "0" => return Err(400),
            "transfer-encoding" => return Err(400),
            _ => {}
        }
    }
    Ok(out)
}

/// "bytes=a-b", "bytes=a-" or "bytes=-n" as (first byte, length). None: the range is not in the file.
pub fn range(r: &str, size: u64) -> Option<(u64, u64)> {
    let (a, b) = r.strip_prefix("bytes=")?.split_once('-')?;
    if a.is_empty() {
        let n: u64 = b.parse().ok()?;
        let n = n.min(size);
        return (n > 0).then(|| (size - n, n));
    }
    let a: u64 = a.parse().ok()?;
    let b: u64 = if b.is_empty() { size.checked_sub(1)? } else { b.parse::<u64>().ok()?.min(size.checked_sub(1)?) };
    (a <= b && a < size).then(|| (a, b - a + 1))
}

enum Answer {
    Text(u16, &'static str, String),
    File { file: VFile, kind: &'static str, image: bool },
}

fn text(s: impl Into<String>) -> Answer {
    Answer::Text(200, "text/plain", s.into())
}
fn status(code: u16) -> Answer {
    Answer::Text(code, "text/plain", String::new())
}

fn route(shared: &Shared, peer: Ipv4Addr, path: &str) -> Answer {
    if path == "/ask" {
        return match shared.ask(peer) {
            Some(s) => text(s),
            None => status(404),
        };
    }
    if let Some(token) = path.strip_prefix("/state/") {
        return text(shared.state_of(peer, token));
    }
    if let Some(rest) = path.strip_prefix("/t/") {
        let (token, name) = rest.split_once('/').unwrap_or((rest, ""));
        let Some((image_name, file)) = shared.image_for(peer, token) else { return status(403) };
        if name.is_empty() {
            return Answer::Text(200, "text/html", format!("<html><body><a href=\"{image_name}\">{image_name}</a></body></html>\n"));
        }
        return if name == image_name { Answer::File { file, kind: "application/octet-stream", image: true } } else { status(404) };
    }
    match shared.file(&key(path)) {
        Some(file) => {
            let kind = if path.to_ascii_lowercase().ends_with(".efi") { "application/efi" } else { "application/octet-stream" };
            Answer::File { file, kind, image: false }
        }
        None => status(404),
    }
}

async fn head_of(s: &mut TcpStream, buf: &mut Vec<u8>) -> io::Result<Option<String>> {
    loop {
        if let Some(end) = buf.windows(4).position(|w| w == b"\r\n\r\n") {
            let head = String::from_utf8_lossy(&buf[..end]).into_owned();
            buf.drain(..end + 4);
            return Ok(Some(head));
        }
        if buf.len() > MAX_HEAD {
            return Ok(None);
        }
        let mut part = [0u8; 1024];
        let n = tokio::time::timeout(IDLE, s.read(&mut part)).await.map_err(|_| io::Error::from(io::ErrorKind::TimedOut))??;
        if n == 0 {
            return Ok(None);
        }
        buf.extend_from_slice(&part[..n]);
    }
}

async fn write(s: &mut TcpStream, b: &[u8]) -> io::Result<()> {
    tokio::time::timeout(IDLE, s.write_all(b)).await.map_err(|_| io::Error::from(io::ErrorKind::TimedOut))?
}

pub async fn serve(mut s: TcpStream, peer: Ipv4Addr, shared: Arc<Shared>) -> io::Result<()> {
    let mut buf = Vec::new();
    while let Some(h) = head_of(&mut s, &mut buf).await? {
        let (req, answer) = match parse(&h) {
            Ok(req) => {
                let a = route(&shared, peer, &req.path);
                (req, a)
            }
            Err(code) => (Head { head_only: false, path: String::new(), range: None, close: true }, status(code)),
        };
        let close = if req.close { "Connection: close\r\n" } else { "" };
        match answer {
            Answer::Text(code, kind, body) => {
                let h = format!("HTTP/1.1 {code} {}\r\nContent-Type: {kind}\r\nContent-Length: {}\r\n{close}\r\n", reason(code), body.len());
                write(&mut s, h.as_bytes()).await?;
                if !req.head_only {
                    write(&mut s, body.as_bytes()).await?;
                }
            }
            Answer::File { file, kind, image } => {
                let size = file.size();
                let (code, from, len) = match req.range.as_deref() {
                    None => (200, 0, size),
                    Some(r) => match range(r, size) {
                        Some((a, n)) => (206, a, n),
                        None => (416, 0, 0),
                    },
                };
                let extra = match code {
                    206 => format!("Content-Range: bytes {from}-{}/{size}\r\n", from + len - 1),
                    416 => format!("Content-Range: bytes */{size}\r\n"),
                    _ => String::new(),
                };
                let h = format!("HTTP/1.1 {code} {}\r\nContent-Type: {kind}\r\nContent-Length: {len}\r\nAccept-Ranges: bytes\r\n{extra}{close}\r\n", reason(code));
                write(&mut s, h.as_bytes()).await?;
                if !req.head_only {
                    let mut read = file.open().await?;
                    let mut at = from;
                    let mut part = vec![0u8; 256 << 10];
                    while at < from + len {
                        let want = (part.len() as u64).min(from + len - at) as usize;
                        let n = read.read(at, &mut part[..want]).await?;
                        if n == 0 {
                            return Err(io::ErrorKind::UnexpectedEof.into());
                        }
                        write(&mut s, &part[..n]).await?;
                        at += n as u64;
                        shared.sent(peer, n as u64, image);
                    }
                }
            }
        }
        if req.close {
            break;
        }
    }
    Ok(())
}

fn reason(code: u16) -> &'static str {
    match code {
        200 => "OK",
        206 => "Partial Content",
        403 => "Forbidden",
        404 => "Not Found",
        405 => "Method Not Allowed",
        416 => "Range Not Satisfiable",
        _ => "Bad Request",
    }
}
