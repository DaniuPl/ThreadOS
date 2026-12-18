#!/usr/bin/env python3
"""ThreadOS test: Java in Code.

Code (user64/gcode.c) makes, runs and points into Java projects. The
system it starts on has no Java: it comes as pkg's package, made here
from make java's tree by scripts/mkpkg.py, signed with a key of the
test's own and served from this machine, as t_pkg does. The test works
through Code as a person would, reading the screen back:

  New Project offers Java: ~/Projects/jhello with src/Main.java and
  src/Greeter.java, Main open, in Java's colours

  Run on the system without Java says what is missing and how to get
  it: there is no program 'java', and 'sudo pkg install java'

  sudo pkg install java (in the kernel's shell, behind the desktop);
  then Run - java src/Main.java, the source launcher compiling Main and
  the Greeter beside it - prints what the template prints, exit code 0

  a line calling a class not written yet: javac's error is a problem at
  src/Main.java:5 with javac's words, and java ends with code 1

  the class written, in a package (src/text/Shout.java), with a file of
  the same name in another folder and one named like a class of the
  JDK's: the exception - the same one OpenJDK prints on this machine
  running the same files - lists, in Problems, the frames that are the
  project's, the innermost first, with the exception (not the thread
  it was in) as the message; the JDK's own frames (java.base/...) are
  not taken for the project's Integer.java, and text.Shout is the
  Shout.java in text/; a click takes the caret to it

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
SDK = os.path.join(BUILD, "java-sdk")
HOST_JDK = os.environ.get("BOOT_JDK", "/usr/lib/jvm/java-25-openjdk-amd64")
DONE = "[pkg] done, exit code"
VERSION = "25.0.5.1"

MAIN_JAVA = ["// jhello", "", "public class Main {",
             "    public static void main(String[] args) {",
             '        System.out.println(Greeter.greet("ThreadOS"));',
             "    }", "}"]
CALL = 'text.Shout.number("ThreadOS");'
SHOUT = ["package text;", "", "public class Shout {",
         "public static int number(String s) {",
         "return Integer.parseInt(s);", "}", "}"]


def make_disk(work, pub, port):
    top = os.path.join(work, "disk")
    os.makedirs(os.path.join(top, "tmp"))
    os.chmod(os.path.join(top, "tmp"), 0o1777)
    with open(os.path.join(top, "update.key"), "w") as f:
        f.write(pub + "\n")
    with open(os.path.join(top, "pkg.url"), "w") as f:
        f.write("http://10.0.2.2:%d/pkgs\n" % port)
    img = os.path.join(work, "disk.img")
    subprocess.run(["truncate", "-s", "640M", img], check=True)
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096",
                    "-L", "ThreadOS", "-d", top, img], check=True)
    return img


def finished(rows):
    return any(r.startswith("Process finished") for r in rows)


def run_rows(q, n=8, timeout=120, want=finished):
    return G.poll(lambda: G.bottom_rows(q, n), want, timeout=timeout)


def new_file(q, name):
    G.click(q, G.STRIPE_W + G.SIDE_W - G.PLUS_R + 11, G.BAR_H + G.HEAD_H // 2)
    time.sleep(0.5)
    q.type_line(name, enter=True)
    time.sleep(1)


def problem_at(q, row, place, msg):
    """The place a row of Problems names: after its message, or against
    the right edge when the message is too long for the row"""
    top = G.BOT_Y + G.HEAD_H + row * G.TREE_ROW_H
    x = min(G.ED_X + 32 + ui_text_width(msg, G.UI_PX) + 10,
            G.W0 - 12 - ui_text_width(place, 11))
    return q.find_ui(G.CX + x - 4, G.CX + G.W0 - 2,
                     G.CY + ui_font_baseline_in(G.UI_PX, top, G.TREE_ROW_H),
                     px=11, fg=G.DIM)


def problem_msg(q, row):
    top = G.BOT_Y + G.HEAD_H + row * G.TREE_ROW_H
    return G.ui_text(q, G.ED_X + 32, top, G.TREE_ROW_H, 330)


def host_exception(work):
    """What OpenJDK on this machine prints running the project as it is
    at the end: the exception's line and the frames under it"""
    top = os.path.join(work, "host")
    os.makedirs(os.path.join(top, "src", "text", "old"))
    with open(os.path.join(top, "src", "Main.java"), "w") as f:
        f.write("\n".join(MAIN_JAVA[:4] + ["        " + CALL] +
                          MAIN_JAVA[4:]) + "\n")
    with open(os.path.join(top, "src", "Greeter.java"), "w") as f:
        f.write('public class Greeter {\n    static String greet(String '
                'name) {\n        return "Hello, " + name + "!";\n    }\n}\n')
    with open(os.path.join(top, "src", "text", "Shout.java"), "w") as f:
        f.write("\n".join(SHOUT) + "\n")
    for n in ("Shout.java", "Integer.java"):
        open(os.path.join(top, "src", "text", "old", n), "w").close()
    env = {k: v for k, v in os.environ.items()
           if k not in ("JAVA_TOOL_OPTIONS", "_JAVA_OPTIONS", "CLASSPATH")}
    r = subprocess.run([os.path.join(HOST_JDK, "bin", "java"),
                        "src/Main.java"], cwd=top, env=env,
                       capture_output=True, text=True, timeout=300)
    return r.returncode, [l.replace("\t", " ") for l in r.stderr.splitlines()]


def test(q, host_code, host_err):
    check("the desktop starts", q.wait_desktop())
    q.mouse_home()
    G.open_code(q)

    # New Project, from the Java template: the sixth
    G.click(q, G.W0 - 20 - 2 * G.WEL_BTN_W - 10 + G.WEL_BTN_W // 2,
            (G.WEL_HEAD_H - G.WEL_BTN_H) // 2 + G.WEL_BTN_H // 2)
    time.sleep(1)
    q.type_line("jhello", enter=False)
    G.click(q, 60, G.TPL_TOP + 5 * G.TPL_ROW_H + G.TPL_ROW_H // 2)
    time.sleep(0.5)
    q.sendkey("ret")
    name = G.poll(lambda: G.ui_text(q, 42, 0, G.BAR_H, 200, face="bold"),
                  lambda s: s == "jhello")
    want_tree = ["src", "Greeter.java", "Main.java", "README.md"]
    files = G.poll(lambda: G.tree(q), lambda t: t == want_tree)
    check("New Project makes a Java project: '%s', with %s"
          % (name, files), name == "jhello" and files == want_tree)
    # as far as the editor shows them: the println runs on past its edge
    cols = (G.W0 - G.CODE_X - 8) // G.CELL
    seen = [l[:cols].rstrip() for l in MAIN_JAVA]
    rows = G.poll(lambda: G.code_rows(q, 0, 7), lambda r: r == seen)
    check("src/Main.java is open with the template's text (%s)" % rows[:4],
          rows == seen)
    shot = q.screen_raw()
    pub = G.ink_of(q, 2, 0, 6, shot)           # public
    cls = G.ink_of(q, 2, 7, 12, shot)          # class
    st = G.ink_of(q, 4, 42, min(cols, 50), shot)   # ThreadOS
    com = G.ink_of(q, 0, 0, 9, shot)           # // jhello
    plain = G.ink_of(q, 2, 13, 17, shot)       # Main
    check("in Java's colours: keywords, a string, a comment (%s %s %s %s %s)"
          % (pub, cls, st, com, plain),
          G.same(pub, G.KEYWORD) and G.same(cls, G.KEYWORD) and
          G.same(st, G.STRING) and G.same(com, G.COMMENT) and
          not any(G.same(plain, c) for c in (G.KEYWORD, G.STRING, G.COMMENT)))

    # Run, with no Java on the system yet
    G.click(q, G.W0 - G.RUN_R + G.BTN // 2, G.BAR_H // 2)
    out = run_rows(q, timeout=30)
    want = ["java src/Main.java", "There is no program 'java'",
            "Java comes as a package - in Terminal:",
            "sudo pkg install java", "Process finished with exit code 127"]
    said = G.status(q)
    check("Run without Java says what is missing and how to get it "
          "(%s; '%s')" % (out, said),
          out[:5] == want and "Java is not installed" in said)

    # sudo pkg install java, in the kernel's shell behind the desktop
    q.click_desktop()
    end = time.time() + 90
    got = q.command("run pkg search java", DONE, timeout=60, line=True)
    while "cannot be had" in got and time.time() < end:
        time.sleep(2)
        got = q.command("run pkg search java", DONE, timeout=60, line=True)
    got = q.sudo("run pkg install java", DONE, timeout=1800, line=True)
    check("sudo pkg install java installs it",
          "java %s is installed" % VERSION in got)
    q.mouse_goto(G.CX + G.W0 // 2, G.CY + 10)
    q.mouse_click()                            # Code again
    G.away(q)

    q.sendkey("ctrl-r")
    out = run_rows(q, timeout=600,
                   want=lambda r: finished(r) and "Hello, ThreadOS!" in r)
    check("then Run compiles and runs src/Main.java and the Greeter beside "
          "it: what it prints, and exit code 0 (%s)" % out,
          out[:3] == ["java src/Main.java", "Hello, ThreadOS!",
                      "Process finished with exit code 0"])

    # A call to a class that is not written yet
    q.sendkey("ctrl-home")
    for _ in range(3):
        q.sendkey("down")
    q.sendkey("end")
    q.sendkey("ret")
    q.type_line(CALL, enter=False)
    row = G.poll(lambda: G.code_row(q, 4), lambda r: r.strip() == CALL)
    q.sendkey("ctrl-s")
    q.sendkey("ctrl-r")
    out = run_rows(q, timeout=600,
                   want=lambda r: finished(r) and "Hello, ThreadOS!" not in r)
    check("javac's error, and exit code 1 ('%s'; %s)" % (row, out),
          row.strip() == CALL and
          "src/Main.java:5: error: package text does not exist" in out and
          "error: compilation failed" in out and
          "Process finished with exit code 1" in out)
    G.click(q, *G.stripe_bottom(2))
    title = G.poll(lambda: G.ui_text(q, G.ED_X + 12, G.BOT_Y, G.HEAD_H, 200,
                                     face="bold"),
                   lambda s: s.startswith("Problems"))
    said = "error: package text does not exist"
    place = problem_at(q, 0, "src/Main.java:5", said)
    msg = problem_msg(q, 0)
    check("Problems: src/Main.java:5, with javac's words ('%s': '%s', '%s')"
          % (title, place, msg),
          title == "Problems: 1" and place == "src/Main.java:5" and
          msg == said)

    # The class, in a package; another Shout.java in another folder, and
    # an Integer.java - the name of the JDK's class the exception goes
    # through - beside it. Neither is in package text, so neither is
    # compiled: they only share names with what a trace names
    new_file(q, "text/Shout.java")
    for i, line in enumerate(SHOUT):
        q.type_line(line, enter=i < len(SHOUT) - 1)
    rows = G.poll(lambda: G.code_rows(q, 0, 7),
                  lambda r: [x.strip() for x in r] == SHOUT)
    check("src/text/Shout.java typed in (%s)" % rows,
          [x.strip() for x in rows] == SHOUT)
    q.sendkey("ctrl-s")
    new_file(q, "old/Shout.java")
    new_file(q, "old/Integer.java")
    q.sendkey("ctrl-r")
    out = run_rows(q, n=8, timeout=600,
                   want=lambda r: finished(r) and
                   "Process finished with exit code 0" not in r)
    # the exception's line as far as the window shows it
    exc = [l for l in host_err if l.startswith("Exception in thread")]
    shown = [r for r in out if r.startswith("Exception in thread")]
    check("an exception: the line OpenJDK prints on this machine (%s), the "
          "trace, and exit code %d (%s)" % (exc, host_code, out),
          host_code == 1 and len(exc) == 1 and len(shown) == 1 and
          len(shown[0]) >= 40 and exc[0].startswith(shown[0]) and
          " at text.Shout.number(Shout.java:5)" in out and
          " at Main.main(Main.java:5)" in out and
          "Process finished with exit code 1" in out)

    G.click(q, *G.stripe_bottom(2))
    title = G.poll(lambda: G.ui_text(q, G.ED_X + 12, G.BOT_Y, G.HEAD_H, 200,
                                     face="bold"),
                   lambda s: s.startswith("Problems"))
    said = exc[0].split('" ', 1)[-1] if exc else ""
    first = problem_at(q, 0, "src/text/Shout.java:5", said)
    second = problem_at(q, 1, "src/Main.java:5", said)
    msg = problem_msg(q, 0)
    check("Problems lists the project's frames, the innermost first, none "
          "of the JDK's, the exception as the message ('%s': '%s', '%s'; "
          "'%s')" % (title, first, second, msg),
          title == "Problems: 2" and first == "src/text/Shout.java:5" and
          second == "src/Main.java:5" and
          msg.startswith("java.lang.NumberFormatException"))
    G.click(q, G.ED_X + 60, G.BOT_Y + G.HEAD_H + G.TREE_ROW_H // 2)
    # the editor may scroll the line into view: Shout.java is in sight,
    # and the caret on its line 5
    at = G.poll(lambda: G.status_right(q), lambda s: s.startswith("5:"))
    rows = G.poll(lambda: [r.strip() for r in G.code_rows(q, 0, 8)],
                  lambda r: "return Integer.parseInt(s);" in r and
                  "public class Shout {" in r)
    check("a click on it takes the caret to text/Shout.java, line 5 "
          "('%s', %s)" % (at, rows),
          at.startswith("5:") and "return Integer.parseInt(s);" in rows and
          "public class Shout {" in rows)


def main():
    print("--- Java in Code ---")
    if not os.path.exists(os.path.join(SDK, "done.stamp")):
        print("SKIPPED: no " + SDK + " - make java")
        return summary()
    work = tempfile.mkdtemp()
    try:
        host_code, host_err = host_exception(work)
        key, pub = make_key(work, "threados")
        jtree = os.path.join(work, "trees", "java")
        os.makedirs(jtree)
        # cp -a keeps /usr/bin/java the link into the JDK it is
        subprocess.run(["cp", "-a", os.path.join(SDK, "usr"), jtree],
                       check=True)
        made = catalogue(work, key, "cat", [{
            "id": "java", "version": 1, "label": VERSION,
            "arch": "x86_64", "summary": "Java: OpenJDK 25",
            "licence": "GPL-2.0 WITH Classpath-exception-2.0",
            "source": "https://openjdk.org/", "tree": jtree}])
        serve(made, "/pkgs/")
        port, stop = start_http_server()
        img = make_disk(work, pub, port)
        q = Qemu(KERNEL, INITRD, img, sata=True, ram_mib=2048,
                 cpu_model="max", serial=os.path.join(work, "s.log"))
        try:
            test(q, host_code, host_err)
        finally:
            q.close()
            stop()
    finally:
        subprocess.run(["rm", "-rf", work])
    return summary()


if __name__ == "__main__":
    sys.exit(main())
