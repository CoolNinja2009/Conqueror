//! MTP devices (phones, cameras, players) through Windows Portable Devices: mtp://DEVICE/STORAGE/DCIM. DEVICE is a
//! short form of the device's name ("Pixel 7" -> "pixel-7", see slug). The root of a device lists its storages
//! ("Internal shared storage", "SD card") as folders. The calls to Windows go through win::wpd, on blocking threads.
//!
//! MTP has no paths: each object has an id. The backend finds a path's id one part at a time and keeps the ids
//! that it found. A change here forgets them, so the next call finds them again.

use std::collections::HashMap;
use std::io::Read;
use std::path::Path;
use std::sync::{Arc, Mutex};

use async_trait::async_trait;

use super::{good_name, join, Backend, RError, Reader, Res};
use crate::open::Target;
use crate::proto::{self, Entry};
use crate::win::wpd::{self, Device, Obj};

pub struct Mtp {
    name: String,
    dev: Arc<Device>,
    ids: Mutex<HashMap<String, String>>,
}

/// The host part of an address for a device name: lowercase letters, digits and "-" ("Galaxy S21+" -> "galaxy-s21").
pub fn slug(name: &str) -> String {
    let mut s = String::new();
    for c in name.chars() {
        if c.is_ascii_alphanumeric() {
            s.push(c.to_ascii_lowercase());
        } else if !s.ends_with('-') && !s.is_empty() {
            s.push('-');
        }
    }
    while s.ends_with('-') {
        s.pop();
    }
    if s.is_empty() {
        "device".into()
    } else {
        s
    }
}

/// Whether a WPD device is a disk volume (a USB drive or a memory card) and not an MTP device. Windows gives disk
/// volumes as WPD devices too ("\\?\swd#wpdbusenum#{volume guid}#..."). They have a drive letter already.
pub fn is_disk(pnp_id: &str) -> bool {
    let id = pnp_id.to_ascii_lowercase();
    id.contains("usbstor") || id.contains("wpdbusenum#{") || id.contains("storage#volume")
}

/// The devices now: (slug, name, PnP id). Two devices with the same name get "-2", "-3" in the order Windows gives.
pub fn devices() -> Vec<(String, String, String)> {
    let Ok(list) = wpd::devices() else { return Vec::new() };
    let mut out: Vec<(String, String, String)> = Vec::new();
    for (id, name) in list.into_iter().filter(|(id, _)| !is_disk(id)) {
        let base = slug(&name);
        let mut s = base.clone();
        let mut n = 2;
        while out.iter().any(|(o, _, _)| *o == s) {
            s = format!("{base}-{n}");
            n += 1;
        }
        out.push((s, if name.is_empty() { "Device".into() } else { name }, id));
    }
    out
}

fn io_err(e: std::io::Error) -> RError {
    RError::from(e)
}

async fn blocking<T: Send + 'static>(f: impl FnOnce() -> std::io::Result<T> + Send + 'static) -> Res<T> {
    tokio::task::spawn_blocking(f)
        .await
        .map_err(|e| RError::new(proto::E_INTERNAL, e.to_string()))?
        .map_err(io_err)
}

fn entry(o: &Obj) -> Entry {
    Entry {
        name: o.name.clone(),
        kind: if o.dir { proto::KIND_DIR } else { proto::KIND_FILE },
        size: o.size,
        mtime: o.mtime,
        flags: 0,
    }
}

pub async fn open(t: &Target) -> Res<Mtp> {
    let host = t.host.clone();
    let (name, id) = tokio::task::spawn_blocking(move || devices().into_iter().find(|(s, _, _)| *s == host).map(|d| (d.1, d.2)))
        .await
        .map_err(|e| RError::new(proto::E_INTERNAL, e.to_string()))?
        .ok_or_else(|| RError::new(proto::E_OFFLINE, "The device is not connected, or it is not in file transfer (MTP) mode."))?;
    let dev = blocking(move || wpd::open(&id)).await?;
    Ok(Mtp { name, dev: Arc::new(dev), ids: Mutex::new(HashMap::new()) })
}

impl Mtp {
    fn forget(&self) {
        self.ids.lock().unwrap().clear();
    }

    /// The children of an object, with the ids of their paths kept.
    async fn children(&self, dir: &str, id: String) -> Res<Vec<Obj>> {
        let dev = self.dev.clone();
        let list = blocking(move || dev.children(&id)).await?;
        let mut ids = self.ids.lock().unwrap();
        for o in &list {
            if good_name(&o.name) {
                ids.insert(join(dir, &o.name), o.id.clone());
            }
        }
        Ok(list)
    }

    /// The object id of a path.
    async fn id(&self, path: &str) -> Res<String> {
        if path == "/" {
            return Ok(Device::ROOT.to_string());
        }
        if let Some(id) = self.ids.lock().unwrap().get(path) {
            return Ok(id.clone());
        }
        let mut cur = "/".to_string();
        let mut cur_id = Device::ROOT.to_string();
        for part in path.split('/').filter(|p| !p.is_empty()) {
            let next = join(&cur, part);
            let known = self.ids.lock().unwrap().get(&next).cloned();
            cur_id = match known {
                Some(id) => id,
                None => {
                    self.children(&cur, cur_id).await?;
                    self.ids.lock().unwrap().get(&next).cloned().ok_or_else(RError::not_found)?
                }
            };
            cur = next;
        }
        Ok(cur_id)
    }

    async fn info(&self, id: String) -> Res<Obj> {
        let dev = self.dev.clone();
        blocking(move || dev.info(&id)).await
    }
}

#[async_trait]
impl Backend for Mtp {
    fn caps(&self) -> u32 {
        proto::CAP_READ | proto::CAP_WRITE | proto::CAP_MKDIR | proto::CAP_DELETE | proto::CAP_RENAME | proto::CAP_MTIME
    }

    fn name(&self) -> Option<String> {
        Some(self.name.clone())
    }

    async fn list(&self, path: &str) -> Res<Vec<Entry>> {
        let id = self.id(path).await?;
        let list = self.children(path, id).await?;
        Ok(list.iter().filter(|o| good_name(&o.name)).map(entry).collect())
    }

    async fn stat(&self, path: &str) -> Res<Entry> {
        if path == "/" {
            return Ok(Entry { name: String::new(), kind: proto::KIND_DIR, size: 0, mtime: 0, flags: 0 });
        }
        let id = self.id(path).await?;
        let o = self.info(id).await?;
        let mut e = entry(&o);
        e.name = proto::file_name(path).to_string();
        Ok(e)
    }

    async fn open_read(&self, path: &str, offset: u64) -> Res<Reader> {
        let id = self.id(path).await?;
        let dev = self.dev.clone();
        let mut stream = blocking(move || dev.read(&id)).await?;
        // A thread reads the device's stream into a channel; the reader takes the chunks. MTP streams can not seek:
        // an offset is read and dropped.
        let (tx, rx) = tokio::sync::mpsc::channel::<std::io::Result<bytes::Bytes>>(4);
        tokio::task::spawn_blocking(move || {
            let mut skip = offset;
            let mut buf = vec![0u8; 256 << 10];
            loop {
                let got = match stream.read(&mut buf) {
                    Ok(0) => break,
                    Ok(n) => n,
                    Err(e) => {
                        let _ = tx.blocking_send(Err(e));
                        break;
                    }
                };
                let mut data = &buf[..got];
                if skip > 0 {
                    let drop = (skip as usize).min(data.len());
                    skip -= drop as u64;
                    data = &data[drop..];
                }
                if !data.is_empty() && tx.blocking_send(Ok(bytes::Bytes::copy_from_slice(data))).is_err() {
                    break; // the reader was dropped: stop
                }
            }
        });
        let s = futures::stream::unfold(rx, |mut rx| async move { rx.recv().await.map(|x| (x, rx)) });
        Ok(Box::pin(tokio_util::io::StreamReader::new(s)))
    }

    async fn put(&self, path: &str, src: &Path, size: u64) -> Res<()> {
        let parent = proto::parent(path);
        if parent == "/" {
            return Err(RError::new(proto::E_DENIED, "Put files in a storage of the device, not at its root."));
        }
        let name = proto::file_name(path).to_string();
        let pid = self.id(parent).await?;
        let old = self.id(path).await.ok();
        let part = format!("{name}.conqpart");
        let dev = self.dev.clone();
        let (p2, part2, src2) = (pid.clone(), part.clone(), src.to_path_buf());
        let new_id = blocking(move || {
            let mut f = std::fs::File::open(&src2)?;
            dev.create_file(&p2, &part2, size, &mut f)
        })
        .await;
        self.forget();
        let new_id = new_id?;
        // The new file is complete: the old one goes, and the new one gets its name. A device that can not rename
        // gets the file again under its name, and then the temporary copy goes.
        let dev = self.dev.clone();
        let src = src.to_path_buf();
        let res = blocking(move || {
            if let Some(old) = old {
                dev.delete(&old, false)?;
            }
            match dev.rename(&new_id, &name) {
                Ok(()) => Ok(()),
                Err(e) if e.kind() == std::io::ErrorKind::Unsupported => {
                    let mut f = std::fs::File::open(&src)?;
                    dev.create_file(&pid, &name, size, &mut f)?;
                    dev.delete(&new_id, false)
                }
                Err(e) => Err(e),
            }
        })
        .await;
        self.forget();
        res
    }

    async fn mkdir(&self, path: &str) -> Res<()> {
        let parent = proto::parent(path);
        if parent == "/" {
            return Err(RError::new(proto::E_DENIED, "Make folders in a storage of the device, not at its root."));
        }
        if self.id(path).await.is_ok() {
            return Err(RError::new(proto::E_EXISTS, "An item with this name already exists."));
        }
        let pid = self.id(parent).await?;
        let name = proto::file_name(path).to_string();
        let dev = self.dev.clone();
        let r = blocking(move || dev.mkdir(&pid, &name)).await;
        self.forget();
        r.map(|_| ())
    }

    async fn remove(&self, path: &str, is_dir: bool) -> Res<()> {
        if proto::parent(path) == "/" {
            return Err(RError::new(proto::E_DENIED, "Conqueror does not delete a storage of a device."));
        }
        let id = self.id(path).await?;
        if is_dir && !self.list(path).await?.is_empty() {
            return Err(RError::new(proto::E_DENIED, "The folder is not empty."));
        }
        let dev = self.dev.clone();
        let r = blocking(move || dev.delete(&id, false)).await;
        self.forget();
        r
    }

    async fn rename(&self, from: &str, to: &str) -> Res<()> {
        if proto::parent(from) == "/" || proto::parent(to) == "/" {
            return Err(RError::new(proto::E_DENIED, "Conqueror does not rename or move a storage of a device."));
        }
        if self.id(to).await.is_ok() {
            return Err(RError::new(proto::E_EXISTS, "An item with this name already exists."));
        }
        let id = self.id(from).await?;
        let (fp, tp) = (proto::parent(from), proto::parent(to));
        let folder = if fp != tp { Some(self.id(tp).await?) } else { None };
        let (fname, tname) = (proto::file_name(from).to_string(), proto::file_name(to).to_string());
        let dev = self.dev.clone();
        let r = blocking(move || {
            if let Some(f) = folder {
                dev.move_to(&id, &f)?;
            }
            if fname != tname {
                dev.rename(&id, &tname)?;
            }
            Ok(())
        })
        .await;
        self.forget();
        r
    }

    async fn remove_tree(&self, path: &str) -> Option<Res<()>> {
        if proto::parent(path) == "/" || path == "/" {
            return Some(Err(RError::new(proto::E_DENIED, "Conqueror does not delete a storage of a device.")));
        }
        let id = match self.id(path).await {
            Ok(id) => id,
            Err(e) => return Some(Err(e)),
        };
        let dev = self.dev.clone();
        let r = blocking(move || dev.delete(&id, true)).await;
        self.forget();
        // Some devices refuse a recursive delete: then the caller deletes one item at a time.
        match r {
            Err(e) if e.code == proto::E_UNSUPPORTED || e.code == proto::E_INTERNAL => None,
            r => Some(r),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn slugs() {
        assert_eq!(slug("Pixel 7"), "pixel-7");
        assert_eq!(slug("Galaxy S21+"), "galaxy-s21");
        assert_eq!(slug("  Nikon  D750 "), "nikon-d750");
        assert_eq!(slug("??"), "device");
    }

    #[test]
    fn disks() {
        assert!(is_disk(r"\\?\swd#wpdbusenum#{3eea2769-52ae-11f1-b883-345a60ff30ad}#0000000000100000#{6ac27878-a6fa-4155-ba85-f98f491d4f33}"));
        assert!(!is_disk(r"\\?\usb#vid_18d1&pid_4ee1#0123456789#{6ac27878-a6fa-4155-ba85-f98f491d4f33}"));
    }
}

/// A read-only check against the first device that Windows lists: cargo test -- --ignored mtp_read_only.
/// It prints counts only, not names.
#[cfg(test)]
mod device_tests {
    use super::*;

    #[tokio::test]
    #[ignore]
    async fn mtp_read_only() {
        let devs = wpd::devices().unwrap();
        println!("devices: {} ({} MTP)", devs.len(), devices().len());
        let Some((id, _)) = devs.first().cloned() else { return };
        let dev = tokio::task::spawn_blocking(move || wpd::open(&id)).await.unwrap().unwrap();
        let m = Mtp { name: String::new(), dev: Arc::new(dev), ids: Mutex::new(HashMap::new()) };
        let root = m.list("/").await.unwrap();
        println!("storages: {}", root.len());
        let Some(st) = root.first() else { return };
        let sp = join("/", &st.name);
        let items = m.list(&sp).await.unwrap();
        let dirs = items.iter().filter(|e| e.kind == proto::KIND_DIR).count();
        println!("items in the first storage: {} ({} folders)", items.len(), dirs);
        assert_eq!(m.stat(&sp).await.unwrap().kind, proto::KIND_DIR);
        if let Some(f) = items.iter().find(|e| e.kind == proto::KIND_FILE && e.size > 0) {
            let p = join(&sp, &f.name);
            let st = m.stat(&p).await.unwrap();
            assert_eq!(st.size, f.size);
            let mut r = m.open_read(&p, 0).await.unwrap();
            let mut buf = vec![0u8; 4096];
            let n = tokio::io::AsyncReadExt::read(&mut r, &mut buf).await.unwrap();
            println!("read {} bytes of a file of {} bytes; mtime set: {}", n, f.size, f.mtime > 0);
            assert!(n > 0);
        }
        assert!(m.list(&join(&sp, "no such folder 123")).await.is_err());
    }
}
