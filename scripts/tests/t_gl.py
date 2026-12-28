#!/usr/bin/env python3
"""ThreadOS smoke test: OpenGL, through Mesa and OSMesa.

Mesa 26.3 built for ThreadOS (third_party/mesa, `make mesa`), with
OSMesa (apps/mesa/osmesa.c) giving programs a context that draws into
their own memory, and both of gallium's software drivers: softpipe,
which interprets shaders, and llvmpipe, which compiles them to x86-64
code with LLVM while the program runs. gltest (libc/tests/gltest.c)
asks for what Minecraft asks for - a core profile 3.3 context, GLSL
330 shaders, vertex arrays, a texture, a depth buffer - draws scenes
whose every pixel can be worked out by hand, and checks every pixel:

  glClear fills the picture with the clear colour, exactly;
  a triangle drawn by a shader whose colour follows from where the
  pixel is: inside, that colour, outside, the clear colour (the
  pixels within one of an edge are left out - which of those a
  rasterizer takes is its own business);
  two squares at two depths, the near one drawn first: where they
  overlap, the near one stays;
  an 8x8 texture of four colours over the whole picture, sampled
  nearest: each pixel the texel under its centre.

Both drivers must pass every check, and say who they are: the
renderer string is softpipe's, then llvmpipe's with the LLVM it was
built with, so the test cannot pass on one driver twice.
"""

import os
import re
import shutil
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, no64, start_http_server, SERVED

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
GLTEST = os.path.join(BUILD, "user64", "gltest.elf")
CHECKS = ("clear", "triangle", "depth", "texture")


def llvm_version():
    """The LLVM the Makefile builds llvmpipe with"""
    here = os.path.dirname(os.path.dirname(os.path.dirname(
        os.path.abspath(__file__))))
    with open(os.path.join(here, "Makefile")) as fh:
        m = re.search(r"^LLVM_VER\s*:=\s*(\S+)", fh.read(), re.M)
    return m.group(1)


def run(q, driver):
    # To the end of the shell's own line about it, which comes after
    # gltest's last: what is left of one run is not to be the next one's
    out = q.command(f"run gltest {driver}", "exit code", timeout=600,
                    line=True)
    return out.replace("\r", "")


def judge(driver, out, renderer_ok):
    m = re.search(r"^\[gltest\] renderer: (.*)$", out, re.M)
    renderer = m.group(1) if m else None
    check(f"{driver}: the context is {driver}'s ({renderer})",
          renderer is not None and renderer_ok(renderer))
    m = re.search(r"^\[gltest\] version: (\d+)\.(\d+) \(Core Profile\) "
                  r"Mesa (\S+)", out, re.M)
    check(f"{driver}: a core profile of OpenGL 3.3 or later, Mesa's "
          f"({m.group(0) if m else 'none'})",
          m is not None and (int(m.group(1)), int(m.group(2))) >= (3, 3))
    for name in CHECKS:
        m = re.search(rf"^\[gltest\] {name}: (ok|FAIL) \((\d+) pixels "
                      rf"checked, (\d+) wrong\)", out, re.M)
        checked = int(m.group(2)) if m else 0
        check(f"{driver}: {name} - every pixel as worked out "
              f"({m.group(0)[9:] if m else 'no result'})",
              m is not None and m.group(1) == "ok" and m.group(3) == "0"
              and checked >= 40000)
    m = re.search(r"^\[gltest\] triangle covers (\d+) pixels", out, re.M)
    inside = int(m.group(1)) if m else 0
    # the triangle's area is 15925 pixels; less the band along its edges
    check(f"{driver}: the triangle's inside was checked, not just the "
          f"outside ({inside} pixels)", 14000 <= inside <= 15925)
    check(f"{driver}: no GL error, no shader that did not compile, and "
          f"gltest ends well",
          "[gltest] done 0" in out and "exit code 0" in out)


def main():
    print("--- OpenGL (Mesa, OSMesa) ---")
    reason = no64()
    if reason:
        print("SKIPPED: " + reason)
        return summary()
    if not os.path.exists(GLTEST):
        print("SKIPPED: no gltest - make mesa, then make " + GLTEST)
        return summary()

    work = tempfile.mkdtemp()
    try:
        SERVED["/gltest"] = open(GLTEST, "rb").read()
        port, stop = start_http_server()
        disk = os.path.join(work, "disk.img")
        with open(disk, "wb") as fh:
            fh.truncate(160 * 1024 * 1024)
        q = Qemu(KERNEL, INITRD, disk, serial=os.path.join(work, "s.log"),
                 cpus=2, append="nodesktop", ram_mib=1024,
                 qemu="qemu-system-x86_64")
        try:
            q.wait_serial("The 64-bit system is ready", timeout=90)
            q.wait_serial("[net] DHCP", timeout=60)
            out = q.command(f"run httpget 10.0.2.2 {port} /gltest gltest",
                            "[httpget] done", timeout=240, line=True)
            check("gltest reaches ThreadOS's disk",
                  "[httpget] done, exit code 0" in out)

            judge("softpipe", run(q, "softpipe"),
                  lambda r: r == "softpipe")
            ver = llvm_version()
            judge("llvmpipe", run(q, "llvmpipe"),
                  lambda r: r.startswith(f"llvmpipe (LLVM {ver},"))
        finally:
            q.close()
            stop()
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
