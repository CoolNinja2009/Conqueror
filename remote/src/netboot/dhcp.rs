//! Proxy DHCP for PXE (no address is ever given out: the router of the network does that). It answers only a client
//! that asks for a start over the network: option 60 "PXEClient" or "HTTPClient".

use std::net::Ipv4Addr;

const MAGIC: [u8; 4] = [99, 130, 83, 99];
pub const DISCOVER: u8 = 1;
pub const OFFER: u8 = 2;
pub const REQUEST: u8 = 3;
pub const ACK: u8 = 5;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Ask {
    pub kind: u8,
    pub xid: [u8; 4],
    pub flags: [u8; 2],
    pub ciaddr: Ipv4Addr,
    pub mac: [u8; 6],
    pub http: bool,
    pub arch: u16,
    pub uuid: Option<Vec<u8>>,
    pub server: Option<Ipv4Addr>,
    /// The address that the PC asks the router for (option 50).
    pub wanted: Option<Ipv4Addr>,
}

impl Ask {
    /// UEFI for x64: PXE (7, 9) or HTTP boot (16).
    pub fn uefi_x64(&self) -> bool {
        if self.http {
            self.arch == 16
        } else {
            matches!(self.arch, 7 | 9)
        }
    }
    pub fn mac_text(&self) -> String {
        self.mac.iter().map(|b| format!("{b:02x}")).collect::<Vec<_>>().join(":")
    }
}

/// None for each packet that is not a clean request of a start over the network.
pub fn parse(p: &[u8]) -> Option<Ask> {
    if p.len() < 240 || p[0] != 1 || p[1] != 1 || p[2] != 6 || p[236..240] != MAGIC {
        return None;
    }
    // A relayed request comes from an other network: not for this server.
    if p[24..28] != [0; 4] {
        return None;
    }
    let mut a = Ask {
        kind: 0,
        xid: p[4..8].try_into().ok()?,
        flags: p[10..12].try_into().ok()?,
        ciaddr: Ipv4Addr::new(p[12], p[13], p[14], p[15]),
        mac: p[28..34].try_into().ok()?,
        http: false,
        arch: u16::MAX,
        uuid: None,
        server: None,
        wanted: None,
    };
    let mut class = false;
    let mut at = 240;
    while at < p.len() {
        let code = p[at];
        at += 1;
        if code == 255 {
            break;
        }
        if code == 0 {
            continue;
        }
        let len = usize::from(*p.get(at)?);
        let v = p.get(at + 1..at + 1 + len)?;
        at += 1 + len;
        match code {
            50 if len == 4 => a.wanted = Some(Ipv4Addr::new(v[0], v[1], v[2], v[3])),
            53 if len == 1 => a.kind = v[0],
            54 if len == 4 => a.server = Some(Ipv4Addr::new(v[0], v[1], v[2], v[3])),
            60 => {
                a.http = v.starts_with(b"HTTPClient");
                class = a.http || v.starts_with(b"PXEClient");
            }
            93 if len >= 2 => a.arch = u16::from_be_bytes([v[0], v[1]]),
            97 if len <= 32 => a.uuid = Some(v.to_vec()),
            _ => {}
        }
    }
    (class && a.kind != 0).then_some(a)
}

fn option(out: &mut Vec<u8>, code: u8, v: &[u8]) {
    out.push(code);
    out.push(v.len() as u8);
    out.extend_from_slice(v);
}

/// The answer: an OFFER or an ACK with the start file and no address (yiaddr stays 0).
pub fn reply(a: &Ask, kind: u8, server: Ipv4Addr, file: &str) -> Vec<u8> {
    let mut p = vec![0u8; 236];
    p[0] = 2;
    p[1] = 1;
    p[2] = 6;
    p[4..8].copy_from_slice(&a.xid);
    p[10..12].copy_from_slice(&a.flags);
    p[12..16].copy_from_slice(&a.ciaddr.octets());
    p[20..24].copy_from_slice(&server.octets()); // siaddr: the server of the start file
    p[28..34].copy_from_slice(&a.mac);
    let name = file.as_bytes();
    let n = name.len().min(127);
    p[108..108 + n].copy_from_slice(&name[..n]);
    p.extend_from_slice(&MAGIC);
    option(&mut p, 53, &[kind]);
    option(&mut p, 54, &server.octets());
    option(&mut p, 60, if a.http { b"HTTPClient" } else { b"PXEClient" });
    if let Some(u) = &a.uuid {
        option(&mut p, 97, u);
    }
    if !a.http {
        // PXE_DISCOVERY_CONTROL 8: take the start file of this answer, search for no boot server.
        option(&mut p, 43, &[6, 1, 8, 255]);
        option(&mut p, 66, server.to_string().as_bytes());
    }
    option(&mut p, 67, &name[..n]);
    p.push(255);
    p.resize(p.len().max(300), 0);
    p
}
