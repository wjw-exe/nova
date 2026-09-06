#!/usr/bin/env python3
"""Drive the file manager from the TTL console and see if folders open.

QEMU will not deliver pointer events to this guest, so the console's
mouse/click commands are the only way to reach the GUI.  The window is
opened from the Kickoff menu by name, then a folder row is double
clicked and the resulting screen is compared against where we started.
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
IMG = "/tmp/fm_%d.img" % PID
MON = "/tmp/fmq_%d.sock" % PID
TTY = "/tmp/fmt_%d.sock" % PID
A = "/tmp/fm_%d_before.ppm" % PID
B = "/tmp/fm_%d_after.ppm" % PID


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
    a = np.frombuffer(d, dtype=np.uint8, count=W * H * 3, offset=i)
    return a.reshape(H, W, 3)


class Tty:
    """Line oriented access to the TTL console."""
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.settimeout(20)
        for _ in range(200):
            if os.path.exists(path):
                break
            time.sleep(0.25)
        self.s.connect(path)

    def drain(self, sec=1.5):
        self.s.settimeout(sec)
        out = b""
        try:
            while True:
                c = self.s.recv(4096)
                if not c:
                    break
                out += c
        except Exception:
            pass
        return out.decode("utf8", "replace")

    def cmd(self, line, wait=1.0):
        self.s.sendall((line + "\r").encode())
        time.sleep(wait)
        return self.drain(1.0)


class Qmp:
    def __init__(self, path):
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
        self.s.sendall(json.dumps(m).encode())
        time.sleep(wait)
        try:
            return self.s.recv(65536).decode("utf8", "replace")
        except Exception:
            return ""

    def shot(self, path):
        self.cmd("screendump", {"filename": path}, 1.5)


import json  # noqa: E402  (used by Qmp)

for stale in (TTY, MON):
    if os.path.exists(stale):
        os.unlink(stale)

shutil.copy(os.path.join(ROOT, "build", "novaos.img"), IMG)
proc = subprocess.Popen(
    ["qemu-system-i386", "-drive", "file=%s,format=raw" % IMG, "-m", "256",
     "-display", "none", "-chardev", "socket,path=%s,server=on,wait=off,id=t0" % TTY,
     "-serial", "chardev:t0",
     "-net", "nic,model=rtl8139", "-net", "user",
     "-qmp", "unix:%s,server,nowait" % MON],
    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

try:
    tty = Tty(TTY)
    q = Qmp(MON)
    banner = tty.drain(25)
    if "nova>" not in banner:
        print("TTL console did not come up")
        sys.exit(2)
    tty.drain(3)                       # let the desktop finish booting
    time.sleep(2)

    # Open the file manager from its registry entry by name.
    print(tty.cmd("open /home", 2.5).strip()[-140:])
    time.sleep(1.5)
    q.shot(A)

    # Window is at (70,46) size 880x560, decorated:
    #   client area starts at y = 46 + 28 = 74, x = 70 + 3 = 73
    #   sidebar is 168 wide, so rows start at x = 73 + 168 = 241
    #   the list area starts 63 px below the top of the client area,
    #   and the first row spans ly 24..46 -> screen y 74+63+24 = 161
    row_y = 74 + 63 + 30              # comfortably inside the first row
    row_x = 400                       # to the right of the sidebar

    # Double click: both commands in one write, so the gap between them
    # is only as long as the console takes to echo, well inside the
    # 450 ms window the file manager uses.
    tty.s.sendall(("click 1 %d %d\rclick 1 %d %d\r" % (row_x, row_y,
                                                        row_x, row_y)).encode())
    time.sleep(1.5)
    print(tty.drain(1.0).strip()[-160:])
    time.sleep(1.5)
    q.shot(B)
finally:
    proc.send_signal(signal.SIGTERM)
    try:
        proc.wait(timeout=5)
    except Exception:
        proc.kill()

a, b = ppm(A), ppm(B)
diff = int(((a != b).any(axis=2)).sum())
print()
print("双击后画面变化: %d 像素" % diff)
if diff < 500:
    print("判定: 未响应 —— 双击没有打开文件夹")
else:
    print("判定: 有响应（需进一步确认是否真的进入了文件夹）")
