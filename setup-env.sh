#!/bin/bash
# Restore the build/test toolchain in a fresh sandbox.
# The sandbox loses installed packages between sessions, so this script
# re-installs qemu-system-x86 (from a reachable mirror) and nasm (as a
# plain .deb extract, since apt has no network for it either).
set -u

need_qemu=0
need_nasm=0
command -v qemu-system-i386 >/dev/null 2>&1 || need_qemu=1
command -v nasm >/dev/null 2>&1 || need_nasm=1

if [ "$need_qemu" = 0 ] && [ "$need_nasm" = 0 ]; then
    echo "toolchain already present:"
    qemu-system-i386 --version | head -1
    nasm -v
    exit 0
fi

MIRROR="http://mirrors.tencent.com/ubuntu"

# The default archive.ubuntu.com is blocked; point apt at the mirror.
if [ "$need_qemu" = 1 ]; then
    echo "== configuring apt mirror =="
    cat > /etc/apt/sources.list <<EOF
deb $MIRROR jammy main universe
deb $MIRROR jammy-updates main universe
deb $MIRROR jammy-security main universe
EOF
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq >/dev/null 2>&1
    echo "== installing qemu-system-x86 =="
    apt-get install -y -qq qemu-system-x86 >/dev/null 2>&1
fi

if [ "$need_nasm" = 1 ]; then
    echo "== installing nasm =="
    mkdir -p /opt/nasm
    curl -sS -o /tmp/nasm.deb \
        "$MIRROR/pool/universe/n/nasm/nasm_2.15.05-1_amd64.deb" 2>/dev/null
    if [ -s /tmp/nasm.deb ]; then
        dpkg -x /tmp/nasm.deb /opt/nasm >/dev/null 2>&1
        ln -sf /opt/nasm/usr/bin/nasm /usr/local/bin/nasm
        ln -sf /opt/nasm/usr/bin/ndisasm /usr/local/bin/ndisasm 2>/dev/null
    fi
fi

echo
echo "== result =="
command -v qemu-system-i386 >/dev/null 2>&1 && qemu-system-i386 --version | head -1 \
    || echo "qemu-system-i386: MISSING"
command -v nasm >/dev/null 2>&1 && nasm -v || echo "nasm: MISSING"
