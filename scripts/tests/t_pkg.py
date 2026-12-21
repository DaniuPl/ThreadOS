#!/usr/bin/env python3
"""ThreadOS test: pkg, packages of files put into /usr.

pkg (user64/pkg.c, user/upkg.h) reads packages.txt from beside the
packages (scripts/mkpkg.py makes both), checks its signature against
the key that signs ThreadOS - here a key of the test's own, trusted
through /update.key as t_update and t_market do - and unpacks a
package, a gzip'd tar of usr/, into /usr, recording what it put down
in /var/lib/pkg. A server on this machine plays the place the releases
lie (/pkg.url names it). Typed into the kernel's shell, as an ordinary
user unless said:

  pkg search lists what the catalogue offers for this machine, not
  what is made for another; pkg install as an ordinary user is refused
  and says how to ask; sudo pkg install hello installs it, and the
  program it put in /usr/bin runs by its bare name, and through the
  link beside it; pkg list and pkg files say what is installed; a
  second install says it is installed already
  a package that needs two others brings the one missing first
  a link that goes up and down again inside /usr is put down and leads
  where it says
  refused, each leaving the disk as it was: an archive with a way out
  of /usr in it, a link that goes up from under a link - one on the
  disk, or one its own archive puts down first - so that its ways up
  would end outside /usr, a file another package owns, a file no package put
  there, a package that is not the bytes the catalogue names, one made
  for another machine, and a catalogue signed by another key
  a newer catalogue: pkg update counts one, sudo pkg upgrade puts the
  new version down and takes off the file it no longer has; remove
  refuses while another package needs it, then takes everything off
  sudo pkg install python, when the build has make python's tree: the
  interpreter then runs as python3, finds itself in /usr/bin, and
  prints what the same line prints on this machine

and then, off the disk image (debugfs, an independent reader of the
file system): no file of a refused package and nothing outside /usr,
the file no package put there as it was, the records, and /usr's
Python tree file for file and byte for byte the tree it was packed
from.

Run on its own or through scripts/run_tests.py.
"""

import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403,E402
from ptest import check, summary, SERVED, start_http_server, Ext2Image  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
SDK = os.path.join(BUILD, "python-sdk")
HOST_PY = os.path.join(BUILD, "python", "host", "python")
HELLO_ELF = os.path.join(BUILD, "user64", "hello64.elf")
HELLO = "[hello64] hello, I am a 64-bit ELF from the initrd"
PROMPT = "thread64>"
DONE = "[pkg] done, exit code"
MINE = b"the administrator's own file, which no package put here\n"


def make_key(work, name):
    k = os.path.join(work, name + ".pem")
    subprocess.run(["openssl", "ecparam", "-name", "prime256v1", "-genkey",
                    "-noout", "-out", k], check=True, capture_output=True)
    der = subprocess.run(["openssl", "ec", "-in", k, "-pubout", "-outform",
                          "DER"], check=True, capture_output=True).stdout
    return k, der[-65:].hex()


def tree(work, name, files, links=()):
    """A package's tree: {path under usr/: bytes or (bytes, mode)}"""
    top = os.path.join(work, "trees", name)
    for path, data in files.items():
        mode = 0o644
        if isinstance(data, tuple):
            data, mode = data
        full = os.path.join(top, path)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "wb") as f:
            f.write(data)
        os.chmod(full, mode)
    for path, to in links:
        full = os.path.join(top, path)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        os.symlink(to, full)
    return top


def evil_archive(work):
    """A package with a way out of /usr: a sound file first, so that one
    written before the whole was checked would show"""
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as t:
        for name, data in [("usr/share/evil/first.txt", b"first\n"),
                           ("usr/../etc/evil", b"out of /usr\n")]:
            ti = tarfile.TarInfo(name)
            ti.size = len(data)
            ti.mode = 0o644
            t.addfile(ti, io.BytesIO(data))
    path = os.path.join(work, "evil-1-1-x86_64.tpkg")
    import gzip
    with open(path, "wb") as f:
        f.write(gzip.compress(raw.getvalue(), mtime=0))
    return path


def link_archive(work, name, entries):
    """A package made by hand, as mkpkg.py would not make it: entries of
    (path, None) for a directory or (path, target) for a link"""
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as t:
        for path, to in entries:
            ti = tarfile.TarInfo(path)
            if to is None:
                ti.type, ti.mode = tarfile.DIRTYPE, 0o755
            else:
                ti.type, ti.mode, ti.linkname = tarfile.SYMTYPE, 0o777, to
            t.addfile(ti)
    path = os.path.join(work, "%s-1-1-x86_64.tpkg" % name)
    import gzip
    with open(path, "wb") as f:
        f.write(gzip.compress(raw.getvalue(), mtime=0))
    return path


def catalogue(work, key, name, packages, version=None):
    """mkpkg.py run on the packages: {file name: bytes} of what it made"""
    src = os.path.join(work, name + ".json")
    with open(src, "w") as f:
        json.dump({"packages": packages}, f)
    out = os.path.join(work, name)
    subprocess.run([sys.executable, os.path.join(ROOT, "scripts", "mkpkg.py"),
                    out, key, src] + ([str(version)] if version else []),
                   check=True, capture_output=True)
    return {n: open(os.path.join(out, n), "rb").read()
            for n in os.listdir(out)}


def serve(made, at):
    for k in [k for k in SERVED if k.startswith(at)]:
        del SERVED[k]
    for n, data in made.items():
        SERVED[at + n] = data


def make_disk(work, pub, port, big):
    top = os.path.join(work, "disk")
    os.makedirs(os.path.join(top, "usr", "local"))
    os.makedirs(os.path.join(top, "tmp"))
    with open(os.path.join(top, "update.key"), "w") as f:
        f.write(pub + "\n")
    with open(os.path.join(top, "pkg.url"), "w") as f:
        f.write("http://10.0.2.2:%d/pkgs\n" % port)
    with open(os.path.join(top, "usr", "local", "mine.txt"), "wb") as f:
        f.write(MINE)
    img = os.path.join(work, "disk.img")
    subprocess.run(["truncate", "-s", "%dM" % (320 if big else 64), img],
                   check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-d", top, img], check=True)
    return img


def pkg(q, args, sudo=False, timeout=120):
    cmd = "run pkg " + args
    if sudo:
        out = q.sudo(cmd, DONE, timeout=timeout, line=True)
    else:
        out = q.command(cmd, DONE, timeout=timeout, line=True)
    return out.replace("\r", "")


def code_of(out, prog="pkg"):
    m = re.search(r"\[%s\] done, exit code (-?\d+)" % re.escape(prog), out)
    return int(m.group(1)) if m else None


def run_prog(q, line, timeout=60):
    prog = line.split()[0]
    out = q.command("run " + line, ["[%s] done, exit code" % prog,
                                    "there is no program"],
                    timeout=timeout, line=True)
    return out.replace("\r", "")


def walk(top):
    """{path: ('f', bytes) | ('l', target) | ('d', None)} under top"""
    got = {}
    for here, dirs, names in os.walk(top):
        rel = os.path.relpath(here, top)
        if rel != ".":
            got[rel] = ("d", None)
        for n in names + [d for d in dirs
                          if os.path.islink(os.path.join(here, d))]:
            p = os.path.join(here, n)
            r = os.path.normpath(os.path.join(rel, n))
            if os.path.islink(p):
                got[r] = ("l", os.readlink(p))
            else:
                with open(p, "rb") as f:
                    got[r] = ("f", f.read())
    return got


def main():
    print("--- pkg: packages of files ---")
    work = tempfile.mkdtemp()
    try:
        key, pub = make_key(work, "threados")
        other, _ = make_key(work, "other")
        hello_elf = open(HELLO_ELF, "rb").read()
        v1 = tree(work, "hello1", {
            "usr/bin/hellopkg": (hello_elf, 0o755),
            "usr/share/hello/greeting.txt": b"hello, the first\n",
            "usr/share/hello/old.txt": b"only in the first version\n"},
            [("usr/bin/hi", "hellopkg")])
        v2 = tree(work, "hello2", {
            "usr/bin/hellopkg": (hello_elf, 0o755),
            "usr/share/hello/greeting.txt": b"hello, the second\n",
            "usr/share/hello/new.txt": b"only in the second version\n"},
            [("usr/bin/hi", "hellopkg")])
        base = tree(work, "base", {"usr/share/base/base.txt": b"base\n"})
        needy = tree(work, "needy", {"usr/share/needy/x.txt": b"needy\n"})
        clash = tree(work, "clash", {
            "usr/share/clash/c.txt": b"c\n",
            "usr/share/hello/greeting.txt": b"not hello's\n"})
        squat = tree(work, "squat", {"usr/local/mine.txt": b"squatted\n"})
        foreign = tree(work, "foreign", {"usr/share/foreign/f.txt": b"f\n"})
        tampered = tree(work, "tampered", {"usr/share/tamp/t.txt": b"t\n"})
        evil = evil_archive(work)
        # A link may go up inside /usr (/usr/bin/java ->
        # ../lib/jvm/java-25/bin/java), counted from the directory its
        # path names. ladder's link is one: from /usr/share/ladder, two
        # up and into /usr/z. sly's goes three up from under ladder's
        # link - three up from /usr/z, where it would really be, is out
        # of /usr - and sly2 does the same through a link of its own
        ladder = tree(work, "ladder", {"usr/z/z.txt": b"up the ladder\n"},
                      [("usr/share/ladder/up", "../../z")])
        sly = link_archive(work, "sly", [
            ("usr/share/ladder/up/w", "../../../etc/sly")])
        sly2 = link_archive(work, "sly2", [
            ("usr/y", None), ("usr/share/sly2", None),
            ("usr/share/sly2/q", "../../y"),
            ("usr/share/sly2/q/w", "../../../etc/sly2")])

        def desc(id, tree_, version=1, label="1.0", **kw):
            d = {"id": id, "version": version, "label": label,
                 "arch": "x86_64", "summary": "the package %s" % id,
                 "licence": "MIT", "tree": tree_}
            d.update(kw)
            return d

        python = None
        if os.path.exists(os.path.join(SDK, "done.stamp")):
            pytree = os.path.join(work, "trees", "python")
            os.makedirs(pytree)
            subprocess.run(["cp", "-a", os.path.join(SDK, "usr"), pytree],
                           check=True)
            python = desc("python", pytree, label="3.15.3",
                          summary="The Python programming language",
                          licence="PSF-2.0", source="https://www.python.org/")
        first = [desc("hello", v1, summary="Says hello, from /usr/bin"),
                 desc("base", base), desc("needy", needy,
                                          depends=["base", "hello"]),
                 desc("clash", clash), desc("squat", squat),
                 desc("foreign", foreign, arch="aarch64"),
                 desc("tampered", tampered),
                 {"id": "evil", "version": 1, "label": "1", "arch": "x86_64",
                  "summary": "a way out of /usr", "licence": "MIT",
                  "package": evil, "size": 20},
                 desc("ladder", ladder)] + [
                 {"id": n, "version": 1, "label": "1", "arch": "x86_64",
                  "summary": "a link through a link", "licence": "MIT",
                  "package": a, "size": 0} for n, a in (("sly", sly),
                                                         ("sly2", sly2))]
        if python:
            first.append(python)
        made1 = catalogue(work, key, "first", first)
        second = [dict(p) for p in first]
        second[0] = desc("hello", v2, version=2, label="2.0",
                         summary="Says hello, from /usr/bin")
        made2 = catalogue(work, key, "second", second)
        forged = catalogue(work, other, "forged",
                           [desc("hello", v2, version=9, label="9.0")])
        tname = [n for n in made1 if n.startswith("tampered-")][0]
        good = made1[tname]
        made1[tname] = good[:-9] + bytes([good[-9] ^ 1]) + good[-8:]
        check("mkpkg.py makes the same archive from the same tree twice",
              catalogue(work, key, "again", [desc("hello", v1)])
              ["hello-1.0-1-x86_64.tpkg"] == made1["hello-1.0-1-x86_64.tpkg"])
        # A release gives every package its number as the version
        numbered = catalogue(work, key, "numbered",
                             [desc("hello", v1), desc("base", base)],
                             version=95)
        listed = numbered.get("packages.txt", b"").decode()
        check("given a release's number, mkpkg.py makes it every "
              "package's version",
              sorted(numbered) == ["base-1.0-95-x86_64.tpkg",
                                   "hello-1.0-95-x86_64.tpkg",
                                   "packages.txt"] and
              re.findall(r"^version (\d+)$", listed, re.M) == ["95", "95"]
              and numbered["hello-1.0-95-x86_64.tpkg"] ==
              made1["hello-1.0-1-x86_64.tpkg"])
        with tarfile.open(fileobj=io.BytesIO(made1["hello-1.0-1-x86_64.tpkg"]),
                          mode="r:gz") as t:
            names = sorted(m.name for m in t)
        check("its archive is the tree, directories and link included",
              names == ["usr", "usr/bin", "usr/bin/hellopkg", "usr/bin/hi",
                        "usr/share", "usr/share/hello",
                        "usr/share/hello/greeting.txt",
                        "usr/share/hello/old.txt"])

        serve(made1, "/pkgs/")
        serve(forged, "/forged/")
        port, stop = start_http_server()
        img = make_disk(work, pub, port, bool(python))
        q = Qemu(KERNEL, INITRD, img, sata=True, append=TEXT_MODE,
                 ram_mib=2048, serial=os.path.join(work, "s.log"))
        try:
            q.wait_serial(PROMPT, timeout=120)
            q.command("logout", ["an ordinary user again",
                                 "you are not admin"], timeout=20)

            # the network comes up as the system starts: until the address
            # is had, the catalogue cannot be either
            end = time.time() + 90
            out = pkg(q, "search")
            while "cannot be had" in out and time.time() < end:
                time.sleep(2)
                out = pkg(q, "search")
            check("pkg search reads the catalogue, checked against the key "
                  "in /update.key",
                  "(checked against the key in /update.key)" in out and
                  code_of(out) == 0)
            check("and lists what it offers, with version and summary",
                  re.search(r"hello\s+1\.0\s+Says hello, from /usr/bin", out)
                  and re.search(r"needy\s+1\.0\s+the package needy", out))
            check("but not what is made for another machine",
                  "foreign" not in out)
            out = pkg(q, "search python")
            check("pkg search WORD lists only what matches",
                  "hello" not in out and
                  (("Python programming language" in out) if python
                   else "no package matches python" in out))

            out = pkg(q, "install hello")
            check("an ordinary user's pkg install is refused, and says how "
                  "to ask",
                  "needs an administrator" in out and
                  "sudo pkg install hello" in out and code_of(out) == 1)
            out = run_prog(q, "hellopkg")
            check("and nothing was installed", "there is no program" in out)

            out = pkg(q, "install hello", sudo=True)
            check("sudo pkg install hello fetches, unpacks and installs it",
                  "fetching hello 1.0" in out and
                  "unpacking hello: 3 files" in out and
                  "hello 1.0 is installed" in out and code_of(out) == 0)
            # hello64 ends with code 7, which says it ran to its end
            out = run_prog(q, "hellopkg")
            check("its program runs by its bare name, from /usr/bin",
                  HELLO in out and "ending politely" in out and
                  code_of(out, "hellopkg") == 7)
            out = run_prog(q, "hi")
            check("and through the link beside it",
                  HELLO in out and code_of(out, "hi") == 7)
            out = q.command("cat /usr/share/hello/greeting.txt",
                            "hello, the", timeout=20, line=True)
            check("its files are where it put them", "hello, the first" in out)
            out = pkg(q, "list")
            check("pkg list names it",
                  re.search(r"hello\s+1\.0\s+Says hello", out))
            out = q.to_prompt("run pkg files hello", "/usr/")
            check("pkg files lists what it put down",
                  all(p in out for p in ["/usr/bin/hellopkg", "/usr/bin/hi",
                                         "/usr/share/hello/greeting.txt",
                                         "/usr/share/hello/old.txt"]))
            out = pkg(q, "install hello", sudo=True)
            check("installing it again says it is there already",
                  "hello 1.0 is installed already" in out and
                  "fetching" not in out)

            out = pkg(q, "install needy", sudo=True)
            check("a package that needs another brings it first",
                  "base 1.0 is installed" in out and
                  "needy 1.0 is installed" in out and
                  out.find("base 1.0 is installed") <
                  out.find("needy 1.0 is installed") and
                  "fetching hello" not in out and code_of(out) == 0)

            out = pkg(q, "install evil", sudo=True)
            check("an archive with a way out of /usr is refused whole",
                  "has an entry it may not have" in out and
                  "nothing of evil was installed" in out and
                  code_of(out) == 1)
            out = pkg(q, "install ladder", sudo=True)
            got = q.command("cat /usr/share/ladder/up/z.txt", "up the",
                            timeout=20, line=True)
            check("a link that goes up inside /usr is put down, and leads "
                  "where it says", "ladder 1.0 is installed" in out and
                  code_of(out) == 0 and "up the ladder" in got)
            out = pkg(q, "install sly", sudo=True)
            check("one that goes up from under a link on the disk is "
                  "refused whole",
                  "the link /usr/share/ladder/up/w goes up from "
                  "/usr/share/ladder/up, which is a link" in out and
                  "nothing of sly was installed" in out and code_of(out) == 1)
            out = pkg(q, "install sly2", sudo=True)
            check("and so is one under a link its own archive puts down "
                  "first",
                  "the link /usr/share/sly2/q/w goes up from "
                  "/usr/share/sly2/q, which is a link" in out and
                  "nothing of sly2 was installed" in out and code_of(out) == 1)
            out = pkg(q, "install clash", sudo=True)
            check("so is one with a file another package owns",
                  "/usr/share/hello/greeting.txt belongs to the package hello"
                  in out and code_of(out) == 1)
            out = pkg(q, "install squat", sudo=True)
            check("and one with a file no package put there",
                  "/usr/local/mine.txt is there already and no package put "
                  "it there" in out and code_of(out) == 1)
            out = pkg(q, "install tampered", sudo=True)
            check("a package that is not the bytes the catalogue names is "
                  "refused",
                  "what came is not the package the signed list names" in out
                  and code_of(out) == 1)
            out = pkg(q, "install foreign", sudo=True)
            check("and one made for another machine",
                  "foreign is made for aarch64, and this is x86_64" in out
                  and code_of(out) == 1)
            forged_url = "http://10.0.2.2:%d/forged/" % port
            out = pkg(q, "--from %s install hello" % forged_url, sudo=True)
            check("a catalogue signed by another key is not believed",
                  "is not signed by ThreadOS" in out and
                  "fetching" not in out and code_of(out) == 1)
            out = q.command("cat /usr/share/hello/greeting.txt",
                            "hello, the", timeout=20, line=True)
            check("and after all of them hello is as it was",
                  "hello, the first" in out)

            serve(made2, "/pkgs/")
            out = pkg(q, "update")
            check("a newer catalogue: pkg update counts what can be upgraded",
                  "1 can be upgraded: hello" in out)
            out = pkg(q, "upgrade", sudo=True)
            check("sudo pkg upgrade puts the new version down",
                  "hello 2.0 replaces 1.0" in out and code_of(out) == 0)
            out = q.command("cat /usr/share/hello/greeting.txt",
                            "hello, the", timeout=20, line=True)
            check("with its files", "hello, the second" in out)
            out = q.command("cat /usr/share/hello/old.txt",
                            ["only in the first", PROMPT], timeout=20)
            check("and without the one the new version no longer has",
                  "only in the first" not in out)
            out = pkg(q, "update")
            check("after which nothing is older",
                  "everything installed is up to date" in out)

            out = pkg(q, "remove hello", sudo=True)
            check("pkg remove refuses what another package needs",
                  "hello is needed by needy - remove that first" in out and
                  code_of(out) == 1)
            out = pkg(q, "remove needy hello", sudo=True)
            check("and takes them off in the order given",
                  "needy 1.0 is removed (1 files)" in out and
                  "hello 2.0 is removed (4 files)" in out and
                  code_of(out) == 0)
            out = run_prog(q, "hellopkg")
            check("after which its program is gone",
                  "there is no program" in out)

            if python:
                out = pkg(q, "install python", sudo=True, timeout=1200)
                check("sudo pkg install python installs the interpreter",
                      "python 3.15.3 is installed" in out and
                      code_of(out) == 0)
                line = "-c print(__import__('sys').executable,sum(range(10**6)))"
                out = run_prog(q, "python3 " + line, timeout=300)
                want = subprocess.run(
                    [HOST_PY, "-I", "-c",
                     "print('/usr/bin/python3',sum(range(10**6)))"],
                    capture_output=True, text=True).stdout.strip()
                check("python3 then runs by its name and finds itself in "
                      "/usr/bin (%r)" % want,
                      want in out and code_of(out, "python3") == 0 and
                      "Could not find" not in out)
            q.command("sync", PROMPT, timeout=120)
        finally:
            q.close()
            stop()

        disk = Ext2Image(img)
        check("off the disk: nothing of the refused packages, nothing "
              "outside /usr",
              not any(disk.exists(p) for p in [
                  "/etc/evil", "/usr/share/evil", "/usr/share/clash",
                  "/usr/z/w", "/usr/y", "/usr/share/sly2", "/etc/sly",
                  "/etc/sly2",
                  "/usr/share/tamp", "/usr/share/foreign"]))
        check("the file no package put there is as it was",
              disk.read("/usr/local/mine.txt") == MINE)
        check("the removed packages are gone, directories and records",
              not any(disk.exists(p) for p in [
                  "/usr/share/hello", "/usr/share/needy",
                  "/usr/bin/hellopkg", "/usr/bin/hi",
                  "/var/lib/pkg/hello", "/var/lib/pkg/needy"]))
        kept = {p: disk.stat(p) or {} for p in [
            "/usr/share/base/base.txt", "/usr/share/base",
            "/var/lib/pkg/base"]}
        check("what a package put down is the system's, not the account's "
              "that ran sudo (%s)" % {p: m.get("uid") for p, m in kept.items()},
              all(m.get("uid") == 0 for m in kept.values()) and
              disk.read("/usr/share/base/base.txt") == b"base\n")
        check("and each file has the time it had in the package",
              kept["/usr/share/base/base.txt"].get("mtime") ==
              int(os.stat(os.path.join(base, "usr/share/base/base.txt"))
                  .st_mtime))
        if python:
            got = os.path.join(work, "got")
            os.mkdir(got)
            disk.debugfs("rdump /usr %s" % got)
            want = walk(os.path.join(SDK, "usr"))
            have = walk(os.path.join(got, "usr"))
            # What the other packages left installed: base, and ladder
            # with its link and the directory it climbs to.
            for p in ("local", "local/mine.txt", "share", "share/base",
                      "share/base/base.txt", "share/ladder",
                      "share/ladder/up", "z", "z/z.txt"):
                have.pop(p, None)
            diff = sorted(set(want) ^ set(have)) + \
                sorted(p for p in want if p in have and want[p] != have[p])
            check("/usr is make python's tree, file for file and byte for "
                  "byte (%d entries; differ: %s)" % (len(want), diff[:5]),
                  want and not diff)
            sdk = os.path.join(SDK, "usr")
            owned = {p: disk.stat(p) or {} for p in [
                "/usr/bin/python3.15", "/usr/lib/python3.15/os.py",
                "/usr/lib/python3.15", "/usr/lib/python3.15/encodings",
                "/var/lib/pkg/python"]}
            check("what it put down is the system's, not the account's that "
                  "ran sudo (%s)" % {p: m.get("uid") for p, m in owned.items()},
                  all(m.get("uid") == 0 for m in owned.values()))
            check("with the bits the archive gives: the program runs, the "
                  "library is read",
                  owned["/usr/bin/python3.15"].get("mode", 0) & 0o777 == 0o755
                  and owned["/usr/lib/python3.15/os.py"].get("mode", 0)
                  & 0o777 == 0o644)
            check("and each file the time it had, which Python holds its "
                  "bytecode against",
                  owned["/usr/lib/python3.15/os.py"].get("mtime") ==
                  int(os.stat(os.path.join(sdk, "lib/python3.15/os.py"))
                      .st_mtime))
            rec = disk.read("/var/lib/pkg/python") or b""
            check("and its record names each of its files and links",
                  rec.startswith(b"ThreadOS installed package 1\n") and
                  sum(1 for k in want.values() if k[0] != "d") ==
                  sum(1 for l in rec.split(b"\n") if l[:2] in (b"f ", b"l ")))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
