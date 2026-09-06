#!/usr/bin/env python3
"""Drive NovaSheets through the TTL console and check it really works.

Opens the app, types numbers into A1..A3, puts a formula in A4, and
confirms the computed value appears on screen.
"""
import os, shutil, signal, socket, subprocess, sys, time
import numpy as np
import json

HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.join(HERE, "..")
PID = os.getpid()
IMG = "/tmp/sh_%d.img" % PID; MON = "/tmp/shq_%d.sock" % PID; TTY = "/tmp/sht_%d.sock" % PID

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
    d = open(path, "rb").read(); i = 0; vals = []
    while len(vals) < 4:
        while d[i] in b" \t\r\n": i += 1
        if d[i:i+1] == b"#":
            while d[i:i+1] != b"\n": i += 1
            continue
        st = i
        while d[i] not in b" \t\r\n": i += 1
        vals.append(d[st:i])
    i += 1
    W, H = int(vals[1]), int(vals[2])
    return np.frombuffer(d, dtype=np.uint8, count=W*H*3, offset=i).reshape(H, W, 3)

def find_cjk(path, needle):
    """中文/混排交给 verify_text.py，它认识 CJK 字库。
    返回 (是否找到, 坐标(x,y) 或 None)。"""
    r = subprocess.run([sys.executable, os.path.join(HERE, "verify_text.py"), path, needle],
                       capture_output=True, text=True, timeout=300)
    ok = "FOUND" in r.stdout
    import re as _re
    m = _re.search(r"at \((\d+),\s*(\d+)\)", r.stdout)
    pos = (int(m.group(1)), int(m.group(2))) if m else None
    return ok, pos

def find(path, needle, x0=0, x1=1024, y0=0, y1=768):
    """纯 ASCII 用内核 ASCII 字库做模板比对。

    Numbers are right aligned in their cell and the last glyph rows are
    clipped by the cell border, so only the top ROWS rows of the bitmap
    are compared.  That is still plenty to tell digits apart.
    """
    if any(ord(c) > 127 for c in needle):
        return find_cjk(path, needle)
    ROWS = 11
    pat = np.concatenate([G[ord(c)][:ROWS] for c in needle], axis=1).astype(bool)
    a = ppm(path)[y0:y1, x0:x1].mean(axis=2) > 150
    ph, pw = pat.shape; H, W = a.shape
    if H < ph or W < pw: return False, 999
    win = np.lib.stride_tricks.sliding_window_view(a, (ph, pw))
    d = int((win ^ pat).sum(axis=(2, 3)).min())
    return d <= pat.size * 0.06, d

class Tty:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); self.s.settimeout(20)
        for _ in range(200):
            if os.path.exists(path): break
            time.sleep(0.25)
        self.s.connect(path)
    def drain(self, sec=1.2):
        self.s.settimeout(sec); out = b""
        try:
            while True:
                c = self.s.recv(8192)
                if not c: break
                out += c
        except Exception: pass
        return out.decode("utf8", "replace")
    def send(self, line, wait=1.2):
        self.s.sendall((line + "\r").encode()); time.sleep(wait); return self.drain(1.0)
    def click(self, x, y, wait=1.0):
        return self.send("click 1 %d %d" % (x, y), wait)

class Qmp:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); self.s.settimeout(10)
        for _ in range(200):
            if os.path.exists(path): break
            time.sleep(0.25)
        self.s.connect(path); self.s.recv(4096); self.cmd("qmp_capabilities")
    def cmd(self, name, args=None, wait=0.35):
        m = {"execute": name}
        if args: m["arguments"] = args
        self.s.sendall(json.dumps(m).encode()); time.sleep(wait)
        try: return self.s.recv(65536).decode("utf8", "replace")
        except Exception: return ""
    def key(self, name, wait=0.6):
        self.cmd("human-monitor-command", {"command-line": "sendkey " + name}, wait)
    def shot(self, path):
        self.cmd("human-monitor-command", {"command-line": "sendkey shift"}, 0.5)
        self.cmd("screendump", {"filename": path}, 1.5)

for stale in (TTY, MON):
    if os.path.exists(stale): os.unlink(stale)
shutil.copy(os.path.join(ROOT, "build", "novaos.img"), IMG)
proc = subprocess.Popen(["qemu-system-i386", "-drive", "file=%s,format=raw" % IMG, "-m", "256",
    "-display", "none", "-chardev", "socket,path=%s,server=on,wait=off,id=t0" % TTY,
    "-serial", "chardev:t0", "-net", "nic,model=rtl8139", "-net", "user",
    "-qmp", "unix:%s,server,nowait" % MON],
    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

results = []
try:
    tty = Tty(TTY); q = Qmp(MON)
    if "nova>" not in tty.drain(25):
        print("TTL 控制台未就绪"); sys.exit(2)
    tty.drain(3); time.sleep(2)

    # 用 nsh 的 sheets 命令启动，比点菜单/图标稳定
    tty.send("sheets", 4.0)
    s_menu = "/tmp/sh_%d_app.ppm" % PID
    q.shot(s_menu)
    found, pos = find(s_menu, "NovaSheets")
    results.append(("sheets 命令打开窗口（标题含 NovaSheets）", found))
    print("窗口标题: %s" % found)

    # 单元格 A1 中心 (211,204)，点选后输入 12
    tty.click(211, 204, 0.8)
    for ch in "12":
        q.key(ch, 0.35)
    q.key("ret", 1.0)
    s_a1 = "/tmp/sh_%d_a1.ppm" % PID
    q.shot(s_a1)
    ok_a1, _ = find(s_a1, "12", x0=167, x1=256, y0=194, y1=214)
    results.append(("A1 输入 12 并显示在网格", ok_a1))
    print("A1 显示 12: %s" % ok_a1)

    # A2 输入 30
    tty.click(211, 224, 0.8)
    for ch in "30":
        q.key(ch, 0.35)
    q.key("ret", 1.0)
    # A3 输入 =A1+A2 应为 42
    tty.click(211, 244, 0.8)
    # '=' 需要 shift 组合；直接发字符
    q.key("equal", 0.4)
    for ch in "a1+a2":
        q.key(ch, 0.3)
    q.key("ret", 1.2)
    s_f = "/tmp/sh_%d_f.ppm" % PID
    q.shot(s_f)
    ok_42, _ = find(s_f, "42", x0=167, x1=256, y0=234, y1=254)
    results.append(("A3 公式 =A1+A2 求得 42", ok_42))
    print("公式结果 42: %s" % ok_42)
finally:
    proc.send_signal(signal.SIGTERM)
    try: proc.wait(timeout=5)
    except Exception: proc.kill()
for n, ok in results:
    print("  %-32s %s" % (n, "通过" if ok else "失败"))
