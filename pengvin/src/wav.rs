//! 16-bit PCM WAV files, the only kind the emotes ship.

use std::path::Path;

#[derive(Clone, Debug, PartialEq)]
pub struct Wav {
    pub rate: u32,
    pub channels: u16,
    /// Interleaved, whole frames only.
    pub samples: Vec<i16>,
}

impl Wav {
    pub fn load(path: &Path) -> Option<Self> {
        Self::parse(&std::fs::read(path).ok()?)
    }

    pub fn parse(bytes: &[u8]) -> Option<Self> {
        if bytes.get(..4)? != b"RIFF" || bytes.get(8..12)? != b"WAVE" {
            return None;
        }
        let mut rest = &bytes[12..];
        let mut format = None;
        while rest.len() >= 8 {
            let len = u32::from_le_bytes(rest[4..8].try_into().ok()?) as usize;
            let body = &rest[8..];
            let chunk = &body[..len.min(body.len())];
            match &rest[..4] {
                b"fmt " if chunk.len() >= 16 => {
                    let word = |at: usize| u16::from_le_bytes([chunk[at], chunk[at + 1]]);
                    let rate = u32::from_le_bytes(chunk[4..8].try_into().ok()?);
                    if word(0) != 1 || word(14) != 16 || !(1..=2).contains(&word(2)) {
                        return None;
                    }
                    format = Some((rate, word(2)));
                }
                b"data" => {
                    let (rate, channels) = format?;
                    let frame = usize::from(channels) * 2;
                    let whole = chunk.len() / frame * frame;
                    let samples: Vec<i16> =
                        chunk[..whole].chunks_exact(2).map(|b| i16::from_le_bytes([b[0], b[1]])).collect();
                    return (!samples.is_empty()).then_some(Self { rate, channels, samples });
                }
                _ => {}
            }
            rest = body.get(len + (len & 1)..)?;
        }
        None
    }

    pub fn to_f32(&self) -> Vec<f32> {
        self.samples.iter().map(|&s| to_f32(s)).collect()
    }
}

pub fn to_f32(sample: i16) -> f32 {
    f32::from(sample) / 32768.0
}

#[cfg(test)]
mod tests {
    use super::*;

    fn file(data_len: u32, data: &[u8]) -> Vec<u8> {
        let mut f = b"RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x02\0".to_vec();
        f.extend(48_000u32.to_le_bytes());
        f.extend(192_000u32.to_le_bytes());
        f.extend([4, 0, 16, 0]);
        f.extend(b"LIST\x03\0\0\0abc\0data");
        f.extend(data_len.to_le_bytes());
        f.extend(data);
        f
    }

    #[test]
    fn reads_whole_frames_past_odd_chunks_and_short_data() {
        let w = Wav::parse(&file(100, &[1, 0, 2, 0, 3, 0])).unwrap();
        assert_eq!((w.rate, w.channels, w.samples), (48_000, 2, vec![1, 2]));
        assert_eq!(Wav::parse(b"RIFF"), None);
        assert_eq!(Wav::parse(&file(0, &[])), None);
    }
}
