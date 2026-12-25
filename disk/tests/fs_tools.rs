//! The readers on images that the tools of each file system made. The variable CONQUEROR_FS_IMAGES names a folder with the
//! unpacked images of the test suite of util-linux (tests/ts/blkid/images-fs). The images are not in this repository.
mod common;
use std::sync::Arc;

use conqueror_disk::dev::{Dev, FileDev};
use conqueror_disk::fs::{self, Walk};

#[test]
fn images_of_the_real_tools() {
    let Some(folder) = std::env::var_os("CONQUEROR_FS_IMAGES") else {
        println!("CONQUEROR_FS_IMAGES is not set: no images to read.");
        return;
    };
    let only = std::env::var("CONQUEROR_FS_ONLY").unwrap_or_default();
    let mut names: Vec<_> = std::fs::read_dir(folder).unwrap().map(|e| e.unwrap().path()).filter(|p| p.extension().is_some_and(|e| e == "img")).collect();
    names.sort();
    assert!(!names.is_empty());
    for path in names {
        let name = path.file_stem().unwrap().to_str().unwrap().to_string();
        if !name.starts_with(&only) {
            continue;
        }
        let dev: Arc<dyn Dev> = Arc::new(FileDev::open(path.to_str().unwrap(), 512).unwrap());
        let f = match fs::open(dev) {
            Ok(f) => f,
            Err(e) => {
                println!("{name}: {}: {}", e.code, e.text);
                continue;
            }
        };
        let (mut files, mut read) = (Vec::new(), 0u64);
        let end = f.walk(Walk::default(), &mut |_, _| Ok(()), &mut |e| {
            let mut buf = vec![0; 1 << 16];
            let mut at = 0;
            while !e.folder && !e.other {
                match f.read_file(&e, at, &mut buf) {
                    Ok(0) => break,
                    Ok(n) => at += n as u64,
                    Err(x) => {
                        println!("{name}: {}: {}", e.path, x.text);
                        break;
                    }
                }
            }
            read += at;
            files.push(e.path);
            Ok(())
        });
        println!("{name}: {} \"{}\", {} items, {read} bytes, {:?}, note {:?}, first {:?}", f.kind().name(), f.label(), files.len(), end.err().map(|e| e.text), f.note(), &files[..files.len().min(8)]);
    }
}
