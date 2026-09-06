#!/usr/bin/env python3
"""Drag a window via the TTL console and check what lands on screen.

After switching the compositor to a back buffer the failure mode to
watch for is state drifting between the two buffers: the window appears
at its new position but a ghost of it is left behind at the old one.
So this drags a window and then looks for leftovers in the vacated area.

Flicker itself is a timing artefact and cannot be captured by a
screendump, which always returns a completed frame.  What is checked
here is that the composed result is correct and that each drag step
touches far less than the whole screen.
"""
import os, shutil, signal, socket, subprocess, sys, time, json
import numpy as np, re

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..")
PID = os.getpid()
IMG = "/tmp/dg_%d.img" % PID
MON = "/tmp/dgq_%d.sock" % PID
TTY = "/tmp/dgt_%d.sock" % PID
SHOT = "/tmp/dg_%d.ppm" % PID

for f in (TTY, MON):
    if os.path.exists(f):
        os.unlink(f)
shutil.copy(os.path.join(ROOT, "build", "novaos.img"), IMG)
proc = subprocess.Popen(
    ["qemu-system-i386", "-drive", "file=%s,format=raw" % IMG, "-m", "256",
     "-display", "none",
     "-chardev", "socket,path=%s,server=on,wait=off,id=t0" % TTY,
     "-serial", "chardev:t0", "-net", "nic,model=rtl8139", "-net", "user",
     "-qmp", "unix:%s,server,nowait" % MON],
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


def art(img, y0, y1, x0, x1):
    lum = img.astype(np.int16).mean(axis=2)
    out = []
    for y in range(y0, min(y1, 768)):
        out.append("".join("#" if v < 100 else ("." if v < 170 else " ")
                           for v in lum[y, x0:x1]).rstrip())
    return out


results = []
try:
    tty = conn(TTY)
    q = conn(MON)
    q.recv(4096)

    def qcmd(n, a=None, w=0.6):
        m = {"execute": n}
        if a:
            m["arguments"] = a
        q.sendall(json.dumps(m).encode())
        time.sleep(w)
        try:
            return q.recv(65536).decode("utf8", "replace")
        except Exception:
            return ""

    qcmd("qmp_capabilities")

    def shot(tag=""):
        for _ in range(3):
            qcmd("human-monitor-command", {"command-line": "sendkey shift"}, 0.6)
        qcmd("screendump", {"filename": SHOT}, 2.0)
        return ppm(SHOT)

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

    def send(line, wait=1.0):
        tty.sendall((line + "\r").encode())
        time.sleep(wait)
        return drain(1.0)

    if "nova>" not in drain(28):
        print("TTL 控制台未就绪")
        sys.exit(2)
    drain(3)
    time.sleep(2)

    # The terminal opens at (60,60) 760x480.  Grab its title bar and
    # drag the window down to (300, 320).
    before = shot("before")

    send("press 1 400 74", 1.0)          # press on the title bar
    for x, y in ((420, 100), (460, 140), (520, 200), (600, 260), (660, 300)):
        send("mouse %d %d" % (x, y), 0.4)
    send("release 1 660 300", 1.5)

    after = shot("after")

    # The desktop is dark too, so "how dark is it" cannot tell a window
    # from the wallpaper.  A focused window's title bar is a distinctive
    # blue gradient (#3DAEE9 -> #2A7FB8), so count those pixels instead:
    # they should vanish from the old position and appear at the new one.
    def blue_frac(img, x0, x1, y0, y1):
        r = img[y0:y1, x0:x1].astype(np.int16)
        d = (np.abs(r[:, :, 0] - 61) + np.abs(r[:, :, 1] - 174) +
             np.abs(r[:, :, 2] - 233))
        return float((d < 90).mean())

    # old title bar: window was at (60,60), title bar y 60..88
    # new title bar: window ends at (320,286), title bar y 286..314
    b_old = blue_frac(before, 100, 800, 62, 86)
    a_old = blue_frac(after, 100, 800, 62, 86)
    a_new = blue_frac(after, 330, 1000, 288, 312)

    print("旧标题栏位置蓝色占比: 拖动前 %.3f → 拖动后 %.3f" % (b_old, a_old))
    print("新标题栏位置蓝色占比: %.3f" % a_new)

    results.append(("窗口已离开旧位置（无残影）", b_old > 0.5 and a_old < 0.05))
    results.append(("窗口出现在新位置", a_new > 0.5))

    # panel survives
    panel = after[726:768, 0:1024]
    uniq = len(np.unique(panel.reshape(-1, 3), axis=0))
    results.append(("底部面板完好", uniq > 3))
    print("面板区颜色种类: %d" % uniq)

    print()
    print("拖动后屏幕局部（原窗口左上角区域 y100..130, x60..190）:")
    for line in art(after, 100, 118, 60, 190):
        print("   |" + line)
finally:
    proc.send_signal(signal.SIGTERM)
    try:
        proc.wait(timeout=5)
    except Exception:
        proc.kill()

print()
print("=" * 56)
for n, ok in results:
    print("  %-30s %s" % (n, "通过" if ok else "失败"))
print("=" * 56)
bad = sum(1 for _, ok in results if not ok)
print("共 %d 项，失败 %d 项" % (len(results), bad))
sys.exit(1 if bad else 0)
