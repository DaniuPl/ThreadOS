//! A touchpad's fingers, and what they mean.
//!
//! A touchpad left alone pretends to be a mouse: one finger moves the
//! pointer, and whether two of them scroll is up to its maker. Asked to
//! (Microsoft's "Precision Touchpad" reports, which every laptop since
//! Windows 8.1 speaks), it says where each finger is instead, and the
//! rest is ours: the pointer, taps, scrolling, which button a press of
//! the whole pad was.
//!
//! Two halves. `Layout` reads the device's own description of its
//! reports - bytes from a chip nobody here has seen, so every number is
//! checked - and takes a report apart by it. `Hand` turns the fingers
//! into a mouse. Neither touches the machine: the host's tests and
//! scripts/fuzz_parsers.py run this file as it is.
//!
//! Lengths are in hundredths of a millimetre, from the size the device
//! gives itself: a millimetre of finger is the same movement on every
//! pad, however many points its maker counts across it.

/// Fingers a report can carry, and a hand can put down
pub const FINGERS: usize = 10;

// Usages, as page << 16 | usage (HID Usage Tables: generic desktop,
// buttons, digitizers)
const X: u32 = 0x0001_0030;
const Y: u32 = 0x0001_0031;
const BUTTON_PAGE: u32 = 0x0009;
const TOUCH_PAD: u32 = 0x000D_0005;
const FINGER: u32 = 0x000D_0022;
const TIP: u32 = 0x000D_0042;
const CONFIDENCE: u32 = 0x000D_0047;
const CONTACT: u32 = 0x000D_0051;
const INPUT_MODE: u32 = 0x000D_0052;
const COUNT: u32 = 0x000D_0054;
const SURFACE_SWITCH: u32 = 0x000D_0057;
const BUTTON_SWITCH: u32 = 0x000D_0058;

/// The value of INPUT_MODE that asks for fingers (0 is the mouse)
const MODE_TOUCHPAD: u32 = 3;

/// A pad that does not say how large it is: a common laptop's
const USUAL_WIDTH: i32 = 100_00;

/// Where a value lies in a report, after the id byte
#[derive(Clone, Copy, Default)]
struct Bits {
    at: u16,
    size: u8,
}

impl Bits {
    /// Least significant bit first. None when the report ends before it.
    fn of(self, report: &[u8]) -> Option<u32> {
        let at = usize::from(self.at);
        let size = usize::from(self.size);
        if size == 0 || (at + size).div_ceil(8) > report.len() {
            return None;
        }
        let mut v = 0u32;
        for k in 0..size {
            v |= u32::from(report[(at + k) / 8] >> ((at + k) % 8) & 1) << k;
        }
        Some(v)
    }
}

#[derive(Clone, Copy, Default)]
struct Axis {
    bits: Bits,
    /// The lowest value and how many there are above it
    low: i32,
    span: i32,
    /// What those are in hundredths of a millimetre
    length: i32,
}

impl Axis {
    fn of(self, report: &[u8]) -> Option<i32> {
        let v = self.bits.of(report)? as i32;
        // (sixteen bits at most, so the product fits 64 easily)
        let v = i64::from(v.wrapping_sub(self.low)).clamp(0, i64::from(self.span));
        Some((v * i64::from(self.length) / i64::from(self.span)) as i32)
    }
}

#[derive(Clone, Copy, Default)]
struct Finger {
    tip: Bits,
    confidence: Bits,
    contact: Bits,
    x: Axis,
    y: Axis,
}

/// A value written to the device: where in which feature report
#[derive(Clone, Copy, Default)]
struct Setting {
    report: u8,
    at: u16,
    size: u8,
    value: u32,
    /// The report's whole length, without the id
    bytes: u16,
}

/// The longest feature report written: a byte or two in practice
pub const SETTING: usize = 32;

/// A feature report to write
pub struct Order {
    pub report: u8,
    pub body: [u8; SETTING],
    pub bytes: usize,
}

/// One finger of one report
#[derive(Clone, Copy, Default)]
pub struct Contact {
    pub id: u8,
    pub x: i32,
    pub y: i32,
    pub down: bool,
    /// The device thinks it is a finger, and not the side of a hand
    pub sure: bool,
}

/// What a report says
#[derive(Clone, Copy, Default)]
pub struct Frame {
    pub contacts: [Contact; FINGERS],
    pub n: usize,
    /// How many fingers there are in all, when this report says so: more
    /// than it carries means the rest come in the next ones, which say 0
    pub total: Option<usize>,
    /// Bit 0 the pad pressed as a whole (or its left button), 1 a right
    /// button, 2 a middle one
    pub buttons: u8,
}

/// How a touchpad lays its reports out
#[derive(Clone, Copy, Default)]
pub struct Layout {
    pub report: u8,
    ids: bool,
    fingers: [Finger; FINGERS],
    n: usize,
    count: Bits,
    buttons: [Bits; 3],
    settings: [Setting; 3],
    /// The pad's size
    pub width: i32,
    pub height: i32,
}

/// The state a descriptor's items build up (HID 1.11, 6.2.2.7)
#[derive(Clone, Copy, Default)]
struct Globals {
    page: u16,
    low: i32,
    high: i32,
    real_low: i32,
    real_high: i32,
    exponent: i32,
    unit: u32,
    size: u32,
    count: u32,
    id: u8,
}

impl Globals {
    /// The physical size of an axis, when it is given in a unit of
    /// length and is a size a touchpad can have
    fn length(&self) -> Option<i32> {
        let unit = match self.unit {
            0x11 => 1000,       // centimetres
            0x13 => 2540,       // inches
            _ => return None,
        };
        let mut v = (i64::from(self.real_high) - i64::from(self.real_low)) * unit;
        for _ in 0..self.exponent.unsigned_abs().min(9) {
            v = if self.exponent < 0 { v / 10 } else { v.checked_mul(10)? };
        }
        (10_00..=500_00).contains(&v).then_some(v as i32)
    }

    fn axis(&self, bits: Bits) -> Option<Axis> {
        // a maximum of two bytes with the top bit set is written as if it
        // were a negative number by people who meant 65535
        let high = if self.low >= 0 && self.high < 0 { self.high & 0xFFFF } else { self.high };
        let span = i64::from(high) - i64::from(self.low);
        if bits.size > 16 || !(1..=0xFFFF).contains(&span) {
            return None;
        }
        Some(Axis { bits, low: self.low, span: span as i32, length: self.length().unwrap_or(0) })
    }
}

/// The usages the next main item is about: some by name, or a range
#[derive(Default)]
struct Locals {
    names: [u32; 16],
    n: usize,
    first: Option<u32>,
    last: Option<u32>,
}

impl Locals {
    fn at(&self, i: u32, page: u16) -> u32 {
        let whole = |u: u32| if u >> 16 != 0 { u } else { u32::from(page) << 16 | u };
        if let (Some(first), Some(last)) = (self.first, self.last) {
            return match first.checked_add(i) {
                Some(u) if u <= last => whole(u),
                _ => 0,
            };
        }
        match self.n {
            0 => 0,
            // past the list, the last goes on standing for the rest
            n => whole(self.names[(i as usize).min(n - 1)]),
        }
    }
}

const NESTING: usize = 12;

impl Layout {
    /// Reads a report descriptor. None when the device has no fingers to
    /// report, or when the descriptor makes no sense.
    pub fn read(desc: &[u8]) -> Option<Layout> {
        let mut out = Layout::default();
        let mut g = Globals::default();
        let mut stack = [Globals::default(); 4];
        let mut depth = 0;
        let mut l = Locals::default();
        // the collections around the item, by usage
        let mut inside = [0u32; NESTING];
        let mut deep = 0usize;
        // where the next input and feature value goes, per report
        let mut input = [0u32; 256];
        let mut feature = [0u32; 256];
        let mut finger = None::<Finger>;

        let mut i = 0;
        while i < desc.len() {
            let head = desc[i];
            if head == 0xFE {
                // a long item: never used for anything
                i += 3 + usize::from(*desc.get(i + 1)?);
                continue;
            }
            let n = [0, 1, 2, 4][usize::from(head & 3)];
            let data = desc.get(i + 1..i + 1 + n)?;
            i += 1 + n;
            let mut u = 0u32;
            for (k, b) in data.iter().enumerate() {
                u |= u32::from(*b) << (8 * k);
            }
            let s = match n {
                1 => i32::from(u as u8 as i8),
                2 => i32::from(u as u16 as i16),
                _ => u as i32,
            };
            match (head >> 2 & 3, head >> 4) {
                (1, 0) => g.page = u as u16,
                (1, 1) => g.low = s,
                (1, 2) => g.high = s,
                (1, 3) => g.real_low = s,
                (1, 4) => g.real_high = s,
                // a nibble with a sign, unless somebody wrote a number
                (1, 5) => g.exponent = if u < 16 { (u as i32 ^ 8) - 8 } else { s },
                (1, 6) => g.unit = u,
                (1, 7) => g.size = u,
                (1, 8) => {
                    if u == 0 || u > 255 {
                        return None;
                    }
                    g.id = u as u8;
                    out.ids = true;
                }
                (1, 9) => g.count = u,
                (1, 10) => {
                    *stack.get_mut(depth)? = g;
                    depth += 1;
                }
                (1, 11) => {
                    depth = depth.checked_sub(1)?;
                    g = stack[depth];
                }
                (2, 0) => {
                    if l.n < l.names.len() {
                        l.names[l.n] = u;
                        l.n += 1;
                    }
                }
                (2, 1) => l.first = Some(u),
                (2, 2) => l.last = Some(u),
                (0, 10) => {
                    // a collection opens
                    let usage = l.at(0, g.page);
                    *inside.get_mut(deep)? = usage;
                    deep += 1;
                    if usage == FINGER && inside[0] == TOUCH_PAD {
                        finger = Some(Finger::default());
                    }
                    l = Locals::default();
                }
                (0, 12) => {
                    deep = deep.checked_sub(1)?;
                    if inside[deep] == FINGER {
                        if let Some(f) = finger.take() {
                            out.add(f, g.id);
                        }
                    }
                    l = Locals::default();
                }
                (0, kind @ (8 | 11)) => {
                    // Input, Feature: a count of values of a size
                    if g.size > 32 || g.count > 4096 {
                        return None;
                    }
                    let place = if kind == 8 { &mut input } else { &mut feature };
                    let place = &mut place[usize::from(g.id)];
                    let start = *place;
                    *place += g.size * g.count;
                    if *place > 0xFFFF {
                        return None;
                    }
                    // variable data, each value its own usage
                    if u & 3 == 2 && g.size != 0 {
                        for k in 0..g.count.min(64) {
                            let bits = Bits { at: (start + k * g.size) as u16, size: g.size as u8 };
                            let usage = l.at(k, g.page);
                            if kind == 11 {
                                out.setting(usage, g.id, bits);
                            } else if deep > 0 && inside[0] == TOUCH_PAD {
                                out.value(usage, bits, &g, finger.as_mut());
                            }
                        }
                    }
                    l = Locals::default();
                }
                (0, _) => l = Locals::default(),
                _ => {}
            }
        }
        for s in &mut out.settings {
            s.bytes = feature[usize::from(s.report)].div_ceil(8) as u16;
        }
        out.measure()
    }

    fn setting(&mut self, usage: u32, report: u8, bits: Bits) {
        // Fingers, please; and both the surface and the button on, which
        // some forget with a new mode
        let (which, value) = match usage {
            INPUT_MODE => (0, MODE_TOUCHPAD),
            SURFACE_SWITCH => (1, 1),
            BUTTON_SWITCH => (2, 1),
            _ => return,
        };
        if self.settings[which].size == 0 {
            self.settings[which] = Setting { report, at: bits.at, size: bits.size, value, bytes: 0 };
        }
    }

    fn value(&mut self, usage: u32, bits: Bits, g: &Globals, finger: Option<&mut Finger>) {
        if let Some(f) = finger {
            match usage {
                TIP => f.tip = bits,
                CONFIDENCE => f.confidence = bits,
                CONTACT => f.contact = bits,
                X => f.x = g.axis(bits).unwrap_or(f.x),
                Y => f.y = g.axis(bits).unwrap_or(f.y),
                _ => {}
            }
        } else if usage == COUNT {
            self.count = bits;
        } else if usage >> 16 == BUTTON_PAGE {
            // buttons are numbered from 1
            if let Some(b) = (usage as u16).checked_sub(1).and_then(|n| self.buttons.get_mut(usize::from(n))) {
                *b = bits;
            }
        }
    }

    fn add(&mut self, f: Finger, report: u8) {
        if f.tip.size == 0 || f.x.span == 0 || f.y.span == 0 || self.n == FINGERS {
            return;
        }
        if self.n == 0 {
            self.report = report;
        } else if self.report != report {
            return;
        }
        self.fingers[self.n] = f;
        self.n += 1;
    }

    /// The pad's size, the same for all its fingers
    fn measure(mut self) -> Option<Layout> {
        let first = *self.fingers[..self.n].first()?;
        // One side known gives the other by the points on it: they are
        // as far apart one way as the other, near enough
        let by = |length: i32, span: i32, of: i32| {
            (i64::from(length) * i64::from(span) / i64::from(of)).clamp(10_00, 500_00) as i32
        };
        let (x, y) = (first.x, first.y);
        (self.width, self.height) = match (x.length, y.length) {
            (0, 0) => (USUAL_WIDTH, by(USUAL_WIDTH, y.span, x.span)),
            (0, h) => (by(h, x.span, y.span), h),
            (w, 0) => (w, by(w, y.span, x.span)),
            both => both,
        };
        for f in &mut self.fingers[..self.n] {
            f.x.length = self.width;
            f.y.length = self.height;
        }
        Some(self)
    }

    /// What it has to be told before it reports fingers, in this order:
    /// the k-th report to write. Values that share a report go together,
    /// as writing one of them sets the others too - to zero.
    pub fn order(&self, k: usize) -> Option<Order> {
        let bytes = |s: &Setting| usize::from(s.bytes);
        let fits = |s: &&Setting| s.size != 0 && bytes(s) <= SETTING;
        let first = self.settings.iter().enumerate()
            .filter(|(i, s)| fits(s) && !self.settings[..*i].iter().any(|t| fits(&t) && t.report == s.report))
            .map(|(_, s)| s).nth(k)?;
        let mut out = Order { report: first.report, body: [0; SETTING], bytes: bytes(first) };
        for s in self.settings.iter().filter(|s| fits(s) && s.report == first.report) {
            for b in 0..usize::from(s.size) {
                let bit = usize::from(s.at) + b;
                out.body[bit / 8] |= ((s.value >> b & 1) as u8) << (bit % 8);
            }
        }
        Some(out)
    }

    /// Takes a report apart. None when it is another one than the
    /// fingers', or too short to be it.
    pub fn frame(&self, report: &[u8]) -> Option<Frame> {
        let body = if self.ids {
            let (id, body) = report.split_first()?;
            if *id != self.report {
                return None;
            }
            body
        } else {
            report
        };
        let mut out = Frame::default();
        if self.count.size != 0 {
            out.total = Some(self.count.of(body)? as usize);
        }
        for f in &self.fingers[..self.n] {
            let (Some(tip), Some(x), Some(y)) = (f.tip.of(body), f.x.of(body), f.y.of(body)) else {
                // (a device may leave out the fingers that are not there)
                break;
            };
            out.contacts[out.n] = Contact {
                // one that gives its fingers no numbers keeps them in place
                id: f.contact.of(body).map_or(out.n as u8, |v| v as u8),
                x,
                y,
                down: tip != 0,
                sure: f.confidence.size == 0 || f.confidence.of(body) != Some(0),
            };
            out.n += 1;
        }
        for (k, b) in self.buttons.iter().enumerate() {
            if b.of(body).unwrap_or(0) != 0 {
                out.buttons |= 1 << k;
            }
        }
        Some(out)
    }
}

// --- the hand ------------------------------------------------------------

/// What the pointer is told: a movement in points, the buttons held
/// (left, right, middle), and notches of the wheel, away from the person
/// counting up
#[derive(Clone, Copy, Default, PartialEq, Debug)]
pub struct Act {
    pub dx: i32,
    pub dy: i32,
    pub buttons: u8,
    pub wheel: i32,
}

const LEFT: u8 = 1;
const RIGHT: u8 = 2;
const MIDDLE: u8 = 4;

/// A finger that has not left this far from where it came down is
/// resting, or tapping: skin rolls, and a pointer that rolled with it
/// would be off the button by the time it was pressed
const SLOP: i32 = 80;
/// Down and up again within this is a tap
const TAP_MS: u32 = 220;
/// After a tap the button stays down this long, in case the finger comes
/// back: then it is a double click, or drags what it tapped
const AGAIN_MS: u32 = 200;
/// Two fingers' way to a notch of the wheel
const NOTCH: i32 = 4_00;
/// A touch this soon after a key is the hand that types
const TYPING_MS: u32 = 400;

// How far the pointer goes for a millimetre: slowly for aiming, more the
// faster the finger, so that one stroke crosses the screen
const SLOW_GAIN: i32 = 9;
const FAST_GAIN: i32 = 26;
const SLOW_SPEED: i32 = 25; // mm/s
const FAST_SPEED: i32 = 250;

#[derive(Clone, Copy)]
struct Touch {
    id: u8,
    x: i32,
    y: i32,
    /// Where it was when the number of fingers last changed
    from_x: i32,
    from_y: i32,
    /// How far it has moved in this report
    dx: i32,
    dy: i32,
    /// Has left its slop since
    going: bool,
    palm: bool,
    /// It came with the typing, at this time
    typed: Option<u32>,
    seen: bool,
}

impl Touch {
    fn counts(&self) -> bool {
        !self.palm && self.typed.is_none()
    }
}

/// The fingers on the pad, and what they have done so far
pub struct Hand {
    touches: [Option<Touch>; FINGERS],
    width: i32,
    height: i32,
    /// When the first finger of this touch came down
    began: u32,
    /// The most fingers it had
    most: usize,
    /// It moved, scrolled or pressed the pad: not a tap any more
    busy: bool,
    /// The button the pad's own press became
    pressed: u8,
    /// The button left down by a tap, and until when
    tapped: Option<u32>,
    /// The finger came back after a tap and holds what it tapped
    dragging: bool,
    /// What did not make a whole point, or a whole notch
    rest_x: i32,
    rest_y: i32,
    rest_wheel: i32,
    last: u32,
    /// Fingers a longer frame still owes
    owed: usize,
    part: Frame,
}

impl Hand {
    pub const fn new() -> Hand {
        Hand {
            touches: [None; FINGERS],
            width: 0,
            height: 0,
            began: 0,
            most: 0,
            busy: false,
            pressed: 0,
            tapped: None,
            dragging: false,
            rest_x: 0,
            rest_y: 0,
            rest_wheel: 0,
            last: 0,
            owed: 0,
            part: Frame { contacts: [Contact { id: 0, x: 0, y: 0, down: false, sure: false }; FINGERS], n: 0, total: None, buttons: 0 },
        }
    }

    pub fn on(layout: &Layout) -> Hand {
        Hand { width: layout.width, height: layout.height, ..Hand::new() }
    }

    fn held(&self) -> u8 {
        self.pressed | if self.tapped.is_some() || self.dragging { LEFT } else { 0 }
    }

    /// Whether a finger is on the pad, or a tap waits for its end: then
    /// it is worth asking the device often
    pub fn active(&self) -> bool {
        self.tapped.is_some() || self.touches.iter().any(Option::is_some)
    }

    /// Time passes without a report
    pub fn tick(&mut self, now: u32, act: &mut impl FnMut(Act)) {
        if let Some(until) = self.tapped {
            if now.wrapping_sub(until) as i32 >= 0 {
                self.tapped = None;
                act(Act { buttons: self.held(), ..Act::default() });
            }
        }
    }

    /// The device went away, or started anew: nothing is held any more
    pub fn let_go(&mut self, act: &mut impl FnMut(Act)) {
        if self.held() != 0 {
            act(Act::default());
        }
        *self = Hand { width: self.width, height: self.height, ..Hand::new() };
    }

    /// One report. 'key' is how long ago a key was last pressed.
    pub fn report(&mut self, f: &Frame, now: u32, key: u32, act: &mut impl FnMut(Act)) {
        self.tick(now, act);
        // More fingers than a report holds come in several
        match f.total {
            Some(total) if total > 0 => {
                self.part = Frame { buttons: f.buttons, ..Frame::default() };
                self.owed = total.min(FINGERS);
            }
            // none at all, or a pad that counts nothing
            Some(_) if self.owed == 0 => {
                self.part = Frame { buttons: f.buttons, ..Frame::default() };
            }
            Some(_) => {}
            None => {
                self.part = *f;
                self.owed = 0;
            }
        }
        if f.total.is_some() {
            let here = f.n.min(self.owed);
            for c in &f.contacts[..here] {
                if self.part.n < FINGERS {
                    self.part.contacts[self.part.n] = *c;
                    self.part.n += 1;
                }
            }
            self.owed -= here;
            if self.owed > 0 && here > 0 {
                return;
            }
            self.owed = 0;
        }
        let whole = self.part;
        self.frame(&whole, now, key, act);
    }

    fn frame(&mut self, f: &Frame, now: u32, key: u32, act: &mut impl FnMut(Act)) {
        let ms = now.wrapping_sub(self.last).clamp(5, 50) as i32;
        self.last = now;
        let before = self.fingers();
        // A finger put down right after the last key and left there is
        // somebody done typing: it points once the keys are quiet, though
        // it does not tap any more. One that was there before the last
        // key is the palm.
        let mut late = false;
        for t in self.touches.iter_mut().flatten() {
            if key >= TYPING_MS && t.typed.is_some_and(|at| now.wrapping_sub(at) <= key) {
                t.typed = None;
                late = true;
            }
        }

        // The fingers of the report against those that were there
        for t in self.touches.iter_mut().flatten() {
            t.seen = false;
            (t.dx, t.dy) = (0, 0);
        }
        for c in f.contacts[..f.n].iter().filter(|c| c.down) {
            if let Some(t) = self.touches.iter_mut().flatten().find(|t| t.id == c.id) {
                (t.dx, t.dy) = (c.x - t.x, c.y - t.y);
                (t.x, t.y) = (c.x, c.y);
                t.seen = true;
                // once the side of a hand, always: it does not turn into
                // a finger by rolling
                t.palm |= !c.sure;
            } else if let Some(free) = self.touches.iter_mut().find(|t| t.is_none()) {
                *free = Some(Touch {
                    id: c.id,
                    x: c.x,
                    y: c.y,
                    from_x: c.x,
                    from_y: c.y,
                    dx: 0,
                    dy: 0,
                    going: false,
                    palm: !c.sure,
                    typed: (key < TYPING_MS).then_some(now),
                    seen: true,
                });
            }
        }
        for t in &mut self.touches {
            if t.is_some_and(|t| !t.seen) {
                *t = None;
            }
        }

        let n = self.fingers();
        if n != before {
            // A finger more or less: where the others are now is where
            // they start from, or lifting two after scrolling would throw
            // the pointer
            for t in self.touches.iter_mut().flatten() {
                (t.from_x, t.from_y) = (t.x, t.y);
                (t.dx, t.dy) = (0, 0);
                t.going = false;
            }
            self.rest_wheel = 0;
        }
        if before == 0 && n > 0 {
            self.began = now;
            self.most = 0;
            self.busy = false;
            if self.tapped.take().is_some() {
                self.dragging = true;
            }
        }
        self.most = self.most.max(n);
        self.busy |= late;

        self.press(f.buttons, n, act);
        self.movement(n, ms, act);

        if n == 0 && before > 0 {
            self.lifted(now, act);
        }
    }

    /// Fingers that count: not the side of a hand
    fn fingers(&self) -> usize {
        self.touches.iter().flatten().filter(|t| t.counts()).count()
    }

    /// The pad pressed as a whole is one button, and which one is told by
    /// the fingers: two of them, or one in the lower right corner, is the
    /// right one
    fn press(&mut self, buttons: u8, n: usize, act: &mut impl FnMut(Act)) {
        let was = self.pressed;
        if buttons == 0 {
            self.pressed = 0;
        } else if self.pressed == 0 {
            self.pressed = if buttons & 1 == 0 {
                // a pad with real buttons beside it
                buttons & (RIGHT | MIDDLE)
            } else {
                match n {
                    0 => LEFT,
                    1 if self.in_corner() => RIGHT,
                    1 => LEFT,
                    2 => RIGHT,
                    _ => MIDDLE,
                }
            };
            self.busy = true;
        }
        if self.pressed != was {
            act(Act { buttons: self.held(), ..Act::default() });
        }
    }

    fn in_corner(&self) -> bool {
        self.touches.iter().flatten().any(|t| {
            t.counts() && t.y > self.height - self.height / 5 && t.x > self.width / 2
        })
    }

    fn movement(&mut self, n: usize, ms: i32, act: &mut impl FnMut(Act)) {
        // The movement so far within the slop is let go, not saved up: a
        // pointer that starts where it is, and not with a jump
        for t in self.touches.iter_mut().flatten() {
            let (x, y) = ((t.x - t.from_x).abs(), (t.y - t.from_y).abs());
            if !t.going && x.max(y) > SLOP {
                t.going = true;
                (t.dx, t.dy) = (0, 0);
            }
        }
        let going = |t: &&Touch| t.going && t.counts();
        let Some(first) = self.touches.iter().flatten().filter(going)
            .max_by_key(|t| t.dx.abs() + t.dy.abs()).copied() else {
            return;
        };
        self.busy = true;
        if n == 2 && self.held() == 0 {
            // Both slide, and the page with them: down the pad is down
            // the page, which the wheel counts as towards the person
            let sum: i32 = self.touches.iter().flatten().filter(|t| t.counts()).map(|t| t.dy).sum();
            self.rest_wheel -= sum / 2;
            let notches = self.rest_wheel / NOTCH;
            if notches != 0 {
                self.rest_wheel -= notches * NOTCH;
                act(Act { wheel: notches, buttons: self.held(), ..Act::default() });
            }
            return;
        }
        if n > 2 && self.held() == 0 {
            return;
        }
        // One finger; or a button held by one and another that drags
        let speed = (first.dx.abs().max(first.dy.abs()) * 10 / ms).clamp(SLOW_SPEED, FAST_SPEED);
        let gain = SLOW_GAIN
            + (FAST_GAIN - SLOW_GAIN) * (speed - SLOW_SPEED) / (FAST_SPEED - SLOW_SPEED);
        self.rest_x += first.dx * gain;
        self.rest_y += first.dy * gain;
        let (dx, dy) = (self.rest_x / 100, self.rest_y / 100);
        self.rest_x -= dx * 100;
        self.rest_y -= dy * 100;
        if dx != 0 || dy != 0 {
            act(Act { dx, dy, buttons: self.held(), wheel: 0 });
        }
    }

    /// The last finger is up
    fn lifted(&mut self, now: u32, act: &mut impl FnMut(Act)) {
        let dragged = core::mem::take(&mut self.dragging);
        let tap = !self.busy && now.wrapping_sub(self.began) <= TAP_MS;
        if dragged {
            act(Act { buttons: self.held(), ..Act::default() });
        }
        if !tap {
            return;
        }
        match self.most {
            1 => {
                self.tapped = Some(now.wrapping_add(AGAIN_MS));
                act(Act { buttons: self.held(), ..Act::default() });
            }
            n @ (2 | 3) => {
                let button = if n == 2 { RIGHT } else { MIDDLE };
                act(Act { buttons: self.held() | button, ..Act::default() });
                act(Act { buttons: self.held(), ..Act::default() });
            }
            _ => {}
        }
    }
}
