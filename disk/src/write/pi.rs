//! The settings of the first start of Raspberry Pi OS. The image tells which of the three ways it knows: cloud-init, `custom.toml`, or the
//! old files `userconf.txt`, `ssh` and `wpa_supplicant.conf`.
//!
//! The password of the user goes to the stick only as a hash (SHA-512-crypt). The key of the Wi-Fi goes there as it is, because the system
//! needs it. No event, plan or error has one of them.
use serde_json::{json, Map, Value};
use sha2::{Digest, Sha512};
use zeroize::Zeroizing;

use super::request::text;
use crate::job::Fail;
use crate::media::fat::Volume;

pub struct Settings {
    pub host: String,
    pub user: String,
    pub password: Zeroizing<String>,
    pub ssid: String,
    pub psk: Zeroizing<String>,
    pub country: String,
    pub ssh: bool,
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Way {
    CloudInit,
    Custom,
    Files,
}
impl Way {
    pub fn name(self) -> &'static str {
        match self {
            Way::CloudInit => "cloud-init",
            Way::Custom => "custom.toml",
            Way::Files => "files",
        }
    }
}

/// The groups that Raspberry Pi OS gives to its first user.
const GROUPS: &str = "users,adm,dialout,audio,netdev,video,plugdev,cdrom,games,input,gpio,spi,i2c,render,sudo";

/// Null and an empty text mean: not set.
fn word(o: &Map<String, Value>, key: &str) -> Result<String, Fail> {
    match o.get(key) {
        None | Some(Value::Null) => Ok(String::new()),
        // the value of a secret must not come into the error
        Some(v) => text(v, key),
    }
}

impl Settings {
    pub fn parse(o: &Map<String, Value>) -> Result<Settings, Fail> {
        let s = Settings {
            host: word(o, "host")?,
            user: word(o, "user")?,
            password: Zeroizing::new(word(o, "password")?),
            ssid: word(o, "ssid")?,
            psk: Zeroizing::new(word(o, "psk")?),
            country: word(o, "country")?.to_ascii_uppercase(),
            ssh: super::request::flag(o, "ssh", false)?,
        };
        let letter = |c: char| c.is_ascii_lowercase() || c.is_ascii_digit() || c == '-' || c == '_';
        let host_ok = |h: &str| h.len() <= 63 && !h.starts_with('-') && !h.ends_with('-') && h.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'-');
        let psk_ok = |p: &str| (8..=63).contains(&p.len()) && p.bytes().all(|c| (0x20..0x7F).contains(&c)) || p.len() == 64 && p.bytes().all(|c| c.is_ascii_hexdigit());
        let wrong = if !host_ok(&s.host) {
            "The name of the Raspberry Pi can have letters, digits and hyphens."
        } else if s.user.is_empty() != s.password.is_empty() {
            "A user needs a name and a password."
        } else if !s.user.is_empty() && (s.user.len() > 32 || !s.user.starts_with(|c: char| c.is_ascii_lowercase()) || !s.user.chars().all(letter) || s.user == "root") {
            "The user name can have small letters, digits, hyphens and underscores, and it starts with a letter."
        } else if s.password.len() > 256 || s.password.chars().any(char::is_control) {
            "The password has a character that is not possible, or it is too long."
        } else if s.ssid.len() > 32 || s.ssid.chars().any(char::is_control) {
            "The name of the Wi-Fi network is too long or has a character that is not possible."
        } else if s.ssid.is_empty() && !s.psk.is_empty() {
            "The Wi-Fi password has no network."
        } else if !s.psk.is_empty() && !psk_ok(&s.psk) {
            "A Wi-Fi password has from 8 to 63 characters of the English keyboard."
        } else if !s.country.is_empty() && (s.country.len() != 2 || !s.country.bytes().all(|c| c.is_ascii_uppercase())) {
            "The country is a code of two letters, for example DE."
        } else if !s.ssid.is_empty() && s.country.is_empty() {
            "Wi-Fi needs the country."
        } else {
            return Ok(s);
        };
        Err(Fail::protocol(wrong))
    }

    pub fn is_empty(&self) -> bool {
        self.host.is_empty() && self.user.is_empty() && self.ssid.is_empty() && !self.ssh
    }
}

/// The way that the image knows, from the files of its start partition.
pub fn way(v: &Volume) -> Way {
    let line = v.text("cmdline.txt").unwrap_or_default();
    let has = |n: &str| v.at("").iter().any(|i| !i.folder && i.name.eq_ignore_ascii_case(n));
    if line.contains("ds=nocloud") || has("user-data") && has("network-config") || has("user-data") && has("meta-data") {
        Way::CloudInit
    } else if line.contains("raspberrypi-sys-mods/firstboot") {
        Way::Custom
    } else {
        Way::Files
    }
}

/// What this way can't do.
pub fn limits(way: Way, s: &Settings) -> Vec<String> {
    let mut out = Vec::new();
    if way == Way::Files && !s.host.is_empty() {
        out.push("This image is too old for a name of the Raspberry Pi. It keeps the name of the image.".into());
    }
    out
}

/// A text in quotes, for YAML and TOML: both know the form of JSON.
fn quoted(t: &str) -> Zeroizing<String> {
    let mut s = json!(t).to_string();
    // TOML does not permit this character as it is
    if s.contains('\u{7f}') {
        s = s.replace('\u{7f}', "\\u007f");
    }
    Zeroizing::new(s)
}

/// The files for the start partition. `salt`: 16 characters of the alphabet of crypt.
pub fn files(way: Way, s: &Settings, salt: &str) -> Vec<(String, Vec<u8>)> {
    let hash = if s.password.is_empty() { String::new() } else { crypt(s.password.as_bytes(), salt) };
    let mut out: Vec<(String, Vec<u8>)> = Vec::new();
    let mut add = |name: &str, text: String| out.push((name.into(), text.into_bytes()));
    match way {
        Way::CloudInit => {
            // in YAML, a name such as `on` or `123` without quotes is no text
            let mut t = String::from("#cloud-config\n");
            if !s.host.is_empty() {
                t += &format!("hostname: {}\nmanage_etc_hosts: true\n", *quoted(&s.host));
            }
            if !s.user.is_empty() {
                t += &format!("users:\n- name: {}\n  groups: {GROUPS}\n  shell: /bin/bash\n  lock_passwd: false\n  passwd: {}\n", *quoted(&s.user), *quoted(&hash));
            }
            if s.ssh {
                t += "enable_ssh: true\nssh_pwauth: true\n";
            }
            add("user-data", t);
            if !s.ssid.is_empty() {
                let key = if s.psk.is_empty() { "          {}\n".into() } else { format!("          password: {}\n", *quoted(&s.psk)) };
                let point = if s.psk.is_empty() { format!("        {}: {{}}\n", *quoted(&s.ssid)) } else { format!("        {}:\n{key}", *quoted(&s.ssid)) };
                add("network-config", format!("network:\n  version: 2\n  wifis:\n    wlan0:\n      dhcp4: true\n      regulatory-domain: {}\n      access-points:\n{point}      optional: true\n", *quoted(&s.country)));
            }
        }
        Way::Custom => {
            let mut t = String::from("config_version = 1\n");
            if !s.host.is_empty() {
                t += &format!("\n[system]\nhostname = {}\n", *quoted(&s.host));
            }
            if !s.user.is_empty() {
                t += &format!("\n[user]\nname = {}\npassword = {}\npassword_encrypted = true\n", *quoted(&s.user), *quoted(&hash));
            }
            if s.ssh {
                t += "\n[ssh]\nenabled = true\npassword_authentication = true\n";
            }
            if !s.ssid.is_empty() {
                t += &format!("\n[wlan]\nssid = {}\n", *quoted(&s.ssid));
                if !s.psk.is_empty() {
                    t += &format!("password = {}\npassword_encrypted = {}\n", *quoted(&s.psk), s.psk.len() == 64);
                }
                t += &format!("hidden = false\ncountry = {}\n", *quoted(&s.country));
            }
            add("custom.toml", t);
        }
        Way::Files => {
            if !s.user.is_empty() {
                add("userconf.txt", format!("{}:{hash}\n", s.user));
            }
            if s.ssh {
                add("ssh", String::new());
            }
            if !s.ssid.is_empty() {
                // the form with hex digits has no problem with quotes
                let name: String = s.ssid.bytes().map(|b| format!("{b:02x}")).collect();
                let key = match s.psk.len() {
                    0 => "key_mgmt=NONE".into(),
                    64 => format!("psk={}", &*s.psk),
                    // the value ends at the last quote of the line, so it can have quotes in it
                    _ => format!("psk=\"{}\"", &*s.psk),
                };
                add("wpa_supplicant.conf", format!("country={}\nctrl_interface=DIR=/var/run/wpa_supplicant GROUP=netdev\nupdate_config=1\n\nnetwork={{\n\tssid={name}\n\t{key}\n}}\n", s.country));
            }
        }
    }
    out
}

const ALPHABET: &[u8; 64] = b"./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

pub fn salt(random: &[u8; 16]) -> String {
    random.iter().map(|b| char::from(ALPHABET[usize::from(b & 63)])).collect()
}

/// SHA-512-crypt with 5000 rounds, as `openssl passwd -6` makes it.
pub fn crypt(key: &[u8], salt: &str) -> String {
    let s = salt.as_bytes();
    let hash = |parts: &[&[u8]]| -> [u8; 64] {
        let mut h = Sha512::new();
        parts.iter().for_each(|p| h.update(p));
        h.finalize().into()
    };
    let spread = |d: &[u8; 64], len: usize| -> Zeroizing<Vec<u8>> { Zeroizing::new(d.iter().copied().cycle().take(len).collect()) };
    let b = hash(&[key, s, key]);
    let mut h = Sha512::new();
    h.update(key);
    h.update(s);
    h.update(&*spread(&b, key.len()));
    let mut n = key.len();
    while n > 0 {
        h.update(if n & 1 != 0 { &b[..] } else { key });
        n >>= 1;
    }
    let mut a: [u8; 64] = h.finalize().into();
    let mut h = Sha512::new();
    (0..key.len()).for_each(|_| h.update(key));
    let p = spread(&h.finalize().into(), key.len());
    let mut h = Sha512::new();
    (0..16 + usize::from(a[0])).for_each(|_| h.update(s));
    let q = spread(&h.finalize().into(), s.len());
    for i in 0..5000 {
        let (first, last): (&[u8], &[u8]) = if i % 2 == 1 { (&p, &a) } else { (&a, &p) };
        let one: &[u8] = if i % 3 != 0 { &q } else { &[] };
        let two: &[u8] = if i % 7 != 0 { &p } else { &[] };
        a = hash(&[first, one, two, last]);
    }
    let mut out = format!("$6${salt}$");
    let mut code = |v: u32, n: usize| (0..n).for_each(|i| out.push(char::from(ALPHABET[(v >> (6 * i) & 63) as usize])));
    let mut t = [0usize, 21, 42];
    for _ in 0..21 {
        code(u32::from(a[t[0]]) << 16 | u32::from(a[t[1]]) << 8 | u32::from(a[t[2]]), 4);
        t = [t[1] + 1, t[2] + 1, t[0] + 1];
    }
    code(u32::from(a[63]), 2);
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_hashes_are_those_of_openssl() {
        for (key, salt, want) in include!("pi_hashes.in") {
            assert_eq!(crypt(key.as_bytes(), salt), want, "{key}");
        }
    }

    fn settings(v: Value) -> Result<Settings, Fail> {
        Settings::parse(v.as_object().unwrap())
    }

    #[test]
    fn wrong_settings_are_refused_without_the_secret() {
        for v in [
            json!({"host": "a b"}),
            json!({"host": "-a"}),
            json!({"user": "pi"}),
            json!({"password": "topsecret"}),
            json!({"user": "Pi", "password": "topsecret"}),
            json!({"user": "a:b", "password": "topsecret"}),
            json!({"user": "root", "password": "topsecret"}),
            json!({"user": "pi", "password": "topsecret\nx"}),
            json!({"user": "pi", "password": ["topsecret"]}),
            json!({"psk": "topsecret"}),
            json!({"ssid": "x", "psk": "topsecr", "country": "DE"}),
            json!({"ssid": "x", "psk": "topsecret"}),
            json!({"ssid": "x", "psk": "topsecret", "country": "DEU"}),
        ] {
            let e = settings(v.clone()).err().unwrap_or_else(|| panic!("{v}"));
            assert!(!e.text.contains("topsecr"), "{e:?}");
        }
        assert!(settings(json!({"host": "", "user": null})).is_ok_and(|s| s.is_empty()));
    }

    #[test]
    fn the_texts_of_the_three_ways() {
        let s = settings(json!({"host": "raspi", "user": "pi", "password": "topsecret", "ssid": "My \"net\"", "psk": "pass\\word: #1\"", "country": "de", "ssh": true})).ok().unwrap();
        let all = |w: Way| files(w, &s, "abcdefghijklmnop").into_iter().map(|(n, t)| (n, String::from_utf8(t).unwrap())).collect::<Vec<_>>();
        let c = all(Way::CloudInit);
        assert!(c[0].1.starts_with("#cloud-config\nhostname: \"raspi\"\n") && c[0].1.contains("  passwd: \"$6$abcdefghijklmnop$") && c[0].1.contains("ssh_pwauth: true"));
        assert!(c[1].1.contains("        \"My \\\"net\\\"\":\n          password: \"pass\\\\word: #1\\\"\"\n") && c[1].1.contains("regulatory-domain: \"DE\""), "{}", c[1].1);
        let t = all(Way::Custom);
        assert!(t[0].1.contains("password_encrypted = true") && t[0].1.contains("ssid = \"My \\\"net\\\"\"") && t[0].1.contains("country = \"DE\""));
        let f = all(Way::Files);
        assert!(f[0].0 == "userconf.txt" && f[0].1.starts_with("pi:$6$") && f[1] == ("ssh".into(), String::new()) && f[2].1.contains("ssid=4d7920226e657422\n\tpsk=\"pass\\word: #1\"\""));
        for (_, t) in c.iter().chain(&t).chain(&f) {
            assert!(!t.contains("topsecret"));
        }
        assert_eq!(limits(Way::Files, &s).len(), 1);
        let odd = settings(json!({"host": "123", "user": "no", "password": "topsecret"})).ok().unwrap();
        let odd = String::from_utf8(files(Way::CloudInit, &odd, "a")[0].1.clone()).unwrap();
        assert!(odd.contains("hostname: \"123\"\n") && odd.contains("- name: \"no\"\n"), "{odd}");
        let open = settings(json!({"ssid": "x", "country": "DE"})).ok().unwrap();
        assert!(String::from_utf8(files(Way::CloudInit, &open, "a")[1].1.clone()).unwrap().contains("        \"x\": {}\n"));
    }
}
