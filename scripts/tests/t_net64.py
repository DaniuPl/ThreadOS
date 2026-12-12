#!/usr/bin/env python3
"""ThreadOS smoke test: the network as seen from a program in long mode.

Until now only the kernel used the network - 'ping' and 'ifconfig' are
its own commands. Here we check the path through system calls: a program
in ring 3 asks for its own address, sends a datagram to itself and
connects to a server over TCP.

We put the HTTP server up on the host and forward a port to it, so the
attempt does not depend on any network outside.

Before that the kernel's own commands: what DHCP handed over, a ping to
the gateway with a command typed ahead while it sleeps, a name looked up
through a DNS server of ours, and at the end the card's counters.
"""

import os
import re
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ptest import *          # noqa: F401,F403
from ptest import check, summary


def main():
    print("--- the network from a program's side (long mode) ---")

    if KERNEL64 is None or not os.path.exists(KERNEL64):
        print("SKIPPED: no 64-bit image (make kernel64)")
        return 0
    if shutil.which("grub-mkrescue") is None:
        print("SKIPPED: no grub-mkrescue")
        return 0
    if shutil.which("qemu-system-x86_64") is None:
        print("SKIPPED: no qemu-system-x86_64")
        return 0

    d = tempfile.mkdtemp()
    iso = tempfile.mktemp(suffix=".iso")
    slog = tempfile.mktemp(suffix=".log")
    http_port, http_stop = start_http_server()
    # Two answers for one file name: the longer first, then the shorter
    # over it - what is left must be the shorter one and nothing else
    LONG = b"the first download, which is the longer of the two\n" * 4
    SHORT = b"the second, shorter\n"
    SERVED["/long.txt"] = LONG
    SERVED["/short.txt"] = SHORT
    disk = tempfile.mktemp(suffix=".img")
    with open(disk, "wb") as fh:
        fh.truncate(DISK_SIZE)
    try:
        os.makedirs(d + "/boot/grub")
        shutil.copy(KERNEL64, d + "/boot/threados64.bin")
        mod = ""
        if INITRD64 and os.path.exists(INITRD64):
            shutil.copy(INITRD64, d + "/boot/initrd64.img")
            mod = "    module2 /boot/initrd64.img initrd64\n"
        with open(d + "/boot/grub/grub.cfg", "w") as fh:
            fh.write("set timeout=0\nset default=0\n"
                     'menuentry "ThreadOS 64" {\n'
                     "    multiboot2 /boot/threados64.bin\n" + mod + "}\n")
        made = subprocess.run(["grub-mkrescue", "-o", iso, d],
                              stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL).returncode == 0
        check("the disc with the 64-bit kernel builds", made)
        if not made:
            return summary()

        # On QEMU's user network the gateway 10.0.2.2 IS the host, so the
        # program connects to the server standing right here without any
        # forwarding - those are for traffic the other way
        q = Qemu(KERNEL, INITRD, cdrom=iso, serial=slog, disk=disk,
                 sata=True, qemu="qemu-system-x86_64")
        try:
            q.wait_serial("thread64>", timeout=60)
            q.wait_serial("[net] DHCP", timeout=40)

            # --- The kernel's own view of the network -----------------
            # What DHCP handed over has to be what slirp gives: the
            # address, the gateway and the name server are slirp's
            # fixed ones, and the card is the one QEMU was given
            ifc = q.command("ifconfig", "RX ", timeout=25, line=True)
            check("ifconfig names the card that answered",
                  "eth0  RTL8139, MAC" in ifc)
            check("ifconfig shows the address, the gateway and the DNS "
                  "server from DHCP",
                  "IP 10.0.2.15" in ifc and "gateway 10.0.2.2" in ifc
                  and "DNS 10.0.2.3" in ifc)

            # 'ping' sleeps in the shell's thread for seconds; a command
            # typed meanwhile is to wait in the keyboard's queue and run
            # right after it, not vanish
            seen = len(q.serial())
            q.type_line("ping 10.0.2.2")
            q.type_line("dns 10.0.2.3")
            pong = q.wait_serial_line("DNS server set to", timeout=40)[seen:]
            m = re.search(r"sent (\d+), received (\d+)", pong)
            check("ping: every echo came back from the gateway"
                  + (f" ({m.group(2)}/{m.group(1)})" if m else ""),
                  m is not None and int(m.group(1)) >= 3
                  and m.group(1) == m.group(2)
                  and pong.count("40 B from 10.0.2.2: seq=") == int(m.group(1)))
            check("a command typed while ping ran is not lost, and runs "
                  "after it",
                  "DNS server set to 10.0.2.3" in pong
                  and pong.index("--- statistics")
                  < pong.index("DNS server set to"))

            # A name, asked of a server of ours on the host - the answer
            # is ours, so it cannot have come from anywhere else
            dns_stop, dns_ok = start_dns_server()
            if not dns_ok:
                print("SKIPPED (DNS): " + DNS_HINT)
            else:
                try:
                    q.command("dns 10.0.2.2", "DNS server set", timeout=20)
                    ns = q.command("run nslookup threados.test",
                                   "exit code", timeout=40)
                    check("nslookup resolves a name through the DNS server "
                          "it was given",
                          "threados.test has the address 10.0.2.2" in ns)
                finally:
                    dns_stop()

            out = q.command(f"run unet64 10.0.2.2 {http_port}",
                            "[unet64] done, exit code", timeout=60,
                            line=True)

            m = re.search(r"my address (\d+\.\d+\.\d+\.\d+), "
                          r"gateway (\d+\.\d+\.\d+\.\d+)", out)
            check("the program asks the kernel for its DHCP address"
                  + (f" ({m.group(1)})" if m else ""),
                  m is not None)

            # The loopback does not go out on the wire, so this attempt
            # checks the stack itself, not the network around it
            m = re.search(r"the datagram came back to me \((\d+) B\) "
                          r"from (\d+\.\d+\.\d+\.\d+)", out)
            check("a datagram sent to itself comes back the same"
                  + (f" ({m.group(1)} B)" if m else ""),
                  m is not None and int(m.group(1)) > 0)

            m = re.search(r"the server answered \((\d+) B\): (HTTP/1\.\d)",
                          out)
            check("a TCP connection from ring 3 gets the server's answer"
                  + (f" ({m.group(2)}, {m.group(1)} B)" if m else ""),
                  m is not None)

            check("the program ends with no error",
                  "[unet64] done, exit code 0" in out)
            check("no attempt reported an error",
                  "[unet64] FAILED" not in out)

            # A download over a file that is already there replaces it:
            # the file is emptied when it is opened, not just written
            # from its start (O_TRUNC, which the 64-bit side of the
            # shared programs used to drop on the way to the kernel)
            # Each download's own end: the first one's is in the log
            # when the second starts
            for name in ("long.txt", "short.txt"):
                q.command(f"run httpget 10.0.2.2 {http_port} /{name} got.txt",
                          "[httpget] done, exit code", timeout=60)
            out = q.command("run ucat64 got.txt", "[ucat64] done, exit code",
                            timeout=30)
            check("a shorter download over a longer file leaves only the "
                  "shorter one", SHORT.decode().strip() in out and
                  "the first download" not in out)

            # The card's counters: everything above went through it, so
            # both have to have moved on from the first 'ifconfig'
            def counters(text):
                m = re.search(r"RX (\d+) packets, TX (\d+) packets", text)
                return (int(m.group(1)), int(m.group(2))) if m else None
            before = counters(ifc)
            after = counters(q.command("ifconfig", "RX ", timeout=25,
                                       line=True))
            check(f"the RX/TX packet counters grow ({before} -> {after})",
                  before is not None and after is not None
                  and after[0] > before[0] and after[1] > before[1])
        finally:
            q.close()
    finally:
        http_stop()
        shutil.rmtree(d, ignore_errors=True)
        for f in (iso, slog, disk):
            if os.path.exists(f):
                os.unlink(f)

    return summary()


if __name__ == "__main__":
    sys.exit(main())
