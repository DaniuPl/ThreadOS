"""What a laptop's firmware brings, for tests on a machine that is none:
descriptions in ASL, compiled by Intel's own compiler, and tables."""

import os
import struct
import subprocess
import time


def compile_asl(work, name, asl):
    """The AML's path, for -acpitable file=; None if iasl refuses it"""
    src = os.path.join(work, name + ".asl")
    with open(src, "w") as fh:
        fh.write(asl)
    out = subprocess.run(["iasl", "-p", os.path.join(work, name), src],
                         capture_output=True, text=True)
    aml = os.path.join(work, name + ".aml")
    if out.returncode or not os.path.exists(aml):
        print(out.stdout + out.stderr)
        return None
    return aml


def table(work, name, signature, body):
    """Any other table: -acpitable's argument for it"""
    path = os.path.join(work, name + ".dat")
    with open(path, "wb") as fh:
        fh.write(body)
    return "sig=%s,rev=1,oem_id=THREAD,data=%s" % (signature, path)


def port(address):
    """An 8-bit port as ACPI's generic address"""
    return struct.pack("<BBBBQ", 1, 8, 0, 1, address)


def global_lock(read):
    """Where the lock shared with the firmware is, found the way the
    system finds it; read(address, bytes)"""
    area = read(0xE0000, 0x20000)
    rsdt = struct.unpack_from("<I", area, area.index(b"RSD PTR ") + 16)[0]
    n = struct.unpack("<I", read(rsdt + 4, 4))[0]
    for at in struct.unpack("<%dI" % ((n - 36) // 4), read(rsdt + 36, n - 36)):
        if read(at, 4) == b"FACP":
            return struct.unpack("<I", read(at + 36, 4))[0] + 16
    raise RuntimeError("the machine has no FADT")


def line_with(q, text, timeout=60):
    """The whole line of the log with 'text' in it, '' if it never came"""
    end = time.time() + timeout
    while time.time() < end:
        for ln in q.serial().replace("\r", "").split("\n")[:-1]:
            if text in ln:
                return ln.replace("thread64> ", "").strip()
        time.sleep(0.2)
    return ""
