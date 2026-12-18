//! The mod's settings in the title's Settings > PengVIn > Mods page, under the script's own names.

use std::sync::OnceLock;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};

use pengvin_mod::Host;
use pengvin_mod::config::ConfigId;

use crate::input::{PAD_BUTTONS, WHEEL_KEYS};

#[derive(Clone, Debug, PartialEq)]
pub enum Value {
    Bool(bool),
    Number(f64),
    Text(&'static str),
}

const SWITCHES: [(&str, &str, &str, bool); 7] = [
    ("music", "Emote music", "Play each emote's song.", true),
    ("ui_sounds", "Wheel sounds", "Sounds when moving through the wheel and starting an emote.", true),
    ("cancel_on_move", "Moving ends the emote", "Walking emotes walk with you instead.", true),
    ("quick_tap", "Tap to stop or repeat", "A quick tap of the wheel button stops the emote, or repeats the last one.", false),
    ("wheel_in_vehicle", "Wheel in vehicles", "The wheel button is the radio's in a car.", false),
    ("slow_wheel", "Slow motion while choosing", "Slow the game down while the wheel is open.", false),
    ("show_hud", "Show the emote's name", "Show what is playing at the bottom of the screen.", false),
];

#[derive(Default)]
struct Ids {
    switches: [ConfigId; SWITCHES.len()],
    volume: ConfigId,
    key: ConfigId,
    pad: ConfigId,
    page: ConfigId,
}

static IDS: OnceLock<Ids> = OnceLock::new();
static CHANGED: AtomicBool = AtomicBool::new(false);
static RESET: AtomicBool = AtomicBool::new(false);

unsafe extern "C" fn on_bool(_: usize, _: ConfigId, _: bool) {
    CHANGED.store(true, Relaxed);
}
unsafe extern "C" fn on_int(_: usize, _: ConfigId, _: i64) {
    CHANGED.store(true, Relaxed);
}
unsafe extern "C" fn on_choice(_: usize, _: ConfigId, _: u32) {
    CHANGED.store(true, Relaxed);
}
unsafe extern "C" fn on_reset(_: usize, _: ConfigId) {
    RESET.store(true, Relaxed);
}

pub fn register(host: Host) {
    let c = host.config();
    let mut ids = Ids::default();
    let pads: Vec<&str> = PAD_BUTTONS.iter().map(|b| b.1).collect();
    ids.pad = c.register_choice("pad_button", "Wheel button", "Hold it to open the wheel, let go to play.", &pads, 0, Some(on_choice), 0).unwrap_or(0);
    ids.key = c.register_choice("wheel_key", "Wheel key", "Hold it to open the wheel, let go to play.", &WHEEL_KEYS, 0, Some(on_choice), 0).unwrap_or(0);
    ids.page = c.register_choice("pad_page_mode", "Page buttons", "Change pages while the wheel is open.", &["LB / RB", "LT / RT"], 0, Some(on_choice), 0).unwrap_or(0);
    ids.volume = c.register_int("music_volume", "Music volume (%)", "How loud the emotes' songs are.", 100, 25, 175, 25, Some(on_int), 0).unwrap_or(0);
    for (id, (key, label, about, default)) in ids.switches.iter_mut().zip(SWITCHES) {
        *id = c.register_bool(key, label, about, default, Some(on_bool), 0).unwrap_or(0);
    }
    c.register_button("reset", "Stop and reset", "If your character gets stuck: ends the emote and its music.", on_reset, 0);
    let _ = IDS.set(ids);
}

pub fn take_changed() -> bool {
    CHANGED.swap(false, Relaxed)
}

pub fn take_reset() -> bool {
    RESET.swap(false, Relaxed)
}

pub fn binds(host: Host) -> (&'static str, &'static str) {
    let (Some(ids), c) = (IDS.get(), host.config()) else { return (WHEEL_KEYS[0], PAD_BUTTONS[0].0) };
    let pick = |id: ConfigId| if id == 0 { 0 } else { c.get_choice(id) as usize };
    (
        WHEEL_KEYS.get(pick(ids.key)).unwrap_or(&WHEEL_KEYS[0]),
        PAD_BUTTONS.get(pick(ids.pad)).unwrap_or(&PAD_BUTTONS[0]).0,
    )
}

pub fn values(host: Host) -> Vec<(&'static str, Value)> {
    let c = host.config();
    let (key, pad) = binds(host);
    let mut out = vec![("wheel_key", Value::Text(key)), ("pad_button", Value::Text(pad))];
    let Some(ids) = IDS.get() else { return out };
    if ids.volume != 0 {
        out.push(("music_volume", Value::Number(c.get_int(ids.volume) as f64 / 100.0)));
    }
    let triggers = ids.page != 0 && c.get_choice(ids.page) == 1;
    out.push(("pad_page_mode", Value::Text(if triggers { "TRIGGERS" } else { "BUMPERS" })));
    for (&id, (key, ..)) in ids.switches.iter().zip(SWITCHES) {
        if id != 0 {
            out.push((key, Value::Bool(c.get_bool(id))));
        }
    }
    out
}
