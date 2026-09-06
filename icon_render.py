#!/usr/bin/env python3
"""Render one icon as ASCII so its shape can actually be judged.

At 48 px on a busy desktop a lopsided roof or a gear tooth in the wrong
place is invisible in a screenshot.  The kernel draws the icon into a
scratch buffer and reports it over the serial line, so what is printed
is exactly what the icon code produces -- not a reimplementation.

Usage: icon_render.py [name ...]
"""
import os, shutil, signal, socket, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..")
PID = os.getpid()
IMG = "/tmp/ir_%d.img" % PID
TTY = "/tmp/irt_%d.sock" % PID

NAMES = ["terminal", "folder", "home", "browser", "editor", "calc",
         "settings", "monitor", "game", "paint", "image", "clock",
         "about", "notes", "trash", "network", "disk", "help", "music"]

# "name:size" lets the 26 px Kickoff menu icons be checked alongside the
# 48 px desktop ones.
size = 48
args = sys.argv[1:]
want = []
for a in args:
    if ":" in a:
        n, _, v = a.partition(":")
        want.append(n)
        size = int(v)
    else:
        want.append(a)
want = want or NAMES

for f in (TTY,):
    if os.path.exists(f):
        os.unlink(f)
shutil.copy(os.path.join(ROOT, "build", "novaos.img"), IMG)
proc = subprocess.Popen(
    ["qemu-system-i386", "-drive", "file=%s,format=raw" % IMG, "-m", "256",
     "-display", "none",
     "-chardev", "socket,path=%s,server=on,wait=off,id=t0" % TTY,
     "-serial", "chardev:t0", "-net", "nic,model=rtl8139", "-net", "user"],
    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def conn(path, t=25):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(t)
    for _ in range(200):
        if os.path.exists(path):
            break
        time.sleep(0.25)
    s.connect(path)
    return s


blocks = {}
try:
    tty = conn(TTY)

    def drain(sec=2.0):
        tty.settimeout(sec)
        o = b""
        try:
            while True:
                c = tty.recv(8192)
                if not c:
                    break
                o += c
        except Exception:
            pass
        return o.decode("utf8", "replace")

    drain(28)
    drain(3)
    time.sleep(2)

    for name in want:
        tty.sendall(("icons " + name + " " + str(size) + "\r").encode())
        time.sleep(2.0)
        txt = drain(1.5)
        # Take whatever follows the "ICON <name>" banner.  Rows are pure
        # ASCII art, so filtering on content would discard the blank rows
        # that give the shape its outline.
        rows = []
        seen = False
        for l in txt.split("\n"):
            if l.startswith("ICON "):
                seen = True
                continue
            if seen and l.startswith("  "):
                rows.append(l[2:])
        blocks[name] = rows
finally:
    proc.send_signal(signal.SIGTERM)
    try:
        proc.wait(timeout=5)
    except Exception:
        proc.kill()

for name, rows in blocks.items():
    print()
    print("=== %s ===" % name)
    if not rows:
        print("   (no output)")
        continue
    for r in rows:
        print("   " + r)

missing = [n for n in want if not blocks.get(n)]
if missing:
    print()
    print("no output for: %s" % ", ".join(missing))
