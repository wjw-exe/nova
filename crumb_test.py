#!/usr/bin/env python3
"""Does clicking a breadcrumb step actually navigate?

Go to /home/Documents, click the "home" crumb, and check that the
listing changes to /home's contents.  /home holds notes.txt and
start.html; Documents holds only todo.txt, so the two are easy to tell
apart.
"""
import os
import shutil
import signal
import socket
import subprocess
import sys
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..")
PID = os.getpid()
IMG = "/tmp/cb_%d.img" % PID
MON = "/tmp/cbq_%d.sock" % PID
TTY = "/tmp/cbt_%d.sock" % PID
A = "/tmp/cb_%d_in.ppm" % PID
B = "/tmp/cb_%d_out.ppm" % PID


def glyphs():
    import re
    src = open(os.path.join(ROOT, "kernel", "font_data.c")).read()
    m = re.search(r"font_regular\[\d+\]\[16\] = \{(.*?)\n\};", src, re.S)
    vals = [int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1))]
    out = []
    for i in range(0, len(vals) - 15, 16):
        bits = np.zeros((16, 8), dtype=np.uint8)
        for y in range(16):
            for x in range(8):
                bits[y, x] = (vals[i + y] >> (7 - x)) & 1
        out.append(bits)
    return out


G = glyphs()


def ppm(path):
    d = open(path, "rb").read()
    i, vals = 0, []
    while len(vals) < 4:
        while d[i] in b" \t\r\n":
            i += 1
        if d[i:i + 1] == b"#":
            while d[i:i + 1] != b"\n":
                i += 1
            continue
        st = i
        while d[i] not in b" \t\r\n":
            i += 1
        vals.append(d[st:i])
    i += 1
    W, H = int(vals[1]), int(vals[2])
    return np.frombuffer(d, dtype=np.uint8, count=W * H * 3, offset=i).reshape(H, W, 3)


def find(path, needle, x0=241, x1=940, y0=160, y1=560):
    """Search only the file list, never the sidebar."""
    pat = np.concatenate([G[ord(c)] for c in needle], axis=1).astype(bool)
    a = ppm(path)[y0:y1, x0:x1].mean(axis=2) > 100
    ph, pw = pat.shape
    H, W = a.shape
    if H < ph or W < pw:
        return False
    win = np.lib.stride_tricks.sliding_window_view(a, (ph, pw))
    d = (win ^ pat).sum(axis=(2, 3))
    return int(d.min()) <= pat.size * 0.02


class Tty:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.settimeout(20)
        for _ in range(200):
            if os.path.exists(path):
                break
            time.sleep(0.25)
        self.s.connect(path)

    def drain(self, sec=1.2):
        self.s.settimeout(sec)
        out = b""
        try:
            while True:
                c = self.s.recv(8192)
                if not c:
                    break
                out += c
        except Exception:
            pass
        return out.decode("utf8", "replace")

    def send(self, line, wait=1.5):
        self.s.sendall((line + "\r").encode())
        time.sleep(wait)
        return self.drain(1.0)


class Qmp:
    def __init__(self, path):
        import json
        self.j = json
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.settimeout(10)
        for _ in range(200):
            if os.path.exists(path):
                break
            time.sleep(0.25)
        self.s.connect(path)
        self.s.recv(4096)
        self.cmd("qmp_capabilities")

    def cmd(self, name, args=None, wait=0.35):
        m = {"execute": name}
        if args:
            m["arguments"] = args
        self.s.sendall(self.j.dumps(m).encode())
        time.sleep(wait)
        try:
            return self.s.recv(65536).decode("utf8", "replace")
        except Exception:
            return ""

    def shot(self, path):
        # screendump hands back the last frame QEMU rendered; without
        # nudging the guest first it returns a stale picture.
        self.cmd("human-monitor-command",
                 {"command-line": "sendkey shift"}, 0.6)
        self.cmd("screendump", {"filename": path}, 1.5)


for stale in (TTY, MON):
    if os.path.exists(stale):
        os.unlink(stale)

shutil.copy(os.path.join(ROOT, "build", "novaos.img"), IMG)
proc = subprocess.Popen(
    ["qemu-system-i386", "-drive", "file=%s,format=raw" % IMG, "-m", "256",
     "-display", "none", "-chardev", "socket,path=%s,server=on,wait=off,id=t0" % TTY,
     "-serial", "chardev:t0", "-net", "nic,model=rtl8139", "-net", "user",
     "-qmp", "unix:%s,server,nowait" % MON],
    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

try:
    tty = Tty(TTY)
    q = Qmp(MON)
    if "nova>" not in tty.drain(25):
        print("TTL console did not come up")
        sys.exit(2)
    tty.drain(3)
    time.sleep(2)

    tty.send("open /home", 3.5)
    # double click row 0 -> Documents
    tty.s.sendall(b"click 1 441 172\rclick 1 441 172\r")
    time.sleep(2.5)
    tty.drain(1.5)
    q.shot(A)
    in_docs = find(A, "todo.txt")
    in_home = find(A, "notes.txt")
    print("进入 Documents: todo.txt=%s  notes.txt=%s  -> %s"
          % (in_docs, in_home, "在 Documents" if in_docs and not in_home
             else ("在 /home" if in_home and not in_docs else "不明确")))

    # click the "home" crumb
    tty.send("click 1 180 119", 2.5)
    q.shot(B)
    out_docs = find(B, "todo.txt")
    out_home = find(B, "notes.txt")
    print("点击面包屑后: todo.txt=%s  notes.txt=%s  -> %s"
          % (out_docs, out_home, "在 /home" if out_home and not out_docs
             else ("仍在 Documents" if out_docs and not out_home else "不明确")))

    ok = in_docs and not in_home and out_home and not out_docs
    print()
    print("判定: %s" % ("面包屑跳转正常" if ok else "面包屑跳转失败"))
finally:
    proc.send_signal(signal.SIGTERM)
    try:
        proc.wait(timeout=5)
    except Exception:
        proc.kill()
