//! The I2C controller laptops have: Synopsys' DesignWare, by its
//! databook, in Intel's chipsets since 2013 (as "Serial IO") and in
//! AMD's since Ryzen.
//!
//! Two queues between us and the wire. A transfer is a list of commands
//! put into one - send this byte, fetch one - and what was fetched comes
//! out of the other. The bus has one master here and one transfer at a
//! time, and is polled: a touchpad's report takes about a millisecond to
//! come over.
//!
//! What a device means by its bytes is its driver's business (i2chid.rs).

use core::ffi::CStr;
use core::fmt;

use crate::kernel::{sleep_ms, wait_for, Mmio};

// The registers (the databook's names without their IC_)
const CON: usize = 0x00;
const TAR: usize = 0x04;
const DATA_CMD: usize = 0x10;
const SLOW_HIGH: usize = 0x14;
const SLOW_LOW: usize = 0x18;
const FAST_HIGH: usize = 0x1C;
const FAST_LOW: usize = 0x20;
const INTR_MASK: usize = 0x30;
const RAW_INTR: usize = 0x34;
const CLR_INTR: usize = 0x40;
const CLR_ABORT: usize = 0x54;
const CLR_STOP: usize = 0x60;
const ENABLE: usize = 0x6C;
const STATUS: usize = 0x70;
const QUEUED: usize = 0x74; // TXFLR
const FETCHED: usize = 0x78; // RXFLR
const DATA_HOLD: usize = 0x7C;
const ABORT_SOURCE: usize = 0x80;
const ENABLED: usize = 0x9C;
const PARAMETERS: usize = 0xF4;
const VERSION: usize = 0xF8;
const TYPE: usize = 0xFC;

/// How much of the controller's window we use: Intel's own registers,
/// around the DesignWare ones, end before this
pub const WINDOW: usize = 0x1000;

/// What TYPE reads in every one of them ("DW", then a number)
const DESIGNWARE: u32 = 0x4457_0140;

const CON_MASTER: u32 = 1 << 0;
const CON_SLOW: u32 = 1 << 1;
const CON_FAST: u32 = 2 << 1;
const CON_RESTART: u32 = 1 << 5;
const CON_NOT_A_SLAVE: u32 = 1 << 6;

const FETCH: u32 = 1 << 8;
const STOP: u32 = 1 << 9;
const RESTART: u32 = 1 << 10;

const RAW_ABORT: u32 = 1 << 6;
const RAW_STOP: u32 = 1 << 9;

const ENABLE_ABORT: u32 = 1 << 1;

const NO_ACK_ADDRESS: u32 = 1 << 0;
const NO_ACK_DATA: u32 = 1 << 3;
const LOST_BUS: u32 = 1 << 12;

const STATUS_FETCHED: u32 = 1 << 3;

/// Registers of Intel's own that hold the controller in reset
#[derive(Clone, Copy, PartialEq)]
pub enum Wrap {
    None,
    /// On PCI, since Skylake
    Pci,
    /// Described by ACPI: Haswell, Broadwell, and the Atoms
    Acpi,
}

/// The clock's shape on the wire, in the controller's own clock. The
/// firmware knows it best; zeros where it does not say.
#[derive(Clone, Copy, Default)]
pub struct Timing {
    pub high: u32,
    pub low: u32,
    pub hold: u32,
}

impl Timing {
    /// The controllers run at 100 to 216 MHz and none says at what. So
    /// this counts for the fastest: on another the bus is slower than it
    /// could be, and never faster than the device can follow.
    const fn for_speed(fast: bool) -> Timing {
        const MHZ: u32 = 216;
        // the least the I2C specification allows, high and low
        let (high, low) = if fast { (600, 1300) } else { (4000, 4700) };
        Timing { high: (high * MHZ).div_ceil(1000), low: (low * MHZ).div_ceil(1000), hold: 300 * MHZ / 1000 }
    }
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Error {
    /// Nobody answers at that address: not there, or asleep
    Nobody,
    /// The device stopped taking bytes half way
    Refused,
    /// Somebody else spoke at the same time
    Lost,
    /// The controller gave up for another reason (its abort register)
    Abort(u32),
    /// Nothing happened at all: a wire held down
    Stuck,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        match *self {
            Error::Nobody => write!(f, "nothing answers at its address"),
            Error::Refused => write!(f, "it stopped listening"),
            Error::Lost => write!(f, "somebody else took the bus"),
            Error::Abort(why) => write!(f, "the controller gave up ({:#x})", why),
            Error::Stuck => write!(f, "the bus is stuck"),
        }
    }
}

pub struct Bus {
    regs: Mmio,
    fast: bool,
    timing: Timing,
    hold: bool,
    to_send: u32,
    to_fetch: u32,
    /// The answer is not waited for at once: with nobody touching the
    /// device the core can sleep through the millisecond the bus takes
    pub patient: bool,
}

impl Bus {
    pub fn new(regs: Mmio, wrap: Wrap, fast: bool, timing: Timing) -> Result<Bus, &'static CStr> {
        match wrap {
            // out of reset, the controller and its DMA engine
            Wrap::Pci => regs.w32(0x204, 7),
            Wrap::Acpi => {
                regs.w32(0x800, regs.r32(0x800) | 1); // its clock
                regs.w32(0x804, regs.r32(0x804) | 3);
            }
            Wrap::None => {}
        }
        if regs.r32(TYPE) != DESIGNWARE {
            return Err(c"its I2C controller is one we do not know");
        }
        let parameters = regs.r32(PARAMETERS);
        // "1.11*", written in letters: the first with a hold time
        let hold = regs.r32(VERSION) >= 0x3131_312A;
        let usual = Timing::for_speed(fast);
        let or = |given: u32, usual: u32| if given != 0 { given } else { usual };
        let bus = Bus {
            regs,
            fast,
            timing: Timing {
                high: or(timing.high, usual.high).min(0xFFFF),
                low: or(timing.low, usual.low).min(0xFFFF),
                hold: or(timing.hold, usual.hold).min(0xFFFF),
            },
            hold,
            to_send: (parameters >> 16 & 0xFF) + 1,
            to_fetch: (parameters >> 8 & 0xFF) + 1,
            patient: true,
        };
        if !bus.off() {
            return Err(c"its I2C controller does not stop");
        }
        Ok(bus)
    }

    /// The registers that matter are taken only while it is off
    fn off(&self) -> bool {
        if self.regs.r32(ENABLED) & 1 == 0 {
            self.regs.w32(ENABLE, 0);
            return true;
        }
        self.regs.w32(ENABLE, 0);
        let is_off = || (self.regs.r32(ENABLED) & 1 == 0).then_some(());
        if wait_for(20, is_off).is_some() {
            return true;
        }
        // in the middle of something that will not end: told to drop it
        self.regs.w32(ENABLE, 1);
        self.regs.w32(ENABLE, 1 | ENABLE_ABORT);
        wait_for(20, || (self.regs.r32(ENABLE) & ENABLE_ABORT == 0).then_some(()));
        self.regs.w32(ENABLE, 0);
        wait_for(20, is_off).is_some()
    }

    fn on(&self, address: u16) {
        let r = &self.regs;
        let speed = if self.fast { CON_FAST } else { CON_SLOW };
        r.w32(CON, CON_MASTER | speed | CON_RESTART | CON_NOT_A_SLAVE);
        let (high, low) = if self.fast { (FAST_HIGH, FAST_LOW) } else { (SLOW_HIGH, SLOW_LOW) };
        r.w32(high, self.timing.high);
        r.w32(low, self.timing.low);
        if self.hold {
            // sending, and in the upper half receiving
            r.w32(DATA_HOLD, self.timing.hold | 1 << 16);
        }
        r.w32(TAR, u32::from(address & 0x7F));
        r.w32(INTR_MASK, 0);
        r.w32(ENABLE, 1);
        r.r32(CLR_INTR);
    }

    /// Bytes to a device, then bytes from it, without letting go of the
    /// bus in between. Either may be nothing.
    pub fn transfer(&mut self, address: u16, send: &[u8], fetch: &mut [u8]) -> Result<(), Error> {
        let total = send.len() + fetch.len();
        if total == 0 {
            return Ok(());
        }
        if !self.off() {
            return Err(Error::Stuck);
        }
        self.on(address);
        let result = self.run(send, fetch, total);
        if !self.off() && result.is_ok() {
            return Err(Error::Stuck);
        }
        result
    }

    fn run(&mut self, send: &[u8], fetch: &mut [u8], total: usize) -> Result<(), Error> {
        let r = &self.regs;
        let (mut next, mut got) = (0usize, 0usize);
        let mut slept = false;
        loop {
            // One round: whatever can be done now. Something every time,
            // or the wire is dead: a byte takes a tenth of a millisecond
            // even on a slow bus.
            let moved = wait_for(100, || {
                let raw = r.r32(RAW_INTR);
                if raw & RAW_ABORT != 0 {
                    let why = r.r32(ABORT_SOURCE);
                    r.r32(CLR_ABORT);
                    return Some(Err(match why {
                        w if w & NO_ACK_ADDRESS != 0 => Error::Nobody,
                        w if w & NO_ACK_DATA != 0 => Error::Refused,
                        w if w & LOST_BUS != 0 => Error::Lost,
                        w => Error::Abort(w),
                    }));
                }
                let mut any = false;
                // (no more than was asked for: a controller that lost its
                // power reads as all ones, and offers bytes without end)
                let asked = next.saturating_sub(send.len());
                while got < asked && r.r32(FETCHED) > 0 && r.r32(STATUS) & STATUS_FETCHED != 0 {
                    fetch[got] = r.r32(DATA_CMD) as u8;
                    got += 1;
                    any = true;
                }
                // No more asked for than there is room to put it in
                let mut room = self.to_send.saturating_sub(r.r32(QUEUED));
                while next < total && room > 0 {
                    let mut c = match send.get(next) {
                        Some(b) => u32::from(*b),
                        None => {
                            if (next - send.len() - got) as u32 >= self.to_fetch {
                                break;
                            }
                            FETCH
                        }
                    };
                    if next == send.len() && next > 0 {
                        c |= RESTART;
                    }
                    if next == total - 1 {
                        c |= STOP;
                    }
                    r.w32(DATA_CMD, c);
                    next += 1;
                    room -= 1;
                    any = true;
                }
                let over = next == total && got == fetch.len() && raw & RAW_STOP != 0;
                if over {
                    r.r32(CLR_STOP);
                }
                (any || over).then_some(Ok(over))
            });
            match moved {
                None => return Err(Error::Stuck),
                Some(Err(e)) => return Err(e),
                Some(Ok(true)) => return Ok(()),
                Some(Ok(false)) => {}
            }
            // All of it is with the controller: nothing to do until the
            // next tick, by when a report has long come
            if self.patient && next == total && !slept && total - got > 8 {
                slept = true;
                sleep_ms(1);
            }
        }
    }
}
