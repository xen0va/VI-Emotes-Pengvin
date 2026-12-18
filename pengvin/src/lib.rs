//! VI Emotes for PengVIn: skicarver522's emote wheel (https://github.com/skicarver522/VI-Emotes),
//! written for VISE on Windows. `../poseplug/src/plugin.cpp` is its pose plugin, `../scripts/` its wheel.

mod draw;
mod input;
mod music;
mod natives;
mod pose;
mod script;
mod settings;
mod sig;
mod wav;
#[cfg(test)]
mod wheel_test;

use crate::input::Input;

use std::path::Path;
use std::sync::{Arc, Mutex};

use pengvin_mod::input::Pad;
use pengvin_mod::{Host, LogLevel, NativeMod, declare_mod};

use crate::draw::Draw;
use crate::script::{Live, Script};
use crate::settings::Value;

/// The title build the plugin's addresses are from.
const TITLE_1_0_2_1: u32 = 0x6AF7_83D4;

struct Emotes {
    host: Host,
    input: Arc<Input>,
    world: Arc<Live>,
    script: Mutex<Script>,
}

impl Emotes {
    fn apply_binds(&self) {
        let (key, pad) = settings::binds(self.host);
        self.input.set_binds(key, pad);
    }
}

impl NativeMod for Emotes {
    const HAS_KEY_LISTENER: bool = true;
    const HAS_MOUSE_LISTENER: bool = true;
    const HAS_GAMEPAD_LISTENER: bool = true;

    fn init(host: Host) -> Result<Self, String> {
        if host.title_timestamp() != TITLE_1_0_2_1 {
            return Err("VI Emotes needs game version 1.0.2.1".into());
        }
        let scripts = Path::new(host.mod_dir()).join("scripts");
        if !scripts.join("vi_emotes/poses").is_dir() {
            return Err(format!("the animations are missing from {}", scripts.display()));
        }
        settings::register(host);
        let input = Arc::new(Input::default());
        let world = Arc::new(Live::new(host, &scripts));
        let canvas = Arc::new(Mutex::new(Draw::new(host, scripts.clone())));
        let script = Script::load(&scripts, world.clone(), canvas, Arc::clone(&input))?;
        // Last, so a mod that could not start leaves the title as it was.
        pose::init(host, &scripts)?;
        let emotes = Self { host, input, world, script: Mutex::new(script) };
        emotes.apply_binds();
        Ok(emotes)
    }

    fn tick(&self, _frame: u32, dt: f64, player_ready: bool) {
        let mut script = self.script.lock().unwrap_or_else(|e| e.into_inner());
        self.world.set_ready(player_ready);
        if settings::take_changed() {
            self.apply_binds();
            script.emit("pengvin:settings", &settings::values(self.host));
        }
        if settings::take_reset() {
            script.emit("pengvin:reset", &[]);
        }
        let notches = self.input.poll(self.host);
        if notches != 0 {
            script.emit("vi_emotes:pose_status", &[("cmd", Value::Text("wheel")), ("delta", Value::Number(notches.into()))]);
        }
        pose::tick(dt);
        script.pose_status(&pose::take_status());
        script.tick(dt);
    }

    fn on_key(&self, vk: u8, _down: bool, _repeats: u16, _modifiers: u8) -> bool {
        self.input.on_key(vk)
    }

    fn on_mouse(&self, _buttons: u8, dx: i32, dy: i32, wheel: i32) -> bool {
        self.input.on_mouse(dx, dy, wheel)
    }

    fn on_gamepad(&self, slot: u32, _connected: bool, pad: &mut Pad) -> u32 {
        self.input.on_gamepad(slot, pad)
    }

    fn shutdown(&self) {
        self.script.lock().unwrap_or_else(|e| e.into_inner()).unload("shutdown");
        pose::shutdown();
        self.host.log(LogLevel::Info, "stopped");
    }
}

declare_mod!(Emotes);
