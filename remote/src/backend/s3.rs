//! S3-compatible storage (AWS S3, MinIO, Wasabi, Backblaze B2, Cloudflare R2 and others) with path-style URLs and
//! Signature Version 4. A location is one bucket: s3://endpoint/bucket (HTTPS) or s3+http://endpoint/bucket for a
//! local test server. The region comes from ?region= (default us-east-1). The access key id is the user name and
//! the secret access key is the password.
//!
//! The spec allows object_store or the AWS SDK. Both bring a second TLS crypto library (aws-lc) and a long C
//! build; the few calls that a file manager needs fit in this file instead.

use std::path::Path;

use async_trait::async_trait;
use futures::TryStreamExt;
use hmac::{Hmac, Mac};
use percent_encoding::utf8_percent_encode;
use quick_xml::events::Event;
use reqwest::{Method, StatusCode};
use sha2::{Digest, Sha256};

use super::dav::{http_err, PART};
use super::{good_name, Backend, RError, Reader, Res};
use crate::open::{Cred, OpenErr, Target};
use crate::proto::{self, Entry};

const UNSIGNED: &str = "UNSIGNED-PAYLOAD";
/// The largest single PUT that S3 takes. Bigger files need a multipart upload, which this backend does not do yet.
/// Files larger than this go in parts (a single PUT can carry 5 GB at most).
const MULTIPART_FROM: u64 = 1 << 30;
const MAX_PARTS: u64 = 10_000;

pub struct S3 {
    http: reqwest::Client,
    origin: String,
    host: String,
    bucket: String,
    region: String,
    key: Option<(String, String)>,
}

fn hmac(key: &[u8], data: &str) -> Vec<u8> {
    let mut m = Hmac::<Sha256>::new_from_slice(key).expect("HMAC takes a key of any length");
    m.update(data.as_bytes());
    m.finalize().into_bytes().to_vec()
}

fn enc(s: &str) -> String {
    utf8_percent_encode(s, PART).to_string()
}

/// The Signature Version 4 Authorization header. headers: the headers to sign (lowercase names), host included.
pub fn authorization(
    method: &str,
    uri: &str,
    query: &[(String, String)],
    headers: &[(String, String)],
    payload_hash: &str,
    amz_date: &str,
    region: &str,
    key_id: &str,
    secret: &str,
) -> String {
    let mut q: Vec<(String, String)> = query.iter().map(|(k, v)| (enc(k), enc(v))).collect();
    q.sort();
    let query = q.iter().map(|(k, v)| format!("{k}={v}")).collect::<Vec<_>>().join("&");
    let mut h: Vec<(String, String)> = headers.iter().map(|(k, v)| (k.to_lowercase(), v.trim().to_string())).collect();
    h.sort();
    let canonical_headers: String = h.iter().map(|(k, v)| format!("{k}:{v}\n")).collect();
    let signed = h.iter().map(|(k, _)| k.as_str()).collect::<Vec<_>>().join(";");
    let creq = format!("{method}\n{uri}\n{query}\n{canonical_headers}\n{signed}\n{payload_hash}");
    let date = &amz_date[..8];
    let scope = format!("{date}/{region}/s3/aws4_request");
    let sts = format!("AWS4-HMAC-SHA256\n{amz_date}\n{scope}\n{}", hex::encode(Sha256::digest(creq.as_bytes())));
    let mut k = hmac(format!("AWS4{secret}").as_bytes(), date);
    for part in [region, "s3", "aws4_request"] {
        k = hmac(&k, part);
    }
    let sig = hex::encode(hmac(&k, &sts));
    format!("AWS4-HMAC-SHA256 Credential={key_id}/{scope}, SignedHeaders={signed}, Signature={sig}")
}

fn amz_now() -> String {
    let t = time::OffsetDateTime::now_utc();
    format!(
        "{:04}{:02}{:02}T{:02}{:02}{:02}Z",
        t.year(),
        t.month() as u8,
        t.day(),
        t.hour(),
        t.minute(),
        t.second()
    )
}

fn status_err(s: StatusCode) -> RError {
    match s {
        StatusCode::NOT_FOUND => RError::not_found(),
        StatusCode::UNAUTHORIZED | StatusCode::FORBIDDEN => {
            RError::new(proto::E_AUTH, "The storage refused the access key, or the key has no access.")
        }
        s => RError::new(proto::E_INTERNAL, format!("The storage answered {s}.")),
    }
}

/// "/a/b" -> "a/b"; the folder prefix of "/a" is "a/" and of "/" is "".
fn key(path: &str) -> &str {
    path.trim_start_matches('/')
}
fn prefix(path: &str) -> String {
    if path == "/" {
        String::new()
    } else {
        format!("{}/", key(path))
    }
}

#[derive(Default)]
struct Page {
    files: Vec<(String, u64, i64)>,
    dirs: Vec<String>,
    next: Option<String>,
}

fn parse_list(xml: &str) -> Page {
    let mut r = quick_xml::Reader::from_str(xml);
    let mut page = Page::default();
    let mut path: Vec<String> = Vec::new();
    let (mut k, mut size, mut mtime) = (String::new(), 0u64, 0i64);
    let mut truncated = false;
    let mut text = String::new();
    loop {
        match r.read_event() {
            Ok(Event::Start(e)) => {
                let n = e.local_name().as_ref().to_string();
                if n == "Contents" {
                    (k, size, mtime) = (String::new(), 0, 0);
                }
                path.push(n);
                text.clear();
            }
            Ok(Event::Text(t)) => text.push_str(&t.xml10_content()),
            Ok(Event::GeneralRef(g)) => text.push_str(&super::xml_ref(&g)),
            Ok(Event::End(_)) => {
                let v = text.trim().to_string();
                let parent = path.len().checked_sub(2).and_then(|i| path.get(i)).map(String::as_str);
                match (parent, path.last().map(String::as_str)) {
                    (Some("Contents"), Some("Key")) => k = v,
                    (Some("Contents"), Some("Size")) => size = v.parse().unwrap_or(0),
                    (Some("Contents"), Some("LastModified")) => {
                        mtime = time::OffsetDateTime::parse(&v, &time::format_description::well_known::Rfc3339)
                            .map(|t| (t.unix_timestamp_nanos() / 1_000_000) as i64)
                            .unwrap_or(0)
                    }
                    (Some("CommonPrefixes"), Some("Prefix")) => page.dirs.push(v),
                    (_, Some("IsTruncated")) => truncated = v == "true",
                    (_, Some("NextContinuationToken")) => page.next = Some(v),
                    (_, Some("Contents")) => page.files.push((std::mem::take(&mut k), size, mtime)),
                    _ => {}
                }
                path.pop();
                text.clear();
            }
            Ok(Event::Eof) | Err(_) => break,
            _ => {}
        }
    }
    if !truncated {
        page.next = None;
    }
    page
}

/// The size of one part of a multipart upload: 64 MiB, or more for a file that would need more than 10000 parts.
pub fn part_size(size: u64) -> u64 {
    (64u64 << 20).max(size.div_ceil(MAX_PARTS))
}

/// The text of the first element with this name in an XML answer ("UploadId").
fn xml_text(xml: &str, name: &str) -> Option<String> {
    let mut r = quick_xml::Reader::from_str(xml);
    let mut inside = false;
    let mut out = String::new();
    loop {
        match r.read_event().ok()? {
            Event::Start(e) if *e.local_name().as_ref() == *name => inside = true,
            Event::Text(t) if inside => out.push_str(&t.xml10_content()),
            Event::GeneralRef(g) if inside => out.push_str(&super::xml_ref(&g)),
            Event::End(e) if inside && *e.local_name().as_ref() == *name => return Some(out),
            Event::Eof => return None,
            _ => {}
        }
    }
}

impl S3 {
    /// A multipart upload: a file larger than one PUT can carry. The parts go one after the other. On an error,
    /// the upload is aborted, so the bucket keeps no parts.
    async fn put_parts(&self, path: &str, src: &Path, size: u64) -> Res<()> {
        use tokio::io::{AsyncReadExt, AsyncSeekExt};
        let k = key(path);
        let resp = self
            .req(Method::POST, Some(k), &[("uploads".into(), String::new())], &[("content-length".into(), "0".into())])
            .send()
            .await
            .map_err(http_err)?;
        if !resp.status().is_success() {
            return Err(status_err(resp.status()));
        }
        let text = resp.text().await.map_err(http_err)?;
        let id = xml_text(&text, "UploadId").filter(|s| !s.is_empty()).ok_or_else(|| {
            RError::new(proto::E_PROTOCOL, "The server did not start the upload.")
        })?;
        let run = async {
            let part = part_size(size);
            let mut etags = Vec::new();
            let mut at = 0u64;
            let mut n = 1u32;
            while at < size {
                let len = part.min(size - at);
                let mut f = tokio::fs::File::open(src).await?;
                f.seek(std::io::SeekFrom::Start(at)).await?;
                let body = reqwest::Body::wrap_stream(tokio_util::io::ReaderStream::new(f.take(len)));
                let q = [("partNumber".to_string(), n.to_string()), ("uploadId".to_string(), id.clone())];
                let extra = [("content-length".to_string(), len.to_string())];
                let resp = self.req(Method::PUT, Some(k), &q, &extra).body(body).send().await.map_err(http_err)?;
                if !resp.status().is_success() {
                    return Err(status_err(resp.status()));
                }
                let etag = resp.headers().get("etag").and_then(|v| v.to_str().ok()).unwrap_or("").to_string();
                if etag.is_empty() {
                    return Err(RError::new(proto::E_PROTOCOL, "The server gave no ETag for a part."));
                }
                etags.push(etag);
                at += len;
                n += 1;
            }
            let mut xml = String::from("<CompleteMultipartUpload>");
            for (i, e) in etags.iter().enumerate() {
                let e = e.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;");
                xml += &format!("<Part><PartNumber>{}</PartNumber><ETag>{e}</ETag></Part>", i + 1);
            }
            xml += "</CompleteMultipartUpload>";
            let q = [("uploadId".to_string(), id.clone())];
            let extra = [("content-length".to_string(), xml.len().to_string())];
            let resp = self.req(Method::POST, Some(k), &q, &extra).body(xml).send().await.map_err(http_err)?;
            let status = resp.status();
            let text = resp.text().await.map_err(http_err)?;
            // S3 can answer 200 and give the error in the body.
            if !status.is_success() || text.contains("<Error>") {
                let msg = xml_text(&text, "Message").unwrap_or_else(|| "The server did not complete the upload.".into());
                return Err(RError::new(proto::E_INTERNAL, msg));
            }
            Ok(())
        };
        let r = run.await;
        if r.is_err() {
            let q = [("uploadId".to_string(), id.clone())];
            let _ = self.req(Method::DELETE, Some(k), &q, &[]).send().await;
        }
        r
    }

    /// A signed request. object: the key, or None for the bucket itself.
    fn req(&self, m: Method, object: Option<&str>, query: &[(String, String)], extra: &[(String, String)]) -> reqwest::RequestBuilder {
        let mut uri = format!("/{}", enc(&self.bucket));
        if let Some(o) = object {
            uri.push('/');
            uri.push_str(&o.split('/').map(enc).collect::<Vec<_>>().join("/"));
        }
        let qs: Vec<String> = query.iter().map(|(k, v)| format!("{}={}", enc(k), enc(v))).collect();
        let url = if qs.is_empty() { format!("{}{uri}", self.origin) } else { format!("{}{uri}?{}", self.origin, qs.join("&")) };
        let mut r = self.http.request(m.clone(), url);
        let date = amz_now();
        let mut headers = vec![
            ("host".to_string(), self.host.clone()),
            ("x-amz-content-sha256".to_string(), UNSIGNED.to_string()),
            ("x-amz-date".to_string(), date.clone()),
        ];
        headers.extend(extra.iter().cloned());
        for (k, v) in headers.iter().skip(1) {
            r = r.header(k.as_str(), v.as_str());
        }
        if let Some((id, secret)) = &self.key {
            let auth = authorization(m.as_str(), &uri, query, &headers, UNSIGNED, &date, &self.region, id, secret);
            r = r.header("Authorization", auth);
        }
        r
    }

    async fn list_page(&self, prefix: &str, delimiter: bool, token: Option<&str>, max: Option<u32>) -> Res<Page> {
        let mut q = vec![("list-type".to_string(), "2".to_string()), ("prefix".to_string(), prefix.to_string())];
        if delimiter {
            q.push(("delimiter".into(), "/".into()));
        }
        if let Some(t) = token {
            q.push(("continuation-token".into(), t.into()));
        }
        if let Some(m) = max {
            q.push(("max-keys".into(), m.to_string()));
        }
        let resp = self.req(Method::GET, None, &q, &[]).send().await.map_err(http_err)?;
        if !resp.status().is_success() {
            return Err(status_err(resp.status()));
        }
        let body = resp.bytes().await.map_err(http_err)?;
        Ok(parse_list(&String::from_utf8_lossy(&body)))
    }

    async fn delete_key(&self, k: &str) -> Res<()> {
        let resp = self.req(Method::DELETE, Some(k), &[], &[]).send().await.map_err(http_err)?;
        if !resp.status().is_success() {
            return Err(status_err(resp.status()));
        }
        Ok(())
    }
}

pub async fn open(t: &Target, cred: Option<&Cred>) -> Result<S3, OpenErr> {
    let Some(bucket) = t.first.clone() else {
        return Err(OpenErr::Fail(RError::new(proto::E_BAD_URL, "The address must name a bucket: s3://host/bucket.")));
    };
    let tls = super::tls_config().map_err(OpenErr::Fail)?;
    let http = reqwest::Client::builder()
        .use_preconfigured_tls(tls)
        .connect_timeout(std::time::Duration::from_secs(20))
        .build()
        .map_err(|e| OpenErr::Fail(RError::new(proto::E_INTERNAL, e.to_string())))?;
    let scheme = if t.scheme == "s3+http" { "http" } else { "https" };
    let s3 = S3 {
        http,
        origin: format!("{scheme}://{}", t.authority()),
        host: t.authority(),
        bucket,
        region: t.region.clone().unwrap_or_else(|| "us-east-1".into()),
        key: cred.map(|c| (t.user_or(cred), c.secret.clone())),
    };
    match s3.list_page("", true, None, Some(1)).await {
        Ok(_) => Ok(s3),
        Err(e) if e.code == proto::E_AUTH => Err(OpenErr::Auth { user: t.user_or(cred) }),
        Err(e) => Err(OpenErr::Fail(e)),
    }
}

#[async_trait]
impl Backend for S3 {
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
        let pre = prefix(path);
        let mut out = Vec::new();
        let mut token: Option<String> = None;
        loop {
            let page = self.list_page(&pre, true, token.as_deref(), None).await?;
            for (k, size, mtime) in &page.files {
                let name = &k[pre.len().min(k.len())..];
                if good_name(name) {
                    out.push(Entry { name: name.to_string(), kind: proto::KIND_FILE, size: *size, mtime: *mtime, flags: 0 });
                }
            }
            for d in &page.dirs {
                let name = d[pre.len().min(d.len())..].trim_end_matches('/');
                if good_name(name) {
                    out.push(Entry { name: name.to_string(), kind: proto::KIND_DIR, size: 0, mtime: 0, flags: 0 });
                }
            }
            match page.next {
                Some(t) => token = Some(t),
                None => break,
            }
        }
        Ok(out)
    }

    async fn stat(&self, path: &str) -> Res<Entry> {
        let name = proto::file_name(path).to_string();
        let dir = Entry { name: name.clone(), kind: proto::KIND_DIR, size: 0, mtime: 0, flags: 0 };
        if path == "/" {
            return Ok(dir);
        }
        let resp = self.req(Method::HEAD, Some(key(path)), &[], &[]).send().await.map_err(http_err)?;
        if resp.status().is_success() {
            // The header: content_length() is the size of the body, and an answer to HEAD has none.
            let size = resp.headers().get("content-length").and_then(|v| v.to_str().ok()).and_then(|v| v.parse().ok()).unwrap_or(0);
            let mtime = resp
                .headers()
                .get("last-modified")
                .and_then(|v| v.to_str().ok())
                .and_then(|v| httpdate::parse_http_date(v).ok())
                .map(super::ms)
                .unwrap_or(0);
            return Ok(Entry { name, kind: proto::KIND_FILE, size, mtime, flags: 0 });
        }
        if resp.status() != StatusCode::NOT_FOUND {
            return Err(status_err(resp.status()));
        }
        // No object: a folder when any key starts with "path/".
        let page = self.list_page(&prefix(path), false, None, Some(1)).await?;
        if page.files.is_empty() && page.dirs.is_empty() {
            return Err(RError::not_found());
        }
        Ok(dir)
    }

    async fn open_read(&self, path: &str, offset: u64) -> Res<Reader> {
        let mut extra = Vec::new();
        if offset > 0 {
            extra.push(("range".to_string(), format!("bytes={offset}-")));
        }
        let resp = self.req(Method::GET, Some(key(path)), &[], &extra).send().await.map_err(http_err)?;
        if !resp.status().is_success() {
            return Err(status_err(resp.status()));
        }
        if offset > 0 && resp.status() != StatusCode::PARTIAL_CONTENT {
            return Err(RError::unsupported()); // the storage sent the whole file: a resume would be wrong
        }
        let stream = resp.bytes_stream().map_err(std::io::Error::other);
        Ok(Box::pin(tokio_util::io::StreamReader::new(stream)))
    }

    async fn put(&self, path: &str, src: &Path, size: u64) -> Res<()> {
        if size > MULTIPART_FROM {
            return self.put_parts(path, src, size).await;
        }
        let f = tokio::fs::File::open(src).await?;
        let body = reqwest::Body::wrap_stream(tokio_util::io::ReaderStream::new(f));
        let extra = [("content-length".to_string(), size.to_string())];
        let resp = self.req(Method::PUT, Some(key(path)), &[], &extra).body(body).send().await.map_err(http_err)?;
        if !resp.status().is_success() {
            return Err(status_err(resp.status()));
        }
        Ok(())
    }

    async fn mkdir(&self, path: &str) -> Res<()> {
        let extra = [("content-length".to_string(), "0".to_string())];
        let resp = self.req(Method::PUT, Some(&prefix(path)), &[], &extra).send().await.map_err(http_err)?;
        if !resp.status().is_success() {
            return Err(status_err(resp.status()));
        }
        Ok(())
    }

    async fn remove(&self, path: &str, is_dir: bool) -> Res<()> {
        if is_dir {
            // A folder is only a prefix: remove its marker object, if it has one.
            let page = self.list_page(&prefix(path), false, None, Some(2)).await?;
            if page.files.iter().any(|(k, _, _)| *k != prefix(path)) {
                return Err(RError::new(proto::E_EXISTS, "The folder is not empty."));
            }
            return self.delete_key(&prefix(path)).await;
        }
        self.delete_key(key(path)).await
    }

    async fn remove_tree(&self, path: &str) -> Option<Res<()>> {
        let pre = prefix(path);
        let run = async {
            let mut token: Option<String> = None;
            loop {
                let page = self.list_page(&pre, false, token.as_deref(), None).await?;
                for (k, _, _) in &page.files {
                    self.delete_key(k).await?;
                }
                match page.next {
                    Some(t) => token = Some(t),
                    None => break,
                }
            }
            Ok(())
        };
        Some(run.await)
    }

    async fn rename(&self, from: &str, to: &str) -> Res<()> {
        let e = self.stat(from).await?;
        if e.kind == proto::KIND_DIR {
            return Err(RError::new(proto::E_UNSUPPORTED, "Folders in S3 storage can not be renamed."));
        }
        if self.stat(to).await.is_ok() {
            return Err(RError::new(proto::E_EXISTS, "An item with this name already exists."));
        }
        let source = format!("/{}/{}", enc(&self.bucket), key(from).split('/').map(enc).collect::<Vec<_>>().join("/"));
        let extra = [("x-amz-copy-source".to_string(), source)];
        let resp = self.req(Method::PUT, Some(key(to)), &[], &extra).send().await.map_err(http_err)?;
        if !resp.status().is_success() {
            return Err(status_err(resp.status()));
        }
        // S3 can answer 200 and give the error in the body.
        let text = resp.text().await.map_err(http_err)?;
        if text.contains("<Error>") {
            let msg = xml_text(&text, "Message").unwrap_or_else(|| "The storage did not copy the file.".into());
            return Err(RError::new(proto::E_INTERNAL, msg));
        }
        // The copy is complete (S3 answers after the copy): only now remove the source.
        self.delete_key(key(from)).await
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parts() {
        assert_eq!(part_size(2 << 30), 64 << 20);
        let big = 5u64 << 40; // 5 TiB, the largest S3 object
        assert!(big.div_ceil(part_size(big)) <= MAX_PARTS);
        let xml = "<InitiateMultipartUploadResult><Bucket>b</Bucket><UploadId>a&amp;b</UploadId></InitiateMultipartUploadResult>";
        assert_eq!(xml_text(xml, "UploadId").as_deref(), Some("a&b"));
        assert_eq!(xml_text(xml, "Nothing"), None);
    }

    /// The "GET Object" example of the AWS Signature Version 4 documentation.
    #[test]
    fn aws_example() {
        let empty = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
        let headers = vec![
            ("host".to_string(), "examplebucket.s3.amazonaws.com".to_string()),
            ("range".to_string(), "bytes=0-9".to_string()),
            ("x-amz-content-sha256".to_string(), empty.to_string()),
            ("x-amz-date".to_string(), "20130524T000000Z".to_string()),
        ];
        let a = authorization(
            "GET",
            "/test.txt",
            &[],
            &headers,
            empty,
            "20130524T000000Z",
            "us-east-1",
            "AKIAIOSFODNN7EXAMPLE",
            "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY",
        );
        assert!(a.ends_with("Signature=f0e8bdb87c964420e857bd35b5d6ed310bd44f0170aba48dd91039c6036bdb41"), "{a}");
        assert!(a.contains("SignedHeaders=host;range;x-amz-content-sha256;x-amz-date"));
    }

    #[test]
    fn list_xml() {
        let xml = r#"<ListBucketResult><IsTruncated>true</IsTruncated><Contents><Key>a/x&amp; y.txt</Key><Size>5</Size><LastModified>2020-01-02T03:04:05.000Z</LastModified></Contents><CommonPrefixes><Prefix>a/sub/</Prefix></CommonPrefixes><NextContinuationToken>tok</NextContinuationToken></ListBucketResult>"#;
        let p = parse_list(xml);
        assert_eq!(p.files, vec![("a/x& y.txt".to_string(), 5, 1577934245000)]);
        assert_eq!(p.dirs, vec!["a/sub/".to_string()]);
        assert_eq!(p.next.as_deref(), Some("tok"));
    }
}
