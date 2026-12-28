//! What a driver in Rust has of the kernel.
//!
//! The C functions are declared once, privately, and each is wrapped in
//! something whose wrong use does not compile or does not get past a
//! check: a register read past the mapped window, data touched without
//! its lock, a device's memory freed while the device still has its
//! address.
//!
//! The structures shared with C (`PciDev`, `RawKMutex`) are written out
//! a second time here. kernel/rustabi.c holds the C side to the same
//! sizes and offsets, so that a field added to one of them stops the
//! build instead of shifting what this side reads.

use core::cell::UnsafeCell;
use core::ffi::{c_char, c_int, c_void, CStr};
use core::fmt::{self, Write};
use core::mem::{align_of, offset_of, size_of};
use core::ops::{Deref, DerefMut};
use core::ptr::NonNull;
use core::sync::atomic::{fence, AtomicBool, Ordering};

mod c {
    use super::*;

    extern "C" {
        pub fn printk(fmt: *const c_char, ...);
        pub fn pit_ticks() -> u32;
        pub fn task_sleep(ms: u32);
        pub fn task_create(
            name: *const c_char,
            entry: extern "C" fn(*mut c_void),
            arg: *mut c_void,
        ) -> *mut c_void;
        pub fn kmutex_lock(m: *mut RawKMutex);
        pub fn kmutex_unlock(m: *mut RawKMutex);
        pub fn pci_find_class_nth(
            base: u8,
            sub: u8,
            progif: u8,
            n: c_int,
            out: *mut PciDev,
        ) -> c_int;
        pub fn pci_config_read(bus: c_int, slot: c_int, func: c_int, off: c_int) -> u32;
        pub fn pci_enable_bus_master(dev: *const PciDev);
        pub fn device_claim(dev: *const PciDev, driver: *const c_char);
        pub fn device_up(dev: *const PciDev);
        pub fn device_trouble(dev: *const PciDev, state: c_int, why: *const c_char);
        pub fn paging64_map_phys(phys: u64, len: u64) -> c_int;
        pub fn pmm_free_frame(addr: u64);
        pub fn pmm_alloc_contiguous(n: u32) -> u32;
        pub fn blk_memory(bytes: u32) -> *mut c_void;
        pub fn blk_memory_back(p: *mut c_void, bytes: u32);
        pub fn blk_sd_added(unit: c_int, sectors: u32) -> c_int;
        pub fn blk_sd_gone(unit: c_int);
        pub fn blk_turn(disk: c_int) -> u32;
        pub fn blk_read_on(disk: c_int, lba: u32, count: u32, buf: *mut c_void) -> c_int;
        pub fn blk_write_on(disk: c_int, lba: u32, count: u32, buf: *const c_void) -> c_int;
        pub fn rtc_read(t: *mut RtcTime);
        pub fn mouse_inject(dx: c_int, dy: c_int, buttons: c_int, wheel: c_int);
        pub fn keyboard_quiet_ms() -> u32;
        pub fn i2cdev_state(index: c_int, state: c_int, is: c_int, vendor: u16, product: u16, why: *const c_char);
        pub fn i2cdev_layout(index: c_int, desc: *const u8, len: u32) -> c_int;
        pub fn i2cdev_report(index: c_int, report: *const u8, len: u32);
    }
}

// --- the console --------------------------------------------------------

/// One line for the log. A line longer than this is cut: a driver has no
/// heap to grow it on, and nothing it says is worth failing over.
struct Line {
    text: [u8; 200],
    len: usize,
}

impl Write for Line {
    fn write_str(&mut self, s: &str) -> fmt::Result {
        // the last byte stays zero, which is where C stops reading
        let room = self.text.len() - 1 - self.len;
        let n = s.len().min(room);
        self.text[self.len..self.len + n].copy_from_slice(&s.as_bytes()[..n]);
        self.len += n;
        Ok(())
    }
}

pub fn print(args: fmt::Arguments) {
    let mut line = Line { text: [0; 200], len: 0 };
    let _ = line.write_fmt(args);
    // SAFETY: the format takes one string, and the text ends in a zero
    // (write_str never touches the last byte)
    unsafe { c::printk(c"%s\n".as_ptr(), line.text.as_ptr()) };
}

/// A line for the kernel's log, as C's printk with Rust's formatting
macro_rules! say {
    ($($arg:tt)*) => { $crate::kernel::print(format_args!($($arg)*)) };
}
pub(crate) use say;

/// An index past an array, an overflowing sum, an unwrap of nothing: a
/// bug in a driver, caught before it wrote over somebody else's memory.
/// The kernel has no driver to restart by itself, so it says where and
/// stops, as it does for its own unrecoverable errors.
#[panic_handler]
fn panic(info: &core::panic::PanicInfo) -> ! {
    say!("\n[ !! ] A driver broke its own rules and the kernel stops: {}", info);
    loop {
        // SAFETY: stops this core for good; nothing after it runs
        unsafe { core::arch::asm!("cli", "hlt", options(nomem, nostack)) };
    }
}

// --- time ---------------------------------------------------------------

/// The timer runs at 100 Hz (kernel64/kmain64.c)
const TICK_MS: u32 = 10;

pub fn sleep_ms(ms: u32) {
    // SAFETY: the callers are the watch thread and holders of a sleeping
    // lock - both are tasks, which may sleep
    unsafe { c::task_sleep(ms) }
}

/// Asks 'done' until it has an answer or 'ms' are over (None).
///
/// The first turns are a busy wait, because most answers come within
/// microseconds; then the core is offered to others but taken back at
/// once; and only what takes longer than a few ticks is slept on - the
/// way kernel/xhci.c waits for a stick, for the reasons given there.
pub fn wait_for<T>(ms: u32, mut done: impl FnMut() -> Option<T>) -> Option<T> {
    const SPINS: u32 = 200;
    const YIELD_TICKS: u32 = 3;

    // SAFETY: reads a counter
    let ticks = || unsafe { c::pit_ticks() };
    let start = ticks();
    // rounded up, and one more: the first tick may be about to come
    let limit = ms.div_ceil(TICK_MS) + 1;
    let mut spins = 0;
    loop {
        // the time is taken before the question, so that a wait which
        // was kept off the processor past its end still asks once more
        let passed = ticks().wrapping_sub(start);
        if let Some(answer) = done() {
            return Some(answer);
        }
        if passed > limit {
            return None;
        }
        if spins < SPINS {
            spins += 1;
            io_wait();
        } else if passed < YIELD_TICKS {
            sleep_ms(0);
        } else {
            sleep_ms(1);
        }
    }
}

/// About a microsecond: a write to the unused port 0x80 (C's io_wait)
fn io_wait() {
    // SAFETY: nothing listens on port 0x80
    unsafe {
        core::arch::asm!("out 0x80, al", in("al") 0u8,
                         options(nomem, nostack, preserves_flags))
    };
}

/// Milliseconds since the start, as fine as the timer. They wrap after
/// seven weeks, so two are only ever subtracted.
pub fn now_ms() -> u32 {
    // SAFETY: reads a counter
    unsafe { c::pit_ticks() }.wrapping_mul(TICK_MS)
}

/// Starts a kernel thread that runs for as long as the machine does
pub fn start_thread(name: &'static CStr, entry: extern "C" fn(*mut c_void)) {
    // SAFETY: the name lives for ever and the entry takes no argument
    unsafe { c::task_create(name.as_ptr(), entry, core::ptr::null_mut()) };
}

/// The same, with something that is the thread's own from then on
pub fn start_thread_on<T>(name: &'static CStr, entry: extern "C" fn(&'static mut T), data: &'static mut T) {
    // SAFETY: a reference is passed the way a pointer is, 'data' lives
    // for ever, and whoever had it has given it away
    unsafe {
        let entry = core::mem::transmute::<extern "C" fn(&'static mut T), extern "C" fn(*mut c_void)>(entry);
        c::task_create(name.as_ptr(), entry, (data as *mut T).cast());
    }
}

/// struct rtc_time (kernel/include/rtc.h)
#[repr(C, packed)]
#[derive(Default)]
pub struct RtcTime {
    year: u16,
    month: u8,
    day: u8,
    hour: u8,
    min: u8,
    sec: u8,
}

const _: () = assert!(size_of::<RtcTime>() == 7);

/// The clock on the wall, as FAT and exFAT write it: the date, the time
/// to two seconds, and the hundredths that are left
pub fn now() -> (u16, u16, u8) {
    let mut t = RtcTime::default();
    // SAFETY: 't' is laid out as C writes it
    unsafe { c::rtc_read(&mut t) };
    let year = t.year.clamp(1980, 2107) - 1980;
    let date = year << 9 | u16::from(t.month.clamp(1, 12)) << 5 | u16::from(t.day.clamp(1, 31));
    let time = u16::from(t.hour.min(23)) << 11 | u16::from(t.min.min(59)) << 5
        | u16::from(t.sec.min(59) / 2);
    (date, time, t.sec % 2 * 100)
}

// --- the sleeping lock --------------------------------------------------

/// struct kmutex (kernel/include/kmutex.h)
#[repr(C)]
pub struct RawKMutex {
    taken: u32,
    name: *const c_char,
    owner: *mut c_void,
    depth: u32,
    head: *mut c_void,
    tail: *mut c_void,
    waits: u32,
    reported: c_int,
    handoff: c_int,
}

const _: () = assert!(size_of::<RawKMutex>() == 64);
const _: () = assert!(offset_of!(RawKMutex, name) == 8);
const _: () = assert!(offset_of!(RawKMutex, head) == 32);
const _: () = assert!(offset_of!(RawKMutex, handoff) == 56);

/// The kernel's sleeping lock with the data it guards inside it, so that
/// there is no way to the data around the lock
pub struct KMutex<T> {
    raw: UnsafeCell<RawKMutex>,
    data: UnsafeCell<T>,
}

// SAFETY: the data is reached only through a Guard, and there is one at
// a time
unsafe impl<T: Send> Sync for KMutex<T> {}

impl<T> KMutex<T> {
    pub const fn new(name: &'static CStr, data: T) -> Self {
        KMutex {
            raw: UnsafeCell::new(RawKMutex {
                taken: 0,
                name: name.as_ptr(),
                owner: core::ptr::null_mut(),
                depth: 0,
                head: core::ptr::null_mut(),
                tail: core::ptr::null_mut(),
                waits: 0,
                reported: 0,
                handoff: 0,
            }),
            data: UnsafeCell::new(data),
        }
    }

    pub fn lock(&self) -> Guard<'_, T> {
        // SAFETY: a lock laid out as C has it, in a static, never moved
        unsafe { c::kmutex_lock(self.raw.get()) };
        Guard { of: self }
    }
}

pub struct Guard<'a, T> {
    of: &'a KMutex<T>,
}

impl<T> Deref for Guard<'_, T> {
    type Target = T;
    fn deref(&self) -> &T {
        // SAFETY: this guard is the proof the lock is held
        unsafe { &*self.of.data.get() }
    }
}

impl<T> DerefMut for Guard<'_, T> {
    fn deref_mut(&mut self) -> &mut T {
        // SAFETY: as above, and the guard itself is borrowed mutably
        unsafe { &mut *self.of.data.get() }
    }
}

impl<T> Drop for Guard<'_, T> {
    fn drop(&mut self) {
        // SAFETY: locked in lock(), by the task that drops the guard
        unsafe { c::kmutex_unlock(self.of.raw.get()) };
    }
}

// --- PCI ----------------------------------------------------------------

/// struct pci_dev (kernel/include/pci.h)
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct PciDev {
    bus: c_int,
    slot: c_int,
    func: c_int,
    vendor: u16,
    device: u16,
    bar0: u32,
    bar: [u32; 6],
    irq: u8,
}

const _: () = assert!(size_of::<PciDev>() == 48);
const _: () = assert!(offset_of!(PciDev, bar) == 20);

// DEV_* (kernel/include/device_info.h)
const DEV_FAILED: c_int = 0;
const DEV_WORKING: c_int = 5;

impl PciDev {
    /// The n-th device of a class, on whichever bus it sits
    pub fn find(base: u8, sub: u8, progif: u8, n: i32) -> Option<PciDev> {
        let mut dev = PciDev::default();
        // SAFETY: 'dev' is laid out as C writes it
        let found = unsafe { c::pci_find_class_nth(base, sub, progif, n, &mut dev) };
        (found != 0).then_some(dev)
    }

    pub fn vendor(&self) -> u16 {
        self.vendor
    }

    pub fn config(&self, off: i32) -> u32 {
        // SAFETY: a read of the configuration space changes nothing
        unsafe { c::pci_config_read(self.bus, self.slot, self.func, off) }
    }

    /// Where a memory BAR points: None for an I/O one, one that is not
    /// there, and one the firmware gave no address
    pub fn memory_bar(&self, n: usize) -> Option<u64> {
        let low = *self.bar.get(n)?;
        if low & 1 != 0 {
            return None;
        }
        let mut at = u64::from(low & !0xF);
        if low & 0x6 == 0x4 {
            // 64 bits: the upper half is the next register
            at |= u64::from(*self.bar.get(n + 1)?) << 32;
        }
        (at != 0).then_some(at)
    }

    pub fn enable(&self) {
        // SAFETY: a device its driver has claimed
        unsafe { c::pci_enable_bus_master(self) }
    }

    /// The Device Manager's three words: found by this driver, running,
    /// or not and why (kernel/include/devices.h)
    pub fn claim(&self, driver: &'static CStr) {
        // SAFETY: the name lives for ever
        unsafe { c::device_claim(self, driver.as_ptr()) }
    }

    pub fn up(&self) {
        // SAFETY: only the device's address is read
        unsafe { c::device_up(self) }
    }

    pub fn trouble(&self, why: &'static CStr) {
        // SAFETY: the reason lives for ever
        unsafe { c::device_trouble(self, DEV_FAILED, why.as_ptr()) }
    }
}

// --- a device's registers -----------------------------------------------

/// A window of device registers, mapped, and never left: an access past
/// its end or off its alignment is a panic rather than a write into the
/// next device. The offsets are constants, so the check costs nothing.
pub struct Mmio {
    base: usize,
    len: usize,
}

macro_rules! register {
    ($read:ident, $write:ident, $t:ty) => {
        pub fn $read(&self, off: usize) -> $t {
            // SAFETY: at() has checked the place is inside the window
            unsafe { (self.at::<$t>(off)).read_volatile() }
        }
        #[allow(dead_code)] // each width has both; a driver may need one
        pub fn $write(&self, off: usize, v: $t) {
            // SAFETY: as above
            unsafe { (self.at::<$t>(off)).write_volatile(v) }
        }
    };
}

impl Mmio {
    pub fn map(phys: u64, len: usize) -> Option<Mmio> {
        // SAFETY: the kernel maps it at its own address, uncached by the
        // firmware's memory types, or says it cannot
        if unsafe { c::paging64_map_phys(phys, len as u64) } < 0 {
            return None;
        }
        Some(Mmio { base: phys as usize, len })
    }

    #[inline(always)]
    fn at<T>(&self, off: usize) -> *mut T {
        assert!(off % align_of::<T>() == 0 && off + size_of::<T>() <= self.len);
        (self.base + off) as *mut T
    }

    register!(r8, w8, u8);
    register!(r16, w16, u16);
    register!(r32, w32, u32);
}

// --- memory a device reaches by itself ----------------------------------

/// Whole frames in the low gigabyte, which the kernel sees at their own
/// address and a 32-bit device can be given. Never handed back: a device
/// that was told the address may write there for as long as it runs.
pub struct DmaBuffer {
    phys: u32,
    len: usize,
}

impl DmaBuffer {
    /// 'len' is a power of two, and the buffer is aligned to it: then it
    /// crosses no larger power of two either, and those are the lines a
    /// device's transfer may not cross.
    pub fn new(len: usize) -> Option<DmaBuffer> {
        const PAGE: usize = 4096;
        assert!(len.is_power_of_two() && len >= PAGE);
        // Somewhere in twice as much there is an aligned piece
        let whole = 2 * len as u32;
        // SAFETY: the frames are ours from here on
        let start = unsafe { c::pmm_alloc_contiguous(whole / PAGE as u32) };
        if start == 0 {
            return None;
        }
        let phys = start.next_multiple_of(len as u32);
        for frame in (start..start + whole).step_by(PAGE) {
            if frame < phys || frame >= phys + len as u32 {
                // SAFETY: just allocated, and nobody was given it
                unsafe { c::pmm_free_frame(u64::from(frame)) };
            }
        }
        Some(DmaBuffer { phys, len })
    }

    pub fn phys(&self) -> u32 {
        self.phys
    }

    /// Fills the start of the buffer, before the device is told to read
    pub fn fill(&mut self, from: &[u8]) {
        // SAFETY: our own frames, and '&mut self' is the only way to them
        let to = unsafe { core::slice::from_raw_parts_mut(self.phys as usize as *mut u8, self.len) };
        to[..from.len()].copy_from_slice(from);
        // in memory before the register write that starts the device
        fence(Ordering::SeqCst);
    }

    /// Takes what the device left, after it said it was done
    pub fn take(&self, to: &mut [u8]) {
        // what is read below is read after the device's "done"
        fence(Ordering::SeqCst);
        // SAFETY: our own frames, and the device has finished with them
        let from = unsafe { core::slice::from_raw_parts(self.phys as usize as *const u8, self.len) };
        to.copy_from_slice(&from[..to.len()]);
    }
}

// --- memory set aside ---------------------------------------------------

/// Memory that is there from the start, for the one that asks for it
/// first: more than fits on a stack, and little enough to be set aside
/// on every machine. What a driver needs a lot of, and most machines not
/// at all, is asked for when it is needed: `Pages`.
pub struct Reserve<T> {
    taken: AtomicBool,
    memory: UnsafeCell<T>,
}

// SAFETY: take() gives the memory out once
unsafe impl<T: Send> Sync for Reserve<T> {}

impl<T> Reserve<T> {
    pub const fn new(memory: T) -> Self {
        Reserve { taken: AtomicBool::new(false), memory: UnsafeCell::new(memory) }
    }

    pub fn take(&'static self) -> Option<&'static mut T> {
        if self.taken.swap(true, Ordering::AcqRel) {
            return None;
        }
        // SAFETY: nobody has it yet, and nobody will after this
        Some(unsafe { &mut *self.memory.get() })
    }
}

/// 'N' of 'T' in memory of their own, for the sectors of a volume on
/// their way (see blk_memory in kernel/include/blk.h). Memory a disk was
/// given is kept for as long as the system runs: a disk that was given up
/// on may still write there.
pub struct Pages<T, const N: usize> {
    at: NonNull<[T; N]>,
}

// SAFETY: nobody else has the address
unsafe impl<T: Send, const N: usize> Send for Pages<T, N> {}

impl<T: Copy, const N: usize> Pages<T, N> {
    /// None when there is no such piece free. ('blank' by reference: a
    /// kernel stack is small)
    pub fn new(blank: &T) -> Option<Self> {
        const { assert!(align_of::<T>() <= 4096 && size_of::<[T; N]>() != 0) };
        // SAFETY: the memory is ours from here on
        let start = unsafe { c::blk_memory(size_of::<[T; N]>() as u32) };
        let at = NonNull::new(start.cast::<[T; N]>())?;
        for i in 0..N {
            // SAFETY: the i-th of N places, aligned to a frame at least
            unsafe { at.cast::<T>().as_ptr().add(i).write(*blank) };
        }
        Some(Pages { at })
    }
}

impl<T, const N: usize> Drop for Pages<T, N> {
    fn drop(&mut self) {
        // SAFETY: new() was given it, and what lies there is Copy: there
        // is nothing in it to be dropped
        unsafe { c::blk_memory_back(self.at.as_ptr().cast(), size_of::<[T; N]>() as u32) };
    }
}

impl<T, const N: usize> Deref for Pages<T, N> {
    type Target = [T; N];
    fn deref(&self) -> &[T; N] {
        // SAFETY: new() has filled it, and it is ours
        unsafe { self.at.as_ref() }
    }
}

impl<T, const N: usize> DerefMut for Pages<T, N> {
    fn deref_mut(&mut self) -> &mut [T; N] {
        // SAFETY: as above, and '&mut self' is the only way to it
        unsafe { self.at.as_mut() }
    }
}

// --- the block layer ----------------------------------------------------

/// A card is in the reader: its place on the list of disks, from 0, or
/// None when the list is full
pub fn disk_added(unit: usize, sectors: u32) -> Option<u32> {
    // SAFETY: takes the block layer's own lock and nothing of ours
    let at = unsafe { c::blk_sd_added(unit as c_int, sectors) };
    u32::try_from(at).ok()
}

/// And out of it: whatever was mounted from it is let go
pub fn disk_gone(unit: usize) {
    // SAFETY: as above
    unsafe { c::blk_sd_gone(unit as c_int) }
}

/// Which medium is in a disk's place now: a number it never had before
/// each time one is plugged in or written over, 0 when there is none
pub fn disk_turn(disk: i32) -> u32 {
    // SAFETY: reads a number, for any number of a disk
    unsafe { c::blk_turn(disk) }
}

/// Whole sectors of a disk, from 'lba' on. The calling task may sleep.
pub fn disk_read(disk: i32, lba: u32, to: &mut [u8]) -> Result<(), ()> {
    assert!(to.len() % 512 == 0);
    // SAFETY: 'to' has room for as many as are asked for, and nothing
    // reaches for it after the call
    let r = unsafe { c::blk_read_on(disk, lba, (to.len() / 512) as u32, to.as_mut_ptr().cast()) };
    if r < 0 { Err(()) } else { Ok(()) }
}

pub fn disk_write(disk: i32, lba: u32, from: &[u8]) -> Result<(), ()> {
    assert!(from.len() % 512 == 0);
    // SAFETY: as above, and the disk only reads it
    let r = unsafe { c::blk_write_on(disk, lba, (from.len() / 512) as u32, from.as_ptr().cast()) };
    if r < 0 { Err(()) } else { Ok(()) }
}

// --- what a person moves -------------------------------------------------

/// The pointer's one road (kernel/mouse.c): a movement, the buttons
/// held, and notches of the wheel
pub fn pointer(dx: i32, dy: i32, buttons: u8, wheel: i32) {
    // SAFETY: numbers, which it clamps to the screen
    unsafe { c::mouse_inject(dx, dy, c_int::from(buttons), wheel) }
}

/// How long ago a key was last pressed on any keyboard
pub fn since_a_key() -> u32 {
    // SAFETY: reads a counter
    unsafe { c::keyboard_quiet_ms() }
}

/// What a device on I2C became, for the list of devices
/// (kernel/i2cdev.c). None is a device that works.
pub fn i2c_state(index: usize, is: c_int, vendor: u16, product: u16, trouble: Option<&'static CStr>) {
    let state = if trouble.is_some() { DEV_FAILED } else { DEV_WORKING };
    let why = trouble.unwrap_or(c"");
    // SAFETY: the reason lives for ever, and the index is checked there
    unsafe { c::i2cdev_state(index as c_int, state, is, vendor, product, why.as_ptr()) }
}

/// Gives the C side (kernel/hid.c) the description of a device which
/// reports as a mouse or a keyboard. What it is (I2C_IS_*), or None for
/// a description that cannot be followed.
pub fn i2c_layout(index: usize, desc: &[u8]) -> Option<c_int> {
    // SAFETY: 'desc' is as long as it says, and read during the call only
    let is = unsafe { c::i2cdev_layout(index as c_int, desc.as_ptr(), desc.len() as u32) };
    (is >= 0).then_some(is)
}

/// And one of its reports
pub fn i2c_report(index: usize, report: &[u8]) {
    // SAFETY: as above
    unsafe { c::i2cdev_report(index as c_int, report.as_ptr(), report.len() as u32) }
}
