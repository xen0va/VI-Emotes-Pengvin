//! Emote music: the intro once, then the loop without a gap, on a stream that pauses with the game.

use std::path::PathBuf;
use std::sync::{Arc, Condvar, Mutex, MutexGuard};
use std::thread::JoinHandle;
use std::time::Duration;

use crate::wav::{Wav, to_f32};

/// The host's streaming voice, or a recording stand-in under test.
pub trait Output: Send + 'static {
    fn open(&mut self, rate: u32, channels: u16, volume: f32, paused: bool) -> bool;
    fn close(&mut self);
    /// Returns how many samples were taken.
    fn write(&mut self, samples: &[f32]) -> usize;
    fn queued_frames(&self) -> usize;
    fn volume(&mut self, volume: f32);
    fn pause(&mut self, paused: bool);
}

#[derive(Default)]
struct State {
    /// Counts every play and stop, so a slow load that was overtaken is dropped.
    generation: u64,
    request: Option<Request>,
    volume: f32,
    paused: bool,
    quit: bool,
}

struct Request {
    intro: Option<PathBuf>,
    looped: Option<PathBuf>,
    repeat: bool,
}

pub struct Music {
    shared: Arc<(Mutex<State>, Condvar)>,
    worker: Mutex<Option<JoinHandle<()>>>,
}

fn lock(m: &Mutex<State>) -> MutexGuard<'_, State> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

impl Music {
    pub fn new(output: impl Output) -> Self {
        let shared = Arc::new((Mutex::new(State::default()), Condvar::new()));
        let theirs = Arc::clone(&shared);
        let worker = std::thread::Builder::new()
            .name("vi-emotes-music".into())
            .spawn(move || run(&theirs, output))
            .ok();
        Self { shared, worker: Mutex::new(worker) }
    }

    fn change(&self, f: impl FnOnce(&mut State)) {
        f(&mut lock(&self.shared.0));
        self.shared.1.notify_all();
    }

    pub fn play(&self, intro: Option<PathBuf>, looped: Option<PathBuf>, repeat: bool, volume: f32, paused: bool) -> bool {
        if intro.is_none() && looped.is_none() {
            return false;
        }
        self.change(|s| {
            s.generation += 1;
            s.request = Some(Request { intro, looped, repeat });
            s.volume = volume.clamp(0.0, 1.0);
            s.paused = paused;
        });
        true
    }

    pub fn stop(&self) {
        self.change(|s| {
            s.generation += 1;
            s.request = None;
            s.paused = false;
        });
    }

    pub fn volume(&self, volume: f32) {
        self.change(|s| s.volume = volume.clamp(0.0, 1.0));
    }

    pub fn pause(&self, paused: bool) {
        self.change(|s| s.paused = paused);
    }

    pub fn shutdown(&self) {
        self.change(|s| s.quit = true);
        if let Some(worker) = self.worker.lock().unwrap_or_else(|e| e.into_inner()).take() {
            let _ = worker.join();
        }
    }
}

/// What is playing: `parts` in order, the last one over and over when `repeat`.
struct Track {
    parts: Vec<Wav>,
    part: usize,
    at: usize,
    repeat: bool,
}

impl Track {
    fn load(request: &Request) -> Option<Self> {
        let parts: Vec<Wav> =
            [&request.intro, &request.looped].into_iter().flatten().filter_map(|p| Wav::load(p)).collect();
        (!parts.is_empty()).then_some(Self { parts, part: 0, at: 0, repeat: request.repeat })
    }

    /// The next samples of the same format, at most `want`; empty at the end or a format change.
    fn peek(&self, want: usize) -> &[i16] {
        self.parts.get(self.part).map_or(&[], |p| &p.samples[self.at..p.samples.len().min(self.at + want)])
    }

    /// Returns whether the next samples need a stream of another format.
    fn advance(&mut self, samples: usize) -> bool {
        self.at += samples;
        let Some(now) = self.parts.get(self.part) else { return false };
        if self.at < now.samples.len() {
            return false;
        }
        self.at = 0;
        if self.part + 1 < self.parts.len() {
            self.part += 1;
            let next = &self.parts[self.part];
            return (next.rate, next.channels) != (now.rate, now.channels);
        }
        if !self.repeat {
            self.part += 1;
        }
        false
    }

    fn format(&self) -> Option<(u32, u16)> {
        self.parts.get(self.part).map(|p| (p.rate, p.channels))
    }
}

fn run((state, wake): &(Mutex<State>, Condvar), mut out: impl Output) {
    let mut seen = 0;
    let mut track: Option<Track> = None;
    let mut open = false;
    // The stream still holds the end of a part in another format.
    let mut draining = false;
    let (mut volume, mut paused) = (0.0, false);
    let mut scratch: Vec<f32> = Vec::new();
    loop {
        let (generation, request, want_volume, want_paused) = {
            let mut s = lock(state);
            while !s.quit && s.generation == seen && track.is_none() && !open {
                s = wake.wait(s).unwrap_or_else(|e| e.into_inner());
            }
            if s.quit {
                break;
            }
            (s.generation, s.request.take(), s.volume, s.paused)
        };
        if generation != seen {
            seen = generation;
            if open {
                out.close();
                open = false;
            }
            draining = false;
            track = request.as_ref().and_then(Track::load);
            continue;
        }
        if open && want_volume != volume {
            out.volume(want_volume);
            volume = want_volume;
        }
        if open && want_paused != paused {
            out.pause(want_paused);
            paused = want_paused;
        }
        let format = track.as_ref().and_then(Track::format);
        if open && (draining || format.is_none()) && !paused && out.queued_frames() == 0 {
            out.close();
            open = false;
            draining = false;
        }
        match format {
            None => track = None,
            Some((rate, channels)) if !draining => {
                if !open {
                    (volume, paused) = (want_volume, want_paused);
                    open = out.open(rate, channels, volume, paused);
                    if !open {
                        track = None;
                        continue;
                    }
                }
                let track = track.as_mut().expect("has a format");
                // Keep about 120 ms queued: gapless, and quick to follow a stop.
                let target = rate as usize * 12 / 100;
                let mut room = target.saturating_sub(out.queued_frames()) * usize::from(channels);
                while !draining {
                    let next = track.peek(room);
                    if next.is_empty() {
                        break;
                    }
                    scratch.clear();
                    scratch.extend(next.iter().map(|&s| to_f32(s)));
                    let taken = out.write(&scratch);
                    if taken == 0 {
                        break;
                    }
                    room -= taken;
                    draining = track.advance(taken);
                }
            }
            Some(_) => {}
        }
        let s = lock(state);
        if !s.quit && s.generation == seen {
            drop(wake.wait_timeout(s, Duration::from_millis(15)).unwrap_or_else(|e| e.into_inner()));
        }
    }
    if open {
        out.close();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Instant;

    #[derive(Default)]
    struct Tape {
        played: Vec<(u32, f32)>,
        queue: Vec<(u32, f32)>,
        rate: u32,
        paused: bool,
        opens: usize,
        closes: usize,
    }

    /// Plays 40 frames each time the queue length is asked for.
    #[derive(Clone, Default)]
    struct Fake(Arc<Mutex<Tape>>);

    impl Output for Fake {
        fn open(&mut self, rate: u32, _: u16, _: f32, paused: bool) -> bool {
            let mut t = self.0.lock().unwrap();
            (t.rate, t.paused) = (rate, paused);
            t.opens += 1;
            true
        }
        fn close(&mut self) {
            let mut t = self.0.lock().unwrap();
            t.queue.clear();
            t.closes += 1;
        }
        fn write(&mut self, samples: &[f32]) -> usize {
            let mut t = self.0.lock().unwrap();
            let rate = t.rate;
            let n = samples.len().min(64);
            t.queue.extend(samples[..n].iter().map(|&s| (rate, s * 32768.0)));
            n
        }
        fn queued_frames(&self) -> usize {
            let mut t = self.0.lock().unwrap();
            if !t.paused {
                let n = t.queue.len().min(40);
                let done: Vec<_> = t.queue.drain(..n).collect();
                t.played.extend(done);
            }
            t.queue.len()
        }
        fn volume(&mut self, _: f32) {}
        fn pause(&mut self, paused: bool) {
            self.0.lock().unwrap().paused = paused;
        }
    }

    fn wav(dir: &std::path::Path, name: &str, rate: u32, samples: &[i16]) -> PathBuf {
        let mut f = b"RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x01\0".to_vec();
        f.extend(rate.to_le_bytes());
        f.extend((rate * 2).to_le_bytes());
        f.extend([2, 0, 16, 0]);
        f.extend(b"data");
        f.extend((samples.len() as u32 * 2).to_le_bytes());
        f.extend(samples.iter().flat_map(|s| s.to_le_bytes()));
        let path = dir.join(name);
        std::fs::write(&path, f).unwrap();
        path
    }

    fn until(what: &str, f: impl Fn() -> bool) {
        let start = Instant::now();
        while !f() {
            assert!(start.elapsed() < Duration::from_secs(10), "timed out: {what}");
            std::thread::sleep(Duration::from_millis(2));
        }
    }

    fn dir(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("vi-emotes-test-{}-{name}", std::process::id()));
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn intro_then_loop_without_a_gap_and_a_pause_resumes_in_place() {
        let d = dir("loop");
        let intro: Vec<i16> = (1..=100).collect();
        let body: Vec<i16> = (101..=150).collect();
        let (a, b) = (wav(&d, "intro.wav", 8000, &intro), wav(&d, "loop.wav", 8000, &body));
        let tape = Fake::default();
        let music = Music::new(tape.clone());
        assert!(!music.play(None, None, true, 1.0, false));
        assert!(music.play(Some(a), Some(b), true, 1.0, false));
        until("looping", || tape.0.lock().unwrap().played.len() > 200);
        music.pause(true);
        until("paused", || tape.0.lock().unwrap().paused);
        let held = tape.0.lock().unwrap().played.len();
        std::thread::sleep(Duration::from_millis(60));
        assert_eq!(tape.0.lock().unwrap().played.len(), held);
        music.pause(false);
        until("resumed", || tape.0.lock().unwrap().played.len() > held + 300);
        music.stop();
        until("stopped", || tape.0.lock().unwrap().closes == 1);
        let t = tape.0.lock().unwrap();
        assert_eq!(t.opens, 1);
        let want = (1..=100).chain((101..=150).cycle());
        for (i, (got, want)) in t.played.iter().zip(want).enumerate() {
            assert_eq!(got.1 as i32, want, "sample {i}");
        }
        drop(t);
        music.shutdown();
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn a_format_change_reopens_after_the_intro_and_a_single_pass_ends() {
        let d = dir("formats");
        let (a, b) = (wav(&d, "intro.wav", 8000, &[1; 90]), wav(&d, "loop.wav", 16000, &[2; 70]));
        let tape = Fake::default();
        let music = Music::new(tape.clone());
        music.play(Some(a), Some(b), false, 1.0, false);
        until("ended", || tape.0.lock().unwrap().closes == 2);
        let t = tape.0.lock().unwrap();
        let want: Vec<_> = [(8000, 1.0); 90].into_iter().chain([(16000, 2.0); 70]).collect();
        assert_eq!(t.played, want);
        drop(t);
        music.shutdown();
        std::fs::remove_dir_all(d).unwrap();
    }
}
