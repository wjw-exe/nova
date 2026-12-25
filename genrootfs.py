#!/usr/bin/env python3
"""
NovaOS -- rootfs content generator

Creates the default NovaFS tree in rootfs/:
    /home/...            user folders, notes, browser start page
    /usr/share/doc/...   the Help Centre articles
    /usr/share/...       wallpaper and sample pictures (BMP)
    /etc/...             version, motd
"""
import os
import struct
import sys
import zlib

# The tree goes into <repo>/rootfs (or the directory given on the command
# line).  The old "..", "rootfs" wrote to the *parent* of the repository, so
# mkfs.py then packed an empty ./rootfs and the image came out with no files.
ROOT = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else \
       os.path.join(os.path.dirname(os.path.abspath(__file__)), "rootfs")


def w(path, text):
    full = os.path.join(ROOT, path.lstrip("/"))
    os.makedirs(os.path.dirname(full), exist_ok=True)
    with open(full, "w", newline="\n") as f:
        f.write(text)


def bmp(width, height, pixfn, path):
    """Write a 24-bit uncompressed BMP.  pixfn(x, y) -> (r, g, b)."""
    full = os.path.join(ROOT, path.lstrip("/"))
    os.makedirs(os.path.dirname(full), exist_ok=True)
    stride = ((width * 3) + 3) & ~3
    img = bytearray()
    for y in range(height):
        row = bytearray()
        for x in range(width):
            r, g, b = pixfn(x, y)
            row += bytes((b & 0xFF, g & 0xFF, r & 0xFF))
        img += pad(row, stride)
    # BMP stores rows bottom-up
    body = bytearray()
    for y in range(height - 1, -1, -1):
        body += img[y * stride:(y + 1) * stride]

    hdr = bytearray()
    hdr += b"BM"
    hdr += struct.pack("<I", 54 + len(body))
    hdr += struct.pack("<I", 0)
    hdr += struct.pack("<I", 54)
    hdr += struct.pack("<I", 40)
    hdr += struct.pack("<i", width)
    hdr += struct.pack("<i", height)
    hdr += struct.pack("<H", 1)
    hdr += struct.pack("<H", 24)
    hdr += struct.pack("<I", 0)
    hdr += struct.pack("<I", len(body))
    hdr += struct.pack("<i", 2835)
    hdr += struct.pack("<i", 2835)
    hdr += struct.pack("<I", 0)
    hdr += struct.pack("<I", 0)
    with open(full, "wb") as f:
        f.write(bytes(hdr) + bytes(body))


def pad(data, size):
    return data + b"\x00" * (size - len(data))


# ------------------------------------------------------------------ docs
README = """NovaOS 1.0 -- README
====================

NovaOS is a small operating system written from scratch for the 32-bit
x86 PC.  It boots from a plain MBR (no UEFI), sets up a VBE linear
framebuffer and drops you into a Plasma inspired desktop.

What is inside
--------------
  bootloader   a two stage MBR loader with E820, VBE and A20 handling
  kernel       32-bit protected mode, flat segments, IDT/PIC/PIT
  drivers      PS/2 keyboard + mouse, ATA/IDE disk, PCI, RTL8139 NIC,
               CMOS real time clock
  NovaFS       a writable inode based file system held in RAM and
               synced back to the boot disk
  network      Ethernet, ARP, IPv4, ICMP, UDP, TCP, DHCP, DNS, HTTP
  desktop      compositing window manager, Breeze style theme, panel,
               Kickoff menu, task bar, system tray, wallpapers
  applications terminal (nsh), file manager, web browser, text editor,
               paint, image viewer, calculator, system monitor, clock,
               settings, help centre, minesweeper, snake

Getting started
---------------
  * The panel sits at the bottom of the screen.  The Nova button in the
    corner opens the application menu.
  * Right click the desktop for a context menu.
  * Alt+Tab cycles windows, Ctrl+Esc opens the menu.
  * Open Terminal and type 'help' for the full command list.

Keyboard shortcuts
------------------
  Ctrl+Esc or Super ..... open the application menu
  Alt+Tab ............... cycle windows
  Ctrl+S ................ save (editor)
  Ctrl+L ................ clear (terminal)
  Ctrl+C ................ cancel the current line (terminal)
  Escape ................ close a menu or dialog
"""

SHELL = """nsh -- the Nova Shell
====================

nsh is the shell that runs inside the Terminal application.  It supports
command history (up/down arrows), tab free editing, output redirection
and about thirty built in commands.

File commands
  ls [dir]            list a directory
  cd <dir>            change directory (.. and . work as expected)
  pwd                 print the working directory
  cat <file>          print a file
  echo <text>         print text;  echo hi > note.txt writes a file
  mkdir <dir>         create a directory
  touch <file>        create an empty file
  rm <path>           delete a file or directory
  mv <a> <b>          rename or move
  cp <a> <b>          copy a file
  tree [dir]          show a directory tree
  edit <file>         open the graphical editor
  open <path>         open with the registered application
  df                  file system usage
  sync                write NovaFS back to the disk

System commands
  help                this list
  free                memory usage
  ps                  list running windows
  uptime              time since boot
  date                current date and time
  uname [-a]          system information
  neofetch            show a system logo
  fortune             random advice
  history             command history
  clear               clear the screen
  calc <expr>         integer arithmetic, e.g. calc 12*7
  reboot / shutdown   power control

Network commands
  ifconfig            show the interface, address, gateway and DNS
  ping <host>         send three ICMP echo requests
  browse [url]        open the graphical browser
  wget <url> <file>   download a URL into NovaFS

Examples
  cd /home/Documents
  echo Meeting notes > notes.txt
  cat notes.txt
  mkdir Projects
  cp notes.txt Projects/notes.txt
  wget http://example.com/ page.html
  ping 10.0.2.2
"""

BROWSER = """NovaBrowser -- the graphical web browser
========================================

NovaBrowser is a real browser built on the NovaOS network stack.  It
talks DHCP to get an address, DNS to resolve names, TCP to open a
connection and HTTP/1.1 to fetch pages.

Opening pages
  * Type a URL in the address bar and press Enter, or click Go.
  * Click any underlined link to follow it.
  * Use the Home button for the built in start page.
  * URLs without a scheme are assumed to be http://.

Local pages
  NovaBrowser also understands two other kinds of address:
    file:///home/start.html   a page stored in NovaFS
    about:nova                information about the browser
    about:home                the start page
  Pointing the browser at a directory shows a clickable listing, and a
  plain text file is shown with its line breaks preserved.

Rendered elements
  headings (h1-h6), paragraphs, lists, block quotes, preformatted text,
  horizontal rules, bold and code spans, hyperlinks and image
  placeholders.

Scrolling
  The mouse wheel scrolls the page, as do Page Up, Page Down, Home, End
  and the arrow keys.  The scrollbar on the right can be dragged.

Tabs
  Click + to open a new tab and the small cross to close one.  Each tab
  keeps its own page and scroll position.

Troubleshooting
  If a page will not load, open System Settings -> Network and check the
  address, or press Renew DHCP lease.  The status bar at the bottom of
  the window always explains what went wrong.
"""

FILESYS = """NovaFS -- the NovaOS file system
================================

NovaFS is a small, fully writable, inode based file system.  The whole
image is loaded into RAM by the bootloader, so the system starts fast
and never touches the disk unless you ask it to.

On disk layout
  LBA 0        boot sector (stage 1)
  LBA 1..63    stage 2 loader
  LBA 64       kernel header
  LBA 65..     kernel image
  LBA 1024..   the NovaFS image

Image layout (4 KiB blocks)
  block 0      superblock with the magic string NOVAFS1
  block 1..    inode table, 32 inodes per block
  then         the block allocation bitmap
  then         file and directory data

Design notes
  * Each inode holds sixteen direct block pointers, so a single file can
    be up to 64 KiB.  That is plenty for notes, scripts and web pages.
  * Directory entries are 32 bytes: a 4 byte inode number followed by a
    28 byte name.
  * Inode 1 is always the root directory.
  * Free blocks are found by scanning the bitmap, which keeps the code
    short and predictable.

Keeping your work
  Changes live in RAM until you save them.  Run 'sync' in the terminal
  to write the whole image back to the disk at LBA 1024, and the next
  boot will pick them up.  If no ATA disk is present, sync reports an
  error and nothing is lost -- it simply cannot persist.

Where things live
  /home              your files
  /home/Documents    documents
  /home/Downloads    downloaded files
  /home/Pictures     BMP images
  /home/Notes        quick notes
  /usr               system files
  /usr/share/doc     the Help Centre articles
  /etc               configuration and version information
"""

NETWORK = """Networking in NovaOS
====================

NovaOS contains a small but complete TCP/IP stack written for this
system, plus a driver for the Realtek RTL8139 network card -- the
default card emulated by QEMU, Bochs and VirtualBox.

Layers
  Ethernet   addressing with ARP, including replies to requests
  IPv4       header construction and verification, checksums
  ICMP       echo request/reply, used by 'ping'
  UDP        checksummed datagrams, used by DHCP and DNS
  TCP        three way handshake, sequence tracking, FIN teardown
  DHCP       discover / offer / request / acknowledge
  DNS        A record lookups with a 6 second timeout
  HTTP       HTTP/1.1 GET with chunked transfer encoding support

Getting an address
  At boot the stack sends a DHCP discover.  If a server answers, the
  offered address, subnet mask, gateway and DNS server are installed.
  If nothing answers within a few seconds, the stack falls back to the
  addressing used by QEMU's user mode network (10.0.2.15/24 with the
  gateway at 10.0.2.2), so browsing works out of the box in the common
  case.  You can force a new lease from System Settings -> Network.

Trying it out
  Start the system with QEMU's default networking and try:

      ping 10.0.2.2
      wget http://example.com/ /home/Downloads/example.html
      browse http://example.com/

  Then open /home/Downloads/example.html in the browser with
  file:///home/Downloads/example.html.

Limitations
  * Only the RTL8139 is supported; virtio-net is not.
  * The TCP receive window is fixed and fragmentation is not reassembled.
  * HTTPS is not implemented -- the browser will say so if you try.
  * Only one connection is tracked at a time, which suits a browser
    that fetches one page at a time.
"""

DESKTOP = """The NovaOS desktop
==================

The desktop is a Plasma inspired shell drawn entirely by the kernel: a
compositing window manager, a bottom panel and a set of applications
that share one widget toolkit.

The panel
  Bottom of the screen.  From left to right:
    * the Nova button, which opens the application menu
    * the task bar, showing one button per window -- click to raise or
      minimise a window
    * the system tray, with the network indicator, the disk indicator
      and the clock
  Click the clock for an analogue clock, the network icon for the
  connection details, and the disk icon for the system monitor.

Application menu
  Opened with the Nova button, Ctrl+Esc or the Super key.  Click an
  entry to launch it; the entry at the bottom lets you shut down or
  reboot.  Arrow keys are not needed, but Escape always closes it.

Desktop icons
  Single click selects, double click launches.  Right click anywhere on
  the desktop for a menu that can open a terminal here, create a folder,
  refresh, open System Settings or show the About box.

Windows
  Drag the title bar to move, drag any edge or corner to resize, and use
  the three buttons at the right of the title bar to minimise, maximise
  and close.  Alt+Tab cycles through the windows.

Colours
  The default theme is Breeze Dark with the standard blue accent
  (#3DAEE9).  System Settings -> Appearance offers four desktop
  backgrounds including a wallpaper image stored in /usr/share.
"""

GAMES = """Games
=====

NovaOS ships with two games, both playable with the mouse and keyboard.

Minesweeper
  A 16x12 board with 30 mines.  Left click opens a cell, right click
  puts a flag on it.  The first click is always safe.  Opening a cell
  with no neighbouring mines floods the surrounding area automatically.
  Press Enter for a new game.

Snake
  Press an arrow key (or WASD) to start.  Steer the snake into the red
  food to grow; hitting a wall or your own tail ends the game.  Each
  piece of food is worth ten points.  Press Enter to play again.

Both games keep their state in the window, so closing the window simply
ends the game.
"""

SETTINGS = """System Settings
===============

System Settings is the one place to look at and change how NovaOS
behaves.  It has four pages, chosen with the icons along the top.

Appearance
  Pick one of four desktop backgrounds: Breeze Gradient, Deep Ocean,
  Midnight, or the wallpaper image in /usr/share.  The change is applied
  immediately.  The widget theme is Breeze Dark and is always on.

Display
  Read only information about the framebuffer: resolution, colour depth,
  the physical address of the linear framebuffer and its size.  This is
  the mode the bootloader negotiated with VBE at startup.

Network
  Shows the link state, IP address, gateway and DNS server, plus packet
  and byte counters.  Use the "Renew DHCP lease" button to ask for a new
  address without rebooting.

About
  A summary of the system: version, kernel, detected memory, uptime and
  shell.
"""

TROUBLE = """Troubleshooting
===============

The screen stays black
  The bootloader prints progress on the text console before switching to
  graphics.  If nothing appears at all, check that the machine really is
  a BIOS PC -- NovaOS does not support UEFI.  In QEMU, use the default
  SeaBIOS and do not pass -bios with an OVMF image.

"KERNEL LOAD FAILED"
  Stage 2 could not read the kernel from the disk.  The disk image may
  be truncated; rebuild it and try again.

"no fs"
  Stage 2 found no NovaFS image, so the file system is empty and the
  Help Centre will have nothing to show.  Rebuild the disk image so the
  NovaFS image is written at LBA 1024.

The mouse does not move
  NovaOS expects a PS/2 mouse.  USB tablets and absolute pointing
  devices are not supported.  In QEMU this is the default.

No network
  Run ifconfig in the terminal.  NovaOS drives the RTL8139 only, which
  is what QEMU emulates by default; if you asked for virtio-net or an
  e1000 there will be no driver.  With the default configuration the
  stack falls back to 10.0.2.15 after DHCP times out.

A page will not load in the browser
  Look at the status bar for the reason.  "https is not supported" is
  expected for secure sites; try the http:// version.

A window stopped responding
  The stack is polled, so a long network operation blocks the desktop
  for a few seconds.  This is normal -- wait for the status line to
  change.

Changes disappeared after a reboot
  NovaFS lives in RAM.  Run 'sync' before shutting down to write your
  changes back to the disk.
"""

ABOUT = """About NovaOS
============

NovaOS 1.0 "Breeze"
  Architecture ...... i686, 32-bit protected mode
  Boot .............. MBR / BIOS, two stage loader, no UEFI
  Kernel ............ monolithic, flat segments, IDT + PIC + PIT
  File system ....... NovaFS, writable, held in RAM
  Network ........... RTL8139, ARP/IPv4/ICMP/UDP/TCP, DHCP, DNS, HTTP
  Desktop ........... compositing window manager, Breeze style theme
  Shell ............. nsh
  Browser ........... NovaBrowser

NovaOS is written from scratch: the boot sector, the loader, the
kernel, the device drivers, the file system, the network stack and the
desktop are all original code.  There is no third party operating
system inside.

Credits
  Boot loader ....... two stage, unreal mode disk loading
  Graphics .......... VBE 2.0 linear framebuffer
  Font .............. 8x16 bitmap, generated at build time
  Theme ............. Breeze inspired dark palette

Licence
  Provided as is, for education and experimentation.
"""

START_HTML = """<h1>Welcome to NovaOS</h1>
<p>This is the NovaBrowser start page.  Everything you see below is
rendered by NovaOS itself: the HTML parser, the layout engine and the
text drawing code are all part of the kernel.</p>

<h3>Try these</h3>
<ul>
<li><a href="about:nova">About NovaBrowser</a></li>
<li><a href="file:///home">Browse the file system</a></li>
<li><a href="file:///usr/share/doc">Read the documentation</a></li>
<li><a href="file:///home/notes.txt">Open my notes</a></li>
</ul>

<h3>Going online</h3>
<p>Type a web address in the bar above and press Enter.  On a network
with a DHCP server NovaOS picks up an address automatically; otherwise
it falls back to the address used by QEMU's user mode network.</p>
<pre>
  http://example.com/
  http://neverssl.com/
</pre>

<h3>Fetching a page from the shell</h3>
<p>Open the Terminal application and use wget to download a page, then
view it here with a file:// address:</p>
<pre>
  wget http://example.com/ /home/Downloads/example.html
</pre>
<p>Then open <b>file:///home/Downloads/example.html</b>.</p>

<hr>
<p>NovaOS 1.0 &mdash; Breeze desktop &mdash; NovaBrowser 1.0</p>
"""

NOTES = """My notes
========

- Terminal: type help for the command list
- Files live in /home; run sync to save them to the disk
- The browser can read local pages with file:///home/start.html
- Right click the desktop for the context menu
- Alt+Tab switches windows
"""

MOTD = """Welcome to NovaOS 1.0 "Breeze".
Type 'help' in the terminal, or open the Help Centre from the menu.
"""

VERSION = "NovaOS 1.0 (Breeze)\nkernel nova 1.0.0 i686\n"

HOSTS = """# NovaOS hosts file
127.0.0.1       localhost
10.0.2.2        gateway
10.0.2.15       novaos
"""


# ------------------------------------------------------------- images
def wallpaper(x, y):
    """A calm blue gradient with a soft glow."""
    t = y / 768.0
    base_r = int(27 + 10 * (1 - t))
    base_g = int(58 + 30 * (1 - t))
    base_b = int(92 + 40 * (1 - t))
    dx = (x - 820) / 420.0
    dy = (y - 130) / 420.0
    d = max(0.0, 1.0 - (dx * dx + dy * dy))
    glow = int(46 * d * d)
    # faint diagonal bands
    band = 6 if ((x + y) // 6) % 14 == 0 else 0
    return (min(255, base_r + glow + band),
            min(255, base_g + glow + band),
            min(255, base_b + glow + band))


def sunset(x, y):
    t = y / 200.0
    r = int(255 - 60 * t)
    g = int(140 - 40 * t)
    b = int(40 + 120 * t)
    if y > 150:                       # sea
        w = ((x + y * 3) % 17)
        k = 18 if w < 8 else 0
        return (max(0, 20 + k), max(0, 60 + k), max(0, 120 + k))
    if 118 <= y <= 132 and 120 <= x <= 160:   # sun
        return (255, 240, 180)
    return (min(255, r), min(255, g), min(255, b))


def checker(x, y):
    c = 235 if ((x // 24) + (y // 24)) % 2 == 0 else 90
    if (x % 24 == 0) or (y % 24 == 0):
        c = 60
    return (c, c, c)


def rings(x, y):
    dx = x - 120
    dy = y - 90
    d = int((dx * dx + dy * dy) ** 0.5)
    band = (d // 12) % 6
    pal = [(61, 174, 233), (39, 174, 96), (218, 68, 83),
           (251, 188, 75), (155, 89, 182), (35, 38, 41)]
    return pal[band]


PKGS = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                    "..", "packages")


def install_packages():
    """Copy the handwritten .napp packages into the generated tree."""
    n = 0
    if not os.path.isdir(PKGS):
        return
    for name in sorted(os.listdir(PKGS)):
        if not name.endswith(".napp"):
            continue
        dst = os.path.join(ROOT, "Applications")
        os.makedirs(dst, exist_ok=True)
        with open(os.path.join(PKGS, name), "rb") as f:
            data = f.read()
        with open(os.path.join(dst, name), "wb") as f:
            f.write(data)
        n += 1
    if n:
        print("rootfs: %d .napp package(s) from packages/" % n)


def main():
    os.makedirs(ROOT, exist_ok=True)
    for d in ("home/Documents", "home/Downloads", "home/Pictures",
              "home/Notes", "usr/share/doc", "usr/share/wallpapers",
              "etc", "bin", "tmp"):
        os.makedirs(os.path.join(ROOT, d), exist_ok=True)

    w("/usr/share/doc/readme.txt", README)
    w("/usr/share/doc/shell.txt", SHELL)
    w("/usr/share/doc/browser.txt", BROWSER)
    w("/usr/share/doc/filesystem.txt", FILESYS)
    w("/usr/share/doc/network.txt", NETWORK)
    w("/usr/share/doc/desktop.txt", DESKTOP)
    w("/usr/share/doc/settings.txt", SETTINGS)
    w("/usr/share/doc/games.txt", GAMES)
    w("/usr/share/doc/troubleshooting.txt", TROUBLE)
    w("/usr/share/doc/about.txt", ABOUT)

    w("/home/notes.txt", NOTES)
    w("/home/start.html", START_HTML)
    w("/home/Documents/todo.txt",
      "TODO\n====\n\n- try the minesweeper high score\n"
      "- read /usr/share/doc/shell.txt\n- save my work with sync\n")
    w("/home/Notes/ideas.txt",
      "Ideas\n=====\n\n1. Write a script for nsh\n"
      "2. Draw something in KolourPaint\n"
      "3. Browse the file system with file:///home\n")
    w("/home/Downloads/readme.txt",
      "This is where wget and the browser put downloaded files.\n")

    w("/etc/motd", MOTD)
    w("/etc/version", VERSION)
    w("/etc/hosts", HOSTS)

    bmp(160, 120, wallpaper, "/usr/share/wallpaper.bmp")
    bmp(160, 120, sunset, "/home/Pictures/sunset.bmp")
    bmp(160, 120, checker, "/home/Pictures/tiles.bmp")
    bmp(160, 120, rings, "/home/Pictures/rings.bmp")

    # Installable applications are handwritten source, so they live in
    # packages/ (tracked) rather than in rootfs/ (generated).
    install_packages()

    print("rootfs: generated in %s" % os.path.abspath(ROOT))


if __name__ == "__main__":
    main()
