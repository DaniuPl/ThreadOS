//! The reader: an SD Host Controller, by the SD Association's
//! "SD Host Controller Simplified Specification".
//!
//! One set of registers per socket, the same from every maker, which is
//! what makes one driver enough. The controller sends a command over
//! the card's own wire, checks the answer's CRC, and moves the data
//! that goes with it: by itself (SDMA, to one run of memory) or, on one
//! that cannot, through a window we read word by word.
//!
//! What a command means is the card's business (sdcard.rs). Here is
//! only how it travels.
//!
//! The controller is polled, as every disk driver of ours is. The waits
//! sleep once an answer is late (kernel::wait_for), so a slow card
//! costs the processor nothing.

use core::fmt;
use crate::kernel::{sleep_ms, wait_for, DmaBuffer, Mmio};

// The registers (offsets from the base; the standard's chapter 2)
const SDMA_ADDRESS: usize = 0x00;
const BLOCK_SIZE: usize = 0x04;
const BLOCK_COUNT: usize = 0x06;
const ARGUMENT: usize = 0x08;
const TRANSFER_MODE: usize = 0x0C;
const COMMAND: usize = 0x0E;
const RESPONSE: usize = 0x10;
const DATA_WINDOW: usize = 0x20;
const PRESENT_STATE: usize = 0x24;
const HOST_CONTROL: usize = 0x28;
const POWER_CONTROL: usize = 0x29;
const CLOCK_CONTROL: usize = 0x2C;
const TIMEOUT_CONTROL: usize = 0x2E;
const SOFTWARE_RESET: usize = 0x2F;
const STATUS: usize = 0x30;
const ERROR_STATUS: usize = 0x32;
const STATUS_ENABLE: usize = 0x34;
const ERROR_ENABLE: usize = 0x36;
const SIGNAL_ENABLE: usize = 0x38;
const ERROR_SIGNAL: usize = 0x3A;
const CAPABILITIES: usize = 0x40;
const VERSION: usize = 0xFE;

/// How much of a socket's BAR the standard uses
pub const WINDOW: usize = 0x100;

// Transfer mode
const MODE_DMA: u16 = 1 << 0;
const MODE_COUNT: u16 = 1 << 1;
const MODE_AUTO_STOP: u16 = 1 << 2; // CMD12 sent by the controller itself
const MODE_READ: u16 = 1 << 4;
const MODE_MANY: u16 = 1 << 5;

// Present state
const INHIBIT_COMMAND: u32 = 1 << 0;
const INHIBIT_DATA: u32 = 1 << 1;
const CARD_IN: u32 = 1 << 16;
const CARD_STABLE: u32 = 1 << 17;
const WRITE_ENABLED: u32 = 1 << 19; // the little switch on the card's side

// Host control
const FOUR_WIRES: u8 = 1 << 1;
const HIGH_SPEED: u8 = 1 << 2;

// Clock control
const CLOCK_ON: u16 = 1 << 0;
const CLOCK_STEADY: u16 = 1 << 1;
const CLOCK_TO_CARD: u16 = 1 << 2;

// Software reset
const RESET_ALL: u8 = 1 << 0;
const RESET_LINES: u8 = 1 << 1 | 1 << 2; // the command's and the data's

// Status
const COMMAND_DONE: u16 = 1 << 0;
const TRANSFER_DONE: u16 = 1 << 1;
const DMA_BOUNDARY: u16 = 1 << 3;
const WINDOW_EMPTY: u16 = 1 << 4; // room for a block to write
const WINDOW_FULL: u16 = 1 << 5; // a block to read
const CARD_WENT_IN: u16 = 1 << 6;
const CARD_CAME_OUT: u16 = 1 << 7;
const ANY_ERROR: u16 = 1 << 15;

// Error status
const ERROR_NO_ANSWER: u16 = 1 << 0;
const ERROR_DATA_TIMEOUT: u16 = 1 << 4;

// Capabilities
const CAN_HIGH_SPEED: u32 = 1 << 21;
const CAN_SDMA: u32 = 1 << 22;
const CAN_3V3: u32 = 1 << 24;
const CAN_3V0: u32 = 1 << 25;

/// SDMA stops at every multiple of this and waits to be told to go on;
/// 512 KiB is the most there is (7 in the block size register). The
/// buffer lies between two of them, so no transfer is cut in the
/// middle: QEMU's controller cannot go on from there (it ignores the
/// address it is given while a transfer is under way), and what cannot
/// be tried here is better not needed anywhere.
const BOUNDARY: u32 = 512 * 1024;
const BOUNDARY_BITS: u16 = 7 << 12;

pub const SECTOR: usize = 512;
/// One transfer at most: what a stick is given too (USB_PIECE in blk.c)
pub const PIECE: usize = 128 * SECTOR;

/// A command with no data is answered within 64 of the card's clocks,
/// or the controller says it was not; this is for a controller that
/// says nothing at all
const COMMAND_MS: u32 = 1000;
/// A card may take 250 ms over a write by the specification, and real
/// ones that tidy up inside take longer
const DATA_MS: u32 = 5000;

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Error {
    /// The socket is empty, or was emptied on the way
    NoCard,
    /// The card did not answer the command: what it does not know it
    /// ignores, so this is also how an older card says "no"
    NoAnswer,
    /// The controller itself went quiet
    Silent,
    /// Garbled, late or refused on the wire: the error status register
    Wire(u16),
    /// The card answered, and the answer was an error (its status)
    Refused(u32),
}

/// What the log says, for a person first: the number is for whoever
/// looks it up
impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        const PROTECTED: u32 = 1 << 26;
        const OUT_OF_RANGE: u32 = 1 << 31;
        const WORN: u32 = 1 << 21; // its own error correction gave up
        match *self {
            Error::NoCard => write!(f, "the card is out"),
            Error::NoAnswer => write!(f, "the card did not answer"),
            Error::Silent => write!(f, "the reader went quiet"),
            Error::Wire(e) => write!(f, "a bad transfer (error status {:x})", e),
            Error::Refused(s) => {
                let why = if s & PROTECTED != 0 {
                    "the card is protected against writing there"
                } else if s & OUT_OF_RANGE != 0 {
                    "the card has no such sector"
                } else if s & WORN != 0 {
                    "the card can no longer read it"
                } else {
                    "the card refused"
                };
                write!(f, "{} (status {:x})", why, s)
            }
        }
    }
}

/// What comes back over the command wire
#[derive(Clone, Copy)]
pub enum Answer {
    Nothing,
    /// 48 bits, checked: R1, R6 and R7 are told apart by the reader
    Short,
    /// The same, and the card is busy afterwards (R1b)
    Busy,
    /// 136 bits: the card's identity and its size (R2)
    Long,
    /// 48 bits without a CRC: the operating conditions (R3)
    Unchecked,
}

impl Answer {
    /// Bits 0-4 of the command register: the length, and whether the
    /// CRC and the command's number in the answer are checked
    fn bits(self) -> u16 {
        match self {
            Answer::Nothing => 0x00,
            Answer::Short => 0x1A,
            Answer::Busy => 0x1B,
            Answer::Long => 0x09,
            Answer::Unchecked => 0x02,
        }
    }
}

/// The data that goes with a command
pub enum Data<'a> {
    Read(&'a mut [u8]),
    Write(&'a [u8]),
}

pub struct Host {
    regs: Mmio,
    /// None: the controller cannot reach memory, or none was to be had
    dma: Option<DmaBuffer>,
    base_khz: u32,
    /// 10 bits of divider since version 3.00, a power of two before
    fine_clock: bool,
    caps: u32,
}

impl Host {
    /// Resets the controller and reads what it can do. The reason for a
    /// failure is for the Device Manager.
    pub fn new(regs: Mmio) -> Result<Host, &'static core::ffi::CStr> {
        let caps = regs.r32(CAPABILITIES);
        if caps == u32::MAX {
            return Err(c"its registers do not answer");
        }
        let version = regs.r16(VERSION) & 0xFF;
        let fine_clock = version >= 2;
        let base_mhz = (caps >> 8) & if fine_clock { 0xFF } else { 0x3F };
        if base_mhz == 0 {
            return Err(c"it does not say how fast its clock runs");
        }
        let dma = if caps & CAN_SDMA != 0 { DmaBuffer::new(PIECE) } else { None };
        let host = Host { regs, dma, base_khz: base_mhz * 1000, fine_clock, caps };
        if !host.reset(RESET_ALL) {
            return Err(c"it does not come out of its reset");
        }
        // Everything is reported in the status register, and nothing as
        // an interrupt: nobody listens for one
        host.regs.w16(
            STATUS_ENABLE,
            COMMAND_DONE | TRANSFER_DONE | DMA_BOUNDARY | WINDOW_EMPTY
                | WINDOW_FULL | CARD_WENT_IN | CARD_CAME_OUT,
        );
        host.regs.w16(ERROR_ENABLE, 0x01FF);
        host.regs.w16(SIGNAL_ENABLE, 0);
        host.regs.w16(ERROR_SIGNAL, 0);
        host.regs.w8(TIMEOUT_CONTROL, 0x0E); // the longest there is
        Ok(host)
    }

    pub fn moves_data_itself(&self) -> bool {
        self.dma.is_some()
    }

    pub fn can_high_speed(&self) -> bool {
        self.caps & CAN_HIGH_SPEED != 0
    }

    // --- the socket ---

    /// Is there a card, and has it stopped wobbling in the contacts
    pub fn card_in(&self) -> bool {
        self.regs.r32(PRESENT_STATE) & (CARD_IN | CARD_STABLE) == CARD_IN | CARD_STABLE
    }

    /// Has a card come out since card_out_seen(), even if one is in
    /// again: a card changed quickly is another card, or the same one
    /// that has forgotten everything it was told
    pub fn card_came_out(&self) -> bool {
        self.regs.r16(STATUS) & CARD_CAME_OUT != 0
            || self.regs.r32(PRESENT_STATE) & CARD_IN == 0
    }

    pub fn card_out_seen(&self) {
        self.regs.w16(STATUS, CARD_CAME_OUT | CARD_WENT_IN);
    }

    pub fn write_protected(&self) -> bool {
        self.regs.r32(PRESENT_STATE) & WRITE_ENABLED == 0
    }

    // --- power, clock and wires ---

    /// Power to the card, and a clock slow enough for one that has not
    /// said yet what it can take. False: no voltage an SD card runs on.
    pub fn power_on(&mut self) -> bool {
        let volts = if self.caps & CAN_3V3 != 0 {
            0x7 << 1
        } else if self.caps & CAN_3V0 != 0 {
            0x6 << 1
        } else {
            return false;
        };
        self.regs.w8(HOST_CONTROL, 0); // one wire, the old speed, SDMA
        self.regs.w8(POWER_CONTROL, volts);
        self.regs.w8(POWER_CONTROL, volts | 1);
        // the supply rises, then 74 clocks before the first command
        sleep_ms(20);
        if !self.clock(400) {
            return false;
        }
        sleep_ms(10);
        true
    }

    pub fn power_off(&mut self) {
        self.regs.w16(CLOCK_CONTROL, 0);
        self.regs.w8(POWER_CONTROL, 0);
    }

    pub fn four_wires(&mut self) {
        self.regs.w8(HOST_CONTROL, self.regs.r8(HOST_CONTROL) | FOUR_WIRES);
    }

    pub fn high_speed(&mut self) {
        self.regs.w8(HOST_CONTROL, self.regs.r8(HOST_CONTROL) | HIGH_SPEED);
    }

    /// The fastest clock the divider makes that is not above 'khz'
    pub fn clock(&mut self, khz: u32) -> bool {
        self.regs.w16(CLOCK_CONTROL, 0);
        // the register's N divides by 2N, and 0 not at all
        let n = if self.base_khz <= khz {
            0
        } else {
            let n = self.base_khz.div_ceil(2 * khz);
            if self.fine_clock { n.min(0x3FF) } else { n.next_power_of_two().min(0x80) }
        } as u16;
        let divider = (n & 0xFF) << 8 | (n >> 8 & 3) << 6;
        self.regs.w16(CLOCK_CONTROL, divider | CLOCK_ON);
        let steady = wait_for(150, || {
            (self.regs.r16(CLOCK_CONTROL) & CLOCK_STEADY != 0).then_some(())
        });
        if steady.is_none() {
            return false;
        }
        self.regs.w16(CLOCK_CONTROL, divider | CLOCK_ON | CLOCK_TO_CARD);
        true
    }

    fn reset(&self, what: u8) -> bool {
        self.regs.w8(SOFTWARE_RESET, what);
        wait_for(100, || (self.regs.r8(SOFTWARE_RESET) & what == 0).then_some(())).is_some()
    }

    // --- commands ---

    /// A command without data: the 32 bits the card answered (of a long
    /// answer, see long_answer())
    pub fn command(&mut self, index: u8, arg: u32, answer: Answer) -> Result<u32, Error> {
        let done = self.issue(index, arg, answer, 0, false).and_then(|()| {
            // a card busy after its answer holds the data wire, and the
            // controller reports the end as a transfer's
            if matches!(answer, Answer::Busy) {
                self.wait(TRANSFER_DONE, DATA_MS)?;
            }
            Ok(self.regs.r32(RESPONSE))
        });
        self.settle(done)
    }

    /// The 128 bits of the last long answer, with the bit numbers the
    /// card's specification uses: the controller keeps the CRC in the
    /// low 8 to itself, and everything above it 8 places too low
    pub fn long_answer(&self) -> u128 {
        (0..4).fold(0, |all, i| {
            all | u128::from(self.regs.r32(RESPONSE + 4 * i)) << (32 * i)
        }) << 8
    }

    /// A command with data: blocks of 'block' bytes, at most PIECE bytes
    /// in all
    pub fn transfer(&mut self, index: u8, arg: u32, block: usize, mut data: Data) -> Result<u32, Error> {
        let len = match &data {
            Data::Read(to) => to.len(),
            Data::Write(from) => from.len(),
        };
        assert!(block > 0 && block <= SECTOR && len % block == 0 && len > 0 && len <= PIECE);
        let blocks = (len / block) as u16;

        let mut mode = 0;
        if blocks > 1 {
            // an open-ended command, which the controller ends itself
            mode |= MODE_MANY | MODE_COUNT | MODE_AUTO_STOP;
        }
        if matches!(data, Data::Read(_)) {
            mode |= MODE_READ;
        }
        if let Some(dma) = &mut self.dma {
            if let Data::Write(from) = &data {
                dma.fill(from);
            }
            mode |= MODE_DMA;
        }

        let done = self.ready(true).and_then(|()| {
            if let Some(dma) = &self.dma {
                self.regs.w32(SDMA_ADDRESS, dma.phys());
            }
            self.regs.w16(BLOCK_SIZE, BOUNDARY_BITS | block as u16);
            self.regs.w16(BLOCK_COUNT, blocks);
            self.issue(index, arg, Answer::Short, mode, true)?;
            let answer = self.regs.r32(RESPONSE);
            if self.dma.is_none() {
                self.through_the_window(block, &mut data)?;
            }
            self.wait(TRANSFER_DONE, DATA_MS)?;
            Ok(answer)
        });
        let answer = self.settle(done)?;
        if let (Some(dma), Data::Read(to)) = (&self.dma, &mut data) {
            dma.take(to);
        }
        Ok(answer)
    }

    /// Both wires free: the command before this one is over, and its
    /// data
    fn ready(&self, data: bool) -> Result<(), Error> {
        let busy = INHIBIT_COMMAND | if data { INHIBIT_DATA } else { 0 };
        wait_for(COMMAND_MS, || (self.regs.r32(PRESENT_STATE) & busy == 0).then_some(()))
            .ok_or(Error::Silent)
    }

    fn issue(&self, index: u8, arg: u32, answer: Answer, mode: u16, data: bool) -> Result<(), Error> {
        self.ready(data || matches!(answer, Answer::Busy))?;
        // what is left of the last command - but not of the socket: a
        // card's coming out has to stay seen until somebody acts on it
        self.regs.w16(STATUS, !(CARD_CAME_OUT | CARD_WENT_IN));
        self.regs.w16(ERROR_STATUS, 0xFFFF);
        self.regs.w32(ARGUMENT, arg);
        self.regs.w16(TRANSFER_MODE, mode);
        // writing the command's number is what sends it
        let with_data = if data { 1 << 5 } else { 0 };
        self.regs.w16(COMMAND, u16::from(index) << 8 | answer.bits() | with_data);
        self.wait(COMMAND_DONE, COMMAND_MS)
    }

    /// Waits for a bit of the status register, and clears it. An error,
    /// or a card pulled out, ends the wait at once.
    fn wait(&self, bit: u16, ms: u32) -> Result<(), Error> {
        wait_for(ms, || {
            let status = self.regs.r16(STATUS);
            if self.card_came_out() {
                return Some(Err(Error::NoCard));
            }
            let mut error = 0;
            if status & ANY_ERROR != 0 {
                error = self.regs.r16(ERROR_STATUS);
                // the standard's one exception: with a transfer over,
                // a data timeout beside it means nothing
                if bit == TRANSFER_DONE && status & TRANSFER_DONE != 0 {
                    error &= !ERROR_DATA_TIMEOUT;
                }
            }
            if error & ERROR_NO_ANSWER != 0 {
                return Some(Err(Error::NoAnswer));
            }
            if error != 0 {
                return Some(Err(Error::Wire(error)));
            }
            if status & bit != 0 {
                self.regs.w16(STATUS, bit);
                return Some(Ok(()));
            }
            if status & DMA_BOUNDARY != 0 {
                // Our buffer crosses no boundary, but one may end there,
                // and some controllers want to be told to go on even
                // when there is nowhere left to go.
                self.regs.w16(STATUS, DMA_BOUNDARY);
                if let Some(dma) = &self.dma {
                    self.regs.w32(SDMA_ADDRESS, dma.phys() / BOUNDARY * BOUNDARY + BOUNDARY);
                }
            }
            None
        })
        .unwrap_or(Err(Error::Silent))
    }

    /// The data a word at a time, for a controller without DMA. The
    /// window holds a block, and says when it has one or wants one.
    fn through_the_window(&self, block: usize, data: &mut Data) -> Result<(), Error> {
        match data {
            Data::Read(to) => {
                for piece in to.chunks_exact_mut(block) {
                    self.wait(WINDOW_FULL, DATA_MS)?;
                    for word in piece.chunks_mut(4) {
                        let bytes = self.regs.r32(DATA_WINDOW).to_le_bytes();
                        word.copy_from_slice(&bytes[..word.len()]);
                    }
                }
            }
            Data::Write(from) => {
                for piece in from.chunks_exact(block) {
                    self.wait(WINDOW_EMPTY, DATA_MS)?;
                    for word in piece.chunks(4) {
                        let mut bytes = [0; 4];
                        bytes[..word.len()].copy_from_slice(word);
                        self.regs.w32(DATA_WINDOW, u32::from_le_bytes(bytes));
                    }
                }
            }
        }
        Ok(())
    }

    /// After a command that failed the controller may still be in the
    /// middle of it. Its two halves are reset, which takes nothing from
    /// the card, so that the next command starts from a clean state.
    fn settle<T>(&self, done: Result<T, Error>) -> Result<T, Error> {
        if done.is_err() {
            self.reset(RESET_LINES);
        }
        done
    }
}
