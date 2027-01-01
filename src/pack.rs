//! Puts the ROM, compressed, into the engine's executable.
//!
//! The console loads the result as one program while its own logo is on screen, so once the
//! engine runs there is nothing left to load. Reading from the disc is what takes the time,
//! hence the compression.
//!
//! Memory: the engine is linked at ENGINE_BASE and the ROM is unpacked to 0x8001_0000. The
//! packed ROM goes directly in front of the engine, which leaves enough room to unpack it in
//! place. The 16 bytes before ENGINE_BASE say what is there (engine/src/main.c).

const ENGINE_BASE: u32 = 0x8015_0000;
const HEADER: usize = 0x800;
const MAGIC: u32 = u32::from_le_bytes(*b"PKZ1");

const MIN_MATCH: usize = 4;
const MAX_DISTANCE: usize = 0xFFFF;
const SEARCH_DEPTH: usize = 256;

/// Bytes needed to extend a 4-bit length field that is already full.
fn extra(n: usize) -> usize {
    if n < 15 { 0 } else { (n - 15) / 255 + 1 }
}

/// The longest earlier match at every position: (length, distance).
fn find_matches(data: &[u8]) -> Vec<(u32, u32)> {
    const HASH_BITS: u32 = 16;
    let mut head = vec![usize::MAX; 1 << HASH_BITS];
    let mut prev = vec![usize::MAX; data.len()];
    let mut out = vec![(0, 0); data.len()];
    for i in 0..data.len().saturating_sub(MIN_MATCH - 1) {
        let key = u32::from_le_bytes(data[i..i + 4].try_into().unwrap());
        let h = (key.wrapping_mul(2654435761) >> (32 - HASH_BITS)) as usize;
        // Inside a long run or repeat, the match found one byte earlier still holds.
        let (mut best, mut distance) = match i.checked_sub(1).map(|p| out[p]) {
            Some((len, d)) if len as usize > MIN_MATCH => (len as usize - 1, d as usize),
            _ => (0, 0),
        };
        let mut at = head[h];
        let mut depth = if best >= 256 { 0 } else { SEARCH_DEPTH };
        while at != usize::MAX && depth > 0 && i - at <= MAX_DISTANCE {
            if data.get(at + best) == data.get(i + best) {
                let len = data[i..].iter().zip(&data[at..]).take_while(|(a, b)| a == b).count();
                if len > best {
                    (best, distance) = (len, i - at);
                }
            }
            at = prev[at];
            depth -= 1;
        }
        if best >= MIN_MATCH {
            out[i] = (best as u32, distance as u32);
        }
        prev[i] = head[h];
        head[h] = i;
    }
    out
}

/// Compresses to the LZ4 block format, choosing the cheapest division into literals and matches.
fn compress(data: &[u8]) -> Vec<u8> {
    let matches = find_matches(data);
    // cost[i]: bytes needed for everything from i on. take[i]: match length there, 0 = literal.
    let mut cost = vec![0u32; data.len() + 1];
    let mut take = vec![0u32; data.len()];
    for i in (0..data.len()).rev() {
        cost[i] = cost[i + 1] + 1;
        let longest = matches[i].0 as usize;
        for len in (MIN_MATCH..=longest.min(80)).chain((longest > 80).then_some(longest)) {
            let c = 3 + extra(len - MIN_MATCH) as u32 + cost[i + len];
            if c < cost[i] {
                (cost[i], take[i]) = (c, len as u32);
            }
        }
    }

    fn put_extra(out: &mut Vec<u8>, n: usize) {
        if n >= 15 {
            out.extend(std::iter::repeat(255).take((n - 15) / 255));
            out.push(((n - 15) % 255) as u8);
        }
    }
    let mut out = Vec::new();
    let (mut i, mut start) = (0, 0);
    while i <= data.len() {
        let len = take.get(i).map_or(0, |&l| l as usize);
        if i < data.len() && len == 0 {
            i += 1;
            continue;
        }
        let literals = i - start;
        if i == data.len() && literals == 0 && !out.is_empty() {
            break; // ended on a match
        }
        let match_code = len.saturating_sub(MIN_MATCH);
        out.push((literals.min(15) << 4 | match_code.min(15)) as u8);
        put_extra(&mut out, literals);
        out.extend_from_slice(&data[start..i]);
        if i == data.len() {
            break;
        }
        out.extend_from_slice(&(matches[i].1 as u16).to_le_bytes());
        put_extra(&mut out, match_code);
        i += len;
        start = i;
    }
    out
}

fn checksum(data: &[u8]) -> u32 {
    data.chunks_exact(4).fold(0, |s: u32, w| s.wrapping_add(u32::from_le_bytes(w.try_into().unwrap())))
}

/// Returns the engine with the ROM in it, as a PS-X EXE.
pub fn with_rom(engine: &[u8], rom: &[u8]) -> Result<Vec<u8>, String> {
    if !engine.starts_with(b"PS-X EXE") || engine.len() < HEADER {
        return Err("Engine is not a PS-X EXE (missing \"PS-X EXE\" header).".into());
    }
    let field = |at: usize| u32::from_le_bytes(engine[at..at + 4].try_into().unwrap());
    let (address, size) = (field(0x18), field(0x1C));
    if address != ENGINE_BASE || engine.len() != HEADER + size as usize {
        return Err("This engine is from an older version. Rebuild it from ./engine.".into());
    }

    let packed = compress(rom);
    let area = (packed.len() + 16).next_multiple_of(2048);
    let mut front = vec![0u8; area - packed.len() - 16];
    front.extend_from_slice(&packed);
    for v in [MAGIC, packed.len() as u32, rom.len() as u32, checksum(rom)] {
        front.extend_from_slice(&v.to_le_bytes());
    }

    let mut out = engine[..HEADER].to_vec();
    out[0x18..0x1C].copy_from_slice(&(address - area as u32).to_le_bytes());
    out[0x1C..0x20].copy_from_slice(&(size + area as u32).to_le_bytes());
    out.extend_from_slice(&front);
    out.extend_from_slice(&engine[HEADER..]);
    Ok(out)
}

#[cfg(test)]
pub fn fake_engine() -> Vec<u8> {
    let mut e = b"PS-X EXE".to_vec();
    e.resize(HEADER, 0);
    e[0x18..0x1C].copy_from_slice(&ENGINE_BASE.to_le_bytes());
    e[0x1C..0x20].copy_from_slice(&2048u32.to_le_bytes());
    e.resize(HEADER + 2048, 0xEE);
    e
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The same steps as engine/src/unpack.c.
    fn unpack(src: &[u8], len: usize) -> Vec<u8> {
        let (mut out, mut i) = (Vec::new(), 0);
        let length = |code: usize, i: &mut usize| {
            let mut n = code;
            while code == 15 {
                *i += 1;
                n += src[*i - 1] as usize;
                if src[*i - 1] != 255 {
                    break;
                }
            }
            n
        };
        loop {
            let token = src[i] as usize;
            i += 1;
            let n = length(token >> 4, &mut i);
            out.extend_from_slice(&src[i..i + n]);
            i += n;
            if out.len() == len {
                break;
            }
            let distance = u16::from_le_bytes([src[i], src[i + 1]]) as usize;
            i += 2;
            for _ in 0..length(token & 15, &mut i) + MIN_MATCH {
                out.push(out[out.len() - distance]);
            }
            if out.len() == len {
                break;
            }
        }
        assert_eq!(i, src.len());
        out
    }

    fn random(n: usize, mut x: u32, mask: u32) -> Vec<u8> {
        (0..n)
            .map(|_| {
                x ^= x << 13;
                x ^= x >> 17;
                x ^= x << 5;
                (x & mask) as u8
            })
            .collect()
    }

    #[test]
    fn compression_round_trips() {
        let mut repeats = random(300, 7, 0xFF).repeat(9);
        repeats.extend(random(5000, 9, 3));
        for data in [vec![0; 100_000], random(70_000, 1, 0xFF), random(70_000, 2, 1), repeats, vec![5], b"abcd".to_vec()] {
            assert_eq!(unpack(&compress(&data), data.len()), data);
        }
        assert!(compress(&vec![0; 100_000]).len() < 500);
        assert!(compress(&random(70_000, 1, 0xFF)).len() < 70_400);
    }

    #[test]
    fn rom_goes_in_front_of_the_engine() {
        let rom = random(8192, 3, 7);
        let exe = with_rom(&fake_engine(), &rom).unwrap();
        let word = |at: usize| u32::from_le_bytes(exe[at..at + 4].try_into().unwrap());
        let area = (ENGINE_BASE - word(0x18)) as usize;
        assert_eq!(area % 2048, 0);
        assert_eq!(exe.len(), HEADER + word(0x1C) as usize);
        let end = HEADER + area; // where the engine now starts
        assert!(exe[end..].iter().all(|&b| b == 0xEE));
        assert_eq!((word(end - 16), word(end - 8)), (MAGIC, 8192));
        let packed = word(end - 12) as usize;
        assert_eq!(unpack(&exe[end - 16 - packed..end - 16], 8192), rom);
    }

    #[test]
    fn other_programs_are_rejected() {
        assert!(with_rom(b"MZ....", &[0; 4]).is_err());
        let mut old = fake_engine();
        old[0x1A] = 1; // linked somewhere else
        assert!(with_rom(&old, &[0; 4]).unwrap_err().contains("older"));
    }
}
