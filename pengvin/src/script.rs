//! Runs `scripts/vi_emotes.luau` with the part of VISE's `vise` library it uses.

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::mpsc::{Sender, channel};
use std::sync::{Arc, Mutex, MutexGuard};

use mlua::thread::ThreadStatus;
use mlua::{Buffer, Error, Function, Lua, MultiValue, Result, Table, Thread, Value as Lv, Variadic};
use pengvin_mod::{Host, LogLevel};

use crate::draw::Draw;
use crate::input::Input;
use crate::settings::{self, Value};
use crate::sig::{Kind, Sig, joaat, vec3, vec3_cells};
use crate::{natives::Natives, wav::Wav};

/// After this many errors the log has seen enough.
const MAX_ERRORS: u32 = 30;

struct Handler {
    run: Function,
    /// Set while the handler waits for a later tick.
    waiting: Option<Thread>,
}

#[derive(Default)]
struct Registry {
    ticks: Vec<Handler>,
    huds: Vec<Function>,
    events: Vec<(String, Function)>,
    unloads: Vec<Function>,
}

/// What the script's world needs from the mod; a test supplies its own.
pub trait World: Send + Sync + 'static {
    fn log(&self, level: LogLevel, text: &str);
    fn settings(&self) -> Vec<(&'static str, Value)>;
    /// Sends a message to the pose plugin and returns what it answered.
    fn pose(&self, json: &str) -> Vec<String>;
    fn available(&self) -> bool;
    fn resolve(&self, name: &str) -> Option<u64>;
    fn invoke(&self, hash: u64, args: &[u64]) -> Option<[u64; 16]>;
    fn read(&self, address: usize, out: &mut [u8]) -> bool;
    fn play(&self, path: &str) -> bool;
    /// Whether the title's radio menu is showing, for a car or a radio out in the world.
    fn radio_menu_open(&self) -> bool;
}

pub struct Live {
    host: Host,
    natives: Natives,
    sounds: HashMap<String, Arc<(u32, u16, Vec<f32>)>>,
    speaker: Mutex<Sender<Arc<(u32, u16, Vec<f32>)>>>,
}

impl Live {
    pub fn new(host: Host, scripts: &Path) -> Self {
        let sounds = ["nav", "open", "play"]
            .into_iter()
            .filter_map(|n| {
                let name = format!("vi_emotes/ui/{n}.wav");
                let wav = Wav::load(&scripts.join(&name))?;
                Some((name, Arc::new((wav.rate, wav.channels, wav.to_f32()))))
            })
            .collect();
        let (speaker, wanted) = channel::<Arc<(u32, u16, Vec<f32>)>>();
        // Opening a voice can take a moment, so not on the script thread.
        let _ = std::thread::Builder::new().name("vi-emotes-ui-sound".into()).spawn(move || {
            for (i, sound) in wanted.into_iter().enumerate() {
                host.audio().play_pcm(i as u32 % 4, sound.0, sound.1, &sound.2, 0.7);
            }
        });
        Self { host, natives: Natives::new(host), sounds, speaker: Mutex::new(speaker) }
    }

    pub fn set_ready(&self, ready: bool) {
        self.natives.set_ready(ready);
    }
}

impl World for Live {
    fn log(&self, level: LogLevel, text: &str) {
        self.host.log(level, text);
    }
    fn settings(&self) -> Vec<(&'static str, Value)> {
        settings::values(self.host)
    }
    fn pose(&self, json: &str) -> Vec<String> {
        crate::pose::event(json);
        crate::pose::take_status()
    }
    fn available(&self) -> bool {
        self.natives.available()
    }
    fn resolve(&self, name: &str) -> Option<u64> {
        self.natives.resolve(name)
    }
    fn invoke(&self, hash: u64, args: &[u64]) -> Option<[u64; 16]> {
        self.natives.invoke(hash, args)
    }
    fn read(&self, address: usize, out: &mut [u8]) -> bool {
        self.natives.read(address, out)
    }
    fn play(&self, path: &str) -> bool {
        let Some(sound) = self.sounds.get(path) else { return false };
        lock(&self.speaker).send(Arc::clone(sound)).is_ok()
    }
    fn radio_menu_open(&self) -> bool {
        self.natives.radio_menu_open()
    }
}

/// The drawing the script may do, only while its HUD function runs.
pub trait Canvas: Send + 'static {
    fn size(&self) -> (f32, f32);
    fn push_font(&mut self, size: f32);
    fn pop_font(&mut self);
    fn reset(&mut self);
    fn measure(&self, text: &str) -> (f32, f32);
    fn text(&self, x: f32, y: f32, text: &str, colour: [f32; 4], centred: bool);
    fn rect(&self, at: [f32; 4], colour: [f32; 4]);
    fn image(&mut self, name: &str, at: [f32; 4], alpha: f32) -> Option<bool>;
}

impl Canvas for Draw {
    fn size(&self) -> (f32, f32) {
        self.size()
    }
    fn push_font(&mut self, size: f32) {
        self.push_font(size);
    }
    fn pop_font(&mut self) {
        self.pop_font();
    }
    fn reset(&mut self) {
        self.reset();
    }
    fn measure(&self, text: &str) -> (f32, f32) {
        self.measure(text)
    }
    fn text(&self, x: f32, y: f32, text: &str, colour: [f32; 4], centred: bool) {
        self.text(x, y, text, colour, centred);
    }
    fn rect(&self, at: [f32; 4], colour: [f32; 4]) {
        self.rect(at, colour);
    }
    fn image(&mut self, name: &str, at: [f32; 4], alpha: f32) -> Option<bool> {
        self.image(name, at, alpha)
    }
}

fn lock<T: ?Sized>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

pub struct Script {
    lua: Lua,
    world: Arc<dyn World>,
    canvas: Arc<Mutex<dyn Canvas>>,
    registry: Arc<Mutex<Registry>>,
    errors: u32,
}

impl Script {
    pub fn load(scripts: &Path, world: Arc<dyn World>, canvas: Arc<Mutex<dyn Canvas>>, input: Arc<Input>) -> std::result::Result<Self, String> {
        let lua = Lua::new();
        let registry = Arc::new(Mutex::new(Registry::default()));
        library(&lua, scripts.to_owned(), &world, &canvas, &input, &registry).map_err(|e| format!("script library: {e}"))?;
        let path = scripts.join("vi_emotes.luau");
        let source = std::fs::read_to_string(&path).map_err(|e| format!("{}: {e}", path.display()))?;
        lua.load(source).set_name("=vi_emotes.luau").exec().map_err(|e| format!("vi_emotes.luau: {e}"))?;
        Ok(Self { lua, world, canvas, registry, errors: 0 })
    }

    fn check<T>(&mut self, what: &str, result: Result<T>) {
        if let Err(e) = result {
            self.errors += 1;
            if self.errors <= MAX_ERRORS {
                self.world.log(LogLevel::Error, &format!("{what}: {e}"));
            }
        }
    }

    pub fn emit(&mut self, name: &str, pairs: &[(&str, Value)]) {
        let result = (|| {
            let t = self.lua.create_table()?;
            for (k, v) in pairs {
                match v {
                    Value::Bool(b) => t.set(*k, *b)?,
                    Value::Number(n) => t.set(*k, *n)?,
                    Value::Text(s) => t.set(*k, *s)?,
                }
            }
            deliver(&self.registry, name, &t)
        })();
        self.check(name, result);
    }

    /// Passes on what the pose plugin said outside an `emit`.
    pub fn pose_status(&mut self, lines: &[String]) {
        for line in lines {
            let result = flat(&self.lua, line).and_then(|t| deliver(&self.registry, "vi_emotes:pose_status", &t));
            self.check("pose_status", result);
        }
    }

    pub fn tick(&mut self, dt: f64) {
        let count = lock(&self.registry).ticks.len();
        for i in 0..count {
            let (run, waiting) = {
                let h = &mut lock(&self.registry).ticks[i];
                (h.run.clone(), h.waiting.take())
            };
            let result = (|| {
                let thread = match waiting {
                    Some(t) => t,
                    None => self.lua.create_thread(run)?,
                };
                thread.resume::<MultiValue>(dt)?;
                if thread.status() == ThreadStatus::Resumable {
                    lock(&self.registry).ticks[i].waiting = Some(thread);
                }
                Ok(())
            })();
            self.check("tick", result);
        }
        let huds = lock(&self.registry).huds.clone();
        for hud in huds {
            let result = hud.call::<()>(());
            lock(&self.canvas).reset();
            self.check("hud", result);
        }
    }

    pub fn unload(&mut self, reason: &str) {
        let all = std::mem::take(&mut lock(&self.registry).unloads);
        for f in all {
            let result = f.call::<()>(reason);
            self.check("unload", result);
        }
    }
}

fn deliver(registry: &Mutex<Registry>, name: &str, payload: &Table) -> Result<()> {
    let to: Vec<Function> = lock(registry).events.iter().filter(|e| e.0 == name).map(|e| e.1.clone()).collect();
    to.iter().try_for_each(|f| f.call::<()>(payload))
}

/// Reads the pose plugin's `{"key":"value",...}`, whose strings never need escapes.
fn flat(lua: &Lua, json: &str) -> Result<Table> {
    let t = lua.create_table()?;
    let strings: Vec<&str> = json.split('"').skip(1).step_by(2).collect();
    for pair in strings.chunks_exact(2) {
        t.set(pair[0], pair[1])?;
    }
    Ok(t)
}

/// Writes a table of strings the same way.
fn to_flat(t: &Table) -> Result<String> {
    let mut out = String::from("{");
    for pair in t.pairs::<String, String>() {
        let (k, v) = pair?;
        if k.contains(['"', '\\']) || v.contains(['"', '\\']) {
            return Err(Error::runtime("quotes cannot be sent to the pose plugin"));
        }
        if out.len() > 1 {
            out.push(',');
        }
        out.push_str(&format!("\"{k}\":\"{v}\""));
    }
    out.push('}');
    Ok(out)
}

fn bytes16(v: &Lv) -> Option<[u8; 16]> {
    match v {
        Lv::String(s) => s.as_bytes().as_ref().try_into().ok(),
        _ => None,
    }
}

fn number(v: &Lv) -> Option<f64> {
    match v {
        Lv::Integer(i) => Some(*i as f64),
        Lv::Number(n) if n.is_finite() => Some(*n),
        _ => None,
    }
}

fn whole(v: &Lv) -> Option<u64> {
    if let Lv::String(s) = v {
        let s = s.to_str().ok()?;
        return match s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) {
            Some(hex) => u64::from_str_radix(hex, 16).ok(),
            None => s.parse().ok(),
        };
    }
    let n = number(v)?;
    (n.fract() == 0.0).then(|| if n < 0.0 { n as i64 as u64 } else { n as u64 })
}

/// A 16-byte aligned copy of a Luau buffer for the length of a call: the title uses aligned moves.
#[repr(C, align(16))]
#[derive(Clone, Copy)]
struct Block([u8; 16]);

fn call(lua: &Lua, world: &dyn World, name: &str, text: &str, sig: &Sig, values: &[Lv]) -> Result<MultiValue> {
    if !world.available() {
        return Err(Error::runtime("natives are not available now"));
    }
    let hash = world.resolve(name).ok_or_else(|| Error::runtime(format!("no native {name}")))?;
    let mut cells: Vec<u64> = Vec::with_capacity(16);
    let mut copies: Vec<(Buffer, Vec<Block>)> = Vec::new();
    let mut values = values.iter();
    for (i, kind) in sig.args.iter().enumerate() {
        let wrong = || Error::runtime(format!("{name}: argument {} does not fit \"{text}\"", i + 1));
        let mut next = || values.next().ok_or_else(wrong);
        match kind {
            Kind::U64 | Kind::I64 => cells.push(whole(next()?).ok_or_else(wrong)?),
            Kind::U32 | Kind::I32 => cells.push(u64::from(whole(next()?).ok_or_else(wrong)? as u32)),
            Kind::Bool => match next()? {
                Lv::Boolean(b) => cells.push(u64::from(*b)),
                other => cells.push(u64::from(whole(other).ok_or_else(wrong)? != 0)),
            },
            Kind::F32 => cells.push(u64::from((number(next()?).ok_or_else(wrong)? as f32).to_bits())),
            Kind::Handle => {
                let h = bytes16(next()?).ok_or_else(wrong)?;
                cells.extend(h.chunks_exact(8).map(|c| u64::from_le_bytes(c.try_into().expect("8 bytes"))));
            }
            Kind::Vec3 => {
                let mut v = [0.0; 3];
                for part in &mut v {
                    *part = number(next()?).ok_or_else(wrong)? as f32;
                }
                cells.extend(vec3_cells(v));
            }
            Kind::Buffer => {
                let Lv::Buffer(b) = next()? else { return Err(wrong()) };
                let data = b.to_vec();
                let mut blocks = vec![Block([0; 16]); data.len().div_ceil(16).max(1)];
                for (block, part) in blocks.iter_mut().zip(data.chunks(16)) {
                    block.0[..part.len()].copy_from_slice(part);
                }
                cells.push(blocks.as_mut_ptr() as u64);
                copies.push((b.clone(), blocks));
            }
        }
    }
    if values.next().is_some() {
        return Err(Error::runtime(format!("{name}: too many arguments for \"{text}\"")));
    }
    let got = world.invoke(hash, &cells);
    for (buffer, blocks) in &copies {
        let data: Vec<u8> = blocks.iter().flat_map(|b| b.0).take(buffer.len()).collect();
        buffer.write_bytes(0, &data);
    }
    let got = got.ok_or_else(|| Error::runtime(format!("{name} failed")))?;
    let mut out = MultiValue::new();
    let mut at = 0;
    for kind in &sig.results {
        let cell = got[at];
        at += 1;
        match kind {
            Kind::U64 | Kind::I64 => out.push_back(Lv::String(lua.create_string(format!("0x{cell:016X}"))?)),
            Kind::U32 => out.push_back(Lv::Number(f64::from(cell as u32))),
            Kind::I32 => out.push_back(Lv::Number(f64::from(cell as u32 as i32))),
            Kind::Bool => out.push_back(Lv::Boolean(cell as u32 != 0)),
            Kind::F32 => out.push_back(Lv::Number(f64::from(f32::from_bits(cell as u32)))),
            Kind::Handle => {
                let bytes: Vec<u8> = [cell, got[at]].iter().flat_map(|c| c.to_le_bytes()).collect();
                at += 1;
                out.push_back(Lv::String(lua.create_string(bytes)?));
            }
            Kind::Vec3 => {
                out.extend(vec3([cell, got[at]]).map(|v| Lv::Number(f64::from(v))));
                at += 1;
            }
            Kind::Buffer => unreachable!("refused by Sig::parse"),
        }
    }
    Ok(out)
}

fn library(
    lua: &Lua,
    scripts: PathBuf,
    world: &Arc<dyn World>,
    canvas: &Arc<Mutex<dyn Canvas>>,
    input: &Arc<Input>,
    registry: &Arc<Mutex<Registry>>,
) -> Result<()> {
    let vise = lua.create_table()?;

    let w = Arc::clone(world);
    vise.set("log", lua.create_function(move |_, text: String| {
        w.log(LogLevel::Info, &text);
        Ok(())
    })?)?;
    vise.set("joaat", lua.create_function(|_, text: String| Ok(joaat(&text)))?)?;
    vise.set("wait", lua.load("return function() coroutine.yield() end").eval::<Function>()?)?;
    let r = Arc::clone(registry);
    vise.set("on_tick", lua.create_function(move |_, run: Function| {
        lock(&r).ticks.push(Handler { run, waiting: None });
        Ok(())
    })?)?;
    let r = Arc::clone(registry);
    vise.set("on_unload", lua.create_function(move |_, f: Function| {
        lock(&r).unloads.push(f);
        Ok(())
    })?)?;

    let native = lua.create_table()?;
    let w = Arc::clone(world);
    native.set("available", lua.create_function(move |_, ()| Ok(w.available()))?)?;
    native.set("handle_valid", lua.create_function(|_, v: Lv| Ok(bytes16(&v).is_some_and(|b| b != [0; 16])))?)?;
    let w = Arc::clone(world);
    let sigs: Mutex<HashMap<String, Arc<Sig>>> = Mutex::default();
    native.set("call", lua.create_function(move |lua, (name, text, args): (String, String, Variadic<Lv>)| {
        let known = lock(&sigs).get(&text).cloned();
        let sig = match known {
            Some(s) => s,
            None => {
                let s = Arc::new(Sig::parse(&text).ok_or_else(|| Error::runtime(format!("bad signature \"{text}\"")))?);
                lock(&sigs).insert(text.clone(), Arc::clone(&s));
                s
            }
        };
        call(lua, &*w, &name, &text, &sig, &args)
    })?)?;
    vise.set("native", native)?;

    let memory = lua.create_table()?;
    let w = Arc::clone(world);
    memory.set("read", lua.create_function(move |lua, (address, size): (f64, usize)| {
        if !(1..=8192).contains(&size) {
            return Err(Error::runtime("size must be 1 to 8192"));
        }
        let mut out = vec![0; size];
        if w.read(address as usize, &mut out) { lua.create_buffer(out).map(Some) } else { Ok(None) }
    })?)?;
    vise.set("memory", memory)?;

    // PengVIn's own addition for the script.
    let pengvin = lua.create_table()?;
    let w = Arc::clone(world);
    pengvin.set("radio_menu_open", lua.create_function(move |_, ()| Ok(w.available() && w.radio_menu_open()))?)?;
    vise.set("pengvin", pengvin)?;

    let events = lua.create_table()?;
    let r = Arc::clone(registry);
    events.set("on", lua.create_function(move |_, (name, f): (String, Function)| {
        lock(&r).events.push((name, f));
        Ok(())
    })?)?;
    let (w, r, i) = (Arc::clone(world), Arc::clone(registry), Arc::clone(input));
    events.set("emit", lua.create_function(move |lua, (name, t): (String, Table)| {
        if name != "vi_emotes:pose" {
            return deliver(&r, &name, &t);
        }
        if t.get::<Option<String>>("cmd")?.as_deref() == Some("wheel") {
            i.set_open(t.get::<Option<String>>("open")?.as_deref() == Some("1"));
        }
        for line in w.pose(&to_flat(&t)?) {
            deliver(&r, "vi_emotes:pose_status", &flat(lua, &line)?)?;
        }
        Ok(())
    })?)?;
    vise.set("events", events)?;

    let storage = lua.create_table()?;
    let w = Arc::clone(world);
    storage.set("get", lua.create_function(move |lua, _: Lv| {
        let t = lua.create_table()?;
        // The script's current version: these are not settings it has to bring up to date.
        t.set("version", 10)?;
        for (k, v) in w.settings() {
            match v {
                Value::Bool(b) => t.set(k, b)?,
                Value::Number(n) => t.set(k, n)?,
                Value::Text(s) => t.set(k, s)?,
            }
        }
        Ok(t)
    })?)?;
    // The host keeps the settings.
    storage.set("set", lua.create_function(|_, _: MultiValue| Ok(()))?)?;
    vise.set("storage", storage)?;

    let keys = lua.create_table()?;
    for (name, edge) in [("is_down", false), ("just_pressed", true)] {
        let i = Arc::clone(input);
        keys.set(name, lua.create_function(move |_, key: String| Ok(i.key(&key, edge)))?)?;
    }
    for (name, edge) in [("pad_is_down", false), ("pad_just_pressed", true)] {
        let i = Arc::clone(input);
        keys.set(name, lua.create_function(move |_, button: String| Ok(i.pad(&button, edge)))?)?;
    }
    let i = Arc::clone(input);
    keys.set("pad_axis", lua.create_function(move |_, axis: String| Ok(i.axis(&axis)))?)?;
    vise.set("input", keys)?;

    let audio = lua.create_table()?;
    let w = Arc::clone(world);
    audio.set("play", lua.create_function(move |_, path: String| Ok(w.play(&path)))?)?;
    // Emote music goes through the pose plugin, which is always there; nothing plays in 3D.
    audio.set("play_at", lua.create_function(|_, _: MultiValue| Ok(Lv::Nil))?)?;
    for name in ["playing", "stop", "move", "listener"] {
        audio.set(name, lua.create_function(|_, _: MultiValue| Ok(false))?)?;
    }
    vise.set("audio", audio)?;

    let ui = lua.create_table()?;
    let r = Arc::clone(registry);
    ui.set("on_hud", lua.create_function(move |_, f: Function| {
        lock(&r).huds.push(f);
        Ok(())
    })?)?;
    let c = Arc::clone(canvas);
    ui.set("viewport_size", lua.create_function(move |_, ()| Ok(lock(&c).size()))?)?;
    // A font is its size: the host has one typeface.
    ui.set("load_font", lua.create_function(|_, (_, size): (String, f32)| Ok(size))?)?;
    let c = Arc::clone(canvas);
    ui.set("push_font", lua.create_function(move |_, size: f32| {
        lock(&c).push_font(size);
        Ok(true)
    })?)?;
    let c = Arc::clone(canvas);
    ui.set("pop_font", lua.create_function(move |_, ()| {
        lock(&c).pop_font();
        Ok(())
    })?)?;
    let c = Arc::clone(canvas);
    ui.set("measure_text", lua.create_function(move |_, text: String| Ok(lock(&c).measure(&text)))?)?;
    for (name, centred) in [("draw_text", false), ("draw_text_centered", true)] {
        let c = Arc::clone(canvas);
        ui.set(name, lua.create_function(move |_, (x, y, text, r, g, b, a): (f32, f32, String, f32, f32, f32, f32)| {
            lock(&c).text(x, y, &text, [r, g, b, a], centred);
            Ok(())
        })?)?;
    }
    let c = Arc::clone(canvas);
    ui.set("draw_rect", lua.create_function(move |_, (x, y, w, h, r, g, b, a): (f32, f32, f32, f32, f32, f32, f32, f32)| {
        lock(&c).rect([x, y, w, h], [r, g, b, a]);
        Ok(())
    })?)?;
    let c = Arc::clone(canvas);
    ui.set("draw_image", lua.create_function(move |_, (path, x, y, w, h, _r, _g, _b, a): (String, f32, f32, f32, f32, Lv, Lv, Lv, Option<f32>)| {
        Ok(lock(&c).image(&path, [x, y, w, h], a.unwrap_or(1.0)))
    })?)?;
    vise.set("ui", ui)?;

    lua.globals().set("vise", vise)?;
    let loaded = lua.create_table()?;
    lua.globals().set("require", lua.create_function(move |lua, name: String| {
        if let Some(v) = loaded.get::<Option<Table>>(&*name)? {
            return Ok(v);
        }
        if name.is_empty() || !name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_') {
            return Err(Error::runtime("bad module name"));
        }
        let source = std::fs::read_to_string(scripts.join("lib").join(format!("{name}.luau")))
            .map_err(|_| Error::runtime(format!("no module {name}")))?;
        let v: Table = lua.load(source).set_name(format!("={name}.luau")).eval()?;
        loaded.set(&*name, &v)?;
        Ok(v)
    })?)?;
    Ok(())
}

