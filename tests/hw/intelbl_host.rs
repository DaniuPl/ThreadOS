//! kernel/rust/intelbl.rs on the host, on registers made up here: what it
//! finds in each layout Intel's chips have had, what it writes, and what
//! it leaves alone. scripts/tests/t_backlight.py runs it; every line is
//! "ok ..." or "BAD ...".

#[path = "../../kernel/rust/intelbl.rs"]
#[allow(dead_code)]
mod intelbl;

/// As much of kernel/rust/kernel.rs as it asks for
mod kernel {
    use std::cell::RefCell;
    use std::collections::BTreeMap;
    use std::sync::Mutex;

    thread_local! {
        pub static REGS: RefCell<BTreeMap<usize, u32>> = RefCell::new(BTreeMap::new());
        pub static CARDS: RefCell<Vec<(u8, u16)>> = RefCell::new(Vec::new());
    }

    pub struct Mmio(usize);
    impl Mmio {
        pub fn map(_at: u64, len: usize) -> Option<Mmio> {
            Some(Mmio(len))
        }
        pub fn r32(&self, off: usize) -> u32 {
            assert!(off + 4 <= self.0);
            REGS.with(|r| r.borrow().get(&off).copied().unwrap_or(0))
        }
        pub fn w32(&self, off: usize, v: u32) {
            assert!(off + 4 <= self.0);
            REGS.with(|r| r.borrow_mut().insert(off, v));
        }
    }

    pub struct PciDev(u16);
    impl PciDev {
        pub fn find(base: u8, sub: u8, _progif: u8, n: i32) -> Option<PciDev> {
            assert_eq!(base, 3);
            CARDS.with(|c| {
                let c = c.borrow();
                let mut of = c.iter().filter(|c| c.0 == sub);
                of.nth(n as usize).map(|c| PciDev(c.1))
            })
        }
        pub fn vendor(&self) -> u16 {
            self.0
        }
        pub fn memory_bar(&self, _n: usize) -> Option<u64> {
            Some(0xF000_0000)
        }
    }

    pub struct KMutex<T>(Mutex<T>);
    impl<T> KMutex<T> {
        pub const fn new(_name: &std::ffi::CStr, t: T) -> Self {
            KMutex(Mutex::new(t))
        }
        pub fn lock(&self) -> std::sync::MutexGuard<'_, T> {
            self.0.lock().unwrap()
        }
    }
}

const CPU: usize = 0x48254;
const CTL: usize = 0xC8250;
const TWO: usize = 0xC8254;
const THREE: usize = 0xC8258;

/// The registers before, whether it is found and how bright, and the
/// registers after 25 per cent of the period
struct Case {
    what: &'static str,
    cards: &'static [(u8, u16)],
    before: &'static [(usize, u32)],
    lit: i32,
    after: &'static [(usize, u32)],
}

const INTEL: &[(u8, u16)] = &[(0x00, 0x8086)];

const CASES: &[Case] = &[
    Case {
        what: "period and duty in one word (Broadwell, Skylake)",
        cards: INTEL,
        before: &[(CTL, 0xC000_0000), (TWO, 7500 << 16 | 6000), (CPU, 0x1234_5678)],
        lit: 800,
        after: &[(CTL, 0xC000_0000), (TWO, 7500 << 16 | 1875), (CPU, 0x1234_5678)],
    },
    Case {
        what: "the duty on the processor's side (Ivy Bridge, some Haswells)",
        cards: INTEL,
        before: &[(CTL, 0x8000_0000), (TWO, 4882 << 16 | 77), (CPU, 0xABCD_0000 | 2441)],
        lit: 500,
        after: &[(CTL, 0x8000_0000), (TWO, 4882 << 16 | 77), (CPU, 0xABCD_0000 | 1221)],
    },
    Case {
        what: "three words, 96000 to the period (Coffee Lake and later)",
        cards: INTEL,
        before: &[(CTL, 0x8000_0000), (TWO, 96000), (THREE, 48000)],
        lit: 500,
        after: &[(CTL, 0x8000_0000), (TWO, 96000), (THREE, 24000)],
    },
    Case {
        what: "three words, a fast pulse (960)",
        cards: INTEL,
        before: &[(CTL, 0x8000_0000), (TWO, 960), (THREE, 960)],
        lit: 1000,
        after: &[(CTL, 0x8000_0000), (TWO, 960), (THREE, 240)],
    },
    Case {
        what: "beside another maker's card, and not the first display",
        cards: &[(0x00, 0x10DE), (0x80, 0x8086)],
        before: &[(CTL, 0xC000_0000), (TWO, 1000 << 16 | 100)],
        lit: 100,
        after: &[(CTL, 0xC000_0000), (TWO, 1000 << 16 | 250)],
    },
    Case {
        what: "no pulse (a panel that lights itself)",
        cards: INTEL,
        before: &[(CTL, 0), (TWO, 7500 << 16 | 6000)],
        lit: -1,
        after: &[(CTL, 0), (TWO, 7500 << 16 | 6000)],
    },
    Case {
        what: "a card that is switched off (all ones)",
        cards: INTEL,
        before: &[(CTL, !0), (TWO, !0), (THREE, !0), (CPU, !0)],
        lit: -1,
        after: &[(CTL, !0), (TWO, !0), (THREE, !0), (CPU, !0)],
    },
    Case {
        what: "a duty longer than its period",
        cards: INTEL,
        before: &[(CTL, 0x8000_0000), (TWO, 96000), (THREE, 96001)],
        lit: -1,
        after: &[(CTL, 0x8000_0000), (TWO, 96000), (THREE, 96001)],
    },
    Case {
        what: "another maker's card alone",
        cards: &[(0x00, 0x1002)],
        before: &[(CTL, 0xC000_0000), (TWO, 7500 << 16 | 6000)],
        lit: -1,
        after: &[(CTL, 0xC000_0000), (TWO, 7500 << 16 | 6000)],
    },
];

fn main() {
    for c in CASES {
        kernel::CARDS.with(|k| *k.borrow_mut() = c.cards.to_vec());
        kernel::REGS.with(|r| *r.borrow_mut() = c.before.iter().copied().collect());
        let found = intelbl::intelbl_find() == 1;
        let lit = if found { intelbl::intelbl_get() } else { -1 };
        if found {
            intelbl::intelbl_set(250);
        }
        let after: Vec<_> = kernel::REGS.with(|r| r.borrow().iter().map(|(a, b)| (*a, *b)).collect());
        let mut want = c.after.to_vec();
        want.sort();
        let ok = lit == c.lit && after == want;
        println!("{} {}: {} {:x?}", if ok { "ok" } else { "BAD" }, c.what, lit, after);
    }
}
