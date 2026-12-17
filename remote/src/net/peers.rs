//! The paired peers of this identity (`peers.txt` in the network folder) and the device id of this computer
//! (`device.id`, which a reset keeps). A peer is known by its device id and its public key: a paired device that
//! shows another key gets a key-change warning, and its sessions are refused until the user pairs again.

use std::path::Path;

use super::identity::{write_atomic, IdError};

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Peer {
    pub device: [u8; 16],
    pub public: [u8; 32],
    pub name: String,
    /// Seconds since 1970 (UTC) of the pairing.
    pub since: u64,
}

#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Book {
    pub peers: Vec<Peer>,
}

pub const MAX_PEERS: usize = 256;

impl Book {
    pub fn by_key(&self, public: &[u8; 32]) -> Option<&Peer> {
        self.peers.iter().find(|p| p.public == *public)
    }

    pub fn by_device(&self, device: &[u8; 16]) -> Option<&Peer> {
        self.peers.iter().find(|p| p.device == *device)
    }

    /// Adds a peer, or replaces the peer with the same device id or the same key.
    pub fn upsert(&mut self, p: Peer) {
        self.peers.retain(|q| q.device != p.device && q.public != p.public);
        if self.peers.len() >= MAX_PEERS {
            self.peers.remove(0);
        }
        self.peers.push(p);
    }

    pub fn remove(&mut self, device: &[u8; 16]) -> bool {
        let n = self.peers.len();
        self.peers.retain(|q| q.device != *device);
        n != self.peers.len()
    }

    pub fn to_text(&self) -> String {
        let mut s = String::from("conqueror-peers 1\n");
        for p in &self.peers {
            s += &format!("peer {} {} {} {}\n", hex::encode(p.device), hex::encode(p.public), hex::encode(p.name.as_bytes()), p.since);
        }
        s
    }

    /// Reads the file. A line that does not parse is left out (the file is not a trust anchor for anything
    /// that a missing line can make weaker: a missing peer must pair again).
    pub fn from_text(text: &str) -> Book {
        let mut b = Book::default();
        let mut lines = text.lines();
        if lines.next() != Some("conqueror-peers 1") {
            return b;
        }
        for line in lines {
            let v: Vec<&str> = line.split(' ').collect();
            if let ["peer", d, k, n, t] = v.as_slice() {
                let device = hex::decode(d).ok().and_then(|x| <[u8; 16]>::try_from(x).ok());
                let public = hex::decode(k).ok().and_then(|x| <[u8; 32]>::try_from(x).ok());
                let name = hex::decode(n).ok().and_then(|x| String::from_utf8(x).ok());
                if let (Some(device), Some(public), Some(name), Ok(since)) = (device, public, name, t.parse()) {
                    if b.peers.len() < MAX_PEERS {
                        b.upsert(Peer { device, public, name, since });
                    }
                }
            }
        }
        b
    }

    pub fn load(path: &Path) -> Book {
        std::fs::read_to_string(path).map(|t| Book::from_text(&t)).unwrap_or_default()
    }

    pub fn save(&self, path: &Path) -> Result<(), IdError> {
        write_atomic(path, self.to_text().as_bytes())
    }
}

/// The device id of this computer for this Windows user: made once, kept by a reset.
pub fn device_id(dir: &Path) -> [u8; 16] {
    let path = dir.join("device.id");
    if let Some(d) = std::fs::read_to_string(&path).ok().and_then(|t| hex::decode(t.trim()).ok()).and_then(|b| <[u8; 16]>::try_from(b).ok()) {
        return d;
    }
    let d: [u8; 16] = super::identity::random();
    let _ = std::fs::create_dir_all(dir);
    let _ = write_atomic(&path, hex::encode(d).as_bytes());
    d
}

pub fn now_secs() -> u64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn book_round_trip() {
        let mut b = Book::default();
        b.upsert(Peer { device: [1; 16], public: [2; 32], name: "Bo ä".into(), since: 5 });
        b.upsert(Peer { device: [3; 16], public: [4; 32], name: "Cy".into(), since: 6 });
        // The same device with a new key replaces the old entry.
        b.upsert(Peer { device: [1; 16], public: [9; 32], name: "Bo".into(), since: 7 });
        assert_eq!(b.peers.len(), 2);
        assert_eq!(b.by_device(&[1; 16]).unwrap().public, [9; 32]);
        assert!(b.by_key(&[2; 32]).is_none());
        let back = Book::from_text(&b.to_text());
        assert_eq!(back, b);
        assert!(back.clone().remove(&[3; 16]));
        // Bad lines are left out.
        let t = format!("{}peer zz 00 00 1\npeer\n", b.to_text());
        assert_eq!(Book::from_text(&t).peers.len(), 2);
        assert!(Book::from_text("other\n").peers.is_empty());
    }
}
