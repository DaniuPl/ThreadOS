//! What the drivers of sticks and cards written in Rust have in common:
//! the two structures of kernel/include/medfs.h, the errors, numbers in
//! a sector, and names - UTF-16 on the volume, UTF-8 everywhere else.

use core::ffi::c_int;
use core::mem::{offset_of, size_of};

// --- the shapes shared with C (kernel/include/medfs.h) ------------------

pub const NAME_MAX: usize = 256;

/// struct med_entry
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Entry {
    pub name: [u8; NAME_MAX],
    pub size: u64,
    pub valid: u64,
    pub clus: u32,
    pub at: [u32; 3],
    pub at_off: u32,
    pub pos: u32,
    pub date: u16,
    pub time: u16,
    pub cs: u8,
    pub is_dir: u8,
    pub read_only: u8,
    pub whole: u8,
    pub root: u8,
}

const _: () = assert!(size_of::<Entry>() == 312);
const _: () = assert!(offset_of!(Entry, clus) == 272);
const _: () = assert!(offset_of!(Entry, date) == 296);
const _: () = assert!(offset_of!(Entry, root) == 304);

/// struct med_file
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct File {
    pub size: u64,
    pub valid: u64,
    pub next: u64,
    pub at: [u32; 3],
    pub at_off: u32,
    pub clus: u32,
    pub have: u32,
    pub n: u32,
    pub c: u32,
    pub dirty: i32,
    pub whole: u32,
}

const _: () = assert!(size_of::<File>() == 64);
const _: () = assert!(offset_of!(File, at) == 24);
const _: () = assert!(offset_of!(File, dirty) == 56);

// --- what can go wrong (kernel/include/fs.h) ----------------------------

pub const NOT_THERE: c_int = 2;
pub const IO: c_int = 5;
pub const INVALID: c_int = 22;
pub const TOO_BIG: c_int = 27;
pub const NO_SPACE: c_int = 28;

pub type R<T> = Result<T, c_int>;

// --- numbers in a sector ------------------------------------------------

pub const SECTOR: usize = 512;

pub fn get16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

pub fn get32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

pub fn get64(b: &[u8], at: usize) -> u64 {
    u64::from(get32(b, at)) | u64::from(get32(b, at + 4)) << 32
}

pub fn put16(b: &mut [u8], at: usize, v: u16) {
    b[at..at + 2].copy_from_slice(&v.to_le_bytes());
}

pub fn put32(b: &mut [u8], at: usize, v: u32) {
    b[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

pub fn put64(b: &mut [u8], at: usize, v: u64) {
    b[at..at + 8].copy_from_slice(&v.to_le_bytes());
}

/// (exFAT's checksum, which is as good as any to tell names apart by)
pub fn sum16(sum: u16, bytes: &[u8]) -> u16 {
    bytes.iter().fold(sum, |s, b| s.rotate_right(1).wrapping_add(u16::from(*b)))
}

// --- names --------------------------------------------------------------

/// The longest, on either
pub const UNITS_MAX: usize = 255;

/// A name off a volume, with what would be a step in a path, or no
/// character at all, shown as something else
pub fn plain(name: &mut [u16]) {
    let dots = name.iter().all(|u| *u == u16::from(b'.')) && name.len() <= 2;
    for i in 0..name.len() {
        let u = name[i];
        let half = match u {
            0xD800..=0xDBFF => i + 1 == name.len() || !(0xDC00..0xE000).contains(&name[i + 1]),
            0xDC00..=0xDFFF => i == 0 || !(0xD800..0xDC00).contains(&name[i - 1]),
            _ => false,
        };
        if half {
            name[i] = 0xFFFD;
        } else if u < 0x20 || u == 0x7F || u == 0x2F || u == 0x5C || dots {
            name[i] = u16::from(b'_');
        }
    }
}

/// UTF-16 as UTF-8, zero-terminated. One too long for 'out' - a hundred
/// Chinese characters are - keeps its beginning and its extension, with a
/// number made of the whole between them. True when it was cut so.
pub fn text_of(units: &[u16], out: &mut [u8]) -> bool {
    let letters = || char::decode_utf16(units.iter().copied()).map(|c| c.unwrap_or('\u{FFFD}'));
    let bytes: usize = letters().map(char::len_utf8).sum();
    let cut = bytes >= out.len();
    let mut tail = [0u8; 5 + 12];
    let mut tail_len = 0;
    if cut {
        let mut hash = 0;
        for u in units {
            hash = sum16(hash, &u.to_le_bytes());
        }
        tail[0] = b'~';
        for i in 0..4 {
            tail[1 + i] = b"0123456789ABCDEF"[usize::from(hash >> (12 - 4 * i) & 15)];
        }
        tail_len = 5;
        if let Some(dot) = units.iter().rposition(|u| *u == u16::from(b'.')) {
            let ext = &units[dot..];
            if ext.len() <= 12 && ext.iter().all(|u| *u < 0x80) {
                for u in ext {
                    tail[tail_len] = *u as u8;
                    tail_len += 1;
                }
            }
        }
    }
    let room = out.len() - 1 - tail_len;
    let mut n = 0;
    for c in letters() {
        if n + c.len_utf8() > room {
            break;
        }
        n += c.encode_utf8(&mut out[n..]).len();
    }
    out[n..n + tail_len].copy_from_slice(&tail[..tail_len]);
    out[n + tail_len..].fill(0);
    cut
}

/// A name about to be written, or looked for: how many units it has, or
/// None when it is no name for this file system. 'new' ones may not have
/// a dot or a space at their end either, which Windows drops whenever it
/// looks for the name and so would never find.
pub fn units_of(name: &[u8], new: bool, to: &mut [u16; UNITS_MAX]) -> Option<usize> {
    let text = core::str::from_utf8(name).ok()?;
    let mut n = 0;
    for u in text.encode_utf16() {
        *to.get_mut(n)? = u;
        n += 1;
    }
    let refused = |c: char| (c as u32) < 0x20 || c == '\x7F' || "\"*/:<>?\\|".contains(c);
    let bad = n == 0 || (new && (text.contains(refused) || text.ends_with(['.', ' '])));
    (!bad).then_some(n)
}

pub const NO_ENTRY: Entry = Entry {
    name: [0; NAME_MAX],
    size: 0,
    valid: 0,
    clus: 0,
    at: [0; 3],
    at_off: 0,
    pos: 0,
    date: 0,
    time: 0,
    cs: 0,
    is_dir: 1,
    read_only: 0,
    whole: 0,
    root: 0,
};
