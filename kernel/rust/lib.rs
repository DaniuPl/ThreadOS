//! The kernel's drivers written in Rust.
//!
//! The kernel is C, and stays C: this is one more object it links, made
//! by rustc for the bare processor (x86_64-unknown-none - no operating
//! system underneath, no SSE, no red zone, as the C is compiled). New
//! drivers go here rather than old ones being rewritten: a driver that
//! works gains nothing from a second author, while a new one written
//! here has its array bounds, its locks and its lifetimes checked
//! before it ever meets the hardware. The same goes for a file system
//! whose every byte comes from somebody else's machine (`exfat`).
//!
//! `kernel` is where the two languages meet, and the only module
//! allowed to say `unsafe` apart from the functions C calls: registers,
//! memory for a device, the sleeping lock and the clock come out of it
//! as things that cannot be misused. The drivers are written on top of
//! those.

#![no_std]
#![deny(unsafe_op_in_unsafe_fn)]

mod dwi2c;
mod exfat;
mod i2chid;
mod intelbl;
mod kernel;
mod medfs;
mod mkexfat;
mod ntfs;
mod sdcard;
mod sdhci;
mod touchpad;
