//! Calls into the title's own functions, only from its script thread.

use std::collections::HashMap;
use std::sync::{Mutex, OnceLock};
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};

use pengvin_mod::Host;

pub struct Natives {
    host: Host,
    ready: AtomicBool,
    hashes: Mutex<HashMap<String, Option<u64>>>,
    radio_menu: OnceLock<Option<usize>>,
}

/// The title's "is the radio menu open" test (build 1.0.2.1): it looks up the radio wheel's
/// UI screen, 0x2c790e9c, among the open ones. Spotify Radio calls it from its tick as well.
const RADIO_MENU: usize = 0x12ac20;
const RADIO_MENU_CODE: [u8; 20] = [
    0x48, 0x8b, 0x05, 0xb1, 0xff, 0x86, 0x09, 0x0f, 0xb7, 0x50, 0x28, 0x41, 0xb8, 0x9c, 0x0e, 0x79, 0x2c,
    0x48, 0x8b, 0x48,
];

impl Natives {
    pub fn new(host: Host) -> Self {
        Self { host, ready: AtomicBool::new(false), hashes: Mutex::default(), radio_menu: OnceLock::new() }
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

    /// Only from the script thread. False when this is not the build the test was found in.
    pub fn radio_menu_open(&self) -> bool {
        let at = *self.radio_menu.get_or_init(|| {
            let at = self.host.title_base() + RADIO_MENU;
            let mut code = [0; RADIO_MENU_CODE.len()];
            (self.read(at, &mut code) && code == RADIO_MENU_CODE).then_some(at)
        });
        let Some(at) = at else { return false };
        // SAFETY: a no-argument test on the title's script thread, as the title's own callers
        // use it; the host guards the call.
        unsafe { self.host.memory().call_win64(at, &[]) }.is_ok_and(|open| open & 0xff != 0)
    }

    pub fn read(&self, address: usize, out: &mut [u8]) -> bool {
        let api = &self.host.raw().memory;
        unsafe { (api.read)(address, out.as_mut_ptr(), out.len()) }
    }
}
