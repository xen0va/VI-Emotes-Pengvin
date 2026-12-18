//! `vise.native.call` signatures ("h,u32,b->f32") and how values sit in the title's 8-byte cells.

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    U64,
    I64,
    U32,
    I32,
    Bool,
    F32,
    Handle,
    Vec3,
    Buffer,
}

impl Kind {
    fn parse(s: &str) -> Option<Self> {
        Some(match s.trim() {
            "u64" => Self::U64,
            "i64" => Self::I64,
            "u32" => Self::U32,
            "i32" => Self::I32,
            "b" | "bool" => Self::Bool,
            "f32" => Self::F32,
            "h" | "handle" => Self::Handle,
            "v3" | "vec3" => Self::Vec3,
            "buf" => Self::Buffer,
            _ => return None,
        })
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Sig {
    pub args: Vec<Kind>,
    pub results: Vec<Kind>,
}

impl Sig {
    pub fn parse(text: &str) -> Option<Self> {
        let (args, results) = text.split_once("->").unwrap_or((text, ""));
        let list = |s: &str| -> Option<Vec<Kind>> {
            if s.trim().is_empty() { Some(Vec::new()) } else { s.split(',').map(Kind::parse).collect() }
        };
        let sig = Self { args: list(args)?, results: list(results)? };
        (!sig.results.contains(&Kind::Buffer)).then_some(sig)
    }
}

pub fn vec3_cells(v: [f32; 3]) -> [u64; 2] {
    [u64::from(v[0].to_bits()) | u64::from(v[1].to_bits()) << 32, u64::from(v[2].to_bits())]
}

pub fn vec3(cells: [u64; 2]) -> [f32; 3] {
    [f32::from_bits(cells[0] as u32), f32::from_bits((cells[0] >> 32) as u32), f32::from_bits(cells[1] as u32)]
}

pub fn joaat(text: &str) -> u32 {
    let mut h = 0u32;
    for b in text.bytes() {
        h = h.wrapping_add(u32::from(b.to_ascii_lowercase()));
        h = h.wrapping_add(h << 10);
        h ^= h >> 6;
    }
    h = h.wrapping_add(h << 3);
    h ^= h >> 11;
    h.wrapping_add(h << 15)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn signatures_vectors_and_hashes() {
        let s = Sig::parse("h,i32->v3").unwrap();
        assert_eq!((s.args, s.results), (vec![Kind::Handle, Kind::I32], vec![Kind::Vec3]));
        assert_eq!(Sig::parse("->h").unwrap().args, vec![]);
        assert_eq!(Sig::parse("f32->").unwrap().results, vec![]);
        assert_eq!(Sig::parse("h,what->"), None);
        assert_eq!(Sig::parse("->buf"), None);
        assert_eq!(vec3(vec3_cells([1.5, -2.0, 3.25])), [1.5, -2.0, 3.25]);
        // From VISE's docs.
        assert_eq!((joaat("chassis"), joaat("player")), (0xD418_625E, 0x6F07_83F5));
    }
}
