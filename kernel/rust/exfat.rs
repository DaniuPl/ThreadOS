//! exFAT, by Microsoft's "exFAT file system specification" (1.00).
//!
//! Memory cards of 64 GB and more are sold with it, because FAT ends at
//! files of 4 GiB; and so a camera's card was a place Files could name
//! and not open. It is FAT's successor in little more than the name:
//!
//!  * what is free is written in a bitmap, not in the table;
//!  * a file whose clusters follow one another says so in its entry, and
//!    the table is then silent about it. Most files are such, and
//!    following one takes a sum instead of a walk;
//!  * a file has two lengths: how long it is, and how much of it was ever
//!    written ("valid"). What lies between reads as zeros and was never
//!    put on the disk;
//!  * one thing in a directory is a set of three to nineteen entries: the
//!    times and attributes, the lengths and the first cluster, the name.
//!    A checksum goes over all of them;
//!  * names are compared through a table of capital letters that lies on
//!    the volume itself, so that every system agrees which two names are
//!    one.
//!
//! kernel/media.c makes such a volume a folder under /media, and is the
//! only caller, under the lock that is FAT's as well (fat_hold). What it
//! hands over - an entry, an open file - are the two structures of
//! kernel/include/medfs.h, `Entry` and `File` here.
//!
//! Everything on the volume is somebody else's writing. A number read
//! from it is checked where it is read: a cluster is on the volume, a
//! length fits on it, a set is as long as it says. What fails that is not
//! a file, and is left alone.
//!
//! The order of writing is the specification's: first the volume says of
//! itself that it is being written to; then the contents, the table and
//! the bitmap, and the entry that names them last. A stick pulled out in
//! between has lost space, or has the file that was being renamed under
//! both its names; it has lost nobody's file. (The host's
//! scripts/fuzz_parsers.py pulls one out before any write there is.)
//!
//! Not here: volumes with two tables (TexFAT, which nothing sold ever
//! had), and making one.

use core::ffi::{c_char, c_int, c_void, CStr};
use core::mem::{offset_of, size_of};

use crate::kernel::{self, KMutex, Reserve};

// --- the shapes shared with C (kernel/include/medfs.h) ------------------

const NAME_MAX: usize = 256;

/// struct med_entry
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Entry {
    name: [u8; NAME_MAX],
    size: u64,
    valid: u64,
    clus: u32,
    at: [u32; 3],
    at_off: u32,
    pos: u32,
    date: u16,
    time: u16,
    cs: u8,
    is_dir: u8,
    read_only: u8,
    whole: u8,
    root: u8,
}

const _: () = assert!(size_of::<Entry>() == 312);
const _: () = assert!(offset_of!(Entry, clus) == 272);
const _: () = assert!(offset_of!(Entry, date) == 296);
const _: () = assert!(offset_of!(Entry, root) == 304);

/// struct med_file
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct File {
    size: u64,
    valid: u64,
    next: u64,
    at: [u32; 3],
    at_off: u32,
    clus: u32,
    have: u32,
    n: u32,
    c: u32,
    dirty: i32,
    whole: u32,
}

const _: () = assert!(size_of::<File>() == 64);
const _: () = assert!(offset_of!(File, at) == 24);
const _: () = assert!(offset_of!(File, dirty) == 56);

// --- what can go wrong (kernel/include/fs.h) ----------------------------

const NOT_THERE: c_int = 2;
const IO: c_int = 5;
const INVALID: c_int = 22;
const TOO_BIG: c_int = 27;
const NO_SPACE: c_int = 28;

type R<T> = Result<T, c_int>;

// --- numbers in a sector ------------------------------------------------

const SECTOR: usize = 512;
const ENTRY: usize = 32;
const PER_SECTOR: u32 = (SECTOR / ENTRY) as u32;

fn get16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

fn get32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn get64(b: &[u8], at: usize) -> u64 {
    u64::from(get32(b, at)) | u64::from(get32(b, at + 4)) << 32
}

fn put16(b: &mut [u8], at: usize, v: u16) {
    b[at..at + 2].copy_from_slice(&v.to_le_bytes());
}

fn put32(b: &mut [u8], at: usize, v: u32) {
    b[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

fn put64(b: &mut [u8], at: usize, v: u64) {
    b[at..at + 8].copy_from_slice(&v.to_le_bytes());
}

/// The three checksums of the format are one, in two widths
fn sum32(sum: u32, bytes: &[u8]) -> u32 {
    bytes.iter().fold(sum, |s, b| s.rotate_right(1).wrapping_add(u32::from(*b)))
}

fn sum16(sum: u16, bytes: &[u8]) -> u16 {
    bytes.iter().fold(sum, |s, b| s.rotate_right(1).wrapping_add(u16::from(*b)))
}

// --- the entries of a directory -----------------------------------------

const IN_USE: u8 = 0x80;
const BITMAP: u8 = 0x81;
const CAPITALS: u8 = 0x82;
const LABEL: u8 = 0x83;
const FILE: u8 = 0x85;
const STREAM: u8 = 0xC0;
const NAME: u8 = 0xC1;
/// From here on a set's entries are other makers' additions, which a
/// driver that does not know them may pass over
const ADDITION: u8 = 0xE0;

const SET_MAX: usize = 19;
/// Characters of a name in one entry
const PIECE: usize = 15;
const UNITS_MAX: usize = 255;
/// 256 MB is all a directory may be
const DIR_MAX: u64 = 256 << 20;

const ATTR_READ_ONLY: u16 = 0x01;
const ATTR_DIR: u16 = 0x10;
const ATTR_ARCHIVE: u16 = 0x20;

// A stream's flags
const CAN_ALLOCATE: u8 = 1;
const WHOLE: u8 = 2;

/// The end of a chain in the table
const END: u32 = 0xFFFF_FFFF;

/// One thing in a directory: its entries, and where they are
struct Set {
    raw: [u8; SET_MAX * ENTRY],
    n: usize,
    at: [u32; 3],
    off: u32,
    pos: u32,
}

impl Set {
    const fn new() -> Set {
        Set { raw: [0; SET_MAX * ENTRY], n: 0, at: [0; 3], off: 0, pos: 0 }
    }

    fn checksum(&self) -> u16 {
        sum16(sum16(0, &self.raw[..2]), &self.raw[4..self.n * ENTRY])
    }

    /// How many characters its name has
    fn letters(&self) -> usize {
        usize::from(self.raw[ENTRY + 3])
    }

    /// Whether this is a file or a directory as the specification has it
    fn sound(&self, v: &Volume) -> bool {
        let letters = self.letters();
        let names = letters.div_ceil(PIECE);
        if self.n < 2 + names || letters == 0 || self.raw[ENTRY] != STREAM {
            return false;
        }
        for i in 2..self.n {
            let kind = self.raw[i * ENTRY];
            if (i < 2 + names) != (kind == NAME) || (i >= 2 + names && kind < ADDITION) {
                return false;
            }
        }
        if get16(&self.raw, 2) != self.checksum() {
            return false;
        }
        let s = &self.raw[ENTRY..2 * ENTRY];
        let (valid, clus, size) = (get64(s, 8), get32(s, 20), get64(s, 24));
        let is_dir = get16(&self.raw, 4) & ATTR_DIR != 0;
        if valid > size || size > v.heap_bytes() || (is_dir && size > DIR_MAX) {
            return false;
        }
        size == 0
            || (v.on_volume(clus)
                && (s[1] & WHOLE == 0
                    || u64::from(clus - 2) + u64::from(v.clusters_of(size))
                        <= u64::from(v.clusters)))
    }

    /// Its name, with what would be a step in a path, or no character at
    /// all, shown as something else
    fn units(&self, to: &mut [u16; UNITS_MAX]) -> usize {
        let n = self.letters();
        for (i, u) in to[..n].iter_mut().enumerate() {
            *u = get16(&self.raw, (2 + i / PIECE) * ENTRY + 2 + i % PIECE * 2);
        }
        let dots = to[..n].iter().all(|u| *u == u16::from(b'.')) && n <= 2;
        for i in 0..n {
            let u = to[i];
            let half = match u {
                0xD800..=0xDBFF => i + 1 == n || !(0xDC00..0xE000).contains(&to[i + 1]),
                0xDC00..=0xDFFF => i == 0 || !(0xD800..0xDC00).contains(&to[i - 1]),
                _ => false,
            };
            if half {
                to[i] = 0xFFFD;
            } else if u < 0x20 || u == 0x7F || u == 0x2F || u == 0x5C || dots {
                to[i] = u16::from(b'_');
            }
        }
        n
    }
}

/// UTF-16 as UTF-8, zero-terminated. One too long for 'out' - a hundred
/// Chinese characters are - keeps its beginning and its extension, with a
/// number made of the whole between them. True when it was cut so.
fn text_of(units: &[u16], out: &mut [u8]) -> bool {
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
fn units_of(name: &[u8], new: bool, to: &mut [u16; UNITS_MAX]) -> Option<usize> {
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

// --- a volume -----------------------------------------------------------

const RUN: usize = 128; // sectors
const BLOCKS: usize = 32;
const BLOCK_SECTORS: u32 = 8;

/// The large pieces of memory a volume works with. 'run' and 'seen' are
/// aligned to their size because an xHCI controller may not have one
/// transfer cross a 64 KiB line (see kernel/fat.c).
#[repr(C, align(65536))]
struct Memory {
    /// A file's sectors on their way to the disk, for as long as they
    /// follow one another: a stick takes as long over one as over all
    run: [u8; RUN * SECTOR],
    /// and read ahead
    seen: [u8; RUN * SECTOR],
    /// Sectors of the table, the bitmap and directories
    blocks: [[u8; BLOCK_SECTORS as usize * SECTOR]; BLOCKS],
    /// Every character's capital, off the volume
    capital: [u16; 65536],
}

/// Two volumes at a time: a file is copied from one card to another
const VOLUMES: usize = 2;

static MEMORY: [Reserve<Memory>; VOLUMES] = [const {
    Reserve::new(Memory {
        run: [0; RUN * SECTOR],
        seen: [0; RUN * SECTOR],
        blocks: [[0; BLOCK_SECTORS as usize * SECTOR]; BLOCKS],
        capital: [0; 65536],
    })
}; VOLUMES];

/// Which sectors one piece of 'blocks' holds
#[derive(Clone, Copy)]
struct Block {
    lba: u32,
    used: u64, // when it was last; 0 = never
    have: u8,  // a bit for each sector
    dirty: u8, // and for each the disk does not have yet
}

const EMPTY: Block = Block { lba: 0, used: 0, have: 0, dirty: 0 };

struct Volume {
    memory: Option<&'static mut Memory>,
    there: bool,
    disk: c_int,
    turn: u32,   // the disk's (blk_turn): this medium and no other
    lba: u32,    // the partition's first sector
    used: u64,   // when it was last turned to
    serial: u32,
    per_cluster: u32, // sectors
    clusters: u32,
    table: u32, // where the allocation table starts,
    heap: u32,  // cluster number two,
    end: u32,   // and where the volume ends
    root: u32,
    root_have: u32, // clusters of the root directory
    bitmap: u32,
    bitmap_whole: bool,
    hint: u32,         // where to look for a free cluster
    free: Option<u32>, // counted
    was_dirty: bool,   // it said so of itself when it was plugged in
    says_dirty: bool,  // and does now
    lost: bool,        // something could not be written
    label: [u8; 36],
    run_lba: u32,
    run_n: u32,
    seen_lba: u32,
    seen_n: u32,
    clock: u64,
    block: [Block; BLOCKS],
}

const NO_VOLUME: Volume = Volume {
    memory: None,
    there: false,
    disk: -1,
    turn: 0,
    lba: 0,
    used: 0,
    serial: 0,
    per_cluster: 1,
    clusters: 0,
    table: 0,
    heap: 0,
    end: 0,
    root: 0,
    root_have: 0,
    bitmap: 0,
    bitmap_whole: false,
    hint: 0,
    free: None,
    was_dirty: false,
    says_dirty: false,
    lost: false,
    label: [0; 36],
    run_lba: 0,
    run_n: 0,
    seen_lba: 0,
    seen_n: 0,
    clock: 0,
    block: [EMPTY; BLOCKS],
};

/// Whether sectors a.. (an of them) and b.. (bn) have one in common
fn overlap(a: u32, an: u32, b: u32, bn: u32) -> bool {
    let (a, b) = (u64::from(a), u64::from(b));
    an != 0 && bn != 0 && a < b + u64::from(bn) && b < a + u64::from(an)
}

impl Volume {
    fn cluster_bytes(&self) -> u32 {
        self.per_cluster * SECTOR as u32
    }

    fn heap_bytes(&self) -> u64 {
        u64::from(self.clusters) * u64::from(self.cluster_bytes())
    }

    fn on_volume(&self, c: u32) -> bool {
        c >= 2 && c - 2 < self.clusters
    }

    /// How many clusters so many bytes take. (Never more than there are:
    /// every length was compared with the volume's.)
    fn clusters_of(&self, bytes: u64) -> u32 {
        bytes.div_ceil(u64::from(self.cluster_bytes())).min(u64::from(u32::MAX)) as u32
    }

    /// The first sector of a cluster that is on the volume
    fn sector_of(&self, c: u32) -> u32 {
        self.heap + (c - 2) * self.per_cluster
    }

    // --- sectors --------------------------------------------------------

    /// The medium in the socket is the one that was looked at
    fn here(&self) -> R<()> {
        if self.turn != 0 && kernel::disk_turn(self.disk) == self.turn {
            Ok(())
        } else {
            Err(IO)
        }
    }

    /// Writes past the cache, which then knows these sectors no more
    fn write_through(&mut self, lba: u32, bytes: &[u8]) -> R<()> {
        self.forget(lba, (bytes.len() / SECTOR) as u32);
        self.here()?;
        kernel::disk_write(self.disk, lba, bytes).map_err(|_| IO)
    }

    fn forget(&mut self, lba: u32, n: u32) {
        if overlap(lba, n, self.seen_lba, self.seen_n) {
            self.seen_n = 0;
        }
        for b in &mut self.block {
            if b.have != 0 && overlap(lba, n, b.lba, BLOCK_SECTORS) {
                for i in 0..BLOCK_SECTORS {
                    if overlap(lba, n, b.lba + i, 1) {
                        b.have &= !(1 << i);
                        b.dirty &= !(1 << i);
                    }
                }
            }
        }
    }

    /// What waits of a file's contents, onto the disk
    fn flush_run(&mut self) -> R<()> {
        let (lba, n) = (self.run_lba, self.run_n);
        self.run_n = 0;
        if n == 0 {
            return Ok(());
        }
        self.forget(lba, n);
        let done = self.here().and_then(|_| match &self.memory {
            Some(m) => kernel::disk_write(self.disk, lba, &m.run[..n as usize * SECTOR]).map_err(|_| IO),
            None => Err(IO),
        });
        self.lost |= done.is_err();
        done
    }

    /// One held block's changed sectors, onto the disk
    fn write_block(&mut self, i: usize) -> R<()> {
        let b = self.block[i];
        let Some(m) = &self.memory else { return Err(IO) };
        let mut s = 0;
        while s < BLOCK_SECTORS {
            if b.dirty & 1 << s == 0 {
                s += 1;
                continue;
            }
            let from = s;
            while s < BLOCK_SECTORS && b.dirty & 1 << s != 0 {
                s += 1;
            }
            let bytes = &m.blocks[i][from as usize * SECTOR..s as usize * SECTOR];
            if self.here().is_err() || kernel::disk_write(self.disk, b.lba + from, bytes).is_err() {
                self.lost = true;
                return Err(IO);
            }
        }
        self.block[i].dirty = 0;
        Ok(())
    }

    /// The table and the bitmap, which are the only sectors ever held
    /// changed, onto the disk
    fn flush_tables(&mut self) -> R<()> {
        for i in 0..BLOCKS {
            if self.block[i].dirty != 0 {
                self.write_block(i)?;
            }
        }
        Ok(())
    }

    /// Sector 'lba' held in memory: which block, and where in it
    fn hold(&mut self, lba: u32) -> R<(usize, usize)> {
        let base = lba - lba % BLOCK_SECTORS;
        let s = lba % BLOCK_SECTORS;
        if lba < self.lba || lba >= self.end {
            return Err(IO);
        }
        self.clock += 1;
        let mut at = 0;
        for i in 0..BLOCKS {
            if self.block[i].used != 0 && self.block[i].lba == base {
                at = i;
                break;
            }
            if self.block[i].used < self.block[at].used {
                at = i;
            }
        }
        if self.block[at].used == 0 || self.block[at].lba != base {
            if self.block[at].dirty != 0 {
                self.write_block(at)?;
            }
            self.block[at] = Block { lba: base, used: self.clock, have: 0, dirty: 0 };
        }
        self.block[at].used = self.clock;
        if self.block[at].have & 1 << s == 0 {
            self.here()?;
            let Some(m) = self.memory.as_deref_mut() else { return Err(IO) };
            let to = &mut m.blocks[at];
            let n = BLOCK_SECTORS.min(self.end - base);
            if self.block[at].have == 0
                && kernel::disk_read(self.disk, base, &mut to[..n as usize * SECTOR]).is_ok()
            {
                self.block[at].have = (0xFFu32 >> (BLOCK_SECTORS - n)) as u8;
            } else {
                // One of them is unreadable, or some are newer here than
                // on the disk: only the one that was asked for
                let one = s as usize * SECTOR;
                kernel::disk_read(self.disk, lba, &mut to[one..one + SECTOR]).map_err(|_| IO)?;
                self.block[at].have |= 1 << s;
            }
        }
        Ok((at, s as usize * SECTOR))
    }

    fn sector(&mut self, lba: u32) -> R<&mut [u8]> {
        let (at, off) = self.hold(lba)?;
        match self.memory.as_deref_mut() {
            Some(m) => Ok(&mut m.blocks[at][off..off + SECTOR]),
            None => Err(IO),
        }
    }

    /// The held sector was changed, and the disk is told later
    fn changed(&mut self, lba: u32) -> R<()> {
        let (at, off) = self.hold(lba)?;
        self.block[at].dirty |= 1 << (off / SECTOR);
        Ok(())
    }

    /// The held sector was changed, and the disk is told now
    fn store(&mut self, lba: u32) -> R<()> {
        self.store_pair(lba, lba)
    }

    /// Two sectors, in one command when one block has both
    fn store_pair(&mut self, a: u32, b: u32) -> R<()> {
        if a / BLOCK_SECTORS != b / BLOCK_SECTORS {
            self.store(a)?;
            return self.store(b);
        }
        let (at, _) = self.hold(a)?;
        self.hold(b)?;
        let these = 1u8 << (a % BLOCK_SECTORS) | 1 << (b % BLOCK_SECTORS);
        let others = self.block[at].dirty & !these;
        self.block[at].dirty = these;
        let done = self.write_block(at);
        self.block[at].dirty = others;
        if done.is_err() {
            // What the disk has there now is read again when it is asked for
            self.block[at].have &= !these;
        }
        done
    }

    // --- the table, and the bitmap --------------------------------------

    fn table_get(&mut self, c: u32) -> R<u32> {
        if !self.on_volume(c) {
            return Err(IO);
        }
        let s = self.sector(self.table + c / 128)?;
        Ok(get32(s, c as usize % 128 * 4))
    }

    fn table_set(&mut self, c: u32, to: u32) -> R<()> {
        if !self.on_volume(c) {
            return Err(IO);
        }
        let lba = self.table + c / 128;
        put32(self.sector(lba)?, c as usize % 128 * 4, to);
        self.changed(lba)
    }

    /// The next cluster of a chain. None = 'c' is the last; one that goes
    /// on outside the volume is a damaged one.
    fn table_next(&mut self, c: u32) -> R<Option<u32>> {
        match self.table_get(c)? {
            END => Ok(None),
            next if self.on_volume(next) => Ok(Some(next)),
            _ => Err(IO),
        }
    }

    /// The bitmap's sector that speaks of cluster number 'i', from 0.
    /// (The bitmap is a chain of clusters itself, though nobody has yet
    /// made one that is not in one piece.)
    fn bitmap_sector(&mut self, i: u32) -> R<u32> {
        let sector = i / (8 * SECTOR as u32);
        let steps = sector / self.per_cluster;
        let mut c = self.bitmap;
        if self.bitmap_whole {
            c += steps;
        } else {
            for _ in 0..steps {
                c = self.table_next(c)?.ok_or(IO)?;
            }
        }
        if !self.on_volume(c) {
            return Err(IO);
        }
        Ok(self.sector_of(c) + sector % self.per_cluster)
    }

    fn taken(&mut self, c: u32) -> R<bool> {
        let i = c - 2;
        let lba = self.bitmap_sector(i)?;
        Ok(self.sector(lba)?[i as usize / 8 % SECTOR] & 1 << (i % 8) != 0)
    }

    fn mark(&mut self, c: u32, taken: bool) -> R<()> {
        let i = c - 2;
        let lba = self.bitmap_sector(i)?;
        let byte = &mut self.sector(lba)?[i as usize / 8 % SECTOR];
        if taken {
            *byte |= 1 << (i % 8);
        } else {
            *byte &= !(1 << (i % 8));
        }
        self.changed(lba)?;
        if let Some(free) = &mut self.free {
            *free = if taken { free.saturating_sub(1) } else { free.saturating_add(1) };
        }
        Ok(())
    }

    fn find_free(&mut self) -> R<u32> {
        const PER: u64 = 8 * SECTOR as u64;
        let all = u64::from(self.clusters);
        let start = if self.on_volume(self.hint) { u64::from(self.hint - 2) } else { 0 };
        for (from, to) in [(start, all), (0, start)] {
            let mut i = from;
            while i < to {
                let lba = self.bitmap_sector(i as u32)?;
                let s = self.sector(lba)?;
                let upto = to.min((i / PER + 1) * PER);
                while i < upto {
                    let byte = s[(i / 8) as usize % SECTOR];
                    if byte == 0xFF && i % 8 == 0 {
                        i += 8;
                    } else if byte & 1 << (i % 8) != 0 {
                        i += 1;
                    } else {
                        return Ok(i as u32 + 2);
                    }
                }
            }
        }
        Err(NO_SPACE)
    }

    /// A free cluster, the one after 'last' if that is one: then the file
    /// stays in one piece
    fn allocate(&mut self, last: Option<u32>) -> R<u32> {
        let c = match last {
            Some(c) if self.on_volume(c + 1) && !self.taken(c + 1)? => c + 1,
            _ => self.find_free()?,
        };
        self.mark(c, true)?;
        self.hint = c + 1;
        Ok(c)
    }

    /// Clusters nobody's entry names any more. 'n' of them from 'first'
    /// when they follow one another, else the whole chain; one that runs
    /// into free clusters, or back into itself, ends there.
    fn release(&mut self, first: u32, whole: bool, n: u32) -> R<()> {
        let mut c = first;
        let mut left = n;
        while self.on_volume(c) && (!whole || left > 0) {
            let next = if whole { None } else { self.table_next(c).unwrap_or(None) };
            if !self.taken(c)? {
                if !whole {
                    break;
                }
            } else {
                self.mark(c, false)?;
                self.hint = self.hint.min(c);
            }
            left = left.saturating_sub(1);
            c = if whole {
                c + 1
            } else {
                match next {
                    Some(next) => next,
                    None => break,
                }
            };
        }
        Ok(())
    }

    fn count_free(&mut self) -> R<u32> {
        if let Some(free) = self.free {
            return Ok(free);
        }
        let mut free = 0;
        let mut i = 0;
        while i < u64::from(self.clusters) {
            let left = u64::from(self.clusters) - i;
            let lba = self.bitmap_sector(i as u32)?;
            let s = self.sector(lba)?;
            for (k, byte) in s.iter().enumerate() {
                let bits = left.saturating_sub(k as u64 * 8).min(8);
                free += (!u32::from(*byte) & ((1 << bits) - 1)).count_ones();
            }
            i += 8 * SECTOR as u64;
        }
        self.free = Some(free);
        Ok(free)
    }

    // --- "I am being written to" ----------------------------------------

    fn say_dirty(&mut self, dirty: bool) -> R<()> {
        let percent = match self.free {
            Some(free) if self.clusters != 0 => {
                (u64::from(self.clusters - free.min(self.clusters)) * 100
                    / u64::from(self.clusters)) as u8
            }
            _ => 0xFF,
        };
        let lba = self.lba;
        let boot = self.sector(lba)?;
        let flags = get16(boot, 106);
        put16(boot, 106, if dirty { flags | 2 } else { flags & !2 });
        if !dirty {
            boot[112] = percent;
        }
        self.store(lba)
    }

    /// Before the first change
    fn begin(&mut self) -> R<()> {
        if !self.says_dirty {
            self.say_dirty(true)?;
            self.says_dirty = true;
        }
        Ok(())
    }

    /// Everything is on the disk
    fn settle(&mut self) -> R<()> {
        self.flush_run()?;
        self.flush_tables()?;
        if self.says_dirty && !self.lost {
            if !self.was_dirty {
                // (how full it is goes with it, and is counted once)
                let _ = self.count_free();
                self.say_dirty(false)?;
            }
            self.says_dirty = false;
        }
        Ok(())
    }

    // --- a file's clusters ----------------------------------------------

    /// The file's cluster number 'want', from 0
    fn cluster(&mut self, f: &mut File, want: u32) -> R<u32> {
        if want >= f.have || !self.on_volume(f.clus) {
            return Err(IO);
        }
        if f.whole != 0 {
            let c = f.clus.checked_add(want).ok_or(IO)?;
            return if self.on_volume(c) { Ok(c) } else { Err(IO) };
        }
        let (mut n, mut c) = (0, f.clus);
        if f.c != 0 && f.n <= want {
            (n, c) = (f.n, f.c);
        }
        while n < want {
            // (a chain shorter than the file is damage)
            c = self.table_next(c)?.ok_or(IO)?;
            n += 1;
        }
        (f.n, f.c) = (n, c);
        Ok(c)
    }

    /// One more cluster at the end of a file
    fn append(&mut self, f: &mut File) -> R<u32> {
        let last = match f.have {
            0 => None,
            n => Some(self.cluster(f, n - 1)?),
        };
        let c = self.allocate(last)?;
        let linked = self.link(f, last, c);
        if linked.is_err() {
            let _ = self.mark(c, false);
        }
        linked?;
        f.have += 1;
        (f.n, f.c) = (f.have - 1, c);
        f.dirty = 1;
        Ok(c)
    }

    fn link(&mut self, f: &mut File, last: Option<u32>, c: u32) -> R<()> {
        let Some(last) = last else {
            f.clus = c;
            f.whole = 1;
            return Ok(());
        };
        if f.whole != 0 {
            if c == last + 1 {
                return Ok(());
            }
            // No longer in one piece: the table gets to know all of it
            for k in f.clus..last {
                self.table_set(k, k + 1)?;
            }
        }
        self.table_set(c, END)?;
        if f.at[0] == 0 {
            // The volume's own directory: no entry says how long it is,
            // and it is longer as soon as the table has the next line
            self.flush_tables()?;
        }
        self.table_set(last, c)?;
        f.whole = 0;
        Ok(())
    }

    // --- directories ----------------------------------------------------

    /// A directory as a file of entries, by what its own entry says now:
    /// it may have grown since the caller saw it
    fn open(&mut self, dir: &Entry) -> R<File> {
        let mut f = File::default();
        if dir.root != 0 {
            f.clus = self.root;
            f.have = self.root_have;
        } else {
            (f.at, f.at_off) = (dir.at, dir.at_off);
            let (lba, off) = place(&f, 1)?;
            let s = &self.sector(lba)?[off..off + ENTRY];
            let (kind, flags, size) = (s[0], s[1], get64(s, 24));
            let clus = if size == 0 { 0 } else { get32(s, 20) };
            if kind != STREAM || clus != dir.clus || size > DIR_MAX || size > self.heap_bytes() {
                return Err(IO);
            }
            f.whole = u32::from(flags & WHOLE != 0);
            f.clus = clus;
            f.have = if clus == 0 { 0 } else { self.clusters_of(size) };
        }
        f.size = u64::from(f.have) * u64::from(self.cluster_bytes());
        f.valid = f.size;
        Ok(f)
    }

    fn entries_of(&self, d: &File) -> u32 {
        (d.size.min(DIR_MAX) / ENTRY as u64) as u32
    }

    /// Entry number 'i' of a directory: its sector, and where in it
    fn entry_at(&mut self, d: &mut File, i: u32) -> R<(u32, usize)> {
        let per = self.per_cluster * PER_SECTOR;
        let c = self.cluster(d, i / per)?;
        Ok((self.sector_of(c) + i % per / PER_SECTOR, (i % PER_SECTOR) as usize * ENTRY))
    }

    fn kind_at(&mut self, d: &mut File, i: u32) -> R<u8> {
        let (lba, off) = self.entry_at(d, i)?;
        Ok(self.sector(lba)?[off])
    }

    /// The next file or directory at or after place *pos, which is moved
    /// past it. False at the end.
    fn next(&mut self, d: &mut File, pos: &mut u32, set: &mut Set) -> R<bool> {
        let all = self.entries_of(d);
        while *pos < all {
            match self.kind_at(d, *pos)? {
                0 => return Ok(false),
                FILE if self.gather(d, *pos, all, set)? => {
                    *pos += set.n as u32;
                    return Ok(true);
                }
                _ => *pos += 1,
            }
        }
        Ok(false)
    }

    /// The set that starts at 'pos'. False = it is not a sound one.
    fn gather(&mut self, d: &mut File, pos: u32, all: u32, set: &mut Set) -> R<bool> {
        set.at = [0; 3];
        set.pos = pos;
        set.n = 1;
        let mut i = 0;
        while i < set.n {
            if pos + i as u32 >= all {
                return Ok(false);
            }
            let (lba, off) = self.entry_at(d, pos + i as u32)?;
            if i == 0 {
                set.off = off as u32;
            }
            set.at[(set.off as usize + i * ENTRY) / SECTOR] = lba;
            let raw = &mut set.raw[i * ENTRY..(i + 1) * ENTRY];
            raw.copy_from_slice(&self.sector(lba)?[off..off + ENTRY]);
            if i == 0 {
                set.n = 1 + usize::from(raw[1]);
                if !(3..=SET_MAX).contains(&set.n) {
                    return Ok(false);
                }
            } else if raw[0] < STREAM {
                return Ok(false);
            }
            i += 1;
        }
        Ok(set.sound(self))
    }

    /// What a set says, for C
    fn describe(&self, set: &Set, out: &mut Entry) {
        let (f, s) = set.raw.split_at(ENTRY);
        let attributes = get16(f, 4);
        let mut units = [0; UNITS_MAX];
        let n = set.units(&mut units);
        text_of(&units[..n], &mut out.name);
        out.size = get64(s, 24);
        out.valid = get64(s, 8);
        out.clus = if out.size == 0 { 0 } else { get32(s, 20) };
        out.at = set.at;
        out.at_off = set.off;
        out.pos = set.pos;
        (out.time, out.date) = (get16(f, 12), get16(f, 14));
        out.cs = f[21].min(199);
        out.is_dir = u8::from(attributes & ATTR_DIR != 0);
        out.read_only = u8::from(attributes & ATTR_READ_ONLY != 0);
        out.whole = u8::from(out.size != 0 && s[1] & WHOLE != 0);
        out.root = 0;
    }

    fn capital(&self, u: u16) -> u16 {
        self.memory.as_ref().map_or(u, |m| m.capital[usize::from(u)])
    }

    /// Looks for a name in a directory, whatever the case of its letters
    fn find(&mut self, d: &mut File, name: &[u8], set: &mut Set) -> R<bool> {
        let (mut wanted, mut units) = ([0; UNITS_MAX], [0; UNITS_MAX]);
        let Some(len) = units_of(name, false, &mut wanted) else { return Ok(false) };
        let mut pos = 0;
        while self.next(d, &mut pos, set)? {
            let n = set.units(&mut units);
            if n == len
                && wanted[..n].iter().zip(&units[..n]).all(|(a, b)| self.capital(*a) == self.capital(*b))
            {
                return Ok(true);
            }
            // One that is shown shortened is asked for as it is shown
            if n * 3 >= NAME_MAX {
                let mut shown = [0; NAME_MAX];
                if text_of(&units[..n], &mut shown)
                    && shown[..name.len().min(NAME_MAX)] == *name
                    && shown.get(name.len()) == Some(&0)
                {
                    return Ok(true);
                }
            }
        }
        Ok(false)
    }

    /// Room for 'need' entries next to each other, in a directory made
    /// longer when there is none
    fn find_room(&mut self, d: &mut File, need: u32) -> R<u32> {
        let mut all = self.entries_of(d);
        let (mut run, mut i, mut ended) = (0, 0, false);
        loop {
            while i < all && run < need {
                if run == 0 && !self.good_start(d, i, all)? {
                    // (the end of the directory moves on past it)
                    let (lba, off) = self.entry_at(d, i)?;
                    let kind = &mut self.sector(lba)?[off];
                    if *kind == 0 {
                        *kind = FILE & !IN_USE;
                        self.store(lba)?;
                        ended = true;
                    }
                    i += 1;
                    continue;
                }
                if !ended {
                    let kind = self.kind_at(d, i)?;
                    ended = kind == 0;
                    if kind & IN_USE != 0 {
                        run = 0;
                        i += 1;
                        continue;
                    }
                }
                run += 1;
                i += 1;
            }
            if run == need {
                break;
            }
            self.longer(d)?;
            all = self.entries_of(d);
        }
        // Behind the last entry of a directory everything is zero, and
        // the entry behind this set will be its end - on a volume whose
        // maker kept to that. On another, what is there would come alive.
        if ended && i < all {
            let (lba, off) = self.entry_at(d, i)?;
            let s = self.sector(lba)?;
            if s[off] != 0 {
                s[off..off + ENTRY].fill(0);
                self.store(lba)?;
            }
        }
        Ok(i - need)
    }

    /// Whether a set may start at entry 'i'. Its first two entries are
    /// written again whenever the file changes, and have to reach the disk
    /// together: between two commands the file would be gone.
    fn good_start(&mut self, d: &mut File, i: u32, all: u32) -> R<bool> {
        if (i + 1) % PER_SECTOR != 0 {
            return Ok(true);
        }
        if i + 1 == all {
            return Ok(false);
        }
        let (a, _) = self.entry_at(d, i)?;
        let (b, _) = self.entry_at(d, i + 1)?;
        Ok(b == a + 1 && a / BLOCK_SECTORS == b / BLOCK_SECTORS)
    }

    /// One more cluster for a directory, empty, and its own entry told
    fn longer(&mut self, d: &mut File) -> R<()> {
        let bytes = u64::from(self.cluster_bytes());
        if d.size + bytes > DIR_MAX {
            return Err(NO_SPACE);
        }
        let c = self.append(d)?;
        self.wipe(c)?;
        d.size += bytes;
        d.valid = d.size;
        self.flush_tables()?;
        if d.at[0] == 0 {
            self.root_have = d.have;
            return Ok(());
        }
        self.touch(d, None)
    }

    /// Zeros over a whole cluster
    fn wipe(&mut self, c: u32) -> R<()> {
        static ZEROS: [u8; 16 * SECTOR] = [0; 16 * SECTOR];
        let mut lba = self.sector_of(c);
        let end = lba + self.per_cluster;
        while lba < end {
            let n = (end - lba).min(16);
            self.write_through(lba, &ZEROS[..n as usize * SECTOR])?;
            lba += n;
        }
        Ok(())
    }

    /// Writes a set at 'pos', its last sector first: until the first one
    /// is there, there is no file
    fn put_set(&mut self, d: &mut File, pos: u32, set: &mut Set) -> R<()> {
        let sum = set.checksum();
        put16(&mut set.raw, 2, sum);
        set.pos = pos;
        set.at = [0; 3];
        for i in 0..set.n {
            let (lba, off) = self.entry_at(d, pos + i as u32)?;
            if i == 0 {
                set.off = off as u32;
            }
            set.at[(set.off as usize + i * ENTRY) / SECTOR] = lba;
        }
        for k in (0..3).rev().filter(|k| set.at[*k] != 0) {
            // which of its entries are in that sector
            let skip = (k * SECTOR).saturating_sub(set.off as usize);
            let to = k * SECTOR + SECTOR - set.off as usize;
            let part = &set.raw[skip..to.min(set.n * ENTRY)];
            let off = if k == 0 { set.off as usize } else { 0 };
            self.sector(set.at[k])?[off..off + part.len()].copy_from_slice(part);
            self.store(set.at[k])?;
        }
        Ok(())
    }

    /// The set of an entry seen before, as it is on the disk now
    fn reread(&mut self, at: [u32; 3], off: u32, set: &mut Set) -> R<()> {
        let f = File { at, at_off: off, ..File::default() };
        (set.at, set.off, set.n) = (at, off, 1);
        let mut i = 0;
        while i < set.n {
            let (lba, off) = place(&f, i)?;
            let raw = &mut set.raw[i * ENTRY..(i + 1) * ENTRY];
            raw.copy_from_slice(&self.sector(lba)?[off..off + ENTRY]);
            if i == 0 {
                set.n = 1 + usize::from(raw[1]);
            }
            let right = if i == 0 { FILE } else { raw[0].max(STREAM) };
            if raw[0] != right || !(3..=SET_MAX).contains(&set.n) {
                return Err(IO);
            }
            i += 1;
        }
        Ok(())
    }

    /// A file's own entry says what is known of it here. Changed now,
    /// unless a time is given.
    fn touch(&mut self, f: &File, time: Option<(u16, u16, u8)>) -> R<()> {
        let mut set = Set::new();
        self.reread(f.at, f.at_off, &mut set)?;
        let (date, clock, cs) = time.unwrap_or_else(kernel::now);
        let attributes = get16(&set.raw, 4);
        if time.is_none() && attributes & ATTR_DIR == 0 {
            put16(&mut set.raw, 4, attributes | ATTR_ARCHIVE);
        }
        stamp(&mut set.raw, 12, date, clock);
        set.raw[21] = cs;
        set.raw[23] = 0; // (which zone the clock is set to, nobody knows)
        if time.is_none() {
            stamp(&mut set.raw, 16, date, clock);
            set.raw[24] = 0;
            fill_stream(&mut set.raw[ENTRY..2 * ENTRY], f);
        }
        let sum = set.checksum();
        put16(&mut set.raw, 2, sum);
        // Only the first two entries changed
        for i in 0..2 {
            let (lba, off) = place(f, i)?;
            self.sector(lba)?[off..off + ENTRY].copy_from_slice(&set.raw[i * ENTRY..(i + 1) * ENTRY]);
        }
        self.store_pair(place(f, 0)?.0, place(f, 1)?.0)
    }

    /// Takes a set out of its directory, and gives back what other
    /// makers' additions to it had
    fn strike(&mut self, set: &Set) -> R<()> {
        for i in 0..set.n {
            let lba = set.at[(set.off as usize + i * ENTRY) / SECTOR];
            let off = (set.off as usize + i * ENTRY) % SECTOR;
            self.sector(lba)?[off] &= !IN_USE;
            if i + 1 == set.n || off + ENTRY == SECTOR {
                self.store(lba)?;
            }
        }
        for i in 2..set.n {
            let e = &set.raw[i * ENTRY..(i + 1) * ENTRY];
            let (clus, size) = (get32(e, 20), get64(e, 24));
            if e[0] >= ADDITION && e[1] & CAN_ALLOCATE != 0 && size != 0 && size <= self.heap_bytes() {
                let n = self.clusters_of(size);
                self.release(clus, e[1] & WHOLE != 0, n)?;
            }
        }
        Ok(())
    }

    // --- names ----------------------------------------------------------

    fn make(&mut self, dir: &Entry, name: &[u8], is_dir: bool, out: &mut Entry) -> R<()> {
        let mut units = [0; UNITS_MAX];
        let n = units_of(name, true, &mut units).ok_or(INVALID)?;
        let mut d = self.open(dir)?;
        self.begin()?;
        self.flush_run()?;

        let mut set = Set::new();
        let (date, clock, cs) = kernel::now();
        set.raw[0] = FILE;
        put16(&mut set.raw, 4, if is_dir { ATTR_DIR } else { ATTR_ARCHIVE });
        for at in [8, 12, 16] {
            stamp(&mut set.raw, at, date, clock);
        }
        (set.raw[20], set.raw[21]) = (cs, cs);
        self.name_set(&mut set, &units[..n]);

        let pos = self.find_room(&mut d, set.n as u32)?;
        let mut f = File::default();
        if is_dir {
            let c = self.append(&mut f)?;
            f.size = u64::from(self.cluster_bytes());
            f.valid = f.size;
            let ready = self.wipe(c).and_then(|_| self.flush_tables());
            if ready.is_err() {
                let _ = self.release(c, true, 1);
            }
            ready?;
        }
        fill_stream(&mut set.raw[ENTRY..2 * ENTRY], &f);
        let put = self.put_set(&mut d, pos, &mut set);
        if put.is_err() && is_dir {
            let _ = self.release(f.clus, true, 1);
        }
        put?;
        self.describe(&set, out);
        Ok(())
    }

    /// The entries that hold a name, into a set whose first is there
    fn name_set(&self, set: &mut Set, units: &[u16]) {
        let mut hash = 0;
        for u in units {
            hash = sum16(hash, &self.capital(*u).to_le_bytes());
        }
        let names = units.len().div_ceil(PIECE);
        set.n = 2 + names;
        set.raw[1] = (1 + names) as u8;
        set.raw[ENTRY] = STREAM;
        set.raw[ENTRY + 3] = units.len() as u8;
        put16(&mut set.raw, ENTRY + 4, hash);
        for (i, piece) in units.chunks(PIECE).enumerate() {
            let e = &mut set.raw[(2 + i) * ENTRY..(3 + i) * ENTRY];
            e.fill(0);
            e[0] = NAME;
            for (k, u) in piece.iter().enumerate() {
                put16(e, 2 + k * 2, *u);
            }
        }
    }

    fn take(&mut self, e: &Entry) -> R<()> {
        let mut set = Set::new();
        self.reread(e.at, e.at_off, &mut set)?;
        self.begin()?;
        self.strike(&set)
    }

    /// Another name, in the same directory or another. The new set is
    /// there before the old one goes: a stick pulled out in between has
    /// the file twice rather than not at all.
    fn rename(&mut self, e: &Entry, to: &Entry, name: &[u8], out: &mut Entry) -> R<()> {
        let mut units = [0; UNITS_MAX];
        let n = units_of(name, true, &mut units).ok_or(INVALID)?;
        let (mut old, mut new) = (Set::new(), Set::new());
        self.reread(e.at, e.at_off, &mut old)?;
        let mut d = self.open(to)?;
        self.begin()?;

        new.raw[..2 * ENTRY].copy_from_slice(&old.raw[..2 * ENTRY]);
        self.name_set(&mut new, &units[..n]);
        // Other makers' additions stay with the file while there is room
        // for them; what does not fit goes with the old name
        for i in 2..old.n {
            if old.raw[i * ENTRY] >= ADDITION && new.n < SET_MAX {
                let e = i * ENTRY..(i + 1) * ENTRY;
                new.raw[new.n * ENTRY..(new.n + 1) * ENTRY].copy_from_slice(&old.raw[e.clone()]);
                new.n += 1;
                old.raw[e].fill(0);
            }
        }
        new.raw[1] = (new.n - 1) as u8;
        let pos = self.find_room(&mut d, new.n as u32)?;
        self.put_set(&mut d, pos, &mut new)?;
        self.strike(&old)?;
        self.describe(&new, out);
        Ok(())
    }

    // --- contents -------------------------------------------------------

    /// Sector 'lba', in the file's cluster number 'n', and as many of the
    /// ones after it as the caller asks for and the file has in one
    /// piece, into 'seen'
    fn see(&mut self, f: &File, lba: u32, mut n: u32, mut c: u32, want: u32) -> R<()> {
        if self.seen_n != 0 && lba >= self.seen_lba && lba - self.seen_lba < self.seen_n {
            return Ok(());
        }
        let want = want.min(RUN as u32);
        let mut sectors = self.sector_of(c) + self.per_cluster - lba;
        while sectors < want && n + 1 < f.have {
            if f.whole == 0 && self.table_next(c) != Ok(Some(c + 1)) {
                break;
            }
            sectors = sectors.saturating_add(self.per_cluster);
            c += 1;
            n += 1;
        }
        let sectors = sectors.min(want);
        if overlap(lba, sectors, self.run_lba, self.run_n) {
            self.flush_run()?;
        }
        self.here()?;
        self.seen_n = 0;
        let Some(m) = self.memory.as_deref_mut() else { return Err(IO) };
        let to = &mut m.seen[..sectors as usize * SECTOR];
        self.seen_n = if kernel::disk_read(self.disk, lba, to).is_ok() {
            sectors
        } else {
            // A bad sector further on is no reason to refuse this one
            kernel::disk_read(self.disk, lba, &mut m.seen[..SECTOR]).map_err(|_| IO)?;
            1
        };
        self.seen_lba = lba;
        Ok(())
    }

    fn read(&mut self, f: &mut File, off: u64, out: &mut [u8]) -> R<usize> {
        if off >= f.size {
            return Ok(0);
        }
        // Read from its start, or from where the last read ended: it is
        // being read through, and 64 KiB of it at once costs a stick
        // little more than the four that were asked for
        let through = off == f.next;
        let len = out.len().min(usize::try_from(f.size - off).unwrap_or(usize::MAX));
        let bytes = u64::from(self.cluster_bytes());
        let mut got = 0;
        while got < len {
            let at = off + got as u64;
            if at >= f.valid {
                out[got..len].fill(0);
                got = len;
                break;
            }
            let written = usize::try_from(f.valid - at).unwrap_or(usize::MAX);
            let left = (len - got).min(written);
            let n = (at / bytes) as u32;
            let inside = at as usize % SECTOR;
            let sector = (at % bytes) as u32 / SECTOR as u32;
            let want = if through { inside.saturating_add(written) } else { inside + left };
            let want = want.div_ceil(SECTOR).min(RUN) as u32;
            let seen = match self.cluster(f, n) {
                Ok(c) => {
                    let lba = self.sector_of(c) + sector;
                    self.see(f, lba, n, c, want).map(|_| lba)
                }
                Err(e) => Err(e),
            };
            let lba = match seen {
                Ok(lba) => lba,
                Err(_) if got != 0 => break,
                Err(e) => return Err(e),
            };
            let Some(m) = &self.memory else { return Err(IO) };
            // Out of 'seen', but not past this cluster: what follows it
            // there need not be what follows it in the file
            let from = (lba - self.seen_lba) as usize * SECTOR + inside;
            let take = (self.seen_n as usize * SECTOR - from)
                .min((bytes - at % bytes) as usize)
                .min(left);
            out[got..got + take].copy_from_slice(&m.seen[from..from + take]);
            got += take;
        }
        f.next = off + got as u64;
        Ok(got)
    }

    /// The place in the run for sector 'lba' of a file, with the first
    /// 'keep' bytes of what the file has there and zeros behind them
    fn run_sector(&mut self, lba: u32, keep: usize) -> R<&mut [u8]> {
        let waiting = self.run_n != 0 && lba >= self.run_lba && lba - self.run_lba < self.run_n;
        if !waiting {
            if self.run_n != 0 && (lba != self.run_lba + self.run_n || self.run_n as usize == RUN) {
                self.flush_run()?;
            }
            self.here()?;
            let at = self.run_n as usize * SECTOR;
            let Some(m) = self.memory.as_deref_mut() else { return Err(IO) };
            let to = &mut m.run[at..at + SECTOR];
            if keep != 0 {
                if self.seen_n != 0 && lba >= self.seen_lba && lba - self.seen_lba < self.seen_n {
                    let from = (lba - self.seen_lba) as usize * SECTOR;
                    to.copy_from_slice(&m.seen[from..from + SECTOR]);
                } else {
                    kernel::disk_read(self.disk, lba, to).map_err(|_| IO)?;
                }
            }
            to[keep..].fill(0);
            if self.run_n == 0 {
                self.run_lba = lba;
            }
            self.run_n += 1;
        }
        if overlap(lba, 1, self.seen_lba, self.seen_n) {
            self.seen_n = 0;
        }
        let at = (lba - self.run_lba) as usize * SECTOR;
        match self.memory.as_deref_mut() {
            Some(m) => Ok(&mut m.run[at..at + SECTOR]),
            None => Err(IO),
        }
    }

    /// 'len' bytes at 'off', from 'src' or zeros, where everything before
    /// 'off' was written already. How many were, and what stopped it.
    fn put(&mut self, f: &mut File, off: u64, src: Option<&[u8]>, len: u64) -> (u64, R<()>) {
        let bytes = u64::from(self.cluster_bytes());
        let mut done = 0;
        while done < len {
            let at = off + done;
            let inside = at as usize % SECTOR;
            let take = ((SECTOR - inside) as u64).min(len - done) as usize;
            let n = (at / bytes) as u32;
            while n >= f.have {
                if let Err(e) = self.append(f) {
                    return (done, Err(e));
                }
            }
            // What the file has in this sector already, when some of it
            // stays
            let keep = f.valid.saturating_sub(at - inside as u64).min(SECTOR as u64) as usize;
            let keep = if inside == 0 && take >= keep { 0 } else { keep };
            let to = match self.cluster(f, n) {
                Ok(c) => {
                    let lba = self.sector_of(c) + (at % bytes) as u32 / SECTOR as u32;
                    self.run_sector(lba, keep)
                }
                Err(e) => Err(e),
            };
            let to = match to {
                Ok(to) => &mut to[inside..inside + take],
                Err(e) => return (done, Err(e)),
            };
            match src {
                Some(src) => to.copy_from_slice(&src[done as usize..done as usize + take]),
                None => to.fill(0),
            }
            done += take as u64;
            f.valid = f.valid.max(at + take as u64);
            f.size = f.size.max(f.valid);
            f.dirty = 1;
        }
        (done, Ok(()))
    }

    fn write(&mut self, f: &mut File, off: u64, src: &[u8]) -> R<usize> {
        let end = off.checked_add(src.len() as u64).ok_or(TOO_BIG)?;
        if src.is_empty() {
            return Ok(0);
        }
        self.begin()?;
        // (nothing longer than the volume fits on it, and finding that out
        // by filling it with zeros would take an hour)
        if end > self.heap_bytes() {
            return Err(NO_SPACE);
        }
        if off > f.valid {
            let gap = off - f.valid;
            self.put(f, f.valid, None, gap).1?;
        }
        match self.put(f, off, Some(src), src.len() as u64) {
            (0, Err(e)) => Err(e),
            (done, _) => Ok(done as usize),
        }
    }

    /// Cut short, or made longer: what is new reads as zeros without a
    /// zero being written
    fn resize(&mut self, f: &mut File, size: u64) -> R<()> {
        if size == f.size {
            return Ok(());
        }
        self.begin()?;
        self.flush_run()?;
        if size > self.heap_bytes() {
            return Err(NO_SPACE);
        }
        let want = self.clusters_of(size);
        if size > f.size {
            let had = f.have;
            while f.have < want {
                if let Err(e) = self.append(f) {
                    let _ = self.shorten(f, had);
                    return Err(e);
                }
            }
            f.size = size;
            f.dirty = 1;
            return Ok(());
        }
        f.size = size;
        f.valid = f.valid.min(size);
        f.dirty = 1;
        self.shorten(f, want)
    }

    /// Only the first 'keep' clusters stay a file's. Its entry lets go of
    /// the others before they are anybody else's.
    fn shorten(&mut self, f: &mut File, keep: u32) -> R<()> {
        if keep >= f.have {
            return Ok(());
        }
        let (had, whole) = (f.have, f.whole != 0);
        let (last, rest) = if keep == 0 {
            (0, f.clus)
        } else {
            let last = self.cluster(f, keep - 1)?;
            (last, if whole { last + 1 } else { self.table_next(last)?.ok_or(IO)? })
        };
        f.have = keep;
        (f.n, f.c) = (0, 0);
        if keep == 0 {
            f.clus = 0;
            f.whole = 0;
        }
        if f.at[0] != 0 {
            self.flush_tables()?;
            self.touch(f, None)?;
            f.dirty = 0;
        }
        if keep != 0 && !whole {
            self.table_set(last, END)?;
        }
        self.release(rest, whole, had - keep)
    }

    fn sync(&mut self, f: &mut File) -> R<()> {
        self.flush_run()?;
        self.flush_tables()?;
        if f.dirty != 0 && f.at[0] != 0 {
            let told = self.touch(f, None);
            self.lost |= told.is_err();
            told?;
        }
        f.dirty = 0;
        Ok(())
    }

    // --- plugged in -----------------------------------------------------

    /// Reads what stands at 'lba' of 'disk'. None = no exFAT, or none
    /// that can be made sense of.
    fn mount(&mut self, disk: c_int, lba: u32) -> R<()> {
        let memory = self.memory.take();
        *self = Volume { memory, disk, lba, turn: kernel::disk_turn(disk), ..NO_VOLUME };
        self.end = lba.checked_add(1).ok_or(IO)?;
        let mut boot = [0; 128];
        boot.copy_from_slice(&self.sector(lba)?[..128]);
        if boot[..11] != *b"\xEB\x76\x90EXFAT   " || boot[11..64].iter().any(|b| *b != 0) {
            return Err(IO);
        }

        // A sector here is what the volume's maker called one, which on a
        // disk of 512-byte sectors may still be 4096 of them
        let (sector_shift, cluster_shift) = (boot[108], boot[109]);
        if !(9..=12).contains(&sector_shift) || cluster_shift > 25 - sector_shift
            || boot[110] != 1 || boot[105] != 1
        {
            return Err(IO);
        }
        let scale = 1u64 << (sector_shift - 9);
        let long = |at| get64(&boot, at).checked_mul(scale).ok_or(IO);
        let length = long(72)?;
        let table = u64::from(get32(&boot, 80)) * scale;
        let table_len = u64::from(get32(&boot, 84)) * scale;
        let heap = u64::from(get32(&boot, 88)) * scale;
        let clusters = get32(&boot, 92);
        let per_cluster = 1u32 << (cluster_shift + sector_shift - 9);
        let used = u64::from(clusters) * u64::from(per_cluster) + heap;
        let all = u64::from(lba).checked_add(length).ok_or(IO)?;
        if clusters == 0 || clusters > 0xFFFF_FFF5 || used > length || all > u64::from(u32::MAX)
            || table < 12 * scale || table + table_len > heap
            || (u64::from(clusters) + 2) * 4 > table_len * SECTOR as u64
        {
            return Err(IO);
        }

        // The first eleven sectors and their checksum, all but the three
        // bytes that change while it is used
        let eleven = 11 * SECTOR * scale as usize;
        let Some(m) = self.memory.as_deref_mut() else { return Err(IO) };
        let start = &mut m.seen[..eleven + SECTOR];
        kernel::disk_read(disk, lba, start).map_err(|_| IO)?;
        let sum = sum32(sum32(sum32(0, &start[..106]), &start[108..112]), &start[113..eleven]);
        if sum != get32(start, eleven) {
            return Err(IO);
        }

        self.end = all as u32;
        self.table = lba + table as u32;
        self.heap = lba + heap as u32;
        self.clusters = clusters;
        self.per_cluster = per_cluster;
        self.root = get32(&boot, 96);
        self.serial = get32(&boot, 100);
        self.was_dirty = boot[106] & 2 != 0;
        self.hint = 2;

        // The root directory is a chain with no length written anywhere
        let mut c = self.root;
        let most = (DIR_MAX / u64::from(self.cluster_bytes())) as u32;
        if !self.on_volume(c) {
            return Err(IO);
        }
        self.root_have = 1;
        while let Some(next) = self.table_next(c)? {
            if self.root_have == most {
                return Err(IO);
            }
            self.root_have += 1;
            c = next;
        }
        self.furnish()?;
        self.there = true;
        Ok(())
    }

    /// What the root directory says of the volume itself: where its
    /// bitmap is, its capital letters, its name
    fn furnish(&mut self) -> R<()> {
        let mut dir = Entry { root: 1, ..NO_ENTRY };
        dir.clus = self.root;
        let mut d = self.open(&dir)?;
        let (mut bitmap, mut capitals) = (None, None);
        for i in 0..self.entries_of(&d) {
            let (lba, off) = self.entry_at(&mut d, i)?;
            let mut e = [0; ENTRY];
            e.copy_from_slice(&self.sector(lba)?[off..off + ENTRY]);
            let (clus, size) = (get32(&e, 20), get64(&e, 24));
            match e[0] {
                0 => break,
                BITMAP if bitmap.is_none() => bitmap = Some((clus, size)),
                CAPITALS if capitals.is_none() => capitals = Some((clus, size, get32(&e, 4))),
                LABEL => {
                    let n = usize::from(e[1]).min(11);
                    let mut units = [0; 11];
                    for (k, u) in units[..n].iter_mut().enumerate() {
                        *u = match get16(&e, 2 + k * 2) {
                            0..=0x1F | 0x2F | 0x5C | 0x7F => u16::from(b'_'),
                            u => u,
                        };
                    }
                    text_of(&units[..n], &mut self.label);
                }
                _ => {}
            }
        }

        let (clus, size) = bitmap.ok_or(IO)?;
        if size < u64::from(self.clusters).div_ceil(8) || size > self.heap_bytes() {
            return Err(IO);
        }
        let need = u64::from(self.clusters).div_ceil(8);
        let mut f = File { clus, have: self.clusters_of(need), ..File::default() };
        self.bitmap = clus;
        self.bitmap_whole = true;
        for i in 0..f.have {
            self.bitmap_whole &= self.cluster(&mut f, i)?.wrapping_sub(clus) == i;
        }

        let (clus, size, sum) = capitals.ok_or(IO)?;
        if size == 0 || size > 131072 || size % 2 != 0 || size > self.heap_bytes() {
            return Err(IO);
        }
        let mut f = File { clus, size, valid: size, have: self.clusters_of(size), ..File::default() };
        // Runs of characters that are their own capitals are written as
        // 0xFFFF and how many there are of them
        let (mut found, mut to, mut skip) = (0, 0usize, false);
        let mut piece = [0; SECTOR];
        let mut at = 0;
        while at < size {
            let n = self.read(&mut f, at, &mut piece)?;
            if n == 0 {
                return Err(IO);
            }
            found = sum32(found, &piece[..n]);
            let Some(m) = self.memory.as_deref_mut() else { return Err(IO) };
            for pair in piece[..n].chunks_exact(2) {
                let u = get16(pair, 0);
                if skip {
                    let upto = (to + usize::from(u)).min(m.capital.len());
                    while to < upto {
                        m.capital[to] = to as u16;
                        to += 1;
                    }
                    skip = false;
                } else if u == 0xFFFF && to < 0xFFFF {
                    skip = true;
                } else if let Some(c) = m.capital.get_mut(to) {
                    *c = u;
                    to += 1;
                }
            }
            at += n as u64;
        }
        if found != sum {
            return Err(IO);
        }
        let Some(m) = self.memory.as_deref_mut() else { return Err(IO) };
        for (c, u) in m.capital.iter_mut().enumerate().skip(to) {
            *u = c as u16;
        }
        Ok(())
    }
}

const NO_ENTRY: Entry = Entry {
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

/// Entry number 'i' of a file's own set: its sector, and where in it
fn place(f: &File, i: usize) -> R<(u32, usize)> {
    let off = f.at_off as usize + i * ENTRY;
    match f.at.get(off / SECTOR) {
        // (sector 0 is a boot sector: here it means "none")
        None | Some(0) => Err(IO),
        Some(lba) => Ok((*lba, off % SECTOR)),
    }
}

fn stamp(raw: &mut [u8], at: usize, date: u16, clock: u16) {
    put16(raw, at, clock);
    put16(raw, at + 2, date);
}

/// A file's lengths and first cluster into its stream entry
fn fill_stream(s: &mut [u8], f: &File) {
    s[1] = CAN_ALLOCATE | if f.whole != 0 && f.size != 0 { WHOLE } else { 0 };
    put64(s, 8, f.valid);
    put32(s, 20, f.clus);
    put64(s, 24, f.size);
}

// --- for C --------------------------------------------------------------

struct Volumes {
    of: [Volume; VOLUMES],
    now: Option<usize>, // the one turned to
    clock: u64,
}

static VOLUME: KMutex<Volumes> =
    KMutex::new(c"exfat", Volumes { of: [NO_VOLUME; VOLUMES], now: None, clock: 0 });

/// Something done on the volume turned to
fn on<T>(what: impl FnOnce(&mut Volume) -> R<T>) -> R<T> {
    let mut all = VOLUME.lock();
    let now = all.now.ok_or(IO)?;
    what(&mut all.of[now])
}

fn said(r: R<()>) -> c_int {
    r.map_or_else(|e| -e, |_| 0)
}

fn count(r: R<usize>) -> c_int {
    r.map_or_else(|e| -e, |n| n as c_int)
}

#[no_mangle]
pub extern "C" fn exfat_turn_to(disk: c_int, lba: u32) -> c_int {
    let mut all = VOLUME.lock();
    let all = &mut *all;
    all.clock += 1;
    all.now = None;
    let mut to = 0;
    for (i, v) in all.of.iter_mut().enumerate() {
        if v.there && v.disk == disk && v.lba == lba && v.here().is_ok() {
            v.used = all.clock;
            all.now = Some(i);
            return 1;
        }
    }
    for (i, v) in all.of.iter().enumerate() {
        if !v.there || (all.of[to].there && v.used < all.of[to].used) {
            to = i;
            if !v.there {
                break;
            }
        }
    }
    let v = &mut all.of[to];
    if v.there {
        let _ = v.settle();
        v.there = false;
    }
    if v.memory.is_none() {
        v.memory = MEMORY[to].take();
    }
    if v.mount(disk, lba).is_err() {
        return 0;
    }
    v.used = all.clock;
    all.now = Some(to);
    1
}

#[no_mangle]
pub extern "C" fn exfat_let_go(disk: c_int, lba: u32, write: c_int) -> c_int {
    let mut all = VOLUME.lock();
    let mut lost = false;
    all.now = None;
    for v in &mut all.of {
        if v.there && v.disk == disk && v.lba == lba {
            if write != 0 {
                let _ = v.settle();
            }
            lost |= v.lost || v.run_n != 0 || v.block.iter().any(|b| b.dirty != 0);
            v.there = false;
        }
    }
    c_int::from(lost)
}

#[no_mangle]
pub extern "C" fn exfat_settle() -> c_int {
    said(on(|v| v.settle()))
}

#[no_mangle]
pub extern "C" fn exfat_serial() -> u32 {
    on(|v| Ok(v.serial)).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn exfat_bytes() -> u64 {
    on(|v| Ok(v.heap_bytes())).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn exfat_free_bytes() -> u64 {
    on(|v| Ok(u64::from(v.count_free()?) * u64::from(v.cluster_bytes()))).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn exfat_free_known() -> c_int {
    on(|v| Ok(c_int::from(v.free.is_some()))).unwrap_or(0)
}

/// # Safety
/// 'out' has room for 36 bytes
#[no_mangle]
pub unsafe extern "C" fn exfat_label(out: *mut [u8; 36]) {
    let label = on(|v| Ok(v.label)).unwrap_or([0; 36]);
    // SAFETY: the caller's promise
    unsafe { *out = label };
}

/// # Safety
/// The three point at one of each
#[no_mangle]
pub unsafe extern "C" fn exfat_next(dir: *const Entry, pos: *mut u32, out: *mut Entry) -> c_int {
    // SAFETY: the caller's promise
    let (dir, pos, out) = unsafe { (&*dir, &mut *pos, &mut *out) };
    let r = on(|v| {
        let mut set = Set::new();
        let mut d = v.open(dir)?;
        let found = v.next(&mut d, pos, &mut set)?;
        if found {
            v.describe(&set, out);
        }
        Ok(usize::from(found))
    });
    count(r)
}

/// # Safety
/// 'name' ends in a zero, and the others point at one of each
#[no_mangle]
pub unsafe extern "C" fn exfat_look(dir: *const Entry, name: *const c_char, out: *mut Entry) -> c_int {
    // SAFETY: the caller's promise
    let (dir, name, out) = unsafe { (&*dir, CStr::from_ptr(name), &mut *out) };
    let r = on(|v| {
        let mut set = Set::new();
        let mut d = v.open(dir)?;
        let found = v.find(&mut d, name.to_bytes(), &mut set)?;
        if found {
            v.describe(&set, out);
        }
        Ok(usize::from(found))
    });
    count(r)
}

/// # Safety
/// 'dir' points at an entry
#[no_mangle]
pub unsafe extern "C" fn exfat_empty(dir: *const Entry) -> c_int {
    // SAFETY: the caller's promise
    let dir = unsafe { &*dir };
    // (what cannot be read, or is there and cannot be understood, is not
    // nothing: the directory stays)
    let r = on(|v| {
        let mut d = v.open(dir)?;
        for i in 0..v.entries_of(&d) {
            match v.kind_at(&mut d, i)? {
                0 => break,
                0x80..=0x9F => return Ok(false),
                _ => {}
            }
        }
        Ok(true)
    });
    c_int::from(r == Ok(true))
}

/// # Safety
/// 'name' ends in a zero, and the others point at one of each
#[no_mangle]
pub unsafe extern "C" fn exfat_make(
    dir: *const Entry,
    name: *const c_char,
    is_dir: c_int,
    out: *mut Entry,
) -> c_int {
    // SAFETY: the caller's promise
    let (dir, name, out) = unsafe { (&*dir, CStr::from_ptr(name), &mut *out) };
    said(on(|v| v.make(dir, name.to_bytes(), is_dir != 0, out)))
}

/// # Safety
/// 'e' points at an entry
#[no_mangle]
pub unsafe extern "C" fn exfat_take(e: *const Entry) -> c_int {
    // SAFETY: the caller's promise
    let e = unsafe { &*e };
    said(on(|v| v.take(e)))
}

/// # Safety
/// 'name' ends in a zero, and the others point at one of each
#[no_mangle]
pub unsafe extern "C" fn exfat_move(
    e: *const Entry,
    to: *const Entry,
    name: *const c_char,
    out: *mut Entry,
) -> c_int {
    // SAFETY: the caller's promise
    let (e, to, name, out) = unsafe { (&*e, &*to, CStr::from_ptr(name), &mut *out) };
    said(on(|v| v.rename(e, to, name.to_bytes(), out)))
}

/// # Safety
/// Both point at one of each
#[no_mangle]
pub unsafe extern "C" fn exfat_file_of(e: *const Entry, f: *mut File) {
    // SAFETY: the caller's promise
    let (e, f) = unsafe { (&*e, &mut *f) };
    let have = on(|v| Ok(if e.clus == 0 { 0 } else { v.clusters_of(e.size) })).unwrap_or(0);
    *f = File {
        size: e.size,
        valid: e.valid,
        at: e.at,
        at_off: e.at_off,
        clus: e.clus,
        have,
        whole: u32::from(e.whole),
        ..File::default()
    };
}

/// # Safety
/// 'f' points at a file, and 'buf' has room for 'len' bytes
#[no_mangle]
pub unsafe extern "C" fn exfat_read(f: *mut File, off: u64, buf: *mut c_void, len: u32) -> c_int {
    let len = len.min(c_int::MAX as u32) as usize;
    // SAFETY: the caller's promise
    let (f, to) = unsafe { (&mut *f, core::slice::from_raw_parts_mut(buf.cast::<u8>(), len)) };
    count(on(|v| v.read(f, off, to)))
}

/// # Safety
/// 'f' points at a file, and 'buf' holds 'len' bytes
#[no_mangle]
pub unsafe extern "C" fn exfat_write(f: *mut File, off: u64, buf: *const c_void, len: u32) -> c_int {
    let len = len.min(c_int::MAX as u32) as usize;
    // SAFETY: the caller's promise
    let (f, from) = unsafe { (&mut *f, core::slice::from_raw_parts(buf.cast::<u8>(), len)) };
    count(on(|v| v.write(f, off, from)))
}

/// # Safety
/// 'f' points at a file
#[no_mangle]
pub unsafe extern "C" fn exfat_size(f: *mut File, size: u64) -> c_int {
    // SAFETY: the caller's promise
    let f = unsafe { &mut *f };
    said(on(|v| v.resize(f, size)))
}

/// # Safety
/// 'f' points at a file
#[no_mangle]
pub unsafe extern "C" fn exfat_sync(f: *mut File) -> c_int {
    // SAFETY: the caller's promise
    let f = unsafe { &mut *f };
    said(on(|v| v.sync(f)))
}

/// # Safety
/// 'f' points at a file
#[no_mangle]
pub unsafe extern "C" fn exfat_set_time(f: *const File, date: u16, time: u16, cs: u8) -> c_int {
    // SAFETY: the caller's promise
    let f = unsafe { &*f };
    said(on(|v| {
        if f.at[0] == 0 {
            return Err(NOT_THERE);
        }
        v.begin()?;
        v.touch(f, Some((date, time, cs)))
    }))
}

/// Gives back the clusters of a file whose entry is gone
///
/// # Safety
/// 'f' points at a file
#[no_mangle]
pub unsafe extern "C" fn exfat_free(f: *mut File) {
    // SAFETY: the caller's promise
    let f = unsafe { &mut *f };
    let _ = on(|v| {
        // (some of what waits may be bound for there)
        let _ = v.flush_run();
        if f.clus != 0 {
            v.begin()?;
            v.release(f.clus, f.whole != 0, f.have)?;
        }
        v.flush_tables()
    });
    *f = File::default();
}
