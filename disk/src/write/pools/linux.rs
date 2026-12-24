//! `pools::System` on Linux, as root. NOT TESTED AGAINST A DEVICE: the tests use programs that write down their arguments, and files.
use std::fs;
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::os::fd::{AsRawFd, FromRawFd};
use std::os::unix::fs::{MetadataExt, OpenOptionsExt, PermissionsExt};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

use super::super::linux::{class_name, of_the_system};
use super::super::linux_host::{points_of, PATH};
use super::{Ran, System};
use crate::job::Fail;

/// The most bytes of a text that a program gives.
const TEXT: u64 = 8 << 20;

pub struct Real {
    /// The folders of the programs. Only a test has other ones.
    pub programs: Vec<PathBuf>,
    /// "/etc". A test has its own folder.
    pub etc: PathBuf,
    /// The place of the private mounts.
    pub run: PathBuf,
}
impl Default for Real {
    fn default() -> Real {
        Real { programs: PATH.split(':').rev().map(PathBuf::from).collect(), etc: "/etc".into(), run: "/run".into() }
    }
}

/// A file in memory for the output. Not a pipe: a program that goes on in the background (a scrub) keeps its output open, and the read would
/// wait for its end.
fn memory() -> io::Result<fs::File> {
    // SAFETY: the name lives until the end of the call. The result is a new file, or -1.
    let fd = unsafe { libc::memfd_create(c"conqueror".as_ptr(), libc::MFD_CLOEXEC) };
    if fd < 0 {
        return Err(io::Error::last_os_error());
    }
    // SAFETY: nobody else has this number.
    Ok(unsafe { fs::File::from_raw_fd(fd) })
}
fn taken(mut f: fs::File) -> io::Result<String> {
    let mut b = Vec::new();
    f.seek(SeekFrom::Start(0))?;
    f.take(TEXT).read_to_end(&mut b)?;
    Ok(String::from_utf8_lossy(&b).into_owned())
}
fn c_text(p: &str) -> Result<std::ffi::CString, Fail> {
    std::ffi::CString::new(p).map_err(|_| Fail::protocol("A path is not valid."))
}

impl Real {
    fn find(&self, program: &str) -> Option<PathBuf> {
        self.programs.iter().map(|d| d.join(program)).find(|p| p.is_file())
    }
}

impl System for Real {
    fn have(&self, program: &str) -> bool {
        self.find(program).is_some()
    }

    fn run(&self, program: &str, args: &[&str]) -> Result<Ran, Fail> {
        let path = self.find(program).ok_or_else(|| Fail::unsupported(format!("The program {program} isn't installed.")))?;
        let (out, err) = (memory()?, memory()?);
        let end = Command::new(path)
            .args(args)
            .env_clear()
            .env("PATH", PATH)
            .env("LC_ALL", "C")
            .env("LVM_SUPPRESS_FD_WARNINGS", "1")
            .current_dir("/")
            .stdin(Stdio::null())
            .stdout(out.try_clone()?)
            .stderr(err.try_clone()?)
            .status()?;
        Ok(Ran { code: end.code().unwrap_or(-1), out: taken(out)?, err: taken(err)? })
    }

    fn read(&self, path: &str) -> Option<String> {
        let path = path.strip_prefix("/etc/").map_or_else(|| PathBuf::from(path), |p| self.etc.join(p));
        let text = fs::read_to_string(&path).ok()?;
        Some(if path.starts_with("/sys") { text.trim_end().to_string() } else { text })
    }

    fn list(&self, folder: &str) -> Vec<String> {
        fs::read_dir(folder).map(|d| d.flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect()).unwrap_or_default()
    }

    fn class(&self, path: &str) -> Option<String> {
        class_name(path)
    }

    fn points(&self, name: &str) -> Result<Vec<String>, Fail> {
        Ok(points_of(name)?)
    }

    fn of_the_system(&self, point: &str) -> bool {
        of_the_system(point)
    }

    fn unmount(&self, point: &str) -> Result<(), Fail> {
        let c = c_text(point)?;
        // SAFETY: the text lives until the end of the call. Without MNT_FORCE and MNT_DETACH: a volume in use stays.
        if unsafe { libc::umount2(c.as_ptr(), libc::UMOUNT_NOFOLLOW) } == 0 {
            return Ok(());
        }
        let e = io::Error::last_os_error();
        Err(match e.raw_os_error() {
            Some(libc::EBUSY) => Fail::new("locked", format!("A program uses files in {point}.")),
            _ => Fail::new("locked", format!("{point} can't be unmounted: {e}.")),
        })
    }

    fn empty_folder(&self, path: &str) -> Result<(u32, u32), Fail> {
        let no = |t: &str| Fail::new("folder", t);
        let real = fs::canonicalize(path).map_err(|_| no("The folder isn't there."))?;
        if real != Path::new(path) {
            return Err(no("A link is in the path of the folder."));
        }
        let f = fs::OpenOptions::new().read(true).custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC).open(path).map_err(|_| no("This is not a folder."))?;
        let m = f.metadata()?;
        if fs::read_dir(path)?.next().is_some() {
            return Err(no("The folder isn't empty."));
        }
        Ok((m.uid(), m.gid()))
    }

    fn replace_fstab(&self, old: &str, new: &str) -> Result<String, Fail> {
        let table = self.etc.join("fstab");
        let meta = fs::symlink_metadata(&table)?;
        if !meta.is_file() {
            return Err(Fail::unsupported("Another program makes /etc/fstab on this system."));
        }
        if fs::read_to_string(&table)? != old {
            return Err(Fail::new("identity", "/etc/fstab changed in the meantime."));
        }
        let write = |path: &Path, text: &str| -> io::Result<()> {
            // SAFETY of the file: a new name only, never a link
            let mut f = fs::OpenOptions::new().write(true).create_new(true).mode(0o600).custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(path)?;
            f.write_all(text.as_bytes())?;
            // SAFETY: the call takes an open file and two numbers.
            if unsafe { libc::fchown(f.as_raw_fd(), meta.uid(), meta.gid()) } != 0 {
                return Err(io::Error::last_os_error());
            }
            f.set_permissions(fs::Permissions::from_mode(meta.mode() & 0o777))?;
            f.sync_all()
        };
        // the first free number: an old copy never goes away
        let mut saved = None;
        for i in 1..10000 {
            let p = self.etc.join(format!("fstab.conqueror-{i}"));
            match write(&p, old) {
                Ok(()) => {
                    saved = Some(p);
                    break;
                }
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => {}
                Err(e) => {
                    let _ = fs::remove_file(&p);
                    return Err(e.into());
                }
            }
        }
        let saved = saved.ok_or_else(|| Fail::new("io", "There are too many copies of fstab in /etc."))?;
        let fresh = self.etc.join(".fstab.conqueror-new");
        let _ = fs::remove_file(&fresh);
        let swap = write(&fresh, new).and_then(|()| {
            // another program can write the table at the same time. This makes the time very short
            if fs::read_to_string(&table)? != old {
                return Err(io::Error::other("/etc/fstab changed in the meantime."));
            }
            fs::rename(&fresh, &table)
        });
        if let Err(e) = swap {
            let _ = fs::remove_file(&fresh);
            let _ = fs::remove_file(&saved);
            return Err(e.into());
        }
        // the new table is in its place now, so an error here must not look as if nothing changed
        let _ = fs::File::open(&self.etc).and_then(|d| d.sync_all());
        Ok(saved.to_string_lossy().into_owned())
    }

    fn mount_private(&self, device: &str, subvolume: u64) -> Result<String, Fail> {
        // only root can write in /run, so nobody else has this name
        let folder = self.run.join(format!("conqueror-btrfs-{}", std::process::id()));
        let _ = fs::remove_dir(&folder);
        fs::create_dir(&folder)?;
        fs::set_permissions(&folder, fs::Permissions::from_mode(0o700))?;
        let path = folder.to_string_lossy().into_owned();
        let (d, p) = (c_text(device)?, c_text(&path)?);
        let options = c_text(&format!("subvolid={subvolume}"))?;
        // SAFETY: all texts live until the end of the call.
        let r = unsafe { libc::mount(d.as_ptr(), p.as_ptr(), c"btrfs".as_ptr(), libc::MS_NOSUID | libc::MS_NODEV | libc::MS_NOEXEC, options.as_ptr().cast()) };
        if r != 0 {
            let e = io::Error::last_os_error();
            let _ = fs::remove_dir(&folder);
            return Err(Fail::new("io", format!("The subvolume can't be opened: {e}")));
        }
        Ok(path)
    }

    fn unmount_private(&self, folder: &str) -> Result<(), Fail> {
        if self.unmount(folder).is_err() {
            // only we can see it, so nobody loses a file. Without this, no later change could use the folder
            let c = c_text(folder)?;
            // SAFETY: the text lives until the end of the call.
            if unsafe { libc::umount2(c.as_ptr(), libc::UMOUNT_NOFOLLOW | libc::MNT_DETACH) } != 0 {
                return Err(io::Error::last_os_error().into());
            }
        }
        // remove_dir never removes a folder with files
        fs::remove_dir(folder).map_err(Into::into)
    }

    fn free_name(&self, folder: &str, sub: Option<&str>, name: &str) -> Result<(), Fail> {
        let mut dir = PathBuf::from(folder);
        if let Some(s) = sub {
            dir.push(s);
            match fs::DirBuilder::new().create(&dir) {
                Ok(()) => fs::set_permissions(&dir, fs::Permissions::from_mode(0o755))?,
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => {}
                Err(e) => return Err(e.into()),
            }
            let m = fs::symlink_metadata(&dir)?;
            // SAFETY: the call has no memory.
            if !m.is_dir() || m.uid() != unsafe { libc::geteuid() } {
                return Err(Fail::new("check", format!("{s} is there already, but it isn't a folder of the system.")));
            }
        }
        match fs::symlink_metadata(dir.join(name)) {
            Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
            Err(e) => Err(e.into()),
            Ok(_) => Err(Fail::new("name", "This name is there already.")),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn work(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("cq-pools-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        fs::canonicalize(d).unwrap()
    }
    fn program(dir: &Path, name: &str, text: &str) {
        let p = dir.join(name);
        fs::write(&p, format!("#!/bin/sh\n{text}\n")).unwrap();
        fs::set_permissions(&p, fs::Permissions::from_mode(0o755)).unwrap();
    }

    #[test]
    fn a_program_gets_its_arguments_and_no_shell() {
        let d = work("run");
        program(&d, "show", r#"for a; do printf '<%s>' "$a"; done; echo "$HOME" >&2; exit 7"#);
        let r = Real { programs: vec![d.clone()], ..Default::default() };
        assert!(r.have("show") && !r.have("sh"));
        let end = r.run("show", &["a b", "$(id)", ";x", "'"]).unwrap();
        assert_eq!((end.code, end.out.as_str(), end.err.as_str()), (7, "<a b><$(id)><;x><'>", "\n"));
        assert_eq!(r.run("other", &[]).unwrap_err().code, "unsupported");
        // a part that goes on in the background doesn't hold the call
        program(&d, "back", "sleep 5 & echo started");
        let start = std::time::Instant::now();
        assert_eq!(r.run("back", &[]).unwrap().out, "started\n");
        assert!(start.elapsed().as_secs() < 4);
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn the_table_changes_in_one_step() {
        let d = work("etc");
        let r = Real { etc: d.clone(), ..Default::default() };
        let read = |n: &str| fs::read_to_string(d.join(n)).unwrap();
        fs::write(d.join("fstab"), "one\n").unwrap();
        fs::set_permissions(d.join("fstab"), fs::Permissions::from_mode(0o644)).unwrap();
        assert_eq!(r.read("/etc/fstab").unwrap(), "one\n");
        assert_eq!(r.replace_fstab("other\n", "two\n").unwrap_err().code, "identity");
        assert_eq!(fs::read_dir(&d).unwrap().count(), 1);
        let saved = r.replace_fstab("one\n", "two\n").unwrap();
        assert_eq!((read("fstab"), fs::read_to_string(&saved).unwrap()), ("two\n".into(), "one\n".into()));
        assert_eq!(fs::metadata(d.join("fstab")).unwrap().mode() & 0o777, 0o644);
        r.replace_fstab("two\n", "one\n").unwrap();
        assert_eq!((read("fstab"), read("fstab.conqueror-1"), read("fstab.conqueror-2")), ("one\n".into(), "one\n".into(), "two\n".into()));
        assert!(!d.join(".fstab.conqueror-new").exists());
        // NixOS: the table is a link
        fs::rename(d.join("fstab"), d.join("real")).unwrap();
        std::os::unix::fs::symlink(d.join("real"), d.join("fstab")).unwrap();
        assert_eq!(r.replace_fstab("one\n", "two\n").unwrap_err().code, "unsupported");
        assert_eq!(read("real"), "one\n");
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn folders() {
        let d = work("folder");
        let r = Real::default();
        let p = |n: &str| d.join(n).to_string_lossy().into_owned();
        fs::create_dir(d.join("empty")).unwrap();
        assert_eq!(r.empty_folder(&p("empty")).unwrap().0, fs::metadata(&d).unwrap().uid());
        fs::create_dir(d.join("full")).unwrap();
        fs::write(d.join("full/x"), "").unwrap();
        std::os::unix::fs::symlink(d.join("empty"), d.join("link")).unwrap();
        for bad in ["full", "full/x", "link", "none", "empty/../empty"] {
            assert_eq!(r.empty_folder(&p(bad)).unwrap_err().code, "folder", "{bad}");
        }
        // names for a snapshot
        let root = d.to_string_lossy();
        r.free_name(&root, Some(".snapshots"), "a").unwrap();
        assert!(d.join(".snapshots").is_dir());
        fs::create_dir(d.join(".snapshots/a")).unwrap();
        assert_eq!(r.free_name(&root, Some(".snapshots"), "a").unwrap_err().code, "name");
        assert_eq!(r.free_name(&root, None, "link").unwrap_err().code, "name");
        assert_eq!(r.free_name(&root, Some("link"), "a").unwrap_err().code, "check", "a link in the place of the folder");
        fs::remove_dir_all(d).unwrap();
    }
}
