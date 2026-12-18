//! Calls into the title's own functions, only from its script thread.

use std::collections::HashMap;
use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};

use pengvin_mod::Host;

pub struct Natives {
    host: Host,
    ready: AtomicBool,
    hashes: Mutex<HashMap<String, Option<u64>>>,
}

impl Natives {
    pub fn new(host: Host) -> Self {
        Self { host, ready: AtomicBool::new(false), hashes: Mutex::default() }
    }

    pub fn set_ready(&self, ready: bool) {
        self.ready.store(ready, Relaxed);
    }

    pub fn available(&self) -> bool {
        self.ready.load(Relaxed)
    }

    pub fn resolve(&self, name: &str) -> Option<u64> {
        let mut known = self.hashes.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(hash) = known.get(name) {
            return *hash;
        }
        let api = &self.host.raw().natives;
        let hash = Some(unsafe { (api.resolve)(name.into()) }).filter(|h| *h != 0);
        known.insert(name.to_owned(), hash);
        hash
    }

    pub fn invoke(&self, hash: u64, args: &[u64]) -> Option<[u64; 16]> {
        let api = &self.host.raw().natives;
        let mut out = [0u64; 16];
        // SAFETY: the host checks the hash, the thread and the counts, and guards the call.
        unsafe { (api.invoke)(hash, args.as_ptr(), args.len(), out.as_mut_ptr(), out.len()) }.then_some(out)
    }

    pub fn read(&self, address: usize, out: &mut [u8]) -> bool {
        let api = &self.host.raw().memory;
        unsafe { (api.read)(address, out.as_mut_ptr(), out.len()) }
    }
}
