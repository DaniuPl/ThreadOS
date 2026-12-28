//! Making an exFAT volume, by Microsoft's "exFAT file system
//! specification" (1.00); exfat.rs is what reads and writes one.
//!
//! Three things in the volume's first clusters - what is free, everybody's
//! capital letters, the root directory - the table, and in front of it all
//! the description, twice. The description comes last: a stick pulled out
//! before that has nothing on it, rather than something that looks like a
//! volume and is none.

use core::ffi::{c_char, c_int, CStr};

use crate::kernel::{self, KMutex, Pages};

const IO: c_int = 5;
const INVALID: c_int = 22;
const NO_SPACE: c_int = 28;

const SECTOR: u32 = 512;

// --- everybody's capital letters ------------------------------------------

/// Which characters have a capital, as the specification's own table has
/// them (its section 7.2.5.1): from, how many, how far apart, and what is
/// added. The table goes onto the volume and every system uses the one it
/// finds, so it is not Unicode's newest but the one Windows, and with it
/// every camera, has always written.
const RUNS: [(u16, u16, u16, i32); 119] = [
    (0x61, 26, 1, -32), (0xE0, 23, 1, -32), (0xF8, 7, 1, -32), (0xFF, 1, 1, 121),
    (0x101, 24, 2, -1), (0x133, 3, 2, -1), (0x13A, 8, 2, -1), (0x14B, 23, 2, -1),
    (0x17A, 3, 2, -1), (0x180, 1, 1, 195), (0x183, 2, 2, -1), (0x188, 1, 1, -1),
    (0x18C, 1, 1, -1), (0x192, 1, 1, -1), (0x195, 1, 1, 97), (0x199, 1, 1, -1),
    (0x19A, 1, 1, 163), (0x19E, 1, 1, 130), (0x1A1, 3, 2, -1), (0x1A8, 1, 1, -1),
    (0x1AD, 1, 1, -1), (0x1B0, 1, 1, -1), (0x1B4, 2, 2, -1), (0x1B9, 1, 1, -1),
    (0x1BD, 1, 1, -1), (0x1BF, 1, 1, 56), (0x1C6, 1, 1, -2), (0x1C9, 1, 1, -2),
    (0x1CC, 1, 1, -2), (0x1CE, 8, 2, -1), (0x1DD, 1, 1, -79), (0x1DF, 9, 2, -1),
    (0x1F3, 1, 1, -2), (0x1F5, 1, 1, -1), (0x1F9, 20, 2, -1), (0x223, 9, 2, -1),
    (0x23A, 1, 1, 10795), (0x23C, 1, 1, -1), (0x23E, 1, 1, 10792),
    (0x242, 1, 1, -1), (0x247, 5, 2, -1), (0x253, 1, 1, -210), (0x254, 1, 1, -206),
    (0x256, 2, 1, -205), (0x259, 1, 1, -202), (0x25B, 1, 1, -203),
    (0x260, 1, 1, -205), (0x263, 1, 1, -207), (0x268, 1, 1, -209),
    (0x269, 1, 1, -211), (0x26B, 1, 1, 10743), (0x26F, 1, 1, -211),
    (0x272, 1, 1, -213), (0x275, 1, 1, -214), (0x27D, 1, 1, 10727),
    (0x280, 1, 1, -218), (0x283, 1, 1, -218), (0x288, 1, 1, -218),
    (0x289, 1, 1, -69), (0x28A, 2, 1, -217), (0x28C, 1, 1, -71),
    (0x292, 1, 1, -219), (0x37B, 3, 1, 130), (0x3AC, 1, 1, -38), (0x3AD, 3, 1, -37),
    (0x3B1, 17, 1, -32), (0x3C2, 1, 1, -31), (0x3C3, 9, 1, -32), (0x3CC, 1, 1, -64),
    (0x3CD, 2, 1, -63), (0x3D9, 12, 2, -1), (0x3F2, 1, 1, 7), (0x3F8, 1, 1, -1),
    (0x3FB, 1, 1, -1), (0x430, 32, 1, -32), (0x450, 16, 1, -80), (0x461, 17, 2, -1),
    (0x48B, 27, 2, -1), (0x4C2, 7, 2, -1), (0x4CF, 1, 1, -15), (0x4D1, 34, 2, -1),
    (0x561, 38, 1, -48), (0x1D7D, 1, 1, 3814), (0x1E01, 75, 2, -1),
    (0x1EA1, 45, 2, -1), (0x1F00, 8, 1, 8), (0x1F10, 6, 1, 8), (0x1F20, 8, 1, 8),
    (0x1F30, 8, 1, 8), (0x1F40, 6, 1, 8), (0x1F51, 4, 2, 8), (0x1F60, 8, 1, 8),
    (0x1F70, 2, 1, 74), (0x1F72, 4, 1, 86), (0x1F76, 2, 1, 100),
    (0x1F78, 2, 1, 128), (0x1F7A, 2, 1, 112), (0x1F7C, 2, 1, 126),
    (0x1F80, 8, 1, 8), (0x1F90, 8, 1, 8), (0x1FA0, 8, 1, 8), (0x1FB0, 2, 1, 8),
    (0x1FB3, 1, 1, 9), (0x1FCC, 1, 1, -9), (0x1FD0, 2, 1, 8), (0x1FE0, 2, 1, 8),
    (0x1FE5, 1, 1, 7), (0x1FFC, 1, 1, -9), (0x214E, 1, 1, -28),
    (0x2170, 16, 1, -16), (0x2184, 1, 1, -1), (0x24D0, 26, 1, -26),
    (0x2C30, 47, 1, -48), (0x2C61, 1, 1, -1), (0x2C68, 3, 2, -1),
    (0x2C76, 1, 1, -1), (0x2C81, 50, 2, -1), (0x2D00, 38, 1, -7264),
    (0xFF41, 26, 1, -32),
];

const CAPITALS: usize = 5836;

/// The table as it is written: a character's capital in its place, and in
/// place of a long stretch without any 0xFFFF and how long it is
static TABLE: [u8; CAPITALS] = table();

const fn table() -> [u8; CAPITALS] {
    let mut out = [0; CAPITALS];
    let (mut at, mut c, mut run) = (0, 0u32, 0);
    while c < 0x10000 {
        let (from, n, step, add) = if run < RUNS.len() { RUNS[run] } else { (0, 0, 1, 0) };
        let from = if n == 0 { 0x10000 } else { from as u32 };
        let mut word = c as u16;
        if c < from {
            if from - c > 512 {
                [out[at], out[at + 1]] = [0xFF, 0xFF];
                at += 2;
                word = (from - c) as u16;
                c = from - 1;
            }
        } else {
            if (c - from) % step as u32 == 0 {
                word = (c as i32 + add) as u16;
            }
            if c == from + (n as u32 - 1) * step as u32 {
                run += 1;
            }
        }
        [out[at], out[at + 1]] = word.to_le_bytes();
        at += 2;
        c += 1;
    }
    assert!(at == CAPITALS);
    out
}

/// The specification says what the sum of the right one is
const _: () = assert!(sum(0, &table()) == 0xE619_D30D);

const fn sum(mut sum: u32, bytes: &[u8]) -> u32 {
    let mut i = 0;
    while i < bytes.len() {
        sum = sum.rotate_right(1).wrapping_add(bytes[i] as u32);
        i += 1;
    }
    sum
}

// --- where everything goes --------------------------------------------------

/// In sectors from the volume's first
#[derive(Clone, Copy)]
struct Plan {
    sectors: u32,
    per_cluster: u32,
    table: u32,
    table_len: u32,
    heap: u32,
    clusters: u32,
    bitmap: u32, // bytes
    /// clusters of the bitmap, the capitals, the root directory
    used: [u32; 3],
}

impl Plan {
    /// None: too small to hold itself
    fn of(sectors: u32) -> Option<Plan> {
        // The clusters every other system chooses, and the table and the
        // clusters on a whole megabyte: flash is erased in large pieces,
        // and one written half is written twice
        let (per_cluster, align) = match sectors {
            0..=0x8_0000 => (8, 8),              // 4 KiB, to 256 MiB
            0x8_0001..=0x400_0000 => (64, 2048), // 32 KiB, to 32 GiB
            _ => (256, 2048),
        };
        let table = 24u32.next_multiple_of(align);
        let most = sectors.checked_sub(table)? / per_cluster;
        let table_len = (most + 2).div_ceil(SECTOR / 4);
        let heap = (table + table_len).next_multiple_of(align);
        let clusters = sectors.checked_sub(heap)? / per_cluster;
        let bitmap = clusters.div_ceil(8);
        let bytes = per_cluster * SECTOR;
        let used = [bitmap.div_ceil(bytes), (CAPITALS as u32).div_ceil(bytes), 1];
        let plan = Plan { sectors, per_cluster, table, table_len, heap, clusters, bitmap, used };
        (clusters > used.iter().sum::<u32>()).then_some(plan)
    }

    /// The first cluster of the i-th of the three
    fn first(&self, i: usize) -> u32 {
        2 + self.used[..i].iter().sum::<u32>()
    }
}

// --- writing it ---------------------------------------------------------------

const RUN: usize = 128 * SECTOR as usize;

/// What waits to be written, from the first volume that is made on
static HELD: KMutex<Option<Pages<u8, RUN>>> = KMutex::new(c"mkexfat", None);

struct Writer<'a> {
    disk: c_int,
    lba: u32,
    run: &'a mut [u8; RUN],
    n: usize,
}

type R = Result<(), c_int>;

impl Writer<'_> {
    /// The next bytes go to this sector
    fn turn_to(&mut self, lba: u32) -> R {
        self.flush()?;
        self.lba = lba;
        Ok(())
    }

    fn flush(&mut self) -> R {
        let n = self.n.next_multiple_of(SECTOR as usize);
        self.run[self.n..n].fill(0);
        self.n = 0;
        if n > 0 {
            kernel::disk_write(self.disk, self.lba, &self.run[..n]).map_err(|_| IO)?;
            self.lba += (n / SECTOR as usize) as u32;
        }
        Ok(())
    }

    fn put(&mut self, mut bytes: &[u8]) -> R {
        while !bytes.is_empty() {
            let n = bytes.len().min(RUN - self.n);
            self.run[self.n..self.n + n].copy_from_slice(&bytes[..n]);
            self.n += n;
            bytes = &bytes[n..];
            if self.n == RUN {
                self.flush()?;
            }
        }
        Ok(())
    }

    fn zeros(&mut self, mut n: u32) -> R {
        while n > 0 {
            let some = n.min((RUN - self.n) as u32);
            self.run[self.n..self.n + some as usize].fill(0);
            self.n += some as usize;
            n -= some;
            if self.n == RUN {
                self.flush()?;
            }
        }
        Ok(())
    }
}

/// The volume's description: eleven sectors and their checksum
fn describe(w: &mut Writer, p: &Plan, lba: u32, serial: u32) -> R {
    let mut boot = [0u8; SECTOR as usize];
    boot[..11].copy_from_slice(b"\xEB\x76\x90EXFAT   ");
    boot[64..72].copy_from_slice(&u64::from(lba).to_le_bytes());
    boot[72..80].copy_from_slice(&u64::from(p.sectors).to_le_bytes());
    for (at, v) in [(80, p.table), (84, p.table_len), (88, p.heap), (92, p.clusters),
                    (96, p.first(2)), (100, serial)] {
        boot[at..at + 4].copy_from_slice(&v.to_le_bytes());
    }
    boot[104..106].copy_from_slice(&[0, 1]); // 1.00
    boot[108] = SECTOR.trailing_zeros() as u8;
    boot[109] = p.per_cluster.trailing_zeros() as u8;
    boot[110] = 1; // table
    boot[111] = 0x80;
    boot[112] = 0xFF; // how full: not said
    boot[120..510].fill(0xF4); // hlt, for a computer started from it
    boot[510..].copy_from_slice(&[0x55, 0xAA]);
    let mut more = [0u8; SECTOR as usize];
    more[510..].copy_from_slice(&[0x55, 0xAA]);

    // (106, 107 and 112 change while it is used, and are not in the sum)
    let mut s = sum(sum(sum(0, &boot[..106]), &boot[108..112]), &boot[113..]);
    w.put(&boot)?;
    for _ in 1..9 {
        w.put(&more)?;
        s = sum(s, &more);
    }
    let none = [0u8; 2 * SECTOR as usize];
    w.put(&none)?;
    s = sum(s, &none);
    for _ in 0..SECTOR / 4 {
        w.put(&s.to_le_bytes())?;
    }
    Ok(())
}

fn make(w: &mut Writer, p: &Plan, lba: u32, label: &[u16], serial: u32) -> R {
    // Nothing is there from here on
    w.turn_to(lba)?;
    w.zeros(24 * SECTOR)?;

    w.turn_to(lba + p.table)?;
    w.put(&0xFFFF_FFF8u32.to_le_bytes())?;
    w.put(&u32::MAX.to_le_bytes())?;
    for i in 0..3 {
        let first = p.first(i);
        for k in 1..=p.used[i] {
            let next = if k == p.used[i] { u32::MAX } else { first + k };
            w.put(&next.to_le_bytes())?;
        }
    }
    let used: u32 = p.used.iter().sum();
    w.zeros(p.table_len * SECTOR - (2 + used) * 4)?;

    let bytes = p.per_cluster * SECTOR;
    w.turn_to(lba + p.heap)?;
    for i in 0..p.bitmap {
        let bits = used.saturating_sub(i * 8).min(8);
        if bits == 0 {
            w.zeros(p.bitmap - i)?;
            break;
        }
        w.put(&[((1u32 << bits) - 1) as u8])?;
    }
    w.zeros(p.used[0] * bytes - p.bitmap)?;
    w.put(&TABLE)?;
    w.zeros(p.used[1] * bytes - CAPITALS as u32)?;

    // The root directory: the name (or the place for one), and where the
    // other two are
    let mut e = [[0u8; 32]; 3];
    e[0][0] = if label.is_empty() { 0x03 } else { 0x83 };
    e[0][1] = label.len() as u8;
    for (to, u) in e[0][2..24].chunks_exact_mut(2).zip(label) {
        to.copy_from_slice(&u.to_le_bytes());
    }
    e[1][0] = 0x81;
    e[2][0] = 0x82;
    e[2][4..8].copy_from_slice(&sum(0, &TABLE).to_le_bytes());
    for (i, len) in [p.bitmap, CAPITALS as u32].into_iter().enumerate() {
        e[i + 1][20..24].copy_from_slice(&p.first(i).to_le_bytes());
        e[i + 1][24..32].copy_from_slice(&u64::from(len).to_le_bytes());
    }
    for one in &e {
        w.put(one)?;
    }
    w.zeros(bytes - 96)?;

    w.turn_to(lba + 12)?;
    describe(w, p, lba, serial)?;
    w.turn_to(lba)?;
    describe(w, p, lba, serial)?;
    w.flush()
}

/// An empty volume over 'sectors' sectors at 'lba' of 'disk': 0, or -errno.
/// 'label' is UTF-8, and at most eleven characters of UTF-16 go in.
///
/// # Safety
/// 'label' ends in a NUL
#[no_mangle]
pub unsafe extern "C" fn exfat_make_volume(
    disk: c_int, lba: u32, sectors: u32, label: *const c_char, serial: u32,
) -> c_int {
    // SAFETY: the caller's promise
    let Ok(label) = unsafe { CStr::from_ptr(label) }.to_str() else { return -INVALID };
    let mut units = [0u16; 11];
    let mut n = 0;
    for u in label.encode_utf16() {
        let Some(to) = units.get_mut(n) else { return -INVALID };
        *to = u;
        n += 1;
    }
    if lba.checked_add(sectors).is_none() {
        return -INVALID;
    }
    let Some(plan) = Plan::of(sectors) else { return -NO_SPACE };
    let mut held = HELD.lock();
    if held.is_none() {
        *held = Pages::new(&0);
    }
    let Some(run) = held.as_deref_mut() else { return -IO };
    let mut w = Writer { disk, lba, run, n: 0 };
    make(&mut w, &plan, lba, &units[..n], serial).map_or_else(|e| -e, |_| 0)
}
