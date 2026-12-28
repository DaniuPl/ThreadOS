//! The light behind a laptop's panel, where Intel's graphics drives it.
//!
//! The light is on for a part of each period of a pulse some two hundred
//! times a second, and how bright it seems is how large that part is. The
//! chip makes the pulse, the firmware sets it up before the system starts,
//! and all there is to do here is to change the part: the "duty". (Changing
//! the rest, the frequency above all, is how a panel comes to hum.)
//!
//! Where the numbers are has changed twice, and is read off the registers
//! themselves rather than off a list of chips:
//!
//!   0xC8250  control; bit 31: the pulse runs
//!   0xC8254  on chipsets up to 2017 (Sunrise and Kaby Point) the period in
//!            the upper half and the duty in the lower; a machine whose
//!            control register lacks bit 30 takes the duty from the
//!            processor's half of the display engine, 0x48254, instead.
//!            On later ones the period alone, all 32 bits
//!   0xC8258  the duty, on those
//!
//! A panel lit by itself (OLED) or told its brightness over DisplayPort has
//! no pulse running here, and is left to the firmware.

use crate::kernel::{KMutex, Mmio, PciDev};
use core::ffi::c_int;

const CPU_DUTY: usize = 0x48254;
const CONTROL: usize = 0xC8250;
const PERIOD: usize = 0xC8254;
const DUTY: usize = 0xC8258;
const WINDOW: usize = 0xC8000 + 0x1000;

const RUNS: u32 = 1 << 31;
const OVERRIDE: u32 = 1 << 30;

#[derive(Clone, Copy, PartialEq)]
enum Where {
    Processor,
    LowHalf,
    Own,
}

struct Light {
    regs: Mmio,
    duty: Where,
    period: u32,
}

impl Light {
    /// What the registers say, if they can be believed
    fn recognise(regs: Mmio) -> Option<Light> {
        let control = regs.r32(CONTROL);
        if control == !0 || control & RUNS == 0 {
            return None;
        }
        let both = regs.r32(PERIOD);
        let (period, low) = (both >> 16, both & 0xFFFF);
        // (A period in 32 bits is a hundred thousand or so: a one or a
        // three in the upper half, and more than that in the lower)
        let light = if period >= 16 && low <= period {
            let duty = if control & OVERRIDE != 0 { Where::LowHalf } else { Where::Processor };
            Light { regs, duty, period }
        } else {
            Light { regs, duty: Where::Own, period: both }
        };
        (light.period != 0 && (1..=light.period).contains(&light.get())).then_some(light)
    }

    fn get(&self) -> u32 {
        match self.duty {
            Where::Processor => self.regs.r32(CPU_DUTY) & 0xFFFF,
            Where::LowHalf => self.regs.r32(PERIOD) & 0xFFFF,
            Where::Own => self.regs.r32(DUTY),
        }
    }

    fn set(&self, duty: u32) {
        let duty = duty.min(self.period);
        let (reg, keep) = match self.duty {
            Where::Processor => (CPU_DUTY, 0xFFFF_0000),
            Where::LowHalf => (PERIOD, 0xFFFF_0000),
            Where::Own => (DUTY, 0),
        };
        self.regs.w32(reg, self.regs.r32(reg) & keep | duty);
    }
}

static LIGHT: KMutex<Option<Light>> = KMutex::new(c"backlight", None);

const INTEL: u16 = 0x8086;

/// 1 = this machine's panel is lit by Intel's pulse
#[no_mangle]
pub extern "C" fn intelbl_find() -> c_int {
    // a display that starts with the machine, or one beside another
    for sub in [0x00, 0x80] {
        for n in 0..4 {
            let Some(dev) = PciDev::find(0x03, sub, 0x00, n) else { break };
            if dev.vendor() != INTEL {
                continue;
            }
            let light = dev
                .memory_bar(0)
                .and_then(|at| Mmio::map(at, WINDOW))
                .and_then(Light::recognise);
            if light.is_some() {
                *LIGHT.lock() = light;
                return 1;
            }
        }
    }
    0
}

/// How much of the period it is lit, in thousandths; -1 = not this one's
#[no_mangle]
pub extern "C" fn intelbl_get() -> c_int {
    match &*LIGHT.lock() {
        Some(l) => ((u64::from(l.get()) * 1000 + u64::from(l.period) / 2) / u64::from(l.period)) as c_int,
        None => -1,
    }
}

#[no_mangle]
pub extern "C" fn intelbl_set(thousandths: c_int) {
    if let Some(l) = &*LIGHT.lock() {
        let part = thousandths.clamp(0, 1000) as u64;
        l.set(((u64::from(l.period) * part + 500) / 1000) as u32);
    }
}
