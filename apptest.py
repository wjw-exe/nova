#!/usr/bin/env python3
"""Launch an installed .napp from the Kickoff menu and read its window.

The menu geometry is derived from wm.c:
    menu_h = 30*n + 54,  menu_x = 4,
    menu_y = screen_h - PANEL_H(42) - menu_h - 2
    item i is at y = menu_y + 40 + i*30, height 30

Usage:
    python3 tools/apptest.py 15          # launch app index 15
    python3 tools/apptest.py 15 20 30    # then click at (20,30) in that window
"""
import importlib.util
import os
import shutil
import signal
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
PID = os.getpid()
IMG = "/tmp/at_%d.img" % PID
LOG = "/tmp/at_%d.log" % PID
MON = "/tmp/atm_%d.sock" % PID
SHOT = "/tmp/at_%d.ppm" % PID

PANEL_H = 42
SCREEN_H = 768

spec = importlib.util.spec_from_file_location("st", os.path.join(HERE, "shelltest.py"))
st = importlib.util.module_from_spec(spec)
spec.loader.exec_module(st)


def mon(cmd, wait=0.35):
    return st.mon(MON, cmd, wait)


def open_menu():
    """Ctrl+Esc toggles the Kickoff menu (see wm_handle_key)."""
    mon("sendkey ctrl-alt-delete", 0.1) if False else None
    # QEMU has no "super" key by default; ctrl+esc is the documented alias
    mon("sendkey ctrl", 0.0)          # placeholder, replaced below
    s = None
    try:
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.settimeout(5)
        s.connect(MON)
        s.sendall(b"sendkey ctrl-esc\n")
        time.sleep(0.8)
        try:
            s.recv(65536)
        except Exception:
            pass
    except Exception:
        pass
    finally:
        if s:
            s.close()


def main():
    idx = int(sys.argv[1]) if len(sys.argv) > 1 else 15
    clicks = []
    if len(sys.argv) > 3:
        clicks.append((int(sys.argv[2]), int(sys.argv[3])))

    shutil.copy(os.path.join(HERE, "..", "build", "novaos.img"), IMG)
    proc = subprocess.Popen(
        ["qemu-system-i386", "-drive", "file=%s,format=raw" % IMG,
         "-m", "256", "-serial", "file:" + LOG, "-display", "none",
         "-net", "nic,model=rtl8139", "-net", "user",
         "-monitor", "unix:%s,server,nowait" % MON],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        time.sleep(8)

        open_menu()
        time.sleep(1.0)

        # figure out where item 'idx' is
        menu_h = 30 * 20 + 54                    # 15 built in + 5 packages
        maxh = SCREEN_H - PANEL_H - 16
        if menu_h > maxh:
            menu_h = maxh
        menu_y = SCREEN_H - PANEL_H - menu_h - 2
        item_y = menu_y + 40 + idx * 30 + 15
        item_x = 4 + 130

        # move the mouse there and click
        mon("mouse_move %d %d" % (item_x, item_y), 0.5)
        mon("mouse_button 1", 0.4)
        mon("mouse_button 0", 0.6)
        time.sleep(2.0)

        for (cx, cy) in clicks:
            mon("mouse_move %d %d" % (cx, cy), 0.4)
            mon("mouse_button 1", 0.3)
            mon("mouse_button 0", 0.5)
            time.sleep(1.5)

        mon("screendump " + SHOT, 1.5)
        time.sleep(0.8)
    finally:
        proc.send_signal(signal.SIGTERM)
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()

    print("launching menu item %d at (%d, %d)" % (idx, item_x, item_y))
    print("=" * 74)
    for text, conf, tot in st.read_terminal(SHOT, rows=26, cols=100):
        if text.strip():
            print("  %s" % text)

    print()
    print("=== serial ===")
    try:
        t = open(LOG, "rb").read().decode("utf8", "replace")
        print("\n".join("  " + l for l in t.split("\n")
                        if l.startswith(("app:", "net:", "gui:", "!!"))))
    except Exception:
        pass

    for f in (IMG, LOG):
        try:
            os.unlink(f)
        except OSError:
            pass


if __name__ == "__main__":
    main()
