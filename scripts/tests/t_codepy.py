#!/usr/bin/env python3
"""ThreadOS test: Python in Code.

Code (user64/gcode.c) writes, runs and points at Python programs the
way it does JavaScript ones. The system it starts on has no Python: it
comes as pkg's package (scripts/mkpkg.py makes it here from make
python's tree, signed with a key of the test's own and served from
this machine, as t_pkg does). The test works through Code as a person
would, reading the screen back:

  New Project offers Python: ~/Projects/pyhello with main.py, open, in
  Python's colours - a keyword, a string, a comment

  Run on the system without Python says what is missing and how to get
  it: there is no program 'python3', and 'sudo pkg install python'

  sudo pkg install python (in the kernel's shell, behind the desktop);
  then Run prints what main.py prints, and exit code 0

  typing: a line ending in ':' indents the next one, a line that
  leaves a block (return) brings the next one back out

  an exception: Problems lists each frame of the traceback that is in
  the project, the innermost first, with the exception as the message;
  frames in the standard library's json/decoder.py are not taken for
  the project's own decoder.py; a click on one takes the caret to it

  output shows while the program runs: Code runs Python unbuffered, so
  a line printed before a long sleep is in the Run window at once

Run on its own or through scripts/run_tests.py.
"""

import os
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403,E402
from ptest import check, summary, start_http_server  # noqa: E402
import t_gcode as G          # noqa: E402
from t_pkg import make_key, catalogue, serve  # noqa: E402

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
SDK = os.path.join(BUILD, "python-sdk")
DONE = "[pkg] done, exit code"
STOP_R = G.ide("STOP_R")
PROJ = "/home/admin/Projects/pyhello"

MAIN_PY = ["# pyhello", "", "", "def greet(name):",
           '    return f"Hello, {name}!"', "", "", "def main():",
           '    print(greet("ThreadOS"))', "", "",
           'if __name__ == "__main__":', "    main()"]


def make_disk(work, pub, port):
    top = os.path.join(work, "disk")
    os.makedirs(os.path.join(top, "tmp"))
    os.chmod(os.path.join(top, "tmp"), 0o1777)
    with open(os.path.join(top, "update.key"), "w") as f:
        f.write(pub + "\n")
    with open(os.path.join(top, "pkg.url"), "w") as f:
        f.write("http://10.0.2.2:%d/pkgs\n" % port)
    img = os.path.join(work, "disk.img")
    subprocess.run(["truncate", "-s", "320M", img], check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-d", top, img], check=True)
    return img


def finished(rows):
    return any(r.startswith("Process finished") for r in rows)


def run_rows(q, n=8, timeout=120, want=finished):
    return G.poll(lambda: G.bottom_rows(q, n), want, timeout=timeout)


def configure(q, cmd):
    G.click(q, G.W0 - G.RUN_R - 8 - G.CFG_W // 2, G.BAR_H // 2)
    time.sleep(0.5)
    for _ in range(40):
        q.sendkey("backspace")
    q.type_line(cmd, enter=True)
    time.sleep(0.5)


def new_file(q, name):
    G.click(q, G.STRIPE_W + G.SIDE_W - G.PLUS_R + 11, G.BAR_H + G.HEAD_H // 2)
    time.sleep(0.5)
    q.type_line(name, enter=True)
    time.sleep(1)


def problem_at(q, row, place):
    """The place a row of Problems names, where Code puts it when the
    message is too long for the row: against the right edge"""
    top = G.BOT_Y + G.HEAD_H + row * G.TREE_ROW_H
    x = G.W0 - 12 - ui_text_width(place, 11)
    return q.find_ui(G.CX + x - 4, G.CX + G.W0 - 2,
                     G.CY + ui_font_baseline_in(G.UI_PX, top, G.TREE_ROW_H),
                     px=11, fg=G.DIM)


def problem_msg(q, row):
    top = G.BOT_Y + G.HEAD_H + row * G.TREE_ROW_H
    return G.ui_text(q, G.ED_X + 32, top, G.TREE_ROW_H, 200)


def test(q):
    check("the desktop starts", q.wait_desktop())
    q.mouse_home()
    G.open_code(q)

    # New Project, from the Python template
    G.click(q, G.W0 - 20 - 2 * G.WEL_BTN_W - 10 + G.WEL_BTN_W // 2,
            (G.WEL_HEAD_H - G.WEL_BTN_H) // 2 + G.WEL_BTN_H // 2)
    time.sleep(1)
    q.type_line("pyhello", enter=False)
    G.click(q, 60, G.TPL_TOP + 2 * G.TPL_ROW_H + G.TPL_ROW_H // 2)
    time.sleep(0.5)
    q.sendkey("ret")
    name = G.poll(lambda: G.ui_text(q, 42, 0, G.BAR_H, 200, face="bold"),
                  lambda s: s == "pyhello")
    files = G.poll(lambda: G.tree(q), lambda t: t == ["main.py", "README.md"])
    check("New Project makes a Python project: '%s', with %s"
          % (name, files),
          name == "pyhello" and files == ["main.py", "README.md"])
    rows = G.poll(lambda: G.code_rows(q, 0, 13), lambda r: r == MAIN_PY)
    check("main.py is open with the template's text (%s)" % rows[:5],
          rows == MAIN_PY)
    shot = q.screen_raw()
    kw = G.ink_of(q, 3, 0, 3, shot)            # def
    st = G.ink_of(q, 4, 13, 19, shot)          # Hello,
    com = G.ink_of(q, 0, 0, 9, shot)           # # pyhello
    plain = G.ink_of(q, 3, 10, 14, shot)       # name
    check("in Python's colours: a keyword, a string, a comment (%s %s %s %s)"
          % (kw, st, com, plain),
          G.same(kw, G.KEYWORD) and G.same(st, G.STRING) and
          G.same(com, G.COMMENT) and
          not any(G.same(plain, c) for c in (G.KEYWORD, G.STRING, G.COMMENT)))

    # Run, with no Python on the system yet
    G.click(q, G.W0 - G.RUN_R + G.BTN // 2, G.BAR_H // 2)
    out = run_rows(q, timeout=30)
    want = ["python3 main.py", "There is no program 'python3'",
            "Python comes as a package - in Terminal:",
            "sudo pkg install python", "Process finished with exit code 127"]
    said = G.status(q)
    check("Run without Python says what is missing and how to get it "
          "(%s; '%s')" % (out, said),
          out[:5] == want and "Python is not installed" in said)

    # sudo pkg install python, in the kernel's shell behind the desktop
    q.click_desktop()
    end = time.time() + 90
    got = q.command("run pkg search python", DONE, timeout=60, line=True)
    while "cannot be had" in got and time.time() < end:
        time.sleep(2)
        got = q.command("run pkg search python", DONE, timeout=60, line=True)
    got = q.sudo("run pkg install python", DONE, timeout=1200, line=True)
    check("sudo pkg install python installs it",
          "python 3.15.3 is installed" in got)
    q.mouse_goto(G.CX + G.W0 // 2, G.CY + 10)
    q.mouse_click()                            # Code again
    G.away(q)

    q.sendkey("ctrl-r")
    out = run_rows(q, timeout=180,
                   want=lambda r: finished(r) and "Hello, ThreadOS!" in r)
    check("then Run runs main.py: what it prints, and exit code 0 (%s)" % out,
          out[:3] == ["python3 main.py", "Hello, ThreadOS!",
                      "Process finished with exit code 0"])

    # A module of the project's own, named like one of the standard
    # library's files, typed in
    new_file(q, "decoder.py")
    q.type_line("import json", enter=True)
    q.sendkey("ret")
    q.type_line("def parse(s):", enter=True)
    q.type_line("return json.loads(s)", enter=True)
    q.type_line("VERSION = 1", enter=False)
    want = ["import json", "", "def parse(s):", "    return json.loads(s)",
            "VERSION = 1"]
    rows = G.poll(lambda: G.code_rows(q, 0, 5), lambda r: r == want)
    check("a line ending in ':' indents the next, and one that returns "
          "brings the next back out (%s)" % rows, rows == want)
    q.sendkey("ctrl-s")

    # main.py calls it with what json cannot read
    q.sendkey("ctrl-o")
    time.sleep(0.5)
    q.type_line("main", enter=True)
    G.poll(lambda: G.code_row(q, 0), lambda r: r == "# pyhello")
    q.sendkey("ctrl-end")
    q.sendkey("ret")
    q.sendkey("backspace")                     # out of the if
    q.type_line("import decoder", enter=True)
    q.type_line("decoder.parse(chr(123))", enter=False)
    at = G.poll(lambda: G.status_right(q), lambda s: s.startswith("15:24"))
    q.sendkey("ctrl-r")
    out = run_rows(q, n=8, timeout=120,
                   want=lambda r: finished(r) and
                   "Process finished with exit code 0" not in r)
    # the window follows the end of what was printed, a long traceback
    # scrolling its start away
    check("an exception: the traceback's end, and exit code 1 (%s; '%s')"
          % (out, at),
          at.startswith("15:24") and
          any(r.startswith("json.decoder.JSONDecodeError: Expecting "
                           "property name") for r in out) and
          any(r.startswith('  File "/usr/lib/python3.15/json/decoder.py"')
              for r in out) and
          "Process finished with exit code 1" in out)

    G.click(q, *G.stripe_bottom(2))
    title = G.poll(lambda: G.ui_text(q, G.ED_X + 12, G.BOT_Y, G.HEAD_H, 200,
                                     face="bold"),
                   lambda s: s.startswith("Problems"))
    first, second = problem_at(q, 0, "decoder.py:4"), \
        problem_at(q, 1, "main.py:15")
    msg = problem_msg(q, 0)
    check("Problems lists the project's frames, the innermost first, and "
          "none of json's own ('%s': '%s', '%s'; '%s')"
          % (title, first, second, msg),
          title == "Problems: 2" and first == "decoder.py:4" and
          second == "main.py:15" and "JSONDecodeError" in msg)
    G.click(q, G.ED_X + 60, G.BOT_Y + G.HEAD_H + G.TREE_ROW_H // 2)
    at = G.poll(lambda: G.status_right(q), lambda s: s.startswith("4:"))
    row = G.poll(lambda: G.code_row(q, 3),
                 lambda r: r == "    return json.loads(s)")
    check("a click on it takes the caret to decoder.py, line 4 ('%s', '%s')"
          % (at, row),
          at.startswith("4:") and row == "    return json.loads(s)")

    # A program that prints and then works on
    new_file(q, "slow.py")
    q.type_line("import time", enter=True)
    q.type_line('print("started")', enter=True)
    q.type_line("time.sleep(600)", enter=False)
    q.sendkey("ctrl-s")
    configure(q, "python3 slow.py")
    q.sendkey("ctrl-r")
    out = run_rows(q, timeout=60,
                   want=lambda r: r[0] == "python3 slow.py" and
                   ("started" in r or finished(r)))
    check("what a program prints shows while it runs (%s)" % out,
          out[:2] == ["python3 slow.py", "started"] and not finished(out))
    G.click(q, G.W0 - STOP_R + G.BTN // 2, G.BAR_H // 2)
    out = run_rows(q, timeout=30)
    check("and Stop ends it (%s)" % out, finished(out) and "started" in out)
    configure(q, "python3 main.py")


def main():
    print("--- Python in Code ---")
    if not os.path.exists(os.path.join(SDK, "done.stamp")):
        print("SKIPPED: no " + SDK + " - make python")
        return summary()
    work = tempfile.mkdtemp()
    try:
        key, pub = make_key(work, "threados")
        pytree = os.path.join(work, "trees", "python")
        os.makedirs(pytree)
        subprocess.run(["cp", "-a", os.path.join(SDK, "usr"), pytree],
                       check=True)
        made = catalogue(work, key, "cat", [{
            "id": "python", "version": 1, "label": "3.15.3",
            "arch": "x86_64", "summary": "The Python programming language",
            "licence": "PSF-2.0", "source": "https://www.python.org/",
            "tree": pytree}])
        serve(made, "/pkgs/")
        port, stop = start_http_server()
        img = make_disk(work, pub, port)
        q = Qemu(KERNEL, INITRD, img, sata=True, ram_mib=2048,
                 serial=os.path.join(work, "s.log"))
        try:
            test(q)
        finally:
            q.close()
            stop()
    finally:
        subprocess.run(["rm", "-rf", work])
    return summary()


if __name__ == "__main__":
    sys.exit(main())
