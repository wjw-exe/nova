#!/usr/bin/env python3
"""Network end-to-end test.

Boots NovaOS with the RTL8139 NIC and QEMU user-mode networking, waits
for DHCP, then types shell commands into the terminal and screenshots the
result.  Each step reports whether the screen changed in the terminal
area, which is how we know the command produced output.
"""
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.abspath(__file__))
IMG = "/tmp/nettest_%d.img" % os.getpid()
LOG = "/tmp/nettest_%d.log" % os.getpid()
MON = "/tmp/netmon_%d.sock" % os.getpid()

shutil.copy(os.path.join(ROOT, "..", "build", "novaos.img"), IMG)

proc = subprocess.Popen(
    ["qemu-system-i386", "-drive", "file=%s,format=raw" % IMG,
     "-m", "256", "-serial", "file:" + LOG, "-display", "none",
     "-net", "nic,model=rtl8139", "-net", "user",
     "-monitor", "unix:%s,server,nowait" % MON],
    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def mon(cmd, wait=0.35):
    try:
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.settimeout(4)
        s.connect(MON)
        s.sendall((cmd + "\n").encode())
        time.sleep(wait)
        try:
            s.recv(65536)
        except Exception:
            pass
        s.close()
    except Exception:
        pass


def shot(name):
    path = "/tmp/net_%s_%d.ppm" % (name, os.getpid())
    mon("screendump " + path, 1.3)
    return path


def load(path):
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
    return int(vals[1]), int(vals[2]), d[i:]


def diffbox(a, b, x0, y0, x1, y1):
    """Count changed pixels inside a box."""
    W, H, pa = load(a)
    _, _, pb = load(b)
    n = min(len(pa), len(pb))
    cnt = 0
    for y in range(max(0, y0), min(y1, H)):
        for x in range(max(0, x0), min(x1, W)):
            i = (y * W + x) * 3
            if i + 2 < n and (pa[i] != pb[i] or pa[i + 1] != pb[i + 1]
                              or pa[i + 2] != pb[i + 2]):
                cnt += 1
    return cnt


def type_cmd(text, wait=2.5):
    """Type a command and press Enter."""
    for ch in text:
        key = "space" if ch == " " else ("dot" if ch == "." else
              ("slash" if ch == "/" else ("minus" if ch == "-" else
              ("colon" if ch == ":" else ch))))
        mon("sendkey " + key, 0.12)
    mon("sendkey ret", wait)


# 终端窗口大致位置（左上角 60,60，尺寸 760x480）
BOX = (60, 100, 800, 500)

try:
    time.sleep(7)                       # 等 DHCP 完成
    shot("dhcp")

    steps = [
        ("ifconfig", 2.0),
        ("ping 10.0.2.2", 6.0),
    ]
    results = []
    prev = shot("s0")
    for cmd, wait in steps:
        type_cmd(cmd, wait)
        cur = shot("s%d" % len(results))
        changed = diffbox(prev, cur, *BOX)
        results.append((cmd, changed))
        prev = cur
finally:
    proc.send_signal(signal.SIGTERM)
    try:
        proc.wait(timeout=5)
    except Exception:
        proc.kill()

print("=" * 60)
print("网络功能实测")
print("=" * 60)
for cmd, changed in results:
    verdict = "有输出" if changed > 200 else ("少量变化" if changed > 20 else "无反应")
    print("  %-18s 终端区域变化 %5d 像素  -> %s" % (cmd, changed, verdict))

print()
print("=== 串口网络日志 ===")
try:
    t = open(LOG, "rb").read().decode("utf8", "replace")
    for l in t.split("\n"):
        if l.startswith(("net", "boot", "gui")):
            print("  " + l)
except Exception as e:
    print(" ", e)

for f in (IMG, LOG):
    try:
        os.unlink(f)
    except OSError:
        pass
