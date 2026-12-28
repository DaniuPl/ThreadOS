"""Registers with something behind them, for a machine that has none.

QEMU can lend a guest a piece of memory of the host's (ivshmem-plain),
which looks like a device's registers to a driver - but nothing happens
when they are touched. Its debugger's port makes it happen: a watchpoint
stops the machine at the very access, the model behind the registers
answers in the shared memory, and the machine goes on without having
noticed, its clock included. So a driver for a chip QEMU does not know is
run as it is, in the kernel, against a model written in Python from the
chip's documentation.

    stub = GdbStub(path)              # -gdb unix:path,server=on,wait=off
    stub.watch(addr, 4, "w", called_after_a_write)
    stub.watch(addr, 4, "r", called_after_a_read)
    stub.run()                        # in a thread of its own

A read is told of when it is over, too, so the model puts there what the
NEXT read is to find.

What a driver does through ports cannot be watched. It can be stopped at a
function of its own that reads or writes one, and be given the answer
without the function having run:

    stub.stop_at(symbol(kernel, "ec_port_in"), called_there)
    ... stub.reg(RDI), and stub.leave(0x21) returns that, or
    stub.step_in(address) lets it run

A key or a movement of the mouse sent to a machine that stands still is
lost (QEMU drops it), so a model lets go of its watchpoints while it has
nothing to say, and takes them up again through interrupt().
"""

import re
import socket
import subprocess
import threading
import time

# The registers by the debugger's numbers: a function's first two
# arguments, its result, the stack, where it is
RAX, RSI, RDI, RSP, RIP = 0, 4, 5, 7, 16


def symbol(kernel, name):
    """Where the kernel has a function, a static one too"""
    out = subprocess.run(["nm", kernel], capture_output=True, text=True,
                         check=True).stdout
    found = [ln.split()[0] for ln in out.splitlines()
             if ln.split()[-1] == name]
    if len(found) != 1:
        raise RuntimeError("the kernel has %d functions %s"
                           % (len(found), name))
    return int(found[0], 16)


class GdbStub:
    def __init__(self, path, timeout=20):
        self.sock = socket.socket(socket.AF_UNIX)
        end = time.time() + timeout
        while True:
            try:
                self.sock.connect(path)
                break
            except (FileNotFoundError, ConnectionRefusedError):
                if time.time() > end:
                    raise
                time.sleep(0.1)
        self.buf = b""
        self.calls = {}
        self.wanted = []
        self.stops = 0
        self.error = None
        self.thread = None
        # The machine stands still from here on, until run()
        self.ask("?")

    def _send(self, text):
        data = text.encode()
        self.sock.sendall(b"$" + data + b"#%02x" % (sum(data) & 0xFF))

    def _packet(self):
        """The next packet, None when the machine is gone"""
        while True:
            m = re.search(rb"\$([^#]*)#[0-9a-f]{2}", self.buf)
            if m:
                self.buf = self.buf[m.end():]
                self.sock.sendall(b"+")
                return m.group(1).decode("latin-1")
            try:
                more = self.sock.recv(65536)
            except OSError:
                more = b""
            if not more:
                return None
            self.buf += more

    def ask(self, text):
        self._send(text)
        return self._packet()

    def watch(self, addr, size, kind, call):
        """'kind' is "w" or "r"; call() while the machine stands still"""
        got = self.ask("Z%s,%x,%x" % ({"w": 2, "r": 3}[kind], addr, size))
        if got != "OK":
            raise RuntimeError("QEMU takes no watchpoint: %r" % got)
        self.calls[{"w": "watch", "r": "rwatch"}[kind], addr] = call

    def unwatch(self, addr, size, kind):
        got = self.ask("z%s,%x,%x" % ({"w": 2, "r": 3}[kind], addr, size))
        if got != "OK":
            raise RuntimeError("QEMU lost a watchpoint: %r" % got)
        del self.calls[{"w": "watch", "r": "rwatch"}[kind], addr]

    def stop_at(self, addr, call):
        """call() when the machine is about to run what is at addr; it has
        to leave() from there"""
        if self.ask("Z0,%x,1" % addr) != "OK":
            raise RuntimeError("QEMU takes no breakpoint")
        self.calls["break", addr] = call

    def pass_by(self, addr):
        """No more of stop_at"""
        if self.ask("z0,%x,1" % addr) != "OK":
            raise RuntimeError("QEMU lost a breakpoint")
        del self.calls["break", addr]

    def step_in(self, addr):
        """Lets the machine run what it was stopped at after all"""
        call = self.calls["break", addr]
        self.pass_by(addr)
        if not (self.ask("s") or "").startswith("T"):
            raise RuntimeError("QEMU does not take a step")
        self.stop_at(addr, call)

    def physical(self, on):
        """read() and write() by the address on the machine's bus"""
        if self.ask("Qqemu.PhyMemMode:%d" % on) != "OK":
            raise RuntimeError("QEMU knows no physical addresses")

    def reg(self, n):
        return int.from_bytes(bytes.fromhex(self.ask("p%x" % n)), "little")

    def set_reg(self, n, value):
        if self.ask("P%x=%s" % (n, value.to_bytes(8, "little").hex())) != "OK":
            raise RuntimeError("QEMU does not write a register")

    def leave(self, value=None):
        """Out of the function the machine stopped at the start of, as if
        it had returned"""
        sp = self.reg(RSP)
        back = int.from_bytes(self.read(sp, 8), "little")
        if value is not None:
            self.set_reg(RAX, value)
        self.set_reg(RSP, sp + 8)
        self.set_reg(RIP, back)

    def interrupt(self, call):
        """From another thread: stops the machine for a moment, wherever it
        is, for call(). Only while nothing is watched."""
        self.wanted.append(call)
        self.sock.sendall(b"\x03")

    def read(self, addr, n):
        """The guest's memory, at the address the kernel has it at"""
        out = b""
        while n:
            k = min(n, 1024)
            got = self.ask("m%x,%x" % (addr, k))
            out += bytes.fromhex(got)
            addr, n = addr + k, n - k
        return out

    def write(self, addr, data):
        for i in range(0, len(data), 1024):
            piece = data[i:i + 1024]
            got = self.ask("M%x,%x:%s" % (addr + i, len(piece), piece.hex()))
            if got != "OK":
                raise RuntimeError("QEMU does not write memory: %r" % got)

    def run(self):
        """Lets the machine go, and serves it until it is switched off"""
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    def _serve(self):
        try:
            self._send("c")
            while True:
                stop = self._packet()
                if stop is None or stop[:1] in "WX":
                    return
                m = re.search(r"(r?watch):([0-9a-f]+);", stop)
                call = self.calls.get(
                    (m.group(1), int(m.group(2), 16)) if m else
                    ("break", self.reg(RIP)))
                if call:
                    self.stops += 1
                    call()
                while self.wanted:
                    self.wanted.pop(0)()
                self._send("c")
        except OSError:
            pass                      # the machine was switched off
        except Exception as e:        # a mistake in the model
            self.error = e
            raise
