//! The whole wheel script against a stand-in title: natives, pose plugin and screen.

use std::path::Path;
use std::sync::{Arc, Mutex};

use pengvin_mod::LogLevel;
use pengvin_mod::input::*;

use crate::input::{Input, Snapshot};
use crate::script::{Canvas, Script, World};
use crate::settings::Value;

const PED: [u64; 2] = [0x1122_3344_5566_7788, 0x99AA];
const PED_HEX: &str = "8877665544332211aa99000000000000";

#[derive(Default)]
struct Title {
    errors: Mutex<Vec<String>>,
    names: Mutex<Vec<String>>,
    calls: Mutex<Vec<(String, Vec<u64>)>>,
    pose: Mutex<Vec<String>>,
    sounds: Mutex<Vec<String>>,
    in_vehicle: Mutex<bool>,
    radio_menu: Mutex<bool>,
}

impl World for Title {
    fn log(&self, level: LogLevel, text: &str) {
        println!("{text}");
        if matches!(level, LogLevel::Error) {
            self.errors.lock().unwrap().push(text.into());
        }
    }
    fn settings(&self) -> Vec<(&'static str, Value)> {
        vec![("wheel_key", Value::Text("T")), ("pad_button", Value::Text("DPAD_LEFT")), ("music_volume", Value::Number(1.0))]
    }
    fn pose(&self, json: &str) -> Vec<String> {
        self.pose.lock().unwrap().push(json.into());
        if json.contains("\"hello\"") {
            return vec![r#"{"cmd":"ready","version":"1.0.15","music":"1"}"#.into()];
        }
        Vec::new()
    }
    fn available(&self) -> bool {
        true
    }
    fn radio_menu_open(&self) -> bool {
        *self.radio_menu.lock().unwrap()
    }
    fn resolve(&self, name: &str) -> Option<u64> {
        let mut names = self.names.lock().unwrap();
        names.push(name.into());
        Some(names.len() as u64)
    }
    fn invoke(&self, hash: u64, args: &[u64]) -> Option<[u64; 16]> {
        let name = self.names.lock().unwrap()[hash as usize - 1].clone();
        let mut out = [0; 16];
        match name.as_str() {
            "PLAYER::PLAYER_PED_ID" => out[..2].copy_from_slice(&PED),
            "ENTITY::DOES_ENTITY_EXIST" => out[0] = u64::from(args == PED),
            "ENTITY::GET_ENTITY_HEALTH" => out[0] = 200,
            "PED::IS_PED_IN_ANY_VEHICLE" => out[0] = u64::from(*self.in_vehicle.lock().unwrap()),
            "MISC::GET_FRAME_TIME" => out[0] = u64::from(0.016f32.to_bits()),
            _ => {}
        }
        self.calls.lock().unwrap().push((name, args.to_vec()));
        Some(out)
    }
    fn read(&self, _: usize, _: &mut [u8]) -> bool {
        false
    }
    fn play(&self, path: &str) -> bool {
        let known = path.starts_with("vi_emotes/ui/");
        if known {
            self.sounds.lock().unwrap().push(path.into());
        }
        known
    }
}

#[derive(Default)]
struct Screen {
    images: Vec<(String, [f32; 4], f32)>,
    fonts: usize,
}

impl Canvas for Screen {
    fn size(&self) -> (f32, f32) {
        (2560.0, 1440.0)
    }
    fn push_font(&mut self, _: f32) {
        self.fonts += 1;
    }
    fn pop_font(&mut self) {
        self.fonts -= 1;
    }
    fn reset(&mut self) {
        assert_eq!(self.fonts, 0);
    }
    fn measure(&self, text: &str) -> (f32, f32) {
        (text.len() as f32 * 12.0, 24.0)
    }
    fn text(&self, _: f32, _: f32, _: &str, _: [f32; 4], _: bool) {}
    fn rect(&self, at: [f32; 4], _: [f32; 4]) {
        assert!(at[2] < 1500.0, "nothing covers the screen");
    }
    fn image(&mut self, name: &str, at: [f32; 4], alpha: f32) -> Option<bool> {
        self.images.push((name.into(), at, alpha));
        Some(true)
    }
}

struct Game {
    title: Arc<Title>,
    screen: Arc<Mutex<Screen>>,
    input: Arc<Input>,
    script: Script,
    now: Snapshot,
}

impl Game {
    fn new() -> Self {
        let (title, screen, input) = (Arc::new(Title::default()), Arc::new(Mutex::new(Screen::default())), Arc::new(Input::default()));
        input.set_binds("T", "DPAD_LEFT");
        let dir = Path::new(env!("CARGO_MANIFEST_DIR")).join("../scripts");
        let script = Script::load(&dir, title.clone(), screen.clone(), input.clone()).unwrap();
        let mut game = Self { title, screen, input, script, now: Snapshot::default() };
        game.run(200);
        game
    }
    fn run(&mut self, ticks: usize) {
        for _ in 0..ticks {
            let notches = self.input.advance(self.now);
            if notches != 0 {
                self.script.emit("vi_emotes:pose_status", &[("cmd", Value::Text("wheel")), ("delta", Value::Number(notches.into()))]);
            }
            self.screen.lock().unwrap().images.clear();
            self.script.tick(1.0 / 60.0);
        }
        assert_eq!(*self.title.errors.lock().unwrap(), Vec::<String>::new());
    }
    fn key(&mut self, vk: u8, down: bool) {
        self.now.keys[usize::from(vk)] = down;
    }
    fn sent(&self) -> Vec<String> {
        std::mem::take(&mut *self.title.pose.lock().unwrap())
    }
    fn called(&self, name: &str) -> Vec<Vec<u64>> {
        self.title.calls.lock().unwrap().iter().filter(|c| c.0 == name).map(|c| c.1.clone()).collect()
    }
    fn shown(&self, part: &str) -> bool {
        self.screen.lock().unwrap().images.iter().any(|i| i.0.contains(part) && i.2 > 0.0)
    }
    /// Picks slot `slot` of the first page with the number key.
    fn pick(&mut self, slot: u8) {
        self.key(VK_T, true);
        self.run(15);
        self.key(b'0' + slot, true);
        self.run(2);
        self.key(b'0' + slot, false);
        self.key(VK_T, false);
        self.run(3);
    }
}

fn has(sent: &[String], parts: &[&str]) -> bool {
    sent.iter().any(|s| parts.iter().all(|p| s.contains(p)))
}

#[test]
fn hold_aim_and_let_go_plays_an_emote_with_its_music() {
    let mut g = Game::new();
    assert!(has(&g.sent(), &["\"cmd\":\"hello\""]));
    g.now.pad.buttons = PAD_DPAD_LEFT;
    g.run(5);
    assert!(!g.shown("wheel_bg"), "a tap does not open it");
    g.run(10);
    assert!(g.shown("wheel_bg") && g.shown("icon.png"));
    assert!(g.input.on_key(b'1'), "the title no longer gets the wheel's keys");
    (g.now.pad.right_x, g.now.pad.right_y) = (1.0, 0.0);
    g.run(2);
    assert!(g.shown("wheel_sel2.png"), "right is the third slot");
    g.now = Snapshot::default();
    g.run(3);
    assert!(!g.shown("wheel_bg") && !g.input.on_key(b'1'));
    let sent = g.sent();
    assert!(has(&sent, &["\"cmd\":\"play\"", PED_HEX]), "{sent:?}");
    assert!(has(&sent, &["\"cmd\":\"music_play\"", "vi_emotes/rdr/", "\"vol\":\"0.550\""]), "{sent:?}");
    assert!(g.called("TASK::TASK_START_SCENARIO_IN_PLACE_HASH").is_empty(), "no stand-in dance");
    assert_eq!(g.called("PED::SET_PED_CAN_ARM_IK")[0], [PED[0], PED[1], 0]);
    let sounds = g.title.sounds.lock().unwrap().clone();
    assert_eq!(sounds, ["open", "nav", "play"].map(|n| format!("vi_emotes/ui/{n}.wav")));
}

#[test]
fn moving_walks_or_stops_and_reset_gives_the_character_back() {
    let dir = Path::new(env!("CARGO_MANIFEST_DIR")).join("../scripts/lib/vi_emotes_rdr.luau");
    let list = std::fs::read_to_string(dir).unwrap();
    let entries: Vec<&str> = list.lines().filter(|l| l.contains("id = ") && !l.contains("is_experimental = true")).collect();
    assert_eq!(entries.len(), 128);
    let walks = |e: &&str| e.contains("move = true");
    let (walking, standing) = (entries[..8].iter().position(walks), entries[..8].iter().position(|e| !walks(&e)));
    let (walking, standing) = (walking.expect("a walking emote"), standing.expect("a standing emote"));

    let mut g = Game::new();
    g.pick(walking as u8 + 1);
    g.sent();
    g.key(b'W', true);
    g.run(5);
    let sent = g.sent();
    assert!(has(&sent, &["_move\"", "\"keep_phase\":\"1\""]), "{sent:?}");
    assert!(!g.called("PED::SET_PED_MAX_MOVE_BLEND_RATIO").is_empty());
    g.key(b'W', false);
    g.run(15);
    assert!(has(&g.sent(), &["\"cmd\":\"play\"", "\"loop\":\"1\""]), "stands again");

    g.pick(standing as u8 + 1);
    g.sent();
    g.key(b'W', true);
    g.run(20);
    let sent = g.sent();
    assert!(has(&sent, &["\"cmd\":\"stop\""]) && has(&sent, &["music_stop"]), "{sent:?}");
    g.key(b'W', false);

    g.pick(standing as u8 + 1);
    g.sent();
    g.script.emit("pengvin:reset", &[]);
    g.run(3);
    assert!(has(&g.sent(), &["\"cmd\":\"stop\""]));
    assert!(!g.called("ENTITY::FREEZE_ENTITY_POSITION").is_empty());
}

#[test]
fn pages_turn_and_wrap_and_a_car_keeps_the_wheel_shut() {
    let mut g = Game::new();
    g.key(VK_T, true);
    g.run(15);
    let first = g.screen.lock().unwrap().images.clone();
    g.input.on_mouse(0, 0, -1);
    g.run(1);
    let second = g.screen.lock().unwrap().images.clone();
    assert_ne!(first, second);
    g.input.on_mouse(0, 0, 1);
    g.run(1);
    assert_eq!(g.screen.lock().unwrap().images, first);
    for _ in 0..16 {
        g.key(VK_OEM_PERIOD, true);
        g.run(1);
        g.key(VK_OEM_PERIOD, false);
        g.run(1);
    }
    assert_eq!(g.screen.lock().unwrap().images, first, "16 pages");
    assert!(g.shown("icon.png"));
    g.key(VK_T, false);
    g.run(20);
    *g.title.in_vehicle.lock().unwrap() = true;
    g.key(VK_T, true);
    g.run(30);
    assert!(!g.shown("wheel_bg"));
    g.sent();
    g.script.emit("pengvin:settings", &[("wheel_in_vehicle", Value::Bool(true)), ("wheel_key", Value::Text("L"))]);
    g.run(20);
    assert!(!g.shown("wheel_bg"), "T is no longer the key");
    g.key(VK_L, true);
    g.run(20);
    assert!(g.shown("wheel_bg"));
}

#[test]
fn a_radio_out_in_the_world_keeps_d_pad_left() {
    let mut g = Game::new();
    let blocked = |g: &Game| g.called("PAD::DISABLE_CONTROL_ACTION").len();
    // The radio's menu comes up first: the wheel stays shut and no control is blocked.
    *g.title.radio_menu.lock().unwrap() = true;
    let before = blocked(&g);
    g.now.pad.buttons = PAD_DPAD_LEFT;
    g.run(40);
    assert!(!g.shown("wheel_bg"));
    g.now = Snapshot::default();
    g.run(20);
    assert_eq!(blocked(&g), before, "nothing that would close the radio menu");
    assert!(!has(&g.sent(), &["\"cmd\":\"play\""]));
    // The menu shows up while the wheel is open: the wheel closes and plays nothing.
    *g.title.radio_menu.lock().unwrap() = false;
    g.now.pad.buttons = PAD_DPAD_LEFT;
    g.run(15);
    assert!(g.shown("wheel_bg"));
    (g.now.pad.right_x, g.now.pad.right_y) = (1.0, 0.0);
    g.run(2);
    *g.title.radio_menu.lock().unwrap() = true;
    g.run(2);
    assert!(!g.shown("wheel_bg"));
    let before = blocked(&g);
    g.now = Snapshot::default();
    g.run(20);
    assert_eq!(blocked(&g), before);
    assert!(!has(&g.sent(), &["\"cmd\":\"play\""]));
    // With the menu gone, D-pad Left opens the wheel again.
    *g.title.radio_menu.lock().unwrap() = false;
    g.now.pad.buttons = PAD_DPAD_LEFT;
    g.run(15);
    assert!(g.shown("wheel_bg"));
}
