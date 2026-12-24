//! Start over the network (docs/notes/netboot-protocol.md): proxy DHCP, TFTP and HTTP for the rescue system of a
//! rescue image, and one disk image for the PCs that the user approves. The servers listen only on the address that
//! the user chose, answer only its network, write to no file, and stop when this value drops.

pub mod dhcp;
pub mod fat;
pub mod files;
pub mod http;
pub mod tftp;

use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};
use std::net::{Ipv4Addr, SocketAddr, SocketAddrV4};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use sha2::{Digest, Sha256};
use tokio::net::{TcpListener, UdpSocket};
use tokio::task::{JoinHandle, JoinSet};

use files::{key, VFile};

/// The most PCs in the list, and the most transfers of one service.
const MAX_PCS: usize = 64;
const MAX_TRANSFERS: usize = 64;

pub struct Config {
    pub ip: Ipv4Addr,
    pub mask: Ipv4Addr,
    /// 67, 4011, 69 and 0 (a free port) in use; tests take 0 for each.
    pub dhcp_port: u16,
    pub pxe_port: u16,
    pub tftp_port: u16,
    pub http_port: u16,
    pub rescue: PathBuf,
    pub image: Option<PathBuf>,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum State {
    /// The PC asked how to start.
    Start,
    /// A PC with BIOS or an other processor: it gets no answer.
    NotUefi,
    /// It reads the rescue system.
    Load,
    /// It asks for the disk image: the user must enter its code.
    Ask,
    /// The user entered the code.
    Allowed,
    /// It reads the disk image.
    Image,
}

impl State {
    fn word(self) -> &'static str {
        match self {
            State::Start => "start",
            State::NotUefi => "notuefi",
            State::Load => "load",
            State::Ask => "ask",
            State::Allowed => "ok",
            State::Image => "image",
        }
    }
}

struct Pc {
    ip: Option<Ipv4Addr>,
    mac: String,
    state: State,
    sent: u64,
    /// The secret of the PC and the code that it shows.
    token: String,
    code: String,
}

pub struct Shared {
    ip: Ipv4Addr,
    mask: Ipv4Addr,
    files: Vec<(String, VFile)>,
    image: Option<(String, VFile)>,
    pcs: Mutex<Vec<Pc>>,
}

fn random_hex(n: usize) -> Option<String> {
    let mut b = vec![0u8; n];
    getrandom::fill(&mut b).ok()?;
    Some(hex::encode(b))
}

/// Six digits, each value with the same chance.
fn random_code() -> Option<String> {
    loop {
        let mut b = [0u8; 4];
        getrandom::fill(&mut b).ok()?;
        let v = u32::from_le_bytes(b);
        if v < 4_294_000_000 {
            return Some(format!("{:06}", v % 1_000_000));
        }
    }
}

impl Shared {
    /// True for an address of the network that the user chose.
    pub fn near(&self, peer: Ipv4Addr) -> bool {
        u32::from(peer) & u32::from(self.mask) == u32::from(self.ip) & u32::from(self.mask)
    }

    fn file(&self, name: &str) -> Option<VFile> {
        // GRUB reads its menu from the folder that is in its signed program. Each grub.cfg is our menu.
        let name = if name == "grub.cfg" || name.ends_with("/grub.cfg") { "grub.cfg" } else { name };
        self.files.iter().find(|f| f.0 == name).map(|f| f.1.clone())
    }

    fn with_pc<T>(&self, ip: Option<Ipv4Addr>, mac: &str, f: impl FnOnce(&mut Pc) -> T) -> Option<T> {
        let mut pcs = self.pcs.lock().unwrap();
        let at = pcs.iter().position(|p| (!mac.is_empty() && p.mac == mac) || (ip.is_some() && p.ip == ip));
        let at = match at {
            Some(a) => a,
            None => {
                if pcs.len() >= MAX_PCS {
                    // A PC that the user approved stays.
                    let old = pcs.iter().position(|p| !matches!(p.state, State::Allowed | State::Image))?;
                    pcs.remove(old);
                }
                pcs.push(Pc { ip, mac: mac.to_string(), state: State::Start, sent: 0, token: String::new(), code: String::new() });
                pcs.len() - 1
            }
        };
        let p = &mut pcs[at];
        // Only a PC that asked for no disk image gets a new address here: a packet with its MAC proves nothing.
        if ip.is_some() && matches!(p.state, State::Start | State::NotUefi | State::Load) {
            p.ip = ip;
        }
        Some(f(p))
    }

    fn saw(&self, a: &dhcp::Ask, state: State) {
        // The address joins this row to the transfers of the same PC.
        let ip = Some(a.ciaddr).filter(|i| !i.is_unspecified()).or(a.wanted).filter(|i| self.near(*i));
        self.with_pc(ip, &a.mac_text(), |p| {
            if matches!(p.state, State::Start | State::NotUefi | State::Load) {
                p.state = state;
                p.sent = 0;
            }
        });
    }

    pub fn sent(&self, peer: Ipv4Addr, n: u64, image: bool) {
        self.with_pc(Some(peer), "", |p| {
            if image {
                if p.state == State::Allowed {
                    p.state = State::Image;
                    p.sent = 0;
                }
            } else if p.state == State::Start {
                p.state = State::Load;
            }
            p.sent = p.sent.saturating_add(n);
        });
    }

    /// "token\ncode\nname\nsize\n" for a PC that wants the disk image. A new question gives a new code.
    fn ask(&self, peer: Ipv4Addr) -> Option<String> {
        let (name, file) = self.image.as_ref()?;
        let token = random_hex(16)?;
        let mut code = random_code()?;
        while self.pcs.lock().unwrap().iter().any(|p| p.code == code) {
            code = random_code()?;
        }
        // The PC can be in the list a second time, by its MAC: each old approval of this address ends.
        self.pcs.lock().unwrap().retain(|p| p.ip != Some(peer) || p.token.is_empty());
        self.with_pc(Some(peer), "", |p| {
            p.state = State::Ask;
            p.sent = 0;
            p.token = token.clone();
            p.code = code.clone();
        })?;
        Some(format!("{token}\n{code}\n{name}\n{}\n", file.size()))
    }

    fn allowed(p: &Pc) -> bool {
        matches!(p.state, State::Allowed | State::Image)
    }

    fn state_of(&self, peer: Ipv4Addr, token: &str) -> String {
        let pcs = self.pcs.lock().unwrap();
        match pcs.iter().find(|p| p.ip == Some(peer) && !token.is_empty() && p.token == token) {
            Some(p) if Self::allowed(p) => "yes\n".into(),
            Some(_) => "wait\n".into(),
            None => "no\n".into(),
        }
    }

    /// The image, only for the approved token from the address that asked.
    fn image_for(&self, peer: Ipv4Addr, token: &str) -> Option<(String, VFile)> {
        let pcs = self.pcs.lock().unwrap();
        pcs.iter().find(|p| p.ip == Some(peer) && !token.is_empty() && p.token == token && Self::allowed(p))?;
        self.image.clone()
    }

    /// The user entered a code. False: no PC shows it.
    pub fn allow(&self, code: &str) -> bool {
        let code: String = code.chars().filter(|c| !c.is_whitespace()).collect();
        let mut pcs = self.pcs.lock().unwrap();
        match pcs.iter_mut().find(|p| p.state == State::Ask && !code.is_empty() && p.code == code) {
            Some(p) => {
                p.state = State::Allowed;
                true
            }
            None => false,
        }
    }

    /// "pc\t<address>\t<MAC>\t<state>\t<bytes>" for each PC.
    fn list(&self) -> String {
        let pcs = self.pcs.lock().unwrap();
        pcs.iter()
            .map(|p| format!("pc\t{}\t{}\t{}\t{}\n", p.ip.map(|i| i.to_string()).unwrap_or_default(), p.mac, p.state.word(), p.sent))
            .collect()
    }
}

/// The files of the rescue system in the image: the name on the network and the path in its EFI partition.
const FILES: [(&str, &str); 6] = [
    ("bootx64.efi", "EFI/BOOT/BOOTX64.EFI"),
    // The GRUB of Debian for a start over the network, also signed. Shim asks for "grubx64.efi".
    ("grubx64.efi", "netboot/grubnetx64.efi"),
    ("mmx64.efi", "EFI/BOOT/mmx64.efi"),
    ("live/vmlinuz", "live/vmlinuz"),
    ("live/initrd.img", "live/initrd.img"),
    ("live/filesystem.squashfs", "live/filesystem.squashfs"),
];

/// The hash of a file of the image, so the PC can see a damaged transfer.
fn hash(path: &Path, ranges: &[(u64, u64)]) -> io::Result<String> {
    let mut f = File::open(path)?;
    let mut h = Sha256::new();
    let mut buf = vec![0u8; 1 << 20];
    for &(at, len) in ranges {
        f.seek(SeekFrom::Start(at))?;
        let mut left = len;
        while left > 0 {
            let n = left.min(buf.len() as u64) as usize;
            f.read_exact(&mut buf[..n])?;
            h.update(&buf[..n]);
            left -= n as u64;
        }
    }
    Ok(hex::encode(h.finalize()))
}

fn menu(url: &str, sha: &str, image: bool) -> String {
    let image = if image { " cqr.image=yes" } else { "" };
    format!(
        "set default=0\nset timeout=5\ninsmod all_video\nset gfxpayload=keep\n\
         set base=\"boot=rescue-net ip=dhcp cqr.fetch={url} cqr.sha256={sha}{image} quiet loglevel=3 noresume raid=noautodetect systemd.gpt_auto=0 systemd.swap=0 systemd.hostname=conqueror-rescue\"\n\
         menuentry \"Conqueror rescue system (from the network)\" {{\n    linux /live/vmlinuz $base\n    initrd /live/initrd.img\n}}\n\
         menuentry \"Conqueror rescue system, safe graphics\" {{\n    linux /live/vmlinuz $base nomodeset\n    initrd /live/initrd.img\n}}\n"
    )
}

/// The name of the image on the network: only plain characters.
fn plain_name(p: &Path) -> String {
    let n = p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let n: String = n.chars().map(|c| if c.is_ascii_alphanumeric() || "._-".contains(c) { c } else { '_' }).collect();
    if n.chars().all(|c| c == '.') {
        "image".into()
    } else {
        n
    }
}

/// Reads the rescue image. The error text goes to the user.
fn load(cfg: &Config, http: u16) -> Result<(Vec<(String, VFile)>, Option<(String, VFile)>), String> {
    let cannot = "The rescue image can't be read.";
    let f = File::open(&cfg.rescue).map_err(|_| cannot.to_string())?;
    let mut fat = fat::Fat::open(f).map_err(|_| "This file is not a Conqueror rescue image.".to_string())?;
    let path = Arc::new(cfg.rescue.clone());
    let mut files = Vec::new();
    let mut sha = String::new();
    for (name, inside) in FILES {
        match fat.find(inside) {
            Ok((ranges, size)) => {
                if name == "live/filesystem.squashfs" {
                    sha = hash(&cfg.rescue, &ranges).map_err(|_| cannot.to_string())?;
                }
                files.push((key(name), VFile::Ranges { path: path.clone(), ranges: Arc::new(ranges), size }));
            }
            Err(_) if name == "mmx64.efi" => {}
            Err(_) if name == "grubx64.efi" => return Err("This rescue image can't start a PC over the network. Use a newer one.".into()),
            Err(_) => return Err("This file is not a Conqueror rescue image.".into()),
        }
    }
    let url = format!("http://{}:{http}", cfg.ip);
    files.push(("grub.cfg".into(), VFile::Bytes(Arc::new(menu(&url, &sha, cfg.image.is_some()).into_bytes()))));
    let image = match &cfg.image {
        None => None,
        Some(p) => {
            let m = std::fs::metadata(p).map_err(|_| "The disk image can't be read.".to_string())?;
            if !m.is_file() || m.len() == 0 {
                return Err("The disk image can't be read.".into());
            }
            Some((plain_name(p), VFile::whole(p.clone(), m.len())))
        }
    };
    Ok((files, image))
}

pub struct Netboot {
    pub shared: Arc<Shared>,
    tasks: Vec<JoinHandle<()>>,
    /// The ports in use: proxy DHCP, port 4011, TFTP, HTTP.
    pub ports: [u16; 4],
    /// The network is not private any more, so the server stopped.
    left: Arc<AtomicBool>,
}

impl Drop for Netboot {
    /// Each listener owns its transfers, so this stops all of them.
    fn drop(&mut self) {
        for t in &self.tasks {
            t.abort();
        }
    }
}

impl Netboot {
    /// The same, and it waits until all sockets are closed.
    pub async fn stop(mut self) {
        for t in std::mem::take(&mut self.tasks) {
            t.abort();
            let _ = t.await;
        }
    }

    pub fn status(&self) -> String {
        let image = self.shared.image.as_ref().map(|i| i.0.as_str()).unwrap_or("");
        format!("on\t{}\t{}\t{image}\n{}", self.shared.ip, self.ports[3], self.shared.list())
    }

    pub async fn start(cfg: Config) -> Result<Netboot, String> {
        let port_in_use = |p: u16| move |_: io::Error| format!("Port {p} can't be opened. An other server on this PC can use it.");
        let http = TcpListener::bind((cfg.ip, cfg.http_port)).await.map_err(port_in_use(cfg.http_port))?;
        let dhcp = UdpSocket::bind((cfg.ip, cfg.dhcp_port)).await.map_err(port_in_use(cfg.dhcp_port))?;
        let pxe = UdpSocket::bind((cfg.ip, cfg.pxe_port)).await.map_err(port_in_use(cfg.pxe_port))?;
        let tftp = UdpSocket::bind((cfg.ip, cfg.tftp_port)).await.map_err(port_in_use(cfg.tftp_port))?;
        let port = |a: io::Result<SocketAddr>| a.map(|a| a.port()).map_err(|_| "The server can't start.".to_string());
        let ports = [port(dhcp.local_addr())?, port(pxe.local_addr())?, port(tftp.local_addr())?, port(http.local_addr())?];
        if !cfg.ip.is_loopback() {
            dhcp.set_broadcast(true).map_err(|_| "The server can't start.".to_string())?;
        }
        let (ip, mask, http_port) = (cfg.ip, cfg.mask, ports[3]);
        let (files, image) = tokio::task::spawn_blocking(move || load(&cfg, http_port)).await.map_err(|_| "The server can't start.".to_string())??;
        let shared = Arc::new(Shared { ip, mask, files, image, pcs: Mutex::new(Vec::new()) });
        let tasks = vec![
            tokio::spawn(dhcp_loop(dhcp, false, ports[3], shared.clone())),
            tokio::spawn(dhcp_loop(pxe, true, ports[3], shared.clone())),
            tokio::spawn(tftp_loop(tftp, shared.clone())),
            tokio::spawn(http_loop(http, shared.clone())),
        ];
        Ok(Netboot { shared, tasks, ports, left: Arc::default() })
    }

    /// Stops the server when `still` says two times in a row that its network is not a private one of this PC. The same address can
    /// come back in a different network: a notebook moves, or the user changes the kind of the network in Windows.
    pub fn watch(&mut self, every: Duration, still: impl Fn() -> bool + Send + Sync + 'static) {
        let servers: Vec<_> = self.tasks.iter().map(JoinHandle::abort_handle).collect();
        let (left, still) = (self.left.clone(), Arc::new(still));
        self.tasks.push(tokio::spawn(async move {
            let mut bad = 0;
            while bad < 2 {
                tokio::time::sleep(every).await;
                let ask = still.clone();
                bad = if tokio::task::spawn_blocking(move || ask()).await.unwrap_or(false) { 0 } else { bad + 1 };
            }
            left.store(true, Ordering::Relaxed);
            for s in servers {
                s.abort();
            }
        }));
    }

    pub fn stopped(&self) -> bool {
        self.left.load(Ordering::Relaxed)
    }
}

/// `second` is port 4011, where a PC asks again by its address.
async fn dhcp_loop(sock: UdpSocket, second: bool, http: u16, shared: Arc<Shared>) {
    let mut buf = [0u8; 1500];
    loop {
        let Ok((n, from)) = sock.recv_from(&mut buf).await else {
            tokio::time::sleep(Duration::from_millis(50)).await;
            continue;
        };
        let SocketAddr::V4(from) = from else { continue };
        // A PC without an address sends from 0.0.0.0. Each other sender must be in the chosen network.
        if !from.ip().is_unspecified() && !shared.near(*from.ip()) {
            continue;
        }
        let Some(a) = dhcp::parse(&buf[..n]) else { continue };
        if !a.uefi_x64() {
            shared.saw(&a, State::NotUefi);
            continue;
        }
        // A REQUEST on port 67 is for the router: no answer.
        let kind = match (second, a.kind) {
            (false, dhcp::DISCOVER) => dhcp::OFFER,
            (true, dhcp::REQUEST) => dhcp::ACK,
            // The PC tells the router the address that it takes: keep it for the list.
            (false, dhcp::REQUEST) => {
                shared.saw(&a, State::Start);
                continue;
            }
            _ => continue,
        };
        let file = if a.http { format!("http://{}:{http}/bootx64.efi", shared.ip) } else { "bootx64.efi".to_string() };
        let reply = dhcp::reply(&a, kind, shared.ip, &file);
        // On the loopback address (tests), an answer goes only to the sender: nothing goes to a network.
        let to = if second || shared.ip.is_loopback() { from } else { SocketAddrV4::new(Ipv4Addr::BROADCAST, 68) };
        if sock.send_to(&reply, to).await.is_ok() {
            shared.saw(&a, State::Start);
        }
    }
}

async fn tftp_loop(sock: UdpSocket, shared: Arc<Shared>) {
    let mut transfers = JoinSet::new();
    let mut buf = [0u8; 600];
    loop {
        let Ok((n, from)) = sock.recv_from(&mut buf).await else {
            // Windows reports an ICMP "port unreachable" here.
            tokio::time::sleep(Duration::from_millis(50)).await;
            continue;
        };
        while transfers.try_join_next().is_some() {}
        let SocketAddr::V4(peer) = from else { continue };
        if !shared.near(*peer.ip()) {
            continue;
        }
        let request = match tftp::parse(&buf[..n]) {
            Ok(r) => r,
            Err(code) => {
                let _ = sock.send_to(&tftp::error(code, "not accepted"), peer).await;
                continue;
            }
        };
        let Some(file) = shared.file(&key(&request.name)) else {
            let _ = sock.send_to(&tftp::error(1, "file not found"), peer).await;
            continue;
        };
        if transfers.len() >= MAX_TRANSFERS {
            continue;
        }
        let shared = shared.clone();
        transfers.spawn(async move {
            let Ok(out) = UdpSocket::bind((shared.ip, 0)).await else { return };
            if out.connect(peer).await.is_err() {
                return;
            }
            let mut last = 0;
            let _ = tftp::send(out, request, file, |done| {
                shared.sent(*peer.ip(), done - last, false);
                last = done;
            })
            .await;
        });
    }
}

async fn http_loop(listener: TcpListener, shared: Arc<Shared>) {
    let mut transfers = JoinSet::new();
    loop {
        let Ok((s, from)) = listener.accept().await else {
            tokio::time::sleep(Duration::from_millis(50)).await;
            continue;
        };
        while transfers.try_join_next().is_some() {}
        let SocketAddr::V4(peer) = from else { continue };
        if !shared.near(*peer.ip()) || transfers.len() >= MAX_TRANSFERS {
            continue;
        }
        let shared = shared.clone();
        transfers.spawn(async move {
            let _ = http::serve(s, *peer.ip(), shared).await;
        });
    }
}

#[cfg(test)]
mod tests;

/// One address of this PC, for the choice of the user.
#[derive(Clone, Debug)]
pub struct Adapter {
    pub ip: Ipv4Addr,
    pub mask: Ipv4Addr,
    pub name: String,
    /// Windows calls its network private or domain.
    pub private: bool,
}

/// The server can use it: a network of the user, with a local address.
pub fn usable(a: &Adapter) -> bool {
    a.private && (a.ip.is_private() || a.ip.is_link_local()) && u32::from(a.mask) >= 0xFF00_0000
}

#[cfg(windows)]
fn adapters() -> Vec<Adapter> {
    crate::win_net::adapters()
}
/// Linux gives a user no port below 1024: the start over the network is on Windows only.
#[cfg(unix)]
fn adapters() -> Vec<Adapter> {
    Vec::new()
}

pub const OP_ADAPTERS: u8 = 0;
pub const OP_START: u8 = 1;
pub const OP_STATUS: u8 = 2;
pub const OP_CODE: u8 = 3;
pub const OP_STOP: u8 = 4;

pub type Slot = tokio::sync::Mutex<Option<Netboot>>;

/// One request of the app. Ok: the text of the answer. Err: the text for the user.
pub async fn request(slot: &Slot, op: u8, a: &str, b: &str, c: &str) -> Result<String, String> {
    match op {
        OP_ADAPTERS => {
            let list = tokio::task::spawn_blocking(adapters).await.unwrap_or_default();
            Ok(list.iter().map(|x| format!("{}\t{}\t{}\n", x.ip, u8::from(usable(x)), x.name)).collect())
        }
        OP_START => {
            let list = tokio::task::spawn_blocking(adapters).await.unwrap_or_default();
            let ip: Option<Ipv4Addr> = a.parse().ok();
            let Some(ad) = list.into_iter().find(|x| Some(x.ip) == ip && usable(x)) else {
                return Err("Choose a private network of this PC.".into());
            };
            if b.is_empty() {
                return Err("Choose a rescue image.".into());
            }
            let mut slot = slot.lock().await;
            if let Some(old) = slot.take() {
                old.stop().await;
            }
            let image = (!c.is_empty()).then(|| PathBuf::from(c));
            let mut n = Netboot::start(Config { ip: ad.ip, mask: ad.mask, dhcp_port: 67, pxe_port: 4011, tftp_port: 69, http_port: 0, rescue: b.into(), image }).await?;
            n.watch(Duration::from_secs(5), move || adapters().iter().any(|x| x.ip == ad.ip && x.mask == ad.mask && usable(x)));
            let text = n.status();
            *slot = Some(n);
            Ok(text)
        }
        OP_STATUS | OP_CODE if slot.lock().await.as_ref().is_some_and(Netboot::stopped) => {
            *slot.lock().await = None;
            Err("This PC is not on the private network any more, so the server stopped.".into())
        }
        OP_STATUS => Ok(slot.lock().await.as_ref().map(Netboot::status).unwrap_or_else(|| "off\n".into())),
        OP_CODE => match slot.lock().await.as_ref() {
            Some(n) if n.shared.allow(a) => Ok(n.status()),
            Some(_) => Err("No PC shows this code.".into()),
            None => Err("The server is off.".into()),
        },
        OP_STOP => {
            if let Some(n) = slot.lock().await.take() {
                n.stop().await;
            }
            Ok("off\n".into())
        }
        _ => Err("The message is not valid.".into()),
    }
}
