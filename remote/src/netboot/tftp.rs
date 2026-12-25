//! TFTP, read only (RFC 1350, 2347, 2348, 2349, 7440). One transfer has one socket that is connected to its client,
//! so an other computer can not put packets into it.

use std::io;
use std::time::Duration;

use tokio::net::UdpSocket;

use super::files::VFile;

pub const RRQ: u16 = 1;
pub const WRQ: u16 = 2;
pub const DATA: u16 = 3;
pub const ACK: u16 = 4;
pub const ERROR: u16 = 5;
pub const OACK: u16 = 6;
/// The largest block: it goes in one Ethernet packet.
const MAX_BLOCK: u64 = 1468;
const MAX_WINDOW: u64 = 16;
const TRIES: u32 = 5;

#[derive(Debug, Default, PartialEq, Eq)]
pub struct Read {
    pub name: String,
    pub blksize: Option<u64>,
    pub tsize: bool,
    pub window: Option<u64>,
    pub timeout: Option<u64>,
}

/// The request of a read, or the error code for the client.
pub fn parse(p: &[u8]) -> Result<Read, u16> {
    if p.len() < 4 || p.len() > 512 {
        return Err(4);
    }
    match u16::from_be_bytes([p[0], p[1]]) {
        RRQ => {}
        WRQ => return Err(2), // no write, ever
        _ => return Err(4),
    }
    if p[p.len() - 1] != 0 {
        return Err(4);
    }
    let mut words = p[2..p.len() - 1].split(|&b| b == 0).map(|w| std::str::from_utf8(w).map_err(|_| 4u16));
    let name = words.next().ok_or(4u16)??.to_string();
    let mode = words.next().ok_or(4u16)??;
    if name.is_empty() || !mode.eq_ignore_ascii_case("octet") {
        return Err(4);
    }
    let mut r = Read { name, ..Read::default() };
    while let Some(k) = words.next() {
        let k = k?.to_ascii_lowercase();
        let v: u64 = words.next().ok_or(4u16)??.parse().map_err(|_| 8u16)?;
        match k.as_str() {
            "blksize" if v >= 8 => r.blksize = Some(v.min(MAX_BLOCK)),
            "tsize" => r.tsize = true,
            "windowsize" if v >= 1 => r.window = Some(v.min(MAX_WINDOW)),
            "timeout" if (1..=255).contains(&v) => r.timeout = Some(v.min(10)),
            _ => {}
        }
    }
    Ok(r)
}

pub fn error(code: u16, text: &str) -> Vec<u8> {
    let mut p = vec![0, ERROR as u8];
    p.extend_from_slice(&code.to_be_bytes());
    p.extend_from_slice(text.as_bytes());
    p.push(0);
    p
}

/// The block number of the next ACK, or None after the time limit.
async fn ack(sock: &UdpSocket, wait: Duration) -> io::Result<Option<u16>> {
    let mut b = [0u8; 516];
    let end = tokio::time::Instant::now() + wait;
    loop {
        let n = match tokio::time::timeout_at(end, sock.recv(&mut b)).await {
            Err(_) => return Ok(None),
            Ok(n) => n?,
        };
        if n >= 4 && u16::from_be_bytes([b[0], b[1]]) == ACK {
            return Ok(Some(u16::from_be_bytes([b[2], b[3]])));
        }
        if n >= 2 && u16::from_be_bytes([b[0], b[1]]) == ERROR {
            return Err(io::ErrorKind::ConnectionAborted.into());
        }
    }
}

/// Sends one file. `sent` gets the bytes that the client confirmed.
pub async fn send(sock: UdpSocket, r: Read, file: VFile, mut sent: impl FnMut(u64)) -> io::Result<()> {
    let size = file.size();
    let block = r.blksize.unwrap_or(512);
    let window = r.window.unwrap_or(1);
    let wait = Duration::from_secs(r.timeout.unwrap_or(2));
    let mut read = file.open().await?;
    if r.blksize.is_some() || r.tsize || r.window.is_some() || r.timeout.is_some() {
        let mut p = vec![0, OACK as u8];
        let mut add = |k: &str, v: u64| {
            for s in [k.to_string(), v.to_string()] {
                p.extend_from_slice(s.as_bytes());
                p.push(0);
            }
        };
        if r.blksize.is_some() {
            add("blksize", block);
        }
        if r.tsize {
            add("tsize", size);
        }
        if r.window.is_some() {
            add("windowsize", window);
        }
        if let Some(t) = r.timeout {
            add("timeout", t);
        }
        let mut tries = 0;
        loop {
            sock.send(&p).await?;
            if ack(&sock, wait).await? == Some(0) {
                break;
            }
            tries += 1;
            if tries >= TRIES {
                return Err(io::ErrorKind::TimedOut.into());
            }
        }
    }
    // Blocks count from 1. A file that is a multiple of the block size ends with an empty block. The number on the
    // wire has 16 bits and starts again at 0.
    let blocks = size / block + 1;
    let mut done = 0u64; // confirmed blocks
    let mut tries = 0;
    let mut data = vec![0u8; 4 + block as usize];
    while done < blocks {
        let count = window.min(blocks - done);
        for i in 1..=count {
            let n = read.read((done + i - 1) * block, &mut data[4..]).await?;
            data[..2].copy_from_slice(&DATA.to_be_bytes());
            data[2..4].copy_from_slice(&((done + i) as u16).to_be_bytes());
            sock.send(&data[..4 + n]).await?;
        }
        let got = loop {
            match ack(&sock, wait).await? {
                None => break None,
                Some(a) => {
                    // How many blocks of this window the number confirms. An old ACK is not in the window.
                    let k = u64::from(a.wrapping_sub(done as u16));
                    if (1..=count).contains(&k) {
                        break Some(k);
                    }
                    // With a window, the ACK of the block before it says that the first block was lost (RFC 7440). Without
                    // a window, an ACK that comes twice must not send the block twice.
                    if k == 0 && window > 1 {
                        break None;
                    }
                }
            }
        };
        match got {
            Some(k) => {
                done += k;
                tries = 0;
                sent((done * block).min(size));
            }
            None => {
                tries += 1;
                if tries >= TRIES {
                    return Err(io::ErrorKind::TimedOut.into());
                }
            }
        }
    }
    Ok(())
}
