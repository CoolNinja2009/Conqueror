//! The shares of this computer (`shares.txt` in the network folder): a name, a root, and the permission of each
//! paired computer or guest. A root is a folder of this computer, or a remote location of this computer (a URL such
//! as sftp://me@host/srv): peers then use the location through this computer, and its credentials stay here.
//!
//! Guest codes live in memory only: a code is for one share, expires after 10 minutes and allows 3 tries.

use std::path::Path;
use std::time::{Duration, Instant};

use super::identity::{write_atomic, IdError};
use super::wire;

pub const PERM_NONE: u8 = 0;
pub const PERM_READ: u8 = 1;
pub const PERM_WRITE: u8 = 2;
pub const MAX_SHARES: usize = 64;
pub const MAX_GRANTS: usize = 1024;
const CODE_LIFE: Duration = Duration::from_secs(600);
const CODE_TRIES: u8 = 3;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Share {
    pub name: String,
    pub root: String,
}

/// Who a grant is for: "dev:<device hex>" (a paired computer) or "key:<public key hex>" (a guest).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Grant {
    pub share: String,
    pub who: String,
    /// The name of the computer when the grant was made, for the list in the app.
    pub name: String,
    pub perm: u8,
}

#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct ShareBook {
    pub shares: Vec<Share>,
    pub grants: Vec<Grant>,
}

pub fn who_device(d: &[u8; 16]) -> String {
    format!("dev:{}", hex::encode(d))
}

pub fn who_key(k: &[u8; 32]) -> String {
    format!("key:{}", hex::encode(k))
}

/// A share name: one safe file name of at most 64 bytes.
pub fn good_name(n: &str) -> bool {
    n.len() <= 64 && wire::safe_name(n).is_some()
}

impl ShareBook {
    pub fn share(&self, name: &str) -> Option<&Share> {
        self.shares.iter().find(|s| s.name.eq_ignore_ascii_case(name))
    }

    /// The permission of a computer (by device, when it is paired) or a guest (by key) on a share.
    pub fn perm(&self, share: &str, device: Option<&[u8; 16]>, key: &[u8; 32]) -> u8 {
        let (d, k) = (device.map(who_device), who_key(key));
        self.grants
            .iter()
            .filter(|g| g.share.eq_ignore_ascii_case(share) && (Some(&g.who) == d.as_ref() || g.who == k))
            .map(|g| g.perm)
            .max()
            .unwrap_or(PERM_NONE)
    }

    /// The shares that a computer or guest can see, with its permission.
    pub fn visible(&self, device: Option<&[u8; 16]>, key: &[u8; 32]) -> Vec<(String, u8)> {
        self.shares
            .iter()
            .map(|s| (s.name.clone(), self.perm(&s.name, device, key)))
            .filter(|(_, p)| *p != PERM_NONE)
            .collect()
    }

    /// Adds or changes a share. An empty root removes it and its grants.
    pub fn set(&mut self, name: &str, root: &str) -> Result<(), String> {
        if !good_name(name) {
            return Err("The name of a share must be a valid file name of 64 characters or fewer.".into());
        }
        if root.is_empty() {
            self.shares.retain(|s| !s.name.eq_ignore_ascii_case(name));
            self.grants.retain(|g| !g.share.eq_ignore_ascii_case(name));
            return Ok(());
        }
        if root.len() > 1024 || root.chars().any(|c| c.is_control()) {
            return Err("The folder of the share is not valid.".into());
        }
        if let Some(s) = self.shares.iter_mut().find(|s| s.name.eq_ignore_ascii_case(name)) {
            s.root = root.to_string();
        } else {
            if self.shares.len() >= MAX_SHARES {
                return Err(format!("Share {MAX_SHARES} folders or fewer."));
            }
            self.shares.push(Share { name: name.to_string(), root: root.to_string() });
        }
        Ok(())
    }

    /// Sets the permission of a computer or guest on a share; PERM_NONE removes the grant.
    pub fn allow(&mut self, share: &str, who: &str, name: &str, perm: u8) -> Result<(), String> {
        let share = self.share(share).ok_or("There is no share with this name.")?.name.clone();
        self.grants.retain(|g| !(g.share == share && g.who == who));
        if perm != PERM_NONE {
            if self.grants.len() >= MAX_GRANTS {
                return Err("There are too many permissions.".into());
            }
            self.grants.push(Grant { share, who: who.to_string(), name: name.to_string(), perm: perm.min(PERM_WRITE) });
        }
        Ok(())
    }

    /// Removes all the grants of a computer (when it is forgotten).
    pub fn forget(&mut self, who: &str) {
        self.grants.retain(|g| g.who != who);
    }

    pub fn to_text(&self) -> String {
        let mut s = String::from("conqueror-shares 1\n");
        for x in &self.shares {
            s += &format!("share {} {}\n", hex::encode(&x.name), hex::encode(&x.root));
        }
        for g in &self.grants {
            s += &format!("grant {} {} {} {}\n", hex::encode(&g.share), g.who, hex::encode(&g.name), g.perm);
        }
        s
    }

    pub fn from_text(text: &str) -> ShareBook {
        let mut b = ShareBook::default();
        let mut lines = text.lines();
        if lines.next() != Some("conqueror-shares 1") {
            return b;
        }
        let un = |h: &str| hex::decode(h).ok().and_then(|x| String::from_utf8(x).ok());
        for line in lines {
            match line.split(' ').collect::<Vec<_>>().as_slice() {
                ["share", n, r] => {
                    if let (Some(n), Some(r)) = (un(n), un(r)) {
                        let _ = b.set(&n, &r);
                    }
                }
                ["grant", s, w, n, p] => {
                    let good_who = (w.starts_with("dev:") && w.len() == 36) || (w.starts_with("key:") && w.len() == 68);
                    if let (Some(s), Some(n), Ok(p), true) = (un(s), un(n), p.parse::<u8>(), good_who) {
                        let _ = b.allow(&s, w, &n, p);
                    }
                }
                _ => {}
            }
        }
        b
    }

    pub fn load(path: &Path) -> ShareBook {
        std::fs::read_to_string(path).map(|t| ShareBook::from_text(&t)).unwrap_or_default()
    }

    pub fn save(&self, path: &Path) -> Result<(), IdError> {
        write_atomic(path, self.to_text().as_bytes())
    }
}

/// A guest code that the owner made: 9 digits. The first 3 digits pick the code (they go over the network in
/// clear); the whole code is the SPAKE2 password.
pub struct GuestCode {
    pub code: String,
    pub share: String,
    pub perm: u8,
    made: Instant,
    tries: u8,
}

#[derive(Default)]
pub struct Codes {
    list: Vec<GuestCode>,
}

impl Codes {
    pub fn make(&mut self, share: &str, perm: u8) -> String {
        self.list.retain(|c| c.made.elapsed() < CODE_LIFE);
        let mut b = [0u8; 8];
        loop {
            getrandom::fill(&mut b).expect("the system random source");
            let n = u64::from_le_bytes(b) % 1_000_000_000;
            let code = format!("{:09}", n);
            if !self.list.iter().any(|c| c.code[..3] == code[..3]) {
                self.list.push(GuestCode { code: code.clone(), share: share.to_string(), perm, made: Instant::now(), tries: 0 });
                return format!("{} {} {}", &code[..3], &code[3..6], &code[6..]);
            }
        }
    }

    /// The code that a slot (its first 3 digits) picks, if it is still valid.
    pub fn find(&self, slot: &str) -> Option<&GuestCode> {
        self.list.iter().find(|c| c.code[..3] == *slot && c.made.elapsed() < CODE_LIFE && c.tries < CODE_TRIES)
    }

    /// Counts a try: after 3, find does not give the code any more. It stays in the list for `used`.
    pub fn wrong(&mut self, slot: &str) {
        if let Some(c) = self.list.iter_mut().find(|c| c.code[..3] == *slot) {
            c.tries = c.tries.saturating_add(1);
        }
    }

    /// A code works one time: false when another computer used it first.
    pub fn used(&mut self, code: &str) -> bool {
        let n = self.list.len();
        self.list.retain(|c| c.code != code);
        self.list.len() < n
    }
}

/// A code as the user types it: 9 digits, other characters are left out.
pub fn normalize_code(text: &str) -> Option<String> {
    let d: String = text.chars().filter(|c| c.is_ascii_digit()).collect();
    (d.len() == 9).then_some(d)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn book() {
        let mut b = ShareBook::default();
        b.set("Photos", r"C:\Users\Ana\Pictures").unwrap();
        b.set("Server", "sftp://me@host/srv").unwrap();
        assert!(b.set("a/b", r"C:\x").is_err());
        assert!(b.set("nul", r"C:\x").is_err());
        let (d, k) = ([1u8; 16], [2u8; 32]);
        b.allow("photos", &who_device(&d), "Bo", PERM_READ).unwrap();
        b.allow("Server", &who_key(&k), "Guest", PERM_WRITE).unwrap();
        assert!(b.allow("Nothing", &who_device(&d), "Bo", PERM_READ).is_err());
        assert_eq!(b.perm("Photos", Some(&d), &[9; 32]), PERM_READ);
        assert_eq!(b.perm("Photos", None, &k), PERM_NONE);
        assert_eq!(b.perm("Server", None, &k), PERM_WRITE);
        assert_eq!(b.visible(Some(&d), &[9; 32]), vec![("Photos".to_string(), PERM_READ)]);
        let back = ShareBook::from_text(&b.to_text());
        assert_eq!(back, b);
        b.allow("Photos", &who_device(&d), "Bo", PERM_NONE).unwrap();
        assert_eq!(b.perm("Photos", Some(&d), &[9; 32]), PERM_NONE);
        b.set("Server", "").unwrap();
        assert!(b.share("Server").is_none() && b.grants.is_empty());
        assert!(ShareBook::from_text("conqueror-shares 1\ngrant zz key:00 00 1\nshare\n").shares.is_empty());
    }

    #[test]
    fn codes() {
        let mut c = Codes::default();
        let shown = c.make("Photos", PERM_READ);
        let code = normalize_code(&shown).unwrap();
        assert_eq!(shown.len(), 11);
        assert_eq!(c.find(&code[..3]).unwrap().share, "Photos");
        c.wrong(&code[..3]);
        c.wrong(&code[..3]);
        assert!(c.find(&code[..3]).is_some());
        c.wrong(&code[..3]);
        assert!(c.find(&code[..3]).is_none());
        let code = normalize_code(&c.make("Photos", PERM_READ)).unwrap();
        // The third try can be the correct one, and only one of two computers at the same time gets the code.
        for _ in 0..3 {
            c.wrong(&code[..3]);
        }
        assert!(c.used(&code) && !c.used(&code));
        assert!(c.find(&code[..3]).is_none());
        assert!(normalize_code("12 34").is_none());
        assert_eq!(normalize_code("123-456 789").as_deref(), Some("123456789"));
    }
}
