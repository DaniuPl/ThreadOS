#!/usr/bin/env python3
"""ThreadOS test: Python - CPython built for ThreadOS - runs programs.

CPython's release, built against musl with every module of the standard
library inside the one program (Makefile: `make python`), is put on the
disk this test boots from the way it lies on an installed system:
/usr/bin/python3 (and python) and the standard library in
/usr/lib/python3.15. Then, typed into the shell on ThreadOS:

  python3 --version names the release; -c runs a line of code

  it runs scripts/tests/python/pyprog.py - integers and floating point
  to the last digit, decimal and fractions, re, unicodedata, json, the
  hashes (OpenSSL's and CPython's own), zlib and gzip, struct, random
  with a seed, datetime, dataclasses, tomllib, csv, pickle, sqlite,
  eight threads under a lock and a thread pool, files and directories,
  child processes with pipes, a TCP and a TLS connection to servers on
  this machine (the certificate checked against the test's own
  authority), asyncio and ctypes - and every line it prints is the line
  the same release of CPython prints running it here, on Linux and
  glibc; so is the file it writes, read off the disk afterwards

  a script that fails is pointed at by file and line, with the
  exception's name and message, and python3 ends with code 1

Run on its own or through scripts/run_tests.py.
"""

import os
import re
import shutil
import socket
import socketserver
import ssl
import subprocess
import sys
import tempfile
import threading

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary, Ext2Image

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
SDK = os.path.join(BUILD, "python-sdk")
HOST_PY = os.path.join(BUILD, "python", "host", "python")
SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "python")
PROMPT = "thread64>"
PY = "/usr/bin/python3"
DONE = "[%s] done, exit code" % PY
VERSION = "3.15.3"


class Echo(socketserver.StreamRequestHandler):
    """A line back as it came - over TCP, or over TLS when the server
    has a context to wrap the connection in"""

    def handle(self):
        ctx = getattr(self.server, "tls", None)
        conn = self.connection
        # A client may close without TLS's goodbye, or before reading
        # the line back (an asyncio writer closed at once): its business,
        # not a failure here - what it got is checked on its side
        try:
            if ctx:
                conn = ctx.wrap_socket(conn, server_side=True)
            f = conn.makefile("rwb")
            line = f.readline()
            f.write(line)
            f.flush()
            if ctx:
                conn.unwrap()
        except OSError:
            pass


class Server(socketserver.ThreadingTCPServer):
    daemon_threads = True
    allow_reuse_address = True


def serve(tls=None):
    srv = Server(("127.0.0.1", 0), Echo)
    srv.tls = tls
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def make_certs(work):
    """A certificate authority of the test's own, and the echo server's
    certificate for threados.test signed by it - made by OpenSSL"""
    def run(*args):
        subprocess.run(["openssl"] + list(args), check=True,
                       capture_output=True)
    ca_key, ca = os.path.join(work, "ca.key"), os.path.join(work, "ca.pem")
    key, csr = os.path.join(work, "srv.key"), os.path.join(work, "srv.csr")
    crt, ext = os.path.join(work, "srv.pem"), os.path.join(work, "srv.ext")
    run("req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
        "-nodes", "-keyout", ca_key, "-out", ca, "-days", "7300",
        "-subj", "/CN=ThreadOS test authority",
        "-addext", "basicConstraints=critical,CA:TRUE",
        "-addext", "keyUsage=critical,keyCertSign,cRLSign")
    run("req", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
        "-nodes", "-keyout", key, "-out", csr, "-subj", "/CN=threados.test")
    with open(ext, "w") as f:
        # What Python's default context holds a server's certificate to
        # (VERIFY_X509_STRICT): the key it was signed with named, and
        # what the key is for
        f.write("subjectAltName=DNS:threados.test\n"
                "basicConstraints=CA:FALSE\n"
                "authorityKeyIdentifier=keyid,issuer\n"
                "subjectKeyIdentifier=hash\n"
                "keyUsage=critical,digitalSignature\n"
                "extendedKeyUsage=serverAuth\n")
    run("x509", "-req", "-in", csr, "-CA", ca, "-CAkey", ca_key,
        "-CAcreateserial", "-out", crt, "-days", "7300", "-extfile", ext)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(crt, key)
    return ca, ctx


def make_disk(work, ca):
    tree = os.path.join(work, "tree")
    os.mkdir(tree)
    # cp -a keeps the symbolic link python3 -> python3.15
    subprocess.run(["cp", "-a", os.path.join(SDK, "usr"), tree], check=True)
    for d in ("tmp", "w"):
        os.mkdir(os.path.join(tree, d))
        os.chmod(os.path.join(tree, d), 0o1777)
    for s in ("pyprog.py", "pybad.py"):
        shutil.copy(os.path.join(SRC, s), os.path.join(tree, "w", s))
    shutil.copy(ca, os.path.join(tree, "w", "ca.pem"))
    size = int(subprocess.run(["du", "-sm", tree], check=True,
                              capture_output=True, text=True).stdout.split()[0])
    img = os.path.join(work, "disk.img")
    subprocess.run(["truncate", "-s", "%dM" % (size + 128), img], check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-d", tree, img], check=True)
    return img


def in_order(want, out):
    """Every line of want in out, one after another: the first one that
    is not, or None"""
    at = 0
    for line in want:
        i = out.find(line, at)
        if i < 0:
            return line
        at = i + len(line)
    return None


def python_on(q, args, timeout=600):
    out = q.command("run %s %s" % (PY, args), DONE, timeout=timeout, line=True)
    return out.replace("\r", "")


def code_of(out):
    m = re.search(r"\[%s\] done, exit code (-?\d+)" % re.escape(PY), out)
    return int(m.group(1)) if m else None


def main():
    print("--- Python on ThreadOS ---")
    if not os.path.exists(os.path.join(SDK, "done.stamp")):
        print("SKIPPED: no " + SDK + " - make python")
        return summary()

    work = tempfile.mkdtemp()
    try:
        ca, tls = make_certs(work)
        plain, secure = serve(), serve(tls)
        tcp_port, tls_port = plain.server_address[1], secure.server_address[1]

        # The independent half: the same release on this machine's Linux
        here = os.path.join(work, "here")
        os.mkdir(here)
        res = subprocess.run([HOST_PY, "-I", os.path.join(SRC, "pyprog.py"),
                              "127.0.0.1", str(tcp_port), str(tls_port), ca,
                              here], capture_output=True, text=True,
                             timeout=300)
        want = [l for l in res.stdout.splitlines() if l.strip()]
        if res.returncode:
            print(res.stderr[-2000:])
        check("CPython %s on this machine runs pyprog.py to its end "
              "(%d lines)" % (VERSION, len(want)),
              res.returncode == 0 and want and want[-1] == "the end")
        with open(os.path.join(here, "pyprog.out"), encoding="utf-8") as f:
            want_file = f.read()

        img = make_disk(work, ca)
        # A processor with AVX2 ("max"), as most machines have: CPython
        # chooses its hash code by what CPUID offers, and its AVX2
        # BLAKE2 died of Invalid Opcode on ThreadOS, which does not
        # turn AVX on - QEMU's default processor offers no AVX
        q = Qemu(KERNEL, INITRD, img, sata=True, append=TEXT_MODE,
                 cpu_model="max", ram_mib=2048,
                 serial=os.path.join(work, "s.log"))
        try:
            q.wait_serial(PROMPT, timeout=120)

            out = python_on(q, "--version")
            check("python3 --version runs on ThreadOS and names its release",
                  "Python " + VERSION in out and code_of(out) == 0)
            out = q.command("run /usr/bin/python --version",
                            "[/usr/bin/python] done, exit code",
                            timeout=120, line=True)
            check("so does python, the other name it lies under",
                  "Python " + VERSION in out)

            out = python_on(q, "-c print(sum(range(10**6)),6*7)")
            check("python3 -c runs a line of code",
                  "499999500000 42" in out and code_of(out) == 0)
            # CPython finds where it is installed by landmarks (--version
            # ends before it looks), and says so on every start when one
            # is missing
            check("it finds its own files without a word about them",
                  "Could not find" not in out and "WARN" not in out)

            out = python_on(q, "/w/pyprog.py 10.0.2.2 %d %d /w/ca.pem /tmp"
                            % (tcp_port, tls_port))
            missing = in_order(want, out)
            if missing:
                print("ThreadOS's run, to its end:\n" +
                      "\n".join(out.split("\n")[-30:]))
            check("pyprog.py prints, line for line, what CPython on Linux "
                  "prints (%d lines; first missing: %s)" %
                  (len(want), missing),
                  missing is None and code_of(out) == 0)

            out = python_on(q, "/w/pybad.py")
            if code_of(out) != 1 or "ZeroDivisionError" not in out:
                print(out[-1500:])
            check("a script that fails is pointed at by file and line",
                  'File "/w/pybad.py", line 9, in weigh' in out and
                  'File "/w/pybad.py", line 13, in <module>' in out)
            check("with the exception's name and message",
                  "ZeroDivisionError: division by zero" in out)
            check("and python3 ends with code 1 (%s)" % code_of(out),
                  code_of(out) == 1)
            q.command("sync", PROMPT, timeout=60)
        finally:
            q.close()

        data = Ext2Image(img).read("/tmp/pyprog.out")
        got = data.decode("utf-8", "replace") if data else None
        check("pyprog.out, read off the disk, is the file CPython on Linux "
              "wrote (%s B)" % (len(data) if data else "no file"),
              got == want_file)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


sys.exit(main())
