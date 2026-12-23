//! The identity of this Windows user on the Conqueror network (docs/notes/network-protocol.md, "Setup").
//!
//! The identity is an X25519 key pair. The public key is the identity that other peers see and pair with. The
//! private key is kept only in sealed form: XChaCha20-Poly1305 with a key that Argon2id makes from the password.
//! A second sealed copy can use a key from Windows Hello, and a recovery file has a third copy, sealed with a
//! recovery code. The password itself is never written and never sent.

use std::path::{Path, PathBuf};

use argon2::{Algorithm, Argon2, Params, Version};
use chacha20poly1305::aead::{Aead, KeyInit, Payload};
use chacha20poly1305::{XChaCha20Poly1305, XNonce};
use sha2::{Digest, Sha256};
use zeroize::Zeroizing;

pub type Secret = Zeroizing<[u8; 32]>;

/// The Noise pattern of every session. The identity key is the static key of this pattern.
pub const NOISE: &str = "Noise_XX_25519_ChaChaPoly_BLAKE2s";

pub const MIN_PASSWORD: usize = 12;
pub const MAX_USER: usize = 32;

/// Who can see this computer on the network.
pub const VIS_EVERYONE: u8 = 0;
pub const VIS_CONTACTS: u8 = 1;
pub const VIS_HIDDEN: u8 = 2;

/// Argon2id cost: 64 MiB, 3 passes, 1 lane (about 0.3 s on a desktop computer). The file keeps the values, so a
/// later version can make them larger.
pub const KDF_PASSWORD: Kdf = Kdf { m: 64 * 1024, t: 3, p: 1 };
/// A recovery code has 125 random bits: a smaller cost is sufficient.
pub const KDF_RECOVERY: Kdf = Kdf { m: 19 * 1024, t: 2, p: 1 };

const AAD_PASSWORD: &[u8] = b"conqueror-identity-v1/password";
const AAD_HELLO: &[u8] = b"conqueror-identity-v1/hello";
const AAD_RECOVERY: &[u8] = b"conqueror-identity-v1/recovery";
const SEALED_LEN: usize = 24 + 32 + 16;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Kdf {
    pub m: u32,
    pub t: u32,
    pub p: u32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Identity {
    pub user: String,
    pub visibility: u8,
    /// Listen and announce only on networks that Windows calls private.
    pub private_only: bool,
    pub public: [u8; 32],
    pub salt: [u8; 16],
    pub kdf: Kdf,
    /// The private key, sealed with the password's key: nonce (24 bytes) and ciphertext (48 bytes).
    pub sealed: Vec<u8>,
    /// The Windows Hello copy: the challenge that Hello signs, and the private key sealed with the signature's hash.
    pub hello: Option<(Vec<u8>, Vec<u8>)>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum IdError {
    /// The password, the recovery code or the Hello key does not open the sealed key.
    Wrong,
    /// Bad input (a short password, an empty user name); the text says why.
    Invalid(&'static str),
    /// A file that does not parse.
    Corrupt,
    Io(String),
}

impl From<std::io::Error> for IdError {
    fn from(e: std::io::Error) -> Self {
        IdError::Io(e.to_string())
    }
}

pub fn random<const N: usize>() -> [u8; N] {
    let mut b = [0u8; N];
    getrandom::fill(&mut b).expect("the system random number generator works");
    b
}

/// Argon2id of a secret and a salt.
pub fn derive(secret: &[u8], salt: &[u8], kdf: Kdf) -> Result<Secret, IdError> {
    let params = Params::new(kdf.m, kdf.t, kdf.p, Some(32)).map_err(|_| IdError::Corrupt)?;
    let mut out = Zeroizing::new([0u8; 32]);
    Argon2::new(Algorithm::Argon2id, Version::V0x13, params)
        .hash_password_into(secret, salt, out.as_mut())
        .map_err(|_| IdError::Corrupt)?;
    Ok(out)
}

fn aad(label: &[u8], public: &[u8; 32]) -> Vec<u8> {
    let mut a = label.to_vec();
    a.extend_from_slice(public);
    a
}

/// Seals 32 bytes: a random nonce and the ciphertext. The public key is in the associated data, so a sealed key
/// does not open under another identity.
pub fn seal(key: &[u8; 32], label: &[u8], public: &[u8; 32], plain: &[u8; 32]) -> Vec<u8> {
    let cipher = XChaCha20Poly1305::new_from_slice(key).expect("a 32-byte key");
    let nonce: [u8; 24] = random();
    let ct = cipher
        .encrypt(&XNonce::from(nonce), Payload { msg: plain, aad: &aad(label, public) })
        .expect("encryption of 32 bytes does not fail");
    let mut out = nonce.to_vec();
    out.extend_from_slice(&ct);
    out
}

pub fn unseal(key: &[u8; 32], label: &[u8], public: &[u8; 32], sealed: &[u8]) -> Result<Secret, IdError> {
    if sealed.len() != SEALED_LEN {
        return Err(IdError::Corrupt);
    }
    let cipher = XChaCha20Poly1305::new_from_slice(key).expect("a 32-byte key");
    let nonce: [u8; 24] = sealed[..24].try_into().expect("24 bytes");
    let plain = Zeroizing::new(
        cipher
            .decrypt(&XNonce::from(nonce), Payload { msg: &sealed[24..], aad: &aad(label, public) })
            .map_err(|_| IdError::Wrong)?,
    );
    let mut out = Zeroizing::new([0u8; 32]);
    out.copy_from_slice(&plain);
    // The private key must give the public key, or the file was changed.
    if public_of(&out) != *public {
        return Err(IdError::Corrupt);
    }
    Ok(out)
}

/// The X25519 public key of a private key.
pub fn public_of(private: &[u8; 32]) -> [u8; 32] {
    x25519_base(private)
}

/// X25519 with the base point (RFC 7748), through the Diffie-Hellman of snow's resolver.
fn x25519_base(private: &[u8; 32]) -> [u8; 32] {
    use snow::params::DHChoice;
    use snow::resolvers::{CryptoResolver, DefaultResolver};
    let mut dh = DefaultResolver.resolve_dh(&DHChoice::Curve25519).expect("Curve25519 in the default resolver");
    dh.set(private);
    let mut out = [0u8; 32];
    out.copy_from_slice(dh.pubkey());
    out
}

/// Checks a user name: 1 to 32 characters after the trim, no control characters.
pub fn check_user(user: &str) -> Result<String, IdError> {
    let u = user.trim();
    if u.is_empty() {
        return Err(IdError::Invalid("Type a user name."));
    }
    if u.chars().count() > MAX_USER {
        return Err(IdError::Invalid("Use 32 characters or fewer for the user name."));
    }
    if u.chars().any(|c| c.is_control()) {
        return Err(IdError::Invalid("The user name can not have control characters."));
    }
    Ok(u.to_string())
}

pub fn check_password(pw: &str) -> Result<(), IdError> {
    if pw.chars().count() < MIN_PASSWORD {
        return Err(IdError::Invalid("Use at least 12 characters for the password."));
    }
    Ok(())
}

impl Identity {
    /// A new identity with a new key pair. Returns the identity and its private key.
    pub fn create(user: &str, password: &str, visibility: u8, private_only: bool, kdf: Kdf) -> Result<(Identity, Secret), IdError> {
        let user = check_user(user)?;
        check_password(password)?;
        if visibility > VIS_HIDDEN {
            return Err(IdError::Invalid("The visibility is not valid."));
        }
        let private: Secret = Zeroizing::new(random());
        Identity::with_key(&user, password, visibility, private_only, kdf, private)
    }

    /// An identity for a key that exists (a restore from a recovery file).
    pub fn with_key(user: &str, password: &str, visibility: u8, private_only: bool, kdf: Kdf, private: Secret) -> Result<(Identity, Secret), IdError> {
        let user = check_user(user)?;
        check_password(password)?;
        let public = x25519_base(&private);
        let salt: [u8; 16] = random();
        let key = derive(password.as_bytes(), &salt, kdf)?;
        let sealed = seal(&key, AAD_PASSWORD, &public, &private);
        Ok((Identity { user, visibility, private_only, public, salt, kdf, sealed, hello: None }, private))
    }

    pub fn unlock(&self, password: &str) -> Result<Secret, IdError> {
        let key = derive(password.as_bytes(), &self.salt, self.kdf)?;
        unseal(&key, AAD_PASSWORD, &self.public, &self.sealed)
    }

    /// Adds the Windows Hello copy: `sig` is Hello's signature of `challenge`.
    pub fn set_hello(&mut self, private: &[u8; 32], challenge: Vec<u8>, sig: &[u8]) {
        let key = hello_key(sig);
        self.hello = Some((challenge, seal(&key, AAD_HELLO, &self.public, private)));
    }

    pub fn unlock_hello(&self, sig: &[u8]) -> Result<Secret, IdError> {
        let (_, sealed) = self.hello.as_ref().ok_or(IdError::Wrong)?;
        unseal(&hello_key(sig), AAD_HELLO, &self.public, sealed)
    }

    pub fn fingerprint(&self) -> String {
        fingerprint(&self.public)
    }

    pub fn to_text(&self) -> String {
        let mut s = String::from("conqueror-identity 1\n");
        s += &format!("user {}\n", hex::encode(self.user.as_bytes()));
        s += &format!("visibility {}\n", self.visibility);
        s += &format!("private-only {}\n", self.private_only as u8);
        s += &format!("public {}\n", hex::encode(self.public));
        s += &format!("salt {}\n", hex::encode(self.salt));
        s += &format!("kdf {} {} {}\n", self.kdf.m, self.kdf.t, self.kdf.p);
        s += &format!("key {}\n", hex::encode(&self.sealed));
        if let Some((c, k)) = &self.hello {
            s += &format!("hello {} {}\n", hex::encode(c), hex::encode(k));
        }
        s
    }

    pub fn from_text(text: &str) -> Result<Identity, IdError> {
        let mut lines = text.lines();
        if lines.next() != Some("conqueror-identity 1") {
            return Err(IdError::Corrupt);
        }
        let (mut user, mut vis, mut po, mut public, mut salt, mut kdf, mut sealed, mut hello) =
            (None, None, None, None, None, None, None, None);
        for line in lines {
            let mut w = line.split(' ');
            let k = w.next().unwrap_or("");
            let v: Vec<&str> = w.collect();
            match (k, v.as_slice()) {
                ("user", [h]) => user = Some(String::from_utf8(hex::decode(h).map_err(|_| IdError::Corrupt)?).map_err(|_| IdError::Corrupt)?),
                ("visibility", [n]) => vis = n.parse::<u8>().ok().filter(|v| *v <= VIS_HIDDEN),
                ("private-only", [n]) => po = Some(*n == "1"),
                ("public", [h]) => public = hex32(h),
                ("salt", [h]) => salt = hex::decode(h).ok().and_then(|b| <[u8; 16]>::try_from(b).ok()),
                ("kdf", [m, t, p]) => kdf = Some(Kdf { m: m.parse().map_err(|_| IdError::Corrupt)?, t: t.parse().map_err(|_| IdError::Corrupt)?, p: p.parse().map_err(|_| IdError::Corrupt)? }),
                ("key", [h]) => sealed = hex::decode(h).ok().filter(|b| b.len() == SEALED_LEN),
                ("hello", [c, h]) => {
                    hello = Some((hex::decode(c).map_err(|_| IdError::Corrupt)?, hex::decode(h).map_err(|_| IdError::Corrupt)?))
                }
                ("", []) => {}
                _ => return Err(IdError::Corrupt),
            }
        }
        let user = check_user(&user.ok_or(IdError::Corrupt)?).map_err(|_| IdError::Corrupt)?;
        let kdf = kdf.ok_or(IdError::Corrupt)?;
        // A file with a very large cost would make each unlock take minutes: refuse it.
        if kdf.m > 4 * 1024 * 1024 || kdf.t > 64 || kdf.p == 0 || kdf.p > 16 {
            return Err(IdError::Corrupt);
        }
        Ok(Identity {
            user,
            visibility: vis.ok_or(IdError::Corrupt)?,
            private_only: po.ok_or(IdError::Corrupt)?,
            public: public.ok_or(IdError::Corrupt)?,
            salt: salt.ok_or(IdError::Corrupt)?,
            kdf,
            sealed: sealed.ok_or(IdError::Corrupt)?,
            hello,
        })
    }

    pub fn load(path: &Path) -> Result<Option<Identity>, IdError> {
        match std::fs::read_to_string(path) {
            Ok(t) => Identity::from_text(&t).map(Some),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(None),
            Err(e) => Err(e.into()),
        }
    }

    pub fn save(&self, path: &Path) -> Result<(), IdError> {
        write_atomic(path, self.to_text().as_bytes())
    }
}

fn hex32(h: &str) -> Option<[u8; 32]> {
    hex::decode(h).ok().and_then(|b| <[u8; 32]>::try_from(b).ok())
}

fn hello_key(sig: &[u8]) -> Secret {
    let mut h = Sha256::new();
    h.update(b"conqueror-hello-v1");
    h.update(sig);
    let mut k = Zeroizing::new([0u8; 32]);
    k.copy_from_slice(&h.finalize());
    k
}

/// Writes a file through a temporary file and a rename, so a crash leaves the old file or the new one.
pub fn write_atomic(path: &Path, data: &[u8]) -> Result<(), IdError> {
    let tmp: PathBuf = path.with_extension("tmp");
    std::fs::write(&tmp, data)?;
    std::fs::rename(&tmp, path)?;
    Ok(())
}

// ---- what people see --------------------------------------------------------------------------------------------

/// The fingerprint of a public key: the first 25 bytes of its SHA-256 in 8 groups of 5 base32 characters.
pub fn fingerprint(public: &[u8; 32]) -> String {
    let d = Sha256::digest(public);
    let b32 = base32(&d[..25]);
    b32.as_bytes().chunks(5).map(|c| std::str::from_utf8(c).unwrap_or("")).collect::<Vec<_>>().join("-")
}

const B32: &[u8; 32] = b"ABCDEFGHJKMNPQRSTVWXYZ0123456789";

/// Crockford-style base32 without I, L, O and U (so no two characters look the same).
pub fn base32(data: &[u8]) -> String {
    let mut out = String::new();
    let (mut acc, mut bits) = (0u32, 0u32);
    for &b in data {
        acc = (acc << 8) | b as u32;
        bits += 8;
        while bits >= 5 {
            bits -= 5;
            out.push(B32[((acc >> bits) & 31) as usize] as char);
        }
    }
    if bits > 0 {
        out.push(B32[((acc << (5 - bits)) & 31) as usize] as char);
    }
    out
}

/// 64 emoji that look different from each other, for avatars and for the pairing check.
pub const EMOJI: [&str; 64] = [
    "🐶", "🐱", "🐭", "🐹", "🐰", "🦊", "🐻", "🐼", "🐨", "🐯", "🦁", "🐮", "🐷", "🐸", "🐵", "🐔",
    "🐧", "🐦", "🦆", "🦉", "🐴", "🦄", "🐝", "🐛", "🦋", "🐌", "🐞", "🐢", "🐍", "🦖", "🐙", "🦀",
    "🐠", "🐬", "🐳", "🦈", "🐊", "🦓", "🦒", "🐘", "🌵", "🌲", "🌻", "🍄", "🌙", "⭐", "🔥", "🌈",
    "🍎", "🍋", "🍉", "🍇", "🍓", "🥕", "🌽", "🍕", "🎈", "🎸", "🚀", "⚓", "🔑", "🔔", "🎲", "💎",
];

/// The avatar of a key: one emoji and a color (0xRRGGBB), from the key's hash. Two people with the same user name
/// get, with high probability, different avatars.
pub fn avatar(public: &[u8; 32]) -> (&'static str, u32) {
    let d = Sha256::digest([b"conqueror-avatar".as_slice(), public].concat());
    let hue = u16::from_le_bytes([d[1], d[2]]) as f32 / 65536.0 * 360.0;
    (EMOJI[(d[0] & 63) as usize], hsl(hue, 0.55, 0.50))
}

fn hsl(h: f32, s: f32, l: f32) -> u32 {
    let c = (1.0 - (2.0 * l - 1.0).abs()) * s;
    let x = c * (1.0 - ((h / 60.0) % 2.0 - 1.0).abs());
    let m = l - c / 2.0;
    let (r, g, b) = match (h / 60.0) as u32 {
        0 => (c, x, 0.0),
        1 => (x, c, 0.0),
        2 => (0.0, c, x),
        3 => (0.0, x, c),
        4 => (x, 0.0, c),
        _ => (c, 0.0, x),
    };
    let f = |v: f32| ((v + m) * 255.0).round().clamp(0.0, 255.0) as u32;
    (f(r) << 16) | (f(g) << 8) | f(b)
}

// ---- the recovery file -------------------------------------------------------------------------------------------

/// A new recovery code: 25 base32 characters (125 bits) in 5 groups.
pub fn recovery_code() -> String {
    let b: [u8; 16] = random();
    let s = base32(&b);
    s.as_bytes()[..25].chunks(5).map(|c| std::str::from_utf8(c).unwrap_or("")).collect::<Vec<_>>().join("-")
}

/// The code without spaces and dashes, in capitals, with the characters that people mix up corrected.
pub fn normalize_code(code: &str) -> String {
    code.chars()
        .filter(|c| !c.is_whitespace() && *c != '-')
        .map(|c| match c.to_ascii_uppercase() {
            'O' => '0',
            'I' | 'L' => '1',
            'U' => 'V',
            c => c,
        })
        .collect()
}

/// The text of a recovery file: the user name, the public key and the private key sealed with the code.
pub fn recovery_text(id: &Identity, private: &[u8; 32], code: &str) -> Result<String, IdError> {
    let salt: [u8; 16] = random();
    let key = derive(normalize_code(code).as_bytes(), &salt, KDF_RECOVERY)?;
    let sealed = seal(&key, AAD_RECOVERY, &id.public, private);
    let k = KDF_RECOVERY;
    Ok(format!(
        "conqueror-recovery 1\nuser {}\npublic {}\nsalt {}\nkdf {} {} {}\nkey {}\n",
        hex::encode(id.user.as_bytes()),
        hex::encode(id.public),
        hex::encode(salt),
        k.m,
        k.t,
        k.p,
        hex::encode(sealed)
    ))
}

/// Opens a recovery file with its code: the user name and the private key.
pub fn recovery_open(text: &str, code: &str) -> Result<(String, Secret), IdError> {
    let mut lines = text.lines();
    if lines.next().map(str::trim) != Some("conqueror-recovery 1") {
        return Err(IdError::Corrupt);
    }
    let (mut user, mut public, mut salt, mut kdf, mut sealed) = (None, None, None, None, None);
    for line in lines {
        let v: Vec<&str> = line.trim().split(' ').collect();
        match v.as_slice() {
            ["user", h] => user = hex::decode(h).ok().and_then(|b| String::from_utf8(b).ok()),
            ["public", h] => public = hex32(h),
            ["salt", h] => salt = hex::decode(h).ok(),
            ["kdf", m, t, p] => kdf = Some(Kdf { m: m.parse().map_err(|_| IdError::Corrupt)?, t: t.parse().map_err(|_| IdError::Corrupt)?, p: p.parse().map_err(|_| IdError::Corrupt)? }),
            ["key", h] => sealed = hex::decode(h).ok(),
            [""] => {}
            _ => return Err(IdError::Corrupt),
        }
    }
    let kdf = kdf.ok_or(IdError::Corrupt)?;
    if kdf.m > 4 * 1024 * 1024 || kdf.t > 64 || kdf.p == 0 || kdf.p > 16 {
        return Err(IdError::Corrupt);
    }
    let public = public.ok_or(IdError::Corrupt)?;
    let key = derive(normalize_code(code).as_bytes(), &salt.ok_or(IdError::Corrupt)?, kdf)?;
    let private = unseal(&key, AAD_RECOVERY, &public, &sealed.ok_or(IdError::Corrupt)?)?;
    Ok((check_user(&user.ok_or(IdError::Corrupt)?).map_err(|_| IdError::Corrupt)?, private))
}

#[cfg(test)]
mod tests {
    use super::*;

    const FAST: Kdf = Kdf { m: 64, t: 1, p: 1 };

    #[test]
    fn create_unlock_and_file() {
        let (id, key) = Identity::create("  Ana  ", "correct horse battery", VIS_CONTACTS, true, FAST).unwrap();
        assert_eq!(id.user, "Ana");
        assert_eq!(x25519_base(&key), id.public);
        assert_eq!(*id.unlock("correct horse battery").unwrap(), *key);
        assert_eq!(id.unlock("correct horse batterx"), Err(IdError::Wrong));
        let back = Identity::from_text(&id.to_text()).unwrap();
        assert_eq!(back, id);
        assert_eq!(*back.unlock("correct horse battery").unwrap(), *key);
        // A changed public key does not open (it is in the associated data).
        let mut bad = id.clone();
        bad.public[0] ^= 1;
        assert!(bad.unlock("correct horse battery").is_err());
    }

    #[test]
    fn input_checks() {
        assert!(matches!(Identity::create("Ana", "short", 0, true, FAST), Err(IdError::Invalid(_))));
        assert!(matches!(Identity::create("   ", "long enough pw", 0, true, FAST), Err(IdError::Invalid(_))));
        assert!(matches!(Identity::create("a\u{7}b", "long enough pw", 0, true, FAST), Err(IdError::Invalid(_))));
        assert!(matches!(Identity::create(&"x".repeat(33), "long enough pw", 0, true, FAST), Err(IdError::Invalid(_))));
        // 12 characters, not 12 bytes.
        assert!(Identity::create("Ana", "ääääääääääää", 0, true, FAST).is_ok());
        assert!(Identity::create("Ana", "äääääääääää", 0, true, FAST).is_err());
    }

    #[test]
    fn hello_copy() {
        let (mut id, key) = Identity::create("Ana", "correct horse battery", 0, true, FAST).unwrap();
        id.set_hello(&key, vec![1, 2, 3], b"signature");
        assert_eq!(*id.unlock_hello(b"signature").unwrap(), *key);
        assert_eq!(id.unlock_hello(b"signaturf"), Err(IdError::Wrong));
        assert_eq!(Identity::from_text(&id.to_text()).unwrap(), id);
    }

    #[test]
    fn bad_files() {
        assert!(Identity::from_text("").is_err());
        assert!(Identity::from_text("conqueror-identity 2\n").is_err());
        let (id, _) = Identity::create("Ana", "correct horse battery", 0, true, FAST).unwrap();
        let t = id.to_text();
        assert!(Identity::from_text(&t.replace("kdf 64 1 1", "kdf 99999999 1 1")).is_err());
        assert!(Identity::from_text(&t.replace("visibility 0", "visibility 7")).is_err());
        assert!(Identity::from_text(&format!("{t}extra 1\n")).is_err());
        for n in 0..t.len() {
            let _ = Identity::from_text(&t[..n]);
        }
    }

    #[test]
    fn recovery() {
        let (id, key) = Identity::create("Ana", "correct horse battery", 0, true, FAST).unwrap();
        let code = recovery_code();
        assert_eq!(code.len(), 29);
        let text = recovery_text(&id, &key, &code).unwrap();
        let (user, back) = recovery_open(&text, &code.to_lowercase().replace('-', " ")).unwrap();
        assert_eq!(user, "Ana");
        assert_eq!(*back, *key);
        let mut wrong = code.clone().into_bytes();
        wrong[0] = if wrong[0] == b'A' { b'B' } else { b'A' };
        assert_eq!(recovery_open(&text, std::str::from_utf8(&wrong).unwrap()).err(), Some(IdError::Wrong));
    }

    #[test]
    fn looks() {
        let (id, _) = Identity::create("Ana", "correct horse battery", 0, true, FAST).unwrap();
        let f = id.fingerprint();
        assert_eq!(f.len(), 8 * 5 + 7);
        assert!(f.chars().all(|c| c == '-' || B32.contains(&(c as u8))));
        assert_eq!(base32(&[0xff]), "96");
        assert_eq!(normalize_code("ab-o i"), "AB01");
        let (e, c) = avatar(&id.public);
        assert!(EMOJI.contains(&e));
        assert!(c <= 0xffffff);
    }
}
