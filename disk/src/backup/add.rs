//! New blocks on their way into packs: compression by the threads that bring them, and one thread that writes the packs and reads each one back.
use std::collections::HashSet;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::mpsc::{sync_channel, Receiver, SyncSender};
use std::sync::{Arc, Mutex, MutexGuard};

use super::cdc::{self, Sizes};
use super::format::{compress, kind, Entry, Id, Pack};
use super::store::{Index, PackInfo, Store};
use super::tree::{Refs, INLINE};
use crate::copy::util::fail;
use crate::job::Fail;

/// A pack goes to the drive when it has this size.
pub const PACK: usize = 32 << 20;

pub fn hold<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

/// Takes new blocks. More than one thread uses it.
pub struct Adder {
    store: Arc<Store>,
    known: Arc<Index>,
    level: i32,
    size: usize,
    /// The blocks that this run brought.
    new: Mutex<HashSet<Id>>,
    /// The pack that grows: for data, and for folders and records.
    grow: [Mutex<Option<Pack>>; 2],
    send: Mutex<Option<SyncSender<Pack>>>,
    /// The first failure of the drive of the store. It ends the run.
    fatal: Mutex<Option<Fail>>,
    pub dead: AtomicBool,
    pub new_bytes: AtomicU64,
    pub stored: AtomicU64,
    /// Each pack was read past the cache of the system.
    pub checked: AtomicBool,
}

/// The packs that are on the drive and still wait for an index file.
type Ready = Vec<(PackInfo, Vec<Entry>)>;

impl Adder {
    /// `known`: the blocks that are there. The thread that calls `writer` gets the packs.
    pub fn new(store: Arc<Store>, known: Arc<Index>, level: i32) -> (Arc<Adder>, Receiver<Pack>) {
        let (send, receive) = sync_channel(1);
        let size = store.hooks.pack.unwrap_or(PACK);
        let a = Adder {
            store,
            known,
            level,
            size,
            new: Mutex::default(),
            grow: [Mutex::new(None), Mutex::new(None)],
            send: Mutex::new(Some(send)),
            fatal: Mutex::default(),
            dead: AtomicBool::new(false),
            new_bytes: AtomicU64::new(0),
            stored: AtomicU64::new(0),
            checked: AtomicBool::new(true),
        };
        (Arc::new(a), receive)
    }

    pub fn failed(&self) -> Option<Fail> {
        hold(&self.fatal).clone()
    }
    pub fn fail(&self, f: Fail) {
        hold(&self.fatal).get_or_insert(f);
        self.dead.store(true, Ordering::Relaxed);
    }

    /// Adds a block when the store does not have it.
    pub fn add(&self, kind: u8, data: &[u8]) -> Result<Id, Fail> {
        let id = self.store.keys.id(kind, data);
        if self.known.has(&id) || !hold(&self.new).insert(id) {
            return Ok(id);
        }
        self.put(kind, id, data)?;
        Ok(id)
    }
    /// Adds a block, also when the store has it.
    pub fn put(&self, kind: u8, id: Id, data: &[u8]) -> Result<(), Fail> {
        if let Some(f) = self.failed() {
            return Err(f);
        }
        let (flag, stored) = compress(data, self.level)?;
        let class = usize::from(kind != kind::DATA && kind != kind::LIST);
        let full = {
            let mut g = hold(&self.grow[class]);
            let p = match g.as_mut() {
                Some(p) => p,
                None => g.insert(Pack::new(&self.store.head, class as u8)?),
            };
            let n = p.add(&self.store.keys, kind, id, data.len(), flag, stored)?;
            self.new_bytes.fetch_add(data.len() as u64, Ordering::Relaxed);
            self.stored.fetch_add(n, Ordering::Relaxed);
            if p.bytes.len() >= self.size { g.take() } else { None }
        };
        full.map_or(Ok(()), |p| self.give(p))
    }
    fn give(&self, mut p: Pack) -> Result<(), Fail> {
        p.finish(&self.store.keys)?;
        let send = hold(&self.send).clone().ok_or_else(|| fail("io"))?;
        send.send(p).map_err(|_| self.failed().unwrap_or_else(|| fail("io")))
    }

    /// Cuts `buf` into blocks. Without `end` a rest stays in it.
    pub fn cut(&self, kind: u8, sizes: &Sizes, buf: &mut Vec<u8>, end: bool, ids: &mut Vec<Id>) -> Result<(), Fail> {
        let mut at = 0;
        while buf.len() - at >= sizes.most || (end && at < buf.len()) {
            let n = cdc::cut(&self.store.keys.gear, sizes, &buf[at..]);
            ids.push(self.add(kind, &buf[at..at + n])?);
            at += n;
        }
        buf.drain(..at);
        Ok(())
    }
    pub fn gear(&self) -> &[u64; 256] {
        &self.store.keys.gear
    }

    /// The reference to blocks: a long list goes into blocks of its own.
    pub fn refs(&self, ids: Vec<Id>) -> Result<Refs, Fail> {
        if ids.len() <= INLINE {
            return Ok(Refs { deep: false, ids });
        }
        let list: Result<Vec<Id>, Fail> = ids.chunks((1 << 20) / 32).map(|c| self.add(kind::LIST, c.as_flattened())).collect();
        Ok(Refs { deep: true, ids: list? })
    }

    /// Sends the pack of this class that is still in memory.
    fn flush(&self, class: usize) -> Result<(), Fail> {
        let p = hold(&self.grow[class]).take();
        p.filter(|p| !p.entries.is_empty()).map_or(Ok(()), |p| self.give(p))
    }
    /// Adds the record of a version. All data goes to the drive before it: a record there tells that the version is complete.
    pub fn put_record(&self, record: &[u8]) -> Result<(), Fail> {
        self.flush(0)?;
        self.put(kind::RECORD, self.store.keys.id(kind::RECORD, record), record)
    }
    /// Sends what is still in memory, and ends the thread of the packs.
    pub fn finish(&self) -> Result<(), Fail> {
        self.flush(0)?;
        self.flush(1)?;
        self.close();
        Ok(())
    }
    pub fn close(&self) {
        *hold(&self.send) = None;
    }

    /// The thread of the packs. It gives the names of the new index files. After a failure the packs that are complete stay: the next run
    /// finds their blocks.
    pub fn writer(&self, packs: Receiver<Pack>, alive: &dyn Fn() -> Result<(), Fail>) -> Vec<String> {
        let mut ready: Ready = Vec::new();
        let mut files = Vec::new();
        let index = |ready: &mut Ready, files: &mut Vec<String>| match self.store.write_index(ready.iter().map(|(p, e)| (p, e.into()))) {
            Ok(names) => {
                files.extend(names);
                ready.clear();
            }
            Err(f) => self.fail(f),
        };
        for p in packs {
            if self.dead.load(Ordering::Relaxed) {
                continue;
            }
            match self.store.write_pack(&p.head.id, &p.bytes, alive) {
                Ok(uncached) => {
                    self.checked.fetch_and(uncached, Ordering::Relaxed);
                    ready.push((PackInfo { id: p.head.id, class: p.head.class, size: p.bytes.len() as u64 }, p.entries));
                }
                Err(f) => self.fail(f),
            }
            if ready.len() >= 256 || ready.iter().map(|r| r.1.len()).sum::<usize>() >= 1 << 20 {
                index(&mut ready, &mut files);
            }
        }
        // also after a failure of a source or a stop: then the next run is faster
        if !ready.is_empty() {
            index(&mut ready, &mut files);
        }
        files
    }
}
