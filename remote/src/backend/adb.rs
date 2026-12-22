//! Android devices through adb (the Android Debug Bridge): adb://SERIAL/sdcard/DCIM. SERIAL is a device serial
//! ("R58M123ABC", "emulator-5554", "192.168.1.20:5555"), or "usb" for the one USB device, or "emulator" for the one
//! emulator. The process runs adb.exe from the Android SDK platform-tools (PATH, ANDROID_HOME or the default SDK
//! folder). The device must allow USB debugging.
//!
//! Each operation is one adb command. The device's shell gets each path in single quotes, so a name can not run
//! a command on the device.

use std::path::{Path, PathBuf};
use std::pin::Pin;
use std::process::Stdio;
use std::task::{Context, Poll};

use async_trait::async_trait;
use tokio::io::{AsyncRead, ReadBuf};
use tokio::process::{Child, ChildStdout, Command};

use super::{good_name, Backend, RError, Reader, Res};
use crate::open::Target;
use crate::proto::{self, Entry};

pub struct Adb {
    exe: PathBuf,
    /// The arguments that select the device: ["-s", serial], ["-d"] or ["-e"].
    select: Vec<String>,
    /// The device's model ("Pixel 7"), for the app's title.
    name: String,
}

/// adb: on PATH, in ANDROID_HOME or ANDROID_SDK_ROOT, or in the default SDK folder.
pub fn find_adb() -> Option<PathBuf> {
    let mut dirs: Vec<PathBuf> = Vec::new();
    for v in ["ANDROID_HOME", "ANDROID_SDK_ROOT"] {
        if let Some(d) = std::env::var_os(v) {
            dirs.push(PathBuf::from(d).join("platform-tools"));
        }
    }
    if let Some(d) = std::env::var_os("LOCALAPPDATA") {
        dirs.push(PathBuf::from(d).join("Android").join("Sdk").join("platform-tools"));
    }
    if let Some(h) = std::env::var_os("HOME").filter(|_| cfg!(unix)) {
        dirs.push(PathBuf::from(h).join("Android").join("Sdk").join("platform-tools"));
    }
    if let Some(path) = std::env::var_os("PATH") {
        dirs.extend(std::env::split_paths(&path));
    }
    dirs.into_iter().map(|d| d.join(format!("adb{}", std::env::consts::EXE_SUFFIX))).find(|p| p.is_file())
}

/// A string as one word for the device's shell: 'it'\''s'.
pub fn quote(s: &str) -> String {
    format!("'{}'", s.replace('\'', r"'\''"))
}

fn command(exe: &Path) -> Command {
    let mut c = Command::new(exe);
    #[cfg(windows)] // ConquerorRemote.exe has no console: without this, each adb.exe would open a console window
    crate::win::background(&mut c);
    c.stdin(Stdio::null()).kill_on_drop(true);
    c
}

/// An adb error as a protocol error: the text that adb or the device's tools print.
fn error_of(text: &str) -> RError {
    let t = text.trim();
    let low = t.to_ascii_lowercase();
    let code = if low.contains("no such file") || (low.contains("not found") && !low.contains("device")) {
        proto::E_NOT_FOUND
    } else if low.contains("permission denied") || low.contains("read-only file system") {
        proto::E_DENIED
    } else if low.contains("file exists") {
        proto::E_EXISTS
    } else if low.contains("unauthorized") {
        return RError::new(proto::E_DENIED, "The device did not allow USB debugging. Allow it on the device.");
    } else if (low.contains("device") && (low.contains("not found") || low.contains("offline") || low.contains("no devices")))
        || low.contains("cannot connect")
        || low.contains("failed to connect")
    {
        proto::E_OFFLINE
    } else {
        proto::E_INTERNAL
    };
    let line = t.lines().last().unwrap_or("adb failed").trim();
    RError::new(code, if line.is_empty() { "adb failed".to_string() } else { line.to_string() })
}

/// One line of `stat -L -c '%f/%s/%Y/%n'`: the raw mode in hex, the size, the modification time in seconds and
/// the path. The path is last, so a "/" in it does not matter.
pub fn parse_stat(line: &str) -> Option<(u32, u64, i64, &str)> {
    let mut it = line.splitn(4, '/');
    let mode = u32::from_str_radix(it.next()?, 16).ok()?;
    let size = it.next()?.parse().ok()?;
    let mtime = it.next()?.parse().ok()?;
    // The path is the rest, with its own leading "/".
    let path = it.next()?;
    path.starts_with('/').then_some((mode, size, mtime, path))
}

fn entry(name: String, mode: u32, size: u64, mtime: i64) -> Entry {
    let dir = mode & 0o170000 == 0o040000;
    let mut flags = 0;
    if name.starts_with('.') {
        flags |= proto::F_HIDDEN;
    }
    Entry {
        name,
        kind: if dir { proto::KIND_DIR } else { proto::KIND_FILE },
        size: if dir { 0 } else { size },
        mtime: mtime.saturating_mul(1000),
        flags,
    }
}

/// The entries of a folder from the output of stat (paths that start with dir + "/").
pub fn parse_listing(out: &str, dir: &str) -> Vec<Entry> {
    let prefix = if dir == "/" { "/".to_string() } else { format!("{dir}/") };
    let mut v = Vec::new();
    for line in out.lines() {
        let Some((mode, size, mtime, path)) = parse_stat(line) else { continue };
        let Some(name) = path.strip_prefix(&prefix) else { continue };
        if good_name(name) {
            v.push(entry(name.to_string(), mode, size, mtime));
        }
    }
    v
}

impl Adb {
    fn adb(&self) -> Command {
        let mut c = command(&self.exe);
        c.args(&self.select);
        c
    }

    /// Runs a command on the device's shell; its standard output, or an error from what it printed.
    async fn shell(&self, script: &str) -> Res<String> {
        let out = self
            .adb()
            .arg("shell")
            .arg(script)
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .output()
            .await
            .map_err(|e| RError::new(proto::E_INTERNAL, format!("adb did not start: {e}")))?;
        let so = String::from_utf8_lossy(&out.stdout).to_string();
        let se = String::from_utf8_lossy(&out.stderr).to_string();
        if out.status.success() {
            Ok(so)
        } else {
            Err(error_of(if se.trim().is_empty() { &so } else { &se }))
        }
    }

    async fn host(&self, args: &[&str]) -> Res<String> {
        let out = self
            .adb()
            .args(args)
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .output()
            .await
            .map_err(|e| RError::new(proto::E_INTERNAL, format!("adb did not start: {e}")))?;
        let so = String::from_utf8_lossy(&out.stdout).to_string();
        let se = String::from_utf8_lossy(&out.stderr).to_string();
        if out.status.success() {
            Ok(so)
        } else {
            Err(error_of(if se.trim().is_empty() { &so } else { &se }))
        }
    }
}

/// The standard output of a running adb, as a reader. The adb process stops when the reader is dropped.
struct ChildReader {
    _child: Child,
    out: ChildStdout,
}

impl AsyncRead for ChildReader {
    fn poll_read(mut self: Pin<&mut Self>, cx: &mut Context<'_>, buf: &mut ReadBuf<'_>) -> Poll<std::io::Result<()>> {
        Pin::new(&mut self.out).poll_read(cx, buf)
    }
}

pub async fn open(t: &Target) -> Res<Adb> {
    let exe = find_adb().ok_or_else(|| {
        RError::new(
            proto::E_UNSUPPORTED,
            if cfg!(windows) {
                "adb.exe was not found. Install the Android SDK Platform-Tools and add the folder to PATH."
            } else {
                "adb was not found. Install the Android platform tools (the package adb or android-tools)."
            },
        )
    })?;
    let select = match t.host.as_str() {
        "usb" => vec!["-d".to_string()],
        "emulator" => vec!["-e".to_string()],
        h => {
            let serial = if t.port != 0 { format!("{h}:{}", t.port) } else { h.to_string() };
            vec!["-s".to_string(), serial]
        }
    };
    let mut a = Adb { exe, select, name: String::new() };
    // A network device: connect it first (adb connect is quiet when it is connected already).
    if t.port != 0 {
        let _ = command(&a.exe).arg("connect").arg(format!("{}:{}", t.host, t.port)).output().await;
    }
    let state = a.host(&["get-state"]).await?;
    if state.trim() != "device" {
        return Err(error_of(&state));
    }
    a.name = a.shell("getprop ro.product.model").await.map(|m| m.trim().to_string()).unwrap_or_default();
    Ok(a)
}

#[async_trait]
impl Backend for Adb {
    fn caps(&self) -> u32 {
        proto::CAP_READ
            | proto::CAP_WRITE
            | proto::CAP_MKDIR
            | proto::CAP_DELETE
            | proto::CAP_RENAME
            | proto::CAP_READ_RANGE
            | proto::CAP_MTIME
    }

    fn home(&self) -> String {
        "/sdcard".into()
    }

    fn name(&self) -> Option<String> {
        (!self.name.is_empty()).then(|| self.name.clone())
    }

    async fn list(&self, path: &str) -> Res<Vec<Entry>> {
        // The device's shell expands the three patterns (names, dot names, names that start with ".."). A pattern
        // that matches nothing stays as it is, and stat fails on it quietly. Then the folder itself, so that a
        // missing folder is an error and an empty folder is not.
        let d = quote(path);
        let base = if path == "/" { String::new() } else { d.clone() };
        let script = format!(
            "stat -L -c '%f/%s/%Y/%n' -- {d} >/dev/null && {{ stat -L -c '%f/%s/%Y/%n' -- {base}/* {base}/.[!.]* {base}/..?* 2>/dev/null; true; }}"
        );
        let out = self.shell(&script).await?;
        Ok(parse_listing(&out, path))
    }

    async fn stat(&self, path: &str) -> Res<Entry> {
        let out = self.shell(&format!("stat -L -c '%f/%s/%Y/%n' -- {}", quote(path))).await?;
        let line = out.lines().next().unwrap_or("");
        let (mode, size, mtime, _) = parse_stat(line).ok_or_else(RError::not_found)?;
        Ok(entry(proto::file_name(path).to_string(), mode, size, mtime))
    }

    async fn open_read(&self, path: &str, offset: u64) -> Res<Reader> {
        // Check first: exec-out has no exit status, so an error would come as the file's data.
        let e = self.stat(path).await?;
        if e.kind == proto::KIND_DIR {
            return Err(RError::new(proto::E_UNSUPPORTED, "This is a folder."));
        }
        let script = if offset == 0 {
            format!("cat -- {}", quote(path))
        } else {
            format!("tail -c +{} -- {}", offset + 1, quote(path))
        };
        let mut child = self
            .adb()
            .arg("exec-out")
            .arg(script)
            .stdout(Stdio::piped())
            .stderr(Stdio::null())
            .spawn()
            .map_err(|e| RError::new(proto::E_INTERNAL, format!("adb did not start: {e}")))?;
        let out = child.stdout.take().ok_or_else(|| RError::new(proto::E_INTERNAL, "adb has no output"))?;
        Ok(Box::pin(ChildReader { _child: child, out }))
    }

    async fn put(&self, path: &str, src: &Path, size: u64) -> Res<()> {
        let part = format!("{path}.conqpart");
        let src = src.to_str().ok_or_else(|| RError::new(proto::E_INTERNAL, "The staging path is not text."))?;
        // adb push takes the device path as it is, with no shell between: no quotes here.
        if let Err(e) = self.host(&["push", src, &part]).await {
            let _ = self.shell(&format!("rm -f -- {}", quote(&part))).await;
            return Err(e);
        }
        let got = self.stat(&part).await?;
        if got.size != size {
            let _ = self.shell(&format!("rm -f -- {}", quote(&part))).await;
            return Err(RError::new(proto::E_INTERNAL, "The device has a different size after the upload."));
        }
        self.shell(&format!("mv -f -- {} {}", quote(&part), quote(path))).await?;
        Ok(())
    }

    async fn mkdir(&self, path: &str) -> Res<()> {
        self.shell(&format!("mkdir -- {}", quote(path))).await.map(|_| ())
    }

    async fn remove(&self, path: &str, is_dir: bool) -> Res<()> {
        let cmd = if is_dir { "rmdir" } else { "rm -f" };
        self.shell(&format!("{cmd} -- {}", quote(path))).await.map(|_| ())
    }

    async fn rename(&self, from: &str, to: &str) -> Res<()> {
        // Refuse to replace: the app asks about a name that is in use before it renames.
        let script = format!("[ -e {t} ] && {{ echo 'File exists' >&2; exit 1; }}; mv -- {f} {t}", f = quote(from), t = quote(to));
        self.shell(&script).await.map(|_| ())
    }

    async fn remove_tree(&self, path: &str) -> Option<Res<()>> {
        if path == "/" || path.is_empty() {
            return Some(Err(RError::new(proto::E_DENIED, "Conqueror does not delete the root of a device.")));
        }
        Some(self.shell(&format!("rm -rf -- {}", quote(path))).await.map(|_| ()))
    }
}

/// The devices that adb knows now: (serial, model) for each device that allows debugging.
/// It asks only a running adb server: a list that the app asks for every few seconds must not start one. An
/// adb:// address starts the server (open), and so does Android Studio or "adb devices".
pub async fn devices() -> Vec<(String, String)> {
    let Some(exe) = find_adb() else { return Vec::new() };
    let port = std::env::var("ANDROID_ADB_SERVER_PORT").ok().and_then(|p| p.parse::<u16>().ok()).unwrap_or(5037);
    let probe = tokio::net::TcpStream::connect(("127.0.0.1", port));
    if !matches!(tokio::time::timeout(std::time::Duration::from_millis(300), probe).await, Ok(Ok(_))) {
        return Vec::new();
    }
    let Ok(out) = command(&exe).args(["devices", "-l"]).stdout(Stdio::piped()).stderr(Stdio::null()).output().await
    else {
        return Vec::new();
    };
    parse_devices(&String::from_utf8_lossy(&out.stdout))
}

/// The output of `adb devices -l`: "SERIAL  device product:x model:Pixel_7 device:y transport_id:1".
pub fn parse_devices(text: &str) -> Vec<(String, String)> {
    let mut v = Vec::new();
    for line in text.lines().skip_while(|l| !l.starts_with("List of devices")).skip(1) {
        let mut parts = line.split_whitespace();
        let (Some(serial), Some(state)) = (parts.next(), parts.next()) else { continue };
        if state != "device" {
            continue;
        }
        let model = parts
            .find_map(|p| p.strip_prefix("model:"))
            .map(|m| m.replace('_', " "))
            .unwrap_or_else(|| serial.to_string());
        v.push((serial.to_string(), model));
    }
    v
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn quoting() {
        assert_eq!(quote("/sdcard/a b"), "'/sdcard/a b'");
        assert_eq!(quote("it's"), r"'it'\''s'");
        assert_eq!(quote("$(reboot)"), "'$(reboot)'");
    }

    #[test]
    fn listing() {
        let out = "41f9/3452/1700000000//sdcard/DCIM\n81b0/12/1700000001//sdcard/a b.txt\n\
                   81b0/5/1700000002//sdcard/.nomedia\n81b0/7/3//sdcard/x/y\nnot a line\n";
        let v = parse_listing(out, "/sdcard");
        assert_eq!(v.len(), 3);
        assert_eq!((v[0].name.as_str(), v[0].kind, v[0].size), ("DCIM", proto::KIND_DIR, 0));
        assert_eq!((v[1].name.as_str(), v[1].size, v[1].mtime), ("a b.txt", 12, 1_700_000_001_000));
        assert_eq!(v[2].flags & proto::F_HIDDEN, proto::F_HIDDEN);
        let root = parse_listing("41ed/0/1//sdcard\n", "/");
        assert_eq!(root[0].name, "sdcard");
    }

    #[test]
    fn device_list() {
        let text = "* daemon started successfully\nList of devices attached\n\
                    R58M123 device usb:1-1 product:a model:Galaxy_S21 device:b transport_id:2\n\
                    emulator-5554 unauthorized transport_id:3\n";
        assert_eq!(parse_devices(text), vec![("R58M123".to_string(), "Galaxy S21".to_string())]);
    }

    #[test]
    fn errors() {
        assert_eq!(error_of("stat: '/x': No such file or directory").code, proto::E_NOT_FOUND);
        assert_eq!(error_of("mkdir: '/system/a': Read-only file system").code, proto::E_DENIED);
        assert_eq!(error_of("error: device 'abc' not found").code, proto::E_OFFLINE);
        assert_eq!(error_of("error: device unauthorized.").code, proto::E_DENIED);
    }
}
