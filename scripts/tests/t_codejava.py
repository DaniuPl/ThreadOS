#!/usr/bin/env python3
"""ThreadOS test: Java in Code.

Code (user64/gcode.c) makes, runs and points into Java projects. The
system it starts on has no Java: OpenJDK comes as pkg's package
(make openjdk's tree, signed with a key of the test's own and served
from this machine, as t_pkg does). The test works through Code as a
person would, reading the screen back, and holds what it reads against
the machine's own OpenJDK 25 running the same project:

  New Project offers Java: ~/Projects/jhello with src/Main.java and
  src/Greeter.java, Main.java open, in Java's colours

  Run on the system without Java says what is missing and how to get
  it: there is no program 'java', and 'sudo pkg install openjdk'

  sudo pkg install openjdk (in the kernel's shell, behind the desktop);
  then Run compiles and runs the project from its source - Main and
  the Greeter it uses - and prints what it prints, and exit code 0

  a new file goes into the folder of the file picked in the tree, src;
  typing: Enter after '{' indents the next line, a '}' on a line of
  nothing but indent goes back out

  an exception: what Java prints is what the machine's JDK prints;
  Problems lists the frames in the project, the innermost first, with
  the exception - the project's src/Objects.java, and not the JDK's
  java/util/Objects.java whose frame is in the same trace; a click on
  one opens the file at the line

  a file Java cannot compile: what it says is what the machine's JDK
  says, and Problems points at the line with javac's message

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
from t_java import ACCEL, HOST_JDK, QUIET  # noqa: E402

BUILD = os.path.dirname(os.path.abspath(KERNEL64 or "build/x"))
SDK = os.path.join(BUILD, "jdk-sdk")
DONE = "[pkg] done, exit code"
NAME = "jhello"
RUN = "java src/Main.java"

# The template (gcode.c), as New Project writes it
MAIN_JAVA = ["// " + NAME, "", "public class Main {",
             "    public static void main(String[] args) {",
             '        System.out.println(Greeter.greet("ThreadOS"));',
             "    }", "}"]
GREETER_JAVA = ["public class Greeter {",
                "    static String greet(String who) {",
                '        return "Hello, " + who + "!";', "    }", "}"]
# What the test types: a class named like one of the JDK's own, whose
# frame comes after the JDK's java.util.Objects in the trace
OBJECTS_JAVA = ["import java.util.ArrayList;", "import java.util.List;", "",
                "public class Objects {",
                "    static int third(List<Integer> xs) {",
                "        return new ArrayList<>(xs).get(2);", "    }", "}"]
CALL = "        System.out.println(Objects.third(java.util.List.of(1, 2)));"
# The editor's and the Run window's width, in cells
CODE_COLS = (G.W0 - G.CODE_X - 8) // G.CELL
OUT_COLS = (G.W0 - G.ED_X - 20) // G.CELL
OUT_ROWS = (G.BOTTOM_H - G.HEAD_H) // G.ROW_H


def make_disk(work, pub, port):
    top = os.path.join(work, "disk")
    os.makedirs(os.path.join(top, "tmp"))
    os.chmod(os.path.join(top, "tmp"), 0o1777)
    with open(os.path.join(top, "update.key"), "w") as f:
        f.write(pub + "\n")
    with open(os.path.join(top, "pkg.url"), "w") as f:
        f.write("http://10.0.2.2:%d/pkgs\n" % port)
    # room for the JDK twice over: pkg's download, and what it unpacks
    size = int(subprocess.run(["du", "-sm", SDK], check=True,
                              capture_output=True, text=True).stdout.split()[0])
    img = os.path.join(work, "disk.img")
    subprocess.run(["truncate", "-s", "%dM" % (3 * size + 512), img],
                   check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-d", top, img], check=True)
    return img


def host_run(work, files):
    """What the machine's own JDK prints running the project, as Code's
    Run window shows it: the command, what the program printed and the
    end, a tab one space, each line as far as the window reaches"""
    proj = os.path.join(work, "host-" + NAME)
    subprocess.run(["rm", "-rf", proj], check=True)
    for rel, rows in files.items():
        path = os.path.join(proj, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write("\n".join(rows) + "\n")
    r = subprocess.run([os.path.join(HOST_JDK, "bin", "java"), "src/Main.java"],
                       cwd=proj, capture_output=True, text=True, env=QUIET,
                       timeout=300)
    lines = [RUN] + r.stdout.splitlines() + r.stderr.splitlines() + \
        ["Process finished with exit code %d" % r.returncode]
    return [ln.replace("\t", " ")[:OUT_COLS].rstrip() for ln in lines]


def finished(rows):
    return any(r.startswith("Process finished") for r in rows)


def run_rows(q, timeout=300, want=finished):
    return G.poll(lambda: G.bottom_rows(q, OUT_ROWS), want, timeout=timeout)


def shown(rows):
    """The Run window's rows down to the last one with anything in it"""
    while rows and not rows[-1]:
        rows = rows[:-1]
    return rows


def tail_of(rows, lines):
    """The window shows the end of what was printed"""
    rows = shown(rows)
    return bool(rows) and lines[-len(rows):] == rows


def problem_place(q, row, msg, place):
    """Where a row of Problems says the problem is: after the message,
    or against the right edge when the message is too long for the row
    (gcode.c, draw_bottom)"""
    top = G.BOT_Y + G.HEAD_H + row * G.TREE_ROW_H
    room = G.W0 - G.ED_X - 32 - 10 - ui_text_width(place, 11) - 12
    x = G.ED_X + 32 + min(ui_text_width(msg, G.UI_PX), room) + 10
    return q.find_ui(G.CX + x - 4, G.CX + G.W0 - 2,
                     G.CY + ui_font_baseline_in(G.UI_PX, top, G.TREE_ROW_H),
                     px=11, fg=G.DIM)


def problem_msg(q, row):
    top = G.BOT_Y + G.HEAD_H + row * G.TREE_ROW_H
    return G.ui_text(q, G.ED_X + 32, top, G.TREE_ROW_H, 300)


def problems_title(q, want):
    return G.poll(lambda: G.ui_text(q, G.ED_X + 12, G.BOT_Y, G.HEAD_H, 200,
                                    face="bold"),
                  lambda s: s == want)


def test(q, work):
    check("the desktop starts", q.wait_desktop())
    q.mouse_home()
    G.open_code(q)

    # New Project, from the Java template
    G.click(q, G.W0 - 20 - 2 * G.WEL_BTN_W - 10 + G.WEL_BTN_W // 2,
            (G.WEL_HEAD_H - G.WEL_BTN_H) // 2 + G.WEL_BTN_H // 2)
    time.sleep(1)
    q.type_line(NAME, enter=False)
    G.click(q, 60, G.TPL_TOP + 5 * G.TPL_ROW_H + G.TPL_ROW_H // 2)
    time.sleep(0.5)
    q.sendkey("ret")
    name = G.poll(lambda: G.ui_text(q, 42, 0, G.BAR_H, 200, face="bold"),
                  lambda s: s == NAME)
    want = ["src", "Greeter.java", "Main.java", "README.md"]
    files = G.poll(lambda: G.tree(q), lambda t: t == want)
    check("New Project makes a Java project: '%s', its sources in src (%s)"
          % (name, files), name == NAME and files == want)
    want = [r[:CODE_COLS].rstrip() for r in MAIN_JAVA]
    rows = G.poll(lambda: G.code_rows(q, 0, len(MAIN_JAVA)),
                  lambda r: r == want)
    check("src/Main.java is open with the template's text (%s)" % rows[:4],
          rows == want)
    shot = q.screen_raw()
    kw = G.ink_of(q, 2, 0, 6, shot)            # public
    st = G.ink_of(q, 4, 42, 48, shot)          # Thread(OS)
    com = G.ink_of(q, 0, 0, 9, shot)           # // jhello
    plain = G.ink_of(q, 2, 13, 17, shot)       # Main
    check("in Java's colours: a keyword, a string, a comment (%s %s %s %s)"
          % (kw, st, com, plain),
          G.same(kw, G.KEYWORD) and G.same(st, G.STRING) and
          G.same(com, G.COMMENT) and
          not any(G.same(plain, c) for c in (G.KEYWORD, G.STRING, G.COMMENT)))

    # Run, with no Java on the system yet
    G.click(q, G.W0 - G.RUN_R + G.BTN // 2, G.BAR_H // 2)
    out = run_rows(q, timeout=30)
    want = [RUN, "There is no program 'java'",
            "Java comes as a package - in Terminal:",
            "sudo pkg install openjdk", "Process finished with exit code 127"]
    said = G.status(q)
    check("Run without Java says what is missing and how to get it "
          "(%s; '%s')" % (out, said),
          out[:5] == want and "Java is not installed" in said)

    # sudo pkg install openjdk, in the kernel's shell behind the desktop
    q.click_desktop()
    end = time.time() + 90
    got = q.command("run pkg search openjdk", DONE, timeout=60, line=True)
    while "cannot be had" in got and time.time() < end:
        time.sleep(2)
        got = q.command("run pkg search openjdk", DONE, timeout=60, line=True)
    got = q.sudo("run pkg install openjdk", DONE, timeout=1800, line=True)
    check("sudo pkg install openjdk installs it",
          "openjdk 25.0.5.1 is installed" in got)
    q.mouse_goto(G.CX + G.W0 // 2, G.CY + 10)
    q.mouse_click()                            # Code again
    G.away(q)

    files = {"src/Main.java": MAIN_JAVA, "src/Greeter.java": GREETER_JAVA}
    want = host_run(work, files)
    q.sendkey("ctrl-r")
    out = run_rows(q, want=lambda r: finished(r) and
                   any(x.startswith("Hello") for x in r))
    check("then Run compiles and runs the project from its source, as the "
          "machine's JDK does (%s; %s)" % (out, want),
          want[1:] == ["Hello, ThreadOS!", "Process finished with exit code 0"]
          and shown(out) == want)

    # A class of the project's own, named like one of the JDK's, typed
    # in: Main.java is the file picked, so it goes into src
    G.click(q, G.STRIPE_W + G.SIDE_W - G.PLUS_R + 11, G.BAR_H + G.HEAD_H // 2)
    time.sleep(0.5)
    q.type_line("Objects.java", enter=True)
    want = ["src", "Greeter.java", "Main.java", "Objects.java", "README.md"]
    files = G.poll(lambda: G.tree(q), lambda t: t == want)
    check("a new file goes into the picked file's folder, src (%s)" % files,
          files == want)
    for line in ("import java.util.ArrayList;", "import java.util.List;", "",
                 "public class Objects {",
                 "static int third(List<Integer> xs) {",
                 "return new ArrayList<>(xs).get(2);", "}"):
        q.type_line(line, enter=True)
    q.type_line("}", enter=False)
    rows = G.poll(lambda: G.code_rows(q, 0, len(OBJECTS_JAVA)),
                  lambda r: r == OBJECTS_JAVA)
    check("Enter after '{' indents the next line, and a '}' goes back out "
          "(%s)" % rows, rows == OBJECTS_JAVA)
    q.sendkey("ctrl-s")

    # Main calls it with a list one short
    q.sendkey("ctrl-o")
    time.sleep(0.5)
    q.type_line("Main.java", enter=True)
    G.poll(lambda: G.code_row(q, 0), lambda r: r == "// " + NAME)
    q.sendkey("ctrl-home")
    for _ in range(4):
        q.sendkey("down")
    q.sendkey("end")
    q.sendkey("ret")
    q.type_line(CALL.strip(), enter=False)
    row = G.poll(lambda: G.code_row(q, 5), lambda r: r == CALL[:CODE_COLS])
    at = G.poll(lambda: G.status_right(q), lambda s: s.startswith("6:"))
    main = MAIN_JAVA[:5] + [CALL] + MAIN_JAVA[5:]
    files = {"src/Main.java": main, "src/Greeter.java": GREETER_JAVA,
             "src/Objects.java": OBJECTS_JAVA}
    want = host_run(work, files)
    q.sendkey("ctrl-r")
    out = run_rows(q, want=lambda r: finished(r) and
                   "Process finished with exit code 0" not in r)
    check("an exception: Java prints what the machine's JDK prints, and "
          "ends with code 1 ('%s', '%s'; %s; %s)" % (row, at, out, want),
          row == CALL[:CODE_COLS] and
          want[-1] == "Process finished with exit code 1" and
          " at java.base/java.util.Objects.checkIndex(Objects.java:365)"
          [:OUT_COLS] in want and tail_of(out, want))

    G.click(q, *G.stripe_bottom(2))
    title = problems_title(q, "Problems: 2")
    exc = "java.lang.IndexOutOfBoundsException: Index 2 out of bounds " \
          "for length 2"
    first = problem_place(q, 0, exc, "src/Objects.java:6")
    second = problem_place(q, 1, exc, "src/Main.java:6")
    msg = problem_msg(q, 0)
    check("Problems lists the project's frames, the innermost first, with "
          "the exception, and not the JDK's Objects.java ('%s': '%s', '%s'; "
          "'%s')" % (title, first, second, msg),
          title == "Problems: 2" and first == "src/Objects.java:6" and
          second == "src/Main.java:6" and
          msg.startswith("java.lang.IndexOutOfBoundsException"))
    G.click(q, G.ED_X + 60, G.BOT_Y + G.HEAD_H + G.TREE_ROW_H // 2)
    at = G.poll(lambda: G.status_right(q), lambda s: s.startswith("6:"))
    row = G.poll(lambda: G.code_row(q, 5), lambda r: r == OBJECTS_JAVA[5])
    check("a click on it opens src/Objects.java at line 6 ('%s', '%s')"
          % (at, row), at.startswith("6:") and row == OBJECTS_JAVA[5])

    # A line without its ';'
    q.sendkey("ctrl-o")
    time.sleep(0.5)
    q.type_line("Main.java", enter=True)
    G.poll(lambda: G.code_row(q, 0), lambda r: r == "// " + NAME)
    q.sendkey("ctrl-home")
    for _ in range(4):
        q.sendkey("down")
    q.sendkey("end")
    q.sendkey("backspace")
    broken = list(main)
    broken[4] = broken[4][:-1]
    files["src/Main.java"] = broken
    want = host_run(work, files)
    q.sendkey("ctrl-r")
    out = run_rows(q, want=lambda r: finished(r) and
                   "Process finished with exit code 0" not in r and
                   not any("IndexOutOfBounds" in x for x in r))
    check("a file Java cannot compile: it says what the machine's JDK says "
          "(%s; %s)" % (out, want),
          "src/Main.java:5: error: ';' expected" in want and
          want[-1] == "Process finished with exit code 1" and
          tail_of(out, want))
    G.click(q, *G.stripe_bottom(2))
    title = problems_title(q, "Problems: 1")
    place = problem_place(q, 0, "error: ';' expected", "src/Main.java:5")
    msg = problem_msg(q, 0)
    check("and Problems points at the line with javac's message "
          "('%s': '%s', '%s')" % (title, place, msg),
          title == "Problems: 1" and place == "src/Main.java:5" and
          msg == "error: ';' expected")
    G.click(q, G.ED_X + 60, G.BOT_Y + G.HEAD_H + G.TREE_ROW_H // 2)
    at = G.poll(lambda: G.status_right(q), lambda s: s.startswith("5:"))
    check("a click on it takes the caret to line 5 ('%s')" % at,
          at.startswith("5:"))


def main():
    print("--- Java in Code ---")
    if not os.path.exists(os.path.join(SDK, "done.stamp")):
        print("SKIPPED: no " + SDK + " - make openjdk")
        return summary()
    if not HOST_JDK:
        print("SKIPPED: no OpenJDK 25 on this machine to compare with")
        return summary()
    work = tempfile.mkdtemp()
    try:
        key, pub = make_key(work, "threados")
        jtree = os.path.join(work, "trees", "openjdk")
        os.makedirs(jtree)
        subprocess.run(["cp", "-a", os.path.join(SDK, "usr"), jtree],
                       check=True)
        made = catalogue(work, key, "cat", [{
            "id": "openjdk", "version": 1, "label": "25.0.5.1",
            "arch": "x86_64", "summary": "The Java Development Kit",
            "licence": "GPL-2.0-only WITH Classpath-exception-2.0",
            "source": "https://openjdk.org/", "tree": jtree}])
        serve(made, "/pkgs/")
        port, stop = start_http_server()
        img = make_disk(work, pub, port)
        q = Qemu(KERNEL, INITRD, img, sata=True, ram_mib=2048, cpus=2,
                 cpu_model="max", accel=ACCEL,
                 serial=os.path.join(work, "s.log"))
        try:
            test(q, work)
        finally:
            q.close()
            stop()
    finally:
        subprocess.run(["rm", "-rf", work])
    return summary()


if __name__ == "__main__":
    sys.exit(main())
