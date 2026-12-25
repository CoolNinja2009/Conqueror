//! The tokens of an image in a tool result: its size from the first bytes of the file, and the rule of the API (patches of
//! 28 x 28 pixels, with a limit for each model). <https://platform.claude.com/docs/en/build-with-claude/vision>

/// The first bytes of a base64 text. It stops at a character that is not base64.
fn base64_head(text: &str, most: usize) -> Vec<u8> {
    let mut out = Vec::new();
    let (mut bits, mut n) = (0u32, 0);
    for c in text.bytes() {
        let v = match c {
            b'A'..=b'Z' => c - b'A',
            b'a'..=b'z' => c - b'a' + 26,
            b'0'..=b'9' => c - b'0' + 52,
            b'+' => 62,
            b'/' => 63,
            _ => break,
        };
        bits = bits << 6 | u32::from(v);
        n += 6;
        if n >= 8 {
            n -= 8;
            out.push((bits >> n) as u8);
            if out.len() >= most {
                break;
            }
        }
    }
    out
}

/// Width and height from the start of a PNG, GIF, WebP or JPEG file.
fn size_of(b: &[u8]) -> Option<(u32, u32)> {
    let be16 = |i: usize| Some(u32::from(*b.get(i)?) << 8 | u32::from(*b.get(i + 1)?));
    let le16 = |i: usize| Some(u32::from(*b.get(i + 1)?) << 8 | u32::from(*b.get(i)?));
    let le24 = |i: usize| Some(le16(i)? | u32::from(*b.get(i + 2)?) << 16);
    if b.starts_with(b"\x89PNG\r\n\x1a\n") {
        return Some((be16(16)? << 16 | be16(18)?, be16(20)? << 16 | be16(22)?));
    }
    if b.starts_with(b"GIF8") {
        return Some((le16(6)?, le16(8)?));
    }
    if b.starts_with(b"RIFF") && b.get(8..12)? == b"WEBP" {
        return match b.get(12..16)? {
            b"VP8X" => Some((le24(24)? + 1, le24(27)? + 1)),
            b"VP8L" => {
                let v = le16(21)? | le16(23)? << 16;
                Some(((v & 0x3FFF) + 1, (v >> 14 & 0x3FFF) + 1))
            }
            b"VP8 " => Some((le16(26)? & 0x3FFF, le16(28)? & 0x3FFF)),
            _ => None,
        };
    }
    if b.starts_with(&[0xFF, 0xD8]) {
        let mut i = 2;
        loop {
            if *b.get(i)? != 0xFF {
                return None;
            }
            match *b.get(i + 1)? {
                0xFF => i += 1,
                0xC0..=0xC3 | 0xC5..=0xC7 | 0xC9..=0xCB | 0xCD..=0xCF => return Some((be16(i + 7)?, be16(i + 5)?)),
                _ => i += 2 + be16(i + 2)? as usize,
            }
        }
    }
    None
}

/// Width and height of a base64 image. A JPEG file can have much data before its size.
pub fn size_of_base64(text: &str) -> Option<(u32, u32)> {
    size_of(&base64_head(text, 32)).or_else(|| size_of(&base64_head(text, 256 << 10))).filter(|(w, h)| *w > 0 && *h > 0)
}

/// Claude 4.7 and later models read images with a higher resolution.
fn high_resolution(model: &str) -> bool {
    let mut n = model.split('-').skip(2).map_while(|p| p.parse::<u32>().ok().filter(|v| *v < 100));
    let major = n.next().unwrap_or(0);
    (major, n.next().unwrap_or(0)) >= (4, 7)
}

/// The tokens of an image. An image above a limit of the model becomes smaller first.
pub fn tokens(model: Option<&str>, (w, h): (u32, u32)) -> u64 {
    let (edge, most) = if model.is_some_and(high_resolution) { (2576, 4784) } else { (1568, 1568) };
    let (long, short) = (u64::from(w.max(h)), u64::from(w.min(h)));
    let at = |l: u64| {
        let s = ((l * short + long / 2) / long.max(1)).max(1);
        l.div_ceil(28) * s.div_ceil(28)
    };
    let mut l = long.min(edge);
    while l > 1 && at(l) > most {
        l -= 1;
    }
    at(l)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The examples of the documentation.
    #[test]
    fn tokens_of_the_documented_sizes() {
        for (size, standard, high) in [((200, 200), 64, 64), ((1000, 1000), 1296, 1296), ((1092, 1092), 1521, 1521), ((1920, 1080), 1560, 2691),
                                       ((2000, 1500), 1564, 3888), ((3840, 2160), 1560, 4784)] {
            assert_eq!(tokens(Some("claude-haiku-4-5-20251001"), size), standard, "{size:?}");
            assert_eq!(tokens(Some("claude-opus-5-6"), size), high, "{size:?}");
        }
        assert!(high_resolution("claude-opus-4-7") && high_resolution("claude-sonnet-5") && high_resolution("claude-opus-5-20260101"));
        assert!(!high_resolution("claude-opus-4-6") && !high_resolution("claude-opus-4-20250514") && !high_resolution("other"));
    }

    #[test]
    fn sizes_from_file_heads() {
        assert_eq!(size_of_base64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP4z8AAAAMBAQDJ/pLvAAAAAElFTkSuQmCC"), Some((1, 1)));
        assert_eq!(size_of(b"GIF89a\x40\x01\xF0\x00"), Some((320, 240)));
        assert_eq!(size_of(&[0xFF, 0xD8, 0xFF, 0xE0, 0, 4, 1, 2, 0xFF, 0xC0, 0, 17, 8, 0, 100, 0, 200, 3]), Some((200, 100)));
        assert_eq!(size_of(&[0xFF, 0xD8, 0xFF, 0xE0, 0xFF]), None, "a cut file");
        assert_eq!(size_of_base64("not an image"), None);
        assert_eq!(size_of_base64(""), None);
    }
}
