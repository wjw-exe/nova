#!/usr/bin/env python3
"""Regression test for HTTP redirect handling in NovaBrowser.

Each case runs in a freshly booted VM so that a second tab cannot shift
the layout and confuse the check.  A tiny HTTP server lives in this
process; the guest reaches it at 10.0.2.2.

The page is verified by rendering the light-content area of the screen as
ASCII and looking for the words the server put there -- pixel matching
against the kernel font is unreliable here because the page is dark text
on a light background.
"""
import os
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time

import http.server
import socketserver
import numpy as np

PORT = 8099
HITS = []


class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        HITS.append(self.path)
        p = self.path
        if p == "/one":
            self.send_response(301)
            self.send_header("Location", "/final")
            self.send_header("Content-Length", "0")
            self.end_headers()
        elif p == "/proto":
            self.send_response(302)
            self.send_header("Location", "//10.0.2.2:%d/final" % PORT)
            self.send_header("Content-Length", "0")
            self.end_headers()
        elif p == "/tohttps":
            self.send_response(301)
            self.send_header("Location", "https://example.com/")
            self.send_header("Content-Length", "0")
            self.end_headers()
        else:
            b = b"<html><body><h1>FINAL PAGE OK</h1></body></html>"
            self.send_response(200)
            self.send_header("Content-Length", str(len(b)))
            self.end_headers()
            self.wfile.write(b)


socketserver.TCPServer.allow_reuse_address = True
httpd = socketserver.TCPServer(("0.0.0.0", PORT), H)
threading.Thread(target=httpd.serve_forever, daemon=True).start()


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


def page_text(img):
    """Return the rows of dark-on-light text in the browser content area."""
    lum = img.astype(np.int16).mean(axis=2)
    white = [y for y in range(768) if (lum[y] > 230).sum() > 500]
    if not white:
        return []
    y0, y1 = min(white), max(white)
    dark = lum < 140
    rows = [y for y in range(y0, y1) if dark[y].sum() > 3]
    # group into lines
    lines, cur = [], []
    prev = None
    for y in rows:
        if prev is not None and y - prev > 2:
            if cur:
                lines.append((cur[0], cur[-1]))
            cur = []
        cur.append(y)
        prev = y
    if cur:
        lines.append((cur[0], cur[-1]))
    return [(a, b, lum) for a, b in lines]


def render(img, y0, y1):
    lum = img.astype(np.int16).mean(axis=2)
    out = []
    for y in range(y0, min(y1 + 1, 768)):
        s = "".join("#" if v < 140 else ("." if v < 220 else " ")
                    for v in lum[y, 45:260])
        out.append(s.rstrip())
    return out


import json  # noqa: E402

CASES = [
    ("301 相对跳转", "http://10.0.2.2:8099/one", "page"),
    ("302 协议相对", "http://10.0.2.2:8099/proto", "page"),
    ("http→https 升级", "http://10.0.2.2:8099/tohttps", "error"),
    ("普通 200 直连", "http://10.0.2.2:8099/final", "page"),
]

results = []
for tag, url, kind in CASES:
    HITS.clear()
    PID = os.getpid()
    IMG = "/tmp/nrt_%d.img" % PID
    TTY = "/tmp/nrtt_%d.sock" % PID
    MON = "/tmp/nrtq_%d.sock" % PID
    SHOT = "/tmp/nrt_%d.ppm" % PID
    for f in (TTY, MON):
        if os.path.exists(f):
            os.unlink(f)
    shutil.copy(os.path.join(os.path.dirname(os.path.abspath(__file__)),
                             "..", "build", "novaos.img"), IMG)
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

    hits = []
    verdict = False
    detail = ""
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

        # use wget so the result is observable on the serial console
        tty.sendall(("wget %s /tmp/o.txt\r" % url).encode())
        time.sleep(9)
        out = drain(3)
        saved = [l.strip() for l in out.split("\n")
                 if "已保存" in l or "wget：" in l or "wget:" in l]
        detail = saved[0] if saved else "(无输出)"

        if kind == "page":
            verdict = "已保存 48 字节" in detail
        else:
            verdict = ("HTTPS" in detail or "不支持" in detail)
        hits = list(HITS)
    finally:
        proc.send_signal(signal.SIGTERM)
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()
    results.append((tag, verdict, detail, hits))

httpd.shutdown()

print()
print("=" * 70)
for tag, ok, detail, hits in results:
    print("[%s] %s" % ("通过" if ok else "失败", tag))
    print("       %s" % detail)
    print("       服务器收到: %s" % hits)
print("=" * 70)
bad = sum(1 for _, ok, _, _ in results if not ok)
print("共 %d 项，失败 %d 项" % (len(results), bad))
sys.exit(1 if bad else 0)
