//! NTFS, read and never written: the disk a Windows computer keeps
//! itself on, and many a large stick.
//!
//! Microsoft never published the format; what is here follows what has
//! been known of it for twenty years from others' reading of it, and is
//! compared with two of them (ntfs-3g and The Sleuth Kit) by
//! scripts/fuzz_parsers.py. The shape of it:
//!
//!  * everything is a file, the volume's own books too. A file is a
//!    record of a kilobyte in the MFT - which is file number 0 - and is
//!    known by the record's number;
//!  * a record holds attributes: the times, the name, the contents. A
//!    small one lies in the record itself ("resident"); of a large one
//!    the record has the runs of clusters it is in, as differences from
//!    one to the next in as few bytes as they fit. A run may be nowhere:
//!    a hole, which reads as zeros;
//!  * a file with more attributes than fit in a record goes on in others,
//!    and has a list of which part is where;
//!  * a directory is a tree of names, sorted by their capitals, which
//!    are told by a table on the volume. Looking a name up reads a block
//!    or two of a directory of ten thousand;
//!  * records and blocks of a directory end each sector with a number
//!    that has to be the same in all of them: one written by halves is
//!    recognized. What belongs there is kept at the front;
//!  * a file has two lengths, as in exFAT: how long it is, and how much
//!    of it was ever written;
//!  * one that is compressed is so by sixteen clusters at a time, each
//!    in as few clusters as it took, with a hole after them.
//!
//! What a file holds that cannot be had from its clusters alone is
//! refused, never passed off as something else: one that is encrypted;
//! one of Windows' own that it compacted by a way of its own (its
//! contents would read as zeros); one that is in somebody's cloud and
//! was not brought here.
//!
//! Writing would take the journal ($LogFile), the free space, the tree
//! and the list of changes all being kept right, on what is usually the
//! only disk of somebody's computer. It is not here on purpose, and
//! kernel/media.c refuses it before it gets this far.
//!
//! As with exFAT, every number read from the volume is checked where it
//! is read, and kernel/media.c is the only caller, under FAT's lock.

use core::cmp::Ordering;
use core::ffi::{c_char, c_int, c_void, CStr};

use crate::kernel::{self, KMutex, Pages};
use crate::medfs::{
    get16, get32, get64, plain, text_of, units_of, Entry, File, IO, NO_ENTRY, R, SECTOR, UNITS_MAX,
};

const REFUSED: c_int = 13; // FS_EACCES
const NOT_A_DIR: c_int = 20; // FS_ENOTDIR
const UNKNOWN_WAY: c_int = 38; // FS_ENOSYS

// --- what is where on every volume --------------------------------------

const MFT: u32 = 0;
const VOLUME_FILE: u32 = 3;
const ROOT: u32 = 5;
const BITMAP_FILE: u32 = 6;
const CAPITALS: u32 = 10;
/// The first numbers are the volume's own files, which it lists in its
/// root directory like any others
const FIRST_FILE: u64 = 24;

// Kinds of attribute
const STANDARD: u32 = 0x10;
const LIST: u32 = 0x20;
const LABEL: u32 = 0x60;
const CONTENTS: u32 = 0x80;
const INDEX_ROOT: u32 = 0x90;
const INDEX_BLOCKS: u32 = 0xA0;
const INDEX_USED: u32 = 0xB0;
const REPARSE: u32 = 0xC0;

/// "$I30", the name of the three attributes that make a directory
const INDEX_NAME: [u8; 8] = *b"$\0I\x003\x000\0";

// An attribute's flags
const COMPRESSED: u16 = 0x00FF;
const ENCRYPTED: u16 = 0x4000;
const SPARSE: u16 = 0x8000;

// A file's: that its contents are somewhere else, and here only a sign
// of them
const OFFLINE: u32 = 0x1000;
const FETCHED_WHEN_READ: u32 = 0x40_0000;

/// What lies behind a file that is a sign ("reparse point") of another
/// kind: files Windows compacted, and those a server found to be the
/// same as others
const COMPACTED: u32 = 0x8000_0017;
const THE_SAME: u32 = 0x8000_0013;

/// Bits of a reference to a file that are its number; the rest say which
/// file that number was, for when it is given to another
const NUMBER: u64 = 0xFFFF_FFFF_FFFF;

// --- memory -------------------------------------------------------------

const RUN: usize = 128; // sectors
const BLOCKS: usize = 32;
const BLOCK_SECTORS: u32 = 8;
/// Records and blocks of directories, put right
const HELD: usize = 16;
const HELD_BYTES: usize = 4096;
/// The most a compressed file is unpacked by
const UNIT: usize = 65536;
/// Runs of the MFT. A volume that was full for years has some hundreds.
const MFT_RUNS: usize = 4096;

/// The large pieces of memory
struct Memory {
    /// Contents read ahead
    seen: Pages<u8, { RUN * SECTOR }>,
    /// A compressed unit as it is on the disk, and as it was
    packed: Pages<u8, UNIT>,
    unpacked: Pages<u8, UNIT>,
    /// Sectors of everything else
    blocks: Pages<[u8; BLOCK_SECTORS as usize * SECTOR], BLOCKS>,
    held: Pages<[u8; HELD_BYTES], HELD>,
    /// Every character's capital, off the volume
    capital: Pages<u16, 65536>,
    /// Where the MFT is
    mft: Pages<Run, MFT_RUNS>,
}

impl Memory {
    fn new() -> Option<Memory> {
        Some(Memory {
            seen: Pages::new(&0)?,
            packed: Pages::new(&0)?,
            unpacked: Pages::new(&0)?,
            blocks: Pages::new(&[0; BLOCK_SECTORS as usize * SECTOR])?,
            held: Pages::new(&[0; HELD_BYTES])?,
            capital: Pages::new(&0)?,
            mft: Pages::new(&NO_RUN)?,
        })
    }
}

/// Clusters 'vcn'.. of a file, 'n' of them, are clusters 'lcn'.. of the
/// volume
#[derive(Clone, Copy)]
struct Run {
    vcn: u64,
    lcn: u32,
    n: u32,
}

const NO_RUN: Run = Run { vcn: 0, lcn: 0, n: 0 };
/// The 'lcn' of a run that is nowhere
const HOLE: u32 = u32::MAX;

/// Which sectors a piece of 'blocks' or 'held' has
#[derive(Clone, Copy)]
struct Kept {
    lba: u32,
    n: u32,
    used: u64, // when it was last; 0 = it has none
}

/// Some bytes of a piece of 'held'
#[derive(Clone, Copy)]
struct Spot {
    slot: usize,
    from: usize,
    end: usize,
}

const NOTHING: Kept = Kept { lba: 0, n: 0, used: 0 };

/// The place of one of them in the list: where 'lba' is, or else where
/// to put it
fn place_for(kept: &[Kept], lba: u32) -> (usize, bool) {
    let mut to = 0;
    for (i, k) in kept.iter().enumerate() {
        if k.used != 0 && k.lba == lba {
            return (i, true);
        }
        if k.used < kept[to].used {
            to = i;
        }
    }
    (to, false)
}

/// The last two bytes of each sector are one number in all of them, or
/// some of them are older than the others; what belongs there is in a
/// list after it
fn put_right(b: &mut [u8]) -> R<()> {
    let (at, n) = (usize::from(get16(b, 4)), usize::from(get16(b, 6)));
    let sectors = b.len() / SECTOR;
    if n != sectors + 1 || at + 2 * n > SECTOR - 2 {
        return Err(IO);
    }
    let same = get16(b, at);
    for k in 0..sectors {
        let tail = (k + 1) * SECTOR - 2;
        if get16(b, tail) != same {
            return Err(IO);
        }
        b.copy_within(at + 2 + 2 * k..at + 4 + 2 * k, tail);
    }
    Ok(())
}

// --- records ------------------------------------------------------------

/// One attribute of a record: its own bytes, and where in the record
/// they are
#[derive(Clone, Copy)]
struct Attribute<'a> {
    kind: u32,
    at: usize,
    raw: &'a [u8],
}

struct Attributes<'a> {
    record: &'a [u8],
    at: usize,
}

fn attributes(record: &[u8]) -> Attributes<'_> {
    Attributes { record, at: usize::from(get16(record, 20)) }
}

impl<'a> Iterator for Attributes<'a> {
    type Item = Attribute<'a>;

    /// (the last is followed by one of kind 0xFFFFFFFF, or by nothing
    /// that could be one)
    fn next(&mut self) -> Option<Attribute<'a>> {
        let rest = self.record.get(self.at..)?;
        if rest.len() < 24 {
            return None;
        }
        let (kind, len) = (get32(rest, 0), get32(rest, 4) as usize);
        if kind == u32::MAX || len < 24 || len % 8 != 0 || len > rest.len() {
            return None;
        }
        let a = Attribute { kind, at: self.at, raw: &rest[..len] };
        self.at += len;
        Some(a)
    }
}

impl<'a> Attribute<'a> {
    fn resident(&self) -> bool {
        self.raw[8] == 0
    }

    /// Is it the one of its kind without a name, or, 'indexes', the one
    /// that belongs to a directory's tree?
    fn is(&self, kind: u32, indexes: bool) -> bool {
        let (len, at) = (usize::from(self.raw[9]) * 2, usize::from(get16(self.raw, 10)));
        self.kind == kind
            && if indexes { self.raw.get(at..at + len) == Some(&INDEX_NAME[..]) } else { len == 0 }
    }

    /// A resident one's value: where in the record, and how long
    fn value(&self) -> R<(usize, usize)> {
        let (len, at) = (get32(self.raw, 16) as usize, usize::from(get16(self.raw, 20)));
        if !self.resident() || at > self.raw.len() || len > self.raw.len() - at {
            return Err(IO);
        }
        Ok((self.at + at, len))
    }

    /// The first cluster of the file this part of it is about
    fn first(&self) -> u64 {
        if self.resident() { 0 } else { get64(self.raw, 16) }
    }

    /// The runs of one that is not resident
    fn runs(&self) -> R<Runs<'a>> {
        if self.resident() || self.raw.len() < 64 {
            return Err(IO);
        }
        let raw = self.raw.get(usize::from(get16(self.raw, 32))..).ok_or(IO)?;
        Ok(Runs { raw, vcn: self.first(), lcn: 0 })
    }
}

/// Runs being read: each is a byte that says how long two numbers are,
/// then its length, then how far it is from the one before
struct Runs<'a> {
    raw: &'a [u8],
    vcn: u64,
    lcn: i64,
}

impl Runs<'_> {
    /// The next: how many clusters, and where, if anywhere; None at the
    /// end
    fn next(&mut self, clusters: u32) -> R<Option<(u64, u64, u32)>> {
        let head = *self.raw.first().ok_or(IO)?;
        if head == 0 {
            return Ok(None);
        }
        let (long, far) = (usize::from(head & 15), usize::from(head >> 4));
        if long == 0 || long > 8 || far > 8 || 1 + long + far > self.raw.len() {
            return Err(IO);
        }
        let number = |bytes: &[u8]| {
            let filler = if bytes.last().is_some_and(|b| b & 0x80 != 0) { 0xFF } else { 0 };
            let mut all = [filler; 8];
            all[..bytes.len()].copy_from_slice(bytes);
            i64::from_le_bytes(all)
        };
        let n = u64::try_from(number(&self.raw[1..1 + long])).map_err(|_| IO)?;
        let vcn = self.vcn;
        self.vcn = vcn.checked_add(n).ok_or(IO)?;
        let mut lcn = HOLE;
        if far != 0 {
            let step = number(&self.raw[1 + long..1 + long + far]);
            self.lcn = self.lcn.checked_add(step).ok_or(IO)?;
            let start = u32::try_from(self.lcn).map_err(|_| IO)?;
            if u64::from(start) + n > u64::from(clusters) {
                return Err(IO);
            }
            lcn = start;
        }
        self.raw = &self.raw[1 + long + far..];
        if n == 0 {
            return Err(IO);
        }
        Ok(Some((vcn, n, lcn)))
    }
}

/// An attribute's bytes, wherever they are
#[derive(Clone, Copy)]
struct Stream {
    base: u32, // the file's own record
    kind: u32,
    indexes: bool,
    /// The record that has it whole, and where
    resident: Option<(u32, u32)>,
    listed: bool, // its runs may be in other records too
    size: u64,
    valid: u64,
    allocated: u64, // whole clusters, holes and all
    flags: u16,
    unit: u8, // compressed by 1 << unit clusters
    run: Run, // looked at last
}

const NO_STREAM: Stream = Stream {
    base: 0,
    kind: CONTENTS,
    indexes: false,
    resident: Some((0, 0)),
    listed: false,
    size: 0,
    valid: 0,
    allocated: 0,
    flags: 0,
    unit: 0,
    run: NO_RUN,
};

// --- directories --------------------------------------------------------

/// A directory open to be read
#[derive(Clone, Copy)]
struct Dir {
    root: Stream,
    blocks: Option<Stream>,
    used: Option<Stream>,
    block: u32, // bytes in one
    step: u32,  // and in what the tree counts them by
}

/// One entry of a node of the tree, its numbers checked
struct Item<'a> {
    raw: &'a [u8],
    key: &'a [u8],
    last: bool,
    below: Option<u64>,
}

/// The least a name takes: what comes before its letters
const KEY: usize = 66;

impl<'a> Item<'a> {
    /// The one at 'at' in a node, whose entries end at 'end'
    fn at(node: &'a [u8], at: usize, end: usize) -> R<Item<'a>> {
        let raw = node.get(at..end).ok_or(IO)?;
        if raw.len() < 16 {
            return Err(IO);
        }
        let (len, key, flags) = (usize::from(get16(raw, 8)), usize::from(get16(raw, 10)), get16(raw, 12));
        let (deeper, last) = (flags & 1 != 0, flags & 2 != 0);
        let room = len.checked_sub(16 + if deeper { 8 } else { 0 }).ok_or(IO)?;
        if len > raw.len() || len % 8 != 0 {
            return Err(IO);
        }
        let raw = &raw[..len];
        let key = if last { &raw[16..16] } else { raw.get(16..16 + key).ok_or(IO)? };
        if !last && (key.len() > room || key.len() < KEY || key.len() < KEY + usize::from(key[64]) * 2
            || key[64] == 0)
        {
            return Err(IO);
        }
        Ok(Item { raw, key, last, below: deeper.then(|| get64(raw, len - 8)) })
    }

    fn reference(&self) -> u64 {
        get64(self.raw, 0)
    }

    /// Whether it is somebody's: not the volume's own, and not the name
    /// of eight letters and three that DOS was given for a file which
    /// has its real one next to it
    fn shown(&self) -> bool {
        self.key[65] != 2 && self.reference() & NUMBER >= FIRST_FILE
    }

    fn letters(&self) -> usize {
        usize::from(self.key[64])
    }

    fn letter(&self, i: usize) -> u16 {
        get16(self.key, KEY + i * 2)
    }

    /// What the directory says of it. The lengths and the time are a
    /// copy, which Windows brings up to date when it gets to it, and
    /// lists files by all the same.
    fn describe(&self, out: &mut Entry) -> R<()> {
        let mut units = [0; UNITS_MAX];
        let n = self.letters();
        for (i, u) in units[..n].iter_mut().enumerate() {
            *u = self.letter(i);
        }
        plain(&mut units[..n]);
        *out = NO_ENTRY;
        text_of(&units[..n], &mut out.name);
        out.at[0] = u32::try_from(self.reference() & NUMBER).map_err(|_| IO)?;
        out.at[1] = (self.reference() >> 48) as u32;
        let flags = get32(self.key, 56);
        out.is_dir = u8::from(flags & 0x1000_0000 != 0);
        out.read_only = 1;
        if out.is_dir == 0 {
            out.size = get64(self.key, 48);
            out.valid = out.size;
        }
        (out.date, out.time, out.cs) = stamp(get64(self.key, 16));
        Ok(())
    }
}

/// Where a node's entries begin and end
fn entries(node: &[u8]) -> R<(usize, usize)> {
    if node.len() < 16 {
        return Err(IO);
    }
    let (from, end) = (get32(node, 0) as usize, get32(node, 4) as usize);
    if from < 16 || from % 8 != 0 || from > end || end > node.len() {
        return Err(IO);
    }
    Ok((from, end))
}

/// Tenths of microseconds since 1601, in Greenwich, as FAT would write
/// it. (The system has no time zone to tell it by.) What FAT cannot
/// write is no time at all.
fn stamp(t: u64) -> (u16, u16, u8) {
    let (days, rest) = (t / 864_000_000_000, t % 864_000_000_000);
    let (cs, s) = (rest / 100_000 % 200, rest / 10_000_000);
    // Days since the first of March of the year 0, and so on down
    let z = days + 584_694;
    let (era, doe) = (z / 146_097, z % 146_097);
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + u64::from(m <= 2);
    if !(1980..=2107).contains(&y) {
        return (0, 0, 0);
    }
    (
        ((y - 1980) << 9 | m << 5 | d) as u16,
        (s / 3600 << 11 | s / 60 % 60 << 5 | s % 60 / 2) as u16,
        cs as u8,
    )
}

// --- compressed contents (LZNT1) ----------------------------------------

const PIECE: usize = 4096;

/// A unit: pieces of 4096 bytes, each with two bytes before it that say
/// how long it became and whether it is packed at all. What is missing
/// at the end is zeros.
fn unpack(mut from: &[u8], to: &mut [u8]) -> R<()> {
    for piece in to.chunks_mut(PIECE) {
        let mut n = 0;
        let head = if from.len() < 2 { 0 } else { get16(from, 0) };
        if head == 0 {
            from = &[];
        } else {
            let len = 2 + usize::from(head & 0xFFF) + 1;
            let body = from.get(2..len).ok_or(IO)?;
            from = &from[len..];
            if head & 0x8000 != 0 {
                n = unpack_piece(body, piece)?;
            } else {
                n = body.len().min(piece.len());
                piece[..n].copy_from_slice(&body[..n]);
            }
        }
        piece[n..].fill(0);
    }
    Ok(())
}

/// Bytes, and references to those before them: which of the two the next
/// eight are is said by the bits of a byte before them. A reference is
/// sixteen bits, of which so many are the distance as the piece is long
/// by then, and the others the length.
fn unpack_piece(from: &[u8], to: &mut [u8]) -> R<usize> {
    let (mut i, mut n) = (0, 0);
    while i < from.len() {
        let which = from[i];
        i += 1;
        for bit in 0..8 {
            if i == from.len() {
                break;
            }
            if which & 1 << bit == 0 {
                *to.get_mut(n).ok_or(IO)? = from[i];
                n += 1;
                i += 1;
                continue;
            }
            if i + 2 > from.len() || n == 0 {
                return Err(IO);
            }
            let two = usize::from(get16(from, i));
            i += 2;
            let short = 16 - (usize::BITS - (n - 1).leading_zeros()).max(4);
            let back = (two >> short) + 1;
            let len = (two & ((1 << short) - 1)) + 3;
            if back > n || len > to.len() - n {
                return Err(IO);
            }
            for _ in 0..len {
                to[n] = to[n - back];
                n += 1;
            }
        }
    }
    Ok(n)
}

// --- a volume -----------------------------------------------------------

struct Volume {
    memory: Option<Memory>, // from the first volume on
    there: bool,
    disk: c_int,
    turn: u32, // the disk's (blk_turn): this medium and no other
    lba: u32,  // the partition's first sector,
    end: u32,  // and the one after its last
    serial: u32,
    per_cluster: u32, // sectors
    clusters: u32,
    record: u32, // bytes
    records: u32,
    mft_runs: usize,
    free: Option<u32>,
    label: [u8; 36],
    clock: u64,
    block: [Kept; BLOCKS],
    held: [Kept; HELD],
    seen_lba: u32,
    seen_n: u32,
    /// The file read last, and the directory
    file: Option<([u32; 2], Stream)>,
    dir: Option<([u32; 2], Dir)>,
    /// Which unit of which file 'unpacked' has
    unpacked: Option<([u32; 2], u64)>,
}

const NO_VOLUME: Volume = Volume {
    memory: None,
    there: false,
    disk: -1,
    turn: 0,
    lba: 0,
    end: 0,
    serial: 0,
    per_cluster: 1,
    clusters: 0,
    record: 1024,
    records: 0,
    mft_runs: 0,
    free: None,
    label: [0; 36],
    clock: 0,
    block: [NOTHING; BLOCKS],
    held: [NOTHING; HELD],
    seen_lba: 0,
    seen_n: 0,
    file: None,
    dir: None,
    unpacked: None,
};

impl Volume {
    fn cluster_bytes(&self) -> u32 {
        self.per_cluster * SECTOR as u32
    }

    /// The first sector of a cluster that is on the volume
    fn sector_of(&self, lcn: u32) -> u32 {
        self.lba + lcn * self.per_cluster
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

    /// One sector of the volume's books, with those around it
    fn sector(&mut self, lba: u32) -> R<&[u8]> {
        if lba < self.lba || lba >= self.end {
            return Err(IO);
        }
        let (base, s) = (lba - lba % BLOCK_SECTORS, (lba % BLOCK_SECTORS) as usize);
        self.clock += 1;
        let (i, there) = place_for(&self.block, base);
        // (after a bad sector there may be fewer of them)
        if !there || s as u32 >= self.block[i].n {
            self.here()?;
            self.block[i] = NOTHING;
            let Some(m) = self.memory.as_mut() else { return Err(IO) };
            let mut n = BLOCK_SECTORS.min(self.end - base);
            if kernel::disk_read(self.disk, base, &mut m.blocks[i][..n as usize * SECTOR]).is_err() {
                n = s as u32 + 1;
                for k in 0..=s {
                    let to = &mut m.blocks[i][k * SECTOR..(k + 1) * SECTOR];
                    let r = kernel::disk_read(self.disk, base + k as u32, to);
                    if k == s {
                        r.map_err(|_| IO)?;
                    }
                }
            }
            self.block[i] = Kept { lba: base, n, used: self.clock };
        }
        self.block[i].used = self.clock;
        let Some(m) = &self.memory else { return Err(IO) };
        Ok(&m.blocks[i][s * SECTOR..(s + 1) * SECTOR])
    }

    /// A record, or a block of a directory, whose sectors are these: put
    /// together and put right
    fn fixed(&mut self, at: &[u32], magic: &[u8; 4]) -> R<usize> {
        let bytes = at.len() * SECTOR;
        let first = *at.first().ok_or(IO)?;
        self.clock += 1;
        let (i, there) = place_for(&self.held, first);
        if !there || self.held[i].n as usize != at.len() {
            self.held[i] = NOTHING;
            for (k, lba) in at.iter().enumerate() {
                let mut one = [0; SECTOR];
                one.copy_from_slice(self.sector(*lba)?);
                let Some(m) = self.memory.as_mut() else { return Err(IO) };
                m.held[i][k * SECTOR..(k + 1) * SECTOR].copy_from_slice(&one);
            }
            let Some(m) = self.memory.as_mut() else { return Err(IO) };
            put_right(&mut m.held[i][..bytes])?;
            self.held[i] = Kept { lba: first, n: at.len() as u32, used: self.clock };
        }
        self.held[i].used = self.clock;
        let Some(m) = &self.memory else { return Err(IO) };
        if m.held[i][..4] != *magic { Err(IO) } else { Ok(i) }
    }

    fn at(&self, s: Spot) -> R<&[u8]> {
        self.memory.as_ref().and_then(|m| m.held[s.slot].get(s.from..s.end)).ok_or(IO)
    }

    // --- files' records -------------------------------------------------

    /// File number 'n''s record, as far as it is used
    fn record(&mut self, n: u32) -> R<&[u8]> {
        let s = self.record_spot(n)?;
        self.at(s)
    }

    fn record_spot(&mut self, n: u32) -> R<Spot> {
        if n >= self.records {
            return Err(IO);
        }
        let per_record = self.record / SECTOR as u32;
        let mut at = [0; HELD_BYTES / SECTOR];
        for (k, lba) in at[..per_record as usize].iter_mut().enumerate() {
            let s = u64::from(n) * u64::from(per_record) + k as u64;
            let (vcn, inside) = (s / u64::from(self.per_cluster), (s % u64::from(self.per_cluster)) as u32);
            let Some(m) = &self.memory else { return Err(IO) };
            let runs = &m.mft[..self.mft_runs];
            let i = runs.partition_point(|r| r.vcn <= vcn);
            let r = runs[..i].last().ok_or(IO)?;
            if vcn - r.vcn >= u64::from(r.n) || r.lcn == HOLE {
                return Err(IO);
            }
            *lba = self.sector_of(r.lcn + (vcn - r.vcn) as u32) + inside;
        }
        let slot = self.fixed(&at[..per_record as usize], b"FILE")?;
        let r = self.at(Spot { slot, from: 0, end: self.record as usize })?;
        let used = get32(r, 24) as usize;
        // (in use, and its attributes inside)
        if get16(r, 22) & 1 == 0 || used > r.len() || used < 48 || usize::from(get16(r, 20)) > used {
            return Err(IO);
        }
        Ok(Spot { slot, from: 0, end: used })
    }

    /// The record of the file an entry named: a directory's reference is
    /// to that file, not to whichever has the number now
    fn record_of(&mut self, at: [u32; 2]) -> R<&[u8]> {
        let r = self.record(at[0])?;
        if at[1] != 0 && u32::from(get16(r, 16)) != at[1] || get64(r, 32) != 0 {
            return Err(IO);
        }
        Ok(r)
    }

    /// A record that is 'base''s own, or one it goes on in
    fn part(&mut self, base: u32, n: u32) -> R<&[u8]> {
        let r = self.record(n)?;
        if n != base && get64(r, 32) & NUMBER != u64::from(base) {
            return Err(IO);
        }
        Ok(r)
    }

    /// What an attribute found in record 'n' says of itself. (One in
    /// several parts says it in the first of them.)
    fn stream(base: u32, n: u32, a: &Attribute, indexes: bool, listed: bool) -> R<Stream> {
        let mut s = Stream { base, kind: a.kind, indexes, listed, flags: get16(a.raw, 12), ..NO_STREAM };
        if a.resident() {
            let (at, len) = a.value()?;
            s.resident = Some((n, at as u32));
            s.size = len as u64;
            s.valid = s.size;
            return Ok(s);
        }
        a.runs()?;
        s.resident = None;
        s.size = get64(a.raw, 48);
        s.valid = get64(a.raw, 56).min(s.size);
        s.allocated = get64(a.raw, 40);
        s.unit = a.raw[34];
        // (its clusters have to reach the end, holes among them)
        if s.size > i64::MAX as u64 || s.size > s.allocated {
            return Err(IO);
        }
        Ok(s)
    }

    /// The file's list of which attribute is in which record, if it has
    /// more than one
    fn list_of(&mut self, base: u32) -> R<Option<Stream>> {
        let r = self.record(base)?;
        match attributes(r).find(|a| a.kind == LIST) {
            Some(a) => Volume::stream(base, base, &a, false, false).map(Some),
            None => Ok(None),
        }
    }

    /// By the list: which record has the part of an attribute that is
    /// about its cluster 'vcn', and with which cluster that part begins
    fn listed(&mut self, list: &mut Stream, kind: u32, indexes: bool, vcn: u64) -> R<Option<(u32, u64)>> {
        let (mut at, mut found) = (0, None);
        while at + 26 <= list.size {
            let mut e = [0; 34];
            let n = (list.size - at).min(34) as usize;
            self.pull(list, at, &mut e[..n])?;
            let len = usize::from(get16(&e, 4));
            if len < 26 {
                return Err(IO);
            }
            at += len as u64;
            let (letters, from) = (e[6], get64(&e, 8));
            let named = letters == 4 && e[7] == 26 && e[26..] == INDEX_NAME;
            if get32(&e, 0) == kind && (if indexes { named } else { letters == 0 }) && from <= vcn {
                found = Some((u32::try_from(get64(&e, 16) & NUMBER).map_err(|_| IO)?, from));
            }
        }
        Ok(found)
    }

    /// One attribute of a file
    fn find(&mut self, base: u32, kind: u32, indexes: bool) -> R<Option<Stream>> {
        let list = self.list_of(base)?;
        let (mut n, listed) = (base, list.is_some());
        if let Some(mut list) = list {
            match self.listed(&mut list, kind, indexes, 0)? {
                Some((at, _)) => n = at,
                None => return Ok(None),
            }
        }
        let r = self.part(base, n)?;
        match attributes(r).find(|a| a.is(kind, indexes) && a.first() == 0) {
            Some(a) => Volume::stream(base, n, &a, indexes, listed).map(Some),
            // (listed, and not where the list says)
            None if listed => Err(IO),
            None => Ok(None),
        }
    }

    /// Where cluster 'vcn' of an attribute is - HOLE is nowhere - and how
    /// many follow it there
    fn map(&mut self, s: &mut Stream, vcn: u64) -> R<(u32, u32)> {
        if vcn < s.run.vcn || vcn - s.run.vcn >= u64::from(s.run.n) {
            s.run = self.run_with(s, vcn)?;
        }
        let into = (vcn - s.run.vcn) as u32;
        let lcn = if s.run.lcn == HOLE { HOLE } else { s.run.lcn + into };
        Ok((lcn, s.run.n - into))
    }

    fn run_with(&mut self, s: &Stream, vcn: u64) -> R<Run> {
        let (mut n, mut first) = (s.base, 0);
        if s.listed {
            let mut list = self.list_of(s.base)?.ok_or(IO)?;
            (n, first) = self.listed(&mut list, s.kind, s.indexes, vcn)?.ok_or(IO)?;
        }
        let clusters = self.clusters;
        let r = self.part(s.base, n)?;
        let a = attributes(r).find(|a| a.is(s.kind, s.indexes) && a.first() == first).ok_or(IO)?;
        let mut runs = a.runs()?;
        while let Some((from, n, lcn)) = runs.next(clusters)? {
            if vcn - from.min(vcn) < n && from <= vcn {
                // (a hole may be longer than the disk)
                return Ok(match u32::try_from(n) {
                    Ok(n) => Run { vcn: from, lcn, n },
                    Err(_) => Run { vcn, lcn, n: (from + n - vcn).min(u64::from(u32::MAX)) as u32 },
                });
            }
        }
        Err(IO)
    }

    /// Bytes of one of the volume's own books, all of them
    fn pull(&mut self, s: &mut Stream, off: u64, out: &mut [u8]) -> R<()> {
        if off.checked_add(out.len() as u64).ok_or(IO)? > s.size {
            return Err(IO);
        }
        // (what is in the record itself is never compressed, whatever it
        // says: a folder says it for the files that will be put there)
        if let Some((n, at)) = s.resident {
            let from = at as usize + off as usize;
            let r = self.record(n)?;
            out.copy_from_slice(r.get(from..from + out.len()).ok_or(IO)?);
            return Ok(());
        }
        if s.flags & COMPRESSED != 0 {
            return Err(IO);
        }
        let bytes = u64::from(self.cluster_bytes());
        let mut got = 0;
        while got < out.len() {
            let at = off + got as u64;
            let inside = at as usize % SECTOR;
            let take = (SECTOR - inside).min(out.len() - got);
            let to = &mut out[got..got + take];
            got += take;
            let lcn = if at < s.valid { self.map(s, at / bytes)?.0 } else { HOLE };
            if lcn == HOLE {
                to.fill(0);
                continue;
            }
            let lba = self.sector_of(lcn) + (at % bytes) as u32 / SECTOR as u32;
            to.copy_from_slice(&self.sector(lba)?[inside..inside + take]);
        }
        Ok(())
    }

    // --- contents -------------------------------------------------------

    /// Has sector 'lba' in 'seen', and up to 'want' that follow it
    fn see(&mut self, lba: u32, want: u32) -> R<()> {
        if self.seen_n != 0 && lba >= self.seen_lba && lba - self.seen_lba < self.seen_n {
            return Ok(());
        }
        self.here()?;
        self.seen_n = 0;
        let want = want.clamp(1, RUN as u32);
        let Some(m) = self.memory.as_mut() else { return Err(IO) };
        self.seen_n = if kernel::disk_read(self.disk, lba, &mut m.seen[..want as usize * SECTOR]).is_ok() {
            want
        } else {
            // A bad sector further on is no reason to refuse this one
            kernel::disk_read(self.disk, lba, &mut m.seen[..SECTOR]).map_err(|_| IO)?;
            1
        };
        self.seen_lba = lba;
        Ok(())
    }

    /// Unit number 'u' of a compressed file, into 'unpacked'
    fn see_unit(&mut self, id: [u32; 2], s: &mut Stream, u: u64) -> R<()> {
        if self.unpacked == Some((id, u)) {
            return Ok(());
        }
        let bytes = self.cluster_bytes() as usize;
        let all = 1u32 << s.unit;
        let unit = bytes * all as usize;
        let mut have = 0;
        self.unpacked = None;
        while have < all {
            let vcn = (u << s.unit) + u64::from(have);
            // (the hole at the end of the last one need not be written)
            let there = vcn < s.allocated / bytes as u64;
            let (lcn, n) = if there { self.map(s, vcn)? } else { (HOLE, 0) };
            if lcn == HOLE {
                break;
            }
            let n = n.min(all - have);
            self.here()?;
            let lba = self.sector_of(lcn);
            let Some(m) = self.memory.as_mut() else { return Err(IO) };
            let to = &mut m.packed[have as usize * bytes..(have + n) as usize * bytes];
            kernel::disk_read(self.disk, lba, to).map_err(|_| IO)?;
            have += n;
        }
        let Some(m) = self.memory.as_mut() else { return Err(IO) };
        let to = &mut m.unpacked[..unit];
        if have == all {
            to.copy_from_slice(&m.packed[..unit]); // it would not get shorter
        } else {
            unpack(&m.packed[..have as usize * bytes], to)?;
        }
        self.unpacked = Some((id, u));
        Ok(())
    }

    /// A file's contents, if they are what its clusters hold
    fn contents(&mut self, id: [u32; 2]) -> R<Stream> {
        if let Some((of, s)) = self.file {
            if of == id {
                return Ok(s);
            }
        }
        let r = self.record_of(id)?;
        let mut elsewhere = false;
        for a in attributes(r) {
            if a.kind == STANDARD {
                let (at, len) = a.value()?;
                elsewhere |= len >= 36 && get32(r, at + 32) & (OFFLINE | FETCHED_WHEN_READ) != 0;
            } else if a.kind == REPARSE && a.resident() {
                let (at, len) = a.value()?;
                elsewhere |= len >= 4 && matches!(get32(r, at), COMPACTED | THE_SAME);
            }
        }
        let s = self.find(id[0], CONTENTS, false)?.unwrap_or(NO_STREAM);
        if s.flags & ENCRYPTED != 0 {
            return Err(REFUSED);
        }
        // One without holes is no larger than the volume. A damaged one
        // that says so would have whoever copies it read zeros for years.
        let volume = u64::from(self.clusters) * u64::from(self.cluster_bytes());
        if s.flags & (COMPRESSED | SPARSE) == 0 && s.allocated > volume {
            return Err(IO);
        }
        let unit = u64::from(self.cluster_bytes()).checked_shl(u32::from(s.unit)).unwrap_or(u64::MAX);
        if elsewhere || (s.flags & COMPRESSED != 0 && (s.unit > 8 || unit > UNIT as u64)) {
            return Err(UNKNOWN_WAY);
        }
        self.file = Some((id, s));
        Ok(s)
    }

    fn read(&mut self, f: &mut File, off: u64, out: &mut [u8]) -> R<usize> {
        let id = [f.at[0], f.at[1]];
        let mut s = self.contents(id)?;
        let r = self.read_stream(id, &mut s, off, out, off == f.next);
        self.file = Some((id, s)); // and the run it got to
        if let Ok(n) = r {
            f.next = off + n as u64;
        }
        r
    }

    /// 'through': it is being read from one end to the other, and 64 KiB
    /// at once cost a disk little more than the four that were asked for
    fn read_stream(&mut self, id: [u32; 2], s: &mut Stream, off: u64, out: &mut [u8], through: bool) -> R<usize> {
        if off >= s.size {
            return Ok(0);
        }
        let len = out.len().min(usize::try_from(s.size - off).unwrap_or(usize::MAX));
        if s.resident.is_some() {
            self.pull(s, off, &mut out[..len])?;
            return Ok(len);
        }
        let mut got = 0;
        while got < len {
            match self.read_some(id, s, off + got as u64, &mut out[got..len], through) {
                Ok(n) => got += n,
                Err(_) if got != 0 => break,
                Err(e) => return Err(e),
            }
        }
        Ok(got)
    }

    /// At least one byte, and as many as are next to each other
    fn read_some(&mut self, id: [u32; 2], s: &mut Stream, at: u64, out: &mut [u8], through: bool) -> R<usize> {
        if at >= s.valid {
            out.fill(0);
            return Ok(out.len());
        }
        let written = usize::try_from(s.valid - at).unwrap_or(usize::MAX);
        let left = out.len().min(written);
        let bytes = u64::from(self.cluster_bytes());

        if s.flags & COMPRESSED != 0 {
            let unit = bytes << s.unit;
            self.see_unit(id, s, at / unit)?;
            let from = (at % unit) as usize;
            let take = left.min(unit as usize - from);
            let Some(m) = &self.memory else { return Err(IO) };
            out[..take].copy_from_slice(&m.unpacked[from..from + take]);
            return Ok(take);
        }

        let (lcn, n) = self.map(s, at / bytes)?;
        let run = usize::try_from(u64::from(n) * bytes - at % bytes).unwrap_or(usize::MAX);
        let left = left.min(run);
        if lcn == HOLE {
            out[..left].fill(0);
            return Ok(left);
        }
        let lba = self.sector_of(lcn) + (at % bytes) as u32 / SECTOR as u32;
        let inside = at as usize % SECTOR;
        let want = inside.saturating_add(if through { run.min(written) } else { left });
        self.see(lba, want.div_ceil(SECTOR).min(RUN) as u32)?;
        let from = (lba - self.seen_lba) as usize * SECTOR + inside;
        let take = left.min(self.seen_n as usize * SECTOR - from);
        let Some(m) = &self.memory else { return Err(IO) };
        out[..take].copy_from_slice(&m.seen[from..from + take]);
        Ok(take)
    }

    fn count_free(&mut self) -> R<u32> {
        if let Some(n) = self.free {
            return Ok(n);
        }
        let mut s = self.find(BITMAP_FILE, CONTENTS, false)?.ok_or(IO)?;
        let id = [BITMAP_FILE, 0];
        let (mut at, mut free) = (0, 0);
        let mut some = [0; SECTOR];
        while at < self.clusters {
            let n = self.read_stream(id, &mut s, u64::from(at / 8), &mut some, true)?;
            if n == 0 {
                return Err(IO);
            }
            for b in &some[..n] {
                let here = (self.clusters - at).min(8);
                free += (!b & (0xFFu32 >> (8 - here)) as u8).count_ones();
                at += here;
                if at == self.clusters {
                    break;
                }
            }
        }
        self.free = Some(free);
        Ok(free)
    }

    // --- directories ----------------------------------------------------

    fn open(&mut self, dir: &Entry) -> R<Dir> {
        let id = if dir.root != 0 { [ROOT, 0] } else { [dir.at[0], dir.at[1]] };
        if let Some((of, d)) = self.dir {
            if of == id {
                return Ok(d);
            }
        }
        if get16(self.record_of(id)?, 22) & 2 == 0 {
            return Err(NOT_A_DIR);
        }
        let mut root = self.find(id[0], INDEX_ROOT, true)?.ok_or(IO)?;
        let blocks = self.find(id[0], INDEX_BLOCKS, true)?;
        let used = self.find(id[0], INDEX_USED, true)?;
        let mut head = [0; 16];
        self.pull(&mut root, 0, &mut head)?;
        let block = get32(&head, 8);
        // (sorted by name, and in blocks this driver has room for)
        if root.resident.is_none() || get32(&head, 0) != 0x30 || get32(&head, 4) != 1
            || !block.is_power_of_two() || !(SECTOR as u32..=HELD_BYTES as u32).contains(&block)
        {
            return Err(IO);
        }
        let step = if block >= self.cluster_bytes() { self.cluster_bytes() } else { SECTOR as u32 };
        let d = Dir { root, blocks, used, block, step };
        self.dir = Some((id, d));
        Ok(d)
    }

    /// Node 0 is the root, and node 'n' block n - 1
    fn node(&mut self, d: &mut Dir, n: u32) -> R<Spot> {
        if n == 0 {
            let (record, at) = d.root.resident.ok_or(IO)?;
            let slot = self.record_spot(record)?.slot;
            return Ok(Spot { slot, from: at as usize + 16, end: at as usize + d.root.size as usize });
        }
        let s = d.blocks.as_mut().ok_or(IO)?;
        let from = u64::from(n - 1) * u64::from(d.block);
        if from + u64::from(d.block) > s.size || s.resident.is_some() || s.flags & COMPRESSED != 0 {
            return Err(IO);
        }
        let mut at = [0; HELD_BYTES / SECTOR];
        let sectors = d.block as usize / SECTOR;
        let bytes = u64::from(self.cluster_bytes());
        for (k, lba) in at[..sectors].iter_mut().enumerate() {
            let off = from + (k * SECTOR) as u64;
            let (lcn, _) = self.map(s, off / bytes)?;
            if lcn == HOLE {
                return Err(IO);
            }
            *lba = self.sector_of(lcn) + (off % bytes) as u32 / SECTOR as u32;
        }
        let slot = self.fixed(&at[..sectors], b"INDX")?;
        if get64(self.at(Spot { slot, from: 0, end: 24 })?, 16) != from / u64::from(d.step) {
            return Err(IO);
        }
        Ok(Spot { slot, from: 24, end: d.block as usize })
    }

    /// Whether block 'n' of a directory is one of its tree
    fn in_use(&mut self, d: &mut Dir, n: u32) -> R<bool> {
        let s = d.used.as_mut().ok_or(IO)?;
        let mut b = [0];
        if u64::from(n / 8) >= s.size {
            return Ok(false);
        }
        self.pull(s, u64::from(n / 8), &mut b)?;
        Ok(b[0] >> (n % 8) & 1 != 0)
    }

    /// The entry at or after 'pos', which goes past it. All the entries
    /// are wanted and in no particular order, so the tree is not walked:
    /// its nodes are read as they lie. A place is a node, and a place in
    /// it counted by eight bytes.
    fn next(&mut self, dir: &Entry, pos: &mut u32, out: &mut Entry) -> R<bool> {
        const PLACES: u32 = (HELD_BYTES / 8) as u32;
        let mut d = self.open(dir)?;
        let blocks = d.blocks.map_or(0, |s| s.size / u64::from(d.block));
        let blocks = blocks.min(u64::from(u32::MAX / PLACES - 1)) as u32;
        loop {
            let (n, at) = (*pos / PLACES, (*pos % PLACES) as usize * 8);
            if n > blocks {
                return Ok(false);
            }
            // (if this one cannot be read, whoever goes on gets the rest)
            *pos = (n + 1) * PLACES;
            if n > 0 && !self.in_use(&mut d, n - 1)? {
                continue;
            }
            let node = self.node(&mut d, n)?;
            let node = self.at(node)?;
            let (from, end) = entries(node)?;
            let mut at = at.max(from);
            loop {
                let item = Item::at(node, at, end)?;
                if item.last {
                    break;
                }
                at += item.raw.len();
                if item.shown() {
                    item.describe(out)?;
                    *pos = n * PLACES + (at / 8) as u32;
                    out.pos = *pos;
                    return Ok(true);
                }
            }
        }
    }

    /// How a name compares with an entry's by their capitals, and then,
    /// if they are the same, by the letters as they are
    fn order(capital: &[u16; 65536], name: &[u16], item: &Item) -> (Ordering, Ordering) {
        let big = |u: u16| capital[usize::from(u)];
        let theirs = || (0..item.letters()).map(|i| item.letter(i));
        (
            name.iter().map(|u| big(*u)).cmp(theirs().map(big)),
            name.iter().copied().cmp(theirs()),
        )
    }

    /// Looks for a name, whatever the case of its letters. (Of two that
    /// differ in nothing else, which Linux and a folder made for it can
    /// have, the one written the same way.)
    fn look(&mut self, dir: &Entry, name: &[u8], out: &mut Entry) -> R<bool> {
        let mut found = self.descend(dir, name, out)?;
        // One that is shown in other letters than it has, or cut, is
        // asked for as it is shown, and is nowhere in the tree by that
        if !found && (name.iter().any(|b| b"_~".contains(b)) || name.windows(3).any(|w| w == b"\xEF\xBF\xBD")) {
            let mut pos = 0;
            while !found && self.next(dir, &mut pos, out)? {
                found = out.name.get(..name.len()) == Some(name) && out.name.get(name.len()) == Some(&0);
            }
        }
        if found {
            self.ask(out)?;
        }
        Ok(found)
    }

    /// What the file itself says of its length and time
    fn ask(&mut self, e: &mut Entry) -> R<()> {
        let id = [e.at[0], e.at[1]];
        let r = self.record_of(id)?;
        e.is_dir = u8::from(get16(r, 22) & 2 != 0);
        if let Some(a) = attributes(r).find(|a| a.kind == STANDARD) {
            let (at, len) = a.value()?;
            if len >= 16 {
                (e.date, e.time, e.cs) = stamp(get64(r, at + 8));
            }
        }
        e.size = match self.contents(id) {
            _ if e.is_dir != 0 => 0,
            Ok(s) => s.size,
            Err(REFUSED | UNKNOWN_WAY) => e.size,
            Err(why) => return Err(why),
        };
        e.valid = e.size;
        Ok(())
    }

    fn descend(&mut self, dir: &Entry, name: &[u8], out: &mut Entry) -> R<bool> {
        let mut units = [0; UNITS_MAX];
        let Some(len) = units_of(name, false, &mut units) else { return Ok(false) };
        let mut d = self.open(dir)?;
        let (mut n, mut found) = (0, false);
        // (a tree of any sense is three or four high)
        for _ in 0..32 {
            let node = self.node(&mut d, n)?;
            let node = self.at(node)?;
            let Some(m) = &self.memory else { return Err(IO) };
            let (mut at, end) = entries(node)?;
            let below = loop {
                let item = Item::at(node, at, end)?;
                at += item.raw.len();
                if item.last {
                    break item.below;
                }
                let (big, exact) = Volume::order(&m.capital, &units[..len], &item);
                if big == Ordering::Equal && item.shown() {
                    item.describe(out)?;
                    found = true;
                }
                if big.then(exact) == Ordering::Equal {
                    break None;
                }
                if big.then(exact) == Ordering::Less {
                    break item.below;
                }
            };
            let Some(vcn) = below else { break };
            let block = vcn.checked_mul(u64::from(d.step)).ok_or(IO)? / u64::from(d.block);
            n = u32::try_from(block).map_err(|_| IO)?.checked_add(1).ok_or(IO)?;
        }
        Ok(found)
    }

    // --- plugged in -----------------------------------------------------

    fn mount(&mut self, disk: c_int, lba: u32) -> R<()> {
        let memory = self.memory.take().or_else(Memory::new);
        *self = Volume { memory, disk, lba, turn: kernel::disk_turn(disk), ..NO_VOLUME };
        self.end = lba.checked_add(1).ok_or(IO)?;
        let mut boot = [0; SECTOR];
        boot.copy_from_slice(self.sector(lba)?);
        if boot[3..11] != *b"NTFS    " || boot[510..] != [0x55, 0xAA] {
            return Err(IO);
        }

        // A sector here is what the volume's maker called one. Clusters
        // of more than 128 of them are written as a power of two, below
        // zero; so is a record that is less than a cluster.
        let sector = u32::from(get16(&boot, 11));
        if !sector.is_power_of_two() || !(512..=4096).contains(&sector) {
            return Err(IO);
        }
        let scale = sector / SECTOR as u32;
        let power = |b: u8| 1u32.checked_shl(256 - u32::from(b)).ok_or(IO);
        let per_cluster = match boot[13] {
            n @ 0..=0x80 => u32::from(n),
            b => power(b)?,
        };
        let per_cluster = per_cluster.checked_mul(scale).ok_or(IO)?;
        let length = get64(&boot, 40).checked_mul(u64::from(scale)).ok_or(IO)?;
        let end = length.checked_add(u64::from(lba)).ok_or(IO)?;
        // (the largest there are, of 2 MB)
        if !per_cluster.is_power_of_two() || per_cluster > 4096 || end > u64::from(u32::MAX) {
            return Err(IO);
        }
        self.end = end as u32;
        self.per_cluster = per_cluster;
        self.clusters = length as u32 / per_cluster;
        self.serial = get32(&boot, 72) ^ get32(&boot, 76);
        self.record = match boot[64] {
            n @ 0..=0x7F => (u32::from(n)).checked_mul(self.cluster_bytes()).ok_or(IO)?,
            b => power(b)?,
        };
        if !self.record.is_power_of_two() || !(512..=HELD_BYTES as u32).contains(&self.record) {
            return Err(IO);
        }

        // The MFT is found by its own first record, of which there is a
        // copy elsewhere
        self.records = 1;
        self.mft_runs = 1;
        let n = self.record.div_ceil(self.cluster_bytes());
        let mut found = Err(IO);
        for at in [48, 56] {
            let start = u32::try_from(get64(&boot, at)).unwrap_or(u32::MAX);
            let Some(m) = self.memory.as_mut() else { return Err(IO) };
            if u64::from(start) + u64::from(n) <= u64::from(self.clusters) {
                m.mft[0] = Run { vcn: 0, lcn: start, n };
                found = self.record(MFT).map(|_| ());
                if found.is_ok() {
                    break;
                }
            }
        }
        found?;
        self.find_records()?;

        if let Some(mut s) = self.find(VOLUME_FILE, LABEL, false)? {
            let mut raw = [0; 64];
            let n = s.size.min(64) as usize / 2;
            self.pull(&mut s, 0, &mut raw[..n * 2])?;
            let mut units = [0; 32];
            for (i, u) in units[..n].iter_mut().enumerate() {
                *u = get16(&raw, i * 2);
            }
            plain(&mut units[..n]);
            let mut n = n;
            while text_of(&units[..n], &mut self.label) {
                n -= 1;
            }
        }

        let mut s = self.find(CAPITALS, CONTENTS, false)?.ok_or(IO)?;
        let mut some = [0; SECTOR];
        for i in 0..65536 / (SECTOR / 2) {
            self.pull(&mut s, (i * SECTOR) as u64, &mut some)?;
            let Some(m) = self.memory.as_mut() else { return Err(IO) };
            for (k, u) in m.capital[i * SECTOR / 2..][..SECTOR / 2].iter_mut().enumerate() {
                *u = get16(&some, k * 2);
            }
        }
        self.open(&Entry { root: 1, ..NO_ENTRY })?;
        self.there = true;
        Ok(())
    }

    /// Where the MFT's records are: the runs in its first, and, once it
    /// is in too many pieces for those to fit there, in others that the
    /// runs so far lead to
    fn find_records(&mut self) -> R<()> {
        let s = self.find(MFT, CONTENTS, false)?.ok_or(IO)?;
        if s.resident.is_some() || s.flags & COMPRESSED != 0 {
            return Err(IO);
        }
        let records = u32::try_from(s.valid / u64::from(self.record)).unwrap_or(u32::MAX);
        let base = self.record_spot(MFT)?;
        self.mft_runs = 0;
        let mut vcn = self.add_runs(base, 0)?;
        self.records = records;
        if let Some(mut list) = self.list_of(MFT)? {
            while let Some((n, first)) = self.listed(&mut list, CONTENTS, false, vcn)? {
                if first != vcn || self.mft_runs == MFT_RUNS {
                    break;
                }
                self.part(MFT, n)?;
                let part = self.record_spot(n)?;
                vcn = self.add_runs(part, vcn)?;
            }
        }
        Ok(())
    }

    /// The runs one record has of the MFT, from cluster 'first' on.
    /// Which cluster comes after them?
    fn add_runs(&mut self, at: Spot, first: u64) -> R<u64> {
        let Some(m) = self.memory.as_mut() else { return Err(IO) };
        let r = &m.held[at.slot][at.from..at.end];
        let a = attributes(r).find(|a| a.is(CONTENTS, false) && a.first() == first).ok_or(IO)?;
        let mut runs = a.runs()?;
        while let Some((vcn, n, lcn)) = runs.next(self.clusters)? {
            let Some(to) = m.mft.get_mut(self.mft_runs) else { break };
            *to = Run { vcn, lcn, n: u32::try_from(n).map_err(|_| IO)? };
            self.mft_runs += 1;
        }
        Ok(runs.vcn)
    }
}

// --- for C --------------------------------------------------------------

/// One volume at a time: with nothing to write, going to another and
/// back costs a few reads and loses nothing
static VOLUME: KMutex<Volume> = KMutex::new(c"ntfs", NO_VOLUME);

/// Something done on the volume turned to
fn on<T>(what: impl FnOnce(&mut Volume) -> R<T>) -> R<T> {
    let mut v = VOLUME.lock();
    if v.there { what(&mut v) } else { Err(IO) }
}

fn count(r: R<usize>) -> c_int {
    r.map_or_else(|e| -e, |n| n as c_int)
}

#[no_mangle]
pub extern "C" fn ntfs_turn_to(disk: c_int, lba: u32) -> c_int {
    let mut v = VOLUME.lock();
    let same = v.there && v.disk == disk && v.lba == lba && v.here().is_ok();
    c_int::from(same || v.mount(disk, lba).is_ok())
}

#[no_mangle]
pub extern "C" fn ntfs_let_go(disk: c_int, lba: u32) {
    let mut v = VOLUME.lock();
    if v.disk == disk && v.lba == lba {
        v.there = false;
    }
}

#[no_mangle]
pub extern "C" fn ntfs_serial() -> u32 {
    on(|v| Ok(v.serial)).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn ntfs_bytes() -> u64 {
    on(|v| Ok(u64::from(v.clusters) * u64::from(v.cluster_bytes()))).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn ntfs_free_bytes() -> u64 {
    on(|v| Ok(u64::from(v.count_free()?) * u64::from(v.cluster_bytes()))).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn ntfs_free_known() -> c_int {
    on(|v| Ok(c_int::from(v.free.is_some()))).unwrap_or(0)
}

/// # Safety
/// 'out' has room for 36 bytes
#[no_mangle]
pub unsafe extern "C" fn ntfs_label(out: *mut [u8; 36]) {
    let label = on(|v| Ok(v.label)).unwrap_or([0; 36]);
    // SAFETY: the caller's promise
    unsafe { *out = label };
}

/// # Safety
/// The three point at one of each
#[no_mangle]
pub unsafe extern "C" fn ntfs_next(dir: *const Entry, pos: *mut u32, out: *mut Entry) -> c_int {
    // SAFETY: the caller's promise
    let (dir, pos, out) = unsafe { (&*dir, &mut *pos, &mut *out) };
    count(on(|v| v.next(dir, pos, out).map(usize::from)))
}

/// # Safety
/// 'name' ends in a zero, and the others point at one of each
#[no_mangle]
pub unsafe extern "C" fn ntfs_look(dir: *const Entry, name: *const c_char, out: *mut Entry) -> c_int {
    // SAFETY: the caller's promise
    let (dir, name, out) = unsafe { (&*dir, CStr::from_ptr(name), &mut *out) };
    count(on(|v| v.look(dir, name.to_bytes(), out).map(usize::from)))
}

/// # Safety
/// Both point at one of each
#[no_mangle]
pub unsafe extern "C" fn ntfs_file_of(e: *const Entry, f: *mut File) {
    // SAFETY: the caller's promise
    let (e, f) = unsafe { (&*e, &mut *f) };
    // (an entry out of a listing may have an old length)
    let size = on(|v| Ok(v.contents([e.at[0], e.at[1]])?.size)).unwrap_or(e.size);
    *f = File { size, valid: size, at: e.at, at_off: e.at_off, ..File::default() };
}

/// # Safety
/// 'f' points at a file, and 'buf' has room for 'len' bytes
#[no_mangle]
pub unsafe extern "C" fn ntfs_read(f: *mut File, off: u64, buf: *mut c_void, len: u32) -> c_int {
    let len = len.min(c_int::MAX as u32) as usize;
    // SAFETY: the caller's promise
    let (f, to) = unsafe { (&mut *f, core::slice::from_raw_parts_mut(buf.cast::<u8>(), len)) };
    count(on(|v| v.read(f, off, to)))
}
