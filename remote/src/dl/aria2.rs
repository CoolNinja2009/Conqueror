//! aria2 as a child process, and its JSON-RPC interface on 127.0.0.1 with a random secret.

use std::path::Path;
use std::time::Duration;

use serde_json::{json, Value};

/// The program name that Conqueror gives to a server, for the check of a link and for its download. Some servers refuse
/// the name of aria2.
pub const AGENT: &str = if cfg!(windows) {
    concat!("Mozilla/5.0 (Windows NT 10.0; Win64; x64) Conqueror/", env!("CARGO_PKG_VERSION"))
} else {
    concat!("Mozilla/5.0 (X11; Linux x86_64) Conqueror/", env!("CARGO_PKG_VERSION"))
};

/// The fields that the poll reads of each download.
pub const KEYS: &[&str] = &[
    "gid",
    "status",
    "totalLength",
    "completedLength",
    "uploadLength",
    "downloadSpeed",
    "uploadSpeed",
    "connections",
    "numSeeders",
    "errorCode",
    "errorMessage",
    "followedBy",
    "dir",
    "seeder",
    "bittorrent",
];

pub struct Aria2 {
    child: tokio::process::Child,
    url: String,
    token: String,
    http: reqwest::Client,
}

/// The options of all downloads at the start.
pub struct Start<'a> {
    pub exe: &'a Path,
    pub dir: &'a Path,
    pub down: u64,
    pub up: u64,
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

/// A new GID: 16 hex digits, not all zero.
pub fn new_gid() -> String {
    let mut b = [0u8; 8];
    let _ = getrandom::fill(&mut b);
    b[0] |= 1;
    hex(&b)
}

/// A number field of a status ("123" in aria2's JSON).
pub fn n(v: &Value, k: &str) -> u64 {
    v.get(k).and_then(|x| x.as_str()).and_then(|s| s.parse().ok()).unwrap_or(0)
}

pub fn s<'a>(v: &'a Value, k: &str) -> &'a str {
    v.get(k).and_then(|x| x.as_str()).unwrap_or("")
}

impl Aria2 {
    pub async fn start(o: &Start<'_>) -> Result<Aria2, String> {
        let mut secret = [0u8; 32];
        getrandom::fill(&mut secret).map_err(|e| e.to_string())?;
        let token = hex(&secret);
        // A free port: the system gives one; aria2 takes it a moment later.
        let port = std::net::TcpListener::bind("127.0.0.1:0").and_then(|l| l.local_addr()).map_err(|e| e.to_string())?.port();
        let mut c = tokio::process::Command::new(o.exe);
        c.arg("--enable-rpc=true")
            // Not the aria2.conf of the user: an "input-file" or "rpc-secure" in it would start other downloads or stop the RPC.
            .arg("--no-conf=true")
            .arg("--rpc-listen-all=false")
            .arg(format!("--rpc-listen-port={port}"))
            .arg(format!("--rpc-secret={token}"))
            .arg(format!("--stop-with-process={}", std::process::id()))
            .arg(format!("--dir={}", o.dir.display()))
            .arg(format!("--user-agent={AGENT}"))
            // Conqueror has the queue (next_up in mod.rs): aria2 runs all that it gets.
            .arg("--max-concurrent-downloads=1000")
            .arg(format!("--max-overall-download-limit={}", o.down))
            .arg(format!("--max-overall-upload-limit={}", o.up))
            .args([
                // Never --continue=true: it takes a file of the user with the same name as the start of the download, and writes
                // into it. aria2 continues its own downloads from their .aria2 files without it, and gives a new name to
                // a download whose name is in use.
                "--continue=false",
                // A server that can not continue a file: start it again, do not fail.
                "--always-resume=false",
                "--follow-torrent=true",
                "--follow-metalink=true",
                // No copy of a .torrent file in the folder of the user: Conqueror gives the file again after a restart.
                "--rpc-save-upload-metadata=false",
                "--bt-save-metadata=true",
                "--bt-load-saved-metadata=true",
                "--auto-save-interval=10",
                "--auto-file-renaming=true",
                "--allow-overwrite=false",
                "--max-connection-per-server=8",
                "--split=8",
                "--min-split-size=1M",
                // No write cache: aria2 1.37 stops in it on a busy PC ("Assertion failed", Piece.cc), and all downloads start again.
                "--disk-cache=0",
                // The usual way writes the whole file with zeros first: a large download does not start for minutes.
                "--file-allocation=none",
                "--content-disposition-default-utf8=true",
                "--console-log-level=error",
                "--summary-interval=0",
                "--show-console-readout=false",
                "--quiet=true",
                "--max-download-result=1000",
                "--keep-unfinished-download-result=true",
            ])
            .kill_on_drop(true)
            .stdin(std::process::Stdio::null())
            .stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null());
        crate::win::background(&mut c);
        let child = c.spawn().map_err(|e| format!("aria2 did not start: {e}"))?;
        let tls = crate::backend::tls_config().map_err(|e| e.message)?;
        let http = reqwest::Client::builder()
            .use_preconfigured_tls(tls)
            .no_proxy()
            .timeout(Duration::from_secs(15))
            .build()
            .map_err(|e| e.to_string())?;
        let mut a = Aria2 { child, url: format!("http://127.0.0.1:{port}/jsonrpc"), token, http };
        for _ in 0..50 {
            if a.call("aria2.getVersion", vec![]).await.is_ok() {
                return Ok(a);
            }
            if let Ok(Some(st)) = a.child.try_wait() {
                return Err(format!("aria2 stopped at the start (exit code {}).", st.code().unwrap_or(-1)));
            }
            tokio::time::sleep(Duration::from_millis(100)).await;
        }
        let _ = a.child.start_kill();
        Err("aria2 did not answer.".into())
    }

    /// True while the process runs.
    pub fn alive(&mut self) -> bool {
        matches!(self.child.try_wait(), Ok(None))
    }

    async fn post(&self, body: &Value) -> Result<Value, String> {
        let data = serde_json::to_vec(body).map_err(|e| e.to_string())?;
        // A connection can fail one time. Then the same request again.
        let mut tries = 0;
        let r = loop {
            let r = self.http.post(&self.url).header(reqwest::header::CONTENT_TYPE, "application/json").body(data.clone()).send().await;
            match r {
                Err(e) if !e.is_timeout() && tries < 3 => {
                    tries += 1;
                    tokio::time::sleep(Duration::from_millis(50)).await;
                }
                r => break r.map_err(|e| e.to_string())?,
            }
        };
        let bytes = r.bytes().await.map_err(|e| e.to_string())?;
        serde_json::from_slice(&bytes).map_err(|e| e.to_string())
    }

    /// One call. The secret goes first in the parameters.
    pub async fn call(&self, method: &str, params: Vec<Value>) -> Result<Value, String> {
        let mut p = vec![json!(format!("token:{}", self.token))];
        p.extend(params);
        let body = json!({ "jsonrpc": "2.0", "id": "c", "method": method, "params": p });
        let v = self.post(&body).await?;
        if let Some(e) = v.get("error") {
            return Err(e.get("message").and_then(|m| m.as_str()).unwrap_or("aria2 refused the request.").to_owned());
        }
        Ok(v.get("result").cloned().unwrap_or(Value::Null))
    }

    /// Several calls in one request (system.multicall). Each result is Ok(value) or Err(message).
    pub async fn multi(&self, calls: Vec<(&str, Vec<Value>)>) -> Result<Vec<Result<Value, String>>, String> {
        let list: Vec<Value> = calls
            .into_iter()
            .map(|(m, ps)| {
                let mut p = vec![json!(format!("token:{}", self.token))];
                p.extend(ps);
                json!({ "methodName": m, "params": p })
            })
            .collect();
        let body = json!({ "jsonrpc": "2.0", "id": "m", "method": "system.multicall", "params": [list] });
        let v = self.post(&body).await?;
        if let Some(e) = v.get("error") {
            return Err(e.get("message").and_then(|m| m.as_str()).unwrap_or("aria2 refused the request.").to_owned());
        }
        let arr = v.get("result").and_then(|r| r.as_array()).cloned().unwrap_or_default();
        Ok(arr
            .into_iter()
            .map(|x| match x {
                Value::Array(mut a) if !a.is_empty() => Ok(a.swap_remove(0)),
                o => Err(o.get("faultString").and_then(|m| m.as_str()).unwrap_or("error").to_owned()),
            })
            .collect())
    }

    /// Stops aria2: it writes its control files first, then the process ends (5 s at most).
    pub async fn stop(mut self) {
        let _ = tokio::time::timeout(Duration::from_secs(3), self.call("aria2.shutdown", vec![])).await;
        if tokio::time::timeout(Duration::from_secs(5), self.child.wait()).await.is_err() {
            let _ = self.child.start_kill();
        }
    }
}

/// Base64 (for aria2.addTorrent).
pub fn base64(data: &[u8]) -> String {
    const T: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(data.len().div_ceil(3) * 4);
    for c in data.chunks(3) {
        let b = [c[0], *c.get(1).unwrap_or(&0), *c.get(2).unwrap_or(&0)];
        let v = (b[0] as u32) << 16 | (b[1] as u32) << 8 | b[2] as u32;
        for i in 0..4 {
            if i <= c.len() {
                out.push(T[(v >> (18 - 6 * i) & 63) as usize] as char);
            } else {
                out.push('=');
            }
        }
    }
    out
}

/// The client of a peer from its percent-encoded peer ID ("-qB4250-..." is qBittorrent 4.2.5).
pub fn client_of(peer_id: &str) -> String {
    let raw = percent_encoding::percent_decode_str(peer_id).collect::<Vec<u8>>();
    if raw.len() >= 8 && raw[0] == b'-' && raw[7] == b'-' {
        let code = String::from_utf8_lossy(&raw[1..3]).into_owned();
        let ver: String = raw[3..7].iter().filter(|c| c.is_ascii_alphanumeric()).map(|&c| c as char).collect();
        let name = match code.as_str() {
            "qB" => "qBittorrent",
            "TR" => "Transmission",
            "UT" => "µTorrent",
            "lt" | "LT" => "libtorrent",
            "AZ" => "Vuze",
            "DE" => "Deluge",
            "BI" => "BiglyBT",
            "A2" => "aria2",
            "BC" => "BitComet",
            "BT" => "BitTorrent",
            _ => return format!("{code} {ver}"),
        };
        return format!("{name} {ver}");
    }
    String::new()
}

/// The part of the pieces that a peer has, from its bitfield in hex (0 to 100).
pub fn percent_of(bitfield: &str, pieces: u64) -> u64 {
    let ones: u64 = bitfield.chars().filter_map(|c| c.to_digit(16)).map(|d| d.count_ones() as u64).sum();
    let all = if pieces > 0 { pieces } else { bitfield.len() as u64 * 4 };
    (ones * 100).checked_div(all).unwrap_or(0).min(100)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn base64_values() {
        assert_eq!(base64(b""), "");
        assert_eq!(base64(b"f"), "Zg==");
        assert_eq!(base64(b"fo"), "Zm8=");
        assert_eq!(base64(b"foo"), "Zm9v");
        assert_eq!(base64(b"foobar"), "Zm9vYmFy");
    }

    #[test]
    fn peers() {
        assert_eq!(client_of("-qB4250-abcdefghijkl"), "qBittorrent 4250");
        assert_eq!(client_of("%2DTR3000%2Dxyz"), "Transmission 3000");
        assert_eq!(client_of("M7-2-2--"), "");
        assert_eq!(percent_of("ff", 8), 100);
        assert_eq!(percent_of("f0", 8), 50);
        assert_eq!(percent_of("", 0), 0);
        let g = new_gid();
        assert_eq!(g.len(), 16);
    }
}
