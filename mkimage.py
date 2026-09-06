#!/usr/bin/env python3
"""
NovaOS -- disk image assembler

Builds a bootable raw hard disk image:

    LBA 0          stage 1 (MBR, 512 bytes)
    LBA 1..63      stage 2 loader
    LBA 64         kernel header:
                       +0  u32  kernel size in sectors
                       +4  u32  ramdisk size in sectors
                       +8  u32  'NVH1'
    LBA 65..       kernel flat binary
    LBA 1024..     NovaFS image
"""
import argparse
import os
import struct

SECTOR = 512
STAGE2_SECTORS = 63
HDR_LBA = 64
KERNEL_LBA = 65
NOVAFS_LBA = 1024


def read(path):
    with open(path, "rb") as f:
        return f.read()


def sectors(n):
    return (n + SECTOR - 1) // SECTOR


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--stage1", required=True)
    ap.add_argument("--stage2", required=True)
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--novafs", required=True)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()

    s1 = read(a.stage1)
    s2 = read(a.stage2)
    kern = read(a.kernel)
    novafs = read(a.novafs)

    if len(s1) != SECTOR:
        raise SystemExit("stage1 must be exactly 512 bytes")
    if len(s2) > STAGE2_SECTORS * SECTOR:
        raise SystemExit("stage2 is larger than %d sectors" % STAGE2_SECTORS)

    kern_sect = sectors(len(kern))
    ramdisk_sect = sectors(len(novafs))
    kern_lba_end = KERNEL_LBA + kern_sect

    if kern_lba_end > NOVAFS_LBA:
        raise SystemExit(
            "kernel needs %d sectors but only %d are available before LBA %d"
            % (kern_sect, NOVAFS_LBA - KERNEL_LBA, NOVAFS_LBA))

    total = NOVAFS_LBA + ramdisk_sect
    # round the image up to a whole MiB
    total = ((total * SECTOR + 0xFFFFF) // 0x100000) * 0x100000 // SECTOR

    img = bytearray(total * SECTOR)

    # stage 1 (also serves as the MBR; the partition table stays empty)
    img[0:SECTOR] = s1
    img[510:512] = b"\x55\xAA"

    # stage 2
    off = 1 * SECTOR
    img[off:off + len(s2)] = s2

    # kernel header
    hdr = struct.pack("<III", kern_sect, ramdisk_sect, 0x3148564E)
    off = HDR_LBA * SECTOR
    img[off:off + len(hdr)] = hdr

    # kernel
    off = KERNEL_LBA * SECTOR
    img[off:off + len(kern)] = kern

    # NovaFS ramdisk
    off = NOVAFS_LBA * SECTOR
    img[off:off + len(novafs)] = novafs

    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, "wb") as f:
        f.write(bytes(img))

    print("image: %s" % a.out)
    print("  stage1   LBA 0            %6d bytes" % len(s1))
    print("  stage2   LBA 1..%-3d       %6d bytes" % (STAGE2_SECTORS, len(s2)))
    print("  kernel   LBA %d..%-4d   %6d bytes (%d sectors)"
          % (KERNEL_LBA, kern_lba_end - 1, len(kern), kern_sect))
    print("  novafs   LBA %d..%-4d   %6d bytes (%d sectors)"
          % (NOVAFS_LBA, NOVAFS_LBA + ramdisk_sect - 1, len(novafs), ramdisk_sect))
    print("  total    %d sectors (%.1f MiB)"
          % (total, total * SECTOR / 1048576.0))


if __name__ == "__main__":
    main()
