#!/usr/bin/env python3
"""ThreadOS smoke test: JavaScriptCore, WebKit's JavaScript engine.

The first piece of WebKit on ThreadOS: its engine, built from
WebKitGTK's release by WebKit's own CMake (apps/webkit/), runs as 'jsc',
the engine's shell. What it prints is held to what Node.js prints for
the same files - another engine, V8, on the same ICU:

  an expression from the command line

  core.js, the language: numbers printed shortest-first, strings,
  regular expressions with named groups and Unicode properties,
  classes with private fields, generators, destructuring, typed
  arrays, Proxy, JSON, dates, the errors' kinds, and promises, timers
  and async functions in the order they happen

  intl.js, what rests on ICU: Unicode properties and case,
  normalization, Polish and English collation, numbers, currencies,
  plurals, dates in time zones, relative times, lists, word and
  grapheme segmentation, display names - and the collector, after tens
  of thousands of objects made and dropped, with the kept ones intact

  an exception nobody catches ends the program with an error code and
  says what it was

  jit.js, code hot enough to be compiled - integers that overflow,
  doubles, objects of one shape and of seven, closures, typed arrays,
  strings, a function made hot on integers and then handed everything
  else (its compiled code left for slower code), exceptions out of hot
  code, regular expressions, a loop compiled while it runs, generators:
  the JIT's machine code, written into memory the kernel hands out for
  code. jsc says which tiers ran - the DFG compiled the hot functions,
  and code of the last tier, the FTL's, ran - and the same script
  without the JIT (--useJIT=false) prints the same, says none of that,
  and takes more than twice as long. The machine is QEMU's "max", whose
  processor has AVX the system has not turned on: the JIT must not use
  it (apps/webkit/patches/jit-avx-needs-os.patch)

  wasm.js, WebAssembly: modules written byte by byte - integers, 64-bit
  ones as BigInt, doubles, recursion, a data segment, memory read and
  written from both sides and grown, calls into JavaScript and an
  exception out of one, a table called through, globals, exception tags
  - and every trap: out of bounds, division by zero, a conversion that
  does not fit, unreachable, a call through the wrong type or an empty
  slot, recursion with no end. Out-of-bounds accesses land in the 4 GiB
  a "fast memory" reserves (the log says it was reserved) and are caught
  by the page fault, through JavaScriptCore's SIGSEGV handler, which
  moves the program on to the trap. With the BBQ and OMG JITs hot code
  runs several times as fast as the same function in fresh modules; with
  the in-place interpreter alone (--useBBQJIT=false --useOMGJIT=false)
  it prints the same and is not faster hot than cold

  an endless loop, compiled, is stopped by the watchdog (--watchdog):
  the engine breaks into running machine code with a signal to the
  thread (VM traps)

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import ptest                 # noqa: E402
from ptest import *          # noqa: F401,F403,E402
from ptest import check, summary  # noqa: E402

JS_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "js")
PROMPTS = ("thread64>", "thread64#")    # the kernel's shell, plain and admin
SPIN = b"print('spinning');\nlet i = 0;\nfor (;;)\n    i = (i + 1) | 0;\n"
THROWS = (b"function deep(n) {\n"
          b"    if (!n) throw new TypeError('no luck');\n"
          b"    deep(n - 1);\n}\n"
          b"print('before');\ndeep(3);\nprint('never');\n")


def node(path):
    """What Node.js prints for a script, or None without Node.js"""
    if not shutil.which("node"):
        return None
    p = subprocess.run(["node", path], capture_output=True, text=True,
                       timeout=60)
    return [l for l in p.stdout.split("\n") if l]


def wait_after(q, seen, text, timeout):
    """What arrived after 'seen', up to the end of the text's line: the
    exit code is the last thing on the line waited for"""
    return q.wait_after(seen, text, timeout, line=True)


def run(q, command, timeout=60):
    """A program from the kernel's shell: what it printed, its exit code"""
    seen = len(q.serial())
    q.type_line(command)
    name = command.split()[1]
    out = wait_after(q, seen, f"[{name}] done, exit code", timeout)
    out = out.encode("latin1").decode("utf-8", "replace")
    m = re.search(r"\[%s\] done, exit code (-?\d+)" % re.escape(name), out)
    lines = [l.strip("\r") for l in out.replace("\r", "").split("\n")]
    body = [l for l in lines[1:] if l and not l.startswith(
            (f"[{name}]", "[kernel]", "[ OK ]", "[ !! ]") + PROMPTS)]
    return body, int(m.group(1)) if m else None


ICU_MAJOR = "78"                    # third_party/icu


def node_icu():
    """The major version of the ICU Node.js carries, or None"""
    if not shutil.which("node"):
        return None
    p = subprocess.run(["node", "-p", "process.versions.icu"],
                       capture_output=True, text=True, timeout=30)
    return p.stdout.strip().split(".")[0] or None


def against_node(q, name, timeout=300, same_icu=False):
    want = node(os.path.join(JS_DIR, name))
    if want is None:
        print(f"SKIPPED: no Node.js to compare {name} with")
        return None
    # The formats of dates and numbers are ICU's data, which changes
    # between its versions: a Node.js on another ICU is no reference
    if same_icu and node_icu() != ICU_MAJOR:
        print(f"SKIPPED: Node.js has ICU {node_icu()}, not {ICU_MAJOR}, "
              f"to compare {name} with")
        return None
    got, code = run(q, f"run jsc {name}", timeout=timeout)
    first = next((i for i, (w, g) in enumerate(zip(want, got)) if w != g),
                 None)
    where = (f"first difference at line {first + 1}: node {want[first]!r}, "
             f"jsc {got[first]!r}" if first is not None else
             f"node {len(want)} lines, jsc {len(got)}")
    check(f"jsc {name} prints exactly what Node.js prints ({where})",
          got == want)
    check(f"and ends with code 0 (got {code})", code == 0)
    return got


def tagged(lines, prefix):
    """The rest of the '~' line jsc printed after the prefix, or None"""
    return next((l[len(prefix):] for l in lines if l.startswith(prefix)),
                None)


def jit(q):
    """jit.js with the JIT and without it, against Node.js"""
    want = node(os.path.join(JS_DIR, "jit.js"))
    if want is None:
        print("SKIPPED: no Node.js to compare jit.js with")
        return
    want = [l for l in want if not l.startswith("~")]
    times = {}
    for label, command in (("with the JIT", "run jsc jit.js"),
                           ("without it", "run jsc --useJIT=false jit.js")):
        got, code = run(q, command, timeout=1200)
        plain = [l for l in got if not l.startswith("~")]
        first = next((i for i, (w, g) in enumerate(zip(want, plain))
                      if w != g), None)
        where = (f"first difference at line {first + 1}: node "
                 f"{want[first]!r}, jsc {plain[first]!r}"
                 if first is not None else
                 f"node {len(want)} lines, jsc {len(plain)}")
        check(f"{label}: jsc jit.js prints exactly what Node.js prints "
              f"({where})", plain == want)
        check(f"{label}: and ends with code 0 (got {code})", code == 0)
        m = re.match(r"(\d+) ms", tagged(got, "~time ") or "")
        times[label] = int(m.group(1)) if m else None
        # The measure t_webkit holds pages to, where there is no jsc to
        # time against: hot code against cold in the same run
        up = tagged(got, "~speed-up ") or ""
        n = int(up.split()[0]) if up[:1].isdigit() else None
        if label == "with the JIT":
            check(f"{label}: hot code runs at least five times as fast as "
                  f"cold ({up})", n is not None and n >= 5)
        else:
            check(f"{label}: hot code runs at most three times as fast as "
                  f"cold, all of it interpreted ({up})",
                  n is not None and n <= 3)
        options = tagged(got, "~options ")
        # Without a JIT jsc says a million, so that tests waiting for a
        # compile end
        counts = {}
        for name in ("sumSquares", "mix32", "harmonic", "walk", "deopt"):
            n = tagged(got, f"~dfg compiles of {name}: ")
            counts[name] = int(n) if n and n.isdigit() else None
        final = tagged(got, "~final tier: ")
        if label != "with the JIT":
            # What the checks below tell apart: the same lines from the
            # interpreter. jsc's options read as 1 and 0; a count is the
            # pretended million, or 0 where the code was thrown away
            check(f"without it: no JIT, no DFG compile, no last tier "
                  f"({options}; {counts}; {final})",
                  options is not None and options.startswith("useJIT 0 ") and
                  all(c in (0, 1000000) for c in counts.values()) and
                  final == "not reached")
            continue
        check(f"jsc's JITs are on: baseline, DFG, FTL and the regular "
              f"expressions' ({options})",
              options == "useJIT 1 useDFGJIT 1 useFTLJIT 1 useRegExpJIT 1")
        check(f"DFG compiled each hot function ({counts})",
              all(c is not None and 1 <= c < 1000000
                  for c in counts.values()))
        check(f"and code of the last tier, the FTL's, ran ({final})",
              bool(final) and final.startswith("reached after "))
    check(f"compiled, a hot loop runs more than twice as fast as "
          f"interpreted ({times})",
          None not in times.values() and
          2 * times["with the JIT"] < times["without it"])


# What --logWasmMemory says when a fast memory was reserved: its base and
# how many there are now
FAST = re.compile(r"Allocated virtual: \{basePtr = 0x0*[1-9a-f][0-9a-f]*, "
                  r"kind = Success\w*\}; state: fast memories = +[1-9]")


def wasm(q):
    """wasm.js with JavaScriptCore's WebAssembly JITs and with its
    interpreter alone, against Node.js"""
    want = node(os.path.join(JS_DIR, "wasm.js"))
    if want is None:
        print("SKIPPED: no Node.js to compare wasm.js with")
        return
    want = [l for l in want if not l.startswith("~")]
    for label, command in (
            ("with the JITs", "run jsc --logWasmMemory=1 wasm.js"),
            ("interpreted",
             "run jsc --useBBQJIT=false --useOMGJIT=false wasm.js")):
        got, code = run(q, command, timeout=900)
        logged = [l for l in got if re.match(r"(Allocated|Freed) ", l)]
        plain = [l for l in got if not l.startswith("~") and l not in logged]
        first = next((i for i, (w, g) in enumerate(zip(want, plain))
                      if w != g), None)
        where = (f"first difference at line {first + 1}: node "
                 f"{want[first]!r}, jsc {plain[first]!r}"
                 if first is not None else
                 f"node {len(want)} lines, jsc {len(plain)}")
        check(f"{label}: jsc wasm.js prints exactly what Node.js prints "
              f"({where})", plain == want)
        check(f"{label}: and ends with code 0 (got {code})", code == 0)
        options = tagged(got, "~options ")
        up = tagged(got, "~speed-up ") or ""
        n = int(up.split()[0]) if up[:1].isdigit() else None
        if label == "with the JITs":
            check(f"{label}: the in-place interpreter, BBQ and OMG, and fast "
                  f"memories ({options})",
                  options == "useWasmIPInt 1 useBBQJIT 1 useOMGJIT 1 "
                             "useWasmFastMemory 1")
            fast = next((l for l in logged if FAST.match(l)), None)
            check(f"{label}: a fast memory was reserved, so out-of-bounds "
                  f"accesses were caught by the fault ({fast or logged[:2]})",
                  fast is not None)
            check(f"{label}: hot code runs at least three times as fast as "
                  f"the same function cold ({up})", n is not None and n >= 3)
        else:
            check(f"{label}: no JIT for WebAssembly ({options})",
                  options == "useWasmIPInt 1 useBBQJIT 0 useOMGJIT 0 "
                             "useWasmFastMemory 1")
            check(f"{label}: and hot code is no faster than cold, all of it "
                  f"interpreted ({up})", n is not None and n <= 2)


def watchdog(q):
    """An endless loop stopped from outside"""
    got, code = run(q, "run jsc --watchdog=3000 spin.js", timeout=240)
    text = "\n".join(got)
    check(f"an endless loop is compiled and still stopped by the watchdog: "
          f"jsc ends with an error code ({code}) and says why ({got[-3:]})",
          "spinning" in got and code not in (0, None) and
          "JavaScript execution terminated." in text)


def avx(q):
    """Whether QEMU's "max" processor has AVX - what makes the JIT's
    test of it worth anything"""
    r = q.cmd({"execute": "query-cpu-model-expansion",
               "arguments": {"type": "full", "model": {"name": "max"}}})
    return bool(r["return"]["model"]["props"].get("avx"))


def main():
    for name in ("core.js", "intl.js", "jit.js", "wasm.js"):
        with open(os.path.join(JS_DIR, name), "rb") as fh:
            ptest.SERVED["/" + name] = fh.read()
    ptest.SERVED["/throws.js"] = THROWS
    ptest.SERVED["/spin.js"] = SPIN
    work = tempfile.mkdtemp()
    disk = os.path.join(work, "disk.img")
    with open(disk, "wb") as fh:
        fh.truncate(16 * 1024 * 1024)
    port, stop_http = start_http_server()
    try:
        # The engine with its ICU data is the biggest program there is.
        # QEMU's "max" processor: it has AVX, which the system does not
        # turn on, and the JIT is to leave alone
        q = Qemu(KERNEL, INITRD, disk, serial=os.path.join(work, "s.log"),
                 ram_mib=512, cpu_model="max")
        try:
            check("the desktop came up", q.wait_desktop())
            q.wait_acpica()
            q.click_desktop()
            got, code = run(q, "run jsc -e print(6*7,typeof(WebAssembly))")
            check(f"jsc evaluates an expression from the command line "
                  f"({got}, code {code})",
                  got == ["42 object"] and code == 0)

            fetched = 0
            names = ("core.js", "intl.js", "throws.js", "jit.js", "spin.js",
                     "wasm.js")
            for name in names:
                _, c = run(q, f"run httpget 10.0.2.2 {port} /{name} {name}")
                fetched += c == 0
            check(f"the scripts reach the disk ({fetched} of {len(names)})",
                  fetched == len(names))

            core = against_node(q, "core.js")
            if core:
                check(f"(core.js is not a short story: {len(core)} lines, "
                      f"the last the promises' order)", len(core) > 35 and
                      core[-1].startswith("start sync micro timer"))
            intl = against_node(q, "intl.js", same_icu=True)
            if intl:
                check(f"(and intl.js reached the collector's line: "
                      f"{intl[-2]!r})", intl[-2].startswith("60 "))

            got, code = run(q, "run jsc throws.js")
            text = "\n".join(got)
            check(f"an uncaught exception ends it with an error code ({code}) "
                  f"and says what it was ({got[:3]})",
                  code not in (0, None) and "TypeError: no luck" in text and
                  "before" in got and "never" not in got)

            check("the machine's processor has AVX (QEMU's \"max\")", avx(q))
            jit(q)
            wasm(q)
            watchdog(q)
        finally:
            q.close()
    finally:
        stop_http()
        shutil.rmtree(work, ignore_errors=True)
    return summary()


sys.exit(main())
