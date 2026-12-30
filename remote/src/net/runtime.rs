//! The running network part: discovery (UDP multicast), the session listener (TCP with Noise XX), pairing and
//! quick send. It exists only while the identity is unlocked (net/mod.rs starts and stops it).

use std::collections::HashMap;
use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU16, AtomicU32, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use sha2::{Digest, Sha256};
use tokio::io::{AsyncReadExt, AsyncSeekExt, AsyncWriteExt};
use tokio::net::{TcpListener, TcpStream, UdpSocket};
use tokio::sync::{broadcast, oneshot};

use super::identity::{self, Secret};
use super::peers::{now_secs, Book, Peer};
use super::wire::{self, LinkError, Msg, Packet};
use crate::proto::{self, NetEvent};

/// A peer is online while its announcements come at least this often.
const SEEN_FOR: Duration = Duration::from_secs(20);
const ANNOUNCE_EVERY: Duration = Duration::from_secs(5);
/// How long a user has to answer a pairing or an offer.
const ANSWER_WAIT: Duration = Duration::from_secs(600);
const PAIR_WAIT: Duration = Duration::from_secs(180);
const MAX_SESSIONS: usize = 16;
const MAX_PER_ADDRESS: usize = 4;

#[derive(Clone, Debug)]
pub struct Config {
    pub udp_port: u16,
    pub tcp_port: u16,
    pub discovery: bool,
    /// The address of the listener: all interfaces, or 127.0.0.1 in the tests (no firewall prompt).
    pub bind: Ipv4Addr,
    /// Where received files go; None: the Downloads folder.
    pub receive_dir: Option<PathBuf>,
}

impl Default for Config {
    fn default() -> Self {
        let port = std::env::var("CONQUEROR_NET_PORT").ok().and_then(|p| p.parse().ok()).unwrap_or(wire::PORT);
        Config {
            udp_port: port,
            tcp_port: port,
            discovery: std::env::var_os("CONQUEROR_NET_NO_DISCOVERY").is_none(),
            bind: Ipv4Addr::UNSPECIFIED,
            receive_dir: std::env::var_os("CONQUEROR_NET_RECEIVE").map(PathBuf::from),
        }
    }
}

pub struct Me {
    pub key: Secret,
    pub public: [u8; 32],
    pub device: [u8; 16],
    pub user: String,
    pub visibility: u8,
    pub private_only: bool,
}

#[derive(Clone)]
struct Seen {
    public: [u8; 32],
    name: String,
    addr: SocketAddr,
    at: Instant,
}

/// A transfer that is not at its end: how to stop it, and the event that tells the app about the stop.
pub(crate) struct Transfer {
    stop: futures::future::AbortHandle,
    done: NetEvent,
}

/// The entry of a transfer that this computer receives. When its session stops before the end, the app gets the event.
struct Receiving(Arc<Shared>, u32);

impl Drop for Receiving {
    fn drop(&mut self) {
        self.0.waits.lock().unwrap().remove(&self.1);
        let t = self.0.transfers.lock().unwrap().remove(&self.1);
        if let Some(t) = t {
            self.0.emit(NetEvent { text: STOPPED.into(), ..t.done });
        }
    }
}

pub(crate) const STOPPED: &str = "The Conqueror network stopped.";

/// The end of a pairing or an offer that waits for the user: the app gets the event when this goes, also when a lock or a
/// change of the network stops the session.
pub(crate) struct End {
    pub sh: Arc<Shared>,
    pub id: u32,
    pub event: Option<NetEvent>,
}

impl Drop for End {
    fn drop(&mut self) {
        self.sh.waits.lock().unwrap().remove(&self.id);
        if let Some(e) = self.event.take() {
            self.sh.emit(e);
        }
    }
}

pub struct Shared {
    pub(crate) me: Me,
    pub(crate) dir: PathBuf,
    pub(crate) cfg: Config,
    pub(crate) book: Mutex<Book>,
    seen: Mutex<HashMap<[u8; 16], Seen>>,
    pub(crate) events: broadcast::Sender<NetEvent>,
    pub(crate) waits: Mutex<HashMap<u32, oneshot::Sender<bool>>>,
    transfers: Mutex<HashMap<u32, Transfer>>,
    /// The pairings that this computer started. They stop with the runtime.
    pairings: Mutex<tokio::task::JoinSet<()>>,
    pub(crate) next: AtomicU32,
    pub(crate) port: AtomicU16,
    pub(crate) listening: AtomicBool,
    pub(crate) per_address: Mutex<HashMap<IpAddr, usize>>,
    pub(crate) sessions: Arc<tokio::sync::Semaphore>,
    /// The shares of this computer and their grants (shares.txt).
    pub(crate) shares: Mutex<super::shares::ShareBook>,
    pub(crate) codes: Mutex<super::shares::Codes>,
    /// The computers whose shares this computer can use as a guest (hosts.txt): not paired, known by a guest code.
    pub(crate) hosts: Mutex<Book>,
    /// The open remote locations of shares whose root is a URL, by root.
    pub(crate) share_locs: tokio::sync::Mutex<HashMap<String, crate::backend::Loc>>,
    /// Sync state: the last clipboard text that came from a peer (not sent back), and the local stream server.
    pub(crate) sync: Mutex<super::sync::SyncState>,
    /// The LocalSend task, when the compatibility is on.
    pub(crate) localsend: Mutex<Option<tokio::task::AbortHandle>>,
}

pub struct Runtime {
    pub shared: Arc<Shared>,
    task: tokio::task::AbortHandle,
}

impl Drop for Runtime {
    fn drop(&mut self) {
        self.task.abort();
        self.shared.pairings.lock().unwrap().abort_all();
        let open: Vec<Transfer> = self.shared.transfers.lock().unwrap().drain().map(|(_, t)| t).collect();
        for t in open {
            t.stop.abort();
            self.shared.emit(NetEvent { text: STOPPED.into(), ..t.done });
        }
        self.shared.waits.lock().unwrap().clear();
        self.shared.listening.store(false, Ordering::Relaxed);
    }
}

pub(crate) fn dev_hex(d: &[u8; 16]) -> String {
    hex::encode(d)
}

pub fn parse_device(s: &str) -> Option<[u8; 16]> {
    hex::decode(s).ok().and_then(|b| <[u8; 16]>::try_from(b).ok())
}

impl Runtime {
    pub fn start(me: Me, dir: PathBuf, cfg: Config, events: broadcast::Sender<NetEvent>) -> Runtime {
        let book = Book::load(&dir.join("peers.txt"));
        let dir2 = dir.clone();
        let shared = Arc::new(Shared {
            me,
            dir,
            cfg,
            book: Mutex::new(book),
            seen: Mutex::new(HashMap::new()),
            events,
            waits: Mutex::new(HashMap::new()),
            transfers: Mutex::new(HashMap::new()),
            pairings: Mutex::new(Default::default()),
            next: AtomicU32::new(1),
            port: AtomicU16::new(0),
            listening: AtomicBool::new(false),
            per_address: Mutex::new(HashMap::new()),
            sessions: Arc::new(tokio::sync::Semaphore::new(MAX_SESSIONS)),
            shares: Mutex::new(super::shares::ShareBook::load(&dir2.join("shares.txt"))),
            codes: Mutex::new(Default::default()),
            hosts: Mutex::new(Book::load(&dir2.join("hosts.txt"))),
            share_locs: tokio::sync::Mutex::new(HashMap::new()),
            sync: Mutex::new(super::sync::SyncState { progress: super::sync::load_progress(&dir2), ..Default::default() }),
            localsend: Mutex::new(None),
        });
        // A watch that started before this runtime (a lock and an unlock) learns the paired peers again.
        for e in shared.snapshot() {
            shared.emit(e);
        }
        let task = tokio::spawn(supervise(shared.clone())).abort_handle();
        Runtime { shared, task }
    }
}

// ---- events ---------------------------------------------------------------------------------------------------------

impl Shared {
    pub(crate) fn emit(&self, e: NetEvent) {
        let _ = self.events.send(e);
    }

    pub(crate) fn id(&self) -> u32 {
        self.next.fetch_add(1, Ordering::Relaxed)
    }

    pub fn port(&self) -> u16 {
        self.port.load(Ordering::Relaxed)
    }

    /// The event that describes one peer now (paired, seen or both). None: the peer is not known any more.
    fn peer_event(&self, device: &[u8; 16]) -> Option<NetEvent> {
        let book = self.book.lock().unwrap();
        let seen = self.seen.lock().unwrap();
        let hosts = self.hosts.lock().unwrap();
        let p = book.by_device(device);
        let host = hosts.by_device(device).filter(|_| p.is_none());
        let s = seen.get(device).filter(|s| s.at.elapsed() < SEEN_FOR);
        let (public, name) = match (p.or(host), s) {
            (_, Some(s)) => (s.public, s.name.clone()),
            (Some(p), None) => (p.public, p.name.clone()),
            (None, None) => return None,
        };
        let mut flags = 0;
        let mut extra = String::new();
        let mut opts = 0;
        if let Some(h) = host {
            flags |= proto::PF_HOST;
            if h.public != public {
                flags |= proto::PF_KEY_CHANGED;
            }
        }
        if let Some(p) = p {
            flags |= proto::PF_PAIRED;
            if p.public != public {
                flags |= proto::PF_KEY_CHANGED;
            }
            if p.name != name {
                flags |= proto::PF_NAME_CHANGED;
                extra = p.name.clone();
            }
            opts = p.opts as u64;
            extra = format!("{extra}\t{}", p.allow);
        }
        if s.is_some() {
            flags |= proto::PF_ONLINE;
        }
        let (_, color) = identity::avatar(&public);
        Some(NetEvent {
            kind: proto::EV_PEER,
            device: dev_hex(device),
            name,
            text: identity::fingerprint(&public),
            extra,
            flags,
            a: color as u64,
            b: opts,
            ..Default::default()
        })
    }

    pub(crate) fn emit_peer(&self, device: &[u8; 16]) {
        match self.peer_event(device) {
            Some(e) => self.emit(e),
            None => self.emit(NetEvent { kind: proto::EV_PEER_GONE, device: dev_hex(device), ..Default::default() }),
        }
    }

    /// One EV_PEER for each paired or seen peer (the start of NET_WATCH).
    pub fn snapshot(&self) -> Vec<NetEvent> {
        let mut devices: Vec<[u8; 16]> = self.book.lock().unwrap().peers.iter().map(|p| p.device).collect();
        for p in self.hosts.lock().unwrap().peers.iter() {
            if !devices.contains(&p.device) {
                devices.push(p.device);
            }
        }
        for d in self.seen.lock().unwrap().keys() {
            if !devices.contains(d) {
                devices.push(*d);
            }
        }
        let mut v: Vec<NetEvent> = devices.iter().filter_map(|d| self.peer_event(d)).collect();
        v.extend(super::sync::progress_events(self));
        v
    }

    pub(crate) fn save_book(&self) {
        let b = self.book.lock().unwrap().clone();
        let _ = b.save(&self.dir.join("peers.txt"));
    }

    /// One line in net.log for each session from another computer ("logged per peer").
    pub(crate) fn log(&self, addr: SocketAddr, what: &str) {
        use std::io::Write;
        let path = self.dir.join("net.log");
        if std::fs::metadata(&path).is_ok_and(|m| m.len() > 1 << 20) {
            let _ = std::fs::rename(&path, self.dir.join("net.old.log"));
        }
        if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(path) {
            let _ = writeln!(f, "{} {} {}", now_secs(), addr.ip(), what.replace('\n', " "));
        }
    }

    /// The user's answer to a pairing or an offer.
    pub fn answer(&self, id: u32, ok: bool) -> bool {
        match self.waits.lock().unwrap().remove(&id) {
            Some(tx) => tx.send(ok).is_ok(),
            None => false,
        }
    }

    pub(crate) fn wait_for(&self, id: u32) -> oneshot::Receiver<bool> {
        let (tx, rx) = oneshot::channel();
        self.waits.lock().unwrap().insert(id, tx);
        rx
    }

    pub fn forget(&self, device: &[u8; 16]) -> bool {
        let key = self.book.lock().unwrap().by_device(device).map(|p| p.public);
        let gone = self.book.lock().unwrap().remove(device);
        let host = self.hosts.lock().unwrap().remove(device);
        if host {
            let _ = self.hosts.lock().unwrap().save(&self.dir.join("hosts.txt"));
        }
        if gone {
            self.save_book();
            self.shares.lock().unwrap().forget(&super::shares::who_device(device));
            // It can have a permission by its key too, from a guest code before the pairing.
            if let Some(k) = key {
                self.shares.lock().unwrap().forget(&super::shares::who_key(&k));
            }
            let _ = self.save_shares();
        }
        if gone || host {
            self.emit_peer(device);
        }
        gone || host
    }

    /// The name of a paired computer, a guest host or a computer on the network now.
    pub(crate) fn peer_name(&self, device: &[u8; 16]) -> Option<String> {
        if let Some(n) = self.seen.lock().unwrap().get(device).map(|s| s.name.clone()) {
            return Some(n);
        }
        let n = self.book.lock().unwrap().by_device(device).map(|p| p.name.clone());
        n.or_else(|| self.hosts.lock().unwrap().by_device(device).map(|p| p.name.clone()))
    }

    pub fn localsend_on(&self) -> bool {
        self.localsend.lock().unwrap().is_some()
    }

    /// Starts or stops the LocalSend compatibility, and keeps the choice in localsend.txt.
    pub fn set_localsend(self: &Arc<Self>, on: bool) {
        let mut g = self.localsend.lock().unwrap();
        if let Some(h) = g.take() {
            h.abort();
        }
        if on {
            *g = Some(tokio::spawn(super::localsend::run(self.clone())).abort_handle());
            let _ = std::fs::write(self.dir.join("localsend.txt"), "on\n");
        } else {
            let _ = std::fs::remove_file(self.dir.join("localsend.txt"));
        }
    }

    pub fn cancel_transfer(&self, id: u32) -> bool {
        // An offer that waits for its answer: a no.
        if self.answer(id, false) {
            return true;
        }
        let t = self.transfers.lock().unwrap().remove(&id);
        if let Some(t) = t {
            t.stop.abort();
            self.emit(NetEvent { text: "Canceled.".into(), ..t.done });
            return true;
        }
        false
    }

    /// The public key that a computer must have: the paired key, or the key that a guest code proved.
    pub(crate) fn trusted_key(&self, device: &[u8; 16]) -> Option<[u8; 32]> {
        let paired = self.book.lock().unwrap().by_device(device).map(|p| p.public);
        paired.or_else(|| self.hosts.lock().unwrap().by_device(device).map(|p| p.public))
    }

    pub(crate) fn save_shares(&self) -> Result<(), String> {
        self.shares.lock().unwrap().save(&self.dir.join("shares.txt")).map_err(|_| "Couldn't save the shares.".to_string())
    }

    pub(crate) fn address_of(&self, device: &[u8; 16]) -> Option<(SocketAddr, String)> {
        let seen = self.seen.lock().unwrap();
        seen.get(device).filter(|s| s.at.elapsed() < SEEN_FOR).map(|s| (s.addr, s.name.clone()))
    }

    /// Adds a peer that is not found by discovery (tests, and peers on Tailscale or ZeroTier by address).
    pub fn add_address(&self, device: [u8; 16], public: [u8; 32], name: &str, addr: SocketAddr) {
        self.seen.lock().unwrap().insert(device, Seen { public, name: name.to_string(), addr, at: Instant::now() + SEEN_FOR * 1000 });
        self.emit_peer(&device);
    }
}

// ---- the supervisor: runs discovery and the listener while the network is allowed ------------------------------------

pub(crate) async fn allowed(sh: &Shared) -> bool {
    !sh.me.private_only || !tokio::task::spawn_blocking(crate::win::on_public_network).await.unwrap_or(true)
}

struct AbortOnDrop(tokio::task::AbortHandle);

impl Drop for AbortOnDrop {
    fn drop(&mut self) {
        self.0.abort();
    }
}

struct LocalSendGuard(Arc<Shared>);

impl Drop for LocalSendGuard {
    fn drop(&mut self) {
        if let Some(h) = self.0.localsend.lock().unwrap().take() {
            h.abort();
        }
    }
}

async fn supervise(sh: Arc<Shared>) {
    // The guards stop these tasks when the supervisor stops (a lock or a change of the settings).
    let mut running: Option<(AbortOnDrop, Option<AbortOnDrop>)> = None;
    let sweep = tokio::spawn(expire(sh.clone()));
    let _sweep = AbortOnDrop(sweep.abort_handle());
    let _clip = AbortOnDrop(tokio::spawn(super::sync::clip_watch(sh.clone())).abort_handle());
    let _probe = AbortOnDrop(tokio::spawn(probe_saved(sh.clone())).abort_handle());
    let _ls = LocalSendGuard(sh.clone());
    if sh.dir.join("localsend.txt").exists() {
        sh.set_localsend(true);
    }
    loop {
        let ok = allowed(&sh).await;
        match (ok, running.is_some()) {
            (true, false) => {
                if let Some(listener) = bind(&sh).await {
                    let l = AbortOnDrop(tokio::spawn(listen(sh.clone(), listener)).abort_handle());
                    let d = sh.cfg.discovery.then(|| AbortOnDrop(tokio::spawn(discover(sh.clone())).abort_handle()));
                    sh.listening.store(true, Ordering::Relaxed);
                    sh.emit(NetEvent { kind: proto::EV_STATE, ..Default::default() });
                    running = Some((l, d));
                }
            }
            (false, true) => {
                running = None;
                sh.listening.store(false, Ordering::Relaxed);
                sh.emit(NetEvent { kind: proto::EV_STATE, ..Default::default() });
            }
            _ => {}
        }
        tokio::time::sleep(Duration::from_secs(15)).await;
        if sweep.is_finished() {
            break;
        }
    }
}

/// Removes peers that did not announce for SEEN_FOR.
async fn expire(sh: Arc<Shared>) {
    loop {
        tokio::time::sleep(Duration::from_secs(5)).await;
        let old: Vec<[u8; 16]> = {
            let mut seen = sh.seen.lock().unwrap();
            let old: Vec<_> = seen.iter().filter(|(_, s)| s.at.elapsed() >= SEEN_FOR).map(|(d, _)| *d).collect();
            for d in &old {
                seen.remove(d);
            }
            old
        };
        for d in old {
            sh.emit_peer(&d);
        }
    }
}

/// A listener at a port. A runtime that stopped just now can still hold the port for a moment.
pub(crate) async fn bind_port(ip: Ipv4Addr, port: u16) -> std::io::Result<TcpListener> {
    let mut tries = 0;
    loop {
        match TcpListener::bind((ip, port)).await {
            Err(_) if tries < 20 => {}
            r => return r,
        }
        tries += 1;
        tokio::time::sleep(Duration::from_millis(50)).await;
    }
}

async fn bind(sh: &Shared) -> Option<TcpListener> {
    let l = match bind_port(sh.cfg.bind, sh.cfg.tcp_port).await {
        Ok(l) => l,
        // The port is in use (another Windows user on this computer): any free port, announced.
        Err(_) => TcpListener::bind((sh.cfg.bind, 0)).await.ok()?,
    };
    sh.port.store(l.local_addr().ok()?.port(), Ordering::Relaxed);
    Some(l)
}

// ---- discovery ------------------------------------------------------------------------------------------------------

fn udp_socket(port: u16) -> std::io::Result<UdpSocket> {
    use socket2::{Domain, Protocol, Socket, Type};
    let s = Socket::new(Domain::IPV4, Type::DGRAM, Some(Protocol::UDP))?;
    s.set_reuse_address(true)?;
    s.bind(&SocketAddr::from((Ipv4Addr::UNSPECIFIED, port)).into())?;
    s.join_multicast_v4(&wire::GROUP, &Ipv4Addr::UNSPECIFIED)?;
    s.set_multicast_loop_v4(true)?;
    s.set_nonblocking(true)?;
    UdpSocket::from_std(s.into())
}

fn my_packet(sh: &Shared, kind: u8) -> Packet {
    // A query from "only my contacts" has only the device id: it does not tell everyone who is here.
    let quiet = kind == wire::D_QUERY && sh.me.visibility != identity::VIS_EVERYONE;
    Packet {
        kind,
        device: sh.me.device,
        public: if quiet { [0; 32] } else { sh.me.public },
        port: sh.port().max(1),
        name: if quiet { String::new() } else { sh.me.user.clone() },
    }
}

async fn discover(sh: Arc<Shared>) {
    // Without a network the multicast group is not available yet: try again.
    let sock = loop {
        match udp_socket(sh.cfg.udp_port) {
            Ok(s) => break s,
            Err(_) => tokio::time::sleep(Duration::from_secs(15)).await,
        }
    };
    let group = SocketAddr::from((wire::GROUP, sh.cfg.udp_port));
    if sh.me.visibility != identity::VIS_HIDDEN {
        let _ = sock.send_to(&wire::write_packet(&my_packet(&sh, wire::D_QUERY)), group).await;
    }
    // DNS-SD beside the multicast: registered while everyone can see this computer, browsed unless nobody can.
    // Each instance found is resolved again at each tick, so that a computer that leaves goes offline.
    let me_label = hex::encode(sh.me.device);
    let _registration = if sh.me.visibility == identity::VIS_EVERYONE {
        let txt = dnssd_txt(&sh);
        let pairs: Vec<(&str, &str)> = txt.iter().map(|(k, v)| (*k, v.as_str())).collect();
        crate::win::dnssd::register(&me_label, sh.port(), &pairs)
    } else {
        None
    };
    let (found_tx, mut found_rx) = tokio::sync::mpsc::unbounded_channel::<String>();
    let (resolved_tx, mut resolved_rx) = tokio::sync::mpsc::unbounded_channel();
    let _browse = if sh.me.visibility != identity::VIS_HIDDEN { crate::win::dnssd::browse(found_tx) } else { None };
    let mut known: std::collections::HashSet<String> = Default::default();
    let mut tick = tokio::time::interval(ANNOUNCE_EVERY);
    let mut buf = [0u8; 600];
    loop {
        tokio::select! {
            _ = tick.tick() => {
                if sh.me.visibility == identity::VIS_EVERYONE {
                    let _ = sock.send_to(&wire::write_packet(&my_packet(&sh, wire::D_ANNOUNCE)), group).await;
                }
                for inst in &known {
                    crate::win::dnssd::resolve(inst, resolved_tx.clone());
                }
            }
            r = sock.recv_from(&mut buf) => {
                let Ok((n, from)) = r else { continue };
                let Ok(p) = wire::parse_packet(&buf[..n]) else { continue };
                if p.device == sh.me.device {
                    continue;
                }
                if p.kind == wire::D_QUERY {
                    let contact = sh.book.lock().unwrap().by_device(&p.device).is_some();
                    let answer = match sh.me.visibility {
                        identity::VIS_EVERYONE => true,
                        identity::VIS_CONTACTS => contact,
                        _ => false,
                    };
                    if answer {
                        let _ = sock.send_to(&wire::write_packet(&my_packet(&sh, wire::D_ANNOUNCE)), from).await;
                    }
                }
                if p.public == [0; 32] {
                    continue;
                }
                note_seen(&sh, p.device, p.public, &p.name, SocketAddr::new(from.ip(), p.port));
            }
            Some(inst) = found_rx.recv() => {
                if !inst.starts_with(&me_label) && known.len() < 256 && known.insert(inst.clone()) {
                    crate::win::dnssd::resolve(&inst, resolved_tx.clone());
                }
            }
            Some(f) = resolved_rx.recv() => {
                if let Some((device, public, name, addr)) = from_dnssd(&f) {
                    if device != sh.me.device {
                        note_seen(&sh, device, public, &name, addr);
                    }
                }
            }
        }
    }
}

/// A computer that discovery found (an announce, or a DNS-SD instance): online now.
pub(crate) fn note_seen(sh: &Shared, device: [u8; 16], public: [u8; 32], name: &str, addr: SocketAddr) {
    let changed = {
        let mut seen = sh.seen.lock().unwrap();
        let old = seen.insert(device, Seen { public, name: name.to_string(), addr, at: Instant::now() });
        old.is_none_or(|o| o.public != public || o.name != name || o.addr != addr || o.at.elapsed() >= SEEN_FOR)
    };
    if changed {
        sh.emit_peer(&device);
    }
}

/// The TXT record of a DNS-SD instance: d = device (hex), k = public key (hex), n = name.
fn dnssd_txt(sh: &Shared) -> Vec<(&'static str, String)> {
    vec![("v", "1".into()), ("d", hex::encode(sh.me.device)), ("k", hex::encode(sh.me.public)), ("n", wire::clip_name(&sh.me.user).to_string())]
}

fn from_dnssd(f: &crate::win::dnssd::Found) -> Option<([u8; 16], [u8; 32], String, SocketAddr)> {
    let get = |k: &str| f.txt.iter().find(|(a, _)| a == k).map(|(_, b)| b.as_str());
    let device: [u8; 16] = hex::decode(get("d")?).ok()?.try_into().ok()?;
    let public: [u8; 32] = hex::decode(get("k")?).ok()?.try_into().ok()?;
    let name = get("n").unwrap_or("");
    if public == [0; 32] || f.port == 0 || name.len() > wire::MAX_NAME || name.chars().any(|c| c.is_control()) {
        return None;
    }
    Some((device, public, name.to_string(), SocketAddr::from((f.ip?, f.port))))
}

// ---- sessions -------------------------------------------------------------------------------------------------------

struct AddressSlot {
    sh: Arc<Shared>,
    ip: IpAddr,
}

impl Drop for AddressSlot {
    fn drop(&mut self) {
        let mut m = self.sh.per_address.lock().unwrap();
        if let Some(n) = m.get_mut(&self.ip) {
            *n -= 1;
            if *n == 0 {
                m.remove(&self.ip);
            }
        }
    }
}

/// Takes the sessions. They stop with the listener: after a lock, no session has the key.
async fn listen(sh: Arc<Shared>, l: TcpListener) {
    let mut tasks = tokio::task::JoinSet::new();
    loop {
        let Ok((stream, addr)) = l.accept().await else { continue };
        while tasks.try_join_next().is_some() {}
        // Rate limits: a few sessions from each address, and a small number in all.
        let Ok(permit) = sh.sessions.clone().try_acquire_owned() else { continue };
        {
            let mut m = sh.per_address.lock().unwrap();
            let n = m.entry(addr.ip()).or_insert(0);
            if *n >= MAX_PER_ADDRESS {
                continue;
            }
            *n += 1;
        }
        let slot = AddressSlot { sh: sh.clone(), ip: addr.ip() };
        let s = sh.clone();
        tasks.spawn(async move {
            let _permit = permit;
            let _slot = slot;
            incoming(s, stream, addr).await;
        });
    }
}

pub(crate) fn hello(sh: &Shared, purpose: u8) -> Msg {
    Msg::Hello { device: sh.me.device, name: sh.me.user.clone(), purpose }
}

async fn incoming(sh: Arc<Shared>, stream: TcpStream, addr: SocketAddr) {
    let _ = stream.set_nodelay(true);
    let shook = match wire::respond(stream, &sh.me.key, &hello(&sh, 0)).await {
        Ok(s) => s,
        Err(e) => return sh.log(addr, &format!("handshake failed: {e}")),
    };
    let Msg::Hello { device, name, purpose } = shook.remote.clone() else { return };
    sh.log(addr, &format!("{} {} purpose {}", hex::encode(&shook.remote_key[..8]), name, purpose));
    match purpose {
        wire::P_PAIR => {
            if sh.me.visibility == identity::VIS_HIDDEN && sh.book.lock().unwrap().by_key(&shook.remote_key).is_none() {
                let mut link = shook.link;
                let _ = link.send(&Msg::Error { text: "This computer isn't accepting pairing.".into() }).await;
                return;
            }
            pair(sh, shook, device, name, false).await
        }
        wire::P_SEND => receive(sh, shook, addr).await,
        wire::P_FILES => super::files::serve(sh, shook, addr, false).await,
        wire::P_GUEST => super::files::serve(sh, shook, addr, true).await,
        wire::P_SYNC => super::sync::serve(sh, shook, addr).await,
        _ => {}
    }
}

/// Adds a computer by its address (a VPN such as Tailscale or ZeroTier, where discovery does not reach): a session
/// with only the handshake gives its device, key and name. Returns the name.
pub async fn probe(sh: &Arc<Shared>, address: &str) -> Result<String, String> {
    let address = address.trim();
    let with_port = if address.parse::<SocketAddr>().is_ok() || (address.contains(':') && !address.contains("::") && address.matches(':').count() == 1) {
        address.to_string()
    } else if address.parse::<std::net::Ipv6Addr>().is_ok() {
        format!("[{address}]:{}", wire::PORT)
    } else {
        format!("{address}:{}", wire::PORT)
    };
    let addrs: Vec<SocketAddr> = tokio::net::lookup_host(&with_port).await.map_err(|_| "Couldn't find this address.".to_string())?.collect();
    if addrs.is_empty() {
        return Err("Couldn't find this address.".into());
    }
    // A name can have an IPv6 address first, and the listener has only IPv4: try each address.
    let mut open = None;
    for addr in addrs {
        if let Ok(Ok(s)) = tokio::time::timeout(Duration::from_secs(5), TcpStream::connect(addr)).await {
            open = Some((addr, s));
            break;
        }
    }
    let (addr, stream) = open.ok_or("Couldn't connect to this address. Make sure that Conqueror network runs on the other computer.")?;
    let shook = wire::initiate(stream, &sh.me.key, &hello(sh, wire::P_PROBE)).await.map_err(link_err)?;
    let Msg::Hello { device, name, .. } = shook.remote else { return Err(bad_message()) };
    if device == sh.me.device {
        return Err("This is the address of this computer.".into());
    }
    note_seen(sh, device, shook.remote_key, &name, addr);
    let mut saved: Vec<String> = std::fs::read_to_string(sh.dir.join("addresses.txt")).unwrap_or_default().lines().map(String::from).collect();
    if !saved.iter().any(|l| l == address) && saved.len() < 64 {
        saved.push(address.to_string());
        let _ = identity::write_atomic(&sh.dir.join("addresses.txt"), (saved.join("\n") + "\n").as_bytes());
    }
    Ok(name)
}

/// Probes the saved addresses again (at the start, and each 15 seconds), so that those computers stay online.
/// All at the same time, so that a computer that is off does not make the others late (SEEN_FOR).
async fn probe_saved(sh: Arc<Shared>) {
    let mut tick = tokio::time::interval(Duration::from_secs(15));
    loop {
        tick.tick().await;
        let saved = std::fs::read_to_string(sh.dir.join("addresses.txt")).unwrap_or_default();
        let all = saved.lines().filter(|l| !l.trim().is_empty()).map(|a| tokio::time::timeout(Duration::from_secs(12), probe(&sh, a)));
        futures::future::join_all(all).await;
    }
}

// ---- pairing --------------------------------------------------------------------------------------------------------

/// Starts a pairing with a peer that discovery found. Its result comes as EV_PAIR_CODE and EV_PAIR_DONE.
pub fn start_pair(sh: &Arc<Shared>, device: [u8; 16]) -> Result<(), String> {
    let (addr, _) = sh.address_of(&device).ok_or("This computer isn't on the network.")?;
    let s = sh.clone();
    let mut tasks = sh.pairings.lock().unwrap();
    while tasks.try_join_next().is_some() {}
    tasks.spawn(async move {
        let fail = |text: String| NetEvent { kind: proto::EV_PAIR_DONE, device: dev_hex(&device), text, flags: proto::PF_MINE, ..Default::default() };
        let stream = match tokio::time::timeout(Duration::from_secs(5), TcpStream::connect(addr)).await {
            Ok(Ok(st)) => st,
            _ => return s.emit(fail("Couldn't connect to the other computer.".into())),
        };
        let _ = stream.set_nodelay(true);
        match wire::initiate(stream, &s.me.key, &hello(&s, wire::P_PAIR)).await {
            Ok(shook) => {
                let Msg::Hello { device: d, name, .. } = shook.remote.clone() else { return };
                if d != device {
                    return s.emit(fail("The other computer is not the computer that you selected.".into()));
                }
                pair(s, shook, d, name, true).await
            }
            Err(e) => s.emit(fail(e.to_string())),
        }
    });
    Ok(())
}

async fn pair(sh: Arc<Shared>, mut shook: wire::Shook<TcpStream>, device: [u8; 16], name: String, mine: bool) {
    let id = sh.id();
    let mine_flag = if mine { proto::PF_MINE } else { 0 };
    let rx = sh.wait_for(id);
    sh.emit(NetEvent {
        kind: proto::EV_PAIR_CODE,
        id,
        device: dev_hex(&device),
        name: name.clone(),
        text: wire::sas(&shook.hash),
        extra: identity::fingerprint(&shook.remote_key),
        flags: mine_flag,
        ..Default::default()
    });
    let done = |ok: bool, text: &str| NetEvent {
        kind: proto::EV_PAIR_DONE,
        id,
        device: dev_hex(&device),
        name: name.clone(),
        text: text.into(),
        flags: mine_flag | if ok { proto::PF_OK } else { 0 },
        ..Default::default()
    };
    let mut end = End { sh: sh.clone(), id, event: Some(done(false, STOPPED)) };
    // Our user's answer first, then the other user's answer.
    let local = matches!(tokio::time::timeout(PAIR_WAIT, rx).await, Ok(Ok(true)));
    sh.waits.lock().unwrap().remove(&id);
    if shook.link.send(&Msg::Confirm { ok: local }).await.is_err() {
        end.event = Some(done(false, "The other computer stopped the pairing."));
        return;
    }
    if !local {
        end.event = Some(done(false, "You stopped the pairing."));
        return;
    }
    let remote = match shook.link.recv_within(PAIR_WAIT).await {
        Ok(Msg::Confirm { ok }) => ok,
        Ok(Msg::Error { text }) => {
            end.event = Some(done(false, &text));
            return;
        }
        _ => false,
    };
    if !remote {
        end.event = Some(done(false, "The other person said that the numbers are not the same, or stopped the pairing."));
        return;
    }
    sh.book.lock().unwrap().upsert(Peer { device, public: shook.remote_key, name: name.clone(), since: now_secs(), ..Default::default() });
    sh.save_book();
    end.event = Some(done(true, ""));
    drop(end);
    sh.emit_peer(&device);
}

// ---- quick send -----------------------------------------------------------------------------------------------------

struct Outgoing {
    path: PathBuf,
    /// The relative name on the other computer: "a.txt", "Photos/b.jpg", or "Photos/Empty/" for an empty folder.
    name: String,
    size: u64,
    folder: bool,
}

/// An offset in Accept for a file that the receiver has already: the sender skips it.
const HAVE_ALL: u64 = u64::MAX;

/// The id of a transfer: the same files to the same peer give the same id, so a send again continues.
fn transfer_id(to: &[u8; 32], files: &[Outgoing]) -> [u8; 16] {
    let mut h = Sha256::new();
    h.update(to);
    for f in files {
        h.update(f.name.as_bytes());
        h.update([0]);
        h.update(f.size.to_le_bytes());
        let mtime = if f.folder { None } else { std::fs::metadata(&f.path).and_then(|m| m.modified()).ok() };
        let ms = mtime.and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok()).map(|d| d.as_millis() as u64).unwrap_or(0);
        h.update(ms.to_le_bytes());
    }
    let mut t = [0u8; 16];
    t.copy_from_slice(&h.finalize()[..16]);
    t
}

fn too_many() -> String {
    format!("Send {} files or fewer at a time.", wire::MAX_FILES)
}

/// The files of a send. A file is one entry. A folder adds each file in it, and "name/" for each empty folder.
/// Links and junctions in a folder are not followed.
fn collect(paths: &[String]) -> Result<Vec<Outgoing>, String> {
    let mut out = Vec::new();
    let mut tops = std::collections::HashSet::new();
    for p in paths {
        let path = PathBuf::from(p);
        let m = std::fs::symlink_metadata(&path).map_err(|_| format!("Couldn't read \"{p}\"."))?;
        let name = path.file_name().and_then(|n| n.to_str()).ok_or("A file name is not valid.")?.to_string();
        // Two folders with the same name would become one folder on the other computer.
        if !tops.insert(name.to_lowercase()) {
            return Err(format!("Two of the items are named \"{name}\". Send them one at a time."));
        }
        if m.is_dir() {
            walk(&path, &name, 1, &mut out)?;
        } else if m.is_file() {
            out.push(Outgoing { path, name, size: m.len(), folder: false });
        } else {
            let m = std::fs::metadata(&path).map_err(|_| format!("Couldn't read \"{p}\"."))?;
            if m.is_dir() {
                walk(&path, &name, 1, &mut out)?;
            } else {
                out.push(Outgoing { path, name, size: m.len(), folder: false });
            }
        }
        if out.len() > wire::MAX_FILES {
            return Err(too_many());
        }
    }
    let mut names = std::collections::HashSet::new();
    for f in &out {
        if wire::safe_path(&f.name).is_none() {
            return Err(format!("\"{}\" can not be sent: its name is too long or not valid.", f.name));
        }
        if !names.insert(f.name.to_lowercase()) {
            return Err(format!("Two of the items are named \"{}\". Send them one at a time.", f.name));
        }
    }
    Ok(out)
}

/// A seed on Linux is a link into the folder of ConquerorSeeds. The other computer gets its bytes.
fn is_seed(path: &Path) -> bool {
    std::fs::read_link(path).is_ok_and(|t| t.to_str().is_some_and(|t| t.contains("/seeds/mnt/")))
}

fn walk(dir: &Path, rel: &str, depth: usize, out: &mut Vec<Outgoing>) -> Result<(), String> {
    if depth > wire::MAX_DEPTH {
        return Err(format!("\"{rel}\" has too many folders in folders."));
    }
    let mut entries: Vec<_> =
        std::fs::read_dir(dir).map_err(|_| format!("Couldn't read the folder \"{rel}\"."))?.filter_map(|e| e.ok()).collect();
    entries.sort_by_key(|e| e.file_name());
    let before = out.len();
    for e in entries {
        let Ok(ft) = e.file_type() else { continue };
        let seed = ft.is_symlink() && is_seed(&e.path());
        if ft.is_symlink() && !seed {
            continue;
        }
        let name = e.file_name().to_str().ok_or_else(|| format!("A name in \"{rel}\" is not valid."))?.to_string();
        let child = format!("{rel}/{name}");
        if ft.is_dir() {
            walk(&e.path(), &child, depth + 1, out)?;
        } else if ft.is_file() || seed {
            let size = std::fs::metadata(e.path()).map(|m| m.len()).unwrap_or(0);
            out.push(Outgoing { path: e.path(), name: child, size, folder: false });
        }
        if out.len() > wire::MAX_FILES {
            return Err(too_many());
        }
    }
    if out.len() == before {
        out.push(Outgoing { path: dir.to_path_buf(), name: format!("{rel}/"), size: 0, folder: true });
    }
    Ok(())
}

/// Starts a send to a paired peer. Returns the transfer id of the events.
pub fn start_send(sh: &Arc<Shared>, device: [u8; 16], paths: &[String]) -> Result<u32, String> {
    let peer = sh.book.lock().unwrap().by_device(&device).cloned().ok_or("Pair with this computer first.")?;
    if paths.is_empty() {
        return Err("Select the files to send.".into());
    }
    if paths.len() > wire::MAX_FILES {
        return Err(too_many());
    }
    let files = collect(paths)?;
    let (addr, _) = sh.address_of(&device).ok_or_else(|| format!("{} isn't on the network.", peer.name))?;
    let id = sh.id();
    let s = sh.clone();
    let done = transfer_done(id, &peer, proto::PF_MINE);
    let (run, stop) = futures::future::abortable(async move {
        let r = send(&s, id, &peer, addr, &files).await;
        // Not in the list: a stop told the app already.
        let Some(t) = s.transfers.lock().unwrap().remove(&id) else { return };
        s.emit(match r {
            Ok(()) => NetEvent { flags: t.done.flags | proto::PF_OK, ..t.done },
            Err(text) => NetEvent { text, ..t.done },
        });
    });
    // The entry is there before the send runs: a send can fail at once.
    sh.transfers.lock().unwrap().insert(id, Transfer { stop, done });
    tokio::spawn(run);
    Ok(id)
}

fn transfer_done(id: u32, peer: &Peer, flags: u32) -> NetEvent {
    NetEvent { kind: proto::EV_TRANSFER_DONE, id, device: dev_hex(&peer.device), name: peer.name.clone(), flags, ..Default::default() }
}

pub(crate) fn link_err(e: LinkError) -> String {
    e.to_string()
}

pub(crate) fn bad_message() -> String {
    "The other computer sent a message that is not valid.".into()
}

async fn send(sh: &Shared, id: u32, peer: &Peer, addr: SocketAddr, files: &[Outgoing]) -> Result<(), String> {
    let stream = tokio::time::timeout(Duration::from_secs(5), TcpStream::connect(addr))
        .await
        .map_err(|_| "Couldn't connect to the other computer.".to_string())?
        .map_err(|e| e.to_string())?;
    let _ = stream.set_nodelay(true);
    let mut shook = wire::initiate(stream, &sh.me.key, &hello(sh, wire::P_SEND)).await.map_err(link_err)?;
    if shook.remote_key != peer.public {
        return Err(format!(
            "The key of {} changed. Another computer can pretend to be {}. Do not send until you know why. \
             If {} reset the network, forget the computer and pair again.",
            peer.name, peer.name, peer.name
        ));
    }
    let link = &mut shook.link;
    let tid = transfer_id(&peer.public, files);
    let batches = files.len().div_ceil(wire::BATCH);
    for (k, batch) in files.chunks(wire::BATCH).enumerate() {
        let list = batch.iter().map(|f| (f.name.clone(), f.size)).collect();
        link.send(&Msg::Offer { tid, more: k + 1 < batches, files: list }).await.map_err(link_err)?;
    }
    let mut offsets = vec![0u64; files.len()];
    let mut first = true;
    loop {
        let m = if first { link.recv_within(ANSWER_WAIT).await } else { link.recv().await }.map_err(link_err)?;
        first = false;
        match m {
            Msg::Accept { more, offsets: list } => {
                for (i, o) in list {
                    let f = files.get(i as usize).ok_or_else(bad_message)?;
                    if o != HAVE_ALL && o > f.size {
                        return Err(bad_message());
                    }
                    offsets[i as usize] = o;
                }
                if !more {
                    break;
                }
            }
            Msg::Decline => return Err(format!("{} declined the files.", peer.name)),
            Msg::Error { text } => return Err(text),
            _ => return Err(bad_message()),
        }
    }
    let total: u64 = files.iter().map(|f| f.size).sum();
    let mut done: u64 = files.iter().zip(&offsets).map(|(f, &o)| if o == HAVE_ALL { f.size } else { o }).sum();
    let mut last = Instant::now();
    let mut buf = vec![0u8; wire::CHUNK];
    for (i, (f, &off)) in files.iter().zip(&offsets).enumerate() {
        if off == HAVE_ALL {
            continue;
        }
        let mut hash = Sha256::new();
        // The receiver reads its part of the file too, and takes no data before that.
        let wait = wire::hash_wait(off);
        if !f.folder {
            let mut file = tokio::fs::File::open(&f.path).await.map_err(|e| format!("{}: {e}", f.name))?;
            // The part that the receiver has counts in the hash too: read it here.
            let mut left = off;
            while left > 0 {
                let n = file.read(&mut buf[..(left.min(wire::CHUNK as u64) as usize)]).await.map_err(|e| e.to_string())?;
                if n == 0 {
                    return Err(format!("\"{}\" changed while it was sent.", f.name));
                }
                hash.update(&buf[..n]);
                left -= n as u64;
            }
            let mut sent = off;
            while sent < f.size {
                let want = ((f.size - sent).min(wire::CHUNK as u64)) as usize;
                let n = file.read(&mut buf[..want]).await.map_err(|e| e.to_string())?;
                if n == 0 {
                    return Err(format!("\"{}\" changed while it was sent.", f.name));
                }
                hash.update(&buf[..n]);
                link.send_within(&Msg::Chunk { file: i as u32, data: buf[..n].to_vec() }, wait).await.map_err(link_err)?;
                sent += n as u64;
                done += n as u64;
                if last.elapsed() > Duration::from_millis(250) {
                    last = Instant::now();
                    sh.emit(progress(id, peer, proto::PF_MINE, done, total, &f.name));
                }
            }
        }
        link.send_within(&Msg::FileEnd { file: i as u32, sha: hash.finalize().into() }, wait).await.map_err(link_err)?;
        match link.recv_within(Duration::from_secs(90) + wait).await.map_err(link_err)? {
            Msg::FileResult { file, ok: true } if file == i as u32 => {}
            Msg::FileResult { .. } => return Err(format!("\"{}\" arrived damaged. Send it again.", f.name)),
            Msg::Error { text } => return Err(text),
            _ => return Err(bad_message()),
        }
    }
    sh.emit(progress(id, peer, proto::PF_MINE, total, total, ""));
    link.send(&Msg::Done).await.map_err(link_err)?;
    Ok(())
}

fn progress(id: u32, peer: &Peer, flags: u32, done: u64, total: u64, file: &str) -> NetEvent {
    NetEvent {
        kind: proto::EV_PROGRESS,
        id,
        device: dev_hex(&peer.device),
        name: peer.name.clone(),
        text: file.into(),
        flags,
        a: done,
        b: total,
        ..Default::default()
    }
}

/// The receiving side of a send.
async fn receive(sh: Arc<Shared>, mut shook: wire::Shook<TcpStream>, addr: SocketAddr) {
    let link = &mut shook.link;
    // All of the offer is read before a refusal: a socket that closes with data that it did not read resets the
    // connection, and the other side would not see the reason.
    let mut files: Vec<(String, u64)> = Vec::new();
    let mut tid = None;
    loop {
        match link.recv().await {
            Ok(Msg::Offer { tid: t, more, files: list }) if tid.is_none() || tid == Some(t) => {
                tid = Some(t);
                files.extend(list);
                if files.len() > wire::MAX_FILES {
                    let _ = link.send(&Msg::Error { text: too_many() }).await;
                    return sh.log(addr, "send refused: too many files");
                }
                if !more {
                    break;
                }
            }
            _ => return,
        }
    }
    let tid = tid.unwrap_or_default();
    let Some(peer) = sh.book.lock().unwrap().by_key(&shook.remote_key).cloned() else {
        let _ = link.send(&Msg::Error { text: "Pair with this computer first.".into() }).await;
        return sh.log(addr, "send refused: not paired");
    };
    let mut names = std::collections::HashSet::new();
    if files.iter().any(|(n, _)| wire::safe_path(n).is_none() || !names.insert(n.to_lowercase())) {
        let _ = link.send(&Msg::Error { text: "A file name is not valid on Windows.".into() }).await;
        return sh.log(addr, "send refused: a bad file name");
    }
    let id = sh.id();
    let total = files.iter().fold(0u64, |n, f| n.saturating_add(f.1));
    let count = files.iter().filter(|f| !f.0.ends_with('/')).count();
    let (first_top, first_folder) = {
        let (parts, folder) = wire::safe_path(&files[0].0).unwrap_or_default();
        (parts.first().map(|s| s.to_string()).unwrap_or_default(), folder || parts.len() > 1)
    };
    let tops: std::collections::HashSet<&str> = files.iter().filter_map(|f| f.0.split('/').next()).collect();
    let rx = sh.wait_for(id);
    let (stop, stopped) = futures::future::AbortHandle::new_pair();
    sh.transfers.lock().unwrap().insert(id, Transfer { stop, done: transfer_done(id, &peer, 0) });
    let _entry = Receiving(sh.clone(), id);
    sh.emit(NetEvent {
        kind: proto::EV_OFFER,
        id,
        device: dev_hex(&peer.device),
        name: peer.name.clone(),
        text: first_top,
        extra: if first_folder { "folder".into() } else { String::new() },
        flags: tops.len() as u32,
        a: total,
        b: count as u64,
    });
    // The sender says nothing before our answer: a message or the end of the connection is a stop.
    let answer = tokio::select! {
        r = rx => Ok(matches!(r, Ok(true))),
        m = link.recv_within(ANSWER_WAIT) => Err(match m {
            Err(LinkError::Timeout) => "There was no answer in time.",
            _ => "The other computer canceled it.",
        }),
    };
    sh.waits.lock().unwrap().remove(&id);
    let result = match answer {
        Ok(true) => {
            let run = receive_files(&sh, id, &peer, link, tid, &files);
            // Canceled: the app knows it already.
            let Ok(r) = futures::future::Abortable::new(run, stopped).await else { return };
            r
        }
        Ok(false) => {
            // The app knows its own no.
            sh.transfers.lock().unwrap().remove(&id);
            let _ = link.send(&Msg::Decline).await;
            return;
        }
        Err(text) => {
            let _ = link.send(&Msg::Decline).await;
            Err(text.to_string())
        }
    };
    let (ok, text) = match result {
        Ok(dir) => (true, dir.to_string_lossy().into_owned()),
        Err(t) => (false, t),
    };
    sh.log(addr, &format!("received {} files: {}", files.len(), if ok { "ok" } else { &text }));
    let t = sh.transfers.lock().unwrap().remove(&id);
    if let Some(t) = t {
        sh.emit(NetEvent { text, flags: if ok { proto::PF_OK } else { 0 }, ..t.done });
    }
}

/// The name of a file that is not complete. A file system takes 255 characters (Linux: bytes), so a long name is cut,
/// and a part of its hash keeps it different from the others.
pub(crate) fn part_name(name: &str, tag: &str) -> String {
    let tail = format!(".{tag}.conqpart");
    if name.len() + tail.len() <= 255 {
        return format!("{name}{tail}");
    }
    let mut n = name.len().min(200);
    while !name.is_char_boundary(n) {
        n -= 1;
    }
    format!("{}~{}{tail}", &name[..n], hex::encode(&Sha256::digest(name.as_bytes())[..4]))
}

fn part_path(dir: &Path, name: &str, tid: &[u8; 16]) -> PathBuf {
    dir.join(part_name(name, &hex::encode(&tid[..4])))
}

pub(crate) fn free_name_in(dir: &Path, name: &str) -> PathBuf {
    free_name(dir, name)
}

/// A name that is free in dir: "a.txt", then "a (2).txt", "a (3).txt", ... For a folder, "Photos (2)".
fn free_name(dir: &Path, name: &str) -> PathBuf {
    let p = dir.join(name);
    if !p.exists() {
        return p;
    }
    let (stem, ext) = match name.rfind('.') {
        Some(i) if i > 0 => (&name[..i], &name[i..]),
        _ => (name, ""),
    };
    (2..10000).map(|n| dir.join(format!("{stem} ({n}){ext}"))).find(|p| !p.exists()).unwrap_or(p)
}

fn free_folder(dir: &Path, name: &str) -> String {
    let p = dir.join(name);
    if !p.exists() {
        return name.to_string();
    }
    (2..10000).map(|n| format!("{name} ({n})")).find(|n| !dir.join(n).exists()).unwrap_or_else(|| name.to_string())
}

/// What a receiver keeps about a transfer that is not complete, in <net folder>\transfers\<id>.txt: the folder that
/// each top folder of the send goes to ("top\t<name>\t<folder>"), and each file that arrived ("done\t<index>\t<name>",
/// with the name that it got; an older version wrote no name). The next try of the same transfer continues from it.
/// The file goes when the transfer is complete.
struct Record {
    path: PathBuf,
    tops: HashMap<String, String>,
    done: HashMap<usize, String>,
}

impl Record {
    fn load(dir: &Path, tid: &[u8; 16]) -> Record {
        let path = dir.join("transfers").join(format!("{}.txt", hex::encode(tid)));
        let mut r = Record { path, tops: HashMap::new(), done: Default::default() };
        if let Ok(text) = std::fs::read_to_string(&r.path) {
            for line in text.lines() {
                let f: Vec<&str> = line.split('\t').collect();
                match f.as_slice() {
                    ["top", a, b] if wire::safe_name(a).is_some() && wire::safe_name(b).is_some() => {
                        r.tops.insert(a.to_string(), b.to_string());
                    }
                    ["done", i, rest @ ..] => {
                        if let Ok(i) = i.parse() {
                            r.done.insert(i, rest.first().copied().unwrap_or("").to_string());
                        }
                    }
                    _ => {}
                }
            }
        }
        r
    }

    fn add(&self, line: &str) {
        use std::io::Write;
        if let Some(parent) = self.path.parent() {
            let _ = std::fs::create_dir_all(parent);
        }
        if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(&self.path) {
            let _ = writeln!(f, "{line}");
        }
    }
}

async fn receive_files(
    sh: &Shared,
    id: u32,
    peer: &Peer,
    link: &mut wire::Link<TcpStream>,
    tid: [u8; 16],
    files: &[(String, u64)],
) -> Result<PathBuf, String> {
    let dir = sh.cfg.receive_dir.clone().or_else(crate::win::downloads_dir).ok_or("Couldn't find the Downloads folder.")?;
    tokio::fs::create_dir_all(&dir).await.map_err(|e| e.to_string())?;
    let mut record = Record::load(&sh.dir, &tid);
    // Where each entry goes: a top folder that is in use gets a free name ("Photos (2)"), the same on each try.
    let mut targets = Vec::with_capacity(files.len());
    for (name, _) in files {
        let (parts, folder) = wire::safe_path(name).ok_or("A file name is not valid on Windows.")?;
        if parts.len() == 1 && !folder {
            targets.push((dir.clone(), parts[0].to_string(), false));
            continue;
        }
        let top = match record.tops.get(parts[0]) {
            Some(t) => t.clone(),
            None => {
                let t = free_folder(&dir, parts[0]);
                record.add(&format!("top\t{}\t{t}", parts[0]));
                record.tops.insert(parts[0].to_string(), t.clone());
                t
            }
        };
        let mut at = dir.join(top);
        let last = if folder { parts.len() } else { parts.len() - 1 };
        for p in &parts[1..last] {
            at.push(p);
        }
        targets.push((at, if folder { String::new() } else { parts[parts.len() - 1].to_string() }, folder));
    }
    // A part from an earlier try of the same transfer continues at its size. A file that arrived is skipped.
    let mut offsets = Vec::with_capacity(files.len());
    for (i, ((_, size), (at, name, folder))) in files.iter().zip(&targets).enumerate() {
        // A file that arrived and is not there now (the user deleted or moved it) comes again. A different size is a different
        // file: it stays, and ours comes again with a free name. The time tells nothing: we do not set the time of the sender.
        let arrived = match record.done.get(&i) {
            Some(n) if n.is_empty() => true,
            Some(n) if wire::safe_name(n).is_some() => tokio::fs::metadata(at.join(n)).await.is_ok_and(|m| m.is_file() && m.len() == *size),
            _ => false,
        };
        if arrived {
            offsets.push(HAVE_ALL);
        } else if *folder {
            offsets.push(0);
        } else {
            let have = tokio::fs::metadata(part_path(at, name, &tid)).await.map(|m| m.len()).unwrap_or(0);
            offsets.push(if have <= *size { have } else { 0 });
        }
    }
    let list: Vec<(u32, u64)> =
        offsets.iter().enumerate().filter(|(_, &o)| o != 0).map(|(i, &o)| (i as u32, o)).collect();
    let batches = list.len().div_ceil(wire::BATCH).max(1);
    for k in 0..batches {
        let part = list.iter().skip(k * wire::BATCH).take(wire::BATCH).copied().collect();
        link.send(&Msg::Accept { more: k + 1 < batches, offsets: part }).await.map_err(link_err)?;
    }
    let total = files.iter().fold(0u64, |n, f| n.saturating_add(f.1));
    let mut done = files.iter().zip(&offsets).fold(0u64, |n, (f, &o)| n.saturating_add(if o == HAVE_ALL { f.1 } else { o }));
    let mut last = Instant::now();
    let mut buf = vec![0u8; wire::CHUNK];
    for (i, (((label, size), &off), (at, name, folder))) in files.iter().zip(&offsets).zip(&targets).enumerate() {
        if off == HAVE_ALL {
            continue;
        }
        tokio::fs::create_dir_all(at).await.map_err(|e| e.to_string())?;
        if *folder {
            // Not in the record: an empty folder costs nothing, and the next try makes it again when it is gone.
            match link.recv().await.map_err(link_err)? {
                Msg::FileEnd { file, .. } if file == i as u32 => {
                    link.send(&Msg::FileResult { file, ok: true }).await.map_err(link_err)?;
                    continue;
                }
                Msg::Error { text } => return Err(text),
                _ => return Err(bad_message()),
            }
        }
        let part = part_path(at, name, &tid);
        let mut f = tokio::fs::OpenOptions::new().create(true).read(true).write(true).truncate(false).open(&part).await.map_err(|e| e.to_string())?;
        f.set_len(off).await.map_err(|e| e.to_string())?;
        let mut hash = Sha256::new();
        let mut left = off;
        while left > 0 {
            let n = f.read(&mut buf[..(left.min(wire::CHUNK as u64) as usize)]).await.map_err(|e| e.to_string())?;
            if n == 0 {
                break;
            }
            hash.update(&buf[..n]);
            left -= n as u64;
        }
        f.seek(std::io::SeekFrom::Start(off)).await.map_err(|e| e.to_string())?;
        let mut have = off;
        // The sender reads its part of the file before it sends the rest.
        let wait = wire::hash_wait(off);
        loop {
            match link.recv_within(wait).await.map_err(link_err)? {
                Msg::Chunk { file, data } if file == i as u32 && have + data.len() as u64 <= *size => {
                    f.write_all(&data).await.map_err(|e| e.to_string())?;
                    hash.update(&data);
                    have += data.len() as u64;
                    done += data.len() as u64;
                    if last.elapsed() > Duration::from_millis(250) {
                        last = Instant::now();
                        sh.emit(progress(id, peer, 0, done, total, label));
                    }
                }
                Msg::FileEnd { file, sha } if file == i as u32 => {
                    f.flush().await.map_err(|e| e.to_string())?;
                    drop(f);
                    let good = have == *size && sha == <[u8; 32]>::from(hash.finalize());
                    if !good {
                        let _ = tokio::fs::remove_file(&part).await;
                        let _ = link.send(&Msg::FileResult { file, ok: false }).await;
                        return Err(format!("\"{label}\" arrived damaged. Ask {} to send it again.", peer.name));
                    }
                    let to = free_name(at, name);
                    tokio::fs::rename(&part, &to).await.map_err(|e| e.to_string())?;
                    let _ = crate::win::mark_of_the_web(&to, &peer.name);
                    record.add(&format!("done\t{i}\t{}", to.file_name().and_then(|n| n.to_str()).unwrap_or("")));
                    link.send(&Msg::FileResult { file, ok: true }).await.map_err(link_err)?;
                    break;
                }
                Msg::Error { text } => return Err(text),
                _ => return Err(bad_message()),
            }
        }
    }
    sh.emit(progress(id, peer, 0, total, total, ""));
    let _ = std::fs::remove_file(&record.path);
    let _ = link.recv().await;
    Ok(dir)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::net::identity::{public_of, random};
    use zeroize::Zeroizing;

    fn me(name: &str) -> Me {
        let key: Secret = Zeroizing::new(random());
        let public = public_of(&key);
        Me { key, public, device: random(), user: name.into(), visibility: identity::VIS_EVERYONE, private_only: false }
    }

    fn tmp(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("conqueror-net-test-{}-{name}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    async fn next(rx: &mut broadcast::Receiver<NetEvent>, kind: u8) -> NetEvent {
        loop {
            let e = tokio::time::timeout(Duration::from_secs(20), rx.recv()).await.expect("an event in time").unwrap();
            if e.kind == kind {
                return e;
            }
        }
    }

    async fn wait_port(sh: &Shared) -> u16 {
        for _ in 0..200 {
            if sh.port() != 0 {
                return sh.port();
            }
            tokio::time::sleep(Duration::from_millis(10)).await;
        }
        panic!("the listener did not start");
    }

    /// Two runtimes on this computer (by address, without discovery): pairing, a send, a send again of the same
    /// files (a new name), a send after the receiver forgot the sender, and a declined offer.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn pair_and_send() {
        let base = tmp("pair");
        let cfg = |d: &str| Config { udp_port: 0, tcp_port: 0, discovery: false, bind: Ipv4Addr::LOCALHOST, receive_dir: Some(base.join(d).join("in")) };
        let (ea, _) = broadcast::channel(256);
        let (eb, _) = broadcast::channel(256);
        let (a_me, b_me) = (me("Ana"), me("Bo"));
        let (a_dev, b_dev, a_pub, b_pub) = (a_me.device, b_me.device, a_me.public, b_me.public);
        std::fs::create_dir_all(base.join("a")).unwrap();
        std::fs::create_dir_all(base.join("b")).unwrap();
        let ra = Runtime::start(a_me, base.join("a"), cfg("a"), ea.clone());
        let rb = Runtime::start(b_me, base.join("b"), cfg("b"), eb.clone());
        let (pa, pb) = (wait_port(&ra.shared).await, wait_port(&rb.shared).await);
        ra.shared.add_address(b_dev, b_pub, "Bo", SocketAddr::from((Ipv4Addr::LOCALHOST, pb)));
        rb.shared.add_address(a_dev, a_pub, "Ana", SocketAddr::from((Ipv4Addr::LOCALHOST, pa)));
        let (mut xa, mut xb) = (ea.subscribe(), eb.subscribe());

        // Not paired: a send is refused at once.
        assert!(start_send(&ra.shared, b_dev, &["x".into()]).is_err());

        start_pair(&ra.shared, b_dev).unwrap();
        let ca = next(&mut xa, proto::EV_PAIR_CODE).await;
        let cb = next(&mut xb, proto::EV_PAIR_CODE).await;
        assert_eq!(ca.text, cb.text);
        assert_eq!(ca.flags & proto::PF_MINE, proto::PF_MINE);
        assert_eq!(cb.name, "Ana");
        assert_eq!(cb.extra, identity::fingerprint(&a_pub));
        assert!(ra.shared.answer(ca.id, true));
        assert!(rb.shared.answer(cb.id, true));
        assert_ne!(next(&mut xa, proto::EV_PAIR_DONE).await.flags & proto::PF_OK, 0);
        assert_ne!(next(&mut xb, proto::EV_PAIR_DONE).await.flags & proto::PF_OK, 0);
        assert!(Book::load(&base.join("a").join("peers.txt")).by_key(&b_pub).is_some());

        // A send of two files, one of them larger than a chunk.
        let src = base.join("src");
        std::fs::create_dir_all(&src).unwrap();
        let big: Vec<u8> = (0..200_000u32).map(|i| (i * 7) as u8).collect();
        std::fs::write(src.join("big.bin"), &big).unwrap();
        std::fs::write(src.join("ä.txt"), b"hello").unwrap();
        let paths = vec![src.join("big.bin").to_string_lossy().into_owned(), src.join("ä.txt").to_string_lossy().into_owned()];
        let id = start_send(&ra.shared, b_dev, &paths).unwrap();
        let offer = next(&mut xb, proto::EV_OFFER).await;
        assert_eq!((offer.a, offer.b, offer.name.as_str()), (200_005, 2, "Ana"));
        assert!(rb.shared.answer(offer.id, true));
        let d = next(&mut xa, proto::EV_TRANSFER_DONE).await;
        assert_eq!(d.id, id);
        assert_ne!(d.flags & proto::PF_OK, 0, "{}", d.text);
        assert_ne!(next(&mut xb, proto::EV_TRANSFER_DONE).await.flags & proto::PF_OK, 0);
        let inbox = base.join("b").join("in");
        assert_eq!(std::fs::read(inbox.join("big.bin")).unwrap(), big);
        assert_eq!(std::fs::read(inbox.join("ä.txt")).unwrap(), b"hello");
        assert!(crate::dl::tools::marked(&inbox.join("ä.txt")));

        // A resume: a part of the first file is there from an earlier try.
        let tid = transfer_id(&b_pub, &[Outgoing { path: src.join("big.bin"), name: "big.bin".into(), size: 200_000, folder: false }]);
        std::fs::write(part_path(&inbox, "big.bin", &tid), &big[..70_000]).unwrap();
        start_send(&ra.shared, b_dev, &paths[..1]).unwrap();
        let offer = next(&mut xb, proto::EV_OFFER).await;
        rb.shared.answer(offer.id, true);
        assert_ne!(next(&mut xa, proto::EV_TRANSFER_DONE).await.flags & proto::PF_OK, 0);
        assert_eq!(std::fs::read(inbox.join("big (2).bin")).unwrap(), big);

        // A declined offer.
        start_send(&ra.shared, b_dev, &paths[1..]).unwrap();
        let offer = next(&mut xb, proto::EV_OFFER).await;
        rb.shared.answer(offer.id, false);
        let d = next(&mut xa, proto::EV_TRANSFER_DONE).await;
        assert_eq!(d.flags & proto::PF_OK, 0);
        assert!(d.text.contains("declined"));

        // A folder: a subfolder, an empty folder and more files than one batch of the offer. "Photos" is in use in
        // the inbox, so the files go to "Photos (2)".
        let photos = src.join("Photos");
        std::fs::create_dir_all(photos.join("Empty")).unwrap();
        std::fs::create_dir_all(photos.join("sub")).unwrap();
        std::fs::create_dir_all(photos.join("many")).unwrap();
        std::fs::write(photos.join("a.txt"), b"a").unwrap();
        std::fs::write(photos.join("sub").join("b.bin"), &big[..100_000]).unwrap();
        for i in 0..100 {
            std::fs::write(photos.join("many").join(format!("f{i:03}.txt")), format!("{i}")).unwrap();
        }
        std::fs::create_dir_all(inbox.join("Photos")).unwrap();
        let fp = vec![photos.to_string_lossy().into_owned()];
        start_send(&ra.shared, b_dev, &fp).unwrap();
        let offer = next(&mut xb, proto::EV_OFFER).await;
        assert_eq!((offer.text.as_str(), offer.extra.as_str(), offer.flags, offer.b), ("Photos", "folder", 1, 102));
        rb.shared.answer(offer.id, true);
        let d = next(&mut xa, proto::EV_TRANSFER_DONE).await;
        assert_ne!(d.flags & proto::PF_OK, 0, "{}", d.text);
        let got = inbox.join("Photos (2)");
        assert_eq!(std::fs::read(got.join("a.txt")).unwrap(), b"a");
        assert_eq!(std::fs::read(got.join("sub").join("b.bin")).unwrap(), &big[..100_000]);
        assert_eq!(std::fs::read_to_string(got.join("many").join("f099.txt")).unwrap(), "99");
        assert!(got.join("Empty").is_dir());
        // Bo removes the record after his last answer, so Ana can be done before that.
        let record = || base.join("b").join("transfers").read_dir().map(|mut d| d.next().is_some()).unwrap_or(false);
        for _ in 0..100 {
            if !record() {
                break;
            }
            tokio::time::sleep(Duration::from_millis(50)).await;
        }
        assert!(!record());

        // The same folder after a break: the record names the folder and the file that arrived (index 1, a.txt).
        let tid = transfer_id(&b_pub, &collect(&fp).unwrap());
        std::fs::create_dir_all(base.join("b").join("transfers")).unwrap();
        std::fs::write(base.join("b").join("transfers").join(format!("{}.txt", hex::encode(tid))), "top\tPhotos\tPhotos (5)\ndone\t1\n").unwrap();
        start_send(&ra.shared, b_dev, &fp).unwrap();
        let offer = next(&mut xb, proto::EV_OFFER).await;
        rb.shared.answer(offer.id, true);
        assert_ne!(next(&mut xa, proto::EV_TRANSFER_DONE).await.flags & proto::PF_OK, 0);
        let got = inbox.join("Photos (5)");
        assert!(!got.join("a.txt").exists());
        assert!(got.join("sub").join("b.bin").exists());
        assert!(!inbox.join("Photos (3)").exists());

        // The record names a file that the user deleted after the break: it comes again. "sub/b.bin" is there: it does not.
        std::fs::remove_dir_all(&got).unwrap();
        std::fs::create_dir_all(got.join("sub")).unwrap();
        let kept = vec![7u8; 100_000];
        std::fs::write(got.join("sub").join("b.bin"), &kept).unwrap();
        let last = collect(&fp).unwrap().iter().position(|f| f.name == "Photos/sub/b.bin").unwrap();
        std::fs::write(
            base.join("b").join("transfers").join(format!("{}.txt", hex::encode(tid))),
            format!("top\tPhotos\tPhotos (5)\ndone\t1\ta.txt\ndone\t{last}\tb.bin\n"),
        )
        .unwrap();
        start_send(&ra.shared, b_dev, &fp).unwrap();
        let offer = next(&mut xb, proto::EV_OFFER).await;
        rb.shared.answer(offer.id, true);
        assert_ne!(next(&mut xa, proto::EV_TRANSFER_DONE).await.flags & proto::PF_OK, 0);
        assert_eq!(std::fs::read(got.join("a.txt")).unwrap(), b"a");
        assert_eq!(std::fs::read(got.join("sub").join("b.bin")).unwrap(), kept);
        assert!(!got.join("sub").join("b (2).bin").exists());
        assert!(got.join("Empty").is_dir());

        // A file of the user has the name of the file that arrived, with a different size: both are there after the resume.
        std::fs::write(got.join("a.txt"), b"mine").unwrap();
        std::fs::write(
            base.join("b").join("transfers").join(format!("{}.txt", hex::encode(tid))),
            "top\tPhotos\tPhotos (5)\ndone\t1\ta.txt\n",
        )
        .unwrap();
        start_send(&ra.shared, b_dev, &fp).unwrap();
        let offer = next(&mut xb, proto::EV_OFFER).await;
        rb.shared.answer(offer.id, true);
        assert_ne!(next(&mut xa, proto::EV_TRANSFER_DONE).await.flags & proto::PF_OK, 0);
        assert_eq!(std::fs::read(got.join("a.txt")).unwrap(), b"mine");
        assert_eq!(std::fs::read(got.join("a (2).txt")).unwrap(), b"a");

        // A long name: the name of the part has room for it.
        let long = format!("{}.txt", "n".repeat(240));
        std::fs::write(src.join(&long), b"long").unwrap();
        start_send(&ra.shared, b_dev, &[src.join(&long).to_string_lossy().into_owned()]).unwrap();
        let offer = next(&mut xb, proto::EV_OFFER).await;
        rb.shared.answer(offer.id, true);
        let d = next(&mut xa, proto::EV_TRANSFER_DONE).await;
        assert_ne!(d.flags & proto::PF_OK, 0, "{}", d.text);
        assert_eq!(std::fs::read(inbox.join(&long)).unwrap(), b"long");

        // The sender cancels before the answer: both apps get the end, with the computer.
        while xb.try_recv().is_ok() {}
        let id = start_send(&ra.shared, b_dev, &paths[1..]).unwrap();
        let offer = next(&mut xb, proto::EV_OFFER).await;
        assert!(ra.shared.cancel_transfer(id));
        let d = next(&mut xa, proto::EV_TRANSFER_DONE).await;
        assert_eq!((d.id, d.device.as_str(), d.name.as_str(), d.flags), (id, &*dev_hex(&b_dev), "Bo", proto::PF_MINE));
        let d = next(&mut xb, proto::EV_TRANSFER_DONE).await;
        assert_eq!((d.id, d.device.as_str(), d.flags), (offer.id, &*dev_hex(&a_dev), 0), "{}", d.text);
        assert!(!rb.shared.answer(offer.id, true));

        // The receiver forgets the sender: the send is refused.
        assert!(rb.shared.forget(&a_dev));
        start_send(&ra.shared, b_dev, &paths[1..]).unwrap();
        let d = next(&mut xa, proto::EV_TRANSFER_DONE).await;
        assert!(d.text.contains("Pair"), "{}", d.text);

        // A pairing that the other user refuses.
        start_pair(&ra.shared, b_dev).unwrap();
        let ca = next(&mut xa, proto::EV_PAIR_CODE).await;
        let cb = next(&mut xb, proto::EV_PAIR_CODE).await;
        ra.shared.answer(ca.id, true);
        rb.shared.answer(cb.id, false);
        assert_eq!(next(&mut xa, proto::EV_PAIR_DONE).await.flags & proto::PF_OK, 0);
        drop((ra, rb));
        let _ = std::fs::remove_dir_all(&base);
    }

    /// A lock and an unlock: the old runtime stops its listener and its sessions, so the new one gets the same port. A
    /// transfer that waits has an end for the app.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn stop_closes_the_port_and_the_sessions() {
        let base = tmp("stop");
        let free = std::net::TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap().local_addr().unwrap().port();
        let cfg = |p: u16| Config { udp_port: 0, tcp_port: p, discovery: false, bind: Ipv4Addr::LOCALHOST, receive_dir: Some(base.join("in")) };
        for d in ["a", "b"] {
            std::fs::create_dir_all(base.join(d)).unwrap();
        }
        let (ea, _) = broadcast::channel(64);
        let (eb, _) = broadcast::channel(64);
        let (a_me, b_me) = (me("Ana"), me("Bo"));
        let (a_dev, b_dev, a_pub, b_pub) = (a_me.device, b_me.device, a_me.public, b_me.public);
        let b_again = Me { key: b_me.key.clone(), public: b_pub, device: b_dev, user: "Bo".into(), visibility: b_me.visibility, private_only: false };
        let ra = Runtime::start(a_me, base.join("a"), cfg(0), ea.clone());
        let rb = Runtime::start(b_me, base.join("b"), cfg(free), eb.clone());
        assert_eq!(wait_port(&rb.shared).await, free);
        ra.shared.add_address(b_dev, b_pub, "Bo", SocketAddr::from((Ipv4Addr::LOCALHOST, free)));
        ra.shared.book.lock().unwrap().upsert(Peer { device: b_dev, public: b_pub, name: "Bo".into(), since: 1, ..Default::default() });
        rb.shared.book.lock().unwrap().upsert(Peer { device: a_dev, public: a_pub, name: "Ana".into(), since: 1, ..Default::default() });
        let (mut xa, mut xb) = (ea.subscribe(), eb.subscribe());
        std::fs::write(base.join("f.txt"), b"x").unwrap();
        start_send(&ra.shared, b_dev, &[base.join("f.txt").to_string_lossy().into_owned()]).unwrap();
        let offer = next(&mut xb, proto::EV_OFFER).await;
        drop(rb);
        assert_eq!(next(&mut xb, proto::EV_TRANSFER_DONE).await.id, offer.id);
        assert_eq!(next(&mut xa, proto::EV_TRANSFER_DONE).await.flags & proto::PF_OK, 0);
        let rb = Runtime::start(b_again, base.join("b"), cfg(free), eb.clone());
        assert_eq!(wait_port(&rb.shared).await, free);
        // A pairing that waits for the other user (Ana) and for this user (Bo) has an end for both apps too.
        start_pair(&ra.shared, b_dev).unwrap();
        let ca = next(&mut xa, proto::EV_PAIR_CODE).await;
        let cb = next(&mut xb, proto::EV_PAIR_CODE).await;
        assert!(ra.shared.answer(ca.id, true));
        drop(ra);
        let d = next(&mut xa, proto::EV_PAIR_DONE).await;
        assert_eq!((d.id, d.flags & proto::PF_OK), (ca.id, 0));
        drop(rb);
        let d = next(&mut xb, proto::EV_PAIR_DONE).await;
        assert_eq!((d.id, d.flags & proto::PF_OK), (cb.id, 0));
        let mut open = true;
        for _ in 0..100 {
            open = TcpStream::connect((Ipv4Addr::LOCALHOST, free)).await.is_ok();
            if !open {
                break;
            }
            tokio::time::sleep(Duration::from_millis(20)).await;
        }
        assert!(!open, "the listener runs after the stop");
        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn two_top_items_with_one_name() {
        let base = tmp("tops");
        for d in ["x", "y"] {
            std::fs::create_dir_all(base.join(d).join("Photos")).unwrap();
            std::fs::write(base.join(d).join("Photos").join(format!("{d}.txt")), d).unwrap();
        }
        let p = |d: &str| base.join(d).join("Photos").to_string_lossy().into_owned();
        assert!(collect(&[p("x")]).is_ok());
        assert!(collect(&[p("x"), p("y")]).err().unwrap().contains("Photos"));
        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn part_names() {
        assert_eq!(part_name("a.txt", "00112233"), "a.txt.00112233.conqpart");
        let (a, b) = ("ä".repeat(125), format!("{}x", "ä".repeat(125)));
        let (pa, pb) = (part_name(&a, "00112233"), part_name(&b, "00112233"));
        assert!(pa.len() <= 255 && pb.len() <= 255 && pa != pb, "{pa} {pb}");
        assert!(wire::safe_name(&pa).is_some());
    }

    #[test]
    fn dnssd_records() {
        use crate::win::dnssd::Found;
        let f = |txt: &[(&str, &str)], ip: Option<Ipv4Addr>, port: u16| Found {
            instance: "x".into(),
            ip,
            port,
            txt: txt.iter().map(|(a, b)| (a.to_string(), b.to_string())).collect(),
        };
        let (d, k) = (hex::encode([7u8; 16]), hex::encode([9u8; 32]));
        let ip = Some(Ipv4Addr::new(192, 168, 1, 5));
        let ok = from_dnssd(&f(&[("d", &d), ("k", &k), ("n", "Bo")], ip, 43217)).unwrap();
        assert_eq!((ok.0, ok.1, ok.2.as_str(), ok.3), ([7; 16], [9; 32], "Bo", SocketAddr::from(([192, 168, 1, 5], 43217))));
        assert!(from_dnssd(&f(&[("d", &d), ("k", &k)], None, 43217)).is_none());
        assert!(from_dnssd(&f(&[("d", &d), ("k", &k)], ip, 0)).is_none());
        assert!(from_dnssd(&f(&[("d", "zz"), ("k", &k)], ip, 1)).is_none());
        assert!(from_dnssd(&f(&[("d", &d), ("k", &hex::encode([0u8; 32]))], ip, 1)).is_none());
        assert!(from_dnssd(&f(&[("d", &d), ("k", &k), ("n", "a\u{1}")], ip, 1)).is_none());
    }

    /// A peer that answers with another key than the paired key: the send stops with the key-change warning.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn key_change_stops_a_send() {
        let base = tmp("key");
        let cfg = Config { udp_port: 0, tcp_port: 0, discovery: false, bind: Ipv4Addr::LOCALHOST, receive_dir: Some(base.join("in")) };
        let (ea, _) = broadcast::channel(64);
        let (eb, _) = broadcast::channel(64);
        let (a_me, b_me) = (me("Ana"), me("Bo"));
        let b_dev = b_me.device;
        std::fs::create_dir_all(base.join("a")).unwrap();
        std::fs::create_dir_all(base.join("b")).unwrap();
        // Ana paired with "Bo" at another key.
        let mut book = Book::default();
        book.upsert(Peer { device: b_dev, public: [5; 32], name: "Bo".into(), since: 1, ..Default::default() });
        book.save(&base.join("a").join("peers.txt")).unwrap();
        let ra = Runtime::start(a_me, base.join("a"), cfg.clone(), ea.clone());
        let rb = Runtime::start(b_me, base.join("b"), cfg, eb);
        let pb = wait_port(&rb.shared).await;
        let mut xa = ea.subscribe();
        ra.shared.add_address(b_dev, rb.shared.me.public, "Bo", SocketAddr::from((Ipv4Addr::LOCALHOST, pb)));
        let e = next(&mut xa, proto::EV_PEER).await;
        assert_ne!(e.flags & proto::PF_KEY_CHANGED, 0);
        std::fs::write(base.join("f.txt"), b"x").unwrap();
        start_send(&ra.shared, b_dev, &[base.join("f.txt").to_string_lossy().into_owned()]).unwrap();
        let d = next(&mut xa, proto::EV_TRANSFER_DONE).await;
        assert!(d.text.contains("key"), "{}", d.text);
        drop((ra, rb));
        let _ = std::fs::remove_dir_all(&base);
    }
    async fn http(port: u16, req: &str) -> (String, Vec<u8>) {
        use tokio::io::{AsyncReadExt, AsyncWriteExt};
        // The listener can start late on a busy computer.
        let mut tries = 0;
        let mut s = loop {
            match TcpStream::connect((Ipv4Addr::LOCALHOST, port)).await {
                Ok(s) => break s,
                Err(e) => assert!(tries < 100, "{e}"),
            }
            tries += 1;
            tokio::time::sleep(Duration::from_millis(50)).await;
        };
        s.write_all(req.as_bytes()).await.unwrap();
        let mut all = Vec::new();
        s.read_to_end(&mut all).await.unwrap();
        let at = all.windows(4).position(|w| w == b"\r\n\r\n").unwrap_or_else(|| panic!("no answer to {req}")) + 4;
        (String::from_utf8_lossy(&all[..at]).into_owned(), all[at..].to_vec())
    }

    /// Shares, a guest code, watch progress, commands, the stream server and a computer added by address, between
    /// three runtimes on this computer.
    #[tokio::test(flavor = "multi_thread", worker_threads = 4)]
    async fn shares_and_sync() {
        use super::super::{files, shares, sync};
        let base = tmp("shares");
        let cfg = |d: &str| Config { udp_port: 0, tcp_port: 0, discovery: false, bind: Ipv4Addr::LOCALHOST, receive_dir: Some(base.join(d).join("in")) };
        let (ea, _) = broadcast::channel(256);
        let (eb, _) = broadcast::channel(256);
        let (ec, _) = broadcast::channel(256);
        let (a_me, b_me, c_me) = (me("Ana"), me("Bo"), me("Cy"));
        let (a_dev, b_dev, a_pub, b_pub) = (a_me.device, b_me.device, a_me.public, b_me.public);
        for d in ["a", "b", "c"] {
            std::fs::create_dir_all(base.join(d)).unwrap();
        }
        let ra = Runtime::start(a_me, base.join("a"), cfg("a"), ea.clone());
        let rb = Runtime::start(b_me, base.join("b"), cfg("b"), eb.clone());
        let rc = Runtime::start(c_me, base.join("c"), cfg("c"), ec.clone());
        let pa = wait_port(&ra.shared).await;
        let pb = wait_port(&rb.shared).await;
        wait_port(&rc.shared).await;
        ra.shared.add_address(b_dev, b_pub, "Bo", SocketAddr::from((Ipv4Addr::LOCALHOST, pb)));
        rb.shared.add_address(a_dev, a_pub, "Ana", SocketAddr::from((Ipv4Addr::LOCALHOST, pa)));
        ra.shared.book.lock().unwrap().upsert(Peer { device: b_dev, public: b_pub, name: "Bo".into(), since: 1, ..Default::default() });
        rb.shared.book.lock().unwrap().upsert(Peer { device: a_dev, public: a_pub, name: "Ana".into(), since: 1, ..Default::default() });
        let (mut xb, mut xc) = (eb.subscribe(), ec.subscribe());

        // Ana shares a folder; Bo can read it.
        let root = base.join("share");
        std::fs::create_dir_all(root.join("sub")).unwrap();
        let big: Vec<u8> = (0..300_000u32).map(|i| (i * 13) as u8).collect();
        std::fs::write(root.join("big.bin"), &big).unwrap();
        std::fs::write(root.join("sub").join("ä.txt"), b"hi").unwrap();
        std::fs::write(base.join("secret.txt"), b"no").unwrap();
        {
            let mut b = ra.shared.shares.lock().unwrap();
            b.set("Pub", &root.to_string_lossy()).unwrap();
            b.set("Hidden", &base.to_string_lossy()).unwrap();
            b.allow("Pub", &shares::who_device(&b_dev), "Bo", shares::PERM_READ).unwrap();
        }
        let peer = files::open(rb.shared.clone(), a_dev);
        let top = peer.list("/").await.unwrap();
        assert_eq!(top.len(), 1, "only the shares that Bo can use");
        assert_eq!((top[0].name.as_str(), top[0].flags & proto::F_READONLY), ("Pub", proto::F_READONLY));
        let names: Vec<String> = peer.list("/Pub").await.unwrap().into_iter().map(|e| e.name).collect();
        assert_eq!(names, vec!["big.bin", "sub"]);
        assert_eq!(peer.stat("/Pub/big.bin").await.unwrap().size, 300_000);
        let mut got = Vec::new();
        tokio::io::AsyncReadExt::read_to_end(&mut peer.open_read("/Pub/big.bin", 100_000).await.unwrap(), &mut got).await.unwrap();
        assert_eq!(got, big[100_000..]);
        assert_eq!(peer.list("/Hidden").await.unwrap_err().code, proto::E_NOT_FOUND);
        assert!(peer.list("/Pub/../Hidden").await.is_err());
        assert!(peer.stat("/Pub/..").await.is_err());
        std::fs::write(base.join("up.txt"), b"uploaded").unwrap();
        assert_eq!(peer.put("/Pub/up.txt", &base.join("up.txt"), 8).await.unwrap_err().code, proto::E_DENIED);

        // A junction in the share to a folder outside of it is refused.
        let j = root.join("out");
        #[cfg(windows)]
        let made = std::process::Command::new("cmd").args(["/c", "mklink", "/J"]).arg(&j).arg(base.join("b")).output().map(|o| o.status.success()).unwrap_or(false);
        #[cfg(unix)]
        let made = std::os::unix::fs::symlink(base.join("b"), &j).is_ok();
        eprintln!("junction test: {}", if made { "run" } else { "skipped (mklink failed)" });
        if made {
            let e = peer.list("/Pub/out").await.unwrap_err();
            assert_eq!(e.code, proto::E_DENIED, "{}", e.message);
        }

        // Write permission: put, mkdir, rename, delete.
        ra.shared.shares.lock().unwrap().allow("Pub", &shares::who_device(&b_dev), "Bo", shares::PERM_WRITE).unwrap();
        peer.put("/Pub/up.txt", &base.join("up.txt"), 8).await.unwrap();
        assert_eq!(std::fs::read(root.join("up.txt")).unwrap(), b"uploaded");
        assert!(crate::dl::tools::marked(&root.join("up.txt")));
        peer.mkdir("/Pub/new").await.unwrap();
        peer.rename("/Pub/up.txt", "/Pub/new/up2.txt").await.unwrap();
        assert!(root.join("new").join("up2.txt").exists());
        peer.remove_tree("/Pub/new").await.unwrap().unwrap();
        assert!(!root.join("new").exists());
        assert!(peer.remove("/Pub", true).await.is_err());

        // Windows reads "/..." as the share itself and "/big.bin." as "/big.bin".
        #[cfg(windows)]
        {
            assert!(peer.remove_tree("/Pub/...").await.unwrap().is_err());
            assert!(peer.remove("/Pub/big.bin.", false).await.is_err());
            assert!(peer.put("/Pub/nul", &base.join("up.txt"), 8).await.is_err());
        }
        assert!(root.join("big.bin").exists() && root.join("sub").exists());

        // A request that is canceled: its answer is not the answer of the next request.
        for ms in 0..20 {
            let _ = tokio::time::timeout(Duration::from_micros(ms * 50), peer.list("/Pub")).await;
            let sub: Vec<String> = peer.list("/Pub/sub").await.unwrap().into_iter().map(|e| e.name).collect();
            assert_eq!(sub, vec!["ä.txt"]);
        }

        // An open tab: no answer after a lock, also on the session that it keeps, and answers again after the unlock.
        let now = Arc::new(Mutex::new(Some(rb.shared.clone())));
        let n = now.clone();
        let locked = || crate::backend::RError::new(proto::E_LOCKED, "locked");
        let tab = files::PeerFs::new(Box::new(move || n.lock().unwrap().clone().ok_or_else(locked)), a_dev);
        use crate::backend::Backend;
        assert!(tab.list("/Pub/sub").await.is_ok());
        now.lock().unwrap().take();
        assert_eq!(tab.list("/Pub/sub").await.unwrap_err().code, proto::E_LOCKED);
        *now.lock().unwrap() = Some(rb.shared.clone());
        assert!(tab.list("/Pub/sub").await.is_ok());
        drop(tab);

        // The stream server gives a range of a peer's file.
        let url = sync::stream_url(&rb.shared, a_dev, "/Pub/big.bin").await.unwrap();
        let rest = url.strip_prefix("http://127.0.0.1:").unwrap();
        let (port, path) = rest.split_once('/').unwrap();
        let (head, body) = http(port.parse().unwrap(), &format!("GET /{path} HTTP/1.1\r\nHost: x\r\nRange: bytes=10-19\r\n\r\n")).await;
        assert!(head.starts_with("HTTP/1.1 206"), "{head}");
        assert!(head.contains("Content-Range: bytes 10-19/300000"), "{head}");
        assert_eq!(body, big[10..20]);
        let (head, _) = http(port.parse().unwrap(), "GET /s/00/x HTTP/1.1\r\n\r\n").await;
        assert!(head.starts_with("HTTP/1.1 404"));

        // Watch progress: refused until Bo turns it on for Ana; then an event on Bo.
        let m = Msg::Progress { key: "film.mkv|1000".into(), pos: 5000, dur: 9000, at: 77 };
        assert!(sync::send_one(&ra.shared, &b_dev, m.clone()).await.is_err());
        rb.shared.book.lock().unwrap().peers[0].opts = super::super::peers::OPT_PROGRESS;
        sync::send_one(&ra.shared, &b_dev, m).await.unwrap();
        let e = next(&mut xb, proto::EV_PROGRESS_SYNC).await;
        assert_eq!((e.text.as_str(), e.a, e.b, e.extra.as_str(), e.name.as_str()), ("film.mkv|1000", 5000, 9000, "77", "Ana"));
        assert!(std::fs::read_to_string(base.join("b").join("progress.txt")).unwrap().contains("film.mkv|1000\t5000"));

        // Commands: only the words of the allowlist.
        rb.shared.book.lock().unwrap().peers[0].opts |= super::super::peers::OPT_COMMANDS;
        rb.shared.book.lock().unwrap().peers[0].allow = "play".into();
        sync::send_one(&ra.shared, &b_dev, Msg::Command { line: ":play over".into() }).await.unwrap();
        assert_eq!(next(&mut xb, proto::EV_COMMAND).await.text, ":play over");
        assert!(sync::send_one(&ra.shared, &b_dev, Msg::Command { line: "delete".into() }).await.unwrap_err().contains("delete"));

        // Notices: nothing goes out until Ana turns them on for Bo, and Bo takes none until Bo turns them on for Ana.
        let done = "Backup \"Photos\" is done";
        let e = sync::send_one(&ra.shared, &b_dev, Msg::Notice { text: done.into() }).await.unwrap_err();
        assert!(e.contains("finished jobs"), "{e}");
        ra.shared.book.lock().unwrap().peers[0].opts |= super::super::peers::OPT_NOTICES;
        rb.shared.book.lock().unwrap().peers[0].opts |= super::super::peers::OPT_NOTICES;
        sync::notice_send(&ra.shared, done.into());
        let e = next(&mut xb, proto::EV_NOTICE).await;
        assert_eq!((e.text.as_str(), e.name.as_str(), e.device.clone()), (done, "Ana", dev_hex(&a_dev)));
        // At most 10 in one minute from one computer: the next one gets an answer and no event.
        for i in 1..sync::NOTICE_MOST {
            sync::send_one(&ra.shared, &b_dev, Msg::Notice { text: format!("number {i}") }).await.unwrap();
            assert_eq!(next(&mut xb, proto::EV_NOTICE).await.text, format!("number {i}"));
        }
        let e = sync::send_one(&ra.shared, &b_dev, Msg::Notice { text: "one more".into() }).await.unwrap_err();
        assert!(e.contains("too many"), "{e}");
        sync::send_one(&ra.shared, &b_dev, Msg::Command { line: ":play after".into() }).await.unwrap();
        loop {
            let e = xb.recv().await.unwrap();
            if e.kind == proto::EV_COMMAND {
                break;
            }
            assert_ne!(e.kind, proto::EV_NOTICE, "a dropped notice has no event");
        }

        // Cy is not paired: Cy adds Ana by address, then joins "Pub" with a guest code.
        let name = probe(&rc.shared, &format!("127.0.0.1:{pa}")).await.unwrap();
        assert_eq!(name, "Ana");
        assert!(files::open(rc.shared.clone(), a_dev).list("/").await.is_err());
        let code = shares::normalize_code(&ra.shared.codes.lock().unwrap().make("Pub", shares::PERM_READ)).unwrap();
        let wrong = format!("{}{}", &code[..3], if &code[3..] == "000000" { "000001" } else { "000000" });
        assert!(files::guest_join(&rc.shared, &a_dev, &wrong).await.is_err());
        assert_eq!(files::guest_join(&rc.shared, &a_dev, &code).await.unwrap(), "Ana");
        let g = next(&mut xc, proto::EV_PEER).await;
        assert_eq!(g.device, dev_hex(&a_dev));
        // The code works one time.
        assert!(files::guest_join(&rc.shared, &a_dev, &code).await.is_err());
        let guest = files::open(rc.shared.clone(), a_dev);
        let top = guest.list("/").await.unwrap();
        assert_eq!((top.len(), top[0].name.as_str(), top[0].flags & proto::F_READONLY), (1, "Pub", proto::F_READONLY));
        assert!(shares::ShareBook::load(&base.join("a").join("shares.txt")).grants.iter().any(|g| g.who.starts_with("key:")));
        assert!(Book::load(&base.join("c").join("hosts.txt")).by_device(&a_dev).is_some());
        // A guest that learns from the confirmation that its code is wrong, and closes: each try counts.
        let code = shares::normalize_code(&ra.shared.codes.lock().unwrap().make("Pub", shares::PERM_READ)).unwrap();
        for _ in 0..3 {
            use spake2::{Ed25519Group, Identity, Password, Spake2};
            assert!(ra.shared.codes.lock().unwrap().find(&code[..3]).is_some());
            let mut link = files::connect(&rc.shared, &a_dev, wire::P_GUEST, false).await.unwrap().link;
            let (_, m) = Spake2::<Ed25519Group>::start_a(&Password::new(b"guess"), &Identity::new(&rc.shared.me.public), &Identity::new(&a_pub));
            link.send(&Msg::Pake { data: [&code.as_bytes()[..3], &m[..]].concat() }).await.unwrap();
            assert!(matches!(link.recv().await.unwrap(), Msg::Pake { .. }));
        }
        assert!(ra.shared.codes.lock().unwrap().find(&code[..3]).is_none());

        // A name can have an IPv6 address first.
        assert_eq!(probe(&rc.shared, &format!("localhost:{pa}")).await.unwrap(), "Ana");

        // Sync from a guest host is refused: it is not paired.
        assert!(sync::send_one(&rc.shared, &a_dev, Msg::Clip { text: "x".into() }).await.is_err());
        assert!(sync::send_one(&rc.shared, &a_dev, Msg::Notice { text: "x".into() }).await.is_err());

        // Ana pairs with the guest and forgets it: the permission of the guest code goes too.
        let (c_dev, c_pub) = (rc.shared.me.device, rc.shared.me.public);
        ra.shared.book.lock().unwrap().upsert(Peer { device: c_dev, public: c_pub, name: "Cy".into(), since: 1, ..Default::default() });
        assert!(ra.shared.forget(&c_dev));
        assert!(guest.list("/").await.is_err());

        if made {
            let _ = std::fs::remove_dir(&j);
        }
        drop((ra, rb, rc));
        let _ = std::fs::remove_dir_all(&base);
    }

    /// A LocalSend app sends two files: prepare-upload, an offer that the user accepts, then the uploads.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn localsend_receive() {
        let base = tmp("localsend");
        let free = std::net::TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap().local_addr().unwrap().port();
        std::env::set_var("CONQUEROR_LOCALSEND_PORT", free.to_string());
        let cfg = Config { udp_port: 0, tcp_port: 0, discovery: false, bind: Ipv4Addr::LOCALHOST, receive_dir: Some(base.join("in")) };
        let (ea, _) = broadcast::channel(64);
        let ra = Runtime::start(me("Ana"), base.clone(), cfg, ea.clone());
        wait_port(&ra.shared).await;
        let mut xa = ea.subscribe();
        ra.shared.set_localsend(true);
        tokio::time::sleep(Duration::from_millis(300)).await;
        let (head, body) = http(free, "GET /api/localsend/v2/info HTTP/1.1\r\n\r\n").await;
        assert!(head.starts_with("HTTP/1.1 200"), "{head}");
        assert!(String::from_utf8_lossy(&body).contains("\"alias\":\"Ana\""));
        let json = r#"{"info":{"alias":"Phone"},"files":{"f1":{"id":"f1","fileName":"a.txt","size":5,"fileType":"text/plain"},"f2":{"id":"f2","fileName":"dir/b.txt","size":3,"fileType":"text/plain"}}}"#;
        let prep = tokio::spawn(http(free, Box::leak(format!("POST /api/localsend/v2/prepare-upload HTTP/1.1\r\nContent-Length: {}\r\n\r\n{json}", json.len()).into_boxed_str())));
        let offer = next(&mut xa, proto::EV_OFFER).await;
        assert_eq!((offer.device.as_str(), offer.name.as_str(), offer.b, offer.a), ("localsend", "Phone (LocalSend, not verified)", 2, 8));
        assert!(ra.shared.answer(offer.id, true));
        let (head, body) = prep.await.unwrap();
        assert!(head.starts_with("HTTP/1.1 200"), "{head}");
        let v: serde_json::Value = serde_json::from_slice(&body).unwrap();
        let sid = v["sessionId"].as_str().unwrap().to_string();
        for (fid, data) in [("f1", "hello"), ("f2", "abc")] {
            let token = v["files"][fid].as_str().unwrap();
            let (head, _) = http(free, &format!("POST /api/localsend/v2/upload?sessionId={sid}&fileId={fid}&token={token} HTTP/1.1\r\nContent-Length: {}\r\n\r\n{data}", data.len())).await;
            assert!(head.starts_with("HTTP/1.1 200"), "{head}");
        }
        assert_ne!(next(&mut xa, proto::EV_TRANSFER_DONE).await.flags & proto::PF_OK, 0);
        assert_eq!(std::fs::read(base.join("in").join("a.txt")).unwrap(), b"hello");
        assert_eq!(std::fs::read(base.join("in").join("dir").join("b.txt")).unwrap(), b"abc");
        // The other device closes before the answer: the offer ends, and the next one is not refused as busy.
        for _ in 0..2 {
            let mut s = TcpStream::connect((Ipv4Addr::LOCALHOST, free)).await.unwrap();
            s.write_all(format!("POST /api/localsend/v2/prepare-upload HTTP/1.1\r\nContent-Length: {}\r\n\r\n{json}", json.len()).as_bytes()).await.unwrap();
            let offer = next(&mut xa, proto::EV_OFFER).await;
            drop(s);
            let d = next(&mut xa, proto::EV_TRANSFER_DONE).await;
            assert_eq!((d.id, d.flags & proto::PF_OK), (offer.id, 0));
            assert!(!ra.shared.answer(offer.id, true));
        }
        // A wrong token is refused.
        let (head, _) = http(free, &format!("POST /api/localsend/v2/upload?sessionId={sid}&fileId=f1&token=x HTTP/1.1\r\nContent-Length: 1\r\n\r\nx")).await;
        assert!(head.starts_with("HTTP/1.1 403"));
        ra.shared.set_localsend(false);
        drop(ra);
        let _ = std::fs::remove_dir_all(&base);
    }
}

