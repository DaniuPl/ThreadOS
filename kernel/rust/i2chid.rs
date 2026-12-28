//! HID over I2C: touchpads, by Microsoft's "HID over I2C Protocol
//! Specification" 1.0, which is how nearly every laptop since 2013 has
//! its touchpad wired.
//!
//! The device has a page of registers. One, whose number the firmware
//! gives, says where the rest are; the rest take commands ("wake up",
//! "start anew", "report fingers") and give the same descriptions a USB
//! device gives. A report is then simply read off the device.
//!
//! When there is one to read is told by a wire of its own, through a GPIO
//! controller which is a different one in every chipset. That wire is
//! not listened to: the device is asked. One with nothing to say answers
//! with a length of zero, so asking costs a millisecond of the bus and
//! no more, and it is done rarely until a finger comes down.
//!
//! One thread has all the devices and their controllers, so nothing here
//! needs a lock.

use core::ffi::{c_int, CStr};

use crate::dwi2c::{Bus, Error, Timing, Wrap, WINDOW};
use crate::kernel::{self, say, sleep_ms, start_thread_on, Mmio, Reserve};
use crate::touchpad::{Act, Hand, Layout, Order};

const MOST: usize = 4; // I2CDEV_MAX

/// struct i2c_place (kernel/include/i2cdev.h)
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Place {
    regs: u64,
    high: u32,
    low: u32,
    hold: u32,
    speed: u32,
    address: u16,
    descriptor: u16,
    wrap: u32,
}

const _: () = assert!(core::mem::size_of::<Place>() == 32);
const _: () = assert!(core::mem::offset_of!(Place, address) == 24);

/// What a device turned out to be (I2C_IS_*)
#[derive(Clone, Copy, PartialEq)]
#[repr(i32)]
enum Is {
    Unknown = 0,
    Touchpad = 1,
    Mouse = 2,
    Keyboard = 3,
    Other = 4,
}

impl Is {
    /// By the C side's reading of its reports
    fn from_c(is: c_int) -> Is {
        match is {
            2 => Is::Mouse,
            3 => Is::Keyboard,
            _ => Is::Other,
        }
    }
}

// The commands (the specification's 7.2), and the kinds of report
const RESET: u8 = 1;
const SET_REPORT: u8 = 3;
const SET_POWER: u8 = 8;
const FEATURE: u8 = 3 << 4;

/// The longest report read, its length included: ten fingers of a pad
/// take under a hundred bytes
const LONGEST: usize = 512;
/// And the longest description of one (Linux's limit as well)
const LONGEST_LAYOUT: usize = 4096;

/// Without a finger on it a pad is asked this often
const IDLE_MS: u32 = 30;
/// What has not been touched for so long, more rarely still
const RESTING_MS: u32 = 60;
const RESTING_AFTER_MS: u32 = 60_000;
/// Reports taken in one go: a pad makes them faster than the timer
/// ticks, and keeps those not yet fetched
const AT_ONCE: usize = 4;
/// The bus is asked at every tick for so long after the last touch: the
/// next one is likely to come soon
const AWAKE_MS: u32 = 300;
/// Not again: twelve days (a wait longer than half of what the clock
/// counts would look like one that is over)
const NEVER_MS: u32 = u32::MAX / 4;
/// Without an answer for so long, a device is started again
const LOST_MS: u32 = 2_000;

/// The HID descriptor (5.1): thirty bytes, all of them numbers of two
#[derive(Clone, Copy, Default)]
struct Registers {
    layout_length: u16,
    layout: u16,
    input_length: u16,
    command: u16,
    data: u16,
    vendor: u16,
    product: u16,
}

impl Registers {
    const BYTES: usize = 30;

    fn read(b: &[u8; Self::BYTES]) -> Option<Registers> {
        let at = |i: usize| u16::from_le_bytes([b[2 * i], b[2 * i + 1]]);
        // its own length, and the version, which is 1.00 everywhere
        if usize::from(at(0)) != Self::BYTES || at(1) != 0x0100 {
            return None;
        }
        Some(Registers {
            layout_length: at(2),
            layout: at(3),
            input_length: at(5),
            command: at(8),
            data: at(9),
            vendor: at(10),
            product: at(11),
        })
    }
}

/// Why a device is not started
enum Trouble {
    Bus(Error),
    Said(&'static CStr),
}

impl From<Error> for Trouble {
    fn from(e: Error) -> Self {
        Trouble::Bus(e)
    }
}

struct Device {
    place: Place,
    /// Which of the controllers it is on; None = there is none that works
    bus: Option<usize>,
    regs: Registers,
    is: Is,
    layout: Layout,
    hand: Hand,
    running: bool,
    /// When it last answered
    heard: u32,
    /// It refuses to be read when it has nothing to say, which the
    /// specification does not allow and some do
    shy: bool,
    /// Starts that failed
    tries: u32,
    next: u32,
    touched: u32,
}

struct Everything {
    places: [Place; MOST],
    n: usize,
    report: [u8; LONGEST],
    layout: [u8; LONGEST_LAYOUT],
}

static EVERYTHING: Reserve<Everything> = Reserve::new(Everything {
    places: [Place { regs: 0, high: 0, low: 0, hold: 0, speed: 0, address: 0, descriptor: 0, wrap: 0 }; MOST],
    n: 0,
    report: [0; LONGEST],
    layout: [0; LONGEST_LAYOUT],
});

fn act(a: Act) {
    kernel::pointer(a.dx, a.dy, a.buttons, a.wheel);
}

impl Device {
    fn new(place: Place) -> Device {
        Device {
            place,
            bus: None,
            regs: Registers::default(),
            is: Is::Unknown,
            layout: Layout::default(),
            hand: Hand::new(),
            running: false,
            heard: 0,
            shy: false,
            tries: 0,
            next: 0,
            touched: 0,
        }
    }

    fn command(&self, bus: &mut Bus, opcode: u8, low: u8) -> Result<(), Error> {
        let [a, b] = self.regs.command.to_le_bytes();
        bus.transfer(self.place.address, &[a, b, low, opcode], &mut [])
    }

    /// Writes a feature report
    fn set(&self, bus: &mut Bus, order: &Order) -> Result<(), Error> {
        let mut m = [0u8; 48];
        let mut n = 0;
        let mut add = |b: &[u8]| {
            m[n..n + b.len()].copy_from_slice(b);
            n += b.len();
        };
        add(&self.regs.command.to_le_bytes());
        // an id that does not fit its four bits comes after them
        add(&[FEATURE | order.report.min(15), SET_REPORT]);
        if order.report >= 15 {
            add(&[order.report]);
        }
        add(&self.regs.data.to_le_bytes());
        // the length counts itself, and the id where the reports have one
        let id = usize::from(order.report != 0);
        add(&((2 + id + order.bytes) as u16).to_le_bytes());
        add(&[order.report][..id]);
        add(&order.body[..order.bytes]);
        bus.transfer(self.place.address, &m[..n], &mut [])
    }

    /// From a device nobody has spoken to, to one that reports
    fn start(&mut self, bus: &mut Bus, layout: &mut [u8; LONGEST_LAYOUT], index: usize) -> Result<(), Trouble> {
        let address = self.place.address;
        let mut raw = [0u8; Registers::BYTES];
        bus.transfer(address, &self.place.descriptor.to_le_bytes(), &mut raw)?;
        self.regs = Registers::read(&raw).ok_or(Trouble::Said(c"what it says of itself makes no sense"))?;

        self.command(bus, SET_POWER, 0)?;
        sleep_ms(20);
        self.command(bus, RESET, 0)?;
        // It answers with a report of no length once it is done, or with
        // nothing at all until then
        let mut empty = [0u8; 2];
        for _ in 0..50 {
            sleep_ms(20);
            if bus.transfer(address, &[], &mut empty).is_ok() {
                break;
            }
        }
        // (a reset puts some back to sleep)
        let _ = self.command(bus, SET_POWER, 0);

        let length = usize::from(self.regs.layout_length);
        let layout = match layout.get_mut(..length) {
            Some(l) if length > 0 => l,
            _ => return Err(Trouble::Said(c"its description is too long to be one")),
        };
        bus.transfer(address, &self.regs.layout.to_le_bytes(), layout)?;

        self.is = match Layout::read(layout) {
            Some(l) => {
                // As a mouse it would do too, but only what its maker
                // thought of: it is asked for the fingers themselves
                for k in 0.. {
                    let Some(order) = l.order(k) else { break };
                    self.set(bus, &order)?;
                }
                self.layout = l;
                self.hand = Hand::on(&l);
                Is::Touchpad
            }
            None => Is::from_c(kernel::i2c_layout(index, layout)
                .ok_or(Trouble::Said(c"its description cannot be followed"))?),
        };
        Ok(())
    }

    /// Asks for a report and passes on what it says: whether there was one
    fn poll(&mut self, bus: &mut Bus, buf: &mut [u8; LONGEST], index: usize, now: u32) -> Result<bool, Error> {
        let want = usize::from(self.regs.input_length).clamp(2, LONGEST);
        bus.transfer(self.place.address, &[], &mut buf[..want])?;
        let length = usize::from(u16::from_le_bytes([buf[0], buf[1]]));
        // Zero is "nothing new". So is what a device sends that did not
        // expect to be asked: all ones, or more than it said it ever would
        if length <= 2 || length > want {
            return Ok(false);
        }
        let report = &buf[2..length];
        self.touched = now;
        if self.is == Is::Touchpad {
            if let Some(f) = self.layout.frame(report) {
                self.hand.report(&f, now, kernel::since_a_key(), &mut act);
            }
        } else {
            kernel::i2c_report(index, report);
        }
        Ok(true)
    }

    /// Whatever is to be done with this device now
    fn turn(&mut self, buses: &mut [Option<Bus>; MOST], all: &mut (&mut [u8; LONGEST], &mut [u8; LONGEST_LAYOUT]),
            index: usize, now: u32) {
        let Some(bus) = self.bus.and_then(|b| buses[b].as_mut()) else {
            return;
        };
        if self.running {
            bus.patient = !self.hand.active() && now.wrapping_sub(self.touched) >= AWAKE_MS;
            for _ in 0..AT_ONCE {
                match self.poll(bus, all.0, index, now) {
                    Ok(more) => {
                        self.heard = now;
                        if !more {
                            break;
                        }
                    }
                    Err(Error::Nobody) if self.shy => {
                        self.heard = now;
                        break;
                    }
                    Err(e) => {
                        if now.wrapping_sub(self.heard) >= LOST_MS {
                            say!("[ !! ] I2C device at {:#x}: {}; it is started again", self.place.address, e);
                            self.hand.let_go(&mut act);
                            self.running = false;
                            self.tries = 0;
                            // If it then answers as if nothing had been
                            // wrong, that was its way of saying "nothing"
                            self.shy = e == Error::Nobody;
                        }
                        break;
                    }
                }
            }
            self.hand.tick(now, &mut act);
            let quiet = now.wrapping_sub(self.touched);
            self.next = now.wrapping_add(match quiet {
                // nothing here listens to it
                _ if self.is == Is::Other => NEVER_MS,
                _ if self.hand.active() || quiet < AWAKE_MS => 0,
                q if q < RESTING_AFTER_MS => IDLE_MS,
                _ => RESTING_MS,
            });
            return;
        }
        match self.start(bus, all.1, index) {
            Ok(()) => {
                self.running = true;
                // (the start took a while)
                self.touched = kernel::now_ms();
                self.heard = self.touched;
                let r = &self.regs;
                kernel::i2c_state(index, self.is as c_int, r.vendor, r.product, None);
                say!("[ OK ] I2C: {:04x}:{:04x} at {:#x} is {}", r.vendor, r.product, self.place.address,
                     match self.is {
                         Is::Touchpad => "a touchpad",
                         Is::Mouse => "a touchpad that acts as a mouse",
                         Is::Keyboard => "a keyboard",
                         _ => "something we have no use for",
                     });
                if self.is == Is::Touchpad {
                    say!("       {} by {} mm", self.layout.width / 100, self.layout.height / 100);
                }
            }
            Err(why) => {
                // Some need a while after they are given power, and some
                // answer only once they were asked before
                self.tries += 1;
                self.next = now.wrapping_add(500 * self.tries);
                if self.tries < 6 {
                    return;
                }
                self.next = now.wrapping_add(NEVER_MS);
                let r = &self.regs;
                let said = match why {
                    Trouble::Said(s) => s,
                    Trouble::Bus(Error::Nobody) => c"nothing answers at its address",
                    Trouble::Bus(Error::Stuck) => c"its bus is stuck",
                    Trouble::Bus(_) => c"it does not talk to us",
                };
                kernel::i2c_state(index, self.is as c_int, r.vendor, r.product, Some(said));
                match why {
                    Trouble::Said(s) => say!("[ !! ] I2C device at {:#x}: {}", self.place.address, s.to_str().unwrap_or("")),
                    Trouble::Bus(e) => say!("[ !! ] I2C device at {:#x}: {}", self.place.address, e),
                }
            }
        }
    }
}

extern "C" fn watch(all: &'static mut Everything) {
    let Everything { places, n, report, layout } = all;
    let mut buses: [Option<Bus>; MOST] = [const { None }; MOST];
    let mut devices: [Option<Device>; MOST] = [const { None }; MOST];

    for i in 0..*n {
        let p = places[i];
        let mut d = Device::new(p);
        // One controller has several devices, and one speed: the slowest
        let same = places[..i].iter().position(|q| q.regs == p.regs);
        if let Some(first) = same {
            d.bus = devices[first].as_ref().and_then(|d| d.bus);
        } else {
            let slowest = places[..*n].iter().filter(|q| q.regs == p.regs).map(|q| q.speed).min();
            let wrap = match p.wrap {
                1 => Wrap::Pci,
                2 => Wrap::Acpi,
                _ => Wrap::None,
            };
            let timing = Timing { high: p.high, low: p.low, hold: p.hold };
            match Mmio::map(p.regs, WINDOW).ok_or(c"its controller cannot be reached")
                .and_then(|regs| Bus::new(regs, wrap, slowest.unwrap_or(0) >= 400_000, timing)) {
                Ok(bus) => {
                    buses[i] = Some(bus);
                    d.bus = Some(i);
                }
                Err(why) => {
                    say!("[ !! ] I2C device at {:#x}: {}", p.address, why.to_str().unwrap_or(""));
                }
            }
        }
        if d.bus.is_none() {
            kernel::i2c_state(i, Is::Unknown as c_int, 0, 0, Some(c"its I2C controller does not work"));
        }
        devices[i] = Some(d);
    }
    if buses.iter().all(Option::is_none) {
        return;
    }

    let mut buffers = (report, layout);
    loop {
        for (i, d) in devices.iter_mut().enumerate() {
            let now = kernel::now_ms();
            if let Some(d) = d {
                if now.wrapping_sub(d.next) as i32 >= 0 {
                    d.turn(&mut buses, &mut buffers, i, now);
                }
            }
        }
        sleep_ms(1);
    }
}

/// # Safety
/// 'places' points at 'n' of them. Called once, before anything else here.
#[no_mangle]
pub unsafe extern "C" fn i2chid_start(places: *const Place, n: c_int) {
    let n = usize::try_from(n).unwrap_or(0).min(MOST);
    let Some(all) = EVERYTHING.take() else { return };
    // SAFETY: the caller's promise
    all.places[..n].copy_from_slice(unsafe { core::slice::from_raw_parts(places, n) });
    all.n = n;
    start_thread_on(c"i2chid", watch, all);
}
