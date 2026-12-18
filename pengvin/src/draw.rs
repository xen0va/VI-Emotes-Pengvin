//! `vise.ui` drawing over the host's per-tick 2D list, which costs nothing while it is empty.

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::mpsc::{Receiver, TryRecvError, channel};

use pengvin_mod::Host;

/// The size at 1080 rows of the host's text at scale 1.
const TEXT_PX: f32 = 16.0;

const WHEEL: &str = "vi_emotes/rdr/wheel_bg.png";
/// The wheel's picture is one colour around its hub, in its own 512 px.
const DISC: [f32; 3] = [0.0, 4.0 / 255.0, 26.0 / 255.0];
/// The disc's radius and opacity, then those of its soft edge's two steps.
const RINGS: [(f32, f32); 3] = [(250.5, 0.847), (252.5, 0.62), (254.5, 0.25)];
/// The square around the hub: left and top, and size.
const HUB: (usize, usize) = (152, 208);

#[derive(Clone, Copy)]
struct Picture {
    id: i32,
    /// The part of the full picture the texture holds: left, top, width and height, as fractions.
    part: [f32; 4],
}

struct Cropped {
    png: Vec<u8>,
    part: [f32; 4],
}

pub struct Draw {
    host: Host,
    pictures: HashMap<String, Option<Picture>>,
    /// Pictures cut to what they show, because the host paints each one pixel by pixel.
    cropped: Receiver<(String, Option<Cropped>)>,
    /// The wheel's disc as bars with their opacity, for the place it was last drawn at.
    disc: ([f32; 4], Vec<([f32; 4], f32)>),
    /// Sizes at 1080 rows of the pushed fonts.
    fonts: Vec<f32>,
}

fn rgba(r: f32, g: f32, b: f32, a: f32) -> u32 {
    let byte = |v: f32| (v.clamp(0.0, 1.0) * 255.0).round() as u32;
    byte(r) << 24 | byte(g) << 16 | byte(b) << 8 | byte(a)
}

/// The host's text steps with the output height, as its three glyph sheets do.
fn sheet(rows: f32) -> f32 {
    if rows >= 2159.0 {
        2.0
    } else if rows >= 1439.0 {
        1.333
    } else {
        1.0
    }
}

/// Width in ems, close to Segoe UI Semibold.
fn ems(text: &str) -> f32 {
    text.chars()
        .map(|c| match c {
            ' ' => 0.27,
            'i' | 'l' | 'j' | 'I' | '\'' | '.' | ',' | ':' | '|' | '!' => 0.26,
            'f' | 't' | 'r' | '(' | ')' | '-' => 0.36,
            'm' | 'w' | 'M' | 'W' => 0.88,
            'A'..='Z' => 0.63,
            '0'..='9' => 0.56,
            _ => 0.55,
        })
        .sum()
}

impl Draw {
    pub fn new(host: Host, scripts: PathBuf) -> Self {
        let (done, cropped) = channel();
        let _ = std::thread::Builder::new().name("vi-emotes-pictures".into()).spawn(move || {
            let mut names = vec![WHEEL.to_owned()];
            names.extend((0..8).map(|i| format!("vi_emotes/rdr/wheel_sel{i}.png")));
            let emotes = std::fs::read_dir(scripts.join("vi_emotes/rdr")).into_iter().flatten().flatten();
            names.extend(emotes.filter(|e| e.path().is_dir()).filter_map(|e| {
                Some(format!("vi_emotes/rdr/{}/icon.png", e.file_name().to_str()?))
            }));
            for name in names {
                let picture = crop(&scripts.join(&name), (name == WHEEL).then_some(HUB));
                if done.send((name, picture)).is_err() {
                    break;
                }
            }
        });
        Self { host, pictures: HashMap::new(), cropped, disc: ([0.0; 4], Vec::new()), fonts: Vec::new() }
    }

    pub fn size(&self) -> (f32, f32) {
        let (w, h) = self.host.memory_ext().output_size();
        (w as f32, h as f32)
    }

    pub fn push_font(&mut self, size: f32) {
        self.fonts.push(size);
    }

    pub fn pop_font(&mut self) {
        self.fonts.pop();
    }

    pub fn reset(&mut self) {
        self.fonts.clear();
    }

    fn scale(&self) -> f32 {
        self.fonts.last().copied().unwrap_or(18.0) / TEXT_PX
    }

    pub fn measure(&self, text: &str) -> (f32, f32) {
        let em = self.scale() * TEXT_PX * sheet(self.size().1);
        (ems(text) * em, 0.95 * em)
    }

    pub fn text(&self, x: f32, y: f32, text: &str, c: [f32; 4], centred: bool) {
        self.host.draw2d().text(text, x, y, self.scale(), rgba(c[0], c[1], c[2], c[3]), i32::from(centred));
    }

    pub fn rect(&self, at: [f32; 4], c: [f32; 4]) {
        self.host.draw2d().rect(at[0], at[1], at[2], at[3], rgba(c[0], c[1], c[2], c[3]));
    }

    /// Returns whether there is such a picture, or `None` while they are still being read.
    pub fn image(&mut self, name: &str, at: [f32; 4], alpha: f32) -> Option<bool> {
        let picture = loop {
            if let Some(p) = self.pictures.get(name) {
                break *p;
            }
            match self.cropped.try_recv() {
                Ok((name, cropped)) => {
                    let picture = cropped.and_then(|c| {
                        Some(Picture { id: self.host.draw2d().create_texture_memory(&c.png)?, part: c.part })
                    });
                    self.pictures.insert(name, picture);
                }
                Err(TryRecvError::Empty) => return None,
                Err(TryRecvError::Disconnected) => break None,
            }
        };
        let Some(Picture { id, part: [l, t, pw, ph] }) = picture else { return Some(false) };
        let [x, y, w, h] = at;
        if name == WHEEL && alpha > 0.0 {
            if self.disc.0 != at {
                self.disc = (at, disc(at));
            }
            for &(bar, opacity) in &self.disc.1 {
                self.rect(bar, [DISC[0], DISC[1], DISC[2], opacity * alpha]);
            }
        }
        // Alpha 0 asks only for the picture to be ready, which the host does when it first draws it.
        let alpha = alpha.max(1.0 / 255.0);
        self.host.draw2d().draw_image(id, x + l * w, y + t * h, (pw * w).max(1.0), (ph * h).max(1.0), alpha);
        Some(true)
    }
}

/// The disc around the hub's square, in whole pixels and without overlaps: it is translucent.
fn disc([x, y, size, _]: [f32; 4]) -> Vec<([f32; 4], f32)> {
    let scale = size / 512.0;
    let (cx, cy) = (x + size / 2.0, y + size / 2.0);
    let hub = |o: f32, at: usize| (o + at as f32 * scale).round();
    let (hub_l, hub_t) = (hub(x, HUB.0), hub(y, HUB.0));
    // As the host rounds a picture: its place and its size, each on its own.
    let side = (HUB.1 as f32 * scale).round();
    let (hub_r, hub_b) = (hub_l + side, hub_t + side);
    let step = scale.ceil().max(1.0);
    let mut bars = Vec::new();
    let mut add = |l: f32, r: f32, top: f32, bottom: f32, opacity: f32| {
        if r > l {
            bars.push(([l, top, r - l, bottom - top], opacity));
        }
    };
    let (mut top, end) = (y.round(), (y + size).round());
    while top < end {
        // Bars stop at the hub's edges, so none is partly beside it.
        let next = [hub_t, hub_b, end].into_iter().filter(|&e| e > top).fold(top + step, f32::min);
        let dy = (top + next) / 2.0 - cy;
        let half = |r: f32| ((r * scale).powi(2) - dy * dy).max(0.0).sqrt();
        let (mut l, mut r) = (cx.round(), cx.round());
        for (i, (radius, opacity)) in RINGS.into_iter().enumerate() {
            let h = half(radius);
            let (nl, nr) = ((cx - h).round().min(l), (cx + h).round().max(r));
            if i == 0 && top >= hub_t && top < hub_b {
                add(nl, hub_l, top, next, opacity);
                add(hub_r, nr, top, next, opacity);
            } else if i == 0 {
                add(nl, nr, top, next, opacity);
            } else {
                add(nl, l, top, next, opacity);
                add(r, nr, top, next, opacity);
            }
            (l, r) = (nl, nr);
        }
        top = next;
    }
    bars
}

/// Cuts an 8-bit RGBA picture to a square, or to the box around its visible pixels.
fn crop(path: &Path, square: Option<(usize, usize)>) -> Option<Cropped> {
    let mut reader = png::Decoder::new(std::io::BufReader::new(std::fs::File::open(path).ok()?)).read_info().ok()?;
    let mut pixels = vec![0; reader.output_buffer_size()?];
    let info = reader.next_frame(&mut pixels).ok()?;
    if (info.color_type, info.bit_depth) != (png::ColorType::Rgba, png::BitDepth::Eight) {
        return None;
    }
    let (w, h) = (info.width as usize, info.height as usize);
    // Too faint to see once drawn over the disc.
    let shown = |x: usize, y: usize| pixels[(y * w + x) * 4 + 3] > 8;
    let (left, top, right, bottom) = if let Some((at, size)) = square.filter(|s| s.0 + s.1 <= w.min(h)) {
        (at, at, at + size, at + size)
    } else {
        let top = (0..h).find(|&y| (0..w).any(|x| shown(x, y)))?;
        let bottom = (0..h).rfind(|&y| (0..w).any(|x| shown(x, y)))? + 1;
        let left = (0..w).find(|&x| (top..bottom).any(|y| shown(x, y)))?;
        let right = (0..w).rfind(|&x| (top..bottom).any(|y| shown(x, y)))? + 1;
        (left, top, right, bottom)
    };
    let cut: Vec<u8> = (top..bottom).flat_map(|y| &pixels[(y * w + left) * 4..(y * w + right) * 4]).copied().collect();
    let mut out = Vec::new();
    let mut encoder = png::Encoder::new(&mut out, (right - left) as u32, (bottom - top) as u32);
    encoder.set_color(png::ColorType::Rgba);
    encoder.set_depth(png::BitDepth::Eight);
    encoder.set_compression(png::Compression::Fast);
    encoder.write_header().ok()?.write_image_data(&cut).ok()?;
    let (fw, fh) = (w as f32, h as f32);
    Some(Cropped {
        png: out,
        part: [left as f32 / fw, top as f32 / fh, (right - left) as f32 / fw, (bottom - top) as f32 / fh],
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_disc_covers_each_pixel_once_and_leaves_the_hub_out() {
        for size in [669.6f32, 892.8, 1339.2] {
            let (x, y) = (833.6, 273.6);
            let bars = disc([x, y, size, size]);
            assert!(bars.len() < 2800, "{}", bars.len());
            let n = size as usize + 4;
            let mut hits = vec![0u8; n * n];
            for ([l, t, w, h], _) in &bars {
                assert!([l, t, w, h].iter().all(|v| v.fract() == 0.0));
                for py in 0..*h as usize {
                    for px in 0..*w as usize {
                        hits[(*t as usize - 272 + py) * n + *l as usize - 832 + px] += 1;
                    }
                }
            }
            assert!(hits.iter().all(|&h| h <= 1));
            let covered = hits.iter().filter(|&&h| h == 1).count() as f32;
            let k = size / 512.0;
            let want = std::f32::consts::PI * (254.5 * k).powi(2) - (208.0 * k).powi(2);
            assert!((covered / want - 1.0).abs() < 0.01, "{covered} {want}");
        }
    }
}
