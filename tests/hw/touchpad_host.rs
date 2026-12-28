//! kernel/rust/touchpad.rs on the host: a touchpad's description and its
//! reports come in, and what the pointer would have been told goes out.
//!
//! The input is a file: the description's length and bytes, then one
//! record after another - the time in milliseconds, how long ago a key
//! was pressed, the report's length and bytes (numbers little-endian: 2,
//! then 4, 4 and 2 bytes). A length of zero is time passing without a
//! report.
//!
//! scripts/tests/t_touchpad.py checks the answers; scripts/fuzz_parsers.py
//! only that there is one, whatever comes in.

#[path = "../../kernel/rust/touchpad.rs"]
#[allow(dead_code)]
mod touchpad;

use touchpad::{Act, Hand, Layout};

struct Input<'a>(&'a [u8]);

impl<'a> Input<'a> {
    fn take(&mut self, n: usize) -> Option<&'a [u8]> {
        let (a, b) = self.0.split_at_checked(n)?;
        self.0 = b;
        Some(a)
    }
    fn u16(&mut self) -> Option<u16> {
        Some(u16::from_le_bytes(self.take(2)?.try_into().unwrap()))
    }
    fn u32(&mut self) -> Option<u32> {
        Some(u32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
}

fn main() {
    let mut out = String::new();
    for path in std::env::args().skip(1) {
        let data = std::fs::read(&path).unwrap();
        run(&data, &mut out);
        out += "--\n";
    }
    print!("{out}");
}

fn run(data: &[u8], out: &mut String) {
    let mut i = Input(data);
    let Some(desc) = i.u16().and_then(|n| i.take(n.into())) else { return };
    let Some(l) = Layout::read(desc) else {
        *out += "no fingers\n";
        return;
    };
    *out += &format!("pad {} {} report {}\n", l.width, l.height, l.report);
    // what kernel/rust/i2chid.rs would write to it
    for k in 0.. {
        let Some(o) = l.order(k) else { break };
        let body: String = o.body[..o.bytes].iter().map(|b| format!("{b:02x}")).collect();
        *out += &format!("set {} {body}\n", o.report);
    }
    let mut hand = Hand::on(&l);
    while let (Some(now), Some(key), Some(n)) = (i.u32(), i.u32(), i.u16()) {
        let Some(report) = i.take(n.into()) else { return };
        let mut act = |a: Act| {
            *out += &format!("{now} {} {} {} {}\n", a.dx, a.dy, a.buttons, a.wheel);
        };
        if report.is_empty() {
            hand.tick(now, &mut act);
        } else if let Some(f) = l.frame(report) {
            hand.report(&f, now, key, &mut act);
        }
    }
    *out += if hand.active() { "active\n" } else { "quiet\n" };
    hand.let_go(&mut |a| *out += &format!("end {} {} {} {}\n", a.dx, a.dy, a.buttons, a.wheel));
}
