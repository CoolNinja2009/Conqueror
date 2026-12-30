//! The link scan of an HTML page (docs/plans/m12-downloads.md, section 3). It reads tags and attributes only; it
//! runs no script and builds no document tree, so a hostile page can only give it text.

use url::Url;

/// The most links that a scan keeps.
pub const MAX_LINKS: usize = 1000;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Link {
    pub url: String,
    /// "video", "audio", "image", "archive", "document", "program", "torrent", "file" (another extension), "page",
    /// or "found" (the video
    /// that yt-dlp's generic extractor found; url is then "ytdlp:<page>").
    pub kind: String,
    pub name: String,
}

const KINDS: &[(&str, &[&str])] = &[
    ("video", &["mp4", "mkv", "webm", "mov", "avi", "m4v", "ts", "flv", "wmv", "mpg", "mpeg", "3gp", "ogv"]),
    ("audio", &["mp3", "m4a", "flac", "wav", "ogg", "opus", "aac", "wma", "alac", "aiff"]),
    ("image", &["jpg", "jpeg", "png", "gif", "webp", "avif", "bmp", "svg", "tif", "tiff", "heic", "ico"]),
    ("archive", &["zip", "7z", "rar", "tar", "gz", "tgz", "xz", "bz2", "zst", "iso", "img", "cab"]),
    ("document", &["pdf", "epub", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "odt", "ods", "txt", "csv", "rtf"]),
    ("program", &["exe", "msi", "msix", "msixbundle", "appx", "apk", "dmg", "pkg", "deb", "rpm", "appimage"]),
    ("torrent", &["torrent"]),
];

/// The order of the kinds in the list.
fn rank(kind: &str) -> usize {
    ["found", "video", "audio", "image", "archive", "document", "program", "torrent", "file", "page"]
        .iter()
        .position(|k| *k == kind)
        .unwrap_or(10)
}

/// The kind of a link from the extension of its path.
pub fn kind_of(u: &Url) -> &'static str {
    if u.scheme() == "magnet" {
        return "torrent";
    }
    let name = u.path_segments().and_then(|mut s| s.next_back()).unwrap_or("");
    let Some((_, ext)) = name.rsplit_once('.') else { return "page" };
    let ext = ext.to_ascii_lowercase();
    for (kind, exts) in KINDS {
        if exts.contains(&ext.as_str()) {
            return kind;
        }
    }
    // Pages of a web server, and names with a dot that is not an extension ("v1.2", "example.com").
    const PAGES: &[&str] = &["html", "htm", "xhtml", "shtml", "php", "asp", "aspx", "jsp", "cgi", "pl", "cfm"];
    let short = (1..=5).contains(&ext.len()) && ext.bytes().all(|b| b.is_ascii_alphanumeric());
    if PAGES.contains(&ext.as_str()) || !short || ext.bytes().all(|b| b.is_ascii_digit()) {
        return "page";
    }
    "file"
}

/// The last part of the path, without percent codes, or the host.
pub fn name_of(u: &Url) -> String {
    if u.scheme() == "magnet" {
        for (k, v) in u.query_pairs() {
            if k == "dn" && !v.is_empty() {
                return v.into_owned();
            }
        }
        return "Torrent".into();
    }
    let last = u.path_segments().and_then(|mut s| s.next_back()).unwrap_or("");
    let decoded = percent_encoding::percent_decode_str(last).decode_utf8_lossy().into_owned();
    if decoded.is_empty() {
        u.host_str().unwrap_or("").to_owned()
    } else {
        decoded
    }
}

/// Decodes the few character references that occur in URLs.
fn unescape(v: &str) -> String {
    v.replace("&amp;", "&").replace("&#38;", "&").replace("&quot;", "\"").replace("&#39;", "'").replace("&lt;", "<").replace("&gt;", ">")
}

/// The attributes of one tag: (name in lowercase, value).
fn attrs(tag: &str) -> Vec<(String, String)> {
    let b = tag.as_bytes();
    let mut out = Vec::new();
    // Skip the tag name.
    let mut i = 0;
    while i < b.len() && !b[i].is_ascii_whitespace() {
        i += 1;
    }
    while i < b.len() {
        while i < b.len() && (b[i].is_ascii_whitespace() || b[i] == b'/') {
            i += 1;
        }
        let start = i;
        while i < b.len() && !b[i].is_ascii_whitespace() && b[i] != b'=' && b[i] != b'/' {
            i += 1;
        }
        let name = tag[start..i].to_ascii_lowercase();
        while i < b.len() && b[i].is_ascii_whitespace() {
            i += 1;
        }
        if i < b.len() && b[i] == b'=' {
            i += 1;
            while i < b.len() && b[i].is_ascii_whitespace() {
                i += 1;
            }
            let value = if i < b.len() && (b[i] == b'"' || b[i] == b'\'') {
                let q = b[i];
                i += 1;
                let s = i;
                while i < b.len() && b[i] != q {
                    i += 1;
                }
                let v = &tag[s..i];
                i += 1;
                v
            } else {
                let s = i;
                while i < b.len() && !b[i].is_ascii_whitespace() {
                    i += 1;
                }
                &tag[s..i]
            };
            if !name.is_empty() {
                out.push((name, unescape(value.trim())));
            }
        } else if !name.is_empty() {
            out.push((name, String::new()));
        } else {
            i += 1;
        }
    }
    out
}

/// The links to files on a page. `page` is the address of the page (after redirects).
pub fn scan(html: &str, page: &Url) -> Vec<Link> {
    let mut base = page.clone();
    let mut found: Vec<Url> = Vec::new();
    let mut rest = html;
    'page: while let Some(lt) = rest.find('<') {
        rest = &rest[lt + 1..];
        // Comments, and the text of scripts and styles, have no links to keep.
        if rest.starts_with("!--") {
            match rest.find("-->") {
                Some(e) => {
                    rest = &rest[e + 3..];
                    continue;
                }
                None => break,
            }
        }
        let Some(gt) = rest.find('>') else { break };
        let tag = &rest[..gt];
        rest = &rest[gt + 1..];
        let lower: String = tag.chars().take(8).collect::<String>().to_ascii_lowercase();
        for skip in ["script", "style"] {
            if lower.starts_with(skip) && !tag.ends_with('/') {
                let end = format!("</{skip}");
                if let Some(e) = find_ci(rest, &end) {
                    rest = &rest[e..];
                }
            }
        }
        let a = attrs(tag);
        let get = |n: &str| a.iter().find(|(k, _)| k == n).map(|(_, v)| v.as_str());
        if lower.starts_with("base") {
            if let Some(h) = get("href").and_then(|h| page.join(h).ok()) {
                base = h;
            }
            continue;
        }
        let mut values: Vec<&str> = Vec::new();
        for n in ["href", "src", "data-src", "poster"] {
            if let Some(v) = get(n) {
                values.push(v);
            }
        }
        if lower.starts_with("meta") {
            let prop = get("property").or_else(|| get("name")).unwrap_or("");
            if matches!(prop, "og:video" | "og:video:url" | "og:video:secure_url" | "og:audio" | "og:image") {
                if let Some(c) = get("content") {
                    values.push(c);
                }
            }
        }
        for v in values {
            if v.is_empty() || v.starts_with('#') || v.len() > 4096 {
                continue;
            }
            let Ok(mut u) = base.join(v) else { continue };
            if !matches!(u.scheme(), "http" | "https" | "ftp" | "magnet") {
                continue;
            }
            u.set_fragment(None);
            if !found.contains(&u) {
                found.push(u);
            }
            if found.len() >= MAX_LINKS * 4 {
                break 'page;
            }
        }
    }
    let page_no_frag = {
        let mut p = page.clone();
        p.set_fragment(None);
        p
    };
    let mut links: Vec<Link> = found
        .into_iter()
        .filter(|u| *u != page_no_frag)
        .map(|u| Link { kind: kind_of(&u).to_owned(), name: name_of(&u), url: u.to_string() })
        .collect();
    // A stable sort keeps the order of the page within a kind.
    links.sort_by_key(|l| rank(&l.kind));
    links.truncate(MAX_LINKS);
    links
}

fn find_ci(hay: &str, needle: &str) -> Option<usize> {
    let h = hay.as_bytes();
    let n = needle.as_bytes();
    if n.is_empty() || h.len() < n.len() {
        return None;
    }
    (0..=h.len() - n.len()).find(|&i| h[i..i + n.len()].eq_ignore_ascii_case(n))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn finds_and_sorts_links() {
        let page = Url::parse("https://example.com/dir/page.html").unwrap();
        let html = r##"<html><head><meta property="og:video" content="/v/clip.mp4">
            <script>var a = "<a href='x.zip'>";</script><style>a{}</style></head>
            <body><!-- <a href="hidden.iso"> -->
            <a href="setup.exe">Setup</a> <a href='../music/song.mp3'>x</a>
            <a href=other.html>other</a> <img src="pic.JPG"> <a href="#top">top</a>
            <a href="magnet:?xt=urn:btih:abc&amp;dn=Big+File">m</a> <a href="javascript:alert(1)">j</a>
            <a href="setup.exe#again">dup</a> <a href="page.html">self</a>
            <a href="https://cdn.example.com/a%20b.pdf?x=1">doc</a> <a href="data.bin">bin</a>
            <a href="/v1.2">version</a> <a href="index.php?id=4">php</a></body></html>"##;
        let l = scan(html, &page);
        let got: Vec<(&str, &str)> = l.iter().map(|l| (l.kind.as_str(), l.name.as_str())).collect();
        assert_eq!(
            got,
            vec![
                ("video", "clip.mp4"),
                ("audio", "song.mp3"),
                ("image", "pic.JPG"),
                ("document", "a b.pdf"),
                ("program", "setup.exe"),
                ("torrent", "Big File"),
                ("file", "data.bin"),
                ("page", "other.html"),
                ("page", "v1.2"),
                ("page", "index.php"),
            ]
        );
        assert_eq!(l[0].url, "https://example.com/v/clip.mp4");
        assert_eq!(l[1].url, "https://example.com/music/song.mp3");
    }

    #[test]
    fn base_href_and_bad_input() {
        let page = Url::parse("https://example.com/a/").unwrap();
        let l = scan(r#"<base href="https://files.example.org/x/"><a href="f.7z">"#, &page);
        assert_eq!(l[0].url, "https://files.example.org/x/f.7z");
        // Cut tags, quotes that do not close and lone brackets give no panic.
        for bad in ["<a href=\"x.zip", "<", "<a", "<!--", "<script>", "<a href='>'>", "<a =x>", "< >"] {
            let _ = scan(bad, &page);
        }
    }

    #[test]
    fn names() {
        let u = Url::parse("https://example.com/").unwrap();
        assert_eq!(name_of(&u), "example.com");
        let u = Url::parse("magnet:?xt=urn:btih:abc").unwrap();
        assert_eq!(name_of(&u), "Torrent");
        assert_eq!(kind_of(&u), "torrent");
    }
}
