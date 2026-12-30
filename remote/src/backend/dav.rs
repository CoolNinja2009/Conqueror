//! WebDAV over HTTP or HTTPS (reqwest with rustls; certificates checked with the Windows store). Basic
//! authentication only, and over HTTPS the app's URL is davs://.

use std::path::Path;

use async_trait::async_trait;
use futures::TryStreamExt;
use percent_encoding::{percent_decode_str, utf8_percent_encode, AsciiSet, NON_ALPHANUMERIC};
use quick_xml::events::Event;
use reqwest::{Method, StatusCode};

use super::{good_name, Backend, RError, Reader, Res};
use crate::open::{Cred, OpenErr, Target};
use crate::proto::{self, Entry};

/// RFC 3986 unreserved characters stay; everything else in a path part is encoded.
pub const PART: &AsciiSet = &NON_ALPHANUMERIC.remove(b'-').remove(b'.').remove(b'_').remove(b'~');

const PROPFIND: &str = r#"<?xml version="1.0" encoding="utf-8"?><D:propfind xmlns:D="DAV:"><D:prop><D:resourcetype/><D:getcontentlength/><D:getlastmodified/></D:prop></D:propfind>"#;

pub struct Dav {
    http: reqwest::Client,
    base: String,
    auth: Option<(String, String)>,
}

/// "/a b/c" -> "/a%20b/c".
pub fn encode_path(path: &str) -> String {
    if path == "/" {
        return "/".into();
    }
    path.split('/').map(|p| utf8_percent_encode(p, PART).to_string()).collect::<Vec<_>>().join("/")
}

fn status_err(s: StatusCode) -> RError {
    match s {
        StatusCode::NOT_FOUND | StatusCode::GONE => RError::not_found(),
        StatusCode::UNAUTHORIZED => RError::new(proto::E_AUTH, "The server asks for a user name and a password."),
        StatusCode::FORBIDDEN => RError::new(proto::E_DENIED, "The server refused access."),
        StatusCode::PRECONDITION_FAILED | StatusCode::CONFLICT => {
            RError::new(proto::E_EXISTS, "An item with this name already exists, or the folder above it doesn't exist.")
        }
        StatusCode::METHOD_NOT_ALLOWED | StatusCode::NOT_IMPLEMENTED => RError::unsupported(),
        s => RError::new(proto::E_INTERNAL, format!("The server answered {s}.")),
    }
}

pub fn http_err(e: reqwest::Error) -> RError {
    if let Some(s) = e.status() {
        return status_err(s);
    }
    RError::offline(e)
}

/// One <response> of a PROPFIND answer.
#[derive(Default)]
struct Prop {
    href: String,
    dir: bool,
    size: u64,
    mtime: i64,
}

/// Reads a multistatus answer. Element names are compared without their namespace prefix, because servers use
/// different prefixes for "DAV:".
fn parse_multistatus(xml: &str) -> Vec<Prop> {
    let mut r = quick_xml::Reader::from_str(xml);
    let mut out = Vec::new();
    let mut cur: Option<Prop> = None;
    let mut text = String::new();
    loop {
        match r.read_event() {
            Ok(Event::Start(e)) => {
                match e.local_name().as_ref() {
                    "response" => cur = Some(Prop::default()),
                    "collection" => {
                        if let Some(p) = cur.as_mut() {
                            p.dir = true;
                        }
                    }
                    _ => {}
                }
                text.clear();
            }
            Ok(Event::Empty(e)) => {
                if e.local_name().as_ref() == "collection" {
                    if let Some(p) = cur.as_mut() {
                        p.dir = true;
                    }
                }
            }
            Ok(Event::Text(t)) => text.push_str(&t.xml10_content()),
            Ok(Event::GeneralRef(g)) => text.push_str(&super::xml_ref(&g)),
            Ok(Event::End(e)) => {
                let name = e.local_name();
                let v = text.trim();
                match (cur.as_mut(), name.as_ref()) {
                    (Some(p), "href") => p.href = v.to_string(),
                    (Some(p), "getcontentlength") => p.size = v.parse().unwrap_or(0),
                    (Some(p), "getlastmodified") => p.mtime = httpdate::parse_http_date(v).map(super::ms).unwrap_or(0),
                    (_, "response") => {
                        if let Some(p) = cur.take() {
                            out.push(p);
                        }
                    }
                    _ => {}
                }
                text.clear();
            }
            Ok(Event::Eof) | Err(_) => break,
            _ => {}
        }
    }
    out
}

/// The decoded path of an href ("http://h/a%20b/" or "/a%20b/" -> "/a b").
fn href_path(href: &str) -> String {
    let path = match href.find("://") {
        Some(i) => href[i + 3..].find('/').map(|j| &href[i + 3 + j..]).unwrap_or("/"),
        None => href,
    };
    let p = percent_decode_str(path).decode_utf8_lossy().to_string();
    let p = p.trim_end_matches('/');
    if p.is_empty() {
        "/".into()
    } else {
        p.to_string()
    }
}

impl Dav {
    fn url(&self, path: &str) -> String {
        format!("{}{}", self.base, encode_path(path))
    }
    fn req(&self, m: Method, path: &str) -> reqwest::RequestBuilder {
        let r = self.http.request(m, self.url(path));
        match &self.auth {
            Some((u, p)) => r.basic_auth(u, Some(p)),
            None => r,
        }
    }
    async fn propfind(&self, path: &str, depth: &str) -> Res<Vec<Prop>> {
        let m = Method::from_bytes(b"PROPFIND").expect("a valid method");
        let resp = self
            .req(m, path)
            .header("Depth", depth)
            .header("Content-Type", "application/xml; charset=utf-8")
            .body(PROPFIND)
            .send()
            .await
            .map_err(http_err)?;
        if resp.status() != StatusCode::MULTI_STATUS {
            return Err(status_err(resp.status()));
        }
        // A listing is text; a huge answer is refused, not held in memory.
        let body = resp.bytes().await.map_err(http_err)?;
        if body.len() > 64 << 20 {
            return Err(RError::new(proto::E_INTERNAL, "The folder listing is too large."));
        }
        Ok(parse_multistatus(&String::from_utf8_lossy(&body)))
    }
}

/// The end of a DELETE or a MOVE. 207 is a success for HTTP, but it lists the items that the server left as they were.
fn whole(s: StatusCode) -> Res<()> {
    match s {
        StatusCode::MULTI_STATUS => Err(RError::new(proto::E_DENIED, "The server refused some of the items.")),
        s if s.is_success() => Ok(()),
        s => Err(status_err(s)),
    }
}

fn entry(name: String, p: &Prop) -> Entry {
    Entry {
        flags: if name.starts_with('.') { proto::F_HIDDEN } else { 0 },
        name,
        kind: if p.dir { proto::KIND_DIR } else { proto::KIND_FILE },
        size: if p.dir { 0 } else { p.size },
        mtime: p.mtime,
    }
}

pub async fn open(t: &Target, cred: Option<&Cred>) -> Result<Dav, OpenErr> {
    let tls = super::tls_config().map_err(OpenErr::Fail)?;
    let http = reqwest::Client::builder()
        .use_preconfigured_tls(tls)
        .connect_timeout(std::time::Duration::from_secs(20))
        .build()
        .map_err(|e| OpenErr::Fail(RError::new(proto::E_INTERNAL, e.to_string())))?;
    let scheme = if t.scheme == "davs" { "https" } else { "http" };
    let base = format!("{scheme}://{}", t.authority());
    let dav = Dav { http, base, auth: cred.map(|c| (t.user_or(cred), c.secret.clone())) };
    match dav.propfind("/", "0").await {
        Ok(_) => Ok(dav),
        Err(e) if e.code == proto::E_AUTH => Err(OpenErr::Auth { user: t.user_or(cred) }),
        Err(e) => Err(OpenErr::Fail(e)),
    }
}

#[async_trait]
impl Backend for Dav {
    fn caps(&self) -> u32 {
        proto::CAP_READ
            | proto::CAP_WRITE
            | proto::CAP_MKDIR
            | proto::CAP_DELETE
            | proto::CAP_RENAME
            | proto::CAP_READ_RANGE
            | proto::CAP_MTIME
    }

    async fn list(&self, path: &str) -> Res<Vec<Entry>> {
        let props = self.propfind(path, "1").await?;
        let mut out = Vec::new();
        for p in &props {
            let full = href_path(&p.href);
            if full == path || proto::parent(&full) != path {
                continue; // the folder itself, or an item that is not directly in it
            }
            let name = proto::file_name(&full).to_string();
            if good_name(&name) {
                out.push(entry(name, p));
            }
        }
        Ok(out)
    }

    async fn stat(&self, path: &str) -> Res<Entry> {
        let props = self.propfind(path, "0").await?;
        let p = props.first().ok_or_else(RError::not_found)?;
        Ok(entry(proto::file_name(path).to_string(), p))
    }

    async fn open_read(&self, path: &str, offset: u64) -> Res<Reader> {
        let mut r = self.req(Method::GET, path);
        if offset > 0 {
            r = r.header("Range", format!("bytes={offset}-"));
        }
        let resp = r.send().await.map_err(http_err)?;
        let s = resp.status();
        if !s.is_success() {
            return Err(status_err(s));
        }
        if offset > 0 && s != StatusCode::PARTIAL_CONTENT {
            return Err(RError::unsupported()); // the server sent the whole file: a resume would be wrong
        }
        let stream = resp.bytes_stream().map_err(std::io::Error::other);
        Ok(Box::pin(tokio_util::io::StreamReader::new(stream)))
    }

    async fn put(&self, path: &str, src: &Path, size: u64) -> Res<()> {
        let f = tokio::fs::File::open(src).await?;
        let body = reqwest::Body::wrap_stream(tokio_util::io::ReaderStream::new(f));
        let resp = self
            .req(Method::PUT, path)
            .header("Content-Length", size)
            .body(body)
            .send()
            .await
            .map_err(http_err)?;
        if !resp.status().is_success() {
            return Err(status_err(resp.status()));
        }
        Ok(())
    }

    async fn mkdir(&self, path: &str) -> Res<()> {
        let m = Method::from_bytes(b"MKCOL").expect("a valid method");
        let resp = self.req(m, path).send().await.map_err(http_err)?;
        match resp.status() {
            StatusCode::METHOD_NOT_ALLOWED => Err(RError::new(proto::E_EXISTS, "An item with this name already exists.")),
            s if s.is_success() => Ok(()),
            s => Err(status_err(s)),
        }
    }

    async fn remove(&self, path: &str, is_dir: bool) -> Res<()> {
        // DELETE of a collection removes everything in it; for a folder that must be empty, check first.
        if is_dir && !self.list(path).await?.is_empty() {
            return Err(RError::new(proto::E_EXISTS, "The folder is not empty."));
        }
        let resp = self.req(Method::DELETE, path).send().await.map_err(http_err)?;
        whole(resp.status())
    }

    async fn remove_tree(&self, path: &str) -> Option<Res<()>> {
        Some(match self.req(Method::DELETE, path).send().await {
            Ok(r) => whole(r.status()),
            Err(e) => Err(http_err(e)),
        })
    }

    async fn rename(&self, from: &str, to: &str) -> Res<()> {
        let m = Method::from_bytes(b"MOVE").expect("a valid method");
        let resp = self
            .req(m, from)
            .header("Destination", self.url(to))
            .header("Overwrite", "F")
            .send()
            .await
            .map_err(http_err)?;
        whole(resp.status())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn multistatus() {
        let xml = r#"<?xml version="1.0"?><d:multistatus xmlns:d="DAV:">
<d:response><d:href>/dav/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype></d:prop></d:propstat></d:response>
<d:response><d:href>http://h/dav/a%20b.txt</d:href><d:propstat><d:prop><d:resourcetype/><d:getcontentlength>12</d:getcontentlength><d:getlastmodified>Sun, 06 Nov 1994 08:49:37 GMT</d:getlastmodified></d:prop></d:propstat></d:response>
<d:response><d:href>/dav/sub/</d:href><d:propstat><d:prop><d:resourcetype><d:collection></d:collection></d:resourcetype></d:prop></d:propstat></d:response>
</d:multistatus>"#;
        let p = parse_multistatus(xml);
        assert_eq!(p.len(), 3);
        assert!(p[0].dir);
        assert_eq!(href_path(&p[1].href), "/dav/a b.txt");
        assert_eq!(p[1].size, 12);
        assert_eq!(p[1].mtime, 784111777000);
        assert!(p[2].dir);
        assert_eq!(href_path(&p[2].href), "/dav/sub");
    }

    #[test]
    fn end_of_a_delete() {
        assert!(whole(StatusCode::NO_CONTENT).is_ok() && whole(StatusCode::CREATED).is_ok());
        assert_eq!(whole(StatusCode::MULTI_STATUS).unwrap_err().code, proto::E_DENIED);
        assert_eq!(whole(StatusCode::NOT_FOUND).unwrap_err().code, proto::E_NOT_FOUND);
    }

    #[test]
    fn paths() {
        assert_eq!(encode_path("/a b/ä"), "/a%20b/%C3%A4");
        assert_eq!(encode_path("/"), "/");
    }
}
