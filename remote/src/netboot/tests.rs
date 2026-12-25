//! Each socket is on 127.0.0.1 with a free port. No packet goes to a network.

use std::net::Ipv4Addr;
use std::path::PathBuf;
use std::time::Duration;

use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::{TcpStream, UdpSocket};

use super::*;

const LOCAL: Ipv4Addr = Ipv4Addr::LOCALHOST;

fn bytes(n: usize, seed: u8) -> Vec<u8> {
    (0..n).map(|i| (i as u8).wrapping_mul(31).wrapping_add((i >> 8) as u8).wrapping_add(seed)).collect()
}

// ---- a small rescue image in memory: GPT with one EFI partition of FAT32 -----------------------------------------------

struct Img {
    data: Vec<u8>,
    fat: Vec<u32>,
}

impl Img {
    /// Puts the bytes into clusters of 512 bytes. Every second cluster stays free, so a file has more than one range.
    fn store(&mut self, b: &[u8]) -> u32 {
        let mut chain = Vec::new();
        for part in b.chunks(512) {
            let c = self.fat.len() as u32;
            self.fat.push(0);
            chain.push(c);
            let mut s = part.to_vec();
            s.resize(512, 0);
            self.data.extend(s);
            if chain.len() % 3 == 0 {
                self.fat.push(0);
                self.data.extend([0xEE; 512]);
            }
        }
        for (i, &c) in chain.iter().enumerate() {
            self.fat[c as usize] = chain.get(i + 1).copied().unwrap_or(0x0FFF_FFFF);
        }
        chain.first().copied().unwrap_or(0)
    }
}

fn entry(name: &str, folder: bool, cluster: u32, size: u32, short: u8) -> Vec<u8> {
    let mut out = Vec::new();
    let mut wide: Vec<u16> = name.encode_utf16().collect();
    wide.push(0);
    while wide.len() % 13 != 0 {
        wide.push(0xFFFF);
    }
    let parts = wide.len() / 13;
    for p in (0..parts).rev() {
        let mut e = [0u8; 32];
        e[0] = (p as u8 + 1) | if p == parts - 1 { 0x40 } else { 0 };
        e[11] = 0x0F;
        for (i, at) in [1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30].into_iter().enumerate() {
            e[at..at + 2].copy_from_slice(&wide[p * 13 + i].to_le_bytes());
        }
        out.extend(e);
    }
    let mut e = [b' '; 32];
    e[0] = b'F';
    e[1] = short;
    e[11] = if folder { 0x10 } else { 0x20 };
    e[12..].fill(0);
    e[20..22].copy_from_slice(&((cluster >> 16) as u16).to_le_bytes());
    e[26..28].copy_from_slice(&(cluster as u16).to_le_bytes());
    e[28..32].copy_from_slice(&size.to_le_bytes());
    out.extend(e);
    out
}

fn image(files: &[(&str, Vec<u8>)]) -> Vec<u8> {
    let mut img = Img { data: Vec::new(), fat: vec![0x0FFF_FFF8, 0x0FFF_FFFF] };
    let folder = |img: &mut Img, prefix: &str, files: &[(&str, Vec<u8>)]| -> u32 {
        fn make(img: &mut Img, prefix: &str, files: &[(&str, Vec<u8>)]) -> u32 {
            let mut list = Vec::new();
            let mut seen = Vec::new();
            for (path, body) in files {
                let Some(rest) = path.strip_prefix(prefix) else { continue };
                let short = list.len() as u8;
                match rest.split_once('/') {
                    None => {
                        let c = img.store(body);
                        list.extend(entry(rest, false, c, body.len() as u32, short));
                    }
                    Some((dir, _)) if !seen.contains(&dir) => {
                        seen.push(dir);
                        let c = make(img, &format!("{prefix}{dir}/"), files);
                        list.extend(entry(dir, true, c, 0, short));
                    }
                    _ => {}
                }
            }
            img.store(&list)
        }
        make(img, prefix, files)
    };
    let root = folder(&mut img, "", files);

    let fat_sectors = (img.fat.len() * 4).div_ceil(512);
    let mut boot = vec![0u8; 32 * 512];
    boot[11..13].copy_from_slice(&512u16.to_le_bytes());
    boot[13] = 1;
    boot[14..16].copy_from_slice(&32u16.to_le_bytes());
    boot[16] = 1;
    boot[36..40].copy_from_slice(&(fat_sectors as u32).to_le_bytes());
    boot[44..48].copy_from_slice(&root.to_le_bytes());
    boot[510..512].copy_from_slice(&0xAA55u16.to_le_bytes());

    let start = 64usize;
    let mut out = vec![0u8; start * 512];
    out[512..520].copy_from_slice(b"EFI PART");
    out[512 + 72..512 + 80].copy_from_slice(&2u64.to_le_bytes());
    out[512 + 80..512 + 84].copy_from_slice(&4u32.to_le_bytes());
    out[512 + 84..512 + 88].copy_from_slice(&128u32.to_le_bytes());
    out[1024..1040].copy_from_slice(&[0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b]);
    out[1024 + 32..1024 + 40].copy_from_slice(&(start as u64).to_le_bytes());
    out.extend(boot);
    let mut table: Vec<u8> = img.fat.iter().flat_map(|v| v.to_le_bytes()).collect();
    table.resize(fat_sectors * 512, 0);
    out.extend(table);
    out.extend(img.data);
    out
}

fn rescue_files() -> Vec<(&'static str, Vec<u8>)> {
    vec![
        ("EFI/BOOT/BOOTX64.EFI", bytes(1000, 1)),
        ("EFI/BOOT/mmx64.efi", bytes(10, 2)),
        ("netboot/grubnetx64.efi", bytes(5000, 3)),
        ("live/vmlinuz", bytes(70_000 * 8, 4)),
        ("live/initrd.img", bytes(3 * 1468, 5)),
        ("live/filesystem.squashfs", bytes(400_000, 6)),
    ]
}

struct Dir(PathBuf);
impl Drop for Dir {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}
fn dir() -> Dir {
    let d = std::env::temp_dir().join(format!("cq-netboot-{}", random_hex(8).unwrap()));
    std::fs::create_dir_all(&d).unwrap();
    Dir(d)
}

fn config(d: &Dir, files: &[(&str, Vec<u8>)], with_image: bool) -> Config {
    let rescue = d.0.join("rescue.img");
    std::fs::write(&rescue, image(files)).unwrap();
    let disk = d.0.join("my disk (1).cqimg");
    std::fs::write(&disk, bytes(200_000, 9)).unwrap();
    Config { ip: LOCAL, mask: Ipv4Addr::new(255, 0, 0, 0), dhcp_port: 0, pxe_port: 0, tftp_port: 0, http_port: 0, rescue, image: with_image.then_some(disk) }
}

async fn server(with_image: bool) -> (Dir, Netboot) {
    let d = dir();
    let n = Netboot::start(config(&d, &rescue_files(), with_image)).await.map_err(|e| e).unwrap();
    (d, n)
}

async fn client(port: u16) -> UdpSocket {
    let s = UdpSocket::bind((LOCAL, 0)).await.unwrap();
    s.connect((LOCAL, port)).await.unwrap();
    s
}

async fn recv(s: &UdpSocket) -> Option<(Vec<u8>, std::net::SocketAddr)> {
    recv_in(s, 1500).await
}

async fn recv_in(s: &UdpSocket, ms: u64) -> Option<(Vec<u8>, std::net::SocketAddr)> {
    let mut b = vec![0u8; 2000];
    let (n, from) = tokio::time::timeout(Duration::from_millis(ms), s.recv_from(&mut b)).await.ok()?.ok()?;
    b.truncate(n);
    Some((b, from))
}

// ---- TFTP ----------------------------------------------------------------------------------------------------------------

fn rrq(op: u16, words: &[&str]) -> Vec<u8> {
    let mut p = op.to_be_bytes().to_vec();
    for w in words {
        p.extend(w.as_bytes());
        p.push(0);
    }
    p
}

/// A small client: the file, or the error code of the server.
async fn fetch(port: u16, name: &str, blksize: u64, window: u64, drop_one: bool) -> Result<Vec<u8>, u16> {
    let s = UdpSocket::bind((LOCAL, 0)).await.unwrap();
    let (b, w) = (blksize.to_string(), window.to_string());
    s.send_to(&rrq(tftp::RRQ, &[name, "octet", "blksize", &b, "tsize", "0", "windowsize", &w]), (LOCAL, port)).await.unwrap();
    let (p, from) = recv(&s).await.expect("an answer");
    if p[1] == tftp::ERROR as u8 {
        return Err(u16::from_be_bytes([p[2], p[3]]));
    }
    assert_eq!(p[1], tftp::OACK as u8);
    let options: Vec<&str> = std::str::from_utf8(&p[2..]).unwrap().split('\0').collect();
    let value = |k: &str| options.iter().position(|o| *o == k).map(|i| options[i + 1].parse::<u64>().unwrap());
    let (block, window, size) = (value("blksize").unwrap(), value("windowsize").unwrap(), value("tsize").unwrap());
    let ack = |n: u16| [0, tftp::ACK as u8, (n >> 8) as u8, n as u8];
    s.send_to(&ack(0), from).await.unwrap();
    let (mut out, mut blocks, mut in_window, mut dropped) = (Vec::new(), 0u64, 0u64, !drop_one);
    loop {
        let (p, _) = recv_in(&s, 15_000).await.expect("a block");
        assert_eq!(p[1], tftp::DATA as u8);
        let n = u16::from_be_bytes([p[2], p[3]]);
        if n != (blocks + 1) as u16 {
            continue;
        }
        if !dropped && blocks == 3 {
            // A lost block: ask again from the last one that arrived.
            dropped = true;
            in_window = 0;
            s.send_to(&ack(blocks as u16), from).await.unwrap();
            continue;
        }
        blocks += 1;
        in_window += 1;
        out.extend(&p[4..]);
        let last = (p.len() - 4) < block as usize;
        if last || in_window == window {
            s.send_to(&ack(blocks as u16), from).await.unwrap();
            in_window = 0;
        }
        if last {
            assert_eq!(out.len() as u64, size);
            return Ok(out);
        }
    }
}

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn tftp_gives_the_start_files() {
    let (_d, n) = server(false).await;
    let port = n.ports[2];
    let files = rescue_files();
    assert_eq!(fetch(port, "bootx64.efi", 1468, 4, false).await.unwrap(), files[0].1);
    // Shim asks with "\" and its own name for the second stage; it gets the GRUB for the network.
    assert_eq!(fetch(port, "\\GRUBX64.EFI", 512, 1, false).await.unwrap(), files[2].1);
    // A multiple of the block size ends with an empty block.
    assert_eq!(fetch(port, "/live/initrd.img", 1468, 1, true).await.unwrap(), files[4].1);
    // A lost block in a window.
    assert_eq!(fetch(port, "grubx64.efi", 512, 4, true).await.unwrap(), files[2].1);
    // Each menu name gives our menu.
    for name in ["grub/grub.cfg", "boot/grub/grub.cfg", "(x)/EFI/debian/grub.cfg", "grub.cfg"] {
        let menu = String::from_utf8(fetch(port, name, 1024, 1, false).await.unwrap()).unwrap();
        assert!(menu.contains("boot=rescue-net") && menu.contains("cqr.fetch=http://127.0.0.1:") && !menu.contains("cqr.image=yes"));
    }
    // The block number goes past 65535.
    assert_eq!(fetch(port, "live/vmlinuz", 8, 16, false).await.unwrap(), files[3].1);
}

#[tokio::test]
async fn tftp_refuses_writes_escapes_and_bad_packets() {
    let (d, n) = server(true).await;
    std::fs::write(d.0.join("secret.txt"), "secret").unwrap();
    for name in ["../secret.txt", "..\\secret.txt", "live/../../secret.txt", "c:\\windows\\win.ini", "/etc/passwd", "my_disk__1_.cqimg", "live", ""] {
        let r = fetch(n.ports[2], name, 512, 1, false).await;
        assert!(matches!(r, Err(1) | Err(4)), "{name}: {r:?}");
    }
    let s = client(n.ports[2]).await;
    s.send(&rrq(tftp::WRQ, &["bootx64.efi", "octet"])).await.unwrap();
    assert_eq!(recv(&s).await.unwrap().0[..4], [0, 5, 0, 2]);
    for bad in [vec![], vec![0], vec![0, 1], vec![0, 9, 0, 0], rrq(1, &["bootx64.efi", "netascii"]), rrq(1, &["bootx64.efi", "octet", "blksize"]), vec![0xFF; 600], b"\0\x01noend".to_vec()] {
        s.send(&bad).await.unwrap();
    }
    for _ in 0..8 {
        if let Some((p, _)) = recv(&s).await {
            assert_eq!(p[1], 5);
        }
    }
    // The server still works.
    assert!(fetch(n.ports[2], "bootx64.efi", 512, 1, false).await.is_ok());
    assert_eq!(tftp::parse(&rrq(1, &["a", "octet", "blksize", "65464", "windowsize", "500"])).unwrap().blksize, Some(1468));
}

// ---- HTTP ------------------------------------------------------------------------------------------------------------------

async fn get(port: u16, path: &str, headers: &str) -> (u16, String, Vec<u8>) {
    let mut s = TcpStream::connect((LOCAL, port)).await.unwrap();
    s.write_all(format!("GET {path} HTTP/1.1\r\nHost: x\r\n{headers}Connection: close\r\n\r\n").as_bytes()).await.unwrap();
    let mut all = Vec::new();
    tokio::time::timeout(Duration::from_secs(10), s.read_to_end(&mut all)).await.unwrap().unwrap();
    let end = all.windows(4).position(|w| w == b"\r\n\r\n").expect("an answer");
    let head = String::from_utf8(all[..end].to_vec()).unwrap();
    (head[9..12].parse().unwrap(), head, all[end + 4..].to_vec())
}

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn http_gives_files_and_ranges_only() {
    let (d, n) = server(false).await;
    std::fs::write(d.0.join("secret.txt"), "secret").unwrap();
    let port = n.ports[3];
    let squash = rescue_files()[5].1.clone();
    let (code, _, body) = get(port, "/live/filesystem.squashfs", "").await;
    assert_eq!((code, &body), (200, &squash));
    let (code, head, body) = get(port, "/live/filesystem.squashfs", "Range: bytes=1000-9999\r\n").await;
    assert_eq!((code, &body[..]), (206, &squash[1000..10000]));
    assert!(head.contains("Content-Range: bytes 1000-9999/400000"));
    assert_eq!(get(port, "/live/filesystem.squashfs", "Range: bytes=-5\r\n").await.2, squash[squash.len() - 5..]);
    assert_eq!(get(port, "/live/filesystem.squashfs", "Range: bytes=400000-\r\n").await.0, 416);
    // The hash of the menu is the hash of the system file.
    let menu = String::from_utf8(get(port, "/grub/grub.cfg", "").await.2).unwrap();
    assert!(menu.contains(&format!("cqr.sha256={}", hex::encode(Sha256::digest(&squash)))), "{menu}");
    for path in ["/../secret.txt", "/live/%2e%2e/secret.txt", "/secret.txt", "/live/..", "//etc/passwd", "/t/00/x", "/ask"] {
        let (code, _, body) = get(port, path, "").await;
        assert!(code == 404 || code == 403, "{path}: {code}");
        assert!(body.is_empty(), "{path}");
    }
    assert_eq!(http::parse("PUT /x HTTP/1.1"), Err(405));
    assert_eq!(http::parse("GET /x HTTP/1.1\r\nContent-Length: 5"), Err(400));
    assert_eq!(http::parse("GET x HTTP/1.1"), Err(400));
    assert_eq!(http::range("bytes=5-4", 10), None);
    assert_eq!(http::range("bytes=0-", 0), None);
    // A head that never ends gets no memory without limit: the server closes.
    let mut s = TcpStream::connect((LOCAL, port)).await.unwrap();
    let _ = s.write_all(&vec![b'a'; 20_000]).await;
    let mut all = Vec::new();
    let _ = tokio::time::timeout(Duration::from_secs(5), s.read_to_end(&mut all)).await.unwrap();
    assert!(all.is_empty());
}

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn the_disk_image_needs_the_code() {
    let (_d, n) = server(true).await;
    let port = n.ports[3];
    let (code, _, body) = get(port, "/ask", "").await;
    assert_eq!(code, 200);
    let lines: Vec<String> = String::from_utf8(body).unwrap().lines().map(str::to_string).collect();
    let (token, pin, name, size) = (lines[0].clone(), lines[1].clone(), lines[2].clone(), lines[3].clone());
    assert_eq!((pin.len(), name.as_str(), size.as_str()), (6, "my_disk__1_.cqimg", "200000"));
    let at = format!("/t/{token}/{name}");
    assert_eq!(get(port, &at, "").await.0, 403);
    assert_eq!(get(port, &format!("/state/{token}"), "").await.2, b"wait\n");
    assert!(n.status().contains("\task\t"));
    assert!(!n.status().contains(&pin), "the code is on the PC only");
    let wrong = if pin == "000000" { "000001" } else { "000000" };
    assert!(!n.shared.allow(wrong) && !n.shared.allow("") && !n.shared.allow(&token));
    assert_eq!(get(port, &at, "").await.0, 403);
    assert!(n.shared.allow(&format!(" {} {} ", &pin[..3], &pin[3..])));
    assert_eq!(get(port, &format!("/state/{token}"), "").await.2, b"yes\n");
    assert!(String::from_utf8(get(port, &format!("/t/{token}/"), "").await.2).unwrap().contains("href=\"my_disk__1_.cqimg\""));
    assert_eq!(get(port, &at, "").await.2, bytes(200_000, 9));
    assert_eq!(get(port, &at, "Range: bytes=199990-\r\n").await.2, bytes(200_000, 9)[199_990..]);
    assert_eq!(get(port, &format!("/t/{token}/../x"), "").await.0, 404);
    assert!(n.status().contains("\timage\t"));
    // An other address does not get the image with the same token.
    assert!(n.shared.image_for(Ipv4Addr::new(127, 0, 0, 2), &token).is_none());
    // A new question ends the old approval.
    get(port, "/ask", "").await;
    assert_eq!(get(port, &at, "").await.0, 403);
}

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn many_pcs_at_once_and_stop() {
    let (_d, n) = server(true).await;
    let (tftp_port, http_port) = (n.ports[2], n.ports[3]);
    let mut all = tokio::task::JoinSet::new();
    for i in 0..24 {
        all.spawn(async move {
            if i % 2 == 0 {
                fetch(tftp_port, "grubx64.efi", 1468, 4, false).await.unwrap().len()
            } else {
                get(http_port, "/live/filesystem.squashfs", "").await.2.len()
            }
        });
    }
    while let Some(r) = all.join_next().await {
        assert!(matches!(r.unwrap(), 5000 | 400_000));
    }
    n.stop().await;
    assert!(TcpStream::connect((LOCAL, http_port)).await.is_err());
    // The port is free again.
    UdpSocket::bind((LOCAL, tftp_port)).await.unwrap();
}

/// The PC goes to a different network, or the user calls the network public: the server stops by itself.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn the_server_stops_when_its_network_is_not_private_any_more() {
    let (_d, mut n) = server(true).await;
    let port = n.ports[3];
    let answers = Arc::new(Mutex::new(vec![false, false, true, false, true]));       // from the end: one bad answer is no reason
    let a = answers.clone();
    n.watch(Duration::from_millis(30), move || a.lock().unwrap().pop().unwrap_or(false));
    while answers.lock().unwrap().len() > 2 {
        assert!(!n.stopped());
        tokio::time::sleep(Duration::from_millis(5)).await;
    }
    for _ in 0..200 {
        if n.stopped() && TcpStream::connect((LOCAL, port)).await.is_err() {
            break;
        }
        tokio::time::sleep(Duration::from_millis(20)).await;
    }
    assert!(n.stopped() && TcpStream::connect((LOCAL, port)).await.is_err());
    let slot: Slot = tokio::sync::Mutex::new(Some(n));
    assert!(request(&slot, OP_STATUS, "", "", "").await.is_err());
    assert_eq!(request(&slot, OP_STATUS, "", "", "").await.unwrap(), "off\n");
}

// ---- proxy DHCP ------------------------------------------------------------------------------------------------------------

fn discover(kind: u8, class: &str, arch: u16) -> Vec<u8> {
    let mut p = vec![0u8; 236];
    p[..3].copy_from_slice(&[1, 1, 6]);
    p[4..8].copy_from_slice(&[1, 2, 3, 4]);
    p[28..34].copy_from_slice(&[2, 0, 0, 0, 0, 7]);
    p.extend([99, 130, 83, 99, 53, 1, kind, 60, class.len() as u8]);
    p.extend(class.as_bytes());
    p.extend([93, 2]);
    p.extend(arch.to_be_bytes());
    p.extend([97, 17, 0]);
    p.extend([5; 16]);
    p.push(255);
    p
}

fn option(p: &[u8], code: u8) -> Option<&[u8]> {
    let mut at = 240;
    while at + 1 < p.len() && p[at] != 255 {
        if p[at] == code {
            return p.get(at + 2..at + 2 + p[at + 1] as usize);
        }
        at += 2 + p[at + 1] as usize;
    }
    None
}

#[tokio::test]
async fn proxy_dhcp_answers_only_a_start_over_the_network() {
    let (_d, n) = server(false).await;
    let s = client(n.ports[0]).await;
    s.send(&discover(1, "PXEClient:Arch:00007:UNDI:003016", 7)).await.unwrap();
    let p = recv(&s).await.expect("an offer").0;
    assert_eq!((p[0], &p[4..8]), (2, &[1u8, 2, 3, 4][..]));
    assert_eq!(&p[16..20], [0; 4], "no address is given out");
    assert_eq!(&p[20..24], LOCAL.octets());
    assert_eq!(&p[108..119], b"bootx64.efi");
    assert_eq!(option(&p, 53), Some(&[dhcp::OFFER][..]));
    assert_eq!(option(&p, 60), Some(&b"PXEClient"[..]));
    assert!(option(&p, 97).is_some() && option(&p, 43).is_some());
    for code in [1u8, 3, 6, 51] {
        assert!(option(&p, code).is_none(), "no mask, router, name server or lease time");
    }
    // Port 4011: an ACK for a REQUEST.
    let second = client(n.ports[1]).await;
    second.send(&discover(3, "PXEClient", 9)).await.unwrap();
    assert_eq!(option(&recv(&second).await.expect("an ack").0, 53), Some(&[dhcp::ACK][..]));
    // HTTP boot gets an address of the file.
    s.send(&discover(1, "HTTPClient:Arch:00016", 16)).await.unwrap();
    let p = recv(&s).await.expect("an offer").0;
    assert!(option(&p, 67).unwrap().starts_with(b"http://127.0.0.1:"));
    // No answer: an other device, a REQUEST on port 67, BIOS, a relayed request, noise.
    let mut relayed = discover(1, "PXEClient", 7);
    relayed[24] = 10;
    for p in [discover(1, "MSFT 5.0", 7), discover(3, "PXEClient", 7), discover(1, "PXEClient", 0), relayed, vec![1; 100], vec![0; 1400]] {
        s.send(&p).await.unwrap();
    }
    assert!(recv(&s).await.is_none());
    assert!(n.status().contains("02:00:00:00:00:07"));
    // Each cut and each damaged byte: no crash.
    let good = discover(1, "PXEClient", 7);
    for i in 0..good.len() {
        let _ = dhcp::parse(&good[..i]);
        let mut bad = good.clone();
        bad[i] ^= 0xFF;
        let _ = dhcp::parse(&bad);
    }
}

/// A DHCP packet has no proof of its sender: it must not move an approval to an other address.
#[tokio::test]
async fn a_dhcp_packet_moves_no_approval() {
    let (_d, n) = server(true).await;
    let ask = |last: u8| dhcp::Ask { wanted: Some(Ipv4Addr::new(127, 0, 0, last)), ..dhcp::parse(&discover(3, "PXEClient", 7)).unwrap() };
    n.shared.saw(&ask(5), State::Start);
    let text = n.shared.ask(Ipv4Addr::new(127, 0, 0, 5)).unwrap();
    let (token, code) = (text.lines().next().unwrap(), text.lines().nth(1).unwrap());
    assert!(n.shared.allow(code));
    n.shared.saw(&ask(6), State::Start);
    assert!(n.shared.image_for(Ipv4Addr::new(127, 0, 0, 6), token).is_none(), "the approval moved");
    assert!(n.shared.image_for(Ipv4Addr::new(127, 0, 0, 5), token).is_some(), "the PC lost its approval");
}

/// The PC is in the list two times: by its address, and by its MAC with the same address after that.
#[tokio::test]
async fn a_new_question_ends_each_old_approval() {
    let (_d, n) = server(true).await;
    let pc = Ipv4Addr::new(127, 0, 0, 5);
    let by_mac = dhcp::parse(&discover(1, "PXEClient", 7)).unwrap();
    n.shared.saw(&by_mac, State::Start);
    let text = n.shared.ask(pc).unwrap();
    let (token, code) = (text.lines().next().unwrap(), text.lines().nth(1).unwrap());
    assert!(n.shared.allow(code));
    n.shared.saw(&dhcp::Ask { wanted: Some(pc), ..by_mac }, State::Start);
    n.shared.ask(pc).unwrap();
    assert!(n.shared.image_for(pc, token).is_none());
    assert_eq!(n.shared.state_of(pc, token), "no\n");
}

// ---- the image -----------------------------------------------------------------------------------------------------------------

#[tokio::test]
async fn a_bad_image_is_refused() {
    let d = dir();
    let mut files = rescue_files();
    files.retain(|f| f.0 != "netboot/grubnetx64.efi");
    let e = Netboot::start(config(&d, &files, false)).await.err().unwrap();
    assert_eq!(e, "This rescue image can't start a PC over the network. Use a newer one.");
    let c = config(&d, &rescue_files(), true);
    std::fs::write(c.image.as_ref().unwrap(), []).unwrap();
    assert_eq!(Netboot::start(c).await.err().unwrap(), "The disk image can't be read.");
    // Cuts and damage of the rescue image: an error, never a crash.
    let good = image(&rescue_files());
    let path = d.0.join("x.img");
    for cut in [0, 100, 600, 1100, 40_000, 60_000, good.len() / 2] {
        std::fs::write(&path, &good[..cut]).unwrap();
        if let Ok(mut f) = fat::Fat::open(std::fs::File::open(&path).unwrap()) {
            let _ = f.find("live/filesystem.squashfs");
        }
    }
    for seed in 0..200u64 {
        let mut bad = good.clone();
        let mut x = seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1;
        for _ in 0..20 {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            let at = 512 + (x as usize % (33 * 1024));
            bad[at] = (x >> 40) as u8;
        }
        std::fs::write(&path, &bad).unwrap();
        if let Ok(mut f) = fat::Fat::open(std::fs::File::open(&path).unwrap()) {
            let _ = f.find("live/vmlinuz");
        }
    }
}

// ---- the requests of the app ---------------------------------------------------------------------------------------------------

#[tokio::test]
async fn the_app_can_start_only_on_a_private_network_of_this_pc() {
    let ad = |ip: [u8; 4], bits: u32, private| Adapter { ip: ip.into(), mask: (u32::MAX << (32 - bits)).into(), name: "n".into(), private };
    assert!(usable(&ad([192, 168, 1, 5], 24, true)) && usable(&ad([10, 0, 0, 2], 8, true)) && usable(&ad([169, 254, 3, 3], 16, true)));
    assert!(!usable(&ad([192, 168, 1, 5], 24, false)), "a public network");
    assert!(!usable(&ad([8, 8, 8, 8], 24, true)), "an address of the Internet");
    assert!(!usable(&ad([10, 0, 0, 2], 4, true)), "a subnet that is too large");
    let slot = Slot::default();
    // The list reads the adapters of this PC and sends nothing.
    assert!(request(&slot, OP_ADAPTERS, "", "", "").await.is_ok());
    for ip in ["127.0.0.1", "8.8.8.8", "0.0.0.0", "203.0.113.9", "x"] {
        assert_eq!(request(&slot, OP_START, ip, "a.img", "").await.unwrap_err(), "Choose a private network of this PC.", "{ip}");
    }
    assert_eq!(request(&slot, OP_STATUS, "", "", "").await.unwrap(), "off\n");
    assert_eq!(request(&slot, OP_CODE, "123456", "", "").await.unwrap_err(), "The server is off.");
    assert_eq!(request(&slot, OP_STOP, "", "", "").await.unwrap(), "off\n");
    assert!(request(&slot, 99, "", "", "").await.is_err());
}
