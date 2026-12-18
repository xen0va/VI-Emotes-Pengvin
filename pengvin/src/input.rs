//! Keys, pads and the mouse under VISE's names, and what the title does not get while the wheel is open.

use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering::Relaxed};

use pengvin_mod::input::*;
use pengvin_mod::Host;

/// Keys neither PengVIn nor its own mods use.
pub const WHEEL_KEYS: [&str; 5] = ["T", "L", "F6", "F7", "F8"];
pub const PAD_BUTTONS: [(&str, &str, u32); 13] = [
    ("DPAD_LEFT", "D-pad Left", PAD_DPAD_LEFT),
    ("DPAD_RIGHT", "D-pad Right", PAD_DPAD_RIGHT),
    ("DPAD_UP", "D-pad Up", PAD_DPAD_UP),
    ("DPAD_DOWN", "D-pad Down", PAD_DPAD_DOWN),
    ("LB", "LB / L1", PAD_LEFT_SHOULDER),
    ("RB", "RB / R1", PAD_RIGHT_SHOULDER),
    ("LS", "Left stick click", PAD_LEFT_THUMB),
    ("RS", "Right stick click", PAD_RIGHT_THUMB),
    ("BACK", "View / Share", PAD_VIEW),
    ("X", "X / Square", PAD_X),
    ("Y", "Y / Triangle", PAD_Y),
    ("B", "B / Circle", PAD_B),
    ("A", "A / Cross", PAD_A),
];
/// Buttons the open wheel uses, kept from the title until they are let go.
const WHEEL_PAD: u32 = PAD_LEFT_SHOULDER | PAD_RIGHT_SHOULDER | PAD_A | PAD_B | PAD_X | PAD_Y;
const SLOTS: usize = 8;

fn key_code(name: &str) -> Option<u8> {
    let b = name.as_bytes();
    Some(match name {
        _ if b.len() == 1 && (b[0].is_ascii_uppercase() || b[0].is_ascii_digit()) => b[0],
        "F6" => VK_F6,
        "F7" => VK_F7,
        "F8" => VK_F8,
        "SPACE" => VK_SPACE,
        "COMMA" => VK_OEM_COMMA,
        "PERIOD" => VK_OEM_PERIOD,
        "PAGEUP" => VK_PRIOR,
        "PAGEDOWN" => VK_NEXT,
        "ESC" => VK_ESCAPE,
        "BACKSPACE" => VK_BACK,
        _ => return None,
    })
}

fn pad_code(name: &str) -> Option<u32> {
    PAD_BUTTONS.iter().find(|b| b.0 == name).map(|b| b.2)
}

#[derive(Clone, Copy)]
pub struct Snapshot {
    pub keys: [bool; 256],
    pub pad: Pad,
}

impl Default for Snapshot {
    fn default() -> Self {
        Self { keys: [false; 256], pad: Pad::default() }
    }
}

#[derive(Default)]
struct Mouse {
    x: f32,
    y: f32,
    moved: bool,
    notches: i32,
}

#[derive(Default)]
pub struct Input {
    open: AtomicBool,
    wheel_key: AtomicU32,
    wheel_pad: AtomicU32,
    /// Per pad, buttons and (bit 31) the right stick the title does not see until they are let go.
    held_back: [AtomicU32; SLOTS],
    mouse: Mutex<Mouse>,
    frames: Mutex<(Snapshot, Snapshot)>,
    aim: Mutex<Option<(f32, f32)>>,
}

const STICK: u32 = 1 << 31;

impl Input {
    pub fn set_binds(&self, key: &str, pad: &str) {
        self.wheel_key.store(key_code(key).map_or(0, u32::from), Relaxed);
        self.wheel_pad.store(pad_code(pad).unwrap_or(0), Relaxed);
    }

    pub fn set_open(&self, open: bool) {
        if open && !self.open.load(Relaxed) {
            *self.mouse.lock().unwrap_or_else(|e| e.into_inner()) = Mouse::default();
        }
        self.open.store(open, Relaxed);
    }

    /// Takes this tick's state; returns mouse wheel notches, up being positive.
    pub fn poll(&self, host: Host) -> i32 {
        let mut now = Snapshot::default();
        let input = host.input();
        if input.window_focused() && !host.input_ext().focus_held() {
            for vk in 1..=255u8 {
                now.keys[usize::from(vk)] = input.is_key_down(vk);
            }
            for slot in 0..SLOTS as u32 {
                if let Some(p) = input.pad_state(slot) {
                    merge(&mut now.pad, &p);
                }
            }
        }
        self.advance(now)
    }

    pub fn advance(&self, now: Snapshot) -> i32 {
        let mut f = self.frames.lock().unwrap_or_else(|e| e.into_inner());
        *f = (f.1, now);
        let mut m = self.mouse.lock().unwrap_or_else(|e| e.into_inner());
        let moved = std::mem::take(&mut m.moved);
        *self.aim.lock().unwrap_or_else(|e| e.into_inner()) = moved.then_some((m.x, m.y));
        std::mem::take(&mut m.notches)
    }

    fn frames(&self) -> (Snapshot, Snapshot) {
        *self.frames.lock().unwrap_or_else(|e| e.into_inner())
    }

    pub fn key(&self, name: &str, edge: bool) -> bool {
        let Some(vk) = key_code(name) else { return false };
        let (before, now) = self.frames();
        now.keys[usize::from(vk)] && !(edge && before.keys[usize::from(vk)])
    }

    pub fn pad(&self, name: &str, edge: bool) -> bool {
        let (before, now) = self.frames();
        let down = |p: &Pad| match name {
            "LT" => p.left_trigger > 0.45,
            "RT" => p.right_trigger > 0.45,
            _ => pad_code(name).is_some_and(|b| p.buttons & b != 0),
        };
        down(&now.pad) && !(edge && down(&before.pad))
    }

    pub fn axis(&self, name: &str) -> f32 {
        let p = self.frames().1.pad;
        let aim = *self.aim.lock().unwrap_or_else(|e| e.into_inner());
        match (name, aim) {
            ("RX", Some((x, _))) => x,
            ("RY", Some((_, y))) => y,
            ("RX", _) => p.right_x,
            ("RY", _) => p.right_y,
            ("LX", _) => p.left_x,
            ("LY", _) => p.left_y,
            ("LT", _) => p.left_trigger,
            ("RT", _) => p.right_trigger,
            _ => 0.0,
        }
    }

    /// Whether the title should not get this key.
    pub fn on_key(&self, vk: u8) -> bool {
        self.open.load(Relaxed)
            && (vk.is_ascii_digit()
                || matches!(vk, VK_R | VK_Y | VK_OEM_COMMA | VK_OEM_PERIOD | VK_PRIOR | VK_NEXT)
                || u32::from(vk) == self.wheel_key.load(Relaxed))
    }

    pub fn on_mouse(&self, dx: i32, dy: i32, wheel: i32) -> bool {
        if !self.open.load(Relaxed) {
            return false;
        }
        let mut m = self.mouse.lock().unwrap_or_else(|e| e.into_inner());
        if (dx, dy) != (0, 0) {
            m.x += dx as f32 * 0.005;
            m.y -= dy as f32 * 0.005;
            let len = m.x.hypot(m.y);
            if len > 1.0 {
                m.x /= len;
                m.y /= len;
            }
            m.moved = true;
        }
        m.notches += wheel;
        true
    }

    /// Edits what the title reads from a pad and returns the buttons it must not see.
    pub fn on_gamepad(&self, slot: u32, pad: &mut Pad) -> u32 {
        let Some(held_back) = self.held_back.get(slot as usize) else { return 0 };
        let stick = pad.right_x.hypot(pad.right_y) > 0.2;
        let down = pad.buttons | if stick { STICK } else { 0 };
        let mut back = held_back.load(Relaxed) & down;
        if self.open.load(Relaxed) {
            back |= down & (WHEEL_PAD | STICK | self.wheel_pad.load(Relaxed));
        }
        held_back.store(back, Relaxed);
        if back & STICK != 0 {
            (pad.right_x, pad.right_y) = (0.0, 0.0);
        }
        pad.buttons &= !(back & !STICK);
        back & !STICK
    }
}

fn merge(into: &mut Pad, p: &Pad) {
    let far = |a: f32, b: f32| if b.abs() > a.abs() { b } else { a };
    into.buttons |= p.buttons;
    into.left_trigger = into.left_trigger.max(p.left_trigger);
    into.right_trigger = into.right_trigger.max(p.right_trigger);
    into.left_x = far(into.left_x, p.left_x);
    into.left_y = far(into.left_y, p.left_y);
    into.right_x = far(into.right_x, p.right_x);
    into.right_y = far(into.right_y, p.right_y);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_offered_bind_has_a_code() {
        assert!(WHEEL_KEYS.iter().all(|k| key_code(k).is_some()));
    }

    #[test]
    fn edges_last_one_tick() {
        let i = Input::default();
        let mut s = Snapshot::default();
        s.keys[usize::from(VK_T)] = true;
        s.pad.buttons = PAD_DPAD_LEFT;
        i.advance(s);
        assert!(i.key("T", true) && i.pad("DPAD_LEFT", true));
        i.advance(s);
        assert!(i.key("T", false) && !i.key("T", true) && i.pad("DPAD_LEFT", false) && !i.pad("DPAD_LEFT", true));
    }

    #[test]
    fn the_title_gets_wheel_buttons_back_only_after_they_are_let_go() {
        let i = Input::default();
        i.set_binds("T", "DPAD_LEFT");
        let held = Pad { buttons: PAD_RIGHT_SHOULDER | PAD_DPAD_LEFT | PAD_MENU, right_x: 1.0, ..Pad::default() };
        let mut p = held;
        assert_eq!(i.on_gamepad(0, &mut p), 0);
        assert_eq!(p, held);
        i.set_open(true);
        assert_eq!(i.on_gamepad(0, &mut p), PAD_RIGHT_SHOULDER | PAD_DPAD_LEFT);
        assert_eq!((p.buttons, p.right_x), (PAD_MENU, 0.0));
        i.set_open(false);
        p = held;
        assert_eq!(i.on_gamepad(0, &mut p), PAD_RIGHT_SHOULDER | PAD_DPAD_LEFT);
        assert_eq!(i.on_gamepad(0, &mut Pad::default()), 0);
        p = held;
        assert_eq!(i.on_gamepad(0, &mut p), 0);
        assert_eq!(p, held);
    }

    #[test]
    fn the_mouse_aims_and_scrolls_only_while_open() {
        let i = Input::default();
        i.set_binds("T", "DPAD_LEFT");
        assert!(!i.on_mouse(50, 0, 1));
        i.set_open(true);
        assert!(i.on_mouse(0, -400, 1));
        assert_eq!(i.advance(Snapshot::default()), 1);
        assert_eq!((i.axis("RX"), i.axis("RY")), (0.0, 1.0));
        assert_eq!(i.advance(Snapshot::default()), 0);
        assert_eq!(i.axis("RY"), 0.0);
        assert!(i.on_key(b'3') && i.on_key(VK_T) && !i.on_key(b'W'));
    }
}
