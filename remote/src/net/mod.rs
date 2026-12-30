//! The Conqueror network (PRODUCT_SPEC.md, "Conqueror network"; docs/notes/network-protocol.md).
//!
//! Setup makes the identity of this Windows user. Before setup, and while the identity is locked, the process
//! opens no listening socket and sends no discovery packet: the network part starts only with an unlocked key.

pub mod identity;
pub mod peers;
pub mod runtime;
pub mod shares;
pub mod sync;
pub mod files;
pub mod localsend;
pub mod wire;

use std::path::PathBuf;
use std::time::{Duration, Instant};

use zeroize::Zeroizing;

use tokio::sync::{broadcast, mpsc};

use crate::proto::{self, NetEvent, NetState, Reply};
use crate::win::hello;
use identity::{IdError, Identity, Secret};

/// How long a password check counts for the changes that need it (sharing, pairing, the trust list).
pub const CONFIRM_FOR: Duration = Duration::from_secs(120);
/// The largest recovery file that the process reads.
const MAX_RECOVERY_FILE: u64 = 64 << 10;

struct State {
    id: Option<Identity>,
    key: Option<Secret>,
    confirmed: Option<Instant>,
    /// Windows Hello is set up on this computer; None until the first check.
    hello_available: Option<bool>,
}

pub struct Net {
    dir: PathBuf,
    st: tokio::sync::Mutex<State>,
    /// The events of NET_WATCH. The sender outlives each runtime, so a watch goes on after a lock and an unlock.
    events: broadcast::Sender<NetEvent>,
    rt: std::sync::Arc<std::sync::Mutex<Option<runtime::Runtime>>>,
    /// The stream servers of the runtimes before a change of the settings. A lock stops them too.
    old_streams: std::sync::Mutex<Vec<tokio::task::AbortHandle>>,
    cfg: runtime::Config,
}

/// The folder of the network files: "net" in win::state_dir, or CONQUEROR_NET_DIR (tests and captures).
pub fn default_dir() -> PathBuf {
    if let Some(d) = std::env::var_os("CONQUEROR_NET_DIR").filter(|d| !d.is_empty()) {
        return PathBuf::from(d);
    }
    crate::win::state_dir().join("net")
}

fn err(code: u16, msg: impl Into<String>) -> Reply {
    Reply::Error { code, message: msg.into() }
}

fn id_err(e: IdError) -> Reply {
    match e {
        IdError::Wrong => err(proto::E_AUTH, "The password is not correct."),
        IdError::Invalid(m) => err(proto::E_INVALID, m),
        IdError::Corrupt => err(proto::E_INTERNAL, "The identity file is damaged."),
        IdError::Io(m) => err(proto::E_INTERNAL, m),
    }
}

fn hello_err(e: hello::HelloError) -> Reply {
    match e {
        hello::HelloError::Cancelled => err(proto::E_CANCELLED, format!("{} was canceled.", hello::NAME)),
        hello::HelloError::NotAvailable => err(proto::E_UNSUPPORTED, format!("{} is not available. Use the password.", hello::NAME)),
        hello::HelloError::Failed(m) => err(proto::E_INTERNAL, format!("{} failed: {m}", hello::NAME)),
    }
}

/// Runs CPU-heavy or blocking work (Argon2id, Windows Hello) off the async threads.
async fn blocking<T: Send + 'static>(f: impl FnOnce() -> T + Send + 'static) -> Result<T, Reply> {
    tokio::task::spawn_blocking(f).await.map_err(|_| err(proto::E_INTERNAL, "The operation stopped."))
}

impl Net {
    pub fn new(dir: PathBuf) -> Net {
        let id = Identity::load(&dir.join("identity.cnid")).ok().flatten();
        let (events, _) = broadcast::channel(256);
        Net {
            dir,
            st: tokio::sync::Mutex::new(State { id, key: None, confirmed: None, hello_available: None }),
            events,
            rt: Default::default(),
            old_streams: Default::default(),
            cfg: runtime::Config::default(),
        }
    }

    /// Starts the network part with the unlocked key (or starts it again after a change of the settings).
    async fn start_rt(&self) {
        let st = self.st.lock().await;
        let (Some(id), Some(key)) = (&st.id, &st.key) else { return };
        let me = runtime::Me {
            key: key.clone(),
            public: id.public,
            device: peers::device_id(&self.dir),
            user: id.user.clone(),
            visibility: id.visibility,
            private_only: id.private_only,
        };
        let old = self.rt.lock().unwrap().take();
        if let Some(t) = old.as_ref().and_then(|o| o.shared.sync.lock().unwrap().stream_task.take()) {
            self.old_streams.lock().unwrap().push(t);
        }
        drop(old);
        let rt = runtime::Runtime::start(me, self.dir.clone(), self.cfg.clone(), self.events.clone());
        *self.rt.lock().unwrap() = Some(rt);
        let _ = self.events.send(NetEvent { kind: proto::EV_STATE, ..Default::default() });
    }

    fn stop_rt(&self) {
        for t in self.old_streams.lock().unwrap().drain(..) {
            t.abort();
        }
        let old = self.rt.lock().unwrap().take();
        if let Some(old) = old {
            sync::stop_streams(&old.shared);
            drop(old);
            let _ = self.events.send(NetEvent { kind: proto::EV_STATE, ..Default::default() });
        }
    }

    fn shared(&self) -> Result<std::sync::Arc<runtime::Shared>, Reply> {
        self.rt.lock().unwrap().as_ref().map(|r| r.shared.clone()).ok_or_else(|| err(proto::E_LOCKED, "Unlock the Conqueror network first."))
    }

    /// NET_WATCH: the peers that are known now, then each event, until the app cancels the request.
    pub async fn watch(&self, id: u32, out: &mpsc::Sender<Vec<u8>>) {
        let mut rx = self.events.subscribe();
        let first: Vec<NetEvent> = self.rt.lock().unwrap().as_ref().map(|r| r.shared.snapshot()).unwrap_or_default();
        for e in first {
            if out.send(proto::write_reply(id, &Reply::NetEvent(e))).await.is_err() {
                return;
            }
        }
        loop {
            match rx.recv().await {
                Ok(e) => {
                    if out.send(proto::write_reply(id, &Reply::NetEvent(e))).await.is_err() {
                        return;
                    }
                }
                // Too many events at once: the app reads the whole list again.
                Err(broadcast::error::RecvError::Lagged(_)) => {
                    let all: Vec<NetEvent> = self.rt.lock().unwrap().as_ref().map(|r| r.shared.snapshot()).unwrap_or_default();
                    for e in all {
                        let _ = out.send(proto::write_reply(id, &Reply::NetEvent(e))).await;
                    }
                }
                Err(broadcast::error::RecvError::Closed) => return,
            }
        }
    }

    /// Pairing a device needs the password again (PRODUCT_SPEC.md).
    pub async fn pair(&self, device: String) -> Reply {
        if let Err(r) = self.confirmed().await {
            return r;
        }
        let Some(d) = runtime::parse_device(&device) else { return err(proto::E_INVALID, "The device is not valid.") };
        match self.shared() {
            Ok(sh) => runtime::start_pair(&sh, d).map(|_| Reply::Ok).unwrap_or_else(|m| err(proto::E_OFFLINE, m)),
            Err(r) => r,
        }
    }

    /// A yes to a pairing that the other computer started needs the password again; a no does not.
    pub async fn pair_answer(&self, id: u32, ok: bool) -> Reply {
        if ok {
            if let Err(r) = self.confirmed().await {
                return r;
            }
        }
        match self.shared() {
            Ok(sh) if sh.answer(id, ok) => Reply::Ok,
            Ok(_) => err(proto::E_NOT_FOUND, "The pairing ended."),
            Err(r) => r,
        }
    }

    pub async fn send(&self, device: String, paths: Vec<String>) -> Reply {
        let Some(d) = runtime::parse_device(&device) else { return err(proto::E_INVALID, "The device is not valid.") };
        match self.shared() {
            Ok(sh) => match runtime::start_send(&sh, d, &paths) {
                Ok(id) => Reply::NetStarted { id },
                Err(m) => err(proto::E_INVALID, m),
            },
            Err(r) => r,
        }
    }

    pub async fn offer_answer(&self, id: u32, ok: bool) -> Reply {
        match self.shared() {
            Ok(sh) if sh.answer(id, ok) => Reply::Ok,
            Ok(_) => err(proto::E_NOT_FOUND, "The other computer stopped the transfer."),
            Err(r) => r,
        }
    }

    /// Forgetting a peer changes the trust list: it needs the password again.
    pub async fn forget(&self, device: String) -> Reply {
        if let Err(r) = self.confirmed().await {
            return r;
        }
        let Some(d) = runtime::parse_device(&device) else { return err(proto::E_INVALID, "The device is not valid.") };
        match self.shared() {
            Ok(sh) => {
                sh.forget(&d);
                Reply::Ok
            }
            Err(r) => r,
        }
    }

    /// The backend of peer://<device>/ and the name of the computer.
    pub fn peer_open(&self, device: &str) -> Result<(crate::backend::Loc, String), crate::backend::RError> {
        let locked = || crate::backend::RError::new(proto::E_LOCKED, "Unlock the Conqueror network first.");
        let sh = self.rt.lock().unwrap().as_ref().map(|r| r.shared.clone()).ok_or_else(locked)?;
        let d = runtime::parse_device(device).ok_or_else(|| crate::backend::RError::new(proto::E_BAD_URL, "The computer is not valid."))?;
        if sh.trusted_key(&d).is_none() {
            return Err(crate::backend::RError::new(proto::E_DENIED, "Pair with this computer first, or join one of its shares with a guest code."));
        }
        let name = sh.peer_name(&d).unwrap_or_else(|| "Computer".into());
        // The runtime of each request, not of now: the tab stays open over a lock and a change of the settings.
        let rt = self.rt.clone();
        let now = move || rt.lock().unwrap().as_ref().map(|r| r.shared.clone()).ok_or_else(locked);
        Ok((std::sync::Arc::new(files::PeerFs::new(Box::new(now), d)), name))
    }

    pub async fn shares(&self) -> Reply {
        let sh = match self.shared() {
            Ok(sh) => sh,
            Err(r) => return r,
        };
        let b = sh.shares.lock().unwrap().clone();
        Reply::NetShareList {
            shares: b.shares.into_iter().map(|s| proto::NetShare { name: s.name, root: s.root }).collect(),
            grants: b.grants.into_iter().map(|g| proto::NetGrant { share: g.share, who: g.who, name: g.name, perm: g.perm }).collect(),
            localsend: sh.localsend_on(),
        }
    }

    /// Sharing a folder lets other computers in: it needs the password again.
    pub async fn share_set(&self, name: String, root: String) -> Reply {
        if let Err(r) = self.confirmed().await {
            return r;
        }
        let sh = match self.shared() {
            Ok(sh) => sh,
            Err(r) => return r,
        };
        if !root.is_empty() && !root.contains("://") && !std::path::Path::new(&root).is_dir() {
            return err(proto::E_NOT_FOUND, "That folder doesn't exist.");
        }
        if let Err(m) = sh.shares.lock().unwrap().set(&name, &root) {
            return err(proto::E_INVALID, m);
        }
        sh.share_locs.lock().await.clear();
        sh.save_shares().map(|_| Reply::Ok).unwrap_or_else(|m| err(proto::E_INTERNAL, m))
    }

    pub async fn share_allow(&self, share: String, who: String, name: String, perm: u8) -> Reply {
        if let Err(r) = self.confirmed().await {
            return r;
        }
        let sh = match self.shared() {
            Ok(sh) => sh,
            Err(r) => return r,
        };
        let good = (who.starts_with("dev:") && runtime::parse_device(&who[4..]).is_some())
            || (who.starts_with("key:") && who.len() == 68 && hex::decode(&who[4..]).is_ok());
        if !good || perm > shares::PERM_WRITE {
            return err(proto::E_INVALID, "The permission is not valid.");
        }
        if let Err(m) = sh.shares.lock().unwrap().allow(&share, &who.to_ascii_lowercase(), &name, perm) {
            return err(proto::E_INVALID, m);
        }
        sh.save_shares().map(|_| Reply::Ok).unwrap_or_else(|m| err(proto::E_INTERNAL, m))
    }

    pub async fn guest_code(&self, share: String, perm: u8) -> Reply {
        if let Err(r) = self.confirmed().await {
            return r;
        }
        let sh = match self.shared() {
            Ok(sh) => sh,
            Err(r) => return r,
        };
        let Some(name) = sh.shares.lock().unwrap().share(&share).map(|s| s.name.clone()) else {
            return err(proto::E_NOT_FOUND, "There is no share with this name.");
        };
        let perm = perm.clamp(shares::PERM_READ, shares::PERM_WRITE);
        let code = sh.codes.lock().unwrap().make(&name, perm);
        Reply::NetText { text: code }
    }

    pub async fn guest_join(&self, device: String, code: String) -> Reply {
        let Some(d) = runtime::parse_device(&device) else { return err(proto::E_INVALID, "The device is not valid.") };
        match self.shared() {
            Ok(sh) => match files::guest_join(&sh, &d, &code).await {
                Ok(name) => Reply::NetText { text: name },
                Err(m) => err(proto::E_AUTH, m),
            },
            Err(r) => r,
        }
    }

    /// The sync options of a paired computer. Letting it run commands needs the password again.
    pub async fn sync_set(&self, device: String, opts: u32, allow: String) -> Reply {
        let Some(d) = runtime::parse_device(&device) else { return err(proto::E_INVALID, "The device is not valid.") };
        let sh = match self.shared() {
            Ok(sh) => sh,
            Err(r) => return r,
        };
        let opts = opts & (peers::OPT_CLIP | peers::OPT_PROGRESS | peers::OPT_COMMANDS | peers::OPT_NOTICES);
        let allow = peers::clean_allow(&allow);
        let more = {
            let book = sh.book.lock().unwrap();
            let Some(p) = book.by_device(&d) else { return err(proto::E_NOT_FOUND, "Pair with this computer first.") };
            (opts & peers::OPT_COMMANDS != 0 && p.opts & peers::OPT_COMMANDS == 0)
                || (opts & peers::OPT_COMMANDS != 0 && allow.split(' ').any(|w| !w.is_empty() && !p.allow.split(' ').any(|x| x == w)))
        };
        if more {
            if let Err(r) = self.confirmed().await {
                return r;
            }
        }
        {
            let mut book = sh.book.lock().unwrap();
            if let Some(p) = book.peers.iter_mut().find(|p| p.device == d) {
                p.opts = opts;
                p.allow = allow;
            }
        }
        sh.save_book();
        sh.emit_peer(&d);
        Reply::Ok
    }

    pub async fn progress_put(&self, key: String, pos: u64, dur: u64, at: u64) -> Reply {
        if key.is_empty() || key.len() > 1024 || key.contains(['\t', '\n', '\r']) {
            return err(proto::E_INVALID, "The key is not valid.");
        }
        match self.shared() {
            Ok(sh) => {
                sync::progress_put(&sh, key, pos, dur, at);
                Reply::Ok
            }
            Err(r) => r,
        }
    }

    /// A notice about a finished job, to each paired computer that is online and has notices on.
    pub async fn notice(&self, text: String) -> Reply {
        if !wire::good_notice(&text) {
            return err(proto::E_INVALID, "The message is not valid.");
        }
        match self.shared() {
            Ok(sh) => {
                sync::notice_send(&sh, text);
                Reply::Ok
            }
            Err(r) => r,
        }
    }

    pub async fn command(&self, device: String, line: String) -> Reply {
        let Some(d) = runtime::parse_device(&device) else { return err(proto::E_INVALID, "The device is not valid.") };
        if line.len() > 4000 || line.contains(['\n', '\r']) {
            return err(proto::E_INVALID, "The command is too long.");
        }
        match self.shared() {
            Ok(sh) => match sync::send_one(&sh, &d, wire::Msg::Command { line }).await {
                Ok(()) => Reply::Ok,
                Err(m) => err(proto::E_DENIED, m),
            },
            Err(r) => r,
        }
    }

    pub async fn stream(&self, device: String, path: String) -> Reply {
        let Some(d) = runtime::parse_device(&device) else { return err(proto::E_INVALID, "The device is not valid.") };
        match self.shared() {
            Ok(sh) => match sync::stream_url(&sh, d, &path).await {
                Ok(url) => Reply::NetText { text: url },
                Err(m) => err(proto::E_INTERNAL, m),
            },
            Err(r) => r,
        }
    }

    pub async fn add_address(&self, address: String) -> Reply {
        match self.shared() {
            Ok(sh) => match runtime::probe(&sh, &address).await {
                Ok(name) => Reply::NetText { text: name },
                Err(m) => err(proto::E_OFFLINE, m),
            },
            Err(r) => r,
        }
    }

    pub async fn localsend(&self, on: bool) -> Reply {
        match self.shared() {
            Ok(sh) => {
                sh.set_localsend(on);
                Reply::Ok
            }
            Err(r) => r,
        }
    }

    pub async fn transfer_cancel(&self, id: u32) -> Reply {
        match self.shared() {
            Ok(sh) => {
                sh.cancel_transfer(id);
                Reply::Ok
            }
            Err(r) => r,
        }
    }

    fn id_path(&self) -> PathBuf {
        self.dir.join("identity.cnid")
    }

    fn save(&self, id: &Identity) -> Result<(), Reply> {
        crate::win::private_dir(&self.dir).map_err(|e| err(proto::E_INTERNAL, e.to_string()))?;
        id.save(&self.id_path()).map_err(id_err)
    }

    async fn hello_available(&self) -> bool {
        if let Some(a) = self.st.lock().await.hello_available {
            return a;
        }
        let a = blocking(hello::available).await.unwrap_or(false);
        self.st.lock().await.hello_available = Some(a);
        a
    }

    async fn state(&self) -> NetState {
        let hello_available = self.hello_available().await;
        let listening = self.rt.lock().unwrap().as_ref().is_some_and(|r| r.shared.listening.load(std::sync::atomic::Ordering::Relaxed));
        let st = self.st.lock().await;
        match &st.id {
            None => NetState { hello_available, ..Default::default() },
            Some(id) => {
                let (avatar, color) = identity::avatar(&id.public);
                NetState {
                    setup: true,
                    unlocked: st.key.is_some(),
                    hello: id.hello.is_some(),
                    hello_available,
                    listening,
                    visibility: id.visibility,
                    private_only: id.private_only,
                    user: id.user.clone(),
                    fingerprint: id.fingerprint(),
                    avatar: avatar.to_string(),
                    color,
                }
            }
        }
    }

    pub async fn status(&self) -> Reply {
        Reply::NetState(self.state().await)
    }

    pub async fn setup(&self, user: String, password: String, visibility: u8, private_only: bool, use_hello: bool) -> Reply {
        let password = Zeroizing::new(password);
        if self.st.lock().await.id.is_some() {
            return err(proto::E_EXISTS, "This user has a network identity. Reset it first.");
        }
        let made = blocking(move || Identity::create(&user, &password, visibility, private_only, identity::KDF_PASSWORD)).await;
        let (mut id, key) = match made {
            Ok(Ok(x)) => x,
            Ok(Err(e)) => return id_err(e),
            Err(r) => return r,
        };
        if use_hello {
            // Setup completes without Hello when Hello fails: NET_STATE says that Hello is off.
            let challenge = identity::random::<32>().to_vec();
            let c = challenge.clone();
            if let Ok(Ok(sig)) = blocking(move || hello::create_and_sign(&c)).await {
                id.set_hello(&key, challenge, &sig);
            }
        }
        if let Err(r) = self.save(&id) {
            return r;
        }
        {
            let mut st = self.st.lock().await;
            st.id = Some(id);
            st.key = Some(key);
            st.confirmed = Some(Instant::now());
        }
        self.start_rt().await;
        self.status().await
    }

    pub async fn unlock(&self, password: String) -> Reply {
        let password = Zeroizing::new(password);
        let Some(id) = self.st.lock().await.id.clone() else {
            return err(proto::E_LOCKED, "Set up the Conqueror network first.");
        };
        let key = if password.is_empty() {
            let Some((challenge, _)) = id.hello.clone() else {
                return err(proto::E_UNSUPPORTED, format!("{} is not turned on for the Conqueror network.", hello::NAME));
            };
            let sig = match blocking(move || hello::sign(&challenge)).await {
                Ok(Ok(s)) => s,
                Ok(Err(e)) => return hello_err(e),
                Err(r) => return r,
            };
            match id.unlock_hello(&sig) {
                Ok(k) => k,
                Err(_) => return err(proto::E_AUTH, format!("{} does not open the identity. Use the password.", hello::NAME)),
            }
        } else {
            let id2 = id.clone();
            match blocking(move || id2.unlock(&password)).await {
                Ok(Ok(k)) => k,
                Ok(Err(e)) => return id_err(e),
                Err(r) => return r,
            }
        };
        self.st.lock().await.key = Some(key);
        self.start_rt().await;
        self.status().await
    }

    pub async fn lock(&self) -> Reply {
        // The key goes first: a start that waits for the state finds none, and starts nothing after the stop.
        let mut st = self.st.lock().await;
        st.key = None;
        st.confirmed = None;
        self.stop_rt();
        Reply::Ok
    }

    pub async fn confirm(&self, password: String) -> Reply {
        let password = Zeroizing::new(password);
        let Some(id) = self.st.lock().await.id.clone() else {
            return err(proto::E_LOCKED, "Set up the Conqueror network first.");
        };
        match blocking(move || id.unlock(&password)).await {
            Ok(Ok(_)) => {
                self.st.lock().await.confirmed = Some(Instant::now());
                Reply::Ok
            }
            Ok(Err(e)) => id_err(e),
            Err(r) => r,
        }
    }

    /// The unlocked identity and its key, when the password was checked in the last CONFIRM_FOR.
    async fn confirmed(&self) -> Result<(Identity, Secret), Reply> {
        let st = self.st.lock().await;
        let (Some(id), Some(key)) = (&st.id, &st.key) else {
            return Err(err(proto::E_LOCKED, "Unlock the Conqueror network first."));
        };
        if !st.confirmed.is_some_and(|t| t.elapsed() < CONFIRM_FOR) {
            return Err(err(proto::E_NEEDS_PASSWORD, "Enter your password again to make this change."));
        }
        Ok((id.clone(), key.clone()))
    }

    pub async fn set(&self, visibility: u8, private_only: bool, use_hello: bool) -> Reply {
        let (mut id, key) = match self.confirmed().await {
            Ok(x) => x,
            Err(r) => return r,
        };
        if visibility > identity::VIS_HIDDEN {
            return err(proto::E_INVALID, "The visibility is not valid.");
        }
        id.visibility = visibility;
        id.private_only = private_only;
        if use_hello && id.hello.is_none() {
            let challenge = identity::random::<32>().to_vec();
            let c = challenge.clone();
            match blocking(move || hello::create_and_sign(&c)).await {
                Ok(Ok(sig)) => id.set_hello(&key, challenge, &sig),
                Ok(Err(e)) => return hello_err(e),
                Err(r) => return r,
            }
        } else if !use_hello && id.hello.is_some() {
            id.hello = None;
            let _ = blocking(hello::delete).await;
        }
        if let Err(r) = self.save(&id) {
            return r;
        }
        self.st.lock().await.id = Some(id);
        self.start_rt().await;
        self.status().await
    }

    pub async fn recovery(&self, path: String) -> Reply {
        let (id, key) = match self.confirmed().await {
            Ok(x) => x,
            Err(r) => return r,
        };
        let code = identity::recovery_code();
        let c = code.clone();
        let text = match blocking(move || identity::recovery_text(&id, &key, &c)).await {
            Ok(Ok(t)) => t,
            Ok(Err(e)) => return id_err(e),
            Err(r) => return r,
        };
        if let Err(e) = identity::write_atomic(std::path::Path::new(&path), text.as_bytes()) {
            return id_err(e);
        }
        Reply::NetRecoveryCode { code }
    }

    pub async fn restore(&self, path: String, code: String, password: String) -> Reply {
        let (code, password) = (Zeroizing::new(code), Zeroizing::new(password));
        let text = match std::fs::metadata(&path) {
            Ok(m) if m.len() <= MAX_RECOVERY_FILE => match std::fs::read_to_string(&path) {
                Ok(t) => t,
                Err(e) => return err(proto::E_NOT_FOUND, e.to_string()),
            },
            Ok(_) => return err(proto::E_INVALID, "This file is not a Conqueror recovery file."),
            Err(e) => return err(proto::E_NOT_FOUND, e.to_string()),
        };
        if let Err(e) = identity::check_password(&password) {
            return id_err(e);
        }
        let made = blocking(move || {
            let (user, key) = identity::recovery_open(&text, &code)?;
            Identity::with_key(&user, &password, identity::VIS_EVERYONE, true, identity::KDF_PASSWORD, key)
        })
        .await;
        let (id, key) = match made {
            Ok(Ok(x)) => x,
            Ok(Err(IdError::Wrong)) => return err(proto::E_AUTH, "The recovery code does not open this file."),
            Ok(Err(IdError::Corrupt)) => return err(proto::E_INVALID, "This file is not a Conqueror recovery file."),
            Ok(Err(e)) => return id_err(e),
            Err(r) => return r,
        };
        if let Err(r) = self.save(&id) {
            return r;
        }
        let _ = blocking(hello::delete).await;
        {
            let mut st = self.st.lock().await;
            st.id = Some(id);
            st.key = Some(key);
            st.confirmed = Some(Instant::now());
        }
        self.start_rt().await;
        self.status().await
    }

    /// Removes the identity: a new setup makes a new key, and the contacts must pair again.
    pub async fn reset(&self) -> Reply {
        let mut st = self.st.lock().await;
        st.key = None;
        st.confirmed = None;
        self.stop_rt();
        if st.id.take().is_some() {
            let _ = std::fs::remove_file(self.id_path());
            let _ = std::fs::remove_file(self.dir.join("peers.txt"));
            drop(st);
            let _ = blocking(hello::delete).await;
        }
        Reply::Ok
    }
}
