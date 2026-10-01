//! Native PlayStation 1 disc image writer: ISO9660 + CD-ROM XA, MODE2/2352 BIN + CUE.
//! No external tools required.

const RAW: usize = 2352;
const USER: usize = 2048;
const PREGAP: u32 = 150; // 2 s; sector header addresses are LBA + 150
pub const LICENSE_LEN: usize = 12 * 2336;
const TAIL_PAD_SECTORS: u32 = 150;

pub struct DiscFile {
    pub name: String, // ISO level 1, e.g. "ENGINE.EXE" (";1" is appended)
    pub data: Vec<u8>,
}

pub struct Disc {
    pub system_id: String,
    pub volume_id: String,
    pub files: Vec<DiscFile>,
    /// Optional raw licence area (12 sectors x 2336 bytes). Needed only for unmodded consoles.
    pub license: Option<Vec<u8>>,
    pub unix_time: u64,
}

// ---------- EDC / ECC ----------

struct Tables {
    f: [u8; 256],
    b: [u8; 256],
    edc: [u32; 256],
}

impl Tables {
    fn new() -> Self {
        let (mut f, mut b, mut edc) = ([0u8; 256], [0u8; 256], [0u32; 256]);
        for i in 0..256usize {
            let j = ((i << 1) ^ if i & 0x80 != 0 { 0x11D } else { 0 }) as u32;
            f[i] = j as u8;
            b[i ^ j as usize] = i as u8;
            let mut e = i as u32;
            for _ in 0..8 {
                e = (e >> 1) ^ if e & 1 != 0 { 0xD801_8001 } else { 0 };
            }
            edc[i] = e;
        }
        Self { f, b, edc }
    }

    fn edc_of(&self, data: &[u8]) -> u32 {
        data.iter().fold(0u32, |e, &x| (e >> 8) ^ self.edc[((e ^ x as u32) & 0xFF) as usize])
    }

    #[allow(clippy::too_many_arguments)]
    fn parity(&self, s: &mut [u8; RAW], majors: usize, minors: usize, mult: usize, inc: usize, dest: usize) {
        let size = majors * minors;
        for major in 0..majors {
            let mut idx = (major >> 1) * mult + (major & 1);
            let (mut a, mut b) = (0u8, 0u8);
            for _ in 0..minors {
                let t = s[12 + idx];
                idx += inc;
                if idx >= size {
                    idx -= size;
                }
                a ^= t;
                b ^= t;
                a = self.f[a as usize];
            }
            a = self.b[(self.f[a as usize] ^ b) as usize];
            s[dest + major] = a;
            s[dest + major + majors] = a ^ b;
        }
    }

    /// Mode 2 Form 1: EDC over subheader+data, then P/Q parity with the header treated as zero.
    fn seal_form1(&self, s: &mut [u8; RAW]) {
        let e = self.edc_of(&s[16..2072]);
        s[2072..2076].copy_from_slice(&e.to_le_bytes());
        let hdr: [u8; 4] = s[12..16].try_into().unwrap();
        s[12..16].fill(0);
        self.parity(s, 86, 24, 2, 86, 2076);
        self.parity(s, 52, 43, 86, 88, 2248);
        s[12..16].copy_from_slice(&hdr);
    }
}

fn bcd(x: u32) -> u8 {
    (((x / 10) << 4) | (x % 10)) as u8
}

fn sector_header(lba: u32) -> [u8; RAW] {
    let mut s = [0u8; RAW];
    s[1..11].fill(0xFF);
    let a = lba + PREGAP;
    s[12] = bcd(a / 75 / 60);
    s[13] = bcd(a / 75 % 60);
    s[14] = bcd(a % 75);
    s[15] = 2; // mode 2
    s
}

struct Writer {
    out: Vec<u8>,
    t: Tables,
}

impl Writer {
    fn lba(&self) -> u32 {
        (self.out.len() / RAW) as u32
    }
    fn form1(&mut self, submode: u8, data: &[u8]) {
        assert!(data.len() <= USER);
        let mut s = sector_header(self.lba());
        s[16..24].copy_from_slice(&[0, 0, submode, 0, 0, 0, submode, 0]);
        s[24..24 + data.len()].copy_from_slice(data);
        self.t.seal_form1(&mut s);
        self.out.extend_from_slice(&s);
    }
    fn license_sector(&mut self, raw2336: &[u8]) {
        let mut s = sector_header(self.lba());
        s[16..].copy_from_slice(raw2336);
        self.out.extend_from_slice(&s);
    }
}

// ---------- ISO9660 helpers ----------

fn both16(o: &mut [u8], v: u16) {
    o[0..2].copy_from_slice(&v.to_le_bytes());
    o[2..4].copy_from_slice(&v.to_be_bytes());
}
fn both32(o: &mut [u8], v: u32) {
    o[0..4].copy_from_slice(&v.to_le_bytes());
    o[4..8].copy_from_slice(&v.to_be_bytes());
}
fn put_str(dst: &mut [u8], s: &str) {
    dst.fill(b' ');
    let b = s.as_bytes();
    let n = b.len().min(dst.len());
    dst[..n].copy_from_slice(&b[..n]);
}

fn civil(ts: u64) -> (i64, u32, u32, u32, u32, u32) {
    let days = (ts / 86400) as i64;
    let rem = (ts % 86400) as u32;
    let z = days + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z.rem_euclid(146_097);
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = (doy - (153 * mp + 2) / 5 + 1) as u32;
    let m = if mp < 10 { mp + 3 } else { mp - 9 } as u32;
    let y = yoe + era * 400 + (m <= 2) as i64;
    (y, m, d, rem / 3600, rem / 60 % 60, rem % 60)
}

fn dir_record(name: &[u8], lba: u32, len: u32, is_dir: bool, xa: bool, date: [u8; 7]) -> Vec<u8> {
    let n = name.len();
    let pad = (n % 2 == 0) as usize;
    let xa_len = if xa { 14 } else { 0 };
    let total = 33 + n + pad + xa_len;
    let mut r = vec![0u8; total];
    r[0] = total as u8;
    both32(&mut r[2..10], lba);
    both32(&mut r[10..18], len);
    r[18..25].copy_from_slice(&date);
    r[25] = if is_dir { 2 } else { 0 };
    both16(&mut r[28..32], 1);
    r[32] = n as u8;
    r[33..33 + n].copy_from_slice(name);
    if xa {
        let x = 33 + n + pad;
        let attr: u16 = if is_dir { 0x8D55 } else { 0x0D55 };
        r[x + 4..x + 6].copy_from_slice(&attr.to_be_bytes());
        r[x + 6] = b'X';
        r[x + 7] = b'A';
    }
    r
}

fn valid_name(n: &str) -> bool {
    let mut parts = n.split('.');
    let (base, ext) = (parts.next().unwrap_or(""), parts.next().unwrap_or(""));
    parts.next().is_none()
        && !base.is_empty()
        && base.len() <= 8
        && ext.len() <= 3
        && n.bytes().all(|c| c.is_ascii_uppercase() || c.is_ascii_digit() || c == b'_' || c == b'.')
}

/// Builds the complete MODE2/2352 image. Returns (bytes, sector count).
pub fn build(disc: &Disc) -> Result<(Vec<u8>, u32), String> {
    if let Some(l) = &disc.license {
        if l.len() != LICENSE_LEN {
            return Err(format!("licence file must be {LICENSE_LEN} bytes (12 x 2336), got {}", l.len()));
        }
    }
    let mut files: Vec<&DiscFile> = disc.files.iter().collect();
    for f in &files {
        if !valid_name(&f.name) {
            return Err(format!("invalid ISO9660 file name: {}", f.name));
        }
        if f.data.is_empty() {
            return Err(format!("{} is empty", f.name));
        }
    }
    files.sort_by(|a, b| a.name.cmp(&b.name));

    // layout
    const PVD: u32 = 16;
    const PATH_L: u32 = 18;
    const PATH_M: u32 = 19;
    const ROOT: u32 = 20;
    let mut next = 21u32;
    let mut extents = Vec::new();
    for f in &files {
        extents.push(next);
        next += f.data.len().div_ceil(USER) as u32;
    }
    let total = next + TAIL_PAD_SECTORS;

    let (y, mo, d, h, mi, s) = civil(disc.unix_time);
    let rec_date = [(y - 1900) as u8, mo as u8, d as u8, h as u8, mi as u8, s as u8, 0];
    let vol_date = format!("{y:04}{mo:02}{d:02}{h:02}{mi:02}{s:02}00");

    // root directory (one sector)
    let mut root = Vec::new();
    root.extend(dir_record(&[0], ROOT, USER as u32, true, true, rec_date));
    root.extend(dir_record(&[1], ROOT, USER as u32, true, true, rec_date));
    for (f, &lba) in files.iter().zip(&extents) {
        let name = format!("{};1", f.name);
        let rec = dir_record(name.as_bytes(), lba, f.data.len() as u32, false, true, rec_date);
        if root.len() + rec.len() > USER {
            return Err("too many files for a single-sector root directory".into());
        }
        root.extend(rec);
    }

    // path tables (root only)
    let path_table = |le: bool| {
        let mut p = vec![0u8; 10];
        p[0] = 1;
        if le {
            p[2..6].copy_from_slice(&ROOT.to_le_bytes());
            p[6..8].copy_from_slice(&1u16.to_le_bytes());
        } else {
            p[2..6].copy_from_slice(&ROOT.to_be_bytes());
            p[6..8].copy_from_slice(&1u16.to_be_bytes());
        }
        p
    };

    // primary volume descriptor
    let mut pvd = vec![0u8; USER];
    pvd[0] = 1;
    pvd[1..6].copy_from_slice(b"CD001");
    pvd[6] = 1;
    put_str(&mut pvd[8..40], &disc.system_id);
    put_str(&mut pvd[40..72], &disc.volume_id);
    both32(&mut pvd[80..88], total);
    both16(&mut pvd[120..124], 1);
    both16(&mut pvd[124..128], 1);
    both16(&mut pvd[128..132], USER as u16);
    both32(&mut pvd[132..140], 10);
    pvd[140..144].copy_from_slice(&PATH_L.to_le_bytes());
    pvd[148..152].copy_from_slice(&PATH_M.to_be_bytes());
    pvd[156..190].copy_from_slice(&dir_record(&[0], ROOT, USER as u32, true, false, rec_date));
    for r in [(190, 128), (318, 128), (446, 128), (574, 128), (702, 37), (739, 37), (776, 37)] {
        pvd[r.0..r.0 + r.1].fill(b' ');
    }
    put_str(&mut pvd[574..702], "PLAYSTATION"); // application id
    for off in [813, 830, 864] {
        pvd[off..off + 16].copy_from_slice(vol_date.as_bytes());
    }
    pvd[847..863].copy_from_slice(b"0000000000000000");
    pvd[881] = 1;
    pvd[1024..1032].copy_from_slice(b"CD-XA001");

    let mut term = vec![0u8; USER];
    term[0] = 255;
    term[1..6].copy_from_slice(b"CD001");
    term[6] = 1;

    // write
    let mut w = Writer { out: Vec::with_capacity(total as usize * RAW), t: Tables::new() };
    for i in 0..16usize {
        match &disc.license {
            Some(l) if i < 12 => w.license_sector(&l[i * 2336..(i + 1) * 2336]),
            _ => w.form1(0x08, &[]),
        }
    }
    debug_assert_eq!(w.lba(), PVD);
    w.form1(0x08, &pvd);
    w.form1(0x08, &term);
    w.form1(0x08, &path_table(true));
    w.form1(0x08, &path_table(false));
    w.form1(0x08, &root);
    for f in &files {
        let n = f.data.len().div_ceil(USER);
        for (i, chunk) in f.data.chunks(USER).enumerate() {
            w.form1(if i + 1 == n { 0x89 } else { 0x08 }, chunk);
        }
    }
    for _ in 0..TAIL_PAD_SECTORS {
        w.form1(0x08, &[]);
    }
    debug_assert_eq!(w.lba(), total);
    Ok((w.out, total))
}

pub fn cue_sheet(bin_file_name: &str) -> String {
    format!("FILE \"{bin_file_name}\" BINARY\r\n  TRACK 01 MODE2/2352\r\n    INDEX 01 00:00:00\r\n")
}

#[cfg(test)]
mod tests {
    use super::*;

    fn disc() -> Disc {
        Disc {
            system_id: "PLAYSTATION".into(),
            volume_id: "TEST".into(),
            files: vec![
                DiscFile { name: "SYSTEM.CNF".into(), data: b"BOOT = cdrom:\\ENGINE.EXE;1\r\n".to_vec() },
                DiscFile { name: "GAME.GB".into(), data: (0..5000u32).map(|i| i as u8).collect() },
                DiscFile { name: "ENGINE.EXE".into(), data: b"PS-X EXE".to_vec() },
            ],
            license: None,
            unix_time: 1_700_000_000,
        }
    }

    #[test]
    fn civil_date() {
        assert_eq!(civil(1_700_000_000), (2023, 11, 14, 22, 13, 20));
        assert_eq!(civil(0), (1970, 1, 1, 0, 0, 0));
    }

    #[test]
    fn layout_and_readback() {
        let (img, n) = build(&disc()).unwrap();
        assert_eq!(img.len(), n as usize * RAW);
        let sec = |l: usize| &img[l * RAW..(l + 1) * RAW];
        assert_eq!(&sec(0)[..12], &[0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0]);
        assert_eq!(&sec(16)[12..16], &[0x00, 0x02, 0x16, 2]); // MSF 00:02:16, mode 2
        assert_eq!(&sec(16)[25..30], b"CD001");
        // parse root dir and read GAME.GB back
        let root = &sec(20)[24..24 + USER];
        let mut off = 0;
        let mut found = None;
        while root[off] != 0 {
            let len = root[off] as usize;
            let nl = root[off + 32] as usize;
            if &root[off + 33..off + 33 + nl] == b"GAME.GB;1" {
                let lba = u32::from_le_bytes(root[off + 2..off + 6].try_into().unwrap()) as usize;
                let size = u32::from_le_bytes(root[off + 10..off + 14].try_into().unwrap()) as usize;
                found = Some((lba, size));
            }
            off += len;
        }
        let (lba, size) = found.expect("GAME.GB in directory");
        let mut data = Vec::new();
        for i in 0..size.div_ceil(USER) {
            data.extend_from_slice(&sec(lba + i)[24..24 + USER]);
        }
        data.truncate(size);
        assert_eq!(data, disc().files[1].data);
    }

    #[test]
    fn bad_names_rejected() {
        let mut d = disc();
        d.files[0].name = "system.cnf".into();
        assert!(build(&d).is_err());
    }
}
