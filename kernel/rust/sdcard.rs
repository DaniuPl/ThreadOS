//! SD cards: what is said to the card, by the SD Association's
//! "Physical Layer Simplified Specification", and the card as a disk.
//!
//! A card starts knowing nothing. It is asked what it is, given an
//! address on the wire, asked for its size, and moved step by step from
//! one wire at 400 kHz to four wires at 50 MHz - as far as both it and
//! the reader say they can. Then it is a disk: sectors by number.
//!
//! Three generations are told apart. Cards up to 2 GB (SDSC) are
//! addressed by the byte, everything since (SDHC, SDXC) by the sector;
//! and the first cards of all do not know the command that asks which
//! they are. Not here: UHS speeds, which need the reader to change the
//! voltage of its wires; cards above 2 TB; and eMMC, a chip soldered to
//! the board that speaks a dialect of its own.
//!
//! The socket is watched by a thread twice a second, as the USB sockets
//! are. A card that goes in is identified there and handed to the block
//! layer (kernel/blk.c); one that comes out is taken from it. Between
//! those two the card belongs to whoever holds its socket's lock.

use core::ffi::{c_int, c_void};

use crate::kernel::{self, say, sleep_ms, start_thread, KMutex, Mmio, PciDev};
use crate::sdhci::{Answer, Data, Error, Host, PIECE, SECTOR, WINDOW};

// The commands (the specification's chapter 4.7.4); the ones marked A
// are sent after APP_COMMAND, which gives a number its second meaning
const GO_IDLE: u8 = 0;
const SEND_ALL_IDENTITIES: u8 = 2;
const SEND_ADDRESS: u8 = 3;
const SWITCH_FUNCTION: u8 = 6;
const SELECT: u8 = 7;
const SEND_CONDITIONS: u8 = 8;
const SEND_SIZE: u8 = 9;
const STOP: u8 = 12;
const SEND_STATUS: u8 = 13;
const SET_BLOCK_LENGTH: u8 = 16;
const READ_ONE: u8 = 17;
const READ_MANY: u8 = 18;
const WRITE_ONE: u8 = 24;
const WRITE_MANY: u8 = 25;
const APP_COMMAND: u8 = 55;
const A_SET_WIRES: u8 = 6;
const A_START_UP: u8 = 41;
const A_SEND_FEATURES: u8 = 51;

// The status a card answers with (R1)
const STATUS_LOCKED: u32 = 1 << 25;
const STATUS_READY: u32 = 1 << 8;
const STATUS_STATE: u32 = 0xF << 9;
const STATE_TRANSFER: u32 = 4 << 9; // selected and with nothing to do
/// Out of range, misaddressed, wrong length, protected, bad CRC, not a
/// command, failed ECC, the card's controller, anything else, and a
/// write that skipped a protected part
const STATUS_ERRORS: u32 = 1 << 31 | 1 << 30 | 1 << 29 | 1 << 26 | 1 << 23
    | 1 << 22 | 1 << 21 | 1 << 20 | 1 << 19 | 1 << 15;

/// A field of a long answer, by the bit numbers the specification gives
fn bits(of: u128, high: u32, low: u32) -> u32 {
    (of >> low) as u32 & (u32::MAX >> (31 - (high - low)))
}

struct Card {
    /// Its address on the wire, where every command wants it
    address: u32,
    /// Addressed by the sector, not by the byte
    by_sector: bool,
    sectors: u32,
    read_only: bool,
    told_read_only: bool,
    name: [u8; 5],
    wires: u8,
    khz: u32,
}

/// The size in sectors, out of the card's own description (CSD). None
/// for a layout from after this was written, and for a size of nothing.
fn sectors_of(csd: u128) -> Option<u32> {
    let sectors = match bits(csd, 127, 126) {
        0 => {
            // sized in blocks of its own length, a power of two of them
            let length = bits(csd, 83, 80);
            let shift = bits(csd, 49, 47) + 2 + length;
            u64::from(bits(csd, 73, 62) + 1) << shift >> 9
        }
        // in units of 512 KiB, up to 2 TB
        1 => (u64::from(bits(csd, 69, 48)) + 1) * 1024,
        _ => return None,
    };
    // the block layer counts sectors in 32 bits: the largest card there
    // can be here is one sector too many
    (sectors != 0).then_some(sectors.min(u64::from(u32::MAX)) as u32)
}

/// Why a card that is in the socket is not a disk
enum Unusable {
    Failed(&'static str, Error),
    Locked,
    TooNew,
    NoVoltage,
}

/// A command from the second set
fn app(host: &mut Host, address: u32, index: u8, arg: u32, answer: Answer) -> Result<u32, Error> {
    host.command(APP_COMMAND, address, Answer::Short)?;
    host.command(index, arg, answer)
}

impl Card {
    /// From a card nobody has spoken to, to a selected one at its best
    /// speed
    fn identify(host: &mut Host) -> Result<Card, Unusable> {
        let step = |what| move |e| Unusable::Failed(what, e);

        if !host.power_on() {
            return Err(Unusable::NoVoltage);
        }
        host.command(GO_IDLE, 0, Answer::Nothing).map_err(step("reset"))?;
        sleep_ms(1);

        // 2.7-3.6 V, and a pattern to say back. A card from before
        // version 2.00 does not know the command and says nothing.
        const CONDITIONS: u32 = 0x1AA;
        let modern = match host.command(SEND_CONDITIONS, CONDITIONS, Answer::Short) {
            Ok(said) if said & 0xFFF == CONDITIONS => true,
            Ok(said) => return Err(Unusable::Failed("the voltage", Error::Refused(said))),
            Err(Error::NoAnswer) => {
                // the unknown command counts as an error until a reset
                host.command(GO_IDLE, 0, Answer::Nothing).map_err(step("reset"))?;
                false
            }
            Err(e) => return Err(Unusable::Failed("the voltage", e)),
        };

        // Its own start: up to a second by the specification. A large
        // card shows itself only to a host that says it knows them.
        const VOLTAGES: u32 = 0x00FF_8000;
        const LARGE: u32 = 1 << 30;
        const STARTED: u32 = 1 << 31;
        let ask = VOLTAGES | if modern { LARGE } else { 0 };
        let mut said = 0;
        for _ in 0..150 {
            said = app(host, 0, A_START_UP, ask, Answer::Unchecked).map_err(step("starting it"))?;
            if said & STARTED != 0 {
                break;
            }
            sleep_ms(10);
        }
        if said & STARTED == 0 {
            return Err(Unusable::Failed("starting it", Error::Refused(said)));
        }
        let by_sector = said & LARGE != 0;

        host.command(SEND_ALL_IDENTITIES, 0, Answer::Long).map_err(step("its identity"))?;
        let cid = host.long_answer();
        let name = core::array::from_fn(|i| {
            let high = 103 - 8 * i as u32;
            match bits(cid, high, high - 7) as u8 {
                c @ b' '..=b'~' => c,
                _ => b'?',
            }
        });
        let address = host.command(SEND_ADDRESS, 0, Answer::Short).map_err(step("its address"))?
            & 0xFFFF_0000;
        host.command(SEND_SIZE, address, Answer::Long).map_err(step("its size"))?;
        let csd = host.long_answer();
        let sectors = sectors_of(csd).ok_or(Unusable::TooNew)?;

        // It has said who it is; from here it takes the ordinary clock
        let mut khz = 25_000;
        if !host.clock(khz) {
            return Err(Unusable::Failed("its clock", Error::Silent));
        }
        let status = host.command(SELECT, address, Answer::Busy).map_err(step("selecting it"))?;
        if status & STATUS_LOCKED != 0 {
            return Err(Unusable::Locked);
        }
        if !by_sector {
            // some 2 GB cards count in blocks of 1024 until told not to
            host.command(SET_BLOCK_LENGTH, SECTOR as u32, Answer::Short)
                .map_err(step("its block length"))?;
        }

        let mut features = [0; 8];
        host.command(APP_COMMAND, address, Answer::Short).map_err(step("its features"))?;
        host.transfer(A_SEND_FEATURES, 0, 8, Data::Read(&mut features))
            .map_err(step("its features"))?;
        let mut wires = 1;
        if features[1] & 0x4 != 0 {
            app(host, address, A_SET_WIRES, 2, Answer::Short).map_err(step("four wires"))?;
            host.four_wires();
            wires = 4;
        }

        // High speed, where the reader has it, the card is new enough
        // to be asked (version 1.10) and has the set of commands the
        // question is in (class 10). A no leaves the card as it was.
        let can_switch = features[0] & 0xF >= 1 && bits(csd, 94, 94) != 0;
        if host.can_high_speed() && can_switch {
            let mut now = [0; 64];
            let switched = host.transfer(SWITCH_FUNCTION, 0x80FF_FFF1, 64, Data::Read(&mut now));
            if switched.is_ok() && now[16] & 0xF == 1 {
                sleep_ms(1);
                host.high_speed();
                khz = 50_000;
                if !host.clock(khz) {
                    return Err(Unusable::Failed("its fast clock", Error::Silent));
                }
            }
        }

        Ok(Card {
            address,
            by_sector,
            sectors,
            // the switch on its side, or the same said for good (or for
            // now) in its description
            read_only: host.write_protected() || bits(csd, 13, 12) != 0,
            told_read_only: false,
            name,
            wires,
            khz,
        })
    }

    fn kind(&self) -> &'static str {
        match self.sectors {
            _ if !self.by_sector => "SD",
            n if n <= 64 * 1024 * 1024 => "SDHC",
            _ => "SDXC",
        }
    }

    /// Waits until the card has finished what it was doing, and says
    /// whether that went well: a write that failed inside the card is
    /// known only from here
    fn finish(&self, host: &mut Host) -> Result<(), Error> {
        let mut errors = 0;
        let done = kernel::wait_for(5000, || {
            match host.command(SEND_STATUS, self.address, Answer::Short) {
                Err(e) => Some(Err(e)),
                Ok(status) => {
                    // reading them clears them, so they are kept
                    errors |= status & STATUS_ERRORS;
                    (status & STATUS_READY != 0 && status & STATUS_STATE == STATE_TRANSFER)
                        .then_some(Ok(()))
                }
            }
        });
        done.unwrap_or(Err(Error::Silent))?;
        if errors != 0 { Err(Error::Refused(errors)) } else { Ok(()) }
    }

    /// One transfer, tried three times: a bad contact spoils one now
    /// and then, and a sector read or written again is the same sector
    fn piece(&self, host: &mut Host, sector: u32, mut data: Data) -> Result<(), Error> {
        let at = if self.by_sector { sector } else { sector * SECTOR as u32 };
        let mut last = Error::Silent;
        for _ in 0..3 {
            let tried = match &mut data {
                Data::Read(to) => {
                    let command = if to.len() > SECTOR { READ_MANY } else { READ_ONE };
                    host.transfer(command, at, SECTOR, Data::Read(to))
                }
                Data::Write(from) => {
                    let command = if from.len() > SECTOR { WRITE_MANY } else { WRITE_ONE };
                    host.transfer(command, at, SECTOR, Data::Write(from))
                        .and_then(|answer| self.finish(host).map(|()| answer))
                }
            };
            last = match tried {
                Ok(answer) if answer & STATUS_ERRORS == 0 => return Ok(()),
                Ok(answer) => Error::Refused(answer & STATUS_ERRORS),
                Err(Error::NoCard) => return Err(Error::NoCard),
                Err(e) => e,
            };
            // The card may be in the middle of the transfer still. Told
            // to stop when it is not, it only says so.
            let _ = host.command(STOP, 0, Answer::Busy);
            let _ = self.finish(host);
        }
        Err(last)
    }

    fn holds(&self, sector: u32, count: usize) -> bool {
        u64::from(sector) + count as u64 <= u64::from(self.sectors)
    }

    fn read(&self, host: &mut Host, mut sector: u32, to: &mut [u8]) -> Result<(), Error> {
        for part in to.chunks_mut(PIECE) {
            let n = (part.len() / SECTOR) as u32;
            self.piece(host, sector, Data::Read(part))?;
            sector += n;
        }
        Ok(())
    }

    fn write(&self, host: &mut Host, mut sector: u32, from: &[u8]) -> Result<(), Error> {
        for part in from.chunks(PIECE) {
            let n = (part.len() / SECTOR) as u32;
            self.piece(host, sector, Data::Write(part))?;
            sector += n;
        }
        Ok(())
    }
}

// --- the sockets --------------------------------------------------------

struct Socket {
    host: Option<Host>,
    card: Option<Card>,
    /// The card in it is of no use: not asked again until it comes out
    given_up: bool,
}

const SOCKETS: usize = 4;
static SOCKET: [KMutex<Socket>; SOCKETS] =
    [const { KMutex::new(c"sd socket", Socket { host: None, card: None, given_up: false }) }; SOCKETS];

/// What a look at a socket found
enum Seen {
    Nothing,
    /// The card that was a disk is out
    Gone,
    /// There is a card nobody has spoken to yet
    New,
}

impl Socket {
    fn look(&mut self) -> Seen {
        let Some(host) = &mut self.host else { return Seen::Nothing };
        if host.card_came_out() {
            host.card_out_seen();
            host.power_off();
            self.given_up = false;
            return if self.card.take().is_some() { Seen::Gone } else { Seen::Nothing };
        }
        if self.card.is_none() && !self.given_up && host.card_in() {
            return Seen::New;
        }
        Seen::Nothing
    }

    /// The card's size, once it is a disk
    fn meet(&mut self) -> Option<u32> {
        let host = self.host.as_mut()?;
        // twice: the first words are sometimes said while the card is
        // still being pushed in
        let met = match Card::identify(host) {
            Err(Unusable::Failed(..)) if host.card_in() => Card::identify(host),
            met => met,
        };
        match met {
            Ok(card) => {
                say!("[ OK ] SD card: {}, {}, {} sectors, {} wire{} at {} MHz{}{}",
                     core::str::from_utf8(&card.name).unwrap_or("?").trim_end(),
                     card.kind(), card.sectors,
                     card.wires, if card.wires > 1 { "s" } else { "" },
                     card.khz / 1000,
                     if host.moves_data_itself() { ", DMA" } else { "" },
                     if card.read_only { ", write-protected" } else { "" });
                let sectors = card.sectors;
                self.card = Some(card);
                return Some(sectors);
            }
            // Out again in the middle, or never quite in: nothing is
            // held against it, and the next look starts over
            Err(Unusable::Failed(_, Error::NoCard)) => {
                host.power_off();
                return None;
            }
            Err(Unusable::Failed(what, why)) => {
                say!("[ !! ] The card in the reader is not an SD card, or a bad one ({}: {})",
                     what, why)
            }
            Err(Unusable::Locked) => {
                say!("[ !! ] The SD card is locked with a password")
            }
            Err(Unusable::TooNew) => {
                say!("[ !! ] The SD card is of a kind too new for this driver")
            }
            Err(Unusable::NoVoltage) => {
                say!("[ !! ] The card reader has no voltage an SD card runs on")
            }
        }
        host.power_off();
        self.given_up = true;
        None
    }
}

extern "C" fn watch(_: *mut c_void) {
    loop {
        for (unit, socket) in SOCKET.iter().enumerate() {
            // The block layer is called with the socket let go: it takes
            // a lock of its own, under which it calls sdcard_read
            let seen = socket.lock().look();
            match seen {
                Seen::Nothing => {}
                Seen::Gone => {
                    kernel::disk_gone(unit);
                    say!("[ !! ] The SD card was taken out of the reader");
                }
                Seen::New => {
                    // the contacts bounce while it is pushed in
                    sleep_ms(200);
                    let met = socket.lock().meet();
                    if let Some(sectors) = met {
                        match kernel::disk_added(unit, sectors) {
                            Some(at) => say!("[ OK ] The SD card is disk {}", at + 1),
                            None => say!("[ !! ] There is no room on the list of disks for the SD card"),
                        }
                    }
                }
            }
        }
        sleep_ms(500);
    }
}

// --- what C calls (kernel/include/sdcard.h) -----------------------------

/// What a reader calls itself on the PCI bus. The class is the
/// standard's own; the last number says whether it has DMA (1) or not
/// (0), which its registers say again. kernel/devices.c has the same
/// lines for the Device Manager (t_devices holds the two together).
const CLASSES: [(u8, u8, u8); 2] = [(0x08, 0x05, 0x01), (0x08, 0x05, 0x00)];

#[no_mangle]
pub extern "C" fn sdcard_init() {
    let mut free = SOCKET.iter();
    let mut found = 0;
    for (base, sub, progif) in CLASSES {
        for n in 0.. {
            let Some(dev) = PciDev::find(base, sub, progif, n) else { break };
            dev.claim(c"sdhci");
            dev.enable();
            // One reader may have several sockets, each with registers
            // behind a BAR of its own (the standard's slot register)
            let slots = dev.config(0x40);
            let first = (slots & 7) as usize;
            let count = (slots >> 4 & 7) as usize + 1;
            let mut why = Some(c"it has no registers to reach it by");
            for bar in first..first + count {
                let Some(regs) = dev.memory_bar(bar).and_then(|at| Mmio::map(at, WINDOW)) else {
                    continue;
                };
                match Host::new(regs) {
                    Ok(host) => {
                        let Some(socket) = free.next() else { break };
                        socket.lock().host = Some(host);
                        found += 1;
                        why = None;
                    }
                    Err(reason) if why.is_some() => why = Some(reason),
                    Err(_) => {}
                }
            }
            match why {
                None => dev.up(),
                Some(reason) => dev.trouble(reason),
            }
        }
    }
    if found > 0 {
        say!("[ OK ] SD card reader: {} socket{}", found, if found > 1 { "s" } else { "" });
        start_thread(c"sdcard", watch);
    }
}

/// The card in a socket, for one call from the block layer
fn with_card(unit: c_int, sector: u32, count: usize,
             work: impl FnOnce(&mut Host, &mut Card) -> Result<(), Error>) -> c_int {
    let Some(socket) = usize::try_from(unit).ok().and_then(|u| SOCKET.get(u)) else {
        return -1;
    };
    let mut socket = socket.lock();
    let Socket { host: Some(host), card: Some(card), .. } = &mut *socket else {
        return -1;
    };
    if !card.holds(sector, count) {
        return -1;
    }
    match work(host, card) {
        Ok(()) => 0,
        // said once, by the watch, and not for every sector somebody
        // still wanted
        Err(Error::NoCard) => -1,
        Err(e) => {
            say!("[ !! ] SD card, sector {}: {}", sector, e);
            -1
        }
    }
}

/// # Safety
/// 'buf' has room for 'count' sectors
#[no_mangle]
pub unsafe extern "C" fn sdcard_read(unit: c_int, sector: u32, count: u32, buf: *mut u8) -> c_int {
    let count = count as usize;
    // SAFETY: the caller's promise
    let to = unsafe { core::slice::from_raw_parts_mut(buf, count * SECTOR) };
    with_card(unit, sector, count, |host, card| card.read(host, sector, to))
}

/// # Safety
/// 'buf' holds 'count' sectors
#[no_mangle]
pub unsafe extern "C" fn sdcard_write(unit: c_int, sector: u32, count: u32, buf: *const u8) -> c_int {
    let count = count as usize;
    // SAFETY: the caller's promise
    let from = unsafe { core::slice::from_raw_parts(buf, count * SECTOR) };
    let mut refused = false;
    let r = with_card(unit, sector, count, |host, card| {
        if card.read_only {
            refused = true;
            if !card.told_read_only {
                card.told_read_only = true;
                say!("[ !! ] The SD card is write-protected: nothing is written to it");
            }
            return Ok(());
        }
        card.write(host, sector, from)
    });
    if refused { -1 } else { r }
}

#[no_mangle]
pub extern "C" fn sdcard_flush(unit: c_int) -> c_int {
    with_card(unit, 0, 0, |host, card| card.finish(host))
}
