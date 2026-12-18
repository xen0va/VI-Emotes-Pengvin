//! The pose plugin (`poseplug/src/plugin.cpp`) and what it asks of the host.

use std::ffi::{CStr, CString, OsStr, c_char, c_int};
use std::os::unix::ffi::OsStrExt;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, OnceLock};

use pengvin_mod::audio::Audio;
use pengvin_mod::{Host, LogLevel};

use crate::music::{Music, Output};

#[repr(C)]
struct VieHost {
    base: u64,
    scripts_dir: *const c_char,
    log: unsafe extern "C" fn(c_int, *const u8, usize),
    status: unsafe extern "C" fn(*const u8, usize),
    guard: unsafe extern "C" fn(unsafe extern "C" fn(usize), usize) -> bool,
    detour: unsafe extern "C" fn(usize, usize, *mut usize) -> bool,
    music_play: unsafe extern "C" fn(*const c_char, *const c_char, bool, f32, bool) -> bool,
    music_stop: unsafe extern "C" fn(),
    music_volume: unsafe extern "C" fn(f32),
    music_paused: unsafe extern "C" fn(bool),
}
// SAFETY: plain functions and a string that lives for the session.
unsafe impl Send for VieHost {}
unsafe impl Sync for VieHost {}

unsafe extern "C" {
    fn vie_init(host: *const VieHost) -> bool;
    fn vie_event(json: *const u8, len: usize);
    fn vie_tick(dt: f64);
    fn vie_shutdown();
}

static HOST: OnceLock<Host> = OnceLock::new();
static MUSIC: OnceLock<Music> = OnceLock::new();
static TABLE: OnceLock<VieHost> = OnceLock::new();
/// What the plugin reported since it was last asked, as flat JSON objects of strings.
static STATUS: Mutex<Vec<String>> = Mutex::new(Vec::new());

unsafe extern "C" fn log(level: c_int, text: *const u8, len: usize) {
    if let Some(host) = HOST.get() {
        let text = String::from_utf8_lossy(unsafe { std::slice::from_raw_parts(text, len) });
        host.log(if level == 1 { LogLevel::Warn } else { LogLevel::Info }, &text);
    }
}

unsafe extern "C" fn status(json: *const u8, len: usize) {
    let json = String::from_utf8_lossy(unsafe { std::slice::from_raw_parts(json, len) }).into_owned();
    STATUS.lock().unwrap_or_else(|e| e.into_inner()).push(json);
}

unsafe extern "C" fn guard(run: unsafe extern "C" fn(usize), arg: usize) -> bool {
    HOST.get().is_some_and(|h| unsafe { h.memory_ext().run_guarded_raw(run, arg) }.is_ok())
}

unsafe extern "C" fn detour(target: usize, hook: usize, original: *mut usize) -> bool {
    let Some(host) = HOST.get() else { return false };
    let api = &host.raw().hooks;
    // The plugin has compared the function's first bytes; the host reads whole instructions itself.
    unsafe { (api.install_detour)(api.ctx, target, std::ptr::null(), 0, hook, original) }
}

fn path(raw: *const c_char) -> Option<PathBuf> {
    let bytes = unsafe { CStr::from_ptr(raw) }.to_bytes();
    (!bytes.is_empty()).then(|| PathBuf::from(OsStr::from_bytes(bytes)))
}

unsafe extern "C" fn music_play(intro: *const c_char, looped: *const c_char, repeat: bool, volume: f32, paused: bool) -> bool {
    MUSIC.get().is_some_and(|m| m.play(path(intro), path(looped), repeat, volume, paused))
}

unsafe extern "C" fn music_stop() {
    if let Some(m) = MUSIC.get() {
        m.stop();
    }
}

unsafe extern "C" fn music_volume(volume: f32) {
    if let Some(m) = MUSIC.get() {
        m.volume(volume);
    }
}

unsafe extern "C" fn music_paused(paused: bool) {
    if let Some(m) = MUSIC.get() {
        m.pause(paused);
    }
}

struct HostStream {
    audio: Audio,
    handle: u32,
}

impl Output for HostStream {
    fn open(&mut self, rate: u32, channels: u16, volume: f32, paused: bool) -> bool {
        self.handle = self.audio.stream_open(rate, channels, volume).unwrap_or(0);
        if self.handle != 0 && paused {
            self.audio.stream_set_paused(self.handle, true);
        }
        self.handle != 0
    }
    fn close(&mut self) {
        self.audio.stream_close(std::mem::take(&mut self.handle));
    }
    fn write(&mut self, samples: &[f32]) -> usize {
        self.audio.stream_write(self.handle, samples)
    }
    fn queued_frames(&self) -> usize {
        self.audio.stream_queued(self.handle)
    }
    fn volume(&mut self, volume: f32) {
        self.audio.stream_set_volume(self.handle, volume);
    }
    fn pause(&mut self, paused: bool) {
        self.audio.stream_set_paused(self.handle, paused);
    }
}

/// Places the hooks. Only before the title runs.
pub fn init(host: Host, scripts: &Path) -> Result<(), String> {
    let dir = CString::new(scripts.as_os_str().as_bytes()).map_err(|_| "the mod folder has a NUL in its name")?;
    let _ = HOST.set(host);
    MUSIC.get_or_init(|| Music::new(HostStream { audio: host.audio(), handle: 0 }));
    let table = TABLE.get_or_init(|| VieHost {
        base: host.title_base() as u64,
        scripts_dir: dir.into_raw(),
        log,
        status,
        guard,
        detour,
        music_play,
        music_stop,
        music_volume,
        music_paused,
    });
    // SAFETY: `table` is static; the caller checked the title's build.
    if unsafe { vie_init(table) } {
        Ok(())
    } else {
        Err("the title's animation functions could not be hooked (see the lines above)".into())
    }
}

pub fn event(json: &str) {
    unsafe { vie_event(json.as_ptr(), json.len()) };
}

pub fn tick(dt: f64) {
    unsafe { vie_tick(dt) };
}

pub fn take_status() -> Vec<String> {
    std::mem::take(&mut *STATUS.lock().unwrap_or_else(|e| e.into_inner()))
}

pub fn shutdown() {
    unsafe { vie_shutdown() };
    if let Some(m) = MUSIC.get() {
        m.shutdown();
    }
}
