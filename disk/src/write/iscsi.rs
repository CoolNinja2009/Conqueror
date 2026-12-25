//! Disks of a server in the network (iSCSI) on Linux: the request `iscsi` of the session (docs/notes/disks-read-protocol.md). On Windows,
//! src/plat/win/disks_iscsi.c does this work. The two have the same requests and the same answers.
//!
//! `iscsiadm` of open-iscsi does the work. It starts with its full path and a list of values, and each value has a strict form. A CHAP password
//! never goes to it, because each user of the PC can read a command line: it goes into the record of the target, which only root can read.
use std::fs;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};

use serde_json::{json, Value};
use zeroize::{Zeroize, Zeroizing};

use crate::job::Fail;

const PORT: u16 = 3260;
/// The longest record that this file changes. A usual one has 3 KiB.
const RECORD: u64 = 256 << 10;

/// A server: a name or an address, and its port.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Portal {
    pub address: String,
    pub port: u16,
}
impl Portal {
    /// As iscsiadm takes it: "nas.local:3260", "[fe80::1]:3260".
    fn text(&self) -> String {
        if self.address.contains(':') { format!("[{}]:{}", self.address, self.port) } else { format!("{}:{}", self.address, self.port) }
    }
}

pub struct Chap {
    user: String,
    secret: Zeroizing<String>,
}

pub enum Ask {
    List,
    Find(Portal),
    Forget(Portal),
    Connect { portal: Portal, target: String, start: bool, chap: Option<Chap> },
    Disconnect(String),
}
impl Ask {
    pub fn reads(&self) -> bool {
        matches!(self, Ask::List)
    }
}

fn address_ok(s: &str) -> bool {
    if s.is_empty() || s.len() > 253 || s.starts_with(['-', '.']) || s.ends_with('-') {
        return false;
    }
    if s.contains(':') {
        return s.parse::<std::net::Ipv6Addr>().is_ok();
    }
    s.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'-' || c == b'.')
}
fn target_ok(s: &str) -> bool {
    (5..=223).contains(&s.len()) && ["iqn.", "eui.", "naa."].iter().any(|p| s.starts_with(p)) && s.bytes().all(|c| c.is_ascii_alphanumeric() || b"-.:".contains(&c)) && !s.contains("..")
}

pub fn parse(args: Option<&Value>) -> Result<Ask, Fail> {
    let a = args.and_then(Value::as_object).ok_or_else(|| Fail::protocol("The request isn't valid."))?;
    let text = |k: &str| a.get(k).and_then(Value::as_str);
    let word = text("do").unwrap_or_default();
    let known: &[&str] = match word {
        "list" => &["do"],
        "find" | "forget" => &["do", "address", "port"],
        "connect" => &["do", "address", "port", "target", "user", "secret", "start"],
        "disconnect" => &["do", "target"],
        _ => return Err(Fail::protocol("The request isn't known.")),
    };
    if a.keys().any(|k| !known.contains(&k.as_str())) {
        return Err(Fail::protocol("The request has an unknown member."));
    }
    let portal = || -> Result<Portal, Fail> {
        let address = text("address").filter(|s| address_ok(s)).ok_or_else(|| Fail::protocol("The address isn't valid."))?;
        let port = a.get("port").map_or(Some(u64::from(PORT)), Value::as_u64).and_then(|p| u16::try_from(p).ok()).filter(|p| *p > 0).ok_or_else(|| Fail::protocol("The port isn't valid."))?;
        Ok(Portal { address: address.to_string(), port })
    };
    let target = || text("target").filter(|s| target_ok(s)).map(str::to_string).ok_or_else(|| Fail::protocol("The name of the target isn't valid."));
    Ok(match word {
        "list" => Ask::List,
        "find" => Ask::Find(portal()?),
        "forget" => Ask::Forget(portal()?),
        "disconnect" => Ask::Disconnect(target()?),
        _ => {
            let start = match a.get("start") {
                None => false,
                Some(v) => v.as_bool().ok_or_else(|| Fail::protocol("The value isn't valid."))?,
            };
            let chap = if a.contains_key("user") || a.contains_key("secret") {
                let (user, secret) = text("user").zip(text("secret")).filter(|(u, _)| !u.is_empty() && u.len() < 224).ok_or_else(|| Fail::protocol("The sign-in isn't complete."))?;
                // a space at an end would go away in the record
                if user.trim() != user || !user.bytes().all(|c| (0x20..0x7F).contains(&c)) {
                    return Err(Fail::protocol("The name isn't valid."));
                }
                if !(12..=16).contains(&secret.len()) || secret.trim() != secret || !secret.bytes().all(|c| (0x20..0x7F).contains(&c)) {
                    return Err(Fail::new("weak", "A CHAP password has 12 to 16 characters, and no space at its ends."));
                }
                Some(Chap { user: user.to_string(), secret: Zeroizing::new(secret.to_string()) })
            } else {
                None
            };
            Ask::Connect { portal: portal()?, target: target()?, start, chap }
        }
    })
}

/// What this file needs from the system, so a test can be the system.
pub trait Net {
    /// Runs `iscsiadm` with these values: its exit code and its output.
    fn admin(&self, args: &[&str]) -> Result<(i32, String), Fail>;
    /// The folders that can have the records of the targets.
    fn records(&self) -> Vec<PathBuf>;
    /// The disks of a session: its number, the path of each disk ("/dev/sdb") and its size. An error when the system doesn't tell them.
    fn disks(&self, session: u32) -> Result<Vec<(String, u64)>, Fail>;
    /// The running system uses this disk.
    fn system(&self, disk: &str) -> Result<bool, Fail>;
    /// Unmounts the file systems of the disk, or an error with the code `locked`.
    fn release(&self, disk: &str) -> Result<(), Fail>;
}

/// A line of `iscsiadm -m node`: "192.168.1.20:3260,1 iqn...", and of `-m session`: "tcp: [3] 192.168.1.20:3260,1 iqn... (non-flash)".
#[derive(Debug, Clone, PartialEq, Eq)]
struct Row {
    session: Option<u32>,
    portal: Portal,
    group: i32,
    target: String,
}
fn row(line: &str) -> Option<Row> {
    let mut words = line.split_ascii_whitespace().peekable();
    let mut session = None;
    if words.peek()?.ends_with(':') {
        words.next();
        session = Some(words.next()?.strip_prefix('[')?.strip_suffix(']')?.parse().ok()?);
    }
    let (at, group) = words.next()?.rsplit_once(',')?;
    let (address, port) = at.rsplit_once(':')?;
    let address = address.trim_start_matches('[').trim_end_matches(']').to_string();
    let target = words.next()?.to_string();
    // these values go back to iscsiadm and into a path
    (address_ok(&address) && target_ok(&target)).then_some(())?;
    Some(Row { session, portal: Portal { address, port: port.parse().ok()? }, group: group.parse().ok()?, target })
}
fn rows(net: &dyn Net, mode: &str) -> Result<Vec<Row>, Fail> {
    let (code, text) = net.admin(&["-m", mode])?;
    match code {
        0 => Ok(text.lines().filter_map(row).collect()),
        21 => Ok(Vec::new()), // no records, or no session
        _ => Err(failed("The list of the network disks", code)),
    }
}

/// The exit codes of iscsiadm.
fn failed(what: &str, code: i32) -> Fail {
    let (word, text) = match code {
        24 => ("password", "The server refused the sign-in"),
        4 | 8 | 11 | 23 => ("network", "The server didn't answer"),
        15 => ("changed", "The disk is connected already"),
        21 => ("changed", "The server doesn't have this disk anymore"),
        13 => ("denied", "The system refused the access"),
        18 | 20 => ("service", "The iSCSI service doesn't run"),
        _ => return Fail::new("engine", format!("{what} failed (iscsiadm {code}).")),
    };
    Fail::new(word, format!("{text} (iscsiadm {code})."))
}
fn run(net: &dyn Net, what: &str, args: &[&str]) -> Result<(), Fail> {
    match net.admin(args)?.0 {
        0 => Ok(()),
        code => Err(failed(what, code)),
    }
}

/// The files with the record of a target: one file, or a folder with the file `default`.
fn record(net: &dyn Net, r: &Row) -> Result<PathBuf, Fail> {
    let name = format!("{},{}", r.portal.address, r.portal.port);
    for folder in net.records() {
        let place = folder.join(&r.target).join(&name);
        for f in [folder.join(&r.target).join(format!("{name},{}", r.group)).join("default"), place.clone()] {
            if fs::symlink_metadata(&f).is_ok_and(|m| m.is_file()) {
                return Ok(f);
            }
        }
    }
    Err(Fail::new("engine", "The record of this disk isn't there."))
}

/// The record with these values. A line that is there changes; a new one goes to the end, before "# END RECORD".
fn with_values(text: &str, values: &[(&str, Option<&str>)]) -> Zeroizing<String> {
    // room for all: a String that grows leaves a copy of the password in the memory
    let mut out = String::with_capacity(text.len() + values.iter().map(|(k, v)| k.len() + v.map_or(0, str::len) + 8).sum::<usize>());
    let key = |l: &str| l.split('=').next().unwrap_or_default().trim().to_string();
    let add = |out: &mut String| {
        for (k, v) in values.iter().filter_map(|(k, v)| v.map(|v| (k, v))) {
            out.push_str(k);
            out.push_str(" = ");
            out.push_str(v);
            out.push('\n');
        }
    };
    let mut done = false;
    for l in text.lines() {
        if l.trim() == "# END RECORD" && !done {
            add(&mut out);
            done = true;
        }
        if !values.iter().any(|(k, _)| key(l) == *k) {
            out.push_str(l);
            out.push('\n');
        }
    }
    if !done {
        add(&mut out);
    }
    Zeroizing::new(out)
}

/// Writes the sign-in into the record: a new file that only root can read takes the place of the old one.
fn sign_in(path: &Path, chap: Option<&Chap>) -> Result<(), Fail> {
    let mut old = Zeroizing::new(String::with_capacity(RECORD as usize + 1));
    fs::File::open(path)?.take(RECORD + 1).read_to_string(&mut old)?;
    if old.len() as u64 > RECORD {
        return Err(Fail::new("engine", "The record of this disk isn't valid."));
    }
    let new = with_values(&old, &[
        ("node.session.auth.authmethod", Some(if chap.is_some() { "CHAP" } else { "None" })),
        ("node.session.auth.username", chap.map(|c| c.user.as_str())),
        ("node.session.auth.password", chap.map(|c| c.secret.as_str())),
    ]);
    let next = path.with_file_name(".conqueror-record");
    let _ = fs::remove_file(&next);
    let mut o = fs::OpenOptions::new();
    o.write(true).create_new(true);
    #[cfg(unix)]
    std::os::unix::fs::OpenOptionsExt::mode(&mut o, 0o600);
    let write = || -> std::io::Result<()> {
        let mut f = o.open(&next)?;
        f.write_all(new.as_bytes())?;
        f.sync_all()?;
        drop(f);
        fs::rename(&next, path)
    };
    write().map_err(|e| {
        let _ = fs::remove_file(&next);
        Fail::new("engine", format!("The sign-in can't be saved: {e}"))
    })
}

fn disks_of(net: &dyn Net, sessions: &[&Row]) -> Result<Vec<(String, u64)>, Fail> {
    let mut all = Vec::new();
    for s in sessions.iter().filter_map(|s| s.session) {
        all.extend(net.disks(s)?);
    }
    Ok(all)
}

fn list(net: &dyn Net) -> Result<Value, Fail> {
    let nodes = rows(net, "node")?;
    let sessions = rows(net, "session")?;
    let mut portals: Vec<Value> = Vec::new();
    let mut targets: Vec<Value> = Vec::new();
    // a session can live without its record
    for r in nodes.iter().chain(&sessions) {
        let p = json!({"address": r.portal.address, "port": r.portal.port});
        if !portals.contains(&p) {
            portals.push(p);
        }
        if targets.iter().any(|t| t["name"] == *r.target) {
            continue;
        }
        let mine: Vec<_> = sessions.iter().filter(|s| s.target == r.target).collect();
        let known = disks_of(net, &mine);
        let system = known.as_ref().map_or(true, |all| all.iter().any(|d| net.system(&d.0).unwrap_or(true)));
        let disks = known.unwrap_or_default();
        let start = record(net, r).ok().and_then(|f| fs::read_to_string(f).ok()).is_some_and(|mut t| {
            let on = t.lines().any(|l| l.split_once('=').is_some_and(|(k, v)| k.trim() == "node.startup" && v.trim() == "automatic"));
            t.zeroize();
            on
        });
        targets.push(json!({
            "name": r.target, "address": r.portal.address, "port": r.portal.port, "connected": !mine.is_empty(), "start": start, "system": system,
            "disks": disks.iter().map(|d| json!({"path": d.0, "size": d.1})).collect::<Vec<_>>(),
        }));
    }
    Ok(json!({"service": true, "portals": portals, "targets": targets}))
}

fn node<'a>(target: &'a str, portal: &'a str, more: &[&'a str]) -> Vec<&'a str> {
    [&["-m", "node", "-T", target, "-p", portal], more].concat()
}

fn connect(net: &dyn Net, portal: &Portal, target: &str, start: bool, chap: Option<&Chap>) -> Result<(), Fail> {
    if rows(net, "session")?.iter().any(|s| s.target == target) {
        return Err(Fail::new("changed", "The disk is connected already."));
    }
    let all = rows(net, "node")?;
    let r = all.iter().find(|r| r.target == target && r.portal == *portal).ok_or_else(|| Fail::new("changed", "The server doesn't show this disk anymore."))?;
    let at = r.portal.text();
    let path = record(net, r)?;
    let begin = |on: bool| run(net, "The change of the start", &node(target, &at, &["-o", "update", "-n", "node.startup", "-v", if on { "automatic" } else { "manual" }]));
    // a login that fails must not come again at each start
    begin(false)?;
    sign_in(&path, chap)?;
    if let Err(e) = run(net, "The connection", &node(target, &at, &["--login"])) {
        let _ = sign_in(&path, None);
        return Err(e);
    }
    if start {
        begin(true).inspect_err(|_| {
            // it doesn't come at each start, so nothing needs the password
            let _ = sign_in(&path, None);
        })
    } else if chap.is_some() {
        // the session has it. Nobody needs it on the disk
        sign_in(&path, None)
    } else {
        Ok(())
    }
}

fn disconnect(net: &dyn Net, target: &str) -> Result<(), Fail> {
    let mine: Vec<_> = rows(net, "session")?.into_iter().filter(|s| s.target == target).collect();
    if mine.is_empty() {
        return Err(Fail::new("changed", "The disk isn't connected anymore."));
    }
    // iscsiadm ends a session also when a file system is mounted, so an unknown disk stops the work here
    let disks = disks_of(net, &mine.iter().collect::<Vec<_>>())?;
    for d in &disks {
        if net.system(&d.0)? {
            return Err(Fail::new("system", "The running system uses this disk."));
        }
    }
    for d in &disks {
        net.release(&d.0).map_err(|e| if e.code == "locked" { Fail::new("in_use", e.text) } else { e })?;
    }
    for s in &mine {
        let at = s.portal.text();
        // without a record, it can't come again
        let code = net.admin(&node(target, &at, &["-o", "update", "-n", "node.startup", "-v", "manual"]))?.0;
        if code != 0 && code != 21 {
            return Err(failed("The change of the start", code));
        }
        run(net, "The disconnect", &node(target, &at, &["--logout"]))?;
        if let Ok(f) = record(net, s) {
            sign_in(&f, None)?;
        }
    }
    Ok(())
}

fn forget(net: &dyn Net, portal: &Portal) -> Result<(), Fail> {
    let used = rows(net, "session")?;
    let mine: Vec<_> = rows(net, "node")?.into_iter().filter(|r| r.portal == *portal).collect();
    if used.iter().any(|s| s.portal == *portal) {
        return Err(Fail::new("in_use", "A disk of this server is connected."));
    }
    if mine.is_empty() {
        return Err(Fail::new("changed", "The server isn't in the list anymore."));
    }
    for r in &mine {
        run(net, "The remove of the server", &node(&r.target, &r.portal.text(), &["-o", "delete"]))?;
    }
    // the record of the search itself, which some versions have
    let _ = net.admin(&["-m", "discoverydb", "-t", "sendtargets", "-p", &portal.text(), "-o", "delete"]);
    Ok(())
}

/// Asks a server for its targets. "new" adds what is new, and it doesn't change the records that are there. iscsid.conf can say that each new
/// record connects at the start of the system: the user didn't ask for that, so it goes off.
fn find(net: &dyn Net, p: &Portal) -> Result<(), Fail> {
    let before = rows(net, "node")?;
    run(net, "The search", &["-m", "discovery", "-t", "sendtargets", "-p", &p.text(), "-o", "new"])?;
    for r in rows(net, "node")?.iter().filter(|r| !before.contains(r)) {
        run(net, "The change of the start", &node(&r.target, &r.portal.text(), &["-o", "update", "-n", "node.startup", "-v", "manual"]))?;
    }
    Ok(())
}

pub fn work(net: &dyn Net, ask: &Ask) -> Result<Value, Fail> {
    match ask {
        Ask::List => {}
        Ask::Find(p) => find(net, p)?,
        Ask::Forget(p) => forget(net, p)?,
        Ask::Connect { portal, target, start, chap } => connect(net, portal, target, *start, chap.as_ref())?,
        Ask::Disconnect(t) => disconnect(net, t)?,
    }
    list(net)
}

/// The arguments of a request can have a password: its text goes to zero.
pub fn wipe(args: Option<Value>) {
    if let Some(Value::String(mut s)) = args.and_then(|mut a| a.get_mut("secret").map(Value::take)) {
        s.zeroize();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::RefCell;

    // no colon: the name is a folder, and the test runs on Windows too
    const IQN: &str = "iqn.2005-10.org.nas.photos";
    const SECRET: &str = "s3cret-s3cret";

    /// A PC with open-iscsi: the records are files in a folder of the test.
    struct Fake {
        dir: PathBuf,
        log: RefCell<Vec<String>>,
        session: RefCell<bool>,
        found: RefCell<bool>,
        /// An operation that fails with this code: a word of its command line.
        fails: RefCell<Option<(&'static str, i32)>>,
        system: bool,
        locked: bool,
        /// The system doesn't tell which disks a session has.
        blind: bool,
        /// The record at the time of the login.
        login: RefCell<String>,
    }
    impl Fake {
        fn new(name: &str) -> Fake {
            let dir = std::env::temp_dir().join(format!("cq-iscsi-{}-{name}", std::process::id()));
            let _ = fs::remove_dir_all(&dir);
            let f = Fake { dir, log: RefCell::default(), session: false.into(), found: true.into(), fails: None.into(), system: false, locked: false, blind: false, login: RefCell::default() };
            fs::create_dir_all(f.file().parent().unwrap()).unwrap();
            fs::write(f.file(), "# BEGIN RECORD 2.1.9\nnode.name = iqn\nnode.startup = manual\nnode.session.auth.authmethod = None\n# END RECORD\n").unwrap();
            f
        }
        fn file(&self) -> PathBuf {
            self.dir.join(IQN).join("10.0.0.2,3260,1").join("default")
        }
        fn text(&self) -> String {
            fs::read_to_string(self.file()).unwrap()
        }
        fn took(&self) -> Vec<String> {
            self.log.take()
        }
    }
    impl Drop for Fake {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.dir);
        }
    }
    impl Net for Fake {
        fn admin(&self, args: &[&str]) -> Result<(i32, String), Fail> {
            let line = args.join(" ");
            assert!(!line.contains(SECRET), "a password on a command line");
            if let Some((word, code)) = *self.fails.borrow() {
                if line.contains(word) {
                    self.log.borrow_mut().push(line);
                    return Ok((code, String::new()));
                }
            }
            match line.as_str() {
                "-m node" => return Ok(if *self.found.borrow() { (0, format!("10.0.0.2:3260,1 {IQN}\nrubbish\n")) } else { (21, String::new()) }),
                "-m session" => return Ok(if *self.session.borrow() { (0, format!("tcp: [7] 10.0.0.2:3260,1 {IQN} (non-flash)\n")) } else { (21, String::new()) }),
                _ => {}
            }
            if line.contains("--login") {
                self.login.replace(self.text());
                self.session.replace(true);
            }
            if line.contains("--logout") {
                self.session.replace(false);
            }
            if line.contains("-o delete") {
                self.found.replace(false);
            }
            if line.contains("sendtargets") && line.contains("-o new") {
                self.found.replace(true);
            }
            if let Some(v) = line.split_once("node.startup -v ").map(|x| x.1.to_string()) {
                let t = with_values(&self.text(), &[("node.startup", Some(&v))]);
                fs::write(self.file(), t.as_bytes()).unwrap();
            }
            self.log.borrow_mut().push(line);
            Ok((0, String::new()))
        }
        fn records(&self) -> Vec<PathBuf> {
            vec![self.dir.join("none"), self.dir.clone()]
        }
        fn disks(&self, session: u32) -> Result<Vec<(String, u64)>, Fail> {
            assert_eq!(session, 7);
            if self.blind { Err(Fail::new("engine", "no list")) } else { Ok(vec![("/dev/sdq".into(), 4096)]) }
        }
        fn system(&self, _: &str) -> Result<bool, Fail> {
            Ok(self.system)
        }
        fn release(&self, disk: &str) -> Result<(), Fail> {
            self.log.borrow_mut().push(format!("unmount {disk}"));
            if self.locked { Err(Fail::new("locked", "in use")) } else { Ok(()) }
        }
    }
    fn ask(v: Value) -> Result<Ask, Fail> {
        parse(Some(&v))
    }
    fn connect_to(more: Value) -> Ask {
        let mut v = json!({"do": "connect", "address": "10.0.0.2", "port": 3260, "target": IQN});
        v.as_object_mut().unwrap().extend(more.as_object().unwrap().clone());
        ask(v).unwrap()
    }

    #[test]
    fn requests() {
        for (v, code) in [
            (json!({}), "protocol"),
            (json!({"do": "list", "address": "a"}), "protocol"),
            (json!({"do": "find"}), "protocol"),
            (json!({"do": "find", "address": "a b"}), "protocol"),
            (json!({"do": "find", "address": "-o"}), "protocol"),
            (json!({"do": "find", "address": "a;b"}), "protocol"),
            (json!({"do": "find", "address": "fe80::1%4"}), "protocol"),
            (json!({"do": "find", "address": "a", "port": 0}), "protocol"),
            (json!({"do": "find", "address": "a", "port": 65536}), "protocol"),
            (json!({"do": "disconnect", "target": "--all"}), "protocol"),
            (json!({"do": "disconnect", "target": "iqn.a/../../b"}), "protocol"),
            (json!({"do": "disconnect", "target": "iqn.a..b"}), "protocol"),
            (json!({"do": "connect", "address": "a", "target": IQN, "user": "me"}), "protocol"),
            (json!({"do": "connect", "address": "a", "target": IQN, "secret": SECRET}), "protocol"),
            (json!({"do": "connect", "address": "a", "target": IQN, "user": "me", "secret": "short"}), "weak"),
            (json!({"do": "connect", "address": "a", "target": IQN, "user": "me", "secret": "line one\nline"}), "weak"),
            (json!({"do": "connect", "address": "a", "target": IQN, "user": "me\nx = y", "secret": SECRET}), "protocol"),
            (json!({"do": "connect", "address": "a", "target": IQN, "start": 1}), "protocol"),
        ] {
            assert_eq!(ask(v.clone()).err().map(|e| e.code), Some(code), "{v}");
        }
        assert!(matches!(ask(json!({"do": "find", "address": "fe80::1"})).unwrap(), Ask::Find(p) if p.text() == "[fe80::1]:3260"));
        assert!(matches!(ask(json!({"do": "find", "address": "nas.local", "port": 99})).unwrap(), Ask::Find(p) if p.text() == "nas.local:99"));
    }

    #[test]
    fn lines_of_iscsiadm() {
        let r = row("tcp: [12] [fe80::1]:3260,-1 iqn.2001-04.com.x:a (non-flash)").unwrap();
        assert_eq!((r.session, r.portal.address.as_str(), r.portal.port, r.group), (Some(12), "fe80::1", 3260, -1));
        assert_eq!(row("10.0.0.2:3260,1 iqn.a:b").unwrap().session, None);
        for bad in ["", "iscsiadm: No records found", "10.0.0.2:3260 iqn.a:b", "10.0.0.2:x,1 iqn.a:b", "10.0.0.2:3260,1 ../../etc", "tcp: 10.0.0.2:3260,1 iqn.a:b"] {
            assert_eq!(row(bad), None, "{bad}");
        }
    }

    #[test]
    fn a_record_gets_values() {
        let old = "# BEGIN RECORD\na = 1\nb = 2\nb.c = 3\n# END RECORD\n";
        assert_eq!(*with_values(old, &[("b", Some("x = y"))]), "# BEGIN RECORD\na = 1\nb.c = 3\nb = x = y\n# END RECORD\n");
        assert_eq!(*with_values(old, &[("b", None)]), "# BEGIN RECORD\na = 1\nb.c = 3\n# END RECORD\n");
        assert_eq!(*with_values("a = 1", &[("b", Some("2"))]), "a = 1\nb = 2\n");
    }

    #[test]
    fn connect_and_disconnect() {
        let f = Fake::new("connect");
        let v = work(&f, &connect_to(json!({"start": true, "user": "me", "secret": SECRET}))).unwrap();
        assert!(v["targets"][0]["connected"] == true && v["targets"][0]["start"] == true && v["targets"][0]["disks"][0]["size"] == 4096 && !v.to_string().contains(SECRET));
        let at = format!("-m node -T {IQN} -p 10.0.0.2:3260");
        assert_eq!(f.took(), [format!("{at} -o update -n node.startup -v manual"), format!("{at} --login"), format!("{at} -o update -n node.startup -v automatic")]);
        assert!(f.login.borrow().contains(&format!("node.session.auth.password = {SECRET}\n")) && f.login.borrow().contains("authmethod = CHAP\n") && f.text().contains(SECRET), "each start needs it");
        #[cfg(unix)]
        assert_eq!(std::os::unix::fs::PermissionsExt::mode(&fs::metadata(f.file()).unwrap().permissions()) & 0o777, 0o600);
        assert_eq!(work(&f, &connect_to(json!({}))).unwrap_err().code, "changed");

        let v = work(&f, &Ask::Disconnect(IQN.into())).unwrap();
        assert!(v["targets"][0]["connected"] == false && v["targets"][0]["start"] == false && !f.text().contains(SECRET));
        assert_eq!(f.took(), ["unmount /dev/sdq".to_string(), format!("{at} -o update -n node.startup -v manual"), format!("{at} --logout")]);
        assert_eq!(work(&f, &Ask::Disconnect(IQN.into())).unwrap_err().code, "changed");

        // not at each start: the password doesn't stay
        work(&f, &connect_to(json!({"user": "me", "secret": SECRET}))).unwrap();
        assert!(f.login.borrow().contains(SECRET) && !f.text().contains(SECRET) && !f.text().contains("= me"));
    }

    #[test]
    fn each_step_can_fail() {
        for (word, code, want) in [("--login", 24, "password"), ("--login", 8, "network"), ("--login", 99, "engine"), ("-v manual", 6, "engine"), ("-v automatic", 6, "engine")] {
            let f = Fake::new("fail");
            f.fails.replace(Some((word, code)));
            assert_eq!(work(&f, &connect_to(json!({"start": true, "user": "me", "secret": SECRET}))).unwrap_err().code, want);
            assert!(!f.text().contains(SECRET) && f.text().contains("node.startup = manual"), "{word}: nothing comes again at the next start");
        }
        let mut f = Fake::new("system");
        f.system = true;
        f.session.replace(true);
        assert_eq!(work(&f, &Ask::Disconnect(IQN.into())).unwrap_err().code, "system");
        assert!(f.took().is_empty());
        let mut f = Fake::new("locked");
        f.locked = true;
        f.session.replace(true);
        assert_eq!(work(&f, &Ask::Disconnect(IQN.into())).unwrap_err().code, "in_use");
        assert_eq!(f.took(), ["unmount /dev/sdq"]);
        // without the list of the disks, nobody knows what is mounted
        let mut f = Fake::new("blind");
        f.blind = true;
        f.session.replace(true);
        assert_eq!(work(&f, &Ask::Disconnect(IQN.into())).unwrap_err().code, "engine");
        assert!(f.took().is_empty());
        assert!(work(&f, &Ask::List).unwrap()["targets"][0]["system"] == true);
    }

    #[test]
    fn find_and_forget() {
        let f = Fake::new("find");
        f.found.replace(false);
        let p = Portal { address: "10.0.0.2".into(), port: 3260 };
        assert_eq!(work(&f, &connect_to(json!({}))).unwrap_err().code, "changed", "the server doesn't show it");
        let v = work(&f, &Ask::Find(p.clone())).unwrap();
        assert!(v["targets"][0]["name"] == IQN && v["portals"][0]["address"] == "10.0.0.2");
        // iscsid.conf can say "automatic" for each new record. Only the user connects a disk
        assert_eq!(f.took(), ["-m discovery -t sendtargets -p 10.0.0.2:3260 -o new".to_string(), format!("-m node -T {IQN} -p 10.0.0.2:3260 -o update -n node.startup -v manual")]);
        // a record that was there keeps its value
        work(&f, &Ask::Find(p.clone())).unwrap();
        assert_eq!(f.took().len(), 1);
        f.session.replace(true);
        assert_eq!(work(&f, &Ask::Forget(p.clone())).unwrap_err().code, "in_use");
        f.session.replace(false);
        assert_eq!(work(&f, &Ask::Forget(p.clone())).unwrap()["targets"], json!([]));
        assert_eq!(f.took()[0], format!("-m node -T {IQN} -p 10.0.0.2:3260 -o delete"));
        assert_eq!(work(&f, &Ask::Forget(p)).unwrap_err().code, "changed");
        f.fails.replace(Some(("-m node", 6)));
        assert_eq!(work(&f, &Ask::List).unwrap_err().code, "engine");
    }
}
