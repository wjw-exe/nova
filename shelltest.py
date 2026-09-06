#!/usr/bin/env python3
"""Type a shell command into NovaOS and read back the terminal with OCR.

Usage:
    python3 tools/shelltest.py "help"
    python3 tools/shelltest.py "ping 10.0.2.2" --wait 8
"""
import os
import shutil
import signal
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
PID = os.getpid()
IMG = "/tmp/st_%d.img" % PID
LOG = "/tmp/st_%d.log" % PID
MON = "/tmp/stm_%d.sock" % PID
SHOT = "/tmp/st_%d.ppm" % PID

# 终端文字网格：起点 (27, 110)，行高 18，字宽 8
GRID_X, GRID_Y, LINE_H = 27, 110, 18

KEYMAP = {
    # QEMU monitor key names (see "sendkey --help"): the space bar is
    # "spc", not "space"
    " ": "spc", ".": "dot", "/": "slash", "-": "minus",
    ":": "shift-semicolon", "_": "shift-minus", "=": "equal",
}


def boot():
    shutil.copy(os.path.join(HERE, "..", "build", "novaos.img"), IMG)
    return subprocess.Popen(
        ["qemu-system-i386", "-drive", "file=%s,format=raw" % IMG,
         "-m", "256", "-serial", "file:" + LOG, "-display", "none",
         "-net", "nic,model=rtl8139", "-net", "user",
         "-monitor", "unix:%s,server,nowait" % MON],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def mon(sockpath, cmd, wait=0.30):
    try:
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.settimeout(5)
        s.connect(sockpath)
        s.sendall((cmd + "\n").encode())
        time.sleep(wait)
        try:
            s.recv(65536)
        except Exception:
            pass
        s.close()
    except Exception:
        pass


def shot(path):
    mon(MON, "screendump " + path, 1.4)


def load_ppm(path):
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


def parse_font(name="font_regular"):
    import re
    src = open(os.path.join(HERE, "..", "kernel", "font_data.c")).read()
    m = re.search(r"const uint8_t %s\[256\]\[16\] = \{(.*?)\};" % name, src, re.S)
    vals = [int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1))]
    return [vals[i * 16:(i + 1) * 16] for i in range(256)]


def read_terminal(path, rows=24, cols=95):
    W, H, px = load_ppm(path)
    reg = parse_font("font_regular")
    bold = parse_font("font_bold")

    def lum(x, y):
        i = (y * W + x) * 3
        return (px[i] + px[i + 1] + px[i + 2]) // 3 if i + 2 < len(px) else 0

    lines = []
    for k in range(rows):
        y0 = GRID_Y + k * LINE_H
        if y0 + 16 > H:
            break
        out, good, tot = [], 0, 0
        for cx in range(cols):
            x = GRID_X + cx * 8
            if x + 8 > W:
                break
            bits, anyp = [], False
            for r in range(16):
                v = 0
                for c in range(8):
                    if lum(x + c, y0 + r) > 110:
                        v |= (0x80 >> c)
                        anyp = True
                bits.append(v)
            if not anyp:
                out.append(" ")
                continue
            best, bc = 10 ** 9, None
            for tab in (reg, bold):
                for code in range(32, 127):
                    s = 0
                    g = tab[code]
                    for r in range(16):
                        s += bin(bits[r] ^ g[r]).count("1")
                    if s < best:
                        best, bc = s, code
            if bc is not None and chr(bc) != " ":
                tot += 1
            if best <= 10:
                out.append(chr(bc))
                if chr(bc) != " ":
                    good += 1
            else:
                out.append("?")
        text = "".join(out).rstrip()
        conf = (good / tot) if tot else 0.0
        lines.append((text, conf, tot))
    # drop trailing low-confidence noise
    while lines and (lines[-1][2] == 0 or lines[-1][1] < 0.5):
        lines.pop()
    return lines


def keyname(ch):
    """QEMU monitor key names.

    There is no "D" key code -- uppercase letters must be sent as an
    explicit shift combination, and the space bar is "spc".
    """
    if ch in KEYMAP:
        return KEYMAP[ch]
    if ch.isupper():
        return "shift-" + ch.lower()
    return ch


def type_text(text, delay=0.16):
    for ch in text:
        mon(MON, "sendkey " + keyname(ch), delay)
    mon(MON, "sendkey ret", 0.5)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    wait = 6.0
    if "--wait" in sys.argv:
        wait = float(sys.argv[sys.argv.index("--wait") + 1])
    cmd = args[0] if args else "help"

    proc = boot()
    try:
        time.sleep(8)                       # 等 DHCP + 桌面就绪
        # ';' separates commands run in the SAME session, so state changes
        # (install / uninstall) are visible to the following command.
        for one in cmd.split(";"):
            type_text(one)
            time.sleep(wait)
        shot(SHOT)
    finally:
        proc.send_signal(signal.SIGTERM)
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()

    print("命令: %s" % cmd)
    print("=" * 78)
    for text, conf, tot in read_terminal(SHOT):
        if text.strip():
            print("  %s" % text)

    print()
    print("=== 串口 ===")
    try:
        t = open(LOG, "rb").read().decode("utf8", "replace")
        print("\n".join("  " + l for l in t.split("\n")
                        if l.startswith(("net", "gui", "!!"))))
    except Exception:
        pass

    for f in (IMG, LOG, SHOT):
        try:
            os.unlink(f)
        except OSError:
            pass


if __name__ == "__main__":
    main()
